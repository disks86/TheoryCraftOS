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

#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxGraphicsDevice.hpp"

#if defined(AGX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPipelineDesc.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::agx {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
namespace sf = emulation::softfloat;

const char* agx_gd_failure_name(AgxGdFailure failure) {
  switch (failure) {
    case AgxGdFailure::None: return "none";
    case AgxGdFailure::NotRecorded: return "not recorded";
    case AgxGdFailure::BadPass: return "bad render pass";
    case AgxGdFailure::BadDraw: return "bad draw";
    case AgxGdFailure::StateRefused: return "state refused";
    case AgxGdFailure::TextureRefused: return "texture refused";
    case AgxGdFailure::OutOfMemory: return "out of memory";
    case AgxGdFailure::JobFailed: return "job failed";
    case AgxGdFailure::Unsupported: return "unsupported";
  }
  return "?";
}

namespace {

constexpr uint32_t k256 = 0x43800000u;   // 256.0f

uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }

// A float in 1/256 units (the LOD fields), rounded to nearest and clamped to [lo, hi]; a NaN is lo.
int64_t lod_256ths(float value, int64_t lo, int64_t hi) {
  sf::Env env;
  const uint64_t scaled = sf::mul(sf::Format::F32, bits(value), k256, env);
  if (sf::is_nan(sf::Format::F32, scaled)) return lo;
  env.mode = sf::Rounding::NearestEven;
  const int64_t v = sf::to_int(sf::Format::F32, scaled, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}

uint32_t load32(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}
void store32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
// The API's size of a level (Mipmaps.hpp); the plan's level may be larger (padding tiles, power-of-two tail levels, 9.3).
constexpr uint32_t level_size(uint32_t size, uint32_t level) { return level >= 32 || (size >> level) == 0 ? 1u : size >> level; }
constexpr uint32_t swap_red_blue(uint32_t v) { return (v & 0xff00ff00u) | (v >> 16 & 0xffu) | (v & 0xffu) << 16; }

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

template <typename T>
uint32_t count_of(const Hive<T>& hive) {
  uint32_t n = 0;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) ++n;
  return n;
}

// graphics::BlendFactor Zero .. InvConstantAlpha as AgxBlendFactor (the Src1 factors are refused before).
constexpr AgxBlendFactor kFactors[] = {
    AgxBlendFactor::Zero,          AgxBlendFactor::One,                  AgxBlendFactor::SrcColor,      AgxBlendFactor::OneMinusSrcColor,
    AgxBlendFactor::SrcAlpha,      AgxBlendFactor::OneMinusSrcAlpha,     AgxBlendFactor::DstColor,      AgxBlendFactor::OneMinusDstColor,
    AgxBlendFactor::DstAlpha,      AgxBlendFactor::OneMinusDstAlpha,     AgxBlendFactor::SrcAlphaSaturate,
    AgxBlendFactor::ConstantColor, AgxBlendFactor::OneMinusConstantColor, AgxBlendFactor::ConstantAlpha, AgxBlendFactor::OneMinusConstantAlpha,
};
static_assert(sizeof(kFactors) / sizeof(kFactors[0]) == static_cast<uint32_t>(graphics::BlendFactor::Src1Color));
static_assert(static_cast<uint32_t>(graphics::BlendOp::Max) == static_cast<uint32_t>(AgxBlendOp::Max) &&
              static_cast<uint32_t>(graphics::BlendOp::ReverseSubtract) == static_cast<uint32_t>(AgxBlendOp::ReverseSubtract));

AgxBlendFactor factor_of(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return kFactors[i < sizeof(kFactors) / sizeof(kFactors[0]) ? i : 0];
}
AgxBlendOp op_of(graphics::BlendOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return static_cast<AgxBlendOp>(i < kAgxBlendOpCount ? i : 0);
}

bool blend_valid(const graphics::BlendState& b) {
  const auto factor_ok = [](graphics::BlendFactor f) { return static_cast<uint32_t>(f) < graphics::kBlendFactorCount; };
  return factor_ok(b.src_color) && factor_ok(b.dst_color) && factor_ok(b.src_alpha) && factor_ok(b.dst_alpha) &&
         static_cast<uint32_t>(b.color_op) < kAgxBlendOpCount && static_cast<uint32_t>(b.alpha_op) < kAgxBlendOpCount;
}

AgxTargetBlendState blend_target_of(const graphics::BlendState& b) {
  AgxTargetBlendState t;
  t.write_mask = b.write_mask & 0xF;
  if (!b.enable) return t;
  t.blend.enabled = true;
  t.blend.rgb_src = factor_of(b.src_color);
  t.blend.rgb_dst = factor_of(b.dst_color);
  t.blend.alpha_src = factor_of(b.src_alpha);
  t.blend.alpha_dst = factor_of(b.dst_alpha);
  t.blend.rgb_op = op_of(b.color_op);
  t.blend.alpha_op = op_of(b.alpha_op);
  return t;
}

