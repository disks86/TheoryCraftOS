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

// URB messages, SFID 6 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.4; checklist item G7): the Gen8 to Gen12.5 SIMD8 messages and the
// Gen12.5 URB fence, the Gen4 to Gen8 block messages with every descriptor field per generation, the split of long writes, FF_SYNC and its
// response, the fixed-function and vec4 header fields, and the Xe2 form through LSC descriptors (32-bit and SENDG).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"

namespace hardware::intel_eu {

inline constexpr uint32_t kUrbSlotBytes = 16;   // one vec4 of a URB entry

// --- Gen8 to Gen12.5 SIMD8 messages --------------------------------------------------------------------------------------------------

enum class UrbSimd8Op : uint8_t { Write, Read, Fence };
struct UrbSimd8Message {
  UrbSimd8Op op = UrbSimd8Op::Write;
  uint16_t global_offset = 0;        // in slots, bits 14:4 (0 to 2047)
  bool per_slot_offset = false;      // bit 17: a register of per-slot offsets follows the handles
  bool channel_mask = false;         // bit 15 (writes): a register of channel masks follows
  uint8_t slots = 1;                 // vec4 slots written or read (each slot is 4 data registers)
};
// The descriptor with its lengths: write mlen = 1 + [1] + [1] + 4 x slots, rlen 0; read mlen 1 + [1], rlen 4 x slots; fence (Gen12.5) a
// one-register header and a one-register response. The header-present bit is always set (the handles). Empty outside Gen8 to Gen12.5
// (fence: Gen12.5 only), for a channel mask on a read or fence, an offset beyond 11 bits, or lengths beyond the fields.
[[nodiscard]] Optional<Descriptor> urb_simd8_descriptor(Generation g, const UrbSimd8Message& m);
// The most slots one SIMD8 write can carry (15 registers in all) and one read can return (16 response registers).
uint32_t urb_simd8_write_slot_limit(bool per_slot_offset, bool channel_mask);
inline constexpr uint32_t kUrbSimd8ReadSlotLimit = 4;
// One channel's doubleword of the channel-mask register: the 4-bit component mask in bits 19:16. Empty for a mask above 15.
[[nodiscard]] Optional<uint32_t> urb_channel_mask_dword(uint8_t mask);

// A long output split into writes at increasing global offsets; only the last carries EOT (and, before Gen8, "complete").
struct UrbWritePart {
  uint16_t global_offset = 0;
  uint16_t first = 0;                // first slot (SIMD8) or data register (block writes) of the part
  uint8_t count = 0;                 // slots (SIMD8) or data registers including the padding register (block writes)
  uint8_t mlen = 0;
  bool padded = false;               // block writes from Gen6: one register added to reach an even count
  bool last = false;
};
uint32_t urb_simd8_write_part_count(uint32_t slots, bool per_slot_offset, bool channel_mask);
// Part `index` of a SIMD8 write of `slots` slots starting at `global_offset`. Empty for an index past the end or an offset beyond 11 bits.
[[nodiscard]] Optional<UrbWritePart> urb_simd8_write_part(uint32_t slots, uint32_t global_offset, bool per_slot_offset, bool channel_mask,
                                                          uint32_t index);

// --- Gen4 to Gen8 block messages ----------------------------------------------------------------------------------------------------

enum class UrbSwizzle : uint8_t { None, Interleave, Transpose };
struct UrbBlockMessage {
  uint8_t opcode = enums::kElkUrbOpcodeWriteHword;   // 0 write HWORD, 1 write OWORD (Gen7+) or FF_SYNC (Gen4 to Gen6), 2/3 reads (Gen7+),
                                                      // 4/5 atomic move/increment (Gen7+), 6 atomic add (Gen8)
  uint16_t global_offset = 0;        // in 256-bit rows: 6 bits Gen4 to Gen6, 11 bits Gen7 and Gen8
  UrbSwizzle swizzle = UrbSwizzle::None;   // transpose Gen4 to Gen6 only
  bool allocate = false;             // Gen4 to Gen6: return a new handle (response 1 register)
  bool used = false;                 // Gen4 to Gen6
  bool complete = false;             // Gen4 to Gen7.5
  bool per_slot_offset = false;      // Gen7 and Gen8
  uint8_t mlen = 1, rlen = 0;
};
// The descriptor, header present (from Gen5; Gen4 has no bit). Empty for a field the generation does not have, an opcode it lacks, the
// SIMD8 opcodes (urb_simd8_descriptor), FF_SYNC that is not "allocate, mlen 1, rlen 1", "allocate" without a one-register response, a
// write of more than 15 registers or (Gen6 and later) with an odd number of data registers.
[[nodiscard]] Optional<Descriptor> urb_block_descriptor(Generation g, const UrbBlockMessage& m);
// The fields of a block descriptor as the hardware reads them.
UrbBlockMessage parse_urb_block_descriptor(Generation g, uint32_t desc);

inline constexpr uint32_t kUrbBlockMaxData = 14;   // data registers after the header
// Block writes of `data_registers` registers: parts of up to 14 data registers; on Gen6 and later each part has an even count (the last
// padded); interleaved, the global offset advances by one row per two registers, otherwise by one per register.
uint32_t urb_block_write_part_count(uint32_t data_registers);
[[nodiscard]] Optional<UrbWritePart> urb_block_write_part(Generation g, uint32_t data_registers, uint32_t global_offset, bool interleaved,
                                                          uint32_t index);

// Gen7 and later block writes without channel masks: header DW5 bits 15:8 = 0xff (all channels). OR header.5, r0.5, 0xff00.
[[nodiscard]] Optional<Instruction> urb_all_channels_code(const DeviceTraits& device, const Operand& header);

// --- FF_SYNC (Gen5 and Gen6 geometry, Gen5 clip) -----------------------------------------------------------------------------------

struct FfSyncHeader {
  uint16_t so_vertices = 0;          // DW0 31:16, 0 to 3066 (geometry with stream output)
  uint16_t so_primitives = 0;        // DW0 15:0, 0 to 1024
  uint16_t primitives = 0;           // DW1 15:0, 0 to 1024 (geometry function enabled)
};
// The FF_SYNC header doublewords 0 and 1; empty beyond the documented ranges.
[[nodiscard]] Optional<uint32_t> ff_sync_header_dw0(const FfSyncHeader& h);
[[nodiscard]] Optional<uint32_t> ff_sync_header_dw1(const FfSyncHeader& h);
// The FF_SYNC message: descriptor (opcode 1, allocate, mlen 1, rlen 1) on Gen4 to Gen6.
[[nodiscard]] Optional<Descriptor> ff_sync_descriptor(Generation g);
struct FfSyncResponse {
  bool handle_valid = false;         // DW0 bit 31
  uint8_t handle_id = 0;             // DW0 23:16
  uint16_t handle = 0;               // DW0 11:0, copied into DW0 of the following URB write header
};
FfSyncResponse parse_ff_sync_response(uint32_t dw0);

// Gen4 to Gen6 geometry and clip URB write header DW2: bit 0 primitive end, bit 1 primitive start, bits 6:2 topology (r0 DW2 bits 4:0);
// on Gen6 the final write's bits 31:16 the primitives written to the stream-output buffers. Empty for a topology above 31, a count on
// another generation or a write that is not the final one.
[[nodiscard]] Optional<uint32_t> urb_ff_header_dw2(Generation g, uint8_t topology, bool start, bool end, uint16_t so_primitives,
                                                   bool final_write);

// Gen7 and Gen8 4x2 geometry and tessellation-control headers: DW5 bits 15:8 = invocation 0's x, y, z, w enables then invocation 1's;
// DW2 of the header-only EOT write of a geometry thread = the vertex counts of the two invocations.
[[nodiscard]] Optional<uint32_t> urb_vec4_channel_masks_dw5(uint8_t mask0, uint8_t mask1);
inline uint32_t urb_vec4_vertex_counts_dw2(uint16_t count0, uint16_t count1) { return uint32_t(count0) | (uint32_t(count1) << 16); }

// --- Xe2 and later: LSC descriptors to SFID 6 -------------------------------------------------------------------------------------------

enum class UrbLscOp : uint8_t { Load, Store, StoreCmask };
struct UrbLscMessage {
  UrbLscOp op = UrbLscOp::Store;
  uint8_t components = 4;            // Load/Store: elements per address (1, 2, 3, 4, 8, ...); StoreCmask: the channel mask (1 to 15)
  uint8_t channels = 16;
  uint32_t global_offset_slots = 0;  // the constant part of the offset (base-offset field)
};
// The LSC message of a URB access: A32 flat, D32, "L1 uncached, L3 uncached". Empty before Xe2.
[[nodiscard]] Optional<LscMessage> urb_lsc_message(Generation g, const UrbLscMessage& m);
// The descriptor and the extended descriptor function bits (the base offset in bytes, slot x 16).
[[nodiscard]] Optional<Descriptor> urb_lsc_descriptor(Generation g, const UrbLscMessage& m);
[[nodiscard]] Optional<uint32_t> urb_lsc_ex_bits(Generation g, const UrbLscMessage& m);
// SENDG: the 64-bit descriptor with the offset in 4-byte elements (slot x 4), A32 addresses.
[[nodiscard]] Optional<uint64_t> urb_lsc_descriptor64(Generation g, const UrbLscMessage& m);
// A channel mask known only at run time: SHL t, mask, 12; OR a0.0, t, static_desc, where static_desc is the StoreCmask descriptor value
// with its channel-mask field (bits 15:12) zero. The SEND then uses a register descriptor. Empty before Xe2 or with bits 15:12 set.
[[nodiscard]] Optional<InstructionSequence> urb_lsc_dynamic_cmask_code(const DeviceTraits& device, uint32_t static_desc, const Operand& mask,
                                                                      const Operand& temp);

}  // namespace hardware::intel_eu
