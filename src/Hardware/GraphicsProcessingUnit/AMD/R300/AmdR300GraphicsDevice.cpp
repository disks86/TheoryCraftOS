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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300GraphicsDevice.hpp"

#if defined(AMD_R300_GRAPHICS_DEVICE)

#include "Graphics/Graphics3D/VertexFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FloatBits.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300SoftVertex.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300State.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Texture.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Vertex.hpp"

namespace hardware::amd_r300 {

namespace g = graphics;

namespace {

constexpr uint32_t kFormatArgb8888 = 6;      // RB3D_COLORPITCH format (11.13)
constexpr uint32_t kTexelW8Z8Y8X8 = 0x0C;    // the texel and layout format of both colour formats and of Z24S8 (11.12, 11.18)
constexpr uint32_t kFiller = 0x80000000u;    // a type-2 packet (10.1)
constexpr uint32_t kUploadAlignment = 16;
constexpr uint32_t kD3dClipSpace = 1u << 22;   // VAP_CNTL (11.5)

// Holds the backend's lock (when it has one) for a scope.
class GdLock {
 public:
  explicit GdLock(kernel::Mutex* mutex) : mutex_(mutex) {
    if (mutex_ != nullptr) mutex_->lock();
  }
  ~GdLock() {
    if (mutex_ != nullptr) mutex_->unlock();
  }
  GdLock(const GdLock&) = delete;
  GdLock& operator=(const GdLock&) = delete;

 private:
  kernel::Mutex* mutex_;
};

// The element of `hive` that `object` is (as its interface), or null for an object of another device.
template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (object == nullptr) return nullptr;
  ObjectCursor cursor;
  for (bool more = hive.first(&cursor); more; more = hive.next(&cursor)) {
    T* element = hive.element(cursor);
    if (static_cast<const Base*>(element) == object) return element;
  }
  return nullptr;
}

uint32_t bits_of(const float& value) { return __builtin_bit_cast(uint32_t, value); }

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t v) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(v >> (8 * k));
}
// 0xAARRGGBB and an R8G8B8A8 memory word: red and blue exchanged (its own inverse).
uint32_t swap_red_blue(uint32_t word) { return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16; }

uint64_t align_up64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

enum class ImageKind : uint8_t { None, Bgra, Rgba, Depth };
ImageKind image_kind(g::Format f) {
  switch (f) {
    case g::Format::B8G8R8A8Unorm: return ImageKind::Bgra;
    case g::Format::R8G8B8A8Unorm: return ImageKind::Rgba;
    case g::Format::D32Float: return ImageKind::Depth;
    default: return ImageKind::None;
  }
}

// The interface's blend factors (Zero .. InvConstantAlpha) as the unit's (11.14); the dual-source ones have none.
constexpr BlendFactor kBlendFactors[] = {
    BlendFactor::Zero,          BlendFactor::One,           BlendFactor::SrcColor,      BlendFactor::InvSrcColor,
    BlendFactor::SrcAlpha,      BlendFactor::InvSrcAlpha,   BlendFactor::DstColor,      BlendFactor::InvDstColor,
    BlendFactor::DstAlpha,      BlendFactor::InvDstAlpha,   BlendFactor::SrcAlphaSaturate, BlendFactor::ConstColor,
    BlendFactor::InvConstColor, BlendFactor::ConstAlpha,    BlendFactor::InvConstAlpha,
};
[[nodiscard]] bool blend_factor(g::BlendFactor f, BlendFactor* out) {
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kBlendFactors) / sizeof(kBlendFactors[0])) [[unlikely]] return false;
  *out = kBlendFactors[index];
  return true;
}
// Add, Subtract, ReverseSubtract, Min, Max are in the same order in both.
BlendOp blend_op(g::BlendOp op) { return static_cast<BlendOp>(static_cast<uint32_t>(op) <= 4 ? static_cast<uint32_t>(op) : 0u); }
// Never .. Always and Keep .. DecrementWrap are in the same order in both.
CompareFunc compare_func(g::CompareOp op) { return static_cast<CompareFunc>(static_cast<uint32_t>(op) & 7u); }
StencilOp stencil_op(g::StencilOp op) { return static_cast<StencilOp>(static_cast<uint32_t>(op) & 7u); }

[[nodiscard]] bool primitive_of(g::PrimitiveTopology t, Primitive* out, uint32_t* vertices) {
  switch (t) {
    case g::PrimitiveTopology::TriangleList: *out = Primitive::Triangles, *vertices = 3; return true;
    case g::PrimitiveTopology::LineList: *out = Primitive::Lines, *vertices = 2; return true;
    case g::PrimitiveTopology::PointList: *out = Primitive::Points, *vertices = 1; return true;
    default: return false;
  }
}

[[nodiscard]] bool wrap_of(g::AddressMode mode, TexWrap* out) {
  switch (mode) {
    case g::AddressMode::Repeat: *out = TexWrap::Repeat; return true;
    case g::AddressMode::ClampToEdge: *out = TexWrap::ClampToEdge; return true;
    case g::AddressMode::MirrorRepeat: *out = TexWrap::MirroredRepeat; return true;
    case g::AddressMode::ClampToBorder: *out = TexWrap::ClampToBorder; return true;
    case g::AddressMode::MirrorOnce: *out = TexWrap::MirrorOnceToEdge; return true;
  }
  return false;
}

// The border colours of 11.12 (TX_BORDER_COLOR is ARGB8888).
uint32_t border_argb(g::BorderColor b) {
  switch (b) {
    case g::BorderColor::OpaqueBlack: return 0xFF000000u;
    case g::BorderColor::OpaqueWhite: return 0xFFFFFFFFu;
    default: return 0;
  }
}

// The API colour write mask (bit 0 red .. bit 3 alpha) in framebuffer component order (11.13: bit 0 the low component).
uint32_t framebuffer_mask(uint32_t api_mask, ImageKind kind) {
  if (kind == ImageKind::Rgba) return api_mask & 0xFu;
  return (api_mask >> 2 & 1u) | (api_mask & 2u) | (api_mask & 1u) << 2 | (api_mask & 8u);
}

// The default blend of a pipeline without custom state: source over destination, or none.
g::BlendState effective_blend(const g::BlendState& blend, bool alpha_blend) {
  if (blend.custom) return blend;
  g::BlendState b;
  b.enable = alpha_blend;
  b.src_color = b.src_alpha = g::BlendFactor::SrcAlpha;
  b.dst_color = b.dst_alpha = g::BlendFactor::InvSrcAlpha;
  b.write_mask = 0xF;
  return b;
}

}  // namespace

const char* amd_r300_gd_failure_name(AmdR300GdFailure failure) {
  static constexpr const char* kNames[] = {"none",        "not recorded", "bad pass",        "bad draw",    "state refused", "texture refused",
                                           "unsupported", "out of memory", "stream refused", "not running", "GPU failed"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- the backend over the device --------------------------------------------------------------------------------------------------------

struct AmdR300DeviceGdBackend::Block : AmdR300GdMemory {
  GpuBuffer buffer;
};

AmdR300DeviceGdBackend::AmdR300DeviceGdBackend(AmdR300Device& device)
    : device_(device), chip_(device.chip()), blocks_(device.allocator()) {}

AmdR300DeviceGdBackend::~AmdR300DeviceGdBackend() {
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) device_.buffers().destroy(blocks_.element(cursor)->buffer);
  blocks_.clear();
}

bool AmdR300DeviceGdBackend::running() { return device_.running(); }

AmdR300GdMemory* AmdR300DeviceGdBackend::allocate(uint64_t bytes) {
  if (bytes == 0 || bytes > 0xFFFFFFFFull || !device_.running()) [[unlikely]] return nullptr;
  Block* block = blocks_.emplace();
  if (block == nullptr) [[unlikely]] return nullptr;
  if (device_.buffers().create(Domain::Gtt, bytes, 4096, &block->buffer) != BufferStatus::Ok || block->buffer.cpu.size() < bytes) [[unlikely]] {
    if (block->buffer.live()) device_.buffers().destroy(block->buffer);
    (void)blocks_.erase(block);
    return nullptr;
  }
  block->gpu_address = block->buffer.gpu_address;
  block->bytes = block->buffer.bytes;
  block->cpu = block->buffer.cpu;
  block->cpu.fill(0);
  return block;
}

void AmdR300DeviceGdBackend::release(AmdR300GdMemory* memory) {
  Block* block = owned(blocks_, memory);
  if (block == nullptr) [[unlikely]] return;
  device_.buffers().destroy(block->buffer);
  (void)blocks_.erase(block);
}

bool AmdR300DeviceGdBackend::execute(uint64_t gpu_address, uint32_t dwords) {
  uint64_t fence = 0;
  if (!device_.running() || !device_.submit_indirect_buffer(gpu_address, dwords, &fence)) [[unlikely]] return false;
  return device_.wait_fence(fence, kExecuteTimeoutUs) == amd_radeon::FenceWait::Done;
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------

class AmdR300GdBuffer final : public g::IBuffer {
 public:
  AmdR300GdBuffer(uint64_t size, uint32_t usage) : size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  // GTT memory is the CPU's own (snooped): the view is the buffer itself, and nothing needs copying at unmap.
  ByteView map() override { return memory != nullptr ? memory->cpu.first(size_) : ByteView(); }
  void unmap() override {}
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override {
    (void)whole;
    ByteView range;
    if (memory == nullptr || !memory->cpu.first(size_).try_subview(offset, bytes.size(), &range)) [[unlikely]] return false;
    return range.copy_from(bytes);
  }
  ConstByteView contents() const { return memory != nullptr ? ConstByteView(memory->cpu.first(size_)) : ConstByteView(); }
  uint32_t usage() const { return usage_; }
  AmdR300GdMemory* memory = nullptr;

 private:
  uint64_t size_;
  uint32_t usage_;
};

class AmdR300GdImage final : public g::IImage {
 public:
  explicit AmdR300GdImage(const g::ImageDesc& desc) : desc_(desc), kind_(image_kind(desc.format)) {}

  // The layout (11.18, linear); false for an image this device does not keep.
  [[nodiscard]] bool plan(const AmdR300Chip& chip) {
    const g::ImageDesc& d = desc_;
    if (kind_ == ImageKind::None || d.extent.width == 0 || d.extent.height == 0 || d.samples != 1 || d.mip_levels != 1 ||
        d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.centre_samples) [[unlikely]] {
      return false;
    }
    const bool sampled = (d.usage & g::kImageSampled) != 0;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (sampled_depth is not offered)
    } else {
      constexpr uint32_t kColorUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
      if (d.usage == 0 || (d.usage & ~kColorUsage) != 0 || d.stencil) [[unlikely]] return false;
    }
    if (sampled && (d.extent.width > max_texture_dimension(chip) || d.extent.height > max_texture_dimension(chip))) [[unlikely]] return false;
    LayoutRequest request;
    request.width = d.extent.width;
    request.height = d.extent.height;
    request.format = kTexelW8Z8Y8X8;
    request.render_target = (d.usage & (g::kImageColorAttachment | g::kImageDepthAttachment)) != 0;
    request.depth_buffer = depth();
    request.tiling = TilingRequest::Linear;
    if (compute_layout(chip, request, &layout_) != LayoutStatus::Ok) [[unlikely]] return false;
    // A texture of a render target's memory is read with the explicit pitch when the rows are not of its width (11.12 TX_FORMAT2).
    texture_layout_ = layout_;
    texture_layout_.explicit_pitch = !is_power_of_two(d.extent.width) || layout_.pitch_texels != d.extent.width;
    pitch_ = layout_.level[0].stride_bytes;
    return pitch_ >= d.extent.width * 4;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || out.size() < count || memory == nullptr) [[unlikely]] return false;
    const ConstByteView bytes(memory->cpu);
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t word = load32(bytes, uint64_t{y} * pitch_ + uint64_t{x} * 4);
        out[uint64_t{y} * desc_.extent.width + x] = rgba() ? swap_red_blue(word) : word;
      }
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || pixels.size() != count || memory == nullptr) [[unlikely]] return false;
    const ByteView bytes = memory->cpu;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t argb = pixels[uint64_t{y} * desc_.extent.width + x];
        store32(bytes, uint64_t{y} * pitch_ + uint64_t{x} * 4, rgba() ? swap_red_blue(argb) : argb);
      }
    }
    return true;
  }

  bool depth() const { return kind_ == ImageKind::Depth; }
  bool rgba() const { return kind_ == ImageKind::Rgba; }
  ImageKind kind() const { return kind_; }
  bool has_stencil() const { return desc_.stencil; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t pitch() const { return pitch_; }
  uint32_t pitch_pixels() const { return layout_.pitch_texels; }
  uint64_t bytes() const { return layout_.total_bytes; }
  const BufferLayout& texture_layout() const { return texture_layout_; }
  AmdR300GdMemory* memory = nullptr;

 private:
  g::ImageDesc desc_;
  ImageKind kind_;
  BufferLayout layout_;
  BufferLayout texture_layout_;
  uint32_t pitch_ = 0;
};

