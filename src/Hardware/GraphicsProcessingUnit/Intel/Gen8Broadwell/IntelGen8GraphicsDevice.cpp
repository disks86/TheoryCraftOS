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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Packets.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Surface.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen8 {

namespace st = intel_eu::shader_target;
namespace en = pkt::enums;
using graphics::RecordedCommandType;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kClearVertexStride = 16;
constexpr uint32_t kClearVertices = 6;
constexpr uint32_t kNullBufferIndex = kFrameMaxVertexBuffers - 1u;   // the slot no attribute uses (kGdVertexBuffers is one less)

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1u) / alignment * alignment; }

// The clear kernels: the vertex kernel places the rectangle's corners at the depth of CONST[0].x; the fragment kernel for n targets
// writes CONST[0] into each of them (n = 0: a depth-only pass, a kernel with no colour output).
constexpr char kClearVs[] =
    "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0]\nDCL TEMP[0]\nMOV TEMP[0], IN[0]\nMOV TEMP[0].z, CONST[0].xxxx\n"
    "MOV OUT[0], TEMP[0]\nEND\n";

// The two triangles over the clip rectangle (x, y, 0, 1).
constexpr float kClearCorners[kClearVertices][4] = {{-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}, {-1, 1, 0, 1}};

// Appends `text` to `out` at `*at`; false when it does not fit.
[[nodiscard]] bool append(ArrayView<char> out, uint32_t* at, StringView text) {
  if (text.size() > out.size() - *at) [[unlikely]] return false;
  for (uint64_t i = 0; i < text.size(); ++i) out[*at + i] = text[i];
  *at += static_cast<uint32_t>(text.size());
  return true;
}

// 0xAARRGGBB against a pixel of an image's memory: B8G8R8A8 is the same dword, R8G8B8A8 has red and blue exchanged.
constexpr uint32_t swap_red_blue(uint32_t p) { return (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu); }

struct ColorFormat {
  graphics::Format format;
  uint32_t surface;
  bool srgb;
};
constexpr ColorFormat kColorFormats[] = {
    {graphics::Format::B8G8R8A8Unorm, fmt::kB8g8r8a8Unorm, false},
    {graphics::Format::R8G8B8A8Unorm, fmt::kR8g8b8a8Unorm, false},
    {graphics::Format::B8G8R8A8Srgb, fmt::kB8g8r8a8UnormSrgb, true},
    {graphics::Format::R8G8B8A8Srgb, fmt::kR8g8b8a8UnormSrgb, true},
};

const ColorFormat* color_format(graphics::Format format) {
  for (const ColorFormat& f : kColorFormats)
    if (f.format == format) return &f;
  return nullptr;
}

// A vertex attribute format as a VERTEX_ELEMENT_STATE source format: the formats the frame's elements take (32-bit floats and
// integers, four normalised bytes). False for the others.
[[nodiscard]] bool vertex_format(graphics::VertexFormat format, uint32_t* surface, uint32_t* components, bool* integer) {
  using graphics::VertexFormat;
  static constexpr uint32_t kFloat[4] = {fmt::kR32Float, fmt::kR32g32Float, fmt::kR32g32b32Float, fmt::kR32g32b32a32Float};
  static constexpr uint32_t kUint[4] = {fmt::kR32Uint, fmt::kR32g32Uint, fmt::kR32g32b32Uint, fmt::kR32g32b32a32Uint};
  static constexpr uint32_t kSint[4] = {fmt::kR32Sint, fmt::kR32g32Sint, fmt::kR32g32b32Sint, fmt::kR32g32b32a32Sint};
  const uint32_t v = static_cast<uint32_t>(format);
  if (v <= static_cast<uint32_t>(VertexFormat::Float4)) {
    *surface = kFloat[v];
    *components = v + 1u;
    *integer = false;
    return true;
  }
  if (v >= static_cast<uint32_t>(VertexFormat::Uint32x1) && v <= static_cast<uint32_t>(VertexFormat::Uint32x4)) {
    *surface = kUint[v - static_cast<uint32_t>(VertexFormat::Uint32x1)];
    *components = v - static_cast<uint32_t>(VertexFormat::Uint32x1) + 1u;
    *integer = true;
    return true;
  }
  if (v >= static_cast<uint32_t>(VertexFormat::Sint32x1) && v <= static_cast<uint32_t>(VertexFormat::Sint32x4)) {
    *surface = kSint[v - static_cast<uint32_t>(VertexFormat::Sint32x1)];
    *components = v - static_cast<uint32_t>(VertexFormat::Sint32x1) + 1u;
    *integer = true;
    return true;
  }
  if (format == VertexFormat::Unorm8x4) {
    *surface = fmt::kR8g8b8a8Unorm;
    *components = 4;
    *integer = false;
    return true;
  }
  return false;
}

// BLENDFACTOR of a factor; false for the dual-source ones (not offered).
[[nodiscard]] bool blend_factor(graphics::BlendFactor f, uint32_t* out) {
  namespace bf = en::c3d_color_buffer_blend_factor;
  using graphics::BlendFactor;
  static constexpr uint32_t kTable[graphics::kBlendFactorCount] = {
      bf::kZero,      bf::kOne,          bf::kSrcColor,     bf::kInvSrcColor,     bf::kSrcAlpha,        bf::kInvSrcAlpha, bf::kDstColor,
      bf::kInvDstColor, bf::kDstAlpha,   bf::kInvDstAlpha,  bf::kSrcAlphaSaturate, bf::kConstColor,     bf::kInvConstColor,
      bf::kConstAlpha, bf::kInvConstAlpha, 0, 0, 0, 0};
  const uint32_t i = static_cast<uint32_t>(f);
  if (i >= graphics::kBlendFactorCount || graphics::is_dual_source_blend_factor(f)) [[unlikely]] return false;
  *out = kTable[i];
  return true;
}

uint32_t blend_function(graphics::BlendOp op) {
  namespace bf = en::c3d_color_buffer_blend_function;
  static constexpr uint32_t kTable[5] = {bf::kAdd, bf::kSubtract, bf::kReverseSubtract, bf::kMin, bf::kMax};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 5 ? kTable[i] : bf::kAdd;
}

uint32_t compare_function(graphics::CompareOp op) {
  namespace cf = en::c3d_compare_function;
  static constexpr uint32_t kTable[8] = {cf::kNever, cf::kLess, cf::kEqual, cf::kLequal, cf::kGreater, cf::kNotequal, cf::kGequal, cf::kAlways};
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 8 ? kTable[i] : cf::kLequal;
}

uint32_t address_mode(graphics::AddressMode mode) {
  namespace tc = en::texture_coordinate_mode;
  static constexpr uint32_t kTable[5] = {tc::kWrap, tc::kClamp, tc::kMirror, tc::kClampBorder, tc::kMirrorOnce};
  const uint32_t i = static_cast<uint32_t>(mode);
  return i < 5 ? kTable[i] : tc::kWrap;
}

// A pipeline's blend state for one target as the frame takes it. `over`: the pipeline's plain source-over shorthand applies (not
// custom, alpha_blend). False for a dual-source factor.
[[nodiscard]] bool frame_blend(const graphics::BlendState& b, bool over, Gen8FrameBlend* out) {
  namespace bf = en::c3d_color_buffer_blend_factor;
  Gen8FrameBlend f;
  if (!b.custom) {
    // result = source * alpha + destination * (1 - alpha); alpha = source alpha + destination alpha * (1 - source alpha).
    f.enable = over;
    if (over) {
      f.source = bf::kSrcAlpha;
      f.destination = bf::kInvSrcAlpha;
      f.source_alpha = bf::kOne;
      f.destination_alpha = bf::kInvSrcAlpha;
    }
    f.write_mask = 0xF;
    *out = f;
    return true;
  }
  f.enable = b.enable;
  if (!blend_factor(b.src_color, &f.source) || !blend_factor(b.dst_color, &f.destination) || !blend_factor(b.src_alpha, &f.source_alpha) ||
      !blend_factor(b.dst_alpha, &f.destination_alpha)) [[unlikely]]
    return false;
  f.color_function = blend_function(b.color_op);
  f.alpha_function = blend_function(b.alpha_op);
  f.write_mask = b.write_mask & 0xFu;
  *out = f;
  return true;
}

