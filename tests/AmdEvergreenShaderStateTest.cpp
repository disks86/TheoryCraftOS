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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.6 - 11.8: program registers of every stage, VGT_SHADER_STAGES_EN, constant
// buffers, the resource and sampler partitions, texture and buffer resources, samplers with the register border colour, and the
// cache-flush sequence with the Cayman DEALLOC_STATE rule. Every expected value was worked out by hand from the document and the
// StateRegisters companion (field positions), not from the code's constants; every failure path is checked to write nothing.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using namespace hardware::amd_evergreen::shader_state;
using hardware::amd_radeon::Family;
using surface::ArrayMode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

uint32_t value(const StateWrites& w, uint32_t reg) {
  uint32_t v = 0;
  if (!w.find(reg, &v)) {
    printf("  register 0x%05X not written\n", reg);
    ++g_failed;
    return 0xDEADBEEF;
  }
  return v;
}

void programs() {
  StateWrites w;
  ShaderProgram ps;
  ps.address = 0x123400, ps.num_gprs = 10, ps.stack_size = 2, ps.dx10_clamp = true, ps.prime_cache_on_draw = true;
  ps.clamp_consts = true, ps.float_mode.single_round = 1, ps.float_mode.allow_single_denorm_in = true;
  CHECK(build_shader_program(HwStage::PS, ps, &w) == StateError::Ok);
  CHECK(value(w, 0x28840) == 0x1234);
  CHECK(value(w, 0x28844) == 0x80A0020A);
  CHECK(value(w, 0x28848) == 0x11);

  ShaderProgram ls;
  ls.address = 0xFF00000000ull, ls.num_gprs = 255, ls.stack_size = 255, ls.dx10_clamp = false, ls.uncached_first_inst = true;
  CHECK(build_shader_program(HwStage::LS, ls, &w) == StateError::Ok);
  CHECK(value(w, 0x288D0) == 0xFF000000u);
  CHECK(value(w, 0x288D4) == (0xFFFFu | (1u << 28)));
  CHECK(value(w, 0x288D8) == 0);

  // The other stages' registers (11.6 table).
  const uint32_t starts[kHwStages] = {0x28840, 0x2885C, 0x28874, 0x2888C, 0x288B8, 0x288D0};
  const uint32_t res[kHwStages] = {0x28844, 0x28860, 0x28878, 0x28890, 0x288BC, 0x288D4};
  const uint32_t res2[kHwStages] = {0x28848, 0x28864, 0x2887C, 0x28894, 0x288C0, 0x288D8};
  for (uint32_t i = 0; i < kHwStages; ++i) {
    const ProgramRegisters r = program_registers(static_cast<HwStage>(i));
    CHECK(r.start == starts[i] && r.resources == res[i] && r.resources_2 == res2[i]);
  }

  // Failures write nothing.
  const uint32_t before = w.count();
  ShaderProgram bad = ps;
  bad.prime_cache_on_draw = false, bad.clamp_consts = false, bad.float_mode = FloatMode{};
  ShaderProgram vs_prime = bad;
  vs_prime.prime_cache_on_draw = true;
  CHECK(build_shader_program(HwStage::VS, vs_prime, &w) == StateError::BadArgument);
  CHECK(build_shader_program(HwStage::HS, vs_prime, &w) == StateError::Ok);   // HS has PRIME_CACHE_ON_DRAW
  const uint32_t after_hs = w.count();
  CHECK(after_hs == before + 3);
  ShaderProgram vs_clamp = bad;
  vs_clamp.clamp_consts = true;
  CHECK(build_shader_program(HwStage::LS, vs_clamp, &w) == StateError::BadArgument);
  ShaderProgram gs_float = bad;
  gs_float.float_mode.double_round = 2;
  CHECK(build_shader_program(HwStage::GS, gs_float, &w) == StateError::BadArgument);
  CHECK(build_shader_program(HwStage::VS, gs_float, &w) == StateError::Ok);
  CHECK(value(w, 0x28864) == 0x8);
  const uint32_t after_vs = w.count();
  ShaderProgram misaligned = bad;
  misaligned.address = 0x123480;
  CHECK(build_shader_program(HwStage::ES, misaligned, &w) == StateError::Misaligned);
  misaligned.address = uint64_t{1} << 40;
  CHECK(build_shader_program(HwStage::ES, misaligned, &w) == StateError::Misaligned);
  ShaderProgram big = bad;
  big.num_gprs = 256;
  CHECK(build_shader_program(HwStage::ES, big, &w) == StateError::FieldOverflow);
  big.num_gprs = 1, big.stack_size = 256;
  CHECK(build_shader_program(HwStage::ES, big, &w) == StateError::FieldOverflow);
  ShaderProgram round = bad;
  round.float_mode.single_round = 4;
  CHECK(build_shader_program(HwStage::PS, round, &w) == StateError::FieldOverflow);
  CHECK(w.count() == after_vs);

  CHECK(build_fetch_shader(0xABC00, &w) == StateError::Ok);
  CHECK(value(w, 0x288A4) == 0xABC);
  CHECK(build_fetch_shader(0xABC10, &w) == StateError::Misaligned);

  // A full list is refused whole.
  StateWrites full;
  for (uint32_t i = 0; i < StateWrites::kCapacity - 2; ++i) full.add(0x28000, 0);
  CHECK(build_shader_program(HwStage::PS, bad, &full) == StateError::NoRoom);
  CHECK(full.count() == StateWrites::kCapacity - 2 && !full.overflowed());
}

