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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermi3dState.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"

namespace hardware::nv_fermi {

using S = NvFermiStatus;
namespace m = cls::fermi_a;

namespace {

constexpr uint32_t hi(uint64_t address) { return static_cast<uint32_t>(address >> 32); }
constexpr uint32_t lo(uint64_t address) { return static_cast<uint32_t>(address); }

// A block of `bytes` (at least 1) at `address` inside the 40-bit space, aligned to `align` (a power of two).
bool placed(uint64_t address, uint64_t bytes, uint64_t align) {
  return (address & (align - 1)) == 0 && address < kNvfGpuAddressLimit && bytes <= kNvfGpuAddressLimit - address;
}

// Collects a stream on the 3D subchannel, counting past the end of `out`.
class Writer {
 public:
  explicit Writer(ArrayView<NvFermiPushMethod> out) : out_(out) {}
  void put(uint32_t method, uint32_t value) {
    if (n_ < out_.size()) out_[n_] = NvFermiPushMethod{method, value, kNvfSubc3d};
    ++n_;
  }
  // NoSpace when the stream did not fit; otherwise `count` set.
  [[nodiscard]] S finish(uint32_t* count) const {
    if (n_ > out_.size()) [[unlikely]] return S::NoSpace;
    *count = static_cast<uint32_t>(n_);
    return S::Ok;
  }
  uint32_t count() const { return n_ > UINT32_MAX ? 0 : static_cast<uint32_t>(n_); }

