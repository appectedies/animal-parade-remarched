// Loose model and texture files in mods (local addition for Harvest Moon: Animal Parade, RBIEE9).
// The mod.json keys the mod builder (apmod.py) turns into rebuilt disc files are read here instead,
// straight from the mods folder, so editing a .glb or .png needs no build:
//   "models":      {"cg/3d/bld/bld_p/BLD000.cmp": "lamp.glb"}         meshes from a glTF file
//   "textures":    {"cg/3d/...cmp": {"T_door" or "0": "door.png"}}     a model's textures
//   "model_names": {"cg/3d/...cmp": {"M_FD231830": "M_FD231230"}}     renamed materials etc.
//   "crop_models": {"300": {"archive": "spring", "copy_from": 37, "model": "x.glb",
//                           "textures": {"T_CRP037_KABU": "x.png"}}}  crop field models
//   "item_models": {"radish": {"copy_from": "FRM024", "model": ..., "textures": ...}}  item models
//                  (in the spare files the builder picks; it still writes item.dat)
//   "images": {"cg/2d/.../x.tpl": "x.png"}, "archive_images": {"cg/2d/lyt/x.arc": {"y.tpl": "y.png"}}
//                  2D pictures: drawn from the PNG in place of the original (no file rebuilt)
// Models are rebuilt in memory when the game starts (from the disc's own files, in the same way as
// apmod/gltf_import.py and model_write.py). Textures keep their full size and quality: the model
// gets a small stand-in texture and the PNG replaces it when drawn (hires_textures.h).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "runtime/script.h"

namespace nwii::runtime::mods::models {

struct Result {
  // disc path ("/cg/3d/crp/spring.cmp") -> the file's new contents
  std::map<std::string, std::shared_ptr<const std::vector<uint8_t>>> files;
  // disc paths whose originals are to be served (2D pictures replaced by their PNGs, not by the
  // mod builder's rebuilt copies)
  std::set<std::string> originals;
  std::vector<std::string> errors;
  int models = 0, textures = 0, pictures = 0;  // meshes imported (files), model textures, 2D pictures
};

// mods_folder: the folder of mod folders (each with a mod.json); files_root: the game's files folder
Result Build(const std::string& mods_folder, const std::string& files_root);

// Enabled mods' scripts ("script" in mod.json, else a mod.lua in the mod's folder), in mod order
std::vector<script::ModScript> Scripts(const std::string& mods_folder);

// The files these keys read in enabled mods (absolute paths): changing one needs no mod build
std::set<std::string> LooseFiles(const std::string& mods_folder);

// Enabled mods' texture packs, in mod order (later ones win): "texture_pack" in mod.json, a
// folder of Dolphin-named textures (tex1_...png/.dds, subfolders included) - or a list of places
// to look, the first that exists used (relative to the mod's folder; "~" = home), so one mod can
// point at a Dolphin pack on a PC and a compressed copy on a Steam Deck
std::vector<std::string> TexturePacks(const std::string& mods_folder);

}  // namespace nwii::runtime::mods::models
