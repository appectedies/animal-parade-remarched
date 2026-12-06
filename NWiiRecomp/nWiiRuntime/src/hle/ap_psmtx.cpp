// Native stand-ins for the SDK's paired-single matrix and vector library (MTX, main.dol
// 0x8025E4C0-0x8025F1C0), local addition for Harvest Moon: Animal Parade (RBIEE9).
//
// The game's drawing calls these thousands of times a tick; recompiled, each paired-single
// instruction is a call-free but long sequence (two lanes, big-endian loads and stores through the
// MMU checks), and together they were ~6% of the game thread in Harmonica Town. These do the same
// arithmetic on host floats. Results can differ from the console's in the last bit (no fused
// multiply-add, exact reciprocals where the SDK refines an estimate), which nothing visible
// depends on. Bound with [hle_hooks] in animal-parade-config.toml; the generated wrapper returns
// to the caller (ctx.pc = ctx.lr). Mtx = float[3][4], row major; Vec = float[3].
#include "runtime/cpu_context.h"
#include <map>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <SDL.h>
#include <cmath>
#include <cstring>

using namespace nwii::runtime;

namespace nwii::runtime {

extern bool g_guide_on;  // hle/ap_gameinterp.cpp: matrices carry halfway values (guided in-between pictures)
void GuideConcat(const float *a, const float *b, const float *ab);
}

namespace {

// n big-endian floats at once when they are plain RAM (12 MMU calls a matrix were ~2% of the game
// thread in the busiest town views)
void ReadN(CPUContext &ctx, uint32_t a, float *f, int n) {
  if (const uint8_t *q = ctx.mmu.ram_ptr(a, 4 * n)) {
    for (int i = 0; i < n; ++i) {
      uint32_t w;
      std::memcpy(&w, q + 4 * i, 4);
      w = __builtin_bswap32(w);
      std::memcpy(&f[i], &w, 4);
    }
    return;
  }
  for (int i = 0; i < n; ++i) f[i] = ctx.mmu.read_f32(a + 4 * i);
}
void WriteN(CPUContext &ctx, uint32_t a, const float *f, int n) {
  if (!g_watch_addr)
    if (uint8_t *q = ctx.mmu.ram_ptr(a, 4 * n)) {
      for (int i = 0; i < n; ++i) {
        uint32_t w;
        std::memcpy(&w, &f[i], 4);
        w = __builtin_bswap32(w);
        std::memcpy(q + 4 * i, &w, 4);
      }
      return;
    }
  for (int i = 0; i < n; ++i) ctx.mmu.write_f32(a + 4 * i, f[i]);
}
void ReadMtx(CPUContext &ctx, uint32_t a, float m[12]) { ReadN(ctx, a, m, 12); }
void WriteMtx(CPUContext &ctx, uint32_t a, const float m[12]) { WriteN(ctx, a, m, 12); }
void ReadVec(CPUContext &ctx, uint32_t a, float v[3]) { ReadN(ctx, a, v, 3); }
void WriteVec(CPUContext &ctx, uint32_t a, const float v[3]) { WriteN(ctx, a, v, 3); }
void ReturnFloat(CPUContext &ctx, float f) { ctx.fpr[1] = ctx.ps1[1] = f; }

}  // namespace

// PSMTXIdentity(m) 0x8025E4C0
extern "C" void AP_PSMTXIdentity(CPUContext &ctx) {
  static const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  WriteMtx(ctx, ctx.gpr[3], id);
}

// PSMTXCopy(src, dst) 0x8025E4F0
extern "C" void AP_PSMTXCopy(CPUContext &ctx) {
  float m[12];
  ReadMtx(ctx, ctx.gpr[3], m);
  WriteMtx(ctx, ctx.gpr[4], m);
}

