// Readable names for the game's textures (see hires_textures.h): every texture in the game's files
// gets a name from where it is stored, so a texture pack can hold "cg/3d/fld/fld_p/FLD011/T_flower_A.png"
// in place of "tex1_256x256_bfd2ea753af39eee_14.png". Local addition for Harvest Moon: Animal Parade.
//
// Naming (apmod/texnames.py follows the same rules; keep them in step):
//   base = the file's path under files/ without its extension
//   TPL file                  base            (base_<i> when the TPL holds more than one image)
//   U8 archive (.arc)         base/<member path without extension>, then by the member's own kind
//   pBin (.cmp .pBin .dpt...) FTEX chunks: base/<texture file name from the FNTD names (characters other
//                             than A-Z a-z 0-9 _ - . made "_"), else its number>
//                             (a second FTEX chunk: base/<n>/...); TPL chunks base/<n>; nested pBins
//                             base/<n>, or in a crop archive (DAT + CMP chunks) base/<model number>
//                             (base/<group>_<number> for groups other than 0)
//   FIPA (.tex)               base/<section number>
//   font (.brfna, .brfnt)     base/<glyph sheet number> (an archived font's sheets decompressed first)
//   effect bank (.breft)      base/<texture name> (made safe as for pBins), e.g. cg/effect/EFF_SYS/sys_012
//   sys/main.dol (the game's program, next to files/): every TPL built into it, sys/main/<k> (k = 0,
//                             1... in file order; the one there is the sky and circus picture at launch)
// Each name stands for the texture's Dolphin name (hires::Name), palette included.
#include "runtime/hires_textures.h"
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace nwii::runtime::hle::hires {

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Out = std::vector<std::pair<std::string, std::string>>;

struct Span {
  const uint8_t *p;
  size_t n;
};

uint32_t Be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint16_t Be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t Le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
bool Is(Span s, size_t off, const char *magic) { return off + 4 <= s.n && !std::memcmp(s.p + off, magic, 4); }

const char kTpl[] = "\x00\x20\xAF\x30", kU8[] = "\x55\xAA\x38\x2D";

// bytes of a level-0 image: block width, height, bits per pixel by format
size_t TexSize(uint32_t fmt, uint32_t w, uint32_t h) {
  int bw, bh, bpp;
  switch (fmt) {
    case 0: bw = 8, bh = 8, bpp = 4; break;
    case 1: case 2: bw = 8, bh = 4, bpp = 8; break;
    case 3: case 4: case 5: bw = 4, bh = 4, bpp = 16; break;
    case 6: bw = 4, bh = 4, bpp = 32; break;
    case 8: bw = 8, bh = 8, bpp = 4; break;
    case 9: bw = 8, bh = 4, bpp = 8; break;
    case 10: bw = 4, bh = 4, bpp = 16; break;
    case 14: bw = 8, bh = 8, bpp = 4; break;
    default: return 0;
  }
  return (size_t)((w + bw - 1) / bw * bw) * ((h + bh - 1) / bh * bh) * bpp / 8;
}

void Tpl(Span s, size_t base, const std::string &name, Out &out) {
  if (!Is(s, base, kTpl) || base + 12 > s.n) return;
  const uint32_t count = Be32(s.p + base + 4), table = Be32(s.p + base + 8);
  if (count < 1 || count > 4096 || table < 12 || base + table + (size_t)count * 8 > s.n) return;
  Out mine;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t ih = Be32(s.p + base + table + i * 8), ph = Be32(s.p + base + table + i * 8 + 4);
    if (!ih || base + ih + 36 > s.n) return;
    const uint32_t h = Be16(s.p + base + ih), w = Be16(s.p + base + ih + 2);
    const uint32_t fmt = Be32(s.p + base + ih + 4), doff = Be32(s.p + base + ih + 8);
    const size_t size = TexSize(fmt, w, h);
    if (!size || w < 1 || h < 1 || w > 1024 || h > 1024 || base + doff + size > s.n) return;
    std::vector<uint8_t> pal;
    if (fmt == 8 || fmt == 9 || fmt == 10) {
      if (!ph || base + ph + 12 > s.n) return;
      const uint32_t cnt = Be16(s.p + base + ph), poff = Be32(s.p + base + ph + 8);
      if (!cnt || cnt > 16384 || base + poff + (size_t)cnt * 2 > s.n) return;
      // (an index past the palette's end reads zeros, as the hash can't see the rest of TMEM)
      pal.assign(16384 * 2, 0);
      std::memcpy(pal.data(), s.p + base + poff, (size_t)cnt * 2);
    }
    mine.push_back({count == 1 ? name : name + "_" + std::to_string(i),
                    Name(w, h, fmt, s.p + base + doff, (uint32_t)size, pal.empty() ? nullptr : pal.data(),
                         pal.empty() ? 0 : 16384)});
  }
  out.insert(out.end(), mine.begin(), mine.end());
}

