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

// The message gateway, SFID 3 (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.8; checklist item G11): the functions of each era (the Gen4
// to Gen5 open, close and forward of the root/child thread model, the Gen7 barrier, IGA's table for Gen7.5 and later with the Gen12.5 and
// Xe2 additions), their descriptors and response lengths, the barrier payload of compute and tessellation-control kernels per generation,
// the wait that follows it, and the Gen4/5 open and forward payloads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

enum class GatewayFunction : uint8_t {
  // Gen4, G45, Gen5 (codes 0 to 2).
  OpenGateway, CloseGateway, ForwardMessage,
  // Gen7 and later (code 4).
  Barrier,
  // Gen7.5 and later (IGA): codes 1, 2, 3, 6; 0 from Gen12.5; 8 to 12 from Xe2.
  SignalEvent, MonitorEvent, MonitorNoEvent, WaitForEvent, EndOfThread,
  SaveBarrierState, RestoreBarrierState, EndOfRestore, RestoreBtdStack, SystemRoutineBarrier,
};
inline constexpr uint32_t kGatewayFunctionCount = 14;

struct GatewayMessage {
  GatewayFunction function = GatewayFunction::Barrier;
  bool active_threads_only = false;   // Xe2 and later barriers: descriptor bit 11
  bool notify = false;                // Gen4/5 forward: descriptor bit 15, the recipient is woken (it waits with WAIT n0)
  constexpr bool operator==(const GatewayMessage&) const = default;
};

// The code of the function in descriptor bits 1:0 (Gen4 to Gen5), 2:0 (Gen7) or 3:0 (Gen7.5 and later). Empty where the generation has
// no such function: Gen6 has none this unit builds (only Mesa's names, no payload in any source), Gen7 the barrier alone.
[[nodiscard]] Optional<uint8_t> gateway_function_code(Generation g, GatewayFunction f);
// Message length 1, no header; the response length of the function (1 for "save barrier state" and "system-routine barrier", 0 otherwise,
// the barrier included: see the status file). Empty as gateway_function_code, or for a flag the function or generation does not have.
[[nodiscard]] Optional<Descriptor> gateway_descriptor(Generation g, const GatewayMessage& m);
// The message a descriptor sends to the gateway; empty for a code or a bit this unit does not build.
[[nodiscard]] Optional<GatewayMessage> parse_gateway_descriptor(Generation g, uint32_t desc);

// The SEND: one payload register, NoMask, eight channels (sixteen from Xe2). `response` must be null except for the Gen4/5 open gateway,
// which the documented kernels give a response register although its descriptor asks for none. Gen4/5 take the payload's GRF through
// the implied move into `base_mrf`.
struct GatewaySend {
  GatewayMessage message;
  Operand payload;
  Operand response = null_operand(Type::UW);
  bool eot = false;                  // Gen5 children end with the forward message itself
  uint8_t base_mrf = 0;
};
[[nodiscard]] Optional<Instruction> build_gateway_send(const DeviceTraits& device, const GatewaySend& send);

// --- Barriers ---------------------------------------------------------------------------------------------------------------------------

enum class BarrierStage : uint8_t { Compute, TessellationControl };
// The payload register (zeros except DW2) from r0.2, per generation:
//   compute: Gen9 r0.2 & 0x8f000000; Gen11 to Gen12.0 r0.2 & 0x7f000000; Gen12.5 and later the barrier ID byte (r0.2 bits 31:24) in
//   DW2 bits 31:24 and 23:16, and on Xe2 and later bit 8 (active threads only);
//   tessellation control: Gen7 ((r0.2 & 0xf000) << 12) | (count << 9) | bit 15; Gen7.5 to Gen9 ((r0.2 & 0x1e000) << 11) | (count << 9) |
//   bit 15; Gen11 and Gen12.0 (r0.2 & 0x7f000000) | (count << 8) | bit 15; Gen12.5 and later as compute, with an instance count of 0 (that form carries none).
// `temp` is a GRF scalar the Gen12.5 form needs (ignored elsewhere). Empty before Gen7, for a compute barrier before Gen9 (the document
// leaves that payload to the caller), for an instance count that does not fit below bit 15 (63 before Gen11, 127 on Gen11 and Gen12.0) or a
// header that is not a GRF at subregister 0.
[[nodiscard]] Optional<InstructionSequence> barrier_payload_code(const DeviceTraits& device, const Operand& header, BarrierStage stage,
                                                                 uint32_t instance_count, const Operand& temp);
// The barrier SEND of `payload` (Gen7 and later).
[[nodiscard]] Optional<Instruction> barrier_send(const DeviceTraits& device, const Operand& payload, bool active_threads_only = false);
// The wait that follows: WAIT n0.0 before Gen12, SYNC.bar null from Gen12. Empty before Gen7.
[[nodiscard]] Optional<Instruction> barrier_wait(const DeviceTraits& device);

// --- Gen4 and Gen5 root/child messages ----------------------------------------------------------------------------------------------

// Open gateway: r0 copied, DW5 = (first register of the window << 21) | (window size code << 8) | r0's dispatch ID (bits 7:0), DW4 bits 15:0 =
// the key (bits 31:16 kept from r0). A window of 2^size_code registers. Empty outside Gen4 to Gen5, for a size code above 7 or a header
// that is not a GRF.
[[nodiscard]] Optional<InstructionSequence> open_gateway_code(const DeviceTraits& device, const Operand& header, uint8_t first_register,
                                                              uint8_t size_code, uint16_t key);
// Forward message: r0 copied, DW0 = the data byte in all four bytes, DW4 = key | (recipient << 16) with the recipient's EU and thread ID from
// a GRF scalar (its low 16 bits), DW5 = (byte offset in the recipient's window << 16) | (length code << 8). `temp` is a GRF scalar. Empty
// outside Gen4 to Gen5, for a byte offset beyond 13 bits or a length code above 7.
[[nodiscard]] Optional<InstructionSequence> forward_message_code(const DeviceTraits& device, const Operand& header, uint8_t data, uint16_t key,
                                                                 const Operand& recipient, uint16_t byte_offset, uint8_t length_code,
                                                                 const Operand& temp);

}  // namespace hardware::intel_eu
