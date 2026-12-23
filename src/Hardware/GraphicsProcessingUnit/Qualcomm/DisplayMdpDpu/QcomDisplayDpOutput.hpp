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

// One DisplayPort or eDP connector of a DPU SoC as the display device sees it (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7, 13.4, 14.4,
// 15.8): the controller bring-up of 12.7.1 (`core_iface`, `core_aux`, reset, HPD, interrupts) with the PHY's init before the first AUX
// request, the AUX channel (13.4), hot plug and IRQ_HPD (14.4), the sink's capabilities and EDID (12.7.2 step 1), the link and stream of
// 12.7.2 .. 12.7.5 for a mode, and the order the display path needs around the DPU INTF:
//   enable:  the sink woken to D0 (DPCD SET_POWER, DisplayPort 1.1+), link bring-up and training, stream on; then the DPU path (its INTF
//            and, from controller 1.2, the CTL PERIPH flush) is started by the caller;
//   disable: PUSH_IDLE (begin_disable), the caller stops the DPU INTF, then the main link off and the sink to D3 (end_disable).
// IRQ_HPD (sink attention): DPCD 0x200..0x205 are read, the DEVICE_SERVICE_IRQ_VECTOR bits acknowledged, SINK_COUNT 0 counts as a
// disconnect (a branch device without a sink), and a link whose lanes lost clock recovery, equalisation, symbol lock or interlane
// alignment is retrained (DpLink::retrain, 12.7.3 last paragraph).
//
// The PHY is one of two kinds (15.8): the QMP USB/DP combo PHY or the eDP/DP PHY; IDpOutputPhy hides which, so the connector code is
// the same for both.
//
// Concurrency: handle_interrupt() runs in the interrupt routine (DpController::handle_interrupt, atomics only). Every other call comes
// from the display device's thread with its lock held; they sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayEdpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayModes.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayOutput.hpp"

namespace hardware::qcom_display {

// The DP PHY of a connector: its init before AUX use and its exit, the IDpPhy the link drives, and the AUX recalibration (13.4 step 5)
// when the PHY has one.
class IDpOutputPhy {
 public:
  [[nodiscard]] virtual bool init() = 0;
  virtual void exit() = 0;
  virtual IDpPhy& link_phy() = 0;
  virtual IDpAuxPhyCalibration* aux_calibration() = 0;

 protected:
  IDpOutputPhy() = default;
  ~IDpOutputPhy() = default;
};

class QmpDpOutputPhy final : public IDpOutputPhy {
 public:
  QmpDpOutputPhy(QmpDpPhy& phy, const QmpDpPhyOptions& options) : phy_(phy), options_(options) {}
  bool init() override { return phy_.initialized() || phy_.init(options_) == DpPhyError::None; }
  void exit() override { phy_.exit(); }
  IDpPhy& link_phy() override { return phy_; }
  IDpAuxPhyCalibration* aux_calibration() override { return phy_.aux_calibration(); }

 private:
  QmpDpPhy& phy_;
  QmpDpPhyOptions options_;
};

class EdpOutputPhy final : public IDpOutputPhy {
 public:
  // `edp`: the controller is an eDP controller (the PHY runs in eDP mode, 15.8 step 1).
  EdpOutputPhy(EdpPhy& phy, bool edp) : phy_(phy) { phy_.set_edp_mode(edp); }
  bool init() override { return phy_.initialized() || phy_.init() == DpPhyError::None; }
  void exit() override { phy_.exit(); }
  IDpPhy& link_phy() override { return phy_; }
  IDpAuxPhyCalibration* aux_calibration() override { return nullptr; }   // this PHY has no AUX recalibration

