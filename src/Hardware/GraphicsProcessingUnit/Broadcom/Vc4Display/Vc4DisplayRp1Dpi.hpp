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

// The parallel RGB output (DPI) of RP1 on BCM2712 boards (docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 2, 3 and 4): one single-plane pipe made of
// the scanout DMA engine in the DPI window, the VIDEO_OUT block it shares with the VEC, and the video PLL it owns.
//
// Progressive modes only: an interlaced mode needs an RP1 PIO program to regenerate VSYNC (section 4), and the PIO block is not described, so such a mode
// is refused (Rp1Status::Interlaced). The bus pins come from the devicetree's pin configuration, which the firmware applies; this class does not touch
// GPIO.
//
// Not synchronized: the display device serializes calls, and holds its interrupt-masking lock around flip() and interrupt(). enable() and disable()
// sleep (the PLL lock poll, the 100 ms drain).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dma.hpp"

namespace hardware::vc4_display {

// The panel's media bus format (section 4, "Output formats"). The default, when the panel names none, is RGB666_1X18.
enum class Rp1DpiBus : uint8_t {
  Rgb565_1x16,
  Rgb666_1x18,
  Bgr666_1x18,
  Rgb888_1x24,
  Bgr888_1x24,
  Rgb101010_1x30,
  Rgb565_1x24Cpadhi,
  Rgb666_1x24Cpadhi,
  Bgr666_1x24Cpadhi,
};
inline constexpr uint32_t kRp1DpiBusCount = 9;
bool rp1_dpi_bus_is_bgr(Rp1DpiBus bus);

struct Rp1DpiPanel {
  Rp1DpiBus bus = Rp1DpiBus::Rgb666_1x18;
  bool pixel_clock_inverted = false;   // the panel samples on the falling edge (VIDEO_OUT SEL.PCLK_INV)
  bool de_active_low = false;          // DE active low (CONTROL DEN_POL)
};

// SHIFT, IMASK, OMASK and RGBSZ for a framebuffer format on a bus format: the input codes (permuted for a BGR bus), the output positions and masks, and
// the corrections the 30-bit internal bus forces (section 4 table).
Rp1ColourWords rp1_dpi_colour(Rp1Format framebuffer, Rp1DpiBus bus);

// The clock plan of section 4: the pixel clock clamped to 1..200 MHz, the divider output (the pixel clock doubled until at least 100 MHz) and the VCO
// (divider output * 2 * ceil(500 MHz / divider output)).
struct Rp1DpiClock {
  uint64_t pixel_hz, divider_hz, vco_hz;
};
Rp1DpiClock rp1_dpi_clock(uint32_t clock_khz);
inline constexpr uint64_t kRp1DpiMaxPixelHz = 200'000'000, kRp1DpiMinPixelHz = 1'000'000;

class Rp1Dpi {
 public:
  Rp1Dpi(driver::IRegisterSpace& dpi, driver::IRegisterSpace& video_out, Rp1ClockGenerator& clocks, driver::ITimeSource& time, const Rp1DpiPanel& panel)
      : dma_(dpi, time), video_out_(video_out), clocks_(clocks), panel_(panel) {}

  // VIDEO_OUT BLOCK_ID reads "VOCF".
  [[nodiscard]] bool present();
  // The mode and framebuffer checks (no hardware access).
  [[nodiscard]] Rp1Status check(const DisplayMode& mode, const Rp1Framebuffer& framebuffer) const;
  // Section 4: the video PLL and CLK_DPI, VIDEO_OUT, the clock on, the engine set-up and the first address. A busy engine (left running by the firmware)
  // is stopped first. On failure nothing is left on: the clock is off and VIDEO_OUT powered down.
  [[nodiscard]] Rp1Status enable(const DisplayMode& mode, const Rp1Framebuffer& framebuffer);
  // A page flip: the next frame shows `framebuffer` (same format and size as the enable; a format change needs a disable and an enable).
  [[nodiscard]] Rp1Status flip(const Rp1Framebuffer& framebuffer);
  // Stop the engine (100 ms drain), power VIDEO_OUT down, the clock off. `poll`: no interrupt line attached. Returns whether the engine drained.
  bool disable(bool poll);
  // The fast routine: the engine's flags acknowledged; DMA_READY counts a vblank, UNDERFLOW an underrun (0: not this engine's interrupt).
  uint32_t interrupt();

  bool running() const { return running_; }
  uint32_t vblanks() const { return __atomic_load_n(&vblanks_, __ATOMIC_ACQUIRE); }
  uint32_t underflows() const { return __atomic_load_n(&underflows_, __ATOMIC_ACQUIRE); }
  Rp1ScanoutDma& engine() { return dma_; }
  const DisplayMode& mode() const { return mode_; }

 private:
  void power_off();

  Rp1ScanoutDma dma_;
  driver::IRegisterSpace& video_out_;
  Rp1ClockGenerator& clocks_;
  Rp1DpiPanel panel_;
  DisplayMode mode_;
  Rp1Framebuffer framebuffer_;
  bool running_ = false;
  uint32_t vblanks_ = 0, underflows_ = 0;   // __atomic
};

}  // namespace hardware::vc4_display
