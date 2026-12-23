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

// Sampler messages, SFID 2 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.2, the Opcodes companion's sampler tables; checklist item G5):
// the descriptor of every generation, the SIMD modes, the header and its set-up code, the payload parameter order per generation and the
// message and response lengths, bindless surfaces and the Xe3P 64-bit descriptor.
//
// Message types are given with the Gen5-and-later numbers (enums::kGfx5SamplerMessage*, enums::kSamplerMessage*, Xe2 numbers on Xe2 and
// later). On Gen4 and G45 the descriptor builder maps them, together with the SIMD mode, onto the Gen4 table, whose values depend on the
// width of the message.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

// The width of a sampler message. Simd4x2 is the vec4 form (Gen4 to Gen9); Simd32 exists from Xe2.
enum class SamplerSimd : uint8_t { Simd4x2, Simd8, Simd16, Simd32 };

// Channels of a message of that width (4x2: 8 channels, two vertices of four components).
uint32_t sampler_simd_channels(SamplerSimd simd);

// The SIMD mode field value (11.11.2): Gen5 to Xe1 0 = 4x2, 1 = SIMD8, 2 = SIMD16, 5 / 6 = SIMD8 / SIMD16 with 16-bit parameters (Gen11
// and later); Xe2 and later 1 = SIMD16, 2 = SIMD32, 5 / 6 = their 16-bit forms. Empty on Gen4 and G45 (no field) and for a width or
// payload format the generation does not have (4x2 from Gen11; SIMD8 from Xe2; SIMD32 before Xe2; 16-bit parameters before Gen11 or with
// 4x2).
[[nodiscard]] Optional<uint8_t> sampler_simd_mode(Generation g, SamplerSimd simd, bool half_payload);

// Whether message type `type` (Gen5 numbering) exists on `g`: the Gen5 to Gen8 table with its per-generation additions (sampleinfo from
// Gen6, gather4 and the multisample loads from Gen7, sample_d_c from Gen7.5), the Gen9 table (lz forms, ld2dms_w), and the Xe2 and Xe3
// additions. On Xe2 and later type 18 is gather4_po_c in its packed form and 17 gather4_po (packed); see the status file for 18.
[[nodiscard]] bool sampler_message_exists(Generation g, uint8_t type);

// Gen4 and G45: the message type field for a Gen5-numbered message of that width, or empty when the Gen4 table has no such combination
// (for example a SIMD16 sample_d, which a kernel has to issue as SIMD8 messages).
[[nodiscard]] Optional<uint8_t> gen4_sampler_message_type(uint8_t type, SamplerSimd simd);

struct SamplerMessage {
  uint8_t type = 0;                  // Gen5 numbering (see above)
  SamplerSimd simd = SamplerSimd::Simd8;
  bool half_payload = false;         // 16-bit parameters (the "H" SIMD modes, Gen11 and later)
  bool half_return = false;          // 16-bit results (return format bit 30, Gen8 and later)
  uint8_t gen4_return_format = 0;    // Gen4 only (not G45): 0 float32, 2 uint32, 3 sint32 (bits 13:12)
  uint8_t binding_table_index = 0;   // 252: bindless (surface state offset in the extended descriptor, Gen9 and later)
  uint8_t sampler_index = 0;         // 0 to 15; larger indices move the sampler state pointer in the header (sampler_state_offset)
  bool header = false;
  uint8_t mlen = 0, rlen = 0;
};

// The descriptor of a sampler message for build_send (function control and high bits). Empty when a field does not fit the generation:
// a type the generation does not have, a SIMD mode it lacks, a sampler index above 15, a return format the generation cannot select, no
// header on Gen4 (always sent there).
[[nodiscard]] Optional<Descriptor> sampler_descriptor(Generation g, const SamplerMessage& message);

// The raw fields of a sampler descriptor, as the hardware reads them (the type and SIMD mode fields uninterpreted).
struct SamplerDescriptorFields {
  uint8_t type_field = 0, simd_field = 0, return_format = 0, binding_table_index = 0, sampler_index = 0;
  bool header = false;
  uint8_t mlen = 0, rlen = 0;
  constexpr bool operator==(const SamplerDescriptorFields&) const = default;
};
SamplerDescriptorFields parse_sampler_descriptor(Generation g, uint32_t desc);

