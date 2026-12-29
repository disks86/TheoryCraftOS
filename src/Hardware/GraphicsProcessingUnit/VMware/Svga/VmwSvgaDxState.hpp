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

// The DX (VGPU10) pipeline state of DX contexts (Svga.md 11.3): views, state objects, their binding, constant buffers, draws and clears.
//
// Every object is an entry of one of the context's COTables, its id chosen by the guest (VmwSvgaContexts::allocate_cotable_id hands out the lowest
// free one and grows the table to hold it): render-target views (RTVIEW), depth-stencil views (DSVIEW), shader-resource views (SRVIEW), element
// layouts (ELEMENTLAYOUT), blend, depth-stencil and rasterizer states and samplers. A define is DX_DEFINE_* {id, ...}, a destroy DX_DESTROY_* {id};
// the id is given back after the destroy was sent. Every command here runs in its DX context (a command buffer with SVGA_CB_FLAG_DX_CONTEXT,
// IVmwSvgaDxSink), so the context must be bound.
//
// Binding: DX_SET_RENDERTARGETS {dsv} + colour views (at most SVGA3D_DX_MAX_RENDER_TARGETS = 8, the output slots render-target views share with UA
// views), DX_SET_VIEWPORTS / DX_SET_SCISSORRECTS (at most 16 each), DX_SET_VERTEX_BUFFERS {start} + {sid, stride, offset}[], DX_SET_INDEX_BUFFER
// {sid, R16_UINT or R32_UINT, offset}, DX_SET_TOPOLOGY, DX_SET_INPUT_LAYOUT, DX_SET_BLEND_STATE {id, factor[4], sampleMask},
// DX_SET_DEPTHSTENCIL_STATE {id, stencilRef}, DX_SET_RASTERIZER_STATE, DX_SET_SHADER_RESOURCES {start, type} + views (at most 128 slots),
// DX_SET_SAMPLERS {start, type} + samplers (16 slots), DX_SET_SINGLE_CONSTANT_BUFFER {slot, type, sid, offset, size}. SVGA3D_INVALID_ID unbinds a
// slot; any other id must name a defined object of the right table.
//
// Limits (11.3): the vertex-buffer and constant-buffer slots are the devcaps DX_MAX_VERTEXBUFFERS and DX_MAX_CONSTANT_BUFFERS, clamped to
// SVGA3D_DX_MAX_VERTEXBUFFERS (32) and SVGA3D_DX_MAX_CONSTBUFFERS (16) (the header's guaranteed counts; an absent devcap gives those). A
// rasterizer state may set provokingVertexLast only with the DX_PROVOKING_VERTEX devcap. Independent blending (a blend state whose render targets
// differ) needs SM 4.1, which implies it; a logic op in a blend state needs devcap LOGIC_BLENDOPS. An element layout holds at most the vertex input
// registers of the shader model (16, 32 with SM 4.1), each element's register below that and its slot below the vertex-buffer slots. Shader stages:
// VS, PS and GS, and with SM 5 HS, DS and CS; the patch-list topologies need SM 5. A constant buffer binding is at most
// SVGA3D_DX_MAX_CONSTBUF_BINDING_SIZE (64 KiB).
//
// Draws: DX_DRAW, DX_DRAW_INDEXED, DX_DRAW_INSTANCED, DX_DRAW_INDEXED_INSTANCED, DX_DRAW_AUTO. Clears: DX_CLEAR_RENDERTARGET_VIEW {view, rgba as
// float bits}, DX_CLEAR_DEPTHSTENCIL_VIEW {flags (16 bits), stencil (16 bits), view, depth}. The document names no flag values for the depth-stencil
// clear; the SVGA3dClearFlag values DEPTH (2) and STENCIL (4) are used (open gap in the status file).
//
// Thread-safe: one lock. Lock order: this lock, the context manager's, the MOB manager's, the fences', the sinks'.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class DxStateStatus : uint8_t {
  Ok,
  NotStarted,    // the device has no DX contexts
  NotLive,       // not a live, bound-or-not DX context of the manager, or an id that names no defined object of its table
  NotBound,      // the context's backing (or the COTable) is not bound
  BadArgument,   // a value out of its range (an enumeration, a count, a slot, a mask)
  Unsupported,   // a feature the device does not report (a stage, a topology, independent blending, logic ops, provoking vertex last)
  NoId,
  NoMemory,
  TooLarge,      // a COTable cannot hold another entry
  SinkFailed,
  FenceFailed,
};
const char* dx_state_status_name(DxStateStatus status);

