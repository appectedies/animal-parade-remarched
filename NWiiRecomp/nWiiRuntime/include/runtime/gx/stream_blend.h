#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "runtime/gx/fifo_parser.h"

namespace nwii::runtime::gx {

// One picture's graphics commands as the game wrote them, with the cache flushes made meanwhile
// (FlushRecord::pos: bytes into it)
struct StreamTap {
    std::vector<uint8_t> bytes;
    std::vector<FlushRecord> flushes;
    void clear() { bytes.clear(), flushes.clear(); }
};

// In-between pictures made from two the game drew (hle/gx/stream_blend.cpp): a, a tick's first
// in-between picture, and r, its real one. Both must stay as they are until the last Make.
class StreamBlend {
public:
    // Lines the two up and notes what differs. False: they don't line up (why says how).
    bool Prepare(const StreamTap& a, const StreamTap& r);
    // The picture t of the way from a (0) to r (1), alpha of the way from last tick to this one;
    // stamp: its time (CP 0xFA) where a has one
    void Make(float t, float alpha, uint32_t stamp, StreamTap& out) const;
    std::string why;
    size_t commands = 0, patches = 0, resyncs = 0, only_a = 0, only_r = 0;

    // (testing) how far x is from y, as lined up: values that differ, their mean and largest difference by kind
    static std::string Compare(const StreamTap& x, const StreamTap& y);

private:
    // n values at byte a of the first stream and r of the second
    enum Kind : uint8_t { F32, S16, U16, S8, U8, Tev, Corr, Mark, Stamp, Drop };
    struct Patch { uint32_t a, r; uint16_t n; Kind kind; };
    struct FlushPatch { uint32_t i; const FlushChunk* to; };
    const StreamTap* a_ = nullptr;
    const StreamTap* r_ = nullptr;
    std::vector<Patch> list_;
    std::vector<FlushPatch> flush_;
    friend struct BlendWalk;
};

}  // namespace nwii::runtime::gx