// A vertex format as the prolog reads it (false for the BGRA, BGRX and 11:11:10 float formats, which it does not read).
bool attribute_of(graphics::VertexFormat format, AgxVertexAttribute* out) {
  using graphics::VertexFormat;
  using graphics::VertexType;
  if (static_cast<uint32_t>(format) >= graphics::kVertexFormatCount) [[unlikely]] return false;
  if (format == VertexFormat::Rgb10A2Unorm || format == VertexFormat::Rgb10A2Uint) {
    out->type = format == VertexFormat::Rgb10A2Unorm ? AgxAttributeType::Unorm : AgxAttributeType::Uint;
    out->bits = 10;
    out->components = 4;
    return true;
  }
  if (graphics::vertex_format_packed(format)) [[unlikely]] return false;
  // VertexType Float, Unorm8, Snorm8, Uint8, Sint8, Unorm16, Snorm16, Uint16, Sint16, Half, Uint32, Sint32.
  constexpr AgxAttributeType kTypes[] = {AgxAttributeType::Float, AgxAttributeType::Unorm, AgxAttributeType::Snorm, AgxAttributeType::Uint,
                                         AgxAttributeType::Sint,  AgxAttributeType::Unorm, AgxAttributeType::Snorm, AgxAttributeType::Uint,
                                         AgxAttributeType::Sint,  AgxAttributeType::Float, AgxAttributeType::Uint,  AgxAttributeType::Sint};
  const VertexType type = graphics::vertex_format_type(format);
  const uint32_t t = static_cast<uint32_t>(type);
  if (t >= sizeof(kTypes) / sizeof(kTypes[0])) [[unlikely]] return false;
  out->type = kTypes[t];
  out->bits = static_cast<uint8_t>(graphics::vertex_type_bytes(type) * 8);
  out->components = static_cast<uint8_t>(graphics::vertex_format_components(format));
  return true;
}

// graphics::AddressMode Repeat, ClampToEdge, MirrorRepeat, ClampToBorder, MirrorOnce.
constexpr cs::Wrap kWraps[] = {cs::Wrap::kRepeat, cs::Wrap::kClampToEdge, cs::Wrap::kMirroredRepeat, cs::Wrap::kClampToBorder,
                               cs::Wrap::kMirroredClampToEdge};
// graphics::BorderColor TransparentBlack, OpaqueBlack, OpaqueWhite.
constexpr cs::BorderColour kBorders[] = {cs::BorderColour::kTransparentBlack, cs::BorderColour::kOpaqueBlack, cs::BorderColour::kOpaqueWhite};

// The Sampler descriptor of a SamplerDesc. Fields of features the device does not offer (anisotropy, custom borders, reductions,
// unnormalised coordinates) are ignored, as the interface says a device without them does; comparisons are never made (the backend
// compiles no comparison lookups). Unsupported for a LOD bias: the hardware applies it in the shader (Agx.md 11.4), and the backend's
// programs take none from the sampler.
Status sampler_of(const graphics::SamplerDesc& s, ByteView out) {
  if (static_cast<uint32_t>(s.address_u) >= 5 || static_cast<uint32_t>(s.address_v) >= 5 || static_cast<uint32_t>(s.border) >= 3 ||
      static_cast<uint32_t>(s.mip_filter) >= 3 || static_cast<uint32_t>(s.filter) >= 2 || static_cast<uint32_t>(s.mag_filter) >= 2) [[unlikely]]
    return Status::Invalid;
  if ((bits(s.lod_bias) & 0x7FFFFFFFu) != 0) [[unlikely]] return Status::Unsupported;
  AgxSamplerDesc d;
  const int64_t min_lod = lod_256ths(s.min_lod, 0, INT32_MAX), max_lod = lod_256ths(s.max_lod, 0, INT32_MAX);
  d.min_lod = agx_lod_raw(static_cast<int32_t>(min_lod));
  d.max_lod = agx_lod_raw(static_cast<int32_t>(max_lod < min_lod ? min_lod : max_lod));
  d.minify = s.filter == graphics::Filter::Linear ? cs::Filter::kLinear : cs::Filter::kNearest;
  const graphics::Filter mag = graphics::magnification_filter(s);
  d.magnify = mag == graphics::Filter::Linear ? cs::Filter::kLinear : cs::Filter::kNearest;
  constexpr cs::MipFilter kMips[] = {cs::MipFilter::kNone, cs::MipFilter::kNearest, cs::MipFilter::kLinear};
  d.mip = kMips[static_cast<uint32_t>(s.mip_filter)];
  d.wrap_s = kWraps[static_cast<uint32_t>(s.address_u)];
  d.wrap_t = kWraps[static_cast<uint32_t>(s.address_v)];
  d.wrap_r = d.wrap_s;
  d.border = kBorders[static_cast<uint32_t>(s.border)];
  return agx_sampler(d, out);
}

// The bytes of a TGSI text as the backend's StringView (the text is copied into the module: the caller's may go).
StringView text_of(const ByteBuffer& text) { return StringView(text.view()); }

}  // namespace

// --- Resources --------------------------------------------------------------------------------------------------------------------------

class AgxGdBuffer final : public graphics::IBuffer {
 public:
  AgxGdBuffer(AgxGraphicsDevice& device, uint64_t size) : device_(device), size_(size), shadow_(device.allocator_) {}
  ~AgxGdBuffer() { device_.client_.release(memory_); }
  [[nodiscard]] Status init() {
    if (!shadow_.put_zeros(size_)) [[unlikely]] return Status::OutOfMemory;
    return device_.client_.allocate(size_, AgxHeapKind::General, false, &memory_);
  }
  uint64_t size() const override { return size_; }
  ByteView map() override { return shadow_.writable_view(); }
  void unmap() override { note(memory_.write(0, shadow_.view())); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    ConstByteView range;
    if (!shadow_.view().try_subview(offset, size, &range)) [[unlikely]] {
      unmap();
      return;
    }
    note(memory_.write(offset, range));
  }
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override {
    (void)whole;
    ByteView range;
    if (!shadow_.writable_view().try_subview(offset, bytes.size(), &range) || !range.copy_from(bytes)) [[unlikely]] return false;
    const Status status = memory_.write(offset, bytes);
    note(status);
    return status == Status::Ok;
  }
  bool read_back() override {
    ByteView all = shadow_.writable_view();
    return memory_.read(0, all) == Status::Ok;
  }

