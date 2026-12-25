#include <utility>
#include <iostream>
#include <vector>
#include "runtime/gx/fifo_parser.h"
#include "runtime/gx/mesh_cache.h"
#define XXH_INLINE_ALL
#include <xxhash.h>
#include "runtime/gx_state.h"
#include "runtime/cpu_context.h"
#include "runtime/hw/hw.h"
#include "runtime/config.h"
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <chrono>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <deque>
#include <array>
#include <cmath>

bool nwii_interp_on();  // renderer_gl.cpp
bool nwii_guided_interp();  // hle/ap_gameinterp.cpp
bool nwii_widescreen();  // renderer_gl.cpp

namespace nwii::runtime::hle {
uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format);
}
namespace nwii::runtime {
extern MMU* g_mmu;
void GX_FlushTakeAll(std::vector<nwii::runtime::gx::FlushRecord>& out);
}

namespace {

// Render-time RAM snapshots, one set per batch (see fifo_parser.h): the parser fills the newest
// set while the renderer may still be drawing an older batch from its own (parse thread, gx.cpp)
struct SnapSet {
    // texture bytes by address; shared with the previous batch's set when unchanged
    std::unordered_map<uint32_t, std::shared_ptr<const std::vector<uint8_t>>> tex;
    std::map<uint64_t, std::deque<std::vector<uint8_t>>> tlut;
};
std::shared_ptr<SnapSet> s_parse_snaps = std::make_shared<SnapSet>();   // parse side
std::shared_ptr<SnapSet> s_render_snaps = std::make_shared<SnapSet>();  // draw side
// Texture copies by address, kept across batches until a flush or invalidate touches them
// (TexKeepPrune at each Parse); each batch's set shares them
std::map<uint32_t, std::shared_ptr<const std::vector<uint8_t>>> s_tex_keep;


void CopyGuest(uint32_t addr, uint32_t n, uint8_t* out) {
    nwii::runtime::MMU* m = nwii::runtime::g_mmu;
    const uint8_t* a = m ? m->get_ptr(addr) : nullptr;
    const uint8_t* b = (m && n) ? m->get_ptr(addr + n - 1) : nullptr;
    if (a && b && b == a + (n - 1)) { std::memcpy(out, a, n); return; }
    for (uint32_t i = 0; i < n; ++i) out[i] = m ? m->read8(addr + i) : 0;
}

uint64_t TlutKey(uint32_t src, uint32_t dst, uint32_t bytes) {
    return (uint64_t)src << 32 ^ (uint64_t)dst << 12 ^ bytes;
}
using nwii::runtime::gx::FlushChunk;
using nwii::runtime::gx::FlushRecord;
// The GPU's view of flushed ranges at the parse position: start -> chunk.
std::map<uint32_t, std::shared_ptr<const FlushChunk>> s_overlay;
std::vector<FlushRecord> s_flush_queue;   // taken from the CPU side, not yet reached
void TexKeepPrune(const std::vector<FlushRecord>& recs, size_t from) {
    constexpr uint32_t kMaxTex = 8u << 20;  // (ParseBP copies textures up to 8 MB)
    for (size_t i = from; i < recs.size() && !s_tex_keep.empty(); ++i) {
        const auto& c = recs[i].chunk;
        if (!c) continue;
        const uint32_t a = c->addr, e = c->addr + c->len;  // physical
        // entries are keyed by the address the game used (cached 0x8..., uncached 0xC... view)
        for (uint32_t view : {0x00000000u, 0x80000000u, 0xC0000000u}) {
            auto it = s_tex_keep.lower_bound(view | (a > kMaxTex ? a - kMaxTex : 0));
            while (it != s_tex_keep.end() && (it->first & 0xC0000000u) == view && (it->first & 0x3FFFFFFFu) < e) {
                if ((it->first & 0x3FFFFFFFu) + it->second->size() > a) it = s_tex_keep.erase(it);
                else ++it;
            }
        }
    }
}
size_t s_flush_next = 0;
uint64_t s_stream_base = 0;                // FIFO byte count at fifo[0] of this Parse

// Draws keep plain pointers to the chunks covering their arrays (a shared_ptr each, 12 a draw,
// was atomic counting on the parse thread and again wherever the commands were freed); chunks
// replaced during a Parse are kept here until its draws are decoded.
std::vector<std::shared_ptr<const FlushChunk>> s_overlay_retired;
uint64_t s_overlay_gen = 0;  // changes whenever s_overlay does
// Halfway copies of CPU-skinned arrays (guided in-between pictures, GX_MidSnapshot): start ->
// chunk. A real flush of the range drops its halfway copy (the game skins into it again).
std::map<uint32_t, std::shared_ptr<const FlushChunk>> s_mid_overlay;

void OverlayErase(std::map<uint32_t, std::shared_ptr<const FlushChunk>>& m, uint32_t a, uint32_t e) {
    auto it = m.upper_bound(a);
    if (it != m.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second->len > a) it = prev;
    }
    while (it != m.end() && it->first < e) {
        s_overlay_retired.push_back(std::move(it->second));
        it = m.erase(it);
    }
}

void OverlayApply(const std::shared_ptr<const FlushChunk>& c) {
    const uint32_t a = c->addr, e = c->addr + c->len;
    if (!s_mid_overlay.empty()) OverlayErase(s_mid_overlay, a, e);
    if (c->mid) {
        s_mid_overlay[a] = c;
        return;
    }
    auto it = s_overlay.upper_bound(a);
    if (it != s_overlay.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second->len > a) it = prev;
    }
    while (it != s_overlay.end() && it->first < e) {
        s_overlay_retired.push_back(std::move(it->second));
        it = s_overlay.erase(it);
    }
    if (!c->data.empty()) s_overlay[a] = c;
    ++s_overlay_gen;
}

// apply the flushes made before stream position pos
void OverlayAdvance(uint64_t pos) {
    while (s_flush_next < s_flush_queue.size() && s_flush_queue[s_flush_next].pos <= pos)
        OverlayApply(s_flush_queue[s_flush_next++].chunk);
    if (s_flush_next == s_flush_queue.size()) { s_flush_queue.clear(); s_flush_next = 0; }
}

// the halfway copy covering a position array (guided)
const FlushChunk* MidOverlayFind(uint32_t addr) {
    if (s_mid_overlay.empty()) return nullptr;
    const uint32_t pa = addr & 0x3FFFFFFF;
    auto it = s_mid_overlay.upper_bound(pa);
    if (it == s_mid_overlay.begin()) return nullptr;
    --it;
    return pa < it->first + it->second->len ? it->second.get() : nullptr;
}

std::shared_ptr<const FlushChunk> OverlayFind(uint32_t addr) {
    if (s_overlay.empty()) return nullptr;
    const uint32_t pa = addr & 0x3FFFFFFF;
    auto it = s_overlay.upper_bound(pa);
    if (it == s_overlay.begin()) return nullptr;
    --it;
    return pa < it->first + it->second->len ? it->second : nullptr;
}

// Parse-time copies of the BP and XF registers. The parser runs over a whole
// batch before the renderer draws any of it, so it needs current values for
// masked BP writes (merged here) and for the lighting enables that decide
// whether normals are decoded. These used to be written straight into
// g_state ("seeding"), which the renderer reads at draw time: a draw saw
// registers the game set later in the same batch -- the floor got the
// curtains' TEV stages for a frame, whenever the batch boundary fell between
// them. NWII_SEED=1 restores the seeding.
uint32_t s_parse_bp[256];
uint32_t s_parse_xf[256];

// The chunk covering addr, for a draw's array: the last lookup of each array is remembered until
// the overlay changes (consecutive draws mostly use the same arrays; the map lookups were ~5% of
// the parser)
const FlushChunk* OverlayFindArray(int a, uint32_t addr) {
    static uint64_t gen[12] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    static uint32_t at[12];
    static const FlushChunk* found[12];
    if (gen[a] == s_overlay_gen && at[a] == addr) return found[a];
    const FlushChunk* c = nullptr;
    if (!s_overlay.empty()) {
        const uint32_t pa = addr & 0x3FFFFFFF;
        auto it = s_overlay.upper_bound(pa);
        if (it != s_overlay.begin()) {
            --it;
            if (pa < it->first + it->second->len) c = it->second.get();
        }
    }
    gen[a] = s_overlay_gen, at[a] = addr, found[a] = c;
    return c;
}

// chunks of the draw being decoded (DecodeDraw)
thread_local const FlushChunk* const* s_cur_chunks = nullptr;  // per decode thread
thread_local uint32_t s_pos_addr = 0;  // where the last vertex's indexed position was read

// guest bytes for a vertex attribute: the flushed copy when the draw has one. array: which of
// the draw's arrays it is (its chunk is tried first; the others after, as before)
const uint8_t* GpuPtr(uint32_t addr, uint32_t n, int array = -1) {
    if (s_cur_chunks) {
        const uint32_t pa = addr & 0x3FFFFFFF;
        if (array >= 0)
            if (const FlushChunk* c = s_cur_chunks[array]; c && pa >= c->addr && pa + n <= c->addr + c->len)
                return c->data.data() + (pa - c->addr);
        for (int i = 0; i < 12; i++) {
            const FlushChunk* c = s_cur_chunks[i];
            if (c && pa >= c->addr && pa + n <= c->addr + c->len)
                return c->data.data() + (pa - c->addr);
        }
    }
    return nwii::runtime::g_mmu->get_ptr(addr);
}

float GpuReadF32(uint32_t addr) {
    if (auto c = OverlayFind(addr)) {
        const uint32_t off = (addr & 0x3FFFFFFF) - c->addr;
        if (off + 4 <= c->len) {
            const uint8_t* q = c->data.data() + off;
            const uint32_t u = (uint32_t)q[0] << 24 | q[1] << 16 | q[2] << 8 | q[3];
            float f;
            std::memcpy(&f, &u, 4);
            return f;
        }
    }
    return nwii::runtime::g_mmu->read_f32(addr);
}
} // namespace

namespace nwii::runtime {
    extern MMU* g_mmu;
}

namespace nwii::runtime::gx {

extern GXState g_state;

// NWII_SKINDBG state (declared early so ParseCP/ParseBP in the anonymous
// namespace can reference it).
// Parse-time shadow of the XF matrix memory: matrix loads (direct 0x10 and
// indexed 0x20-0x38) are applied here as the stream is parsed, so each draw
// can snapshot the matrix that is current at its point in the stream — before
// the renderer applies later loads over the same slot.
static float g_parse_posmtx[256] = {0};
static float g_parse_nrmmtx[96] = {0};
static float g_parse_postmtx[256] = {0};  // dual-texture post matrices (XF 0x500-0x5FF)
static bool g_parse_mtx_dirty = true;      // a matrix changed since the last draw's snapshot
// Guided in-between pictures: each position matrix's halfway value. The game sends one (CP 0xF3 =
// XF address, 0xF4 x 12 floats: hle/ap_gameinterp.cpp) just before the load it belongs to; a
// load without one makes it the matrix itself.
static float g_parse_posmid[256] = {0};
static float s_mid_pending[12];
static int s_mid_pending_n = -1;  // floats received
static uint32_t s_mid_pending_addr = 0;
// ...or the current matrix moved by an offset (queued text, drawn with the identity and placed on
// the CPU: 0xF5 = dx, then 0xF6 = dy applies it) until it is loaded again
static void ParseMidOffset(bool apply, uint32_t bits) {
    static float dx = 0;
    float v;
    std::memcpy(&v, &bits, 4);
    if (!apply) { dx = v; return; }
    const uint32_t a = (uint32_t)g_state.defPosMtxIdx * 4;
    if (a + 12 > 256) return;
    std::memcpy(&g_parse_posmid[a], &g_parse_posmtx[a], 12 * sizeof(float));
    g_parse_posmid[a + 3] += dx, g_parse_posmid[a + 7] += v;
    g_parse_mtx_dirty = true;
}
static void ParseMidAfterWrite(uint32_t xf_addr, size_t n) {
    static const bool guided = nwii_guided_interp();
    if (!guided || xf_addr >= 256) return;
    const bool have = s_mid_pending_n == 12 && s_mid_pending_addr == xf_addr && n == 12;
    s_mid_pending_n = -1;
    for (uint32_t a = xf_addr; a < xf_addr + n && a < 256; ++a) {
        const float v = have ? s_mid_pending[a - xf_addr] : g_parse_posmtx[a];
        if (std::memcmp(&g_parse_posmid[a], &v, 4)) g_parse_posmid[a] = v, g_parse_mtx_dirty = true;
    }
}
static bool IsMatrixXF(uint32_t a) {
    return a < 256 || (a >= 0x400 && a < 0x460) || (a >= 0x500 && a < 0x600);
}

static void ParseApplyMatrixWrite(uint32_t xf_addr, const XFPayload& payload) {
    for (size_t i = 0; i < payload.size(); ++i) {
        uint32_t a = xf_addr + (uint32_t)i;
        if (a < 256) g_parse_posmtx[a] = payload[i];
        else if (a >= 0x400 && a < 0x400 + 96) g_parse_nrmmtx[a - 0x400] = payload[i];
        else if (a >= 0x500 && a < 0x600) g_parse_postmtx[a - 0x500] = payload[i];
    }
    g_parse_mtx_dirty = true;
    ParseMidAfterWrite(xf_addr, payload.size());
}

// Commands the renderer would get for nothing. The game re-sends whole state blocks per draw:
// ~68 register writes a draw in the busiest town views (8 million commands a second, 240 bytes
// each, built, walked and freed - most of the parser's time). The parser still applies every
// write to its own state; only the command is left out when it changes no state the renderer
// keeps: CP writes (vertex formats and arrays are used here, at parse time; the renderer reads
// only the fake registers 0xF0-0xF2), and BP/XF writes of the values the registers already hold.
// Off with the display-list cache (its stored commands replay state) and with
// NWII_KEEPALLCMDS=1.

// Sliding textures in the game's own in-between pictures (hle/ap_gameinterp.cpp). Surfaces such
// as the sea's surf and wet sand, rivers and waterfalls slide their texture by a texture matrix
// the game moves once a tick and loads with GXLoadTexMtxImm at each draw - so the in-between draw
// loaded this tick's slide, and on screen the surf moved 30 times a second under a camera moving
// 60. The game marks its draws (CP 0xF8: low 4 bits 1 a tick's first in-between draw starts, 2 a
// later one, 3 the real one; the bits above, where the in-between picture lies between last tick
// and this one, x 1024); the real draw's texture matrices are kept, and in an in-between draw a
// texture matrix that is one of them slid a little (the same slot, size and scale/rotation; a
// translation within kTexSlideMax) is loaded that far back. With renderer-built in-between pictures
// (guided, the Steam Deck's: CP 0xF8 = 4 as each tick's one draw starts) the matrix is loaded as it
// is and its halfway value goes into the halfway matrix bank (posmid), from which the decode
// workers give the draw's texture coordinates their in-between offsets (GXCommand::tc_mid_off). One the last tick drew exactly is left alone; so are big jumps (a
// slide wrapping round, another surface's matrix that only looks alike).
namespace {
constexpr float kTexSlideMax = 0.05f;  // (texture widths a tick: the beach's slides move 0.001-0.005; a flip
                                       // between cells of a sheet - a face's expression, 1/4 - is not a slide)
struct TexMtxKey {
    uint32_t w[14];  // slot, size, then the matrix with its translations zeroed
    bool operator==(const TexMtxKey& o) const { return std::memcmp(w, o.w, sizeof w) == 0; }
};
struct TexMtxKeyHash {
    size_t operator()(const TexMtxKey& k) const {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t x : k.w) h = (h ^ x) * 1099511628211ull;
        return (size_t)h;
    }
};
struct TexSlides {
    int mode = 0;  // 1 in an in-between draw, 2 in a guided tick's draw
    float alpha = 0.5f;  // (its place between last tick, 0, and this one, 1)
    bool marked = false;  // (the game marks its draws: smoothing on)
    // each tick's loads (key: the matrix's words but its translation, hashed), flat; last tick's
    // sorted by key for looking up (a map of lists per key cost the parser more than it saved)
    struct Ent { uint64_t key; std::array<float, 3> t; };
    std::vector<Ent> real, prev;
    size_t n_real = 0;
    uint64_t blended = 0, loads = 0, nokey = 0, exact = 0, far = 0;  // (NWII_TEXSLIDELOG)
};
TexSlides g_slides;
// Each tick's texture-matrix loads whole (translation too), by hash, in a flat table: a load drawn
// exactly so last tick (nearly all of them) is found in one look - scanning every load of its key
// for it was ~14% of the parser's time (many draws share a matrix). Cleared by zeroing, no allocations.
struct FlatSet {
    std::vector<uint64_t> t = std::vector<uint64_t>(1u << 15, 0);
    size_t n = 0;
    void clear() { if (n) std::fill(t.begin(), t.end(), 0), n = 0; }
    bool insert(uint64_t h) {  // false: it was there
        if (n * 2 > t.size()) return true;  // (full enough: the rest are looked for the slow way)
        h |= 1;
        for (size_t i = h & (t.size() - 1);; i = (i + 1) & (t.size() - 1)) {
            if (t[i] == h) return false;
            if (!t[i]) { t[i] = h, ++n; return true; }
        }
    }
    bool has(uint64_t h) const {
        h |= 1;
        for (size_t i = h & (t.size() - 1);; i = (i + 1) & (t.size() - 1)) {
            if (t[i] == h) return true;
            if (!t[i]) return false;
        }
    }
};
FlatSet g_whole_real, g_whole_prev;
// (a new tick: last tick's loads become the ones looked in; the lists keep their room)
void SlidesTurn(TexSlides& S) {
    S.prev.swap(S.real);
    std::sort(S.prev.begin(), S.prev.end(), [](const TexSlides::Ent& a, const TexSlides::Ent& b) { return a.key < b.key; });
    S.real.clear();
    S.n_real = 0;
    std::swap(g_whole_prev, g_whole_real);
    g_whole_real.clear();
}
bool IsTexMtxLoad(uint32_t reg, int n) { return reg >= 0x78 && reg + n <= 0x100 && (n == 8 || n == 12); }
TexMtxKey TexKey(uint32_t reg, int n, const uint32_t* w) {
    TexMtxKey k{};
    k.w[0] = reg, k.w[1] = (uint32_t)n;
    for (int i = 0; i < n; ++i) k.w[2 + i] = (i % 4 == 3) ? 0u : w[i];
    return k;
}
}  // namespace

