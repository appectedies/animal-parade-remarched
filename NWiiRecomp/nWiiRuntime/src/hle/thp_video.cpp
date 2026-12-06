// Native THP video frame decoding (local addition).
//
// THP movies (files/movie/*.thp) store each video frame as a baseline JPEG:
// SOI, DQT, SOF0, DHT, SOS, then the entropy-coded data, which - unlike a
// normal JPEG file - has no 0xFF00 byte stuffing. The SDK's THPVideoDecode
// (main.dol 0x80320750, bound with [hle_hooks] "80320750" = "AP_THPVideoDecode")
// decodes one frame into three GX I8 textures (Y full size, U and V half size)
// with paired-single maths in the locked cache. Emulated, that managed about
// 24 of the movies' 29.97 frames a second, and every late frame was a black
// frame on screen. This decodes the same stream natively, written from the
// JPEG and GX texture formats.
//
//   s32 THPVideoDecode(void* frame, void* tileY, void* tileU, void* tileV, void* work)
//   returns 0 on success.
#include "runtime/cpu_context.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace nwii::runtime;

namespace nwii::runtime { void GX_FlushSnapshot(uint32_t addr, uint32_t len, bool drop); }  // hle/gx.cpp

namespace {

struct Huffman {
    // canonical code tables: for each length, the first code, the count and
    // the index of its first symbol
    int mincode[17], maxcode[18], valptr[17];
    uint8_t vals[256];
    bool valid = false;
};

struct Component {
    int id = 0, h = 1, v = 1, tq = 0, td = 0, ta = 0;
    int pred = 0;
};

struct Bits {
    const uint8_t *p, *end;
    uint32_t acc = 0;
    int n = 0;
    int get1() {
        if (n == 0) { acc = p < end ? *p++ : 0; n = 8; }
        return (acc >> --n) & 1;
    }
    int get(int k) {
        int v = 0;
        while (k--) v = (v << 1) | get1();
        return v;
    }
};

int decode_huff(Bits &b, const Huffman &h) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        code = (code << 1) | b.get1();
        if (h.maxcode[len] >= 0 && code <= h.maxcode[len] && code >= h.mincode[len])
            return h.vals[h.valptr[len] + code - h.mincode[len]];
    }
    return -1;
}

int extend(int v, int t) { return v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }

const int kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                         12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                         35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                         58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// separable float IDCT, output level-shifted and clamped to 0..255
void idct8x8(const float in[64], uint8_t *out, int stride) {
    static float c[8][8];
    static bool init = [] {
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++)
                c[x][u] = (u == 0 ? std::sqrt(0.125f) : 0.5f) * std::cos((2 * x + 1) * u * 3.14159265f / 16);
        return true;
    }();
    (void)init;
    float tmp[64];
    for (int y = 0; y < 8; y++)          // rows: coefficients v -> spatial y
        for (int u = 0; u < 8; u++) {
            float s = 0;
            for (int v = 0; v < 8; v++) s += c[y][v] * in[v * 8 + u];
            tmp[y * 8 + u] = s;
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) s += c[x][u] * tmp[y * 8 + u];
            int v = (int)std::lround(s + 128.f);
            out[y * stride + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
}

// write a plane as a GX I8 texture: 8x4 tiles, row-major, 32 bytes each
void store_i8(CPUContext &ctx, uint32_t dst, const std::vector<uint8_t> &plane, int w, int h) {
    const int tiles_x = (w + 7) / 8;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x += 8) {
            const uint32_t off = (uint32_t)(((y / 4) * tiles_x + x / 8) * 32 + (y % 4) * 8);
            uint8_t *p = ctx.mmu.get_ptr(dst + off);
            const uint8_t *src = &plane[(size_t)y * w + x];
            const int n = w - x < 8 ? w - x : 8;
            if (p && ctx.mmu.get_ptr(dst + off + 7) == p + 7) std::memcpy(p, src, n);
            else for (int i = 0; i < n; i++) ctx.mmu.write8(dst + off + i, src[i]);
        }
    // tell the GPU side these bytes changed, as a cache flush does (the parser reuses texture
    // snapshots of ranges nothing has flushed since)
    ::nwii::runtime::GX_FlushSnapshot(dst, (uint32_t)(tiles_x * 32 * ((h + 3) / 4)), true);
}

