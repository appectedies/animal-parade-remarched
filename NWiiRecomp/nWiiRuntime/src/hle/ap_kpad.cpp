#include <chrono>
// Wii Remote input for Harvest Moon: Animal Parade (RBIEE9), local addition.
//
// The game reads its controllers through KPADRead (main.dol 0x802EC5A0, bound with [hle_hooks]
// "802EC5A0" = "AP_KPADRead"): KPADRead(chan, KPADStatus buf[], count) -> samples written. This SDK's
// KPADStatus is 0xB0 bytes; the fields the game reads (its controller update, FUN_80304AAC):
//   +0x00 hold, +0x04 trigger, +0x08 release (Wii Remote buttons, WPAD_BUTTON_*)
//   +0x0C acc xyz, +0x18 acc_value, +0x1C acc_speed
//   +0x20 pos x/y (pointer, -1..1, x right, y down), +0x30 pos speed, +0x34 horizon x/y, +0x48 dist
//   +0x5C dev_type (0 Remote, 1 Nunchuk, 2 Classic, 0xFD not found), +0x5D wpad_err, +0x5E dpd_valid
//   +0x60 Nunchuk: stick x/y (-1..1, y up)
//   +0x60 Classic: hold/trigger/release (WPAD_CL_BUTTON_*), +0x6C left stick, +0x74 right stick,
//         +0x7C L trigger, +0x80 R trigger
// The game picks its control scheme from dev_type, so:
//   * a gamepad (first SDL game controller) is player 1's Classic Controller;
//   * without one, keyboard + mouse are player 1's Wii Remote + Nunchuk (the mouse is the pointer);
//   * the mouse is also Wii Remote 2, whose pointer is the "2P" heart that rubs villagers and
//     animals: always with a gamepad, and while Ctrl is held in keyboard mode.
//   Which keys and controller buttons are which is the player's choice (runtime/controls.h; the
//   defaults are those above and in the menu's Controls page); the sticks stay the sticks.
// AP_INPUT_SCRIPT="12:A,15:A,20.5:PLUS" presses Remote buttons (A B C Z 1 2 PLUS MINUS HOME UP DOWN
// LEFT RIGHT) on player 1 for 0.2 s at those seconds after start, for unattended boot tests.
// NWII_INPUT_RECORD=<file> writes player 1/2's controller state to <file> whenever it changes,
// stamped with the game's read count (KPADRead calls on channel 0, one per game tick) and the
// game's own frame count (ticks of its frame function, which loading screens don't run: how many
// ticks a load takes depends on how fast the game runs). NWII_INPUT_REPLAY=<file> plays such a
// file back in place of the live controllers, for repeating a route someone played by hand (e.g.
// into Harmonica Town); with NWII_INPUT_BYFRAME=1 by the frame count, so a replay lines up across
// builds of different speed. Recording while replaying re-records the replayed run (adds frame
// counts to an older recording).
// SDL is sampled on the main thread (ApKpadSource::update, run by InputManager); the CPU thread only
// copies the snapshot.
#include "runtime/cpu_context.h"
#include "input/input_manager.h"
#include <SDL.h>
#include "runtime/controls.h"
#include "runtime/prompts.h"
#include "runtime/quick_items.h"
#include "runtime/ui.h"
#include "runtime/user_settings.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <mutex>
#include <cstdlib>
#include <string>
#include <vector>

using namespace nwii::runtime;
uint64_t nwii_game_frames();  // ap_gameinterp.cpp
// KPADRead calls on channel 0 so far, for other threads (the renderer's NWII_SHOTREADS)
static std::atomic<uint64_t> s_reads_seen{0};
uint64_t nwii_input_reads() { return s_reads_seen.load(std::memory_order_relaxed); }
bool nwii_widescreen();       // hle/gx/renderer_gl.cpp
bool nwii_heart_shown();      // ap_widescreen.cpp
unsigned nwii_picture_lines();  // the same: the picture's lines (448: stretched to the window)
void MenuMouse(nwii::runtime::CPUContext &ctx, int field_mode, bool valid, float px, float py, uint32_t &hold, float &stick_x,
               float &stick_y);  // ap_menumouse.cpp
void CameraEveryRead(CPUContext &ctx);  // ap_menumouse.cpp
void CameraClassic(CPUContext &ctx, uint32_t &cl_hold, float &rx, float &ry);  // ap_menumouse.cpp

void nwii_viewfinder_toggle();  // hle/gx/renderer_gl.cpp: the camera's viewfinder hidden / shown
// hle/ap_orbit.cpp: the free camera in play
extern std::atomic<int> nwii_press_back;  // (hle/ap_holditem.cpp)
extern std::atomic<bool> nwii_dpad_down;  // (hle/ap_holditem.cpp)
bool nwii_playcam_ready();
void nwii_playcam_stick(float turn, float tilt, float zoom);
void nwii_playcam_mouse(float dx, float dy, float wheel);
void nwii_playcam_reset();
bool nwii_race_active();         // hle/ap_menumouse.cpp
void nwii_freecam_toggle();     // hle/ap_menumouse.cpp: the free camera on / off
bool nwii_storage_grid();       // hle/ap_menumouse.cpp: a storage's grid on the screen (the middle button merges)

