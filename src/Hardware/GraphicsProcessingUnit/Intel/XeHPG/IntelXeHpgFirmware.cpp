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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcBootParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kKlvScratchDwords = 64;

constexpr uint32_t popcount16(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v & 0xFFFFu)); }

// 8.2 inside the WOPCM; the GuC unit's constants must be the family's.
static_assert(intel_uc::kWopcmGucReserved == kWopcmGucReservedBytes, "8.2: 16 KiB below the GuC image");
static_assert(intel_uc::kWopcmGucStackReserved == kWopcmGucStackBytes, "8.2: 8 KiB GuC stack");
static_assert(intel_uc::kGucGgttTop == kGucGgttTop, "8.2: the GuC's GGTT top");

bool topology_matches(const XeHpgIdentity& identity, const XeHpgTopology& topology) {
  if (!identity.valid()) [[unlikely]] return false;
  // DG2 and ATS-M have one GT.
  return topology.gt == GtKind::Primary || identity.mtl_class();
}

XeHpgStatus from_wopcm_error(intel_uc::UcWopcmError error) {
  switch (error) {
    case intel_uc::UcWopcmError::None: return XeHpgStatus::Ok;
    case intel_uc::UcWopcmError::NoRoom: return XeHpgStatus::NoSpace;
    case intel_uc::UcWopcmError::SizeWriteFailed:
    case intel_uc::UcWopcmError::OffsetWriteFailed: return XeHpgStatus::Invalid;
  }
  return XeHpgStatus::Invalid;
}

// The family's 8.2 constants against what the GuC unit derives for this GT.
bool wopcm_constants_match(const intel_uc::UcPlatform& p) {
  return intel_uc::uc_wopcm_size(p) == kWopcmAssumedBytes && intel_uc::uc_wopcm_context_reserved(p) == kWopcmHardwareContextBytes;
}

void sort_keys(XeHpgGucKlvKeys* keys) {
  for (uint32_t i = 1; i < keys->count; ++i) {
    const uint16_t k = keys->key[i];
    uint32_t j = i;
    for (; j > 0 && keys->key[j - 1] > k; --j) keys->key[j] = keys->key[j - 1];
    keys->key[j] = k;
  }
}

void add_key(XeHpgGucKlvKeys* keys, uint16_t key) {
  if (keys->count < XeHpgGucKlvKeys::kMax) keys->key[keys->count++] = key;
}

uint32_t value_of(ConstByteView table, uint32_t key) {
  uint32_t v = 0;
  return intel_uc::uc_hwconfig_value(table, key, &v) ? v : 0;
}

}  // namespace

XeHpgStatus uc_platform(const XeHpgIdentity& identity, const XeHpgTopology& topology, intel_uc::UcPlatform* out) {
  if (!topology_matches(identity, topology)) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_uc::UcPlatform p;
  switch (identity.family()) {
    case Family::Dg2:
    case Family::AtsM: p.platform = intel_uc::UcPlatformId::Dg2; break;
    case Family::MeteorLake: p.platform = intel_uc::UcPlatformId::MeteorLake; break;
    case Family::ArrowLake: p.platform = intel_uc::UcPlatformId::ArrowLake; break;
  }
  p.graphics_ip = identity.graphics_version;
  p.media_ip = identity.media_version;
  p.graphics_stepping = uc_stepping(identity.graphics_stepping);
  p.media_stepping = uc_stepping(identity.media_stepping);
  p.pci_device = identity.entry->id;
  p.pci_revision = identity.revision;
  p.media_gt = topology.gt == GtKind::Media;
  p.discrete = identity.dg2_class();
  p.virtual_function = false;   // SR-IOV (13.4) is not driven: the unit runs on the physical function only
  p.has_render = topology.engines.render != 0;
  p.compute_engines = static_cast<uint8_t>(popcount16(topology.engines.compute));
  p.dg2_g11 = identity.dg2_class() && identity.die() == Die::G11;
  *out = p;
  return XeHpgStatus::Ok;
}

