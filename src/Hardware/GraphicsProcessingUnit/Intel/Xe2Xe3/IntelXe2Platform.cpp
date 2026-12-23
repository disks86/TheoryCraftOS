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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

using P = Xe2Platform;
using S = Xe2Subplatform;

constexpr const char* kPlatformNames[] = {"Lunar Lake", "Battlemage", "Panther Lake", "Wildcat Lake", "Nova Lake S", "Nova Lake P",
                                          "Crescent Island"};
constexpr const char* kPlatformCodes[] = {"LNL", "BMG", "PTL", "WCL", "NVL-S", "NVL-P", "CRI"};
static_assert(sizeof(kPlatformNames) / sizeof(kPlatformNames[0]) == static_cast<uint32_t>(P::Count));
static_assert(sizeof(kPlatformCodes) / sizeof(kPlatformCodes[0]) == static_cast<uint32_t>(P::Count));

// 1.2, in the table's order.
constexpr Xe2PciId kPciIds[] = {
    {0x6420, P::LunarLake, S::None}, {0x64A0, P::LunarLake, S::None}, {0x64B0, P::LunarLake, S::None},
    {0xE202, P::Battlemage, S::BattlemageG21}, {0xE209, P::Battlemage, S::BattlemageG21}, {0xE20B, P::Battlemage, S::BattlemageG21},
    {0xE20C, P::Battlemage, S::BattlemageG21}, {0xE20D, P::Battlemage, S::BattlemageG21}, {0xE210, P::Battlemage, S::BattlemageG21},
    {0xE211, P::Battlemage, S::BattlemageG21}, {0xE212, P::Battlemage, S::BattlemageG21}, {0xE216, P::Battlemage, S::BattlemageG21},
    {0xE220, P::Battlemage, S::None}, {0xE221, P::Battlemage, S::None}, {0xE222, P::Battlemage, S::None},
    {0xE223, P::Battlemage, S::None},
    {0xB080, P::PantherLake, S::None}, {0xB081, P::PantherLake, S::None}, {0xB082, P::PantherLake, S::None},
    {0xB083, P::PantherLake, S::None}, {0xB084, P::PantherLake, S::None}, {0xB085, P::PantherLake, S::None},
    {0xB086, P::PantherLake, S::None}, {0xB087, P::PantherLake, S::None}, {0xB08F, P::PantherLake, S::None},
    {0xB090, P::PantherLake, S::None}, {0xB0A0, P::PantherLake, S::None}, {0xB0A1, P::PantherLake, S::None},
    {0xB0B0, P::PantherLake, S::None},
    {0xFD80, P::WildcatLake, S::None}, {0xFD81, P::WildcatLake, S::None},
    {0xD740, P::NovaLakeS, S::None}, {0xD741, P::NovaLakeS, S::None}, {0xD742, P::NovaLakeS, S::None},
    {0xD743, P::NovaLakeS, S::None}, {0xD745, P::NovaLakeS, S::None}, {0xD74A, P::NovaLakeS, S::None},
    {0xD74B, P::NovaLakeS, S::None},
    {0xD750, P::NovaLakeP, S::None}, {0xD751, P::NovaLakeP, S::None}, {0xD752, P::NovaLakeP, S::None},
    {0xD753, P::NovaLakeP, S::None}, {0xD754, P::NovaLakeP, S::None}, {0xD755, P::NovaLakeP, S::None},
    {0xD756, P::NovaLakeP, S::None}, {0xD757, P::NovaLakeP, S::None}, {0xD75F, P::NovaLakeP, S::None},
    {0x674C, P::CrescentIsland, S::None}, {0x674D, P::CrescentIsland, S::None}, {0x674E, P::CrescentIsland, S::None},
    {0x674F, P::CrescentIsland, S::None}, {0x6750, P::CrescentIsland, S::None},
};

