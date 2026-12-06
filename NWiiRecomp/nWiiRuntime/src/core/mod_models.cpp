// Loose model and texture files in mods (see mod_models.h). The model format and the import rules
// follow the mod builder's apmod/model.py, model_write.py, gltf_import.py and crop_archive.py, where
// the format is documented; this is the same procedure, so a model imports the same way here as in
// a build for Dolphin. Textures differ on purpose: the model gets a stand-in and the PNG is drawn
// in its place at its own size.
#include "runtime/mod_models.h"
#include "runtime/hires_textures.h"
#include "runtime/mod_settings.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace nwii::runtime::hle { uint32_t texture_data_size(uint32_t width, uint32_t height, uint32_t format); }

namespace nwii::runtime::mods::models {

namespace {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;  // (keys in file order, as the mod builder reads them)
using Bytes = std::vector<uint8_t>;

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// ---- bytes

void Need(const Bytes &b, size_t o, size_t n) {
  if (o + n > b.size() || o + n < o) throw Error("the file is shorter than its tables say");
}
uint32_t Be32(const Bytes &b, size_t o) {
  Need(b, o, 4);
  return (uint32_t)b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3];
}
uint16_t Be16(const Bytes &b, size_t o) {
  Need(b, o, 2);
  return (uint16_t)(b[o] << 8 | b[o + 1]);
}
uint32_t Le32(const Bytes &b, size_t o) {
  Need(b, o, 4);
  return (uint32_t)b[o + 3] << 24 | b[o + 2] << 16 | b[o + 1] << 8 | b[o];
}
float BeF32(const Bytes &b, size_t o) {
  const uint32_t u = Be32(b, o);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
void PutBe32(Bytes &b, size_t o, uint32_t v) {
  Need(b, o, 4);
  b[o] = (uint8_t)(v >> 24), b[o + 1] = (uint8_t)(v >> 16), b[o + 2] = (uint8_t)(v >> 8), b[o + 3] = (uint8_t)v;
}
void PutBe16(Bytes &b, size_t o, uint16_t v) {
  Need(b, o, 2);
  b[o] = (uint8_t)(v >> 8), b[o + 1] = (uint8_t)v;
}
void PutLe32(Bytes &b, size_t o, uint32_t v) {
  Need(b, o, 4);
  b[o] = (uint8_t)v, b[o + 1] = (uint8_t)(v >> 8), b[o + 2] = (uint8_t)(v >> 16), b[o + 3] = (uint8_t)(v >> 24);
}
void AddBe16(Bytes &b, uint16_t v) { b.push_back((uint8_t)(v >> 8)), b.push_back((uint8_t)v); }
void AddBe32(Bytes &b, uint32_t v) { AddBe16(b, (uint16_t)(v >> 16)), AddBe16(b, (uint16_t)v); }
void AddF32(Bytes &b, float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  AddBe32(b, u);
}
void AddZeros(Bytes &b, size_t n) { b.insert(b.end(), n, 0); }
size_t Align(size_t x, size_t a = 32) { return (x + a - 1) / a * a; }

Bytes ReadFile(const fs::path &p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw Error("can't read " + p.string());
  return Bytes(std::istreambuf_iterator<char>(f), {});
}

// ---- containers

struct Chunk {
  std::string tag;
  size_t off, size;
};

std::string Tag(const Bytes &b, size_t o) {
  Need(b, o, 4);
  std::string t(b.begin() + o, b.begin() + o + 4);
  while (!t.empty() && (t.back() == '\0' || t.back() == ' ')) t.pop_back();
  return t;
}

std::vector<Chunk> Chunks(const Bytes &b) {
  if (b.size() < 0x20 || std::memcmp(b.data(), "pBin", 4)) throw Error("not a pBin model");
  const uint32_t n = Be32(b, 0x14);
  uint32_t size = Be32(b, 0x18), off = Be32(b, 0x1C);
  std::vector<Chunk> out;
  for (uint32_t k = 0; k < n; ++k) {
    out.push_back({Tag(b, 0x20 + 16 * k), off, size});
    size = Be32(b, 0x28 + 16 * k), off = Be32(b, 0x2C + 16 * k);
  }
  return out;
}

std::optional<std::vector<Chunk>> FipaSections(const Bytes &b, size_t off) {
  if (off + 0x20 > b.size() || std::memcmp(&b[off], "FIPA", 4)) return std::nullopt;
  const uint32_t m = Le32(b, off + 0x10);
  const size_t base = off + 0x20 + 16 * (size_t)m;
  std::vector<Chunk> out;
  for (uint32_t k = 0; k < m; ++k) {
    const uint32_t size = Le32(b, off + 0x20 + 16 * k), so = Le32(b, off + 0x24 + 16 * k);
    Need(b, base + so, 4);
    out.push_back({std::string(b.begin() + base + so, b.begin() + base + so + 4), base + so, size});
  }
  return out;
}

// ---- reading a model (model.py load)

struct Vert {
  int p, n, c, t;  // -1: none
};
using Tri = std::array<Vert, 3>;
struct Group {
  int material;
  std::vector<Tri> tris;
};
using Mat4 = std::array<double, 16>;  // row-major
Mat4 Identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }
Mat4 Mul(const Mat4 &a, const Mat4 &b) {
  Mat4 r{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      for (int k = 0; k < 4; ++k) r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
  return r;
}
template <int N>
std::array<double, N * N> Inverse(std::array<double, N * N> m) {
  std::array<double, N * N> r{};
  for (int i = 0; i < N; ++i) r[i * N + i] = 1;
  for (int c = 0; c < N; ++c) {
    int p = c;
    for (int i = c + 1; i < N; ++i)
      if (std::fabs(m[i * N + c]) > std::fabs(m[p * N + c])) p = i;
    if (m[p * N + c] == 0) throw Error("a transform can't be inverted (zero scale?)");
    for (int j = 0; j < N; ++j) std::swap(m[c * N + j], m[p * N + j]), std::swap(r[c * N + j], r[p * N + j]);
    const double d = m[c * N + c];
    for (int j = 0; j < N; ++j) m[c * N + j] /= d, r[c * N + j] /= d;
    for (int i = 0; i < N; ++i) {
      if (i == c || m[i * N + c] == 0) continue;
      const double f = m[i * N + c];
      for (int j = 0; j < N; ++j) m[i * N + j] -= f * m[c * N + j], r[i * N + j] -= f * r[c * N + j];
    }
  }
  return r;
}

struct Mesh {
  int bones = 0;
  std::vector<std::array<float, 3>> pos, nrm;
  std::vector<std::array<int, 4>> col;
  std::vector<std::array<float, 2>> uv;
  bool slot[4] = {};  // pos, nrm, col, uv present
  std::vector<Group> groups;
  Mat4 matrix = Identity();
  std::string name;
};
struct Material {
  int layers = 1, additive = 0;
  std::optional<std::string> name;
};
struct Model {
  std::vector<Mesh> meshes;
  std::vector<Material> materials;
  std::vector<std::optional<std::string>> texture_names;
};

struct StreamItem {
  bool block;
  size_t pos;
  std::vector<std::array<uint8_t, 8>> recs;  // block
  uint16_t flags = 0, cnt = 0;               // batch
  int stride = 0;
};

// the draw stream from record offset 0x48 (model.py _draw_stream)
std::vector<StreamItem> DrawStream(const Bytes &b, size_t R, uint32_t groups, size_t end) {
  std::vector<StreamItem> out;
  size_t pos = 0x48;
  uint32_t nb = 0;
  while (pos < end) {
    const uint16_t flags = Be16(b, R + pos), cnt = Be16(b, R + pos + 2);
    if (flags == 0x8000) {
      StreamItem it{true, pos};
      for (int i = 0; i < cnt; ++i) {
        Need(b, R + pos + 4 + 8 * i, 8);
        std::array<uint8_t, 8> r;
        std::memcpy(r.data(), &b[R + pos + 4 + 8 * i], 8);
        it.recs.push_back(r);
      }
      out.push_back(std::move(it));
      pos += 4 + 8 * (size_t)cnt + 0x80;
      if (nb == groups) return out;
      continue;
    }
    if (nb == groups || cnt == 0) break;
    int stride = 2;
    for (; stride < 10; ++stride) {
      const size_t e = pos + 4 + 2 * (size_t)stride * cnt;
      if (e + 2 <= end && R + e + 2 <= b.size() && b[R + e] == 0x80 && b[R + e + 1] == 0) break;
    }
    if (stride == 10) throw Error("can't find the end of a draw batch");
    StreamItem it{false, pos};
    it.flags = flags, it.cnt = cnt, it.stride = stride;
    out.push_back(std::move(it));
    ++nb;
    pos += 4 + 2 * (size_t)stride * cnt;
  }
  throw Error("draw stream doesn't match the mesh header");
}

std::vector<Material> ParseMaterials(const Bytes &b, size_t F) {
  const uint32_t n = Be32(b, F + 0x10);
  const size_t T = F + 0x28;
  const uint16_t count = Be16(b, T);
  const size_t table = (T + 4 + 2 * (size_t)count + 3) & ~(size_t)3;
  std::vector<Material> mats;
  for (uint32_t k = 0; k < std::min<uint32_t>(n, count); ++k) {
    const size_t o = T + Be32(b, table + 4 * k);
    Material m;
    m.layers = Be16(b, o);
    const uint16_t ncmd = Be16(b, o + 2);
    for (int c = 0; c < ncmd; ++c) {
      Need(b, o + 4 + 8 * c, 8);
      if (b[o + 4 + 8 * c] == 0x01) {
        m.additive = b[o + 4 + 8 * c + 2];
        break;
      }
    }
    mats.push_back(m);
  }
  return mats;
}

std::vector<Mesh> ParseMeshes(const Bytes &b, size_t F) {
  const uint32_t n = Be32(b, F + 0x10);
  if (n > 4096) throw Error("unsupported FMES variant");
  std::vector<Mesh> meshes;
  for (uint32_t k = 0; k < n; ++k) {
    const size_t R = F + Be32(b, F + 0x28 + 4 * k);
    Mesh m;
    const uint32_t groups_n = Be32(b, R);
    uint32_t offs[6];
    for (int i = 0; i < 6; ++i) offs[i] = Be32(b, R + 0x20 + 4 * i);
    uint16_t cnt[6];
    for (int i = 0; i < 6; ++i) cnt[i] = Be16(b, R + 0x38 + 2 * i);
    m.bones = cnt[0];
    const uint16_t npos = cnt[1], nnrm = cnt[2], ncol = cnt[3], nuv = cnt[4];
    for (int i = 0; i < npos; ++i)
      m.pos.push_back({BeF32(b, R + offs[0] + 12 * i), BeF32(b, R + offs[0] + 12 * i + 4), BeF32(b, R + offs[0] + 12 * i + 8)});
    if (offs[1])
      for (int i = 0; i < nnrm; ++i)
        m.nrm.push_back({BeF32(b, R + offs[1] + 12 * i), BeF32(b, R + offs[1] + 12 * i + 4), BeF32(b, R + offs[1] + 12 * i + 8)});
    if (offs[2])
      for (int i = 0; i < ncol; ++i) {
        Need(b, R + offs[2] + 4 * i, 4);
        const uint8_t *c = &b[R + offs[2] + 4 * i];
        m.col.push_back({c[0], c[1], c[2], c[3]});
      }
    if (offs[3])
      for (int i = 0; i < nuv; ++i) m.uv.push_back({BeF32(b, R + offs[3] + 4 + 8 * i), BeF32(b, R + offs[3] + 8 + 8 * i)});
    m.slot[0] = npos, m.slot[1] = nnrm, m.slot[2] = ncol, m.slot[3] = nuv;
    uint32_t first = UINT32_MAX;
    for (uint32_t o : offs)
      if (o) first = std::min(first, o);
    if (first == UINT32_MAX) throw Error("a mesh without arrays");
    int mat = 0;
    for (const StreamItem &it : DrawStream(b, R, groups_n / 3, first)) {
      if (it.block) {
        for (const auto &r : it.recs)
          if (r[0] == 1) mat = r[4] << 8 | r[5];
        continue;
      }
      const bool has_nrm = nnrm > 0, has_col = it.flags & 0x200, has_uv = it.flags & 0x40;
      std::vector<Vert> verts;
      for (int i = 0; i < it.cnt; ++i) {
        const size_t v = R + it.pos + 4 + 2 * (size_t)it.stride * i;
        int k = 1;
        Vert vt{Be16(b, v), -1, -1, -1};
        if (has_nrm) vt.n = Be16(b, v + 2 * k++);
        if (has_col) vt.c = Be16(b, v + 2 * k++);
        if (has_uv) vt.t = Be16(b, v + 2 * k);
        verts.push_back(vt);
      }
      std::vector<Tri> tris;
      if (it.flags & 0x20) {
        for (size_t i = 0; i + 4 <= verts.size(); i += 4)
          tris.push_back({verts[i], verts[i + 1], verts[i + 2]}), tris.push_back({verts[i], verts[i + 2], verts[i + 3]});
      } else {
        for (size_t i = 0; i + 3 <= verts.size(); i += 3) tris.push_back({verts[i], verts[i + 1], verts[i + 2]});
      }
      if (!m.groups.empty() && m.groups.back().material == mat)
        m.groups.back().tris.insert(m.groups.back().tris.end(), tris.begin(), tris.end());
      else
        m.groups.push_back({mat, std::move(tris)});
    }
    // safety net: leave out any triangle that indexes past its arrays
    const size_t lens[4] = {m.pos.size(), m.nrm.size(), m.col.size(), m.uv.size()};
    for (Group &g : m.groups)
      g.tris.erase(std::remove_if(g.tris.begin(), g.tris.end(),
                                  [&](const Tri &t) {
                                    for (const Vert &v : t) {
                                      const int ix[4] = {v.p, v.n, v.c, v.t};
                                      for (int s = 0; s < 4; ++s)
                                        if (m.slot[s] && ix[s] >= 0 && (size_t)ix[s] >= lens[s]) return true;
                                    }
                                    return false;
                                  }),
                   g.tris.end());
    meshes.push_back(std::move(m));
  }
  return meshes;
}

// FNTD: {kind: {index: name}}
std::map<int, std::map<int, std::string>> ParseNames(const Bytes &b, size_t off) {
  const uint32_t count = Be32(b, off + 0x10);
  const size_t pool = off + 0x28 + 12 * (size_t)count;
  std::map<int, std::map<int, std::string>> out;
  for (uint32_t i = 0; i < count; ++i) {
    const size_t e = off + 0x28 + 12 * i;
    const uint32_t word = Be32(b, e), so = Be32(b, e + 8);
    std::string s;
    for (size_t p = pool + so; p < b.size() && b[p]; ++p) s += (char)b[p];
    out[word >> 24][word & 0xFFFFFF] = s;
  }
  return out;
}

Mat4 NodeMatrix(const Bytes &b, size_t o) {
  float t[3], r[3], s[3];
  for (int i = 0; i < 3; ++i) t[i] = BeF32(b, o + 4 + 4 * i), r[i] = BeF32(b, o + 16 + 4 * i), s[i] = BeF32(b, o + 28 + 4 * i);
  const double cx = std::cos(r[0]), sx = std::sin(r[0]), cy = std::cos(r[1]), sy = std::sin(r[1]), cz = std::cos(r[2]),
               sz = std::sin(r[2]);
  const double rot[3][3] = {{cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz},
                            {cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz},
                            {-sy, sx * cy, cx * cy}};
  Mat4 m = Identity();
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) m[i * 4 + j] = rot[i][j] * s[j];
    m[i * 4 + 3] = t[i];
  }
  return m;
}

