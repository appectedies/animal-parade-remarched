#pragma once
#include <cstdio>
#include <cstdlib>
#include <array>
#include <cmath>
#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>
#include <mutex>
#include <atomic>
#include <queue>
#include <stack>

// The exception jump buffer's setjmp without saving the signal mask (glibc's _setjmp). On Windows
// (MinGW) _setjmp also takes a frame: none, so longjmp jumps straight back instead of unwinding
// through the frames between, as on Linux.
#ifdef _WIN32
#define NWII_SETJMP(buf) _setjmp((buf), nullptr)
#else
#define NWII_SETJMP(buf) _setjmp(buf)
#endif

// A debug switch from the environment, looked up once per call site
// (std::getenv on every pass through a hot path cost a quarter of the CPU
// thread's time).
#define NWII_ENV_FLAG(name) ([] { static const bool v_ = std::getenv(name) != nullptr; return v_; }())

namespace nwii {
namespace runtime {

struct ConditionField {
  bool lt; 
  bool gt; 
  bool eq; 
  bool so; 

  ConditionField() : lt(false), gt(false), eq(false), so(false) {}
};

void GX_WGPIPE_Write8(uint8_t val);
void GX_WGPIPE_Write16(uint16_t val);
void GX_WGPIPE_Write32(uint32_t val);
void GX_DL_Snapshot(uint32_t addr, uint32_t size);
// Cache flushes (DCFlushRange/DCStoreRange): copy the range as the GPU would see
// it from this point in the command stream; drop=true (DCInvalidateRange) makes
// the GPU read guest RAM for it again (gx.cpp, fifo_parser.cpp).
void GX_FlushSnapshot(uint32_t addr, uint32_t len, bool drop);
struct CPUContext;
// Lazy FPU switching (see ios.cpp).
void fpu_lazy_switch(CPUContext &ctx);
bool GX_DL_Fetch(uint32_t addr, uint32_t size, std::vector<uint8_t>& out);
void GX_WGPIPE_WriteF32(float val);
void GX_WGPIPE_WriteF64(double val);
// Where the next graphics-pipe byte is staged, and the last place a write may start without help
// (hle/gx.cpp; the limit is null while the writes go elsewhere, or a debug switch looks at them)
extern uint8_t *g_wgp_cur, *g_wgp_limit;

uint16_t HW_Reg_Read16(uint32_t addr);
uint32_t HW_Reg_Read32(uint32_t addr);
void HW_Reg_Write16(uint32_t addr, uint16_t val);
void HW_Reg_Write32(uint32_t addr, uint32_t val);

struct CPUContext;
void init_ipc_client(CPUContext &ctx);
bool handle_syscall(CPUContext &ctx);
bool process_pending_callbacks(CPUContext &ctx);

struct CallbackInfo {
    uint32_t cb_addr;
    uint32_t arg1;
    uint32_t arg2;
    bool is_irq;
};



void watch_hit(uint32_t addr, uint32_t value, int width);
extern uint32_t g_watch_addr;

// Strict Dolphin-accurate MMU
struct MMU {
  std::vector<uint8_t> mem1;
  std::vector<uint8_t> mem2;

  static constexpr uint32_t kMem1 = 24u << 20, kMem2 = 64u << 20;
  // Fast-path store limits: the RAM sizes, or 0 while a store watch (NWII_WATCH) is set so every
  // store goes through the *_slow versions, which check it.
  uint64_t st_max1 = kMem1 - 0x10, st_max2 = kMem2;

  MMU() {
    mem1.resize(kMem1 + 8, 0);
    mem2.resize(kMem2 + 8, 0);
    if (const char *w = std::getenv("NWII_WATCH"); w && std::strtoul(w, nullptr, 16)) st_max1 = st_max2 = 0;
  }

  // Locked cache: the 16 KB of L1 data cache the Gekko can lock and use as
  // scratch RAM at 0xE0000000 (HID2.LCE). Code like the THP video decoder
  // keeps its tables and work blocks there and moves data in and out with the
  // locked-cache DMA (DMA_U/DMA_L, see CPUContext::lc_dma).
  std::vector<uint8_t> lc = std::vector<uint8_t>(16 * 1024 + 8, 0);

  inline uint8_t *get_ptr(uint32_t addr) {
    if ((addr & 0xFFFFC000u) == 0xE0000000u) return &lc[addr & 0x3FFF];
    uint32_t paddr = addr & 0x3FFFFFFF; 
    if (paddr < mem1.size() - 8) {
        return &mem1[paddr];
    } else if (paddr >= 0x10000000 && paddr < 0x10000000 + mem2.size() - 8) {
        return &mem2[paddr - 0x10000000];
    }
    return nullptr;
  }

  inline bool is_hw_reg(uint32_t paddr) const {
      return (paddr >= 0x0C000000 && paddr < 0x0C010000) || 
             (paddr >= 0x0D000000 && paddr < 0x0D010000);
  }

