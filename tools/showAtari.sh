#!/bin/bash
# Test pool summary: showAtari.sh [hours] [slot ...]   (default: 1 hour, 1-8)
#   1. how each run ended that finished in the last <hours> hours
#      (none: the slot's most recent result, marked "older")
#   2. the current run's uptime, and how long since it last printed
#   3. the last 10 runs' lengths in seconds
#
# A run's result is the FIRST DONE line in its .output: that's main's own, with
# the useful flag and text; the Sidecar's comes after it, or alone if main never
# printed one. With no DONE at all (cat_until's -t timeout, a failed build, a
# stopped run) the result is "NO DONE: <why>", and a word in the grid: tout,
# build, noboot (main never reported in to the Sidecar) or cut.
HOURS=${1:-1}
[[ $HOURS =~ ^[0-9]+$ ]] || { sed -n '2,/^HOURS/{/^#/s/^# \{0,1\}//p}' "$0"; exit 2; }
shift
SLOTS=("$@")
((${#SLOTS[@]})) || SLOTS=({1..8})
ROOT=${ATARI_ROOT:-$HOME/src/atari8EspBusBang}
RUNS=10       # grid columns
STALE=600     # seconds without output: no longer a run in progress

format_seconds() { echo "$(( $1 / 86400 ))d $(( ($1 % 86400) / 3600 ))h $(( ($1 % 3600) / 60 ))m"; }
age() { echo $(( $(date +%s) - $(stat -c %Y "$1") )); }

# The slot's logs, oldest first (the names start with the start time).
logs() { find "$ROOT.$1/stash" -maxdepth 1 -name '20*.mainapp.output' "${@:2}" 2>/dev/null | sort; }

# result FILE: sets RESULT (the text) and SECS (the grid's entry)
result() {
	RESULT=$(grep -am1 -E '^(\[[0-9]{5}\] )?DONE( |$)' "$1" | tr -d '\r\000')
	if [[ -n $RESULT ]]; then
		RESULT=${RESULT#\[*\] }
		SECS=$(awk '{print $2}' <<< "$RESULT")
		[[ $SECS =~ ^[0-9.]+$ ]] && SECS=$(printf '%.0f' "$SECS") || SECS='?'
		return
	fi
	local why
	why=$(grep -am1 -E '^BUILD FAILED|MAIN_NO_BOOT_REPORT|^timeout after [0-9.]+ sec|^timeout: no ' "$1" | tr -d '\r\000' | cut -c1-100)
	case $why in
		BUILD*) SECS=build ;;
		*MAIN_NO_BOOT_REPORT*) SECS=noboot ;;
		timeout*) SECS=tout ;;
		*) SECS=cut why="stopped, or the capture died" ;;
	esac
	RESULT="NO DONE: $why"
}

# running FILE NEWEST: the slot's newest log, still being written, no DONE yet
running() {
	[[ $1 == "$2" ]] && (( $(age "$1") < STALE )) && [[ $RESULT == "NO DONE: stopped"* ]]
}

declare -A NEWEST
for n in "${SLOTS[@]}"; do NEWEST[$n]=$(logs "$n" | tail -1); done

echo "Completions in the last $HOURS hours:"
for n in "${SLOTS[@]}"; do
	echo "$n ###################################### $ROOT.$n"
	found=0
	while read -r f; do
		result "$f"
		running "$f" "${NEWEST[$n]}" && continue
		echo "$f:$RESULT"
		found=1
	done < <(logs "$n" -mmin -$((HOURS * 60)))
	((found)) && continue
	while read -r f; do
		result "$f"
		running "$f" "${NEWEST[$n]}" && continue
		echo "(older) $f:$RESULT"
		break
	done < <(logs "$n" | tac)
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
		running "$f" "${NEWEST[$n]}" && continue
		row=("$SECS" "${row[@]}")
		((${#row[@]} == RUNS)) && break
	done < <(logs "$n" | tac)
	printf '%s:' "$n"
	((${#row[@]})) && printf ' %6s' "${row[@]}"
	echo
done