 private:
  ArrayView<NvFermiPushMethod> out_;
  uint64_t n_ = 0;
};

static_assert(kNvf3dFenceOperation ==
                  (m::kSetReportSemaphoreD_Operation.place(m::kSetReportSemaphoreD_Operation_RELEASE) |
                   m::kSetReportSemaphoreD_Release.place(m::kSetReportSemaphoreD_Release_AFTER_ALL_PRECEEDING_WRITES_COMPLETE) |
                   m::kSetReportSemaphoreD_PipelineLocation.place(m::kSetReportSemaphoreD_PipelineLocation_ALL) |
                   m::kSetReportSemaphoreD_StructureSize.place(m::kSetReportSemaphoreD_StructureSize_ONE_WORD)),
              "the fence operation of NvFermi3dState.hpp is RELEASE, after all writes, ALL, one word");

constexpr uint32_t at(uint32_t base, uint32_t stride, uint32_t index) { return cls::method_at(base, stride, index); }

// OGL values (NVC0Fermi.Methods3D.md SET_BLEND_COLOR_OP / SET_BLEND_COLOR_SOURCE_COEFF, SET_DEPTH_FUNC, OGL_SET_CULL_FACE).
constexpr uint32_t kBlendOps[kNvfBlendOps] = {
    m::kSetBlendColorOp_V_OGL_FUNC_ADD, m::kSetBlendColorOp_V_OGL_FUNC_SUBTRACT, m::kSetBlendColorOp_V_OGL_FUNC_REVERSE_SUBTRACT,
    m::kSetBlendColorOp_V_OGL_MIN, m::kSetBlendColorOp_V_OGL_MAX,
};
constexpr uint32_t kBlendFactors[kNvfBlendFactors] = {
    m::kSetBlendColorSourceCoeff_V_OGL_ZERO, m::kSetBlendColorSourceCoeff_V_OGL_ONE,
    m::kSetBlendColorSourceCoeff_V_OGL_SRC_COLOR, m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_SRC_COLOR,
    m::kSetBlendColorSourceCoeff_V_OGL_SRC_ALPHA, m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_SRC_ALPHA,
    m::kSetBlendColorSourceCoeff_V_OGL_DST_ALPHA, m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_DST_ALPHA,
    m::kSetBlendColorSourceCoeff_V_OGL_DST_COLOR, m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_DST_COLOR,
    m::kSetBlendColorSourceCoeff_V_OGL_SRC_ALPHA_SATURATE, m::kSetBlendColorSourceCoeff_V_OGL_CONSTANT_COLOR,
    m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_CONSTANT_COLOR, m::kSetBlendColorSourceCoeff_V_OGL_CONSTANT_ALPHA,
    m::kSetBlendColorSourceCoeff_V_OGL_ONE_MINUS_CONSTANT_ALPHA, m::kSetBlendColorSourceCoeff_V_OGL_SRC1COLOR,
    m::kSetBlendColorSourceCoeff_V_OGL_INVSRC1COLOR, m::kSetBlendColorSourceCoeff_V_OGL_SRC1ALPHA,
    m::kSetBlendColorSourceCoeff_V_OGL_INVSRC1ALPHA,
};
constexpr uint32_t kCompares[8] = {
    m::kSetDepthFunc_V_OGL_NEVER,   m::kSetDepthFunc_V_OGL_LESS,     m::kSetDepthFunc_V_OGL_EQUAL,  m::kSetDepthFunc_V_OGL_LEQUAL,
    m::kSetDepthFunc_V_OGL_GREATER, m::kSetDepthFunc_V_OGL_NOTEQUAL, m::kSetDepthFunc_V_OGL_GEQUAL, m::kSetDepthFunc_V_OGL_ALWAYS,
};
constexpr uint32_t kCullFaces[3] = {m::kOglSetCullFace_V_FRONT, m::kOglSetCullFace_V_BACK, m::kOglSetCullFace_V_FRONT_AND_BACK};

// COMPONENT_BIT_WIDTHS and NUMERICAL_TYPE named values of SET_VERTEX_ATTRIBUTE_A.
constexpr uint32_t kWidths[] = {
    m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32_A32, m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32,
    m::kSetVertexAttributeA_ComponentBitWidths_R16_G16_B16_A16, m::kSetVertexAttributeA_ComponentBitWidths_R32_G32,
    m::kSetVertexAttributeA_ComponentBitWidths_R16_G16_B16,     m::kSetVertexAttributeA_ComponentBitWidths_A8B8G8R8,
    m::kSetVertexAttributeA_ComponentBitWidths_R8_G8_B8_A8,     m::kSetVertexAttributeA_ComponentBitWidths_X8B8G8R8,
    m::kSetVertexAttributeA_ComponentBitWidths_A2B10G10R10,     m::kSetVertexAttributeA_ComponentBitWidths_B10G11R11,
    m::kSetVertexAttributeA_ComponentBitWidths_R16_G16,         m::kSetVertexAttributeA_ComponentBitWidths_R32,
    m::kSetVertexAttributeA_ComponentBitWidths_R8_G8_B8,        m::kSetVertexAttributeA_ComponentBitWidths_G8R8,
    m::kSetVertexAttributeA_ComponentBitWidths_R8_G8,           m::kSetVertexAttributeA_ComponentBitWidths_R16,
    m::kSetVertexAttributeA_ComponentBitWidths_R8,              m::kSetVertexAttributeA_ComponentBitWidths_A8,
};
bool width_named(uint32_t w) {
  bool found = false;
  for (const uint32_t v : kWidths) found |= v == w;
  return found;
}
bool type_named(uint32_t t) {
  return uint32_t(t - m::kSetVertexAttributeA_NumericalType_NUM_SNORM) <=
         m::kSetVertexAttributeA_NumericalType_NUM_FLOAT - m::kSetVertexAttributeA_NumericalType_NUM_SNORM;
}

// The named SET_COLOR_TARGET_FORMAT values (DISABLED excluded) and SET_ZT_FORMAT values.
constexpr uint32_t kColorFormats[] = {
    m::kSetColorTargetFormat_V_RF32_GF32_BF32_AF32, m::kSetColorTargetFormat_V_RS32_GS32_BS32_AS32,
    m::kSetColorTargetFormat_V_RU32_GU32_BU32_AU32, m::kSetColorTargetFormat_V_RF32_GF32_BF32_X32,
    m::kSetColorTargetFormat_V_RS32_GS32_BS32_X32,  m::kSetColorTargetFormat_V_RU32_GU32_BU32_X32,
    m::kSetColorTargetFormat_V_R16_G16_B16_A16,     m::kSetColorTargetFormat_V_RN16_GN16_BN16_AN16,
    m::kSetColorTargetFormat_V_RS16_GS16_BS16_AS16, m::kSetColorTargetFormat_V_RU16_GU16_BU16_AU16,
    m::kSetColorTargetFormat_V_RF16_GF16_BF16_AF16, m::kSetColorTargetFormat_V_RF32_GF32,
    m::kSetColorTargetFormat_V_RS32_GS32,           m::kSetColorTargetFormat_V_RU32_GU32,
    m::kSetColorTargetFormat_V_RF16_GF16_BF16_X16,  m::kSetColorTargetFormat_V_A8R8G8B8,
    m::kSetColorTargetFormat_V_A8RL8GL8BL8,         m::kSetColorTargetFormat_V_A2B10G10R10,
    m::kSetColorTargetFormat_V_AU2BU10GU10RU10,     m::kSetColorTargetFormat_V_A8B8G8R8,
    m::kSetColorTargetFormat_V_A8BL8GL8RL8,         m::kSetColorTargetFormat_V_AN8BN8GN8RN8,
    m::kSetColorTargetFormat_V_AS8BS8GS8RS8,        m::kSetColorTargetFormat_V_AU8BU8GU8RU8,
    m::kSetColorTargetFormat_V_R16_G16,             m::kSetColorTargetFormat_V_RN16_GN16,
    m::kSetColorTargetFormat_V_RS16_GS16,           m::kSetColorTargetFormat_V_RU16_GU16,
    m::kSetColorTargetFormat_V_RF16_GF16,           m::kSetColorTargetFormat_V_A2R10G10B10,
    m::kSetColorTargetFormat_V_BF10GF11RF11,        m::kSetColorTargetFormat_V_RS32,
    m::kSetColorTargetFormat_V_RU32,                m::kSetColorTargetFormat_V_RF32,
    m::kSetColorTargetFormat_V_X8R8G8B8,            m::kSetColorTargetFormat_V_X8RL8GL8BL8,
    m::kSetColorTargetFormat_V_R5G6B5,              m::kSetColorTargetFormat_V_A1R5G5B5,
    m::kSetColorTargetFormat_V_G8R8,                m::kSetColorTargetFormat_V_GN8RN8,
    m::kSetColorTargetFormat_V_GS8RS8,              m::kSetColorTargetFormat_V_GU8RU8,
    m::kSetColorTargetFormat_V_R16,                 m::kSetColorTargetFormat_V_RN16,
    m::kSetColorTargetFormat_V_RS16,                m::kSetColorTargetFormat_V_RU16,
    m::kSetColorTargetFormat_V_RF16,
};
constexpr uint32_t kDepthFormats[] = {
    m::kSetZtFormat_V_Z16,    m::kSetZtFormat_V_Z24S8,        m::kSetZtFormat_V_X8Z24,          m::kSetZtFormat_V_S8Z24,
    m::kSetZtFormat_V_V8Z24,  m::kSetZtFormat_V_ZF32,         m::kSetZtFormat_V_ZF32_X24S8,     m::kSetZtFormat_V_X8Z24_X16V8S8,
    m::kSetZtFormat_V_ZF32_X16V8X8, m::kSetZtFormat_V_ZF32_X16V8S8,
};
template <uint64_t N>
bool named(const uint32_t (&values)[N], uint32_t v) {
  bool found = false;
  for (const uint32_t x : values) found |= x == v;
  return found;
}

constexpr uint32_t kMaxBlockHeightLog2 = m::kSetColorTargetMemory_BlockHeight_THIRTYTWO_GOBS;

bool color_ok(const NvFermi3dColorTarget& t) {
  // WIDTH is pixels for a block-linear target (within the clip range) and the pitch in bytes for a pitch one (the 28-bit field).
  const uint32_t width_limit = t.pitch ? m::kSetColorTargetWidth_V.mask() : kNvf3dMaxDimension;
  const bool size_ok = (t.width - 1u < width_limit) & (t.height - 1u < kNvf3dMaxDimension);
  const uint64_t align = t.pitch ? 1 : kNvf3dGobBytes;
  // A pitch target holds `height` rows of `width` bytes; a block-linear one is checked by its first GOB only (the caller sized it).
  const uint64_t bytes = t.pitch ? uint64_t{t.width} * t.height : kNvf3dGobBytes;
  return size_ok && t.block_height_log2 <= kMaxBlockHeightLog2 && named(kColorFormats, t.format) && placed(t.address, bytes, align);
}
bool depth_ok(const NvFermi3dDepthTarget& t) {
  const bool size_ok = (t.width - 1u < kNvf3dMaxDimension) & (t.height - 1u < kNvf3dMaxDimension);
  return size_ok && t.block_height_log2 <= kMaxBlockHeightLog2 && named(kDepthFormats, t.format) && placed(t.address, kNvf3dGobBytes, kNvf3dGobBytes);
}
bool framebuffer_ok(const NvFermi3dFramebuffer& fb) {
  if (fb.color_count > kNvf3dColorTargets) [[unlikely]] return false;
  if ((fb.clip_width - 1u >= kNvf3dMaxDimension) | (fb.clip_height - 1u >= kNvf3dMaxDimension)) [[unlikely]] return false;
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    if (!color_ok(fb.color[i])) [[unlikely]] return false;
  }
  return !fb.depth_enable || depth_ok(fb.depth);
}

void write_framebuffer(Writer& w, const NvFermi3dFramebuffer& fb) {
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    const NvFermi3dColorTarget& t = fb.color[i];
    const uint32_t memory =
        m::kSetColorTargetMemory_BlockWidth.place(m::kSetColorTargetMemory_BlockWidth_ONE_GOB) |
        m::kSetColorTargetMemory_BlockHeight.place(t.pitch ? 0u : t.block_height_log2) |
        m::kSetColorTargetMemory_BlockDepth.place(m::kSetColorTargetMemory_BlockDepth_ONE_GOB) |
        m::kSetColorTargetMemory_Layout.place(t.pitch ? m::kSetColorTargetMemory_Layout_PITCH : m::kSetColorTargetMemory_Layout_BLOCKLINEAR) |
        m::kSetColorTargetMemory_ThirdDimensionControl.place(
            m::kSetColorTargetMemory_ThirdDimensionControl_THIRD_DIMENSION_DEFINES_ARRAY_SIZE);
    w.put(at(m::kSetColorTargetA, m::kSetColorTargetAStride, i), m::kSetColorTargetA_OffsetUpper.place(hi(t.address)));
    w.put(at(m::kSetColorTargetB, m::kSetColorTargetBStride, i), lo(t.address));
    w.put(at(m::kSetColorTargetWidth, m::kSetColorTargetWidthStride, i), t.width);
    w.put(at(m::kSetColorTargetHeight, m::kSetColorTargetHeightStride, i), t.height);
    w.put(at(m::kSetColorTargetFormat, m::kSetColorTargetFormatStride, i), t.format);
    w.put(at(m::kSetColorTargetMemory, m::kSetColorTargetMemoryStride, i), memory);
    w.put(at(m::kSetColorTargetThirdDimension, m::kSetColorTargetThirdDimensionStride, i), 1);   // one layer
    w.put(at(m::kSetColorTargetArrayPitch, m::kSetColorTargetArrayPitchStride, i), 0);
    w.put(at(m::kSetColorTargetLayer, m::kSetColorTargetLayerStride, i), 0);
  }
  // SET_CT_SELECT: the count and target i drawn by output i.
  uint32_t select = m::kSetCtSelect_TargetCount.place(fb.color_count);
  for (uint32_t i = 0; i < kNvf3dColorTargets; ++i) {
    const driver::RegisterField field{static_cast<uint8_t>(m::kSetCtSelect_Target0.shift + 3 * i), 3};
    select |= field.place(i < fb.color_count ? i : 0u);
  }
  w.put(m::kSetCtSelect, select);
  if (fb.depth_enable) {
    const NvFermi3dDepthTarget& d = fb.depth;
    w.put(m::kSetZtA, m::kSetZtA_OffsetUpper.place(hi(d.address)));
    w.put(m::kSetZtB, lo(d.address));
    w.put(m::kSetZtFormat, m::kSetZtFormat_V.place(d.format));
    w.put(m::kSetZtBlockSize, m::kSetZtBlockSize_Width.place(m::kSetZtBlockSize_Width_ONE_GOB) |
                                  m::kSetZtBlockSize_Height.place(d.block_height_log2) |
                                  m::kSetZtBlockSize_Depth.place(m::kSetZtBlockSize_Depth_ONE_GOB));
    w.put(m::kSetZtArrayPitch, 0);
    w.put(m::kSetZtSizeA, m::kSetZtSizeA_Width.place(d.width));
    w.put(m::kSetZtSizeB, m::kSetZtSizeB_Height.place(d.height));
    w.put(m::kSetZtSizeC, m::kSetZtSizeC_ThirdDimension.place(1) | m::kSetZtSizeC_Control.place(m::kSetZtSizeC_Control_ARRAY_SIZE_IS_ONE));
  }
  w.put(m::kSetZtSelect, m::kSetZtSelect_TargetCount.place(fb.depth_enable ? 1u : 0u));
  w.put(m::kSetSurfaceClipHorizontal, m::kSetSurfaceClipHorizontal_X.place(0) | m::kSetSurfaceClipHorizontal_Width.place(fb.clip_width));
  w.put(m::kSetSurfaceClipVertical, m::kSetSurfaceClipVertical_Y.place(0) | m::kSetSurfaceClipVertical_Height.place(fb.clip_height));
}

