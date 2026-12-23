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

// The generated method and format tables (Nv50Methods.hpp from docs/Hardware/Nvidia/NV50Tesla.Methods.md and .Formats.md) and the
// method lookup. The expected values are read off the document's rows by hand: array members with their element, the array head row
// that is no method itself, the GP_RESULT_MAP / POLYGON_OFFSET_CLAMP overlap, chip-tagged methods, the common methods behind every
// class, gaps, misaligned and out-of-range offsets; fields with their encode/decode and the TIC/TSC values. Then every row of every
// class is checked to be found again at each of its elements.
#include <string.h>
#include <initializer_list>
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50MethodTable.hpp"

using namespace hardware::nv_nv50;
using C = Nv50MethodClass;
using T = Nv50ChipTag;

namespace {

bool is(const Optional<Nv50MethodInfo>& info, const char* name, uint32_t element = 0) {
  return info.has_value() && strcmp(info.value().row->name, name) == 0 && info.value().element == element;
}

void constants() {
  // 3D rows 0x0200-0x0214 + i*0x20, i<8 (the RT head row).
  static_assert(mthd_d3::RT_ADDRESS_HIGH == 0x0200 && mthd_d3::RT_TILE_MODE == 0x020c && mthd_d3::RT_UNK14 == 0x0214);
  static_assert(mthd_d3::RT_TILE_MODE_ARRAY_COUNT == 8 && mthd_d3::RT_TILE_MODE_ARRAY_STRIDE == 0x20);
  static_assert(mthd_d3::RT_TILE_MODE_Y.lo == 4 && mthd_d3::RT_TILE_MODE_Y.width == 4);
  static_assert(mthd_d3::DMA_COLOR == 0x01c0 && mthd_d3::DMA_COLOR_ARRAY_COUNT == 8 && mthd_d3::DMA_COLOR_ARRAY_STRIDE == 4);
  static_assert(mthd_d3::VERTEX_ARRAY_FETCH == 0x0900 && mthd_d3::VERTEX_ARRAY_FETCH_STRIDE.lo == 0 &&
                mthd_d3::VERTEX_ARRAY_FETCH_STRIDE.width == 12 && mthd_d3::VERTEX_ARRAY_FETCH_ENABLE.lo == 29 &&
                mthd_d3::VERTEX_ARRAY_FETCH_ENABLE.width == 1);
  static_assert(mthd_d3::POLYGON_MODE_FRONT == 0x0dac && mthd_d3::POLYGON_MODE_FRONT_FILL == 0x1b02);
  static_assert(mthd_d3::PRIMITIVE_ID == 0x111c && mthd_d3::VERTEX_ID_BASE == 0x1118);
  static_assert(mthd_d3::QUERY_GET == 0x1b0c && mthd_d3::QUERY_GET_UNIT.lo == 12 && mthd_d3::QUERY_GET_UNIT.width == 4 &&
                mthd_d3::QUERY_GET_UNIT_PROP == 0xa && mthd_d3::QUERY_GET_SHORT.lo == 28);
  static_assert(mthd_d3::VTX_ATTR_DEFINE_TYPE_FLOAT == 7 && mthd_d3::VTX_ATTR_DEFINE_SIZE.lo == 12);
  // GP_RESULT_MAP is i<33 in the document, but its 33rd element is POLYGON_OFFSET_CLAMP: cut to 32.
  static_assert(mthd_d3::GP_RESULT_MAP == 0x17fc && mthd_d3::GP_RESULT_MAP_ARRAY_COUNT == 32 && mthd_d3::POLYGON_OFFSET_CLAMP == 0x187c);
  // M2MF, 2D, compute, common.
  static_assert(mthd_m2mf::DMA_BUFFER_IN == 0x0184 && mthd_m2mf::TILING_DEPTH_IN == 0x0210);
  static_assert(mthd_d2::DST_BLOCK_DIMENSIONS == 0x0208 && mthd_d2::DST_BLOCK_DIMENSIONS_DEPTH.lo == 8);
  static_assert(mthd_compute::DMA_CODE_CB == 0x01c0 && mthd_compute::TEX_MISC == 0x03e8);
  static_assert(mthd_common::SEMAPHORE_TRIGGER == 0x001c && mthd_common::NOTIFY == 0x0104);
  // Formats.
  static_assert(fmt::SURFACE_FORMAT_RGBA32_FLOAT == 0xc0 && fmt::SURFACE_FORMAT_BITMAP == 0x1c);
  static_assert(fmt::BLEND_FACTOR_ZERO == 0x4000 && fmt::BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA == 0xc903);
  static_assert(fmt::TIC_BYTES == 0x20 && fmt::TSC_BYTES == 0x20);
  static_assert(fmt::TIC_2_TEXTURE_TYPE.lo == 14 && fmt::TIC_2_TEXTURE_TYPE.width == 4 && fmt::TIC_2_TEXTURE_TYPE_TWO_D_ARRAY == 5);
  static_assert(fmt::TIC_2_NORMALIZED_COORDS.lo == 31 && fmt::TIC_0_COMPONENTS_SIZES_Z16 == 0x3a && fmt::TIC_0_COMPONENTS_SIZES_DXT1 == 0x24);
  static_assert(fmt::TIC_0_COMPONENTS_SIZES.width == 6 && fmt::TIC_0_W_SOURCE.lo == 27 && fmt::TIC_0_W_SOURCE.width == 3);
  static_assert(fmt::TIC_7 == 0x1c && fmt::TIC_7_G84 == 0x1c && fmt::TIC_7_G84_MULTI_SAMPLE_COUNT_V4X2 == 3);
  static_assert(fmt::TSC_1_MIP_FILTER_LINEAR == 3 && fmt::TSC_1_MIP_LOD_BIAS.lo == 12 && fmt::TSC_1_MIP_LOD_BIAS.width == 13);
  static_assert(fmt::TSC_0_DEPTH_COMPARE_FUNC_ALWAYS == 7 && fmt::TSC_WRAP_CLAMP_TO_EDGE == 2);
}

void fields() {
  constexpr Nv50Field f = mthd_d3::VERTEX_ARRAY_FETCH_STRIDE;
  static_assert(f.mask() == 0xfff && f.encode(0x40) == 0x40 && f.decode(0x20000040u) == 0x40);
  CHECK(f.fits(0xfff) && !f.fits(0x1000));
  CHECK(f.encode(0x1234) == 0x234);   // bits outside the field are dropped
  constexpr Nv50Field type = fmt::TIC_2_TEXTURE_TYPE;
  static_assert(type.mask() == 0x3c000 && type.encode(5) == (5u << 14));
  CHECK(type.decode(type.encode(fmt::TIC_2_TEXTURE_TYPE_CUBE_ARRAY)) == 8);
  constexpr Nv50Field whole = fmt::TIC_1_OFFSET_LOWER;
  static_assert(whole.lo == 0 && whole.width == 32 && whole.mask() == 0xffffffffu && whole.fits(0xffffffffu));
  constexpr Nv50Field bit = mthd_d3::VERTEX_ARRAY_FETCH_ENABLE;
  static_assert(bit.mask() == (1u << 29) && bit.encode(1) == (1u << 29));
  // A TIC word built from the fields: 2D array, block linear, normalized.
  const uint32_t tic2 = fmt::TIC_2_TEXTURE_TYPE.encode(fmt::TIC_2_TEXTURE_TYPE_TWO_D_ARRAY) |
                        fmt::TIC_2_LAYOUT.encode(fmt::TIC_2_LAYOUT_BLOCKLINEAR) | fmt::TIC_2_NORMALIZED_COORDS.encode(1) |
                        fmt::TIC_2_OFFSET_UPPER.encode(0x12);
  CHECK(tic2 == ((5u << 14) | (1u << 31) | 0x12));
}

void lookups() {
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x0200), "RT_ADDRESS_HIGH", 0));
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x020c + 3 * 0x20), "RT_TILE_MODE", 3));
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x0214 + 7 * 0x20), "RT_UNK14", 7));
  CHECK(!nv50_method_lookup(C::ThreeD, T::All, 0x0218).has_value());           // between the members of an element
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x01dc), "DMA_COLOR", 7));
  CHECK(!nv50_method_lookup(C::ThreeD, T::Gt215, 0x01b0).has_value());         // a gap
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x1878), "GP_RESULT_MAP", 31));
  CHECK(is(nv50_method_lookup(C::ThreeD, T::All, 0x187c), "POLYGON_OFFSET_CLAMP"));
  // Chip tags: PRIMITIVE_ID [NV84+], VTX_ATTR_DEFINE [NVA0+].
  CHECK(!nv50_method_lookup(C::ThreeD, T::All, 0x111c).has_value());
  CHECK(is(nv50_method_lookup(C::ThreeD, T::G84, 0x111c), "PRIMITIVE_ID"));
  CHECK(!nv50_method_lookup(C::ThreeD, T::G84, 0x114c).has_value());
  CHECK(is(nv50_method_lookup(C::ThreeD, T::Gt200, 0x114c), "VTX_ATTR_DEFINE"));
  CHECK(is(nv50_method_lookup(C::ThreeD, T::Gt215, 0x114c), "VTX_ATTR_DEFINE"));
  // The common methods behind every class.
  Optional<Nv50MethodInfo> common = nv50_method_lookup(C::TwoD, T::G84, 0x0010);
  CHECK(is(common, "SEMAPHORE_ADDRESS_HIGH") && common.value().common);
  CHECK(is(nv50_method_lookup(C::M2mf, T::All, 0x0000), "OBJECT"));
  CHECK(!nv50_method_lookup(C::Compute, T::Gt200, 0x0120).has_value());
  CHECK(is(nv50_method_lookup(C::Compute, T::Gt215, 0x0120), "UNK0120"));
  CHECK(!nv50_method_lookup(C::ThreeD, T::All, 0x0004).has_value());
  // The class's own method, not the common one.
  Optional<Nv50MethodInfo> own = nv50_method_lookup(C::M2mf, T::All, 0x0184);
  CHECK(is(own, "DMA_BUFFER_IN") && !own.value().common);
  // Same name, other offsets per class.
  CHECK(is(nv50_method_lookup(C::ThreeD, T::Gt200, 0x1664), "TEX_MISC"));
  CHECK(!nv50_method_lookup(C::Compute, T::Gt200, 0x03e8).has_value());
  CHECK(is(nv50_method_lookup(C::Compute, T::Gt215, 0x03e8), "TEX_MISC"));
  // Misaligned and out of range (the method header's 11 bits reach 0x1ffc).
  CHECK(!nv50_method_lookup(C::ThreeD, T::Gt215, 0x0202).has_value());
  CHECK(!nv50_method_lookup(C::ThreeD, T::Gt215, 0x2000).has_value());
  CHECK(!nv50_method_lookup(C::ThreeD, T::Gt215, 0xfffffffcu).has_value());
}

