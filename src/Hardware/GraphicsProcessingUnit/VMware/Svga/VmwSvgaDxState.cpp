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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDxState.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"

namespace hardware::vmw_svga {

namespace {

// A command body of `Words` dwords, filled by byte offset (the layouts of Svga.Commands.md mix 8-, 16- and 32-bit fields), little-endian.
template <uint32_t Words>
struct Body {
  uint32_t w[Words] = {};
  void u8(uint32_t offset, uint32_t value) { w[offset / 4] |= (value & 0xFFu) << (8 * (offset % 4)); }
  void u16(uint32_t offset, uint32_t value) { w[offset / 4] |= (value & 0xFFFFu) << (8 * (offset % 4)); }
  void u32(uint32_t offset, uint32_t value) { w[offset / 4] = value; }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(w, Words); }
};

// `ids` as the trailing bytes of a command (the words in memory order, as the device reads them on a little-endian guest).
ConstByteView id_bytes(ArrayView<const uint32_t> ids) { return words_as_bytes(ids); }

constexpr uint32_t kDestroyCommand[kDxObjectKinds] = {
    cmd::k3dDxDestroyRendertargetView,  cmd::k3dDxDestroyDepthstencilView,  cmd::k3dDxDestroyShaderresourceView, cmd::k3dDxDestroyElementlayout,
    cmd::k3dDxDestroyBlendState,        cmd::k3dDxDestroyDepthstencilState, cmd::k3dDxDestroyRasterizerState,    cmd::k3dDxDestroySamplerState};

constexpr uint32_t kind_index(DxObject kind) { return static_cast<uint32_t>(kind) % kDxObjectKinds; }

DxStateStatus from_context(ContextStatus status) {
  switch (status) {
    case ContextStatus::Ok: return DxStateStatus::Ok;
    case ContextStatus::NotStarted: return DxStateStatus::NotStarted;
    case ContextStatus::Unsupported: return DxStateStatus::Unsupported;
    case ContextStatus::NoId: return DxStateStatus::NoId;
    case ContextStatus::NoMemory: return DxStateStatus::NoMemory;
    case ContextStatus::TooLarge: return DxStateStatus::TooLarge;
    case ContextStatus::NotLive: return DxStateStatus::NotLive;
    case ContextStatus::NotBound: return DxStateStatus::NotBound;
    case ContextStatus::SinkFailed: return DxStateStatus::SinkFailed;
    case ContextStatus::FenceFailed: return DxStateStatus::FenceFailed;
  }
  return DxStateStatus::SinkFailed;
}

// [first, end) of an enumeration.
constexpr bool in_range(uint32_t value, uint32_t first, uint32_t end) { return value - first < end - first; }

bool view_dimension_ok(uint32_t dimension) { return in_range(dimension, def::kResourceTypeMin, def::kResourceTypeMax); }

bool blend_target_ok(const DxBlendTarget& t) {
  return in_range(t.src_blend, def::kBlendopMin, def::kBlendopMax) && in_range(t.dest_blend, def::kBlendopMin, def::kBlendopMax) &&
         in_range(t.blend_op, def::kBlendeqMin, def::kBlendeqMax) && in_range(t.src_blend_alpha, def::kBlendopMin, def::kBlendopMax) &&
         in_range(t.dest_blend_alpha, def::kBlendopMin, def::kBlendopMax) && in_range(t.blend_op_alpha, def::kBlendeqMin, def::kBlendeqMax) &&
         (t.write_mask <= def::kColorWriteEnableAll) && (t.logic_op < def::kDx11LogicopMax);
}

bool same_target(const DxBlendTarget& a, const DxBlendTarget& b) {
  return a.blend_enable == b.blend_enable && a.src_blend == b.src_blend && a.dest_blend == b.dest_blend && a.blend_op == b.blend_op &&
         a.src_blend_alpha == b.src_blend_alpha && a.dest_blend_alpha == b.dest_blend_alpha && a.blend_op_alpha == b.blend_op_alpha &&
         a.write_mask == b.write_mask && a.logic_op_enable == b.logic_op_enable && a.logic_op == b.logic_op;
}

bool stencil_face_ok(uint32_t fail, uint32_t depth_fail, uint32_t pass, uint32_t func) {
  return in_range(fail, def::kStencilopMin, def::kStencilopMax) && in_range(depth_fail, def::kStencilopMin, def::kStencilopMax) &&
         in_range(pass, def::kStencilopMin, def::kStencilopMax) && in_range(func, def::kComparisonMin, def::kComparisonMax);
}

constexpr uint32_t kFilterBits =
    def::kFilterMipLinear | def::kFilterMagLinear | def::kFilterMinLinear | def::kFilterAnisotropic | def::kFilterCompare;

}  // namespace

const char* dx_state_status_name(DxStateStatus status) {
  switch (status) {
    case DxStateStatus::Ok: return "ok";
    case DxStateStatus::NotStarted: return "DX state not available";
    case DxStateStatus::NotLive: return "not a live DX context or object";
    case DxStateStatus::NotBound: return "DX context not bound";
    case DxStateStatus::BadArgument: return "DX state argument out of range";
    case DxStateStatus::Unsupported: return "DX feature not supported by the device";
    case DxStateStatus::NoId: return "no free DX object id";
    case DxStateStatus::NoMemory: return "out of memory";
    case DxStateStatus::TooLarge: return "DX object table full";
    case DxStateStatus::SinkFailed: return "DX state command could not be written";
    case DxStateStatus::FenceFailed: return "DX state fence failed";
  }
  return "unknown";
}

