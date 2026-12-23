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

// One MIPI DSI port of RP1 on BCM2712 boards (docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 2, 6, 7 and 9): a DesignWare DSI host fed by a
// scanout DMA engine through an internal DPI bus, its D-PHY (programmed through the test interface), the MIPI configuration block, and the port's two
// clock channels (CLK_MIPIx_CFG for the registers, CLK_MIPIx_DPI for the internal bus).
//
// Life cycle: bind() (configuration clock, MIPI CFG, the DMA interrupt enable) -> enable() (host and PHY up in command mode: panel commands may be sent)
// -> start_video() (video mode, the engine runs) -> stop_video() -> disable() (host and PHY off) -> unbind().
//
// Not synchronized: the display device serializes calls and holds its interrupt-masking lock around flip() and interrupt(). enable(), transfer(),
// stop_video() and disable() sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_display {

enum class Rp1DsiFormat : uint8_t { Rgb888, Rgb666, Rgb666Packed, Rgb565 };
// Bits per pixel on the link (MIPI DSI: loosely packed 18-bit takes 3 bytes).
uint32_t rp1_dsi_bpp(Rp1DsiFormat format);
// DPI_COLOR_CODING (step 2).
uint32_t rp1_dsi_color_coding(Rp1DsiFormat format);

struct Rp1DsiPanel {
  uint8_t lanes = 4;                    // 1..4
  Rp1DsiFormat format = Rp1DsiFormat::Rgb888;
  uint8_t virtual_channel = 0;          // 0..3
  bool burst = false;                   // video burst mode
  bool sync_pulses = false;             // sync pulses rather than sync events
  bool lp_commands = false;             // commands in low-power mode (MIPI_DSI_MODE_LPM)
  bool no_eot = false;                  // the panel forbids EoT packets
  bool non_continuous_clock = false;    // the clock lane may stop between transfers
  uint8_t pn_swap = 0;                  // bit 0 clock lane, bits 1..4 data lanes 0..3: P and N swapped
};

// Step 1: bpp * min(pixel kHz, 200000) * 125 / lanes Hz, clamped to 10..187.5 MHz.
uint64_t rp1_dsi_byte_clock(uint32_t clock_khz, uint32_t bpp, uint32_t lanes);
inline constexpr uint64_t kRp1DsiMinByteHz = 10'000'000, kRp1DsiMaxByteHz = 187'500'000;
inline constexpr uint64_t kRp1DsiRefclkHz = 50'000'000;   // the crystal

// The D-PHY PLL: fvco = M / N * refclk, N 1..99 with refclk / N in 5..40 MHz, M even below 300 (section 6). Empty when the best pair is 1/64 or more off.
struct Rp1DphyPll {
  uint32_t n, m;
  uint64_t vco_hz;
};
[[nodiscard]] Optional<Rp1DphyPll> rp1_dphy_pll(uint64_t refclk_hz, uint64_t vco_hz);
// The row of the hsfreqrange table for a lane rate: the first whose maximum is at least the rate, the last above 1500 Mbit/s. Null below 80 or above
// 1500 Mbit/s (the driver reports an error there; this unit refuses the mode).
const table::Rp1DphyRow* rp1_dphy_row(uint64_t lane_rate_hz);

// Everything enable() writes that depends on the panel and the mode, worked out before any write.
struct Rp1DsiPlan {
  uint32_t bpp;
  uint64_t byte_clock_hz;        // after the PLL: vco / 8
  Rp1DphyPll pll;
  const table::Rp1DphyRow* row;
  uint32_t vid_mode_cfg, cmd_mode_cfg, pckhdl_cfg;
  uint32_t to_cnt_cfg, clkmgr_cfg, escape_divider;
  uint32_t hsa, hbp, hline, vsa, vbp, vfp, vactive, packet_size;
  uint32_t lp_cmd_tim;
  uint32_t lpclk_ctrl;
  rp1reg::ClockSource dpi_source;
  uint64_t dpi_hz;
};
[[nodiscard]] Optional<Rp1DsiPlan> rp1_dsi_plan(const Rp1DsiPanel& panel, const DisplayMode& mode);

// The engine's colour words for a framebuffer on a DSI pixel format (step 11).
Rp1ColourWords rp1_dsi_colour(Rp1Format framebuffer, Rp1DsiFormat format);

// VID_MODE_CFG mode codes; CMD_MODE_CFG for all-LP commands and the acknowledge request.
inline constexpr uint32_t kRp1DsiModeSyncPulses = 0, kRp1DsiModeSyncEvents = 1, kRp1DsiModeBurst = 2;
inline constexpr uint32_t kRp1DsiCmdAllLp = 0x010f7f00, kRp1DsiCmdAckRequest = 1u << 1;
inline constexpr uint32_t kRp1DsiFifosEmpty = 0x5;   // CMD_PKT_STATUS [3:0]: command and payload write FIFOs empty
inline constexpr uint32_t kRp1DsiReadEmpty = 1u << 4, kRp1DsiReadBusy = 1u << 6;
inline constexpr uint32_t kRp1MipiDmaInterrupt = 1u << 1;

