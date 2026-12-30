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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuring3dInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringShader.hpp"

namespace hardware::nv_turing {

using nv_memfifo::NvMemFifoPushWriter;

namespace {

namespace t = mthd::threed;

constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }

bool is_3d(uint16_t cls) {
  for (const uint16_t known : t::kClasses) {
    if (known == cls) return true;
  }
  return false;
}

// Per-class state is table driven through the generated class masks: bit i stands for t::kClasses[i].
bool has(uint32_t classes, uint16_t cls) { return mthd::defined_in(t::kClasses, classes, cls); }

// Writes consecutive one-word methods on the 3D subchannel, stopping at the first failure.
class Emitter {
 public:
  explicit Emitter(NvMemFifoPushWriter& push) : push_(push) {}
  void m(uint32_t method, uint32_t value) { ok_ = ok_ && push_.method(kNvTuring3dSubchannel, method, value); }
  template <uint64_t N>
  void run(uint32_t method, const uint32_t (&data)[N]) { ok_ = ok_ && nv_turing_push_run(push_, kNvTuring3dSubchannel, method, data); }
  void once(uint32_t method, ArrayView<const uint32_t> data) { ok_ = ok_ && push_.increase_once(kNvTuring3dSubchannel, method, data); }
  void also(bool step_ok) { ok_ = ok_ && step_ok; }
  NvMemFifoPushWriter& push() { return push_; }
  bool ok() const { return ok_; }

