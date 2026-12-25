#include "runtime/host.h"
#include <algorithm>
#ifdef __linux__
#include <sys/resource.h>
#include <unistd.h>
#endif
#include <memory>
#include <vector>
#include <functional>
#include <atomic>
#include <condition_variable>

#include <map>
#include <deque>
#include <unordered_map>
#include "runtime/cpu_context.h"

namespace nwii::runtime { extern CPUContext *g_ctx_ptr; }

#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/mesh_cache.h"
#include "runtime/gx/stream_blend.h"
#include "runtime/gx/renderer.h"
#include "runtime/hw/hw.h"
#include "runtime/gx_state.h"
#include "runtime/cpu_context.h"
#include <iostream>
#include <cstdlib>
#include <vector>
#include <memory>
#include <mutex>
#include <thread>
#include <iterator>
#include <chrono>
#include <cstring>

using namespace nwii::runtime;
using namespace nwii::runtime::gx;

GXState nwii::runtime::gx::g_state = {};

static std::unique_ptr<nwii::runtime::gx::IRenderer> g_renderer = nullptr;
static void* g_window = nullptr;

void GX_SetWindow(void* window) { g_window = window; }

void GX_Init() {
    g_renderer = nwii::runtime::gx::IRenderer::Create();
    if (g_renderer) g_renderer->Initialize(nullptr);
}

namespace nwii::runtime {
    extern MMU* g_mmu;
}

std::mutex g_fifo_mutex;
std::vector<uint8_t> g_hw_fifo;
// Whole pictures' commands that come before g_hw_fifo's (blended pictures, GX_Blend*), each parsed
// as a batch of its own; and used buffers to fill again (g_fifo_mutex)
static std::deque<std::vector<uint8_t>> s_fifo_chunks;
static std::vector<std::vector<uint8_t>> s_fifo_spare;

// Frame pacing between the game (CPU thread) and the renderer. The renderer
// reads vertex arrays and textures from RAM as it draws, and the game writes
// the next frame's data (CPU-skinned vertex buffers among them) as soon as it
// moves on; a real GPU has finished the frame by then. When the game hands
// the video interface a new frame buffer (hw_vi.cpp), it waits until the
// renderer has drawn every command sent so far. Before this, late frames
// picked up the next frame's vertices: stray polygons and wrong textures for
// a frame. NWII_NOFRAMESYNC=1 turns it off.
static std::atomic<uint64_t> g_fifo_in{0}, g_fifo_done{0};
namespace nwii::runtime { void GX_WGPIPE_Publish(); }
static std::atomic<uint64_t> g_xfb_waits{0};
static std::mutex s_sync_mutex;
static std::condition_variable s_sync_cv;

extern "C" void nwii_idle_add(uint64_t ns);  // hle/ios.cpp
static uint64_t s_blend_sent_from = 0;  // where the last tick's blended pictures start (0: it had none)

void gx_wait_for_renderer() {
    static const bool off = std::getenv("NWII_NOFRAMESYNC") != nullptr;
    if (off || !g_window) return;
    nwii::runtime::GX_WGPIPE_Publish();
    // Blended pictures come out together with the real one (GX_BlendFinish), three or more to read at
    // once: the game waits for what came before them - its logic runs while they're read, as it does
    // while the real picture is - so the renderer may be up to that one tick behind
    const uint64_t target = s_blend_sent_from ? s_blend_sent_from : g_fifo_in.load();
    if (g_fifo_done.load() >= target) return;
    g_xfb_waits++;
    const auto t0 = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> lk(s_sync_mutex);
        s_sync_cv.wait_for(lk, std::chrono::milliseconds(100),
                           [&] { return g_fifo_done.load() >= target; });
    }
    // (time the game had to spare: hle/ap_gameinterp.cpp's automatic smoothing counts it)
    nwii_idle_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
}

// Display lists are read out of guest RAM when the FIFO is parsed, which is
// long after the game issued the call -- and the game double-buffers those
// buffers, so by then the bytes can already belong to the next frame. The
// GXCallDisplayList seam copies them at the moment of the call; the parser
// takes the copy when one exists.
// Each call queues its own copy under (address, size); the parser takes them in
// the same order. Note: no seam calls GX_DL_Snapshot at present -- display
// lists are served from cache-flush copies instead (fifo_parser.cpp,
// ExpandDisplayList), since the game flushes each list after building it.
static std::mutex g_dl_snap_mtx;
static std::unordered_map<uint64_t, std::deque<std::vector<uint8_t>>> g_dl_snap;

namespace nwii::runtime {
void GX_DL_Snapshot(uint32_t addr, uint32_t size) {
    if (!nwii::runtime::g_mmu || size == 0 || size > (8u << 20)) return;
    std::vector<uint8_t> buf(size);
    if (const uint8_t* p = nwii::runtime::g_mmu->get_ptr(0x80000000u | (addr & 0x1FFFFFFF)))
        std::memcpy(buf.data(), p, size);
    else
        for (uint32_t i = 0; i < size; ++i) buf[i] = nwii::runtime::g_mmu->read8(addr + i);
    std::lock_guard<std::mutex> lk(g_dl_snap_mtx);
    auto& q = g_dl_snap[((uint64_t)(addr & 0x1FFFFFFF) << 24) ^ size];
    if (q.size() >= 64) q.pop_front();  // calls the parser never saw (e.g. recorded into a list)
    q.push_back(std::move(buf));
}

bool GX_DL_Fetch(uint32_t addr, uint32_t size, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lk(g_dl_snap_mtx);
    auto it = g_dl_snap.find(((uint64_t)(addr & 0x1FFFFFFF) << 24) ^ size);
    if (it == g_dl_snap.end() || it->second.empty()) return false;
    out = std::move(it->second.front());
    it->second.pop_front();
    return out.size() == size;
}

// Cache flush records, in push order (see FlushChunk). NWII_NOFLUSHSNAP=1 turns
// them off: the renderer then reads guest RAM whenever it gets to a draw.
static std::mutex g_flush_mtx;
static std::vector<nwii::runtime::gx::FlushRecord> g_flush_pending;
// Blended pictures (game thread; see GX_BlendTap): the picture being copied as it goes by, and the
// real one held back until those before it are made
static nwii::runtime::gx::StreamTap* s_tap = nullptr;
static nwii::runtime::gx::StreamTap s_held;
static bool s_holding = false;
void GX_FlushSnapshot(uint32_t addr, uint32_t len, bool drop) {
    static const bool off = std::getenv("NWII_NOFLUSHSNAP") != nullptr;
    if (off || !nwii::runtime::g_mmu || len == 0 || len > (64u << 20)) return;
    auto chunk = std::make_shared<nwii::runtime::gx::FlushChunk>();
    chunk->addr = addr & 0x3FFFFFFF;
    chunk->len = len;
    // big flushes (textures, loaded files) are written once: just drop any
    // older copy so the renderer reads RAM for them
    if (!drop && len <= (256u << 10)) {
        chunk->data.resize(len);
        if (const uint8_t* p = nwii::runtime::g_mmu->get_ptr(addr);
            p && nwii::runtime::g_mmu->get_ptr(addr + len - 1) == p + len - 1)
            std::memcpy(chunk->data.data(), p, len);
        else
            for (uint32_t i = 0; i < len; ++i) chunk->data[i] = nwii::runtime::g_mmu->read8(addr + i);
    }
    uint64_t pos;
    nwii::runtime::GX_WGPIPE_Publish();  // the flush applies after every byte written so far
    if (s_tap) s_tap->flushes.push_back({s_tap->bytes.size(), chunk});
    if (s_holding) {
        s_held.flushes.push_back({s_held.bytes.size(), std::move(chunk)});
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_fifo_mutex);
        pos = g_fifo_in.load();
    }
    std::lock_guard<std::mutex> lk(g_flush_mtx);
    if (g_flush_pending.size() > 200000) g_flush_pending.clear();
    g_flush_pending.push_back({pos, std::move(chunk)});
}

