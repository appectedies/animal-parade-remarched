// Replacement textures (see hires_textures.h). Local addition for Harvest Moon: Animal Parade.
#include "runtime/hires_textures.h"
#include "runtime/looks.h"
#include "bc7decomp.h"
#include "runtime/config.h"
#include "runtime/mod_models.h"
#include "runtime/host.h"
#include <bc7enc.h>
#ifdef NWII_HAVE_BC7E
#include <bc7e_ispc.h>
#endif
#include <spng.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef __linux__
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
bool nwii_hitch_on();                            // core/prof.cpp: the hitch capture is on
void nwii_hitch_event(const std::string &what);  // ...an event for it

void nwii_forget_tex_mode(GLuint tex);  // gx/renderer_gl.cpp
namespace nwii::runtime::hle { extern uint64_t nwii_tex_objects_gen; }  // texture_cache_gl.cpp

namespace nwii::runtime::hle::hires {

namespace {

namespace fs = std::filesystem;

// compressed formats (EXT_texture_compression_s3tc, ARB_texture_compression_bptc)
constexpr GLenum kBC1 = 0x83F1, kBC2 = 0x83F2, kBC3 = 0x83F3, kBC7 = 0x8E8C;

enum class State { Unloaded, Loading, Ready, Failed };

struct Entry {
  std::string path;   // .png or .dds
  std::string cache;  // a PNG's compressed copy (BC7 .dds) in the texture cache: CacheStem; "" = none
  int pack = -1;      // which pack (-1: a mod's)
  bool sync = false;  // a mod's own texture: loaded when first drawn, no frame of the stand-in
  uint8_t cut = 0;    // alpha at or below this made fully transparent (AlphaCut: the original's format)
  State state = State::Unloaded;
  GLuint tex = 0;
  bool compressed = false;
  uint64_t bytes = 0;     // in video memory (with mipmaps)
  uint64_t last_use = 0;  // Pump count
  std::string name;       // its Dolphin name (lower case)
  int64_t look = -1;      // the player's colours (looks.h) it was painted for: their generation; -1 unpainted
  int8_t bc7 = -1;        // a DDS: BC7 (its picture can be decoded to paint on it), -1 not read yet
};

struct Level {
  int w, h;
  std::vector<uint8_t> data;
};
struct Image {
  int id = -1;
  GLenum format = 0;          // 0: RGBA8, one level (mipmaps are generated); else compressed
  std::vector<Level> levels;  // empty: the file couldn't be read
  bool upgrade = false;       // the compressed copy of an uncompressed texture already in use
};

struct Job {
  int id;
  std::string path, cache;  // cache: "" = no compressed copy
  bool paint = false;       // the player's colours painted on (looks.h): from the PNG, not kept compressed
  // (the workers don't read g_entries: it can grow, RightEye)
  uint8_t cut = 0;
  std::string name;
};

std::vector<Entry> g_entries;
std::unordered_map<std::string, int> g_by_name;
std::unordered_set<GLuint> g_hires_tex;
bool g_init = false;
uint64_t g_clock = 1, g_vram = 0, g_budget = 0;
uint64_t g_looked = 0, g_found = 0;  // NWII_HIRESLOG: textures looked up / replaced
std::string g_cache_dir;             // "" = no texture cache
std::string CacheFile(const std::string &stem, const std::string &png);  // (below)
// cached copies' names found ahead, in the background (host.h KeepsFilesOpen): CacheFile reads each PNG's start
std::mutex *g_names_mu = new std::mutex;
std::unordered_map<std::string, std::string> g_cache_names;

// worker threads: loading first, compressing for the cache when nothing waits to load
std::mutex *g_mu = new std::mutex;  // (never destroyed: workers may still wait on them at exit)
std::condition_variable *g_cv = new std::condition_variable;
std::deque<Job> g_load, g_compress;
std::vector<Image> g_done;
std::atomic<int> g_pending{0};
bool g_threads = false;

std::string Lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// How see-through the original could be. A replacement's partly transparent texels stand for the
// original's: where its format has on/off alpha only (CMPR: 0 or 255), an upscaled texture's soft
// edge below half (the original's cut) was fully transparent, and drawn with the game's
// "alpha > 0" cut-out and blending it showed almost nothing but still hid what was behind it (a
// building vanishing behind the Garmon Mine district's grass bank, user's screenshots
// 2026-11-23: the pack's bushes have alpha 1-31 in 30-48% of their texels, the originals 0 or
// 255). RGB5A3's smallest alpha is 32 of 255 and IA4's 17, so below half of that was 0 there.
// The format is the number ending the texture's name. NWII_TEXCUT=0: leave the alpha alone.
uint8_t AlphaCut(const std::string &name) {
  static const bool off = [] { const char *e = std::getenv("NWII_TEXCUT"); return e && std::atoi(e) == 0; }();
  const size_t u = name.rfind('_');
  if (off || u == std::string::npos || u + 1 >= name.size()) return 0;
  for (size_t i = u + 1; i < name.size(); ++i)
    if (name[i] < '0' || name[i] > '9') return 0;
  switch (std::atoi(name.c_str() + u + 1)) {
    case 14: return 127;  // CMPR
    case 5: return 15;    // RGB5A3
    case 2: return 8;     // IA4
    default: return 0;
  }
}

bool DecodePng(const std::string &path, Image &out, uint8_t cut = 0) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  spng_ctx *ctx = spng_ctx_new(0);
  bool ok = false;
  size_t size = 0;
  spng_ihdr ihdr;
  Level l{};
  if (ctx && !spng_set_png_file(ctx, f) && !spng_get_ihdr(ctx, &ihdr) &&
      !spng_decoded_image_size(ctx, SPNG_FMT_RGBA8, &size)) {
    l.data.resize(size);
    if (!spng_decode_image(ctx, l.data.data(), size, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS)) {
      l.w = (int)ihdr.width, l.h = (int)ihdr.height;
      ok = true;
      // Upscalers leave a faint alpha (1-7 of 255) where the original was fully transparent. The
      // game cuts out with "alpha > 0" in places (a hat's unused feathers are mapped onto an
      // empty part of its texture), so that haze was drawn as solid grey shapes: in a texture
      // that has fully transparent texels, the nearly transparent ones are made so too.
      // NWII_TEXFAINT=<n>: up to n instead of 7 (0 = leave the alpha alone).
      static const int faint = [] { const char *e = std::getenv("NWII_TEXFAINT"); return e ? std::atoi(e) : 7; }();
      const int below = std::max(faint, (int)cut);
      if (below > 0) {
        uint8_t *px = l.data.data();
        const size_t n = size / 4;
        size_t zero = 0;
        for (size_t i = 0; i < n; ++i) zero += px[4 * i + 3] == 0;
        if (zero * 200 >= n)
          for (size_t i = 0; i < n; ++i)
            if (px[4 * i + 3] <= below) px[4 * i + 3] = 0;
      }
    }
  }
  spng_ctx_free(ctx);
  std::fclose(f);
  out.format = 0;
  out.levels.clear();
  if (ok) out.levels.push_back(std::move(l));
  return ok;
}

// ---- DDS (block-compressed, with mipmaps)

uint32_t Le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
void PutLe32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
size_t LevelSize(GLenum fmt, int w, int h) {
  return (size_t)std::max(1, (w + 3) / 4) * std::max(1, (h + 3) / 4) * (fmt == kBC1 ? 8 : 16);
}

bool ReadDds(const std::string &path, Image &out) {
  std::vector<uint8_t> b;
  if (!nwii::runtime::host::ReadKeptWhole(path, b)) return false;
  if (b.size() < 128 || std::memcmp(b.data(), "DDS ", 4) || Le32(&b[4]) != 124) return false;
  const int h = (int)Le32(&b[12]), w = (int)Le32(&b[16]);
  const uint32_t mips = std::max(1u, Le32(&b[28]));
  const uint32_t fourcc = Le32(&b[84]);
  size_t pos = 128;
  GLenum fmt = 0;
  if (fourcc == Le32((const uint8_t *)"DXT1")) fmt = kBC1;
  else if (fourcc == Le32((const uint8_t *)"DXT3")) fmt = kBC2;
  else if (fourcc == Le32((const uint8_t *)"DXT5")) fmt = kBC3;
  else if (fourcc == Le32((const uint8_t *)"DX10") && b.size() >= 148) {
    const uint32_t dxgi = Le32(&b[128]);
    pos = 148;
    if (dxgi >= 70 && dxgi <= 72) fmt = kBC1;
    else if (dxgi >= 73 && dxgi <= 75) fmt = kBC2;
    else if (dxgi >= 76 && dxgi <= 78) fmt = kBC3;
    else if (dxgi >= 97 && dxgi <= 99) fmt = kBC7;
  }
  if (!fmt || w <= 0 || h <= 0) return false;
  out.format = fmt;
  out.levels.clear();
  int lw = w, lh = h;
  for (uint32_t i = 0; i < mips; ++i) {
    const size_t n = LevelSize(fmt, lw, lh);
    if (pos + n > b.size()) break;
    out.levels.push_back({lw, lh, std::vector<uint8_t>(b.begin() + pos, b.begin() + pos + n)});
    pos += n;
    if (lw == 1 && lh == 1) break;
    lw = std::max(1, lw / 2), lh = std::max(1, lh / 2);
  }
  return !out.levels.empty();
}

bool WriteDds(const std::string &path, const Image &img) {
  uint8_t hdr[148] = {};
  std::memcpy(hdr, "DDS ", 4);
  PutLe32(hdr + 4, 124);
  PutLe32(hdr + 8, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000);  // caps, height, width, format, mips, size
  PutLe32(hdr + 12, img.levels[0].h), PutLe32(hdr + 16, img.levels[0].w);
  PutLe32(hdr + 20, (uint32_t)img.levels[0].data.size());
  PutLe32(hdr + 28, (uint32_t)img.levels.size());
  PutLe32(hdr + 76, 32), PutLe32(hdr + 80, 0x4), std::memcpy(hdr + 84, "DX10", 4);
  PutLe32(hdr + 108, 0x1000 | 0x8 | 0x400000);  // texture, complex, mipmap
  PutLe32(hdr + 128, 98), PutLe32(hdr + 132, 3), PutLe32(hdr + 140, 1);  // BC7, 2D, one image
  // written under a temporary name first: a half-written file is never taken for a finished one
  const std::string tmp = path + ".tmp" + std::to_string(std::hash<std::thread::id>()(std::this_thread::get_id()));
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f) return false;
    f.write((const char *)hdr, sizeof hdr);
    for (const Level &l : img.levels) f.write((const char *)l.data.data(), (std::streamsize)l.data.size());
    if (!f) return false;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  if (ec) fs::remove(tmp, ec);
  return !ec;
}

