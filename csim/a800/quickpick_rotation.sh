#!/bin/bash
# Boot now through a rotation of boot configurations in one csim run
# (2026-12-12; docs/WARM_RESTART.md): bus-cycle mode, the Sidecar's console
# doing what the CONFIG page's Boot now does ("config current X", "config
# reselect", "reboot": a safe reboot), every PERIOD emulated seconds. Each
# boot passes if main built its configuration (its own cartridge and D1
# lines match the .cfg, BASE= followed) with no CIM and its 6502 stayed
# alive: it took the reboot's PBI interrupt (main's "WARM_RESTART: the 6502
# parked" or the Sidecar's "main parked the 6502 (RebootReady)"; a wedged one
# gets "no RebootReady ... resetting it anyway"), or, for the last boot, the
# run ended with DONE >= 0. (HELLO isn't in the default list: its disk CIMs in csim on a
# cold boot too; nor DOSX: after one I/O it waits on atari800's serial SIO,
# where it takes no PBI interrupt, on a cold boot too.)
#
# Usage: quickpick_rotation.sh [-n ROUNDS] [-p PERIOD] [CONFIG...]
#   default: one round of the 13 below (AUTO memory first, then again
#   mid-list), 20 s each. Log: $LOG. CSIM_DEFINES
#   passes through (e.g. -DWARM_RESTART=1).
#   (default build-atari/quickpick_rotation.log). Exit 0 only if every boot passed.
set -u
cd "$(dirname "$0")"
ROUNDS=1
PERIOD=20
while getopts "n:p:" o; do
    case $o in
        n) ROUNDS=$OPTARG ;;
        p) PERIOD=$OPTARG ;;
        *) sed -n '2,13p' "$0"; exit 2 ;;
    esac