// FIPA container: [(tag, offset, size)] of its sections; empty if it isn't one
struct Sec {
  std::string tag;
  size_t off, size;
};
std::vector<Sec> Fipa(Span s, size_t off) {
  std::vector<Sec> out;
  if (!Is(s, off, "FIPA") || off + 0x20 > s.n) return out;
  const uint32_t m = Le32(s.p + off + 0x10);
  const size_t base = off + 0x20 + (size_t)16 * m;
  if (m > 4096 || base > s.n) return out;
  for (uint32_t k = 0; k < m; ++k) {
    const uint32_t size = Le32(s.p + off + 0x20 + 16 * k), so = Le32(s.p + off + 0x24 + 16 * k);
    if (base + so + 4 > s.n) return {};
    out.push_back({std::string((const char *)s.p + base + so, 4), base + so, size});
  }
  return out;
}
std::string FipaKind(Span s, size_t off) {
  if (off + 8 > s.n) return "";
  std::string k((const char *)s.p + off + 4, 4);
  while (!k.empty() && (k.back() == '\0' || k.back() == ' ')) k.pop_back();
  return k;
}

void Ftex(Span s, size_t off, const std::string &base, const std::vector<std::string> *names, Out &out) {
  const std::vector<Sec> secs = Fipa(s, off);
  for (size_t k = 0; k < secs.size(); ++k) {
    std::string nm = names && k < names->size() ? (*names)[k] : "";
    // (as a file name: other characters than A-Z a-z 0-9 _ - . become "_"; some are like "temp:komono:file1")
    for (char &c : nm)
      if (!std::isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') c = '_';
    Tpl(s, secs[k].off, base + "/" + (nm.empty() ? std::to_string(k) : nm), out);
  }
}

// FNTD: the model's texture file names (kind 1), by index
std::vector<std::string> TextureFileNames(Span s, size_t off) {
  std::vector<std::string> out;
  if (off + 0x28 > s.n) return out;
  const uint32_t count = Be32(s.p + off + 0x10);
  const size_t pool = off + 0x28 + (size_t)12 * count;
  if (count > 65536 || pool > s.n) return out;
  std::vector<std::pair<uint32_t, std::string>> got;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t *e = s.p + off + 0x28 + 12 * i;
    const uint32_t word = Be32(e), so = Be32(e + 8);
    if (pool + so >= s.n) return {};
    const uint8_t *str = s.p + pool + so, *end = (const uint8_t *)std::memchr(str, 0, s.n - (pool + so));
    if (!end) return {};
    if (word >> 24 == 1) got.push_back({word & 0xFFFFFF, std::string((const char *)str, end - str)});
  }
  for (auto &[i, nm] : got) {
    if (i > 4096) continue;
    if (out.size() <= i) out.resize(i + 1);
    out[i] = nm;
  }
  return out;
}

void Any(Span s, const std::string &base, Out &out);

