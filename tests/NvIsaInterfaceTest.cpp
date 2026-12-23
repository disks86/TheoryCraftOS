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

// Host test of the shader interface (NvIsaInterface: attribute addresses, pixel outputs, interpolation fixups), program placement and memory
// sizes (NvIsaPlacement), the constant-buffer conventions (NvIsaConstantBuffers.hpp) and the driver-facing shader info (NvIsaShaderInfo):
// docs/Hardware/Nvidia/ShaderIsa.md 7, 9, 11.2-11.5, 17. The expected values are the document's.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaConstantBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

void test_attributes() {
  uint32_t a = 0;
  CHECK(vertex_attribute_address(VertexAttribute::Position, 0, 3, &a) && a == 0x07c);
  CHECK(vertex_attribute_address(VertexAttribute::Generic, 0, 0, &a) && a == 0x080);
  CHECK(vertex_attribute_address(VertexAttribute::Generic, 31, 3, &a) && a == 0x27c);
  CHECK(!vertex_attribute_address(VertexAttribute::Generic, 32, 0, &a) && !vertex_attribute_address(VertexAttribute::Generic, 0, 4, &a));
  CHECK(vertex_attribute_address(VertexAttribute::ClipDistance, 7, 0, &a) && a == 0x2dc);
  CHECK(!vertex_attribute_address(VertexAttribute::ClipDistance, 8, 0, &a) && !vertex_attribute_address(VertexAttribute::ClipDistance, 0, 1, &a));
  CHECK(vertex_attribute_address(VertexAttribute::PointSpriteCoordinate, 0, 1, &a) && a == 0x2e4);
  CHECK(vertex_attribute_address(VertexAttribute::TessellationCoordinate, 0, 1, &a) && a == 0x2f4);
  CHECK(vertex_attribute_address(VertexAttribute::BarycentricPerspective, 0, 2, &a) && a == 0x3bc);
  CHECK(vertex_attribute_address(VertexAttribute::BarycentricNoPerspective, 0, 0, &a) && a == 0x3a8);
  CHECK(vertex_attribute_address(VertexAttribute::FrontFace, 0, 0, &a) && a == 0x3fc);
  CHECK(vertex_attribute_address(VertexAttribute::VprsTableIndex, 0, 0, &a) && a == 0x05c);
  CHECK(vertex_attribute_address(VertexAttribute::ViewportMask, 0, 0, &a) && a == 0x3a0);
  CHECK(vertex_attribute_address(VertexAttribute::VertexId, 0, 0, &a) && a == 0x2fc);
  CHECK(vertex_attribute_address(VertexAttribute::InstanceId, 0, 0, &a) && a == 0x2f8);
  CHECK(!vertex_attribute_address(VertexAttribute::Layer, 0, 1, &a) && !vertex_attribute_address(VertexAttribute::Unknown, 0, 0, &a));
  CHECK(vertex_attribute_address(VertexAttribute::Generic, 0, 0, &a) && a == attr::generic(0, 0));

  // Every address round-trips through attribute_at, and every word of the space is either named or Unknown.
  uint32_t named = 0;
  for (uint32_t address = 0; address <= 0x3fc; address += 4) {
    const AttributeLocation l = vertex_attribute_at(address);
    if (l.attribute == VertexAttribute::Unknown) continue;
    ++named;
    uint32_t back = 0;
    CHECK(vertex_attribute_address(l.attribute, l.index, l.component, &back) && back == address);
  }
  CHECK(named == 1 + 1 + 1 + 1 + 1 + 4 + 128 + 8 + 2 + 1 + 2 + 1 + 1 + 1 + 3 + 3 + 1);
  CHECK(vertex_attribute_at(0x000).attribute == VertexAttribute::Unknown);   // system values A
  CHECK(vertex_attribute_at(0x280).attribute == VertexAttribute::Unknown);   // fixed-function colours
  CHECK(vertex_attribute_at(0x2ec).attribute == VertexAttribute::Unknown);   // gap
  CHECK(vertex_attribute_at(0x081).attribute == VertexAttribute::Unknown && vertex_attribute_at(0x400).attribute == VertexAttribute::Unknown);
  const AttributeLocation g = vertex_attribute_at(0x0a8);
  CHECK(g.attribute == VertexAttribute::Generic && g.index == 2 && g.component == 2);

  CHECK(patch_attribute_address(PatchAttribute::TessLevelOuter, 0, 3, &a) && a == 0x00c);
  CHECK(patch_attribute_address(PatchAttribute::TessLevelInner, 0, 1, &a) && a == 0x014);
  CHECK(!patch_attribute_address(PatchAttribute::TessLevelInner, 0, 2, &a) && !patch_attribute_address(PatchAttribute::TessLevelOuter, 1, 0, &a));
  CHECK(patch_attribute_address(PatchAttribute::Generic, 0, 0, &a) && a == 0x020);
  CHECK(patch_attribute_address(PatchAttribute::Generic, kPatchGenerics - 1, 3, &a) && a == 0x3fc);
  CHECK(!patch_attribute_address(PatchAttribute::Generic, kPatchGenerics, 0, &a) && !patch_attribute_address(PatchAttribute::Unknown, 0, 0, &a));
  for (uint32_t address = 0; address < kPatchSpaceEnd; address += 4) {
    const PatchLocation l = patch_attribute_at(address);
    if (address == 0x018 || address == 0x01c) {
      CHECK(l.attribute == PatchAttribute::Unknown);
      continue;
    }
    uint32_t back = 0;
    CHECK(patch_attribute_address(l.attribute, l.index, l.component, &back) && back == address);
  }
  CHECK(patch_attribute_at(0x400).attribute == PatchAttribute::Unknown && patch_attribute_at(0x22).attribute == PatchAttribute::Unknown);
}

