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

// The INTF timing engine (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.9, 5.10, 15.3, section 18 item 16): the mode adjustments for DP
// widebus, DSI DSC and bonded DSI, the timing registers and their formulas, programmable fetch, the PINGPONG mux, the tear check and
// vsync source of DPU >= 5, the INTF watchdog timer of DPU >= 8, frame and line counters, and the INTF MISR.
//
// One Intf object per INTF in use; the display path that owns it serializes its calls (INTF_CONFIG and INTF_MUX are read-modify-
// written, section 6).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMisr.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTearCheck.hpp"

namespace hardware::qcom_display {

namespace intf_reg {
inline constexpr uint32_t kTimingEngineEn = 0x000, kConfig = 0x004, kHsyncCtl = 0x008, kVsyncPeriodF0 = 0x00c, kVsyncPulseWidthF0 = 0x014,
                          kDisplayVStartF0 = 0x01c, kDisplayVEndF0 = 0x024, kActiveVStartF0 = 0x02c, kActiveVEndF0 = 0x034,
                          kDisplayHctl = 0x03c, kActiveHctl = 0x040, kBorderColor = 0x044, kUnderflowColor = 0x048, kHsyncSkew = 0x04c,
                          kPolarityCtl = 0x050, kConfig2 = 0x060, kDisplayDataHctl = 0x064, kActiveDataHctl = 0x068, kPanelFormat = 0x090,
                          kFrameLineCountEn = 0x0a8, kFrameCount = 0x0ac, kLineCount = 0x0b0, kProgFetchStart = 0x170, kMisrCtrl = 0x180,
                          kMisrSignature = 0x184, kWatchdogCtl = 0x230, kWatchdogCtl2 = 0x234, kWatchdogLoad = 0x238, kMux = 0x25c,
                          kStatus = 0x26c, kTearMdpVsyncSel = 0x280, kTearBase = 0x284;
inline constexpr uint32_t kConfigActiveH = 1u << 29, kConfigActiveV = 1u << 30, kConfigProgFetch = 1u << 31;
inline constexpr uint32_t kConfig2DatabusWiden = 1u << 0, kConfig2DataHctlEn = 1u << 4, kConfig2DceDataCompress = 1u << 12;
inline constexpr uint32_t kPolarityHsyncLow = 1u << 0, kPolarityVsyncLow = 1u << 1;
inline constexpr uint32_t kPanelFormatFixed = 0x21u << 8;
inline constexpr uint32_t kUnderflowColorValue = 0xff, kFrameLineCountEnValue = 3;
inline constexpr uint32_t kMuxNone = 0xf;
}  // namespace intf_reg

// A display mode in DRM terms (pixels and lines).
struct DisplayMode {
  uint32_t hdisplay, hsync_start, hsync_end, htotal;
  uint32_t vdisplay, vsync_start, vsync_end, vtotal;
  uint32_t refresh_hz;
  bool hsync_negative, vsync_negative;
};

// How the INTF carries the mode.
struct IntfTimingOptions {
  bool wide_bus = false;       // DP: front porches into back porches, then every horizontal value halved; DSI: data width halved
  bool bonded_dsi = false;     // each of two INTFs receives half of the horizontal values
  bool dsc = false;            // DSC compression (DSI); width = ceil(width * bpp / (bpc * 3)), data width from dce_bytes_per_line
  uint32_t dsc_bpp = 0;        // compressed bits per pixel (integer)
  uint32_t dsc_bpc = 0;        // bits per component of the uncompressed stream
  uint32_t dce_bytes_per_line = 0;
};

// The parameters the formulas of 5.9 work on.
struct IntfTiming {
  uint32_t width, height, xres, yres;
  uint32_t h_back_porch, h_front_porch, hsync_pulse_width;
  uint32_t v_back_porch, v_front_porch, vsync_pulse_width;
  uint32_t hsync_skew;
  bool hsync_negative, vsync_negative;
  bool wide_bus, compression;
  uint32_t dce_bytes_per_line;
};
// From a mode with the adjustments of 5.9. BadArgument for a mode whose sync and blanking are out of order or a DSC setup without bpp
// or bpc.
[[nodiscard]] BlockError compute_intf_timing(const DisplayMode& mode, IntfType type, const IntfTimingOptions& options, IntfTiming* out);

// The register values of the timing engine.
struct IntfTimingRegisters {
  uint32_t hsync_ctl, vsync_period_f0, vsync_pulse_width_f0;
  uint32_t display_v_start, display_v_end, active_v_start, active_v_end;
  uint32_t display_hctl, active_hctl, display_data_hctl, active_data_hctl;
  uint32_t polarity_ctl;
  uint32_t config_set;   // CONFIG bits 29/30 to set (the others are preserved)
  uint32_t config2;
};
// The formulas of 5.9. BadArgument when a value does not fit its 16-bit field.
[[nodiscard]] BlockError compute_intf_registers(const IntfTiming& timing, IntfType type, uint8_t dpu_major, IntfTimingRegisters* out);

// The panel's bits per component as SRC_FORMAT bpc codes (0 = 4 bits, 1 = 5, 2 = 6, 3 = 8); YUV is sent with 8-bit codes.
struct PanelFormat {
  uint8_t bpc_g, bpc_b, bpc_r;
  bool yuv;
};
constexpr uint32_t encode_panel_format(const PanelFormat& format) {
  return format.yuv ? (3u | 3u << 2 | 3u << 4 | intf_reg::kPanelFormatFixed)
                    : ((format.bpc_g & 3u) | (format.bpc_b & 3u) << 2 | (format.bpc_r & 3u) << 4 | intf_reg::kPanelFormatFixed);
}

struct ProgFetch {
  bool enable;
  uint32_t start;
};
// 5.9: no early fetch when vbp + vpw >= the catalog's worst-case lines, else min(vfp, wc - sof) lines before the end of the frame.
ProgFetch compute_prog_fetch(const IntfTiming& timing, uint32_t worst_case_lines);

class Intf {
 public:
  Intf(driver::IRegisterSpace& mdp, const Catalog& catalog, const IntfConfig& intf)
      : mdp_(mdp), catalog_(catalog), intf_(intf), tear_(mdp, intf.base + intf_reg::kTearBase) {}

