#!/bin/bash
# The quick-pick rotation on a test-pool machine (2026-12-12; the hardware
# twin of csim/a800/quickpick_rotation.sh; docs/WARM_RESTART.md): one run of
# main built -DWARM_RESTART=1 (through the slot's run loop, as a one-shot:
# stash/testpool_oneshot, tools/testpool_run.sh), Boot now through a list of
# configurations from here: the Sidecar's web console gets "config current
# X", "config reselect", "reboot" every PERIOD s. Each boot is judged from the
# run's capture: main built its configuration (its cartridge and D1 lines
# against the .cfg), its 6502 took the next reboot's PBI interrupt (alive),
# no failure DONE; and how each reboot went (warm, or a reset of main).
#
# Usage: quickpick_rotation_hw.sh SLOT [-p PERIOD] [-a "BOOT ARGS"] [CONFIG...]
#   SLOT: the checkout's number (~/src/atari8EspBusBang.SLOT); its
#     tools/config's NET_HOST (else SIDECAR_HOST) is the Sidecar.
#   -p: seconds per boot (default 30). -a: boot.sh's extra arguments
#     (default "-DBOARD_VERSION=2"; -DWARM_RESTART=1 -DHOT_CACHE_TRAP=1
#     -DSCREEN_TEXT_LOG=1 are always added).
#   Halts the slot's current run (tools/halt.sh) to start: the slot's own
#   line resumes after the one-shot run. Exit 0 only if every boot passed.
set -u
SLOT=$1; shift
PERIOD=30
ARGS="-DBOARD_VERSION=2"
while getopts "p:a:" o; do
    case $o in
        p) PERIOD=$OPTARG ;;
        a) ARGS=$OPTARG ;;
        *) sed -n '2,20p' "$0"; exit 2 ;;
    esac