Model LoadModel(const Bytes &b) {
  Model model;
  for (const Chunk &c : Chunks(b)) {
    auto secs = FipaSections(b, c.off);
    if (!secs) continue;
    if (Tag(b, c.off + 4) != "FMS") continue;
    std::map<std::string, size_t> by;
    for (const Chunk &s : *secs) by.emplace(s.tag, s.off);
    if (by.count("FMAT")) model.materials = ParseMaterials(b, by["FMAT"]);
    if (by.count("FMES")) model.meshes = ParseMeshes(b, by["FMES"]);
    if (by.count("FNTD")) {
      auto names = ParseNames(b, by["FNTD"]);
      const auto &files = names[1];
      if (!files.empty()) model.texture_names.resize(files.rbegin()->first + 1);
      for (const auto &[i, nm] : files) model.texture_names[i] = nm;
      for (const auto &[i, nm] : names[3])
        if (i < (int)model.materials.size()) model.materials[i].name = nm;
      for (const auto &[i, nm] : names[4])
        if (i < (int)model.meshes.size()) model.meshes[i].name = nm;
    }
    if (by.count("FNDL")) {
      const size_t F = by["FNDL"];
      const uint32_t n = Be32(b, F + 0x10);
      std::vector<int> parent(n), mesh(n);
      for (uint32_t k = 0; k < n; ++k) {
        const uint32_t w = Be32(b, F + 0x28 + 40 * k);
        parent[k] = w & 0x80000000 ? -1 : (int)((w >> 21) & 0x3FF);
        mesh[k] = w & 0x2000 ? (int)((w & 0x1FFF) >> 3) : -1;
      }
      std::vector<std::optional<Mat4>> world(n);
      std::function<Mat4(uint32_t, int)> get = [&](uint32_t i, int depth) -> Mat4 {
        if (!world[i]) {
          const Mat4 local = NodeMatrix(b, F + 0x28 + 40 * i);
          const int p = parent[i];
          world[i] = p >= 0 && (uint32_t)p != i && (uint32_t)p < n && depth < 64 ? Mul(get(p, depth + 1), local) : local;
        }
        return *world[i];
      };
      for (uint32_t k = 0; k < n; ++k) {
        const Mat4 w = get(k, 0);
        if (mesh[k] >= 0 && mesh[k] < (int)model.meshes.size()) model.meshes[mesh[k]].matrix = w;
      }
    }
    break;  // (the first FMS chunk)
  }
  return model;
}

// ---- writing meshes (model_write.py)

constexpr size_t kBlockPad = 0x80;
constexpr size_t kMaxBatch = 65535 - 65535 % 3;

struct NewMesh {
  std::vector<std::array<float, 3>> pos, nrm;
  std::vector<std::array<int, 4>> col;
  std::vector<std::array<float, 2>> uv;
  std::vector<Group> groups;
};

Bytes Block(const std::vector<std::array<uint8_t, 8>> &recs) {
  Bytes out;
  AddBe16(out, 0x8000), AddBe16(out, (uint16_t)recs.size());
  for (const auto &r : recs) out.insert(out.end(), r.begin(), r.end());
  AddZeros(out, kBlockPad);
  return out;
}