XeHpgStatus plan_wopcm(const XeHpgIdentity& identity, const XeHpgTopology& topology, uint32_t guc_upload, uint32_t huc_upload,
                       XeHpgWopcmPlan* out) {
  *out = XeHpgWopcmPlan{};
  intel_uc::UcPlatform p;
  const XeHpgStatus s = uc_platform(identity, topology, &p);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!wopcm_constants_match(p)) [[unlikely]] return XeHpgStatus::Invalid;
  intel_uc::UcWopcmLayout layout;
  const intel_uc::UcWopcmError error = intel_uc::uc_wopcm_compute(p, static_cast<uint32_t>(kWopcmAssumedBytes), guc_upload, huc_upload, &layout);
  if (error != intel_uc::UcWopcmError::None) [[unlikely]] return from_wopcm_error(error);
  if (!intel_uc::uc_wopcm_valid(p, layout, guc_upload, huc_upload)) [[unlikely]] return XeHpgStatus::NoSpace;
  out->layout = layout;
  out->ggtt_floor = layout.ggtt_floor();
  out->ggtt_top = kGucGgttTop;
  return XeHpgStatus::Ok;
}

XeHpgStatus program_wopcm(driver::IRegisterSpace& gt, const XeHpgIdentity& identity, const XeHpgTopology& topology, uint32_t guc_upload,
                          uint32_t huc_upload, XeHpgWopcmPlan* out) {
  *out = XeHpgWopcmPlan{};
  intel_uc::UcPlatform p;
  const XeHpgStatus s = uc_platform(identity, topology, &p);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!wopcm_constants_match(p)) [[unlikely]] return XeHpgStatus::Invalid;
  intel_uc::UcWopcmLayout layout;
  const intel_uc::UcWopcmError error = intel_uc::uc_wopcm_program(gt, p, guc_upload, huc_upload, &layout);
  if (error != intel_uc::UcWopcmError::None) [[unlikely]] return from_wopcm_error(error);
  out->layout = layout;
  out->ggtt_floor = layout.ggtt_floor();
  out->ggtt_top = kGucGgttTop;
  return XeHpgStatus::Ok;
}

uint32_t expected_guc_wa_flags(const XeHpgIdentity& identity, const XeHpgTopology& topology) {
  if (!topology_matches(identity, topology)) [[unlikely]] return 0;
  const bool dg2 = identity.dg2_class();
  uint32_t wa = 0;
  // Wa_22011391025 (DG2), and the GuCHuC.md 7.3 rule for compute GTs of 12.70 and later.
  if (dg2 || (topology.engines.compute != 0 && identity.graphics_version >= 1270)) wa |= kGucWaDualQueue;
  // Wa_22011802037: graphics versions below 12.70 (DG2, ATS-M). The GT's GuC gets it whichever GT it is.
  if (identity.graphics_version < 1270) wa |= kGucWaPreParser;
  // Wa_22012727170 / Wa_22012727685: DG2-G11.
  if (dg2 && identity.die() == Die::G11) wa |= kGucWaContextIsolation;
  // Wa_14014475959: DG2 (the i915 Meteor Lake A-stepping rows are not followed: xe drives the family).
  if (dg2) wa |= kGucWaHoldCcsSwitchout;
  // Wa_14018913170: DG2, graphics 12.70-12.74 (the primary GT of Meteor Lake / Arrow Lake), media 13.00 (their media GT).
  const bool primary = topology.gt == GtKind::Primary;
  const bool graphics_row = primary && identity.graphics_version >= 1270 && identity.graphics_version <= 1274;
  const bool media_row = !primary && identity.media_version == 1300;
  if (dg2 || graphics_row || media_row) wa |= kGucWaEnableTscCheckOnRc6;
  return wa;
}