// The object of `hive` that the interface pointer `p` names, or nullptr when `p` is not one of the hive's live objects (another device's,
// a destroyed one, or garbage). The cast to T is only an address to look up: it is used as a T, and turned back into its base to make
// sure the base is where `p` points, only once the hive says a live T is at that address. A static_cast would assume the object is a T
// before that is known.
template <typename T, typename Base>
T* live_of(const Hive<T>& hive, Base* p) {
  if (p == nullptr) return nullptr;
  T* candidate = reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(p));
  if (!hive.contains(candidate)) return nullptr;
  return static_cast<const Base*>(candidate) == p ? candidate : nullptr;
}

}  // namespace

const char* gen8_gd_failure_name(Gen8GdFailure failure) {
  switch (failure) {
    case Gen8GdFailure::None: return "none";
    case Gen8GdFailure::NotReady: return "not ready";
    case Gen8GdFailure::NotRecorded: return "not recorded";
    case Gen8GdFailure::BadPass: return "bad pass";
    case Gen8GdFailure::BadDraw: return "bad draw";
    case Gen8GdFailure::StateRefused: return "state refused";
    case Gen8GdFailure::TextureRefused: return "texture refused";
    case Gen8GdFailure::ShaderRefused: return "shader refused";
    case Gen8GdFailure::TooLarge: return "too large";
    case Gen8GdFailure::OutOfMemory: return "out of memory";
    case Gen8GdFailure::SubmitRefused: return "submit refused";
    case Gen8GdFailure::JobFailed: return "job failed";
    case Gen8GdFailure::Unsupported: return "unsupported";
    case Gen8GdFailure::NoDisplay: return "no display";
  }
  return "?";
}

// ---------------------------------------------------------------- images

bool Gen8GdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t width = desc_.extent.width, height = desc_.extent.height;
  if (depth() || out.size() < width * height || !memory_.valid()) [[unlikely]] return false;
  memory_.invalidate();
  const ArrayView<uint32_t> words = memory_.dwords();
  const uint64_t pitch = pitch_ / 4u;
  const bool swap = red_first();
  for (uint64_t y = 0; y < height; ++y) {
    const ArrayView<uint32_t> row = words.subview(y * pitch, width);
    const ArrayView<uint32_t> to = out.subview(y * width, width);
    for (uint64_t x = 0; x < width; ++x) to[x] = swap ? swap_red_blue(row[x]) : row[x];
  }
  return true;
}

bool Gen8GdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  const uint64_t width = desc_.extent.width, height = desc_.extent.height;
  if (pixels.size() != width * height) [[unlikely]] return false;
  return write_rect(graphics::Rect2D{0, 0, desc_.extent.width, desc_.extent.height}, pixels, desc_.extent.width);
}

bool Gen8GdImage::write_rect(const graphics::Rect2D& area, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  if (depth() || !memory_.valid() || area.x < 0 || area.y < 0 || area.width == 0 || area.height == 0 || pitch < area.width) [[unlikely]]
    return false;
  const uint64_t x0 = static_cast<uint32_t>(area.x), y0 = static_cast<uint32_t>(area.y);
  if (x0 > desc_.extent.width || area.width > desc_.extent.width - x0 || y0 > desc_.extent.height || area.height > desc_.extent.height - y0)
      [[unlikely]]
    return false;
  const uint64_t needed = uint64_t{area.height - 1u} * pitch + area.width;
  if (pixels.size() < needed) [[unlikely]] return false;
  const ArrayView<uint32_t> words = memory_.dwords();
  const uint64_t row_pitch = pitch_ / 4u;
  const bool swap = red_first();
  for (uint64_t y = 0; y < area.height; ++y) {
    const ArrayView<uint32_t> row = words.subview((y0 + y) * row_pitch + x0, area.width);
    const ArrayView<const uint32_t> from = pixels.subview(y * pitch, area.width);
    for (uint64_t x = 0; x < area.width; ++x) row[x] = swap ? swap_red_blue(from[x]) : from[x];
  }
  memory_.clean();
  return true;
}

// ---------------------------------------------------------------- the device

// What the recording has set so far (the state of one replay; a pass starts with no pipeline and the pass's whole viewport and
// scissor, the other state carries over).
struct IntelGen8GraphicsDevice::DrawState {
  struct VertexBinding {
    graphics::IBuffer* buffer = nullptr;
    uint64_t offset = 0;
  };
  struct TextureBinding {
    graphics::IImage* image = nullptr;
    graphics::SamplerDesc sampler;
    bool view = false;
  };
  const Gen8GdPipeline* pipeline = nullptr;          // the pass's pipeline (none at the start of a pass)
  const graphics::IPipeline* bound_pipeline = nullptr;
  VertexBinding vertex[kGdVertexBuffers];
  graphics::IBuffer* index = nullptr;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint64_t index_offset = 0;
  ConstByteView constants;   // into the recording's constant block
  TextureBinding textures[kGdTextureUnits];
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  // The pass.
  Gen8FramePass pass;
};

IntelGen8GraphicsDevice::IntelGen8GraphicsDevice(allocators::IAllocator& allocator, IntelGen8Gt& gt)
    : allocator_(allocator),
      gt_(gt),
      device_(gt.device()),
      limits_(gen8_limits(gt.device())),
      backend_(allocator, gt.device().platform == Gen8Platform::Cherryview
                              ? intel_eu::platform_device_traits(intel_eu::Platform::Cherryview)
                                    .value_or(intel_eu::default_device_traits(intel_eu::Generation::Gen8))
                              : intel_eu::default_device_traits(intel_eu::Generation::Gen8)),
      mocs_(gen8_mocs(gt.device().platform, Gen8MocsUse::Default)),
      buffers_(allocator),
      images_(allocator),
      modules_(allocator),
      pipelines_(allocator),
      recordings_(allocator) {}

bool IntelGen8GraphicsDevice::fail(Gen8GdFailure failure, uint32_t line) {
  failure_ = failure;
  failure_line_ = line;
  return false;
}

bool IntelGen8GraphicsDevice::fail_status(MemStatus status, uint32_t line) {
  failure_status_ = status;
  const Gen8GdFailure f = status == MemStatus::OutOfMemory   ? Gen8GdFailure::OutOfMemory
                          : status == MemStatus::NoSpace     ? Gen8GdFailure::TooLarge
                          : status == MemStatus::Unsupported ? Gen8GdFailure::Unsupported
                                                             : Gen8GdFailure::StateRefused;
  return fail(f, line);
}

bool IntelGen8GraphicsDevice::allocate(Gen8GgttBuffer& memory, uint64_t bytes) {
  const uint64_t rounded = round_up(bytes, kPage);
  if (rounded == 0) [[unlikely]] return fail(Gen8GdFailure::TooLarge);
  const MemStatus s = memory.allocate(allocator_, gt_.ggtt(), rounded, CacheLevel::Cached);
  if (s != MemStatus::Ok) [[unlikely]] return fail_status(s);
  return true;
}

uint64_t IntelGen8GraphicsDevice::live_objects() const {
  return buffers_.count() + images_.count() + modules_.count() + pipelines_.count() + recordings_.count();
}

bool IntelGen8GraphicsDevice::initialize() {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (ready_) return true;
  if (!gt_.running() || (gt_.engines() & engine_bit(Gen8Engine::Rcs)) == 0) [[unlikely]] return fail(Gen8GdFailure::NotReady);
  kernels_ = UniquePointer<RangeAllocator<256>>::make(allocator_);
  if (!kernels_ || !kernels_->reset(kGdKernelAlignment, kGdHeapBytes - kGdKernelAlignment)) [[unlikely]] {
    release_all();
    return fail(Gen8GdFailure::OutOfMemory);
  }
  if (!allocate(frame_, kFrameBytes) || !allocate(heap_, kGdHeapBytes) || !allocate(clear_vertices_, kPage)) [[unlikely]] {
    const Gen8GdFailure f = failure_;
    const uint32_t line = failure_line_;
    release_all();
    return fail(f, line);
  }
  // The clear rectangle.
  ArrayView<float> corners;
  if (!clear_vertices_.view().first(sizeof kClearCorners).try_cast<float>(&corners)) [[unlikely]] {
    release_all();
    return fail(Gen8GdFailure::StateRefused);
  }
  for (uint32_t v = 0; v < kClearVertices; ++v)
    for (uint32_t c = 0; c < 4; ++c) corners[v * 4u + c] = kClearCorners[v][c];
  clear_vertices_.clean();
  if (!compile(clear_vs_, gpu::ShaderBackendStage::Vertex, StringView(kClearVs, sizeof(kClearVs) - 1))) [[unlikely]] {
    const Gen8GdFailure f = failure_;
    const uint32_t line = failure_line_;
    release_all();
    return fail(f, line);
  }
  ready_ = true;
  return true;
}

