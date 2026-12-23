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

// The HDMI connector of a DPU SoC (MSM8996, MSM8998: the INTF of type HDMI in the catalog) as the display device sees it
// (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.8, 12.5, 13.3, 15.7):
//   start:   7.8 steps 1 to 3: the HPD supplies and clocks, USEC_REFTIMER, the PHY software reset, the hot-plug interrupt armed
//            (HdmiHpd), the DDC engine set up (HdmiDdc);
//   detect:  HPD_INT_STATUS.CABLE_DETECTED, then the EDID over DDC (E-DDC with the segment pointer); the CTA HDMI vendor block says
//            whether the sink is HDMI (AVI infoframe, HDMI mode) or DVI (no infoframes, the DVI enable sequence of 12.5);
//   enable:  7.8 step 4: `extp` at the TMDS rate (HdmiTx::power_on), the PHY and its PLL (HdmiPhy::power_on), the timing (12.5), the AVI
//            infoframe for an HDMI sink, then HDMI_CTRL on (set_mode); the DPU path is started by the device afterwards;
//   disable: nothing while the INTF runs (begin_disable); then HDMI_CTRL back to the HDMI bit alone, 20 ms, `extp` off, the PHY off
//            (end_disable, 12.5 "Power off").
// Hot plug: HdmiHpd's interrupt (MDSS child 8) records connect / disconnect; service() re-detects on either (or polls the interrupt
// status when the line is not delivered).
//
// Modes: 8-bit RGB, TMDS character rate = pixel clock, from 25 MHz (the TMDS minimum) up to `max_tmds_khz`, at most 340 MHz: above it
// HDMI 2.0 needs SCDC scrambling, which the document does not describe (status file, "Open gaps").
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayOutput.hpp"

namespace hardware::qcom_display {

const char* hdmi_output_error_name(DpOutputError error);

class HdmiOutput final : public IDisplayOutput {
 public:
  static constexpr uint32_t kEdidCapacity = 4 * kEdidBlockBytes;
  static constexpr uint32_t kMinTmdsKhz = 25'000, kMaxTmdsKhz = 340'000;

  // `hdmi`: the HDMI TX block (`core_physical`); `device`: the HDMI TX node (its HPD supplies and clocks, `extp`); `delivered`: the MDSS
  // dispatch calls handle_interrupt() for child 8.
  HdmiOutput(driver::IRegisterSpace& hdmi, HdmiPhy& phy, driver::ITimeSource& time, driver::IResourceControl& resources,
             const driver::PlatformDevice& device, HdmiFamily family, bool delivered, uint32_t max_tmds_khz = kMaxTmdsKhz)
      : hpd_(hdmi, time, resources, device, family), ddc_(hdmi, time, delivered), tx_(hdmi, time, resources, device), phy_(phy),
        delivered_(delivered), max_tmds_khz_(max_tmds_khz < kMaxTmdsKhz ? max_tmds_khz : kMaxTmdsKhz) {}
  ~HdmiOutput() { stop(); }
  HdmiOutput(const HdmiOutput&) = delete;
  HdmiOutput& operator=(const HdmiOutput&) = delete;

  [[nodiscard]] DpOutputError start() override;
  void stop() override;
  bool started() const override { return started_; }

  bool detect() override;
  bool connected() const override { return connected_; }
  ConstByteView edid() const override { return ConstByteView(edid_, edid_bytes_); }
  uint8_t bpc() const override { return 8; }
  bool mode_fits(const OutputMode& mode) const override;
  // An HDMI sink (the EDID's CTA HDMI vendor block); false for DVI and for a monitor whose EDID could not be read.
  bool hdmi_sink() const { return hdmi_sink_; }

  [[nodiscard]] DpOutputError enable(const OutputMode& mode) override;
  void begin_disable() override {}
  void end_disable() override;
  bool streaming() const { return streaming_; }

  bool handle_interrupt() override;
  DpServiceResult service() override;

  OutputConnector connector() const override { return OutputConnector::Hdmi; }
  IntfType intf_type() const override { return IntfType::Hdmi; }
  bool wide_bus() const override { return false; }
  bool needs_periph_flush() const override { return false; }
  const char* error_text(DpOutputError error) const override { return hdmi_output_error_name(error); }

  HdmiError hdmi_error() const { return hdmi_error_; }
  HdmiPhyError phy_error() const { return phy_error_; }

 private:
  void forget_sink();

  HdmiHpd hpd_;
  HdmiDdc ddc_;
  HdmiTx tx_;
  HdmiPhy& phy_;
  bool delivered_;
  uint32_t max_tmds_khz_;
  uint8_t edid_[kEdidCapacity] = {};
  uint32_t edid_bytes_ = 0;
  bool started_ = false, connected_ = false, hdmi_sink_ = false, streaming_ = false;
  HdmiError hdmi_error_ = HdmiError::None;
  HdmiPhyError phy_error_ = HdmiPhyError::None;
};

}  // namespace hardware::qcom_display