bool buffer_ok(uint64_t address, uint32_t bytes) {
  return bytes != 0 && bytes <= kNvf3dConstantBufferMaxBytes && bytes % kNvf3dConstantBufferAlign == 0 &&
         placed(address, bytes, kNvf3dConstantBufferAlign);
}
void select_buffer(Writer& w, uint64_t address, uint32_t bytes) {
  w.put(m::kSetConstantBufferSelectorA, m::kSetConstantBufferSelectorA_Size.place(bytes));
  w.put(m::kSetConstantBufferSelectorB, m::kSetConstantBufferSelectorB_AddressUpper.place(hi(address)));
  w.put(m::kSetConstantBufferSelectorC, lo(address));
}

bool instances_ok(uint32_t instances) { return instances - 1u < kNvf3dMaxInstances; }
bool topology_ok(NvFermiTopology t) { return static_cast<uint32_t>(t) <= static_cast<uint32_t>(NvFermiTopology::TriangleFan); }

uint32_t begin_value(NvFermiTopology t, uint32_t instance) {
  return m::kBegin_Op.place(static_cast<uint32_t>(t)) |
         m::kBegin_InstanceId.place(instance == 0 ? m::kBegin_InstanceId_FIRST : m::kBegin_InstanceId_SUBSEQUENT);
}