// Fully transparent texels still hold a colour (often blue in texture packs). BC7 blends a
// block's two colours for the texels in between, so with a transparent end the half-transparent
// edge texels came out half blue - and the game blends billboards, leaves and wings over the sky:
// a blue, noisy fringe, worst at a distance (small mip levels are mostly edge). So before
// compressing, transparent texels take the colour of the visible ones around them: a pyramid of
// alpha-weighted averages ("pull"), then each empty texel takes its parent's ("push").
void FillTransparent(Level &l) {
  struct L { int w, h; std::vector<float> c, wt; };
  std::vector<L> pyr;
  {
    L b{l.w, l.h, std::vector<float>((size_t)l.w * l.h * 3), std::vector<float>((size_t)l.w * l.h)};
    bool any = false;
    for (size_t i = 0; i < (size_t)l.w * l.h; ++i) {
      const float a = l.data[i * 4 + 3] ? 1.f : 0.f;
      any |= a == 0.f;
      b.wt[i] = a;
      for (int k = 0; k < 3; ++k) b.c[i * 3 + k] = l.data[i * 4 + k] * a;
    }
    if (!any) return;
    pyr.push_back(std::move(b));
  }
  while (pyr.back().w > 1 || pyr.back().h > 1) {
    const L &p = pyr.back();
    L n{std::max(1, p.w / 2), std::max(1, p.h / 2), {}, {}};
    n.c.assign((size_t)n.w * n.h * 3, 0.f), n.wt.assign((size_t)n.w * n.h, 0.f);
    for (int y = 0; y < p.h; ++y)
      for (int x = 0; x < p.w; ++x) {
        const size_t j = (size_t)std::min(y / 2, n.h - 1) * n.w + std::min(x / 2, n.w - 1), i = (size_t)y * p.w + x;
        n.wt[j] += p.wt[i];
        for (int k = 0; k < 3; ++k) n.c[j * 3 + k] += p.c[i * 3 + k];
      }
    pyr.push_back(std::move(n));
  }
  for (size_t li = pyr.size(); li-- > 0;) {
    L &c = pyr[li];
    for (size_t i = 0; i < (size_t)c.w * c.h; ++i) {
      if (c.wt[i] > 0) {
        for (int k = 0; k < 3; ++k) c.c[i * 3 + k] /= c.wt[i];
      } else if (li + 1 < pyr.size()) {
        const L &p = pyr[li + 1];
        const size_t j = (size_t)std::min((int)(i / c.w) / 2, p.h - 1) * p.w + std::min((int)(i % c.w) / 2, p.w - 1);
        for (int k = 0; k < 3; ++k) c.c[i * 3 + k] = p.c[j * 3 + k];
      } else {
        for (int k = 0; k < 3; ++k) c.c[i * 3 + k] = 128.f;
      }
    }
  }
  for (size_t i = 0; i < (size_t)l.w * l.h; ++i)
    if (!l.data[i * 4 + 3])
      for (int k = 0; k < 3; ++k) l.data[i * 4 + k] = (uint8_t)std::lround(pyr[0].c[i * 3 + k]);
}

