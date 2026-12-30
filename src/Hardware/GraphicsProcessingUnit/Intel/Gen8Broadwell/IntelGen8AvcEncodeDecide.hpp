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

// The CPU's half of AVC encode on Gen8 (docs/Hardware/Intel/Gen8Broadwell.md 13.4): what the VME media kernels do on the render
// engine in intel-vaapi-driver (the kernels ship as driver binaries, so this unit makes the same decisions on the CPU), giving the
// PAK its per-macroblock records.
//
//  - gen8_avc_decide_intra: the best Intra16x16 luma mode (vertical, horizontal, DC, plane) and chroma mode (DC, horizontal,
//    vertical, plane) of a macroblock, predicted from the source picture's neighbouring samples with H.264's 8.3.3 and 8.3.4
//    formulas, by the sum of absolute differences; only the modes whose neighbours exist (left, top, top-left).
//  - gen8_avc_decide_picture: every macroblock of an I picture intra; of a P picture the 16x16 vector into the reference picture
//    (MotionEstimator's search: whole-sample search around the neighbours' vectors, then half and quarter samples) against the intra
//    decision, by SAD plus lambda (from the QP) times the bits of the vector and of the mode.
//  - gen8_avc_pak_from_decision: the decision as an MFC_AVC_PAK_OBJECT record (13.4's table: the VME record's macroblock type in
//    DW3, the intra modes or reference indices in DW7 to DW9) and, for an inter macroblock, its vectors written in the VME layout
//    (one L0 and one L1 vector per 4x4 block) and expanded for the PAK (gen8_avc_pak_expand_mvs).
//
// The VME record's fields that the document leaves open (13.4 says only "from the VME record") are taken as intel-vaapi-driver's
// kernels write them; each is listed in the status file as an open gap: DW3 bits 1:0 the inter partition, 5:4 the intra mode
// (0 Intra16x16), 12:8 the H.264 macroblock type (I slices' numbering for intra macroblocks, 1 + the Intra16x16 mode; B slices'
// numbering for inter ones, B_L0_16x16 = 1), DW7 and DW8 the sixteen 4-bit luma modes, DW9 bits 1:0 the chroma mode with the
// neighbour availability above it (left 0x60, top 0x10, top-right 0x08, top-left 0x04), DW8 and DW9 of an inter macroblock the
// reference index of each 8x8 block per list.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxPak.hpp"
#include "Hardware/VideoCodec/Software/MotionEstimator.hpp"

namespace hardware::intel_gen8 {

// An 8-bit 4:2:0 picture of whole macroblocks: Y rows of `y_pitch` bytes, U and V rows of `c_pitch`.
struct Gen8AvcEncPlanes {
  ConstByteView y, u, v;
  uint32_t width_mbs = 0, height_mbs = 0;
  uint32_t y_pitch = 0, c_pitch = 0;
};
// The planes hold the picture they describe (sizes, pitches and lengths agree).
[[nodiscard]] bool gen8_avc_planes_ok(const Gen8AvcEncPlanes& planes);

enum class Gen8AvcIntra16Mode : uint8_t { Vertical = 0, Horizontal = 1, Dc = 2, Plane = 3 };      // Intra16x16PredMode
enum class Gen8AvcChromaMode : uint8_t { Dc = 0, Horizontal = 1, Vertical = 2, Plane = 3 };       // intra_chroma_pred_mode

// The neighbours of a macroblock that intra prediction may use (one slice per picture: every macroblock of the picture before it),
// in the VME's flag bits.
inline constexpr uint8_t kGen8AvcNeighbourLeft = 0x60, kGen8AvcNeighbourTop = 0x10, kGen8AvcNeighbourTopRight = 0x08,
                         kGen8AvcNeighbourTopLeft = 0x04;
[[nodiscard]] uint8_t gen8_avc_neighbours(uint32_t column, uint32_t row, uint32_t width_mbs);

struct Gen8AvcMbDecision {
  bool intra = true;
  Gen8AvcIntra16Mode luma = Gen8AvcIntra16Mode::Dc;
  Gen8AvcChromaMode chroma = Gen8AvcChromaMode::Dc;
  uint8_t neighbours = 0;
  MotionVector mv;                   // inter: list 0, quarter samples
  uint32_t intra_sad = 0;            // luma SAD of the chosen Intra16x16 mode
  uint32_t inter_sad = 0;            // luma SAD of the vector (P pictures)
};

// The intra decision of macroblock (column, row). False if the planes do not hold the picture or the macroblock is outside it.
[[nodiscard]] bool gen8_avc_decide_intra(const Gen8AvcEncPlanes& source, uint32_t column, uint32_t row, Gen8AvcMbDecision* out);

// The lambda of the SAD costs for `qp` (0 to 51): sqrt(0.85 x 2^((qp - 12) / 3)), at least 1.
[[nodiscard]] uint32_t gen8_avc_lambda(uint32_t qp);

// The decisions of a picture, one per macroblock in raster order. `reference` null: an I picture (all intra); else a P picture
// predicted from `reference` (the same size). `motion` is scratch of at least one entry per macroblock. BadArgument for planes that
// do not hold the picture, sizes that differ, too little room, or a QP above 51.
[[nodiscard]] MemStatus gen8_avc_decide_picture(const Gen8AvcEncPlanes& source, const Gen8AvcEncPlanes* reference, uint32_t qp,
                                                ArrayView<MotionBlockResult> motion, ArrayView<Gen8AvcMbDecision> out);

// The PAK record of a decision for macroblock (column, row) at `qp`; an inter macroblock's vectors go into `mv_block` (32 dwords, at
// `mv_offset` bytes in the motion vector object). False for a position or QP the PAK object cannot hold or a block shorter than 32.
inline constexpr uint32_t kGen8AvcVmeMbTypeShift = 8;
inline constexpr uint32_t kGen8AvcMvBlockDwords = 32;
[[nodiscard]] bool gen8_avc_pak_from_decision(const Gen8AvcMbDecision& decision, uint32_t column, uint32_t row, uint32_t qp,
                                              uint32_t mv_offset, ArrayView<uint32_t> mv_block, Gen8AvcPakMacroblock* out);

}  // namespace hardware::intel_gen8
