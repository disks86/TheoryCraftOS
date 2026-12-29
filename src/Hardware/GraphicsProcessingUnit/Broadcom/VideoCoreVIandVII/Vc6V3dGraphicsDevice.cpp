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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dGraphicsDevice.hpp"

#if defined(VC6_V3D_GRAPHICS_DEVICE)

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTfu.hpp"

namespace hardware::vc6_v3d {

namespace g = graphics;
using gcn::TgsiSemantic;

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "the command buffer is not a finished recording of this device";
    case GdFailure::BadPass: return "a render pass the device cannot draw";
    case GdFailure::BadDraw: return "a draw without what it needs";
    case GdFailure::TextureRefused: return "a texture binding the device cannot use";
    case GdFailure::TooLarge: return "one draw does not fit the arena";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::ListRefused: return "a control list or shader state builder refused the state";
    case GdFailure::SubmitRefused: return "the device did not take the job";
    case GdFailure::JobFailed: return "the job failed";
    case GdFailure::Unsupported: return "a command of a feature the device does not offer";
  }
  return "?";
}

namespace {

// --- arena regions (one part of a pass). The control lists come first so that the CLE's read-ahead (256 or 1024 bytes) stays inside the arena.
constexpr uint64_t kRclRegionBytes = 16384;      // Tile Rendering Mode packets, the dummy tiles and at most 256 Supertile Coordinates
constexpr uint64_t kSublistRegionBytes = 4096;   // one generic tile list (layer 0): five loads, five stores and the fixed packets
constexpr uint64_t kMinArenaBytes = 65536;
constexpr uint64_t kBclDrawMargin = 640;         // the most one draw can add to the BCL (state packets, flags, VCM, shader state, prims)
constexpr uint64_t kBclEpilogueBytes = 64;

// --- the static block (initialize): default attributes, the dummy attribute, the unbound-unit texture
constexpr uint64_t kStaticBytes = 8192;
constexpr uint64_t kDefaultAttributesOffset = 0;                  // kMaxAttributes vec4s (0, 0, 0, 1) for 4.2
constexpr uint64_t kDummyAttributeOffset = 512;                   // 16 zero bytes: an input no pipeline attribute feeds
constexpr uint64_t kDummyTextureStateOffset = 1024;
constexpr uint64_t kDummySamplerStateOffset = 1056;
constexpr uint64_t kDummyTextureOffset = 4096;                    // a 1 x 1 opaque black RGBA8 texture
static_assert(kMaxAttributes * kDefaultAttributeBytes <= kDummyAttributeOffset);

constexpr uint32_t kStateAlignment = 32;          // texture / sampler state and shader state records
constexpr uint32_t kTextureStateBytes = 24, kSamplerStateBytes = 24;
constexpr uint32_t kFloatOne = 0x3F800000u;
constexpr uint32_t kTextureTypeRgba8 = cl::texture_data_formats::kRgba8;

template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (!object) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

constexpr uint64_t align_to(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

uint32_t float_bits(float value) { return __builtin_bit_cast(uint32_t, value); }
bool finite(float value) { return value == value && value - value == 0.0f; }

// Little-endian words in device memory (bounds-checked through try_subview).
bool store_word(ByteView memory, uint64_t at, uint32_t value) {
  ByteView w;
  if (!memory.try_subview(at, 4, &w)) [[unlikely]] return false;
  w[0] = static_cast<uint8_t>(value), w[1] = static_cast<uint8_t>(value >> 8), w[2] = static_cast<uint8_t>(value >> 16), w[3] = static_cast<uint8_t>(value >> 24);
  return true;
}
bool load_word(ConstByteView memory, uint64_t at, uint32_t* value) {
  ConstByteView w;
  if (!memory.try_subview(at, 4, &w)) [[unlikely]] return false;
  *value = uint32_t{w[0]} | uint32_t{w[1]} << 8 | uint32_t{w[2]} << 16 | uint32_t{w[3]} << 24;
  return true;
}

// The half-float nearest to `value` (round to nearest even; overflow to infinity, NaN kept quiet).
uint16_t half_bits(float value) {
  const uint32_t x = float_bits(value);
  const uint32_t sign = x >> 16 & 0x8000u;
  const uint32_t magnitude = x & 0x7FFFFFFFu;
  if (magnitude >= 0x7F800000u) return static_cast<uint16_t>(sign | 0x7C00u | (magnitude > 0x7F800000u ? 0x200u : 0u));
  const int32_t exponent = static_cast<int32_t>(magnitude >> 23) - 127 + 15;
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
  if (exponent <= 0) {
    if (exponent < -10) return static_cast<uint16_t>(sign);
    const uint32_t mantissa = (magnitude & 0x7FFFFFu) | 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - exponent);
    uint32_t h = mantissa >> shift;
    const uint32_t rest = mantissa & ((1u << shift) - 1), half = 1u << (shift - 1);
    h += (rest > half) | ((rest == half) & (h & 1u));
    return static_cast<uint16_t>(sign | h);
  }
  uint32_t h = static_cast<uint32_t>(exponent) << 10 | (magnitude >> 13 & 0x3FFu);
  const uint32_t rest = magnitude & 0x1FFFu;
  h += (rest > 0x1000u) | ((rest == 0x1000u) & (h & 1u));   // (a carry into the exponent is the right rounding, up to infinity)
  return static_cast<uint16_t>(sign | h);
}

// A colour channel as an 8-bit unorm (clamped; NaN is 0).
uint32_t unorm8(float value) {
  const float v = value > 0.0f ? (value < 1.0f ? value : 1.0f) : 0.0f;   // (NaN fails the first test: 0)
  return static_cast<uint32_t>(v * 255.0f + 0.5f);
}

// 0xAARRGGBB to the word an image of `format` keeps, and back (the two colour formats: B8G8R8A8 is the word itself, R8G8B8A8 swaps red and blue).
constexpr uint32_t swap_red_blue(uint32_t v) { return (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16; }
uint32_t to_memory(g::Format format, uint32_t argb) { return format == g::Format::R8G8B8A8Unorm ? swap_red_blue(argb) : argb; }

bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }

// Fixed-point sampler fields: u4.8 LOD and s8.8 bias (clamped to what the fields hold).
uint32_t lod_u4_8(float lod) {
  const float v = lod > 0.0f ? (lod < 15.99609375f ? lod : 15.99609375f) : 0.0f;
  return static_cast<uint32_t>(v * 256.0f + 0.5f);
}
uint32_t bias_s8_8(float bias) {
  const float v = bias > -128.0f ? (bias < 127.99609375f ? bias : 127.99609375f) : -128.0f;
  const float scaled = v * 256.0f;
  const int32_t n = static_cast<int32_t>(scaled < 0 ? scaled - 0.5f : scaled + 0.5f);
  return static_cast<uint32_t>(n) & 0xFFFFu;
}

int64_t fixed_256(float value) {
  const float scaled = value * 256.0f;
  return static_cast<int64_t>(scaled < 0 ? scaled - 0.5f : scaled + 0.5f);
}

// The Blend Factor enumeration for each graphics::BlendFactor below the dual-source ones (which the TLB has not: refused).
constexpr uint8_t kBlendFactors[15] = {
    cl::blend_factor::kZero,        cl::blend_factor::kOne,         cl::blend_factor::kSrcColor,     cl::blend_factor::kInvSrcColor,
    cl::blend_factor::kSrcAlpha,    cl::blend_factor::kInvSrcAlpha, cl::blend_factor::kDstColor,     cl::blend_factor::kInvDstColor,
    cl::blend_factor::kDstAlpha,    cl::blend_factor::kInvDstAlpha, cl::blend_factor::kSrcAlphaSaturate, cl::blend_factor::kConstColor,
    cl::blend_factor::kInvConstColor, cl::blend_factor::kConstAlpha, cl::blend_factor::kInvConstAlpha};
constexpr uint8_t kBlendModes[5] = {cl::blend_mode::kAdd, cl::blend_mode::kSub, cl::blend_mode::kRsub, cl::blend_mode::kMin, cl::blend_mode::kMax};
constexpr uint8_t kWrapModes[5] = {cl::wrap_mode::kRepeat, cl::wrap_mode::kClamp, cl::wrap_mode::kMirror, cl::wrap_mode::kBorder, cl::wrap_mode::kMirrorOnce};
constexpr uint8_t kBorderModes[3] = {cl::border_color_mode::k0000, cl::border_color_mode::k0001, cl::border_color_mode::k1111};

bool is_varying(TgsiSemantic s) {
  return s != TgsiSemantic::Position && s != TgsiSemantic::PointSize && s != TgsiSemantic::Face && s != TgsiSemantic::Instance &&
         s != TgsiSemantic::VertexId;
}
bool varying_less(const Vc6V3dVarying& a, const Vc6V3dVarying& b) {
  return a.semantic != b.semantic ? static_cast<uint8_t>(a.semantic) < static_cast<uint8_t>(b.semantic) : a.index < b.index;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------------
// Objects

class Vc6V3dGdBuffer final : public g::IBuffer {
 public:
  Vc6V3dGdBuffer(Vc6V3dBuffer&& bo, uint64_t size) : bo_(static_cast<Vc6V3dBuffer&&>(bo)), size_(size) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return bo_.view().first(size_); }
  void unmap() override { bo_.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    ByteView range;
    if (bo_.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else bo_.clean();
  }
  bool read_back() override {
    bo_.invalidate();
    return true;
  }
  Vc6V3dBuffer& bo() { return bo_; }
  uint32_t address() const { return bo_.gpu_address; }

 private:
  Vc6V3dBuffer bo_;
  uint64_t size_;
};

class Vc6V3dGdImage final : public g::IImage {
 public:
  Vc6V3dGdImage(Vc6V3dGraphicsDevice& owner, const g::ImageDesc& desc, const ImageLayout& layout, Vc6V3dBuffer&& bo)
      : owner_(owner), desc_(desc), layout_(layout), bo_(static_cast<Vc6V3dBuffer&&>(bo)) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return layout_.level_count; }
  bool read_pixels(ArrayView<uint32_t> out) override { return read_level(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_level(0, pixels); }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override { return write_level(level, pixels); }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override { return read_level(level, out); }
  bool write_rect(const g::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override {
    if (!colour() || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] return false;
    const uint64_t x0 = static_cast<uint64_t>(area.x), y0 = static_cast<uint64_t>(area.y);
    if (x0 + area.width > desc_.extent.width || y0 + area.height > desc_.extent.height) [[unlikely]] return false;
    if (pixels.size() < uint64_t{area.height - 1} * pitch + area.width) [[unlikely]] return false;
    const LevelLayout& level = layout_.levels[0];
    for (uint32_t y = 0; y < area.height; ++y)
      for (uint32_t x = 0; x < area.width; ++x) {
        uint64_t at = 0;
        if (!block_offset(level, 4, static_cast<uint32_t>(x0) + x, static_cast<uint32_t>(y0) + y, &at) ||
            !store_word(bo_.view(), level.offset + at, to_memory(desc_.format, pixels[uint64_t{y} * pitch + x]))) [[unlikely]]
          return false;
      }
    bo_.clean();
    return true;
  }
  bool generate_mipmaps() override { return layout_.level_count > 1 && colour() && owner_.generate_mipmaps(*this); }

  bool colour() const { return colour_format(desc_.format); }
  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  const ImageLayout& layout() const { return layout_; }
  Vc6V3dBuffer& bo() { return bo_; }
  uint32_t level_address(uint32_t level) const { return bo_.gpu_address + static_cast<uint32_t>(layout_.levels[level].offset); }

 private:
  bool level_extent(uint32_t level, uint64_t pixels) const {
    return level < layout_.level_count && pixels == uint64_t{minify(desc_.extent.width, level)} * minify(desc_.extent.height, level);
  }
  bool read_level(uint32_t level, ArrayView<uint32_t> out) {
    if (!colour() || !level_extent(level, out.size())) [[unlikely]] return false;
    bo_.invalidate();
    const LevelLayout& l = layout_.levels[level];
    const uint32_t w = minify(desc_.extent.width, level), h = minify(desc_.extent.height, level);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        uint32_t word = 0;
        if (!block_offset(l, 4, x, y, &at) || !load_word(bo_.view(), l.offset + at, &word)) [[unlikely]] return false;
        out[uint64_t{y} * w + x] = to_memory(desc_.format, word);   // (the swap is its own inverse)
      }
    return true;
  }
  bool write_level(uint32_t level, ArrayView<const uint32_t> pixels) {
    if (!colour() || !level_extent(level, pixels.size())) [[unlikely]] return false;
    const LevelLayout& l = layout_.levels[level];
    const uint32_t w = minify(desc_.extent.width, level), h = minify(desc_.extent.height, level);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        if (!block_offset(l, 4, x, y, &at) || !store_word(bo_.view(), l.offset + at, to_memory(desc_.format, pixels[uint64_t{y} * w + x]))) [[unlikely]]
          return false;
      }
    bo_.clean();
    return true;
  }

  Vc6V3dGraphicsDevice& owner_;
  g::ImageDesc desc_;
  ImageLayout layout_;
  Vc6V3dBuffer bo_;
};

class Vc6V3dGdShaderModule final : public g::IShaderModule {
 public:
  Vc6V3dGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : program(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  gcn::TgsiShader program;

 private:
  g::ShaderStage stage_;
};

// One colour target's blending as the Blend Cfg packet takes it.
struct GdBlend {
  bool enable = false;
  uint8_t src_color = cl::blend_factor::kOne, dst_color = cl::blend_factor::kZero, color_mode = cl::blend_mode::kAdd;
  uint8_t src_alpha = cl::blend_factor::kOne, dst_alpha = cl::blend_factor::kZero, alpha_mode = cl::blend_mode::kAdd;
  uint8_t write_mask = 0xF;   // bit 0 red .. bit 3 alpha
};

class Vc6V3dGdPipeline final : public g::IPipeline {
 public:
  explicit Vc6V3dGdPipeline(allocators::IAllocator& allocator) : vs_uniforms(allocator), fs_uniforms(allocator) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  Vc6V3dBuffer code;
  uint32_t coord_offset = 0, fs_offset = 0;            // bytes into `code`
  List<gpu::ShaderUniform> vs_uniforms;                 // the vertex shader's, then the coordinate shader's
  List<gpu::ShaderUniform> fs_uniforms;
  uint32_t vs_uniform_count = 0, coord_uniform_start = 0, coord_uniform_count = 0;
  uint32_t vs_target[gpu::ShaderMetadata::kTargetWords] = {};
  uint32_t fs_target[gpu::ShaderMetadata::kTargetWords] = {};
  uint32_t samplers_used = 0;
  // Attribute record k (the shader's k-th fetched input) takes pipeline attribute attribute_of[k] (-1: none feeds it).
  int8_t attribute_of[g::kMaxVertexAttributes] = {};
  uint32_t record_count = 0;
  g::VertexAttribute attributes[g::kMaxVertexAttributes] = {};
  uint32_t strides[g::kMaxVertexBuffers] = {};
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  bool depth_test = false, depth_write = false;
  uint32_t depth_function = cl::compare_function::kAlways;
  g::CullMode cull = g::CullMode::None;
  bool clockwise = false;
  bool provoking_last = false;   // flat varyings from the last vertex (GL) instead of the first (Direct3D)
  bool depth_clip = true;
  GdBlend blend[kMaxRenderTargets42];
  uint16_t blend_constant[4] = {};   // F16 red, green, blue, alpha
};

struct Vc6V3dGraphicsDevice::DrawState {
  Vc6V3dGdPipeline* pipeline = nullptr;
  Vc6V3dGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  Vc6V3dGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  g::Viewport viewport;
  bool has_viewport = false;
  g::Rect2D scissor;
  bool has_scissor = false;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  Vc6V3dGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
};

struct Vc6V3dGraphicsDevice::Pass {
  Vc6V3dGdImage* colour[kMaxRenderTargets42] = {};
  uint32_t colour_count = 0;
  Vc6V3dGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  bool clear_colour = false, clear_depth = false;
  uint32_t clear_words[4] = {};   // the RGBA8 internal format: one word
  uint32_t depth_clear = kFloatOne;
  TileConfig tiles;
  // the part being built
  BinningListBuilder bcl{0, ByteView()};
  bool loaded = false;            // this part loads its targets (a later part of the pass, or targets the pass does not clear)
  uint32_t part_draws = 0;
  uint64_t data_used = 0;
  bool early_z = true;
  bool early_z_direction_known = false, early_z_greater = false;
};

// ---------------------------------------------------------------------------------------------------------------------------------------------
// Device

Vc6V3dGraphicsDevice::Vc6V3dGraphicsDevice(allocators::IAllocator& allocator, Vc6V3dDevice& device, const Vc6V3dShaderBackend& backend,
                                           const GdLimits& limits)
    : allocator_(allocator), device_(device), backend_(backend), limits_(limits), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {
  if (limits_.arena_bytes == 0 || limits_.arena_bytes > kGdArenaBytes) limits_.arena_bytes = kGdArenaBytes;
  if (limits_.arena_bytes < kMinArenaBytes) limits_.arena_bytes = kMinArenaBytes;
}

Vc6V3dGraphicsDevice::~Vc6V3dGraphicsDevice() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) device_.destroy_buffer(buffers_.element(cursor)->bo());
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) device_.destroy_buffer(images_.element(cursor)->bo());
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) device_.destroy_buffer(pipelines_.element(cursor)->code);
  buffers_.clear(), images_.clear(), pipelines_.clear(), modules_.clear(), recorders_.clear();
  if (arena_.valid()) device_.destroy_buffer(arena_);
  if (static_.valid()) device_.destroy_buffer(static_);
  if (tile_alloc_.valid()) device_.destroy_buffer(tile_alloc_);
  if (tile_state_.valid()) device_.destroy_buffer(tile_state_);
}

