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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKepler3dMethods.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
namespace m = mthd::a097;   // KEPLER_B keeps every method used here at the same offset (Methods3D.md: two added, none changed)
using S = NvKeplerStatus;

namespace {

constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint32_t k16Bits = 0xffff;
constexpr uint32_t kGobBytes = 512;   // 9.8
constexpr uint32_t kMaxBlockHeight = 5;
constexpr uint32_t kTopologyPatch = 0xe;

uint32_t upper(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xff; }
uint32_t lower(uint64_t address) { return static_cast<uint32_t>(address); }
bool below_40(uint64_t address) { return address < k40Bits; }
bool range_ok(uint64_t address, uint64_t bytes) { return address < k40Bits && bytes <= k40Bits - address; }

// Runs `emit` on `push`; when it does not fit, the words it wrote are taken back.
template <typename Emit>
NvKeplerStatus group(mf::NvMemFifoPushWriter& push, Emit&& emit) {
  const uint64_t start = push.size();
  if (!emit()) [[unlikely]] {
    (void)push.rewind(start);
    return S::OutOfMemory;
  }
  return S::Ok;
}

bool one(mf::NvMemFifoPushWriter& push, uint32_t method, uint32_t value) { return push.method(kNvKepler3dSubchannel, method, value); }
template <uint64_t N>
bool run(mf::NvMemFifoPushWriter& push, uint32_t method, const uint32_t (&values)[N]) {
  return push.increasing(kNvKepler3dSubchannel, method, ArrayView<const uint32_t>(values));
}

bool target_ok(const NvKepler3dColorTarget& t, uint32_t width, uint32_t height) {
  if (t.format == 0) return true;
  return (t.address & (kGobBytes - 1)) == 0 && below_40(t.address) && t.width != 0 && t.height != 0 &&
         t.width <= kNvKepler3dMaxSurface && t.height <= kNvKepler3dMaxSurface && t.width >= width && t.height >= height &&
         t.block_height <= kMaxBlockHeight && t.format <= 0xff;
}

}  // namespace

bool nvk_3d_local_memory(uint32_t bytes_per_thread, uint32_t sm_count, uint32_t* per_warp, uint64_t* total) {
  if (per_warp == nullptr || total == nullptr || sm_count == 0) [[unlikely]] return false;
  const uint64_t thread = (uint64_t{bytes_per_thread} + 15) & ~uint64_t{15};
  const uint64_t warp = thread * 32;
  if (warp >= (uint64_t{1} << 26)) [[unlikely]] return false;
  const uint64_t all = warp * kNvKepler3dWarpsPerSm * sm_count;
  if (all >= (uint64_t{1} << 38)) [[unlikely]] return false;
  *per_warp = static_cast<uint32_t>(warp);
  *total = all;
  return true;
}

NvKeplerStatus nvk_3d_bind(mf::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel) {
  if (subchannel > 7 || (chip.classes.threed != mthd::a097::kClass && chip.classes.threed != mthd::a197::kClass)) [[unlikely]] {
    return S::BadArgument;
  }
  return push.set_object(subchannel, chip.classes.threed) ? S::Ok : S::OutOfMemory;
}

