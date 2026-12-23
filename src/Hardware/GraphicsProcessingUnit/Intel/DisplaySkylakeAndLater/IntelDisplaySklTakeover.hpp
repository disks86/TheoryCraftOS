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

// Taking over the firmware's (GOP/VBIOS) configuration at driver load (docs/Hardware/Intel/DisplaySkylakeAndLater.md 7.2, 7.3 step 5):
//
//   decode_ddi_func_ctl     TRANS_DDI_FUNC_CTL of 12.5.1 per version: port ([30:28] on 9-11, [30:27] = port + 1 on 12+), mode, bpc,
//                           sync polarity, EDP input (the pipe of transcoder EDP), MST transport select, port width
//   IntelDisplaySklTakeover read():  the power well BIOS requests moved to the driver registers (15.1), the CD clock (12.8), every
//                           pipe transcoder and transcoder EDP (enable, function, timings, DP M/N, the pipe it drives), each pipe's
//                           source size, joiner role, planes (with their DBUF allocation, PLANE_BUF_CFG) and the DBUF slices, and
//                           for each port in use the PLL the hardware routes to it with its read-out state.
//                           keep():  adopts those PLLs for their ports (IntelDisplaySklPll::adopt), so the mode stays as it is and is
//                           released by the normal disable later.
//                           modeset_config():  the ModesetConfig of a firmware pipe, for IntelDisplaySklModeset::disable (the order
//                           of 12.1.3 / 12.5.1), when the mode is not kept.
//
// The DSI outputs (12.15) are read too: on version 11+ the two DSI transcoders (TRANS_DDI_FUNC_CTL with its input pipe and width,
// TRANSCONF, the timings, DSI_TRANS_FUNC_CONF), on Broxton/Gemini Lake the MIPI ports A and C (the DSI PLL and its link clock, device
// ready, the DPI enable, the pipe select, the lanes and format, the transcoder sizes). A pipe a DSI output drives is active with
// transcoder kTranscoderDsi0 (port A / DSI 0) or kTranscoderDsi1 (port C / DSI 1); its disable is the DSI unit's
// (IntelDisplaySklDsi / IntelDisplaySklBxtDsi), so modeset_config() refuses it. Version 14+ PLLs are inside the C10/C20/LT PHYs
// (12.6.5, 12.6.6): there the PLL manager has none (pll = -1) and the read-out of the port's PHY is taken instead (FirmwarePort::phy,
// cx0 / lt, with the link rate in port_clock) when the parts include the PHY layers; keep() then has nothing to adopt for it (the PHY
// sequences need no bookkeeping beyond the lane ownership, IntelDisplaySklCx0Phy::set_port_mode, which the owner of the port sets).
//
// Not synchronised: runs once at load, before outputs are registered.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

// DdiMode is IntelDisplaySklDdi.hpp's (Reserved marks a code the field does not define); kNoPort is IntelDisplaySklPlatform.hpp's.
const char* ddi_mode_name(DdiMode mode);

inline constexpr uint8_t kNoPipeAssigned = 0xFF;
inline constexpr uint32_t kTakeoverTranscoders = 5;   // A-D and EDP
inline constexpr uint32_t kTakeoverMaxPlanes = 8;     // universal planes per pipe, cursor excluded

struct DdiFunction {
  bool enabled = false;
  uint8_t port = kNoPort;          // port index (kPortA ...), kNoPort when the field selects none
  DdiMode mode = DdiMode::Hdmi;
  uint8_t bpc = 8;                 // 6, 8, 10, 12; 0 for a reserved code
  bool hsync_high = false, vsync_high = false;
  uint8_t edp_pipe = kNoPipeAssigned;    // transcoder EDP: the pipe its EDP input selects
  uint8_t mst_master = 0;          // version 12+ MST / 128b/132b: the master transcoder
  uint8_t lanes = 0;               // DP (and HDMI on 14+): port width + 1
  bool dp() const { return mode == DdiMode::DpSst || mode == DdiMode::DpMst || mode == DdiMode::Dp128b132b; }
};
[[nodiscard]] DdiFunction decode_ddi_func_ctl(const DisplayInfo& info, uint8_t transcoder, uint32_t value);

struct FirmwareTranscoder {
  bool present = false;            // the part has the transcoder
  bool running = false;            // TRANS_DDI_FUNC_CTL and TRANSCONF enabled
  uint32_t ddi_func_ctl = 0;
  DdiFunction function;
  uint8_t pipe = kNoPipeAssigned;
  TimingRegisters timings;
  DpMn m_n;
};

enum class JoinerRole : uint8_t { None, UncompressedPrimary, UncompressedSecondary, BigPrimary, BigSecondary, UltraPrimary, UltraSecondary };

struct FirmwarePipePlane {
  FirmwarePlane plane;
  uint16_t buf_start = 0, buf_end = 0;   // PLANE_BUF_CFG (DBUF blocks)
};

struct FirmwarePipe {
  bool active = false;             // a running transcoder drives it
  uint8_t transcoder = 0;
  uint32_t src_width = 0, src_height = 0;   // PIPESRC + 1
  JoinerRole joiner = JoinerRole::None;
  uint8_t joined_pipes = 1;        // a primary's set: 2 or 4
  uint8_t mso_links = 0;           // ICL_PIPE_DSS_CTL1 splitter on: 2 or 4 eDP MSO segments (0: off)
  uint8_t mso_overlap = 0;         // its overlap pixels [19:16]
  uint8_t planes = 0;
  FirmwarePipePlane plane[kTakeoverMaxPlanes];
};

