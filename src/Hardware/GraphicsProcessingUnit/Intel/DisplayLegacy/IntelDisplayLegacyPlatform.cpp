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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint16_t kIntelVendor = 0x8086;

struct IdEntry {
  uint16_t id;
  Platform platform;
  bool mobile;
};

// Section 1.2, every ID listed one by one (Haswell and Broadwell follow patterns and are matched in identify()).
constexpr IdEntry kIds[] = {
    {0x3577, Platform::I830, true},
    {0x2562, Platform::I845G, false},
    {0x3582, Platform::I85x, true},
    {0x358E, Platform::I85x, true},
    {0x2572, Platform::I865G, false},
    {0x2582, Platform::I915G, false},
    {0x258A, Platform::I915G, false},
    {0x2592, Platform::I915GM, true},
    {0x2772, Platform::I945G, false},
    {0x27A2, Platform::I945GM, true},
    {0x27AE, Platform::I945GM, true},
    {0x2972, Platform::I965G, false},
    {0x2982, Platform::I965G, false},
    {0x2992, Platform::I965G, false},
    {0x29A2, Platform::I965G, false},
    {0x29B2, Platform::G33, false},
    {0x29C2, Platform::G33, false},
    {0x29D2, Platform::G33, false},
    {0x2A02, Platform::I965GM, true},
    {0x2A12, Platform::I965GM, true},
    {0x2A42, Platform::GM45, true},
    {0x2E02, Platform::G45, false},
    {0x2E12, Platform::G45, false},
    {0x2E22, Platform::G45, false},
    {0x2E32, Platform::G45, false},
    {0x2E42, Platform::G45, false},
    {0x2E92, Platform::G45, false},
    {0xA001, Platform::Pineview, false},
    {0xA011, Platform::Pineview, true},
    {0x0042, Platform::Ironlake, false},
    {0x0046, Platform::Ironlake, true},
    {0x0102, Platform::SandyBridge, false},
    {0x010A, Platform::SandyBridge, false},
    {0x0112, Platform::SandyBridge, false},
    {0x0122, Platform::SandyBridge, false},
    {0x0106, Platform::SandyBridge, true},
    {0x0116, Platform::SandyBridge, true},
    {0x0126, Platform::SandyBridge, true},
    {0x0156, Platform::IvyBridge, true},
    {0x0166, Platform::IvyBridge, true},
    {0x0152, Platform::IvyBridge, false},
    {0x015A, Platform::IvyBridge, false},
    {0x0162, Platform::IvyBridge, false},
    {0x016A, Platform::IvyBridge, false},
    {0x0F30, Platform::Valleyview, true},
    {0x0F31, Platform::Valleyview, true},
    {0x0F32, Platform::Valleyview, true},
    {0x0F33, Platform::Valleyview, true},
    {0x22B0, Platform::Cherryview, true},
    {0x22B1, Platform::Cherryview, true},
    {0x22B2, Platform::Cherryview, true},
    {0x22B3, Platform::Cherryview, true},
};

// The low nibbles of the Haswell and Broadwell patterns (`04x2`, `04x6`, ...).
constexpr bool haswell_low_nibble(uint8_t nibble) {
  return nibble == 0x2 || nibble == 0x6 || nibble == 0xA || nibble == 0xB || nibble == 0xE;
}
constexpr bool broadwell_low_nibble(uint8_t nibble) {
  return haswell_low_nibble(nibble) || nibble == 0xD;
}

// Indexed by Platform.
struct PlatformInfo {
  const char* name;
  uint8_t generation;
};
constexpr PlatformInfo kPlatformInfo[] = {
    {"i830", 2},       {"i845G", 2},     {"i85x", 2},       {"i865G", 2},        {"i915G", 3},        {"i915GM", 3},     {"i945G", 3},
    {"i945GM", 3},     {"G33", 3},       {"Pineview", 3},   {"i965G", 4},        {"i965GM", 4},       {"G45", 4},        {"GM45", 4},
    {"Ironlake", 5},   {"Sandy Bridge", 6}, {"Ivy Bridge", 7}, {"Valleyview", 7}, {"Haswell", 7},    {"Broadwell", 8},  {"Cherryview", 8},
};
static_assert(sizeof(kPlatformInfo) / sizeof(kPlatformInfo[0]) == static_cast<uint32_t>(Platform::Cherryview) + 1);

