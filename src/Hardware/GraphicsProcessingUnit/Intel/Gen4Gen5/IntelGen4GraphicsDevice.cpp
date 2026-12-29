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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4GraphicsDevice.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"

namespace hardware::intel_gen4 {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t kBpp = 4;   // every colour image (B8G8R8A8, R8G8B8A8) and the D32 depth image
constexpr uint32_t kConstantRows = kGdPushConstantBytes / 16;

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

// 0xAARRGGBB as an R8G8B8A8 image keeps it (bytes R, G, B, A: the little-endian word 0xAABBGGRR), and back (the same swap).
constexpr uint32_t swap_red_blue(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

// graphics::CompareOp (Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always) as 3D_Compare_Function (Always 0, Never 1,
// Less 2, ...): one more, modulo 8.
constexpr uint32_t compare_function(graphics::CompareOp op) { return (static_cast<uint32_t>(op) + 1u) & 7u; }

// graphics::BlendFactor as 3D_Color_Buffer_Blend_Factor (the dual-source factors are refused by create_graphics_pipeline).
namespace bf = enums::ColorBufferBlendFactor3d;
constexpr uint32_t kBlendFactors[15] = {
    bf::kZero,     bf::kOne,         bf::kSrcColor,         bf::kInvSrcColor, bf::kSrcAlpha,       bf::kInvSrcAlpha,  bf::kDstColor,     bf::kInvDstColor,
    bf::kDstAlpha, bf::kInvDstAlpha, bf::kSrcAlphaSaturate, bf::kConstColor,  bf::kInvConstColor, bf::kConstAlpha,   bf::kInvConstAlpha,
};
uint32_t blend_factor(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return i < 15 ? kBlendFactors[i] : bf::kZero;
}
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) is numbered as 3D_Color_Buffer_Blend_Function.
uint32_t blend_function(graphics::BlendOp op) { return static_cast<uint32_t>(op) <= 4 ? static_cast<uint32_t>(op) : 0u; }

TexWrap tex_wrap(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return TexWrap::Repeat;
    case graphics::AddressMode::ClampToEdge: return TexWrap::ClampToEdge;
    case graphics::AddressMode::MirrorRepeat: return TexWrap::MirroredRepeat;
    case graphics::AddressMode::ClampToBorder: return TexWrap::ClampToBorder;
    case graphics::AddressMode::MirrorOnce: return TexWrap::MirrorOnce;
  }
  return TexWrap::Repeat;
}

// The fetch format of a vertex attribute (11.5); false for a format the fetcher cannot convert by itself (a fix-up in the vertex kernel,
// which the EU back end does not emit, or no form at all).
bool attribute_format(GenIndex gen, graphics::VertexFormat f, VertexFormatChoice* out) {
  using graphics::VertexFormat;
  const uint32_t v = static_cast<uint32_t>(f);
  if (f == VertexFormat::Bgra8Unorm) {
    *out = VertexFormatChoice{};
    out->format = format::kB8g8r8a8Unorm;
    out->components = 4;
    return vertex_format_supported(gen, out->format);
  }
  if (v > static_cast<uint32_t>(VertexFormat::Sint32x4)) return false;   // Rgb10A2Unorm: an Unpack1010102 fix-up
  VertexBase base = VertexBase::Float;
  uint32_t bits = 32;
  const uint32_t components = (v & 3u) + 1u;
  if (v < 4) {
    base = VertexBase::Float;
  } else if (v < 20) {
    bits = 8;
    static constexpr VertexBase kBases[4] = {VertexBase::Unorm, VertexBase::Snorm, VertexBase::Uint, VertexBase::Sint};
    base = kBases[(v - 4) / 4];
  } else if (v < 36) {
    bits = 16;
    static constexpr VertexBase kBases[4] = {VertexBase::Unorm, VertexBase::Snorm, VertexBase::Uint, VertexBase::Sint};
    base = kBases[(v - 20) / 4];
  } else if (v < 40) {
    bits = 16;
    base = VertexBase::Float;
  } else {
    base = v < 44 ? VertexBase::Uint : VertexBase::Sint;
  }
  if (vertex_fetch_format(gen, base, bits, components, false, false, out) != MemStatus::Ok) return false;
  return out->fixup == VertexFixup::None;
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

constexpr bool same_state(const intel_eu::Gen4FragmentState& a, const intel_eu::Gen4FragmentState& b) {
  return a.alpha_test == b.alpha_test && a.depth_write == b.depth_write && a.depth_test == b.depth_test && a.stencil_write == b.stencil_write &&
         a.stencil_test == b.stencil_test && a.line_aa == b.line_aa && a.statistics == b.statistics;
}

const char* kClearVertex = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
const char* kClearFragment = "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";
// Two triangles over the whole target in clip space (z 0, w 1; the viewport's z translation gives the clear depth).
constexpr float kClearRectangle[6][4] = {{-1, -1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1}, {-1, 1, 0, 1}};

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded",   "bad pass",     "bad draw",     "state refused", "texture refused",
                                           "out of memory", "submit refused", "batch failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources ---------------------------------------------------------------------------------------------------------------------------

class IntelGen4GdBuffer final : public graphics::IBuffer {
 public:
  IntelGen4GdBuffer(IntelGen4GraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~IntelGen4GdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, memory_) == MemStatus::Ok; }
  uint64_t size() const override { return size_; }
  // The memory the GPU reads (submit() waits for every batch, so no batch is running): what is written is cleaned out of the CPU's
  // caches by the next submit().
  ByteView map() override {
    cpu_dirty = true;
    return memory_.dma.view().first(size_);
  }
  void unmap() override {}
  uint32_t address() const { return memory_.gpu; }
  void clean() const { driver::dma_clean(ConstByteView(memory_.dma.view())); }

  bool cpu_dirty = false;

 private:
  IntelGen4GraphicsDevice& device_;
  uint64_t size_;
  GdMemory memory_;
};

