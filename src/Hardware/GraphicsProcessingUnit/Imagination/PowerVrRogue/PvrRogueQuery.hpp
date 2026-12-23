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

// What a PowerVR Rogue device reports about itself (docs/Hardware/Imagination/PowerVrRogue.md section 17, DEV_QUERY; section 9, the heaps and the
// static data areas; section 1, the core models), and its IGpuProbe (docs/Hardware/DriverArchitecture.md section 4.1):
//
//   GPU_INFO          the packed BVNC and num_phantoms = ceil(NUM_CLUSTERS / 4)
//   RUNTIME_INFO      PvrRogueDeviceInfo::runtime_info()
//   QUIRKS            PvrRogueDeviceInfo::reported_quirks() (must-have first)
//   ENHANCEMENTS      PvrRogueDeviceInfo::reported_enhancements()
//   HEAP_INFO         {u64 base, u64 size, u32 flags, u32 page_size_log2} per heap ID: the CPU page size; RGNHDR with size 0 unless BRN63142
//   STATIC_DATA_AREAS {u16 usage, u16 heap ID, u32 size, u64 offset}
//
// The two arrays are written as drm_pvr_obj_array elements: element i at i * stride, the first min(stride, native size) bytes of its structure, the
// rest of a larger stride zero-filled (section 17: "the kernel accepts a stride larger or smaller than its own structure size and zero-fills or ignores
// the difference"). A count of 0 asks for the count and the native stride.
//
// The probe: the core model and BVNC as its name ("PowerVR BXS-4-64 (36.53.104.796)"), no video memory of its own (the SoC's memory is shared), no
// temperature (thermal control is left to the SoC, section 15).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::pvr_rogue {

enum class QueryType : uint32_t { GpuInfo = 0, RuntimeInfo = 1, Quirks = 2, Enhancements = 3, HeapInfo = 4, StaticDataAreas = 5 };

struct GpuInfoQuery {
  uint64_t gpu_id = 0;
  uint32_t num_phantoms = 0;
};
[[nodiscard]] GpuInfoQuery query_gpu_info(const Bvnc& bvnc, const PvrRogueDeviceInfo& info);

inline constexpr uint32_t kPageSizeLog2 = 12;   // the CPU page size of every port
struct HeapInfoQuery {
  uint64_t base = 0, size = 0;
  uint32_t flags = 0, page_size_log2 = 0;
};
[[nodiscard]] HeapInfoQuery query_heap(const PvrRogueDeviceInfo& info, HeapId heap);

enum class StaticDataUsage : uint16_t { Eot = 0, Fence = 1, VdmSync = 2, YuvCsc = 3 };
struct StaticDataArea {
  StaticDataUsage usage;
  HeapId heap;
  uint32_t size;
  uint64_t offset;
};
inline constexpr StaticDataArea kStaticDataAreas[] = {
    {StaticDataUsage::Fence, HeapId::General, 128, 0},       {StaticDataUsage::YuvCsc, HeapId::General, 1024, 128},
    {StaticDataUsage::VdmSync, HeapId::PdsCodeData, 128, 0}, {StaticDataUsage::Eot, HeapId::PdsCodeData, 128, 128},
    {StaticDataUsage::VdmSync, HeapId::UscCode, 128, 0},
};

// The uAPI element sizes.
inline constexpr uint32_t kHeapInfoBytes = 24, kStaticDataAreaBytes = 16;

// HEAP_INFO / STATIC_DATA_AREAS into `dest` with `stride`: with *count 0 (or an empty dest) only *count and *stride are set to the device's; otherwise
// *count must be at least the device's (Invalid) and dest must hold *count elements of `stride` bytes (Invalid; a stride of 0 too). On success *count
// is the number written.
[[nodiscard]] GpuStatus encode_heap_info(const PvrRogueDeviceInfo& info, ByteView dest, uint32_t* stride, uint32_t* count);
[[nodiscard]] GpuStatus encode_static_data_areas(ByteView dest, uint32_t* stride, uint32_t* count);

// The Mesa name of a supported core ("BXS-4-64"), or null.
const char* core_model_name(const Bvnc& bvnc);

class PvrRogueGpuProbe final : public IGpuProbe {
 public:
  explicit PvrRogueGpuProbe(PvrRogueDevice& device) : device_(device) {}

  const char* name() const override { return name_.empty() ? "PowerVR Rogue" : name_.c_str(); }
  const char* status() const override;
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override { return device_.started() && !device_.lost(); }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  PvrRogueDevice& device_;
  FixedString<64> name_;
};

}  // namespace hardware::pvr_rogue