bool Vc6V3dGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started()) [[unlikely]] return false;
  version_ = device_.identity().core_version();
  if ((version_ != 42 && version_ != 71) || backend_.version() != version_) [[unlikely]] return false;
  features_ = device_.features();
  vpm_bytes_ = device_.identity().vpm_bytes();
  (void)name_.assign(version_ >= 71 ? "Broadcom V3D 7.1" : "Broadcom V3D 4.2");
  if (device_.create_buffer(limits_.arena_bytes, &arena_) != BufferError::None) [[unlikely]] return false;
  if (device_.create_buffer(kStaticBytes, &static_) != BufferError::None) [[unlikely]] {
    device_.destroy_buffer(arena_);
    return false;
  }
  // The 4.2 default attribute values (every attribute is a float one), the dummy attribute (zeros), and the texture an unbound unit beyond the
  // pipeline's texture_count reads: 1 x 1 opaque black, its state and a nearest sampler.
  VertexAttribute floats[kMaxAttributes];
  bool ok = fill_default_attributes(ArrayView<const VertexAttribute>(floats, kMaxAttributes), static_.view().subview(kDefaultAttributesOffset, kDummyAttributeOffset));
  ImageDescription one;
  one.width = one.height = 1;
  ImageLayout layout;
  ok = ok && layout_image(one, &layout) == LayoutError::None && layout.bytes <= kStaticBytes - kDummyTextureOffset;
  ok = ok && store_word(static_.view(), kDummyTextureOffset + layout.levels[0].offset, 0xFF000000u);   // R 0, G 0, B 0, A 255
  if (ok) {
    namespace t = cl::texture_shader_state_v42;
    namespace t7 = cl::texture_shader_state_v71;
    const uint32_t base = static_.gpu_address + static_cast<uint32_t>(kDummyTextureOffset + layout.levels[0].offset);
    ByteView state = static_.view().subview(kDummyTextureStateOffset, kTextureStateBytes);
    const cl::FieldValue v42[] = {{t::kTextureBasePointer, base}, {t::kImageWidth, 1}, {t::kImageHeight, 1}, {t::kImageDepth, 1},
                                  {t::kTextureType, kTextureTypeRgba8}, {t::kSwizzleR, 2}, {t::kSwizzleG, 3}, {t::kSwizzleB, 4}, {t::kSwizzleA, 5}};
    const cl::FieldValue v71[] = {{t7::kTextureBasePointer, base}, {t7::kImageWidth, 1}, {t7::kImageHeight, 1}, {t7::kImageDepth, 1},
                                  {t7::kTextureType, kTextureTypeRgba8}, {t7::kSwizzleR, 2}, {t7::kSwizzleG, 3}, {t7::kSwizzleB, 4}, {t7::kSwizzleA, 5}};
    ok = version_ >= 71 ? cl::encode(version_, cl::kTextureShaderStateV71, v71, state) == cl::CodecError::None
                        : cl::encode(version_, cl::kTextureShaderStateV42, v42, state) == cl::CodecError::None;
    namespace s = cl::sampler_state;
    const cl::FieldValue sampler[] = {{s::kMagFilterNearest, 1}, {s::kMinFilterNearest, 1}, {s::kMipFilterNearest, 1}};
    ok = ok && cl::encode(version_, cl::kSamplerState, sampler, static_.view().subview(kDummySamplerStateOffset, kSamplerStateBytes)) == cl::CodecError::None;
  }
  if (!ok) [[unlikely]] {
    device_.destroy_buffer(static_);
    device_.destroy_buffer(arena_);
    return false;
  }
  static_.clean();
  ready_ = true;
  return true;
}