// The next mipmap level: 2x2 box averages. (Cut-outs take their alpha from the full size in the
// shaders - tev_shader_gen.cpp - so the smaller levels' alpha only serves blended drawing.)
Level NextMip(const Level &cur) {
  Level next{std::max(1, cur.w / 2), std::max(1, cur.h / 2), {}};
  next.data.resize((size_t)next.w * next.h * 4);
  for (int y = 0; y < next.h; ++y)
    for (int x = 0; x < next.w; ++x) {
      const int x0 = std::min(2 * x, cur.w - 1), x1 = std::min(2 * x + 1, cur.w - 1);
      const int y0 = std::min(2 * y, cur.h - 1), y1 = std::min(2 * y + 1, cur.h - 1);
      const size_t i00 = (size_t)y0 * cur.w + x0, i10 = (size_t)y0 * cur.w + x1, i01 = (size_t)y1 * cur.w + x0, i11 = (size_t)y1 * cur.w + x1;
      const size_t o = (size_t)y * next.w + x;
      for (int ch = 0; ch < 4; ++ch) {
        auto at = [&](size_t i) { return (int)cur.data[i * 4 + ch]; };
        next.data[o * 4 + ch] = (uint8_t)((at(i00) + at(i10) + at(i01) + at(i11) + 2) >> 2);
      }
    }
  return next;
}
// an uncompressed replacement's mipmap chain (filled as for the cache: see FillTransparent)
void MakeMips(Image &img) {
  if (img.format || img.levels.size() != 1) return;
  FillTransparent(img.levels[0]);
  while (img.levels.back().w > 1 || img.levels.back().h > 1) img.levels.push_back(NextMip(img.levels.back()));
}

// BC7 with a mip chain (box filtered) from one RGBA level.
// Encoder: bc7e when built with it (NWII_HAVE_BC7E), else bc7enc. bc7enc never uses BC7's modes
// with a separate alpha channel (4 and 5 with 3-bit alpha indices), so a transparent edge shares
// 16 steps with the colour and comes out ragged; measured on 88 textures of an HD pack, the
// edge blocks' alpha error fell from 2.03 to 0.85 (texels off by more than 16: 3853 -> 28;
// invisible texels made visible: 30177 -> 3970) with bc7e "basic", and the colour error too
// (1.71 -> 1.24). Its slower presets gained little (0.81) at 2-10 times the time.
Image CompressBc7(const Level &src) {
  static std::once_flag once;
  std::call_once(once, [] {
#ifdef NWII_HAVE_BC7E
    ispc::bc7e_compress_block_init();
#else
    bc7enc_compress_block_init();
#endif
  });
#ifdef NWII_HAVE_BC7E
  ispc::bc7e_compress_block_params params;
  ispc::bc7e_compress_block_params_init_basic(&params, true);
  std::vector<uint32_t> batch_px;  // the level's blocks that are not fully transparent
  std::vector<uint64_t> batch_out;
  std::vector<uint8_t *> batch_dst;
#else
  bc7enc_compress_block_params params;
  bc7enc_compress_block_params_init(&params);
#endif
  Image out;
  out.format = kBC7;
  Level cur = src;
  FillTransparent(cur);
  for (;;) {
    Level c{cur.w, cur.h, std::vector<uint8_t>(LevelSize(kBC7, cur.w, cur.h))};
    const int bw = std::max(1, (cur.w + 3) / 4), bh = std::max(1, (cur.h + 3) / 4);
    uint8_t px[64];
    for (int by = 0; by < bh; ++by)
      for (int bx = 0; bx < bw; ++bx) {
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) {
            const int sx = std::min(bx * 4 + x, cur.w - 1), sy = std::min(by * 4 + y, cur.h - 1);
            std::memcpy(px + (y * 4 + x) * 4, &cur.data[((size_t)sy * cur.w + sx) * 4], 4);
          }
        uint8_t *block = &c.data[((size_t)by * bw + bx) * 16];
        // A fully transparent block is written by hand, exactly transparent: the encoder's
        // modes with a shared low bit gave such blocks an alpha of 1-16, and where the game cuts
        // out with "alpha > 0" they were drawn (solid shapes in a texture's empty parts).
        // Mode 5: both colour ends the block's average (7 bits each), alpha ends 0, indices 0.
        bool empty = true;
        for (int i = 0; i < 16 && empty; ++i) empty = px[i * 4 + 3] == 0;
        if (empty) {
          uint32_t sum[3] = {0, 0, 0};
          for (int i = 0; i < 16; ++i)
            for (int k = 0; k < 3; ++k) sum[k] += px[i * 4 + k];
          std::memset(block, 0, 16);
          int bit = 0;
          auto put = [&](uint32_t v, int n) {
            for (int i = 0; i < n; ++i, ++bit)
              if (v >> i & 1) block[bit >> 3] |= (uint8_t)(1 << (bit & 7));
          };
          put(1u << 5, 6), put(0, 2);  // mode 5, no rotation
          for (int k = 0; k < 3; ++k) {
            const uint32_t v = (sum[k] + 8) / 16 >> 1;
            put(v, 7), put(v, 7);
          }
          continue;  // (alpha ends and all indices: 0)
        }
#ifdef NWII_HAVE_BC7E
        const size_t at = batch_px.size();
        batch_px.resize(at + 16);
        std::memcpy(&batch_px[at], px, 64);
        batch_dst.push_back(block);
#else
        bc7enc_compress_block(block, px, &params);
#endif
      }
#ifdef NWII_HAVE_BC7E
    if (!batch_dst.empty()) {
      batch_out.resize(batch_dst.size() * 2);
      ispc::bc7e_compress_blocks((uint32_t)batch_dst.size(), batch_out.data(), batch_px.data(), &params);
      for (size_t i = 0; i < batch_dst.size(); ++i) std::memcpy(batch_dst[i], &batch_out[i * 2], 16);
      batch_px.clear(), batch_dst.clear();
    }
#endif
    out.levels.push_back(std::move(c));
    if (cur.w == 1 && cur.h == 1) break;
    Level next = NextMip(cur);
    cur = std::move(next);
  }
  return out;
}