class IntelGen4GdImage final : public graphics::IImage {
 public:
  IntelGen4GdImage(IntelGen4GraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~IntelGen4GdImage() { device_.release(memory_); }

  // Lays the image out (9.3; depth Y-tiled, 9.2) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples || desc_.stencil) [[unlikely]]
      return false;
    constexpr uint32_t kTaken = graphics::kImageColorAttachment | graphics::kImageDepthAttachment | graphics::kImagePresent | graphics::kImageSampled;
    const uint32_t usage = desc_.usage;
    if (usage == 0 || (usage & ~kTaken) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > SurfaceLayout::kMaxLevels) [[unlikely]]
      return false;
    SurfaceDesc s;
    s.kind = SurfaceKind::Surface2D;
    s.width = w;
    s.height = h;
    s.levels = desc_.mip_levels;
    s.bytes_per_block = kBpp;
    if (desc_.format == Format::D32Float) {
      // A depth buffer only (limits.sampled_depth is clear): Y-tiled, one level.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      tiling_ = Tiling::Y;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0) [[unlikely]] return false;
      // The display scans out B8G8R8A8; the blitter copies bytes, so an R8G8B8A8 image cannot be presented.
      if ((usage & graphics::kImagePresent) != 0 && desc_.format != Format::B8G8R8A8Unorm) [[unlikely]] return false;
      rgba_ = desc_.format == Format::R8G8B8A8Unorm;
      tiling_ = Tiling::Linear;
    } else {
      return false;
    }
    if (layout_surface(device_.group_, s, &layout_) != MemStatus::Ok) [[unlikely]] return false;
    uint64_t bytes = 0;
    if (surface_size(layout_, tiling_, &pitch_, &bytes) != MemStatus::Ok) [[unlikely]] return false;
    const SurfaceUse use = depth_ ? SurfaceUse::Depth : ((usage & graphics::kImageColorAttachment) != 0 ? SurfaceUse::RenderTarget : SurfaceUse::Texture);
    if (check_tiling(use, tiling_, pitch_, kBpp) != MemStatus::Ok) [[unlikely]] return false;
    bytes_ = bytes;
    return device_.allocate(bytes, memory_) == MemStatus::Ok;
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
    if (!level_offset(level, &base)) [[unlikely]] return false;
    // What the GPU wrote went around the CPU's caches (uncached GTT entries): drop the stale lines first.
    const ConstByteView bytes(memory_.dma.view());
    driver::dma_invalidate(bytes);
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = base + uint64_t{y} * pitch_;
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = read_le32(bytes, row + uint64_t{x} * kBpp);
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
  bool rgba() const { return rgba_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t address() const { return memory_.gpu; }
  uint32_t pitch() const { return pitch_; }
  uint16_t surface_format() const { return rgba_ ? format::kR8g8b8a8Unorm : format::kB8g8r8a8Unorm; }
  void clean() const { driver::dma_clean(ConstByteView(memory_.dma.view())); }

  RenderSurfaceDesc render_target() const {
    RenderSurfaceDesc r;
    r.role = SurfaceRole::RenderTarget;
    r.type = SurfaceType::Type2D;
    r.format = surface_format();
    r.width = desc_.extent.width;
    r.height = desc_.extent.height;
    r.pitch = pitch_;
    r.tiling = tiling_;
    r.address = memory_.gpu;
    return r;
  }
  RenderSurfaceDesc texture() const {
    RenderSurfaceDesc r = render_target();
    r.role = SurfaceRole::Texture;
    r.levels = desc_.mip_levels;
    return r;
  }
  DepthBufferDesc depth_buffer() const {
    DepthBufferDesc d;
    d.present = true;
    d.type = SurfaceType::Type2D;
    d.format = DepthFormat::D32Float;
    d.pitch = pitch_;
    d.tiling = Tiling::Y;
    d.address = memory_.gpu;
    d.width = desc_.extent.width;
    d.height = desc_.extent.height;
    return d;
  }

  bool cpu_dirty = false;

 private:
  // The byte offset of level `level` (linear: 9.3's position of the level times the pitch).
  [[nodiscard]] bool level_offset(uint32_t level, uint64_t* offset) const {
    uint32_t x = 0, y = 0;
    if (slice_position(layout_, level, 0, &x, &y) != MemStatus::Ok) [[unlikely]] return false;
    return texel_offset(layout_, tiling_, pitch_, x, y, offset) == MemStatus::Ok;
  }
  // `pixels` (rows `pitch` apart) into the rectangle at (x0, y0) of `level`.
  [[nodiscard]] bool write_rows(uint32_t level, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels, uint32_t pitch) {
    uint64_t base = 0;
    if (!level_offset(level, &base)) [[unlikely]] return false;
    const ByteView bytes = memory_.dma.view();
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = base + uint64_t{y0 + y} * pitch_ + uint64_t{x0} * kBpp;
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t v = pixels[uint64_t{y} * pitch + x];
        write_le32(bytes, row + uint64_t{x} * kBpp, rgba_ ? swap_red_blue(v) : v);
      }
    }
    cpu_dirty = true;
    return true;
  }

  IntelGen4GraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, rgba_ = false;
  Tiling tiling_ = Tiling::Linear;
  SurfaceLayout layout_;
  uint32_t pitch_ = 0;
  uint64_t bytes_ = 0;
  GdMemory memory_;
};

class IntelGen4GdShaderModule final : public graphics::IShaderModule {
 public:
  IntelGen4GdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage, uint64_t id)
      : stage_(stage), id(id), text(allocator), vertex(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  graphics::ShaderStage stage_;
  uint64_t id;                 // the program cache's key (an address could be reused by a later module)
  bool tgsi_gl = false;        // flat varyings take the last vertex
  ByteBuffer text;             // the TGSI text (fragment modules are compiled again for each depth state)
  gpu::ShaderBinary vertex;    // a vertex module's kernel
};

// A program of the cache: the kernels of one pair of modules for one depth state and provoking-vertex convention, in GPU memory.
struct IntelGen4GdProgram {
  explicit IntelGen4GdProgram(allocators::IAllocator& allocator) : program(allocator) {}
  uint64_t vertex_id = 0, fragment_id = 0;
  intel_eu::Gen4FragmentState state;
  bool first_vertex_convention = false;
  DrawClass primitive = DrawClass::Triangles;
  IntelGen4Program program;
  GdMemory memory;
  uint32_t references = 0;
};

class IntelGen4GdPipeline final : public graphics::IPipeline {
 public:
  // The rows the kernels of any of its programs read (they all come from the same modules).
  uint32_t constant_bytes() const override {
    uint32_t rows = 0;
    for (const auto& per_class : programs)
      for (const IntelGen4GdProgram* p : per_class) {
        if (!p) continue;
        rows = p->program.vs_constant_rows > rows ? p->program.vs_constant_rows : rows;
        rows = p->program.fs_constant_rows > rows ? p->program.fs_constant_rows : rows;
      }
    return rows * 16;
  }

