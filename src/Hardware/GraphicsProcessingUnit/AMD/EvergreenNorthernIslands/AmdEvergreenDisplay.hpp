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

// The display registers of docs/Hardware/AMD/EvergreenNorthernIslands.md section 12 that the driver programs directly, besides what
// RadeonKmsCore's scan-out (surface, page flip with its read-back, LUT) and ATOM layers do: the hot-plug pins (12.3), the FMT
// dithering and truncation (12.2) and the line-buffer split with the DMIF allocation (12.5, first part).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

namespace hpd {
inline constexpr uint32_t kPins = 6;
inline constexpr uint32_t kStride = 0xC;
inline constexpr uint32_t kConnectionTimer = 0x9C4, kRxIntTimer = 0xFA;
}  // namespace hpd

// 12.3. Every call is false (and touches nothing) for a pin outside 0 .. 5.
// Init: the pin's timers and EN, except for eDP and LVDS panels (`panel`), whose pin is left off; then the polarity is armed.
[[nodiscard]] bool hpd_init(AmdEvergreenHardware& hw, uint32_t pin, bool panel);
[[nodiscard]] bool hpd_fini(AmdEvergreenHardware& hw, uint32_t pin);
// The sense bit (true: connected). False in `*connected` for a bad pin as well.
[[nodiscard]] bool hpd_sense(AmdEvergreenHardware& hw, uint32_t pin, bool* connected);
// Arms the pin for the next change (connected: interrupt on disconnect, and the other way round). Called after every hot-plug
// interrupt.
[[nodiscard]] bool hpd_set_polarity(AmdEvergreenHardware& hw, uint32_t pin);

// 12.2: what the encoder drives.
struct FmtOutput {
  uint32_t bpc = 8;          // the sink's bits per colour; 0: unknown (nothing written)
  bool dither = false;       // the connector's dither property
  bool skip = false;         // an LCD panel (eDP, LVDS: ATOM sets FMT up) or an analog output
};
// FMT_BIT_DEPTH_CONTROL of `crtc`. False (nothing written) for a bad CRTC, a skipped output or an unknown depth.
[[nodiscard]] bool program_fmt(AmdEvergreenHardware& hw, uint32_t crtc, const FmtOutput& output);

// 12.5: the line-buffer split of `crtc` and, on DCE4.1, DCE5 and DCE6.1, its DMIF buffers. `enabled`: the CRTC has a mode;
// `partner_enabled`: the other CRTC of its pair has one. Returns the line-buffer size the watermark code uses (twice the listed width,
// 0 for a disabled CRTC). `*dmif_done` (if given) is false when the DMIF allocation did not complete within usec_timeout.
uint32_t line_buffer_adjust(AmdEvergreenHardware& hw, uint32_t crtc, bool enabled, bool partner_enabled, bool* dmif_done = nullptr);

}  // namespace hardware::amd_evergreen