g::DeviceInfo Vc6V3dGraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend |
                  g::kFeatureAddressModes;
  info.limits.vertex_attributes = kGdVertexAttributes;
  info.limits.varyings = kMaxVaryingSlots < g::kMaxVaryings ? kMaxVaryingSlots : g::kMaxVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = kMaxRenderTargets42;   // (also on 7.1: its Load Tile Buffer names render targets 0-3 only)
  info.limits.vertex_buffers = kGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

uint32_t Vc6V3dGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const Vc6V3dGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint32_t Vc6V3dGraphicsDevice::gpu_address(const g::IImage* image) const {
  Vc6V3dGdImage* i = owned(images_, image);
  return i ? i->bo().gpu_address : 0;
}
const ImageLayout* Vc6V3dGraphicsDevice::layout(const g::IImage* image) const {
  const Vc6V3dGdImage* i = owned(images_, image);
  return i ? &i->layout() : nullptr;
}
uint32_t Vc6V3dGraphicsDevice::code_address(const g::IPipeline* pipeline) const {
  const Vc6V3dGdPipeline* p = owned(pipelines_, pipeline);
  return p ? p->code.gpu_address : 0;
}
ConstByteView Vc6V3dGraphicsDevice::code_view(const g::IPipeline* pipeline) const {
  const Vc6V3dGdPipeline* p = owned(pipelines_, pipeline);
  return p ? ConstByteView(p->code.view()) : ConstByteView();
}

ConstByteView Vc6V3dGraphicsDevice::cpu_view(uint32_t address, uint64_t bytes) const {
  auto inside = [&](const Vc6V3dBuffer& bo, ConstByteView* out) {
    if (!bo.valid() || address < bo.gpu_address) return false;
    return ConstByteView(bo.view()).try_subview(address - bo.gpu_address, bytes, out);
  };
  ConstByteView out;
  if (inside(arena_, &out) || inside(static_, &out) || inside(tile_alloc_, &out) || inside(tile_state_, &out)) return out;
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor))
    if (inside(buffers_.element(cursor)->bo(), &out)) return out;
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor))
    if (inside(images_.element(cursor)->bo(), &out)) return out;
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor))
    if (inside(pipelines_.element(cursor)->code, &out)) return out;
  return ConstByteView();
}

// --- buffers and images

g::IBuffer* Vc6V3dGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || size > UINT32_MAX || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  Vc6V3dBuffer bo;
  if (device_.create_buffer(size, &bo) != BufferError::None) [[unlikely]] return nullptr;
  Vc6V3dGdBuffer* buffer = buffers_.emplace(static_cast<Vc6V3dBuffer&&>(bo), size);
  if (!buffer) [[unlikely]] {
    device_.destroy_buffer(bo);   // (emplace failed before taking it)
    return nullptr;
  }
  return buffer;
}
void Vc6V3dGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (Vc6V3dGdBuffer* b = owned(buffers_, buffer)) {
    device_.destroy_buffer(b->bo());
    (void)buffers_.erase(b);
  }
}

g::IImage* Vc6V3dGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const g::Extent2D e = desc.extent;
  if (e.width == 0 || e.height == 0 || e.width > kGdMaxDimension || e.height > kGdMaxDimension) [[unlikely]] return nullptr;
  if (desc.kind != g::TextureKind::Texture2D || desc.layers > 1 || desc.samples > 1 || desc.stencil || desc.centre_samples) [[unlikely]] return nullptr;
  const bool colour = colour_format(desc.format);
  const uint32_t colour_usage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
  if (colour ? (desc.usage & ~colour_usage) != 0 : (desc.format != g::Format::D32Float || desc.usage != g::kImageDepthAttachment)) [[unlikely]]
    return nullptr;
  uint32_t most_levels = 1;
  for (uint32_t larger = e.width > e.height ? e.width : e.height; larger > 1; larger >>= 1) ++most_levels;
  if (desc.mip_levels == 0 || desc.mip_levels > most_levels || (desc.mip_levels > 1 && !colour)) [[unlikely]] return nullptr;
  ImageDescription d;
  d.width = e.width;
  d.height = e.height;
  d.levels = desc.mip_levels;
  d.cpp = 4;
  d.shared = (desc.usage & g::kImagePresent) != 0;
  ImageLayout layout;
  if (layout_image(d, &layout) != LayoutError::None) [[unlikely]] return nullptr;
  // The TFU reads kTfuReadAhead bytes past level 0 (the last level in memory) when it makes the mipmaps.
  Vc6V3dBuffer bo;
  if (device_.create_buffer(layout.bytes + kTfuReadAhead, &bo) != BufferError::None) [[unlikely]] return nullptr;
  Vc6V3dGdImage* image = images_.emplace(*this, desc, layout, static_cast<Vc6V3dBuffer&&>(bo));
  if (!image) [[unlikely]] {
    device_.destroy_buffer(bo);
    return nullptr;
  }
  image->bo().clean();   // (zeroed by the allocation; the GPU must see the zeros)
  return image;
}
void Vc6V3dGraphicsDevice::destroy_image(g::IImage* image) {
  if (Vc6V3dGdImage* i = owned(images_, image)) {
    device_.destroy_buffer(i->bo());
    (void)images_.erase(i);
  }
}

// --- shaders and pipelines