 private:
  NvMemFifoPushWriter& push_;
  bool ok_ = true;
};

constexpr bool below_2_40(uint64_t v) { return (v >> 40) == 0; }

bool setup_ok(const NvTuring3dSetup& s) {
  if ((s.constant_buffer0 % kNvTuringConstantBufferAlignment) != 0 || !below_2_40(s.constant_buffer0) || s.constant_buffer0 == 0) [[unlikely]] {
    return false;
  }
  if (s.constant_buffer0_bytes == 0 || (s.constant_buffer0_bytes & 15) != 0 || s.constant_buffer0_bytes > kNvTuringConstantBufferMaxBytes) [[unlikely]] {
    return false;
  }
  if (s.zero_page == 0 || (s.zero_page & 3) != 0 || !below_2_40(s.zero_page)) [[unlikely]] return false;
  if (!below_2_40(s.texture_header_pool) || !below_2_40(s.sampler_pool)) [[unlikely]] return false;
  if (s.texture_header_pool != 0 && (s.texture_header_count == 0 || s.texture_header_count - 1 > 0x3fffffu)) [[unlikely]] return false;
  if (s.sampler_pool != 0 && (s.sampler_count == 0 || s.sampler_count - 1 > 0xfffffu)) [[unlikely]] return false;
  return true;
}

void basic_state(Emitter& e, uint16_t cls) {
  // Step 4.
  e.m(mthd::at(t::kSetMmeShadowScratch, t::kSetMmeShadowScratchStride, kNvTuringScratchConservativeRaster), ~0u);
  e.m(mthd::at(t::kSetMmeShadowScratch, t::kSetMmeShadowScratchStride, kNvTuringScratchTessellation), 0);
  namespace tp = t::set_tessellation_parameters;
  e.m(t::kSetTessellationParameters, tp::kDomainType.place(tp::domain_type::kIsoline) | tp::kSpacing.place(tp::spacing::kInteger) |
                                         tp::kOutputPrimitives.place(tp::output_primitives::kLines));
  e.m(t::kSetRenderEnableC, t::set_render_enable_c::mode::kTrue);
  e.m(t::kSetZCompression, 1);
  e.m(t::kSetStencilCompression, 1);
  for (uint32_t i = 0; i < 8; ++i) e.m(mthd::at(t::kSetColorCompression, t::kSetColorCompressionStride, i), 1);
  e.m(t::kSetCtSelect, t::set_ct_select::kTargetCount.place(1));
  e.m(t::kSetAliasedLineWidthEnable, 1);
  e.m(t::kSetDaPrimitiveRestart, 0);
  e.m(t::kSetDaPrimitiveRestartVertexArray, 0);
  e.m(t::kSetBlendSeparateForAlpha, 1);
  e.m(t::kSetSingleCtWriteControl, 1);
  e.m(t::kSetSingleRopControl, 0);
  e.m(t::kSetTwoSidedStencilTest, 1);
  e.m(t::kSetAlphaToCoverageOverride, t::set_alpha_to_coverage_override::kQualifyByAntiAliasEnable.place(1));
  e.m(t::kSetShadeMode, t::set_shade_mode::v::kOglSmooth);
  e.m(t::kSetApiVisibleCallLimit, t::set_api_visible_call_limit::v::k128);
  e.m(t::kSetZcullStats, 1);
  e.m(t::kSetReduceColorThresholdsEnable, 0);
  e.m(t::kSetReduceColorThresholdsUnorm8, 4);
  e.m(t::kSetReduceColorThresholdsUnorm10, 0xff);
  e.m(t::kSetReduceColorThresholdsUnorm16, 0xff);
  e.m(t::kSetReduceColorThresholdsFp11, 0x3f);
  e.m(t::kSetReduceColorThresholdsFp16, 0xff);
  e.m(t::kSetReduceColorThresholdsSrgb8, 4);
  e.m(t::kSetShaderCacheControl, cls >= 0xc997 ? 1u : 0u);   // ICACHE_PREFETCH_ENABLE from Ada on
  // Step 5.
  e.m(t::kCheckSphVersion, 3u | (3u << 16));
  e.m(t::kCheckAamVersion, 2u | (2u << 16));
  // Step 6.
  const uint32_t evict_normal = t::set_l2_cache_control_for_vaf_requests::kPolicy.place(1);
  e.m(t::kSetL2CacheControlForVafRequests, evict_normal);
  e.m(t::kSetL2CacheControlForRopPrefetchReadRequests, evict_normal);
  e.m(t::kSetL2CacheControlForRopNoninterlockedReadRequests, evict_normal);
  e.m(t::kSetL2CacheControlForRopInterlockedReadRequests, evict_normal);
  e.m(t::kSetL2CacheControlForRopNoninterlockedWriteRequests, evict_normal);
  e.m(t::kSetL2CacheControlForRopInterlockedWriteRequests, evict_normal);
  e.m(t::kSetBlendPerFormatEnable, t::set_blend_per_format_enable::kSnorm8Unorm16Snorm16.place(1));
  // (0,0,0,1) for front diffuse (VECTOR_0001 = 0), front specular, generic, fixed-function texture (VECTOR_0001 = 1) and DX9 colour 0
  // (VECTOR_0001 = 0); (0,0,0,0) for DX9 colours 1 to 15 (VECTOR_0000 = 0).
  namespace ad = t::set_attribute_default;
  e.m(t::kSetAttributeDefault, ad::kColorFrontSpecular.place(1) | ad::kGenericVector.place(1) | ad::kFixedFncTexture.place(1));
  e.m(t::kSetDaOutput, t::set_da_output::kVertexIdUsesArrayStart.place(1));
  e.m(t::kSetRenderEnableControl, 0);
  e.m(t::kSetPsOutputSampleMaskUsage, t::set_ps_output_sample_mask_usage::kEnable.place(1) |
                                          t::set_ps_output_sample_mask_usage::kQualifyByAntiAliasEnable.place(1));
  e.m(t::kSetBlendOptControl, 1);
  e.m(t::kSetBlendFloatOption, 1);
  e.m(t::kSetBlendStatePerTarget, 1);
  e.m(t::kSetAlphaTest, 0);
  e.m(t::kSetTwoSidedLight, 0);
  e.m(t::kSetColorClamp, 1);
  e.m(t::kSetPsSaturate, 0);
}

void raster_state(Emitter& e) {
  // Step 7.
  e.m(t::kSetZpassPixelCount, 0);
  e.m(t::kSetStatisticsCounter, 0);
  e.m(t::kSetPointSize, 0x3f800000);   // 1.0f
  e.m(t::kSetAttributePointSize, t::set_attribute_point_size::kEnable.place(1));
  e.m(t::kSetPointSprite, 1);
  e.m(t::kSetPointSpriteSelect, t::set_point_sprite_select::kRmode.place(t::set_point_sprite_select::rmode::kZero) |
                                    t::set_point_sprite_select::kOrigin.place(t::set_point_sprite_select::origin::kTop));
  e.m(t::kSetAntiAliasedPoint, 0);
  e.m(t::kSetFillViaTriangle, t::set_fill_via_triangle::mode::kDisabled);
  e.m(t::kSetPolySmooth, 0);
  e.m(t::kSetViewportPixel, t::set_viewport_pixel::center::kAtHalfIntegers);
  e.m(t::kSetAntiAliasEnable, 1);
  e.m(t::kSetPostPsInitialCoverage, 1);
  e.m(t::kSetOffsetRenderTargetIndex, 0);
  e.m(t::kSetWindowOrigin, 0);   // UPPER_LEFT, no flip
  e.m(t::kSetWindowOffsetX, 0);
  e.m(t::kSetWindowOffsetY, 0);
  e.m(kNvTuringSetZcullBounds, 0);   // Z min and Z max unbounded off
  e.m(t::kSetZcull, t::set_zcull::kZEnable.place(1));
  e.m(t::kSetClipIdTest, 0);
  e.m(t::kSetViewportScaleOffset, 1);
  namespace vc = t::set_viewport_clip_control;
  e.m(t::kSetViewportClipControl, vc::kPixelMinZ.place(vc::pixel_min_z::kClamp) | vc::kPixelMaxZ.place(vc::pixel_max_z::kClamp));
  for (uint32_t j = 0; j < 16; ++j) e.m(mthd::at(t::kSetScissorEnable, t::kSetScissorEnableStride, j), 0);
  e.m(t::kSetCtMrtEnable, 1);
}

void root_tables(Emitter& e, uint16_t cls) {
  // Step 8: binding groups 0 to 4 see every root table (two bits each).
  namespace rv = t::set_root_table_visibility;
  const uint32_t visible = rv::kBindingGroup0Enable.place(3) | rv::kBindingGroup1Enable.place(3) | rv::kBindingGroup2Enable.place(3) |
                           rv::kBindingGroup3Enable.place(3) | rv::kBindingGroup4Enable.place(3);
  for (uint32_t i = 0; i < 8; ++i) e.m(mthd::at(t::kSetRootTableVisibility, t::kSetRootTableVisibilityStride, i), visible);
  // SET_ROOT_TABLE_SELECTOR then 64 words of LOAD_ROOT_TABLE: one header, the selector first and every data word on the next method.
  static_assert(t::kLoadRootTable == t::kSetRootTableSelector + 4);
  uint32_t table[65] = {};
  for (uint32_t i = 0; i < 8; ++i) {
    table[0] = t::set_root_table_selector::kRootTable.place(i);
    e.once(t::kSetRootTableSelector, ArrayView<const uint32_t>(table));
  }
  if (has(t::kSetRootTablePrefetchClasses, cls)) e.m(t::kSetRootTablePrefetch, t::set_root_table_prefetch::kStageEnables.place(0x3f));
  e.run(t::kSetVariablePixelRateSampleOrder, kNvTuringVariablePixelRateSampleOrder);
}

void bindings(Emitter& e, uint16_t cls, const NvTuring3dSetup& s) {
  // Step 9.
  e.m(t::kSetShaderLocalMemoryWindow, 0xff000000u);
  for (uint32_t group = 0; group < kNvTuringBindingGroups; ++group) {
    for (uint32_t slot = 0; slot < kNvTuringConstantBufferSlots; ++slot) e.also(nv_turing_bind_constant_buffer(e.push(), cls, group, slot, false));
  }
  e.m(t::kSetRtLayer, 0);   // layer 0, V_SELECTS_LAYER
  // Step 10.
  e.m(t::kSetPointCenterMode, t::set_point_center_mode::v::kOgl);
  e.m(t::kSetEdgeFlag, 1);
  e.m(t::kSetSamplerBinding, t::set_sampler_binding::v::kIndependently);
  e.m(t::kSetPrimitiveTopologyControl, t::set_primitive_topology_control::override::kUseSeparateTopologyState);
  e.run(t::kSetVertexStreamSubstituteA, {hi32(s.zero_page), lo32(s.zero_page)});
}

void shader_state(Emitter& e, uint16_t cls, const NvTuring3dSetup& s, uint32_t max_warps_per_sm) {
  // Step 11: high watermark = max warps per SM * SMs per TPC (2).
  e.m(t::kSetPsWarpWatermarks, t::set_ps_warp_watermarks::kLow.place(8) | t::set_ps_warp_watermarks::kHigh.place(max_warps_per_sm * 2));
  e.m(t::kSetPsRegisterWatermarks, t::set_ps_register_watermarks::kLow.place(0x80) | t::set_ps_register_watermarks::kHigh.place(0x1000));
  for (uint32_t b = 0; b < 32; ++b) e.m(mthd::at(t::kSetVertexStreamAFormat, t::kSetVertexStreamAFormatStride, b), 0);
  if (has(t::kSetTextureHeaderVersionClasses, cls)) e.m(t::kSetTextureHeaderVersion, t::set_texture_header_version::kMajor.place(1));
  // Constant buffer 0: its address in two scratch registers, selected, bound as slot 0 of every group, zero filled.
  e.m(mthd::at(t::kSetMmeShadowScratch, t::kSetMmeShadowScratchStride, kNvTuringScratchConstantBuffer0High), hi32(s.constant_buffer0));
  e.m(mthd::at(t::kSetMmeShadowScratch, t::kSetMmeShadowScratchStride, kNvTuringScratchConstantBuffer0Low), lo32(s.constant_buffer0));
  e.also(nv_turing_select_constant_buffer(e.push(), cls, s.constant_buffer0, s.constant_buffer0_bytes));
  for (uint32_t group = 0; group < kNvTuringBindingGroups; ++group) e.also(nv_turing_bind_constant_buffer(e.push(), cls, group, 0, true));
  static constexpr uint32_t kZeros[256] = {};
  for (uint32_t offset = 0; offset < s.constant_buffer0_bytes; offset += sizeof(kZeros)) {
    const uint32_t left = (s.constant_buffer0_bytes - offset) / 4;
    const ArrayView<const uint32_t> zeros(kZeros);
    e.also(nv_turing_load_constant_buffer(e.push(), cls, offset, zeros.first(left < 256 ? left : 256)));
  }
}

void pools(Emitter& e, const NvTuring3dSetup& s) {
  // Step 12.
  if (s.texture_header_pool != 0) {
    e.run(t::kSetTexHeaderPoolA, {hi32(s.texture_header_pool), lo32(s.texture_header_pool), s.texture_header_count - 1});
    e.m(t::kInvalidateTextureHeaderCacheNoWfi, 0);   // LINES ALL
  }
  if (s.sampler_pool != 0) {
    e.run(t::kSetTexSamplerPoolA, {hi32(s.sampler_pool), lo32(s.sampler_pool), s.sampler_count - 1});
    e.m(t::kInvalidateSamplerCacheNoWfi, 0);
  }
}

}  // namespace

