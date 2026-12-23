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

// GDDR6 memory training through the PSP (docs/Hardware/AMD/FirmwarePspSmu.md section 8.11, 7.2 step 1): the operation rules, the save and
// restore of the VRAM the memory BIST overwrites around a long training, the training data copied between VRAM and the driver's cache, and
// the bootloader command (AmdFwPsp::memory_training_command).
//
// The document places the training data area "near the top of VRAM" without an exact offset and does not lay out the PSP-to-host header
// (where the cache signature 0x54534942 sits): the caller (the family unit, which reserves the area) passes the area's VRAM offset and the
// three validity answers. CPU access to VRAM outside the unit's own GPU buffers goes through IAmdFwVramAccess (integration request R2).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// Training operations (8.11), a bit mask.
inline constexpr uint32_t kTrainLong = 1, kTrainSave = 2, kTrainRestore = 4, kTrainShort = 8;
inline constexpr uint32_t kTrainingCacheSignature = 0x54534942;   // "BIST"
// GDDR6 training data: 0x1000 bytes at offset 0x8000 of the training data area.
inline constexpr uint64_t kGddr6TrainingDataOffset = 0x8000, kGddr6TrainingDataBytes = 0x1000;
// The memory BIST of a long training overwrites the lowest 32 MiB of VRAM.
inline constexpr uint64_t kTrainingBistBytes = 0x2000000;

// What the caller knows about the cached and the PSP-to-host training data.
struct TrainingCacheState {
  bool cache_signature_valid = false;   // the driver's cache carries the signature 0x54534942
  bool p2c_header_valid = false;        // the PSP-to-host header in the training area is valid
  bool p2c_matches_cache = false;       // ... and describes the same data as the cache
};

// The operations to run for `requested`, after the rules of 8.11 in their order: SHORT implies RESTORE; RESTORE without a valid cache
// signature implies SAVE; a valid PSP-to-host header whose cache does not match implies SAVE; SAVE without a valid header implies LONG;
// LONG clears SHORT and sets SAVE. Bits outside the four operations are dropped.
[[nodiscard]] uint32_t memory_training_operations(uint32_t requested, const TrainingCacheState& state);

// CPU access to VRAM by offset (the family unit maps the visible aperture). False: the range is not reachable.
class IAmdFwVramAccess {
 public:
  [[nodiscard]] virtual bool read_vram(uint64_t offset, ByteView out) = 0;
  [[nodiscard]] virtual bool write_vram(uint64_t offset, ConstByteView in) = 0;

 protected:
  constexpr IAmdFwVramAccess() = default;
  ~IAmdFwVramAccess() = default;
};

enum class TrainingStep : uint8_t { None, Arguments, Restore, BistSave, Command, BistRestore, Save };

class AmdFwMemoryTraining {
 public:
  AmdFwMemoryTraining(AmdFwPsp& psp, IAmdFwDevice& device, IAmdFwVramAccess& vram) : psp_(psp), device_(device), vram_(vram) {}
  AmdFwMemoryTraining(const AmdFwMemoryTraining&) = delete;
  AmdFwMemoryTraining& operator=(const AmdFwMemoryTraining&) = delete;

  // Runs `operations` (from memory_training_operations) with the training data area at VRAM offset `area_offset` (1 MiB aligned, inside
  // usable VRAM) and the driver's cache of the training data (`cache`, at least 0x1000 bytes, needed when SAVE or RESTORE is set):
  //   RESTORE (without LONG): the cache is written to the area's training data.
  //   LONG: the lowest 32 MiB of VRAM are copied into a GTT buffer, the long training runs, and they are written back (also when the
  //         training failed); the buffer is given back.
  //   SHORT (without LONG): the short training runs.
  //   SAVE: after a training that succeeded, the area's training data is copied into the cache.
  // An empty operation mask does nothing and returns Ok. failed_step() names the step of the last failure.
  [[nodiscard]] PspStatus run(uint64_t area_offset, uint32_t operations, ByteView cache);
  TrainingStep failed_step() const { return failed_step_; }

 private:
  PspStatus fail(TrainingStep step, PspStatus status) {
    failed_step_ = step;
    return status;
  }

  AmdFwPsp& psp_;
  IAmdFwDevice& device_;
  IAmdFwVramAccess& vram_;
  TrainingStep failed_step_ = TrainingStep::None;
};

}  // namespace hardware::amd_fw