// a texture-matrix load's words (big-endian read already): kept from a real draw, or, in the
// in-between draw, changed to the slide that far back (true); in a guided draw, kept and its
// halfway words put in mid (*has_mid)
static bool TexSlide(uint32_t reg, int n, uint32_t* w, uint32_t* mid = nullptr, bool* has_mid = nullptr) {
    if (has_mid) *has_mid = false;
    if (!IsTexMtxLoad(reg, n)) return false;
    auto& S = g_slides;
    const TexMtxKey k = TexKey(reg, n, w);
    const int rows = n / 4;
    std::array<float, 3> t{};
    for (int r = 0; r < rows; ++r) std::memcpy(&t[r], &w[r * 4 + 3], 4);
    uint64_t whole = 1469598103934665603ull ^ reg ^ ((uint64_t)n << 32);
    for (int i = 0; i < n; ++i) whole = (whole ^ w[i]) * 1099511628211ull;
    const uint64_t key = TexMtxKeyHash{}(k);
    if (S.mode != 1) {
        if (S.marked && S.n_real < 200000) {
            ++S.n_real;
            if (g_whole_real.insert(whole)) S.real.push_back({key, t});  // (many draws share a matrix: once is enough to look in)
        }
        if (S.mode != 2 || !mid) return false;
    }
    ++S.loads;
    if (g_whole_prev.has(whole)) { ++S.exact; return false; }  // (drawn exactly so last tick)
    auto lo = std::lower_bound(S.prev.begin(), S.prev.end(), key, [](const TexSlides::Ent& e, uint64_t v) { return e.key < v; });
    if (lo == S.prev.end() || lo->key != key) { ++S.nokey; return false; }
    const std::array<float, 3>* best = nullptr;
    float bd = 0;
    for (auto e = lo; e != S.prev.end() && e->key == key; ++e) {
        const auto& p = e->t;
        float d = 0;
        for (int r = 0; r < rows; ++r) d = std::max(d, std::fabs(p[r] - t[r]));
        if (d == 0) { ++S.exact; return false; }  // (drawn exactly so last tick: not sliding)
        if (!best || d < bd) best = &p, bd = d;
    }
    if (!best || bd > kTexSlideMax) { ++S.far; return false; }
    if (S.mode == 2) {
        std::memcpy(mid, w, 4 * (size_t)n);
        for (int r = 0; r < rows; ++r) {
            const float m = t[r] + 0.5f * ((*best)[r] - t[r]);
            std::memcpy(&mid[r * 4 + 3], &m, 4);
        }
        ++S.blended;
        return *has_mid = true, false;
    }
    for (int r = 0; r < rows; ++r) {
        const float m = t[r] + (1.f - S.alpha) * ((*best)[r] - t[r]);
        std::memcpy(&w[r * 4 + 3], &m, 4);
    }
    ++S.blended;
    return true;
}
static void TexSlideMark(uint32_t val) {
    auto& S = g_slides;
    S.marked = true;
    const uint32_t kind = val & 0xF;
    if (kind == 4) {  // a guided tick's draw
        SlidesTurn(S);
        static const bool log = std::getenv("NWII_TEXSLIDELOG") != nullptr;
        static int shown = 0;
        if (log && shown++ % 60 == 0)
            std::printf("[TEXSLIDE] guided draw: %llu of %llu texture matrices given halfway values (%llu unmatched, %llu unmoved, %llu too far)\n",
                        (unsigned long long)S.blended, (unsigned long long)S.loads, (unsigned long long)S.nokey,
                        (unsigned long long)S.exact, (unsigned long long)S.far);
        S.blended = S.loads = S.nokey = S.exact = S.far = 0;
        S.mode = 2;
    } else if (kind == 1 || kind == 2) {
        if (kind == 1) SlidesTurn(S);
        S.alpha = (val >> 4) ? (float)(val >> 4) / 1024.f : 0.5f;
        S.mode = 1;
    } else if (kind == 3) {
        if (S.mode == 1) {
            // NWII_TEXSLIDELOG=1: every 60th in-between draw, how many texture matrices were slid back and why the rest were not
            static const bool log = std::getenv("NWII_TEXSLIDELOG") != nullptr;
            static int shown = 0;
            if (log && shown++ % 60 == 0)
                std::printf("[TEXSLIDE] in-between draw: %llu of %llu texture matrices slid back (%llu unmatched, %llu unmoved, %llu too far; %zu kept)\n",
                            (unsigned long long)S.blended, (unsigned long long)S.loads, (unsigned long long)S.nokey,
                            (unsigned long long)S.exact, (unsigned long long)S.far, S.n_real);
        } else {
            S.real.clear(), S.n_real = 0, g_whole_real.clear();  // (a tick drawn without an in-between: only the last one counts)
        }
        S.blended = S.loads = S.nokey = S.exact = S.far = 0;
        S.mode = 0;
    }
}

static bool SkipSameOn() {
    static const bool on = !std::getenv("NWII_KEEPALLCMDS") && !std::getenv("NWII_DLCACHE");
    return on;
}
static bool CPForRenderer(uint8_t reg) { return !SkipSameOn() || reg >= 0xF0; }
// BP registers whose writes act (copies, loads, invalidates, signals, copy and clear settings):
// always passed on; also the alpha test, whose renderer default (always pass) is not register
// value 0
static bool BPActs(uint8_t reg) { return (reg >= 0x44 && reg <= 0x58) || (reg >= 0x60 && reg <= 0x6F) || reg == 0xF3; }
static bool BPSame(uint8_t reg, uint32_t merged, uint32_t before) {
    return SkipSameOn() && merged == before && !BPActs(reg);
}
// n words for XF addresses reg.. (big-endian in fifo at p, or host words in w) that every one
// already holds, in the matrices or the XF registers
static bool XFSame(uint32_t reg, int n, const uint8_t* p, const uint32_t* w) {
    if (!SkipSameOn()) return false;
    for (int i = 0; i < n; ++i) {
        const uint32_t a = reg + (uint32_t)i;
        const uint32_t v = p ? (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3] : w[i];
        uint32_t have;
        if (a < 256) std::memcpy(&have, &g_parse_posmtx[a], 4);
        else if (a >= 0x400 && a < 0x400 + 96) std::memcpy(&have, &g_parse_nrmmtx[a - 0x400], 4);
        else if (a >= 0x500 && a < 0x600) std::memcpy(&have, &g_parse_postmtx[a - 0x500], 4);
        else if (a >= 0x1020 && a <= 0x1026) return false;  // (a projection is passed on even when unchanged:
                                                              // widescreen tags take effect at the next one)
        else if (a >= 0x1000 && a < 0x1100) have = s_parse_xf[a - 0x1000];
        else return false;  // (lights and the rest: no copy here)
        if (have != v) return false;
    }
    return true;
}

// Bytes the parser reads: the FIFO buffer, or a display list where it lies (its snapshot, a flushed
// copy, or guest RAM) - display lists used to be copied into a vector first, ~80 MB a second in
// Harmonica Town.
struct ByteView {
    const uint8_t* d = nullptr;
    size_t n = 0;
    ByteView(const std::vector<uint8_t>& v) : d(v.data()), n(v.size()) {}
    ByteView(const uint8_t* p, size_t len) : d(p), n(len) {}
    ByteView(const nwii::runtime::gx::DrawBytes& b) : d(b.data()), n(b.size()) {}
    const uint8_t& operator[](size_t i) const { return d[i]; }
    size_t size() const { return n; }
    const uint8_t* begin() const { return d; }
    const uint8_t* end() const { return d + n; }
};

static bool g_skindbg = false;
static uint64_t g_skin_loaded_rows = 0;
static uint64_t g_skin_used_rows = 0;
static uint64_t g_skin_used_missing = 0;
static uint64_t g_skin_draws_total = 0, g_skin_draws_pmidx = 0, g_skin_defnz = 0, g_skin_snapped = 0;

namespace {
    inline bool gx_trace() {
        static bool t = std::getenv("NWII_GXTRACE") != nullptr;
        return t;
    }

    inline uint32_t Read24(ByteView fifo, size_t offset) {
        return (fifo[offset] << 16) | (fifo[offset+1] << 8) | fifo[offset+2];
    }

    inline uint32_t Read32(ByteView fifo, size_t offset) {
        return (fifo[offset] << 24) | (fifo[offset+1] << 16) | (fifo[offset+2] << 8) | fifo[offset+3];
    }

    void ApplyBPRegisterImpl(uint8_t reg, uint32_t val);

    void ParseBP(uint8_t reg, uint32_t val) {

        
        
        if (reg == 0x45 && (val & 0xF) == 2) {
            nwii::runtime::hw::pe_signal_finish();
        } else if (reg == 0x47) {
            nwii::runtime::hw::pe_signal_token(val & 0xFFFF, false);
        } else if (reg == 0x48) {
            nwii::runtime::hw::pe_signal_token(val & 0xFFFF, true);
        }

        
        // from the wrong state is cached for the rest of the run. Dolphin's

        // time. NWII_NOSEED=1 takes the Dolphin behaviour.
        s_parse_bp[reg] = val;
        // copy what the draw phase will read from RAM for this register
        if (!EarlyReleaseOn()) {
        } else if ((reg >= 0x94 && reg <= 0x97) || (reg >= 0xB4 && reg <= 0xB7)) {
            const int idx = reg >= 0xB4 ? reg - 0xB4 + 4 : reg - 0x94;
            const uint32_t img0 = s_parse_bp[idx < 4 ? 0x88 + idx : 0xA8 + idx - 4];
            const uint32_t addr = (val & 0xFFFFFF) << 5;
            const uint32_t bytes = nwii::runtime::hle::texture_data_size(
                (img0 & 0x3FF) + 1, ((img0 >> 10) & 0x3FF) + 1, (img0 >> 20) & 0xF);
            if (addr && bytes && bytes <= (8u << 20)) {
                // Copying every texture a batch uses was ~14-38% of the parser in Harmonica Town
                // (comparing them cost as much; a frame spans many batches, so the batch before
                // rarely had them). A copy stays valid until a flush or invalidate touches its
                // range (the game flushes what it writes before the GPU reads it; disc reads
                // invalidate): s_tex_keep, pruned at each Parse, is shared from.
                auto& snap = s_parse_snaps->tex[addr];
                if (!snap || snap->size() < bytes) {
                    static const bool compare = std::getenv("NWII_TEXSNAPCMP") != nullptr;  // (check)
                    std::shared_ptr<const std::vector<uint8_t>> same;
                    auto it = s_tex_keep.find(addr);
                    if (it != s_tex_keep.end() && it->second->size() >= bytes) {
                        same = it->second;
                        if (compare) {
                            std::vector<uint8_t> now(bytes);
                            CopyGuest(addr, bytes, now.data());
                            if (std::memcmp(now.data(), same->data(), bytes) != 0) {
                                static int n = 0;
                                if (n++ < 50) std::printf("[TEXSNAP] %08X (%u bytes) changed without a flush\n", addr, bytes);
                                same = nullptr;
                            }
                        }
                    }
                    if (same) {
                        snap = same;
                    } else {
                        auto v = std::make_shared<std::vector<uint8_t>>(bytes);
                        CopyGuest(addr, bytes, v->data());
                        snap = std::move(v);
                        if (s_tex_keep.size() > 8192) s_tex_keep.clear();
                        s_tex_keep[addr] = snap;
                    }
                }
            }
        } else if (reg == 0x65) {
            uint32_t src = (s_parse_bp[0x64] & 0xFFFFFF) << 5;
            if (nwii::runtime::Config::get().platform == nwii::runtime::Platform::GameCube)
                src &= 0x01FFFFFF;
            const uint32_t dst = (val & 0x3FF) << 9, bytes = ((val >> 10) & 0x7FF) * 32;
            std::vector<uint8_t> buf(bytes);
            CopyGuest(src, bytes, buf.data());
            s_parse_snaps->tlut[TlutKey(src, dst, bytes)].push_back(std::move(buf));
        }
        static const bool seed = std::getenv("NWII_SEED") != nullptr;
        if (seed)
            g_state.bp[reg] = val;
    }

