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

// Media block read and write (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 1; part of checklist item G14): the descriptor of each
// generation from Gen4 to Gen12.0 with its shared function, read cache and write commit, the field-access bits 10:8, the row pitch and
// the lengths of a block, the parser, the header and its set-up code, and the SEND.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

// Bits 10:8: the surface state's vertical line stride, or an override (bit 10) with stride (bit 9) and offset (bit 8).
enum class MediaFieldAccess : uint8_t { Surface, Frame, TopField, BottomField };
// Where a read goes. Gen4 and Gen5 name it in bits 15:14 of the data port read (render cache 1, sampler cache 2, and on Gen5 the sampler
// cache field mode 3); Gen6 and Gen7 read through the sampler cache (SFID 4); Gen7.5 and Gen8 through the sampler cache or data cache 1
// (SFID 12); Gen9 and later through data cache 1. Writes go to SFID 5 up to Gen7 and to data cache 1 from Gen7.5.
enum class MediaReadPath : uint8_t { RenderCache, SamplerCache, SamplerCacheFieldMode, DataCache1 };

struct MediaBlockMessage {
  bool write = false;
  uint8_t binding_table_index = 0;
  MediaFieldAccess field = MediaFieldAccess::Surface;
  uint8_t width = 16;                // bytes, 1 to 64 (1 to 32 on Gen4 to Gen5)
  uint8_t height = 1;                // rows, up to the limit of the width's pitch
  MediaReadPath path = MediaReadPath::SamplerCache;   // reads only; writes keep the default
  bool commit = false;               // Gen4 and Gen5 writes: bit 15, one response register
  constexpr bool operator==(const MediaBlockMessage&) const = default;
};

// The register pitch of a row (the next power of two not below the width, at least 4) and the most rows a block of that width can have
// (256 bytes in all). Empty for a width of 0 or above 64.
[[nodiscard]] Optional<uint32_t> media_block_pitch(uint32_t width);
[[nodiscard]] Optional<uint32_t> media_block_max_height(uint32_t width);
// The registers a block's rows occupy: ceil(height x pitch / 32).
[[nodiscard]] Optional<uint32_t> media_block_registers(uint32_t width, uint32_t height);

struct MediaBlockRoute {
  uint8_t sfid = 0;
  uint8_t message_type = 0;
};
// Empty outside Gen4 to Gen12.0, for a path the generation has no media block message on, a width or height out of range, a Gen4/5 write
// width (or Gen4 read width) not a multiple of 4, commit outside Gen4/5 writes, the sampler cache field mode outside Gen5 or with a field
// access whose stride is not 1 (Surface is allowed: the surface state's stride is not known here).
[[nodiscard]] Optional<MediaBlockRoute> media_block_route(Generation g, const MediaBlockMessage& m);
// Header present (Gen5 and later), mlen 1 (read) or 1 + registers (write), rlen registers (read) or the commit.
[[nodiscard]] Optional<Descriptor> media_block_descriptor(Generation g, const MediaBlockMessage& m);
// The message of a descriptor sent to `sfid`. The block's width and height are in the header, not the descriptor: the parser returns
// width 16 and the height whose register count matches the response (read) or message length (write), the smallest such height.
[[nodiscard]] Optional<MediaBlockMessage> parse_media_block_descriptor(Generation g, uint8_t sfid, uint32_t desc);

// Header DW2: bits 15:0 width - 1, bits 31:16 height - 1.
[[nodiscard]] Optional<uint32_t> media_block_header_dw2(const MediaBlockMessage& m);
// The header: a copy of r0 (so that DW5 carries the dispatch ID in bits 7:0), DW0 = the X offset in bytes, DW1 = the Y offset in rows
// (immediates or GRF scalars; signed), DW2 = the block size. An immediate X offset of a write must be a multiple of 4 bytes.
[[nodiscard]] Optional<InstructionSequence> media_block_header_code(const DeviceTraits& device, const MediaBlockMessage& m, const Operand& header,
                                                                    const Operand& x, const Operand& y);

struct MediaBlockSend {
  MediaBlockMessage message;
  Operand payload;                   // the header (Gen4/5: the GRF of the implied move; Gen6: an MRF)
  Operand response = null_operand(Type::UW);
  uint8_t exec_size = 8;             // ignored by the hardware (G45 PRM)
  uint8_t base_mrf = 0;              // Gen4 and Gen5
};
[[nodiscard]] Optional<Instruction> build_media_block_send(const DeviceTraits& device, const MediaBlockSend& send);

}  // namespace hardware::intel_eu
