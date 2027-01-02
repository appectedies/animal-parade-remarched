// The free camera in play (local addition for Harvest Moon: Animal Parade, RBIEE9; a setting, off by
// default): outdoors the player turns the camera around the character, tilts it and moves it nearer or
// farther. The camera tool's own free camera is another thing (ap_menumouse.cpp).
//
// The game's camera: 0x80238714 (f1 the tick's seconds) places it once a tick, by the mode in its state
// at 0x80605DF8 (+20; +36 = 1 while it runs): 5 to 8 follow the character, standing off by the map's
// own zones (7 in the passes between two maps); the rest are events, talks, photos and rooms, which are left
// alone. The camera is a node of the scene ([0x80501E40 + 56]: +8 its place, +0x14 its tilt, +0x18 its turn, radians). Its back, away
// from what it looks at, is (-sin turn cos tilt, sin tilt, cos turn cos tilt).
// Once the game has placed it, it is put on a ball around the character instead: culling and drawing go
// by the node, and so does walking (the stick's direction is taken from the camera's turn). Next tick the
// game places it afresh, from its own state: letting go gives the game's camera back.
//
// Walls: the game's own line test (0x80040DF4: r3 from, r4 to, r5 a mask; the place hit at 0x80041FD0),
// from the character to the camera; the camera stays on the near side, and rises where that is close.
//
// Input (ap_kpad.cpp): a controller's right stick; the mouse while the "playcam" button is held, its wheel
// nearer / farther. The button held with the right stick up / down: nearer / farther. The button
// tapped: the game's camera again.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include "runtime/cpu_context.h"
#include "runtime/user_settings.h"

using nwii::runtime::CPUContext;
namespace settings = nwii::runtime::settings;

void nwii_native_hook(uint32_t addr, bool (*fn)(CPUContext &));               // core/script.cpp
bool nwii_call_game(CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t r4);  // hle/ap_menumouse.cpp
bool nwii_call_game_r3(CPUContext &ctx, uint32_t fn, uint32_t r3, uint32_t *result);  // hle/ap_menumouse.cpp
bool nwii_line_test(CPUContext &ctx, uint32_t from, uint32_t to, uint32_t mask);  // hle/ap_menumouse.cpp
int32_t nwii_world_var(int n);                                                // core/script.cpp
uint64_t nwii_game_frames();