// 1.5, one column per platform. Wildcat Lake shares Panther Lake's column.
constexpr Xe2PlatformProperties make_properties(P p) {
  const bool lnl = p == P::LunarLake, bmg = p == P::Battlemage, ptl = p == P::PantherLake || p == P::WildcatLake;
  const bool nvls = p == P::NovaLakeS, nvlp = p == P::NovaLakeP, cri = p == P::CrescentIsland;
  Xe2PlatformProperties r{};
  r.discrete = bmg || cri;
  r.dma_address_bits = cri ? 52 : 46;
  r.va_bits = cri ? 57 : 48;
  r.page_table_levels = 5;
  r.has_display = !cri;
  r.has_flat_ccs = !cri;
  r.gts_per_tile = 2;
  r.fault_vm_needs_scratch = lnl || bmg || ptl;
  r.sriov = !lnl;
  r.pxp = lnl || ptl || nvls;
  r.pcode_power_and_thermal = bmg || cri;
  r.late_binding = bmg;
  r.nvm = bmg || cri;
  r.csc_heci = bmg;
  r.i2c = bmg || cri;
  r.soc_remapper_telemetry = bmg || cri;
  r.soc_remapper_sysctrl = cri;
  r.sysctrl_ras_mert = cri;
  r.page_reclaim_hw_assist = nvlp;
  r.cached_page_tables = nvlp;
  r.driver_pme_wake = nvls || nvlp;
  r.preproduction_detection = !lnl;
  r.match_by_id_only = cri;
  r.needs_force = cri || nvlp;
  r.multi_lrc_video = true;
  return r;
}
constexpr Xe2PlatformProperties kProperties[] = {
    make_properties(P::LunarLake), make_properties(P::Battlemage), make_properties(P::PantherLake), make_properties(P::WildcatLake),
    make_properties(P::NovaLakeS), make_properties(P::NovaLakeP), make_properties(P::CrescentIsland),
};
static_assert(sizeof(kProperties) / sizeof(kProperties[0]) == static_cast<uint32_t>(P::Count));

// 1.3.
constexpr Xe2GraphicsIp kGraphicsIps[] = {
    {2001, "Xe2_HPG", false, false, false, true, true, 3},  {2002, "Xe2_HPG", false, false, false, true, true, 3},
    {2004, "Xe2_LPG", false, false, false, true, true, 3},  {3000, "Xe3_LPG", false, false, false, true, true, 3},
    {3001, "Xe3_LPG", false, false, false, true, true, 3},  {3003, "Xe3_LPG", false, false, false, true, true, 3},
    {3004, "Xe3_LPG", false, false, false, true, true, 3},  {3005, "Xe3_LPG", false, false, false, true, true, 3},
    {3510, "Xe3p_LPG", true, true, true, true, true, 3},    {3511, "Xe3p_XPC", true, true, true, false, false, 4},
};
constexpr Xe2MediaIp kMediaIps[] = {
    {1301, "Xe2_HPM", false}, {2000, "Xe2_LPM", false}, {3000, "Xe3_LPM", false},
    {3002, "Xe3_LPM", false}, {3500, "Xe3p_LPM", false}, {3503, "Xe3p_HPM", true},
};

// 3.1.
using intel_mem::Domain;
using EC = intel_mem::EngineClass;
constexpr Xe2Engine kEngines[] = {
    {EngineId::Rcs0, "rcs0", EC::Render, 0, 0x2000, Gt::Primary, Domain::Render},
    {EngineId::Bcs0, "bcs0", EC::Copy, 0, 0x22000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs1, "bcs1", EC::Copy, 1, 0x3E0000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs2, "bcs2", EC::Copy, 2, 0x3E2000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs3, "bcs3", EC::Copy, 3, 0x3E4000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs4, "bcs4", EC::Copy, 4, 0x3E6000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs5, "bcs5", EC::Copy, 5, 0x3E8000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs6, "bcs6", EC::Copy, 6, 0x3EA000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs7, "bcs7", EC::Copy, 7, 0x3EC000, Gt::Primary, Domain::Gt},
    {EngineId::Bcs8, "bcs8", EC::Copy, 8, 0x3EE000, Gt::Primary, Domain::Gt},
    {EngineId::Ccs0, "ccs0", EC::Compute, 0, 0x1A000, Gt::Primary, Domain::Render},
    {EngineId::Ccs1, "ccs1", EC::Compute, 1, 0x1C000, Gt::Primary, Domain::Render},
    {EngineId::Ccs2, "ccs2", EC::Compute, 2, 0x1E000, Gt::Primary, Domain::Render},
    {EngineId::Ccs3, "ccs3", EC::Compute, 3, 0x26000, Gt::Primary, Domain::Render},
    {EngineId::Vcs0, "vcs0", EC::Video, 0, 0x1C0000, Gt::Media, Domain::Vdbox0},
    {EngineId::Vcs1, "vcs1", EC::Video, 1, 0x1C4000, Gt::Media, Domain::Vdbox1},
    {EngineId::Vcs2, "vcs2", EC::Video, 2, 0x1D0000, Gt::Media, Domain::Vdbox2},
    {EngineId::Vcs3, "vcs3", EC::Video, 3, 0x1D4000, Gt::Media, Domain::Vdbox3},
    {EngineId::Vcs4, "vcs4", EC::Video, 4, 0x1E0000, Gt::Media, Domain::Vdbox4},
    {EngineId::Vcs5, "vcs5", EC::Video, 5, 0x1E4000, Gt::Media, Domain::Vdbox5},
    {EngineId::Vcs6, "vcs6", EC::Video, 6, 0x1F0000, Gt::Media, Domain::Vdbox6},
    {EngineId::Vcs7, "vcs7", EC::Video, 7, 0x1F4000, Gt::Media, Domain::Vdbox7},
    {EngineId::Vecs0, "vecs0", EC::VideoEnhance, 0, 0x1C8000, Gt::Media, Domain::Vebox0},
    {EngineId::Vecs1, "vecs1", EC::VideoEnhance, 1, 0x1D8000, Gt::Media, Domain::Vebox1},
    {EngineId::Vecs2, "vecs2", EC::VideoEnhance, 2, 0x1E8000, Gt::Media, Domain::Vebox2},
    {EngineId::Vecs3, "vecs3", EC::VideoEnhance, 3, 0x1F8000, Gt::Media, Domain::Vebox3},
    {EngineId::Gsccs0, "gsccs0", EC::Other, 6, 0x11A000, Gt::Media, Domain::Gsc},
};
static_assert(sizeof(kEngines) / sizeof(kEngines[0]) == kEngineCount);

