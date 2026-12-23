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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Constants.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace hardware::adreno_ir3 {
namespace {

constexpr uint32_t index_of(ConstArea area) { return static_cast<uint32_t>(area); }

constexpr bool is_geometry_stage(Stage stage) {
  return stage == Stage::Vertex || stage == Stage::Hull || stage == Stage::Domain || stage == Stage::Geometry;
}

// Whether `area` may be used by a stage on a chip, and with what fixed size (0: any size).
ConstLayoutStatus check_area(const ChipInfo& chip, Stage stage, ConstArea area, uint32_t dwords) {
  switch (area) {
    case ConstArea::DriverParams:
      if (driver_param_dwords(stage) == 0) [[unlikely]] return ConstLayoutStatus::AreaNotOnStage;
      if (dwords != driver_param_dwords(stage)) [[unlikely]] return ConstLayoutStatus::WrongSize;
      return ConstLayoutStatus::Ok;
    case ConstArea::PrimitiveParams:
      if (primitive_param_dwords(stage) == 0) [[unlikely]] return ConstLayoutStatus::AreaNotOnStage;
      if (dwords != primitive_param_dwords(stage)) [[unlikely]] return ConstLayoutStatus::WrongSize;
      return ConstLayoutStatus::Ok;
    case ConstArea::PrimitiveMap:
      if (!is_geometry_stage(stage)) [[unlikely]] return ConstLayoutStatus::AreaNotOnStage;
      if (dwords > kMaxPrimitiveMapSlots) [[unlikely]] return ConstLayoutStatus::WrongSize;
      return ConstLayoutStatus::Ok;
    case ConstArea::UboPointers:
      // The compiler reads UBOs through their addresses with ldg only on A3xx/A4xx; it uses ldc from A5xx on.
      if (chip.generation > Generation::A4xx) [[unlikely]] return ConstLayoutStatus::AreaNotOnChip;
      return ConstLayoutStatus::Ok;
    case ConstArea::TransformFeedback:
      if (chip.generation > Generation::A4xx) [[unlikely]] return ConstLayoutStatus::AreaNotOnChip;
      if (stage != Stage::Vertex) [[unlikely]] return ConstLayoutStatus::AreaNotOnStage;
      return ConstLayoutStatus::Ok;
    case ConstArea::GlobalInline:
      if (!chip.has(kFeatureA7xxGen3)) [[unlikely]] return ConstLayoutStatus::AreaNotOnChip;
      return ConstLayoutStatus::Ok;
    default:
      return ConstLayoutStatus::Ok;
  }
}

}  // namespace

const char* const_area_name(ConstArea area) {
  static constexpr const char* kNames[kConstAreaCount] = {"user constants", "dynamic descriptors", "driver params", "UBO ranges",
                                                           "preamble results", "global inline", "UBO pointers", "transform feedback",
                                                           "primitive params", "primitive map", "bindless bases", "immediates"};
  const uint32_t index = index_of(area);
  return index < kConstAreaCount ? kNames[index] : "unknown";
}

const char* const_layout_status_name(ConstLayoutStatus status) {
  static constexpr const char* kNames[] = {"ok", "area not on stage", "area not on chip", "wrong size", "too large"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

ConstLayoutStatus const_layout(const ChipInfo& chip, const ConstLayoutRequest& request, ConstLayout* layout) {
  if (static_cast<uint32_t>(request.stage) >= kStageCount) [[unlikely]] return ConstLayoutStatus::AreaNotOnStage;
  const uint32_t unit = chip.const_upload_unit == 0 ? 4 : chip.const_upload_unit;
  const uint32_t limit = request.stage == Stage::Compute ? chip.max_const_compute_vec4 : chip.max_const_vec4;
  ConstLayout result;
  uint64_t next = 0;
  // Every area but the immediates in the order of the enumeration, then the immediates at the first vec4 after all others.
  for (uint32_t i = 0; i < kConstAreaCount; ++i) {
    const uint32_t dwords = request.dwords[i];
    if (dwords == 0) continue;
    const ConstArea area = static_cast<ConstArea>(i);
    const ConstLayoutStatus status = check_area(chip, request.stage, area, dwords);
    if (status != ConstLayoutStatus::Ok) [[unlikely]] return status;
    const uint64_t size = (static_cast<uint64_t>(dwords) + 3) / 4;
    const uint64_t start = (next + unit - 1) / unit * unit;
    if (start + size > limit) [[unlikely]] return ConstLayoutStatus::TooLarge;
    result.offset_vec4[i] = static_cast<uint32_t>(start);
    result.size_vec4[i] = static_cast<uint32_t>(size);
    next = start + size;
  }
  result.used_vec4 = static_cast<uint32_t>(next);
  *layout = result;
  return ConstLayoutStatus::Ok;
}

// --- driver parameters ------------------------------------------------------------------------------------------------------------------

void fill_driver_params(const ComputeDriverParams& p, uint32_t (&out)[16]) {
  for (uint32_t& d : out) d = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    out[0 + i] = p.num_work_groups[i];
    out[4 + i] = p.base_group[i];
    out[8 + i] = p.local_size[i];
    out[12 + i] = p.work_group_id[i];
  }
  out[3] = p.work_dim;
  out[7] = p.subgroup_size;
  out[11] = p.subgroup_id_shift;
}

void fill_driver_params(const VertexDriverParams& p, uint32_t (&out)[40]) {
  for (uint32_t& d : out) d = 0;
  out[0] = p.draw_id;
  out[1] = p.base_vertex;
  out[2] = p.base_instance;
  out[3] = p.max_vertex_count;
  out[4] = p.is_indexed ? 0xffffffffu : 0;
  out[5] = p.view_index;
  out[6] = p.draw_id_offset;
  uint32_t index = 7;
  for (const auto& plane : p.clip_planes) {
    for (const uint32_t component : plane) out[index++] = component;
  }
}

void fill_driver_params(const TessControlDriverParams& p, uint32_t (&out)[8]) {
  for (uint32_t& d : out) d = 0;
  for (uint32_t i = 0; i < 4; ++i) out[i] = p.default_outer[i];
  out[4] = p.default_inner[0];
  out[5] = p.default_inner[1];
}

void fill_driver_params(const FragmentDriverParams& p, uint32_t (&out)[16]) {
  for (uint32_t& d : out) d = 0;
  out[0] = p.subgroup_size;
  out[4] = p.invocation_count;
  out[5] = p.alpha_to_coverage;
  for (uint32_t i = 0; i < 2; ++i) {
    out[8 + i] = p.frag_size[i];
    out[10 + i] = p.frag_offset[i];
    out[12 + i] = p.gmem_frag_scale[i];
    out[14 + i] = p.gmem_frag_offset[i];
  }
}

Optional<uint32_t> indirect_dispatch_dword(const ConstLayout& layout) {
  if (!layout.used(ConstArea::DriverParams)) [[unlikely]] return {};
  return layout.offset(ConstArea::DriverParams) * 4;
}

ProgramStatus write_const_area(const ChipInfo& chip, Stage stage, const ConstLayout& layout, ConstArea area, uint32_t constlen,
                               ArrayView<const uint32_t> dwords, AdrenoIr3StateSink& sink) {
  if (index_of(area) >= kConstAreaCount || !layout.used(area) || dwords.empty()) [[unlikely]] return ProgramStatus::BadArgument;
  if (dwords.size() > static_cast<uint64_t>(layout.size(area)) * 4) [[unlikely]] return ProgramStatus::BadArgument;
  return write_constants(chip, stage, layout.offset(area), constlen, dwords, sink);
}

// --- tessellation and geometry ----------------------------------------------------------------------------------------------------------

Optional<LinkStrides> link_strides(uint32_t producer_output_dwords, uint32_t vertices_per_primitive) {
  if (producer_output_dwords == 0 || vertices_per_primitive == 0) [[unlikely]] return {};
  const uint64_t vertex = static_cast<uint64_t>(producer_output_dwords) * 4;
  const uint64_t primitive = vertex * vertices_per_primitive;
  if (primitive > 0xffffffffu) [[unlikely]] return {};
  LinkStrides s;
  s.vertex_stride = static_cast<uint32_t>(vertex);
  s.primitive_stride = static_cast<uint32_t>(primitive);
  return s;
}

void vs_gs_primitive_params(const LinkStrides& input, uint32_t (&out)[4]) {
  out[0] = input.primitive_stride;
  out[1] = input.vertex_stride;
  out[2] = 0;
  out[3] = 0;
}

namespace {
void tess_params(const LinkStrides& strides, uint32_t hs_output_dwords, uint32_t vertices, const TessBuffers& buffers, uint32_t (&out)[8]) {
  out[0] = strides.primitive_stride;
  out[1] = strides.vertex_stride;
  out[2] = hs_output_dwords;
  out[3] = vertices;
  out[4] = static_cast<uint32_t>(buffers.tess_param_base);
  out[5] = static_cast<uint32_t>(buffers.tess_param_base >> 32);
  out[6] = static_cast<uint32_t>(buffers.tess_factor_base);
  out[7] = static_cast<uint32_t>(buffers.tess_factor_base >> 32);
}
}  // namespace

void hs_primitive_params(const LinkStrides& vs, uint32_t hs_output_dwords, uint32_t patch_vertices_in, const TessBuffers& buffers,
                         uint32_t (&out)[8]) {
  tess_params(vs, hs_output_dwords, patch_vertices_in, buffers, out);
}

void ds_primitive_params(const LinkStrides& ds, uint32_t hs_output_dwords, uint32_t hs_output_vertices, const TessBuffers& buffers,
                         uint32_t (&out)[8]) {
  tess_params(ds, hs_output_dwords, hs_output_vertices, buffers, out);
}

TessFactorRecord tess_factor_record(TessPrimitive primitive) {
  // Outer and inner level counts by primitive (11.3.3); indexed within the three enumerators.
  static constexpr uint8_t kOuter[3] = {3, 4, 2};
  static constexpr uint8_t kInner[3] = {1, 2, 0};
  const uint32_t index = static_cast<uint32_t>(primitive) < 3 ? static_cast<uint32_t>(primitive) : 0;
  TessFactorRecord r;
  r.outer = kOuter[index];
  r.inner = kInner[index];
  r.outer_dword = 1;
  r.inner_dword = 1 + r.outer;
  r.stride_bytes = (1 + r.outer + r.inner) * 4;
  return r;
}

Optional<uint32_t> tess_factor_offset(TessPrimitive primitive, uint32_t patch_id) {
  const uint64_t offset = static_cast<uint64_t>(patch_id) * tess_factor_record(primitive).stride_bytes;
  if (offset > 0xffffffffu) [[unlikely]] return {};
  return static_cast<uint32_t>(offset);
}

Optional<uint32_t> gs_vertex_flags(uint32_t stream, bool new_primitive) {
  if (stream > 3) [[unlikely]] return {};
  return stream | (new_primitive ? kVertexFlagNewPrimitive : 0);
}

// --- primitive map ------------------------------------------------------------------------------------------------------------------------

bool build_primitive_map(const PrimitiveMapInput& input, PrimitiveMap* map) {
  const bool hull = input.producer == Stage::Hull;
  if (!is_geometry_stage(input.producer) || input.slots.size() > kMaxPrimitiveMapSlots) [[unlikely]] return false;
  if (hull && (input.hs_output_vertices == 0 || input.hs_output_vertices > 32 || input.hs_patch_slots > kMaxPrimitiveMapSlots)) [[unlikely]] {
    return false;
  }
  if (!hull && (input.hs_output_vertices != 0 || input.hs_patch_slots != 0)) [[unlikely]] return false;
  PrimitiveMap result;
  for (uint32_t& l : result.loc) l = kPrimitiveMapUnused;
  // VS/DS/GS: ldlw/stlw byte offsets, one 16-byte vec4 per slot. HS: dword offsets into the tess-param record, the per-patch vec4s first,
  // then each per-vertex slot repeated for every output vertex.
  const uint32_t slot_size = hull ? input.hs_output_vertices * 4 : 16;
  uint32_t loc = hull ? input.hs_patch_slots * 4 : 0;
  for (const uint8_t slot : input.slots) {
    if (slot >= kMaxPrimitiveMapSlots || result.loc[slot] != kPrimitiveMapUnused) [[unlikely]] return false;
    result.loc[slot] = loc;
    loc += slot_size;
  }
  // VS/DS/GS: bytes / 4 = dwords. HS: already dwords, aligned to 16 dwords (64 bytes): Mesa found stale data read back otherwise.
  result.stride_dwords = hull ? (loc + 15) & ~15u : loc / 4;
  *map = result;
  return true;
}

bool primitive_map_constants(const PrimitiveMap& producer, uint32_t consumer_slots, ArrayView<uint32_t> out) {
  if (consumer_slots > kMaxPrimitiveMapSlots || out.size() < consumer_slots) [[unlikely]] return false;
  for (uint32_t i = 0; i < consumer_slots; ++i) {
    const uint32_t loc = producer.loc[i];
    out[i] = loc == kPrimitiveMapUnused ? 0 : loc;
  }
  return true;
}

// --- A4xx compute ---------------------------------------------------------------------------------------------------------------------------

ProgramStatus a4xx_compute_registers(const ChipInfo& chip, const A4xxComputeIds& ids, A4xxComputeRegisters* out) {
  if (chip.generation != Generation::A4xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  // Constant component ids: (vec4 << 2) | component, within the constant file; the vector values take three components (x, y, z) and must
  // not run past its end. 12-bit fields.
  const uint32_t limit = static_cast<uint32_t>(chip.const_file_vec4) * 4;
  const auto const_ok = [limit](uint16_t id, uint32_t components) { return static_cast<uint32_t>(id) + components <= limit && id < 4096; };
  if (!const_ok(ids.work_group_id, 3) || !const_ok(ids.work_dim, 1) || !const_ok(ids.local_size, 3) || !const_ok(ids.num_work_groups, 3) ||
      !const_ok(ids.base_group, 3)) [[unlikely]] {
    return ProgramStatus::BadArgument;
  }
  if (static_cast<uint32_t>(ids.local_id_regid) + 2 >= kRegSharedFirst) [[unlikely]] return ProgramStatus::BadArgument;
  A4xxComputeRegisters r;
  r.control0 = static_cast<uint32_t>(ids.work_group_id) | (static_cast<uint32_t>(ids.work_dim) << 12) |
               (static_cast<uint32_t>(ids.local_id_regid) << 24);
  r.control1 = static_cast<uint32_t>(ids.base_group) | (static_cast<uint32_t>(ids.local_size) << 12);
  r.kernel_const = static_cast<uint32_t>(ids.base_group) | (static_cast<uint32_t>(ids.num_work_groups) << 12);
  r.wg_offset = ids.base_group;
  *out = r;
  return ProgramStatus::Ok;
}

ProgramStatus write_a4xx_compute_registers(const ChipInfo& chip, const A4xxComputeIds& ids, AdrenoIr3StateSink& sink) {
  A4xxComputeRegisters r;
  const ProgramStatus status = a4xx_compute_registers(chip, ids, &r);
  if (status != ProgramStatus::Ok) [[unlikely]] return status;
  const bool ok = sink.write_register(kA4xxHlsqClControl0, r.control0, 0xffffffffu) &&
                  sink.write_register(kA4xxHlsqClControl1, r.control1, 0xffffffffu) &&
                  sink.write_register(kA4xxHlsqClKernelConst, r.kernel_const, 0xffffffffu) &&
                  sink.write_register(kA4xxHlsqClWgOffset, r.wg_offset, 0xffffffffu);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

}  // namespace hardware::adreno_ir3