// ---- Commands

bool write_dx_define_rtview(VmwSvgaCommandWriter& writer, uint32_t id, const DxRenderTargetView& view) {
  using L = layout::SVGA3dCmdDXDefineRenderTargetView;
  Body<L::kBytes / 4> b;
  b.u32(L::renderTargetViewId, id);
  b.u32(L::sid, view.sid);
  b.u32(L::format, view.format);
  b.u32(L::resourceDimension, view.dimension);
  for (uint32_t i = 0; i < 3; ++i) b.u32(L::desc + 4 * i, view.desc[i]);
  return writer.command_3d(cmd::k3dDxDefineRendertargetView, b.view());
}

bool write_dx_define_dsview(VmwSvgaCommandWriter& writer, uint32_t id, const DxDepthStencilView& view) {
  using L = layout::SVGA3dCmdDXDefineDepthStencilView;
  Body<L::kBytes / 4> b;
  b.u32(L::depthStencilViewId, id);
  b.u32(L::sid, view.sid);
  b.u32(L::format, view.format);
  b.u32(L::resourceDimension, view.dimension);
  b.u32(L::mipSlice, view.mip_slice);
  b.u32(L::firstArraySlice, view.first_array_slice);
  b.u32(L::arraySize, view.array_size);
  b.u8(L::flags, view.flags);
  return writer.command_3d(cmd::k3dDxDefineDepthstencilView, b.view());
}

bool write_dx_define_srview(VmwSvgaCommandWriter& writer, uint32_t id, const DxShaderResourceView& view) {
  using L = layout::SVGA3dCmdDXDefineShaderResourceView;
  Body<L::kBytes / 4> b;
  b.u32(L::shaderResourceViewId, id);
  b.u32(L::sid, view.sid);
  b.u32(L::format, view.format);
  b.u32(L::resourceDimension, view.dimension);
  for (uint32_t i = 0; i < 4; ++i) b.u32(L::desc + 4 * i, view.desc[i]);
  return writer.command_3d(cmd::k3dDxDefineShaderresourceView, b.view());
}

bool write_dx_define_element_layout(VmwSvgaCommandWriter& writer, uint32_t id, ArrayView<const DxInputElement> elements) {
  using E = layout::SVGA3dInputElementDesc;
  static_assert(E::kBytes == 24, "SVGA3dInputElementDesc is six words");
  if (elements.size() > VmwSvgaDxState::kMaxElements) [[unlikely]] return false;
  uint32_t words[VmwSvgaDxState::kMaxElements * (E::kBytes / 4)] = {};
  uint32_t n = 0;
  for (const DxInputElement& e : elements) {
    words[n + E::inputSlot / 4] = e.input_slot;
    words[n + E::alignedByteOffset / 4] = e.aligned_byte_offset;
    words[n + E::format / 4] = e.format;
    words[n + E::inputSlotClass / 4] = e.input_slot_class;
    words[n + E::instanceDataStepRate / 4] = e.instance_data_step_rate;
    words[n + E::inputRegister / 4] = e.input_register;
    n += E::kBytes / 4;
  }
  const uint32_t body[1] = {id};
  return writer.command_3d(cmd::k3dDxDefineElementlayout, ArrayView<const uint32_t>(body, 1), id_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_dx_define_blend_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxBlendState& state) {
  using L = layout::SVGA3dCmdDXDefineBlendState;
  using T = layout::SVGA3dDXBlendStatePerRT;
  static_assert(L::perRT + def::kDxMaxRenderTargets * T::kBytes == L::kBytes, "eight per-target blocks end the body");
  Body<L::kBytes / 4> b;
  b.u32(L::blendId, id);
  b.u8(L::alphaToCoverageEnable, state.alpha_to_coverage ? 1 : 0);
  b.u8(L::independentBlendEnable, state.independent_blend ? 1 : 0);
  for (uint32_t i = 0; i < def::kDxMaxRenderTargets; ++i) {
    const DxBlendTarget& t = state.targets[i];
    const uint32_t at = L::perRT + i * T::kBytes;
    b.u8(at + T::blendEnable, t.blend_enable ? 1 : 0);
    b.u8(at + T::srcBlend, t.src_blend);
    b.u8(at + T::destBlend, t.dest_blend);
    b.u8(at + T::blendOp, t.blend_op);
    b.u8(at + T::srcBlendAlpha, t.src_blend_alpha);
    b.u8(at + T::destBlendAlpha, t.dest_blend_alpha);
    b.u8(at + T::blendOpAlpha, t.blend_op_alpha);
    b.u8(at + T::renderTargetWriteMask, t.write_mask);
    b.u8(at + T::logicOpEnable, t.logic_op_enable ? 1 : 0);
    b.u8(at + T::logicOp, t.logic_op);
  }
  return writer.command_3d(cmd::k3dDxDefineBlendState, b.view());
}

bool write_dx_define_depthstencil_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxDepthStencilState& s) {
  using L = layout::SVGA3dCmdDXDefineDepthStencilState;
  Body<L::kBytes / 4> b;
  b.u32(L::depthStencilId, id);
  b.u8(L::depthEnable, s.depth_enable ? 1 : 0);
  b.u8(L::depthWriteMask, s.depth_write_mask);
  b.u8(L::depthFunc, s.depth_func);
  b.u8(L::stencilEnable, s.stencil_enable ? 1 : 0);
  b.u8(L::frontEnable, s.front_enable ? 1 : 0);
  b.u8(L::backEnable, s.back_enable ? 1 : 0);
  b.u8(L::stencilReadMask, s.stencil_read_mask);
  b.u8(L::stencilWriteMask, s.stencil_write_mask);
  b.u8(L::frontStencilFailOp, s.front_fail);
  b.u8(L::frontStencilDepthFailOp, s.front_depth_fail);
  b.u8(L::frontStencilPassOp, s.front_pass);
  b.u8(L::frontStencilFunc, s.front_func);
  b.u8(L::backStencilFailOp, s.back_fail);
  b.u8(L::backStencilDepthFailOp, s.back_depth_fail);
  b.u8(L::backStencilPassOp, s.back_pass);
  b.u8(L::backStencilFunc, s.back_func);
  return writer.command_3d(cmd::k3dDxDefineDepthstencilState, b.view());
}