// A DSI packet (MIPI DSI): data type, payload (short: up to two parameter bytes), and for a read the answer buffer.
struct Rp1DsiMessage {
  uint8_t data_type = 0;
  ConstByteView tx;
  ByteView rx;
  bool low_power = false;
  bool request_ack = false;
};
// The 32-bit packet header of GEN_HDR: data type [5:0], virtual channel [7:6], then the word count (long) or the two parameters (short).
uint32_t rp1_dsi_header(uint8_t data_type, uint8_t virtual_channel, ConstByteView tx, bool is_long);
// The packet types are the MIPI DSI ones of Vc4DisplayDsi.hpp (dsi_type_is_long, dsi_type_is_read).

enum class Rp1DsiPort : uint8_t { Dsi0, Dsi1 };

class Rp1Dsi {
 public:
  Rp1Dsi(driver::IRegisterSpace& dma, driver::IRegisterSpace& host, driver::IRegisterSpace& mipi, Rp1ClockGenerator& clocks, driver::ITimeSource& time,
         Rp1DsiPort port, const Rp1DsiPanel& panel)
      : dma_(dma, time), host_(host), mipi_(mipi), clocks_(clocks), time_(time), port_(port), panel_(panel) {}

  // CLK_MIPIx_CFG at 25 MHz from the crystal and on; MIPI CFG = 0 (DSI), INTE = the DMA engine. BadMode for a panel of 0 or more than 4 lanes.
  [[nodiscard]] Rp1Status bind();
  void unbind();
  [[nodiscard]] Rp1Status check(const DisplayMode& mode) const;
  // Section 6 steps 1 to 10: the host in command mode with the PHY and the DPI clock running. Any failure after the first write runs disable().
  [[nodiscard]] Rp1Status enable(const DisplayMode& mode);
  // Step 11: MODE_CFG = 0, then the engine's set-up and first address.
  [[nodiscard]] Rp1Status start_video(const Rp1Framebuffer& framebuffer);
  [[nodiscard]] Rp1Status flip(const Rp1Framebuffer& framebuffer);
  // Stop the engine (100 ms drain), MODE_CFG = 1. Returns whether the engine drained.
  bool stop_video(bool poll);
  // MODE_CFG = 1, LPCLK_CTRL = 2, PWR_UP = 0, PHYRSTZ = 0, the DPI clock off (after the panel is off).
  void disable();
  // A command (section 6 "Commands"), and for a read type the answer into msg.rx (`received` gets its length).
  [[nodiscard]] Rp1Status transfer(const Rp1DsiMessage& message, uint32_t* received = nullptr);
  uint32_t interrupt();

  bool bound() const { return bound_; }
  bool enabled() const { return enabled_; }
  bool video() const { return video_; }
  const Rp1DsiPlan& plan() const { return plan_; }
  uint32_t vblanks() const { return __atomic_load_n(&vblanks_, __ATOMIC_ACQUIRE); }
  Rp1ScanoutDma& engine() { return dma_; }

 private:
  rp1reg::Clock dpi_clock() const { return port_ == Rp1DsiPort::Dsi0 ? rp1reg::Clock::Mipi0Dpi : rp1reg::Clock::Mipi1Dpi; }
  rp1reg::Clock cfg_clock() const { return port_ == Rp1DsiPort::Dsi0 ? rp1reg::Clock::Mipi0Cfg : rp1reg::Clock::Mipi1Cfg; }
  void phy_write(uint8_t code, uint8_t data);
  [[nodiscard]] bool wait_fifos_empty();

  Rp1ScanoutDma dma_;
  driver::IRegisterSpace& host_;
  driver::IRegisterSpace& mipi_;
  Rp1ClockGenerator& clocks_;
  driver::ITimeSource& time_;
  Rp1DsiPort port_;
  Rp1DsiPanel panel_;
  Rp1DsiPlan plan_{};
  DisplayMode mode_;
  Rp1Framebuffer framebuffer_;
  bool bound_ = false, enabled_ = false, video_ = false;
  uint32_t vblanks_ = 0;   // __atomic
};

inline constexpr uint64_t kRp1MipiCfgHz = 25'000'000;
// The D-PHY test codes of section 6.
inline constexpr uint8_t kDphyHsRxLane0 = 0x44, kDphyPllDividerControl = 0x19, kDphyPllInputDivider = 0x17, kDphyPllLoopDivider = 0x18;
inline constexpr uint8_t kDphyPnSwap[5] = {0x35, 0x45, 0x55, 0x85, 0x95};

}  // namespace hardware::vc4_display
