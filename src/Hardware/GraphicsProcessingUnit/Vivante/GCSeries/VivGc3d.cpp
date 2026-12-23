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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

// The context initialisation's UNK values (vendor register traces; meaning unknown, section 11).
constexpr uint32_t kWClipLimit = 0x34000001;
constexpr uint32_t kViewportUnk00a80 = 0x38A01404;
constexpr uint32_t kViewportUnk00a84 = 0x46000000;   // 8192.0
constexpr uint32_t kHdepthControlInit = 0x00007000;
constexpr uint32_t kHalti1Unk00884 = 0x00000808;
constexpr uint32_t kHalti3Unk0103c = 0x76543210;
constexpr uint32_t kHalti5Unk007d8 = 2;
constexpr uint32_t kVsSamplerBaseSplit = 0x20;
constexpr uint32_t kBugFixes18Value = 0x6;
constexpr uint32_t kIcacheInvalidateAll = 0x1F;      // UNK0..UNK4

// The scissor and clip margins (status file, gap list: not in the document, Mesa's values).
constexpr uint32_t kScissorMarginRight = 0x1119, kScissorMarginBottom = 0x1111;
constexpr uint32_t kClipMarginRight = 0xFFFF, kClipMarginBottom = 0xFFFF;
constexpr uint32_t kMaxCoordinate = 0x7FFF;

// 1 / (2^bits - 1): the minimum resolvable difference of a 16- and a 24-bit depth buffer.
constexpr uint32_t kDepthMrd16 = 0x37800080, kDepthMrd24 = 0x33800001;

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

// The vertex streams a core can address.
uint32_t stream_limit(const VivGc3dCaps& caps) {
  const uint32_t streams = caps.stream_count == 0 ? 1 : caps.stream_count;
  if (caps.halti_at_least(2)) return streams < 16 ? streams : 16;
  if (streams <= 1) return 1;
  return streams < 8 ? streams : 8;
}

// The attribute array of the core's attribute states.
uint32_t element_array_size(const VivGc3dCaps& caps) { return caps.halti_at_least(5) ? 32 : 16; }

}  // namespace

VivGc3dCaps gc3d_caps(const VivGcIdentity& identity) {
  const VivGc3dView& view = identity.view;
  const VivGcLimits& limits = identity.limits;
  VivGc3dCaps c;
  c.model = identity.model;
  c.revision = identity.revision;
  c.halti = view.halti;
  c.features = view.features;
  c.pixel_pipes = view.pixel_pipes == 0 ? 1 : view.pixel_pipes;
  c.blt_8bpp_fc_fix = identity.has(kMinor7_Blt8bpp256tileFcFix);
  c.shader_core_count = view.shader_core_count == 0 ? 1 : view.shader_core_count;
  c.stream_count = view.stream_count == 0 ? 1 : view.stream_count;
  c.vertex_cache_size = view.vertex_cache_size;
  c.vertex_output_buffer_size = view.vertex_output_buffer_size;
  c.instruction_count = limits.shader_instructions;
  c.num_constants = view.num_constants;
  c.register_max = view.register_max;
  c.vertex_elements = limits.vertex_elements;
  c.vs_outputs = limits.vs_outputs;
  c.max_varyings = limits.max_varyings;
  c.unified_samplers = limits.unified_samplers;
  c.unified_uniforms = limits.unified_uniforms;
  c.vs_uniforms = limits.vs_uniforms;
  c.ps_uniforms = limits.ps_uniforms;
  if (const VendorDatabaseEntry* entry = view.vendor_entry) {
    c.usc_max_pages = entry->usc_max_pages;
    c.l1_cache_size = entry->l1_cache_size;
    c.result_window_max_size = entry->result_window_max_size;
  }
  return c;
}

