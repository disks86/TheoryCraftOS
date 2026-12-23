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

// The MDSS wrapper (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.2, 7.1, 9.3 and 14.1): its version, the UBWC static configuration it
// holds for the display blocks, and the chained interrupt that fans out to the DPU core and the DSI, HDMI and eDP controllers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

// --- MDSS registers (offsets from the `mdss` region)
namespace mdss_reg {
inline constexpr uint32_t kHwVersion = 0x000;
inline constexpr uint32_t kHwIntrStatus = 0x010;
inline constexpr uint32_t kUbwcStatic = 0x144;
inline constexpr uint32_t kUbwcCtrl2 = 0x150;
inline constexpr uint32_t kUbwcPredictionMode = 0x154;
// UBWC_STATIC fields
inline constexpr uint32_t kSwizzleShift = 0, kBankSpreadBit = 1u << 3, kHighestBankBitShift = 4, kMinAccLenShift = 8, kAmsbcBit = 1u << 10,
                          kMacrotileModeBit = 1u << 12;
}  // namespace mdss_reg

// HW_INTR_STATUS children (14.1).
enum class MdssChild : uint8_t { Mdp = 0, Dsi0 = 4, Dsi1 = 5, Hdmi = 8, Edp = 12 };
inline constexpr uint32_t kMdssChildMask = (1u << 0) | (1u << 4) | (1u << 5) | (1u << 8) | (1u << 12);

struct HwVersion {
  uint8_t major;     // [31:28]
  uint16_t minor;    // [27:16]
  uint16_t step;     // [15:0]
};
constexpr HwVersion decode_hw_version(uint32_t raw) {
  return HwVersion{static_cast<uint8_t>(raw >> 28), static_cast<uint16_t>((raw >> 16) & 0xfff), static_cast<uint16_t>(raw & 0xffff)};
}
// Linux's comparison: MDSS_HW_VERSION >= major << 28 | minor << 16 (the step counts too).
constexpr bool hw_version_at_least(uint32_t raw, uint32_t major, uint32_t minor) { return raw >= ((major << 28) | (minor << 16)); }

// --- generation (1.1)
enum class DisplayGeneration : uint8_t { Unknown, Mdp4, Mdp5, Dpu };
// From MDSS_HW_VERSION (or MDP5's MDP_HW_VERSION, same layout): DPU when the DPU catalog has major.minor (which covers the SoCs that
// have both an MDP5 and a DPU description, as the DPU model is the current one), MDP5 for any other major 1, else Unknown.
DisplayGeneration identify_generation(uint32_t mdss_hw_version);
// MDP4 has no MDSS wrapper: its own VERSION register (MDP + 0x0) holds major [31:24] (4) and minor [23:16] (the revision, 0..2).
struct Mdp4Version {
  bool is_mdp4;
  uint8_t revision;
};
constexpr Mdp4Version decode_mdp4_version(uint32_t raw) {
  return Mdp4Version{((raw >> 24) & 0xff) == 4, static_cast<uint8_t>((raw >> 16) & 0xff)};
}

// --- UBWC (9.3)
// Encoder versions, `major << 28 | minor << 16`; 0 = the SoC has no UBWC.
namespace ubwc {
inline constexpr uint32_t kNone = 0;
constexpr uint32_t version(uint32_t major, uint32_t minor) { return (major << 28) | (minor << 16); }
inline constexpr uint32_t k1p0 = version(1, 0), k2p0 = version(2, 0), k3p0 = version(3, 0), k3p1 = version(3, 1), k4p0 = version(4, 0),
                          k4p3 = version(4, 3), k5p0 = version(5, 0), k6p0 = version(6, 0), k7p0 = version(7, 0);
}  // namespace ubwc

// The SoC's UBWC parameters (the table the GPU uses too).
struct UbwcConfig {
  uint32_t version;              // ubwc::k...
  uint8_t highest_bank_bit;      // DDR highest bank bit, 13 or more
  bool disable_swizzle_level2;
  bool disable_swizzle_level3;
};

// The built-in table, by the SoC part of the machine compatible ("sdm845"). False when the SoC is not in it (the caller then needs
// the values from the device tree or the SMEM DDR information).
[[nodiscard]] bool ubwc_config_for_soc(StringView soc, UbwcConfig* out);
// The 3-bit swizzle mask: 0 with no UBWC, 7 for UBWC 1.0, else 6 less the disabled levels.
constexpr uint32_t ubwc_swizzle(const UbwcConfig& config) {
  if (config.version == ubwc::kNone) return 0;
  if (config.version == ubwc::k1p0) return 7;
  return 6u & ~(uint32_t{config.disable_swizzle_level2} << 1) & ~(uint32_t{config.disable_swizzle_level3} << 2);
}
// UBWC_CTRL_2: the version tag.
constexpr uint32_t ubwc_version_tag(uint32_t version) {
  return version >= ubwc::k7p0 ? 6 : version >= ubwc::k6p0 ? 5 : version >= ubwc::k5p0 ? 4 : version >= ubwc::k4p3 ? 3 : version >= ubwc::k4p0 ? 2
         : version >= ubwc::k3p0 ? 1 : 0;
}

enum class UbwcStatus : uint8_t {
  Ok,
  NotWritten,          // MDSS below 4.0: the wrapper has no UBWC registers to write (not an error)
  BadHighestBankBit,   // below 13, or too large for the 3-bit field
  DeviceGone,          // HW_VERSION read all ones: the wrapper is unpowered or off the bus
};
// A register that reads all ones: the block lost its power or its clock (no real version or summary register has every bit set).
inline constexpr uint32_t kDeadRead = 0xffffffffu;

// The values of 9.3 for one MDSS version. `write_static` false: nothing is written; `write_ctrl` false: CTRL_2 and PREDICTION_MODE
// are left alone (MDSS below 6.0).
struct UbwcRegisters {
  bool write_static;
  bool write_ctrl;
  uint32_t ubwc_static;
  uint32_t ctrl_2;
  uint32_t prediction_mode;
};
[[nodiscard]] UbwcStatus compute_ubwc_registers(uint32_t mdss_hw_version, const UbwcConfig& config, UbwcRegisters* out);

// A child handler of the chained interrupt: called with the child's HW_INTR_STATUS bit set; the child clears its own source.
using MdssChildHandler = void (*)(void* context, MdssChild child);

class Mdss {
 public:
  explicit Mdss(driver::IRegisterSpace& regs) : regs_(regs) {}

  uint32_t read_hw_version() { return regs_.read32(mdss_reg::kHwVersion); }
  // 7.1 steps 2 and 3: reads the version and writes UBWC_STATIC (and on MDSS >= 6.0 UBWC_CTRL_2, UBWC_PREDICTION_MODE). Call after
  // every power-up of the wrapper.
  [[nodiscard]] UbwcStatus program_ubwc(const UbwcConfig& config);
  // The chained handler (14.1): reads the summary and calls `handler` for every child bit set, in bit order. Returns the bits seen
  // (0: the interrupt was not ours, or the wrapper reads all ones). Unknown bits are not dispatched.
  uint32_t dispatch(MdssChildHandler handler, void* context);

 private:
  driver::IRegisterSpace& regs_;
};

}  // namespace hardware::qcom_display
