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

}  // namespace hardware::intel_display_legacy