  uint64_t address() const { return memory_.gpu; }
  // A write of the CPU copy into the object failed since the last successful one: the GPU would read stale bytes.
  bool stale() const { return stale_; }

 private:
  void note(Status status) { stale_ = status != Status::Ok; }

  AgxGraphicsDevice& device_;
  uint64_t size_;
  ByteBuffer shadow_;
  AgxClientBuffer memory_;
  bool stale_ = false;
};

class AgxGdImage final : public graphics::IImage {
 public:
  AgxGdImage(AgxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), api_(desc) {}
  ~AgxGdImage() {
    device_.client_.release(memory_);
    device_.client_.release(stencil_memory_);
  }

  [[nodiscard]] Status init() {
    const uint32_t w = api_.extent.width, h = api_.extent.height;
    if (w == 0 || h == 0 || w > kAgxGdMaxDimension || h > kAgxGdMaxDimension) [[unlikely]] return Status::Invalid;
    // Multisampling, layers, other kinds and storage images belong to features the device does not offer.
    if (api_.samples != 1 || api_.layers != 1 || api_.kind != graphics::TextureKind::Texture2D || api_.centre_samples ||
        (api_.usage & graphics::kImageStorage) != 0) [[unlikely]]
      return Status::Unsupported;
    if (api_.mip_levels == 0 || api_.mip_levels > graphics::mip_level_limit(api_.extent) || api_.mip_levels > kAgxImageMaxLevels) [[unlikely]]
      return Status::Invalid;
    desc_.kind = AgxImageKind::D2;
    desc_.layout = AgxLayout::GpuTiled;
    desc_.width = w;
    desc_.height = h;
    desc_.levels = api_.mip_levels;
    if (api_.format == Format::D32Float) {
      // Z32_FLOAT with the separate S8 image (11.7): drawn into, never sampled, presented or read by the CPU (limits.sampled_depth is not offered).
      if (api_.usage != graphics::kImageDepthAttachment || api_.mip_levels != 1) [[unlikely]] return Status::Unsupported;
      depth_ = true;
      stencil_ = api_.stencil;
      format_ = agx_format("Z32_FLOAT");
      desc_.depth_stencil = true;
    } else {
      if (api_.format == Format::B8G8R8A8Unorm) format_ = agx_format("B8G8R8A8_UNORM");
      else if (api_.format == Format::R8G8B8A8Unorm) format_ = agx_format("R8G8B8A8_UNORM");
      else [[unlikely]] return Status::Unsupported;
      if ((api_.usage & graphics::kImageDepthAttachment) != 0 || api_.stencil) [[unlikely]] return Status::Invalid;
      rgba_ = api_.format == Format::R8G8B8A8Unorm;
      desc_.renderable = (api_.usage & graphics::kImageColorAttachment) != 0;
    }
    if (!format_) [[unlikely]] return Status::Invalid;
    desc_.channels = format_->channels;
    Status status = agx_plan_image(desc_, &plan_);
    if (status != Status::Ok) [[unlikely]] return status;
    status = device_.client_.allocate(plan_.total_bytes, AgxHeapKind::General, false, &memory_);
    if (status != Status::Ok) [[unlikely]] return status;
    if (stencil_) {
      stencil_format_ = agx_format("S8_UINT");
      if (!stencil_format_) [[unlikely]] return Status::Invalid;
      stencil_desc_ = desc_;
      stencil_desc_.channels = stencil_format_->channels;
      status = agx_plan_image(stencil_desc_, &stencil_plan_);
      if (status == Status::Ok) status = device_.client_.allocate(stencil_plan_.total_bytes, AgxHeapKind::General, false, &stencil_memory_);
      if (status != Status::Ok) [[unlikely]] return status;
    }
    return Status::Ok;
  }

  graphics::Extent2D extent() const override { return api_.extent; }
  Format format() const override { return api_.format; }
  uint32_t mip_levels() const override { return api_.mip_levels; }
  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }

  // A level's bytes are contiguous in layer 0 (9.3); the CPU builds them whole, padding zeroed, and writes them into the object. The
  // level's pixels are the API's size of it (the plan's level may be padded).
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || level >= api_.mip_levels) [[unlikely]] return false;
    const AgxLevelPlan& l = plan_.level[level];
    const uint32_t width = level_size(api_.extent.width, level), height = level_size(api_.extent.height, level);
    if (pixels.size() != uint64_t{width} * height) [[unlikely]] return false;
    ByteBuffer bytes(device_.allocator_);
    if (!bytes.put_zeros(l.bytes)) [[unlikely]] return false;
    ByteView out = bytes.writable_view();
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        uint64_t offset = 0;
        if (!agx_element_offset(plan_, level, 0, x, y, &offset) || offset < l.offset) [[unlikely]] return false;
        const uint32_t v = pixels[uint64_t{y} * width + x];
        store32(out, offset - l.offset, rgba_ ? swap_red_blue(v) : v);
      }
    }
    return memory_.write(l.offset, bytes.view()) == Status::Ok;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= api_.mip_levels) [[unlikely]] return false;
    const AgxLevelPlan& l = plan_.level[level];
    const uint32_t width = level_size(api_.extent.width, level), height = level_size(api_.extent.height, level);
    if (out.size() < uint64_t{width} * height) [[unlikely]] return false;
    ByteBuffer bytes(device_.allocator_);
    if (!bytes.put_zeros(l.bytes)) [[unlikely]] return false;
    ByteView in = bytes.writable_view();
    if (memory_.read(l.offset, in) != Status::Ok) [[unlikely]] return false;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        uint64_t offset = 0;
        if (!agx_element_offset(plan_, level, 0, x, y, &offset) || offset < l.offset) [[unlikely]] return false;
        const uint32_t v = load32(in, offset - l.offset);
        out[uint64_t{y} * width + x] = rgba_ ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return api_.usage; }
  uint64_t address() const { return memory_.gpu; }
  uint64_t stencil_address() const { return stencil_memory_.gpu; }
  const AgxFormatInfo* agx_format_info() const { return format_; }
  const AgxImageDesc& desc() const { return desc_; }
  const AgxImagePlan& plan() const { return plan_; }
  const AgxImageDesc& stencil_desc() const { return stencil_desc_; }
  const AgxImagePlan& stencil_plan() const { return stencil_plan_; }

 private:
  AgxGraphicsDevice& device_;
  graphics::ImageDesc api_;
  bool depth_ = false, stencil_ = false, rgba_ = false;
  const AgxFormatInfo* format_ = nullptr;
  const AgxFormatInfo* stencil_format_ = nullptr;
  AgxImageDesc desc_, stencil_desc_;
  AgxImagePlan plan_, stencil_plan_;
  AgxClientBuffer memory_, stencil_memory_;
};