// The objects, by the COTable they live in.
enum class DxObject : uint8_t {
  RenderTargetView,
  DepthStencilView,
  ShaderResourceView,
  ElementLayout,
  BlendState,
  DepthStencilState,
  RasterizerState,
  Sampler,
};
inline constexpr uint32_t kDxObjectKinds = 8;
// SVGACOTableType of each kind.
inline constexpr uint32_t kDxObjectCotable[kDxObjectKinds] = {
    def::kCotableRtview,      def::kCotableDsview,       def::kCotableSrview,           def::kCotableElementlayout,
    def::kCotableBlendstate,  def::kCotableDepthstencil, def::kCotableRasterizerstate,  def::kCotableSampler};

// SVGA3dRenderTargetViewDesc / SVGA3dShaderResourceViewDesc as words (the union's arm is chosen by the resource dimension).
struct DxRenderTargetView {
  uint32_t sid = def::kInvalidId;
  uint32_t format = 0;               // SVGA3dSurfaceFormat
  uint32_t dimension = 0;            // SVGA3dResourceType
  uint32_t desc[3] = {};             // buffer {firstElement, numElements, 0}, tex {mipSlice, firstArraySlice, arraySize}, tex3D {mipSlice, firstW, wSize}
};
struct DxDepthStencilView {
  uint32_t sid = def::kInvalidId;
  uint32_t format = 0;
  uint32_t dimension = 0;
  uint32_t mip_slice = 0, first_array_slice = 0, array_size = 1;
  uint32_t flags = 0;                // SVGA3D_DXDSVIEW_CREATE_READ_ONLY_DEPTH / _STENCIL
};
struct DxShaderResourceView {
  uint32_t sid = def::kInvalidId;
  uint32_t format = 0;
  uint32_t dimension = 0;
  uint32_t desc[4] = {};             // buffer {first, count}, tex {mostDetailedMip, firstArraySlice, mipLevels, arraySize}, bufferex {first, count, flags}
};
// SVGA3dInputElementDesc.
struct DxInputElement {
  uint32_t input_slot = 0;
  uint32_t aligned_byte_offset = 0;
  uint32_t format = 0;
  uint32_t input_slot_class = def::kInputPerVertexData;
  uint32_t instance_data_step_rate = 0;
  uint32_t input_register = 0;
};
// SVGA3dDXBlendStatePerRT.
struct DxBlendTarget {
  bool blend_enable = false;
  uint8_t src_blend = def::kBlendopOne, dest_blend = def::kBlendopZero, blend_op = def::kBlendeqAdd;
  uint8_t src_blend_alpha = def::kBlendopOne, dest_blend_alpha = def::kBlendopZero, blend_op_alpha = def::kBlendeqAdd;
  uint8_t write_mask = def::kColorWriteEnableAll;
  bool logic_op_enable = false;
  uint8_t logic_op = def::kDx11LogicopCopy;
};
struct DxBlendState {
  bool alpha_to_coverage = false;
  bool independent_blend = false;
  DxBlendTarget targets[def::kDxMaxRenderTargets];
};
struct DxDepthStencilState {
  bool depth_enable = true;
  uint8_t depth_write_mask = def::kDepthWriteMaskAll;
  uint8_t depth_func = def::kComparisonLess;
  bool stencil_enable = false;
  bool front_enable = true, back_enable = true;
  uint8_t stencil_read_mask = 0xFF, stencil_write_mask = 0xFF;
  uint8_t front_fail = def::kStencilopKeep, front_depth_fail = def::kStencilopKeep, front_pass = def::kStencilopKeep;
  uint8_t front_func = def::kComparisonAlways;
  uint8_t back_fail = def::kStencilopKeep, back_depth_fail = def::kStencilopKeep, back_pass = def::kStencilopKeep;
  uint8_t back_func = def::kComparisonAlways;
};
struct DxRasterizerState {
  uint8_t fill_mode = def::kFillmodeFill;
  uint8_t cull_mode = def::kCullBack;
  bool front_counter_clockwise = false;
  bool provoking_vertex_last = false;
  int32_t depth_bias = 0;
  uint32_t depth_bias_clamp = 0;          // float bits
  uint32_t slope_scaled_depth_bias = 0;   // float bits
  bool depth_clip_enable = true;
  bool scissor_enable = false;
  bool multisample_enable = false;
  bool antialiased_line_enable = false;
  uint32_t line_width = 0x3F800000u;      // float bits (1.0)
  bool line_stipple_enable = false;
  uint8_t line_stipple_factor = 0;
  uint16_t line_stipple_pattern = 0;
};
struct DxSamplerState {
  uint32_t filter = 0;                    // SVGA3D_FILTER_* bits
  uint8_t address_u = def::kTexAddressClamp, address_v = def::kTexAddressClamp, address_w = def::kTexAddressClamp;
  uint32_t mip_lod_bias = 0;              // float bits
  uint8_t max_anisotropy = 1;
  uint8_t comparison_func = def::kComparisonNever;
  uint32_t border_color[4] = {};          // float bits
  uint32_t min_lod = 0, max_lod = 0x7F7FFFFFu;   // float bits (0, FLT_MAX)
};
// SVGA3dViewport (float bits) and SVGASignedRect.
struct DxViewport {
  uint32_t x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 0x3F800000u;
};
struct DxRect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
};
// SVGA3dVertexBuffer.
struct DxVertexBuffer {
  uint32_t sid = def::kInvalidId;
  uint32_t stride = 0;
  uint32_t offset = 0;
};