void test_pixel_outputs() {
  PixelOutputLayout l;
  CHECK(pixel_output_layout(0x5, false, false, &l));   // targets 0 and 2
  CHECK(l.color[0] == 0 && l.color[1] == kNoOutputRegister && l.color[2] == 4 && l.registers == 8);
  CHECK(l.sample_mask == kNoOutputRegister && l.depth == kNoOutputRegister);
  CHECK(pixel_output_layout(0x1, true, true, &l) && l.sample_mask == 4 && l.depth == 5 && l.registers == 6);
  // Depth without the mask: the mask register is still reserved.
  CHECK(pixel_output_layout(0x1, false, true, &l) && l.sample_mask == kNoOutputRegister && l.depth == 5 && l.registers == 6);
  CHECK(pixel_output_layout(0x1, true, false, &l) && l.sample_mask == 4 && l.registers == 5);
  CHECK(pixel_output_layout(0, false, true, &l) && l.depth == 1 && l.registers == 2);
  CHECK(pixel_output_layout(0xff, false, false, &l) && l.color[7] == 28 && l.registers == 32);
  CHECK(!pixel_output_layout(0x100, false, false, &l));

  uint8_t r = 0;
  CHECK(pixel_output_layout(0x6, true, true, &l));
  CHECK(pixel_output_register(l, 0x10, &r) && r == 0);
  CHECK(pixel_output_register(l, 0x2c, &r) && r == 7);
  CHECK(pixel_output_register(l, kPixelOutputSampleMask, &r) && r == 8);
  CHECK(pixel_output_register(l, kPixelOutputDepth, &r) && r == 9);
  CHECK(!pixel_output_register(l, 0x00, &r) && !pixel_output_register(l, 0x12, &r) && !pixel_output_register(l, 0x88, &r));
  CHECK(pixel_output_layout(0x1, false, true, &l) && !pixel_output_register(l, kPixelOutputSampleMask, &r));
}

