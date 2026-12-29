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

// Firmware services the Linux driver leaves unused (docs/Hardware/Imagination/PowerVrRogue.FirmwareServices.md), the parts that are plain data and rules:
//
//   read_gpu_timer       main document section 6: the 64-bit TIMER read once, and again when bit 63 (a copy of bit 31) differs from bit 31 (the low word
//                        wrapped between the two halves); bits 47:0.
//   time correlation     section 5: K = (256 x 10^6 x 2^20) / core clock in kHz (rounded to the nearest kHz), so that a timer delta d is d x K >> 20 ns;
//                        an entry goes to gpu_util_fwcb.time_corr[(seq + 1) % 256], then a write barrier, then time_corr_seq_count = seq + 1.
//   multicore            section 6: on GPU_MULTICORE_SUPPORT cores MULTICORE_SYSTEM bits 3:0 give the number of cores; core i's registers start at
//                        i << XPU_MAX_REGBANKS_ADDR_WIDTH; MULTICORE_GPU in each bank gives its ID and its PRIMARY, COMPUTE, GEOMETRY, FRAGMENT bits.
//   register config      section 4: the host's copy of the lists and the DDK's rules for them: records are added only while the lists are disabled, at
//                        most 512 in all, in non-decreasing type order, of a type below ALL.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwProtocol.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::pvr_rogue {

// --- TIMER.
inline constexpr uint64_t kTimerValueMask = (uint64_t{1} << 48) - 1;
// True when the two halves of a TIMER read may come from different moments (bit 63 differs from bit 31).
constexpr bool timer_read_torn(uint64_t raw) { return ((raw >> 63) & 1) != ((raw >> 31) & 1); }
uint64_t read_gpu_timer(driver::IRegisterSpace& registers);

// --- Time correlation.
inline constexpr uint32_t kTimeCorrEntries = 256;
// One tick of TIMER is 256 core clocks.
inline constexpr uint32_t kTimerClocksPerTick = 256;
// cr_delta_to_os_delta_kns for a core clock (0 for a clock below 500 Hz, which rounds to 0 kHz).
constexpr uint64_t time_corr_delta_factor(uint32_t core_clock_hz) {
  const uint64_t khz = (uint64_t{core_clock_hz} + 500) / 1000;
  return khz == 0 ? 0 : ((uint64_t{kTimerClocksPerTick} * 1'000'000) << 20) / khz;
}
struct TimeCorrelation {
  uint64_t os_timestamp_ns = 0;
  uint64_t os_mono_timestamp_ns = 0;
  uint64_t cr_timestamp = 0;      // TIMER bits 47:0
  uint32_t core_clock_hz = 0;
};
// Writes the entry into the GPU-utilisation control object and publishes it; returns the new sequence count. False when the object is missing.
[[nodiscard]] bool add_time_correlation(const PvrRogueFwObject& gpu_util, const TimeCorrelation& entry, uint32_t* sequence = nullptr);
// The entry the firmware reads as the latest (index time_corr_seq_count % 256).
TimeCorrelation latest_time_correlation(const PvrRogueFwObject& gpu_util);

// --- Multicore.
inline constexpr uint32_t kMaxMulticoreCores = 8;   // MULTICORE_GPU ID is three bits
struct MulticoreCore {
  uint8_t id = 0;
  bool primary = false, compute = false, geometry = false, fragment = false;
  bool readable = false;   // its register bank lies inside the register window
};
struct MulticoreInfo {
  uint32_t cores = 1;          // MULTICORE_SYSTEM GPU_COUNT (1 on cores without GPU_MULTICORE_SUPPORT: not read)
  uint32_t bank_stride = 0;    // 1 << XPU_MAX_REGBANKS_ADDR_WIDTH
  bool read = false;           // the registers were read (GPU_MULTICORE_SUPPORT)
  MulticoreCore core[kMaxMulticoreCores];
};
enum class MulticoreError : uint8_t { None, NoBankWidth, TooManyCores };
// Reads the multicore registers of a powered core. Without GPU_MULTICORE_SUPPORT: one core, nothing read. NoBankWidth: the feature is present but
// XPU_MAX_REGBANKS_ADDR_WIDTH is missing or too large for a 64-bit offset; TooManyCores: GPU_COUNT above 8 (the ID field cannot name them) or 0.
[[nodiscard]] MulticoreError read_multicore(driver::IRegisterSpace& registers, const PvrRogueDeviceInfo& info, MulticoreInfo* out);

// --- Register-configuration lists (host side).
enum class RegConfigError : uint8_t {
  None,
  Enabled,        // records may be added only while the lists are disabled
  Full,           // 512 records already
  OutOfOrder,     // a type below the last one added
  BadType,        // ALL or above
  NoMemory,
};
const char* reg_config_error_name(RegConfigError error);

class PvrRogueRegConfigLists {
 public:
  explicit PvrRogueRegConfigLists(allocators::IAllocator& allocator) : records_(allocator) {}

  // Checks the rules for one more record (nothing changes).
  [[nodiscard]] RegConfigError check_add(RegConfigType type) const;
  // Takes the record (after the firmware took the ADD command). NoMemory leaves the lists as they were.
  [[nodiscard]] RegConfigError add(RegConfigType type, const RegConfigRecord& record);
  void clear() { records_.clear(); }
  void set_enabled(bool enabled) { enabled_ = enabled; }
  bool enabled() const { return enabled_; }
  uint32_t count() const { return static_cast<uint32_t>(records_.count()); }
  uint32_t count(RegConfigType type) const;

  struct Entry {
    RegConfigType type = RegConfigType::PowerOn;
    RegConfigRecord record;
  };
  ArrayView<const Entry> entries() const { return records_.view(); }

 private:
  List<Entry> records_;
  bool enabled_ = false;
};

}  // namespace hardware::pvr_rogue
