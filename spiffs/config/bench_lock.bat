# lockstress through each read path and the TX alignment, quiet gaps between
# (traffic alone: did the link come back whole?). Started by BENCH_LOCK.cfg.
# A lap is ~380 s, its first 80 s quiet: end a run in there (-t 420, 3460:
# n laps + 40 s), or main's last report and DONE are lost to the breaks and the
# run ends as "main silent" (2026-12-14).
sleep 80
lockstress read 60
sleep 20
lockstress hint 60
sleep 20
lockstress peek 60
sleep 20
lockstress align 60
batch bench_lock.bat