Bytes BuildRecord(const Bytes &b, size_t R, size_t rec_len, const NewMesh &mesh, const std::vector<Material> &materials) {
  const uint32_t groups_n = Be32(b, R) / 3;
  uint32_t offs[6];
  for (int i = 0; i < 6; ++i) offs[i] = Be32(b, R + 0x20 + 4 * i);
  const uint16_t nbone = Be16(b, R + 0x38), nuvset = Be16(b, R + 0x42);
  if (nbone || offs[4] || offs[5]) throw Error("skinned meshes can't be imported yet");
  uint32_t first = UINT32_MAX;
  for (uint32_t o : offs)
    if (o) first = std::min(first, o);
  const auto stream = DrawStream(b, R, groups_n, first);
  std::vector<const StreamItem *> blocks, batches;
  for (const auto &it : stream) (it.block ? blocks : batches).push_back(&it);
  std::vector<std::array<uint8_t, 8>> other;
  std::array<uint8_t, 8> mat_rec = {1, 0, 0, 0, 0, 0, 0, 0};
  bool have_mat = false;
  for (const auto &r : blocks[0]->recs) {
    if (r[0] != 1) other.push_back(r);
    else if (!have_mat) mat_rec = r, have_mat = true;
  }
  const std::vector<std::array<uint8_t, 8>> end_records =
      blocks.size() > 1 ? blocks[1]->recs : std::vector<std::array<uint8_t, 8>>{{2, 0, 0, 0x80, 0, 0, 0, 0}};
  const uint16_t flag_extra = batches.empty() ? 0x400 : batches[0]->flags & ~(0x200 | 0x40 | 0x20);
  const StreamItem &last = stream.back();
  const size_t stream_end = last.pos + 4 + 8 * last.recs.size() + kBlockPad;
  size_t old_verts = 0;
  for (const auto *bt : batches) old_verts += bt->cnt;
  const long reserve = (long)first - (long)stream_end;

  const bool has_nrm = !mesh.nrm.empty(), has_col = !mesh.col.empty(), has_uv = !mesh.uv.empty();
  Bytes out(b.begin() + R, b.begin() + R + 0x48);
  Bytes body;
  uint32_t prims = 0, batch_count = 0;
  const Bytes end_block = Block(end_records);
  for (size_t gi = 0; gi < mesh.groups.size(); ++gi) {
    const Group &g = mesh.groups[gi];
    const int mat = g.material;
    const int layers = mat < (int)materials.size() ? materials[mat].layers : 1;
    auto rec = mat_rec;
    rec[4] = (uint8_t)(mat >> 8), rec[5] = (uint8_t)mat;
    std::vector<std::array<uint8_t, 8>> srecs = {rec};
    srecs.insert(srecs.end(), other.begin(), other.end());
    const Bytes state = Block(srecs);
    if (gi) body.insert(body.end(), end_block.begin(), end_block.end()), body.insert(body.end(), state.begin(), state.end());
    else out.insert(out.end(), state.begin(), state.end());
    const uint16_t flags = flag_extra | (has_col ? 0x200 : 0) | (has_uv ? 0x40 : 0);
    std::vector<Vert> verts;
    for (const Tri &t : g.tris) verts.insert(verts.end(), t.begin(), t.end());
    for (size_t s = 0; s < verts.size(); s += kMaxBatch) {
      const size_t n = std::min(kMaxBatch, verts.size() - s);
      if (s) body.insert(body.end(), end_block.begin(), end_block.end()), body.insert(body.end(), state.begin(), state.end());
      AddBe16(body, flags), AddBe16(body, (uint16_t)n);
      for (size_t i = s; i < s + n; ++i) {
        const Vert &v = verts[i];
        AddBe16(body, (uint16_t)v.p);
        if (has_nrm) AddBe16(body, (uint16_t)v.n);
        if (has_col) AddBe16(body, (uint16_t)v.c);
        if (has_uv)
          for (int l = 0; l < layers; ++l) AddBe16(body, (uint16_t)v.t);
      }
      prims += (uint32_t)(n / 3);
      ++batch_count;
    }
  }
  body.insert(body.end(), end_block.begin(), end_block.end());
  if (out.size() != 0xDC) throw Error("unexpected state block size");
  out.insert(out.end(), body.begin(), body.end());
  size_t new_verts = 0;
  for (const Group &g : mesh.groups) new_verts += 3 * g.tris.size();
  const long scaled = old_verts ? (long)((reserve * (long)new_verts + (long)old_verts - 1) / (long)old_verts)
                                : reserve * (long)new_verts;
  AddZeros(out, (size_t)std::max({reserve, scaled, 0L}));

  uint32_t new_offs[4] = {};
  auto align_out = [&] { AddZeros(out, Align(R + out.size()) - (R + out.size())); };
  if (!mesh.pos.empty()) {
    align_out(), new_offs[0] = (uint32_t)out.size();
    for (const auto &p : mesh.pos) AddF32(out, p[0]), AddF32(out, p[1]), AddF32(out, p[2]);
  }
  if (has_nrm) {
    align_out(), new_offs[1] = (uint32_t)out.size();
    for (const auto &p : mesh.nrm) AddF32(out, p[0]), AddF32(out, p[1]), AddF32(out, p[2]);
  }
  if (has_col) {
    align_out(), new_offs[2] = (uint32_t)out.size();
    for (const auto &c : mesh.col)
      for (int i = 0; i < 4; ++i) out.push_back((uint8_t)c[i]);
  }
  if (has_uv) {
    align_out(), new_offs[3] = (uint32_t)out.size();
    AddZeros(out, 4);  // texcoords start 4 bytes in
    for (const auto &t : mesh.uv) AddF32(out, t[0]), AddF32(out, t[1]);
  }
  AddZeros(out, Align(R + out.size()) - (R + out.size()) + 0x80);  // records end aligned + 0x80 spare
  AddZeros(out, (size_t)((((long)rec_len - (long)out.size()) % 32 + 32) % 32));

  PutBe32(out, 0, 3 * batch_count), PutBe32(out, 4, prims);
  float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
  for (const auto &p : mesh.pos)
    for (int i = 0; i < 3; ++i) lo[i] = std::min(lo[i], p[i]), hi[i] = std::max(hi[i], p[i]);
  for (int i = 0; i < 3; ++i) {
    uint32_t u;
    std::memcpy(&u, &lo[i], 4), PutBe32(out, 8 + 4 * i, u);
    std::memcpy(&u, &hi[i], 4), PutBe32(out, 20 + 4 * i, u);
  }
  for (int i = 0; i < 4; ++i) PutBe32(out, 0x20 + 4 * i, new_offs[i]);
  PutBe32(out, 0x30, 0), PutBe32(out, 0x34, 0);
  const uint16_t counts[6] = {0, (uint16_t)mesh.pos.size(), (uint16_t)mesh.nrm.size(), (uint16_t)mesh.col.size(),
                              (uint16_t)mesh.uv.size(), (uint16_t)(has_uv ? nuvset : 0)};
  for (int i = 0; i < 6; ++i) PutBe16(out, 0x38 + 2 * i, counts[i]);
  return out;
}

// pBin chunk table after chunk ci grew by delta
Bytes ShiftChunks(const Bytes &old, Bytes out, size_t ci, long delta) {
  const auto chunks = Chunks(old);
  for (size_t k = 0; k < chunks.size(); ++k) {
    const size_t size = k == ci ? chunks[k].size + delta : chunks[k].size;
    const size_t off = k > ci ? chunks[k].off + delta : chunks[k].off;
    const size_t where = k == 0 ? 0x18 : 0x28 + 16 * (k - 1);
    PutBe32(out, where, (uint32_t)size), PutBe32(out, where + 4, (uint32_t)off);
  }
  return out;
}

Bytes ReplaceMeshes(const Bytes &b, const std::map<int, NewMesh> &meshes, const std::vector<Material> &materials) {
  const auto chunks = Chunks(b);
  for (size_t ci = 0; ci < chunks.size(); ++ci) {
    const size_t C = chunks[ci].off;
    auto secs = FipaSections(b, C);
    if (!secs || Tag(b, C + 4) != "FMS") continue;
    size_t si = 0;
    while (si < secs->size() && (*secs)[si].tag != "FMES") ++si;
    if (si == secs->size()) throw Error("no FMES section");
    const size_t F = (*secs)[si].off, FZ = (*secs)[si].size;
    const uint32_t n = Be32(b, F + 0x10);
    std::vector<uint32_t> recs(n);
    for (uint32_t k = 0; k < n; ++k) recs[k] = Be32(b, F + 0x28 + 4 * k);
    Bytes fmes(b.begin() + F, b.begin() + F + recs[0]);
    std::vector<uint32_t> new_recs;
    for (uint32_t k = 0; k < n; ++k) {
      const size_t R = F + recs[k], L = (k + 1 < n ? recs[k + 1] : FZ) - recs[k];
      new_recs.push_back((uint32_t)fmes.size());
      auto it = meshes.find((int)k);
      if (it != meshes.end()) {
        const Bytes rec = BuildRecord(b, R, L, it->second, materials);
        fmes.insert(fmes.end(), rec.begin(), rec.end());
      } else {
        Need(b, R, L);
        fmes.insert(fmes.end(), b.begin() + R, b.begin() + R + L);
      }
    }
    const long delta = (long)fmes.size() - (long)FZ;
    for (uint32_t k = 0; k < n; ++k) PutBe32(fmes, 0x28 + 4 * k, new_recs[k]);
    if (delta % 32) throw Error("record sizes must change by multiples of 32");
    Bytes out(b.begin(), b.begin() + F);
    out.insert(out.end(), fmes.begin(), fmes.end());
    out.insert(out.end(), b.begin() + F + FZ, b.end());
    // FIPA section table (little-endian): the FMES size, later section offsets
    const uint32_t m = Le32(b, C + 0x10);
    for (uint32_t k = 0; k < m; ++k) {
      const size_t e = C + 0x20 + 16 * k;
      if (k == si) PutLe32(out, e, Le32(b, e) + (uint32_t)delta);
      else if (k > si) PutLe32(out, e + 4, Le32(b, e + 4) + (uint32_t)delta);
    }
    return ShiftChunks(b, std::move(out), ci, delta);
  }
  throw Error("no FMS chunk");
}

