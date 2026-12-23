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

// The AVC loop-filter control-data read of G45 and Gen5 (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 2; the rest of checklist
// item G14): the descriptor, its parser, the header and its set-up code, the SEND, the packed 16-doubleword record the bitstream decoder
// writes (2.4) and the expanded 8-register response (2.3), both from the generated IntelEuMediaTables.hpp, and the Gen4 replacement, a
// 16x16 media block read of control data already expanded in memory (1.4).
//
// The data port derives the response's thresholds, clipping values and edge maps from the record itself (2.4, "derives the rest"); this
// unit lays out the message and reads and writes the two layouts, it does not compute what the hardware computes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMediaTables.hpp"

namespace hardware::intel_eu {

using media_tables::LoopFilterRecord;
using media_tables::LoopFilterResponse;

inline constexpr uint32_t kLoopFilterRecordBytes = 64;      // 16 doublewords per macroblock
inline constexpr uint32_t kLoopFilterResponseBytes = 256;   // 8 registers of 32 bytes
inline constexpr uint32_t kLoopFilterResponseRegisters = 8;

// G45 and Gen5 only (original Gen4 has no such message): SFID 4 (data port read), render cache (bits 15:14 = 1), message type 3 in bits
// 13:11, mlen 1, rlen 8, header present on Gen5 (bit 19; G45's descriptor has no such bit). Bits 7:0 the binding table index of the
// control-data buffer. Empty on other generations.
[[nodiscard]] Optional<Descriptor> loop_filter_descriptor(Generation g, uint8_t binding_table_index);
// The binding table index of a loop-filter read descriptor sent to `sfid`. Descriptor bits 10:8 are ignored by the hardware (G45 PRM) and
// accepted with any value; everything else must be the message's. Empty for any other descriptor.
[[nodiscard]] Optional<uint8_t> parse_loop_filter_descriptor(Generation g, uint8_t sfid, uint32_t desc);

// The header: a copy of r0 (DW5 bits 7:0 carry the dispatch ID), DW2 = the global byte offset of the macroblock's record, an immediate
// (a multiple of 16 bytes, the G45 PRM's alignment) or a GRF scalar. Empty on other generations or for a misaligned immediate.
[[nodiscard]] Optional<InstructionSequence> loop_filter_header_code(const DeviceTraits& device, const Operand& header, const Operand& offset);

struct LoopFilterSend {
  uint8_t binding_table_index = 0;
  Operand payload;                   // the header (the GRF of the implied move)
  Operand response;                  // 8 registers
  uint8_t exec_size = 8;             // ignored by the hardware
  uint8_t base_mrf = 0;
};
[[nodiscard]] Optional<Instruction> build_loop_filter_send(const DeviceTraits& device, const LoopFilterSend& send);

// Gen4: the control data already expanded in memory, 64 doublewords per macroblock, read as a 16-byte by 16-row media block through the
// sampler cache into the 8 registers of the 2.3 layout. The header is media_block_header_code's with X and Y the macroblock record's
// origin in the control-data surface (Y + 16 for the bottom macroblock of an MBAFF pair).
[[nodiscard]] MediaBlockMessage loop_filter_expanded_block(uint8_t binding_table_index);

// --- The two layouts (CPU side) ----------------------------------------------------------------------------------------------------------

struct LoopFilterRecordBits {
  uint8_t dword, high, low;
};
struct LoopFilterResponseBytes {
  uint8_t byte, size;
};
[[nodiscard]] Optional<LoopFilterRecordBits> loop_filter_record_field(LoopFilterRecord field);
[[nodiscard]] Optional<LoopFilterResponseBytes> loop_filter_response_field(LoopFilterResponse field);

// Read or write one field of a packed record (at least 64 bytes, doublewords little endian). A write leaves the other bits alone and fails
// for a value wider than the field or a short record; reserved bits are not reachable through these.
[[nodiscard]] Optional<uint32_t> loop_filter_record_get(ConstByteView record, LoopFilterRecord field);
[[nodiscard]] bool loop_filter_record_set(ByteView record, LoopFilterRecord field, uint32_t value);
// Whether a record's reserved bits (DW0 31:24, DW12 31:2, DW13 to DW15) are zero, as the decoder writes them. False for a short record.
[[nodiscard]] bool loop_filter_record_reserved_clear(ConstByteView record);
// One field of the expanded response (at least 256 bytes; 2-byte fields little endian).
[[nodiscard]] Optional<uint32_t> loop_filter_response_get(ConstByteView response, LoopFilterResponse field);
[[nodiscard]] bool loop_filter_response_set(ByteView response, LoopFilterResponse field, uint32_t value);

}  // namespace hardware::intel_eu
