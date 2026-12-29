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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3GraphicsDevice.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen3 {

using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

constexpr uint32_t kBpp = 4;   // every image of this device: B8G8R8A8, R8G8B8A8 or 24-bit depth with 8-bit stencil

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

// 0xAARRGGBB as an R8G8B8A8 image keeps it in memory (bytes R, G, B, A: the little-endian word 0xAABBGGRR), and back (the same swap).
constexpr uint32_t swap_red_blue(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

// graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always) as the function of 11.5 (Always 0, Never 1, ...).
CompareFunc compare_func(graphics::CompareOp op) { return static_cast<CompareFunc>((static_cast<uint32_t>(op) + 1) & 7); }

// graphics::StencilOp (Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap) as the operation of 11.5.
constexpr StencilOp kStencilOps[8] = {StencilOp::Keep, StencilOp::Zero, StencilOp::Replace, StencilOp::IncrementSaturate,
                                      StencilOp::DecrementSaturate, StencilOp::Invert, StencilOp::IncrementWrap, StencilOp::DecrementWrap};
StencilFace stencil_face(const graphics::StencilState& s) {
  StencilFace f;
  f.func = compare_func(s.compare);
  f.fail = kStencilOps[static_cast<uint32_t>(s.fail_op) & 7];
  f.depth_fail = kStencilOps[static_cast<uint32_t>(s.depth_fail_op) & 7];
  f.pass = kStencilOps[static_cast<uint32_t>(s.pass_op) & 7];
  f.reference = s.reference;
  f.test_mask = s.compare_mask;
  f.write_mask = s.write_mask;
  return f;
}

// graphics::BlendFactor as the factor of 11.5 (the first 15 in the same order; the dual-source ones are refused by create_graphics_pipeline).
constexpr BlendFactor kBlendFactors[15] = {
    BlendFactor::Zero,     BlendFactor::One,         BlendFactor::SrcColor,         BlendFactor::InvSrcColor, BlendFactor::SrcAlpha,
    BlendFactor::InvSrcAlpha, BlendFactor::DstColor, BlendFactor::InvDstColor,      BlendFactor::DstAlpha,    BlendFactor::InvDstAlpha,
    BlendFactor::SrcAlphaSaturate, BlendFactor::ConstColor, BlendFactor::InvConstColor, BlendFactor::ConstAlpha, BlendFactor::InvConstAlpha,
};
BlendFactor blend_factor(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 15 ? kBlendFactors[i] : BlendFactor::Zero;
}
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) is numbered as the blend function of 11.5.
BlendFunc blend_func(graphics::BlendOp op) { return static_cast<BlendFunc>(static_cast<uint32_t>(op) <= 4 ? static_cast<uint32_t>(op) : 0u); }

AddressMode address_mode(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return AddressMode::Wrap;
    case graphics::AddressMode::ClampToEdge: return AddressMode::ClampEdge;
    case graphics::AddressMode::MirrorRepeat: return AddressMode::Mirror;
    case graphics::AddressMode::ClampToBorder: return AddressMode::ClampBorder;
    case graphics::AddressMode::MirrorOnce: return AddressMode::MirrorOnce;
  }
  return AddressMode::Wrap;
}

uint32_t border_argb(graphics::BorderColor b) {
  return b == graphics::BorderColor::OpaqueWhite ? 0xFFFFFFFFu : b == graphics::BorderColor::OpaqueBlack ? 0xFF000000u : 0u;
}

// The colour of a clear in the target's channel order (11.12: with the output swizzle the clear colour is packed as the target keeps it).
uint32_t clear_argb(const graphics::Vec4& c, bool rgba) {
  const float rgba_values[4] = {c.x, c.y, c.z, c.w};
  const uint32_t argb = pack_argb(rgba_values);
  return rgba ? swap_red_blue(argb) : argb;
}

TexCoordFormat texcoord_format(uint8_t mask) {
  switch (mask) {
    case kMaskX: return TexCoordFormat::Float1;
    case kMaskXy: return TexCoordFormat::Float2;
    case kMaskXyz: return TexCoordFormat::Float3;
    default: return TexCoordFormat::Float4;   // XYZW, and W alone
  }
}

uint32_t primitive_unit(PrimitiveTopology t) {
  switch (t) {
    case PrimitiveTopology::TriangleList: return 3;
    case PrimitiveTopology::LineList: return 2;
    case PrimitiveTopology::PointList: return 1;
    default: return 0;   // patches and the adjacency lists need stages Gen3 does not have
  }
}

// The element of `hive` that `object` (an interface pointer the caller passed) is, or null: found by comparing each element's interface
// address, so that a pointer that is not one of this device's objects is never cast to the device's type.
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

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "batch failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------------------