namespace {

// WPAD core buttons (the game's table at 0x804CFA10)
constexpr uint32_t B_LEFT = 0x0001, B_RIGHT = 0x0002, B_DOWN = 0x0004, B_UP = 0x0008, B_PLUS = 0x0010,
                   B_2 = 0x0100, B_1 = 0x0200, B_B = 0x0400, B_A = 0x0800, B_MINUS = 0x1000,
                   B_Z = 0x2000, B_C = 0x4000, B_HOME = 0x8000;
// Classic Controller buttons (the game's table at 0x804CFA44)
constexpr uint32_t CL_UP = 0x0001, CL_LEFT = 0x0002, CL_ZR = 0x0004, CL_X = 0x0008, CL_A = 0x0010,
                   CL_Y = 0x0020, CL_B = 0x0040, CL_ZL = 0x0080, CL_R = 0x0200, CL_PLUS = 0x0400,
                   CL_HOME = 0x0800, CL_MINUS = 0x1000, CL_L = 0x2000, CL_DOWN = 0x4000,
                   CL_RIGHT = 0x8000;

struct Channel {
    bool connected = false;
    uint8_t dev_type = 0xFD;
    uint32_t hold = 0;               // core buttons
    bool pos_valid = false;
    float pos_x = 0, pos_y = 0;
    float stick_x = 0, stick_y = 0;  // Nunchuk
    uint32_t cl_hold = 0;            // Classic
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
};

struct ScriptPress { uint32_t ms; uint32_t button; uint32_t hold; };  // hold 0 = AP_SCRIPT_HOLD_MS
// script-only "buttons" that move the Nunchuk stick instead
constexpr uint32_t kStickUp = 1u << 28, kStickDown = 1u << 29, kStickLeft = 1u << 30, kStickRight = 1u << 31;
std::vector<ScriptPress> load_script() {
    std::vector<ScriptPress> out;
    const char* env = std::getenv("AP_INPUT_SCRIPT");
    if (!env) return out;
    static const struct { const char* name; uint32_t bit; } names[] = {
        {"A", B_A}, {"B", B_B}, {"C", B_C}, {"Z", B_Z}, {"1", B_1}, {"2", B_2}, {"PLUS", B_PLUS},
        {"MINUS", B_MINUS}, {"HOME", B_HOME}, {"UP", B_UP}, {"DOWN", B_DOWN}, {"LEFT", B_LEFT},
        {"RIGHT", B_RIGHT},
        // Nunchuk stick pushed fully up/down/left/right (keyboard W/S/A/D)
        {"SUP", kStickUp}, {"SDOWN", kStickDown}, {"SLEFT", kStickLeft}, {"SRIGHT", kStickRight}};
    std::string s(env);
    size_t i = 0;
    while (i < s.size()) {
        size_t comma = s.find(',', i);
        std::string item = s.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
        size_t colon = item.find(':');
        if (colon != std::string::npos) {
            float t = std::strtof(item.c_str(), nullptr);
            std::string b = item.substr(colon + 1);
            // "t:BUTTON/secs" holds the press for secs
            uint32_t hold = 0;
            size_t slash = b.find('/');
            if (slash != std::string::npos) {
                hold = (uint32_t)(std::strtof(b.c_str() + slash + 1, nullptr) * 1000);
                b.resize(slash);
            }
            for (const auto& n : names)
                if (b == n.name) out.push_back({(uint32_t)(t * 1000), n.bit, hold});
        }
        if (comma == std::string::npos) break;
        i = comma + 1;
    }
    return out;
}

std::mutex g_lock;
Channel g_chan[4];

// Recording / replay (NWII_INPUT_RECORD / NWII_INPUT_REPLAY), on the CPU thread only.
struct Recorded { uint64_t tick; int chan; Channel c; uint64_t frame = ~0ull; bool fin = false; };
bool g_replay_final = false;  // (a recording of the final input: the mouse's part already in it)
uint64_t g_reads;                                        // KPADRead calls on channel 0
bool same(const Channel& a, const Channel& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
bool read_line(const char* l, Recorded& r) {
    Channel& c = r.c;
    int con, dev, pv;
    unsigned long long t, fr = ~0ull;
    int fin = 0;
    const int n = std::sscanf(l, "%llu %d %d %d %x %d %f %f %f %f %x %f %f %f %f %f %f %llu %d", &t, &r.chan, &con,
                              &dev, &c.hold, &pv, &c.pos_x, &c.pos_y, &c.stick_x, &c.stick_y, &c.cl_hold, &c.lx,
                              &c.ly, &c.rx, &c.ry, &c.lt, &c.rt, &fr, &fin);
    r.fin = n == 19 && fin == 1;
    if (n < 17 || r.chan < 0 || r.chan > 3)
        return false;
    r.tick = t;
    r.frame = n >= 18 ? fr : ~0ull;
    c.connected = con;
    c.dev_type = (uint8_t)dev;
    c.pos_valid = pv;
    return true;
}
Channel recorded(int chan, Channel live) {
    static const std::vector<Recorded> replay = [] {
        std::vector<Recorded> out;
        const char* p = std::getenv("NWII_INPUT_REPLAY");
        if (FILE* f = p ? std::fopen(p, "r") : nullptr) {
            char line[512];
            Recorded r;
            while (std::fgets(line, sizeof line, f))
                if (line[0] != '#' && read_line(line, r)) out.push_back(r);
            std::fclose(f);
            std::printf("[INPUT] replaying %zu changes from %s\n", out.size(), p);
        }
        return out;
    }();
    static size_t next = 0;
    static Channel state[4];
    static bool have[4], ended;
    static const bool by_frame = std::getenv("NWII_INPUT_BYFRAME") != nullptr;
    Channel c = live;
    if (!replay.empty()) {
        const uint64_t now = by_frame ? nwii_game_frames() : g_reads;
        while (next < replay.size() && (by_frame ? replay[next].frame : replay[next].tick) <= now) {
            state[replay[next].chan] = replay[next].c;
            // (final or not as player 1's latest line is: a test can continue a final recording with
            // lines of its own that go through the mouse's handling)
            if (replay[next].chan == 0) g_replay_final = replay[next].fin;
            have[replay[next].chan] = true;
            ++next;
        }
        if (next == replay.size() && !ended) {
            ended = true;
            std::printf("[INPUT] replay finished at read %llu, frame %llu (t=%.1f s)\n", (unsigned long long)g_reads,
                        (unsigned long long)nwii_game_frames(), SDL_GetTicks() / 1000.0);
        }
        // (the last state stays after the end; NWII_REPLAYTHENLIVE=1: the controls are live again then - tests)
        static const bool then_live = std::getenv("NWII_REPLAYTHENLIVE") != nullptr;
        if (have[chan] && !(ended && then_live)) c = state[chan];
    }
    return c;
}

// NWII_INPUT_RECORD: each read's input as the game gets it - after the race's controls and the
// mouse in menus (ap_menumouse.cpp: its wheel, clicks and camera aim made into buttons and stick)
// - marked final (19th field 1); a replay of such a file gives the game exactly that and leaves
// the mouse's part out (it is in the file already). Older files (raw input) replay as before.
void record_write(int chan, const Channel& c) {
    static FILE* rec = [] {
        const char* p = std::getenv("NWII_INPUT_RECORD");
        FILE* f = p ? std::fopen(p, "w") : nullptr;
        if (f) std::printf("[INPUT] recording to %s\n", p);
        return f;
    }();
    if (!rec || chan < 0 || chan > 3) return;
    static Channel written[4];
    static bool wrote[4];
    if (!wrote[chan] || !same(written[chan], c)) {
        std::fprintf(rec, "%llu %d %d %d %X %d %.3f %.3f %.3f %.3f %X %.3f %.3f %.3f %.3f %.3f %.3f %llu 1\n",
                     (unsigned long long)g_reads, chan, c.connected, c.dev_type, c.hold, c.pos_valid,
                     c.pos_x, c.pos_y, c.stick_x, c.stick_y, c.cl_hold, c.lx, c.ly, c.rx, c.ry, c.lt, c.rt,
                     (unsigned long long)nwii_game_frames());
        std::fflush(rec);
        written[chan] = c;
        wrote[chan] = true;
    }
}

float axis(SDL_GameController* c, SDL_GameControllerAxis a, bool invert = false) {
    float v = SDL_GameControllerGetAxis(c, a) / 32767.0f;
    if (std::fabs(v) < 0.2f) return 0.0f;                // dead zone
    v = std::fmax(-1.0f, std::fmin(1.0f, v));
    return invert ? -v : v;
}

// The camera's mouse aim (ap_menumouse.cpp): while the camera is out the mouse is captured
// (relative mode: the pointer hidden and held, so turning never stops at the window's edge) and its
// moves are passed on in window heights. The game thread asks for it each read (g_cam_want, SDL
// ticks); the main thread captures while asked lately (and the window has focus), lets go after.
std::atomic<uint32_t> g_cam_want{0};
std::atomic<bool> g_cam_captured{false};
std::atomic<float> g_cam_dx{0}, g_cam_dy{0};
// The free camera in play: its button held, with the mouse turning it (captured the same way)
std::atomic<bool> g_playcam_held{false}, g_playcam_mouse{false}, g_playcam_used{false};
std::atomic<uint32_t> g_playcam_pressed{0};  // when its mouse button or key was last pressed or let go (SDL ticks)
std::atomic<float> g_playcam_keys{0};  // the keys that turn it: -1 left, 1 right

class ApKpadSource : public input::IInputSource {
public:
    void update(input::GameCubePadState*, input::WiimoteState*) override {
        Channel ch[4];
        // NWII_TESTPAD=<vendor>:<product> (hex): a controller that isn't there, with that USB id (tests:
        // which buttons are shown for which kind)
        // (NWII_TESTPADOFF=<off s>:<on s>: unplugged at that time and plugged in again)
        static const auto attach = [] {
#if SDL_VERSION_ATLEAST(2, 24, 0)
            unsigned v = 0, p = 0;
            const char* e = std::getenv("NWII_TESTPAD");
            if (!e || std::sscanf(e, "%x:%x", &v, &p) != 2) return;
            SDL_VirtualJoystickDesc d{};
            d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION, d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
            d.naxes = SDL_CONTROLLER_AXIS_MAX, d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
            d.vendor_id = (Uint16)v, d.product_id = (Uint16)p, d.name = "Test controller";
            if (SDL_JoystickAttachVirtualEx(&d) < 0) std::printf("[INPUT] no test controller: %s\n", SDL_GetError());
#endif
        };
        static int test_pad = (attach(), 0);  // (1 unplugged, 2 plugged in again)
#if SDL_VERSION_ATLEAST(2, 24, 0)
        if (static const char* e = std::getenv("NWII_TESTPADOFF"); e && test_pad < 2) {
            static double off = 1e9, on = 1e9;
            static const int n = std::sscanf(e, "%lf:%lf", &off, &on);
            (void)n;
            const double t = SDL_GetTicks() / 1000.0;
            if (test_pad == 0 && t >= off && SDL_JoystickIsVirtual(0)) SDL_JoystickDetachVirtual(0), test_pad = 1;
            if (test_pad == 1 && t >= on) attach(), test_pad = 2;
        }
#endif
        // NWII_TESTPADPRESS="12:start,14.5:a/2": that controller's buttons pressed (SDL's names; for 0.15 s, or
        // as long as given after the slash), at those seconds after the start - through SDL, so the in-game
        // menu gets them too
        static const std::vector<std::array<double, 3>> pad_presses = [] {
            std::vector<std::array<double, 3>> v;
            for (const char* e = std::getenv("NWII_TESTPADPRESS"); e && *e;) {
                double at = 0, len = 0.15;
                char name[32] = {};
                if (std::sscanf(e, "%lf:%31[^/,]/%lf", &at, name, &len) >= 2)
                    if (const auto b = SDL_GameControllerGetButtonFromString(name); b != SDL_CONTROLLER_BUTTON_INVALID)
                        v.push_back({at, at + len, (double)b});
                    // (a stick: "rightx+" / "rightx-", pushed most of the way)
                    else if (const size_t l = std::strlen(name); l > 1 && (name[l - 1] == '+' || name[l - 1] == '-')) {
                        const bool neg = name[l - 1] == '-';
                        name[l - 1] = 0;
                        if (const auto ax = SDL_GameControllerGetAxisFromString(name); ax != SDL_CONTROLLER_AXIS_INVALID)
                            v.push_back({at, at + len, (double)(neg ? 200 + ax : 100 + ax)});
                    }
                e = std::strchr(e, ',');
                if (e) ++e;
            }
            return v;
        }();
#if SDL_VERSION_ATLEAST(2, 24, 0)
        if (!pad_presses.empty())
            if (SDL_Joystick* j = SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(0)); j && SDL_JoystickIsVirtual(0)) {
                const double t = SDL_GetTicks() / 1000.0;
                for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) {
                    bool down = false;
                    for (const auto& p : pad_presses) down |= (int)p[2] == b && t >= p[0] && t < p[1];
                    SDL_JoystickSetVirtualButton(j, b, down ? 1 : 0);
                }
                for (int a = 0; a < 6; ++a) {  // (4, 5: the triggers)
                    int at = 0;
                    for (const auto& p : pad_presses)
                        if (t >= p[0] && t < p[1]) at += (int)p[2] == 100 + a ? 27000 : (int)p[2] == 200 + a ? -27000 : 0;
                    SDL_JoystickSetVirtualAxis(j, a, (Sint16)at);
                }
            }
#endif
        const Uint8* k = SDL_GetKeyboardState(nullptr);
        int mx = 0, my = 0;
        uint32_t mouse = SDL_GetMouseState(&mx, &my);
        SDL_Window* win = SDL_GetMouseFocus();
        int w = 640, h = 480;
        if (win) SDL_GetWindowSize(win, &w, &h);
        // the pointer within the picture, which keeps its shape (4:3, or 16:9 with widescreen) with
        // black bars around it (main.cpp): over a bar, it is off the screen
        float vx = 0, vy = 0, vw = (float)w, vh = (float)h;
        const float aspect = nwii_widescreen() ? 16.f / 9.f : 4.f / 3.f;
        if (w > 0 && h > 0) {
          if ((float)w / h > aspect) vw = h * aspect, vx = (w - vw) / 2;
          else vh = w / aspect, vy = (h - vh) / 2;
        }
        const float px = vw > 0 ? (mx - vx) * 2.0f / vw - 1.0f : 0.0f;
        const float py = vh > 0 ? (my - vy) * 2.0f / vh - 1.0f : 0.0f;
        bool in_window = win && w > 0 && h > 0 && px >= -1.f && px <= 1.f && py >= -1.f && py <= 1.f;
        if (mx != last_mx || my != last_my) { last_move = SDL_GetTicks(); last_mx = mx; last_my = my; }
        {
            // (The free camera in play. A controller's button: held, the stick zooms; tapped - let go soon,
            // nothing moved - it gives the game's camera back. The mouse's or a key: tapped, the mouse turns
            // the camera until it's tapped again (in menus, talks and rooms the pointer is back for the while);
            // held, it does so that long, and the wheel zooms. Keys of their own turn it and give the game's back)
            static uint32_t since = 0;
            static bool by_key = false, locked = false, was_reset = false;
            const bool ready = nwii_playcam_ready() && !ui::OverlayOpen();
            bool held_k = ready && controls::KeyboardHeld("playcam", k, mouse), held = held_k;
            for (int i = 0; i < SDL_NumJoysticks() && ready && !held; ++i)
                if (SDL_IsGameController(i))
                    if (SDL_GameController* c = open_pad(i)) held = controls::ControllerValue(c, "playcam") > 0.5f;
            if (held && !since) since = SDL_GetTicks() | 1u, g_playcam_used = false, by_key = held_k;
            if (!held && since) {
                if (ready && SDL_GetTicks() - since < 300) {
                    // (the mouse may well move a little in a tap)
                    if (by_key) locked = !locked;
                    else if (!g_playcam_used.load()) nwii_playcam_reset();
                }
                since = 0;
            }
            if (static bool was_k = false; was_k != held_k) was_k = held_k, g_playcam_pressed = SDL_GetTicks() | 1u;
            if (!settings::PlayCamera()) locked = false;
            const bool turns = held_k || (locked && ready);
            g_playcam_held = held, g_playcam_mouse = turns;
            const bool reset = ready && controls::KeyboardHeld("playcam_reset", k, mouse);
            if (reset && !was_reset) nwii_playcam_reset();
            was_reset = reset;
            g_playcam_keys = !ready ? 0.f : (controls::KeyboardHeld("playcam_right", k, mouse) ? 1.f : 0.f) -
                                                (controls::KeyboardHeld("playcam_left", k, mouse) ? 1.f : 0.f);
            const uint32_t want = g_cam_want.load();
            const bool cap = (turns || (want && (int32_t)(SDL_GetTicks() - want) < 250)) && win && (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS);
            if (cap != g_cam_captured.load()) {
                SDL_SetRelativeMouseMode(cap ? SDL_TRUE : SDL_FALSE);
                int rx, ry;
                SDL_GetRelativeMouseState(&rx, &ry);  // (what came before doesn't count)
                g_cam_captured = cap;
            } else if (cap && h > 0) {
                int rx = 0, ry = 0;
                SDL_GetRelativeMouseState(&rx, &ry);
                if ((rx || ry) && turns) {
                    nwii_playcam_mouse((float)rx / h, (float)ry / h, 0);
                    g_playcam_used = true;
                } else if (rx || ry) {
                    float v = g_cam_dx.load();
                    while (!g_cam_dx.compare_exchange_weak(v, v + (float)rx / h)) {}
                    v = g_cam_dy.load();
                    while (!g_cam_dy.compare_exchange_weak(v, v + (float)ry / h)) {}
                }
            }
        }
        bool mouse_recent = in_window && SDL_GetTicks() - last_move < 3000;
        // (the buttons are the player's: runtime/controls.h)
        using controls::KeyboardHeld;
        const bool ctrl = KeyboardHeld("rub", k, 0);
        {
            // the camera's viewfinder hidden / shown (renderer_gl.cpp skips the screen's 2D while the
            // camera is out and it's hidden): a press of the player's button for it toggles
            static bool was = false;
            bool now = KeyboardHeld("viewfinder", k, mouse);
            for (int i = 0; i < SDL_NumJoysticks() && !now; ++i)
                if (SDL_IsGameController(i))
                    if (SDL_GameController* c = open_pad(i)) now = controls::ControllerValue(c, "viewfinder") > 0.5f;
            if (now && !was && !nwii_storage_grid()) nwii_viewfinder_toggle();
            was = now;
        }
        {
            static bool was = false;  // (the free camera: the same for its button)
            bool now = KeyboardHeld("freecam", k, mouse);
            for (int i = 0; i < SDL_NumJoysticks() && !now; ++i)
                if (SDL_IsGameController(i))
                    if (SDL_GameController* c = open_pad(i)) now = controls::ControllerValue(c, "freecam") > 0.5f;
            if (now && !was) nwii_freecam_toggle();
            was = now;
        }

        SDL_GameController* pad = nullptr;
        for (int i = 0; i < SDL_NumJoysticks() && !pad; ++i)
            if (SDL_IsGameController(i)) pad = open_pad(i);
        prompts::Update(pad);  // (the button pictures)
        // the quick items (quick_items.h): a button's press, or the D-pad's with theirs held
        uint32_t quick_dpad = 0;  // (the D-pad then isn't the game's)
        {
            static uint32_t was = 0;
            uint32_t now = 0;
            static const std::pair<const char *, uint32_t> dpad[4] = {{"up", CL_UP}, {"right", CL_RIGHT}, {"down", CL_DOWN}, {"left", CL_LEFT}};
            if (settings::QuickItems() && !ui::OverlayOpen()) {
                static const char *const ids[quick::kCount] = {"quick1", "quick2", "quick3", "quick4", "quick5", "quick6"};
                const bool held = pad && quick::Ready() && !nwii_race_active() && controls::ControllerValue(pad, "quick") > 0.5f;
                for (int i = 0; i < quick::kCount; ++i)
                    if (KeyboardHeld(ids[i], k, mouse) || (pad && controls::ControllerValue(pad, ids[i]) > 0.5f)) now |= 1u << i;
                for (int i = 0; i < 4 && held; ++i) {
                    quick_dpad |= dpad[i].second;
                    if (controls::ControllerValue(pad, dpad[i].first) > 0.5f) now |= 1u << i;
                }
            }
            for (int i = 0; i < quick::kCount; ++i)
                if (now & ~was & (1u << i)) quick::Pressed(i);
            was = now;
            quick::SetController(pad != nullptr);
            // (the button let go before the D-pad: that press stays theirs)
            static uint32_t kept = 0;
            uint32_t down = 0;
            for (const auto &[id, bit] : dpad)
                if (pad && controls::ControllerValue(pad, id) > 0.5f) down |= bit;
            kept = (kept | quick_dpad) & down;
            quick_dpad |= kept;
        }

        if (pad) {
            Channel& c = ch[0];
            c.connected = true;
            c.dev_type = 2;
            auto btn = [&](const char *id) { return controls::ControllerValue(pad, id) > 0.5f; };
            static const std::pair<const char *, uint32_t> buttons[] = {
                {"a", CL_A},     {"b", CL_B},       {"x", CL_X},       {"y", CL_Y},   {"plus", CL_PLUS},
                {"minus", CL_MINUS}, {"home", CL_HOME}, {"zl", CL_ZL}, {"zr", CL_ZR}, {"up", CL_UP},
                {"down", CL_DOWN}, {"left", CL_LEFT}, {"right", CL_RIGHT}};
            for (const auto &[id, bit] : buttons)
                if (btn(id)) c.cl_hold |= bit;
            c.cl_hold &= ~quick_dpad;
            c.lt = controls::ControllerValue(pad, "l");  // (a trigger's travel; a button: all or nothing)
            c.rt = controls::ControllerValue(pad, "r");
            if (c.lt > 0.5f) c.cl_hold |= CL_L;
            if (c.rt > 0.5f) c.cl_hold |= CL_R;
            c.lx = axis(pad, SDL_CONTROLLER_AXIS_LEFTX);
            c.ly = axis(pad, SDL_CONTROLLER_AXIS_LEFTY, true);
            c.rx = axis(pad, SDL_CONTROLLER_AXIS_RIGHTX);
            c.ry = axis(pad, SDL_CONTROLLER_AXIS_RIGHTY, true);
            // the mouse rubs as Wii Remote 2 while it's in use
            ch[1].connected = true;
            ch[1].dev_type = 0;
            ch[1].pos_valid = mouse_recent;
            ch[1].pos_x = px;
            ch[1].pos_y = py;
        } else {
            Channel& c = ch[0];
            c.connected = true;
            c.dev_type = 1;
            const uint32_t buttons_m = ctrl ? 0 : mouse;  // (rubbing: the mouse's buttons are the heart's)
            static const std::pair<const char *, uint32_t> buttons[] = {
                {"a", B_A},       {"b", B_B},         {"c", B_C},     {"z", B_Z},       {"one", B_1},
                {"two", B_2},     {"plus", B_PLUS},   {"minus", B_MINUS}, {"home", B_HOME}, {"up", B_UP},
                {"down", B_DOWN}, {"left", B_LEFT},   {"right", B_RIGHT}};
            for (const auto &[id, bit] : buttons)
                if (KeyboardHeld(id, k, buttons_m)) c.hold |= bit;
            c.stick_x = (KeyboardHeld("stick_right", k, buttons_m) ? 1.0f : 0.0f) - (KeyboardHeld("stick_left", k, buttons_m) ? 1.0f : 0.0f);
            c.stick_y = (KeyboardHeld("stick_up", k, buttons_m) ? 1.0f : 0.0f) - (KeyboardHeld("stick_down", k, buttons_m) ? 1.0f : 0.0f);
            if (c.stick_x && c.stick_y) { c.stick_x *= 0.7071f; c.stick_y *= 0.7071f; }
            Channel& p = ctrl ? ch[1] : c;                // Ctrl: the mouse is the 2P heart
            ch[1].connected = true;
            ch[1].dev_type = 0;
            // (the camera turned with the mouse: the pointer stays where it was)
            static float at_x = 0, at_y = 0;
            if (!g_playcam_mouse.load()) at_x = px, at_y = py;
            p.pos_valid = in_window;
            p.pos_x = at_x;
            p.pos_y = at_y;
        }
        {
            // While the mouse is the heart, the heart is its cursor: the desktop's is hidden (it covered the
            // heart; KDE's Shake Cursor effect enlarges it even so), and back as soon as the heart goes (NWII_HEARTCURSOR=1: both shown). With the port's own cursor (the
            // settings) the desktop's is hidden over the whole window and an arrow drawn in it instead
            // (ui/menus.cpp) - not while the camera has the mouse, nor, with a controller, when it's still.
            static const bool both = std::getenv("NWII_HEARTCURSOR") != nullptr;
            const bool heart = !both && in_window && ch[1].pos_valid && nwii_heart_shown();
            const bool own = settings::OwnCursor();
            const bool idle = pad && !ui::OverlayOpen() && SDL_GetTicks() - last_move >= 3000;
            ui::ShowOwnCursor(own && win && !heart && !idle && !g_cam_captured.load());
            const int want = heart || (own && win) ? SDL_DISABLE : SDL_ENABLE;
            if (SDL_ShowCursor(SDL_QUERY) != want) SDL_ShowCursor(want);
        }
        static const std::vector<ScriptPress> script = load_script();
        // With a script, the Remote points at the screen centre the whole run
        // (unless the real mouse is over the window): the game only takes a
        // button once the pointer has been on screen, as with a real Remote.
        // AP_SCRIPT_POINTER="x,y" places it elsewhere (-1..1); "press" shows it
        // only while a scripted button is held.
        static const char* ptr_env = std::getenv("AP_SCRIPT_POINTER");
        static const bool ptr_press = ptr_env && std::string(ptr_env) == "press";
        static const bool ptr_none = ptr_env && std::string(ptr_env) == "none";
        static float ptr_x = 0, ptr_y = 0;
        static bool ptr_parsed = [] {
            if (ptr_env && !ptr_press) std::sscanf(ptr_env, "%f,%f", &ptr_x, &ptr_y);
            return true;
        }();
        (void)ptr_parsed;
        uint32_t now = SDL_GetTicks();
        // AP_SCRIPT_HOLD_MS: how long each scripted press is held (default 200)
        static const uint32_t hold_ms = std::getenv("AP_SCRIPT_HOLD_MS")
                                            ? (uint32_t)std::atoi(std::getenv("AP_SCRIPT_HOLD_MS")) : 200;
        bool scripted_press = false;
        for (const auto& p : script)
            if (now >= p.ms && now < p.ms + (p.hold ? p.hold : hold_ms)) scripted_press = true;
        if (!script.empty() && !ptr_none && ch[0].dev_type == 1 && !ch[0].pos_valid && (!ptr_press || scripted_press)) {
            ch[0].pos_valid = true;
            ch[0].pos_x = ptr_x;
            ch[0].pos_y = ptr_y;
        }
        for (const auto& p : script)
            if (now >= p.ms && now < p.ms + (p.hold ? p.hold : hold_ms)) {
                if (NWII_ENV_FLAG("AP_KPAD_TRACE")) {
                    static uint32_t last_ms = 0;
                    if (last_ms != p.ms) {
                        last_ms = p.ms;
                        std::printf("[AP_KPAD] script press %04X at %u (now %u) dev %d connected %d\n", p.button,
                                    p.ms, now, ch[0].dev_type, ch[0].connected);
                    }
                }
                if (p.button & (kStickUp | kStickDown | kStickLeft | kStickRight)) {
                    ch[0].stick_y = (p.button & kStickUp) ? 1.0f : (p.button & kStickDown) ? -1.0f : ch[0].stick_y;
                    ch[0].stick_x = (p.button & kStickRight) ? 1.0f : (p.button & kStickLeft) ? -1.0f : ch[0].stick_x;
                } else if (ch[0].dev_type == 2) {        // Classic: A/B/+/-/Home/D-pad equivalents
                    uint32_t cl = p.button == B_A ? CL_A : p.button == B_B ? CL_B : p.button == B_PLUS ? CL_PLUS
                                : p.button == B_MINUS ? CL_MINUS : p.button == B_HOME ? CL_HOME
                                : p.button == B_UP ? CL_UP : p.button == B_DOWN ? CL_DOWN
                                : p.button == B_LEFT ? CL_LEFT : p.button == B_RIGHT ? CL_RIGHT : 0;
                    ch[0].cl_hold |= cl;
                } else {
                    ch[0].hold |= p.button;
                }
            }
        std::lock_guard<std::mutex> g(g_lock);
        std::memcpy(g_chan, ch, sizeof ch);
    }

private:
    // Kept by SDL's id for the connection, not by place in its list: a controller that went away and came
    // back (asleep, out of reach, Steam changing its own) is a new one in the same place, and the old one
    // never reports a press again - nor do the keyboard and mouse get a turn while a controller is there.
    SDL_GameController* open_pad(int i) {
        const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        for (size_t n = 0; n < pads.size();) {
            if (SDL_GameControllerGetAttached(pads[n].second)) {
                if (pads[n].first == id) return pads[n].second;
                ++n;
            } else {
                SDL_GameControllerClose(pads[n].second);
                pads.erase(pads.begin() + n);
            }
        }
        SDL_GameController* c = id >= 0 ? SDL_GameControllerOpen(i) : nullptr;
        if (c) {
            pads.push_back({id, c});
            const char* name = SDL_GameControllerName(c);
            std::printf("[INPUT] controller connected: %s\n", name ? name : "(no name)");
        }
        return c;
    }
    std::vector<std::pair<SDL_JoystickID, SDL_GameController*>> pads;
    int last_mx = -1, last_my = -1;
    uint32_t last_move = 0;
};

