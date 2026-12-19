#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include "runtime/hw/hw.h"
#include "runtime/hw/mmio_dispatcher.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <string>

using namespace nwii::runtime;

namespace nwii::runtime {
uint64_t get_os_time();
}

uint64_t nwii::runtime::get_os_time() {
  auto now = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::microseconds>(
             now.time_since_epoch())
      .count();
}

namespace nwii::runtime {
bool g_trace_calls = []() {
  const char *env = std::getenv("NWII_TRACE_CALLS");
  return env && env[0] == '1';
}();

uint32_t g_watch_addr = []() -> uint32_t {
  const char *env = std::getenv("NWII_WATCH");
  return env ? (uint32_t)std::strtoul(env, nullptr, 16) : 0;
}();

extern CPUContext *g_ctx_ptr;

static uint32_t g_watch_ring[16][5];
static unsigned g_watch_ri = 0;

void watch_dump(const char *why) {
  if (!g_watch_ri) return;
  std::cout << "[Watch] " << why << ": the last writes to 0x" << std::hex << g_watch_addr
            << ", newest first (value pc lr srr0 r1):\n";
  for (unsigned k = 0; k < 16 && k < g_watch_ri; ++k) {
    const uint32_t *e = g_watch_ring[(g_watch_ri - 1 - k) % 16];
    std::cout << "[Watch]   0x" << e[0] << " 0x" << e[1] << " 0x" << e[2] << " 0x" << e[3]
              << " 0x" << e[4] << "\n";
  }
  std::cout << std::dec << std::flush;
}

void watch_hit(uint32_t addr, uint32_t value, int width) {
  CPUContext *c = g_ctx_ptr;
  // NWII_WATCH_ODD=1: keep the last 16 writes (value, pc, lr, the interrupted pc, r1) quietly and
  // print them when 0x80000004 is written, or on a jump into low
  // memory (watch_dump, from the interpreter) - a return address slot held 0x80000004 when the game
  // crashed
  static const bool odd = std::getenv("NWII_WATCH_ODD") != nullptr;
  if (odd) {
    g_watch_ring[g_watch_ri % 16][0] = value;
    g_watch_ring[g_watch_ri % 16][1] = c ? c->pc : 0;
    g_watch_ring[g_watch_ri % 16][2] = c ? c->lr : 0;
    g_watch_ring[g_watch_ri % 16][3] = c ? c->srr0 : 0;
    g_watch_ring[g_watch_ri % 16][4] = c ? c->gpr[1] : 0;
    ++g_watch_ri;
    if (value != 0x80000004 || width != 32) return;
    static int budget = 10;
    if (budget-- > 0) watch_dump("low value written");
    return;
  }
  std::cout << "[Watch] write" << width << " 0x" << std::hex << addr << " = 0x"
            << value;
  if (c) {
    std::cout << " pc=0x" << c->pc << " lr=0x" << c->lr;

    
    static const bool regs = std::getenv("NWII_WATCH_REGS") != nullptr;
    if (regs) {
      for (int r = 24; r <= 31; ++r)
        std::cout << " r" << std::dec << r << "=0x" << std::hex << c->gpr[r];
      std::cout << " r3=0x" << c->gpr[3] << " r4=0x" << c->gpr[4];
    }
  }
  std::cout << std::dec << "\n";
}


static std::set<uint32_t> g_trace_only = []() {
  std::set<uint32_t> s;
  const char *env = std::getenv("NWII_TRACE_ONLY");
  if (env) {
    std::string in(env);
    size_t p = 0;
    while (p < in.size()) {
      size_t c = in.find(',', p);
      if (c == std::string::npos) c = in.size();
      s.insert((uint32_t)std::strtoul(in.substr(p, c - p).c_str(), nullptr, 16));
      p = c + 1;
    }
  }
  return s;
}();

void note_null_call(uint32_t site, uint32_t lr) {
  static int n = 0;
  if (n++ < 20)
    std::cout << "[NullCall] no-op call through null ptr at site 0x" << std::hex
              << site << " lr=0x" << lr << std::dec << "\n";
}

void trace_call(uint32_t func_addr, CPUContext &ctx) {
  if (!g_trace_only.empty() && !g_trace_only.count(func_addr)) return;
  // NWII_TRACE_NONFINITE=1: only report calls whose f1 argument is inf/NaN,
  // with the float registers a caller typically builds it from.
  static const bool nonfinite = std::getenv("NWII_TRACE_NONFINITE") != nullptr;
  if (nonfinite) {
    if (std::isfinite(ctx.fpr[1])) return;
    static int n = 0;
    if (n++ > 20) return;
    std::cout << "[NONFINITE] 0x" << std::hex << func_addr << " lr=0x" << ctx.lr
              << std::dec << " f1=" << ctx.fpr[1];
    for (int r = 20; r < 32; r++) std::cout << " f" << r << "=" << ctx.fpr[r];
    std::cout << " r25=0x" << std::hex << ctx.gpr[25] << " r31=0x" << ctx.gpr[31]
              << std::dec << "\n";
    return;
  }
  // NWII_TRACE_MTX44=1: r3 is a 4x4 matrix (GXSetProjection); print its scale/offset terms.
  static const bool mtx44 = std::getenv("NWII_TRACE_MTX44") != nullptr;
  if (mtx44) {
    float m[8];
    for (int i = 0; i < 8; ++i) m[i] = ctx.mmu.read_f32(ctx.gpr[3] + 4 * i);
    std::cout << "[PROJ] lr=0x" << std::hex << ctx.lr << std::dec << " type=" << ctx.gpr[4]
              << " sx=" << m[0] << " tx=" << m[3] << " sy=" << m[5] << " ty=" << m[7] << "\n";
    return;
  }
  // NWII_TRACE_STACK=1: r3 is a 3x4 matrix (GXLoadPosMtxImm); print its translation and the
  // caller chain from the stack's back chain.
  static const bool stack = std::getenv("NWII_TRACE_STACK") != nullptr;
  if (stack) {
    // each distinct chain is printed once (with the first matrix that used it)
    static std::set<std::string> seen;
    std::string key;
    char buf[16];
    std::snprintf(buf, sizeof buf, "%x", ctx.lr); key = buf;
    uint32_t sp = ctx.gpr[1];
    for (int i = 0; i < 14 && sp >= 0x80000000u && sp < 0x81800000u; ++i) {
      sp = ctx.mmu.read32(sp);
      if (sp < 0x80000000u || sp >= 0x81800000u) break;
      std::snprintf(buf, sizeof buf, " %x", ctx.mmu.read32(sp + 4)); key += buf;
    }
    if (!seen.insert(key).second) return;
    std::cout << "[STK] tx=" << ctx.mmu.read_f32(ctx.gpr[3] + 12) << " ty="
              << ctx.mmu.read_f32(ctx.gpr[3] + 28) << " sx=" << ctx.mmu.read_f32(ctx.gpr[3])
              << " " << key << "\n";
    return;
  }
  // NWII_TRACE_TEXADDR=<hex>: with NWII_TRACE_ONLY=<GXLoadTexObj>, only report loads of the
  // texture whose image is at that physical address, with the caller chain and the callers'
  // saved r31 (usually their object), each distinct combination once.
  static const uint32_t texaddr = [] {
    const char *e = std::getenv("NWII_TRACE_TEXADDR");
    return e ? (uint32_t)std::strtoul(e, nullptr, 16) : 0u;
  }();
  if (texaddr) {
    const uint32_t img = (ctx.mmu.read32(ctx.gpr[3] + 0xC) & 0x1FFFFF) << 5;
    if (texaddr == 1) {  // =1: list each distinct image address once
      static std::set<uint32_t> imgs;
      if (imgs.insert(img).second) std::printf("[TEXIMG] %08X w3=%08X\n", img, ctx.mmu.read32(ctx.gpr[3] + 0xC));
      return;
    }
    if (img != (texaddr & 0x3FFFFFE0)) return;
    static std::set<std::string> seen;
    std::string key;
    char buf[40];
    std::snprintf(buf, sizeof buf, "lr=%x r31=%x r30=%x |", ctx.lr, ctx.gpr[31], ctx.gpr[30]);
    key = buf;
    uint32_t sp = ctx.gpr[1];
    for (int i = 0; i < 14 && sp >= 0x80000000u && sp < 0x81800000u; ++i) {
      sp = ctx.mmu.read32(sp);
      if (sp < 0x80000000u || sp >= 0x81800000u) break;
      std::snprintf(buf, sizeof buf, " %x", ctx.mmu.read32(sp + 4)); key += buf;
    }
    if (!seen.insert(key).second) return;
    std::cout << "[TEXCALL] " << key << "\n";
    return;
  }
  std::cout << "[CALL] 0x" << std::hex << func_addr << " lr=0x" << ctx.lr
            << " r3=0x" << ctx.gpr[3] << " r4=0x" << ctx.gpr[4] << " r5=0x"
            << ctx.gpr[5] << " r6=0x" << ctx.gpr[6] << " r7=0x" << ctx.gpr[7]
            << " r13=0x" << ctx.gpr[13] << " r1=0x" << ctx.gpr[1]
            << std::dec << "\n";
}
} 

