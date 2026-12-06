#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstring>
#include <algorithm>

namespace nwii::runtime {
    extern uint64_t get_os_time();
}

namespace nwii::runtime::hw {

// Audio interface (local rewrite of the register logic). AI_CR bits, from YAGCD / Dolphin:
//   0x01 PSTAT play, 0x02 AFR (1 = 48 kHz, 0 = 32 kHz), 0x04 AIINTMSK interrupt enable,
//   0x08 AIINT interrupt pending (write 1 to clear), 0x10 AIINTVLD, 0x20 SCRESET (write 1: sample
//   counter = 0), 0x40 RATE.
// The sample counter (0x08) runs from host time while PSTAT is set; reaching the interrupt timing
// value (0x0C) sets AIINT and, if enabled, raises PI cause 0x20 (AI). The SDK's AIInit waits for this
// counter to move, so it must advance. The registers live at 0xCC006C00 and at the Hollywood mirror
// 0xCD006C00 that Wii games use.
static uint32_t ai_cr = 0;
static uint32_t ai_vr = 0;
static uint32_t ai_scnt = 0;          // counter value at ai_start_time
static uint32_t ai_it = 0;
static uint64_t ai_start_time = 0;    // microseconds

static uint32_t ai_rate() { return (ai_cr & 0x02) ? 48000 : 32000; }

static uint32_t ai_counter() {
    if (!(ai_cr & 0x01)) return ai_scnt;
    uint64_t us = nwii::runtime::get_os_time() - ai_start_time;
    return ai_scnt + (uint32_t)(us * ai_rate() / 1000000);
}

static void ai_rebase() {               // fold elapsed samples in before the rate or play state changes
    ai_scnt = ai_counter();
    ai_start_time = nwii::runtime::get_os_time();
}

// AIINT fires once, when the counter reaches the timing value (not again while it stays past it:
// that re-raised the interrupt right after every acknowledge and starved the game)
static uint32_t ai_last_count = 0;
static void ai_check_interrupt() {
    uint32_t now = ai_counter();
    uint32_t before = ai_last_count;
    ai_last_count = now;
    if (!(ai_cr & 0x01) || ai_it == 0) return;
    if (before < ai_it && now >= ai_it) {
        ai_cr |= 0x08;
        if (ai_cr & 0x04) trigger_pi_interrupt(0x20);
    }
}

static uint32_t ai_read(uint32_t addr) {
    ai_check_interrupt();
    switch (addr & 0xFF) {
    case 0x00: return ai_cr;
    case 0x04: return ai_vr;
    case 0x08: return ai_counter() & 0x7FFFFFFF;
    case 0x0C: return ai_it;
    default: return 0;
    }
}

static void ai_write(uint32_t addr, uint32_t val) {
    switch (addr & 0xFF) {
    case 0x00: {
        ai_rebase();
        if (val & 0x08) { ai_cr &= ~0x08u; clear_pi_interrupt(0x20); }
        if (val & 0x20) { ai_scnt = 0; ai_last_count = 0; }
        ai_cr = (ai_cr & 0x08) | (val & ~0x28u);
        break;
    }
    case 0x04: ai_vr = val; break;
    case 0x08: ai_scnt = val; ai_last_count = val; ai_start_time = nwii::runtime::get_os_time(); break;
    case 0x0C: ai_it = val; break;
    }
}

void register_ai(MMIODispatcher& dispatcher) {{
    dispatcher.register_region(0xCC006C00, 0xCC006CFF, ai_read, ai_write);
    // Hollywood mirror: reached because hw_all.cpp registers ai before ipc (0xCD000000-0xCD00FFFF)
    dispatcher.register_region(0xCD006C00, 0xCD006CFF, ai_read, ai_write);
}}

} 
namespace nwii::runtime::hw {
void ai_update() {
    ai_check_interrupt();
}
}
