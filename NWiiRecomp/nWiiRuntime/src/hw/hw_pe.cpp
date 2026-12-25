#include <utility>
#include "runtime/hw/hw.h"
#include "runtime/cpu_context.h"
#include <mutex>
#include <iostream>
#include <atomic>
#include <vector>
#include <cstdlib>

namespace nwii::runtime {
extern CPUContext *g_ctx_ptr;
}

namespace nwii::runtime::hw {

// PE control register (0xCC00100A), Dolphin UPECtrlReg: bit 0 = token



static std::atomic<uint32_t> g_pe_ctrl = 0; 
static std::atomic<bool> g_pe_token_pending = false;
static std::atomic<bool> g_pe_finish_pending = false;

std::atomic<uint32_t> g_pe_sr = 0;



std::atomic<uint32_t> g_pe_token = 0;

// PI lines follow (pending && enabled), like Dolphin's UpdateInterrupts.
static void pe_update_interrupts() {
    g_pe_sr = (g_pe_token_pending ? 0x04u : 0u) | (g_pe_finish_pending ? 0x08u : 0u);
    if (g_pe_token_pending && (g_pe_ctrl & 0x01))
        trigger_pi_interrupt(0x200); 
    else
        clear_pi_interrupt(0x200);
    if (g_pe_finish_pending && (g_pe_ctrl & 0x02))
        trigger_pi_interrupt(0x400); 
    else
        clear_pi_interrupt(0x400);
}

void register_pe(MMIODispatcher &dispatcher) {
    dispatcher.register_region(0xCC001000, 0xCC0010FF,
        [](uint32_t addr) -> uint32_t {

            
            if (addr == 0xCC00100A)
                return g_pe_ctrl.load();
            
            if (addr == 0xCC00100E)
                return g_pe_token & 0xFFFF;
            return 0;
        },
        [](uint32_t addr, uint32_t val) {
            if (addr == 0xCC00100A) {
                if (NWII_ENV_FLAG("NWII_SAMPLE")) {
                    static int n = 0;
                    if (n++ < 12)
                        std::cout << "[PE] ctrl write @" << std::hex << addr
                                  << " val=0x" << val << std::dec << "\n";
                }
                if (val & 0x04) g_pe_token_pending = false;
                if (val & 0x08) g_pe_finish_pending = false;
                g_pe_ctrl = val & 0x03;
                pe_update_interrupts();
            }
        }
    );
}



// Signals queued while deferred, in order: {token, kind} with kind 0 = token,
// 1 = token with interrupt, 2 = finish. The parser thread defers and releases, and queues its
// own signals; the GL thread signals too (a draw-time EFB copy, BP 0x52, signals finish) and
// may do so while the parser has deferral on - so the queue is locked. (Unlocked, the two
// threads' push_backs corrupted the heap about once in 25 starts: "double free or corruption".)
static std::mutex s_defer_m;
static bool s_defer = false;
static std::vector<DeferredSignal> s_deferred;

static void raise_token(uint32_t token, bool raise_interrupt) {
    static std::atomic<int> n{0};
    if (n++ < 6)
        std::cout << "[PE] token 0x" << std::hex << token << (raise_interrupt ? " +int" : "") << std::dec << "\n";
    g_pe_token = token;
    if (raise_interrupt) {
        g_pe_token_pending = true;
        pe_update_interrupts();
    }
}

static void raise_finish() {
    static std::atomic<int> n{0};
    if (n++ < 6)
        std::cout << "[PE] finish\n";
    g_pe_finish_pending = true;
    pe_update_interrupts();
}

void pe_finish_now() { raise_finish(); }

void pe_defer_signals(bool on) {
    static const bool no_defer = std::getenv("NWII_NODEFER") != nullptr;
    std::vector<DeferredSignal> held;
    {
        std::lock_guard<std::mutex> lk(s_defer_m);
        s_defer = on && !no_defer;
        if (on) return;
        held.swap(s_deferred);
    }
    pe_raise_signals(held);
}

std::vector<DeferredSignal> pe_take_signals() {
    std::lock_guard<std::mutex> lk(s_defer_m);
    s_defer = false;
    return std::exchange(s_deferred, {});
}

void pe_raise_signals(const std::vector<DeferredSignal> &held) {
    for (const auto &d : held) {
        if (d.kind == 2) raise_finish();
        else raise_token(d.token, d.kind == 1);
    }
}

void pe_signal_token(uint32_t token, bool raise_interrupt) {
    {
        std::lock_guard<std::mutex> lk(s_defer_m);
        if (s_defer) { s_deferred.push_back({token, raise_interrupt ? 1 : 0}); return; }
    }
    raise_token(token, raise_interrupt);
}

void pe_signal_finish() {
    {
        std::lock_guard<std::mutex> lk(s_defer_m);
        if (s_defer) { s_deferred.push_back({0, 2}); return; }
    }
    raise_finish();
}

} 
