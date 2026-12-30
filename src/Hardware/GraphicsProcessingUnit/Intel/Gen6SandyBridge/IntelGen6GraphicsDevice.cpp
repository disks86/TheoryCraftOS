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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GraphicsDevice.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace hardware::intel_gen6 {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace st = intel_eu::shader_target;

namespace {

constexpr uint32_t kBpp = 4;   // B8G8R8A8, R8G8B8A8 and D32_FLOAT
constexpr uint32_t kStagingDwords = 4096;   // one unit (a draw is below 700 dwords)

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

// 0xAARRGGBB as R8G8B8A8 bytes (the word 0xAABBGGRR) and back.
constexpr uint32_t swap_red_blue(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

// graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always) as 3D_Compare_Function (Always 0, Never 1,
// Less 2, ...): one more, modulo 8.
constexpr uint8_t compare_function(graphics::CompareOp op) { return static_cast<uint8_t>((static_cast<uint32_t>(op) + 1u) & 7u); }

namespace bf = state::x3d_color_buffer_blend_factor;
// graphics::BlendFactor (Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha, InvDstAlpha,
// SrcAlphaSaturate, ConstColor, InvConstColor, ConstAlpha, InvConstAlpha) as 3D_Color_Buffer_Blend_Factor.
constexpr uint8_t kBlendFactors[15] = {bf::kZero,     bf::kOne,         bf::kSrcColor,         bf::kInvSrcColor,  bf::kSrcAlpha,
                                       bf::kInvSrcAlpha, bf::kDstColor, bf::kInvDstColor,      bf::kDstAlpha,     bf::kInvDstAlpha,
                                       bf::kSrcAlphaSaturate, bf::kConstColor, bf::kInvConstColor, bf::kConstAlpha, bf::kInvConstAlpha};
uint8_t blend_factor(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 15 ? kBlendFactors[i] : static_cast<uint8_t>(bf::kZero);
}
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) is numbered as 3D_Color_Buffer_Blend_Function.
uint8_t blend_function(graphics::BlendOp op) { return static_cast<uint32_t>(op) <= 4 ? static_cast<uint8_t>(op) : 0u; }

namespace tcm = state::texture_coordinate_mode;
uint8_t wrap_mode(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return tcm::kWrap;
    case graphics::AddressMode::ClampToEdge: return tcm::kClamp;
    case graphics::AddressMode::MirrorRepeat: return tcm::kMirror;
    case graphics::AddressMode::ClampToBorder: return tcm::kClampBorder;
    case graphics::AddressMode::MirrorOnce: return tcm::kMirrorOnce;
  }
  return tcm::kWrap;
}

// The surface format a graphics::VertexFormat is fetched as (11.6), 0xFFFF for one the fetcher cannot convert by itself: the 3-component
// 8- and 16-bit integer formats and the packed formats other than 10-10-10-2 unorm/uint and BGRA need a fix-up in the vertex kernel,
// which the EU back end does not emit.
constexpr uint16_t kNoFormat = 0xFFFF;
namespace f = format;
constexpr uint16_t kVertexFormats[graphics::kVertexFormatCount] = {
    f::kR32Float, f::kR32g32Float, f::kR32g32b32Float, f::kR32g32b32a32Float,
    f::kR8Unorm, f::kR8g8Unorm, f::kR8g8b8Unorm, f::kR8g8b8a8Unorm,
    f::kR8Snorm, f::kR8g8Snorm, f::kR8g8b8Snorm, f::kR8g8b8a8Snorm,
    f::kR8Uint, f::kR8g8Uint, kNoFormat, f::kR8g8b8a8Uint,
    f::kR8Sint, f::kR8g8Sint, kNoFormat, f::kR8g8b8a8Sint,
    f::kR16Unorm, f::kR16g16Unorm, f::kR16g16b16Unorm, f::kR16g16b16a16Unorm,
    f::kR16Snorm, f::kR16g16Snorm, f::kR16g16b16Snorm, f::kR16g16b16a16Snorm,
    f::kR16Uint, f::kR16g16Uint, kNoFormat, f::kR16g16b16a16Uint,
    f::kR16Sint, f::kR16g16Sint, kNoFormat, f::kR16g16b16a16Sint,
    f::kR16Float, f::kR16g16Float, f::kR16g16b16Float, f::kR16g16b16a16Float,
    f::kR32Uint, f::kR32g32Uint, f::kR32g32b32Uint, f::kR32g32b32a32Uint,
    f::kR32Sint, f::kR32g32Sint, f::kR32g32b32Sint, f::kR32g32b32a32Sint,
    f::kB8g8r8a8Unorm, f::kR10g10b10a2Unorm, f::kR10g10b10a2Uint, f::kR11g11b10Float, kNoFormat,
};

// The element of `hive` that `object` is, or null: found by comparing interface addresses, so a foreign pointer is never cast.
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

const char* kClearFragment = "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
// present() on the render ring: texture 0 sampled at the interpolated coordinate (the pixel centre's texel with a nearest sampler).
const char* kCopyFragment =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";

// A kernel's code copied into GPU memory with the instruction prefetch padding past its end (ExecutionUnitIsa.md section 16).
MemStatus place_kernel(IIntelGen6RenderEngine& engine, const gpu::ShaderBinary& binary, Gen6GpuBuffer* out) {
  const uint64_t bytes = binary.code.size() + binary.metadata.target[st::kPrefetchPadding];
  const MemStatus status = engine.allocate(bytes, out);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (!out->view().first(binary.code.size()).copy_from(binary.code.view())) [[unlikely]] {
    engine.release(out);
    return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded", "bad pass",    "bad draw", "state refused", "texture refused",
                                           "out of memory", "batch failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources ---------------------------------------------------------------------------------------------------------------------------

class IntelGen6GdBuffer final : public graphics::IBuffer {
 public:
  IntelGen6GdBuffer(IIntelGen6RenderEngine& engine, uint64_t size) : engine_(engine), size_(size) {}
  ~IntelGen6GdBuffer() { engine_.release(&memory_); }
  [[nodiscard]] bool init() { return engine_.allocate(size_, &memory_) == MemStatus::Ok; }
  uint64_t size() const override { return size_; }
  // The memory the GPU reads (9.4: coherent through the LLC; submit() waits for every batch, so none is running).
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override {}
  uint64_t address() const { return memory_.gpu; }

 private:
  IIntelGen6RenderEngine& engine_;
  uint64_t size_;
  Gen6GpuBuffer memory_;
};

class IntelGen6GdImage final : public graphics::IImage {
 public:
  IntelGen6GdImage(IIntelGen6RenderEngine& engine, const graphics::ImageDesc& desc) : engine_(engine), desc_(desc) {}
  ~IntelGen6GdImage() {
    engine_.release(&memory_);
    engine_.release(&hiz_);
  }

  // Lays the image out (9.8) and allocates it. False for a format, size or use the device does not take, or without memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples || desc_.stencil) [[unlikely]]
      return false;
    constexpr uint32_t kTaken = graphics::kImageColorAttachment | graphics::kImageDepthAttachment | graphics::kImagePresent | graphics::kImageSampled;
    const uint32_t usage = desc_.usage;
    if (usage == 0 || (usage & ~kTaken) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxLevels) [[unlikely]]
      return false;
    SurfaceDesc s;
    s.dim = SurfaceDim::D2;
    s.width = w;
    s.height = h;
    s.levels = desc_.mip_levels;
    if (desc_.format == Format::D32Float) {
      // A depth buffer only (depth textures are not offered): Y-tiled (9.7: depth is Y only), one level, with its HiZ buffer (11.7).
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      s.usage = SurfaceUsage::Depth;
      s.depth_format = DepthFormat::D32Float;
      s.tiling = TileMode::Y;
      SurfaceDesc z = s;
      z.usage = SurfaceUsage::HiZ;
      z.tiling = TileMode::HiZ;
      if (compute_layout(z, &hiz_layout_) != LayoutError::Ok || !tracker_.init(1, 1)) [[unlikely]] return false;
      if (engine_.allocate(hiz_layout_.size, &hiz_) != MemStatus::Ok) [[unlikely]] return false;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0) [[unlikely]] return false;
      // The display scans out B8G8R8A8 and the blitter copies bytes: an R8G8B8A8 image cannot be presented.
      if ((usage & graphics::kImagePresent) != 0 && desc_.format != Format::B8G8R8A8Unorm) [[unlikely]] return false;
      rgba_ = desc_.format == Format::R8G8B8A8Unorm;
      s.usage = SurfaceUsage::Color;
      s.format = rgba_ ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm;
      // Linear: the CPU reads and writes the pixels without the tiling swizzle, and the blitter copies it as it is.
      s.tiling = TileMode::Linear;
    } else {
      return false;
    }
    if (compute_layout(s, &layout_) != LayoutError::Ok) [[unlikely]] return false;
    return engine_.allocate(layout_.size, &memory_) == MemStatus::Ok;
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return desc_.mip_levels; }

  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  bool write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) override {
    if (depth_ || area.width == 0 || area.height == 0 || area.x < 0 || area.y < 0 || pitch < area.width) [[unlikely]] return false;
    const uint64_t x = static_cast<uint64_t>(area.x), y = static_cast<uint64_t>(area.y);
    if (x + area.width > desc_.extent.width || y + area.height > desc_.extent.height) [[unlikely]] return false;
    if (pixels.size() < uint64_t{pitch} * (area.height - 1) + area.width) [[unlikely]] return false;
    return write_rows(0, static_cast<uint32_t>(x), static_cast<uint32_t>(y), area.width, area.height, pixels, pitch);
  }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
    return write_rows(level, 0, 0, w, h, pixels, w);
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    const ConstByteView bytes(memory_.view());
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        if (!element_offset(layout_, level, 0, x, y, false, &at) || at + kBpp > bytes.size()) [[unlikely]] return false;
        const uint32_t v = read_le32(bytes, at);
        out[uint64_t{y} * w + x] = rgba_ ? swap_red_blue(v) : v;
      }
    return true;
  }
  bool generate_mipmaps() override {
    if (depth_ || desc_.mip_levels < 2) return false;
    List<uint32_t> upper(engine_allocator()), lower(engine_allocator());
    for (uint32_t level = 1; level < desc_.mip_levels; ++level) {
      const uint32_t sw = graphics::mip_extent(desc_.extent.width, level - 1), sh = graphics::mip_extent(desc_.extent.height, level - 1);
      const uint32_t dw = graphics::mip_extent(desc_.extent.width, level), dh = graphics::mip_extent(desc_.extent.height, level);
      if (!upper.resize(uint64_t{sw} * sh) || !lower.resize(uint64_t{dw} * dh)) [[unlikely]] return false;
      if (!read_mip_pixels(level - 1, upper.view())) [[unlikely]] return false;
      graphics::mip_box_downsample(ArrayView<const uint32_t>(upper.view()), sw, sh, lower.view(), dw, dh);
      if (!write_mip_pixels(level, ArrayView<const uint32_t>(lower.view()))) [[unlikely]] return false;
    }
    return true;
  }

  void set_allocator(allocators::IAllocator* allocator) { allocator_ = allocator; }
  bool depth() const { return depth_; }
  bool rgba() const { return rgba_; }
  uint32_t usage() const { return desc_.usage; }
  uint64_t address() const { return memory_.gpu; }
  uint64_t hiz_address() const { return hiz_.gpu; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& hiz_layout() const { return hiz_layout_; }
  HizTracker& tracker() { return tracker_; }
  float clear_value = 1.0f;   // 3DSTATE_CLEAR_PARAMS of the last HiZ clear (11.7)

 private:
  allocators::IAllocator& engine_allocator() { return *allocator_; }
  [[nodiscard]] bool write_rows(uint32_t level, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels, uint32_t pitch) {
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint64_t at = 0;
        if (!element_offset(layout_, level, 0, x0 + x, y0 + y, false, &at) || at + kBpp > bytes.size()) [[unlikely]] return false;
        const uint32_t v = pixels[uint64_t{y} * pitch + x];
        write_le32(bytes, at, rgba_ ? swap_red_blue(v) : v);
      }
    return true;
  }

  IIntelGen6RenderEngine& engine_;
  allocators::IAllocator* allocator_ = nullptr;
  graphics::ImageDesc desc_;
  bool depth_ = false, rgba_ = false;
  SurfaceLayout layout_;
  SurfaceLayout hiz_layout_;
  Gen6GpuBuffer memory_;
  Gen6GpuBuffer hiz_;
  HizTracker tracker_;
};