XeHpgGucKlvKeys expected_guc_klvs(const XeHpgIdentity& identity, const XeHpgTopology& topology, const intel_uc::UcVersion& guc_release) {
  XeHpgGucKlvKeys keys;
  if (!topology_matches(identity, topology)) [[unlikely]] return keys;
  // Wa_16021333562: graphics 12.00-12.74 (every primary GT of the family; the one GT of DG2 / ATS-M), media 13.00 (the media GT).
  const bool primary = topology.gt == GtKind::Primary;
  const bool graphics_row = primary && identity.graphics_version >= 1200 && identity.graphics_version <= 1274;
  const bool media_row = !primary && identity.media_version == 1300;
  if (graphics_row || media_row) add_key(&keys, kGucKlvBlockInterruptsWhenMgsrBlocked);
  // Wa_16026508708: graphics 12.00-30.05, media 13.00-30.02, with a GuC of 70.44 or later.
  const bool media_range = !primary && identity.media_version >= 1300 && identity.media_version <= 3002;
  const bool graphics_range = primary && identity.graphics_version >= 1200 && identity.graphics_version <= 3005;
  if ((graphics_range || media_range) && intel_uc::uc_version_at_least(guc_release, 70, 44)) {
    add_key(&keys, kGucKlvResetBbStackPtrOnVfSwitch);
  }
  sort_keys(&keys);
  return keys;
}

bool XeHpgGucParameterCheck::matches() const {
  if (expected_wa != built_wa || klv_list_overflow || expected_klvs.count != built_klvs.count) return false;
  for (uint32_t i = 0; i < expected_klvs.count; ++i) {
    if (expected_klvs.key[i] != built_klvs.key[i]) return false;
  }
  return true;
}

XeHpgStatus check_guc_parameters(const XeHpgIdentity& identity, const XeHpgTopology& topology, const intel_uc::UcVersion& guc_release,
                                 XeHpgGucParameterCheck* out) {
  *out = XeHpgGucParameterCheck{};
  intel_uc::UcPlatform p;
  const XeHpgStatus s = uc_platform(identity, topology, &p);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  out->expected_wa = expected_guc_wa_flags(identity, topology);
  out->expected_klvs = expected_guc_klvs(identity, topology, guc_release);
  out->built_wa = intel_uc::uc_workaround_flags(p, guc_release);

  // The KLV list: header (key << 16) | length in dwords, then the values. Walked within the dwords written.
  // This family's lists hold a few keys; a list longer than kKlvScratchDwords is refused by the builder and reported Invalid.
  uint32_t storage[kKlvScratchDwords] = {};
  const ArrayView<uint32_t> list(storage, kKlvScratchDwords);
  uint32_t dwords = 0;
  if (!intel_uc::uc_build_workaround_klvs(p, guc_release, intel_uc::UcWaKlvOptions{}, list, &dwords)) [[unlikely]] return XeHpgStatus::Invalid;
  if (dwords > list.size()) [[unlikely]] return XeHpgStatus::Invalid;
  uint32_t at = 0;
  bool data_on_flag_key = false;
  while (at < dwords) {
    const uint32_t header = list[at];
    const uint16_t key = static_cast<uint16_t>(header >> 16);
    const uint32_t length = header & 0xFFFFu;
    if (length > dwords - at - 1) [[unlikely]] return XeHpgStatus::Invalid;   // a value runs past the list
    // The two keys of 8.3 carry no data.
    const bool flag_key = key == kGucKlvBlockInterruptsWhenMgsrBlocked || key == kGucKlvResetBbStackPtrOnVfSwitch;
    data_on_flag_key |= flag_key & (length != 0);
    if (out->built_klvs.count < XeHpgGucKlvKeys::kMax) {
      out->built_klvs.key[out->built_klvs.count++] = key;
    } else {
      out->klv_list_overflow = true;
    }
    at += 1 + length;
  }
  sort_keys(&out->built_klvs);
  if (data_on_flag_key) [[unlikely]] return XeHpgStatus::Invalid;
  return out->matches() ? XeHpgStatus::Ok : XeHpgStatus::Invalid;
}

