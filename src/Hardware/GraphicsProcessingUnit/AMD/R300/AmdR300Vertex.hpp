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

// Vertex input, draws and the RS block of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 11.2-11.4 and 11.9): the programmable
// stream elements (VAP_PROG_STREAM_CNTL and _EXT), the TCL bypass slots and byte swapping, 3D_LOAD_VBPNTR with its relocations, the
// draw packets (arrays, index buffer with the odd 16-bit start, inline indices, immediate vertices, the R500 index bias and long
// array draws), and the RS routing of colours and texture coordinates into fragment-shader temporaries in the R300/R400 and R500
// encodings, with the VAP output format that feeds it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300State.hpp"

namespace hardware::amd_r300 {

namespace vertex_reg {
inline constexpr uint32_t kVapVfCntl = 0x2084, kVapAltNumVertices = 0x2088, kVapIndexOffset = 0x208C, kVapOutputVtxFmt0 = 0x2090;
inline constexpr uint32_t kVapOutputVtxFmt1 = 0x2094, kVapVtxSize = 0x20B4, kVapCntlStatus = 0x2140, kVapProgStreamCntl0 = 0x2150;
inline constexpr uint32_t kVapVsmVtxAssm = 0x2184, kVapProgStreamCntlExt0 = 0x21E0, kVapPortIndex = 0x2040;
inline constexpr uint32_t kR500RsIp0 = 0x4074, kRsCount = 0x4300, kRsInstCount = 0x4304, kR300RsIp0 = 0x4310, kR500RsInst0 = 0x4320;
inline constexpr uint32_t kR300RsInst0 = 0x4330;
}  // namespace vertex_reg

enum class VertexStatus : uint8_t {
  Ok,
  BadElements,    // no element, more than 16, a type the chip lacks, a field outside its width
  BadArrays,      // no array, more than 16, a size or stride above 255 dwords, an address that does not fit
  BadDraw,        // a count of 0, too many vertices for the packet, a primitive outside the table
  OddStart,       // 16-bit indices starting at an odd position for a primitive other than a triangle list: the caller rebuilds the
                  // index buffer (11.4)
  BadRouting,     // too many colours or coordinate sets, a temporary or selector outside its field
  NoMemory,       // the command writer failed
};
const char* vertex_status_name(VertexStatus status);

// ---------------------------------------------------------------------------------------------------------------------------- 11.2
enum class VertexType : uint8_t {
  Float1 = 0, Float2 = 1, Float3 = 2, Float4 = 3, Byte4 = 4, D3dColor = 5, Short2 = 6, Short4 = 7, Vector3Ttt = 8, Vector3Eet = 9,
  Float8 = 10, Half2 = 11, Half4 = 12,
};
// Dwords of one element of the type (1, 2, 3, 4 for floats; 8 for Float8; 2 for Short4 and Half4; else 1).
uint32_t vertex_type_dwords(VertexType type);

// Selector of one destination component (11.2 EXT entries).
enum class VertexSelect : uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5 };
struct VertexElement {
  VertexType type = VertexType::Float4;
  uint32_t skip_dwords = 0;          // bits 7:4
  uint32_t destination = 0;          // input vector, bits 12:8 (the bypass slots of 11.2 without a vertex program)
  bool is_signed = false, normalize = false;
  VertexSelect select[4] = {VertexSelect::X, VertexSelect::Y, VertexSelect::Z, VertexSelect::W};
  uint32_t write_mask = 0xF;         // X, Y, Z, W
};
// The element's default selectors: the components the type supplies, then (0, 0, 0, 1) for the rest (11.2 rules).
void default_selects(VertexElement* element);

struct VertexStreamRegisters {
  uint32_t cntl[8] = {}, ext[8] = {};
  uint32_t register_count = 0;       // registers of each bank in use: (elements + 1) / 2
  uint32_t vertex_dwords = 0;        // VAP_VTX_SIZE for immediate vertices
};
[[nodiscard]] VertexStatus encode_vertex_elements(const AmdR300Chip& chip, ArrayView<const VertexElement> elements,
                                                  VertexStreamRegisters* out);
void append_vertex_elements(AmdR300CommandWriter& writer, const VertexStreamRegisters& regs);

// The fixed element destinations without a vertex program (VAP_TCL_BYPASS, 11.2).
namespace bypass_slot {
inline constexpr uint32_t kPosition = 0, kColor0 = 2, kColor1 = 3, kBackColor0 = 4, kBackColor1 = 5, kTexcoord0 = 6, kPointSize = 15;
}
// VAP_CNTL_STATUS: bit 8 TCL bypass, bits 1:0 vertex byte swap (0 none, 1 16-bit, 2 32-bit, 3 half-dword).
uint32_t vap_cntl_status(bool tcl_bypass, uint32_t swap);

// ---------------------------------------------------------------------------------------------------------------------------- 11.3
struct VertexArray {
  BufferRef buffer;                  // the first element of the array (offset or GPU address); dword aligned
  uint32_t size_dwords = 1;          // one element, 1-255
  uint32_t stride_dwords = 0;        // 0 repeats the element (constant and instanced attributes), up to 255
};
// 3D_LOAD_VBPNTR for 1-16 arrays (force prefetch for non-indexed draws), then one relocation per relocated array, in array order.
[[nodiscard]] VertexStatus append_vertex_arrays(AmdR300CommandWriter& writer, ArrayView<const VertexArray> arrays, bool indexed);
// The packet's parameter count: (n x 3 + 1) / 2 + 1.
constexpr uint32_t vbpntr_parameter_count(uint32_t arrays) { return (arrays * 3 + 1) / 2 + 1; }