bool IsDds(const std::string &path) { return path.size() > 4 && Lower(path.substr(path.size() - 4)) == ".dds"; }

// ---- the player's colours (looks.h): painted on a full-size RGBA8 picture, from the PNG or a BC7 DDS
// (a Steam Deck copy of a pack has only those), then mipmapped; never kept compressed

bool PaintableDds(Entry &e) {
  if (e.bc7 < 0) {
    std::ifstream f(e.path, std::ios::binary);
    uint8_t h[148] = {};
    f.read((char *)h, sizeof h);
    e.bc7 = f.gcount() == (std::streamsize)sizeof h && !std::memcmp(h, "DDS ", 4) && Le32(&h[84]) == Le32((const uint8_t *)"DX10") &&
            Le32(&h[128]) >= 97 && Le32(&h[128]) <= 99;
  }
  return e.bc7 > 0;
}

bool Paintable(Entry &e) { return (!IsDds(e.path) || PaintableDds(e)) && looks::Wants(e.name); }

bool DecodeToPaint(const std::string &path, Image &img, uint8_t cut) {
  if (!IsDds(path)) return DecodePng(path, img, cut);
  Image d;
  if (!ReadDds(path, d) || d.format != kBC7 || d.levels.empty()) return false;
  const Level &l = d.levels[0];
  Level out{l.w, l.h, std::vector<uint8_t>((size_t)l.w * l.h * 4)};
  const int bw = (l.w + 3) / 4, bh = (l.h + 3) / 4;
  for (int by = 0; by < bh; ++by)
    for (int bx = 0; bx < bw; ++bx) {
      bc7decomp::color_rgba px[16];
      bc7decomp::unpack_bc7(&l.data[((size_t)by * bw + bx) * 16], px);
      for (int y = 0; y < 4 && by * 4 + y < l.h; ++y)
        for (int x = 0; x < 4 && bx * 4 + x < l.w; ++x)
          std::memcpy(&out.data[(((size_t)by * 4 + y) * l.w + bx * 4 + x) * 4], &px[y * 4 + x], 4);
    }
  img.format = 0;
  img.levels.clear();
  img.levels.push_back(std::move(out));
  return true;
}

// ---- workers

void Worker() {
  nwii::runtime::host::BackgroundThread();  // behind the game's own threads (a Steam Deck has 4 cores)
  for (;;) {
    Job job;
    bool compress;
    {
      std::unique_lock<std::mutex> lk(*g_mu);
      g_cv->wait(lk, [] { return !g_load.empty() || !g_compress.empty(); });
      compress = g_load.empty();
      auto &q = compress ? g_compress : g_load;
      job = std::move(q.front());
      q.pop_front();
    }
    Image img{job.id};
    const auto ld0 = std::chrono::steady_clock::now();
    const std::string stem = job.cache;
    job.cache = CacheFile(job.cache, job.path);
    if (compress) {
      // the cache's copy: replaces the uncompressed texture in this run too
      if (DecodePng(job.path, img, job.cut)) {
        img = CompressBc7(img.levels[0]);
        img.id = job.id, img.upgrade = true;
        if (!WriteDds(job.cache, img)) std::cout << "[HiresTex] can't write " << job.cache << std::endl;
      }
    } else if (job.paint) {
      if (!DecodeToPaint(job.path, img, job.cut)) std::cout << "[HiresTex] can't read " << job.path << std::endl;
      else looks::Paint(job.name, img.levels[0].w, img.levels[0].h, img.levels[0].data.data()), MakeMips(img);
    } else if (IsDds(job.path)) {
      if (!ReadDds(job.path, img)) std::cout << "[HiresTex] can't read " << job.path << " (BC1/BC2/BC3/BC7 DDS only)" << std::endl;
    } else if (job.cache.empty() || !ReadDds(job.cache, img)) {
      if (!DecodePng(job.path, img, job.cut)) std::cout << "[HiresTex] can't read " << job.path << std::endl;
      else MakeMips(img);
      if (!img.levels.empty() && !job.cache.empty()) {
        std::lock_guard<std::mutex> lk(*g_mu);
        g_compress.push_back({job.id, job.path, stem, false, job.cut});
        ++g_pending;
      }
    }
    {
      if (nwii_hitch_on())  // (hitch capture: an HD texture read from disk, on a worker thread)
        nwii_hitch_event(std::string(compress ? "HD texture compressed " : "HD texture loaded ") + fs::path(job.path).filename().string() + " (" +
                         std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ld0).count()) + " ms)");
    }
    std::lock_guard<std::mutex> lk(*g_mu);
    g_done.push_back(std::move(img));
  }
}