constexpr EngineMask engine_range(EngineId first, EngineId last) {
  EngineMask mask = 0;
  for (uint32_t i = static_cast<uint32_t>(first); i <= static_cast<uint32_t>(last); ++i) mask |= EngineMask{1} << i;
  return mask;
}

}  // namespace

const char* platform_name(Xe2Platform platform) {
  return platform < P::Count ? kPlatformNames[static_cast<uint32_t>(platform)] : "unknown";
}
const char* platform_code(Xe2Platform platform) {
  return platform < P::Count ? kPlatformCodes[static_cast<uint32_t>(platform)] : "?";
}

ArrayView<const Xe2PciId> pci_ids() { return ArrayView<const Xe2PciId>(kPciIds); }

const char* pci_match_name(PciMatch match) {
  switch (match) {
    case PciMatch::Match: return "match";
    case PciMatch::NotIntel: return "not an Intel device";
    case PciMatch::UnknownDevice: return "not an Xe2 or Xe3 device ID";
    case PciMatch::WrongClass: return "not a VGA display controller";
    case PciMatch::NeedsForce: return "bound only when forced";
  }
  return "?";
}

PciMatch match_pci(uint16_t vendor, uint16_t device, uint8_t class_code, uint8_t subclass, bool force, Xe2PciId* out) {
  if (vendor != kIntelVendor) [[unlikely]] return PciMatch::NotIntel;
  const Xe2PciId* found = nullptr;
  for (const Xe2PciId& id : kPciIds) {
    if (id.device == device) {
      found = &id;
      break;
    }
  }
  if (found == nullptr) return PciMatch::UnknownDevice;
  const Xe2PlatformProperties& props = platform_properties(found->platform);
  const bool vga = class_code == kPciClassDisplay && subclass == kPciSubclassVga;
  if (!props.match_by_id_only && !vga) return PciMatch::WrongClass;
  if (out != nullptr) *out = *found;
  if (props.needs_force && !force) return PciMatch::NeedsForce;
  return PciMatch::Match;
}

const Xe2PlatformProperties& platform_properties(Xe2Platform platform) {
  const uint32_t index = platform < P::Count ? static_cast<uint32_t>(platform) : 0u;
  return kProperties[index];
}

const Xe2GraphicsIp* graphics_ip(uint16_t version) {
  for (const Xe2GraphicsIp& ip : kGraphicsIps) {
    if (ip.version == version) return &ip;
  }
  return nullptr;
}
const Xe2MediaIp* media_ip(uint16_t version) {
  for (const Xe2MediaIp& ip : kMediaIps) {
    if (ip.version == version) return &ip;
  }
  return nullptr;
}
ArrayView<const Xe2GraphicsIp> graphics_ips() { return ArrayView<const Xe2GraphicsIp>(kGraphicsIps); }
ArrayView<const Xe2MediaIp> media_ips() { return ArrayView<const Xe2MediaIp>(kMediaIps); }

