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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// GEN8_FUSE2: bits 27:25 slice enable, bits 23:21 subslice disable (the same for every slice).
constexpr uint32_t kFuse2SliceShift = 25, kFuse2SubsliceShift = 21;
// CHV_FUSE_GT: bits 10, 11 subslice 0 / 1 disabled; EU rows of four bits from bit 16.
constexpr uint32_t kChvSubslice0Disabled = 1u << 10, kChvSubslice1Disabled = 1u << 11;

void summarize(Gen8Topology& t) {
  t.slices = t.subslices = t.eus = 0;
  t.max_subslices_per_slice = t.max_eus_per_subslice = 0;
  t.uniform = true;
  int32_t first_count = -1;
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    if ((t.slice_mask & (1u << s)) == 0) continue;
    ++t.slices;
    const uint32_t ss = static_cast<uint32_t>(__builtin_popcount(t.subslice_mask[s]));
    t.subslices += ss;
    t.max_subslices_per_slice = ss > t.max_subslices_per_slice ? ss : t.max_subslices_per_slice;
    for (uint32_t n = 0; n < kMaxSubslicesPerSlice; ++n) {
      if ((t.subslice_mask[s] & (1u << n)) == 0) continue;
      const uint32_t eus = static_cast<uint32_t>(__builtin_popcount(t.eu_mask[s][n]));
      t.eus += eus;
      t.max_eus_per_subslice = eus > t.max_eus_per_subslice ? eus : t.max_eus_per_subslice;
      if (first_count < 0) first_count = static_cast<int32_t>(eus);
      t.uniform = t.uniform && static_cast<int32_t>(eus) == first_count;
    }
  }
}

}  // namespace

MemStatus decode_broadwell(uint32_t fuse2, uint32_t eu_disable0, uint32_t eu_disable1, uint32_t eu_disable2, Gen8Topology* out) {
  if (fuse2 == kAllOnes || eu_disable0 == kAllOnes || eu_disable1 == kAllOnes || eu_disable2 == kAllOnes) [[unlikely]] return MemStatus::Dead;
  Gen8Topology t;
  t.slice_mask = static_cast<uint8_t>((fuse2 >> kFuse2SliceShift) & 0x7u);
  const uint8_t subslices = static_cast<uint8_t>(~(fuse2 >> kFuse2SubsliceShift) & 0x7u);
  // The 24-bit EU disable field of each slice, 8 bits per subslice, subslice 0 lowest (5.9).
  const uint32_t disable[kMaxSlices] = {
      eu_disable0 & 0xFFFFFFu,
      (eu_disable0 >> 24) | ((eu_disable1 & 0xFFFFu) << 8),
      (eu_disable1 >> 16) | ((eu_disable2 & 0xFFu) << 16),
  };
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    if ((t.slice_mask & (1u << s)) == 0) continue;
    uint8_t present = 0;
    for (uint32_t n = 0; n < kMaxSubslicesPerSlice; ++n) {
      if ((subslices & (1u << n)) == 0) continue;
      const uint8_t eus = static_cast<uint8_t>(~(disable[s] >> (8 * n)) & 0xFFu);
      t.eu_mask[s][n] = eus;
      // A subslice whose every EU is fused off is not counted as present.
      present |= static_cast<uint8_t>(eus != 0 ? (1u << n) : 0u);
    }
    t.subslice_mask[s] = present;
  }
  summarize(t);
  if (t.slices == 0 || t.subslices == 0 || t.eus == 0) [[unlikely]] return MemStatus::Invalid;
  t.slice_power_gating = t.slices > 1;
  *out = t;
  return MemStatus::Ok;
}