bool write_dx_define_rasterizer_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxRasterizerState& s) {
  using L = layout::SVGA3dCmdDXDefineRasterizerState;
  Body<L::kBytes / 4> b;
  b.u32(L::rasterizerId, id);
  b.u8(L::fillMode, s.fill_mode);
  b.u8(L::cullMode, s.cull_mode);
  b.u8(L::frontCounterClockwise, s.front_counter_clockwise ? 1 : 0);
  b.u8(L::provokingVertexLast, s.provoking_vertex_last ? 1 : 0);
  b.u32(L::depthBias, static_cast<uint32_t>(s.depth_bias));
  b.u32(L::depthBiasClamp, s.depth_bias_clamp);
  b.u32(L::slopeScaledDepthBias, s.slope_scaled_depth_bias);
  b.u8(L::depthClipEnable, s.depth_clip_enable ? 1 : 0);
  b.u8(L::scissorEnable, s.scissor_enable ? 1 : 0);
  b.u8(L::multisampleEnable, s.multisample_enable ? 1 : 0);
  b.u8(L::antialiasedLineEnable, s.antialiased_line_enable ? 1 : 0);
  b.u32(L::lineWidth, s.line_width);
  b.u8(L::lineStippleEnable, s.line_stipple_enable ? 1 : 0);
  b.u8(L::lineStippleFactor, s.line_stipple_factor);
  b.u16(L::lineStipplePattern, s.line_stipple_pattern);
  return writer.command_3d(cmd::k3dDxDefineRasterizerState, b.view());
}

bool write_dx_define_sampler_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxSamplerState& s) {
  using L = layout::SVGA3dCmdDXDefineSamplerState;
  Body<L::kBytes / 4> b;
  b.u32(L::samplerId, id);
  b.u32(L::filter, s.filter);
  b.u8(L::addressU, s.address_u);
  b.u8(L::addressV, s.address_v);
  b.u8(L::addressW, s.address_w);
  b.u32(L::mipLODBias, s.mip_lod_bias);
  b.u8(L::maxAnisotropy, s.max_anisotropy);
  b.u8(L::comparisonFunc, s.comparison_func);
  for (uint32_t i = 0; i < 4; ++i) b.u32(L::borderColor + 4 * i, s.border_color[i]);
  b.u32(L::minLOD, s.min_lod);
  b.u32(L::maxLOD, s.max_lod);
  return writer.command_3d(cmd::k3dDxDefineSamplerState, b.view());
}

bool write_dx_destroy_object(VmwSvgaCommandWriter& writer, DxObject kind, uint32_t id) {
  const uint32_t body[1] = {id};
  return writer.command_3d(kDestroyCommand[kind_index(kind)], ArrayView<const uint32_t>(body, 1));
}

bool write_dx_set_rendertargets(VmwSvgaCommandWriter& writer, uint32_t dsv, ArrayView<const uint32_t> rtvs) {
  const uint32_t body[1] = {dsv};
  return writer.command_3d(cmd::k3dDxSetRendertargets, ArrayView<const uint32_t>(body, 1), id_bytes(rtvs));
}

