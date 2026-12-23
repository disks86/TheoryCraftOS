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

// The generic parts of a SEND (docs/Hardware/Intel/ExecutionUnitIsa.md sections 11.10 and 11.11.1; checklist items G1 to G4): the 32-bit
// message descriptor and the extended descriptor with their length fields, the SEND instruction of each generation built from them, the
// end-of-thread message, and the r0 header. The bit-level placement of these values in the instruction word is done by the native encoder
// (IntelEuInstruction.hpp, SendFields); the per-function descriptor contents are built by the message builders of the shared functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// A short run of instructions a message builder hands back (header set-up, descriptor arithmetic). Fixed capacity, no allocation: the
// sequences of the shared-function builders are at most kCapacity instructions long.
struct InstructionSequence {
  static constexpr uint32_t kCapacity = 6;
  Instruction items[kCapacity];
  uint32_t count = 0;
  // Appends `inst`; false (and the sequence left as it was) when `inst` is empty or the sequence is full.
  [[nodiscard]] bool push(const Optional<Instruction>& inst) {
    if (!inst.has_value() || count >= kCapacity) [[unlikely]]
      return false;
    items[count++] = inst.value();
    return true;
  }
  ArrayView<const Instruction> view() const { return ArrayView<const Instruction>(items, count); }
};

// Shared function IDs: the generated enums::kSfid* (Gen9 and later names) and enums::kElkSfid* (Gen4 to Gen8 names) of
// IntelEuOpcodeTables.hpp.

// --- The 32-bit message descriptor (11.10.2) -----------------------------------------------------------------------------------------

// Limits of the length fields: mlen 4 bits; rlen 4 bits on Gen4 and 5 bits (up to 16) from Gen5; ex_mlen 4 bits before Xe2, 5 from Xe2.
inline constexpr uint32_t kMaxMessageLength = 15, kMaxResponseLength = 16, kMaxResponseLengthGen4 = 15;
uint32_t max_extended_length(Generation g);

struct Descriptor {
  uint8_t mlen = 0;               // message length in registers (32 bytes before Xe2, 64 from Xe2)
  uint8_t rlen = 0;               // response length in registers
  bool header_present = false;    // Gen5 and later: the first payload register is a header
  uint32_t function_control = 0;  // 16 bits on Gen4/G45, 19 bits (18:0) from Gen5
  // Function bits above the lengths: bits 30:29 from Gen5 (bit 31 is EOT there), bits 31:29 from Gen12 (EOT has its own bit). The sampler
  // keeps its SIMD mode bit 2 (29), its return format (30) and on Xe2 its sixth message type bit (31) here (11.11.2).
  uint8_t high_bits = 0;
  constexpr bool operator==(const Descriptor&) const = default;
};

// The descriptor value for SendFields::desc (without EOT, and on Gen4/G45 without the SFID). Empty when a length, the function control or
// the high bits do not fit the generation's fields, or on Gen4/G45 when a header is requested (that bit does not exist there).
[[nodiscard]] Optional<uint32_t> make_descriptor(Generation g, const Descriptor& d);
// The inverse; bits outside the fields (31 before Gen12, 31:24 on Gen4 and G45) are ignored, as they belong to EOT or the SFID.
Descriptor parse_descriptor(Generation g, uint32_t desc);

// The extended descriptor value for SendFields::ex_desc: ex_mlen in bits 9:6 (10:6 from Xe2) and the function-specific bits 31:12 (or
// 31:11). Empty before Gen9, or when the length or the function bits do not fit.
[[nodiscard]] Optional<uint32_t> make_ex_descriptor(Generation g, uint32_t ex_mlen, uint32_t function_bits);
uint32_t ex_descriptor_length(Generation g, uint32_t ex_desc);

// --- SEND instructions (11.10.1) -------------------------------------------------------------------------------------------------------

// Where the payload comes from: one block, or two blocks on generations with split sends.
struct Payload {
  Operand src0;                   // first payload register (see SendFields for the file per generation)
  Operand src1 = null_operand();  // second block (Gen9 SENDS, Gen12 and later), null for none
  uint8_t ex_mlen = 0;            // length of the second block
};

// The opcode a split send uses on `g`: SENDS before Gen12 (which needs a second block or an extended descriptor), SEND from Gen12.
Mnemonic split_send_opcode(Generation g, bool conditional);