void test_interpolation() {
  const Generation fermi = gen(0xc0), kepler_b = gen(0xf0), maxwell = gen(0x120), volta = gen(0x140), tesla = gen(0x50);
  InterpolationFields f;
  CHECK(!interpolation_fields(tesla, &f));
  CHECK(interpolation_fields(fermi, &f) && f.combined && f.mode_bit == 6 && f.mode_width == 4 && f.register_bit == 26 && f.no_register == 63);
  CHECK(interpolation_fields(gen(0xe4), &f) && f.combined);   // SM 3.0 uses the Fermi encodings

  uint64_t w = ~uint64_t{0};
  CHECK(patch_interpolation(fermi, ArrayView<uint64_t>(&w, 1), InterpolationMode::Flat, SampleMode::Centroid));
  CHECK(((w >> 6) & 0xf) == (2 | 1 << 2) && (w | (uint64_t{0xf} << 6)) == ~uint64_t{0});
  CHECK(patch_interpolation_register(fermi, ArrayView<uint64_t>(&w, 1), kNoRegister) && ((w >> 26) & 0x3f) == 63);
  CHECK(patch_interpolation_register(fermi, ArrayView<uint64_t>(&w, 1), 5) && ((w >> 26) & 0x3f) == 5);
  CHECK(!patch_interpolation_register(fermi, ArrayView<uint64_t>(&w, 1), 63) && !patch_interpolation_register(fermi, ArrayView<uint64_t>(&w, 1), 64));

  w = 0;
  CHECK(patch_interpolation(kepler_b, ArrayView<uint64_t>(&w, 1), InterpolationMode::ScreenColor, SampleMode::SampleId));
  CHECK(w == (uint64_t{3} << 53 | uint64_t{3} << 51));
  CHECK(patch_interpolation_register(kepler_b, ArrayView<uint64_t>(&w, 1), kNoRegister) && ((w >> 23) & 0xff) == 255);
  w = 0;
  CHECK(patch_interpolation(maxwell, ArrayView<uint64_t>(&w, 1), InterpolationMode::Perspective, SampleMode::Offset));
  CHECK(w == (uint64_t{1} << 54 | uint64_t{2} << 52));
  CHECK(patch_interpolation_register(maxwell, ArrayView<uint64_t>(&w, 1), 9) && ((w >> 20) & 0xff) == 9);

  uint64_t v[2] = {0, ~uint64_t{0}};
  CHECK(patch_interpolation(volta, ArrayView<uint64_t>(v, 2), InterpolationMode::ScreenColor, SampleMode::Centroid));
  CHECK(((v[1] >> 14) & 3) == 2 && ((v[1] >> 12) & 3) == 1 && v[0] == 0);
  CHECK(patch_interpolation(volta, ArrayView<uint64_t>(v, 2), InterpolationMode::Perspective, SampleMode::Default));
  CHECK(((v[1] >> 14) & 3) == 0 && ((v[1] >> 12) & 3) == 0);
  uint32_t m = 0, s = 0;
  CHECK(interpolation_values(volta, InterpolationMode::Flat, SampleMode::Offset, &m, &s) && m == 1 && s == 2);
  CHECK(interpolation_values(volta, InterpolationMode::Linear, SampleMode::Default, &m, &s) && m == 0);
  const uint64_t before = v[1];
  CHECK(!patch_interpolation(volta, ArrayView<uint64_t>(v, 2), InterpolationMode::Flat, SampleMode::SampleId) && v[1] == before);
  CHECK(!patch_interpolation_register(volta, ArrayView<uint64_t>(v, 2), 1));    // no register operand on SM 7.x
  CHECK(!patch_interpolation(volta, ArrayView<uint64_t>(v, 1), InterpolationMode::Flat, SampleMode::Default));   // wrong size
  CHECK(!patch_interpolation(maxwell, ArrayView<uint64_t>(v, 2), InterpolationMode::Flat, SampleMode::Default));
  CHECK(!patch_interpolation(tesla, ArrayView<uint64_t>(v, 1), InterpolationMode::Flat, SampleMode::Default));
  CHECK(!patch_interpolation(maxwell, ArrayView<uint64_t>(&w, 1), static_cast<InterpolationMode>(4), SampleMode::Default));

  uint64_t n = 0;
  CHECK(nv50_set_per_sample(n, true, true) && n == uint64_t{1} << 48 && nv50_set_per_sample(n, true, false) && n == 0);
  CHECK(nv50_set_per_sample(n, false, true) && n == uint64_t{1} << 24);

  uint32_t bit = 0;
  CHECK(selp_select_predicate_bit(fermi, &bit) && bit == 52);
  CHECK(selp_select_predicate_bit(kepler_b, &bit) && bit == 45);
  CHECK(selp_select_predicate_bit(maxwell, &bit) && bit == 42);
  CHECK(selp_select_predicate_bit(volta, &bit) && bit == 90);
  CHECK(!selp_select_predicate_bit(tesla, &bit));
  uint64_t sv[2] = {0, 0};
  CHECK(flip_selp_select_predicate(volta, ArrayView<uint64_t>(sv, 2)) && sv[1] == uint64_t{1} << 26 && sv[0] == 0);
  CHECK(flip_selp_select_predicate(volta, ArrayView<uint64_t>(sv, 2)) && sv[1] == 0);
  CHECK(!flip_selp_select_predicate(volta, ArrayView<uint64_t>(sv, 1)) && !flip_selp_select_predicate(tesla, ArrayView<uint64_t>(sv, 1)));

  n = ~uint64_t{0};
  CHECK(nv50_set_alpha_condition(n, Nv50Condition::Ge) && ((n >> 46) & 0x1f) == 6 && (n | (uint64_t{0x1f} << 46)) == ~uint64_t{0});
}

