#!/bin/bash
cd `dirname $0`
cd ..

TAIL=$1
if [ "$TAIL" == "" ]; then TAIL=20; fi
CRASHES=`ls -1tr stash/*.output | tail -${TAIL} | xargs egrep -l "DONE(.*)-[0-9]"`
for f in $CRASHES; do
	echo
	echo
	echo less `pwd`/$f
	egrep "(SCREENB)|(DONE)" $f
    grep "bmon hotspot " $f
    grep "en1" $f
    grep "ioCount" $f
done