void stages() {
  uint32_t v = 0xFFFF;
  CHECK(shader_stages_en(PipelineShape{}, &v) && v == 0);
  CHECK(shader_stages_en(PipelineShape{false, false, true}, &v) && v == 2);
  CHECK(shader_stages_en(PipelineShape{true, false, false}, &v) && v == 0x45);   // LS on, HS on, VS = DS
  CHECK(shader_stages_en(PipelineShape{false, true, false}, &v) && v == 0xB0);   // ES real, GS on, VS copy
  CHECK(shader_stages_en(PipelineShape{true, true, false}, &v) && v == 0xAD);    // LS, HS, ES = DS, GS, VS copy
  v = 7;
  CHECK(!shader_stages_en(PipelineShape{true, false, true}, &v) && v == 7);
  CHECK(!shader_stages_en(PipelineShape{false, true, true}, &v) && v == 7);
}

void constants_and_blocks() {
  StateWrites w;
  CHECK(build_constant_buffer(Stage::PS, 3, 0x40000, 1000, &w) == StateError::Ok);
  CHECK(value(w, 0x2814C) == 4);        // ceil(1000 / 256)
  CHECK(value(w, 0x2894C) == 0x400);
  CHECK(build_constant_buffer(Stage::CS, 0, 0x100, 256, &w) == StateError::Ok);   // compute uses LS's registers
  CHECK(value(w, 0x28FC0) == 1 && value(w, 0x28F40) == 1);
  CHECK(build_constant_buffer(Stage::VS, 15, 0x200, 257, &w) == StateError::Ok);
  CHECK(value(w, 0x281BC) == 2 && value(w, 0x289BC) == 2);
  CHECK(build_constant_buffer(Stage::GS, 0, 0x300, 16, &w) == StateError::Ok);
  CHECK(value(w, 0x281C0) == 1 && value(w, 0x289C0) == 3);
  CHECK(build_constant_buffer(Stage::HS, 1, 0x400, 512, &w) == StateError::Ok);
  CHECK(value(w, 0x28F84) == 2 && value(w, 0x28F04) == 4);
  const uint32_t count = w.count();
  CHECK(build_constant_buffer(Stage::FS, 0, 0x100, 16, &w) == StateError::BadIndex);
  CHECK(build_constant_buffer(Stage::PS, 16, 0x100, 16, &w) == StateError::BadIndex);
  CHECK(build_constant_buffer(Stage::PS, 0, 0x180, 16, &w) == StateError::Misaligned);
  CHECK(build_constant_buffer(Stage::PS, 0, 0x100, 0, &w) == StateError::BadArgument);
  CHECK(w.count() == count);

  uint32_t slot = 0;
  CHECK(resource_slot(Stage::PS, 0, &slot) && slot == 0);
  CHECK(resource_slot(Stage::PS, 175, &slot) && slot == 175);
  CHECK(!resource_slot(Stage::PS, 176, &slot));
  CHECK(resource_slot(Stage::VS, 0, &slot) && slot == 176);
  CHECK(resource_slot(Stage::GS, 159, &slot) && slot == 495);
  CHECK(!resource_slot(Stage::GS, 160, &slot));
  CHECK(resource_slot(Stage::HS, 0, &slot) && slot == 496);
  CHECK(resource_slot(Stage::LS, 159, &slot) && slot == 815);
  CHECK(resource_slot(Stage::CS, 175, &slot) && slot == 991);
  CHECK(!resource_slot(Stage::CS, 176, &slot));
  CHECK(resource_slot(Stage::FS, 31, &slot) && slot == 1023);
  CHECK(!resource_slot(Stage::FS, 32, &slot));
  // The blocks tile the 1024 slots without gaps or overlaps.
  uint32_t next = 0;
  for (uint32_t i = 0; i < kStages; ++i) {
    const SlotBlock b = resource_block(static_cast<Stage>(i));
    CHECK(b.first == next);
    next = b.first + b.count;
  }
  CHECK(next == 1024);

  CHECK(sampler_slot(Stage::PS, 17, &slot) && slot == 17);
  CHECK(sampler_slot(Stage::VS, 0, &slot) && slot == 18);
  CHECK(sampler_slot(Stage::GS, 0, &slot) && slot == 36);
  CHECK(sampler_slot(Stage::HS, 0, &slot) && slot == 54);
  CHECK(sampler_slot(Stage::LS, 0, &slot) && slot == 72);
  CHECK(sampler_slot(Stage::CS, 17, &slot) && slot == 107);
  CHECK(!sampler_slot(Stage::CS, 18, &slot));
  CHECK(!sampler_slot(Stage::FS, 0, &slot));
  const uint32_t borders[kStages] = {0xA400, 0xA414, 0xA428, 0xA43C, 0xA450, 0xA464, 0};
  for (uint32_t i = 0; i < kStages; ++i) CHECK(border_color_register(static_cast<Stage>(i)) == borders[i]);
}

