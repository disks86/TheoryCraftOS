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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGraphicsDevice.hpp"

#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTexture.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_midgard {

namespace sf = emulation::softfloat;
namespace g = graphics;
namespace MT = mali_isa::midgard_target;
namespace MU = mali_isa::midgard_uniform;

namespace {

constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3F000000, kFloatOne = 0x3F800000, kFloat255 = 0x437F0000;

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

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers) ---
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f_min(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::minimum(sf::Format::F32, a, b, env));
}
uint32_t f_max(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::maximum(sf::Format::F32, a, b, env));
}
uint32_t f_from(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
bool nonzero(float value) { return (bits_of(value) & 0x7FFFFFFFu) != 0; }
// A unorm8 channel: clamped to 0..1 and rounded to nearest even (NaN gives 0).
uint32_t unorm8(uint32_t bits) {
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, f_mul(bits, kFloat255), sf::Rounding::NearestEven, 8, true, 0, env));
}
// An unsigned 8.8 level of detail, clamped to [0, limit].
uint32_t lod_8_8(uint32_t bits, uint32_t limit) {
  sf::Env env;
  const uint64_t v = sf::to_integer_saturating(sf::Format::F32, bits, sf::Rounding::NearestEven, 32, true, 8, env);
  return v > limit ? limit : static_cast<uint32_t>(v);
}
// A signed 8.8 bias, clamped to the field's -128 .. 127.996.
int32_t bias_8_8(uint32_t bits) {
  sf::Env env;
  const int64_t v = static_cast<int64_t>(sf::to_integer_saturating(sf::Format::F32, bits, sf::Rounding::NearestEven, 32, false, 8, env));
  return v < -32768 ? -32768 : (v > 32767 ? 32767 : static_cast<int32_t>(v));
}

// The Formats companion's name of an interface image format.
const char* format_name(g::Format f) {
  switch (f) {
    case g::Format::B8G8R8A8Unorm: return "B8G8R8A8_UNORM";
    case g::Format::R8G8B8A8Unorm: return "R8G8B8A8_UNORM";
    case g::Format::D32Float: return "Z32_FLOAT";
    default: return nullptr;
  }
}
const formats::FormatInfo* format_info(const char* name) { return name ? formats::find_format(name, StringView(name).size()) : nullptr; }

// The format word of a float vertex attribute (kFeatureVertexFormats is not offered).
const formats::FormatInfo* vertex_format(g::VertexFormat f) {
  switch (f) {
    case g::VertexFormat::Float1: return format_info("R32_FLOAT");
    case g::VertexFormat::Float2: return format_info("R32G32_FLOAT");
    case g::VertexFormat::Float3: return format_info("R32G32B32_FLOAT");
    case g::VertexFormat::Float4: return format_info("R32G32B32A32_FLOAT");
    default: return nullptr;
  }
}

// blend::Factor of an interface factor; false for the dual-source ones (kFeature2DualSourceBlend is not offered).
bool blend_factor(g::BlendFactor f, blend::Factor* out) {
  using F = blend::Factor;
  static constexpr F kFactors[] = {F::kZero, F::kOne, F::kSrcColor, F::kOneMinusSrcColor, F::kSrcAlpha, F::kOneMinusSrcAlpha, F::kDstColor,
                                   F::kOneMinusDstColor, F::kDstAlpha, F::kOneMinusDstAlpha, F::kSrcAlphaSaturate, F::kConstantColor,
                                   F::kOneMinusConstantColor, F::kConstantAlpha, F::kOneMinusConstantAlpha};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors) / sizeof(kFactors[0])) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
blend::Op blend_op(g::BlendOp op) {
  using O = blend::Op;
  static constexpr O kOps[] = {O::kAdd, O::kSubtract, O::kReverseSubtract, O::kMin, O::kMax};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < sizeof(kOps) / sizeof(kOps[0]) ? kOps[index] : O::kAdd;
}
// The fixed-function blend of a target, or false when the state is beyond it (a blend shader would be needed, and none is compiled).
bool translate_blend(const g::BlendState& b, bool custom_source_over, rsd::Target* out) {
  blend::TargetState t;
  if (!b.custom) {
    t.enable = custom_source_over;
    t.rgb = t.alpha = custom_source_over ? blend::Equation{blend::Op::kAdd, blend::Factor::kSrcAlpha, blend::Factor::kOneMinusSrcAlpha}
                                         : blend::Equation{};
  } else {
    t.enable = b.enable;
    if (!blend_factor(b.src_color, &t.rgb.src) || !blend_factor(b.dst_color, &t.rgb.dst) || !blend_factor(b.src_alpha, &t.alpha.src) ||
        !blend_factor(b.dst_alpha, &t.alpha.dst)) [[unlikely]]
      return false;
    t.rgb.op = blend_op(b.color_op);
    t.alpha.op = blend_op(b.alpha_op);
    t.write_mask = b.write_mask & 0xF;
    for (uint32_t k = 0; k < 4; ++k) t.constant[k] = bits_of(b.constant[k]);
  }
  // Both colour formats the device offers are blendable 8-bit unorm formats with alpha.
  const blend::Result result = blend::translate_target(t, blend::TargetFormat{});
  if (result.needs_shader) [[unlikely]] return false;
  out->present = true;
  out->blend = result;
  return true;
}