Bytes ReplaceTextures(const Bytes &b, const std::map<int, Bytes> &tpls) {
  const auto chunks = Chunks(b);
  for (size_t ci = 0; ci < chunks.size(); ++ci) {
    const size_t C = chunks[ci].off;
    if (C + 8 > b.size() || std::memcmp(&b[C + 4], "FTEX", 4)) continue;
    const auto secs = *FipaSections(b, C);
    const size_t base = C + 0x20 + 16 * secs.size();
    Bytes head(b.begin() + C, b.begin() + (secs.empty() ? base : secs[0].off));
    Bytes body;
    for (size_t k = 0; k < secs.size(); ++k) {
      auto it = tpls.find((int)k);
      Need(b, secs[k].off, secs[k].size);
      const Bytes data = it != tpls.end() ? it->second : Bytes(b.begin() + secs[k].off, b.begin() + secs[k].off + secs[k].size);
      if (data.size() % 32) throw Error("TPL sizes must be multiples of 32 bytes");
      PutLe32(head, 0x20 + 16 * k, (uint32_t)data.size());
      PutLe32(head, 0x24 + 16 * k, (uint32_t)(head.size() - (base - C) + body.size()));
      body.insert(body.end(), data.begin(), data.end());
    }
    Bytes chunk = head;
    chunk.insert(chunk.end(), body.begin(), body.end());
    const long delta = (long)chunk.size() - (long)chunks[ci].size;
    if (delta % 32) throw Error("texture chunk must change by a multiple of 32 bytes");
    Bytes out(b.begin(), b.begin() + C);
    out.insert(out.end(), chunk.begin(), chunk.end());
    out.insert(out.end(), b.begin() + C + chunks[ci].size, b.end());
    return ShiftChunks(b, std::move(out), ci, delta);
  }
  throw Error("model has no textures");
}

// names in the FNTD tables, same length (model.py rename)
Bytes Rename(const Bytes &b, const std::map<std::string, std::string> &renames) {
  Bytes out = b;
  std::set<std::string> found;
  for (const Chunk &c : Chunks(b)) {
    auto secs = FipaSections(b, c.off);
    if (!secs) continue;
    for (const Chunk &s : *secs) {
      if (s.tag != "FNTD") continue;
      const uint32_t count = Be32(b, s.off + 0x10);
      const size_t pool = s.off + 0x28 + 12 * (size_t)count;
      for (const auto &[from, to] : renames) {
        if (from.size() != to.size())
          throw Error("new name '" + to + "' must be " + std::to_string(from.size()) + " characters, like '" + from + "'");
        for (uint32_t i = 0; i < count; ++i) {
          const size_t p = pool + Be32(b, s.off + 0x28 + 12 * i + 8);
          if (p + from.size() + 1 <= out.size() && !std::memcmp(&out[p], from.data(), from.size()) && !out[p + from.size()]) {
            std::memcpy(&out[p], to.data(), to.size());
            found.insert(from);
          }
        }
      }
    }
  }
  for (const auto &[from, to] : renames)
    if (!found.count(from)) throw Error("no name " + from + " in this model");
  return out;
}

// skeleton nodes scaled by name, multiplying their own scale (model.py scale_nodes): "Bone_Root"
// scales a whole character
Bytes ScaleNodes(const Bytes &b, const std::map<std::string, double> &scales) {
  Bytes out = b;
  std::set<std::string> found;
  for (const Chunk &c : Chunks(b)) {
    auto secs = FipaSections(b, c.off);
    if (!secs || Tag(b, c.off + 4) != "FMS") continue;
    std::map<std::string, size_t> by;
    for (const Chunk &s : *secs) by.emplace(s.tag, s.off);
    if (!by.count("FNDL") || !by.count("FNTD")) continue;
    const size_t F = by["FNDL"], N = by["FNTD"];
    Need(b, F + 8, 1);
    Need(b, N + 8, 1);
    const bool be = b[F + 8] != 0;
    if (!be || !b[N + 8]) throw Error("little-endian models can't be scaled yet");
    const uint32_t count = Be32(b, F + 0x10);
    auto names = ParseNames(b, N);   // (a variable: the loop reads one of its maps)
    for (const auto &[i, name] : names[0]) {
      auto it = scales.find(name);
      if (it == scales.end() || (uint32_t)i >= count) continue;
      const size_t o = F + 0x28 + 40 * (size_t)i + 28;
      Need(b, o, 12);
      for (int k = 0; k < 3; ++k) {
        const float v = (float)(BeF32(out, o + 4 * k) * it->second);
        uint32_t u;
        std::memcpy(&u, &v, 4);
        PutBe32(out, o + 4 * k, u);
      }
      found.insert(name);
    }
  }
  for (const auto &[name, f] : scales)
    if (!found.count(name)) throw Error("no node " + name + " in this model");
  return out;
}

// ---- glTF (gltf_import.py)

struct Gltf {
  json doc;
  std::vector<Bytes> bins;
};

Bytes Base64(const std::string &s) {
  Bytes out;
  uint32_t acc = 0;
  int bits = 0;
  for (char ch : s) {
    int v;
    if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
    else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
    else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
    else if (ch == '+' || ch == '-') v = 62;
    else if (ch == '/' || ch == '_') v = 63;
    else continue;
    acc = acc << 6 | v, bits += 6;
    if (bits >= 8) bits -= 8, out.push_back((uint8_t)(acc >> bits));
  }
  return out;
}

Gltf ReadGltf(const fs::path &path) {
  const Bytes data = ReadFile(path);
  Gltf g;
  if (data.size() >= 20 && !std::memcmp(data.data(), "glTF", 4)) {
    const uint32_t jl = Le32(data, 12);
    Need(data, 20, jl);
    g.doc = json::parse(data.begin() + 20, data.begin() + 20 + jl);
    const size_t rest = 20 + jl;
    if (data.size() >= rest + 8) {
      const uint32_t bl = Le32(data, rest);
      Need(data, rest + 8, bl);
      g.bins.emplace_back(data.begin() + rest + 8, data.begin() + rest + 8 + bl);
    } else {
      g.bins.emplace_back();
    }
  } else {
    g.doc = json::parse(data.begin(), data.end());
    for (const auto &buf : g.doc.value("buffers", json::array())) {
      const std::string uri = buf.value("uri", "");
      if (uri.rfind("data:", 0) == 0) g.bins.push_back(Base64(uri.substr(uri.find(',') + 1)));
      else g.bins.push_back(ReadFile(path.parent_path() / uri));
    }
  }
  return g;
}

// an accessor's values (count x components), as doubles
std::vector<std::vector<double>> Accessor(const Gltf &g, int i) {
  const json &a = g.doc.at("accessors").at(i);
  if (a.contains("sparse")) throw Error("sparse glTF accessors aren't supported; re-export without them");
  const json &v = g.doc.at("bufferViews").at(a.at("bufferView").get<int>());
  const int ct = a.at("componentType");
  static const std::map<std::string, int> ncomp = {{"SCALAR", 1}, {"VEC2", 2}, {"VEC3", 3}, {"VEC4", 4}, {"MAT4", 16}};
  const int n = ncomp.at(a.at("type").get<std::string>());
  const int size = ct == 5120 || ct == 5121 ? 1 : ct == 5122 || ct == 5123 ? 2 : 4;
  const size_t start = v.value("byteOffset", 0) + a.value("byteOffset", 0);
  const size_t stride = v.value("byteStride", 0) ? (size_t)v.value("byteStride", 0) : (size_t)size * n;
  const Bytes &raw = g.bins.at(v.value("buffer", 0));
  const bool norm = a.value("normalized", false);
  const size_t count = a.at("count");
  std::vector<std::vector<double>> out(count, std::vector<double>(n));
  for (size_t r = 0; r < count; ++r)
    for (int c = 0; c < n; ++c) {
      const size_t o = start + r * stride + (size_t)c * size;
      Need(raw, o, size);
      const uint8_t *p = &raw[o];
      double x;
      switch (ct) {
        case 5120: x = (int8_t)p[0]; if (norm) x /= 127; break;
        case 5121: x = p[0]; if (norm) x /= 255; break;
        case 5122: x = (int16_t)(p[0] | p[1] << 8); if (norm) x /= 32767; break;
        case 5123: x = (uint16_t)(p[0] | p[1] << 8); if (norm) x /= 65535; break;
        case 5125: x = (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); if (norm) x /= 4294967295.0; break;
        case 5126: { uint32_t u = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; float f; std::memcpy(&f, &u, 4); x = f; break; }
        default: throw Error("unknown glTF component type");
      }
      out[r][c] = x;
    }
  return out;
}

Mat4 GltfNodeMatrix(const json &node) {
  Mat4 m = Identity();
  if (node.contains("matrix")) {
    const auto &l = node["matrix"];
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) m[i * 4 + j] = l.at(j * 4 + i).get<double>();
    return m;
  }
  const json t = node.value("translation", json::array({0, 0, 0}));
  const json q = node.value("rotation", json::array({0, 0, 0, 1}));
  const json s = node.value("scale", json::array({1, 1, 1}));
  const double x = q[0], y = q[1], z = q[2], w = q[3];
  const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                          {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                          {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) m[i * 4 + j] = r[i][j] * s[j].get<double>();
    m[i * 4 + 3] = t[i].get<double>();
  }
  return m;
}

