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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringShader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"

namespace hardware::nv_turing {

using nv_memfifo::NvMemFifoPushWriter;

namespace {

namespace t = mthd::threed;
namespace c = mthd::compute;
namespace t1 = desc::sphv4t1;
namespace t2 = desc::sphv4t2;
using SV = NvTuringSphSystemValue;

constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }

template <uint64_t N>
bool listed(const uint16_t (&classes)[N], uint16_t cls) {
  for (const uint16_t known : classes) {
    if (known == cls) return true;
  }
  return false;
}

// The three type 1 positions of each system value (input, output, VMAP), in the order of NvTuringSphSystemValue.
struct VtgSystemField {
  StructField imap, omap, vmap;
};
#define NV_TURING_SV(name) VtgSystemField{t1::kImap##name, t1::kOmap##name, t1::kVmap##name}
constexpr VtgSystemField kVtgSystem[kNvTuringSphSystemValues] = {
    NV_TURING_SV(VprsTableIndex), NV_TURING_SV(PrimitiveId), NV_TURING_SV(RtArrayIndex), NV_TURING_SV(ViewportIndex),
    NV_TURING_SV(PointSize), NV_TURING_SV(PositionX), NV_TURING_SV(PositionY), NV_TURING_SV(PositionZ), NV_TURING_SV(PositionW),
    NV_TURING_SV(ColorFrontDiffuseRed), NV_TURING_SV(ColorFrontDiffuseGreen), NV_TURING_SV(ColorFrontDiffuseBlue),
    NV_TURING_SV(ColorFrontDiffuseAlpha), NV_TURING_SV(ColorFrontSpecularRed), NV_TURING_SV(ColorFrontSpecularGreen),
    NV_TURING_SV(ColorFrontSpecularBlue), NV_TURING_SV(ColorFrontSpecularAlpha), NV_TURING_SV(ColorBackDiffuseRed),
    NV_TURING_SV(ColorBackDiffuseGreen), NV_TURING_SV(ColorBackDiffuseBlue), NV_TURING_SV(ColorBackDiffuseAlpha),
    NV_TURING_SV(ColorBackSpecularRed), NV_TURING_SV(ColorBackSpecularGreen), NV_TURING_SV(ColorBackSpecularBlue),
    NV_TURING_SV(ColorBackSpecularAlpha), NV_TURING_SV(ClipDistance0), NV_TURING_SV(ClipDistance1), NV_TURING_SV(ClipDistance2),
    NV_TURING_SV(ClipDistance3), NV_TURING_SV(ClipDistance4), NV_TURING_SV(ClipDistance5), NV_TURING_SV(ClipDistance6),
    NV_TURING_SV(ClipDistance7), NV_TURING_SV(PointSpriteS), NV_TURING_SV(PointSpriteT), NV_TURING_SV(FogCoordinate),
    NV_TURING_SV(TessellationEvaluationPointU), NV_TURING_SV(TessellationEvaluationPointV), NV_TURING_SV(InstanceId),
    NV_TURING_SV(VertexId), NV_TURING_SV(ViewportMask), NV_TURING_SV(ViewportMask2), NV_TURING_SV(Barycentric0),
    NV_TURING_SV(Barycentric1), NV_TURING_SV(Barycentric2), NV_TURING_SV(Barycentric0W), NV_TURING_SV(Barycentric1W),
    NV_TURING_SV(Barycentric2W),
};
#undef NV_TURING_SV

// The one-bit inputs of the pixel header; `bits` 0 marks a system value whose pixel input is an interpolation mode instead.
struct PsSystemField {
  SV value;
  StructField field;
};
constexpr PsSystemField kPsSystem[] = {
    {SV::VprsTableIndex, t2::kImapVprsTableIndex}, {SV::PrimitiveId, t2::kImapPrimitiveId}, {SV::RtArrayIndex, t2::kImapRtArrayIndex},
    {SV::ViewportIndex, t2::kImapViewportIndex}, {SV::PointSize, t2::kImapPointSize}, {SV::PositionX, t2::kImapPositionX},
    {SV::PositionY, t2::kImapPositionY}, {SV::PositionZ, t2::kImapPositionZ}, {SV::PositionW, t2::kImapPositionW},
    {SV::ClipDistance0, t2::kImapClipDistance0}, {SV::ClipDistance1, t2::kImapClipDistance1}, {SV::ClipDistance2, t2::kImapClipDistance2},
    {SV::ClipDistance3, t2::kImapClipDistance3}, {SV::ClipDistance4, t2::kImapClipDistance4}, {SV::ClipDistance5, t2::kImapClipDistance5},
    {SV::ClipDistance6, t2::kImapClipDistance6}, {SV::ClipDistance7, t2::kImapClipDistance7}, {SV::PointSpriteS, t2::kImapPointSpriteS},
    {SV::PointSpriteT, t2::kImapPointSpriteT}, {SV::FogCoordinate, t2::kImapFogCoordinate},
    {SV::TessellationEvaluationPointU, t2::kImapTessellationEvaluationPointU},
    {SV::TessellationEvaluationPointV, t2::kImapTessellationEvaluationPointV}, {SV::InstanceId, t2::kImapInstanceId},
    {SV::VertexId, t2::kImapVertexId},
};

constexpr StructField kPsColor[8] = {t2::kImapColorDiffuseRed,   t2::kImapColorDiffuseGreen,  t2::kImapColorDiffuseBlue,
                                     t2::kImapColorDiffuseAlpha, t2::kImapColorSpecularRed,   t2::kImapColorSpecularGreen,
                                     t2::kImapColorSpecularBlue, t2::kImapColorSpecularAlpha};
constexpr StructField kPsColorExt[8] = {t2::kImapColorDiffuseRedExt,   t2::kImapColorDiffuseGreenExt,  t2::kImapColorDiffuseBlueExt,
                                        t2::kImapColorDiffuseAlphaExt, t2::kImapColorSpecularRedExt,   t2::kImapColorSpecularGreenExt,
                                        t2::kImapColorSpecularBlueExt, t2::kImapColorSpecularAlphaExt};
constexpr StructField kPsBarycentric[6] = {t2::kImapBarycentric0,  t2::kImapBarycentric1,  t2::kImapBarycentric2,
                                           t2::kImapBarycentric0W, t2::kImapBarycentric1W, t2::kImapBarycentric2W};
constexpr StructField kPsViewportBarycentricExt[8] = {t2::kImapViewportMaskExt,   t2::kImapViewportMask2Ext, t2::kImapBarycentric0Ext,
                                                      t2::kImapBarycentric1Ext,   t2::kImapBarycentric2Ext,  t2::kImapBarycentric0WExt,
                                                      t2::kImapBarycentric1WExt,  t2::kImapBarycentric2WExt};

bool topology_ok(uint32_t topology) {
  return topology == 0 || topology == t1::output_topology::kPointlist || topology == t1::output_topology::kLinestrip ||
         topology == t1::output_topology::kTrianglestrip;
}

// Words 0 to 4 (identical in both types) and SPH_TYPE / VERSION.
void write_common(NvTuringStructWriter& w, const NvTuringSphCommon& c, uint32_t type) {
  w.set(t1::kSphType, type);
  w.set(t1::kVersion, kNvTuringSphVersion);
  w.set(t1::kShaderType, static_cast<uint32_t>(c.stage));
  w.set(t1::kMrtEnable, c.mrt_enable ? 1 : 0);
  w.set(t1::kKillsPixels, c.kills_pixels ? 1 : 0);
  w.set(t1::kDoesGlobalStore, c.does_global_store ? 1 : 0);
  w.set(t1::kSassVersion, c.sass_version);
  w.set(t1::kStreamOutMask, c.stream_out_mask);
  w.set(t1::kShaderLocalMemoryLowSize, c.local_memory_low_bytes);
  w.set(t1::kPerPatchAttributeCount, c.per_patch_attribute_count);
  w.set(t1::kShaderLocalMemoryHighSize, c.local_memory_high_bytes);
  w.set(t1::kThreadsPerInputPrimitive, c.threads_per_input_primitive);
  w.set(t1::kOutputTopology, c.output_topology);
  w.set(t1::kMaxOutputVertexCount, c.max_output_vertex_count);
  w.set(t1::kStoreReqStart, c.store_req_start);
  w.set(t1::kStoreReqEnd, c.store_req_end);
}

// Bits of a mask, one field per bit: generic (32 x 4, stride 4) and texture (10 x 4) maps.
void write_components(NvTuringStructWriter& w, const StructField (&fields)[4], uint32_t count, const uint32_t* words, uint64_t wide) {
  for (uint32_t i = 0; i < count; ++i) {
    for (uint32_t comp = 0; comp < 4; ++comp) {
      const uint32_t bit = 4 * i + comp;
      const uint32_t value = words ? (words[bit / 32] >> (bit % 32)) & 1u : static_cast<uint32_t>((wide >> bit) & 1u);
      w.set(fields[comp], value, i);
    }
  }
}

bool zero_and_fail(ArrayView<uint32_t> out) {
  out.fill(0);
  return false;
}

bool constant_buffer_class(uint16_t cls, bool* hopper) {
  if (listed(t::kClasses, cls)) {
    *hopper = cls >= 0xcb97;
    return true;
  }
  if (listed(c::kClasses, cls)) {
    *hopper = cls >= 0xcbc0;
    return true;
  }
  return false;
}

}  // namespace

