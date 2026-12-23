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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"

namespace hardware::qcom_display {

namespace {

inline constexpr uint32_t kDead = 0xffffffffu;
// 7.5: DSI_VERSION of the old host at 0x1f0; on 6G that word is scratch and the version sits 4 bytes higher.
inline constexpr uint32_t kVersionOffset = dsi_reg::dsi::kVersion;
static_assert(kVersionOffset == 0x1f0 && dsi_reg::dsi::k6gHwVersion == 0x0);
inline constexpr uint32_t kVersionMajorShift = 24;

// The host table of 7.9, in its order.
constexpr DsiHostConfig kDsiConfigs[] = {
    {"8064", DsiGeneration::V2, {}, 0, {0x4700000, 0x5800000}, {0, 1}, 2,
     {{"vdda", 100000}, {"avdd", 10000}, {"vddio", 100000}}, 3, {"core_mmss", "iface", "bus"}, 3},
    {"msm8974-apq8084", DsiGeneration::SixG, {0x10000000, 0x10000002, 0x10010000, 0x10010001, 0x10020000}, 5, {0xfd922800, 0xfd922b00}, {0, 1}, 2,
     {{"vdd", 150000}, {"vdda", 100000}, {"vddio", 100000}}, 3, {"mdp_core", "iface", "bus", "core_mmss"}, 4},
    {"msm8994", DsiGeneration::SixG, {0x10030000}, 1, {0xfd998000, 0xfd9a0000}, {0, 1}, 2,
     {{"vdda", 100000}, {"vddio", 100000}, {"vcca", 10000}, {"vdd", 100000}, {"lab_reg", 0}, {"ibb_reg", 0}}, 6,
     {"mdp_core", "iface", "bus", "core_mmss"}, 4},
    {"msm8916", DsiGeneration::SixG, {0x10030001}, 1, {0x1a98000}, {0}, 1, {{"vdda", 100000}, {"vddio", 100000}}, 2,
     {"mdp_core", "iface", "bus"}, 3},
    {"msm8996", DsiGeneration::SixG, {0x10040001}, 1, {0x994000, 0x996000}, {0, 1}, 2,
     {{"vdda", 18160}, {"vcca", 17000}, {"vddio", 100000}}, 3, {"mdp_core", "iface", "bus", "core_mmss"}, 4},
    {"msm8976", DsiGeneration::SixG, {0x10040002}, 1, {0x1a94000, 0x1a96000}, {0, 1}, 2, {{"vdda", 100000}, {"vddio", 100000}}, 2,
     {"mdp_core", "iface", "bus"}, 3},
    {"msm8998", DsiGeneration::SixG, {0x20000000}, 1, {0xc994000, 0xc996000}, {0, 1}, 2, {{"vdd", 367000}, {"vdda", 62800}}, 2,
     {"iface", "bus", "core"}, 3},
    {"sdm660", DsiGeneration::SixG, {0x20010000}, 1, {0xc994000, 0xc996000}, {0, 1}, 2, {{"vdda", 12560}}, 1,
     {"iface", "bus", "core", "core_mmss"}, 4},
    {"sdm845", DsiGeneration::SixG, {0x20020001, 0x20030000, 0x20030001, 0x20040000, 0x20040001, 0x20060000}, 6,
     {0xae94000, 0xae96000, 0x5e94000}, {0, 1, 0}, 3, {{"vdda", 21800}, {"refgen", 0}}, 2, {"iface", "bus"}, 2},
    {"sc7280", DsiGeneration::SixG, {0x20050000}, 1, {0xae94000, 0xae96000}, {0, 1}, 2, {{"vdda", 8350}, {"refgen", 0}}, 2, {"iface", "bus"}, 2},
    {"sa8775p", DsiGeneration::SixG, {0x20050001}, 1, {0xae94000, 0xae96000}, {0, 1}, 2, {{"vdda", 8300}, {"refgen", 0}}, 2, {"iface", "bus"}, 2},
    {"sm8550", DsiGeneration::SixG, {0x20070000}, 1, {0xae94000, 0xae96000}, {0, 1}, 2, {{"vdda", 16800}}, 1, {"iface", "bus"}, 2},
    {"sm8650", DsiGeneration::SixG, {0x20080000}, 1, {0xae94000, 0xae96000}, {0, 1}, 2, {{"vdda", 16600}}, 1, {"iface", "bus"}, 2},
    {"sm8750", DsiGeneration::SixG, {0x20090000}, 1, {0xae94000, 0xae96000}, {0, 1}, 2, {{"vdda", 16600}}, 1, {"iface", "bus"}, 2},
    {"kaanapali", DsiGeneration::SixG, {0x200a0000}, 1, {0x9ac0000, 0x9ac3000}, {0, 1}, 2, {{"vdda", 16600}}, 1, {"iface", "bus"}, 2},
};

[[nodiscard]] bool mul(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

}  // namespace

DsiVersionStatus detect_dsi_version(driver::IRegisterSpace& regs, DsiVersion* out) {
  *out = DsiVersion{};
  const uint32_t old_version = regs.read32(kVersionOffset);
  if (old_version == kDead) [[unlikely]] return DsiVersionStatus::DeviceGone;
  if (old_version != 0) {
    if ((old_version >> kVersionMajorShift) > 2) [[unlikely]] return DsiVersionStatus::Unsupported;
    out->generation = DsiGeneration::V2;
    out->value = old_version;
    out->register_shift = 0;
    return DsiVersionStatus::Ok;
  }
  const uint32_t shifted = regs.read32(kVersionOffset + 4);
  if (shifted == kDead) [[unlikely]] return DsiVersionStatus::DeviceGone;
  if ((shifted >> kVersionMajorShift) != 3) [[unlikely]] return DsiVersionStatus::Unsupported;
  const uint32_t hw_version = regs.read32(dsi_reg::dsi::k6gHwVersion);
  if (hw_version == kDead) [[unlikely]] return DsiVersionStatus::DeviceGone;
  out->generation = DsiGeneration::SixG;
  out->value = hw_version;
  out->register_shift = 4;
  return DsiVersionStatus::Ok;
}

const DsiHostConfig* find_dsi_config(const DsiVersion& version) {
  for (const DsiHostConfig& config : kDsiConfigs) {
    if (config.generation != version.generation) continue;
    if (version.generation == DsiGeneration::V2) {
      if (version.major() == 2) return &config;   // the only old host the table has (APQ8064)
      continue;
    }
    for (uint32_t i = 0; i < config.version_count; ++i)
      if (config.versions[i] == version.value) return &config;
  }
  return nullptr;
}

int32_t dsi_controller_index(const DsiHostConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < config.io_count; ++i)
    if (config.io_start[i] == base) return config.io_index[i];
  return -1;
}

DsiFeatures dsi_features(const DsiVersion& version) {
  DsiFeatures f;
  if (version.generation != DsiGeneration::SixG) return f;
  const uint32_t v = version.value;
  f.v2_host_ops = v >= dsi_6g_version(2, 0);
  f.block_dma_within_frame = v >= dsi_6g_version(1, 2);
  f.burst_mode = v >= dsi_6g_version(1, 3);
  f.clk_pre_extend = v >= dsi_6g_version(1, 1);
  f.rdbk_clear = v >= dsi_6g_version(1, 1);
  f.widebus = v >= dsi_6g_version(2, 5);
  f.reparent_link_sources = v >= dsi_6g_version(2, 9);
  return f;
}

DsiClockError compute_dsi_link_clocks(const DsiLinkRequest& request, const DsiVersion& version, DsiLinkClocks* out) {
  *out = DsiLinkClocks{};
  const DsiMode& m = request.mode;
  const uint32_t max_lanes = request.cphy ? 3u : 4u;
  if (m.clock_hz == 0 || request.bpp == 0 || request.lanes == 0 || request.lanes > max_lanes) [[unlikely]] return DsiClockError::BadArgument;
  if (m.hdisplay == 0 || m.htotal < m.hdisplay || m.vdisplay == 0 || m.vtotal < m.vdisplay) [[unlikely]] return DsiClockError::BadArgument;
  uint64_t pclk = m.clock_hz;
  if (request.dsc) {
    const uint32_t bpc = request.dsc_bpc;
    if (request.dsc_bpp == 0 || (bpc != 8 && bpc != 10 && bpc != 12)) [[unlikely]] return DsiClockError::BadArgument;
    // 12.4: the compressed line is ceil(hdisplay * bpp / (bpc * 3)) pixel clocks; the porches stay.
    const uint64_t new_hdisplay = (uint64_t{m.hdisplay} * request.dsc_bpp + bpc * 3 - 1) / (bpc * 3);
    const uint64_t new_htotal = uint64_t{m.htotal} - m.hdisplay + new_hdisplay;
    uint64_t product;
    if (!mul(pclk, new_htotal, &product)) [[unlikely]] return DsiClockError::Overflow;
    pclk = product / m.htotal;
  }
  if (request.bonded) pclk /= 2;
  uint64_t pclk_bits;
  if (!mul(pclk, request.bpp, &pclk_bits)) [[unlikely]] return DsiClockError::Overflow;
  const uint64_t byte_divisor = uint64_t{request.lanes} * (request.cphy ? 16u : 8u);
  const uint64_t byte = pclk_bits / byte_divisor;
  out->pixel_hz = pclk;
  out->byte_hz = byte;
  out->bit_hz = byte * (request.cphy ? 7u : 8u);
  if (version.generation == DsiGeneration::SixG) {
    out->escape_hz = kDsi6gEscapeHz;
    if (dsi_features(version).v2_host_ops) out->byte_intf_hz = request.byte_intf_div_2 ? byte / 2 : byte;
    return DsiClockError::None;
  }
  // v2: the escape clock is the byte clock behind a 4-bit divider; take the highest of 20 .. 5 MHz that a divider 1 .. 16 reaches.
  out->source_hz = pclk_bits / 8;
  const uint64_t byte_mhz = byte / 1'000'000;
  for (uint64_t escape_mhz = 20; escape_mhz >= 5; --escape_mhz) {
    const uint64_t divider = (byte_mhz + escape_mhz - 1) / escape_mhz;
    if (divider >= 1 && divider <= 16) {
      out->escape_divider = static_cast<uint32_t>(divider);
      out->escape_hz = byte / divider;
      return DsiClockError::None;
    }
  }
  return DsiClockError::NoEscapeDivider;
}

}  // namespace hardware::qcom_display