// contiguous host bytes from a guest address to the end of its RAM region
const uint8_t *guest_span(CPUContext &ctx, uint32_t addr, const uint8_t **end) {
    const uint8_t *p = ctx.mmu.get_ptr(addr);
    if (!p) return nullptr;
    const uint32_t pa = addr & 0x3FFFFFFF;
    const uint32_t region_end = pa < 0x01800000 ? 0x01800000 : 0x14000000;
    *end = p + (region_end - pa);
    return p;
}

int decode_frame(CPUContext &ctx, uint32_t frame, uint32_t ty, uint32_t tu, uint32_t tv) {
    const uint8_t *end = nullptr;
    const uint8_t *p = guest_span(ctx, frame, &end);
    if (!p || end - p < 4 || p[0] != 0xFF || p[1] != 0xD8) return 1;
    p += 2;

    float qt[4][64] = {};
    Huffman dc[4], ac[4];
    Component comp[3];
    int ncomp = 0, width = 0, height = 0;

    for (;;) {                                         // markers up to SOS
        while (p < end && *p != 0xFF) p++;
        while (p < end && *p == 0xFF) p++;
        if (p + 2 >= end) return 2;
        const uint8_t m = *p++;
        const int len = (p[0] << 8) | p[1];
        const uint8_t *seg = p + 2, *seg_end = p + len;
        if (seg_end > end) return 3;
        if (m == 0xDB) {                               // DQT
            while (seg < seg_end) {
                const int pq = *seg >> 4, tq = *seg & 3;
                seg++;
                for (int i = 0; i < 64; i++) {
                    qt[tq][kZigzag[i]] = pq ? (float)((seg[0] << 8) | seg[1]) : (float)seg[0];
                    seg += pq ? 2 : 1;
                }
            }
        } else if (m == 0xC4) {                        // DHT
            while (seg < seg_end) {
                const int tc = *seg >> 4, th = *seg & 3;
                seg++;
                Huffman &h = tc ? ac[th] : dc[th];
                int counts[17] = {}, total = 0;
                for (int i = 1; i <= 16; i++) total += counts[i] = *seg++;
                if (total > 256) return 4;
                std::memcpy(h.vals, seg, total);
                seg += total;
                int code = 0, k = 0;
                for (int l = 1; l <= 16; l++) {
                    h.valptr[l] = k;
                    h.mincode[l] = code;
                    code += counts[l];
                    k += counts[l];
                    h.maxcode[l] = counts[l] ? code - 1 : -1;
                    code <<= 1;
                }
                h.valid = true;
            }
        } else if (m == 0xC0) {                        // SOF0
            height = (seg[1] << 8) | seg[2];
            width = (seg[3] << 8) | seg[4];
            ncomp = seg[5];
            if (ncomp != 3) return 5;
            for (int i = 0; i < 3; i++) {
                comp[i].id = seg[6 + i * 3];
                comp[i].h = seg[7 + i * 3] >> 4;
                comp[i].v = seg[7 + i * 3] & 15;
                comp[i].tq = seg[8 + i * 3] & 3;
            }
        } else if (m == 0xDA) {                        // SOS: entropy data follows
            const int ns = seg[0];
            for (int i = 0; i < ns; i++)
                for (auto &c : comp)
                    if (c.id == seg[1 + i * 2]) { c.td = seg[2 + i * 2] >> 4; c.ta = seg[2 + i * 2] & 3; }
            p = seg_end;
            break;
        } else if (m == 0xD9) {
            return 6;
        }
        p = seg_end;
    }
    if (!width || !height) return 7;

    const int hmax = comp[0].h, vmax = comp[0].v;
    const int mcu_w = 8 * hmax, mcu_h = 8 * vmax;
    const int mcus_x = (width + mcu_w - 1) / mcu_w, mcus_y = (height + mcu_h - 1) / mcu_h;
    std::vector<uint8_t> planes[3];
    int pw[3], ph[3];
    for (int i = 0; i < 3; i++) {
        pw[i] = mcus_x * comp[i].h * 8;
        ph[i] = mcus_y * comp[i].v * 8;
        planes[i].assign((size_t)pw[i] * ph[i], 0);
    }

    Bits b{p, end};
    float blk[64];
    for (int my = 0; my < mcus_y; my++)
        for (int mx = 0; mx < mcus_x; mx++)
            for (int ci = 0; ci < 3; ci++) {
                Component &c = comp[ci];
                for (int by = 0; by < c.v; by++)
                    for (int bx = 0; bx < c.h; bx++) {
                        int coef[64] = {};
                        const int t = decode_huff(b, dc[c.td]);
                        if (t < 0) return 8;
                        c.pred += t ? extend(b.get(t), t) : 0;
                        coef[0] = c.pred;
                        for (int k = 1; k < 64;) {
                            const int rs = decode_huff(b, ac[c.ta]);
                            if (rs < 0) return 9;
                            const int r = rs >> 4, s = rs & 15;
                            if (s == 0) {
                                if (r != 15) break;            // EOB
                                k += 16;                       // ZRL
                                continue;
                            }
                            k += r;
                            if (k > 63) break;
                            coef[kZigzag[k++]] = extend(b.get(s), s);
                        }
                        for (int i = 0; i < 64; i++) blk[i] = coef[i] * qt[c.tq][i];
                        const int x0 = (mx * c.h + bx) * 8, y0 = (my * c.v + by) * 8;
                        idct8x8(blk, &planes[ci][(size_t)y0 * pw[ci] + x0], pw[ci]);
                    }
            }

    // crop to the frame size (chroma at half resolution for 4:2:0) and store
    const int cw = width * comp[1].h / hmax, chh = height * comp[1].v / vmax;
    auto crop = [](const std::vector<uint8_t> &src, int sw, int w, int h) {
        if (sw == w) return std::vector<uint8_t>(src.begin(), src.begin() + (size_t)w * h);
        std::vector<uint8_t> out((size_t)w * h);
        for (int y = 0; y < h; y++) std::memcpy(&out[(size_t)y * w], &src[(size_t)y * sw], w);
        return out;
    };
    store_i8(ctx, ty, crop(planes[0], pw[0], width, height), width, height);
    store_i8(ctx, tu, crop(planes[1], pw[1], cw, chh), cw, chh);
    store_i8(ctx, tv, crop(planes[2], pw[2], cw, chh), cw, chh);
    return 0;
}

} // namespace

extern "C" void AP_THPVideoDecode(CPUContext &ctx) {
    const uint32_t frame = ctx.gpr[3], ty = ctx.gpr[4], tu = ctx.gpr[5], tv = ctx.gpr[6];
    const int err = (frame && ty && tu && tv) ? decode_frame(ctx, frame, ty, tu, tv) : 1;
    if (err) {
        static int n = 0;
        if (n++ < 10) std::printf("[THP] native decode failed (%d) frame=%08X\n", err, frame);
    }
    ctx.gpr[3] = err ? 1 : 0;
    // NWII_THPSTAT=1: decoded frames per 5 s of wall time
    static const bool stat = std::getenv("NWII_THPSTAT") != nullptr;
    if (stat) {
        static int count = 0;
        static auto t0 = std::chrono::steady_clock::now();
        ++count;
        const auto now = std::chrono::steady_clock::now();
        if (now - t0 >= std::chrono::seconds(5)) {
            std::printf("[THP] %d frames decoded in the last 5 s\n", count);
            count = 0;
            t0 = now;
        }
    }
}
