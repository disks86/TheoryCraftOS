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

// The restore and resolve programs of tiled rendering; see AdrenoA4xxBlit.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using gcn::TgsiDst;
using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;
namespace ir3 = hardware::adreno_ir3;
using formats::ApiFormat;

namespace {

void reject(StreamWriter& out) { out.reject(WriterError::BadArgument); }

TgsiDst dst(TgsiFile file, uint16_t index, uint8_t mask = 0xf) {
  TgsiDst d;
  d.file = file;
  d.index = index;
  d.mask = mask;
  return d;
}

TgsiSrc src(TgsiFile file, uint16_t index, int8_t broadcast = -1) {
  TgsiSrc s;
  s.file = file;
  s.index = index;
  if (broadcast >= 0)
    for (uint8_t& c : s.swizzle) c = static_cast<uint8_t>(broadcast);
  return s;
}

TgsiInst mov(TgsiDst d, TgsiSrc s) {
  TgsiInst i;
  i.op = TgsiOp::Mov;
  i.dst = d;
  i.src[0] = s;
  i.src_count = 1;
  return i;
}

TgsiInst tex(TgsiDst d, TgsiSrc coord, uint8_t sampler) {
  TgsiInst i;
  i.op = TgsiOp::Tex;
  i.dst = d;
  i.src[0] = coord;
  i.src_count = 1;
  i.sampler = sampler;
  return i;
}

TgsiInst end() {
  TgsiInst i;
  i.op = TgsiOp::End;
  return i;
}

[[nodiscard]] bool add(TgsiShader& p, const TgsiInst& i) { return p.instructions.push_back(i); }

// A fragment shader whose IN[0] is the perspective GENERIC[0] coordinate, with `samplers` 2D samplers.
void fragment_header(TgsiShader& p, uint32_t samplers) {
  p.fragment = true;
  p.inputs = 1;
  p.input_semantic[0] = TgsiSemantic::Generic;
  p.samplers = samplers;
  for (uint32_t s = 0; s < samplers; ++s) p.sampler_target[s] = TgsiShader::kTarget2D;
}

bool aligned_buffer(uint32_t address) { return address != 0 && (address & 3) == 0; }

// The vertex fetch of a blit or solid VS: IN[0] the position (4 x binary32, stride 16), IN[1] (blit only) the coordinate (2 x binary32,
// stride 8), each into the register the compiler gave it.
void emit_blit_fetch(StreamWriter& out, const AdrenoA4xxShader& vs, uint32_t positions, uint32_t coordinates) {
  const gpu::ShaderMetadata& md = vs.binary.metadata;
  VertexAttribute attributes[2];
  uint32_t count = 0;
  for (uint32_t i = 0; i < md.input_count && i < 2; ++i) {
    const uint8_t mask = ir3::target_input_mask(md.target, i);
    if (mask == 0 || md.inputs[i].location == gpu::ShaderLink::kNoLocation) continue;
    VertexAttribute& a = attributes[count++];
    a.regid = static_cast<uint8_t>(md.inputs[i].location);
    a.write_mask = mask;
    if (i == 0) {
      a.address = positions;
      a.size = kRectPositionBytes;
      a.stride = 16;
      a.format = ApiFormat::R32G32B32A32_FLOAT;
    } else {
      a.address = coordinates;
      a.size = kRestoreCoordinateBytes;
      a.stride = 8;
      a.format = ApiFormat::R32G32_FLOAT;
    }
  }
  VertexInputs inputs;
  inputs.attributes = ArrayView<const VertexAttribute>(attributes, count);
  inputs.dummy_address = positions;
  emit_vertex_fetch(out, inputs);
}

ProgramState blit_state(const AdrenoA4xxBlitPrograms& p, AdrenoA4xxBlitPrograms::Program fs) {
  ProgramState s;
  s.vs.shader = &p.shader(AdrenoA4xxBlitPrograms::kBlitVs);
  s.vs.address = p.address(AdrenoA4xxBlitPrograms::kBlitVs);
  s.fs.shader = &p.shader(fs);
  s.fs.address = p.address(fs);
  return s;
}

// The samplers and textures of a restore, then RB_RENDER_COMPONENTS and the draw.
void emit_restore_resources(StreamWriter& out, const uint32_t (*descriptors)[8], uint32_t count, uint32_t colour_targets) {
  uint32_t samplers[2 * kMaxRenderTargets];
  uint32_t one[2];
  restore_sampler(one);
  for (uint32_t i = 0; i < count; ++i) {
    samplers[2 * i] = one[0];
    samplers[2 * i + 1] = one[1];
  }
  emit_samplers(out, Stage::Fragment, ArrayView<const uint32_t>(samplers, 2 * count), true);
  emit_textures(out, Stage::Fragment, ArrayView<const uint32_t>(&descriptors[0][0], 8 * count));
  out.write_register(reg::kRbRenderComponents, render_components(colour_targets));
  emit_rect_draw(out);
}

}  // namespace