class IntelGen6GdShaderModule final : public graphics::IShaderModule {
 public:
  IntelGen6GdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  graphics::ShaderStage stage_;
  bool tgsi_gl = false;      // flat varyings take the last vertex
  gpu::ShaderBinary binary;  // the kernel and its metadata
};

class IntelGen6GdPipeline final : public graphics::IPipeline {
 public:
  explicit IntelGen6GdPipeline(IIntelGen6RenderEngine& engine) : engine_(engine) {}
  ~IntelGen6GdPipeline() {
    engine_.release(&vs_kernel);
    engine_.release(&ps_kernel);
    engine_.release(&vs_scratch);
    engine_.release(&ps_scratch);
  }
  uint32_t constant_bytes() const override {
    const uint32_t r = link.vs.constant_registers > link.ps.constant_registers ? link.vs.constant_registers : link.ps.constant_registers;
    return r * 32u;
  }

  IIntelGen6RenderEngine& engine_;
  graphics::GraphicsPipelineDesc desc;
  Gen6Link link;
  Gen6GpuBuffer vs_kernel, ps_kernel, vs_scratch, ps_scratch;
  VertexElement elements[PipelineLimits::kVertexElements];
  uint32_t element_count = 0;
  uint32_t slots = 0;                   // bit n: vertex buffer n is read
  BlendTarget blend;
  float blend_constant[4] = {0, 0, 0, 0};
  DepthStencilDesc depth;
  CullMode cull = CullMode::None;
  bool front_ccw = true;
  ProvokingVertex provoking = ProvokingVertex::First;
};

