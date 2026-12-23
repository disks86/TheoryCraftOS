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

// MIPI DSI on display version 11 and later (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.15, 12.15.1; registers in the
// DsiRegisters companion):
//
//   dsi_clocks / dsi_dphy / dsi_timeouts / dsi_func_conf / dsi_timings / dsi_dual_link
//                               the values of 12.15.1 computed from the VBT MIPI configuration (block 52): the AFE clock and the
//                               DPLL port clock, the escape clock dividers (with the Alder Lake form), tLPX, the D-PHY timing words,
//                               the time-outs in escape clocks, DSI_TRANS_FUNC_CONF, the transcoder timings (dual link, DSC scaling,
//                               command mode) with their constraints, DSS_CTL1/2 for dual link
//   IntelDisplaySklDsiHost      the command packets of the two DSI transcoders (TXPYLD with payload credits, TXHDR with header
//                               credits, LP or HS), the panel reads of the "Data Receipt Sequence" (maximum return packet size, the
//                               read request, the BTA through DSI_LP_MSG, the identity bits, RXHDR/RXPYLD), the wait for dispatch,
//                               ULPS, command-mode frame updates; it is the IDsiDcs of the DCS backlight
//   IntelDisplaySklMipiSequences runs a VBT MIPI sequence (block 53): packets through the host, delays, GPIO/I2C/SPI/PMIC elements
//                               through IDsiPanelHooks
//   IntelDisplaySklDsi          the enable sequence (steps 1-23) and the disable (steps 1-10), with the steps other layers own (IO
//                               power, the DPLL, the DDI clock gate, lane power, DSC, backlight) through IDsiHooks
//
// Thread context only (waits sleep). The host serialises its command FIFO with a mutex; the enable/disable sequences are the mode
// set's (one at a time).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAuxBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] DsiStatus : uint8_t {
  Ok,
  NotSupported,      // not version 11+, or a port other than A/B
  BadConfig,         // the VBT configuration has no lanes, format or escape divider, or the clocks do not fit their fields
  BadMode,           // a constraint of step 20 (hactive >= 256, sync pulse widths, RGB666 loose alignment, 16-bit fields)
  CreditTimeout,     // no header or payload credit within 100 µs
  TooLong,           // a payload above 64 dwords
  NoResponse,        // a read got no data (only an acknowledge, an error report, nothing in time, or a lost payload)
  BadResponse,       // a response of the wrong type or length
  BufferNotIdle,     // DDI_BUF_CTL idle did not clear within 500 µs (or set within 8 µs on disable)
  LinkNotReady,      // DSI_TRANS_FUNC_CONF link ready not within 2.5 ms
  TranscoderTimeout, // TRANSCONF state did not follow within 10 ms (50 ms on disable)
  UlpsTimeout,       // not in ULPS 10 µs after the request
  SequenceFailed,    // a VBT sequence element failed (malformed, or its hook refused)
  HookFailed,        // a step of another layer refused (IO power, DPLL, lanes, DSC, backlight)
  DeviceNotAnswering,
  PllNotLocked,      // Broxton/Gemini Lake: the DSI PLL did not lock within 1 ms (or unlock on disable)
  PortNotReady,      // Broxton/Gemini Lake: the MIPI IO did not power, the PHY, stop state, ULPS or AFE latch did not follow
  FifoTimeout,       // Broxton/Gemini Lake: a generic FIFO stayed full, read data or a DPI special packet did not come, or the FIFOs did not drain
};
[[nodiscard]] const char* dsi_status_name(DsiStatus status);