class AmdR300GdShader final : public g::IShaderModule {
 public:
  AmdR300GdShader(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), binary(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  List<char> text;              // the TGSI text with a closing zero (fragment programs are compiled again for each pipeline)
  gpu::ShaderBinary binary;     // as compiled at creation (fragment: for one colour target)
  g::VertexShaderFn vertex_function = nullptr;   // the CPU vertex path
  bool cpu = false;             // a vertex module run on the CPU

 private:
  g::ShaderStage stage_;
};

struct GdAttribute {
  uint8_t location = 0, slot = 0, components = 0;
  g::VertexFormat format = g::VertexFormat::Float4;
  uint32_t offset = 0, stride = 0;
};

class AmdR300GdPipeline final : public g::IPipeline {
 public:
  explicit AmdR300GdPipeline(allocators::IAllocator& allocator) : fs_binary(allocator), us(allocator), r5(allocator), pvs(allocator) {}
  uint32_t constant_bytes() const override { return kAmdR300GdConstantBytes; }

  const AmdR300GdShader* vs = nullptr;
  const AmdR300GdShader* fs = nullptr;
  gpu::ShaderBinary fs_binary;   // the fragment program compiled for this pipeline's targets
  UsProgram us;                  // R300/R400 groups
  R5Program r5;                  // R500 group
  PvsProgram pvs;                // chips with a vertex engine
  bool cpu = false;              // the CPU vertex path (no vertex engine)
  GdAttribute attributes[kAmdR300GdAttributes];
  uint32_t attribute_count = 0;
  uint32_t varyings = 0;         // the CPU path: varyings handed to the fragment program
  VertexStreamRegisters streams;
  RsRegisters rs;
  RasterizerRegisters raster;
  DepthStencilAlphaState dsa;    // the depth parts apply when the pass has a depth image
  bool depth_test = false, depth_write = false, stencil = false;
  g::BlendState blend;           // the effective state (alpha_blend made explicit)
  uint32_t color_targets = 1;
  uint32_t texture_count = 0;
  bool writes_depth = false, kills = false;
  uint32_t samplers_used = 0;
};

// --- the device --------------------------------------------------------------------------------------------------------------------------

struct AmdR300GraphicsDevice::Draw {
  const AmdR300GdPipeline* pipeline = nullptr;
  AmdR300GdBuffer* vertex[kAmdR300GdVertexBuffers] = {};
  uint64_t vertex_offset[kAmdR300GdVertexBuffers] = {};
  AmdR300GdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  AmdR300GdImage* texture[kAmdR300GdTextureUnits] = {};
  g::SamplerDesc sampler[kAmdR300GdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  bool dirty = true;             // the state must be written before the next draw packet
  bool empty_window = false;     // the viewport or scissor covers no pixel: draws are skipped
  // What emit_state works from (a draw's pipeline, or a clear's).
  DepthStencilAlphaState dsa;
  g::BlendState blend;
  ViewportState viewport_state;
  ScissorRect scissor_rect;
#if defined(AMD_R300_SOFT_VERTEX)
  SoftViewport soft_viewport;
#endif
};

struct AmdR300GraphicsDevice::Pass {
  AmdR300GdImage* color[kAmdR300GdColorTargets] = {};
  uint32_t color_count = 0;
  AmdR300GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  bool active = false;
};

AmdR300GraphicsDevice::AmdR300GraphicsDevice(allocators::IAllocator& allocator, AmdR300GdBackend& backend, uint32_t stream_dwords,
                                             uint64_t upload_bytes)
    : allocator_(allocator), backend_(backend), chip_(backend.chip()), compiler_(allocator, chip_), checker_(chip_),
      stream_dwords_(stream_dwords < 2 * kAmdR300GdDrawReserve ? 2 * kAmdR300GdDrawReserve : stream_dwords),
      upload_bytes_(upload_bytes < 4096 ? 4096 : align_up64(upload_bytes, 4096)), stream_(allocator), relocs_(allocator),
      cs_buffers_(allocator), reloc_words_(allocator), buffers_(allocator), images_(allocator), shaders_(allocator), pipelines_(allocator),
      recorders_(allocator) {
  (void)name_.assign(StringView("ATI "));
  (void)name_.append(StringView(chip_.name()));
  (void)name_.append(StringView(chip_.has_vertex_engine() ? " (R300 3D)" : " (R300 3D, CPU vertices)"));
}

AmdR300GraphicsDevice::~AmdR300GraphicsDevice() { release(); }

void AmdR300GraphicsDevice::release() {
  GdLock guard(backend_.lock());
  recorders_.clear();
  pipelines_.clear();
  shaders_.clear();
  ObjectCursor cursor;
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) backend_.release(images_.element(cursor)->memory);
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) backend_.release(buffers_.element(cursor)->memory);
  images_.clear();
  buffers_.clear();
  if (ib_ != nullptr) backend_.release(ib_);
  if (upload_ != nullptr) backend_.release(upload_);
  ib_ = upload_ = nullptr;
  clear_vs_ = clear_fs_ = nullptr;
  for (AmdR300GdPipeline*& p : clear_pipeline_) p = nullptr;
  ready_ = false;
}

bool AmdR300GraphicsDevice::compile(const char* text, gpu::ShaderBackendStage stage, uint32_t color_targets, gpu::ShaderBinary& out) {
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  gpu::ShaderOptions options;
  options.color_targets = color_targets == 0 ? 1 : color_targets;
  if (compiler_.compile(source, options, out) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = out.message;
    return false;
  }
  return true;
}

bool AmdR300GraphicsDevice::initialize() {
  if (ready_) return true;
  {
    GdLock guard(backend_.lock());
    if (!backend_.running()) [[unlikely]] return false;
    ib_ = backend_.allocate(uint64_t{stream_dwords_} * 4);
    upload_ = backend_.allocate(upload_bytes_);
  }
  if (ib_ == nullptr || upload_ == nullptr) [[unlikely]] {
    release();
    return false;
  }
  // The clear programs: CONST[0] into every colour target, from a full-target quad.
  static constexpr const char kClearVs[] = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n";
  static constexpr const char kClearFs[] = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\n  0: MOV OUT[0], CONST[0]\n  1: END\n";
  g::ShaderModuleDesc fs;
  fs.stage = g::ShaderStage::Fragment;
  fs.tgsi = kClearFs;
  clear_fs_ = owned(shaders_, create_shader_module(fs));
  if (chip_.has_vertex_engine()) {
    g::ShaderModuleDesc vs;
    vs.stage = g::ShaderStage::Vertex;
    vs.tgsi = kClearVs;
    clear_vs_ = owned(shaders_, create_shader_module(vs));
  } else {
    // The CPU path never runs the clear's vertex module (the quad is made in window coordinates): a module without a function stands in.
    clear_vs_ = shaders_.emplace(allocator_, g::ShaderStage::Vertex);
    if (clear_vs_ != nullptr) clear_vs_->cpu = true;
  }
  if (clear_fs_ == nullptr || clear_vs_ == nullptr) [[unlikely]] {
    release();
    return false;
  }
  for (uint32_t targets = 0; targets <= kAmdR300GdColorTargets; ++targets) {
    g::GraphicsPipelineDesc desc;
    desc.vertex_shader = clear_vs_;
    desc.fragment_shader = clear_fs_;
    desc.vertex_stride = 16;
    desc.attribute_count = chip_.has_vertex_engine() ? 1 : 0;
    desc.attributes[0] = g::VertexAttribute{0, g::VertexFormat::Float4, 0};
    desc.cull_mode = g::CullMode::None;
    desc.color_target_count = targets == 0 ? 1 : targets;
    clear_pipeline_[targets] = owned(pipelines_, create_graphics_pipeline(desc));
    if (clear_pipeline_[targets] == nullptr) [[unlikely]] {
      release();
      return false;
    }
  }
  ready_ = true;
  return true;
}

g::DeviceInfo AmdR300GraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kAmdR300GdConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.max_push_constant_bytes = kAmdR300GdConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureAddressModes;
  info.limits.vertex_attributes = kAmdR300GdAttributes;
  info.limits.varyings = kAmdR300GdVaryings;
  info.limits.texture_units = kAmdR300GdTextureUnits;
  info.limits.color_targets = kAmdR300GdColorTargets;
  info.limits.vertex_buffers = kAmdR300GdVertexBuffers;
  info.limits.stencil = true;
  info.blend_constant = true;
  return info;
}

uint32_t AmdR300GraphicsDevice::max_image_dimension() const {
  const uint32_t render = max_render_dimension(chip_), texture = max_texture_dimension(chip_);
  return render < texture ? render : texture;
}

const AmdR300GdMemory* AmdR300GraphicsDevice::memory_of(const g::IBuffer* buffer) const {
  const AmdR300GdBuffer* b = owned(buffers_, buffer);
  return b != nullptr ? b->memory : nullptr;
}
const AmdR300GdMemory* AmdR300GraphicsDevice::memory_of(const g::IImage* image) const {
  const AmdR300GdImage* i = owned(images_, image);
  return i != nullptr ? i->memory : nullptr;
}
uint32_t AmdR300GraphicsDevice::pitch_of(const g::IImage* image) const {
  const AmdR300GdImage* i = owned(images_, image);
  return i != nullptr ? i->pitch() : 0;
}