// The commands, written whole or not at all (the bodies as laid out in Svga.Commands.md; no range checks: the manager does those).
bool write_dx_define_rtview(VmwSvgaCommandWriter& writer, uint32_t id, const DxRenderTargetView& view);
bool write_dx_define_dsview(VmwSvgaCommandWriter& writer, uint32_t id, const DxDepthStencilView& view);
bool write_dx_define_srview(VmwSvgaCommandWriter& writer, uint32_t id, const DxShaderResourceView& view);
bool write_dx_define_element_layout(VmwSvgaCommandWriter& writer, uint32_t id, ArrayView<const DxInputElement> elements);
bool write_dx_define_blend_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxBlendState& state);
bool write_dx_define_depthstencil_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxDepthStencilState& state);
bool write_dx_define_rasterizer_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxRasterizerState& state);
bool write_dx_define_sampler_state(VmwSvgaCommandWriter& writer, uint32_t id, const DxSamplerState& state);
bool write_dx_destroy_object(VmwSvgaCommandWriter& writer, DxObject kind, uint32_t id);
bool write_dx_set_rendertargets(VmwSvgaCommandWriter& writer, uint32_t dsv, ArrayView<const uint32_t> rtvs);
bool write_dx_set_viewports(VmwSvgaCommandWriter& writer, ArrayView<const DxViewport> viewports);
bool write_dx_set_scissor_rects(VmwSvgaCommandWriter& writer, ArrayView<const DxRect> rects);
bool write_dx_set_vertex_buffers(VmwSvgaCommandWriter& writer, uint32_t start, ArrayView<const DxVertexBuffer> buffers);
bool write_dx_set_index_buffer(VmwSvgaCommandWriter& writer, uint32_t sid, uint32_t format, uint32_t offset);
bool write_dx_set_topology(VmwSvgaCommandWriter& writer, uint32_t topology);
bool write_dx_set_input_layout(VmwSvgaCommandWriter& writer, uint32_t id);
bool write_dx_set_blend_state(VmwSvgaCommandWriter& writer, uint32_t id, const uint32_t factor[4], uint32_t sample_mask);
bool write_dx_set_depthstencil_state(VmwSvgaCommandWriter& writer, uint32_t id, uint32_t stencil_ref);
bool write_dx_set_rasterizer_state(VmwSvgaCommandWriter& writer, uint32_t id);
bool write_dx_set_shader_resources(VmwSvgaCommandWriter& writer, uint32_t start, uint32_t type, ArrayView<const uint32_t> views);
bool write_dx_set_samplers(VmwSvgaCommandWriter& writer, uint32_t start, uint32_t type, ArrayView<const uint32_t> samplers);
bool write_dx_set_single_constant_buffer(VmwSvgaCommandWriter& writer, uint32_t slot, uint32_t type, uint32_t sid, uint32_t offset, uint32_t size);
bool write_dx_draw(VmwSvgaCommandWriter& writer, uint32_t vertex_count, uint32_t start_vertex);
bool write_dx_draw_indexed(VmwSvgaCommandWriter& writer, uint32_t index_count, uint32_t start_index, int32_t base_vertex);
bool write_dx_draw_instanced(VmwSvgaCommandWriter& writer, uint32_t vertices, uint32_t instances, uint32_t start_vertex, uint32_t start_instance);
bool write_dx_draw_indexed_instanced(VmwSvgaCommandWriter& writer, uint32_t indices, uint32_t instances, uint32_t start_index, int32_t base_vertex,
                                     uint32_t start_instance);
