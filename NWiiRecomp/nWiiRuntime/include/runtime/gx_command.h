#pragma once
#include <cstdint>
#include <vector>
#include <algorithm>
#include <memory>

namespace nwii::runtime::gx {

enum class GXCommandType {
    BPRegister,
    CPRegister,
    XFRegister,
    DrawPrimitive
};

struct VertexData {
    // Zeroed: texgen can read an input this vertex format lacks (a texgen
    // sourced from a missing texcoord or the normal); uninitialised stack
    // values there made render-to-texture layers flash black or shift in some
    // runs and not others (2026-10-22, the Load menu).
    float pos[3] = {};
    float norm[3] = {};
    float color[4] = {};
    float tex[8][2] = {};
    // Object-space position/normal (before the position matrix): texgen input.
    float opos[3] = {0, 0, 0};
    float onrm[3] = {0, 0, 1};
    float color1[4] = {1, 1, 1, 1};

    bool has_pos = false;
    bool has_norm = false;
    // Position/normal already transformed to view space at decode time (using
    // the per-draw matrix snapshot); the renderer must not transform again.
    bool pre_xf = false;
    bool has_color = false;
    bool has_color1 = false;
    bool has_tex[8] = {false};

    uint8_t posMtxIdx = 0;
    uint8_t texMtxIdx[8] = {0};
};

// Deferred draw payload: raw vertex bytes plus the parse-time state needed to
// decode them later. Most draws are frame-skipped and never decoded, so the
// parser only snapshots; FifoParser::DecodeDraw() decodes survivors.
struct DrawRaw;

// A vertex as uploaded to the GPU (runtime/gx/vertex_emit.h makes them).
struct GPUVertex {
    float x, y, z;
    float r, g, b, a;
    float nx, ny, nz;
    float tc[8][3];  // generated texture coordinates (s, t, q)
    uint32_t mi;     // position matrix index the vertex used (frame interpolation)
};

// An XF write's values: up to 16 inline (matrices, lights), more on the heap. A vector per XF
// write was ~15% of the parser's time in Harmonica Town (allocation and freeing).
class XFPayload {
public:
    XFPayload() = default;
    XFPayload(const XFPayload& o) { assign(o.data(), o.size()); }
    XFPayload& operator=(const XFPayload& o) { if (this != &o) assign(o.data(), o.size()); return *this; }
    XFPayload(XFPayload&& o) noexcept { take(o); }
    XFPayload& operator=(XFPayload&& o) noexcept { if (this != &o) take(o); return *this; }
    void resize(size_t n) {
        n_ = (uint32_t)n;
        if (n > kInline) heap_.resize(n); else heap_.clear();
    }
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    float* data() { return n_ > kInline ? heap_.data() : inl_; }
    const float* data() const { return n_ > kInline ? heap_.data() : inl_; }
    float& operator[](size_t i) { return data()[i]; }
    const float& operator[](size_t i) const { return data()[i]; }
    float* begin() { return data(); }
    float* end() { return data() + n_; }
    const float* begin() const { return data(); }
    const float* end() const { return data() + n_; }
private:
    static constexpr size_t kInline = 16;
    void assign(const float* p, size_t n) { resize(n); std::copy(p, p + n, data()); }
    void take(XFPayload& o) {
        n_ = o.n_;
        if (n_ > kInline) heap_ = std::move(o.heap_); else std::copy(o.inl_, o.inl_ + n_, inl_), heap_.clear();
        o.n_ = 0;
    }
    float inl_[kInline];
    std::vector<float> heap_;
    uint32_t n_ = 0;
};

struct GXCommand {
    GXCommandType type;

    uint16_t reg;
    uint32_t val;

    uint16_t length;

    // BP writes: the value as written and the BP mask (reg 0xFE) in force for
    // it. val holds the merged register value; a display-list cache replay
    // re-merges raw_val against the current register under mask.
    uint32_t raw_val = 0;
    // draws: colour-0 attribute format, for diagnostics (mask | type << 4 | elems << 7)
    uint8_t dbg_clr0 = 0;
    uint32_t dbg_clr_base = 0, dbg_clr_stride = 0;
    uint8_t dbg_pos = 0;
    uint32_t dbg_pos_base = 0, dbg_pos_stride = 0;
    uint32_t mask = 0xFFFFFF;


    uint8_t prim_type;
    std::vector<VertexData> vertices;
    // Vertices finished for the GPU by the decode workers, in stream order: `emit_dst` is this
    // draw's slot in the batch's shared block (set before decoding, ProcessGXFifo), `emitted_n`
    // how many were written. Valid until the next batch.
    GPUVertex* emit_dst = nullptr;
    uint32_t emitted_n = 0;
    // A triangle list's vertices are kept compact (compact_nt < 0: not): emit_dst's memory holds the
    // first 10 + 3 * compact_nt floats of each GPUVertex, one after the other - what the renderer's
    // batch takes of them - and their one position matrix index is compact_mi. Whole ones are 140
    // bytes, mostly unused coordinates: ~19 MB a picture in Garmon Mine, written and read again
    // through memory, which slowed drawing and decoding alike.
    int8_t compact_nt = -1;
    uint8_t compact_mi = 0;
    // Frame interpolation: the position matrices this draw's vertices used, 13 floats each
    // (matrix index, then the 3x4 matrix), filled by the decode workers
    std::vector<float> interp_mtx;
    // guided in-between pictures: each of those matrices' halfway value (12 floats a record, in
    // the same order), and, for a CPU-skinned draw, its vertices' halfway positions (3 floats
    // each, through this draw's own matrices)
    std::vector<float> interp_mid, mid_pos;
    // texture coordinates (bit per coordinate) generated from position or normal through a matrix:
    // the only ones interpolated (a projected shadow; never a font's or model's UVs)
    uint8_t interp_tc_spatial = 0;
    // guided in-between pictures: texture coordinates whose texture matrix slid this tick (bit
    // per coordinate) and how far back their in-between values lie (s, t, q: fifo_parser.cpp TexSlide)
    uint8_t tc_mid_mask = 0;
    float tc_mid_off[8][3] = {};
    std::shared_ptr<DrawRaw> raw;

    XFPayload payload;
};

} 
