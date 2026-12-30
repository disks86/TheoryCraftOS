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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Frame.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Depth.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7RectDraw.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;
namespace st = intel_eu::shader_target;

namespace {

namespace L = layout::gen7;
namespace rss = L::render_surface_state;
namespace ms = L::gfx3dstate_multisample;
namespace smask = L::gfx3dstate_sample_mask;
namespace rect = L::gfx3dstate_drawing_rectangle;
namespace prim = L::gfx3dprimitive;
namespace topo = L::gfx3d_prim_topo_type;
namespace comp = L::gfx3d_vertex_component_control;
namespace ve = L::gfx3dstate_vertex_elements;
namespace ves = L::vertex_element_state;
namespace cmpf = L::gfx3d_compare_function;
namespace bf = L::gfx3d_color_buffer_blend_factor;
namespace cps = L::gfx3dstate_constant_ps;
namespace cvs = L::gfx3dstate_constant_vs;

static_assert(rss::kDwords == 8 && ms::kDwords == 4 && smask::kDwords == 2 && rect::kDwords == 4 && prim::kDwords == 7 && ves::kDwords == 2);
static_assert(topo::kTrilist == 4 && comp::kStore0 == 2 && comp::kStoreSrc == 1 && comp::kStore1Fp == 3 && comp::kStoreVid == 5 && comp::kStoreIid == 6);
static_assert(cmpf::kAlways == 0 && cmpf::kLequal == 4 && bf::kOne == 1 && bf::kSrcAlpha == 3 && bf::kInvSrcAlpha == 19 && bf::kZero == 17);
static_assert(rss::kSurfaceType_Surftype2d == 1 && rss::kSurfaceType_SurftypeNull == 7);
static_assert(kFrameTextureBinding == intel_eu::kShaderTextureBindingBase, "the binding table follows the shader back end's numbering");
static_assert(kFrameBytes == (1u << 20) && kFrameDynamicOffset % 4096 == 0 && kFrameSurfaceOffset % 4096 == 0);

constexpr uint32_t kRssBytes = rss::kDwords * 4;
constexpr uint32_t kBindingEntries = kFrameTextureBinding + kFrameMaxTextures;
constexpr uint32_t kMaxElements = 34;   // VERTEX_ELEMENTS: 33 buffers' worth plus the SGV element
constexpr uint32_t kMaxSetupInputs = 16;

constexpr uint32_t dw0(uint32_t header, uint32_t dwords, uint32_t bias) { return header | (dwords - bias); }

uint32_t float_bits(float f) {
  uint32_t u = 0;
  __builtin_memcpy(&u, &f, sizeof u);   // the bit pattern of a float (no aliasing cast)
  return u;
}

[[nodiscard]] bool put(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) { return w.emit(dwords); }

bool stage_uses_textures(const gpu::ShaderMetadata& m) { return m.samplers_used != 0; }

uint32_t textures_needed(const gpu::ShaderMetadata& m) {
  return m.samplers_used == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(m.samplers_used));
}

bool is_system_value(gcn::TgsiSemantic s) { return s == gcn::TgsiSemantic::VertexId || s == gcn::TgsiSemantic::Instance; }

// The VUE slot of the vertex output with this semantic, or kNone.
uint32_t vs_output_slot(const gpu::ShaderMetadata& vs, gcn::TgsiSemantic semantic, uint8_t index) {
  for (uint32_t o = 0; o < vs.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    const gpu::ShaderLink& l = vs.outputs[o];
    if (l.semantic == semantic && l.semantic_index == index && l.location != gpu::ShaderLink::kNoLocation) return l.location;
  }
  return st::kNone;
}

}  // namespace

uint32_t frame_vs_entry_size(const gpu::ShaderMetadata& vs) {
  const uint32_t elements = vs.target[st::kVertexElements], slots = vs.target[st::kVueSlots];
  const uint32_t rows = elements > slots ? elements : slots;   // 16-byte rows
  const uint32_t units = (rows + 3u) / 4u;                     // 64-byte units
  return units == 0 ? 1u : units;
}

MemStatus frame_check_kernels(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps) {
  if (vs.stage != gpu::ShaderBackendStage::Vertex || ps.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] return MemStatus::BadArgument;
  if (vs.target[st::kDispatchSimd] != 4 || ps.target[st::kDispatchSimd] != 16) [[unlikely]] return MemStatus::Unsupported;
  if (vs.target[st::kConstantStart] != 1) [[unlikely]] return MemStatus::Unsupported;   // Gen7 pushes the VS constants from r1
  // The PS payload: the hardware puts the constants at the dispatch GRF start and the setup data right after them.
  if (ps.target[st::kInputStart] != ps.target[st::kConstantStart] + ps.target[st::kConstantRegisters] && ps.target[st::kSetupInputs] != 0)
      [[unlikely]] {
    return MemStatus::Unsupported;
  }
  if (vs.target[st::kVertexElements] > kMaxElements - 1 || ps.target[st::kSetupInputs] > kMaxSetupInputs) [[unlikely]]
    return MemStatus::Unsupported;
  if (vs.target[st::kConstantRegisters] > kFrameMaxConstantBytes / 32u || ps.target[st::kConstantRegisters] > kFrameMaxConstantBytes / 32u) [[unlikely]]
    return MemStatus::Unsupported;
  if (textures_needed(vs) > kFrameMaxTextures || textures_needed(ps) > kFrameMaxTextures) [[unlikely]] return MemStatus::Unsupported;
  // Every fragment input the setup delivers needs its vertex output, or it is a constant 0 (an output the vertex shader does not write).
  for (uint32_t i = 0; i < ps.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& l = ps.inputs[i];
    if (l.location == gpu::ShaderLink::kNoLocation) continue;
    if (l.location >= kMaxSetupInputs) [[unlikely]] return MemStatus::Unsupported;
    const uint32_t slot = vs_output_slot(vs, l.semantic, l.semantic_index);
    if (slot != st::kNone && (slot < 2 || slot - 2 > 31)) [[unlikely]] return MemStatus::Unsupported;
  }
  return MemStatus::Ok;
}