NvKeplerStatus nvk_3d_init(mf::NvMemFifoPushWriter& push, const NvKepler3dSetup& s) {
  if (!below_40(s.code_address) || !range_ok(s.local_address, s.local_bytes) || (s.local_address & 15) != 0) [[unlikely]] return S::BadArgument;
  if (s.local_bytes >= (uint64_t{1} << 38) || (s.local_per_warp & 15) != 0 || s.local_per_warp >= (1u << 26)) [[unlikely]] return S::BadArgument;
  if (s.tic_entries == 0 || s.tic_entries > (1u << 22) || s.tsc_entries == 0 || s.tsc_entries > (1u << 20)) [[unlikely]] return S::BadArgument;
  if ((s.tic_address & 31) != 0 || (s.tsc_address & 31) != 0 || !range_ok(s.tic_address, uint64_t{s.tic_entries} * 32) ||
      !range_ok(s.tsc_address, uint64_t{s.tsc_entries} * 32)) [[unlikely]] {
    return S::BadArgument;
  }
  if (s.bindless_slot >= kNvKepler3dConstantSlots || (s.vab_address & 0xff) != 0 || !range_ok(s.vab_address, kNvKepler3dVabBytes)) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    bool ok = one(push, m::kSetTextureInstructionOperand, m::kSetTextureInstructionOperand_Ordering.place(m::kSetTextureInstructionOperand_Ordering_KeplerOrder));
    ok = ok && one(push, m::kSetMaxTiWarpsPerBatch, m::kSetMaxTiWarpsPerBatch_V.place(kNvKepler3dMaxTiWarpsPerBatch));
    ok = ok && one(push, m::kSetShaderScheduling, m::kSetShaderScheduling_Mode.place(m::kSetShaderScheduling_Mode_OldestThreadFirst));
    const uint32_t region[2] = {upper(s.code_address), lower(s.code_address)};
    ok = ok && run(push, m::kSetProgramRegionA, region);
    const uint32_t local[5] = {upper(s.local_address), lower(s.local_address), static_cast<uint32_t>(s.local_bytes >> 32) & 0x3f,
                               lower(s.local_bytes), m::kSetShaderLocalMemoryE_DefaultSizePerWarp.place(s.local_per_warp)};
    ok = ok && run(push, m::kSetShaderLocalMemoryA, local);
    ok = ok && one(push, m::kSetShaderLocalMemoryWindow, kNvKepler3dLocalWindow);
    const uint32_t tsc[3] = {upper(s.tsc_address), lower(s.tsc_address), m::kSetTexSamplerPoolC_MaximumIndex.place(s.tsc_entries - 1)};
    ok = ok && run(push, m::kSetTexSamplerPoolA, tsc);
    const uint32_t tic[3] = {upper(s.tic_address), lower(s.tic_address), m::kSetTexHeaderPoolC_MaximumIndex.place(s.tic_entries - 1)};
    ok = ok && run(push, m::kSetTexHeaderPoolA, tic);
    ok = ok && one(push, m::kSetBindlessTexture, m::kSetBindlessTexture_ConstantBufferSlotSelect.place(s.bindless_slot));
    const uint32_t vab[3] = {upper(s.vab_address), lower(s.vab_address), m::kSetVabMemoryAreaC_Size.place(m::kSetVabMemoryAreaC_Size_Bytes256k)};
    ok = ok && run(push, m::kSetVabMemoryAreaA, vab);
    ok = ok && one(push, m::kSetWindowOrigin, m::kSetWindowOrigin_Mode.place(m::kSetWindowOrigin_Mode_UpperLeft) |
                                                   m::kSetWindowOrigin_FlipY.place(m::kSetWindowOrigin_FlipY_False));
    ok = ok && one(push, m::kSetViewportScaleOffset, m::kSetViewportScaleOffset_Enable.place(m::kSetViewportScaleOffset_Enable_True));
    ok = ok && one(push, m::kSetViewportZClip, m::kSetViewportZClip_Range.place(m::kSetViewportZClip_Range_ZeroToPositiveW));
    ok = ok && one(push, m::kSetShaderExceptions, m::kSetShaderExceptions_Enable.place(m::kSetShaderExceptions_Enable_False));
    ok = ok && one(push, m::kSetBlendStatePerTarget, m::kSetBlendStatePerTarget_Enable.place(m::kSetBlendStatePerTarget_Enable_True));
    return ok;
  });
}