  __attribute__((noinline)) uint8_t read8_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;

    if (is_hw_reg(paddr)) {
        
        uint32_t val = HW_Reg_Read32(paddr & ~3);
        int shift = 24 - ((paddr & 3) * 8);
        return (val >> shift) & 0xFF;
    }
    uint8_t *ptr = get_ptr(addr);
    return ptr ? *ptr : 0;
  }

  // Plain RAM (MEM1, MEM2) fast path, inlined into the generated code: a bounds check and a
  // byte swap. Everything else - hardware registers, the write-gather page, the locked cache,
  // address 0xC, the debug watch (stores) - goes through the *_slow versions. The accessors were
  // too big to inline, so every guest load/store was a call (~10% of the game thread).
  // Plain RAM (MEM1, MEM2) fast path, inlined into the generated code: a bounds check and a
  // byte swap. Everything else - hardware registers, the write-gather page, the locked cache,
  // address 0xC, the debug watch (stores) - goes through the *_slow versions. The accessors were
  // too big to inline, so every guest load/store was a call (~10% of the game thread). The checks
  // are against constant sizes (the vectors' ends were reloaded after every store) and a store's
  // watch check is folded into its limit: ~16 host instructions a store became ~7.
  [[gnu::always_inline]] static inline bool in_mem1(uint32_t p, uint32_t n, uint64_t max) {
    return (uint64_t)(uint32_t)(p - 0x10u) + n <= max;  // p >= 0x10 && p + n <= size (p < 0x10 wraps)
  }
  [[gnu::always_inline]] static inline bool in_mem2(uint32_t p, uint32_t n, uint64_t max) {
    return (uint64_t)(uint32_t)(p - 0x10000000u) + n <= max;
  }
  [[gnu::always_inline]] inline uint8_t *ram_ptr(uint32_t addr, uint32_t n) {
    const uint32_t p = addr & 0x3FFFFFFF;
    if (in_mem1(p, n, kMem1 - 0x10)) return mem1.data() + p;
    if (in_mem2(p, n, kMem2)) return mem2.data() + (p - 0x10000000u);
    return nullptr;
  }
  // Load/store n bytes at guest address addr if it is plain RAM; false otherwise (no null check).
  template <uint32_t N> [[gnu::always_inline]] inline bool ram_load(uint32_t addr, void *out) {
    const uint32_t p = addr & 0x3FFFFFFF;
    if (in_mem1(p, N, kMem1 - 0x10)) { std::memcpy(out, mem1.data() + p, N); return true; }
    if (in_mem2(p, N, kMem2)) { std::memcpy(out, mem2.data() + (p - 0x10000000u), N); return true; }
    return false;
  }
  template <uint32_t N> [[gnu::always_inline]] inline bool ram_store(uint32_t addr, const void *in) {
    const uint32_t p = addr & 0x3FFFFFFF;
    if (in_mem1(p, N, st_max1)) { std::memcpy(mem1.data() + p, in, N); return true; }
    if (in_mem2(p, N, st_max2)) { std::memcpy(mem2.data() + (p - 0x10000000u), in, N); return true; }
    return false;
  }
  // Graphics-pipe store (v: the bytes as they go out). false: use the GX_WGPIPE_* functions.
  template <typename T> [[gnu::always_inline]] static inline bool pipe_store(uint32_t addr, T v) {
    if ((addr & 0x3FFFF000u) != 0x0C008000u) return false;
    uint8_t *const c = g_wgp_cur;
    if (__builtin_expect(c >= g_wgp_limit, 0)) return false;
    std::memcpy(c, &v, sizeof(T));
    g_wgp_cur = c + sizeof(T);
    return true;
  }
  // The same in the generated code itself, where the compiler can see the address is a constant
  // (the game writes vertices to 0xCC008000 through a register it has just loaded)
  template <typename T> [[gnu::always_inline]] static inline bool pipe_const(uint32_t addr, T v) {
    return __builtin_constant_p(addr) && pipe_store(addr, v);
  }
  [[gnu::always_inline]] inline uint8_t read8(uint32_t addr) {
    uint8_t v; if (ram_load<1>(addr, &v)) return v;
    return read8_slow(addr);
  }
  [[gnu::always_inline]] inline uint16_t read16(uint32_t addr) {
    uint16_t v; if (ram_load<2>(addr, &v)) return __builtin_bswap16(v);
    return read16_slow(addr);
  }
  [[gnu::always_inline]] inline uint32_t read32(uint32_t addr) {
    uint32_t v; if (ram_load<4>(addr, &v)) return __builtin_bswap32(v);
    return read32_slow(addr);
  }
  [[gnu::always_inline]] inline uint64_t read64(uint32_t addr) {
    uint64_t v; if (ram_load<8>(addr, &v)) return __builtin_bswap64(v);
    return read64_slow(addr);
  }
  [[gnu::always_inline]] inline float read_f32(uint32_t addr) {
    const uint32_t v = read32(addr); float f; std::memcpy(&f, &v, 4); return f;
  }
  [[gnu::always_inline]] inline double read_f64(uint32_t addr) {
    uint64_t v;
    if (ram_load<8>(addr, &v)) { v = __builtin_bswap64(v); double f; std::memcpy(&f, &v, 8); return f; }
    return read_f64_slow(addr);
  }
  [[gnu::always_inline]] inline void write8(uint32_t addr, uint8_t value) {
    if (ram_store<1>(addr, &value) || pipe_const(addr, value)) return;
    write8_slow(addr, value);
  }
  [[gnu::always_inline]] inline void write16(uint32_t addr, uint16_t value) {
    const uint16_t v = __builtin_bswap16(value);
    if (ram_store<2>(addr, &v) || pipe_const(addr, v)) return;
    write16_slow(addr, value);
  }
  [[gnu::always_inline]] inline void write32(uint32_t addr, uint32_t value) {
    const uint32_t v = __builtin_bswap32(value);
    if (ram_store<4>(addr, &v) || pipe_const(addr, v)) return;
    write32_slow(addr, value);
  }
  [[gnu::always_inline]] inline void write64(uint32_t addr, uint64_t value) {
    const uint64_t v = __builtin_bswap64(value);
    if (ram_store<8>(addr, &v)) return;
    write64_slow(addr, value);
  }
  [[gnu::always_inline]] inline void write_f32(uint32_t addr, float value) {
    uint32_t v; std::memcpy(&v, &value, 4); v = __builtin_bswap32(v);
    if (ram_store<4>(addr, &v) || pipe_const(addr, v)) return;
    write_f32_slow(addr, value);
  }
  [[gnu::always_inline]] inline void write_f64(uint32_t addr, double value) {
    uint64_t v; std::memcpy(&v, &value, 8); v = __builtin_bswap64(v);
    if (ram_store<8>(addr, &v)) return;
    write_f64_slow(addr, value);
  }

