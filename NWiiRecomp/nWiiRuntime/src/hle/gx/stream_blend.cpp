// In-between pictures made from two the game drew.
//
// At 120 pictures a second and more, the game drew its scene three to five times a tick only to
// move things a little further each time (hle/ap_gameinterp.cpp) - ~7 ms of the game thread each,
// spread over all of its drawing code. But a tick's pictures are the same ~100,000 commands with
// the same data, but for some thousand matrices, colours and vertices, and those lie on a line
// between the first in-between picture and the real one. So the game draws those two, and the
// others are the first one's commands with those values moved along.
//
// The two streams are walked side by side. A command is the same in both, or it is one whose
// values may differ (matrices, lights and projections, TEV and channel colours, vertices written
// inline), or it's there in one alone: then the walk looks ahead for where they agree again.
// Everything else - state, textures, display lists - must agree exactly, so a value is only ever
// blended with its own counterpart. What only the first picture has stays as it is there.
// TEV colour writes are apart: the game leaves one out when the register has the value already, so
// two pictures differ in which are there (smoke: a colour per puff). They never decide what lines
// up - they did, and a plume's puffs, all the same commands, were each paired with the next one's.
#include "runtime/gx/stream_blend.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace nwii::runtime::gx {
namespace {

uint32_t Rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
void Wr32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }
float RdF(const uint8_t* p) { const uint32_t v = Rd32(p); float f; std::memcpy(&f, &v, 4); return f; }
void WrF(uint8_t* p, float f) { uint32_t v; std::memcpy(&v, &f, 4); Wr32(p, v); }

// a word that reads as an ordinary float (or zero)
bool FloatLike(uint32_t v) {
    const uint32_t e = (v >> 23) & 0xFF;
    return (v & 0x7FFFFFFF) == 0 || (e > 127 - 40 && e < 127 + 24);
}

// Vertex formats, from the CP writes in the stream
struct Formats {
    uint32_t lo = 0, hi = 0, a[8] = {}, b[8] = {}, c[8] = {};
    void Write(uint8_t reg, uint32_t v) {
        switch (reg & 0xF0) {
        case 0x50: lo = v; break;
        case 0x60: hi = v; break;
        case 0x70: a[reg & 7] = v; break;
        case 0x80: b[reg & 7] = v; break;
        case 0x90: c[reg & 7] = v; break;
        }
    }
};
struct Part { uint16_t at; uint8_t n; int8_t kind; };  // kind: a component format (0 u8 .. 4 f32), 5 a colour's bytes, -1 must agree
struct Layout { uint32_t size = 0; std::vector<Part> parts; };