NvKeplerStatus nvk_3d_framebuffer(mf::NvMemFifoPushWriter& push, const NvKepler3dFramebuffer& fb) {
  if (fb.color_count > kNvKepler3dColorTargets || fb.width == 0 || fb.height == 0 || fb.width > kNvKepler3dMaxSurface ||
      fb.height > kNvKepler3dMaxSurface || (fb.color_count == 0 && !fb.has_depth)) [[unlikely]] {
    return S::BadArgument;
  }
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    if (fb.color[i].format == 0 || !target_ok(fb.color[i], fb.width, fb.height)) [[unlikely]] return S::BadArgument;
  }
  if (fb.has_depth) {
    const NvKepler3dDepthTarget& z = fb.depth;
    if (z.format == 0 || z.format > 0x1f || (z.address & (kGobBytes - 1)) != 0 || !below_40(z.address) || z.width < fb.width ||
        z.height < fb.height || z.width > kNvKepler3dMaxSurface || z.height > kNvKepler3dMaxSurface || z.block_height > kMaxBlockHeight) [[unlikely]] {
      return S::BadArgument;
    }
  }
  return group(push, [&] {
    bool ok = true;
    uint32_t select = m::kSetCtSelect_TargetCount.place(fb.color_count);
    for (uint32_t i = 0; i < kNvKepler3dColorTargets && ok; ++i) {
      if (i >= fb.color_count) {
        ok = one(push, m::kSetColorTargetFormat(i), m::kSetColorTargetFormat_V_Disabled);
        continue;
      }
      const NvKepler3dColorTarget& t = fb.color[i];
      const uint32_t memory = m::kSetColorTargetMemory_BlockWidth.place(m::kSetColorTargetMemory_BlockWidth_OneGob) |
                              m::kSetColorTargetMemory_BlockHeight.place(t.block_height) |
                              m::kSetColorTargetMemory_BlockDepth.place(m::kSetColorTargetMemory_BlockDepth_OneGob) |
                              m::kSetColorTargetMemory_Layout.place(m::kSetColorTargetMemory_Layout_Blocklinear) |
                              m::kSetColorTargetMemory_ThirdDimensionControl.place(
                                  m::kSetColorTargetMemory_ThirdDimensionControl_ThirdDimensionDefinesArraySize);
      const uint32_t words[8] = {upper(t.address), lower(t.address), m::kSetColorTargetWidth_V.place(t.width),
                                 m::kSetColorTargetHeight_V.place(t.height), t.format, memory, m::kSetColorTargetThirdDimension_V.place(1),
                                 t.array_pitch};
      ok = run(push, m::kSetColorTargetA(i), words);
      // TARGETn: the colour target that the shader's output n writes; output i goes to target i.
      select |= i << (4 + 3 * i);
    }
    ok = ok && one(push, m::kSetCtSelect, select);
    if (fb.has_depth) {
      const NvKepler3dDepthTarget& z = fb.depth;
      const uint32_t words[5] = {upper(z.address), lower(z.address), m::kSetZtFormat_V.place(z.format),
                                 m::kSetZtBlockSize_Width.place(m::kSetZtBlockSize_Width_OneGob) | m::kSetZtBlockSize_Height.place(z.block_height) |
                                     m::kSetZtBlockSize_Depth.place(m::kSetZtBlockSize_Depth_OneGob),
                                 z.array_pitch};
      ok = ok && run(push, m::kSetZtA, words);
      const uint32_t size[3] = {m::kSetZtSizeA_Width.place(z.width), m::kSetZtSizeB_Height.place(z.height),
                                m::kSetZtSizeC_ThirdDimension.place(1) | m::kSetZtSizeC_Control.place(m::kSetZtSizeC_Control_ArraySizeIsOne)};
      ok = ok && run(push, m::kSetZtSizeA, size);
    }
    ok = ok && one(push, m::kSetZtSelect, m::kSetZtSelect_TargetCount.place(fb.has_depth ? 1 : 0));
    const uint32_t clip[2] = {m::kSetSurfaceClipHorizontal_X.place(0) | m::kSetSurfaceClipHorizontal_Width.place(fb.width),
                              m::kSetSurfaceClipVertical_Y.place(0) | m::kSetSurfaceClipVertical_Height.place(fb.height)};
    ok = ok && run(push, m::kSetSurfaceClipHorizontal, clip);
    return ok;
  });
}

NvKeplerStatus nvk_3d_viewport(mf::NvMemFifoPushWriter& push, uint32_t index, const NvKepler3dViewport& v) {
  if (index >= kNvKepler3dViewports || v.x > k16Bits || v.y > k16Bits || v.width > k16Bits || v.height > k16Bits) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    const uint32_t transform[6] = {v.scale[0], v.scale[1], v.scale[2], v.offset[0], v.offset[1], v.offset[2]};
    bool ok = run(push, m::kSetViewportScaleX(index), transform);
    const uint32_t clip[4] = {m::kSetViewportClipHorizontal_X0.place(v.x) | m::kSetViewportClipHorizontal_Width.place(v.width),
                              m::kSetViewportClipVertical_Y0.place(v.y) | m::kSetViewportClipVertical_Height.place(v.height), v.min_z, v.max_z};
    ok = ok && run(push, m::kSetViewportClipHorizontal(index), clip);
    return ok;
  });
}