// The state of a replay.
struct IntelGen6GraphicsDevice::PassState {
  bool in_pass = false;
  IntelGen6GdImage* color = nullptr;
  IntelGen6GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  const IntelGen6GdPipeline* pipeline = nullptr;
  struct Binding {
    IntelGen6GdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  Binding index;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint32_t constants[kGdPushConstantBytes / 4] = {};
  struct Texture {
    IntelGen6GdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // The draw being built.
  const RecordedCommand* command = nullptr;
  bool indexed = false;
  uint32_t topology_value = 0, count = 0;
  VertexBuffer buffers[kGdVertexBuffers];
  uint32_t buffer_count = 0;
  SamplerDesc samplers[kGdTextureUnits];
};

// --- Device ------------------------------------------------------------------------------------------------------------------------------

IntelGen6GraphicsDevice::IntelGen6GraphicsDevice(allocators::IAllocator& allocator, IIntelGen6RenderEngine& engine, const GdLimits& limits)
    : allocator_(allocator),
      engine_(engine),
      limits_(limits),
      clear_binary_(allocator),
      copy_binary_(allocator),
      staging_(allocator),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recorders_(allocator) {}

IntelGen6GraphicsDevice::~IntelGen6GraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  engine_.release(&copy_kernel_);
  engine_.release(&clear_kernel_);
  engine_.release(&blit_);
  engine_.release(&scratch_);
  engine_.release(&state_);
  engine_.release(&commands_);
}

MemStatus IntelGen6GraphicsDevice::initialize() {
  if (ready_) return MemStatus::Ok;
  if (!engine_.usable()) [[unlikely]] return MemStatus::NotReady;
  const GdLimits& l = limits_;
  constexpr uint32_t kPage = 4096;
  if (l.command_bytes < 2 * kPage || l.command_bytes > kCommandBufferMaxBytes || l.command_bytes % kPage != 0 || l.state_bytes < 2 * kPage ||
      l.state_bytes > kStateBufferMaxBytes || l.state_bytes % kPage != 0) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus status = engine_.allocate(l.command_bytes, &commands_);
  if (status == MemStatus::Ok) status = engine_.allocate(l.state_bytes, &state_);
  if (status == MemStatus::Ok) status = engine_.allocate(kPage, &scratch_);
  if (status == MemStatus::Ok) status = engine_.allocate(kPage, &blit_);
  if (status == MemStatus::Ok && !staging_.resize(kStagingDwords)) [[unlikely]] status = MemStatus::OutOfMemory;
  if (status == MemStatus::Ok) {
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kClearFragment);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, clear_binary_) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(clear_binary_.metadata, &facts) != Gen6LinkError::None) [[unlikely]]
      status = MemStatus::Invalid;
  }
  if (status == MemStatus::Ok) status = place_kernel(engine_, clear_binary_, &clear_kernel_);
  if (status == MemStatus::Ok) {
    // The copy kernel of present() on the render ring: one interpolated input, texture 0 with sampler 0.
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(kCopyFragment);
    Gen6PixelKernel facts;
    if (compile_gen6_shader(allocator_, source, copy_binary_) != gpu::ShaderError::None ||
        read_gen6_pixel_kernel(copy_binary_.metadata, &facts) != Gen6LinkError::None || facts.setup_inputs != 1 || facts.samplers != 1 ||
        facts.texture_base + 1u > kMaxBindingTableEntries) [[unlikely]]
      status = MemStatus::Invalid;
  }
  if (status == MemStatus::Ok) status = place_kernel(engine_, copy_binary_, &copy_kernel_);
  if (status != MemStatus::Ok) [[unlikely]] {
    engine_.release(&copy_kernel_);
    engine_.release(&clear_kernel_);
    engine_.release(&blit_);
    engine_.release(&scratch_);
    engine_.release(&state_);
    engine_.release(&commands_);
    return status;
  }
  ready_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6GraphicsDevice::set_present_surface(const GdPresentSurface& surface) {
  if (surface.width == 0 || surface.height == 0 || surface.width > bltreg::kChunk || surface.height > bltreg::kChunk) [[unlikely]]
    return MemStatus::BadArgument;
  if (surface.tiling == BltTiling::Y || uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp) [[unlikely]] return MemStatus::BadArgument;
  BltOperands o;
  o.destination.address = surface.address;
  o.destination.pitch = static_cast<int32_t>(surface.pitch);
  o.destination.tiling = surface.tiling;
  o.source.address = 0;
  o.source.pitch = static_cast<int32_t>(surface.width * kBpp);
  o.rect = BltRect{0, 0, static_cast<int32_t>(surface.width), static_cast<int32_t>(surface.height)};
  if (surface.pitch > static_cast<uint32_t>(surface.tiling == BltTiling::Linear ? bltreg::kLinearPitchMax : bltreg::kTiledPitchMax) ||
      blt_check(BltCommand::XySrcCopyBlt, o, 0) != BltRule::None) [[unlikely]]
    return MemStatus::BadArgument;
  // Without the blitter (section 16) present() renders into the surface: it must be a render target the 3D pipeline can write.
  SurfaceLayout layout;
  if (!engine_.blitter_usable() && !present_layout(surface, &layout)) [[unlikely]] return MemStatus::BadArgument;
  present_ = surface;
  present_valid_ = true;
  return MemStatus::Ok;
}

