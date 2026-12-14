#!/bin/bash
# Test pool summary: showAtari.sh [hours] [slot ...]   (default: 1 hour, 1-8)
#   1. how each run ended that finished in the last <hours> hours
#      (none: the slot's most recent result, however old)
#   2. the current run's uptime, and how long since it last printed
#   3. the last 10 runs' lengths in seconds
#
# A run's result is the FIRST DONE line in its .output: that's main's own, with
# the useful flag and text; the Sidecar's comes after it, or alone if main never
# printed one. A run still going (its log is open for writing) is "IN PROGRESS",
# and not in the grid. Any other without a DONE is "NO DONE: <why>", from the log
# and run_capture.sh's .metadata, and a word in the grid:
#   build   the build failed
#   noboot  main never sent its boot report
#   tout    the console went quiet (logs from before cat_until's own DONE, -20)
#   tee     the log capture crashed (Ubuntu's Rust tee, until 2026-12-14)
#   stop    stopped: ^C or a kill
#   kill    no exit recorded: a24 rebooted, or kill -9
#   ex<n>   anything else: boot.sh's exit code
# Runs stopped or killed before main booted (a ^C'd build or flash: no
# "Sidecar: main booted", BOOT COMPLETE or POWER ON) are left out of both lists.
HOURS=${1:-1}
[[ $HOURS =~ ^[0-9]+$ ]] || { sed -n '2,/^HOURS/{/^#/s/^# \{0,1\}//p}' "$0"; exit 2; }
shift
SLOTS=("$@")
((${#SLOTS[@]})) || SLOTS=({1..8})
ROOT=${ATARI_ROOT:-$HOME/src/atari8EspBusBang}
RUNS=10       # grid columns
STALE=600     # seconds without output: "unresponsive"

format_seconds() { echo "$(( $1 / 86400 ))d $(( ($1 % 86400) / 3600 ))h $(( ($1 % 3600) / 60 ))m"; }
age() { echo $(( $(date +%s) - $(stat -c %Y "$1") )); }

# The slot's logs, oldest first (the names start with the start time).
logs() { find "$ROOT.$1/stash" -maxdepth 1 -name '20*.mainapp.output' "${@:2}" 2>/dev/null | sort; }

# Every log some process has open now: its run is in progress (tee holds it
# from the run's start to its end, builds and crash dumps included).
declare -A OPEN
while read -r f; do OPEN[$f]=1; done < <(find /proc/[0-9]*/fd -lname '*/stash/*.mainapp.output' -printf '%l\n' 2>/dev/null)

# result FILE: sets RESULT (the text) and SECS (the grid's entry)
result() {
	RESULT=$(grep -am1 -E '^(\[[0-9]{5}\] )?DONE( |$)' "$1" | tr -d '\r\000')
	if [[ -n $RESULT ]]; then
		RESULT=${RESULT#\[*\] }
		SECS=$(awk '{print $2}' <<< "$RESULT")
		[[ $SECS =~ ^[0-9.]+$ ]] && SECS=$(printf '%.0f' "$SECS") || SECS='?'
		return
	fi
	if [[ -n ${OPEN[$(readlink -f "$1")]} ]]; then
		RESULT="IN PROGRESS" SECS=run
		return
	fi
	local why status
	why=$(grep -am1 -E '^BUILD FAILED|MAIN_NO_BOOT_REPORT|^timeout after [0-9.]+ sec|panicked at .*tee\.rs' "$1" | tr -d '\r\000' | cut -c1-100)
	status=$(sed -n 's/^command_exit_status=//p' "${1%.output}.metadata" 2>/dev/null)
	case $why in
		BUILD*) SECS=build ;;
		*MAIN_NO_BOOT_REPORT*) SECS=noboot ;;
		timeout*) SECS=tout ;;
		*tee.rs*) SECS=tee why="the log capture (tee) crashed" ;;
		*) case $status in
			129|130|143) SECS=stop why="stopped (^C or a kill)" ;;
			'') SECS=kill why="killed, no exit recorded (a24 rebooted?)" ;;
			*) SECS=ex$status why="boot.sh ended with exit code $status" ;;
		esac
		if [[ $SECS == stop || $SECS == kill ]]; then
			grep -aqE 'Sidecar: main booted|BOOT COMPLETE|^POWER ON|Skipping power ON' "$1" || SECS=skip
		fi ;;
	esac
	RESULT="NO DONE: $why"
}

declare -A NEWEST
for n in "${SLOTS[@]}"; do NEWEST[$n]=$(logs "$n" | tail -1); done

echo "Completions in the last $HOURS hours:"
for n in "${SLOTS[@]}"; do
	echo "$n ###################################### $ROOT.$n"
	found=0 lines=()
	while read -r f; do
		result "$f"
		[[ $SECS == skip ]] && continue
		lines+=("$f:$RESULT")
		[[ $SECS == run ]] || found=1
	done < <(logs "$n" -mmin -$((HOURS * 60)))
	if ((!found)); then   # nothing finished in the window: the latest that did, first
		while read -r f; do
			result "$f"
			[[ $SECS == run || $SECS == skip ]] && continue
			echo "$f:$RESULT"
			break
		done < <(logs "$n" | tac)
	fi
	((${#lines[@]})) && printf '%s\n' "${lines[@]}"
done

echo
for n in "${SLOTS[@]}"; do
	f=${NEWEST[$n]}
	if [[ -z $f ]]; then
		echo "$n:   no logs"
		continue
	fi
	idle=$(age "$f")
	if ((idle < STALE)); then
		printf "$n:   uptime %5d    idle %4d sec\n" $(( $(stat -c %Y "$f") - $(stat -c %W "$f") )) "$idle"
	else
		echo "$n:   uptime          idle             unresponsive $(format_seconds "$idle")"
	fi
done

echo
for n in "${SLOTS[@]}"; do
	row=()
	while read -r f; do
		result "$f"
		[[ $SECS == run || $SECS == skip ]] && continue   # run: the uptime chart shows it
		row=("$SECS" "${row[@]}")
		((${#row[@]} == RUNS)) && break
	done < <(logs "$n" | tac)
	printf '%s:' "$n"
	((${#row[@]})) && printf ' %6s' "${row[@]}"
	echo
done
