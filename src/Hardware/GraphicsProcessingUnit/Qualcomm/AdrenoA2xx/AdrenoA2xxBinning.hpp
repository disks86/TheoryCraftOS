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

// A20x hardware binning (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "A20x hardware binning", 16; M1). A20x has no visibility-stream hardware: a
// binning pass runs each draw's vertex shader in its binning variant (AdrenoA2xxCompiler: compile_tgsi_binning), which writes one byte per vertex
// and pipe through memory export; the tile draws then use CP_DRAW_INDX_BIN, which skips primitives whose vertices all lie outside the tile.
//
//   pipes           each pipe covers up to 6 x 6 tiles, laid out row-major over the tile grid; binning is used when the frame has more than 2 tiles
//                   and at most 8 pipes. A tile's code is ((row % 6 + 1) << 3) | (column % 6 + 1) (VGT_CURRENT_BIN_ID ROW [5:3], COLUMN [2:0]).
//   constants       per pipe: the memory-export stream constant at absolute C3 + i (header 0x0c), and the window-to-bin mapping at VS C67 + 2i
//                   (header 0x18c): (off_x, off_y, 0.5, 0), (mul_x, mul_y, 0, 0), mul = 1 / (bin size x 8), off = -pipe origin / 8 + 0.125 - mul x
//                   area origin, both x 256/255. Per draw VS C64 = (vertices of the frame's earlier binned draws, 0, 0, 0) (header 0x180).
//   binning pass    VGT_VERTEX_REUSE_BLOCK_CNTL = 0, the binning IB, then 2. Per draw the binning IB holds the binning program (SQ_PROGRAM_CNTL with
//                   position-only export and GEN_INDEX_VTX), the VS constants, C65/C66, RB_BLEND_CONTROL and RB_COLOR_MASK, PA_SU_SC_MODE_CNTL =
//                   FACE_KILL_ENABLE, C64, the vertex stream and the draw (CP_DRAW_INDX: the A20x initiator carries no visibility bit).
//   tiles           per tile VGT_CURRENT_BIN_ID_MIN = _MAX = the tile code and CP_SET_BIN_BASE_OFFSET (CP_SET_DRAW_INIT_FLAGS) = the pipe's stream.
//   draws           CP_DRAW_INDX_BIN [0, initiator | bits 14 and 15, the draw's vertex offset in the stream, count] after the DMA workaround the
//                   document asks for before draws that read bin data; point draws never read bin data.
//   rewrite         a frame that turns out not to bin rewrites each CP_DRAW_INDX_BIN in place, as Mesa does: [NOP header with one payload dword, 0,
//                   CP_DRAW_INDX header, 0, initiator without bits 14 and 15, (index address, index size)], the same length.
//
// The byte the export writes, and how the A2xx encodes the stream constant's Y and Z, are not decoded by any source (the document's Open gaps): the
// constants are Mesa's, which the document says to copy. Only automatically indexed draws of at most 32766 vertices are binned: for an indexed
// draw no source says whether R2.x holds the fetched index or the vertex's ordinal, and a split draw would need one stream offset per chunk; the
// device draws those with plain CP_DRAW_INDX in a binned frame, which the document allows (as for points).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a2xx {

inline constexpr uint32_t kBinPipeTiles = 6;              // tiles across and down one pipe
inline constexpr uint32_t kBinMaxPipes = 8;
inline constexpr uint32_t kBinMinTiles = 3;               // binning only for more than 2 tiles
inline constexpr uint32_t kBinStreamAlignBytes = 0x10000; // a stream's size: the vertex count aligned to 64 Ki (one byte per vertex)
inline constexpr uint32_t kBinStreamMaxBytes = 0x800000;  // W [22:0] of the stream constant
inline constexpr uint32_t kBinReuseBinning = 0, kBinReuseNormal = 2;   // VGT_VERTEX_REUSE_BLOCK_CNTL during and after the binning pass (16)
inline constexpr uint32_t kBinStreamConstantHeader = 0x0C;    // absolute C3
inline constexpr uint32_t kBinPipeConstantHeader = 0x18C;     // VS C67
inline constexpr uint32_t kBinVertexOffsetHeader = 0x180;     // VS C64
inline constexpr uint32_t kBinStreamY = 0, kBinStreamZ = 0x4B00D000u, kBinStreamW = 0x4B000000u, kBinStreamX = 0x40000000u;