graphics::DeviceInfo IntelGen6GraphicsDevice::info() const {
  graphics::DeviceInfo i{"Intel Sandy Bridge graphics", graphics::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  i.features = graphics::kFeatureBlendState | graphics::kFeatureAddressModes | graphics::kFeatureLines;
  i.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = 1;
  i.limits.vertex_buffers = kGdVertexBuffers;
  i.blend_constant = true;
  return i;
}

uint64_t IntelGen6GraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const IntelGen6GdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t IntelGen6GraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const IntelGen6GdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t IntelGen6GraphicsDevice::hiz_address(const graphics::IImage* image) const {
  const IntelGen6GdImage* i = owned(images_, image);
  return i ? i->hiz_address() : 0;
}
uint64_t IntelGen6GraphicsDevice::vertex_kernel(const graphics::IPipeline* pipeline) const {
  const IntelGen6GdPipeline* p = owned(pipelines_, pipeline);
  return p ? p->vs_kernel.gpu : 0;
}
uint64_t IntelGen6GraphicsDevice::pixel_kernel(const graphics::IPipeline* pipeline) const {
  const IntelGen6GdPipeline* p = owned(pipelines_, pipeline);
  return p ? p->ps_kernel.gpu : 0;
}

graphics::IBuffer* IntelGen6GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex;
  if (!ready_ || size == 0 || size > (uint64_t{1} << 31) || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  IntelGen6GdBuffer* b = buffers_.emplace(engine_, size);
  if (!b) [[unlikely]] return nullptr;
  if (!b->init()) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}
void IntelGen6GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (IntelGen6GdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* IntelGen6GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelGen6GdImage* i = images_.emplace(engine_, desc);
  if (!i) [[unlikely]] return nullptr;
  i->set_allocator(&allocator_);
  if (!i->init()) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}
void IntelGen6GraphicsDevice::destroy_image(graphics::IImage* image) {
  if (IntelGen6GdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* IntelGen6GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (desc.writes_point_size || desc.sample_shading || desc.writes_coverage || desc.rasterizer_ordered || desc.sampler_constants) [[unlikely]] {
    message_ = "the module needs a feature this device does not offer";
    return nullptr;
  }
  const bool vertex = desc.stage == graphics::ShaderStage::Vertex;
  if ((!vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    message_ = "only TGSI vertex and fragment shaders are taken";
    return nullptr;
  }
  IntelGen6GdShaderModule* m = modules_.emplace(allocator_, desc.stage);
  if (!m) [[unlikely]] return nullptr;
  m->tgsi_gl = desc.tgsi_gl;
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  const gpu::ShaderError error = compile_gen6_shader(allocator_, source, m->binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    message_ = m->binary.message && *m->binary.message ? m->binary.message : "the shader does not compile for this GPU";
    (void)modules_.erase(m);
    return nullptr;
  }
  if (vertex && m->binary.metadata.samplers_used != 0) [[unlikely]] {
    message_ = "vertex shader texturing is not offered";
    (void)modules_.erase(m);
    return nullptr;
  }
  return m;
}
void IntelGen6GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  // (pipelines keep their own copies of the kernels and the link)
  if (IntelGen6GdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* IntelGen6GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const IntelGen6GdShaderModule* v = owned(modules_, d.vertex_shader);
  const IntelGen6GdShaderModule* f = owned(modules_, d.fragment_shader);
  if (!v || !f || v->stage_ != graphics::ShaderStage::Vertex || f->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] {
    message_ = "a pipeline needs a vertex and a fragment module of this device";
    return nullptr;
  }
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0 || d.vertex_stores || d.fragment_stores ||
      d.geometry_stores || d.tessellation_stores) [[unlikely]] {
    message_ = "geometry, tessellation and storage stages are not offered";
    return nullptr;
  }
  if (d.attribute_count > graphics::kMaxVertexAttributes || d.varying_count > kGdVaryings || d.texture_count > kGdTextureUnits ||
      d.color_target_count != 1 || d.independent_blend) [[unlikely]] {
    message_ = "beyond the device's limits";
    return nullptr;
  }
  if (d.stencil.enable || d.clip_distances != 0 || d.cull_distances != 0 || d.multisample || d.alpha_to_coverage || d.conservative) [[unlikely]] {
    message_ = "stencil, multisampling, clip or cull distances and conservative rasterisation are not offered";
    return nullptr;
  }
  if (d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "dual-source blending is not offered";
    return nullptr;
  }
  IntelGen6GdPipeline* p = pipelines_.emplace(engine_);
  if (!p) [[unlikely]] return nullptr;
  p->desc = d;
  const Gen6LinkError linked = link_gen6_kernels(v->binary.metadata, f->binary.metadata, &p->link);
  if (linked != Gen6LinkError::None) [[unlikely]] {
    message_ = gen6_link_error_name(linked);
    (void)pipelines_.erase(p);
    return nullptr;
  }
  const Gen6Link& link = p->link;
  if (link.vs.constant_registers * 32u > kGdPushConstantBytes || link.ps.constant_registers * 32u > kGdPushConstantBytes) [[unlikely]] {
    message_ = "the shaders read constants past the push-constant block";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  if (link.ps.samplers > d.texture_count || link.ps.texture_base + link.ps.samplers > kMaxBindingTableEntries) [[unlikely]] {
    message_ = "the fragment shader samples a unit past texture_count";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  if (link.vs.elements > PipelineLimits::kVertexElements) [[unlikely]] {
    message_ = "more vertex elements than the fetcher has";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  // Vertex elements (11.6) in the kernel's input order: element e is the TGSI input whose location is e, fed by the attribute of that
  // input's number; the system-value element carries the vertex and instance IDs.
  const gpu::ShaderMetadata& vm = v->binary.metadata;
  p->element_count = link.vs.elements;
  for (uint32_t e = 0; e < link.vs.elements; ++e) {
    VertexElement& el = p->elements[e];
    el = VertexElement{};
    if (e == link.vs.sgv_element) {
      el.kind = VertexElement::Kind::SystemValues;
      el.vertex_id = link.vs.vertex_id_component != st::kNone;
      el.instance_id = link.vs.instance_id_component != st::kNone;
      if ((el.vertex_id && link.vs.vertex_id_component != 0) || (el.instance_id && link.vs.instance_id_component != 1)) [[unlikely]] {
        message_ = "the vertex kernel wants the IDs in components the fetcher does not store them in";
        (void)pipelines_.erase(p);
        return nullptr;
      }
      continue;
    }
    uint32_t input = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i)
      if (vm.inputs[i].location == e) input = i;
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < d.attribute_count; ++a)
      if (d.attributes[a].location == input) attribute = &d.attributes[a];
    uint16_t fmt = attribute && static_cast<uint32_t>(attribute->format) < graphics::kVertexFormatCount
                       ? kVertexFormats[static_cast<uint32_t>(attribute->format)]
                       : kNoFormat;
    VertexFetch fetch;
    if (!attribute || attribute->per_instance || attribute->slot >= kGdVertexBuffers || attribute->offset >= kMaxVertexPitch || fmt == kNoFormat ||
        !vertex_fetch(fmt, EmulatedVertexFormat::None, &fetch) || fetch.fixup != VertexFixup::None) [[unlikely]] {
      message_ = "a vertex input no attribute feeds, or one the fetcher cannot convert (format, slot, offset, per-instance data)";
      (void)pipelines_.erase(p);
      return nullptr;
    }
    el.kind = VertexElement::Kind::Attribute;
    el.buffer = attribute->slot;
    el.offset = attribute->offset;
    el.format = fmt;
    p->slots |= 1u << attribute->slot;
  }
  // Raster state: SF's front winding is the winding seen on the target with row 0 at the top (status file).
  p->cull = d.cull_mode == graphics::CullMode::Back ? CullMode::Back : d.cull_mode == graphics::CullMode::Front ? CullMode::Front : CullMode::None;
  p->front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  p->provoking = d.provoking_last || v->tgsi_gl ? ProvokingVertex::Last : ProvokingVertex::First;
  // Blend (11.4 item 5).
  const graphics::BlendState& b = d.blend;
  uint8_t mask = 0xF;
  if (b.custom) {
    mask = b.write_mask;
    if (b.enable) {
      p->blend.blend = true;
      p->blend.function = blend_function(b.color_op);
      p->blend.source = blend_factor(b.src_color);
      p->blend.destination = blend_factor(b.dst_color);
      p->blend.alpha_function = blend_function(b.alpha_op);
      p->blend.source_alpha = blend_factor(b.src_alpha);
      p->blend.destination_alpha = blend_factor(b.dst_alpha);
      p->blend.independent_alpha = b.alpha_op != b.color_op || b.src_alpha != b.src_color || b.dst_alpha != b.dst_color;
      for (uint32_t k = 0; k < 4; ++k) p->blend_constant[k] = b.constant[k];
    }
  } else if (d.alpha_blend) {
    p->blend.blend = true;
    p->blend.source = p->blend.source_alpha = bf::kSrcAlpha;
    p->blend.destination = p->blend.destination_alpha = bf::kInvSrcAlpha;
  }
  p->blend.write_disable = static_cast<uint8_t>(~mask & 0xFu);
  p->depth.depth_test = d.depth_test;
  p->depth.depth_write = d.depth_test && d.depth_write;   // (no depth write without the test, as in Direct3D and Vulkan)
  p->depth.depth_function = compare_function(d.depth_compare);
  // The kernels and their scratch (11.4: bytes per thread times the stage's maximum thread count).
  const TierLimits& limits = engine_.limits();
  MemStatus st = place_kernel(engine_, v->binary, &p->vs_kernel);
  if (st == MemStatus::Ok) st = place_kernel(engine_, f->binary, &p->ps_kernel);
  if (st == MemStatus::Ok && link.vs.scratch_bytes != 0) st = engine_.allocate(uint64_t{link.vs.scratch_bytes} * limits.max_vs_threads, &p->vs_scratch);
  if (st == MemStatus::Ok && link.ps.scratch_bytes != 0) st = engine_.allocate(uint64_t{link.ps.scratch_bytes} * limits.max_wm_threads, &p->ps_scratch);
  if (st != MemStatus::Ok) [[unlikely]] {
    message_ = "no GPU memory for the pipeline's kernels";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}
void IntelGen6GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (IntelGen6GdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen6GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void IntelGen6GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (IntelGen6GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Batches -----------------------------------------------------------------------------------------------------------------------------

bool IntelGen6GraphicsDevice::open_batch() {
  batch_ = RenderBatch(commands_.view().cast<uint32_t>());
  state_buffer_ = StateBuffer(state_.view().cast<uint32_t>());
  urb_.reset();   // every batch allocates the URB again (11.2: all state is emitted anew)
  dirty_.start_batch();
  BaseAddresses bases;
  bases.surface = state_.gpu;
  bases.dynamic = state_.gpu;
  bases.instruction = 0;   // kernel pointers are the kernels' GPU addresses (below 4 GiB)
  const MemStatus st = emit_batch_setup(batch_.commands(), bases, scratch_.gpu);
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, st);
  batch_open_ = true;
  return true;
}

bool IntelGen6GraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  batch_open_ = false;
  const MemStatus ended = batch_.end();
  if (ended != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, ended);
  const uint32_t dwords = static_cast<uint32_t>(batch_.finished().size());
  const MemStatus ran = engine_.run(Engine::Render, commands_, dwords);
  if (ran != MemStatus::Ok) [[unlikely]] return fail(ran == MemStatus::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::BatchFailed, ran);
  ++batches_;
  return true;
}

template <typename Build>
bool IntelGen6GraphicsDevice::emit_unit(Build&& build) {
  if (!batch_open_ && !open_batch()) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const uint32_t mark = state_buffer_.mark();
    IntelMemCommandWriter w(staging_.view());
    const MemStatus st = build(w);
    IntelMemCommandWriter& batch = batch_.commands();
    if (st == MemStatus::Ok && batch.room(w.count())) {
      if (!batch.emit(ArrayView<const uint32_t>(staging_.view().first(w.count())))) [[unlikely]] return fail(GdFailure::StateRefused);
      return true;
    }
    state_buffer_.rollback(mark);
    if (st != MemStatus::Ok && st != MemStatus::NoSpace) [[unlikely]] return fail(GdFailure::StateRefused, st);
    if (attempt == 1) [[unlikely]] return fail(GdFailure::StateRefused, MemStatus::NoSpace);   // does not fit an empty batch
    // The batch or its state buffer is full: run it and build the unit again in a fresh one.
    if (!flush_batch() || !open_batch()) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);
}

MemStatus IntelGen6GraphicsDevice::write_constants(const uint32_t* dwords, uint32_t bytes, uint32_t* offset) {
  *offset = 0;
  if (bytes == 0) return MemStatus::Ok;
  const Optional<uint32_t> at = state_buffer_.allocate(bytes / 4u, align::kConstants);
  if (!at.has_value()) return MemStatus::NoSpace;
  ArrayView<uint32_t> out = state_buffer_.at(at.value(), bytes / 4u);
  for (uint32_t i = 0; i < bytes / 4u; ++i) out[i] = dwords[i];
  *offset = at.value();
  return MemStatus::Ok;
}

DepthBinding IntelGen6GraphicsDevice::depth_binding(const PassState& s) const {
  DepthBinding b;
  if (!s.depth) return b;
  b.depth = &s.depth->layout();
  b.depth_address = s.depth->address();
  b.hiz = &s.depth->hiz_layout();
  b.hiz_address = s.depth->hiz_address();
  b.clear_value = s.depth->clear_value;
  return b;
}

// --- Replay ------------------------------------------------------------------------------------------------------------------------------

bool IntelGen6GraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen6GdImage* color = owned(images_, pass.color);
  IntelGen6GdImage* depth = owned(images_, pass.depth);
  if ((pass.color && !color) || (pass.depth && !depth) || (!color && !depth) || pass.extra_colors[0] || pass.color_target_count > 1) [[unlikely]]
    return fail(GdFailure::BadPass);
  if (pass.level[0] != 0 || pass.first_layer[0] != 0 || pass.level[graphics::kMaxColorTargets] != 0 || pass.first_layer[graphics::kMaxColorTargets] != 0) [[unlikely]]
    return fail(GdFailure::BadPass);
  if ((color && (color->depth() || !(color->usage() & graphics::kImageColorAttachment))) || (depth && !depth->depth())) [[unlikely]]
    return fail(GdFailure::BadPass);
  const graphics::Extent2D e = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != e.width || depth->extent().height != e.height)) [[unlikely]] return fail(GdFailure::BadPass);
  for (const PassState::Texture& t : s.textures)
    if (t.image && (t.image == color || t.image == depth)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.width = e.width;
  s.height = e.height;
  if (color && pass.clear_color && !clear_color(s, pass.clear_color_value)) [[unlikely]] return false;
  if (depth && pass.clear_depth && !clear_depth(s, pass.clear_depth_value)) [[unlikely]] return false;
  return true;
}

bool IntelGen6GraphicsDevice::end_pass(PassState& s) {
  if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = false;
  s.color = s.depth = nullptr;
  // What the pass drew is written back and the texture cache dropped, so that a later pass of this batch samples it (11.9 rule 6:
  // the flush and the invalidate in two PIPE_CONTROLs, the flush after the preamble).
  return emit_unit([&](IntelMemCommandWriter& w) {
    PipeControl flush;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall;
    MemStatus st = emit_pipe_control_with_preamble(w, flush, scratch_.gpu);
    if (st != MemStatus::Ok) return st;
    PipeControl invalidate;
    invalidate.flags = pc::kTextureCacheInvalidate;
    return emit_pipe_control(w, invalidate);
  });
}

bool IntelGen6GraphicsDevice::clear_color(PassState& s, const graphics::Vec4& color) {
  return emit_unit([&](IntelMemCommandWriter& w) {
    Gen6PixelKernel k;
    if (read_gen6_pixel_kernel(clear_binary_.metadata, &k) != Gen6LinkError::None) return MemStatus::Invalid;
    RectDraw r;
    r.width = s.width;
    r.height = s.height;
    r.x0 = 0;
    r.y0 = 0;
    r.x1 = static_cast<float>(s.width);
    r.y1 = static_cast<float>(s.height);
    r.state_address = state_.gpu;
    // The colour as the kernel's push constant (one register: CONST[0] and an unused second row).
    const uint32_t constants[8] = {float_bits(color.x), float_bits(color.y), float_bits(color.z), float_bits(color.w), 0, 0, 0, 0};
    uint32_t constant_offset = 0;
    MemStatus st = write_constants(constants, k.constant_registers * 32u, &constant_offset);
    if (st != MemStatus::Ok) return st;
    r.ps_constants = constant_offset;
    r.ps_constant_bytes = k.constant_registers * 32u;
    // The render target at entry 0.
    Packet surface = Packet::structure(kSurfaceStateDwords);
    RenderTargetView view;
    view.layout = &s.color->layout();
    view.address = s.color->address();
    uint32_t surface_offset = 0, table = 0;
    st = render_target_surface(view, &surface);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &surface_offset);
    if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(&surface_offset, 1), &table);
    if (st != MemStatus::Ok) return st;
    r.ps_binding_table = table;
    // Blend off, every channel written; no depth or stencil.
    BlendTarget target;
    BlendDesc blend;
    blend.targets = ArrayView<const BlendTarget>(&target, 1);
    ColorCalcDesc cc;
    DepthStencilDesc ds;
    st = write_blend(state_buffer_, blend, &r.cc.blend);
    if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, cc, &r.cc.color_calc);
    if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, ds, &r.cc.depth_stencil);
    if (st != MemStatus::Ok) return st;
    r.wm.simd8.present = true;
    r.wm.simd8.offset = static_cast<uint32_t>(clear_kernel_.gpu);
    r.wm.simd8.grf_start = k.grf_start;
    r.wm.binding_table_entries = 1;
    r.wm.writable_render_target = true;
    r.wm.barycentric_modes = k.barycentric_modes;
    return emit_rect_draw(w, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
  });
}