class IntelGen3GdBuffer final : public graphics::IBuffer {
 public:
  IntelGen3GdBuffer(IntelGen3GraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~IntelGen3GdBuffer() { device_.release_object(handle_); }
  [[nodiscard]] bool init() { return device_.allocate_object(size_, &handle_, &address_); }
  uint64_t size() const override { return size_; }
  // The object's pages after GEM's set-domain to the CPU (which waits for the GPU to be done with it); execbuffer flushes the CPU's writes.
  ByteView map() override {
    ByteView view;
    if (device_.gem_.set_domain(handle_, gem::kDomainCpu, gem::kDomainCpu) != GemStatus::Ok) [[unlikely]] return ByteView();
    if (device_.gem_.mmap(handle_, 0, size_, 0, &view) != GemStatus::Ok) [[unlikely]] return ByteView();
    return view;
  }
  void unmap() override {}
  // What the CPU reads at submit time (vertices, indices): the pages, after any GPU write finished.
  [[nodiscard]] bool contents(ConstByteView* out) {
    ByteView view;
    if (device_.gem_.set_domain(handle_, gem::kDomainCpu, 0) != GemStatus::Ok || device_.gem_.mmap(handle_, 0, size_, 0, &view) != GemStatus::Ok) [[unlikely]]
      return false;
    *out = ConstByteView(view);
    return true;
  }
  uint64_t address() const { return address_; }

 private:
  IntelGen3GraphicsDevice& device_;
  uint64_t size_;
  uint32_t handle_ = 0;
  uint64_t address_ = 0;
};

class IntelGen3GdImage final : public graphics::IImage {
 public:
  IntelGen3GdImage(IntelGen3GraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~IntelGen3GdImage() { device_.release_object(handle_); }

  // Lays the image out (11.13 for colour images, a plain 24/8 surface for depth) and allocates it. False: a format, size or use this device does
  // not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxTextureLevels) [[unlikely]]
      return false;
    // Several levels: a texture only (a render target is one surface of 11.4).
    if (desc_.mip_levels > 1 && usage != graphics::kImageSampled) [[unlikely]] return false;
    uint64_t bytes = 0;
    if (desc_.format == Format::D32Float) {
      // Depth (and stencil) as 24-bit fixed with 8 bits of stencil (11.4 format 2): drawn into, never sampled, presented or read by the CPU.
      if (usage != graphics::kImageDepthAttachment) [[unlikely]] return false;
      depth_ = true;
      pitch_ = (w * kBpp + 63) & ~63u;
      bytes = uint64_t{pitch_} * h;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
      // 10.4: the blitter copies bytes; the display takes B8G8R8A8 (an R8G8B8A8 image would need its channels swapped on the way).
      if ((usage & graphics::kImagePresent) != 0 && desc_.format != Format::B8G8R8A8Unorm) [[unlikely]] return false;
      rgba_ = desc_.format == Format::R8G8B8A8Unorm;
      TextureDesc t;
      t.kind = TextureKind::Tex2D;
      t.format = rgba_ ? TextureFormat::Abgr8888 : TextureFormat::Argb8888;
      t.width = w;
      t.height = h;
      t.levels = desc_.mip_levels;
      if (texture_layout(device_.chip_, t, &layout_) != Status::Ok) [[unlikely]] return false;
      pitch_ = layout_.pitch;
      bytes = layout_.bytes;
    } else {
      return false;
    }
    bytes_ = bytes;
    return device_.allocate_object(bytes, &handle_, &address_);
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
    uint64_t base = 0;
    if (!image_offset(layout_, pitch_, level, 0, &base)) [[unlikely]] return false;
    List<uint8_t> row(device_.allocator_);
    if (!row.resize(uint64_t{w} * kBpp)) [[unlikely]] return false;
    for (uint32_t y = 0; y < h; ++y) {
      // (pread waits for the GPU's writes to the object and reads the pages as they are)
      if (device_.gem_.pread(handle_, base + uint64_t{y} * pitch_, row.view()) != GemStatus::Ok) [[unlikely]] return false;
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = read_le32(ConstByteView(row.view()), uint64_t{x} * kBpp);
        out[uint64_t{y} * w + x] = rgba_ ? swap_red_blue(v) : v;
      }
    }
    return true;
  }
  bool generate_mipmaps() override {
    if (depth_ || desc_.mip_levels < 2) return false;
    List<uint32_t> upper(device_.allocator_), lower(device_.allocator_);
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

  bool depth() const { return depth_; }
  bool stencil() const { return desc_.stencil; }
  bool rgba() const { return rgba_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t handle() const { return handle_; }
  uint64_t address() const { return address_; }
  uint64_t bytes() const { return bytes_; }
  uint32_t pitch() const { return pitch_; }
  const TextureLayout& layout() const { return layout_; }
  TextureFormat texture_format() const { return rgba_ ? TextureFormat::Abgr8888 : TextureFormat::Argb8888; }
  RenderBuffer render_buffer() const {
    RenderBuffer b;
    b.address = address_;
    b.pitch = pitch_;
    b.bytes = bytes_;
    b.width = desc_.extent.width;
    b.height = desc_.extent.height;
    return b;
  }

 private:
  // `pixels` (rows `pitch` apart) into the rectangle at (x, y) of `level`, row by row through GEM's pwrite (which waits for the GPU first).
  [[nodiscard]] bool write_rows(uint32_t level, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels, uint32_t pitch) {
    uint64_t base = 0;
    if (!image_offset(layout_, pitch_, level, 0, &base)) [[unlikely]] return false;
    List<uint8_t> row(device_.allocator_);
    if (!row.resize(uint64_t{w} * kBpp)) [[unlikely]] return false;
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = pixels[uint64_t{y} * pitch + x];
        write_le32(row.view(), uint64_t{x} * kBpp, rgba_ ? swap_red_blue(v) : v);
      }
      const uint64_t at = base + uint64_t{y0 + y} * pitch_ + uint64_t{x0} * kBpp;
      if (device_.gem_.pwrite(handle_, at, ConstByteView(row.view())) != GemStatus::Ok) [[unlikely]] return false;
    }
    return true;
  }

  IntelGen3GraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, rgba_ = false;
  TextureLayout layout_;
  uint32_t pitch_ = 0;
  uint64_t bytes_ = 0;
  uint32_t handle_ = 0;
  uint64_t address_ = 0;
};

class IntelGen3GdShaderModule final : public graphics::IShaderModule {
 public:
  explicit IntelGen3GdShaderModule(graphics::ShaderStage stage) : stage_(stage) {}
  graphics::ShaderStage stage() const override { return stage_; }

  graphics::ShaderStage stage_;
  graphics::VertexShaderFn vertex = nullptr;
  bool tgsi_gl = false;                       // flat inputs take the last vertex (GL's provoking vertex)
  UniquePointer<CompiledFragment> argb;       // for B8G8R8A8 targets
  UniquePointer<CompiledFragment> rgba;       // for R8G8B8A8 targets (the output swizzle of 11.10)
};

class IntelGen3GdPipeline final : public graphics::IPipeline {
 public:
  IntelGen3GdPipeline(const graphics::GraphicsPipelineDesc& d, const IntelGen3GdShaderModule& v, const IntelGen3GdShaderModule& f)
      : desc(d), vertex(v), fragment(f) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  graphics::GraphicsPipelineDesc desc;
  const IntelGen3GdShaderModule& vertex;
  const IntelGen3GdShaderModule& fragment;
};

