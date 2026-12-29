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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"

namespace hardware::nv_fermi {

namespace {

namespace a3d = cls::fermi_a;
namespace b3d = cls::fermi_b;
namespace cp = cls::fermi_compute_a;
namespace twod = cls::fermi_twod_a;

constexpr uint32_t kFloatZero = 0x00000000u;  // 0.0f
constexpr uint32_t kFloatOne = 0x3f800000u;   // 1.0f

// 11.5 step 3, CSAA off: Mesa's CSAA_ENABLE is method 0x15b4, which NVC0Fermi.Methods3D.md does not list (status file).
constexpr uint32_t kMthdCsaaEnable = 0x15b4;

// Step 4: the undocumented methods with the values Mesa writes on every Fermi class, in the document's order. VERTEX_ID_GEN_MODE
// (SET_DA_OUTPUT) sits between 0x1610 and 0x030c.
struct Raw {
  uint32_t method;
  uint32_t value;
};
constexpr Raw kMagicBefore[] = {
    {0x10cc, 0xff},   {0x10e0, 0xff},   {0x10e4, 0xff}, {0x10ec, 0xff}, {0x10f0, 0xff}, {0x074c, 0x3f},
    {0x16a8, 0x00030003}, {0x1794, 0x00020002}, {0x12ac, 0}, {0x0218, 0x10}, {0x10fc, 0x10}, {0x1290, 0x10},
    {0x12d8, 0x10},   {0x12dc, 0x10},   {0x1140, 0x10}, {0x1610, 0xe},
};
constexpr Raw kMagicAfter[] = {
    {0x030c, 0}, {0x0300, 3}, {0x02d0, 0x3fffff}, {0x0fdc, 1}, {0x19c0, 1}, {0x075c, 3},
};

bool is_3d(uint16_t c) { return c == a3d::kClass || c == b3d::kClass || c == cls::fermi_c::kClass; }
bool is_compute(uint16_t c) { return c == cp::kClass || c == cls::fermi_compute_b::kClass; }

// A block of `bytes` at `address` inside the 40-bit space, aligned to `align` (a power of two).
bool placed(uint64_t address, uint64_t bytes, uint64_t align) {
  return (address & (align - 1)) == 0 && address < kNvfGpuAddressLimit && bytes <= kNvfGpuAddressLimit - address;
}

struct Range {
  uint64_t start;
  uint64_t bytes;
};
bool overlap(const Range& a, const Range& b) { return a.start < b.start + b.bytes && b.start < a.start + a.bytes; }

uint32_t hi(uint64_t address) { return static_cast<uint32_t>(address >> 32); }
uint32_t lo(uint64_t address) { return static_cast<uint32_t>(address); }

// Collects the stream, counting past the end of `out` so that a second call can size the buffer.
class Writer {
 public:
  explicit Writer(ArrayView<NvFermiPushMethod> out) : out_(out) {}
  void put(uint8_t subchannel, uint32_t method, uint32_t value) {
    if (n_ < out_.size()) out_[n_] = NvFermiPushMethod{method, value, subchannel};
    ++n_;
  }
  void d3(uint32_t method, uint32_t value) { put(kNvfSubc3d, method, value); }
  uint64_t count() const { return n_; }
  bool fits() const { return n_ <= out_.size(); }