class AgxGdShaderModule final : public graphics::IShaderModule {
 public:
  AgxGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), text_(allocator), binary_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  // Compiles the text for `color_targets` targets into `out` (a fragment program is the piece the epilog completes).
  [[nodiscard]] gpu::ShaderError compile(const AgxShaderBackend& backend, uint32_t color_targets, gpu::ShaderBinary& out) const {
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = text_of(text_);
    gpu::ShaderOptions options;
    options.standalone = stage_ == graphics::ShaderStage::Vertex;
    options.color_targets = color_targets;
    return backend.compile(source, options, out);
  }
  [[nodiscard]] gpu::ShaderError create(const AgxShaderBackend& backend, const char* tgsi) {
    if (!text_.append(StringView(tgsi).bytes())) [[unlikely]] return gpu::ShaderError::OutOfMemory;
    return compile(backend, 1, binary_);
  }
  const gpu::ShaderBinary& binary() const { return binary_; }

 private:
  graphics::ShaderStage stage_;
  ByteBuffer text_;
  gpu::ShaderBinary binary_;
};

// One attribute of a pipeline, by the vertex program's input (location).
struct AgxGdAttribute {
  bool enabled = false;
  uint8_t slot = 0;
  uint32_t offset = 0;   // from the start of the vertex
  uint32_t bytes = 0;    // of one element
};

class AgxGdPipeline final : public graphics::IPipeline {
 public:
  AgxGdPipeline(allocators::IAllocator& allocator, AgxCodeHeap& heap) : linked(allocator, heap) {}
  uint32_t constant_bytes() const override { return kAgxGdPushConstantBytes; }

  AgxGraphicsPipeline linked;
  AgxGdAttribute attributes[kAgxMaxAttributes];
  uint32_t strides[graphics::kMaxVertexBuffers] = {};
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  uint32_t blend_constants[4] = {};   // fp32 bits
};

// --- The device -------------------------------------------------------------------------------------------------------------------------

AgxGraphicsDevice::AgxGraphicsDevice(allocators::IAllocator& allocator, AgxClient& client)
    : allocator_(allocator), client_(client), backend_(allocator), heap_(allocator, client), general_(allocator, client, AgxHeapKind::General),
      usc_(allocator, client, AgxHeapKind::Usc), cmdbuf_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

AgxGraphicsDevice::~AgxGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();   // (their programs go back to the code heap first)
  modules_.clear();
  images_.clear();
  buffers_.clear();
  heap_.release_all();
  general_.release();
  usc_.release();
}

Status AgxGraphicsDevice::initialize() {
  if (ready_) return Status::Ok;
  if (!client_.opened() || client_.params().gpu_generation < 13) [[unlikely]] return Status::Invalid;
  ready_ = true;
  return Status::Ok;
}

bool AgxGraphicsDevice::fail_status(Status status, AgxGdFailure otherwise, uint32_t line) {
  const AgxGdFailure f = status == Status::OutOfMemory ? AgxGdFailure::OutOfMemory : status == Status::Unsupported ? AgxGdFailure::Unsupported : otherwise;
  return fail(f, status, line);
}

graphics::DeviceInfo AgxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Apple AGX";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kAgxGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
               graphics::kFeatureIndependentBlend | graphics::kFeatureAddressModes;
  d.features2 = graphics::kFeature2RasterizerState | graphics::kFeature2SeparateFilters;
  d.features3 = graphics::kFeature3ProvokingVertexLast;
  d.blend_constant = true;
  d.limits.vertex_attributes = kAgxMaxAttributes;
  d.limits.varyings = graphics::kMaxVaryings;
  d.limits.texture_units = kAgxGdTextureUnits;
  d.limits.color_targets = kAgxGdColorTargets;
  d.limits.vertex_buffers = graphics::kMaxVertexBuffers;
  d.limits.depth_bias = true;
  d.limits.shader_constant_bytes = kAgxGdPushConstantBytes;
  d.limits.stencil = true;
  return d;
}

