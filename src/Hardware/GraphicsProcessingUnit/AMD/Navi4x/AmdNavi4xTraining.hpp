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

// The inputs of GDDR6 memory training on a Navi 4x (FirmwarePspSmu.md 8.11, 8.12; AmdgpuCore.md 6.4 and the discovery reserved-memory
// table; Navi4x.md 9.1 for the video memory, 7.2 step 4 for the PSP):
//
//   - AmdNavi4xVramAccess: amd_fw::IAmdFwVramAccess for the training and the runtime database: CPU access to video memory by offset,
//     through the mapped part of the frame-buffer BAR where the range lies inside it, else word by word through MM_INDEX / MM_INDEX_HI /
//     MM_DATA (amd_core::AmdCoreMmio). Offsets and sizes are 4-byte multiples inside [0, vram_bytes).
//   - read_runtime_db: the 64 KiB PSP runtime database at video memory size - 1 MiB (8.12), handed to amd_fw::runtime_db_decide. A chip
//     without a database, or one whose read fails, gives the decision of "no database" (SCPM off, training wanted), as 8.12 says.
//   - find_training_area: the host-to-PSP / PSP-to-host training data area. The PSP documents place it "near the top of VRAM" without
//     an offset; the discovery reserved-memory table names it (region id 8, TRAINING_DATA), so that entry is the area. It must be 1 MiB
//     aligned (the bootloader takes offset >> 20) and hold the GDDR6 data at 0x8000..0x9000.
//   - plan_memory_training: the decision of 8.12 (no valid boot-configuration entry, or its two-stage DRAM training bit) applied where
//     8.11 applies (GDDR6 memory on this discrete GPU), with the area found. Training wanted without an area is reported, not run: the
//     board's video BIOS trained the memory when it posted (RCC_CONFIG_MEMSIZE was valid), and the PSP has nowhere to put its data.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMemTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRuntimeDb.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

// --- CPU access to video memory -----------------------------------------------------------------------------------------------------------
class AmdNavi4xVramAccess final : public amd_fw::IAmdFwVramAccess {
 public:
  // `aperture` is the mapped part of the frame-buffer BAR (null: MM_INDEX only); `vram_bytes` the video memory size.
  AmdNavi4xVramAccess(amd_core::AmdCoreMmio& core, driver::IRegisterSpace* aperture, uint64_t vram_bytes)
      : core_(core), aperture_(aperture), vram_bytes_(vram_bytes) {}
  AmdNavi4xVramAccess(const AmdNavi4xVramAccess&) = delete;
  AmdNavi4xVramAccess& operator=(const AmdNavi4xVramAccess&) = delete;

  void set_vram_bytes(uint64_t bytes) { vram_bytes_ = bytes; }
  uint64_t vram_bytes() const { return vram_bytes_; }

  // False (nothing read or written): an offset or size that is not a multiple of 4, or a range that leaves video memory.
  [[nodiscard]] bool read_vram(uint64_t offset, ByteView out) override;
  [[nodiscard]] bool write_vram(uint64_t offset, ConstByteView in) override;

 private:
  [[nodiscard]] bool inside(uint64_t offset, uint64_t bytes) const;

  amd_core::AmdCoreMmio& core_;
  driver::IRegisterSpace* aperture_;
  uint64_t vram_bytes_;
};

// --- the runtime database (8.12) ------------------------------------------------------------------------------------------------------------
enum class RuntimeDbSource : uint8_t {
  kRead,         // read from video memory (the decision is the database's, whatever its contents)
  kNoLocation,   // runtime_db_location() has none for this chip or size
  kReadFailed,   // the read left video memory or failed
};
const char* runtime_db_source_name(RuntimeDbSource source);

struct RuntimeDbReport {
  RuntimeDbSource source = RuntimeDbSource::kNoLocation;
  uint64_t offset = 0;                 // where it was read (kRead)
  amd_fw::RuntimeDbDecision decision;  // runtime_db_decide() of what was read, or of nothing
};

// Reads the database of a discrete MP0 `mp0` GPU with `vram_bytes` of video memory (`discovery_offset`: the discovery table's offset,
// used only by MP0 15.0.3) into a buffer from `allocator`. False only when the 64 KiB buffer could not be allocated.
[[nodiscard]] bool read_runtime_db(amd_fw::IAmdFwVramAccess& vram, allocators::IAllocator& allocator, IpVersion mp0, uint64_t vram_bytes,
                                   uint64_t discovery_offset, RuntimeDbReport* out);

// --- the training data area ------------------------------------------------------------------------------------------------------------------
enum class TrainingAreaStatus : uint8_t {
  kFound,
  kNoTable,      // the discovery binary has no reserved-memory table
  kBadTable,     // the table is there but did not check out (bad ID, checksum, truncated or bad layout)
  kNotListed,    // the table lists no region 8
  kMisplaced,    // region 8 is not 1 MiB aligned, is too small for the GDDR6 data, or leaves video memory
};
const char* training_area_status_name(TrainingAreaStatus status);

struct TrainingArea {
  uint64_t offset = 0;   // video memory offset (1 MiB aligned)
  uint64_t bytes = 0;    // the region's size (at least kGddr6TrainingDataOffset + kGddr6TrainingDataBytes)
};
[[nodiscard]] TrainingAreaStatus find_training_area(const amd_core::DiscoveryTable& table, uint64_t vram_bytes, TrainingArea* out);

// --- the decision -----------------------------------------------------------------------------------------------------------------------------
enum class TrainingPlanStatus : uint8_t {
  kOff,           // not wanted: the memory is not GDDR6, or the database's boot configuration asks for no training
  kRun,           // wanted, with an area: the PSP load trains (long at cold start, short from the cache at resume)
  kNoArea,        // wanted, but find_training_area() found none (area_status says why): not run
};
const char* training_plan_status_name(TrainingPlanStatus status);

struct MemoryTrainingPlan {
  TrainingPlanStatus status = TrainingPlanStatus::kOff;
  RuntimeDbReport database;
  TrainingAreaStatus area_status = TrainingAreaStatus::kNoTable;
  TrainingArea area;
  bool run() const { return status == TrainingPlanStatus::kRun; }
};

struct MemoryTrainingFacts {
  IpVersion mp0;
  uint64_t vram_bytes = 0;
  bool gddr6 = false;                                // the video BIOS's umc_info memory type
  const amd_core::DiscoveryTable* table = nullptr;   // null: no reserved-memory table
};
// The runtime database read and decided, the area looked up, the two combined. False only when memory for the database read ran out.
[[nodiscard]] bool plan_memory_training(amd_fw::IAmdFwVramAccess& vram, allocators::IAllocator& allocator, const MemoryTrainingFacts& facts,
                                        MemoryTrainingPlan* out);

}  // namespace hardware::amd_navi4x
