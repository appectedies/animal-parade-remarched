#pragma once
// Models kept on the graphics card.
//
// The renderer used to transform every vertex on the CPU and upload the result for each picture.
// Measured in Harmonica Town and Garmon Mine (2026-12-22), 94-97% of a picture's 120-310 thousand
// vertices had been drawn, unchanged, a few pictures before. So a 3D triangle list is now drawn from
// its raw vertices (as the game stores them, unpacked to floats) and one record of matrices per
// draw, which the vertex shader applies (tev_shader_gen.cpp):
//   - drawn for a while unchanged: its vertices stay in a buffer on the card, and only the record is
//     sent (kMeshCached);
//   - new or changing (characters, posed by the game on the CPU): the raw vertices are streamed with
//     the record (kMeshStream). They take the same path through the shader, so that layers drawn
//     over one another land on exactly the same depth.
// A model is known by a hash of what its vertices are made of - the draw's index bytes, the vertex
// format and the parts of the vertex arrays its indices reach - never by address, so one that
// changes in any way is simply another model.
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace nwii::runtime::gx {

enum : uint8_t { kMeshNone = 0, kMeshStream = 1, kMeshCached = 2 };

constexpr int kMeshMaxTc = 8;  // texture coordinates at most (a draw with more takes the old path)
// a vertex: position 3, colour 4, normal 3, then each texture coordinate's input (3 each)
constexpr size_t MeshStride(int nt) { return 10 + 3 * (size_t)nt; }  // floats

// One draw's matrices, rows of four, as the shader reads them
struct MeshRec {
    float pos[12];
    float nrm[12];
    float tex[kMeshMaxTc][12];
};
constexpr int kMeshRecRows = (int)(sizeof(MeshRec) / (4 * sizeof(float)));

struct GpuMesh {
    std::vector<float> data;  // until it is on the card
    uint32_t count = 0;       // vertices
    int nt = 0;
    // the renderer's (GL thread): where it lies on the card
    int arena = -1;
    uint32_t first = 0;
    ~GpuMesh();
};

// Set by the renderer once it knows the driver can do it (NWII_NOMESH=1: never)
extern std::atomic<bool> g_mesh_on;
inline bool MeshOn() { return g_mesh_on.load(std::memory_order_relaxed); }

// Once per decoded batch with the pictures it completed: ages the cache out
void MeshCacheTick(unsigned pictures);

// Places on the card whose model is gone (GL thread)
struct MeshPlace { int arena; uint32_t first, count; };
std::vector<MeshPlace> MeshTakeFreed();

}  // namespace nwii::runtime::gx
