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

// Display interplay through the ring (docs/Hardware/Intel/Gen3.md 10.1, 12, 18.21): page flips with MI_DISPLAY_FLIP behind the wait for the
// plane's previous flip, and scan-line waits (MI_LOAD_SCAN_LINES_INCL sent twice, then MI_WAIT_FOR_EVENT on the pipe's scan-line window)
// for tear-free blits. The flip completes at the plane's next vertical blank and is reported by the plane's flip-pending bit in IIR
// (11 plane A, 10 plane B), which the display code handles (IIntelGen3DisplayInterrupts).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen3 {

enum class DisplayPlane : uint8_t { A = 0, B = 1 };
enum class DisplayPipe : uint8_t { A = 0, B = 1 };

// Every flip sequence is this long on both generations (wait, MI_NOOP, then the 4-dword Gen2 flip or the 3-dword Gen3 flip plus MI_NOOP).
inline constexpr uint32_t kFlipDwords = 6;
inline constexpr uint32_t kScanlineWaitDwords = 6;   // two loads of 2 dwords, the wait, MI_NOOP

// 10.1 MI_DISPLAY_FLIP: MI_WAIT_FOR_EVENT on the plane's flip-done bit and MI_NOOP (one flip outstanding per plane), then the flip of
// `plane` to `base` (GGTT offset of the new surface plus the x/y offset of the visible origin) with stride `stride` bytes. Gen2 adds the
// auxiliary base dword, written 0. `mappable_bytes`: the CPU-mappable part of the GGTT, where scanout buffers must lie (12).
// BadArgument for a base outside it or a stride of 0, NoSpace when the writer is full (nothing is written then).
[[nodiscard]] Status emit_display_flip(const Chip& chip, intel_mem::IntelMemCommandWriter& w, DisplayPlane plane, uint32_t stride, uint64_t base,
                                       uint64_t mappable_bytes);

// The scan-line window of a wait: lines [first, last] inclusive of a mode with `vdisplay` visible lines. Interlaced modes count field lines
// (halved). A window that reaches the last visible line ends 2 lines early (the chips have no start-of-vblank event: 10.1). False for an
// empty or out-of-range window.
struct ScanlineWindow {
  uint32_t first = 0, last = 0;
};
[[nodiscard]] bool scanline_window(uint32_t first, uint32_t last, uint32_t vdisplay, bool interlaced, ScanlineWindow* out);

// 10.1: MI_LOAD_SCAN_LINES_INCL twice for `pipe` with `window`, then MI_WAIT_FOR_EVENT on the pipe's scan-line-window bit, then MI_NOOP.
[[nodiscard]] Status emit_scanline_wait(intel_mem::IntelMemCommandWriter& w, DisplayPipe pipe, const ScanlineWindow& window);

}  // namespace hardware::intel_gen3