void VertexLayout(const Formats& f, unsigned v, Layout& out) {
    static constexpr uint8_t csize[8] = {1, 1, 2, 2, 4, 4, 4, 4}, colsize[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    out.parts.clear();
    uint32_t at = 0;
    auto put = [&](uint32_t n, uint32_t size, int kind) {
        if (n) out.parts.push_back({(uint16_t)at, (uint8_t)n, (int8_t)kind}), at += n * size;
    };
    const uint32_t A = f.a[v], B = f.b[v], C = f.c[v];
    put((uint32_t)__builtin_popcount(f.lo & 0x1FF), 1, -1);  // matrix indices
    auto comp = [&](uint32_t type, uint32_t n, uint32_t fmt) {
        if (type == 1) put(n, csize[fmt], (int)std::min(fmt, 4u));
        else if (type) put(type - 1, 1, -1);
    };
    comp((f.lo >> 9) & 3, 2 + (A & 1), (A >> 1) & 7);
    {
        const uint32_t type = (f.lo >> 11) & 3, nbt = (A >> 9) & 1;
        if (type == 1) put(nbt ? 9 : 3, csize[(A >> 10) & 7], (int)std::min((A >> 10) & 7, 4u));
        else if (type) put((type - 1) * (nbt && A >> 31 ? 3 : 1), 1, -1);
    }
    for (const auto& [t, s] : {std::pair<int, int>{13, 14}, {15, 18}}) {
        const uint32_t type = (f.lo >> t) & 3, fmt = (A >> s) & 7;
        if (type == 1) put(colsize[fmt], 1, fmt == 1 || fmt == 2 || fmt == 5 ? 5 : -1);
        else if (type) put(type - 1, 1, -1);
    }
    const uint32_t tex[8] = {A >> 21, B, B >> 9, B >> 18, B >> 27, C >> 5, C >> 14, C >> 23};
    for (int i = 0; i < 8; ++i) comp((f.hi >> (2 * i)) & 3, 1 + (tex[i] & 1), (tex[i] >> 1) & 7);
    out.size = at;
}

// A stream being read
struct Cursor {
    const uint8_t* p;
    size_t n, at = 0;
    Formats f;
    // The command at `at`: its length (0: the end, or not a command) and what it must agree in
    // to be the same command as another. Skips no-ops; formats are kept as they're passed.
    uint32_t len = 0;
    bool bad = false;
    bool Look() {
        while (at < n && p[at] == 0) ++at;
        len = 0;
        if (at >= n) return false;
        const uint8_t c = p[at];
        const size_t left = n - at;
        size_t l = 0;
        if (c == 0x61 || c == 0x20 || c == 0x28 || c == 0x30 || c == 0x38) l = 5;
        else if (c == 0x08) l = 6;
        else if (c == 0x10) l = left >= 5 ? 5 + 4 * ((size_t)(p[at + 2] & 15) + 1) : 6;
        else if (c == 0x40) l = 9;
        else if (c == 0x44 || c == 0x48) l = 1;
        else if (c >= 0x80 && c < 0xC0) {
            if (left >= 3) l = 3 + (size_t)(p[at + 1] << 8 | p[at + 2]) * Vertex(c & 7).size;
            else l = 3;
        }
        if (!l || l > left) { bad = true; return false; }
        len = (uint32_t)l;
        return true;
    }
    void Next() {
        if (p[at] == 0x08) f.Write(p[at + 1], Rd32(p + at + 2)), have &= FormatWrite(p[at + 1]) ? 0 : 0xFF;
        at += len;
    }
    const Layout& Vertex(unsigned v) {
        if (!(have & 1u << v)) VertexLayout(f, v, lay[v]), have |= 1u << v;
        return lay[v];
    }
    static bool FormatWrite(uint8_t reg) { return reg >= 0x50 && reg < 0xA0; }
    std::array<Layout, 8> lay;
    uint32_t have = 0;
};

// The port's own marks (hle/ap_gameinterp.cpp), not part of the comparison: the camera correction,
// the draw's mark and the picture's time
bool OwnMark(const uint8_t* p) { return p[0] == 0x08 && (p[1] == 0xF1 || p[1] == 0xF2 || p[1] == 0xF8 || p[1] == 0xFA); }

// XF words whose values may differ: 1 floats, 2 a colour (bytes), 0 must agree
int XfKind(uint32_t reg) {
    if (reg < 0x600) return 1;
    if (reg < 0x680) return (reg & 15) == 3 ? 2 : (reg & 15) < 3 ? 0 : 1;
    if (reg >= 0x100A && reg <= 0x100D) return 2;
    if (reg >= 0x101A && reg <= 0x1025) return 1;
    return 0;
}
// A widescreen tag (CP 0xF0, hle/ap_widescreen.cpp) of a piece narrowed about its own place in the
// world - a nameplate, its name: kind 1, not "still" - whose low 16 bits, that place, move with it.
// (It had to agree: the place stayed the first picture's, so across the screen a plate went only
// 3/4 of its way in the in-between pictures and jumped the rest at each tick. Up and down, nothing
// is narrowed.)
bool PlaceTag(const uint8_t* p) { return p[0] == 0x08 && p[1] == 0xF0 && (p[2] & 0xBF) == 1; }
bool TevColour(uint8_t reg) { return reg >= 0xE0 && reg <= 0xE7; }

// Is y the same command as x, but for values that may differ?
bool Same(const Cursor& x, const Cursor& y) {
    const uint8_t *a = x.p + x.at, *b = y.p + y.at;
    if (a[0] != b[0] || x.len != y.len) return false;
    switch (a[0]) {
    case 0x10: {
        if (std::memcmp(a, b, 5)) return false;
        const uint32_t reg = a[3] << 8 | a[4], n = (x.len - 5) / 4;
        for (uint32_t i = 0; i < n; ++i)
            if (!XfKind(reg + i) && std::memcmp(a + 5 + 4 * i, b + 5 + 4 * i, 4)) return false;
        return true;
    }
    case 0x61:
        // (bit 23: a constant colour or a register one)
        return TevColour(a[1]) ? a[1] == b[1] && !((a[2] ^ b[2]) & 0x80) : !std::memcmp(a, b, 5);
    case 0x08:
        return !std::memcmp(a, b, PlaceTag(a) ? 4 : x.len);
    default:
        return a[0] >= 0x80 ? !std::memcmp(a, b, 3) : !std::memcmp(a, b, x.len);
    }
}

int Tev11(uint32_t v) { return (int)((v & 0x7FF) ^ 0x400) - 0x400; }

}  // namespace

