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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600FetchShader.hpp"

namespace hardware::amd_r600 {

uint32_t instance_divisor_literal(uint32_t divisor) {
  if (divisor <= 1) return 0;
  return static_cast<uint32_t>((uint64_t{1} << 32) / divisor + 1);
}

AmdR600AsmStatus build_fetch_shader(const AmdR600Chip& chip, ArrayView<const AmdR600VertexElement> elements, bool big_endian,
                                    allocators::IAllocator& allocator, List<uint32_t>& out, AmdR600ProgramInfo* info) {
  out.clear();
  if (elements.size() > kMaxVertexElements) [[unlikely]] return AmdR600AsmStatus::BadOperand;
  // Check every element before emitting anything.
  for (const AmdR600VertexElement& e : elements) {
    AmdR600VertexFormat f;
    if (e.buffer >= kMaxVertexBuffers || !vertex_format(e.format, &f)) [[unlikely]] return AmdR600AsmStatus::BadOperand;
  }
  AmdR600Assembler a(chip, AmdR600ShaderStage::Fetch, allocator);
  // The divisors first, in one ALU clause (MULHI_UINT is a trans-slot instruction: one per group).
  for (uint64_t i = 0; i < elements.size(); ++i) {
    const uint32_t literal = instance_divisor_literal(elements[i].instance_divisor);
    if (literal == 0) continue;
    AmdR600AluInstr mul;
    mul.op = AmdR600AluOp::MulhiUint;
    mul.dst_gpr = static_cast<uint8_t>(i + 1);
    mul.dst_chan = 0;
    mul.src[0] = AmdR600AluSrc::gpr(0, 3);
    mul.src[1] = AmdR600AluSrc::lit(literal);
    const AmdR600AsmStatus s = a.alu_group(ArrayView<const AmdR600AluInstr>(&mul, 1));
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  }
  for (uint64_t i = 0; i < elements.size(); ++i) {
    const AmdR600VertexElement& e = elements[i];
    AmdR600VertexFormat f;
    (void)vertex_format(e.format, &f);
    AmdR600VtxInstr v;
    v.op = AmdR600FetchOp::Vfetch;
    const bool divided = e.instance_divisor > 1;
    // Per vertex: R0.x with the base vertex added (VERTEX_DATA); per instance: R0.w, or the divided index, with the start instance
    // added (INSTANCE_DATA).
    v.fetch_type = e.instance_divisor ? 1 : 0;
    v.src_gpr = static_cast<uint8_t>(divided ? i + 1 : 0);
    v.src_sel_x = static_cast<uint8_t>(e.instance_divisor == 1 ? 3 : 0);
    v.buffer_id = static_cast<uint8_t>(kFetchShaderBufferBase + e.buffer);
    v.dst_gpr = static_cast<uint8_t>(i + 1);
    for (uint32_t c = 0; c < 4; ++c) v.dst_sel[c] = f.dst_sel[c];
    v.data_format = f.data_format;
    v.num_format = f.num_format;
    v.format_comp_signed = f.comp_signed;
    v.srf_mode_all = false;
    v.mega_fetch_count = static_cast<uint8_t>(f.fetch_bytes - 1);
    v.mega_fetch = true;
    v.offset = e.offset;
    v.endian_swap = big_endian ? big_endian_vertex_swap(format_row(e.format).channels[0].bits) : 0;
    const AmdR600AsmStatus s = a.vertex_fetch(v);
    if (s != AmdR600AsmStatus::Ok) [[unlikely]] return s;
  }
  return a.finish(out, info);
}

}  // namespace hardware::amd_r600
