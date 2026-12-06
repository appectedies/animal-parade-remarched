#include "runtime/devices.h"
#include "runtime/config.h"
#include "runtime/cpu_context.h"
#include <SDL.h>
#include <iostream>
#include <vector>
#include <set>
#include <string>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>

namespace nwii::runtime::devices {

struct VNandFile {
    std::string path;
    std::vector<uint8_t> data;
};

static std::vector<VNandFile> g_vnand_files;
static bool g_vnand_init = false;

// The console settings file (/shared2/sys/SYSCONF), which the game's settings library reads:
// "SCv0", an item count, a table of item offsets (one more than the count: the end), then the
// items - a byte (type << 5 | name length - 1), the name, the value - and "SCed" at the end of
// the 16 KB file. Types: 1 big array (u16 length - 1 first), 2 small array (u8 length - 1),
// 3 byte, 4 short, 5 long, 7 bool. Was a malformed stand-in (no table, IPL.AR given as the
// string "NTSC"), so every lookup failed and the game used its defaults (4:3).
// IPL.AR (aspect ratio: 0 = 4:3, 1 = 16:9) follows [graphics] widescreen / NWII_WIDESCREEN.
static std::vector<uint8_t> make_sysconf() {
    struct Item { const char* name; uint8_t type; std::vector<uint8_t> value; };
    const char* ws = std::getenv("NWII_WIDESCREEN");
    const bool wide = ws ? std::atoi(ws) != 0 : nwii::runtime::Config::get().widescreen;
    const std::vector<Item> items = {
        {"IPL.AR", 3, {(uint8_t)(wide ? 1 : 0)}},
        {"IPL.LNG", 3, {1}},        // English
        {"IPL.SND", 3, {1}},        // stereo
        {"IPL.PGS", 3, {0}},        // progressive scan off
        {"IPL.E60", 3, {1}},
        {"IPL.SSV", 3, {0}},        // screen burn-in reduction off
        {"IPL.CB", 5, {0, 0, 0, 0}},
        {"BT.SENS", 5, {0, 0, 0, 3}},
        {"BT.BAR", 3, {0}},         // sensor bar below the screen
        {"BT.SPKV", 3, {0x58}},     // Wii Remote speaker volume
        {"BT.MOT", 3, {1}},         // rumble on
    };
    std::vector<uint8_t> sc(0x4000, 0);
    std::memcpy(sc.data(), "SCv0", 4);
    const size_t n = items.size();
    sc[4] = (uint8_t)(n >> 8), sc[5] = (uint8_t)n;
    size_t off = 6 + 2 * (n + 1);
    auto put16 = [&](size_t at, size_t v) { sc[at] = (uint8_t)(v >> 8), sc[at + 1] = (uint8_t)v; };
    for (size_t i = 0; i < n; ++i) {
        const Item& it = items[i];
        put16(6 + 2 * i, off);
        const size_t len = std::strlen(it.name);
        sc[off++] = (uint8_t)(it.type << 5 | (len - 1));
        std::memcpy(&sc[off], it.name, len), off += len;
        if (it.type == 1) put16(off, it.value.size() - 1), off += 2;
        else if (it.type == 2) sc[off++] = (uint8_t)(it.value.size() - 1);
        std::memcpy(&sc[off], it.value.data(), it.value.size()), off += it.value.size();
    }
    put16(6 + 2 * n, off);
    std::memcpy(&sc[0x3FFC], "SCed", 4);
    return sc;
}

static std::vector<uint8_t> make_setting_txt() {
    const char* txt =
        "AREA=USA\r\n"
        "MODEL=RVL-001\r\n"
        "DVD=0\r\n"
        "MPCH=0x7FFE\r\n"
        "CODE=0\r\n"
        "SERNO=123456789\r\n"
        "VIDEO=NTSC\r\n"
        "GAME=US\r\n";
    return std::vector<uint8_t>(txt, txt + strlen(txt));
}

static void vnand_init() {
    if (g_vnand_init) return;
    g_vnand_init = true;
    g_vnand_files.push_back({"/shared2/sys/SYSCONF", make_sysconf()});
    g_vnand_files.push_back({"/title/00000001/00000002/data/setting.txt", make_setting_txt()});
    g_vnand_files.push_back({"/title/00000001/00000002/data/play_rec.dat", std::vector<uint8_t>(0x20, 0)});
    g_vnand_files.push_back({"/shared2/test2/dvderror.dat", std::vector<uint8_t>(4, 0)});
}

// Files other than the built-in system ones above live in a real folder, so
// saves survive a restart (local patch; it was all in memory, and files the
// game created never existed): $NWII_NAND_DIR, else
// $XDG_DATA_HOME/nwii-animal-parade/nand, else ~/.local/share/nwii-animal-parade/nand.
// Wii paths map below it unchanged (/save/s0000.sv -> <root>/save/s0000.sv).
static std::filesystem::path nand_root() {
    static const std::filesystem::path root = [] {
        std::filesystem::path r;
        if (const char* e = std::getenv("NWII_NAND_DIR")) r = e;
        else if (const char* x = std::getenv("XDG_DATA_HOME")) r = std::filesystem::path(x) / "nwii-animal-parade" / "nand";
        else if (const char* h = std::getenv("HOME")) r = std::filesystem::path(h) / ".local/share/nwii-animal-parade/nand";
        else r = "nand";
        std::error_code ec;
        std::filesystem::create_directories(r, ec);
        std::cout << "[FS] save data folder: " << r.string() << std::endl;
        return r;
    }();
    return root;
}

static std::filesystem::path host_path(const std::string& wii) {
    std::string rel = wii;
    while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
    if (rel.find("..") != std::string::npos) rel.clear();   // stay inside the folder
    return nand_root() / rel;
}

// The host file of a Wii path, for other local additions (ap_clothes.cpp keeps a file beside each save).
std::filesystem::path nwii_nand_host_path(const std::string& wii) { return host_path(wii); }

// IOS file-system error codes
static constexpr int32_t FS_EACCESS = -102, FS_EEXIST = -105, FS_ENOENT = -106;

static constexpr int VNAND_FD_BASE = 20;
static constexpr int VNAND_FD_MAX  = 16;
struct VNandHandle {
    bool open = false;
    int builtin = -1;              // index into g_vnand_files, or -1 for a host file
    std::string path;              // Wii path of a host file
    std::vector<uint8_t> data;     // host file contents while open
    bool dirty = false;
    bool backed_up = false;        // the copy on disk was kept before the first change (backup_save)
    uint32_t pos = 0;
};
static VNandHandle g_vnand_handles[VNAND_FD_MAX];

static std::vector<uint8_t>& handle_data(VNandHandle& h) {
    return h.builtin >= 0 ? g_vnand_files[h.builtin].data : h.data;
}

// Before a save file is replaced (the game renames a new file over it) or first changed through
// a handle, the copy on disk is kept in
// <save data folder>/save-backups/<name>.<date-time> (the newest kSaveBackups per file stay).
static constexpr size_t kSaveBackups = 10;
static void backup_save(const std::filesystem::path& hp) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (hp.extension() != ".sv" || !fs::is_regular_file(hp, ec) || fs::file_size(hp, ec) == 0) return;
    const fs::path dir = nand_root() / "save-backups";
    fs::create_directories(dir, ec);
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
    const std::string prefix = hp.filename().string() + ".";
    const fs::path to = dir / (prefix + stamp);
    if (!fs::exists(to, ec)) {
        fs::copy_file(hp, to, ec);
        if (ec) { std::cout << "[FS] couldn't back up " << hp.string() << ": " << ec.message() << std::endl; return; }
    }
    std::vector<fs::path> old;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().filename().string().rfind(prefix, 0) == 0) old.push_back(it->path());
    std::sort(old.begin(), old.end());  // (the names sort by time)
    for (size_t i = 0; i + kSaveBackups < old.size(); ++i) fs::remove(old[i], ec);
}