void StartThreads() {
  if (g_threads) return;
  g_threads = true;
  unsigned cpus = std::thread::hardware_concurrency();
#ifdef __linux__
  // the CPUs this process may use (fewer when it is pinned to some)
  cpu_set_t set;
  if (!sched_getaffinity(0, sizeof set, &set)) cpus = (unsigned)CPU_COUNT(&set);
#endif
  const unsigned n = std::clamp(cpus / 4, 1u, 4u);
  for (unsigned i = 0; i < n; ++i) std::thread(Worker).detach();
}

// ---- video memory

bool Supported(GLenum fmt) {
  static const bool s3tc = SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc");
  static const bool bptc = SDL_GL_ExtensionSupported("GL_ARB_texture_compression_bptc");
  return fmt == 0 || (fmt == kBC7 ? bptc : s3tc);
}

void Release(Entry &e) {
  ++nwii_tex_objects_gen;
  nwii_forget_tex_mode(e.tex);
  g_hires_tex.erase(e.tex);
  glDeleteTextures(1, &e.tex);
  g_vram -= e.bytes;
  e.tex = 0, e.bytes = 0;
}

// least recently used replacements go first, never one used this batch
void MakeRoom(uint64_t need) {
  if (g_vram + need <= g_budget) return;
  std::vector<int> ready;
  for (int i = 0; i < (int)g_entries.size(); ++i)
    if (g_entries[i].state == State::Ready && g_entries[i].last_use < g_clock) ready.push_back(i);
  std::sort(ready.begin(), ready.end(), [](int a, int b) { return g_entries[a].last_use < g_entries[b].last_use; });
  for (int i : ready) {
    if (g_vram + need <= g_budget) break;
    Release(g_entries[i]);
    g_entries[i].state = State::Unloaded;
  }
}

void Upload(Image &img) {
  Entry &e = g_entries[img.id];
  if (img.upgrade && (e.state != State::Ready || e.compressed)) return;  // (dropped meanwhile)
  if (img.levels.empty() || !Supported(img.format)) {
    if (!img.levels.empty()) std::cout << "[HiresTex] this graphics driver can't show the format of " << e.path << std::endl;
    if (!img.upgrade) e.state = State::Failed;
    return;
  }
  uint64_t bytes = 0;
  for (const Level &l : img.levels) bytes += l.data.size();
  if (!img.format && img.levels.size() == 1) bytes = bytes * 4 / 3;
  if (img.upgrade) Release(e);
  MakeRoom(bytes);
  GLuint tex;
  glGenTextures(1, &tex);
  ++nwii_tex_objects_gen;  // (binds it to the active unit)
  glBindTexture(GL_TEXTURE_2D, tex);
  if (!img.format) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    for (size_t i = 0; i < img.levels.size(); ++i) {
      const Level &l = img.levels[i];
      glTexImage2D(GL_TEXTURE_2D, (GLint)i, GL_RGBA8, l.w, l.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, l.data.data());
    }
    if (img.levels.size() == 1) glGenerateMipmap(GL_TEXTURE_2D);  // (a 1x1 texture, or levels not made)
    else glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)img.levels.size() - 1);
  } else {
    for (size_t i = 0; i < img.levels.size(); ++i) {
      const Level &l = img.levels[i];
      glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)i, img.format, l.w, l.h, 0, (GLsizei)l.data.size(), l.data.data());
    }
    // (a file without the smallest mipmaps stops at what it has)
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)img.levels.size() - 1);
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  // NWII_HIRESMAXLEVEL=<n>: replacements use mipmap levels 0..n only (0: the full size alone; tests)
  if (const char *ml = std::getenv("NWII_HIRESMAXLEVEL")) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, std::atoi(ml));
  static const bool aniso = SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") ||
                            SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic");
  if (aniso) glTexParameterf(GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, 16.0f);
  nwii_forget_tex_mode(tex);
  e.tex = tex, e.bytes = bytes, e.state = State::Ready, e.compressed = img.format != 0;
  g_vram += bytes;
  g_hires_tex.insert(tex);
}

// ---- packs

std::string Home(std::string p) { return nwii::runtime::host::ExpandHome(p); }

// A PNG's place in the cache. Entries hold a stem ("<cache>/<texture name>_<file size>_<version>"); the file
// name adds a hash of the PNG's first 64 KB, so an edited PNG gets a new copy, and the same pack on
// another machine (another folder, other file times) finds the same copies.
// (the version changes when the compressed copies are made differently: older ones are not used;
// v2: transparent texels filled before compressing; v3: faint alpha made transparent, DecodePng;
// v4: fully transparent blocks exactly so; v5: made with bc7e - a build without it keeps v4)
#ifdef NWII_HAVE_BC7E
constexpr const char *kCacheVersion = "v5";
#else
constexpr const char *kCacheVersion = "v4";
#endif
std::string CacheStem(const std::string &name, uint64_t size, uint8_t cut = 0) {
  if (g_cache_dir.empty()) return "";
  char tail[40];
  // (_c<n>: made with AlphaCut n)
  if (cut) std::snprintf(tail, sizeof tail, "_%llx_%s_c%u", (unsigned long long)size, kCacheVersion, (unsigned)cut);
  else std::snprintf(tail, sizeof tail, "_%llx_%s", (unsigned long long)size, kCacheVersion);
  return g_cache_dir + "/" + name + tail;
}
std::string CacheFile(const std::string &stem, const std::string &png) {
  if (stem.empty()) return "";
  {
    std::lock_guard<std::mutex> lk(*g_names_mu);
    if (auto it = g_cache_names.find(stem + "|" + png); it != g_cache_names.end()) return it->second;
  }
  std::vector<char> head(64 * 1024);
  std::ifstream f(png, std::ios::binary);
  f.read(head.data(), (std::streamsize)head.size());
  char tail[24];
  std::snprintf(tail, sizeof tail, "_%016llx.dds", (unsigned long long)XXH64(head.data(), (size_t)f.gcount(), 0));
  return stem + tail;
}

// a pack file under a texture's readable name (texture_names.cpp), found once all packs are read
struct Readable {
  std::string rel;  // its path in the pack, lower case, without the extension
  fs::path path;
  uint64_t size;
  int pack;
};
std::vector<Readable> g_readable;