g::IBuffer* AmdR300GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (size == 0 || size > 0xFFFFFFFFull || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AmdR300GdBuffer* b = buffers_.emplace(size, usage);
  if (b == nullptr) [[unlikely]] return nullptr;
  GdLock guard(backend_.lock());
  b->memory = backend_.allocate(align_up64(size, 4096));
  if (b->memory == nullptr) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void AmdR300GraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  AmdR300GdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) [[unlikely]] return;
  GdLock guard(backend_.lock());
  backend_.release(b->memory);
  (void)buffers_.erase(b);
}

g::IImage* AmdR300GraphicsDevice::create_image(const g::ImageDesc& desc) {
  AmdR300GdImage* i = images_.emplace(desc);
  if (i == nullptr) [[unlikely]] return nullptr;
  if (!i->plan(chip_)) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  GdLock guard(backend_.lock());
  i->memory = backend_.allocate(align_up64(i->bytes(), 4096));
  if (i->memory == nullptr) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}

void AmdR300GraphicsDevice::destroy_image(g::IImage* image) {
  AmdR300GdImage* i = owned(images_, image);
  if (i == nullptr) [[unlikely]] return;
  GdLock guard(backend_.lock());
  backend_.release(i->memory);
  (void)images_.erase(i);
}

g::IShaderModule* AmdR300GraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] {
    shader_message_ = "only vertex and fragment programs (11.8, 11.10, 11.11: no other stage)";
    return nullptr;
  }
  const bool vertex = desc.stage == g::ShaderStage::Vertex;
  const bool cpu = vertex && !chip_.has_vertex_engine();
  if (cpu) {
#if defined(AMD_R300_SOFT_VERTEX)
    if (desc.vertex_function == nullptr) [[unlikely]] {
      shader_message_ = "a chip without a vertex engine runs the vertex module's function on the CPU (11.2): none was given";
      return nullptr;
    }
#else
    shader_message_ = "the CPU vertex path of the chips without a vertex engine is built for x86-64 only";
    return nullptr;
#endif
  } else if (desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "no TGSI text (the R300 device compiles TGSI)";
    return nullptr;
  }
  AmdR300GdShader* s = shaders_.emplace(allocator_, desc.stage);
  if (s == nullptr) [[unlikely]] return nullptr;
  s->cpu = cpu;
  s->vertex_function = desc.vertex_function;
  if (!cpu) {
    const uint64_t length = StringView(desc.tgsi).size();
    bool ok = s->text.resize(length + 1);
    for (uint64_t i = 0; ok && i < length; ++i) s->text[i] = desc.tgsi[i];
    if (ok) s->text[length] = '\0';
    ok = ok && compile(s->text.view().data(), vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment, 1, s->binary);
    if (!ok) [[unlikely]] {
      if (*shader_message_ == '\0') shader_message_ = "out of memory";
      (void)shaders_.erase(s);
      return nullptr;
    }
    for (const gpu::ShaderUniform& u : s->binary.uniforms.view()) {
      if (u.kind == gpu::ShaderUniform::Kind::Target) [[unlikely]] {
        shader_message_ = "a uniform kind this device does not fill";
        (void)shaders_.erase(s);
        return nullptr;
      }
    }
  }
  return s;
}

void AmdR300GraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  AmdR300GdShader* s = owned(shaders_, module);
  if (s != nullptr) (void)shaders_.erase(s);
}

namespace {

// The fragment-program temporary of the input with `semantic` and `index`, or kRsUnrouted when the program does not read it.
int32_t fragment_input(const gpu::ShaderMetadata& fs, gcn::TgsiSemantic semantic, uint32_t index) {
  for (uint32_t i = 0; i < fs.input_count; ++i) {
    const gpu::ShaderLink& in = fs.inputs[i];
    if (in.semantic == semantic && in.semantic_index == index && in.location != gpu::ShaderLink::kNoLocation) return in.location;
  }
  return kRsUnrouted;
}

}  // namespace

g::IPipeline* AmdR300GraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  const AmdR300GdShader* vs = owned(shaders_, desc.vertex_shader);
  const AmdR300GdShader* fs = owned(shaders_, desc.fragment_shader);
  if (vs == nullptr || fs == nullptr || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Features the device does not offer.
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr || desc.stream_output_count != 0 ||
      desc.tessellation_stores || desc.geometry_stores || desc.vertex_stores || desc.fragment_stores || desc.logic_op_enable ||
      desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || desc.multisample || desc.alpha_to_coverage || desc.independent_blend ||
      desc.conservative || !desc.depth_clip || desc.clip_distances != 0 || desc.cull_distances != 0 || (bits_of(desc.depth_bias.constant) << 1) != 0 || (bits_of(desc.depth_bias.slope) << 1) != 0 ||
      desc.depth_bias_modes != 0 || desc.points.enable || desc.line_mode != g::LineMode::Aliased || desc.forced_samples != 0 || desc.provoking_last ||
      desc.separate_back_stencil) [[unlikely]] {
    return nullptr;
  }
  if (desc.attribute_count > kAmdR300GdAttributes || desc.texture_count > kAmdR300GdTextureUnits || desc.color_target_count == 0 ||
      desc.color_target_count > kAmdR300GdColorTargets) [[unlikely]] {
    return nullptr;
  }
  AmdR300GdPipeline* p = pipelines_.emplace(allocator_);
  if (p == nullptr) [[unlikely]] return nullptr;
  const auto refuse = [&](const char* why) -> g::IPipeline* {
    if (why != nullptr) shader_message_ = why;
    (void)pipelines_.erase(p);
    return nullptr;
  };
  p->vs = vs;
  p->fs = fs;
  p->cpu = vs->cpu;
  p->color_targets = desc.color_target_count;
  p->texture_count = desc.texture_count;

  // The fragment program for this pipeline's targets (COLOR[0] written to each, 11.10).
  if (!compile(fs->text.view().data(), gpu::ShaderBackendStage::Fragment, desc.color_target_count, p->fs_binary)) [[unlikely]] return refuse(nullptr);
  const gpu::ShaderMetadata& fm = p->fs_binary.metadata;
  const bool built = chip_.r500_group() ? fragment_r5_program(p->fs_binary, &p->r5) : fragment_us_program(p->fs_binary, &p->us);
  if (!built) [[unlikely]] return refuse("the fragment program does not rebuild");
  p->writes_depth = fm.writes_depth;
  p->kills = fm.discards;
  p->samplers_used = fm.samplers_used;
  if (desc.texture_count < 32 && (fm.samplers_used >> desc.texture_count) != 0) [[unlikely]] return refuse("the fragment program samples a unit the pipeline has no texture for");
  for (const gpu::ShaderUniform& u : p->fs_binary.uniforms.view()) {
    if (u.kind == gpu::ShaderUniform::Kind::Target) [[unlikely]] return refuse("a uniform kind this device does not fill");
  }

  // Vertex input: Float1-Float4 attributes, dword aligned (11.3 offsets and strides in dwords).
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    const uint32_t format = static_cast<uint32_t>(a.format);
    const uint32_t stride = a.slot == 0 ? desc.vertex_stride : (a.slot < g::kMaxVertexBuffers ? desc.slot_strides[a.slot] : 0u);
    if (a.location >= kAmdR300GdAttributes || (locations >> a.location & 1u) != 0 || format > static_cast<uint32_t>(g::VertexFormat::Float4) ||
        a.per_instance || a.slot >= kAmdR300GdVertexBuffers || (a.offset & 3u) != 0 || (stride & 3u) != 0 || stride / 4 > 255) [[unlikely]] {
      return refuse("a vertex attribute the device cannot fetch (a format other than Float1-Float4, instancing, an unaligned offset or stride)");
    }
    locations |= 1u << a.location;
    GdAttribute& out = p->attributes[p->attribute_count++];
    out.location = static_cast<uint8_t>(a.location);
    out.slot = a.slot;
    out.components = static_cast<uint8_t>(format + 1);
    out.format = a.format;
    out.offset = a.offset;
    out.stride = stride;
  }

  RsRouting routing;
  if (!p->cpu) {
    const gpu::ShaderMetadata& vm = vs->binary.metadata;
    if ((vm.attributes_used & ~locations) != 0) [[unlikely]] return refuse("the vertex program reads an input no attribute feeds");
    // The elements in attribute order, each fetched by its own array (11.2, 11.3); IN[i] is input vector i.
    VertexElement elements[kAmdR300GdAttributes];
    for (uint32_t i = 0; i < p->attribute_count; ++i) {
      elements[i].type = static_cast<VertexType>(p->attributes[i].components - 1);
      elements[i].destination = p->attributes[i].location;
      default_selects(&elements[i]);
    }
    if (p->attribute_count == 0) [[unlikely]] return refuse("at least one vertex element (11.2: the VAP locks up without one)");
    if (encode_vertex_elements(chip_, ArrayView<const VertexElement>(elements, p->attribute_count), &p->streams) != VertexStatus::Ok) [[unlikely]] {
      return refuse("the vertex elements do not encode");
    }
    // The PVS program with the Direct3D clip-space bit (11.5).
    const ConstByteView code = vs->binary.code.view();
    if (code.size() == 0 || code.size() % 16 != 0 || !p->pvs.code.resize(code.size() / 4)) [[unlikely]] return refuse("the vertex program has no code");
    for (uint64_t w = 0; w < code.size() / 4; ++w) p->pvs.code[w] = load32(code, w * 4);
    p->pvs.instruction_count = vm.target[kTargetInstructions];
    p->pvs.code_cntl0 = vm.target[kTargetCodeCntl0];
    p->pvs.code_cntl1 = vm.target[kTargetCodeCntl1];
    p->pvs.vap_cntl = vm.target[kTargetVapCntl] | kD3dClipSpace;
    p->pvs.r500 = chip_.r500_group();
    if (vs->binary.uniforms.count() % 4 != 0 || vs->binary.uniforms.count() / 4 > 256) [[unlikely]] return refuse("the vertex constant image does not fit");
    // The RS block (11.9) from the vertex program's output slots: colours, then the coordinate sets in the compiler's order.
    const uint32_t color_slots = vm.target[kTargetColorSlots], sets = vm.target[kTargetTexcoordSets];
    uint32_t first_set = 1 + color_slots;
    bool point_size = false;
    for (uint32_t i = 0; i < vm.output_count; ++i) point_size |= vm.outputs[i].semantic == gcn::TgsiSemantic::PointSize;
    first_set += point_size ? 1u : 0u;
    routing.point_size = point_size;
    routing.color_count = color_slots;
    for (uint32_t c = 0; c < color_slots; ++c) {
      routing.colors[c].vap_color = c;
      routing.colors[c].format = RsColorFormat::Rgba;
      routing.colors[c].temporary = fragment_input(fm, gcn::TgsiSemantic::Color, c);
    }
    routing.texcoord_count = sets;
    for (uint32_t i = 0; i < vm.output_count; ++i) {
      const gpu::ShaderLink& out = vm.outputs[i];
      if (out.location == gpu::ShaderLink::kNoLocation || out.location < first_set || out.location - first_set >= sets) continue;
      const uint32_t set = out.location - first_set;
      if (out.semantic == gcn::TgsiSemantic::Generic) {
        routing.texcoords[set].temporary = fragment_input(fm, gcn::TgsiSemantic::Generic, out.semantic_index);
      } else if (out.semantic == gcn::TgsiSemantic::Fog) {
        routing.texcoords[set] = rs_fog_texcoord(fragment_input(fm, gcn::TgsiSemantic::Fog, out.semantic_index));
      }
    }
    // Every input the fragment program reads must come from the vertex program.
    for (uint32_t i = 0; i < fm.input_count; ++i) {
      const gpu::ShaderLink& in = fm.inputs[i];
      if (in.location == gpu::ShaderLink::kNoLocation) continue;
      bool fed = false;
      for (uint32_t c = 0; c < routing.color_count; ++c) fed |= routing.colors[c].temporary == in.location;
      for (uint32_t t = 0; t < routing.texcoord_count; ++t) fed |= routing.texcoords[t].temporary == in.location;
      if (!fed) [[unlikely]] return refuse("the fragment program reads an input the vertex program does not write (or a window position / face input)");
    }
  } else {
#if defined(AMD_R300_SOFT_VERTEX)
    // The TCL bypass slots (11.2): the window position, then varying n in texture-coordinate slot n.
    p->varyings = desc.varying_count;
    if (p->varyings > kSoftMaxVaryings) [[unlikely]] return refuse("more varyings than the eight texture-coordinate slots");
    VertexElement elements[1 + kSoftMaxVaryings];
    for (uint32_t n = 0; n <= p->varyings; ++n) {
      elements[n].type = VertexType::Float4;
      elements[n].destination = n == 0 ? bypass_slot::kPosition : bypass_slot::kTexcoord0 + (n - 1);
      default_selects(&elements[n]);
    }
    if (encode_vertex_elements(chip_, ArrayView<const VertexElement>(elements, 1 + p->varyings), &p->streams) != VertexStatus::Ok) [[unlikely]] {
      return refuse("the vertex elements do not encode");
    }
    routing.texcoord_count = p->varyings;
    for (uint32_t n = 0; n < p->varyings; ++n) routing.texcoords[n].temporary = fragment_input(fm, gcn::TgsiSemantic::Generic, n);
    for (uint32_t i = 0; i < fm.input_count; ++i) {
      const gpu::ShaderLink& in = fm.inputs[i];
      if (in.location == gpu::ShaderLink::kNoLocation) continue;
      if (in.semantic != gcn::TgsiSemantic::Generic || in.semantic_index >= p->varyings) [[unlikely]] {
        return refuse("the fragment program reads an input that is not one of the pipeline's varyings (GENERIC[n] is varying n)");
      }
    }
#else
    return refuse("the CPU vertex path is built for x86-64 only");
#endif
  }
  if (encode_rs(chip_, routing, &p->rs) != VertexStatus::Ok) [[unlikely]] return refuse("the RS routing does not encode");

  // Rasterizer (11.7): culling, the winding as seen on screen (window y runs down the image, as the screen's).
  RasterizerState raster;
  raster.cull_front = desc.cull_mode == g::CullMode::Front;
  raster.cull_back = desc.cull_mode == g::CullMode::Back;
  raster.front_clockwise = desc.front_face == g::FrontFace::Clockwise;
  raster.flatshade_first = true;   // Direct3D's leading vertex (provoking_last is not offered)
  if (encode_rasterizer(chip_, raster, &p->raster) != StateStatus::Ok) [[unlikely]] return refuse("the rasterizer state does not encode");

  // Depth and stencil (11.14): a write without a test is a test that always passes.
  p->depth_test = desc.depth_test || desc.depth_write;
  p->depth_write = desc.depth_write;
  p->dsa.depth_func = desc.depth_test ? compare_func(desc.depth_compare) : CompareFunc::Always;
  p->stencil = desc.stencil.enable;
  if (p->stencil) {
    StencilFace& f = p->dsa.front;
    f.func = compare_func(desc.stencil.compare);
    f.fail = stencil_op(desc.stencil.fail_op);
    f.zfail = stencil_op(desc.stencil.depth_fail_op);
    f.zpass = stencil_op(desc.stencil.pass_op);
    f.ref = desc.stencil.reference;
    f.value_mask = desc.stencil.compare_mask;
    f.write_mask = desc.stencil.write_mask;
    p->dsa.back = f;
  }
  // Blending: every factor but the dual-source ones (kFeature2DualSourceBlend is not offered).
  p->blend = effective_blend(desc.blend, desc.alpha_blend);
  if (p->blend.enable) {
    BlendFactor unused;
    if (!blend_factor(p->blend.src_color, &unused) || !blend_factor(p->blend.dst_color, &unused) || !blend_factor(p->blend.src_alpha, &unused) ||
        !blend_factor(p->blend.dst_alpha, &unused) || static_cast<uint32_t>(p->blend.color_op) > 4 || static_cast<uint32_t>(p->blend.alpha_op) > 4)
        [[unlikely]] {
      return refuse("a blend factor or operation the device does not offer");
    }
  }
  return p;
}

