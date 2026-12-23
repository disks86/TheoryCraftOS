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

// Waiting for vertical blanks by the hardware frame counter (docs/Hardware/Intel/DisplayLegacy.md section 14.5): PIPE_FRMCOUNT_G4X of a
// pipe steps once per frame on G4x, Ironlake and later, Valleyview and Cherryview. The power features (IPS, section 15.4) and the audio
// sequences (section 12.25) wait one or two frames between their steps. On Haswell/Broadwell the counter is the pipe's, whichever
// transcoder (A to C or eDP) feeds it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"

namespace hardware::intel_display_legacy {

// A frame lasts at most this long in any mode the timing checks of section 5.1 accept (the wait gives up after it).
inline constexpr uint64_t kFrameTimeoutUs = 100000;
inline constexpr uint64_t kFramePollUs = 100;

// Whether the platform has PIPE_FRMCOUNT_G4X.
[[nodiscard]] bool has_g4x_frame_counter(Platform platform);

// Waits until the frame counter of `pipe` has stepped `frames` times, each step within kFrameTimeoutUs. When `pipe_running` is false
// nothing is waited for (a stopped pipe has no vblank, and what the wait would separate takes effect at once). WrongPlatform without the
// counter, InvalidArgument for a pipe the chip lacks, Timeout when the counter stands still (the pipe is not running after all).
[[nodiscard]] DisplayStatus wait_frames(const DisplayIo& io, uint8_t pipe, uint32_t frames, bool pipe_running = true);

// Waits for `count` vblanks of a running `pipe` on any platform: by the frame counter where the platform has PIPE_FRMCOUNT_G4X, else
// from the scan line (PIPEDSL, section 6.1): leave the vertical blank of `mode` (the mode the pipe runs), then reach its start again.
// InvalidArgument for a pipe the chip lacks; Timeout when the counter or the scan line stands still for kFrameTimeoutUs.
[[nodiscard]] DisplayStatus wait_vblanks(const DisplayIo& io, uint8_t pipe, const DisplayMode& mode, uint32_t count);

}  // namespace hardware::intel_display_legacy
