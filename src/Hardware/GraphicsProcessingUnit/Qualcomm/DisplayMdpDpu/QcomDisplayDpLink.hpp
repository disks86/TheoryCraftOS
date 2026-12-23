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

// The DisplayPort main link and stream of the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.2 .. 12.7.5):
//  - link on (12.7.4): the PHY configured for lanes, rate and spread spectrum and powered on, the `ctrl_link` clock at the link rate
//    (with the operating point the platform's OPP table gives for it) and `ctrl_link_iface`, the controller PHY reset, the main link
//    enable sequence with the flush mode of the controller version, the lane mapping and the link part of CONFIGURATION_CTRL;
//  - training (12.7.3) through DpLinkTrainer with the fallback over rates and lane counts, up to four complete attempts with the main
//    link re-initialised between them, the LTTPR mode (non-transparent with a fall back to transparent, or transparent), and link
//    maintenance after an IRQ_HPD (PUSH_IDLE, levels 0, retrain);
//  - stream on (12.7.5): `stream_pixel`, the stream part of CONFIGURATION_CTRL, MISC1_MISC0, the timing registers, MVID/NVID
//    (Algorithms 5), the TU registers (Algorithms 4), SEND_VIDEO and the READY_FOR_VIDEO wait; the peripheral flush of controllers
//    below 1.2 (SDP_CFG3 UPDATE_SDP); from 1.2 the flush is the DPU CTL PERIPH bit, which the display path sets (Ctl::flush_periph);
//  - stream off: PUSH_IDLE, then (after the display path stopped the DPU INTF) MAINLINK_CTRL = 0, the clocks and the PHY off.
// Stream 0 only; the MST streams come with 12.7.6.
//
// Register spaces: `ahb` (PHY_CTRL), `link` (MAINLINK_CTRL and the rest), `p0` (INTF_CONFIG). The display path owns the object and
// serializes its calls; they sleep. The interrupt counts come from DpController (delivered by the interrupt routine, or polled here).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTu.hpp"

namespace hardware::qcom_display {

// What the main link asks of the DP PHY (15.8): the QMP USB/DP combo PHY or the eDP PHY implements it.
struct DpPhyLink {
  uint8_t lanes = 0;
  uint32_t rate_khz = 0;
  bool ssc = false;
};
class IDpPhy {
 public:
  [[nodiscard]] virtual bool configure(const DpPhyLink& link) = 0;
  [[nodiscard]] virtual bool power_on() = 0;
  virtual void power_off() = 0;
  // Every lane to voltage swing `swing` and pre-emphasis `pre_emphasis` (0..3); false when the PHY's table has no entry.
  [[nodiscard]] virtual bool set_levels(uint8_t swing, uint8_t pre_emphasis) = 0;

 protected:
  IDpPhy() = default;
  ~IDpPhy() = default;
};

enum class DpLinkError : uint8_t {
  None,
  BadArgument,     // lanes, rate, lane map or mode outside what the registers or the link take
  Phy,             // the PHY refused the configuration or did not power on
  Clock,           // a clock or the operating point could not be set
  Training,        // every fallback failed (DpLink::last_training() tells how)
  NotTrained,      // stream on without a trained link
  Timeout,         // READY_FOR_VIDEO or IDLE_PATTERN_SENT did not come
  Disconnected,
};

enum class DpLttprPolicy : uint8_t {
  NonTransparent,   // mainline Linux: transparent then non-transparent mode, each repeater trained; transparent after a failure
  Transparent,      // downstream: PHY_REPEATER_MODE = transparent, only the sink trained
};

struct DpLinkSettings {
  uint8_t source_lanes = 4;         // the `data-lanes` count of the device tree (1, 2 or 4)
  uint8_t lane_map[4] = {0, 1, 2, 3};   // logical lane i on physical lane lane_map[i]
  uint32_t source_max_rate_khz = 810'000;   // what the PHY takes
  bool edp = false;
  bool minimum_link = false;        // 12.7.2 step 2 platform policy: the lowest rate and fewest lanes that carry the mode
  bool ssc = true;                  // spread spectrum when the sink supports down-spread
  DpLttprPolicy lttpr = DpLttprPolicy::NonTransparent;
  // The operating point of `ctrl_link` per rate (the device tree's OPP table: RBR, HBR, HBR2, HBR3); 0: no vote.
  uint32_t link_microvolts[4] = {};
};

enum class DpColorimetry : uint8_t { LegacyRgb = 0, CeaRgb = 4 };

struct DpMode {
  uint32_t pixel_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_low = false, vsync_low = false;   // negative sync polarity
  uint8_t bpc = 8;                             // 6, 8 or 10
  DpPixelEncoding encoding = DpPixelEncoding::Rgb444;   // RGB / 4:4:4 or 4:2:0 (4:2:2 has no CONFIGURATION_CTRL code)
  DpColorimetry colorimetry = DpColorimetry::LegacyRgb;
  bool wide_bus = false;                       // the controller's wide bus (7.9) is used
  bool psr = false;                            // SEND_VSC
};

// The registers 12.7.5 step 4 writes, computed from the mode (exposed for the INTF side and the tests).
struct DpStreamTiming {
  uint32_t total_hor_ver = 0, start_hor_ver_from_sync = 0, hsync_vsync_width_polarity = 0, active_hor_ver = 0;
};
[[nodiscard]] bool dp_stream_timing(const DpMode& mode, DpStreamTiming* out);

class DpLink final : private IDpTrainingSource {
 public:
  static constexpr uint32_t kPhyResetUs = 1'000, kPatternPollUs = 1'000, kPatternTimeoutUs = 10'000;
  static constexpr uint32_t kReinitUs = 20'000, kIdlePatternUs = 30'000, kReadyForVideoUs = 500'000, kInterruptPollUs = 1'000;
  static constexpr uint32_t kTrainingAttempts = 4;
  static constexpr uint32_t kLsclkDiv = 2;                 // link-symbol clock = link clock / 4
  static constexpr uint32_t kFlushModeUpdateSdp = 1, kFlushModePeriph = 3;
  static constexpr uint32_t kHwVersion12 = 0x10020000;

