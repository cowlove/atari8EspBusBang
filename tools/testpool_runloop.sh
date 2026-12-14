#!/bin/bash

cd `dirname $0`
cd ..

# ^C ends the run and the loop: run_capture.sh handles the signal itself, so
# without this bash would go on to the next run.
trap 'echo "testpool_runloop.sh: stopped"; exit 130' INT
while sleep .1; do ./tools/testpool_run.sh; done