  graphics::GraphicsPipelineDesc desc;
  // programs[class][depth]: one per primitive class (DrawClass: the setup and clip kernels are built for one), [0] for passes without a
  // depth image, [1] with one (the same program when depth is off).
  IntelGen4GdProgram* programs[kDrawClasses][2] = {};
  VertexAttribute attributes[graphics::kMaxVertexAttributes];   // attribute i feeds IN[i]
  uint32_t attribute_count = 0;
  uint32_t slots = 0;                      // bit n: vertex buffer n is read
  CullMode cull = CullMode::None;
  bool front_ccw = true;
  CcStateDesc cc;                          // blending and the depth test (the viewport pointer is the builder's)
  uint8_t write_disables = 0;
  float constant_color[4] = {0, 0, 0, 0};
};

// The state of a replay.
struct IntelGen4GraphicsDevice::PassState {
  bool in_pass = false;
  IntelGen4GdImage* color = nullptr;
  IntelGen4GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  const IntelGen4GdPipeline* pipeline = nullptr;
  struct Binding {
    IntelGen4GdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  Binding index;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint32_t constants[kGdPushConstantBytes / 4] = {};   // the push constants as dwords (zero past what was pushed)
  struct Texture {
    IntelGen4GdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // Per draw (members, not stack: the draw state is large).
  VertexBuffer buffers[kGdVertexBuffers];
  DrawTexture draw_textures[kGdTextureUnits];
};

// --- Device ------------------------------------------------------------------------------------------------------------------------------

IntelGen4GraphicsDevice::IntelGen4GraphicsDevice(allocators::IAllocator& allocator, IntelGen4Core& core, const GdLimits& limits)
    : allocator_(allocator),
      core_(core),
      group_(core.group()),
      gen_(gen_index(core.group())),
      limits_(limits),
      builder_(core.group()),
      flushes_(gen_index(core.group())),
      words_(allocator),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      programs_(allocator),
      recorders_(allocator) {}

IntelGen4GraphicsDevice::~IntelGen4GraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  ObjectCursor cursor;
  for (bool more = programs_.first(&cursor); more; more = programs_.next(&cursor)) release(programs_.element(cursor)->memory);
  programs_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release(clear_vertices_);
  release(heap_memory_);
  release(batch_);
}

MemStatus IntelGen4GraphicsDevice::allocate(uint64_t bytes, GdMemory& out) {
  if (bytes == 0 || bytes > (uint64_t{1} << 31)) [[unlikely]] return MemStatus::BadArgument;
  GdMemory m;
  // 9.1: 36-bit physical addresses (the 965 32-bit for some state); below 4 GiB satisfies every generation.
  if (!m.dma.allocate(allocator_, bytes, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  const uint64_t pages = m.dma.size() / kPage;
  List<uint64_t> list(allocator_);
  if (!list.resize(pages)) [[unlikely]] return MemStatus::OutOfMemory;
  for (uint64_t i = 0; i < pages; ++i) list[i] = m.dma.bus() + i * kPage;
  // Uncached GTT entries (the CPU cleans what it wrote before a batch runs), not in the CPU's aperture window.
  uint64_t gpu = 0;
  const MemStatus status = core_.map(ArrayView<const uint64_t>(list.view()), false, false, &gpu);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (gpu == 0 || gpu + m.dma.size() > 0x100000000ull) [[unlikely]] {
    (void)core_.unmap(gpu);
    return MemStatus::NoSpace;
  }
  m.gpu = static_cast<uint32_t>(gpu);
  out = static_cast<GdMemory&&>(m);
  return MemStatus::Ok;
}

void IntelGen4GraphicsDevice::release(GdMemory& memory) {
  // (submit() waits for every batch, so the GPU no longer reads it; unmap waits for idle where quirk 23 says so)
  if (memory.gpu != 0) (void)core_.unmap(memory.gpu);
  memory.gpu = 0;
  memory.dma.release();
}

MemStatus IntelGen4GraphicsDevice::initialize() {
  if (ready_) return MemStatus::Ok;
  if (!core_.running()) [[unlikely]] return MemStatus::NotReady;
  const GdLimits& l = limits_;
  if (l.batch_bytes < kPage || l.batch_bytes > (1u << 20) || l.batch_bytes % kPage != 0 || l.heap_bytes < 4 * kPage ||
      l.heap_bytes > (4u << 20) || l.heap_bytes % kPage != 0) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus status = allocate(l.batch_bytes, batch_);
  if (status == MemStatus::Ok) status = allocate(l.heap_bytes, heap_memory_);
  if (status == MemStatus::Ok) status = allocate(sizeof(kClearRectangle), clear_vertices_);
  if (status == MemStatus::Ok && !words_.resize(l.batch_bytes / 4)) [[unlikely]] status = MemStatus::OutOfMemory;
  if (status != MemStatus::Ok) [[unlikely]] return status;
  const ByteView rect = clear_vertices_.dma.view();
  uint64_t at = 0;
  for (const auto& vertex : kClearRectangle)
    for (float f : vertex) {
      write_le32(rect, at, __builtin_bit_cast(uint32_t, f));
      at += 4;
    }
  driver::dma_clean(ConstByteView(rect));
  heap_ = GpuHeap(heap_memory_.dma.view(), heap_memory_.gpu);
  // The clear program: the rectangle as it is, the colour of constant 0.
  graphics::ShaderModuleDesc vs;
  vs.stage = graphics::ShaderStage::Vertex;
  vs.tgsi = kClearVertex;
  graphics::ShaderModuleDesc fs;
  fs.stage = graphics::ShaderStage::Fragment;
  fs.tgsi = kClearFragment;
  ready_ = true;   // (create_shader_module needs it)
  clear_vs_ = static_cast<IntelGen4GdShaderModule*>(create_shader_module(vs));
  clear_fs_ = static_cast<IntelGen4GdShaderModule*>(create_shader_module(fs));
  if (clear_vs_ && clear_fs_) {
    clear_color_ = acquire_program(*clear_vs_, *clear_fs_, intel_eu::Gen4FragmentState{}, true, DrawClass::Triangles);
    intel_eu::Gen4FragmentState depth;
    depth.depth_test = true;
    depth.depth_write = true;
    clear_depth_ = acquire_program(*clear_vs_, *clear_fs_, depth, true, DrawClass::Triangles);
  }
  if (!clear_color_ || !clear_depth_) [[unlikely]] {
    ready_ = false;
    return MemStatus::OutOfMemory;
  }
  message_ = "";
  return MemStatus::Ok;
}

MemStatus IntelGen4GraphicsDevice::set_present_surface(const GdPresentSurface& surface) {
  if (surface.width == 0 || surface.height == 0 || surface.width > kBltChunk || surface.height > kBltChunk) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t{surface.pitch} < uint64_t{surface.width} * kBpp || surface.tiling == Tiling::Y) [[unlikely]] return MemStatus::BadArgument;
  BltSurface dst;
  dst.address = surface.address;
  dst.pitch = surface.pitch;
  dst.tiling = surface.tiling;
  dst.bytes_per_pixel = kBpp;
  BltSurface src = dst;   // (a linear source of the same size: only the destination's rules are checked here)
  src.tiling = Tiling::Linear;
  src.pitch = surface.width * kBpp;
  src.address = 0;
  if (blt_copy_dwords(gen_, dst, src, surface.width, surface.height) == 0) [[unlikely]] return MemStatus::BadArgument;
  present_ = surface;
  present_valid_ = true;
  return MemStatus::Ok;
}

graphics::DeviceInfo IntelGen4GraphicsDevice::info() const {
  graphics::DeviceInfo i{"Intel Gen4 graphics", graphics::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, {}};
  i.features = graphics::kFeatureBlendState | graphics::kFeatureAddressModes | graphics::kFeatureLines;
  i.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = 1;
  i.limits.vertex_buffers = kGdVertexBuffers;
  i.blend_constant = true;
  return i;
}

uint32_t IntelGen4GraphicsDevice::programs_cached() const { return static_cast<uint32_t>(programs_.count()); }

uint32_t IntelGen4GraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const IntelGen4GdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint32_t IntelGen4GraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const IntelGen4GdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}

graphics::IBuffer* IntelGen4GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex;
  if (!ready_ || size == 0 || size > (uint64_t{1} << 31) || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  IntelGen4GdBuffer* b = buffers_.emplace(*this, size);
  if (!b) [[unlikely]] return nullptr;
  if (!b->init()) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}
void IntelGen4GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (IntelGen4GdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* IntelGen4GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  IntelGen4GdImage* i = images_.emplace(*this, desc);
  if (!i) [[unlikely]] return nullptr;
  if (!i->init()) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}
void IntelGen4GraphicsDevice::destroy_image(graphics::IImage* image) {
  if (IntelGen4GdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* IntelGen4GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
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
  IntelGen4GdShaderModule* m = modules_.emplace(allocator_, desc.stage, ++next_module_id_);
  if (!m) [[unlikely]] return nullptr;
  const StringView text(desc.tgsi);
  m->tgsi_gl = desc.tgsi_gl;
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = text;
  // A vertex module is compiled once; a fragment module now for the default state, so that a text the back end refuses fails here.
  gpu::ShaderBinary scratch(allocator_);
  gpu::ShaderBinary& out = vertex ? m->vertex : scratch;
  const gpu::ShaderError error = compile_gen4_shader(allocator_, group_, source, gen4_shader_config(8, intel_eu::Gen4FragmentState{}), out);
  if (error != gpu::ShaderError::None || !m->text.append(text.bytes())) [[unlikely]] {
    message_ = error != gpu::ShaderError::None && out.message && *out.message ? out.message : "the shader does not compile for this GPU";
    (void)modules_.erase(m);
    return nullptr;
  }
  return m;
}
void IntelGen4GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  IntelGen4GdShaderModule* m = owned(modules_, module);
  if (m && m != clear_vs_ && m != clear_fs_) (void)modules_.erase(m);   // (programs built from it keep their own kernels)
}

IntelGen4GdProgram* IntelGen4GraphicsDevice::acquire_program(const IntelGen4GdShaderModule& vertex, const IntelGen4GdShaderModule& fragment,
                                                             const intel_eu::Gen4FragmentState& state, bool first_vertex_convention,
                                                             DrawClass primitive) {
  ObjectCursor cursor;
  for (bool more = programs_.first(&cursor); more; more = programs_.next(&cursor)) {
    IntelGen4GdProgram* p = programs_.element(cursor);
    if (p->vertex_id == vertex.id && p->fragment_id == fragment.id && same_state(p->state, state) && p->first_vertex_convention == first_vertex_convention &&
        p->primitive == primitive) {
      ++p->references;
      return p;
    }
  }
  IntelGen4GdProgram* p = programs_.emplace(allocator_);
  if (!p) [[unlikely]] return nullptr;
  gpu::ShaderBinary fs(allocator_);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(fragment.text.view());
  const gpu::ShaderError error = compile_gen4_shader(allocator_, group_, source, gen4_shader_config(8, state), fs);
  DrawStatus built = DrawStatus::Kernel;
  if (error == gpu::ShaderError::None) {
    ProgramDesc desc;
    desc.vertex = &vertex.vertex;
    desc.fragment = &fs;
    desc.primitive = primitive;
    desc.first_vertex_convention = first_vertex_convention;
    desc.d3d_depth = true;   // the interface's clip space: z from 0 to w
    built = build_program(allocator_, group_, desc, p->program);
  }
  if (error != gpu::ShaderError::None || built != DrawStatus::Ok) [[unlikely]] {
    message_ = error != gpu::ShaderError::None ? (fs.message && *fs.message ? fs.message : "the fragment shader does not compile for this state")
                                               : "the vertex and fragment shaders do not link for this GPU";
    (void)programs_.erase(p);
    return nullptr;
  }
  if (allocate(p->program.image.size(), p->memory) != MemStatus::Ok) [[unlikely]] {
    message_ = "no GPU memory for the program";
    (void)programs_.erase(p);
    return nullptr;
  }
  if (!p->memory.dma.view().first(p->program.image.size()).copy_from(p->program.image.view())) [[unlikely]] {
    release(p->memory);
    (void)programs_.erase(p);
    return nullptr;
  }
  driver::dma_clean(ConstByteView(p->memory.dma.view()));
  p->vertex_id = vertex.id;
  p->fragment_id = fragment.id;
  p->state = state;
  p->first_vertex_convention = first_vertex_convention;
  p->primitive = primitive;
  p->references = 1;
  return p;
}

void IntelGen4GraphicsDevice::release_program(IntelGen4GdProgram* program) {
  if (!program || program->references == 0) return;
  if (--program->references != 0) return;
  release(program->memory);
  (void)programs_.erase(program);
}

graphics::IPipeline* IntelGen4GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  const IntelGen4GdShaderModule* v = owned(modules_, d.vertex_shader);
  const IntelGen4GdShaderModule* f = owned(modules_, d.fragment_shader);
  if (!v || !f || v->stage_ != graphics::ShaderStage::Vertex || f->stage_ != graphics::ShaderStage::Fragment) [[unlikely]] {
    message_ = "a pipeline needs a vertex and a fragment module of this device";
    return nullptr;
  }
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0) [[unlikely]] {
    message_ = "geometry and tessellation stages are not offered";
    return nullptr;
  }
  if (d.attribute_count > graphics::kMaxVertexAttributes || d.varying_count > kGdVaryings || d.texture_count > kGdTextureUnits || d.color_target_count != 1) [[unlikely]] {
    message_ = "beyond the device's limits";
    return nullptr;
  }
  if (d.stencil.enable || d.clip_distances != 0 || d.cull_distances != 0) [[unlikely]] {
    message_ = "stencil (no stencil plane) and clip or cull distances are not offered";
    return nullptr;
  }
  if (d.blend.uses_dual_source()) [[unlikely]] {
    message_ = "dual-source blending is not offered";
    return nullptr;
  }
  IntelGen4GdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  p->desc = d;
  // Vertex attributes: location n feeds IN[n] (11.5 elements in the order of the kernel's inputs).
  bool located[graphics::kMaxVertexAttributes] = {};
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    VertexFormatChoice choice;
    if (a.location >= graphics::kMaxVertexAttributes || located[a.location] || a.slot >= kGdVertexBuffers || a.per_instance || a.offset > 2047 ||
        !attribute_format(gen_, a.format, &choice)) [[unlikely]] {
      message_ = "a vertex attribute this device cannot fetch (format, slot, offset, a repeated location or per-instance data)";
      (void)pipelines_.erase(p);
      return nullptr;
    }
    located[a.location] = true;
    VertexAttribute& h = p->attributes[a.location];
    h.buffer = a.slot;
    h.offset = a.offset;
    h.format = choice.format;
    h.components = choice.components;
    h.integer = choice.integer;
  }
  // Raster and colour state (11.9, 11.11).
  p->cull = d.cull_mode == graphics::CullMode::Back ? CullMode::Back : d.cull_mode == graphics::CullMode::Front ? CullMode::Front : CullMode::None;
  // SF_STATE's front winding is the winding seen on the target with row 0 at the top (resolved against the reference driver; status file).
  p->front_ccw = d.front_face == graphics::FrontFace::CounterClockwise;
  CcStateDesc& cc = p->cc;
  cc.depth_test = d.depth_test;
  cc.depth_function = compare_function(d.depth_compare);
  cc.depth_write = d.depth_test && d.depth_write;   // (no depth write without the test, as in Direct3D and Vulkan)
  const graphics::BlendState& b = d.blend;
  uint8_t mask = 0xF;
  if (b.custom) {
    mask = b.write_mask;
    if (b.enable) {
      cc.blend.enable = true;
      cc.blend.color_function = blend_function(b.color_op);
      cc.blend.color_src = blend_factor(b.src_color);
      cc.blend.color_dst = blend_factor(b.dst_color);
      cc.blend.alpha_function = blend_function(b.alpha_op);
      cc.blend.alpha_src = blend_factor(b.src_alpha);
      cc.blend.alpha_dst = blend_factor(b.dst_alpha);
      cc.blend.independent_alpha = b.alpha_op != b.color_op || b.src_alpha != b.src_color || b.dst_alpha != b.dst_color;
      for (uint32_t k = 0; k < 4; ++k) p->constant_color[k] = b.constant[k];
    }
  } else if (d.alpha_blend) {
    cc.blend.enable = true;
    cc.blend.color_src = cc.blend.alpha_src = bf::kSrcAlpha;
    cc.blend.color_dst = cc.blend.alpha_dst = bf::kInvSrcAlpha;
  }
  p->write_disables = static_cast<uint8_t>(((mask & 1) ? 0 : kWriteDisableRed) | ((mask & 2) ? 0 : kWriteDisableGreen) | ((mask & 4) ? 0 : kWriteDisableBlue) |
                                           ((mask & 8) ? 0 : kWriteDisableAlpha));
  // The programs: without a depth image the depth test is off (CC and the kernel's payload agree on it); with one, the pipeline's.
  const bool first_vertex = !(d.provoking_last || f->tgsi_gl);
  intel_eu::Gen4FragmentState with_depth;
  with_depth.depth_test = cc.depth_test;
  with_depth.depth_write = cc.depth_write;
  // Every primitive class gets its programs now (set_primitive_topology may pick any of them in a later command buffer), so that a pair
  // of modules that does not link for lines or points fails here and not at submit().
  for (uint32_t k = 0; k < kDrawClasses; ++k) {
    const DrawClass primitive = static_cast<DrawClass>(k);
    IntelGen4GdProgram*& plain = p->programs[k][0];
    IntelGen4GdProgram*& tested = p->programs[k][1];
    plain = acquire_program(*v, *f, intel_eu::Gen4FragmentState{}, first_vertex, primitive);
    if (plain && (cc.depth_test || cc.depth_write)) {
      tested = acquire_program(*v, *f, with_depth, first_vertex, primitive);
    } else if (plain) {
      tested = plain;
      ++plain->references;
    }
    if (!plain || !tested) [[unlikely]] {
      destroy_pipeline(p);
      return nullptr;
    }
  }
  const IntelGen4Program& prog = p->programs[0][0]->program;
  p->attribute_count = prog.vertex_elements;
  for (uint32_t i = 0; i < prog.vertex_elements; ++i) {
    if (i >= graphics::kMaxVertexAttributes || !located[i]) [[unlikely]] {
      message_ = "the vertex shader reads an input no vertex attribute feeds";
      destroy_pipeline(p);
      return nullptr;
    }
    p->slots |= 1u << p->attributes[i].buffer;
  }
  if (prog.textures > d.texture_count) [[unlikely]] {
    message_ = "the fragment shader samples a unit past texture_count";
    destroy_pipeline(p);
    return nullptr;
  }
  for (const auto& per_class : p->programs)
    for (const IntelGen4GdProgram* q : per_class)
      if (q->program.vs_constant_rows > kConstantRows || q->program.fs_constant_rows > kConstantRows) [[unlikely]] {
        message_ = "the shaders read constants past the push-constant block";
        destroy_pipeline(p);
        return nullptr;
      }
  return p;
}
void IntelGen4GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  IntelGen4GdPipeline* p = owned(pipelines_, pipeline);
  if (!p) return;
  for (auto& per_class : p->programs)
    for (IntelGen4GdProgram*& q : per_class) {
      release_program(q);
      q = nullptr;
    }
  (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* IntelGen4GraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void IntelGen4GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (IntelGen4GdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Batches -----------------------------------------------------------------------------------------------------------------------------

bool IntelGen4GraphicsDevice::begin_batch() {
  open_writer();
  // 11.2: the prologue (PIPELINE_SELECT, STATE_BASE_ADDRESS with the heap as surface state base, the invariant state).
  const DrawStatus s = builder_.begin_batch(heap_, writer_);
  return s == DrawStatus::Ok || fail(GdFailure::StateRefused);
}

void IntelGen4GraphicsDevice::open_writer() {
  // Two dwords stay free for MI_BATCH_BUFFER_END and its padding.
  writer_ = IntelMemCommandWriter(words_.view().first(words_.count() - 2));
  heap_.reset();
  flushes_.reset();
  batch_open_ = true;
}

void IntelGen4GraphicsDevice::drop_batch() {
  batch_open_ = false;
  writer_ = IntelMemCommandWriter();
}

void IntelGen4GraphicsDevice::clean_cpu_writes() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) {
    IntelGen4GdBuffer* b = buffers_.element(cursor);
    if (!b->cpu_dirty) continue;
    b->clean();
    b->cpu_dirty = false;
  }
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) {
    IntelGen4GdImage* i = images_.element(cursor);
    if (!i->cpu_dirty) continue;
    i->clean();
    i->cpu_dirty = false;
  }
  driver::dma_clean(ConstByteView(heap_memory_.dma.view().first(heap_.used())));
}

