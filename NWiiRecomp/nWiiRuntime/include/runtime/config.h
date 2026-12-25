#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace nwii {
namespace runtime {

enum class Platform {
    Wii,
    GameCube,
    WiiU
};

enum class Backend {
    OpenGL,
    Metal
};

struct GameProfile {

    uint32_t callback_stack_top = 0;

    std::vector<std::string> disable_modules;

    
    std::string rpl_path;

    

    uint32_t ext_interrupt_dispatch = 0;

    

    uint32_t sched_lock_offset = 0;
};

class Config {
public:
    static Config& get() {
        static Config instance;
        return instance;
    }

    void load(const std::string& filepath);

    
    void load_game_profile();

    Platform platform = Platform::Wii;
    Backend backend = Backend::OpenGL;
    bool enable_vsync = true;
    int window_width = 640;
    int window_height = 480;
    // [graphics] internal_resolution: the EFB is drawn at this multiple of 640x480 (1-8)
    int internal_resolution = 1;
    bool fullscreen = false;  // [graphics] fullscreen: start in borderless fullscreen (F11 toggles)
    // [graphics] frame_interpolation: draw an in-between frame for each game frame (60 fps from
    // the game's 30); NWII_INTERP=0/1 overrides
    bool frame_interpolation = false;
    // frame_interpolation = "always": every tick, even when the CPU can't keep up (true / "auto":
    // only while it can, hle/ap_gameinterp.cpp)
    bool frame_interpolation_always = false;
    // [graphics] smoothing_method = "renderer": the renderer makes the in-between pictures from each
    // of the game's draws with what the game says moved (light on the CPU: a Steam Deck); "game"
    // (the default): the game draws the scene a second time for them (exact, needs a fast CPU)
    bool smoothing_renderer = false;
    // ..."blend": above 60 pictures a second the game draws one in-between picture a tick and the
    // real one, and the others are made from those two (hle/gx/stream_blend.cpp)
    bool smoothing_blend = false;
    bool hitch_capture = false;  // save the last seconds' timings when a picture is held too long (core/prof.cpp)
    int hitch_ms = 60;           // ...this long, at least
    bool smooth_120 = true;  // the display's full rate: on a 120 Hz display three in-between pictures a tick, on 144 Hz one
                             // for every refresh (false: about 60 a second; ap_gameinterp.cpp)
    bool smooth_nameplates = true;  // nameplates between the game's whole 640x480 pixels (ap_gameinterp.cpp)
    // [graphics] widescreen: the console's aspect setting says 16:9 (the game lays itself out for
    // it) and the window shows a 16:9 picture; NWII_WIDESCREEN=0/1 overrides
    bool widescreen = false;
    // [graphics] widescreen_patches: "ADDR=VALUE" (hex) 32-bit guest memory writes applied at boot
    // when widescreen is on - for a game without its own 16:9 mode, e.g. its camera's aspect
    std::vector<std::pair<uint32_t, uint32_t>> widescreen_patches;
    std::string game_dir;
    // [mods] riivolution: the mods' Riivolution patch (apmod.py build writes it), see mods.h
    std::string mods_riivolution;
    // [mods] builder / folder: apmod.py and the mods folder; the game runs the build first when a
    // file in the folder is newer than the patch
    std::string mods_builder, mods_folder;
    // the config file's folder: relative mod paths are relative to it (mods.cpp)
    std::string config_dir;
    // [textures] packs: folders of replacement textures named like Dolphin's (hires_textures.h);
    // vram_mb: how much video memory they may hold (least recently used ones are dropped)
    std::vector<std::string> texture_packs;
    int texture_vram_mb = 2048;
    // [textures] cache: where compressed copies of PNG textures are kept ("default":
    // ~/.cache/nwii-animal-parade/textures; "" = none)
    std::string texture_cache = "default";
    // [looks] clean_textures: cleaned copies of the player's textures to find the hair and eyes on (looks.h)
    std::string looks_clean;
    // [looks] masks: a folder of masks made elsewhere (a copy of a PC's ~/.cache/nwii-animal-parade/looks:
    // a Steam Deck has no mod builder); relative to the config's folder
    std::string looks_masks;
    // [looks] edits: hand-edited masks used in place of the made ones (default
    // ~/.local/share/nwii-animal-parade/looks-edits); relative to the config's folder
    std::string looks_edits;

    
    
    std::string game_id = "RSZK";

    

    

    
    int input_mode = 6;

    float gyro_sensitivity = 1.0f;

    float pointer_speed = 1.0f;

    int phone_port = 4313;

    GameProfile game_profile;

private:
    Config() = default;
};

} 
} 