    void ApplyBPRegisterImpl(uint8_t reg, uint32_t val) {
        g_state.bp[reg] = val;
        if (reg >= 0xE0 && reg <= 0xE7) {
            if ((val >> 23) & 1) g_state.tevKonstRaw[reg - 0xE0] = val;
            else g_state.tevRegRaw[reg - 0xE0] = val;
        }
        if (reg == 0x00) {
            g_state.numTexGens = (val & 0xF);
            g_state.numChans = ((val >> 4) & 0x7);
            g_state.numTevStages = ((val >> 10) & 0xF) + 1;
            g_state.cullMode = (val >> 14) & 3;
        } else if (reg >= 0x28 && reg <= 0x2F) {

            
            int stage = (reg - 0x28) * 2;
            for (int half = 0; half < 2; ++half) {
                uint32_t f = val >> (half * 12);
                auto& s = g_state.tevStages[stage + half];
                bool enabled = (f >> 6) & 1;
                s.texMap = enabled ? (uint8_t)(f & 0x7) : 0xFF;
                s.texCoord = (f >> 3) & 0x7;
                s.colorChan = (f >> 7) & 0x7;
            }
        } else if (reg >= 0xC0 && reg <= 0xDF) {
            
            // Layout per Dolphin BPMemory TevStageCombiner — the inputs are

            
            int stage = (reg - 0xC0) / 2;
            auto& s = g_state.tevStages[stage];
            if (((reg - 0xC0) & 1) == 0) { 
                s.colorInD    = val & 0xF;
                s.colorInC    = (val >> 4) & 0xF;
                s.colorInB    = (val >> 8) & 0xF;
                s.colorInA    = (val >> 12) & 0xF;
                s.colorBias   = (val >> 16) & 0x3;
                s.colorOp     = (val >> 18) & 0x1;
                s.colorClamp  = (val >> 19) & 0x1;
                s.colorScale  = (val >> 20) & 0x3;
                s.colorRegId  = (val >> 22) & 0x3;
            } else {                       
                s.alphaInD    = (val >> 4) & 0x7;
                s.alphaInC    = (val >> 7) & 0x7;
                s.alphaInB    = (val >> 10) & 0x7;
                s.alphaInA    = (val >> 13) & 0x7;
                s.alphaBias   = (val >> 16) & 0x3;
                s.alphaOp     = (val >> 18) & 0x1;
                s.alphaClamp  = (val >> 19) & 0x1;
                s.alphaScale  = (val >> 20) & 0x3;
                s.alphaRegId  = (val >> 22) & 0x3;
            }
        } else if ((reg >= 0x88 && reg <= 0x8B) || (reg >= 0xA8 && reg <= 0xAB)) {
            
            // 10-19, format bits 20-23 (Dolphin BPMemory TexImage0).
            int idx = (reg >= 0x88 && reg <= 0x8B) ? (reg - 0x88) : (reg - 0xA8 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].width  = ((val >>  0) & 0x3FF) + 1;
                g_state.texStages[idx].height = ((val >> 10) & 0x3FF) + 1;
                g_state.texStages[idx].format = (val >> 20) & 0xF;
            }
        } else if ((reg >= 0x94 && reg <= 0x97) || (reg >= 0xB4 && reg <= 0xB7)) {
            
            int idx = (reg >= 0x94 && reg <= 0x97) ? (reg - 0x94) : (reg - 0xB4 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].base_addr = (val & 0xFFFFFF) << 5;
            }
        } else if ((reg >= 0x98 && reg <= 0x9F) || (reg >= 0xB8 && reg <= 0xBF)) {

            int idx = (reg >= 0x98 && reg <= 0x9F) ? (reg - 0x98) : (reg - 0xB8 + 4);
            if (idx < (int)g_state.texStages.size()) {
                g_state.texStages[idx].tlut_offset = (val & 0x3FF) << 9;
                g_state.texStages[idx].tlut_format = (val >> 10) & 0x3;
            }
        } else if (reg == 0x64) {

            // (Dolphin names Wind Waker and Double Dash; MP7 does it too, which

            uint32_t addr = (val & 0xFFFFFF) << 5;
            if (nwii::runtime::Config::get().platform ==
                nwii::runtime::Platform::GameCube)
                addr &= 0x01FFFFFF;
            g_state.tlutSrcAddr = addr;
        } else if (reg == 0x65) {

            uint32_t dst = (val & 0x3FF) << 9;
            uint32_t bytes = ((val >> 10) & 0x7FF) * 32;
            if (dst + bytes <= sizeof(g_state.tlutMem) &&
                TakeTlutSnap(g_state.tlutSrcAddr, dst, bytes, &g_state.tlutMem[dst])) {
                // copied at parse time
            } else if (nwii::runtime::g_mmu && dst + bytes <= sizeof(g_state.tlutMem)) {
                if (const uint8_t* p =
                        nwii::runtime::g_mmu->get_ptr(g_state.tlutSrcAddr)) {
                    std::memcpy(&g_state.tlutMem[dst], p, bytes);
                } else {
                    for (uint32_t i = 0; i < bytes; i++)
                        g_state.tlutMem[dst + i] =
                            nwii::runtime::g_mmu->read8(g_state.tlutSrcAddr + i);
                }
            }
        } else if (reg == 0x40) {
            g_state.zMode.enable  = (val >> 0) & 1;
            g_state.zMode.func    = (val >> 1) & 7;
            g_state.zMode.update  = (val >> 4) & 1;
        } else if (reg == 0xF3) {

            g_state.alphaTest.ref0  = val & 0xFF;
            g_state.alphaTest.ref1  = (val >> 8) & 0xFF;
            g_state.alphaTest.comp0 = (val >> 16) & 0x7;
            g_state.alphaTest.comp1 = (val >> 19) & 0x7;
            g_state.alphaTest.logic = (val >> 22) & 0x3;
        } else if (reg == 0x4F) {
            g_state.clearAR = val & 0xFFFF; 
        } else if (reg == 0x50) {
            g_state.clearGB = val & 0xFFFF; 
        } else if (reg == 0x49) { 
            g_state.efbSrcX = val & 0x3FF;
            g_state.efbSrcY = (val >> 10) & 0x3FF;
        } else if (reg == 0x4A) { 
            g_state.efbW = (val & 0x3FF) + 1;
            g_state.efbH = ((val >> 10) & 0x3FF) + 1;
        } else if (reg == 0x4B) { 
            g_state.efbCopyDest = (val & 0xFFFFFF) << 5;
        } else if (reg == 0x4D) { 
            g_state.efbCopyStride = (val & 0x3FF) << 5;
        } else if (reg == 0x52) { 

            if (gx_trace()) {
                printf("[GXTRACE] BP 0x52 PE_COPY_EXECUTE val=0x%08X (bit14=%d bit11=%d)\n",
                       val, (val & 0x4000) != 0, (val & 0x800) != 0);
            }

            
            if (val & 0x4000) {
                g_state.xfbAddr = g_state.efbCopyDest;
                g_state.xfbW = g_state.efbW;
                g_state.xfbH = g_state.efbH;
                g_state.xfbStride = g_state.efbCopyStride
                                        ? g_state.efbCopyStride
                                        : (uint32_t)g_state.efbW * 2;
                g_state.frame_ready = true;
            }
            if (val & 0x800) {
                g_state.pe_clear_pending = true;
            }
            nwii::runtime::hw::pe_signal_finish();
        }
    }

    

    
    void ParseCP(uint8_t reg, uint32_t val) {
        g_state.cp[reg] = val;
        if (g_skindbg && (reg == 0x50 || reg == 0x30 || reg == 0x60)) {
            static uint32_t last50=0xFFFFFFFF, last30=0xFFFFFFFF, last60=0xFFFFFFFF;
            uint32_t* lp = reg==0x50?&last50:(reg==0x30?&last30:&last60);
            if (val != *lp) {
                *lp = val;
                printf("[CPTR] reg=0x%02X val=0x%08X (0x50.bit0/posMatIdx=%d)\n",
                       reg, val, reg==0x50 ? (val & 1) : -1);
            }
        }
        if (reg >= 0xA0 && reg <= 0xAF) {
            g_state.arrayBase[reg - 0xA0] = val & 0x3FFFFFFF;
        } else if (reg >= 0xB0 && reg <= 0xBF) {
            g_state.arrayStride[reg - 0xB0] = val & 0xFF;
        } else if (reg == 0x30) {
            // Matrix index A: pos/normal (bits 0-5), tex0-3 (6-29).
            g_state.defPosMtxIdx = val & 0x3F;
            for (int t = 0; t < 4; t++)
                g_state.defTexMtxIdx[t] = (val >> (6 + t * 6)) & 0x3F;
            static const bool tmdbg = std::getenv("NWII_TEXMTXDBG") != nullptr;
            if (tmdbg) {
                static uint32_t seen = 0;
                for (int t = 0; t < 4; t++) seen |= (1u << g_state.defTexMtxIdx[t]);
                static auto t0 = std::chrono::steady_clock::now();
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[TEXMTX30] tex0-3 indices:");
                    for (int i = 0; i < 32; i++) if (seen & (1u << i)) printf(" %d", i);
                    printf(" numTexGens=%d\n", g_state.numTexGens);
                    seen = 0;
                }
            }
        } else if (reg == 0x40) {
            // Matrix index B: tex4-7.
            for (int t = 0; t < 4; t++)
                g_state.defTexMtxIdx[4 + t] = (val >> (t * 6)) & 0x3F;
            static const bool tmdbg = std::getenv("NWII_TEXMTXDBG") != nullptr;
            if (tmdbg) {
                static uint32_t seen = 0;
                for (int t = 0; t < 8; t++) seen |= (1u << g_state.defTexMtxIdx[t]);
                static auto t0 = std::chrono::steady_clock::now();
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[TEXMTX] indices seen:");
                    for (int i = 0; i < 32; i++) if (seen & (1u << i)) printf(" %d", i);
                    printf("\n");
                    seen = 0;
                }
            }
        } else if (reg == 0x50) {

            
            
            for (int i = 0; i < 8; i++) {
                g_state.vat[i].posMatIdx  = (val >> 0) & 1;
                for (int t = 0; t < 8; t++)
                    g_state.vat[i].texMatIdx[t] = (val >> (1 + t)) & 1;
                g_state.vat[i].posMask    = (VtxAttrMask)((val >> 9)  & 3);
                g_state.vat[i].nrmMask    = (VtxAttrMask)((val >> 11) & 3);
                g_state.vat[i].clrMask[0] = (VtxAttrMask)((val >> 13) & 3);
                g_state.vat[i].clrMask[1] = (VtxAttrMask)((val >> 15) & 3);
                g_state.vat[i].nrmIndex3  = ((val >> 31) & 1) != 0;
            }
        } else if (reg == 0x60) {
            
            for (int i = 0; i < 8; i++)
                for (int t = 0; t < 8; t++)
                    g_state.vat[i].texMask[t] = (VtxAttrMask)((val >> (t * 2)) & 3);
        } else if (reg >= 0x70 && reg <= 0x77) {
            
            int i = reg - 0x70;
            g_state.vat[i].posElements  = (val >> 0)  & 1;
            g_state.vat[i].posType      = (VtxAttrType)((val >> 1) & 7);
            g_state.vat[i].posShift     = (val >> 4)  & 0x1F;
            g_state.vat[i].nrmElements  = (val >> 9)  & 1;
            g_state.vat[i].nrmType      = (VtxAttrType)((val >> 10) & 7);
            g_state.vat[i].clrElements[0] = (val >> 13) & 1;
            g_state.vat[i].clrType[0]   = (VtxAttrType)((val >> 14) & 7);
            g_state.vat[i].clrElements[1] = (val >> 17) & 1;
            g_state.vat[i].clrType[1]   = (VtxAttrType)((val >> 18) & 7);
            g_state.vat[i].texElements[0] = (val >> 21) & 1;
            g_state.vat[i].texType[0]   = (VtxAttrType)((val >> 22) & 7);
            g_state.vat[i].texShift[0]  = (val >> 25) & 0x1F;
        } else if (reg >= 0x80 && reg <= 0x87) {
            
            int i = reg - 0x80;
            g_state.vat[i].texElements[1] = (val >> 0)  & 1;
            g_state.vat[i].texType[1]   = (VtxAttrType)((val >> 1) & 7);
            g_state.vat[i].texShift[1]  = (val >> 4)  & 0x1F;
            g_state.vat[i].texElements[2] = (val >> 9)  & 1;
            g_state.vat[i].texType[2]   = (VtxAttrType)((val >> 10) & 7);
            g_state.vat[i].texShift[2]  = (val >> 13) & 0x1F;
            g_state.vat[i].texElements[3] = (val >> 18) & 1;
            g_state.vat[i].texType[3]   = (VtxAttrType)((val >> 19) & 7);
            g_state.vat[i].texShift[3]  = (val >> 22) & 0x1F;
            g_state.vat[i].texElements[4] = (val >> 27) & 1;
            g_state.vat[i].texType[4]   = (VtxAttrType)((val >> 28) & 7);
        } else if (reg >= 0x90 && reg <= 0x97) {
            
            int i = reg - 0x90;
            g_state.vat[i].texShift[4]  = (val >> 0)  & 0x1F;
            g_state.vat[i].texElements[5] = (val >> 5)  & 1;
            g_state.vat[i].texType[5]   = (VtxAttrType)((val >> 6) & 7);
            g_state.vat[i].texShift[5]  = (val >> 9)  & 0x1F;
            g_state.vat[i].texElements[6] = (val >> 14) & 1;
            g_state.vat[i].texType[6]   = (VtxAttrType)((val >> 15) & 7);
            g_state.vat[i].texShift[6]  = (val >> 18) & 0x1F;
            g_state.vat[i].texElements[7] = (val >> 23) & 1;
            g_state.vat[i].texType[7]   = (VtxAttrType)((val >> 24) & 7);
            g_state.vat[i].texShift[7]  = (val >> 27) & 0x1F;
        }
    }

    inline int TypeSize(VtxAttrType type) {
        switch (type) {
            case VtxAttrType::U8: case VtxAttrType::S8: return 1;
            case VtxAttrType::U16: case VtxAttrType::S16: return 2;
            default: return 4; 
        }
    }

    inline float DecodeScalar(const uint8_t* p, VtxAttrType type, uint8_t shift) {
        switch (type) {
            case VtxAttrType::U8:  return (float)p[0] / (float)(1 << shift);
            case VtxAttrType::S8:  return (float)(int8_t)p[0] / (float)(1 << shift);
            case VtxAttrType::U16: return (float)(uint16_t)((p[0] << 8) | p[1]) / (float)(1 << shift);
            case VtxAttrType::S16: return (float)(int16_t)((p[0] << 8) | p[1]) / (float)(1 << shift);
            default: {
                uint32_t v = ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
                float f; std::memcpy(&f, &v, 4); return f;
            }
        }
    }

    

    
    // the components of one attribute; the type is decided once, not per component
    inline void DecodeComps(const uint8_t* p, VtxAttrType type, uint8_t shift, int ncomp, float* out) {
        const float inv = 1.0f / (float)(1 << shift);
        switch (type) {
            case VtxAttrType::U8:  for (int i = 0; i < ncomp; i++) out[i] = (float)p[i] * inv; break;
            case VtxAttrType::S8:  for (int i = 0; i < ncomp; i++) out[i] = (float)(int8_t)p[i] * inv; break;
            case VtxAttrType::U16:
                for (int i = 0; i < ncomp; i++) out[i] = (float)(uint16_t)((p[2 * i] << 8) | p[2 * i + 1]) * inv;
                break;
            case VtxAttrType::S16:
                for (int i = 0; i < ncomp; i++) out[i] = (float)(int16_t)((p[2 * i] << 8) | p[2 * i + 1]) * inv;
                break;
            default:
                for (int i = 0; i < ncomp; i++) {
                    const uint8_t* q = p + 4 * i;
                    const uint32_t w = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
                    std::memcpy(&out[i], &w, 4);
                }
                break;
        }
    }

    // array: the attribute's array (0 position, 1 normal, 2-3 colours, 4-11 texcoords)
    bool ReadVectorAttr(ByteView fifo, size_t& fifo_offset, size_t fifo_size,
                        VtxAttrMask mask, VtxAttrType type, uint8_t shift,
                        uint32_t array_base, uint32_t array_stride, int ncomp, float* out, int array) {
        if (mask == VtxAttrMask::None) {
            for (int i = 0; i < ncomp; i++) out[i] = 0.0f;
            return true;
        }
        const int sz = TypeSize(type);
        if (mask == VtxAttrMask::Direct) {
            if (fifo_offset + (size_t)sz * ncomp > fifo_size) return false;
            DecodeComps(&fifo[fifo_offset], type, shift, ncomp, out);
            fifo_offset += (size_t)sz * ncomp;
            return true;
        }

        uint32_t index = 0;
        if (mask == VtxAttrMask::Index8) {
            if (fifo_offset + 1 > fifo_size) return false;
            index = fifo[fifo_offset++];
        } else { 
            if (fifo_offset + 2 > fifo_size) return false;
            index = (fifo[fifo_offset] << 8) | fifo[fifo_offset + 1];
            fifo_offset += 2;
        }
        if (array == 0) s_pos_addr = array_base + index * array_stride;
        const uint8_t* p = nwii::runtime::g_mmu ? GpuPtr(array_base + index * array_stride, (uint32_t)(sz * ncomp), array) : nullptr;
        if (!p) {
            for (int i = 0; i < ncomp; i++) out[i] = 0.0f;
            return true;
        }
        DecodeComps(p, type, shift, ncomp, out);
        return true;
    }

    
    
    int ColorBytes(VtxAttrType clrType) {
        switch ((int)clrType) {
            case 0: case 3: return 2;
            case 1: case 4: return 3;
            default:        return 4; 
        }
    }

    // channel value -> float, for 4, 5, 6 and 8 bits: the same divisions as before, made once
    struct ColorTables {
        float c4[16], c5[32], c6[64], c8[256];
        ColorTables() {
            for (int i = 0; i < 16; i++) c4[i] = i / 15.0f;
            for (int i = 0; i < 32; i++) c5[i] = i / 31.0f;
            for (int i = 0; i < 64; i++) c6[i] = i / 63.0f;
            for (int i = 0; i < 256; i++) c8[i] = i / 255.0f;
        }
    };
    const ColorTables kColor;

    void DecodeColor(const uint8_t* p, VtxAttrType clrType, float out[4]) {
        const ColorTables& t = kColor;
        switch ((int)clrType) {
            case 0: { 
                uint16_t c = (p[0] << 8) | p[1];
                out[0] = t.c5[(c >> 11) & 0x1F];
                out[1] = t.c6[(c >> 5) & 0x3F];
                out[2] = t.c5[c & 0x1F];
                out[3] = 1.0f;
                break;
            }
            case 1: 
            case 2: 
                out[0] = t.c8[p[0]];
                out[1] = t.c8[p[1]];
                out[2] = t.c8[p[2]];
                out[3] = 1.0f;
                break;
            case 3: { 
                uint16_t c = (p[0] << 8) | p[1];
                out[0] = t.c4[(c >> 12) & 0xF];
                out[1] = t.c4[(c >> 8) & 0xF];
                out[2] = t.c4[(c >> 4) & 0xF];
                out[3] = t.c4[c & 0xF];
                break;
            }
            case 4: { 
                uint32_t c = (p[0] << 16) | (p[1] << 8) | p[2];
                out[0] = t.c6[(c >> 18) & 0x3F];
                out[1] = t.c6[(c >> 12) & 0x3F];
                out[2] = t.c6[(c >> 6) & 0x3F];
                out[3] = t.c6[c & 0x3F];
                break;
            }
            default: 
                out[0] = t.c8[p[0]];
                out[1] = t.c8[p[1]];
                out[2] = t.c8[p[2]];
                out[3] = t.c8[p[3]];
                break;
        }
    }

    
    bool ReadColorAttr(ByteView fifo, size_t& fifo_offset, size_t fifo_size,
                       VtxAttrMask mask, VtxAttrType clrType,
                       uint32_t array_base, uint32_t array_stride, float out[4], int array) {
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        if (mask == VtxAttrMask::None) return true;

        int nbytes = ColorBytes(clrType);
        if (mask == VtxAttrMask::Direct) {
            if (fifo_offset + (size_t)nbytes > fifo_size) return false;
            DecodeColor(&fifo[fifo_offset], clrType, out);
            fifo_offset += nbytes;
            return true;
        }

        uint32_t index = 0;
        if (mask == VtxAttrMask::Index8) {
            if (fifo_offset + 1 > fifo_size) return false;
            index = fifo[fifo_offset++];
        } else {
            if (fifo_offset + 2 > fifo_size) return false;
            index = (fifo[fifo_offset] << 8) | fifo[fifo_offset + 1];
            fifo_offset += 2;
        }
        if (!nwii::runtime::g_mmu) return true;
        uint32_t base = array_base + index * array_stride;
        const uint8_t* p = GpuPtr(base, 4, array);
        if (!p) return true;
        DecodeColor(p, clrType, out);
        return true;
    }
}