void IntelGen8GraphicsDevice::drop_context() {
  if (context_) gt_.destroy_context(context_);
  context_ = UniquePointer<IntelGen8Context>();
}

void IntelGen8GraphicsDevice::release_all() {
  recordings_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  drop_context();
  release_kernel(clear_vs_);
  for (Gen8GdShaderModule& m : clear_fs_) release_kernel(m);
  frame_.release();
  heap_.release();
  clear_vertices_.release();
  vs_scratch_ = UniquePointer<Gen8GgttBuffer>();
  ps_scratch_ = UniquePointer<Gen8GgttBuffer>();
  kernels_ = UniquePointer<RangeAllocator<256>>();
  ready_ = false;
}

void IntelGen8GraphicsDevice::shutdown() {
  kernel::ScopedMutex lock(lock_);
  if (!ready_ && !kernels_ && !frame_.valid()) return;
  release_all();
}

void IntelGen8GraphicsDevice::suspend() {
  kernel::ScopedMutex lock(lock_);   // a submission in progress ends first
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
}

void IntelGen8GraphicsDevice::resume() {
  kernel::ScopedMutex lock(lock_);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

graphics::DeviceInfo IntelGen8GraphicsDevice::info() const {
  graphics::DeviceInfo i{};
  i.name = device_.platform == Gen8Platform::Cherryview ? "Intel Cherryview graphics (Gen8)" : "Intel Broadwell graphics (Gen8)";
  i.kind = graphics::DeviceKind::Gpu;
  i.accelerated = true;
  i.max_push_constant_bytes = kGdPushConstantBytes;
  i.features = graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
               graphics::kFeatureIndependentBlend | graphics::kFeatureAddressModes | graphics::kFeatureSrgbFormats;
  i.blend_constant = true;
  i.limits.vertex_attributes = kGdVertexInputs;
  i.limits.varyings = kGdVaryings;
  i.limits.texture_units = kGdTextureUnits;
  i.limits.color_targets = kGdColorTargets;
  i.limits.vertex_buffers = kGdVertexBuffers;
  return i;
}

// ---------------------------------------------------------------- resources

graphics::IBuffer* IntelGen8GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen8GdFailure::NotReady);
  if (size == 0 || size > kGdMaxBufferBytes) [[unlikely]] return refuse(Gen8GdFailure::TooLarge);
  // Storage, stream output and bound constant buffers belong to features this device does not offer.
  if ((usage & (graphics::kBufferStorage | graphics::kBufferStreamOutput | graphics::kBufferConstant)) != 0) [[unlikely]]
    return refuse(Gen8GdFailure::Unsupported);
  Gen8GdBuffer* b = buffers_.emplace(size, usage);
  if (b == nullptr) [[unlikely]] return refuse(Gen8GdFailure::OutOfMemory);
  if (!allocate(b->memory_, size)) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void IntelGen8GraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  kernel::ScopedMutex lock(lock_);
  Gen8GdBuffer* b = live_of(buffers_, buffer);
  if (b == nullptr) return;
  (void)buffers_.erase(b);   // the GGTT range back, then the memory
}

graphics::IImage* IntelGen8GraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen8GdFailure::NotReady);
  const uint32_t w = desc.extent.width, h = desc.extent.height;
  if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return refuse(Gen8GdFailure::TooLarge);
  if (desc.mip_levels != 1 || desc.kind != graphics::TextureKind::Texture2D || desc.layers != 1 || desc.samples != 1 || desc.stencil ||
      desc.centre_samples) [[unlikely]]
    return refuse(Gen8GdFailure::Unsupported);
  const bool is_depth = desc.format == graphics::Format::D32Float;
  uint32_t surface = 0, tile = pkt::render_surface_state::kTileModeLinear;
  uint64_t pitch = 0, rows = 0;
  if (is_depth) {
    // A depth attachment only (DeviceLimits::sampled_depth is off): Y-tiled (11.5), whole tiles of 128 bytes by 32 rows.
    if (desc.usage != graphics::kImageDepthAttachment) [[unlikely]] return refuse(Gen8GdFailure::Unsupported);
    const Gen8TileShape t = gen8_tile_shape(Gen8Tiling::Y);
    pitch = round_up(uint64_t{w} * 4u, t.width_bytes);
    rows = round_up(h, t.rows);
    surface = fmt::kR32Float;
    tile = pkt::render_surface_state::kTileModeYmajor;
  } else {
    const ColorFormat* f = color_format(desc.format);
    const uint32_t allowed = graphics::kImageColorAttachment | graphics::kImageSampled | graphics::kImagePresent;
    if (f == nullptr || desc.usage == 0 || (desc.usage & ~allowed) != 0) [[unlikely]] return refuse(Gen8GdFailure::Unsupported);
    // Linear; rows 64-byte aligned, and the height padded to VALIGN 4 (9.6) for what the sampler reads around the last row.
    Gen8Alignment a{};
    if (!gen8_surface_alignment(Gen8SurfaceKind::Color, 1, 1, &a)) [[unlikely]] return refuse(Gen8GdFailure::StateRefused);
    pitch = round_up(uint64_t{w} * 4u, 64);
    rows = round_up(h, a.vertical);
    surface = f->surface;
  }
  Gen8GdImage* image = images_.emplace(desc);
  if (image == nullptr) [[unlikely]] return refuse(Gen8GdFailure::OutOfMemory);
  image->pitch_ = static_cast<uint32_t>(pitch);
  image->surface_format_ = surface;
  image->tile_mode_ = tile;
  if (!allocate(image->memory_, pitch * rows)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  if (is_depth) {
    // 1.0 everywhere (whatever the tiling: every dword is one depth value): nothing in front until the first clear.
    for (uint32_t& word : image->memory_.dwords()) word = 0x3f800000u;
  }
  image->memory_.clean();
  return image;
}

void IntelGen8GraphicsDevice::destroy_image(graphics::IImage* image) {
  kernel::ScopedMutex lock(lock_);
  Gen8GdImage* i = live_of(images_, image);
  if (i == nullptr) return;
  (void)images_.erase(i);
}

bool IntelGen8GraphicsDevice::compile(Gen8GdShaderModule& module, gpu::ShaderBackendStage stage, StringView text, uint32_t targets) {
  gpu::ShaderBinary binary(allocator_);
  gpu::ShaderOptions options;
  options.color_targets = targets;
  const gpu::ShaderError e = backend_.compile(gpu::ShaderSource{stage, text, nullptr}, options, binary);
  if (e != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return fail(e == gpu::ShaderError::Unsupported ? Gen8GdFailure::Unsupported
                : e == gpu::ShaderError::OutOfMemory ? Gen8GdFailure::OutOfMemory
                : e == gpu::ShaderError::TooLarge    ? Gen8GdFailure::TooLarge
                                                      : Gen8GdFailure::ShaderRefused);
  }
  const gpu::ShaderMetadata& m = binary.metadata;
  if (m.constant_rows * 16u > kGdPushConstantBytes) [[unlikely]] {
    shader_message_ = "the program reads constants past CONST[127]";
    return fail(Gen8GdFailure::Unsupported);
  }
  const uint64_t code = binary.code.size();
  const uint64_t bytes = code + m.target[st::kPrefetchPadding];
  if (code == 0 || bytes > kGdHeapBytes) [[unlikely]] return fail(Gen8GdFailure::TooLarge);
  const Optional<uint64_t> at = kernels_->allocate(bytes, kGdKernelAlignment);
  if (!at.has_value()) [[unlikely]] return fail(Gen8GdFailure::TooLarge);
  ByteView place;
  if (!heap_.view().try_subview(at.value(), bytes, &place) || !place.first(code).copy_from(binary.code.view())) [[unlikely]] {
    (void)kernels_->release(at.value());
    return fail(Gen8GdFailure::TooLarge);
  }
  place.subview(code, bytes - code).fill(0);   // the prefetch padding (section 16)
  heap_.clean();
  module.metadata_ = m;
  module.kernel_ = at.value();
  module.placed_ = true;
  return true;
}