void PBin(Span s, const std::string &base, Out &out) {
  if (s.n < 0x20) return;
  const uint32_t n = Be32(s.p + 0x14);
  if (n > 65536 || 0x20 + (size_t)16 * n > s.n) return;
  struct Chunk {
    std::string tag;
    size_t off, size;
  };
  std::vector<Chunk> ch;
  uint32_t size = Be32(s.p + 0x18), off = Be32(s.p + 0x1C);
  for (uint32_t k = 0; k < n; ++k) {
    std::string tag((const char *)s.p + 0x20 + 16 * k, 4);
    while (!tag.empty() && (tag.back() == '\0' || tag.back() == ' ')) tag.pop_back();
    if ((size_t)off + size > s.n) return;
    ch.push_back({tag, off, size});
    size = Be32(s.p + 0x28 + 16 * k), off = Be32(s.p + 0x2C + 16 * k);
  }
  // texture file names from the first FMS chunk that has names
  std::vector<std::string> names;
  bool named = false;
  for (const Chunk &c : ch)
    if (!named && FipaKind(s, c.off) == "FMS" && Is(s, c.off, "FIPA"))
      for (const Sec &sec : Fipa(s, c.off))
        if (sec.tag == "FNTD" && !named) names = TextureFileNames(s, sec.off), named = true;
  // a crop archive: chunk 0 ("DAT") numbers the models in the "CMP" chunks after it
  std::vector<uint32_t> ids;
  if (ch.size() > 1 && ch[0].tag == "DAT" &&
      std::all_of(ch.begin() + 1, ch.end(), [](const Chunk &c) { return c.tag == "CMP"; }) && ch[0].off + 4 <= s.n &&
      Be32(s.p + ch[0].off) == ch.size() - 1 && ch[0].off + 4 + 4 * (ch.size() - 1) <= s.n)
    for (size_t k = 1; k < ch.size(); ++k) ids.push_back(Be32(s.p + ch[0].off + 4 * k));
  int nf = 0, nt = 0, np = 0;
  for (size_t k = 0; k < ch.size(); ++k) {
    const Chunk &c = ch[k];
    if (Is(s, c.off, "FIPA") && FipaKind(s, c.off) == "FTEX") {
      Ftex(s, c.off, nf ? base + "/" + std::to_string(nf) : base, nf ? nullptr : &names, out);
      ++nf;
    } else if (Is(s, c.off, kTpl)) {
      Tpl(s, c.off, base + "/" + std::to_string(nt++), out);
    } else if (Is(s, c.off, "pBin")) {
      std::string sub = std::to_string(np);
      if (!ids.empty()) {
        const uint32_t id = ids[k - 1];
        sub = id >> 16 ? std::to_string(id >> 16) + "_" + std::to_string(id & 0xFFFF) : std::to_string(id & 0xFFFF);
      }
      PBin({s.p + c.off, c.size}, base + "/" + sub, out);
      ++np;
    }
  }
}

void U8(Span s, const std::string &base, Out &out) {
  if (s.n < 0x20) return;
  const uint32_t root = Be32(s.p + 4);
  if ((size_t)root + 12 > s.n) return;
  const uint32_t total = Be32(s.p + root + 8);
  const size_t strtab = root + (size_t)total * 12;
  if (total > 1 << 20 || strtab > s.n) return;
  std::vector<std::pair<std::string, uint32_t>> stack;  // (folder, its end node)
  for (uint32_t i = 1; i < total; ++i) {
    const uint8_t *e = s.p + root + 12 * i;
    const uint32_t t_no = Be32(e), off = Be32(e + 4), size = Be32(e + 8);
    while (!stack.empty() && i >= stack.back().second) stack.pop_back();
    const size_t so = strtab + (t_no & 0xFFFFFF);
    if (so >= s.n) return;
    const char *str = (const char *)s.p + so;
    const void *end = std::memchr(str, 0, s.n - so);
    if (!end) return;
    const std::string nm(str, (const char *)end - str);
    if (t_no >> 24 == 1) {
      stack.push_back({nm, size});
      continue;
    }
    if ((size_t)off + size > s.n) continue;
    std::string full;
    for (auto &f : stack) full += f.first + "/";
    full += nm;
    const size_t dot = full.rfind('.');
    if (dot != std::string::npos && full.find('/', dot) == std::string::npos) full.erase(dot);
    Any({s.p + off, size}, base + "/" + full, out);
  }
}

// Nintendo CX Huffman data (header byte 0x2X, X = 4 or 8 bits a symbol); false if it isn't valid
bool Huffman(Span s, size_t off, Bytes &out) {
  if (off + 5 > s.n) return false;
  const uint32_t hdr = Le32(s.p + off), bits = hdr & 0xF, size = hdr >> 8;
  if ((hdr & 0xF0) != 0x20 || (bits != 4 && bits != 8)) return false;
  const size_t tree = off + 4;
  size_t pos = tree + (s.p[tree] + 1) * 2, cur = tree + 1;
  uint32_t acc = 0, nacc = 0;
  out.clear();
  out.reserve(size);
  while (out.size() < size) {
    if (pos + 4 > s.n) return false;
    const uint32_t word = Le32(s.p + pos);
    pos += 4;
    for (int i = 31; i >= 0; --i) {
      const uint32_t bit = word >> i & 1, node = s.p[cur];
      const size_t next = (cur & ~(size_t)1) + (node & 0x3F) * 2 + 2 + bit;
      if (next >= s.n) return false;
      if (node & (0x80u >> bit)) {  // (bit 7: the left child is a symbol, bit 6: the right one)
        acc |= (uint32_t)s.p[next] << nacc;
        nacc += bits;
        if (nacc == 8) {
          out.push_back((uint8_t)acc), acc = nacc = 0;
          if (out.size() >= size) break;
        }
        cur = tree + 1;
      } else {
        cur = next;
      }
    }
  }
  return true;
}

