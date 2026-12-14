#!/bin/bash
# One line per bare bench board (.9 data, .10 crash recovery, .11 link locks;
# testpool_run.sh): they have no Atari, so no io: lines to watch.
#
#   tools/bench_status.sh [-d hours] [-w [seconds]] [slot ...]
#
# OK / BAD: the run in progress, and the finished ones of the last -d hours
# (default: 24, or since a24 booted if that's shorter). "cut short": runs that ended with no DONE (a stopped loop, a
# failed build). QUIET: nothing logged for 5 minutes. LOOP STOPPED: no
# testpool_runloop.sh in that checkout. -w: repeat (default every 60 s).
ROOT=$HOME/src/atari8EspBusBang
upmin=$(($(cut -d. -f1 /proc/uptime) / 60))
mins=$((upmin < 1440 ? upmin : 1440))
watch=0
usage() { sed -n '2,/^ROOT/{/^#/s/^# \{0,1\}//p}' "$0"; exit 2; }
while [[ $1 == -* ]]; do
	case $1 in
		-d) [[ $2 =~ ^[0-9]+$ ]] || usage; mins=$(($2 * 60)); shift 2 ;;
		-w) watch=60; shift; [[ $1 =~ ^[0-9]+$ ]] && (($1 > 11)) && { watch=$1; shift; } ;;
		*) usage ;;
	esac
done
slots=("$@")
((${#slots[@]})) || slots=(9 10 11)

DONE_RE='^(\[[0-9]{5}\] )?DONE +[0-9.]+ +-?[0-9]+'
hm() { printf '%d:%02d' $(($1 / 3600)) $(($1 % 3600 / 60)); }
flag() { grep -aoE "$DONE_RE" "$1" | head -1 | awk '{print $NF}'; }
# lockstress rounds in a log: "breaks recovered trouble" (trouble: a round
# with unrecovered breaks, timeouts or false locks)
locks() {
	grep -ahE '^lockstress [a-z]+ DONE' "$@" | sed -E 's/.*breaks ([0-9]+), recovered ([0-9]+), timeouts ([0-9]+)(.*FALSE LOCKS ([0-9]+))?.*/\1 \2 \3 \5/' |
		awk '{b+=$1; r+=$2; if ($1!=$2 || $3>0 || $4>0) t++} END {print b+0, r+0, t+0}'
}

status() {
	local n=$1 dir=$ROOT.$1 now log age up job bad="" note="" f p
	now=$(date +%s)
	log=$(readlink -f "$dir/stash/mainapp.output.latest")
	[[ -f $log ]] || { printf '.%-3s no log\n' "$n"; return; }
	age=$((now - $(stat -c %Y "$log")))
	f=$(basename "$log")
	up=$((now - $(date -d "${f:0:8} ${f:9:2}:${f:11:2}:${f:13:2}" +%s)))
	local loop=0
	for p in $(pgrep -f 'testpool_runloop\.sh$'); do
		[[ $(readlink "/proc/$p/cwd") == "$dir" ]] && loop=1
	done
	((loop)) || note+=" LOOP STOPPED"
	((loop && age > 300)) && note+=" QUIET $((age / 60)) min"
	local req
	req=$(grep -aoE 'FAKE_SIO hot: request [0-9]+' "$log" | tail -1 | awk '{print $NF}')
	grep -aqE 'FAKE_SIO (MISMATCH|FAILED|TIMEOUT|FAIL$)' "$log" && bad+=" data-errors"

	if [[ $n == 10 ]]; then
		local sum=$dir/stash/bench_recovery.summary since ok an last
		since=$(date -d "-$mins minutes" '+%F %T')
		ok=$(awk -v s="$since" '($1" "$2) >= s && / ok rc /' "$sum" 2>/dev/null | wc -l)
		an=$(awk -v s="$since" '($1" "$2) >= s && /ANOMALY/' "$sum" 2>/dev/null | wc -l)
		last=$(tail -1 "$sum" 2>/dev/null | cut -d' ' -f2-)
		[[ $last == *ANOMALY* ]] && bad+=" last-pass"
		job="recovery: $ok passes ok, $an anomalies; last: $(sed -E 's/, DONE.*//; s/ rc -?[0-9]+$//' <<< "$last")"
	else
		local good=0 failed=0 cut=0 fl logs=()
		while read -r f; do
			[[ $f == "$log" ]] && ((loop)) && continue
			logs+=("$f")
			fl=$(flag "$f")
			if [[ -z $fl ]]; then cut=$((cut + 1))
			elif [[ $fl == 0 ]] && grep -aq 'FAKE_SIO PASS' "$f"; then good=$((good + 1))
			else failed=$((failed + 1)); fi
		done < <(find "$dir/stash" -maxdepth 1 -name '*.mainapp.output' -mmin -$mins | sort)
		fl=$(flag "$log")
		[[ -n $fl && $fl != 0 ]] && bad+=" DONE$fl"
		job="now ${req:-0} requests"
		if [[ $n == 11 ]]; then
			local b r t
			read -r b r t <<< "$(locks "$log")"
			req=$(grep -aoE '^lockstress .* sio [0-9]+' "$log" | tail -1 | awk '{print $NF}')
			((t)) && bad+=" $t-bad-link-rounds"
			job="now $r of $b link breaks recovered, ${req:-0} requests"
		fi
		job+="; finished: $good passed, $failed failed, $cut cut short"
	fi
	printf '.%-3s %-4s run %s  %s%s\n' "$n" "$([[ -n $bad ]] && echo BAD || echo OK)" "$(hm $up)" "$job" "${bad:+ [$bad ]}$note"
}

while :; do
	((watch)) && { clear; date; }
	for n in "${slots[@]}"; do status "$n"; done
	((watch)) || break
	sleep "$watch"
done
