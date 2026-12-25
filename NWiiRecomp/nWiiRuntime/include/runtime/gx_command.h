#pragma once
#include <cstdint>
#include <vector>
#include <algorithm>
#include <memory>
#include <utility>
#include <initializer_list>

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
struct GpuMesh;  // gx/mesh_cache.h

// A vertex as uploaded to the GPU (runtime/gx/vertex_emit.h makes them).
struct GPUVertex {
    float x, y, z;
    float r, g, b, a;
    float nx, ny, nz;
    float tc[8][3];  // generated texture coordinates (s, t, q)
    uint32_t mi;     // position matrix index the vertex used (frame interpolation)
};

// A vector few commands have: one pointer until something is put in it
template <class T>
class RareVector {
public:
    RareVector() = default;
    RareVector(const RareVector& o) : v_(o.v_ ? new std::vector<T>(*o.v_) : nullptr) {}
    RareVector(RareVector&&) noexcept = default;
    RareVector& operator=(const RareVector& o) { if (this != &o) v_.reset(o.v_ ? new std::vector<T>(*o.v_) : nullptr); return *this; }
    RareVector& operator=(RareVector&&) noexcept = default;
    std::vector<T>& get() { if (!v_) v_.reset(new std::vector<T>); return *v_; }
    size_t size() const { return v_ ? v_->size() : 0; }
    bool empty() const { return !v_ || v_->empty(); }
    void clear() { if (v_) v_->clear(); }
    void reserve(size_t n) { get().reserve(n); }
    void resize(size_t n) { get().resize(n); }
    void push_back(const T& x) { get().push_back(x); }
    void insert(const T* at, std::initializer_list<T> a) { (void)at; get().insert(get().end(), a); }
    template <class... A> void insert(const T* at, A&&... a) { (void)at; get().insert(get().end(), std::forward<A>(a)...); }  // (at the end only)
    const T& front() const { return v_->front(); }
    T* data() { return v_ ? v_->data() : nullptr; }
    const T* data() const { return v_ ? v_->data() : nullptr; }
    T& operator[](size_t i) { return (*v_)[i]; }
    const T& operator[](size_t i) const { return (*v_)[i]; }
    T* begin() { return data(); }
    T* end() { return data() + size(); }
    const T* begin() const { return data(); }
    const T* end() const { return data() + size(); }
private:
    std::unique_ptr<std::vector<T>> v_;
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
        if (n > kInline) heap_.resize(n);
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
        if (n_ > kInline) heap_ = std::move(o.heap_); else std::copy(o.inl_, o.inl_ + n_, inl_);
        o.n_ = 0;
    }
    float inl_[kInline];
    RareVector<float> heap_;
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
    RareVector<VertexData> vertices;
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
    // The draw's texture matrix indices (CP 0x30, 0x40). The drawing thread must not read g_state's:
    // the parser owns those and is often a picture ahead.
    uint8_t tex_mtx[8] = {};
    // Drawn from raw vertices by the card (gx/mesh_cache.h; compact_nt: its texture coordinates).
    // emit_dst's memory starts with the draw's MeshRec; streamed ones have their vertices after it
    uint8_t mesh_kind = 0;
    std::shared_ptr<GpuMesh> mesh;
    // Frame interpolation: the position matrices this draw's vertices used, 13 floats each
    // (matrix index, then the 3x4 matrix), filled by the decode workers
    RareVector<float> interp_mtx;
    // guided in-between pictures: each of those matrices' halfway value (12 floats a record, in
    // the same order), and, for a CPU-skinned draw, its vertices' halfway positions (3 floats
    // each, through this draw's own matrices)
    RareVector<float> interp_mid, mid_pos;
    // texture coordinates (bit per coordinate) generated from position or normal through a matrix:
    // the only ones interpolated (a projected shadow; never a font's or model's UVs)
    uint8_t interp_tc_spatial = 0;
    // guided in-between pictures: texture coordinates whose texture matrix slid this tick (bit
    // per coordinate) and how far back their in-between values lie (s, t, q: fifo_parser.cpp TexSlide)
    uint8_t tc_mid_mask = 0;
    struct TcMidOff { float v[8][3] = {}; };
    std::shared_ptr<TcMidOff> tc_mid_off;
    std::shared_ptr<DrawRaw> raw;

    XFPayload payload;
};

} 