// The walk along both streams: each(x, y) for a pair of the same command whose bytes differ
struct BlendWalk {
    using B = StreamBlend;
    Cursor x, y;
    size_t commands = 0, resyncs = 0, only_x = 0, only_y = 0, looked = 0;
    std::string why;
    // colour writes in x alone, each with where y last wrote that register (its value there by then)
    std::vector<std::pair<uint32_t, uint32_t>> lone;
    uint32_t y_wrote[16] = {};  // (+ 1; 0: not known)

    static bool Colour(const Cursor& c) { return c.p[c.at] == 0x61 && TevColour(c.p[c.at + 1]); }
    static int ColourSlot(const Cursor& c) { return (c.p[c.at + 1] & 7) | (c.p[c.at + 2] >> 7) << 3; }
    void NextY() {
        if (Colour(y)) y_wrote[ColourSlot(y)] = (uint32_t)y.at + 1;
        else if (y.p[y.at] == 0x40) std::fill(std::begin(y_wrote), std::end(y_wrote), 0);  // (a display list may write them)
        y.Next();
    }

    BlendWalk(const StreamTap& a, const StreamTap& b)
        : x{a.bytes.data(), a.bytes.size()}, y{b.bytes.data(), b.bytes.size()} {}

    template <class Pair, class Own> bool Run(Pair pair, Own own) {
        for (;;) {
            bool hx, hy;
            while ((hx = x.Look()) && OwnMark(x.p + x.at)) own(x), x.Next();
            while ((hy = y.Look()) && OwnMark(y.p + y.at)) y.Next();
            if (x.bad || y.bad) return why = "not a command at " + std::to_string(x.bad ? x.at : y.at), false;
            if (!hx || !hy) {
                for (; hx; hx = x.Look()) { if (OwnMark(x.p + x.at)) own(x); else ++only_x; x.Next(); }
                if (x.bad) return why = "not a command", false;
                return true;
            }
            const bool draw = x.p[x.at] >= 0x80;
            if (x.len == y.len && !std::memcmp(x.p + x.at, y.p + y.at, x.len)) {
            } else if (Same(x, y)) {
                if (!draw || x.Vertex(x.p[x.at] & 7).size == y.Vertex(y.p[y.at] & 7).size) pair(x, y);
            } else if (const bool cx = Colour(x), cy = Colour(y); cx || cy) {
                // (both, but not the same register: the lower one comes first in the game's order)
                if (cx && (!cy || ColourSlot(x) <= ColourSlot(y))) {
                    if (const uint32_t at = y_wrote[ColourSlot(x)]) lone.push_back({(uint32_t)x.at, at - 1});
                    x.Next();
                } else {
                    NextY();
                }
                continue;
            } else {
                if (!Resync(own)) return false;
                continue;
            }
            ++commands;
            x.Next(), NextY();
        }
    }

    // The nearest place ahead where the two agree for kRun commands
    template <class Own> bool Resync(Own own) {
        constexpr size_t kRun = 16;
        ++resyncs;
        for (size_t span : {96, 768, 4096}) {
            std::vector<Cursor> &vx = ahead_[0], &vy = ahead_[1];
            Ahead(x, span + kRun, vx), Ahead(y, span + kRun, vy);
            if ((looked += span * span) > 80000000) break;
            for (size_t d = 1; d < 2 * span; ++d)
                for (size_t i = d >= span ? d - span + 1 : 0; i <= d && i < span; ++i) {
                    const size_t j = d - i;
                    if (i >= vx.size() || j >= vy.size()) continue;
                    size_t k = 0;
                    while (k < kRun && i + k < vx.size() && j + k < vy.size() && Same(vx[i + k], vy[j + k])) ++k;
                    // (or up to the end of both)
                    if (k < kRun && !(k && i + k == vx.size() && j + k == vy.size() && vx.size() < span + kRun && vy.size() < span + kRun)) continue;
                    only_x += i, only_y += j;
                    while (x.Look() && x.at < vx[i].at) { if (OwnMark(x.p + x.at)) own(x); x.Next(); }
                    while (y.Look() && y.at < vy[j].at) NextY();
                    return true;
                }
        }
        return why = "nothing alike after " + std::to_string(commands) + " commands", false;
    }
    static void Ahead(const Cursor& from, size_t n, std::vector<Cursor>& out) {
        out.clear();
        Cursor c = from;
        while (out.size() < n && c.Look()) {
            if (!OwnMark(c.p + c.at) && !Colour(c)) {
                Cursor k{c.p, c.n};
                k.at = c.at, k.len = c.len;
                out.push_back(std::move(k));
            }
            c.Next();
        }
    }
    std::vector<Cursor> ahead_[2];