  void custom_watch(uint32_t, uint32_t, int) {}

  __attribute__((noinline)) void write8_slow(uint32_t addr, uint8_t value) {
    if (pipe_store(addr, value)) return;
    custom_watch(addr, value, 8);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 8);

    // The whole 0x0C008xxx page mirrors the write-gather pipe (Dolphin

    
    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write8(value); return; } 
    if (is_hw_reg(paddr)) return; 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) *ptr = value;
  }

  __attribute__((noinline)) uint16_t read16_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;

    if (is_hw_reg(paddr)) return HW_Reg_Read16(paddr);
    
    uint8_t *ptr = get_ptr(addr);
    if (ptr) return (ptr[0] << 8) | ptr[1];
    return 0;
  }

  __attribute__((noinline)) void write16_slow(uint32_t addr, uint16_t value) {
    if (pipe_store(addr, (uint16_t)__builtin_bswap16(value))) return;
    custom_watch(addr, value, 16);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 16);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write16(value); return; } 
    if (is_hw_reg(paddr)) { HW_Reg_Write16(paddr, value); return; }

    uint8_t *ptr = get_ptr(addr);
    if (ptr) { ptr[0] = value >> 8; ptr[1] = value & 0xFF; }
  }

  __attribute__((noinline)) uint32_t read32_slow(uint32_t addr) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (paddr == 0x0000000C) return 0; 

    if (is_hw_reg(paddr)) return HW_Reg_Read32(paddr);

    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return 0;
    uint32_t val = ((uint32_t)ptr[0] << 24) | ((uint32_t)ptr[1] << 16) | ((uint32_t)ptr[2] << 8) | ptr[3];

    return val;
  }

  __attribute__((noinline)) void write32_slow(uint32_t addr, uint32_t value) {
    if (pipe_store(addr, (uint32_t)__builtin_bswap32(value))) return;
    custom_watch(addr, value, 32);
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (paddr == 0x0000000C) return; 
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, value, 32);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_Write32(value); return; }
    if (is_hw_reg(paddr)) { HW_Reg_Write32(paddr, value); return; }

    uint8_t *ptr = get_ptr(addr);
    if (ptr) { ptr[0] = value >> 24; ptr[1] = (value >> 16) & 0xFF; ptr[2] = (value >> 8) & 0xFF; ptr[3] = value & 0xFF; }
  }

  __attribute__((noinline)) float read_f32_slow(uint32_t addr) { uint32_t val = read32(addr); float f; std::memcpy(&f, &val, 4); return f; }
  __attribute__((noinline)) void write_f32_slow(uint32_t addr, float value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    
    uint32_t v;
    std::memcpy(&v, &value, sizeof(float));
    if (pipe_store(addr, (uint32_t)__builtin_bswap32(v))) return;
    if (g_watch_addr && (paddr & ~3u) == (g_watch_addr & 0x3FFFFFFC))
      watch_hit(addr, v, 32);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_WriteF32(value); return; } 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) {
      ptr[0] = v >> 24; ptr[1] = (v >> 16) & 0xFF; ptr[2] = (v >> 8) & 0xFF; ptr[3] = v & 0xFF;
    }
  }

  __attribute__((noinline)) void write_f64_slow(uint32_t addr, double value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    
    uint64_t v;
    std::memcpy(&v, &value, sizeof(double));
    if (g_watch_addr && (paddr & ~7u) == (g_watch_addr & 0x3FFFFFF8))
      watch_hit(addr, v >> 32, 64);

    if ((paddr & 0xFFFFF000u) == 0x0C008000) { GX_WGPIPE_WriteF64(value); return; } 

    uint8_t *ptr = get_ptr(addr);
    if (ptr) {
      ptr[0] = v >> 56; ptr[1] = (v >> 48) & 0xFF; ptr[2] = (v >> 40) & 0xFF; ptr[3] = (v >> 32) & 0xFF;
      ptr[4] = (v >> 24) & 0xFF; ptr[5] = (v >> 16) & 0xFF; ptr[6] = (v >> 8) & 0xFF; ptr[7] = v & 0xFF;
    }
  }

  __attribute__((noinline)) uint64_t read64_slow(uint32_t addr) {
    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return 0;
    return ((uint64_t)ptr[0] << 56) | ((uint64_t)ptr[1] << 48) | ((uint64_t)ptr[2] << 40) | ((uint64_t)ptr[3] << 32) |
           ((uint64_t)ptr[4] << 24) | ((uint64_t)ptr[5] << 16) | ((uint64_t)ptr[6] << 8) | ptr[7];
  }
  __attribute__((noinline)) void write64_slow(uint32_t addr, uint64_t value) {
    uint32_t paddr = addr & 0x3FFFFFFF;
    if (g_watch_addr && (paddr & ~7u) == (g_watch_addr & 0x3FFFFFF8))
      watch_hit(addr, value >> 32, 64);

    uint8_t *ptr = get_ptr(addr);
    if (!ptr) return;
    ptr[0] = value >> 56; ptr[1] = (value >> 48) & 0xFF; ptr[2] = (value >> 40) & 0xFF; ptr[3] = (value >> 32) & 0xFF;
    ptr[4] = (value >> 24) & 0xFF; ptr[5] = (value >> 16) & 0xFF; ptr[6] = (value >> 8) & 0xFF; ptr[7] = value & 0xFF;
  }
  __attribute__((noinline)) double read_f64_slow(uint32_t addr) { 
      uint8_t *ptr = get_ptr(addr);
      if (ptr) {
          uint64_t val = ((uint64_t)ptr[0] << 56) | ((uint64_t)ptr[1] << 48) | ((uint64_t)ptr[2] << 40) | ((uint64_t)ptr[3] << 32) |
                         ((uint64_t)ptr[4] << 24) | ((uint64_t)ptr[5] << 16) | ((uint64_t)ptr[6] << 8) | ptr[7];
          double f; std::memcpy(&f, &val, 8); return f;
      }
      return 0.0;
  }

};

