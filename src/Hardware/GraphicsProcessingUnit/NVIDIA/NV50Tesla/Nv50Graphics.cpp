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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50MethodTable.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"

namespace hardware::nv_nv50 {

namespace d3 = mthd_d3;
namespace d2 = mthd_d2;
namespace mf = mthd_m2mf;
namespace cp = mthd_compute;

const char* nv50_gfx_status_name(Nv50GfxStatus status) {
  switch (status) {
    case Nv50GfxStatus::Ok: return "ok";
    case Nv50GfxStatus::BadArgument: return "bad argument";
    case Nv50GfxStatus::DataError: return "data error";
    case Nv50GfxStatus::Unsupported: return "unsupported";
    case Nv50GfxStatus::Overflow: return "pushbuffer full";
  }
  return "?";
}

Nv50GfxClasses nv50_gfx_classes(const Nv50Chip& chip) {
  Nv50GfxClasses c;
  c.three_d = chip.row != nullptr ? chip.row->class_3d : 0;
  c.two_d = chip.class_2d;
  c.m2mf = chip.class_m2mf;
  const bool gt21x = chip.chipset == 0xa3 || chip.chipset == 0xa5 || chip.chipset == 0xa8;
  c.compute = gt21x && chip.compute_class_gt214 != 0 ? chip.compute_class_gt214 : chip.compute_class;
  c.tag = nv50_chip_tag(chip);
  return c;
}

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;
constexpr uint32_t hi(uint64_t a) { return static_cast<uint32_t>(a >> 32); }
constexpr uint32_t lo(uint64_t a) { return static_cast<uint32_t>(a); }
constexpr bool fits40(uint64_t a) { return a < kAddressLimit; }
// [address, address + bytes) inside the 40-bit VM, with no wrap.
constexpr bool range40(uint64_t a, uint64_t bytes) { return a < kAddressLimit && bytes <= kAddressLimit - a; }
constexpr bool aligned(uint64_t a, uint64_t alignment) { return (a & (alignment - 1)) == 0; }
constexpr uint32_t at(uint32_t base, uint32_t stride, uint32_t i) { return base + stride * i; }
constexpr bool at_least(Nv50ChipTag chip, Nv50ChipTag since) { return static_cast<uint8_t>(chip) >= static_cast<uint8_t>(since); }

// The array strides of the compute class's GLOBAL group (Methods companion: 0x0400 + i*0x20, 16 windows) and USER_PARAM (0x0600 + i*4).
constexpr uint32_t kGlobalStride = 0x20, kGlobalWindows = 16, kUserParams = 64;

// A method stream on one subchannel that keeps going until the pushbuffer is full and then gives back everything it wrote.
class Stream {
 public:
  Stream(Nv50PushBuffer& push, uint32_t subchannel) : push_(push), start_(push.size()), subchannel_(subchannel) {}
  void subchannel(uint32_t s) { subchannel_ = s; }
  void m(uint32_t method, uint32_t value) {
    if (ok_) ok_ = push_.single(subchannel_, method, value);
  }
  template <uint64_t N>
  void seq(uint32_t method, const uint32_t (&values)[N]) {
    if (ok_) ok_ = push_.increasing(subchannel_, method, ArrayView<const uint32_t>(values, N));
  }
  void seqv(uint32_t method, ArrayView<const uint32_t> values) {
    if (ok_) ok_ = push_.increasing(subchannel_, method, values);
  }
  // Non-increasing, split into headers of at most 2047 words.
  void ni(uint32_t method, ArrayView<const uint32_t> values) {
    for (uint64_t i = 0; ok_ && i < values.size(); i += Nv50PushBuffer::kMaxCount) {
      const uint64_t n = values.size() - i < Nv50PushBuffer::kMaxCount ? values.size() - i : Nv50PushBuffer::kMaxCount;
      ok_ = push_.non_increasing(subchannel_, method, values.subview(i, n));
    }
  }
  // Little-endian bytes packed into words (the last one zero-padded), sent non-increasing in batches.
  void ni_bytes(uint32_t method, ArrayView<const uint8_t> bytes) {
    uint32_t words[kBatch];
    for (uint64_t i = 0; ok_ && i < bytes.size();) {
      uint32_t n = 0;
      for (; n < kBatch && i < bytes.size(); ++n) {
        uint32_t w = 0;
        for (uint32_t b = 0; b < 4 && i < bytes.size(); ++b, ++i) w |= uint32_t{bytes[i]} << (8 * b);
        words[n] = w;
      }
      ni(method, ArrayView<const uint32_t>(words, n));
    }
  }
  void address(uint32_t method_high, uint64_t a) { seq(method_high, {hi(a), lo(a)}); }
  // Words collected on the stack before a header is written (kept small: this runs on kernel stacks).
  static constexpr uint32_t kBatch = 128;
  [[nodiscard]] Nv50GfxStatus finish() {
    if (!ok_) [[unlikely]] {
      push_.truncate(start_);
      return Nv50GfxStatus::Overflow;
    }
    return Nv50GfxStatus::Ok;
  }

 private:
  Nv50PushBuffer& push_;
  uint32_t start_;
  uint32_t subchannel_;
  bool ok_ = true;
};

constexpr uint32_t log2_floor(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }
constexpr uint64_t next_pow2(uint64_t v) { return v <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(v - 1)); }

// The 128-bit surface formats (RGBA32 / RGBX32, Formats companion 0xc0-0xc5) and the 8-sample multisample modes (MS8, MS8_ALT,
// MS8_CS8, MS8_CS24).
constexpr bool bpp128(uint32_t format) { return format >= fmt::SURFACE_FORMAT_RGBA32_FLOAT && format <= fmt::SURFACE_FORMAT_RGBX32_UINT; }
constexpr bool ms8(uint32_t mode) { return mode == 0x3 || mode == 0x4 || mode == 0xa || mode == 0xb; }
// The MULTISAMPLE_MODE values of the Methods companion.
constexpr bool ms_mode_valid(uint32_t mode) { return mode <= 0xb && mode != 0x7; }

}  // namespace

// ---- Scratch memory (11.6) ----

bool nv50_scratch_sizes(uint32_t graph_units, uint32_t temporaries, Nv50ScratchSizes* out) {
  if (out == nullptr || temporaries == 0 || temporaries > 128) [[unlikely]] return false;
  const uint32_t tps = static_cast<uint32_t>(__builtin_popcount(graph_units & 0xffffu));
  const uint32_t mps = static_cast<uint32_t>(__builtin_popcount((graph_units >> 24) & 0xfu));
  if (tps == 0 || mps == 0) [[unlikely]] return false;
  Nv50ScratchSizes s;
  s.tps = tps;
  s.tps_pow2 = static_cast<uint32_t>(next_pow2(tps));
  s.mps_per_tp = mps;
  s.tls_per_thread = static_cast<uint32_t>(next_pow2(uint64_t{temporaries} * 16));
  s.local_size_log = log2_floor(s.tls_per_thread / 8);
  const uint64_t threads = uint64_t{s.tps_pow2} * mps * 32 * 32;
  s.tls_bytes = uint64_t{s.tls_per_thread} * threads;
  s.stack_bytes = uint64_t{s.tps_pow2} * mps * 32 * 64 * 8;
  *out = s;
  return true;
}

// ---- Initial state (7.5, 11.9) ----