bool draw_ok(const NvFermi3dDraw& d) {
  return topology_ok(d.topology) && instances_ok(d.instances) && d.count != 0 && d.first <= UINT32_MAX - d.count &&
         d.first_instance <= UINT32_MAX - d.instances;
}
void write_draw(Writer& w, const NvFermi3dDraw& d) {
  w.put(m::kSetGlobalBaseInstanceIndex, d.first_instance);
  for (uint32_t i = 0; i < d.instances; ++i) {
    w.put(m::kBegin, begin_value(d.topology, i));
    w.put(m::kSetVertexArrayStart, d.first);
    w.put(m::kDrawVertexArray, d.count);
    w.put(m::kEnd, 0);
  }
}

bool indexed_ok(const NvFermi3dIndexedDraw& d) {
  if (!topology_ok(d.topology) || !instances_ok(d.instances) || d.count == 0 || static_cast<uint32_t>(d.size) > 2) [[unlikely]] {
    return false;
  }
  if (d.first_instance > UINT32_MAX - d.instances) [[unlikely]] return false;
  const uint64_t unit = uint64_t{1} << static_cast<uint32_t>(d.size);
  if ((d.address & (unit - 1)) != 0 || d.limit < d.address || d.limit >= kNvfGpuAddressLimit) [[unlikely]] return false;
  // The indices [first, first + count) inside [address, limit].
  const uint64_t span = d.limit - d.address + 1;
  const uint64_t end = (uint64_t{d.first} + d.count) * unit;
  return end <= span;
}
void write_indexed(Writer& w, const NvFermi3dIndexedDraw& d) {
  w.put(m::kSetIndexBufferA, m::kSetIndexBufferA_AddressUpper.place(hi(d.address)));
  w.put(m::kSetIndexBufferB, lo(d.address));
  w.put(m::kSetIndexBufferC, m::kSetIndexBufferC_LimitAddressUpper.place(hi(d.limit)));
  w.put(m::kSetIndexBufferD, lo(d.limit));
  w.put(m::kSetIndexBufferE, m::kSetIndexBufferE_IndexSize.place(static_cast<uint32_t>(d.size)));
  w.put(m::kSetGlobalBaseVertexIndex, static_cast<uint32_t>(d.vertex_offset));
  w.put(m::kSetGlobalBaseInstanceIndex, d.first_instance);
  for (uint32_t i = 0; i < d.instances; ++i) {
    w.put(m::kBegin, begin_value(d.topology, i));
    w.put(m::kSetIndexBufferF, d.first);
    w.put(m::kDrawIndexBuffer, d.count);
    w.put(m::kEnd, 0);
  }
}

}  // namespace

