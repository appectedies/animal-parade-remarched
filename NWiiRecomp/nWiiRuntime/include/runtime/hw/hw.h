#pragma once
#include <vector>
#include "runtime/hw/mmio_dispatcher.h"
#include <cstdint>
#include <cstddef>
#include <atomic>

namespace nwii::runtime {
uint64_t get_os_time();
}

namespace nwii::runtime::hw {

extern std::atomic<uint32_t> pi_intsr;
extern std::atomic<uint32_t> pi_intmr;
extern std::atomic<uint32_t> g_pe_sr;       
extern int g_di_interrupt_delay; 

inline void trigger_pi_interrupt(uint32_t mask) {
  pi_intsr.fetch_or(mask, std::memory_order_relaxed);
}
inline void clear_pi_interrupt(uint32_t mask) {
  pi_intsr.fetch_and(~mask, std::memory_order_relaxed);
}

void vi_trigger_interrupt();
void ipc_post_reply(uint32_t req_addr); 
extern bool g_ipc_trace_on; // NWII_IPCTRACE=<s>: trace IPC traffic after s seconds
void ai_update();
void dsp_trigger_interrupt();

int dsp_pending_os_interrupt();
void di_tick();  

// the game's finished audio (hw_dsp.cpp); pad: silence for frames not ready yet
size_t dsp_audio_pull(int16_t* out, size_t frames, bool pad = true);
size_t dsp_audio_backlog();  // frames made and not yet taken
void pe_signal_token(uint32_t token, bool raise_interrupt); 
void pe_finish_now();  // (at once, whatever the parser holds back)
void pe_signal_finish();                                    
// While deferred, finish/token signals from the FIFO parser are queued and
// raised only when deferral ends (after the batch has been drawn), so the game
// can't reuse textures or vertex buffers the renderer hasn't read yet.
void pe_defer_signals(bool on);
// Ends the holding back like pe_defer_signals(false), but hands the held signals over instead of
// raising them: for pe_raise_signals, once their batch is decoded (parsing runs a batch ahead).
struct DeferredSignal { uint32_t token; int kind; };
std::vector<DeferredSignal> pe_take_signals();
void pe_raise_signals(const std::vector<DeferredSignal>& held);

void register_pi(MMIODispatcher &dispatcher);

void pi_fifo_get(uint32_t &base, uint32_t &end, uint32_t &wptr);
void pi_fifo_set_wptr(uint32_t wptr);

uint32_t cp_fifo_base_reg();
void register_pe(MMIODispatcher &dispatcher);
void register_vi(MMIODispatcher &dispatcher);
void register_dsp(MMIODispatcher &dispatcher);
void register_ai(MMIODispatcher &dispatcher);
void register_di(MMIODispatcher &dispatcher);
void register_ipc(MMIODispatcher &dispatcher);

void register_all_hw(MMIODispatcher &dispatcher);

} 