  DpLink(DpController& controller, IDpcdAux& aux, driver::IRegisterSpace& ahb, driver::IRegisterSpace& link, driver::IRegisterSpace& p0,
         driver::ITimeSource& time, IDpPhy& phy, driver::IResourceControl& resources, const driver::PlatformDevice& device, bool delivered)
      : controller_(controller), aux_(aux), ahb_(ahb), link_(link), p0_(p0), time_(time), phy_(phy), resources_(resources), device_(device),
        delivered_(delivered) {}

  // 12.7.2 and 12.7.3: the link for `mode` on the sink `caps` (read_dp_sink_caps): rate and lanes chosen, the main link brought up
  // (12.7.4), the LTTPR mode set and the link trained with the fallback. On failure everything is off again.
  [[nodiscard]] DpLinkError bring_up(const DpSinkCaps& caps, const DpLinkSettings& settings, uint32_t pixel_khz, uint32_t bpp);
  // 12.7.5 steps 1 to 6 for stream 0. The caller then enables the DPU INTF (5.9) and, from controller 1.2, flushes the CTL PERIPH bit.
  [[nodiscard]] DpLinkError stream_on(const DpMode& mode);
  // Link maintenance (12.7.3 last paragraph): PUSH_IDLE, levels 0, retrain at the configuration that trained (with the fallback when
  // that fails), SEND_VIDEO again when a stream was on.
  [[nodiscard]] DpLinkError retrain();
  // Stream off, first half: PUSH_IDLE and its wait (false on time-out; the caller continues anyway).
  [[nodiscard]] bool push_idle();
  // Stream off, second half (after the DPU INTF is off) and the end of a failed bring-up: MAINLINK_CTRL = 0, `stream_pixel`,
  // `ctrl_link` and `ctrl_link_iface` off, the PHY off.
  void link_off();

  bool trained() const { return trained_; }
  bool streaming() const { return streaming_; }
  uint8_t lanes() const { return config_.lanes; }
  uint32_t rate_khz() const { return config_.rate_khz; }
  const DpTrainOutcome& last_training() const { return last_; }
  uint32_t attempts() const { return attempts_; }
  bool lttpr_transparent() const { return config_.repeaters == 0; }
  // Controllers from 1.2 flush the stream registers through the DPU CTL PERIPH bit.
  bool needs_periph_flush() const { return controller_.hw_version() >= kHwVersion12; }
  const DpTuParams& tu() const { return tu_; }

  // The register steps, public for the display path and the tests.
  void phy_reset();                                   // 12.7.4 step 3
  void mainlink_enable();                             // 12.7.4 step 4
  [[nodiscard]] bool set_lane_mapping(const uint8_t map[4]);   // 12.7.4 step 5 (each 0..3, all different)
  void write_configuration();                         // 12.7.4 step 6 and the stream part of 12.7.5 step 2
  void sdp_flush();                                   // controllers below 1.2: SDP_CFG3 UPDATE_SDP = 1, then 0

 private:
  // IDpTrainingSource
  bool source_pattern(uint8_t pattern) override;
  bool source_levels(uint8_t swing, uint8_t pre_emphasis) override;
  bool sink_connected() override;

  [[nodiscard]] DpLinkError link_on();
  [[nodiscard]] DpLinkError clocks_on();
  void clocks_off();
  [[nodiscard]] DpLinkError reinitialize();
  [[nodiscard]] DpLinkError train_with_fallback();
  [[nodiscard]] bool lower_rate(uint8_t cr_lanes);
  [[nodiscard]] bool set_lttpr_mode(uint8_t mode);
  [[nodiscard]] bool wait_count(uint32_t (DpController::*count)() const, uint32_t before, uint32_t timeout_us);
  [[nodiscard]] DpLinkError send_video();
  [[nodiscard]] DpLinkError program_stream(const DpMode& mode);
  void apply_position();
  uint32_t microvolts_for(uint32_t rate_khz) const;

  DpController& controller_;
  IDpcdAux& aux_;
  driver::IRegisterSpace& ahb_;
  driver::IRegisterSpace& link_;
  driver::IRegisterSpace& p0_;
  driver::ITimeSource& time_;
  IDpPhy& phy_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  bool delivered_;

  DpSinkCaps caps_{};
  DpLinkSettings settings_{};
  DpRateList rates_{};
  uint8_t rate_position_ = 0, max_lanes_ = 0;
  DpTrainConfig config_{};
  DpTrainOutcome last_{};
  DpTuParams tu_{};
  uint32_t attempts_ = 0;
  uint32_t stream_config_ = 0;     // the stream bits of CONFIGURATION_CTRL
  DpMode mode_{};                  // the stream that is on
  bool link_clocks_on_ = false, stream_clock_on_ = false, phy_on_ = false;
  bool trained_ = false, streaming_ = false;
};

}  // namespace hardware::qcom_display