bool emit_context_init(VivGcCommandWriter& w, const VivGc3dCaps& caps) {
  w.load_state(kGlApiMode, kGlApiMode_Opengl);
  w.load_state(kPaWClipLimit, kWClipLimit);
  w.load_state(kPaFlags, 0);   // the vendor driver's ZCONVERT_BYPASS changes depth results
  w.load_state(kPaViewportUnk00a80, kViewportUnk00a80);
  w.load_state(kPaViewportUnk00a84, kViewportUnk00a84);
  w.load_state(kPaZfarclipping, 0);
  w.load_state(kRaHdepthControl, kHdepthControlInit);
  w.load_state(kPsControlExt, 0);
  if (caps.halti_at_least(1)) w.load_state(kVsHalti1Unk00884, kHalti1Unk00884);
  if (caps.halti_at_least(2)) w.load_state(kRaUnk00e0c, 0);
  if (caps.halti_at_least(3)) w.load_state(kPsHalti3Unk0103c, kHalti3Unk0103c);
  if (caps.halti_at_least(5)) {
    w.load_state(kNteDescriptorControl, kNteDescriptorControl_Enable.mask());
    w.load_state(kFeHalti5Unk007d8, kHalti5Unk007d8);
    w.load_state(kPsSamplerBase, 0);
    if (!caps.unified_samplers) w.load_state(kVsSamplerBase, kVsSamplerBaseSplit);
    w.load_state(kShConfig, kShConfig_RtneRounding.mask());
  }
  if (caps.has(MesaFeature::BugFixes18)) w.load_state(kGlBugFixes, kBugFixes18Value);
  if (caps.halti_at_least(5)) {
    w.load_state(kNteDescriptorFlush, 0);
    w.load_state(kGlFlushCache, kGlFlushCache_DescriptorUnk12.mask() | kGlFlushCache_DescriptorUnk13.mask());
    w.load_state(kVsIcacheInvalidate, kIcacheInvalidateAll);
  }
  // Every vertex element config, zeroed in one LOAD_STATE: some GC400 leave random attributes enabled after reset.
  if (caps.halti_at_least(5)) {
    (void)w.load_states_reserve(kNfeGenericAttribConfig0.at(0), kNfeGenericAttribConfig0.count);
  } else {
    (void)w.load_states_reserve(kFeVertexElementConfig.at(0), caps.halti_at_least(0) ? 16 : 12);
  }
  return w.ok();
}

bool emit_state_change_flush(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t changes) {
  if ((changes & ~change::kAll) != 0) [[unlikely]] return refuse(w);
  // The old draw may still be using the shader, its uniforms or its samplers.
  if (caps.halti_at_least(0) && (changes & (change::kShader | change::kUniforms | change::kSamplers)) != 0) {
    w.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
  }
  uint32_t flush = 0;
  if (changes & change::kBlend) flush |= kGlFlushCache_Color.mask();
  if (changes & change::kDepthStencilAlpha) flush |= kGlFlushCache_Depth.mask();
  if (changes & change::kFramebuffer) flush |= kGlFlushCache_Color.mask() | kGlFlushCache_Depth.mask();
  if (changes & change::kShader) flush |= kGlFlushCache_ShaderL1.mask();
  if (flush != 0) {
    w.load_state(kGlFlushCache, flush);
    // The PE must observe the colour and depth flushes before new state reaches it.
    if ((flush & (kGlFlushCache_Color.mask() | kGlFlushCache_Depth.mask())) != 0) w.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Pe);
  }
  if (changes & change::kTexture) {
    w.load_state(kGlFlushCache, kGlFlushCache_Texture.mask());
    if (!caps.halti_at_least(5)) w.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
    w.load_state(kGlFlushCache, kGlFlushCache_Texturevs.mask());
  }
  if (changes & change::kTileStatus) w.load_state(kTsFlushCache, kTsFlushCache_Flush.mask());
  return w.ok();
}

bool emit_flush_for_resolve(VivGcCommandWriter& w) {
  w.load_state(kGlFlushCache, kGlFlushCache_Color.mask() | kGlFlushCache_Depth.mask());
  w.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Pe);
  return w.ok();
}

bool emit_stall_ra_blt(VivGcCommandWriter& w) {
  w.load_state(kBltEnable, 1);
  w.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Blt);
  w.load_state(kBltEnable, 0);
  return w.ok();
}