MemStatus decode_cherryview(uint32_t fuse, Gen8Topology* out) {
  if (fuse == kAllOnes) [[unlikely]] return MemStatus::Dead;
  Gen8Topology t;
  t.slice_mask = 1;
  const bool disabled[2] = {(fuse & kChvSubslice0Disabled) != 0, (fuse & kChvSubslice1Disabled) != 0};
  uint8_t present = 0;
  for (uint32_t n = 0; n < 2; ++n) {
    if (disabled[n]) continue;
    // Two rows of four EUs: subslice 0 rows at bits 19:16 and 23:20, subslice 1 at 27:24 and 31:28.
    const uint32_t rows = (fuse >> (16 + 8 * n)) & 0xFFu;
    const uint8_t eus = static_cast<uint8_t>(~rows & 0xFFu);
    t.eu_mask[0][n] = eus;
    present |= static_cast<uint8_t>(eus != 0 ? (1u << n) : 0u);
  }
  t.subslice_mask[0] = present;
  summarize(t);
  if (t.subslices == 0 || t.eus == 0) [[unlikely]] return MemStatus::Invalid;
  t.subslice_power_gating = t.subslices == 2;
  t.eu_power_gating = t.max_eus_per_subslice > 2;
  *out = t;
  return MemStatus::Ok;
}

MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, Gen8Topology* out) {
  if (device.platform == Gen8Platform::Cherryview) {
    uint32_t fuse = 0;
    if (!uncore.read32(reg::kChvFuseGt, &fuse)) [[unlikely]] return MemStatus::NoWake;
    return decode_cherryview(fuse, out);
  }
  uint32_t v[4] = {};
  const uint32_t offsets[4] = {reg::kGen8Fuse2, reg::kGen8EuDisable0, reg::kGen8EuDisable1, reg::kGen8EuDisable2};
  for (uint32_t i = 0; i < 4; ++i)
    if (!uncore.read32(offsets[i], &v[i])) [[unlikely]] return MemStatus::NoWake;
  uint32_t edram = 0;
  if (!uncore.read32(hw::kHswEdramCap, &edram)) [[unlikely]] return MemStatus::NoWake;
  if (edram == kAllOnes) [[unlikely]] return MemStatus::Dead;
  Gen8Topology t;
  const MemStatus status = decode_broadwell(v[0], v[1], v[2], v[3], &t);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  t.has_edram = (edram & hw::kEdramPresent) != 0;
  *out = t;
  return MemStatus::Ok;
}

MemStatus encode_power_clock_state(const Gen8Topology& topology, const Gen8PowerClockRequest& request, uint32_t* value) {
  constexpr uint32_t kEnable = 1u << 31, kSliceEnable = 1u << 18, kSubsliceEnable = 1u << 11;
  const bool any = request.slices != 0 || request.subslices != 0 || request.min_eus != 0 || request.max_eus != 0;
  if (!any) {
    *value = 0;
    return MemStatus::Ok;
  }
  if (request.slices > topology.slices || request.slices > 7) [[unlikely]] return MemStatus::BadArgument;
  if (request.subslices > topology.max_subslices_per_slice || request.subslices > 7) [[unlikely]] return MemStatus::BadArgument;
  if (request.min_eus > request.max_eus || request.max_eus > topology.max_eus_per_subslice || request.max_eus > 15) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t v = kEnable;
  if (request.slices != 0) v |= kSliceEnable | (request.slices << 15);
  if (request.subslices != 0) v |= kSubsliceEnable | (request.subslices << 8);
  v |= (request.max_eus << 4) | request.min_eus;
  *value = v;
  return MemStatus::Ok;
}

uint32_t compute_threads_per_subslice(const Gen8DeviceInfo& device, const Gen8Topology& topology, Gen8ComputeThreadPolicy policy) {
  const uint32_t base = gen8_limits(device).max_cs_threads_per_subslice;
  if (device.platform != Gen8Platform::Cherryview || policy == Gen8ComputeThreadPolicy::Mainline) return base;
  const uint32_t from_topology = topology.max_eus_per_subslice * 7;
  return from_topology > base ? from_topology : base;
}

Gen8ThreadFields thread_fields(const Gen8Limits& limits) {
  Gen8ThreadFields f{};
  f.vs = limits.max_vs_threads - 1;
  f.hs = limits.max_hs_threads - 1;
  f.ds = limits.max_ds_threads - 1;
  f.gs = limits.max_gs_threads / 2 - 1;
  f.ps_per_psd = limits.max_threads_per_psd - 2;
  return f;
}

uint32_t vfe_max_threads(uint32_t threads_per_subslice, const Gen8Topology& topology) {
  const uint32_t total = threads_per_subslice * topology.subslices;
  return total == 0 ? 0 : total - 1;
}

}  // namespace hardware::intel_gen8