constexpr uint32_t kPlatformCount = sizeof(kPlatformInfo) / sizeof(kPlatformInfo[0]);

const PlatformInfo& info(Platform platform) {
  const uint32_t index = static_cast<uint32_t>(platform);
  if (index >= kPlatformCount) [[unlikely]] bounds_violation("intel_display_legacy platform", index, kPlatformCount);
  return kPlatformInfo[index];
}

}  // namespace

Optional<Chip> identify(uint16_t vendor_id, uint16_t device_id) {
  if (vendor_id != kIntelVendor) [[unlikely]] return {};
  for (const IdEntry& entry : kIds) {
    if (entry.id == device_id) {
      Chip chip;
      chip.platform = entry.platform;
      chip.device_id = device_id;
      chip.mobile = entry.mobile;
      return chip;
    }
  }
  const uint8_t high = static_cast<uint8_t>(device_id >> 8);
  const uint8_t x = static_cast<uint8_t>((device_id >> 4) & 0xF);
  const uint8_t low = static_cast<uint8_t>(device_id & 0xF);
  Chip chip;
  chip.device_id = device_id;
  if ((high == 0x04 || high == 0x0C || high == 0x0D) && x <= 2 && haswell_low_nibble(low)) {
    chip.platform = Platform::Haswell;
    return chip;
  }
  if (high == 0x0A && x <= 2) {
    const bool ult = low == 0x2 || low == 0x6 || low == 0xA || low == 0xB || (low == 0xE && x == 2);
    const bool ulx = low == 0xE && x <= 1;
    if (ult || ulx) {
      chip.platform = Platform::Haswell;
      chip.ult = ult;
      chip.ulx = ulx;
      chip.mobile = true;
      return chip;
    }
  }
  if (high == 0x16 && x <= 3 && broadwell_low_nibble(low)) {
    chip.platform = Platform::Broadwell;
    chip.ult = low == 0x6 || low == 0xB;
    chip.ulx = low == 0xE;
    chip.mobile = chip.ult || chip.ulx;
    return chip;
  }
  return {};
}

uint8_t display_generation(Platform platform) {
  return info(platform).generation;
}

const char* platform_name(Platform platform) {
  return info(platform).name;
}

bool is_pch_split(Platform platform) {
  return platform == Platform::Ironlake || platform == Platform::SandyBridge || platform == Platform::IvyBridge || platform == Platform::Haswell ||
         platform == Platform::Broadwell;
}
bool is_gmch(Platform platform) {
  return !is_pch_split(platform);
}
bool is_ddi(Platform platform) {
  return platform == Platform::Haswell || platform == Platform::Broadwell;
}
bool is_vlv_or_chv(Platform platform) {
  return platform == Platform::Valleyview || platform == Platform::Cherryview;
}
bool is_g4x(Platform platform) {
  return platform == Platform::G45 || platform == Platform::GM45;
}
bool is_gen2(Platform platform) {
  return display_generation(platform) == 2;
}
bool is_gen3(Platform platform) {
  return display_generation(platform) == 3;
}
bool is_gen4(Platform platform) {
  return display_generation(platform) == 4;
}

