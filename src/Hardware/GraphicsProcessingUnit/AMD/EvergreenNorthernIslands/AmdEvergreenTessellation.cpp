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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTessellation.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen::tessellation {

namespace st = reg::st;

namespace {
constexpr uint32_t kTessLevelVectors = 2;    // outer and inner levels, the per-patch part without a hull shader
constexpr uint32_t kLdsAllocSizeLimit = 1u << 14;   // SQ_LDS_ALLOC's size field: bits 13:0
constexpr uint32_t kMaxPatches = 255;
}  // namespace

const char* error_name(Error error) {
  switch (error) {
    case Error::Ok: return "ok";
    case Error::BadControlPoints: return "bad control point count";
    case Error::BadPatches: return "bad patch count";
    case Error::BadOutputs: return "too many attributes";
    case Error::LdsTooLarge: return "LDS too large";
    case Error::BadShape: return "bad pipeline shape";
    case Error::NoRoom: return "no room";
  }
  return "unknown";
}

uint32_t tf_param(Domain domain, Partitioning partitioning, bool point_mode, bool api_clockwise) {
  uint32_t topology = api_clockwise ? st::kVgtTfParam_OutputTriangleCcw : st::kVgtTfParam_OutputTriangleCw;
  topology = domain == Domain::Isolines ? st::kVgtTfParam_OutputLine : topology;
  topology = point_mode ? st::kVgtTfParam_OutputPoint : topology;
  return st::kVgtTfParam_Type.place(static_cast<uint32_t>(domain)) |
         st::kVgtTfParam_Partitioning.place(static_cast<uint32_t>(partitioning)) | st::kVgtTfParam_Topology.place(topology);
}

Error lds_layout(const Patch& patch, LdsLayout* out) {
  const uint32_t input_cp = patch.input_control_points;
  const uint32_t output_cp = patch.hull_shader ? patch.output_control_points : input_cp;
  if (input_cp == 0 || input_cp > kMaxControlPoints || output_cp == 0 || output_cp > kMaxControlPoints) [[unlikely]]
    return Error::BadControlPoints;
  if (patch.patches == 0 || patch.patches > kMaxPatches) [[unlikely]] return Error::BadPatches;
  if (patch.ls_outputs > kMaxAttributes || (patch.hull_shader && (patch.hs_vertex_outputs > kMaxAttributes ||
                                                                  patch.hs_patch_outputs > kMaxAttributes))) [[unlikely]]
    return Error::BadOutputs;
  // All values below are at most 32 x 32 x 16 per patch and 255 patches: they fit 64 bits; the result must fit the LDS.
  const uint64_t input_vertex = uint64_t{patch.ls_outputs} * kAttributeBytes;
  const uint64_t input_patch = input_vertex * input_cp;
  const uint64_t output_vertex = patch.hull_shader ? uint64_t{patch.hs_vertex_outputs} * kAttributeBytes : input_vertex;
  const uint64_t per_patch = (patch.hull_shader ? uint64_t{patch.hs_patch_outputs} : kTessLevelVectors) * kAttributeBytes;
  const uint64_t output_patch = output_vertex * output_cp + per_patch;
  const uint64_t patch0 = patch.hull_shader ? input_patch * patch.patches : 0;
  const uint64_t lds = patch0 + output_patch * patch.patches;
  if (lds > kLdsBytes || lds >= kLdsAllocSizeLimit) [[unlikely]] return Error::LdsTooLarge;
  out->input_patch_size = static_cast<uint32_t>(input_patch);
  out->input_vertex_size = static_cast<uint32_t>(input_vertex);
  out->input_control_points = input_cp;
  out->output_control_points = output_cp;
  out->output_patch_size = static_cast<uint32_t>(output_patch);
  out->output_vertex_size = static_cast<uint32_t>(output_vertex);
  out->output_patch0_offset = static_cast<uint32_t>(patch0);
  out->patch_data_offset = static_cast<uint32_t>(patch0 + output_vertex * output_cp);
  out->lds_size = static_cast<uint32_t>(lds);
  return Error::Ok;
}

uint32_t ls_hs_config(const LdsLayout& layout, uint32_t patches) {
  return st::kVgtLsHsConfig_NumPatches.place(patches) | st::kVgtLsHsConfig_HsNumInputCp.place(layout.input_control_points) |
         st::kVgtLsHsConfig_HsNumOutputCp.place(layout.output_control_points);
}

uint32_t hs_wavefronts(const AmdEvergreenChip& chip, uint32_t patches, uint32_t output_control_points) {
  // r600_max_quad_pipes is the chip's max_pipes (7.5), as for the compute wavefronts (11.9).
  const uint32_t divisor = 16u * (chip.config().max_pipes == 0 ? 1u : chip.config().max_pipes);
  return static_cast<uint32_t>((uint64_t{patches} * output_control_points + divisor - 1) / divisor);
}

Error sq_lds_alloc(const AmdEvergreenChip& chip, const LdsLayout& layout, uint32_t patches, uint32_t* out) {
  if (layout.lds_size >= kLdsAllocSizeLimit) [[unlikely]] return Error::LdsTooLarge;
  if (patches == 0 || patches > kMaxPatches) [[unlikely]] return Error::BadPatches;
  *out = layout.lds_size | (hs_wavefronts(chip, patches, layout.output_control_points) << 14);
  return Error::Ok;
}

uint32_t modulo_reciprocal(uint32_t modulo) {
  if (modulo == 0 || modulo == 0xFFFFFFFFu) return 0;
  return static_cast<uint32_t>((uint64_t{1} << 32) / modulo + 1);
}

bool build_lds_info(const LdsLayout& layout, const VertexInfo& vertex, ArrayView<uint32_t> out) {
  if (out.size() < kLdsInfoDwords) [[unlikely]] return false;
  const uint32_t values[kLdsInfoDwords] = {
      layout.input_patch_size, layout.input_vertex_size, layout.input_control_points, layout.output_control_points,
      layout.output_patch_size, layout.output_vertex_size, layout.output_patch0_offset, layout.patch_data_offset,
      vertex.vertex_id_base, vertex.instance_base, vertex.vertex_base, vertex.draw_id,
      vertex.primitive_id_modulo, modulo_reciprocal(vertex.primitive_id_modulo),
  };
  for (uint32_t i = 0; i < kLdsInfoDwords; ++i) out[i] = values[i];
  return true;
}

Error build_draw_state(const AmdEvergreenChip& chip, const Draw& draw, LdsLayout* layout, StateWrites* out) {
  if (static_cast<uint32_t>(draw.domain) > 2 || static_cast<uint32_t>(draw.partitioning) > 3) [[unlikely]] return Error::BadShape;
  LdsLayout computed;
  const Error error = lds_layout(draw.patch, &computed);
  if (error != Error::Ok) [[unlikely]] return error;
  uint32_t lds_alloc = 0;
  const Error alloc = sq_lds_alloc(chip, computed, draw.patch.patches, &lds_alloc);
  if (alloc != Error::Ok) [[unlikely]] return alloc;
  shader_state::PipelineShape shape;
  shape.tessellation = true;
  shape.geometry = draw.geometry_shader;
  uint32_t stages = 0;
  if (!shader_state::shader_stages_en(shape, &stages)) [[unlikely]] return Error::BadShape;
  out->add(st::kVgtShaderStagesEn, stages);
  out->add(st::kVgtVtxCntEn, 1);
  out->add(st::kVgtTfParam, tf_param(draw.domain, draw.partitioning, draw.point_mode, draw.api_clockwise));
  out->add(st::kVgtLsHsConfig, ls_hs_config(computed, draw.patch.patches));
  out->add(st::kSqLdsAlloc, lds_alloc);
  if (out->overflowed()) [[unlikely]] return Error::NoRoom;
  *layout = computed;
  return Error::Ok;
}

bool build_plain_draw_state(bool geometry_shader, StateWrites* out) {
  shader_state::PipelineShape shape;
  shape.geometry = geometry_shader;
  uint32_t stages = 0;
  if (!shader_state::shader_stages_en(shape, &stages)) [[unlikely]] return false;
  out->add(st::kVgtShaderStagesEn, stages);
  out->add(st::kVgtVtxCntEn, stages != 0 ? 1u : 0u);
  out->add(st::kSqLdsAlloc, 0);
  return !out->overflowed();
}

}  // namespace hardware::amd_evergreen::tessellation