// The state of a replay.
struct IntelGen3GraphicsDevice::PassState {
  bool in_pass = false;
  IntelGen3GdImage* color = nullptr;
  IntelGen3GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  const IntelGen3GdPipeline* pipeline = nullptr;
  IntelGen3GdBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  IntelGen3GdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint8_t constants[kGdPushConstantBytes] = {};   // the push constants (zero past what was pushed)
  struct Texture {
    IntelGen3GdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  // Mapped for the draw being replayed.
  ConstByteView vertex_bytes, index_bytes;
};

// --- Device ---------------------------------------------------------------------------------------------------------------------------------------

IntelGen3GraphicsDevice::IntelGen3GraphicsDevice(allocators::IAllocator& allocator, IntelGen3Gem& gem, const GdLimits& limits)
    : allocator_(allocator),
      gem_(gem),
      chip_(gem.device().chip()),
      batch_dwords_(limits.batch_bytes >= 256 && limits.batch_bytes <= kGdBatchBytes * 16 && limits.batch_bytes % 8 == 0 ? limits.batch_bytes / 4
                                                                                                                         : kGdBatchBytes / 4),
      batch_(allocator),
      exec_(allocator),
      emitter_(gem.device().chip()),
      shaded_(allocator),
      packed_(allocator),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recorders_(allocator) {}

IntelGen3GraphicsDevice::~IntelGen3GraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_object(batch_handle_);
}

bool IntelGen3GraphicsDevice::initialize() {
  if (ready_) return true;
  if (!chip_.gen3()) [[unlikely]] return false;   // Gen2's blend stages cannot run TGSI programs (the status file)
  if (!batch_.resize(batch_dwords_) || !exec_.reserve(2 + kGdTextureUnits) || !shaded_.resize(uint64_t{kGdChunkPrimitives} * 3)) [[unlikely]]
    return false;
  // The clear program (11.12 clears bypass the program, but the state emitted around them needs one): the colour of constant 0.
  FragmentProgramBuilder b;
  (void)b.set_constant(0, 0.0f, 0.0f, 0.0f, 0.0f);
  (void)b.alu(AluOp::Mov, Reg{RegType::OC, 0}, kMaskAll, false, src(Reg{RegType::Const, 0}));
  const char* message = nullptr;
  if (b.finish(&clear_program_, &message) != Status::Ok) [[unlikely]] return false;
  // (the batch object is made by the first batch: a device nobody draws with holds no GEM object)
  reset_batch();
  ready_ = true;
  return true;
}

Status IntelGen3GraphicsDevice::set_present_surface(const PresentSurface& surface) {
  BlitSurface s;
  s.address = surface.address;
  s.pitch = surface.pitch;
  s.bytes = surface.bytes;
  s.depth = BlitDepth::Bpp32;
  s.tiling = surface.tiling;
  s.fenced = surface.fenced;
  if (surface.width == 0 || surface.height == 0 || surface.width > 0x7FFF || surface.height > 0x7FFF) [[unlikely]] return Status::BadArgument;
  if (uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp || uint64_t{surface.pitch} * (surface.height - 1) + uint64_t{surface.width} * kBpp > surface.bytes) [[unlikely]]
    return Status::BadArgument;
  const Status st = blit_check_surface(chip_, s);
  if (st != Status::Ok) [[unlikely]] return st;
  present_ = surface;
  present_valid_ = true;
  return Status::Ok;
}

graphics::DeviceInfo IntelGen3GraphicsDevice::info() const {
  graphics::DeviceInfo i{"Intel Gen3 graphics", graphics::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  i.max_push_constant_bytes = kGdPushConstantBytes;
  i.features = graphics::kFeatureBlendState | graphics::kFeatureLines | graphics::kFeatureAddressModes;
  i.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = 1;
  i.limits.vertex_buffers = 1;
  i.limits.stencil = true;
  i.blend_constant = true;
  return i;
}

bool IntelGen3GraphicsDevice::allocate_object(uint64_t bytes, uint32_t* handle, uint64_t* address) {
  *handle = 0;
  *address = 0;
  uint32_t h = 0;
  if (gem_.create(bytes, &h) != GemStatus::Ok) [[unlikely]] return false;
  uint64_t at = 0;
  // 9.6: render targets and textures need GGTT addresses below 512 MiB (MS2 28:2); the mappable part of the GGTT is always below that.
  if (gem_.pin(h, true, &at) != GemStatus::Ok || at >= (uint64_t{1} << 29)) [[unlikely]] {
    if (at) gem_.unpin(h);
    (void)gem_.close(h);
    return false;
  }
  *handle = h;
  *address = at;
  return true;
}

void IntelGen3GraphicsDevice::release_object(uint32_t handle) {
  if (handle == 0) return;
  gem_.unpin(handle);
  (void)gem_.close(handle);   // (GEM frees the object when the GPU is done with it)
}

uint64_t IntelGen3GraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const IntelGen3GdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t IntelGen3GraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const IntelGen3GdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}

graphics::IBuffer* IntelGen3GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex;
  if (!ready_ || size == 0 || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  IntelGen3GdBuffer* b = buffers_.emplace(*this, size);
  if (!b) [[unlikely]] return nullptr;
  if (!b->init()) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}
void IntelGen3GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (IntelGen3GdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* IntelGen3GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelGen3GdImage* i = images_.emplace(*this, desc);
  if (!i) [[unlikely]] return nullptr;
  if (!i->init()) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}
