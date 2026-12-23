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

// The fragment shader thread payload (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.5, 11.12.6 and 11.12.9; checklist item H2): the layout
// of Gen6 to Gen12.5 (per 16-channel half), of Xe2 and later (64-byte registers, the subspan data in the header register) and of Gen4 and
// Gen5 (the depth registers chosen by the generated IZ table), the fields of the subspan register, where an input's setup data lies, and the
// EU code for pixel positions and attribute interpolation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayloadTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

// The barycentric modes, in payload order (bit i of FragmentPayloadRequest::barycentric_modes).
enum class Barycentric : uint8_t { PerspectivePixel, PerspectiveCentroid, PerspectiveSample, LinearPixel, LinearCentroid, LinearSample };
inline constexpr uint32_t kBarycentricModes = 6;

struct FragmentPayloadRequest {
  uint8_t simd = 16;                 // 8, 16 or 32 (16 or 32 from Xe2)
  uint8_t barycentric_modes = 0;     // bit per Barycentric mode
  bool source_depth = false;
  bool source_w = false;
  bool sample_positions = false;     // the position XY offsets ("sample position offsets")
  bool input_coverage = false;       // Gen7 and later
  bool depth_w_coefficients = false; // Gen9 and later: the per-polygon blocks
  bool perspective_planes = false;
  bool linear_planes = false;
  bool sample_offsets = false;       // Gen9 and later
  uint8_t polygons = 1;              // multi-polygon dispatch: Gen12 and Gen12.5 (and Xe2 and later), 1 to 8
  uint32_t constant_registers = 0;
  uint32_t inputs = 0;               // interpolated vec4 inputs with setup data
};

// Registers in the generation's size. Index [h] is the 16-channel half (group from Xe2); [1] only for SIMD32. From Xe2 `subspans[h]` is the
// header register of the group, whose upper half holds the subspan data, and `sample_positions[1]` is absent (one SIMD32 register).
// `depth_w_coefficients` and `perspective_planes` are the same block from Xe2 (shared registers).
struct FragmentPayload {
  PayloadBlock header;
  PayloadBlock subspans[2];
  PayloadBlock barycentric[kBarycentricModes][2];
  PayloadBlock source_depth[2], source_w[2], sample_positions[2], input_coverage[2];
  PayloadBlock depth_w_coefficients, perspective_planes, linear_planes, sample_offsets;
  PayloadBlock constants, setup;
  uint16_t total = 0;
  constexpr bool operator==(const FragmentPayload&) const = default;
};
// Gen6 to Xe3P. Empty for a SIMD width the generation does not dispatch, an input coverage request on Gen6, per-polygon blocks or sample
// offsets before Gen9, several polygons before Gen12, several polygons with setup inputs before Xe2 (their layout is not in the
// document), or a payload larger than the thread's registers.
[[nodiscard]] Optional<FragmentPayload> fragment_payload(Generation g, const FragmentPayloadRequest& r);

// Where component `component` (0 to 3) of setup input `input` lies for polygon `polygon`: before Xe2 register 2 x input + component / 2 of
// the setup block, byte 16 x (component % 2), as four floats (delta 1, delta 2, unused, constant term); from Xe2 component k = 4 x input +
// component in 64-byte register (k / 5) x polygons + polygon, byte 12 x (k % 5), as three floats (constant term, delta 1, delta 2).
struct SetupLocation {
  uint16_t reg = 0;
  uint8_t byte = 0;
  constexpr bool operator==(const SetupLocation&) const = default;
};
[[nodiscard]] Optional<SetupLocation> fragment_setup_location(Generation g, const FragmentPayloadRequest& r, const FragmentPayload& p,
                                                              uint32_t input, uint32_t component, uint32_t polygon = 0);

// --- Subspan register fields ---------------------------------------------------------------------------------------------------------

enum class SubspanField : uint8_t {
  SampleIds,              // DW0 bits 15:0, 4 bits per subspan (Xe2: DW8)
  CoarsePixelSizeX,       // Gen11 and later before Xe2, coarse pixel shading: DW0 byte 0
  CoarsePixelSizeY,       // DW0 byte 1
  BackFacing,             // before Gen12: r0 DW0 bit 15; Gen12 and Gen12.5: DW1 bit 15; Xe2: DW9 bit 11
  RenderTargetArrayIndex, // Gen12 and Gen12.5: DW1 bits 26:16; Xe2: DW9 bits 10:0
  PixelMask,              // DW7 bits 15:0 (Xe2: DW15)
};
// The field in the subspan register of half `half` (the register `subspan_register`, or r0 for the pre-Gen12 back-facing bit).
[[nodiscard]] Optional<PayloadField> subspan_field(Generation g, SubspanField field, uint8_t subspan_register);
// The word of subspan `subspan`'s top-left X (Y is the next word): words 4, 6, 8, 10 of the subspan register (Xe2: words 20, 22, 24, 26,
// i.e. DW10 to DW13). Empty for a subspan above 3.
[[nodiscard]] Optional<uint32_t> subspan_x_word(Generation g, uint32_t subspan);