void wf(CPUContext& ctx, uint32_t a, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    ctx.mmu.write32(a, bits);
}

}  // namespace

namespace nwii::runtime::input {
std::unique_ptr<IInputSource> make_ap_kpad_source() { return std::make_unique<ApKpadSource>(); }
}

// KPADSetConnectCallback(chan, cb) (main.dol 0x802ED4A0, [hle_hooks] "802ED4A0" =
// "AP_KPADSetConnectCallback"). The game registers FUN_8004C860 for each channel at init and marks
// every channel "disconnected" (DAT_804D86B0..) until that callback reports it connected; with no
// call it shows "Communications with the Wii Remote have been interrupted." at the title screen.
// AP_KPADRead calls the callback (chan, 0 = connected / -1 = disconnected) whenever a channel's
// connection changes.
static uint32_t g_connect_cb[4];
static int g_reported[4] = {-2, -2, -2, -2};             // last state given to the callback

// The animal race (a minigame) is played with the Wii Remote on its side - shaken to run, tilted to
// steer, 2 to boost - or a Classic Controller: a and b in turn to run, the D-pad to steer, R to
// boost. Keys and mouse can't shake or tilt, so in a race (its display drawn: ap_menumouse.cpp)
// they are a Classic Controller: A and B (by default Space / E / the left button and Q / the right
// button) in turn run, the arrows (or the stick's keys) steer, 2 or the middle button boosts.
bool nwii_race_active();  // ap_menumouse.cpp
Channel race_controls(Channel c) {
    if (!c.connected || c.dev_type != 1 || !nwii_race_active()) return c;
    static const bool off = std::getenv("NWII_RACEREMOTE") != nullptr;  // (the Remote as it is)
    if (off) return c;
    uint32_t cl = 0;
    static const std::pair<uint32_t, uint32_t> map[] = {
        {B_A, CL_A},   {B_B, CL_B},       {B_2, CL_R},          {B_1, CL_ZR},       {B_PLUS, CL_PLUS},
        {B_MINUS, CL_MINUS}, {B_HOME, CL_HOME}, {B_UP, CL_UP}, {B_DOWN, CL_DOWN}, {B_LEFT, CL_LEFT},
        {B_RIGHT, CL_RIGHT}};
    for (const auto &[b, k] : map)
        if (c.hold & b) cl |= k;
    if (c.stick_y > 0.5f) cl |= CL_UP;
    if (c.stick_y < -0.5f) cl |= CL_DOWN;
    if (c.stick_x > 0.5f) cl |= CL_RIGHT;
    if (c.stick_x < -0.5f) cl |= CL_LEFT;
    if (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(SDL_BUTTON_MIDDLE)) cl |= CL_R;
    c.dev_type = 2, c.cl_hold = cl, c.hold = 0;
    c.lx = c.stick_x, c.ly = c.stick_y, c.rx = c.ry = 0, c.lt = 0, c.rt = (cl & CL_R) ? 1.f : 0.f;
    return c;
}

