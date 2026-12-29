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

// The programs of the 11.15 helper draws, assembled with the unit's own assembler (AmdR600Isa) and fetch-shader generator. Pixel
// inputs: on R6xx/R7xx the SPI writes interpolated parameter i into GPR i before the pixel shader starts, so parameter 0 (the
// texture coordinate of the rectangle) is in R0.
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600FetchShader.hpp"

namespace hardware::amd_r600 {

namespace {

using St = AmdR600AsmStatus;

AmdR600FormatId format_id(const char* name) {
  AmdR600FormatId id = 0;
  (void)find_format(name, &id);   // the names below are rows of the companion (checked by the unit test)
  return id;
}

AmdR600Export colour_export(uint32_t target, uint32_t gpr) {
  AmdR600Export e;
  e.type = AmdR600ExportType::Pixel;
  e.array_base = static_cast<uint16_t>(target);
  e.gpr = static_cast<uint8_t>(gpr);
  return e;
}

St call_fetch_shader(AmdR600Assembler& a) {
  AmdR600CfFlow call;
  call.op = AmdR600CfOp::CallFs;
  return a.flow(call);
}

// FS of the rectangle: position (float4 at 0) into R1, texture coordinate (float4 at 16) into R2.
St rect_fetch(const AmdR600Chip& chip, allocators::IAllocator& allocator, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600VertexElement e[2];
  e[0].format = format_id("R32G32B32A32_FLOAT");
  e[1].format = e[0].format;
  e[1].offset = 16;
  return build_fetch_shader(chip, ArrayView<const AmdR600VertexElement>(e, 2), false, allocator, out, info);
}

St rect_vertex(const AmdR600Chip& chip, allocators::IAllocator& allocator, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Vertex, allocator);
  (void)call_fetch_shader(a);
  AmdR600Export pos;
  pos.type = AmdR600ExportType::Position;
  pos.array_base = 60;
  pos.gpr = 1;
  (void)a.export_(pos);
  AmdR600Export param;
  param.type = AmdR600ExportType::Parameter;
  param.gpr = 2;
  (void)a.export_(param);
  return a.finish(out, info);
}

AmdR600TexInstr unnormalised_sample(uint32_t src_gpr) {
  AmdR600TexInstr t;
  t.op = AmdR600FetchOp::Sample;
  t.src_gpr = static_cast<uint8_t>(src_gpr);
  for (bool& n : t.coord_normalized) n = false;
  return t;
}

St copy_pixel(const AmdR600Chip& chip, allocators::IAllocator& allocator, bool depth, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Pixel, allocator);
  (void)a.texture(unnormalised_sample(0));
  AmdR600Export e = colour_export(depth ? 61 : 0, 0);
  if (depth) {
    e.swizzle[1] = kSelNone;
    e.swizzle[2] = kSelNone;
    e.swizzle[3] = kSelNone;
  }
  (void)a.export_(e);
  return a.finish(out, info);
}

// LD takes integer texel coordinates: x, y, layer and the sample index (in .w) are converted from the interpolated floats (pixel
// centres, truncated). FLT_TO_INT runs in the trans slot only, one channel per group.
St copy_msaa_pixel(const AmdR600Chip& chip, allocators::IAllocator& allocator, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Pixel, allocator);
  for (uint32_t c = 0; c < 4; ++c) {
    AmdR600AluInstr i;
    i.op = AmdR600AluOp::FltToInt;
    i.src[0] = AmdR600AluSrc::gpr(0, c);
    i.dst_gpr = 1;
    i.dst_chan = static_cast<uint8_t>(c);
    (void)a.alu_group(ArrayView<const AmdR600AluInstr>(&i, 1));
  }
  AmdR600TexInstr t;
  t.op = AmdR600FetchOp::Ld;
  t.src_gpr = 1;
  for (bool& n : t.coord_normalized) n = false;
  (void)a.texture(t);
  (void)a.export_(colour_export(0, 0));
  return a.finish(out, info);
}

St pass_pixel(const AmdR600Chip& chip, allocators::IAllocator& allocator, bool masked, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Pixel, allocator);
  AmdR600Export e = colour_export(0, 0);
  if (masked) {
    for (uint8_t& s : e.swizzle) s = kSelNone;
  }
  (void)a.export_(e);
  return a.finish(out, info);
}

St clear_pixel(const AmdR600Chip& chip, allocators::IAllocator& allocator, uint32_t targets, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Pixel, allocator);
  AmdR600AluInstr g[4];
  for (uint32_t c = 0; c < 4; ++c) {
    g[c].op = AmdR600AluOp::Mov;
    g[c].src[0] = AmdR600AluSrc::constant(0, 0, c);
    g[c].dst_gpr = 0;
    g[c].dst_chan = static_cast<uint8_t>(c);
  }
  (void)a.alu_group(ArrayView<const AmdR600AluInstr>(g, 4));
  for (uint32_t t = 0; t < targets; ++t) (void)a.export_(colour_export(t, 0));
  return a.finish(out, info);
}

