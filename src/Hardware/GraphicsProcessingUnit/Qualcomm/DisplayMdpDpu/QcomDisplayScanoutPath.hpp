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

// The display path as the display device (QcomDisplayDevice) sees it, whatever core drives it: the DPU (DpuScanout, 10.1 / 12.1),
// MDP5 (Mdp5Scanout, 5.16 / 7.3 / 10.4) or MDP4 (Mdp4Scanout, 5.17 / 7.4 / 10.4). Each shows one linear XRGB8888 surface of the
// mode's size on one interface, and keeps the order around the connector of QcomDisplayOutput.hpp: the output is enabled first, then
// enable() starts the path and waits for its first frame; disable() stops the interface's timing engine and releases the path before the
// output is turned off.
//
// Concurrency: thread context only; the display device serializes every call with its lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"

namespace hardware::qcom_display {

enum class ScanoutError : uint8_t {
  None,
  BadArgument,         // a surface unlike the mode, a mode the INTF formulas refuse, an odd width for a mixer pair
  NoIntf,              // the core has no interface for this controller
  Resources,           // the blocks are not available (DPU: rm_error(); MDP5: no pipe or mixer, the SMP pool too small)
  BandwidthExceeded,   // 15.1: the mode needs more than the catalog's max_bw_high
  Block,               // a block refused its programming
  Interrupt,           // the INTF has no vsync interrupt
  Commit,              // the first frame did not complete
  NotActive,           // flip() without an enabled path
};

inline const char* scanout_error_name(ScanoutError error) {
  switch (error) {
    case ScanoutError::None: return "none";
    case ScanoutError::BadArgument: return "mode or surface refused";
    case ScanoutError::NoIntf: return "no INTF for the controller";
    case ScanoutError::Resources: return "display blocks not available";
    case ScanoutError::BandwidthExceeded: return "bandwidth exceeded";
    case ScanoutError::Block: return "block programming refused";
    case ScanoutError::Interrupt: return "no vsync interrupt";
    case ScanoutError::Commit: return "first frame did not complete";
    case ScanoutError::NotActive: return "no display path";
  }
  return "unknown";
}

// A linear XRGB8888 buffer in device-reachable memory (memory order B, G, R, x).
struct ScanoutSurface {
  uint64_t address = 0;
  uint32_t pitch = 0;
  uint32_t width = 0, height = 0;
};

struct ScanoutRequest {
  DisplayMode mode{};
  uint32_t pixel_khz = 0;
  IntfType type = IntfType::Dp;
  uint8_t controller = 0;            // the DSI or DP controller index of the INTF (7.9)
  IntfTimingOptions options{};       // wide bus, DSC, bonded DSI
  PanelFormat panel{3, 3, 3, false};   // bits per component of the link (3 = 8 bits)
  bool periph_flush = false;         // DP controllers from 1.2: the CTL PERIPH bit with the INTF flush (12.7.5)
  ScanoutSurface surface{};
};

class IScanout {
 public:
  // The whole path for `request` (an enabled path is disabled first). On failure nothing stays reserved, the interface is off.
  [[nodiscard]] virtual ScanoutError enable(const ScanoutRequest& request) = 0;
  // The interface's timing engine off, the path's blocks unstaged and released.
  virtual void disable() = 0;
  virtual bool active() const = 0;
  // Whether the core can carry `mode` at all (sizes within its mixers and pipes, a fetch buffer large enough); the device offers only
  // modes that fit both the output and the path.
  virtual bool mode_fits(const DisplayMode& mode, uint32_t pixel_khz) const = 0;

 protected:
  IScanout() = default;
  ~IScanout() = default;
};

// INTF PANEL_FORMAT bpc code (5.9: 0 = 4, 1 = 5, 2 = 6, 3 = 8 bits) back to bits.
constexpr uint32_t panel_bpc_bits(uint8_t code) { return code == 0 ? 4 : code == 1 ? 5 : code == 2 ? 6 : 8; }

}  // namespace hardware::qcom_display