uint32_t nvf_blend_op_value(NvFermiBlendOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return i < kNvfBlendOps ? kBlendOps[i] : 0;
}
uint32_t nvf_blend_factor_value(NvFermiBlendFactor factor) {
  const uint32_t i = static_cast<uint32_t>(factor);
  return i < kNvfBlendFactors ? kBlendFactors[i] : 0;
}

NvFermiStatus nvf_3d_framebuffer_methods(const NvFermi3dFramebuffer& fb, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !framebuffer_ok(fb)) [[unlikely]] return S::BadArgument;
  Writer w(out);
  write_framebuffer(w, fb);
  return w.finish(count);
}

uint32_t nvf_3d_framebuffer_count(const NvFermi3dFramebuffer& fb) {
  if (!framebuffer_ok(fb)) [[unlikely]] return 0;
  Writer w{ArrayView<NvFermiPushMethod>()};
  write_framebuffer(w, fb);
  return w.count();
}

NvFermiStatus nvf_3d_viewport_methods(uint32_t index, const NvFermi3dViewport& v, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  const bool fits = (v.x < kNvf3dMaxDimension) & (v.y < kNvf3dMaxDimension) & (v.width <= kNvf3dMaxDimension - v.x) &
                    (v.height <= kNvf3dMaxDimension - v.y);
  if (count == nullptr || index >= kNvfViewports || !fits) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(at(m::kSetViewportScaleX, m::kSetViewportScaleXStride, index), v.scale[0]);
  w.put(at(m::kSetViewportScaleY, m::kSetViewportScaleYStride, index), v.scale[1]);
  w.put(at(m::kSetViewportScaleZ, m::kSetViewportScaleZStride, index), v.scale[2]);
  w.put(at(m::kSetViewportOffsetX, m::kSetViewportOffsetXStride, index), v.offset[0]);
  w.put(at(m::kSetViewportOffsetY, m::kSetViewportOffsetYStride, index), v.offset[1]);
  w.put(at(m::kSetViewportOffsetZ, m::kSetViewportOffsetZStride, index), v.offset[2]);
  w.put(at(m::kSetViewportClipHorizontal, m::kSetViewportClipHorizontalStride, index),
        m::kSetViewportClipHorizontal_X0.place(v.x) | m::kSetViewportClipHorizontal_Width.place(v.width));
  w.put(at(m::kSetViewportClipVertical, m::kSetViewportClipVerticalStride, index),
        m::kSetViewportClipVertical_Y0.place(v.y) | m::kSetViewportClipVertical_Height.place(v.height));
  w.put(at(m::kSetViewportClipMinZ, m::kSetViewportClipMinZStride, index), v.min_z);
  w.put(at(m::kSetViewportClipMaxZ, m::kSetViewportClipMaxZStride, index), v.max_z);
  return w.finish(count);
}