void IntelGen8GraphicsDevice::release_kernel(Gen8GdShaderModule& module) {
  if (module.placed_ && kernels_) (void)kernels_->release(module.kernel_);
  module.placed_ = false;
  module.kernel_ = 0;
}

// The fragment kernel of the clears into `targets` colour targets, compiled at its first use.
bool IntelGen8GraphicsDevice::clear_kernel(uint32_t targets, const Gen8GdShaderModule** out) {
  if (targets > kGdColorTargets) [[unlikely]] return fail(Gen8GdFailure::BadPass);
  Gen8GdShaderModule& module = clear_fs_[targets];
  if (!module.placed_) {
    char text[512];
    const ArrayView<char> buffer(text, sizeof text);
    uint32_t at = 0;
    bool ok = append(buffer, &at, StringView("FRAG\nDCL CONST[0]\n"));
    for (uint32_t t = 0; t < targets; ++t) {
      const char digit[1] = {static_cast<char>('0' + t)};
      ok = ok && append(buffer, &at, StringView("DCL OUT[")) && append(buffer, &at, StringView(digit, 1)) &&
           append(buffer, &at, StringView("], COLOR[")) && append(buffer, &at, StringView(digit, 1)) && append(buffer, &at, StringView("]\n"));
    }
    for (uint32_t t = 0; t < targets; ++t) {
      const char digit[1] = {static_cast<char>('0' + t)};
      ok = ok && append(buffer, &at, StringView("MOV OUT[")) && append(buffer, &at, StringView(digit, 1)) &&
           append(buffer, &at, StringView("], CONST[0]\n"));
    }
    ok = ok && append(buffer, &at, StringView("END\n"));
    if (!ok) [[unlikely]] return fail(Gen8GdFailure::StateRefused);
    if (!compile(module, gpu::ShaderBackendStage::Fragment, StringView(text, at), targets == 0 ? 1u : targets)) [[unlikely]] return false;
  }
  *out = &module;
  return true;
}

// The scratch space of a stage (11.6) large enough for kernels of `per_thread` bytes on every thread the stage may run. The buffer only
// grows; no frame is in flight here (every submit waits for its frames).
bool IntelGen8GraphicsDevice::ensure_scratch(UniquePointer<Gen8GgttBuffer>& scratch, uint32_t per_thread, uint32_t threads) {
  if (per_thread == 0) return true;
  if (per_thread > kScratchMaxBytes) [[unlikely]] return fail(Gen8GdFailure::TooLarge);
  uint32_t size = kScratchMinBytes;
  while (size < per_thread) size <<= 1;
  uint64_t total = 0;
  if (!gen8_scratch_buffer_bytes(size, threads, &total) || total > kGdMaxScratchBytes) [[unlikely]] return fail(Gen8GdFailure::TooLarge);
  if (scratch && scratch->bytes() >= total) return true;
  // The larger buffer first: the pipelines made so far keep the old one if this fails.
  UniquePointer<Gen8GgttBuffer> grown = UniquePointer<Gen8GgttBuffer>::make(allocator_);
  if (!grown) [[unlikely]] return fail(Gen8GdFailure::OutOfMemory);
  if (!allocate(*grown, total)) [[unlikely]] return false;
  scratch = static_cast<UniquePointer<Gen8GgttBuffer>&&>(grown);
  return true;
}

graphics::IShaderModule* IntelGen8GraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  shader_message_ = "";
  if (!ready_) [[unlikely]] return refuse(Gen8GdFailure::NotReady);
  if (desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "only TGSI programs run on this device";
    return refuse(Gen8GdFailure::Unsupported);
  }
  // What the module asks of features this device does not offer.
  if (desc.sampler_constants || desc.rasterizer_ordered || desc.writes_point_size || desc.sample_shading || desc.writes_coverage) [[unlikely]] {
    shader_message_ = "the program needs a feature this device does not offer";
    return refuse(Gen8GdFailure::Unsupported);
  }
  gpu::ShaderBackendStage stage;
  if (desc.stage == graphics::ShaderStage::Vertex) stage = gpu::ShaderBackendStage::Vertex;
  else if (desc.stage == graphics::ShaderStage::Fragment) stage = gpu::ShaderBackendStage::Fragment;
  else [[unlikely]] return refuse(Gen8GdFailure::Unsupported);
  Gen8GdShaderModule* module = modules_.emplace(desc.stage);
  if (module == nullptr) [[unlikely]] return refuse(Gen8GdFailure::OutOfMemory);
  module->gl_ = desc.tgsi_gl;
  // The text is kept for the pipelines that compile the fragment program again for their targets.
  module->text_ = UniquePointer<String>::make(allocator_, allocator_);
  if (!module->text_ || !module->text_->assign(StringView(desc.tgsi))) [[unlikely]] {
    (void)modules_.erase(module);
    return refuse(Gen8GdFailure::OutOfMemory);
  }
  if (!compile(*module, stage, StringView(desc.tgsi))) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void IntelGen8GraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  kernel::ScopedMutex lock(lock_);
  Gen8GdShaderModule* m = live_of(modules_, module);
  if (m == nullptr || m->destroyed_) return;
  if (m->users_ != 0) {
    // Pipelines still run its kernel: the handle is dead from now on, the kernel stays until the last of them goes.
    m->destroyed_ = true;
    return;
  }
  release_kernel(*m);
  (void)modules_.erase(m);
}

void IntelGen8GraphicsDevice::drop_module_user(Gen8GdShaderModule* module) {
  if (module == nullptr) return;
  if (module->users_ != 0) --module->users_;
  if (module->users_ == 0 && module->destroyed_) {
    release_kernel(*module);
    (void)modules_.erase(module);
  }
}

void IntelGen8GraphicsDevice::release_pipeline(Gen8GdPipeline* pipeline) {
  release_kernel(pipeline->own_fs);
  Gen8GdShaderModule* vs = pipeline->used_vs;
  Gen8GdShaderModule* fs = pipeline->used_fs;
  (void)pipelines_.erase(pipeline);
  drop_module_user(vs);
  drop_module_user(fs);
}