bool write_dx_set_viewports(VmwSvgaCommandWriter& writer, ArrayView<const DxViewport> viewports) {
  using V = layout::SVGA3dViewport;
  static_assert(V::kBytes == 24, "SVGA3dViewport is six floats");
  if (viewports.size() > def::kDxMaxViewports) [[unlikely]] return false;
  uint32_t words[def::kDxMaxViewports * 6] = {};
  uint32_t n = 0;
  for (const DxViewport& v : viewports) {
    words[n + V::x / 4] = v.x;
    words[n + V::y / 4] = v.y;
    words[n + V::width / 4] = v.width;
    words[n + V::height / 4] = v.height;
    words[n + V::minDepth / 4] = v.min_depth;
    words[n + V::maxDepth / 4] = v.max_depth;
    n += 6;
  }
  const uint32_t body[1] = {0};
  return writer.command_3d(cmd::k3dDxSetViewports, ArrayView<const uint32_t>(body, 1), id_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_dx_set_scissor_rects(VmwSvgaCommandWriter& writer, ArrayView<const DxRect> rects) {
  using R = layout::SVGASignedRect;
  if (rects.size() > def::kDxMaxScissorrects) [[unlikely]] return false;
  uint32_t words[def::kDxMaxScissorrects * 4] = {};
  uint32_t n = 0;
  for (const DxRect& r : rects) {
    words[n + R::left / 4] = static_cast<uint32_t>(r.left);
    words[n + R::top / 4] = static_cast<uint32_t>(r.top);
    words[n + R::right / 4] = static_cast<uint32_t>(r.right);
    words[n + R::bottom / 4] = static_cast<uint32_t>(r.bottom);
    n += 4;
  }
  const uint32_t body[1] = {0};
  return writer.command_3d(cmd::k3dDxSetScissorrects, ArrayView<const uint32_t>(body, 1), id_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_dx_set_vertex_buffers(VmwSvgaCommandWriter& writer, uint32_t start, ArrayView<const DxVertexBuffer> buffers) {
  using V = layout::SVGA3dVertexBuffer;
  if (buffers.size() > def::kDxMaxVertexbuffers) [[unlikely]] return false;
  uint32_t words[def::kDxMaxVertexbuffers * 3] = {};
  uint32_t n = 0;
  for (const DxVertexBuffer& v : buffers) {
    words[n + V::sid / 4] = v.sid;
    words[n + V::stride / 4] = v.stride;
    words[n + V::offset / 4] = v.offset;
    n += 3;
  }
  const uint32_t body[1] = {start};
  return writer.command_3d(cmd::k3dDxSetVertexBuffers, ArrayView<const uint32_t>(body, 1), id_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_dx_set_index_buffer(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t format, uint32_t offset) {
  const uint32_t body[3] = {sid, format, offset};
  return writer.command_3d(cmd::k3dDxSetIndexBuffer, ArrayView<const uint32_t>(body, 3));
}

bool write_dx_set_topology(VmwSvgaCommandWriter& writer, uint32_t topology) {
  const uint32_t body[1] = {topology};
  return writer.command_3d(cmd::k3dDxSetTopology, ArrayView<const uint32_t>(body, 1));
}

bool write_dx_set_input_layout(VmwSvgaCommandWriter& writer, uint32_t id) {
  const uint32_t body[1] = {id};
  return writer.command_3d(cmd::k3dDxSetInputLayout, ArrayView<const uint32_t>(body, 1));
}

bool write_dx_set_blend_state(VmwSvgaCommandWriter& writer, uint32_t id, const uint32_t factor[4], uint32_t sample_mask) {
  const uint32_t body[6] = {id, factor[0], factor[1], factor[2], factor[3], sample_mask};
  return writer.command_3d(cmd::k3dDxSetBlendState, ArrayView<const uint32_t>(body, 6));
}

bool write_dx_set_depthstencil_state(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t stencil_ref) {
  const uint32_t body[2] = {id, stencil_ref};
  return writer.command_3d(cmd::k3dDxSetDepthstencilState, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_set_rasterizer_state(VmwSvgaCommandWriter& writer, uint32_t id) {
  const uint32_t body[1] = {id};
  return writer.command_3d(cmd::k3dDxSetRasterizerState, ArrayView<const uint32_t>(body, 1));
}

bool write_dx_set_shader_resources(VmwSvgaCommandWriter& writer, uint32_t start, uint32_t type, ArrayView<const uint32_t> views) {
  const uint32_t body[2] = {start, type};
  return writer.command_3d(cmd::k3dDxSetShaderResources, ArrayView<const uint32_t>(body, 2), id_bytes(views));
}

bool write_dx_set_samplers(VmwSvgaCommandWriter& writer, uint32_t start, uint32_t type, ArrayView<const uint32_t> samplers) {
  const uint32_t body[2] = {start, type};
  return writer.command_3d(cmd::k3dDxSetSamplers, ArrayView<const uint32_t>(body, 2), id_bytes(samplers));
}

bool write_dx_set_single_constant_buffer(VmwSvgaCommandWriter& writer, uint32_t slot, uint32_t type, uint32_t sid, uint32_t offset, uint32_t size) {
  const uint32_t body[5] = {slot, type, sid, offset, size};
  return writer.command_3d(cmd::k3dDxSetSingleConstantBuffer, ArrayView<const uint32_t>(body, 5));
}

bool write_dx_draw(VmwSvgaCommandWriter& writer, uint32_t vertex_count, uint32_t start_vertex) {
  const uint32_t body[2] = {vertex_count, start_vertex};
  return writer.command_3d(cmd::k3dDxDraw, ArrayView<const uint32_t>(body, 2));
}

bool write_dx_draw_indexed(VmwSvgaCommandWriter& writer, uint32_t index_count, uint32_t start_index, int32_t base_vertex) {
  const uint32_t body[3] = {index_count, start_index, static_cast<uint32_t>(base_vertex)};
  return writer.command_3d(cmd::k3dDxDrawIndexed, ArrayView<const uint32_t>(body, 3));
}

bool write_dx_draw_instanced(VmwSvgaCommandWriter& writer, uint32_t vertices, uint32_t instances, uint32_t start_vertex, uint32_t start_instance) {
  const uint32_t body[4] = {vertices, instances, start_vertex, start_instance};
  return writer.command_3d(cmd::k3dDxDrawInstanced, ArrayView<const uint32_t>(body, 4));
}

bool write_dx_draw_indexed_instanced(VmwSvgaCommandWriter& writer, uint32_t indices, uint32_t instances, uint32_t start_index, int32_t base_vertex,
                                     uint32_t start_instance) {
  const uint32_t body[5] = {indices, instances, start_index, static_cast<uint32_t>(base_vertex), start_instance};
  return writer.command_3d(cmd::k3dDxDrawIndexedInstanced, ArrayView<const uint32_t>(body, 5));
}

bool write_dx_draw_auto(VmwSvgaCommandWriter& writer) {
  const uint32_t body[1] = {0};
  return writer.command_3d(cmd::k3dDxDrawAuto, ArrayView<const uint32_t>(body, 1));
}

bool write_dx_clear_rtview(VmwSvgaCommandWriter& writer, uint32_t id, const uint32_t rgba[4]) {
  const uint32_t body[5] = {id, rgba[0], rgba[1], rgba[2], rgba[3]};
  return writer.command_3d(cmd::k3dDxClearRendertargetView, ArrayView<const uint32_t>(body, 5));
}

bool write_dx_clear_dsview(VmwSvgaCommandWriter& writer, uint32_t flags, uint32_t stencil, uint32_t id, uint32_t depth) {
  using L = layout::SVGA3dCmdDXClearDepthStencilView;
  Body<L::kBytes / 4> b;
  b.u16(L::flags, flags);
  b.u16(L::stencil, stencil);
  b.u32(L::depthStencilViewId, id);
  b.u32(L::depth, depth);
  return writer.command_3d(cmd::k3dDxClearDepthstencilView, b.view());
}

// ---- The manager

DxStateStatus VmwSvgaDxState::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  if (dx_ == nullptr || !contexts_.has(ContextKind::Dx) || info.shader_model == ShaderModel::None) [[unlikely]] {
    started_ = false;
    return DxStateStatus::NotStarted;
  }
  model_ = info.shader_model;
  // 11.3: the devcaps are the slot counts that work, clamped to the header's counts; an absent (or zero) devcap leaves the header's count.
  const uint32_t vb = info.devcaps.value(reg::kDevcapDxMaxVertexbuffers), cb = info.devcaps.value(reg::kDevcapDxMaxConstantBuffers);
  vertex_buffer_slots_ = vb != 0 && vb < def::kDxMaxVertexbuffers ? vb : def::kDxMaxVertexbuffers;
  constant_buffer_slots_ = cb != 0 && cb < def::kDxMaxConstbuffers ? cb : def::kDxMaxConstbuffers;
  vertex_input_registers_ = model_ == ShaderModel::Sm40 ? def::kDxMaxVertexinputregisters : def::kDxSm41MaxVertexinputregisters;
  provoking_vertex_ = info.devcaps.value(reg::kDevcapDxProvokingVertex) != 0;
  logic_blend_ops_ = info.devcaps.value(reg::kDevcapLogicBlendops) != 0;
  started_ = true;
  return DxStateStatus::Ok;
}

void VmwSvgaDxState::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  started_ = false;
}

bool VmwSvgaDxState::started() const {
  kernel::ScopedMutex guard(mutex_);
  return started_;
}

uint32_t VmwSvgaDxState::vertex_buffer_slots() const {
  kernel::ScopedMutex guard(mutex_);
  return vertex_buffer_slots_;
}

uint32_t VmwSvgaDxState::constant_buffer_slots() const {
  kernel::ScopedMutex guard(mutex_);
  return constant_buffer_slots_;
}

uint32_t VmwSvgaDxState::vertex_input_registers() const {
  kernel::ScopedMutex guard(mutex_);
  return vertex_input_registers_;
}

DxStateStatus VmwSvgaDxState::check_context_locked(const VmwSvgaContext* context) const {
  if (!started_) [[unlikely]] return DxStateStatus::NotStarted;
  if (!contexts_.live(context) || context->kind != ContextKind::Dx) [[unlikely]] return DxStateStatus::NotLive;
  if (!context->bound) [[unlikely]] return DxStateStatus::NotBound;
  return DxStateStatus::Ok;
}

DxStateStatus VmwSvgaDxState::check_stage_locked(uint32_t type) const {
  const uint32_t last = model_ == ShaderModel::Sm50 ? def::kShadertypeCs : def::kShadertypeGs;
  if (!in_range(type, def::kShadertypeVs, def::kShadertypeMax)) [[unlikely]] return DxStateStatus::BadArgument;
  if (type > last) [[unlikely]] return DxStateStatus::Unsupported;
  return DxStateStatus::Ok;
}

bool VmwSvgaDxState::binds_locked(const VmwSvgaContext* context, DxObject kind, uint32_t id) const {
  return id == def::kInvalidId || contexts_.cotable_id_taken(context, kDxObjectCotable[kind_index(kind)], id);
}

bool VmwSvgaDxState::defined(const VmwSvgaContext* context, DxObject kind, uint32_t id) const {
  kernel::ScopedMutex guard(mutex_);
  return started_ && contexts_.cotable_id_taken(context, kDxObjectCotable[kind_index(kind)], id);
}

DxStateStatus VmwSvgaDxState::send_locked(const VmwSvgaContext* context, ConstByteView commands) {
  if (commands.empty() || !dx_->submit_dx(context->cid, commands)) [[unlikely]] return DxStateStatus::SinkFailed;
  return DxStateStatus::Ok;
}

template <class F>
DxStateStatus VmwSvgaDxState::define_locked(VmwSvgaContext* context, DxObject kind, uint32_t* id, F&& write) {
  uint32_t taken = def::kInvalidId;
  const DxStateStatus allocated = from_context(contexts_.allocate_cotable_id(context, kDxObjectCotable[kind_index(kind)], &taken));
  if (allocated != DxStateStatus::Ok) [[unlikely]] return allocated;
  uint8_t buffer[8 + layout::SVGA3dCmdDXDefineElementLayout::kBytes + kMaxElements * layout::SVGA3dInputElementDesc::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  DxStateStatus status = write(writer, taken) ? send_locked(context, writer.written()) : DxStateStatus::SinkFailed;
  if (status != DxStateStatus::Ok) [[unlikely]] {
    (void)contexts_.release_cotable_id(context, kDxObjectCotable[kind_index(kind)], taken);
    return status;
  }
  *id = taken;
  return DxStateStatus::Ok;
}

template <class F>
DxStateStatus VmwSvgaDxState::command_locked(VmwSvgaContext* context, F&& write) {
  uint8_t buffer[8 + 4 + kMaxShaderResourceSlots * 4];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write(writer)) [[unlikely]] return DxStateStatus::SinkFailed;
  return send_locked(context, writer.written());
}

DxStateStatus VmwSvgaDxState::define_render_target_view(VmwSvgaContext* context, const DxRenderTargetView& view, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (view.sid == def::kInvalidId || view.format >= def::kFormatMax || !view_dimension_ok(view.dimension)) [[unlikely]]
    return DxStateStatus::BadArgument;
  return define_locked(context, DxObject::RenderTargetView, id, [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_rtview(w, i, view); });
}

DxStateStatus VmwSvgaDxState::define_depth_stencil_view(VmwSvgaContext* context, const DxDepthStencilView& view, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  // A depth-stencil view is of a texture (not a buffer or a volume), with a flag set inside SVGA3D_DXDSVIEW_CREATE_FLAG_MASK.
  const bool dimension = view.dimension == def::kResourceTexture1d || view.dimension == def::kResourceTexture2d ||
                         view.dimension == def::kResourceTexturecube;
  if (view.sid == def::kInvalidId || view.format >= def::kFormatMax || !dimension || (view.flags & ~def::kDxdsviewCreateFlagMask) != 0 ||
      view.array_size == 0) [[unlikely]]
    return DxStateStatus::BadArgument;
  return define_locked(context, DxObject::DepthStencilView, id, [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_dsview(w, i, view); });
}

DxStateStatus VmwSvgaDxState::define_shader_resource_view(VmwSvgaContext* context, const DxShaderResourceView& view, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (view.sid == def::kInvalidId || view.format >= def::kFormatMax || !view_dimension_ok(view.dimension)) [[unlikely]]
    return DxStateStatus::BadArgument;
  // BUFFEREX: only the RAW flag.
  if (view.dimension == def::kResourceBufferex && (view.desc[2] & ~def::kBufferexSrvFlagsMask) != 0) [[unlikely]] return DxStateStatus::BadArgument;
  return define_locked(context, DxObject::ShaderResourceView, id, [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_srview(w, i, view); });
}

DxStateStatus VmwSvgaDxState::define_element_layout(VmwSvgaContext* context, ArrayView<const DxInputElement> elements, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (elements.size() > vertex_input_registers_) [[unlikely]] return DxStateStatus::BadArgument;
  for (const DxInputElement& e : elements) {
    const bool ok = (e.input_slot < vertex_buffer_slots_) && (e.format < def::kFormatMax) && (e.input_slot_class < def::kInputMax) &&
                    (e.input_register < vertex_input_registers_) &&
                    (e.input_slot_class == def::kInputPerInstanceData || e.instance_data_step_rate == 0);
    if (!ok) [[unlikely]] return DxStateStatus::BadArgument;
  }
  return define_locked(context, DxObject::ElementLayout, id,
                       [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_element_layout(w, i, elements); });
}

DxStateStatus VmwSvgaDxState::define_blend_state(VmwSvgaContext* context, const DxBlendState& state, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  bool logic = false, differ = false;
  for (const DxBlendTarget& t : state.targets) {
    if (!blend_target_ok(t)) [[unlikely]] return DxStateStatus::BadArgument;
    logic |= t.logic_op_enable;
    differ |= !same_target(t, state.targets[0]);
  }
  // Independent blending comes with SM 4.1 (11.3); without the flag only target 0 counts, so the others are not checked against it.
  if (state.independent_blend && differ && model_ == ShaderModel::Sm40) [[unlikely]] return DxStateStatus::Unsupported;
  if (logic && !logic_blend_ops_) [[unlikely]] return DxStateStatus::Unsupported;
  return define_locked(context, DxObject::BlendState, id, [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_blend_state(w, i, state); });
}

DxStateStatus VmwSvgaDxState::define_depth_stencil_state(VmwSvgaContext* context, const DxDepthStencilState& s, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const bool ok = (s.depth_write_mask <= def::kDepthWriteMaskAll) && in_range(s.depth_func, def::kComparisonMin, def::kComparisonMax) &&
                  stencil_face_ok(s.front_fail, s.front_depth_fail, s.front_pass, s.front_func) &&
                  stencil_face_ok(s.back_fail, s.back_depth_fail, s.back_pass, s.back_func);
  if (!ok) [[unlikely]] return DxStateStatus::BadArgument;
  return define_locked(context, DxObject::DepthStencilState, id,
                       [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_depthstencil_state(w, i, s); });
}

DxStateStatus VmwSvgaDxState::define_rasterizer_state(VmwSvgaContext* context, const DxRasterizerState& s, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!in_range(s.fill_mode, def::kFillmodeMin, def::kFillmodeMax) || !in_range(s.cull_mode, def::kCullMin, def::kCullMax)) [[unlikely]]
    return DxStateStatus::BadArgument;
  if (s.provoking_vertex_last && !provoking_vertex_) [[unlikely]] return DxStateStatus::Unsupported;   // (11.3)
  return define_locked(context, DxObject::RasterizerState, id,
                       [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_rasterizer_state(w, i, s); });
}

DxStateStatus VmwSvgaDxState::define_sampler(VmwSvgaContext* context, const DxSamplerState& s, uint32_t* id) {
  *id = def::kInvalidId;
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const bool ok = ((s.filter & ~kFilterBits) == 0) && in_range(s.address_u, def::kTexAddressMin, def::kTexAddressMax) &&
                  in_range(s.address_v, def::kTexAddressMin, def::kTexAddressMax) && in_range(s.address_w, def::kTexAddressMin, def::kTexAddressMax) &&
                  (s.max_anisotropy <= 16) && in_range(s.comparison_func, def::kComparisonMin, def::kComparisonMax);
  if (!ok) [[unlikely]] return DxStateStatus::BadArgument;
  return define_locked(context, DxObject::Sampler, id, [&](VmwSvgaCommandWriter& w, uint32_t i) { return write_dx_define_sampler_state(w, i, s); });
}

DxStateStatus VmwSvgaDxState::destroy_locked(VmwSvgaContext* context, DxObject kind, uint32_t id) {
  const uint32_t type = kDxObjectCotable[kind_index(kind)];
  if (!contexts_.cotable_id_taken(context, type, id)) [[unlikely]] return DxStateStatus::NotLive;
  const DxStateStatus sent = command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_destroy_object(w, kind, id); });
  if (sent != DxStateStatus::Ok) [[unlikely]] return sent;
  return from_context(contexts_.release_cotable_id(context, type, id));
}

DxStateStatus VmwSvgaDxState::destroy(VmwSvgaContext* context, DxObject kind, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return destroy_locked(context, kind, id);
}

DxStateStatus VmwSvgaDxState::destroy_all_of(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  for (uint32_t k = 0; k < kDxObjectKinds; ++k) {
    const DxObject kind = static_cast<DxObject>(k);
    const uint32_t limit = contexts_.cotable_id_limit(context, kDxObjectCotable[k]);
    for (uint32_t id = 0; id < limit; ++id) {
      if (!contexts_.cotable_id_taken(context, kDxObjectCotable[k], id)) continue;
      const DxStateStatus destroyed = destroy_locked(context, kind, id);
      if (destroyed != DxStateStatus::Ok) [[unlikely]] return destroyed;
    }
  }
  return DxStateStatus::Ok;
}

DxStateStatus VmwSvgaDxState::set_render_targets(VmwSvgaContext* context, uint32_t depth_stencil_view, ArrayView<const uint32_t> rtvs) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (rtvs.size() > def::kDxMaxRenderTargets) [[unlikely]] return DxStateStatus::BadArgument;
  if (!binds_locked(context, DxObject::DepthStencilView, depth_stencil_view)) [[unlikely]] return DxStateStatus::NotLive;
  for (uint32_t view : rtvs)
    if (!binds_locked(context, DxObject::RenderTargetView, view)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_rendertargets(w, depth_stencil_view, rtvs); });
}

DxStateStatus VmwSvgaDxState::set_viewports(VmwSvgaContext* context, ArrayView<const DxViewport> viewports) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (viewports.size() > def::kDxMaxViewports) [[unlikely]] return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_viewports(w, viewports); });
}