void ApplyBPRegister(uint8_t reg, uint32_t val) { ApplyBPRegisterImpl(reg, val); }

static void ParseStream(ByteView fifo, size_t& offset, std::vector<GXCommand>& commands, int depth);



// Display lists are static geometry the game CALLs every frame; re-parsing
// them dominated the 3D-scene drain (measured 1.3s per 2s). Cache the parsed
// commands keyed by address+content, guarded by a hash of the parser state
// that gets baked into draw snapshots (VAT, arrays, matrix indices, channel
// control) so a state change forces a re-parse. LOAD_INDX payloads are the
// one thing read from RAM at parse time — on a cache hit they are re-read so
// skinning animation stays live. NWII_NODLCACHE=1 disables.
struct DLCacheEntry {
    uint64_t state_hash;
    uint64_t content_hash;
    std::vector<GXCommand> cmds;
};
static std::unordered_map<uint64_t, DLCacheEntry> s_dl_cache;
uint64_t g_prof_dl_hits = 0;
// NWII_SKINDBG report (state declared earlier for ParseCP visibility).
static void skin_report() {
    static auto t0 = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() < 2) return;
    t0 = now;
    printf("[SKIN] loaded rows:");
    for (int i = 0; i < 64; i++) if (g_skin_loaded_rows & (1ull<<i)) printf(" %d", i);
    printf(" | used posMtxIdx:");
    for (int i = 0; i < 64; i++) if (g_skin_used_rows & (1ull<<i)) printf(" %d", i);
    printf(" | used-but-unloaded:");
    for (int i = 0; i < 64; i++) if (g_skin_used_missing & (1ull<<i)) printf(" %d", i);
    printf(" | draws=%llu perVtxIdx=%llu defNonZero=%llu snapped=%llu\n",
           (unsigned long long)g_skin_draws_total,
           (unsigned long long)g_skin_draws_pmidx,
           (unsigned long long)g_skin_defnz,
           (unsigned long long)g_skin_snapped);
    g_skin_loaded_rows = g_skin_used_rows = g_skin_used_missing = 0;
    g_skin_draws_total = g_skin_draws_pmidx = g_skin_defnz = g_skin_snapped = 0;
}

static uint64_t DLStateHash() {
    uint64_t h = 14695981039346656037ull;
    for (int r = 0x30; r <= 0xBF; ++r) { h ^= g_state.cp[r]; h *= 1099511628211ull; }
    h ^= s_parse_xf[0x00E]; h *= 1099511628211ull;
    h ^= s_parse_xf[0x00F]; h *= 1099511628211ull;
    return h;
}

// (the list being parsed is a flushed copy, which stays until the batch is decoded: draws may point into it)
static bool s_list_stays = false;
static void ExpandDisplayList(uint32_t addr, uint32_t size,
                              std::vector<GXCommand>& commands, int depth) {
    uint32_t phys = addr & 0x1FFFFFFF;
    // MEM1 (24 MB at 0) or, on Wii, MEM2 (64 MB at 0x10000000): NW4R keeps
    // model display lists in MEM2.
    const bool in_mem1 = phys + size <= 0x01800000;
    const bool in_mem2 = phys >= 0x10000000 && phys + size <= 0x14000000;
    if (!nwii::runtime::g_mmu || size == 0 || size > 0x400000 ||
        !(in_mem1 || in_mem2) || depth >= 4)
        return;
    g_prof_dl_calls++;
    g_prof_dl_bytes += size;
    auto dl0 = std::chrono::steady_clock::now();

    // Decoded-list cache, off by default: it keyed on a sampled hash of the
    // list bytes, but the vertices a list points to (CPU-skinned characters)
    // change every frame, so a hit drew a character from an older frame --
    // floor showing through clothes for a frame. It hit about 1 call in 75.
    // NWII_DLCACHE=1 turns it back on.
    static const bool nocache = std::getenv("NWII_DLCACHE") == nullptr;
    const uint8_t* src = nwii::runtime::g_mmu->get_ptr(0x80000000u | phys);
    // Prefer the copy taken when the game actually made the call -- guest RAM
    // may already hold the next frame's list by the time we get here.
    std::vector<uint8_t> snap;
    bool stays = false;
    if (nwii::runtime::GX_DL_Fetch(addr, size, snap)) src = snap.data();
    // The game builds lists in RAM and flushes them; the renderer gets here up
    // to a frame later, when the buffer may hold a rebuilt list (another
    // material's TEV state on a frame's first draws: the floor drawn with the
    // curtains' texture setup for a frame). Read the copy made at the flush.
    else if (auto ch = OverlayFind(phys); ch && phys >= ch->addr && phys + size <= ch->addr + ch->len)
        src = ch->data.data() + (phys - ch->addr), g_prof_dl_hits++, stays = true;

    // NWII_DLDUMP=<dir>: save the first 200 distinct display lists as <addr>_<size>.bin
    static const char* dldump = std::getenv("NWII_DLDUMP");
    if (dldump && src) {
        static std::map<uint64_t, bool> seen;
        uint64_t k = ((uint64_t)addr << 32) | size;
        if (!seen.count(k) && seen.size() < 200) {
            seen[k] = true;
            char path[512];
            std::snprintf(path, sizeof path, "%s/%08X_%X.bin", dldump, addr, size);
            if (FILE* f = std::fopen(path, "wb")) { std::fwrite(src, 1, size, f); std::fclose(f); }
        }
    }

    if (src && !nocache && depth == 0) {
        // Sampled content hash: stride 512 plus the tail, cheap even for
        // multi-MB lists. DLs are effectively immutable once written.
        uint64_t ch = 14695981039346656037ull ^ size;
        for (uint32_t i = 0; i < size; i += 512) { ch ^= src[i]; ch *= 1099511628211ull; }
        for (uint32_t i = size > 32 ? size - 32 : 0; i < size; i++) { ch ^= src[i]; ch *= 1099511628211ull; }
        uint64_t key = ((uint64_t)phys << 23) ^ size;
        uint64_t sh = DLStateHash();
        auto it = s_dl_cache.find(key);
        if (it != s_dl_cache.end() && it->second.state_hash == sh &&
            it->second.content_hash == ch) {
            g_prof_dl_hits++;
            for (const GXCommand& c0 : it->second.cmds) {
                commands.push_back(c0);
                GXCommand& c = commands.back();
                // Replay parser-state side effects so main-stream commands
                // after the CALL still see the DL's CP/BP writes.
                if (c.type == GXCommandType::CPRegister)
                    ParseCP((uint8_t)c.reg, c.val);
                else if (c.type == GXCommandType::BPRegister) {
                    if (c.mask != 0xFFFFFF)
                        c.val = (s_parse_bp[c.reg & 0xFF] & ~c.mask) |
                                (c.raw_val & c.mask);
                    ParseBP((uint8_t)c.reg, c.val);
                }
                else if (c.type == GXCommandType::XFRegister &&
                         (c.val & 0x80000000u)) {
                    // LOAD_INDX marker: re-read the (possibly animated)
                    // matrix data from guest RAM at today's array base.
                    int array = 12 + ((c.val >> 24) & 0x3);
                    int num = (c.val >> 16) & 0xFF;
                    uint32_t index = c.val & 0xFFFF;
                    uint32_t base = g_state.arrayBase[array] +
                                    index * g_state.arrayStride[array];
                    for (int i = 0; i < num && i < (int)c.payload.size(); i++)
                        c.payload[i] =
                            nwii::runtime::g_mmu->read_f32(base + i * 4);
                    if (IsMatrixXF(c.reg))
                        ParseApplyMatrixWrite(c.reg, c.payload);
                } else if (c.type == GXCommandType::XFRegister &&
                           (IsMatrixXF(c.reg))) {
                    // Direct matrix write cached in the DL: feed the parse
                    // shadow so re-snapshots below stay live.
                    ParseApplyMatrixWrite(c.reg, c.payload);
                } else if (c.type == GXCommandType::DrawPrimitive && c.raw &&
                           c.raw->have_snap_mtx) {
                    // Re-snapshot the matrix from the current parse shadow so a
                    // cached skinned draw animates instead of freezing at the
                    // pose from when it was first parsed. (raw is shared_ptr;
                    // copy before mutating so the cache entry stays pristine.)
                    c.raw = std::make_shared<DrawRaw>(*c.raw);
                    uint32_t pb = (uint32_t)c.raw->defPosMtxIdx * 4;
                    uint32_t nb = 3u * (c.raw->defPosMtxIdx & 31);
                    if (pb + 12 <= 256 && nb + 9 <= 96) {
                        std::memcpy(c.raw->snap_pos_mtx, &g_parse_posmtx[pb], 12 * sizeof(float));
                        std::memcpy(c.raw->snap_nrm_mtx, &g_parse_nrmmtx[nb], 9 * sizeof(float));
                    }
                }
            }
            auto dl1 = std::chrono::steady_clock::now();
            g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
            return;
        }
        // Miss: parse into a local vector so it can be stored.
        std::vector<uint8_t> dl(src, src + size);
        size_t off = 0;
        std::vector<GXCommand> local;
        ParseStream(dl, off, local, depth + 1);
        if (s_dl_cache.size() > 512)
            s_dl_cache.clear();
        s_dl_cache[key] = {sh, ch, local};
        commands.insert(commands.end(), local.begin(), local.end());
        auto dl1 = std::chrono::steady_clock::now();
        g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
        return;
    }

    // parsed where it lies (src: the snapshot, a flushed copy or guest RAM)
    std::vector<uint8_t> dl;
    if (!src) {
        dl.resize(size);
        for (uint32_t i = 0; i < size; i++)
            dl[i] = nwii::runtime::g_mmu->read8(addr + i);
        src = dl.data();
    }
    size_t off = 0;
    const bool stays_before = std::exchange(s_list_stays, stays && nocache);
    ParseStream(ByteView(src, size), off, commands, depth + 1);
    s_list_stays = stays_before;
    auto dl1 = std::chrono::steady_clock::now();
    g_prof_dl_us += std::chrono::duration_cast<std::chrono::microseconds>(dl1 - dl0).count();
}

// Drain-path profiling counters, reported by ProcessGXFifo's [GXPROF] line.
// The 3D-scene drain still burns seconds somewhere after deferred decode;
// these split the cost by cause instead of guessing.
uint64_t g_prof_draws = 0;        // draws snapshotted
uint64_t g_prof_draw_bytes = 0;   // raw vertex bytes copied
uint64_t g_prof_dl_calls = 0;     // display-list expansions
uint64_t g_prof_dl_bytes = 0;     // display-list bytes copied+parsed
uint64_t g_prof_cmds = 0;         // commands emitted
uint64_t g_prof_unknown = 0;
uint64_t g_prof_dl_us = 0;      // time inside display-list expansion
uint64_t g_prof_snap_us = 0;    // time snapshotting draws
uint64_t g_prof_dl_loadindx = 0; // LOAD_INDX commands seen inside display lists      // unknown-opcode single-byte skips

namespace {
    // Byte width of one attribute in the vertex stream.
    inline size_t AttrBytes(VtxAttrMask mask, VtxAttrType type, int ncomp,
                            bool is_color) {
        switch (mask) {
        case VtxAttrMask::None:    return 0;
        case VtxAttrMask::Index8:  return 1;
        case VtxAttrMask::Index16: return 2;
        default:
            return is_color ? (size_t)ColorBytes(type)
                            : (size_t)TypeSize(type) * ncomp;
        }
    }

    size_t VertexSize(const VATSlot& vat) {
        size_t sz = vat.posMatIdx ? 1 : 0;
        for (int t = 0; t < 8; t++)
            if (vat.texMatIdx[t]) sz++;
        sz += AttrBytes(vat.posMask, vat.posType, vat.posElements ? 3 : 2, false);
        {
            size_t nrm = AttrBytes(vat.nrmMask, vat.nrmType,
                                   vat.nrmElements ? 9 : 3, false);
            // Three indices, not one, when NBT normals come in by index.
            if (vat.nrmIndex3 && vat.nrmElements &&
                (vat.nrmMask == VtxAttrMask::Index8 ||
                 vat.nrmMask == VtxAttrMask::Index16))
                nrm *= 3;
            sz += nrm;
        }
        for (int ci = 0; ci < 2; ci++)
            sz += AttrBytes(vat.clrMask[ci], vat.clrType[ci], 1, true);
        for (int t = 0; t < 8; t++)
            sz += AttrBytes(vat.texMask[t], vat.texType[t],
                            vat.texElements[t] ? 2 : 1, false);
        return sz;
    }
} // namespace