 private:
  ArrayView<NvFermiPushMethod> out_;
  uint64_t n_ = 0;
};

bool macros_ok(ArrayView<const NvFermiScreenMacro> macros) {
  uint64_t words = 0;
  bool seen[kNvfMmeMacros] = {};
  for (const NvFermiScreenMacro& m : macros) {
    if (m.code.empty() || m.index >= kNvfMmeMacros || seen[m.index]) [[unlikely]] return false;
    seen[m.index] = true;
    words += m.code.size();
    if (words > kNvfMmeCodeWords) [[unlikely]] return false;
  }
  return true;
}

bool config_ok(const NvFermiScreenConfig& c) {
  const bool classes = is_3d(c.class_3d) && is_compute(c.class_compute) && c.class_m2mf == cls::fermi_memory_to_memory_format_a::kClass &&
                       c.class_2d == twod::kClass && c.class_software != 0;
  if (!classes) [[unlikely]] return false;
  const bool local_size_ok = c.local_size != 0 && (c.local_size % kNvfTlsAlign) == 0 &&
                             c.local_size <= (uint64_t{a3d::kSetShaderLocalMemoryC_SizeUpper.mask()} << 32 | 0xffffffffu);
  if (!local_size_ok) [[unlikely]] return false;
  const bool places = placed(c.notify_address, 16, 16) && placed(c.code_address, kNvfCodeSegmentDefault, kNvfCodeSegmentAlign) &&
                      placed(c.runout_address, kNvfRunoutBufferBytes, kNvfConstantBufferAlign) &&
                      placed(c.local_address, c.local_size, kNvfTlsAlign) &&
                      placed(c.poly_cache_address, kNvfPolyCacheBytes, kNvfPolyCacheAlign) &&
                      placed(c.texture_pool_address, kNvfTexturePoolBytes, kNvfTexturePoolAlign);
  if (!places) [[unlikely]] return false;
  const Range blocks[] = {
      {c.notify_address, 16},           {c.code_address, kNvfCodeSegmentDefault}, {c.runout_address, kNvfRunoutBufferBytes},
      {c.local_address, c.local_size},  {c.poly_cache_address, kNvfPolyCacheBytes},
      {c.texture_pool_address, kNvfTexturePoolBytes},
  };
  for (uint32_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
    for (uint32_t j = i + 1; j < sizeof(blocks) / sizeof(blocks[0]); ++j) {
      if (overlap(blocks[i], blocks[j])) [[unlikely]] return false;
    }
  }
  return macros_ok(c.macros);
}

void build(const NvFermiScreenConfig& c, Writer& w) {
  // Step 1: the objects.
  w.put(kNvfSubc3d, a3d::kSetObject, a3d::kSetObject_ClassId.place(c.class_3d));
  w.put(kNvfSubcCompute, cp::kSetObject, cp::kSetObject_ClassId.place(c.class_compute));
  w.put(kNvfSubcM2mf, cls::fermi_memory_to_memory_format_a::kSetObject,
        cls::fermi_memory_to_memory_format_a::kSetObject_ClassId.place(c.class_m2mf));
  w.put(kNvfSubc2d, twod::kSetObject, twod::kSetObject_ClassId.place(c.class_2d));
  w.put(kNvfSubcSoftware, a3d::kSetObject, a3d::kSetObject_ClassId.place(c.class_software));

  // Step 2: 2D. Mesa's SINGLE_GPC = 0 is SET_NUM_PROCESSING_CLUSTERS (0x0260) = ALL (status file: the document's 0x0884 is
  // CORRAL_SIZE).
  w.put(kNvfSubc2d, twod::kSetNumProcessingClusters, twod::kSetNumProcessingClusters_V.place(twod::kSetNumProcessingClusters_V_ALL));
  w.put(kNvfSubc2d, twod::kSetOperation, twod::kSetOperation_V.place(twod::kSetOperation_V_SRCCOPY));
  w.put(kNvfSubc2d, twod::kSetClipEnable, twod::kSetClipEnable_V.place(twod::kSetClipEnable_V_FALSE));
  w.put(kNvfSubc2d, twod::kSetColorKeyEnable, twod::kSetColorKeyEnable_V.place(twod::kSetColorKeyEnable_V_FALSE));
  w.put(kNvfSubc2d, twod::kSetPixelsFromMemoryCorralSize, 0x3f);
  w.put(kNvfSubc2d, twod::kSetPixelsFromMemorySafeOverlap,
        twod::kSetPixelsFromMemorySafeOverlap_V.place(twod::kSetPixelsFromMemorySafeOverlap_V_TRUE));
  w.put(kNvfSubc2d, twod::kSetRenderEnableC, twod::kSetRenderEnableC_Mode.place(twod::kSetRenderEnableC_Mode_TRUE));
  w.put(kNvfSubc2d, twod::kSetNotifyA, twod::kSetNotifyA_AddressUpper.place(hi(c.notify_address)));
  w.put(kNvfSubc2d, twod::kSetNotifyB, lo(c.notify_address));

  // Step 3: 3D.
  const uint32_t comp = c.compression ? 1u : 0u;
  w.d3(a3d::kSetRenderEnableC, a3d::kSetRenderEnableC_Mode.place(a3d::kSetRenderEnableC_Mode_TRUE));
  w.d3(a3d::kSetSmTimeoutInterval, a3d::kSetSmTimeoutInterval_CounterBit.place(0x17));
  w.d3(a3d::kSetZCompression, a3d::kSetZCompression_Enable.place(comp));
  for (uint32_t i = 0; i < 8; ++i) {
    w.d3(cls::method_at(a3d::kSetColorCompression, a3d::kSetColorCompressionStride, i), a3d::kSetColorCompression_Enable.place(comp));
  }
  w.d3(a3d::kSetCtSelect, a3d::kSetCtSelect_TargetCount.place(1));
  w.d3(kMthdCsaaEnable, 0);
  w.d3(a3d::kSetAntiAliasEnable, a3d::kSetAntiAliasEnable_V.place(a3d::kSetAntiAliasEnable_V_FALSE));
  w.d3(a3d::kSetAntiAlias, a3d::kSetAntiAlias_Samples.place(a3d::kSetAntiAlias_Samples_MODE_1X1));
  w.d3(a3d::kSetAntiAliasAlphaControl, 0);
  w.d3(a3d::kSetAliasedLineWidthEnable, a3d::kSetAliasedLineWidthEnable_V.place(a3d::kSetAliasedLineWidthEnable_V_TRUE));
  w.d3(a3d::kSetDaPrimitiveRestartVertexArray,
       a3d::kSetDaPrimitiveRestartVertexArray_Enable.place(a3d::kSetDaPrimitiveRestartVertexArray_Enable_TRUE));
  w.d3(a3d::kSetBlendSeparateForAlpha, a3d::kSetBlendSeparateForAlpha_Enable.place(a3d::kSetBlendSeparateForAlpha_Enable_TRUE));
  w.d3(a3d::kSetSingleRopControl, a3d::kSetSingleRopControl_Enable.place(a3d::kSetSingleRopControl_Enable_FALSE));
  w.d3(a3d::kSetShadeMode, a3d::kSetShadeMode_V.place(a3d::kSetShadeMode_V_OGL_SMOOTH));
  w.d3(a3d::kSetCubemapInterFaceFiltering, 0);
  w.d3(a3d::kSetApiVisibleCallLimit, a3d::kSetApiVisibleCallLimit_V.place(a3d::kSetApiVisibleCallLimit_V_128));
  w.d3(a3d::kSetZcullStats, a3d::kSetZcullStats_Enable.place(a3d::kSetZcullStats_Enable_TRUE));
  if (c.class_3d != a3d::kClass) {
    w.d3(b3d::kSetL1Configuration, b3d::kSetL1Configuration_DirectlyAddressableMemory.place(
                                       b3d::kSetL1Configuration_DirectlyAddressableMemory_SIZE_48KB));
  }

  // Step 4.
  for (const Raw& r : kMagicBefore) w.d3(r.method, r.value);
  w.d3(a3d::kSetDaOutput, a3d::kSetDaOutput_VertexIdUsesArrayStart.place(a3d::kSetDaOutput_VertexIdUsesArrayStart_TRUE));
  for (const Raw& r : kMagicAfter) w.d3(r.method, r.value);

  // Step 5: the code segment on both classes that share it (11.9), the runout buffer, local memory.
  w.d3(a3d::kSetProgramRegionA, a3d::kSetProgramRegionA_AddressUpper.place(hi(c.code_address)));
  w.d3(a3d::kSetProgramRegionB, lo(c.code_address));
  w.put(kNvfSubcCompute, cp::kSetProgramRegionA, cp::kSetProgramRegionA_AddressUpper.place(hi(c.code_address)));
  w.put(kNvfSubcCompute, cp::kSetProgramRegionB, lo(c.code_address));
  w.d3(a3d::kSetConstantBufferSelectorA, a3d::kSetConstantBufferSelectorA_Size.place(kNvfRunoutBufferBytes));
  w.d3(a3d::kSetConstantBufferSelectorB, a3d::kSetConstantBufferSelectorB_AddressUpper.place(hi(c.runout_address)));
  w.d3(a3d::kSetConstantBufferSelectorC, lo(c.runout_address));
  w.d3(a3d::kLoadConstantBufferOffset, 0);
  for (uint32_t i = 0; i < 4; ++i) w.d3(a3d::kLoadConstantBuffer, kFloatZero);  // one data method, the offset advances by itself
  w.d3(a3d::kSetVertexStreamSubstituteA, a3d::kSetVertexStreamSubstituteA_AddressUpper.place(hi(c.runout_address)));
  w.d3(a3d::kSetVertexStreamSubstituteB, lo(c.runout_address));
  w.d3(a3d::kSetShaderLocalMemoryA, a3d::kSetShaderLocalMemoryA_AddressUpper.place(hi(c.local_address)));
  w.d3(a3d::kSetShaderLocalMemoryB, lo(c.local_address));
  w.d3(a3d::kSetShaderLocalMemoryC, a3d::kSetShaderLocalMemoryC_SizeUpper.place(hi(c.local_size)));
  w.d3(a3d::kSetShaderLocalMemoryD, lo(c.local_size));
  w.d3(a3d::kSetShaderLocalMemoryE, 0);  // WARP_TEMP_ALLOC
  w.d3(a3d::kSetShaderLocalMemoryWindow, kNvfLocalWindowBase);

  // Step 6: the poly cache, size code 3.
  w.d3(a3d::kSetVabMemoryAreaA, a3d::kSetVabMemoryAreaA_OffsetUpper.place(hi(c.poly_cache_address)));
  w.d3(a3d::kSetVabMemoryAreaB, lo(c.poly_cache_address));
  w.d3(a3d::kSetVabMemoryAreaC, a3d::kSetVabMemoryAreaC_Size.place(a3d::kSetVabMemoryAreaC_Size_BYTES_256K));

  // Step 7: the pools, then the cache invalidations of nvf_tex_pool_methods.
  NvFermiMethodWrite pool[8];
  uint32_t pool_count = 0;
  if (nvf_tex_pool_methods(c.texture_pool_address, kNvfTicPoolEntries, c.texture_pool_address + kNvfTscPoolOffset, kNvfTscPoolEntries,
                           ArrayView<NvFermiMethodWrite>(pool), &pool_count) == NvFermiStatus::Ok) {
    for (uint32_t i = 0; i < pool_count; ++i) w.d3(pool[i].method, pool[i].value);
  }

  // Step 8.
  w.d3(a3d::kSetWindowOrigin, 0);  // SCREEN_Y_CONTROL
  w.d3(a3d::kSetWindowOffsetX, 0);
  w.d3(a3d::kSetWindowOffsetY, 0);
  w.d3(a3d::kSetActiveZcullRegion, a3d::kSetActiveZcullRegion_Id.place(0x3f));
  w.d3(a3d::kSetWindowClipEnable, a3d::kSetWindowClipEnable_V.place(a3d::kSetWindowClipEnable_V_FALSE));
  w.d3(a3d::kSetClipIdTest, a3d::kSetClipIdTest_Enable.place(a3d::kSetClipIdTest_Enable_FALSE));
  w.d3(a3d::kSetViewportScaleOffset, a3d::kSetViewportScaleOffset_Enable.place(a3d::kSetViewportScaleOffset_Enable_TRUE));
  for (uint32_t i = 0; i < kNvfViewports; ++i) {
    w.d3(cls::method_at(a3d::kSetViewportClipMinZ, a3d::kSetViewportClipMinZStride, i), kFloatZero);
    w.d3(cls::method_at(a3d::kSetViewportClipMaxZ, a3d::kSetViewportClipMaxZStride, i), kFloatOne);
  }
  for (uint32_t i = 0; i < kNvfViewports; ++i) {
    w.d3(cls::method_at(a3d::kSetScissorEnable, a3d::kSetScissorEnableStride, i), a3d::kSetScissorEnable_V.place(a3d::kSetScissorEnable_V_TRUE));
    w.d3(cls::method_at(a3d::kSetScissorHorizontal, a3d::kSetScissorHorizontalStride, i),
         a3d::kSetScissorHorizontal_Xmin.place(0) | a3d::kSetScissorHorizontal_Xmax.place(kNvfScissorMax));
    w.d3(cls::method_at(a3d::kSetScissorVertical, a3d::kSetScissorVerticalStride, i),
         a3d::kSetScissorVertical_Ymin.place(0) | a3d::kSetScissorVertical_Ymax.place(kNvfScissorMax));
  }

  // Step 9: the macros, then the rest. MACRO_GP_SELECT = 0x40 and MACRO_TEP_SELECT = 0x30 are Mesa's macros 15 and 16 called with
  // the program type of a disabled stage; without Mesa's macros the stream writes those values to the pipeline slots directly
  // (SET_PIPELINE_SHADER(4) GEOMETRY and (3) TESSELLATION, both disabled), as it does for slots 2 and 0 (status file).
  uint32_t word = 0;
  for (const NvFermiScreenMacro& m : c.macros) {
    w.d3(kNvfMthdMmeCodePointer, word);
    for (uint32_t code : m.code) w.d3(kNvfMthdMmeCode, code);
    w.d3(kNvfMthdMmeStartPointer, m.index);
    w.d3(kNvfMthdMmeStart, word);
    word += static_cast<uint32_t>(m.code.size());
  }
  auto pipeline = [](uint32_t type) {
    return a3d::kSetPipelineShader_Enable.place(a3d::kSetPipelineShader_Enable_FALSE) | a3d::kSetPipelineShader_Type.place(type);
  };
  w.d3(a3d::kSetRasterEnable, a3d::kSetRasterEnable_V.place(a3d::kSetRasterEnable_V_TRUE));
  w.d3(a3d::kSetCtMrtEnable, a3d::kSetCtMrtEnable_V.place(a3d::kSetCtMrtEnable_V_TRUE));
  w.d3(cls::method_at(a3d::kSetPipelineShader, a3d::kSetPipelineShaderStride, 4), pipeline(a3d::kSetPipelineShader_Type_GEOMETRY));
  w.d3(a3d::kSetRtLayer, 0);
  w.d3(cls::method_at(a3d::kSetPipelineShader, a3d::kSetPipelineShaderStride, 3), pipeline(a3d::kSetPipelineShader_Type_TESSELLATION));
  w.d3(a3d::kSetPatch, a3d::kSetPatch_Size.place(3));
  w.d3(cls::method_at(a3d::kSetPipelineShader, a3d::kSetPipelineShaderStride, 2),
       pipeline(a3d::kSetPipelineShader_Type_TESSELLATION_INIT));
  w.d3(cls::method_at(a3d::kSetPipelineShader, a3d::kSetPipelineShaderStride, 0),
       pipeline(a3d::kSetPipelineShader_Type_VERTEX_CULL_BEFORE_FETCH));
  w.d3(a3d::kSetPointSpriteSelect, 0);
  w.d3(a3d::kSetPointCenterMode, a3d::kSetPointCenterMode_V.place(a3d::kSetPointCenterMode_V_OGL));
  w.d3(a3d::kSetEdgeFlag, a3d::kSetEdgeFlag_V.place(a3d::kSetEdgeFlag_V_TRUE));
  w.d3(a3d::kSetSamplerBinding, a3d::kSetSamplerBinding_V.place(a3d::kSetSamplerBinding_V_INDEPENDENTLY));
}

}  // namespace

NvFermiStatus nvf_local_memory_size(uint32_t lpos, uint32_t lneg, uint32_t cstack, uint32_t sm_count, uint64_t* size) {
  const uint64_t per_warp = (uint64_t{lpos} + lneg) * 32u + cstack;
  if (per_warp >= kNvfTlsPerWarpLimit || sm_count == 0 || sm_count > kNvfMaxTpcs) [[unlikely]] return NvFermiStatus::BadArgument;
  uint64_t bytes = per_warp * kNvfTlsWarpsPerSm;
  bytes = (bytes + kNvfTlsSmAlign - 1) & ~(kNvfTlsSmAlign - 1);
  bytes *= sm_count;
  bytes = (bytes + kNvfTlsAlign - 1) & ~(kNvfTlsAlign - 1);
  *size = bytes;  // below 16 * 48 MiB: always inside the 38-bit SIZE field
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_screen_classes(const NvFermiChip& chip, NvFermiScreenConfig* config) {
  const NvFermiClasses& c = chip.classes;
  if (c.three_d_count == 0 || c.three_d_count > 3 || c.compute_count == 0 || c.compute_count > 2) [[unlikely]] {
    return NvFermiStatus::Unsupported;
  }
  uint16_t best_3d = 0;
  for (uint8_t i = 0; i < c.three_d_count; ++i) best_3d = c.three_d[i] > best_3d ? c.three_d[i] : best_3d;
  uint16_t best_compute = 0;
  for (uint8_t i = 0; i < c.compute_count; ++i) best_compute = c.compute[i] > best_compute ? c.compute[i] : best_compute;
  if (!is_3d(best_3d) || !is_compute(best_compute)) [[unlikely]] return NvFermiStatus::Unsupported;
  config->class_3d = best_3d;
  config->class_compute = best_compute;
  config->class_2d = c.twod;
  config->class_m2mf = c.m2mf;
  return NvFermiStatus::Ok;
}

uint32_t nvf_screen_setup_count(const NvFermiScreenConfig& config) {
  if (!config_ok(config)) [[unlikely]] return 0;
  Writer w{ArrayView<NvFermiPushMethod>()};
  build(config, w);
  return static_cast<uint32_t>(w.count());
}

NvFermiStatus nvf_screen_setup_methods(const NvFermiScreenConfig& config, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (!config_ok(config)) [[unlikely]] return NvFermiStatus::BadArgument;
  Writer w{out};
  build(config, w);
  if (!w.fits()) [[unlikely]] return NvFermiStatus::NoSpace;
  *count = static_cast<uint32_t>(w.count());
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiCodeHeap::init(uint64_t segment_bytes) {
  const bool ok = (segment_bytes % kNvfProgramAlign) == 0 && segment_bytes > kNvfCodePrefetchPad && segment_bytes < (uint64_t{1} << 32);
  if (!ok) [[unlikely]] return NvFermiStatus::BadArgument;
  usable_ = static_cast<uint32_t>(segment_bytes - kNvfCodePrefetchPad);
  count_ = 0;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiCodeHeap::allocate(uint32_t bytes, uint32_t* offset) {
  if (bytes == 0 || usable_ == 0 || bytes > usable_) [[unlikely]] return NvFermiStatus::BadArgument;
  if (count_ >= kNvfCodeHeapPrograms) [[unlikely]] return NvFermiStatus::NoSpace;
  const uint32_t size = (bytes + kNvfProgramAlign - 1) & ~(kNvfProgramAlign - 1);
  // First fit: the gap before each placed block, then the tail. Starts stay 0x40-aligned since every size is.
  uint32_t start = 0;
  uint32_t at = 0;
  for (; at < count_; ++at) {
    if (blocks_[at].offset - start >= size) break;
    start = blocks_[at].offset + blocks_[at].bytes;
  }
  if (at == count_ && usable_ - start < size) return NvFermiStatus::NoSpace;  // a full segment is a normal outcome
  for (uint32_t i = count_; i > at; --i) blocks_[i] = blocks_[i - 1];
  blocks_[at] = Block{start, size};
  ++count_;
  *offset = start;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiCodeHeap::release(uint32_t offset) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (blocks_[i].offset != offset) continue;
    for (uint32_t j = i + 1; j < count_; ++j) blocks_[j - 1] = blocks_[j];
    --count_;
    return NvFermiStatus::Ok;
  }
  return NvFermiStatus::BadArgument;
}

uint32_t NvFermiCodeHeap::free_bytes() const {
  uint32_t used = 0;
  for (uint32_t i = 0; i < count_; ++i) used += blocks_[i].bytes;
  return usable_ - used;
}

}  // namespace hardware::nv_fermi
