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

// Render target write and read (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.3; checklist item G6): the descriptor of every generation
// (Gen4/5 data port write, Gen6 render cache, Gen7 and later), the Gen9-and-later extended descriptor, the Gen8 null render target bit,
// the payload order, the Gen4 to Gen10 header and its set-up code, the SEND itself with rules 1 to 4, render target reads (Gen9 to
// Gen12.5) and the Xe3P 64-bit descriptor.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

// Message subtypes (descriptor bits 10:8). Before Xe2: SIMD16 single source, SIMD16 replicated data (fast clears, up to Gen11), SIMD8 dual
// source low and high subspans, SIMD8 single source low. Xe2 and later: SIMD16 single source, SIMD32 single source, SIMD16 dual source.
enum class RtWriteSubtype : uint8_t { Simd16, Simd16Replicated, Simd8DualLow, Simd8DualHigh, Simd8, Simd32, Simd16Dual };

// The field value of a subtype on `g`, empty where it does not exist.
[[nodiscard]] Optional<uint8_t> rt_write_subtype_value(Generation g, RtWriteSubtype subtype);
// Channels the message covers: 8, 16 or 32.
uint32_t rt_write_channels(RtWriteSubtype subtype);
inline bool rt_write_dual_source(RtWriteSubtype s) {
  return s == RtWriteSubtype::Simd8DualLow || s == RtWriteSubtype::Simd8DualHigh || s == RtWriteSubtype::Simd16Dual;
}

struct RenderTargetWrite {
  RtWriteSubtype subtype = RtWriteSubtype::Simd16;
  uint8_t binding_table_index = 0;
  bool slot_group_high = false;      // channels 16 to 31 of a SIMD32 kernel (Gen6 and later)
  bool last_render_target = false;   // the final write for the pixel (required with EOT)
  bool per_sample = false;           // Gen7 and later
  bool coarse = false;               // coarse pixel write, Gen11 and later
  uint8_t render_target_index = 0;   // the blend state entry: header DW2 on Gen6 to Gen10, the extended descriptor from Gen11
  // Optional payload parts (11.11.3 payload table).
  bool aa_alpha_stencil = false;     // Gen4 and Gen5, when the payload delivered it
  bool src0_alpha = false;
  bool omask = false;
  bool source_depth = false;
  bool destination_depth = false;    // Gen4 to Gen6
  bool stencil = false;              // Gen9 and later
  bool null_render_target = false;   // discard the colour, still do depth/stencil and end the pixel (Gen8 and later)
  bool header = false;
  bool discards = false;             // the shader discards pixels (decides the header on Gen6 and Ivy Bridge)
  uint8_t mlen = 0;                  // the message length (from render_target_payload); the second block's length goes to ex_mlen
};

// Whether a write needs the two-register header (payload table, first row): Gen4 and Gen5 always; Gen6 to Gen10 for dual source, a render
// target index other than 0, and on Gen6 and Gen7 (Ivy Bridge) whenever the shader discards; never from Gen11.
bool render_target_write_needs_header(Generation g, const RenderTargetWrite& w);

// The descriptor (function control). Empty when a field does not exist on the generation, when the header is missing where it is needed
// or present on Gen11 and later, or for a render target index on Gen4/5 (they select the target by binding table index alone).
[[nodiscard]] Optional<Descriptor> render_target_write_descriptor(Generation g, const RenderTargetWrite& w);
// The extended descriptor function bits (Gen9 and later): Gen9 only the null render target (bit 20); Gen11 to Gen12.5 the render target
// index in bits 14:12, source 0 alpha (15), null (20); Xe2 and later oMask (12), source depth (13), stencil (14), source 0 alpha (15),
// null (20), index from bit 21. Empty before Gen9 or when the index does not fit.
[[nodiscard]] Optional<uint32_t> render_target_write_ex_bits(Generation g, const RenderTargetWrite& w);