bool IntelGen6GraphicsDevice::clear_depth(PassState& s, float value) {
  // The clear value as a depth image keeps it (a NaN takes 0).
  const float v = value >= 0.0f ? (value <= 1.0f ? value : 1.0f) : 0.0f;
  IntelGen6GdImage* image = s.depth;
  const bool ok = emit_unit([&](IntelMemCommandWriter& w) {
    HizRequest request;
    request.operation = HizOperation::DepthClear;
    request.binding = depth_binding(s);
    request.binding.clear_value = v;
    request.state_address = state_.gpu;
    return emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
  });
  if (!ok) [[unlikely]] return false;
  image->clear_value = v;
  image->tracker().depth_cleared(0, 0);
  return true;
}

MemStatus IntelGen6GraphicsDevice::write_pixel_bindings(PassState& s, uint32_t* binding_table, uint32_t* samplers) {
  const IntelGen6GdPipeline& p = *s.pipeline;
  const Gen6PixelKernel& k = p.link.ps;
  // Entry 0 the render target (a null surface of the framebuffer's size without one), entries up to the texture base null, then the
  // textures (11.4: render targets, then textures).
  uint32_t entries[kMaxBindingTableEntries] = {};
  Packet surface = Packet::structure(kSurfaceStateDwords);
  uint32_t null_offset = 0;
  MemStatus st = null_surface(s.width, s.height, &surface);
  if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
  if (st != MemStatus::Ok) return st;
  const uint32_t count = k.texture_base + k.samplers;
  for (uint32_t i = 0; i < count; ++i) entries[i] = null_offset;
  if (s.color) {
    Packet rt = Packet::structure(kSurfaceStateDwords);
    RenderTargetView view;
    view.layout = &s.color->layout();
    view.address = s.color->address();
    st = render_target_surface(view, &rt);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, rt, &entries[0]);
    if (st != MemStatus::Ok) return st;
  }
  for (uint32_t u = 0; u < k.samplers; ++u) {
    IntelGen6GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return MemStatus::BadArgument;
    Packet tex = Packet::structure(kSurfaceStateDwords);
    TextureView view;
    view.layout = &image->layout();
    view.address = image->address();
    st = texture_surface(view, &tex);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, tex, &entries[k.texture_base + u]);
    if (st != MemStatus::Ok) return st;
  }
  st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count == 0 ? 1u : count), binding_table);
  if (st != MemStatus::Ok || k.samplers == 0) return st;
  return write_samplers(state_buffer_, ArrayView<const SamplerDesc>(s.samplers, k.samplers), samplers);
}