AdrenoA4xxBlitPrograms::AdrenoA4xxBlitPrograms(allocators::IAllocator& allocator)
    : allocator_(allocator),
      shaders_{AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator),
               AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator),
               AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator), AdrenoA4xxShader(allocator),
               AdrenoA4xxShader(allocator)} {}

ShaderError AdrenoA4xxBlitPrograms::build(const ChipInfo& chip, Program which) {
  TgsiShader p(allocator_);
  bool ok = true;
  uint32_t colour_targets = 1;
  switch (which) {
    case kSolidVs:
    case kBlitVs: {
      const bool blit = which == kBlitVs;
      p.inputs = blit ? 2 : 1;
      p.outputs = blit ? 2 : 1;
      p.output_semantic[0] = TgsiSemantic::Position;
      ok &= add(p, mov(dst(TgsiFile::Out, 0), src(TgsiFile::In, 0)));
      if (blit) {
        p.output_semantic[1] = TgsiSemantic::Generic;
        ok &= add(p, mov(dst(TgsiFile::Out, 1, 0x3), src(TgsiFile::In, 1)));
      }
      break;
    }
    case kSolidFs:
      p.fragment = true;
      p.outputs = 1;
      p.consts = 1;
      p.output_semantic[0] = TgsiSemantic::Color;
      ok &= add(p, mov(dst(TgsiFile::Out, 0), src(TgsiFile::Const, 0)));
      break;
    case kDepthFs:
      // depth = TEX(SAMP[0]).x
      fragment_header(p, 1);
      p.outputs = 1;
      p.temps = 1;
      p.output_semantic[0] = TgsiSemantic::Position;
      ok &= add(p, tex(dst(TgsiFile::Temp, 0), src(TgsiFile::In, 0), 0));
      ok &= add(p, mov(dst(TgsiFile::Out, 0, 0x4), src(TgsiFile::Temp, 0, 0)));
      break;
    case kDepthStencilFs:
      // The stencil plane as colour 0 from SAMP[0], depth = TEX(SAMP[1]).x.
      fragment_header(p, 2);
      p.outputs = 2;
      p.temps = 1;
      p.output_semantic[0] = TgsiSemantic::Color;
      p.output_semantic[1] = TgsiSemantic::Position;
      ok &= add(p, tex(dst(TgsiFile::Out, 0), src(TgsiFile::In, 0), 0));
      ok &= add(p, tex(dst(TgsiFile::Temp, 0), src(TgsiFile::In, 0), 1));
      ok &= add(p, mov(dst(TgsiFile::Out, 1, 0x4), src(TgsiFile::Temp, 0, 0)));
      break;
    default: {
      // kBlitFs1 .. kBlitFs8: COLOR[i] = TEX(SAMP[i]).
      const uint32_t n = static_cast<uint32_t>(which - kBlitFs1) + 1;
      fragment_header(p, n);
      p.outputs = n;
      colour_targets = n;
      for (uint32_t i = 0; i < n; ++i) {
        p.output_semantic[i] = TgsiSemantic::Color;
        p.output_semantic_index[i] = static_cast<uint8_t>(i);
        ok &= add(p, tex(dst(TgsiFile::Out, static_cast<uint16_t>(i)), src(TgsiFile::In, 0), static_cast<uint8_t>(i)));
      }
      break;
    }
  }
  ok &= add(p, end());
  if (!ok) [[unlikely]] {
    message_ = "out of memory";
    return ShaderError::OutOfMemory;
  }
  gpu::ShaderSource source;
  source.stage = p.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.parsed = &p;
  ShaderCompileOptions options;
  options.color_targets = colour_targets;
  const ShaderError e = compile_shader(allocator_, chip, source, options, shaders_[which]);
  if (e != ShaderError::None) [[unlikely]] message_ = shaders_[which].binary.message;
  return e;
}