// ---------------------------------------------------------------------------------------------------------------------------- 11.4
// What every draw writes first: GA_COLOR_CONTROL (with the provoking vertex of the primitive), VAP_VF_MAX_VTX_INDX = the highest
// index used, VAP_VF_MIN_VTX_INDX = 0.
struct DrawSetup {
  Primitive primitive = Primitive::Triangles;
  uint32_t color_control = 0;        // from color_control_for(rasterizer, primitive)
  uint32_t max_index = 0;            // 24 bits
  int32_t index_bias = 0;            // R500 only (VAP_INDEX_OFFSET); older chips fold it into the array offsets
};
// The VAP_VF_CNTL word: primitive, walk, 32-bit index flag, count in 31:16; `alt_count` sets bit 14 (R500).
uint32_t vf_cntl(Primitive primitive, uint32_t walk, bool index32, uint32_t count, bool alt_count = false);
inline constexpr uint32_t kWalkIndices = 1, kWalkVertexList = 2, kWalkEmbedded = 3;

// Arrays: 3D_DRAW_VBUF_2. More than 65535 vertices only on R500 (VAP_ALT_NUM_VERTICES, at most 2^24 - 1).
[[nodiscard]] VertexStatus append_draw_arrays(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                              uint32_t count);
struct IndexBuffer {
  BufferRef buffer;                  // the buffer (its start: offset 0 or GPU address)
  uint64_t byte_offset = 0;          // the first index used
  bool index32 = false;
};
// 3D_DRAW_INDX_2 + INDX_BUFFER (+ its relocation). 16-bit indices starting at an odd position: a triangle list sends its first
// triangle inline (`first_three` are its indices as the buffer holds them) and the rest from 3 indices later; other primitives
// return OddStart.
[[nodiscard]] VertexStatus append_draw_indexed(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                               const IndexBuffer& indices, uint32_t count,
                                               ArrayView<const uint16_t> first_three = ArrayView<const uint16_t>());
// 3D_DRAW_INDX_2 with the indices in the packet (32-bit one per word, 16-bit two per word, first in the low half).
[[nodiscard]] VertexStatus append_draw_inline_indices32(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                                        ArrayView<const uint32_t> indices);
[[nodiscard]] VertexStatus append_draw_inline_indices16(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                                        ArrayView<const uint16_t> indices);
// VAP_VTX_SIZE then 3D_DRAW_IMMD_2 with `vertex_count` vertices of `vertex_dwords` each.
[[nodiscard]] VertexStatus append_draw_immediate(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                                 uint32_t vertex_dwords, ArrayView<const uint32_t> vertices);

// ---------------------------------------------------------------------------------------------------------------------------- 11.9
// Colour formats of the RS interpolators: 0 RGBA, 1 RGB0, 2 RGB1, 4 000A, 5 0000, 6 0001, 8 111A, 9 1110, 10 1111.
enum class RsColorFormat : uint8_t {
  Rgba = 0, Rgb0 = 1, Rgb1 = 2, Zero00A = 4, Zero000 = 5, Zero001 = 6, One11A = 8, One110 = 9, One111 = 10,
};
// Selector of one texture component: C0-C3 from the interpolated set, or the constants 0.0 and 1.0.
enum class RsSelect : uint8_t { C0 = 0, C1 = 1, C2 = 2, C3 = 3, Zero = 4, One = 5 };
inline constexpr int32_t kRsUnrouted = -1;

struct RsColor {
  uint32_t vap_color = 0;            // the VAP colour (0-3) interpolated
  RsColorFormat format = RsColorFormat::Rgba;
  int32_t temporary = kRsUnrouted;   // fragment-shader temporary, or not written
  bool back_face = false;            // R500: write the back-face colour (write mode 3)
};
struct RsTexcoord {
  RsSelect select[4] = {RsSelect::C0, RsSelect::C1, RsSelect::C2, RsSelect::C3};
  int32_t temporary = kRsUnrouted;
};
struct RsRouting {
  uint32_t color_count = 0;          // 0 to 4 (at most two colours plus their back colours); 0 gets the dummy colour
  RsColor colors[4];
  uint32_t texcoord_count = 0;       // 0 to 8 coordinate sets, each four components interpolated
  RsTexcoord texcoords[8];
  bool point_size = false;           // the VAP outputs a point size (VAP_OUTPUT_VTX_FMT_0 bit 16)
};
// Fog in the (f, 0, 0, 1) form and point-sprite coordinates (S, T, 0, 1) of 11.9.
RsTexcoord rs_fog_texcoord(int32_t temporary);
RsTexcoord rs_point_sprite_texcoord(int32_t temporary);

struct RsRegisters {
  uint32_t ip[16] = {};
  uint32_t inst[16] = {};
  uint32_t count = 0, inst_count = 0;
  uint32_t interpolators = 0;        // RS_IP / RS_INST registers in use
  uint32_t vsm_vtx_assm = 0, output_fmt0 = 0, output_fmt1 = 0;
  bool r500 = false;
};
// The RS block and the VAP output format for a routing (the dummy colour 0001 when no colour is routed: the chip locks up without
// one).
[[nodiscard]] VertexStatus encode_rs(const AmdR300Chip& chip, const RsRouting& routing, RsRegisters* out);
// VAP_VSM_VTX_ASSM, VAP_OUTPUT_VTX_FMT_0/1, RS_COUNT, RS_INST_COUNT, the interpolators and the instructions.
void append_rs(AmdR300CommandWriter& writer, const RsRegisters& regs);

}  // namespace hardware::amd_r300