    // The values that differ in a pair of commands: put(a, r, n, kind)
    template <class Put> static void Values(Cursor& x, Cursor& y, Put put) {
        const uint8_t *a = x.p + x.at, *b = y.p + y.at;
        const uint32_t oa = (uint32_t)x.at, ob = (uint32_t)y.at;
        if (a[0] == 0x10) {
            const uint32_t reg = a[3] << 8 | a[4], n = (x.len - 5) / 4;
            for (uint32_t i = 0; i < n;) {
                const int k = XfKind(reg + i);
                uint32_t e = i + 1;
                while (e < n && XfKind(reg + e) == k) ++e;
                if (k && std::memcmp(a + 5 + 4 * i, b + 5 + 4 * i, 4 * (e - i)))
                    put(oa + 5 + 4 * i, ob + 5 + 4 * i, k == 1 ? e - i : 4 * (e - i), k == 1 ? B::F32 : B::U8);
                i = e;
            }
        } else if (a[0] == 0x61) {
            put(oa + 2, ob + 2, 1, B::Tev);
        } else if (a[0] == 0x08) {
            put(oa + 4, ob + 4, 1, B::S16);  // (a PlaceTag's place)
        } else if (a[0] >= 0x80) {
            const Layout& l = x.Vertex(a[0] & 7);
            const uint32_t count = a[1] << 8 | a[2];
            for (const Part& p : l.parts)
                if (p.kind < 0)  // (indices, packed colours: the same vertices only if these agree)
                    for (uint32_t v = 0; v < count; ++v)
                        if (std::memcmp(a + 3 + v * l.size + p.at, b + 3 + v * l.size + p.at, p.n)) return;
            static constexpr B::Kind kinds[6] = {B::U8, B::S8, B::U16, B::S16, B::F32, B::U8};
            static constexpr uint8_t size[6] = {1, 1, 2, 2, 4, 1};
            for (uint32_t v = 0; v < count; ++v) {
                const uint32_t at = 3 + v * l.size;
                if (!std::memcmp(a + at, b + at, l.size)) continue;
                for (const Part& p : l.parts)
                    if (p.kind >= 0 && std::memcmp(a + at + p.at, b + at + p.at, (size_t)p.n * size[p.kind]))
                        put(oa + at + p.at, ob + at + p.at, p.n, kinds[p.kind]);
            }
        }
    }
};