// glyph sheets of an NW4R font: RFNT, or RFNA (each sheet Huffman-compressed after a u32 size)
void Font(Span s, const std::string &base, Out &out) {
  const bool archived = Is(s, 0, "RFNA");
  if (s.n < 0x10) return;
  const uint32_t n = Be16(s.p + 0xE);
  size_t o = 0x10;
  for (uint32_t b = 0; b < n && o + 8 <= s.n; ++b) {
    const uint32_t size = Be32(s.p + o + 4);
    if (Is(s, o, "TGLP")) {
      if (o + 0x20 > s.n) return;
      const uint32_t ssize = Be32(s.p + o + 12), count = Be16(s.p + o + 16), fmt = Be16(s.p + o + 18);
      const uint32_t w = Be16(s.p + o + 24), h = Be16(s.p + o + 26);
      size_t p = Be32(s.p + o + 28);
      const size_t need = TexSize(fmt & 0x7FFF, w, h);
      Bytes sheet;
      for (uint32_t k = 0; k < count; ++k) {
        Span data{nullptr, 0};
        if (archived) {
          if (p + 4 > s.n) return;
          const uint32_t csize = Be32(s.p + p);
          if (fmt & 0x8000) {
            if (!Huffman(s, p + 4, sheet)) return;
            data = {sheet.data(), sheet.size()};
          } else if (p + 4 + ssize <= s.n) {
            data = {s.p + p + 4, ssize};
          }
          p += 4 + csize;
        } else {
          if (p + ssize <= s.n) data = {s.p + p, ssize};
          p += ssize;
        }
        if (need && data.p && data.n >= need)
          out.push_back({base + "/" + std::to_string(k), Name(w, h, fmt & 0x7FFF, data.p, (uint32_t)need, nullptr, 0)});
      }
      return;
    }
    if (size < 8) return;
    o += size;
  }
}