DxStateStatus VmwSvgaDxState::set_scissor_rects(VmwSvgaContext* context, ArrayView<const DxRect> rects) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (rects.size() > def::kDxMaxScissorrects) [[unlikely]] return DxStateStatus::BadArgument;
  for (const DxRect& r : rects)
    if (r.right < r.left || r.bottom < r.top) [[unlikely]] return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_scissor_rects(w, rects); });
}

DxStateStatus VmwSvgaDxState::set_vertex_buffers(VmwSvgaContext* context, uint32_t start, ArrayView<const DxVertexBuffer> buffers) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (buffers.empty() || start >= vertex_buffer_slots_ || buffers.size() > vertex_buffer_slots_ - start) [[unlikely]] return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_vertex_buffers(w, start, buffers); });
}

DxStateStatus VmwSvgaDxState::set_index_buffer(VmwSvgaContext* context, uint32_t sid, uint32_t format, uint32_t offset) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const bool format_ok = format == def::kR16Uint || format == def::kR32Uint;
  if ((sid != def::kInvalidId && !format_ok) || (sid != def::kInvalidId && offset % (format == def::kR16Uint ? 2 : 4) != 0)) [[unlikely]]
    return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_index_buffer(w, sid, format, offset); });
}

DxStateStatus VmwSvgaDxState::set_topology(VmwSvgaContext* context, uint32_t topology) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  // The D3D9 triangle fan is not a DX topology; patch lists (1 .. 32 control points) need SM 5.
  if (topology == def::kPrimitiveInvalid || topology == def::kPrimitiveTrianglefan || topology >= def::kPrimitiveMax) [[unlikely]]
    return DxStateStatus::BadArgument;
  if (topology >= def::kPrimitiveDx10Max && model_ != ShaderModel::Sm50) [[unlikely]] return DxStateStatus::Unsupported;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_topology(w, topology); });
}

