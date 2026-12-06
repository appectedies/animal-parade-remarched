// High-level replacement for the Wii AX DSP program (the "ucode").
//
// The game's AX library (RVL SDK AX, Feb 2009) sends the DSP a command list
// every 3 ms frame (mail 0xBABE0000 | size, then the list address). The DSP
// mixes every active voice into 96 stereo samples at 32 kHz and writes them to
// RAM, where the CPU hands them to the audio interface. This file does that work
// on the host.
//
// Written from the formats (command list as built by the game, parameter block
// layout read off the game's own AXSetVoice* code); no emulator code is used.
//
// Parameter block (PB) layout, byte offsets:
//   0x00 next PB (hi/lo)      0x0C mixerCtrl (u32)     0x10 state   0x12 type
//   0x14 mixer: vL, dL, vR, dR, AuxA L/R, AuxB L/R, AuxC L/R, vS, dS, AuxA/B/C S
//        (24 u16, volume then per-sample delta)
//   0x44 ITD (7 u16)          0x52 de-pop (12 u16)    0x6A envelope: volume, delta
//   0x6E addr: loopFlag, format, loop hi/lo, end hi/lo, current hi/lo
//   0x7E ADPCM: coef[16], gain, pred_scale, yn1, yn2
//   0xA6 SRC: ratio hi/lo, frac, last_samples[4]
//   0xB4 ADPCM loop: pred_scale, yn1, yn2
// Addresses are in sample units of the format: nibbles for ADPCM, 16-bit words
// for PCM16, bytes for PCM8.
#include "runtime/cpu_context.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace nwii::runtime {
extern MMU *g_mmu;
}

namespace nwii::runtime::hw {

namespace {

constexpr int kFrame = 96;           // samples per 3 ms frame at 32 kHz
int32_t g_l[kFrame], g_r[kFrame], g_s[kFrame];
int32_t g_aux[3][3][kFrame];         // aux A/B/C x L/R/S (sends collected, not processed)

inline uint16_t r16(uint32_t a) { return g_mmu->read16(a); }
inline uint32_t r32(uint32_t a) { return (uint32_t)g_mmu->read16(a) << 16 | g_mmu->read16(a + 2); }
inline void w16(uint32_t a, uint16_t v) { g_mmu->write16(a, v); }
inline void w32(uint32_t a, uint32_t v) { w16(a, v >> 16); w16(a + 2, v & 0xFFFF); }
inline int16_t clamp16(int32_t v) { return (int16_t)std::clamp(v, -32768, 32767); }

struct Voice {
  uint32_t pb;
  uint16_t loop_flag, format;
  uint32_t loop, end, cur;
  int16_t coef[16];
  uint16_t pred_scale;
  int16_t yn1, yn2;
  uint16_t loop_ps;
  int16_t loop_yn1, loop_yn2;
  bool stopped = false;

  void load() {
    loop_flag = r16(pb + 0x6E);
    format = r16(pb + 0x70);
    loop = r32(pb + 0x72);
    end = r32(pb + 0x76);
    cur = r32(pb + 0x7A);
    for (int i = 0; i < 16; i++) coef[i] = (int16_t)r16(pb + 0x7E + i * 2);
    pred_scale = r16(pb + 0xA0);
    yn1 = (int16_t)r16(pb + 0xA2);
    yn2 = (int16_t)r16(pb + 0xA4);
    loop_ps = r16(pb + 0xB4);
    loop_yn1 = (int16_t)r16(pb + 0xB6);
    loop_yn2 = (int16_t)r16(pb + 0xB8);
  }
  void store() {
    w32(pb + 0x7A, cur);
    w16(pb + 0xA0, pred_scale);
    w16(pb + 0xA2, (uint16_t)yn1);
    w16(pb + 0xA4, (uint16_t)yn2);
  }