graphics::IPipeline* IntelGen8GraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen8GdFailure::NotReady);
  Gen8GdShaderModule* const vs_module = live_of(modules_, desc.vertex_shader);
  Gen8GdShaderModule* const fs_module = live_of(modules_, desc.fragment_shader);
  if (vs_module == nullptr || fs_module == nullptr || vs_module->destroyed_ || fs_module->destroyed_ ||
      vs_module->stage() != graphics::ShaderStage::Vertex || fs_module->stage() != graphics::ShaderStage::Fragment) [[unlikely]]
    return refuse(Gen8GdFailure::ShaderRefused);
  const Gen8GdShaderModule* vs = vs_module;
  const Gen8GdShaderModule* fs = fs_module;
  // Stages and states of features this device does not offer.
  const bool other_stages = desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool raster = desc.multisample || desc.alpha_to_coverage || desc.conservative || desc.fill_mode != graphics::FillMode::Solid ||
                      desc.separate_back_fill || desc.forced_samples != 0 || desc.points.enable || desc.clip_distances != 0 ||
                      desc.cull_distances != 0 || desc.depth_bias.enabled() || desc.depth_bias_slope != 0 || desc.depth_bias_units != 0;
  const bool output = desc.stencil.enable || desc.separate_back_stencil || desc.logic_op_enable || desc.stream_output_count != 0;
  if (other_stages || stores || raster || output) [[unlikely]] return refuse(Gen8GdFailure::Unsupported);
  if (desc.color_target_count > kGdColorTargets) [[unlikely]] return refuse(Gen8GdFailure::Unsupported);
  Gen8GdPipeline* p = pipelines_.emplace();
  if (p == nullptr) [[unlikely]] return refuse(Gen8GdFailure::OutOfMemory);
  const auto refuse_with = [&](Gen8GdFailure f, uint32_t line = __builtin_LINE()) {
    release_kernel(p->own_fs);
    (void)pipelines_.erase(p);
    return refuse(f, line);
  };
  // A fragment kernel for more than one target is the pipeline's own: the render target writes depend on the targets bound (the
  // message header, and COLOR[0] written to every target with FS_COLOR0_WRITES_ALL_CBUFS).
  if (desc.color_target_count > 1) {
    if (!compile(p->own_fs, gpu::ShaderBackendStage::Fragment, fs->text(), desc.color_target_count)) [[unlikely]] {
      const Gen8GdFailure f = failure_;
      const uint32_t line = failure_line_;
      return refuse_with(f, line);
    }
    p->own_fs.gl_ = fs->gl();
    fs = &p->own_fs;
  }
  const gpu::ShaderMetadata& vm = vs->metadata();
  const gpu::ShaderMetadata& fm = fs->metadata();
  // Textures: every unit a kernel samples within texture_count.
  const uint32_t used = vm.samplers_used | fm.samplers_used;
  const uint32_t needed = used == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(used));
  if (desc.texture_count > kGdTextureUnits || desc.texture_count < needed) [[unlikely]] return refuse_with(Gen8GdFailure::TextureRefused);
  if (desc.varying_count > kGdVaryings || desc.attribute_count > graphics::kMaxVertexAttributes || desc.color_target_count > kGdColorTargets)
      [[unlikely]]
    return refuse_with(Gen8GdFailure::Unsupported);
  // The kernel's vertex elements (the SGV element last, when it reads VertexID or InstanceID).
  const uint32_t elements = vm.target[st::kVertexElements];
  const bool has_sgv = vm.target[st::kSgvElement] != st::kNone;
  if (elements == 0 || elements > kFrameMaxElements || (has_sgv && vm.target[st::kSgvElement] != elements - 1u)) [[unlikely]] {
    shader_message_ = elements == 0 ? "the vertex program reads no input" : "the vertex program has more inputs than the device takes";
    return refuse_with(Gen8GdFailure::Unsupported);
  }
  const uint32_t rt_mask = fm.target[st::kRenderTargetMask];
  const uint32_t rts = rt_mask == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(rt_mask));
  if (rts > kGdColorTargets) [[unlikely]] return refuse_with(Gen8GdFailure::Unsupported);

  // The slots' strides (VERTEX_BUFFER_STATE pitch, 0 to 2048).
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    p->strides[slot] = slot == 0 ? desc.vertex_stride : desc.slot_strides[slot];
    if (p->strides[slot] > 2048u) [[unlikely]] return refuse_with(Gen8GdFailure::BadDraw);
  }
  for (uint32_t i = 0; i < desc.attribute_count; ++i)
    for (uint32_t j = 0; j < i; ++j)
      if (desc.attributes[i].location == desc.attributes[j].location) [[unlikely]] return refuse_with(Gen8GdFailure::BadDraw);
  // Element e is the kernel input whose location is e; it takes the attribute of that input's register.
  p->element_count = elements - (has_sgv ? 1u : 0u);
  uint32_t filled = 0;
  for (uint32_t i = 0; i < vm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint16_t e = vm.inputs[i].location;
    if (e == gpu::ShaderLink::kNoLocation) continue;
    if (e >= p->element_count) [[unlikely]] return refuse_with(Gen8GdFailure::ShaderRefused);
    const graphics::VertexAttribute* a = nullptr;
    for (uint32_t k = 0; k < desc.attribute_count; ++k)
      if (desc.attributes[k].location == i) a = &desc.attributes[k];
    if (a == nullptr) [[unlikely]] {
      shader_message_ = "a vertex input has no attribute";
      return refuse_with(Gen8GdFailure::BadDraw);
    }
    uint32_t format = 0, components = 0;
    bool integer = false;
    if (!vertex_format(a->format, &format, &components, &integer)) [[unlikely]] return refuse_with(Gen8GdFailure::Unsupported);
    const uint32_t bytes = graphics::vertex_format_bytes(a->format);
    if (a->slot >= kGdVertexBuffers || !gen8_vertex_element_offset_ok(a->offset) ||
        (p->strides[a->slot] != 0 && (a->offset > p->strides[a->slot] || bytes > p->strides[a->slot] - a->offset))) [[unlikely]]
      return refuse_with(Gen8GdFailure::BadDraw);
    Gen8GdElement& out = p->elements[e];
    out.slot = a->slot;
    out.element = Gen8FrameElement{a->slot, a->offset, format, components, integer, a->per_instance, 1};
    // A step rate of 0: every instance reads the first instance's element. The hardware divides the instance number by the rate, so the
    // largest rate gives 0 for every instance a draw can have.
    if (a->per_instance) out.element.step_rate = a->step_rate == 0 ? 0xFFFFFFFFu : a->step_rate;
    p->slot_mask |= 1u << a->slot;
    filled |= 1u << e;
  }
  if (filled != (p->element_count == 0 ? 0u : (1u << p->element_count) - 1u)) [[unlikely]] return refuse_with(Gen8GdFailure::ShaderRefused);
  // The stages linked by semantic (an input no output writes reads 0).
  Gen8FrameDraw link;
  if (gen8_link_stages(vm, fm, &link) != MemStatus::Ok) [[unlikely]] {
    shader_message_ = "the stages do not link";
    return refuse_with(Gen8GdFailure::ShaderRefused);
  }
  for (uint32_t k = 0; k < kFrameMaxSetupInputs; ++k) p->setup_source[k] = link.setup_source[k];
  p->flat_inputs = link.flat_inputs;
  // Blending: target 0 (and every target without independent blending) the pipeline's state, the others their own.
  for (uint32_t t = 0; t < kFrameMaxColorTargets; ++t) {
    const bool own = desc.independent_blend && t > 0;
    const graphics::BlendState& b = own ? desc.target_blend[t - 1] : desc.blend;
    const bool over = !own && !b.custom && desc.alpha_blend;
    if (!frame_blend(b, over, &p->blend[t])) [[unlikely]] return refuse_with(Gen8GdFailure::Unsupported);
  }
  for (uint32_t c = 0; c < 4; ++c) p->blend_constant[c] = desc.blend.constant[c];
  namespace rs = pkt::c3dstate_raster;
  p->cull_mode = desc.cull_mode == graphics::CullMode::Back    ? rs::kCullModeBack
                 : desc.cull_mode == graphics::CullMode::Front ? rs::kCullModeFront
                                                               : rs::kCullModeNone;
  p->front_ccw = desc.front_face == graphics::FrontFace::CounterClockwise;
  p->provoking_last = desc.provoking_last || fs->gl();
  p->depth_clip = desc.depth_clip;
  p->depth_test = desc.depth_test;
  p->depth_write = desc.depth_test && desc.depth_write;   // without the test nothing is written (as Direct3D and Vulkan have it)
  p->depth_function = compare_function(desc.depth_compare);
  p->vs = vs;
  p->fs = fs;
  p->texture_count = desc.texture_count;
  p->color_targets = rts;
  const uint32_t rows = vm.constant_rows > fm.constant_rows ? vm.constant_rows : fm.constant_rows;
  p->constant_bytes_ = rows * 16u;
  // Scratch space for kernels that spill (11.6).
  if (!ensure_scratch(vs_scratch_, vm.target[st::kScratchBytes], limits_.max_vs_threads) ||
      !ensure_scratch(ps_scratch_, fm.target[st::kScratchBytes], limits_.max_ps_threads)) [[unlikely]] {
    const Gen8GdFailure f = failure_;
    const uint32_t line = failure_line_;
    return refuse_with(f, line);
  }
  // The modules stay while the pipeline runs their kernels (destroy_shader_module only marks them).
  p->used_vs = vs_module;
  ++vs_module->users_;
  if (fs == fs_module) {
    p->used_fs = fs_module;
    ++fs_module->users_;
  }
  return p;
}

void IntelGen8GraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  kernel::ScopedMutex lock(lock_);
  Gen8GdPipeline* p = live_of(pipelines_, pipeline);
  if (p == nullptr) return;
  release_pipeline(p);
}

graphics::ICommandBuffer* IntelGen8GraphicsDevice::create_command_buffer() {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_) [[unlikely]] return refuse(Gen8GdFailure::NotReady);
  Gen8GdCommands* c = recordings_.emplace(allocator_, kGdPushConstantBytes);
  if (c == nullptr) [[unlikely]] return refuse(Gen8GdFailure::OutOfMemory);
  return c;
}