ShaderError AdrenoA4xxBlitPrograms::compile(const ChipInfo& chip) {
  ready_ = placed_ = false;
  message_ = "";
  uint32_t offset = 0;
  for (uint32_t i = 0; i < kCount; ++i) {
    const ShaderError e = build(chip, static_cast<Program>(i));
    if (e != ShaderError::None) [[unlikely]] return e;
    offsets_[i] = offset;
    offset += static_cast<uint32_t>(shaders_[i].binary.code.size());
  }
  ready_ = true;
  return ShaderError::None;
}

uint32_t AdrenoA4xxBlitPrograms::code_bytes() const {
  if (!ready_) return 0;
  return offsets_[kCount - 1] + static_cast<uint32_t>(shaders_[kCount - 1].binary.code.size());
}

bool AdrenoA4xxBlitPrograms::write_code(ByteView buffer) const {
  if (!ready_ || buffer.size() < code_bytes()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kCount; ++i) {
    const ConstByteView code = shaders_[i].binary.code.view();
    if (!buffer.subview(offsets_[i], code.size()).copy_from(code)) [[unlikely]] return false;
  }
  return true;
}

bool AdrenoA4xxBlitPrograms::place(uint32_t gpu_address) {
  if (!ready_ || gpu_address == 0 || (gpu_address & (kShaderUnitBytes - 1)) != 0 || gpu_address > UINT32_MAX - code_bytes()) [[unlikely]] {
    return false;
  }
  for (uint32_t i = 0; i < kCount; ++i) addresses_[i] = gpu_address + offsets_[i];
  placed_ = true;
  return true;
}

void restore_sampler(uint32_t (&out)[2]) {
  SamplerDesc d;
  d.mag = d.min = Filter::Nearest;
  d.mip = MipFilter::None;
  d.wrap_s = d.wrap_t = Wrap::ClampToEdge;
  d.wrap_r = Wrap::Repeat;
  // Valid by construction: anisotropy 1, no compare, finite LODs.
  if (!sampler_descriptor(d, out)) [[unlikely]] out[0] = out[1] = 0;
}

void empty_texture_descriptor(uint32_t (&out)[8]) {
  constexpr uint32_t kOne = 5;   // a4xx_tex_swiz ONE
  for (uint32_t& w : out) w = 0;
  out[0] = reg::kTexConst0_SwizX.place(kOne) | reg::kTexConst0_SwizY.place(kOne) | reg::kTexConst0_SwizZ.place(kOne) |
           reg::kTexConst0_SwizW.place(kOne);
}

void emit_restore_color(StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, const MrtState& mrt, ArrayView<const TextureView> sources,
                        const BlitBuffers& buffers) {
  if (!out.ok()) [[unlikely]] return;
  const uint64_t n = mrt.targets.size();
  if (!programs.ready() || !programs.placed() || n == 0 || n > kMaxRenderTargets || sources.size() != n || !mrt.gmem ||
      !aligned_buffer(buffers.positions) || !aligned_buffer(buffers.coordinates)) [[unlikely]]
    return reject(out);
  uint32_t descriptors[kMaxRenderTargets][8];
  RenderTarget targets[kMaxRenderTargets];
  ProgramState state = blit_state(programs, static_cast<AdrenoA4xxBlitPrograms::Program>(AdrenoA4xxBlitPrograms::kBlitFs1 + (n - 1)));
  for (uint64_t i = 0; i < n; ++i) {
    uint32_t (&d)[8] = descriptors[i];
    if (sources[i].layout == nullptr) {
      empty_texture_descriptor(d);
    } else {
      TextureView view = sources[i];
      view.srgb_decode = false;
      if (!texture_descriptor(view, d)) [[unlikely]] return reject(out);
    }
    targets[i] = mrt.targets[i];
    targets[i].srgb = false;
    state.targets[i].format = mrt.targets[i].stencil_plane ? ApiFormat::S8_UINT : mrt.targets[i].format;
    state.targets[i].srgb = false;
    if (!color_format(state.targets[i].format.value()).has_value()) [[unlikely]] return reject(out);
  }
  MrtState gmem = mrt;
  gmem.targets = ArrayView<const RenderTarget>(targets, n);
  emit_blit_fetch(out, programs.shader(AdrenoA4xxBlitPrograms::kBlitVs), buffers.positions, buffers.coordinates);
  emit_program(out, state);
  emit_mrt(out, gmem);
  emit_restore_resources(out, descriptors, static_cast<uint32_t>(n), static_cast<uint32_t>(n));
}