struct CPUContext {
  
  std::array<uint32_t, 32> gpr;

  std::array<double, 32> fpr;

  std::array<double, 32> ps1;

  std::array<ConditionField, 8> cr;

  uint32_t pc;    
  uint32_t lr;    
  uint32_t ctr;   
  uint32_t xer;   
  uint32_t msr;   
  uint32_t fpscr; 
  uint32_t srr0;  
  uint32_t srr1;  

  std::array<uint32_t, 8> gqr;
  std::array<uint32_t, 4> sprg; 
  uint32_t hid2 = 0, dma_u = 0, dma_l = 0; // locked-cache control and DMA
  const bool lc_dma_log = std::getenv("NWII_LCDMA") != nullptr;

  // mtspr DMA_L: with the trigger bit (0x2) set, move blocks between memory
  // (DMA_U & ~31) and the locked cache (DMA_L & ~31). Length in 32-byte
  // blocks = DMA_U[27:31] << 2 | DMA_L[28:29], 0 meaning 128; DMA_L bit 0x10
  // set = load into the cache, clear = store from it. Done at once, so the
  // queue the SDK polls (HID2) always reads empty.
  void lc_dma(uint32_t value) {
    dma_l = value;
    if (!(value & 0x2)) return;
    uint32_t blocks = ((dma_u & 0x1F) << 2) | ((value >> 2) & 3);
    if (blocks == 0) blocks = 128;
    const uint32_t mem = dma_u & ~31u, lca = value & ~31u;
    const bool load = (value >> 4) & 1;
    if (lc_dma_log) {  // NWII_LCDMA=1
      static int n = 0;
      if (n++ < 3000)
        std::printf("[LCDMA] %s mem=%08X lc=%08X blocks=%u\n", load ? "load " : "store", mem, lca, blocks);
    }
    for (uint32_t i = 0; i < blocks * 32; i += 4) {
      if (load) mmu.write32(lca + i, mmu.read32(mem + i));
      else mmu.write32(mem + i, mmu.read32(lca + i));
    }
    dma_l &= ~0x3u;
  }

