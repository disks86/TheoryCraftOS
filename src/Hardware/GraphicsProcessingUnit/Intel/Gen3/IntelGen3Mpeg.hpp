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

// MPEG-2 motion compensation on the 945 class (docs/Hardware/Intel/Gen3.MpegMC.md, items H1 to H3): the surface and correction buffer
// layout (3, 6), the one-time state with its sampler, program and constant blocks (4.1), the per-picture static and map blocks (4.2),
// the MPEG destination buffer variables (5.1), SET_ORIGIN, MACROBLOCK_IPICTURE and MACROBLOCK (5.2, 5.3) with the client's rules, and the
// sequence of one call (4.3). Slice-level decoding (decode mode 1, SLICE, QM_PALETTE_LOAD) has no client and no described input format:
// it is not offered (7).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

inline constexpr uint32_t kMpegMaxWidth = 720, kMpegMaxHeight = 576;   // 1: what the X server offers
inline constexpr uint64_t kMpegCorrectionBufferBytes = 512 * 1024;     // 3: 128 pages
inline constexpr uint32_t kMpegBlockBytes = 128;                       // one 8 x 8 block of signed 16-bit values

// 3: Y plane (height rows), then U and V (height / 2 rows each), contiguous and linear; pitches rounded up to 1024 bytes.
struct MpegSurfaceLayout {
  uint32_t width = 0, height = 0;
  uint32_t luma_pitch = 0, chroma_pitch = 0;
  uint64_t u_offset = 0, v_offset = 0, bytes = 0;
};
// The layout of a width x height 4:2:0 surface: Unsupported off the 945 class (1), BadArgument for sizes that are not whole macroblocks
// or exceed 720 x 576.
[[nodiscard]] Status mpeg_surface_layout(const Chip& chip, uint32_t width, uint32_t height, MpegSurfaceLayout* out);
// 6: 128 bytes per set bit of the 6-bit coded block pattern.
uint32_t mpeg_correction_bytes(uint8_t coded_block_pattern);

struct MpegSurface {
  uint64_t address = 0;   // GGTT address of the Y plane; below 512 MiB (map state MS2 28:2), dword aligned
};

enum class MpegPictureType : uint8_t { I = 1, P = 2, B = 3 };
enum class MpegStructure : uint8_t { Frame, TopField, BottomField };

// One macroblock as the XvMC interface passes it (5.3).
struct MpegMacroblock {
  uint8_t x = 0, y = 0;            // macroblock position (in field macroblocks for field pictures)
  bool intra = false;
  bool forward = false, backward = false;
  uint8_t coded_block_pattern = 0; // bit 5 the first luma block down to bit 0 Cr; intra macroblocks carry all six blocks
  uint8_t motion_type = 2;         // frame_motion_type (frame pictures) or field_motion_type (field pictures): 1, 2, 3
  uint8_t field_select = 0;        // motion_vertical_field_select, bits 3:0 (first forward, first backward, second forward, second backward)
  bool dct_field = false;
  // [vector r][0 forward, 1 backward][0 horizontal, 1 vertical], half samples as in the bitstream (frame units for the vertical
  // component of a field vector in a frame picture: halved here, 5.3).
  int16_t mv[2][2][2] = {};
  ArrayView<const int16_t> blocks;  // 64 values per coded block, in pattern order
};

// The memory the one-time and per-picture blocks live in (4.1, 4.2): kMpegStateDwords dwords that the CPU writes and the engine reads.
inline constexpr uint32_t kMpegSamplerBlockDwords = 8, kMpegProgramBlockDwords = 67, kMpegConstantBlockDwords = 6;
inline constexpr uint32_t kMpegStaticBlockDwords = 17, kMpegMapBlockDwords = 24;
inline constexpr uint32_t kMpegStateDwords =
    kMpegSamplerBlockDwords + kMpegProgramBlockDwords + kMpegConstantBlockDwords + kMpegStaticBlockDwords + kMpegMapBlockDwords;

struct MpegPicture {
  MpegPictureType type = MpegPictureType::I;
  MpegStructure structure = MpegStructure::Frame;
  uint32_t width = 0, height = 0;       // the frame's size
  MpegSurface target, past, future;     // past: P and B pictures; future: B pictures
  uint64_t correction_address = 0;      // GGTT address of the correction buffer
  ArrayView<uint8_t> correction;        // its CPU view, at least the call's correction bytes and at most 512 KiB used
  uint64_t state_address = 0;           // GGTT (gtt true) or physical address of the state memory, dword aligned, below 4 GiB
  ArrayView<uint32_t> state;            // its CPU view, kMpegStateDwords dwords
  bool gtt = true;                      // load indirect memory select (4.1 step 2)
};

// The one-time sampler, program and constant blocks of 4.1, written to `state` (offsets 0, 8 and 75).
[[nodiscard]] Status mpeg_fixed_blocks(ArrayView<uint32_t> state);

// MPEG destination buffer variables (5.1, 0x7d870001): motion compensation mode, abort on error 1, 16-bit correction data, top field
// first 1 (what the client writes in practice: 0 is unobserved, 7), 1:1 subsampling, the width in macroblocks and the picture type.
[[nodiscard]] Status emit_mpeg_destination_variables(intel_mem::IntelMemCommandWriter& w, uint32_t width_mbs, MpegPictureType type);
// SET_ORIGIN (5.2).
[[nodiscard]] Status emit_mpeg_set_origin(intel_mem::IntelMemCommandWriter& w, uint32_t x, uint32_t y);
// One macroblock command (5.2, 5.3) with the client's rules: coded block pattern 0 forces the frame DCT type; the header length and the
// vector order of 5.3 for the picture structure and motion type; vertical components halved (arithmetic shift) for field prediction and
// dual prime in frame pictures. BadArgument for a non-intra macroblock without a direction, a direction its picture type does not have,
// dual prime outside P pictures, a motion type outside 1 to 3, a pattern or field select wider than its field.
[[nodiscard]] Status emit_mpeg_macroblock(intel_mem::IntelMemCommandWriter& w, const MpegPicture& picture, const MpegMacroblock& mb);

// One call (4.3): checks everything, copies the correction blocks into the correction buffer in macroblock order, fills the state
// memory (4.1 and 4.2), and emits the one-time state, the per-picture load indirect, SET_ORIGIN at the first macroblock and the
// macroblock commands. The macroblocks must follow each other in raster order from the first (the engine steps from the origin, 7),
// inside the picture (a position past it can lock the engine up, 4.3). The caller submits the batch (step 6). Nothing is written to the
// batch or to memory on failure.
[[nodiscard]] Status emit_mpeg_picture(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const MpegPicture& picture,
                                       ArrayView<const MpegMacroblock> macroblocks);

}  // namespace hardware::intel_gen3