bool emit_vertex_streams(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcVertexStream> streams) {
  const uint64_t count = streams.size();
  if (count == 0 || count > stream_limit(caps)) [[unlikely]] return refuse(w);
  const bool nfe = caps.halti_at_least(2);
  const uint32_t stride_limit = nfe ? kNfeVertexStreamsControl_VertexStride.mask() : kFeVertexStreamControlVertexStrideMask;
  for (const VivGcVertexStream& s : streams) {
    if (s.stride > stride_limit || (!nfe && s.divisor != 0)) [[unlikely]] return refuse(w);
  }
  const uint32_t n = static_cast<uint32_t>(count);
  if (nfe) {
    ArrayView<uint32_t> base = w.load_states_reserve(kNfeVertexStreamsBaseAddr.at(0), n);
    ArrayView<uint32_t> control = w.load_states_reserve(kNfeVertexStreamsControl.at(0), n);
    ArrayView<uint32_t> divisor = w.load_states_reserve(kNfeVertexStreamsVertexDivisor.at(0), n);
    if (!w.ok()) [[unlikely]] return false;
    for (uint32_t i = 0; i < n; ++i) {
      base[i] = streams[i].address;
      control[i] = kNfeVertexStreamsControl_VertexStride.place(streams[i].stride);
      divisor[i] = streams[i].divisor;
    }
    return true;
  }
  if (stream_limit(caps) == 1) {
    w.load_state(kFeVertexStreamBaseAddr, streams[0].address);
    w.load_state(kFeVertexStreamControl, streams[0].stride);
    return w.ok();
  }
  ArrayView<uint32_t> base = w.load_states_reserve(kFeVertexStreamsBaseAddr.at(0), n);
  ArrayView<uint32_t> control = w.load_states_reserve(kFeVertexStreamsControl.at(0), n);
  if (!w.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < n; ++i) {
    base[i] = streams[i].address;
    control[i] = streams[i].stride;
  }
  return true;
}

uint32_t vertex_element_bytes(uint32_t type, uint32_t components) {
  if (components == 0 || components > 4) [[unlikely]] return 0;
  switch (type) {
    case kFeDataTypeByte: case kFeDataTypeUnsignedByte: case kFeDataTypeByteI:
      return components;
    case kFeDataTypeShort: case kFeDataTypeUnsignedShort: case kFeDataTypeHalfFloat: case kFeDataTypeShortI:
      return 2 * components;
    case kFeDataTypeInt: case kFeDataTypeUnsignedInt: case kFeDataTypeFloat: case kFeDataTypeFixed:
      return 4 * components;
    case kFeDataTypeInt2101010Rev: case kFeDataTypeUnsignedInt2101010Rev: case kFeDataTypeInt1010102:
    case kFeDataTypeUnsignedInt1010102: case kFeDataTypeUnsignedByteBgra:
      return components == 4 ? 4 : 0;   // packed into one 32-bit word, always four components
    default:
      return 0;
  }
}