// Writes a changed file to disk: to a temporary file first, which replaces the old one only when
// all of it was written (a full disk must not leave half a save). False if it couldn't be written;
// the handle stays dirty and the file on disk is the last good one.
static std::set<std::string> g_unwritten;  // Wii paths whose last write to disk failed
static bool flush_handle(VNandHandle& h) {
    if (h.builtin >= 0 || !h.dirty) return true;
    const auto hp = host_path(h.path);
    std::error_code ec;
    std::filesystem::create_directories(hp.parent_path(), ec);
    if (!h.backed_up) backup_save(hp), h.backed_up = true;
    const auto tmp = hp.string() + ".tmp";
    bool ok = false;
    if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
        ok = h.data.empty() || std::fwrite(h.data.data(), 1, h.data.size(), f) == h.data.size();
        ok = std::fflush(f) == 0 && ok;
        ok = std::fclose(f) == 0 && ok;
        if (ok) {
            std::filesystem::rename(tmp, hp, ec);
            ok = !ec;
        }
    }
    if (!ok) {
        std::filesystem::remove(tmp, ec);
        if (g_unwritten.insert(h.path).second)
            std::cerr << "[FS] COULD NOT WRITE " << hp.string() << " (disk full or no permission?): the file on disk is unchanged" << std::endl;
        return false;
    }
    g_unwritten.erase(h.path);
    h.dirty = false;
    return true;
}

