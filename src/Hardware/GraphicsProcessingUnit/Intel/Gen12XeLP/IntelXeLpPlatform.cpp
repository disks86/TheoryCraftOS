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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"

namespace hardware::intel_xelp {

namespace {

using tables::StepTable;

constexpr uint32_t kDeviceTotal = sizeof(tables::kDevices) / sizeof(tables::kDevices[0]);

// The table is generated sorted; a binary search finds a row in 7 steps.
const tables::DeviceRow* find_device(uint16_t device_id) {
  uint32_t low = 0, high = kDeviceTotal;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const uint16_t here = tables::kDevices[middle].device_id;
    if (here == device_id) return &tables::kDevices[middle];
    if (here < device_id) low = middle + 1;
    else high = middle;
  }
  return nullptr;
}

StepTable step_table(Subplatform subplatform, bool tgl_uy) {
  switch (subplatform) {
    case Subplatform::TigerLake: return tgl_uy ? StepTable::TigerLakeUy : StepTable::TigerLake;
    case Subplatform::RocketLake: return StepTable::RocketLake;
    case Subplatform::Dg1: return StepTable::Dg1;
    case Subplatform::AlderLakeS: return StepTable::AlderLakeS;
    case Subplatform::AlderLakeP: return StepTable::AlderLakeP;
    case Subplatform::AlderLakeN: return StepTable::AlderLakeN;
    case Subplatform::RaptorLakeS: return StepTable::RaptorLakeS;
    // 1.2 has no Raptor Lake U row: both U and P are Alder Lake P sub-platforms (1.1); the P table is used (status file).
    case Subplatform::RaptorLakeU:
    case Subplatform::RaptorLakeP: return StepTable::RaptorLakeP;
    case Subplatform::Count: break;
  }
  return StepTable::Count;
}

}  // namespace

Stepping stepping_of(Subplatform subplatform, bool tgl_uy, uint8_t revision, bool* beyond) {
  const StepTable table = step_table(subplatform, tgl_uy);
  Stepping last = Stepping::A0;
  bool any = false;
  for (const tables::StepRow& row : tables::kSteppings) {
    if (row.table != table) continue;
    any = true;
    last = row.stepping;
    if (row.revision >= revision) {   // the rows of a table ascend: the first at or above is "the next higher listed revision"
      if (beyond) *beyond = false;
      return row.stepping;
    }
  }
  if (beyond) *beyond = any;
  return last;
}

bool identify(uint16_t vendor, uint16_t device_id, uint8_t revision, XeLpIdentity* out) {
  if (vendor != kIntelVendor || out == nullptr) [[unlikely]] return false;
  const tables::DeviceRow* row = find_device(device_id);
  if (row == nullptr) return false;   // not an Xe-LP part: an ordinary outcome for a probe
  XeLpIdentity id;
  id.device_id = device_id;
  id.revision = revision;
  id.subplatform = row->subplatform;
  id.gt = row->gt;
  id.tgl_uy = row->tgl_uy;
  id.stepping = stepping_of(row->subplatform, row->tgl_uy, revision, &id.stepping_beyond_table);
  id.ip_version = row->subplatform == Subplatform::Dg1 ? 1210 : 1200;
  *out = id;
  return true;
}

XeLpFeatures features_of(const XeLpIdentity& identity) {
  XeLpFeatures f;
  if (!identity.valid()) [[unlikely]] return f;
  const Subplatform s = identity.subplatform;
  const bool dg1 = s == Subplatform::Dg1;
  const bool rkl = s == Subplatform::RocketLake;
  const bool tgl = s == Subplatform::TigerLake;
  f.alder_lake_s_family = s == Subplatform::AlderLakeS || s == Subplatform::RaptorLakeS;
  f.alder_lake_p_family = s == Subplatform::AlderLakeP || s == Subplatform::AlderLakeN || s == Subplatform::RaptorLakeU ||
                          s == Subplatform::RaptorLakeP;
  switch (s) {
    case Subplatform::TigerLake: f.mem_platform = intel_mem::Platform::TigerLake; break;
    case Subplatform::RocketLake: f.mem_platform = intel_mem::Platform::RocketLake; break;
    case Subplatform::Dg1: f.mem_platform = intel_mem::Platform::Dg1; break;
    case Subplatform::AlderLakeS:
    case Subplatform::AlderLakeP:
    case Subplatform::AlderLakeN: f.mem_platform = intel_mem::Platform::AlderLake; break;
    case Subplatform::RaptorLakeS:
    case Subplatform::RaptorLakeU:
    case Subplatform::RaptorLakeP: f.mem_platform = intel_mem::Platform::RaptorLake; break;
    case Subplatform::Count: break;
  }
  // 1.3 engines: RCS0 BCS0 VCS0 VCS2 VECS0, Rocket Lake without VCS2.
  f.possible_video = rkl ? 0x1 : 0x5;
  f.possible_video_enhance = 0x1;
  f.ppgtt_bits = dg1 ? 47 : 48;
  f.dma_bits = 39;
  f.llc = !dg1;
  f.local_memory = dg1;
  f.discrete = dg1;
  f.mocs = dg1 ? MocsTableKind::Dg1 : ((tgl || rkl) ? MocsTableKind::TigerLake : MocsTableKind::Gen12);
  f.l3_full_way_only = dg1;
  f.urb_kib = dg1 ? 768 : 512;
  f.pxp = !dg1;
  f.gsc_heci = dg1;
  // 13.6: Tiger Lake and Alder Lake S, P and N (Raptor Lake as its Alder Lake family); not Rocket Lake, not DG1.
  f.sriov = tgl || f.alder_lake_s_family || f.alder_lake_p_family;
  // Section 8, the i915 defaults.
  if (tgl || rkl) f.guc_policy = GucPolicy::None;
  else if (s == Subplatform::AlderLakeS) f.guc_policy = GucPolicy::HucAuthOnly;
  else f.guc_policy = GucPolicy::GucSubmission;
  switch (identity.gt) {
    case Gt::Gt2: f.max_dss = 6, f.l3_banks = 8; break;
    case Gt::Gt1: f.max_dss = 2, f.l3_banks = 4; break;
    case Gt::Gt0p5: f.max_dss = 1, f.l3_banks = 4; break;
  }
  f.eus_per_dss = 16;
  return f;
}