// --- Header (11.11.2) ------------------------------------------------------------------------------------------------------------------

struct SamplerHeaderControl {
  int8_t offset_u = 0, offset_v = 0, offset_r = 0;   // constant texel offsets, -8 to 7
  uint8_t write_disable = 0;                         // bit 0 = R ... bit 3 = A; 1 = that channel is not returned
  uint8_t gather_component = 0;                      // gather4: 0 = R to 3 = A
  bool pixel_null_mask = false;                      // residency query: one more response register
};
// Header DW2. Empty when an offset is outside -8 to 7, the mask has more than 4 bits, the component is above 3, or every channel is
// disabled (the sampler would return nothing; leave the message out instead).
[[nodiscard]] Optional<uint32_t> sampler_header_dw2(const SamplerHeaderControl& control);

// A sampler index of 16 or more: the descriptor carries index mod 16 and header DW3 is r0.3 (masked to bits 31:5 from Gen11) plus
// `pointer_add` bytes, 16 sampler states of 16 bytes per step.
struct SamplerStateOffset {
  uint8_t descriptor_index = 0;
  uint32_t pointer_add = 0;
};
SamplerStateOffset sampler_state_offset(uint32_t sampler_index);

// The code that builds a sampler header in `header` (a GRF, or an MRF on Gen4 to Gen6):
//   - a copy of r0 (or, with `from_zeros` on Gen11 and later, zeros and then DW3 = r0.3: the sampler state pointer is the one field the
//     sampler needs from r0),
//   - DW2 from `control` (always written: in stages other than vertex and fragment r0.2 is not zero),
//   - DW3 moved for a sampler index of 16 or more (AND with the pointer mask from Gen11, then ADD), or set to `bindless_sampler_offset`.
// `bindless_sampler_offset`: when nonzero, the sampler state offset of a bindless sampler (32-byte aligned) instead of r0.3. Empty when
// a value does not fit or `header` cannot hold a header.
struct SamplerHeaderRequest {
  Operand header;
  SamplerHeaderControl control;
  uint32_t sampler_index = 0;
  bool from_zeros = false;
  uint32_t bindless_sampler_offset = 0;
};
[[nodiscard]] Optional<InstructionSequence> sampler_header_code(const DeviceTraits& device, const SamplerHeaderRequest& request);

// A sampler index held in a register at run time (11.11.2): AND t, i, 0xf0; SHL t, t, 4; ADD header.3, r0.3, t. `index` and `temp` are
// dword scalars (GRF, type UD). Empty when an operand is not a GRF scalar or `header` is not a register.
[[nodiscard]] Optional<InstructionSequence> sampler_dynamic_state_pointer_code(const DeviceTraits& device, const Operand& header,
                                                                              const Operand& index, const Operand& temp);

// Surface and sampler indices held in registers (Gen7 and later): the descriptor register a0.0 = ((surface | sampler << 8) & 0xfff) |
// `static_desc` (the descriptor of sampler_descriptor with binding table and sampler index 0). SHL t, sampler, 8; OR t, t, surface;
// AND t, t, 0xfff; OR a0.0, t, static_desc. The SEND then uses a register descriptor.
[[nodiscard]] Optional<InstructionSequence> sampler_dynamic_descriptor_code(const DeviceTraits& device, uint32_t static_desc,
                                                                           const Operand& surface, const Operand& sampler,
                                                                           const Operand& temp);

// The extended descriptor function bits of a bindless texture with immediate descriptors (Gen9 and later, BTI 252): the surface state
// offset, a multiple of 64 bytes below 64 MiB, as offset / 64 in bits 31:12. With the extended bindless surface offset (Gen12.5 and
// later, register extended descriptor with ExBSO) the register holds the offset itself in bits 31:6: see sampler_bindless_exbso_value.
[[nodiscard]] Optional<uint32_t> sampler_bindless_ex_desc(Generation g, uint32_t surface_state_offset);
[[nodiscard]] Optional<uint32_t> sampler_bindless_exbso_value(Generation g, uint32_t surface_state_offset);

