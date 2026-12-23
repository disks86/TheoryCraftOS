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

// The data port before LSC, Gen7 to Gen12.0 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.6; checklist item G9): untyped, A64, typed,
// scattered, OWord block, constant-cache, fence and scratch messages. For each one: the shared function and message type of the
// generation (Ivy Bridge's data cache and render cache, Haswell's data cache 0 and 1), the message control bits, the payload layout
// (header, address and data registers) and the response length, the descriptor and its parser, the header set-up code and the SEND.
//
// The Gen4 to Gen6 data port (read, write, dual-block, streamed vertex buffer) is G13; media block messages are G14.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

enum class DataPortOp : uint8_t {
  UntypedRead, UntypedWrite, UntypedAtomic, UntypedFloatAtomic,
  A64UntypedRead, A64UntypedWrite, A64UntypedAtomic, A64UntypedFloatAtomic,
  TypedRead, TypedWrite, TypedAtomic,
  ByteScatteredRead, ByteScatteredWrite, DwordScatteredRead, DwordScatteredWrite,
  A64ScatteredRead, A64ScatteredWrite,
  OwordBlockRead, UnalignedOwordBlockRead, OwordBlockWrite,
  A64OwordBlockRead, A64UnalignedOwordBlockRead, A64OwordBlockWrite,
  ConstantOwordBlockRead, ConstantUnalignedOwordBlockRead, ConstantDwordScatteredRead,   // the constant cache, SFID 9
  MemoryFence,          // data cache, SFID 10
  RenderCacheFence,     // render cache, SFID 5
  ScratchRead, ScratchWrite,                                                              // Gen7 to Gen8
};
inline constexpr uint32_t kDataPortOpCount = 30;

// One message. Only the fields of `op` are used; the others must keep their defaults (the parser returns them so, and the builder refuses
// a message that sets a field its operation does not have, so that a caller's mistake is not silently dropped).
struct DataPortMessage {
  DataPortOp op = DataPortOp::UntypedRead;
  uint8_t binding_table_index = 0;   // not for scratch and fences (0); A64 messages: 253 or 255
  uint8_t channels = 8;              // untyped, A64 and scattered: 8 or 16 (A64 atomics: 8); typed: 8 (a SIMD16 kernel sends two)
  uint8_t components = 1;            // untyped and typed read/write: 1 to 4 vectors per address
  uint8_t coordinates = 0;           // typed: U, V, R, LOD registers, 1 to 4 (not in the descriptor: only in the message length)
  uint8_t atomic_op = 0;             // atomics: enums::kAop* (integer 1 to 15, float 1 to 3)
  bool return_data = false;          // atomics
  uint8_t element_bytes = 0;         // byte and A64 scattered: 1, 2 or 4; A64 atomics: 4 or 8 (integer: 2 for the Gen12 16-bit form)
  bool high_slot_group = false;      // typed: channels 8 to 15
  uint8_t owords = 0;                // OWord blocks: 1, 2, 4, 8, 16 (Gen12, aligned forms); scratch: 0
  bool high_oword = false;           // a block of one OWord: the upper half of the register
  bool header = false;               // the header-present bit; required where 11.11.6 lists a header, see data_port_layout
  bool commit = false;               // fences: return a register the kernel waits on
  uint16_t scratch_offset = 0;       // scratch: in 32-byte units, 12 bits
  uint8_t scratch_registers = 0;     // scratch: 1, 2, 4, or 8 (Haswell and later)
  bool scratch_dwords = false;       // scratch: dword type (0 = OWord)
  bool invalidate_after_read = false;   // scratch reads
  constexpr bool operator==(const DataPortMessage&) const = default;
};

// Where the message goes and how long it is. The payload is [header] then the address registers then the data registers (write data or
// atomic operands); a split send (Gen9 and later) puts the data registers in the second block.
struct DataPortLayout {
  uint8_t sfid = 0;
  uint8_t message_type = 0;          // descriptor bits 18:14 (17:14 on Gen7 and Gen7.5)
  uint8_t header = 0;                // 0 or 1
  uint8_t address_registers = 0;
  uint8_t data_registers = 0;
  uint8_t response = 0;              // rlen
};
// Empty outside Gen7 to Gen12.0, for an operation the generation lacks (A64 from Gen8, A64 scattered read and float atomics from Gen9, the
// Gen12 16-bit atomics and 16-OWord blocks, fences from Gen7, scratch Gen7 to Gen8), for a field out of range or set on an operation that
// has no such field, a missing header where the message needs one (typed before Gen11, untyped on Gen7, blocks, fences, scratch), a header
// where it has none (untyped from Gen7.5, A64 vector messages), an A64 binding table index other than 253 or 255, or a message longer
// than 15 registers.
[[nodiscard]] Optional<DataPortLayout> data_port_layout(Generation g, const DataPortMessage& m);