bool Add(const std::string &name, const fs::path &p, uint64_t file_size, int pack) {
  const std::string ext = Lower(p.extension().string());
  // a later pack wins; within one pack a DDS wins over a PNG of the same name
  auto it = g_by_name.find(name);
  if (it != g_by_name.end()) {
    const Entry &old = g_entries[it->second];
    if (old.pack > pack || (old.pack == pack && (IsDds(old.path) || ext != ".dds"))) return false;
  }
  Register(name, p.string());
  Entry &e = g_entries[g_by_name[name]];
  e.sync = false, e.pack = pack;
  if (ext == ".png") e.cache = CacheStem(name, file_size, e.cut);
  return true;
}

bool AddFile(const fs::directory_entry &de, int pack, const fs::path &dir) {
  const fs::path &p = de.path();
  const std::string stem = p.stem().string(), ext = Lower(p.extension().string());
  if (ext != ".png" && ext != ".dds") return false;
  std::error_code ec;
  if (stem.rfind("tex1_", 0) != 0) {
    std::string rel = Lower(fs::relative(p, dir, ec).generic_string());
    if (ec) return false;
    rel.erase(rel.size() - ext.size());
    g_readable.push_back({rel, p, de.file_size(ec), pack});
    return false;  // (counted once matched)
  }
  if (stem.find("_mip") != std::string::npos || stem.find("_arb") != std::string::npos) return false;
  std::string name = Lower(stem.substr(5));
  // "<w>x<h>_m_..." (the texture has mipmaps): the same texture here
  const size_t us = name.find('_');
  if (us != std::string::npos && name.compare(us, 3, "_m_") == 0) name.erase(us, 2);
  return Add(name, p, de.file_size(ec), pack);
}

// the pack files under readable names: each takes the Dolphin name of the game texture it names
void AddReadable(std::vector<size_t> &per_pack) {
  if (g_readable.empty()) return;
  const std::string files = Config::get().game_dir + "/files";
  std::unordered_map<std::string, std::string> index;
  for (auto &[name, dolphin] : ReadableNames(files, g_cache_dir)) index.emplace(Lower(name), dolphin);
  // (the same order every run: when two files name one texture, the first in a pack wins)
  std::sort(g_readable.begin(), g_readable.end(), [](const Readable &a, const Readable &b) {
    return a.pack != b.pack ? a.pack < b.pack : a.path < b.path;
  });
  std::vector<std::string> unknown;
  for (const Readable &r : g_readable) {
    auto it = index.find(r.rel);
    if (it == index.end()) {
      unknown.push_back(r.path.string());
      continue;
    }
    per_pack[r.pack] += Add(it->second, r.path, r.size, r.pack);
  }
  if (!unknown.empty()) {
    std::cout << "[HiresTex] " << unknown.size() << " pack files name no game texture";
    if (index.empty()) std::cout << " (the game's files weren't found in " << files << ")";
    std::cout << ", e.g. " << unknown[0] << std::endl;
    if (std::getenv("NWII_HIRESLOG"))
      for (const std::string &u : unknown) std::cout << "[HiresTex]   " << u << std::endl;
  }
  g_readable.clear();
}

// NWII_TEXCACHE_BUILD=1: compress every pack PNG that has no cached copy yet, on all cores;
// NWII_TEXCACHE_BUILD=count only says how many ("[HiresTex] to compress: N"). (A release's launcher
// runs these with NWII_HEADLESS=1 before starting the game, so a slow CPU, e.g. a Steam Deck's, doesn't
// compress them while the game plays.) Once none are left, a done_<state> file in the cache says so for
// this set of PNGs (paths, sizes, times), so the next count needn't read them all.
void BuildCache(bool count_only) {
  uint64_t state = XXH64(kCacheVersion, std::strlen(kCacheVersion), 0);
  for (const Entry &e : g_entries) {
    if (e.cache.empty()) continue;
    std::error_code ec;
    const auto t = (long long)fs::last_write_time(e.path, ec).time_since_epoch().count();
    const std::string key = e.path + "\n" + e.cache + "\n" + std::to_string(t) + "\n";
    state = XXH64(key.data(), key.size(), state);
  }
  char name[40];
  std::snprintf(name, sizeof name, "/done_%016llx", (unsigned long long)state);
  const std::string done_file = g_cache_dir + name;
  if (fs::exists(done_file)) {
    std::printf("[HiresTex] to compress: 0\n");
    return;
  }
  std::vector<std::pair<int, std::string>> todo;  // (entry, cache file)
  for (int i = 0; i < (int)g_entries.size(); ++i)
    if (!g_entries[i].cache.empty())
      if (std::string f = CacheFile(g_entries[i].cache, g_entries[i].path); !fs::exists(f)) todo.push_back({i, f});
  std::printf("[HiresTex] to compress: %zu\n", todo.size());
  std::fflush(stdout);
  if (count_only) {
    if (todo.empty()) std::ofstream{done_file};
    return;
  }
  std::cout << "[HiresTex] compressing " << todo.size() << " textures into " << g_cache_dir << std::endl;
  std::atomic<size_t> next{0}, done{0};
  const size_t step = std::max<size_t>(1, todo.size() / 200);
  std::mutex print_mu;
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
    threads.emplace_back([&] {
      for (size_t k; (k = next++) < todo.size();) {
        const Entry &e = g_entries[todo[k].first];
        Image img;
        if (DecodePng(e.path, img, e.cut)) WriteDds(todo[k].second, CompressBc7(img.levels[0]));
        else std::cout << "[HiresTex] can't read " << e.path << std::endl;
        const size_t d = ++done;
        if (d % step == 0 || d == todo.size()) {  // (progress lines: a launcher's progress window reads them)
          std::lock_guard<std::mutex> l(print_mu);
          std::printf("[HiresTex] %zu / %zu (%.0f s)\n", d, todo.size(),
                      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
          std::fflush(stdout);
        }
      }
    });
  for (auto &t : threads) t.join();
  std::ofstream{done_file};   // (a PNG that can't be read isn't tried again: the game can't use it either)
}

}  // namespace

