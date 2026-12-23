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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

struct CrystalEntry {
  uint32_t hz;
  uint32_t timestamp_base_ps;
};
// 7.3, indexed by RPM_CONFIG0 bits 5:3; codes 4 to 7 are invalid.
constexpr CrystalEntry kCrystals[8] = {
    {24'000'000, 83'333}, {19'200'000, 52'083}, {38'400'000, 52'083}, {25'000'000, 80'000}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
};

constexpr uint32_t kGeometryDssRegisters[kMaxDssWords] = {reg::kXelpGtGeometryDssEnable, reg::kXe2GtGeometryDss1,
                                                          reg::kXe2GtGeometryDss2, reg::kXe3pXpcGtGeometryDss3};
constexpr uint32_t kComputeDssRegisters[kMaxDssWords] = {reg::kXehpGtComputeDssEnable, reg::kXehpcGtComputeDssEnableExt,
                                                         reg::kXe2GtComputeDss2, reg::kXe3pXpcGtComputeDss3};

constexpr uint32_t dss_words_for(uint16_t graphics_version) { return graphics_version == 3511 ? 4u : 3u; }

EngineId engine_at(EngineId first, uint32_t n) { return static_cast<EngineId>(static_cast<uint32_t>(first) + n); }

}  // namespace

Xe2Clock decode_clock(uint32_t rpm_config0) {
  Xe2Clock clock;
  const uint32_t code = reg::kRpmConfig0CrystalClockFreqMask.take(rpm_config0);
  const CrystalEntry& entry = kCrystals[code & 7u];
  clock.shift = static_cast<uint8_t>(reg::kRpmConfig0CtcShiftParameterMask.take(rpm_config0));
  if (entry.hz == 0) [[unlikely]] return clock;
  clock.valid = true;
  clock.crystal_hz = entry.hz;
  clock.reference_hz = entry.hz >> (3u - clock.shift);
  clock.timestamp_base_ps = entry.timestamp_base_ps;
  return clock;
}

Xe2Clock read_clock(IntelXe2Mmio& mmio, Gt gt) { return decode_clock(mmio.read_gt(gt, reg::kRpmConfig0)); }

uint64_t ticks_to_ns(const Xe2Clock& clock, uint64_t ticks) {
  if (!clock.valid || clock.reference_hz == 0) [[unlikely]] return 0;
  const uint64_t hz = clock.reference_hz;
  // Split so that nothing overflows: (ticks % hz) * 1e9 < 2^26 * 2^30.
  return (ticks / hz) * 1'000'000'000ull + (ticks % hz) * 1'000'000'000ull / hz;
}

uint64_t idle_delay_to_ns(const Xe2Clock& clock, uint32_t units) {
  if (!clock.valid) [[unlikely]] return 0;
  return uint64_t{units} * 8u * clock.timestamp_base_ps / 1000u;
}

uint32_t ns_to_idle_delay(const Xe2Clock& clock, uint64_t ns) {
  if (!clock.valid) [[unlikely]] return 0;
  static constexpr uint32_t kMaxUnits = (1u << 21) - 1;   // RING_IDLEDLY bits 20:0
  const uint64_t unit_ps = uint64_t{8} * clock.timestamp_base_ps;
  if (ns > (~uint64_t{0} - unit_ps) / 1000u) [[unlikely]] return kMaxUnits;
  const uint64_t units = (ns * 1000u + unit_ps - 1) / unit_ps;
  return units > kMaxUnits ? kMaxUnits : static_cast<uint32_t>(units);
}

bool Xe2Topology::has_dss(uint32_t n) const {
  if (n >= 32u * kMaxDssWords) return false;
  return (((geometry_dss[n / 32] | compute_dss[n / 32]) >> (n % 32)) & 1u) != 0;
}

uint32_t Xe2Topology::dss_count() const {
  uint32_t count = 0;
  for (uint32_t w = 0; w < kMaxDssWords; ++w) count += static_cast<uint32_t>(__builtin_popcount(geometry_dss[w] | compute_dss[w]));
  return count;
}

uint32_t Xe2Topology::l3_bank_count() const {
  uint32_t count = 0;
  for (uint32_t word : l3_banks) count += static_cast<uint32_t>(__builtin_popcount(word));
  return count;
}

