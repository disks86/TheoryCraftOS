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

// From a parsed H.264 stream to the parameters of the long-format AVC decode commands (IntelXeHpgVideoAvc.hpp, XeHPG.VideoProgramming.md
// section 3). The stream's syntax comes from the system's H.264 parser (H264StreamParser: the parameter sets, every slice header and where
// its data is) and its decoded picture buffer (h264::Dpb: order counts, reference marking, the reference lists of 8.2.4); this file turns
// that into AvcPictureParams, the 16 frame stores (AvcReference) and AvcSliceParams, which the K1b1 encoders check against H.264 again.
//
//  - avc_picture_from_stream: the SPS / PPS fields, the effective scaling lists (8.5.6 fall-back, in the bitstream's zig-zag order), the
//    picture's structure, reference flag, frame_num and order counts;
//  - avc_frame_stores: the DPB slots that hold reference fields become frame stores 0 to 15 in slot order (the current picture's own slot
//    too when it is the second field of a pair whose first field is a reference), with their surfaces, MV buffers, order counts and which
//    fields are used for reference;
//  - avc_slice_from_stream: the slice header fields, the slice NAL unit's place in the bitstream buffer, the first macroblock's bit
//    position as the engine counts it (emulation prevention bytes included, byte-aligned for CABAC), the reference lists as frame stores
//    and parities, and the explicit weights.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Hardware/VideoCodec/Software/H264Parser.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr int8_t kAvcNoFrameStore = -1;

// Which frame store (0 to 15) each DPB slot was given for the current picture; kAvcNoFrameStore for a slot that is not a reference.
struct AvcFrameStoreMap {
  int8_t store[h264::kMaxPictures];
};

// The memory of one DPB slot as the engine sees it (0: the slot has none yet).
struct AvcSlotMemory {
  uint64_t surface = 0;
  uint64_t mv_buffer = 0;
};

// The picture parameters of the picture `first` (its first slice) starts. `structure` and the order counts are the DPB's for the current
// picture (Dpb::structure(): 1 top field, 2 bottom field, 3 frame; Dpb::top_poc() / bottom_poc()). Unsupported for a stream MFX does not
// decode (4:2:2 or 4:4:4, more than one slice group, lossless qpprime_y_zero_transform_bypass); BadArgument for values outside H.264.
[[nodiscard]] XeHpgStatus avc_picture_from_stream(const h264::ParameterSets& sets, const h264::Sps& sps, const h264::Pps& pps,
                                                  const h264::SliceHeader& first, int structure, int top_poc, int bottom_poc,
                                                  AvcPictureParams* out);

// The frame stores for the current picture `current` from the DPB's slots (`slots[i]` is the PictureInfo of slot i, its `slot` field i)
// and their memory (`memory[i]`). `second_field`: the current picture is the second field of a frame (Dpb::second_field()). NoSpace when
// more than 16 slots hold references; BadArgument when a reference slot has no memory.
[[nodiscard]] XeHpgStatus avc_frame_stores(ArrayView<const h264::PictureInfo* const> slots, const h264::PictureInfo& current,
                                           bool second_field, ArrayView<const AvcSlotMemory> memory,
                                           ArrayView<AvcReference> frame_stores, AvcFrameStoreMap* map);

// The slice parameters of `slice` (one of the current picture's) after Dpb::build_ref_lists(slice.header). `nal_base` is where the
// access unit `slice` was parsed from starts in the bitstream buffer. BadArgument for a reference list entry the DPB left without a
// picture or whose slot has no frame store, a slice outside 32-bit offsets, or header values outside H.264.
[[nodiscard]] XeHpgStatus avc_slice_from_stream(const h264::Pps& pps, const H264Slice& slice, const h264::Dpb& dpb,
                                                const AvcFrameStoreMap& map, uint64_t nal_base, AvcSliceParams* out);

}  // namespace hardware::intel_xehpg
