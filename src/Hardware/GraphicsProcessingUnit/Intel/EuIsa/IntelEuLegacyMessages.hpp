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

// The remaining Gen4 to Gen6 messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.5 and 11.11.10; checklist item G13): the math shared
// function of Gen4 and Gen5, the Gen4 to Gen6 data port reads and writes (OWord block, unaligned block, dual block, dword scattered,
// streamed vertex buffer write) with their read target caches and write commit, scratch access through them, the dual-block offsets
// (also used by Gen7 vec4 kernels), and the thread spawner with the Gen4/5 root/child spawn payload.
//
// Media block messages and the AVC loop-filter read are G14 (Media companion); render target writes are G6.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuDataPort.hpp"

namespace hardware::intel_eu {

// --- Math shared function (SFID 1, Gen4 to Gen5) -------------------------------------------------------------------------------------

struct Gen4MathMessage {
  uint8_t function = enums::kElkMathFunctionInv;   // enums::kElkMathFunction* 1 to 8, 10 to 13 (no FDIV, INVM, RSQRTM)
  bool signed_int = false;           // bit 4: the integer divisions on signed operands
  bool partial_precision = false;    // bit 5
  bool saturate = false;             // bit 6
  bool scalar = false;               // bit 7: the source region is scalar
  constexpr bool operator==(const Gen4MathMessage&) const = default;
};
// Message length 1, or 2 for POW and the integer divisions (the second operand in m(base + 1)); response 1, or 2 for SINCOS and the
// combined division. Empty outside Gen4 to Gen5, for a function the shared function lacks, or the signed flag on a float function.
[[nodiscard]] Optional<Descriptor> gen4_math_descriptor(Generation g, const Gen4MathMessage& m);
[[nodiscard]] Optional<Gen4MathMessage> parse_gen4_math_descriptor(Generation g, uint32_t desc);

struct Gen4MathSend {
  Gen4MathMessage message;           // `scalar` is set from the source region by the builder
  Operand dst;                       // a GRF
  Operand src;                       // a GRF, moved into m(base_mrf) by the SEND's implied move
  uint8_t base_mrf = 1;
  uint8_t exec_size = 8;             // 8, or 16 as two SIMD8 messages (one-operand, one-register-response functions only)
};
// The SEND (or, for SIMD16, the two SENDs: the second with compression control "second half", operand register + 1, base MRF + 1 and the
// destination register + 1). Empty for a message the descriptor builder refuses, a SIMD16 two-operand or two-register-response function,
// operands that are not GRFs, or a base MRF beyond 15.
[[nodiscard]] Optional<InstructionSequence> gen4_math_sends(const DeviceTraits& device, const Gen4MathSend& send);

// --- Data port, Gen4 to Gen6 --------------------------------------------------------------------------------------------------------

enum class LegacyDataPortOp : uint8_t {
  OwordBlockRead, UnalignedOwordBlockRead, OwordDualBlockRead, DwordScatteredRead,
  OwordBlockWrite, OwordDualBlockWrite, DwordScatteredWrite, StreamedVertexBufferWrite,
};
inline constexpr uint32_t kLegacyDataPortOpCount = 8;
// Read target: Gen4 and Gen5 name it in descriptor bits 15:14 (data, render or sampler cache) of the data port read (SFID 4); Gen6 sends to
// the render cache (SFID 5), the sampler cache (SFID 4) or the constant cache (SFID 9).
enum class LegacyReadCache : uint8_t { Data, Render, Sampler, Constant };

struct LegacyDataPortMessage {
  LegacyDataPortOp op = LegacyDataPortOp::OwordBlockRead;
  uint8_t binding_table_index = 0;
  uint8_t owords = 1;                // blocks: 1, 2, 4, 8; dual blocks: 1 (per vertex)
  bool high_oword = false;           // a one-OWord block: the upper half
  uint8_t dwords = 0;                // dword scattered: 8 or 16
  LegacyReadCache cache = LegacyReadCache::Data;   // reads only (writes go to SFID 5)
  bool commit = false;               // writes: return a one-register write commit
  constexpr bool operator==(const LegacyDataPortMessage&) const = default;
};
// Every message begins with a header (the implied r0 on Gen4, the header bit from Gen5). Payload and response registers:
//   block read: header, response 1 (one or two OWords) or owords / 2;  block write: header + that many data registers;
//   dual-block read: header + offsets, response 1;  dual-block write: header, offsets, data;
//   dword scattered read: header + dwords / 8 offset registers, response dwords / 8;  write: header, offsets, data;
//   streamed vertex buffer write (Gen6): the header alone (data in DW0 to DW3, destination index in DW5).
// Writes return one register with `commit`. Empty outside Gen4 to Gen6, for an operation the generation lacks (unaligned reads and stream
// output writes are Gen6; the dual blocks are documented for one OWord only), a cache the generation has no path to, a field set on an
// operation that has none, or values out of range.
[[nodiscard]] Optional<DataPortLayout> legacy_data_port_layout(Generation g, const LegacyDataPortMessage& m);
[[nodiscard]] Optional<Descriptor> legacy_data_port_descriptor(Generation g, const LegacyDataPortMessage& m);
[[nodiscard]] Optional<LegacyDataPortMessage> parse_legacy_data_port_descriptor(Generation g, uint8_t sfid, uint32_t desc);

struct LegacyDataPortSend {
  LegacyDataPortMessage message;
  Operand payload;                   // Gen4/5: the GRF of the implied move (r0 for a plain header); Gen6: the first MRF
  Operand response = null_operand(Type::UW);
  uint8_t exec_size = 8;
  uint8_t base_mrf = 0;              // Gen4 and Gen5
  bool no_mask = true;
};
[[nodiscard]] Optional<Instruction> build_legacy_data_port_send(const DeviceTraits& device, const LegacyDataPortSend& send);

// Header code: a copy of r0 with DW2 = `dw2` (block offset, scratch offset), into a GRF or (Gen4 to Gen6) an MRF.
[[nodiscard]] Optional<InstructionSequence> legacy_block_header_code(const DeviceTraits& device, const Operand& header, const Operand& dw2);

// Scratch on Gen4 to Gen6: an OWord block read or write of one or two registers (2 or 4 OWords) to the stateless surface (BTI 255), read
// through the render cache on Gen6 and the data cache before; `commit` on writes (Gen4 and Gen5 need it before a dependent read).
[[nodiscard]] Optional<LegacyDataPortMessage> legacy_scratch_message(Generation g, bool write, uint8_t registers, bool commit);
// Header DW2 of a scratch access at `byte_offset`: bytes on Gen4 and Gen5, OWords on Gen6 (the offset must then be 16-byte aligned).
[[nodiscard]] Optional<uint32_t> legacy_scratch_offset(Generation g, uint32_t byte_offset);

// Dual blocks (Gen4 to Gen7 vec4 kernels): the register after the header holds vertex 0's offset in DW0 and vertex 1's in DW4. For
// consecutive vec4 slots the second offset is the first plus one OWord: + 1 from Gen6 (OWord units), + 16 on Gen4 and Gen5 (bytes).
[[nodiscard]] Optional<uint32_t> dual_block_next_offset(Generation g, uint32_t offset);
[[nodiscard]] Optional<InstructionSequence> dual_block_offsets_code(const DeviceTraits& device, const Operand& offsets, const Operand& offset0,
                                                                    const Operand& offset1);

// Streamed vertex buffer write (Gen6): MOV header.0-3 = one varying's vec4 (four doublewords of a GRF), MOV header.5 = the destination index
// (immediate or GRF scalar).
[[nodiscard]] Optional<InstructionSequence> svb_write_header_code(const DeviceTraits& device, const Operand& header, const Operand& data,
                                                                  const Operand& destination_index);

// --- Thread spawner (SFID 7), Gen4 to Gen8 ---------------------------------------------------------------------------------------------

struct ThreadSpawnerMessage {
  bool spawn = false;                // bit 0: spawn a child (Gen4 and Gen5); 0 = dereference the URB entry (end of thread)
  bool child = false;                // bit 1: the sender is a child thread (Gen4 and Gen5)
  bool interrupted = false;          // bit 2: the thread gave up and will be restarted (Gen4 and Gen5)
  bool no_dereference = false;       // bit 4: do not dereference the URB entry (root threads, compute end of thread)
  constexpr bool operator==(const ThreadSpawnerMessage&) const = default;
};
// Message length 1 (the r0 copy), no response; header bit 0. Bits 2:0 must be 0 from Gen6 (only the end-of-thread form is described
// there). Empty outside Gen4 to Gen8.
[[nodiscard]] Optional<Descriptor> thread_spawner_descriptor(Generation g, const ThreadSpawnerMessage& m);
[[nodiscard]] Optional<ThreadSpawnerMessage> parse_thread_spawner_descriptor(Generation g, uint32_t desc);
// The spawn payload of a root thread (Gen4 and Gen5): r0 copied, DW2 = r0.2 + the child's interface descriptor offset, DW3 = sr0.0's low
// word (the root's EU and thread number), DW4 = (URB length << 10) | URB offset, DW6 = the child's thread identifier (immediate or GRF
// scalar), DW7 = r0.6 with its top byte cleared. Empty outside Gen4 to Gen5, for a URB length above 63 or an offset above 1023.
[[nodiscard]] Optional<InstructionSequence> spawn_child_code(const DeviceTraits& device, const Operand& header, uint32_t descriptor_offset,
                                                             uint32_t urb_length, uint32_t urb_offset, const Operand& child_id);

}  // namespace hardware::intel_eu