bool emit_vertex_elements(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcVertexElement> elements) {
  const uint64_t count = elements.size();
  const uint32_t limit = caps.vertex_elements < element_array_size(caps) ? caps.vertex_elements : element_array_size(caps);
  if (count == 0 || count > limit) [[unlikely]] return refuse(w);
  const bool halti5 = caps.halti_at_least(5);
  const uint32_t start_limit = halti5 ? kNfeGenericAttribConfig0_Start.mask() >> kNfeGenericAttribConfig0_Start.shift
                                      : kFeVertexElementConfig_Start.mask() >> kFeVertexElementConfig_Start.shift;
  const uint32_t end_limit = halti5 ? kNfeGenericAttribConfig1_End.mask() >> kNfeGenericAttribConfig1_End.shift
                                    : kFeVertexElementConfig_End.mask() >> kFeVertexElementConfig_End.shift;
  const uint32_t streams = stream_limit(caps);
  const uint32_t n = static_cast<uint32_t>(count);

  ArrayView<uint32_t> config0 = w.load_states_reserve(halti5 ? kNfeGenericAttribConfig0.at(0) : kFeVertexElementConfig.at(0), n);
  ArrayView<uint32_t> scale = halti5 ? w.load_states_reserve(kNfeGenericAttribScale.at(0), n) : ArrayView<uint32_t>();
  ArrayView<uint32_t> config1 = halti5 ? w.load_states_reserve(kNfeGenericAttribConfig1.at(0), n) : ArrayView<uint32_t>();
  if (!w.ok()) [[unlikely]] return false;

  uint32_t run_start = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const VivGcVertexElement& e = elements[i];
    const uint32_t bytes = vertex_element_bytes(e.type, e.components);
    if (bytes == 0 || e.stream >= streams || e.endian > 3 || uint32_t(e.normalize) > 2 || e.offset > start_limit) [[unlikely]] {
      return refuse(w);
    }
    if (i == 0 || elements[i - 1].stream != e.stream || uint32_t(elements[i - 1].offset) +
            vertex_element_bytes(elements[i - 1].type, elements[i - 1].components) != e.offset) {
      run_start = e.offset;   // a new run of adjacent elements starts here
    }
    if (e.offset < run_start) [[unlikely]] return refuse(w);
    const uint32_t end = uint32_t(e.offset) + bytes;
    const bool last_of_run = i + 1 == n || elements[i + 1].stream != e.stream || elements[i + 1].offset != end;
    if (end - run_start > end_limit) [[unlikely]] return refuse(w);
    const uint32_t num = e.components & 3;   // 0 means 4
    if (halti5) {
      config0[i] = kNfeGenericAttribConfig0_Type.place(e.type) | kNfeGenericAttribConfig0_Endian.place(e.endian) |
                   kNfeGenericAttribConfig0_Stream.place(e.stream) | kNfeGenericAttribConfig0_Num.place(num) |
                   kNfeGenericAttribConfig0_Normalize.place(uint32_t(e.normalize)) | kNfeGenericAttribConfig0_Start.place(e.offset);
      config1[i] = kNfeGenericAttribConfig1_End.place(end - run_start) | (last_of_run ? kNfeGenericAttribConfig1_Nonconsecutive.mask() : 0);
      // 1.0f for float and normalised attributes, the integer 1 for pure integer ones.
      scale[i] = e.pure_integer ? 1u : f32::kOne;
    } else {
      config0[i] = kFeVertexElementConfig_Type.place(e.type) | kFeVertexElementConfig_Endian.place(e.endian) |
                   (last_of_run ? kFeVertexElementConfig_Nonconsecutive.mask() : 0) | kFeVertexElementConfig_Stream.place(e.stream) |
                   kFeVertexElementConfig_Num.place(num) | kFeVertexElementConfig_Normalize.place(uint32_t(e.normalize)) |
                   kFeVertexElementConfig_Start.place(e.offset) | kFeVertexElementConfig_End.place(end - run_start);
    }
  }
  return true;
}

bool emit_index_buffer(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcIndexBuffer& indices) {
  uint32_t type = 0;
  switch (indices.index_size) {
    case 1: type = kFeIndexStreamControl_Type_UnsignedChar; break;
    case 2: type = kFeIndexStreamControl_Type_UnsignedShort; break;
    case 4:
      if (!caps.has(MesaFeature::Has32BitIndices)) [[unlikely]] return refuse(w);
      type = kFeIndexStreamControl_Type_UnsignedInt;
      break;
    default:
      return refuse(w);
  }
  // The first index is folded into the base, so the draw never carries it.
  const uint64_t base = uint64_t{indices.address} + uint64_t{indices.first_index} * indices.index_size;
  if (base > 0xFFFFFFFFull || (base % indices.index_size) != 0) [[unlikely]] return refuse(w);
  w.load_state(kFeIndexStreamBaseAddr, static_cast<uint32_t>(base));
  w.load_state(kFeIndexStreamControl, kFeIndexStreamControl_Type.place(type) |
                                          (indices.primitive_restart ? kFeIndexStreamControl_PrimitiveRestart.mask() : 0));
  if (indices.primitive_restart) w.load_state(kFePrimitiveRestartIndex, indices.restart_index);
  return w.ok();
}

bool emit_vertex_reuse(VivGcCommandWriter& w, const VivGc3dCaps& caps, cmd::Primitive primitive) {
  if (caps.has(MesaFeature::NewGpipe)) return w.ok();
  const bool reuse = primitive == cmd::Primitive::LineLoop || primitive == cmd::Primitive::LineStrip ||
                     primitive == cmd::Primitive::TriangleStrip || primitive == cmd::Primitive::TriangleFan;
  w.load_state(kGlVertexElementConfig, kGlVertexElementConfig_Unk0.mask() | (reuse ? kGlVertexElementConfig_Reuse.mask() : 0));
  return w.ok();
}