XeHpgStatus decode_hwconfig(const XeHpgIdentity& identity, ConstByteView table, XeHpgHwconfig* out) {
  *out = XeHpgHwconfig{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!intel_uc::uc_hwconfig_valid(table)) [[unlikely]] return XeHpgStatus::Invalid;
  if (table.size() == 0) return XeHpgStatus::Ok;   // no table: nothing present
  namespace k = hwconfig_key;
  XeHpgHwconfig h;
  h.present = true;
  h.max_slices = value_of(table, k::kMaxSlices);
  h.max_dual_subslices = value_of(table, k::kMaxDualSubslices);
  h.max_eus_per_dss = value_of(table, k::kMaxEusPerDss);
  h.pixel_pipes = value_of(table, k::kPixelPipes);
  h.l3_way_size_bytes = value_of(table, k::kL3WaySizeBytes);
  h.l3_ways_per_sector = value_of(table, k::kL3WaysPerSector);
  h.local_memory_page_sizes = value_of(table, k::kLocalMemoryPageSizes);
  h.threads_per_eu = value_of(table, k::kThreadsPerEu);
  h.vs_threads = value_of(table, k::kVsThreads);
  h.gs_threads = value_of(table, k::kGsThreads);
  h.hs_threads = value_of(table, k::kHsThreads);
  h.ds_threads = value_of(table, k::kDsThreads);
  h.ps_threads = value_of(table, k::kPsThreads);
  h.render_engines = value_of(table, k::kRenderEngines);
  h.compute_engines = value_of(table, k::kComputeEngines);
  h.video_decode_engines = value_of(table, k::kVideoDecodeEngines);
  h.video_enhance_engines = value_of(table, k::kVideoEnhanceEngines);
  h.copy_engines = value_of(table, k::kCopyEngines);
  h.min_vs_urb = value_of(table, k::kMinVsUrbEntries);
  h.max_vs_urb = value_of(table, k::kMaxVsUrbEntries);
  h.min_hs_urb = value_of(table, k::kMinHsUrbEntries);
  h.max_hs_urb = value_of(table, k::kMaxHsUrbEntries);
  h.min_gs_urb = value_of(table, k::kMinGsUrbEntries);
  h.max_gs_urb = value_of(table, k::kMaxGsUrbEntries);
  h.min_ds_urb = value_of(table, k::kMinDsUrbEntries);
  h.max_ds_urb = value_of(table, k::kMaxDsUrbEntries);
  h.rt_stacks_per_dss = value_of(table, k::kRtStacksPerDss);
  h.bindless_surface_offset_bits = value_of(table, k::kBindlessSurfaceOffsetBits);
  h.context_image_mib = value_of(table, k::kContextImageMib);
  h.geometry_pipes_per_slice = value_of(table, k::kGeometryPipesPerSlice);
  h.l3_bank_kib = value_of(table, k::kL3BankKib);
  h.slm_per_dss = value_of(table, k::kSlmPerDss);
  h.urb_kib_per_slice = value_of(table, k::kUrbKibPerSlice);
  h.urb_kib_per_l3_bank = value_of(table, k::kUrbKibPerL3Bank);
  h.max_subslices = value_of(table, k::kMaxSubslices);
  h.max_eus_per_subslice = value_of(table, k::kMaxEusPerSubslice);
  // Wa_18040209780 (16.2, Mesa): the GS thread count the table gives on Meteor Lake / Arrow Lake is not used.
  h.gs_threads_ignored = identity.mtl_class() && h.gs_threads != 0;
  *out = h;
  return XeHpgStatus::Ok;
}