void Register(const std::string &name, const std::string &png) {
  auto [it, added] = g_by_name.emplace(Lower(name), (int)g_entries.size());
  if (added) g_entries.push_back({});
  Entry &e = g_entries[it->second];
  e.name = Lower(name);
  e.path = png;
  e.sync = true, e.pack = -1;
  e.cut = AlphaCut(name);
  std::error_code ec;
  // (a mod's stand-in names change between runs; its PNG's path doesn't)
  const std::string where = fs::absolute(png, ec).string();
  char key[24];
  std::snprintf(key, sizeof key, "mod_%016llx", (unsigned long long)XXH64(where.data(), where.size(), 0));
  e.cache = IsDds(png) ? "" : CacheStem(key, fs::file_size(png, ec), e.cut);
}

void Init() {
  if (g_init) return;
  g_init = true;
  // [textures] packs, then the enabled mods' packs ("texture_pack" in mod.json: mod_models.h);
  // NWII_TEXPACK=<folder>[:<folder>...] in place of both, 0 for none
  std::vector<std::string> packs = Config::get().texture_packs;
  if (const std::string mods = Config::get().mods_folder; !mods.empty() && !std::getenv("NWII_TEXPACK") &&
                                                           !(std::getenv("NWII_MODS") && !std::strcmp(std::getenv("NWII_MODS"), "0")))
    for (const auto &p : nwii::runtime::mods::models::TexturePacks(Home(mods))) packs.push_back(p);
  if (const char *env = std::getenv("NWII_TEXPACK")) {
    packs.clear();
    std::string s = env;
    for (size_t a = 0; a <= s.size();) {
      size_t b = s.find(':', a);
      if (b == std::string::npos) b = s.size();
      if (b > a && s.substr(a, b - a) != "0") packs.push_back(s.substr(a, b - a));
      a = b + 1;
    }
  }
  g_budget = (uint64_t)std::max(256, Config::get().texture_vram_mb) << 20;
  std::string cache = Config::get().texture_cache;
  if (const char *env = std::getenv("NWII_TEXCACHE")) cache = env;
  if (cache == "default") cache = nwii::runtime::host::Utf8(nwii::runtime::host::CacheHome() / "nwii-animal-parade" / "textures");
  if (!cache.empty() && cache != "0") {
    std::error_code ec;
    g_cache_dir = Home(cache);
    fs::create_directories(g_cache_dir, ec);
    if (ec) std::cout << "[HiresTex] no texture cache: can't make " << g_cache_dir << std::endl, g_cache_dir.clear();
  }
  std::vector<size_t> found(packs.size());
  for (int k = 0; k < (int)packs.size(); ++k) {
    const std::string dir = Home(packs[k]);
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
      if (it->is_regular_file()) found[k] += AddFile(*it, k, dir);
    if (ec) std::cout << "[HiresTex] can't read the texture pack " << dir << ": " << ec.message() << std::endl;
  }
  AddReadable(found);
  for (int k = 0; k < (int)packs.size(); ++k) std::cout << "[HiresTex] " << Home(packs[k]) << ": " << found[k] << " textures" << std::endl;
  if (std::getenv("NWII_TEXCACHE_BUILD")) {
    if (g_cache_dir.empty()) std::cout << "[HiresTex] the texture cache is off" << std::endl;
    else BuildCache(std::strcmp(std::getenv("NWII_TEXCACHE_BUILD"), "count") == 0);
    std::exit(0);
  }
  if (nwii::runtime::host::KeepsFilesOpen()) {
    std::vector<std::function<void()>> work;
    for (const Entry &e : g_entries)
      work.push_back([stem = e.cache, path = e.path] {
        const std::string file = IsDds(path) ? path : CacheFile(stem, path);
        char c;
        if (file.empty() || nwii::runtime::host::ReadKept(file, 0, &c, 1) < 0 || IsDds(path)) return;
        std::lock_guard<std::mutex> lk(*g_names_mu);
        g_cache_names.emplace(stem + "|" + path, file);
      });
    nwii::runtime::host::InBackground(std::move(work));
  }
}

bool Any() { return !g_entries.empty(); }

std::string Name(uint32_t w, uint32_t h, uint32_t format, const uint8_t *data, uint32_t size,
                 const uint8_t *tlut, uint32_t tlut_entries) {
  // a paletted texture's name hashes only the palette entries it uses (lowest to highest index)
  uint32_t lo = 0, hi = 0;
  if (tlut_entries) {
    lo = 0xFFFF;
    if (format == 8)
      for (uint32_t i = 0; i < size; ++i)
        lo = std::min({lo, (uint32_t)data[i] >> 4, (uint32_t)data[i] & 15u}),
        hi = std::max({hi, (uint32_t)data[i] >> 4, (uint32_t)data[i] & 15u});
    else if (format == 9)
      for (uint32_t i = 0; i < size; ++i) lo = std::min(lo, (uint32_t)data[i]), hi = std::max(hi, (uint32_t)data[i]);
    else
      for (uint32_t i = 0; i + 1 < size; i += 2) {
        const uint32_t v = (uint32_t)(data[i] << 8 | data[i + 1]) & 0x3FFF;
        lo = std::min(lo, v), hi = std::max(hi, v);
      }
    if (lo > hi) lo = hi = 0;
  }
  char buf[96];
  const unsigned long long th = XXH64(data, size, 0);
  if (tlut_entries) {
    const unsigned long long ph = XXH64(tlut + 2 * lo, 2 * (hi + 1 - lo), 0);
    std::snprintf(buf, sizeof buf, "%ux%u_%016llx_%016llx_%u", w, h, th, ph, format);
  } else {
    std::snprintf(buf, sizeof buf, "%ux%u_%016llx_%u", w, h, th, format);
  }
  return buf;
}

std::string ReadableOf(const std::string &dolphin_name) {
  static std::unordered_map<std::string, std::string> rev;
  static bool built = false;
  if (!built) {
    built = true;
    for (auto &[name, dolphin] : ReadableNames(Config::get().game_dir + "/files", g_cache_dir)) {
      auto it = rev.find(dolphin);
      // (a named texture before a numbered one, then the shortest name, as apmod's pack-export)
      auto rank = [](const std::string &n) {
        const std::string last = n.substr(n.rfind('/') + 1);
        const bool num = !last.empty() && std::all_of(last.begin(), last.end(), ::isdigit);
        return std::make_tuple(num, n.rfind("cg_la/", 0) == 0, n.size(), n);
      };
      if (it == rev.end() || rank(name) < rank(it->second)) rev[dolphin] = name;
    }
  }
  auto it = rev.find(dolphin_name);
  return it == rev.end() ? "" : it->second;
}

