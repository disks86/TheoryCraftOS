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

// The generated method tables of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.Methods3D.md and NV30NV40.Methods2D.md: row counts,
// values copied by hand from the documents, the 3D start-up methods of NV30NV40.md section 11, the generation rules of the companions,
// arrays (counted, uncounted, two-dimensional), the raw Mesa methods and the failure paths of the lookups.
#include <set>
#include <string>
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.hpp"

using namespace hardware::nv_nv30;

namespace {

void table_shape() {
  // Rows of the documents' method tables (counted with grep '^| NAME | NVxx |').
  CHECK(kMethods3dRows == 273);
  CHECK(kMethods2dRows == 330);
  CHECK(kCommonMethodRows == 11);
  for (const auto* rows : {&kMethods3d[0], &kMethods2d[0]}) {
    const uint32_t count = rows == &kMethods3d[0] ? kMethods3dRows : kMethods2dRows;
    for (uint32_t k = 0; k < count; ++k) {
      const Nv30MethodRow& r = rows[k];
      CHECK((r.base & 3u) == 0);
      CHECK(r.base < kNv30MethodSpaceBytes);
      CHECK((r.stride & 3u) == 0);
      CHECK((r.stride_j & 3u) == 0);
      if (r.stride == 0) CHECK(r.count == 0 && r.stride_j == 0 && !r.inferred);
      if (r.stride != 0) CHECK(r.count != 0);   // every array has a count, the document's or the inferred one
      if (r.stride_j != 0) CHECK(r.stride_j < r.stride);
      // A counted array ends inside the method space.
      if (r.count != 0) CHECK(r.base + uint32_t(r.stride) * (r.count - 1u) < kNv30MethodSpaceBytes);
      CHECK(r.name != nullptr && r.name[0] != 0);
    }
  }
  // Every 3D row is of a 3D generation (NV30, NV35, NV40).
  for (const Nv30MethodRow& r : kMethods3d) {
    CHECK(r.since == Nv30MethodGeneration::Nv30 || r.since == Nv30MethodGeneration::Nv35 || r.since == Nv30MethodGeneration::Nv40);
    CHECK(std::string(r.name).rfind("3D_", 0) != 0);   // the prefix is stripped
  }
  // A name appears twice only with different generations.
  std::set<std::pair<std::string, int>> seen;
  for (const Nv30MethodRow& r : kMethods3d) CHECK(seen.insert({r.name, int(r.since)}).second);
}

void values_from_the_documents() {
  using namespace nv30_3d;
  CHECK(RT_HORIZ == 0x0200 && RT_VERT == 0x0204 && RT_FORMAT == 0x0208);
  CHECK(RT_FORMAT_COLOR__SHIFT == 0 && RT_FORMAT_COLOR__MASK == 0x1f);
  CHECK(RT_FORMAT_COLOR_A8R8G8B8 == 0x8 && RT_FORMAT_COLOR_R5G6B5 == 0x3 && RT_FORMAT_COLOR_A8B8G8R8 == 0x10);
  CHECK(RT_FORMAT_ZETA__MASK == 0xe0 && RT_FORMAT_ZETA_Z24S8 == 0x40 && RT_FORMAT_ZETA_Z16 == 0x20);
  CHECK(RT_FORMAT_TYPE_SWIZZLED == 0x200 && RT_FORMAT_LOG2_WIDTH__SHIFT == 16 && RT_FORMAT_LOG2_HEIGHT__MASK == 0xff000000u);
  CHECK(RT_ENABLE == 0x0220 && RT_ENABLE_MRT == 0x10 && RT_ENABLE_COLOR2_NV40 == 0x4);
  CHECK(COLOR0_PITCH == 0x020c && COLOR0_PITCH_NV40 == 0x020c && COLOR0_PITCH_ZETA__SHIFT == 16);
  CHECK(ZETA_PITCH == 0x022c && HIERZ_PITCH == 0x022c);
  CHECK(BLEND_EQUATION == 0x0320 && BLEND_EQUATION_FUNC_ADD == 0x8006);
  CHECK(BLEND_EQUATION_NV40 == 0x0320 && BLEND_EQUATION_NV40_ALPHA_FUNC_ADD == 0x80060000u);
  CHECK(MIPMAP_ROUNDING == 0x03b0 && MIPMAP_ROUNDING_MODE_DOWN == 0x100000);
  CHECK(FP_ACTIVE_PROGRAM == 0x08e4 && FP_ACTIVE_PROGRAM_OFFSET__MASK == 0xfffffffcu && FP_ACTIVE_PROGRAM_DMA1 == 0x2);
  CHECK(FP_REG_CONTROL == 0x1450);
  CHECK(VTXFMT(0) == 0x1740 && VTXFMT(15) == 0x177c && VTXFMT_COUNT == 16);
  CHECK(VTXFMT_TYPE_V32_FLOAT == 0x2 && VTXFMT_STRIDE__SHIFT == 8);
  CHECK(VERTEX_BEGIN_END == 0x1808 && VERTEX_BEGIN_END_TRIANGLES == 0x5 && VERTEX_BEGIN_END_STOP == 0);
  CHECK(VB_ELEMENT_U16 == 0x180c && VB_ELEMENT_U16_1__SHIFT == 16);
  CHECK(VB_VERTEX_BATCH == 0x1814 && VB_VERTEX_BATCH_COUNT__SHIFT == 24 && VB_VERTEX_BATCH_OFFSET__MASK == 0x00ffffffu);
  CHECK(TEX_OFFSET(0) == 0x1a00 && TEX_OFFSET(7) == 0x1ae0 && TEX_OFFSET_COUNT == 8);
  CHECK(TEX_FORMAT(1) == 0x1a24 && TEX_FORMAT_FORMAT_DXT5 == 0xf00 && TEX_FORMAT_FORMAT_NV40_DXT5 == 0x800);
  CHECK(TEX_FORMAT_FORMAT_NV40__MASK == 0x1f00 && TEX_FORMAT_MIPMAP == 0x80000 && TEX_FORMAT_LINEAR_NV40 == 0x2000);
  CHECK(TEX_WRAP_RCOMP_ALWAYS == 0x70000000u && TEX_WRAP_EXPAND_NORMAL == 0xf000);
  CHECK(CLEAR_BUFFERS == 0x1d94 && CLEAR_BUFFERS_COLOR_A == 0x80);
  CHECK(ENGINE == 0x1e94 && ENGINE_FP == 0x1 && ENGINE_VP == 0x2 && ENGINE_FIXED == 0x4);
  CHECK(TEX_GEN_MODE(0, 0) == 0x0400 && TEX_GEN_MODE(3, 3) == 0x043c && TEX_GEN_MODE_COUNT == 4 && TEX_GEN_MODE_SPHERE_MAP == 0x2402);
  CHECK(TEX_MATRIX(1, 2) == 0x0708);
  // TEX_MATRIX's "i<16" would run into SCISSOR_HORIZ (0x08c0): the generator clamps it to the 8 matrices that fit.
  CHECK(nv30_method_by_name(nv30_methods_3d(), "TEX_MATRIX")->count == 8 && nv30_method_by_name(nv30_methods_3d(), "TEX_MATRIX")->inferred);
  CHECK(RC_IN_ALPHA(2) == 0x0940 && LIGHT_DIRECTION(1) == 0x1074);
  CHECK(VP_UPLOAD_INST(3) == 0x0b8c && VP_UPLOAD_INST_COUNT == 4);
  CHECK(DMA_NOTIFY == 0x0180 && DMA_QUERY == 0x01a8 && DMA_COLOR2 == 0x01b4 && DMA_COLOR3 == 0x01b8);

  using namespace nv30_2d;
  CHECK(M2MF_DMA_BUFFER_IN == 0x0184 && M2MF_OFFSET_IN == 0x030c && M2MF_LINE_COUNT == 0x0320 && M2MF_BUF_NOTIFY == 0x0328);
  CHECK(M2MF_FORMAT_INPUT_INC_4 == 0x4 && M2MF_FORMAT_OUTPUT_INC_2 == 0x200 && M2MF_FORMAT_OUTPUT_INC__SHIFT == 8);
  CHECK(BLIT_POINT_IN == 0x0300 && BLIT_SIZE == 0x0308 && BLIT_OPERATION_SRCCOPY == 0x3);
  CHECK(BLIT_COLOR_KEY == 0x0184 && BLIT_COLOR_KEY_NV04 == 0x0184 && BLIT_SURFACES == 0x019c);
  CHECK(RECT_RECTANGLE_POINT(15) == 0x0478 && RECT_RECTANGLE_SIZE(0) == 0x0404 && RECT_RECTANGLE_SIZE_COUNT == 16);
  CHECK(CHROMA_COLOR_FORMAT_A8R8G8B8 == 0x3);
  CHECK(SIFM_DMA_IMAGE == 0x0184 && SIFM_PATTERN_NV04 == 0x0188);

  CHECK(nv30_common::OBJECT == 0x0000 && nv30_common::REF_CNT == 0x0050 && nv30_common::NOP == 0x0100);
  CHECK(nv30_common::SEMAPHORE_RELEASE == 0x006c && nv30_common::PM_TRIGGER == 0x0140);
}

void lookup_rules() {
  Nv30MethodGeneration top{};
  CHECK(nv30_3d_class_generation(0x0397, &top) && top == Nv30MethodGeneration::Nv30);
  CHECK(nv30_3d_class_generation(0x0697, &top) && top == Nv30MethodGeneration::Nv30);
  CHECK(nv30_3d_class_generation(0x0497, &top) && top == Nv30MethodGeneration::Nv35);
  CHECK(nv30_3d_class_generation(0x4097, &top) && top == Nv30MethodGeneration::Nv40);
  CHECK(nv30_3d_class_generation(0x4497, &top) && top == Nv30MethodGeneration::Nv40);
  CHECK(!nv30_3d_class_generation(0x0597, &top));   // Kelvin: not this table
  CHECK(!nv30_3d_class_generation(0x0039, &top));

  Nv30MethodHit hit;
  // A single method.
  CHECK(nv30_3d_method_find(0x0397, 0x0208, &hit) && hit.row != nullptr && StringView(hit.row->name) == StringView("RT_FORMAT"));
  CHECK(!hit.raw && hit.i == 0);
  // The layout that changed on Curie: the NV40 row on Curie, the NV30 row on Rankine.
  CHECK(nv30_3d_method_find(0x4097, 0x0320, &hit) && hit.row->since == Nv30MethodGeneration::Nv40);
  CHECK(nv30_3d_method_find(0x0497, 0x0320, &hit) && hit.row->since == Nv30MethodGeneration::Nv30);
  // 0x022c: HIERZ_PITCH on Rankine, ZETA_PITCH on Curie.
  CHECK(nv30_3d_method_find(0x0397, 0x022c, &hit) && StringView(hit.row->name) == StringView("HIERZ_PITCH"));
  CHECK(nv30_3d_method_find(0x4497, 0x022c, &hit) && StringView(hit.row->name) == StringView("ZETA_PITCH"));
  // Curie-only methods are not Rankine methods.
  CHECK(nv30_3d_method_find(0x4097, 0x01b4, &hit) && StringView(hit.row->name) == StringView("DMA_COLOR2"));
  CHECK(!nv30_3d_method_find(0x0397, 0x01b4, &hit));
  // NV35 rows: on 0x0497 and Curie, not on NV30/NV34.
  for (const Nv30MethodRow& r : kMethods3d) {
    if (r.since != Nv30MethodGeneration::Nv35 || r.stride != 0) continue;
    Nv30MethodHit h;
    CHECK(nv30_3d_method_find(0x0497, r.base, &h) && h.row != nullptr);
    CHECK(nv30_3d_method_find(0x4097, r.base, &h));
    // On NV30 only when another (NV30) row or a raw method shares the offset.
    if (nv30_3d_method_find(0x0397, r.base, &h) && h.row != nullptr) CHECK(h.row->since == Nv30MethodGeneration::Nv30);
  }
  // Counted arrays: in range with the index, out of range refused.
  CHECK(nv30_3d_method_find(0x0397, 0x1a00 + 0x20 * 5, &hit) && StringView(hit.row->name) == StringView("TEX_OFFSET") && hit.i == 5);
  CHECK(nv30_3d_method_find(0x0397, 0x177c, &hit) && StringView(hit.row->name) == StringView("VTXFMT") && hit.i == 15);
  // Two-dimensional: TEX_GEN_MODE(2, 1).
  CHECK(nv30_3d_method_find(0x0397, 0x0424, &hit) && StringView(hit.row->name) == StringView("TEX_GEN_MODE") && hit.i == 2 && hit.j == 1);
  // Inferred counts: two stencil faces, eight register combiners, eight lights, sixteen 2F/3F vertex attributes.
  CHECK(nv30_method_by_name(nv30_methods_3d(), "STENCIL_ENABLE")->count == 2);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "STENCIL_ENABLE")->inferred);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "RC_OUT_RGB")->count == 8);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "LIGHT_POSITION")->count == 8);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "VTX_ATTR_3F_X")->count == 16);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "VTX_ATTR_2F_Y")->count == 16);
  CHECK(!nv30_method_by_name(nv30_methods_3d(), "VTXFMT")->inferred);
  // An inferred array never reaches another named method: no offset is covered by two rows of different names unless they share a
  // base (an aggregate and its first component, LIGHT_DIRECTION and LIGHT_DIRECTION_X) or a generation change.
  // Uncounted in the document: RC_IN_ALPHA(3), LIGHT_DIRECTION(2); beyond the inferred end refused.
  CHECK(nv30_3d_method_find(0x0397, 0x0960, &hit) && StringView(hit.row->name) == StringView("RC_IN_ALPHA") && hit.i == 3);
  CHECK(nv30_3d_method_find(0x0397, 0x10b4, &hit) && hit.i == 2);
  CHECK(StringView(hit.row->name) == StringView("LIGHT_DIRECTION") || StringView(hit.row->name) == StringView("LIGHT_DIRECTION_X"));
  CHECK(!nv30_3d_method_find(0x0397, 0x0328 + 0x20 * 2, &hit) || StringView(hit.row->name) != StringView("STENCIL_ENABLE"));

  // Failure paths: unaligned, outside the method space, an unknown class.
  CHECK(!nv30_3d_method_find(0x0397, 0x0209, &hit));
  CHECK(!nv30_3d_method_find(0x0397, 0x2000, &hit));
  CHECK(!nv30_3d_method_find(0x0397, 0xfffffffc, &hit));
  CHECK(!nv30_3d_method_find(0x5097, 0x0208, &hit));
  CHECK(!nv30_method_find(nv30_methods_3d(), Nv30MethodGeneration::Nv40, 0x0002, &hit));
  CHECK(!nv30_method_find(ArrayView<const Nv30MethodRow>(), Nv30MethodGeneration::Nv40, 0x0208, &hit));

  CHECK(nv30_method_by_name(nv30_methods_3d(), "VTXBUF") != nullptr);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "VTXBUF")->base == 0x1680);
  CHECK(nv30_method_by_name(nv30_methods_2d(), "M2MF_FORMAT")->base == 0x0324);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "NO_SUCH_METHOD") == nullptr);
  CHECK(nv30_method_by_name(nv30_methods_3d(), "") == nullptr);
}