static std::string read_guest_string(CPUContext &ctx, uint32_t addr) {
  std::string str;
  while (true) {
    uint8_t c = ctx.mmu.read8(addr++);
    if (c == 0)
      break;
    str += (char)c;
  }
  return str;
}

extern "C" void OSReport(CPUContext &ctx) {
  uint32_t format_addr = ctx.gpr[3];
  std::string format_str = read_guest_string(ctx, format_addr);

  std::string result;
  int arg_idx = 4;
  int fpr_idx = 1;

  for (size_t i = 0; i < format_str.length(); ++i) {
    if (format_str[i] == '%') {
      if (i + 1 < format_str.length() && format_str[i + 1] == '%') {
        result += '%';
        i++;
        continue;
      }

      std::string specifier = "%";
      i++;
      while (i < format_str.length() &&
             std::string("0123456789.-+ #hlz").find(format_str[i]) !=
                 std::string::npos) {
        specifier += format_str[i];
        i++;
      }

      if (i < format_str.length()) {
        char type = format_str[i];
        specifier += type;

        if (type == 'd' || type == 'i' || type == 'c') {
          char buf[64];
          std::snprintf(buf, sizeof(buf), specifier.c_str(),
                        (int32_t)ctx.gpr[arg_idx++]);
          result += buf;
        } else if (type == 'u' || type == 'x' || type == 'X' || type == 'p') {
          char buf[64];
          std::snprintf(buf, sizeof(buf), specifier.c_str(),
                        (uint32_t)ctx.gpr[arg_idx++]);
          result += buf;
        } else if (type == 's') {
          uint32_t str_ptr = ctx.gpr[arg_idx++];
          if (str_ptr != 0)
            result += read_guest_string(ctx, str_ptr);
          else
            result += "(null)";
        } else if (type == 'f') {
          char buf[64];
          if (fpr_idx <= 8)
            std::snprintf(buf, sizeof(buf), specifier.c_str(),
                          ctx.fpr[fpr_idx++]);
          else
            std::snprintf(buf, sizeof(buf), "[float_spilled]");
          result += buf;
        } else {
          result += specifier;
        }
      }
    } else {
      result += format_str[i];
    }
  }
  std::cout << "[OSReport] [LR:0x" << std::hex << ctx.lr << std::dec << "] " << result;
}