DxStateStatus VmwSvgaDxState::set_input_layout(VmwSvgaContext* context, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!binds_locked(context, DxObject::ElementLayout, id)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_input_layout(w, id); });
}

DxStateStatus VmwSvgaDxState::set_blend_state(VmwSvgaContext* context, uint32_t id, const uint32_t factor[4], uint32_t sample_mask) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!binds_locked(context, DxObject::BlendState, id)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_blend_state(w, id, factor, sample_mask); });
}

DxStateStatus VmwSvgaDxState::set_depth_stencil_state(VmwSvgaContext* context, uint32_t id, uint32_t stencil_ref) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!binds_locked(context, DxObject::DepthStencilState, id)) [[unlikely]] return DxStateStatus::NotLive;
  if (stencil_ref > 0xFF) [[unlikely]] return DxStateStatus::BadArgument;   // (an 8-bit stencil buffer)
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_depthstencil_state(w, id, stencil_ref); });
}

DxStateStatus VmwSvgaDxState::set_rasterizer_state(VmwSvgaContext* context, uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!binds_locked(context, DxObject::RasterizerState, id)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_rasterizer_state(w, id); });
}

DxStateStatus VmwSvgaDxState::set_shader_resources(VmwSvgaContext* context, uint32_t type, uint32_t start, ArrayView<const uint32_t> views) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const DxStateStatus stage = check_stage_locked(type);
  if (stage != DxStateStatus::Ok) [[unlikely]] return stage;
  if (views.empty() || start >= kMaxShaderResourceSlots || views.size() > kMaxShaderResourceSlots - start) [[unlikely]] return DxStateStatus::BadArgument;
  for (uint32_t view : views)
    if (!binds_locked(context, DxObject::ShaderResourceView, view)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_shader_resources(w, start, type, views); });
}