bool nv_turing_sph_vtg(const NvTuringSphVtg& sph, ArrayView<uint32_t> out) {
  if (out.size() < kNvTuringSphWords) [[unlikely]] return false;
  ArrayView<uint32_t> words = out.first(kNvTuringSphWords);
  words.fill(0);
  if (sph.common.stage == NvTuringSphStage::Pixel || static_cast<uint32_t>(sph.common.stage) == 0 ||
      static_cast<uint32_t>(sph.common.stage) > 5 || !topology_ok(sph.common.output_topology)) [[unlikely]] {
    return false;
  }
  if (!fits(sph.inputs.texture, 40) || !fits(sph.outputs.texture, 40) || !fits(sph.vmap.texture, 40)) [[unlikely]] return zero_and_fail(words);
  NvTuringStructWriter w(words);
  write_common(w, sph.common, t1::sph_type::kType01Vtg);
  for (uint32_t v = 0; v < kNvTuringSphSystemValues; ++v) {
    w.set(kVtgSystem[v].imap, (sph.inputs.system >> v) & 1u);
    w.set(kVtgSystem[v].omap, (sph.outputs.system >> v) & 1u);
    w.set(kVtgSystem[v].vmap, (sph.vmap.system >> v) & 1u);
  }
  if ((sph.inputs.system | sph.outputs.system | sph.vmap.system) >> kNvTuringSphSystemValues) [[unlikely]] return zero_and_fail(words);
  constexpr StructField kGi[4] = {t1::kGenericImapX, t1::kGenericImapY, t1::kGenericImapZ, t1::kGenericImapW};
  constexpr StructField kGo[4] = {t1::kGenericOmapX, t1::kGenericOmapY, t1::kGenericOmapZ, t1::kGenericOmapW};
  constexpr StructField kGv[4] = {t1::kGenericVmapX, t1::kGenericVmapY, t1::kGenericVmapZ, t1::kGenericVmapW};
  constexpr StructField kTi[4] = {t1::kTexImapS, t1::kTexImapT, t1::kTexImapR, t1::kTexImapQ};
  constexpr StructField kTo[4] = {t1::kTexOmapS, t1::kTexOmapT, t1::kTexOmapR, t1::kTexOmapQ};
  constexpr StructField kTv[4] = {t1::kTexVmapS, t1::kTexVmapT, t1::kTexVmapR, t1::kTexVmapQ};
  write_components(w, kGi, kNvTuringSphGenerics, sph.inputs.generic, 0);
  write_components(w, kGo, kNvTuringSphGenerics, sph.outputs.generic, 0);
  write_components(w, kGv, kNvTuringSphGenerics, sph.vmap.generic, 0);
  write_components(w, kTi, kNvTuringSphTextures, nullptr, sph.inputs.texture);
  write_components(w, kTo, kNvTuringSphTextures, nullptr, sph.outputs.texture);
  write_components(w, kTv, kNvTuringSphTextures, nullptr, sph.vmap.texture);
  if (!w.ok()) [[unlikely]] return zero_and_fail(words);
  return true;
}