surface::TilingConfig config8() {
  surface::TilingConfig c;
  c.pipes = 8, c.banks = 8, c.group_bytes = 256, c.row_bytes = 2048;
  return c;
}

surface::SurfaceLayout hand_layout(uint32_t layers) {
  surface::SurfaceLayout s;
  s.mode = ArrayMode::Tiled2D;
  s.tiling.bank_width = 1, s.tiling.bank_height = 2, s.tiling.macro_aspect = 2, s.tiling.tile_split = 2048;
  s.levels = 3;
  s.level[0].offset = 0, s.level[0].nblk_x = 256, s.level[0].nblk_y = 128, s.level[0].width = 250, s.level[0].height = 120;
  s.level[0].depth = 1, s.level[0].layers = layers, s.level[0].mode = ArrayMode::Tiled2D;
  s.level[1].offset = 0x40000, s.level[1].mode = ArrayMode::Tiled1D;
  s.level[2].offset = 0x50000, s.level[2].mode = ArrayMode::Tiled1D;
  s.base_alignment = 0x8000;
  s.bytes = s.total_bytes = 0x60000;
  return s;
}

TextureView bgr_view(const surface::SurfaceLayout* layout) {
  TextureView v;
  v.layout = layout, v.base = 0x100000, v.dim = TextureDim::Tex2D, v.data_format = 0x1A, v.force_degamma = true;
  v.swizzle[0] = kSelZ, v.swizzle[1] = kSelY, v.swizzle[2] = kSelX, v.swizzle[3] = kSel1;
  v.last_level = 2;
  return v;
}