struct PipePlan {
  uint32_t columns = 0, rows = 0;   // pipes across (ceil(nx / 6)) and down (ceil(ny / 6))
  uint32_t pipes() const { return columns * rows; }
};
// The pipes of a bin plan; false (out left empty) when the frame does not bin: at most 2 tiles, or more than 8 pipes.
[[nodiscard]] bool plan_pipes(const BinPlan& plan, PipePlan& out);
// The pipe of a tile: (row / 6) x columns + column / 6.
uint32_t tile_pipe(const PipePlan& pipes, const Tile& tile);
// The tile's code in its pipe for VGT_CURRENT_BIN_ID_MIN/MAX.
uint32_t tile_bin_code(const Tile& tile);
// The bytes of one pipe's stream for `vertices` (aligned to 64 Ki); 0 for no vertex or more than the stream constant holds.
uint32_t bin_stream_bytes(uint32_t vertices);
// Pipe i's stream constant [(address >> 2) | 0x40000000, 0, 0x4b00d000, 0x4b000000 | size] (X [29:0] in dwords, W [22:0]); false for an address
// that is not dword aligned or a size outside 1 .. 0x7fffff.
[[nodiscard]] bool bin_stream_constant(uint32_t address, uint32_t size, uint32_t (&out)[4]);
// Pipe `pipe`'s window-to-bin mapping as float bits: (off_x, off_y, 0.5, 0), (mul_x, mul_y, 0, 0); false for a pipe outside the plan.
[[nodiscard]] bool bin_pipe_constants(const BinPlan& plan, const PipePlan& pipes, uint32_t pipe, uint32_t (&out)[8]);

// --- The binning pass ---
// The stream constants of every pipe (`addresses`, one per pipe, each stream `stream_bytes` long) and the pipes' mappings.
void emit_bin_frame_constants(StreamWriter& out, const BinPlan& plan, const PipePlan& pipes, ArrayView<const uint32_t> addresses, uint32_t stream_bytes);
// VS C64 = (vertices, 0, 0, 0).
void emit_bin_vertex_offset(StreamWriter& out, uint32_t vertices);
// SQ_PROGRAM_CNTL of the binning program: VS_REGS, PS_REGS = 0x80 (no pixel program), both resources, export count 0, VS_EXPORT_MODE position only,
// PS_EXPORT_MODE 2, GEN_INDEX_VTX (set for programs without a pixel shader).
uint32_t bin_program_cntl(uint32_t vs_regs_field);
uint32_t bin_mode_control();   // PA_SU_SC_MODE_CNTL = FACE_KILL_ENABLE
// VGT_VERTEX_REUSE_BLOCK_CNTL = 0, the binning IB, VGT_VERTEX_REUSE_BLOCK_CNTL = 2.
void emit_bin_pass(StreamWriter& out, uint32_t ib_address, uint32_t ib_dwords);
// Per tile: VGT_CURRENT_BIN_ID_MIN = _MAX = the tile's code, CP_SET_BIN_BASE_OFFSET = the stream of its pipe.
void emit_bin_tile(StreamWriter& out, const Tile& tile, uint32_t stream_address);

// --- Draws that read bin data ---
// Whether `draw` is binned: A20x, AUTO_INDEX, not a point list, at most 32766 vertices (no split).
bool draw_bins(const ChipInfo& chip, const DrawCall& draw);
// VGT_INDX_OFFSET = first, TC_CNTL_STATUS = L2_INVALIDATE, the DMA workaround, CP_DRAW_INDX_BIN with `bin_vertex_offset`, CP_WAIT_FOR_IDLE. Returns
// the dword (counted from the writer's start) where the CP_DRAW_INDX_BIN header lies; refused (BadArgument) when draw_bins() is false.
uint32_t emit_bin_draw(StreamWriter& out, const ChipInfo& chip, const DrawCall& draw, uint32_t bin_vertex_offset);
// Rewrites the CP_DRAW_INDX_BIN at `at` of `ib` into a NOP and a CP_DRAW_INDX of the same length; false, with nothing changed, when no
// CP_DRAW_INDX_BIN of 4 or 6 payload dwords lies there.
[[nodiscard]] bool rewrite_bin_draw(ArrayView<uint32_t> ib, uint64_t at);

}  // namespace hardware::adreno_a2xx