void IntelGen8GraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  kernel::ScopedMutex lock(lock_);
  Gen8GdCommands* c = live_of(recordings_, commands);
  if (c == nullptr) return;
  (void)recordings_.erase(c);
}

// ---------------------------------------------------------------- submission

namespace {

// The commands that only set state; true if `cmd` was one (applied to `s`). `fresh_constants` is the recording's constant block.
template <typename State>
bool apply_state(State& s, const graphics::RecordedCommand& cmd, ConstByteView constants, bool* bad) {
  switch (cmd.type) {
    case RecordedCommandType::BindPipeline: s.bound_pipeline = cmd.pipeline; return true;
    case RecordedCommandType::BindVertexBuffer:
      if (cmd.unit >= kGdVertexBuffers) [[unlikely]] {
        *bad = true;
        return true;
      }
      s.vertex[cmd.unit].buffer = cmd.buffer;
      s.vertex[cmd.unit].offset = cmd.offset;
      return true;
    case RecordedCommandType::BindIndexBuffer:
      s.index = cmd.buffer;
      s.index_type = cmd.index_type;
      s.index_offset = cmd.offset;
      return true;
    case RecordedCommandType::PushConstants:
      if (!constants.try_subview(cmd.constants_offset, cmd.constants_size, &s.constants)) [[unlikely]] *bad = true;
      return true;
    case RecordedCommandType::BindTexture:
      if (cmd.unit >= kGdTextureUnits) [[unlikely]] {
        *bad = true;
        return true;
      }
      s.textures[cmd.unit].image = cmd.image;
      s.textures[cmd.unit].sampler = cmd.sampler;
      s.textures[cmd.unit].view = cmd.has_view;
      return true;
    case RecordedCommandType::SetTopology: s.topology = cmd.topology; return true;
    case RecordedCommandType::SetViewport: s.viewport = cmd.viewport; return true;
    case RecordedCommandType::SetViewportAt:
      if (cmd.unit == 0) s.viewport = cmd.viewport;   // (one viewport: the others are never selected)
      return true;
    case RecordedCommandType::SetScissor: s.scissor = cmd.scissor; return true;
    case RecordedCommandType::SetScissorAt:
      if (cmd.unit == 0) s.scissor = cmd.scissor;
      return true;
    // Features this device does not offer: IGraphicsDevice.hpp has devices without them ignore the calls.
    case RecordedCommandType::SetDepthBounds:
    case RecordedCommandType::SetSamplePositions:
    case RecordedCommandType::SetViewInstance:
    case RecordedCommandType::SetShadingRate:
    case RecordedCommandType::SetShadingRateImage: return true;
    default: return false;
  }
}

}  // namespace

bool IntelGen8GraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!usable()) [[unlikely]] return fail(Gen8GdFailure::NotReady);
  Gen8GdCommands* recording = live_of(recordings_, commands);
  if (recording == nullptr || !recording->end()) [[unlikely]] return fail(Gen8GdFailure::NotRecorded);
  const graphics::RecordedCommands list = recording->commands();
  const uint64_t count = list.count();
  DrawState state;
  for (uint64_t i = 0; i < count; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    if (cmd.type == RecordedCommandType::BeginRenderPass) {
      uint64_t end = i + 1;
      while (end < count && list[end].type != RecordedCommandType::EndRenderPass && list[end].type != RecordedCommandType::BeginRenderPass) ++end;
      if (end == count || list[end].type != RecordedCommandType::EndRenderPass) [[unlikely]] return fail(Gen8GdFailure::BadPass);
      if (!run_pass(*recording, i, end, state)) [[unlikely]] return false;
      i = end;
      continue;
    }
    bool bad = false;
    if (apply_state(state, cmd, recording->constants(), &bad)) {
      if (bad) [[unlikely]] return fail(Gen8GdFailure::Unsupported);
      continue;
    }
    // Outside a pass nothing else is taken: draws need a pass; copies, resolves, queries and compute are not offered.
    const bool draw = cmd.type == RecordedCommandType::Draw || cmd.type == RecordedCommandType::DrawIndexed;
    return fail(draw ? Gen8GdFailure::BadDraw : cmd.type == RecordedCommandType::EndRenderPass ? Gen8GdFailure::BadPass : Gen8GdFailure::Unsupported);
  }
  return true;
}

bool IntelGen8GraphicsDevice::run_pass(const Gen8GdCommands& recording, uint64_t first, uint64_t end, DrawState& state) {
  const graphics::RecordedCommands list = recording.commands();
  const graphics::RenderPassBegin& begin = list[first].pass;
  // The targets: `color` and the extra colours up to color_target_count (no gaps), all of one size; the depth image at least as large.
  Gen8FramePass& pass = state.pass;
  pass = Gen8FramePass{};
  const uint32_t wanted = begin.color_target_count == 0 ? 1u : begin.color_target_count;
  if (wanted > kGdColorTargets) [[unlikely]] return fail(Gen8GdFailure::Unsupported);
  graphics::Extent2D extent{};
  for (uint32_t t = 0; t < wanted; ++t) {
    graphics::IImage* image = t == 0 ? begin.color : begin.extra_colors[t - 1];
    if (image == nullptr) {
      if (t == 0 && wanted == 1) break;   // a depth-only pass
      return fail(Gen8GdFailure::Unsupported);   // a gap (kFeature4ColorTargetGaps is not offered)
    }
    Gen8GdImage* i = live_of(images_, image);
    if (i == nullptr || i->depth() || (i->usage() & graphics::kImageColorAttachment) == 0) [[unlikely]] return fail(Gen8GdFailure::BadPass);
    if (t == 0) extent = i->extent();
    else if (i->extent().width != extent.width || i->extent().height != extent.height) [[unlikely]] return fail(Gen8GdFailure::BadPass);
    for (uint32_t k = 0; k < t; ++k)
      if (pass.color[k].address == i->address()) [[unlikely]] return fail(Gen8GdFailure::BadPass);
    pass.color[t] = Gen8FrameSurface{i->address(), extent.width, extent.height, i->pitch(), i->surface_format(), i->tile_mode(), 1, 0, mocs_};
    pass.color_count = t + 1u;
  }
  if (begin.depth != nullptr) {
    Gen8GdImage* depth = live_of(images_, begin.depth);
    if (depth == nullptr || !depth->depth()) [[unlikely]] return fail(Gen8GdFailure::BadPass);
    if (pass.color_count == 0) extent = depth->extent();
    if (depth->extent().width < extent.width || depth->extent().height < extent.height) [[unlikely]] return fail(Gen8GdFailure::BadPass);
    pass.has_depth = true;
    pass.depth = Gen8FrameSurface{depth->address(), depth->extent().width, depth->extent().height, depth->pitch(), depth->surface_format(),
                                  depth->tile_mode(), 1, 0, mocs_};
  }
  if (pass.color_count == 0 && !pass.has_depth) [[unlikely]] return fail(Gen8GdFailure::BadPass);
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n)
    if (begin.level[n] != 0 || begin.first_layer[n] != 0 || begin.layer_count[n] != 1) [[unlikely]] return fail(Gen8GdFailure::Unsupported);
  pass.width = extent.width;
  pass.height = extent.height;
  state.pipeline = nullptr;
  state.viewport = graphics::Viewport{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
  state.scissor = graphics::Rect2D{0, 0, extent.width, extent.height};

  List<Gen8FrameDraw> draws(allocator_);
  Gen8FrameDraw clear;
  bool any_clear = false;
  if (!make_clear(state, begin, &clear, &any_clear)) [[unlikely]] return false;
  if (any_clear && !draws.push_back(clear)) [[unlikely]] return fail(Gen8GdFailure::OutOfMemory);
  for (uint64_t i = first + 1; i < end; ++i) {
    const graphics::RecordedCommand cmd = list[i];
    bool bad = false;
    if (apply_state(state, cmd, recording.constants(), &bad)) {
      if (bad) [[unlikely]] return fail(Gen8GdFailure::Unsupported);
      if (cmd.type == RecordedCommandType::BindPipeline) {
        state.pipeline = live_of(pipelines_, state.bound_pipeline);
        if (state.bound_pipeline != nullptr && state.pipeline == nullptr) [[unlikely]] return fail(Gen8GdFailure::BadDraw);
      }
      continue;
    }
    if (cmd.type != RecordedCommandType::Draw && cmd.type != RecordedCommandType::DrawIndexed) [[unlikely]]
      return fail(Gen8GdFailure::Unsupported);   // queries, copies, resolves, storage bindings, stream output, compute
    Gen8FrameDraw d;
    bool skip = false;
    if (!make_draw(state, cmd, &d, &skip)) [[unlikely]] return false;
    if (!skip && !draws.push_back(d)) [[unlikely]] return fail(Gen8GdFailure::OutOfMemory);
  }
  if (draws.count() == 0) return true;   // nothing to clear or draw

  // The draws in as few frames as the frame memory takes: a frame that does not fit is split in halves until it does.
  const ArrayView<Gen8FrameDraw> all = draws.view();
  uint64_t start = 0;
  last_draws_ = 0;
  while (start < all.size()) {
    uint64_t take = all.size() - start;
    for (;;) {
      pass.draws = ArrayView<const Gen8FrameDraw>(all.subview(start, take).data(), take);
      Gen8FrameSetup setup;
      setup.instruction_base = heap_.ggtt();
      setup.mocs = mocs_;
      setup.vs_scratch = vs_scratch_ ? vs_scratch_->ggtt() : 0;
      setup.vs_scratch_bytes = vs_scratch_ ? vs_scratch_->bytes() : 0;
      setup.ps_scratch = ps_scratch_ ? ps_scratch_->ggtt() : 0;
      setup.ps_scratch_bytes = ps_scratch_ ? ps_scratch_->bytes() : 0;
      IntelGen8FrameEncoder encoder(device_, Gen8FrameMemory{frame_.dwords(), frame_.ggtt()}, setup);
      const MemStatus s = encoder.encode(ArrayView<const Gen8FramePass>(&pass, 1));
      if (s == MemStatus::NoSpace && take > 1) {
        take /= 2;
        continue;
      }
      if (s != MemStatus::Ok) [[unlikely]] return s == MemStatus::BadArgument ? fail(Gen8GdFailure::StateRefused) : fail_status(s);
      last_batch_dwords_ = encoder.batch_dwords();
      break;
    }
    if (!run_frame()) [[unlikely]] return false;
    last_draws_ += static_cast<uint32_t>(take);
    start += take;
  }
  return true;
}