// The message control bits 13:8 (scratch: the whole function control without the binding table index). Empty as data_port_layout.
[[nodiscard]] Optional<uint32_t> data_port_message_control(Generation g, const DataPortMessage& m);

// The descriptor: bits 7:0 binding table index, 13:8 message control, 18:14 message type, 19 header present; mlen = header + addresses +
// data, or with `split` (Gen9 to Gen12.0) header + addresses, the data counted by the extended descriptor (data_port_ex_mlen).
[[nodiscard]] Optional<Descriptor> data_port_descriptor(Generation g, const DataPortMessage& m, bool split = false);
[[nodiscard]] Optional<uint32_t> data_port_ex_mlen(Generation g, const DataPortMessage& m);

// The message a descriptor sends to `sfid` on `g`, as the hardware reads it; the typed coordinate count comes from the message length
// (header and data subtracted), so `desc` must be a whole (unsplit) descriptor for typed messages. Empty for a descriptor that is none of
// the messages above (render target writes, media blocks, SIMD4x2 forms, atomic counters, reserved values).
[[nodiscard]] Optional<DataPortMessage> parse_data_port_descriptor(Generation g, uint8_t sfid, uint32_t desc);

// The channel-disable mask of an untyped or typed read or write of `components` vectors: 0xf & (0xf << components). Empty above 4 or for 0.
[[nodiscard]] Optional<uint8_t> data_port_channel_mask(uint32_t components);
// The operands an atomic takes: 0 for increment, decrement and pre-decrement, 2 for compare-exchange, 1 otherwise. Empty for a code
// outside the integer (1 to 15) or float (1 to 3) operations.
[[nodiscard]] Optional<uint8_t> data_port_atomic_operands(uint8_t atomic_op, bool float_op);

// --- Header set-up code ------------------------------------------------------------------------------------------------------------------

// OWord block, unaligned and constant-cache block reads and writes: the header is a copy of r0 with DW2 = the offset (OWords for the
// aligned forms, bytes for the unaligned read), an immediate or a GRF scalar.
[[nodiscard]] Optional<InstructionSequence> data_port_block_header_code(const DeviceTraits& device, const Operand& header, const Operand& offset);
// A64 OWord blocks: a copy of r0 with DW0 and DW1 = the 64-bit address, given as its low and high doublewords (immediates or GRF scalars).
[[nodiscard]] Optional<InstructionSequence> data_port_a64_block_header_code(const DeviceTraits& device, const Operand& header,
                                                                           const Operand& address_low, const Operand& address_high);
// Typed messages: a register of zeros with DW7 = the pixel/sample mask (immediate, or a GRF scalar such as the live-pixel mask of a fragment
// shader, so that helper pixels do not write).
[[nodiscard]] Optional<InstructionSequence> data_port_typed_header_code(const DeviceTraits& device, const Operand& header, const Operand& mask);
// Fences and scratch: the header is r0 (scratch takes its pointer from r0.5).
[[nodiscard]] Optional<InstructionSequence> data_port_r0_header_code(const DeviceTraits& device, const Operand& header);

// --- The SEND -------------------------------------------------------------------------------------------------------------------------

struct DataPortSend {
  DataPortMessage message;
  // src0 = the first payload register (the header, or the first address register); src1 = the data block of a split send (Gen9 and
  // later; null otherwise). ex_mlen is set by the builder.
  Payload payload;
  Operand response = null_operand(Type::UW);   // a GRF when the message returns data, null otherwise
  uint8_t exec_size = 8;             // vector messages: the message's channels (typed: 8); blocks, fences and scratch: the caller's
  bool no_mask = false;
};
// The SEND (SFID, descriptor, lengths) for `device`. Empty for a message data_port_layout refuses, a response register missing or present
// against the response length, a vector message whose execution size is not its channel count, or a split payload before Gen9 or for a
// message without data registers.
[[nodiscard]] Optional<Instruction> build_data_port_send(const DeviceTraits& device, const DataPortSend& send);

}  // namespace hardware::intel_eu
