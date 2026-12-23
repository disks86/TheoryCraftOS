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

// Varying and attribute linkage of docs/Hardware/Arm/MaliShaderIsa.md section 11.3: the Valhall IDVS output buffers (varying packing, the
// position FIFO and its extended format, the buffer index of a store, the resource handles and cache hints, which fragment load reads a varying),
// the special varying numbering, the Bifrost conversion rule and the Midgard attribute table selection.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::varying {

// ---- generic varyings (Valhall IDVS)

enum class VaryingType : uint8_t { F32, U32, I32, F16, U16, I16 };
inline uint32_t type_bytes(VaryingType type) { return type <= VaryingType::I32 ? 4 : 2; }

struct VaryingSlot {
  VaryingType type = VaryingType::F32;
  uint8_t components = 4;   // 1 to 4
  uint32_t offset = 0;      // set by pack_varyings: the byte offset in a vertex's varying record
};
inline constexpr uint32_t kMaxVaryingBytes = 4096;   // the packed record stays under this

// Packs the slots in order, each aligned to the next power of two of its size (components x bytes), and returns the record size (the end of the
// last slot). Empty for 0 or more than 4 components, or a total of 4096 bytes or more.
[[nodiscard]] Optional<uint32_t> pack_varyings(ArrayView<VaryingSlot> slots);

// ---- IDVS output buffers

inline constexpr uint32_t kIdvsTable = 61;             // the internal resource table of the IDVS buffers
inline constexpr uint32_t kPositionFifoIndex = 0;
// The varying buffer's index in table 61: 0 up to v11, 1 on v12 and later.
inline uint32_t varying_buffer_index(uint8_t arch) { return arch >= 0xC0 ? 1 : 0; }
// The resource handles (table << 24) | index of the position FIFO and the varying buffer.
inline uint32_t position_fifo_handle() { return kIdvsTable << 24 | kPositionFifoIndex; }
inline uint32_t varying_buffer_handle(uint8_t arch) { return kIdvsTable << 24 | varying_buffer_index(arch); }
// v12 and later can run one program for position and varyings (testing the shader output mask, page 3 index 4); v9 to v11 compile two variants.
inline bool idvs_single_program(uint8_t arch) { return arch >= 0xC0; }

// What a vertex shader writes besides the position.
struct VertexOutputs {
  bool point_size = false, layer = false, viewport = false, other_extended = false;
  bool per_view = false;   // per-view (multiview) outputs
};
// The extended FIFO format is needed for point size, layer, viewport and other extended values, and for per-view outputs.
inline bool needs_extended_fifo(const VertexOutputs& o) { return o.point_size || o.layer || o.viewport || o.other_extended || o.per_view; }

enum class IdvsBuffer : uint8_t { Position, Attribs, Varyings };
// The stride of a buffer's index in units the store addresses: 4 for generic varyings, 4 or 8 (extended) for the position FIFO.
inline uint32_t index_stride(IdvsBuffer buffer, bool extended_fifo) { return buffer == IdvsBuffer::Varyings ? 4 : (extended_fifo ? 8 : 4); }
// What is added to the preloaded internal vertex index (r59) for a store: view_index x stride, plus 4 for the attribs section.
inline uint32_t index_addend(IdvsBuffer buffer, bool extended_fifo, uint32_t view_index) {
  return view_index * index_stride(buffer, extended_fifo) + (buffer == IdvsBuffer::Attribs ? 4 : 0);
}
// The store cache hint (access_store_m of the companion: istream 1, estream 2): ESTREAM for generic varyings, ISTREAM for position and attribs.
inline constexpr uint8_t kAccessIStream = 1, kAccessEStream = 2;
inline uint8_t store_access(IdvsBuffer buffer) { return buffer == IdvsBuffer::Varyings ? kAccessEStream : kAccessIStream; }

// How a fragment shader reads a generic varying: LD_VAR_BUF / LD_VAR_BUF_IMM by byte offset while the offset is below the architecture's limit
// (section 9.7: 256 bytes on v9 and v10, 2048 from v11), otherwise LD_VAR through an attribute descriptor.
enum class FragmentRead : uint8_t { VaryingBuffer, AttributeDescriptor };
inline FragmentRead fragment_read(uint32_t offset, uint8_t arch) {
  return valhall::ld_var_buf_offset_fits(offset, arch) ? FragmentRead::VaryingBuffer : FragmentRead::AttributeDescriptor;
}

// ---- special varyings (Mesa's numbering of the special slots)

enum class SpecialVarying : uint8_t { Position = 1, PointSize = 2, PointCoord = 3, FrontFacing = 4, FragCoord = 5 };

// ---- Bifrost and Midgard

// Bifrost LD_ATTR / ST_CVT conversion between memory and register format: integer to integer or float to float only.
inline bool bifrost_conversion_allowed(bool memory_float, bool register_float) { return memory_float == register_float; }
// Midgard attribute and varying load/store words: index_format bit 0 selects automatic 32-bit conversion, bit 1 the secondary descriptor table
// (varyings), the primary table for attributes.
inline uint8_t midgard_attribute_index_format(bool secondary_table, bool convert) {
  return static_cast<uint8_t>((convert ? 1u : 0u) | (secondary_table ? 2u : 0u));
}

}  // namespace hardware::mali_isa::varying