void FifoParser::OverlayRetiredClear() { s_overlay_retired.clear(); }
std::vector<std::shared_ptr<const FlushChunk>> FifoParser::OverlayRetiredTake() { return std::exchange(s_overlay_retired, {}); }

// One vertex from the draw's raw bytes at off (advanced past it): false when the data ends first
template <bool kTransform = true>
static inline bool DecodeVertex(const DrawRaw& r, const DrawBytes& buf, size_t& off, VertexData& vtx) {
    const size_t buf_size = buf.size();
    vtx.posMtxIdx = r.defPosMtxIdx;
    for (int t = 0; t < 8; t++)
        vtx.texMtxIdx[t] = r.defTexMtxIdx[t];
    if (r.vat.posMatIdx) {
        if (off + 1 > buf_size) return false;
        vtx.posMtxIdx = buf[off++];
    }
    if (g_skindbg && vtx.posMtxIdx < 64) {
        g_skin_used_rows |= (1ull << vtx.posMtxIdx);
        if (!(g_skin_loaded_rows & (1ull << vtx.posMtxIdx)))
            g_skin_used_missing |= (1ull << vtx.posMtxIdx);
    }
    for (int t = 0; t < 8; t++) {
        if (r.vat.texMatIdx[t]) {
            if (off + 1 > buf_size) return false;
            vtx.texMtxIdx[t] = buf[off++];
        }
    }
    vtx.has_pos = (r.vat.posMask != VtxAttrMask::None);
    if (!ReadVectorAttr(buf, off, buf_size, r.vat.posMask, r.vat.posType,
                        r.vat.posShift, r.arrayBase[0], r.arrayStride[0],
                        r.vat.posElements ? 3 : 2, vtx.pos, 0))
        return false;
    // CLR1 and tex1-7 are parsed for stream position only (the renderer
    // uses clr0/tex0). Normals are decoded only for lit draws.
    // Three indices when NBT normals arrive by index: consume the extra two
    // so the stream position stays right even though only the normal is
    // used. Getting this wrong is invisible on this vertex and fatal on
    // every one after it.
    const bool nrm_idx3 =
        r.vat.nrmIndex3 && r.vat.nrmElements &&
        (r.vat.nrmMask == VtxAttrMask::Index8 ||
         r.vat.nrmMask == VtxAttrMask::Index16);
    const size_t nrm_idx_bytes =
        (r.vat.nrmMask == VtxAttrMask::Index16) ? 2 : 1;

    vtx.opos[0] = vtx.pos[0]; vtx.opos[1] = vtx.pos[1]; vtx.opos[2] = vtx.pos[2];
    if (r.vat.nrmMask != VtxAttrMask::None) {
        vtx.has_norm = true;
        float nbt[9];
        // Normals have a fixed scale: 1.0 = 1<<6 for S8, 1<<14 for S16.
        const uint8_t nshift = r.vat.nrmType == VtxAttrType::S8 ? 6
                             : r.vat.nrmType == VtxAttrType::S16 ? 14 : 0;
        if (!ReadVectorAttr(buf, off, buf_size, r.vat.nrmMask, r.vat.nrmType,
                            nshift, r.arrayBase[1], r.arrayStride[1],
                            r.vat.nrmElements ? 9 : 3, nbt, 1))
            return false;
        vtx.onrm[0] = nbt[0]; vtx.onrm[1] = nbt[1]; vtx.onrm[2] = nbt[2];
        if (nrm_idx3) off += 2 * nrm_idx_bytes;
        vtx.norm[0] = nbt[0]; vtx.norm[1] = nbt[1]; vtx.norm[2] = nbt[2];
    } else {
        off += AttrBytes(r.vat.nrmMask, r.vat.nrmType,
                         r.vat.nrmElements ? 9 : 3, false);
        if (nrm_idx3) off += 2 * nrm_idx_bytes;
    }
    if (r.vat.clrMask[0] != VtxAttrMask::None) {
        float col[4];
        if (!ReadColorAttr(buf, off, buf_size, r.vat.clrMask[0],
                           r.vat.clrType[0], r.arrayBase[2],
                           r.arrayStride[2], col, 2))
            return false;
        vtx.has_color = true;
        vtx.color[0] = col[0]; vtx.color[1] = col[1];
        vtx.color[2] = col[2]; vtx.color[3] = col[3];
    }
    if (r.vat.clrMask[1] != VtxAttrMask::None) {
        if (!ReadColorAttr(buf, off, buf_size, r.vat.clrMask[1],
                           r.vat.clrType[1], r.arrayBase[3],
                           r.arrayStride[3], vtx.color1, 3))
            return false;
        vtx.has_color1 = true;
    }
    for (int t = 0; t < 8; t++) {
        if (r.vat.texMask[t] == VtxAttrMask::None) continue;
        vtx.has_tex[t] = true;
        if (!ReadVectorAttr(buf, off, buf_size, r.vat.texMask[t],
                            r.vat.texType[t], r.vat.texShift[t],
                            r.arrayBase[4 + t], r.arrayStride[4 + t],
                            r.vat.texElements[t] ? 2 : 1, vtx.tex[t], 4 + t))
            return false;
    }
    if (off > buf_size)
        return false;

    if constexpr (!kTransform) return true;
    // Transform by the per-draw matrix snapshot (GX 3x4). Doing it here,
    // with the matrix captured at this draw's stream position, fixes the
    // matrix-swap skinning scramble where a live render-time lookup would
    // use whatever matrix was written last.
    if (!r.snap_pos_bank.empty() && vtx.has_pos) {
        const uint32_t pb = (uint32_t)vtx.posMtxIdx * 4;
        const uint32_t nb = 3u * (vtx.posMtxIdx & 31);
        if (pb + 12 <= 256 && nb + 9 <= 96) {
            const float* m = &r.snap_pos_bank[pb];
            float x = vtx.pos[0], y = vtx.pos[1], z = vtx.pos[2];
            vtx.pos[0] = m[0]*x + m[1]*y + m[2]*z + m[3];
            vtx.pos[1] = m[4]*x + m[5]*y + m[6]*z + m[7];
            vtx.pos[2] = m[8]*x + m[9]*y + m[10]*z + m[11];
            if (vtx.has_norm && !r.snap_nrm_bank.empty()) {
                const float* n = &r.snap_nrm_bank[nb];
                float a = vtx.norm[0], b = vtx.norm[1], cc = vtx.norm[2];
                vtx.norm[0] = n[0]*a + n[1]*b + n[2]*cc;
                vtx.norm[1] = n[3]*a + n[4]*b + n[5]*cc;
                vtx.norm[2] = n[6]*a + n[7]*b + n[8]*cc;
            }
            vtx.pre_xf = true;
        }
    } else if (r.have_snap_mtx && vtx.has_pos) {
        const float* m = r.snap_pos_mtx;
        float x = vtx.pos[0], y = vtx.pos[1], z = vtx.pos[2];
        vtx.pos[0] = m[0]*x + m[1]*y + m[2]*z + m[3];
        vtx.pos[1] = m[4]*x + m[5]*y + m[6]*z + m[7];
        vtx.pos[2] = m[8]*x + m[9]*y + m[10]*z + m[11];
        if (vtx.has_norm) {
            const float* n = r.snap_nrm_mtx;
            float a = vtx.norm[0], b = vtx.norm[1], cc = vtx.norm[2];
            vtx.norm[0] = n[0]*a + n[1]*b + n[2]*cc;
            vtx.norm[1] = n[3]*a + n[4]*b + n[5]*cc;
            vtx.norm[2] = n[6]*a + n[7]*b + n[8]*cc;
        }
        vtx.pre_xf = true;
    }
    return true;
}

// ---- Models kept on the card (gx/mesh_cache.h) ----
std::atomic<bool> g_mesh_on{false};
namespace {
struct MeshEntry {
    uint32_t first_pic = 0, last_pic = 0;
    bool building = false;
    std::shared_ptr<GpuMesh> mesh;
};
// which elements of each array a draw's indices reach (known by the draw's bytes and format)
struct MeshRanges {
    uint32_t last_pic = 0;
    uint16_t lo[12], hi[12];
};
struct MeshShard {
    std::mutex m;
    std::unordered_map<uint64_t, MeshEntry> meshes;
    std::unordered_map<uint64_t, MeshRanges> ranges;
};
constexpr unsigned kMeshShards = 64;
MeshShard& ShardOf(uint64_t h) { static MeshShard* s = new MeshShard[kMeshShards]; return s[h >> 58]; }
std::atomic<uint32_t> s_mesh_pic{1};
// A model goes to the card once it has been drawn, unchanged, for this many pictures (a character's
// pose lasts one tick of the game: the 2-6 pictures drawn of it are not worth an upload) ...
constexpr uint32_t kMeshAge = 12;
// ... and leaves when it has not been drawn for this many
constexpr uint32_t kMeshKeep = 900;
// floats put into models per picture at most: a new area's arrive over several pictures
constexpr int64_t kMeshBudget = (2 << 20) / 4;
std::atomic<int64_t> s_mesh_budget{kMeshBudget};
std::mutex& s_mesh_freed_m = *new std::mutex;
std::vector<MeshPlace>& s_mesh_freed = *new std::vector<MeshPlace>;

// NWII_MESHLOG=1: every 240 pictures, how many draws and vertices went which way
bool MeshLogOn() { static const bool on = std::getenv("NWII_MESHLOG") != nullptr; return on; }
enum { kStCached, kStStream, kStSmall, kStFlat, kStFormat, kStTc, kStArray, kStN };
std::atomic<uint64_t> s_mesh_draws[kStN], s_mesh_verts[kStN];
inline void MeshStat(int k, uint32_t n) { if (MeshLogOn()) s_mesh_draws[k]++, s_mesh_verts[k] += n; }

// What feeds each texture coordinate: 0 position, 1 normal, 2 colour 0, 3 colour 1, 4 nothing, 8 + t
// the vertex's own coordinate t
bool MeshTexGen(const DrawRaw& r, int k, uint8_t& in, float* m) {
    static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    std::memcpy(m, ident, sizeof ident);
    if (k >= (int)r.num_texgens) { in = (uint8_t)(8 + k); return true; }
    // (as vertex_emit.h GenerateTexCoordsWith, all its steps in one matrix)
    const uint32_t tg = r.texgen[k];
    const bool proj = (tg >> 1) & 1, abc1 = (tg >> 2) & 1;
    const int type = (tg >> 4) & 7, src = (tg >> 7) & 0x1F;
    if (type == 1) return false;  // (emboss)
    if (type >= 2) { in = type == 2 ? 2 : 3; return true; }
    in = src == 0 ? 0 : src == 1 || src == 3 || src == 4 ? 1 : src == 2 ? 2 : src >= 5 && src <= 12 ? (uint8_t)(8 + src - 5) : 4;
    const int base = r.defTexMtxIdx[k] * 4;
    float a[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1};  // (q = 1)
    if (r.defTexMtxIdx[k] != 60 && base + (proj ? 12 : 8) <= 256)
        std::memcpy(a, &r.mtx->pos[base], (proj ? 12 : 8) * sizeof(float));
    if (!abc1) for (int j = 0; j < 12; j += 4) a[j + 3] += a[j + 2], a[j + 2] = 0;
    if (r.dual) {
        const uint32_t pt = r.post[k];
        if ((pt >> 8) & 1) return false;  // (normalised in between: no one matrix)
        const int pb = (pt & 0x3F) * 4;
        if (pb + 12 <= 256) {
            const float* p = &r.mtx->post[pb];
            float o[12];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 4; ++j)
                    o[4 * i + j] = p[4 * i] * a[j] + p[4 * i + 1] * a[4 + j] + p[4 * i + 2] * a[8 + j] + (j == 3 ? p[4 * i + 3] : 0.f);
            std::memcpy(a, o, sizeof a);
        }
    }
    if (!proj) a[8] = a[9] = a[10] = 0, a[11] = 1;
    std::memcpy(m, a, sizeof a);
    return true;
}

// The draw's vertices as the card gets them; how many there were
constexpr uint8_t kMeshTcHere = 0xF0;  // (a coordinate generated here)
uint32_t MeshVertices(const DrawRaw& r, int nt, const uint8_t* in, float* o) {
    size_t off = 0;
    uint32_t n = 0;
    EmitState st{r.num_texgens, r.dual, {}, {}, r.mtx->pos, r.mtx->nrm, r.mtx->post};
    std::memcpy(st.texgen, r.texgen, sizeof st.texgen);
    std::memcpy(st.post, r.post, sizeof st.post);
    const bool here = std::find(in, in + nt, kMeshTcHere) != in + nt;
    GPUVertex g;
    for (; n < r.count; ++n) {
        VertexData v;
        if (!DecodeVertex<false>(r, r.bytes, off, v)) break;
        o[0] = v.opos[0], o[1] = v.opos[1], o[2] = v.opos[2];
        if (v.has_color) std::memcpy(o + 3, v.color, 4 * sizeof(float));
        else o[3] = o[4] = o[5] = o[6] = 1.f;
        if (v.has_norm) std::memcpy(o + 7, v.onrm, 3 * sizeof(float));
        else o[7] = o[8] = o[9] = 0.f;
        o += 10;
        if (here) GenerateTexCoordsWith(v, st, g);
        for (int k = 0; k < nt; ++k, o += 3) {
            switch (in[k]) {
            case kMeshTcHere: std::memcpy(o, g.tc[k], 3 * sizeof(float)); break;
            case 0: std::memcpy(o, v.opos, 3 * sizeof(float)); break;
            case 1: std::memcpy(o, v.onrm, 3 * sizeof(float)); break;
            case 2: o[0] = v.color[0], o[1] = v.color[1], o[2] = 1.f; break;
            case 3: o[0] = v.color1[0], o[1] = v.color1[1], o[2] = 1.f; break;
            case 4: o[0] = o[1] = 0.f, o[2] = 1.f; break;
            default: o[0] = v.tex[in[k] - 8][0], o[1] = v.tex[in[k] - 8][1], o[2] = 1.f; break;
            }
        }
    }
    return n;
}

// n bytes at addr as the draw reads them, if they lie in one piece (else nullptr)
const uint8_t* MeshRange(const DrawRaw& r, uint32_t addr, uint32_t n, int array) {
    const uint32_t pa = addr & 0x3FFFFFFF;
    const FlushChunk* own = r.chunks[array];
    if (own && pa >= own->addr && pa + n <= own->addr + own->len) return own->data.data() + (pa - own->addr);
    for (const FlushChunk* c : r.chunks) {
        if (!c) continue;
        if (pa >= c->addr && pa + n <= c->addr + c->len) return c->data.data() + (pa - c->addr);
        if (pa < c->addr + c->len && pa + n > c->addr) return nullptr;
    }
    const uint8_t *a = nwii::runtime::g_mmu->get_ptr(addr), *b = nwii::runtime::g_mmu->get_ptr(addr + n - 1);
    return a && b == a + (n - 1) ? a : nullptr;
}

