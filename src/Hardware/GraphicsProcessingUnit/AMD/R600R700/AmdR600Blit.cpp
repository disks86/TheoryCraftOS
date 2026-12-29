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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Blit.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

namespace hardware::amd_r600 {

namespace {

using amd_radeon::Family;
namespace sf = emulation::softfloat;
using F = AmdR600F32;

constexpr F kF32MinusOne = 0xBF800000u, kF32Two = 0x40000000u;
constexpr int32_t kRectRange = 1 << 14;   // R6xx/R7xx rectangle coordinate limit (11.15)
constexpr uint32_t kFuncLequal = 3, kFuncAlways = 7, kStencilKeep = 0, kStencilReplace = 2, kStencilIncr = 3;
constexpr uint32_t kWrapClampLastTexel = 2, kFilterPoint = 0, kFilterBilinear = 1;
constexpr uint32_t kMaxCpDmaBytes = (1u << 21) - 8;   // Mesa's limit per packet (10.7)
constexpr uint32_t kDimTwoD = 1, kDimThreeD = 2, kDimTwoDArray = 5, kDimTwoDMsaa = 6, kDimTwoDArrayMsaa = 7;

F f_from_int(int64_t v) {
  sf::Env env;
  return static_cast<F>(sf::from_int(sf::Format::F32, v, env));
}
F f_add(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::add(sf::Format::F32, a, b, env));
}
F f_div(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::div(sf::Format::F32, a, b, env));
}
F f_mul(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::mul(sf::Format::F32, a, b, env));
}
// Normalised device coordinate of window coordinate `c` on an axis of `size` pixels: 2c / size - 1.
F ndc(int32_t c, uint32_t size) { return f_add(f_div(f_mul(f_from_int(c), kF32Two), f_from_int(size)), kF32MinusOne); }

uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }
uint32_t log2_samples(uint32_t samples) { return samples == 8 ? 3 : samples == 4 ? 2 : samples == 2 ? 1 : 0; }

AmdR600FormatId named(const char* name) {
  AmdR600FormatId id = 0;
  (void)find_format(name, &id);   // rows of the companion; the unit test checks every name used here
  return id;
}

bool layer_kind(AmdR600SurfaceKind kind) { return kind == AmdR600SurfaceKind::Array || kind == AmdR600SurfaceKind::Cube; }

// The level, or nullptr when the surface has no such level.
const AmdR600Level* level_of(const AmdR600BlitSurface& s, uint32_t level) {
  if (!s.layout || level >= s.layout->level_count || level >= kMaxSurfaceLevels) [[unlikely]] return nullptr;
  return &s.layout->levels[level];
}

bool layers_inside(const AmdR600Level& l, uint32_t first, uint32_t last) { return first <= last && last < l.depth; }

// A box inside the level (positive sizes).
bool box_inside(const AmdR600Level& l, const AmdR600Box& b) {
  return b.x >= 0 && b.y >= 0 && b.z >= 0 && b.w > 0 && b.h > 0 && b.d > 0 && static_cast<uint32_t>(b.x) <= l.width &&
         static_cast<uint32_t>(b.w) <= l.width - static_cast<uint32_t>(b.x) && static_cast<uint32_t>(b.y) <= l.height &&
         static_cast<uint32_t>(b.h) <= l.height - static_cast<uint32_t>(b.y) && static_cast<uint32_t>(b.z) <= l.depth &&
         static_cast<uint32_t>(b.d) <= l.depth - static_cast<uint32_t>(b.z);
}

}  // namespace

const char* blit_status_name(AmdR600BlitStatus status) {
  switch (status) {
    case AmdR600BlitStatus::Ok: return "ok";
    case AmdR600BlitStatus::BadArgument: return "bad argument";
    case AmdR600BlitStatus::Unsupported: return "unsupported";
    case AmdR600BlitStatus::UploadFull: return "upload arena full";
    case AmdR600BlitStatus::StreamError: return "command stream error";
  }
  return "?";
}

