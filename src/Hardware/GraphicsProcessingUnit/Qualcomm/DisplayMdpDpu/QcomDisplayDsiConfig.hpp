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

// The DSI host's identity and clocks (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.5, 7.6 step 3, 7.9, 12.4): the version detection of
// 7.5 (old v2 host or 6G, and the 4-byte register shift of 6G), the configuration table of 7.9 (supplies with their loads, bus
// clocks, base addresses and so the controller index), the version-gated host features, and the link clock computation of 12.4.
//
// Pure functions over a register space and integers (no floating point in the AArch64 kernel).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::qcom_display {

enum class DsiGeneration : uint8_t { V2, SixG };

// 6G HW_VERSION values (major [31:28], minor [27:16], step [15:0]) of the version gates of 7.9.
constexpr uint32_t dsi_6g_version(uint32_t major, uint32_t minor, uint32_t step = 0) { return (major << 28) | (minor << 16) | step; }

struct DsiVersion {
  DsiGeneration generation = DsiGeneration::SixG;
  uint32_t value = 0;            // 6G: HW_VERSION at 0x0; v2: DSI_VERSION at 0x1f0
  uint32_t register_shift = 0;   // 4 on 6G (every register but HW_VERSION), 0 on v2
  uint32_t major() const { return generation == DsiGeneration::V2 ? value >> 24 : value >> 28; }
};

enum class DsiVersionStatus : uint8_t {
  Ok,
  Unsupported,   // an old host with MAJOR above 2, or a 6G scratch word whose shifted DSI_VERSION MAJOR is not 3
  DeviceGone,    // the host reads all ones (no clock, no power)
};

// 7.5 step 1 (needs the AHB clock on).
[[nodiscard]] DsiVersionStatus detect_dsi_version(driver::IRegisterSpace& regs, DsiVersion* out);

struct DsiSupply {
  const char* name;
  uint32_t load_ua;   // 0: the table gives no load (a regulator that is only switched)
};

inline constexpr uint32_t kDsiMaxSupplies = 6, kDsiMaxBusClocks = 4, kDsiMaxVersions = 6, kDsiMaxBases = 3;

// One row of the host table of 7.9.
struct DsiHostConfig {
  const char* name;
  DsiGeneration generation;
  uint32_t versions[kDsiMaxVersions];     // 6G HW_VERSION values of the row (v2: unused)
  uint8_t version_count;
  uint64_t io_start[kDsiMaxBases];        // base addresses; the controller index is given by io_index
  uint8_t io_index[kDsiMaxBases];
  uint8_t io_count;
  DsiSupply supplies[kDsiMaxSupplies];
  uint8_t supply_count;
  const char* bus_clocks[kDsiMaxBusClocks];
  uint8_t bus_clock_count;
};

// The row for a detected version; null when the table has none (an old host of MAJOR 0 or 1, an unknown 6G minor).
const DsiHostConfig* find_dsi_config(const DsiVersion& version);
// The controller index (0 = DSI0, 1 = DSI1) of the host whose `dsi_ctrl` region starts at `base`; -1 when the row does not list it.
int32_t dsi_controller_index(const DsiHostConfig& config, uint64_t base);

// The version-gated host features of 7.9.
struct DsiFeatures {
  bool v2_host_ops = false;              // 6G >= 2.0: the "v2" host operations, a DMA buffer in the display address space, byte_intf
  bool block_dma_within_frame = false;   // 6G >= 1.2
  bool burst_mode = false;               // 6G >= 1.3: CMD_MDP_CTRL2 BURST_MODE
  bool clk_pre_extend = false;           // 6G >= 1.1: T_CLK_PRE_EXTEND
  bool rdbk_clear = false;               // 6G >= 1.1: RDBK_DATA_CTRL clear before a read
  bool widebus = false;                  // 6G >= 2.5.0 (also DATABUS_WIDEN for DSC video)
  bool reparent_link_sources = false;    // 6G >= 2.9: byte_src / pixel_src re-parented to the PHY PLL
};
DsiFeatures dsi_features(const DsiVersion& version);

// A display mode as the panel gives it.
struct DsiMode {
  uint64_t clock_hz;   // pixel clock of the whole mode
  uint32_t hdisplay, hsync_start, hsync_end, htotal;
  uint32_t vdisplay, vsync_start, vsync_end, vtotal;
};

struct DsiLinkRequest {
  DsiMode mode;
  uint32_t bpp = 24;            // uncompressed bits per pixel of the host format (16, 18, 24, 30)
  uint32_t lanes = 4;           // 1 .. 4 (C-PHY: trios 1 .. 3)
  bool cphy = false;
  bool bonded = false;          // two hosts drive one panel, each gets half the line
  bool dsc = false;
  uint32_t dsc_bpp = 0;         // integer compressed bits per pixel (Linux supports integer values only)
  uint32_t dsc_bpc = 8;         // bits per component
  bool byte_intf_div_2 = false; // the PHY asks for the byte interface clock at half the byte clock
};

struct DsiLinkClocks {
  uint64_t pixel_hz;
  uint64_t byte_hz;
  uint64_t bit_hz;              // per lane
  uint64_t escape_hz;
  uint64_t byte_intf_hz;        // 0 when the host has no byte_intf clock (6G below 2.0, v2)
  uint64_t source_hz;           // v2 only: `src` = pclk * bpp / 8
  uint32_t escape_divider;      // v2 only: byte clock / escape clock
};

enum class DsiClockError : uint8_t {
  None,
  BadArgument,          // no clock, no lanes, more lanes than the PHY has, an empty or inconsistent mode, DSC without its parameters
  Overflow,             // a product does not fit 64 bits
  NoEscapeDivider,      // v2: no divider 1 .. 16 gives an escape clock of 20 .. 5 MHz
};

inline constexpr uint64_t kDsi6gEscapeHz = 19'200'000;

// 12.4 and 7.6 step 3.
[[nodiscard]] DsiClockError compute_dsi_link_clocks(const DsiLinkRequest& request, const DsiVersion& version, DsiLinkClocks* out);

}  // namespace hardware::qcom_display
