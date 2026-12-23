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

// The output colour stage of GEN5 (BCM2711) and GEN6 (BCM2712) channels, which only the Raspberry Pi kernel uses (docs/Hardware/Broadcom/Vc4Display.md
// section 11, Vc4Display.Downstream.md sections 2 and 3): the 16-point piecewise-linear gamma tables of GEN5 and D0 (with GEN5's read-back-and-retry
// loading and the retry on the next vblanks), and the per-channel colour matrices of GEN5 (OLEDCOEF(x)), C0 (CFC2) and D0 (DISPX_CSC). GEN4's 256-entry
// LUT and its shared matrix stay in Hvs.
//
// Not synchronized: the display device's lock covers it, as for Hvs. The GEN5 loading may sleep (50 to 100 us waits): never call it from the interrupt
// routine; the vblank retry runs from the device's deferred work.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

inline constexpr uint32_t kPwlPoints = 16;

// One PWL point: word 0 = X [31:20] | C [15:0], word 1 = GRAD [11:0] (12-bit pipeline formats).
struct PwlPoint {
  uint32_t word0 = 0;
  uint32_t word1 = 0;
};
// The linear table: point i = X i << 8, C i << 12, GRAD 1 << 8.
void pwl_linear(ArrayView<PwlPoint> out);
// From a DRM gamma LUT of n 16-bit entries (n a multiple of 16, at least 32). False for any other size or a short output.
[[nodiscard]] bool pwl_from_lut(ArrayView<const uint16_t> lut, ArrayView<PwlPoint> out);

// The two's complement coefficient of a DRM S31.32 sign-magnitude value with `fraction_bits` fractional bits in a `bits`-wide field, saturated to the
// largest positive value (Downstream section 3).
uint32_t ctm_twos_complement(uint64_t s31_32, uint32_t bits, uint32_t fraction_bits);

enum class ColorStatus : uint8_t {
  Ok,
  Unsupported,     // the generation has no such stage (GEN4: Hvs; C0: no gamma)
  BadArgument,     // LUT or matrix size, or channel number
  OutOfRange,      // a coefficient above the limit (GEN5 |c| <= 1, D0 |c| < 4)
  Conflict,        // D0: gamma and a matrix at once (the hardware applies gamma first; DRM defines the matrix first)
  Retrying,        // GEN5: a word did not stick within 10 ms; the load is retried on the next vblanks (retry_gamma)
  GaveUp,          // GEN5: ten vblank retries failed too
};
const char* color_status_name(ColorStatus status);

class OutputColor {
 public:
  OutputColor(driver::IRegisterSpace& regs, Hvs& hvs, driver::ITimeSource& time) : regs_(regs), hvs_(hvs), time_(time) {}

  // Gamma from three DRM LUTs of the same size; empty views load the linear table. `hdisplay` gives GEN5's park line. GEN5 keeps DISPBKGNDx.GAMMA set
  // (it is never cleared on a running channel); D0 sets DITHERGAMMA.GAMMA(x) and DISPx_CTRL1.CSC_EN.
  [[nodiscard]] ColorStatus set_gamma(uint32_t fifo, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue,
                                      uint32_t hdisplay);
  // No LUT: GEN5 loads the linear table (the enable stays); D0 clears its gamma enable.
  [[nodiscard]] ColorStatus clear_gamma(uint32_t fifo, uint32_t hdisplay);
  // The 3x3 matrix (DRM row-major S31.32) of one channel.
  [[nodiscard]] ColorStatus set_ctm(uint32_t fifo, ArrayView<const uint64_t> matrix);
  // No matrix. GEN5 on a running channel loads the identity and keeps ENB, which channel_stopped() clears later.
  [[nodiscard]] ColorStatus clear_ctm(uint32_t fifo);
  // GEN5: the channel was stopped (modeset): a matrix left enabled as identity is switched off now.
  void channel_stopped(uint32_t fifo);

  // GEN5: whether a failed table load waits for a vblank retry, and the retry itself (called once per vblank from deferred work).
  bool gamma_retry_pending(uint32_t fifo) const { return fifo < kFifoCount && retries_left_[fifo] != 0; }
  [[nodiscard]] ColorStatus retry_gamma(uint32_t fifo, uint32_t hdisplay);

 private:
  [[nodiscard]] bool load_gen5(uint32_t fifo, uint32_t hdisplay);
  [[nodiscard]] bool write_checked(uint32_t offset, uint32_t value, uint32_t mask, uint32_t fifo, uint32_t park_line);
  void load_d0(uint32_t fifo);
  void update_d0_enables(uint32_t fifo);
  uint32_t next_random();
  uint32_t components(uint32_t fifo) const { return fifo == 2 ? 4 : 3; }

  driver::IRegisterSpace& regs_;
  Hvs& hvs_;
  driver::ITimeSource& time_;
  // The table of each channel, components B, G, R, A.
  PwlPoint tables_[kFifoCount][4][kPwlPoints] = {};
  uint8_t retries_left_[kFifoCount] = {};
  bool gamma_on_[kFifoCount] = {};
  bool ctm_on_[kFifoCount] = {};
  bool identity_left_[kFifoCount] = {};   // GEN5: ENB kept with the identity matrix until the channel stops
  uint32_t random_ = 0x9e3779b9u;
};

}  // namespace hardware::vc4_display
