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

// Bindless thread dispatch (SFID 7) and trace ray (SFID 8), Gen12.5 and later (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.9; checklist
// item G12): the 32-bit descriptors and their lengths, the source 0 set-up code of both messages, the per-channel trace ray payload, the
// SENDs, and the Xe3P 64-bit descriptors. The memory layouts of the dispatch globals, ray stacks and shader records are ray tracing state
// (XeHPG.md), not instruction set.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

inline bool has_ray_tracing_messages(Generation g) { return g >= Generation::Gen12_5; }

// --- Bindless thread dispatch ----------------------------------------------------------------------------------------------------------

// Bits 17:14 = 1 (spawn), bit 8 = SIMD16, no header, mlen 2 (source 0: the globals register and the stack-ID register), rlen 0.
[[nodiscard]] Optional<Descriptor> btd_spawn_descriptor(Generation g, uint8_t channels);
// Source 1: one 64-bit shader record address per channel, channels x 8 bytes (two registers per 8 channels with 32-byte registers).
[[nodiscard]] Optional<uint8_t> btd_spawn_ex_mlen(Generation g, uint8_t channels);
// Source 0: register 0 zero except DW0/DW1 = the dispatch globals address (low and high doublewords: immediates or GRF scalars), or DW0 = 1
// for a stack ID release; register 1 = a copy of r1 (the stack IDs of the channels as words). `header` is the first of the two registers.
[[nodiscard]] Optional<InstructionSequence> btd_header_code(const DeviceTraits& device, const Operand& header, const Operand& globals_low,
                                                            const Operand& globals_high, bool stack_id_release);
// The SEND: `header` = source 0, `records` = source 1 (shader record addresses), execution size = `channels`.
[[nodiscard]] Optional<Instruction> build_btd_spawn(const DeviceTraits& device, const Operand& header, const Operand& records, uint8_t channels);

// --- Trace ray -----------------------------------------------------------------------------------------------------------------------

// Bits 17:14 = 0, bit 8 = SIMD16, the header bit 0 (source 0 acts as one but is not declared), mlen 1, rlen 0.
[[nodiscard]] Optional<Descriptor> trace_ray_descriptor(Generation g, uint8_t channels);
// Source 1: one doubleword per channel.
[[nodiscard]] Optional<uint8_t> trace_ray_ex_mlen(Generation g, uint8_t channels);
// The offset to the second copy of the dispatch globals that the upper 16 channels of a SIMD32 kernel use: the structure size rounded up to
// 64 bytes. Empty when the rounding overflows.
[[nodiscard]] Optional<uint32_t> trace_ray_upper_half_globals_offset(uint32_t globals_size);
// Source 0 (one register, zero otherwise): DW0/DW1 = the dispatch globals address of this half, DW4 = 1 for a synchronous trace.
[[nodiscard]] Optional<InstructionSequence> trace_ray_header_code(const DeviceTraits& device, const Operand& header, const Operand& globals_low,
                                                                  const Operand& globals_high, bool synchronous);
// A channel's source 1 doubleword: BVH level in bits 7:0, the trace ray control (enums::kRtTraceRay*, 0 to 3) in bits 10:8 and, for an
// asynchronous trace, the stack ID in bits 26:16 (27:16 from Xe2). A synchronous trace takes no stack ID (the hardware derives it). Empty
// out of range.
[[nodiscard]] Optional<uint32_t> trace_ray_payload_dword(Generation g, uint32_t bvh_level, uint32_t control, uint32_t stack_id, bool synchronous);
// The same for all channels at run time: asynchronous AND dst:UD, stack_ids:UW, mask; SHL dst, dst, 16; OR dst, dst, level | control << 8;
// synchronous MOV dst:UD, level | control << 8. `stack_ids` is a GRF of words (r1 of the thread payload), `dst` a GRF; `channels` 8 or 16.
[[nodiscard]] Optional<InstructionSequence> trace_ray_payload_code(const DeviceTraits& device, const Operand& dst, const Operand& stack_ids,
                                                                   uint8_t channels, uint32_t bvh_level, uint32_t control, bool synchronous);
[[nodiscard]] Optional<Instruction> build_trace_ray(const DeviceTraits& device, const Operand& header, const Operand& payload, uint8_t channels);

// --- Xe3P 64-bit descriptors (SENDG; the globals address is indirect descriptor 0) -------------------------------------------------------

// Bindless thread dispatch: bits 3:0 opcode (0 spawn, 1 stack ID release), bits 5:4 = 1. Trace ray: bits 3:0 (0 asynchronous,
// 1 synchronous), bits 5:4 = 0. Empty before Xe3P.
[[nodiscard]] Optional<uint64_t> btd_descriptor64(Generation g, bool stack_id_release);
[[nodiscard]] Optional<uint64_t> trace_ray_descriptor64(Generation g, bool synchronous);
// The inverse: the opcode, or empty for bits outside the fields or another value of bits 5:4.
[[nodiscard]] Optional<bool> parse_btd_descriptor64(uint64_t desc);
[[nodiscard]] Optional<bool> parse_trace_ray_descriptor64(uint64_t desc);

}  // namespace hardware::intel_eu