uint32_t primitive_count(cmd::Primitive primitive, uint32_t vertices) {
  switch (primitive) {
    case cmd::Primitive::Points: return vertices;
    case cmd::Primitive::Lines: return vertices / 2;
    case cmd::Primitive::LineStrip: return vertices >= 2 ? vertices - 1 : 0;
    case cmd::Primitive::LineLoop: return vertices >= 2 ? vertices : 0;
    case cmd::Primitive::Triangles: return vertices / 3;
    case cmd::Primitive::TriangleStrip: case cmd::Primitive::TriangleFan: return vertices >= 3 ? vertices - 2 : 0;
    case cmd::Primitive::Quads: return vertices / 4;
  }
  return 0;
}

bool emit_draw(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcDraw& draw) {
  if (draw.primitive == cmd::Primitive::Quads) [[unlikely]] return refuse(w);
  if (draw.primitive == cmd::Primitive::LineLoop && !caps.has(MesaFeature::LineLoop)) [[unlikely]] return refuse(w);
  const uint32_t primitives = primitive_count(draw.primitive, draw.count);
  if (primitives == 0 || draw.instance_count == 0) return w.ok();   // nothing to draw
  if (caps.halti_at_least(2)) {
    w.draw_instanced(draw.primitive, draw.indexed, draw.count, draw.instance_count, draw.indexed ? draw.base_vertex : draw.first_vertex);
    return w.ok();
  }
  if (draw.instance_count != 1) [[unlikely]] return refuse(w);
  if (draw.indexed) {
    w.draw_indexed_primitives(draw.primitive, 0, primitives, draw.base_vertex);
  } else {
    w.draw_primitives(draw.primitive, draw.first_vertex, primitives);
  }
  return w.ok();
}

bool emit_vertex_instance_id(VivGcCommandWriter& w, const VivGc3dCaps& caps, bool enabled, uint32_t temp) {
  if (!caps.halti_at_least(5)) {
    if (enabled) [[unlikely]] return refuse(w);   // the state does not exist before HALTI5
    return w.ok();
  }
  if (!enabled) {
    w.load_state(kFeHalti5IdConfig, 0);
    return w.ok();
  }
  if (temp >= caps.register_max || 4 * temp + 1 > 0xFF) [[unlikely]] return refuse(w);
  w.load_state(kFeHalti5IdConfig, kFeHalti5IdConfig_VertexIdEnable.mask() | kFeHalti5IdConfig_InstanceIdEnable.mask() |
                                      kFeHalti5IdConfig_VertexIdReg.place(4 * temp) | kFeHalti5IdConfig_InstanceIdReg.place(4 * temp + 1));
  return w.ok();
}

bool emit_viewport(VivGcCommandWriter& w, const VivGcViewport& viewport) {
  for (uint32_t i = 0; i < 3; ++i) {
    if (f32::is_nan(viewport.scale[i]) || f32::is_nan(viewport.translate[i]) || f32::is_infinite(viewport.scale[i]) ||
        f32::is_infinite(viewport.translate[i])) [[unlikely]] {
      return refuse(w);
    }
  }
  w.load_state(kPaViewportScaleX, uint32_t(f32::to_fixed16(viewport.scale[0])));
  w.load_state(kPaViewportScaleY, uint32_t(f32::to_fixed16(viewport.scale[1])));
  w.load_state(kPaViewportScaleZ, f32::scale(viewport.scale[2], 1));
  w.load_state(kPaViewportOffsetX, uint32_t(f32::to_fixed16(viewport.translate[0])));
  w.load_state(kPaViewportOffsetY, uint32_t(f32::to_fixed16(viewport.translate[1])));
  w.load_state(kPaViewportOffsetZ, f32::sub(viewport.translate[2], viewport.scale[2]));
  w.load_state(kPeDepthNear, f32::kZero);
  w.load_state(kPeDepthFar, f32::kOne);
  return w.ok();
}