// Section 11, "3D start-up sequence": every method the start-up writes is known for the class it is written to.
void startup_methods_known() {
  Nv30MethodHit hit;
  for (uint32_t m = 0x0180; m <= 0x01b0; m += 4) {
    CHECK(nv30_3d_method_find(0x0397, m, &hit));
    CHECK(nv30_method_takes_handle(m));
  }
  CHECK(nv30_3d_method_find(0x4097, 0x01b8, &hit));
  // Rankine: 0x03b0, 0x1d80, 0x1e98, 0x17e0 (3 words), 0x1f80 (16 words), RC_ENABLE.
  for (uint32_t m : {0x03b0u, 0x1d80u, 0x1e98u, 0x17e0u, 0x17e4u, 0x17e8u}) CHECK(nv30_3d_method_find(0x0397, m, &hit));
  for (uint32_t k = 0; k < 16; ++k) CHECK(nv30_3d_method_find(0x0697, 0x1f80 + 4 * k, &hit));
  CHECK(nv30_3d_method_find(0x0397, nv30_3d::RC_ENABLE, &hit) && !hit.raw);
  // 0x1f80 is raw on Rankine; is it named? Either way it is known. On Curie the Rankine-only raw words are not raw methods.
  CHECK(nv30_3d_method_find(0x0397, 0x1d80, &hit) && hit.raw);
  CHECK(!nv30_3d_method_find(0x4097, 0x1d80, &hit) || !hit.raw);
  // Curie: 0x1450, 0x1ea4..0x1eac, 0x1fc4..0x1fd4, 0x1ef8, 0x1d64, MIPMAP_ROUNDING.
  for (uint32_t m : {0x1450u, 0x1ea4u, 0x1ea8u, 0x1eacu, 0x1fc4u, 0x1fc8u, 0x1fccu, 0x1fd0u, 0x1fd4u, 0x1ef8u, 0x1d64u}) {
    CHECK(nv30_3d_method_find(0x4097, m, &hit));
  }
  CHECK(nv30_3d_method_find(0x4097, 0x1ef8, &hit) && hit.raw);
  CHECK(nv30_3d_method_find(0x4497, 0x03b0, &hit) && !hit.raw && StringView(hit.row->name) == StringView("MIPMAP_ROUNDING"));
  // Curie-only raw words are not Rankine methods.
  CHECK(!nv30_3d_method_find(0x0397, 0x1ef8, &hit));
  // The vertex texture units (Curie raw 0x0900 + 0x20 i, i < 4) and the raw words every class has.
  // 0x0b40 is raw in Mesa but the database names it UNK0B40 (Curie): the named row wins.
  CHECK(nv30_3d_method_find(0x4097, 0x0b40, &hit) && !hit.raw && StringView(hit.row->name) == StringView("UNK0B40"));
  CHECK(nv30_3d_method_find(0x4097, 0x0900 + 0x20 * 3 + 0x1c, &hit));
  CHECK(nv30_3d_method_find(0x0397, 0x0110, &hit) && hit.raw);
  CHECK(nv30_3d_method_find(0x4097, 0x1710, &hit) && hit.raw);
}