NvFermiStatus nvf_3d_scissor_methods(uint32_t index, bool enable, uint32_t xmin, uint32_t xmax, uint32_t ymin, uint32_t ymax,
                                     ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  const bool fits = (xmin <= xmax) & (ymin <= ymax) & (xmax <= kNvf3dMaxDimension) & (ymax <= kNvf3dMaxDimension);
  if (count == nullptr || index >= kNvfViewports || !fits) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(at(m::kSetScissorEnable, m::kSetScissorEnableStride, index), m::kSetScissorEnable_V.place(enable ? 1u : 0u));
  w.put(at(m::kSetScissorHorizontal, m::kSetScissorHorizontalStride, index),
        m::kSetScissorHorizontal_Xmin.place(xmin) | m::kSetScissorHorizontal_Xmax.place(xmax));
  w.put(at(m::kSetScissorVertical, m::kSetScissorVerticalStride, index),
        m::kSetScissorVertical_Ymin.place(ymin) | m::kSetScissorVertical_Ymax.place(ymax));
  return w.finish(count);
}

NvFermiStatus nvf_3d_clear_methods(const NvFermi3dClear& c, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || c.color_mask > 0xf || c.target >= kNvf3dColorTargets || (c.color_mask == 0 && !c.depth)) [[unlikely]] {
    return S::BadArgument;
  }
  Writer w(out);
  if (c.color_mask != 0) {
    for (uint32_t i = 0; i < 4; ++i) w.put(at(m::kSetColorClearValue, m::kSetColorClearValueStride, i), c.color[i]);
  }
  if (c.depth) w.put(m::kSetZClearValue, c.depth_value);
  w.put(m::kClearSurface, m::kClearSurface_ZEnable.place(c.depth ? 1u : 0u) | m::kClearSurface_REnable.place(c.color_mask & 1u) |
                              m::kClearSurface_GEnable.place((c.color_mask >> 1) & 1u) |
                              m::kClearSurface_BEnable.place((c.color_mask >> 2) & 1u) |
                              m::kClearSurface_AEnable.place((c.color_mask >> 3) & 1u) | m::kClearSurface_MrtSelect.place(c.target));
  return w.finish(count);
}

NvFermiStatus nvf_3d_constant_buffer_methods(uint32_t group, uint32_t slot, uint64_t address, uint32_t bytes,
                                             ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || group >= kNvfTexBindGroups || slot >= kNvf3dConstantSlots) [[unlikely]] return S::BadArgument;
  const bool unbind = bytes == 0 && address == 0;
  if (!unbind && !buffer_ok(address, bytes)) [[unlikely]] return S::BadArgument;
  Writer w(out);
  if (!unbind) select_buffer(w, address, bytes);
  w.put(at(m::kBindGroupConstantBuffer, m::kBindGroupConstantBufferStride, group),
        m::kBindGroupConstantBuffer_Valid.place(unbind ? m::kBindGroupConstantBuffer_Valid_FALSE : m::kBindGroupConstantBuffer_Valid_TRUE) |
            m::kBindGroupConstantBuffer_ShaderSlot.place(slot));
  return w.finish(count);
}

NvFermiStatus nvf_3d_constant_load_methods(uint64_t address, uint32_t bytes, uint32_t offset, ArrayView<const uint32_t> words,
                                           ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !buffer_ok(address, bytes) || offset % 4 != 0 || words.empty() || offset >= bytes ||
      words.size() > (bytes - offset) / 4) [[unlikely]] {
    return S::BadArgument;
  }
  Writer w(out);
  select_buffer(w, address, bytes);
  w.put(m::kLoadConstantBufferOffset, m::kLoadConstantBufferOffset_V.place(offset));
  for (const uint32_t word : words) w.put(m::kLoadConstantBuffer, word);
  return w.finish(count);
}

