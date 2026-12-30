/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The MC register table of dynamic AC timing (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.10 for GFX6, 5.6 for the GFX7 discrete
// parts): at each memory clock the SMC rewrites a set of memory-controller sequencer registers with the values the video BIOS gives per
// memory-clock range.
//
//   - step 1: the live registers copied into their low-power shadows (mc_copy_shadow_registers; GFX7 has six more pairs);
//   - step 2 is the AtomBios unit's read_mc_register_table (VRAM_Info 2.1, the module of BIOS_SCRATCH_4);
//   - steps 3 to 6 (mc_build_register_table): the driver table with at most 16 registers and 16 ranges, the (s0, s1) pairs, the Hawaii
//     sequencer patch of 5.6 (GFX7), the special registers derived from MC_SEQ_MISC1 and MC_SEQ_RESERVE_M, the valid mask;
//   - step 7: the SMC layouts (SMC_SIslands_MCRegisters with its 20 slots, SMU7_Discrete_MCRegisters with a set per memory level), big-endian,
//     and their upload to the firmware header's McRegisterTable (GFX6 after the seq_index soft register is set to 1);
//   - step 8: the per-level slots rewritten at a state change (GFX6), the per-level sets rewritten after an overdrive change (GFX7).
//
// Where Dpm.md section 7 says the Linux code does not do what it intends, the intent is followed (the status file lists both): the special
// registers are bound-checked before each register they add (a BIOS list of 16 registers without MC_SEQ_MISC1 or MC_SEQ_RESERVE_M is
// accepted), and the Hawaii patch is applied to the registers it names (radeon compares the wrong index and patches none of them).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kMcRegisterArray = 16;     // SMC_SISLANDS_ / SMU7_DISCRETE_MC_REGISTER_ARRAY_SIZE
inline constexpr uint32_t kMcAcTimingEntries = 16;   // MAX_AC_TIMING_ENTRIES
inline constexpr uint32_t kSiMcSlots = 20;           // SMC_SIslands_MCRegisters data[20]
inline constexpr uint32_t kSiMcInitialSlot = 0, kSiMcAcpiSlot = 1, kSiMcUlvSlot = 2, kSiMcFirstLevelSlot = 3;
inline constexpr uint32_t kSiMcLevelSlots = kSiMcSlots - kSiMcFirstLevelSlot;
inline constexpr uint32_t kCiMcSets = 6;             // SMU7_MAX_LEVELS_MEMORY
inline constexpr uint32_t kSiMcTableBytes = 1348, kCiMcTableBytes = 452;
inline constexpr uint32_t kSiSoftRegisterSeqIndex = 0x5C;   // 4.10 step 7

enum class McRegisterStatus : uint8_t {
  Ok,
  NoBiosTable,       // VRAM_Info missing, not 2.1, the module index out of range, or a malformed register block
  NoMemory,          // the scratch space for the BIOS table
  TooManyRegisters,  // step 3: more than 16 BIOS registers; step 5: no room for a special register
  TooManyRanges,     // step 3: more than 16 ranges
  NoRanges,          // the BIOS gave no range for the module: there is nothing to switch to
  TooManyLevels,     // more levels than the layout has slots (GFX6 17, GFX7 6)
  BadOutput,         // an output view of the wrong size
  SmcFailed,         // the SMC refused a RAM write
  NoFirmwareTable,   // the firmware header gives no MC register table or soft registers, or one that does not fit SMC RAM
  NoRegisterSpace,   // the MC_SEQ_IO_DEBUG index/data pair is not available
};
const char* mc_register_status_name(McRegisterStatus status);

struct McRegisterAddress {
  uint16_t s0 = 0, s1 = 0;   // dword indices: s0 the low-power shadow (or the register itself), s1 the register
};
struct McRegisterRange {
  uint32_t max_mclk_10khz = 0;   // the highest memory clock of the range
  uint32_t values[kMcRegisterArray] = {};
};
// The driver table of steps 3 to 6: every register (BIOS list, then the special registers), every range, and which registers change.
struct McRegisterTable {
  uint32_t count = 0;
  McRegisterAddress address[kMcRegisterArray];
  uint32_t range_count = 0;
  McRegisterRange ranges[kMcAcTimingEntries];
  uint32_t valid_mask = 0;   // step 6: bit i when register i differs between two neighbouring ranges
  // Step 7: the range for a memory clock, the first whose highest clock is at least `mclk`, else the last. 0 for an empty table.
  uint32_t range_for(uint32_t mclk_10khz) const;
  // The number of registers in valid_mask (`last` of the SMC layouts).
  uint32_t valid_count() const { return static_cast<uint32_t>(__builtin_popcount(valid_mask)); }
};

// Step 1 (and 5.6's extra pairs on GFX7): each live register's value written to its _LP shadow.
void mc_copy_shadow_registers(AmdSiRegisterAccess& access, Generation generation);

// The live registers step 5 takes the upper halves from, and the memory type (MC_SEQ_MISC0 bits 31:28, 5 = GDDR5).
struct McLiveRegisters {
  uint32_t mc_seq_misc0 = 0, pmg_cmd_emrs = 0, pmg_cmd_mrs = 0, pmg_cmd_mrs1 = 0;
};
McLiveRegisters mc_read_live_registers(AmdSiRegisterAccess& access);

struct McBoard {
  Generation generation = Generation::Gfx6;
  uint16_t device_id = 0;
  uint8_t revision = 0;
};
// 5.6: Hawaii 0x67B0 / 0x67B1 revision 0 with MC_SEQ_MISC0 bits 11:8 = 3 runs the sequencer patch.
bool ci_mc_sequencer_patch_applies(const McBoard& board, uint32_t mc_seq_misc0);

// Steps 3 to 6 over the BIOS table read by step 2 (pure: nothing is written).
[[nodiscard]] McRegisterStatus mc_build_register_table(const McBoard& board, const amd_atom::AtomMcRegisterTable& bios, const McLiveRegisters& live,
                                                       McRegisterTable* out);

// Steps 1 to 6 on the hardware: the shadows copied, the live registers read, the BIOS table of the module in BIOS_SCRATCH_4 read (scratch from
// `allocator`), the table built, and on a board the Hawaii patch applies to the MC_SEQ_IO_DEBUG write of 5.6 (index 3, data bits 18:16 = 1).
// A failure here turns dynamic AC timing off (every level's ACIndex 0); the caller decides.
[[nodiscard]] McRegisterStatus mc_prepare_register_table(AmdSiRegisterAccess& access, const amd_atom::AmdAtomImage& image, const McBoard& board,
                                                         allocators::IAllocator& allocator, McRegisterTable* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6 (4.10 steps 7 and 8)

// The memory clocks the slots are chosen by: slot 0 the boot state's level 0, slot 1 range 0 (ACPI), slot 2 the ULV level's memory clock
// when ULV is supported with a VDDC (else range 0), slots 3 + i the boot state's (or, at a state change, the new state's) level i.
struct SiMcSlotClocks {
  uint32_t initial_mclk_10khz = 0;
  bool ulv = false;
  uint32_t ulv_mclk_10khz = 0;
  uint32_t level_count = 0;
  uint32_t level_mclk_10khz[kSiMcLevelSlots] = {};
};
// The 1348 bytes of SMC_SIslands_MCRegisters into `out` (exactly that size).
[[nodiscard]] McRegisterStatus si_mc_encode(const McRegisterTable& table, const SiMcSlotClocks& clocks, ByteView out);
// Step 7: seq_index (soft register 0x5C) = 1, then the whole table to the firmware header's MC register table.
[[nodiscard]] McRegisterStatus si_mc_upload(AmdSiSmc& smc, const McRegisterTable& table, const SiMcSlotClocks& clocks);
// Step 8: only the slots from 3 up, one per level of the new state (`clocks.level_*`; the other fields are not used).
[[nodiscard]] McRegisterStatus si_mc_update_levels(AmdSiSmc& smc, const McRegisterTable& table, const SiMcSlotClocks& clocks);

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7 discrete (5.6)

// The memory clocks of the memory DPM levels (set i belongs to level i), at most kCiMcSets.
struct CiMcLevelClocks {
  uint32_t count = 0;
  uint32_t mclk_10khz[kCiMcSets] = {};
};
// The 452 bytes of SMU7_Discrete_MCRegisters into `out` (exactly that size); the sets past `count` are 0.
[[nodiscard]] McRegisterStatus ci_mc_encode(const McRegisterTable& table, const CiMcLevelClocks& levels, ByteView out);
// The initial upload: the addresses and every memory level's set, the whole table, to the SMU7 header's McRegisterTable.
[[nodiscard]] McRegisterStatus ci_mc_upload(AmdSiSmc& smc, const McRegisterTable& table, const CiMcLevelClocks& levels);
// After the memory-clock table changed through overdrive: only the sets of the memory levels.
[[nodiscard]] McRegisterStatus ci_mc_update_sets(AmdSiSmc& smc, const McRegisterTable& table, const CiMcLevelClocks& levels);

// ---------------------------------------------------------------------------------------------------------------------------------------
// The memory-arbiter register sets F0..F3 of both generations (Dpm.md 1.6 "copying the boot timings from set F0 to F1", 5.9)

inline constexpr uint8_t kMcArbFreqF0 = 0x0A, kMcArbFreqF1 = 0x0B, kMcArbFreqF2 = 0x0C, kMcArbFreqF3 = 0x0D;   // MC_CG_ARB_FREQ_F0..F3
// ni_copy_and_switch_arb_sets: the timing pair and the MC_ARB_BURST_TIME field of set `from` copied to set `to`, MC_CG_CONFIG bits 3:0 set,
// then MC_ARB_CG.CG_ARB_REQ = `to`. False (nothing written) for a set outside F0..F3. The F1..F3 timing pairs, MC_CG_CONFIG and MC_ARB_CG
// are not in the Registers companion: their addresses come from the reference drivers (status file, open-gap table).
[[nodiscard]] bool mc_copy_and_switch_arbiter_set(AmdSiRegisterAccess& access, uint8_t from, uint8_t to);

}  // namespace hardware::amd_si