// Every state item of 11.4, in its order, then 3DPRIMITIVE.
MemStatus IntelGen6GraphicsDevice::build_draw(PassState& s, IntelMemCommandWriter& w) {
  const IntelGen6GdPipeline& p = *s.pipeline;
  const Gen6Link& link = p.link;
  const TierLimits& limits = engine_.limits();
  const uint64_t scratch = scratch_.gpu;
  // 1, 2: the preamble, statistics off.
  MemStatus st = emit_preamble(w, scratch);
  if (st == MemStatus::Ok) st = emit_vf_statistics(w, false);
  // 3: viewports.
  Viewport vp;
  if (s.has_viewport) {
    vp.x = s.viewport.x;
    vp.y = s.viewport.y;
    vp.width = s.viewport.width;
    vp.height = s.viewport.height;
    vp.min_depth = s.viewport.min_depth;
    vp.max_depth = s.viewport.max_depth;
  } else {
    vp.width = static_cast<float>(s.width);
    vp.height = static_cast<float>(s.height);
  }
  ViewportSet set;
  set.viewports = ArrayView<const Viewport>(&vp, 1);
  set.mode = ApiMode::Direct3d;
  set.framebuffer_width = s.width;
  set.framebuffer_height = s.height;
  ViewportPointers vps;
  if (st == MemStatus::Ok) st = write_viewports(state_buffer_, set, &vps);
  if (st == MemStatus::Ok) st = emit_viewport_pointers(w, vps);
  // 4: the URB.
  UrbRequest ur;
  ur.vs_size = link.vs.entry_units;
  UrbConfig urb;
  if (st == MemStatus::Ok) st = compute_urb(limits, ur, &urb);
  if (st == MemStatus::Ok && urb_.needs_emit(urb)) st = urb_.emit(w, urb, scratch);
  // 5: blend, colour calculator, depth/stencil.
  BlendDesc blend;
  blend.targets = ArrayView<const BlendTarget>(&p.blend, 1);
  ColorCalcDesc cc;
  for (uint32_t k = 0; k < 4; ++k) cc.blend_constant[k] = p.blend_constant[k];
  DepthStencilDesc ds = p.depth;
  if (!s.depth) ds = DepthStencilDesc{};
  CcPointers ccp;
  ccp.blend_changed = ccp.depth_stencil_changed = ccp.color_calc_changed = true;
  if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &ccp.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, cc, &ccp.color_calc);
  if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, ds, &ccp.depth_stencil);
  if (st == MemStatus::Ok) st = emit_cc_pointers(w, ccp);
  // 6, 7: binding tables and samplers (the VS and GS have none).
  StagePointers tables, samplers;
  if (st == MemStatus::Ok) st = write_pixel_bindings(s, &tables.ps, &samplers.ps);
  if (st == MemStatus::Ok) st = emit_binding_table_pointers(w, tables);
  if (st == MemStatus::Ok) st = emit_sampler_pointers(w, samplers);
  // 8: one sample.
  if (st == MemStatus::Ok) st = emit_multisample(w, 1, 1);
  // 10: the clipper.
  ClipDesc clip;
  clip.mode = ApiMode::Direct3d;
  clip.provoking = p.provoking;
  if (st == MemStatus::Ok) st = emit_clip(w, clip);
  // 11: the vertex stage.
  uint32_t vs_constants = 0, ps_constants = 0;
  const uint32_t vs_bytes = link.vs.constant_registers * 32u, ps_bytes = link.ps.constant_registers * 32u;
  if (st == MemStatus::Ok) st = write_constants(s.constants, vs_bytes, &vs_constants);
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Vertex, vs_constants, vs_bytes);
  VsDesc vs;
  vs.kernel = static_cast<uint32_t>(p.vs_kernel.gpu);
  vs.grf_start = link.vs.urb_grf_start;
  vs.urb_read_length = link.vs.urb_read_length;
  vs.scratch.bytes_per_thread = link.vs.scratch_bytes;
  vs.scratch.address = p.vs_scratch.gpu;
  vs.scratch.size = p.vs_scratch.size();
  if (st == MemStatus::Ok) st = emit_vs(w, limits, vs, scratch);
  // 12: no geometry stage.
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Geometry, 0, 0);
  if (st == MemStatus::Ok) st = emit_gs(w, limits, GsDesc{});
  // 13: setup. Lines and points are front faces and never culled; one pixel wide, without the last pixel.
  const bool triangles = s.topology == graphics::PrimitiveTopology::TriangleList;
  SfDesc sf;
  sf.inputs = ArrayView<const SfInput>(link.inputs, link.input_count);
  sf.front_ccw = p.front_ccw;
  sf.cull = triangles ? p.cull : CullMode::None;
  sf.provoking = p.provoking;
  if (st == MemStatus::Ok) st = emit_sf(w, sf);
  // 14: the pixel stage.
  if (st == MemStatus::Ok) st = write_constants(s.constants, ps_bytes, &ps_constants);
  if (st == MemStatus::Ok) st = emit_constants(w, Stage::Pixel, ps_constants, ps_bytes);
  WmDesc wm;
  wm.simd8.present = true;
  wm.simd8.offset = static_cast<uint32_t>(p.ps_kernel.gpu);
  wm.simd8.grf_start = link.ps.grf_start;
  wm.binding_table_entries = link.ps.texture_base + link.ps.samplers;
  wm.writable_render_target = s.color != nullptr && p.blend.write_disable != 0xF;
  wm.writes_depth = link.ps.computed_depth;
  wm.discards = link.ps.kills;
  wm.uses_source_depth = link.ps.source_depth;
  wm.uses_source_w = link.ps.source_w;
  wm.sf_outputs = link.ps.setup_inputs;
  wm.barycentric_modes = link.ps.barycentric_modes;
  wm.scratch.bytes_per_thread = link.ps.scratch_bytes;
  wm.scratch.address = p.ps_scratch.gpu;
  wm.scratch.size = p.ps_scratch.size();
  if (st == MemStatus::Ok) st = emit_wm(w, limits, wm);
  // 15: the scissor (always on: the framebuffer without one).
  Scissor sc;
  if (s.has_scissor) {
    const int64_t x0 = s.scissor.x > 0 ? s.scissor.x : 0, y0 = s.scissor.y > 0 ? s.scissor.y : 0;
    const int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
    sc.enabled = true;
    sc.x = static_cast<uint32_t>(x0 < s.width ? x0 : s.width);
    sc.y = static_cast<uint32_t>(y0 < s.height ? y0 : s.height);
    sc.width = x1 > static_cast<int64_t>(sc.x) ? static_cast<uint32_t>(x1 - sc.x) : 0u;
    sc.height = y1 > static_cast<int64_t>(sc.y) ? static_cast<uint32_t>(y1 - sc.y) : 0u;
  }
  uint32_t scissor_offset = 0;
  if (st == MemStatus::Ok) st = write_scissors(state_buffer_, ArrayView<const Scissor>(&sc, 1), s.width, s.height, &scissor_offset);
  if (st == MemStatus::Ok) st = emit_scissor_pointers(w, scissor_offset);
  // 16: depth with its HiZ buffer.
  const DepthBinding depth = depth_binding(s);
  if (st == MemStatus::Ok) st = emit_depth_buffers(w, depth, scratch);
  // 18: the drawing rectangle (17: no stipple is enabled).
  if (st == MemStatus::Ok) st = emit_drawing_rectangle(w, s.width, s.height);
  // 19: vertex input.
  if (st == MemStatus::Ok) st = emit_vertex_buffers(w, ArrayView<const VertexBuffer>(s.buffers, s.buffer_count));
  if (st == MemStatus::Ok) st = emit_vertex_elements(w, ArrayView<const VertexElement>(p.elements, p.element_count));
  const RecordedCommand& c = *s.command;
  Primitive prim;
  prim.topology = s.topology_value;
  prim.vertex_count = s.count;
  prim.start = c.first;
  prim.indexed = s.indexed;
  if (s.indexed) {
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4u : 2u;
    IndexBuffer ib;
    ib.format = bytes == 4 ? IndexFormat::Dword : IndexFormat::Word;
    ib.address = s.index.buffer->address() + s.index.offset;
    ib.size = (s.index.buffer->size() - s.index.offset) / bytes * bytes;
    prim.base_vertex = c.vertex_offset;
    if (st == MemStatus::Ok) st = emit_index_buffer(w, ib);
  }
  // 20.
  if (st == MemStatus::Ok) st = emit_primitive(w, prim, false);
  return st;
}