IntelGen7FrameEncoder::IntelGen7FrameEncoder(const Gen7Variant& variant, const Gen7FrameMemory& memory, const Gen7FrameBases& bases,
                                             uint32_t urb_kib)
    : variant_(variant), memory_(memory), bases_(bases), urb_kib_(urb_kib), emitter_(variant, bases.tlb_scratch_ggtt, bases.scratch) {}

bool IntelGen7FrameEncoder::take(uint32_t& used, uint32_t limit, uint32_t bytes, uint32_t alignment, uint32_t* offset) const {
  const uint32_t start = (used + alignment - 1u) & ~(alignment - 1u);
  if (start < used || start > limit || bytes > limit - start) [[unlikely]] return false;
  *offset = start;
  used = start + bytes;
  return true;
}

bool IntelGen7FrameEncoder::put_dwords(ByteView heap, uint32_t offset, ArrayView<const uint32_t> dwords) const {
  ByteView range;
  if (!heap.try_subview(offset, dwords.size() * 4u, &range)) [[unlikely]] return false;
  for (uint32_t i = 0; i < dwords.size(); ++i) {
    const uint32_t d = dwords[i];
    range[i * 4u + 0] = static_cast<uint8_t>(d);
    range[i * 4u + 1] = static_cast<uint8_t>(d >> 8);
    range[i * 4u + 2] = static_cast<uint8_t>(d >> 16);
    range[i * 4u + 3] = static_cast<uint8_t>(d >> 24);
  }
  return true;
}