bool IntelGen4GraphicsDevice::flush_batch() {
  if (!batch_open_) return true;
  if (!writer_.ok()) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::StateRefused);
  }
  // The end in the dwords kept free, padded to a qword (10.3), and the batch copied into its GPU memory.
  uint64_t n = writer_.count();
  drop_batch();
  words_[n++] = intel_mem::cmd::kMiBatchBufferEnd;
  if (n & 1) words_[n++] = intel_mem::cmd::kMiNoop;
  const ByteView bytes = batch_.dma.view().first(n * 4);
  if (!bytes.copy_from(words_as_bytes(ArrayView<const uint32_t>(words_.view().first(n))))) [[unlikely]] return fail(GdFailure::StateRefused);
  driver::dma_clean(ConstByteView(bytes));
  clean_cpu_writes();
  core_.chipset_flush();
  uint32_t sequence = 0;
  const MemStatus submitted = core_.submit_batch(Engine::Render, batch_.gpu, intel_mem::BatchMode::Privileged, &sequence);
  if (submitted != MemStatus::Ok) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++batches_;
  bool failed = false;
  const MemStatus waited = core_.wait(Engine::Render, sequence, kGdWaitUs, &failed);
  if (waited == MemStatus::Timeout) [[unlikely]] {
    // The device's batch is the only work on the render ring (every submit waits for its batch), and it made no progress for the
    // whole wait: the ring is hung. 10.6: recovered (reset, the request abandoned), so that the next submit runs.
    (void)core_.recover();
    return fail(GdFailure::BatchFailed);
  }
  if (waited != MemStatus::Ok || failed) [[unlikely]] return fail(GdFailure::BatchFailed);
  return true;
}

