#include <cstdlib>
#include "runtime/virtual_disc.h"
#include "runtime/host.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
bool nwii_hitch_on();                            // core/prof.cpp: the hitch capture is on
void nwii_hitch_event(const std::string &what);  // ...an event for it

namespace fs = std::filesystem;

namespace nwii::runtime {

VirtualDisc& VirtualDisc::get() {
    static VirtualDisc instance;
    return instance;
}

static std::vector<uint8_t> read_file(const fs::path& p) {
    std::vector<uint8_t> data;
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f.is_open())
        return data;
    data.resize((size_t)f.tellg());
    f.seekg(0);
    f.read(reinterpret_cast<char*>(data.data()), data.size());
    return data;
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

void VirtualDisc::add_region(uint64_t offset, uint64_t size,
                             const std::string& path) {
    if (size == 0)
        return;
    m_regions.push_back({offset, size, path});
}

bool VirtualDisc::init(const std::string& game_dir) {
    if (m_init_done)
        return m_valid;
    m_init_done = true;
    m_dir = game_dir;

    fs::path root(game_dir);
    fs::path sys = root / "sys";
    if (!fs::exists(sys / "fst.bin") || !fs::exists(sys / "boot.bin")) {
        
        if (fs::exists(root / "fst.bin") && fs::exists(root / "boot.bin")) {
            sys = root;
        } else {
            return false;
        }
    }

    m_boot_data = read_file(sys / "boot.bin");
    m_fst_data = read_file(sys / "fst.bin");
    if (m_boot_data.size() < 0x440 || m_fst_data.empty()) {
        std::cout << "[VDisc] boot.bin/fst.bin too small, ignoring" << std::endl;
        return false;
    }

    m_is_wii = be32(&m_boot_data[0x18]) == 0x5D1C9EA3;
    int shift = m_is_wii ? 2 : 0;

    uint64_t dol_off = (uint64_t)be32(&m_boot_data[0x420]) << shift;
    uint64_t fst_off = (uint64_t)be32(&m_boot_data[0x424]) << shift;
    uint64_t fst_size = (uint64_t)be32(&m_boot_data[0x428]) << shift;

    add_region(0, 0x440, (sys / "boot.bin").string());
    if (fs::exists(sys / "bi2.bin"))
        add_region(0x440, fs::file_size(sys / "bi2.bin"),
                   (sys / "bi2.bin").string());
    if (fs::exists(sys / "apploader.img"))
        add_region(0x2440, fs::file_size(sys / "apploader.img"),
                   (sys / "apploader.img").string());
    if (dol_off && fs::exists(sys / "main.dol"))
        add_region(dol_off, fs::file_size(sys / "main.dol"),
                   (sys / "main.dol").string());
    // (served from m_fst_data: parse_fst changes sizes and offsets of replaced files in it)
    if (fst_off) {
        add_region(fst_off, fst_size ? fst_size : m_fst_data.size(), (sys / "fst.bin").string());
        m_regions.back().mem = &m_fst_data;
    }

    parse_fst();

    std::sort(m_regions.begin(), m_regions.end(),
              [](const Region& a, const Region& b) { return a.offset < b.offset; });

    m_valid = true;
    std::cout << "[VDisc] Extracted disc: " << (m_is_wii ? "Wii" : "GC")
              << ", " << m_regions.size() << " regions, FST "
              << m_fst_data.size() << " bytes" << std::endl;
    if (host::KeepsFilesOpen()) {
        std::vector<std::function<void()>> work;
        for (const bool small : {true, false})  // the many small files first
            for (const auto& r : m_regions) {
                if (r.mem || r.host_path.empty() || (r.size <= 65536) != small) continue;
                // (read through once, so that the system has them in memory too: not the films and
                // the music, half of it all, which are read a little at a time as they play)
                const std::string rel = r.host_path.substr(std::min(m_dir.size(), r.host_path.size()));
                const bool stream = rel.find("sound") != std::string::npos || rel.find("movie") != std::string::npos;
                work.push_back([path = r.host_path, stream] {
                    thread_local std::vector<char> buf(1 << 18);
                    for (uint64_t at = 0;; at += buf.size())
                        if (host::ReadKept(path, at, buf.data(), stream ? 1 : buf.size()) < (int64_t)buf.size()) break;
                });
            }
        host::InBackground(std::move(work), true);
    }
    return true;
}

void VirtualDisc::parse_fst() {
    const uint8_t* fst = m_fst_data.data();
    size_t fst_len = m_fst_data.size();
    if (fst_len < 12)
        return;

    uint32_t num_entries = be32(fst + 8);
    if ((uint64_t)num_entries * 12 > fst_len)
        return;
    const char* strings = reinterpret_cast<const char*>(fst + num_entries * 12);
    size_t strings_len = fst_len - num_entries * 12;
    int shift = m_is_wii ? 2 : 0;

    fs::path files_root = fs::path(m_dir) / "files";

    struct Dir { uint32_t end; fs::path host; std::string disc; };
    std::vector<Dir> dirs;
    dirs.push_back({num_entries, files_root, ""});
    // Replaced files (m_overrides) that outgrew their place on the disc move past its end once
    // every region is known: (FST entry, host path, size)
    struct Moved { uint32_t entry; std::string host; uint64_t size; std::shared_ptr<const std::vector<uint8_t>> data; };
    // (after add_region, which adds nothing for an empty file)
    auto set_mem = [this](const std::shared_ptr<const std::vector<uint8_t>>& d, uint64_t at) {
        if (d && !m_regions.empty() && m_regions.back().offset == at)
            m_regions.back().mem = d.get(), m_regions.back().keep = d;
    };
    std::vector<Moved> moved;
    size_t replaced = 0;

    for (uint32_t i = 1; i < num_entries; ++i) {
        while (dirs.size() > 1 && i >= dirs.back().end)
            dirs.pop_back();

        const uint8_t* e = fst + i * 12;
        bool is_dir = e[0] != 0;
        uint32_t name_off = ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | e[3];
        uint32_t off_raw = be32(e + 4);
        uint32_t len = be32(e + 8);

        std::string name;
        if (name_off < strings_len)
            name = std::string(strings + name_off);

        if (is_dir) {
            dirs.push_back({len, dirs.back().host / name, dirs.back().disc + "/" + name});
        } else {
            uint64_t off = (uint64_t)off_raw << shift;
            fs::path host = dirs.back().host / name;
            auto ov = m_overrides.find(dirs.back().disc + "/" + name);
            std::error_code ec;
            const uint64_t ov_size = ov == m_overrides.end() ? 0
                                     : ov->second.data ? ov->second.data->size()
                                                       : fs::file_size(ov->second.host, ec);
            if (ov != m_overrides.end() && ec) {
                std::cout << "[VDisc] Mod file missing, using the disc's: " << ov->second.host << std::endl;
                ov = m_overrides.end();
            }
            if (ov != m_overrides.end()) {
                ++replaced;
                // (in the file's own place, which keeps its disc size: reads past a shorter
                // replacement's end - the game reads whole 32-byte blocks - give zeros)
                if (!ov->second.resize) {
                    add_region(off, len, ov->second.host);
                    m_regions.back().pad = true;
                    set_mem(ov->second.data, off);
                } else if (ov_size <= len) {
                    add_region(off, len, ov->second.host);
                    m_regions.back().pad = true;
                    set_mem(ov->second.data, off);
                    uint8_t* w = &m_fst_data[i * 12 + 8];
                    w[0] = (uint8_t)(ov_size >> 24), w[1] = (uint8_t)(ov_size >> 16), w[2] = (uint8_t)(ov_size >> 8), w[3] = (uint8_t)ov_size;
                } else {
                    moved.push_back({i, ov->second.host, ov_size, ov->second.data});
                }
            } else if (fs::exists(host)) {
                add_region(off, len, host.string());
            } else {
                std::cout << "[VDisc] Missing file: " << host << std::endl;
            }
        }
    }

    uint64_t disc_end = 0;
    for (const auto& r : m_regions) disc_end = std::max(disc_end, r.offset + r.size);
    for (const auto& m : moved) {
        const uint64_t off = (disc_end + 0x7FFF) & ~(uint64_t)0x7FFF;
        add_region(off, (m.size + 0x7FFF) & ~(uint64_t)0x7FFF, m.host);
        m_regions.back().pad = true;
        set_mem(m.data, off);
        uint8_t* e = &m_fst_data[m.entry * 12];
        const uint32_t o = (uint32_t)(off >> shift), n = (uint32_t)m.size;
        e[4] = (uint8_t)(o >> 24), e[5] = (uint8_t)(o >> 16), e[6] = (uint8_t)(o >> 8), e[7] = (uint8_t)o;
        e[8] = (uint8_t)(n >> 24), e[9] = (uint8_t)(n >> 16), e[10] = (uint8_t)(n >> 8), e[11] = (uint8_t)n;
        disc_end = off + ((m.size + 0x7FFF) & ~(uint64_t)0x7FFF);
    }
    if (!m_overrides.empty()) {
        std::cout << "[VDisc] Mods: " << replaced << " disc files replaced (" << moved.size()
                  << " larger, moved past the disc's end)" << std::endl;
        if (replaced < m_overrides.size())
            std::cout << "[VDisc] Mods: " << m_overrides.size() - replaced
                      << " replacement files name no file on this disc (ignored)" << std::endl;
    }
}

size_t VirtualDisc::read(uint64_t offset, uint32_t len, uint8_t* dst) {
    if (!m_valid)
        return 0;
    std::memset(dst, 0, len);

    uint64_t end = offset + len;
    uint64_t covered = 0;
    for (const auto& r : m_regions) {
        if (r.offset >= end || r.offset + r.size <= offset)
            continue;
        uint64_t lo = std::max(offset, r.offset);
        uint64_t hi = std::min(end, r.offset + r.size);
        // NWII_FILELOG=1: name each file when a read starts at its beginning (which files the game loads)
        static const bool file_log = std::getenv("NWII_FILELOG") != nullptr;
        if (file_log && lo == r.offset && !r.host_path.empty()) std::cout << "[FILE] " << r.host_path << "\n";
        if (lo == r.offset && nwii_hitch_on())  // (hitch capture: which files the game read)
            nwii_hitch_event("file " + (r.host_path.empty() ? std::string("(in memory)") : r.host_path) + " " + std::to_string(r.size) + " bytes");
        if (r.mem) {
            const uint64_t from = lo - r.offset;
            const uint64_t n = from < r.mem->size() ? std::min<uint64_t>(hi - lo, r.mem->size() - from) : 0;
            if (n) std::memcpy(dst + (lo - offset), r.mem->data() + from, n);
            covered += hi - lo;
            continue;
        }

        if (host::KeepsFilesOpen()) {
            const int64_t got = host::ReadKept(r.host_path, lo - r.offset, dst + (lo - offset), hi - lo);
            if (got < 0) std::cout << "[VDisc] ERROR: Cannot open file " << r.host_path << "\n";
            else covered += r.pad ? hi - lo : (uint64_t)got;  // (past a moved file's end: zeros)
            if (r.size > 65536 && hi - lo <= 0x10000 &&
                (r.host_path.find("sound") != std::string::npos || r.host_path.find("movie") != std::string::npos))
                host::ReadAhead(r.host_path, hi - r.offset);
            continue;
        }

        FILE* f = nullptr;
        if (m_cached_path == r.host_path && m_cached_file != nullptr) {
            f = m_cached_file;
        } else {
            if (m_cached_file) {
                fclose(m_cached_file);
                m_cached_file = nullptr;
            }
            f = fopen(r.host_path.c_str(), "rb");
            if (f) {
                m_cached_path = r.host_path;
                m_cached_file = f;
            }
        }

        if (!f) {
            std::cout << "[VDisc] ERROR: Cannot open file " << r.host_path << "\n";
            continue;
        }
        
#ifdef _WIN32
        _fseeki64(f, (long long)(lo - r.offset), SEEK_SET);
#else
        fseeko(f, (off_t)(lo - r.offset), SEEK_SET);
#endif
        size_t bytes_read = fread(dst + (lo - offset), 1, hi - lo, f);
        if (r.pad) bytes_read = hi - lo;  // (past a moved file's end: zeros)
        if (bytes_read < (hi - lo)) {
            static int trunc_budget = 20;
            if (trunc_budget > 0) {
                trunc_budget--;
                std::cout << "[VDisc] TRUNCATED FILE: " << r.host_path 
                          << " expected " << (hi - lo) << " but got " << bytes_read << "\n";
            }
        }
        covered += bytes_read;
    }

    if (covered < len) {
        static int miss_budget = 40;
        if (miss_budget > 0) {
            miss_budget--;
            std::cout << "[VDisc] MISS: read off=0x" << std::hex << offset
                      << " len=0x" << len << " covered=0x" << covered
                      << std::dec << " (no file region)\n";
        }
    }
    return covered;
}

} 