void AmdR300GraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  AmdR300GdPipeline* p = owned(pipelines_, pipeline);
  if (p == nullptr) [[unlikely]] return;
  for (AmdR300GdPipeline* c : clear_pipeline_) {
    if (c == p) [[unlikely]] return;   // the device's own
  }
  (void)pipelines_.erase(p);
}

g::ICommandBuffer* AmdR300GraphicsDevice::create_command_buffer() { return recorders_.emplace(allocator_, kAmdR300GdConstantBytes); }

void AmdR300GraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  AmdR300GdCommands* c = owned(recorders_, commands);
  if (c != nullptr) (void)recorders_.erase(c);
}

// --- the stream --------------------------------------------------------------------------------------------------------------------------

bool AmdR300GraphicsDevice::reloc(AmdR300GdMemory* memory, int32_t* index) {
  if (memory == nullptr) [[unlikely]] return fail(AmdR300GdFailure::NotRunning);
  for (uint64_t i = 0; i < relocs_.count(); ++i) {
    if (relocs_[i] == memory) {
      *index = static_cast<int32_t>(i);
      return true;
    }
  }
  if (relocs_.count() >= kAmdR300GdMaxRelocations) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  if (!relocs_.push_back(memory)) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  *index = static_cast<int32_t>(relocs_.count() - 1);
  return true;
}

void AmdR300GraphicsDevice::begin_stream() {
  stream_.clear();
  relocs_.clear();
  upload_used_ = 0;
  AmdR300CommandWriter w(stream_);
  append_invariant_state(w, chip_);
  // Vertices from the vertex engine, or (no engine) straight into the rasterizer (11.2); no byte swapping on a little-endian host.
  w.reg(vertex_reg::kVapCntlStatus, vap_cntl_status(!chip_.has_vertex_engine(), 0));
  MultisampleRegisters ms;
  if (encode_multisample(1, &ms) == StateStatus::Ok) append_multisample(w, ms);
  w.reg(state_reg::kScScreendoor, screendoor_of(0x3F));
  if (!w.ok()) [[unlikely]] stream_.clear();   // flush() refuses an empty stream; the caller sees OutOfMemory
}

bool AmdR300GraphicsDevice::flush() {
  if (stream_.count() == 0) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  {
    // The caches written back before the CPU reads the targets (11.1).
    AmdR300CommandWriter w(stream_);
    append_cache_flush(w, chip_, 1, 1);
    while (w.ok() && (stream_.count() & 15u) != 0) w.word(kFiller);
    if (!w.ok()) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  }
  if (stream_.count() > stream_dwords_) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  // 17.2 / 17.3: every buffer the relocations name, then the checker links the addresses in and checks every register and draw.
  cs_buffers_.clear();
  reloc_words_.clear();
  for (AmdR300GdMemory* m : relocs_) {
    CsBuffer b;
    b.present = true;
    b.gpu_address = m->gpu_address;
    b.size = m->bytes;
    if (!cs_buffers_.push_back(b) || !reloc_words_.resize(reloc_words_.count() + 4)) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  }
  CsCheckOptions options;
  options.keep_tiling = true;
  last_check_ = checker_.check(stream_.view(), reloc_words_.view(), cs_buffers_.view(), options);
  if (!last_check_.ok()) [[unlikely]] return fail(AmdR300GdFailure::StreamRefused);
  ByteView target;
  if (ib_ == nullptr || !ib_->cpu.try_subview(0, stream_.count() * 4, &target)) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  for (uint64_t i = 0; i < stream_.count(); ++i) store32(target, i * 4, stream_[i]);
  const uint32_t dwords = static_cast<uint32_t>(stream_.count());
  ++batches_;
  if (!backend_.execute(ib_->gpu_address, dwords)) [[unlikely]] return fail(backend_.running() ? AmdR300GdFailure::GpuFailed : AmdR300GdFailure::NotRunning);
  begin_stream();
  return true;
}

bool AmdR300GraphicsDevice::flush_if_full(Pass& p, Draw& d, bool force) {
  if (!force && stream_.count() + kAmdR300GdDrawReserve <= stream_dwords_) return true;
  if (!flush()) [[unlikely]] return false;
  d.dirty = true;
  return !p.active || emit_pass_state(p);
}

bool AmdR300GraphicsDevice::upload_room(Pass& p, Draw& d, uint64_t bytes, uint64_t* offset) {
  if (bytes > upload_bytes_) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  uint64_t at = align_up64(upload_used_, kUploadAlignment);
  if (at > upload_bytes_ - bytes) {
    // The upload area is full: what was written so far runs first, then the area is used again.
    if (!flush_if_full(p, d, true)) [[unlikely]] return false;
    at = 0;
  }
  upload_used_ = at + bytes;
  *offset = at;
  return true;
}

bool AmdR300GraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = AmdR300GdFailure::None;
  failure_line_ = 0;
  last_check_ = CsCheckResult();
  AmdR300GdCommands* recording = owned(recorders_, commands);
  if (!ready_ || recording == nullptr || !recording->end()) [[unlikely]] return fail(AmdR300GdFailure::NotRecorded);
  GdLock guard(backend_.lock());
  if (!backend_.running()) [[unlikely]] return fail(AmdR300GdFailure::NotRunning);
  ++submits_;
  begin_stream();
  const uint64_t prologue = stream_.count();
  if (prologue == 0) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  bool ok = translate(*recording);
  // Work recorded after the last flush runs now; a failed translation sends nothing more.
  if (ok && stream_.count() > prologue) ok = flush();
  stream_.clear();
  relocs_.clear();
  return ok;
}