// --- Upload arena ----------------------------------------------------------------------------------------------------------------
bool AmdR600UploadArena::take(uint64_t bytes, uint64_t alignment, AmdR600BufferRef* where, ArrayView<uint32_t>* view) {
  if (bytes == 0 || (bytes & 3) != 0 || alignment < 4 || (alignment & (alignment - 1)) != 0 || (base.offset & 3) != 0) [[unlikely]] {
    return false;
  }
  const uint64_t limit = cpu.size() * 4;
  const uint64_t at = base.offset + used_bytes;
  if (at < base.offset || at > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return false;
  const uint64_t start = (at + alignment - 1) & ~(alignment - 1);
  const uint64_t rel = start - base.offset;
  if (rel > limit || bytes > limit - rel) [[unlikely]] return false;
  *view = cpu.subview(rel / 4, bytes / 4);
  *where = {base.handle, start};
  used_bytes = rel + bytes;
  return true;
}

// --- Decisions -------------------------------------------------------------------------------------------------------------------
bool depth_samplable_in_place(AmdR600FormatId format, uint32_t samples) {
  AmdR600DepthFormat f;
  if (samples != 1 || !depth_format(format, &f)) return false;
  return !f.has_stencil && (f.depth_bits == 16 || f.is_float);
}

bool copy_format(AmdR600FormatId format, const AmdR600Block& block, AmdR600CopyFormat* out) {
  if (format >= kFormatCount) [[unlikely]] return false;
  const AmdR600FormatRow& row = format_row(format);
  AmdR600CopyFormat c;
  if (block.width == 2 && block.height == 1) {
    // 4:2:2: two pixels per 4-byte element.
    c.format = named("R8G8B8A8_UINT");
    c.divide_x = 2;
    *out = c;
    return true;
  }
  switch (row.layout) {
    case AmdR600FormatLayout::Bc1:
    case AmdR600FormatLayout::Bc4:
      c.format = named("R16G16B16A16_UINT");
      c.divide_x = c.divide_y = 4;
      *out = c;
      return true;
    case AmdR600FormatLayout::Bc2:
    case AmdR600FormatLayout::Bc3:
    case AmdR600FormatLayout::Bc5:
      c.format = named("R32G32B32A32_UINT");
      c.divide_x = c.divide_y = 4;
      *out = c;
      return true;
    case AmdR600FormatLayout::Plain: break;
  }
  bool reinterpret = row.depth_stencil || row.srgb;
  for (uint32_t i = 0; i < row.channel_count && i < 4; ++i) {
    const AmdR600ChannelKind k = row.channels[i].kind;
    reinterpret |= k == AmdR600ChannelKind::Float || k == AmdR600ChannelKind::Snorm;
  }
  AmdR600ColourRow colour;
  AmdR600TextureRow texture;
  const bool has_texture = texture_row(format, &texture);
  reinterpret |= !colour_row(format, &colour) || !has_texture;
  if (!reinterpret) {
    c.format = format;
    *out = c;
    return true;
  }
  if (!has_texture) [[unlikely]] return false;   // no element size known: not a format the 3D engine can read
  switch (data_format_bytes(texture.data_format)) {
    case 1: c.format = named("R8_UNORM"); break;
    case 2: c.format = named("R8G8_UNORM"); break;
    case 4: c.format = named("R8G8B8A8_UNORM"); break;
    case 8: c.format = named("R16G16B16A16_UINT"); break;
    case 16: c.format = named("R32G32B32A32_UINT"); break;
    default: return false;   // 12-byte elements: no colour buffer format of that size (CPU copy)
  }
  *out = c;
  return true;
}

bool resolve_in_hardware(const AmdR600ResolveRequest& r) {
  if (!r.src || !r.dst) [[unlikely]] return false;
  const AmdR600Level* sl = level_of(*r.src, r.src_level);
  const AmdR600Level* dl = level_of(*r.dst, r.dst_level);
  if (!sl || !dl) [[unlikely]] return false;
  AmdR600ColourFormat cf;
  if (r.src->samples <= 1 || r.dst->samples != 1 || format_row(r.src->format).depth_stencil || r.src->depth_buffer ||
      r.dst->depth_buffer || !colour_format(r.src->format, AmdR600Generation::R6xx, &cf) || cf.integer) {
    return false;
  }
  const bool one_layer = sl->depth == 1 && dl->depth == 1;
  const bool same_size = sl->width == dl->width && sl->height == dl->height;
  auto covers = [](const AmdR600Box& b, const AmdR600Level& l) {
    return b.x == 0 && b.y == 0 && b.z == 0 && b.d == 1 && static_cast<uint32_t>(b.w) == l.width && static_cast<uint32_t>(b.h) == l.height &&
           b.w > 0 && b.h > 0;
  };
  const bool tiled = r.dst->mode == AmdR600ArrayMode::Tiled1DThin || r.dst->mode == AmdR600ArrayMode::Tiled2DThin;
  return one_layer && same_size && covers(r.src_box, *sl) && covers(r.dst_box, *dl) && !r.scissor && !r.swizzle &&
         (r.colour_mask & 0xF) == 0xF && r.formats_compatible && tiled && !r.dst_pending_fast_clear;
}

// --- The blitter -----------------------------------------------------------------------------------------------------------------
AmdR600Blitter::AmdR600Blitter(const AmdR600Chip& chip, const AmdR600Tiling& tiling, const AmdR600BlitShaders& shaders)
    : chip_(chip), tiling_(tiling), shaders_(shaders) {}

AmdR600BlitStatus AmdR600Blitter::stream_status(const AmdR600CommandStream& cs) const {
  return cs.status() == AmdR600CmdStatus::Ok ? AmdR600BlitStatus::Ok : AmdR600BlitStatus::StreamError;
}

bool AmdR600Blitter::rv6x0_depth_quirk() const {
  return chip_.is(Family::RV610) || chip_.is(Family::RV630) || chip_.is(Family::RV620) || chip_.is(Family::RV635);
}

void AmdR600Blitter::common_state(AmdR600CommandStream& cs, uint32_t samples, uint8_t sample_mask, bool discard) {
  // Identity viewport (scale 1, offset 0; z through clip_halfz with range 0..1) with the maximum scissor, no culling, no clip
  // planes, no geometry shader.
  AmdR600RasterState raster;
  raster.clip_halfz = true;
  raster.multisample = samples > 1;
  raster.rasterizer_discard = discard;
  cs.rasterizer(raster, 0, false);
  AmdR600Viewport vp;
  vp.x = kF32MinusOne;
  vp.y = kF32MinusOne;
  vp.width = kF32Two;
  vp.height = kF32Two;
  vp.min_depth = kF32Zero;
  vp.max_depth = kF32One;
  AmdR600Scissor scissor;
  cs.viewports(ArrayView<const AmdR600Viewport>(&vp, 1), ArrayView<const AmdR600Scissor>(&scissor, 1), true);
  cs.multisample(samples, sample_mask);
  cs.geometry(AmdR600GeometryState{});   // no geometry shader (and no SMX wait after the helper draws)
}

void AmdR600Blitter::bind_programs(AmdR600CommandStream& cs, const AmdR600BlitProgram& fetch, const AmdR600BlitProgram& vertex,
                                   const AmdR600BlitProgram& ps, uint32_t colour_exports, bool exports_depth, bool reads_parameter) {
  cs.shader(AmdR600ProgramStage::Fetch, fetch.where, fetch.info);
  cs.shader(AmdR600ProgramStage::Vertex, vertex.where, vertex.info);
  cs.shader(AmdR600ProgramStage::Pixel, ps.where, ps.info);
  const uint8_t semantic[1] = {0};
  cs.vertex_outputs(ArrayView<const uint8_t>(semantic, 1), 0);
  AmdR600PixelInputs in;
  in.count = reads_parameter ? 1 : 0;
  cs.pixel_inputs(in, colour_exports, exports_depth);
}

bool AmdR600Blitter::colour_target(AmdR600CommandStream& cs, uint32_t n, const AmdR600BlitSurface& s, uint32_t level, uint32_t first,
                                   uint32_t last, AmdR600FormatId format) const {
  const AmdR600Level* l = level_of(s, level);
  if (!l || !layers_inside(*l, first, last) || s.depth_buffer) [[unlikely]] return false;
  AmdR600ColourTarget t;
  t.buffer = {s.buffer.handle, s.buffer.offset + l->offset};
  t.format = format;
  t.mode = s.mode;
  t.pitch = l->pitch;
  t.height = l->aligned_height;
  t.first_slice = first;
  t.last_slice = last;
  // Metadata belongs to level 0 (MSAA surfaces have one level).
  t.cmask = s.cmask && level == 0;
  t.fmask = s.fmask && level == 0;
  t.cmask_at = s.cmask_at;
  t.fmask_at = s.fmask_at;
  t.cmask_block_max = t.cmask ? s.cmask_block_max : 0;
  t.fmask_tile_max = t.fmask ? s.fmask_tile_max : 0;
  cs.colour_target(n, t);
  return true;
}

bool AmdR600Blitter::depth_target(AmdR600CommandStream& cs, const AmdR600BlitSurface& s, uint32_t level, uint32_t first, uint32_t last,
                                  F clear_value) const {
  const AmdR600Level* l = level_of(s, level);
  if (!l || !layers_inside(*l, first, last) || !s.depth_buffer) [[unlikely]] return false;
  AmdR600DepthTarget t;
  t.buffer = {s.buffer.handle, s.buffer.offset + l->offset};
  t.format = s.format;
  t.mode = s.mode;
  t.pitch = l->pitch;
  t.height = l->aligned_height;
  t.first_slice = first;
  t.last_slice = last;
  t.htile = s.htile && level == 0;   // HTILE only for level 0 (Mesa)
  t.htile_at = s.htile_at;
  t.clear_depth = clear_value;
  cs.depth_target(t);
  return true;
}

bool AmdR600Blitter::texture_view(const AmdR600BlitSurface& s, uint32_t level, AmdR600FormatId format, uint32_t divide_x,
                                  uint32_t divide_y, AmdR600TextureView* v) const {
  const AmdR600Level* l = level_of(s, level);
  if (!l || divide_x == 0 || divide_y == 0) [[unlikely]] return false;
  // A level is sampled as a texture of its own: the base address points at it, BASE_LEVEL stays 0 (11.15).
  v->base = {s.buffer.handle, s.buffer.offset + l->offset};
  v->mips = v->base;
  v->format = format;
  v->mode = s.mode;
  v->depth_tile = s.depth_buffer;
  v->pitch = l->pitch;
  v->width = ceil_div(l->width, divide_x);
  v->height = ceil_div(l->height, divide_y);
  v->base_level = 0;
  v->last_level = 0;
  v->first_layer = 0;
  v->last_layer = 0;
  v->depth = 1;
  const bool msaa = s.samples > 1;
  if (s.kind == AmdR600SurfaceKind::Volume) {
    v->dim = kDimThreeD;
    v->depth = l->depth;
  } else if (layer_kind(s.kind)) {
    v->dim = msaa ? kDimTwoDArrayMsaa : kDimTwoDArray;
    v->depth = l->depth;
    v->last_layer = l->depth - 1;
  } else {
    v->dim = msaa ? kDimTwoDMsaa : kDimTwoD;
  }
  if (msaa) v->last_level = static_cast<uint8_t>(log2_samples(s.samples));   // LAST_LEVEL holds log2(samples) (11.7)
  return true;
}

AmdR600BlitStatus AmdR600Blitter::draw_rect(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const Rect& r, F depth,
                                            uint32_t target_width, uint32_t target_height, bool predicated) {
  const bool in_range = r.x1 >= -kRectRange && r.x1 <= kRectRange && r.x2 >= -kRectRange && r.x2 <= kRectRange &&
                        r.y1 >= -kRectRange && r.y1 <= kRectRange && r.y2 >= -kRectRange && r.y2 <= kRectRange;
  const uint32_t vertices = in_range ? 3 : 4;
  AmdR600BufferRef where;
  ArrayView<uint32_t> data;
  if (!upload.take(uint64_t{vertices} * 32, 16, &where, &data)) [[unlikely]] return AmdR600BlitStatus::UploadFull;
  auto vertex = [&](uint32_t i, F x, F y, F s, F t) {
    const uint32_t v[8] = {x, y, depth, kF32One, s, t, r.layer, r.sample};
    for (uint32_t k = 0; k < 8; ++k) data[i * 8 + k] = v[k];
  };
  AmdR600Draw d;
  d.predicated = predicated;
  if (in_range) {
    // DI_PT_RECTLIST, (x1, y1), (x1, y2), (x2, y1): the hardware derives the fourth corner.
    vertex(0, f_from_int(r.x1), f_from_int(r.y1), r.s1, r.t1);
    vertex(1, f_from_int(r.x1), f_from_int(r.y2), r.s1, r.t2);
    vertex(2, f_from_int(r.x2), f_from_int(r.y1), r.s2, r.t1);
    d.primitive = kPrimRectList;
  } else {
    // Beyond 2^14 pixels: a quad in normalised coordinates through the target's own viewport, clipped by the clipper.
    if (target_width == 0 || target_height == 0) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    vertex(0, ndc(r.x1, target_width), ndc(r.y1, target_height), r.s1, r.t1);
    vertex(1, ndc(r.x2, target_width), ndc(r.y1, target_height), r.s2, r.t1);
    vertex(2, ndc(r.x1, target_width), ndc(r.y2, target_height), r.s1, r.t2);
    vertex(3, ndc(r.x2, target_width), ndc(r.y2, target_height), r.s2, r.t2);
    AmdR600Viewport vp;
    vp.width = f_from_int(target_width);
    vp.height = f_from_int(target_height);
    AmdR600Scissor scissor{0, 0, target_width, target_height};
    cs.viewports(ArrayView<const AmdR600Viewport>(&vp, 1), ArrayView<const AmdR600Scissor>(&scissor, 1), true);
    d.primitive = kPrimTriStrip;
  }
  d.count = vertices;
  cs.vertex_buffer(0, where, vertices * 32, 32);
  cs.draw(d);
  return stream_status(cs);
}

void AmdR600Blitter::unbind_colour_from(AmdR600CommandStream& cs, uint32_t first) {
  for (uint32_t n = first; n < 8; ++n) cs.colour_target_off(n);
}

void AmdR600Blitter::helper_depth_state(AmdR600CommandStream& cs, bool htile) {
  // 11.15: all off, except on RV610, RV630, RV620 and RV635 (section 16): depth test LEQUAL, stencil ALWAYS, z-fail INCR, write mask
  // 0xFF.
  AmdR600DepthStencilState ds;
  if (rv6x0_depth_quirk()) {
    ds.depth_test = true;
    ds.depth_func = kFuncLequal;
    ds.stencil = true;
    ds.front.func = kFuncAlways;
    ds.front.zpass = kStencilKeep;
    ds.front.zfail = kStencilIncr;
    ds.front.write_mask = 0xFF;
  }
  cs.depth_stencil(ds, AmdR600PixelShaderOutputs{}, htile, false);
}

void AmdR600Blitter::colour_blend(AmdR600CommandStream& cs, uint32_t colour_mask) {
  AmdR600BlendState blend;
  blend.colour_mask = colour_mask;
  cs.blend(blend);
}

// --- Depth decompression ---------------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::flush_depth(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& depth,
                                              const AmdR600BlitSurface* flushed, uint32_t level, uint32_t first_layer,
                                              uint32_t last_layer, bool stencil, AmdR600DepthFlushResult* result) {
  *result = AmdR600DepthFlushResult{};
  const AmdR600Level* l = level_of(depth, level);
  AmdR600DepthFormat df;
  if (!l || !depth.depth_buffer || !layers_inside(*l, first_layer, last_layer) || !depth_format(depth.format, &df)) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  const bool in_place = depth_samplable_in_place(depth.format, depth.samples);
  if (in_place) {
    if (stencil && !df.has_stencil) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    common_state(cs, 1, 1, false);
    unbind_colour_from(cs, 0);
    colour_blend(cs, 0);
    bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.empty, 0, false, false);
    helper_depth_state(cs, depth.htile && level == 0);
    cs.db_special(stencil ? st::kDbRenderControl_StencilCompressDisable.place(1) : st::kDbRenderControl_DepthCompressDisable.place(1),
                  st::kDbRenderOverride_NoopCullDisable.place(1), false);
    for (uint32_t layer = first_layer; layer <= last_layer; ++layer) {
      if (!depth_target(cs, depth, level, layer, layer, depth.depth_clear_value)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
      cs.framebuffer(l->width, l->height, 0);
      const Rect r{0, 0, static_cast<int32_t>(l->width), static_cast<int32_t>(l->height), 0, 0, 0, 0, 0, 0};
      const AmdR600BlitStatus s = draw_rect(cs, upload, r, kF32One, l->width, l->height, false);
      if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
    }
    cs.db_special_off();
    cs.flush(kFlushDepth | kFlushDepthMeta | kFlushTextures);
    result->in_place = true;
    return stream_status(cs);
  }
  // Copy into the flushed texture: same format and size, laid out as a colour surface, same sample count.
  if (!flushed) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  const AmdR600Level* fl = level_of(*flushed, level);
  if (!fl || flushed->depth_buffer || flushed->format != depth.format || flushed->samples != depth.samples || fl->width != l->width ||
      fl->height != l->height || !layers_inside(*fl, first_layer, last_layer)) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  if (depth.samples > 1 && !chip_.r7xx()) {
    // Mesa does not decompress MSAA depth on any R6xx chip (broken; a lock-up without CMASK and FMASK): marked clean.
    result->marked_clean = true;
    return AmdR600BlitStatus::Ok;
  }
  const F z = rv6x0_depth_quirk() ? kF32Zero : kF32One;
  common_state(cs, depth.samples, 1, false);
  unbind_colour_from(cs, 1);
  colour_blend(cs, 0xF);
  bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.pass, 1, false, true);
  helper_depth_state(cs, depth.htile && level == 0);
  const uint32_t override_bits = chip_.r7xx() ? 0 : st::kDbRenderOverride_NoopCullDisable.place(1);
  for (uint32_t layer = first_layer; layer <= last_layer; ++layer) {
    if (!depth_target(cs, depth, level, layer, layer, depth.depth_clear_value) ||
        !colour_target(cs, 0, *flushed, level, layer, layer, depth.format)) [[unlikely]] {
      return AmdR600BlitStatus::BadArgument;
    }
    cs.framebuffer(l->width, l->height, 1);
    for (uint32_t sample = 0; sample < depth.samples; ++sample) {
      cs.multisample(depth.samples, static_cast<uint8_t>(1u << sample));
      cs.db_special(st::kDbRenderControl_DepthCopyEnable.place(1) | st::kDbRenderControl_StencilCopyEnable.place(df.has_stencil) |
                        st::kDbRenderControl_CopyCentroid.place(1) | st::kDbRenderControl_CopySample.place(sample),
                    override_bits, rv6x0_depth_quirk());
      const Rect r{0, 0, static_cast<int32_t>(l->width), static_cast<int32_t>(l->height), 0, 0, 0, 0, 0, 0};
      const AmdR600BlitStatus s = draw_rect(cs, upload, r, z, l->width, l->height, false);
      if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
    }
  }
  cs.db_special_off();
  cs.flush(kFlushColour | kFlushDepth | kFlushTextures);
  return stream_status(cs);
}