DxStateStatus VmwSvgaDxState::set_samplers(VmwSvgaContext* context, uint32_t type, uint32_t start, ArrayView<const uint32_t> samplers) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const DxStateStatus stage = check_stage_locked(type);
  if (stage != DxStateStatus::Ok) [[unlikely]] return stage;
  if (samplers.empty() || start >= kMaxSamplerSlots || samplers.size() > kMaxSamplerSlots - start) [[unlikely]] return DxStateStatus::BadArgument;
  for (uint32_t sampler : samplers)
    if (!binds_locked(context, DxObject::Sampler, sampler)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_samplers(w, start, type, samplers); });
}

DxStateStatus VmwSvgaDxState::set_constant_buffer(VmwSvgaContext* context, uint32_t type, uint32_t slot, uint32_t sid, uint32_t offset, uint32_t size) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  const DxStateStatus stage = check_stage_locked(type);
  if (stage != DxStateStatus::Ok) [[unlikely]] return stage;
  if (slot >= constant_buffer_slots_) [[unlikely]] return DxStateStatus::BadArgument;
  const bool unbind = sid == def::kInvalidId;
  if (unbind ? (offset != 0 || size != 0) : (size == 0 || size > def::kDxMaxConstbufBindingSize)) [[unlikely]] return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_set_single_constant_buffer(w, slot, type, sid, offset, size); });
}