namespace nwii::runtime {
uint32_t HW_Reg_Read32(uint32_t addr) {
  if ((addr & 0xFF000000) != 0xCD000000 && (addr & 0xFF000000) != 0x0D000000) {
    addr = (addr & 0x00FFFFFF) | 0xCC000000;
  }
  return MMIODispatcher::get().read32(addr);
}
uint16_t HW_Reg_Read16(uint32_t addr) {
  if ((addr & 0xFF000000) != 0xCD000000 && (addr & 0xFF000000) != 0x0D000000) {
    addr = (addr & 0x00FFFFFF) | 0xCC000000;
  }
  return MMIODispatcher::get().read16(addr);
}
void HW_Reg_Write32(uint32_t addr, uint32_t val) {
  if ((addr & 0xFF000000) != 0xCD000000 && (addr & 0xFF000000) != 0x0D000000) {
    addr = (addr & 0x00FFFFFF) | 0xCC000000;
  }
  MMIODispatcher::get().write32(addr, val);
}
void HW_Reg_Write16(uint32_t addr, uint16_t val) {
  if ((addr & 0xFF000000) != 0xCD000000 && (addr & 0xFF000000) != 0x0D000000) {
    addr = (addr & 0x00FFFFFF) | 0xCC000000;
  }
  MMIODispatcher::get().write16(addr, val);
}
} 

extern "C" void DVD_Callback(CPUContext &ctx) {
  std::cout << "[HLE DVD_Callback] Triggered at PC=0x" << std::hex << ctx.pc
            << std::dec << "\n";
}

extern "C" void VIInit(CPUContext &ctx) {
  std::cout << "[HLE VIInit] Triggered at PC=0x" << std::hex << ctx.pc
            << std::dec << "\n";
  
}

extern "C" void VIConfigure(CPUContext &ctx) {
  std::cout << "[HLE VIConfigure] Triggered at PC=0x" << std::hex << ctx.pc
            << std::dec << "\n";
}

extern "C" void VIConfigurePan(CPUContext &ctx) {
  std::cout << "[HLE VIConfigurePan] Triggered at PC=0x" << std::hex << ctx.pc
            << std::dec << "\n";
}

extern "C" void VISetBlack(CPUContext &ctx) {
  std::cout << "[HLE VISetBlack] Triggered at PC=0x" << std::hex << ctx.pc
            << std::dec << "\n";
}

extern "C" void VIGetNextField(CPUContext &ctx) {
  static uint32_t field = 0;
  field ^= 1;
  ctx.gpr[3] = field;
}

extern "C" void VIWaitForRetrace(CPUContext &ctx) {

  nwii::runtime::hw::vi_trigger_interrupt();
}