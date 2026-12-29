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

// The RLC's memory areas of docs/Hardware/AMD/SouthernSeaIslands.md section 15.3, in system memory reached through the GART:
//   - the save/restore list of the chip (GoldenRegisters companion; Cape Verde, Kaveri, Kabini, Mullins), copied into a buffer; GFX6 points
//     RLC_SAVE_AND_RESTORE_BASE at it, GFX7 also writes the list into RLC scratch RAM from address 0x90;
//   - the clear-state buffer of 7.12: GFX6 puts a descriptor in front of it (RLC_CLEAR_STATE_RESTORE_BASE points at the descriptor), GFX7
//     gives the RLC the address and size through scratch address 0x3D;
//   - the CP table (GFX7): the jump tables of CE, PFP, ME, MEC (and Kaveri's MEC2) concatenated, at RLC_CP_TABLE_RESTORE;
//   - the additional GFX7 gating set-up of 15.3 (write-pointer idle poll count, PG delays, the always-on CU mask and the CU count).
// program() is the register half; the device calls it from the RLC start's gating step (7.7 step 3), where the drivers do.
//
// The GFX6 descriptor is three words, data address bits 39:32, bits 31:0 and size in bytes, the same triple GFX7 writes to scratch RAM (15.3
// says only "a small descriptor block precedes it"; status file). The data follows at kGfx6ClearStateDataOffset so that it keeps the
// 256-byte alignment of the >> 8 address registers.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kRlcScratchSaveRestore = 0x90;   // 15.3 GFX7: the list goes into scratch RAM from here
inline constexpr uint32_t kRlcScratchClearState = 0x3D;    // 15.3 GFX7: data address high, low, size in bytes
inline constexpr uint32_t kGfx6ClearStateDataOffset = 256;
// 15.3 additional GFX7 gating set-up.
inline constexpr uint32_t kRlcIdlePollCount = 0x60;
inline constexpr uint32_t kRlcPgDelayValue = 0x10101010;
inline constexpr uint32_t kRlcPgDelay2Low = 3;
inline constexpr uint32_t kRlcAlwaysOnCusPerSh = 2;

enum class RlcBufferStatus : uint8_t {
  Ready,
  NoMemory,       // memory or the GART ran out (nothing kept)
  NoFirmware,     // GFX7: a CP image the table needs is not loaded
  BadJumpTable,   // a jump table lies outside its image
};
const char* rlc_buffer_status_name(RlcBufferStatus status);

// The CP table's images in order (15.3): CE, PFP, ME, MEC, and MEC2 on Kaveri.
uint32_t cp_table_images(Chip chip, FirmwareKind (&out)[5]);

// 15.3: the always-on CU mask from the active CU bitmaps: the first two active CUs of every SE / SH at bit SE * 16 + SH * 8.
uint32_t rlc_always_on_cu_mask(const GfxConfig& config, const ChipInfo& info);

class AmdSiRlcBuffers {
 public:
  explicit AmdSiRlcBuffers(Chip chip) : chip_(chip) {}
  ~AmdSiRlcBuffers() { destroy(); }
  AmdSiRlcBuffers(const AmdSiRlcBuffers&) = delete;
  AmdSiRlcBuffers& operator=(const AmdSiRlcBuffers&) = delete;

  // Builds the buffers (the CP table from `firmware` on GFX7). On failure nothing is kept.
  [[nodiscard]] RlcBufferStatus create(allocators::IAllocator& allocator, AmdSiGart& gart, const AmdSiFirmware& firmware);
  void destroy();
  bool ready() const { return gart_ != nullptr; }

  // The register half of 15.3 (save/restore base and list, clear-state base or scratch triple, CP table). Nothing before create().
  void program(AmdSiRegisterAccess& access) const;
  // The additional GFX7 gating set-up of 15.3 (nothing on GFX6).
  static void program_gating_setup(AmdSiRegisterAccess& access, const ChipInfo& info, const GfxConfig& config);

  uint64_t save_restore_gpu() const { return save_restore_gpu_; }
  uint64_t clear_state_gpu() const { return clear_state_gpu_; }       // GFX6: the descriptor; GFX7: the data
  uint64_t clear_state_data_gpu() const;
  uint32_t clear_state_bytes() const { return clear_state_bytes_; }
  uint64_t cp_table_gpu() const { return cp_table_gpu_; }
  uint32_t cp_table_words() const { return cp_table_words_; }
  ByteView save_restore_memory() const { return save_restore_.view(); }   // for the test models
  ByteView clear_state_memory() const { return clear_state_.view(); }
  ByteView cp_table_memory() const { return cp_table_.view(); }

 private:
  [[nodiscard]] bool place(allocators::IAllocator& allocator, AmdSiGart& gart, uint64_t bytes, driver::DmaBuffer* buffer, uint64_t* gpu);
  Chip chip_;
  AmdSiGart* gart_ = nullptr;
  driver::DmaBuffer save_restore_, clear_state_, cp_table_;
  uint64_t save_restore_gpu_ = 0, clear_state_gpu_ = 0, cp_table_gpu_ = 0;
  uint32_t save_restore_words_ = 0, clear_state_bytes_ = 0, cp_table_words_ = 0;
};

}  // namespace hardware::amd_si