  uint8_t id() const { return intf_.id; }
  IntfType type() const { return intf_.type; }

  // Writes every timing register (5.9): the computed values, BORDER_COLOR 0, UNDERFLOW_COLOR 0xff, HSYNC_SKEW, FRAME_LINE_COUNT_EN 3,
  // CONFIG (bits 29/30 set, the others kept), PANEL_FORMAT, and on DPU >= 5 CONFIG2 and the data HCTL registers.
  [[nodiscard]] BlockError program_timing(const IntfTiming& timing, const PanelFormat& format);
  void enable_timing_engine(bool on) { mdp_.write32(reg(intf_reg::kTimingEngineEn), on ? 1u : 0u); }
  // INTF_STATUS bit 0.
  bool timing_engine_running() { return (mdp_.read32(reg(intf_reg::kStatus)) & 1u) != 0; }

  // CONFIG bit 31 (read-modify-write) and PROG_FETCH_START when enabled.
  void set_prog_fetch(const ProgFetch& fetch);

  // MUX [3:0]: the PINGPONG feeding this INTF, or kNoBlock for none (0xf).
  [[nodiscard]] BlockError bind_pingpong(uint8_t pingpong);

  // DPU >= 5: the tear check in the INTF and its vsync source (TEAR_MDP_VSYNC_SEL [3:0]).
  [[nodiscard]] BlockError tear_check(TearCheck** out);
  [[nodiscard]] BlockError set_vsync_source(uint8_t source);

  // DPU >= 8: watchdog timer 0 of the INTF (15.3): LOAD, CTL = 1, CTL2 = heartbeat | enable | 16-tick select, vsync source 15.
  [[nodiscard]] BlockError start_watchdog(uint32_t fps);
  [[nodiscard]] BlockError stop_watchdog();

  uint32_t frame_count() { return mdp_.read32(reg(intf_reg::kFrameCount)); }
  uint32_t line_count() { return mdp_.read32(reg(intf_reg::kLineCount)); }

  void start_misr() { misr_setup(mdp_, reg(intf_reg::kMisrCtrl), misr_reg::kInputIntf); }
  [[nodiscard]] MisrRead read_misr(uint32_t* value) { return misr_collect(mdp_, reg(intf_reg::kMisrCtrl), reg(intf_reg::kMisrSignature), value); }

 private:
  uint32_t reg(uint32_t offset) const { return intf_.base + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const IntfConfig& intf_;
  TearCheck tear_;
};

}  // namespace hardware::qcom_display