bool StreamBlend::Prepare(const StreamTap& a, const StreamTap& r) {
    a_ = &a, r_ = &r;
    list_.clear(), flush_.clear(), why.clear();
    BlendWalk w(a, r);
    int corr = 0;
    size_t drawn_from = 0, drawn_to = ~(size_t)0;  // the marks around the first picture's draw
    const bool ok = w.Run(
        [&](Cursor& x, Cursor& y) {
            BlendWalk::Values(x, y, [&](uint32_t pa, uint32_t pr, uint32_t n, Kind k) { list_.push_back({pa, pr, (uint16_t)n, k}); });
        },
        [&](Cursor& x) {
            const uint8_t reg = x.p[x.at + 1];
            const uint32_t at = (uint32_t)x.at + 2, v = Rd32(x.p + at);
            if (reg == 0xF1) corr = 0;
            // the camera's correction: the real picture has none (the identity)
            else if (reg == 0xF2) list_.push_back({at, 0, (uint16_t)(corr++ % 12), Corr});
            else if (reg == 0xF8 && ((v & 15) == 1 || (v & 15) == 2)) list_.push_back({at, 0, 1, Mark}), drawn_from = at;
            else if (reg == 0xF8) drawn_to = std::min(drawn_to, (size_t)at);
            else if (reg == 0xFA) list_.push_back({at, 0, 1, Stamp});
        });
    for (const auto& [pa, pr] : w.lone) list_.push_back({pa + 2, pr + 2, 1, Tev});
    commands = w.commands, resyncs = w.resyncs, only_a = w.only_x, only_r = w.only_y;
    if (!ok) return why = w.why, false;
    // (mostly different: not two pictures of one scene)
    if (only_a + only_r > 2000 + commands / 10) return why = "too different", false;
    // the draw-done and token commands are the first picture's alone: the game waits for each once
    {
        uint32_t size = 0;
        Cursor c{a.bytes.data(), a.bytes.size()};
        for (; c.Look(); c.Next()) {
            const uint8_t* p = c.p + c.at;
            // The camera's shot is copied out in this picture (renderer_gl.cpp PhotoCopy: 320 x 224,
            // RGBA8, not halved, not to the screen): each picture made from it would take the photo
            // again (five files, all but one black, and a pause for each), so none are
            if (p[0] == 0x61 && p[1] == 0x4A) size = Rd32(p + 1) & 0xFFFFF;
            else if (p[0] == 0x61 && p[1] == 0x52 && size == (223u << 10 | 319u)) {
                const uint32_t v = Rd32(p + 1), f = (v >> 3) & 15;
                if (!(v & 0x4200) && (f >> 1 | (f & 1) << 3) == 6) return why = "the camera's photo", false;
            }
            if (p[0] == 0x61 && (p[1] == 0x45 || p[1] == 0x47 || p[1] == 0x48)) list_.push_back({(uint32_t)c.at, 0, 5, Drop});
        }
    }
    patches = list_.size();
    // Vertices the game works out itself (skinned shapes): flushed with their in-between values,
    // then - the draw done - with the real ones again
    for (size_t i = 0; i < a.flushes.size(); ++i) {
        const FlushChunk& c = *a.flushes[i].chunk;
        if (c.data.empty() || a.flushes[i].pos >= drawn_from) continue;
        const FlushChunk* to = nullptr;
        for (size_t j = i + 1; j < a.flushes.size(); ++j)
            if (const FlushChunk& d = *a.flushes[j].chunk; a.flushes[j].pos + 8 > drawn_to && d.addr == c.addr && d.len == c.len && d.data.size() == c.data.size()) to = &d;
        if (to && to->data != c.data) flush_.push_back({(uint32_t)i, to});
    }
    return true;
}

namespace {
void BlendFloats(uint8_t* o, const uint8_t* b, size_t n, float t) {
    for (size_t i = 0; i < n; ++i, o += 4, b += 4) {
        const uint32_t va = Rd32(o), vb = Rd32(b);
        if (va == vb || !FloatLike(va) || !FloatLike(vb)) continue;
        const float x = RdF(o);
        WrF(o, x + t * (RdF(b) - x));
    }
}
}  // namespace

void StreamBlend::Make(float t, float alpha, uint32_t stamp, StreamTap& out) const {
    out.bytes.assign(a_->bytes.begin(), a_->bytes.end());
    uint8_t* const o = out.bytes.data();
    const uint8_t* const r = r_->bytes.data();
    auto mix = [t](int a, int b) { return a + (int)std::lround(t * (float)(b - a)); };
    for (const Patch& p : list_) {
        uint8_t* d = o + p.a;
        const uint8_t* s = r + p.r;
        switch (p.kind) {
        case F32: BlendFloats(d, s, p.n, t); break;
        case S16:
        case U16:
            for (int i = 0; i < p.n; ++i, d += 2, s += 2) {
                const int a = d[0] << 8 | d[1], b = s[0] << 8 | s[1];
                const int v = p.kind == S16 ? mix((int16_t)a, (int16_t)b) : mix(a, b);
                d[0] = (uint8_t)(v >> 8), d[1] = (uint8_t)v;
            }
            break;
        case S8: for (int i = 0; i < p.n; ++i) d[i] = (uint8_t)mix((int8_t)d[i], (int8_t)s[i]); break;
        case U8: for (int i = 0; i < p.n; ++i) d[i] = (uint8_t)mix(d[i], s[i]); break;
        case Tev: {
            const uint32_t a = d[0] << 16 | d[1] << 8 | d[2], b = s[0] << 16 | s[1] << 8 | s[2];
            const uint32_t v = (a & 0x800800) | ((uint32_t)mix(Tev11(a), Tev11(b)) & 0x7FF) |
                               ((uint32_t)mix(Tev11(a >> 12), Tev11(b >> 12)) & 0x7FF) << 12;
            d[0] = (uint8_t)(v >> 16), d[1] = (uint8_t)(v >> 8), d[2] = (uint8_t)v;
            break;
        }
        case Corr: {
            const float a = RdF(d), id = p.n % 5 == 0 ? 1.f : 0.f;
            WrF(d, a + t * (id - a));
            break;
        }
        case Mark: Wr32(d, 2u | (uint32_t)std::lround(alpha * 1024) << 4); break;
        case Stamp: Wr32(d, stamp); break;
        case Drop: std::memset(d, 0, p.n); break;
        }
    }
    out.flushes = a_->flushes;
    for (const FlushPatch& f : flush_) {
        auto c = std::make_shared<FlushChunk>(*out.flushes[f.i].chunk);
        BlendFloats(c->data.data(), f.to->data.data(), c->data.size() / 4, t);
        out.flushes[f.i].chunk = std::move(c);
    }
}