bool write_dx_draw_auto(VmwSvgaCommandWriter& writer);
bool write_dx_clear_rtview(VmwSvgaCommandWriter& writer, uint32_t id, const uint32_t rgba[4]);
bool write_dx_clear_dsview(VmwSvgaCommandWriter& writer, uint32_t flags, uint32_t stencil, uint32_t id, uint32_t depth);

class VmwSvgaDxState {
 public:
  static constexpr uint32_t kMaxShaderResourceSlots = def::kDxMaxSrviews;   // 128
  static constexpr uint32_t kMaxSamplerSlots = def::kDxMaxSamplers;         // 16
  static constexpr uint32_t kMaxElements = def::kDxSm41MaxVertexinputregisters;   // 32
  static constexpr uint32_t kDepthClearFlags = def::kClearDepth | def::kClearStencil;

  VmwSvgaDxState(IVmwSvgaDxSink* dx, VmwSvgaContexts& contexts) : dx_(dx), contexts_(contexts) {}
  VmwSvgaDxState(const VmwSvgaDxState&) = delete;
  VmwSvgaDxState& operator=(const VmwSvgaDxState&) = delete;

  // After the contexts started: the limits from the devcaps. NotStarted when the device has no DX contexts.
  [[nodiscard]] DxStateStatus start(const VmwSvgaDeviceInfo& info);
  void forget_all();   // (the device was reset; nothing is sent)
  bool started() const;
  uint32_t vertex_buffer_slots() const;
  uint32_t constant_buffer_slots() const;
  uint32_t vertex_input_registers() const;

  // Defines: the id taken from the context's COTable (grown for it), the command sent; on failure nothing is left defined.
  [[nodiscard]] DxStateStatus define_render_target_view(VmwSvgaContext* context, const DxRenderTargetView& view, uint32_t* id);
  [[nodiscard]] DxStateStatus define_depth_stencil_view(VmwSvgaContext* context, const DxDepthStencilView& view, uint32_t* id);
  [[nodiscard]] DxStateStatus define_shader_resource_view(VmwSvgaContext* context, const DxShaderResourceView& view, uint32_t* id);
  [[nodiscard]] DxStateStatus define_element_layout(VmwSvgaContext* context, ArrayView<const DxInputElement> elements, uint32_t* id);
  [[nodiscard]] DxStateStatus define_blend_state(VmwSvgaContext* context, const DxBlendState& state, uint32_t* id);
  [[nodiscard]] DxStateStatus define_depth_stencil_state(VmwSvgaContext* context, const DxDepthStencilState& state, uint32_t* id);
  [[nodiscard]] DxStateStatus define_rasterizer_state(VmwSvgaContext* context, const DxRasterizerState& state, uint32_t* id);
  [[nodiscard]] DxStateStatus define_sampler(VmwSvgaContext* context, const DxSamplerState& state, uint32_t* id);
  [[nodiscard]] DxStateStatus destroy(VmwSvgaContext* context, DxObject kind, uint32_t id);
  // Every object of the manager's tables in `context` destroyed (before the context goes).
  [[nodiscard]] DxStateStatus destroy_all_of(VmwSvgaContext* context);
  bool defined(const VmwSvgaContext* context, DxObject kind, uint32_t id) const;