// Guided in-between pictures (hle/ap_gameinterp.cpp): the halfway values of a CPU-skinned vertex
// array, read from addr now (the game puts the array back right after). The parser keeps them
// beside the array's flushed copy, for the in-between picture's positions. data: those bytes
// instead (the array may hold its real values again).
void GX_MidSnapshot(uint32_t addr, uint32_t len, const uint8_t* data) {
    if (!nwii::runtime::g_mmu || len == 0 || len > (256u << 10)) return;
    auto chunk = std::make_shared<nwii::runtime::gx::FlushChunk>();
    chunk->addr = addr & 0x3FFFFFFF;
    chunk->len = len;
    chunk->mid = true;
    chunk->data.resize(len);
    for (uint32_t i = 0; i < len; ++i) chunk->data[i] = data ? data[i] : nwii::runtime::g_mmu->read8(addr + i);
    uint64_t pos;
    nwii::runtime::GX_WGPIPE_Publish();
    {
        std::lock_guard<std::mutex> lk(g_fifo_mutex);
        pos = g_fifo_in.load();
    }
    std::lock_guard<std::mutex> lk(g_flush_mtx);
    g_flush_pending.push_back({pos, std::move(chunk)});
}

void GX_FlushTakeAll(std::vector<nwii::runtime::gx::FlushRecord>& out) {
    std::lock_guard<std::mutex> lk(g_flush_mtx);
    out.insert(out.end(), std::make_move_iterator(g_flush_pending.begin()),
               std::make_move_iterator(g_flush_pending.end()));
    g_flush_pending.clear();
}

} // namespace nwii::runtime


static std::vector<nwii::runtime::gx::GXCommand> s_carry;

uint64_t g_stat_frames = 0;
uint64_t g_stat_draws = 0;


std::atomic<uint64_t> g_stat_parse_us{0};  // (parsing and decoding: two threads)
uint64_t g_stat_render_us = 0;

void GX_GetClearColor(unsigned char rgba[4]) {
    rgba[0] = (unsigned char)(g_state.clearAR & 0xFF);
    rgba[1] = (unsigned char)(g_state.clearGB >> 8);
    rgba[2] = (unsigned char)(g_state.clearGB & 0xFF);
    rgba[3] = (unsigned char)(g_state.clearAR >> 8);
}

void GX_GetXfb(uint32_t* addr, unsigned* w, unsigned* h, unsigned* stride) {
    *addr   = g_state.xfbAddr;
    *w      = g_state.xfbW;
    *h      = g_state.xfbH;
    *stride = g_state.xfbStride;
}

// NWII_RENDERNICE=<n>: run the renderer's worker threads (parse thread, decode helpers) at a lower
// priority than the game thread. (Tried on a Steam Deck-like 4-core CPU to speed up the game
// thread's in-between picture: no effect at 5 or 10 - its time there is its own work, not being
// pushed aside - so it is off by default.)
static void RendererThreadPriority() {
#ifdef __linux__
    static const int nice = [] { const char* e = std::getenv("NWII_RENDERNICE"); return e ? std::atoi(e) : 0; }();
    if (nice) setpriority(PRIO_PROCESS, (id_t)gettid(), nice);
#endif
}

// Worker threads for decoding a batch's draws (ProcessGXFifo). NWII_DECODETHREADS=N sets
// the thread count including the caller (default: up to 6 on this machine's cores; 1 = no
// workers). Small batches and NWII_SKINDBG (shared debug counters) decode on the caller.
class DecodePool {
public:
    // never destroyed: tearing it down at exit while workers wait on it hung the process
    static DecodePool& get() { static DecodePool* p = new DecodePool; return *p; }

    template <class F> void run(size_t n, F fn) {
        if (workers_.empty() || n < 64 || std::getenv("NWII_SKINDBG")) {
            for (size_t i = 0; i < n; ++i) fn(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            job_ = [&fn](size_t i) { fn(i); };
            n_ = n;
            next_.store(0);
            busy_ = workers_.size();
            ++gen_;
        }
        cv_.notify_all();
        work();
        std::unique_lock<std::mutex> lk(m_);
        done_cv_.wait(lk, [&] { return busy_ == 0; });
        job_ = nullptr;
    }

private:
    DecodePool() {
        const char* e = std::getenv("NWII_DECODETHREADS");
        unsigned hw = std::thread::hardware_concurrency();
        unsigned total = e ? (unsigned)std::max(1, std::atoi(e)) : std::max(1u, std::min(6u, hw > 4 ? hw - 4 : 1u));
        for (unsigned i = 1; i < total; ++i)
            workers_.emplace_back([this] { loop(); });
        for (auto& t : workers_) t.detach();
    }
    void work() {
        for (size_t i; (i = next_.fetch_add(1)) < n_;) job_(i);
    }
    void loop() {
        RendererThreadPriority();
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return gen_ != seen; });
                seen = gen_;
            }
            work();
            std::lock_guard<std::mutex> lk(m_);
            if (--busy_ == 0) done_cv_.notify_one();
        }
    }
    std::vector<std::thread> workers_;
    std::mutex m_;
    std::condition_variable cv_, done_cv_;
    std::function<void(size_t)> job_;
    size_t n_ = 0, busy_ = 0;
    uint64_t gen_ = 0;
    std::atomic<size_t> next_{0};
};