// --- MSAA colour decompression ---------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::expand_colour(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& c,
                                                uint32_t level, uint32_t first_layer, uint32_t last_layer) {
  const AmdR600Level* l = level_of(c, level);
  if (!l || c.depth_buffer || c.samples <= 1 || !c.cmask || !c.fmask || level != 0 || !layers_inside(*l, first_layer, last_layer))
      [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  common_state(cs, c.samples, static_cast<uint8_t>((1u << c.samples) - 1), false);
  cs.depth_target_off();
  unbind_colour_from(cs, 1);
  colour_blend(cs, 0xF);
  bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.pass, 1, false, true);
  cs.depth_stencil(AmdR600DepthStencilState{}, AmdR600PixelShaderOutputs{}, false, false);
  cs.cb_special(st::kCbColorControl_SpecialExpandSamples, 0xF, 0xF);
  for (uint32_t layer = first_layer; layer <= last_layer; ++layer) {
    if (!colour_target(cs, 0, c, level, layer, layer, c.format)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    cs.framebuffer(l->width, l->height, 1);
    const Rect r{0, 0, static_cast<int32_t>(l->width), static_cast<int32_t>(l->height), 0, 0, 0, 0, 0, 0};
    const AmdR600BlitStatus s = draw_rect(cs, upload, r, kF32Zero, l->width, l->height, false);
    if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
  }
  cs.cb_special_off();
  cs.flush(kFlushColour | kFlushColourMeta | kFlushTextures);
  return stream_status(cs);
}

// --- Clears ----------------------------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::clear(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600ClearRequest& q,
                                        AmdR600ClearResult* result) {
  *result = AmdR600ClearResult{};
  // The bound buffers: their size (the first one), sample count and layer range must agree.
  uint32_t width = 0, height = 0, samples = 0, bound = 0;
  auto take = [&](const AmdR600BlitSurface& s, uint32_t level) {
    const AmdR600Level* l = level_of(s, level);
    if (!l || !layers_inside(*l, q.first_layer, q.last_layer)) [[unlikely]] return false;
    if (samples == 0) {
      width = l->width;
      height = l->height;
      samples = s.samples;
    }
    return s.samples == samples && l->width >= width && l->height >= height;
  };
  for (uint32_t n = 0; n < 8; ++n) {
    if (!q.colour[n]) {
      if (q.clear_colour & (1u << n)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
      continue;
    }
    if (q.colour[n]->depth_buffer || !take(*q.colour[n], q.colour_level[n])) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    bound = n + 1;
  }
  AmdR600DepthFormat df{};
  if (q.depth) {
    if (!q.depth->depth_buffer || !depth_format(q.depth->format, &df) || !take(*q.depth, q.depth_level)) [[unlikely]] {
      return AmdR600BlitStatus::BadArgument;
    }
  }
  if ((q.clear_depth || q.clear_stencil) && !q.depth) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (q.clear_stencil && !df.has_stencil) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (samples == 0) [[unlikely]] return AmdR600BlitStatus::BadArgument;   // nothing bound
  if (q.clear_colour == 0 && !q.clear_depth && !q.clear_stencil) return AmdR600BlitStatus::Ok;
  const bool whole = q.box.w == 0 || q.box.h == 0;
  AmdR600Box box = q.box;
  if (whole) {
    box = AmdR600Box{0, 0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
  } else if (box.x < 0 || box.y < 0 || box.w < 0 || box.h < 0) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  // Depth fast clear: HTILE at the bound level (level 0) with every layer bound and the whole surface cleared.
  bool fast = false;
  if (q.clear_depth && q.depth->htile && q.depth_level == 0) {
    const AmdR600Level* l = level_of(*q.depth, 0);
    fast = whole && q.first_layer == 0 && q.last_layer + 1 == l->depth;
  }
  common_state(cs, samples, static_cast<uint8_t>((1u << samples) - 1), false);
  // Programs: the clear shader for the bound colour buffers, the empty one for depth/stencil only.
  const uint32_t exports = q.clear_colour ? bound : 0;
  if (exports) {
    AmdR600BufferRef constants;
    ArrayView<uint32_t> data;
    if (!upload.take(16, 256, &constants, &data)) [[unlikely]] return AmdR600BlitStatus::UploadFull;
    for (uint32_t c = 0; c < 4; ++c) data[c] = q.colour_value[c];
    cs.constant_buffer(AmdR600ProgramStage::Pixel, 0, constants, 16);
    bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.clear[exports - 1], exports, false, false);
  } else {
    bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.empty, 0, false, false);
  }
  uint32_t mask = 0;
  for (uint32_t n = 0; n < 8; ++n) mask |= (q.clear_colour & (1u << n)) ? 0xFu << (4 * n) : 0u;
  colour_blend(cs, mask);
  AmdR600DepthStencilState ds;
  ds.depth_test = q.clear_depth;
  ds.depth_write = q.clear_depth;
  ds.depth_func = kFuncAlways;
  ds.stencil = q.clear_stencil;
  ds.front.func = kFuncAlways;
  ds.front.fail = kStencilReplace;
  ds.front.zpass = kStencilReplace;
  ds.front.zfail = kStencilReplace;
  ds.front.ref = q.stencil_value;
  ds.front.write_mask = 0xFF;
  for (uint32_t n = 0; n < 8; ++n) {
    if (!q.colour[n]) {
      cs.colour_target_off(n);
      continue;
    }
    if (!colour_target(cs, n, *q.colour[n], q.colour_level[n], q.first_layer, q.last_layer, q.colour[n]->format)) [[unlikely]] {
      return AmdR600BlitStatus::BadArgument;
    }
  }
  if (q.depth) {
    if (!depth_target(cs, *q.depth, q.depth_level, q.first_layer, q.last_layer, fast ? q.depth_value : q.depth->depth_clear_value))
        [[unlikely]] {
      return AmdR600BlitStatus::BadArgument;
    }
  } else {
    cs.depth_target_off();
  }
  cs.depth_stencil(ds, AmdR600PixelShaderOutputs{}, q.depth && q.depth->htile && q.depth_level == 0, false);
  if (fast) cs.db_special(st::kDbRenderControl_DepthClearEnable.place(1), 0, false);
  cs.framebuffer(width, height, bound);
  // A layered clear draws once per layer: the colour and depth views select the layer.
  for (uint32_t layer = q.first_layer; layer <= q.last_layer; ++layer) {
    if (q.last_layer != q.first_layer) {
      for (uint32_t n = 0; n < 8; ++n) {
        if (q.colour[n] && !colour_target(cs, n, *q.colour[n], q.colour_level[n], layer, layer, q.colour[n]->format)) [[unlikely]] {
          return AmdR600BlitStatus::BadArgument;
        }
      }
      if (q.depth && !depth_target(cs, *q.depth, q.depth_level, layer, layer, fast ? q.depth_value : q.depth->depth_clear_value))
          [[unlikely]] {
        return AmdR600BlitStatus::BadArgument;
      }
      cs.framebuffer(width, height, bound);
    }
    const Rect r{box.x, box.y, box.x + box.w, box.y + box.h, 0, 0, 0, 0, 0, 0};
    const AmdR600BlitStatus s = draw_rect(cs, upload, r, q.clear_depth ? q.depth_value : kF32Zero, width, height, q.predicated);
    if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
  }
  if (fast) {
    cs.db_special_off();
    result->depth_fast_cleared = true;
  }
  for (uint32_t n = 0; n < 8; ++n) {
    if ((q.clear_colour & (1u << n)) && !q.colour[n]->fmask) result->no_expansion |= static_cast<uint8_t>(1u << n);
  }
  return stream_status(cs);
}

