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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xVrs.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr int8_t min_i(int8_t a, int8_t b) { return a < b ? a : b; }
constexpr int8_t max_i(int8_t a, int8_t b) { return a > b ? a : b; }
constexpr int8_t saturate(int a, int b) {
  const int sum = a + b;
  return static_cast<int8_t>(sum > 1 ? 1 : sum < -2 ? -2 : sum);
}
constexpr bool exported(int8_t v) { return v == 0 || v == 1; }

}  // namespace

Optional<VrsCombiner> vrs_combiner_from_vulkan(uint32_t op) {
  if (op > static_cast<uint32_t>(VrsCombiner::kSaturate)) [[unlikely]] return {};
  return static_cast<VrsCombiner>(op);
}

VrsRate vrs_combine(VrsCombiner mode, VrsRate a, VrsRate b) {
  switch (mode) {
    case VrsCombiner::kPassthrough: return a;
    case VrsCombiner::kOverride: return b;
    case VrsCombiner::kMin: return VrsRate{min_i(a.x, b.x), min_i(a.y, b.y)};
    case VrsCombiner::kMax: return VrsRate{max_i(a.x, b.x), max_i(a.y, b.y)};
    case VrsCombiner::kSaturate: return VrsRate{saturate(a.x, b.x), saturate(a.y, b.y)};
  }
  return a;
}

Optional<uint32_t> vrs_axis_field(int8_t v) {
  if (v < -2 || v > 1) [[unlikely]] return {};
  return static_cast<uint32_t>(v) & 3u;
}

Optional<uint32_t> ge_vrs_rate(VrsRate r) {
  const Optional<uint32_t> x = vrs_axis_field(r.x), y = vrs_axis_field(r.y);
  if (!x || !y || (r.x == -1) || (r.x != -2 && r.y < 0)) [[unlikely]] return {};
  return kGeVrsRate_RateX.place(*x) | kGeVrsRate_RateY.place(*y);
}

void emit_ge_vrs_rate(AmdCorePm4Writer& w, VrsRate rate) {
  const Optional<uint32_t> v = ge_vrs_rate(rate);
  if (!v) [[unlikely]] {
    w.refuse();
    return;
  }
  set_pipe_reg(w, kGeVrsRate, *v);
}

uint32_t pa_cl_vrs_cntl(Chip chip, const VrsPipelineState& s) {
  const VrsCombiner vertex = s.mesh_shader ? VrsCombiner::kPassthrough : s.first;
  const VrsCombiner primitive = s.mesh_shader ? s.first : VrsCombiner::kPassthrough;
  VrsCombiner htile = s.second;
  if (!s.htile_usable && (htile == VrsCombiner::kMin || htile == VrsCombiner::kOverride)) htile = VrsCombiner::kPassthrough;
  const VrsCombiner sample = s.sample_shading ? VrsCombiner::kOverride : VrsCombiner::kPassthrough;
  return pipe::kPaClVrsCntl_VertexRateCombinerMode.place(static_cast<uint32_t>(vertex)) |
         pipe::kPaClVrsCntl_PrimitiveRateCombinerMode.place(static_cast<uint32_t>(primitive)) |
         pipe::kPaClVrsCntl_HtileRateCombinerMode.place(static_cast<uint32_t>(htile)) |
         pipe::kPaClVrsCntl_SampleIterCombinerMode.place(static_cast<uint32_t>(sample)) |
         pipe::kPaClVrsCntl_ExposeVrsPixelsMask.place(vrs_ds_export_bug(chip) ? 0u : 1u) |
         pipe::kPaClVrsCntl_CmaskRateHintForceZero.place(0);
}

