# The quick-pick stress rotation for a machine without the halt line (a
# 130XE: its ECI HALT isn't RDY): quickpick_stress.bat without BANKTEST and
# SDX_XL (HALT_LINE=YES). Started by QUICKPICK_XE.cfg's BOOT_BATCH; stop it
# with "batch -abort". Every step a warm restart in a -DWARM_RESTART=1 build.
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
config current QUICKPICK_XE
config reselect
reboot
batch quickpick_xe.bat
