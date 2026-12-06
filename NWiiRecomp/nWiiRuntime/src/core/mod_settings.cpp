// Mod settings: see include/runtime/mod_settings.h (and apmod/mod_settings.py, the same rules).
#include "runtime/mod_settings.h"
#include <cmath>
#include <cstdio>
#include <fstream>
#include <regex>

namespace nwii::runtime::mod_settings {

namespace fs = std::filesystem;
using J = nlohmann::json;

namespace {

bool IsNum(const J &v) { return v.is_number(); }

std::string TextOf(const J &v) {
  if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
  if (v.is_number_float()) {
    char b[64];
    std::snprintf(b, sizeof b, "%g", v.get<double>());
    return b;
  }
  if (v.is_number()) return std::to_string(v.get<long long>());
  if (v.is_string()) return v.get<std::string>();
  return v.dump();
}

// Python's == between JSON values: numbers by value (1 == 1.0), everything else as JSON
bool Same(const J &a, const J &b) {
  if (a.is_number() && b.is_number() && !a.is_boolean() && !b.is_boolean()) return a.get<double>() == b.get<double>();
  return a == b;
}

bool Cond(const J &c, const J &vals, std::vector<std::string> &errors) {
  if (c.is_string()) {
    const std::string k = c.get<std::string>();
    if (!vals.contains(k)) {
      errors.push_back("\"$if\": no setting \"" + k + "\"");
      return false;
    }
    const J &v = vals[k];
    // Python truthiness
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<double>() != 0;
    if (v.is_string()) return !v.get<std::string>().empty();
    return !v.is_null();
  }
  if (!c.is_object() || !c.contains("setting") || !c["setting"].is_string() || !vals.contains(c["setting"].get<std::string>())) {
    errors.push_back("\"$if\": " + c.dump() + " names no setting");
    return false;
  }
  const J &v = vals[c["setting"].get<std::string>()];
  const bool num = v.is_number() && !v.is_boolean();
  for (const auto &[op, want] : c.items()) {
    if (op == "setting") continue;
    bool ok;
    if (op == "is") ok = Same(v, want);
    else if (op == "not") ok = !Same(v, want);
    else if (op == "in") {
      ok = false;
      if (want.is_array())
        for (const J &w : want) ok = ok || Same(v, w);
    } else if ((op == "<" || op == "<=" || op == ">" || op == ">=") && num && want.is_number() && !want.is_boolean()) {
      const double a = v.get<double>(), b = want.get<double>();
      ok = op == "<" ? a < b : op == "<=" ? a <= b : op == ">" ? a > b : a >= b;
    } else {
      errors.push_back("\"$if\": unknown test \"" + op + "\"");
      ok = false;
    }
    if (!ok) return false;
  }
  return true;
}

// false: the node is removed
bool Resolve(const J &node, const J &vals, std::vector<std::string> &errors, J &out) {
  if (node.is_object()) {
    if (node.size() == 1 && node.contains("$setting")) {
      const J &k = node["$setting"];
      if (!k.is_string() || !vals.contains(k.get<std::string>())) {
        errors.push_back("\"$setting\": no setting " + k.dump());
        out = nullptr;
      } else {
        out = vals[k.get<std::string>()];
      }
      return true;
    }
    if (node.contains("$if") && !Cond(node["$if"], vals, errors)) return false;
    out = J::object();
    for (const auto &[k, v] : node.items()) {
      if (k == "$if") continue;
      J r;
      if (Resolve(v, vals, errors, r)) out[k] = std::move(r);
    }
    return true;
  }
  if (node.is_array()) {
    out = J::array();
    for (const J &v : node) {
      J r;
      if (Resolve(v, vals, errors, r)) out.push_back(std::move(r));
    }
    return true;
  }
  if (node.is_string()) {
    const std::string &s = node.get_ref<const std::string &>();
    if (s.find("${") == std::string::npos) {
      out = node;
      return true;
    }
    static const std::regex ref(R"(\$\{([A-Za-z0-9_.-]+)\})");
    std::string r;
    auto it = std::sregex_iterator(s.begin(), s.end(), ref);
    size_t last = 0;
    for (; it != std::sregex_iterator(); ++it) {
      const auto &m = *it;
      r.append(s, last, m.position() - last);
      const std::string k = m[1].str();
      if (vals.contains(k)) r += TextOf(vals[k]);
      else {
        errors.push_back("\"${" + k + "}\": no setting of that name");
        r += m.str();
      }
      last = m.position() + m.length();
    }
    r.append(s, last, std::string::npos);
    out = r;
    return true;
  }
  out = node;
  return true;
}

}  // namespace

std::vector<json> Declared(const J &doc) {
  std::vector<json> out;
  auto it = doc.find("settings");
  if (it == doc.end() || !it->is_array()) return out;
  for (const J &s : *it) {
    if (!s.is_object() || !s.contains("id") || !s["id"].is_string() || !s.contains("type") || !s["type"].is_string()) continue;
    const std::string t = s["type"].get<std::string>();
    if (t == "bool" || t == "int" || t == "float" || t == "choice") out.push_back(json(s));
  }
  return out;
}

json OptionValues(const json &s) {
  json out = json::array();
  if (s.contains("options") && s["options"].is_array())
    for (const json &o : s["options"]) out.push_back(o.is_object() ? o.value("value", json()) : o);
  return out;
}

json Valid(const json &s, const json &v) {
  const std::string t = s["type"].get<std::string>();
  if (t == "bool") return v.is_boolean() ? v : json();
  if (t == "choice") {
    for (const json &o : OptionValues(s))
      if (Same(J(o), J(v))) return o;
    return json();
  }
  if (!v.is_number() || v.is_boolean()) return json();
  double d = v.get<double>();
  if (t == "int" && d != std::floor(d)) return json();
  if (s.contains("min") && s["min"].is_number() && d < s["min"].get<double>()) d = s["min"].get<double>();
  if (s.contains("max") && s["max"].is_number() && d > s["max"].get<double>()) d = s["max"].get<double>();
  if (t == "int") return json((long long)d);
  return json(d);
}

json DefaultOf(const json &s) {
  const std::string t = s["type"].get<std::string>();
  const json d = s.value("default", json());
  if (t == "bool") return d.is_boolean() ? d : json(false);
  if (t == "choice") {
    json v = Valid(s, d);
    if (!v.is_null()) return v;
    const json opts = OptionValues(s);
    return opts.empty() ? json() : opts[0];
  }
  json n = d;
  if (!n.is_number() || n.is_boolean()) n = s.contains("min") && s["min"].is_number() ? s["min"] : json(0);
  if (t == "int" && n.get<double>() != std::floor(n.get<double>())) n = json((long long)std::floor(n.get<double>()));
  json v = Valid(s, n);
  return v.is_null() ? json(0) : v;
}

J Values(const J &doc, const J &stored) {
  J out = J::object();
  for (const json &s : Declared(doc)) {
    const std::string id = s["id"].get<std::string>();
    json v;
    if (stored.is_object() && stored.contains(id)) v = Valid(s, json(stored[id]));
    out[id] = J(v.is_null() ? DefaultOf(s) : v);
  }
  return out;
}

J LoadStored(const fs::path &mod_dir) {
  try {
    std::ifstream in(mod_dir / "settings.json");
    if (!in) return J::object();
    J v = J::parse(in);
    return v.is_object() ? v : J::object();
  } catch (const std::exception &) {
    return J::object();
  }
}

bool SaveStored(const fs::path &mod_dir, const J &stored) {
  const fs::path p = mod_dir / "settings.json";
  fs::path tmp = p;
  tmp += ".tmp";
  std::error_code ec;
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << stored.dump(1) << "\n";
    f.flush();
    if (!f) {
      f.close();
      fs::remove(tmp, ec);
      return false;
    }
  }
  fs::rename(tmp, p, ec);
  if (ec) fs::remove(tmp, ec);
  return !ec;
}

J Apply(const J &doc, const fs::path &mod_dir, std::vector<std::string> *errors) {
  if (Declared(doc).empty()) return doc;
  std::vector<std::string> errs;
  const J vals = Values(doc, LoadStored(mod_dir));
  J out = J::object();
  for (const auto &[k, v] : doc.items()) {
    if (k == "settings") {
      out[k] = v;
      continue;
    }
    J r;
    if (Resolve(v, vals, errs, r)) out[k] = std::move(r);
  }
  out["resolved_settings"] = vals;
  if (errors)
    for (auto &e : errs) errors->push_back(mod_dir.filename().string() + ": settings: " + e);
  return out;
}

}  // namespace nwii::runtime::mod_settings