// --- Buffers ---------------------------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::copy_buffer(AmdR600CommandStream& cs, AmdR600BufferRef dst, AmdR600BufferRef src, uint64_t bytes) {
  if (bytes == 0) return AmdR600BlitStatus::Ok;
  constexpr uint64_t kLimit = uint64_t{1} << 40;
  if (dst.offset >= kLimit || src.offset >= kLimit || bytes > kLimit - dst.offset || bytes > kLimit - src.offset) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  for (uint64_t done = 0; done < bytes;) {
    const uint64_t left = bytes - done;
    const uint32_t n = left > kMaxCpDmaBytes ? kMaxCpDmaBytes : static_cast<uint32_t>(left);
    cs.cp_dma({dst.handle, dst.offset + done}, {src.handle, src.offset + done}, n, done + n == bytes);
    done += n;
  }
  cs.wait_until(r6::kWaitUntil_WaitCpDmaIdleBit.place(1));
  return stream_status(cs);
}

AmdR600BlitStatus AmdR600Blitter::clear_buffer(AmdR600CommandStream& cs, AmdR600UploadArena& upload, AmdR600BufferRef dst,
                                               uint64_t bytes, const uint32_t* value, uint32_t components) {
  if (components == 0 || components > kBlitFillComponents || !value) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (bytes == 0) return AmdR600BlitStatus::Ok;
  const uint64_t element = uint64_t{4} * components;
  if ((dst.offset & 3) != 0 || bytes % element != 0) return AmdR600BlitStatus::Unsupported;   // the CPU writes the buffer
  // Stream-out buffer base 256-byte aligned; the start is a dword offset in it. The size register is in dwords (32 bits).
  const uint64_t base = dst.offset & ~uint64_t{0xFF};
  const uint64_t start_words = (dst.offset - base) / 4;
  if (dst.offset >= (uint64_t{1} << 40) || bytes / 4 > 0xFFFFFFFFull - start_words) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  const uint64_t end_words = start_words + bytes / 4;
  const uint64_t points = bytes / element;
  if (points > 0xFFFFFFFFull) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  AmdR600BufferRef value_at, filled_at;
  ArrayView<uint32_t> data, filled;
  if (!upload.take(element, 16, &value_at, &data) || !upload.take(4, 4, &filled_at, &filled)) [[unlikely]] {
    return AmdR600BlitStatus::UploadFull;
  }
  for (uint32_t c = 0; c < components; ++c) data[c] = value[c];
  // Three components: MEM_STREAM writes four with junk at the end (ELEM_SIZE 3), which would run past the last element, so three
  // single-component passes with a 3-dword stride write them one channel at a time.
  const uint32_t passes = components == 3 ? 3 : 1;
  const uint32_t per_pass = components == 3 ? 1 : components;
  common_state(cs, 1, 1, true);
  cs.depth_target_off();
  unbind_colour_from(cs, 0);
  colour_blend(cs, 0);
  cs.depth_stencil(AmdR600DepthStencilState{}, AmdR600PixelShaderOutputs{}, false, false);
  for (uint32_t pass = 0; pass < passes; ++pass) {
    AmdR600BufferRef from = value_at;
    from.offset += 4u * pass;
    bind_programs(cs, shaders_.fill_fetch[per_pass - 1], shaders_.fill_vertex[per_pass - 1], shaders_.empty, 0, false, false);
    cs.vertex_buffer(0, from, per_pass * 4, 0);   // stride 0: every point reads the same value
    const AmdR600BufferRef so[1] = {{dst.handle, base}};
    const uint32_t offset[1] = {static_cast<uint32_t>(start_words + pass)};
    const uint32_t size[1] = {static_cast<uint32_t>(end_words - start_words - pass)};
    const uint32_t stride[1] = {components};
    cs.streamout_begin(ArrayView<const AmdR600BufferRef>(so, 1), ArrayView<const uint32_t>(size, 1), ArrayView<const uint32_t>(stride, 1),
                       ArrayView<const uint32_t>(offset, 1), nullptr);
    AmdR600Draw d;
    d.primitive = kPrimPointList;
    d.count = static_cast<uint32_t>(points);
    cs.draw(d);
    const AmdR600BufferRef filled_ref[1] = {filled_at};
    cs.streamout_end(ArrayView<const AmdR600BufferRef>(filled_ref, 1));
  }
  cs.flush(kFlushStreamOut);
  return stream_status(cs);
}