// FIFO bytes taken count as drawn once released (gx_wait_for_renderer)
struct DoneGuard {
    uint64_t n;
    void release() {
        if (!n) return;
        { std::lock_guard<std::mutex> lk(s_sync_mutex); g_fifo_done += n; }
        s_sync_cv.notify_all();
        n = 0;
    }
    ~DoneGuard() { release(); }
};
// Holds the parser's draw-done/token signals until the batch is decoded (and, without early
// release, drawn); the destructor raises them on every path.
struct DeferGuard {
    bool on = true;
    std::vector<nwii::runtime::hw::DeferredSignal> held;  // (take(): this batch's, raised by release)
    bool taken = false;
    void take() { held = nwii::runtime::hw::pe_take_signals(), taken = true; }
    DeferGuard() { nwii::runtime::hw::pe_defer_signals(true); }
    void release() {
        if (on && taken) nwii::runtime::hw::pe_raise_signals(held);
        else if (on) nwii::runtime::hw::pe_defer_signals(false);
        on = false;
    }
    ~DeferGuard() { release(); }
};

namespace {
// A block of finished vertices for one batch's draws. With frame interpolation the renderer also
// reads last frame's vertices (matching draws and blending them), so blocks come from a pool and
// are reused only once the frame after the one they were drawn in has been copied out.
struct EmitBlock {
    std::vector<nwii::runtime::gx::GPUVertex> v;
    std::atomic<uint64_t> free_at{0};  // reusable once nwii_xfb_copies() reaches this
};
// One parsed and decoded batch, waiting to be drawn
struct Batch {
    std::vector<nwii::runtime::gx::GXCommand> frame;
    EmitBlock *blk = nullptr;
    std::shared_ptr<void> snaps;  // its texture/palette snapshots (fifo_parser.h)
    unsigned xfb = 0;             // XFB copies in it
    std::vector<std::shared_ptr<const nwii::runtime::gx::FlushChunk>> retired;  // RAM copies its draws may read, until decoded
};
std::atomic<uint64_t> s_copies_drawn{0};  // nwii_xfb_copies() after the last drawn batch
}  // namespace

// Command vectors are reused: a batch's vector is cleared once drawn and handed to the next
// parse, keeping its capacity. A new vector each batch (megabytes in town) was fresh memory to
// fault in and fill every time, most of the parser's command-building time.
// Clearing one (freeing each draw's bytes and matrices and releasing its shared flush chunks) was
// ~8% of the renderer's thread, and ~15% of the parse thread's when moved there - the parser
// limits the busiest town views - so a thread of its own does it between batches.
// (Never destroyed: at exit, destroying a condition variable the cleaner still waits on blocks
// forever in glibc, and the process hung after "CPU Core exited".)
static std::mutex &s_cmd_pool_m = *new std::mutex;
static std::condition_variable &s_cmd_pool_cv = *new std::condition_variable;
static auto &s_cmd_pool = *new std::vector<std::vector<nwii::runtime::gx::GXCommand>>;
static auto &s_cmd_dirty = *new std::vector<std::vector<nwii::runtime::gx::GXCommand>>;
static void CommandCleaner() {
    for (;;) {
        std::vector<nwii::runtime::gx::GXCommand> v;
        {
            std::unique_lock<std::mutex> lk(s_cmd_pool_m);
            s_cmd_pool_cv.wait(lk, [] { return !s_cmd_dirty.empty(); });
            v = std::move(s_cmd_dirty.back());
            s_cmd_dirty.pop_back();
        }
        v.clear();
        std::lock_guard<std::mutex> lk(s_cmd_pool_m);
        s_cmd_pool.push_back(std::move(v));
    }
}
static std::vector<nwii::runtime::gx::GXCommand> TakeCommandVector() {
    std::lock_guard<std::mutex> lk(s_cmd_pool_m);
    if (s_cmd_pool.empty()) return {};
    auto v = std::move(s_cmd_pool.back());
    s_cmd_pool.pop_back();
    return v;
}
static void RecycleCommandVector(std::vector<nwii::runtime::gx::GXCommand> &&v) {
    static std::once_flag started;
    std::call_once(started, [] { std::thread(CommandCleaner).detach(); });
    std::unique_lock<std::mutex> lk(s_cmd_pool_m);
    if (s_cmd_pool.size() + s_cmd_dirty.size() >= 4) {
        lk.unlock();
        return;  // (v is destroyed here)
    }
    s_cmd_dirty.push_back(std::move(v));
    s_cmd_pool_cv.notify_one();
}

