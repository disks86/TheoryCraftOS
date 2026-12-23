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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kSliceShift = 25, kSliceBits = 0x7;         // FUSE2 27:25 enabled slices
constexpr uint32_t kSubsliceShift = 20, kSubsliceBits = 0xF;   // FUSE2 23:20 disabled subslices
constexpr uint32_t kMediaShift = 18, kMediaBits = 0x3;         // FUSE2 19:18 VDBox/VEBox pairs

uint32_t popcount(uint32_t value) { return static_cast<uint32_t>(__builtin_popcount(value)); }

}  // namespace

uint32_t IntelSklTopology::power_clock_state() const {
  uint32_t value = 0;
  if (slice_power_gating) value |= kRpcsEnable | kRpcsSliceCountRequest | ((slice_count & 0x7u) << kRpcsSliceShift);
  if (subslice_power_gating) value |= kRpcsEnable | kRpcsSubsliceCountRequest | ((subslices_per_slice & 0x7u) << kRpcsSubsliceShift);
  if (eu_power_gating)
    value |= kRpcsEnable | ((eu_per_subslice & 0xFu) << kRpcsEuMaxShift) | ((eu_per_subslice & 0xFu) << kRpcsEuMinShift);
  return value;
}

uint32_t IntelSklTopology::first_slice() const { return slice_mask ? static_cast<uint32_t>(__builtin_ctz(slice_mask)) : 0; }
uint32_t IntelSklTopology::first_subslice() const { return subslice_mask ? static_cast<uint32_t>(__builtin_ctz(subslice_mask)) : 0; }

