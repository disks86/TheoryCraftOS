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

// The unit's own QPU programs (docs/Hardware/Broadcom/VideoCoreIV.md sections 11.4, 11.5, 11.7 and checklist step 6): a coordinate and a vertex
// shader for positions already in clip space, and the fragment shaders the unit draws with - a constant colour, one 2D texture sampled at an
// interpolated coordinate, and the clear shader that writes given stencil, Z and colour values (scissored clears). They are assembled with the
// encoder (Vc4V3dQpu) and must pass both the security validator of 11.9 (Vc4V3dShaderValidator: they go through CREATE_SHADER_BO like any client
// program) and the register-access rules of 11.8 (Vc4V3dQpuChecker); the host test checks both for every variant.
//
// Inputs and uniforms (each uniform one 32-bit word of the stream, in the order given):
//  - Coordinate: VPM input of 4 words (Xc, Yc, Zc, Wc floats; the shader record selects only the position attribute for it). Output 7 words: Xc,
//    Yc, Zc, Wc, Xs|Ys (12.4 fixed point, ftoi(clip / Wc * scale)), Zs (Zc / Wc * z_scale + z_offset), 1/Wc. Uniforms: x_scale, y_scale (16 times
//    the viewport half width and half height, the sign giving the direction), z_scale, z_offset.
//  - Vertex (`varyings` = n, 0..kMaxBuiltinVaryings): VPM input of 4 + n words (the position, then n varying components). Output Xs|Ys, Zs, 1/Wc,
//    then the n components unchanged. Uniforms as the coordinate shader.
//  - ConstantColor: uniform the packed colour (RGBA8888 in the target's channel order) written to tlb_color_all.
//  - Textured: two varyings (s, t), interpolated as vary * W + r5, sent to TMU0 (T then S, so the request takes P0 and P1 from the stream);
//    the RGBA8888 result goes to tlb_color_all unchanged. Uniforms: P0, P1 (the texture parameters, relocated at submit).
//  - Clear: uniforms the stencil setup word (with `stencil`), the Z value (24-bit, with `depth`), the packed colour (with `color`), each written to
//    its TLB address in that order.
// `depth` on ConstantColor and Textured writes the interpolated Z payload (rb15) to tlb_z, which 11.4 requires when depth testing is on.
// Every fragment shader is single-threaded (no thread switch) and ends with SCOREBOARD_UNLOCK on the last instruction.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"

namespace hardware::vc4_v3d {

enum class BuiltinShader : uint8_t { Coordinate, Vertex, ConstantColor, Textured, Clear };
inline constexpr uint32_t kMaxBuiltinVaryings = 8;
inline constexpr uint32_t kBuiltinPositionWords = 4;
inline constexpr uint32_t kCoordinateOutputWords = 7;
inline constexpr uint32_t kTexturedVaryings = 2;

struct BuiltinShaderOptions {
  uint32_t varyings = 0;   // Vertex: components passed through
  bool depth = false;      // ConstantColor, Textured: write the Z payload; Clear: write the Z uniform
  bool stencil = false;    // Clear
  bool color = true;       // Clear
};

// The uniform words the program reads (0 for an option set build_builtin_shader() refuses).
uint32_t builtin_shader_uniforms(BuiltinShader shader, const BuiltinShaderOptions& options);
// The varying components a fragment shader reads (the shader record's FS varyings count), or the vertex shader writes after its three words.
uint32_t builtin_shader_varyings(BuiltinShader shader, const BuiltinShaderOptions& options);

// Appends the program (one word per instruction) to `out`. False on options outside the rules (too many varyings, a clear that writes nothing) or
// when memory runs out; `out` may then hold part of the program.
[[nodiscard]] bool build_builtin_shader(BuiltinShader shader, const BuiltinShaderOptions& options, List<uint64_t>& out);

}  // namespace hardware::vc4_v3d