std::string StreamBlend::Compare(const StreamTap& xs, const StreamTap& ys) {
    double sum[10] = {}, top[10] = {};
    size_t n[10] = {}, top_at[10] = {};
    BlendWalk w(xs, ys);
    const uint8_t *a = xs.bytes.data(), *b = ys.bytes.data();
    const bool ok = w.Run(
        [&](Cursor& x, Cursor& y) {
            const bool draw = x.p[x.at] >= 0x80;
            BlendWalk::Values(x, y, [&](uint32_t pa, uint32_t pb, uint32_t c, Kind k) {
                const int slot = draw ? 5 + std::min((int)k, 4) : (int)k == Tev ? 1 : (int)k == U8 ? 2 : 0;
                double e = 0;
                for (uint32_t i = 0; i < c; ++i) {
                    double d;
                    if (k == F32) d = RdF(a + pa + 4 * i) - RdF(b + pb + 4 * i);
                    else if (k == S16 || k == U16) d = (int16_t)(a[pa + 2 * i] << 8 | a[pa + 2 * i + 1]) - (int16_t)(b[pb + 2 * i] << 8 | b[pb + 2 * i + 1]);
                    else if (k == Tev) d = Tev11((a[pa] << 16 | a[pa + 1] << 8 | a[pa + 2])) - Tev11((b[pb] << 16 | b[pb + 1] << 8 | b[pb + 2]));
                    else d = a[pa + i] - b[pb + i];
                    e = std::max(e, std::fabs(d));
                }
                ++n[slot], sum[slot] += e;
                if (e > top[slot]) top[slot] = e, top_at[slot] = pa;
            });
        },
        [](Cursor&) {});
    static const char* const name[10] = {"matrices", "tev", "colours", "", "", "vertex f32", "vertex s16", "vertex u16", "vertex s8", "vertex u8"};
    std::string s = ok ? "" : "(" + w.why + ") ";
    char t[160];
    for (int i = 0; i < 10; ++i)
        if (n[i]) std::snprintf(t, sizeof t, "%s %zu mean %.4f max %.3f @%zu; ", name[i], n[i], sum[i] / (double)n[i], top[i], top_at[i]), s += t;
    size_t fl = 0, fd = 0;
    double fm = 0;
    for (size_t i = 0; i < std::min(xs.flushes.size(), ys.flushes.size()); ++i) {
        const auto &c = *xs.flushes[i].chunk, &d = *ys.flushes[i].chunk;
        if (c.addr != d.addr || c.data.size() != d.data.size()) { ++fd; continue; }
        if (c.data == d.data) continue;
        ++fl;
        for (size_t k = 0; k + 4 <= c.data.size(); k += 4)
            if (FloatLike(Rd32(&c.data[k])) && FloatLike(Rd32(&d.data[k]))) fm = std::max(fm, (double)std::fabs(RdF(&c.data[k]) - RdF(&d.data[k])));
    }
    std::snprintf(t, sizeof t, "flushes %zu/%zu: %zu differ (max %.3f), %zu not paired; %zu+%zu commands alone", xs.flushes.size(), ys.flushes.size(), fl, fm, fd, w.only_x, w.only_y);
    return s + t;
}

}  // namespace nwii::runtime::gx