void common_methods() {
  bool pfifo = false;
  CHECK(nv30_common_method(0x0000, &pfifo) && pfifo);
  CHECK(nv30_common_method(0x0050, &pfifo) && pfifo);
  CHECK(nv30_common_method(0x0080, &pfifo) && pfifo);
  CHECK(nv30_common_method(0x0100, &pfifo) && !pfifo);
  CHECK(nv30_common_method(0x0104, &pfifo) && !pfifo);
  CHECK(!nv30_common_method(0x0054, &pfifo));
  CHECK(!nv30_common_method(0x0001, &pfifo));
  CHECK(!nv30_method_takes_handle(0x017c) && !nv30_method_takes_handle(0x0200) && !nv30_method_takes_handle(0x0181));
}

// Every offset of the method space either resolves to a row that covers it or is refused; never a row that does not.
void exhaustive_offsets() {
  for (uint16_t cls : {0x0397, 0x0497, 0x0697, 0x4097, 0x4497}) {
    Nv30MethodGeneration top{};
    CHECK(nv30_3d_class_generation(cls, &top));
    for (uint32_t m = 0; m < kNv30MethodSpaceBytes + 8; ++m) {
      Nv30MethodHit hit;
      if (!nv30_3d_method_find(cls, m, &hit)) continue;
      CHECK((m & 3u) == 0 && m < kNv30MethodSpaceBytes);
      if (hit.raw) continue;
      const Nv30MethodRow& r = *hit.row;
      CHECK(nv30_method_generation_applies(r.since, top));
      CHECK(r.base + uint32_t(r.stride) * hit.i + uint32_t(r.stride_j) * hit.j == m);
      if (r.count != 0) CHECK(hit.i < r.count);
    }
  }
}

}  // namespace

int main() {
  table_shape();
  values_from_the_documents();
  lookup_rules();
  startup_methods_known();
  common_methods();
  exhaustive_offsets();
  return nv30test::report("Nv30MethodsTest");
}