// a name as a file name: other characters than A-Z a-z 0-9 _ - . become "_" (as apmod's _safe)
std::string Safe(std::string nm) {
  for (char &c : nm)
    if (!std::isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') c = '_';
  return nm;
}

// NW4R effect texture bank (REFT, versions 10 and 11): named textures, each a 0x20 (v10) or 0x40 (v11)
// byte header (+4 u16 width, height, u32 data size, u8 format, palette format, u16 palette entries),
// then the data and its palette
void Breft(Span s, const std::string &base, Out &out) {
  if (s.n < 0x1C) return;
  const size_t hdr = s.p[7] < 11 ? 0x20 : 0x40;
  const size_t table = 0x18 + (size_t)Be32(s.p + 0x18);
  if (table + 8 > s.n) return;
  const uint32_t count = Be16(s.p + table + 4);
  size_t p = table + 8;
  for (uint32_t k = 0; k < count; ++k) {
    if (p + 2 > s.n) return;
    const size_t nlen = Be16(s.p + p);
    if (p + 2 + nlen + 8 > s.n) return;
    std::string name((const char *)s.p + p + 2, nlen);
    name = name.substr(0, name.find('\0'));
    const size_t t = table + Be32(s.p + p + 2 + nlen);
    p += 2 + nlen + 8;
    if (t + 16 > s.n) continue;
    const uint32_t w = Be16(s.p + t + 4), h = Be16(s.p + t + 6), dsize = Be32(s.p + t + 8), fmt = s.p[t + 12];
    const uint32_t pcnt = Be16(s.p + t + 14);
    const size_t size = TexSize(fmt, w, h);
    if (!size || w < 1 || h < 1 || w > 1024 || h > 1024 || t + hdr + size > s.n) continue;
    std::vector<uint8_t> pal;
    if (fmt == 8 || fmt == 9 || fmt == 10) {
      if (!pcnt || pcnt > 16384 || t + hdr + dsize + (size_t)pcnt * 2 > s.n) continue;
      pal.assign(16384 * 2, 0);  // (as for TPLs: indexes past the palette read zeros)
      std::memcpy(pal.data(), s.p + t + hdr + dsize, (size_t)pcnt * 2);
    }
    out.push_back({base + "/" + Safe(name), Name(w, h, fmt, s.p + t + hdr, (uint32_t)size,
                                                 pal.empty() ? nullptr : pal.data(), pal.empty() ? 0 : 16384)});
  }
}

void Any(Span s, const std::string &base, Out &out) {
  if (Is(s, 0, kTpl)) Tpl(s, 0, base, out);
  else if (Is(s, 0, kU8)) U8(s, base, out);
  else if (Is(s, 0, "pBin")) PBin(s, base, out);
  else if (Is(s, 0, "FIPA") && FipaKind(s, 0) == "FTEX") Ftex(s, 0, base, nullptr, out);
  else if (Is(s, 0, "REFT")) Breft(s, base, out);
  else if (Is(s, 0, "RFNT") || Is(s, 0, "RFNA")) Font(s, base, out);
}

std::string Lower(std::string s) {
  for (char &c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// the files that can hold textures
bool Wanted(const fs::path &p) {
  static const char *kinds[] = {".tpl", ".arc", ".cmp", ".pbin", ".dpt", ".drm", ".dob", ".tex", ".ptex", ".brfna", ".brfnt", ".breft"};
  const std::string e = Lower(p.extension().string());
  return std::any_of(std::begin(kinds), std::end(kinds), [&](const char *k) { return e == k; });
}

}  // namespace

std::vector<std::pair<std::string, std::string>> ReadableNames(const std::string &files_root, const std::string &cache_dir) {
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<fs::path> files;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(files_root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    if (it->is_regular_file() && Wanted(it->path())) files.push_back(it->path());
  std::sort(files.begin(), files.end());
  fs::path root = fs::absolute(fs::path(files_root), ec).lexically_normal();
  if (!root.has_filename()) root = root.parent_path();  // (".../files/")
  const fs::path dol = root.parent_path() / "sys" / "main.dol";
  const bool has_dol = fs::is_regular_file(dol, ec);
  // the names are kept in the texture cache, under a hash of the files' names, sizes and times
  XXH64_state_t *st = XXH64_createState();
  XXH64_reset(st, 6);  // (the naming rules' version)
  for (const fs::path &p : files) {
    const std::string rel = fs::relative(p, files_root, ec).generic_string();
    const uint64_t sz = fs::file_size(p, ec);
    const auto tm = fs::last_write_time(p, ec).time_since_epoch().count();
    XXH64_update(st, rel.data(), rel.size() + 1), XXH64_update(st, &sz, sizeof sz), XXH64_update(st, &tm, sizeof tm);
  }
  if (has_dol) {
    const uint64_t sz = fs::file_size(dol, ec);
    const auto tm = fs::last_write_time(dol, ec).time_since_epoch().count();
    XXH64_update(st, "sys/main.dol", 13), XXH64_update(st, &sz, sizeof sz), XXH64_update(st, &tm, sizeof tm);
  }
  char key[32];
  std::snprintf(key, sizeof key, "names_%016llx.txt", (unsigned long long)XXH64_digest(st));
  XXH64_freeState(st);
  const std::string cache = cache_dir.empty() ? "" : cache_dir + "/" + key;
  Out out;
  if (!cache.empty()) {
    std::ifstream f(cache);
    std::string line;
    while (std::getline(f, line))
      if (const size_t tab = line.find('\t'); tab != std::string::npos) out.push_back({line.substr(0, tab), line.substr(tab + 1)});
    if (!out.empty()) return out;
  }
  for (const fs::path &p : files) {
    std::ifstream f(p, std::ios::binary);
    const Bytes b((std::istreambuf_iterator<char>(f)), {});
    std::string base = fs::relative(p, files_root, ec).generic_string();
    base.erase(base.size() - p.extension().string().size());
    Any({b.data(), b.size()}, base, out);
  }
  if (has_dol) {  // the TPLs built into the game's program
    std::ifstream f(dol, std::ios::binary);
    const Bytes b((std::istreambuf_iterator<char>(f)), {});
    int k = 0;
    for (size_t pos = 0; pos + 4 <= b.size(); pos += 4) {  // (the program's data is 4-byte aligned)
      if (!Is({b.data(), b.size()}, pos, kTpl)) continue;
      const size_t before = out.size();
      Tpl({b.data(), b.size()}, pos, "sys/main/" + std::to_string(k), out);
      if (out.size() > before) ++k;
    }
  }
  std::printf("[HiresTex] named %zu game textures in %zu files (%.1f s)\n", out.size(), files.size(),
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  if (!cache.empty() && !out.empty()) {
    const std::string tmp = cache + ".tmp";
    {
      std::ofstream f(tmp);
      for (auto &[n, d] : out) f << n << '\t' << d << '\n';
    }
    fs::rename(tmp, cache, ec);
  }
  return out;
}

}  // namespace nwii::runtime::hle::hires
