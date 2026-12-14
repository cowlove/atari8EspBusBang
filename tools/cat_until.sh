#!/bin/bash
# Read stdin (typically a serial port via a background `cat <port>`) line by
# line until a regex pattern is matched, then exit. Optionally give up early
# if the input stream is idle (no new line) for a given number of seconds.
#
# Usage: cat_until [-t idle_sec [-d flag]] [-a after_pattern [-w after_sec]]
#                  [-r required_pattern -R required_sec] <pattern> [port]
#   <pattern>   ERE matched against each line (like the original script)
#   [port]      optional device path; a matching `cat <port>` process is
#               killed on exit so the serial port is released
#   -d          on the idle timeout also print a run's result line, as main
#               would: "DONE <sec since the start> <flag> Capture timeout: ..."
#   -a, -w      after <pattern> matches, read on (the same reader: nothing
#               is lost between the two) until after_pattern matches or
#               after_sec (default 10) pass; not at all if after_pattern
#               already came before <pattern>. The exit status is
#               <pattern>'s either way.
#   -r, -R      give up if required_pattern hasn't matched a line within
#               required_sec of the start (e.g. main's boot report on a
#               console that never goes idle); <pattern> before it counts.
#
# Exit codes: 0 pattern matched (or producer EOF), 124 idle timeout,
#             125 required_pattern not seen in time, 1 usage error.

IDLE_TIMEOUT=0
DONE_FLAG=
AFTER_PATTERN=
AFTER_SEC=10
REQUIRED_PATTERN=
REQUIRED_SEC=0
while getopts ":t:d:a:w:r:R:" opt; do
  case $opt in
    t) IDLE_TIMEOUT=$OPTARG ;;
    d) DONE_FLAG=$OPTARG ;;
    a) AFTER_PATTERN=$OPTARG ;;
    w) AFTER_SEC=$OPTARG ;;
    r) REQUIRED_PATTERN=$OPTARG ;;
    R) REQUIRED_SEC=$OPTARG ;;
    \?) echo "Usage: $0 [-t idle_sec] [-a after_pattern [-w after_sec]] <pattern> [port]" >&2; exit 1 ;;
    :) echo "Usage: $0 [-t idle_sec] [-a after_pattern [-w after_sec]] <pattern> [port] — missing argument to -$OPTARG" >&2; exit 1 ;;
  esac
done
shift $((OPTIND - 1))

PATTERN="$1"
PORT="$2"

if [ -n "$REQUIRED_PATTERN" ] && ! [[ "$REQUIRED_SEC" =~ ^[1-9][0-9]*$ ]]; then
  echo "$0: -r needs -R <whole seconds>, got '$REQUIRED_SEC'" >&2
  exit 1
fi

if [ -z "$PATTERN" ]; then
  echo "Usage: $0 [-t idle_sec] [-a after_pattern [-w after_sec]] <pattern> [port]" >&2
  exit 1
fi

# Allow positive fractional seconds (read -t accepts them); reject junk.
if [ "$IDLE_TIMEOUT" != "0" ]; then
  if ! [[ "$IDLE_TIMEOUT" =~ ^[0-9]+([.][0-9]+)?$ ]] || [ "$IDLE_TIMEOUT" = "0.0" ]; then
    echo "$0: -t requires a positive number of seconds, got '$IDLE_TIMEOUT'" >&2
    exit 1
  fi
fi

# Kill only an exact `cat <port>` process; anchored so we cannot match
# unrelated commands, and guarded so an empty port kills nothing.
cleanup() {
  if [ -n "$PORT" ]; then
    pkill -f "^cat ${PORT}$" 2>/dev/null
  fi
}
trap 'cleanup; exit 130' INT TERM
trap 'cleanup' EXIT

read_opts=(-r)
if [ "$IDLE_TIMEOUT" != "0" ]; then
  read_opts+=(-t "$IDLE_TIMEOUT")
fi

# The read-on after <pattern>: to AFTER_PATTERN or AFTER_SEC, whichever
# comes first, then exit 0.
read_on() {
  local deadline=$(( $(date +%s) + ${AFTER_SEC%.*} ))
  local left
  while :; do
    left=$(( deadline - $(date +%s) ))
    [ "$left" -le 0 ] && break
    IFS= read -r -t "$left" line || break
    echo "$line"
    [[ "$line" =~ $AFTER_PATTERN ]] && break
  done
}

AFTER_SEEN=0
LINE_COUNT=0
REQUIRED_DEADLINE=0
if [ -n "$REQUIRED_PATTERN" ]; then
  REQUIRED_DEADLINE=$(( $(date +%s) + REQUIRED_SEC ))
fi
while :; do
  opts=("${read_opts[@]}")
  if [ "$REQUIRED_DEADLINE" != 0 ]; then
    left=$(( REQUIRED_DEADLINE - $(date +%s) ))
    if [ "$left" -le 0 ]; then
      echo "timeout: no ${REQUIRED_PATTERN} in ${REQUIRED_SEC} sec, ${LINE_COUNT} lines"
      cleanup
      exit 125
    fi
    # The idle timeout, if shorter, still applies.
    if [ "$IDLE_TIMEOUT" = "0" ] || [ "${IDLE_TIMEOUT%.*}" -ge "$left" ]; then
      opts=(-r -t "$left")
    fi
  fi
  IFS= read "${opts[@]}" line
  rc=$?
  if [ "$rc" -gt 128 ] && [ "$REQUIRED_DEADLINE" != 0 ] && [ "$(date +%s)" -ge "$REQUIRED_DEADLINE" ]; then
    continue   # the required pattern's deadline: reported at the loop's top
  fi
  if [ "$rc" -gt 128 ]; then
    # read -t expired with no complete line. Concise single line so summary
    # uses don't wrap; still echoes the pattern for tally consumers.
    echo "timeout after ${IDLE_TIMEOUT} sec, ${LINE_COUNT} lines, no ${PATTERN} seen"
    if [ -n "$DONE_FLAG" ]; then
      printf 'DONE %-10s %s Capture timeout: no output for %s s (%s lines before it)\n' "$SECONDS" "$DONE_FLAG" "$IDLE_TIMEOUT" "$LINE_COUNT"
    fi
    cleanup
    exit 124
  fi
  if [ "$rc" -ne 0 ]; then
    # Producer closed the stream (EOF).
    cleanup
    exit 0
  fi
  echo "$line"
  LINE_COUNT=$((LINE_COUNT + 1))
  if [ -n "$AFTER_PATTERN" ] && [[ "$line" =~ $AFTER_PATTERN ]]; then
    AFTER_SEEN=1
  fi
  if [ "$REQUIRED_DEADLINE" != 0 ] && [[ "$line" =~ $REQUIRED_PATTERN ]]; then
    REQUIRED_DEADLINE=0
  fi
  if [[ "$line" =~ $PATTERN ]]; then
    if [ -n "$AFTER_PATTERN" ] && [ "$AFTER_SEEN" = 0 ]; then
      read_on
    fi
    echo "Pattern matched, exiting"
    cleanup
    exit 0
  fi
done