// keys for de-duplicating vertex values the way Python tuples compare (0.0 == -0.0)
uint32_t FloatKey(float f) {
  if (f == 0) f = 0;
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

template <typename V, typename K>
struct Pool {
  std::vector<V> values;
  std::map<K, int> index;
  int Add(const V &v, const K &k) {
    auto [it, added] = index.emplace(k, (int)values.size());
    if (added) values.push_back(v);
    return it->second;
  }
};

struct ImportResult {
  Bytes data;
  int meshes = 0;
};

ImportResult ImportMeshes(const Bytes &cmp, const fs::path &gltf_path, const std::string &who) {
  const Model model = LoadModel(cmp);
  const Gltf g = ReadGltf(gltf_path);
  const json nodes = g.doc.value("nodes", json::array());
  std::vector<int> parent(nodes.size(), -1);
  for (size_t i = 0; i < nodes.size(); ++i)
    for (const auto &c : nodes[i].value("children", json::array())) parent.at(c.get<int>()) = (int)i;
  std::vector<std::optional<Mat4>> worlds(nodes.size());
  std::function<Mat4(int)> world = [&](int i) -> Mat4 {
    if (!worlds[i]) worlds[i] = parent[i] >= 0 ? Mul(world(parent[i]), GltfNodeMatrix(nodes[i])) : GltfNodeMatrix(nodes[i]);
    return *worlds[i];
  };
  std::map<std::string, int> mat_by_name;
  for (size_t i = 0; i < model.materials.size(); ++i) mat_by_name[model.materials[i].name.value_or("\x01")] = (int)i;

  std::map<int, std::vector<int>> found;
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (!nodes[i].contains("mesh")) continue;
    const std::string name = nodes[i].value("name", "");
    size_t d = 0;
    while (d < name.size() && std::isdigit((unsigned char)name[d])) ++d;
    if (!d || d >= name.size() || name[d] != '_') {
      std::cout << "[Mods] " << who << ": skipped object '" << name << "': its name doesn't start with a mesh number" << std::endl;
      continue;
    }
    const int k = std::stoi(name.substr(0, d));
    if (k >= (int)model.meshes.size()) {
      std::cout << "[Mods] " << who << ": skipped object '" << name << "': the model has no mesh " << k << std::endl;
      continue;
    }
    found[k].push_back((int)i);
  }

  std::map<int, NewMesh> out_meshes;
  for (const auto &[k, node_ids] : found) {
    const Mesh &orig = model.meshes[k];
    if (orig.bones) {
      std::cout << "[Mods] " << who << ": skipped mesh " << k << " (" << orig.name << "): skinned (character) meshes can't be imported yet" << std::endl;
      continue;
    }
    const Mat4 to_local = Inverse<4>(orig.matrix);
    Pool<std::array<float, 3>, std::array<uint32_t, 3>> P, N;
    Pool<std::array<int, 4>, std::array<int, 4>> Cl;
    Pool<std::array<float, 2>, std::array<uint32_t, 2>> T;
    auto add3 = [](auto &pool, std::array<float, 3> v) { return pool.Add(v, {FloatKey(v[0]), FloatKey(v[1]), FloatKey(v[2])}); };
    auto add2 = [](auto &pool, std::array<float, 2> v) { return pool.Add(v, {FloatKey(v[0]), FloatKey(v[1])}); };
    std::vector<int> order;  // materials in first-seen order
    std::map<int, std::vector<Tri>> groups;

    for (int ni : node_ids) {
      const json &mesh = g.doc.at("meshes").at(nodes[ni].at("mesh").get<int>());
      const Mat4 xf = Mul(to_local, world(ni));
      std::array<double, 9> a3;
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) a3[i * 3 + j] = xf[i * 4 + j];
      const auto inv3 = Inverse<3>(a3);  // normals: inverse transpose
      for (const json &prim : mesh.at("primitives")) {
        if (prim.value("mode", 4) != 4) throw Error("mesh " + std::to_string(k) + ": only triangle meshes can be imported");
        const json &attrs = prim.at("attributes");
        auto pos = Accessor(g, attrs.at("POSITION").get<int>());
        for (auto &p : pos) {
          double q[3];
          for (int i = 0; i < 3; ++i) q[i] = xf[i * 4] * p[0] + xf[i * 4 + 1] * p[1] + xf[i * 4 + 2] * p[2] + xf[i * 4 + 3];
          p.assign(q, q + 3);
        }
        std::optional<std::vector<std::vector<double>>> nrm, uv, col;
        if (attrs.contains("NORMAL")) {
          nrm = Accessor(g, attrs["NORMAL"].get<int>());
          for (auto &n : *nrm) {
            double q[3];
            for (int i = 0; i < 3; ++i) q[i] = inv3[i] * n[0] + inv3[3 + i] * n[1] + inv3[6 + i] * n[2];
            const double len = std::max(std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]), 1e-9);
            n = {q[0] / len, q[1] / len, q[2] / len};
          }
        }
        if (attrs.contains("TEXCOORD_0")) uv = Accessor(g, attrs["TEXCOORD_0"].get<int>());
        if (attrs.contains("COLOR_0")) col = Accessor(g, attrs["COLOR_0"].get<int>());
        std::vector<size_t> idx;
        if (prim.contains("indices"))
          for (const auto &r : Accessor(g, prim["indices"].get<int>())) idx.push_back((size_t)r[0]);
        else
          for (size_t i = 0; i < pos.size(); ++i) idx.push_back(i);
        int mat = orig.groups.empty() ? 0 : orig.groups[0].material;
        if (prim.contains("material")) {
          const json &m = g.doc.at("materials").at(prim["material"].get<int>());
          auto it = mat_by_name.find(m.contains("name") ? m["name"].get<std::string>() : std::string("\x01"));
          if (it != mat_by_name.end()) mat = it->second;
        }
        const bool additive = mat < (int)model.materials.size() && model.materials[mat].additive == 2;
        if (col)
          for (auto &c : *col) {
            if (c.size() == 3) c.push_back(1.0);
            if (additive) c = {c[0] * c[3], c[1] * c[3], c[2] * c[3], 1.0};  // undo the export's light -> opacity
          }
        std::vector<Vert> verts;
        for (size_t vi : idx) {
          if (vi >= pos.size()) throw Error("a glTF index is out of range");
          Vert v{add3(P, {(float)pos[vi][0], (float)pos[vi][1], (float)pos[vi][2]}), 0, 0, 0};
          if (nrm) v.n = add3(N, {(float)(*nrm)[vi][0], (float)(*nrm)[vi][1], (float)(*nrm)[vi][2]});
          if (col) {
            std::array<int, 4> c;
            for (int i = 0; i < 4; ++i) c[i] = (int)std::nearbyint(std::clamp((*col)[vi][i], 0.0, 1.0) * 255);
            v.c = Cl.Add(c, c);
          }
          if (uv) v.t = add2(T, {(float)(*uv)[vi][0], (float)(*uv)[vi][1]});
          verts.push_back(v);
        }
        if (!groups.count(mat)) order.push_back(mat);
        auto &tris = groups[mat];
        for (size_t i = 0; i + 2 < verts.size(); i += 3) tris.push_back({verts[i + 2], verts[i + 1], verts[i]});  // game winds clockwise
      }
    }

    // material groups the file doesn't contain keep their original faces
    std::vector<int> kept;
    for (const Group &grp : orig.groups) {
      if (groups.count(grp.material) || grp.tris.empty()) continue;
      if (std::find(kept.begin(), kept.end(), grp.material) == kept.end()) kept.push_back(grp.material);
    }
    std::map<int, std::vector<Tri>> kept_tris;
    for (const Group &grp : orig.groups) {
      if (std::find(kept.begin(), kept.end(), grp.material) == kept.end()) continue;
      for (const Tri &tri : grp.tris) {
        Tri tv;
        for (int i = 0; i < 3; ++i) {
          const Vert &v = tri[i];
          const std::array<float, 3> p = orig.slot[0] && v.p >= 0 ? orig.pos[v.p] : std::array<float, 3>{0, 0, 0};
          const std::array<float, 3> n = orig.slot[1] && v.n >= 0 ? orig.nrm[v.n] : std::array<float, 3>{0, 1, 0};
          const std::array<int, 4> c = orig.slot[2] && v.c >= 0 ? orig.col[v.c] : std::array<int, 4>{255, 255, 255, 255};
          const std::array<float, 2> t = orig.slot[3] && v.t >= 0 ? orig.uv[v.t] : std::array<float, 2>{0, 0};
          tv[i] = {add3(P, p), add3(N, n), Cl.Add(c, c), add2(T, t)};
        }
        kept_tris[grp.material].push_back(tv);
      }
    }
    for (int m : kept) order.push_back(m), groups[m] = std::move(kept_tris[m]);
    if (!kept.empty()) {
      std::string names;
      for (int m : kept)
        names += (names.empty() ? "" : ", ") +
                 (m < (int)model.materials.size() ? model.materials[m].name.value_or(std::to_string(m)) : std::to_string(m));
      std::cout << "[Mods] " << who << ": mesh " << k << ": kept the original faces for materials not in the file (" << names << ")" << std::endl;
    }

    NewMesh nm;
    nm.pos = P.values, nm.nrm = N.values, nm.col = Cl.values, nm.uv = T.values;
    if (orig.col.empty()) nm.col.clear();
    if (orig.uv.empty()) nm.uv.clear();
    if (nm.col.empty() && !orig.col.empty()) nm.col = {{255, 255, 255, 255}};
    for (int m : order) nm.groups.push_back({m, std::move(groups[m])});
    out_meshes[k] = std::move(nm);
  }
  return {ReplaceMeshes(cmp, out_meshes, model.materials), (int)out_meshes.size()};
}

// ---- textures: a small stand-in in the model, the PNG drawn in its place

// A TPL like the original (same header settings) holding an 8x8 CMPR image whose bits are unique to
// this replacement; the PNG is registered under that image's texture name
Bytes StandIn(const Bytes &old_tpl, const std::string &png) {
  const uint32_t ih = Be32(old_tpl, 12);
  const uint32_t doff = Be32(old_tpl, ih + 8);
  Need(old_tpl, 0, doff);
  Bytes out(old_tpl.begin(), old_tpl.begin() + doff);
  PutBe16(out, ih, 8), PutBe16(out, ih + 2, 8), PutBe32(out, ih + 4, 14);
  static uint64_t serial = 0;
  const uint64_t id[2] = {0x9E3779B97F4A7C15ull * ++serial, std::hash<std::string>()(png) ^ 0xA7A9AD3C0FFEEull};
  Bytes data;
  for (int blk = 0; blk < 4; ++blk) {
    AddBe16(data, 0x8410), AddBe16(data, 0x840F);  // grey; c0 > c1: four opaque colours
    AddBe32(data, (uint32_t)(id[blk / 2] >> (32 * (blk & 1))));
  }
  out.insert(out.end(), data.begin(), data.end());
  AddZeros(out, (32 - out.size() % 32) % 32);
  hle::hires::Register(hle::hires::Name(8, 8, 14, data.data(), (uint32_t)data.size(), nullptr, 0), png);
  return out;
}