bool IntelGen4GraphicsDevice::emit_draw(const DrawState& d) {
  if (!batch_open_ && !begin_batch()) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    // 11.15: the render cache written back before a texture drawn into earlier in this batch is sampled.
    bool flushed = true;
    for (const DrawTexture& t : d.textures) flushed = flushed && flushes_.sample_from(t.surface.address, writer_) == MemStatus::Ok;
    if (d.has_color) flushed = flushed && flushes_.render_to(d.color.address, writer_) == MemStatus::Ok;
    if (d.depth.present) flushed = flushed && flushes_.render_to(d.depth.address, writer_) == MemStatus::Ok;
    const DrawStatus s = flushed ? builder_.draw(d, heap_, writer_) : DrawStatus::NoSpace;
    if (s == DrawStatus::Ok) return true;
    if (s == DrawStatus::OutOfMemory) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if ((s != DrawStatus::NoSpace && s != DrawStatus::NoHeap) || attempt == 1) [[unlikely]] return fail(GdFailure::StateRefused);
    // The batch or the heap is full: run what is there and draw again in a fresh batch (whose prologue resets the state).
    if (!flush_batch() || !begin_batch()) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);
}

// --- Replay ------------------------------------------------------------------------------------------------------------------------------

bool IntelGen4GraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  IntelGen4GdImage* color = owned(images_, pass.color);
  IntelGen4GdImage* depth = owned(images_, pass.depth);
  if ((pass.color && !color) || (pass.depth && !depth) || (!color && !depth) || pass.extra_colors[0] || pass.color_target_count > 1) [[unlikely]]
    return fail(GdFailure::BadPass);
  // One level and one layer per image (kFeature2MipmappedLayers and kFeature2LayeredTargets are not offered).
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

