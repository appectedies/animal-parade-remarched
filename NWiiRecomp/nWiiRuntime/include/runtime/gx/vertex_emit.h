#pragma once
// Finishing a decoded vertex for the GPU: colour, normal through the normal matrix, texture
// coordinates generated on the CPU (texgen), position through its position matrix.
// One implementation for both callers: the decode workers (state from the draw's parse-time
// snapshot, DrawRaw::emit) and the renderer's draw-time path (state from g_state).
#include <cmath>
#include <cstdint>
#include "runtime/gx_command.h"

namespace nwii::runtime::gx {

// The XF state a vertex reads. Registers are indexed like g_state.xf (XF address - 0x1000).
struct EmitState {
    uint32_t num_texgens;   // xf[0x3F] & 0xF
    bool dual;              // xf[0x12] & 1: dual texture transform
    uint32_t texgen[8];     // xf[0x40 + i]
    uint32_t post[8];       // xf[0x50 + i]
    const float* pos;       // XF 0x000-0x0FF: position and texture matrices (256 floats)
    const float* nrm;       // XF 0x400-0x45F: normal matrices (96 floats)
    const float* postm;     // XF 0x500-0x5FF: dual-texture post matrices (256 floats)
};

inline void GenerateTexCoordsWith(const VertexData& vtx, const EmitState& st, GPUVertex& bv) {
    for (int i = 0; i < 8; i++) {
        bv.tc[i][0] = vtx.tex[i][0];
        bv.tc[i][1] = vtx.tex[i][1];
        bv.tc[i][2] = 1.f;
    }
    const int n = st.num_texgens;
    float out[8][3];
    for (int i = 0; i < n && i < 8; i++) {
        const uint32_t tg = st.texgen[i];
        const bool proj = (tg >> 1) & 1;          // STQ (3 rows) vs ST (2 rows)
        const bool abc1 = (tg >> 2) & 1;          // input (a,b,c,1) vs (a,b,1,1)
        const int type = (tg >> 4) & 7;           // 0 regular, 1 emboss, 2/3 colour
        const int src = (tg >> 7) & 0x1F;
        float in[4] = {0, 0, 1, 1};
        switch (src) {
        case 0: in[0] = vtx.opos[0]; in[1] = vtx.opos[1]; in[2] = vtx.opos[2]; break;
        case 1: case 3: case 4:
            in[0] = vtx.onrm[0]; in[1] = vtx.onrm[1]; in[2] = vtx.onrm[2]; break;
        case 2: in[0] = vtx.color[0]; in[1] = vtx.color[1]; break;
        default:
            if (src >= 5 && src <= 12) { in[0] = vtx.tex[src - 5][0]; in[1] = vtx.tex[src - 5][1]; }
            break;
        }
        if (!abc1) in[2] = 1.f;
        float s_ = in[0], t_ = in[1], q_ = 1.f;
        if (type == 0) {
            const int mi = vtx.texMtxIdx[i];
            const int base = mi * 4;
            if (mi != 60 && base + (proj ? 12 : 8) <= 256) {
                const float* m = &st.pos[base];
                s_ = m[0] * in[0] + m[1] * in[1] + m[2] * in[2] + m[3] * in[3];
                t_ = m[4] * in[0] + m[5] * in[1] + m[6] * in[2] + m[7] * in[3];
                if (proj) q_ = m[8] * in[0] + m[9] * in[1] + m[10] * in[2] + m[11] * in[3];
            }
        } else if (type == 1) {               // emboss: shifted copy of another texgen
            const int from = (tg >> 12) & 7;
            if (from < i) { s_ = out[from][0]; t_ = out[from][1]; q_ = out[from][2]; }
        } else {                              // colour strgb
            const float* c = type == 2 ? vtx.color : vtx.color1;
            s_ = c[0]; t_ = c[1];
        }
        if (st.dual && type == 0) {
            const uint32_t pt = st.post[i];
            if ((pt >> 8) & 1) {
                const float len = std::sqrt(s_ * s_ + t_ * t_ + q_ * q_);
                if (len > 0.f) { s_ /= len; t_ /= len; q_ /= len; }
            }
            const int pb = (pt & 0x3F) * 4;
            if (pb + 12 <= 256) {
                const float* m = &st.postm[pb];
                const float a = s_, b = t_, c = q_;
                s_ = m[0] * a + m[1] * b + m[2] * c + m[3];
                t_ = m[4] * a + m[5] * b + m[6] * c + m[7];
                q_ = m[8] * a + m[9] * b + m[10] * c + m[11];
            }
        }
        out[i][0] = s_; out[i][1] = t_; out[i][2] = q_;
        bv.tc[i][0] = s_; bv.tc[i][1] = t_; bv.tc[i][2] = proj ? q_ : 1.f; // ST output: q forced to 1, as on hardware
    }
}

inline void EmitVertexWith(const VertexData& vtx, const EmitState& st, GPUVertex& bv) {
    // (every field is written below; clearing the whole 140-byte vertex first was a fifth of it)
    bv.nx = bv.ny = bv.nz = 0.f;
    if (vtx.has_color) {
        bv.r = vtx.color[0]; bv.g = vtx.color[1]; bv.b = vtx.color[2]; bv.a = vtx.color[3];
    } else {
        bv.r = bv.g = bv.b = bv.a = 1.f;
    }
    if (vtx.has_norm && vtx.pre_xf) {
        bv.nx = vtx.norm[0]; bv.ny = vtx.norm[1]; bv.nz = vtx.norm[2];
    } else if (vtx.has_norm) {
        // Normal matrix for a position matrix index: 3 * (idx & 31), three rows
        // of three (XF normal matrix bank layout).
        const int nb = 3 * (vtx.posMtxIdx & 31);
        const float* nm = st.nrm;
        if (nb + 9 <= 96) {
            bv.nx = vtx.norm[0] * nm[nb + 0] + vtx.norm[1] * nm[nb + 1] + vtx.norm[2] * nm[nb + 2];
            bv.ny = vtx.norm[0] * nm[nb + 3] + vtx.norm[1] * nm[nb + 4] + vtx.norm[2] * nm[nb + 5];
            bv.nz = vtx.norm[0] * nm[nb + 6] + vtx.norm[1] * nm[nb + 7] + vtx.norm[2] * nm[nb + 8];
        } else {
            bv.nx = vtx.norm[0]; bv.ny = vtx.norm[1]; bv.nz = vtx.norm[2];
        }
    }
    GenerateTexCoordsWith(vtx, st, bv);
    bv.mi = vtx.posMtxIdx;

    const float x = vtx.pos[0], y = vtx.pos[1], z = vtx.pos[2];
    const int mtx_base = vtx.posMtxIdx * 4;
    if (vtx.pre_xf) {
        // Already transformed at decode with the per-draw matrix snapshot.
        bv.x = x; bv.y = y; bv.z = z;
    } else if (vtx.has_pos && mtx_base + 12 <= 256) {
        const float* mm = st.pos;
        bv.x = x * mm[mtx_base + 0] + y * mm[mtx_base + 1] + z * mm[mtx_base + 2] + mm[mtx_base + 3];
        bv.y = x * mm[mtx_base + 4] + y * mm[mtx_base + 5] + z * mm[mtx_base + 6] + mm[mtx_base + 7];
        bv.z = x * mm[mtx_base + 8] + y * mm[mtx_base + 9] + z * mm[mtx_base + 10] + mm[mtx_base + 11];
    } else {
        bv.x = x; bv.y = y; bv.z = z;
    }
}

}  // namespace nwii::runtime::gx
