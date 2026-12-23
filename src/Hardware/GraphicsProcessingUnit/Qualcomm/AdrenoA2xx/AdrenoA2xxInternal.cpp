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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {
constexpr uint32_t bit_length(uint64_t v) { return v == 0 ? 0u : 64u - static_cast<uint32_t>(__builtin_clzll(v)); }
}  // namespace

uint32_t float_bits_of_ratio(uint32_t num, uint32_t den) {
  if (num == 0 || den == 0) [[unlikely]] return 0;
  // Find k with 2^24 <= num x 2^k / den < 2^25: the quotient then holds the 24 mantissa bits and one rounding bit. The estimate from the bit lengths
  // is off by at most one; both operands stay below 2^58.
  int32_t k = static_cast<int32_t>(bit_length(den)) + 24 - static_cast<int32_t>(bit_length(num));
  uint64_t q = 0, r = 0;
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    const uint64_t a = k >= 0 ? uint64_t{num} << k : uint64_t{num};
    const uint64_t b = k >= 0 ? uint64_t{den} : uint64_t{den} << -k;
    q = a / b;
    r = a % b;
    if (q >= (uint64_t{1} << 25)) {
      --k;
    } else if (q < (uint64_t{1} << 24)) {
      ++k;
    } else {
      break;
    }
  }
  uint64_t mantissa = q >> 1;
  const bool round = (q & 1u) != 0, sticky = r != 0;
  mantissa += round & (sticky | ((mantissa & 1u) != 0));
  int32_t exponent = 151 - k;   // value = mantissa x 2^(1 - k), mantissa in [2^23, 2^24)
  if (mantissa == (uint64_t{1} << 24)) {
    mantissa >>= 1;
    ++exponent;
  }
  return static_cast<uint32_t>(exponent) << 23 | (static_cast<uint32_t>(mantissa) & 0x7FFFFFu);
}

Optional<uint32_t> unit_float_times(uint32_t bits, uint32_t scale) {
  if ((bits & 0x7FFFFFFFu) == 0) return 0u;
  if ((bits >> 31) != 0 || bits > kFloatOne) [[unlikely]] return {};   // negative, above 1, infinity or NaN
  const uint32_t biased = bits >> 23;
  const uint64_t mantissa = biased == 0 ? (bits & 0x7FFFFFu) : ((bits & 0x7FFFFFu) | 0x800000u);
  const uint32_t shift = biased == 0 ? 149u : 150u - biased;   // value = mantissa x 2^-shift, shift >= 23
  const uint64_t product = mantissa * scale;                     // below 2^56
  return static_cast<uint32_t>(shift >= 64 ? 0 : product >> shift);
}

bool helper_buffer_contents(ArrayView<uint32_t> out, uint32_t screen_scissor_br) {
  if (out.size() < kHelperBufferDwords) [[unlikely]] return false;
  const uint32_t values[kHelperBufferDwords] = {
      kFloatMinusOne, kFloatOne, kFloatOne,  kFloatOne, kFloatOne, kFloatOne, kFloatMinusOne, kFloatMinusOne, kFloatOne,   // positions
      kFloatZero, kFloatZero, kFloatOne, kFloatZero, kFloatZero, kFloatOne,                                               // texture coordinates
      screen_scissor_br,                                                                                                   // byte 60
      0, 0,                                                                                                                // zero indices
  };
  return out.first(kHelperBufferDwords).copy_from(ArrayView<const uint32_t>(values, kHelperBufferDwords));
}

namespace {

isa::AluInstruction move_to(uint8_t dest, bool export_data, isa::AluSource source) {
  isa::AluInstruction a;
  a.vector_opcode = isa::kVecMaxv;   // MAXv a, a: a move
  a.vector_dest = dest;
  a.vector_write_mask = 0xF;
  a.export_data = export_data;
  a.src[0] = source;
  a.src[1] = source;
  return a;
}
isa::AluSource register_source(uint8_t r) {
  isa::AluSource s;
  s.index = r;
  return s;
}
isa::AluSource constant(uint8_t c) {
  isa::AluSource s;
  s.is_register = false;
  s.index = c;
  return s;
}
isa::VertexFetch helper_fetch(uint8_t dst, uint8_t sub_slot, uint8_t format, uint8_t stride, uint16_t dst_swizzle) {
  isa::VertexFetch f;
  f.dst_reg = dst;
  f.const_index = static_cast<uint8_t>(kInternalVertexSlot);
  f.const_index_sel = sub_slot;
  f.format = format;
  f.stride = stride;
  f.dst_swizzle = dst_swizzle;
  return f;
}

// VS: R1 = position (slot 26.0, 32_32_32_FLOAT, XYZ1); export position; with `texcoords` R2 = slot 26.1 (32_32_FLOAT, XY01) as parameter 0, else
// parameter 0 = R1 (a vertex shader always allocates its parameter buffer).
isa::ProgramError build_vs(allocators::IAllocator& allocator, bool texcoords, ShaderProgram& out) {
  namespace sf = reg::e::a2xx_sq_surfaceformat;
  isa::ProgramBuilder b(allocator);
  b.vertex_fetch(helper_fetch(1, 0, sf::kFmt32_32_32Float, 12, isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZ, isa::kDstOne)));
  if (texcoords) b.vertex_fetch(helper_fetch(2, 1, sf::kFmt32_32Float, 8, isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZero, isa::kDstOne)));
  b.alloc(isa::kBufferSqPosition, 0);
  b.alu(move_to(isa::kExportVsPosition, true, register_source(1)));
  b.alloc(isa::kBufferSqParameterPixel, 0);
  b.alu(move_to(0, true, register_source(texcoords ? 2 : 1)));
  return b.finish(out.words, &out.info);
}

}  // namespace