St fill_fetch(const AmdR600Chip& chip, allocators::IAllocator& allocator, uint32_t components, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  constexpr const char* kNames[4] = {"R32_UINT", "R32G32_UINT", "R32G32B32_UINT", "R32G32B32A32_UINT"};
  AmdR600VertexElement e;
  e.format = format_id(kNames[(components - 1) & 3]);
  return build_fetch_shader(chip, ArrayView<const AmdR600VertexElement>(&e, 1), false, allocator, out, info);
}

// MEM_STREAM0 of R1: ELEM_SIZE = components - 1 with 3 for three components (3 is written as 4 with junk at the end), ARRAY_SIZE
// 0xFFF as the burst limit (Mesa r600_shader.c, emit_streamout; status file gap). The position and parameter exports the assembler
// requires of a vertex shader are never rasterized: the fill runs with rasterizer discard.
St fill_vertex(const AmdR600Chip& chip, allocators::IAllocator& allocator, uint32_t components, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  AmdR600Assembler a(chip, AmdR600ShaderStage::Vertex, allocator);
  (void)call_fetch_shader(a);
  AmdR600MemExport m;
  m.op = AmdR600CfOp::MemStream0;
  m.gpr = 1;
  m.array_base = 0;
  m.array_size = 0xFFF;
  m.comp_mask = static_cast<uint8_t>((1u << components) - 1);
  m.elem_size = static_cast<uint8_t>(components == 3 ? 3 : components - 1);
  (void)a.mem_export(m);
  AmdR600Export pos;
  pos.type = AmdR600ExportType::Position;
  pos.array_base = 60;
  pos.gpr = 1;
  (void)a.export_(pos);
  AmdR600Export param;
  param.type = AmdR600ExportType::Parameter;
  param.gpr = 1;
  (void)a.export_(param);
  return a.finish(out, info);
}

}  // namespace

void AmdR600BlitShaders::place(uint32_t handle, uint64_t base) {
  auto put = [&](AmdR600BlitProgram& p) {
    p.where.handle = handle;
    p.where.offset += base;
  };
  put(rect_fetch);
  put(rect_vertex);
  put(copy);
  put(copy_msaa);
  put(copy_depth);
  put(pass);
  put(empty);
  for (AmdR600BlitProgram& p : clear) put(p);
  for (AmdR600BlitProgram& p : fill_fetch) put(p);
  for (AmdR600BlitProgram& p : fill_vertex) put(p);
}

AmdR600AsmStatus build_blit_shaders(const AmdR600Chip& chip, allocators::IAllocator& allocator, List<uint32_t>& image,
                                    AmdR600BlitShaders* shaders) {
  image.clear();
  *shaders = AmdR600BlitShaders{};
  List<uint32_t> program(allocator);
  // Appends the program just built at the next 256-byte boundary (64 words).
  auto add = [&](St status, AmdR600BlitProgram& slot) -> St {
    if (status != St::Ok) [[unlikely]] return status;
    const uint64_t at = (image.count() + 63) & ~uint64_t{63};
    while (image.count() < at) {
      if (!image.push_back(0)) [[unlikely]] return St::OutOfMemory;
    }
    if (!image.append(program.view())) [[unlikely]] return St::OutOfMemory;
    slot.where = {0, at * 4};
    return St::Ok;
  };
  St s = add(rect_fetch(chip, allocator, program, &shaders->rect_fetch.info), shaders->rect_fetch);
  if (s == St::Ok) s = add(rect_vertex(chip, allocator, program, &shaders->rect_vertex.info), shaders->rect_vertex);
  if (s == St::Ok) s = add(copy_pixel(chip, allocator, false, program, &shaders->copy.info), shaders->copy);
  if (s == St::Ok) s = add(copy_msaa_pixel(chip, allocator, program, &shaders->copy_msaa.info), shaders->copy_msaa);
  if (s == St::Ok) s = add(copy_pixel(chip, allocator, true, program, &shaders->copy_depth.info), shaders->copy_depth);
  if (s == St::Ok) s = add(pass_pixel(chip, allocator, false, program, &shaders->pass.info), shaders->pass);
  if (s == St::Ok) s = add(pass_pixel(chip, allocator, true, program, &shaders->empty.info), shaders->empty);
  for (uint32_t n = 0; n < kBlitClearTargets && s == St::Ok; ++n) {
    s = add(clear_pixel(chip, allocator, n + 1, program, &shaders->clear[n].info), shaders->clear[n]);
  }
  for (uint32_t n = 0; n < kBlitFillComponents && s == St::Ok; ++n) {
    s = add(fill_fetch(chip, allocator, n + 1, program, &shaders->fill_fetch[n].info), shaders->fill_fetch[n]);
    if (s == St::Ok) s = add(fill_vertex(chip, allocator, n + 1, program, &shaders->fill_vertex[n].info), shaders->fill_vertex[n]);
  }
  if (s != St::Ok) [[unlikely]] {
    image.clear();
    *shaders = AmdR600BlitShaders{};
  }
  return s;
}

}  // namespace hardware::amd_r600