// Takes the FIFO, parses and decodes it into b (false: nothing to draw). With early release the
// game is let go here; otherwise the guards are held until the caller has drawn the batch.
static bool ParseBatch(Batch &b, DoneGuard &done_guard, std::unique_ptr<DeferGuard> &defer) {
    static std::vector<uint8_t> s_parse_buf;
    // NWII_RENDERDELAY_MS=<n> (testing): stall the renderer before each drain so
    // it runs further behind the game, to provoke CPU/GPU memory races
    static const int s_delay_ms = std::getenv("NWII_RENDERDELAY_MS") ? std::atoi(std::getenv("NWII_RENDERDELAY_MS")) : 0;
    if (s_delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(s_delay_ms));
    uint64_t taken = 0;
    static uint64_t s_taken_total = 0;  // FIFO bytes moved into s_parse_buf so far
    {
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        if (!s_fifo_chunks.empty()) {
            std::vector<uint8_t> c = std::move(s_fifo_chunks.front());
            s_fifo_chunks.pop_front();
            taken = c.size();
            if (s_parse_buf.empty()) s_parse_buf.swap(c);
            else s_parse_buf.insert(s_parse_buf.end(), c.begin(), c.end());
            if (s_fifo_spare.size() < 8 && c.capacity()) s_fifo_spare.push_back(std::move(c));
        } else if (!g_hw_fifo.empty()) {
            taken = g_hw_fifo.size();
            s_parse_buf.insert(s_parse_buf.end(), g_hw_fifo.begin(),
                               g_hw_fifo.end());
            g_hw_fifo.clear();
        }
    }
    s_taken_total += taken;
    done_guard.n = taken;
    if (s_parse_buf.empty()) return false;
    defer = std::make_unique<DeferGuard>();

    auto t0 = std::chrono::steady_clock::now();
    std::vector<nwii::runtime::gx::GXCommand> commands = TakeCommandVector();
    static size_t s_cmd_hint = 0;  // last batch's size: avoids regrowing (moving) every command
    commands.reserve(s_cmd_hint);
    nwii::runtime::gx::FifoParser::SetStreamBase(s_taken_total - s_parse_buf.size());
    nwii::runtime::gx::FifoParser::Parse(s_parse_buf, commands);
    b.snaps = nwii::runtime::gx::TakeParseSnaps();
    auto t1 = std::chrono::steady_clock::now();
    g_stat_parse_us +=
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    static const bool s_sample = std::getenv("NWII_SAMPLE") != nullptr;
    if (s_sample && !s_parse_buf.empty()) {
        static size_t last_size = 0;
        static int stuck_ticks = 0, dumps = 0;
        if (s_parse_buf.size() == last_size) {
            if (++stuck_ticks == 60 && dumps < 8) {
                dumps++;
                stuck_ticks = 0;
                std::cout << "[GX] stalled remainder " << std::dec
                          << s_parse_buf.size() << " bytes, head:" << std::hex;
                for (size_t i = 0; i < s_parse_buf.size() && i < 24; i++)
                    std::cout << " " << (unsigned)s_parse_buf[i];
                std::cout << std::dec << "\n";
            }
        } else {
            last_size = s_parse_buf.size();
            stuck_ticks = 0;
        }
    }

    if (s_parse_buf.size() > (4u << 20))
        s_parse_buf.clear();

    

    // "sometimes only Press any button" frames. Dolphin has no such boundary

    
    
    s_cmd_hint = std::max(s_cmd_hint, commands.size() + commands.size() / 4);
    // carry the batch by moving the whole vector when nothing is held over
    // (always, unless NWII_FRAMEBATCH): moving each command twice was ~10% of
    // the render thread
    if (s_carry.empty())
        s_carry = std::move(commands);
    else
        s_carry.insert(s_carry.end(), std::make_move_iterator(commands.begin()),
                       std::make_move_iterator(commands.end()));

    int last_frame_end = -1;
    int prev_frame_end = -1; 
    // The window shows the last XFB copy (captured by the renderer), so a
    // partly drawn EFB never reaches the screen and everything parsed can be
    // drawn right away. Drawing every frame matters: skipping an older
    // frame's draws also skipped its render-to-texture passes, leaving stale
    // or blank textures for a frame. NWII_FRAMEBATCH=1 restores the old
    // hold-until-XFB-copy batching that drops all but the newest frame.
    static const bool frame_batch = std::getenv("NWII_FRAMEBATCH") != nullptr;
    if (!frame_batch) last_frame_end = (int)s_carry.size() - 1;
    for (size_t i = 0; frame_batch && i < s_carry.size(); ++i) {
        const auto &c = s_carry[i];
        if (c.type == nwii::runtime::gx::GXCommandType::BPRegister &&
            c.reg == 0x52 && (c.val & 0x4000)) {
            prev_frame_end = last_frame_end;
            last_frame_end = (int)i;
        }
    }
    if (last_frame_end < 0)
        return false;

    

    

    

    std::vector<nwii::runtime::gx::GXCommand> &frame = b.frame;
    if (last_frame_end == (int)s_carry.size() - 1 && prev_frame_end < 0) {
        frame = std::move(s_carry);
        s_carry.clear();
    } else {
        frame.reserve(s_carry.size());
        for (int i = 0; i <= last_frame_end; ++i) {
            auto &c = s_carry[i];
            if (i <= prev_frame_end &&
                c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive)
                continue;
            frame.push_back(std::move(c));
        }
        s_carry.erase(s_carry.begin(), s_carry.begin() + last_frame_end + 1);
    }

    // NWII_FRAMESIG: per-frame signature (draw count + TEV colour/konst regs
    // + alpha test). If the WARNING "press" blink exists in our command
    // stream, some field here must alternate between frames.
    static const bool framesig = std::getenv("NWII_FRAMESIG") != nullptr;
    if (framesig && g_stat_frames < 240) {
        size_t draws = 0, verts = 0;
        for (const auto &c : frame)
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) {
                draws++;
                verts += c.raw ? c.raw->count : (c.emitted_n ? c.emitted_n : c.vertices.size());
            }
        // Sampled hash of guest MEM1: distinguishes "game logic frozen" from
        // "logic running but the screen is legitimately static".
        uint32_t ramsig = 0;
        if (nwii::runtime::g_mmu) {
            for (uint32_t a = 0x80003000; a < 0x81800000; a += 4096)
                ramsig = ramsig * 33 + nwii::runtime::g_mmu->read32(a);
        }
        // Hash the actual draw payloads and XF matrix payloads: counts alone
        // can't distinguish "static screen" from "animation we drop".
        uint32_t drawsig = 0, xfsig = 0;
        for (const auto &c : frame) {
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive && c.raw)
                for (size_t i = 0; i < c.raw->bytes.size(); i += 4)
                    drawsig = drawsig * 33 + c.raw->bytes[i];
            if (c.type == nwii::runtime::gx::GXCommandType::XFRegister)
                for (float f : c.payload) {
                    uint32_t u; std::memcpy(&u, &f, 4);
                    xfsig = xfsig * 33 + u;
                }
        }
        uint32_t tevsig = 0;
        for (int r = 0xE0; r <= 0xE7; r++) tevsig = tevsig * 33 + g_state.bp[r];
        std::cout << "[FRAMESIG] f=" << g_stat_frames << " draws=" << draws
                  << " verts=" << verts << " tev=" << std::hex << tevsig
                  << " draw=" << drawsig << " xf=" << xfsig
                  << " ram=" << ramsig
                  << " alpha=" << g_state.bp[0xF3] << " cmode=" << g_state.bp[0x41]
                  << std::dec << "\n";
    }

    for (const auto &c : frame)
        if (c.type == nwii::runtime::gx::GXCommandType::BPRegister &&
            c.reg == 0x52 && (c.val & 0x4000))
            ++g_stat_frames, ++b.xfb;
    if (s_carry.empty()) b.retired = nwii::runtime::gx::FifoParser::OverlayRetiredTake();
    return true;
}