// --- Payload (11.11.2 rules 1 and 2, the payload table, the pre-Gen9 layouts) ------------------------------------------------------------

// A payload slot: a parameter, or a slot that must be present but whose content is ignored (padding of the fixed Gen4 to Gen6 layouts).
struct SamplerSlot {
  SamplerParam param = SamplerParam::U;
  bool padding = false;
  constexpr bool operator==(const SamplerSlot&) const = default;
};
inline constexpr uint32_t kSamplerMaxSlots = 16;

// What the caller samples with, for the layouts that depend on it.
struct SamplerPayloadRequest {
  uint8_t type = 0;                  // Gen5 numbering
  SamplerSimd simd = SamplerSimd::Simd8;
  bool half_payload = false;
  bool header = false;
  bool cube_array = false;           // Xe2 and later choose packed forms for cube arrays ...
  bool array_2d = false;             // ... and for 2D arrays (sample_d_c)
  // Gen9 and later: how many of the row's parameters are sent (trailing optional ones may be dropped); 0 = all of them.
  // Gen4 to Gen8: the number of coordinates (1 to 3, 4 with an array index on Gen7 and Gen8) the texture needs.
  uint8_t parameters = 0;
  bool multisample = false;          // Gen5 and Gen6 ld: the sample index follows the LOD
};

struct SamplerPayload {
  SamplerSlot slots[kSamplerMaxSlots];
  uint8_t count = 0;                 // slots in order after the header
  uint8_t registers_per_slot = 1;    // one SIMD vector
  uint8_t mlen = 0;                  // header + count * registers_per_slot
};

// The payload layout. Empty for a type without a layout on `g` (Gen9 and later: no row of the payload table applies, which is the case of
// the Xe2 sample_mlod forms; Gen4 to Gen6: messages the document gives no layout for, such as gather4 and lod), for a parameter count
// below the required ones or above the row, and for SIMD4x2 (the vec4 layout is not in the document). mlen may exceed 15: the caller
// splits such a payload over the two blocks of a split send (Gen9 and later) or cannot send it.
[[nodiscard]] Optional<SamplerPayload> sampler_payload(Generation g, const SamplerPayloadRequest& request);

// Registers per SIMD vector of `bytes_per_channel` bytes: a whole number of registers, at least one (rule 1).
uint32_t sampler_vector_registers(Generation g, SamplerSimd simd, uint32_t bytes_per_channel);

// The response length (rule 2): enabled channels (4 minus the header's disabled ones) times one vector of the return format, plus one
// register for a residency query. SIMD4x2 returns one register per message (both vertices' four components). Empty when no channel is
// enabled or the result exceeds the response length field.
[[nodiscard]] Optional<uint8_t> sampler_response_length(Generation g, SamplerSimd simd, bool half_return, uint8_t write_disable,
                                                        bool residency);

// --- Xe3P 64-bit descriptor (SENDG) ------------------------------------------------------------------------------------------------------

struct SamplerDescriptor64 {
  uint8_t type = 0;                  // bits 5:0
  bool lsc_surface = false;          // bit 6
  uint8_t write_mask = 0xF;          // bits 10:7, channels written (gather4: the component in bits 10:9 instead)
  bool gather4 = false;              // use gather_component in place of the write mask
  uint8_t gather_component = 0;
  bool half_payload = false;         // bit 14
  bool half_return = false;          // bit 15
  uint8_t cache_control = 0;         // bits 19:16
  bool null_page_feedback = false;   // bit 20
  bool residency_feedback = false;   // bit 21
  uint8_t surface_index = 0;         // bits 26:22
  uint8_t sampler_index = 0;         // bits 29:27
  int8_t offset_r = 0, offset_v = 0, offset_u = 0;   // bits 33:30, 37:34, 41:38
  constexpr bool operator==(const SamplerDescriptor64&) const = default;
};
[[nodiscard]] Optional<uint64_t> sampler_descriptor64(Generation g, const SamplerDescriptor64& d);
// The inverse; empty for a value with bits above 41 or a write mask of zero.
[[nodiscard]] Optional<SamplerDescriptor64> parse_sampler_descriptor64(uint64_t desc, bool gather4);

}  // namespace hardware::intel_eu