extern "C" void AP_KPADSetConnectCallback(CPUContext& ctx) {
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t old = 0;
    if (chan >= 0 && chan < 4) {
        old = g_connect_cb[chan];
        g_connect_cb[chan] = ctx.gpr[4];
        if (NWII_ENV_FLAG("AP_KPAD_DEBUG"))
            printf("[AP_KPAD] KPADSetConnectCallback(%d, %08X)\n", chan, ctx.gpr[4]);
        g_reported[chan] = -2;                            // report the current state again
    }
    ctx.gpr[3] = old;
}

static void report_connection(CPUContext& ctx, int chan, bool connected) {
    int state = connected ? 0 : -1;
    if (g_reported[chan] == state || !g_connect_cb[chan]) return;
    g_reported[chan] = state;
    if (NWII_ENV_FLAG("AP_KPAD_DEBUG"))
        printf("[AP_KPAD] connect callback %08X(chan %d, %d)\n", g_connect_cb[chan], chan, state);
    ctx.queue_callback(g_connect_cb[chan], (uint32_t)chan, (uint32_t)state);
}

extern "C" void AP_KPADRead(CPUContext& ctx) {
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t buf = ctx.gpr[4];
    uint32_t count = ctx.gpr[5];
    static uint32_t prev[4], prev_cl[4];
    if (chan < 0 || chan > 3 || buf == 0 || count == 0) { ctx.gpr[3] = 0; return; }
    // NWII_GAMERATE=60 (experiment): the engine's frame rate setting (r13-0x6F64, set to 30 by
    // FUN_800550CC via FUN_80300524); the frame swap FUN_8030052C waits two retraces only at 30
    static const int rate = [] { const char *v = std::getenv("NWII_GAMERATE"); return v ? std::atoi(v) : 0; }();
    if (rate) ctx.mmu.write32(ctx.gpr[13] - 28516, (uint32_t)rate);
    Channel c;
    {
        std::lock_guard<std::mutex> g(g_lock);
        c = g_chan[chan];
    }
    if (chan == 0) s_reads_seen.store(++g_reads, std::memory_order_relaxed);
    const Channel live = c;
    c = recorded(chan, c);
    if (chan == 0) CameraEveryRead(ctx);
    if (!g_replay_final) {  // (a final recording has these in it)
      if (chan == 0) c = race_controls(c);
      if (chan == 0 && c.connected && c.dev_type == 2) CameraClassic(ctx, c.cl_hold, c.rx, c.ry);
      if (chan == 0 && c.connected && c.dev_type == 1)  // (0x8050C2D0: the field's open screen, ap_menumouse.cpp)
        MenuMouse(ctx, (int32_t)ctx.mmu.read32(0x8050C2D0), c.pos_valid, c.pos_x, c.pos_y, c.hold, c.stick_x, c.stick_y);
    }
    if (chan == 0 && nwii_press_back > 0) {  // (the rucksack closed for the player: B)
        --nwii_press_back;
        if (c.dev_type == 2) c.cl_hold |= CL_B;
        else c.hold |= B_B;
    }
    if (chan == 0) {  // (NWII_QUICKTEST=<read>:<1-6>,...: that quick item's button, at that read - tests)
        static const std::vector<std::pair<uint64_t, int>> presses = [] {
            std::vector<std::pair<uint64_t, int>> v;
            for (const char *e = std::getenv("NWII_QUICKTEST"); e && *e;) {
                unsigned long long r = 0;
                int n = 0;
                if (std::sscanf(e, "%llu:%d", &r, &n) == 2) v.push_back({r, n - 1});
                e = std::strchr(e, ',');
                if (e) ++e;
            }
            return v;
        }();
        for (const auto &[r, n] : presses)
            if (r == g_reads) quick::Pressed(n);
    }
    record_write(chan, c);
    if (chan == 0) nwii_dpad_down = (c.hold & 0x0004u) || (c.dev_type == 2 && (c.cl_hold & CL_DOWN));
    if (chan == 0) {  // the free camera in play: the controller's right stick
        // (NWII_PLAYCAMLIVE=1: the controller there - NWII_TESTPAD - over a replayed route)
        static const bool over = std::getenv("NWII_PLAYCAMLIVE") != nullptr;
        const Channel &from = over ? live : c;
        if (from.connected && from.dev_type == 2 && nwii_playcam_ready()) {
            const bool zoom = g_playcam_held.load();
            if (zoom && from.ry) g_playcam_used = true;
            nwii_playcam_stick(zoom ? 0.f : std::clamp(from.rx + g_playcam_keys.load(), -1.f, 1.f), zoom ? 0.f : from.ry, zoom ? from.ry : 0.f);
            c.rx = c.ry = 0;
        } else {
            nwii_playcam_stick(g_playcam_keys.load(), 0, 0);
        }
    }
    if (std::getenv("AP_KPAD_DEBUG")) {                  // first call per channel, then each new press
        static bool seen[4];
        static uint32_t last[4];
        if (!seen[chan] || (c.hold | c.cl_hold) != last[chan])
            printf("[AP_KPAD] chan %d dev %d hold %08X cl %08X pos %d (%.2f, %.2f) buf %08X\n", chan,
                   c.dev_type, c.hold, c.cl_hold, c.pos_valid, c.pos_x, c.pos_y, buf);
        seen[chan] = true;
        last[chan] = c.hold | c.cl_hold;
    }
    report_connection(ctx, chan, c.connected);
    for (uint32_t i = 0; i < 0xB0; i += 4) ctx.mmu.write32(buf + i, 0);
    if (!c.connected) {
        ctx.mmu.write8(buf + 0x5C, 0xFD);                // WPAD_DEV_NOT_FOUND
        ctx.mmu.write8(buf + 0x5D, (uint8_t)-1);         // WPAD_ERR_NO_CONTROLLER
        prev[chan] = prev_cl[chan] = 0;
        ctx.gpr[3] = 0;
        return;
    }
    // AP_KPAD_TRACE=1: every read that reports a new press, and the read rate
    if (NWII_ENV_FLAG("AP_KPAD_TRACE")) {
        static int calls = 0;
        static uint32_t t0 = SDL_GetTicks();
        ++calls;
        if (SDL_GetTicks() - t0 >= 5000) {
            std::printf("[AP_KPAD] %d reads in 5 s\n", calls);
            calls = 0;
            t0 = SDL_GetTicks();
        }
        if (c.hold & ~prev[chan])
            std::printf("[AP_KPAD] t=%u chan %d trigger %08X count %u lr %08X pos %d\n", SDL_GetTicks(), chan,
                        c.hold & ~prev[chan], count, ctx.lr, c.pos_valid);
    }
    ctx.mmu.write32(buf + 0x00, c.hold);
    ctx.mmu.write32(buf + 0x04, c.hold & ~prev[chan]);
    ctx.mmu.write32(buf + 0x08, ~c.hold & prev[chan]);
    prev[chan] = c.hold;
    wf(ctx, buf + 0x10, -1.0f);                          // acc: Remote held level, pointing at the screen
    wf(ctx, buf + 0x18, 1.0f);                           // acc_value
    float pos_x = c.pos_x, pos_y = c.pos_y;
    // The hearts (chan 1-3): the game makes a Remote's pointer into a place on its 640 x 480 screen with
    // 0x8004C760 - 320 + x * 261.55, 240 + y * 288, a Remote's reach and its sensor bar's shape. The mouse
    // is a place in the window, which shows the picture's 448 lines: turned round here, so the heart is
    // right under it (it moved 0.82 of the mouse's way sideways, 1.2 down). NWII_HEARTFIX=0: as before.
    static const bool heart_fix = [] { const char* e = std::getenv("NWII_HEARTFIX"); return !e || std::atoi(e) != 0; }();
    if (chan > 0 && heart_fix) {
        pos_x = pos_x * 320.f / 261.55f;
        pos_y = ((pos_y + 1.f) * 0.5f * (float)nwii_picture_lines() - 240.f) / 288.f;
    }
    wf(ctx, buf + 0x20, pos_x);
    wf(ctx, buf + 0x24, pos_y);
    wf(ctx, buf + 0x34, 1.0f);                           // horizon (1, 0): not rolled
    wf(ctx, buf + 0x48, 1.0f);                           // dist
    ctx.mmu.write8(buf + 0x5C, c.dev_type);
    ctx.mmu.write8(buf + 0x5D, 0);                       // WPAD_ERR_NONE
    ctx.mmu.write8(buf + 0x5E, c.pos_valid ? 2 : 0);     // dpd_valid_fg: both IR points seen
    if (c.dev_type == 1) {
        wf(ctx, buf + 0x60, c.stick_x);
        wf(ctx, buf + 0x64, c.stick_y);
    } else if (c.dev_type == 2) {
        ctx.mmu.write32(buf + 0x60, c.cl_hold);
        ctx.mmu.write32(buf + 0x64, c.cl_hold & ~prev_cl[chan]);
        ctx.mmu.write32(buf + 0x68, ~c.cl_hold & prev_cl[chan]);
        prev_cl[chan] = c.cl_hold;
        wf(ctx, buf + 0x6C, c.lx);
        wf(ctx, buf + 0x70, c.ly);
        wf(ctx, buf + 0x74, c.rx);
        wf(ctx, buf + 0x78, c.ry);
        wf(ctx, buf + 0x7C, c.lt);
        wf(ctx, buf + 0x80, c.rt);
    }
    ctx.gpr[3] = 1;
}