// Version 14+: the PLL inside the port's PHY (12.6.5, 12.6.6) as its read-out found it.
enum class PhyPll : uint8_t { None, Cx0, Lt };

struct FirmwarePort {
  uint8_t port = kNoPort;
  int pll = -1;                    // index in IntelDisplaySklPll, -1 unknown or not routed (always -1 on 14+)
  bool pll_enabled = false;
  PllHwState state;
  // 14+: which PHY read-out is valid (None: the parts had no PHY layer for the port, or the port is not a message-bus PHY).
  PhyPll phy = PhyPll::None;
  Cx0PllReadout cx0;               // phy == Cx0 (C10 or C20; a TBT clock included)
  IntelDisplaySklLtPhy::Readout lt;   // phy == Lt
  // The link rate the port runs (kHz): the PLL manager's read-out below 14, the PHY's on 14+; 0 when not known or not running.
  uint32_t port_clock = 0;
};

// A DSI output the firmware left running.
struct FirmwareDsi {
  bool running = false;
  uint8_t ports = 0;               // 11+: bit 0 DSI 0 (port A), bit 1 DSI 1 (port B); Broxton/Gemini Lake: bit 0 port A, bit 1 port C
  uint8_t pipe = kNoPipeAssigned;
  uint8_t lanes = 0;
  bool command_mode = false;
  uint8_t pixel_format = 0;        // 11+: DSI_TRANS_FUNC_CONF [17:16] (6 compressed in [18:16]); BXT: MIPI_DSI_FUNC_PRG [10:7]
  uint32_t hactive = 0, vactive = 0, vtotal = 0;
  TimingRegisters timings;         // 11+: the DSI transcoder's timings
  uint32_t pll_ctl = 0;            // BXT/GLK: BXT_DSI_PLL_CTL
  uint32_t link_khz = 0;           // BXT/GLK: ratio x 19.2 MHz / 2 (0 when the PLL is not locked)
  uint32_t pixel_clock_khz = 0;    // BXT/GLK: link x lanes / bpp (video mode, uncompressed formats)
};

struct FirmwareState {
  bool cdclk_known = false;
  CdclkConfig cdclk;
  uint8_t dbuf_slices = 0;
  FirmwareTranscoder transcoder[kTakeoverTranscoders];
  FirmwarePipe pipe[4];
  uint32_t ports = 0;
  FirmwarePort port[kPortCount];
  FirmwareDsi dsi;
  // The port entry of a port, or null.
  const FirmwarePort* find_port(uint8_t port_index) const;
  // Pipes a running transcoder drives.
  uint8_t active_pipes() const;
};

enum class [[nodiscard]] TakeoverStatus : uint8_t { Ok, DeviceNotAnswering, Conflict, PllFailed };
const char* takeover_status_name(TakeoverStatus status);

// What the take-over reads through. The PLL manager, the CD clock and the power wells may be null where the caller has none (the
// matching parts of the state stay unknown / untouched).
struct TakeoverParts {
  IntelDisplaySklTranscoder& transcoder;
  IntelDisplaySklPlane& planes;
  IntelDisplaySklDbuf& dbuf;
  IntelDisplaySklCdclk* cdclk = nullptr;
  IntelDisplaySklPll* pll = nullptr;
  IntelDisplaySklPowerWells* wells = nullptr;
  // Version 14+: the PHY layers whose read-out gives a port's PLL (C10/C20 on 14-30, LT on 35). Null: left unknown.
  IntelDisplaySklCx0Phy* cx0 = nullptr;
  IntelDisplaySklLtPhy* lt = nullptr;
};

class IntelDisplaySklTakeover {
 public:
  IntelDisplaySklTakeover(driver::IRegisterSpace& registers, const DisplayInfo& info, const TakeoverParts& parts)
      : r_(registers), info_(info), parts_(parts) {}

  [[nodiscard]] TakeoverStatus read(FirmwareState* out);
  // Adopts the routed PLL of every port in `state` (Conflict when two ports' PLL states disagree, PllFailed when the PLL manager
  // refuses). On a failure what this call adopted is disowned again (the PLLs keep running).
  [[nodiscard]] TakeoverStatus keep(const FirmwareState& state);
  // The configuration IntelDisplaySklModeset::disable needs for firmware pipe `pipe` (a primary of a joined set covers its set).
  // False for a pipe that is not active or is a joiner secondary.
  [[nodiscard]] bool modeset_config(const FirmwareState& state, uint8_t pipe, ModesetConfig* out) const;

 private:
  [[nodiscard]] TakeoverStatus read_transcoder(uint8_t t, FirmwareTranscoder* out);
  void read_pipe(uint8_t pipe, FirmwarePipe* out);
  [[nodiscard]] TakeoverStatus read_port(uint8_t port, FirmwareState* state);
  [[nodiscard]] TakeoverStatus read_phy_pll(FirmwarePort* fp);
  [[nodiscard]] TakeoverStatus read_dsi(FirmwareDsi* out);
  [[nodiscard]] TakeoverStatus read_bxt_dsi(FirmwareDsi* out);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  TakeoverParts parts_;
};

}  // namespace hardware::intel_display_skl