NvKeplerStatus nvk_3d_scissor(mf::NvMemFifoPushWriter& push, uint32_t index, bool enable, uint32_t xmin, uint32_t xmax, uint32_t ymin, uint32_t ymax) {
  if (index >= kNvKepler3dViewports) [[unlikely]] return S::BadArgument;
  if (enable && (xmin > xmax || ymin > ymax || xmax > k16Bits || ymax > k16Bits)) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    if (!enable) return one(push, m::kSetScissorEnable(index), m::kSetScissorEnable_V_False);
    const uint32_t words[3] = {m::kSetScissorEnable_V_True, m::kSetScissorHorizontal_Xmin.place(xmin) | m::kSetScissorHorizontal_Xmax.place(xmax),
                               m::kSetScissorVertical_Ymin.place(ymin) | m::kSetScissorVertical_Ymax.place(ymax)};
    return run(push, m::kSetScissorEnable(index), words);
  });
}

NvKeplerStatus nvk_3d_clear(mf::NvMemFifoPushWriter& push, const NvKepler3dClear& c) {
  if ((c.color_mask == 0 && !c.depth) || c.color_mask > 0xf || c.target >= kNvKepler3dColorTargets || c.layer > k16Bits) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    bool ok = true;
    if (c.color_mask != 0) ok = run(push, m::kSetColorClearValue(0), c.color);
    if (c.depth) ok = ok && one(push, m::kSetZClearValue, c.depth_value);
    const uint32_t clear = m::kClearSurface_ZEnable.place(c.depth ? 1 : 0) | m::kClearSurface_REnable.place(c.color_mask & 1) |
                           m::kClearSurface_GEnable.place((c.color_mask >> 1) & 1) | m::kClearSurface_BEnable.place((c.color_mask >> 2) & 1) |
                           m::kClearSurface_AEnable.place((c.color_mask >> 3) & 1) | m::kClearSurface_MrtSelect.place(c.target) |
                           m::kClearSurface_RtArrayIndex.place(c.layer);
    ok = ok && one(push, m::kClearSurface, clear);
    return ok;
  });
}

NvKeplerStatus nvk_3d_program(mf::NvMemFifoPushWriter& push, const NvKepler3dProgram& p) {
  const uint32_t j = static_cast<uint32_t>(p.stage);
  if (j < 1 || j > 5 || (p.offset % kNvKepler3dProgramAlignment) != kNvKepler3dProgramAlignment - kNvKepler3dHeaderBytes || p.registers == 0 ||
      p.registers > 0xff || p.binding >= kNvKepler3dBindGroups) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    const uint32_t words[5] = {m::kSetPipelineShader_Enable.place(m::kSetPipelineShader_Enable_True) | m::kSetPipelineShader_Type.place(j),
                               m::kSetPipelineProgram_Offset.place(p.offset), 0, m::kSetPipelineRegisterCount_V.place(p.registers),
                               m::kSetPipelineBinding_Group.place(p.binding)};
    return run(push, m::kSetPipelineShader(j), words);
  });
}

NvKeplerStatus nvk_3d_disable_program(mf::NvMemFifoPushWriter& push, NvKepler3dStage stage) {
  const uint32_t j = static_cast<uint32_t>(stage);
  if (j < 2 || j > 5) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    return one(push, m::kSetPipelineShader(j), m::kSetPipelineShader_Enable.place(m::kSetPipelineShader_Enable_False) | m::kSetPipelineShader_Type.place(j));
  });
}

NvKeplerStatus nvk_3d_bind_constants(mf::NvMemFifoPushWriter& push, uint32_t g, uint32_t slot, uint64_t address, uint32_t bytes) {
  if (g >= kNvKepler3dBindGroups || slot >= kNvKepler3dConstantSlots || bytes > kNvKepler3dConstantBufferMaxBytes) [[unlikely]] return S::BadArgument;
  if (bytes != 0 && ((address & (kNvKepler3dConstantBufferAlignment - 1)) != 0 || !range_ok(address, bytes))) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    bool ok = true;
    if (bytes != 0) {
      const uint32_t selector[3] = {m::kSetConstantBufferSelectorA_Size.place(bytes), upper(address), lower(address)};
      ok = run(push, m::kSetConstantBufferSelectorA, selector);
    }
    ok = ok && one(push, m::kBindGroupConstantBuffer(g),
                   m::kBindGroupConstantBuffer_Valid.place(bytes != 0 ? 1 : 0) | m::kBindGroupConstantBuffer_ShaderSlot.place(slot));
    return ok;
  });
}