Nv50GfxStatus nv50_emit_initial_state(Nv50PushBuffer& push, const Nv50InitialState& state) {
  const Nv50ChannelObjects& o = state.objects;
  const Nv50ChannelMemory& m = state.memory;
  const bool compute = o.compute != 0;
  if (state.classes.three_d == 0 || o.m2mf == 0 || o.two_d == 0 || o.three_d == 0 || o.vm == 0) [[unlikely]] return Nv50GfxStatus::BadArgument;
  if (!range40(m.code, kNv50CodeBufferBytes) || !aligned(m.code, 256) || !range40(m.uniforms, kNv50UniformBufferBytes) ||
      !aligned(m.uniforms, 256) || !range40(m.textures, kNv50TextureTablesBytes) || !aligned(m.textures, 32) ||
      !range40(m.fence, kNv50FenceBytes) || !aligned(m.fence, 16) || !range40(m.tls, m.tls_bytes) || m.tls_bytes == 0 ||
      !fits40(m.stack) || m.local_size_log > 0xf) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  // 11.9 step 5: the compute class's TLS starts 64 KiB into the buffer.
  if (compute && m.tls_bytes <= 0x10000) [[unlikely]] return Nv50GfxStatus::BadArgument;

  Stream s(push, kNv50SubcM2mf);
  // Step 1: M2MF.
  s.m(mthd_common::OBJECT, o.m2mf);
  s.seq(mf::DMA_NOTIFY, {o.notifier, o.vm, o.vm});   // DMA_NOTIFY, DMA_BUFFER_IN, DMA_BUFFER_OUT

  // Step 2: 2D.
  s.subchannel(kNv50Subc2d);
  s.m(mthd_common::OBJECT, o.two_d);
  s.seq(d2::DMA_NOTIFY, {o.notifier, o.vm, o.vm});   // DMA_NOTIFY, DMA_DST, DMA_SRC
  s.m(d2::OPERATION, d2::OPERATION_SRCCOPY);
  s.m(d2::CLIP_ENABLE, 0);
  s.m(d2::COLOR_KEY_ENABLE, 0);
  s.m(d2::SET_PIXELS_FROM_MEMORY_SAFE_OVERLAP, 1);
  s.m(d2::COND_MODE, d2::COND_MODE_ALWAYS.mask());

  // Step 3: 3D.
  s.subchannel(kNv50Subc3d);
  s.m(mthd_common::OBJECT, o.three_d);
  s.m(d3::COND_MODE, d3::COND_MODE_ALWAYS.mask());
  s.m(d3::DMA_NOTIFY, o.notifier);
  {
    uint32_t dma[11];
    for (uint32_t& w : dma) w = o.vm;
    s.seq(d3::DMA_ZETA, dma);   // DMA_ZETA .. DMA_CLIPID
    uint32_t color[d3::DMA_COLOR_ARRAY_COUNT];
    for (uint32_t& w : color) w = o.vm;
    s.seq(d3::DMA_COLOR, color);
  }
  s.m(d3::REG_MODE, d3::REG_MODE_STRIPED.mask());
  s.m(d3::UNK1400_LANES, 0xf);
  s.m(d3::WATCHDOG_TIMER, 0x18);

  // Step 4: render-target defaults.
  const uint32_t comp = state.compression_tags ? 1 : 0;
  s.m(d3::ZETA_COMP_ENABLE, comp);
  {
    uint32_t rt[d3::RT_COMP_ENABLE_ARRAY_COUNT];
    for (uint32_t& w : rt) w = comp;
    s.seq(d3::RT_COMP_ENABLE, rt);
  }
  s.m(d3::RT_CONTROL, 1);
  s.m(d3::CSAA_ENABLE, 0);
  s.m(d3::MULTISAMPLE_ENABLE, 0);
  s.m(d3::MULTISAMPLE_MODE, d3::MULTISAMPLE_MODE_MS1);
  s.m(d3::MULTISAMPLE_CTRL, 0);
  s.m(d3::PRIM_RESTART_WITH_DRAW_ARRAYS, 1);
  s.m(d3::BLEND_SEPARATE_ALPHA, 1);
  if (at_least(state.classes.tag, Nv50ChipTag::Gt200)) s.m(d3::TEX_MISC, 0);   // 8397 and later

  // Step 5.
  s.m(d3::SCREEN_Y_CONTROL, 0);
  s.seq(d3::WINDOW_OFFSET_X, {0, 0});
  s.m(d3::ZCULL_REGION, 0x3f);

  // Step 6: one code buffer, 512 KiB per stage.
  s.address(d3::VP_ADDRESS_HIGH, nv50_code_segment(m.code, Nv50Stage::Vertex));
  s.address(d3::GP_ADDRESS_HIGH, nv50_code_segment(m.code, Nv50Stage::Geometry));
  s.address(d3::FP_ADDRESS_HIGH, nv50_code_segment(m.code, Nv50Stage::Fragment));

  // Step 7: scratch memory.
  s.seq(d3::LOCAL_ADDRESS_HIGH, {hi(m.tls), lo(m.tls), m.local_size_log});
  s.seq(d3::STACK_ADDRESS_HIGH, {hi(m.stack), lo(m.stack), 4});

  // Step 8: constant buffer slots 123-127, slot 127 as c[15] of VP, GP and FP, the zero vector for vertices out of range.
  for (uint32_t i = 0; i < 5; ++i) {
    const uint64_t a = m.uniforms + (uint64_t{i} << 16);
    s.seq(d3::CB_DEF_ADDRESS_HIGH, {hi(a), lo(a), ((kNv50CbSlotVp + i) << 16) | 0});
  }
  {
    const uint32_t link[3] = {(kNv50CbSlotAux << 12) | 0xf01, (kNv50CbSlotAux << 12) | 0xf21, (kNv50CbSlotAux << 12) | 0xf31};
    s.ni(d3::SET_PROGRAM_CB, ArrayView<const uint32_t>(link, 3));
    const uint32_t zero[4] = {0, 0, 0, 0};
    s.m(d3::CB_ADDR, ((kNv50AuxRunoutOffset / 4) << 8) | kNv50CbSlotAux);
    s.ni(d3::CB_DATA, ArrayView<const uint32_t>(zero, 4));
    s.address(d3::VERTEX_RUNOUT_ADDRESS_HIGH, m.uniforms + (uint64_t{4} << 16) + kNv50AuxRunoutOffset);
  }

  // Step 9: textures (32 textures and 16 samplers per stage), TIC then TSC 64 KiB later.
  s.seq(d3::TEX_LIMITS, {0x54, 0x54, 0x54});
  s.seq(d3::TIC_ADDRESS_HIGH, {hi(m.textures), lo(m.textures), kNv50TicEntries - 1});
  const uint64_t tsc = m.textures + 0x10000;
  s.seq(d3::TSC_ADDRESS_HIGH, {hi(tsc), lo(tsc), kNv50TscEntries - 1});
  s.m(d3::LINKED_TSC, 0);

  // Step 10: clip rectangles.
  s.m(d3::CLIP_RECTS_EN, 0);
  s.m(d3::CLIP_RECTS_MODE, d3::CLIP_RECTS_MODE_INSIDE_ANY);
  {
    uint32_t rects[2 * d3::CLIP_RECT_HORIZ_ARRAY_COUNT] = {};
    s.seq(d3::CLIP_RECT_HORIZ, rects);   // HORIZ / VERT pairs of all 8, stride 8
  }
  s.m(d3::CLIPID_ENABLE, 0);

  // Step 11: viewports.
  s.m(d3::VIEWPORT_TRANSFORM_EN, 1);
  for (uint32_t i = 0; i < d3::VIEWPORT_HORIZ_ARRAY_COUNT; ++i)
    s.seq(at(d3::VIEWPORT_HORIZ, d3::VIEWPORT_HORIZ_ARRAY_STRIDE, i), {8192u << 16, 8192u << 16, kNv50FloatZero, kNv50FloatOne});

  // Step 12.
  s.m(d3::VIEW_VOLUME_CLIP_CTRL, 0x1080);
  s.m(d3::CLEAR_FLAGS, d3::CLEAR_FLAGS_CLEAR_RECT.encode(d3::CLEAR_FLAGS_CLEAR_RECT_VIEWPORT));
  s.seq(d3::SCISSOR_ENABLE, {1, 8192u << 16, 8192u << 16});

  // Step 13.
  s.m(d3::RASTERIZE_ENABLE, 1);
  s.m(d3::POINT_RASTER_RULES, d3::POINT_RASTER_RULES_OGL);
  s.m(d3::FRAG_COLOR_CLAMP_EN, 0x11111111);
  s.m(d3::EDGEFLAG, 1);
  s.m(d3::VB_ELEMENT_BASE, 0);
  if (at_least(state.classes.tag, Nv50ChipTag::G84)) s.m(d3::VERTEX_ID_BASE, 0);   // 8297 and later
  s.m(d3::UNK0FDC, 1);
  s.m(d3::UNK19C0, 1);

  // Step 14: the query (fence) buffer.
  s.address(d3::QUERY_ADDRESS_HIGH, m.fence);

  if (compute) {
    s.subchannel(kNv50SubcCompute);
    // 11.9 step 1.
    s.m(mthd_common::OBJECT, o.compute);
    s.m(cp::UNK02A0, 1);
    s.m(cp::DMA_STACK, o.vm);
    s.seq(cp::STACK_ADDRESS_HIGH, {hi(m.stack), lo(m.stack), 4});   // STACK_ADDRESS_HIGH, _LOW, STACK_SIZE_LOG
    s.m(cp::UNK0290, 1);
    s.m(cp::LANES32_ENABLE, 1);
    s.m(cp::REG_MODE, cp::REG_MODE_STRIPED.mask());
    s.m(cp::UNK0384, 0x100);
    // Step 2: global windows 0-14 empty, 15 the whole address space.
    s.m(cp::DMA_GLOBAL, o.vm);
    for (uint32_t i = 0; i < kGlobalWindows; ++i) {
      const uint32_t base = at(cp::GLOBAL_ADDRESS_HIGH, kGlobalStride, i);
      s.seq(base, {0, 0});
      s.m(base + (cp::GLOBAL_LIMIT - cp::GLOBAL_ADDRESS_HIGH), i == kGlobalWindows - 1 ? 0xffffffffu : 0);
      s.m(base + (cp::GLOBAL_MODE - cp::GLOBAL_ADDRESS_HIGH), 1);   // LINEAR
    }
    // Step 3.
    s.m(cp::LOCAL_WARPS_LOG_ALLOC, 7);
    s.m(cp::LOCAL_WARPS_NO_CLAMP, 1);
    s.m(cp::STACK_WARPS_LOG_ALLOC, 7);
    s.m(cp::STACK_WARPS_NO_CLAMP, 1);
    s.m(cp::USER_PARAM_COUNT, 0);
    // Step 4: the same texture tables as the 3D class.
    s.m(cp::DMA_TEXTURE, o.vm);
    s.m(cp::TEX_LIMITS, 0x54);
    s.m(cp::LINKED_TSC, 0);
    s.m(cp::DMA_TIC, o.vm);
    s.seq(cp::TIC_ADDRESS_HIGH, {hi(m.textures), lo(m.textures), kNv50TicEntries - 1});
    s.m(cp::DMA_TSC, o.vm);
    s.seq(cp::TSC_ADDRESS_HIGH, {hi(tsc), lo(tsc), kNv50TscEntries - 1});
    // Step 5: the TLS after the 3D class's first 64 KiB.
    s.m(cp::DMA_CODE_CB, o.vm);
    s.m(cp::DMA_LOCAL, o.vm);
    const uint64_t local = m.tls + 0x10000;
    s.seq(cp::LOCAL_ADDRESS_HIGH, {hi(local), lo(local), m.local_size_log});
    // Step 6: slot 126 holds the compute parameters.
    const uint64_t cb = m.uniforms + (uint64_t{3} << 16);
    s.seq(cp::CB_DEF_ADDRESS_HIGH, {hi(cb), lo(cb), (kNv50CbSlotCompute << 16) | 0});
    // Step 7: the compute fence after the 3D one.
    s.m(cp::DMA_QUERY, o.vm);
    s.address(cp::QUERY_ADDRESS_HIGH, m.fence + 16);
  }
  return s.finish();
}