// A SEND (or SENDC) of `exec_size` channels with an immediate descriptor `desc` (from make_descriptor) and immediate extended descriptor
// function bits. It picks the generation's form: SENDS on Gen9 to Gen11 when there is a second block or extended function bits, SEND
// otherwise; the destination is `response` (null when rlen is 0). Empty when the request cannot be expressed on `g` (second block before
// Gen9, extended bits before Gen9, a header on Gen4, lengths out of range).
struct SendRequest {
  uint8_t sfid = 0;
  Descriptor desc;
  uint32_t ex_function_bits = 0;  // extended descriptor bits 31:12 (31:11 from Xe2); 0 for most messages
  Payload payload;
  Operand response = null_operand(Type::UW);
  uint8_t exec_size = 8;
  bool no_mask = false;
  bool conditional = false;       // SENDC (render target writes on Gen6 and later, 11.10.1 rule 5)
  bool eot = false;
  uint8_t base_mrf = 0;           // Gen4, Gen5
};
[[nodiscard]] Optional<Instruction> build_send(const DeviceTraits& device, const SendRequest& request);

// The message and response lengths of a SEND instruction as the hardware sees them: from the descriptor (immediate only; a register
// descriptor is only known at run time and gives an empty result), the extended descriptor or the instruction's length fields.
struct MessageLengths {
  uint32_t mlen = 0, ex_mlen = 0, rlen = 0;
  constexpr bool operator==(const MessageLengths&) const = default;
};
[[nodiscard]] Optional<MessageLengths> message_lengths(Generation g, const Instruction& send);

// The end-of-thread message of compute, task, mesh and bindless shaders (11.10.1 rule 4): a copy of r0 in `payload` (a GRF in the last 16
// registers from Gen7, an MRF on Gen6), mlen 1, no response; to the thread spawner before Gen12.5 (descriptor bit 4, "do not dereference
// URB", before Gen11), to the message gateway from Gen12.5, the gateway's "signal EOT" with SENDG. Empty before Gen6 (the Gen4/5 threads
// end through their URB write or thread spawner message, 11.12) or when the payload is not a register the generation allows.
[[nodiscard]] Optional<Instruction> end_of_thread(const DeviceTraits& device, const Operand& payload, bool use_sendg = false);

// Whether the payload of an EOT message lies in the last 16 registers (11.10.1 rule 4; Gen6 and later). Messages without EOT pass.
[[nodiscard]] bool eot_payload_ok(const DeviceTraits& device, const Instruction& send);

// --- The r0 header (11.11.1) -------------------------------------------------------------------------------------------------------------

namespace r0 {
// Doubleword indices and masks of the r0 fields the instruction set uses.
inline constexpr uint32_t kSamplerStateDword = 3, kBindingTableDword = 4, kScratchDword = 5;
inline constexpr uint32_t kSamplerStatePointerMask = 0xFFFFFFE0u;   // bits 31:5 (bits 4:0 hold other data)
inline constexpr uint32_t kBindlessShaderTypeMask = 0x0000000Fu;    // ray tracing shaders: bits 3:0 of r0.3
inline constexpr uint32_t kBindingTablePointerMask = 0xFFFFFFE0u;   // bits 31:5
inline constexpr uint32_t kScratchPointerMask = 0xFFFFFC00u;        // bits 31:10
inline constexpr uint32_t kFftidMask = 0x000003FFu;                 // bits 9:0
inline constexpr uint32_t kFftidMaskGen4Gs = 0x000000FFu;           // Gen4 to Gen6 fixed-function GS kernels: bits 7:0
inline constexpr uint32_t kFrontFacingBitGen6 = 1u << 15;           // r0.0 bit 15, back-facing, fragment shaders before Gen12
}  // namespace r0

// The instruction that starts a message header as a copy of r0: MOV header:UD, r0<8;8,1>:UD (one whole register: 8 channels before Xe2,
// 16 from Xe2), NoMask. `header` is a GRF (an MRF on Gen4 to Gen6).
[[nodiscard]] Optional<Instruction> copy_r0_header(const DeviceTraits& device, const Operand& header);
// Gen11 and later: a header of zeros instead, without a dependency on r0 (MOV header:UD, 0:UD). Empty before Gen11.
[[nodiscard]] Optional<Instruction> zero_header(const DeviceTraits& device, const Operand& header);
// The instruction that patches one doubleword of a header: MOV header.dword:UD, value:UD, execution size 1, NoMask.
[[nodiscard]] Optional<Instruction> set_header_dword(const DeviceTraits& device, const Operand& header, uint32_t dword, uint32_t value);
// An AND that keeps only the masked bits of a header doubleword (for example the scratch pointer of r0.5 without FFTID).
[[nodiscard]] Optional<Instruction> mask_header_dword(const DeviceTraits& device, const Operand& header, uint32_t dword, uint32_t mask);

}  // namespace hardware::intel_eu