uint8_t platform_stepping(Xe2Platform platform, uint8_t pci_revision) {
  return platform == P::NovaLakeP ? static_cast<uint8_t>(kStepA0 + pci_revision) : 0;
}

ShaderStepping shader_stepping(Xe2Platform platform, uint8_t pci_revision) {
  switch (platform) {
    case P::LunarLake: case P::Battlemage:
      if (pci_revision == 0) return {kStepA0, false};
      if (pci_revision == 1) return {stepping_value('A', 1), false};
      if (pci_revision == 4) return {kStepB0, false};
      break;
    case P::PantherLake:
      if (pci_revision == 0) return {kStepA0, false};
      if (pci_revision == 4) return {kStepB0, false};
      break;
    case P::NovaLakeP:
      if (pci_revision == 0) return {kStepA0, false};
      break;
    default: break;
  }
  return {0, true};
}

uint16_t expected_display_version(Xe2Platform platform) {
  switch (platform) {
    case P::LunarLake: return 2000;
    case P::Battlemage: return 1401;
    case P::PantherLake: return 3000;
    case P::WildcatLake: return 3002;
    case P::NovaLakeS: case P::NovaLakeP: return 3500;
    default: return 0;
  }
}

bool display_version_known(uint16_t version) {
  return version == 1401 || version == 2000 || version == 3000 || version == 3002 || version == 3500;
}

const Xe2Engine& engine(EngineId id) {
  const uint32_t index = id < EngineId::Count ? static_cast<uint32_t>(id) : 0u;
  return kEngines[index];
}
ArrayView<const Xe2Engine> engines() { return ArrayView<const Xe2Engine>(kEngines); }

uint32_t engine_mmio_base(EngineId id) {
  const Xe2Engine& e = engine(id);
  return e.base + (e.gt == Gt::Media ? intel_mem::kMediaGtOffset : 0u);
}

uint8_t guc_class(EngineClass engine_class) {
  // Hardware to GuC: render 0, video 1, enhance 2, copy 3 are the same; other 4 -> 5, compute 5 -> 4.
  static constexpr uint8_t kGuc[] = {0, 1, 2, 3, 5, 4};
  const uint32_t index = static_cast<uint32_t>(engine_class);
  return index < sizeof(kGuc) ? kGuc[index] : 0xFF;
}

bool uapi_class(EngineClass engine_class, uint8_t* out) {
  // Hardware to xe_drm.h: render 0, video decode 2, video enhance 3, copy 1, compute 4; other is not exposed.
  static constexpr uint8_t kUapi[] = {0, 2, 3, 1, 0xFF, 4};
  const uint32_t index = static_cast<uint32_t>(engine_class);
  if (index >= sizeof(kUapi) || kUapi[index] == 0xFF) return false;
  *out = kUapi[index];
  return true;
}

EngineMask graphics_ip_engines(uint16_t graphics_version) {
  const EngineMask ccs = engine_range(EngineId::Ccs0, EngineId::Ccs3);
  if (graphics_version == 3511) return engine_range(EngineId::Bcs1, EngineId::Bcs8) | ccs;
  if (graphics_ip(graphics_version) == nullptr) return 0;
  return engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) | ccs;
}

EngineMask media_ip_engines(uint16_t media_version) {
  if (media_ip(media_version) == nullptr) return 0;
  return engine_range(EngineId::Vcs0, EngineId::Vcs7) | engine_range(EngineId::Vecs0, EngineId::Vecs3) | engine_bit(EngineId::Gsccs0);
}

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Ok: return "ok";
    case IdentifyStatus::Dead: return "device not answering (GMD_ID reads all-ones)";
    case IdentifyStatus::BadGmdId: return "GMD_ID is zero or malformed";
    case IdentifyStatus::UnsupportedGraphics: return "graphics IP version not supported";
    case IdentifyStatus::UnsupportedMedia: return "media IP version not supported";
  }
  return "?";
}

namespace {

// 1.3: architecture 31:22, release 21:14, revision 5:0. Zero means "no IP"; the architecture must be nonzero.
bool decode_gmd(uint32_t value, uint16_t* version, uint8_t* revision) {
  const uint32_t arch = reg::kGmdIdArchMask.take(value);
  const uint32_t release = reg::kGmdIdReleaseMask.take(value);
  if (arch == 0 || release > 99) [[unlikely]] return false;
  *version = static_cast<uint16_t>(arch * 100u + release);
  *revision = static_cast<uint8_t>(reg::kGmdIdRevid.take(value));
  return true;
}

}  // namespace