NvFermiStatus nvf_3d_vertex_stream_methods(const NvFermi3dVertexStream& s, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || s.index >= kNvf3dVertexStreams || s.stride > m::kSetVertexStreamAFormat_Stride.mask()) [[unlikely]] {
    return S::BadArgument;
  }
  if (s.enable && (s.limit < s.address || s.limit >= kNvfGpuAddressLimit)) [[unlikely]] return S::BadArgument;
  if (!s.instanced && s.divisor != 0) [[unlikely]] return S::BadArgument;
  Writer w(out);
  const uint32_t j = s.index;
  w.put(at(m::kSetVertexStreamAFormat, m::kSetVertexStreamAFormatStride, j),
        m::kSetVertexStreamAFormat_Stride.place(s.stride) | m::kSetVertexStreamAFormat_Enable.place(s.enable ? 1u : 0u));
  if (s.enable) {
    w.put(at(m::kSetVertexStreamALocationA, m::kSetVertexStreamALocationAStride, j), m::kSetVertexStreamALocationA_OffsetUpper.place(hi(s.address)));
    w.put(at(m::kSetVertexStreamALocationB, m::kSetVertexStreamALocationBStride, j), lo(s.address));
    w.put(at(m::kSetVertexStreamAFrequency, m::kSetVertexStreamAFrequencyStride, j), s.divisor);
    w.put(at(m::kSetVertexStreamLimitAA, m::kSetVertexStreamLimitAAStride, j), m::kSetVertexStreamLimitAA_Upper.place(hi(s.limit)));
    w.put(at(m::kSetVertexStreamLimitAB, m::kSetVertexStreamLimitABStride, j), lo(s.limit));
  }
  w.put(at(m::kSetVertexStreamInstanceA, m::kSetVertexStreamInstanceAStride, j),
        m::kSetVertexStreamInstanceA_IsInstanced.place(s.instanced ? 1u : 0u));
  return w.finish(count);
}

NvFermiStatus nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute> attributes, ArrayView<NvFermiPushMethod> out,
                                              uint32_t* count) {
  if (count == nullptr || attributes.size() > kNvf3dVertexAttributes) [[unlikely]] return S::BadArgument;
  for (const NvFermi3dVertexAttribute& a : attributes) {
    if (!a.active) continue;
    if (a.stream >= kNvf3dVertexStreams || a.offset > m::kSetVertexAttributeA_Offset.mask() >> m::kSetVertexAttributeA_Offset.shift ||
        !width_named(a.widths) || !type_named(a.type)) [[unlikely]] {
      return S::BadArgument;
    }
  }
  Writer w(out);
  uint32_t i = 0;
  for (const NvFermi3dVertexAttribute& a : attributes) {
    // An inactive attribute reads a constant: only SOURCE matters (Mesa writes INACTIVE with the R32_G32_B32_A32 float form).
    const uint32_t value =
        a.active ? m::kSetVertexAttributeA_Stream.place(a.stream) | m::kSetVertexAttributeA_Source.place(m::kSetVertexAttributeA_Source_ACTIVE) |
                       m::kSetVertexAttributeA_Offset.place(a.offset) | m::kSetVertexAttributeA_ComponentBitWidths.place(a.widths) |
                       m::kSetVertexAttributeA_NumericalType.place(a.type) | m::kSetVertexAttributeA_SwapRAndB.place(a.swap_r_b ? 1u : 0u)
                 : m::kSetVertexAttributeA_Source.place(m::kSetVertexAttributeA_Source_INACTIVE) |
                       m::kSetVertexAttributeA_ComponentBitWidths.place(m::kSetVertexAttributeA_ComponentBitWidths_R32_G32_B32_A32) |
                       m::kSetVertexAttributeA_NumericalType.place(m::kSetVertexAttributeA_NumericalType_NUM_FLOAT);
    w.put(at(m::kSetVertexAttributeA, m::kSetVertexAttributeAStride, i), value);
    ++i;
  }
  return w.finish(count);
}