uint64_t AgxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AgxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AgxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AgxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AgxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AgxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}
const AgxImagePlan* AgxGraphicsDevice::plan(const graphics::IImage* image) const {
  const AgxGdImage* i = owned(images_, image);
  return i ? &i->plan() : nullptr;
}
const AgxImageDesc* AgxGraphicsDevice::image_desc(const graphics::IImage* image) const {
  const AgxGdImage* i = owned(images_, image);
  return i ? &i->desc() : nullptr;
}
uint32_t AgxGraphicsDevice::live_objects() const {
  return count_of(buffers_) + count_of(images_) + count_of(modules_) + count_of(pipelines_) + count_of(recorders_);
}

graphics::IBuffer* AgxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features the device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AgxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (buffer->init() != Status::Ok) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AgxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AgxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AgxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AgxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (image->init() != Status::Ok) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AgxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AgxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AgxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  // The sampler comparisons (sampler_constants), the GL translator's conventions (tgsi_gl), rasterizer-ordered views and the point size
  // (kFeature3PointSize) are not offered: a device without them refuses such a module.
  if (desc.sampler_constants || desc.tgsi_gl || desc.rasterizer_ordered || desc.writes_point_size) [[unlikely]] {
    message_ = "sampler constants, GL conventions, ordered views and point sizes are not supported";
    return nullptr;
  }
  AgxGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->create(backend_, desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    message_ = module->binary().message;
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AgxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AgxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AgxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const AgxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AgxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // What the device does not offer is refused rather than drawn wrongly.
  const bool other_stages = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool unoffered = desc.multisample || desc.logic_op_enable || desc.clip_distances != 0 || desc.cull_distances != 0 || desc.points.enable ||
                         desc.fill_mode == graphics::FillMode::Point || desc.separate_back_fill || desc.line_mode != graphics::LineMode::Aliased ||
                         (desc.depth_bias_modes & ~1u) != 0;
  if (other_stages || stores || unoffered || desc.color_target_count == 0 || desc.color_target_count > kAgxGdColorTargets ||
      desc.attribute_count > graphics::kMaxVertexAttributes || desc.texture_count > kAgxGdTextureUnits || desc.varying_count > graphics::kMaxVaryings)
      [[unlikely]] {
    message_ = "a pipeline feature the device does not offer";
    return nullptr;
  }
  // Blend states: dual-source factors are not offered.
  const graphics::BlendState* states[kAgxGdColorTargets];
  for (uint32_t i = 0; i < kAgxGdColorTargets; ++i) states[i] = i == 0 || !desc.independent_blend ? &desc.blend : &desc.target_blend[i - 1];
  for (uint32_t i = 0; i < desc.color_target_count; ++i)
    if (states[i]->uses_dual_source() || !blend_valid(*states[i])) [[unlikely]] return nullptr;

  // Every field is checked before the pipeline exists.
  AgxGraphicsPipelineDesc linked;
  AgxGdAttribute attributes[kAgxMaxAttributes];
  uint32_t strides[graphics::kMaxVertexBuffers] = {};
  strides[0] = desc.vertex_stride;
  for (uint32_t s = 1; s < graphics::kMaxVertexBuffers; ++s) strides[s] = desc.slot_strides[s];
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    if (a.location >= kAgxMaxAttributes || a.slot >= graphics::kMaxVertexBuffers || attributes[a.location].enabled) [[unlikely]] return nullptr;
    AgxVertexAttribute& at = linked.prolog.attributes[a.location];
    if (!attribute_of(a.format, &at)) [[unlikely]] {
      message_ = "a vertex format the prolog does not read";
      return nullptr;
    }
    at.enabled = true;
    at.per_instance = a.per_instance;
    at.divisor = a.per_instance ? a.step_rate : 1;
    at.stride = strides[a.slot];
    AgxGdAttribute& g = attributes[a.location];
    g.enabled = true;
    g.slot = a.slot;
    g.offset = a.offset;
    g.bytes = agx_vertex_attribute_bytes(at);
    if (g.bytes == 0) [[unlikely]] return nullptr;
  }
  Status status = agx_raster_pipeline(desc, &linked.raster);
  if (status != Status::Ok) [[unlikely]] {
    message_ = status_name(status);
    return nullptr;
  }
  for (uint32_t i = 0; i < desc.color_target_count; ++i) {
    const graphics::BlendState& st = *states[i];
    if (i == 0 && !st.custom && desc.alpha_blend) {
      // Source over destination.
      AgxTargetBlendState& t = linked.targets[i];
      t.blend.enabled = true;
      t.blend.rgb_src = t.blend.alpha_src = AgxBlendFactor::SrcAlpha;
      t.blend.rgb_dst = t.blend.alpha_dst = AgxBlendFactor::OneMinusSrcAlpha;
    } else if (st.custom) {
      linked.targets[i] = blend_target_of(st);
    }
  }
  // A fragment program writing COLOR[0] to all targets is compiled for the pipeline's targets.
  gpu::ShaderBinary fragment(allocator_);
  const gpu::ShaderBinary* fragment_binary = &fs->binary();
  if (desc.color_target_count != 1) {
    if (fs->compile(backend_, desc.color_target_count, fragment) != gpu::ShaderError::None) [[unlikely]] {
      message_ = fragment.message;
      return nullptr;
    }
    fragment_binary = &fragment;
  }
  // Vertex-stage textures are not bound by the interface; the fragment program reads at most the pipeline's units.
  const uint32_t* vt = vs->binary().metadata.target;
  const uint32_t* ft = fragment_binary->metadata.target;
  if (vt[kAgxTargetTextureStates] != 0 || vt[kAgxTargetSamplerStates] != 0 || ft[kAgxTargetTextureStates] > desc.texture_count ||
      ft[kAgxTargetSamplerStates] > desc.texture_count) [[unlikely]] {
    message_ = "textures beyond the pipeline's texture units";
    return nullptr;
  }
  linked.vertex = &vs->binary();
  linked.fragment = fragment_binary;

  AgxGdPipeline* p = pipelines_.emplace(allocator_, heap_);
  if (!p) [[unlikely]] return nullptr;
  const char* message = "";
  status = p->linked.create(linked, &message);
  if (status != Status::Ok) [[unlikely]] {
    message_ = message ? message : status_name(status);
    (void)pipelines_.erase(p);
    return nullptr;
  }
  for (uint32_t i = 0; i < kAgxMaxAttributes; ++i) p->attributes[i] = attributes[i];
  for (uint32_t s = 0; s < graphics::kMaxVertexBuffers; ++s) p->strides[s] = strides[s];
  p->texture_count = desc.texture_count;
  p->color_targets = desc.color_target_count;
  for (uint32_t c = 0; c < 4; ++c) p->blend_constants[c] = bits(desc.blend.constant[c]);
  return p;
}
void AgxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AgxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AgxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kAgxGdPushConstantBytes);
}
void AgxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AgxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission -------------------------------------------------------------------------------------------------------------------------