// The hash of all the draw's vertices are made of; false if its arrays cannot be read in one piece
bool MeshHash(const DrawRaw& r, int nt, const uint8_t* in, uint64_t& out) {
    const VATSlot& vat = r.vat;
    struct Attr { int array; uint32_t off, idx, size; };
    Attr at[12];
    int na = 0;
    uint32_t off = 0;
    auto add = [&](int array, VtxAttrMask m, uint32_t direct, uint32_t read, uint32_t indices = 1) {
        if (m == VtxAttrMask::Index8) at[na++] = {array, off, 1, read}, off += indices;
        else if (m == VtxAttrMask::Index16) at[na++] = {array, off, 2, read}, off += 2 * indices;
        else if (m == VtxAttrMask::Direct) off += direct;
    };
    const uint32_t ps = (uint32_t)TypeSize(vat.posType) * (vat.posElements ? 3 : 2), ns = (uint32_t)TypeSize(vat.nrmType) * (vat.nrmElements ? 9 : 3);
    add(0, vat.posMask, ps, ps);
    add(1, vat.nrmMask, ns, ns, vat.nrmIndex3 && vat.nrmElements ? 3 : 1);
    for (int c = 0; c < 2; ++c) add(2 + c, vat.clrMask[c], (uint32_t)ColorBytes(vat.clrType[c]), 4);
    for (int t = 0; t < 8; ++t) {
        const uint32_t s = (uint32_t)TypeSize(vat.texType[t]) * (vat.texElements[t] ? 2 : 1);
        add(4 + t, vat.texMask[t], s, s);
    }
    if (!off || (size_t)off * r.count > r.bytes.size()) return false;
    const uint64_t shape = XXH3_64bits_withSeed(&vat, sizeof vat, r.count);
    const uint64_t h1 = XXH3_64bits_withSeed(r.bytes.data(), r.bytes.size(), shape);
    const uint32_t pic = s_mesh_pic.load(std::memory_order_relaxed);
    MeshRanges rg;
    if (na) {
        MeshShard& sh = ShardOf(h1);
        bool have = false;
        {
            std::lock_guard<std::mutex> lk(sh.m);
            auto it = sh.ranges.find(h1);
            if (it != sh.ranges.end()) it->second.last_pic = pic, rg = it->second, have = true;
        }
        if (!have) {
            rg.last_pic = pic;
            for (int a = 0; a < na; ++a) {
                uint32_t lo = 0xFFFF, hi = 0;
                const uint8_t* p = r.bytes.data() + at[a].off;
                for (uint32_t i = 0; i < r.count; ++i, p += off) {
                    const uint32_t x = at[a].idx == 1 ? p[0] : (uint32_t)p[0] << 8 | p[1];
                    lo = std::min(lo, x), hi = std::max(hi, x);
                }
                rg.lo[a] = (uint16_t)lo, rg.hi[a] = (uint16_t)hi;
            }
            std::lock_guard<std::mutex> lk(sh.m);
            sh.ranges[h1] = rg;
        }
    }
    uint64_t h = XXH3_64bits_withSeed(in, (size_t)nt, h1);
    for (int a = 0; a < na; ++a) {
        const uint32_t stride = r.arrayStride[at[a].array], n = (uint32_t)(rg.hi[a] - rg.lo[a]) * stride + at[a].size;
        // (a draw that reaches far into a shared array for a few vertices: not worth reading all of it)
        if (n > 65536 + 256u * r.count) return false;
        const uint8_t* p = MeshRange(r, r.arrayBase[at[a].array] + rg.lo[a] * stride, n, at[a].array);
        if (!p) return false;
        h = XXH3_64bits_withSeed(p, n, h ^ stride);
    }
    out = h;
    return true;
}
}  // namespace

GpuMesh::~GpuMesh() {
    if (arena < 0) return;
    std::lock_guard<std::mutex> lk(s_mesh_freed_m);
    s_mesh_freed.push_back({arena, first, count});
}
std::vector<MeshPlace> MeshTakeFreed() {
    std::lock_guard<std::mutex> lk(s_mesh_freed_m);
    return std::exchange(s_mesh_freed, {});
}

void MeshCacheTick(unsigned pictures) {
    if (!pictures || !MeshOn()) return;
    const uint32_t pic = s_mesh_pic.fetch_add(pictures) + pictures;
    s_mesh_budget.store(kMeshBudget);
    // one part of the cache a picture
    MeshShard& sh = ShardOf((uint64_t)(pic % kMeshShards) << 58);
    std::vector<std::shared_ptr<GpuMesh>> gone;
    size_t held = 0;
    {
        std::lock_guard<std::mutex> lk(sh.m);
        for (auto it = sh.meshes.begin(); it != sh.meshes.end();) {
            MeshEntry& e = it->second;
            if (!e.building && pic - e.last_pic > (e.mesh ? kMeshKeep : kMeshAge)) {
                if (e.mesh) gone.push_back(std::move(e.mesh));
                it = sh.meshes.erase(it);
            } else ++it, ++held;
        }
        for (auto it = sh.ranges.begin(); it != sh.ranges.end();)
            if (pic - it->second.last_pic > kMeshKeep) it = sh.ranges.erase(it);
            else ++it;
    }
    if (MeshLogOn()) {
        static uint32_t from = pic;
        if (pic - from >= 240) {
            static const char* const name[kStN] = {"on the card", "streamed", "small", "2D", "other format", "texgen", "arrays"};
            std::printf("[MESH] per picture:");
            for (int k = 0; k < kStN; ++k)
                std::printf(" %s %.0f draws %.0f verts;", name[k], (double)s_mesh_draws[k].exchange(0) / (pic - from), (double)s_mesh_verts[k].exchange(0) / (pic - from));
            std::printf(" ~%zu known\n", held * kMeshShards);
            from = pic;
        }
    }
}

// A 3D triangle list as raw vertices and a record of matrices (gx/mesh_cache.h); false: the old way
// NWII_MESHCHECK=1: every vertex through the record (as the shader does) against the CPU's own way
static void MeshAgainstCpu(const DrawRaw& r, const MeshRec& rec, int nt, const float* raw, uint32_t n) {
    static std::atomic<uint64_t> verts{0}, off_n{0};
    static std::atomic<int> said{0};
    EmitState st{r.num_texgens, r.dual, {}, {}, r.mtx->pos, r.mtx->nrm, r.mtx->post};
    std::memcpy(st.texgen, r.texgen, sizeof st.texgen);
    std::memcpy(st.post, r.post, sizeof st.post);
    size_t at = 0;
    const int K = (int)MeshStride(nt);
    for (uint32_t i = 0; i < n; ++i, raw += K) {
        VertexData v;
        if (!DecodeVertex(r, r.bytes, at, v)) break;
        GPUVertex g;
        EmitVertexWith(v, st, g);
        const float* want = &g.x;
        float got[10 + 3 * kMeshMaxTc];
        auto through = [](const float* m, const float* p, float w, float* o) {
            for (int k = 0; k < 3; ++k) o[k] = m[4 * k] * p[0] + m[4 * k + 1] * p[1] + m[4 * k + 2] * p[2] + m[4 * k + 3] * w;
        };
        through(rec.pos, raw, 1.f, got);
        std::memcpy(got + 3, raw + 3, 16);
        through(rec.nrm, raw + 7, 0.f, got + 7);
        for (int t = 0; t < nt; ++t) through(rec.tex[t], raw + 10 + 3 * t, 1.f, got + 10 + 3 * t);
        for (int k = 0; k < K; ++k)
            if (!(std::fabs(got[k] - want[k]) <= 1e-3f * std::max(1.f, std::fabs(want[k])))) {
                ++off_n;
                if (said++ < 40)
                    std::printf("[MESHCHECK] vertex %u of %u, value %d: %g through the record, %g on the CPU (texgens %u, tg %08X post %08X)\n", i, n, k, got[k], want[k],
                                r.num_texgens, k >= 10 ? r.texgen[(k - 10) / 3] : 0u, k >= 10 ? r.post[(k - 10) / 3] : 0u);
                break;
            }
    }
    const uint64_t was = verts.fetch_add(n);
    if (was / 50000000 != (was + n) / 50000000)
        std::printf("[MESHCHECKED] %llu million vertices, %llu not the same\n", (unsigned long long)((was + n) / 1000000), (unsigned long long)off_n.load());
}

static bool DecodeMesh(GXCommand& c, const DrawRaw& r) {
    static const uint32_t kMin = std::getenv("NWII_MESHMIN") ? (uint32_t)std::max(12, std::atoi(std::getenv("NWII_MESHMIN"))) : 24;
    if (r.count < kMin) { MeshStat(kStSmall, r.count); return false; }
    if (!r.persp) { MeshStat(kStFlat, r.count); return false; }
    const VATSlot& vat = r.vat;
    bool plain = c.prim_type == 0x90 && !vat.posMatIdx && !r.mid_pos && vat.posMask != VtxAttrMask::None &&
                 (uint32_t)r.defPosMtxIdx * 4 + 12 <= 256 && !nwii_interp_on() && !nwii_guided_interp();
    for (int t = 0; t < 8; ++t) plain &= !vat.texMatIdx[t];
    if (!plain) { MeshStat(kStFormat, r.count); return false; }
    int nt = (int)std::min<uint32_t>(r.num_texgens, 8);
    for (int t = nt; t < 8; ++t)
        if (vat.texMask[t] != VtxAttrMask::None) nt = t + 1;
    MeshRec& rec = *reinterpret_cast<MeshRec*>(c.emit_dst);
    uint8_t in[8];
    // Coordinates no matrix gives (emboss, normalised in between) are made here, the rest of the
    // draw still by the card: every layer of a model must get its depth the same way, or they flicker
    bool made_here = false;
    for (int k = 0; k < nt; ++k)
        if (!MeshTexGen(r, k, in[k], rec.tex[k])) in[k] = kMeshTcHere, made_here = true;
    if (made_here) MeshStat(kStTc, r.count);
    std::memcpy(rec.pos, r.have_snap_mtx ? r.snap_pos_mtx : &r.mtx->pos[r.defPosMtxIdx * 4], sizeof rec.pos);
    const float* nm = r.have_snap_mtx ? r.snap_nrm_mtx : &r.mtx->nrm[3 * (r.defPosMtxIdx & 31)];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) rec.nrm[4 * i + j] = nm[3 * i + j];
        rec.nrm[4 * i + 3] = 0.f;
    }
    c.compact_nt = (int8_t)nt, c.compact_mi = r.defPosMtxIdx;
    c.mesh.reset();

    static const bool check = std::getenv("NWII_MESHCHECK") != nullptr;  // (each hit against its vertices now)
    float* const out = reinterpret_cast<float*>(c.emit_dst) + sizeof(MeshRec) / sizeof(float);
    uint64_t h = 0;
    bool build = false;
    MeshShard* sh = nullptr;
    if (made_here) {
        // (they change with the matrices: not kept)
    } else if (MeshHash(r, nt, in, h)) {
        const uint32_t pic = s_mesh_pic.load(std::memory_order_relaxed);
        sh = &ShardOf(h);
        std::lock_guard<std::mutex> lk(sh->m);
        MeshEntry& e = sh->meshes[h];
        if (!e.first_pic) e.first_pic = pic;
        e.last_pic = pic;
        if (e.mesh) c.mesh = e.mesh;
        else if (!e.building && pic - e.first_pic >= kMeshAge &&
                 s_mesh_budget.fetch_sub((int64_t)(r.count * MeshStride(nt))) > 0) e.building = build = true;
    } else MeshStat(kStArray, 0);
    if (c.mesh) {
        c.mesh_kind = kMeshCached, c.emitted_n = c.mesh->count;
        MeshStat(kStCached, c.emitted_n);
        if (check) {
            const uint32_t n = MeshVertices(r, nt, in, out);
            static std::atomic<int> said{0};
            if ((n - n % 3 != c.mesh->count || c.mesh->nt != nt || std::memcmp(out, c.mesh->data.data(), c.mesh->count * MeshStride(nt) * sizeof(float))) && said++ < 40)
                std::printf("[MESHCHECK] a kept model of %u vertices is not what the game draws now\n", c.mesh->count);
            MeshAgainstCpu(r, rec, nt, c.mesh->data.data(), c.mesh->count);
        }
        return true;
    }
    const uint32_t n = MeshVertices(r, nt, in, out);
    c.mesh_kind = kMeshStream, c.emitted_n = n - n % 3;
    if (check) MeshAgainstCpu(r, rec, nt, out, c.emitted_n);
    MeshStat(kStStream, c.emitted_n);
    if (build) {
        auto m = std::make_shared<GpuMesh>();
        m->count = c.emitted_n, m->nt = nt;
        m->data.assign(out, out + c.emitted_n * MeshStride(nt));
        std::lock_guard<std::mutex> lk(sh->m);
        MeshEntry& e = sh->meshes[h];
        e.building = false;
        if (m->count) e.mesh = std::move(m);
    }
    return true;
}