void IntelGen3GraphicsDevice::destroy_image(graphics::IImage* image) {
  if (IntelGen3GdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* IntelGen3GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (desc.writes_point_size || desc.sample_shading || desc.writes_coverage || desc.rasterizer_ordered || desc.sampler_constants) [[unlikely]] {
    message_ = "the module needs a feature this device does not offer";
    return nullptr;
  }
  if (desc.stage == graphics::ShaderStage::Vertex) {
    // 11.7: no vertex hardware; the vertex stage is a native function run on the CPU.
    if (!desc.vertex_function) [[unlikely]] {
      message_ = "a vertex module needs a vertex function (Gen3 transforms vertices on the CPU)";
      return nullptr;
    }
    IntelGen3GdShaderModule* m = modules_.emplace(desc.stage);
    if (!m) [[unlikely]] return nullptr;
    m->vertex = desc.vertex_function;
    return m;
  }
  if (desc.stage != graphics::ShaderStage::Fragment || !desc.tgsi) [[unlikely]] {
    message_ = "only vertex functions and TGSI fragment shaders are taken";
    return nullptr;
  }
  UniquePointer<gcn::TgsiShader> parsed = UniquePointer<gcn::TgsiShader>::make(allocator_, allocator_);
  UniquePointer<CompiledFragment> argb = UniquePointer<CompiledFragment>::make(allocator_);
  UniquePointer<CompiledFragment> rgba = UniquePointer<CompiledFragment>::make(allocator_);
  if (!parsed || !argb || !rgba) [[unlikely]] return nullptr;
  uint32_t line = 0;
  const char* message = nullptr;
  if (!gcn::parse_tgsi(allocator_, StringView(desc.tgsi), parsed.get(), &message, &line) || !parsed->fragment) [[unlikely]] {
    message_ = message && *message ? message : "not a fragment shader";
    return nullptr;
  }
  FragmentCompileOptions options;
  CompiledFragment* const outputs[2] = {argb.get(), rgba.get()};
  for (CompiledFragment* out : outputs) {
    message = nullptr;
    if (compile_fragment(allocator_, *parsed, options, out, &message, &line) != gpu::ShaderError::None) [[unlikely]] {
      message_ = message && *message ? message : "the fragment program does not fit the hardware";
      return nullptr;
    }
    options.swizzle = OutputSwizzle::Rgba;   // (the second for R8G8B8A8 targets)
  }
  IntelGen3GdShaderModule* m = modules_.emplace(desc.stage);
  if (!m) [[unlikely]] return nullptr;
  m->tgsi_gl = desc.tgsi_gl;
  m->argb = static_cast<UniquePointer<CompiledFragment>&&>(argb);
  m->rgba = static_cast<UniquePointer<CompiledFragment>&&>(rgba);
  return m;
}
void IntelGen3GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (IntelGen3GdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* IntelGen3GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const IntelGen3GdShaderModule* v = owned(modules_, d.vertex_shader);
  const IntelGen3GdShaderModule* f = owned(modules_, d.fragment_shader);
  if (!v || !f || v->stage_ != graphics::ShaderStage::Vertex || f->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] {
    message_ = "a pipeline needs a vertex and a fragment module of this device";
    return nullptr;
  }
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0) [[unlikely]] {
    message_ = "Gen3 has no geometry or tessellation stage";
    return nullptr;
  }
  if (d.attribute_count > graphics::kMaxVertexAttributes || d.varying_count > kGdVaryings || d.texture_count > kGdTextureUnits ||
      d.color_target_count > 1) [[unlikely]] {
    message_ = "beyond the device's limits";
    return nullptr;
  }
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    if (a.location >= graphics::kMaxVertexAttributes || a.slot != 0 || static_cast<uint32_t>(a.format) > static_cast<uint32_t>(graphics::VertexFormat::Float4)) [[unlikely]] {
      message_ = "vertex attributes are floats from vertex buffer 0";
      return nullptr;
    }
  }
  if (d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "Gen3 has no dual-source blending";
    return nullptr;
  }
  // The program's inputs: GENERIC[n] is varying n, POSITION and FACE come from the vertex pipeline, nothing else has a source.
  const CompiledFragment& c = *f->argb;
  for (uint32_t i = 0; i < c.input_count; ++i) {
    const FragmentInput& in = c.inputs[i];
    if (in.t == kNoTRegister) continue;
    const bool generic = in.semantic == gcn::TgsiSemantic::Generic && in.semantic_index < d.varying_count;
    const bool own = in.semantic == gcn::TgsiSemantic::Position || in.semantic == gcn::TgsiSemantic::Face;
    if ((!generic && !own) || in.t >= kTexCoordSets) [[unlikely]] {
      message_ = "a fragment input is not a varying of the pipeline (GENERIC[n] below varying_count), POSITION or FACE";
      return nullptr;
    }
  }
  for (uint32_t s = 0; s < kGdTextureUnits; ++s) {
    if ((c.samplers_used & (1u << s)) == 0) continue;
    if (s >= d.texture_count || c.sampler_type[s] != SamplerType::Tex2D) [[unlikely]] {
      message_ = "the program samples a unit past texture_count, or a cube or volume (the device makes 2D images only)";
      return nullptr;
    }
  }
  IntelGen3GdPipeline* p = pipelines_.emplace(d, *v, *f);
  return p;
}
void IntelGen3GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (IntelGen3GdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen3GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void IntelGen3GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (IntelGen3GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Batches --------------------------------------------------------------------------------------------------------------------------------------

void IntelGen3GraphicsDevice::reset_batch() {
  // Two dwords stay free for MI_BATCH_BUFFER_END and its padding (10.3).
  writer_ = intel_mem::IntelMemCommandWriter(batch_.view().first(batch_dwords_ - 2));
  exec_.clear();
  emitter_.invalidate();   // a new batch cannot know what the engine holds (17: any client may have run in between)
}

bool IntelGen3GraphicsDevice::use_object(uint32_t handle, bool write) {
  for (GemExecObject& o : exec_) {
    if (o.handle != handle) continue;
    if (write) o.flags |= gem::kObjectWrite;
    return true;
  }
  GemExecObject o;
  o.handle = handle;
  o.flags = write ? gem::kObjectWrite : 0;
  return exec_.push_back(o) || fail(GdFailure::OutOfMemory);
}

bool IntelGen3GraphicsDevice::flush_batch() {
  uint64_t n = writer_.count();
  if (n == 0) return true;
  if (!writer_.ok()) [[unlikely]] {
    reset_batch();
    return fail(GdFailure::StateRefused);
  }
  batch_[n++] = mi::kMiBatchBufferEnd;
  if (n & 1) batch_[n++] = mi::kMiNoop;
  if (batch_handle_ == 0 && !allocate_object(uint64_t{batch_dwords_} * 4, &batch_handle_, &batch_address_)) [[unlikely]] {
    reset_batch();
    return fail(GdFailure::OutOfMemory);
  }
  GemExecObject batch;
  batch.handle = batch_handle_;
  const bool listed = exec_.push_back(batch);
  const GemStatus written = gem_.pwrite(batch_handle_, 0, words_as_bytes(ArrayView<const uint32_t>(batch_.view().first(n))));
  GemStatus run = GemStatus::NoMemory;
  if (listed && written == GemStatus::Ok) {
    GemExecParams p;
    p.batch_len = static_cast<uint32_t>(n * 4);
    run = gem_.execbuffer(exec_.view(), p);
  }
  reset_batch();
  if (!listed) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (written != GemStatus::Ok || run != GemStatus::Ok) [[unlikely]] return fail(run == GemStatus::Io ? GdFailure::BatchFailed : GdFailure::SubmitRefused);
  ++batches_;
  // The batch object is written again by the next batch: wait for this one.
  int64_t timeout = kGdWaitNs;
  if (gem_.wait(batch_handle_, 0, &timeout) != GemStatus::Ok) [[unlikely]] return fail(GdFailure::BatchFailed);
  return true;
}

bool IntelGen3GraphicsDevice::emit_state(const RenderState& state) {
  Status st = emitter_.emit(writer_, state);
  if (st == Status::NoSpace) {
    if (!flush_batch()) [[unlikely]] return false;
    st = emitter_.emit(writer_, state);
  }
  return st == Status::Ok || fail(GdFailure::StateRefused);
}

// --- Replay ---------------------------------------------------------------------------------------------------------------------------------------

bool IntelGen3GraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen3GdImage* color = owned(images_, pass.color);
  IntelGen3GdImage* depth = owned(images_, pass.depth);
  if ((pass.color && !color) || (pass.depth && !depth) || (!color && !depth) || pass.extra_colors[0]) [[unlikely]] return fail(GdFailure::BadPass);
  // One level and one layer per image (kFeature2MipmappedLayers is not offered).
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
  return clear_pass(s, pass);
}

bool IntelGen3GraphicsDevice::clear_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  ClearRequest q;
  q.color = s.color && pass.clear_color;
  q.depth = s.depth && pass.clear_depth;
  q.stencil = s.depth && s.depth->stencil() && pass.clear_stencil;
  if (!q.color && !q.depth && !q.stencil) return true;
  const graphics::Vec4& c = pass.clear_color_value;
  q.color_argb = clear_argb(c, s.color && s.color->rgba());
  const float z = pass.clear_depth_value;
  q.depth_value = z >= 0.0f ? (z <= 1.0f ? z : 1.0f) : 0.0f;   // (a NaN takes 0)
  q.stencil_value = pass.clear_stencil_value;
  q.x2 = s.width;
  q.y2 = s.height;
  // The state around the clear (11.12: the buffer packets and the drawing rectangle must be current).
  RenderState& st = state_;
  st = RenderState();
  st.vertex.position = PositionFormat::Xy;
  st.has_color = s.color != nullptr;
  if (s.color) st.color = s.color->render_buffer();
  st.has_depth = s.depth != nullptr;
  if (s.depth) st.depth = s.depth->render_buffer();
  st.program = &clear_program_;
  st.rect.xmax = s.width - 1;
  st.rect.ymax = s.height - 1;
  if ((s.color && !use_object(s.color->handle(), true)) || (s.depth && !use_object(s.depth->handle(), true))) [[unlikely]] return false;
  if (!emit_state(st)) [[unlikely]] return false;
  // A stencil plane the pass does not clear keeps its contents (the clear of the depth then writes depth alone).
  const bool keep_stencil = s.depth && s.depth->stencil() && !q.stencil;
  Status r = emitter_.clear(writer_, q, keep_stencil);
  if (r == Status::NoSpace) {
    if (!flush_batch()) [[unlikely]] return false;
    if ((s.color && !use_object(s.color->handle(), true)) || (s.depth && !use_object(s.depth->handle(), true))) [[unlikely]] return false;
    if (!emit_state(st)) [[unlikely]] return false;
    r = emitter_.clear(writer_, q, keep_stencil);
  }
  return r == Status::Ok || fail(GdFailure::StateRefused);
}