// --- Copies and blits ------------------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::copy_layers(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                              uint32_t dst_level, const AmdR600Box& db, const AmdR600BlitSurface& src,
                                              uint32_t src_level, const AmdR600Box& sb, AmdR600FormatId dst_format,
                                              AmdR600FormatId src_format, uint32_t divide_x, uint32_t divide_y, bool linear,
                                              bool predicated) {
  const AmdR600Level* dl = level_of(dst, dst_level);
  AmdR600TextureView view;
  if (!dl || !texture_view(src, src_level, src_format, divide_x, divide_y, &view)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  const uint32_t tw = ceil_div(dl->width, divide_x), th = ceil_div(dl->height, divide_y);
  const bool depth_out = dst.depth_buffer;
  const bool msaa = src.samples > 1;
  // Whatever rendered into the source must be visible to the texture unit.
  cs.flush(kFlushColour | kFlushDepth | kFlushTextures);
  common_state(cs, dst.samples, static_cast<uint8_t>((1u << dst.samples) - 1), false);
  const AmdR600BlitProgram& ps = depth_out ? shaders_.copy_depth : msaa ? shaders_.copy_msaa : shaders_.copy;
  bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, ps, depth_out ? 0 : 1, depth_out, true);
  cs.texture(AmdR600ProgramStage::Pixel, 0, view);
  AmdR600Sampler sampler;
  sampler.wrap[0] = sampler.wrap[1] = sampler.wrap[2] = kWrapClampLastTexel;
  sampler.mag = sampler.min = linear ? kFilterBilinear : kFilterPoint;
  sampler.mip = 0;
  sampler.array_target = layer_kind(src.kind);
  cs.sampler(AmdR600ProgramStage::Pixel, 0, sampler);
  AmdR600PixelShaderOutputs outputs;
  outputs.exports_depth = depth_out;
  AmdR600DepthStencilState ds;
  if (depth_out) {
    ds.depth_test = true;
    ds.depth_write = true;
    ds.depth_func = kFuncAlways;
    cs.depth_stencil(ds, outputs, dst.htile && dst_level == 0, false);
    unbind_colour_from(cs, 0);
    colour_blend(cs, 0);
  } else {
    cs.depth_target_off();
    unbind_colour_from(cs, 1);
    colour_blend(cs, 0xF);
    cs.depth_stencil(ds, outputs, false, false);
  }
  for (int32_t i = 0; i < db.d; ++i) {
    const uint32_t layer = static_cast<uint32_t>(db.z + i);
    const bool bound = depth_out ? depth_target(cs, dst, dst_level, layer, layer, dst.depth_clear_value)
                                 : colour_target(cs, 0, dst, dst_level, layer, layer, dst_format);
    if (!bound) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    cs.framebuffer(tw, th, depth_out ? 0 : 1);
    // The layer coordinate: an array index, or the centre of a volume slice (unnormalised).
    F layer_coord = f_from_int(sb.z + i);
    if (src.kind == AmdR600SurfaceKind::Volume) layer_coord = f_add(layer_coord, kF32Half);
    for (uint32_t sample = 0; sample < src.samples; ++sample) {
      if (msaa) cs.multisample(src.samples, static_cast<uint8_t>(1u << sample));
      const Rect r{db.x, db.y, db.x + db.w, db.y + db.h, f_from_int(sb.x), f_from_int(sb.y), f_from_int(sb.x + sb.w),
                   f_from_int(sb.y + sb.h), layer_coord, f_from_int(sample)};
      const AmdR600BlitStatus s = draw_rect(cs, upload, r, kF32Zero, tw, th, predicated);
      if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
    }
  }
  cs.flush(depth_out ? (kFlushDepth | kFlushDepthMeta) : kFlushColour);
  return stream_status(cs);
}