int Find(uint32_t w, uint32_t h, uint32_t format, const uint8_t *data, uint32_t size, const uint8_t *tlut,
         uint32_t tlut_entries) {
  if (g_entries.empty() || !data) return -1;
  const std::string name = Name(w, h, format, data, size, tlut, tlut_entries);
  ++g_looked;
  static const bool log = std::getenv("NWII_HIRESLOG") != nullptr;
  if (log && g_looked <= 400) std::printf("[HiresTex] %s %s\n", name.c_str(), g_by_name.count(name) ? "replaced" : "-");
  auto it = g_by_name.find(name);
  if (it == g_by_name.end() && tlut_entries) {
    // "<w>x<h>_<texhash>_$_<format>": any palette
    const size_t b = name.find('_', name.find('_') + 1), c = name.rfind('_');
    it = g_by_name.find(name.substr(0, b) + "_$" + name.substr(c));
  }
  if (it == g_by_name.end()) return -1;
  ++g_found;
  // (a DDS that can't be painted: the game's own texture, painted, shows instead)
  if (Entry &e = g_entries[it->second]; IsDds(e.path) && !PaintableDds(e) && looks::Wants(e.name)) return -1;
  return g_entries[it->second].state == State::Failed ? -1 : it->second;
}

int RightEye(int id) {
  if (id < 0) return -1;
  static std::unordered_map<int, int> made;
  if (auto it = made.find(id); it != made.end()) return it->second;
  if (IsDds(g_entries[id].path) && !PaintableDds(g_entries[id])) return made[id] = -1;
  Entry e;
  e.path = g_entries[id].path, e.pack = g_entries[id].pack, e.cut = g_entries[id].cut;
  e.name = g_entries[id].name + looks::kRightEye;
  g_entries.push_back(std::move(e));
  return made[id] = (int)g_entries.size() - 1;
}

GLuint Get(int id) {
  Entry &e = g_entries[id];
  e.last_use = g_clock;
  // the player's textures (looks.h): loaded again when the colours change (the game's own texture,
  // painted too, shows meanwhile)
  const bool paint = Paintable(e);
  if (e.state == State::Ready && (paint ? e.look != (int64_t)looks::Generation() : e.look >= 0)) {
    Release(e);
    e.state = State::Unloaded;
  }
  if (e.state == State::Ready) return e.tex;
  if (e.state != State::Unloaded) return 0;
  if (paint) {
    e.look = looks::Generation();
    StartThreads();
    e.state = State::Loading;
    {
      std::lock_guard<std::mutex> lk(*g_mu);
      g_load.push_back({id, e.path, "", true, e.cut, e.name});
    }
    ++g_pending;
    g_cv->notify_one();
    return 0;
  }
  e.look = -1;
  // the cache only holds BC7, which older drivers may lack
  const std::string cache = Supported(kBC7) ? e.cache : "";
  if (e.sync) {
    Image img{id};
    const std::string file = CacheFile(cache, e.path);
    if (IsDds(e.path) ? ReadDds(e.path, img) : (!file.empty() && ReadDds(file, img)) || DecodePng(e.path, img, e.cut)) {
      MakeMips(img);  // (an uncompressed one: its mipmaps as the workers make them)
      Upload(img);
      if (!e.compressed && !cache.empty() && e.state == State::Ready) {
        StartThreads();
        {
          std::lock_guard<std::mutex> lk(*g_mu);
          g_compress.push_back({id, e.path, cache, false, e.cut});
        }
        ++g_pending;
        g_cv->notify_one();
      }
    } else {
      std::cout << "[HiresTex] can't read " << e.path << std::endl;
      e.state = State::Failed;
    }
    return e.state == State::Ready ? e.tex : 0;
  }
  StartThreads();
  e.state = State::Loading;
  {
    std::lock_guard<std::mutex> lk(*g_mu);
    g_load.push_back({id, e.path, cache, false, e.cut});
  }
  ++g_pending;
  g_cv->notify_one();
  return 0;
}

void Pump() {
  ++g_clock;
  static const bool log = std::getenv("NWII_HIRESLOG") != nullptr;
  if (log && g_clock % 1200 == 0) {
    int ready = 0, packed = 0;
    for (const Entry &e : g_entries) ready += e.state == State::Ready, packed += e.state == State::Ready && e.compressed;
    std::printf("[HiresTex] %llu textures looked up, %llu replaced; %d loaded, %d of them compressed (%llu MB)\n",
                (unsigned long long)g_looked, (unsigned long long)g_found, ready, packed,
                (unsigned long long)(g_vram >> 20));
  }
  if (!g_pending.load(std::memory_order_relaxed)) return;
  std::vector<Image> done;
  {
    std::lock_guard<std::mutex> lk(*g_mu);
    done.swap(g_done);
  }
  const auto up0 = std::chrono::steady_clock::now();
  size_t uploaded = 0, bytes = 0;
  for (Image &img : done) {
    --g_pending;
    Entry &e = g_entries[img.id];
    if (img.upgrade || e.state == State::Loading) {
      for (const auto &l : img.levels) bytes += l.data.size();
      Upload(img), ++uploaded;
    }
  }
  if (uploaded && nwii_hitch_on())  // (hitch capture: HD textures handed to the GPU on the renderer's thread)
    nwii_hitch_event("HD textures uploaded: " + std::to_string(uploaded) + ", " + std::to_string(bytes >> 10) + " KB, " +
                     std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - up0).count()) + " ms");
}

bool IsHires(GLuint tex) { return g_hires_tex.count(tex) != 0; }
void MarkHires(GLuint tex) { g_hires_tex.insert(tex); }

const std::string &CacheDir() { return g_cache_dir; }

}  // namespace nwii::runtime::hle::hires
