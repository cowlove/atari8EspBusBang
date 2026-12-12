# The quick-pick stress rotation (docs/WARM_RESTART.md): Boot now through the
# configurations, 40 s each, then again from the top, forever. Started by
# QUICKPICK_STRESS.cfg's BOOT_BATCH (at main's first BOOT COMPLETE), or typed:
# "batch quickpick_stress.bat"; stop it with "batch -abort". A build with
# -DWARM_RESTART=1 restarts main warm (STRESS_MC's cartridge, and the step
# back from it, still reset main); without it each step is a safe reboot.
# (Not HELLO: its 10 s watchdog ends any run; not DOSX: it doesn't boot.)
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
sleep 40
config current STRESS_MC
config reselect
reboot
sleep 40
config current BASIC
config reselect
reboot
sleep 40
config current QUICKPICK_STRESS
config reselect
reboot
batch quickpick_stress.bat
