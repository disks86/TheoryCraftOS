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

// Host test of the varying linkage helpers (MaliIsaVarying.*) against docs/Hardware/Arm/MaliShaderIsa.md section 11.3: varying packing (power-of-two
// alignment, the 4096-byte limit, every type and component count), the IDVS buffers (table 61, the varying buffer index by architecture, strides,
// the attribs offset, the cache hints against the companion's enumeration), the extended FIFO, the fragment read path, the special varying numbers
// and the Bifrost and Midgard rules.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaVarying.hpp"

using namespace hardware::mali_isa;
using namespace hardware::mali_isa::varying;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_packing() {
  // vec3 f32 (12 bytes, aligned 16), f32 (4, aligned 4), vec2 f16 (4), vec3 f16 (6, aligned 8), vec4 i32 (16, aligned 16).
  VaryingSlot slots[5] = {{VaryingType::F32, 3, 0}, {VaryingType::F32, 1, 0}, {VaryingType::F16, 2, 0}, {VaryingType::I16, 3, 0}, {VaryingType::I32, 4, 0}};
  const Optional<uint32_t> size = pack_varyings(ArrayView<VaryingSlot>(slots, 5));
  CHECK(size.value_or(0) == 48);
  CHECK(slots[0].offset == 0 && slots[1].offset == 12 && slots[2].offset == 16 && slots[3].offset == 24 && slots[4].offset == 32);
  // Every type and count: size = components x bytes, aligned to its power of two.
  const VaryingType types[6] = {VaryingType::F32, VaryingType::U32, VaryingType::I32, VaryingType::F16, VaryingType::U16, VaryingType::I16};
  for (VaryingType t : types) {
    for (uint8_t c = 1; c <= 4; ++c) {
      VaryingSlot pair[2] = {{VaryingType::F16, 1, 0}, {t, c, 0}};
      const uint32_t bytes = c * type_bytes(t);
      uint32_t align = 1;
      while (align < bytes) align <<= 1;
      CHECK(pack_varyings(ArrayView<VaryingSlot>(pair, 2)).value_or(0) == align + bytes && pair[1].offset == align);
    }
  }
  CHECK(type_bytes(VaryingType::U32) == 4 && type_bytes(VaryingType::U16) == 2);
  // Refusals.
  VaryingSlot zero[1] = {{VaryingType::F32, 0, 0}};
  CHECK(!pack_varyings(ArrayView<VaryingSlot>(zero, 1)).has_value());
  VaryingSlot five[1] = {{VaryingType::F32, 5, 0}};
  CHECK(!pack_varyings(ArrayView<VaryingSlot>(five, 1)).has_value());
  // 255 vec4 f32 = 4080 bytes fit; one more 16 bytes reaches 4096.
  VaryingSlot many[256];
  for (VaryingSlot& s : many) s = VaryingSlot{VaryingType::F32, 4, 0};
  CHECK(pack_varyings(ArrayView<VaryingSlot>(many, 255)).value_or(0) == 4080 && many[254].offset == 4064);
  CHECK(!pack_varyings(ArrayView<VaryingSlot>(many, 256)).has_value());
  many[255] = VaryingSlot{VaryingType::F32, 3, 0};
  CHECK(pack_varyings(ArrayView<VaryingSlot>(many, 256)).value_or(0) == 4092);
  CHECK(pack_varyings(ArrayView<VaryingSlot>()).value_or(1) == 0);
}

void test_idvs() {
  CHECK(varying_buffer_index(0x90) == 0 && varying_buffer_index(0xB0) == 0 && varying_buffer_index(0xC0) == 1 && varying_buffer_index(0xE0) == 1);
  CHECK(position_fifo_handle() == (61u << 24) && varying_buffer_handle(0xA0) == (61u << 24) && varying_buffer_handle(0xD0) == (61u << 24 | 1));
  // The handles are those valhall::resource_handle() builds.
  CHECK(valhall::resource_handle(61, 1).value_or(0) == varying_buffer_handle(0xC0));
  CHECK(!idvs_single_program(0xB0) && idvs_single_program(0xC0));
  VertexOutputs o;
  CHECK(!needs_extended_fifo(o));
  o.point_size = true;
  CHECK(needs_extended_fifo(o));
  o = VertexOutputs{};
  o.per_view = true;
  CHECK(needs_extended_fifo(o));
  o = VertexOutputs{};
  o.layer = true;
  CHECK(needs_extended_fifo(o));
  CHECK(index_stride(IdvsBuffer::Varyings, true) == 4 && index_stride(IdvsBuffer::Position, false) == 4 && index_stride(IdvsBuffer::Position, true) == 8);
  CHECK(index_addend(IdvsBuffer::Position, false, 0) == 0 && index_addend(IdvsBuffer::Attribs, false, 0) == 4 && index_addend(IdvsBuffer::Attribs, true, 2) == 20);
  CHECK(index_addend(IdvsBuffer::Varyings, true, 3) == 12);
  CHECK(store_access(IdvsBuffer::Varyings) == kAccessEStream && store_access(IdvsBuffer::Position) == kAccessIStream &&
        store_access(IdvsBuffer::Attribs) == kAccessIStream);
  CHECK(kAccessIStream == 1 && kAccessEStream == 2);   // access_store_m: istream=1, estream=2
  CHECK(fragment_read(255, 0x90) == FragmentRead::VaryingBuffer && fragment_read(256, 0xA0) == FragmentRead::AttributeDescriptor);
  CHECK(fragment_read(2047, 0xB0) == FragmentRead::VaryingBuffer && fragment_read(2048, 0xE0) == FragmentRead::AttributeDescriptor);
}

void test_other() {
  CHECK(static_cast<uint8_t>(SpecialVarying::Position) == 1 && static_cast<uint8_t>(SpecialVarying::PointSize) == 2 &&
        static_cast<uint8_t>(SpecialVarying::PointCoord) == 3 && static_cast<uint8_t>(SpecialVarying::FrontFacing) == 4 &&
        static_cast<uint8_t>(SpecialVarying::FragCoord) == 5);
  CHECK(bifrost_conversion_allowed(true, true) && bifrost_conversion_allowed(false, false) && !bifrost_conversion_allowed(true, false) &&
        !bifrost_conversion_allowed(false, true));
  CHECK(midgard_attribute_index_format(false, false) == 0 && midgard_attribute_index_format(false, true) == 1 && midgard_attribute_index_format(true, false) == 2 &&
        midgard_attribute_index_format(true, true) == 3);
}

}  // namespace

int main() {
  test_packing();
  test_idvs();
  test_other();
  if (g_failed != 0) {
    printf("MaliIsaVaryingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaVaryingTest: all passed\n");
  return 0;
}