Bytes ImportTextures(const Bytes &b, const std::map<std::string, fs::path> &images, const std::string &who, int &count) {
  const Model model = LoadModel(b);
  std::optional<std::vector<Chunk>> secs;
  for (const Chunk &c : Chunks(b))
    if (c.off + 8 <= b.size() && !std::memcmp(&b[c.off + 4], "FTEX", 4)) {
      secs = FipaSections(b, c.off);
      break;
    }
  if (!secs) throw Error("model has no textures");
  std::map<int, Bytes> tpls;
  for (const auto &[key, png] : images) {
    int k = -1;
    if (!key.empty() && std::all_of(key.begin(), key.end(), ::isdigit)) {
      k = std::stoi(key);
    } else {
      for (size_t i = 0; i < model.texture_names.size(); ++i)
        if (model.texture_names[i] == key) { k = (int)i; break; }
    }
    if (k < 0 || k >= (int)secs->size()) {
      std::string have;
      for (size_t i = 0; i < model.texture_names.size(); ++i)
        have += (have.empty() ? "" : ", ") + model.texture_names[i].value_or(std::to_string(i));
      throw Error("no texture '" + key + "'; this model has: " + have);
    }
    if (!fs::exists(png)) throw Error("missing " + png.string());
    const Chunk &s = (*secs)[k];
    Need(b, s.off, s.size);
    tpls[k] = StandIn(Bytes(b.begin() + s.off, b.begin() + s.off + s.size), png.string());
    ++count;
  }
  return ReplaceTextures(b, tpls);
}

// ---- crop archives (crop_archive.py)

const char *kArchives[] = {"all", "spring", "summer", "automn", "winter"};

struct CropModel {
  uint16_t group, number;
  Bytes data;
};
struct CropArchive {
  Bytes header;
  std::vector<CropModel> models;
  bool changed = false;
};

CropArchive ParseCrop(const Bytes &b) {
  const auto ch = Chunks(b);
  if (ch.empty() || ch[0].tag != "DAT") throw Error("not a crop model archive");
  for (size_t i = 1; i < ch.size(); ++i)
    if (ch[i].tag != "CMP") throw Error("not a crop model archive");
  const uint32_t n = Be32(b, ch[0].off);
  if (n != ch.size() - 1) throw Error("crop archive: ID count doesn't match the model count");
  CropArchive a;
  a.header.assign(b.begin(), b.begin() + 0x18);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t id = Be32(b, ch[0].off + 4 + 4 * i);
    Need(b, ch[i + 1].off, ch[i + 1].size);
    a.models.push_back({(uint16_t)(id >> 16), (uint16_t)id, Bytes(b.begin() + ch[i + 1].off, b.begin() + ch[i + 1].off + ch[i + 1].size)});
  }
  return a;
}

Bytes BuildCrop(const CropArchive &a) {
  const size_t n = a.models.size() + 1;
  Bytes dat;
  AddBe32(dat, (uint32_t)a.models.size());
  for (const auto &m : a.models) AddBe32(dat, (uint32_t)m.group << 16 | m.number);
  std::vector<std::pair<size_t, size_t>> layout;  // (offset, size)
  size_t pos = Align(0x20 + 16 * n);
  for (size_t k = 0; k < n; ++k) {
    const size_t size = k ? a.models[k - 1].data.size() : dat.size();
    layout.push_back({pos, size});
    pos = Align(pos + size);
  }
  Bytes out(pos, 0);
  std::copy(a.header.begin(), a.header.end(), out.begin());
  PutBe32(out, 0x14, (uint32_t)n);
  PutBe32(out, 0x18, (uint32_t)layout[0].second), PutBe32(out, 0x1C, (uint32_t)layout[0].first);
  for (size_t k = 0; k < n; ++k) {
    const size_t e = 0x20 + 16 * k;
    std::memcpy(&out[e], k ? "CMP" : "DAT", 3);
    if (k + 1 < n) PutBe32(out, e + 8, (uint32_t)layout[k + 1].second), PutBe32(out, e + 12, (uint32_t)layout[k + 1].first);
    const Bytes &data = k ? a.models[k - 1].data : dat;
    std::copy(data.begin(), data.end(), out.begin() + layout[k].first);
  }
  out.resize(layout.back().first + layout.back().second);
  return out;
}

// copies take their new number in their names (T_CRP041_KABU -> T_CRP300_KABU)
Bytes Renumber(const Bytes &b, int from, int to) {
  if (from > 999 || to > 999) return b;
  char a[8], z[8];
  std::snprintf(a, sizeof a, "CRP%03d", from), std::snprintf(z, sizeof z, "CRP%03d", to);
  std::map<std::string, std::string> renames;
  for (const Chunk &c : Chunks(b)) {
    auto secs = FipaSections(b, c.off);
    if (!secs) continue;
    for (const Chunk &s : *secs) {
      if (s.tag != "FNTD") continue;
      for (const auto &[kind, entries] : ParseNames(b, s.off))
        for (const auto &[i, name] : entries) {
          std::string nn = name;
          for (size_t p = nn.find(a); p != std::string::npos; p = nn.find(a, p + 6)) {
            const std::string rest = nn.substr(p + 6);
            if (rest.empty() || rest[0] == '_' || rest.rfind("Shape", 0) == 0) nn.replace(p, 6, z);
          }
          if (nn != name) renames[name] = nn;
        }
    }
  }
  return renames.empty() ? b : Rename(b, renames);
}

// ---- mods

struct Mod {
  std::string name;
  fs::path dir;
  json doc;
};

// "house_themes": {"cute": {"3": {"outside": {"textures": {...}, "model": "x.glb"}, "inside": {...}}}}
// restyles a theme of the house at House Lv. 2-4: it becomes "models" / "textures" entries of that
// theme's files, BLD / INS number 1 + 4 * (level - 2) + theme (the game's bld_model.dat row 0 and
// ins.pBin interior 0 hold 0..12 in this order; apmod/house_themes.py does the same expansion).
void ExpandHouseThemes(json &doc, const std::string &who, std::vector<std::string> *errors) {
  auto it = doc.find("house_themes");
  if (it == doc.end() || !it->is_object()) return;
  static const char *kThemes[] = {"casual", "luxury", "country", "cute"};
  auto fail = [&](const std::string &e) { if (errors) errors->push_back(who + ": house_themes: " + e); };
  json models = doc.contains("models") && doc["models"].is_object() ? doc["models"] : json::object();
  json textures = doc.contains("textures") && doc["textures"].is_object() ? doc["textures"] : json::object();
  for (const auto &[tkey, levels] : it->items()) {
    std::string t = tkey;
    std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    int theme = -1;
    for (int k = 0; k < 4; k++)
      if (t == kThemes[k] || t == std::to_string(k)) theme = k;
    if (theme < 0 || !levels.is_object()) { fail("unknown theme " + tkey); continue; }
    for (const auto &[lkey, parts] : levels.items()) {
      const int level = lkey.size() == 1 && lkey[0] >= '2' && lkey[0] <= '4' ? lkey[0] - '0' : -1;
      if (level < 0 || !parts.is_object()) { fail(tkey + ": level " + lkey + " (use 2, 3 or 4)"); continue; }
      char num[8];
      std::snprintf(num, sizeof num, "%03d", 1 + 4 * (level - 2) + theme);
      for (const auto &[part, spec] : parts.items()) {
        std::string rel;
        if (part == "outside") rel = std::string("cg/3d/bld/bld_p/BLD") + num + ".cmp";
        else if (part == "inside") rel = std::string("cg/3d/ins/ins_p/INS") + num + ".cmp";
        else { fail(tkey + " " + lkey + ": " + part + " (use outside or inside)"); continue; }
        if (!spec.is_object()) continue;
        if (spec.contains("model") && spec["model"].is_string()) models[rel] = spec["model"];
        if (spec.contains("textures") && spec["textures"].is_object()) {
          if (!textures.contains(rel) || !textures[rel].is_object()) textures[rel] = json::object();
          for (const auto &[k, v] : spec["textures"].items()) textures[rel][k] = v;
        }
      }
    }
  }
  if (!models.empty()) doc["models"] = models;
  if (!textures.empty()) doc["textures"] = textures;
}

std::vector<Mod> LoadMods(const std::string &folder, std::vector<std::string> *errors) {
  std::vector<Mod> mods;
  std::vector<fs::path> files;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(folder, ec))
    if (fs::exists(e.path() / "mod.json")) files.push_back(e.path() / "mod.json");
  std::sort(files.begin(), files.end());
  for (const fs::path &f : files) {
    Mod m;
    try {
      std::ifstream in(f);
      m.doc = json::parse(in);
    } catch (const std::exception &e) {
      if (errors) errors->push_back(f.string() + ": " + e.what());
      continue;
    }
    if (!m.doc.value("enabled", true)) continue;
    m.doc = mod_settings::Apply(m.doc, f.parent_path(), errors);
    m.name = m.doc.value("name", f.parent_path().filename().string());
    ExpandHouseThemes(m.doc, m.name, errors);
    m.dir = f.parent_path();
    mods.push_back(std::move(m));
  }
  std::stable_sort(mods.begin(), mods.end(),
                   [](const Mod &a, const Mod &b) { return a.doc.value("priority", 0.0) < b.doc.value("priority", 0.0); });
  return mods;
}

// a key's object, or an empty one (a reference: iterating items() of a temporary would dangle)
const json &Sub(const json &j, const std::string &key) {
  static const json empty = json::object();
  auto it = j.find(key);
  return it != j.end() && it->is_object() ? *it : empty;
}