bool emit_scissor(VivGcCommandWriter& w, const VivGcRect32& scissor, const VivGcRect32& viewport_rect) {
  if (scissor.right > kMaxCoordinate || scissor.bottom > kMaxCoordinate || viewport_rect.right > kMaxCoordinate ||
      viewport_rect.bottom > kMaxCoordinate) [[unlikely]] {
    return refuse(w);
  }
  uint32_t left = scissor.left > viewport_rect.left ? scissor.left : viewport_rect.left;
  uint32_t top = scissor.top > viewport_rect.top ? scissor.top : viewport_rect.top;
  uint32_t right = scissor.right < viewport_rect.right ? scissor.right : viewport_rect.right;
  uint32_t bottom = scissor.bottom < viewport_rect.bottom ? scissor.bottom : viewport_rect.bottom;
  if (right <= left || bottom <= top) left = top = right = bottom = 0;   // empty: no pixel centre inside the margins
  w.load_state(kSeScissorLeft, left << 16);
  w.load_state(kSeScissorTop, top << 16);
  w.load_state(kSeScissorRight, (right << 16) + kScissorMarginRight);
  w.load_state(kSeScissorBottom, (bottom << 16) + kScissorMarginBottom);
  w.load_state(kSeClipRight, (right << 16) + kClipMarginRight);
  w.load_state(kSeClipBottom, (bottom << 16) + kClipMarginBottom);
  return w.ok();
}

bool emit_rasterizer(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRasterizer& r) {
  if (r.cull == CullFace::FrontAndBack || (r.depth_bits != 0 && r.depth_bits != 16 && r.depth_bits != 24)) [[unlikely]] return refuse(w);
  if (f32::is_nan(r.line_width) || f32::is_nan(r.point_size) || f32::is_nan(r.offset_scale) || f32::is_nan(r.offset_units)) [[unlikely]] {
    return refuse(w);
  }
  // CULL_FACE_MODE names the winding that is culled.
  uint32_t cull = kPaConfig_CullFaceMode_Off;
  if (r.cull == CullFace::Front) cull = r.front_ccw ? kPaConfig_CullFaceMode_Ccw : kPaConfig_CullFaceMode_Cw;
  if (r.cull == CullFace::Back) cull = r.front_ccw ? kPaConfig_CullFaceMode_Cw : kPaConfig_CullFaceMode_Ccw;
  uint32_t fill = kPaConfig_FillMode_Solid;
  if (r.fill == FillMode::Point) fill = kPaConfig_FillMode_Point;
  if (r.fill == FillMode::Wireframe) fill = kPaConfig_FillMode_Wireframe;
  const bool wide_line = caps.has(MesaFeature::WideLine);
  const uint32_t pa_config = kPaConfig_CullFaceMode.place(cull) | kPaConfig_FillMode.place(fill) |
                             kPaConfig_ShadeModel.place(r.flat_shade ? kPaConfig_ShadeModel_Flat : kPaConfig_ShadeModel_Smooth) |
                             (r.point_size_per_vertex ? kPaConfig_PointSizeEnable.mask() : 0) |
                             (r.point_sprite ? kPaConfig_PointSpriteEnable.mask() : 0) | (wide_line ? kPaConfig_WideLine.mask() : 0);
  const uint32_t half_line = f32::scale(r.line_width, -1);
  w.load_state(kPaConfig, pa_config);
  w.load_state(kPaSystemMode, (r.flat_shade_first ? 0 : kPaSystemMode_ProvokingVertexLast.mask()) |
                                  (r.half_pixel_center ? kPaSystemMode_HalfPixelCenter.mask() : 0));
  w.load_state(kPaLineWidth, half_line);
  w.load_state(kPaPointSize, f32::scale(r.point_size, -1));
  if (wide_line) {
    w.load_state(kPaWideLineWidth0, half_line);
    w.load_state(kPaWideLineWidth1, half_line);
  }
  w.load_state(kSeConfig, r.line_last_pixel ? kSeConfig_LastPixelEnable.mask() : 0);
  uint32_t depth_scale = f32::kZero, depth_bias = f32::kZero;
  if (r.polygon_offset) {
    depth_scale = r.offset_scale;
    const uint32_t mrd = r.depth_bits == 16 ? kDepthMrd16 : r.depth_bits == 24 ? kDepthMrd24 : f32::kZero;
    depth_bias = f32::mul(f32::scale(r.offset_units, 1), mrd);
  }
  w.load_state(kSeDepthScale, depth_scale);
  w.load_state(kSeDepthBias, depth_bias);
  return w.ok();
}

}  // namespace hardware::viv_gc