done
shift $((OPTIND - 1))
CONFIGS=("$@")
[ ${#CONFIGS[@]} -eq 0 ] && CONFIGS=(SDX_CSIM_BUS_AUTO BANKTEST CONAN BASIC SDX_CSIM_BUS_AUTO HELLO_CART SDX_CSIM_BUS SDX_XL STRESS TBASIC WOLFENSTEIN JOUST XDOS)
LOG=${LOG:-build-atari/quickpick_rotation.log}
mkdir -p "$(dirname "$LOG")"

# The first boot is the first configuration (BOOT_CONFIG); each later one is
# chosen and rebooted into PERIOD s after the one before.
seq=()
for ((r = 0; r < ROUNDS; r++)); do
    for c in "${CONFIGS[@]}"; do seq+=("$c"); done
done
cmds=""
t=$PERIOD
for ((i = 1; i < ${#seq[@]}; i++)); do
    cmds+="@$t config current ${seq[$i]};@$t config reselect;@$((t + 1)) reboot;"
    t=$((t + PERIOD))
done
runsec=$((t + 5))
echo "quickpick_rotation: ${#seq[@]} boots, ${PERIOD} s each, ${runsec} s emulated; log $LOG"

# BOOT_CONFIG= (empty): the Sidecar boots the web root's config/current, which
# "config current" then changes (a set BOOT_CONFIG overrides every boot).
CUR=webfs/spiffs/config/current
mkdir -p "$(dirname "$CUR")"
[ -f "$CUR" ] && cp "$CUR" "$CUR.rotation-saved"
echo "${seq[0]}" > "$CUR"
. ../../tools/export_build_env.sh > /dev/null 2>&1
timeout $((runsec * 20 + 600)) env BUS_CYCLE=1 BOOT_CONFIG= CSIM_SIDECAR_CMD="$cmds" \
    RUN_SEC=$runsec ./run.sh < /dev/null > "$LOG" 2>&1
rc=$?
if [ -f "$CUR.rotation-saved" ]; then mv "$CUR.rotation-saved" "$CUR"; else rm -f "$CUR"; fi

# Split the log at each "boot config:" line of main's and judge each boot.
python3 - "$LOG" "$rc" "${seq[@]}" <<'EOF'
import os, re, sys
log, rc, want = sys.argv[1], int(sys.argv[2]), sys.argv[3:]

def cfg(name, depth=0):
    """CART and D1 of spiffs/config/<name>.cfg, BASE= followed."""
    d = {}
    path = os.path.join('../../spiffs/config', name + '.cfg')
    if depth > 4 or not os.path.exists(path):
        return d
    for l in open(path):
        m = re.match(r'\s*([A-Z0-9_]+)=(.*?)\s*$', l)
        if m:
            d[m.group(1)] = m.group(2).strip('"')
    if 'BASE' in d:
        base = cfg(d.pop('BASE'), depth + 1)
        base.update(d)
        d = base
    return d

def image(spec):
    """An image spec's file name ('sidecar!/d1.atr.gz,direct' -> 'd1.atr.gz')."""
    spec = spec.split(',')[0]
    if spec.startswith('sidecar!'):
        spec = spec[len('sidecar!'):]
    return os.path.basename(spec)
lines = open(log, errors='replace').read().splitlines()
starts = [i for i, l in enumerate(lines) if l.startswith('Sidecar: boot config: ')]   # one per boot
done = next((l for l in lines if l.startswith('DONE ')), None)
cim = [i for i, l in enumerate(lines) if 'CIM encountered' in l]
# Each reboot's outcome, in order: the k-th ends boot k (the Sidecar prints
# the next configuration at "config reselect", before the reboot).
# (a warm restart that falls back to a reset logs "bank select changes"
# after its "parked", which a busy link may lose: one outcome either way)
outcomes = []
for l in lines:
    if 'bank select changes' in l and outcomes and outcomes[-1] == 'parked':
        continue
    if 'WARM_RESTART: the 6502 parked' in l:
        outcomes.append('parked')
    elif 'main parked the 6502 (RebootReady)' in l or 'bank select changes' in l:
        outcomes.append(True)
    elif 'no RebootReady from main' in l:
        outcomes.append(False)
outcomes = [o is not False for o in outcomes]
fails = 0
for k, w in enumerate(want):
    if k >= len(starts):
        print(f'boot {k + 1:2} {w:14} NEVER BOOTED'); fails += 1; continue
    a, b = starts[k], (starts[k + 1] if k + 1 < len(starts) else len(lines))
    seg = lines[a:b]
    got = re.search(r'boot config: (\S+)', lines[a]).group(1)
    io = sum(1 for l in seg if re.search(r'\d\d:\d\d:\d\d io: ', l))
    c = [i for i in cim if a <= i < b]
    conf = cfg(w)
    cart, d1 = image(conf.get('CART', '')), image(conf.get('D1', ''))
    carts = [l for l in seg if 'AtariCart::open' in l or re.search(r"cartImage[ =]'", l)]
    cartOk = (any(cart in l for l in carts) if cart else not any('AtariCart::open' in l for l in seg))
    d1Ok = (not d1 or ':' in d1 or any(re.search(r"D1: '[^']*" + re.escape(d1), l) for l in seg))
    built = cartOk and d1Ok
    if k + 1 < len(want):   # alive: it took the reboot's PBI interrupt
        alive = k < len(outcomes) and outcomes[k]
    else:
        alive = bool(done) and re.match(r'DONE\s+\S+\s+[0-9]', done) is not None
    caught = alive
    ok = got == w and built and alive and not c
    fails += not ok
    print(f'boot {k + 1:2} {w:14} {"ok  " if ok else "FAIL"} booted {got}, {"built" if built else "NOT BUILT (cart " + ("ok" if cartOk else "WRONG") + ", D1 " + ("ok" if d1Ok else "WRONG") + ")"}, {"alive" if alive else "NOT ALIVE"}, '
          f'{io} io lines{", CIM at line " + str(c[0]) if c else ""}')
warm = sum(1 for l in lines if 'WARM_RESTART: the 6502 parked' in l)
resets = sum(1 for l in lines if l.startswith('csim: main reboot: setup() again'))
print(f'{len(starts)} boots seen ({warm} by warm restart, {resets} by a reset of main); {done or "no DONE"}; '
      f'run.sh exit {rc}')
bad = fails or rc != 0 or not done or not re.match(r'DONE\s+\S+\s+[0-9]', done)
print('PASS' if not bad else f'FAIL ({fails} boots failed)')
sys.exit(1 if bad else 0)
EOF