  // Next source sample at the current address; advances and handles loop/end.
  int16_t fetch() {
    if (stopped) return 0;
    int32_t s = 0;
    switch (format) {
    case 0x00: { // Nintendo ADPCM: 8-byte frames, header byte then 14 nibbles
      if ((cur & 15) == 0) {
        pred_scale = g_mmu->read8(cur >> 1);
        cur += 2;
      }
      const uint8_t b = g_mmu->read8(cur >> 1);
      int32_t nib = (cur & 1) ? (b & 0xF) : (b >> 4);
      if (nib >= 8) nib -= 16;
      const int idx = (pred_scale >> 4) & 7;
      const int32_t c1 = coef[idx * 2], c2 = coef[idx * 2 + 1];
      s = ((nib << (pred_scale & 0xF)) << 11) + c1 * yn1 + c2 * yn2;
      s = clamp16((s + 1024) >> 11);
      yn2 = yn1;
      yn1 = (int16_t)s;
      break;
    }
    case 0x0A: // PCM16
      s = (int16_t)g_mmu->read16(cur * 2);
      break;
    case 0x19: // PCM8
      s = (int8_t)g_mmu->read8(cur) * 256;
      break;
    default:
      stopped = true;
      return 0;
    }
    if (cur == end) {
      if (loop_flag) {
        cur = loop;
        if (format == 0x00) {
          pred_scale = loop_ps;
          yn1 = loop_yn1;
          yn2 = loop_yn2;
        }
      } else {
        // The DSP moves a voice that ends to its loop address as well, and stops it there. NW4R
        // points one-shot voices' loop address at a silent buffer and counts a voice as finished
        // only once it plays from there (0x8037EC30): stopping at the end address left every
        // sound effect unfinished, the effects player's 10 slots filled after the first menu
        // sounds, and no effect (dialogue text, menus, tools) played after that.
        cur = loop;
        stopped = true;
      }
    } else {
      cur++;
    }
    return (int16_t)s;
  }
};

struct Dbg { uint64_t frames, pbs, running, nonzero; uint32_t last_out, sample_pb; } g_dbg{};

void process_voice(uint32_t pb) {
  g_dbg.pbs++;
  if (r16(pb + 0x10) != 1) return; // not running
  g_dbg.running++;
  if (!g_dbg.sample_pb) g_dbg.sample_pb = pb;
  Voice v{};
  v.pb = pb;
  v.load();

  // sample-rate converter: ratio is source samples per output sample (16.16)
  const uint32_t ratio = r32(pb + 0xA6);
  uint32_t frac = r16(pb + 0xAA);
  int16_t hist[4];
  for (int i = 0; i < 4; i++) hist[i] = (int16_t)r16(pb + 0xAC + i * 2);

  int32_t vol = r16(pb + 0x6A);
  const int32_t vol_d = (int16_t)r16(pb + 0x6C);

  // mixer volumes and per-sample deltas: L, R, S
  int32_t vl = r16(pb + 0x14), vr = r16(pb + 0x18), vs = r16(pb + 0x34);
  const int32_t dl = (int16_t)r16(pb + 0x16), dr = (int16_t)r16(pb + 0x1A),
                ds = (int16_t)r16(pb + 0x36);
  // aux sends: volumes at 0x1C (A), 0x24 (B), 0x2C (C) for L/R, 0x38/0x3C/0x40 for S
  // (read once per frame - nothing changes them during the mix - and only the non-zero ones mixed:
  // they were re-read from guest memory for every sample, 9 reads x 96 samples per voice)
  const uint32_t aux_lr[3] = {0x1C, 0x24, 0x2C}, aux_s[3] = {0x38, 0x3C, 0x40};
  int32_t aux_vol[9], *aux_dst[9];
  int n_aux = 0;
  for (int a = 0; a < 3; a++) {
    const uint32_t offs[3] = {aux_lr[a], aux_lr[a] + 4, aux_s[a]};
    for (int c = 0; c < 3; c++) {
      const int32_t av = r16(pb + offs[c]);
      if (av) { aux_vol[n_aux] = av; aux_dst[n_aux] = g_aux[a][c]; n_aux++; }
    }
  }

  for (int i = 0; i < kFrame; i++) {
    frac += ratio & 0x1FFFFF; // guard against nonsense ratios
    while (frac >= 0x10000) {
      frac -= 0x10000;
      hist[0] = hist[1];
      hist[1] = hist[2];
      hist[2] = hist[3];
      hist[3] = v.fetch();
    }
    // linear interpolation between the two newest samples
    int32_t s = hist[2] + (((int32_t)hist[3] - hist[2]) * (int32_t)frac >> 16);
    s = s * vol >> 15;
    vol = std::clamp(vol + vol_d, 0, 0x7FFF);

    g_l[i] += s * vl >> 15;
    g_r[i] += s * vr >> 15;
    g_s[i] += s * vs >> 15;
    vl = std::clamp(vl + dl, 0, 0xFFFF);
    vr = std::clamp(vr + dr, 0, 0xFFFF);
    vs = std::clamp(vs + ds, 0, 0xFFFF);
    for (int k = 0; k < n_aux; k++) aux_dst[k][i] += s * aux_vol[k] >> 15;
  }

  v.store();
  w16(pb + 0xAA, (uint16_t)frac);
  for (int i = 0; i < 4; i++) w16(pb + 0xAC + i * 2, (uint16_t)hist[i]);
  w16(pb + 0x6A, (uint16_t)vol);
  w16(pb + 0x14, (uint16_t)vl);
  w16(pb + 0x18, (uint16_t)vr);
  w16(pb + 0x34, (uint16_t)vs);
  if (v.stopped) w16(pb + 0x10, 0); // sample ended: the voice stops
}

void process_pbs(uint32_t pb) {
  static int shown = 0;
  if (NWII_ENV_FLAG("NWII_AXDBG") && shown < 3) {
    shown++;
    std::fprintf(stderr, "[AXPB] list head 0x%08X:", pb);
    uint32_t q = pb;
    for (int k = 0; q && k < 8; k++) {
      std::fprintf(stderr, " [0x%08X next=%08X state=%u fmt=%u]", q, r32(q), r16(q + 0x10), r16(q + 0x70));
      q = r32(q);
    }
    std::fprintf(stderr, "\n  raw:");
    for (int k = 0; k < 64; k++) std::fprintf(stderr, " %04X", r16(pb + k * 2));
    std::fprintf(stderr, "\n");
  }
  for (int guard = 0; pb && guard < 512; guard++) {
    process_voice(pb);
    pb = r32(pb + 0x00);
  }
}

void write_output(uint16_t volume, uint32_t out_addr) {
  g_dbg.last_out = out_addr;
  for (int i = 0; i < kFrame; i++) if (g_l[i] | g_r[i]) { g_dbg.nonzero++; break; }
  for (int i = 0; i < kFrame; i++) {
    const int32_t l = (int32_t)((int64_t)g_l[i] * volume >> 15);
    const int32_t r = (int32_t)((int64_t)g_r[i] * volume >> 15);
    w16(out_addr + i * 4, (uint16_t)clamp16(l));
    w16(out_addr + i * 4 + 2, (uint16_t)clamp16(r));
  }
}

} // namespace

// Run one AX command list. Returns false on a command this replacement does not
// know (the rest of the list is skipped).
bool ax_process_command_list(uint32_t addr) {
  { static bool once = false; if (!once && std::getenv("NWII_AXDBG")) { once = true; std::fprintf(stderr, "[AX] first command list @0x%08X\n", addr); } }
  if (!g_mmu) return false;
  static const bool off = std::getenv("NWII_NOAX") != nullptr;
  if (off) return true;
  if (NWII_ENV_FLAG("NWII_AXDBG")) {
    g_dbg.frames++;
    if (g_dbg.frames < 4 || g_dbg.frames % 1000 == 0) std::fprintf(stderr, "[AXDBG] call %llu\n", (unsigned long long)g_dbg.frames);
    if (g_dbg.frames % 333 == 0) {
      const uint32_t pb = g_dbg.sample_pb;
      std::cout << "[AXDBG] frames=" << g_dbg.frames << " pbs=" << g_dbg.pbs << " running=" << g_dbg.running
                << " nonzero_frames=" << g_dbg.nonzero << std::hex << " out=0x" << g_dbg.last_out;
      if (pb)
        std::cout << " pb=0x" << pb << " state=" << r16(pb + 0x10) << " fmt=" << r16(pb + 0x70)
                  << " loop=" << r32(pb + 0x72) << " end=" << r32(pb + 0x76) << " cur=" << r32(pb + 0x7A)
                  << " ratio=" << r32(pb + 0xA6) << " ve=" << r16(pb + 0x6A) << " vL=" << r16(pb + 0x14)
                  << " vR=" << r16(pb + 0x18) << " mixctl=" << r32(pb + 0x0C);
      std::cout << std::dec << std::endl;
      g_dbg.pbs = g_dbg.running = g_dbg.nonzero = 0;
      g_dbg.sample_pb = 0;
    }
  }
  uint32_t p = addr;
  auto a16 = [&] { const uint16_t v = r16(p); p += 2; return v; };
  auto a32 = [&] { const uint32_t v = r32(p); p += 4; return v; };
  static const bool clog = std::getenv("NWII_AXCMDLOG") != nullptr;  // (the command lists the game sends)
  static int clog_n = 0;
  if (clog && clog_n < 30) {
    ++clog_n;
    std::printf("[AXCMD] list @%08X:", addr);
    for (int k = 0; k < 40; k++) std::printf(" %04X", r16(addr + 2 * k));
    std::printf("\n");
  }
  for (int n = 0; n < 64; n++) {
    const uint16_t cmd = a16();
    if (clog && cmd < 64) {
      static uint64_t seen = 0;
      if (!(seen >> cmd & 1)) {
        seen |= 1ull << cmd;
        std::printf("[AXCMD] first command %02X (list @%08X)\n", cmd, addr);
      }
    }
    switch (cmd) {
    case 0x00: // SETUP(init values): start the frame with silent buses
      a32();
      std::memset(g_l, 0, sizeof g_l);
      std::memset(g_r, 0, sizeof g_r);
      std::memset(g_s, 0, sizeof g_s);
      std::memset(g_aux, 0, sizeof g_aux);
      break;
    case 0x01: case 0x02: case 0x03: // ADD/SUB_TO_LR(buffer): surround fold-down
      a32();
      break;
    case 0x04: // PROCESS(first PB)
      process_pbs(a32());
      break;
    case 0x05: case 0x06: case 0x07: { // MIX_AUX A/B/C(return volume, write, read)
      // The game's effects (AXFX reverb, delay, chorus) run on the CPU: each frame this writes the
      // bus's sends to `write` (s32 samples, 96 per channel: L at +0, R at +384, surround at
      // +768), the AX library runs the effect callback on the buffer written a frame earlier, and
      // `read` (an effect's output from before) is mixed back into the main buses at `volume`
      // (0x8000 = 1.0). The library only sends this while a callback is registered on the bus
      // (Animal Parade: ReverbHi on bus A underground, 0x8021EB4C when map category 2). Read off
      // the game's AX code (command list builder 0x80270180, aux buffers 0x8026F4B0, callback
      // dispatch 0x8026F6F0). NWII_NOAUX=1: drop the aux buses as before.
      const int bus = cmd - 5;
      const uint16_t vol = a16();
      const uint32_t wr = a32(), rd = a32();
      static const bool no_aux = std::getenv("NWII_NOAUX") != nullptr;
      if (no_aux) break;
      if (wr)
        for (int c = 0; c < 3; c++)
          for (int i = 0; i < kFrame; i++) w32(wr + c * 384 + i * 4, (uint32_t)g_aux[bus][c][i]);
      if (rd) {
        int32_t *mains[3] = {g_l, g_r, g_s};
        for (int c = 0; c < 3; c++)
          for (int i = 0; i < kFrame; i++)
            mains[c][i] += (int32_t)((int64_t)(int32_t)r32(rd + c * 384 + i * 4) * vol >> 15);
      }
      static const bool alog = std::getenv("NWII_AUXLOG") != nullptr;
      if (alog) {
        static uint64_t frames = 0;
        if (frames++ % 333 == 0) {
          int32_t send = 0, ret = 0;
          for (int c = 0; c < 3; c++)
            for (int i = 0; i < kFrame; i++) {
              send = std::max(send, std::abs(g_aux[bus][c][i]));
              if (rd) ret = std::max(ret, std::abs((int32_t)r32(rd + c * 384 + i * 4)));
            }
          std::printf("[AUX] bus %c return volume %04X write %08X read %08X: send peak %d, effect output peak %d (output mode %u)\n",
                      'A' + bus, vol, wr, rd, send, ret, r32(0x806B46F0));
        }
      }
      break;
    }
    case 0x0A: // COMPRESSOR(threshold, frames, table)
      a16(); a16(); a32();
      break;
    case 0x0B: { // OUTPUT(volume, surround buffer, output buffer)
      const uint16_t vol = a16();
      a32();
      write_output(vol, a32());
      break;
    }
    case 0x0D: // WM_OUTPUT(4 Wii Remote speaker buffers)
      a32(); a32(); a32(); a32();
      break;
    case 0x0E: // END
      return true;
    default: {
      static int warned = 0;
      if (warned++ < 8)
        std::cout << "[AX] unknown command 0x" << std::hex << cmd << " in list @0x" << addr
                  << std::dec << "; rest of list skipped\n";
      return false;
    }
    }
  }
  return true;
}

} // namespace nwii::runtime::hw