void test_placement() {
  const Generation fermi = gen(0xc0), kepler = gen(0xe4), volta = gen(0x140), turing = gen(0x164), tesla = gen(0x50);
  ProgramLayout l;
  CHECK(place_program(fermi, ShaderStage::Vertex, 0x41, 0x100, &l) && l.header_offset == 0x80 && l.code_offset == 0xd0 && l.end == 0x1d0);
  CHECK(place_program(fermi, ShaderStage::Compute, 0x41, 0x100, &l) && l.header_offset == 0x80 && l.code_offset == 0x80);
  CHECK(place_program(kepler, ShaderStage::Fragment, 0, 0x40, &l) && l.header_offset == 0x30 && l.code_offset == 0x80);
  CHECK(place_program(kepler, ShaderStage::Fragment, 0x31, 0x40, &l) && l.header_offset == 0xb0 && l.code_offset == 0x100);
  CHECK(place_program(volta, ShaderStage::Vertex, 0x1000, 0x40, &l) && l.header_offset == 0x1030 && l.code_offset == 0x1080);
  CHECK(place_program(kepler, ShaderStage::Compute, 0x10, 0x40, &l) && l.header_offset == 0x80 && l.code_offset == 0x80);
  CHECK(place_program(turing, ShaderStage::Vertex, 0x10, 0x40, &l) && l.header_offset == 0x80 && l.code_offset == 0x100);
  CHECK(place_program(turing, ShaderStage::Compute, 0x80, 0x40, &l) && l.code_offset == 0x80);
  CHECK(place_program(tesla, ShaderStage::Vertex, 0x9, 0x10, &l) && l.code_offset == 0x10 && l.header_offset == 0x10);
  CHECK(!place_program(turing, ShaderStage::Vertex, ~uint64_t{0} - 0x10, 0x40, &l));
  CHECK(!place_program(turing, ShaderStage::Compute, 0x80, ~uint64_t{0}, &l));
  ProgramPlacement p = program_placement(kepler, ShaderStage::Vertex);
  CHECK(p.header_bytes == 0x50 && p.code_alignment == 0x80);
  p = program_placement(turing, ShaderStage::Fragment);
  CHECK(p.header_bytes == 0x80 && p.code_alignment == 0x80 && p.header_alignment == 0x80);

  uint32_t off = 0;
  CHECK(codegen_program_start(true, 0x1040, &off) && off == 0x70 && (0x1040 + off + 0x50) % 0x80 == 0);
  CHECK(codegen_program_start(true, 0x10c0, &off) && off == 0x70 && (0x10c0 + off + 0x50) % 0x80 == 0);
  CHECK(codegen_program_start(true, 0x1000, &off) && off == 0x30 && (0x1000 + off + 0x50) % 0x80 == 0);
  CHECK(codegen_program_start(true, 0x1080, &off) && off == 0x30);
  CHECK(codegen_program_start(false, 0x1040, &off) && off == 0x40 && codegen_program_start(false, 0x1080, &off) && off == 0);
  CHECK(!codegen_program_start(true, 0x1010, &off));

  uint64_t d = 0;
  CHECK(constant_data_alignment(turing) == 64 && constant_data_alignment(volta) == 256);
  CHECK(appended_data_offset(turing, 0x1010, &d) && d == 0x1040 && appended_data_offset(volta, 0x1010, &d) && d == 0x1100);
  CHECK(!appended_data_offset(volta, ~uint64_t{0} - 4, &d));

  uint64_t address = 0;
  CHECK(class_shader_address(kepler, 0x100000, 0x100400, &address) && address == 0x400);
  CHECK(!class_shader_address(kepler, 0x100000, 0x0ffff0, &address) && !class_shader_address(kepler, 0, 0x100000000ull, &address));
  CHECK(class_shader_address(volta, 0x100000, 0x1234500000ull, &address) && address == 0x1234500000ull);

  uint32_t code[4] = {0xffff0000u, 0x12345678u, 0, 0};
  const Relocation relocs[] = {
      {0, 0, 0x0000ffffu, RelocationBase::Code, 0x10},     // low 16 bits of code + 0x10
      {1, -2, 0x00ff0000u, RelocationBase::Library, 0},   // (library >> 2) bits 23:16
      {2, 11, 0x07fff800u, RelocationBase::Data, 4},      // data + 4 << 11
  };
  RelocationBases bases;
  bases.code = 0x1000;
  bases.library = 0x00440000;
  bases.data = 0x20;
  CHECK(apply_relocations(ArrayView<uint32_t>(code, 4), ArrayView<const Relocation>(relocs, 3), bases));
  CHECK(code[0] == 0xffff1010u && code[1] == 0x12115678u && code[2] == (0x24u << 11));
  const Relocation bad[] = {{0, 0, 0xffffffffu, RelocationBase::Code, 0}, {4, 0, 1, RelocationBase::Code, 0}};
  CHECK(!apply_relocations(ArrayView<uint32_t>(code, 4), ArrayView<const Relocation>(bad, 2), bases) && code[0] == 0xffff1010u);
  const Relocation bad_shift[] = {{0, 64, 1, RelocationBase::Code, 0}};
  CHECK(!apply_relocations(ArrayView<uint32_t>(code, 4), ArrayView<const Relocation>(bad_shift, 1), bases));
  const Relocation bad_base[] = {{0, 0, 1, static_cast<RelocationBase>(3), 0}};
  CHECK(!apply_relocations(ArrayView<uint32_t>(code, 4), ArrayView<const Relocation>(bad_base, 1), bases));
}