done
shift $((OPTIND - 1))
CONFIGS=("$@")
[ ${#CONFIGS[@]} -eq 0 ] && # Configurations a warm restart boots (not STRESS_MC: its MegaCart needs a
# reset of main and the sled; not HELLO: its 10 s watchdog, never fed, ends
# any run; not DOSX: it doesn't boot); spiffs/config/quickpick_stress.bat's list.
CONFIGS=(SDX_AUTO BANKTEST BASIC SDX_AUTO HELLO_CART SDX_XL STRESS TBASIC)
D=~/src/atari8EspBusBang.$SLOT
[ -d "$D" ] || { echo "no checkout $D"; exit 2; }
HOST=$(grep -h '^NET_HOST=\|^SIDECAR_HOST=' "$D/tools/config" | head -1 | cut -d= -f2 | sed 's/#.*//' | tr -d '" ')
[ -n "$HOST" ] || { echo "no NET_HOST/SIDECAR_HOST in $D/tools/config"; exit 2; }
for c in "${CONFIGS[@]}"; do
    [ -f "$D/spiffs/config/$c.cfg" ] || { echo "no configuration $c"; exit 2; }
done
N=${#CONFIGS[@]}
RUNSEC=$((N * PERIOD + 60))
echo "quickpick_rotation_hw: .$SLOT (Sidecar $HOST): $N boots, $PERIOD s each, a $RUNSEC s run"

# The one-shot run, then the current run halted so the loop starts it.
echo "tools/boot.sh -sc -p -t $RUNSEC -bc ${CONFIGS[0]} -DWARM_RESTART=1 -DHOT_CACHE_TRAP=1 -DSCREEN_TEXT_LOG=1 $ARGS" \
    > "$D/stash/testpool_oneshot"
before=$(ls -t "$D"/stash/*.mainapp.output 2>/dev/null | head -1)
for i in 1 2 3; do
    [ -n "$before" ] && grep -aq '^DONE' "$before" && break
    (cd "$D" && tools/halt.sh > /dev/null 2>&1)
    sleep 15
done
echo "the slot's run ended: $( [ -n "$before" ] && grep -a '^DONE' "$before" | cut -c1-50)"
until f=$(ls -t "$D"/stash/*.mainapp.output 2>/dev/null | head -1) && [ "$f" != "$before" ] && \
      grep -aq 'DWARM_RESTART=1' "$f" 2>/dev/null; do
    [ -f "$D/stash/testpool_oneshot" ] || sleep 5
    sleep 5
done
echo "the one-shot run: $(basename "$f")"
t=0
# Booted: the sled let the 6502 go (an io: line needs SIO, which a cartridge
# or an idle prompt may never make).
until grep -aq ' io: \|the stub let go' "$f" || grep -aq '^DONE' "$f" || [ $t -ge 600 ]; do sleep 5; t=$((t + 5)); done
grep -aq '^DONE' "$f" && echo "it ended before it booted"
sleep 5
echo "booted (the sled let the 6502 go); the rotation starts"

for ((i = 1; i < N; i++)); do
    sleep "$PERIOD"
    grep -aq '^DONE' "$f" && { echo "the run ended early"; break; }
    c=${CONFIGS[$i]}
    printf 'config current %s\nconfig reselect\nreboot\n' "$c" | \
        curl -s -f --max-time 10 --data-binary @- "http://$HOST/console/cmd" > /dev/null \
        && echo "$(date -u +%T) boot $((i + 1)): $c" || echo "$(date -u +%T) boot $((i + 1)): $c: the Sidecar's console didn't take it"
done
until grep -aq '^DONE' "$f"; do sleep 10; done
sleep 20   # the capture's tail

python3 - "$f" "$D/spiffs/config" "${CONFIGS[@]}" <<'EOF'
import os, re, sys
log, cfgdir, want = sys.argv[1], sys.argv[2], sys.argv[3:]
lines = open(log, errors='replace').read().splitlines()

def cfg(name, depth=0):
    d = {}
    path = os.path.join(cfgdir, name + '.cfg')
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
    spec = spec.split(',')[0]
    if spec.startswith('sidecar!'):
        spec = spec[len('sidecar!'):]
    return os.path.basename(spec)

# The Sidecar's line as it serves a configuration: one per boot.
starts = [i for i, l in enumerate(lines) if re.search(r'boot config: \S+ \(.*\), \d+ bytes for main', l)]
# The first boot's line comes before the capture starts (the Sidecar serves
# it at its own start): its boot starts at the top.
if want and (not starts or re.search(r'boot config: (\S+)', lines[starts[0]]).group(1) != want[0]):
    starts = [0] + starts
done = next((l for l in lines if re.match(r'^(\[\d{5}\] )?DONE ', l)), None)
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
        print(f'boot {k + 1:2} {w:12} NEVER BOOTED'); fails += 1; continue
    a, b = starts[k], (starts[k + 1] if k + 1 < len(starts) else len(lines))
    seg = lines[a:b]
    m = re.search(r'boot config: (\S+)', lines[a])
    got = m.group(1) if m and a else want[0]
    io = sum(1 for l in seg if re.search(r'\d\d:\d\d:\d\d io: ', l))
    conf = cfg(w)
    cart, d1 = image(conf.get('CART', '')), image(conf.get('D1', ''))
    cartOk = (any(cart in l for l in seg if 'cart' in l.lower()) if cart
              else not any('AtariCart::open' in l for l in seg))
    d1Ok = (not d1 or ':' in d1 or any(re.search(r"D1: '[^']*" + re.escape(d1), l) for l in seg))
    # Alive: the 6502 took this boot's reboot (its PBI interrupt), seen in the
    # next boot's stretch (the Sidecar prints the next configuration at
    # "config reselect", before the reboot): main's lines or the Sidecar's
    # own (main's can be lost on a busy link), not a counted list.
    if k + 1 < len(want):
        nxt = lines[b:starts[k + 2] if k + 2 < len(starts) else len(lines)] if k + 1 < len(starts) else []
        alive = any(x in l for l in nxt for x in ('the 6502 parked', 'restarts warm (WarmRestart)',
                    'main parked the 6502 (RebootReady)', 'bank select changes')) \
            and not any('no RebootReady from main' in l for l in nxt)
    else:
        alive = bool(done) and re.search(r'DONE\s+\S+\s+[0-9]', done) is not None
    # The first boot's lines (its configuration, cartridge and mounts) can
    # come before the capture starts: nothing to judge its build by.
    # (the cartridge's open is among main's first lines: judged only if seen)
    unseen = k == 0 and not any('AtariCart::open' in l or 'cartImage' in l for l in seg)
    if unseen:
        cartOk = True
    ok = got == w and cartOk and d1Ok and alive
    fails += not ok
    built = (("built (its cartridge line before the capture)" if unseen else "built") if cartOk and d1Ok else
             "NOT BUILT (cart " + ("ok" if cartOk else "WRONG") + ", D1 " + ("ok" if d1Ok else "WRONG") + ")")
    print(f'boot {k + 1:2} {w:12} {"ok  " if ok else "FAIL"} booted {got}, {built}, '
          f'{"alive" if alive else "NOT ALIVE"}, {io} io lines')
warm = sum(1 for l in lines if 'WARM_RESTART: the 6502 parked' in l)
resets = sum(1 for l in lines if 'Sidecar: main booted:' in l) - 1
print(f'{len(starts)} boots seen ({warm} by warm restart, {resets} by a reset of main); {done or "no DONE"}')
for l in lines:
    if 'WARM_RESTART: internal heap' in l:
        print('  ' + l.strip()[:150])
bad = fails or not done or not re.search(r'DONE\s+\S+\s+[0-9]', done)
print(('PASS' if not bad else f'FAIL ({fails} boots failed)') + f'; log {log}')
sys.exit(1 if bad else 0)
EOF
