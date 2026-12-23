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

// MIPI DSI on Broxton and Gemini Lake (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.15, 12.15.2; registers in the vlv_dsi_regs table
// of the DsiRegisters companion, generated into IntelDisplaySklBxtDsiRegisters.hpp):
//
//   bxt_dsi_rates / bxt_dsi_pll / bxt_mipi_clock_ctl / glk_esc_clock / bxt_dsi_byte_count / bxt_dsi_port_values
//                                the values of 12.15.2: the DSI pixel clock and burst ratio (8.6.7), the PLL ratio with its per-platform
//                                limits and BXT_DSI_PLL_CTL, the link clock, the Broxton escape dividers of BXT_MIPI_CLOCK_CTL, the Gemini
//                                Lake one-hot TXESC dividers, the horizontal counts in byte clocks, and every port register value of
//                                the "prepare" step (MIPI_CTRL pipe select, D-PHY word, resolution, function, time-outs, EOT/defeature,
//                                switch counts, video mode format)
//   IntelDisplaySklBxtDsiHost    the generic packet FIFOs (LP/HS data and control, the full flags of MIPI_GEN_FIFO_STAT), panel reads
//                                (maximum return size, the request, GEN_READ_DATA_AVAIL, the data FIFO), DPI special packets
//                                (MIPI_DPI_CONTROL and SPL_PKT_SENT), the FIFO drain wait; it is the IDsiDcs of the DCS backlight and
//                                the IDsiPacketHost of the VBT sequences
//   IntelDisplaySklBxtDsi        the enable sequence of 12.15.2 (steps 1-10, with the Gemini Lake cold-boot and ULPS paths) and the
//                                disable, with undo on failure
//
// Ports: index 0 is port A (the 0x6B000 block), 1 is port C (0x6B800); a port mask has bit 0 for A and bit 1 for C.
// Thread context only (waits sleep). The host serialises its FIFOs with a mutex; enable and disable are the mode set's.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsi.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// The registers of 12.15.2 outside the two MIPI blocks.
namespace bxtdsi {
inline constexpr uint32_t kDsiPllCtl = 0x161000, kDsiPllEnable = 0x46080, kMipiClockCtl = 0x46090, kTxescClkDiv1 = 0x160004,
                          kTxescClkDiv2 = 0x160008, kGtDispPwron = 0x138090;
inline constexpr uint32_t kPllDoEnable = 1u << 31, kPllLocked = 1u << 30;
inline constexpr uint32_t kPllRatioMask = 0xFF, kDsiA16xBy2 = 1u << 8, kDsiC16xBy2 = 1u << 10, kPvdRatio1 = 1u << 16;
inline constexpr uint32_t kRefClockKhz = 19200;
inline constexpr uint32_t kBxtRatioMin = 0x22, kBxtRatioMax = 0x7D, kGlkRatioMin = 0x22, kGlkRatioMax = 0x6F;
inline constexpr uint32_t kMipioResetControl = 1u << 2;                 // BXT_P_CR_GT_DISP_PWRON
inline constexpr uint32_t kTxescDividerMask = 0x3FF;                    // MIPIO_TXESC_CLK_DIV1/2: one-hot, dividers 1-10
// BXT_MIPI_CLOCK_CTL per port: TX escape divider [31:26] / [15:10], RX divider bits 3:2 at [22:21] / [6:5], the 8x/3 divider at
// [20:19] / [4:3], RX divider bits 1:0 at [17:16] / [1:0] (port A / port C; the field positions are an open gap of the document).
struct ClockCtlFields {
  Field tx, rx_upper, by3, rx_lower;
};
inline constexpr ClockCtlFields kClockCtlPort[2] = {{{26, 6}, {21, 2}, {19, 2}, {16, 2}}, {{10, 6}, {5, 2}, {3, 2}, {0, 2}}};
inline constexpr uint32_t kBy3Divider = 2;
}  // namespace bxtdsi

[[nodiscard]] constexpr bool bxt_dsi_platform(const DisplayInfo& info) {
  return info.platform == Platform::Broxton || info.platform == Platform::GeminiLake;
}

// ------------------------------------------------------------------ computed values
struct BxtDsiRates {
  uint32_t pixel_clock_khz = 0;   // the DSI pixel clock of 8.6.7 (dual link halved, overlap, burst)
  uint32_t burst_percent = 100;   // the burst ratio x 100 (100 outside burst mode)
};
[[nodiscard]] DsiStatus bxt_dsi_rates(const VbtMipiConfig& config, const ModeTiming& mode, BxtDsiRates* out);