void FifoParser::DecodeDraw(GXCommand& c) {
    if (c.type != GXCommandType::DrawPrimitive || !c.raw || !c.vertices.empty() || c.emitted_n)
        return;
    // With the vertices finished here, the renderer needs the decoded ones only for debug views
    static const bool keep = std::getenv("NWII_EMITCHECK") || std::getenv("NWII_FLICKERAUTO") ||
                             std::getenv("NWII_FRAMESIG") || std::getenv("NWII_DUMPAT");
    const bool emit = EmitInWorkers() && c.raw->mtx && c.emit_dst;
    const DrawRaw& r = *c.raw;
    s_cur_chunks = r.chunks;
    struct ChunkReset { ~ChunkReset() { s_cur_chunks = nullptr; } } chunk_reset;
    c.mesh_kind = kMeshNone;
    if (emit && !keep && MeshOn() && DecodeMesh(c, r)) { c.raw.reset(); return; }
    const DrawBytes& buf = r.bytes;
    size_t off = 0;
    // the position matrix index each finished vertex used (frame interpolation, below)
    thread_local std::vector<uint8_t> mtx_idx;
    mtx_idx.clear();
    size_t n = 0;
    EmitState st{r.num_texgens, r.dual, {}, {}, emit ? r.mtx->pos : nullptr, emit ? r.mtx->nrm : nullptr,
                 emit ? r.mtx->post : nullptr};
    // Guided in-between pictures: a CPU-skinned draw's halfway positions, from the halfway copy of
    // its position array, through each vertex's own matrix (its real position where the copy
    // does not reach)
    const FlushChunk* mid = emit ? r.mid_pos : nullptr;
    c.mid_pos.clear();
    if (mid) c.mid_pos.reserve(3 * (size_t)r.count);
    auto mid_vertex = [&](const VertexData& vtx, const GPUVertex& done) {
        const int nc = r.vat.posElements ? 3 : 2;
        const uint32_t pa = s_pos_addr & 0x3FFFFFFF, sz = (uint32_t)(nc * TypeSize(r.vat.posType));
        const uint32_t mi = vtx.posMtxIdx;
        if (pa < mid->addr || pa + sz > mid->addr + mid->len || mi * 4 + 12 > 256) {
            c.mid_pos.insert(c.mid_pos.end(), {done.x, done.y, done.z});
            return;
        }
        float q[3] = {0, 0, 0};
        DecodeComps(mid->data.data() + (pa - mid->addr), r.vat.posType, r.vat.posShift, nc, q);
        const float* m = !r.snap_pos_bank.empty() ? &r.snap_pos_bank[mi * 4]
                       : r.have_snap_mtx ? r.snap_pos_mtx : &r.mtx->pos[mi * 4];
        for (int k = 0; k < 3; ++k) c.mid_pos.push_back(m[4 * k] * q[0] + m[4 * k + 1] * q[1] + m[4 * k + 2] * q[2] + m[4 * k + 3]);
    };
    if (emit && !keep) {
        // Each vertex is decoded and finished for the GPU in one go (decoding them all into a
        // list first and finishing them in a second pass wrote and read back ~200 bytes a vertex)
        std::memcpy(st.texgen, r.texgen, sizeof st.texgen);
        std::memcpy(st.post, r.post, sizeof st.post);
        mtx_idx.reserve(r.count);
        // compact (gx_command.h): the generated coordinates, and any the vertices bring beyond them
        // (the renderer passes those through). Not with the renderer's own interpolation, which
        // keeps the vertices, nor with a matrix index per vertex. NWII_NOCOMPACT=1: whole ones.
        static const bool compact_on = !nwii_interp_on() && !std::getenv("NWII_NOCOMPACT");
        if (compact_on && c.prim_type == 0x90 && !mid && !r.vat.posMatIdx) {
            int nt = (int)std::min<uint32_t>(r.num_texgens, 8);
            for (int t = nt; t < 8; ++t)
                if (r.vat.texMask[t] != VtxAttrMask::None) nt = t + 1;
            c.compact_nt = (int8_t)nt, c.compact_mi = r.defPosMtxIdx;
            const size_t k = 10 + 3 * (size_t)nt;
            float* out = reinterpret_cast<float*>(c.emit_dst);
            GPUVertex done;
            for (; n < r.count; ++n, out += k) {
                VertexData vtx;
                if (!DecodeVertex(r, buf, off, vtx)) break;
                EmitVertexWith(vtx, st, done);
                std::memcpy(out, &done.x, k * sizeof(float));
            }
            if (n) mtx_idx.push_back(r.defPosMtxIdx);
        } else for (; n < r.count; ++n) {
            VertexData vtx;
            if (!DecodeVertex(r, buf, off, vtx)) break;
            EmitVertexWith(vtx, st, c.emit_dst[n]);
            mtx_idx.push_back(vtx.posMtxIdx);
            if (mid) mid_vertex(vtx, c.emit_dst[n]);
        }
    } else {
        std::vector<VertexData>& out = c.vertices.get();
        out.clear();
        out.reserve(r.count);
        for (uint32_t i = 0; i < r.count; i++) {
            // decoded in place (copying the ~200-byte struct in was ~5% of the renderer); a vertex
            // cut short by the end of the data is removed again
            VertexData& vtx = out.emplace_back();
            if (!DecodeVertex(r, buf, off, vtx)) { out.pop_back(); break; }
        }
        if (emit) {
            std::memcpy(st.texgen, r.texgen, sizeof st.texgen);
            std::memcpy(st.post, r.post, sizeof st.post);
            n = std::min<size_t>(out.size(), r.count);
            for (size_t k = 0; k < n; ++k) EmitVertexWith(out[k], st, c.emit_dst[k]), mtx_idx.push_back(out[k].posMtxIdx);
            if (mid) c.mid_pos.clear();  // (positions read per vertex above are gone: none for this draw)
        }
    }
    c.dbg_clr0 = (uint8_t)((int)r.vat.clrMask[0] | ((int)r.vat.clrType[0] << 4) | (r.vat.clrElements[0] << 7));
    c.dbg_clr_base = r.arrayBase[2];
    c.dbg_pos = (uint8_t)((int)r.vat.posMask | ((int)r.vat.posType << 4) | (r.vat.posElements << 7));
    c.dbg_pos_base = r.arrayBase[0];
    c.dbg_pos_stride = r.arrayStride[0];
    c.dbg_clr_stride = r.arrayStride[2];
    if (emit) {
        c.emitted_n = (uint32_t)n;
        // Frame interpolation: the position matrices used, from the same sources as the
        // transform above, so the renderer can match this draw with the last frame's
        static const bool interp = nwii_interp_on() || nwii_widescreen();  // (widescreen: 2D anchors)
        if (interp) {
            uint64_t seen = 0;
            static const bool guided = nwii_guided_interp();
            c.interp_mtx.clear();
            c.interp_mid.clear();
            c.interp_tc_spatial = 0;
            c.tc_mid_mask = 0;
            for (uint32_t t = 0; t < r.num_texgens && t < 8; ++t) {
                const uint32_t tg = r.texgen[t], type = (tg >> 4) & 7, src = (tg >> 7) & 0x1F;
                if (type == 0 && src <= 1) c.interp_tc_spatial |= (uint8_t)(1u << t);
                // guided: a slid texture matrix (TexSlide) - the matrix's halfway value differs from
                // it in the translations alone, which move the coordinate by just that much (then
                // through the second, "dual" matrix's 3x3 part when there is one - the game always
                // has it on, mostly the identity - unless it normalises first)
                const uint32_t base = (uint32_t)r.defTexMtxIdx[t] * 4, rows = (tg >> 1) & 1 ? 3 : 2;
                const uint32_t pt = r.post[t], pb = (pt & 0x3F) * 4;
                if (guided && type == 0 && !(r.dual && ((pt >> 8) & 1 || pb + 12 > 256)) && !r.vat.texMatIdx[t] &&
                    base + 4 * rows <= 256) {
                    const float *m = &r.mtx->pos[base], *h = &r.mtx->posmid[base];
                    bool lin = true, moved = false;
                    for (uint32_t q = 0; q < 4 * rows; ++q)
                        if (q % 4 == 3) moved |= m[q] != h[q];
                        else lin &= m[q] == h[q];
                    if (lin && moved) {
                        if (!c.tc_mid_off) c.tc_mid_off = std::make_shared<GXCommand::TcMidOff>();
                        float d[3];
                        for (uint32_t q = 0; q < 3; ++q) d[q] = q < rows ? h[4 * q + 3] - m[4 * q + 3] : 0.f;
                        if (r.dual) {
                            const float* P = &r.mtx->post[pb];
                            for (uint32_t q = 0; q < 3; ++q) c.tc_mid_off->v[t][q] = P[4 * q] * d[0] + P[4 * q + 1] * d[1] + P[4 * q + 2] * d[2];
                        } else {
                            std::copy(d, d + 3, c.tc_mid_off->v[t]);
                        }
                        c.tc_mid_mask |= (uint8_t)(1u << t);
                    }
                }
            }
            for (size_t k = 0; k < mtx_idx.size(); ++k) {
                const uint32_t mi = mtx_idx[k];
                if (mi >= 64 || (seen >> mi & 1) || mi * 4 + 12 > 256) continue;
                seen |= 1ull << mi;
                const float* m = !r.snap_pos_bank.empty() ? &r.snap_pos_bank[mi * 4]
                               : r.have_snap_mtx ? r.snap_pos_mtx : &r.mtx->pos[mi * 4];
                c.interp_mtx.push_back((float)mi);
                c.interp_mtx.insert(c.interp_mtx.end(), m, m + 12);
                if (guided) c.interp_mid.insert(c.interp_mid.end(), &r.mtx->posmid[mi * 4], &r.mtx->posmid[mi * 4] + 12);
            }
        }
    }
    c.raw.reset(); // decoded: drop the raw copy
}

void FifoParser::SetStreamBase(uint64_t base) { s_stream_base = base; }

// Finish vertices for the GPU in the decode workers (from each draw's parse-time XF state)
// instead of on the render thread. NWII_RENDEREMIT=1 keeps the old draw-time path; the debug
// vertex options NWII_FLATZ and NWII_VTXTRACE need it too.
bool EmitInWorkers() {
    static const bool on = !std::getenv("NWII_RENDEREMIT") && !std::getenv("NWII_FLATZ") &&
                           !std::getenv("NWII_VTXTRACE");
    return on;
}

bool EarlyReleaseOn() {
    // on by default since 2026-10-25 (the game builds its next frame while this one is drawn;
    // kept heavy town views at 30 fps); NWII_SERIALRENDER=1 restores the old order
    static const bool on = std::getenv("NWII_SERIALRENDER") == nullptr;
    return on;
}

const std::shared_ptr<const std::vector<uint8_t>>* FindTextureCopy(uint32_t addr, uint32_t bytes) {
    auto it = s_render_snaps->tex.find(addr);
    return it != s_render_snaps->tex.end() && it->second->size() >= bytes ? &it->second : nullptr;
}
const uint8_t* FindTextureSnap(uint32_t addr, uint32_t bytes) {
    auto it = s_render_snaps->tex.find(addr);
    return it != s_render_snaps->tex.end() && it->second->size() >= bytes ? it->second->data() : nullptr;
}

std::shared_ptr<void> TakeParseSnaps() { return s_parse_snaps; }
void UseRenderSnaps(std::shared_ptr<void> set) {
    if (set) s_render_snaps = std::static_pointer_cast<SnapSet>(set);
}

bool TakeTlutSnap(uint32_t src, uint32_t dst, uint32_t bytes, uint8_t* out) {
    auto it = s_render_snaps->tlut.find(TlutKey(src, dst, bytes));
    if (it == s_render_snaps->tlut.end() || it->second.empty()) return false;
    std::memcpy(out, it->second.front().data(), bytes);
    it->second.pop_front();
    return true;
}

void FifoParser::Parse(std::vector<uint8_t>& fifo, std::vector<GXCommand>& commands) {
    static bool skin_init = (g_skindbg = std::getenv("NWII_SKINDBG") != nullptr, true);
    (void)skin_init;
    if (g_skindbg) skin_report();
    size_t offset = 0;
    s_parse_snaps = std::make_shared<SnapSet>();
    const size_t first_new = s_flush_queue.size();
    nwii::runtime::GX_FlushTakeAll(s_flush_queue);
    TexKeepPrune(s_flush_queue, first_new);
    ParseStream(fifo, offset, commands, 0);
    OverlayAdvance(s_stream_base + offset);

    
    if (offset > 0 && offset <= fifo.size())
        fifo.erase(fifo.begin(), fifo.begin() + offset);
}

