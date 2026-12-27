// The game window's icon (title bar, taskbar, window switcher).
#include <SDL.h>
#include <spng.h>
#include <algorithm>
#include <cstdint>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif
#include "window_icon.h"

namespace {

// Averages the source pixels under each new one, weighted by alpha (or the clear corners would
// darken the edge).
std::vector<uint8_t> Shrink(const std::vector<uint8_t> &src, int from, int to) {
  std::vector<uint8_t> out(size_t(to) * to * 4);
  const double step = double(from) / to;
  for (int y = 0; y < to; ++y)
    for (int x = 0; x < to; ++x) {
      double sum[4] = {}, area = 0;
      for (int sy = int(y * step); sy < std::min<double>(from, (y + 1) * step); ++sy)
        for (int sx = int(x * step); sx < std::min<double>(from, (x + 1) * step); ++sx) {
          const double w = (std::min<double>(sx + 1, (x + 1) * step) - std::max<double>(sx, x * step)) *
                           (std::min<double>(sy + 1, (y + 1) * step) - std::max<double>(sy, y * step));
          const uint8_t *p = &src[(size_t(sy) * from + sx) * 4];
          for (int c = 0; c < 3; ++c) sum[c] += w * p[3] * p[c];
          sum[3] += w * p[3], area += w;
        }
      uint8_t *o = &out[(size_t(y) * to + x) * 4];
      for (int c = 0; c < 3; ++c) o[c] = sum[3] > 0 ? uint8_t(std::min(255.0, sum[c] / sum[3] + 0.5)) : 0;
      o[3] = area > 0 ? uint8_t(std::min(255.0, sum[3] / area + 0.5)) : 0;
    }
  return out;
}

}  // namespace

void SetWindowIcon(SDL_Window *window) {
  spng_ctx *ctx = spng_ctx_new(0);
  if (!ctx) return;
  spng_ihdr ihdr{};
  size_t size = 0;
  std::vector<uint8_t> px;
  bool ok = !spng_set_png_buffer(ctx, kWindowIconPng, sizeof kWindowIconPng) && !spng_get_ihdr(ctx, &ihdr) &&
            !spng_decoded_image_size(ctx, SPNG_FMT_RGBA8, &size);
  if (ok) {
    px.resize(size);
    ok = !spng_decode_image(ctx, px.data(), size, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
  }
  spng_ctx_free(ctx);
  if (!ok) return;
  int side = int(ihdr.width);
#ifdef _WIN32
  // (Windows shrinks an icon roughly: give it the size its taskbar uses)
  if (const int want = GetSystemMetrics(SM_CXICON); want >= 16 && want < side) {
    px = Shrink(px, side, want);
    side = want;
  }
#else
  (void)Shrink;
#endif
  SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(px.data(), side, side, 32, side * 4, SDL_PIXELFORMAT_RGBA32);
  if (!s) return;
  SDL_SetWindowIcon(window, s);  // (it copies the picture)
  SDL_FreeSurface(s);
}