void textures() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const surface::TilingConfig config = config8();
  const surface::SurfaceLayout layout = hand_layout(1);
  TextureView view = bgr_view(&layout);
  ResourceWords r;
  CHECK(texture_resource(cypress, config, view, &r) == StateError::Ok);
  CHECK(r.word[0] == 0x03E407E1);
  CHECK(r.word[1] == 0x40000077);
  CHECK(r.word[2] == 0x1000);
  CHECK(r.word[3] == 0x1400);
  CHECK(r.word[4] == 0x0A0A0800);
  CHECK(r.word[5] == 2);
  CHECK(r.word[6] == 0xA0000004);
  CHECK(r.word[7] == 0x8002045A);
  // Cayman: NON_DISP_TILING_ORDER is the 2-bit field at 5:4.
  CHECK(texture_resource(cayman, config, view, &r) == StateError::Ok);
  CHECK(r.word[0] == 0x03E407D1);
  // One level: the mip word is the base, no anisotropy.
  view.last_level = 0;
  CHECK(texture_resource(cypress, config, view, &r) == StateError::Ok);
  CHECK(r.word[3] == 0x1000 && (r.word[6] & 7) == 0 && (r.word[5] & 0xF) == 0);
  view.base_level = 1, view.last_level = 2;
  CHECK(texture_resource(cypress, config, view, &r) == StateError::Ok);
  CHECK((r.word[4] >> 28) == 1 && (r.word[5] & 0xF) == 2 && (r.word[6] & 7) == 4);
  view.base_level = 2;
  CHECK(texture_resource(cypress, config, view, &r) == StateError::Ok);
  CHECK((r.word[6] & 7) == 0);

  // Cube arrays: TEX_DEPTH = layers / 6 - 1; 2D arrays: layers - 1; the array range.
  const surface::SurfaceLayout cube = hand_layout(12);
  TextureView cv = bgr_view(&cube);
  cv.dim = TextureDim::Cube, cv.base_array = 6, cv.last_array = 11;
  CHECK(texture_resource(cypress, config, cv, &r) == StateError::Ok);
  CHECK(((r.word[1] >> 14) & 0x1FFF) == 1 && (r.word[0] & 7) == 3);
  CHECK(r.word[5] == (2u | (6u << 4) | (11u << 17)));
  cv.dim = TextureDim::Tex2DArray;
  CHECK(texture_resource(cypress, config, cv, &r) == StateError::Ok);
  CHECK(((r.word[1] >> 14) & 0x1FFF) == 11);
  const surface::SurfaceLayout cube8 = hand_layout(8);
  TextureView bad_cube = bgr_view(&cube8);
  bad_cube.dim = TextureDim::Cube;
  CHECK(texture_resource(cypress, config, bad_cube, &r) == StateError::BadArgument);
  cv.last_array = 12;
  CHECK(texture_resource(cypress, config, cv, &r) == StateError::BadArgument);

  // A linear surface has no NON_DISP_TILING_ORDER.
  surface::SurfaceLayout linear = hand_layout(1);
  linear.level[0].mode = ArrayMode::LinearAligned;
  TextureView lv = bgr_view(&linear);
  CHECK(texture_resource(cypress, config, lv, &r) == StateError::Ok);
  CHECK((r.word[0] & 0x30) == 0 && (r.word[1] >> 28) == 1);

  // MSAA colour: the FMASK in the mip word, log2 samples in LAST_LEVEL, FMASK bank height; Cayman adds LOG2_NUM_FRAGMENTS.
  TextureView mv = bgr_view(&layout);
  mv.dim = TextureDim::Tex2DMsaa, mv.samples = 4, mv.last_level = 0, mv.fmask_address = 0x200000, mv.fmask_bank_height = 2;
  CHECK(texture_resource(cypress, config, mv, &r) == StateError::Ok);
  CHECK(r.word[3] == 0x2000 && (r.word[5] & 0xF) == 2 && r.word[6] == 0xA0000001 && (r.word[4] & 0xC000) == 0);
  CHECK(texture_resource(cayman, config, mv, &r) == StateError::Ok);
  CHECK((r.word[4] & 0xC000) == 0x8000);
  mv.msaa_depth = true, mv.fmask_address = 0;
  CHECK(texture_resource(cypress, config, mv, &r) == StateError::Ok);
  CHECK(r.word[3] == 0);

  // Failures leave the output untouched.
  ResourceWords sentinel;
  sentinel.word[0] = 0x5A5A5A5A;
  TextureView f = bgr_view(&layout);
  f.base = 0x100100;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::Misaligned);
  f = bgr_view(&layout);
  f.base = (uint64_t{1} << 40) - 0x8000;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::Misaligned);
  f = bgr_view(&layout);
  f.last_level = 3;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(&layout);
  f.base_level = 2, f.last_level = 1;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(&layout);
  f.data_format = 0;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(&layout);
  f.swizzle[1] = 6;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(&layout);
  f.dim = TextureDim::Tex1D;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(&layout);
  f.samples = 4;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadSamples);
  f.dim = TextureDim::Tex2DMsaa, f.last_level = 0, f.samples = 3, f.fmask_address = 0x200000;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadSamples);
  f.samples = 16;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadSamples);
  f.samples = 2, f.fmask_address = 0;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::Misaligned);
  f.fmask_address = 0x200000, f.fmask_bank_height = 3;
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  f = bgr_view(nullptr);
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  surface::SurfaceLayout odd = hand_layout(1);
  odd.level[0].nblk_x = 250;   // pitch not a multiple of 8
  f = bgr_view(&odd);
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  surface::SurfaceLayout split = hand_layout(1);
  split.tiling.tile_split = 3000;
  f = bgr_view(&split);
  CHECK(texture_resource(cypress, config, f, &sentinel) == StateError::BadArgument);
  CHECK(sentinel.word[0] == 0x5A5A5A5A);

  // Block-compressed: the pitch is in pixels (blocks x 4).
  surface::SurfaceLayout bc = hand_layout(1);
  bc.level[0].nblk_x = 64, bc.level[0].width = 256, bc.level[0].height = 128;
  TextureView bv = bgr_view(&bc);
  bv.data_format = 0x31;
  CHECK(texture_resource(cypress, config, bv, &r) == StateError::Ok);
  CHECK(((r.word[0] >> 6) & 0xFFF) == 31 && (r.word[7] & 0x3F) == 0x31);
}