static void ParseStream(ByteView fifo, size_t& offset, std::vector<GXCommand>& commands, int depth) {
    const size_t fifo_size = fifo.size();
    while (offset < fifo_size) {
        uint8_t cmd = fifo[offset];
        if (depth == 0 && s_flush_next < s_flush_queue.size()) OverlayAdvance(s_stream_base + offset);

        if (cmd == 0x00) {
            
            offset++;
        } else if (cmd == 0x40) {
            
            if (offset + 9 > fifo_size) break;
            uint32_t dl_addr = Read32(fifo, offset + 1);
            uint32_t dl_size = Read32(fifo, offset + 5);
            // NWII_DLDBG: are we expanding the same lists over and over?
            static const bool dldbg = std::getenv("NWII_DLDBG") != nullptr;
            if (dldbg) {
                static std::map<uint64_t, uint32_t> hits;
                static auto t0 = std::chrono::steady_clock::now();
                hits[((uint64_t)dl_addr << 32) | dl_size]++;
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    std::vector<std::pair<uint32_t, uint64_t>> top;
                    for (auto &kv : hits) top.push_back({kv.second, kv.first});
                    std::sort(top.rbegin(), top.rend());
                    printf("[DLDBG] distinct=%zu top:", hits.size());
                    for (size_t i = 0; i < top.size() && i < 5; i++)
                        printf(" %08X/%uB x%u", (uint32_t)(top[i].second >> 32),
                               (uint32_t)top[i].second, top[i].first);
                    printf("\n");
                    hits.clear();
                }
            }
            ExpandDisplayList(dl_addr, dl_size, commands, depth);
            offset += 9;
        } else if (cmd == 0x78) {
            // Seam RMW marker (not a real GP opcode). Native GX handlers own
            // only some bits of GEN_MODE / CMODE0 / CP 0x30; merging at call
            // time raced this parser and used a base value up to a frame
            // stale, clobbering the other fields (texgen counts, dither bits,
            // texture matrix indices). The merge happens here instead, at the
            // marker's position in the stream, so the base is always current.
            if (offset + 11 > fifo_size) break;
            uint8_t kind = fifo[offset + 1];
            uint8_t reg  = fifo[offset + 2];
            uint32_t mask = Read32(fifo, offset + 3);
            uint32_t val  = Read32(fifo, offset + 7);
            uint32_t merged;
            bool pass;
            if (kind == 0) {
                const uint32_t before = s_parse_bp[reg];
                merged = (before & ~mask) | (val & mask);
                ParseBP(reg, merged);
                pass = !BPSame(reg, merged, before);
            } else {
                merged = (g_state.cp[reg] & ~mask) | (val & mask);
                g_state.cp[reg] = merged;
                ParseCP(reg, merged);
                pass = CPForRenderer(reg);
            }
            if (pass) {
                GXCommand& c = commands.emplace_back();  // (built in place: moving it in was ~10% of the parser)
                c.reg = reg;
                c.type = kind == 0 ? GXCommandType::BPRegister : GXCommandType::CPRegister;
                c.val = merged;
            }
            offset += 11;
        } else if (cmd == 0x48) {
            
            offset++;
        } else if (cmd == 0x20 || cmd == 0x28 || cmd == 0x30 || cmd == 0x38) {
            if (depth > 0) g_prof_dl_loadindx++;
            if (offset + 5 > fifo_size) break;
            uint32_t val = Read32(fifo, offset + 1);
            int array = 12 + (cmd - 0x20) / 8;
            uint32_t index = val >> 16;
            uint32_t xf_addr = val & 0xFFF;
            int num = ((val >> 12) & 0xF) + 1;
            if (nwii::runtime::g_mmu && SkipSameOn()) {
                uint32_t w[16];
                const uint32_t base = g_state.arrayBase[array] + index * g_state.arrayStride[array];
                for (int i = 0; i < num; i++) {
                    const float f = GpuReadF32(base + i * 4);
                    std::memcpy(&w[i], &f, 4);
                }
                if (XFSame(xf_addr, num, nullptr, w)) {
                    offset += 5;
                    continue;
                }
            }
            if (nwii::runtime::g_mmu) {
                GXCommand& c = commands.emplace_back();
                c.type = GXCommandType::XFRegister;
                c.reg = xf_addr;
                c.length = num - 1;
                // LOAD_INDX marker for the DL cache: array/num/index packed so
                // a cache hit can re-read live matrix data.
                c.val = 0x80000000u | ((uint32_t)(array - 12) << 24) |
                        ((uint32_t)num << 16) | (index & 0xFFFF);
                c.payload.resize(num);
                uint32_t base = g_state.arrayBase[array] +
                                index * g_state.arrayStride[array];
                for (int i = 0; i < num; i++)
                    c.payload[i] = GpuReadF32(base + i * 4);
                if (gx_trace()) {
                    static int ln = 0;
                    if (ln++ < 24) {
                        printf("[GXTRACE] LOAD_INDX arr=%d idx=%u xf=0x%03X n=%d base=0x%X stride=%u [",
                               array, index, xf_addr, num, base,
                               g_state.arrayStride[array]);
                        for (int i = 0; i < num && i < 8; i++)
                            printf("%.3f ", c.payload[i]);
                        printf("]\n");
                    }
                }
                if (g_skindbg && xf_addr < 0x100 && (xf_addr % 4) == 0)
                    g_skin_loaded_rows |= (1ull << (xf_addr / 4));
                if (IsMatrixXF(xf_addr))
                    ParseApplyMatrixWrite(xf_addr, c.payload);
            }
            offset += 5;
        } else if (cmd == 0x61) {
            
            if (offset + 5 > fifo_size) break;
            uint8_t reg = fifo[offset + 1];
            uint32_t val = Read24(fifo, offset + 2);
            // BP 0xFE (BPMask) limits the NEXT BP write to the masked bits.
            // NW4R material display lists and several SDK setters (konst and
            // swap selects) depend on it; without it they clobber whole
            // registers (texture enables, TEV orders, konst selects).
            static uint32_t s_bp_mask = 0xFFFFFF;
            if (reg == 0xFE) {
                s_bp_mask = val & 0xFFFFFF;
                offset += 5;
                continue;
            }
            const uint32_t mask = s_bp_mask;
            s_bp_mask = 0xFFFFFF;
            const uint32_t before = s_parse_bp[reg];
            const uint32_t merged = (before & ~mask) | (val & mask);
            ParseBP(reg, merged);
            if (BPSame(reg, merged, before)) {
                offset += 5;
                continue;
            }

            GXCommand& c = commands.emplace_back();
            c.type = GXCommandType::BPRegister;
            c.reg = reg;
            c.val = merged;
            c.raw_val = val;
            c.mask = mask;

            offset += 5;
        } else if (cmd == 0x08) {
            
            if (offset + 6 > fifo_size) break;
            uint8_t reg = fifo[offset + 1];
            uint32_t val = Read32(fifo, offset + 2);
            if (reg == 0xF8) {  // the game's draws: in-between (1) or real (3) (TexSlide)
                TexSlideMark(val);
                offset += 6;
                continue;
            }
            if (reg >= 0xF3 && reg <= 0xF6) {  // a position matrix's halfway value (guided)
                if (reg == 0xF3) s_mid_pending_addr = val, s_mid_pending_n = 0;
                else if (reg == 0xF4) { if (s_mid_pending_n >= 0 && s_mid_pending_n < 12) std::memcpy(&s_mid_pending[s_mid_pending_n++], &val, 4); }
                else ParseMidOffset(reg == 0xF6, val);
                offset += 6;
                continue;
            }
            ParseCP(reg, val);
            if (!CPForRenderer(reg)) {
                offset += 6;
                continue;
            }

            GXCommand& c = commands.emplace_back();
            c.type = GXCommandType::CPRegister;
            c.reg = reg;
            c.val = val;

            offset += 6;
        } else if (cmd == 0x10) {
            
            if (offset + 5 > fifo_size) break;
            uint16_t length = (fifo[offset + 1] << 8) | fifo[offset + 2];
            uint32_t total_size = 5 + ((length + 1) * 4);
            if (offset + total_size > fifo_size) break;
            uint32_t slid[12], slid_mid[12];
            bool is_slid = false, has_mid = false;
            const uint32_t tm_reg = (fifo[offset + 3] << 8) | fifo[offset + 4];
            if (IsTexMtxLoad(tm_reg, length + 1)) {
                for (int i = 0; i <= length; ++i) slid[i] = Read32(fifo, offset + 5 + i * 4);
                is_slid = TexSlide(tm_reg, length + 1, slid, slid_mid, &has_mid);
            }
            // (guided: the slid matrix's halfway value, after the load set the bank's to the matrix)
            auto put_mid = [&] {
                if (!has_mid) return;
                std::memcpy(&g_parse_posmid[tm_reg], slid_mid, 4 * (size_t)(length + 1));
                g_parse_mtx_dirty = true;
            };
            if (is_slid ? XFSame((fifo[offset + 3] << 8) | fifo[offset + 4], length + 1, nullptr, slid)
                        : XFSame((fifo[offset + 3] << 8) | fifo[offset + 4], length + 1, &fifo[offset + 5], nullptr)) {
                ParseMidAfterWrite((fifo[offset + 3] << 8) | fifo[offset + 4], length + 1);  // (its halfway value may differ)
                put_mid();
                offset += total_size;
                continue;
            }

            GXCommand& c = commands.emplace_back();
            c.type = GXCommandType::XFRegister;
            c.length = length;
            c.reg = (fifo[offset + 3] << 8) | fifo[offset + 4];

            if (gx_trace() && c.reg >= 0x1020 && c.reg <= 0x1027) {
                static int xf_print_proj = 0;
                if (xf_print_proj++ < 5)
                    printf("[GXTRACE] XF proj load: len=%d reg=0x%04X\n", length, c.reg);
            }
            if (gx_trace() && c.reg < 0x100) {
                static int xf_print_mtx = 0;
                if (xf_print_mtx++ < 24)
                    printf("[GXTRACE] XF direct mtx: reg=0x%03X len=%d\n", c.reg, length + 1);
            }

            // NWII_XFDBG: is the game actually animating the colour-channel
            // material/ambient registers? (0x100a-0x1011). Runs in the parser
            // so it works headless, where the renderer never runs.
            static const bool xfdbg = std::getenv("NWII_XFDBG") != nullptr;
            if (xfdbg && c.reg >= 0x1009 && c.reg <= 0x1011) {
                static uint32_t last[9] = {0};
                static uint32_t changes[9] = {0};
                static uint64_t writes[9] = {0};
                static auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i <= length; i++) {
                    int r = c.reg + i - 0x1009;
                    if (r < 0 || r > 8) continue;
                    uint32_t v = Read32(fifo, offset + 5 + i * 4);
                    writes[r]++;
                    if (v != last[r]) { changes[r]++; last[r] = v; }
                }
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 1) {
                    t0 = now;
                    printf("[XFDBG] chan/mat regs (reg: writes/changes last):");
                    static const char* nm[9] = {"numchan","amb0","amb1","mat0","mat1",
                                                "cc0","cc1","ac0","ac1"};
                    for (int r = 0; r < 9; r++)
                        printf(" %s:%llu/%u=%08X", nm[r],
                               (unsigned long long)writes[r], changes[r], last[r]);
                    printf("\n");
                }
            }

            // NWII_XFHIST: which XF registers (>= 0x1000) the stream writes.
            static const bool xfhist = std::getenv("NWII_XFHIST") != nullptr;
            if (xfhist && c.reg >= 0x1000 && c.reg < 0x1100) {
                static uint64_t h[256] = {0};
                static auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i <= length && c.reg + i < 0x1100; i++) h[c.reg + i - 0x1000]++;
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 5) {
                    t0 = now;
                    printf("[XFHIST]");
                    for (int r = 0; r < 256; r++) if (h[r]) printf(" %X:%llu", 0x1000 + r, (unsigned long long)h[r]);
                    printf("\n");
                }
            }
            int num_floats = length + 1;
            c.payload.resize(num_floats);
            for (int i = 0; i < num_floats; ++i) {
                uint32_t val = is_slid ? slid[i] : Read32(fifo, offset + 5 + (i * 4));
                std::memcpy(&c.payload[i], &val, 4);
            }

            if (IsMatrixXF(c.reg))
                ParseApplyMatrixWrite(c.reg, c.payload);
            put_mid();
            for (int i = 0; i < num_floats; ++i)
                if (c.reg + i >= 0x1000 && c.reg + i < 0x1100)
                    std::memcpy(&s_parse_xf[c.reg + i - 0x1000], &c.payload[i], 4);


            offset += total_size;
        } else if (cmd >= 0x80 && cmd <= 0xBF) {
            
            if (offset + 3 > fifo_size) break;

            uint16_t vtx_count = (fifo[offset + 1] << 8) | fifo[offset + 2];
            uint8_t vat_idx = cmd & 0x07;

            VATSlot& vat = g_state.vat[vat_idx];

            // Vertex size is constant for a draw (every attribute is either
            // direct with a fixed byte width or a fixed 1/2-byte index), so
            // the payload length is known without touching the vertices.
            // Decode is deferred: frame-skip drops most draws, and decoding
            // only survivors is what keeps parse cost off the drain path.
            size_t vsize = VertexSize(vat);
            size_t need = 3 + (size_t)vtx_count * vsize;
            if (offset + need > fifo_size) break; // incomplete: wait for more

            GXCommand& c = commands.emplace_back();
            c.type = GXCommandType::DrawPrimitive;
            c.prim_type = cmd & 0xF8;
            c.raw = std::make_shared<DrawRaw>();
            c.raw->vat = vat;
            c.raw->defPosMtxIdx = g_state.defPosMtxIdx;
            std::memcpy(c.raw->defTexMtxIdx, g_state.defTexMtxIdx, 8);
            std::memcpy(c.tex_mtx, g_state.defTexMtxIdx, 8);
            // Snapshot this draw's position/normal matrix from the parse-time
            // shadow, unless the draw carries a per-vertex matrix index (then
            // each vertex may use a different matrix — fall back to live).
            if (vat.posMatIdx) {
                // Per-vertex matrix index: freeze the entire bank, because the
                // vertices in this one draw will index different slots and the
                // renderer's live copy is whatever the frame ended up with.
                bool any = false;
                for (int k = 0; k < 256 && !any; ++k) any = g_parse_posmtx[k] != 0.0f;
                if (any) {
                    c.raw->snap_pos_bank.assign(g_parse_posmtx, g_parse_posmtx + 256);
                    c.raw->snap_nrm_bank.assign(g_parse_nrmmtx, g_parse_nrmmtx + 96);
                }
            } else {
                uint32_t pb = (uint32_t)g_state.defPosMtxIdx * 4;
                uint32_t nb = 3u * (g_state.defPosMtxIdx & 31);
                if (pb + 12 <= 256 && nb + 9 <= 96) {
                    const float* pm = &g_parse_posmtx[pb];
                    // Only trust the snapshot if the slot was actually written
                    // (a zero matrix = never loaded in the parse shadow) — else
                    // fall back to the renderer's live matrix.
                    bool nonzero = false;
                    for (int k = 0; k < 12 && !nonzero; ++k) nonzero = pm[k] != 0.0f;
                    if (nonzero) {
                        std::memcpy(c.raw->snap_pos_mtx, pm, 12 * sizeof(float));
                        std::memcpy(c.raw->snap_nrm_mtx, &g_parse_nrmmtx[nb], 9 * sizeof(float));
                        c.raw->have_snap_mtx = true;
                    }
                }
            }
            if (g_skindbg) {
                g_skin_draws_total++;
                if (vat.posMatIdx) g_skin_draws_pmidx++;
                if (g_state.defPosMtxIdx != 0) g_skin_defnz++;
                if (c.raw->have_snap_mtx) g_skin_snapped++;
            }
            // Normals only matter when a colour channel is lit (XF 0x100e/0x100f
            // bit1); decoding them otherwise is pure cost.
            c.raw->need_normal = ((s_parse_xf[0x00E] >> 1) & 1) ||
                                 ((s_parse_xf[0x00F] >> 1) & 1);
            {
                static std::shared_ptr<DrawRaw::XFMatrices> snap;
                if (g_parse_mtx_dirty || !snap) {
                    snap = std::make_shared<DrawRaw::XFMatrices>();
                    std::memcpy(snap->pos, g_parse_posmtx, sizeof snap->pos);
                    std::memcpy(snap->nrm, g_parse_nrmmtx, sizeof snap->nrm);
                    static std::shared_ptr<const DrawRaw::PostBank> post;
                    if (!post || std::memcmp(post->post, g_parse_postmtx, sizeof post->post) != 0) {
                        auto now = std::make_shared<DrawRaw::PostBank>();
                        std::memcpy(now->post, g_parse_postmtx, sizeof now->post);
                        post = std::move(now);
                    }
                    snap->post_bank = post, snap->post = post->post;
                    snap->posmid = snap->pos;
                    if (std::memcmp(g_parse_posmid, g_parse_posmtx, sizeof g_parse_posmid) != 0) {
                        snap->mid_bank.reset(new float[256]);
                        std::memcpy(snap->mid_bank.get(), g_parse_posmid, sizeof g_parse_posmid);
                        snap->posmid = snap->mid_bank.get();
                    }
                    g_parse_mtx_dirty = false;
                }
                c.raw->mtx = snap;
                c.raw->num_texgens = s_parse_xf[0x3F] & 0xF;
                c.raw->dual = s_parse_xf[0x12] & 1;
                c.raw->persp = s_parse_xf[0x26] == 0;
                for (int t = 0; t < 8; t++) {
                    c.raw->texgen[t] = s_parse_xf[0x40 + t];
                    c.raw->post[t] = s_parse_xf[0x50 + t];
                }
            }
            std::memcpy(c.raw->arrayBase, g_state.arrayBase, sizeof(c.raw->arrayBase));
            std::memcpy(c.raw->arrayStride, g_state.arrayStride, sizeof(c.raw->arrayStride));
            // (only the arrays this draw reads through an index: arrays 0 position, 1 normal,
            // 2-3 colours, 4-11 texture coordinates - looking up all twelve was ~10% of the parser)
            if (!s_overlay.empty()) {
                auto indexed = [](VtxAttrMask m) { return m == VtxAttrMask::Index8 || m == VtxAttrMask::Index16; };
                for (int a = 0; a < 12; a++) {
                    const VtxAttrMask m = a == 0 ? vat.posMask : a == 1 ? vat.nrmMask : a < 4 ? vat.clrMask[a - 2] : vat.texMask[a - 4];
                    if (g_state.arrayBase[a] && indexed(m)) c.raw->chunks[a] = OverlayFindArray(a, g_state.arrayBase[a]);
                }
            }
            if (!s_mid_overlay.empty() && g_state.arrayBase[0] &&
                (vat.posMask == VtxAttrMask::Index8 || vat.posMask == VtxAttrMask::Index16))
                c.raw->mid_pos = MidOverlayFind(g_state.arrayBase[0]);
            c.raw->count = vtx_count;
            if (s_list_stays && vtx_count * vsize > 192) c.raw->bytes.share(fifo.begin() + offset + 3, vtx_count * vsize);
            else c.raw->bytes.copy(fifo.begin() + offset + 3, vtx_count * vsize);
            static const bool vatdbg = std::getenv("NWII_VATDBG") != nullptr;
            if (vatdbg) {
                // Compact VAT signature: does the computed vsize land the next
                // byte on a plausible opcode? If not, vsize is wrong.
                uint8_t nb = (offset + need < fifo_size) ? fifo[offset + need] : 0;
                bool good = (nb==0||nb==0x08||nb==0x10||nb==0x61||nb==0x40||nb==0x48||
                             (nb>=0x20&&nb<=0x38)||(nb>=0x80&&nb<=0xBF));
                uint32_t sig = (vat.posMatIdx?1:0) | ((uint32_t)vat.posType<<1) |
                    ((uint32_t)vat.posElements<<4) | ((uint32_t)vat.nrmMask<<5) |
                    ((uint32_t)vat.nrmType<<7) | ((uint32_t)vat.nrmElements<<10) |
                    ((uint32_t)vat.clrMask[0]<<11) | ((uint32_t)vat.clrType[0]<<13) |
                    ((uint32_t)vat.texMask[0]<<16) | ((uint32_t)vat.texType[0]<<18);
                static std::map<uint32_t,std::pair<uint64_t,uint64_t>> sigs; // sig->(count,badnext)
                auto& e = sigs[sig]; e.first++;
                if(!good){ e.second++;
                    // scan forward for the next plausible opcode to learn the
                    // TRUE payload size, vs our computed 'need'.
                    size_t scan=offset+3;
                    while(scan<fifo_size && scan<offset+3+(size_t)vtx_count*64){
                        uint8_t b=fifo[scan];
                        if(b==0||b==0x08||b==0x10||b==0x61||b==0x40||b==0x48||
                           (b>=0x20&&b<=0x38)||(b>=0x80&&b<=0xBF)) break;
                        scan++;
                    }
                    size_t actual_payload=scan-(offset+3);
                    static int shown=0;
                    if(shown++<30 && vtx_count>0)
                        printf("[SZERR] vtx_count=%u our_vsize=%zu our_need=%zu actual_payload=%zu actual_per_vtx=%.2f nextbyte=0x%02X\n",
                            vtx_count, VertexSize(vat), need-3, actual_payload,
                            (double)actual_payload/vtx_count, scan<fifo_size?fifo[scan]:0);
                }
                static auto t0=std::chrono::steady_clock::now();
                auto now=std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now-t0).count()>=2){
                    t0=now;
                    printf("[VAT] sig(posMI,posT,posE,nrmM,nrmT,nrmE,clrM,clrT,texM,texT)=count/badnext vsize:\n");
                    for(auto&kv:sigs){uint32_t g=kv.first;
                        printf("  (%d,%d,%d,%d,%d,%d,%d,%d,%d,%d)=%llu/%llu sz=%zu\n",
                        g&1,(g>>1)&7,(g>>4)&1,(g>>5)&3,(g>>7)&7,(g>>10)&1,(g>>11)&3,(g>>13)&7,(g>>16)&3,(g>>18)&7,
                        (unsigned long long)kv.second.first,(unsigned long long)kv.second.second,VertexSize(vat));}
                    sigs.clear();
                }
            }
            g_prof_draws++;
            g_prof_draw_bytes += need;

            offset += need;
        } else {
            g_prof_unknown++;
            // NWII_DESYNC: histogram the byte the parser can't recognise, plus
            // the 3 bytes before it (where the previous command over/under-ran).
            static const bool desync = std::getenv("NWII_DESYNC") != nullptr;
            if (desync) {
                static uint64_t hist[256] = {0};
                static auto t0 = std::chrono::steady_clock::now();
                hist[fifo[offset]]++;
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::seconds>(now - t0).count() >= 2) {
                    t0 = now;
                    printf("[DESYNC] top unknown opcodes:");
                    for (int pass = 0; pass < 6; pass++) {
                        int bi = 0; uint64_t bv = 0;
                        for (int i = 0; i < 256; i++) if (hist[i] > bv) { bv = hist[i]; bi = i; }
                        if (!bv) break;
                        printf(" 0x%02X:%llu", bi, (unsigned long long)bv);
                        hist[bi] = 0;
                    }
                    printf("\n");
                    for (int i = 0; i < 256; i++) hist[i] = 0;
                }
            }
            offset++;
        }
    }
}

} 