// ------------------------------------------------------------------ registers (per DSI transcoder 0/1, = port A/B)
namespace dsireg {
inline constexpr uint32_t kStride = 0x800;
inline constexpr uint32_t kTransFuncConf = 0x6B030, kCmdFrmctl = 0x6B034, kPwaitTo = 0x6B040, kHstxTo = 0x6B044, kLprxHostTo = 0x6B048,
                          kTaTo = 0x6B04C, kIntrMask = 0x6B070, kIntrIdent = 0x6B074, kClkTiming = 0x6B080, kDataTiming = 0x6B084,
                          kTInitMaster = 0x6B088, kEscClkDiv = 0x6B090, kIoModectl = 0x6B094, kTaTiming = 0x6B098, kChkn = 0x6B0C0,
                          kCmdTxctl = 0x6B0D0, kCmdRxctl = 0x6B0D4, kLpMsg = 0x6B0D8, kCmdRxhdr = 0x6B0E0, kCmdRxpyld = 0x6B0E4,
                          kCmdTxhdr = 0x6B100, kCmdTxpyld = 0x6B104;
// The D-PHY copies in the combo PHY blocks (port A 0x162000, B 0x6C000).
inline constexpr uint32_t kDphyClkTiming = 0x180, kDphyDataTiming = 0x184, kDphyTaTiming = 0x188, kDphyEscClkDiv = 0x190,
                          kAdlMipioDw8 = 0x1A0;
inline constexpr uint32_t kUtilPinCtl = 0x48400, kChickenPar1_1 = 0x42080, kDssCtl1 = 0x67400, kDssCtl2 = 0x67404;
// DSI_TRANS_FUNC_CONF
inline constexpr uint32_t kOpModeShift = 28, kTeSourceGpio = 1u << 27, kLinkReady = 1u << 20, kPixFmtShift = 16, kBgr = 1u << 15,
                          kClockModeShift = 8, kLpClockDuringLpm = 1u << 7, kCalibrationInitialOnly = 2u << 4,
                          kBlankingPackets = 1u << 2, kEotpDisabled = 1u << 0;
inline constexpr uint32_t kOpCmdTeGate = 1, kOpVideoSyncEvent = 2, kOpVideoSyncPulse = 3;
inline constexpr uint32_t kPixRgb565 = 0, kPixRgb666Packed = 1, kPixRgb666Loose = 2, kPixRgb888 = 3, kPixCompressed = 6;
inline constexpr uint32_t kClockEnterLpAfterData = 0, kClockHsContinuous = 3;
// D-PHY timing words
inline constexpr uint32_t kClkPrepareOverride = 1u << 31, kClkZeroOverride = 1u << 27, kClkPreOverride = 1u << 19;
inline constexpr uint32_t kHsPrepareOverride = 1u << 31, kHsZeroOverride = 1u << 23, kHsExitOverride = 1u << 7;
inline constexpr uint32_t kTaSureOverride = 1u << 31;
// TXCTL / TXHDR / RXCTL / LP_MSG / ident / FRMCTL
inline constexpr uint32_t kFreeHeaderShift = 8, kFreeHeaderMask = 0x1F, kFreePayloadMask = 0xFF, kMaxHeaderCredit = 16,
                          kMaxPayloadCredit = 64;
inline constexpr uint32_t kHdrPayloadPresent = 1u << 31, kHdrLpData = 1u << 30, kHdrVblankFence = 1u << 29, kHdrPipelineFlush = 1u << 28;
inline constexpr uint32_t kRxReadUnloadsDw = 1u << 16, kRxPayloadLost = 1u << 11, kRxCrcLost = 1u << 10, kRxDwMask = 0xFF;
inline constexpr uint32_t kLpLinkDirection = 1u << 18, kLpTxInProgress = 1u << 17, kLpInUlps = 1u << 16, kLpUlpsTypeLp11 = 1u << 8,
                          kLpBtaRequest = 1u << 1, kLpEnterUlps = 1u << 0;
inline constexpr uint32_t kIdentTe = 1u << 31, kIdentRxDataOrBta = 1u << 30, kIdentNonTeTrigger = 1u << 27,
                          kIdentPeripheralErrors = 0xFFFF;
inline constexpr uint32_t kFrameUpdateRequest = 1u << 31, kPeriodicFrameUpdate = 1u << 29, kFrameInProgress = 1u << 0;
inline constexpr uint32_t kIoModeDsi = 1u << 0;
inline constexpr uint32_t kUtilPinEnable = 1u << 31, kUtilPinDirectionInput = 1u << 19;
inline constexpr uint32_t kDphyChknAfeOverPpiStrap = 1u << 7;
inline constexpr uint32_t kFuncCtl2PortSync = 1u << 4;
inline constexpr uint32_t kChickenIgnoreKvmrPipeA = 1u << 23;
inline constexpr uint32_t kDssSplitterEnable = 1u << 31, kDssInterleave = 1u << 24, kDssOverlapShift = 16, kDssDepthMask = 0xFFF,
                          kDssMaxDepth = 0x5A0;
inline constexpr uint32_t kBufCtlEnable = 1u << 31, kBufIdle = 1u << 7;

inline constexpr uint32_t at(uint32_t reg, uint8_t dsi) { return reg + kStride * dsi; }
// The combo PHY block of DSI port 0 (A) or 1 (B).
inline constexpr uint32_t phy(uint32_t offset, uint8_t dsi) { return (dsi == 0 ? 0x162000u : 0x6C000u) + offset; }
}  // namespace dsireg