std::map<std::string, fs::path> TextureSpec(const Mod &m, const json &spec) {
  std::map<std::string, fs::path> out;
  for (const auto &[k, v] : spec.items()) out[k] = m.dir / v.get<std::string>();
  return out;
}

}  // namespace

// ---- 2D pictures (TPL files and TPLs inside U8 archives): no file is rebuilt; the PNG is drawn
// in place of the original picture, found by its texture name like a texture pack's (menus can
// depend on a picture's exact size, so the original stays as it is)

// the texture name (hires_textures.h) of image 0 of the TPL at b[off..]
std::string TplTextureName(const Bytes &b, size_t off) {
  if (Be32(b, off) != 0x0020AF30) throw Error("not a TPL image");
  const uint32_t table = Be32(b, off + 8), ih = Be32(b, off + table), ph = Be32(b, off + table + 4);
  const uint32_t h = Be16(b, off + ih), w = Be16(b, off + ih + 2), fmt = Be32(b, off + ih + 4),
                 doff = Be32(b, off + ih + 8);
  const uint32_t size = nwii::runtime::hle::texture_data_size(w, h, fmt);
  Need(b, off + doff, size);
  const uint8_t *tlut = nullptr;
  uint32_t entries = 0;
  if (fmt == 8 || fmt == 9 || fmt == 10) {
    if (!ph) throw Error("a paletted TPL image without a palette");
    entries = Be16(b, off + ph);
    const uint32_t poff = Be32(b, off + ph + 8);
    Need(b, off + poff, (size_t)entries * 2);
    tlut = &b[off + poff];
  }
  return hle::hires::Name(w, h, fmt, &b[off + doff], size, tlut, entries);
}

// (offset, size) of the file named name (or whose path ends with /name) in a U8 archive
std::pair<size_t, size_t> U8Find(const Bytes &b, const std::string &name) {
  if (Be32(b, 0) != 0x55AA382D) throw Error("not a U8 archive");
  const uint32_t root = Be32(b, 4), total = Be32(b, root + 8);
  const size_t strtab = root + (size_t)total * 12;
  std::vector<std::pair<std::string, uint32_t>> dirs;  // (name, end node)
  std::vector<std::pair<size_t, size_t>> hits;
  for (uint32_t i = 1; i < total; ++i) {
    const uint32_t tn = Be32(b, root + 12 * i), off = Be32(b, root + 12 * i + 4), size = Be32(b, root + 12 * i + 8);
    while (!dirs.empty() && i >= dirs.back().second) dirs.pop_back();
    std::string nm;
    for (size_t p = strtab + (tn & 0xFFFFFF); p < b.size() && b[p]; ++p) nm += (char)b[p];
    std::string full;
    for (const auto &d : dirs) full += d.first + "/";
    full += nm;
    if (tn >> 24 == 1) dirs.push_back({nm, size});
    else if (full == name || (full.size() > name.size() && full.compare(full.size() - name.size() - 1, std::string::npos, "/" + name) == 0))
      hits.push_back({off, size});
  }
  if (hits.size() != 1) throw Error(name + (hits.empty() ? ": not found in the archive" : ": ambiguous in the archive"));
  return hits[0];
}

// Spare disc files new item models go into, in the order the mod builder hands them out (apmod.py
// SPARE_FILES: the developers' test scripts, which only the debug script viewer lists)
std::vector<std::string> SpareFiles() {
  std::vector<std::string> out;
  char buf[96];
  for (int k = 127; k >= 0; --k) std::snprintf(buf, sizeof buf, "script/test/sample/sample_%03d.opb", k), out.push_back(buf);
  struct E { const char *folder, *prefix; int count; };
  std::vector<std::string> extra;
  for (const E &e : {E{"kanno", "ka", 1}, E{"kimura", "ki", 10}, E{"kouda", "ko", 10}, E{"matsu", "ma", 4},
                     E{"nobo", "no", 10}, E{"taka", "ta", 10}, E{"yama", "ya", 10}})
    for (int k = 0; k < e.count; ++k)
      std::snprintf(buf, sizeof buf, "script/test/%s/%s_test%02d.opb", e.folder, e.prefix, k), extra.push_back(buf);
  out.insert(out.end(), extra.rbegin(), extra.rend());
  return out;
}

// A JSON value as a Lua literal, for a mod's "talk_rules" and "seed_mixes"; "@name" strings become the number the mod
// builder gave that name (mods/allocations.json, "<mod folder>/<name>": flags, then events and
// messages), or stay strings when it has none yet
static std::string LuaLiteral(const json &v, const json &alloc, const std::string &folder) {
  if (v.is_object()) {
    std::string s = "{";
    for (const auto &[k, x] : v.items()) s += "[" + json(k).dump() + "]=" + LuaLiteral(x, alloc, folder) + ",";
    return s + "}";
  }
  if (v.is_array()) {
    std::string s = "{";
    for (const auto &x : v) s += LuaLiteral(x, alloc, folder) + ",";
    return s + "}";
  }
  if (v.is_string()) {
    const std::string str = v.get<std::string>();
    if (str.size() > 1 && str[0] == '@')
      for (const char *kind : {"flags", "events", "messages"}) {
        const json &table = Sub(alloc, kind);
        auto it = table.find(folder + "/" + str.substr(1));
        if (it != table.end() && it->is_number_integer()) return std::to_string(it->get<long long>());
      }
    return v.dump();  // (JSON string escapes are valid in Lua)
  }
  if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
  if (v.is_null()) return "nil";
  return v.dump();
}

std::vector<script::ModScript> Scripts(const std::string &mods_folder) {
  std::vector<script::ModScript> out;
  json alloc = json::object();
  try {
    std::ifstream in(fs::path(mods_folder) / "allocations.json");
    if (in) alloc = json::parse(in);
  } catch (const std::exception &) {
  }
  for (const Mod &m : LoadMods(mods_folder, nullptr)) {
    const fs::path f = m.doc.contains("script") ? m.dir / m.doc["script"].get<std::string>() : m.dir / "mod.lua";
    const std::string settings = LuaLiteral(m.doc.value("resolved_settings", json::object()), json::object(), "");
    if (fs::exists(f)) out.push_back({m.name, m.dir.string(), f.string(), "", "", settings});
    for (const char *builtin : {"talk_rules", "seed_mixes"}) {
      auto sec = m.doc.find(builtin);
      if (sec != m.doc.end() && (sec->is_array() || sec->is_object()) && !sec->empty())
        out.push_back({m.name, m.dir.string(), "", builtin, LuaLiteral(*sec, alloc, m.dir.filename().string()), settings});
    }
  }
  return out;
}

std::set<std::string> LooseFiles(const std::string &mods_folder) {
  std::set<std::string> out;
  for (const Mod &m : LoadMods(mods_folder, nullptr)) {
    // scripts are read by the game itself too (any .lua in the mod's folder: require)
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(m.dir, ec))
      if (e.path().extension() == ".lua") out.insert(fs::absolute(e.path()).lexically_normal().string());
    try {
      auto add = [&](const json &v) { out.insert(fs::absolute(m.dir / v.get<std::string>()).lexically_normal().string()); };
      for (const auto &[rel, f] : Sub(m.doc, "models").items()) add(f);
      for (const auto &[rel, t] : Sub(m.doc, "textures").items())
        for (const auto &[k, f] : t.items()) add(f);
      for (const char *key : {"crop_models", "item_models"})
        for (const auto &[n, spec] : Sub(m.doc, key).items()) {
          if (spec.contains("model")) add(spec["model"]);
          for (const auto &[k, f] : Sub(spec, "textures").items()) add(f);
        }
      for (const auto &[rel, f] : Sub(m.doc, "images").items()) add(f);
      for (const auto &[rel, t] : Sub(m.doc, "archive_images").items())
        for (const auto &[k, f] : t.items()) add(f);
    } catch (const std::exception &) {
    }
  }
  return out;
}

std::vector<std::string> TexturePacks(const std::string &mods_folder) {
  std::vector<std::string> out;
  for (const Mod &m : LoadMods(mods_folder, nullptr)) {
    auto it = m.doc.find("texture_pack");
    if (it == m.doc.end()) continue;
    std::vector<std::string> places;
    if (it->is_string()) places.push_back(it->get<std::string>());
    else if (it->is_array())
      for (const auto &v : *it)
        if (v.is_string()) places.push_back(v.get<std::string>());
    bool found = false;
    for (std::string p : places) {
      if (!p.empty() && p[0] == '~')
        if (const char *h = std::getenv("HOME")) p = h + p.substr(1);
      const fs::path dir = fs::path(p).is_absolute() ? fs::path(p) : m.dir / p;
      std::error_code ec;
      if (fs::is_directory(dir, ec)) {
        out.push_back(fs::absolute(dir).lexically_normal().string());
        found = true;
        break;
      }
    }
    if (!found) std::printf("[Mods] %s: its texture pack is in none of the places it names\n", m.name.c_str());
  }
  return out;
}