bool IntelGen6GraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  namespace topo = state::x3d_prim_topo_type;
  uint32_t per_primitive = 3;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: s.topology_value = topo::kTrilist; break;
    case graphics::PrimitiveTopology::LineList:
      s.topology_value = topo::kLinelist;
      per_primitive = 2;
      break;
    case graphics::PrimitiveTopology::PointList:
      s.topology_value = topo::kPointlist;
      per_primitive = 1;
      break;
    default: [[unlikely]] return fail(GdFailure::Unsupported);   // patches and adjacency need stages the device does not offer
  }
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  s.count = c.instance_count == 0 ? 0 : c.count - c.count % per_primitive;   // (an incomplete last primitive is not drawn)
  if (s.count == 0) return true;
  const IntelGen6GdPipeline& p = *s.pipeline;
  if (s.has_viewport && (!(s.viewport.width > 0) || !(s.viewport.height > 0))) [[unlikely]] return fail(GdFailure::BadDraw);
  if (s.has_scissor && (s.scissor.width == 0 || s.scissor.height == 0)) return true;   // an empty scissor draws nothing
  // Vertex buffers: every slot an element reads, from its offset to the buffer's end.
  s.buffer_count = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if ((p.slots & (1u << slot)) == 0) continue;
    const PassState::Binding& b = s.vertex[slot];
    if (!b.buffer || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t pitch = slot == 0 ? p.desc.vertex_stride : p.desc.slot_strides[slot];
    if (pitch > kMaxVertexPitch) [[unlikely]] return fail(GdFailure::BadDraw);
    VertexBuffer& v = s.buffers[s.buffer_count++];
    v = VertexBuffer{};
    v.index = slot;
    v.pitch = pitch;
    v.address = b.buffer->address() + b.offset;
    v.size = b.buffer->size() - b.offset;
  }
  s.indexed = indexed;
  if (indexed) {
    const PassState::Binding& b = s.index;
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    if (!b.buffer || b.offset % bytes != 0 || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t available = (b.buffer->size() - b.offset) / bytes;
    if (c.first > available || available - c.first < s.count) [[unlikely]] return fail(GdFailure::BadDraw);
  } else if (c.vertex_offset != 0) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  // Samplers (11.4): unit u is SAMP[u] and texture u of the pixel kernel.
  for (uint32_t u = 0; u < p.link.ps.samplers; ++u) {
    IntelGen6GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& g = s.textures[u].sampler;
    if (g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized || g.compare != graphics::CompareOp::Never) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    SamplerDesc& h = s.samplers[u];
    h = SamplerDesc{};
    h.min = g.filter == graphics::Filter::Linear ? TexelFilter::Linear : TexelFilter::Nearest;
    h.mag = graphics::magnification_filter(g) == graphics::Filter::Linear ? TexelFilter::Linear : TexelFilter::Nearest;
    h.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    h.max_anisotropy = g.max_anisotropy > 1 ? (g.max_anisotropy < 16 ? g.max_anisotropy : 16u) : 1u;
    h.wrap_s = wrap_mode(g.address_u);
    h.wrap_t = wrap_mode(g.address_v);
    h.wrap_r = tcm::kClamp;
    const float top = static_cast<float>(image->mip_levels() - 1);
    h.lod_bias = g.lod_bias;
    h.min_lod = g.min_lod > 0 ? (g.min_lod < top ? g.min_lod : top) : 0;
    h.max_lod = g.max_lod > 0 ? (g.max_lod < top ? g.max_lod : top) : 0;
    const graphics::Vec4 border = graphics::sampler_border_value(g);
    h.border.rgba[0] = border.x;
    h.border.rgba[1] = border.y;
    h.border.rgba[2] = border.z;
    h.border.rgba[3] = border.w;
  }
  // HiZ must be valid for a draw with it (11.7); nothing here writes the depth buffer without HiZ, so a resolve is never needed.
  if (s.depth && s.depth->tracker().for_hiz_rendering(0, 0) != HizTracker::Need::None) [[unlikely]] {
    IntelGen6GdImage* image = s.depth;
    const bool resolved = emit_unit([&](IntelMemCommandWriter& w) {
      HizRequest request;
      request.operation = HizOperation::HizResolve;
      request.binding = depth_binding(s);
      request.state_address = state_.gpu;
      return emit_hiz_operation(w, state_buffer_, urb_, dirty_, engine_.limits(), request, scratch_.gpu, nullptr);
    });
    if (!resolved) [[unlikely]] return false;
    image->tracker().hiz_resolved(0, 0);
  }
  s.command = &c;
  if (!emit_unit([&](IntelMemCommandWriter& w) { return build_draw(s, w); })) [[unlikely]] return false;
  if (s.depth && p.depth.depth_write) s.depth->tracker().rendered_with_hiz(0, 0);
  return true;
}

bool IntelGen6GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  last_status_ = MemStatus::Ok;
  IntelGen6GdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  drop_batch();
  const ConstByteView constants = recorder->constants();
  bool ok = true;
  for (const RecordedCommand& c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: ok = begin_pass(s, c.pass); break;
      case RecordedCommandType::EndRenderPass: ok = end_pass(s); break;
      case RecordedCommandType::BindPipeline: {
        const IntelGen6GdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelGen6GdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = PassState::Binding{b, c.offset};
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelGen6GdBuffer* b = owned(buffers_, c.buffer);
        if (c.buffer && !b) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.index = PassState::Binding{b, c.offset};
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed) || pushed.size() > kGdPushConstantBytes) [[unlikely]] {
          ok = fail(GdFailure::NotRecorded);
          break;
        }
        for (uint32_t i = 0; i < kGdPushConstantBytes / 4; ++i)
          s.constants[i] = uint64_t{i} * 4 + 4 <= pushed.size() ? read_le32(pushed, uint64_t{i} * 4) : 0;
        break;
      }
      case RecordedCommandType::BindTexture: {
        IntelGen6GdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        if (c.has_view) {
          const graphics::TextureView& v = c.texture_view;
          const bool whole = v.kind == graphics::TextureKind::Texture2D && v.base_level == 0 &&
                             (v.level_count == 0 || v.level_count == image->mip_levels()) && v.first_layer == 0 && v.layer_count <= 1;
          if (!whole) [[unlikely]] {
            ok = fail(GdFailure::Unsupported);
            break;
          }
        }
        if (s.in_pass && (image == s.color || image == s.depth)) [[unlikely]] {
          ok = fail(GdFailure::BadPass);
          break;
        }
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case RecordedCommandType::SetTopology: s.topology = c.topology; break;
      case RecordedCommandType::Draw: ok = draw(s, c, false); break;
      case RecordedCommandType::DrawIndexed: ok = draw(s, c, true); break;
      default:
        // Queries, compute, resolves, copies, several viewports and the other optional commands: none of their feature bits is offered.
        ok = fail(GdFailure::Unsupported);
        break;
    }
    if (!ok) [[unlikely]] {
      drop_batch();   // the half-written batch is dropped: what ran before stays done
      return false;
    }
  }
  if (s.in_pass) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadPass);
  }
  return flush_batch();
}