Capabilities capabilities(const Chip& chip) {
  Capabilities c;
  c.pipes = 2;
  c.cursor_max = 256;
  c.frame_counter = true;
  switch (chip.platform) {
    case Platform::I830:
      c.outputs = kOutputDvoA | kOutputDvoB | kOutputDvoC | kOutputLvds | kOutputVga;
      c.overlay = c.overlay_needs_physical = c.cursor_needs_physical = true;
      c.pipes_always_on = true;
      c.gamma = GammaHardware::Legacy10ValueSlope;
      c.cursor_max = 64;
      break;
    case Platform::I845G:
    case Platform::I865G:
      c.outputs = kOutputDvoB | kOutputDvoC | kOutputVga;
      c.pipes = 1;
      c.overlay = c.overlay_needs_physical = true;
      c.cursor = CursorType::I845;
      c.cursor_max = chip.platform == Platform::I845G ? 64 : 512;   // the widest 845-type cursor (section 5.4)
      c.fbc = chip.platform == Platform::I865G;
      c.gamma = GammaHardware::Legacy8Only;
      break;
    case Platform::I85x:
      c.outputs = kOutputDvoB | kOutputDvoC | kOutputLvds | kOutputVga;
      c.overlay = c.overlay_needs_physical = c.cursor_needs_physical = true;
      c.fbc = true;
      c.gamma = GammaHardware::Legacy10ValueSlope;
      c.cursor_max = 64;
      break;
    case Platform::I915G:
    case Platform::I915GM:
      c.outputs = kOutputSdvoB | kOutputSdvoC | kOutputVga;
      if (chip.platform == Platform::I915GM) c.outputs |= kOutputLvds | kOutputTv;
      c.overlay = c.overlay_needs_physical = c.cursor_needs_physical = true;
      c.fbc = chip.platform == Platform::I915GM;
      c.gamma = chip.platform == Platform::I915GM ? GammaHardware::Legacy10ValueSlope : GammaHardware::Legacy8Only;
      c.cursor_max = 64;
      break;
    case Platform::I945G:
    case Platform::I945GM:
      c.outputs = kOutputSdvoB | kOutputSdvoC | kOutputVga;
      if (chip.platform == Platform::I945GM) c.outputs |= kOutputLvds | kOutputTv;
      c.overlay = c.overlay_needs_physical = c.cursor_needs_physical = true;
      c.gmch_hotplug = true;
      c.fbc = chip.platform == Platform::I945GM;
      c.gamma = chip.platform == Platform::I945GM ? GammaHardware::Legacy10ValueSlope : GammaHardware::Legacy8Only;
      break;
    case Platform::G33:
    case Platform::Pineview:
      c.outputs = kOutputSdvoB | kOutputSdvoC | kOutputVga;
      if (chip.platform == Platform::Pineview && chip.mobile) c.outputs |= kOutputLvds;
      c.overlay = true;
      c.gmch_hotplug = true;
      c.gamma = chip.platform == Platform::Pineview ? GammaHardware::Legacy10ValueSlope : GammaHardware::Legacy8Only;
      break;
    case Platform::I965G:
    case Platform::I965GM:
      c.outputs = kOutputSdvoB | kOutputSdvoC | kOutputVga;
      if (chip.platform == Platform::I965GM) c.outputs |= kOutputLvds | kOutputTv;
      c.overlay = true;
      c.gmch_hotplug = true;
      c.fbc = chip.platform == Platform::I965GM;
      c.gamma = GammaHardware::Legacy10Fixed106;
      break;
    case Platform::G45:
    case Platform::GM45:
      c.outputs = kOutputSdvoB | kOutputSdvoC | kOutputHdmiB | kOutputHdmiC | kOutputDpB | kOutputDpC | kOutputDpD | kOutputVga;
      if (chip.platform == Platform::GM45) c.outputs |= kOutputLvds | kOutputTv;
      c.gmch_hotplug = true;
      c.fbc = chip.platform == Platform::GM45;
      c.sprites_per_pipe = 1;
      c.gamma = GammaHardware::Legacy10Fixed106;
      c.frame_counter_32bit = true;
      break;
    case Platform::Ironlake:
    case Platform::SandyBridge:
    case Platform::IvyBridge:
      c.outputs = kOutputDpA | kOutputSdvoB | kOutputHdmiB | kOutputHdmiC | kOutputHdmiD | kOutputDpB | kOutputDpC | kOutputDpD | kOutputLvds |
                  kOutputVga;
      c.fbc = chip.platform != Platform::Ironlake || chip.mobile;
      c.sprites_per_pipe = 1;
      c.gamma = chip.platform == Platform::IvyBridge ? GammaHardware::Precision1024Split : GammaHardware::Precision1024;
      c.pipes = chip.platform == Platform::IvyBridge ? 3 : 2;
      c.frame_counter_32bit = true;
      break;
    case Platform::Valleyview:
      c.outputs = kOutputHdmiB | kOutputHdmiC | kOutputDpB | kOutputDpC | kOutputVga | kOutputDsiA | kOutputDsiC;
      c.gmch_hotplug = true;
      c.sprites_per_pipe = 2;
      c.gamma = GammaHardware::Legacy10Fixed106;
      c.frame_counter_32bit = true;
      break;
    case Platform::Haswell:
    case Platform::Broadwell:
      c.outputs = kOutputDdiA | kOutputDdiB | kOutputDdiC | kOutputDdiD | kOutputDdiE | kOutputVga;
      c.pipes = 3;
      c.edp_transcoder = true;
      c.fbc = true;
      c.sprites_per_pipe = 1;
      c.gamma = GammaHardware::Precision1024Split;
      c.frame_counter_32bit = true;
      break;
    case Platform::Cherryview:
      c.outputs = kOutputHdmiB | kOutputHdmiC | kOutputHdmiD | kOutputDpB | kOutputDpC | kOutputDpD | kOutputDsiA | kOutputDsiC;
      c.pipes = 3;
      c.gmch_hotplug = true;
      c.sprites_per_pipe = 2;
      c.gamma = GammaHardware::CherryviewCgm;
      c.frame_counter_32bit = true;
      break;
  }
  c.frame_counter = !is_gen2(chip.platform);
  // Section 14.1: a GT reset also resets the display on Gen2 to i965GM (G4x and later keep it).
  c.gt_reset_clobbers_display = display_generation(chip.platform) <= 3 || chip.platform == Platform::I965G || chip.platform == Platform::I965GM;
  return c;
}