// WPADProbe(chan, u32* type) (main.dol 0x802AA900, [hle_hooks] "802AA900" = "AP_WPADProbe"): the
// game's controller check (FUN_8004A9B0) treats a channel as unplugged when this returns -1, and then
// ignores everything KPADRead reports. 0 = connected, *type = 0 Remote, 1 Nunchuk, 2 Classic.
extern "C" void AP_WPADProbe(CPUContext& ctx) {
    int32_t chan = (int32_t)ctx.gpr[3];
    uint32_t type_ptr = ctx.gpr[4];
    Channel c;
    if (chan >= 0 && chan < 4) {
        std::lock_guard<std::mutex> g(g_lock);
        c = g_chan[chan];
        c = recorded(chan, c);
    }
    if (chan == 0 && !g_replay_final) c = race_controls(c);
    if (!c.connected) {
        ctx.gpr[3] = (uint32_t)-1;                       // WPAD_ERR_NO_CONTROLLER
        return;
    }
    if (type_ptr) ctx.mmu.write32(type_ptr, c.dev_type);
    ctx.gpr[3] = 0;
}

// Wii Remote speaker (NW4R snd RemoteSpeaker; one 0xA8-byte object per remote, channel at +0x34).
// Setup(speaker, callback) (main.dol 0x80389D60) and Shutdown(speaker, callback) (0x80389E20) start
// Bluetooth speaker commands and call callback(chan, result) when they finish. The game's connect
// callback (FUN_8004C860) runs Setup on connect and only clears its "disconnected" flag in Setup's
// completion callback, so with no real speaker it never cleared. These stand-ins leave the speaker
// off (+0x00 = 0, state +0x0C = 0) and report completion at once; Wii Remote speaker sounds are
// silent until they're routed to host audio.
static void speaker_done(CPUContext& ctx, bool on) {
    uint32_t spk = ctx.gpr[3], cb = ctx.gpr[4];
    uint32_t chan = ctx.mmu.read32(spk + 0x34);
    ctx.mmu.write8(spk + 0x00, 0);
    ctx.mmu.write32(spk + 0x0C, 0);
    ctx.mmu.write32(spk + 0x38, 0);
    if (NWII_ENV_FLAG("AP_KPAD_DEBUG"))
        printf("[AP_KPAD] remote speaker %s chan %u -> callback %08X\n", on ? "setup" : "shutdown", chan, cb);
    if (cb) ctx.queue_callback(cb, chan, 0);
    ctx.gpr[3] = 1;
}
extern "C" void AP_RemoteSpeakerSetup(CPUContext& ctx) { speaker_done(ctx, true); }
extern "C" void AP_RemoteSpeakerShutdown(CPUContext& ctx) { speaker_done(ctx, false); }

