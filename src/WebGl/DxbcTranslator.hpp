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

// Turns the TGSI text that TgsiTranslator.cpp writes into Shader Model 5.0 DXBC containers (a vertex shader and a pixel shader), for the Dxgkrnl adapters that
// take DXBC (D3d9Program::compile_dxbc). The GLSL front end, linking and the TGSI text are shared with the TGSI path; this file maps TGSI registers and
// instructions onto DXBC registers, signatures and opcodes.
//
// The vertex stage writes the GL clip position unchanged (or with Y negated when `flip_y` is set, for a device stage that flips Y itself); the pixel stage reads SV_Position, SV_IsFrontFace
// (converted to +1/-1) and the generic varyings. Clip distances are SV_ClipDistance. Constant uniforms are cb0. Samplers s0.. map to t0.. and s0... Only the
// vertex, pixel, geometry, hull and domain stages are taken; fragment depth output and the TGSI operations not listed in DxbcTranslator.cpp are refused with `why`.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "WebGl/Shader.hpp"
#include "WebGl/TgsiTranslator.hpp"

namespace webgl {

// What the device takes (D3d9Program::compile_dxbc's limits): constant buffer rows of cb0, vertex attributes, varyings, pixel samplers and colour outputs.
// For geometry and tessellation stages: the patch vertices (hull input), the control points the hull shader puts out (domain input), and the tessellator settings.
// The tessellation enums are graphics::TessDomain, TessPartitioning and TessOutput.
struct DxbcLimits {
  uint32_t const_rows = 960, attributes = 16, varyings = 16, samplers = 16, colors = 4;
  uint32_t patch_vertices = 3, control_points = 3;
  uint8_t tess_domain = 1, tess_partitioning = 0, tess_output = 1;
};

struct DxbcStages {
  const shader::Module* gs = nullptr;
  const shader::Module* tcs = nullptr;
  const shader::Module* tes = nullptr;
  uint32_t patch_vertices = 0;
  bool clip = false;
  ArrayView<const TgsiOutput> outputs;
};

struct DxbcProgram {
  explicit DxbcProgram(allocators::IAllocator& a) : vs(a), fs(a), gs(a), tcs(a), tes(a), constants(a), attributes(a), samplers(a) {}
  ByteBuffer vs, fs;
  ByteBuffer gs, tcs, tes;
  List<TgsiConstant> constants;
  List<TgsiAttribute> attributes;
  List<TgsiSampler> samplers;
  uint32_t const_rows = 0;
  uint32_t varyings = 0;
  bool uses_frag_coord = false;
  bool no_color = false;
  uint32_t fail_line = 0;
  uint8_t fail_stage = 0xFF;
  uint32_t color_outputs = 1;
};

// Converts one TGSI stage text (VERT / FRAG / GEOM / TESS_CTRL / TESS_EVAL) into a DXBC container in `out` (empty before). False with `why` set when the text is
// not a supported stage or uses an operation or register the converter does not map.
// With `flip_y`, a vertex shader's position output is negated in Y (D3d9Program::run_vertex_ex negates Y for the device, so a GL clip position
// comes out as the GL clip position the device rasterizer needs), and a pixel shader's Ddy is negated (Direct3D's DDY is positive down, GL's dFdy is
// positive up).
[[nodiscard]] bool translate_tgsi_to_dxbc(allocators::IAllocator& a, StringView tgsi, ByteBuffer* out, const char** why = nullptr, const DxbcLimits& limits = DxbcLimits(),
                                          bool flip_y = false);

// The same pair as translate_program_to_tgsi: the GLSL modules through the TGSI translator, then each stage's TGSI text converted to DXBC (vertex, fragment,
// geometry, hull and domain). Fragment depth output is still refused.
[[nodiscard]] bool translate_to_dxbc(allocators::IAllocator& a, const shader::Module& vs, const shader::Module& fs, const DxbcStages& stages, ArrayView<const TgsiLink> links,
                                     DxbcProgram* out, const char** why = nullptr, const DxbcLimits& limits = DxbcLimits());

}  // namespace webgl