struct BxtDsiPll {
  uint32_t ratio = 0;
  uint32_t ctl = 0;               // BXT_DSI_PLL_CTL
  uint32_t link_khz = 0;          // ratio x 19.2 MHz / 2
};
// `ports`: the port mask. NotSupported off Broxton/Gemini Lake; BadConfig when the ratio is outside the platform's limits.
[[nodiscard]] DsiStatus bxt_dsi_pll(const DisplayInfo& info, const VbtMipiConfig& config, uint32_t pixel_clock_khz, uint8_t ports,
                                    BxtDsiPll* out);
// BXT_MIPI_CLOCK_CTL with the dividers of `ports` for the link clock, the other port's fields kept from `current`.
[[nodiscard]] uint32_t bxt_mipi_clock_ctl(uint32_t current, uint32_t link_khz, uint8_t ports);
// The same register with the fields of `ports` cleared.
[[nodiscard]] uint32_t bxt_mipi_clock_ctl_cleared(uint32_t current, uint8_t ports);

struct GlkEscClock {
  uint32_t first = 0, second = 0;   // the two dividers (1-10)
  uint32_t div1 = 0, div2 = 0;      // the one-hot register values
};
[[nodiscard]] GlkEscClock glk_esc_clock(uint32_t link_khz);

// ceil(ceil(pixels x bpp x burst ratio / 800) / lanes): a horizontal count in byte clocks.
[[nodiscard]] uint32_t bxt_dsi_byte_count(uint32_t pixels, uint32_t bpp, uint32_t lanes, uint32_t burst_percent);

struct BxtDsiPortValues {
  uint32_t pipe_select = 0;       // MIPI_CTRL [9:7]
  uint32_t dphy = 0;              // MIPI_DPHY_PARAM (and the Gemini Lake shadow MIPI_CLK_LANE_TIMING)
  uint32_t resolution = 0;        // MIPI_DPI_RESOLUTION
  uint32_t trans_hactive = 0, trans_vactive = 0, trans_vtotal = 0;
  uint32_t hactive = 0, hfp = 0, hsync = 0, hbp = 0, vfp = 0, vsync = 0, vbp = 0;
  uint32_t func_prg = 0;          // MIPI_DSI_FUNC_PRG
  uint32_t hs_tx_timeout = 0, lp_rx_timeout = 0, turn_around = 0, reset_timer = 0, init_count = 0;
  uint32_t eot_disable = 0;       // MIPI_EOT_DISABLE
  uint32_t hl_switch = 0, lp_byteclk = 0, clk_lane_switch = 0, dbi_bw = 0;
  uint32_t video_format = 0;      // MIPI_VIDEO_MODE_FORMAT (video mode only)
  uint32_t port_ctrl_bits = 0;    // BXT_MIPI_PORT_CTRL: dual link, lane configuration, dithering (DPI enable is the enable's)
  uint32_t port_ctrl_mask = 0;
  uint32_t overlap = 0;           // MIPI_CTRL [13:10] (front/back dual link)
};
struct BxtDsiOutput {
  VbtMipiConfig config;
  uint8_t ports = 1;              // bit 0 port A, bit 1 port C; both for dual link
  uint8_t pipe = 0;               // A-C
  ModeTiming mode;                // the panel's mode (its own clock; the DSI pixel clock is computed from it)
};
[[nodiscard]] DsiStatus bxt_dsi_port_values(const DisplayInfo& info, const BxtDsiOutput& output, BxtDsiPortValues* out);

// ------------------------------------------------------------------ the command interface
class IntelDisplaySklBxtDsiHost final : public IDsiDcs, public IDsiPacketHost {
 public:
  static constexpr uint64_t kFifoTimeoutUs = 50'000, kFifoPollUs = 100, kDrainTimeoutUs = 100'000, kSpecialPacketTimeoutUs = 100'000;
  // The generic data FIFO is read and written a dword at a time; a payload above this many bytes is refused.
  static constexpr uint32_t kMaxPayloadBytes = 0xFFFF;
  static constexpr uint32_t kMaxReadBytes = 32;

  IntelDisplaySklBxtDsiHost(driver::IRegisterSpace& registers, driver::ITimeSource& time) : r_(registers), time_(time) {}