bool nv_turing_sph_ps(const NvTuringSphPs& sph, ArrayView<uint32_t> out) {
  if (out.size() < kNvTuringSphWords) [[unlikely]] return false;
  ArrayView<uint32_t> words = out.first(kNvTuringSphWords);
  words.fill(0);
  if (sph.common.stage != NvTuringSphStage::Pixel || !topology_ok(sph.common.output_topology)) [[unlikely]] return false;
  // Only the one-bit pixel inputs may be set as system values.
  uint64_t allowed = 0;
  for (const PsSystemField& f : kPsSystem) allowed |= nv_turing_sph_bit(f.value);
  if ((sph.system_inputs & ~allowed) != 0) [[unlikely]] return false;
  if (!fits(sph.system_values_a_ext, 24) || !fits(sph.system_values_b_ext, 8) || !fits(sph.color_ext, 8) ||
      !fits(sph.system_values_c_ext, 16) || !fits(sph.texture_ext, 40) || !fits(sph.viewport_barycentric_ext, 8)) [[unlikely]] {
    return false;
  }
  NvTuringStructWriter w(words);
  write_common(w, sph.common, t2::sph_type::kType02Ps);
  for (const PsSystemField& f : kPsSystem) w.set(f.field, (sph.system_inputs >> static_cast<uint32_t>(f.value)) & 1u);
  constexpr StructField kGeneric[4] = {t2::kGenericImapX, t2::kGenericImapY, t2::kGenericImapZ, t2::kGenericImapW};
  constexpr StructField kTexture[4] = {t2::kTexImapS, t2::kTexImapT, t2::kTexImapR, t2::kTexImapQ};
  for (uint32_t i = 0; i < kNvTuringSphGenerics; ++i) {
    for (uint32_t comp = 0; comp < 4; ++comp) w.set(kGeneric[comp], static_cast<uint32_t>(sph.generic[i][comp]), i);
  }
  for (uint32_t i = 0; i < kNvTuringSphTextures; ++i) {
    for (uint32_t comp = 0; comp < 4; ++comp) w.set(kTexture[comp], static_cast<uint32_t>(sph.texture[i][comp]), i);
  }
  for (uint32_t i = 0; i < 8; ++i) w.set(kPsColor[i], static_cast<uint32_t>(sph.color[i]));
  w.set(t2::kImapViewportMask, static_cast<uint32_t>(sph.viewport_mask));
  w.set(t2::kImapViewportMask2, static_cast<uint32_t>(sph.viewport_mask2));
  for (uint32_t i = 0; i < 6; ++i) w.set(kPsBarycentric[i], static_cast<uint32_t>(sph.barycentric[i]));
  constexpr StructField kTarget[4] = {t2::kOmapRed, t2::kOmapGreen, t2::kOmapBlue, t2::kOmapAlpha};
  for (uint32_t target = 0; target < 8; ++target) {
    for (uint32_t comp = 0; comp < 4; ++comp) w.set(kTarget[comp], (sph.target_outputs >> (4 * target + comp)) & 1u, target);
  }
  w.set(t2::kOmapSampleMask, sph.sample_mask_output ? 1 : 0);
  w.set(t2::kOmapDepth, sph.depth_output ? 1 : 0);
  w.set(t2::kReadsInterlockTicket, sph.reads_interlock_ticket ? 1 : 0);
  w.set(t2::kUsesInnerCoverage, sph.uses_inner_coverage ? 1 : 0);
  for (uint32_t i = 0; i < 24; ++i) w.set(t2::kImapSystemValuesAExt, (sph.system_values_a_ext >> i) & 1u, i);
  for (uint32_t i = 0; i < 8; ++i) w.set(t2::kImapSystemValuesBExt, (sph.system_values_b_ext >> i) & 1u, i);
  for (uint32_t i = 0; i < 16; ++i) w.set(t2::kImapSystemValuesCExt, (sph.system_values_c_ext >> i) & 1u, i);
  constexpr StructField kGenericExt[4] = {t2::kGenericImapXExt, t2::kGenericImapYExt, t2::kGenericImapZExt, t2::kGenericImapWExt};
  constexpr StructField kTextureExt[4] = {t2::kTexImapSExt, t2::kTexImapTExt, t2::kTexImapRExt, t2::kTexImapQExt};
  write_components(w, kGenericExt, kNvTuringSphGenerics, sph.generic_ext, 0);
  write_components(w, kTextureExt, kNvTuringSphTextures, nullptr, sph.texture_ext);
  for (uint32_t i = 0; i < 8; ++i) w.set(kPsColorExt[i], (sph.color_ext >> i) & 1u);
  for (uint32_t i = 0; i < 8; ++i) w.set(kPsViewportBarycentricExt[i], (sph.viewport_barycentric_ext >> i) & 1u);
  if (!w.ok()) [[unlikely]] return zero_and_fail(words);
  return true;
}

