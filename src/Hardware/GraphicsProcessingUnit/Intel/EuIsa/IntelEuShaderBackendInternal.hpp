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

// What the two code generators of the shader back end share (IntelEuShaderBackend.cpp: the scalar SIMD8/16/32 generator; IntelEuShaderVec4.cpp:
// the 4x2 vertex generator of Gen6 to Gen7.5). Not part of the unit's interface.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu::shader_detail {

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the kernel is built
// without floating point on some targets, so the four 4-byte values are read as bytes. TgsiImmediate is a trivially copyable array of
// four 4-byte values without padding (asserted), and every target is little-endian; the view stays inside the object.
inline uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t comp) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((comp & 3u) * 4u, 4);
  return uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24;
}

// The operations whose result is an integer (no saturation, UD results).
inline bool is_integer_op(gcn::TgsiOp op) {
  using gcn::TgsiOp;
  switch (op) {
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge:
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax:
    case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not:
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::F2i: case TgsiOp::F2u: case TgsiOp::Ucmp:
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge:
      return true;
    default:
      return false;
  }
}

// The vertex kernel of Gen6 to Gen7.5 (4x2 dispatch, Align16, 11.12.8): the whole compile after the source is parsed, filling `out`.
[[nodiscard]] gpu::ShaderError compile_vec4_vertex(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config,
                                                   const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out);

}  // namespace hardware::intel_eu::shader_detail
