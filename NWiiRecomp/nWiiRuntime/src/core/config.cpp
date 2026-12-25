#include "runtime/config.h"
#include <toml++/toml.hpp>
#include <iostream>
#include <filesystem>

namespace nwii {
namespace runtime {

// [hle] idle_loop (hle/ios.cpp; kept out of config.h, which the translated game code includes)
extern "C" uint32_t g_nwii_idle_loop;
uint32_t g_nwii_idle_loop = 0;
extern "C" bool g_nwii_idle_sleep;  // [hle] idle_sleep (hle/ios.cpp)
bool g_nwii_idle_sleep = false;

void Config::load(const std::string& filepath) {
    {
        std::error_code ec;
        const auto abs = std::filesystem::absolute(filepath, ec);
        config_dir = ec ? std::string() : abs.parent_path().string();
    }
    if (!std::filesystem::exists(filepath)) {
        std::cout << "[Config] Config file " << filepath << " not found, using defaults." << std::endl;
        return;
    }

    try {
        toml::table tbl = toml::parse_file(filepath);

        auto plat = tbl["system"]["platform"].value<std::string>();
        if (plat) {
            if (*plat == "GameCube" || *plat == "gamecube") {
                platform = Platform::GameCube;
                std::cout << "[Config] Platform set to GameCube." << std::endl;
            } else if (*plat == "WiiU" || *plat == "wiiu" || *plat == "Wii U") {
                platform = Platform::WiiU;
                std::cout << "[Config] Platform set to Wii U." << std::endl;
            } else {
                platform = Platform::Wii;
                std::cout << "[Config] Platform set to Wii." << std::endl;
            }
        }

        auto vsync = tbl["graphics"]["vsync"].value<bool>();
        if (vsync) enable_vsync = *vsync;

        auto back = tbl["graphics"]["backend"].value<std::string>();
        if (back) {
            if (*back == "Metal" || *back == "metal") {
                backend = Backend::Metal;
                std::cout << "[Config] Backend set to Metal." << std::endl;
            } else {
                backend = Backend::OpenGL;
                std::cout << "[Config] Backend set to OpenGL." << std::endl;
            }
        }

        auto w = tbl["graphics"]["window_width"].value<int>();
        if (w) window_width = *w;

        auto h = tbl["graphics"]["window_height"].value<int>();
        if (h) window_height = *h;

        auto ir = tbl["graphics"]["internal_resolution"].value<int>();
        if (ir) internal_resolution = *ir < 1 ? 1 : *ir > 8 ? 8 : *ir;

        auto fs = tbl["graphics"]["fullscreen"].value<bool>();
        if (fs) fullscreen = *fs;
        auto fi = tbl["graphics"]["frame_interpolation"].value<bool>();
        if (fi) frame_interpolation = *fi;
        if (auto fs = tbl["graphics"]["frame_interpolation"].value<std::string>()) {  // "auto", "always", "off"
            frame_interpolation = *fs != "off";
            frame_interpolation_always = *fs == "always";
        }
        if (auto sm = tbl["graphics"]["smoothing_method"].value<std::string>()) smoothing_renderer = *sm == "renderer", smoothing_blend = *sm == "blend";
        smooth_nameplates = tbl["graphics"]["smooth_nameplates"].value_or(smooth_nameplates);
        smooth_120 = tbl["graphics"]["smooth_120"].value_or(smooth_120);
        hitch_capture = tbl["system"]["hitch_capture"].value_or(hitch_capture);
        hitch_ms = (int)tbl["system"]["hitch_ms"].value_or((int64_t)hitch_ms);
        auto wsv = tbl["graphics"]["widescreen"].value<bool>();
        if (wsv) widescreen = *wsv;
        if (auto wp = tbl["graphics"]["widescreen_patches"].as_array()) {
            wp->for_each([this](const toml::value<std::string>& v) {
                const std::string& t = *v;
                const size_t eq = t.find('=');
                if (eq == std::string::npos) return;
                widescreen_patches.push_back({(uint32_t)std::stoul(t.substr(0, eq), nullptr, 16),
                                              (uint32_t)std::stoul(t.substr(eq + 1), nullptr, 16)});
            });
        }

        if (auto il = tbl["hle"]["idle_loop"].value<std::string>()) g_nwii_idle_loop = (uint32_t)std::stoul(*il, nullptr, 16);
        if (auto is = tbl["hle"]["idle_sleep"].value<bool>()) g_nwii_idle_sleep = *is;
        if (auto mr = tbl["mods"]["riivolution"].value<std::string>()) mods_riivolution = *mr;
        if (auto mb = tbl["mods"]["builder"].value<std::string>()) mods_builder = *mb;
        if (auto mf = tbl["mods"]["folder"].value<std::string>()) mods_folder = *mf;
        if (auto tp = tbl["textures"]["packs"].as_array())
            tp->for_each([this](const toml::value<std::string>& v) { texture_packs.push_back(*v); });
        if (auto tv = tbl["textures"]["vram_mb"].value<int64_t>()) texture_vram_mb = (int)*tv;
        if (auto tc = tbl["textures"]["cache"].value<std::string>()) texture_cache = *tc;
        if (auto lc = tbl["looks"]["clean_textures"].value<std::string>()) looks_clean = *lc;
        if (auto lm = tbl["looks"]["masks"].value<std::string>()) looks_masks = *lm;
        if (auto le = tbl["looks"]["edits"].value<std::string>()) looks_edits = *le;
        auto gid = tbl["game"]["id"].value<std::string>();
        if (gid) {
            game_id = *gid;
            std::cout << "[Config] Game ID override: " << game_id << std::endl;
        }

        auto mode = tbl["input"]["mode"].value<int>();
        if (mode) {
            input_mode = *mode;
            static const char* mode_names[] = {
                "", "wiimote-bluetooth", "gamepad-classic",
                "gamepad-pointer-assist", "gamepad-full-tilt",
                "smartphone", "keyboard-mouse", "touch"
            };
            if (input_mode >= 1 && input_mode <= 7)
                std::cout << "[Config] Input mode " << input_mode << " ("
                          << mode_names[input_mode] << ")" << std::endl;
            else
                std::cout << "[Config] Unknown input mode " << input_mode
                          << ", falling back to 6 (keyboard-mouse)" << std::endl;
        }

        auto gyro = tbl["input"]["gyro_sensitivity"].value<double>();
        if (gyro) gyro_sensitivity = (float)*gyro;

        auto pspeed = tbl["input"]["pointer_speed"].value<double>();
        if (pspeed) pointer_speed = (float)*pspeed;

        auto pport = tbl["input"]["phone_port"].value<int>();
        if (pport) phone_port = *pport;

        auto eid = tbl["hle"]["ext_interrupt_dispatch"].value<int64_t>();
        if (eid && *eid != 0) {
            game_profile.ext_interrupt_dispatch = (uint32_t)*eid;
            std::cout << "[Config] ext_interrupt_dispatch = 0x"
                      << std::hex << game_profile.ext_interrupt_dispatch
                      << std::dec << std::endl;
        }

        auto slo = tbl["hle"]["sched_lock_offset"].value<int64_t>();
        if (slo && *slo != 0) {
            game_profile.sched_lock_offset = (uint32_t)*slo;
            std::cout << "[Config] sched_lock_offset = 0x"
                      << std::hex << game_profile.sched_lock_offset
                      << std::dec << std::endl;
        }

    } catch (const toml::parse_error& err) {

        std::cerr << "[Config] Failed to parse config.toml:\n" << err << std::endl;
    }
}

void Config::load_game_profile() {
    
    std::vector<std::string> search_paths = {
        "assets/games/" + game_id + ".toml",
        game_dir + "/../assets/games/" + game_id + ".toml",
    };

    std::string found_path;
    for (const auto& p : search_paths) {
        if (std::filesystem::exists(p)) {
            found_path = p;
            break;
        }
    }

    if (found_path.empty()) {
        std::cout << "[Config] No game profile for " << game_id << " (using defaults)." << std::endl;
        return;
    }

    try {
        toml::table tbl = toml::parse_file(found_path);

        auto cst = tbl["quirks"]["callback_stack_top"].value<int64_t>();
        if (cst) {
            game_profile.callback_stack_top = (uint32_t)*cst;
            std::cout << "[Config] Game profile: callback_stack_top = 0x"
                      << std::hex << game_profile.callback_stack_top << std::dec << std::endl;
        }

        if (auto mods = tbl["quirks"]["disable_module"].as_array()) {
            mods->for_each([this](const toml::value<std::string>& v) {
                game_profile.disable_modules.push_back(*v);
                std::cout << "[Config] Game profile: disable_module = " << *v << std::endl;
            });
        }

        auto rpl = tbl["game"]["rpl_path"].value<std::string>();
        if (rpl) game_profile.rpl_path = *rpl;

        auto eid = tbl["hle"]["ext_interrupt_dispatch"].value<int64_t>();
        if (eid) {
            game_profile.ext_interrupt_dispatch = (uint32_t)*eid;
            std::cout << "[Config] Game profile: ext_interrupt_dispatch = 0x"
                      << std::hex << game_profile.ext_interrupt_dispatch
                      << std::dec << std::endl;
        }

        std::cout << "[Config] Loaded game profile: " << found_path << std::endl;

    } catch (const toml::parse_error& err) {
        std::cerr << "[Config] Failed to parse game profile " << found_path
                  << ":\n" << err << std::endl;
    }
}

} 
} 
