#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>

namespace nwii::runtime {
    extern CPUContext* g_ctx_ptr;
    extern MMU* g_mmu;
    extern int g_ipc_interrupt_delay;
    extern uint64_t g_ipc_reply_due_tb;
    extern uint64_t g_ipc_reply_due_inst;
}

namespace nwii::runtime::hw {

static uint32_t ipc_arm_msg = 0;
static uint32_t ipc_arm_ctrl = 0;
static uint32_t ipc_ppc_ctrl = 0;
uint32_t ipc_ppc_msg = 0;

extern "C" int32_t handle_ios_ipc(nwii::runtime::CPUContext& ctx, uint32_t request_addr);

int32_t dispatch_ipc(CPUContext& ctx, uint32_t virt_addr) {
  int32_t result = handle_ios_ipc(ctx, virt_addr);
  ipc_arm_ctrl = 0x00000003;
  return result;
}

int32_t ipc_dispatch_request(CPUContext &ctx, uint32_t req_addr) {
  uint32_t virt_addr = req_addr;
  if ((virt_addr & 0xF0000000) == 0xC0000000) virt_addr = (virt_addr & 0x0FFFFFFF) | 0x80000000;
  if ((virt_addr & 0xF0000000) == 0xD0000000) virt_addr = (virt_addr & 0x0FFFFFFF) | 0x90000000;

  return dispatch_ipc(ctx, virt_addr);
}

void ipc_post_reply(uint32_t req_addr);
void hle_set_ipc_arm_msg(uint32_t req_addr) {
  ipc_arm_ctrl = 0x00000002;
  ipc_post_reply(req_addr);          // through the reply queue (local patch)
}



// Replies go out one at a time, like IOS does: Y2 (0x04) + ARM_MSG = the finished request. The PPC
// clears Y2 when it has read ARM_MSG; the next queued reply is posted then. Before this queue (local
// patch), a reply posted while handling another request (a USB interrupt read completed by an HCI
// command) was overwritten by that request's own reply, and the Bluetooth stack waited forever.
static std::deque<uint32_t> g_reply_queue;
bool g_ipc_trace_on = false;

static void post_next_reply() {
  if (g_reply_queue.empty() || (ipc_ppc_ctrl & 0x04))
    return;
  ipc_arm_msg = g_reply_queue.front() & 0x1FFFFFFF;
  g_reply_queue.pop_front();
  ipc_ppc_ctrl |= 0x04;
  g_ipc_interrupt_delay = 50;
}

void ipc_post_reply(uint32_t req_addr) {
  g_reply_queue.push_back(req_addr);
  post_next_reply();
}

void register_ipc(MMIODispatcher& dispatcher) {{
    dispatcher.register_region(0xCD000000, 0xCD00FFFF, 
        [](uint32_t addr) -> uint32_t {
            switch (addr & 0x00FFFFFF) {
            case 0x000000: return ipc_ppc_msg;
            case 0x000004: return ipc_ppc_ctrl;
            case 0x000008:
                if (g_ipc_trace_on)
                    std::cout << "[IPCTRACE] read ARM_MSG=0x" << std::hex << ipc_arm_msg
                              << " ctrl=0x" << ipc_ppc_ctrl << " queued=" << std::dec
                              << g_reply_queue.size() << "\n";
                return ipc_arm_msg;
            case 0x00000C: return ipc_arm_ctrl;
            default: return 0;
            }
        },
        [](uint32_t addr, uint32_t val) {
            switch (addr & 0x00FFFFFF) {
            case 0x000000: {
                ipc_ppc_msg = val;
                break;
            }
            case 0x000004: {
                uint32_t old_ctrl = ipc_ppc_ctrl;
                if (g_ipc_trace_on)
                    std::cout << "[IPCTRACE] ctrl write 0x" << std::hex << val << " (was 0x"
                              << ipc_ppc_ctrl << ") msg=0x" << ipc_ppc_msg << " queued="
                              << std::dec << g_reply_queue.size() << "\n";

                ipc_ppc_ctrl = (ipc_ppc_ctrl & ~0x30) | (val & 0x30);

                if (val & 0x01) {
                    
                    ipc_ppc_ctrl |= 0x01;
                    int32_t result = 0;
                    if (g_ctx_ptr) {
                        
                        result = ipc_dispatch_request(*g_ctx_ptr, ipc_ppc_msg);
                    }
                    std::cout << "[IPC] Request sent from PPC! result=" << result << "\n";
                    if (result != -0x70000001) { 
                        // acknowledge (Y1) and queue the reply (Y2)
                        ipc_ppc_ctrl &= ~0x01;
                        ipc_ppc_ctrl |= 0x02;
                        g_ipc_interrupt_delay = 50;
                        // File reads and writes take time on the console (NAND flash,
                        // roughly 16 MB/s here). Replying at once let the completion
                        // callback of a 1 MB save write run before the game's
                        // NANDWriteAsync call had returned; the call's return value
                        // then overwrote the result and the save was judged bad
                        // (local patch).
                        if (g_ctx_ptr) {
                            uint32_t rq = ipc_ppc_msg;
                            if ((rq & 0xF0000000) == 0xC0000000 || rq < 0x01800000) rq = (rq & 0x0FFFFFFF) | 0x80000000;
                            if ((rq & 0xF0000000) == 0xD0000000 || (rq >= 0x10000000 && rq < 0x14000000)) rq = (rq & 0x0FFFFFFF) | 0x90000000;
                            // No reply before the game has run a little further: an
                            // instant reply could land inside the SDK's async call,
                            // before it returned, and the call's "queued" result then
                            // overwrote the real one (a failed NANDOpenAsync read as
                            // success, or a done callback was waited on forever).
                            g_ipc_reply_due_inst = g_ctx_ptr->inst_count + 5000;
                            const uint32_t op = g_ctx_ptr->mmu.read32(rq);
                            if (op == 3 || op == 4) {
                                const uint64_t us = 50 + g_ctx_ptr->mmu.read32(rq + 0x10) / 16;
                                g_ipc_reply_due_tb = g_ctx_ptr->read_timebase() + us * g_ctx_ptr->tb_freq / 1000000;
                            }
                        }
                        uint32_t v = ipc_ppc_msg;
                        if ((v & 0xF0000000) == 0xC0000000) v = (v & 0x0FFFFFFF) | 0x80000000;
                        if ((v & 0xF0000000) == 0xD0000000) v = (v & 0x0FFFFFFF) | 0x90000000;
                        ipc_post_reply(v);
                    } else {

                        

                        // request left open (e.g. /dev/stm/eventhook): IOS only acknowledges it
                        // (Y1, 0x02); the reply bit (Y2, 0x04) comes later when it completes.
                        // Setting 0x04 here made the SDK handle a bogus reply and never see the
                        // acknowledge, so its request queue stalled (local patch)
                        ipc_ppc_ctrl &= ~0x01;
                        ipc_ppc_ctrl |= 0x02;
                        g_ipc_interrupt_delay = 50;
                    }
                }

                if (val & 0x04) { ipc_ppc_ctrl &= ~0x04; post_next_reply(); }
                if (val & 0x02) ipc_ppc_ctrl &= ~0x02; 
                if (val & 0x08) ipc_ppc_ctrl &= ~0x08; 
                (void)old_ctrl;
                break;
            }

            case 0x00000C: {
                ipc_arm_ctrl &= ~(val & 0x03);
                if (!(ipc_arm_ctrl & 3)) {
                    if (NWII_ENV_FLAG("NWII_SAMPLE") && (pi_intsr & 0x4000)) {
                        static int n = 0;
                        if (n++ < 60)
                            std::cout << "[IPC] armctrl write 0x" << std::hex
                                      << val << " swallows pending irq\n" << std::dec;
                    }
                    clear_pi_interrupt(0x00004000);
                }
                break;
            }
            } 
        }
    );
    dispatcher.register_region(0x0D000000, 0x0D00FFFF, 
        [&dispatcher](uint32_t a) { return dispatcher.read32(a | 0xC0000000); },
        [&dispatcher](uint32_t a, uint32_t v) { dispatcher.write32(a | 0xC0000000, v); }
    );
}}

} 
