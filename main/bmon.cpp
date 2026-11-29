#ifdef CSIM
#include "csim.h"
#endif

#include "bmon.h"
#include "mmu.h"   // CORE1_HOT_BSS
#include "esp_attr.h"
#ifndef CSIM
#include <xtensa/core-macros.h>   // XTHAL_GET_CCOUNT
#endif

// The rings and heads are in core1Hot (mmu.h).
CORE1_HOT_BSS unsigned int bmonTail = 0;
CORE1_HOT_BSS unsigned int bmonRdTail = 0;
unsigned int bmonLaps = 0, bmonRdLaps = 0;
unsigned int bmonMax = 0;
unsigned int bmonWrHwm = 0, bmonRdHwm = 0;
uint8_t core0Phase = PH_LOOP;
uint16_t core0PhaseAddr = 0;
BmonMaxTag bmonWrMaxTag = {}, bmonRdMaxTag = {};
BmonDiscard bmonDiscards[kBmonDiscards] = {};
unsigned bmonDiscardN = 0;
CORE0_HOTSPOTS_ATTR __attribute__((noinline)) void bmonDiscardRecord(uint8_t site) {
    const unsigned head = bmonHead;
    bmonDiscards[bmonDiscardN++ % kBmonDiscards] =
        {bmonTail, head, (uint32_t)XTHAL_GET_CCOUNT(), core0PhaseAddr, core0Phase, site};
    bmonTail = head;
}
uint32_t bmonWrDepths[bmonDepthBuckets] = {}, bmonRdDepths[bmonDepthBuckets] = {};
uint32_t bmonWrLastDrain = 0, bmonRdLastDrain = 0;
#ifdef FAKE_SIO
bool bmonFakeWrBacklog = false, bmonFakeRdBacklog = false;
unsigned int bmonFakeWrHwm = 0, bmonFakeRdHwm = 0, bmonFakeLaps = 0, bmonFakeRdLaps = 0;
#endif
unsigned int mmuChangeBmonMaxEnd = 0;
unsigned int mmuChangeBmonMaxStart = 0;
