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

// The URB partition (docs/Hardware/Intel/Gen4Gen5.md 11.3) and the constant buffer (CURBE, 11.4).
//
// URB: five sections in increasing address order (VS, GS, CLIP, SF, CS), each a count of entries of one size in 512-bit rows. The chip's
// preferred counts are tried first (VS 32/64/128 on 965/G4X/ILK, SF 8/48 on 965-G4X/ILK), then the table's base preferred counts (VS 32,
// GS 8, CLIP 10, SF 8, CS 4), then the minimum counts (16, 4, 5, 1, 1); if even those do not fit the state cannot be drawn. URB_FENCE is
// emitted with the six reallocate bits and the section ends as fences, padded with MI_NOOP first when its dword offset in the batch modulo
// 16 is above 12 (the "must not cross 64 bytes" erratum, with the older driver's margin); then CS_URB_STATE.
//
// CURBE: up to 32 units of 16 floats, WM constants, then clip planes (6 fixed + user planes, when user clipping is on), then VS constants
// (at least one unit: the VS hangs without a constant read).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen4 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

struct UrbSizes {
  uint32_t vs_rows = 1;   // vsize: VUE rows (slots / 4 rounded up); 1..5
  uint32_t sf_rows = 1;   // sfsize: 1..12
  uint32_t cs_rows = 1;   // csize: CURBE units (11.4); 1..32
};

struct UrbLayout {
  uint32_t nr_vs = 0, nr_gs = 0, nr_clip = 0, nr_sf = 0, nr_cs = 0;
  uint32_t vs_rows = 0, sf_rows = 0, cs_rows = 0;
  uint32_t gs_start = 0, clip_start = 0, sf_start = 0, cs_start = 0;
  uint32_t urb_rows = 0;   // the URB size, the CS fence
  enum class Tier : uint8_t { ChipPreferred, TablePreferred, Minimum } tier = Tier::ChipPreferred;
};

// BadArgument: a size outside the table's limits. NoSpace: even the minimum counts do not fit (the state cannot be drawn).
[[nodiscard]] MemStatus allocate_urb(Group group, const UrbSizes& sizes, UrbLayout* out);
// VS rows from the number of 128-bit VUE slots (header, NDC and clip position included): ceil(slots / 4), at least 1.
uint32_t vue_rows(uint32_t slots);

// URB_FENCE (with the padding) then CS_URB_STATE. `batch_dword_offset` is the dword offset in the batch of the writer's first dword (the
// erratum is about the batch, not the writer). NoSpace if the writer is too small.
[[nodiscard]] MemStatus emit_urb(GenIndex gen, const UrbLayout& layout, uint64_t batch_dword_offset, IntelMemCommandWriter& w);
inline constexpr uint32_t kUrbFenceDwords = 3;
// Whether URB_FENCE at batch dword offset `d` needs padding first, and how many MI_NOOPs.
inline uint32_t urb_fence_padding(uint64_t d) {
  const uint32_t in_line = static_cast<uint32_t>(d & 15u);
  return in_line > 12 ? 16u - in_line : 0u;
}

// --- 11.4

inline constexpr uint32_t kCurbeMaxUnits = 32;
inline constexpr uint32_t kCurbeFloatsPerUnit = 16;
inline constexpr uint32_t kFixedClipPlanes = 6;
inline constexpr uint32_t kMaxUserClipPlanes = 8;

struct CurbeRequest {
  uint32_t wm_floats = 0;
  bool user_clip = false;
  uint32_t user_planes = 0;   // 0..8, only with user_clip
  uint32_t vs_floats = 0;
};
struct CurbeLayout {
  uint32_t wm_start = 0, wm_units = 0;
  uint32_t clip_start = 0, clip_units = 0;
  uint32_t vs_start = 0, vs_units = 0;
  uint32_t total_units = 0;   // csize
  // The unit-state fields: read offset = start * 2, read length = units * 2 (256-bit units).
  uint32_t read_offset(uint32_t start) const { return start * 2; }
  uint32_t read_length(uint32_t units) const { return units * 2; }
};
// BadArgument: more than 8 user planes, or user planes without user clipping. NoSpace: more than 32 units.
[[nodiscard]] MemStatus layout_curbe(const CurbeRequest& request, CurbeLayout* out);

// The six fixed planes (bit patterns of the floats (0,0,-1,1), (0,0,1,1), (0,-1,0,1), (0,1,0,1), (-1,0,0,1), (1,0,0,1)).
extern const uint32_t kFixedClipPlaneBits[kFixedClipPlanes][4];

// Fills the buffer: WM constants, the fixed and user planes, VS constants, zero padding to the unit size. `out` holds total_units * 16
// floats (as their bit patterns). BadArgument when a source is larger than its layout part or `out` has the wrong size.
[[nodiscard]] MemStatus fill_curbe(const CurbeLayout& layout, ArrayView<const uint32_t> wm, ArrayView<const uint32_t> user_planes,
                                   ArrayView<const uint32_t> vs, ArrayView<uint32_t> out);

// CONSTANT_BUFFER: valid with length = units - 1 and the 64-byte aligned GGTT address, or (address 0 with `valid` false) all fields 0.
[[nodiscard]] MemStatus emit_constant_buffer(GenIndex gen, bool valid, uint32_t address, uint32_t units, IntelMemCommandWriter& w);
// The 965G/965GM workaround after CONSTANT_BUFFER when the pixel kernel reads the source depth: 3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP 0.
// Writes nothing on other chips or when the kernel does not read depth.
[[nodiscard]] MemStatus emit_curbe_depth_workaround(Group group, bool kernel_reads_depth, IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen4