// What the commands outside draws have bound.
struct AgxGraphicsDevice::Bindings {
  AgxGdPipeline* pipeline = nullptr;   // (its fragment variants are linked on first use)
  struct Vertex {
    AgxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[graphics::kMaxVertexBuffers];
  AgxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  struct Texture {
    AgxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kAgxGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
};

bool AgxGraphicsDevice::bind(Bindings& b, const RecordedCommand& c, ConstByteView constants) {
  switch (c.type) {
    case RecordedCommandType::BindPipeline: {
      AgxGdPipeline* p = owned(pipelines_, c.pipeline);
      if (!p) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
      b.pipeline = p;
      return true;
    }
    case RecordedCommandType::BindVertexBuffer: {
      AgxGdBuffer* buffer = owned(buffers_, c.buffer);
      if (c.unit >= graphics::kMaxVertexBuffers || (c.buffer && !buffer)) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
      b.vertex[c.unit].buffer = buffer;
      b.vertex[c.unit].offset = c.offset;
      return true;
    }
    case RecordedCommandType::BindIndexBuffer: {
      AgxGdBuffer* buffer = owned(buffers_, c.buffer);
      if ((c.buffer && !buffer) || static_cast<uint32_t>(c.index_type) > 1) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
      b.index_buffer = buffer;
      b.index_offset = c.offset;
      b.index_type = c.index_type;
      return true;
    }
    case RecordedCommandType::PushConstants:
      if (!constants.try_subview(c.constants_offset, c.constants_size, &b.constants)) [[unlikely]] return fail(AgxGdFailure::NotRecorded, Status::Invalid);
      return true;
    case RecordedCommandType::BindTexture: {
      AgxGdImage* image = owned(images_, c.image);
      if (c.unit >= kAgxGdTextureUnits || !image || image->depth() || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
        return fail(AgxGdFailure::TextureRefused, Status::Invalid);
      // A view selects levels and layers (kFeature2MipmappedLayers, not offered): the whole image is bound.
      if (c.has_view) [[unlikely]] return fail(AgxGdFailure::Unsupported, Status::Unsupported);
      b.textures[c.unit].image = image;
      b.textures[c.unit].sampler = c.sampler;
      return true;
    }
    case RecordedCommandType::SetViewport:
      b.viewport = c.viewport;
      b.has_viewport = true;
      return true;
    case RecordedCommandType::SetScissor:
      b.scissor = c.scissor;
      b.has_scissor = true;
      return true;
    case RecordedCommandType::SetTopology:
      b.topology = c.topology;
      return true;
    default:
      // Queries, compute, resolves, copies and the other optional commands: none of their feature bits is offered.
      return fail(AgxGdFailure::Unsupported, Status::Unsupported);
  }
}

bool AgxGraphicsDevice::draw(AgxPassEncoder& pass, const AgxPassSetup& setup, Bindings& b, const RecordedCommand& c) {
  AgxGdPipeline* p = b.pipeline;
  if (!p) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
  if (c.count == 0 || c.instance_count == 0) return true;   // nothing to draw
  uint32_t targets = 0;
  for (const AgxPassTarget& t : setup.targets) targets += t.format != nullptr;
  if (p->color_targets > targets) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);

  AgxDrawBindings db;
  switch (b.topology) {
    case graphics::PrimitiveTopology::TriangleList:
      db.raster.primitive = AgxPrimitiveClass::Triangles;
      db.draw.primitive = cs::Primitive::kTriangles;
      break;
    case graphics::PrimitiveTopology::LineList:
      db.raster.primitive = AgxPrimitiveClass::Lines;
      db.draw.primitive = cs::Primitive::kLines;
      break;
    case graphics::PrimitiveTopology::PointList:
      db.raster.primitive = AgxPrimitiveClass::Points;
      db.draw.primitive = cs::Primitive::kPoints;
      break;
    default: return fail(AgxGdFailure::Unsupported, Status::Unsupported);   // patches and adjacency need stages the device does not offer
  }

  const AgxFragmentVariant* variant = nullptr;
  const char* message = "";
  Status status = p->linked.variant(agx_pass_formats(setup), &variant, &message);
  if (status != Status::Ok) [[unlikely]] {
    message_ = message ? message : status_name(status);
    return fail_status(status, AgxGdFailure::StateRefused);
  }

  // Attributes: element 0 of each and the last element inside its buffer (the prolog clamps to it).
  AgxVertexBufferBinding attributes[kAgxMaxAttributes];
  for (uint32_t a = 0; a < kAgxMaxAttributes; ++a) {
    const AgxGdAttribute& at = p->attributes[a];
    if (!at.enabled) continue;
    const Bindings::Vertex& v = b.vertex[at.slot];
    if (!v.buffer || v.buffer->stale()) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
    const uint64_t size = v.buffer->size();
    if (v.offset > size || at.offset > size - v.offset || at.bytes > size - v.offset - at.offset) [[unlikely]]
      return fail(AgxGdFailure::BadDraw, Status::Range);   // not even one element inside the buffer
    const uint64_t start = v.offset + at.offset;
    const uint32_t stride = p->strides[at.slot];
    const uint64_t last = stride == 0 ? 0 : (size - start - at.bytes) / stride;
    attributes[a].base = v.buffer->address() + start;
    attributes[a].clamp = last > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(last);
  }

  // Textures and samplers of the fragment program's state registers 0 ...
  const uint32_t texture_states = variant->link.stage.texture_states, sampler_states = variant->link.stage.sampler_states;
  const uint32_t units = texture_states > sampler_states ? texture_states : sampler_states;
  uint8_t textures[kAgxGdTextureUnits * kAgxDescriptorBytes] = {};
  uint8_t samplers[kAgxGdTextureUnits * kAgxSamplerBytes] = {};
  if (units > kAgxGdTextureUnits) [[unlikely]] return fail(AgxGdFailure::TextureRefused, Status::Range);
  for (uint32_t u = 0; u < units; ++u) {
    const Bindings::Texture& t = b.textures[u];
    if (!t.image) [[unlikely]] return fail(AgxGdFailure::TextureRefused, Status::Invalid);
    for (const AgxPassTarget& target : setup.targets)
      if (target.format && target.address == t.image->address()) [[unlikely]] return fail(AgxGdFailure::BadPass, Status::Invalid);
    if (u < texture_states) {
      AgxView view;
      view.format = t.image->agx_format_info();
      view.level_count = t.image->mip_levels();
      status = agx_texture_descriptor(t.image->desc(), t.image->plan(), t.image->address(), view,
                                      ByteView(textures, sizeof(textures)).subview(uint64_t{u} * kAgxDescriptorBytes, kAgxDescriptorBytes));
      if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::TextureRefused);
    }
    if (u < sampler_states) {
      status = sampler_of(t.sampler, ByteView(samplers, sizeof(samplers)).subview(uint64_t{u} * kAgxSamplerBytes, kAgxSamplerBytes));
      if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::TextureRefused);
    }
  }
  // Every view is a 2D image of one layer (kFeatureTextureKinds is not offered).
  uint32_t layer_counts[kAgxGdTextureUnits];
  for (uint32_t& n : layer_counts) n = 1;

