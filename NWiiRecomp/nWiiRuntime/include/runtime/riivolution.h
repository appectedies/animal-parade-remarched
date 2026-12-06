// Reads a Riivolution patch (riivolution/<name>.xml), the format the Animal Parade mod builder
// (apmod.py build) writes and Dolphin loads: <file> replaces a disc file, <memory> writes bytes at
// a guest address. Header-only and std-only, so the recompiler (code patches, applied before the
// code is translated) and the runtime (files and data patches) read it the same way.
//
// Every <patch> in the file is taken (no option/choice selection). Paths: a patch's root and a
// file's external path are relative to the folder that holds the riivolution folder (Riivolution's
// SD card root); an external path without a leading '/' is relative to the patch's root.
// Unsupported elements (<folder>, <savegame>, memory with valuefile/search) are reported in
// warnings and skipped.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace nwii::riivolution {

struct FilePatch {
    std::string disc;      // path on the disc, e.g. "/param/crop/crp.dat"
    std::string external;  // host file
    bool resize = false;   // the disc file takes the replacement's size (else keeps its own)
};

struct MemoryPatch {
    uint32_t address = 0;
    std::vector<uint8_t> value, original;  // original empty: write unconditionally
    std::string comment;                   // the XML comment after the element, if any
    // "[dolphin]" at the start of the comment: only for emulators - a mod that does the same with
    // a script in the native port marks its code patches so (the port and its translation skip them)
    bool dolphin_only() const { return comment.rfind("[dolphin]", 0) == 0; }
};

struct Patch {
    std::vector<FilePatch> files;
    std::vector<MemoryPatch> memory;
    std::vector<std::string> warnings;
};

namespace detail {

inline std::string unescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { o += s[i]; continue; }
        static const struct { const char* name; char c; } ents[] = {
            {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&lt;", '<'}, {"&gt;", '>'}};
        bool done = false;
        for (const auto& e : ents)
            if (s.compare(i, std::strlen(e.name), e.name) == 0) { o += e.c; i += std::strlen(e.name) - 1; done = true; break; }
        if (!done) o += s[i];
    }
    return o;
}

// the value of attribute name in a tag's text (false if absent)
inline bool attr(const std::string& tag, const char* name, std::string& out) {
    const std::string key = std::string(name) + "=";
    for (size_t p = tag.find(key); p != std::string::npos; p = tag.find(key, p + 1)) {
        if (p == 0 || !std::strchr(" \t\r\n", tag[p - 1])) continue;
        const size_t v = p + key.size();
        if (v >= tag.size() || (tag[v] != '"' && tag[v] != '\'')) continue;
        const size_t e = tag.find(tag[v], v + 1);
        if (e == std::string::npos) return false;
        out = unescape(tag.substr(v + 1, e - v - 1));
        return true;
    }
    return false;
}

inline bool hex_bytes(std::string s, std::vector<uint8_t>& out) {
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    if (s.size() % 2) return false;
    out.clear();
    for (size_t i = 0; i < s.size(); i += 2) {
        unsigned b;
        if (std::sscanf(s.c_str() + i, "%2x", &b) != 1) return false;
        out.push_back((uint8_t)b);
    }
    return true;
}

}  // namespace detail

// Reads xml_path into out; false if the file can't be read (out.warnings says why)
inline bool Load(const std::string& xml_path, Patch& out) {
    namespace fs = std::filesystem;
    std::ifstream f(xml_path, std::ios::binary);
    if (!f) { out.warnings.push_back("cannot read " + xml_path); return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string x = ss.str();
    const fs::path sd_root = fs::path(xml_path).parent_path().parent_path();
    fs::path root = sd_root;
    size_t i = 0;
    while ((i = x.find('<', i)) != std::string::npos) {
        if (x.compare(i, 4, "<!--") == 0) {
            const size_t e = x.find("-->", i);
            if (e == std::string::npos) break;
            i = e + 3;
            continue;
        }
        const size_t e = x.find('>', i);
        if (e == std::string::npos) break;
        const std::string tag = x.substr(i, e - i + 1);
        size_t after = e + 1;
        auto is = [&](const char* name) {
            const size_t n = std::strlen(name);
            return tag.compare(1, n, name) == 0 && n + 1 < tag.size() && std::strchr(" \t\r\n/>", tag[n + 1]);
        };
        std::string a;
        if (is("patch")) {
            root = sd_root;
            if (detail::attr(tag, "root", a)) root = sd_root / fs::path(a).relative_path();
        } else if (is("file")) {
            FilePatch fp;
            std::string ext;
            if (!detail::attr(tag, "disc", fp.disc) || !detail::attr(tag, "external", ext)) {
                out.warnings.push_back("<file> without disc/external skipped: " + tag);
            } else {
                if (fp.disc.empty() || fp.disc[0] != '/') fp.disc = "/" + fp.disc;
                fp.external = (ext[0] == '/' ? sd_root / fs::path(ext).relative_path() : root / ext).string();
                fp.resize = detail::attr(tag, "resize", a) && a == "true";
                out.files.push_back(fp);
            }
        } else if (is("memory")) {
            MemoryPatch mp;
            std::string off, val, orig;
            if (detail::attr(tag, "valuefile", a) || detail::attr(tag, "search", a)) {
                out.warnings.push_back("<memory> with valuefile/search is not supported, skipped: " + tag);
            } else if (!detail::attr(tag, "offset", off) || !detail::attr(tag, "value", val) ||
                       !detail::hex_bytes(val, mp.value) || mp.value.empty()) {
                out.warnings.push_back("<memory> without a usable offset/value skipped: " + tag);
            } else {
                mp.address = (uint32_t)std::stoul(off, nullptr, 16);
                if (detail::attr(tag, "original", orig) && !detail::hex_bytes(orig, mp.original))
                    out.warnings.push_back("<memory> original is not hex, ignored: " + tag);
                // a comment right after the element describes it (apmod writes one)
                size_t c = after;
                while (c < x.size() && (x[c] == ' ' || x[c] == '\t')) ++c;
                if (x.compare(c, 4, "<!--") == 0) {
                    const size_t ce = x.find("-->", c);
                    if (ce != std::string::npos) {
                        mp.comment = x.substr(c + 4, ce - c - 4);
                        while (!mp.comment.empty() && mp.comment.front() == ' ') mp.comment.erase(0, 1);
                        while (!mp.comment.empty() && mp.comment.back() == ' ') mp.comment.pop_back();
                    }
                }
                out.memory.push_back(mp);
            }
        } else if (is("folder") || is("savegame") || is("dlc")) {
            out.warnings.push_back("not supported, skipped: " + tag);
        }
        i = after;
    }
    return true;
}

}  // namespace nwii::riivolution