// PSMTXConcat(a, b, ab) 0x8025E530: ab = a x b (ab may be a or b)
extern "C" void AP_PSMTXConcat(CPUContext &ctx) {
  {
    // NWII_CONCATLOG=1: the left operands used most, each second (finding a view matrix)
    static const bool log = std::getenv("NWII_CONCATLOG") != nullptr;
    if (log) {
      static std::map<uint64_t, uint32_t> n;
      static uint32_t t0 = 0;
      ++n[(uint64_t)ctx.gpr[3] << 32 | ctx.lr];
      if (SDL_GetTicks() - t0 > 1000) {
        t0 = SDL_GetTicks();
        std::vector<std::pair<uint32_t, uint64_t>> v;
        for (auto &[k, c] : n) v.push_back({c, k});
        std::sort(v.rbegin(), v.rend());
        std::printf("[CONCAT] %.1f s:", t0 / 1000.0);
        for (size_t i = 0; i < v.size() && i < 8; ++i) std::printf(" %08X<-%08X x%u", (uint32_t)(v[i].second >> 32), (uint32_t)v[i].second, v[i].first);
        std::printf("\n");
        n.clear();
      }
    }
  }
  float a[12], b[12], o[12];
  ReadMtx(ctx, ctx.gpr[3], a);
  ReadMtx(ctx, ctx.gpr[4], b);
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 4; ++c)
      o[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + (c == 3 ? a[4 * r + 3] : 0.f);
  WriteMtx(ctx, ctx.gpr[5], o);
  if (g_guide_on) GuideConcat(a, b, o);
}

// PSMTXTranspose(src, xpose) 0x8025E600: the 3x3 part transposed; the translation column is the
// constant the SDK loads from r2-15780 (0)
extern "C" void AP_PSMTXTranspose(CPUContext &ctx) {
  float s[12], o[12];
  ReadMtx(ctx, ctx.gpr[3], s);
  const float k = ctx.mmu.read_f32(ctx.gpr[2] - 15780);
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) o[4 * r + c] = s[4 * c + r];
    o[4 * r + 3] = k;
  }
  WriteMtx(ctx, ctx.gpr[4], o);
}

// PSMTXInverse(src, inv) 0x8025E650: r3 = 0 (inv untouched) when the 3x3 part is singular, else 1
extern "C" void AP_PSMTXInverse(CPUContext &ctx) {
  float m[12], o[12];
  ReadMtx(ctx, ctx.gpr[3], m);
  const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (det == 0.f) { ctx.gpr[3] = 0; return; }
  const float r = 1.f / det;
  o[0] = (e * i - f * h) * r, o[1] = (c * h - b * i) * r, o[2] = (b * f - c * e) * r;
  o[4] = (f * g - d * i) * r, o[5] = (a * i - c * g) * r, o[6] = (c * d - a * f) * r;
  o[8] = (d * h - e * g) * r, o[9] = (b * g - a * h) * r, o[10] = (a * e - b * d) * r;
  for (int row = 0; row < 3; ++row)
    o[4 * row + 3] = -(o[4 * row] * m[3] + o[4 * row + 1] * m[7] + o[4 * row + 2] * m[11]);
  WriteMtx(ctx, ctx.gpr[4], o);
  ctx.gpr[3] = 1;
}

// PSMTXMultVec(m, src, dst) 0x8025EDD0: dst = m x (src, 1)
extern "C" void AP_PSMTXMultVec(CPUContext &ctx) {
  float m[12], v[3], o[3];
  ReadMtx(ctx, ctx.gpr[3], m);
  ReadVec(ctx, ctx.gpr[4], v);
  for (int r = 0; r < 3; ++r) o[r] = m[4 * r] * v[0] + m[4 * r + 1] * v[1] + m[4 * r + 2] * v[2] + m[4 * r + 3];
  WriteVec(ctx, ctx.gpr[5], o);
}

// PSMTXMultVecSR(m, src, dst) 0x8025EE30: dst = m's 3x3 part x src
extern "C" void AP_PSMTXMultVecSR(CPUContext &ctx) {
  float m[12], v[3], o[3];
  ReadMtx(ctx, ctx.gpr[3], m);
  ReadVec(ctx, ctx.gpr[4], v);
  for (int r = 0; r < 3; ++r) o[r] = m[4 * r] * v[0] + m[4 * r + 1] * v[1] + m[4 * r + 2] * v[2];
  WriteVec(ctx, ctx.gpr[5], o);
}

