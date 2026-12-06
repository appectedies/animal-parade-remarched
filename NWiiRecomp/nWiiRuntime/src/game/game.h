// The game's own code rewritten as readable C++ ("decompiled"), one system at a time (local addition).
//
// The recompiler turns every function of main.dol into C++ that does what the PowerPC code did,
// register by register: exact, but unreadable. A system that mods change or that the port needs to
// grow (raise a limit, read a value from a file instead of the code) is rewritten here by hand,
// with names, and takes over the recompiled function at its address. Everything it doesn't cover
// stays recompiled, so the game is never half-converted.
//
// Each rewritten function does exactly what the original did - the same results from the same
// memory and the same random numbers - and can be checked against it while playing:
//   NWII_DECOMP=0        the original (recompiled) functions only, as before
//   NWII_DECOMP_CHECK=1  each call runs the original first, then the rewrite from the same random
//                        state, and reports any difference ([DECOMP] lines; a summary every 10 s
//                        with new calls)
// A function a mod script hooks (game.hook) is left to the original, so the script sees its calls.
//
// Systems: mine.cpp (rock items, traps, pitfall and water jet landings), appraisal.cpp (the
// jeweller's item_judgment.dat).
#pragma once

#include "runtime/cpu_context.h"
#include <cstdint>
#include <initializer_list>
#include <optional>

namespace nwii::game {

using nwii::runtime::CPUContext;

// The game's memory, as the PowerPC code reads it (big-endian, signed where it sign-extends)
inline int8_t S8(CPUContext &ctx, uint32_t a) { return (int8_t)ctx.mmu.read8(a); }
inline int16_t S16(CPUContext &ctx, uint32_t a) { return (int16_t)ctx.mmu.read16(a); }
inline int32_t S32(CPUContext &ctx, uint32_t a) { return (int32_t)ctx.mmu.read32(a); }
inline uint32_t U32(CPUContext &ctx, uint32_t a) { return ctx.mmu.read32(a); }
// a global the game reaches through its small-data pointer (r13): what its code calls -26392(r13)
inline uint32_t SmallData(CPUContext &ctx, int32_t offset) { return ctx.gpr[13] + (uint32_t)offset; }

// The game's random numbers, computed here exactly as its own functions do (same seed, same
// sequence), so a rewrite draws the very numbers the original would:
//   Rand()       0x80286600 rand() (the C library's: seed * 1103515245 + 12345, 0-32767)
//   Random(a, b) 0x8006F0C4: a whole number from a to b, both included
uint32_t Rand(CPUContext &ctx);
int32_t Random(CPUContext &ctx, int32_t lo, int32_t hi);

// Calls a game function (its recompiled code) with up to 8 arguments in r3-r10 and gives back r3;
// every register is put back afterwards. False if it didn't come back (it shouldn't).
bool CallGame(CPUContext &ctx, uint32_t fn, std::initializer_list<uint32_t> args, uint32_t *r3 = nullptr);

// A rewrite: given the registers at the original's start (r3... its arguments), its result for r3,
// or nothing to let the original run this call (a case the rewrite doesn't cover)
using Rewrite = std::optional<int32_t> (*)(CPUContext &ctx);

// Puts a rewrite in place of the game function at addr (at startup; nothing if NWII_DECOMP=0).
// name: what it's called in [DECOMP] lines
void Replace(uint32_t addr, const char *name, Rewrite fn);

// For the self-test (selftest.cpp): runs the original at addr and then its rewrite from the same
// state (r3 as given, the random seed as it is now), and leaves the seed as the original left it.
// 1 = the same result and random numbers drawn, 0 = different (a [DECOMP] line says how), -1 = the
// rewrite left this case to the original
int CheckOnce(CPUContext &ctx, uint32_t addr, uint32_t r3);
void InstallSelfTest();  // selftest.cpp (NWII_DECOMP_SELFTEST)

// Puts every rewrite in place (core/main.cpp, at startup, before the game runs)
void Install();
void InstallMine();       // mine.cpp
void InstallAppraisal();  // appraisal.cpp

}  // namespace nwii::game