// Builds the vertices of a parsed batch's draws and lets the game go (early release).
static void DecodeBatch(Batch &b, DoneGuard &done_guard, std::unique_ptr<DeferGuard> &defer) {
    std::vector<nwii::runtime::gx::GXCommand> &frame = b.frame;
    // Decode only the surviving frame's draws (stale frames' draws were
    // dropped above and their vertices are never built). Each draw decodes
    // from its own parse-time snapshot, so they are spread over worker threads.
    auto d0 = std::chrono::steady_clock::now();
    {
        static std::vector<nwii::runtime::gx::GXCommand *> draws;
        draws.clear();
        for (auto &c : frame)
            if (c.type == nwii::runtime::gx::GXCommandType::DrawPrimitive) draws.push_back(&c);
        g_stat_draws += draws.size();
        // one block for the batch's finished vertices, each draw a slot of its vertex count
        // (a free one from the pool; DrawBatch marks when it can be reused)
        static std::vector<std::unique_ptr<EmitBlock>> pool;
        const uint64_t copies = s_copies_drawn.load();
        EmitBlock *blk = nullptr;
        for (auto &p : pool)
            if (p->free_at.load() <= copies && (!blk || p->v.capacity() > blk->v.capacity())) blk = p.get();
        if (!blk) { pool.push_back(std::make_unique<EmitBlock>()); blk = pool.back().get(); }
        blk->free_at.store(~0ull);
        b.blk = blk;
        auto &emit_block = blk->v;
        size_t total = 0;
        // (and room for a model's record before them: gx/mesh_cache.h)
        constexpr size_t kRec = (sizeof(nwii::runtime::gx::MeshRec) + sizeof(nwii::runtime::gx::GPUVertex) - 1) / sizeof(nwii::runtime::gx::GPUVertex);
        static_assert(nwii::runtime::gx::MeshStride(nwii::runtime::gx::kMeshMaxTc) * sizeof(float) <= sizeof(nwii::runtime::gx::GPUVertex));
        for (auto *c : draws) total += c->raw ? c->raw->count + kRec : 0;
        if (emit_block.size() < total) emit_block.resize(total + total / 4);
        size_t at = 0;
        for (auto *c : draws) {
            if (!c->raw) continue;
            c->emit_dst = emit_block.data() + at;
            at += c->raw->count + kRec;
        }
        DecodePool::get().run(draws.size(), [](size_t i) {
            nwii::runtime::gx::FifoParser::DecodeDraw(*draws[i]);
        });
        b.retired.clear();
        nwii::runtime::gx::MeshCacheTick(b.xfb);
    }
    auto d1 = std::chrono::steady_clock::now();
    uint64_t decode_us =
        std::chrono::duration_cast<std::chrono::microseconds>(d1 - d0).count();
    g_stat_parse_us += decode_us;

    // [GXPROF]: once a second, split the drain cost by cause. Prints in
    // headless too (the [STAT] line is window-only), so the 3D-scene
    // bottleneck can be measured without a display.
    {
        namespace fp = nwii::runtime::gx;
        extern uint64_t g_prof_decode_us_accum;
        g_prof_decode_us_accum += decode_us;
        static auto last = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last).count() >= 2) {
            last = now;
            std::cout << std::dec << "[GXPROF] parse+decode_ms=" << g_stat_parse_us / 1000
                      << " (decode_ms=" << g_prof_decode_us_accum / 1000 << ")"
                      << " draws_snap=" << fp::g_prof_draws
                      << " draw_bytes=" << fp::g_prof_draw_bytes
                      << " dl_calls=" << fp::g_prof_dl_calls
                      << " dl_bytes=" << fp::g_prof_dl_bytes
                      << " dl_ms=" << fp::g_prof_dl_us / 1000
                      << " snap_ms=" << fp::g_prof_snap_us / 1000
                      << " dl_loadindx=" << fp::g_prof_dl_loadindx
                      << " dl_hits=" << fp::g_prof_dl_hits
                      << " unknown=" << fp::g_prof_unknown
                      << " sync_waits=" << g_xfb_waits.load() << "\n";
            g_prof_decode_us_accum = 0;
            fp::g_prof_draws = 0;
            fp::g_prof_draw_bytes = 0;
            fp::g_prof_dl_calls = 0;
            fp::g_prof_dl_bytes = 0;
            fp::g_prof_unknown = 0;
            fp::g_prof_dl_us = 0;
            fp::g_prof_snap_us = 0;
            fp::g_prof_dl_loadindx = 0;
            fp::g_prof_dl_hits = 0;
        }
    }

    // Everything the draw phase needs from guest RAM is now copied (vertices
    // decoded, flushed ranges and display lists taken at parse, texels and
    // palette loads snapshotted - fifo_parser.h), so the game is released
    // here and builds its next frame while this one is drawn. Waiting for the
    // draw as well made game and renderer take turns, and their times added up:
    // the wide Harmonica Town view (~2250 draws) fell to 20 fps. The HUD flicker
    // first blamed on this (2026-10-22) was the uninitialised-vertex bug; with
    // that fixed it showed no flashes. Default since 2026-10-25;
    // NWII_SERIALRENDER=1 restores the old order.
    if (nwii::runtime::gx::EarlyReleaseOn()) {
        defer->release();
        done_guard.release();
    }
}

// Draws a parsed batch (GL thread) and marks when its vertex block can be reused
static void DrawBatch(Batch &b) {
    nwii::runtime::gx::UseRenderSnaps(b.snaps);
    if (g_window) {
        if (!g_renderer) {
            g_renderer = nwii::runtime::gx::IRenderer::Create();
            g_renderer->Initialize(nullptr);
        }
        if (g_renderer) {
            auto r0 = std::chrono::steady_clock::now();
            g_renderer->Render(b.frame);
            auto r1 = std::chrono::steady_clock::now();
            g_stat_render_us +=
                std::chrono::duration_cast<std::chrono::microseconds>(r1 - r0)
                    .count();
        }
    }
    extern uint64_t nwii_xfb_copies();
    bool nwii_interp_on();
    static const bool keep = nwii_interp_on();
    const uint64_t copies = nwii_xfb_copies();
    s_copies_drawn.store(copies);
    if (b.blk) b.blk->free_at.store(keep ? copies + 2 : copies);
    if (!keep) RecycleCommandVector(std::move(b.frame));  // (the renderer's interpolation looks back at it)
}

// Parsing on its own thread (default with a window and early release; NWII_SYNCPARSE=1 parses
// on the GL thread as before). Parse + decode took ~10-14 ms a frame in town on the thread that
// also draws (~16-23 ms with frame interpolation), so the two no longer fit in 33 ms together.
// The parse thread queues decoded batches for ProcessGXFifo to draw, and keeps at most one
// whole frame queued ahead of the renderer: until it is drawn, the FIFO is not taken, so the
// game (waiting for its bytes to count as drawn, gx_wait_for_renderer) stays within a frame.
static std::mutex s_q_m;
static std::condition_variable s_q_cv;
static std::deque<Batch> s_queue;
static unsigned s_queued_frames = 0;
static std::atomic<bool> s_parse_stop{false};
static std::thread *s_parse_thread = nullptr;

// Whole frames the parse thread may have queued for the renderer. One kept the game within a
// frame of the screen, but parse and draw then took turns (the next parse waited for the draw):
// ~10 + ~8 ms a frame, too slow for the 60 a second of the game-side interpolation
// (hle/ap_gameinterp.cpp), which therefore gets two. NWII_PARSEAHEAD=<n> sets it.
static bool TwoStage();
static unsigned ParseAhead() {
    static const unsigned n = [] {
        if (const char *e = std::getenv("NWII_PARSEAHEAD")) return (unsigned)std::max(1, std::atoi(e));
        extern bool nwii_game_interp();
        return nwii_game_interp() ? (TwoStage() ? 3u : 2u) : 1u;  // (one more: the one being decoded)
    }();
    return n;
}

