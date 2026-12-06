#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime {
class CPUContext;
namespace mods {

// Loads the mods' Riivolution patch ([mods] riivolution in the config, or NWII_MODS=<xml>;
// NWII_MODS=0 turns mods off) and gives its file replacements to the virtual disc. Call before
// VirtualDisc::init.
void Init();

// After the executable is in memory: writes the patch's memory patches that fall outside the code
// (text sections, given as [start, end) ranges). Code patches can't be applied here - the code is
// translated ahead of time - so they are compared with the ones the build was made with
// (nwii_baked_code_patches) and a mismatch is reported: the game needs translating again.
void ApplyMemory(CPUContext& ctx, const std::vector<std::pair<uint32_t, uint32_t>>& text);

// "ADDR=VALUE;..." for a list of code patches, sorted: the form the recompiler bakes in
std::string CodePatchKey(const std::vector<std::pair<uint32_t, std::string>>& patches);

}  // namespace mods
}  // namespace nwii::runtime
