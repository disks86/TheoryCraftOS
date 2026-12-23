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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"

namespace hardware::amd_display {

namespace {

using V = AmdDisplayVersion;
using T = AmdDisplayRegisterTable;

struct VersionInfo {
  V version;
  T table;
  const char* name;
};

// Indexed by AmdDisplayVersion.
constexpr VersionInfo kVersions[] = {
    {V::Unknown, T::Count, "unknown"},
    {V::Dce60, T::Dce60, "DCE 6.0"},     {V::Dce61, T::Dce60, "DCE 6.1"},     {V::Dce64, T::Dce60, "DCE 6.4"},
    {V::Dce80, T::Dce80, "DCE 8.0"},     {V::Dce81, T::Dce80, "DCE 8.1"},     {V::Dce83, T::Dce80, "DCE 8.3"},
    {V::Dce100, T::Dce100, "DCE 10.0"},  {V::Dce110, T::Dce110, "DCE 11.0"},  {V::Dce112, T::Dce112, "DCE 11.2"},
    {V::Dce1122, T::Dce112, "DCE 11.22"}, {V::Dce120, T::Dce120, "DCE 12.0"}, {V::Dce121, T::Dce120, "DCE 12.1"},
    {V::Dcn10, T::Dcn10, "DCN 1.0"},     {V::Dcn101, T::Dcn10, "DCN 1.01"},
    {V::Dcn20, T::Dcn20, "DCN 2.0"},     {V::Dcn201, T::Dcn201, "DCN 2.0.1"}, {V::Dcn21, T::Dcn21, "DCN 2.1"},
    {V::Dcn30, T::Dcn30, "DCN 3.0"},     {V::Dcn301, T::Dcn301, "DCN 3.0.1"}, {V::Dcn302, T::Dcn302, "DCN 3.0.2"},
    {V::Dcn303, T::Dcn303, "DCN 3.0.3"},
    {V::Dcn31, T::Dcn31, "DCN 3.1"},     {V::Dcn314, T::Dcn314, "DCN 3.1.4"}, {V::Dcn315, T::Dcn315, "DCN 3.1.5"},
    {V::Dcn316, T::Dcn316, "DCN 3.1.6"},
    {V::Dcn32, T::Dcn32, "DCN 3.2"},     {V::Dcn321, T::Dcn321, "DCN 3.2.1"},
    {V::Dcn35, T::Dcn35, "DCN 3.5"},     {V::Dcn351, T::Dcn351, "DCN 3.5.1"}, {V::Dcn36, T::Dcn36, "DCN 3.6"},
    {V::Dcn401, T::Dcn401, "DCN 4.0.1"},
    {V::Dcn42, T::Dcn42, "DCN 4.2"},     {V::Dcn421, T::Dcn421, "DCN 4.2.1"},
    {V::Dcn60, T::Dcn60, "DCN 6.0"},
};
static_assert(sizeof(kVersions) / sizeof(kVersions[0]) == uint64_t(V::Count));

constexpr bool in(uint32_t value, uint32_t low, uint32_t high) { return value - low <= high - low; }

const VersionInfo& info(V version) {
  const uint32_t index = uint32_t(version);
  return kVersions[index < uint32_t(V::Count) ? index : 0];
}

uint32_t strlen_of(const char* text) {
  uint32_t n = 0;
  while (text[n] != 0) ++n;
  return n;
}

StringView view(const char* text) { return StringView(text, strlen_of(text)); }

bool same(const char* a, const char* b) {
  while (*a != 0 && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

}  // namespace

AmdDisplayIdentity amd_display_identify_by_family(uint16_t family, uint8_t internal_revision, uint16_t pci_device) {
  AmdDisplayIdentity identity;
  identity.family = family;
  identity.internal_revision = internal_revision;
  identity.pci_device = pci_device;
  const uint32_t rev = internal_revision;
  V v = V::Unknown;
  switch (AmdGpuFamily(family)) {
    case AmdGpuFamily::Si:
      v = in(rev, 0x01, 0x3B) ? V::Dce60 : in(rev, 0x3C, 0x45) ? V::Dce64 : V::Dce61;
      break;
    case AmdGpuFamily::Ci:
      v = V::Dce80;
      break;
    case AmdGpuFamily::Kv:
      v = rev >= 0x81 ? V::Dce83 : V::Dce81;
      break;
    case AmdGpuFamily::Cz:
      v = V::Dce110;
      break;
    case AmdGpuFamily::Vi:
      // Tonga 20..39, Fiji 60..79, Polaris 80..109, Vega M 110 and up; the other revisions (Iceland/Topaz below 20) have no display engine.
      v = in(rev, 20, 39) || in(rev, 60, 79) ? V::Dce100 : in(rev, 80, 109) ? V::Dce112 : rev >= 110 ? V::Dce1122 : V::Unknown;
      break;
    case AmdGpuFamily::Ai:
      v = rev >= 40 ? V::Dce121 : V::Dce120;
      break;
    case AmdGpuFamily::Rv:
      v = in(rev, 0x81, 0x90) ? V::Dcn101 : in(rev, 0x91, 0xFE) ? V::Dcn21 : V::Dcn10;
      break;
    case AmdGpuFamily::Nv: {
      const bool skillfish = pci_device == 0x13FE || pci_device == 0x143F || in(pci_device, 0x13F9, 0x13FC) || pci_device == 0x13DB;
      v = skillfish ? V::Dcn201 : in(rev, 40, 59) ? V::Dcn30 : in(rev, 60, 69) ? V::Dcn302 : rev >= 70 ? V::Dcn303 : V::Dcn20;
      break;
    }
    case AmdGpuFamily::Vgh:
      v = V::Dcn301;
      break;
    case AmdGpuFamily::YellowCarp:
      v = V::Dcn31;
      break;
    case AmdGpuFamily::Gc1036:
      v = V::Dcn315;
      break;
    case AmdGpuFamily::Gc1037:
      v = V::Dcn316;
      break;
    case AmdGpuFamily::Gc1100:
      v = in(rev, 0x10, 0x1F) ? V::Dcn321 : V::Dcn32;
      break;
    case AmdGpuFamily::Gc1101:
      v = V::Dcn314;
      break;
    case AmdGpuFamily::Gc1150:
      v = in(rev, 0xC0, 0xCF) ? V::Dcn351 : in(rev, 0x50, 0xBF) ? V::Dcn36 : in(rev, 0xD0, 0xDF) ? V::Dcn421 : V::Dcn35;
      break;
    case AmdGpuFamily::Gc1154:
      v = V::Dcn42;
      break;
    case AmdGpuFamily::Gc1200:
      v = in(rev, 0x40, 0xFE) ? V::Dcn401 : V::Unknown;
      break;
    case AmdGpuFamily::Gc1301:
      v = V::Dcn60;
      break;
  }
  identity.version = v;
  return identity;
}

AmdDisplayIdentity amd_display_identify_by_ip(uint8_t major, uint8_t minor, uint8_t revision, uint16_t family, uint8_t internal_revision,
                                              uint16_t pci_device) {
  AmdDisplayIdentity identity;
  identity.family = family;
  identity.internal_revision = internal_revision;
  identity.pci_device = pci_device;
  identity.ip_major = major;
  identity.ip_minor = minor;
  identity.ip_revision = revision;
  struct IpVersion {
    uint8_t major, minor, revision;
    V version;
  };
  static constexpr IpVersion kIp[] = {
      {1, 0, 0, V::Dcn10},  {1, 0, 1, V::Dcn101}, {2, 0, 0, V::Dcn20},  {2, 0, 2, V::Dcn20},  {2, 0, 3, V::Dcn201}, {2, 1, 0, V::Dcn21},
      {3, 0, 0, V::Dcn30},  {3, 0, 1, V::Dcn301}, {3, 0, 2, V::Dcn302}, {3, 0, 3, V::Dcn303}, {3, 1, 2, V::Dcn31},  {3, 1, 3, V::Dcn31},
      {3, 1, 4, V::Dcn314}, {3, 1, 5, V::Dcn315}, {3, 1, 6, V::Dcn316}, {3, 2, 0, V::Dcn32},  {3, 2, 1, V::Dcn321}, {3, 5, 0, V::Dcn35},
      {3, 5, 1, V::Dcn351}, {3, 6, 0, V::Dcn36},  {4, 0, 1, V::Dcn401}, {4, 1, 0, V::Dcn401}, {4, 2, 0, V::Dcn42},  {4, 2, 1, V::Dcn421},
      {6, 0, 0, V::Dcn60},
  };
  for (const IpVersion& entry : kIp) {
    if (entry.major == major && entry.minor == minor && entry.revision == revision) {
      identity.version = entry.version;
      break;
    }
  }
  return identity;
}

bool amd_display_is_dcn(AmdDisplayVersion version) { return uint32_t(version) >= uint32_t(V::Dcn10) && uint32_t(version) < uint32_t(V::Count); }

StringView amd_display_version_name(AmdDisplayVersion version) { return view(info(version).name); }

AmdDisplayRegisterTable amd_display_register_table(AmdDisplayVersion version) { return info(version).table; }

AmdDisplaySegmentBases amd_display_default_segments(const AmdDisplayIdentity& identity) {
  AmdDisplaySegmentBases bases;
  const V v = identity.version;
  if (v == V::Unknown || uint32_t(v) < uint32_t(V::Dce120)) {
    // DCE 6 to 11.2: absolute addresses; the generated tables carry no segment for them.
    for (bool& known : bases.known) known = true;
    return bases;
  }
  bases.base[0] = 0x00000012;
  bases.base[1] = 0x000000C0;
  bases.base[2] = 0x000034C0;
  bases.base[3] = 0x00009000;
  bases.base[4] = 0x02403C00;
  bases.base[5] = 0;
  for (bool& known : bases.known) known = true;
  const bool dce12 = v == V::Dce120 || v == V::Dce121;
  if (dce12) {
    bases.base[3] = 0;
    bases.base[4] = 0;
  }
  // Navi 10: SEG4 = 0 (the NV family below revision 10 is Navi 10).
  if (v == V::Dcn20 && identity.family == uint16_t(AmdGpuFamily::Nv) && identity.internal_revision < 10) bases.base[4] = 0;
  if (v == V::Dcn60) {
    bases.base[3] = 0;   // in no source: must come from IP discovery
    bases.known[3] = false;
  }
  return bases;
}

bool amd_display_resources(const AmdDisplayIdentity& identity, AmdDisplayResources* out) {
  if (out == nullptr) [[unlikely]] return false;
  const char* directory = nullptr;
  const char* table = nullptr;
  const uint32_t rev = identity.internal_revision;
  switch (identity.version) {
    case V::Dce60: directory = "dce60"; table = "res_cap"; break;
    case V::Dce61: directory = "dce60"; table = "res_cap_61"; break;
    case V::Dce64: directory = "dce60"; table = "res_cap_64"; break;
    case V::Dce80: directory = "dce80"; table = "res_cap"; break;
    case V::Dce81: directory = "dce80"; table = "res_cap_81"; break;
    case V::Dce83: directory = "dce80"; table = "res_cap_83"; break;
    case V::Dce100: directory = "dce100"; table = "res_cap"; break;
    case V::Dce110: directory = "dce110"; table = rev == 0x61 ? "stoney_resource_cap" : "carrizo_resource_cap"; break;
    // Polaris 10 (80..89) has its own pool; Polaris 11 (90..99) and, in want of a table of their own, Polaris 12 use Polaris 11's.
    // The Vega M uses Polaris 10's (six CRTCs). Both are open gaps of the status file.
    case V::Dce112: directory = "dce112"; table = in(rev, 80, 89) ? "polaris_10_resource_cap" : "polaris_11_resource_cap"; break;
    case V::Dce1122: directory = "dce112"; table = "polaris_10_resource_cap"; break;
    case V::Dce120: case V::Dce121: directory = "dce120"; table = "res_cap"; break;
    case V::Dcn10: directory = "dcn10"; table = "res_cap"; break;
    case V::Dcn101: directory = "dcn10"; table = "rv2_res_cap"; break;
    case V::Dcn20: directory = "dcn20"; table = in(rev, 20, 39) ? "res_cap_nv14" : "res_cap_nv10"; break;
    case V::Dcn201: directory = "dcn201"; table = "res_cap_dnc201"; break;
    case V::Dcn21: directory = "dcn21"; table = "res_cap_rn"; break;
    case V::Dcn30: directory = "dcn30"; table = "res_cap_dcn3"; break;
    case V::Dcn301: directory = "dcn301"; table = "res_cap_dcn301"; break;
    case V::Dcn302: directory = "dcn302"; table = "res_cap_dcn302"; break;
    case V::Dcn303: directory = "dcn303"; table = "res_cap_dcn303"; break;
    case V::Dcn31: directory = "dcn31"; table = "res_cap_dcn31"; break;
    case V::Dcn314: directory = "dcn314"; table = "res_cap_dcn314"; break;
    case V::Dcn315: directory = "dcn315"; table = "res_cap_dcn31"; break;
    case V::Dcn316: directory = "dcn316"; table = "res_cap_dcn31"; break;
    case V::Dcn32: directory = "dcn32"; table = "res_cap_dcn32"; break;
    case V::Dcn321: directory = "dcn321"; table = "res_cap_dcn321"; break;
    case V::Dcn35: directory = "dcn35"; table = "res_cap_dcn35"; break;
    case V::Dcn351: directory = "dcn351"; table = "res_cap_dcn351"; break;
    case V::Dcn36: directory = "dcn36"; table = "res_cap_dcn36"; break;
    case V::Dcn401: directory = "dcn401"; table = "res_cap_dcn4_01"; break;
    case V::Dcn42: directory = "dcn42"; table = "res_cap_dcn42"; break;
    case V::Dcn421: directory = "dcn42b"; table = "res_cap_dcn42b"; break;
    case V::Dcn60: directory = "dcn60"; table = "res_cap_dcn6_0"; break;
    case V::Unknown: case V::Count: return false;
  }
  for (const AmdDisplayResourceCaps& caps : kAmdDisplayResourceCaps) {
    if (!same(caps.directory, directory) || !same(caps.table, table)) continue;
    AmdDisplayResources r;
    r.otgs = caps.timing_generator;
    r.opps = amd_display_is_dcn(identity.version) ? caps.opp : caps.timing_generator;
    r.pipes = amd_display_is_dcn(identity.version) ? caps.video_plane : caps.timing_generator;
    r.stream_encoders = caps.stream_encoder;
    r.plls = caps.pll;
    r.aux = caps.aux != 0 ? caps.aux : caps.ddc;
    r.hpds = caps.ddc != 0 ? caps.ddc : caps.aux;
    r.dscs = caps.dsc;
    r.dwbs = caps.dwb;
    r.audios = caps.audio;
    r.hpo_dp_stream = caps.hpo_dp_stream_encoder;
    r.hpo_dp_link = caps.hpo_dp_link_encoder;
    r.hpo_frl = caps.hpo_frl;
    r.mpc_3dluts = caps.mpc_3dlut;
    r.usb4_dpia = caps.usb4_dpia;
    r.dig_link_encoders = caps.dig_link_enc != 0 ? caps.dig_link_enc : caps.stream_encoder;
    // Display IP 2.0.3 (section 16): 2 CRTCs, 2 HPD lines, 2 DIGs.
    if (identity.ip_major == 2 && identity.ip_minor == 0 && identity.ip_revision == 3) {
      r.otgs = r.otgs < 2 ? r.otgs : 2;
      r.hpds = r.hpds < 2 ? r.hpds : 2;
      r.dig_link_encoders = r.dig_link_encoders < 2 ? r.dig_link_encoders : 2;
    }
    *out = r;
    return true;
  }
  return false;
}

AmdDisplayMicrocontroller amd_display_microcontroller(const AmdDisplayIdentity& identity) {
  const V v = identity.version;
  switch (v) {
    case V::Dce110: case V::Dce112: case V::Dce1122: case V::Dce120: case V::Dce121: case V::Dcn10:
      return AmdDisplayMicrocontroller::Dmcu;
    case V::Dcn20:
      // Navi 12 (NV revisions 10..19) has a PSP-loaded DMCU; Navi 10 and 14 have neither. Display IP 2.0.3 never uses its DMCU.
      if (identity.ip_major == 2 && identity.ip_minor == 0 && identity.ip_revision == 3) return AmdDisplayMicrocontroller::None;
      return identity.family == uint16_t(AmdGpuFamily::Nv) && in(identity.internal_revision, 10, 19) ? AmdDisplayMicrocontroller::Dmcu
                                                                                                      : AmdDisplayMicrocontroller::None;
    case V::Unknown: case V::Count: case V::Dce60: case V::Dce61: case V::Dce64: case V::Dce80: case V::Dce81: case V::Dce83:
    case V::Dce100: case V::Dcn101: case V::Dcn201:
      return AmdDisplayMicrocontroller::None;
    default:
      return AmdDisplayMicrocontroller::Dmcub;   // DCN 2.1 and later (DCN 2.1 also has a DMCU, used only with the first DMCUB builds: section 16)
  }
}

StringView amd_display_firmware_name(const AmdDisplayIdentity& identity) {
  const uint32_t rev = identity.internal_revision;
  const char* name = "";
  switch (identity.version) {
    case V::Dcn10: name = "amdgpu/raven_dmcu.bin"; break;
    case V::Dcn20:
      if (amd_display_microcontroller(identity) == AmdDisplayMicrocontroller::Dmcu) name = "amdgpu/navi12_dmcu.bin";
      break;
    case V::Dcn21: name = rev >= 0xA1 ? "amdgpu/green_sardine_dmcub.bin" : "amdgpu/renoir_dmcub.bin"; break;
    // Navi 21 has revisions 0x28..0x31, Navi 22 0x32..0x3B (Navi2x.md section 1).
    case V::Dcn30: name = in(rev, 50, 59) ? "amdgpu/navy_flounder_dmcub.bin" : "amdgpu/sienna_cichlid_dmcub.bin"; break;
    case V::Dcn301: name = "amdgpu/vangogh_dmcub.bin"; break;
    case V::Dcn302: name = "amdgpu/dimgrey_cavefish_dmcub.bin"; break;
    case V::Dcn303: name = "amdgpu/beige_goby_dmcub.bin"; break;
    case V::Dcn31: name = "amdgpu/yellow_carp_dmcub.bin"; break;
    case V::Dcn314: name = "amdgpu/dcn_3_1_4_dmcub.bin"; break;
    case V::Dcn315: name = "amdgpu/dcn_3_1_5_dmcub.bin"; break;
    case V::Dcn316: name = "amdgpu/dcn_3_1_6_dmcub.bin"; break;
    case V::Dcn32: name = "amdgpu/dcn_3_2_0_dmcub.bin"; break;
    case V::Dcn321: name = "amdgpu/dcn_3_2_1_dmcub.bin"; break;
    case V::Dcn35: name = "amdgpu/dcn_3_5_dmcub.bin"; break;
    case V::Dcn351: name = "amdgpu/dcn_3_5_1_dmcub.bin"; break;
    case V::Dcn36: name = "amdgpu/dcn_3_6_dmcub.bin"; break;
    case V::Dcn401: name = "amdgpu/dcn_4_0_1_dmcub.bin"; break;
    case V::Dcn42: name = "amdgpu/dcn_4_2_dmcub.bin"; break;
    case V::Dcn421: name = "amdgpu/dcn_4_2_1_dmcub.bin"; break;
    case V::Dcn60: name = "amdgpu/dcn_6_0_0_dmcub.bin"; break;
    default: break;
  }
  return view(name);
}

}  // namespace hardware::amd_display