  struct BackupState {
    std::array<uint32_t, 32> gpr;
    std::array<double, 32> fpr;
    std::array<double, 32> ps1;
    std::array<ConditionField, 8> cr;
    uint32_t lr;
    uint32_t ctr;
    uint32_t xer;
    uint32_t pc;
    uint32_t srr0;
    uint32_t srr1;
    uint32_t msr;
    uint32_t fpscr;
    std::array<uint32_t, 8> gqr;
    std::array<uint32_t, 4> sprg;
  };
  std::stack<BackupState> backup_stack;
  bool in_callback = false;
  int callback_depth = 0;

  MMU mmu;

  uint32_t exception_pc;
  uint64_t inst_count = 0;
  
  std::atomic<bool> is_running;
  std::atomic<bool> vblank_pending;
  std::mutex cb_mutex;
  std::queue<CallbackInfo> pending_callbacks;
  
  std::atomic<int> pending_cb_count{0};
  int32_t poll_countdown = 0;  // generated code polls on every 8th loop back-edge
  jmp_buf exception_jmp_buf;

  uint32_t reservation_addr = 0xFFFFFFFF;

  

  uint32_t dispatch_saved_ctx = 0;
  // whether dispatch_saved_ctx was the running thread's own context (not a
  // temporary one an interrupt handler or callback had switched to)
  bool dispatch_saved_is_thread = true;

  
  bool ext_resched_pending = false;

  



  

  
  uint64_t tb_freq = 40500000;
  mutable uint64_t tb_mul = 0, tb_mul_freq = 0;
  std::chrono::steady_clock::time_point tb_start =
      std::chrono::steady_clock::now();

  

  
  // Instruction count is a virtual clock: the guest gets a fixed number of
  // instructions per emulated frame and never falls behind. Real elapsed time
  // (NWII_WALLTB=1) is the hardware-accurate source, but while we run slower
  // than real time it starves the game — measured on MP7: same input script,
  // 122 DVD reads with the virtual clock vs 52 with the wall clock. Switch the
  // default once the drain is fast enough to keep up.
  uint64_t read_timebase() const {
    // Real elapsed time by default: the game's frame pacing, animation and
    // clock all read the timebase, and since dispatch became a table lookup
    // the recompiled code runs far faster than the instruction-count clock
    // assumed (animations and game time sped up). NWII_VIRTTB=1 restores the
    // instruction-count clock.
    static const bool wall = std::getenv("NWII_VIRTTB") == nullptr;
    if (wall) {
      // nanoseconds * (tb_freq / 1e9) in 32.32 fixed point: no divides (the
      // interrupt poll reads this millions of times a second)
      if (tb_mul_freq != tb_freq) {
        tb_mul = (tb_freq << 32) / 1000000000ull;
        tb_mul_freq = tb_freq;
      }
      const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - tb_start)
                              .count();
      return (uint64_t)(((unsigned __int128)ns * tb_mul) >> 32);
    }
    return inst_count;
  }

  
  uint64_t dec_value = 0xFFFFFFFF;
  uint64_t dec_written_tb = 0;
  bool dec_irq_pending = false;

  void write_dec(uint32_t v) {
    if (NWII_ENV_FLAG("NWII_SAMPLE")) {
      static uint64_t n = 0;
      ++n;
      if (n <= 10 || (n % 500) == 0)
        std::cout << "[DEC] mtdec #" << n << " val=" << v << " pc=0x"
                  << std::hex << pc << " lr=0x" << lr << std::dec
                  << " inst=" << inst_count << "\n";
    }
    dec_value = v;
    dec_written_tb = read_timebase();
    dec_irq_pending = (v != 0xFFFFFFFF);
  }

  uint32_t read_dec() {
    uint64_t elapsed = read_timebase() - dec_written_tb;
    if (elapsed >= dec_value)
      return 0;
    return (uint32_t)(dec_value - elapsed);
  }

  bool dec_expired() {
    return dec_irq_pending && (read_timebase() - dec_written_tb) >= dec_value;
  }

  CPUContext() : gpr{0}, fpr{0.0}, ps1{0.0}, cr{}, pc(0), lr(0), ctr(0), xer(0), 
                 msr(0), fpscr(0), srr0(0), srr1(0), gqr{0}, exception_pc(0), is_running(true), vblank_pending(false) {}

  void queue_callback(uint32_t cb, uint32_t arg1, uint32_t arg2, bool is_irq = false) {
    std::lock_guard<std::mutex> lock(cb_mutex);
    pending_callbacks.push({cb, arg1, arg2, is_irq});
    pending_cb_count.fetch_add(1, std::memory_order_relaxed);
  }

  // 2^-n for the signed 6-bit GQR scale field, indexed by the raw field
  static const float *psq_dequant_table() {
    static float t[64];
    static bool init = [] {
      for (int i = 0; i < 64; i++) t[i] = std::ldexp(1.0f, -(i & 0x20 ? i - 64 : i));
      return true;
    }();
    (void)init;
    return t;
  }

  // Fast paths read and write RAM / the locked cache through a host pointer;
  // anything else (hardware registers, the write-gather pipe, watch points)
  // takes the MMU calls.
  // psq_l/psq_st fast path for unscaled floats in plain RAM (the common case), inlined into the
  // generated code; other types, hardware addresses and the debug watch use the *_slow versions.
  [[gnu::always_inline]] inline void psq_load(uint32_t frD, uint32_t addr, uint32_t W, uint32_t I) {
    if (((gqr[I] >> 16) & 7) == 0)
      if (const uint8_t *q = mmu.ram_ptr(addr, W ? 4 : 8)) {
        uint32_t v;
        float f;
        std::memcpy(&v, q, 4); v = __builtin_bswap32(v); std::memcpy(&f, &v, 4);
        fpr[frD] = f;
        if (W) {
          ps1[frD] = 1.0;
        } else {
          std::memcpy(&v, q + 4, 4); v = __builtin_bswap32(v); std::memcpy(&f, &v, 4);
          ps1[frD] = f;
        }
        return;
      }
    psq_load_slow(frD, addr, W, I);
  }
  [[gnu::always_inline]] inline void psq_store(uint32_t frS, uint32_t addr, uint32_t W, uint32_t I) {
    if ((gqr[I] & 7) == 0 && !g_watch_addr)
      if (uint8_t *q = mmu.ram_ptr(addr, W ? 4 : 8)) {
        float f = (float)fpr[frS];
        uint32_t v;
        std::memcpy(&v, &f, 4); v = __builtin_bswap32(v); std::memcpy(q, &v, 4);
        if (!W) {
          f = (float)ps1[frS];
          std::memcpy(&v, &f, 4); v = __builtin_bswap32(v); std::memcpy(q + 4, &v, 4);
        }
        return;
      }
    psq_store_slow(frS, addr, W, I);
  }

  __attribute__((noinline)) void psq_load_slow(uint32_t frD, uint32_t addr, uint32_t W, uint32_t I) {
    const uint32_t gqr_val = gqr[I];
    const uint32_t ld_type = (gqr_val >> 16) & 0x7;
    const float scale = psq_dequant_table()[(gqr_val >> 24) & 0x3F];
    const uint32_t elem_size = (ld_type == 0) ? 4 : ((ld_type == 4 || ld_type == 6) ? 1 : 2);
    const uint32_t span = W ? elem_size : elem_size * 2;
    const uint8_t *p = !mmu.is_hw_reg(addr & 0x3FFFFFFF) ? mmu.get_ptr(addr) : nullptr;
    if (p && mmu.get_ptr(addr + span - 1) != p + span - 1) p = nullptr;
    auto load_element = [&](uint32_t off) -> double {
      if (p) {
        const uint8_t *q = p + off;
        switch (ld_type) {
        case 0: { uint32_t v = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
                  float f; std::memcpy(&f, &v, 4); return f; }
        case 4: return q[0] * scale;
        case 5: return (uint16_t)(q[0] << 8 | q[1]) * scale;
        case 6: return (int8_t)q[0] * scale;
        case 7: return (int16_t)(q[0] << 8 | q[1]) * scale;
        default: return 0.0;
        }
      }
      const uint32_t a = addr + off;
      switch (ld_type) {
      case 0: return mmu.read_f32(a);
      case 4: return mmu.read8(a) * scale;
      case 5: return mmu.read16(a) * scale;
      case 6: return (int8_t)mmu.read8(a) * scale;
      case 7: return (int16_t)mmu.read16(a) * scale;
      default: return 0.0;
      }
    };
    fpr[frD] = load_element(0);
    ps1[frD] = W == 0 ? load_element(elem_size) : 1.0;
  }

  __attribute__((noinline)) void psq_store_slow(uint32_t frS, uint32_t addr, uint32_t W, uint32_t I) {
    const uint32_t gqr_val = gqr[I];
    const uint32_t st_type = gqr_val & 0x7;
    if (st_type == 0 && (addr & 0x3FFFF000u) == 0x0C008000u) {  // floats to the graphics pipe
      float f = (float)fpr[frS];
      uint32_t a, b;
      std::memcpy(&a, &f, 4);
      if (W) {
        if (MMU::pipe_store(addr, (uint32_t)__builtin_bswap32(a))) return;
      } else {
        f = (float)ps1[frS];
        std::memcpy(&b, &f, 4);
        if (MMU::pipe_store(addr, __builtin_bswap64((uint64_t)a << 32 | b))) return;
      }
    }
    // store scale is 2^+n: the reciprocal of the load table's entry
    const double scale = 1.0 / psq_dequant_table()[(gqr_val >> 8) & 0x3F];
    const uint32_t elem_size = (st_type == 0) ? 4 : ((st_type == 4 || st_type == 6) ? 1 : 2);
    const uint32_t span = W ? elem_size : elem_size * 2;
    uint8_t *p = !g_watch_addr && !mmu.is_hw_reg(addr & 0x3FFFFFFF) ? mmu.get_ptr(addr) : nullptr;
    if (p && mmu.get_ptr(addr + span - 1) != p + span - 1) p = nullptr;

    // integer stores saturate to the type's range, as on hardware
    auto sat = [](double v, double lo, double hi) -> double {
      if (!(v == v)) return 0.0;
      return v < lo ? lo : (v > hi ? hi : v);
    };
    auto store_element = [&](uint32_t off, double val) {
      if (p) {
        uint8_t *q = p + off;
        switch (st_type) {
        case 0: { float f = (float)val; uint32_t v; std::memcpy(&v, &f, 4);
                  q[0] = v >> 24; q[1] = v >> 16; q[2] = v >> 8; q[3] = v; return; }
        case 4: q[0] = (uint8_t)sat(val * scale, 0, 255); return;
        case 5: { uint16_t v = (uint16_t)sat(val * scale, 0, 65535); q[0] = v >> 8; q[1] = v; return; }
        case 6: q[0] = (uint8_t)(int8_t)sat(val * scale, -128, 127); return;
        case 7: { uint16_t v = (uint16_t)(int16_t)sat(val * scale, -32768, 32767); q[0] = v >> 8; q[1] = v; return; }
        default: return;
        }
      }
      const uint32_t a = addr + off;
      switch (st_type) {
      case 0: mmu.write_f32(a, (float)val); break;
      case 4: mmu.write8(a, (uint8_t)sat(val * scale, 0, 255)); break;
      case 5: mmu.write16(a, (uint16_t)sat(val * scale, 0, 65535)); break;
      case 6: mmu.write8(a, (uint8_t)(int8_t)sat(val * scale, -128, 127)); break;
      case 7: mmu.write16(a, (uint16_t)(int16_t)sat(val * scale, -32768, 32767)); break;
      }
    };
    store_element(0, fpr[frS]);
    if (W == 0) store_element(elem_size, ps1[frS]);
  }

  inline void ps_add(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = fpr[A] + fpr[B];
    ps1[D] = ps1[A] + ps1[B];
  }
  inline void ps_sub(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = fpr[A] - fpr[B];
    ps1[D] = ps1[A] - ps1[B];
  }
  inline void ps_mul(uint32_t D, uint32_t A, uint32_t C) {
    fpr[D] = fpr[A] * fpr[C];
    ps1[D] = ps1[A] * ps1[C];
  }
  inline void ps_madd(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = std::fma(fpr[A], fpr[C], fpr[B]);
    ps1[D] = std::fma(ps1[A], ps1[C], ps1[B]);
  }
  inline void ps_msub(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = std::fma(fpr[A], fpr[C], -fpr[B]);
    ps1[D] = std::fma(ps1[A], ps1[C], -ps1[B]);
  }
  inline void ps_nmadd(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = -std::fma(fpr[A], fpr[C], fpr[B]);
    ps1[D] = -std::fma(ps1[A], ps1[C], ps1[B]);
  }
  inline void ps_nmsub(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = -std::fma(fpr[A], fpr[C], -fpr[B]);
    ps1[D] = -std::fma(ps1[A], ps1[C], -ps1[B]);
  }
  inline void ps_div(uint32_t D, uint32_t A, uint32_t B) {
    fpr[D] = fpr[A] / fpr[B];
    ps1[D] = ps1[A] / ps1[B];
  }
  inline void ps_sum0(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {

    
    double s = fpr[A] + ps1[B];
    double t = ps1[C];
    fpr[D] = (float)s;
    ps1[D] = (float)t;
  }
  inline void ps_sum1(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    
    double s = fpr[C];
    double t = fpr[A] + ps1[B];
    fpr[D] = (float)s;
    ps1[D] = (float)t;
  }
  inline void ps_muls0(uint32_t D, uint32_t A, uint32_t C) {
    fpr[D] = fpr[A] * fpr[C];
    ps1[D] = ps1[A] * fpr[C];
  }
  inline void ps_muls1(uint32_t D, uint32_t A, uint32_t C) {
    fpr[D] = fpr[A] * ps1[C];
    ps1[D] = ps1[A] * ps1[C];
  }
  inline void ps_madds0(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = std::fma(fpr[A], fpr[C], fpr[B]);
    ps1[D] = std::fma(ps1[A], fpr[C], ps1[B]);
  }
  inline void ps_madds1(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = std::fma(fpr[A], ps1[C], fpr[B]);
    ps1[D] = std::fma(ps1[A], ps1[C], ps1[B]);
  }
  inline void ps_sel(uint32_t D, uint32_t A, uint32_t C, uint32_t B) {
    fpr[D] = (fpr[A] >= 0.0) ? fpr[C] : fpr[B];
    ps1[D] = (ps1[A] >= 0.0) ? ps1[C] : ps1[B];
  }
  inline void ps_mr(uint32_t D, uint32_t B) {
    fpr[D] = fpr[B];
    ps1[D] = ps1[B];
  }
  inline void ps_neg(uint32_t D, uint32_t B) {
    fpr[D] = -fpr[B];
    ps1[D] = -ps1[B];
  }
  inline void ps_abs(uint32_t D, uint32_t B) {
    fpr[D] = std::abs(fpr[B]);
    ps1[D] = std::abs(ps1[B]);
  }
  inline void ps_nabs(uint32_t D, uint32_t B) {
    fpr[D] = -std::abs(fpr[B]);
    ps1[D] = -std::abs(ps1[B]);
  }

  
  inline void ps_merge00(uint32_t D, uint32_t A, uint32_t B) {
    double a = fpr[A], b = fpr[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge01(uint32_t D, uint32_t A, uint32_t B) {
    double a = fpr[A], b = ps1[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge10(uint32_t D, uint32_t A, uint32_t B) {
    double a = ps1[A], b = fpr[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_merge11(uint32_t D, uint32_t A, uint32_t B) {
    double a = ps1[A], b = ps1[B];
    fpr[D] = a; ps1[D] = b;
  }
  inline void ps_cmpu0(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(fpr[A]) || std::isnan(fpr[B]);
    cr[crD].lt = !un && (fpr[A] < fpr[B]);
    cr[crD].gt = !un && (fpr[A] > fpr[B]);
    cr[crD].eq = !un && (fpr[A] == fpr[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpo0(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(fpr[A]) || std::isnan(fpr[B]);
    cr[crD].lt = !un && (fpr[A] < fpr[B]);
    cr[crD].gt = !un && (fpr[A] > fpr[B]);
    cr[crD].eq = !un && (fpr[A] == fpr[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpu1(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(ps1[A]) || std::isnan(ps1[B]);
    cr[crD].lt = !un && (ps1[A] < ps1[B]);
    cr[crD].gt = !un && (ps1[A] > ps1[B]);
    cr[crD].eq = !un && (ps1[A] == ps1[B]);
    cr[crD].so = un;
  }
  inline void ps_cmpo1(uint32_t crD, uint32_t A, uint32_t B) {
    bool un = std::isnan(ps1[A]) || std::isnan(ps1[B]);
    cr[crD].lt = !un && (ps1[A] < ps1[B]);
    cr[crD].gt = !un && (ps1[A] > ps1[B]);
    cr[crD].eq = !un && (ps1[A] == ps1[B]);
    cr[crD].so = un;
  }
};

void hle_set_ipc_arm_msg(uint32_t req_addr);
void micro_interpret(CPUContext& ctx, uint32_t opcode, uint32_t pc);

bool interpret_one(CPUContext& ctx);
void interpret_step(CPUContext& ctx);
void add_recompiled_range(uint32_t start, uint32_t end);
bool in_recompiled_code(uint32_t pc);

extern bool g_trace_calls;
void trace_call(uint32_t func_addr, CPUContext& ctx);




void note_null_call(uint32_t site, uint32_t lr);

} 
} 

// Generated (main_output.cpp): calls the recompiled function starting at ctx.pc, if there is one
// (indirect calls from generated code); false if ctx.pc is not a function's start.
extern "C" bool nwii_call_indirect(nwii::runtime::CPUContext &ctx);
// The same for a jump through ctr (bctr), with nesting capped; false = left to the dispatcher.
extern "C" bool nwii_jump_indirect(nwii::runtime::CPUContext &ctx);
// A jump to a known function's start that ends the one it's in; past the cap, left to the dispatcher.
// (in a function of its own: the callers' shape, and so their speed profile, stays as it was)
extern "C" int nwii_jump_depth;
static inline void nwii_tail(nwii::runtime::CPUContext &ctx, void (*f)(nwii::runtime::CPUContext &)) {
  if (nwii_jump_depth >= 64) return;
  ++nwii_jump_depth;
  f(ctx);
  --nwii_jump_depth;
}