Pch pch_from_isa_bridge(uint16_t device_id) {
  switch (device_id & 0xFF80) {
    case 0x3B00: return Pch::IbexPeak;
    case 0x1C00:
    case 0x1E00: return Pch::CougarPoint;      // Panther Point is Cougar Point for the display
    case 0x8C00:
    case 0x8C80: return Pch::LynxPointH;       // Wildcat Point H is Lynx Point H
    case 0x9C00:
    case 0x9C80: return Pch::LynxPointLp;      // Wildcat Point LP is Lynx Point LP
    default: return Pch::None;
  }
}

bool is_virtual_pch(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  const uint16_t masked = device_id & 0xFF80;
  if (masked == 0x7100 || masked == 0x7000) return true;
  return masked == 0x2900 && subsystem_vendor == 0x1AF4 && subsystem_device == 0x1100;
}

Pch pch_by_generation(const Chip& chip) {
  switch (chip.platform) {
    case Platform::Ironlake: return Pch::IbexPeak;
    case Platform::SandyBridge:
    case Platform::IvyBridge: return Pch::CougarPoint;
    case Platform::Haswell:
    case Platform::Broadwell: return chip.ult || chip.ulx ? Pch::LynxPointLp : Pch::LynxPointH;
    default: return Pch::None;
  }
}

Pch detect_pch(const IPciBus& bus, const Chip& chip) {
  if (!is_pch_split(chip.platform)) return Pch::None;
  PciDeviceInfo device{};
  for (uint32_t index = 0; bus.pci_device(index, &device); ++index) {
    if (device.vendor_id != kIntelVendor || device.class_code != 0x06 || device.subclass != 0x01) continue;
    const Pch found = pch_from_isa_bridge(device.device_id);
    if (found != Pch::None) return found;
    const uint32_t subsystem = bus.read32(device.address, 0x2C);   // subsystem vendor (15:0) and subsystem device (31:16)
    if (is_virtual_pch(device.device_id, static_cast<uint16_t>(subsystem), static_cast<uint16_t>(subsystem >> 16))) return pch_by_generation(chip);
  }
  return Pch::None;
}