DxStateStatus VmwSvgaDxState::draw(VmwSvgaContext* context, uint32_t vertex_count, uint32_t start_vertex) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_draw(w, vertex_count, start_vertex); });
}

DxStateStatus VmwSvgaDxState::draw_indexed(VmwSvgaContext* context, uint32_t index_count, uint32_t start_index, int32_t base_vertex) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_draw_indexed(w, index_count, start_index, base_vertex); });
}

DxStateStatus VmwSvgaDxState::draw_instanced(VmwSvgaContext* context, uint32_t vertices, uint32_t instances, uint32_t start_vertex,
                                             uint32_t start_instance) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return command_locked(context,
                        [&](VmwSvgaCommandWriter& w) { return write_dx_draw_instanced(w, vertices, instances, start_vertex, start_instance); });
}

DxStateStatus VmwSvgaDxState::draw_indexed_instanced(VmwSvgaContext* context, uint32_t indices, uint32_t instances, uint32_t start_index,
                                                     int32_t base_vertex, uint32_t start_instance) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) {
    return write_dx_draw_indexed_instanced(w, indices, instances, start_index, base_vertex, start_instance);
  });
}

DxStateStatus VmwSvgaDxState::draw_auto(VmwSvgaContext* context) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_draw_auto(w); });
}

DxStateStatus VmwSvgaDxState::clear_render_target_view(VmwSvgaContext* context, uint32_t id, const uint32_t rgba[4]) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!contexts_.cotable_id_taken(context, def::kCotableRtview, id)) [[unlikely]] return DxStateStatus::NotLive;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_clear_rtview(w, id, rgba); });
}

DxStateStatus VmwSvgaDxState::clear_depth_stencil_view(VmwSvgaContext* context, uint32_t id, uint32_t flags, uint32_t depth, uint32_t stencil) {
  kernel::ScopedMutex guard(mutex_);
  const DxStateStatus ready = check_context_locked(context);
  if (ready != DxStateStatus::Ok) [[unlikely]] return ready;
  if (!contexts_.cotable_id_taken(context, def::kCotableDsview, id)) [[unlikely]] return DxStateStatus::NotLive;
  if (flags == 0 || (flags & ~kDepthClearFlags) != 0 || stencil > 0xFF) [[unlikely]] return DxStateStatus::BadArgument;
  return command_locked(context, [&](VmwSvgaCommandWriter& w) { return write_dx_clear_dsview(w, flags, stencil, id, depth); });
}

}  // namespace hardware::vmw_svga