namespace {
constexpr uint32_t kState = 0x80605DF8u;                       // the game's camera
constexpr float kBehind = 16;                                  // how far behind a wall is looked for its other side
constexpr uint32_t kHit = 0x804D71DCu;                         // the line tests' state (+12..+84 the last hit)
constexpr float kPi = 3.14159265f;
constexpr uint32_t kArea = 0x80605F20;  // (the area now)
constexpr float kTiltMin = -0.05f, kTiltMax = 1.25f;           // (level with the character ... nearly from above)
constexpr float kDistMin = 3.f, kDistMax = 16.f;
constexpr float kGap = 0.4f;                                   // kept from a wall
constexpr float kHead = 1.3f;                                  // the point looked at, over the character's feet

// what the player asks for (set by the reads, taken by the camera's step)
std::atomic<float> g_turn{0}, g_tilt{0}, g_zoom{0};            // the stick's: held, -1..1
std::atomic<float> g_mouse_x{0}, g_mouse_y{0}, g_wheel{0};     // the mouse's: moved since, window heights / notches
std::atomic<bool> g_reset{false};
std::atomic<uint64_t> g_frame{0};                              // the last frame the camera could be the player's

bool s_on = false;                                             // the player has the camera
float s_yaw, s_pitch, s_dist, s_focus[3];                      // (the focus from the character's place)
float s_mix = 0;                                               // 0 the game's camera, 1 the player's
float s_shade_turn = 0, s_shade_tilt = 0;                      // how far the view is from the game's (ShadeView)

float s_lift = 0;                                              // raised over the character by a wall
bool s_away = false;                                           // been indoors since
int s_thick = 0;                                               // (for the log: the land's walls stop it now)
float s_idle = 0;                                              // seconds since the player last moved it
float s_was[2], s_vel[2];                                      // the character's place (x, z) last tick, and speed
float s_high = 0;                                              // its height, smoothed (steps)
float s_over = 0;                                              // raised over rising ground
float s_way[2], s_go = 0;                                      // the way walked, taken slowly; whether it may turn (0 .. 1)
float s_side = 0, s_away_rate = 0, s_kept = 0;                 // from a wall: to which side, how fast, kept how long yet
float s_swing_to = 0;
float s_swing = 0;                                             // how fast the camera turns by itself
float s_wall = kDistMax;                                       // how far out the walls let it be

float F(CPUContext &ctx, uint32_t a) {
  const uint32_t w = ctx.mmu.read32(a);
  float v;
  std::memcpy(&v, &w, 4);
  return v;
}
void SetF(CPUContext &ctx, uint32_t a, float v) {
  uint32_t w;
  std::memcpy(&w, &v, 4);
  ctx.mmu.write32(a, w);
}
bool Mem2(uint32_t a) { return a >= 0x90000000u && a < 0x94000000u; }
float Wrap(float a) { return std::remainder(a, 2 * kPi); }
void Back(float yaw, float pitch, float *b) {
  b[0] = -std::sin(yaw) * std::cos(pitch), b[1] = std::sin(pitch), b[2] = std::cos(yaw) * std::cos(pitch);
}

// How far along from -> to (length len) the way is free
float Free(CPUContext &ctx, const float *from, const float *to, float len, uint32_t mask = 3) {
  // (the points on the game's stack, below its frames and over those of the call, which starts 0x400 down)
  const uint32_t a = (ctx.gpr[1] - 0x100) & ~15u, b = a + 16;
  uint32_t kept[8], hit[20];
  for (int i = 0; i < 8; ++i) kept[i] = ctx.mmu.read32(a + 4 * i);
  for (int i = 0; i < 20; ++i) hit[i] = ctx.mmu.read32(kHit + 4 + 4 * i);
  for (int i = 0; i < 3; ++i) SetF(ctx, a + 4 * i, from[i]), SetF(ctx, b + 4 * i, to[i]);
  float d = len;
  // (NWII_PLAYCAMWALLS: what stops the camera: 1 low things, 2 the land - ground, walls - and buildings, 3 both, 0 nothing)
  static const uint32_t solid = [] { const char *e = std::getenv("NWII_PLAYCAMWALLS"); return e ? (uint32_t)std::atoi(e) : 3u; }();
  if ((solid & mask) && nwii_line_test(ctx, a, b, solid & mask)  /* (2 the land and buildings; 4 is the characters) */) {
    // (0x80041FD0 copies the hit: kHit + 12)
    float s = 0;
    for (int i = 0; i < 3; ++i) {
      const float e = F(ctx, kHit + 12 + 4 * i) - from[i];
      s += e * e;
    }
    d = std::min(len, std::sqrt(s));
  }
  for (int i = 0; i < 20; ++i) ctx.mmu.write32(kHit + 4 + 4 * i, hit[i]);
  for (int i = 0; i < 8; ++i) ctx.mmu.write32(a + 4 * i, kept[i]);
  return d;
}

// The land's own walls - cliffs, banks, the fences round the edge - let the camera through: they are drawn
// from the front only, so from behind it looks right through them (stopping there, it was in the character's
// hair in every pass). Buildings stop it; the towns' are part of the land, so Step asks first whether
// something behind the wall faces the camera (the line test, like the drawing, only meets front sides). Each is one of the solid things' list (kHit + 4 how many, + 8 where;
// 164 bytes each: +4 its kind, +20 / +36 / +52 its place, +84 in use): a map's walls are at the map's place in
// the world (its record, 0x8014FE3C, +96), a building at its own. Theirs is kind 0 while this lives.
struct LandAway {
  CPUContext &ctx;
  uint32_t at[8], n = 0;
  LandAway(CPUContext &c, bool on) : ctx(c) {
    if (!on) return;
    static uint32_t maps[4];
    static float place[4][3];
    static int places = 0;
    uint32_t now[4];
    for (int i = 0; i < 4; ++i) {  // (the maps loaded: 0x80605F18, 2424 bytes each: +16 which, +20 2 when it's there)
      const uint32_t slot = 0x80605F18u + 2424 * i;
      now[i] = ctx.mmu.read32(slot + 20) == 2 ? ctx.mmu.read32(slot + 16) : ~0u;
    }
    if (std::memcmp(now, maps, sizeof maps) != 0 || !places) {
      std::memcpy(maps, now, sizeof maps), places = 0;
      for (uint32_t m : maps) {
        uint32_t rec = 0;
        if (m >= 16 || !nwii_call_game_r3(ctx, 0x8014FE3Cu, m, &rec) || rec < 0x80000000u) continue;
        for (int k = 0; k < 3; ++k) place[places][k] = F(ctx, rec + 96 + 4 * k);
        ++places;
      }
    }
    const uint32_t things = std::min(ctx.mmu.read32(kHit + 4), 512u), first = ctx.mmu.read32(kHit + 8);
    if (first < 0x80000000u) return;
    for (uint32_t i = 0; i < things && n < 8; ++i) {
      const uint32_t e = first + 164 * i;
      if (ctx.mmu.read32(e + 4) != 2 || !ctx.mmu.read32(e + 84)) continue;
      const float x = F(ctx, e + 20), y = F(ctx, e + 36), z = F(ctx, e + 52);
      for (int p = 0; p < places; ++p)
        if (x == place[p][0] && y == place[p][1] && z == place[p][2]) {
          ctx.mmu.write32(e + 4, 0), at[n++] = e + 4;
          break;
        }
    }
  }
  ~LandAway() {
    while (n) ctx.mmu.write32(at[--n], 2);
  }
  LandAway(const LandAway &) = delete;
};

void Step(CPUContext &ctx, uint32_t cam, uint32_t player, float dt) {
  float eye[3], at[3];
  for (int i = 0; i < 3; ++i) eye[i] = F(ctx, cam + 8 + 4 * i), at[i] = F(ctx, player + 8 + 4 * i);
  const float pitch0 = F(ctx, cam + 0x14), yaw0 = F(ctx, cam + 0x18);

  // (tests: NWII_PLAYCAMTEST=turn,tilt,distance[,frame]: held there, from that game frame)
  static const char *held = std::getenv("NWII_PLAYCAMTEST");
  // (a fifth number, 1: only started there)
  static const bool start_only = [] { int o = 0; if (held) std::sscanf(held, "%*f,%*f,%*f,%*d,%d", &o); return o != 0; }();
  static bool started = false;
  static const long long held_from = [] { long long f = 0; if (held) std::sscanf(held, "%*f,%*f,%*f,%lld", &f); return f; }();
  const char *test = held && !(start_only && started) && (long long)nwii_game_frames() >= held_from ? held : nullptr;
  float turn = g_turn.load(), tilt = g_tilt.load(), zoom = g_zoom.load();
  const float mx = g_mouse_x.exchange(0.f), my = g_mouse_y.exchange(0.f), wheel = g_wheel.exchange(0.f);
  if (g_reset.exchange(false)) s_on = false;
  else if (!s_on && (test || turn || tilt || zoom || mx || my || wheel)) {
    // from where the game has it: the same view, to be moved on from
    s_on = true;
    if (s_mix <= 0) {
      float b[3], along = 0;
      Back(yaw0, pitch0, b);
      for (int i = 0; i < 3; ++i) along += (eye[i] - at[i] - (i == 1 ? kHead : 0)) * b[i];
      s_dist = std::clamp(along, kDistMin, kDistMax), s_yaw = yaw0, s_pitch = pitch0, s_wall = s_dist, s_lift = 0;
      for (int i = 0; i < 3; ++i) s_focus[i] = eye[i] - at[i] - s_dist * b[i];
    }
    s_mix = 1;
  }
  // the character's speed, and its height taken up gently: on steps it goes up and down in jerks
  const bool jumped = std::hypot(at[0] - s_was[0], at[2] - s_was[1]) > 3 || std::fabs(at[1] - s_high) > 3;
  for (int i = 0; i < 2; ++i) {
    const float v = jumped || dt <= 0 ? 0 : (at[2 * i] - s_was[i]) / dt;
    s_vel[i] += (v - s_vel[i]) * (1 - std::exp(-dt * 6)), s_was[i] = at[2 * i];
  }
  s_high = jumped ? at[1] : s_high + (at[1] - s_high) * (1 - std::exp(-dt * 5));
  s_idle = test || turn || tilt || zoom || mx || my || wheel ? 0 : s_idle + dt;
  s_mix = std::clamp(s_mix + (s_on ? dt : -dt) / 0.4f, 0.f, 1.f);
  if (s_mix <= 0) return;

  if (s_on) {
    const settings::User &u = settings::Get();
    const float speed = u.play_camera_speed / 100.f, sx = u.play_camera_flip_x ? -1.f : 1.f, sy = u.play_camera_flip_y ? -1.f : 1.f;
    // (right looks to the right, up looks up - from lower down)
    s_yaw = Wrap(s_yaw + sx * speed * (turn * 2.6f * dt + mx * 3.2f));
    s_pitch = std::clamp(s_pitch + sy * speed * (my * 2.2f - tilt * 1.6f * dt), std::min(kTiltMin, s_pitch), std::max(kTiltMax, s_pitch));
    s_dist = std::clamp(s_dist * std::exp(-(zoom * 1.4f * dt + wheel * 0.1f)), kDistMin, kDistMax);
    if (test) std::sscanf(test, "%f,%f,%f", &s_yaw, &s_pitch, &s_dist), started = true;
    const float k = 1 - std::exp(-dt * 6);  // (the focus eased to right over the character)
    s_focus[0] -= k * s_focus[0], s_focus[2] -= k * s_focus[2], s_focus[1] += k * (kHead - s_focus[1]);
  }

  // Where a wall leaves little room behind the character the camera rises over it: the least lift with room
  // enough (tried from as asked to nearly overhead), eased
  float focus[3], b[3], to[3];
  for (int i = 0; i < 3; ++i) focus[i] = at[i] + s_focus[i];
  focus[1] += s_high - at[1];
  // (back from well behind to the character, nearly level: a house's far wall is met, a cliff's back isn't)
  float far_off[3];
  Back(s_yaw, 0.1f, b);
  for (int i = 0; i < 3; ++i) far_off[i] = focus[i] + kBehind * b[i];
  // (the harbour town, map 1: its houses are the land's and not closed at the back, so all of it is solid)
  const bool thick = nwii_world_var(55) == 1 || Free(ctx, far_off, focus, kBehind, 2) < kBehind - 0.01f;
  s_thick = thick;
  std::optional<LandAway> away;
  away.emplace(ctx, !thick);
  auto room_to = [&](float yaw, float pitch) {
    Back(yaw, pitch, b);
    for (int i = 0; i < 3; ++i) to[i] = focus[i] + (s_dist + kGap) * b[i];
    return std::max(Free(ctx, focus, to, s_dist + kGap) - kGap, 0.6f);
  };
  // Turning by itself, once the player has let it be for a moment and walks:
  // - a wall close behind (a lane, a corner, stairs): to the nearest side with room, the one the way leads first
  // - with "follow", slowly round behind the character (not when it comes towards the camera)
  // Eased all the way: the way walked is taken slowly (it isn't meant to answer every little turn), it starts and
  // stops softly, a side once taken is kept for a while, and following doesn't turn into a wall it would then
  // turn away from
  if (s_on) {
    const auto ease = [&](float &v, float to_v, float rate) { v += (to_v - v) * (1 - std::exp(-dt * rate)); };
    const auto step = [](float v, float lo, float hi) { v = std::clamp((v - lo) / (hi - lo), 0.f, 1.f); return v * v * (3 - 2 * v); };
    for (int i = 0; i < 2; ++i) ease(s_way[i], s_vel[i], 2.5f);
    const float pace = std::hypot(s_way[0], s_way[1]);
    ease(s_go, s_idle > 0.5f && std::hypot(s_vel[0], s_vel[1]) > 1.5f ? 1.f : 0.f, s_idle > 0 ? 4.f : 30.f);
    float swing = 0, quick = 1;  // (quicker from a wall than behind the character)
    s_kept = std::max(s_kept - dt, 0.f);
    if (s_go > 0.02f && pace > 0.3f) {
      const float way = Wrap(std::atan2(s_way[0], -s_way[1]) - s_yaw), side = way < 0 ? -1.f : 1.f;
      static const bool turns = [] { const char *e = std::getenv("NWII_PLAYCAMTURNS"); return !e || std::atoi(e) != 0; }();
      const float need = std::min(s_dist, 5.f);
      const bool tight = turns && room_to(s_yaw, s_pitch) < need;
      if (tight) {
        const float first = s_kept > 0 && s_side ? s_side : side;
        bool found = false;
        for (float o = 0.3f; o < 1.6f && !found; o += 0.3f)
          for (float k : {first, -first})
            if (!found && room_to(s_yaw + k * o, s_pitch) >= need) s_side = k, s_away_rate = 0.55f + 0.75f * o, s_kept = 1, found = true;
        if (found) swing = s_side * s_away_rate, quick = 1.8f;
      }
      if (!tight && settings::Get().play_camera_follow) {
        // (nothing while it's nearly behind, nor when the character comes towards it)
        const float off = std::fabs(way);
        swing = side * 0.95f * step(off, 0.12f, 1.3f) * (1 - step(off, 2.2f, 2.9f));
        if (turns && swing && room_to(s_yaw + side * 0.3f, s_pitch) < need) swing = 0;
      }
    }
    ease(s_swing_to, swing * s_go, s_idle > 0 ? 3.f * quick : 30.f);
    ease(s_swing, s_swing_to, s_idle > 0 ? 5.f * quick : 30.f);
    if (!test) s_yaw = Wrap(s_yaw + s_swing * dt);
  }
  const float enough = std::min(s_dist, 2.5f), top = std::max(1.35f, s_pitch);
  float want = 0, most = -1;
  for (int i = 0; i <= 5; ++i) {
    const float lift = (top - s_pitch) * i / 5, r = room_to(s_yaw, s_pitch + lift);
    if (r > most + 0.2f) most = r, want = lift;
    if (r >= enough) break;
  }
  s_lift += (want - s_lift) * (1 - std::exp(-dt * 3.5f));
  if (std::fabs(want - s_lift) < 0.002f) s_lift = want;
  const float pitch = s_pitch + s_lift;
  // (raised, it comes in too: roofs reach out over the walls, and aren't solid)
  const float in = enough + (s_dist - enough) * std::clamp(1 - s_lift / 0.3f, 0.f, 1.f);
  const float room = std::min(room_to(s_yaw, pitch), in);
  Back(s_yaw, pitch, b);
  // (in quickly, though not in a jump; out again gently)
  s_wall = room < s_wall ? std::max(room + (s_wall - room) * std::exp(-dt * 9), s_wall - 15 * dt) : std::min(room, s_wall + 5.f * dt);
  // (never nearer than this: it would be in the character's hair; a wall seen from behind isn't drawn)
  const float d = std::max(std::min(s_dist, s_wall), std::min(s_dist, 2.f));

  const float m = s_mix * s_mix * (3 - 2 * s_mix);
  float mine[3];
  for (int i = 0; i < 3; ++i) mine[i] = focus[i] + d * b[i];
  // (the ground is the land's too: where it rises behind the character the camera stays over it. Looked for from
  // a little over the character's head, so that a cliff's top isn't it)
  away.reset();
  const float from[3] = {mine[0], std::max(mine[1], focus[1] + 2.5f), mine[2]}, under[3] = {mine[0], mine[1] - kGap, mine[2]};
  const float deep = from[1] - under[1], met = Free(ctx, from, under, deep, 2);
  const float up = met < deep - 0.01f && met > 0.01f ? deep - met : 0;
  s_over += (up - s_over) * (1 - std::exp(-dt * (up > s_over ? 14 : 4)));
  mine[1] += s_over;
  for (int i = 0; i < 3; ++i) SetF(ctx, cam + 8 + 4 * i, eye[i] + m * (mine[i] - eye[i]));
  SetF(ctx, cam + 0x14, pitch0 + m * (pitch - pitch0));
  const float yaw = yaw0 + m * Wrap(s_yaw - yaw0), tilt_now = pitch0 + m * (pitch - pitch0);
  SetF(ctx, cam + 0x18, yaw);
  s_shade_turn = Wrap(yaw - yaw0), s_shade_tilt = pitch0 - tilt_now;
}

// 0x80238714, the camera's step: the game's, then the player's on top
// The river below the farm's pond, on the way to the mines: the pond and its bed are the pass's (area 13),
// cut off at its edge (x 0 there); the river from there down to the falls is the mines' own, so on the
// farm's side of the change there was a hole with the sky's colour in it, the original camera never saw.
// While the mines aren't loaded the pond's few corners on that edge are drawn out down the bed, texture
// and all, between the pass's and the farm's cliffs; the mines loaded, they are put back.
// A corner: its place (as in the file - anything else is left alone), where to, the corner before it on
// the same bank and both texture places. The same in all four seasons' files (FLD052-055, meshes water
// and ike_soko). NWII_PLAYCAMRIVER=0: the hole.
struct Corner { int pos; float x, y, z, to_x, to_z; int near_pos, uv, near_uv; };
struct Sheet { int mesh; uint32_t uvs; int count; Corner c[4]; };  // uvs: the texture places, from the corners' start
constexpr float kRiverEnd = -42;
constexpr Sheet kRiver[2] = {
    {5, 0x740, 4, {{34, 0, 5.8603f, 78.6616f, -14, 46, 33, 34, 33}, {32, 0, 5.8603f, 79.9607f, -16, 48, 31, 32, 31},
                   {38, 0, 5.8603f, 84.8697f, -42, 72, 37, 38, 37}, {36, 0, 5.8603f, 86.0190f, -42, 76, 35, 36, 35}}},
    {0, 0x9C0, 4, {{97, 0, 5.2865f, 77.1371f, -10, 42, 94, 93, 90}, {100, 0, 6.4972f, 77.1371f, -10, 42, 99, -1, -1},
                   {96, 0, 5.2865f, 86.2743f, -42, 78, 93, 92, 89}, {95, 0, 6.4972f, 86.2743f, -42, 78, 91, 91, 87}}}};
void River(CPUContext &ctx) {
  static const bool off = [] { const char *e = std::getenv("NWII_PLAYCAMRIVER"); return e && std::atoi(e) == 0; }();
  static const bool dbg = std::getenv("NWII_PLAYCAMDBG") != nullptr;
  if (off) return;
  constexpr uint32_t kSlots = 0x80605F18u;
  uint32_t pass = 0;
  bool mines = (int32_t)ctx.mmu.read32(kArea) == 4;
  for (uint32_t s = kSlots; s < kSlots + 4 * 2424; s += 2424) {
    const int32_t map = (int32_t)ctx.mmu.read32(s + 16);
    if (map == 4) mines = true;
    if (map == 13 && ctx.mmu.read32(s + 20) == 2) pass = ctx.mmu.read32(s + 28);
  }
  if (!Mem2(pass)) return;
  const uint32_t list = ctx.mmu.read32(pass + 424);
  if (!Mem2(list) || ctx.mmu.read32(list + 4) < 6 * 208) return;
  const uint32_t meshes = ctx.mmu.read32(list + 8);
  if (!Mem2(meshes)) return;
  const bool out = !mines && settings::PlayCamera();
  static float kept[2][4][2];  // (the texture places as they were)
  for (int k = 0; k < 2; ++k) {
    const Sheet &sh = kRiver[k];
    const uint32_t entry = meshes + 208 * sh.mesh, n = ctx.mmu.read32(entry + 196) / 136, pieces = ctx.mmu.read32(entry + 200);
    if (!Mem2(pieces) || !n || n > 64) continue;
    // a piece: +4 its box, +32 what it draws, whose +4 has the mesh's corners
    const uint32_t draw = ctx.mmu.read32(pieces + 32), arrays = Mem2(draw) ? ctx.mmu.read32(draw + 4) : 0;
    const uint32_t at = Mem2(arrays) ? ctx.mmu.read32(arrays) : 0;
    if (!Mem2(at)) continue;
    const auto is = [&](const Corner &c, bool moved) {
      const uint32_t v = at + 12 * c.pos;
      return F(ctx, v) == (moved ? c.to_x : c.x) && std::fabs(F(ctx, v + 4) - c.y) < 0.001f &&
             std::fabs(F(ctx, v + 8) - (moved ? c.to_z : c.z)) < 0.001f;
    };
    bool ready = true;
    for (int i = 0; i < sh.count && ready; ++i) ready = is(sh.c[i], !out);
    if (!ready) continue;  // (done already, or another model)
    const uint32_t uvs = at + sh.uvs + 4;
    for (int i = 0; i < sh.count; ++i) {
      const Corner &c = sh.c[i];
      const uint32_t v = at + 12 * c.pos;
      const float before = F(ctx, at + 12 * c.near_pos);
      SetF(ctx, v, out ? c.to_x : c.x), SetF(ctx, v + 8, out ? c.to_z : c.z);
      if (c.uv < 0) continue;
      const float on = (c.to_x - c.x) / (c.x - before);  // (the texture goes on at its size)
      for (int j = 0; j < 2; ++j) {
        const uint32_t u = uvs + 8 * c.uv + 4 * j;
        if (out) kept[k][i][j] = F(ctx, u);
        SetF(ctx, u, out ? kept[k][i][j] + on * (kept[k][i][j] - F(ctx, uvs + 8 * c.near_uv + 4 * j)) : kept[k][i][j]);
      }
    }
    // the box of the piece on that edge, for the culling
    for (uint32_t p = pieces; p < pieces + 136 * n; p += 136)
      if (F(ctx, p + 4) == (out ? 0.f : kRiverEnd)) SetF(ctx, p + 4, out ? kRiverEnd : 0.f);
    nwii::runtime::GX_FlushSnapshot(at, sh.uvs + 0x400, false);  // (the renderer keeps a copy)
    if (dbg) std::printf("[PLAYCAM] river: mesh %d %s\n", sh.mesh, out ? "drawn out" : "put back");
  }
}

bool Update(CPUContext &ctx) {
  static bool inside = false;
  if (!inside) River(ctx);
  if (inside || !settings::PlayCamera()) return false;
  const float dt = std::clamp((float)ctx.fpr[1], 0.f, 0.1f);
  inside = true;
  const bool back = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  inside = false;
  if (!back) return false;
  const uint32_t cam = ctx.mmu.read32(0x80501E40u + 56), player = ctx.mmu.read32(0x80501DA8u);
  if (!Mem2(cam) || !Mem2(player)) return true;
  const int mode = (int32_t)ctx.mmu.read32(kState + 20);
  static const bool dbg = std::getenv("NWII_PLAYCAMDBG") != nullptr;
  static int last = -99;
  if (dbg && mode != last)
    std::printf("[PLAYCAM] mode %d -> %d, frame %llu\n", last, mode, (unsigned long long)nwii_game_frames()), last = mode;
  // (outdoors: the map's category 0)
  if (ctx.mmu.read32(kState + 36) == 1 && mode >= 5 && mode <= 8 && nwii_world_var(54) == 0) {
    // (with a screen of the field open - the rucksack, the map ... 0x8050C2D0: -1 none, 16 the tool wheel - the
    // stick and the mouse are the screen's)
    if (const int32_t screen = (int32_t)ctx.mmu.read32(0x8050C2D0u); screen == -1 || screen == 16) g_frame = nwii_game_frames() | 1u;
    // (come to another map, or out of a door: the game's view, which shows the place, until it's turned again.
    // The turn from the last place looked into a wall, or the ground)
    static int32_t here = -1;
    if (const int32_t map = nwii_world_var(55); map != here || s_away) here = map, s_away = false, s_on = false, s_mix = 0;
    const auto t0 = std::chrono::steady_clock::now();
    Step(ctx, cam, player, dt);
    if (static double sum = 0; dbg) {
      sum += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
      if (static int k = 0; ++k % 300 == 0) std::printf("[PLAYCAM] %.1f us a tick\n", sum / 300), sum = 0;
    }
  } else {
    if (nwii_world_var(54) != 0) s_away = true;
    s_mix = 0;  // (the game's own view for the while: an event, a room; the player's again after)
  }
  static const int every = dbg ? (std::atoi(std::getenv("NWII_PLAYCAMDBG")) == 2 ? 1 : 15) : 1;  // (2: every tick)
  if (static int n = 0; dbg && ++n % every == 0) {
    std::printf("[PLAYCAM] frame %llu mode %d map %d/%d on %d mix %.2f cam %.2f %.2f %.2f tilt %.3f turn %.3f player %.2f %.2f %.2f heading %.3f dist %.2f wall %.2f lift %.2f thick %d screen %d focus %.2f %.2f %.2f dt %.4f view back",
                (unsigned long long)nwii_game_frames(), mode, nwii_world_var(54), nwii_world_var(55), s_on, s_mix, F(ctx, cam + 8), F(ctx, cam + 12), F(ctx, cam + 16), F(ctx, cam + 0x14),
                F(ctx, cam + 0x18), F(ctx, player + 8), F(ctx, player + 12), F(ctx, player + 16), F(ctx, player + 0x18), s_dist, s_wall, s_lift, s_thick, (int32_t)ctx.mmu.read32(0x8050C2D0u), s_focus[0], s_focus[1], s_focus[2], dt);
    for (int i = 0; i < 3; ++i) std::printf(" %.3f", F(ctx, 0x80501FCCu + 32 + 4 * i));
    float v[12];
    for (int i = 0; i < 12; ++i) v[i] = F(ctx, 0x80501FCCu + 4 * i);
    std::printf(" eye");
    for (int c = 0; c < 3; ++c) std::printf(" %.2f", -(v[c] * v[3] + v[4 + c] * v[7] + v[8 + c] * v[11]));
    std::printf("\n");
  }
  return true;
}

// The ground's shading. Materials look up a gradient by how a surface faces the camera, with a view of their
// own (made in the scene's draw, kept at 0x80501FCC): the camera's, tilted 20 degrees more about the world's x
// axis (0x802EFE50 from 0x800F9124: r3 the turn's matrix). That is the way down only from the game's own
// side; seen from the other one the ground came out facing away, and its shine - the glow over the picture -
// bleached it. Turned about the axis that lies across the player's view instead, and by as much as makes the
// game's own tilt: the shading stays as from the game's side, whichever way the camera looks.
bool ShadeView(CPUContext &ctx) {
  static bool inside = false;
  static const bool off = [] { const char *e = std::getenv("NWII_PLAYCAMSHADE"); return e && std::atoi(e) == 0; }();
  if (off || inside || ctx.lr != 0x800F9128u || s_mix <= 0) return false;
  const uint32_t m = ctx.gpr[3];
  inside = true;
  const bool back = nwii_call_game(ctx, ctx.pc, ctx.gpr[3], ctx.gpr[4]);
  inside = false;
  if (!back) return false;
  float a = std::atan2(F(ctx, m + 4 * 9), F(ctx, m + 4 * 5));  // (rows of 4: [2][1], [1][1])
  a += a < 0 ? -s_shade_tilt : s_shade_tilt;
  const float c = std::cos(a), s = std::sin(a), x = std::cos(s_shade_turn), z = std::sin(s_shade_turn), k = 1 - c;
  const float r[3][3] = {{c + k * x * x, -s * z, k * x * z}, {s * z, c, -s * x}, {k * x * z, s * x, c + k * z * z}};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) SetF(ctx, m + 4 * (4 * i + j), r[i][j]);
  return true;
}