void buffers() {
  BufferView v;
  v.address = 0x1234567890ull, v.bytes = 0x1000, v.stride = 16, v.data_format = 0x23, v.endian = 2, v.uncached = true;
  v.elements = 256;
  ResourceWords r;
  CHECK(buffer_resource(v, &r) == StateError::Ok);
  CHECK(r.word[0] == 0x34567890 && r.word[1] == 0xFFF && r.word[2] == 0x82301012 && r.word[3] == 0x3444);
  CHECK(r.word[4] == 256 && r.word[5] == 0 && r.word[6] == 0 && r.word[7] == 0xC0000000u);
  v.clamp_x = true, v.num_format = 1, v.format_comp_signed = true, v.srf_mode_no_zero = true, v.endian = 0;
  CHECK(buffer_resource(v, &r) == StateError::Ok);
  CHECK(r.word[2] == (0x12u | (16u << 8) | (1u << 19) | (0x23u << 20) | (1u << 26) | (1u << 28) | (1u << 29)));

  ResourceWords sentinel;
  sentinel.word[7] = 0x77;
  BufferView b = v;
  b.stride = 2048;
  CHECK(buffer_resource(b, &sentinel) == StateError::FieldOverflow);
  b = v, b.bytes = 0;
  CHECK(buffer_resource(b, &sentinel) == StateError::BadArgument);
  b = v, b.bytes = (uint64_t{1} << 32) + 1;
  CHECK(buffer_resource(b, &sentinel) == StateError::BadArgument);
  b = v, b.address = uint64_t{1} << 40;
  CHECK(buffer_resource(b, &sentinel) == StateError::Misaligned);
  b = v, b.address = (uint64_t{1} << 40) - 0x10;   // the end beyond 40 bits
  CHECK(buffer_resource(b, &sentinel) == StateError::BadArgument);
  b = v, b.data_format = 0;
  CHECK(buffer_resource(b, &sentinel) == StateError::BadArgument);
  b = v, b.num_format = 3;
  CHECK(buffer_resource(b, &sentinel) == StateError::BadArgument);
  CHECK(sentinel.word[7] == 0x77);

  // SET_RESOURCE at a slot, with the compute bit.
  uint32_t ib[16] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 16));
  CHECK(emit_resource(out, 176, r, false) == StateError::Ok);
  CHECK(out.used() == 10 && ib[0] == 0xC0086D00u && ib[1] == 1408 && ib[2] == r.word[0] && ib[9] == r.word[7]);
  uint32_t ib2[10] = {};
  AmdEvergreenWordWriter out2(ArrayView<uint32_t>(ib2, 10));
  CHECK(emit_resource(out2, 1023, r, true) == StateError::Ok);
  CHECK(ib2[0] == 0xC0086D02u && ib2[1] == 1023 * 8);
  uint32_t ib3[9] = {};
  AmdEvergreenWordWriter out3(ArrayView<uint32_t>(ib3, 9));
  CHECK(emit_resource(out3, 0, r, false) == StateError::NoRoom && out3.used() == 0);
  CHECK(emit_resource(out3, 1024, r, false) == StateError::BadIndex && out3.used() == 0);
}