  db.attributes = ArrayView<const AgxVertexBufferBinding>(attributes, kAgxMaxAttributes);
  db.base_instance = c.first_instance;
  db.vertex_constants = b.constants;
  db.vertex_layer_counts = ArrayView<const uint32_t>(layer_counts, kAgxGdTextureUnits);
  for (uint32_t i = 0; i < 4; ++i) db.fragment.blend_constants[i] = p->blend_constants[i];
  db.fragment.constants = b.constants;
  db.fragment.layer_counts = ArrayView<const uint32_t>(layer_counts, kAgxGdTextureUnits);
  db.fragment_textures = ConstByteView(textures, uint64_t{texture_states} * kAgxDescriptorBytes);
  db.fragment_samplers = ConstByteView(samplers, uint64_t{sampler_states} * kAgxSamplerBytes);
  if (b.has_viewport) {
    db.viewport = agx_viewport_bits(b.viewport);
  } else {
    // The whole pass, depth 0..1.
    sf::Env env;
    db.viewport = AgxViewportBits{};
    db.viewport.width = static_cast<uint32_t>(sf::from_int(sf::Format::F32, setup.width, env));
    db.viewport.height = static_cast<uint32_t>(sf::from_int(sf::Format::F32, setup.height, env));
  }
  db.has_scissor = b.has_scissor;
  db.scissor = {b.scissor.x, b.scissor.y, b.scissor.width, b.scissor.height};

  db.draw.instances = c.instance_count;
  db.draw.count = c.count;
  if (c.type == RecordedCommandType::DrawIndexed) {
    AgxGdBuffer* ib = b.index_buffer;
    if (!ib || ib->stale()) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
    const uint64_t index_bytes = b.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const uint64_t first = b.index_offset + uint64_t{c.first} * index_bytes;   // (both below 2^35: no wrap)
    const uint64_t bytes = uint64_t{c.count} * index_bytes;
    if (b.index_offset % index_bytes != 0 || first > ib->size() || bytes > ib->size() - first) [[unlikely]]
      return fail(AgxGdFailure::BadDraw, Status::Range);
    db.draw.indexed = true;
    db.draw.index_size = index_bytes == 4 ? cs::IndexSize::kU32 : cs::IndexSize::kU16;
    db.draw.index_buffer = ib->address() + first;
    db.draw.index_buffer_bytes = static_cast<uint32_t>(bytes);
    db.draw.start = static_cast<uint32_t>(c.vertex_offset);   // the index bias, two's complement
    db.base_vertex = static_cast<uint32_t>(c.vertex_offset);
  } else {
    db.draw.start = c.first;
    db.base_vertex = c.first;
  }

  AgxResolvedDraw resolved(allocator_);
  status = agx_resolve_draw(p->linked, *variant, db, &resolved);
  if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::StateRefused);
  status = pass.draw(resolved.draw);
  if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::StateRefused);
  ++last_pass_.draws;
  return true;
}