// The fields every draw of the pass has: targets, framebuffer, the vertex buffers that are bound.
bool IntelGen4GraphicsDevice::base_state(PassState& s, DrawState& d) {
  d.has_color = s.color != nullptr;
  if (s.color) d.color = s.color->render_target();
  d.depth.present = false;
  if (s.depth) d.depth = s.depth->depth_buffer();
  d.fb_width = s.width;
  d.fb_height = s.height;
  return true;
}

bool IntelGen4GraphicsDevice::clear_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  const bool color = s.color && pass.clear_color;
  const bool depth = s.depth && pass.clear_depth;
  if (!color && !depth) return true;
  DrawState d;
  if (!base_state(s, d)) [[unlikely]] return false;
  d.has_color = color;
  d.depth.present = depth;
  const IntelGen4GdProgram* program = depth ? clear_depth_ : clear_color_;
  d.program = &program->program;
  d.program_address = program->memory.gpu;
  const float w = static_cast<float>(s.width), h = static_cast<float>(s.height);
  d.viewport.m00 = w / 2;
  d.viewport.m30 = w / 2;
  d.viewport.m11 = h / 2;
  d.viewport.m31 = h / 2;
  // Every pixel gets the clear depth: no z scale, the depth as translation (clamped as a depth image keeps it; a NaN takes 0).
  const float z = pass.clear_depth_value;
  d.viewport.m22 = 0;
  d.viewport.m32 = z >= 0.0f ? (z <= 1.0f ? z : 1.0f) : 0.0f;
  d.viewport.scissor = ScissorBox{0, 0, static_cast<uint16_t>(s.width - 1), static_cast<uint16_t>(s.height - 1)};
  d.raster.cull = CullMode::None;
  d.raster.first_vertex_convention = true;
  if (depth) {
    d.cc.depth_test = true;
    d.cc.depth_function = enums::CompareFunction3d::kAlways;
    d.cc.depth_write = true;
  }
  uint32_t fs_constants[4] = {__builtin_bit_cast(uint32_t, pass.clear_color_value.x), __builtin_bit_cast(uint32_t, pass.clear_color_value.y),
                              __builtin_bit_cast(uint32_t, pass.clear_color_value.z), __builtin_bit_cast(uint32_t, pass.clear_color_value.w)};
  const uint32_t vs_constants[4] = {};
  d.vs_constants = ArrayView<const uint32_t>(vs_constants, 4);
  d.fs_constants = ArrayView<const uint32_t>(fs_constants, 4);
  VertexBuffer vb;
  vb.index = 0;
  vb.pitch = 16;
  vb.address = clear_vertices_.gpu;
  vb.size = sizeof(kClearRectangle);
  d.vertex_buffers = ArrayView<const VertexBuffer>(&vb, 1);
  VertexAttribute position;
  position.format = format::kR32g32b32a32Float;
  position.components = 4;
  d.attributes = ArrayView<const VertexAttribute>(&position, 1);
  d.primitive.topology = enums::PrimTopoType3d::kTrilist;
  d.primitive.vertex_count = 6;
  return emit_draw(d);
}

