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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

bool has_g4x_frame_counter(Platform platform) {
  return is_g4x(platform) || display_generation(platform) >= 5 || is_vlv_or_chv(platform);
}

DisplayStatus wait_frames(const DisplayIo& io, uint8_t pipe, uint32_t frames, bool pipe_running) {
  if (!has_g4x_frame_counter(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!pipe_running) return DisplayStatus::Ok;
  uint32_t last = io.read(reg::kPipeFrmcountG4x, pipe);
  for (uint32_t frame = 0; frame < frames; ++frame) {
    const uint64_t deadline = io.time().now_us() + kFrameTimeoutUs;
    for (;;) {
      const uint32_t now = io.read(reg::kPipeFrmcountG4x, pipe);
      if (now != last) {
        last = now;
        break;
      }
      if (io.time().now_us() >= deadline) [[unlikely]] return DisplayStatus::Timeout;
      io.delay_us(kFramePollUs);
    }
  }
  return DisplayStatus::Ok;
}

namespace {

constexpr uint64_t kScanlinePollUs = 10;

// Polls PIPEDSL until the line is (or is not) below `start`, bounded by kFrameTimeoutUs.
[[nodiscard]] bool wait_scanline_side(const DisplayIo& io, uint8_t pipe, uint32_t start, bool below) {
  const uint64_t begin = io.time().now_us();
  for (;;) {
    const uint32_t line = reg::kPipedslLineMask.take(io.read(reg::kPipedsl, pipe));
    if ((line < start) == below) return true;
    if (io.time().now_us() - begin >= kFrameTimeoutUs) [[unlikely]] return false;
    io.delay_us(kScanlinePollUs);
  }
}

}  // namespace

DisplayStatus wait_vblanks(const DisplayIo& io, uint8_t pipe, const DisplayMode& mode, uint32_t count) {
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (has_g4x_frame_counter(io.platform())) return wait_frames(io, pipe, count, true);
  // The line the vertical blank starts on as PIPEDSL counts it (field lines when interlaced).
  const uint32_t blank = mode.vblank_start != 0 ? mode.vblank_start : mode.vdisplay;
  const uint32_t start = mode.interlace ? (blank + 1) / 2 : blank;
  for (uint32_t i = 0; i < count; ++i) {
    if (!wait_scanline_side(io, pipe, start, true) || !wait_scanline_side(io, pipe, start, false)) [[unlikely]] return DisplayStatus::Timeout;
  }
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