// MIPI DSI data types (the MIPI DSI specification's).
namespace dsidt {
inline constexpr uint8_t kGenericShortWrite0 = 0x03, kGenericShortWrite1 = 0x13, kGenericShortWrite2 = 0x23, kGenericRead0 = 0x04,
                         kGenericRead1 = 0x14, kGenericRead2 = 0x24, kDcsShortWrite0 = 0x05, kDcsShortWrite1 = 0x15, kDcsRead = 0x06,
                         kSetMaxReturnPacketSize = 0x37, kGenericLongWrite = 0x29, kDcsLongWrite = 0x39;
// Responses
inline constexpr uint8_t kAckErrorReport = 0x02, kGenericShortRead1 = 0x11, kGenericShortRead2 = 0x12, kGenericLongRead = 0x1A,
                         kDcsLongRead = 0x1C, kDcsShortRead1 = 0x21, kDcsShortRead2 = 0x22;
inline constexpr uint8_t kDcsNop = 0x00;
// Long packets carry a word count and a payload; every other type is short (two parameter bytes).
[[nodiscard]] bool is_long(uint8_t data_type);
}  // namespace dsidt

// ------------------------------------------------------------------ computed values
struct DsiClocks {
  uint32_t afe_khz = 0;          // the link bit clock per lane
  uint32_t port_clock_khz = 0;   // for the DPLL (the HDMI/WRPLL algorithm of 12.4): AFE / 5
  uint32_t esc_div = 0;          // M, ICL_DSI_ESC_CLK_DIV / ICL_DPHY_ESC_CLK_DIV [8:0]
  bool adl = false;
  uint32_t adl_phy_div = 0;      // Alder Lake: ADL_MIPIO_DW(8) [23:16]
  uint32_t tlpx_ns = 0;          // 50, 100, 200
};
// `bpp_x16`: the link bits per pixel in 1/16 (the compressed rate with DSC).
[[nodiscard]] DsiStatus dsi_clocks(const DisplayInfo& info, const VbtMipiConfig& config, uint32_t pixel_clock_khz, uint32_t bpp_x16,
                                   DsiClocks* out);

struct DsiDphy {
  uint32_t clk_prepare = 0, clk_zero = 0, clk_pre = 0, hs_prepare = 0, hs_zero = 0, hs_exit = 0;
  uint32_t clk_word = 0, data_word = 0, ta_word = 0;
  bool write_ta = false;     // version 11 with AFE <= 800 MHz
};
[[nodiscard]] DsiDphy dsi_dphy(const DisplayInfo& info, const VbtMipiConfig& config, const DsiClocks& clocks);

struct DsiTimeouts {
  uint32_t hs_tx = 0, lp_rx = 0, turn_around = 0;   // escape clocks, saturated at 16 bits
};
[[nodiscard]] DsiTimeouts dsi_timeouts(const VbtMipiConfig& config, const DsiClocks& clocks);
[[nodiscard]] uint32_t dsi_func_conf(const DisplayInfo& info, const VbtMipiConfig& config, const DsiClocks& clocks, bool dsc);

struct DsiTimingRegs {
  uint32_t htotal = 0, hsync = 0, vtotal = 0, vsync = 0, vsyncshift = 0, vblank = 0;
  bool video = false, write_vblank = false;
};
// `bpp`: the uncompressed bits per pixel; `dsc_bpp_x16`: the compressed rate (0 without DSC).
[[nodiscard]] DsiStatus dsi_timings(const DisplayInfo& info, const VbtMipiConfig& config, const ModeTiming& mode, uint32_t bpp,
                                    uint32_t dsc_bpp_x16, DsiTimingRegs* out);