void samplers() {
  SamplerState s;
  s.clamp_x = 2, s.clamp_y = 0, s.clamp_z = 6, s.mag_filter = 1, s.min_filter = 1, s.mip_filter = 2, s.max_anisotropy = 16;
  s.border_type = kBorderRegister, s.compare_function = 3, s.min_lod = 256, s.max_lod = 20 * 256, s.perf_mip = 1;
  s.lod_bias = -384;
  s.border_color[0] = 0x3F800000, s.border_color[1] = 0, s.border_color[2] = 0x3F000000, s.border_color[3] = 0x3F800000;
  SamplerWords w;
  CHECK(sampler_words(s, &w) == StateError::Ok);
  CHECK(w.word[0] == 0x00F90B82);
  CHECK(w.word[1] == 0x01F00100);
  CHECK(w.word[2] == 0x80003E80);
  SamplerState c = s;
  c.lod_bias = -10000, c.min_lod = -5;
  c.mc_coord_truncate = true, c.force_degamma = true, c.truncate_coord = true, c.disable_cube_wrap = true;
  c.aniso_bias = 0x3F, c.lod_bias_sec = 0x21;
  CHECK(sampler_words(c, &w) == StateError::Ok);
  CHECK(w.word[2] == (0x3000u | (0x21u << 14) | (1u << 20) | (1u << 21) | (0x3Fu << 22) | (1u << 28) | (1u << 29) | (1u << 31)));
  CHECK((w.word[1] & 0xFFF) == 0);
  c.lod_bias = 10000;
  CHECK(sampler_words(c, &w) == StateError::Ok && (w.word[2] & 0x3FFF) == 0x1000);

  uint32_t ib[16] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 16));
  CHECK(sampler_emit_words(s) == 12);
  CHECK(emit_sampler(out, Stage::VS, 2, s) == StateError::Ok);
  CHECK(out.used() == 12);
  CHECK(ib[0] == 0xC0036E00u && ib[1] == 60 && ib[2] == 0x00F90B82);
  CHECK(ib[5] == 0xC0056800u && ib[6] == 0x905 && ib[7] == 2 && ib[8] == 0x3F800000 && ib[10] == 0x3F000000);

  SamplerState plain;
  uint32_t ib2[5] = {};
  AmdEvergreenWordWriter out2(ArrayView<uint32_t>(ib2, 5));
  CHECK(sampler_emit_words(plain) == 5);
  CHECK(emit_sampler(out2, Stage::CS, 17, plain) == StateError::Ok);
  CHECK(ib2[0] == 0xC0036E02u && ib2[1] == 107 * 3 && ib2[2] == 0 && ib2[3] == (0xF00u << 12) && ib2[4] == 0x80000000u);

  uint32_t ib3[11] = {};
  AmdEvergreenWordWriter out3(ArrayView<uint32_t>(ib3, 11));
  CHECK(emit_sampler(out3, Stage::PS, 0, s) == StateError::NoRoom && out3.used() == 0);
  CHECK(emit_sampler(out3, Stage::PS, 18, plain) == StateError::BadIndex && out3.used() == 0);
  CHECK(emit_sampler(out3, Stage::FS, 0, plain) == StateError::BadIndex && out3.used() == 0);
  SamplerState bad = plain;
  bad.max_anisotropy = 3;
  CHECK(emit_sampler(out3, Stage::PS, 0, bad) == StateError::BadArgument && out3.used() == 0);
  bad = plain, bad.max_anisotropy = 0;
  CHECK(sampler_words(bad, &w) == StateError::BadArgument);
  bad = plain, bad.clamp_y = 8;
  CHECK(sampler_words(bad, &w) == StateError::BadArgument);
  bad = plain, bad.z_filter = 3;
  CHECK(sampler_words(bad, &w) == StateError::BadArgument);
  bad = plain, bad.chroma_key = 3;
  CHECK(sampler_words(bad, &w) == StateError::BadArgument);
  bad = plain, bad.perf_z = 16;
  CHECK(sampler_words(bad, &w) == StateError::FieldOverflow);
  bad = plain, bad.aniso_bias = 64;
  CHECK(sampler_words(bad, &w) == StateError::FieldOverflow);
}