bool IntelGen3GraphicsDevice::build_state(PassState& s, RenderState* out) {
  const IntelGen3GdPipeline& p = *s.pipeline;
  const graphics::GraphicsPipelineDesc& d = p.desc;
  const bool rgba = s.color && s.color->rgba();
  const CompiledFragment& c = rgba ? *p.fragment.rgba : *p.fragment.argb;
  RenderState& st = *out;
  st = RenderState();

  // The program with its constants (11.10).
  draw_program_ = c.program;
  uint32_t rows[kGdPushConstantBytes / 4];
  const ConstByteView pushed(s.constants, kGdPushConstantBytes);
  for (uint32_t i = 0; i < kGdPushConstantBytes / 4; ++i) rows[i] = read_le32(pushed, uint64_t{i} * 4);
  if (fill_fragment_constants(c, ArrayView<const uint32_t>(rows, kGdPushConstantBytes / 4), &draw_program_) != Status::Ok) [[unlikely]]
    return fail(GdFailure::BadDraw);
  st.program = &draw_program_;

  // 11.7 vertex format: the position with 1/w, then the coordinate sets the program reads.
  st.vertex.position = PositionFormat::Xyzw;
  for (uint32_t i = 0; i < c.input_count; ++i) {
    const FragmentInput& in = c.inputs[i];
    if (in.t == kNoTRegister || in.t >= kTexCoordSets) continue;
    st.vertex.texcoords[in.t] = texcoord_format(in.mask);
    if (in.semantic == gcn::TgsiSemantic::Position) st.texcoord_flags[in.t].no_perspective = true;   // window coordinates are linear on screen
  }

  // S4: culling by the winding seen on the target (row 0 at the top).
  const bool front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  st.raster.cull = cull_mode_for(d.cull_mode == graphics::CullMode::Front, d.cull_mode == graphics::CullMode::Back, front_ccw);

  // S5 / S6: tests, blending, write masks.
  PixelState& px = st.pixel;
  px.color_write = s.color != nullptr;
  px.provoking_vertex = 0;
  if (s.depth) {
    px.depth_test = d.depth_test;
    px.depth_func = compare_func(d.depth_compare);
    px.depth_write = d.depth_test && d.depth_write;   // (OpenGL and Direct3D: no depth write without the test)
    if (d.stencil.enable) {
      if (!s.depth->stencil()) [[unlikely]] return fail(GdFailure::BadDraw);   // the stencil test needs a stencil plane
      px.stencil_test = true;
      px.stencil_write = true;
      px.front = stencil_face(d.stencil);
      st.back = px.front;   // one state for both faces (two-sided stencil is off)
    }
  } else if (d.stencil.enable) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  const graphics::BlendState& b = d.blend;
  uint8_t write_mask = 0xF;
  if (b.custom) {
    write_mask = b.write_mask;
    if (b.enable) {
      px.blend = true;
      px.blend_func = blend_func(b.color_op);
      px.src_factor = blend_factor(b.src_color);
      px.dst_factor = blend_factor(b.dst_color);
      const bool same = b.alpha_op == b.color_op && b.src_alpha == b.src_color && b.dst_alpha == b.dst_color;
      st.alpha.enable = !same;
      st.alpha.func = blend_func(b.alpha_op);
      st.alpha.src = blend_factor(b.src_alpha);
      st.alpha.dst = blend_factor(b.dst_alpha);
      const float constant[4] = {b.constant[0], b.constant[1], b.constant[2], b.constant[3]};
      st.blend_color = pack_argb(constant);
    }
  } else if (d.alpha_blend) {
    px.blend = true;
    px.src_factor = BlendFactor::SrcAlpha;
    px.dst_factor = BlendFactor::InvSrcAlpha;
  }
  px.write_disable_red = (write_mask & 1) == 0;
  px.write_disable_green = (write_mask & 2) == 0;
  px.write_disable_blue = (write_mask & 4) == 0;
  px.write_disable_alpha = (write_mask & 8) == 0;
  if (rgba) adapt_to_target(TargetOrder::Rgba, &px, &st.alpha, &st.blend_color);

  // Static state.
  st.has_color = s.color != nullptr;
  if (s.color) st.color = s.color->render_buffer();
  st.has_depth = s.depth != nullptr;
  if (s.depth) st.depth = s.depth->render_buffer();
  st.rect.xmax = s.width - 1;
  st.rect.ymax = s.height - 1;

  // The scissor (always on: the rectangle is the target without one). The caller skips the draw when it is empty.
  int64_t x0 = 0, y0 = 0, x1 = s.width, y1 = s.height;
  if (s.has_scissor) {
    x0 = s.scissor.x > 0 ? s.scissor.x : 0;
    y0 = s.scissor.y > 0 ? s.scissor.y : 0;
    const int64_t ex = int64_t{s.scissor.x} + s.scissor.width, ey = int64_t{s.scissor.y} + s.scissor.height;
    x1 = ex < x1 ? ex : x1;
    y1 = ey < y1 ? ey : y1;
  }
  if (x1 <= x0 || y1 <= y0) {
    st.scissor = false;   // (marks the empty scissor for draw())
    st.scissor_xmax = 0;
    return true;
  }
  st.scissor = true;
  st.scissor_xmin = static_cast<uint32_t>(x0);
  st.scissor_ymin = static_cast<uint32_t>(y0);
  st.scissor_xmax = static_cast<uint32_t>(x1 - 1);
  st.scissor_ymax = static_cast<uint32_t>(y1 - 1);

  // Maps and samplers (11.8, 11.9): unit s reads map s.
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
    if ((c.samplers_used & (1u << u)) == 0) continue;
    IntelGen3GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& g = s.textures[u].sampler;
    SamplerDesc h;
    h.unit = u;
    // (min/max reduction and texel coordinates are not offered: kFeature2SamplerState is clear)
    if (g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized) [[unlikely]] return fail(GdFailure::TextureRefused);
    h.min = g.filter == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    h.mag = graphics::magnification_filter(g) == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    h.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    h.lod_bias = g.lod_bias;
    h.min_lod = g.min_lod;
    h.max_lod = g.max_lod;
    h.wrap_u = address_mode(g.address_u);
    h.wrap_v = address_mode(g.address_v);
    h.wrap_w = AddressMode::ClampEdge;
    if (g.custom_border) {
      const graphics::Vec4 b = graphics::sampler_border_value(g);
      const float rgba_values[4] = {b.x, b.y, b.z, b.w};
      h.border_argb = pack_argb(rgba_values);
    } else {
      h.border_argb = border_argb(g.border);
    }
    // (an R8G8B8A8 map is ABGR8888: the sampler swaps the channels of its texels, and the border colour is given as ARGB either way)
    h.first_level = 0;
    h.last_level = image->mip_levels() - 1;
    SamplerWords& sw = st.samplers[st.sampler_count];
    if (sampler_words(h, image->texture_format(), &sw) != Status::Ok) [[unlikely]] return fail(GdFailure::TextureRefused);
    MapState& m = st.maps[st.map_count];
    m.slot = u;
    m.address = image->address();
    m.bytes = image->bytes();
    m.layout = &image->layout();
    m.pitch = image->pitch();
    m.max_lod = map_max_lod(h.mip != MipFilter::None, sw.maxlod16, h.first_level, h.last_level);
    ++st.sampler_count;
    ++st.map_count;
  }
  return true;
}