bool IntelGen8GraphicsDevice::make_clear(const DrawState& s, const graphics::RenderPassBegin& begin, Gen8FrameDraw* out, bool* any) {
  const Gen8FramePass& pass = s.pass;
  const bool color = begin.clear_color && pass.color_count != 0;
  const bool depth = begin.clear_depth && pass.has_depth;
  *any = color || depth;
  if (!*any) return true;
  const Gen8GdShaderModule* fs = nullptr;
  if (!clear_kernel(pass.color_count, &fs)) [[unlikely]] return false;
  Gen8FrameDraw& d = *out;
  d = Gen8FrameDraw{};
  d.vs = Gen8FrameKernel{clear_vs_.kernel(), &clear_vs_.metadata()};
  d.ps = Gen8FrameKernel{fs->kernel(), &fs->metadata()};
  d.buffers[0] = Gen8VertexBuffer{0, kClearVertexStride, false, mocs_, clear_vertices_.ggtt(), kClearVertexStride * kClearVertices};
  d.buffer_count = 1;
  d.elements[0] = Gen8FrameElement{0, 0, fmt::kR32g32b32a32Float, 4, false, false, 1};
  d.element_count = 1;
  d.topology = en::c3d_prim_topo_type::kTrilist;
  d.vertex_count = kClearVertices;
  d.cull_mode = pkt::c3dstate_raster::kCullModeNone;
  d.depth_test = depth;
  d.depth_write = depth;
  d.depth_function = en::c3d_compare_function::kAlways;
  for (Gen8FrameBlend& b : d.blend) b = Gen8FrameBlend{false, 1, 17, 1, 17, 0, 0, color ? 0xFu : 0u};
  d.viewport[2] = static_cast<float>(pass.width);
  d.viewport[3] = static_cast<float>(pass.height);
  d.scissor[2] = pass.width - 1u;
  d.scissor[3] = pass.height - 1u;
  // The values: the colour for every target, the depth clamped to the depth range (the rectangle is clipped at 0 and 1).
  const float z = begin.clear_depth_value < 0.0f ? 0.0f : begin.clear_depth_value > 1.0f ? 1.0f : begin.clear_depth_value;
  clear_ps_constants_[0] = begin.clear_color_value.x;
  clear_ps_constants_[1] = begin.clear_color_value.y;
  clear_ps_constants_[2] = begin.clear_color_value.z;
  clear_ps_constants_[3] = begin.clear_color_value.w;
  clear_vs_constants_[0] = z == z ? z : 1.0f;
  clear_vs_constants_[1] = clear_vs_constants_[2] = clear_vs_constants_[3] = 0.0f;
  d.vs_constants = bytes_of(clear_vs_constants_);
  d.ps_constants = bytes_of(clear_ps_constants_);
  if (gen8_link_stages(clear_vs_.metadata(), fs->metadata(), &d) != MemStatus::Ok) [[unlikely]] return fail(Gen8GdFailure::StateRefused);
  return true;
}