Fuses read_fuses(driver::IRegisterSpace& registers, const Chip& chip) {
  Fuses fuses;
  const Platform p = chip.platform;
  if (!is_pch_split(p)) return fuses;
  const uint32_t strap = registers.read32(reg::kFuseStrap.offset);
  const uint32_t south = registers.read32(reg::kSfuseStrap.offset);
  if (p == Platform::IvyBridge || p == Platform::Haswell || p == Platform::Broadwell) {
    const bool lock_clear = chip.pch == Pch::CougarPoint && (south & reg::kSfuseStrapFuseLock) == 0;
    fuses.display_absent = (strap & reg::kIlkInternalDisplayDisable) != 0 || (south & reg::kSfuseStrapDisplayDisabled) != 0 || lock_clear;
  }
  fuses.pipe_c_disabled = p == Platform::IvyBridge && (strap & reg::kIvbPipeCDisable) != 0;
  fuses.crt_disabled = (south & reg::kSfuseStrapCrtDisabled) != 0;
  if (is_ddi(p)) {
    fuses.cdclk_limited = (strap & reg::kHswCdclkLimit) != 0;
    fuses.cpu_ssc_enabled = (strap & reg::kHswCpuSscEnable) != 0;
    fuses.wrpll_ref_24mhz = (registers.read32(reg::kFuseStrap3.offset) & reg::kHswRefClkSelect) != 0;
    fuses.ddi_b_present = (south & reg::kSfuseStrapDdibDetected) != 0;
    fuses.ddi_c_present = (south & reg::kSfuseStrapDdicDetected) != 0;
    fuses.ddi_d_present = (south & reg::kSfuseStrapDdidDetected) != 0;
    const uint32_t ddi_a = registers.read32(reg::kDdiBufCtl.offset);
    fuses.ddi_a_present = (ddi_a & reg::kDdiInitDisplayDetected) != 0;
    fuses.ddi_a_4_lanes = (ddi_a & reg::kDdiA4Lanes) != 0;
  }
  return fuses;
}

Capabilities fused_capabilities(const Chip& chip, const Fuses& fuses) {
  Capabilities c = capabilities(chip);
  if (fuses.display_absent) {
    c.outputs = 0;
    c.pipes = 0;
    c.edp_transcoder = false;
    return c;
  }
  if (fuses.pipe_c_disabled && c.pipes > 2) c.pipes = 2;
  if (is_pch_split(chip.platform) && fuses.crt_disabled) c.outputs &= ~uint32_t{kOutputVga};
  if (is_ddi(chip.platform)) {
    if (!fuses.ddi_a_present) c.outputs &= ~uint32_t{kOutputDdiA};
    if (!fuses.ddi_b_present) c.outputs &= ~uint32_t{kOutputDdiB};
    if (!fuses.ddi_c_present) c.outputs &= ~uint32_t{kOutputDdiC};
    if (!fuses.ddi_d_present) c.outputs &= ~uint32_t{kOutputDdiD};
    if (fuses.ddi_a_4_lanes) c.outputs &= ~uint32_t{kOutputDdiE};
  }
  return c;
}

uint32_t pll_reference_khz(Platform platform) {
  if (is_gen2(platform)) return 48000;
  if (is_gen3(platform) || is_gen4(platform)) return 96000;
  if (is_vlv_or_chv(platform)) return 100000;
  if (is_ddi(platform)) return 2700000;
  return 120000;   // Ironlake to Ivy Bridge PCH PLLs
}

uint32_t wrpll_non_ssc_reference_khz(const Fuses& fuses) {
  return fuses.wrpll_ref_24mhz ? 24000 : 135000;
}

}  // namespace hardware::intel_display_legacy