isa::ProgramError InternalPrograms::build() {
  built_ = false;
  isa::ProgramError error = build_vs(allocator_, false, solid_vs);
  if (error != isa::ProgramError::None) [[unlikely]] return error;
  error = build_vs(allocator_, true, blit_vs);
  if (error != isa::ProgramError::None) [[unlikely]] return error;
  {
    // PS: colour 0 = C0.
    isa::ProgramBuilder b(allocator_);
    b.alloc(isa::kBufferSqParameterPixel, 0);
    b.alu(move_to(0, true, constant(0)));
    error = b.finish(solid_ps.words, &solid_ps.info);
    if (error != isa::ProgramError::None) [[unlikely]] return error;
  }
  {
    // PS: R0 = texture 0 at R0.xy (point filters, no mipmapping, 2D), colour 0 = R0.
    isa::ProgramBuilder b(allocator_);
    isa::TextureFetch t;
    t.dst_swizzle = isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZ, isa::kDstW);
    t.src_swizzle = isa::tex_source_swizzle(0, 1, 2);
    t.mag_filter = isa::kTexFilterPoint;
    t.min_filter = isa::kTexFilterPoint;
    t.mip_filter = isa::kTexFilterBasemap;
    t.dimension = isa::kDimension2d;
    b.texture_fetch(t);
    b.alloc(isa::kBufferSqParameterPixel, 0);
    b.alu(move_to(0, true, register_source(0)));
    error = b.finish(blit_ps.words, &blit_ps.info);
    if (error != isa::ProgramError::None) [[unlikely]] return error;
  }
  built_ = true;
  return isa::ProgramError::None;
}

void emit_program(StreamWriter& out, const ShaderProgram& vs, const ShaderProgram& ps, const ProgramState& state) {
  if (state.vs_parameters < 1 || state.vs_parameters > 16 || state.ps_inputs > 15 || vs.words.count() == 0 || ps.words.count() == 0) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  im_load_immediate(out, ShaderStage::Vertex, 0, vs.words.view());
  im_load_immediate(out, ShaderStage::Pixel, 0, ps.words.view());
  const uint32_t cntl = reg::kSqProgramCntl_VsRegs.place(program_regs_field(vs.info.highest_register)) |
                        reg::kSqProgramCntl_PsRegs.place(program_regs_field(ps.info.highest_register)) | reg::kSqProgramCntl_VsResource.place(1) |
                        reg::kSqProgramCntl_PsResource.place(1) | reg::kSqProgramCntl_VsExportCount.place(state.vs_parameters - 1) |
                        reg::kSqProgramCntl_VsExportMode.place(0) | reg::kSqProgramCntl_PsExportMode.place(2);
  set_context_register(out, reg::kSqProgramCntl, cntl);
  set_context_register(out, reg::kSqContextMisc,
                       reg::kSqContextMisc_ScSampleCntl.place(reg::e::a2xx_sq_sample_cntl::kCentersOnly) |
                           reg::kSqContextMisc_ParamGenPos.place(state.ps_inputs));
  set_context_register(out, reg::kSqInterpolatorCntl, 0xFFFFFFFFu);
}

void emit_helper_vertices(StreamWriter& out, uint32_t helper_address, bool texcoords, uint32_t texcoord_address) {
  uint32_t c[2] = {};
  if (!vertex_constant(helper_address + kHelperPositionsOffset, kHelperPositionsBytes, ArrayView<uint32_t>(c, 2))) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  set_constant(out, ConstantSpace::Fetch, vertex_constant_offset(kInternalVertexSlot, 0), ArrayView<const uint32_t>(c, 2));
  if (!texcoords) return;
  if (!vertex_constant(texcoord_address, kHelperTexcoordsBytes, ArrayView<uint32_t>(c, 2))) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  set_constant(out, ConstantSpace::Fetch, vertex_constant_offset(kInternalVertexSlot, 1), ArrayView<const uint32_t>(c, 2));
}

}  // namespace hardware::adreno_a2xx
