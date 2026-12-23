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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Flip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kPlaneShift = 20;                 // MI_DISPLAY_FLIP bits 21:20
constexpr uint32_t kPipeBScanlines = 1u << 20;       // MI_LOAD_SCAN_LINES_INCL bit 20
constexpr uint32_t kWaitPipeAScanlineWindow = 1u << 1, kWaitPipeBScanlineWindow = 1u << 5;   // MI_WAIT_FOR_EVENT
constexpr uint32_t kLineLimit = 0xFFFF;              // each line number is one half of the operand dword

}  // namespace

Status emit_display_flip(const Chip& chip, intel_mem::IntelMemCommandWriter& w, DisplayPlane plane, uint32_t stride, uint64_t base,
                         uint64_t mappable_bytes) {
  if (stride == 0 || base >= mappable_bytes || base > 0xFFFFFFFFu) [[unlikely]] return Status::BadArgument;
  if (!w.room(kFlipDwords)) [[unlikely]] return Status::NoSpace;
  const uint32_t plane_bits = uint32_t{static_cast<uint8_t>(plane)} << kPlaneShift;
  const uint32_t wait = mi::kMiWaitForEvent | (plane == DisplayPlane::A ? mi::kMiWaitForPlaneAFlip : mi::kMiWaitForPlaneBFlip);
  const uint32_t address = static_cast<uint32_t>(base);
  if (chip.gen2()) {
    const uint32_t dwords[kFlipDwords] = {wait, mi::kMiNoop, mi::kMiDisplayFlip | plane_bits, stride, address, 0};
    return w.emit(ArrayView<const uint32_t>(dwords, kFlipDwords)) ? Status::Ok : Status::NoSpace;
  }
  const uint32_t dwords[kFlipDwords] = {wait, mi::kMiNoop, mi::kMiDisplayFlipI915 | plane_bits, stride, address, mi::kMiNoop};
  return w.emit(ArrayView<const uint32_t>(dwords, kFlipDwords)) ? Status::Ok : Status::NoSpace;
}

bool scanline_window(uint32_t first, uint32_t last, uint32_t vdisplay, bool interlaced, ScanlineWindow* out) {
  *out = {};
  if (vdisplay == 0 || first > last || last >= vdisplay) [[unlikely]] return false;
  uint32_t lines = vdisplay;
  if (interlaced) {
    first /= 2;
    last /= 2;
    lines = (vdisplay + 1) / 2;
  }
  if (last + 1 >= lines) {   // reaches the bottom: end 2 lines early
    if (lines < 3) [[unlikely]] return false;
    last = lines - 3;
  }
  if (first > last || last > kLineLimit) [[unlikely]] return false;
  out->first = first;
  out->last = last;
  return true;
}

Status emit_scanline_wait(intel_mem::IntelMemCommandWriter& w, DisplayPipe pipe, const ScanlineWindow& window) {
  if (window.first > window.last || window.last > kLineLimit) [[unlikely]] return Status::BadArgument;
  if (!w.room(kScanlineWaitDwords)) [[unlikely]] return Status::NoSpace;
  const uint32_t load = mi::kMiLoadScanLinesIncl | (pipe == DisplayPipe::B ? kPipeBScanlines : 0u);
  const uint32_t lines = (window.first << 16) | window.last;
  const uint32_t wait = mi::kMiWaitForEvent | (pipe == DisplayPipe::A ? kWaitPipeAScanlineWindow : kWaitPipeBScanlineWindow);
  const uint32_t dwords[kScanlineWaitDwords] = {load, lines, load, lines, wait, mi::kMiNoop};
  return w.emit(ArrayView<const uint32_t>(dwords, kScanlineWaitDwords)) ? Status::Ok : Status::NoSpace;
}

}  // namespace hardware::intel_gen3