// PSMTXTrans(m, x f1, y f2, z f3) 0x8025EA80
extern "C" void AP_PSMTXTrans(CPUContext &ctx) {
  const float o[12] = {1, 0, 0, (float)ctx.fpr[1], 0, 1, 0, (float)ctx.fpr[2], 0, 0, 1, (float)ctx.fpr[3]};
  WriteMtx(ctx, ctx.gpr[3], o);
}

// PSMTXTransApply(src, dst, x f1, y f2, z f3) 0x8025EAC0
extern "C" void AP_PSMTXTransApply(CPUContext &ctx) {
  float m[12];
  ReadMtx(ctx, ctx.gpr[3], m);
  m[3] += (float)ctx.fpr[1], m[7] += (float)ctx.fpr[2], m[11] += (float)ctx.fpr[3];
  WriteMtx(ctx, ctx.gpr[4], m);
}

// PSMTXScale(m, x f1, y f2, z f3) 0x8025EB10
extern "C" void AP_PSMTXScale(CPUContext &ctx) {
  const float o[12] = {(float)ctx.fpr[1], 0, 0, 0, 0, (float)ctx.fpr[2], 0, 0, 0, 0, (float)ctx.fpr[3], 0};
  WriteMtx(ctx, ctx.gpr[3], o);
}

// PSMTXScaleApply(src, dst, x f1, y f2, z f3) 0x8025EB40: each row scaled
extern "C" void AP_PSMTXScaleApply(CPUContext &ctx) {
  float m[12];
  ReadMtx(ctx, ctx.gpr[3], m);
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 4; ++c) m[4 * r + c] *= (float)ctx.fpr[1 + r];
  WriteMtx(ctx, ctx.gpr[4], m);
}

// PSVECAdd(a, b, ab) 0x8025F020
extern "C" void AP_PSVECAdd(CPUContext &ctx) {
  float a[3], b[3];
  ReadVec(ctx, ctx.gpr[3], a);
  ReadVec(ctx, ctx.gpr[4], b);
  const float o[3] = {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
  WriteVec(ctx, ctx.gpr[5], o);
}

// PSVECSubtract(a, b, a_b) 0x8025F050
extern "C" void AP_PSVECSubtract(CPUContext &ctx) {
  float a[3], b[3];
  ReadVec(ctx, ctx.gpr[3], a);
  ReadVec(ctx, ctx.gpr[4], b);
  const float o[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
  WriteVec(ctx, ctx.gpr[5], o);
}

// PSVECNormalize(src, unit) 0x8025F0A0
extern "C" void AP_PSVECNormalize(CPUContext &ctx) {
  float v[3];
  ReadVec(ctx, ctx.gpr[3], v);
  const float k = 1.f / std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  const float o[3] = {v[0] * k, v[1] * k, v[2] * k};
  WriteVec(ctx, ctx.gpr[4], o);
}

// PSVECMag(v) 0x8025F110 -> f1 (0 for the zero vector)
extern "C" void AP_PSVECMag(CPUContext &ctx) {
  float v[3];
  ReadVec(ctx, ctx.gpr[3], v);
  const float sq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
  ReturnFloat(ctx, sq > 0.f ? std::sqrt(sq) : 0.f);
}

// PSVECCrossProduct(a, b, axb) 0x8025F180
extern "C" void AP_PSVECCrossProduct(CPUContext &ctx) {
  float a[3], b[3];
  ReadVec(ctx, ctx.gpr[3], a);
  ReadVec(ctx, ctx.gpr[4], b);
  const float o[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
  WriteVec(ctx, ctx.gpr[5], o);
}

// PSVECSquareDistance(a, b) 0x8025F1C0 -> f1
extern "C" void AP_PSVECSquareDistance(CPUContext &ctx) {
  float a[3], b[3];
  ReadVec(ctx, ctx.gpr[3], a);
  ReadVec(ctx, ctx.gpr[4], b);
  const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
  ReturnFloat(ctx, d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}