intel_mem::IntelMemDevice mem_device(const XeLpIdentity& identity) {
  const XeLpFeatures f = features_of(identity);
  if (f.mem_platform == intel_mem::Platform::Count) [[unlikely]] return intel_mem::IntelMemDevice{};
  intel_mem::IntelMemDevice d = intel_mem::make_device(f.mem_platform, identity.revision);
  d.graphics_version = identity.ip_version;
  return d;
}

intel_uc::UcPlatform uc_platform(const XeLpIdentity& identity) {
  using P = intel_uc::UcPlatformId;
  intel_uc::UcPlatform p;
  switch (identity.subplatform) {
    case Subplatform::TigerLake: p.platform = P::TigerLake; break;
    case Subplatform::RocketLake: p.platform = P::RocketLake; break;
    case Subplatform::Dg1: p.platform = P::Dg1; break;
    case Subplatform::AlderLakeS:
    case Subplatform::RaptorLakeS:
    case Subplatform::AlderLakeN: p.platform = P::AlderLakeS; break;
    case Subplatform::AlderLakeP:
    case Subplatform::RaptorLakeU:
    case Subplatform::RaptorLakeP:
    case Subplatform::Count: p.platform = P::AlderLakeP; break;
  }
  // Steppings as (letter << 4) | digit.
  static constexpr uint8_t kStepCode[] = {0x00, 0x10, 0x11, 0x20, 0x30};
  const uint32_t step = static_cast<uint32_t>(identity.stepping);
  const uint8_t code = step < sizeof(kStepCode) ? kStepCode[step] : intel_uc::kSteppingUnknown;
  p.graphics_ip = identity.ip_version;
  p.media_ip = identity.ip_version;
  p.graphics_stepping = code;
  p.media_stepping = code;
  p.pci_device = identity.device_id;
  p.pci_revision = identity.revision;
  p.discrete = identity.subplatform == Subplatform::Dg1;
  p.has_render = true;
  p.compute_engines = 0;
  return p;
}

const char* subplatform_name(Subplatform subplatform) {
  switch (subplatform) {
    case Subplatform::TigerLake: return "Tiger Lake";
    case Subplatform::RocketLake: return "Rocket Lake";
    case Subplatform::Dg1: return "DG1";
    case Subplatform::AlderLakeS: return "Alder Lake S";
    case Subplatform::AlderLakeP: return "Alder Lake P";
    case Subplatform::AlderLakeN: return "Alder Lake N";
    case Subplatform::RaptorLakeS: return "Raptor Lake S";
    case Subplatform::RaptorLakeU: return "Raptor Lake U";
    case Subplatform::RaptorLakeP: return "Raptor Lake P";
    case Subplatform::Count: break;
  }
  return "unknown";
}

const char* stepping_name(Stepping stepping) {
  switch (stepping) {
    case Stepping::A0: return "A0";
    case Stepping::B0: return "B0";
    case Stepping::B1: return "B1";
    case Stepping::C0: return "C0";
    case Stepping::D0: return "D0";
    case Stepping::Count: break;
  }
  return "?";
}

const char* gt_name(Gt gt) {
  switch (gt) {
    case Gt::Gt0p5: return "GT0.5";
    case Gt::Gt1: return "GT1";
    case Gt::Gt2: return "GT2";
  }
  return "?";
}

}  // namespace hardware::intel_xelp