  // Which ports are running (bit 0 A, bit 1 C); a packet for a port that is not active goes to the first active one.
  void set_active(uint8_t mask);
  [[nodiscard]] DsiStatus send(uint8_t port, const DsiPacket& packet) override;
  // A read of exactly `out.size()` bytes (1-32) in LP mode: maximum return packet size when it changed, the request, the data.
  [[nodiscard]] DsiStatus read(uint8_t port, uint8_t data_type, ConstByteView params, ByteView out);
  // A DPI special packet (MIPI_DPI_CONTROL: TURN_ON, SHUTDOWN, ...), in LP unless `high_speed`; waits for SPL_PKT_SENT.
  [[nodiscard]] DsiStatus dpi_command(uint8_t port, uint32_t command, bool high_speed);
  // Until the four generic FIFOs of the port are empty.
  [[nodiscard]] DsiStatus wait_fifo_empty(uint8_t port);
  // The maximum return size was set by someone else (the enable's command-mode step): forget the cached value.
  void forget_return_size(uint8_t port);

  bool dcs_write(uint8_t port, ConstByteView payload, bool high_speed) override;
  bool dcs_read(uint8_t port, uint8_t command, ByteView out) override;

 private:
  uint8_t route(uint8_t port) const;
  [[nodiscard]] DsiStatus send_locked(uint8_t port, const DsiPacket& packet);
  [[nodiscard]] bool wait_not_full(uint8_t port, uint32_t full_bit);
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
  uint8_t active_ = 1;
  uint32_t max_return_[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
};

// ------------------------------------------------------------------ enable and disable
class IBxtDsiHooks {
 public:
  [[nodiscard]] virtual bool backlight(bool on) = 0;   // 12.16.5 (the PWM or the DCS backlight of F10/F10b)

 protected:
  IBxtDsiHooks() = default;
  ~IBxtDsiHooks() = default;
};

class IntelDisplaySklBxtDsi {
 public:
  static constexpr uint64_t kPllLockTimeoutUs = 1000, kPortWaitUs = 20'000, kAfeOffTimeoutUs = 30'000, kPollUs = 100;
  static constexpr uint64_t kLpHoldUs = 2000, kUlpsStepUs = 2000, kLatchOffUs = 1000, kDisplayOnWaitUs = 100'000, kShutdownWaitUs = 10'000,
                            kPortOffWaitUs = 2000, kColdReadyUs = 10;

  IntelDisplaySklBxtDsi(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklBxtDsiHost& host,
                        IntelDisplaySklMipiSequences& sequences, IBxtDsiHooks& hooks)
      : r_(registers), time_(time), info_(info), host_(host), seq_(sequences), hooks_(hooks) {}

  // Steps 1-10 of 12.15.2. Pipe and planes are the caller's, after this returns. A failure undoes what was switched on.
  [[nodiscard]] DsiStatus enable(const BxtDsiOutput& output);
  // The reverse, after the caller stopped the pipe and planes. Every step runs; the first failure is returned.
  [[nodiscard]] DsiStatus disable(const BxtDsiOutput& output);
  // An output the firmware left running (7.2) is this one's from now on (packets to its ports, the next disable() runs in full).
  void adopt(const BxtDsiOutput& output) {
    host_.set_active(output.ports);
    on_ = true;
  }
  bool enabled() const { return on_; }
  // Gemini Lake: whether the last enable found the ports cold (DEVICE_READY clear) and prepared them before device ready.
  bool last_cold_boot() const { return cold_; }

 private:
  [[nodiscard]] DsiStatus check(const BxtDsiOutput& output, BxtDsiRates* rates, BxtDsiPll* pll, BxtDsiPortValues* values) const;
  [[nodiscard]] DsiStatus pll_on(const BxtDsiOutput& output, const BxtDsiPll& pll);
  [[nodiscard]] DsiStatus pll_off();
  void regulator(bool on);
  void prepare(const BxtDsiOutput& output, const BxtDsiPortValues& values);
  void unprepare(const BxtDsiOutput& output);
  [[nodiscard]] DsiStatus glk_enable_io(const BxtDsiOutput& output, bool* cold);
  [[nodiscard]] DsiStatus device_ready(const BxtDsiOutput& output);
  [[nodiscard]] DsiStatus clear_device_ready(const BxtDsiOutput& output);
  [[nodiscard]] DsiStatus port_enable(const BxtDsiOutput& output, const BxtDsiPortValues& values);
  [[nodiscard]] DsiStatus port_disable(const BxtDsiOutput& output);
  void panel_off(const BxtDsiOutput& output);
  void wait_since_off(const VbtMipiConfig& config);
  [[nodiscard]] bool poll(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklBxtDsiHost& host_;
  IntelDisplaySklMipiSequences& seq_;
  IBxtDsiHooks& hooks_;
  bool on_ = false, cold_ = false, ever_off_ = false;
  uint64_t off_us_ = 0;
};

}  // namespace hardware::intel_display_skl