void every_row() {
  uint32_t rows = 0, methods = 0;
  for (C cls : {C::Common, C::ThreeD, C::TwoD, C::M2mf, C::Compute}) {
    const ArrayView<const Nv50MethodRow> table = nv50_method_rows(cls);
    CHECK(!table.empty());
    for (const Nv50MethodRow& row : table) {
      ++rows;
      CHECK(row.count >= 1 && (row.count == 1 || row.stride != 0) && row.offset % 4 == 0);
      for (uint32_t i = 0; i < row.count; ++i) {
        ++methods;
        const uint32_t m = row.offset + i * row.stride;
        CHECK(m <= 0x1ffc);
        Optional<Nv50MethodInfo> info = nv50_method_lookup(cls, row.since, m);
        CHECK(info.has_value() && info.value().row == &row && info.value().element == i);
        // Not there before the row's chip.
        if (row.since != T::All) {
          Optional<Nv50MethodInfo> before = nv50_method_lookup(cls, static_cast<T>(static_cast<uint8_t>(row.since) - 1), m);
          CHECK(!before.has_value() || before.value().row != &row);
        }
      }
    }
  }
  // The generator's counts (rows of the five classes, expanded methods).
  CHECK(rows == 18 + 414 + 95 + 27 + 110);
  CHECK(methods == 18 + 1738 + 363 + 27 + 292);
}