g::IShaderModule* Vc6V3dGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  if (!ready_ || !desc.tgsi) [[unlikely]] return nullptr;
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Registers the device fills (sampler comparisons), storage and bound constant buffers belong to features it does not offer.
  if (desc.sampler_constants || desc.tgsi_bindings.storage_count || desc.tgsi_bindings.image_count || desc.tgsi_bindings.texel_count ||
      desc.tgsi_bindings.constant_buffers) [[unlikely]]
    return nullptr;
  Vc6V3dGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  uint64_t length = 0;
  while (desc.tgsi[length]) ++length;
  const char* error = "";
  uint32_t line = 0;
  if (!gcn::parse_tgsi(allocator_, StringView(desc.tgsi, length), &module->program, &error, &line) ||
      module->program.fragment != (desc.stage == g::ShaderStage::Fragment)) [[unlikely]] {
    shader_message_ = error;
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void Vc6V3dGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (Vc6V3dGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

namespace {

// One target's blend state in the packet's terms. False: a dual-source factor (the TLB has no second colour).
bool blend_of(const g::BlendState& b, bool source_over, GdBlend* out) {
  GdBlend t;
  if (!b.custom) {
    t.enable = source_over;
    if (source_over) {
      t.src_color = t.src_alpha = cl::blend_factor::kSrcAlpha;
      t.dst_color = t.dst_alpha = cl::blend_factor::kInvSrcAlpha;
    }
    *out = t;
    return true;
  }
  if (b.uses_dual_source()) [[unlikely]] return false;
  const uint32_t factors[4] = {static_cast<uint32_t>(b.src_color), static_cast<uint32_t>(b.dst_color), static_cast<uint32_t>(b.src_alpha),
                               static_cast<uint32_t>(b.dst_alpha)};
  for (uint32_t f : factors)
    if (f >= sizeof(kBlendFactors)) [[unlikely]] return false;
  if (static_cast<uint32_t>(b.color_op) >= sizeof(kBlendModes) || static_cast<uint32_t>(b.alpha_op) >= sizeof(kBlendModes)) [[unlikely]] return false;
  t.enable = b.enable;
  t.src_color = kBlendFactors[factors[0]], t.dst_color = kBlendFactors[factors[1]];
  t.src_alpha = kBlendFactors[factors[2]], t.dst_alpha = kBlendFactors[factors[3]];
  t.color_mode = kBlendModes[static_cast<uint32_t>(b.color_op)];
  t.alpha_mode = kBlendModes[static_cast<uint32_t>(b.alpha_op)];
  t.write_mask = b.write_mask & 0xF;
  *out = t;
  return true;
}

}  // namespace

g::IPipeline* Vc6V3dGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const Vc6V3dGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const Vc6V3dGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Stages and outputs of features the device does not offer.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count || desc.vertex_stores || desc.fragment_stores ||
      desc.geometry_stores || desc.tessellation_stores || desc.clip_distances || desc.cull_distances) [[unlikely]]
    return nullptr;
  // Rasterizer state of features the device does not offer (kFeatureStencil, kFeatureDepthBias, kFeatureFillMode, kFeatureMultisample, logic
  // operations, line modes, point sprites, conservative rasterization).
  if (desc.multisample || desc.alpha_to_coverage || desc.stencil.enable || desc.separate_back_stencil || desc.depth_bias_slope != 0.0f ||
      desc.depth_bias_units != 0.0f || desc.depth_bias_modes != 0 || desc.depth_bias.enabled() || desc.conservative ||
      desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || desc.logic_op_enable || desc.line_mode != g::LineMode::Aliased ||
      desc.forced_samples != 0 || desc.points.enable) [[unlikely]]
    return nullptr;
  // 4.2 always clips at the viewport's depth range (Clipper Z Min/Max); 7.1 says it in Cfg Bits (Z Clipping Mode, Z Clamp Mode).
  if (!desc.depth_clip && version_ < 71) [[unlikely]] return nullptr;
  if (desc.color_target_count == 0 || desc.color_target_count > kMaxRenderTargets42 || desc.texture_count > kGdTextureUnits ||
      desc.attribute_count > kGdVertexAttributes) [[unlikely]]
    return nullptr;

  Vc6V3dGdPipeline* p = pipelines_.emplace(allocator_);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> g::IPipeline* {
    if (p->code.valid()) device_.destroy_buffer(p->code);
    (void)pipelines_.erase(p);
    return nullptr;
  };

  // Vertex input: Float1-Float4 (kFeatureVertexFormats is not offered), each location once.
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    if (static_cast<uint32_t>(a.format) > static_cast<uint32_t>(g::VertexFormat::Float4) || a.slot >= kGdVertexBuffers ||
        a.location >= kGdVertexAttributes) [[unlikely]]
      return refuse();
    for (uint32_t j = 0; j < i; ++j)
      if (desc.attributes[j].location == a.location) [[unlikely]] return refuse();
    p->attributes[i] = a;
  }
  p->strides[0] = desc.vertex_stride;
  for (uint32_t s = 1; s < kGdVertexBuffers; ++s) p->strides[s] = desc.slot_strides[s];

  // One varying layout for both stages: the vertex shader's varying outputs in (semantic, index) order.
  Vc6V3dShaderKey vkey, fkey;
  vkey.stage = gpu::ShaderBackendStage::Vertex;
  fkey.stage = gpu::ShaderBackendStage::Fragment;
  fkey.color_targets = desc.color_target_count;
  uint32_t slots = 0;
  const gcn::TgsiShader& vp = vs->program;
  for (uint32_t o = 0; o < vp.outputs && o < gcn::TgsiShader::kMaxOutputs; ++o) {
    const TgsiSemantic s = vp.output_semantic[o];
    if (!is_varying(s)) continue;
    Vc6V3dVarying v;
    v.semantic = s == TgsiSemantic::None ? TgsiSemantic::Generic : s;
    v.index = s == TgsiSemantic::None ? static_cast<uint8_t>(o) : vp.output_semantic_index[o];
    if (slots >= kMaxVaryingSlots) [[unlikely]] return refuse();
    uint32_t at = slots;
    while (at > 0 && varying_less(v, vkey.varyings[at - 1])) {
      vkey.varyings[at] = vkey.varyings[at - 1];
      --at;
    }
    vkey.varyings[at] = v;
    ++slots;
  }
  vkey.varying_count = slots;
  fkey.varying_count = slots;
  for (uint32_t k = 0; k < slots; ++k) fkey.varyings[k] = vkey.varyings[k];

  gpu::ShaderBinary vbin(allocator_), fbin(allocator_);
  if (backend_.compile_program(vs->program, vkey, vbin) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = vbin.message;
    return refuse();
  }
  if (backend_.compile_program(fs->program, fkey, fbin) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = fbin.message;
    return refuse();
  }
  for (uint32_t w = 0; w < gpu::ShaderMetadata::kTargetWords; ++w) p->vs_target[w] = vbin.metadata.target[w], p->fs_target[w] = fbin.metadata.target[w];
  // Without a varying the fragment shader compiled with its own layout, which no vertex output feeds.
  if ((slots == 0 && p->fs_target[qpu_target::kVaryingWords] != 0) || p->fs_target[qpu_target::kVaryingWords] > p->vs_target[qpu_target::kVaryingWords])
      [[unlikely]] {
    shader_message_ = "the fragment shader reads varyings the vertex shader does not write";
    return refuse();
  }
  p->vs_uniform_count = p->vs_target[qpu_target::kUniformCount];
  p->coord_uniform_start = p->vs_target[qpu_target::kCoordUniformStart];
  p->coord_uniform_count = p->vs_target[qpu_target::kCoordUniformCount];
  p->coord_offset = p->vs_target[qpu_target::kCoordOffset];
  p->samplers_used = fbin.metadata.samplers_used;
  if (!p->vs_uniforms.append(vbin.uniforms.view()) || !p->fs_uniforms.append(fbin.uniforms.view())) [[unlikely]] return refuse();
  if (p->coord_uniform_start + uint64_t{p->coord_uniform_count} > p->vs_uniforms.count() || p->vs_uniform_count > p->vs_uniforms.count()) [[unlikely]]
    return refuse();

  // The code: the vertex shader (with its coordinate shader after it), then the fragment shader, 8-byte aligned.
  const uint64_t vbytes = vbin.code.size(), fbytes = fbin.code.size();
  p->fs_offset = static_cast<uint32_t>(align_to(vbytes, 8));
  if (device_.create_buffer(p->fs_offset + fbytes, &p->code) != BufferError::None) [[unlikely]] return refuse();
  if (!p->code.view().subview(0, vbytes).copy_from(vbin.code.view()) || !p->code.view().subview(p->fs_offset, fbytes).copy_from(fbin.code.view())) [[unlikely]]
    return refuse();
  p->code.clean();

  // Attribute records: the k-th fetched input of the vertex shader (IN[i] in index order, system values left out) is record k.
  for (int8_t& a : p->attribute_of) a = -1;
  const gpu::ShaderMetadata& vm = vbin.metadata;
  p->record_count = p->vs_target[qpu_target::kAttributeCount];
  for (uint32_t i = 0; i < vm.input_count && i < gcn::TgsiShader::kMaxInputs; ++i) {
    const gpu::ShaderLink& link = vm.inputs[i];
    if (link.semantic == TgsiSemantic::Instance || link.semantic == TgsiSemantic::VertexId || link.location >= p->record_count) continue;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) p->attribute_of[link.location] = static_cast<int8_t>(a);
  }

  // Fixed-function state.
  p->texture_count = desc.texture_count;
  p->color_targets = desc.color_target_count;
  p->depth_test = desc.depth_test;
  p->depth_write = desc.depth_test && desc.depth_write;
  p->depth_function = static_cast<uint32_t>(desc.depth_compare) & 7u;   // (CompareOp is numbered as the Compare Function enumeration)
  p->cull = desc.cull_mode;
  p->clockwise = desc.front_face == g::FrontFace::Clockwise;
  p->provoking_last = desc.provoking_last;
  p->depth_clip = desc.depth_clip;
  const g::BlendState* constant_from = nullptr;
  for (uint32_t t = 0; t < desc.color_target_count; ++t) {
    const bool own = t != 0 && desc.independent_blend;
    const g::BlendState& b = own ? desc.target_blend[t - 1] : desc.blend;
    if (!blend_of(b, !own && desc.alpha_blend, &p->blend[t])) [[unlikely]] return refuse();
    if (b.custom && b.uses_constant()) {
      // One constant colour for every target: targets that use it must agree.
      if (constant_from) {
        for (uint32_t c = 0; c < 4; ++c)
          if (float_bits(constant_from->constant[c]) != float_bits(b.constant[c])) [[unlikely]] return refuse();
      }
      constant_from = &b;
    }
  }
  if (constant_from)
    for (uint32_t c = 0; c < 4; ++c) p->blend_constant[c] = half_bits(constant_from->constant[c]);
  return p;
}

void Vc6V3dGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  if (Vc6V3dGdPipeline* p = owned(pipelines_, pipeline)) {
    if (p->code.valid()) device_.destroy_buffer(p->code);
    (void)pipelines_.erase(p);
  }
}

g::ICommandBuffer* Vc6V3dGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void Vc6V3dGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (Vc6V3dGdCommands* c = owned(recorders_, commands)) (void)recorders_.erase(c);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------
// Submission

