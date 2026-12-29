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

#pragma once

// The fetch shader of a vertex layout (docs/Hardware/AMD/R600R700.md 11.10 "Fetch shader convention", 11.7 resource slots, 11.14
// vertex formats): the vertex program calls it with CALL_FS; it reads the vertex index from R0.x and the instance index from R0.w,
// fetches attribute i into R(i + 1) from vertex buffer b through BUFFER_ID 160 + b (resource slot 320 + b), and ends with RET.
// An instance divisor above 1 is an unsigned multiply-high of R0.w with the literal 2^32 / divisor + 1 into R(i + 1).x first.
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kFetchShaderBufferBase = 160;   // BUFFER_ID of vertex buffer 0 (slot 320, the FS range)
inline constexpr uint32_t kMaxVertexBuffers = 16;         // slots 320..335
inline constexpr uint32_t kMaxVertexElements = 32;

struct AmdR600VertexElement {
  AmdR600FormatId format = 0;
  uint8_t buffer = 0;              // vertex buffer 0..15
  uint16_t offset = 0;             // byte offset in the vertex (the 16-bit OFFSET field)
  uint32_t instance_divisor = 0;   // 0: per vertex; 1: per instance; n: every n instances
};

// Builds the fetch shader into `out`. BadOperand: too many elements, a buffer past 15, or a format vertex fetch cannot read.
[[nodiscard]] AmdR600AsmStatus build_fetch_shader(const AmdR600Chip& chip, ArrayView<const AmdR600VertexElement> elements, bool big_endian,
                                                  allocators::IAllocator& allocator, List<uint32_t>& out, AmdR600ProgramInfo* info);

// The literal of a divisor (2^32 / divisor + 1); 0 for divisors 0 and 1, which need no multiply.
uint32_t instance_divisor_literal(uint32_t divisor);

}  // namespace hardware::amd_r600