 private:
  EdpPhy& phy_;
};

const char* dp_output_error_name(DpOutputError error);

class DpOutput final : public IDisplayOutput {
 public:
  static constexpr uint32_t kEdidCapacity = 4 * kEdidBlockBytes;
  static constexpr uint32_t kSinkWakeUs = 1'000;   // DisplayPort: a sink leaves D3 within 1 ms of SET_POWER D0
  static constexpr uint32_t kSetPower = 0x600, kSetPowerD0 = 1, kSetPowerD3 = 2, kSetPowerMask = 7;
  static constexpr uint32_t kSinkCount = 0x200, kDeviceServiceIrqVector = 0x201;

  DpOutput(DpController& controller, DpAux& aux, DpLink& link, IDpOutputPhy& phy, driver::IResourceControl& resources,
           const driver::PlatformDevice& device, driver::ITimeSource& time, bool delivered, const DpLinkSettings& settings, bool wide_bus)
      : controller_(controller), aux_(aux), link_(link), phy_(phy), resources_(resources), device_(device), time_(time), delivered_(delivered),
        settings_(settings), wide_bus_(wide_bus) {}
  ~DpOutput() { stop(); }
  DpOutput(const DpOutput&) = delete;
  DpOutput& operator=(const DpOutput&) = delete;

  // 12.7.1 and the PHY init, then 13.4 step 1. On failure what this call turned on is off again.
  [[nodiscard]] DpOutputError start() override;
  // Stream and link off when on, AUX off, HPD and interrupts off, the PHY's exit, `core_aux` and `core_iface` off.
  void stop() override;
  bool started() const override { return started_; }
  bool edp() const { return controller_.edp(); }

  // Looks at the connector: HPD (eDP: always there), then the sink's capabilities and EDID when something is there. True when the
  // connection or what was read changed.
  bool detect() override;
  bool connected() const override { return connected_; }
  ConstByteView edid() const override { return ConstByteView(edid_, edid_bytes_); }
  const DpSinkCaps& caps() const { return caps_; }
  // Bits per component of the link: 6 when the EDID's digital input says 6 bits (an eDP panel), else 8.
  uint8_t bpc() const override { return bpc_; }
  // The mode fits the link at this connector's bpc (12.7.2 step 2, the same rates and lanes the bring-up chooses from).
  bool mode_fits(const OutputMode& mode) const override;
  // The DpMode the link and stream registers take for `mode` (wide bus as the controller's configuration says).
  DpMode dp_mode(const OutputMode& mode) const;

  [[nodiscard]] DpOutputError enable(const OutputMode& mode) override;
  bool streaming() const { return link_.streaming(); }
  bool needs_periph_flush() const override { return link_.needs_periph_flush(); }
  bool wide_bus() const override { return wide_bus_; }
  void begin_disable() override;
  void end_disable() override;

  // The interrupt routine's part (the MDSS chained dispatch or the line of the controller).
  bool handle_interrupt() override { return controller_.handle_interrupt(); }
  // The thread part: HPD events (polling the controller first when no interrupt is delivered).
  DpServiceResult service() override;
  OutputConnector connector() const override { return edp() ? OutputConnector::Edp : OutputConnector::DisplayPort; }
  IntfType intf_type() const override { return IntfType::Dp; }
  const char* error_text(DpOutputError error) const override { return dp_output_error_name(error); }

  DpLinkError link_error() const { return link_error_; }
  DpController& controller() { return controller_; }

 private:
  [[nodiscard]] bool wake_sink(bool on);
  void forget_sink();
  bool read_sink();
  [[nodiscard]] bool link_ok();

  DpController& controller_;
  DpAux& aux_;
  DpLink& link_;
  IDpOutputPhy& phy_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  bool delivered_;
  DpLinkSettings settings_;
  bool wide_bus_;   // the controller's wide bus (7.9): the stream and the DPU INTF both use it
  DpSinkCaps caps_{};
  uint8_t edid_[kEdidCapacity] = {};
  uint32_t edid_bytes_ = 0;
  uint8_t bpc_ = 8;
  bool started_ = false, connected_ = false, iface_on_ = false, aux_clock_on_ = false, phy_on_ = false;
  DpLinkError link_error_ = DpLinkError::None;
};

}  // namespace hardware::qcom_display