bool AmdR300GraphicsDevice::translate(const AmdR300GdCommands& recording) {
  Draw d;
  Pass pass;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording.constants();
  for (const g::RecordedCommand c : recording.commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (pass.active) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
        if (!begin_pass(pass, c.pass)) [[unlikely]] return false;
        d.dirty = true;
        break;
      case Type::EndRenderPass:
        if (!pass.active) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
        pass.active = false;
        break;
      case Type::BindPipeline:
        d.pipeline = owned(pipelines_, c.pipeline);
        if (d.pipeline == nullptr) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
        d.dirty = true;
        break;
      case Type::BindVertexBuffer:
        if (c.unit >= kAmdR300GdVertexBuffers) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
        d.vertex[c.unit] = owned(buffers_, c.buffer);
        d.vertex_offset[c.unit] = c.offset;
        if (c.buffer != nullptr && d.vertex[c.unit] == nullptr) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
        break;
      case Type::BindIndexBuffer:
        d.index = owned(buffers_, c.buffer);
        d.index_offset = c.offset;
        d.index_type = c.index_type;
        if (c.buffer != nullptr && d.index == nullptr) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed)) [[unlikely]] return fail(AmdR300GdFailure::NotRecorded);
        d.constants = pushed;
        d.dirty = true;
        break;
      }
      case Type::BindTexture: {
        if (c.unit >= kAmdR300GdTextureUnits) [[unlikely]] return fail(AmdR300GdFailure::TextureRefused);
        // A view is taken only when it is the whole (one-level, one-layer) image.
        const g::TextureView& v = c.texture_view;
        if (c.has_view && (v.kind != g::TextureKind::Texture2D || v.base_level != 0 || v.level_count > 1 || v.first_layer != 0 || v.layer_count > 1))
            [[unlikely]] {
          return fail(AmdR300GdFailure::Unsupported);
        }
        d.texture[c.unit] = owned(images_, c.image);
        d.sampler[c.unit] = c.sampler;
        if (d.texture[c.unit] == nullptr) [[unlikely]] return fail(AmdR300GdFailure::TextureRefused);
        d.dirty = true;
        break;
      }
      case Type::SetViewport:
        d.viewport = c.viewport;
        d.has_viewport = true;
        d.dirty = true;
        break;
      case Type::SetScissor:
        d.scissor = c.scissor;
        d.has_scissor = true;
        d.dirty = true;
        break;
      case Type::SetViewportAt:
      case Type::SetScissorAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(AmdR300GdFailure::Unsupported);   // one viewport
        if (c.type == Type::SetViewportAt) {
          d.viewport = c.viewport;
          d.has_viewport = true;
        } else {
          d.scissor = c.scissor;
          d.has_scissor = true;
        }
        d.dirty = true;
        break;
      case Type::SetTopology:
        d.topology = c.topology;
        d.dirty = true;   // the guard band and the provoking vertex depend on it
        break;
      case Type::Draw:
      case Type::DrawIndexed:
        if (!pass.active) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
        if (!emit_draw(pass, d, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(AmdR300GdFailure::Unsupported);   // queries, compute, copies, resolves, storage: features this device does not offer
    }
  }
  if (pass.active) [[unlikely]] return fail(AmdR300GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool AmdR300GraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  const uint32_t count = pass.color != nullptr ? pass.color_target_count : 0;
  if (count > kAmdR300GdColorTargets || (count == 0 && pass.depth == nullptr)) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
  for (uint32_t i = 0; i <= g::kMaxColorTargets; ++i) {
    if (pass.first_layer[i] != 0 || pass.level[i] != 0) [[unlikely]] return fail(AmdR300GdFailure::BadPass);   // one level, one layer
  }
  for (uint32_t i = 0; i < count; ++i) {
    AmdR300GdImage* image = owned(images_, i == 0 ? pass.color : pass.extra_colors[i - 1]);
    if (image == nullptr || image->depth() || (image->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
    if (i == 0) {
      p.width = image->extent().width;
      p.height = image->extent().height;
    } else if (image->extent().width != p.width || image->extent().height != p.height || image->kind() != p.color[0]->kind()) [[unlikely]] {
      return fail(AmdR300GdFailure::BadPass);   // one size and one component order for every target (11.13)
    }
    for (uint32_t j = 0; j < i; ++j) {
      if (p.color[j] == image) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
    }
    p.color[i] = image;
  }
  p.color_count = count;
  if (pass.depth != nullptr) {
    p.depth = owned(images_, pass.depth);
    if (p.depth == nullptr || !p.depth->depth()) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
    if (count == 0) {
      p.width = p.depth->extent().width;
      p.height = p.depth->extent().height;
    } else if (p.depth->extent().width != p.width || p.depth->extent().height != p.height) [[unlikely]] {
      return fail(AmdR300GdFailure::BadPass);
    }
  }
  p.active = true;
  return emit_pass_state(p) && emit_clear(p, pass);
}

bool AmdR300GraphicsDevice::emit_pass_state(const Pass& p) {
  FramebufferState fb;
  fb.width = p.width;
  fb.height = p.height;
  fb.color_count = p.color_count;
  for (uint32_t i = 0; i < p.color_count; ++i) {
    int32_t r = 0;
    if (!reloc(p.color[i]->memory, &r)) [[unlikely]] return false;
    fb.color[i].buffer = BufferRef{0, r};
    fb.color[i].pitch_pixels = p.color[i]->pitch_pixels();
    fb.color[i].format = kFormatArgb8888;
    // 11.13: C0..C3 from blue, green, red, alpha (B8G8R8A8, blue in the low byte) or red, green, blue, alpha (R8G8B8A8).
    OutputFormat& out = fb.output[i];
    out.packing = 0;
    const uint8_t bgra[4] = {3, 2, 1, 0}, rgba[4] = {1, 2, 3, 0};
    for (uint32_t k = 0; k < 4; ++k) out.source[k] = p.color[i]->rgba() ? rgba[k] : bgra[k];
  }
  if (p.depth != nullptr) {
    int32_t r = 0;
    if (!reloc(p.depth->memory, &r)) [[unlikely]] return false;
    fb.has_depth = true;
    fb.depth.buffer = BufferRef{0, r};
    fb.depth.format = DepthFormat::Z24S8;
    fb.depth.pitch_pixels = p.depth->pitch_pixels();
  }
  FramebufferRegisters regs;
  if (encode_framebuffer(chip_, fb, &regs) != StateStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
  AmdR300CommandWriter w(stream_);
  append_cache_flush(w, chip_, p.width, p.height);
  append_framebuffer(w, fb, regs, StreamForm{true});
  return w.ok() || fail(AmdR300GdFailure::OutOfMemory);
}

namespace {

// The viewport of a draw as the registers take it (11.5): scale = size / 2, offset = corner + size / 2, z from the depth range; and the
// window it covers inside the target and the scissor (the guard band lets primitives pass the viewport's edges, the scissor stops
// them). False when nothing of the target is covered.
struct WindowRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
// A float's bits rounded down (`up`: up) to a signed 32-bit integer, saturating.
int64_t float_to_int(uint32_t f, bool up) {
  emulation::softfloat::Env env;
  namespace sf = emulation::softfloat;
  const uint64_t v = sf::to_integer_saturating(sf::Format::F32, f, up ? sf::Rounding::Up : sf::Rounding::Down, 32, false, 0, env);
  return static_cast<int32_t>(static_cast<uint32_t>(v));
}

[[nodiscard]] bool viewport_window(uint32_t width, uint32_t height, bool has_viewport, const g::Viewport& v, bool has_scissor,
                                   const g::Rect2D& scissor, uint32_t scale[3], uint32_t offset[3], WindowRect* window) {
  const uint32_t x = has_viewport ? bits_of(v.x) : f32::kZero, y = has_viewport ? bits_of(v.y) : f32::kZero;
  const uint32_t w = has_viewport ? bits_of(v.width) : fbits::from_unsigned(width);
  const uint32_t h = has_viewport ? bits_of(v.height) : fbits::from_unsigned(height);
  const uint32_t z0 = has_viewport ? bits_of(v.min_depth) : f32::kZero, z1 = has_viewport ? bits_of(v.max_depth) : f32::kOne;
  if (!fbits::finite(x) || !fbits::finite(y) || !fbits::finite(w) || !fbits::finite(h) || !fbits::finite(z0) || !fbits::finite(z1)) [[unlikely]] {
    return false;
  }
  const uint32_t half_w = fbits::mul(w, f32::kHalf), half_h = fbits::mul(h, f32::kHalf);
  scale[0] = half_w;
  scale[1] = half_h;
  scale[2] = fbits::sub(z1, z0);
  offset[0] = fbits::add(x, half_w);
  offset[1] = fbits::add(y, half_h);
  offset[2] = z0;
  // The viewport's pixels (a negative size flips it), inside the target and the scissor.
  const uint32_t x_end = fbits::add(x, w), y_end = fbits::add(y, h);
  const bool x_flip = fbits::less(x_end, x), y_flip = fbits::less(y_end, y);
  const int64_t vx0 = float_to_int(x_flip ? x_end : x, false), vx1 = float_to_int(x_flip ? x : x_end, true);
  const int64_t vy0 = float_to_int(y_flip ? y_end : y, false), vy1 = float_to_int(y_flip ? y : y_end, true);
  int64_t sx0 = 0, sy0 = 0, sx1 = width, sy1 = height;
  if (has_scissor) {
    sx0 = scissor.x;
    sy0 = scissor.y;
    sx1 = sx0 + int64_t{scissor.width};
    sy1 = sy0 + int64_t{scissor.height};
  }
  int64_t x0 = vx0 > sx0 ? vx0 : sx0, y0 = vy0 > sy0 ? vy0 : sy0;
  int64_t x1 = vx1 < sx1 ? vx1 : sx1, y1 = vy1 < sy1 ? vy1 : sy1;
  x0 = x0 < 0 ? 0 : x0;
  y0 = y0 < 0 ? 0 : y0;
  x1 = x1 > int64_t{width} ? int64_t{width} : x1;
  y1 = y1 > int64_t{height} ? int64_t{height} : y1;
  if (x1 <= x0 || y1 <= y0) return false;   // nothing to draw
  window->x0 = static_cast<uint32_t>(x0);
  window->y0 = static_cast<uint32_t>(y0);
  window->x1 = static_cast<uint32_t>(x1);
  window->y1 = static_cast<uint32_t>(y1);
  return true;
}

}  // namespace

bool AmdR300GraphicsDevice::emit_clear(Pass& p, const g::RenderPassBegin& pass) {
  const bool color = pass.clear_color && p.color_count != 0;
  const bool depth = pass.clear_depth && p.depth != nullptr;
  const bool stencil = pass.clear_stencil && p.depth != nullptr && p.depth->has_stencil();
  if (!color && !depth && !stencil) return true;
  AmdR300GdPipeline* pipeline = clear_pipeline_[p.color_count];
  if (pipeline == nullptr) [[unlikely]] return fail(AmdR300GdFailure::NotRunning);
  Draw d;
  d.pipeline = pipeline;
  // CONST[0] = the clear colour (red, green, blue, alpha: the output formats put them in the targets' order).
  const uint32_t rgba[4] = {bits_of(pass.clear_color_value.x), bits_of(pass.clear_color_value.y), bits_of(pass.clear_color_value.z),
                            bits_of(pass.clear_color_value.w)};
  uint8_t constants[16];
  for (uint32_t k = 0; k < 4; ++k) store32(ByteView(constants, 16), k * 4, rgba[k]);
  d.constants = ConstByteView(constants, 16);
  // Depth: always passes, written when cleared; stencil: always passes, replaced by the value.
  d.dsa.depth_test = p.depth != nullptr && (depth || stencil);
  d.dsa.depth_write = depth;
  d.dsa.depth_func = CompareFunc::Always;
  d.dsa.stencil = stencil;
  StencilFace face;
  face.func = CompareFunc::Always;
  face.fail = face.zfail = face.zpass = StencilOp::Replace;
  face.ref = pass.clear_stencil_value;
  face.value_mask = 0xFF;
  face.write_mask = 0xFF;
  d.dsa.front = d.dsa.back = face;
  d.blend = g::BlendState();
  d.blend.write_mask = color ? 0xF : 0;
  const uint32_t z = bits_of(pass.clear_depth_value);
  if (!fbits::finite(z)) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  d.scissor_rect = ScissorRect{0, 0, p.width, p.height};
  // The quad as two triangles (six vertices, four floats each).
  uint32_t corners[6][2];
  const uint32_t lo_x = 0, lo_y = 1, hi_x = 2, hi_y = 3;
  const uint32_t order[6][2] = {{lo_x, lo_y}, {hi_x, lo_y}, {hi_x, hi_y}, {lo_x, lo_y}, {hi_x, hi_y}, {lo_x, hi_y}};
  uint32_t values[4];
  if (pipeline->cpu) {
    // Window coordinates (11.5, the CPU path): the target's corners.
    values[lo_x] = f32::kZero, values[lo_y] = f32::kZero;
    values[hi_x] = fbits::from_unsigned(p.width), values[hi_y] = fbits::from_unsigned(p.height);
    d.viewport_state.window_space = true;
    d.viewport_state.clipping_disabled = true;
    d.viewport_state.guard_band = false;
  } else {
    // Clip space with the full-target viewport: z is the window depth.
    values[lo_x] = 0xBF800000u, values[lo_y] = 0xBF800000u, values[hi_x] = f32::kOne, values[hi_y] = f32::kOne;
    d.viewport_state.scale[0] = fbits::mul(fbits::from_unsigned(p.width), f32::kHalf);
    d.viewport_state.scale[1] = fbits::mul(fbits::from_unsigned(p.height), f32::kHalf);
    d.viewport_state.scale[2] = f32::kOne;
    d.viewport_state.offset[0] = d.viewport_state.scale[0];
    d.viewport_state.offset[1] = d.viewport_state.scale[1];
    d.viewport_state.offset[2] = f32::kZero;
  }
  for (uint32_t i = 0; i < 6; ++i) corners[i][0] = values[order[i][0]], corners[i][1] = values[order[i][1]];
  if (!flush_if_full(p, d, false)) [[unlikely]] return false;
  uint64_t at = 0;
  if (!upload_room(p, d, 6 * 16, &at)) [[unlikely]] return false;
  const ByteView quad = upload_->cpu.subview(at, 6 * 16);
  for (uint32_t i = 0; i < 6; ++i) {
    store32(quad, i * 16 + 0, corners[i][0]);
    store32(quad, i * 16 + 4, corners[i][1]);
    store32(quad, i * 16 + 8, z);
    store32(quad, i * 16 + 12, f32::kOne);
  }
  if (!emit_state(p, d)) [[unlikely]] return false;
  int32_t r = 0;
  if (!reloc(upload_, &r)) [[unlikely]] return false;
  AmdR300CommandWriter w(stream_);
  const VertexArray array{BufferRef{at, r}, 4, 4};
  DrawSetup setup;
  setup.primitive = Primitive::Triangles;
  setup.color_control = color_control_for(pipeline->raster, Primitive::Triangles);
  setup.max_index = 5;
  if (append_vertex_arrays(w, ArrayView<const VertexArray>(&array, 1), false) != VertexStatus::Ok ||
      append_draw_arrays(w, chip_, setup, 6) != VertexStatus::Ok || !w.ok()) [[unlikely]] {
    return fail(AmdR300GdFailure::OutOfMemory);
  }
  return true;
}

bool AmdR300GraphicsDevice::emit_constants(const AmdR300GdPipeline& pipeline, ConstByteView constants, bool vertex) {
  // The push constants as words (rows the draw did not push read 0).
  for (uint32_t& w : constant_words_) w = 0;
  const uint64_t words = (constants.size() < kAmdR300GdConstantBytes ? constants.size() : kAmdR300GdConstantBytes) / 4;
  for (uint64_t i = 0; i < words; ++i) constant_words_[i] = load32(constants, i * 4);
  const auto value_of = [&](const gpu::ShaderUniform& u) -> uint32_t {
    if (u.kind != gpu::ShaderUniform::Kind::Constant) return u.bits;
    const uint32_t at = uint32_t{u.index} * 4 + (u.component & 3u);
    return u.index < kAmdR300GdConstantRows ? constant_words_[at] : 0u;
  };
  List<uint32_t> values(allocator_);
  AmdR300CommandWriter w(stream_);
  if (vertex) {
    if (pipeline.cpu) return true;
    const ArrayView<const gpu::ShaderUniform> vu = pipeline.vs->binary.uniforms.view();
    if (vu.size() != 0) {
      if (!values.resize(vu.size())) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
      for (uint64_t i = 0; i < vu.size(); ++i) values[i] = value_of(vu[i]);
      if (append_pvs_constants(w, chip_, 0, values.view()) != PvsStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    }
    return w.ok() || fail(AmdR300GdFailure::OutOfMemory);
  }
  const ArrayView<const gpu::ShaderUniform> fu = pipeline.fs_binary.uniforms.view();
  if (fu.size() != 0) {
    if (fu.size() % 4 != 0 || !values.resize(fu.size())) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    for (uint64_t i = 0; i < fu.size(); ++i) values[i] = value_of(fu[i]);
    const FragmentStatus s = chip_.r500_group() ? append_r5_constants(w, 0, values.view()) : append_us_constants(w, 0, values.view());
    if (s != FragmentStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  }
  return w.ok() || fail(AmdR300GdFailure::OutOfMemory);
}

bool AmdR300GraphicsDevice::emit_textures(const AmdR300GdPipeline& pipeline, const Pass& p, Draw& d) {
  const uint32_t used = pipeline.samplers_used & 0xFFFFu;
  AmdR300CommandWriter w(stream_);
  for (uint32_t unit = 0; unit < kAmdR300GdTextureUnits; ++unit) {
    if ((used >> unit & 1u) == 0) continue;
    AmdR300GdImage* image = d.texture[unit];
    if (image == nullptr || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(AmdR300GdFailure::TextureRefused);
    for (uint32_t t = 0; t < p.color_count; ++t) {
      if (p.color[t] == image) [[unlikely]] return fail(AmdR300GdFailure::TextureRefused);   // a target sampled in its own pass
    }
    const g::SamplerDesc& s = d.sampler[unit];
    // What this device's sampler takes (kFeature2SamplerState and the rest are not offered).
    if (s.max_anisotropy > 1 || s.compare != g::CompareOp::Never || s.stencil || s.custom_border || s.unnormalized ||
        s.reduction != g::SamplerReduction::Weighted) [[unlikely]] {
      return fail(AmdR300GdFailure::TextureRefused);
    }
    SamplerState sampler;
    if (!wrap_of(s.address_u, &sampler.wrap_s) || !wrap_of(s.address_v, &sampler.wrap_t)) [[unlikely]] return fail(AmdR300GdFailure::TextureRefused);
    sampler.wrap_r = TexWrap::ClampToEdge;
    sampler.min = s.filter == g::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    sampler.mag = g::magnification_filter(s) == g::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    sampler.mip = MipFilter::None;   // one level: the mip filter has nothing to choose from
    sampler.border_argb = border_argb(s.border);
    TextureDesc desc;
    desc.width = image->extent().width;
    desc.height = image->extent().height;
    if (!api_texture_view(chip_, image->rgba() ? ApiFormat::R8G8B8A8 : ApiFormat::B8G8R8A8, &desc.view)) [[unlikely]] {
      return fail(AmdR300GdFailure::TextureRefused);
    }
    TextureRegisters regs;
    if (encode_texture(chip_, unit, desc, image->texture_layout(), sampler, 0, &regs) != TextureStatus::Ok) [[unlikely]] {
      return fail(AmdR300GdFailure::TextureRefused);
    }
    int32_t r = 0;
    if (!reloc(image->memory, &r)) [[unlikely]] return false;
    // append_texture's order, with TX_OFFSET relocated (17.2; its low bits are the endian and tiling fields).
    const uint32_t step = unit * 4;
    w.reg(tex_reg::kFilter0 + step, regs.filter0);
    w.reg(tex_reg::kFilter1 + step, regs.filter1);
    w.reg(tex_reg::kFormat0 + step, regs.format0);
    w.reg(tex_reg::kFormat1 + step, regs.format1);
    w.reg(tex_reg::kFormat2 + step, regs.format2);
    w.reg_address(tex_reg::kOffset + step, BufferRef{0, r}, regs.offset & 0x1Fu);
    w.reg(tex_reg::kChromaKey + step, regs.chroma_key);
    w.reg(tex_reg::kBorderColor + step, regs.border_color);
    if (regs.has_us_format0) w.reg(tex_reg::kUsFormat0 + step, regs.us_format0);
  }
  // The cache invalidated whenever a binding or the contents may have changed (an earlier pass may have drawn into a texture).
  append_texture_enable(w, used);
  return w.ok() || fail(AmdR300GdFailure::OutOfMemory);
}

bool AmdR300GraphicsDevice::emit_state(const Pass& p, Draw& d) {
  const AmdR300GdPipeline& pipeline = *d.pipeline;
  const bool has_depth = p.depth != nullptr;
  AmdR300CommandWriter w(stream_);
  // ZTOP (11.14), depth / stencil / alpha.
  DepthStencilAlphaState dsa = d.dsa;
  dsa.depth_test = dsa.depth_test && has_depth;
  dsa.depth_write = dsa.depth_write && has_depth;
  dsa.stencil = dsa.stencil && has_depth && p.depth->has_stencil();
  ZTopInputs ztop;
  ztop.shader_writes_depth = pipeline.writes_depth;
  ztop.depth_or_stencil_writes = dsa.depth_write || dsa.stencil;
  ztop.alpha_test_or_kill = pipeline.kills;
  append_ztop(w, ztop_allowed(ztop));
  DepthStencilAlphaRegisters dsa_regs;
  if (encode_depth_stencil_alpha(chip_, dsa, &dsa_regs) != StateStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  append_depth_stencil_alpha(w, dsa_regs);
  // Blending and the write mask in each target's component order (11.13, 11.14).
  BlendState blend;
  const g::BlendState& b = d.blend;
  const ImageKind kind = p.color_count != 0 ? p.color[0]->kind() : ImageKind::Bgra;
  blend.enable = b.enable;
  if (b.enable) {
    if (!blend_factor(b.src_color, &blend.color.src) || !blend_factor(b.dst_color, &blend.color.dst) || !blend_factor(b.src_alpha, &blend.alpha.src) ||
        !blend_factor(b.dst_alpha, &blend.alpha.dst)) [[unlikely]] {
      return fail(AmdR300GdFailure::StateRefused);
    }
    blend.color.op = blend_op(b.color_op);
    blend.alpha.op = blend_op(b.alpha_op);
  }
  for (uint32_t t = 0; t < 4; ++t) blend.color_mask[t] = t < p.color_count ? framebuffer_mask(b.write_mask, kind) : 0u;
  // The constant colour is applied to the stored components: red and blue change places for R8G8B8A8 targets (as the write mask does).
  const bool rgba = kind == ImageKind::Rgba;
  blend.constant[0] = bits_of(rgba ? b.constant[2] : b.constant[0]);
  blend.constant[1] = bits_of(b.constant[1]);
  blend.constant[2] = bits_of(rgba ? b.constant[0] : b.constant[2]);
  blend.constant[3] = bits_of(b.constant[3]);
  for (uint32_t& c : blend.constant) c = fbits::clamp01(c);
  BlendRegisters blend_regs;
  if (encode_blend(chip_, blend, &blend_regs) != StateStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  append_blend(w, blend_regs);
  // Scissor and viewport (11.5, 11.6).
  if (append_scissor(w, chip_, d.scissor_rect) != StateStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  ViewportRegisters vp;
  if (encode_viewport(chip_, d.viewport_state, &vp) != StateStatus::Ok) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  append_viewport(w, vp);
  // Vertex elements, the vertex program (11.2, 11.8).
  append_vertex_elements(w, pipeline.streams);
  if (!pipeline.cpu) append_pvs_program(w, chip_, pipeline.pvs);
  if (!w.ok()) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  if (!emit_constants(pipeline, d.constants, true)) [[unlikely]] return false;
  // RS block, rasterizer, fragment program (11.9, 11.7, 11.10 / 11.11).
  AmdR300CommandWriter w2(stream_);
  append_rs(w2, pipeline.rs);
  append_rasterizer(w2, pipeline.raster);
  if (chip_.r500_group()) {
    append_r5_program(w2, pipeline.r5);
  } else {
    append_us_program(w2, pipeline.us);
  }
  if (!w2.ok()) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  // The fragment constants follow the program (11.10: the constants are written after the code).
  if (!emit_constants(pipeline, d.constants, false)) [[unlikely]] return false;
  if (!emit_textures(pipeline, p, d)) [[unlikely]] return false;
  d.dirty = false;
  return true;
}

bool AmdR300GraphicsDevice::emit_draw(Pass& p, Draw& d, const g::RecordedCommand& c, bool indexed) {
  if (d.pipeline == nullptr) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
  const AmdR300GdPipeline& pipeline = *d.pipeline;
  if (pipeline.color_targets > p.color_count && p.color_count != 0) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
  if (c.instance_count == 0 || c.count == 0) return true;   // nothing to draw
  if (c.instance_count != 1 || c.first_instance != 0) [[unlikely]] return fail(AmdR300GdFailure::Unsupported);   // no instancing
  Primitive primitive = Primitive::Triangles;
  uint32_t per = 3;
  if (!primitive_of(d.topology, &primitive, &per)) [[unlikely]] return fail(AmdR300GdFailure::Unsupported);
  if (d.dirty) {
    // The draw's state as emit_state takes it.
    WindowRect window;
    uint32_t scale[3], offset[3];
    d.empty_window = !viewport_window(p.width, p.height, d.has_viewport, d.viewport, d.has_scissor, d.scissor, scale, offset, &window);
    if (d.empty_window) return true;   // the viewport or scissor covers nothing: the draw has no pixels
    d.scissor_rect = ScissorRect{window.x0, window.y0, window.x1, window.y1};
    d.viewport_state = ViewportState();
    if (pipeline.cpu) {
#if defined(AMD_R300_SOFT_VERTEX)
      d.viewport_state.window_space = true;
      d.viewport_state.clipping_disabled = true;
      d.viewport_state.guard_band = false;
      for (uint32_t k = 0; k < 3; ++k) {
        d.soft_viewport.scale[k] = __builtin_bit_cast(float, scale[k]);
        d.soft_viewport.offset[k] = __builtin_bit_cast(float, offset[k]);
      }
#endif
    } else {
      for (uint32_t k = 0; k < 3; ++k) d.viewport_state.scale[k] = scale[k], d.viewport_state.offset[k] = offset[k];
      d.viewport_state.largest_point_or_line = per == 3 ? f32::kZero : f32::kOne;
    }
    d.dsa = pipeline.dsa;
    d.dsa.depth_test = pipeline.depth_test;
    d.dsa.depth_write = pipeline.depth_write;
    d.dsa.stencil = pipeline.stencil;
    d.blend = pipeline.blend;
  } else if (d.empty_window) {
    return true;
  }
  return pipeline.cpu ? emit_vertices_cpu(p, d, c, indexed) : emit_vertices_gpu(p, d, c, indexed);
}

namespace {

// The vertices of one packet: a multiple of the primitive's size, even (so that 16-bit indices that start on a dword keep doing so
// from packet to packet), at most VF_CNTL's 65535 (11.4).
uint32_t packet_vertices(uint32_t per) {
  uint32_t n = kAmdR300GdMaxDrawCount / per * per;
  if ((n & 1u) != 0) n -= per;
  return n;
}

// Index `i` of an index buffer's contents from `byte_offset` (bounds checked by the caller).
uint32_t index_at(ConstByteView bytes, uint64_t byte_offset, bool index32, uint64_t i) {
  if (index32) return load32(bytes, byte_offset + i * 4);
  const uint64_t at = byte_offset + i * 2;
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8;
}

}  // namespace

bool AmdR300GraphicsDevice::emit_vertices_gpu(Pass& p, Draw& d, const g::RecordedCommand& c, bool indexed) {
  const AmdR300GdPipeline& pipeline = *d.pipeline;
  Primitive primitive = Primitive::Triangles;
  uint32_t per = 3;
  if (!primitive_of(d.topology, &primitive, &per)) [[unlikely]] return fail(AmdR300GdFailure::Unsupported);
  const uint32_t total = c.count / per * per;
  if (total == 0) return true;
  const bool index32 = d.index_type == g::IndexType::Uint32;
  const uint32_t index_bytes = index32 ? 4u : 2u;
  ConstByteView indices;
  if (indexed) {
    if (d.index == nullptr || (d.index->usage() & g::kBufferIndex) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
    const uint64_t size = d.index->size();
    if ((d.index_offset & (index_bytes - 1)) != 0 || d.index_offset > size) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    const uint64_t room = (size - d.index_offset) / index_bytes;
    if (c.first > room || total > room - c.first) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    indices = d.index->contents();
  }
  // Where element 0 of each array is: the draw's first vertex (or the indexed draw's vertex offset) folded into the offsets (11.3).
  // An indexed draw whose offset would point before a buffer's start is drawn from rebased copies of its indices instead.
  int64_t shift = indexed ? int64_t{c.vertex_offset} : int64_t{c.first};
  uint32_t rebase = 0;
  const uint64_t index_start = indexed ? d.index_offset + uint64_t{c.first} * index_bytes : 0;
  struct Source {
    AmdR300GdBuffer* buffer;
    uint64_t base;
    uint32_t bytes, stride;
  };
  Source sources[kAmdR300GdAttributes];
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const GdAttribute& a = pipeline.attributes[i];
    AmdR300GdBuffer* b = d.vertex[a.slot];
    if (b == nullptr || (b->usage() & g::kBufferVertex) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
    if ((d.vertex_offset[a.slot] & 3u) != 0 || d.vertex_offset[a.slot] > b->size()) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    sources[i] = Source{b, d.vertex_offset[a.slot] + a.offset, a.components * 4u, a.stride};
  }
  bool negative = false;
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) negative |= int64_t(sources[i].base) + shift * int64_t{sources[i].stride} < 0;
  if (negative) {
    if (!indexed) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    uint32_t lowest = 0xFFFFFFFFu;
    for (uint64_t i = 0; i < total; ++i) {
      const uint32_t v = index_at(indices, index_start, index32, i);
      lowest = v < lowest ? v : lowest;
    }
    rebase = lowest;
    shift += int64_t{lowest};
    for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
      if (int64_t(sources[i].base) + shift * int64_t{sources[i].stride} < 0) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    }
  }
  // The highest index every array holds (non-indexed draws: the vertices of the draw must all be inside).
  uint64_t max_index = 0xFFFFFF;
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const Source& s = sources[i];
    const uint64_t start = static_cast<uint64_t>(int64_t(s.base) + shift * int64_t{s.stride});
    if (start > s.buffer->size() || s.bytes > s.buffer->size() - start) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    const uint64_t fits = s.stride == 0 ? 0xFFFFFFull : (s.buffer->size() - start - s.bytes) / s.stride;
    max_index = fits < max_index ? fits : max_index;
  }
  if (!indexed && uint64_t{total} - 1 > max_index) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
  // 16-bit indices from an odd position (lines, points; a triangle list sends its first triangle inline) and rebased indices go
  // through copies in the upload area (11.4).
  const bool copy = indexed && (rebase != 0 || (!index32 && (index_start & 2u) != 0 && primitive != Primitive::Triangles));
  DrawSetup setup;
  setup.primitive = primitive;
  setup.color_control = color_control_for(pipeline.raster, primitive);
  const uint32_t chunk_limit = packet_vertices(per);
  for (uint32_t done = 0; done < total;) {
    const uint32_t count = total - done < chunk_limit ? total - done : chunk_limit;
    if (!flush_if_full(p, d, false)) [[unlikely]] return false;
    uint64_t copy_at = 0;
    if (copy) {
      if (!upload_room(p, d, uint64_t{count} * index_bytes, &copy_at)) [[unlikely]] return false;
      const ByteView target = upload_->cpu.subview(copy_at, uint64_t{count} * index_bytes);
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = index_at(indices, index_start, index32, uint64_t{done} + i) - rebase;
        if (index32) {
          store32(target, uint64_t{i} * 4, v);
        } else {
          target[uint64_t{i} * 2] = static_cast<uint8_t>(v);
          target[uint64_t{i} * 2 + 1] = static_cast<uint8_t>(v >> 8);
        }
      }
    }
    if (d.dirty && !emit_state(p, d)) [[unlikely]] return false;
    VertexArray arrays[kAmdR300GdAttributes];
    const int64_t first = indexed ? shift : shift + int64_t{done};
    for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
      const Source& s = sources[i];
      int32_t r = 0;
      if (!reloc(s.buffer->memory, &r)) [[unlikely]] return false;
      const uint64_t start = static_cast<uint64_t>(int64_t(s.base) + first * int64_t{s.stride});
      arrays[i] = VertexArray{BufferRef{start, r}, s.bytes / 4, s.stride / 4};
    }
    AmdR300CommandWriter w(stream_);
    if (append_vertex_arrays(w, ArrayView<const VertexArray>(arrays, pipeline.attribute_count), indexed) != VertexStatus::Ok) [[unlikely]] {
      return fail(AmdR300GdFailure::StateRefused);
    }
    VertexStatus status = VertexStatus::Ok;
    if (!indexed) {
      setup.max_index = count - 1;
      status = append_draw_arrays(w, chip_, setup, count);
    } else {
      setup.max_index = static_cast<uint32_t>(max_index);
      IndexBuffer ib;
      int32_t r = 0;
      if (!reloc(copy ? upload_ : d.index->memory, &r)) [[unlikely]] return false;
      ib.buffer = BufferRef{0, r};
      ib.byte_offset = copy ? copy_at : index_start + uint64_t{done} * index_bytes;
      ib.index32 = index32;
      uint16_t first_three[3] = {};
      ArrayView<const uint16_t> lead;
      if (!index32 && (ib.byte_offset & 2u) != 0) {
        // A triangle list from an odd 16-bit position: its first triangle goes inline (11.4).
        for (uint32_t k = 0; k < 3; ++k) first_three[k] = static_cast<uint16_t>(index_at(indices, ib.byte_offset, false, k));
        lead = ArrayView<const uint16_t>(first_three, 3);
      }
      status = append_draw_indexed(w, chip_, setup, ib, count, lead);
    }
    if (status != VertexStatus::Ok || !w.ok()) [[unlikely]] return fail(status == VertexStatus::NoMemory ? AmdR300GdFailure::OutOfMemory : AmdR300GdFailure::StateRefused);
    done += count;
  }
  return true;
}

#if defined(AMD_R300_SOFT_VERTEX)
namespace {

// The window vertices of one CPU-transformed batch in the upload area.
struct SoftBatch {
  uint64_t at = 0;          // where its first vertex is
  uint32_t capacity = 0;    // vertices
  uint32_t used = 0;
};

}  // namespace
#endif

bool AmdR300GraphicsDevice::emit_vertices_cpu(Pass& p, Draw& d, const g::RecordedCommand& c, bool indexed) {
#if defined(AMD_R300_SOFT_VERTEX)
  const AmdR300GdPipeline& pipeline = *d.pipeline;
  const g::VertexShaderFn shade = pipeline.vs->vertex_function;
  Primitive primitive = Primitive::Triangles;
  uint32_t per = 3;
  if (shade == nullptr || !primitive_of(d.topology, &primitive, &per)) [[unlikely]] return fail(AmdR300GdFailure::Unsupported);
  const uint32_t total = c.count / per * per;
  if (total == 0) return true;
  const bool index32 = d.index_type == g::IndexType::Uint32;
  const uint32_t index_bytes = index32 ? 4u : 2u;
  ConstByteView indices;
  uint64_t index_start = 0;
  if (indexed) {
    if (d.index == nullptr || (d.index->usage() & g::kBufferIndex) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
    const uint64_t size = d.index->size();
    if ((d.index_offset & (index_bytes - 1)) != 0 || d.index_offset > size) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    const uint64_t room = (size - d.index_offset) / index_bytes;
    if (c.first > room || total > room - c.first) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    indices = d.index->contents();
    index_start = d.index_offset + uint64_t{c.first} * index_bytes;
  }
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const AmdR300GdBuffer* b = d.vertex[pipeline.attributes[i].slot];
    if (b == nullptr || (b->usage() & g::kBufferVertex) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadDraw);
  }
  // The constants as the vertex function reads them: what was pushed, zero beyond.
  uint8_t constants[kAmdR300GdConstantBytes] = {};
  const uint64_t pushed = d.constants.size() < kAmdR300GdConstantBytes ? d.constants.size() : kAmdR300GdConstantBytes;
  for (uint64_t i = 0; i < pushed; ++i) constants[i] = d.constants[i];
  const uint32_t varyings = pipeline.varyings;
  const uint32_t vertex_dwords = soft_window_dwords(varyings);
  const uint32_t vertex_bytes = vertex_dwords * 4;
  // A batch: whole primitives, at most a packet, at most half the upload area; a clipped triangle makes up to 7 (21 vertices).
  uint32_t capacity = packet_vertices(3) < static_cast<uint32_t>(upload_bytes_ / 2 / vertex_bytes) ? packet_vertices(3)
                                                                                                    : static_cast<uint32_t>(upload_bytes_ / 2 / vertex_bytes);
  capacity -= capacity % 6;
  if (capacity < 3 * (kSoftMaxClipped - 2)) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  SoftBatch batch;
  DrawSetup setup;
  setup.primitive = primitive;
  setup.color_control = color_control_for(pipeline.raster, primitive);
  const auto start_batch = [&]() -> bool {
    if (!flush_if_full(p, d, false)) [[unlikely]] return false;
    batch.used = 0;
    batch.capacity = capacity;
    return upload_room(p, d, uint64_t{capacity} * vertex_bytes, &batch.at);
  };
  const auto draw_batch = [&]() -> bool {
    if (batch.used == 0) return true;
    if (d.dirty && !emit_state(p, d)) [[unlikely]] return false;
    int32_t r = 0;
    if (!reloc(upload_, &r)) [[unlikely]] return false;
    VertexArray arrays[1 + kSoftMaxVaryings];
    for (uint32_t k = 0; k <= varyings; ++k) arrays[k] = VertexArray{BufferRef{batch.at + 16ull * k, r}, 4, vertex_dwords};
    AmdR300CommandWriter w(stream_);
    setup.max_index = batch.used - 1;
    if (append_vertex_arrays(w, ArrayView<const VertexArray>(arrays, 1 + varyings), false) != VertexStatus::Ok ||
        append_draw_arrays(w, chip_, setup, batch.used) != VertexStatus::Ok || !w.ok()) [[unlikely]] {
      return fail(AmdR300GdFailure::OutOfMemory);
    }
    batch.used = 0;
    return true;
  };
  const auto put = [&](const SoftVertex& v) -> bool {
    uint32_t words[4 + 4 * kSoftMaxVaryings];
    if (!soft_window_vertex(v, d.soft_viewport, varyings, ArrayView<uint32_t>(words, vertex_dwords))) [[unlikely]] {
      return fail(AmdR300GdFailure::StateRefused);
    }
    const ByteView target = upload_->cpu.subview(batch.at + uint64_t{batch.used} * vertex_bytes, vertex_bytes);
    for (uint32_t k = 0; k < vertex_dwords; ++k) store32(target, uint64_t{k} * 4, words[k]);
    ++batch.used;
    return true;
  };
  // One vertex through the vertex function (attributes outside their buffer refuse the draw, as the GPU path's checker does).
  const auto shade_vertex = [&](uint32_t n, SoftVertex* out) -> bool {
    int64_t vertex = indexed ? int64_t{index_at(indices, index_start, index32, n)} + c.vertex_offset : int64_t{c.first} + n;
    if (vertex < 0) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
    g::Vec4 attributes[g::kMaxVertexAttributes];
    for (g::Vec4& a : attributes) a = g::Vec4{0, 0, 0, 1};
    for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
      const GdAttribute& a = pipeline.attributes[i];
      const AmdR300GdBuffer* b = d.vertex[a.slot];
      const uint64_t at = d.vertex_offset[a.slot] + a.offset + static_cast<uint64_t>(vertex) * a.stride;
      if (at > b->size() || uint64_t{a.components} * 4 > b->size() - at) [[unlikely]] return fail(AmdR300GdFailure::StateRefused);
      attributes[a.location] = g::read_vertex_attribute(b->contents(), at, a.format);
    }
    g::ShaderIo io{};
    shade(attributes, constants, &io);
    out->clip[0] = io.position.x, out->clip[1] = io.position.y, out->clip[2] = io.position.z, out->clip[3] = io.position.w;
    for (uint32_t k = 0; k < varyings; ++k) {
      out->varying[k][0] = io.varying[k].x, out->varying[k][1] = io.varying[k].y;
      out->varying[k][2] = io.varying[k].z, out->varying[k][3] = io.varying[k].w;
    }
    return true;
  };
  if (!start_batch()) [[unlikely]] return false;
  SoftVertex in[3], clipped[kSoftMaxClipped];
  for (uint32_t n = 0; n < total; n += per) {
    for (uint32_t k = 0; k < per; ++k) {
      if (!shade_vertex(n + k, &in[k])) [[unlikely]] return false;
    }
    if (batch.used + 3 * (kSoftMaxClipped - 2) > batch.capacity) {
      if (!draw_batch() || !start_batch()) [[unlikely]] return false;
    }
    if (per == 3) {
      const uint32_t corners = soft_clip_triangle(ArrayView<const SoftVertex>(in, 3), varyings, ArrayView<SoftVertex>(clipped, kSoftMaxClipped));
      for (uint32_t k = 1; k + 1 < corners; ++k) {
        if (!put(clipped[0]) || !put(clipped[k]) || !put(clipped[k + 1])) [[unlikely]] return false;
      }
    } else if (per == 2) {
      if (soft_clip_line(ArrayView<const SoftVertex>(in, 2), varyings, ArrayView<SoftVertex>(clipped, 2))) {
        if (!put(clipped[0]) || !put(clipped[1])) [[unlikely]] return false;
      }
    } else if (soft_inside(in[0])) {
      if (!put(in[0])) [[unlikely]] return false;
    }
  }
  return draw_batch();
#else
  (void)p;
  (void)d;
  (void)c;
  (void)indexed;
  return fail(AmdR300GdFailure::Unsupported);   // (create_shader_module refuses CPU vertex modules outside x86-64)
#endif
}

bool AmdR300GraphicsDevice::present(g::IImage* image) {
  failure_ = AmdR300GdFailure::None;
  failure_line_ = 0;
  AmdR300GdImage* i = owned(images_, image);
  if (i == nullptr || i->depth() || (i->usage() & g::kImagePresent) == 0) [[unlikely]] return fail(AmdR300GdFailure::BadPass);
  GdLock guard(backend_.lock());
  IGraphicsProcessingUnit* display = backend_.display();
  if (display == nullptr || !backend_.running()) [[unlikely]] return fail(AmdR300GdFailure::NotRunning);
  const uint32_t width = i->extent().width, height = i->extent().height;
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{width} * height)) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  if (!i->read_pixels(pixels.view())) [[unlikely]] return fail(AmdR300GdFailure::OutOfMemory);
  const uint32_t w = width < display->width() ? width : display->width();
  const uint32_t h = height < display->height() ? height : display->height();
  if (w != 0 && h != 0) display->blit(0, 0, w, h, pixels.view().data(), width);
  return true;
}

}  // namespace hardware::amd_r300

#endif  // AMD_R300_GRAPHICS_DEVICE