// DCFlushRange(addr, len) (main.dol 0x80252FF0): writes the data cache back to memory. The host has no
// separate GPU-visible memory to flush to, so it's a no-op; it also logs any request over 16 MB
// (a bad length makes the original loop spin for minutes).
// NWII_DCLOG=<s>: from s seconds after start, log the first 3000 flushes (all three
// hooked flush functions) with the caller, to see which buffers the game flushes.
static void dc_log(const char* fn, CPUContext& ctx) {
    static const char* env = std::getenv("NWII_DCLOG");
    if (!env) return;
    static const double from = std::atof(env);
    static const auto t0 = std::chrono::steady_clock::now();
    static int n = 0;
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (t >= from && n++ < 3000)
    {
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i + 4 <= ctx.gpr[4] && i < 0x20000; i += 4) h = (h ^ ctx.mmu.read32(ctx.gpr[3] + i)) * 16777619u;
        printf("[DC] t=%.3f %s %08X len=%X lr=%08X hash=%08X\n", t, fn, ctx.gpr[3], ctx.gpr[4], ctx.lr, h);
    }
}
// Flushes also hand the GPU a copy of the range at this point in the command
// stream (GX_FlushSnapshot); an invalidate makes it read RAM again.
extern "C" void AP_DCStoreRange(CPUContext& ctx) {
    dc_log("store", ctx);
    nwii::runtime::GX_FlushSnapshot(ctx.gpr[3], ctx.gpr[4], false);
}
extern "C" void AP_DCFlushRangeNoSync(CPUContext& ctx) {
    dc_log("flushns", ctx);
    nwii::runtime::GX_FlushSnapshot(ctx.gpr[3], ctx.gpr[4], false);
}
extern "C" void AP_DCInvalidateRange(CPUContext& ctx) {
    dc_log("inval", ctx);
    nwii::runtime::GX_FlushSnapshot(ctx.gpr[3], ctx.gpr[4], true);
}
extern "C" void AP_DCFlushRange(CPUContext& ctx) {
    dc_log("flush", ctx);
    nwii::runtime::GX_FlushSnapshot(ctx.gpr[3], ctx.gpr[4], false);
    uint32_t addr = ctx.gpr[3], len = ctx.gpr[4];
    if (len > (16u << 20)) {
        static int warned = 0;
        if (warned++ < 20)
            printf("[AP] DCFlushRange(%08X, %08X) from lr %08X\n", addr, len, ctx.lr);
    }
}