uint32_t nv_turing_program_prefetch(uint64_t code_bytes) {
  const uint64_t blocks = code_bytes / 256 + (code_bytes % 256 != 0);
  return blocks < 127 ? static_cast<uint32_t>(blocks) : 127u;
}

bool nv_turing_bind_pipeline_stage(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringPipelineStage& stage) {
  namespace sh = t::set_pipeline_shader;
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  const uint32_t slot = static_cast<uint32_t>(stage.slot);
  if (slot >= kNvTuringPipelineSlots || static_cast<uint32_t>(stage.type) > 5) [[unlikely]] return false;
  const uint32_t s = kNvTuring3dSubchannel;
  const auto at = [slot](uint32_t base) { return mthd::at(base, t::kSetPipelineShaderStride, slot); };
  NvTuringPushGroup group(push);
  if (!stage.enable) {
    return group.finish(push.method(s, at(t::kSetPipelineShader), sh::kEnable.place(sh::enable::kFalse)));
  }
  if ((stage.header_address & 127) != 0 || !fits(stage.header_address, 40) || !fits(stage.registers, 9) ||
      stage.binding_group >= kNvTuringBindingGroups) [[unlikely]] {
    return false;
  }
  bool ok = push.method(s, at(t::kSetPipelineShader), sh::kEnable.place(sh::enable::kTrue) | sh::kType.place(static_cast<uint32_t>(stage.type)));
  ok = ok && push.method(s, at(t::kSetPipelineRegisterCount), t::set_pipeline_register_count::kV.place(stage.registers));
  ok = ok && push.method(s, at(t::kSetPipelineBinding), t::set_pipeline_binding::kGroup.place(stage.binding_group));
  ok = ok && nv_turing_push_run(push, s, at(t::kSetPipelineProgramAddressA), {hi32(stage.header_address), lo32(stage.header_address)});
  if (mthd::defined_in(t::kClasses, t::kSetPipelineProgramPrefetchClasses, threed_class)) {
    ok = ok && push.method(s, at(t::kSetPipelineProgramPrefetch),
                           t::set_pipeline_program_prefetch::kSizeInBlocks.place(nv_turing_program_prefetch(stage.code_bytes)));
  }
  return group.finish(ok);
}