bool wrap_mode(g::AddressMode m, texture::Wrap* out) {
  using W = texture::Wrap;
  switch (m) {
    case g::AddressMode::Repeat: *out = W::kRepeat; return true;
    case g::AddressMode::ClampToEdge: *out = W::kClampToEdge; return true;
    case g::AddressMode::MirrorRepeat: *out = W::kMirroredRepeat; return true;
    case g::AddressMode::ClampToBorder: *out = W::kClampToBorder; return true;
    case g::AddressMode::MirrorOnce: *out = W::kMirroredClampToEdge; return true;
  }
  return false;
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

// The CPU view of DMA memory as 32-bit words (the buffers are 4 KiB aligned and a multiple of 4 bytes long, so the cast holds).
Words dma_words(const driver::DmaBuffer& buffer) {
  Words out;
  if (!buffer.view().try_cast<uint32_t>(&out)) [[unlikely]] return Words();
  return out;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused", "too large",
                                           "out of memory", "submit refused", "job failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- GPU memory ----------------------------------------------------------------------------------------------------------------------------

// DMA memory mapped into the device's address space for as long as it lives.
class GdMapping {
 public:
  GdMapping() = default;
  ~GdMapping() { release(); }
  GdMapping(const GdMapping&) = delete;
  GdMapping& operator=(const GdMapping&) = delete;
  [[nodiscard]] bool allocate(allocators::IAllocator& allocator, MaliMidgardAddressSpace& space, uint64_t bytes) {
    release();
    if (bytes == 0 || bytes > MaliMidgardAddressSpace::kFourGiB) [[unlikely]] return false;
    if (!memory_.allocate(allocator, bytes, 4096)) [[unlikely]] return false;
    MapFlags flags;
    if (space.map(memory_.bus(), memory_.size(), flags, &va_) != MapStatus::kOk) [[unlikely]] {
      memory_.release();
      va_ = 0;
      return false;
    }
    space_ = &space;
    return true;
  }
  void release() {
    if (space_ && va_) (void)space_->unmap(va_, memory_.size());
    space_ = nullptr;
    va_ = 0;
    memory_.release();
  }
  ByteView view() const { return memory_.view(); }
  uint64_t va() const { return va_; }
  void clean() const { memory_.clean(); }
  void invalidate() const { memory_.invalidate(); }
  const driver::DmaBuffer& memory() const { return memory_; }

 private:
  driver::DmaBuffer memory_;
  MaliMidgardAddressSpace* space_ = nullptr;
  uint64_t va_ = 0;
};

// Shader code in the executable region.
class GdCode {
 public:
  GdCode() = default;
  ~GdCode() { release(); }
  GdCode(const GdCode&) = delete;
  GdCode& operator=(const GdCode&) = delete;
  [[nodiscard]] bool place(RangeAllocator<256>& ranges, const driver::DmaBuffer& region, uint64_t region_va, ConstByteView code, uint32_t alignment) {
    release();
    if (code.empty() || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
    const Optional<uint64_t> at = ranges.allocate(code.size(), alignment < 64 ? 64 : alignment);
    if (!at.has_value()) [[unlikely]] return false;
    ranges_ = &ranges;
    va_ = at.value();
    const ByteView to = region.view().subview(va_ - region_va, code.size());
    if (!to.copy_from(code)) [[unlikely]] {
      release();
      return false;
    }
    driver::dma_clean(to);
    return true;
  }
  void release() {
    if (ranges_ && va_) (void)ranges_->release(va_);
    ranges_ = nullptr;
    va_ = 0;
  }
  uint64_t va() const { return va_; }

 private:
  RangeAllocator<256>* ranges_ = nullptr;
  uint64_t va_ = 0;
};

// --- resources ------------------------------------------------------------------------------------------------------------------------------

class MaliMidgardGdBuffer final : public g::IBuffer {
 public:
  explicit MaliMidgardGdBuffer(uint64_t size) : size_(size) {}
  [[nodiscard]] bool init(allocators::IAllocator& allocator, MaliMidgardAddressSpace& space) {
    return size_ <= 0xFFFF'FFFFull && memory_.allocate(allocator, space, size_);
  }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  uint64_t va() const { return memory_.va(); }
  ConstByteView bytes() const { return memory_.view().first(size_); }

 private:
  uint64_t size_;
  GdMapping memory_;
};

class MaliMidgardGdImage final : public g::IImage {
 public:
  explicit MaliMidgardGdImage(const g::ImageDesc& desc) : desc_(desc), info_(format_info(format_name(desc.format))) {}

  [[nodiscard]] bool init(allocators::IAllocator& allocator, MaliMidgardAddressSpace& space, uint8_t architecture, const Features& features) {
    const g::ImageDesc& d = desc_;
    if (!info_ || d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension ||
        d.samples != 1 || d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.stencil || d.centre_samples) [[unlikely]]
      return false;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (kFeature2DepthTextures is not offered)
    } else if ((d.usage & ~uint32_t{g::kImageColorAttachment | g::kImagePresent | g::kImageSampled}) != 0 || d.usage == 0) [[unlikely]] {
      return false;
    }
    surface::ImageDesc s;
    s.layout = surface::Layout::kLinear;
    s.element.bytes = 4;
    s.width = d.extent.width;
    s.height = d.extent.height;
    const Optional<surface::Plan> plan = surface::plan(s);
    if (!plan.has_value()) [[unlikely]] return false;
    plan_ = plan.value();
    // A sampled image keeps its texture descriptor (header and one surface, 64-byte aligned) after its pixels.
    const bool sampled = (d.usage & g::kImageSampled) != 0;
    texture::TextureDesc t;
    t.dimension = texture::Dimension::k2d;
    t.format = info_;
    t.width = d.extent.width;
    t.height = d.extent.height;
    t.layout = surface::Layout::kLinear;
    const uint64_t descriptor_bytes = sampled ? uint64_t{texture::descriptor_words(t)} * 4 : 0;
    if (!memory_.allocate(allocator, space, plan_.total_bytes + descriptor_bytes)) [[unlikely]] return false;
    if (sampled) {
      t.base = memory_.va();
      Words all = dma_words(memory_.memory());
      Words words;
      if (!all.try_subview(Slice(plan_.total_bytes / 4, descriptor_bytes / 4), &words) ||
          !texture::encode_texture(words, architecture, &features, t, plan_)) [[unlikely]] {
        memory_.release();
        return false;
      }
      descriptor_va_ = memory_.va() + plan_.total_bytes;
    }
    memory_.clean();
    return true;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || out.size() < count) [[unlikely]] return false;
    memory_.invalidate();
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ConstByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load32(row, uint64_t{x} * 4));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t word = to_argb(pixels[uint64_t{y} * desc_.extent.width + x]);
        for (uint32_t k = 0; k < 4; ++k) row[uint64_t{x} * 4 + k] = static_cast<uint8_t>(word >> (8 * k));
      }
    }
    memory_.clean();
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  const formats::FormatInfo* info() const { return info_; }
  uint64_t va() const { return memory_.va(); }
  uint64_t descriptor_va() const { return descriptor_va_; }
  uint32_t pitch() const { return plan_.levels[0].row_stride; }
  uint64_t surface_stride() const { return plan_.levels[0].surface_stride; }
  void invalidate() const { memory_.invalidate(); }

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  const formats::FormatInfo* info_;
  surface::Plan plan_;
  GdMapping memory_;
  uint64_t descriptor_va_ = 0;
};

class MaliMidgardGdShaderModule final : public g::IShaderModule {
 public:
  MaliMidgardGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), uniforms(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;                    // the TGSI program (a fragment shader is compiled again for a pipeline with more targets)
  GdCode code;
  gpu::ShaderMetadata metadata;
  List<gpu::ShaderUniform> uniforms;
  rsd::ShaderState shader;

 private:
  g::ShaderStage stage_;
};

// A vertex shader input the pipeline feeds.
struct GdInput {
  uint32_t record = 0;         // the attribute record (IN[record])
  uint32_t format = 0;         // its format word
  uint8_t slot = 0;
  bool per_instance = false;
  uint32_t step_rate = 1;
  uint32_t offset = 0;         // in the vertex
  uint32_t element_bytes = 0;
  uint32_t stride = 0;
};

class MaliMidgardGdPipeline final : public g::IPipeline {
 public:
  explicit MaliMidgardGdPipeline(allocators::IAllocator& allocator) : fs_uniforms(allocator) {}
  const MaliMidgardGdShaderModule* vs = nullptr;
  const MaliMidgardGdShaderModule* fs = nullptr;
  // The fragment program: the module's, or one compiled for this pipeline's targets (FS_COLOR0_WRITES_ALL_CBUFS).
  GdCode fs_code;
  rsd::ShaderState fs_shader;
  gpu::ShaderMetadata fs_metadata;
  List<gpu::ShaderUniform> fs_uniforms;
  bool own_fragment = false;
  GdInput inputs[g::kMaxVertexAttributes];
  uint32_t input_count = 0;
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  uint32_t linked_varyings = 0;
  bool point_size = false;
  bool reads_vertex_id = false, reads_instance_id = false;
  bool cull_front = false, cull_back = false, front_ccw = true;
  rsd::FragmentState fragment;   // depth and the blend of each of color_targets targets (target_count set per pass)
};