// The window position of the 8 channels of subspans 2 x pair and 2 x pair + 1 (pair 0 or 1) of a half: X into `x` and Y into `y` (GRF
// word destinations, type UW): ADD x, subspan.Xs<2;4,0>:UW, V(0, 1, 0, 1, 0, 1, 0, 1) and ADD y, subspan.Ys<2;4,0>:UW, V(0, 0, 1, 1, 0, 0,
// 1, 1). Gen4 to Gen12 (Gen12.5 and later use stride-2 copies whose immediates the document gives without their element layout: empty).
[[nodiscard]] Optional<InstructionSequence> pixel_position_code(const DeviceTraits& device, uint8_t subspan_register, uint32_t pair,
                                                                const Operand& x, const Operand& y);

// Interpolates one setup component for 8 channels (16 from Xe2) into `dst` (a GRF of type F): PLN dst, setup, b (G45 to Gen9, b1 in
// `bary_register`, b2 in the next), or from Gen11 MAD dst, constant, b1, delta1 and MAD dst, dst, b2, delta2. Empty on Gen4 (no PLN in the
// document) or when an instruction does not encode.
[[nodiscard]] Optional<InstructionSequence> interpolate_code(const DeviceTraits& device, const Operand& dst, const SetupLocation& setup,
                                                             uint16_t bary_register);
// A flat input: MOV dst, constant<0;1,0>:F (the constant term of the setup data).
[[nodiscard]] Optional<Instruction> flat_input_code(const DeviceTraits& device, const Operand& dst, const SetupLocation& setup);

// --- Gen4 and Gen5 (11.12.9) -----------------------------------------------------------------------------------------------------------

using payload_tables::IzEntry;
using payload_tables::IzMode;

struct Gen4DepthState {
  bool kill_or_alpha_test = false;   // the shader kills pixels or alpha test is on
  bool computed_depth = false;
  bool depth_write = false;
  bool depth_test = false;
  bool stencil_write = false;
  bool stencil_test = false;
};
uint8_t iz_index(const Gen4DepthState& s);
const IzEntry& iz_entry(uint8_t index);   // the index's low 6 bits

enum class LineAntialiasing : uint8_t { Off, Sometimes, Always };
struct Gen4FragmentRequest {
  Gen4DepthState depth;
  bool reads_source_depth = false;   // the shader reads the fragment's depth
  LineAntialiasing line_aa = LineAntialiasing::Off;
  bool statistics = false;
  uint32_t constant_registers = 0;
  uint32_t inputs = 0;
};
struct Gen4FragmentPayload {
  PayloadBlock header, subspans, source_depth, aa_dest_stencil, dest_depth, constants, setup;
  uint16_t total = 0;
  bool source_depth_to_rt = false;   // the render target write carries the interpolated depth
  bool runtime_aa_select = false;    // line antialiasing only sometimes on and no stencil in the register: r1.6 bit 26 says whether to send it
  constexpr bool operator==(const Gen4FragmentPayload&) const = default;
};
// Gen4, G45, Gen5. r0, r1 (the subspan register; the pixel mask in the low word of r1.7), [source depth: 2 registers], [antialias alpha /
// destination stencil: 1 register], [destination depth: 2 registers], constants, setup data (2 registers per vec4 input).
[[nodiscard]] Optional<Gen4FragmentPayload> gen4_fragment_payload(Generation g, const Gen4FragmentRequest& r);
// r1.6 bit 26: line antialiasing is on for this primitive.
inline constexpr PayloadField kGen4LineAaBit{1, 6, 26, 1};
// r1.6 bit 31: the primitive is back facing. Not in the document (section 19); from the reference compiler, Mesa `emit_frontfacing_interpolation`.
inline constexpr PayloadField kGen4BackFacingBit{1, 6, 31, 1};
// r1.0 and r1.1: the window X and Y (floats) the plane equations of the setup data are relative to; a pixel's deltas are its position
// minus these. Not in the document (section 19); from Mesa `emit_interpolation_setup_gfx4`.
inline constexpr uint8_t kGen4PlaneStartXByte = 0, kGen4PlaneStartYByte = 4;

}  // namespace hardware::intel_eu
