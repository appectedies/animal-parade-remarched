// Mod settings (local addition for Harvest Moon: Animal Parade, RBIEE9): options a mod declares
// in its mod.json ("settings") that players change in the Mods tab. The same rules as apmod's
// apmod/mod_settings.py (which builds the mods): keep the two in step. In brief -
//   "settings": [{"id", "label", "type": bool|int|float|choice, "default", "min", "max", "step",
//                 "options": [{"value", "label"}], "description"}]
//   {"$setting": "id"} -> the value; "${id}" in text -> the value as text;
//   {"$if": "id" | {"setting": "id", "is"|"not"|"in"|"<"|"<="|">"|">=": v}, ...} -> the object only
//   when true (otherwise removed from its list or parent).
// The player's choices are in <mod folder>/settings.json; missing or invalid ones are the defaults.
#pragma once
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace nwii::runtime::mod_settings {

using json = nlohmann::json;

// the usable declarations (objects with an id and a known type), in the mod's order
std::vector<json> Declared(const nlohmann::json &doc);
json DefaultOf(const json &s);
// v as a value of setting s (clamped), or null when it can't be one
json Valid(const json &s, const json &v);
json OptionValues(const json &s);
// every declared setting's value: the stored one when valid, else the default
nlohmann::json Values(const nlohmann::json &doc, const nlohmann::json &stored);
nlohmann::json LoadStored(const std::filesystem::path &mod_dir);
bool SaveStored(const std::filesystem::path &mod_dir, const nlohmann::json &stored);
// the mod.json with its settings applied ("resolved_settings": the values); errors appended
nlohmann::json Apply(const nlohmann::json &doc, const std::filesystem::path &mod_dir, std::vector<std::string> *errors);

}  // namespace nwii::runtime::mod_settings