bool IntelGen4GraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  // The topology picks the program class and the 3DPRIMITIVE topology (11.5). The adjacency lists need a geometry stage and patches
  // tessellation, neither of which is offered.
  DrawClass primitive = DrawClass::Triangles;
  uint32_t topology = enums::PrimTopoType3d::kTrilist, per_primitive = 3;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: break;
    case graphics::PrimitiveTopology::LineList:
      primitive = DrawClass::Lines;
      topology = enums::PrimTopoType3d::kLinelist;
      per_primitive = 2;
      break;
    case graphics::PrimitiveTopology::PointList:
      primitive = DrawClass::Points;
      topology = enums::PrimTopoType3d::kPointlist;
      per_primitive = 1;
      break;
    default: [[unlikely]] return fail(GdFailure::Unsupported);
  }
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);   // (kFeatureInstancing is not offered)
  const uint32_t count = c.instance_count == 0 ? 0 : c.count - c.count % per_primitive;   // (an incomplete last primitive is not drawn)
  if (count == 0) return true;
  const IntelGen4GdPipeline& p = *s.pipeline;
  const graphics::GraphicsPipelineDesc& pd = p.desc;
  const IntelGen4GdProgram* program = p.programs[static_cast<uint32_t>(primitive)][s.depth ? 1 : 0];
  DrawState d;
  if (!base_state(s, d)) [[unlikely]] return false;
  d.program = &program->program;
  d.program_address = program->memory.gpu;
  d.color.write_disables = p.write_disables;
  d.color.blend = p.cc.blend.enable;

  // The scissor (always on: the target without one). An empty one draws nothing.
  int64_t x0 = 0, y0 = 0, x1 = s.width, y1 = s.height;
  if (s.has_scissor) {
    x0 = s.scissor.x > 0 ? s.scissor.x : 0;
    y0 = s.scissor.y > 0 ? s.scissor.y : 0;
    const int64_t ex = int64_t{s.scissor.x} + s.scissor.width, ey = int64_t{s.scissor.y} + s.scissor.height;
    x1 = ex < x1 ? ex : x1;
    y1 = ey < y1 ? ey : y1;
  }
  if (x1 <= x0 || y1 <= y0) return true;
  d.viewport.scissor = ScissorBox{static_cast<uint16_t>(x0), static_cast<uint16_t>(y0), static_cast<uint16_t>(x1 - 1), static_cast<uint16_t>(y1 - 1)};
  // The viewport transform of 11.9 for the interface's clip space (+Y down, z 0 to w): window = origin + (ndc + 1) * size / 2.
  const graphics::Viewport vp = s.has_viewport ? s.viewport : graphics::Viewport{0, 0, static_cast<float>(s.width), static_cast<float>(s.height), 0, 1};
  if (!(vp.width > 0) || !(vp.height > 0)) [[unlikely]] return fail(GdFailure::BadDraw);
  d.viewport.m00 = vp.width / 2;
  d.viewport.m30 = vp.x + vp.width / 2;
  d.viewport.m11 = vp.height / 2;
  d.viewport.m31 = vp.y + vp.height / 2;
  d.viewport.m22 = vp.max_depth - vp.min_depth;
  d.viewport.m32 = vp.min_depth;
  d.min_depth = vp.min_depth < vp.max_depth ? vp.min_depth : vp.max_depth;
  d.max_depth = vp.min_depth < vp.max_depth ? vp.max_depth : vp.min_depth;

  // Lines and points are front faces and never culled (11.9 culls triangles only; the interface draws them whatever the cull mode).
  // They are drawn one pixel wide (the interface's aliased lines and unsized points): line width 1 (u3.1, last pixel off) and point
  // width 1 from the state (kFeature2LineModes and kFeature3PointSize are not offered, so line_mode and points are not read).
  d.raster.cull = primitive == DrawClass::Triangles ? p.cull : CullMode::None;
  d.raster.front_ccw = p.front_ccw;
  d.raster.line_width = 1.0f;
  d.raster.line_smooth = false;
  d.raster.last_pixel = false;
  d.raster.point_width = 1.0f;
  d.raster.point_size_from_vertex = false;
  d.raster.sprite_points = false;
  d.raster.first_vertex_convention = program->first_vertex_convention;
  d.cc = p.cc;
  if (!s.depth) {
    d.cc.depth_test = false;
    d.cc.depth_write = false;
  }
  for (uint32_t k = 0; k < 4; ++k) d.constant_color[k] = p.constant_color[k];
  d.vs_constants = ArrayView<const uint32_t>(s.constants, kGdPushConstantBytes / 4);
  d.fs_constants = d.vs_constants;

  // Vertex buffers: every slot an attribute reads, from its offset to the buffer's end.
  uint32_t buffers = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if ((p.slots & (1u << slot)) == 0) continue;
    const PassState::Binding& b = s.vertex[slot];
    if (!b.buffer || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    VertexBuffer& v = s.buffers[buffers++];
    v = VertexBuffer{};
    v.index = slot;
    v.pitch = slot == 0 ? pd.vertex_stride : pd.slot_strides[slot];
    v.address = b.buffer->address() + static_cast<uint32_t>(b.offset);
    v.size = static_cast<uint32_t>(b.buffer->size() - b.offset);
  }
  d.vertex_buffers = ArrayView<const VertexBuffer>(s.buffers, buffers);
  d.attributes = ArrayView<const VertexAttribute>(p.attributes, p.attribute_count);
  d.primitive.topology = topology;
  d.primitive.vertex_count = count;
  d.primitive.start = c.first;
  if (indexed) {
    const PassState::Binding& b = s.index;
    const uint32_t bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    if (!b.buffer || b.offset % bytes != 0 || b.offset >= b.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t available = (b.buffer->size() - b.offset) / bytes;
    if (c.first > available || available - c.first < count) [[unlikely]] return fail(GdFailure::BadDraw);
    d.indexed = true;
    d.index.index_bytes = bytes;
    d.index.address = b.buffer->address() + static_cast<uint32_t>(b.offset);
    d.index.size = static_cast<uint32_t>(available * bytes);
    d.primitive.indexed = true;
    d.primitive.base_vertex = c.vertex_offset;
  } else if (c.vertex_offset != 0) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }

  // Textures (11.12, 11.13): unit u is texture u of the pixel kernel.
  const uint32_t textures = program->program.textures;
  for (uint32_t u = 0; u < textures; ++u) {
    IntelGen4GdImage* image = s.textures[u].image;
    if (!image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& g = s.textures[u].sampler;
    // (min/max reduction and texel coordinates are not offered: kFeature2SamplerReductions and kFeature2UnnormalizedCoordinates are clear)
    if (g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized) [[unlikely]] return fail(GdFailure::TextureRefused);
    DrawTexture& t = s.draw_textures[u];
    t = DrawTexture{};
    t.surface = image->texture();
    SamplerDesc& h = t.sampler;
    const bool anisotropic = g.max_anisotropy > 1;
    h.min = anisotropic ? TexFilter::Anisotropic : (g.filter == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest);
    h.mag = anisotropic ? TexFilter::Anisotropic : (graphics::magnification_filter(g) == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest);
    h.max_anisotropy = anisotropic ? static_cast<float>(g.max_anisotropy) : 2.0f;
    h.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    const float top = static_cast<float>(image->mip_levels() - 1);
    h.lod_bias = g.lod_bias;
    h.min_lod = g.min_lod > 0 ? (g.min_lod < top ? g.min_lod : top) : 0;
    h.max_lod = g.max_lod > 0 ? (g.max_lod < top ? g.max_lod : top) : 0;
    h.wrap_s = tex_wrap(g.address_u);
    h.wrap_t = tex_wrap(g.address_v);
    h.wrap_r = TexWrap::ClampToEdge;
    h.target = SurfaceType::Type2D;
    if (fit_sampler_to_format(gen_, image->surface_format(), &h, nullptr) != MemStatus::Ok) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::Vec4 border = graphics::sampler_border_value(g);
    t.border[0] = border.x;
    t.border[1] = border.y;
    t.border[2] = border.z;
    t.border[3] = border.w;
  }
  d.textures = ArrayView<const DrawTexture>(s.draw_textures, textures);
  return emit_draw(d);
}

