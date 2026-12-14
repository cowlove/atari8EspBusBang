# lockstress through each read path and the TX alignment, quiet gaps between
# (traffic alone: did the link come back whole?). Started by BENCH_LOCK.cfg.
sleep 20
lockstress read 60
sleep 20
lockstress hint 60
sleep 20
lockstress peek 60
sleep 20
lockstress align 60
batch bench_lock.bat