static uint32_t guest_addr(uint32_t a) {
    if (a < 0x01800000 || (a >= 0x10000000 && a < 0x14000000)) a |= 0x80000000;
    return a;
}

static std::string read_path(CPUContext& ctx, uint32_t addr, uint32_t max = 64) {
    std::string s;
    addr = guest_addr(addr);
    for (uint32_t i = 0; i < max; i++) {
        const char c = (char)ctx.mmu.read8(addr + i);
        if (!c) break;
        s += c;
    }
    return s;
}

static bool builtin_exists(const std::string& path) {
    for (auto& f : g_vnand_files) if (f.path == path) return true;
    return false;
}

// NWII_FSLOG=1: every file operation
#define FSLOG(x) do { if (NWII_ENV_FLAG("NWII_FSLOG")) { std::cout << "[FSLOG] " << x << std::endl; } } while (0)

static uint32_t s_last_read_buf = 0, s_last_read_len = 0, s_last_read_off = 0;
static int s_last_read_slot = -1;

class FSDevice : public IDevice {
public:
    const char* get_name() const override { return "/dev/fs"; }
    bool matches_path(const std::string& path) const override {

        if (path == "/dev/fs") return true;
        if (path.find("/dev/") == 0) return false; 
        return path.find("/") == 0;
    }
    