bool Xe2Topology::lowest_dss(uint32_t* out) const {
  for (uint32_t w = 0; w < kMaxDssWords; ++w) {
    const uint32_t bits = geometry_dss[w] | compute_dss[w];
    if (bits != 0) {
      *out = w * 32u + static_cast<uint32_t>(__builtin_ctz(bits));
      return true;
    }
  }
  return false;
}

bool Xe2Topology::lowest_l3_bank(uint32_t* out) const {
  for (uint32_t w = 0; w < kL3BankWords; ++w) {
    if (l3_banks[w] != 0) {
      *out = w * 32u + static_cast<uint32_t>(__builtin_ctz(l3_banks[w]));
      return true;
    }
  }
  return false;
}

Xe2Topology compute_topology(Gt gt, uint16_t graphics_version, uint16_t media_version, const Xe2Fuses& fuses, bool gsc_firmware) {
  Xe2Topology t;
  t.gt = gt;
  if (gt == Gt::Media) {
    // The media GT has no Xe-cores; from version 30 it reports no L3 banks, and the unit never reads L3 fuses on it.
    const EngineMask allowed = media_ip_engines(media_version);
    EngineMask engines = 0;
    const uint32_t vdbox = reg::kGtVdboxDisableMask.take(fuses.vebox_vdbox);
    const uint32_t vebox = reg::kGtVeboxDisableMask.take(fuses.vebox_vdbox);
    for (uint32_t n = 0; n < 8; ++n) engines |= ((vdbox >> n) & 1u) ? engine_bit(engine_at(EngineId::Vcs0, n)) : 0u;
    for (uint32_t n = 0; n < 4; ++n) engines |= ((vebox >> n) & 1u) ? engine_bit(engine_at(EngineId::Vecs0, n)) : 0u;
    if (gsc_firmware) engines |= engine_bit(EngineId::Gsccs0);
    t.engines = engines & allowed;
    return t;
  }

  t.dss_words = static_cast<uint8_t>(dss_words_for(graphics_version));
  for (uint32_t w = 0; w < t.dss_words; ++w) {
    t.geometry_dss[w] = fuses.geometry_dss[w];
    t.compute_dss[w] = fuses.compute_dss[w];
  }
  t.eu_mask = static_cast<uint8_t>(reg::kXelpEuMask.take(fuses.eu_enable));
  t.node_mask = static_cast<uint16_t>(reg::kXe2NodeEnableMask.take(fuses.mirror_fuse3));

  const uint32_t arch = graphics_version / 100u;
  if (arch == 20) {
    const uint32_t banks = reg::kXe2GtL3ModeMask.take(fuses.mirror_fuse3);
    for (uint32_t k = 0; k < 16; ++k) {
      if ((t.node_mask >> k) & 1u) t.l3_banks[(4 * k) / 32] |= banks << ((4 * k) % 32);
    }
  } else if (arch == 30) {
    for (uint32_t k = 0; k < 16; ++k) {
      if ((t.node_mask >> k) & 1u) t.l3_banks[k] = fuses.l3bank_enable;
    }
  } else {
    t.l3_banks[0] = fuses.l3bank_enable;
  }

  const EngineMask allowed = graphics_ip_engines(graphics_version);
  EngineMask engines = allowed & (engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0));
  if (graphics_version >= 3500) {
    const uint32_t copy = reg::kFuseServiceCopyEnableMask.take(fuses.service_copy_enable);
    for (uint32_t n = 1; n <= 8; ++n) engines |= ((copy >> (n - 1)) & 1u) ? engine_bit(engine_at(EngineId::Bcs0, n)) : 0u;
  } else {
    engines |= engine_bit(EngineId::Bcs8);
  }
  const uint32_t ccs = reg::kCcsEnMask.take(fuses.fuse4);
  for (uint32_t n = 0; n < 4; ++n) engines |= ((ccs >> n) & 1u) ? engine_bit(engine_at(EngineId::Ccs0, n)) : 0u;
  t.engines = engines & allowed;
  t.mid_thread_preemption_fused_off = graphics_version >= 2000 && (fuses.fuse4 & reg::kCfegWmtpDisable) != 0;
  return t;
}

