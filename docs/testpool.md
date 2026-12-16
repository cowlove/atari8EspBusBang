# The test pool: what is where

Update this table whenever hardware moves between slots (and say when). Slot N is the checkout `~/src/atari8EspBusBang.N` on a24 (miner6 until 2026-12-01), with its own `tools/config` (untracked): the ports there (by-id, so by the ESP32's MAC) and the Tasmota plug follow whatever is cabled to that slot. After a move, check that the slot's `tools/config` still names the boards and plug now there, and that `tools/testpool_run.sh`'s line for the slot matches (`-net` with a Sidecar, `-DBOARD_VERSION=2` for a v2 board).

Last moved: 2026-11-30, evening: the new 130XE went to .5 and .5's 130XE to .7, .7's main board is now FC:01:2C:2D:89:C8, and the logic-analyzer adapter cards came off .5 and .7 (with them in, .7 wouldn't boot). Before that, the same day (cleaned up: .1/.2 standalone v1 on 800XLs, .3/.4 Sidecar v2 on 600XLs, .5 standalone v1 on a 130XE, .6 Sidecar on a v1 board on a 130XE, .7 new: standalone v1 on a 130XE). Ports and plugs read from each slot's `tools/config` on 2026-11-30.

| Slot | Atari | Main board (version) | Main MAC (`PORT`) | Sidecar MAC (`SIDECAR_PORT`) | Plug (`TAS`) | Notes |
|---|---|---|---|---|---|---|
| .1 | 800XL | v1 | FC:01:2C:2D:56:6C | none | tasmota_9575F5 | the analog sampler (a classic ESP32, `tools/ascope_esp32/`, `ASCOPE`) was here 2026-12-11 to 2026-12-16; the user removed it 2026-12-16: no sampler on any slot now |
| .2 | 800XL | v1 | E8:F6:0A:CE:2C:B4 | none | tasmota_71D51D | loses a parked 6502 to D5 unless the park is D5-proof (AGENTS.md) |
| .3 | 600XL | v2 (carrier) | E8:F6:0A:D1:CC:B0 | 7C:4F:AD:BD:0B:FC | tasmota_955168 | its Sidecar samples the bus (REBOOT_TIMELINE) |
| .4 | 600XL | v2 (carrier) | E8:F6:0A:CE:C0:74 | 98:C3:77:A1:92:14 | tasmota_955870 | |
| .5 | 130XE (the new one, 2026-11-30) | v1 | FC:01:2C:2D:89:50 | none | tasmota_667941 | the slot has a history of flakiness; 2 A supply since 2026-11-18 |
| .6 | 130XE | v1, bodged (only the link wired to the Sidecar) | FC:01:2C:2D:85:58 | 68:9D:D2:C2:FE:74 | tasmota_972A4E | the Sidecar can't sample the bus; main's USB console is gone (GPIO19 is the link): reach main through the Sidecar |
| .7 | 130XE (.5's until 2026-11-30) | v1 | FC:01:2C:2D:89:C8 | none | tasmota_8B7B70 | slot new 2026-11-30; no logic-analyzer adapter (`BUSA` in `tools/config` names an analyzer that isn't on the bus) |

Columns worth adding when known: each Atari's own identity (serial, label, mods such as a RAM upgrade or a FujiNet), its OS revision, and the power supply.