// ---- Render targets (11.1) ----

Nv50GfxStatus nv50_emit_framebuffer(Nv50PushBuffer& push, const Nv50Framebuffer& fb, uint32_t* data_error) {
  if (data_error == nullptr) [[unlikely]] return Nv50GfxStatus::BadArgument;
  *data_error = 0;
  if (fb.color_count > 8 || fb.layers == 0 || fb.layers > 0xffff || !ms_mode_valid(fb.ms_mode) || fb.width > 0xffff || fb.height > 0xffff)
      [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  bool any_linear = false, any_tiled = false, any_128 = false;
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    const Nv50ColorTarget& rt = fb.color[i];
    if (!fits40(rt.address) || rt.format > 0xff || (rt.layer_stride & 3) != 0 || rt.height > 0xffff) [[unlikely]]
      return Nv50GfxStatus::BadArgument;
    if (rt.linear ? (rt.pitch == 0 || !d3::RT_HORIZ_WIDTH.fits(rt.pitch)) : (!nv50_tile_mode_valid(rt.tile_mode) || !d3::RT_HORIZ_WIDTH.fits(rt.width)))
        [[unlikely]]
      return Nv50GfxStatus::BadArgument;
    any_linear |= rt.linear;
    any_tiled |= !rt.linear;
    any_128 |= bpp128(rt.format);
  }
  if (fb.has_depth) {
    const Nv50DepthTarget& z = fb.depth;
    if (!fits40(z.address) || z.format > 0xff || (z.layer_stride & 3) != 0 || !nv50_tile_mode_valid(z.tile_mode) || z.layers == 0 ||
        z.layers > 0xffff) [[unlikely]]
      return Nv50GfxStatus::BadArgument;
  }
  // The DATA_ERROR rules of 11.1.
  uint32_t error = 0;
  if (any_linear && any_tiled) error = fmt::PGRAPH_DATA_ERROR_RT_TYPES_MISMATCH;
  else if (any_linear && fb.has_depth) error = fmt::PGRAPH_DATA_ERROR_RT_PITCH_WITH_ZETA;
  else if (any_linear && fb.ms_mode != d3::MULTISAMPLE_MODE_MS1) error = fmt::PGRAPH_DATA_ERROR_RT_PITCH_WITH_MSAA;
  else if (any_128 && ms8(fb.ms_mode)) error = fmt::PGRAPH_DATA_ERROR_RT_BPP128_WITH_MS8;
  if (error != 0) [[unlikely]] {
    *data_error = error;
    return Nv50GfxStatus::DataError;
  }

  Stream s(push, kNv50Subc3d);
  // Step 1: the count and the identity map 076543210 (octal).
  s.m(d3::RT_CONTROL, fb.color_count | (076543210u << 4));
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    const Nv50ColorTarget& rt = fb.color[i];
    // Step 2.
    s.seq(at(d3::RT_ADDRESS_HIGH, d3::RT_ADDRESS_HIGH_ARRAY_STRIDE, i),
          {hi(rt.address), lo(rt.address), rt.format, rt.linear ? 0 : rt.tile_mode, rt.layer_stride >> 2});
    // Step 3.
    const uint32_t horiz = rt.linear ? (d3::RT_HORIZ_LINEAR.mask() | rt.pitch) : rt.width;
    s.seq(at(d3::RT_HORIZ, d3::RT_HORIZ_ARRAY_STRIDE, i), {horiz, rt.height});
  }
  // Step 4.
  s.m(d3::RT_ARRAY_MODE, fb.layers | (fb.layers_are_slices ? 1u << 16 : 0));
  // Step 5.
  if (fb.has_depth) {
    const Nv50DepthTarget& z = fb.depth;
    s.seq(d3::ZETA_ADDRESS_HIGH, {hi(z.address), lo(z.address), z.format, z.tile_mode, z.layer_stride >> 2});
    s.m(d3::ZETA_ENABLE, 1);
    // Mesa's rule for bit 16: a 3D depth resource or a single layer.
    const uint32_t unk16 = (z.three_d || z.layers == 1) ? 1u << 16 : 0;
    s.seq(d3::ZETA_HORIZ, {z.width, z.height, z.layers | unk16});
  } else {
    s.m(d3::ZETA_ENABLE, 0);
  }
  // Step 6.
  s.m(d3::MULTISAMPLE_MODE, fb.ms_mode);
  // Step 7: the screen scissor over the whole surface.
  s.seq(d3::SCREEN_SCISSOR_HORIZ, {fb.width << 16, fb.height << 16});
  return s.finish();
}

// ---- Viewport, scissor, clears, fixed function ----

Nv50GfxStatus nv50_emit_viewport(Nv50PushBuffer& push, const Nv50Viewport& v) {
  if (v.index >= d3::VIEWPORT_HORIZ_ARRAY_COUNT || v.x > 0xffff || v.y > 0xffff || v.width > 0xffff || v.height > 0xffff) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.seq(at(d3::VIEWPORT_SCALE_X, d3::VIEWPORT_SCALE_X_ARRAY_STRIDE, v.index),
        {v.scale[0], v.scale[1], v.scale[2], v.translate[0], v.translate[1], v.translate[2]});
  s.seq(at(d3::VIEWPORT_HORIZ, d3::VIEWPORT_HORIZ_ARRAY_STRIDE, v.index),
        {v.x | (v.width << 16), v.y | (v.height << 16), v.depth_near, v.depth_far});
  return s.finish();
}

Nv50GfxStatus nv50_emit_scissor(Nv50PushBuffer& push, uint32_t index, bool enable, uint32_t min_x, uint32_t max_x, uint32_t min_y, uint32_t max_y) {
  if (index >= d3::SCISSOR_ENABLE_ARRAY_COUNT || min_x > max_x || min_y > max_y || max_x > 0xffff || max_y > 0xffff) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.seq(at(d3::SCISSOR_ENABLE, d3::SCISSOR_ENABLE_ARRAY_STRIDE, index), {enable ? 1u : 0u, min_x | (max_x << 16), min_y | (max_y << 16)});
  return s.finish();
}

Nv50GfxStatus nv50_emit_clear(Nv50PushBuffer& push, const Nv50Clear& c) {
  constexpr uint32_t kBits = kNv50ClearDepth | kNv50ClearStencil | kNv50ClearColor;
  if (c.buffers == 0 || (c.buffers & ~kBits) != 0 || c.target > 7 || !d3::CLEAR_BUFFERS_LAYER.fits(c.layer) || c.stencil > 0xff) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  if (c.buffers & kNv50ClearColor) s.seq(d3::CLEAR_COLOR, {c.color[0], c.color[1], c.color[2], c.color[3]});
  if (c.buffers & kNv50ClearDepth) s.m(d3::CLEAR_DEPTH, c.depth);
  if (c.buffers & kNv50ClearStencil) s.m(d3::CLEAR_STENCIL, c.stencil);
  s.m(d3::CLEAR_BUFFERS, c.buffers | d3::CLEAR_BUFFERS_RT.encode(c.target) | d3::CLEAR_BUFFERS_LAYER.encode(c.layer));
  return s.finish();
}