bool nv_turing_invalidate_instructions(NvMemFifoPushWriter& push, uint16_t cls, bool wait) {
  NvTuringPushGroup group(push);
  bool ok = false;
  if (listed(t::kClasses, cls)) {
    ok = wait ? push.method(kNvTuring3dSubchannel, t::kInvalidateShaderCaches, t::invalidate_shader_caches::kInstruction.place(1))
              : push.method(kNvTuring3dSubchannel, t::kInvalidateShaderCachesNoWfi, t::invalidate_shader_caches_no_wfi::kInstruction.place(1));
  } else if (listed(c::kClasses, cls)) {
    ok = wait ? push.method(kNvTuringComputeSubchannel, c::kInvalidateShaderCaches, c::invalidate_shader_caches::kInstruction.place(1))
              : push.method(kNvTuringComputeSubchannel, c::kInvalidateShaderCachesNoWfi,
                            c::invalidate_shader_caches_no_wfi::kInstruction.place(1));
  } else [[unlikely]] {
    return false;
  }
  return group.finish(ok);
}

bool nv_turing_select_constant_buffer(NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address, uint32_t bytes) {
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  if ((address % kNvTuringConstantBufferAlignment) != 0 || !fits(address, 40)) [[unlikely]] return false;
  if (bytes == 0 || (bytes & 15) != 0 || bytes > kNvTuringConstantBufferMaxBytes) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  const bool ok = nv_turing_push_run(push, kNvTuring3dSubchannel, t::kSetConstantBufferSelectorA,
                                     {t::set_constant_buffer_selector_a::kSize.place(bytes), hi32(address), lo32(address)});
  return group.finish(ok);
}

