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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVblank.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

uint32_t scanline_offset(const DisplayInfo& info, bool hdmi) {
  if (info.version >= 20 || info.platform == Platform::Battlemage) return 1;
  return hdmi ? 2u : 1u;
}

uint32_t IntelDisplaySklVblank::counter(uint8_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return 0;
  if ((software_pipes_ >> pipe) & 1u) return __atomic_load_n(&software_[pipe], __ATOMIC_RELAXED);
  return r_.read32(reg::PipeFrmcountG4x(pipe));
}

void IntelDisplaySklVblank::set_software_counter(uint8_t pipe, bool software) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return;
  if (software) {
    // Continue from the hardware value so the counter does not jump backwards.
    __atomic_store_n(&software_[pipe], r_.read32(reg::PipeFrmcountG4x(pipe)), __ATOMIC_RELAXED);
    software_pipes_ = uint8_t(software_pipes_ | (1u << pipe));
  } else {
    software_pipes_ = uint8_t(software_pipes_ & ~(1u << pipe));
  }
}

void IntelDisplaySklVblank::vblank_event(uint8_t pipe) {
  if (pipe < 4 && ((software_pipes_ >> pipe) & 1u)) __atomic_fetch_add(&software_[pipe], 1u, __ATOMIC_RELAXED);
}

uint32_t IntelDisplaySklVblank::flip_counter(uint8_t pipe) {
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return 0;
  return r_.read32(reg::PipeFlipcountG4x(pipe));
}

bool IntelDisplaySklVblank::scanline(uint8_t pipe, const VblankTiming& timing, uint32_t* line) {
  if (pipe >= 4 || !info_.has_pipe(pipe) || timing.vtotal == 0) [[unlikely]] return false;
  uint32_t dsl = reg::kPipedslLineMask.take(r_.read32(reg::Pipedsl(pipe)));
  // A 0 just before vblank start may be spurious: read again until it changes (100 x 1 µs).
  for (uint32_t i = 0; dsl == 0 && i < kSpuriousRetries; ++i) {
    time_.delay_us(kSpuriousRetryUs);
    dsl = reg::kPipedslLineMask.take(r_.read32(reg::Pipedsl(pipe)));
  }
  *line = scanline_from_dsl(dsl, timing.vtotal, scanline_offset(info_, timing.hdmi));
  return true;
}

bool IntelDisplaySklVblank::scanline_from_timestamps(uint8_t pipe, const VblankTiming& timing, uint32_t* line) {
  if (pipe >= 4 || !info_.has_pipe(pipe) || timing.vtotal == 0 || timing.htotal == 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < kTimestampRetries; ++i) {
    const uint32_t frame_before = r_.read32(reg::PipeFrmtmstmp(pipe));
    const uint32_t now = r_.read32(reg::kIvbTimestampCtr);
    const uint32_t frame_after = r_.read32(reg::PipeFrmtmstmp(pipe));
    if (frame_before != frame_after) continue;   // a vblank started between the reads
    const uint64_t elapsed_us = uint32_t(now - frame_before);   // the counters wrap together
    uint64_t lines = elapsed_us * timing.pixel_clock_khz / (1000ull * timing.htotal);
    lines = lines > timing.vtotal - 1u ? timing.vtotal - 1u : lines;
    *line = uint32_t((timing.vblank_start + lines) % timing.vtotal);
    return true;
  }
  return false;
}

bool IntelDisplaySklVblank::vblank_start_time(uint8_t pipe, const VblankTiming& timing, uint64_t* time_us) {
  uint32_t line = 0;
  const uint64_t line_ns = timing.line_time_ns();
  if (line_ns == 0 || timing.vblank_start >= timing.vtotal) [[unlikely]] return false;
  const uint64_t now = time_.now_us();
  if (!scanline(pipe, timing, &line)) [[unlikely]] return false;
  const uint64_t since = uint64_t((line + timing.vtotal - timing.vblank_start) % timing.vtotal);
  const uint64_t back_us = since * line_ns / 1000u;
  *time_us = now > back_us ? now - back_us : 0;
  return true;
}

}  // namespace hardware::intel_display_skl