uint32_t db_vrs_override_cntl(Chip chip, const VrsPipelineState& s) {
  const bool full_rate = s.ps_writes_sample_mask || (s.ps_exports_depth_stencil && vrs_ds_export_bug(chip));
  if (full_rate) {
    return pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.place(static_cast<uint32_t>(VrsCombiner::kMin)) |
           pipe::kDbVrsOverrideCntl_VrsOverrideRateX.place(0) | pipe::kDbVrsOverrideCntl_VrsOverrideRateY.place(0);
  }
  if (s.force_coarse) {
    return pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.place(static_cast<uint32_t>(VrsCombiner::kOverride)) |
           pipe::kDbVrsOverrideCntl_VrsOverrideRateX.place(1) | pipe::kDbVrsOverrideCntl_VrsOverrideRateY.place(1);
  }
  return pipe::kDbVrsOverrideCntl_VrsOverrideRateCombinerMode.place(static_cast<uint32_t>(VrsCombiner::kPassthrough));
}

uint32_t pa_cl_vs_out_cntl_vrs(bool vertex_rate, bool bypass_vertex_combiner, bool bypass_primitive_combiner) {
  return pipe::kPaClVsOutCntl_UseVtxVrsRate.place(vertex_rate) | pipe::kPaClVsOutCntl_VsOutMiscVecEna.place(vertex_rate) |
         pipe::kPaClVsOutCntl_BypassVtxRateCombiner.place(bypass_vertex_combiner) |
         pipe::kPaClVsOutCntl_BypassPrimRateCombiner.place(bypass_primitive_combiner);
}

Optional<uint32_t> vrs_vertex_export(VrsRate r) {
  if (!exported(r.x) || !exported(r.y)) [[unlikely]] return {};
  return static_cast<uint32_t>(r.x) << 2 | static_cast<uint32_t>(r.y) << 4;
}

Optional<uint32_t> vrs_primitive_export(VrsRate r) {
  const Optional<uint32_t> v = vrs_vertex_export(r);
  if (!v) [[unlikely]] return {};
  return *v << 26;
}

VrsRate vrs_rate_from_ancillary(uint32_t a) {
  const uint32_t x = a >> 2 & 3u, y = a >> 4 & 3u;
  // Two's complement per axis, as GE_VRS_RATE.
  return VrsRate{static_cast<int8_t>(x >= 2 ? static_cast<int>(x) - 4 : static_cast<int>(x)),
                 static_cast<int8_t>(y >= 2 ? static_cast<int>(y) - 4 : static_cast<int>(y))};
}

VrsRate vrs_rate_from_vulkan_texel(uint32_t value) {
  const uint32_t x = value >> 2, y = value & 3u;
  return VrsRate{static_cast<int8_t>(x > 1 ? 1 : x), static_cast<int8_t>(y > 1 ? 1 : y)};
}

Optional<uint32_t> htile_with_rate(uint32_t word, VrsRate r) {
  if (!exported(r.x) || !exported(r.y)) [[unlikely]] return {};
  return (word & kHtileVrsClearMask) | static_cast<uint32_t>(r.x) << 6 | static_cast<uint32_t>(r.y) << 10;
}

Optional<DriverHtile> driver_htile(uint64_t address) {
  if (address >= (1ull << 48) || (address & 0xFF) != 0) [[unlikely]] return {};
  DriverHtile h;
  h.db_z_info_bits = pipe::kDbZInfo_TileSurfaceEnable.place(1);
  h.db_htile_data_base = static_cast<uint32_t>(address >> 8);
  h.db_htile_data_base_hi = static_cast<uint32_t>(address >> 40);
  h.db_htile_surface = pipe::kDbHtileSurface_FullCache.place(1) | pipe::kDbHtileSurface_PipeAligned.place(1) |
                       pipe::kDbHtileSurface_VrsHtileEncoding.place(kVrsHtile4Bit);
  return h;
}

uint32_t db_htile_surface_with_vrs(uint32_t v) {
  return (v & ~pipe::kDbHtileSurface_VrsHtileEncoding.mask()) | pipe::kDbHtileSurface_VrsHtileEncoding.place(kVrsHtile4Bit);
}

}  // namespace hardware::amd_navi2x