Xe2Fuses read_fuses(IntelXe2Mmio& mmio, Gt gt, uint16_t graphics_version) {
  Xe2Fuses f;
  if (gt == Gt::Media) {
    f.vebox_vdbox = mmio.read_gt(Gt::Media, reg::kGtVeboxVdboxDisable);
    return f;
  }
  const uint32_t words = dss_words_for(graphics_version);
  for (uint32_t w = 0; w < words; ++w) {
    f.geometry_dss[w] = mmio.read32(kGeometryDssRegisters[w]);
    f.compute_dss[w] = mmio.read32(kComputeDssRegisters[w]);
  }
  f.eu_enable = mmio.read32(reg::kXelpEuEnable);
  f.mirror_fuse3 = mmio.read32(reg::kMirrorFuse3);
  if (graphics_version >= 3000) f.l3bank_enable = mmio.read32(reg::kMirrorL3bankEnable);
  f.fuse4 = mmio.read32(reg::kXehpFuse4);
  if (graphics_version >= 3500) f.service_copy_enable = mmio.read32(reg::kServiceCopyEnable);
  return f;
}

void disable_gsc_interrupts(IntelXe2Mmio& mmio) {
  mmio.write32(reg::kGunitGscIntrEnable, 0);
  mmio.write32(reg::kGunitGscIntrMask, 0xFFFFFFFFu);
}

uint32_t dss_per_group(uint32_t max_subslices, uint32_t max_slices) {
  if (max_subslices == 0 || max_slices == 0) return 4;
  return (max_subslices + max_slices - 1) / max_slices;
}

Xe2SteerTargets compute_steer_targets(const Xe2Topology& topology, uint16_t media_version, uint32_t per_group) {
  Xe2SteerTargets targets;
  const uint32_t n = per_group == 0 ? 4u : per_group;
  targets.dss_per_group = n;
  auto set = [&](SteerUnit unit, uint32_t group, uint32_t instance) {
    targets.unit[static_cast<uint32_t>(unit)] = {static_cast<uint8_t>(group), static_cast<uint8_t>(instance)};
  };
  set(SteerUnit::Gam1, 1, 0);
  if (topology.gt == Gt::Media) {
    EngineMask first = engine_bit(EngineId::Vcs0) | engine_bit(EngineId::Vecs0);
    if (media_version >= 3500) first |= engine_bit(EngineId::Vcs1) | engine_bit(EngineId::Vecs1);
    set(SteerUnit::Gpmxmt, (topology.engines & first) != 0 ? 0u : 1u, 0);
    return targets;
  }
  uint32_t d = 0;
  if (topology.lowest_dss(&d)) set(SteerUnit::Dss, d / n, d % n);
  uint32_t b = 0;
  if (topology.lowest_l3_bank(&b)) {
    set(SteerUnit::L3Bank, b / 4, b % 4);
    const uint32_t k = b / 4;
    set(SteerUnit::Node, k >> 1, k & 1u);
  }
  if (topology.node_mask != 0) {
    const uint32_t s = static_cast<uint32_t>(__builtin_ctz(topology.node_mask));
    set(SteerUnit::SqidiPsmi, s >> 1, s & 1u);
  }
  return targets;
}

CcsModeResult compute_ccs_mode(EngineMask compute_engines, uint32_t k) {
  CcsModeResult r;
  uint8_t instances[4] = {};
  uint32_t count = 0;
  for (uint32_t n = 0; n < 4; ++n) {
    if (compute_engines & engine_bit(engine_at(EngineId::Ccs0, n))) instances[count++] = static_cast<uint8_t>(n);
  }
  r.cslices = count;
  if (count == 0 || k == 0 || k > count || count % k != 0) [[unlikely]] return r;
  uint32_t mode = 0xFFF;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t cslice = instances[i];
    const uint32_t owner = instances[i % k];
    mode = (mode & ~(reg::kCcsModeCsliceMask << (3 * cslice))) | (owner << (3 * cslice));
  }
  for (uint32_t i = 0; i < k; ++i) r.exposed |= engine_bit(engine_at(EngineId::Ccs0, instances[i]));
  r.ccs_mode = mode;
  r.ok = true;
  return r;
}

bool program_ccs_mode(IntelXe2Mmio& mmio, const CcsModeResult& mode, uint16_t graphics_version) {
  if (!mode.ok) [[unlikely]] return false;
  mmio.write32(reg::kCcsMode, mode.ccs_mode);
  if (graphics_version < 3500) mmio.write32(reg::kRcuMode, (reg::kRcuModeFixedSliceCcsMode << 16) | reg::kRcuModeFixedSliceCcsMode);
  return true;
}

}  // namespace hardware::intel_xe2
