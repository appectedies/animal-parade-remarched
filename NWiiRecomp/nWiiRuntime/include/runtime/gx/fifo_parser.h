#pragma once
#include <cstring>
#include <memory>
#include <vector>
#include <vector>
#include <memory>
#include <cstdint>
#include "runtime/gx_command.h"
#include "runtime/gx_state.h"
#include "runtime/gx/vertex_emit.h"

namespace nwii::runtime::gx {

void ApplyBPRegister(uint8_t reg, uint32_t val);

// Drain profiling counters (defined in fifo_parser.cpp, reported by gx.cpp).
extern uint64_t g_prof_draws, g_prof_draw_bytes, g_prof_dl_calls,
    g_prof_dl_bytes, g_prof_cmds, g_prof_unknown, g_prof_dl_us, g_prof_snap_us, g_prof_dl_loadindx, g_prof_dl_hits;


// Guest memory as the GPU saw it at a cache flush: the game writes vertex data
// (CPU-skinned characters) into the CPU cache and flushes it before drawing, and
// writes the next frame's data into the same buffer while the GPU may still be
// drawing this one. The renderer runs up to a frame behind, so reading RAM
// directly gave it the next frame's vertices. A chunk records the flushed bytes
// and the FIFO byte count at the flush; the parser applies it at that stream
// position. Empty data drops the range (DCInvalidateRange).
struct FlushChunk {
    uint32_t addr = 0, len = 0;   // physical (addr & 0x3FFFFFFF)
    std::vector<uint8_t> data;
    // guided in-between pictures (GX_MidSnapshot): the range's halfway values, read only for the
    // in-between picture's positions; dropped by the next real flush of the range
    bool mid = false;
};
struct FlushRecord {
    uint64_t pos;                 // FIFO bytes pushed before the flush
    std::shared_ptr<const FlushChunk> chunk;
};

// Parse-time snapshot of everything needed to decode a draw's raw vertex
// bytes later (after frame-skip decides the draw survives).
// A draw's vertex bytes: small ones within the DrawRaw (nearly all draws: no second allocation),
// larger ones where they already lie when that stays (a flushed display list's copy, kept until the
// batch is decoded like the arrays' chunks), else a copy
class DrawBytes {
public:
    DrawBytes() {}
    DrawBytes(const DrawBytes& o) { copy(o.p_, o.n_); }
    DrawBytes& operator=(const DrawBytes&) = delete;
    void copy(const uint8_t* p, size_t n) {
        uint8_t* d = inl_;
        if (n > sizeof inl_) own_.assign(p, p + n), d = own_.data();
        else if (n) std::memcpy(d, p, n);
        p_ = d, n_ = n;
    }
    void share(const uint8_t* p, size_t n) { p_ = p, n_ = n; }
    const uint8_t* data() const { return p_; }
    size_t size() const { return n_; }
    uint8_t operator[](size_t i) const { return p_[i]; }
private:
    const uint8_t* p_ = nullptr;
    size_t n_ = 0;
    std::vector<uint8_t> own_;
    uint8_t inl_[192];
};

struct DrawRaw {
    DrawRaw() {}  // (not zeroed first: the parser sets what is read)
    VATSlot vat;
    uint32_t arrayBase[16];
    uint32_t arrayStride[16];
    uint8_t defPosMtxIdx;
    uint8_t defTexMtxIdx[8];
    bool need_normal;   // lighting enabled at snapshot time
    // Position/normal matrix captured at parse time for this draw. GX skins by
    // swapping the matrix in a slot between draws; the renderer applies loads
    // late, so a live lookup gives the wrong (last-written) matrix. Snapshot
    // makes the transform use the matrix that was current for THIS draw.
    bool have_snap_mtx = false;
    float snap_pos_mtx[12];
    float snap_nrm_mtx[9];
    // Skinned draws pick a matrix per vertex, so one matrix is not enough --
    // the whole bank has to be frozen at this draw's stream position. Empty for
    // ordinary draws, so nothing is paid for them.
    std::vector<float> snap_pos_bank;   // 256 floats = 64 slots of 3x4
    std::vector<float> snap_nrm_bank;   // 96 floats  = 32 slots of 3x3
    uint16_t count;
    DrawBytes bytes;
    // XF state as of this draw's stream position, for finishing its vertices in the decode
    // workers (vertex_emit.h): texgen registers, and the matrix banks (shared between draws
    // until the game changes a matrix)
    // posmid: guided in-between pictures - each position matrix's halfway value (the matrix
    // itself when the game sent none)
    // (post and posmid seldom change: shared between snapshots; posmid is pos without halfway values)
    struct PostBank { float post[256]; };
    struct XFMatrices {
        float pos[256], nrm[96];
        const float *post, *posmid;
        std::shared_ptr<const PostBank> post_bank;
        std::unique_ptr<float[]> mid_bank;
        XFMatrices() {}
        XFMatrices(const XFMatrices&) = delete;
        XFMatrices& operator=(const XFMatrices&) = delete;
    };
    std::shared_ptr<const XFMatrices> mtx;
    uint32_t num_texgens = 0, texgen[8] = {}, post[8] = {};
    bool dual = false;
    bool persp = false;  // the projection is a 3D one
    // flushed chunks covering this draw's vertex arrays at its stream position (kept alive until
    // the batch is decoded: OverlayRetiredClear)
    const FlushChunk* chunks[12] = {};
    const FlushChunk* mid_pos = nullptr;  // halfway copy of the position array (guided), if any
};

class FifoParser {
public:


    static void Parse(std::vector<uint8_t>& fifo, std::vector<GXCommand>& commands);
    // FIFO byte count at fifo[0] for the next Parse (flush records are applied by position)
    static void SetStreamBase(uint64_t base);

    // Decode a deferred draw's raw bytes into cmd.vertices using the state
    // snapshotted at parse time. No-op if already decoded or not a draw.
    static void DecodeDraw(GXCommand& cmd);
    // the batch's draws are decoded (and none carried to the next): the flushed chunks replaced
    // while it was parsed, which its draws may still point to, can go
    static void OverlayRetiredClear();
    // ...or the caller keeps them until then (the next batch may be parsed meanwhile)
    static std::vector<std::shared_ptr<const FlushChunk>> OverlayRetiredTake();
};

// Guest RAM the draw phase reads - texels and palette (TLUT) loads - copied
// when the batch is parsed, so the game can be released before the batch is
// drawn (ProcessGXFifo) without its next frame's writes showing up. Each
// Parse starts a new set; the draw phase of that batch reads from it.
// The texture whose bytes start at addr, if this batch copied at least `bytes`
// of it (else nullptr: read live RAM)
// NWII_EARLYRELEASE=1: snapshots are taken and the game is released early
bool EarlyReleaseOn();
bool EmitInWorkers();
const uint8_t* FindTextureSnap(uint32_t addr, uint32_t bytes);
// ...the copy itself: the same object while the game has not flushed its memory (its bytes never change)
const std::shared_ptr<const std::vector<uint8_t>>* FindTextureCopy(uint32_t addr, uint32_t bytes);
// The snapshot set the last Parse filled, and the one the draw phase reads (the batch being
// drawn may be older than the one being parsed)
std::shared_ptr<void> TakeParseSnaps();
void UseRenderSnaps(std::shared_ptr<void> set);
// A palette load's bytes as of parse time, consumed in load order; false if
// none was copied for this (src, dst, bytes)
bool TakeTlutSnap(uint32_t src, uint32_t dst, uint32_t bytes, uint8_t* out);

} 