bool IntelGen6GraphicsDevice::present(graphics::IImage* image) {
  IntelGen6GdImage* i = owned(images_, image);
  failure_ = GdFailure::None;
  failure_line_ = 0;
  last_status_ = MemStatus::Ok;
  if (!ready_ || !present_valid_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth() || i->rgba()) [[unlikely]]
    return fail(GdFailure::BadPass);
  // Section 16: the pre-production parts must not use the blitter; the copy goes through the 3D pipeline there.
  if (!engine_.blitter_usable()) return present_3d(*i);
  BltImage src;
  src.surface.address = i->address();
  src.surface.pitch = static_cast<int32_t>(i->layout().row_pitch);
  src.surface.tiling = BltTiling::Linear;
  src.width = i->extent().width;
  src.height = i->extent().height;
  BltImage dst;
  dst.surface.address = present_.address;
  dst.surface.pitch = static_cast<int32_t>(present_.pitch);
  dst.surface.tiling = present_.tiling;
  dst.width = present_.width;
  dst.height = present_.height;
  const uint32_t w = src.width < dst.width ? src.width : dst.width;
  const uint32_t h = src.height < dst.height ? src.height : dst.height;
  RenderBatch batch(blit_.view().cast<uint32_t>());
  IntelGen6BltBatch blt(batch.commands());
  BltRule rule = BltRule::None;
  MemStatus st = blt.copy(src, 0, 0, dst, BltRect{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)}, nullptr, &rule);
  if (st == MemStatus::Ok) st = blt.finish();
  if (st == MemStatus::Ok) st = batch.end();
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused, st);
  st = engine_.run(Engine::Blitter, blit_, static_cast<uint32_t>(batch.finished().size()));
  if (st != MemStatus::Ok) [[unlikely]] return fail(GdFailure::BatchFailed, st);
  ++batches_;
  return true;
}

bool IntelGen6GraphicsDevice::present_layout(const GdPresentSurface& surface, SurfaceLayout* out) const {
  // B8G8R8A8, linear or X-tiled (the scan-out tilings), at the surface's own pitch: the layout of the size, then the display's pitch.
  const bool x_tiled = surface.tiling == BltTiling::X;
  if ((!x_tiled && surface.tiling != BltTiling::Linear) || surface.width == 0 || surface.height == 0 || surface.width > kGdMaxDimension ||
      surface.height > kGdMaxDimension) [[unlikely]]
    return false;
  const uint32_t pitch_unit = x_tiled ? 512u : 64u, address_unit = x_tiled ? 4096u : 64u;
  if (surface.pitch % pitch_unit != 0 || surface.address % address_unit != 0 || uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp ||
      surface.pitch > (1u << 17)) [[unlikely]]
    return false;
  SurfaceDesc desc;
  desc.dim = SurfaceDim::D2;
  desc.usage = SurfaceUsage::Color;
  desc.format = format::kB8g8r8a8Unorm;
  desc.tiling = x_tiled ? TileMode::X : TileMode::Linear;
  desc.width = surface.width;
  desc.height = surface.height;
  desc.scanout = true;
  SurfaceLayout layout;
  if (compute_layout(desc, &layout) != LayoutError::Ok || layout.levels != 1 || layout.layers != 1) [[unlikely]] return false;
  // The rows the hardware may touch at the display's pitch, rounded to whole tile rows (8 for X) and pages (9.8).
  const uint64_t rows = x_tiled ? (uint64_t{surface.height} + 7u) & ~uint64_t{7} : surface.height;
  const uint64_t size = (uint64_t{surface.pitch} * rows + 4095u) & ~uint64_t{4095};
  if (size > (uint64_t{1} << 32) - surface.address) [[unlikely]] return false;
  layout.row_pitch = surface.pitch;
  layout.size = size;
  *out = layout;
  return true;
}

bool IntelGen6GraphicsDevice::present_3d(IntelGen6GdImage& image) {
  SurfaceLayout target;
  Gen6PixelKernel k;
  if (!present_layout(present_, &target) || read_gen6_pixel_kernel(copy_binary_.metadata, &k) != Gen6LinkError::None) [[unlikely]]
    return fail(GdFailure::StateRefused, MemStatus::BadArgument);
  const uint32_t sw = image.extent().width, sh = image.extent().height;
  const uint32_t w = sw < present_.width ? sw : present_.width;
  const uint32_t h = sh < present_.height ? sh : present_.height;
  drop_batch();
  bool ok = emit_unit([&](IntelMemCommandWriter& cw) {
    // The binding table: the surface at entry 0, null entries up to the texture base, the image there.
    uint32_t entries[kMaxBindingTableEntries] = {};
    Packet surface = Packet::structure(kSurfaceStateDwords);
    uint32_t null_offset = 0;
    MemStatus st = null_surface(present_.width, present_.height, &surface);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &null_offset);
    if (st != MemStatus::Ok) return st;
    const uint32_t count = k.texture_base + 1u;
    for (uint32_t e = 0; e < count; ++e) entries[e] = null_offset;
    RenderTargetView rt;
    rt.layout = &target;
    rt.address = present_.address;
    st = render_target_surface(rt, &surface);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[0]);
    TextureView tex;
    tex.layout = &image.layout();
    tex.address = image.address();
    tex.levels = 1;
    if (st == MemStatus::Ok) st = texture_surface(tex, &surface);
    if (st == MemStatus::Ok) st = write_surface(state_buffer_, surface, &entries[k.texture_base]);
    RectDraw r;
    if (st == MemStatus::Ok) st = write_binding_table(state_buffer_, ArrayView<const uint32_t>(entries, count), &r.ps_binding_table);
    // Nearest, clamped, level 0: texel (x, y) at the centre of pixel (x, y).
    SamplerDesc sampler;
    sampler.min = sampler.mag = TexelFilter::Nearest;
    sampler.mip = MipFilter::None;
    sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = state::texture_coordinate_mode::kClamp;
    sampler.max_lod = 0;
    if (st == MemStatus::Ok) st = write_samplers(state_buffer_, ArrayView<const SamplerDesc>(&sampler, 1), &r.ps_samplers);
    BlendTarget blend_target;
    BlendDesc blend;
    blend.targets = ArrayView<const BlendTarget>(&blend_target, 1);
    if (st == MemStatus::Ok) st = write_blend(state_buffer_, blend, &r.cc.blend);
    if (st == MemStatus::Ok) st = write_color_calc(state_buffer_, ColorCalcDesc{}, &r.cc.color_calc);
    if (st == MemStatus::Ok) st = write_depth_stencil(state_buffer_, DepthStencilDesc{}, &r.cc.depth_stencil);
    if (st != MemStatus::Ok) return st;
    // The rectangle (0, 0) to (w, h); the coordinate is the pixel position over the image size, per vertex in the order (x1, y1),
    // (x0, y1), (x0, y0).
    const float u1 = static_cast<float>(w) / static_cast<float>(sw), v1 = static_cast<float>(h) / static_cast<float>(sh);
    const RectAttribute coordinate{{{u1, v1, 0.0f, 1.0f}, {0.0f, v1, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}}};
    r.attributes = ArrayView<const RectAttribute>(&coordinate, 1);
    r.width = present_.width;
    r.height = present_.height;
    r.x1 = static_cast<float>(w);
    r.y1 = static_cast<float>(h);
    r.state_address = state_.gpu;
    r.wm.simd8.present = true;
    r.wm.simd8.offset = static_cast<uint32_t>(copy_kernel_.gpu);
    r.wm.simd8.grf_start = k.grf_start;
    r.wm.binding_table_entries = count;
    r.wm.writable_render_target = true;
    r.wm.barycentric_modes = k.barycentric_modes;
    return emit_rect_draw(cw, state_buffer_, urb_, dirty_, engine_.limits(), r, scratch_.gpu);
  });
  // The copy written back before the display reads it (11.9: the flush after the preamble, with a CS stall).
  ok = ok && emit_unit([&](IntelMemCommandWriter& cw) {
    PipeControl flush;
    flush.flags = pc::kRenderTargetCacheFlush | pc::kCsStall;
    return emit_pipe_control_with_preamble(cw, flush, scratch_.gpu);
  });
  if (!ok) [[unlikely]] {
    drop_batch();
    return false;
  }
  return flush_batch();
}

}  // namespace hardware::intel_gen6