Result Build(const std::string &mods_folder, const std::string &files_root) {
  Result res;
  const std::vector<Mod> mods = LoadMods(mods_folder, &res.errors);
  auto put = [&](const std::string &rel, Bytes data) {
    res.files["/" + rel] = std::make_shared<const std::vector<uint8_t>>(std::move(data));
  };

  // crop field models
  bool any_crop = false;
  for (const Mod &m : mods) any_crop |= m.doc.contains("crop_models");
  if (any_crop) {
    try {
      std::map<std::string, CropArchive> docs;
      for (const char *n : kArchives) docs[n] = ParseCrop(ReadFile(fs::path(files_root) / "cg/3d/crp" / (std::string(n) + ".cmp")));
      auto find = [&](int number) -> std::optional<std::pair<std::string, size_t>> {
        for (const char *n : kArchives) {
          const auto &ms = docs[n].models;
          for (size_t k = 0; k < ms.size(); ++k)
            if (ms[k].group == 0 && ms[k].number == number) return std::make_pair(std::string(n), k);
        }
        return std::nullopt;
      };
      for (const Mod &m : mods)
        for (const auto &[key, spec] : Sub(m.doc, "crop_models").items()) {
          const std::string who = m.name + ": crop model " + key;
          try {
            const int number = std::stoi(key);
            auto where = find(number);
            if (spec.contains("copy_from")) {
              if (where) throw Error("it already exists (in " + where->first + ".cmp); pick an unused number (the game uses up to 201)");
              const int from = spec["copy_from"].get<int>();
              auto src = find(from);
              if (!src) throw Error("no crop model " + std::to_string(from) + " to copy");
              const std::string archive = spec.value("archive", src->first);
              if (!docs.count(archive)) throw Error("archive must be one of all, spring, summer, automn, winter");
              docs[archive].models.push_back({0, (uint16_t)number, docs[src->first].models[src->second].data});
              where = std::make_pair(archive, docs[archive].models.size() - 1);
            } else if (!where) {
              throw Error("it doesn't exist; give \"copy_from\" to make it");
            }
            Bytes data = docs[where->first].models[where->second].data;
            if (spec.contains("model")) {
              const fs::path f = m.dir / spec["model"].get<std::string>();
              if (!fs::exists(f)) throw Error("missing " + f.string() + " (if the mod has a make_*.py script, run it first)");
              auto r = ImportMeshes(data, f, who);
              data = std::move(r.data), res.models += r.meshes ? 1 : 0;
            }
            if (spec.contains("textures")) data = ImportTextures(data, TextureSpec(m, spec["textures"]), who, res.textures);
            if (spec.contains("copy_from")) data = Renumber(data, spec["copy_from"].get<int>(), number);
            docs[where->first].models[where->second].data = std::move(data);
            docs[where->first].changed = true;
          } catch (const std::exception &e) {
            res.errors.push_back(who + ": " + e.what());
          }
        }
      for (auto &[name, doc] : docs)
        if (doc.changed) put("cg/3d/crp/" + name + ".cmp", BuildCrop(doc));
    } catch (const std::exception &e) {
      res.errors.push_back(std::string("crop models: ") + e.what());
    }
  }

  // models, textures and names of other model files
  std::set<std::string> rels;
  for (const Mod &m : mods)
    for (const char *key : {"models", "textures", "model_names"})
      for (const auto &[rel, v] : Sub(m.doc, key).items()) rels.insert(rel);
  // "model_scale": {"HRK077": 1.066} (Bone_Root) or {"HRK077": {"Bone_Root": 1.066, "Head": 0.95}},
  // models named by file (cg/3d/**/NAME.cmp; apmod.py model_scale_paths)
  std::map<std::string, std::vector<std::pair<const Mod *, std::map<std::string, double>>>> scaled;
  std::map<std::string, std::string> model_files;   // NAME.cmp -> rel (the first, as sorted)
  for (const Mod &m : mods)
    for (const auto &[name, spec] : Sub(m.doc, "model_scale").items()) {
      if (model_files.empty()) {
        std::error_code ec;
        std::vector<std::string> all;
        for (const auto &e : fs::recursive_directory_iterator(fs::path(files_root) / "cg/3d", ec))
          if (e.path().extension() == ".cmp") all.push_back(fs::relative(e.path(), files_root).generic_string());
        std::sort(all.begin(), all.end());
        for (const std::string &rel : all) model_files.emplace(fs::path(rel).filename().string(), rel);
      }
      std::string file = name;
      for (char &c : file) c = (char)std::toupper((unsigned char)c);
      auto it = model_files.find(file + ".cmp");
      if (it == model_files.end()) {
        res.errors.push_back(m.name + ": model_scale: no model " + name + " under cg/3d");
        continue;
      }
      std::map<std::string, double> sc;
      if (spec.is_number()) sc["Bone_Root"] = spec.get<double>();
      else if (spec.is_object())
        for (const auto &[node, f] : spec.items())
          if (f.is_number()) sc[node] = f.get<double>();
      bool good = !sc.empty();
      for (const auto &[node, f] : sc) good &= f > 0 && f < 10;
      if (!good) {
        res.errors.push_back(m.name + ": model_scale " + name + ": factors are numbers above 0, like 1.066");
        continue;
      }
      scaled[it->second].push_back({&m, sc});
      rels.insert(it->second);
    }
  for (const std::string &rel : rels) {
    Bytes data;
    try {
      data = ReadFile(fs::path(files_root) / rel);
    } catch (const std::exception &e) {
      res.errors.push_back(rel + ": " + e.what());
      continue;
    }
    bool ok = true;
    auto each = [&](const char *key, const std::function<void(const Mod &, const json &)> &fn) {
      for (const Mod &m : mods) {
        const json section = m.doc.value(key, json::object());
        if (!ok || !section.contains(rel)) continue;
        try {
          fn(m, section[rel]);
        } catch (const std::exception &e) {
          res.errors.push_back(m.name + ": " + key + " " + rel + ": " + e.what());
          ok = false;
        }
      }
    };
    each("models", [&](const Mod &m, const json &f) {
      auto r = ImportMeshes(data, m.dir / f.get<std::string>(), m.name);
      data = std::move(r.data), res.models += r.meshes ? 1 : 0;
    });
    each("textures", [&](const Mod &m, const json &t) { data = ImportTextures(data, TextureSpec(m, t), m.name, res.textures); });
    each("model_names", [&](const Mod &, const json &n) { data = Rename(data, n.get<std::map<std::string, std::string>>()); });
    for (const auto &[m, sc] : scaled[rel]) {
      if (!ok) break;
      try {
        data = ScaleNodes(data, sc);
      } catch (const std::exception &e) {
        res.errors.push_back(m->name + ": model_scale " + rel + ": " + e.what());
        ok = false;
      }
    }
    if (ok) put(rel, std::move(data));
  }

  // item models: built into the spare files the mod builder picks for them (it still writes
  // item.dat, which points items at them)
  {
    const std::vector<std::string> spare = SpareFiles();
    size_t next = 0;
    for (const Mod &m : mods)
      for (const auto &[name, spec] : Sub(m.doc, "item_models").items()) {
        const std::string who = m.name + ": item model " + name;
        if (next >= spare.size()) { res.errors.push_back(who + ": out of spare files"); break; }
        const std::string rel = spare[next++];
        try {
          std::string src = spec.value("copy_from", "");
          for (char &c : src) c = (char)std::toupper((unsigned char)c);
          if (src.size() < 3) throw Error("copy_from must name a file in cg/3d/itm, e.g. FRM024");
          Bytes data = ReadFile(fs::path(files_root) / "cg/3d/itm" / src.substr(0, 3) / (src + ".cmp"));
          if (spec.contains("model")) {
            auto r = ImportMeshes(data, m.dir / spec["model"].get<std::string>(), who);
            data = std::move(r.data), res.models += r.meshes ? 1 : 0;
          }
          if (spec.contains("textures")) data = ImportTextures(data, TextureSpec(m, spec["textures"]), who, res.textures);
          put(rel, std::move(data));
        } catch (const std::exception &e) {
          res.errors.push_back(who + ": " + e.what());
        }
      }
  }

  // 2D pictures: the original files are served (not the builder's rebuilt copies) and each PNG
  // stands in for its picture
  auto picture = [&](const Mod &m, const std::string &disc_rel, const Bytes &b, size_t off, const json &png, const std::string &what) {
    try {
      const fs::path f = m.dir / png.get<std::string>();
      if (!fs::exists(f)) throw Error("missing " + f.string());
      hle::hires::Register(TplTextureName(b, off), f.string());
      res.originals.insert("/" + disc_rel);
      ++res.pictures;
    } catch (const std::exception &e) {
      res.errors.push_back(m.name + ": " + what + ": " + e.what());
    }
  };
  for (const Mod &m : mods)
    for (const auto &[rel, png] : Sub(m.doc, "images").items()) {
      try {
        picture(m, rel, ReadFile(fs::path(files_root) / rel), 0, png, "images " + rel);
      } catch (const std::exception &e) {
        res.errors.push_back(m.name + ": images " + rel + ": " + e.what());
      }
    }
  for (const Mod &m : mods)
    for (const auto &[rel, imgs] : Sub(m.doc, "archive_images").items()) {
      // every language's copy too (cg_la/2d/<lang>/<gender>/lyt/<name>), as the builder does
      std::vector<std::string> copies = {rel};
      const std::string base = fs::path(rel).filename().string();
      std::error_code ec;
      const fs::path la = fs::path(files_root) / "cg_la/2d";
      std::vector<std::string> extra;
      for (const auto &lang : fs::directory_iterator(la, ec))
        for (const auto &gender : fs::directory_iterator(lang.path(), ec))
          if (fs::exists(gender.path() / "lyt" / base))
            extra.push_back("cg_la/2d/" + lang.path().filename().string() + "/" + gender.path().filename().string() + "/lyt/" + base);
      std::sort(extra.begin(), extra.end());
      copies.insert(copies.end(), extra.begin(), extra.end());
      for (const std::string &copy : copies) {
        try {
          const Bytes arc = ReadFile(fs::path(files_root) / copy);
          for (const auto &[img, png] : imgs.items()) {
            try {
              picture(m, copy, arc, U8Find(arc, img).first, png, "archive_images " + copy + " " + img);
            } catch (const std::exception &e) {
              res.errors.push_back(m.name + ": archive_images " + copy + " " + img + ": " + e.what());
            }
          }
        } catch (const std::exception &e) {
          res.errors.push_back(m.name + ": archive_images " + copy + ": " + e.what());
        }
      }
    }
  return res;
}

}  // namespace nwii::runtime::mods::models