void emit_restore_depth(StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, const BinLayout& layout, ApiFormat format,
                        const TextureView& depth, const TextureView* stencil, const BlitBuffers& buffers) {
  if (!out.ok()) [[unlikely]] return;
  const bool with_stencil = format == ApiFormat::Z32_FLOAT_S8X24_UINT;
  if (!programs.ready() || !programs.placed() || (format != ApiFormat::Z32_FLOAT && !with_stencil) || (with_stencil && stencil == nullptr) ||
      depth.layout == nullptr || !aligned_buffer(buffers.positions) || !aligned_buffer(buffers.coordinates)) [[unlikely]]
    return reject(out);
  uint32_t descriptors[2][8];
  uint32_t (&first)[8] = descriptors[0];
  uint32_t (&second)[8] = descriptors[1];
  TextureView d = depth;
  d.srgb_decode = false;
  ProgramState state = blit_state(programs, with_stencil ? AdrenoA4xxBlitPrograms::kDepthStencilFs : AdrenoA4xxBlitPrograms::kDepthFs);
  state.depth_stencil_bound = true;
  RenderTarget plane;
  if (with_stencil) {
    if (!texture_descriptor(*stencil, first) || !texture_descriptor(d, second)) [[unlikely]] return reject(out);
    plane.format = ApiFormat::S8_UINT;
    plane.stencil_plane = true;
    plane.srgb = false;
    plane.gmem_base = layout.stencil_base;
    state.targets[0].format = ApiFormat::S8_UINT;
    state.targets[0].srgb = false;
  } else if (!texture_descriptor(d, first)) [[unlikely]] {
    return reject(out);
  }
  emit_restore_depth_state(out);
  emit_blit_fetch(out, programs.shader(AdrenoA4xxBlitPrograms::kBlitVs), buffers.positions, buffers.coordinates);
  emit_program(out, state);
  if (with_stencil) {
    MrtState mrt;
    mrt.targets = ArrayView<const RenderTarget>(&plane, 1);
    mrt.gmem = true;
    mrt.bin_width = layout.bin_width;
    emit_mrt(out, mrt);
  }
  emit_restore_resources(out, descriptors, with_stencil ? 2 : 1, with_stencil ? 1 : 0);
}

void emit_resolve_program(StreamWriter& out, const AdrenoA4xxBlitPrograms& programs, uint32_t positions) {
  if (!out.ok()) [[unlikely]] return;
  if (!programs.ready() || !programs.placed() || !aligned_buffer(positions)) [[unlikely]] return reject(out);
  ProgramState state;
  state.vs.shader = &programs.shader(AdrenoA4xxBlitPrograms::kSolidVs);
  state.vs.address = programs.address(AdrenoA4xxBlitPrograms::kSolidVs);
  state.fs.shader = &programs.shader(AdrenoA4xxBlitPrograms::kSolidFs);
  state.fs.address = programs.address(AdrenoA4xxBlitPrograms::kSolidFs);
  emit_blit_fetch(out, programs.shader(AdrenoA4xxBlitPrograms::kSolidVs), positions, 0);
  emit_program(out, state);
  const uint32_t zero[4] = {0, 0, 0, 0};
  emit_constants(out, Stage::Fragment, 0, ArrayView<const uint32_t>(zero, 4));
}

}  // namespace hardware::adreno_a4xx