namespace {
constexpr bool blend_equation(uint32_t e) { return (e >= 0x8006 && e <= 0x8008) || e == 0x800a || e == 0x800b; }
constexpr bool blend_factor(uint32_t f) {
  return (f >= 0x4000 && f <= 0x4001) || (f >= 0x4300 && f <= 0x4308) || (f >= 0xc001 && f <= 0xc004) || (f >= 0xc900 && f <= 0xc903);
}
}  // namespace

Nv50GfxStatus nv50_emit_blend(Nv50PushBuffer& push, const Nv50Blend& b) {
  if (b.enable_mask > 0xff || !blend_equation(b.equation_rgb) || !blend_equation(b.equation_alpha) || !blend_factor(b.src_rgb) ||
      !blend_factor(b.dst_rgb) || !blend_factor(b.src_alpha) || !blend_factor(b.dst_alpha)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.m(d3::BLEND_INDEPENDENT, 0);
  s.seq(d3::BLEND_COLOR, {b.color[0], b.color[1], b.color[2], b.color[3]});
  s.seq(d3::BLEND_EQUATION_RGB, {b.equation_rgb, b.src_rgb, b.dst_rgb, b.equation_alpha, b.src_alpha});
  s.m(d3::BLEND_FUNC_DST_ALPHA, b.dst_alpha);
  uint32_t enable[d3::BLEND_ENABLE_ARRAY_COUNT];
  for (uint32_t i = 0; i < d3::BLEND_ENABLE_ARRAY_COUNT; ++i) enable[i] = (b.enable_mask >> i) & 1;
  s.seq(d3::BLEND_ENABLE, enable);
  return s.finish();
}

Nv50GfxStatus nv50_emit_depth(Nv50PushBuffer& push, bool test, bool write, uint32_t func) {
  if (func < 0x200 || func > 0x207) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.m(d3::DEPTH_TEST_ENABLE, test ? 1 : 0);
  s.m(d3::DEPTH_WRITE_ENABLE, write ? 1 : 0);
  s.m(d3::DEPTH_TEST_FUNC, func);
  return s.finish();
}

// ---- Shaders (11.2) ----

namespace {
// Program offsets are 0x40-aligned and inside the 512 KiB segment.
constexpr bool program_offset(uint32_t offset) { return (offset & 0x3f) == 0 && offset < kNv50CodeSegmentBytes; }
void pack_map(const uint8_t* map, uint32_t bytes, uint32_t* words) {
  for (uint32_t w = 0; w < (bytes + 3) / 4; ++w) {
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4 && w * 4 + b < bytes; ++b) word |= uint32_t{map[w * 4 + b]} << (8 * b);
    words[w] = word;
  }
}
}  // namespace