void test_memory() {
  uint32_t v = 0;
  CHECK(local_memory_low_size(0, &v) && v == 0 && local_memory_low_size(1, &v) && v == 16 && local_memory_low_size(32, &v) && v == 32);
  CHECK(local_memory_low_size(kLocalMemoryLowMax, &v) && v == kLocalMemoryLowMax && !local_memory_low_size(kLocalMemoryLowMax + 1, &v));
  CHECK(crs_size(gen(0xc0), 16, &v) && v == 0 && crs_size(gen(0xc0), 17, &v) && v == 1024 && crs_size(gen(0x120), 33, &v) && v == 1536);
  CHECK(crs_size(gen(0x140), 100, &v) && v == 0);
  CHECK(!crs_size(gen(0xc0), 70000, &v));

  SmResources r;
  CHECK(sm_resources(gen(0x172), 86, &r));   // GA10x: up to 100 KiB
  CHECK(workgroup_shared_memory(r, 1, &v) && v == 256 && workgroup_shared_memory(r, 100 * 1024, &v) && v == 100 * 1024);
  CHECK(!workgroup_shared_memory(r, 100 * 1024 + 1, &v) && !workgroup_shared_memory(r, 0xffffffffu, &v));
  CHECK(select_shared_configuration(r, 0, &v) && v == 0);
  CHECK(select_shared_configuration(r, 9 * 1024, &v) && v == 16);
  CHECK(select_shared_configuration(r, 64 * 1024 + 1, &v) && v == 100);
  CHECK(!select_shared_configuration(r, 101 * 1024, &v));
  SmResources gk210;
  CHECK(sm_resources(gen(0xf0), 37, &gk210));   // 48 KiB per workgroup although the SM has 112
  CHECK(workgroup_shared_memory(gk210, 48 * 1024, &v) && !workgroup_shared_memory(gk210, 48 * 1024 + 1, &v));
  CHECK(isbe_shared_memory(1, &v) && v == 128 && isbe_shared_memory(256, &v) && v == 256 && !isbe_shared_memory(0xffffffffu, &v));
}