NvKeplerStatus nvk_3d_load_constants(mf::NvMemFifoPushWriter& push, uint64_t address, uint32_t bytes, uint32_t offset, ArrayView<const uint32_t> words) {
  if (bytes == 0 || bytes > kNvKepler3dConstantBufferMaxBytes || (address & (kNvKepler3dConstantBufferAlignment - 1)) != 0 || !range_ok(address, bytes) ||
      (offset & 3) != 0 || offset > bytes || words.size() > (bytes - offset) / 4) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    const uint32_t selector[3] = {m::kSetConstantBufferSelectorA_Size.place(bytes), upper(address), lower(address)};
    bool ok = run(push, m::kSetConstantBufferSelectorA, selector);
    // One increase-once header per 16 words: the first word is LOAD_CONSTANT_BUFFER_OFFSET, the rest go to LOAD_CONSTANT_BUFFER(0); the
    // offset advances by 4 with every word loaded (the order the document leaves open; status file, "Never run on hardware").
    uint32_t chunk[1 + kNvKepler3dLoadWords];
    for (uint64_t at = 0; at < words.size() && ok; at += kNvKepler3dLoadWords) {
      const uint64_t n = words.size() - at < kNvKepler3dLoadWords ? words.size() - at : kNvKepler3dLoadWords;
      chunk[0] = offset + static_cast<uint32_t>(at * 4);
      for (uint64_t k = 0; k < n; ++k) chunk[1 + k] = words[at + k];
      ok = push.increase_once(kNvKepler3dSubchannel, m::kLoadConstantBufferOffset, ArrayView<const uint32_t>(chunk, 1 + n));
    }
    return ok;
  });
}

NvKeplerStatus nvk_3d_vertex_stream(mf::NvMemFifoPushWriter& push, const NvKepler3dVertexStream& v) {
  if (v.index >= kNvKepler3dVertexStreams) [[unlikely]] return S::BadArgument;
  if (v.enable && (!below_40(v.address) || !below_40(v.limit) || v.limit < v.address || v.stride > 0xfff)) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    if (!v.enable) return one(push, m::kSetVertexStreamAFormat(v.index), m::kSetVertexStreamAFormat_Enable.place(m::kSetVertexStreamAFormat_Enable_False));
    const uint32_t stream[4] = {m::kSetVertexStreamAFormat_Stride.place(v.stride) | m::kSetVertexStreamAFormat_Enable.place(m::kSetVertexStreamAFormat_Enable_True),
                                upper(v.address), lower(v.address), v.per_instance ? (v.divisor == 0 ? 1u : v.divisor) : 0u};
    bool ok = run(push, m::kSetVertexStreamAFormat(v.index), stream);
    const uint32_t limit[2] = {upper(v.limit), lower(v.limit)};
    ok = ok && run(push, m::kSetVertexStreamLimitAA(v.index), limit);
    ok = ok && one(push, m::kSetVertexStreamInstanceA(v.index), m::kSetVertexStreamInstanceA_IsInstanced.place(v.per_instance ? 1 : 0));
    return ok;
  });
}