Nv50GfxStatus nv50_emit_vertex_program(Nv50PushBuffer& push, const Nv50VertexProgram& vp) {
  if (!program_offset(vp.offset) || vp.temps == 0 || vp.temps > 128 || vp.results > 128 || vp.map_size > 4 * d3::VP_RESULT_MAP_ARRAY_COUNT)
      [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.seq(d3::VP_ATTR_EN, {vp.attr_enable[0], vp.attr_enable[1]});
  s.m(d3::VP_REG_ALLOC_RESULT, vp.results);
  s.m(d3::VP_RESULT_MAP_SIZE, vp.map_size);
  s.m(d3::VP_REG_ALLOC_TEMP, vp.temps);
  if (vp.map_size != 0) {
    uint32_t words[d3::VP_RESULT_MAP_ARRAY_COUNT] = {};
    pack_map(vp.result_map, vp.map_size, words);
    s.seqv(d3::VP_RESULT_MAP, ArrayView<const uint32_t>(words, (vp.map_size + 3) / 4));
  }
  s.m(d3::VP_START_ID, vp.offset);
  return s.finish();
}

Nv50GfxStatus nv50_emit_geometry_program(Nv50PushBuffer& push, const Nv50GeometryProgram& gp) {
  Stream s(push, kNv50Subc3d);
  if (!gp.enable) {
    s.m(d3::GP_ENABLE, 0);
    return s.finish();
  }
  // GP_RESULT_MAP: 32 words are used (the 33rd would land on POLYGON_OFFSET_CLAMP, see the status file's GP_RESULT_MAP gap).
  if (!program_offset(gp.offset) || gp.temps == 0 || gp.temps > 128 || gp.results > 128 || gp.output_primitive < 1 || gp.output_primitive > 3 ||
      gp.vertex_count == 0 || gp.vertex_count > 1024) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  s.m(d3::GP_ENABLE, 1);
  s.m(d3::GP_REG_ALLOC_TEMP, gp.temps);
  s.m(d3::GP_REG_ALLOC_RESULT, gp.results);
  s.m(d3::GP_RESULT_MAP_SIZE, gp.results);
  s.m(d3::GP_OUTPUT_PRIMITIVE_TYPE, gp.output_primitive);
  s.m(d3::GP_VERTEX_OUTPUT_COUNT, gp.vertex_count);
  if (gp.results != 0) {
    uint32_t words[32] = {};
    pack_map(gp.result_map, gp.results, words);
    s.seqv(d3::GP_RESULT_MAP, ArrayView<const uint32_t>(words, (gp.results + 3) / 4));
  }
  s.m(d3::GP_START_ID, gp.offset);
  return s.finish();
}

Nv50GfxStatus nv50_emit_fragment_program(Nv50PushBuffer& push, const Nv50GfxClasses& classes, const Nv50FragmentProgram& fp) {
  if (!program_offset(fp.offset) || fp.temps == 0 || fp.temps > 128 || fp.results > 0xff || fp.interp_count > 0xff || fp.interp_offset > 0xff ||
      fp.interp_nonflat > fp.interp_count || fp.position_mask > 0xf || fp.multisample > 3) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  const bool gt215 = at_least(classes.tag, Nv50ChipTag::Gt215);
  if (fp.multisample != 0 && !gt215) [[unlikely]] return Nv50GfxStatus::Unsupported;   // FP_MULTISAMPLE is 8597+
  Stream s(push, kNv50Subc3d);
  s.m(d3::FP_REG_ALLOC_TEMP, fp.temps);
  s.m(d3::FP_RESULT_COUNT, fp.results);
  s.m(d3::FP_CONTROL, d3::FP_CONTROL_MULTIPLE_RESULTS.encode(fp.multiple_results) | d3::FP_CONTROL_EXPORTS_Z.encode(fp.exports_z) |
                          d3::FP_CONTROL_USES_KIL.encode(fp.uses_kill));
  s.m(d3::FP_INTERPOLANT_CTRL, fp.interp_count | (fp.interp_offset << 8) | (fp.interp_nonflat << 16) | (fp.position_mask << 24));
  if (gt215) s.m(d3::FP_MULTISAMPLE, fp.multisample);
  s.m(d3::FP_START_ID, fp.offset);
  return s.finish();
}

Nv50GfxStatus nv50_emit_sifc_upload(Nv50PushBuffer& push, uint64_t address, ArrayView<const uint8_t> data) {
  if (data.empty() || !range40(address, data.size())) [[unlikely]] return Nv50GfxStatus::BadArgument;
  constexpr uint32_t kChunk = 0x8000;
  Stream s(push, kNv50Subc2d);
  for (uint64_t done = 0; done < data.size();) {
    const uint64_t target = address + done;
    const uint32_t n = data.size() - done < kChunk ? static_cast<uint32_t>(data.size() - done) : kChunk;
    const uint64_t base = target & ~uint64_t{0xff};
    // An R8_UNORM linear destination of 262144 x 1 bytes (pitch 262144, width 65536) at the 256-byte aligned base.
    s.seq(d2::DST_FORMAT, {fmt::SURFACE_FORMAT_R8_UNORM, 1});
    s.seq(d2::DST_PITCH, {262144, 65536, 1, hi(base), lo(base)});
    s.m(d2::SIFC_BITMAP_ENABLE, 0);
    s.m(d2::SIFC_FORMAT, fmt::SURFACE_FORMAT_R8_UNORM);
    // WIDTH, HEIGHT, DX_DU (fraction, integer) = 1, DY_DV = 1, DST_X = the offset inside the 256 bytes, DST_Y = 0.
    s.seq(d2::SIFC_WIDTH, {n, 1, 0, 1, 0, 1, 0, static_cast<uint32_t>(target & 0xff), 0, 0});
    s.ni_bytes(d2::SIFC_DATA, data.subview(done, n));
    done += n;
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_program_upload(Nv50PushBuffer& push, uint64_t code, Nv50Stage stage, uint32_t offset, ArrayView<const uint8_t> program) {
  if (!program_offset(offset) || program.empty() || (program.size() & 3) != 0 || program.size() > kNv50CodeSegmentBytes - offset ||
      !range40(code, kNv50CodeBufferBytes)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  const uint32_t start = push.size();
  const Nv50GfxStatus uploaded = nv50_emit_sifc_upload(push, nv50_code_segment(code, stage) + offset, program);
  if (uploaded != Nv50GfxStatus::Ok) [[unlikely]] return uploaded;
  Stream s(push, kNv50Subc3d);
  s.m(d3::CODE_CB_FLUSH, 0);
  if (s.finish() != Nv50GfxStatus::Ok) [[unlikely]] {
    push.truncate(start);
    return Nv50GfxStatus::Overflow;
  }
  return Nv50GfxStatus::Ok;
}

Nv50GfxStatus nv50_emit_cb_define(Nv50PushBuffer& push, bool compute, uint32_t slot, uint64_t address, uint32_t bytes) {
  if (slot > 127 || bytes == 0 || bytes > 0x10000 || (bytes & 0xff) != 0 || !aligned(address, 256) || !range40(address, bytes)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, compute ? kNv50SubcCompute : kNv50Subc3d);
  s.seq(compute ? cp::CB_DEF_ADDRESS_HIGH : d3::CB_DEF_ADDRESS_HIGH, {hi(address), lo(address), (slot << 16) | (bytes & 0xffff)});
  return s.finish();
}

Nv50GfxStatus nv50_emit_cb_data(Nv50PushBuffer& push, bool compute, uint32_t slot, uint32_t offset, ArrayView<const uint32_t> words) {
  if (slot > 127 || (offset & 3) != 0 || words.empty() || offset >= 0x10000 || words.size() > (0x10000 - offset) / 4) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, compute ? kNv50SubcCompute : kNv50Subc3d);
  const uint32_t addr = compute ? cp::CB_ADDR : d3::CB_ADDR, data = compute ? cp::CB_DATA : d3::CB_DATA;
  // CB_ADDR again before each header, so every chunk names its own position.
  for (uint64_t i = 0; i < words.size(); i += Nv50PushBuffer::kMaxCount) {
    const uint64_t n = words.size() - i < Nv50PushBuffer::kMaxCount ? words.size() - i : Nv50PushBuffer::kMaxCount;
    s.m(addr, (static_cast<uint32_t>(offset / 4 + i) << 8) | slot);
    s.ni(data, words.subview(i, n));
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_program_cb(Nv50PushBuffer& push, Nv50Stage stage, uint32_t index, uint32_t slot, bool valid) {
  if (index > 15 || slot > 127) [[unlikely]] return Nv50GfxStatus::BadArgument;
  constexpr uint32_t kProgram[3] = {0, 2, 3};   // VERTEX, GEOMETRY, FRAGMENT
  const uint32_t word = (valid ? 1u : 0u) | (kProgram[static_cast<uint8_t>(stage)] << 4) | (index << 8) | (slot << 12);
  Stream s(push, kNv50Subc3d);
  s.ni(d3::SET_PROGRAM_CB, ArrayView<const uint32_t>(&word, 1));
  return s.finish();
}

// ---- Textures and samplers (11.3) ----

Nv50GfxStatus nv50_tic_entry(const Nv50GfxClasses& classes, const Nv50TextureView& v, uint32_t out[8]) {
  if (out == nullptr || !fits40(v.address) || !fmt::TIC_0_COMPONENTS_SIZES.fits(v.components) || v.components == 0) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  for (uint32_t i = 0; i < 4; ++i)
    if (v.data_type[i] > 7 || v.swizzle[i] > 7 || v.swizzle[i] == 1) [[unlikely]] return Nv50GfxStatus::BadArgument;
  const bool g84 = at_least(classes.tag, Nv50ChipTag::G84);
  uint32_t w[8] = {};
  w[0] = v.components | fmt::TIC_0_R_DATA_TYPE.encode(v.data_type[0]) | fmt::TIC_0_G_DATA_TYPE.encode(v.data_type[1]) |
         fmt::TIC_0_B_DATA_TYPE.encode(v.data_type[2]) | fmt::TIC_0_A_DATA_TYPE.encode(v.data_type[3]) |
         fmt::TIC_0_X_SOURCE.encode(v.swizzle[0]) | fmt::TIC_0_Y_SOURCE.encode(v.swizzle[1]) | fmt::TIC_0_Z_SOURCE.encode(v.swizzle[2]) |
         fmt::TIC_0_W_SOURCE.encode(v.swizzle[3]);
  constexpr uint32_t kSrgb = 1u << 10, kQuality2 = 1u << 12, kPitch = 1u << 18, kBorderColor = 1u << 30, kNormalized = 1u << 31;
  const uint32_t common2 = hi(v.address) | (v.srgb ? kSrgb : 0) | kBorderColor;
  switch (v.kind) {
    case Nv50TextureKind::Tiled: {
      if (v.texture_type > 8 || v.texture_type == 6 || v.texture_type == 7 || !nv50_tile_mode_valid(v.tile_mode) || v.ms_x > 3 ||
          v.ms_y > 3 || v.last_level > 15 || v.view_first_level > v.view_last_level || v.view_last_level > v.last_level || v.depth == 0 ||
          v.depth > 0xfff || v.width == 0 || v.height == 0) [[unlikely]]
        return Nv50GfxStatus::BadArgument;
      const uint64_t width = uint64_t{v.width} << v.ms_x;
      if (width > 0x3fffffff) [[unlikely]] return Nv50GfxStatus::BadArgument;
      w[1] = lo(v.address);
      w[2] = common2 | (v.texture_type << 14) | (((v.tile_mode >> 4) & 7) << 22) | (((v.tile_mode >> 8) & 7) << 25) | kQuality2 |
             (v.normalized ? kNormalized : 0);
      w[3] = v.filter_resolve ? 0x20000000u : 0x00300000u;
      w[4] = 0x80000000u | static_cast<uint32_t>(width);
      // Word 5: G84+ the resource's last level, G80 the view's; none for unnormalised views of mipmapped resources.
      const uint32_t last = g84 ? v.last_level : v.view_last_level;
      w[5] = ((v.height << v.ms_y) & 0xffff) | (v.depth << 16) | ((v.normalized ? last : 0) << 28);
      w[6] = v.ms_x > 1 ? 0x88000000u : 0x03000000u;
      w[7] = g84 ? (v.view_last_level << 4) | v.view_first_level : 0;
      break;
    }
    case Nv50TextureKind::Pitch:
      if (v.pitch == 0 || !fmt::TIC_3_PITCH.fits(v.pitch) || (v.pitch & 0x1f) != 0 || v.width == 0 || v.width > 0x3fffffff || v.height == 0 ||
          v.height > 0xffff) [[unlikely]]
        return Nv50GfxStatus::BadArgument;
      w[1] = lo(v.address);
      w[2] = common2 | (7u << 14) | kPitch | (v.normalized ? kNormalized : 0);   // TWO_D_NO_MIPMAP
      w[3] = v.pitch;
      w[4] = v.width;
      w[5] = (1u << 16) | v.height;
      break;
    case Nv50TextureKind::Buffer:
      if (v.width == 0 || v.width > 0x3fffffff) [[unlikely]] return Nv50GfxStatus::BadArgument;
      w[1] = lo(v.address);
      w[2] = common2 | (6u << 14) | kPitch;   // ONE_D_BUFFER
      w[3] = 0;
      w[4] = v.width;
      w[5] = 0;
      break;
  }
  for (uint32_t i = 0; i < 8; ++i) out[i] = w[i];
  return Nv50GfxStatus::Ok;
}

Nv50GfxStatus nv50_tsc_entry(const Nv50SamplerState& t, uint32_t out[8]) {
  if (out == nullptr || t.wrap_u > 7 || t.wrap_v > 7 || t.wrap_p > 7 || t.compare_func > 7 || t.max_anisotropy > 7 || t.mag_filter < 1 ||
      t.mag_filter > 2 || t.min_filter < 1 || t.min_filter > 2 || t.mip_filter < 1 || t.mip_filter > 3 || t.lod_bias < -4096 ||
      t.lod_bias > 4095 || t.min_lod > 0xfff || t.max_lod > 0xfff || t.min_lod > t.max_lod) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  out[0] = t.wrap_u | (t.wrap_v << 3) | (t.wrap_p << 6) | (t.depth_compare ? 1u << 9 : 0) | (t.compare_func << 10) |
           (t.srgb ? 1u << 13 : 0) | (t.max_anisotropy << 20);
  out[1] = t.mag_filter | (t.min_filter << 4) | (t.mip_filter << 6) | ((static_cast<uint32_t>(t.lod_bias) & 0x1fff) << 12);
  out[2] = t.min_lod | (t.max_lod << 12) | (uint32_t{t.srgb_border[0]} << 24);
  out[3] = (uint32_t{t.srgb_border[1]} << 12) | (uint32_t{t.srgb_border[2]} << 20);
  for (uint32_t i = 0; i < 4; ++i) out[4 + i] = t.border[i];
  return Nv50GfxStatus::Ok;
}

Nv50GfxStatus nv50_emit_bind_texture(Nv50PushBuffer& push, bool compute, uint32_t stage, uint32_t slot, uint32_t tic, bool valid) {
  if ((!compute && stage > 2) || slot > 31 || tic >= kNv50TicEntries) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, compute ? kNv50SubcCompute : kNv50Subc3d);
  const uint32_t word = (tic << 9) | (slot << 1) | (valid ? 1u : 0u);
  s.m(compute ? cp::BIND_TIC : at(d3::BIND_TIC, d3::BIND_TIC_ARRAY_STRIDE, stage), word);
  return s.finish();
}

Nv50GfxStatus nv50_emit_bind_sampler(Nv50PushBuffer& push, bool compute, uint32_t stage, uint32_t slot, uint32_t tsc, bool valid) {
  // TSC[20:12]: 9 bits of entry index on this method (the table has 2048 entries; only the first 512 can be bound).
  if ((!compute && stage > 2) || slot > 15 || tsc > 0x1ff) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, compute ? kNv50SubcCompute : kNv50Subc3d);
  const uint32_t word = (tsc << 12) | (slot << 4) | (valid ? 1u : 0u);
  s.m(compute ? cp::BIND_TSC : at(d3::BIND_TSC, d3::BIND_TSC_ARRAY_STRIDE, stage), word);
  return s.finish();
}

Nv50GfxStatus nv50_emit_texture_flush(Nv50PushBuffer& push, bool compute, int32_t tic_entry, int32_t tsc_entry, bool gpu_written) {
  if (tic_entry >= static_cast<int32_t>(kNv50TicEntries) || tsc_entry >= static_cast<int32_t>(kNv50TscEntries)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  Stream s(push, compute ? kNv50SubcCompute : kNv50Subc3d);
  const auto flush_word = [](int32_t entry) { return entry < 0 ? 0u : (static_cast<uint32_t>(entry) << 4) | 1u; };
  s.m(compute ? cp::TIC_FLUSH : d3::TIC_FLUSH, flush_word(tic_entry));
  s.m(compute ? cp::TSC_FLUSH : d3::TSC_FLUSH, flush_word(tsc_entry));
  if (gpu_written) {
    s.m(mthd_common::SERIALIZE, 0);
    s.m(compute ? cp::TEX_CACHE_CTL : d3::TEX_CACHE_CTL, 0x20);
  }
  return s.finish();
}

// ---- Vertex input and drawing (11.4) ----

Nv50GfxStatus nv50_emit_vertex_buffer(Nv50PushBuffer& push, const Nv50VertexBuffer& b) {
  if (b.slot >= d3::VERTEX_ARRAY_FETCH_ARRAY_COUNT || b.stride > 0xfff) [[unlikely]] return Nv50GfxStatus::BadArgument;
  if (b.enable && (b.size == 0 || !range40(b.address, b.size))) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  if (!b.enable) {
    s.m(at(d3::VERTEX_ARRAY_FETCH, d3::VERTEX_ARRAY_FETCH_ARRAY_STRIDE, b.slot), 0);
    return s.finish();
  }
  const uint64_t limit = b.address + b.size - 1;
  s.seq(at(d3::VERTEX_ARRAY_FETCH, d3::VERTEX_ARRAY_FETCH_ARRAY_STRIDE, b.slot),
        {d3::VERTEX_ARRAY_FETCH_ENABLE.mask() | b.stride, hi(b.address), lo(b.address), b.divisor});
  s.seq(at(d3::VERTEX_ARRAY_LIMIT_HIGH, d3::VERTEX_ARRAY_LIMIT_HIGH_ARRAY_STRIDE, b.slot), {hi(limit), lo(limit)});
  s.m(at(d3::VERTEX_ARRAY_PER_INSTANCE, d3::VERTEX_ARRAY_PER_INSTANCE_ARRAY_STRIDE, b.slot), b.per_instance ? 1 : 0);
  return s.finish();
}

Nv50GfxStatus nv50_emit_vertex_attribs(Nv50PushBuffer& push, ArrayView<const Nv50VertexAttrib> attribs) {
  if (attribs.empty() || attribs.size() > d3::VERTEX_ARRAY_ATTRIB_ARRAY_COUNT) [[unlikely]] return Nv50GfxStatus::BadArgument;
  for (const Nv50VertexAttrib& a : attribs)
    if (a.index >= d3::VERTEX_ARRAY_ATTRIB_ARRAY_COUNT || !d3::VERTEX_ARRAY_ATTRIB_BUFFER.fits(a.buffer) ||
        !d3::VERTEX_ARRAY_ATTRIB_OFFSET.fits(a.offset) || !d3::VERTEX_ARRAY_ATTRIB_FORMAT.fits(a.format) || a.format == 0 ||
        !d3::VERTEX_ARRAY_ATTRIB_TYPE.fits(a.type) || a.type == 0) [[unlikely]]
      return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  for (const Nv50VertexAttrib& a : attribs) {
    const uint32_t word = d3::VERTEX_ARRAY_ATTRIB_BUFFER.encode(a.buffer) | d3::VERTEX_ARRAY_ATTRIB_OFFSET.encode(a.offset) |
                          d3::VERTEX_ARRAY_ATTRIB_FORMAT.encode(a.format) | d3::VERTEX_ARRAY_ATTRIB_TYPE.encode(a.type) |
                          d3::VERTEX_ARRAY_ATTRIB_CONST.encode(a.constant) | d3::VERTEX_ARRAY_ATTRIB_BGRA.encode(a.bgra);
    s.m(at(d3::VERTEX_ARRAY_ATTRIB, d3::VERTEX_ARRAY_ATTRIB_ARRAY_STRIDE, a.index), word);
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_vertex_flush(Nv50PushBuffer& push) {
  Stream s(push, kNv50Subc3d);
  s.m(d3::VERTEX_ARRAY_FLUSH, 0);
  return s.finish();
}

namespace {
constexpr bool primitive_valid(uint32_t p) { return p <= d3::VERTEX_BEGIN_GL_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY; }
}  // namespace

Nv50GfxStatus nv50_emit_draw(Nv50PushBuffer& push, const Nv50Draw& d) {
  if (!primitive_valid(d.primitive) || d.count == 0 || d.instances == 0) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.m(d3::VB_INSTANCE_BASE, d.first_instance);
  for (uint32_t i = 0; i < d.instances; ++i) {
    s.m(d3::VERTEX_BEGIN_GL, d.primitive | (i > 0 ? d3::VERTEX_BEGIN_GL_INSTANCE_NEXT.mask() : 0));
    s.seq(d3::VERTEX_BUFFER_FIRST, {d.first, d.count});
    s.m(d3::VERTEX_END_GL, 0);
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_draw_indexed(Nv50PushBuffer& push, const Nv50IndexedDraw& d) {
  const uint32_t bytes = d.size == Nv50IndexSize::U8 ? 1 : d.size == Nv50IndexSize::U16 ? 2 : 4;
  if (!primitive_valid(d.primitive) || d.indices.empty() || (d.indices.size() % bytes) != 0 || d.instances == 0 ||
      d.indices.size() / bytes > 0x3fffffff) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  const uint64_t count = d.indices.size() / bytes;
  const auto index = [&](uint64_t i) {
    uint32_t v = 0;
    for (uint32_t b = 0; b < bytes; ++b) v |= uint32_t{d.indices[i * bytes + b]} << (8 * b);
    return v;
  };
  Stream s(push, kNv50Subc3d);
  s.m(d3::PRIM_RESTART_ENABLE, d.restart ? 1 : 0);
  if (d.restart) s.m(d3::PRIM_RESTART_INDEX, d.restart_index);
  s.m(d3::VB_ELEMENT_BASE, static_cast<uint32_t>(d.base_vertex));
  s.m(d3::VB_INSTANCE_BASE, d.first_instance);
  // The packed words: four U8 or two U16 indices per word; the rest of a word that does not fill goes through VB_ELEMENT_U32.
  const uint32_t per_word = 4 / bytes;
  const uint64_t packed = count - count % per_word;
  const uint32_t method = d.size == Nv50IndexSize::U8 ? d3::VB_ELEMENT_U8 : d.size == Nv50IndexSize::U16 ? d3::VB_ELEMENT_U16 : d3::VB_ELEMENT_U32;
  constexpr uint32_t kBatch = Stream::kBatch;
  uint32_t words[kBatch];
  for (uint32_t inst = 0; inst < d.instances; ++inst) {
    s.m(d3::VERTEX_BEGIN_GL, d.primitive | (inst > 0 ? d3::VERTEX_BEGIN_GL_INSTANCE_NEXT.mask() : 0));
    for (uint64_t i = 0; i < packed;) {
      uint32_t n = 0;
      for (; n < kBatch && i < packed; ++n, i += per_word) {
        uint32_t w = 0;
        for (uint32_t k = 0; k < per_word; ++k) w |= index(i + k) << (k * 8 * bytes);
        words[n] = w;
      }
      s.ni(method, ArrayView<const uint32_t>(words, n));
    }
    for (uint64_t i = packed; i < count;) {
      uint32_t n = 0;
      for (; n < kBatch && i < count; ++n, ++i) words[n] = index(i);
      s.ni(d3::VB_ELEMENT_U32, ArrayView<const uint32_t>(words, n));
    }
    s.m(d3::VERTEX_END_GL, 0);
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_draw_index_buffer(Nv50IbWriter& ib, const Nv50IndexBufferDraw& d) {
  const uint32_t bytes = d.size == Nv50IndexSize::U8 ? 1 : d.size == Nv50IndexSize::U16 ? 2 : 4;
  if (!ib.valid() || !primitive_valid(d.primitive) || d.count == 0 || d.count > 0x3fffffff || d.instances == 0 ||
      !aligned(d.address, bytes)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  const uint64_t start = d.address + uint64_t{d.first} * bytes;
  const uint64_t span = uint64_t{d.count} * bytes;
  if (d.address >= kAddressLimit || uint64_t{d.first} * bytes >= kAddressLimit - d.address || !range40(start, span)) [[unlikely]]
    return Nv50GfxStatus::BadArgument;

  // The runs: the first starts at the word holding element `first` (an odd U16 or an unaligned U8 start skips bytes through SETUP's
  // OFFSET); each later run starts word-aligned. A run covers at most kNv50IbMaxWords words, which the long header's 24-bit count holds.
  constexpr uint64_t kRunBytes = uint64_t{kNv50IbMaxWords} * 4;
  static_assert(kNv50IbMaxWords <= Nv50PushBuffer::kMaxLongCount);
  const uint64_t lead = start & 3;
  const uint64_t runs = (lead + span + kRunBytes - 1) / kRunBytes;
  // Two IB entries per run and instance (the main ring before it, then the indices).
  const uint64_t entries = runs * 2 * d.instances;
  if (entries > ib.ring().free_entries()) [[unlikely]] return Nv50GfxStatus::Overflow;

  const uint32_t element = d.size == Nv50IndexSize::U8 ? d3::VB_ELEMENT_U8 : d.size == Nv50IndexSize::U16 ? d3::VB_ELEMENT_U16 : d3::VB_ELEMENT_U32;
  const uint32_t setup = d.size == Nv50IndexSize::U8 ? d3::VB_ELEMENT_U8_SETUP : d3::VB_ELEMENT_U16_SETUP;
  const bool has_setup = d.size != Nv50IndexSize::U32;
  const Nv50IbWriter::Mark mark = ib.mark();
  Nv50PushBuffer& push = ib.push();
  bool ok = true;
  {
    Stream s(push, kNv50Subc3d);
    s.m(d3::PRIM_RESTART_ENABLE, d.restart ? 1 : 0);
    if (d.restart) s.m(d3::PRIM_RESTART_INDEX, d.restart_index);
    s.m(d3::VB_ELEMENT_BASE, static_cast<uint32_t>(d.base_vertex));
    s.m(d3::VB_INSTANCE_BASE, d.first_instance);
    ok = s.finish() == Nv50GfxStatus::Ok;
  }
  for (uint32_t inst = 0; ok && inst < d.instances; ++inst) {
    ok = push.single(kNv50Subc3d, d3::VERTEX_BEGIN_GL, d.primitive | (inst > 0 ? d3::VERTEX_BEGIN_GL_INSTANCE_NEXT.mask() : 0));
    uint64_t at = start;       // the first byte of the next element
    uint64_t left = d.count;   // elements still to send
    while (ok && left != 0) {
      const uint64_t offset = at & 3;
      const uint64_t fit = (kRunBytes - offset) / bytes;
      const uint64_t n = left < fit ? left : fit;
      const uint32_t words = static_cast<uint32_t>((offset + n * bytes + 3) / 4);
      if (has_setup) {
        // U8: OFFSET = the bytes skipped (start & 3); U16: bit 31 for an odd start, which is OFFSET 2 bytes (11.4).
        ok = push.single(kNv50Subc3d, setup, static_cast<uint32_t>(offset << 30) | static_cast<uint32_t>(n));
      }
      ok = ok && push.long_non_increasing_header(kNv50Subc3d, element, words);
      ok = ok && ib.reference(at - offset, words, d.gpu_written);
      if (has_setup) ok = ok && push.single(kNv50Subc3d, setup, 0);
      at += n * bytes;
      left -= n;
    }
    ok = ok && push.single(kNv50Subc3d, d3::VERTEX_END_GL, 0);
  }
  if (!ok) [[unlikely]] {
    // Nothing was published since the mark, so the rewind cannot be refused.
    (void)ib.rewind(mark);
    return Nv50GfxStatus::Overflow;
  }
  return Nv50GfxStatus::Ok;
}

// ---- 2D and M2MF (11.7) ----

Nv50GfxStatus nv50_emit_2d_surface(Nv50PushBuffer& push, bool destination, const Nv50Surface2d& f) {
  if (!fits40(f.address) || f.format > 0xff || f.width == 0 || f.height == 0) [[unlikely]] return Nv50GfxStatus::BadArgument;
  if (f.linear ? f.pitch == 0 : (!nv50_tile_mode_valid(f.tile_mode) || f.depth == 0)) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc2d);
  const uint32_t base = destination ? d2::DST_FORMAT : d2::SRC_FORMAT;
  // FORMAT, LINEAR, BLOCK_DIMENSIONS, DEPTH, LAYER, PITCH, WIDTH, HEIGHT, ADDRESS_HIGH, ADDRESS_LOW.
  s.seq(base, {f.format, f.linear ? 1u : 0u, f.linear ? 0u : f.tile_mode, f.linear ? 1u : f.depth, f.linear ? 0u : f.layer,
               f.linear ? f.pitch : 0u, f.width, f.height, hi(f.address), lo(f.address)});
  return s.finish();
}

Nv50GfxStatus nv50_emit_2d_blit(Nv50PushBuffer& push, const Nv50Blit& b) {
  if (b.dst_w == 0 || b.dst_h == 0 || b.src_w == 0 || b.src_h == 0) [[unlikely]] return Nv50GfxStatus::BadArgument;
  // 32.32 fixed-point steps: source size over destination size.
  const uint64_t du = (uint64_t{b.src_w} << 32) / b.dst_w, dv = (uint64_t{b.src_h} << 32) / b.dst_h;
  Stream s(push, kNv50Subc2d);
  s.m(d2::BLIT_CONTROL, (b.corner_origin ? 1u : 0u) | (b.bilinear ? 1u << 4 : 0u));
  s.seq(d2::BLIT_DST_X, {b.dst_x, b.dst_y, b.dst_w, b.dst_h, lo(du), hi(du), lo(dv), hi(dv), 0, b.src_x, 0, b.src_y});
  return s.finish();
}

Nv50GfxStatus nv50_emit_2d_fill(Nv50PushBuffer& push, uint32_t color_format, uint32_t color, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  if (color_format > 0xff || x0 >= x1 || y0 >= y1) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc2d);
  s.seq(d2::DRAW_SHAPE, {d2::DRAW_SHAPE_RECTANGLES.mask(), color_format, color});
  s.seq(d2::DRAW_POINT32_X, {x0, y0, x1, y1});
  return s.finish();
}

namespace {
[[nodiscard]] bool m2mf_side_valid(const Nv50M2mfSide& side) {
  if (!fits40(side.address)) [[unlikely]] return false;
  if (side.linear) return true;
  return nv50_tile_mode_valid(side.tile_mode) && side.row_bytes != 0 && side.height != 0 && side.depth != 0 && side.z < side.depth &&
         side.y <= 0xffff && side.x_bytes <= 0xffff;
}
void m2mf_setup(Stream& s, bool in, const Nv50M2mfSide& side) {
  const uint32_t base = in ? mf::LINEAR_IN : mf::LINEAR_OUT;
  if (side.linear) s.m(base, 1);
  else s.seq(base, {0, side.tile_mode, side.row_bytes, side.height, side.depth, side.z});
}
}  // namespace

Nv50GfxStatus nv50_emit_m2mf_copy(Nv50PushBuffer& push, const Nv50M2mfCopy& c, uint32_t* data_error) {
  if (data_error == nullptr) [[unlikely]] return Nv50GfxStatus::BadArgument;
  *data_error = 0;
  if (c.line_bytes == 0 || c.lines == 0 || !m2mf_side_valid(c.src) || !m2mf_side_valid(c.dst)) [[unlikely]] return Nv50GfxStatus::BadArgument;
  // Step 5: a tiled row wider than 65536 bytes is the 2D engine's.
  if ((!c.src.linear && c.src.row_bytes > 65536) || (!c.dst.linear && c.dst.row_bytes > 65536)) [[unlikely]] return Nv50GfxStatus::Unsupported;
  if (c.lines > 1 && c.src.linear && c.src.pitch < c.line_bytes) [[unlikely]] {
    *data_error = fmt::PGRAPH_DATA_ERROR_M2MF_LINE_LENGTH_EXCEEDS_PITCH_IN;
    return Nv50GfxStatus::DataError;
  }
  if (c.lines > 1 && c.dst.linear && c.dst.pitch < c.line_bytes) [[unlikely]] {
    *data_error = fmt::PGRAPH_DATA_ERROR_M2MF_LINE_LENGTH_EXCEEDS_PITCH_OUT;
    return Nv50GfxStatus::DataError;
  }
  // The last byte each linear side reaches, and the last row each tiled side reaches, stay inside the VM and the surface.
  const auto linear_end_ok = [&](const Nv50M2mfSide& side) {
    const uint64_t span = uint64_t{side.pitch} * (c.lines - 1) + c.line_bytes;
    return range40(side.address, span);
  };
  const auto tiled_end_ok = [&](const Nv50M2mfSide& side) {
    return uint64_t{side.y} + c.lines <= side.height && uint64_t{side.x_bytes} + c.line_bytes <= side.row_bytes && side.y + c.lines - 1 <= 0xffff;
  };
  if (!(c.src.linear ? linear_end_ok(c.src) : tiled_end_ok(c.src)) || !(c.dst.linear ? linear_end_ok(c.dst) : tiled_end_ok(c.dst))) [[unlikely]]
    return Nv50GfxStatus::BadArgument;

  Stream s(push, kNv50SubcM2mf);
  m2mf_setup(s, true, c.src);
  m2mf_setup(s, false, c.dst);
  constexpr uint32_t kMaxLines = 2047;
  for (uint32_t done = 0; done < c.lines;) {
    const uint32_t n = c.lines - done < kMaxLines ? c.lines - done : kMaxLines;
    const uint64_t in = c.src.linear ? c.src.address + uint64_t{c.src.pitch} * done : c.src.address;
    const uint64_t out = c.dst.linear ? c.dst.address + uint64_t{c.dst.pitch} * done : c.dst.address;
    if (!c.src.linear) s.m(mf::TILING_POSITION_IN, ((c.src.y + done) << 16) | c.src.x_bytes);
    if (!c.dst.linear) s.m(mf::TILING_POSITION_OUT, ((c.dst.y + done) << 16) | c.dst.x_bytes);
    s.seq(mf::OFFSET_IN_HIGH, {hi(in), hi(out)});
    s.seq(mf::OFFSET_IN, {lo(in), lo(out), c.src.linear ? c.src.pitch : 0u, c.dst.linear ? c.dst.pitch : 0u, c.line_bytes, n, 0x101, 0});
    done += n;
  }
  return s.finish();
}

Nv50GfxStatus nv50_emit_m2mf_linear(Nv50PushBuffer& push, uint64_t src, uint64_t dst, uint64_t bytes) {
  if (bytes == 0 || !range40(src, bytes) || !range40(dst, bytes)) [[unlikely]] return Nv50GfxStatus::BadArgument;
  constexpr uint64_t kPass = 128 * 1024;
  Stream s(push, kNv50SubcM2mf);
  s.m(mf::LINEAR_IN, 1);
  s.m(mf::LINEAR_OUT, 1);
  for (uint64_t done = 0; done < bytes;) {
    const uint32_t n = static_cast<uint32_t>(bytes - done < kPass ? bytes - done : kPass);
    const uint64_t in = src + done, out = dst + done;
    s.seq(mf::OFFSET_IN_HIGH, {hi(in), hi(out)});
    s.seq(mf::OFFSET_IN, {lo(in), lo(out), n, n, n, 1, 0x101, 0});
    done += n;
  }
  return s.finish();
}

// ---- Queries and fences (11.8) ----

bool nv50_query_get_word(const Nv50GfxClasses& classes, const Nv50QueryGet& g, uint32_t* out) {
  if (out == nullptr || g.mode > 2 || g.unit > 0xf || g.select > 0xf || g.index > 7) [[unlikely]] return false;
  if (g.index != 0 && !at_least(classes.tag, Nv50ChipTag::Gt200)) [[unlikely]] return false;
  *out = g.mode | (g.unk4 ? 1u << 4 : 0) | (g.index << 5) | (g.unit << 12) | (g.sync_greater ? 1u << 16 : 0) | (g.interrupt ? 1u << 20 : 0) |
         (g.counter ? 1u << 23 : 0) | (g.select << 24) | (g.short_report ? 1u << 28 : 0);
  return true;
}

Nv50GfxStatus nv50_emit_query(Nv50PushBuffer& push, uint64_t address, uint32_t sequence, uint32_t get) {
  const bool short_report = (get & (1u << 28)) != 0;
  const uint64_t size = short_report ? 4 : 16;
  if (!range40(address, size) || !aligned(address, size)) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.seq(d3::QUERY_ADDRESS_HIGH, {hi(address), lo(address), sequence, get});
  return s.finish();
}

Nv50GfxStatus nv50_emit_fence(Nv50PushBuffer& push, uint64_t address, uint32_t sequence) {
  return nv50_emit_query(push, address, sequence, kNv50QueryFence);
}

Nv50GfxStatus nv50_emit_streamout_offset_query(Nv50PushBuffer& push, const Nv50GfxClasses& classes, uint64_t address, uint32_t sequence,
                                               uint32_t buffer) {
  if (buffer > 3) [[unlikely]] return Nv50GfxStatus::BadArgument;
  if (!at_least(classes.tag, Nv50ChipTag::Gt200)) [[unlikely]] return Nv50GfxStatus::Unsupported;
  return nv50_emit_query(push, address, sequence, kNv50QueryStreamOutOffset | (buffer << 5));
}

Nv50GfxStatus nv50_emit_counters(Nv50PushBuffer& push, const Nv50GfxClasses& classes, uint32_t enable_mask, uint32_t reset) {
  const uint32_t enable_bits = at_least(classes.tag, Nv50ChipTag::G84) ? 0x7ffu : 0x3ffu;   // UNK0A is G84+
  if ((enable_mask & ~enable_bits) != 0 || reset > 0x1f) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.m(d3::COUNTER_ENABLE, enable_mask);
  if (reset != 0) s.m(d3::COUNTER_RESET, reset);
  return s.finish();
}

Nv50GfxStatus nv50_emit_condition(Nv50PushBuffer& push, uint64_t address, uint32_t mode) {
  if (mode > 4 || !range40(address, 16) || !aligned(address, 16)) [[unlikely]] return Nv50GfxStatus::BadArgument;
  Stream s(push, kNv50Subc3d);
  s.seq(d3::COND_ADDRESS_HIGH, {hi(address), lo(address), mode});
  return s.finish();
}

// ---- Compute (11.9) ----

Nv50GfxStatus nv50_emit_compute_launch(Nv50PushBuffer& push, const Nv50ComputeLaunch& l) {
  const uint64_t threads = uint64_t{l.block[0]} * l.block[1] * l.block[2];
  if (!program_offset(l.program_offset) || l.registers == 0 || l.registers > 128 || l.params.size() > kUserParams - 1 ||
      l.block[0] == 0 || l.block[1] == 0 || l.block[2] == 0 || l.block[0] > 0xffff || l.block[1] > 0xffff || l.block[2] > 0xffff ||
      threads > 0xffff || l.grid[0] == 0 || l.grid[1] == 0 || l.grid[2] == 0 || l.grid[0] > 0xffff || l.grid[1] > 0xffff ||
      l.grid[2] > 0xffff || l.barriers > 0xff || l.shared_bytes > 0x40000000u) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  // SHARED_SIZE = align(shared + parameters + 0x14, 0x40).
  const uint32_t shared = (l.shared_bytes + static_cast<uint32_t>(l.params.size()) * 4 + 0x14 + 0x3f) & ~0x3fu;
  Stream s(push, kNv50SubcCompute);
  s.m(cp::CP_START_ID, l.program_offset);
  s.m(cp::SHARED_SIZE, shared);
  s.m(cp::CP_REG_ALLOC_TEMP, l.registers);
  s.m(cp::USER_PARAM_COUNT, static_cast<uint32_t>(1 + l.params.size()) << 8);
  if (!l.params.empty()) s.seqv(cp::USER_PARAM + 4, l.params);
  s.seq(cp::BLOCKDIM_XY, {l.block[0] | (l.block[1] << 16), l.block[2]});
  s.m(cp::BLOCK_ALLOC, (l.barriers << 16) | static_cast<uint32_t>(threads));
  s.m(cp::BLOCKDIM_LATCH, 1);
  s.m(cp::GRIDDIM, l.grid[0] | (l.grid[1] << 16));
  s.m(cp::GRIDID, 1);
  for (uint32_t z = 0; z < l.grid[2]; ++z) {
    s.m(cp::USER_PARAM, l.grid[2] | (z << 16));
    s.m(cp::LAUNCH, 0);
  }
  s.m(mthd_common::SERIALIZE, 0);
  return s.finish();
}

}  // namespace hardware::nv_nv50
