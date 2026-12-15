# WDT_TEST.cfg: the service loop hung after 30 s of traffic; the watchdog
# should panic the Sidecar 120 s later. "hang yes" for the unmasked hang.
sleep 30
hang masked yes