// --- the device ---------------------------------------------------------------------------------------------------------------------------

struct MaliMidgardGraphicsDevice::DrawState {
  const MaliMidgardGdPipeline* pipeline = nullptr;
  const MaliMidgardGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const MaliMidgardGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  MaliMidgardGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct MaliMidgardGraphicsDevice::DrawSlot {
  uint64_t vertex_textures[kGdTextureUnits] = {};
  uint64_t fragment_textures[kGdTextureUnits] = {};
};

struct MaliMidgardGraphicsDevice::Pass {
  MaliMidgardGdImage* colour[kGdColorTargetsV5] = {};
  MaliMidgardGdImage* depth = nullptr;
  uint32_t colour_count = 0;
  uint32_t width = 0, height = 0;
  bool clear_color = false, clear_depth = false;
  uint32_t clear_value[4] = {};     // float bits
  uint32_t clear_depth_value = 0;
  bool loaded = false;              // a part ran: the next one loads every target
};

MaliMidgardGraphicsDevice::MaliMidgardGraphicsDevice(allocators::IAllocator& allocator, MaliMidgardDevice& device, const GdLimits& limits)
    : allocator_(allocator), device_(device), limits_(limits), space_(allocator), calls_(allocator), slots_(allocator), buffers_(allocator),
      images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {
  if (limits_.arena_bytes == 0 || limits_.arena_bytes > kGdArenaBytes) limits_.arena_bytes = kGdArenaBytes;
  if (limits_.data_bytes == 0 || limits_.data_bytes > kGdDataBytes) limits_.data_bytes = kGdDataBytes;
  if (limits_.max_draws == 0 || limits_.max_draws > pass::kMaxDraws) limits_.max_draws = pass::kMaxDraws;
  limits_.arena_bytes = (limits_.arena_bytes + 4095) & ~uint64_t{4095};
  limits_.data_bytes = (limits_.data_bytes + 63) & ~uint64_t{63};   // the region used (its memory is whole pages)
}

MaliMidgardGraphicsDevice::~MaliMidgardGraphicsDevice() { release_device_memory(); }

void MaliMidgardGraphicsDevice::release_device_memory() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  data_arena_ = pass::Arena(Words(), 0);
  // The context's chains end and its AS is freed before its page tables and memory go.
  if (space_.ready()) (void)device_.destroy_context(kGdContext, space_);
  if (heap_va_) (void)space_.release_growable(heap_va_);
  if (code_va_) (void)space_.unmap(code_va_, code_.size());
  if (arena_va_) (void)space_.unmap(arena_va_, arena_.size());
  if (data_va_) (void)space_.unmap(data_va_, data_.size());
  heap_va_ = code_va_ = arena_va_ = data_va_ = 0;
  code_.release();
  arena_.release();
  data_.release();
  builder_ = UniquePointer<pass::PassBuilder>();
  backend_ = UniquePointer<mali_isa::MaliIsaMidgardBackend>();
  ready_ = false;
}

pass::Arena MaliMidgardGraphicsDevice::data_region() const {
  const Words words = dma_words(data_);
  return words.size() * 4 >= limits_.data_bytes ? pass::Arena(words.first(limits_.data_bytes / 4), data_va_) : pass::Arena(Words(), 0);
}

