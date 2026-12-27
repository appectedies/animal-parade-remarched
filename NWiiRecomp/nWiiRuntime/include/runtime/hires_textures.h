// Replacement ("HD") textures: folders of PNGs named the way Dolphin names custom textures, so the
// same texture packs work here. A file "tex1_<w>x<h>_<texhash>[_<tluthash>]_<format>.png" replaces
// every game texture whose level-0 data hashes (XXH64, seed 0) to texhash - for paletted formats
// with the used part of the palette hashing to tluthash ("$" matches any palette). Subfolders are
// searched too; mip files (_mipN) are not read, mipmaps are generated. A pack file may instead be
// named after where the texture is stored in the game's files: "<pack>/cg/3d/fld/fld_p/FLD011/
// T_flower_A.png" (any case; see ReadableNames). Such a file replaces that texture everywhere the
// game uses the same image.
//
// Packs come from [textures] packs in the config (a list of folders; later ones win) or
// NWII_TEXPACK (folders separated by ':', "0" = none). Mods register their own replacements by
// name (Register). Pack textures are decoded on worker threads: the game's own texture shows until
// the replacement is ready, usually a frame or two. Mods' textures load at once (they stand in for
// a placeholder, which must never show).
#pragma once
#include <glad/glad.h>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime::hle::hires {

// Scans the configured packs (once; call before the game starts drawing)
void Init();

// A replacement for the texture whose Dolphin-style name (without "tex1_" and ".png") is name,
// loaded as soon as it is first drawn
void Register(const std::string& name, const std::string& png);

// Dolphin-style name of a texture: "<w>x<h>_<texhash>[_<tluthash>]_<format>". tlut: the palette
// memory the texture indexes (big-endian entries), tlut_entries its size in entries (0 if none).
std::string Name(uint32_t w, uint32_t h, uint32_t format, const uint8_t* data, uint32_t size,
                 const uint8_t* tlut, uint32_t tlut_entries);

bool Any();

// The replacement for a texture, or -1 (data: its level 0, size bytes)
int Find(uint32_t w, uint32_t h, uint32_t format, const uint8_t* data, uint32_t size,
         const uint8_t* tlut, uint32_t tlut_entries);

// The same replacement painted for a face's right eye (looks.h kRightEye); -1 for -1 or one that can't be painted
int RightEye(int id);

// GL thread: the replacement's texture, or 0 while it is still loading (the first call starts it)
GLuint Get(int id);

// GL thread, once per batch: uploads finished decodes
void Pump();

// Readable names of every texture in the game's files (files_root: the extracted game's files/),
// as (name, Dolphin name) pairs, e.g. ("cg/3d/fld/fld_p/FLD011/T_flower_A", "256x256_bfd2..._14");
// kept in cache_dir ("" = not kept) between runs. Rules: texture_names.cpp.
std::vector<std::pair<std::string, std::string>> ReadableNames(const std::string& files_root, const std::string& cache_dir);

// The readable name of the game texture with this Dolphin name (see ReadableNames; the shortest
// when it is stored in several places), or "" if none. Builds the list on first use (F8 dumps).
std::string ReadableOf(const std::string& dolphin_name);

// whether tex is a replacement (it has mipmaps)
bool IsHires(GLuint tex);
// GL thread: tex, made elsewhere, is one too (prompts.h)
void MarkHires(GLuint tex);

// the texture cache's folder ("" = none; ReadableNames keeps its list there)
const std::string &CacheDir();

}  // namespace nwii::runtime::hle::hires