    int32_t open(CPUContext& ctx, const std::string& path, uint32_t mode) override {
        vnand_init();
        if (path == "/dev/fs")
            return IPC_OK; 
        int slot = -1;
        for (int s = 0; s < VNAND_FD_MAX && slot < 0; ++s)
            if (!g_vnand_handles[s].open) slot = s;
        if (slot < 0) return -106;
        VNandHandle h;
        h.open = true;
        for (int i = 0; i < (int)g_vnand_files.size(); ++i)
            if (g_vnand_files[i].path == path) h.builtin = i;
        if (h.builtin < 0) {
            const auto hp = host_path(path);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(hp, ec)) {
                std::cout << "[FS] open: no such file " << path << std::endl;
                return FS_ENOENT;
            }
            h.path = path;
            if (FILE* f = std::fopen(hp.string().c_str(), "rb")) {
                std::fseek(f, 0, SEEK_END);
                const long n = std::ftell(f);
                std::fseek(f, 0, SEEK_SET);
                h.data.resize(n > 0 ? (size_t)n : 0);
                if (n > 0 && std::fread(h.data.data(), 1, (size_t)n, f) != (size_t)n) h.data.clear();
                std::fclose(f);
            }
        }
        FSLOG("open " << path << " mode " << mode << " -> fd " << VNAND_FD_BASE + slot << " size " << (h.builtin >= 0 ? g_vnand_files[h.builtin].data.size() : h.data.size()));
        g_vnand_handles[slot] = std::move(h);
        return VNAND_FD_BASE + slot;
    }
    
    int32_t close(CPUContext& ctx, uint32_t fd) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            FSLOG("close fd " << fd);
            if (NWII_ENV_FLAG("NWII_FSLOG") && s_last_read_slot == slot && s_last_read_len > 64) {
                // compare what the game holds now with what was read
                auto& d = handle_data(g_vnand_handles[slot]);
                uint32_t diff = 0, first = 0;
                for (uint32_t i = 0; i < s_last_read_len; i++)
                    if (ctx.mmu.read8(s_last_read_buf + i) != d[s_last_read_off + i]) { if (!diff++) first = i; }
                FSLOG("  buffer " << std::hex << s_last_read_buf << std::dec << " differs from file in " << diff << " bytes (first at +" << first << ")");
                s_last_read_slot = -1;
            }
            flush_handle(g_vnand_handles[slot]);
            g_vnand_handles[slot] = VNandHandle{};
        }
        return IPC_OK;
    }
    
    int32_t read(CPUContext& ctx, uint32_t fd, uint32_t buf, uint32_t len) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& d = handle_data(h);
            uint32_t avail = h.pos < d.size() ? (uint32_t)d.size() - h.pos : 0;
            uint32_t to_read = std::min(len, avail);
            uint32_t virt_ptr = guest_addr(buf);
            if (virt_ptr >= 0x80000000 && virt_ptr < 0x94000000 && to_read > 0) {
                for (uint32_t i = 0; i < to_read; ++i)
                    ctx.mmu.write8(virt_ptr + i, d[h.pos + i]);
            }
            FSLOG("read fd " << fd << " len " << len << " at " << h.pos << " -> " << to_read << " buf " << std::hex << virt_ptr << std::dec);
            if (NWII_ENV_FLAG("NWII_FSLOG") && len > 1000) {
                std::cout << "[FSLOG]   stack lr=0x" << std::hex << ctx.lr;
                uint32_t sp = ctx.gpr[1];
                for (int i = 0; i < 12 && sp >= 0x80000000u && sp < 0x94000000u; ++i) {
                    sp = ctx.mmu.read32(sp);
                    if (sp < 0x80000000u || sp >= 0x94000000u) break;
                    std::cout << " <-0x" << ctx.mmu.read32(sp + 4);
                }
                std::cout << std::dec << std::endl;
            }
            s_last_read_buf = virt_ptr;
            s_last_read_len = to_read;
            s_last_read_off = h.pos;
            s_last_read_slot = slot;
            h.pos += to_read;
            return to_read;
        }
        return 0; 
    }
    
    int32_t write(CPUContext& ctx, uint32_t fd, uint32_t buf, uint32_t len) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& d = handle_data(h);
            if (h.pos + len > d.size())
                d.resize(h.pos + len, 0);
            uint32_t virt_ptr = guest_addr(buf);
            if (virt_ptr >= 0x80000000 && virt_ptr < 0x94000000 && len > 0) {
                for (uint32_t i = 0; i < len; ++i)
                    d[h.pos + i] = ctx.mmu.read8(virt_ptr + i);
            }
            FSLOG("write fd " << fd << " len " << len << " at " << h.pos);
            h.pos += len;
            h.dirty = true;
            // write through: a crash must not lose a save. Not written: the game is told the
            // storage is full (IOS FS error -108) and reports a failed save
            if (!flush_handle(h)) return -108;
            return len;
        }
        return 0;
    }

    int32_t seek(CPUContext& ctx, uint32_t fd, int32_t offset, int32_t whence) override {
        int slot = fd - VNAND_FD_BASE;
        if (slot >= 0 && slot < VNAND_FD_MAX && g_vnand_handles[slot].open) {
            auto& h = g_vnand_handles[slot];
            auto& d = handle_data(h);
            if (whence == 0) h.pos = offset; 
            else if (whence == 1) h.pos += offset; 
            else if (whence == 2) h.pos = d.size() + offset; 
            FSLOG("seek fd " << fd << " off " << offset << " whence " << whence << " -> " << h.pos);
            return h.pos;
        }
        return IPC_OK;
    }

    // /dev/fs commands (and GetFileStats on an open file)
    int32_t ioctl(CPUContext& ctx, const IpcRequest& req) override {
        vnand_init();
        const uint32_t in = req.in_buf, out = guest_addr(req.out_buf);
        std::error_code ec;
        FSLOG("ioctl 0x" << std::hex << req.ioctl_cmd << std::dec << " fd " << req.fd << " in " << req.in_size << " out " << req.out_size);
        switch (req.ioctl_cmd) {
        case 0x02:                                   // GetStats: plenty of free space
            if (req.out_buf && req.out_size >= 28) {
                const uint32_t v[7] = {0x4000, 0x4000, 0x0, 0x1000, 0x0, 0x1000, 0x0};
                for (int i = 0; i < 7; i++) ctx.mmu.write32(out + i * 4, v[i]);
            }
            return IPC_OK;
        case 0x03:                                   // CreateDir(attr block, path at +6)
        case 0x09: {                                 // CreateFile
            const std::string path = read_path(ctx, in + 6);
            const auto hp = host_path(path);
            if (builtin_exists(path) || std::filesystem::exists(hp, ec)) return FS_EEXIST;
            std::filesystem::create_directories(req.ioctl_cmd == 0x03 ? hp : hp.parent_path(), ec);
            if (req.ioctl_cmd == 0x09)
                if (FILE* f = std::fopen(hp.string().c_str(), "wb")) std::fclose(f);
            std::cout << "[FS] create " << (req.ioctl_cmd == 0x03 ? "dir " : "file ") << path << std::endl;
            return IPC_OK;
        }
        case 0x05:                                   // SetAttr: accepted
            return IPC_OK;
        case 0x06: {                                 // GetAttr(path) -> attr block
            const std::string path = read_path(ctx, in);
            FSLOG("getattr " << path << (builtin_exists(path) || std::filesystem::exists(host_path(path), ec) ? " found" : " missing"));
            if (!builtin_exists(path) && !std::filesystem::exists(host_path(path), ec)) return FS_ENOENT;
            if (req.out_buf && req.out_size >= 0x4C) {
                for (uint32_t i = 0; i < 0x4C; i += 4) ctx.mmu.write32(out + i, 0);
                ctx.mmu.write32(out + 0, 0x1000);    // owner
                ctx.mmu.write16(out + 4, 0x0001);    // group
                for (size_t i = 0; i < path.size() && i < 63; i++) ctx.mmu.write8(out + 6 + i, path[i]);
                ctx.mmu.write8(out + 0x46, 3);       // owner read/write
                ctx.mmu.write8(out + 0x47, 3);
                ctx.mmu.write8(out + 0x48, 3);
            }
            return IPC_OK;
        }
        case 0x07: {                                 // Delete(path)
            const std::string path = read_path(ctx, in);
            const auto hp = host_path(path);
            if (!std::filesystem::exists(hp, ec)) return FS_ENOENT;
            std::filesystem::remove_all(hp, ec);
            std::cout << "[FS] delete " << path << std::endl;
            return IPC_OK;
        }
        case 0x08: {                                 // Rename(old, new)
            const std::string from = read_path(ctx, in), to = read_path(ctx, in + 64);
            const auto hf = host_path(from), ht = host_path(to);
            if (!std::filesystem::exists(hf, ec)) return FS_ENOENT;
            // a file that couldn't be written in full never replaces another (the game goes on to
            // rename a new save over the old one even when its writes failed)
            if (g_unwritten.count(from)) {
                std::cerr << "[FS] NOT SAVED: " << from << " could not be written, " << to << " is left as it was" << std::endl;
                std::filesystem::remove(hf, ec);
                g_unwritten.erase(from);
                // The game shows the save as done whatever comes back here, so the player is told
                // (over the game's window only: with none, SDL would start an outside dialog program)
                const char* drv = SDL_GetCurrentVideoDriver();
                SDL_Window* w = SDL_GL_GetCurrentWindow();
                if (w && drv && std::strcmp(drv, "offscreen") && std::strcmp(drv, "dummy"))
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Animal Parade",
                        ("The game could NOT be saved: writing to\n" + nand_root().string() +
                         "\nfailed (is the disk full?).\n\nYour previous save is untouched. "
                         "Free some space and save again.").c_str(), w);
                return -108;
            }
            std::filesystem::create_directories(ht.parent_path(), ec);
            // (the game saves to /tmp/<file> and renames it over the save: the old save is kept
            // as a backup first, and replaced in one step - never removed before the new one is there)
            backup_save(ht);
            if (std::filesystem::is_directory(ht, ec)) std::filesystem::remove_all(ht, ec);
            std::filesystem::rename(hf, ht, ec);
            std::cout << "[FS] rename " << from << " -> " << to << std::endl;
            return ec ? FS_EACCESS : IPC_OK;
        }
        case 0x0B: {                                 // GetFileStats on an open file
            const int slot = (int)req.fd - VNAND_FD_BASE;
            if (slot < 0 || slot >= VNAND_FD_MAX || !g_vnand_handles[slot].open) return IPC_EINVAL;
            auto& h = g_vnand_handles[slot];
            if (req.out_buf) {
                ctx.mmu.write32(out, (uint32_t)handle_data(h).size());
                ctx.mmu.write32(out + 4, h.pos);
            }
            return IPC_OK;
        }
        default:
            std::cout << "[FS] unhandled ioctl 0x" << std::hex << req.ioctl_cmd << std::dec << std::endl;
            return IPC_OK;
        }
    }

    int32_t ioctlv(CPUContext& ctx, const IpcRequest& req) override {
        std::error_code ec;
        auto vec = [&](uint32_t i) -> IoctlvVector {
            return i < req.ioctlv_vecs.size() ? req.ioctlv_vecs[i] : IoctlvVector{0, 0};
        };
        FSLOG("ioctlv 0x" << std::hex << req.ioctl_cmd << std::dec << " in " << req.arg_cnt_in << " out " << req.arg_cnt_out);
        if (req.ioctl_cmd == 0x04) {                 // ReadDir(path[, max]) -> names, count
            const std::string path = read_path(ctx, vec(0).addr);
            const auto hp = host_path(path);
            if (!std::filesystem::is_directory(hp, ec)) return FS_ENOENT;
            std::vector<std::string> names;
            for (auto& e : std::filesystem::directory_iterator(hp, ec)) {
                const std::string n = e.path().filename().string();
                if (n.size() < 13 && n.find(".tmp") == std::string::npos) names.push_back(n);
            }
            std::sort(names.begin(), names.end());
            if (req.arg_cnt_in >= 2 && req.arg_cnt_out >= 2) {
                const uint32_t max = ctx.mmu.read32(guest_addr(vec(1).addr));
                const uint32_t buf = guest_addr(vec(2).addr);
                uint32_t off = 0, count = 0;
                for (auto& n : names) {
                    if (count >= max) break;
                    for (char c : n) ctx.mmu.write8(buf + off++, (uint8_t)c);
                    ctx.mmu.write8(buf + off++, 0);
                    count++;
                }
                ctx.mmu.write32(guest_addr(vec(3).addr), count);
            } else {
                ctx.mmu.write32(guest_addr(vec(1).addr), (uint32_t)names.size());
            }
            return IPC_OK;
        }
        if (req.ioctl_cmd == 0x0C) {                 // GetUsage(path) -> clusters, inodes
            const auto hp = host_path(read_path(ctx, vec(0).addr));
            uint64_t bytes = 0, inodes = 0;
            if (std::filesystem::is_directory(hp, ec))
                for (auto& e : std::filesystem::recursive_directory_iterator(hp, ec)) {
                    inodes++;
                    if (e.is_regular_file(ec)) bytes += e.file_size(ec);
                }
            FSLOG("getusage " << read_path(ctx, vec(0).addr) << " bytes " << bytes << " inodes " << inodes);
            ctx.mmu.write32(guest_addr(vec(1).addr), (uint32_t)((bytes + 0x3FFF) / 0x4000));
            ctx.mmu.write32(guest_addr(vec(2).addr), (uint32_t)inodes);
            return IPC_OK;
        }
        std::cout << "[FS] unhandled ioctlv 0x" << std::hex << req.ioctl_cmd << std::dec << std::endl;
        return IPC_OK;
    }
};

std::unique_ptr<IDevice> create_fs_device() {
    return std::make_unique<FSDevice>();
}

} 