bool MaliMidgardGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started() || device_.lost()) [[unlikely]] return false;
  const Identity& identity = device_.identity();
  if (!identity.product) [[unlikely]] return false;
  architecture_ = identity.architecture();
  color_targets_ = architecture_ == 5 ? kGdColorTargetsV5 : 1;
  replay_tile_list_ = identity.has(Issue::kI11020) || identity.has(Issue::kI11024);
  (void)name_.assign("Arm ");
  (void)name_.append(identity.product->model);
  (void)name_.append(" (Midgard)");
  backend_ = UniquePointer<mali_isa::MaliIsaMidgardBackend>::make(allocator_, allocator_, identity.product_id());
  builder_ = UniquePointer<pass::PassBuilder>::make(allocator_, architecture_, identity.product->hierarchical_tiling,
                                                    identity.product->tile_buffer_colour_bytes / 2u, identity.product->tile_buffer_depth_bytes / 2u);
  bool ok = backend_ && builder_ && (space_.ready() || space_.initialize(device_.coherent(), device_.features().pa_bits));
  if (ok) space_.set_flush(device_.mmu());
  // The executable region: placed by the rules of 9.6 (16 MiB aligned, never across 4 GiB), mapped read-only.
  MapFlags exec;
  exec.executable = true;
  exec.writable = false;
  MapFlags rw;
  ok = ok && code_.allocate(allocator_, kGdCodeBytes) && space_.map(code_.bus(), code_.size(), exec, &code_va_) == MapStatus::kOk;
  ok = ok && code_ranges_.reset(code_va_, code_.size());
  ok = ok && arena_.allocate(allocator_, limits_.arena_bytes) && space_.map(arena_.bus(), arena_.size(), rw, &arena_va_) == MapStatus::kOk;
  ok = ok && data_.allocate(allocator_, (limits_.data_bytes + 4095) & ~uint64_t{4095}) && space_.map(data_.bus(), data_.size(), rw, &data_va_) == MapStatus::kOk;
  ok = ok && space_.reserve_growable(kGdHeapBytes, &heap_va_) == MapStatus::kOk;
  ok = ok && calls_.resize(limits_.max_draws) && slots_.resize(limits_.max_draws);
  ok = ok && dma_words(arena_).size() != 0 && dma_words(data_).size() != 0;
  if (ok) data_arena_ = data_region();
  if (!ok) [[unlikely]] {
    release_device_memory();
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo MaliMidgardGraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.max_push_constant_bytes = kGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureInstancing | g::kFeatureLines | g::kFeatureAddressModes;
  if (color_targets_ > 1) info.features |= g::kFeatureMultipleTargets | g::kFeatureIndependentBlend;
  info.limits.vertex_attributes = g::kMaxVertexAttributes;
  info.limits.varyings = kGdVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = color_targets_;
  info.limits.vertex_buffers = kGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

uint64_t MaliMidgardGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const MaliMidgardGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint64_t MaliMidgardGraphicsDevice::gpu_address(const g::IImage* image) const {
  const MaliMidgardGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
uint64_t MaliMidgardGraphicsDevice::texture_descriptor_address(const g::IImage* image) const {
  const MaliMidgardGdImage* i = owned(images_, image);
  return i ? i->descriptor_va() : 0;
}
uint64_t MaliMidgardGraphicsDevice::shader_address(const g::IShaderModule* module) const {
  const MaliMidgardGdShaderModule* m = owned(modules_, module);
  return m ? m->code.va() : 0;
}

g::IBuffer* MaliMidgardGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  MaliMidgardGdBuffer* buffer = buffers_.emplace(size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init(allocator_, space_)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void MaliMidgardGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (MaliMidgardGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

g::IImage* MaliMidgardGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  MaliMidgardGdImage* image = images_.emplace(desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init(allocator_, space_, architecture_, device_.features())) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void MaliMidgardGraphicsDevice::destroy_image(g::IImage* image) {
  if (MaliMidgardGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

g::IShaderModule* MaliMidgardGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (!desc.tgsi || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment)) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  const StringView text(desc.tgsi);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = text;
  gpu::ShaderBinary binary(allocator_);
  if (backend_->compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  MaliMidgardGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  const bool placed = module->text.append(text.bytes()) &&
                      module->code.place(code_ranges_, code_, code_va_, binary.code.view(), binary.metadata.code_alignment) &&
                      module->uniforms.append(binary.uniforms.view());
  if (!placed) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  module->metadata = binary.metadata;
  if (!rsd::shader_from_metadata(module->metadata, module->code.va(), architecture_, &module->shader)) [[unlikely]] {
    shader_message_ = "the compiled shader does not fit the renderer state";
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void MaliMidgardGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (MaliMidgardGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

g::IPipeline* MaliMidgardGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const MaliMidgardGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const MaliMidgardGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Stages, outputs and state of features this device does not offer.
  const bool unsupported = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.tessellation_stores ||
                           desc.geometry_stores || desc.vertex_stores || desc.fragment_stores || desc.multisample || desc.alpha_to_coverage ||
                           desc.stencil.enable || desc.separate_back_stencil || desc.logic_op_enable || desc.clip_distances || desc.cull_distances ||
                           desc.conservative || desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || !desc.depth_clip ||
                           desc.forced_samples != 0 || nonzero(desc.depth_bias.constant) || nonzero(desc.depth_bias.slope) ||
                           nonzero(desc.depth_bias_slope) || nonzero(desc.depth_bias_units) || desc.line_mode != g::LineMode::Aliased ||
                           desc.provoking_last;
  if (unsupported || desc.color_target_count == 0 || desc.color_target_count > color_targets_ || desc.texture_count > kGdTextureUnits ||
      desc.attribute_count > g::kMaxVertexAttributes || desc.varying_count > kGdVaryings || (desc.independent_blend && color_targets_ == 1)) [[unlikely]]
    return nullptr;
  MaliMidgardGdPipeline* p = pipelines_.emplace(allocator_);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> g::IPipeline* {
    (void)pipelines_.erase(p);
    return nullptr;
  };
  p->vs = vs;
  p->fs = fs;
  p->texture_count = desc.texture_count;
  p->color_targets = desc.color_target_count;

  // The fragment program for the pipeline's targets: COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS reaches every target only when compiled for them.
  p->fs_shader = fs->shader;
  p->fs_metadata = fs->metadata;
  if (desc.color_target_count != 1) {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(fs->text.view());
    gpu::ShaderOptions options;
    options.color_targets = desc.color_target_count;
    gpu::ShaderBinary binary(allocator_);
    if (backend_->compile(source, options, binary) != gpu::ShaderError::None) [[unlikely]] {
      shader_message_ = binary.message;
      return refuse();
    }
    if (!p->fs_code.place(code_ranges_, code_, code_va_, binary.code.view(), binary.metadata.code_alignment) ||
        !p->fs_uniforms.append(binary.uniforms.view()) ||
        !rsd::shader_from_metadata(binary.metadata, p->fs_code.va(), architecture_, &p->fs_shader)) [[unlikely]]
      return refuse();
    p->fs_metadata = binary.metadata;
    p->own_fragment = true;
  }
  if ((p->fs_metadata.samplers_used >> desc.texture_count) != 0 || vs->metadata.samplers_used != 0) [[unlikely]] return refuse();   // units the pipeline does not declare

  // Vertex inputs: every IN[i] the vertex shader fetches, from the attribute at location i; VERTEXID and INSTANCEID from the special records.
  const gpu::ShaderMetadata& md = vs->metadata;
  const uint32_t inputs = md.input_count < gpu::ShaderMetadata::kMaxInputs ? md.input_count : gpu::ShaderMetadata::kMaxInputs;
  for (uint32_t i = 0; i < inputs; ++i) {
    const gcn::TgsiSemantic semantic = md.inputs[i].semantic;
    p->reads_vertex_id |= semantic == gcn::TgsiSemantic::VertexId;
    p->reads_instance_id |= semantic == gcn::TgsiSemantic::Instance;
  }
  for (uint32_t i = 0; i < pass::kMaxVertexAttributes; ++i) {
    if (!((md.attributes_used >> i) & 1)) continue;
    const g::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot >= kGdVertexBuffers) [[unlikely]] return refuse();
    const formats::FormatInfo* format = vertex_format(attribute->format);
    if (!format) [[unlikely]] return refuse();
    GdInput& in = p->inputs[p->input_count++];
    in.record = i;
    in.format = formats::format_word(*format);
    in.slot = attribute->slot;
    in.per_instance = attribute->per_instance;
    in.step_rate = attribute->step_rate;
    in.offset = attribute->offset;
    in.element_bytes = 4u * (static_cast<uint32_t>(attribute->format) - static_cast<uint32_t>(g::VertexFormat::Float1) + 1);
    in.stride = attribute->slot == 0 ? desc.vertex_stride : desc.slot_strides[attribute->slot];
    if (in.offset > 0x7FFF'FFFFu) [[unlikely]] return refuse();
  }
  // Varyings: each linked record the fragment shader reads must be one the vertex shader writes (both number them by semantic).
  const uint32_t vs_records = vs->metadata.target[MT::kVaryingCount], fs_records = p->fs_metadata.target[MT::kVaryingCount];
  for (uint32_t i = 0; i < p->fs_metadata.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t location = p->fs_metadata.inputs[i].location;
    if (location == gpu::ShaderLink::kNoLocation || location < pass::kFirstLinkedRecord) continue;
    bool written = false;
    for (uint32_t o = 0; o < vs->metadata.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o)
      written |= vs->metadata.outputs[o].location == location;
    if (!written) [[unlikely]] return refuse();
  }
  const uint32_t records = vs_records > fs_records ? vs_records : fs_records;
  p->linked_varyings = records > pass::kFirstLinkedRecord ? records - pass::kFirstLinkedRecord : 0;
  if (p->linked_varyings > pass::kMaxLinkedVaryings) [[unlikely]] return refuse();
  p->point_size = (vs->metadata.target[MT::kFlags] & MT::kFlagPointSize) != 0;

  // Rasterizer: culling and winding as seen on the screen.
  p->cull_back = desc.cull_mode == g::CullMode::Back;
  p->cull_front = desc.cull_mode == g::CullMode::Front;
  p->front_ccw = desc.front_face == g::FrontFace::CounterClockwise;
  // Depth: the API order of rsd::Compare is the interface's.
  rsd::DepthStencil& ds = p->fragment.depth_stencil;
  ds.depth_test = desc.depth_test;
  ds.depth_compare = static_cast<rsd::Compare>(static_cast<uint32_t>(desc.depth_compare));
  ds.depth_write = desc.depth_test && desc.depth_write;
  // Blending: target 0 (and, without independent_blend, every target) takes `blend`, or alpha_blend's source-over when it is not custom; with
  // independent_blend target n takes target_blend[n - 1] as it is (not custom: no blending, every channel written). The blender has one
  // constant colour (11.7): every target that reads it must read the same one.
  bool constant_set = false;
  uint32_t constant = 0;
  for (uint32_t t = 0; t < desc.color_target_count; ++t) {
    const bool own = t != 0 && desc.independent_blend;
    if (!translate_blend(own ? desc.target_blend[t - 1] : desc.blend, !own && desc.alpha_blend, &p->fragment.targets[t])) [[unlikely]]
      return refuse();
    const blend::Result& r = p->fragment.targets[t].blend;
    if (r.uses_constant) {
      if (constant_set && constant != r.constant_bits) [[unlikely]] return refuse();
      constant_set = true;
      constant = r.constant_bits;
    }
  }
  return p;
}
void MaliMidgardGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  if (MaliMidgardGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

g::ICommandBuffer* MaliMidgardGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void MaliMidgardGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (MaliMidgardGdCommands* c = owned(recorders_, commands)) (void)recorders_.erase(c);
}

// --- passes ------------------------------------------------------------------------------------------------------------------------------

bool MaliMidgardGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  for (uint32_t n = 0; n < g::kMaxColorTargets; ++n) {
    const g::IImage* given = n == 0 ? pass.color : pass.extra_colors[n - 1];
    if (!given) {
      // A gap ends the list: nothing may follow it.
      for (uint32_t m = n + 1; m < g::kMaxColorTargets; ++m)
        if (pass.extra_colors[m - 1]) [[unlikely]] return fail(GdFailure::BadPass);
      break;
    }
    if (n >= color_targets_) [[unlikely]] return fail(GdFailure::BadPass);
    MaliMidgardGdImage* image = owned(images_, given);
    if (!image || image->depth() || !(image->usage() & g::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
    p.colour[p.colour_count++] = image;
  }
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth()) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (p.colour_count == 0 && !p.depth) [[unlikely]] return fail(GdFailure::BadPass);
  const g::Extent2D extent = p.colour_count ? p.colour[0]->extent() : p.depth->extent();
  for (uint32_t n = 0; n < p.colour_count; ++n)
    if (p.colour[n]->extent().width != extent.width || p.colour[n]->extent().height != extent.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (p.depth && (p.depth->extent().width != extent.width || p.depth->extent().height != extent.height)) [[unlikely]] return fail(GdFailure::BadPass);
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n) {
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::Unsupported);   // kFeature2LayeredTargets / MipmappedLayers
  }
  p.width = extent.width;
  p.height = extent.height;
  p.clear_color = pass.clear_color && p.colour_count != 0;
  p.clear_depth = pass.clear_depth && p.depth != nullptr;
  p.clear_value[0] = bits_of(pass.clear_color_value.x);
  p.clear_value[1] = bits_of(pass.clear_color_value.y);
  p.clear_value[2] = bits_of(pass.clear_color_value.z);
  p.clear_value[3] = bits_of(pass.clear_color_value.w);
  p.clear_depth_value = bits_of(pass.clear_depth_value);
  call_count_ = 0;
  data_arena_ = data_region();
  return true;
}

framebuffer::Pass MaliMidgardGraphicsDevice::framebuffer_of(const Pass& p) const {
  framebuffer::Pass fb;
  fb.width = p.width;
  fb.height = p.height;
  fb.color_count = p.colour_count ? p.colour_count : 1;   // a depth-only pass has one slot that writes nothing
  if (p.colour_count == 0) fb.color[0].present = false;
  // The clear colour as the RGBA8 internal format holds it: four unorm8 channels R, G, B, A from the low byte up, in each of the four words.
  const uint32_t packed = unorm8(p.clear_value[0]) | unorm8(p.clear_value[1]) << 8 | unorm8(p.clear_value[2]) << 16 | unorm8(p.clear_value[3]) << 24;
  for (uint32_t n = 0; n < p.colour_count; ++n) {
    const MaliMidgardGdImage& image = *p.colour[n];
    const formats::BlendableInfo* blendable = formats::find_blendable(image.info()->api, StringView(image.info()->api).size());
    framebuffer::ColorTarget& c = fb.color[n];
    c.present = true;
    c.internal_format = blendable ? blendable->internal : 0;
    c.writeback_format = blendable ? (architecture_ == 5 ? blendable->writeback_v5 : blendable->writeback_v4) : 0;
    c.tile_bytes = 4;
    c.swizzle = formats::inverse_swizzle(image.info()->swizzle);
    // (block format: linear, the descriptor's default)
    c.base = image.va();
    c.row_stride = image.pitch();
    c.surface_stride = static_cast<uint32_t>(image.surface_stride());
    c.write = true;
    c.clear = p.clear_color && !p.loaded;
    c.preload = !c.clear;
    for (uint32_t& word : c.clear_words) word = packed;
  }
  if (p.depth) {
    framebuffer::DepthStencilTarget& z = fb.zs;
    z.depth = true;
    z.zs_format = desc::enums::ZsFormat::kD32;
    z.zs_bytes = 4;
    z.zs_base = p.depth->va();
    z.zs_row_stride = p.depth->pitch();
    z.zs_surface_stride = static_cast<uint32_t>(p.depth->surface_stride());
    z.zs_write = true;
    z.z_clear = p.clear_depth && !p.loaded;
    z.zs_preload = !z.z_clear;
    z.z_clear_bits = p.clear_depth_value;
    z.v5_z_internal = desc::enums::v5::ZInternalFormat::kD32;
  }
  return fb;
}

bool MaliMidgardGraphicsDevice::prepare_stage(const DrawState& s, const MaliMidgardGdShaderModule& module, const rsd::ShaderState& shader,
                                              ConstByteView constants, uint32_t width, uint32_t height, pass::StageResources* out, DrawSlot& slot,
                                              bool fragment) {
  pass::Arena& data = data_arena_;
  const MaliMidgardGdPipeline& pipe = *s.pipeline;
  const gpu::ShaderMetadata& md = fragment ? pipe.fs_metadata : module.metadata;
  const List<gpu::ShaderUniform>& uniforms = fragment && pipe.own_fragment ? pipe.fs_uniforms : module.uniforms;
  out->shader = shader;
  // Push words in the back end's order: CONST[index].component, literals, and the vertex shader's viewport rows.
  const uint64_t words = uint64_t{shader.uniform_count} * 4;
  if (uniforms.count() > words) [[unlikely]] return fail(GdFailure::StateRefused);
  if (words != 0) {
    Words push;
    uint64_t va = 0;
    if (!data.take(words * 4, 16, &push, &va)) return false;   // the data region is full: the caller runs the part and tries again
    uint32_t viewport[6] = {};
    {
      // x + w / 2 + ndc.x * w / 2, y + h / 2 + ndc.y * h / 2, min + ndc.z * (max - min); the whole framebuffer when none was set.
      const uint32_t vx = s.has_viewport ? bits_of(s.viewport.x) : kFloatZero, vy = s.has_viewport ? bits_of(s.viewport.y) : kFloatZero;
      const uint32_t vw = s.has_viewport ? bits_of(s.viewport.width) : f_from(width);
      const uint32_t vh = s.has_viewport ? bits_of(s.viewport.height) : f_from(height);
      const uint32_t vmin = s.has_viewport ? bits_of(s.viewport.min_depth) : kFloatZero, vmax = s.has_viewport ? bits_of(s.viewport.max_depth) : kFloatOne;
      viewport[MU::kViewportScaleX] = f_mul(vw, kFloatHalf);
      viewport[MU::kViewportScaleY] = f_mul(vh, kFloatHalf);
      viewport[MU::kViewportScaleZ] = f_sub(vmax, vmin);
      viewport[MU::kViewportOffsetX] = f_add(vx, viewport[MU::kViewportScaleX]);
      viewport[MU::kViewportOffsetY] = f_add(vy, viewport[MU::kViewportScaleY]);
      viewport[MU::kViewportOffsetZ] = vmin;
    }
    for (uint64_t i = 0; i < uniforms.count(); ++i) {
      const gpu::ShaderUniform& u = uniforms[i];
      uint32_t word = 0;
      switch (u.kind) {
        case gpu::ShaderUniform::Kind::Literal: word = u.bits; break;
        case gpu::ShaderUniform::Kind::Constant: {
          const uint64_t at = uint64_t{u.index} * 16 + (uint64_t{u.component} & 3) * 4;
          word = at + 4 <= constants.size() ? load32(constants, at) : 0;   // rows past the pushed ones read 0
          break;
        }
        case gpu::ShaderUniform::Kind::Target:
          if (u.bits >= 6) [[unlikely]] return fail(GdFailure::StateRefused);
          word = viewport[u.bits];
          break;
      }
      push[i] = word;
    }
    out->push = push;
  }
  // The constant uniform buffer: CONST rows the shader reads from memory.
  if (shader.uniform_buffers != 0) {
    const uint32_t rows = md.target[MT::kUboRows];
    if (rows == 0 || rows > 4096) [[unlikely]] return fail(GdFailure::StateRefused);
    Words buffer;
    uint64_t va = 0;
    if (!data.take(uint64_t{rows} * 16, 16, &buffer, &va)) return false;
    for (uint32_t i = 0; i < rows * 4; ++i) {
      const uint64_t at = uint64_t{i} * 4;
      buffer[i] = at + 4 <= constants.size() ? load32(constants, at) : 0;
    }
    out->constant_buffer = va;
    out->constant_rows = rows;
  }
  // Textures and samplers: unit n is texture n and sampler n.
  if (shader.textures != 0) {
    if (!fragment || shader.textures > pipe.texture_count || shader.textures != shader.samplers) [[unlikely]] return fail(GdFailure::TextureRefused);
    Words samplers;
    uint64_t va = 0;
    if (!data.take(uint64_t{shader.samplers} * texture::kSamplerWords * 4, 32, &samplers, &va)) return false;
    uint64_t* textures = fragment ? slot.fragment_textures : slot.vertex_textures;
    for (uint32_t u = 0; u < shader.textures; ++u) {
      const MaliMidgardGdImage* image = s.texture[u];
      if (!image || image->depth() || !(image->usage() & g::kImageSampled) || image->descriptor_va() == 0) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      const g::SamplerDesc& sd = s.sampler[u];
      // Comparison, anisotropy, reductions and the stencil plane belong to features this device does not offer.
      if (sd.compare != g::CompareOp::Never || sd.max_anisotropy > 1 || sd.reduction != g::SamplerReduction::Weighted || sd.stencil) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      texture::SamplerDesc sampler;
      sampler.magnify_linear = g::magnification_filter(sd) == g::Filter::Linear;
      sampler.minify_linear = sd.filter == g::Filter::Linear;
      sampler.mip = sd.mip_filter == g::MipFilter::None ? texture::Mip::kNone
                                                         : (sd.mip_filter == g::MipFilter::Nearest ? texture::Mip::kNearest : texture::Mip::kLinear);
      sampler.normalized = !sd.unnormalized;
      constexpr uint32_t kLodLimit = 0xFFFF;   // the 16-bit 8.8 fields
      sampler.min_lod_256 = lod_8_8(bits_of(sd.min_lod), kLodLimit);
      sampler.max_lod_256 = lod_8_8(bits_of(sd.max_lod), kLodLimit);
      if (sampler.max_lod_256 < sampler.min_lod_256) sampler.max_lod_256 = sampler.min_lod_256;
      sampler.lod_bias_256 = bias_8_8(bits_of(sd.lod_bias));
      if (!wrap_mode(sd.address_u, &sampler.wrap[0]) || !wrap_mode(sd.address_v, &sampler.wrap[1])) [[unlikely]] return fail(GdFailure::TextureRefused);
      sampler.wrap[2] = sampler.wrap[1];
      sampler.seamless_cube = false;
      const g::Vec4 border = g::sampler_border_value(sd);
      sampler.border[0] = bits_of(border.x);
      sampler.border[1] = bits_of(border.y);
      sampler.border[2] = bits_of(border.z);
      sampler.border[3] = bits_of(border.w);
      if (!texture::encode_sampler(samplers.subview(uint64_t{u} * texture::kSamplerWords, texture::kSamplerWords), sampler)) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      textures[u] = image->descriptor_va();
    }
    out->textures = ArrayView<const uint64_t>(textures, shader.textures);
    out->samplers = samplers;
  }
  return true;
}

bool MaliMidgardGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const MaliMidgardGdPipeline& pipe = *s.pipeline;
  if (c.count == 0 || c.instance_count == 0) return true;
  if (pipe.color_targets > p.colour_count && p.colour_count != 0) [[unlikely]] return fail(GdFailure::BadDraw);
  // Topology (Draw Mode, 11.4).
  uint32_t mode = 0;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: mode = desc::enums::DrawMode::kTriangles; break;
    case g::PrimitiveTopology::LineList: mode = desc::enums::DrawMode::kLines; break;
    case g::PrimitiveTopology::PointList: mode = desc::enums::DrawMode::kPoints; break;
    default: return fail(GdFailure::Unsupported);   // patches and adjacency need tessellation and geometry shaders
  }
  // The scissor in pixels, inclusive, inside the framebuffer; a draw whose scissor lies outside it draws nothing.
  int64_t x0 = 0, y0 = 0, x1 = int64_t{p.width} - 1, y1 = int64_t{p.height} - 1;
  if (s.has_scissor) {
    const int64_t sx1 = int64_t{s.scissor.x} + s.scissor.width - 1, sy1 = int64_t{s.scissor.y} + s.scissor.height - 1;
    x0 = s.scissor.x > x0 ? s.scissor.x : x0;
    y0 = s.scissor.y > y0 ? s.scissor.y : y0;
    x1 = sx1 < x1 ? sx1 : x1;
    y1 = sy1 < y1 ? sy1 : y1;
    if (s.scissor.width == 0 || s.scissor.height == 0 || x0 > x1 || y0 > y1) return true;
  }

  pass::DrawCall& d = calls_[call_count_];
  DrawSlot& slot = slots_[call_count_];
  d = pass::DrawCall();
  d.draw_mode = mode;
  d.front_ccw = pipe.front_ccw;
  d.cull_front = pipe.cull_front;
  d.cull_back = pipe.cull_back;
  d.point_size = pipe.point_size;
  d.point_size_bits = kFloatOne;
  d.linked_varyings = pipe.linked_varyings;
  d.instance_count = c.instance_count;

  // The vertices the vertex shader runs for: the draw's range, or the range its indices name (read from the index buffer).
  int64_t vertex_start = 0;
  uint64_t vertex_count = 0;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
    const ConstByteView bytes = s.index->bytes();
    if (s.index_offset % size != 0 || s.index_offset > bytes.size() || (uint64_t{c.first} + c.count) * size > bytes.size() - s.index_offset)
      [[unlikely]]
      return fail(GdFailure::BadDraw);
    uint32_t low = 0xFFFF'FFFFu, high = 0;
    const uint64_t start = s.index_offset + uint64_t{c.first} * size;
    for (uint64_t i = 0; i < c.count; ++i) {
      const uint64_t at = start + i * size;
      const uint32_t index = size == 4 ? load32(bytes, at) : (uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8);
      low = index < low ? index : low;
      high = index > high ? index : high;
    }
    vertex_start = int64_t{low} + c.vertex_offset;
    vertex_count = uint64_t{high} - low + 1;
    if (vertex_start < 0 || vertex_start > 0x7FFF'FFFF) [[unlikely]] return fail(GdFailure::BadDraw);
    d.index_type = size == 4 ? desc::enums::IndexType::kUint32 : desc::enums::IndexType::kUint16;
    d.indices = s.index->va() + start;
    d.index_count = c.count;
    d.index_bias = c.vertex_offset;
  } else {
    vertex_start = c.first;
    vertex_count = c.count;
    if (vertex_start > 0x7FFF'FFFF) [[unlikely]] return fail(GdFailure::BadDraw);
  }
  if (vertex_count > 0xFFFF'FFFFull) [[unlikely]] return fail(GdFailure::BadDraw);
  // gl_VertexID and gl_InstanceID: the special records count invocations from 0 (11.3), so a shader that reads them is drawn only where that
  // is the interface's value (status file).
  if ((pipe.reads_vertex_id && (vertex_start != 0 || (indexed && c.vertex_offset != 0))) || (pipe.reads_instance_id && c.first_instance != 0))
    [[unlikely]]
    return fail(GdFailure::Unsupported);
  d.vertex_start = static_cast<uint32_t>(vertex_start);
  d.vertex_count = static_cast<uint32_t>(vertex_count);

  // Vertex inputs: one attribute buffer per input (each has its own rate and divisor).
  const bool instanced = c.instance_count > 1;
  for (uint32_t i = 0; i < pipe.input_count; ++i) {
    const GdInput& in = pipe.inputs[i];
    const MaliMidgardGdBuffer* buffer = s.vertex[in.slot];
    if (!buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t offset = s.vertex_offset[in.slot];
    if (offset > buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    uint64_t address = buffer->va() + offset;
    uint64_t size = buffer->size() - offset;
    attributes::Buffer& b = d.buffers[i];
    if (in.per_instance) {
      // Instance n reads element first_instance + n / step_rate: the buffer starts at element first_instance. The hardware adds the draw's
      // first vertex (Offset start) to per-instance indices of instanced draws too, so the start moves back by that many elements (status file).
      const uint64_t first = uint64_t{c.first_instance} * in.stride;
      if (first > size) [[unlikely]] return fail(GdFailure::BadDraw);
      address += first;
      size -= first;
      if (instanced && vertex_start != 0) {
        const uint64_t back = uint64_t(vertex_start) * in.stride;
        if (address < MaliMidgardAddressSpace::kVaStart + back) [[unlikely]] return fail(GdFailure::Unsupported);
        address -= back;
        size += back;
      }
      b.rate = attributes::Rate::kPerInstance;
      b.divisor = in.step_rate;
    } else if (!indexed) {
      // The vertices read lie inside their buffers (an indexed draw's are the hardware's to bound by the record's size).
      const uint64_t end = uint64_t(vertex_start + vertex_count - 1) * in.stride + in.offset + in.element_bytes;
      if (end > size) [[unlikely]] return fail(GdFailure::BadDraw);
    }
    if (size > 0xFFFF'FFFFull) size = 0xFFFF'FFFFull;
    b.address = address;
    b.stride = in.stride;
    b.size = static_cast<uint32_t>(size);
    d.attributes[in.record] = attributes::Record{i, in.format, static_cast<int32_t>(in.offset)};
  }
  d.buffer_count = pipe.input_count;
  // Records up to the highest input fetched; the ones between that the shader does not fetch name buffer 0 and are never read.
  d.attribute_count = pipe.input_count ? pipe.inputs[pipe.input_count - 1].record + 1 : 0;
  for (uint32_t k = 0; k < d.attribute_count; ++k) {
    if ((pipe.vs->metadata.attributes_used >> k) & 1) continue;
    d.attributes[k] = attributes::Record{0, pipe.inputs[0].format, 0};
  }

  // Viewport and scissor (the clip bounds in pixels, the depth range).
  {
    pass::Viewport& v = d.viewport;
    const uint32_t vx = s.has_viewport ? bits_of(s.viewport.x) : kFloatZero, vy = s.has_viewport ? bits_of(s.viewport.y) : kFloatZero;
    const uint32_t vw = s.has_viewport ? bits_of(s.viewport.width) : f_from(p.width);
    const uint32_t vh = s.has_viewport ? bits_of(s.viewport.height) : f_from(p.height);
    const uint32_t ex = f_add(vx, vw), ey = f_add(vy, vh);
    v.min_x = f_min(vx, ex);
    v.max_x = f_max(vx, ex);
    v.min_y = f_min(vy, ey);
    v.max_y = f_max(vy, ey);
    const uint32_t dmin = s.has_viewport ? bits_of(s.viewport.min_depth) : kFloatZero, dmax = s.has_viewport ? bits_of(s.viewport.max_depth) : kFloatOne;
    v.min_z = f_min(dmin, dmax);
    v.max_z = f_max(dmin, dmax);
    if (x1 > 0xFFFF || y1 > 0xFFFF) [[unlikely]] return fail(GdFailure::StateRefused);
    v.scissor_min_x = static_cast<uint16_t>(x0);
    v.scissor_min_y = static_cast<uint16_t>(y0);
    v.scissor_max_x = static_cast<uint16_t>(x1);
    v.scissor_max_y = static_cast<uint16_t>(y1);
  }

  // Fixed-function fragment state for the pass's targets.
  d.fragment_state = pipe.fragment;
  if (!p.depth) d.fragment_state.depth_stencil.depth_test = d.fragment_state.depth_stencil.depth_write = false;   // no depth attachment
  d.fragment_state.target_count = p.colour_count;
  for (uint32_t n = pipe.color_targets; n < p.colour_count; ++n) {
    // A target the shader does not write keeps its contents.
    rsd::Target& t = d.fragment_state.targets[n];
    blend::TargetState keep;
    keep.write_mask = 0;
    t.present = true;
    t.blend = blend::translate_target(keep, blend::TargetFormat{});
  }

  // Each stage's push words, constant buffer, textures and samplers in the data region. A full region runs the part collected so far, then
  // this draw again into the empty region; a draw that does not fit an empty region is too large.
  const bool prepared = prepare_stage(s, *pipe.vs, pipe.vs->shader, s.constants, p.width, p.height, &d.vertex, slot, false) &&
                        prepare_stage(s, *pipe.fs, pipe.fs_shader, s.constants, p.width, p.height, &d.fragment, slot, true);
  if (!prepared) {
    if (failure_ != GdFailure::None) [[unlikely]] return false;   // a refusal, not a full region
    if (call_count_ == 0) [[unlikely]] return fail(GdFailure::TooLarge);
    if (!run_part(p)) [[unlikely]] return false;
    return draw(p, s, c, indexed);
  }
  ++call_count_;
  if (call_count_ == limits_.max_draws) return run_part(p);
  return true;
}

bool MaliMidgardGraphicsDevice::run_chain(uint64_t head, ChainKind kind, Words fragment_job) {
  ChainRequest request;
  request.space = &space_;
  request.head = head;
  request.kind = kind;
  request.context = kGdContext;
  request.uses_tiler = kind == ChainKind::kVertexTiler;
  request.fragment_descriptor = fragment_job;
  Submission submission;
  if (device_.submit(request, &submission) != JobStatus::kOk) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++chains_;
  if (device_.wait(submission, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool MaliMidgardGraphicsDevice::tile_list_corrupted(Words fragment_job) {
  // Job header word 0, as the GPU wrote it back: the exception code in bits [7:0], the fault source id in bits [31:16].
  uint64_t status = 0;
  if (!unpack(ConstWords(fragment_job.data(), fragment_job.size()), desc::JobHeader::kExceptionStatus, &status)) [[unlikely]] return false;
  const uint32_t code = static_cast<uint32_t>(status & 0xFF), source = static_cast<uint32_t>(status >> 16) & 0xFFFF;
  return (code == reg::kExceptionDataInvalidFault && source == kGdPolygonListReader) || code == reg::kExceptionJobWriteFault;
}

bool MaliMidgardGraphicsDevice::run_draws(Pass& p, uint32_t first, uint32_t count) {
  // No draw left and nothing to clear (or the clear already done by an earlier part): the targets stay as they are.
  if (count == 0 && (p.loaded || !(p.clear_color || p.clear_depth))) return true;
  const Words arena_words = dma_words(arena_);
  pass::Arena arena(arena_words, arena_va_);
  pass::Built built;
  const pass::Status status = builder_->build(arena, framebuffer_of(p), ArrayView<const pass::DrawCall>(calls_.view().subview(first, count)), heap_va_,
                                              heap_va_ + kGdHeapBytes, &built);
  if (status == pass::Status::kArenaFull && count > 1) {
    // Half the draws at a time: the second half loads what the first stored.
    const uint32_t half = count / 2;
    return run_draws(p, first, half) && run_draws(p, first + half, count - half);
  }
  if (status == pass::Status::kArenaFull) [[unlikely]] return fail(GdFailure::TooLarge);
  if (status != pass::Status::kOk) [[unlikely]] return fail(GdFailure::StateRefused);
  data_.clean();
  for (uint32_t attempt = 1;; ++attempt) {
    driver::dma_clean(words_as_bytes(arena_words.first(arena.used_bytes() / 4)));
    if (built.vertex_tiler_head != 0 && !run_chain(built.vertex_tiler_head, ChainKind::kVertexTiler, Words())) [[unlikely]] return false;
    if (run_chain(built.fragment_head, ChainKind::kFragment, built.fragment_job)) break;
    // 11020/11024 (section 16): a fragment chain that failed on a corrupted tile list is replayed, the tiler chain first, at most
    // kGdReplayAttempts times. The part is built again into the same arena: every job's status word starts at 0 again, and the tiler
    // context's heap pointer and hierarchy mask are those of a fresh pass. (kbase turns the vertex jobs into null jobs instead; running
    // them again writes the same varyings, so the result is the same.)
    if (!replay_tile_list_ || built.vertex_tiler_head == 0 || attempt >= kGdReplayAttempts) [[unlikely]] return false;
    driver::dma_invalidate(words_as_bytes(built.fragment_job));
    if (!tile_list_corrupted(built.fragment_job)) [[unlikely]] return false;
    failure_ = GdFailure::None;
    failure_line_ = 0;
    ++replays_;
    pass::Arena again(arena_words, arena_va_);
    if (builder_->build(again, framebuffer_of(p), ArrayView<const pass::DrawCall>(calls_.view().subview(first, count)), heap_va_,
                        heap_va_ + kGdHeapBytes, &built) != pass::Status::kOk) [[unlikely]] return fail(GdFailure::StateRefused);
    arena = again;
  }
  ++parts_;
  p.loaded = true;
  for (uint32_t n = 0; n < p.colour_count; ++n) p.colour[n]->invalidate();
  if (p.depth) p.depth->invalidate();
  return true;
}

bool MaliMidgardGraphicsDevice::run_part(Pass& p) {
  const uint32_t count = call_count_;
  if (!run_draws(p, 0, count)) [[unlikely]] return false;
  call_count_ = 0;
  data_arena_ = data_region();
  return true;
}

bool MaliMidgardGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  MaliMidgardGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording->constants();
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass || !begin_pass(pass, c.pass)) [[unlikely]] return fail(GdFailure::BadPass);
        in_pass = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!run_part(pass)) [[unlikely]] return false;
        in_pass = false;
        break;
      case Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindVertexBuffer: {
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        if (c.buffer && !s.vertex[c.unit]) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      }
      case Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        if (c.buffer && !s.index) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(Slice(c.constants_offset, c.constants_size), &pushed)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.constants = pushed;
        break;
      }
      case Type::BindTexture:
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (c.has_view) [[unlikely]] return fail(GdFailure::Unsupported);   // texture views need kFeature2MipmappedLayers
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        if (!s.texture[c.unit]) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (in_pass) {
          for (uint32_t n = 0; n < pass.colour_count; ++n)
            if (pass.colour[n] == s.texture[c.unit]) [[unlikely]] return fail(GdFailure::BadPass);   // a target is not sampled in its own pass
        }
        break;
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
        for (uint32_t u = 0; s.pipeline && u < s.pipeline->texture_count; ++u)
          for (uint32_t n = 0; n < pass.colour_count; ++n)
            if (pass.colour[n] == s.texture[u]) [[unlikely]] return fail(GdFailure::BadPass);
        if (!draw(pass, s, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);   // queries, compute, copies, resolves, storage: features this device does not offer
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool MaliMidgardGraphicsDevice::present(g::IImage* image) {
  MaliMidgardGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & g::kImagePresent) || i->depth()) [[unlikely]] return false;
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::mali_midgard

#endif  // MALI_MIDGARD_GRAPHICS_DEVICE