XeHpgStatus check_hwconfig(const XeHpgHwconfig& h, const XeHpgTopology& topology, XeHpgHwconfigCheck* out) {
  *out = XeHpgHwconfigCheck{};
  if (!h.present || topology.gt != GtKind::Primary) [[unlikely]] return XeHpgStatus::BadArgument;
  namespace k = hwconfig_key;
  // Each row: key, the table's maximum (0: not given, not checked), the fused-on count.
  const uint32_t max_dss = h.max_subslices != 0 ? h.max_subslices : h.max_dual_subslices;
  const uint32_t max_dss_key = h.max_subslices != 0 ? k::kMaxSubslices : k::kMaxDualSubslices;
  const uint32_t max_eus = h.max_eus_per_subslice != 0 ? h.max_eus_per_subslice : h.max_eus_per_dss;
  const uint32_t max_eus_key = h.max_eus_per_subslice != 0 ? k::kMaxEusPerSubslice : k::kMaxEusPerDss;
  // The highest live DSS must lie in a slice the table counts: (index / DSS per slice) < max slices.
  const uint32_t dss_mask = topology.dss_mask();
  const uint32_t highest_dss = dss_mask != 0 ? 31u - static_cast<uint32_t>(__builtin_clz(dss_mask)) : 0;
  const uint32_t per_slice = (h.max_slices != 0 && max_dss != 0 && max_dss % h.max_slices == 0) ? max_dss / h.max_slices : 0;
  const uint32_t slices_used = per_slice != 0 ? highest_dss / per_slice + 1 : 0;
  struct Row {
    uint32_t key, table, fused;
  };
  const Row rows[] = {
      {max_dss_key, max_dss, topology.dss_count},
      {max_eus_key, max_eus, topology.eus_per_dss},
      {k::kMaxSlices, per_slice != 0 ? h.max_slices : 0, slices_used},
      {k::kRenderEngines, h.render_engines, popcount16(topology.engines.render)},
      {k::kComputeEngines, h.compute_engines, popcount16(topology.engines.compute)},
      {k::kVideoDecodeEngines, h.video_decode_engines, popcount16(topology.engines.video)},
      {k::kVideoEnhanceEngines, h.video_enhance_engines, popcount16(topology.engines.video_enhance)},
      {k::kCopyEngines, h.copy_engines, popcount16(topology.engines.copy)},
  };
  for (const Row& row : rows) {
    if (row.table == 0) continue;   // not given by this table
    ++out->checked;
    if (row.fused > row.table) [[unlikely]] {
      out->mismatch_key = row.key;
      out->table_value = row.table;
      out->fused_value = row.fused;
      return XeHpgStatus::Invalid;
    }
  }
  // L3: a table that gives a bank size describes a GT with L3; the fuses must leave at least one bank on.
  if (h.l3_bank_kib != 0) {
    ++out->checked;
    if (topology.l3_bank_mask == 0) [[unlikely]] {
      out->mismatch_key = k::kL3BankKib;
      out->table_value = h.l3_bank_kib;
      out->fused_value = 0;
      return XeHpgStatus::Invalid;
    }
  }
  return XeHpgStatus::Ok;
}

void apply_hwconfig(const XeHpgHwconfig& hwconfig, XeHpgTopology* topology) {
  if (!hwconfig.present) return;
  set_dss_per_group(topology, hwconfig.max_subslices, hwconfig.max_slices);
}

XeHpgLimits3d limits_3d(const XeHpgIdentity& identity, const XeHpgHwconfig& h) {
  const auto pick = [](uint32_t table, uint32_t fallback) { return table != 0 ? table : fallback; };
  XeHpgLimits3d l;
  l.vs_threads = pick(h.vs_threads, XeHpgLimits::kMaxThreadsVs);
  l.hs_threads = pick(h.hs_threads, XeHpgLimits::kMaxThreadsHs);
  l.ds_threads = pick(h.ds_threads, XeHpgLimits::kMaxThreadsDs);
  l.gs_threads = identity.valid() && identity.mtl_class() ? kMtlMaxGsThreads : pick(h.gs_threads, XeHpgLimits::kMaxThreadsGs);
  l.threads_per_eu = pick(h.threads_per_eu, XeHpgLimits::kThreadsPerEu);
  l.eus_per_dss = pick(h.max_eus_per_subslice != 0 ? h.max_eus_per_subslice : h.max_eus_per_dss, XeHpgLimits::kEusPerDss);
  l.urb_kib_per_slice = pick(h.urb_kib_per_slice, XeHpgLimits::kUrbBytes / 1024);
  l.min_vs_urb = pick(h.min_vs_urb, XeHpgLimits::kMinUrbVs);
  l.max_vs_urb = pick(h.max_vs_urb, XeHpgLimits::kMaxUrbVs);
  l.min_hs_urb = h.min_hs_urb;   // 1.4 gives no HS minimum
  l.max_hs_urb = pick(h.max_hs_urb, XeHpgLimits::kMaxUrbHs);
  l.min_ds_urb = pick(h.min_ds_urb, XeHpgLimits::kMinUrbDs);
  l.max_ds_urb = pick(h.max_ds_urb, XeHpgLimits::kMaxUrbDs);
  l.min_gs_urb = pick(h.min_gs_urb, XeHpgLimits::kMinUrbGs);
  l.max_gs_urb = pick(h.max_gs_urb, XeHpgLimits::kMaxUrbGs);
  return l;
}

}  // namespace hardware::intel_xehpg
