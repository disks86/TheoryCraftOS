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

// The vertex prolog of the AGX shader backend (Agx.md 11.9, "Vertex prolog to main shader"): the code placed in front of a vertex
// program compiled by AgxShaderBackend, which fetches every vertex attribute from memory and leaves component c of attribute a in the
// 32-bit register r(8 + 4a + c), as the main program expects.
//
// Uniforms (16-bit units) for n attributes, as the convention lays them out: the 64-bit base address of attribute a at u(4a), its 32-bit
// clamp at u(4n + 2a), the base vertex at u(6n), the base instance at u(6n + 2), the draw id at u(6n + 4). The base address is that of
// element 0 of the attribute (the buffer's address plus the attribute's offset); the clamp is the last element that may be read: an
// element past it reads the clamp's element instead (robust buffer access without a fault).
//
// The element of an attribute is the vertex id r5 for a per-vertex attribute, r6 / divisor + base instance for a per-instance one, and
// the base instance for a divisor of 0 (every instance reads the same element). The address is base + element * stride, computed in
// 64 bits, so a stride and an element of 32 bits each never wrap.
//
// The loads take the raw components (formats i8, i16, i32 of the load instruction, Agx.Opcodes.md `format`) and the conversion to the
// attribute's type is done in the ALU: unsigned and signed integers are widened with shifts (which leave no doubt about how a 16-bit
// register is extended), normalised values converted and scaled (snorm clamped to -1), scaled values converted, half floats widened by
// an fp16 operand. Missing components read 0, 0, 0 and 1 (1.0 for float, normalised and scaled types). At most 8 loads are outstanding
// before a `wait` (Agx.md 11.9), and no loaded register is read before its wait.
//
// The prolog has no branches and does not end the program: the main program follows it. It writes only the attribute registers and
// scratch registers above them (which the main program may then reuse); r0, r1, r5 and r6 are preserved.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

enum class AgxAttributeType : uint8_t { Float, Unorm, Snorm, Uscaled, Sscaled, Uint, Sint };

// One attribute's format: `bits` per component is 8, 16 or 32, or 10 for the packed 10:10:10:2 formats (components = 4, one 32-bit word,
// x in bits 0..9, y 10..19, z 20..29, w 30..31). Float takes 16 (half) or 32 bits.
struct AgxVertexAttribute {
  bool enabled = false;
  AgxAttributeType type = AgxAttributeType::Float;
  uint8_t bits = 32;
  uint8_t components = 4;      // 1..4
  bool per_instance = false;
  uint32_t divisor = 1;        // per-instance: instances per element (0: every instance reads the base instance's element)
  uint32_t stride = 0;         // bytes between elements; a multiple of the component size (4 for the packed formats)
};

struct AgxVertexPrologKey {
  uint32_t attribute_count = 0;   // n of the convention: the main program's kAgxTargetAttributeCount
  AgxVertexAttribute attributes[kAgxMaxAttributes];
};

// The uniform halves the prolog reads for n attributes (the convention block of the vertex program).
constexpr uint32_t agx_vertex_prolog_uniform_halves(uint32_t attributes) { return 6 * attributes + 5; }

// Bytes of one element of `attribute` (0 when its format is not one of the above).
[[nodiscard]] uint32_t agx_vertex_attribute_bytes(const AgxVertexAttribute& attribute);

// Appends the prolog for `key` to `code` (which is then followed by the main program). BadArgument: more than kAgxMaxAttributes
// attributes, a format outside the list above, a stride that is not a multiple of the component size. OutOfMemory when the code does not
// fit. `*general_halves` gets the registers the prolog uses, to merge with the main program's count.
[[nodiscard]] gpu::ShaderError agx_vertex_prolog(const AgxVertexPrologKey& key, ByteBuffer& code, uint32_t* general_halves, const char** message);

}  // namespace hardware::agx