// For the camera's mouse aim (ap_menumouse.cpp, game thread): asks for the mouse to be captured;
// true while it is, with its moves since the last call (window heights, y down)
bool nwii_cam_mouse(float *dx, float *dy) {
    g_cam_want = SDL_GetTicks() | 1u;
    *dx = g_cam_dx.exchange(0.f), *dy = g_cam_dy.exchange(0.f);
    return g_cam_captured.load();
}

// The mouse wheel (main thread): true when the free camera in play takes it
bool nwii_playcam_wheel(int notches) {
    // (while the mouse has the camera the wheel only zooms; else it only picks tools. Nothing for a moment after
    // its button - the wheel itself, mostly - went down or up: it turns a little as it's pressed)
    if (const uint32_t at = g_playcam_pressed.load(); at && SDL_GetTicks() - at < 300) return true;
    if (!g_playcam_mouse.load()) return false;
    nwii_playcam_mouse(0, 0, (float)notches);
    g_playcam_used = true;
    return true;
}

// 0x80286620 (srand: r3 the seed), pre-hook. The game seeds rand() from the clock (OSGetTime's low
// word at 0x8006EFF0, OSGetTick at 0x8006F018), so pets, villagers and weather choices differed
// on every replay of a route. NWII_FIXEDSEED=<n> fixes it (each call n, n+1...). Not on by
// default for replays: loading still takes a different number of frames each run (file reads
// finish in real time), so it doesn't make a replay repeat on its own, and the test suite's
// pictures were taken with the clock's seeds.
extern "C" void AP_SRand(nwii::runtime::CPUContext &ctx) {
    static const char *fixed = std::getenv("NWII_FIXEDSEED");
    if (!fixed) return;
    static uint32_t n = 0;
    const uint32_t seed = (uint32_t)std::strtoul(fixed, nullptr, 0) + n++;
    if (n <= 8) std::printf("[INPUT] srand(%08x) from %08x: fixed to %08x\n", ctx.gpr[3], ctx.lr, seed);
    ctx.gpr[3] = seed;
}

