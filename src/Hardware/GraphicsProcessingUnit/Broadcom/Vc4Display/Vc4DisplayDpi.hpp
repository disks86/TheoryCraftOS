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

// The parallel RGB output (DPI) of BCM2835/6/7 and BCM2711 (docs/Hardware/Broadcom/Vc4Display.md sections 1, 4 and 12.12): the ID check, the
// `DPI_C` word for a panel's bus format, flags and the mode's syncs, and the `core` / `pixel` clocks.
//
// The `core` clock runs from bind to unbind (the ID register answers only then). The output's work is done in the CRTC's pre-configure step (DPI_C, then
// the pixel clock at the mode's rate) so the pixel valve is fed a clock when its EN goes on, and undone in power-down (pixel clock off). Linux runs the
// same writes from the encoder's enable, after the CRTC's; the document does not place them in the 12.4 order, and either order gives the block its
// clock before video starts (VIDEN, step 7).
//
// Not synchronized: the display device serializes calls. pre_configure and power_down may sleep (clock calls).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// The panel's media bus format (12.12 step 2). Default: the panel names none (18-bit 666, FORMAT 4).
enum class DpiBusFormat : uint8_t { Default, Rgb888, Bgr888, Rgb666Padhi, Rgb666, Rgb565, Rgb565Padhi };

// A sync line's polarity as the mode gives it; None: the mode names no polarity (the line is switched off).
enum class SyncPolarity : uint8_t { None, Positive, Negative };

struct DpiPanel {
  DpiBusFormat bus_format = DpiBusFormat::Default;
  bool pixel_data_falling_edge = false;   // the panel samples on the rising edge, so the data is driven on the falling one
  bool data_enable_low = false;           // data-enable active low
};

struct DpiSync {
  SyncPolarity hsync = SyncPolarity::Positive;
  SyncPolarity vsync = SyncPolarity::Positive;
  bool composite = false;            // a composite-sync mode: sync carried on the data-enable line
  bool composite_negative = false;
};
// The syncs of a mode that carries only the two polarity flags (no composite sync, both lines present).
DpiSync dpi_sync_of(const DisplayMode& mode);

// DPI_C for a panel and a mode's syncs, ENABLE set (12.12 steps 1 to 4).
uint32_t dpi_control(const DpiPanel& panel, const DpiSync& sync);

enum class DpiStatus : uint8_t {
  Ok,
  NotPresent,    // DPI_ID does not read "dpi"
  ClockFailed,   // the core or pixel clock answered an error
  NotBound,      // an output step before bind
  Interlaced,    // interlaced modes are not supported (12.12 step 5)
  BadClock,      // a mode clock of 0
};
const char* dpi_status_name(DpiStatus status);

class Dpi final : public ICrtcEncoder {
 public:
  Dpi(driver::IRegisterSpace& regs, driver::IResourceControl& resources, const driver::PlatformDevice& device, const DpiPanel& panel);
  ~Dpi();
  Dpi(const Dpi&) = delete;
  Dpi& operator=(const Dpi&) = delete;

  // Core clock on, then the ID check (the core clock goes off again when it fails).
  [[nodiscard]] DpiStatus bind();
  // Stops the output if it runs and turns the core clock off.
  void unbind();
  bool bound() const { return bound_; }

  // The mode check (mode_valid / atomic check).
  [[nodiscard]] DpiStatus check(const DisplayMode& mode) const;
  // The syncs the next enable uses instead of the mode's two polarity flags (composite sync, a sync line with no polarity). Cleared by clear_sync().
  void set_sync(const DpiSync& sync) { sync_ = sync; }
  void clear_sync() { sync_.reset(); }
  // Always connected: a DPI panel has no detection.
  bool connected() const { return true; }

  // --- ICrtcEncoder
  Encoder kind() const override { return Encoder::Dpi; }
  [[nodiscard]] bool pre_configure(const DisplayMode& mode) override;
  [[nodiscard]] bool pre_enable(const DisplayMode&) override { return true; }
  [[nodiscard]] bool post_enable(const DisplayMode&) override { return true; }
  void post_disable() override {}
  void power_down() override;
  // The firmware never leaves a DPI output for the handover of section 8 (it covers HDMI only); nothing to power.
  [[nodiscard]] bool take_over() override { return bound_; }

  DpiStatus last_status() const { return status_; }
  bool running() const { return pixel_clock_on_; }

 private:
  driver::IRegisterSpace& regs_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  DpiPanel panel_;
  Optional<DpiSync> sync_;
  DpiStatus status_ = DpiStatus::Ok;
  bool bound_ = false;
  bool pixel_clock_on_ = false;
};

}  // namespace hardware::vc4_display