void flushes() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  AmdEvergreenCacheFlusher flusher(cypress);
  FlushRequest r;
  r.ps_partial_flush = true, r.wait_3d_idle = true, r.color_targets = 0x803, r.depth = true, r.depth_meta = true;
  r.textures = true, r.constants = true;
  uint32_t cntl = 0;
  CHECK(flusher.coher_cntl(r, &cntl) && cntl == 0x1F9440C0);
  CHECK(flusher.flush_words(r) == 14);
  uint32_t ib[32] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 32));
  CHECK(flusher.emit_flush(out, r));
  const uint32_t expected[14] = {0xC0004600u, 0x410,      0xC0016800u, 0x10, 0x8000, 0xC0004600u, 0x2C,
                                 0xC0004600u, 0x16,       0xC0034300u, 0x1F9440C0, 0xFFFFFFFFu, 0, 10};
  CHECK(out.used() == 14);
  for (uint32_t i = 0; i < 14; ++i) CHECK(ib[i] == expected[i]);

  // Without a vertex cache the vertex-cache work goes to the texture cache.
  const AmdEvergreenChip cedar = chip_of(Family::Cedar);
  AmdEvergreenCacheFlusher cedar_flusher(cedar);
  FlushRequest k;
  k.constants = true;
  CHECK(cedar_flusher.coher_cntl(k, &cntl) && cntl == 0x08800000);
  CHECK(flusher.coher_cntl(k, &cntl) && cntl == 0x09000000);
  FlushRequest vb;
  vb.vertex_buffers = true;
  CHECK(cedar_flusher.coher_cntl(vb, &cntl) && cntl == 0x00800000);
  CHECK(flusher.coher_cntl(vb, &cntl) && cntl == 0x01000000);
  FlushRequest tex;
  tex.textures = true;
  CHECK(cedar_flusher.coher_cntl(tex, &cntl) && cntl == 0x00800000);
  CHECK(flusher.coher_cntl(tex, &cntl) && cntl == 0x01800000);
  FlushRequest so;
  so.streamout_buffers = 0x5;
  CHECK(flusher.coher_cntl(so, &cntl) && cntl == 0x19800014);
  CHECK(flusher.flush_words(so) == 7);
  FlushRequest wait_only;
  wait_only.wait_cp_dma_idle = true, wait_only.cs_partial_flush = true;
  CHECK(flusher.flush_words(wait_only) == 5);
  uint32_t ibw[5] = {};
  AmdEvergreenWordWriter outw(ArrayView<uint32_t>(ibw, 5));
  CHECK(flusher.emit_flush(outw, wait_only, true));
  CHECK(ibw[0] == 0xC0004602u && ibw[1] == 0x407 && ibw[2] == 0xC0016802u && ibw[4] == 0x100);

  // Cayman: after a dispatch the next SURFACE_SYNC is preceded by CS_PARTIAL_FLUSH and DEALLOC_STATE, once.
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  AmdEvergreenCacheFlusher cm(cayman);
  cm.note_dispatch();
  CHECK(cm.dispatch_pending());
  CHECK(cm.flush_words(tex) == 9);
  uint32_t ibc[16] = {};
  AmdEvergreenWordWriter outc(ArrayView<uint32_t>(ibc, 16));
  CHECK(cm.emit_flush(outc, tex));
  CHECK(outc.used() == 9 && ibc[0] == 0xC0004600u && ibc[1] == 0x407 && ibc[2] == 0xC0001400u && ibc[3] == 0);
  CHECK(ibc[4] == 0xC0034300u && ibc[5] == 0x01800000);
  CHECK(!cm.dispatch_pending() && cm.flush_words(tex) == 5);
  // A flush without a SURFACE_SYNC leaves the rule pending.
  cm.note_dispatch();
  FlushRequest ps_only;
  ps_only.ps_partial_flush = true;
  CHECK(cm.flush_words(ps_only) == 2);
  uint32_t ibp[2] = {};
  AmdEvergreenWordWriter outp(ArrayView<uint32_t>(ibp, 2));
  CHECK(cm.emit_flush(outp, ps_only) && cm.dispatch_pending());
  // The Evergreen path has no such rule.
  flusher.note_dispatch();
  CHECK(!flusher.dispatch_pending());

  // Failures write nothing and keep the state.
  uint32_t ibf[8] = {};
  AmdEvergreenWordWriter outf(ArrayView<uint32_t>(ibf, 8));
  FlushRequest bad;
  bad.color_targets = 1u << 12;
  CHECK(!flusher.coher_cntl(bad, &cntl) && flusher.flush_words(bad) == 0 && !flusher.emit_flush(outf, bad));
  bad = FlushRequest{}, bad.streamout_buffers = 0x10;
  CHECK(!flusher.emit_flush(outf, bad));
  CHECK(!flusher.emit_flush(outf, FlushRequest{}));   // flushes nothing
  CHECK(!cm.emit_flush(outf, tex));                   // 9 words do not fit in 8
  CHECK(outf.used() == 0 && cm.dispatch_pending());
}

}  // namespace

int main() {
  programs();
  stages();
  constants_and_blocks();
  textures();
  buffers();
  samplers();
  flushes();
  CHECK(state_error_name(StateError::NoRoom)[0] != '\0');
  if (g_failed != 0) {
    printf("AmdEvergreenShaderStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenShaderStateTest: passed\n");
  return 0;
}