MemStatus IntelGen7FrameEncoder::render_surface(Heaps& h, uint32_t address, uint32_t width, uint32_t height, uint32_t pitch, uint16_t format,
                                                bool render_target, uint32_t* offset) const {
  if (width == 0 || height == 0 || width > kMaxSurfaceDimension || height > kMaxSurfaceDimension || pitch == 0 || pitch > kMaxSurfacePitch)
      [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (!format_supports(variant_, format, render_target ? formats::kRenderTarget : formats::kSample)) [[unlikely]] return MemStatus::Unsupported;
  uint32_t s[rss::kDwords] = {};
  s[0] = rss::kSurfaceType.place(rss::kSurfaceType_Surftype2d) | rss::kSurfaceFormat.place(format) |
         rss::kSurfaceVerticalAlignment.place(rss::kSurfaceVerticalAlignment_Valign2) |
         rss::kSurfaceHorizontalAlignment.place(rss::kSurfaceHorizontalAlignment_Halign4);
  s[1] = address;
  s[2] = rss::kWidth.place(width - 1u) | rss::kHeight.place(height - 1u);
  s[3] = rss::kSurfacePitch.place(pitch - 1u);
  s[5] = rss::kMocs.place(bases_.mocs);
  // Haswell reads the channels through the shader channel selects: the identity (section 11 "Texture swizzle").
  const Swizzle identity[4] = {Swizzle::Red, Swizzle::Green, Swizzle::Blue, Swizzle::Alpha};
  bool shader_swizzle = false;
  const MemStatus sw = apply_texture_swizzle(variant_, identity, &s[7], &shader_swizzle);
  if (sw != MemStatus::Ok || shader_swizzle) [[unlikely]] return MemStatus::Invalid;
  if (!take(h.surface, kFrameSurfaceBytes, kRssBytes, 32, offset)) [[unlikely]] return MemStatus::NoSpace;
  if (!put_dwords(memory_.surface, *offset, ArrayView<const uint32_t>(s))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::null_surface(Heaps& h, uint32_t* offset) const {
  uint32_t s[rss::kDwords] = {};
  s[0] = rss::kSurfaceType.place(rss::kSurfaceType_SurftypeNull) | rss::kSurfaceFormat.place(frame_format::kB8G8R8A8Unorm);
  if (!take(h.surface, kFrameSurfaceBytes, kRssBytes, 32, offset)) [[unlikely]] return MemStatus::NoSpace;
  if (!put_dwords(memory_.surface, *offset, ArrayView<const uint32_t>(s))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::binding_table(Heaps& h, ArrayView<const Gen7FrameTexture> textures, uint32_t* offset) const {
  if (textures.size() > kFrameMaxTextures) [[unlikely]] return MemStatus::BadArgument;
  uint32_t table[kBindingEntries] = {};
  table[0] = rt_surface_;
  for (uint32_t i = 1; i < kFrameTextureBinding; ++i) table[i] = null_surface_;
  for (uint32_t i = 0; i < textures.size(); ++i) {
    const Gen7FrameTexture& t = textures[i];
    uint32_t at = 0;
    const MemStatus s = render_surface(h, t.address, t.width, t.height, t.pitch, t.format, false, &at);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    table[kFrameTextureBinding + i] = at;
  }
  const uint32_t entries = kFrameTextureBinding + static_cast<uint32_t>(textures.size());
  if (!take(h.surface, kFrameSurfaceBytes, entries * 4u, 32, offset)) [[unlikely]] return MemStatus::NoSpace;
  if (!put_dwords(memory_.surface, *offset, ArrayView<const uint32_t>(table, entries))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::commit(intel_mem::IntelMemCommandWriter& w, const Heaps& h, const IntelGen7PipeControl& counter) {
  // Every step ends on an even dword of the batch, so that the end of the batch (which pads its own commands to an even count) makes
  // the whole batch an even number of dwords long.
  if (!w.ok() || ((used_ + w.count()) % 2 != 0 && !w.emit(intel_mem::cmd::kMiNoop))) [[unlikely]] return MemStatus::NoSpace;
  used_ += static_cast<uint32_t>(w.count());
  surface_used_ = h.surface;
  dynamic_used_ = h.dynamic;
  emitter_.pipe_control() = counter;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::begin(uint32_t vs_entry_size) {
  if (begun_) [[unlikely]] return MemStatus::Busy;
  if (memory_.batch.size() < kFrameBatchBytes / 4u || memory_.surface.size() < kFrameSurfaceBytes || memory_.dynamic.size() < kFrameDynamicBytes ||
      (memory_.gpu & 4095u) != 0 || memory_.gpu > UINT32_MAX - kFrameBytes) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (vs_entry_size == 0 || vs_entry_size > kUrbMaxEntrySize) [[unlikely]] return MemStatus::BadArgument;
  if ((bases_.instruction & 4095u) != 0 || (bases_.instruction_bytes & 4095u) != 0 || bases_.instruction_bytes == 0 ||
      (bases_.general & 4095u) != 0 || (bases_.general_bytes & 4095u) != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  IntelGen7StateEmitter saved = emitter_;
  emitter_.restart();
  intel_mem::IntelMemCommandWriter w{memory_.batch};
  MemStatus s = emitter_.pipeline_select(w, Pipeline::ThreeD);
  BaseAddresses b;
  b.general = StateBase{bases_.general, bases_.mocs, true};
  b.surface = StateBase{memory_.gpu + kFrameSurfaceOffset, bases_.mocs, true};
  b.dynamic = StateBase{memory_.gpu + kFrameDynamicOffset, bases_.mocs, true};
  b.indirect = StateBase{0, bases_.mocs, true};
  b.instruction = StateBase{bases_.instruction, bases_.mocs, true};
  b.general_bound = StateBound{bases_.general == 0 ? 0u : bases_.general + bases_.general_bytes, bases_.general != 0};
  b.dynamic_bound = StateBound{memory_.gpu + kFrameDynamicOffset + kFrameDynamicBytes, true};
  b.instruction_bound = StateBound{bases_.instruction + bases_.instruction_bytes, true};
  b.stateless_mocs = bases_.mocs;
  if (s == MemStatus::Ok) s = emitter_.state_base_address(w, b);
  UrbRequest request;
  request.entry_size[kUrbVs] = static_cast<uint16_t>(vs_entry_size);
  request.urb_kib = urb_kib_;
  UrbAllocation urb;
  if (s == MemStatus::Ok) s = allocate_urb(variant_, request, &urb);
  if (s == MemStatus::Ok) s = emit_urb(w, emitter_.pipe_control(), variant_, urb, bases_.scratch);
  if (s == MemStatus::Ok) s = emitter_.push_constants(w, default_push_constants(variant_));
  if (s == MemStatus::Ok && w.count() % 2 != 0 && !w.emit(intel_mem::cmd::kMiNoop)) [[unlikely]] s = MemStatus::NoSpace;   // (see commit())
  if (s != MemStatus::Ok || !w.ok()) [[unlikely]] {
    emitter_ = saved;
    return s != MemStatus::Ok ? s : MemStatus::NoSpace;
  }
  used_ = static_cast<uint32_t>(w.count());
  begun_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::begin_pass(const Gen7FramePass& pass, const Gen7FrameKernel& clear) {
  if (!begun_ || finished_) [[unlikely]] return MemStatus::NotReady;
  if (pass.width == 0 || pass.height == 0 || pass.width > kMaxSurfaceDimension || pass.height > kMaxSurfaceDimension) [[unlikely]]
    return MemStatus::BadArgument;
  if ((pass.depth_address != 0) != (pass.depth_layout != nullptr)) [[unlikely]] return MemStatus::BadArgument;
  const bool clear_color = pass.clear_color && pass.color.address != 0, clear_depth = pass.clear_depth && pass.depth_address != 0;
  if ((clear_color || clear_depth) && (clear.offset == 0 || clear.metadata == nullptr)) [[unlikely]] return MemStatus::BadArgument;

  Heaps h{surface_used_, dynamic_used_};
  IntelGen7PipeControl counter = emitter_.pipe_control();
  intel_mem::IntelMemCommandWriter w{memory_.batch.subview(used_)};
  uint32_t rt = 0, nul = 0;
  MemStatus s = null_surface(h, &nul);
  if (s == MemStatus::Ok) {
    s = pass.color.address != 0 ? render_surface(h, pass.color.address, pass.width, pass.height, pass.color.pitch, pass.color.format, true, &rt)
                                : MemStatus::Ok;
    if (pass.color.address == 0) rt = nul;
  }
  // The depth binding group (a null depth buffer when the pass has none).
  DepthView view;
  view.width = pass.width;
  view.height = pass.height;
  DepthBuffer depth;
  if (pass.depth_address != 0) {
    depth.present = true;
    depth.address = pass.depth_address;
    depth.layout = pass.depth_layout;
    depth.format = DepthFormat::D32Float;
    depth.mocs = bases_.mocs;
  }
  DepthClearValue value;
  if (clear_depth) value = DepthClearValue{depth_clear_value(DepthFormat::D32Float, pass.clear_depth_bits), true};
  if (s == MemStatus::Ok) s = emit_depth_binding(w, counter, variant_, view, depth, StencilBuffer{}, value);

  if (s == MemStatus::Ok && (clear_color || clear_depth)) {
    // The clear: one rectangle over the pass with the constant-colour kernel.
    uint32_t table_at = 0, constants_at = 0, ds_at = 0, cc_at = 0, blend_at = 0;
    uint32_t table[1] = {rt};
    uint32_t constants[8] = {pass.clear_rgba[0], pass.clear_rgba[1], pass.clear_rgba[2], pass.clear_rgba[3], 0, 0, 0, 0};
    DepthStencil dss;
    dss.depth_test = clear_depth;
    dss.depth_function = cmpf::kAlways;
    dss.depth_write = clear_depth;
    BlendEntry blend;
    blend.write_disable = clear_color ? 0u : 0xfu;
    uint32_t ds_words[kDepthStencilDwords], cc_words[kColorCalcDwords], blend_words[kBlendEntryDwords];
    s = encode_depth_stencil(dss, ds_words);
    if (s == MemStatus::Ok) s = encode_color_calc(ColorCalc{}, cc_words);
    if (s == MemStatus::Ok) s = encode_blend_entry(blend, blend_words);
    bool ok = s == MemStatus::Ok && take(h.surface, kFrameSurfaceBytes, 32, 32, &table_at) &&
              put_dwords(memory_.surface, table_at, ArrayView<const uint32_t>(table)) &&
              take(h.dynamic, kFrameDynamicBytes, 32, 32, &constants_at) && put_dwords(memory_.dynamic, constants_at, ArrayView<const uint32_t>(constants)) &&
              take(h.dynamic, kFrameDynamicBytes, 64, 64, &ds_at) && put_dwords(memory_.dynamic, ds_at, ArrayView<const uint32_t>(ds_words)) &&
              take(h.dynamic, kFrameDynamicBytes, 64, 64, &cc_at) && put_dwords(memory_.dynamic, cc_at, ArrayView<const uint32_t>(cc_words)) &&
              take(h.dynamic, kFrameDynamicBytes, 64, 64, &blend_at) && put_dwords(memory_.dynamic, blend_at, ArrayView<const uint32_t>(blend_words));
    if (s == MemStatus::Ok && !ok) [[unlikely]] s = MemStatus::NoSpace;
    if (s == MemStatus::Ok) {
      uint32_t vertices[kRectVertexDwords];
      rect_vertices(0, 0, pass.width, pass.height, pass.clear_depth_bits, vertices);
      uint32_t vertex_at = 0;
      const uint32_t vertex_bytes = rect_vertex_allocation(variant_);
      if (!take(h.dynamic, kFrameDynamicBytes, vertex_bytes, 64, &vertex_at) ||
          !put_dwords(memory_.dynamic, vertex_at, ArrayView<const uint32_t>(vertices))) [[unlikely]] {
        s = MemStatus::NoSpace;
      }
      RectDraw d;
      d.x0 = 0, d.y0 = 0, d.x1 = pass.width, d.y1 = pass.height;
      d.vertex_address = memory_.gpu + kFrameDynamicOffset + vertex_at;
      d.vertex_mocs = bases_.mocs;
      d.depth_stencil_state = ds_at, d.color_calc_state = cc_at, d.blend_state = blend_at;
      d.sf_depth_format = pass.depth_address != 0 ? DepthFormat::D32Float : DepthFormat::D16Unorm;
      d.ps_kernel = clear.offset;
      d.ps_binding_table = table_at;
      d.ps_binding_entries = 1;
      d.ps_grf_start = clear.metadata->target[st::kConstantStart];
      d.ps_constants = ConstantRange{memory_.gpu + kFrameDynamicOffset + constants_at, 1};
      d.constant_mocs = bases_.mocs;
      if (s == MemStatus::Ok) s = emit_rect_draw(w, counter, variant_, bases_.scratch, d);
    }
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(w, h, counter);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pass_ = pass;
  rt_surface_ = rt;
  null_surface_ = nul;
  in_pass_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::draw(const Gen7FrameDraw& d) {
  if (!in_pass_ || finished_) [[unlikely]] return MemStatus::NotReady;
  if (d.vs.offset == 0 || d.ps.offset == 0 || d.vs.metadata == nullptr || d.ps.metadata == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (((d.vs.offset | d.ps.offset) & 63u) != 0) [[unlikely]] return MemStatus::BadArgument;
  const gpu::ShaderMetadata& vm = *d.vs.metadata;
  const gpu::ShaderMetadata& pm = *d.ps.metadata;
  {
    const MemStatus k = frame_check_kernels(vm, pm);
    if (k != MemStatus::Ok) [[unlikely]] return k;
  }
  if (d.attributes.size() > kFrameMaxAttributes || d.textures.size() < textures_needed(vm) || d.textures.size() < textures_needed(pm) ||
      d.textures.size() > kFrameMaxTextures || d.constants.size() > kFrameMaxConstantBytes || d.constants.size() % 16 != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (d.scissor_x1 > pass_.width || d.scissor_y1 > pass_.height) [[unlikely]] return MemStatus::BadArgument;
  // Nothing to draw: no vertices, no instances, or an empty scissor (no command is written).
  if (d.count == 0 || d.instances == 0 || d.scissor_x0 >= d.scissor_x1 || d.scissor_y0 >= d.scissor_y1) return MemStatus::Ok;
  // An empty viewport (NaN included) draws nothing; a negative height flips the picture (Vulkan's negative viewport height).
  if (!(d.viewport.width > 0.0f) || !(d.viewport.height > 0.0f || d.viewport.height < 0.0f)) return MemStatus::Ok;

  Heaps h{surface_used_, dynamic_used_};
  IntelGen7PipeControl counter = emitter_.pipe_control();
  intel_mem::IntelMemCommandWriter w{memory_.batch.subview(used_)};
  const uint32_t dyn_base = memory_.gpu + kFrameDynamicOffset;

  // --- Dynamic state ---
  uint32_t sf_clip_at = 0, cc_vp_at = 0, scissor_at = 0, blend_at = 0, ds_at = 0, cc_at = 0, sampler_at = 0, table_at = 0;
  SfClipViewport vp;
  const float hw = d.viewport.width * 0.5f, hh = d.viewport.height * 0.5f;   // (hh < 0: flipped)
  vp.m00 = float_bits(hw);
  vp.m11 = float_bits(hh);   // +Y down: NDC -1 is the viewport's top row
  vp.m22 = float_bits(d.viewport.max_depth - d.viewport.min_depth);
  vp.m30 = float_bits(d.viewport.x + hw);
  vp.m31 = float_bits(d.viewport.y + hh);
  vp.m32 = float_bits(d.viewport.min_depth);
  // No guardband test (the clipper clips to the viewport, CLIP below): the guardband values are the viewport itself.
  vp.guardband_x_min = vp.guardband_y_min = float_bits(-1.0f);
  vp.guardband_x_max = vp.guardband_y_max = float_bits(1.0f);
  uint32_t vp_words[kSfClipViewportDwords], cc_vp_words[kCcViewportDwords], scissor_words[kScissorDwords];
  encode_sf_clip_viewport(vp, vp_words);
  const float zmin = d.viewport.min_depth < d.viewport.max_depth ? d.viewport.min_depth : d.viewport.max_depth;
  const float zmax = d.viewport.min_depth < d.viewport.max_depth ? d.viewport.max_depth : d.viewport.min_depth;
  encode_cc_viewport(float_bits(zmin), float_bits(zmax), cc_vp_words);
  MemStatus s = encode_scissor(d.scissor_x0, d.scissor_y0, d.scissor_x1 - 1u, d.scissor_y1 - 1u, scissor_words);
  BlendEntry blend;
  blend.blend = d.blend;
  blend.independent_alpha = true;
  blend.src_color = bf::kSrcAlpha, blend.dst_color = bf::kInvSrcAlpha;   // source over destination
  blend.src_alpha = bf::kOne, blend.dst_alpha = bf::kInvSrcAlpha;
  blend.pre_blend_clamp = blend.post_blend_clamp = true;   // UNORM targets
  uint32_t blend_words[kBlendEntryDwords], ds_words[kDepthStencilDwords], cc_words[kColorCalcDwords];
  if (s == MemStatus::Ok) s = encode_blend_entry(blend, blend_words);
  DepthStencil dss;
  dss.depth_test = pass_.depth_address != 0 && (d.depth_test || d.depth_write);
  dss.depth_function = d.depth_test ? cmpf::kLequal : cmpf::kAlways;   // a write without the test writes every fragment's depth
  dss.depth_write = pass_.depth_address != 0 && d.depth_write;
  if (s == MemStatus::Ok) s = encode_depth_stencil(dss, ds_words);
  if (s == MemStatus::Ok) s = encode_color_calc(ColorCalc{}, cc_words);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  bool ok = take(h.dynamic, kFrameDynamicBytes, kSfClipViewportDwords * 4, 64, &sf_clip_at) &&
            put_dwords(memory_.dynamic, sf_clip_at, ArrayView<const uint32_t>(vp_words)) &&
            take(h.dynamic, kFrameDynamicBytes, kCcViewportDwords * 4, 32, &cc_vp_at) &&
            put_dwords(memory_.dynamic, cc_vp_at, ArrayView<const uint32_t>(cc_vp_words)) &&
            take(h.dynamic, kFrameDynamicBytes, kScissorDwords * 4, 32, &scissor_at) &&
            put_dwords(memory_.dynamic, scissor_at, ArrayView<const uint32_t>(scissor_words)) &&
            take(h.dynamic, kFrameDynamicBytes, 64, 64, &blend_at) && put_dwords(memory_.dynamic, blend_at, ArrayView<const uint32_t>(blend_words)) &&
            take(h.dynamic, kFrameDynamicBytes, 64, 64, &ds_at) && put_dwords(memory_.dynamic, ds_at, ArrayView<const uint32_t>(ds_words)) &&
            take(h.dynamic, kFrameDynamicBytes, 64, 64, &cc_at) && put_dwords(memory_.dynamic, cc_at, ArrayView<const uint32_t>(cc_words));
  if (!ok) [[unlikely]] return MemStatus::NoSpace;

  // Push constants: one block both stages read from its start, each its own read length (32-byte registers).
  const uint32_t vs_regs = vm.target[st::kConstantRegisters], ps_regs = pm.target[st::kConstantRegisters];
  const uint32_t regs = vs_regs > ps_regs ? vs_regs : ps_regs;
  uint32_t constants_at = 0;
  if (regs != 0) {
    if (!take(h.dynamic, kFrameDynamicBytes, regs * 32u, 32, &constants_at)) [[unlikely]] return MemStatus::NoSpace;
    ByteView block;
    if (!memory_.dynamic.try_subview(constants_at, regs * 32u, &block)) [[unlikely]] return MemStatus::NoSpace;
    block.fill(0);
    const uint32_t n = d.constants.size() < block.size() ? static_cast<uint32_t>(d.constants.size()) : static_cast<uint32_t>(block.size());
    if (n != 0 && !block.first(n).copy_from(d.constants.first(n))) [[unlikely]] return MemStatus::NoSpace;
  }

  // Samplers (both stages share units 0 .. n-1) and their border colours.
  const uint32_t units = static_cast<uint32_t>(d.textures.size());
  if (units != 0) {
    uint32_t words[kFrameMaxTextures * 4] = {};
    for (uint32_t i = 0; i < units; ++i) {
      SamplerDesc sd = d.textures[i].sampler;
      BorderColor border;
      for (uint32_t c = 0; c < 4; ++c) border.rgba[c] = d.textures[i].border_rgba[c];
      uint32_t border_words[kBorderColorMaxDwords] = {}, border_dwords = 0;
      s = encode_border_color(variant_, border, border_words, &border_dwords);
      uint32_t border_at = 0;
      if (s != MemStatus::Ok) [[unlikely]] return s;
      if (!take(h.dynamic, kFrameDynamicBytes, border_dwords * 4u, border_color_alignment(variant_, false), &border_at) ||
          !put_dwords(memory_.dynamic, border_at, ArrayView<const uint32_t>(border_words, border_dwords))) [[unlikely]] {
        return MemStatus::NoSpace;
      }
      sd.border_color = border_at;
      uint32_t one[4];
      s = encode_sampler(variant_, sd, one);
      if (s != MemStatus::Ok) [[unlikely]] return s;
      for (uint32_t k = 0; k < 4; ++k) words[i * 4 + k] = one[k];
    }
    if (!take(h.dynamic, kFrameDynamicBytes, units * 16u, 32, &sampler_at) ||
        !put_dwords(memory_.dynamic, sampler_at, ArrayView<const uint32_t>(words, units * 4u))) [[unlikely]] {
      return MemStatus::NoSpace;
    }
  }
  s = binding_table(h, d.textures, &table_at);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t binding_entries = kFrameTextureBinding + units;

  // --- Vertex input ---
  // Vertex buffers: slot 0 per vertex, then one per (per-instance, step rate) the attributes use; a step rate of 0 is a buffer of pitch
  // 0 at the first instance's element.
  VertexBuffer buffers[kFrameMaxAttributes + 1];
  uint32_t buffer_count = 0;
  const bool have_vertices = d.vertex_bytes != 0;
  buffers[buffer_count++] = have_vertices ? VertexBuffer{0, d.vertex_address, d.vertex_bytes, d.stride, false, 0, false, bases_.mocs}
                                          : VertexBuffer{0, 0, 0, 0, false, 0, true, bases_.mocs};
  uint32_t buffer_of[kFrameMaxAttributes] = {};
  for (uint32_t a = 0; a < d.attributes.size(); ++a) {
    const Gen7FrameAttribute& attr = d.attributes[a];
    if (!have_vertices) [[unlikely]] return MemStatus::BadArgument;
    if (!attr.per_instance) continue;
    VertexBuffer want{0, d.vertex_address, d.vertex_bytes, d.stride, true, attr.step_rate, false, bases_.mocs};
    if (attr.step_rate == 0) {
      const uint64_t at = uint64_t{d.first_instance} * d.stride;
      if (at >= d.vertex_bytes) [[unlikely]] return MemStatus::BadArgument;
      want = VertexBuffer{0, d.vertex_address + static_cast<uint32_t>(at), d.vertex_bytes - static_cast<uint32_t>(at), 0, false, 0, false, bases_.mocs};
    }
    uint32_t found = 0;
    for (uint32_t b = 1; b < buffer_count && found == 0; ++b)
      if (buffers[b].per_instance == want.per_instance && buffers[b].step_rate == want.step_rate && buffers[b].pitch == want.pitch &&
          buffers[b].address == want.address)
        found = b;
    if (found == 0) {
      found = buffer_count;
      want.index = buffer_count;
      buffers[buffer_count++] = want;
    }
    buffer_of[a] = found;
  }
  // Elements in the vertex shader's element order; an input without an attribute reads (0, 0, 0, 1); the SGV element carries the vertex
  // and instance IDs.
  const uint32_t elements = vm.target[st::kVertexElements];
  uint32_t element_words[kMaxElements * 2] = {};
  bool element_set[kMaxElements] = {};
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& l = vm.inputs[i];
    if (l.location == gpu::ShaderLink::kNoLocation || is_system_value(l.semantic) || l.location >= elements) continue;
    const Gen7FrameAttribute* attr = nullptr;
    uint32_t which = 0;
    for (uint32_t a = 0; a < d.attributes.size(); ++a)
      if (d.attributes[a].location == i) attr = &d.attributes[a], which = a;
    uint32_t pair[2] = {};
    if (attr != nullptr) {
      VertexFetch fetch;
      s = encode_vertex_element(variant_, VertexElement{buffer_of[which], attr->offset, attr->format, false}, pair, &fetch);
      if (s != MemStatus::Ok) [[unlikely]] return s;
      if (fetch.fixup != VertexFixup::None || fetch.swap_red_blue) [[unlikely]] return MemStatus::Unsupported;   // only float formats
    } else {
      pair[0] = ves::kVertexBufferIndex.place(0) | ves::kValid.place(1) | ves::kSourceElementFormat.place(frame_format::kR32G32B32A32Float);
      pair[1] = ves::kComponent0Control.place(comp::kStore0) | ves::kComponent1Control.place(comp::kStore0) |
                ves::kComponent2Control.place(comp::kStore0) | ves::kComponent3Control.place(comp::kStore1Fp);
    }
    element_words[l.location * 2] = pair[0];
    element_words[l.location * 2 + 1] = pair[1];
    element_set[l.location] = true;
  }
  const uint32_t sgv = vm.target[st::kSgvElement];
  if (sgv != st::kNone) {
    if (sgv >= elements) [[unlikely]] return MemStatus::Invalid;
    const uint32_t vid = vm.target[st::kVertexIdComponent], iid = vm.target[st::kInstanceIdComponent];
    const layout::Field controls[4] = {ves::kComponent0Control, ves::kComponent1Control, ves::kComponent2Control, ves::kComponent3Control};
    uint32_t c1 = 0;
    for (uint32_t c = 0; c < 4; ++c) c1 |= controls[c].place(c == vid ? comp::kStoreVid : c == iid ? comp::kStoreIid : comp::kStore0);
    element_words[sgv * 2] = ves::kVertexBufferIndex.place(0) | ves::kValid.place(1) | ves::kSourceElementFormat.place(frame_format::kR32G32B32A32Float);
    element_words[sgv * 2 + 1] = c1;
    element_set[sgv] = true;
  }
  const uint32_t emitted_elements = elements == 0 ? 1u : elements;   // VERTEX_ELEMENTS takes at least one element
  for (uint32_t e = 0; e < emitted_elements; ++e) {
    if (element_set[e]) continue;
    element_words[e * 2] = ves::kVertexBufferIndex.place(0) | ves::kValid.place(1) | ves::kSourceElementFormat.place(frame_format::kR32G32B32A32Float);
    element_words[e * 2 + 1] = ves::kComponent0Control.place(comp::kStore0) | ves::kComponent1Control.place(comp::kStore0) |
                               ves::kComponent2Control.place(comp::kStore0) | ves::kComponent3Control.place(comp::kStore1Fp);
  }

  // --- Stage state ---
  VsState vs;
  vs.enable = true;
  vs.program.kernel = d.vs.offset;
  vs.program.binding_table_entries = stage_uses_textures(vm) ? binding_entries : 0;
  vs.program.samplers = stage_uses_textures(vm) ? units : 0;
  vs.program.scratch_bytes = d.vs.scratch_bytes;
  vs.program.scratch_base = d.vs.scratch_bytes != 0 ? d.vs.scratch_offset : 0;
  vs.urb.grf_start = vm.target[st::kInputStart];
  vs.urb.offset = 0;
  vs.urb.length = (emitted_elements + 1u) / 2u;
  uint32_t vs_cmd[kVsDwords], hs_cmd[kHsDwords], te_cmd[kTeDwords], ds_cmd[kDsDwords], gs_cmd[kGsDwords], so_cmd[kStreamOutDwords];
  s = encode_vs(variant_, vs, vs_cmd);
  if (s == MemStatus::Ok) s = encode_hs(variant_, HsState{}, hs_cmd);
  if (s == MemStatus::Ok) s = encode_te(TeState{}, te_cmd);
  if (s == MemStatus::Ok) s = encode_ds(variant_, DsState{}, ds_cmd);
  if (s == MemStatus::Ok) s = encode_gs(variant_, GsState{}, gs_cmd);
  if (s == MemStatus::Ok) s = encode_streamout(StreamOutState{}, so_cmd);

  ClipState clip;
  clip.enable = true;
  clip.mode = ClipMode::Normal;
  clip.api_d3d = true;                 // clip-space depth 0 .. w
  clip.front_ccw = d.front_ccw;
  clip.viewport_xy_test = true;
  clip.viewport_z_test = true;
  uint32_t clip_cmd[kClipDwords];
  if (s == MemStatus::Ok) s = encode_clip(clip, clip_cmd);

  SfState sf;
  sf.front_ccw = d.front_ccw;
  sf.viewport_transform = true;
  sf.depth_format = pass_.depth_address != 0 ? DepthFormat::D32Float : DepthFormat::D16Unorm;
  sf.scissor = true;
  sf.cull = d.cull;
  uint32_t sf_cmd[kSfDwords];
  if (s == MemStatus::Ok) s = encode_sf(variant_, sf, sf_cmd);

  // The setup: fragment input k (location k) from the vertex output of its semantic, VUE slot 2 + source.
  SbeState sbe;
  sbe.attributes = pm.target[st::kSetupInputs];
  sbe.swizzle_enable = true;
  uint32_t highest = 0;
  for (uint32_t i = 0; i < pm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& l = pm.inputs[i];
    if (l.location == gpu::ShaderLink::kNoLocation || l.location >= kSbeOverrides) continue;
    const uint32_t slot = vs_output_slot(vm, l.semantic, l.semantic_index);
    SbeAttribute& o = sbe.overrides[l.location];
    if (slot == st::kNone) {
      o.constant_source = 0;   // (0, 0, 0, 0)
      o.override_mask = 0xf;
    } else {
      o.source = slot - 2u;
      highest = o.source > highest ? o.source : highest;
    }
    if (l.flat) sbe.constant_interpolation |= 1u << l.location;
  }
  sbe.urb.offset = 1;   // past the header and the position (two 16-byte slots per 256-bit row)
  sbe.urb.length = highest / 2u + 1u;
  uint32_t sbe_cmd[kSbeDwords];
  if (s == MemStatus::Ok) s = encode_sbe(sbe, sbe_cmd);

  WmState wm;
  wm.thread_dispatch = true;
  wm.barycentric_modes = pm.target[st::kBarycentricModes];
  wm.uses_source_depth = pm.target[st::kSourceDepth] != 0;
  wm.uses_source_w = pm.target[st::kSourceW] != 0;
  wm.kills_pixel = pm.target[st::kKills] != 0;
  wm.computed_depth = pm.target[st::kComputedDepth] != 0 ? ComputedDepth::On : ComputedDepth::Off;
  uint32_t wm_cmd[kWmDwords];
  if (s == MemStatus::Ok) s = encode_wm(variant_, wm, wm_cmd);

  PsState ps;
  ps.program.kernel = d.ps.offset;
  ps.program.binding_table_entries = binding_entries;
  ps.program.samplers = stage_uses_textures(pm) ? units : 0;
  ps.program.scratch_bytes = d.ps.scratch_bytes;
  ps.program.scratch_base = d.ps.scratch_bytes != 0 ? d.ps.scratch_offset : 0;
  ps.dispatch16 = true;   // kernel start pointer 0 is the SIMD16 kernel when only 16-pixel dispatch is on
  ps.grf_start[0] = pm.target[st::kConstantStart];
  ps.attributes = pm.target[st::kSetupInputs] != 0;
  ps.push_constants = ps_regs != 0;
  uint32_t ps_cmd[kPsDwords];
  if (s == MemStatus::Ok) s = encode_ps(variant_, ps, ps_cmd);

  uint32_t constant_vs[kConstantDwords] = {}, constant_ps[kConstantDwords] = {};
  const ConstantRange vs_range{dyn_base + constants_at, vs_regs}, ps_range{dyn_base + constants_at, ps_regs};
  if (s == MemStatus::Ok)
    s = encode_constant_command(variant_, Stage::Vs, ArrayView<const ConstantRange>(&vs_range, vs_regs != 0 ? 1u : 0u), bases_.mocs, constant_vs);
  if (s == MemStatus::Ok)
    s = encode_constant_command(variant_, Stage::Ps, ArrayView<const ConstantRange>(&ps_range, ps_regs != 0 ? 1u : 0u), bases_.mocs, constant_ps);
  uint32_t bt_vs[kPointerDwords], bt_ps[kPointerDwords], sp_vs[kPointerDwords], sp_ps[kPointerDwords];
  uint32_t p_sf[kPointerDwords], p_cc[kPointerDwords], p_sc[kPointerDwords], p_bl[kPointerDwords], p_ds[kPointerDwords], p_ccs[kPointerDwords];
  if (s == MemStatus::Ok) s = encode_binding_table_pointer(Stage::Vs, table_at, bt_vs);
  if (s == MemStatus::Ok) s = encode_binding_table_pointer(Stage::Ps, table_at, bt_ps);
  if (s == MemStatus::Ok) s = encode_sampler_state_pointer(Stage::Vs, sampler_at, sp_vs);
  if (s == MemStatus::Ok) s = encode_sampler_state_pointer(Stage::Ps, sampler_at, sp_ps);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::SfClipViewport, sf_clip_at, p_sf);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::CcViewport, cc_vp_at, p_cc);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::Scissor, scissor_at, p_sc);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::Blend, blend_at, p_bl);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::DepthStencil, ds_at, p_ds);
  if (s == MemStatus::Ok) s = encode_state_pointer(StatePointer::ColorCalc, cc_at, p_ccs);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // --- Commands ---
  // The Ivy Bridge PIPE_CONTROL before 3DSTATE_CONSTANT_VS and before 3DSTATE_VS (section 11, URB allocation).
  s = emit_vs_state_workaround(w, counter, variant_, bases_.scratch);
  ok = s == MemStatus::Ok && put(w, ArrayView<const uint32_t>(constant_vs));
  if (ok) s = emit_vs_state_workaround(w, counter, variant_, bases_.scratch);
  ok = ok && s == MemStatus::Ok && put(w, ArrayView<const uint32_t>(vs_cmd)) && put(w, ArrayView<const uint32_t>(hs_cmd)) &&
       put(w, ArrayView<const uint32_t>(te_cmd)) && put(w, ArrayView<const uint32_t>(ds_cmd)) && put(w, ArrayView<const uint32_t>(gs_cmd)) &&
       put(w, ArrayView<const uint32_t>(so_cmd)) && put(w, ArrayView<const uint32_t>(clip_cmd)) && put(w, ArrayView<const uint32_t>(sf_cmd)) &&
       put(w, ArrayView<const uint32_t>(sbe_cmd)) && put(w, ArrayView<const uint32_t>(wm_cmd)) && put(w, ArrayView<const uint32_t>(ps_cmd)) &&
       put(w, ArrayView<const uint32_t>(constant_ps));
  if (ok && stage_uses_textures(vm)) ok = put(w, ArrayView<const uint32_t>(bt_vs)) && put(w, ArrayView<const uint32_t>(sp_vs));
  ok = ok && put(w, ArrayView<const uint32_t>(bt_ps));
  if (ok && units != 0) ok = put(w, ArrayView<const uint32_t>(sp_ps));
  const uint32_t ms_cmd[ms::kDwords] = {dw0(ms::kHeader, ms::kDwords, ms::kBias), ms::kNumberOfMultisamples.place(0), 0, 0};
  const uint32_t mask_cmd[smask::kDwords] = {dw0(smask::kHeader, smask::kDwords, smask::kBias), smask::kSampleMask.place(1)};
  const uint32_t rect_cmd[rect::kDwords] = {
      dw0(rect::kHeader, rect::kDwords, rect::kBias), 0,
      rect::kClippedDrawingRectangleXMax.place(pass_.width - 1u) | rect::kClippedDrawingRectangleYMax.place(pass_.height - 1u), 0};
  ok = ok && put(w, ArrayView<const uint32_t>(ms_cmd)) && put(w, ArrayView<const uint32_t>(mask_cmd)) && put(w, ArrayView<const uint32_t>(p_sf)) &&
       put(w, ArrayView<const uint32_t>(p_cc)) && put(w, ArrayView<const uint32_t>(p_sc)) && put(w, ArrayView<const uint32_t>(p_bl)) &&
       put(w, ArrayView<const uint32_t>(p_ds)) && put(w, ArrayView<const uint32_t>(p_ccs)) && put(w, ArrayView<const uint32_t>(rect_cmd));
  if (!ok) [[unlikely]] return s != MemStatus::Ok ? s : MemStatus::NoSpace;
  s = emit_vertex_buffers(w, ArrayView<const VertexBuffer>(buffers, buffer_count));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  ok = w.emit(dw0(ve::kHeader, 1u + 2u * emitted_elements, ve::kBias)) && put(w, ArrayView<const uint32_t>(element_words, emitted_elements * 2u));
  if (!ok) [[unlikely]] return MemStatus::NoSpace;
  if (d.indexed) {
    bool software_restart = false;
    s = emit_index_buffer(w, variant_, IndexBuffer{d.index_address, d.index_bytes, d.index_format, bases_.mocs}, PrimitiveRestart{}, &software_restart);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  const uint32_t prim_cmd[prim::kDwords] = {
      dw0(prim::kHeader, prim::kDwords, prim::kBias),
      prim::kPrimitiveTopologyType.place(topo::kTrilist) |
          prim::kVertexAccessType.place(d.indexed ? prim::kVertexAccessType_Random : prim::kVertexAccessType_Sequential),
      d.count, d.first, d.instances, d.first_instance, static_cast<uint32_t>(d.indexed ? d.base_vertex : 0)};
  if (!put(w, ArrayView<const uint32_t>(prim_cmd))) [[unlikely]] return MemStatus::NoSpace;
  const MemStatus c = commit(w, h, counter);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  ++draws_;
  return MemStatus::Ok;
}

MemStatus IntelGen7FrameEncoder::finish(uint32_t* bytes) {
  if (!begun_ || finished_) [[unlikely]] return MemStatus::NotReady;
  Heaps h{surface_used_, dynamic_used_};
  IntelGen7PipeControl counter = emitter_.pipe_control();
  intel_mem::IntelMemCommandWriter w{memory_.batch.subview(used_)};
  // The rendering reaches memory before the CPU or the display reads it.
  MemStatus s = counter.emit(w, PipeControlRequest{pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kCsStall});
  uint32_t cc_at = 0;
  if (s == MemStatus::Ok && variant_.hsw()) {
    // Haswell's end-of-batch workaround needs a valid COLOR_CALC_STATE.
    uint32_t cc_words[kColorCalcDwords];
    s = encode_color_calc(ColorCalc{}, cc_words);
    if (s == MemStatus::Ok && (!take(h.dynamic, kFrameDynamicBytes, 64, 64, &cc_at) ||
                               !put_dwords(memory_.dynamic, cc_at, ArrayView<const uint32_t>(cc_words)))) [[unlikely]] {
      s = MemStatus::NoSpace;
    }
  }
  if (s == MemStatus::Ok) s = emit_end_of_batch(w, counter, variant_, cc_at);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(w, h, counter);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  finished_ = true;
  in_pass_ = false;
  *bytes = used_ * 4u;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