NvFermiStatus nvf_3d_blend_methods(const NvFermi3dBlend& b, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  const bool factors_ok = static_cast<uint32_t>(b.color_src) < kNvfBlendFactors && static_cast<uint32_t>(b.color_dst) < kNvfBlendFactors &&
                          static_cast<uint32_t>(b.alpha_src) < kNvfBlendFactors && static_cast<uint32_t>(b.alpha_dst) < kNvfBlendFactors;
  if (count == nullptr || b.enable_mask > 0xff || static_cast<uint32_t>(b.color_op) >= kNvfBlendOps ||
      static_cast<uint32_t>(b.alpha_op) >= kNvfBlendOps || !factors_ok) [[unlikely]] {
    return S::BadArgument;
  }
  Writer w(out);
  w.put(m::kSetBlendStatePerTarget, m::kSetBlendStatePerTarget_Enable_FALSE);
  w.put(m::kSetBlendSeparateForAlpha, m::kSetBlendSeparateForAlpha_Enable.place(1));
  w.put(m::kSetBlendColorOp, nvf_blend_op_value(b.color_op));
  w.put(m::kSetBlendColorSourceCoeff, nvf_blend_factor_value(b.color_src));
  w.put(m::kSetBlendColorDestCoeff, nvf_blend_factor_value(b.color_dst));
  w.put(m::kSetBlendAlphaOp, nvf_blend_op_value(b.alpha_op));
  w.put(m::kSetBlendAlphaSourceCoeff, nvf_blend_factor_value(b.alpha_src));
  w.put(m::kSetBlendAlphaDestCoeff, nvf_blend_factor_value(b.alpha_dst));
  w.put(m::kSetBlendConstRed, b.constant[0]);
  w.put(m::kSetBlendConstGreen, b.constant[1]);
  w.put(m::kSetBlendConstBlue, b.constant[2]);
  w.put(m::kSetBlendConstAlpha, b.constant[3]);
  for (uint32_t i = 0; i < kNvf3dColorTargets; ++i) {
    w.put(at(m::kSetBlend, m::kSetBlendStride, i), m::kSetBlend_Enable.place((b.enable_mask >> i) & 1u));
  }
  return w.finish(count);
}

NvFermiStatus nvf_3d_depth_methods(bool test, bool write, NvFermiCompare func, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || static_cast<uint32_t>(func) >= 8) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(m::kSetDepthTest, m::kSetDepthTest_Enable.place(test ? 1u : 0u));
  w.put(m::kSetDepthWrite, m::kSetDepthWrite_Enable.place(write ? 1u : 0u));
  w.put(m::kSetDepthFunc, kCompares[static_cast<uint32_t>(func)]);
  return w.finish(count);
}

NvFermiStatus nvf_3d_cull_methods(bool enable, bool front_ccw, NvFermiCullFace face, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || static_cast<uint32_t>(face) >= 3) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(m::kOglSetCull, m::kOglSetCull_Enable.place(enable ? 1u : 0u));
  w.put(m::kOglSetFrontFace, front_ccw ? m::kOglSetFrontFace_V_CCW : m::kOglSetFrontFace_V_CW);
  w.put(m::kOglSetCullFace, kCullFaces[static_cast<uint32_t>(face)]);
  return w.finish(count);
}

NvFermiStatus nvf_3d_color_write_methods(uint32_t target, uint32_t mask, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || target >= kNvf3dColorTargets || mask > 0xf) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(at(m::kSetCtWrite, m::kSetCtWriteStride, target),
        m::kSetCtWrite_REnable.place(mask & 1u) | m::kSetCtWrite_GEnable.place((mask >> 1) & 1u) |
            m::kSetCtWrite_BEnable.place((mask >> 2) & 1u) | m::kSetCtWrite_AEnable.place((mask >> 3) & 1u));
  return w.finish(count);
}

NvFermiStatus nvf_3d_invalidate_shader_methods(ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(m::kInvalidateShaderCaches, m::kInvalidateShaderCaches_Instruction.place(1) | m::kInvalidateShaderCaches_Data.place(1) |
                                        m::kInvalidateShaderCaches_Constant.place(1));
  return w.finish(count);
}

NvFermiStatus nvf_3d_draw_methods(const NvFermi3dDraw& d, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !draw_ok(d)) [[unlikely]] return S::BadArgument;
  Writer w(out);
  write_draw(w, d);
  return w.finish(count);
}

uint32_t nvf_3d_draw_count(const NvFermi3dDraw& d) { return draw_ok(d) ? 1 + 4 * d.instances : 0; }

NvFermiStatus nvf_3d_indexed_draw_methods(const NvFermi3dIndexedDraw& d, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !indexed_ok(d)) [[unlikely]] return S::BadArgument;
  Writer w(out);
  write_indexed(w, d);
  return w.finish(count);
}

uint32_t nvf_3d_indexed_draw_count(const NvFermi3dIndexedDraw& d) { return indexed_ok(d) ? 7 + 4 * d.instances : 0; }

NvFermiStatus nvf_3d_fence_methods(uint64_t address, uint32_t payload, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !placed(address, 4, 4)) [[unlikely]] return S::BadArgument;
  Writer w(out);
  w.put(m::kSetReportSemaphoreA, m::kSetReportSemaphoreA_OffsetUpper.place(hi(address)));
  w.put(m::kSetReportSemaphoreB, lo(address));
  w.put(m::kSetReportSemaphoreC, payload);
  w.put(m::kSetReportSemaphoreD, kNvf3dFenceOperation);
  return w.finish(count);
}

}  // namespace hardware::nv_fermi
