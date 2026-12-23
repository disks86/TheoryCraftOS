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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t popcount32(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

// The engines each GT of a platform can have before the fuses remove some (1.4, 3.3).
constexpr uint8_t kDg2Video = 0xFF, kDg2VideoEnhance = 0x0F;
constexpr uint8_t kMtlMediaVideo = 0x05, kMtlMediaVideoEnhance = 0x01;   // VCS0, VCS2, VECS0

}  // namespace

XeHpgStatus decode_topology(const XeHpgIdentity& identity, GtKind gt, const FuseRegisters& fuses, bool gsc_firmware, XeHpgTopology* out) {
  *out = XeHpgTopology{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool mtl = identity.mtl_class();
  if (gt == GtKind::Media && !mtl) [[unlikely]] return XeHpgStatus::BadArgument;   // DG2 has a single GT (3.3)
  XeHpgTopology t;
  t.gt = gt;
  // Step 1: the video engines. The register holds enables on this family.
  const uint32_t video_fuse = reg::kGtVeboxVdboxDisable_GtVdboxDisableMask.take(fuses.vebox_vdbox);
  const uint32_t vebox_fuse = reg::kGtVeboxVdboxDisable_GtVeboxDisableMask.take(fuses.vebox_vdbox);
  if (gt == GtKind::Media) {
    t.engines.video = static_cast<uint16_t>(video_fuse & kMtlMediaVideo);
    t.engines.video_enhance = static_cast<uint16_t>(vebox_fuse & kMtlMediaVideoEnhance);
    t.engines.gsc = gsc_firmware;   // step 6
    *out = t;
    return XeHpgStatus::Ok;
  }
  if (!mtl) {   // DG2: the media engines sit in the one GT
    t.engines.video = static_cast<uint16_t>(video_fuse & kDg2Video);
    t.engines.video_enhance = static_cast<uint16_t>(vebox_fuse & kDg2VideoEnhance);
  }
  t.engines.render = 1;
  t.engines.copy = 1;
  // Step 2: DSS masks.
  t.geometry_dss = fuses.geometry_dss;
  t.compute_dss = fuses.compute_dss;
  t.dss_count = popcount32(t.dss_mask());
  if (t.dss_count == 0) [[unlikely]] return XeHpgStatus::Invalid;
  // Step 3: EUs per DSS, each fuse bit standing for a pair.
  const uint32_t eu = reg::kXelpEuEnable_XelpEuMask.take(fuses.eu_enable);
  t.eus_per_dss = 2 * popcount32(eu);
  for (uint32_t bit = 0; bit < 8; ++bit) {
    const uint32_t pair = ((eu >> bit) & 1u) * 3u;
    t.eu_mask = static_cast<uint16_t>(t.eu_mask | (pair << (2 * bit)));
  }
  // Step 4: L3 banks.
  t.meml3 = reg::kMirrorFuse3_Meml3EnMask.take(fuses.mirror_fuse3);
  if (!mtl) {
    for (uint32_t i = 0; i < 4; ++i) {
      if ((t.meml3 >> i) & 1u) t.l3_bank_mask |= uint64_t{0xFF} << (8 * i);
    }
  } else {
    t.l3_exclusion = (fuses.fuse4 >> 4) & 7u;
    uint64_t pattern = 0;
    for (uint32_t j = 0; j < 3; ++j) {
      if ((t.l3_exclusion >> j) & 1u) pattern |= uint64_t{3} << (2 * j);
    }
    for (uint32_t i = 0; i < 4; ++i) {
      if ((t.meml3 >> i) & 1u) t.l3_bank_mask |= pattern << (4 * i);
    }
  }
  // Step 5: compute engines. With more than one CCS, CCSn exists only if quadrant n of the DSS mask has a DSS.
  const XeHpgFacts& f = facts(identity.family());
  if (f.compute_engines > 1) {
    for (uint32_t n = 0; n < f.compute_engines && n < 4; ++n) {
      if (((t.dss_mask() >> (8 * n)) & 0xFFu) != 0) t.engines.compute = static_cast<uint16_t>(t.engines.compute | (1u << n));
    }
  } else {
    t.engines.compute = 1;
  }
  *out = t;
  return XeHpgStatus::Ok;
}

XeHpgStatus read_fuses(intel_mem::IntelMemUncore& uncore, GtKind gt, FuseRegisters* out) {
  *out = FuseRegisters{};
  FuseRegisters f;
  // The media GT: the uncore moves 0x9140 to 0x389140 itself (offsets below 0x40000).
  if (!uncore.read32(reg::kGtVeboxVdboxDisable, &f.vebox_vdbox)) [[unlikely]] return XeHpgStatus::NoWake;
  if (gt == GtKind::Media) {
    if (f.vebox_vdbox == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
    *out = f;
    return XeHpgStatus::Ok;
  }
  if (!uncore.read32(reg::kXelpGtGeometryDssEnable, &f.geometry_dss) || !uncore.read32(reg::kXehpGtComputeDssEnable, &f.compute_dss) ||
      !uncore.read32(reg::kXelpEuEnable, &f.eu_enable) || !uncore.read32(reg::kMirrorFuse3, &f.mirror_fuse3) ||
      !uncore.read32(reg::kXehpFuse4, &f.fuse4)) [[unlikely]] {
    return XeHpgStatus::NoWake;
  }
  const uint32_t all = f.vebox_vdbox & f.geometry_dss & f.compute_dss & f.eu_enable & f.mirror_fuse3 & f.fuse4;
  if (all == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  *out = f;
  return XeHpgStatus::Ok;
}

void set_dss_per_group(XeHpgTopology* topology, uint32_t max_subslices, uint32_t max_slices) {
  if (max_subslices == 0 || max_slices == 0 || max_subslices % max_slices != 0) return;
  const uint32_t per_group = max_subslices / max_slices;
  if (per_group == 0 || per_group > 32) return;
  topology->dss_per_group = per_group;
}

const char* mcr_type_name(McrType type) {
  switch (type) {
    case McrType::None: return "plain";
    case McrType::Implicit: return "implicit";
    case McrType::Instance0: return "instance0";
    case McrType::L3Bank: return "l3bank";
    case McrType::Mslice: return "mslice";
    case McrType::Lncf: return "lncf";
    case McrType::Dss: return "dss";
    case McrType::Oaddrm: return "oaddrm";
  }
  return "?";
}

namespace {

// 6.3, DG2 / ATS-M. The implicit ranges come first: where they overlap a replicated range (0xf000-0xffff inside MSLICE 0xe900-0xffff)
// they are the ones the hardware steers by itself.
constexpr McrRange kDg2Ranges[] = {
    {0x0b00, 0x0bff, McrType::Implicit},   {0x1000, 0x1fff, McrType::Implicit},   {0x4000, 0x4aff, McrType::Implicit},
    {0x8700, 0x87ff, McrType::Implicit},   {0xc800, 0xcfff, McrType::Implicit},   {0xf000, 0xffff, McrType::Implicit},
    {0x8c80, 0x8cff, McrType::L3Bank},     {0xb100, 0xb3ff, McrType::L3Bank},
    {0xdd00, 0xddff, McrType::Mslice},     {0xe900, 0xffff, McrType::Mslice},
    {0xb000, 0xb0ff, McrType::Lncf},       {0xd880, 0xd8ff, McrType::Lncf},
    {0x5200, 0x52ff, McrType::Dss},        {0x5400, 0x7fff, McrType::Dss},        {0x8140, 0x815f, McrType::Dss},
    {0x8d00, 0x8dff, McrType::Dss},        {0x94d0, 0x955f, McrType::Dss},        {0x9680, 0x96ff, McrType::Dss},
    {0xd800, 0xd87f, McrType::Dss},        {0xdc00, 0xdcff, McrType::Dss},        {0xde80, 0xe8ff, McrType::Dss},
    {0x17000, 0x17fff, McrType::Dss},      {0x24a00, 0x24a7f, McrType::Dss},
};

// 6.3, primary GT of Meteor Lake / Arrow Lake.
constexpr McrRange kMtlPrimaryRanges[] = {
    {0x0b00, 0x0bff, McrType::Instance0},  {0x1000, 0x1fff, McrType::Instance0},  {0x4000, 0x48ff, McrType::Instance0},
    {0x8700, 0x87ff, McrType::Instance0},  {0xb000, 0xb0ff, McrType::Instance0},  {0xc800, 0xcfff, McrType::Instance0},
    {0xd880, 0xd8ff, McrType::Instance0},  {0xdd00, 0xddff, McrType::Instance0},
    {0xb100, 0xb3ff, McrType::L3Bank},
    {0x5200, 0x52ff, McrType::Dss},        {0x5500, 0x7fff, McrType::Dss},        {0x8140, 0x815f, McrType::Dss},
    {0x94d0, 0x955f, McrType::Dss},        {0x9680, 0x96ff, McrType::Dss},        {0xd800, 0xd87f, McrType::Dss},
    {0xdc00, 0xdcff, McrType::Dss},        {0xde80, 0xe8ff, McrType::Dss},
};

// 6.3, media GT of Meteor Lake / Arrow Lake (offsets with the 0x380000 of the media GT, as the document gives them).
constexpr McrRange kMtlMediaRanges[] = {
    {0x393200, 0x39323f, McrType::Oaddrm},
    {0x393400, 0x3934ff, McrType::Oaddrm},
};

template <uint32_t N>
McrType find_type(const McrRange (&ranges)[N], uint32_t offset) {
  for (const McrRange& r : ranges) {
    if (offset - r.first <= r.last - r.first) return r.type;   // first <= offset <= last, in one unsigned compare
  }
  return McrType::None;
}

bool lowest_bit(uint64_t mask, uint32_t* bit) {
  if (mask == 0) return false;
  *bit = static_cast<uint32_t>(__builtin_ctzll(mask));
  return true;
}

}  // namespace

McrType mcr_type(const XeHpgIdentity& identity, GtKind gt, uint32_t offset) {
  if (!identity.valid()) return McrType::None;
  if (identity.dg2_class()) return find_type(kDg2Ranges, offset);
  if (gt == GtKind::Media) {
    const uint32_t absolute = offset < intel_mem::kMediaGtOffset ? offset + intel_mem::kMediaGtOffset : offset;
    return find_type(kMtlMediaRanges, absolute);
  }
  return find_type(kMtlPrimaryRanges, offset);
}

bool steer_target(const XeHpgIdentity& identity, const XeHpgTopology& topology, McrType type, SteerTarget* out) {
  *out = SteerTarget{};
  uint32_t bit = 0;
  switch (type) {
    case McrType::None:
    case McrType::Implicit: return false;
    case McrType::Instance0: return true;
    case McrType::Dss: {
      if (!lowest_bit(topology.dss_mask(), &bit)) return false;
      const uint32_t per_group = topology.dss_per_group ? topology.dss_per_group : 4;
      out->group = bit / per_group;
      out->instance = bit % per_group;
      return true;
    }
    case McrType::L3Bank:
      if (!lowest_bit(topology.meml3, &bit)) return false;
      if (identity.dg2_class()) {
        const uint32_t bank = bit * 8;
        out->group = (bank >> 2) & 7u;
        out->instance = bank & 3u;
      } else {
        out->group = bit;
        out->instance = (topology.l3_exclusion & 1u) ? 0 : 2;
      }
      return true;
    case McrType::Mslice:
      if (!lowest_bit(topology.meml3, &bit)) return false;
      out->group = bit;
      return true;
    case McrType::Lncf:
      if (!lowest_bit(topology.meml3, &bit)) return false;
      out->group = bit * 2;
      return true;
    case McrType::Oaddrm:
      out->group = (topology.engines.video & 1u) || (topology.engines.video_enhance & 1u) ? 0 : 1;
      return true;
  }
  return false;
}

ArrayView<const McrRange> mcr_ranges(const XeHpgIdentity& identity, GtKind gt) {
  if (!identity.valid()) return ArrayView<const McrRange>();
  if (identity.dg2_class()) return ArrayView<const McrRange>(kDg2Ranges, sizeof(kDg2Ranges) / sizeof(kDg2Ranges[0]));
  if (gt == GtKind::Media) return ArrayView<const McrRange>(kMtlMediaRanges, sizeof(kMtlMediaRanges) / sizeof(kMtlMediaRanges[0]));
  return ArrayView<const McrRange>(kMtlPrimaryRanges, sizeof(kMtlPrimaryRanges) / sizeof(kMtlPrimaryRanges[0]));
}

XeHpgStatus check_steering(const XeHpgIdentity& identity, GtKind gt, const XeHpgTopology& topology, const intel_mem::IntelMemMcr& mcr,
                           XeHpgSteeringCheck* out) {
  *out = XeHpgSteeringCheck{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const ArrayView<const McrRange> ranges = mcr_ranges(identity, gt);
  for (const McrRange& r : ranges) {
    const uint32_t probes[3] = {r.first, r.first + (r.last - r.first) / 2u, r.last};
    for (uint32_t absolute : probes) {
      // The GT-relative offset IntelMemMcr takes (its uncore adds the media GT's 0x380000).
      const uint32_t offset = gt == GtKind::Media && absolute >= intel_mem::kMediaGtOffset ? absolute - intel_mem::kMediaGtOffset : absolute;
      const McrType type = mcr_type(identity, gt, offset);   // the overlap rule decides, not the row
      SteerTarget expected;
      const bool replicated = type != McrType::None && type != McrType::Implicit;
      const bool expect = steer_target(identity, topology, type, &expected);
      SteerTarget got;
      intel_mem::MemStatus status = intel_mem::MemStatus::Ok;
      const bool steered = mcr.read_target(offset, &got.group, &got.instance, &status);
      ++out->checked;
      if (replicated && !expect) {
        // No live instance: IntelMemMcr must refuse it too (Invalid), or the difference counts.
        ++out->no_instance;
        if (status != intel_mem::MemStatus::Ok) continue;
      }
      const bool got_steered = steered && status == intel_mem::MemStatus::Ok;
      const bool same = expect == got_steered && (!expect || (expected.group == got.group && expected.instance == got.instance));
      if (same) continue;
      if (out->mismatches < XeHpgSteeringCheck::kKept) {
        XeHpgSteeringMismatch& kept = out->kept[out->mismatches];
        kept.offset = offset;
        kept.type = type;
        kept.expected_steered = expect;
        kept.got_steered = got_steered;
        kept.expected = expected;
        kept.got = got;
      }
      ++out->mismatches;
    }
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus read_mcr(const XeHpgIdentity& identity, GtKind gt, const XeHpgTopology& topology, intel_mem::IntelMemUncore& uncore,
                     intel_mem::IntelMemMcr& mcr, uint32_t offset, uint32_t* value) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const McrType type = mcr_type(identity, gt, offset);
  if (type == McrType::None || type == McrType::Implicit) {
    if (!uncore.read32(offset, value)) [[unlikely]] return XeHpgStatus::NoWake;
    return XeHpgStatus::Ok;
  }
  SteerTarget target;
  if (!steer_target(identity, topology, type, &target)) [[unlikely]] return XeHpgStatus::Invalid;
  const intel_mem::MemStatus s = mcr.read_steered(offset, target.group, target.instance, value);
  if (s != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(s);
  return XeHpgStatus::Ok;
}

intel_mem::SteerTopology steer_topology(const XeHpgTopology& topology, bool media_slice0_has_engine) {
  intel_mem::SteerTopology s;
  s.dss_mask = topology.dss_mask();
  s.mirror_fuse3 = topology.meml3;
  s.fuse4 = topology.l3_exclusion << 4;
  s.dss_per_group = topology.dss_per_group;
  s.media_slice0_has_engine = media_slice0_has_engine;
  return s;
}

XeHpgStatus decode_reference_clock(uint32_t rpm_config0, ReferenceClock* out) {
  *out = ReferenceClock{};
  static constexpr uint32_t kCrystalHz[4] = {24'000'000, 19'200'000, 38'400'000, 25'000'000};
  const uint32_t code = reg::kRpmConfig0_RpmConfig0CrystalClockFreqMask.take(rpm_config0);
  if (code >= 4) [[unlikely]] return XeHpgStatus::Invalid;
  ReferenceClock clock;
  clock.crystal_hz = kCrystalHz[code];
  clock.shift = reg::kRpmConfig0_RpmConfig0CtcShiftParameterMask.take(rpm_config0);
  clock.timestamp_hz = clock.crystal_hz >> (3 - clock.shift);
  *out = clock;
  return XeHpgStatus::Ok;
}

uint64_t ReferenceClock::ticks_to_ns(uint64_t ticks) const {
  if (timestamp_hz == 0) return 0;
  return (ticks / timestamp_hz) * 1'000'000'000ull + (ticks % timestamp_hz) * 1'000'000'000ull / timestamp_hz;
}

uint64_t ReferenceClock::ns_to_ticks(uint64_t ns) const {
  if (timestamp_hz == 0) return 0;
  return (ns / 1'000'000'000ull) * timestamp_hz + (ns % 1'000'000'000ull) * timestamp_hz / 1'000'000'000ull;
}

}  // namespace hardware::intel_xehpg