namespace {

// The arena's regions.
struct Regions {
  uint64_t rcl = 0, sublists = 0, bcl = 0, bcl_bytes = 0, data = 0, data_bytes = 0;
};
Regions regions_of(uint64_t arena_bytes) {
  Regions r;
  r.rcl = 0;
  r.sublists = kRclRegionBytes;
  r.bcl = r.sublists + kSublistRegionBytes;
  r.bcl_bytes = ((arena_bytes - r.bcl) / 2) & ~uint64_t{63};
  r.data = r.bcl + r.bcl_bytes;
  r.data_bytes = arena_bytes - r.data;
  return r;
}

// The Texture Shader State of `image` (TMU P0 points at it): RGBA8 with the swizzle that puts the channels of a B8G8R8A8 image in place.
bool encode_texture_state(uint32_t version, Vc6V3dGdImage& image, ByteView out) {
  const LevelLayout& l0 = image.layout().levels[0];
  const bool uif = l0.tiling == Tiling::UifNoXor || l0.tiling == Tiling::UifXor;
  const bool bgra = image.format() == g::Format::B8G8R8A8Unorm;
  const uint32_t r = bgra ? 4 : 2, b = bgra ? 2 : 4;   // (Swizzle Red 2, Green 3, Blue 4, Alpha 5)
  const g::Extent2D e = image.extent();
  const uint32_t base = image.level_address(0);
  const uint32_t max_level = image.layout().level_count - 1;
  if (version >= 71) {
    namespace t = cl::texture_shader_state_v71;
    const cl::FieldValue v[] = {{t::kTextureBasePointer, base}, {t::kImageWidth, e.width}, {t::kImageHeight, e.height}, {t::kImageDepth, 1},
                                {t::kTextureType, kTextureTypeRgba8}, {t::kSwizzleR, r}, {t::kSwizzleG, 3}, {t::kSwizzleB, b}, {t::kSwizzleA, 5},
                                {t::kMaxLevel, max_level}, {t::kLevel0IsStrictlyUif, uif}, {t::kLevel0XorEnable, l0.tiling == Tiling::UifXor},
                                {t::kLevel0UbPad, uif ? l0.ub_pad : 0}};
    return cl::encode(version, cl::kTextureShaderStateV71, v, out) == cl::CodecError::None;
  }
  namespace t = cl::texture_shader_state_v42;
  const cl::FieldValue v[] = {{t::kTextureBasePointer, base}, {t::kImageWidth, e.width}, {t::kImageHeight, e.height}, {t::kImageDepth, 1},
                              {t::kTextureType, kTextureTypeRgba8}, {t::kSwizzleR, r}, {t::kSwizzleG, 3}, {t::kSwizzleB, b}, {t::kSwizzleA, 5},
                              {t::kMaxLevel, max_level}, {t::kLevel0IsStrictlyUif, uif}, {t::kLevel0XorEnable, l0.tiling == Tiling::UifXor},
                              {t::kLevel0UbPad, uif ? l0.ub_pad : 0}};
  return cl::encode(version, cl::kTextureShaderStateV42, v, out) == cl::CodecError::None;
}

// The Sampler State of `s` for an image of `levels` levels. Mip filter None reads level 0 only (both LOD limits 0).
bool encode_sampler_state(uint32_t version, const g::SamplerDesc& s, uint32_t levels, ByteView out) {
  namespace f = cl::sampler_state;
  const uint32_t u = static_cast<uint32_t>(s.address_u), v = static_cast<uint32_t>(s.address_v), border = static_cast<uint32_t>(s.border);
  if (u >= sizeof(kWrapModes) || v >= sizeof(kWrapModes) || border >= sizeof(kBorderModes)) [[unlikely]] return false;
  const bool mips = s.mip_filter != g::MipFilter::None && levels > 1;
  const float top = static_cast<float>(levels - 1);
  const float min_lod = mips ? (s.min_lod < top ? s.min_lod : top) : 0.0f;
  const float max_lod = mips ? (s.max_lod < top ? s.max_lod : top) : 0.0f;
  const cl::FieldValue fields[] = {{f::kMagFilterNearest, s.filter == g::Filter::Nearest}, {f::kMinFilterNearest, s.filter == g::Filter::Nearest},
                                   {f::kMipFilterNearest, s.mip_filter != g::MipFilter::Linear}, {f::kWrapS, kWrapModes[u]}, {f::kWrapT, kWrapModes[v]},
                                   {f::kWrapR, cl::wrap_mode::kClamp}, {f::kBorderColorMode, kBorderModes[border]},
                                   {f::kMinLevelOfDetail, lod_u4_8(min_lod)}, {f::kMaxLevelOfDetail, lod_u4_8(max_lod < min_lod ? min_lod : max_lod)},
                                   {f::kFixedBias, mips ? bias_s8_8(s.lod_bias) : 0}};
  return cl::encode(version, cl::kSamplerState, fields, out) == cl::CodecError::None;
}

}  // namespace

