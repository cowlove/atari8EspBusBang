# The quick-pick stress rotation (docs/WARM_RESTART.md): Boot now through the
# configurations, 40 s each, then again from the top, forever. Started by
# QUICKPICK_STRESS.cfg's BOOT_BATCH (at main's first BOOT COMPLETE), or typed:
# "batch quickpick_stress.bat"; stop it with "batch -abort". A build with
# -DWARM_RESTART=1 restarts main warm at every step; without it each step is
# a safe reboot. Only configurations a warm restart can boot: not STRESS_MC
# (its MegaCart needs core 1's other loop: a reset of main and the sled), not
# HELLO (its 10 s watchdog ends any run), not DOSX (it doesn't boot).
sleep 40
config current BANKTEST
config reselect
reboot
sleep 40
config current BASIC
config reselect
reboot
sleep 40
config current SDX_AUTO
config reselect
reboot
sleep 40
config current HELLO_CART
config reselect
reboot
sleep 40
config current SDX_XL
config reselect
reboot
sleep 40
config current STRESS
config reselect
reboot
sleep 40
config current TBASIC
config reselect
reboot
# Quick picks (as the QUICK PICK page's BOOT NOW, a disk set rotating), by
# bare name: the Sidecar's /sd, else /spiffs (put the images in a checkout's
# spiffs/ and -sc stages them; they're not in the repo: ~/atari-testdisks).
sleep 40
quickpick -r conan1.atr.gz
sleep 40
quickpick Castle_Wolfenstein.atr.gz
sleep 40
quickpick Joust.rom.gz
sleep 40
config current QUICKPICK_STRESS
config reselect
reboot
batch quickpick_stress.bat
