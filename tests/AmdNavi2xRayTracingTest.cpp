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

// GFX10.3 ray tracing and variable-rate shading (docs/Hardware/AMD/Navi2x.md 11.10, 11.11): the BVH descriptor bits, node pointers and
// their sign extension, node layouts and result words, the intersect instructions as the GcnShaderIsa assembler encodes them (NSA and
// contiguous forms, A16), and the VRS rates, combiners, registers, encodings and per-chip workarounds, with the refusals.
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRayTracing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVrs.hpp"
#include "FakeAmdNavi2xPm4.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;
namespace isa = hardware::amd_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

class Heap final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
};

void test_bvh_descriptor() {
  BvhDescriptor d;
  d.base_address = 0x0000123456789A00ull;
  d.box_growing_ulps = 6;
  d.box_sort = true;
  d.size = 0x3FF12345678ull;
  d.triangle_barycentrics = true;
  d.llc_noalloc = 2;
  d.big_page = true;
  uint32_t w[4] = {};
  CHECK(pack_bvh_descriptor(d, ArrayView<uint32_t>(w, 4)));
  CHECK_EQ(w[0], 0x3456789A);                      // base >> 8, low 32 bits
  CHECK_EQ(w[1] & 0xFF, 0x12);                     // base bits 47:40
  CHECK_EQ(w[1] >> 23 & 0xFF, 6);                  // BOX_GROWING_AMOUNT [62:55]
  CHECK_EQ(w[1] >> 31, 1);                         // BOX_SORT_EN [63]
  CHECK_EQ(w[2], 0x12345678);                      // SIZE [95:64]
  CHECK_EQ(w[3] & 0x3FF, 0x3FF);                   // SIZE [105:96]
  CHECK_EQ(w[3] >> 24 & 1, 1);                     // triangle return mode [120]
  CHECK_EQ(w[3] >> 25 & 3, 2);                     // LLC_NOALLOC [122:121]
  CHECK_EQ(w[3] >> 27 & 1, 1);                     // BIG_PAGE [123]
  CHECK_EQ(w[3] >> 28, kBvhDescriptorType);        // TYPE [127:124]
  BvhDescriptor bad = d;
  bad.base_address += 0x80;
  CHECK(!pack_bvh_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.box_growing_ulps = 256;
  CHECK(!pack_bvh_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.size = kBvhMaxSize + 1;
  CHECK(!pack_bvh_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  bad = d;
  bad.llc_noalloc = 4;
  CHECK(!pack_bvh_descriptor(bad, ArrayView<uint32_t>(w, 4)));
  CHECK(!pack_bvh_descriptor(d, ArrayView<uint32_t>(w, 3)));
}

void test_node_pointers() {
  const Optional<uint64_t> p = bvh_node_pointer64(0x0000123400000040ull, BvhNodeType::kBox32);
  CHECK(p);
  CHECK_EQ(*p, (0x0000123400000040ull >> 3) | 5);
  CHECK_EQ(bvh_node_address(*p), 0x0000123400000040ull);
  CHECK(bvh_node_type(*p) == BvhNodeType::kBox32);
  // An upper-half address comes back sign-extended.
  const Optional<uint64_t> hi = bvh_node_pointer64(0xFFFF800000001000ull, BvhNodeType::kTriangle);
  CHECK(hi);
  CHECK_EQ(bvh_node_address(*hi), 0xFFFF800000001000ull);
  CHECK(!bvh_node_pointer64(0x0000123400000020ull, BvhNodeType::kBox16));   // not 64-byte aligned
  CHECK(!bvh_node_pointer64(0x0001000000000000ull, BvhNodeType::kBox16));   // not canonical
  CHECK(!bvh_node_pointer64(0xFFFF000000000000ull, BvhNodeType::kBox16));   // bit 47 clear in the upper half
  const Optional<uint32_t> rel = bvh_node_pointer32(0x100000, 0x100000 + 0x200, BvhNodeType::kBox16);
  CHECK(rel);
  CHECK_EQ(*rel, (0x200 >> 3) | 4);
  CHECK(!bvh_node_pointer32(0x100000, 0x0FFFC0, BvhNodeType::kBox16));     // below the base
  CHECK(!bvh_node_pointer32(0, 0x7FFFFFFC0ull + 0x40, BvhNodeType::kProcedural));   // offset >> 3 does not fit
  CHECK(bvh_node_type_hardware(BvhNodeType::kBox16) && !bvh_node_type_hardware(BvhNodeType::kInstance));
}

void test_nodes() {
  BvhBox32 box;
  box.children[0] = 0x1234;
  box.bounds[1][3] = 0x3F800000;   // child 1 max x = 1.0
  box.flags = 9;
  uint32_t w[32];
  for (uint32_t& v : w) v = 0xDEADBEEF;
  CHECK(write_bvh_box32(box, ArrayView<uint32_t>(w, 32)));
  CHECK_EQ(w[0], 0x1234);
  CHECK_EQ(w[1], kBvhInvalidNode);
  CHECK_EQ(w[4 + 6 + 3], 0x3F800000);
  CHECK_EQ(w[28], 9);
  CHECK_EQ(w[31], 0);
  CHECK(!write_bvh_box32(box, ArrayView<uint32_t>(w, 31)));
  BvhBox16 b16;
  b16.bounds[0][0] = 0x3C00;
  b16.bounds[0][1] = 0x4000;
  b16.bounds[3][5] = 0x7BFF;
  CHECK(write_bvh_box16(b16, ArrayView<uint32_t>(w, 16)));
  CHECK_EQ(w[4], 0x40003C00);
  CHECK_EQ(w[15] >> 16, 0x7BFF);
  CHECK(!write_bvh_box16(b16, ArrayView<uint32_t>(w, 15)));
  BvhTriangle t;
  t.vertices[2][2] = 0x40400000;
  t.triangle_id = 77;
  t.geometry_id = 5;
  t.geometry_flags = 1;
  t.id = 88;
  CHECK(write_bvh_triangle(t, ArrayView<uint32_t>(w, 16)));
  CHECK_EQ(w[8], 0x40400000);
  CHECK_EQ(w[12], 77);
  CHECK_EQ(w[13], 5u | 1u << 28);
  CHECK_EQ(w[15], 88);
  t.geometry_id = 1u << 28;
  CHECK(!write_bvh_triangle(t, ArrayView<uint32_t>(w, 16)));
  const uint32_t r[4] = {0x3F000000, 0x3F800000, 0x3E800000, 1};
  const BvhTriangleResult b = bvh_triangle_result(r, true);
  CHECK_EQ(b.t_num, 0x3F000000);
  CHECK_EQ(b.i_num, 0x3E800000);
  CHECK_EQ(b.j_num, 1);
  const BvhTriangleResult h = bvh_triangle_result(r, false);
  CHECK_EQ(h.triangle_id, 0x3E800000);
  CHECK(h.hit);
}

uint32_t mimg_opcode(uint32_t w0) { return (w0 >> 18 & 0x7F) | (w0 & 1) << 7; }

void test_intersect_encoding() {
  Heap heap;
  isa::IsaTarget target;
  target.level = isa::GfxLevel::Gfx10_3;
  // Contiguous 11 VGPRs (v10..v20): the plain two-dword form.
  isa::Operand contiguous[11];
  for (uint32_t i = 0; i < 11; ++i) contiguous[i] = isa::vgpr(10 + i);
  BvhIntersect in;
  in.vdata = isa::vgpr(0);
  in.vaddr = ArrayView<const isa::Operand>(contiguous, 11);
  in.srsrc = 8;
  isa::Mimg op;
  isa::ImageArgs args;
  CHECK(bvh_intersect_args(in, &op, &args));
  isa::AmdIsaAssembler a(heap, target);
  a.mimg(op, args);
  CHECK(a.status() == isa::EncodeStatus::Ok);
  CHECK_EQ(a.size(), 2);
  if (a.size() == 2) {
    const uint32_t w0 = a.words()[0], w1 = a.words()[1];
    CHECK_EQ(w0 >> 26, 0x3C);
    CHECK_EQ(mimg_opcode(w0), kBvhIntersectRayOpcode);
    CHECK_EQ(w0 >> 8 & 0xF, 0xF);    // DMASK
    CHECK_EQ(w0 >> 15 & 1, 1);       // R128
    CHECK_EQ(w0 >> 12 & 1, 1);       // UNRM
    CHECK_EQ(w0 >> 3 & 7, 0);        // DIM 1D
    CHECK_EQ(w0 >> 1 & 3, 0);        // no NSA dwords
    CHECK_EQ(w1 & 0xFF, 10);         // VADDR
    CHECK_EQ(w1 >> 8 & 0xFF, 0);     // VDATA
    CHECK_EQ(w1 >> 16 & 0x1F, 2);    // SRSRC / 4
    CHECK_EQ(w1 >> 30 & 1, 0);       // A16
  }
  // 64-bit node pointer, A16, scattered VGPRs: NSA with 9 addresses (8 bytes after the first: two extra dwords).
  isa::Operand scattered[9];
  for (uint32_t i = 0; i < 9; ++i) scattered[i] = isa::vgpr(40 + 3 * i);
  BvhIntersect in64;
  in64.bvh64 = true;
  in64.a16 = true;
  in64.vdata = isa::vgpr(4);
  in64.vaddr = ArrayView<const isa::Operand>(scattered, 9);
  in64.srsrc = 12;
  CHECK(bvh_intersect_args(in64, &op, &args));
  isa::AmdIsaAssembler b(heap, target);
  b.mimg(op, args);
  CHECK(b.status() == isa::EncodeStatus::Ok);
  CHECK_EQ(b.size(), 4);
  if (b.size() == 4) {
    const uint32_t w0 = b.words()[0], w1 = b.words()[1];
    CHECK_EQ(mimg_opcode(w0), kBvh64IntersectRayOpcode);
    CHECK_EQ(w0 >> 1 & 3, 2);        // two NSA dwords
    CHECK_EQ(w1 >> 30 & 1, 1);       // A16
    CHECK_EQ(w1 & 0xFF, 40);
    CHECK_EQ(b.words()[2] & 0xFF, 43);
    CHECK_EQ(b.words()[3] & 0xFF, 55);
    CHECK_EQ(b.words()[3] >> 24, 64);
  }
  // Wrong counts, a scalar operand, an unaligned descriptor: refused before encoding.
  BvhIntersect bad = in;
  bad.vaddr = ArrayView<const isa::Operand>(contiguous, 10);
  CHECK(!bvh_intersect_args(bad, &op, &args));
  bad = in;
  bad.a16 = true;   // A16 takes 8
  CHECK(!bvh_intersect_args(bad, &op, &args));
  bad = in;
  bad.srsrc = 6;
  CHECK(!bvh_intersect_args(bad, &op, &args));
  isa::Operand mixed[11];
  for (uint32_t i = 0; i < 11; ++i) mixed[i] = isa::vgpr(i);
  mixed[5] = isa::sgpr(3);
  bad = in;
  bad.vaddr = ArrayView<const isa::Operand>(mixed, 11);
  CHECK(!bvh_intersect_args(bad, &op, &args));
  CHECK_EQ(bvh_address_vgprs(false, false), 11);
  CHECK_EQ(bvh_address_vgprs(true, false), 12);
  CHECK_EQ(bvh_address_vgprs(false, true), 8);
  CHECK_EQ(bvh_address_vgprs(true, true), 9);
}

void test_vrs_rates() {
  CHECK_EQ(*ge_vrs_rate(kVrs1x1), 0);
  CHECK_EQ(*ge_vrs_rate(kVrs2x2), 0x11);
  CHECK_EQ(*ge_vrs_rate(VrsRate{1, 0}), 0x01);
  CHECK_EQ(*ge_vrs_rate(VrsRate{-2, 1}), 0x12);   // supersampling: X = -2
  CHECK(!ge_vrs_rate(VrsRate{2, 0}));
  CHECK(!ge_vrs_rate(VrsRate{-1, 0}));
  CHECK(!ge_vrs_rate(VrsRate{0, -2}));
  uint32_t words[16] = {};
  AmdCorePm4Writer w(ArrayView<uint32_t>(words, 16), CpGeneration::kGfx10);
  emit_ge_vrs_rate(w, kVrs2x2);
  CHECK(w.ok());
  std::vector<navi2xtest::Packet> p;
  CHECK(navi2xtest::split_packets(words, w.written(), &p));
  std::map<uint32_t, uint32_t> regs;
  navi2xtest::replay_registers(p, &regs);
  CHECK_EQ(regs[0x3098C], 0x11);
  AmdCorePm4Writer bad(ArrayView<uint32_t>(words, 16), CpGeneration::kGfx10);
  emit_ge_vrs_rate(bad, VrsRate{3, 3});
  CHECK(!bad.ok());

  CHECK(vrs_combine(VrsCombiner::kPassthrough, kVrs1x1, kVrs2x2) == kVrs1x1);
  CHECK(vrs_combine(VrsCombiner::kOverride, kVrs1x1, kVrs2x2) == kVrs2x2);
  CHECK(vrs_combine(VrsCombiner::kMin, VrsRate{1, 0}, VrsRate{0, 1}) == kVrs1x1);
  CHECK(vrs_combine(VrsCombiner::kMax, VrsRate{1, 0}, VrsRate{0, 1}) == kVrs2x2);
  CHECK(vrs_combine(VrsCombiner::kSaturate, kVrs2x2, kVrs2x2) == kVrs2x2);   // 2 x 2 clamps to 2
  CHECK(vrs_combine(VrsCombiner::kSaturate, VrsRate{1, 0}, VrsRate{0, 1}) == kVrs2x2);
  CHECK(vrs_combiner_from_vulkan(4) && *vrs_combiner_from_vulkan(4) == VrsCombiner::kSaturate);
  CHECK(!vrs_combiner_from_vulkan(5));
}

void test_vrs_registers() {
  VrsPipelineState s;
  s.first = VrsCombiner::kOverride;
  s.second = VrsCombiner::kMax;
  uint32_t v = pa_cl_vrs_cntl(Chip::kNavi23, s);
  CHECK_EQ(pipe::kPaClVrsCntl_VertexRateCombinerMode.take(v), 1);
  CHECK_EQ(pipe::kPaClVrsCntl_PrimitiveRateCombinerMode.take(v), 0);
  CHECK_EQ(pipe::kPaClVrsCntl_HtileRateCombinerMode.take(v), 3);
  CHECK_EQ(pipe::kPaClVrsCntl_ExposeVrsPixelsMask.take(v), 1);
  CHECK_EQ(pipe::kPaClVrsCntl_ExposeVrsPixelsMask.take(pa_cl_vrs_cntl(Chip::kNavi21, s)), 0);   // the export bug
  s.mesh_shader = true;
  v = pa_cl_vrs_cntl(Chip::kNavi23, s);
  CHECK_EQ(pipe::kPaClVrsCntl_VertexRateCombinerMode.take(v), 0);
  CHECK_EQ(pipe::kPaClVrsCntl_PrimitiveRateCombinerMode.take(v), 1);
  s.second = VrsCombiner::kMin;
  s.htile_usable = false;
  CHECK_EQ(pipe::kPaClVrsCntl_HtileRateCombinerMode.take(pa_cl_vrs_cntl(Chip::kNavi23, s)), 0);
  s.sample_shading = true;
  CHECK_EQ(pipe::kPaClVrsCntl_SampleIterCombinerMode.take(pa_cl_vrs_cntl(Chip::kNavi23, s)), 1);

  VrsPipelineState ds;
  ds.ps_exports_depth_stencil = true;
  uint32_t o = db_vrs_override_cntl(Chip::kNavi22, ds);
  CHECK_EQ(pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.take(o), 2);
  CHECK_EQ(pipe::kDbVrsOverrideCntl_VrsOverrideRateX.take(o), 0);
  CHECK_EQ(pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.take(db_vrs_override_cntl(Chip::kNavi23, ds)), 0);
  ds.ps_exports_depth_stencil = false;
  ds.force_coarse = true;
  o = db_vrs_override_cntl(Chip::kNavi23, ds);
  CHECK_EQ(pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.take(o), 1);
  CHECK_EQ(pipe::kDbVrsOverrideCntl_VrsOverrideRateY.take(o), 1);

  const uint32_t out = pa_cl_vs_out_cntl_vrs(true, false, true);
  CHECK_EQ(pipe::kPaClVsOutCntl_UseVtxVrsRate.take(out), 1);
  CHECK_EQ(pipe::kPaClVsOutCntl_VsOutMiscVecEna.take(out), 1);
  CHECK_EQ(pipe::kPaClVsOutCntl_BypassPrimRateCombiner.take(out), 1);
  CHECK_EQ(*vrs_vertex_export(VrsRate{1, 0}), 0x4);
  CHECK_EQ(*vrs_primitive_export(VrsRate{1, 1}), 1u << 28 | 1u << 30);
  CHECK(!vrs_vertex_export(VrsRate{-2, 0}));
  CHECK(vrs_rate_from_ancillary(0x14) == kVrs2x2);
  CHECK(vrs_rate_from_ancillary(0x08) == (VrsRate{-2, 0}));
  CHECK(vrs_rate_from_vulkan_texel(0) == kVrs1x1);
  CHECK(vrs_rate_from_vulkan_texel(10) == kVrs2x2);   // 4x4 in Vulkan clamps to 2x2
  CHECK(vrs_rate_from_vulkan_texel(4) == (VrsRate{1, 0}));

  CHECK_EQ(*htile_with_rate(0xFFFFFFFF, kVrs1x1), kHtileVrsClearMask);
  CHECK_EQ(*htile_with_rate(0, kVrs2x2), 1u << 6 | 1u << 10);
  CHECK(!htile_with_rate(0, VrsRate{-2, 0}));
  const Optional<DriverHtile> h = driver_htile(0x0000123456789A00ull);
  CHECK(h);
  CHECK_EQ(h->db_htile_data_base, 0x3456789A);
  CHECK_EQ(h->db_htile_data_base_hi, 0x12);
  CHECK_EQ(pipe::kDbHtileSurface_VrsHtileEncoding.take(h->db_htile_surface), kVrsHtile4Bit);
  CHECK_EQ(pipe::kDbZInfo_TileSurfaceEnable.take(h->db_z_info_bits), 1);
  CHECK(!driver_htile(0x1080));
  CHECK(!driver_htile(1ull << 48));
  CHECK_EQ(pipe::kDbHtileSurface_VrsHtileEncoding.take(db_htile_surface_with_vrs(0xFFFFFFFF)), kVrsHtile4Bit);
  CHECK(vrs_needs_coarse_depth_fix(Chip::kVanGogh) && !vrs_needs_coarse_depth_fix(Chip::kNavi23));
}

}  // namespace

int main() {
  test_bvh_descriptor();
  test_node_pointers();
  test_nodes();
  test_intersect_encoding();
  test_vrs_rates();
  test_vrs_registers();
  if (g_failed) {
    printf("AmdNavi2xRayTracingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xRayTracingTest: all passed\n");
  return 0;
}
