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

// The composite video output (VEC) of RP1 on BCM2712 boards (docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 3, 5 and 9): a front end that reads the
// framebuffer and converts it to YUV, a back end at 108 MHz that upsamples by an integer rate and adds sync, burst and pedestal. A different design from
// the BCM283x/BCM2711 VEC of Vc4DisplayVec.hpp; only the TV standard names are shared.
//
// Fields are sent one at a time (the engine's own interlace can only change buffers once per frame): interlaced and "fake 31 kHz" modes read with twice
// the pitch, and interlaced modes move between the fields from the MATCH interrupt, which rewrites the address registers. That write happens in the fast
// routine, so flip() and interrupt() must not run at the same time: the display device holds its interrupt-masking lock around both. stop() sleeps.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayVec.hpp"

namespace hardware::vc4_display {

// Section 5 "Pixel clock and mode limits".
[[nodiscard]] bool rp1_vec_mode_valid(const DisplayMode& mode);

// The base mode of section 9, in table order.
enum class Rp1VecSystem : uint8_t { Ntsc525p, Ntsc525i, Pal625p, Pal625i, Pal525p, Pal525i, SystemA, SystemE };

// Everything section 5 steps 2 to 8 work out for a mode and a TV standard: the register words in write order.
struct Rp1VecPlan {
  Rp1VecSystem system;
  bool fake_31khz;        // a progressive mode of 500 lines or more: alternate framebuffer lines on alternate fields
  bool field_flip;        // the base mode is interlaced: the field is changed from the MATCH interrupt
  bool first_field_lower; // the first field shown is the lower one (the table's first_field_odd)
  uint32_t rate;          // upsampling rate 4..16
  uint32_t width, height, wmax, hpad_right, vpad_bottom;
  uint32_t shift, imask, rgbsz;
  uint32_t dma_area, yuv_scaling, back_porch, front_porch, mode;
  uint32_t dac_80, dac_bc, dac_c8, dac_cc;
  uint64_t nco;
  uint32_t dac_ec;
  uint32_t irq_enables;
};
// Empty when rp1_vec_mode_valid() is false.
[[nodiscard]] Optional<Rp1VecPlan> rp1_vec_plan(const DisplayMode& mode, TvStandard standard, Rp1Format format);

// Fixed words of step 6 and 8.
inline constexpr uint32_t kRp1VecApbTimeout = 0x38, kRp1VecDacC4 = 0x007bffff, kRp1VecDacD0 = 0x02000000;
inline constexpr uint32_t kRp1VecFir[4] = {0x00000000, 0x0be20200, 0x20f0f800, 0x265c7f00};
inline constexpr uint64_t kRp1VecPllHz = 1'188'000'000, kRp1VecClockHz = 108'000'000;

class Rp1Vec {
 public:
  Rp1Vec(driver::IRegisterSpace& vec, driver::IRegisterSpace& video_out, Rp1ClockGenerator& clocks, driver::ITimeSource& time)
      : regs_(vec), video_out_(video_out), clocks_(clocks), time_(time) {}

  [[nodiscard]] bool present();
  [[nodiscard]] Rp1Status check(const DisplayMode& mode, const Rp1Framebuffer& framebuffer, TvStandard standard) const;
  // PLL_VIDEO_CORE 1188 MHz, PLL_VIDEO_SEC 108 MHz, CLK_VEC 108 MHz; VIDEO_OUT; the set-up of section 5; the first address. A busy engine is stopped
  // first. On failure nothing is left on.
  [[nodiscard]] Rp1Status enable(const DisplayMode& mode, const Rp1Framebuffer& framebuffer, TvStandard standard);
  [[nodiscard]] Rp1Status flip(const Rp1Framebuffer& framebuffer);
  // CONTROL = 0, up to 100 ms for DONE, IRQ_ENABLES = 0, then VIDEO_OUT and the clock off.
  bool disable(bool poll);
  // The fast routine: flags acknowledged; DMA counts a vblank; MATCH moves to the other field.
  uint32_t interrupt();

  bool running() const { return running_; }
  uint32_t vblanks() const { return __atomic_load_n(&vblanks_, __ATOMIC_ACQUIRE); }
  const Rp1VecPlan& plan() const { return plan_; }
  bool lower_field() const { return __atomic_load_n(&lower_field_, __ATOMIC_ACQUIRE); }

 private:
  void write_address(uint64_t address);
  bool stop(bool poll);
  void power_off();

  driver::IRegisterSpace& regs_;
  driver::IRegisterSpace& video_out_;
  Rp1ClockGenerator& clocks_;
  driver::ITimeSource& time_;
  Rp1VecPlan plan_{};
  DisplayMode mode_;
  Rp1Framebuffer framebuffer_;
  bool running_ = false;
  // Read by the fast routine: the base address shown (0: none), the framebuffer pitch, the field shown.
  uint64_t last_address_ = 0;   // __atomic
  uint32_t last_pitch_ = 0;     // __atomic
  bool lower_field_ = false;    // __atomic
  uint32_t events_ = 0;         // __atomic
  uint32_t vblanks_ = 0;        // __atomic
};

}  // namespace hardware::vc4_display