void test_constant_buffers() {
  uint32_t o = 0;
  CHECK(nvk_root::descriptor_set(31, &o) && o == 0x038 + 31 * 16 && o + 16 == 0x238 && !nvk_root::descriptor_set(32, &o));
  CHECK(nvk_root::set_dynamic_buffer_start(31, &o) && o == 0x257);
  CHECK(nvk_root::dynamic_buffer_word(0, 1, &o) && o == 0x400 && nvk_root::dynamic_buffer_word(63, 3, &o) && o == 0x6fc);
  CHECK(!nvk_root::dynamic_buffer_word(64, 0, &o) && !nvk_root::dynamic_buffer_word(0, 4, &o));
  CHECK(nvk_root::push_constant(255, &o) && o == 0x7ff && !nvk_root::push_constant(256, &o));
  nvk_root::ConstantLocation c;
  CHECK(nvk_root::locate(gen(0x164), true, 0x258, &c) && c.buffer == 26 && c.offset == 0x58);
  CHECK(nvk_root::locate(gen(0x164), false, 0x258, &c) && c.buffer == 0 && c.offset == 0x258);
  CHECK(nvk_root::locate(gen(0x140), true, 0x7ff, &c) && c.buffer == 0 && c.offset == 0x7ff);
  CHECK(nvk_root::locate(gen(0x164), true, 0x7ff, &c) && c.buffer == 31 && c.offset == 0xff && !nvk_root::locate(gen(0x164), true, 0x800, &c));

  CHECK(constant_buffer_count(gen(0xc0)) == 16 && constant_buffer_count(gen(0xf0)) == 32 && constant_buffer_count(gen(0x140)) == 32);
  CHECK(gallium_nvc0::driver_slot(gen(0xe4), true) == 7 && gallium_nvc0::driver_slot(gen(0xe4), false) == 15);
  CHECK(gallium_nvc0::driver_slot(gen(0xc0), true) == 15);
  CHECK(gallium_nvc0::texture_handle(gen(0xe4), 39, &o) && o == 0x020 + 39 * 4 && o < 0x0c0);
  CHECK(!gallium_nvc0::texture_handle(gen(0xe4), 40, &o) && !gallium_nvc0::texture_handle(gen(0xc0), 0, &o));
  CHECK(gallium_nvc0::buffer_info(31, &o) && o == 0x490 && !gallium_nvc0::buffer_info(32, &o));
  CHECK(gallium_nvc0::surface_info(7, &o) && o == 0x660 && !gallium_nvc0::surface_info(8, &o));
  CHECK(gallium_nvc0::bindless_image_info(gen(0x120), 0, &o) && o == 0x6b0 && !gallium_nvc0::bindless_image_info(gen(0xc0), 0, &o));
  CHECK(gallium_nvc0::user_constants(5, &o) && o == 5u << 16 && gallium_nvc0::auxiliary_constants(5, &o) && o == 11u << 16);
  CHECK(!gallium_nvc0::user_constants(6, &o) && !gallium_nvc0::auxiliary_constants(6, &o) && gallium_nvc0::kVertexRunout == 12u << 16);
  CHECK(gallium_nv50::buffer_info(15, &o) && o == 0x3c4 + 15 * 48 && !gallium_nv50::buffer_info(16, &o));
  CHECK(gallium_nv50::kVertexRunout == 0xfff0 && gallium_nv50::kComputeBarrierArea == 0xf800);
}