AmdR600BlitStatus AmdR600Blitter::copy_region(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                              uint32_t dst_level, int32_t dst_x, int32_t dst_y, int32_t dst_z,
                                              const AmdR600BlitSurface& src, uint32_t src_level, const AmdR600Box& src_box) {
  const AmdR600Level* sl = level_of(src, src_level);
  const AmdR600Level* dl = level_of(dst, dst_level);
  if (!sl || !dl || src.samples != dst.samples || !box_inside(*sl, src_box)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  const AmdR600Box dst_box{dst_x, dst_y, dst_z, src_box.w, src_box.h, src_box.d};
  // A destination box may run past the level by the block remainder (a compressed level smaller than a block).
  if (!box_inside(*dl, dst_box)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (src.depth_buffer && !depth_samplable_in_place(src.format, src.samples)) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;   // flush_depth() into a samplable copy first
  }
  if (dst.depth_buffer) {
    // Written through the depth export of the copy shader: depth-only formats; nothing in 11.15 writes stencil from a draw.
    AmdR600DepthFormat df;
    if (!depth_format(dst.format, &df) || dst.format != src.format) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    if (df.has_stencil) return AmdR600BlitStatus::Unsupported;
    return copy_layers(cs, upload, dst, dst_level, dst_box, src, src_level, src_box, dst.format, src.format, 1, 1, false, false);
  }
  if (src.depth_buffer) {
    // A samplable depth buffer (16 or 32F) into a colour-layout surface of the same format: the depth value is exact either way.
    if (dst.format != src.format) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    return copy_layers(cs, upload, dst, dst_level, dst_box, src, src_level, src_box, dst.format, src.format, 1, 1, false, false);
  }
  AmdR600CopyFormat sc, dc;
  if (!copy_format(src.format, src.block, &sc) || !copy_format(dst.format, dst.block, &dc)) return AmdR600BlitStatus::Unsupported;
  if (sc.format != dc.format || sc.divide_x != dc.divide_x || sc.divide_y != dc.divide_y) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;   // not the same element size: no bit-exact copy
  }
  if (src.samples > 1 && src.fmask) {
    const AmdR600BlitStatus e = expand_colour(cs, upload, src, src_level, static_cast<uint32_t>(src_box.z),
                                              static_cast<uint32_t>(src_box.z + src_box.d - 1));
    if (e != AmdR600BlitStatus::Ok) [[unlikely]] return e;
  }
  // Coordinates and sizes in elements (blocks): the copy of a partial block at the edge of a level rounds up.
  auto scale = [&](const AmdR600Box& b) {
    AmdR600Box out = b;
    out.x = b.x / static_cast<int32_t>(sc.divide_x);
    out.y = b.y / static_cast<int32_t>(sc.divide_y);
    out.w = static_cast<int32_t>(ceil_div(static_cast<uint32_t>(b.w), sc.divide_x));
    out.h = static_cast<int32_t>(ceil_div(static_cast<uint32_t>(b.h), sc.divide_y));
    return out;
  };
  if ((src_box.x % static_cast<int32_t>(sc.divide_x)) != 0 || (src_box.y % static_cast<int32_t>(sc.divide_y)) != 0 ||
      (dst_x % static_cast<int32_t>(sc.divide_x)) != 0 || (dst_y % static_cast<int32_t>(sc.divide_y)) != 0) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;   // compressed copies start on block boundaries
  }
  return copy_layers(cs, upload, dst, dst_level, scale(dst_box), src, src_level, scale(src_box), sc.format, sc.format, sc.divide_x,
                     sc.divide_y, false, false);
}

