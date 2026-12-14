#!/bin/bash
# Crash recovery on a bare board pair (main + Sidecar, no Atari): one pass a
# call, for tools/testpool_run.sh (slot .10). Passes alternate: main crashed
# on purpose (the kinds below, in turn), then a healthy FAKE_SIO run, which
# must boot and PASS: main came back, by an OTA from its diagnostic mode. One
# line a pass in stash/bench_recovery.summary, "ANOMALY" when a pass didn't
# go as expected. An expected crash's bundle and core (~13 MB) are deleted;
# an anomaly keeps everything, boot.sh's whole output too. Arguments: the
# board's boot.sh options (-DBOARD_VERSION=3 -DFAKE_CLOCK=1 -DFAKE_SIO=1 ...).
# Ubuntu's Rust tee (uutils 0.12) panics now and then on a busy machine
# (tee.rs:188), which ends the capture and the run with it: GNU's, if there.
if command -v gnutee > /dev/null; then tee() { gnutee "$@"; }; fi
cd "$(dirname "$0")/.." || exit 1
SUM=stash/bench_recovery.summary
COUNT=stash/bench_recovery.count
LAST=stash/bench_recovery.last
n=$(cat "$COUNT" 2> /dev/null || echo 0)
echo $((n + 1)) > "$COUNT"
# (not TEST_CORE1_FAULT: FAKE_SIO's core 0 code can fault in it; nor, since
# the hot-code check rejects its RUNSTALL write in core0Loop(), TEST_CORE1_HANG)
#      knob               main's or the Sidecar's DONE flag   a core?
KINDS=("TEST_PANIC=20     -11 core"
       "TEST_FAIL_EXIT=20 -9  core"
       "TEST_CORE0_HANG=20 -12 none")
if ((n % 2 == 0)); then
	read -r knob flag core <<< "${KINDS[$((n / 2 % ${#KINDS[@]}))]}"
	args=(-t 400 "-D$knob")
else
	knob=healthy flag=0 core=none
	args=(-t 120)
fi
t0=$(date +%s)
timeout 1800 tools/boot.sh -sc -p "${args[@]}" -bc BENCH_DATA "$@" 2>&1 | tee "$LAST"
rc=${PIPESTATUS[0]}
log=$(readlink -f stash/mainapp.output.latest)
bad=""
[[ -n "$log" && $(stat -c %Y "$log") -ge $t0 ]] || { bad+=" no-capture"; log=$LAST; }
flags=$(grep -aoE '^(\[[0-9]{5}\] )?DONE +[0-9.]+ +-?[0-9]+' "$log" | awk '{print $NF}' | tr '\n' ' ')
[[ " $flags" == *" $flag "* ]] || bad+=" no-DONE-$flag"
if [[ $core == core ]]; then
	grep -aq COREFILE_AVAILABLE "$log" || bad+=" no-core"
elif [[ $knob == healthy ]]; then
	[[ $rc == 0 ]] || bad+=" rc$rc"
	grep -aq 'FAKE_SIO PASS' "$log" || bad+=" no-PASS"
	grep -aqE 'COREFILE_AVAILABLE|^Backtrace' "$log" && bad+=" crash"
fi
base=${log%.output}
if [[ -z $bad ]]; then
	[[ $core == core && $base == *.mainapp ]] && rm -f "$base".crash.tgz "$base".core* "$base".elf.gz
else
	cp "$LAST" "$base.boot_sh_output"
fi
echo "$(date '+%F %T') pass $n $knob: $([[ -n $bad ]] && echo "ANOMALY$bad" || echo ok) rc $rc, DONE flags: $flags, $(($(date +%s) - t0)) s, $(basename "$log")" | tee -a "$SUM"