  // Binding (SVGA3D_INVALID_ID: the slot unbound).
  [[nodiscard]] DxStateStatus set_render_targets(VmwSvgaContext* context, uint32_t depth_stencil_view, ArrayView<const uint32_t> render_target_views);
  [[nodiscard]] DxStateStatus set_viewports(VmwSvgaContext* context, ArrayView<const DxViewport> viewports);
  [[nodiscard]] DxStateStatus set_scissor_rects(VmwSvgaContext* context, ArrayView<const DxRect> rects);
  [[nodiscard]] DxStateStatus set_vertex_buffers(VmwSvgaContext* context, uint32_t start, ArrayView<const DxVertexBuffer> buffers);
  [[nodiscard]] DxStateStatus set_index_buffer(VmwSvgaContext* context, uint32_t sid, uint32_t format, uint32_t offset);
  [[nodiscard]] DxStateStatus set_topology(VmwSvgaContext* context, uint32_t topology);
  [[nodiscard]] DxStateStatus set_input_layout(VmwSvgaContext* context, uint32_t id);
  [[nodiscard]] DxStateStatus set_blend_state(VmwSvgaContext* context, uint32_t id, const uint32_t factor[4], uint32_t sample_mask);
  [[nodiscard]] DxStateStatus set_depth_stencil_state(VmwSvgaContext* context, uint32_t id, uint32_t stencil_ref);
  [[nodiscard]] DxStateStatus set_rasterizer_state(VmwSvgaContext* context, uint32_t id);
  [[nodiscard]] DxStateStatus set_shader_resources(VmwSvgaContext* context, uint32_t type, uint32_t start, ArrayView<const uint32_t> views);
  [[nodiscard]] DxStateStatus set_samplers(VmwSvgaContext* context, uint32_t type, uint32_t start, ArrayView<const uint32_t> samplers);
  // DX_SET_SINGLE_CONSTANT_BUFFER: `sid` a buffer surface (INVALID unbinds the slot; offset and size must then be 0).
  [[nodiscard]] DxStateStatus set_constant_buffer(VmwSvgaContext* context, uint32_t type, uint32_t slot, uint32_t sid, uint32_t offset, uint32_t size);

  // Draws and clears.
  [[nodiscard]] DxStateStatus draw(VmwSvgaContext* context, uint32_t vertex_count, uint32_t start_vertex);
  [[nodiscard]] DxStateStatus draw_indexed(VmwSvgaContext* context, uint32_t index_count, uint32_t start_index, int32_t base_vertex);
  [[nodiscard]] DxStateStatus draw_instanced(VmwSvgaContext* context, uint32_t vertices, uint32_t instances, uint32_t start_vertex,
                                             uint32_t start_instance);
  [[nodiscard]] DxStateStatus draw_indexed_instanced(VmwSvgaContext* context, uint32_t indices, uint32_t instances, uint32_t start_index,
                                                     int32_t base_vertex, uint32_t start_instance);
  [[nodiscard]] DxStateStatus draw_auto(VmwSvgaContext* context);
  [[nodiscard]] DxStateStatus clear_render_target_view(VmwSvgaContext* context, uint32_t id, const uint32_t rgba[4]);
  // `flags`: kClearDepth and / or kClearStencil; `depth` float bits.
  [[nodiscard]] DxStateStatus clear_depth_stencil_view(VmwSvgaContext* context, uint32_t id, uint32_t flags, uint32_t depth, uint32_t stencil);

 private:
  [[nodiscard]] DxStateStatus check_context_locked(const VmwSvgaContext* context) const;
  [[nodiscard]] DxStateStatus check_stage_locked(uint32_t type) const;
  // INVALID or a defined object of `kind`.
  bool binds_locked(const VmwSvgaContext* context, DxObject kind, uint32_t id) const;
  [[nodiscard]] DxStateStatus send_locked(const VmwSvgaContext* context, ConstByteView commands);
  // Takes an id of `kind`, writes the define with `write(writer, id)` and sends it; the id goes back on failure.
  template <class F>
  [[nodiscard]] DxStateStatus define_locked(VmwSvgaContext* context, DxObject kind, uint32_t* id, F&& write);
  template <class F>
  [[nodiscard]] DxStateStatus command_locked(VmwSvgaContext* context, F&& write);
  [[nodiscard]] DxStateStatus destroy_locked(VmwSvgaContext* context, DxObject kind, uint32_t id);

  IVmwSvgaDxSink* dx_;
  VmwSvgaContexts& contexts_;
  mutable kernel::Mutex mutex_;
  ShaderModel model_ = ShaderModel::None;
  uint32_t vertex_buffer_slots_ = 0;
  uint32_t constant_buffer_slots_ = 0;
  uint32_t vertex_input_registers_ = 0;
  bool provoking_vertex_ = false;
  bool logic_blend_ops_ = false;
  bool started_ = false;
};

}  // namespace hardware::vmw_svga