void chips() {
  using nv50test::chip;
  CHECK(nv50_chip_tag(chip(0x50)) == T::All);
  for (uint16_t c : {0x84, 0x86, 0x92, 0x94, 0x96, 0x98}) CHECK(nv50_chip_tag(chip(c)) == T::G84);
  for (uint16_t c : {0xa0, 0xaa, 0xac}) CHECK(nv50_chip_tag(chip(c)) == T::Gt200);
  for (uint16_t c : {0xa3, 0xa5, 0xa8, 0xaf}) CHECK(nv50_chip_tag(chip(c)) == T::Gt215);
  for (uint16_t c : nv50test::kChipsets) {
    const Nv50Chip ch = chip(c);
    CHECK(nv50_method_class(ch, ch.row->class_3d).value_or(C::Common) == C::ThreeD);
    CHECK(nv50_method_class(ch, 0x502d).value_or(C::Common) == C::TwoD);
    CHECK(nv50_method_class(ch, 0x5039).value_or(C::Common) == C::M2mf);
    CHECK(nv50_method_class(ch, 0x50c0).value_or(C::Common) == C::Compute);
    CHECK(nv50_method_class(ch, 0x85c0).has_value() == ch.gt215_family);
    CHECK(!nv50_method_class(ch, 0x74c1).has_value() && !nv50_method_class(ch, 0).has_value());
  }
  // The 3D class of another chip is not this chip's.
  CHECK(!nv50_method_class(chip(0x50), 0x8297).has_value());
  Nv50Chip none;
  CHECK(!nv50_method_class(none, 0x5097).has_value());
}

}  // namespace

int main() {
  constants();
  fields();
  lookups();
  every_row();
  chips();
  return nv50test::report("Nv50MethodTableTest");
}