// The passes between two areas: a line across them has the game drop the area behind - its land and its
// distant view of the one ahead - and start loading the next (0x801250FC: r3 0, r4 the map), seconds
// before the screen goes black. That hid the disc's slowness, with a camera that looked at the ground;
// turned to the way ahead it shows sky and nothing else. The change itself, in the black, calls the same
// loader (0x80124F08) - nothing to do when it was done early. So with this camera on, the early one is
// left out: the old area stays until the black. NWII_PLAYCAMKEEP=0: as the game has it.
constexpr uint32_t kNoArea = 0xFFFFFFFFu;
uint32_t s_pass_from = kNoArea;         // past the line, and still in this area
bool EarlyLoad(CPUContext &ctx) {
  static const bool off = [] { const char *e = std::getenv("NWII_PLAYCAMKEEP"); return e && std::atoi(e) == 0; }();
  static const bool dbg = std::getenv("NWII_PLAYCAMDBG") != nullptr;
  if (off || ctx.gpr[3] != 0 || !settings::PlayCamera()) return false;
  const uint32_t now = ctx.mmu.read32(kArea);
  if (dbg) std::printf("[PLAYCAM] map %d not loaded early (in %d)\n", (int)ctx.gpr[4], (int)now);
  s_pass_from = ctx.gpr[4] == now ? kNoArea : now;  // (its own area: turned back)
  return true;
}
// The game's own camera for the passes stays until the next area is there: "is the character in the pass"
// (0x8023D07C) or an area being changed, which it no longer is between the line and the black.
bool InPass(CPUContext &ctx) {
  if (s_pass_from == kNoArea) return false;
  if (ctx.mmu.read32(kArea) != s_pass_from || nwii_world_var(54) != 0 || !settings::PlayCamera()) {
    s_pass_from = kNoArea;
    return false;
  }
  ctx.gpr[3] = 1;
  return true;
}
const bool s_hooked = (nwii_native_hook(0x80238714u, Update), nwii_native_hook(0x802EFE50u, ShadeView),
                       nwii_native_hook(0x801250FCu, EarlyLoad), nwii_native_hook(0x8023D07Cu, InPass), true);
}  // namespace

// For the input (ap_kpad.cpp; any thread): whether the camera is the player's to move now
bool nwii_playcam_ready() {
  const uint64_t f = g_frame.load();
  return f && settings::PlayCamera() && (int64_t)(nwii_game_frames() - f) < 10  /* (f may be one ahead) */;
}
void nwii_playcam_stick(float turn, float tilt, float zoom) { g_turn = turn, g_tilt = tilt, g_zoom = zoom; }
void nwii_playcam_mouse(float dx, float dy, float wheel) {
  auto add = [](std::atomic<float> &a, float d) {
    float v = a.load();
    while (d && !a.compare_exchange_weak(v, v + d)) {}
  };
  add(g_mouse_x, dx), add(g_mouse_y, dy), add(g_wheel, wheel);
}
void nwii_playcam_reset() { g_reset = true; }
// Whether the player has turned the view away from the game's (the scenery's culling: ap_menumouse.cpp)
bool nwii_playcam_moved() { return s_mix > 0; }