bool AgxGraphicsDevice::run_pass(const graphics::RecordedCommands& list, uint64_t begin, uint64_t end, ConstByteView constants, Bindings& b) {
  const graphics::RenderPassBegin& pass = list[begin].pass;
  AgxGdImage* color = owned(images_, pass.color);
  if (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(AgxGdFailure::BadPass, Status::Invalid);
  // Layers and levels other than the first belong to kFeature2LayeredTargets / kFeature2MipmappedLayers.
  for (uint32_t i = 0; i <= graphics::kMaxColorTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(AgxGdFailure::Unsupported, Status::Unsupported);
  AgxGdImage* colors[kAgxGdColorTargets] = {color};
  uint32_t count = 1;
  for (uint32_t i = 0; i < kAgxGdColorTargets - 1 && pass.extra_colors[i]; ++i) {
    AgxGdImage* extra = owned(images_, pass.extra_colors[i]);
    if (!extra || extra->depth() || !(extra->usage() & graphics::kImageColorAttachment) || extra->extent().width != color->extent().width ||
        extra->extent().height != color->extent().height) [[unlikely]]
      return fail(AgxGdFailure::BadPass, Status::Invalid);
    colors[count++] = extra;
  }
  AgxGdImage* depth = nullptr;
  if (pass.depth) {
    depth = owned(images_, pass.depth);
    if (!depth || !depth->depth() || depth->extent().width != color->extent().width || depth->extent().height != color->extent().height) [[unlikely]]
      return fail(AgxGdFailure::BadPass, Status::Invalid);
  }

  AgxPassSetup setup;
  setup.width = color->extent().width;
  setup.height = color->extent().height;
  const uint32_t clear[4] = {bits(pass.clear_color_value.x), bits(pass.clear_color_value.y), bits(pass.clear_color_value.z), bits(pass.clear_color_value.w)};
  for (uint32_t i = 0; i < count; ++i) {
    AgxPassTarget& t = setup.targets[i];
    t.format = colors[i]->agx_format_info();
    t.desc = &colors[i]->desc();
    t.plan = &colors[i]->plan();
    t.address = colors[i]->address();
    t.op = pass.clear_color ? AgxBackgroundOp::Clear : AgxBackgroundOp::Load;
    for (uint32_t c = 0; c < 4; ++c) t.clear[c] = clear[c];
    t.store = true;
  }
  if (depth) {
    setup.zls.depth = {true, &depth->desc(), &depth->plan(), depth->address(), 0, 0, !pass.clear_depth, true};
    setup.zls.depth_clear = bits(pass.clear_depth_value);
    if (depth->stencil()) {
      setup.zls.stencil = {true, &depth->stencil_desc(), &depth->stencil_plan(), depth->stencil_address(), 0, 0, !pass.clear_stencil, true};
      setup.zls.stencil_clear = pass.clear_stencil_value;
    }
  }

  last_pass_ = AgxGdPassRecord{};
  general_.reset();
  usc_.reset();
  cmdbuf_.clear();
  AgxPassEncoder encoder(allocator_, client_, general_, usc_);
  Status status = encoder.begin(setup);
  if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::StateRefused);
  for (uint64_t index = begin + 1; index < end; ++index) {
    const RecordedCommand c = list[index];
    if (c.type == RecordedCommandType::Draw || c.type == RecordedCommandType::DrawIndexed) {
      if (!draw(encoder, setup, b, c)) [[unlikely]] return false;
      continue;
    }
    if (c.type == RecordedCommandType::BeginRenderPass) [[unlikely]] return fail(AgxGdFailure::BadPass, Status::Invalid);
    if (!bind(b, c, constants)) [[unlikely]] return false;
  }
  status = encoder.finish(cmdbuf_);
  if (status != Status::Ok) [[unlikely]] return fail_status(status, AgxGdFailure::StateRefused);
  last_pass_.info = encoder.info();
  status = client_.submit(cmdbuf_.view());
  if (status != Status::Ok) [[unlikely]] return fail(status == Status::OutOfMemory ? AgxGdFailure::OutOfMemory : AgxGdFailure::JobFailed, status);
  ++passes_;
  return true;
}

bool AgxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = AgxGdFailure::None;
  status_ = Status::Ok;
  failure_line_ = 0;
  AgxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(AgxGdFailure::NotRecorded, Status::Invalid);
  Bindings b;
  const ConstByteView constants = recorder->constants();
  const graphics::RecordedCommands list = recorder->commands();
  for (uint64_t index = 0; index < list.count(); ++index) {
    const RecordedCommand c = list[index];
    if (c.type == RecordedCommandType::BeginRenderPass) {
      uint64_t end = index + 1;
      while (end < list.count() && list[end].type != RecordedCommandType::EndRenderPass) ++end;
      if (end == list.count()) [[unlikely]] return fail(AgxGdFailure::BadPass, Status::Invalid);   // a pass that never ended is never run
      if (!run_pass(list, index, end, constants, b)) [[unlikely]] return false;
      index = end;
      continue;
    }
    if (c.type == RecordedCommandType::EndRenderPass) [[unlikely]] return fail(AgxGdFailure::BadPass, Status::Invalid);
    if (c.type == RecordedCommandType::Draw || c.type == RecordedCommandType::DrawIndexed) [[unlikely]] return fail(AgxGdFailure::BadDraw, Status::Invalid);
    if (!bind(b, c, constants)) [[unlikely]] return false;
  }
  return true;
}

bool AgxGraphicsDevice::present(graphics::IImage* image) {
  AgxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::agx

#endif  // AGX_GRAPHICS_DEVICE