// The parts of a render target write payload, in order.
enum class RtPayloadItem : uint8_t {
  Header, AaAlphaStencil, Src0Alpha, OMask, Red, Green, Blue, Alpha, Red2, Green2, Blue2, Alpha2, SourceDepth, DestinationDepth, Stencil,
  ReplicatedColor
};
struct RtPayload {
  static constexpr uint32_t kMaxItems = 16;
  RtPayloadItem items[kMaxItems];
  uint8_t registers[kMaxItems];      // registers of each item
  uint8_t count = 0;
  uint8_t mlen = 0;                  // total
};
// The payload of `w` on `g` (the header, AA alpha, destination depth only where they exist). The replicated-data form is the header and
// one register of RGBA. Empty for parts the generation does not have. mlen may exceed 15: from Gen9 the caller splits it between the two
// blocks of a split send.
[[nodiscard]] Optional<RtPayload> render_target_payload(Generation g, const RenderTargetWrite& w);

// The header set-up of Gen6 to Gen10 (11.11.3 "Header contents"): MOV header, r0; MOV header+1, r1 (r2 for the high slot group); OR the
// DW0 bits (11: source 0 alpha, 14: stencil); DW2 = render target index when not 0; and for a discarding shader the low word of DW15
// = `pixel_mask` (a UW scalar, for example a flag register). Gen4 and Gen5: r1 into the second message register (the first is r0 by the
// implied move) and the pixel mask into the low word of r0.0. `header` is the first header register (an MRF up to Gen6). Empty from Gen11
// (no header for writes) or when an operand cannot be used.
[[nodiscard]] Optional<InstructionSequence> render_target_header_code(const DeviceTraits& device, const Operand& header,
                                                                     const RenderTargetWrite& w, const Operand& pixel_mask);

// The render target write SEND (rules 1 to 4): SENDC from Gen6 (SEND on Gen4/5), the data port write SFID on Gen4/5 and the render cache
// from Gen6, EOT only together with "last render target", the null render target on Gen8 in instruction bit 80 (the low bit of source 0's
// horizontal stride code, so source 0 is written with the region <8;8,1> for a null target and <0;1,0> otherwise) and in the extended
// descriptor from Gen9. `payload.ex_mlen` and `payload.src1` carry the second block where the payload was split.
struct RenderTargetSend {
  RenderTargetWrite write;
  Payload payload;
  uint8_t exec_size = 16;
  bool eot = false;
  uint8_t base_mrf = 0;              // Gen4, Gen5
  bool predicated = false;           // Gen7.5 and later without a header: predicate on the "not discarded" flag
  uint8_t flag_nr = 0, flag_subnr = 0;
};
[[nodiscard]] Optional<Instruction> build_render_target_write(const DeviceTraits& device, const RenderTargetSend& send);

// --- Render target read (rule 5): Gen9 to Gen12.5 ---------------------------------------------------------------------------------------

struct RenderTargetRead {
  uint8_t binding_table_index = 0;
  bool simd8 = false;                // descriptor bit 8
  bool slot_group_high = false;
  bool per_sample = false;
};
// mlen 2 (the header), rlen 4 colour vectors. Empty outside Gen9 to Gen12.5.
[[nodiscard]] Optional<Descriptor> render_target_read_descriptor(Generation g, const RenderTargetRead& r);
// The read header: a copy of r0 and r1 (r2 for the high slot group) with DW0 bits 14:11 cleared, and on Gen12 for the upper 16 channels
// r1.1 copied into DW9.
[[nodiscard]] Optional<InstructionSequence> render_target_read_header_code(const DeviceTraits& device, const Operand& header,
                                                                          const RenderTargetRead& r);

// --- Xe3P 64-bit descriptor -----------------------------------------------------------------------------------------------------------

struct RenderTargetDescriptor64 {
  uint8_t opcode = 0;                // enums::kGfx35RenderTarget* (6 write, 2 read, 5 dual-source write)
  uint8_t component_mask = 0xF;      // bits 10:7
  bool last_render_target = false;   // bit 14
  bool null_render_target = false;   // bit 21
  bool omask = false;                // bit 34
  bool source_depth = false;         // bit 35
  bool stencil = false;              // bit 36
  bool src0_alpha = false;           // bit 37
  constexpr bool operator==(const RenderTargetDescriptor64&) const = default;
};
[[nodiscard]] Optional<uint64_t> render_target_descriptor64(Generation g, const RenderTargetDescriptor64& d);
[[nodiscard]] Optional<RenderTargetDescriptor64> parse_render_target_descriptor64(uint64_t desc);

}  // namespace hardware::intel_eu