IdentifyStatus identify(const Xe2PciId& pci, uint8_t pci_revision, uint32_t graphics_gmd_id, uint32_t media_gmd_id, Xe2Identity* out) {
  if (graphics_gmd_id == 0xFFFFFFFFu || media_gmd_id == 0xFFFFFFFFu) [[unlikely]] return IdentifyStatus::Dead;
  if (pci.platform >= P::Count) [[unlikely]] return IdentifyStatus::BadGmdId;
  uint16_t gv = 0, mv = 0;
  uint8_t gr = 0, mr = 0;
  if (!decode_gmd(graphics_gmd_id, &gv, &gr) || !decode_gmd(media_gmd_id, &mv, &mr)) [[unlikely]] return IdentifyStatus::BadGmdId;
  const Xe2GraphicsIp* g = graphics_ip(gv);
  if (g == nullptr) [[unlikely]] return IdentifyStatus::UnsupportedGraphics;
  const Xe2MediaIp* m = media_ip(mv);
  if (m == nullptr) [[unlikely]] return IdentifyStatus::UnsupportedMedia;
  Xe2Identity id;
  id.platform = pci.platform;
  id.subplatform = pci.subplatform;
  id.device_id = pci.device;
  id.pci_revision = pci_revision;
  id.graphics = g;
  id.graphics_step.revision = gr;
  id.media = m;
  id.media_step.revision = mr;
  *out = id;
  return IdentifyStatus::Ok;
}

uint16_t decode_display_version(uint32_t display_gmd_id) {
  if (display_gmd_id == 0xFFFFFFFFu) [[unlikely]] return 0;
  uint16_t version = 0;
  uint8_t revision = 0;
  if (!decode_gmd(display_gmd_id, &version, &revision)) return 0;
  return version;
}

Xe2MesaView mesa_view(const Xe2Identity& identity) {
  Xe2MesaView v{};
  const uint16_t gv = identity.graphics_version();
  const bool xe3 = gv >= 3000, xe3p = gv >= 3500;
  v.verx10 = static_cast<uint16_t>(gv / 100u * 10u);
  switch (identity.device_id) {
    case 0xD740: case 0xD743: case 0xD745: v.ray_tracing = RayTracing::No; break;   // Nova Lake S and HX
    case 0xB0A1: case 0xD74A: case 0xD74B: v.ray_tracing = RayTracing::NotListed; break;
    default:
      if (identity.platform == P::WildcatLake) v.ray_tracing = RayTracing::No;
      else if (identity.platform == P::CrescentIsland) v.ray_tracing = RayTracing::NotListed;
      else v.ray_tracing = RayTracing::Yes;
      break;
  }
  v.prefetch_render_bytes = 4096;
  v.prefetch_compute_bytes = 1024;
  v.prefetch_other_bytes = 512;
  v.slm_largest_kib = xe3p ? 0 : (xe3 ? 128 : 160);
  v.slm_preferred_kib = xe3p ? 0 : (xe3 ? 192 : 160);
  v.slm_workaround_kib = xe3 ? 0 : 128;
  v.compute_threads_capped_32 = xe3;
  v.native_32x32_multiply = xe3p;
  v.grf_per_thread = 64;
  v.threads_per_eu = 8;
  return v;
}

intel_mem::IntelMemDevice mem_device(const Xe2Identity& identity) {
  intel_mem::Platform platform = intel_mem::Platform::Count;
  switch (identity.platform) {
    case P::LunarLake: platform = intel_mem::Platform::LunarLake; break;
    case P::Battlemage: platform = intel_mem::Platform::Battlemage; break;
    case P::PantherLake: case P::WildcatLake: case P::NovaLakeS: platform = intel_mem::Platform::PantherLake; break;
    case P::NovaLakeP: case P::CrescentIsland: platform = intel_mem::Platform::Xe3pAndLater; break;
    default: break;
  }
  intel_mem::IntelMemDevice device = intel_mem::make_device(platform, identity.graphics_step.revision);
  if (identity.graphics != nullptr) device.graphics_version = identity.graphics->version;
  if (identity.media != nullptr) device.media_version = identity.media->version;
  return device;
}

}  // namespace hardware::intel_xe2
