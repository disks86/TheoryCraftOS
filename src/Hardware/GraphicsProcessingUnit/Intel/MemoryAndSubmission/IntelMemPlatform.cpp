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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"

namespace hardware::intel_mem {

namespace {

// Indexed by Platform. Graphics versions: section 1's table (and GMD_ID from 12.70 on, which may refine them).
constexpr PlatformInfo kPlatforms[] = {
    {"i830", 200, false, false},           {"i845G", 200, false, false},          {"i85x", 200, true, false},
    {"i865G", 200, false, false},          {"i915G", 300, false, false},          {"i915GM", 300, true, false},
    {"i945G", 300, false, false},          {"i945GM", 300, true, false},          {"G33", 300, false, false},
    {"Pineview", 300, true, false},        {"i965G", 400, false, false},          {"i965GM", 400, true, false},
    {"G4x", 450, false, false},            {"Ironlake", 500, false, false},       {"Sandy Bridge", 600, false, false},
    {"Ivy Bridge", 700, false, false},     {"Valleyview", 700, true, false},      {"Haswell", 750, false, false},
    {"Broadwell", 800, false, false},      {"Cherryview", 800, true, false},      {"Skylake", 900, false, false},
    {"Broxton", 900, true, false},         {"Kaby Lake", 900, false, false},      {"Geminilake", 900, true, false},
    {"Coffee Lake", 900, false, false},    {"Comet Lake", 900, false, false},     {"Ice Lake", 1100, false, false},
    {"Elkhart Lake", 1100, true, false},   {"Jasper Lake", 1100, true, false},    {"Tiger Lake", 1200, false, false},
    {"Rocket Lake", 1200, false, false},   {"DG1", 1210, false, true},            {"Alder Lake", 1200, false, false},
    {"Raptor Lake", 1200, false, false},   {"Xe_HP SDV", 1250, false, true},      {"DG2", 1255, false, true},
    {"ATS-M", 1255, false, true},          {"Ponte Vecchio", 1260, false, true},  {"Meteor Lake", 1270, false, false},
    {"Arrow Lake", 1274, false, false},    {"Lunar Lake", 2004, false, false},    {"Battlemage", 2001, false, true},
    {"Panther Lake", 3000, false, false},  {"Xe3p", 3500, false, false},
};
static_assert(sizeof(kPlatforms) / sizeof(kPlatforms[0]) == static_cast<uint32_t>(Platform::Count));

constexpr bool is(const IntelMemDevice& d, Platform p) { return d.platform == p; }
constexpr bool is_bxt_glk(const IntelMemDevice& d) { return is(d, Platform::Broxton) || is(d, Platform::Geminilake); }

}  // namespace

const PlatformInfo& platform_info(Platform platform) {
  const uint32_t index = static_cast<uint32_t>(platform);
  // An out-of-range platform answers with the last entry rather than reading past the table; IntelMemDevice::valid() rejects it first.
  return kPlatforms[index < static_cast<uint32_t>(Platform::Count) ? index : static_cast<uint32_t>(Platform::Count) - 1];
}

IntelMemDevice make_device(Platform platform, uint8_t revision) {
  IntelMemDevice device;
  if (platform >= Platform::Count) [[unlikely]] return device;
  const PlatformInfo& info = platform_info(platform);
  device.platform = platform;
  device.graphics_version = info.graphics_version;
  device.revision = revision;
  device.mobile = info.mobile_or_soc;
  switch (platform) {
    case Platform::MeteorLake: case Platform::ArrowLake: device.media_version = 1300; break;
    case Platform::LunarLake: device.media_version = 2000; break;
    case Platform::Battlemage: device.media_version = 1301; break;
    case Platform::PantherLake: device.media_version = 3000; break;
    case Platform::Xe3pAndLater: device.media_version = 3500; break;
    default: break;
  }
  return device;
}

GgttFormat ggtt_format(const IntelMemDevice& d) {
  const uint32_t v = d.graphics_version;
  if (v >= 1270) return GgttFormat::MeteorLake;
  if (platform_info(d.platform).discrete) return GgttFormat::Discrete;
  if (v >= 800) return GgttFormat::Gen8;
  switch (d.platform) {
    case Platform::SandyBridge: return GgttFormat::SandyBridge;
    case Platform::IvyBridge: return GgttFormat::IvyBridge;
    case Platform::Valleyview: return GgttFormat::Valleyview;
    case Platform::Haswell: return GgttFormat::Haswell;
    case Platform::G33: case Platform::Pineview: case Platform::I965G: case Platform::I965GM: case Platform::G4x: case Platform::Ironlake:
      return GgttFormat::G33;
    default: return GgttFormat::I830;
  }
}

uint32_t ggtt_entry_bytes(const IntelMemDevice& d) { return d.graphics_version >= 800 ? 8u : 4u; }

PpgttKind ppgtt_kind(const IntelMemDevice& d) {
  const uint32_t v = d.graphics_version;
  if (v < 600) return PpgttKind::None;
  if (v < 800) return PpgttKind::Aliasing;
  if (is(d, Platform::Cherryview)) return PpgttKind::Full3;
  if (v >= 2000 || is(d, Platform::PonteVecchio)) return PpgttKind::Full5;
  return PpgttKind::Full4;
}

Submission submission_mode(const IntelMemDevice& d) {
  if (d.graphics_version < 800) return Submission::RingBuffer;
  return d.graphics_version < 1250 ? Submission::Execlists : Submission::GucPreferred;
}

ForcewakeScheme forcewake_scheme(const IntelMemDevice& d) {
  const uint32_t v = d.graphics_version;
  if (v < 500) return ForcewakeScheme::None;
  switch (d.platform) {
    case Platform::Ironlake: return ForcewakeScheme::IronlakeDummy;
    case Platform::SandyBridge: return ForcewakeScheme::SandyBridge;
    case Platform::IvyBridge: return ForcewakeScheme::IvyBridge;
    case Platform::Valleyview: case Platform::Cherryview: return ForcewakeScheme::Valleyview;
    case Platform::Haswell: case Platform::Broadwell: return ForcewakeScheme::Haswell;
    default: break;
  }
  if (v < 1100) return ForcewakeScheme::Gen9;
  return v < 1270 ? ForcewakeScheme::Gen11 : ForcewakeScheme::MeteorLake;
}

ForcewakeTable forcewake_table(const IntelMemDevice& d, bool media_gt) {
  switch (d.platform) {
    case Platform::SandyBridge: case Platform::IvyBridge: case Platform::Haswell: case Platform::Broadwell: return ForcewakeTable::Gen6To8;
    case Platform::Valleyview: return ForcewakeTable::Valleyview;
    case Platform::Cherryview: return ForcewakeTable::Cherryview;
    case Platform::Dg2: case Platform::AtsM: return ForcewakeTable::Dg2;
    case Platform::MeteorLake: case Platform::ArrowLake: return media_gt ? ForcewakeTable::MtlMedia : ForcewakeTable::MtlPrimary;
    default: break;
  }
  const uint32_t v = d.graphics_version;
  if (v >= 900 && v < 1000) return ForcewakeTable::Gen9;
  if (v >= 1100 && v < 1200) return ForcewakeTable::Gen11;
  if (v >= 1200 && v < 1250) return ForcewakeTable::Gen12;
  return ForcewakeTable::None;   // gen 2 to 5 (no wells), and the platforms the companion has no table for (IntelMemUncore wakes every well)
}

ShadowTable shadow_table(const IntelMemDevice& d, bool media_gt) {
  switch (d.platform) {
    case Platform::Broadwell: case Platform::Cherryview: return ShadowTable::Gen8Gen9;
    case Platform::Dg2: case Platform::AtsM: return ShadowTable::Dg2;
    case Platform::MeteorLake: case Platform::ArrowLake: return media_gt ? ShadowTable::MtlMedia : ShadowTable::MtlPrimary;
    default: break;
  }
  const uint32_t v = d.graphics_version;
  if (v >= 900 && v < 1000) return ShadowTable::Gen8Gen9;
  if (v >= 1100 && v < 1200) return ShadowTable::Gen11;
  if (v >= 1200 && v < 1250) return ShadowTable::Gen12;
  return ShadowTable::None;
}

bool has_aperture(const IntelMemDevice& d) { return d.graphics_version < 1270 && !platform_info(d.platform).discrete; }

uint32_t fence_count(const IntelMemDevice& d) {
  if (!has_aperture(d)) return 0;
  switch (d.platform) {
    case Platform::I830: case Platform::I845G: case Platform::I85x: case Platform::I865G: case Platform::I915G: case Platform::I915GM: return 8;
    case Platform::IvyBridge: case Platform::Haswell: return 32;
    default: break;
  }
  return d.graphics_version >= 800 && !is(d, Platform::Cherryview) ? 32u : 16u;
}

uint32_t dma_address_bits(const IntelMemDevice& d) {
  switch (d.platform) {
    case Platform::I830: case Platform::I845G: case Platform::I85x: case Platform::I865G:
    case Platform::I915G: case Platform::I915GM: case Platform::I945G: case Platform::I945GM: return 32;
    case Platform::G33: case Platform::Pineview: case Platform::I965G: case Platform::I965GM: case Platform::G4x: case Platform::Ironlake: return 36;
    case Platform::Haswell: return 39;
    case Platform::SandyBridge: case Platform::IvyBridge: case Platform::Valleyview: return 40;
    default: break;
  }
  return platform_info(d.platform).discrete || d.graphics_version >= 1270 ? 46u : 39u;
}

bool gtt_write_combining_allowed(const IntelMemDevice& d) {
  const uint32_t v = d.graphics_version;
  if (v < 300 || v >= 1100) return false;
  if (is_bxt_glk(d)) return false;
  if (is(d, Platform::Ironlake) && d.vtd_active) return false;
  return true;
}

bool has_physical_status_page(const IntelMemDevice& d) {
  switch (d.platform) {
    case Platform::I830: case Platform::I845G: case Platform::I85x: case Platform::I865G: case Platform::I915G: case Platform::I915GM:
    case Platform::I945G: case Platform::I945GM: case Platform::I965G: case Platform::I965GM:
      return true;
    default: return false;
  }
}

bool has_media_gt(const IntelMemDevice& d) { return d.media_version != 0; }

bool engine_base(const IntelMemDevice& d, EngineClass engine_class, uint32_t instance, uint32_t* base) {
  const uint32_t v = d.graphics_version;
  const bool gen11 = v >= 1100;
  uint32_t value = 0;
  switch (engine_class) {
    case EngineClass::Render:
      if (instance != 0) return false;
      value = 0x2000;
      break;
    case EngineClass::Video: {
      if (!gen11) {
        if (instance == 0) {
          if (v >= 600) value = 0x12000;
          else if (is(d, Platform::G4x) || is(d, Platform::Ironlake)) value = 0x4000;
          else return false;
        } else if (instance == 1 && v >= 800) {
          value = 0x1c000;   // gen 8 and 9 GT3/GT4: whether it exists is a fuse question
        } else {
          return false;
        }
        break;
      }
      static constexpr uint32_t kGen11[] = {0x1c0000, 0x1c4000, 0x1d0000, 0x1d4000, 0x1e0000, 0x1e4000, 0x1f0000, 0x1f4000};
      if (instance >= 8 || (instance >= 4 && v < 1250)) return false;
      value = kGen11[instance];
      break;
    }
    case EngineClass::VideoEnhance: {
      if (!gen11) {
        if (instance != 0 || v < 750) return false;
        value = 0x1a000;
        break;
      }
      static constexpr uint32_t kGen11[] = {0x1c8000, 0x1d8000, 0x1e8000, 0x1f8000};
      if (instance >= 4 || (instance >= 2 && v < 1250)) return false;
      value = kGen11[instance];
      break;
    }
    case EngineClass::Copy:
      if (v < 600) return false;
      if (instance == 0) value = 0x22000;
      else if (instance <= 8 && is(d, Platform::PonteVecchio)) value = 0x3e0000 + 0x2000 * (instance - 1);
      else return false;
      break;
    case EngineClass::Compute: {
      static constexpr uint32_t kCompute[] = {0x1a000, 0x1c000, 0x1e000, 0x26000};
      if (v < 1255 || instance >= 4) return false;
      value = kCompute[instance];
      break;
    }
    case EngineClass::Other:
      if (instance != 0 || !has_media_gt(d)) return false;
      value = 0x11a000;   // the GSC engine of the media GT
      break;
    default: return false;
  }
  *base = value;
  return true;
}

bool gmd_id_decode(uint32_t value, GmdId* out) {
  if (value == 0 || value == 0xFFFFFFFFu) [[unlikely]] return false;
  GmdId id;
  id.architecture = static_cast<uint16_t>(value >> 22);
  id.release = static_cast<uint16_t>((value >> 14) & 0xFF);
  id.revision = static_cast<uint8_t>(value & 0x3F);
  if (id.architecture == 0) [[unlikely]] return false;
  *out = id;
  return true;
}

MediaEngineMask media_engines_from_fuse(const IntelMemDevice& d, uint32_t fuse) {
  const uint32_t bits = d.graphics_version >= 1255 ? fuse : ~fuse;   // 12.55 turned the meaning round
  return {static_cast<uint8_t>(bits & 0xFF), static_cast<uint8_t>((bits >> 16) & 0xF)};
}

}  // namespace hardware::intel_mem