struct DsiDualLink {
  uint32_t dss_ctl1 = 0, dss_ctl2 = 0;
  uint32_t dss_ctl1_reg = 0, dss_ctl2_reg = 0;
};
[[nodiscard]] DsiStatus dsi_dual_link(const DisplayInfo& info, const VbtMipiConfig& config, uint8_t pipe, uint32_t hactive, DsiDualLink* out);

// ------------------------------------------------------------------ the command interface
struct DsiPacket {
  uint8_t data_type = 0, virtual_channel = 0;
  ConstByteView payload;     // long packets: the payload; short packets: up to two parameter bytes
  bool high_speed = false;
  bool vblank_fence = false;
};

// What a VBT sequence sends its packets through: the version 11+ host below, or the Broxton/Gemini Lake host (IntelDisplaySklBxtDsi.hpp).
class IDsiPacketHost {
 public:
  [[nodiscard]] virtual DsiStatus send(uint8_t port, const DsiPacket& packet) = 0;

 protected:
  IDsiPacketHost() = default;
  ~IDsiPacketHost() = default;
};

class IntelDisplaySklDsiHost final : public IDsiDcs, public IDsiPacketHost {
 public:
  static constexpr uint64_t kCreditTimeoutUs = 100, kCreditPollUs = 10, kLpTxTimeoutUs = 20, kUlpsTimeoutUs = 10,
                            kReadTimeoutUs = 100'000, kReadPollUs = 100;
  static constexpr uint32_t kMaxPayloadDwords = 64;

  IntelDisplaySklDsiHost(driver::IRegisterSpace& registers, driver::ITimeSource& time) : r_(registers), time_(time) {}

  // Which DSI transcoders are running (bit 0 DSI 0 / port A, bit 1 DSI 1 / port B); packets for a port that is not active go to the
  // first active one (a single-link panel whose VBT names the other port).
  void set_active(uint8_t mask);
  [[nodiscard]] DsiStatus send(uint8_t dsi, const DsiPacket& packet) override;
  // A read: maximum return packet size (when it changed), the request, the BTA, the response. `out.size()` bytes exactly.
  [[nodiscard]] DsiStatus read(uint8_t dsi, uint8_t data_type, ConstByteView params, ByteView out);
  // Until every queued command reached the panel: all credits back, a DCS NOP in LP, the header credits again, LP transmission done.
  [[nodiscard]] DsiStatus wait_dispatch(uint8_t dsi);
  [[nodiscard]] DsiStatus enter_ulps(uint8_t dsi);
  // Command mode: one frame update (when none is in progress), and the periodic update.
  [[nodiscard]] bool frame_update(uint8_t dsi);
  void set_periodic_update(uint8_t dsi, bool on);

  bool dcs_write(uint8_t port, ConstByteView payload, bool high_speed) override;
  bool dcs_read(uint8_t port, uint8_t command, ByteView out) override;

 private:
  uint8_t route(uint8_t dsi) const;
  [[nodiscard]] bool wait_credits(uint8_t dsi, uint32_t header, uint32_t payload);
  [[nodiscard]] DsiStatus send_locked(uint8_t dsi, const DsiPacket& packet);
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
  uint8_t active_ = 1;
  uint32_t max_return_[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
};

// The panel-side elements of a VBT sequence that the DSI host does not carry.
class IDsiPanelHooks {
 public:
  [[nodiscard]] virtual bool gpio(const MipiElement& element) = 0;
  [[nodiscard]] virtual bool i2c(const MipiElement& element) = 0;
  [[nodiscard]] virtual bool spi(const MipiElement& element) = 0;
  [[nodiscard]] virtual bool pmic(const MipiElement& element) = 0;

 protected:
  IDsiPanelHooks() = default;
  ~IDsiPanelHooks() = default;
};

class IntelDisplaySklMipiSequences {
 public:
  IntelDisplaySklMipiSequences(IDsiPacketHost& host, driver::ITimeSource& time, const VbtMipiSequences& sequences,
                               IDsiPanelHooks& panel)
      : host_(host), time_(time), sequences_(sequences), panel_(panel) {}
  // A sequence the VBT does not have is nothing to do.
  [[nodiscard]] DsiStatus run(MipiSequence which);