AmdR600BlitStatus AmdR600Blitter::blit(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600BlitSurface& dst,
                                       uint32_t dst_level, const AmdR600Box& dst_box, const AmdR600BlitSurface& src, uint32_t src_level,
                                       const AmdR600Box& src_box, bool linear, bool predicated) {
  const AmdR600Level* sl = level_of(src, src_level);
  const AmdR600Level* dl = level_of(dst, dst_level);
  if (!sl || !dl || dst_box.d <= 0 || dst_box.d != src_box.d || dst_box.z < 0 || src_box.z < 0 ||
      static_cast<uint64_t>(dst_box.z) + static_cast<uint64_t>(dst_box.d) > dl->depth ||
      static_cast<uint64_t>(src_box.z) + static_cast<uint64_t>(src_box.d) > sl->depth || dst_box.w == 0 || dst_box.h == 0) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  if (src.samples != dst.samples) [[unlikely]] return AmdR600BlitStatus::BadArgument;   // MSAA to single sample: resolve()
  if (src.depth_buffer && !depth_samplable_in_place(src.format, src.samples)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (dst.depth_buffer) {
    AmdR600DepthFormat df;
    if (!depth_format(dst.format, &df)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
    if (df.has_stencil) return AmdR600BlitStatus::Unsupported;
  } else {
    AmdR600ColourFormat cf;
    if (!colour_format(dst.format, chip_.generation(), &cf)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  }
  if (src.samples > 1 && src.fmask) {
    const AmdR600BlitStatus e = expand_colour(cs, upload, src, src_level, static_cast<uint32_t>(src_box.z),
                                              static_cast<uint32_t>(src_box.z + src_box.d - 1));
    if (e != AmdR600BlitStatus::Ok) [[unlikely]] return e;
  }
  return copy_layers(cs, upload, dst, dst_level, dst_box, src, src_level, src_box, dst.format, src.format, 1, 1, linear, predicated);
}

// --- MSAA resolve ----------------------------------------------------------------------------------------------------------------
AmdR600BlitStatus AmdR600Blitter::resolve(AmdR600CommandStream& cs, AmdR600UploadArena& upload, const AmdR600ResolveRequest& q) {
  if (!resolve_in_hardware(q)) [[unlikely]] return AmdR600BlitStatus::Unsupported;
  const AmdR600BlitSurface& src = *q.src;
  const AmdR600BlitSurface& dst = *q.dst;
  const AmdR600Level* dl = level_of(dst, q.dst_level);
  const AmdR600Level* sl = level_of(src, q.src_level);
  const bool r6 = !chip_.r7xx();
  cs.flush(kFlushColour | kFlushColourMeta);
  common_state(cs, src.samples, static_cast<uint8_t>((1u << src.samples) - 1), false);
  cs.depth_target_off();
  unbind_colour_from(cs, 2);
  bind_programs(cs, shaders_.rect_fetch, shaders_.rect_vertex, shaders_.pass, 1, false, true);
  cs.depth_stencil(AmdR600DepthStencilState{}, AmdR600PixelShaderOutputs{}, false, false);
  // Blend: R6xx enables blending on buffers 0 and 1 with ADD and all factors ZERO; R7xx needs none and writes buffer 0's mask.
  AmdR600BlendState blend;
  blend.colour_mask = r6 ? 0xFF : 0xF;
  if (r6) {
    blend.independent = true;
    for (uint32_t n = 0; n < 2; ++n) {
      blend.target[n].enable = true;
      blend.target[n].colour_src = 0;
      blend.target[n].colour_dst = 0;
      blend.target[n].colour_func = 0;
      blend.target[n].alpha_src = 0;
      blend.target[n].alpha_dst = 0;
      blend.target[n].alpha_func = 0;
    }
  }
  cs.blend(blend);
  if (!colour_target(cs, 0, src, q.src_level, 0, 0, src.format)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  if (r6) {
    // R6xx locks up unless the destination has CMASK and FMASK: scratch ones sized for the surface (FMASK as for 8 samples, Mesa
    // r600_state.c), the CMASK filled with 0xCC.
    AmdR600Cmask cmask;
    AmdR600Fmask fmask;
    if (!cmask_layout(dl->width, dl->height, 1, tiling_, &cmask) || !fmask_layout(dl->width, dl->height, 1, 8, tiling_, &fmask))
        [[unlikely]] {
      return AmdR600BlitStatus::BadArgument;
    }
    AmdR600BufferRef cmask_at, fmask_at;
    ArrayView<uint32_t> cmask_words, fmask_words;
    const uint64_t cmask_align = cmask.alignment < 256 ? 256 : cmask.alignment;
    const uint64_t fmask_align = fmask.alignment < 256 ? 256 : fmask.alignment;
    if (!upload.take((cmask.bytes + 3) & ~uint64_t{3}, cmask_align, &cmask_at, &cmask_words) ||
        !upload.take((fmask.bytes + 3) & ~uint64_t{3}, fmask_align, &fmask_at, &fmask_words)) [[unlikely]] {
      return AmdR600BlitStatus::UploadFull;
    }
    cmask_words.fill(0xCCCCCCCCu);
    AmdR600BlitSurface scratch = dst;
    scratch.cmask = scratch.fmask = true;
    scratch.cmask_at = cmask_at;
    scratch.fmask_at = fmask_at;
    scratch.cmask_block_max = cmask.block_max;
    scratch.fmask_tile_max = fmask.tile_max;
    if (q.dst_level != 0 || !colour_target(cs, 1, scratch, 0, 0, 0, dst.format)) [[unlikely]] return AmdR600BlitStatus::BadArgument;
  } else if (!colour_target(cs, 1, dst, q.dst_level, 0, 0, dst.format)) [[unlikely]] {
    return AmdR600BlitStatus::BadArgument;
  }
  cs.framebuffer(dl->width, dl->height, 1);
  cs.cb_special(st::kCbColorControl_SpecialResolveBox, r6 ? 0xFF : 0xF, r6 ? 0xFF : 0xF);
  const Rect r{0, 0, static_cast<int32_t>(sl->width), static_cast<int32_t>(sl->height), 0, 0, 0, 0, 0, 0};
  const AmdR600BlitStatus s = draw_rect(cs, upload, r, kF32Zero, dl->width, dl->height, q.predicated);
  if (s != AmdR600BlitStatus::Ok) [[unlikely]] return s;
  cs.cb_special_off();
  cs.flush(kFlushColour | kFlushColourMeta);
  return stream_status(cs);
}

}  // namespace hardware::amd_r600
