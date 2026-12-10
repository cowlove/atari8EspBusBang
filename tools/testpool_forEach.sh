#!/bin/bash
# Run a shell command line in each test-pool checkout, each in its own
# subshell, in order: ~/src/atari8EspBusBang.1, .2, ... up to the first number
# with no such directory (letter-suffixed clones, the bench pairs', aren't
# visited), e.g.
#   tools/testpool_forEach.sh "git checkout master && git pull && git submodule update --init"
for ((n = 1; ; n++)); do
    d=~/src/atari8EspBusBang.$n
    [[ -d "$d" ]] || break
    echo "== $d"
    ( cd "$d" && eval "$*" ) || echo "== $d: failed ($?)"
done