bool IntelGen3GraphicsDevice::fetch_vertex(PassState& s, uint32_t vertex, ClipVertex* out) {
  const graphics::GraphicsPipelineDesc& d = s.pipeline->desc;
  graphics::Vec4 attributes[graphics::kMaxVertexAttributes];
  for (graphics::Vec4& a : attributes) a = {0, 0, 0, 1};
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    const uint32_t components = static_cast<uint32_t>(a.format) + 1;   // Float1 .. Float4 (create_graphics_pipeline took no other)
    // The attribute's bytes: offset + vertex * stride + attribute offset, all inside the buffer (checked without wrapping).
    const uint64_t at = s.vertex_offset + uint64_t{vertex} * d.vertex_stride + a.offset;
    if (at < s.vertex_offset || at > s.vertex_bytes.size() || s.vertex_bytes.size() - at < uint64_t{components} * 4) [[unlikely]]
      return fail(GdFailure::BadDraw);
    float v[4] = {0, 0, 0, 1};
    for (uint32_t k = 0; k < components; ++k) v[k] = __builtin_bit_cast(float, read_le32(s.vertex_bytes, at + uint64_t{k} * 4));
    attributes[a.location] = {v[0], v[1], v[2], v[3]};
  }
  graphics::ShaderIo io;
  s.pipeline->vertex.vertex(attributes, s.constants, &io);
  for (uint32_t k = 0; k < 4; ++k) out->position[k] = (&io.position.x)[k];
  const uint32_t n = d.varying_count < kMaxVaryings ? d.varying_count : kMaxVaryings;
  for (uint32_t i = 0; i < n; ++i) {
    out->attributes[i][0] = io.varying[i].x;
    out->attributes[i][1] = io.varying[i].y;
    out->attributes[i][2] = io.varying[i].z;
    out->attributes[i][3] = io.varying[i].w;
  }
  return true;
}