bool nv_turing_3d_init(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringMacroLibrary& library, const NvTuring3dSetup& setup) {
  if (!is_3d(threed_class) || !library.built() || library.threed_class() != threed_class) [[unlikely]] return false;
  if (!setup_ok(setup)) [[unlikely]] return false;
  const NvTuringOccupancy* occupancy = nv_turing_occupancy(setup.sm);
  if (occupancy == nullptr) [[unlikely]] return false;
  const bool hopper = threed_class >= 0xcb97;

  NvTuringPushGroup group(push);
  Emitter e(push);
  // Step 1.
  e.also(push.set_object(kNvTuring3dSubchannel, threed_class));
  // Step 2.
  e.also(nv_turing_upload_macros(push, threed_class, library));
  // Step 3: clear the bits (value 0, the bit as mask).
  e.also(nv_turing_set_priv_reg(push, threed_class, hopper ? kNvTuringSmDispatchControlHopper : kNvTuringSmDispatchControl, 0, 1u << 3));
  e.also(nv_turing_set_priv_reg(push, threed_class, hopper ? kNvTuringWarpErrorReportMaskHopper : kNvTuringWarpErrorReportMask, 0, 1u << 14));
  basic_state(e, threed_class);
  raster_state(e);
  root_tables(e, threed_class);
  bindings(e, threed_class, setup);
  shader_state(e, threed_class, setup, occupancy->max_warps_per_sm);
  pools(e, setup);
  return group.finish(e.ok());
}

bool nv_turing_set_conservative_raster_priv(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringMacroLibrary& library,
                                            uint32_t field) {
  if (!is_3d(threed_class) || !library.built() || library.threed_class() != threed_class || field > 3) [[unlikely]] return false;
  const uint32_t reg = threed_class >= 0xcb97 ? kNvTuringConservativeRasterControlHopper : kNvTuringConservativeRasterControl;
  return nv_turing_set_priv_reg(push, threed_class, reg, field << 23, kNvTuringConservativeRasterMask);
}

}  // namespace hardware::nv_turing