void test_shader_info() {
  ShaderInfo info;
  info.gpr_count = 24;
  info.barrier_count = 1;
  info.local_memory_bytes = 0x40;
  info.crs_bytes = 1024;
  info.header_bytes = 0x80;
  info.workgroup_size[0] = 64;
  info.workgroup_size[1] = 2;
  info.workgroup_size[2] = 3;
  info.shared_memory_bytes = 0x400;
  info.writes_depth = info.early_fragment_tests = info.uses_kill = true;
  info.tess_domain = TessDomain::Quad;
  info.tess_spacing = TessSpacing::FractionalEven;
  info.tess_point_mode = true;
  info.mesh_max_primitives = 126;
  info.mesh_max_vertices = 64;
  info.mesh_topology = MeshTopology::Triangles;
  info.mesh_needs_geometry_header = true;
  info.task_payload_bytes = 0x4000;
  info.writes_layer = true;
  info.clip_enable = 0x0f;
  info.cull_enable = 0x30;
  info.xfb[1].stride = 32;
  info.xfb[1].stream = 3;
  info.xfb[1].attribute_count = 128;
  info.geometry_header_offset = 0x300;
  info.constant_data_offset = 0x280;
  info.constant_data_bytes = 0x40;

  uint32_t words[32] = {};
  CHECK(pack_shader_info(info, ArrayView<uint32_t>(words, 32)));
  CHECK(words[target::kWorkgroupXY] == (64u | 2u << 16) && words[target::kWorkgroupZ] == 3);
  CHECK(words[target::kPixelFlags] == (target::kPixelWritesDepth | target::kPixelEarlyFragmentTests | target::kPixelUsesKill));
  CHECK(words[target::kTessellation] == (2u | 2u << 2 | 1u << 5) && words[target::kMeshLimits] == (126u | 64u << 16));
  CHECK(words[target::kMeshFlags] == (4u | 1u << 8) && words[target::kVtgOutputs] == (1u | 0x0fu << 8 | 0x30u << 16));
  CHECK(words[target::kXfbFirst + 1] == (32u | 3u << 16 | 128u << 24) && words[target::kXfbFirst] == 0);
  ShaderInfo back;
  CHECK(unpack_shader_info(ArrayView<const uint32_t>(words, 32), &back));
  uint32_t again[32] = {};
  CHECK(pack_shader_info(back, ArrayView<uint32_t>(again, 32)));
  bool same = true;
  for (uint32_t i = 0; i < 32; ++i) same = same && again[i] == words[i];
  CHECK(same && back.mesh_topology == MeshTopology::Triangles && back.xfb[1].attribute_count == 128 && back.tess_point_mode);

  // Refusals: nothing written.
  uint32_t untouched[32] = {};
  ShaderInfo bad = info;
  bad.xfb[0].stream = 4;
  CHECK(!pack_shader_info(bad, ArrayView<uint32_t>(untouched, 32)) && untouched[0] == 0);
  bad = info;
  bad.xfb[0].attribute_count = 129;
  CHECK(!pack_shader_info(bad, ArrayView<uint32_t>(untouched, 32)));
  bad = info;
  bad.mesh_topology = static_cast<MeshTopology>(2);
  CHECK(!pack_shader_info(bad, ArrayView<uint32_t>(untouched, 32)));
  bad = info;
  bad.tess_domain = static_cast<TessDomain>(3);
  CHECK(!pack_shader_info(bad, ArrayView<uint32_t>(untouched, 32)));
  CHECK(!pack_shader_info(info, ArrayView<uint32_t>(untouched, target::kWords - 1)));
  CHECK(!unpack_shader_info(ArrayView<const uint32_t>(words, target::kWords - 1), &back));

  // Every single-bit flip of the packed words either unpacks to something that packs back to the same words, or is refused.
  for (uint32_t word = 0; word < target::kWords; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t flipped[32];
      for (uint32_t i = 0; i < 32; ++i) flipped[i] = words[i];
      flipped[word] ^= 1u << bit;
      ShaderInfo f;
      if (!unpack_shader_info(ArrayView<const uint32_t>(flipped, 32), &f)) continue;
      uint32_t repacked[32] = {};
      CHECK(pack_shader_info(f, ArrayView<uint32_t>(repacked, 32)));
      bool equal = true;
      for (uint32_t i = 0; i < target::kWords; ++i) equal = equal && repacked[i] == flipped[i];
      CHECK(equal);
    }
  }
}

}  // namespace

int main() {
  test_attributes();
  test_pixel_outputs();
  test_interpolation();
  test_placement();
  test_memory();
  test_constant_buffers();
  test_shader_info();
  if (g_failed != 0) {
    printf("NvIsaInterfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaInterfaceTest: all passed\n");
  return 0;
}
