#pragma once

// -DBOARD_SELFTEST=1|2: a board's bring-up test, with the board OFF the
// Atari (main/boardSelftest.cpp). Run from setup() once the link is up, in
// place of the boot: main never attaches the bus, ends with
// "DONE <sec> 0 board self-test: PASS|FAIL ..." and then only serves the
// link. 2: skip the "something is attached" guard (a fixture whose inputs
// pull the lines low).
#if defined(BOARD_SELFTEST) && BOARD_SELFTEST && !defined(CSIM)
// Never returns; not [[noreturn]] to its callers, so the normal boot after
// the call stays in the image (the post-build checks look for core0Loop()).
void boardSelftestRun();
#endif