bool Vc6V3dGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  Vc6V3dGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording->constants();
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!begin_pass(pass, c.pass)) [[unlikely]] return false;
        in_pass = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        // A pass that drew nothing and clears nothing (or whose clears an earlier part did) leaves its targets as they are.
        if (pass.part_draws != 0 || (!pass.loaded && (pass.clear_colour || pass.clear_depth))) {
          if (!run_part(pass)) [[unlikely]] return false;
        }
        in_pass = false;
        break;
      case Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        if (c.buffer && !s.vertex[c.unit]) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        if (c.buffer && !s.index) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.constants = pushed;
        break;
      }
      case Type::BindTexture: {
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (c.has_view) [[unlikely]] return fail(GdFailure::Unsupported);   // texture views need kFeature2MipmappedLayers
        Vc6V3dGdImage* image = owned(images_, c.image);
        if (!image || !(image->usage() & g::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
        s.texture[c.unit] = image;
        s.sampler[c.unit] = c.sampler;
        break;
      }
      case Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case Type::SetTopology: s.topology = c.topology; break;
      case Type::Draw:
      case Type::DrawIndexed:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!draw(pass, s, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);   // queries, compute, copies, resolves, storage, several viewports: features not offered
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool Vc6V3dGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass{};
  Vc6V3dGdImage* first = owned(images_, pass.color);
  if (!first || !first->colour() || !(first->usage() & g::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
  p.colour[p.colour_count++] = first;
  for (g::IImage* extra : pass.extra_colors) {
    if (!extra) break;
    Vc6V3dGdImage* image = owned(images_, extra);
    if (p.colour_count >= kMaxRenderTargets42 || !image || !image->colour() || !(image->usage() & g::kImageColorAttachment)) [[unlikely]]
      return fail(GdFailure::BadPass);
    p.colour[p.colour_count++] = image;
  }
  p.width = first->extent().width;
  p.height = first->extent().height;
  for (uint32_t n = 0; n < p.colour_count; ++n) {
    const g::Extent2D e = p.colour[n]->extent();
    if (e.width != p.width || e.height != p.height || pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth() || p.depth->extent().width != p.width || p.depth->extent().height != p.height ||
        pass.first_layer[g::kMaxColorTargets] != 0 || pass.level[g::kMaxColorTargets] != 0) [[unlikely]]
      return fail(GdFailure::BadPass);
  }
  p.clear_colour = pass.clear_color;
  p.clear_depth = p.depth && pass.clear_depth;
  const g::Vec4 c = pass.clear_color_value;
  p.clear_words[0] = unorm8(c.x) | unorm8(c.y) << 8 | unorm8(c.z) << 16 | unorm8(c.w) << 24;   // (the TLB keeps R, G, B, A in shader order)
  const float depth = pass.clear_depth_value > 0.0f ? (pass.clear_depth_value < 1.0f ? pass.clear_depth_value : 1.0f) : 0.0f;
  p.depth_clear = float_bits(depth);
  p.tiles.render_targets = p.colour_count;
  for (uint32_t n = 0; n < p.colour_count; ++n) p.tiles.bpp[n] = InternalBpp::Bpp32;
  return begin_part(p);
}

bool Vc6V3dGraphicsDevice::begin_part(Pass& p) {
  const Regions r = regions_of(arena_.view().size());
  p.bcl = BinningListBuilder(version_, arena_.view().subview(r.bcl, r.bcl_bytes));
  BinningFrame frame;
  frame.width = p.width;
  frame.height = p.height;
  frame.tiles = p.tiles;
  if (p.bcl.begin(frame) != ControlListError::None) [[unlikely]] return fail(GdFailure::ListRefused);
  p.part_draws = 0;
  p.data_used = 0;
  p.early_z = true;
  p.early_z_direction_known = false;
  return true;
}

bool Vc6V3dGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const Vc6V3dGdPipeline* pl = s.pipeline;
  if (!pl || pl->color_targets > p.colour_count) [[unlikely]] return fail(GdFailure::BadDraw);
  // A target is not sampled in its own pass; every unit the pipeline names is bound.
  for (uint32_t u = 0; u < pl->texture_count; ++u) {
    if (!s.texture[u]) [[unlikely]] return fail(GdFailure::TextureRefused);
    for (uint32_t n = 0; n < p.colour_count; ++n)
      if (p.colour[n] == s.texture[u]) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (indexed && !s.index) [[unlikely]] return fail(GdFailure::BadDraw);
  for (uint32_t k = 0; k < pl->record_count; ++k)
    if (pl->attribute_of[k] >= 0 && !s.vertex[pl->attributes[pl->attribute_of[k]].slot]) [[unlikely]] return fail(GdFailure::BadDraw);
  if (s.topology != g::PrimitiveTopology::TriangleList && s.topology != g::PrimitiveTopology::LineList && s.topology != g::PrimitiveTopology::PointList)
      [[unlikely]]
    return fail(GdFailure::Unsupported);
  if (build_draw(p, s, c, indexed)) return true;
  if (failure_ != GdFailure::None) [[unlikely]] return false;
  // The arena is full: run what the part holds and go on in a new part that loads what this one stored.
  if (p.part_draws == 0) [[unlikely]] return fail(GdFailure::TooLarge);
  if (!run_part(p)) [[unlikely]] return false;
  p.loaded = true;
  if (!begin_part(p)) [[unlikely]] return false;
  if (build_draw(p, s, c, indexed)) return true;
  return failure_ != GdFailure::None ? false : fail(GdFailure::TooLarge);
}

bool Vc6V3dGraphicsDevice::build_draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const Vc6V3dGdPipeline& pl = *s.pipeline;
  const uint32_t count = c.count, instances = c.instance_count;
  if (count == 0 || instances == 0) return true;   // nothing to draw

  // Viewport (the whole target by default) and the clip window: the scissor inside the target and the viewport.
  g::Viewport vp = s.viewport;
  if (!s.has_viewport) vp = g::Viewport{0, 0, static_cast<float>(p.width), static_cast<float>(p.height), 0, 1};
  const float limit = 65536.0f;
  const float values[6] = {vp.x, vp.y, vp.width, vp.height, vp.min_depth, vp.max_depth};
  for (float v : values)
    if (!finite(v) || v > limit || v < -limit) [[unlikely]] return fail(GdFailure::BadDraw);
  int64_t x0 = 0, y0 = 0, x1 = p.width, y1 = p.height;
  auto clip = [&](int64_t a0, int64_t b0, int64_t a1, int64_t b1) {
    x0 = a0 > x0 ? a0 : x0, y0 = b0 > y0 ? b0 : y0, x1 = a1 < x1 ? a1 : x1, y1 = b1 < y1 ? b1 : y1;
  };
  if (s.has_scissor) clip(s.scissor.x, s.scissor.y, int64_t{s.scissor.x} + s.scissor.width, int64_t{s.scissor.y} + s.scissor.height);
  {
    const float vx0 = vp.width < 0 ? vp.x + vp.width : vp.x, vx1 = vp.width < 0 ? vp.x : vp.x + vp.width;
    const float vy0 = vp.height < 0 ? vp.y + vp.height : vp.y, vy1 = vp.height < 0 ? vp.y : vp.y + vp.height;
    const int64_t fx0 = static_cast<int64_t>(vx0) - (static_cast<float>(static_cast<int64_t>(vx0)) > vx0);   // floor
    const int64_t fy0 = static_cast<int64_t>(vy0) - (static_cast<float>(static_cast<int64_t>(vy0)) > vy0);
    const int64_t cx1 = static_cast<int64_t>(vx1) + (static_cast<float>(static_cast<int64_t>(vx1)) < vx1);   // ceil
    const int64_t cy1 = static_cast<int64_t>(vy1) + (static_cast<float>(static_cast<int64_t>(vy1)) < vy1);
    clip(fx0, fy0, cx1, cy1);
  }
  if (x1 <= x0 || y1 <= y0) return true;   // the draw covers no pixel

  // Vertex attributes (records in the shader's input order).
  VertexAttribute records[kMaxAttributes];
  const uint32_t first_instance = c.first_instance;
  for (uint32_t k = 0; k < pl.record_count; ++k) {
    VertexAttribute& r = records[k];
    r.type = AttributeType::Float;
    r.vs_reads = r.cs_reads = 4;   // (the shaders read four words of every input: the VPM layout of the compiler)
    if (pl.attribute_of[k] < 0) {
      r.address = static_.gpu_address + static_cast<uint32_t>(kDummyAttributeOffset);   // an input nothing feeds reads (0, 0, 0, 1)
      r.stride = 0;
      r.components = 1;
      r.max_index = UINT32_MAX;
      continue;
    }
    const g::VertexAttribute& a = pl.attributes[pl.attribute_of[k]];
    const Vc6V3dGdBuffer& vb = *s.vertex[a.slot];
    const uint32_t stride = pl.strides[a.slot];
    const uint32_t element = 4 * g::vertex_format_components(a.format);
    uint64_t offset = s.vertex_offset[a.slot] + a.offset;
    r.components = static_cast<uint8_t>(g::vertex_format_components(a.format));
    r.stride = stride;
    if (a.per_instance) {
      // The element of instance i is first_instance + i / step_rate: the buffer is moved to first_instance (the hardware's instance index starts at 0),
      // and a rate the 16-bit divisor cannot hold, or 0, reads one element for every instance the draw has.
      offset += uint64_t{first_instance} * stride;
      if (a.step_rate == 0 || a.step_rate >= instances) r.stride = 0, r.instance_divisor = 1;
      else if (a.step_rate > 0xFFFF) [[unlikely]] return fail(GdFailure::BadDraw);
      else r.instance_divisor = a.step_rate;
    }
    if (offset > vb.size() || element > vb.size() - offset) [[unlikely]] return fail(GdFailure::BadDraw);   // not even one element in the buffer
    if (uint64_t{vb.address()} + offset > UINT32_MAX) [[unlikely]] return fail(GdFailure::BadDraw);
    r.address = vb.address() + static_cast<uint32_t>(offset);
    const uint64_t last = r.stride ? (vb.size() - offset - element) / r.stride : UINT32_MAX;
    r.max_index = last > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(last);
  }

  // Index buffer.
  Draw d;
  d.kind = indexed ? DrawKind::Indexed : DrawKind::Arrays;
  d.mode = s.topology == g::PrimitiveTopology::TriangleList ? cl::primitive::kTriangles
         : s.topology == g::PrimitiveTopology::LineList     ? cl::primitive::kLines
                                                            : cl::primitive::kPoints;
  d.count = count;
  d.instances = instances;
  if (indexed) {
    const uint32_t bytes = s.index_type == g::IndexType::Uint32 ? 4 : 2;
    const Vc6V3dGdBuffer& ib = *s.index;
    if (s.index_offset % bytes != 0 || s.index_offset >= ib.size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t room = (ib.size() - s.index_offset) / bytes;
    if (uint64_t{c.first} + count > room) [[unlikely]] return fail(GdFailure::BadDraw);
    d.index_bytes = bytes;
    d.index_buffer_address = ib.address() + static_cast<uint32_t>(s.index_offset);
    d.index_buffer_size = static_cast<uint32_t>(ib.size() - s.index_offset);
    d.first = c.first * bytes;
    d.base_vertex = static_cast<uint32_t>(c.vertex_offset);   // (two's complement: the hardware adds it to each index)
  } else {
    d.first = c.first;
  }

  // Room in the arena: the shader state record, the three uniform streams, texture and sampler state for every unit the fragment shader samples.
  const Regions regions = regions_of(arena_.view().size());
  const uint32_t units = static_cast<uint32_t>(__builtin_popcount(pl.samplers_used));
  const uint64_t record_bytes = align_to(shader_state_bytes(version_, pl.record_count, false) + 16, kStateAlignment);
  const uint64_t uniform_bytes = 4ull * (pl.vs_uniform_count + pl.coord_uniform_count + pl.fs_uniforms.count());
  // (each piece is aligned to 32 bytes; each stream has one word more than its uniforms)
  const uint64_t need = record_bytes + uniform_bytes + 3 * (4 + kStateAlignment) + uint64_t{units} * 2 * kStateAlignment + kStateAlignment;
  if (p.data_used + need > regions.data_bytes || p.bcl.written().size() + kBclDrawMargin + kBclEpilogueBytes > regions.bcl_bytes)
    return false;   // full: the caller runs the part
  ByteView data = arena_.view().subview(regions.data, regions.data_bytes);
  auto take = [&](uint64_t bytes, uint32_t* address, ByteView* view) {
    p.data_used = align_to(p.data_used, kStateAlignment);
    *view = data.subview(p.data_used, bytes);
    *address = arena_.gpu_address + static_cast<uint32_t>(regions.data + p.data_used);
    p.data_used += bytes;
  };

  // Texture and sampler state.
  uint32_t texture_state[kGdTextureUnits] = {}, sampler_state[kGdTextureUnits] = {};
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
    if (!(pl.samplers_used >> u & 1u)) continue;
    Vc6V3dGdImage* image = u < pl.texture_count ? s.texture[u] : nullptr;
    if (!image) {   // a unit beyond the pipeline's texture_count: opaque black
      texture_state[u] = static_.gpu_address + static_cast<uint32_t>(kDummyTextureStateOffset);
      sampler_state[u] = static_.gpu_address + static_cast<uint32_t>(kDummySamplerStateOffset);
      continue;
    }
    ByteView tv, sv;
    take(kStateAlignment, &texture_state[u], &tv);
    take(kStateAlignment, &sampler_state[u], &sv);
    if (!encode_texture_state(version_, *image, tv.first(kTextureStateBytes)) ||
        !encode_sampler_state(version_, s.sampler[u], image->layout().level_count, sv.first(kSamplerStateBytes))) [[unlikely]]
      return fail(GdFailure::TextureRefused);
  }

  // Uniform streams.
  const float granularity = version_ >= 71 ? 64.0f : 256.0f;
  const uint32_t viewport_words[4] = {float_bits(vp.width * 0.5f * granularity), float_bits(vp.height * 0.5f * granularity),
                                      float_bits(vp.max_depth - vp.min_depth), float_bits(vp.min_depth)};
  auto stream = [&](ArrayView<const gpu::ShaderUniform> list, uint32_t* address) -> bool {
    ByteView out;
    take(4 * list.size() + 4, address, &out);   // (+4: never a zero-sized stream)
    uint64_t at = 0;
    for (const gpu::ShaderUniform& u : list) {
      uint32_t word = 0;
      switch (u.kind) {
        case gpu::ShaderUniform::Kind::Literal: word = u.bits; break;
        case gpu::ShaderUniform::Kind::Constant: {
          // CONST[index].component of the push constants; what was not pushed reads 0.
          const uint64_t offset = uint64_t{u.index} * 16 + uint64_t{u.component} * 4;
          if (!load_word(s.constants, offset, &word)) word = 0;
          break;
        }
        case gpu::ShaderUniform::Kind::Target: {
          const uint32_t which = u.bits & 0xFF, unit = u.bits >> 8;
          if (which >= static_cast<uint32_t>(Vc6V3dUniform::ViewportXScale) && which <= static_cast<uint32_t>(Vc6V3dUniform::ViewportZOffset)) {
            word = viewport_words[which - static_cast<uint32_t>(Vc6V3dUniform::ViewportXScale)];
          } else if ((which == static_cast<uint32_t>(Vc6V3dUniform::TextureP0) || which == static_cast<uint32_t>(Vc6V3dUniform::TextureP1)) &&
                     unit < kGdTextureUnits && texture_state[unit] != 0) {
            uint8_t bytes[4] = {};
            const ByteView packed(bytes, 4);
            cl::CodecError e;
            if (which == static_cast<uint32_t>(Vc6V3dUniform::TextureP0)) {
              namespace t = cl::tmu_config_parameter_0;
              const cl::FieldValue f[] = {{t::kReturnWordsOfTextureData, u.component & 0xFu}, {t::kTextureStateAddress, texture_state[unit]}};
              e = cl::encode(version_, cl::kTmuConfigParameter0, f, packed);
            } else {
              namespace t = cl::tmu_config_parameter_1;
              const cl::FieldValue f[] = {{t::kOutputType32Bit, u.component & 1u}, {t::kUnnormalizedCoordinates, u.component >> 1 & 1u},
                                          {t::kPerPixelMaskEnable, u.component >> 2 & 1u}, {t::kSamplerStateAddress, sampler_state[unit]}};
              e = cl::encode(version_, cl::kTmuConfigParameter1, f, packed);
            }
            if (e != cl::CodecError::None) [[unlikely]] return false;
            word = uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
          } else [[unlikely]] {
            return false;
          }
          break;
        }
      }
      if (!store_word(out, at, word)) [[unlikely]] return false;
      at += 4;
    }
    return true;
  };
  const ArrayView<const gpu::ShaderUniform> vs_list = pl.vs_uniforms.view();
  ShaderStateInput in;
  if (!stream(vs_list.first(pl.vs_uniform_count), &in.vertex.uniforms_address) ||
      !stream(vs_list.subview(pl.coord_uniform_start, pl.coord_uniform_count), &in.coordinate.uniforms_address) ||
      !stream(pl.fs_uniforms.view(), &in.fragment.uniforms_address)) [[unlikely]]
    return fail(GdFailure::ListRefused);

  // The shader state record.
  const uint32_t code = pl.code.gpu_address;
  in.vertex.code_address = code;
  in.coordinate.code_address = code + pl.coord_offset;
  in.fragment.code_address = code + pl.fs_offset;
  const bool single = pl.vs_target[qpu_target::kStartInFinalThreadSection] != 0;
  in.vertex.single_segment = in.coordinate.single_segment = single;
  in.fragment.single_segment = pl.fs_target[qpu_target::kStartInFinalThreadSection] != 0;
  in.vertex.four_thread = in.coordinate.four_thread = pl.vs_target[qpu_target::kFourThread] != 0;
  in.fragment.four_thread = pl.fs_target[qpu_target::kFourThread] != 0;
  for (uint32_t k = 0; k < pl.record_count; ++k) in.attributes[k] = records[k];
  in.attribute_count = pl.record_count;
  in.vs_output_words = pl.vs_target[qpu_target::kVpmOutputWords];
  in.cs_output_words = pl.vs_target[qpu_target::kCoordVpmOutputWords];
  in.vs.vertex_id = in.cs.vertex_id = pl.vs_target[qpu_target::kVertexIdRead] != 0;
  in.vs.instance_id = in.cs.instance_id = pl.vs_target[qpu_target::kInstanceIdRead] != 0;
  in.fragment_varyings = pl.fs_target[qpu_target::kVaryingWords];
  in.clipping = true;
  in.point_size_in_vertex_data = pl.vs_target[qpu_target::kPointSizeWritten] != 0;
  const bool fs_z = pl.fs_target[qpu_target::kWritesZ] != 0, fs_no_early_z = pl.fs_target[qpu_target::kDisablesEarlyZ] != 0;
  in.fragment_writes_z = fs_z;
  in.early_z_off = fs_no_early_z;
  in.default_attributes_address = static_.gpu_address + static_cast<uint32_t>(kDefaultAttributesOffset);
  in.dummy_attribute_address = static_.gpu_address + static_cast<uint32_t>(kDummyAttributeOffset);
  ByteView record;
  uint32_t record_address = 0;
  take(record_bytes, &record_address, &record);
  ShaderStateResult state;
  if (encode_shader_state(version_, features_.draw_index_record, vpm_bytes_, in, record_address, record, &state) != ShaderStateError::None) [[unlikely]]
    return fail(GdFailure::ListRefused);
  d.shader_state_address = record_address;
  d.attribute_count = state.attribute_count;
  d.vcm_binning = state.vpm.vcm_binning;
  d.vcm_rendering = state.vpm.vcm_rendering;

  // Early Z for the part: every depth-tested draw compares in one direction (LT/LE or GT/GE) and its fragment shader keeps the depth.
  bool draw_early_z = false;
  if (pl.depth_test && p.depth) {
    const uint32_t f = pl.depth_function;
    const bool less = f == cl::compare_function::kLess || f == cl::compare_function::kLequal;
    const bool greater = f == cl::compare_function::kGreater || f == cl::compare_function::kGequal;
    draw_early_z = (less | greater) && !fs_z && !fs_no_early_z;
    if (!draw_early_z || (p.early_z_direction_known && p.early_z_greater != greater)) p.early_z = false;
    p.early_z_direction_known = true;
    p.early_z_greater = greater;
  }

  // The binning list: state, viewport, varying flags, the draw.
  BinningListBuilder& b = p.bcl;
  const bool depth = pl.depth_test && p.depth;
  const uint32_t depth_function = depth ? pl.depth_function : cl::compare_function::kAlways;
  const bool z_updates = depth && pl.depth_write;
  bool blending = false;
  uint32_t enables = 0, masks = 0;
  for (uint32_t t = 0; t < pl.color_targets; ++t) {
    blending |= pl.blend[t].enable;
    enables |= uint32_t{pl.blend[t].enable} << t;
    masks |= (~uint32_t{pl.blend[t].write_mask} & 0xFu) << (4 * t);   // (a set bit disables a channel; bit 0 red)
  }
  const bool forward = pl.cull != g::CullMode::Front, reverse = pl.cull != g::CullMode::Back;
  ControlListError e;
  if (version_ >= 71) {
    namespace f = cl::cfg_bits_v71;
    e = b.state(cl::kCfgBitsV71, {{f::kZClippingMode, pl.depth_clip ? cl::z_clip_mode::kZeroToOne : cl::z_clip_mode::kNone}, {f::kZClampMode, !pl.depth_clip},
                                  {f::kDirect3dProvokingVertex, !pl.provoking_last},
                                  {f::kBlendEnable, blending}, {f::kZUpdatesEnable, z_updates}, {f::kDepthTestFunction, depth_function},
                                  {f::kClockwisePrimitives, pl.clockwise}, {f::kEnableForwardFacingPrimitive, forward},
                                  {f::kEnableReverseFacingPrimitive, reverse}});
  } else {
    namespace f = cl::cfg_bits_v42;
    e = b.state(cl::kCfgBitsV42, {{f::kDirect3dProvokingVertex, !pl.provoking_last}, {f::kBlendEnable, blending}, {f::kEarlyZEnable, draw_early_z},
                                  {f::kEarlyZUpdatesEnable, draw_early_z && z_updates}, {f::kZUpdatesEnable, z_updates},
                                  {f::kDepthTestFunction, depth_function}, {f::kClockwisePrimitives, pl.clockwise},
                                  {f::kEnableForwardFacingPrimitive, forward}, {f::kEnableReverseFacingPrimitive, reverse}});
  }
  if (e == ControlListError::None) {
    namespace w = cl::clip_window;
    e = b.state(cl::kClipWindow, {{w::kClipWindowLeftPixelCoordinate, static_cast<uint64_t>(x0)}, {w::kClipWindowBottomPixelCoordinate, static_cast<uint64_t>(y0)},
                                  {w::kClipWindowWidthInPixels, static_cast<uint64_t>(x1 - x0)}, {w::kClipWindowHeightInPixels, static_cast<uint64_t>(y1 - y0)}});
  }
  if (e == ControlListError::None) e = b.state(cl::kPointSize, {{cl::point_size::kPointSize, kFloatOne}});
  if (e == ControlListError::None) e = b.state(cl::kLineWidth, {{cl::line_width::kLineWidth, kFloatOne}});
  if (e == ControlListError::None) e = b.state(cl::kColorWriteMasks, {{cl::color_write_masks::kMask, masks}});
  if (e == ControlListError::None) e = b.state(cl::kBlendEnables, {{cl::blend_enables::kMask, enables}});
  for (uint32_t t = 0; e == ControlListError::None && t < pl.color_targets; ++t) {
    const GdBlend& x = pl.blend[t];
    if (!x.enable) continue;
    if (version_ >= 71) {
      namespace f = cl::blend_cfg_v71;
      e = b.state(cl::kBlendCfgV71, {{f::kRenderTargetMask, 1u << t}, {f::kColorBlendSrcFactor, x.src_color}, {f::kColorBlendDstFactor, x.dst_color},
                                     {f::kColorBlendMode, x.color_mode}, {f::kAlphaBlendSrcFactor, x.src_alpha}, {f::kAlphaBlendDstFactor, x.dst_alpha},
                                     {f::kAlphaBlendMode, x.alpha_mode}});
    } else {
      namespace f = cl::blend_cfg_v42;
      e = b.state(cl::kBlendCfgV42, {{f::kRenderTargetMask, 1u << t}, {f::kColorBlendSrcFactor, x.src_color}, {f::kColorBlendDstFactor, x.dst_color},
                                     {f::kColorBlendMode, x.color_mode}, {f::kAlphaBlendSrcFactor, x.src_alpha}, {f::kAlphaBlendDstFactor, x.dst_alpha},
                                     {f::kAlphaBlendMode, x.alpha_mode}});
    }
  }
  if (e == ControlListError::None && blending) {
    namespace f = cl::blend_constant_color;
    e = b.state(cl::kBlendConstantColor, {{f::kRedF16, pl.blend_constant[0]}, {f::kGreenF16, pl.blend_constant[1]}, {f::kBlueF16, pl.blend_constant[2]},
                                          {f::kAlphaF16, pl.blend_constant[3]}});
  }
  if (e == ControlListError::None) {
    Viewport v;
    v.x_256 = fixed_256(vp.x);
    v.y_256 = fixed_256(vp.y);
    v.width_256 = fixed_256(vp.width);
    v.height_256 = fixed_256(vp.height);
    v.z_scale = float_bits(vp.max_depth - vp.min_depth);
    v.z_offset = float_bits(vp.min_depth);
    v.z_min = float_bits(vp.min_depth < vp.max_depth ? vp.min_depth : vp.max_depth);
    v.z_max = float_bits(vp.min_depth < vp.max_depth ? vp.max_depth : vp.min_depth);
    e = b.viewport(v);
  }
  if (e == ControlListError::None) {
    const uint32_t flat[2] = {pl.fs_target[qpu_target::kFlatMask0], pl.fs_target[qpu_target::kFlatMask1]};
    const uint32_t none[2] = {0, 0};
    e = b.varying_flags(BinningListBuilder::VaryingFlags::FlatShade, flat);
    if (e == ControlListError::None) e = b.varying_flags(BinningListBuilder::VaryingFlags::NonPerspective, none);
    if (e == ControlListError::None) e = b.varying_flags(BinningListBuilder::VaryingFlags::Centroid, none);
  }
  if (e == ControlListError::None) e = b.draw(d);
  if (e != ControlListError::None) [[unlikely]] return fail(GdFailure::ListRefused);
  ++p.part_draws;
  return true;
}

bool Vc6V3dGraphicsDevice::ensure_tile_buffers(uint32_t tiles_x, uint32_t tiles_y, uint32_t draws, uint64_t* alloc_bytes) {
  const uint64_t alloc = tile_alloc_bytes(1, tiles_x, tiles_y, draws, device_.cpu_page_bytes());
  const uint64_t state = tile_state_bytes(1, tiles_x, tiles_y);
  if (alloc == 0 || state == 0) [[unlikely]] return fail(GdFailure::TooLarge);
  if (!tile_alloc_.valid() || tile_alloc_.size < alloc) {
    if (tile_alloc_.valid()) device_.destroy_buffer(tile_alloc_);
    if (device_.create_buffer(alloc, &tile_alloc_) != BufferError::None) [[unlikely]] return fail(GdFailure::OutOfMemory);
  }
  if (!tile_state_.valid() || tile_state_.size < state) {
    if (tile_state_.valid()) device_.destroy_buffer(tile_state_);
    if (device_.create_buffer(state, &tile_state_) != BufferError::None) [[unlikely]] return fail(GdFailure::OutOfMemory);
  }
  *alloc_bytes = tile_alloc_.size;
  return true;
}

bool Vc6V3dGraphicsDevice::wait_job(const Vc6V3dSubmitted& done) {
  ++jobs_;
  const driver::FenceStatus status = device_.wait(done.last, kGdWaitUs);
  if (status != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  for (uint32_t j = 0; j < done.count; ++j)
    if (device_.job_error(done.jobs[j]) != JobError::None) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool Vc6V3dGraphicsDevice::run_part(Pass& p) {
  if (p.bcl.end(BinningEpilogue{}) != ControlListError::None) [[unlikely]] return fail(GdFailure::ListRefused);
  const FrameTiles& tiles = p.bcl.frame_tiles();
  uint64_t alloc_bytes = 0;
  if (!ensure_tile_buffers(tiles.tiles_x, tiles.tiles_y, p.part_draws, &alloc_bytes)) [[unlikely]] return false;

  // The rendering list: clear or load every target, run the tile lists, store every target.
  RenderingFrame f;
  f.width = p.width;
  f.height = p.height;
  f.tiles = p.tiles;
  f.tile_allocation_address = tile_alloc_.gpu_address;
  const bool clear_colour = !p.loaded && p.clear_colour;
  auto target_of = [](Vc6V3dGdImage& image, TileBuffer buffer, uint32_t image_format) {
    const LevelLayout& l0 = image.layout().levels[0];
    const bool uif = l0.tiling == Tiling::UifNoXor || l0.tiling == Tiling::UifXor;
    TileLoadStore t;
    t.buffer = buffer;
    t.address = image.level_address(0);
    t.memory_format = static_cast<uint32_t>(l0.tiling);   // (Tiling is numbered as the Memory Format enumeration)
    t.image_format = image_format;
    t.height = image.extent().height;
    t.height_in_ub_or_stride = uif ? l0.padded_height_ub : l0.tiling == Tiling::Raster ? l0.stride : 0;
    t.rb_swap = image.format() == g::Format::B8G8R8A8Unorm;   // (the tile buffer holds R, G, B, A)
    return t;
  };
  UtileSize utile;
  if (!utile_size(4, &utile)) [[unlikely]] return fail(GdFailure::ListRefused);
  for (uint32_t n = 0; n < p.colour_count; ++n) {
    Vc6V3dGdImage& image = *p.colour[n];
    const LevelLayout& l0 = image.layout().levels[0];
    RenderTarget& t = f.targets[n];
    t.clear = clear_colour;
    t.clear_color[0] = p.clear_words[0];
    t.uif = l0.tiling == Tiling::UifNoXor || l0.tiling == Tiling::UifXor;
    t.padded_height_ub = l0.padded_height_ub;
    t.uif_block_height = 2 * utile.height;
    const TileLoadStore ls = target_of(image, static_cast<TileBuffer>(n), cl::output_image_format::kRgba8);
    if (!clear_colour) f.loads[f.load_count++] = ls;
    f.stores[f.store_count++] = ls;
  }
  if (p.depth) {
    f.has_depth = true;
    f.internal_depth_type = cl::internal_depth_type::kDepth32f;
    f.clear_depth = !p.loaded && p.clear_depth;
    f.depth_clear = p.depth_clear;
    TileLoadStore z = target_of(*p.depth, TileBuffer::Z, cl::output_image_format::kD32f);
    z.rb_swap = false;
    if (!f.clear_depth) f.loads[f.load_count++] = z;
    f.stores[f.store_count++] = z;
    f.early_z = p.early_z && p.early_z_direction_known;
    f.early_z_greater = p.early_z_greater;
  } else {
    f.early_z = false;
  }
  const Regions r = regions_of(arena_.view().size());
  RenderingResult result;
  const ControlListError e = build_rendering_list(version_, f, arena_.view().subview(r.rcl, kRclRegionBytes), arena_.view().subview(r.sublists, kSublistRegionBytes),
                                                  arena_.gpu_address + static_cast<uint32_t>(r.sublists), &result);
  if (e != ControlListError::None || result.depth_stencil_clear_dropped) [[unlikely]] return fail(GdFailure::ListRefused);

  // The job: bin then render, a cache clean after it so that the CPU reads what the TLB stored.
  arena_.clean();
  Vc6V3dClSubmit job;
  job.bcl_start = arena_.gpu_address + static_cast<uint32_t>(r.bcl);
  job.bcl_end = job.bcl_start + static_cast<uint32_t>(p.bcl.written().size());
  job.rcl_start = arena_.gpu_address + static_cast<uint32_t>(r.rcl);
  job.rcl_end = job.rcl_start + static_cast<uint32_t>(result.rcl_bytes);
  job.qma = tile_alloc_.gpu_address;
  job.qms = static_cast<uint32_t>(alloc_bytes);
  job.qts = tile_state_.gpu_address;
  job.flush_cache = true;
  Vc6V3dSubmitted done;
  if (device_.submit_cl(job, &done) != SubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  last_part_ = GdPartRecord{job.bcl_start, job.bcl_end, job.rcl_start, job.rcl_end, job.qma, job.qms, job.qts, p.part_draws, p.loaded};
  return wait_job(done);
}

bool Vc6V3dGraphicsDevice::generate_mipmaps(Vc6V3dGdImage& image) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  if (!features_.has_tfu) [[unlikely]] return fail(GdFailure::Unsupported);
  const ImageLayout& layout = image.layout();
  const LevelLayout& l0 = layout.levels[0];
  TfuConversion t;
  t.input = TfuInput::Image;
  t.input_tiling = l0.tiling;
  t.input_address = image.level_address(0);
  t.input_padded_height_ub = l0.padded_height_ub;
  t.input_bytes = l0.slice_bytes;
  t.input_buffer_end = uint64_t{image.bo().gpu_address} + image.bo().view().size();
  t.output_address = t.input_address;   // in place: the levels go below level 0 (section 11.8)
  t.output_tiling = l0.tiling;
  t.output_padded_height_ub = l0.padded_height_ub;
  t.output_ub_pad = l0.ub_pad;
  t.width = image.extent().width;
  t.height = image.extent().height;
  t.generate_levels = layout.level_count - 1;
  t.texture_type = kTextureTypeRgba8;   // (a box filter of each byte: the channel order does not matter)
  t.cpp = 4;
  TfuRegisters regs;
  if (tfu_registers(version_, t, &regs) != TfuError::None) [[unlikely]] return fail(GdFailure::ListRefused);
  Vc6V3dTfuSubmit job;
  job.icfg = regs.icfg, job.iia = regs.iia, job.iis = regs.iis, job.ica = regs.ica, job.iua = regs.iua, job.ioa = regs.ioa, job.ios = regs.ios;
  job.ioc = regs.ioc;
  for (uint32_t k = 0; k < 4; ++k) job.coef[k] = regs.coef[k];
  image.bo().clean();
  Vc6V3dSubmitted done;
  if (device_.submit_tfu(job, &done) != SubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++tfu_jobs_;
  return wait_job(done);
}

bool Vc6V3dGraphicsDevice::present(g::IImage* image) {
  Vc6V3dGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & g::kImagePresent) || !i->colour()) [[unlikely]] return false;
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  const uint32_t w = e.width < display_->width() ? e.width : display_->width();
  const uint32_t h = e.height < display_->height() ? e.height : display_->height();
  display_->blit(0, 0, w, h, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::vc6_v3d

#endif  // VC6_V3D_GRAPHICS_DEVICE
