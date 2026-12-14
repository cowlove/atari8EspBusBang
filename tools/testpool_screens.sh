#!/bin/bash
# Start the test pool's screen sessions, e.g. after a24 reboots: for each slot
# N a detached screen "atari.N", in ~/src/atari8EspBusBang.N, with the build
# environment sourced and tools/testpool_runloop.sh running.
#
#   tools/testpool_screens.sh [-n] [-d seconds] [slot ...]
#
# No slots: every numbered checkout, .1 up to the first missing one. -n: set
# the sessions up but leave the run loop typed and not started (attach, press
# Enter). -d: seconds between started loops (default 30: synchronized
# power-ons have interfered). A slot whose session exists is left alone.
#
# Each session is an ordinary interactive shell that the commands are typed
# into ("stuff"), so ^C stops the loop and leaves the prompt, up-arrow has the
# commands, and only "exit" ends the session. Attach: screen -r atari.N
ROOT=${TESTPOOL_ROOT:-$HOME/src/atari8EspBusBang}   # overridden by tests
PREFIX=${TESTPOOL_SCREEN:-atari}
start=1
delay=30
while getopts "nd:h" opt; do
	case $opt in
		n) start=0 ;;
		d) delay=$OPTARG ;;
		*) sed -n '2,/^ROOT/{/^#/s/^# \{0,1\}//p}' "$0"; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
slots=("$@")
if ((!${#slots[@]})); then
	for ((n = 1; ; ++n)); do [[ -d "$ROOT.$n" ]] || break; slots+=("$n"); done
fi

started=0
for n in "${slots[@]}"; do
	name=$PREFIX.$n
	dir=$ROOT.$n
	if [[ ! -x "$dir/tools/testpool_runloop.sh" ]]; then
		echo "$name: no $dir/tools/testpool_runloop.sh, skipped"
		continue
	fi
	if screen -ls | grep -qE "^[[:space:]]+[0-9]+\.${name//./\\.}[[:space:]]"; then
		echo "$name: already there, left alone"
		continue
	fi
	((start && started && delay)) && sleep "$delay"
	# STY unset: from inside a screen this makes a session, not a window.
	(cd "$dir" && env -u STY screen -dmS "$name") || { echo "$name: screen failed"; continue; }
	sleep 1   # its shell comes up (what's typed before then isn't lost, only echoed twice)
	screen -S "$name" -p 0 -X stuff "cd $dir && . ./tools/export_build_env.sh"$'\n'
	screen -S "$name" -p 0 -X stuff "./tools/testpool_runloop.sh"
	if ((start)); then
		screen -S "$name" -p 0 -X stuff $'\n'
		echo "$(date +%T) $name: run loop started"
	else
		echo "$name: ready, run loop not started"
	fi
	started=$((started + 1))
done