MemStatus decode_topology(const IntelSklIdentity& identity, uint32_t fuse2, const uint32_t (&eu_disable)[kMaxSlices], IntelSklTopology* out) {
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  if (fuse2 == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  IntelSklTopology t;
  const bool lp = identity.lp();
  // LP parts have one slice and subslice positions 0 to 2; big core up to three slices and positions 0 to 3 (3.2).
  const uint32_t slice_bits = lp ? 0x1u : kSliceBits;
  const uint32_t subslice_bits = lp ? 0x7u : kSubsliceBits;
  t.slice_mask = static_cast<uint8_t>((fuse2 >> kSliceShift) & slice_bits);
  t.subslice_mask = static_cast<uint8_t>(~(fuse2 >> kSubsliceShift) & subslice_bits);
  if (t.slice_mask == 0 || t.subslice_mask == 0) [[unlikely]] return MemStatus::Invalid;
  t.slice_count = popcount(t.slice_mask);
  t.subslices_per_slice = popcount(t.subslice_mask);
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    if ((t.slice_mask & (1u << s)) == 0) continue;
    if (eu_disable[s] == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    for (uint32_t n = 0; n < kMaxSubslices; ++n) {
      if ((t.subslice_mask & (1u << n)) == 0) continue;
      const uint32_t disabled_bits = (eu_disable[s] >> (8 * n)) & 0xFFu;
      const uint32_t eus = kEusPerSubslice - popcount(disabled_bits);
      t.eus[s][n] = static_cast<uint8_t>(eus);
      t.eu_mask[s][n] = static_cast<uint8_t>(~disabled_bits & 0xFFu);
      t.eu_total += eus;
      t.subslice_total += 1;
      t.subslice_7eu[s] = static_cast<uint8_t>(t.subslice_7eu[s] | (eus == 7 ? 1u << n : 0u));
    }
  }
  t.eu_per_subslice = t.subslice_total ? (t.eu_total + t.subslice_total - 1) / t.subslice_total : 0;
  // Capabilities (3.2).
  t.slice_power_gating = !lp && t.slice_count > 1;
  t.subslice_power_gating = lp && t.subslices_per_slice > 1;
  t.eu_power_gating = t.eu_per_subslice > 2;
  t.pooled_eu = lp && t.subslices_per_slice == 3;
  t.min_eu_in_pool = t.pooled_eu ? 9 : 0;
  // Media engines (1.3): the pair field only means something on parts with two VDBox/VEBox pairs.
  const IntelSklFeatures features = features_of(identity);
  t.engines = features.engines;
  t.media_pair_fuse = (fuse2 >> kMediaShift) & kMediaBits;
  if (features.second_vebox) {
    if (t.media_pair_fuse == 3) [[unlikely]] return MemStatus::Invalid;
    if (t.media_pair_fuse == 1) t.engines = static_cast<EngineMask>(t.engines & ~engine_bit(Engine::Vcs0));   // only the second pair
    if (t.media_pair_fuse == 2) t.engines = static_cast<EngineMask>(t.engines & ~engine_bit(Engine::Vcs1));   // only the first pair
  }
  *out = t;
  return MemStatus::Ok;
}

MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, IntelSklTopology* out) {
  uint32_t fuse2 = 0;
  if (!uncore.read32(kFuse2, &fuse2)) [[unlikely]] return MemStatus::NoWake;
  if (fuse2 == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  uint32_t eu_disable[kMaxSlices] = {};
  const uint32_t slices = (fuse2 >> kSliceShift) & (identity.lp() ? 0x1u : kSliceBits);
  for (uint32_t s = 0; s < kMaxSlices; ++s) {
    if ((slices & (1u << s)) == 0) continue;
    if (!uncore.read32(kEuDisable0 + 4 * s, &eu_disable[s])) [[unlikely]] return MemStatus::NoWake;
  }
  return decode_topology(identity, fuse2, eu_disable, out);
}

IntelSklLimits limits_of(const IntelSklIdentity& identity) {
  IntelSklLimits l{};
  l.push_constant_kib = 32;
  l.max_ps_threads_per_psd = 64;
  if (identity.lp()) {
    const bool three = identity.gt == GtSize::Lp3x6;
    l.design_slices = 1;
    l.design_subslices = three ? 3 : 2;
    l.design_eus_per_subslice = 6;
    l.l3_banks = three ? 2 : (identity.broxton() ? 1 : 2);
    l.max_vs_threads = three ? 112 : 56;
    l.max_cs_threads = 36;
    const uint32_t min[4] = {34, 1, 34, 2};
    const uint32_t max3[4] = {704, 256, 416, 256};
    const uint32_t max2[4] = {352, 128, 208, 128};
    for (uint32_t i = 0; i < 4; ++i) {
      l.urb_min[i] = min[i];
      l.urb_max[i] = three ? max3[i] : max2[i];
    }
    return l;
  }
  l.max_vs_threads = 336;
  l.max_cs_threads = 56;
  const uint32_t min[4] = {64, 0, 34, 16};
  const uint32_t max[4] = {1856, 672, 1120, 640};
  for (uint32_t i = 0; i < 4; ++i) {
    l.urb_min[i] = min[i];
    l.urb_max[i] = max[i];
  }
  switch (identity.gt) {
    case GtSize::Gt1:
      l.design_slices = 1, l.design_subslices = 2, l.design_eus_per_subslice = 6, l.l3_banks = 2;
      if (identity.kaby_lake()) l.max_cs_threads = 42;
      l.urb_max[0] = 928;
      if (identity.kaby_lake() || identity.coffee_or_comet()) l.urb_max[3] = 256;
      break;
    case GtSize::Gt1_5:
      l.design_slices = 1, l.design_subslices = 3, l.design_eus_per_subslice = 6, l.l3_banks = 4, l.max_cs_threads = 42;
      break;
    case GtSize::Gt2: l.design_slices = 1, l.design_subslices = 3, l.design_eus_per_subslice = 8, l.l3_banks = 4; break;
    case GtSize::Gt3: l.design_slices = 2, l.design_subslices = 3, l.design_eus_per_subslice = 8, l.l3_banks = 8; break;
    case GtSize::Gt4:
      l.design_slices = 3, l.design_subslices = 3, l.design_eus_per_subslice = 8, l.l3_banks = 12, l.urb_limit_kib = 1008;
      break;
    default: break;
  }
  return l;
}

uint32_t vfe_max_threads(const IntelSklLimits& limits, const IntelSklTopology& topology) {
  const uint32_t threads = limits.max_cs_threads * topology.subslice_total;
  return threads ? threads - 1 : 0;
}

}  // namespace hardware::intel_skl
