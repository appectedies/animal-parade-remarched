#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nwii::runtime {

// Serves disc reads from an extracted game directory (wit/Dolphin layout):



class VirtualDisc {
public:
    static VirtualDisc& get();

    // Disc files served from other host files (mods, riivolution.h): disc path ("/a/b.dat") ->
    // host path, and whether the disc file takes the replacement's size. Set before init().
    // data: served from memory instead of a host file (mods rebuilt at startup, mod_models.h)
    struct FileOverride {
        std::string host;
        bool resize;
        std::shared_ptr<const std::vector<uint8_t>> data = nullptr;
    };
    void set_overrides(std::map<std::string, FileOverride> o) { m_overrides = std::move(o); }

    bool init(const std::string& game_dir);
    bool valid() const { return m_valid; }

    size_t read(uint64_t offset, uint32_t len, uint8_t* dst);

    uint32_t fst_size() const { return (uint32_t)m_fst_data.size(); }
    const std::vector<uint8_t>& fst_data() const { return m_fst_data; }
    const std::vector<uint8_t>& boot_data() const { return m_boot_data; }
    bool is_wii() const { return m_is_wii; }

private:
    VirtualDisc() = default;

    struct Region {
        uint64_t offset;
        uint64_t size;
        std::string host_path;
        const std::vector<uint8_t>* mem = nullptr;  // served from memory instead (the FST, mod files)
        std::shared_ptr<const std::vector<uint8_t>> keep;  // (a mod file's memory)
        bool pad = false;  // a mod file moved past the disc's end: reads past its end give zeros
    };

    void add_region(uint64_t offset, uint64_t size, const std::string& path);
    void parse_fst();

    bool m_valid = false;
    bool m_init_done = false;
    bool m_is_wii = false;
    std::string m_dir;
    std::vector<uint8_t> m_boot_data;
    std::vector<uint8_t> m_fst_data;
    std::vector<Region> m_regions;
    std::map<std::string, FileOverride> m_overrides;

    std::string m_cached_path;
    FILE* m_cached_file = nullptr;
};

} 