bool IntelGen3GraphicsDevice::emit_primitives(PassState& s, const RenderState& state, PrimitiveType type, uint32_t unit, ArrayView<const uint32_t> words,
                                              uint32_t vertex_dwords) {
  const uint64_t total = words.size() / vertex_dwords;
  uint64_t done = 0;
  while (done < total) {
    // The objects of the draw go into every batch it reaches.
    if ((s.color && !use_object(s.color->handle(), true)) || (s.depth && !use_object(s.depth->handle(), true))) [[unlikely]] return false;
    for (uint32_t m = 0; m < state.map_count; ++m)
      if (!use_object(s.textures[state.maps[m].slot].image->handle(), false)) [[unlikely]] return false;
    const bool fresh = writer_.count() == 0;
    if (!emit_state(state)) [[unlikely]] return false;
    // Whole primitives that fit after the header (11.11 inline form: bits 17:0 hold total dwords - 2).
    const uint64_t room = writer_.capacity() - writer_.count();
    const uint64_t fit = room > 1 ? (room - 1) / vertex_dwords / unit * unit : 0;
    const uint64_t n = total - done < fit ? total - done : fit;
    if (n == 0) {
      if (fresh) [[unlikely]] return fail(GdFailure::StateRefused);   // not one primitive fits in an empty batch after the state
      if (!flush_batch()) [[unlikely]] return false;
      continue;
    }
    if (emit_inline_primitive(writer_, type, vertex_dwords, words.subview(done * vertex_dwords, n * vertex_dwords)) != Status::Ok) [[unlikely]]
      return fail(GdFailure::StateRefused);
    done += n;
  }
  return true;
}