 private:
  IDsiPacketHost& host_;
  driver::ITimeSource& time_;
  const VbtMipiSequences& sequences_;
  IDsiPanelHooks& panel_;
};

// ------------------------------------------------------------------ enable and disable
class IDsiHooks {
 public:
  [[nodiscard]] virtual bool io_power(uint8_t dsi, bool on) = 0;                 // the DDI IO power domain of port A/B
  // The one DPLL of the DSI ports (`ports` as DsiOutput::ports): on, mapped in ICL_DPCLKA_CFGCR0 with the clock on.
  [[nodiscard]] virtual bool pll_enable(uint8_t ports, uint32_t port_clock_khz) = 0;
  virtual void ddi_clock_gate(uint8_t dsi, bool gated) = 0;                      // ICL_DPCLKA_CFGCR0 clock-off bit
  [[nodiscard]] virtual bool lanes_power_up(uint8_t dsi, uint32_t lanes) = 0;    // PORT_CL_DW10 (12.6.1)
  [[nodiscard]] virtual bool write_dsc_pps() = 0;                                // 12.10, when compressing
  virtual void disable_dsc_and_scaler() = 0;
  [[nodiscard]] virtual bool backlight(bool on) = 0;                             // 12.16.5

 protected:
  IDsiHooks() = default;
  ~IDsiHooks() = default;
};

struct DsiOutput {
  VbtMipiConfig config;
  uint8_t ports = 1;             // bit 0 port A (DSI 0), bit 1 port B (DSI 1); both for dual link
  uint8_t pipe = 0;
  ModeTiming mode;               // the adjusted mode (its clock is the DSI pixel clock of 8.6.7)
  uint32_t bpp = 24;             // uncompressed bits per pixel (from the pixel format)
  uint32_t dsc_bpp_x16 = 0;      // the compressed rate, 0 without DSC
};

class IntelDisplaySklDsi {
 public:
  static constexpr uint64_t kBufIdleTimeoutUs = 500, kBufDisableIdleUs = 8, kLinkReadyTimeoutUs = 2500, kTransconfOnTimeoutUs = 10'000,
                            kTransconfOffTimeoutUs = 50'000;

  IntelDisplaySklDsi(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklDsiHost& host,
                     IntelDisplaySklMipiSequences& sequences, IDsiHooks& hooks)
      : r_(registers), time_(time), info_(info), host_(host), seq_(sequences), hooks_(hooks) {}

  // Steps 1-23 of 12.15.1. A failure undoes what was switched on (IO mode and power, utility pin, transcoders).
  [[nodiscard]] DsiStatus enable(const DsiOutput& output);
  // Steps 1-10.
  [[nodiscard]] DsiStatus disable(const DsiOutput& output);
  // An output the firmware left running (7.2) is this one's from now on: packets go to its ports and the next disable() runs the
  // whole order of 12.15.1.
  void adopt(const DsiOutput& output) {
    host_.set_active(output.ports);
    on_ = true;
  }
  bool enabled() const { return on_; }

 private:
  [[nodiscard]] DsiStatus check(const DsiOutput& output, DsiClocks* clocks) const;
  void lane_sequence(uint8_t dsi);
  void voltage_swing(uint8_t dsi);
  [[nodiscard]] DsiStatus power_up_panel(const DsiOutput& output);
  void transcoder_timings(const DsiOutput& output, uint8_t dsi, const DsiTimingRegs& t);
  void wait_since_off(const VbtMipiConfig& config);
  void undo(const DsiOutput& output, uint8_t stage);
  uint32_t ddi_func_ctl(uint8_t dsi) const { return trans_reg(treg::kDdiFuncCtl, uint8_t(kTranscoderDsi0 + dsi)); }

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklDsiHost& host_;
  IntelDisplaySklMipiSequences& seq_;
  IDsiHooks& hooks_;
  bool on_ = false, ever_off_ = false;
  uint64_t off_us_ = 0;
};

}  // namespace hardware::intel_display_skl