bool IntelGen4GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  IntelGen4GdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  drop_batch();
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
        const IntelGen4GdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] ok = fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        IntelGen4GdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.vertex[c.unit] = PassState::Binding{b, c.offset};
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        IntelGen4GdBuffer* b = owned(buffers_, c.buffer);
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
        for (uint32_t i = 0; i < kGdPushConstantBytes / 4; ++i) s.constants[i] = uint64_t{i} * 4 + 4 <= pushed.size() ? read_le32(pushed, uint64_t{i} * 4) : 0;
        break;
      }
      case RecordedCommandType::BindTexture: {
        IntelGen4GdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        if (c.has_view) {
          // (kFeature2MipmappedLayers is not offered: a view must be the whole 2D image)
          const graphics::TextureView& v = c.texture_view;
          const bool whole = v.kind == graphics::TextureKind::Texture2D && v.base_level == 0 && (v.level_count == 0 || v.level_count == image->mip_levels()) &&
                             v.first_layer == 0 && v.layer_count <= 1;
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
      drop_batch();   // the half-written batch is dropped: what was run before stays done
      return false;
    }
  }
  if (s.in_pass) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::BadPass);   // a pass that never ended is not run
  }
  return flush_batch();
}

bool IntelGen4GraphicsDevice::present(graphics::IImage* image) {
  IntelGen4GdImage* i = owned(images_, image);
  if (!ready_ || !present_valid_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth() || i->rgba()) [[unlikely]] return false;
  failure_ = GdFailure::None;
  failure_line_ = 0;
  BltSurface src;
  src.address = i->address();
  src.pitch = i->pitch();
  src.tiling = Tiling::Linear;
  src.bytes_per_pixel = kBpp;
  BltSurface dst;
  dst.address = present_.address;
  dst.pitch = present_.pitch;
  dst.tiling = present_.tiling;
  dst.bytes_per_pixel = kBpp;
  const graphics::Extent2D e = i->extent();
  const uint32_t w = e.width < present_.width ? e.width : present_.width;
  const uint32_t h = e.height < present_.height ? e.height : present_.height;
  // A batch of the BLT commands alone (11.17 shares the render ring; no 3D state is needed).
  open_writer();
  if (flushes_.blt_access(src.address, false, writer_) != MemStatus::Ok || flushes_.blt_access(dst.address, true, writer_) != MemStatus::Ok ||
      blt_copy(gen_, dst, 0, 0, src, 0, 0, w, h, writer_) != MemStatus::Ok) [[unlikely]] {
    drop_batch();
    return fail(GdFailure::StateRefused);
  }
  return flush_batch();
}

}  // namespace hardware::intel_gen4