bool nv_turing_load_constant_buffer(NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t offset, ArrayView<const uint32_t> words) {
  if (!listed(t::kClasses, threed_class)) [[unlikely]] return false;
  if ((offset & 3) != 0 || words.empty() || offset >= kNvTuringConstantBufferMaxBytes ||
      words.size() > (kNvTuringConstantBufferMaxBytes - offset) / 4) [[unlikely]] {
    return false;
  }
  // LOAD_CONSTANT_BUFFER(0) directly follows LOAD_CONSTANT_BUFFER_OFFSET (a one-increment run would deliver the same words).
  static_assert(t::kLoadConstantBuffer == t::kLoadConstantBufferOffset + 4);
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  bool ok = push.method(s, t::kLoadConstantBufferOffset, t::load_constant_buffer_offset::kV.place(offset));
  ok = ok && push.non_increasing(s, t::kLoadConstantBuffer, words);
  return group.finish(ok);
}

bool nv_turing_bind_constant_buffer(NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t group_index, uint32_t slot, bool valid) {
  namespace b = t::bind_group_constant_buffer;
  if (!listed(t::kClasses, threed_class) || group_index >= kNvTuringBindingGroups || slot >= kNvTuringConstantBufferSlots) [[unlikely]] {
    return false;
  }
  NvTuringPushGroup group(push);
  const bool ok = push.method(kNvTuring3dSubchannel, mthd::at(t::kBindGroupConstantBuffer, t::kBindGroupConstantBufferStride, group_index),
                              b::kValid.place(valid ? b::valid::kTrue : b::valid::kFalse) | b::kShaderSlot.place(slot));
  return group.finish(ok);
}

bool nv_turing_bindless_constant_buffer(uint16_t cls, uint64_t address, uint32_t bytes, uint32_t (&out)[4]) {
  for (uint32_t& w : out) w = 0;
  bool hopper = false;
  if (!constant_buffer_class(cls, &hopper)) [[unlikely]] return false;
  if ((address % kNvTuringConstantBufferAlignment) != 0 || bytes == 0 || (bytes & 15) != 0) [[unlikely]] return false;
  const uint32_t address_shift = hopper ? 6 : 4, address_bits = hopper ? 51 : 45, size_bits = 64 - address_bits;
  const uint64_t a = address >> address_shift, size = bytes >> 4;
  if (!fits(a, address_bits) || !fits(size, size_bits)) [[unlikely]] return false;
  const uint64_t handle = a | (size << address_bits);
  out[0] = lo32(handle);
  out[1] = hi32(handle);
  return true;
}

}  // namespace hardware::nv_turing