NvKeplerStatus nvk_3d_vertex_attributes(mf::NvMemFifoPushWriter& push, ArrayView<const NvKepler3dVertexAttribute> attributes) {
  if (attributes.size() == 0 || attributes.size() > kNvKepler3dVertexAttributes) [[unlikely]] return S::BadArgument;
  uint32_t words[kNvKepler3dVertexAttributes];
  for (uint64_t k = 0; k < attributes.size(); ++k) {
    const NvKepler3dVertexAttribute& a = attributes[k];
    if (a.index != k || a.stream >= kNvKepler3dVertexStreams || a.offset > 0x3fff || a.widths > 0x3f || a.type > 7 || a.type == 0) [[unlikely]] {
      return S::BadArgument;
    }
    words[k] = m::kSetVertexAttributeA_Stream.place(a.stream) |
               m::kSetVertexAttributeA_Source.place(a.active ? m::kSetVertexAttributeA_Source_Active : m::kSetVertexAttributeA_Source_Inactive) |
               m::kSetVertexAttributeA_Offset.place(a.offset) | m::kSetVertexAttributeA_ComponentBitWidths.place(a.widths) |
               m::kSetVertexAttributeA_NumericalType.place(a.type) | m::kSetVertexAttributeA_SwapRAndB.place(a.swap_rb ? 1 : 0);
  }
  return group(push, [&] {
    return push.increasing(kNvKepler3dSubchannel, m::kSetVertexAttributeA(0), ArrayView<const uint32_t>(words, attributes.size()));
  });
}

NvKeplerStatus nvk_3d_blend(mf::NvMemFifoPushWriter& push, const NvKepler3dBlend& b) {
  if (b.targets == 0 || b.targets > kNvKepler3dColorTargets) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    bool ok = run(push, m::kSetBlendConstRed, b.constant);
    for (uint32_t j = 0; j < b.targets && ok; ++j) {
      const NvKepler3dBlendTarget& t = b.target[j];
      ok = one(push, m::kSetBlend(j), m::kSetBlend_Enable.place(t.enable ? 1 : 0));
      if (!t.enable) continue;
      const uint32_t words[7] = {m::kSetBlendPerTargetSeparateForAlpha_Enable.place(1), t.color_op, t.color_src, t.color_dst,
                                 t.alpha_op, t.alpha_src, t.alpha_dst};
      ok = ok && run(push, m::kSetBlendPerTargetSeparateForAlpha(j), words);
    }
    return ok;
  });
}

NvKeplerStatus nvk_3d_depth(mf::NvMemFifoPushWriter& push, bool test, bool write, uint32_t func) {
  if (func < m::kSetDepthFunc_V_OglNever || func > m::kSetDepthFunc_V_OglAlways) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    bool ok = one(push, m::kSetDepthTest, m::kSetDepthTest_Enable.place(test ? 1 : 0));
    ok = ok && one(push, m::kSetDepthWrite, m::kSetDepthWrite_Enable.place(write ? 1 : 0));
    ok = ok && one(push, m::kSetDepthFunc, func);
    return ok;
  });
}

NvKeplerStatus nvk_3d_cull(mf::NvMemFifoPushWriter& push, bool enable, uint32_t front_face, uint32_t cull_face) {
  if ((front_face != m::kOglSetFrontFace_V_Cw && front_face != m::kOglSetFrontFace_V_Ccw) ||
      (cull_face != m::kOglSetCullFace_V_Front && cull_face != m::kOglSetCullFace_V_Back && cull_face != m::kOglSetCullFace_V_FrontAndBack)) [[unlikely]] {
    return S::BadArgument;
  }
  return group(push, [&] {
    const uint32_t words[3] = {m::kOglSetCull_Enable.place(enable ? 1 : 0), front_face, cull_face};
    return run(push, m::kOglSetCull, words);
  });
}

NvKeplerStatus nvk_3d_color_write(mf::NvMemFifoPushWriter& push, uint32_t target, uint32_t mask) {
  if (target >= kNvKepler3dColorTargets || mask > 0xf) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    return one(push, m::kSetCtWrite(target), m::kSetCtWrite_REnable.place(mask & 1) | m::kSetCtWrite_GEnable.place((mask >> 1) & 1) |
                                                 m::kSetCtWrite_BEnable.place((mask >> 2) & 1) | m::kSetCtWrite_AEnable.place((mask >> 3) & 1));
  });
}

NvKeplerStatus nvk_3d_invalidate_textures(mf::NvMemFifoPushWriter& push, bool data) {
  return group(push, [&] {
    bool ok = one(push, m::kInvalidateTextureHeaderCache, m::kInvalidateTextureHeaderCache_Lines.place(m::kInvalidateTextureHeaderCache_Lines_All));
    ok = ok && one(push, m::kInvalidateSamplerCache, m::kInvalidateSamplerCache_Lines.place(m::kInvalidateSamplerCache_Lines_All));
    if (data) ok = ok && one(push, m::kInvalidateTextureDataCache, m::kInvalidateTextureDataCache_Lines.place(m::kInvalidateTextureDataCache_Lines_All));
    return ok;
  });
}