bool IntelGen3GraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const graphics::GraphicsPipelineDesc& d = s.pipeline->desc;
  const uint32_t unit = primitive_unit(s.topology);
  if (unit == 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);   // (kFeatureInstancing is not offered)
  const uint64_t primitives = c.instance_count == 0 ? 0 : c.count / unit;   // (an incomplete last primitive is not drawn)
  if (primitives == 0) return true;
  if (!build_state(s, &state_)) [[unlikely]] return false;
  const RenderState& st = state_;
  if (!st.scissor) return true;   // an empty scissor: nothing is drawn
  for (uint32_t u = 0; u < d.texture_count; ++u)
    if (!s.textures[u].image) [[unlikely]] return fail(GdFailure::TextureRefused);   // every unit of the pipeline is bound before a draw

  // The vertices the draw reads, and its indices.
  s.vertex_bytes = ConstByteView();
  s.index_bytes = ConstByteView();
  if (d.attribute_count > 0 && (!s.vertex_buffer || !s.vertex_buffer->contents(&s.vertex_bytes))) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t index_bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
  if (indexed) {
    if (!s.index_buffer || !s.index_buffer->contents(&s.index_bytes)) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t first = s.index_offset + uint64_t{c.first} * index_bytes, bytes = uint64_t{c.count} * index_bytes;
    if (first < s.index_offset || first > s.index_bytes.size() || s.index_bytes.size() - first < bytes) [[unlikely]] return fail(GdFailure::BadDraw);
  }

  // The vertex pipeline (11.7): the viewport, the coordinate sets and where they come from.
  VertexSetup v;
  v.format = st.vertex;
  const graphics::Viewport vp = s.has_viewport ? s.viewport : graphics::Viewport{0, 0, static_cast<float>(s.width), static_cast<float>(s.height), 0, 1};
  v.viewport = Viewport{vp.x, vp.y, vp.width, vp.height, vp.min_depth, vp.max_depth};
  v.target_width = s.width;
  v.target_height = s.height;
  v.y_up = false;               // the interface's clip space is Vulkan's: +Y down
  v.depth_zero_to_one = true;   // and z from 0 to w
  v.front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  v.provoking_last = s.pipeline->fragment.tgsi_gl;
  const CompiledFragment& cf = *s.pipeline->fragment.argb;   // (both variants have the same inputs)
  for (uint32_t i = 0; i < cf.input_count; ++i) {
    const FragmentInput& in = cf.inputs[i];
    if (in.t == kNoTRegister || in.t >= kTexCoordSets) continue;
    if (in.semantic == gcn::TgsiSemantic::Position) {
      v.window_position_set = static_cast<int8_t>(in.t);
    } else if (in.semantic == gcn::TgsiSemantic::Face) {
      v.face_set = static_cast<int8_t>(in.t);
    } else {
      v.texcoord[in.t] = static_cast<int8_t>(in.semantic_index);
      if (in.flat) v.flat |= static_cast<uint16_t>(1u << in.semantic_index);
    }
  }
  if (!vertices_.configure(v)) [[unlikely]] return fail(GdFailure::BadDraw);   // (an empty viewport, among others)
  const uint32_t vertex_dwords = vertices_.vertex_dwords();
  const PrimitiveType type = unit == 3 ? PrimitiveType::TriangleList : unit == 2 ? PrimitiveType::LineList : PrimitiveType::PointList;
  const uint64_t room = vertices_.max_output_dwords(kGdChunkPrimitives);
  if (packed_.count() < room && !packed_.resize(room)) [[unlikely]] return fail(GdFailure::OutOfMemory);

  for (uint64_t p = 0; p < primitives; p += kGdChunkPrimitives) {
    const uint32_t count = static_cast<uint32_t>(primitives - p < kGdChunkPrimitives ? primitives - p : kGdChunkPrimitives);
    const uint32_t chunk_vertices = count * unit;
    for (uint32_t k = 0; k < chunk_vertices; ++k) {
      const uint64_t i = p * unit + k;   // the draw's vertex number
      uint32_t vertex = 0;
      if (indexed) {
        const uint64_t at = s.index_offset + (uint64_t{c.first} + i) * index_bytes;
        const uint32_t index = index_bytes == 4 ? read_le32(s.index_bytes, at) : uint32_t(s.index_bytes[at]) | uint32_t(s.index_bytes[at + 1]) << 8;
        const int64_t shifted = int64_t{index} + c.vertex_offset;
        if (shifted < 0 || shifted > 0xFFFFFFFFll) [[unlikely]] return fail(GdFailure::BadDraw);
        vertex = static_cast<uint32_t>(shifted);
      } else {
        const uint64_t n = uint64_t{c.first} + i;
        if (n > 0xFFFFFFFFull) [[unlikely]] return fail(GdFailure::BadDraw);
        vertex = static_cast<uint32_t>(n);
      }
      if (!fetch_vertex(s, vertex, &shaded_[k])) [[unlikely]] return false;
    }
    const ArrayView<const ClipVertex> shaded(shaded_.view().first(chunk_vertices));
    uint32_t out_vertices = 0;
    Status r = Status::Ok;
    if (unit == 3) r = vertices_.triangles(shaded, ArrayView<const uint16_t>(), packed_.view(), &out_vertices);
    else if (unit == 2) r = vertices_.lines(shaded, ArrayView<const uint16_t>(), packed_.view(), &out_vertices);
    else r = vertices_.points(shaded, packed_.view(), &out_vertices);
    if (r != Status::Ok) [[unlikely]] return fail(GdFailure::BadDraw);   // (a position that is not finite)
    if (out_vertices == 0) continue;   // all of it clipped or culled away
    const ArrayView<const uint32_t> words(packed_.view().first(uint64_t{out_vertices} * vertex_dwords));
    if (!emit_primitives(s, st, type, unit, words, vertex_dwords)) [[unlikely]] return false;
  }
  return true;
}

bool IntelGen3GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  IntelGen3GdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  reset_batch();
  const ConstByteView constants = recorder->constants();
  bool ok = true;
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: ok = begin_pass(s, c.pass); break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] ok = fail(GdFailure::BadPass);
        s.in_pass = false;
        s.color = s.depth = nullptr;
        break;
      case RecordedCommandType::BindPipeline: {
        const IntelGen3GdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelGen3GdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit != 0 || (c.buffer && !b)) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.vertex_buffer = b;
        s.vertex_offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelGen3GdBuffer* b = owned(buffers_, c.buffer);
        if (c.buffer && !b) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.index_buffer = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed) || pushed.size() > kGdPushConstantBytes) [[unlikely]] {
          ok = fail(GdFailure::NotRecorded);
          break;
        }
        for (uint64_t i = 0; i < kGdPushConstantBytes; ++i) s.constants[i] = i < pushed.size() ? pushed[i] : 0;
        break;
      }
      case RecordedCommandType::BindTexture: {
        IntelGen3GdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        if (s.in_pass && (image == s.color || image == s.depth)) [[unlikely]] {
          ok = fail(GdFailure::BadPass);
          break;
        }
        // (kFeature2MipmappedLayers is not offered: a view binds the whole image)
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
        // Queries, compute, resolves, copies and the other optional commands: none of their feature bits is offered.
        ok = fail(GdFailure::Unsupported);
        break;
    }
    if (!ok) [[unlikely]] {
      reset_batch();   // the half-written batch is dropped: what was run before stays done
      return false;
    }
  }
  if (s.in_pass) [[unlikely]] {
    reset_batch();
    return fail(GdFailure::BadPass);   // a pass that never ended is not run
  }
  return flush_batch();
}

bool IntelGen3GraphicsDevice::present(graphics::IImage* image) {
  IntelGen3GdImage* i = owned(images_, image);
  if (!ready_ || !present_valid_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth() || i->rgba()) [[unlikely]] return false;
  BlitSurface src;
  src.address = i->address();
  src.pitch = i->pitch();
  src.bytes = i->bytes();
  src.depth = BlitDepth::Bpp32;
  BlitSurface dst;
  dst.address = present_.address;
  dst.pitch = present_.pitch;
  dst.bytes = present_.bytes;
  dst.depth = BlitDepth::Bpp32;
  dst.tiling = present_.tiling;
  dst.fenced = present_.fenced;
  const graphics::Extent2D e = i->extent();
  BlitRect r;
  r.x2 = e.width < present_.width ? e.width : present_.width;
  r.y2 = e.height < present_.height ? e.height : present_.height;
  reset_batch();
  if (!use_object(i->handle(), false) || emit_xy_src_copy_blt(chip_, writer_, dst, r, src, 0, 0) != Status::Ok) [[unlikely]] {
    reset_batch();
    return false;
  }
  failure_ = GdFailure::None;
  return flush_batch();
}

}  // namespace hardware::intel_gen3