// 0x8025BB50 (OSGetTime) and 0x8025BB70 (OSGetTick), pre-hooks. NWII_FRAMECLOCK=1 (replays): the
// game's own calls (from below the SDK, 0x80250000) see a clock that moves exactly 1/30 s a game
// tick, so a busy machine's slow ticks don't change what the game does with the time (a replay
// walked further, missed the shipping bin); the SDK's (alarms, sound, discs) keep the real one.
// Within a tick the clock runs as real time up to the next tick's start; while ticks stop (loading)
// it runs free after 0.2 s.
extern "C" void AP_OSClock(nwii::runtime::CPUContext &ctx) {
    static const bool on = std::getenv("NWII_FRAMECLOCK") != nullptr;
    if (!on || ctx.lr >= 0x80250000u) return;
    const uint64_t real = ctx.read_timebase(), period = ctx.tb_freq / 30;
    static uint64_t frame = ~0ull, start = 0, real_start = 0, last = 0;
    const uint64_t f = nwii_game_frames();
    if (f != frame) {
        const bool first = frame == ~0ull;
        const uint64_t ran = real - real_start;
        // (after a free run - loading - the tick starts where the clock got to)
        start = first ? real : ran > period * 6 ? std::max(last, start + period) : start + period * (f - frame);
        if (start < last) start = last;
        frame = f, real_start = real;
    }
    const uint64_t ran = real - real_start;
    uint64_t v = ran > period * 6 ? start + ran : start + std::min(ran, period - 1);
    if (v < last) v = last;
    last = v;
    if (ctx.pc == 0x8025BB50u) ctx.gpr[3] = (uint32_t)(v >> 32), ctx.gpr[4] = (uint32_t)v;
    else ctx.gpr[3] = (uint32_t)v;
    ctx.pc = ctx.lr;
}