NvKeplerStatus nvk_3d_invalidate_shaders(mf::NvMemFifoPushWriter& push) {
  return group(push, [&] {
    return one(push, m::kInvalidateShaderCaches, m::kInvalidateShaderCaches_Instruction.place(1) | m::kInvalidateShaderCaches_Data.place(1) |
                                                     m::kInvalidateShaderCaches_Constant.place(1));
  });
}

namespace {

uint32_t begin_word(uint32_t topology, uint32_t instance) {
  return m::kBegin_Op.place(topology) |
         m::kBegin_InstanceId.place(instance == 0 ? m::kBegin_InstanceId_First : m::kBegin_InstanceId_Subsequent) |
         m::kBegin_PrimitiveId.place(m::kBegin_PrimitiveId_First);
}

}  // namespace

NvKeplerStatus nvk_3d_draw(mf::NvMemFifoPushWriter& push, const NvKepler3dDraw& d) {
  if (d.topology > kTopologyPatch || d.count == 0 || d.instances == 0 || d.count > 0xffffffffu - d.first) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    bool ok = one(push, m::kSetGlobalBaseInstanceIndex, d.first_instance);
    for (uint32_t i = 0; i < d.instances && ok; ++i) {
      ok = one(push, m::kBegin, begin_word(d.topology, i));
      const uint32_t range[2] = {d.first, d.count};
      ok = ok && run(push, m::kSetVertexArrayStart, range);
      ok = ok && one(push, m::kEnd, 0);
    }
    return ok;
  });
}

NvKeplerStatus nvk_3d_draw_indexed(mf::NvMemFifoPushWriter& push, const NvKepler3dIndexedDraw& d) {
  const uint32_t size = 1u << static_cast<uint32_t>(d.size);
  if (static_cast<uint32_t>(d.size) > 2 || d.topology > kTopologyPatch || d.count == 0 || d.instances == 0 || (d.address & (size - 1)) != 0 ||
      !below_40(d.address) || !below_40(d.limit) || d.limit < d.address) [[unlikely]] {
    return S::BadArgument;
  }
  const uint64_t available = (d.limit - d.address + 1) / size;
  if (d.first > available || d.count > available - d.first) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    const uint32_t buffer[5] = {upper(d.address), lower(d.address), upper(d.limit), lower(d.limit),
                                m::kSetIndexBufferE_IndexSize.place(static_cast<uint32_t>(d.size))};
    bool ok = run(push, m::kSetIndexBufferA, buffer);
    ok = ok && one(push, m::kSetGlobalBaseVertexIndex, static_cast<uint32_t>(d.base_vertex));
    ok = ok && one(push, m::kSetGlobalBaseInstanceIndex, d.first_instance);
    for (uint32_t i = 0; i < d.instances && ok; ++i) {
      ok = one(push, m::kBegin, begin_word(d.topology, i));
      const uint32_t range[2] = {d.first, d.count};
      ok = ok && run(push, m::kSetIndexBufferF, range);
      ok = ok && one(push, m::kEnd, 0);
    }
    return ok;
  });
}

NvKeplerStatus nvk_3d_fence(mf::NvMemFifoPushWriter& push, uint64_t address, uint32_t payload) {
  if ((address & 3) != 0 || !range_ok(address, 4)) [[unlikely]] return S::BadArgument;
  return group(push, [&] {
    const uint32_t d = m::kSetReportSemaphoreD_Operation.place(m::kSetReportSemaphoreD_Operation_Release) |
                       m::kSetReportSemaphoreD_Release.place(m::kSetReportSemaphoreD_Release_AfterAllPreceedingWritesComplete) |
                       m::kSetReportSemaphoreD_PipelineLocation.place(m::kSetReportSemaphoreD_PipelineLocation_All) |
                       m::kSetReportSemaphoreD_StructureSize.place(m::kSetReportSemaphoreD_StructureSize_OneWord);
    const uint32_t words[4] = {upper(address), lower(address), payload, d};
    return run(push, m::kSetReportSemaphoreA, words);
  });
}

}  // namespace hardware::nv_kepler
