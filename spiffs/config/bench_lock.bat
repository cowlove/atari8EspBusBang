# lockstress through each read path and the TX alignment, quiet gaps between
# (traffic alone: did the link come back whole?). Started by BENCH_LOCK.cfg.
# A lap is ~380 s, its first 80 s quiet: end a run in there (-t 420, 3460:
# n laps + 40 s), so the exit report isn't sent through lock breaks. (The breaks
# close main's log route; a8logSidecarReopen() opens it for the report.)
sleep 80
lockstress read 60
sleep 20
lockstress hint 60
sleep 20
lockstress peek 60
sleep 20
lockstress align 60
batch bench_lock.bat