static bool ParseThreadOn() {
    static const bool on = g_window && nwii::runtime::gx::EarlyReleaseOn() && !std::getenv("NWII_SYNCPARSE");
    return on;
}

// Decoding on a thread of its own, so that the next picture is parsed meanwhile (with the game's
// in-between pictures; NWII_ONESTAGE=1: in turns, as before). In the mine district each took
// ~3.5 ms a picture, and in turns they held 120 Hz at ~100 pictures a second. One batch waits at
// most. In order: a batch's signals, its bytes counting as drawn, and the end of the RAM copies the
// parser let go (a copy an earlier batch still reads can only be let go by a later one).
struct DecodeJob {
    Batch b;
    DoneGuard done{0};
    std::unique_ptr<DeferGuard> defer;
    bool draw = true;  // (false: nothing to draw, but its signals and bytes wait their turn)
};
static std::deque<std::unique_ptr<DecodeJob>> s_decode_q;  // (s_q_m)
static std::thread *s_decode_thread = nullptr;
static bool TwoStage() {
    extern bool nwii_game_interp();
    static const bool on = nwii_game_interp() && !std::getenv("NWII_ONESTAGE") && !std::getenv("NWII_FRAMEBATCH") &&
                           !std::getenv("NWII_SKINDBG");
    return on;
}
static void Queue(Batch &&b) {
    std::lock_guard<std::mutex> lk(s_q_m);
    s_queue.push_back(std::move(b));
}
static void DecodeLoop() {
    RendererThreadPriority();
    for (;;) {
        std::unique_ptr<DecodeJob> j;
        {
            std::unique_lock<std::mutex> lk(s_q_m);
            s_q_cv.wait(lk, [] { return s_parse_stop.load() || !s_decode_q.empty(); });
            if (s_parse_stop.load()) return;
            j = std::move(s_decode_q.front());
            s_decode_q.pop_front();
        }
        s_q_cv.notify_all();
        if (!j->draw) continue;
        DecodeBatch(j->b, j->done, j->defer);
        Queue(std::move(j->b));
    }
}

static void ParseLoop() {
    RendererThreadPriority();
    while (!s_parse_stop.load()) {
        {
            std::unique_lock<std::mutex> lk(s_q_m);
            s_q_cv.wait(lk, [] { return s_parse_stop.load() || s_queued_frames < ParseAhead(); });
        }
        if (s_parse_stop.load()) break;
        bool has;
        {
            std::lock_guard<std::mutex> lk(g_fifo_mutex);
            has = !g_hw_fifo.empty() || !s_fifo_chunks.empty();
        }
        if (!has) {
            nwii::runtime::host::SleepUs(200);
            continue;
        }
        auto j = std::make_unique<DecodeJob>();
        j->draw = ParseBatch(j->b, j->done, j->defer);
        if (!j->draw && !(TwoStage() && j->defer)) continue;
        {
            std::lock_guard<std::mutex> lk(s_q_m);
            s_queued_frames += j->b.xfb;
        }
        if (!TwoStage()) {
            DecodeBatch(j->b, j->done, j->defer);
            Queue(std::move(j->b));
            continue;
        }
        j->defer->take();
        {
            std::unique_lock<std::mutex> lk(s_q_m);
            s_q_cv.wait(lk, [] { return s_parse_stop.load() || s_decode_q.empty(); });
            s_decode_q.push_back(std::move(j));
        }
        s_q_cv.notify_all();
    }
}

void ProcessGXFifo() {
    if (ParseThreadOn()) {
        if (!s_parse_thread) {
            if (TwoStage()) s_decode_thread = new std::thread(DecodeLoop);
            s_parse_thread = new std::thread(ParseLoop);
        }
        // only what is queued now: batches arriving meanwhile wait for the next pass, so the
        // window still gets presented
        size_t n;
        {
            std::lock_guard<std::mutex> lk(s_q_m);
            n = s_queue.size();
        }
        for (; n; --n) {
            Batch b;
            {
                std::lock_guard<std::mutex> lk(s_q_m);
                b = std::move(s_queue.front());
                s_queue.pop_front();
            }
            DrawBatch(b);
            {
                std::lock_guard<std::mutex> lk(s_q_m);
                s_queued_frames -= b.xfb;
            }
            s_q_cv.notify_all();
            // NWII_ONEPERPASS=1 (experiment): one picture a pass, so the window is presented between
            // pictures (drawing two in one pass made 12 ms passes); with a swap that waits a whole
            // refresh the renderer then cannot catch up
            static const bool one = std::getenv("NWII_ONEPERPASS") != nullptr;
            if (b.xfb && one) break;
        }
        return;
    }
    Batch b;
    DoneGuard done{0};
    std::unique_ptr<DeferGuard> defer;
    if (ParseBatch(b, done, defer)) DecodeBatch(b, done, defer), DrawBatch(b);
}

// Stops the parse thread (before the GL context goes away at exit)
void GX_StopParseThread() {
    if (!s_parse_thread) return;
    s_parse_stop.store(true);
    s_q_cv.notify_all();
    s_parse_thread->join();
    if (s_decode_thread) s_decode_thread->join();
}