bool IntelGen8GraphicsDevice::make_draw(const DrawState& s, const graphics::RecordedCommand& cmd, Gen8FrameDraw* out, bool* skip) {
  const Gen8GdPipeline* p = s.pipeline;
  if (p == nullptr) [[unlikely]] return fail(Gen8GdFailure::BadDraw);
  if (s.topology != graphics::PrimitiveTopology::TriangleList) [[unlikely]] return fail(Gen8GdFailure::Unsupported);
  const Gen8FramePass& pass = s.pass;
  if (p->color_targets > pass.color_count) [[unlikely]] return fail(Gen8GdFailure::BadPass);
  // The scissor inside the pass; an empty one (or an empty draw) draws nothing.
  const int64_t x0 = s.scissor.x > 0 ? s.scissor.x : 0, y0 = s.scissor.y > 0 ? s.scissor.y : 0;
  int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
  x1 = x1 > pass.width ? pass.width : x1;
  y1 = y1 > pass.height ? pass.height : y1;
  if (cmd.count == 0 || cmd.instance_count == 0 || x0 >= x1 || y0 >= y1) {
    *skip = true;
    return true;
  }
  const graphics::Viewport& v = s.viewport;
  if (!(v.width > 0) || !(v.height > 0) || !(v.min_depth >= 0 && v.min_depth <= 1) || !(v.max_depth >= 0 && v.max_depth <= 1)) [[unlikely]]
    return fail(Gen8GdFailure::BadDraw);
  Gen8FrameDraw& d = *out;
  d = Gen8FrameDraw{};
  d.vs = Gen8FrameKernel{p->vs->kernel(), &p->vs->metadata()};
  d.ps = Gen8FrameKernel{p->fs->kernel(), &p->fs->metadata()};
  // The vertex buffers the pipeline's attributes read.
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if (((p->slot_mask >> slot) & 1u) == 0) continue;
    const Gen8GdBuffer* b = live_of(buffers_, s.vertex[slot].buffer);
    const uint64_t offset = s.vertex[slot].offset;
    if (b == nullptr || offset >= b->size()) [[unlikely]] return fail(Gen8GdFailure::BadDraw);
    const uint64_t bytes = b->size() - offset;
    d.buffers[d.buffer_count++] =
        Gen8VertexBuffer{slot, p->strides[slot], false, mocs_, b->address() + offset, bytes > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes)};
  }
  if (d.buffer_count == 0) {
    // A kernel that reads only VertexID / InstanceID: the SGV element names a null buffer (nothing is fetched from it).
    d.buffers[0] = Gen8VertexBuffer{kNullBufferIndex, 0, true, mocs_, 0, 0};
    d.buffer_count = 1;
  }
  for (uint32_t e = 0; e < p->element_count; ++e) d.elements[e] = p->elements[e].element;
  d.element_count = p->element_count;
  if (cmd.type == RecordedCommandType::DrawIndexed) {
    const Gen8GdBuffer* b = live_of(buffers_, s.index);
    const uint32_t size = s.index_type == graphics::IndexType::Uint32 ? 4u : 2u;
    if (b == nullptr || s.index_offset % size != 0 || s.index_offset >= b->size()) [[unlikely]]
      return fail(Gen8GdFailure::BadDraw);
    const uint64_t available = (b->size() - s.index_offset) / size;
    if (cmd.first > available || cmd.count > available - cmd.first) [[unlikely]] return fail(Gen8GdFailure::BadDraw);
    const uint64_t bytes = b->size() - s.index_offset;
    d.indexed = true;
    d.index_format = size == 4 ? Gen8IndexFormat::Dword : Gen8IndexFormat::Word;
    d.index_address = b->address() + s.index_offset;
    d.index_bytes = bytes > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(bytes);
    d.base_vertex = cmd.vertex_offset;
  }
  d.topology = en::c3d_prim_topo_type::kTrilist;
  d.vertex_count = cmd.count;
  d.first = cmd.first;
  d.instance_count = cmd.instance_count;
  d.first_instance = cmd.first_instance;
  d.cull_mode = p->cull_mode;
  d.front_counter_clockwise = p->front_ccw;
  d.provoking_last = p->provoking_last;
  d.depth_clip = p->depth_clip;
  d.depth_test = pass.has_depth && p->depth_test;
  d.depth_write = pass.has_depth && p->depth_write;
  d.depth_function = p->depth_function;
  for (uint32_t t = 0; t < kFrameMaxColorTargets; ++t) d.blend[t] = p->blend[t];
  for (uint32_t c = 0; c < 4; ++c) d.blend_constant[c] = p->blend_constant[c];
  d.viewport[0] = v.x;
  d.viewport[1] = v.y;
  d.viewport[2] = v.width;
  d.viewport[3] = v.height;
  d.viewport[4] = v.min_depth;
  d.viewport[5] = v.max_depth;
  d.scissor[0] = static_cast<uint32_t>(x0);
  d.scissor[1] = static_cast<uint32_t>(y0);
  d.scissor[2] = static_cast<uint32_t>(x1 - 1);
  d.scissor[3] = static_cast<uint32_t>(y1 - 1);
  d.vs_constants = s.constants;
  d.ps_constants = s.constants;
  for (uint32_t u = 0; u < p->texture_count; ++u) {
    const DrawState::TextureBinding& t = s.textures[u];
    const Gen8GdImage* image = live_of(images_, t.image);
    if (image == nullptr || image->depth() || (image->usage() & graphics::kImageSampled) == 0) [[unlikely]]
      return fail(Gen8GdFailure::TextureRefused);
    const graphics::SamplerDesc& sd = t.sampler;
    // Views, comparisons, anisotropy, reductions and unnormalised coordinates belong to features this device does not offer.
    if (t.view || sd.compare != graphics::CompareOp::Never || sd.max_anisotropy > 1 || sd.reduction != graphics::SamplerReduction::Weighted ||
        sd.unnormalized) [[unlikely]]
      return fail(Gen8GdFailure::Unsupported);
    Gen8FrameTexture& ft = d.textures[u];
    ft.surface = Gen8FrameSurface{image->address(), image->extent().width, image->extent().height, image->pitch(), image->surface_format(),
                                  image->tile_mode(), 1, 0, mocs_};
    namespace ss = pkt::sampler_state;
    ft.sampler.min_filter = sd.filter == graphics::Filter::Linear ? ss::kMinModeFilterLinear : ss::kMinModeFilterNearest;
    ft.sampler.mag_filter = graphics::magnification_filter(sd) == graphics::Filter::Linear ? ss::kMagModeFilterLinear : ss::kMagModeFilterNearest;
    ft.sampler.mip_filter = ss::kMipModeFilterNone;   // one level
    ft.sampler.address_u = address_mode(sd.address_u);
    ft.sampler.address_v = address_mode(sd.address_v);
    ft.sampler.address_w = en::texture_coordinate_mode::kClamp;
    // The LOD decides minification against magnification: the bias and the clamps as given, within what the fields hold.
    const auto clamp = [](float x, float lo, float hi) { return x != x ? lo : x < lo ? lo : x > hi ? hi : x; };
    ft.sampler.lod_bias = clamp(sd.lod_bias, -16.0f, 15.9f);
    ft.sampler.min_lod = clamp(sd.min_lod, 0.0f, 14.0f);
    ft.sampler.max_lod = clamp(sd.max_lod, 0.0f, 14.0f);
    const graphics::Vec4 border = graphics::sampler_border_value(sd);
    ft.sampler.border[0] = border.x;
    ft.sampler.border[1] = border.y;
    ft.sampler.border[2] = border.z;
    ft.sampler.border[3] = border.w;
  }
  d.texture_count = p->texture_count;
  for (uint32_t k = 0; k < kFrameMaxSetupInputs; ++k) d.setup_source[k] = p->setup_source[k];
  d.flat_inputs = p->flat_inputs;
  return true;
}

bool IntelGen8GraphicsDevice::run_frame() {
  frame_.clean();
  if (!context_) {
    context_ = gt_.create_context(Gen8Engine::Rcs);
    if (!context_) [[unlikely]] return fail(gt_.running() ? Gen8GdFailure::OutOfMemory : Gen8GdFailure::NotReady);
    ++contexts_made_;
  }
  Gen8Fence fence;
  const MemStatus s = gt_.submit(*context_, Gen8Submission{frame_.ggtt(), false}, &fence);
  if (s != MemStatus::Ok) [[unlikely]] {
    failure_status_ = s;
    return fail(Gen8GdFailure::SubmitRefused);
  }
  ++passes_;
  const MemStatus w = gt_.wait(Gen8Engine::Rcs, fence, kGdWaitUs);
  if (w != MemStatus::Ok) [[unlikely]] {
    // A frame the GT reset (Invalid) or one that is still running (Timeout): the context goes (the GT drains or resets the engine
    // first), so nothing is left that reads the frame memory the next frame overwrites.
    failure_status_ = w;
    drop_context();
    return fail(Gen8GdFailure::JobFailed);
  }
  return true;
}

bool IntelGen8GraphicsDevice::present(graphics::IImage* image) {
  kernel::ScopedMutex lock(lock_);
  begin_call();
  if (!ready_ || suspended()) [[unlikely]] return fail(Gen8GdFailure::NotReady);
  Gen8GdImage* i = live_of(images_, image);
  if (i == nullptr || i->depth() || (i->usage() & graphics::kImagePresent) == 0) [[unlikely]]
    return fail(Gen8GdFailure::NoDisplay);
  IGraphicsProcessingUnit* display = display_source_ != nullptr ? display_source_(display_context_) : nullptr;
  if (display == nullptr) [[unlikely]] return fail(Gen8GdFailure::NoDisplay);
  i->invalidate();
  const ArrayView<uint32_t> words = i->memory_.dwords();
  const uint32_t w = i->extent().width < display->width() ? i->extent().width : display->width();
  const uint32_t h = i->extent().height < display->height() ? i->extent().height : display->height();
  const uint64_t pitch = i->pitch() / 4u;
  if (w != 0 && h != 0) {
    if (!i->red_first()) {
      // The image's dwords are the display's 0xAARRGGBB pixels.
      display->blit(0, 0, w, h, words.subview(0, (h - 1u) * pitch + w).data(), static_cast<uint32_t>(pitch));
    } else {
      uint32_t chunk[256];
      for (uint32_t y = 0; y < h; ++y) {
        const ArrayView<uint32_t> row = words.subview(y * pitch, w);
        for (uint32_t x = 0; x < w; x += 256) {
          const uint32_t n = w - x < 256 ? w - x : 256;
          for (uint32_t k = 0; k < n; ++k) chunk[k] = swap_red_blue(row[x + k]);
          display->blit(x, y, n, 1, chunk, n);
        }
      }
    }
  }
  display->present();
  return true;
}

UniquePointer<IIntelGen8GraphicsPart> gen8_make_graphics(allocators::IAllocator& allocator, IntelGen8Gt& gt) {
  return UniquePointer<IIntelGen8GraphicsPart>::make_as<IntelGen8GraphicsDevice>(allocator, allocator, gt);
}

}  // namespace hardware::intel_gen8
