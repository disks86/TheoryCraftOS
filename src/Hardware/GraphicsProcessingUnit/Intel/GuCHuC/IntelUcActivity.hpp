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

// Engine activity ("busyness") kept by the GuC (docs/Hardware/Intel/GuCHuC.md 15.4): the metadata and activity buffers registered with
// SET_DEVICE_ENGINE_ACTIVITY_BUFFER (or, per function, SET_FUNCTION_ENGINE_ACTIVITY_BUFFER), and the arithmetic that turns them into active
// and total time: the change numbers, the running engine's open interval against the GPM timestamp (MISC_STATUS_0 shifted by RPM_CONFIG0's
// CTC shift), and the quanta ratio.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kUcActivityMetadataBytes = 16;
inline constexpr uint32_t kUcActivityEntryBytes = 16;
inline constexpr uint32_t kUcActivityClasses = 16, kUcActivityInstances = 32;
inline constexpr uint32_t kUcActivityBytes = kUcActivityClasses * kUcActivityInstances * kUcActivityEntryBytes;   // 8 KiB per function
inline constexpr uint32_t kUcQuantaRatioFull = 0x8000;
inline constexpr uint32_t kUcMiscStatus0 = 0xA500, kUcRpmConfig0 = 0xD00;
inline constexpr uint32_t kUcMaxActivityFunctions = 64;

// The GPM timestamp xe compares last_update_tick with: MISC_STATUS_0 (two 32-bit reads, low then high) >> (3 - RPM_CONFIG0[2:1]).
uint64_t uc_gpm_timestamp(driver::IRegisterSpace& gt);

struct UcActivitySample {
  uint64_t active_ticks = 0;   // including the open interval of a running engine
  bool running = false;
  uint32_t quanta_ratio = 0;
};

enum class UcActivityStatus : uint8_t { Ok, OutOfMemory, Transport, BadArgument, NotEnabled };

class UcEngineActivity {
 public:
  UcEngineActivity(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top) : ct_(ct), ggtt_(ggtt), floor_(ggtt_floor), top_(ggtt_top) {}

  // Allocates the buffers (first time) and registers them. `functions` 0: the device-wide buffer (0x550C); n > 0: n functions (PF and
  // VFs, 0x550D), each with its own metadata and activity array.
  [[nodiscard]] UcActivityStatus enable(uint32_t functions = 0);
  void release();

  // One engine's activity for `function` (0 on the device-wide buffer). `gpm_now` is uc_gpm_timestamp(); only its low 32 bits count.
  [[nodiscard]] UcActivityStatus sample(uint32_t function, uint8_t guc_class, uint8_t logical_instance, uint64_t gpm_now, UcActivitySample* out);
  // The engine's "total" time in ticks for `elapsed_ns` of CPU time: elapsed x quanta_ratio / 32768, in ticks of the GuC TSC.
  [[nodiscard]] UcActivityStatus total_ticks(uint32_t function, uint8_t guc_class, uint8_t logical_instance, uint64_t elapsed_ns, uint64_t* ticks);
  // Ticks to nanoseconds with the metadata's TSC frequency (0 while the GuC has not filled it).
  uint64_t ticks_to_ns(uint32_t function, uint64_t ticks);
  uint32_t tsc_frequency_hz(uint32_t function);
  uint64_t metadata_ggtt() const { return memory_.ggtt(); }
  uint64_t activity_ggtt() const { return memory_.ggtt() + activity_offset_; }

 private:
  struct Cached {
    uint32_t seen_global = 0;           // global_change_num when the entry was read (0: never)
    uint16_t change_num = 0, quanta_ratio = 0;
    uint32_t last_update_tick = 0;
    uint64_t active_ticks = 0;
  };
  [[nodiscard]] bool locate(uint32_t function, uint8_t guc_class, uint8_t instance, uint32_t* entry_dword) const;
  // The entry as it is now (function 0: from the cache unless global_change_num moved).
  [[nodiscard]] Cached read_locked(uint32_t function, uint32_t entry_dword, uint32_t index);

  UcCtChannel& ct_;
  IUcGgtt& ggtt_;
  const uint64_t floor_, top_;
  UcGgttAllocation memory_;
  UcSharedDwords words_;
  uint32_t functions_ = 0;            // functions in the buffer (1 for the device-wide one)
  uint32_t activity_offset_ = 0;
  bool enabled_ = false;
  kernel::Mutex mutex_;
  Cached cache_[kUcActivityClasses * kUcActivityInstances];   // the device-wide buffer's (function 0) entries; others are read directly
};

}  // namespace hardware::intel_uc