namespace nwii::runtime {

// debug hooks for one byte (NWII_GXDUMP / NWII_WGSEG / NWII_WGTRACE)
static void wgp_debug(uint8_t b) {

    static const char* s_dump_path = std::getenv("NWII_GXDUMP");
    static const char* s_seg_path = std::getenv("NWII_WGSEG");
    if (s_dump_path) {
        static FILE* f = fopen(s_dump_path, "wb");
        static size_t n = 0;
        if (f && n < 4000000) {
            fputc(b, f);
            fflush(f);
            ++n;
        }
    }

    
    if (const char* segp = s_seg_path) {
        static FILE* sf = fopen(segp, "w");
        static uint64_t off = 0;
        static uint32_t last_pc = 0;
        extern CPUContext* g_ctx_ptr;
        uint32_t pc = g_ctx_ptr ? g_ctx_ptr->pc : 0;
        if (sf && pc != last_pc) {
            fprintf(sf, "%llx %x\n", (unsigned long long)off, pc);
            last_pc = pc;
        }
        ++off;
    }

    
    static const bool wgtrace = std::getenv("NWII_WGTRACE") != nullptr;
    if (wgtrace) {
        static int zeros = 0;
        static int logged = 0;
        static uint8_t prev = 0xFF;
        static int vcd_collect = 0;      
        static uint32_t vcd_val = 0;
        static uint8_t vcd_reg = 0;
        extern CPUContext* g_ctx_ptr;
        if (vcd_collect > 0) {
            vcd_val = (vcd_val << 8) | b;
            if (--vcd_collect == 0)
                std::cout << "[WGP] VCD 0x" << std::hex << (unsigned)vcd_reg
                          << " = 0x" << vcd_val << " lr=0x"
                          << (g_ctx_ptr ? g_ctx_ptr->lr : 0) << std::dec << "\n";
        } else if (prev == 0x08 && (b == 0x50 || b == 0x60) && g_ctx_ptr &&
                   (g_ctx_ptr->pc == 0x800bbbac)) {
            vcd_collect = 4; vcd_val = 0; vcd_reg = b;
        }
        prev = b;
        if (b == 0) {
            ++zeros;
        } else {
            if (zeros >= 24 && b >= 0x80 && logged < 16 && g_ctx_ptr) {
                std::cout << "[WGP] draw 0x" << std::hex << (unsigned)b
                          << " after " << std::dec << zeros << " zeros pc=0x"
                          << std::hex << g_ctx_ptr->pc << " lr=0x"
                          << g_ctx_ptr->lr << std::dec << "\n";
                ++logged;
            }
            zeros = 0;
        }
    }
}

// Write-gather pipe bytes are staged on the game thread (the only writer) and handed to the
// renderer in chunks: locking g_fifo_mutex for every 1-8 byte write was ~10% of the game thread.
// GX_WGPIPE_Publish() moves the staged bytes into g_hw_fifo and counts them in g_fifo_in; it runs
// when 8 KB are staged, before a cache-flush snapshot records its FIFO position, before waiting
// for the renderer, and from the interrupt poll (ios.cpp), so idle-waiting never strands bytes.
// (A fixed buffer and a cached redirect check: through a std::vector, the FIFO register reads in
// other files and the env checks, each 1-8 byte write cost ~13% of the game thread in the busiest
// town views, ~1 MB of commands a picture.)
// (Most writes never come here: the memory accessors store straight at g_wgp_cur while it is
// below g_wgp_limit, see MMU::pipe_store. The limit is null until the first write has looked at
// the debug switches, and while the writes are redirected.)
static constexpr size_t kWgpStage = 8192;
static uint8_t s_wgp_stage[kWgpStage + 64];
uint8_t *g_wgp_cur = s_wgp_stage, *g_wgp_limit = nullptr;

static std::chrono::steady_clock::time_point s_hold_from;
// A show of the game's (it copies the picture out and waits for the GPU to finish), of a tick with
// blended pictures: the wait is over at once. The renderer got to that point only when it had read
// the pictures made in between too (~6 ms each in the mine district), and the game's ticks ran late;
// what it reads later was copied when the game flushed it, and gx_wait_for_renderer keeps the
// renderer within a tick.
static bool s_finish_now = false;
void GX_BlendShow(bool on) {
    void GX_WGPIPE_Publish();
    GX_WGPIPE_Publish();
    s_finish_now = on;
}
void GX_BlendRelease();
void GX_WGPIPE_Publish() {
    const size_t s_wgp_n = g_wgp_cur - s_wgp_stage;
    if (s_holding && std::chrono::steady_clock::now() - s_hold_from > std::chrono::milliseconds(50)) GX_BlendRelease();
    if (!s_wgp_n) return;
    if (s_finish_now) {
        static constexpr uint8_t kDrawDone[5] = {0x61, 0x45, 0, 0, 2};
        if (uint8_t* at = std::search(s_wgp_stage, g_wgp_cur, kDrawDone, kDrawDone + 5); at != g_wgp_cur) {
            std::memset(at, 0, 5);  // (no-ops: the renderer doesn't signal it again)
            nwii::runtime::hw::pe_finish_now();
        }
    }
    if (s_tap) s_tap->bytes.insert(s_tap->bytes.end(), s_wgp_stage, g_wgp_cur);
    if (s_holding) {
        s_held.bytes.insert(s_held.bytes.end(), s_wgp_stage, g_wgp_cur);
    } else {
        std::lock_guard<std::mutex> lock(g_fifo_mutex);
        g_hw_fifo.insert(g_hw_fifo.end(), s_wgp_stage, s_wgp_stage + s_wgp_n);
        g_fifo_in.fetch_add(s_wgp_n, std::memory_order_relaxed);
    }
    g_wgp_cur = s_wgp_stage;
}

static bool wgp_debug_on() {
    static const bool debug = std::getenv("NWII_GXDUMP") || std::getenv("NWII_WGSEG") ||
                              std::getenv("NWII_WGTRACE");
    return debug;
}

static bool s_wgp_redirect = false;
static void wgp_set_limit() {
    g_wgp_limit = s_wgp_redirect || wgp_debug_on() ? nullptr : s_wgp_stage + kWgpStage;
}

static inline void wgp_push_n(const uint8_t* p, size_t n) {
    if (wgp_debug_on())
        for (size_t i = 0; i < n; ++i) wgp_debug(p[i]);
    else if (!g_wgp_limit)
        wgp_set_limit();
    std::memcpy(g_wgp_cur, p, n);
    g_wgp_cur += n;
    if (g_wgp_cur >= s_wgp_stage + kWgpStage) GX_WGPIPE_Publish();
}

// Blended pictures (gx/stream_blend.cpp; hle/ap_gameinterp.cpp runs this): the game draws a
// tick's first in-between picture, copied as it goes by (GX_BlendTap), and its real one, held back
// (GX_BlendHold); then the pictures between the two are made and sent ahead of it (GX_BlendFinish).
// Held commands are let go as they are when the game waits for something meanwhile, which might
// be them (GX_BlendIdle), and after 50 ms.
static nwii::runtime::gx::StreamTap s_blend_taps[8];
static uint64_t s_hold_n = 0;
void GX_BlendNone() { s_blend_sent_from = 0; }  // a tick without them
void GX_BlendTap(int k) {  // -1: no more
    GX_WGPIPE_Publish();
    s_tap = k >= 0 && k < 8 ? &s_blend_taps[k] : nullptr;
    if (s_tap) s_tap->clear();
}
void GX_BlendHold() {
    GX_WGPIPE_Publish();
    s_held.clear();
    s_holding = true, ++s_hold_n;
    s_hold_from = std::chrono::steady_clock::now();
}
// a picture's commands to the renderer, as a batch of their own (its buffer is replaced by a used one)
static void SendTap(nwii::runtime::gx::StreamTap& p) {
    const uint64_t base = g_fifo_in.load(), n = p.bytes.size();
    if (!p.flushes.empty()) {  // (first: the parser takes the flushes after the bytes)
        std::lock_guard<std::mutex> lk(g_flush_mtx);
        for (auto& f : p.flushes) g_flush_pending.push_back({base + f.pos, std::move(f.chunk)});
    }
    p.flushes.clear();
    if (!n) return;
    std::lock_guard<std::mutex> lk(g_fifo_mutex);
    if (!g_hw_fifo.empty()) s_fifo_chunks.push_back(std::move(g_hw_fifo)), g_hw_fifo = {};
    s_fifo_chunks.push_back(std::move(p.bytes));
    p.bytes = {};
    if (!s_fifo_spare.empty()) p.bytes = std::move(s_fifo_spare.back()), s_fifo_spare.pop_back(), p.bytes.clear();
    g_fifo_in.fetch_add(n, std::memory_order_relaxed);
}
void GX_BlendRelease() {
    if (!s_holding) return;
    s_holding = false;
    SendTap(s_held);
}
bool GX_BlendHeld() { return s_holding; }
// The game waits with commands held back (its idle loop). Usually for the picture before, still
// being drawn; when everything sent has been drawn and it still waits a millisecond on, they are let go.
void GX_BlendIdle() {
    static std::chrono::steady_clock::time_point since;
    static bool waiting = false;
    static uint64_t hold = 0;
    if (g_fifo_done.load() < g_fifo_in.load()) { waiting = false; return; }
    const auto now = std::chrono::steady_clock::now();
    if (!waiting || hold != s_hold_n) waiting = true, hold = s_hold_n, since = now;
    else if (now - since > std::chrono::milliseconds(1)) waiting = false, GX_BlendRelease();
}
// The real picture is drawn: makes n pictures between tap 0 (at) and it - alpha[i] of the way from
// last tick to this one, with their times - and lets it go. Returns how many were made.
int GX_BlendFinish(float at, const float* alpha, const uint32_t* stamp, int n) {
    GX_WGPIPE_Publish();
    static nwii::runtime::gx::StreamBlend blend;
    static nwii::runtime::gx::StreamTap out;
    static const int check = std::getenv("NWII_BLENDCHECK") ? std::atoi(std::getenv("NWII_BLENDCHECK")) : 0;
    static const bool log = std::getenv("NWII_BLENDLOG") != nullptr || check;
    static uint64_t ticks = 0, released = 0, failed = 0, made = 0;
    static double prep_ms = 0, make_ms = 0;
    auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    int sent = 0;
    ++ticks;
    if (!s_holding) {
        ++released;
    } else {
        s_holding = false;
        s_blend_sent_from = g_fifo_in.load();
        const double t0 = now();
        const bool ok = blend.Prepare(s_blend_taps[0], s_held);
        const double t1 = now();
        prep_ms += t1 - t0;
        if (!ok) {
            ++failed;
            if (log) std::printf("[BLEND] not blended: %s\n", blend.why.c_str());
        }
        for (int i = 0; ok && i < n; ++i) {
            blend.Make((alpha[i] - at) / (1.f - at), alpha[i], stamp[i], out);
            if (check && ticks % 30 == 0) {  // (the game drew it too: tap i + 1)
                std::printf("[BLENDCHECK] picture %.2f, against the game's own: %s\n", alpha[i], nwii::runtime::gx::StreamBlend::Compare(out, s_blend_taps[i + 1]).c_str());
                std::printf("[BLENDCHECK]   (the first picture instead: %s)\n", nwii::runtime::gx::StreamBlend::Compare(s_blend_taps[0], s_blend_taps[i + 1]).c_str());
            }
            if (check != 1) SendTap(out), ++sent;
        }
        made += sent;
        make_ms += now() - t1;
        SendTap(s_held);
    }
    if (log && ticks % 150 == 0) {
        std::printf("[BLEND] 150 ticks: %llu pictures made, %llu ticks let go early, %llu not alike; lining up %.2f ms, making %.2f ms a tick; "
                    "last: %zu commands, %zu values, %zu places out of step (%zu + %zu commands)\n",
                    (unsigned long long)made, (unsigned long long)released, (unsigned long long)failed, prep_ms / 150, make_ms / 150,
                    blend.commands, blend.patches, blend.resyncs, blend.only_a, blend.only_r);
        made = released = failed = 0, prep_ms = make_ms = 0;
    }
    return sent;
}

// The game can point the CPU's FIFO at a RAM buffer other than the GPU's (display list
// building); those writes go to RAM instead of the pipe. Worked out again whenever either base
// register is written (GX_WGPIPE_RegsChanged, from hw_pi.cpp/hw_cp.cpp).
void GX_WGPIPE_RegsChanged() {
    uint32_t base, end, wptr;
    nwii::runtime::hw::pi_fifo_get(base, end, wptr);
    s_wgp_redirect = base != 0 && (base & 0x03FFFFFF) != (nwii::runtime::hw::cp_fifo_base_reg() & 0x03FFFFFF);
    wgp_set_limit();
}

static void wgp_redirect_n(const uint8_t* p, size_t n) {
    uint32_t base, end, wptr;
    nwii::runtime::hw::pi_fifo_get(base, end, wptr);
    for (size_t i = 0; i < n; ++i) {
        nwii::runtime::g_mmu->write8(0x80000000u | (wptr & 0x01FFFFFFu), p[i]);
        wptr += 1;
        if ((wptr & 0x03FFFFFF) > (end & 0x03FFFFFF))
            wptr = base;
    }
    nwii::runtime::hw::pi_fifo_set_wptr(wptr);
}

static inline void wgp_write(const uint8_t* p, size_t n) {
    if (__builtin_expect(s_wgp_redirect, 0) && nwii::runtime::g_mmu) wgp_redirect_n(p, n);
    else wgp_push_n(p, n);
}

void GX_WGPIPE_Write8(uint8_t val) {
    wgp_write(&val, 1);
}

void GX_WGPIPE_Write16(uint16_t val) {
    const uint16_t b = __builtin_bswap16(val);
    wgp_write((const uint8_t *)&b, 2);
}

void GX_WGPIPE_Write32(uint32_t val) {
    const uint32_t b = __builtin_bswap32(val);
    wgp_write((const uint8_t *)&b, 4);
}

void GX_WGPIPE_WriteF32(float val) {
    union { float f; uint32_t i; } u; u.f = val;
    GX_WGPIPE_Write32(u.i);
}

void GX_WGPIPE_WriteF64(double val) {
    union { double d; uint64_t i; } u; u.d = val;
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = (uint8_t)(u.i >> (56 - 8 * i));
    wgp_write(b, 8);
}

} 
uint64_t g_prof_decode_us_accum = 0;
