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

// A connector of the display device (QcomDisplayDevice) as the device sees it, whatever drives it: a DisplayPort / eDP controller
// (DpOutput, 12.7) or an HDMI transmitter (HdmiOutput, 7.8 / 12.5). The device keeps the modes, the framebuffer and the DPU path; the
// output keeps the controller, the PHY and what the monitor said. The order around the DPU INTF is the same for both:
//   enable(mode)      the PHY, the controller and the link (if any) set up for `mode`, the controller sending;
//   [the device starts the DPU path]
//   begin_disable()   what must happen while the INTF still runs (DP: PUSH_IDLE; HDMI: nothing);
//   [the device stops the DPU path]
//   end_disable()     the controller and the PHY off.
//
// Concurrency: handle_interrupt() runs in the interrupt routine (registers and atomics only). Everything else is called from the device's
// thread with its lock held, and may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayModes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

// Why an output refused (shared by both kinds; error_text() says it in the output's own words).
enum class DpOutputError : uint8_t {
  None,
  Clock,          // a clock or supply of the controller could not be enabled
  DeviceGone,     // the controller does not answer (HW_VERSION all ones)
  Phy,            // the PHY's init or power-on failed
  NotConnected,   // nothing on the connector
  NoMode,         // the output cannot carry the mode
  SinkPower,      // DP: SET_POWER D0 was not accepted
  Link,           // DP: link bring-up or training failed; HDMI: the timing was refused
  Stream,         // DP: stream on failed; HDMI: the infoframe was refused
  NotStarted,
};

enum class OutputConnector : uint8_t { DisplayPort, Edp, Hdmi };

// What service() found.
struct DpServiceResult {
  bool connector_changed = false;   // plugged, unplugged or replugged: the device re-detects and re-plans its modes
  bool retrained = false;           // DP: an IRQ_HPD found the link degraded and it was retrained
  bool link_lost = false;           // DP: the retrain failed: the stream is gone until the next mode set
};

class IDisplayOutput {
 public:
  // The controller and PHY up far enough to see a monitor. On failure what this call turned on is off again.
  [[nodiscard]] virtual DpOutputError start() = 0;
  virtual void stop() = 0;
  virtual bool started() const = 0;

  // Looks at the connector and reads the monitor's EDID when one is there. True when the connection or what was read changed.
  virtual bool detect() = 0;
  virtual bool connected() const = 0;
  virtual ConstByteView edid() const = 0;
  // Bits per component sent to the monitor (6 or 8).
  virtual uint8_t bpc() const = 0;
  virtual bool mode_fits(const OutputMode& mode) const = 0;

  [[nodiscard]] virtual DpOutputError enable(const OutputMode& mode) = 0;
  virtual void begin_disable() = 0;
  virtual void end_disable() = 0;

  // The interrupt routine's part, and the thread part of hot plug (polling the controller when no interrupt is delivered).
  virtual bool handle_interrupt() = 0;
  virtual DpServiceResult service() = 0;

  virtual OutputConnector connector() const = 0;
  // The DPU INTF this output takes its pixels from (7.9 / the catalog): its type and controller index.
  virtual IntfType intf_type() const = 0;
  virtual bool wide_bus() const = 0;
  // DP controllers from 1.2: the CTL PERIPH bit goes with the INTF flush (12.7.5).
  virtual bool needs_periph_flush() const = 0;
  virtual const char* error_text(DpOutputError error) const = 0;

 protected:
  IDisplayOutput() = default;
  ~IDisplayOutput() = default;
};

}  // namespace hardware::qcom_display
