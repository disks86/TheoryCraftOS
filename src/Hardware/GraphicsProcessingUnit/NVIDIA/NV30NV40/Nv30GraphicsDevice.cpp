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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30GraphicsDevice.hpp"

#if defined(NV30_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.hpp"

namespace hardware::nv_nv30 {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace m = nv30_3d;

namespace {

constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3f000000, kFloatOne = 0x3f800000;
constexpr uint32_t kFloat255 = 0x437f0000;        // 255.0
constexpr uint32_t kFloatDepth24 = 0x4b7fffff;    // 16777215.0
constexpr uint32_t kMaxVertexOffset = 0x0fffffff; // VTXBUF bits 27:0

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

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers) ---
uint32_t bits_of(const float& value) { return __builtin_bit_cast(uint32_t, value); }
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
// An unsigned integer of a float, rounded by `mode`: negative values and NaN give 0, values above 2^32 saturate.
uint32_t f_to_unsigned(uint32_t value, sf::Rounding mode) {
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, value, mode, 32, true, 0, env));
}
// A 0..1 value as an unsigned integer of 0..scale (scale a float's bits), rounded to nearest.
uint32_t f_unorm(uint32_t value, uint32_t scale_bits, uint32_t max) {
  if (sf::is_nan(sf::Format::F32, value)) return 0;
  const uint32_t clamped = f_min(f_max(value, kFloatZero), kFloatOne);
  const uint32_t n = f_to_unsigned(f_mul(clamped, scale_bits), sf::Rounding::NearestEven);
  return n < max ? n : max;
}
uint8_t unorm8(const float& value) { return static_cast<uint8_t>(f_unorm(bits_of(value), kFloat255, 255)); }

// --- formats ---

enum class ColorKind : uint8_t { None, Bgra, Rgba, Depth };
ColorKind color_kind(g::Format f) {
  switch (f) {
    case g::Format::B8G8R8A8Unorm: return ColorKind::Bgra;
    case g::Format::R8G8B8A8Unorm: return ColorKind::Rgba;
    case g::Format::D32Float: return ColorKind::Depth;
    default: return ColorKind::None;
  }
}

uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// Blend factors of the interface's order (Zero .. InvConstantAlpha) as BLEND_FUNC_SRC/DST RGB values (the alpha half is the same << 16).
constexpr uint16_t kBlendFactors[] = {
    m::BLEND_FUNC_SRC_RGB_ZERO,          m::BLEND_FUNC_SRC_RGB_ONE,
    m::BLEND_FUNC_SRC_RGB_SRC_COLOR,     m::BLEND_FUNC_SRC_RGB_ONE_MINUS_SRC_COLOR,
    m::BLEND_FUNC_SRC_RGB_SRC_ALPHA,     m::BLEND_FUNC_SRC_RGB_ONE_MINUS_SRC_ALPHA,
    m::BLEND_FUNC_SRC_RGB_DST_COLOR,     m::BLEND_FUNC_SRC_RGB_ONE_MINUS_DST_COLOR,
    m::BLEND_FUNC_SRC_RGB_DST_ALPHA,     m::BLEND_FUNC_SRC_RGB_ONE_MINUS_DST_ALPHA,
    m::BLEND_FUNC_SRC_RGB_SRC_ALPHA_SATURATE,
    m::BLEND_FUNC_SRC_RGB_CONSTANT_COLOR, m::BLEND_FUNC_SRC_RGB_ONE_MINUS_CONSTANT_COLOR,
    m::BLEND_FUNC_SRC_RGB_CONSTANT_ALPHA, m::BLEND_FUNC_SRC_RGB_ONE_MINUS_CONSTANT_ALPHA,
};
[[nodiscard]] bool blend_factor(g::BlendFactor f, uint32_t* out) {
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kBlendFactors) / sizeof(kBlendFactors[0])) [[unlikely]] return false;   // the dual-source factors
  *out = kBlendFactors[index];
  return true;
}
// Add, Subtract (src - dst), ReverseSubtract (dst - src), Min, Max.
constexpr uint16_t kBlendOps[] = {m::BLEND_EQUATION_FUNC_ADD, m::BLEND_EQUATION_FUNC_SUBTRACT, m::BLEND_EQUATION_FUNC_REVERSE_SUBTRACT,
                                  m::BLEND_EQUATION_MIN, m::BLEND_EQUATION_MAX};
[[nodiscard]] bool blend_op(g::BlendOp op, uint32_t* out) {
  const uint32_t index = static_cast<uint32_t>(op);
  if (index >= sizeof(kBlendOps) / sizeof(kBlendOps[0])) [[unlikely]] return false;
  *out = kBlendOps[index];
  return true;
}

Nv30Primitive primitive_of(g::PrimitiveTopology t, bool* ok) {
  *ok = true;
  switch (t) {
    case g::PrimitiveTopology::TriangleList: return Nv30Primitive::Triangles;
    case g::PrimitiveTopology::LineList: return Nv30Primitive::Lines;
    case g::PrimitiveTopology::PointList: return Nv30Primitive::Points;
    default: *ok = false; return Nv30Primitive::Triangles;
  }
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t v) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(v >> (8 * k));
}
// 0xAARRGGBB and an R8G8B8A8 memory word: red and blue exchanged (its own inverse).
uint32_t swap_red_blue(uint32_t word) { return (word & 0xff00ff00u) | (word >> 16 & 0xffu) | (word & 0xffu) << 16; }

}  // namespace

const char* nv30_gd_failure_name(Nv30GdFailure failure) {
  static constexpr const char* kNames[] = {"none",          "not recorded", "bad pass",     "bad draw",  "state refused",  "texture refused",
                                           "unsupported",   "out of memory", "placement",   "not running", "channel failed"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- the method stream ------------------------------------------------------------------------------------------------------------------

Nv30Status Nv30GdStream::add(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data, bool repeat) {
  if (subchannel >= kNv30Subchannels || method > kNv30MaxMethod || (method & 3u) != 0 || data.empty() || data.size() > kNv30MaxCount) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t header = method | subchannel << 13 | (repeat ? 1u : 0u) << 16 | static_cast<uint32_t>(data.size()) << 17;
  const uint64_t before = words_.count();
  if (!words_.push_back(header) || !words_.append(data)) [[unlikely]] {
    (void)words_.resize(before);
    return Nv30Status::OutOfMemory;
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30GdStream::replay(INv30MethodSink& sink) const {
  const ArrayView<const uint32_t> all = words_.view();
  uint64_t at = 0;
  while (at < all.size()) {
    const uint32_t header = all[at];
    const uint32_t method = header & 0x1ffcu, subchannel = header >> 13 & 7u, count = header >> 17 & 0x7ffu;
    ArrayView<const uint32_t> data;
    if (!all.try_subview(at + 1, count, &data)) [[unlikely]] return Nv30Status::BadArgument;
    const Nv30Status s = (header >> 16 & 1u) != 0 ? sink.method_repeat(subchannel, method, data) : sink.method(subchannel, method, data);
    if (s != Nv30Status::Ok) [[unlikely]] return s;
    at += 1 + count;
  }
  return Nv30Status::Ok;
}

// --- resources -------------------------------------------------------------------------------------------------------------------------

class Nv30GdBuffer final : public g::IBuffer {
 public:
  Nv30GdBuffer(allocators::IAllocator& allocator, uint64_t size) : size_(size), shadow_(allocator) {}
  [[nodiscard]] bool init() { return shadow_.resize(size_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return shadow_.view(); }
  void unmap() override { mark(0, size_); }
  void unmap_range(uint64_t offset, uint64_t size, bool others_unused) override {
    (void)others_unused;
    if (offset <= size_ && size <= size_ - offset) {
      mark(offset, size);
    } else {
      mark(0, size_);
    }
  }
  bool write(uint64_t offset, ConstByteView bytes, bool whole) override {
    (void)whole;
    ByteView range;
    if (!shadow_.view().try_subview(offset, bytes.size(), &range) || !range.copy_from(bytes)) [[unlikely]] return false;
    mark(offset, bytes.size());
    return true;
  }

  // The written ranges into the buffer (before a submit reads it).
  [[nodiscard]] bool flush(Nv30BufferManager& manager) {
    if (dirty_end_ <= dirty_start_) return true;
    const ConstByteView bytes = ConstByteView(shadow_.view()).subview(dirty_start_, dirty_end_ - dirty_start_);
    if (manager.write(buffer, dirty_start_, bytes) != Nv30Status::Ok) [[unlikely]] return false;
    dirty_start_ = dirty_end_ = 0;
    return true;
  }
  ConstByteView contents() const { return ConstByteView(shadow_.view()); }

  Nv30Buffer* buffer = nullptr;
  uint64_t stamp = 0;

 private:
  void mark(uint64_t offset, uint64_t size) {
    if (size == 0) return;
    if (dirty_end_ <= dirty_start_) {
      dirty_start_ = offset;
      dirty_end_ = offset + size;
      return;
    }
    dirty_start_ = offset < dirty_start_ ? offset : dirty_start_;
    dirty_end_ = offset + size > dirty_end_ ? offset + size : dirty_end_;
  }

  uint64_t size_;
  List<uint8_t> shadow_;
  uint64_t dirty_start_ = 0, dirty_end_ = 0;
};

class Nv30GdImage final : public g::IImage {
 public:
  Nv30GdImage(Nv30GraphicsDevice& device, const g::ImageDesc& desc) : device_(device), desc_(desc), kind_(color_kind(desc.format)) {}

  // The layout (see the header); false for an image this device does not keep.
  [[nodiscard]] bool plan(bool curie) {
    const g::ImageDesc& d = desc_;
    if (kind_ == ColorKind::None || d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kNv30GdMaxDimension ||
        d.extent.height > kNv30GdMaxDimension || d.samples != 1 || d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 ||
        d.stencil || d.centre_samples) [[unlikely]] {
      return false;
    }
    const uint32_t width = d.extent.width, height = d.extent.height;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (sampled_depth is not offered)
      pitch_ = align_up(width * 4, kNv30PitchAlignment);
      bytes_ = uint64_t{pitch_} * height;
      return true;
    }
    constexpr uint32_t kColorUsage = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
    if (d.usage == 0 || (d.usage & ~kColorUsage) != 0) [[unlikely]] return false;
    const bool sampled = (d.usage & g::kImageSampled) != 0;
    const bool pow2 = nv30_power_of_two(width) && nv30_power_of_two(height);
    swizzled_ = sampled && pow2 && (d.usage & g::kImagePresent) == 0;
    // Section 11: a Rankine linear texture takes unnormalized coordinates only.
    if (sampled && !swizzled_ && !curie) [[unlikely]] return false;
    if (swizzled_) {
      pitch_ = width * 4;
      bytes_ = uint64_t{width} * height * 4;
    } else {
      pitch_ = align_up(width * 4, kNv30PitchAlignment);
      bytes_ = uint64_t{pitch_} * height;
    }
    return true;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override;
  bool write_pixels(ArrayView<const uint32_t> pixels) override;

  bool depth() const { return kind_ == ColorKind::Depth; }
  bool rgba() const { return kind_ == ColorKind::Rgba; }
  bool swizzled() const { return swizzled_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t pitch() const { return pitch_; }
  uint64_t bytes() const { return bytes_; }
  Nv30ColorFormat rt_format() const { return rgba() ? Nv30ColorFormat::A8B8G8R8 : Nv30ColorFormat::A8R8G8B8; }

  Nv30Buffer* buffer = nullptr;
  uint64_t stamp = 0;

 private:
  // Where pixel (x, y) is in the image's memory.
  uint64_t at(uint32_t x, uint32_t y) const {
    return swizzled_ ? nv30_swizzle_index(x, y, 0, desc_.extent.width, desc_.extent.height, 1) * 4 : uint64_t{y} * pitch_ + uint64_t{x} * 4;
  }

  Nv30GraphicsDevice& device_;
  g::ImageDesc desc_;
  ColorKind kind_;
  bool swizzled_ = false;
  uint32_t pitch_ = 0;
  uint64_t bytes_ = 0;
};

bool Nv30GdImage::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (depth() || out.size() < count) [[unlikely]] return false;
  GdLock guard(device_.backend_.lock());
  Nv30BufferManager* manager = device_.backend_.buffers();
  List<uint8_t> raw(device_.allocator_);
  if (manager == nullptr || !raw.resize(bytes_) || manager->read(buffer, 0, raw.view()) != Nv30Status::Ok) [[unlikely]] return false;
  const ConstByteView bytes(raw.view());
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      const uint32_t word = load32(bytes, at(x, y));
      out[uint64_t{y} * desc_.extent.width + x] = rgba() ? swap_red_blue(word) : word;
    }
  }
  return true;
}

bool Nv30GdImage::write_pixels(ArrayView<const uint32_t> pixels) {
  const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
  if (depth() || pixels.size() != count) [[unlikely]] return false;
  GdLock guard(device_.backend_.lock());
  Nv30BufferManager* manager = device_.backend_.buffers();
  List<uint8_t> raw(device_.allocator_);
  if (manager == nullptr || !raw.resize(bytes_)) [[unlikely]] return false;
  raw.view().fill(0);
  const ByteView bytes = raw.view();
  for (uint32_t y = 0; y < desc_.extent.height; ++y) {
    for (uint32_t x = 0; x < desc_.extent.width; ++x) {
      const uint32_t argb = pixels[uint64_t{y} * desc_.extent.width + x];
      store32(bytes, at(x, y), rgba() ? swap_red_blue(argb) : argb);
    }
  }
  return manager->write(buffer, 0, ConstByteView(bytes)) == Nv30Status::Ok;
}

class Nv30GdShader final : public g::IShaderModule {
 public:
  Nv30GdShader(allocators::IAllocator& allocator, g::ShaderStage stage) : vp_words(allocator), fp_code(allocator), uniforms(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  List<uint32_t> vp_words;     // vertex: VP_UPLOAD_INST words
  List<uint8_t> fp_code;       // fragment: the program as it goes into VRAM
  List<gpu::ShaderUniform> uniforms;
  gpu::ShaderMetadata metadata;
  bool reads_constants = false;   // a uniform is a CONST[n] value

 private:
  g::ShaderStage stage_;
};

struct Nv30GdAttribute {
  uint8_t location = 0, slot = 0, components = 0;
  uint32_t offset = 0, stride = 0;
};

class Nv30GdPipeline final : public g::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kNv30GdConstantBytes; }
  const Nv30GdShader* vs = nullptr;
  const Nv30GdShader* fs = nullptr;
  Nv30GdAttribute attributes[kNv30VertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  bool depth_test = false, depth_write = false;
  // (method, value) of the state that does not depend on the pass.
  static constexpr uint32_t kMaxState = 24;
  uint32_t state[kMaxState][2] = {};
  uint32_t state_count = 0;
  [[nodiscard]] bool add(uint32_t method, uint32_t value) {
    if (state_count >= kMaxState) [[unlikely]] return false;
    state[state_count][0] = method;
    state[state_count][1] = value;
    ++state_count;
    return true;
  }
};

// --- the device ------------------------------------------------------------------------------------------------------------------------

struct Nv30GraphicsDevice::Draw {
  const Nv30GdPipeline* pipeline = nullptr;
  Nv30GdBuffer* vertex[kNv30GdVertexBuffers] = {};
  uint64_t vertex_offset[kNv30GdVertexBuffers] = {};
  Nv30GdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  Nv30GdImage* texture[kNv30GdTextureUnits] = {};
  g::SamplerDesc sampler[kNv30GdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
  bool pipeline_dirty = true, constants_dirty = true, textures_dirty = true, viewport_dirty = true, vertices_dirty = true;
  bool empty_window = false;   // the viewport or scissor covers no pixel: draws are skipped
};

struct Nv30GraphicsDevice::Pass {
  Nv30GdImage* color[4] = {};
  uint32_t color_count = 0;
  Nv30GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  Nv30TargetOrigin origin;
};

Nv30GraphicsDevice::Nv30GraphicsDevice(allocators::IAllocator& allocator, const Nv30Chip& chip, Nv30GdBackend& backend, uint64_t arena_bytes)
    : allocator_(allocator), chip_(chip), family_(nv30_render_family(chip)), backend_(backend),
      compiler_(allocator, chip.curie ? Nv30ShaderIsa::Curie : Nv30ShaderIsa::Rankine),
      arena_bytes_(arena_bytes == 0 || arena_bytes > kNv30GdArenaBytes ? kNv30GdArenaBytes : (arena_bytes + kNv30PageBytes - 1) & ~(kNv30PageBytes - 1)),
      stream_(allocator), used_(allocator), scratch_(allocator), buffers_(allocator), images_(allocator), shaders_(allocator),
      pipelines_(allocator), recorders_(allocator) {
  (void)name_.assign("NVIDIA ");
  (void)name_.append(chip.row.code_name != nullptr ? chip.row.code_name : "NV30/NV40");
  (void)name_.append(chip.curie ? " (Curie 3D)" : " (Rankine 3D)");
}

Nv30GraphicsDevice::~Nv30GraphicsDevice() { release(); }

void Nv30GraphicsDevice::release() {
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.kept_buffers();
  recorders_.clear();
  pipelines_.clear();
  shaders_.clear();
  if (manager != nullptr) {
    ObjectCursor cursor;
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) (void)manager->destroy(images_.element(cursor)->buffer);
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) (void)manager->destroy(buffers_.element(cursor)->buffer);
    if (arena_ != nullptr) {
      manager->unpin(arena_);
      (void)manager->destroy(arena_);
    }
  }
  images_.clear();
  buffers_.clear();
  arena_ = nullptr;
  if (ready_) backend_.close_objects();
  ready_ = false;
}

bool Nv30GraphicsDevice::open_and_start() {
  Nv30GdObjects objects;
  if (backend_.open_objects(&objects) != Nv30Status::Ok) [[unlikely]] return false;
  INv30MethodSink* sink = backend_.sink();
  uint32_t sequence = 0;
  const uint32_t handle[1] = {objects.three_d};
  const bool ok = sink != nullptr && sink->method(kNv30Sub3d, nv30_common::OBJECT, ArrayView<const uint32_t>(handle, 1)) == Nv30Status::Ok &&
                  nv30_3d_startup(*sink, family_, objects.dma) == Nv30Status::Ok &&
                  nv30_set_engine(*sink, nv30_engine_default(family_)) == Nv30Status::Ok && backend_.fence(&sequence) == Nv30Status::Ok &&
                  backend_.wait(sequence) == Nv30Status::Ok;
  if (!ok) [[unlikely]] {
    backend_.close_objects();
    return false;
  }
  objects_ = objects;
  return true;
}

bool Nv30GraphicsDevice::initialize() {
  if (ready_) return true;
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.buffers();
  if (manager == nullptr) [[unlikely]] return false;
  Nv30BufferDesc desc;
  desc.bytes = arena_bytes_;
  desc.domains = kNv30DomainVram;   // section 11: fragment programs must be in VRAM
  desc.preferred = kNv30DomainVram;
  desc.mappable = true;
  if (manager->create(desc, &arena_) != Nv30Status::Ok) [[unlikely]] {
    arena_ = nullptr;
    return false;
  }
  manager->pin(arena_);
  if (!open_and_start()) [[unlikely]] {
    manager->unpin(arena_);
    (void)manager->destroy(arena_);
    arena_ = nullptr;
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo Nv30GraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kNv30GdConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.max_push_constant_bytes = kNv30GdConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets;
  info.limits.vertex_attributes = kNv30VertexAttributes;
  info.limits.varyings = kNv30GdVaryings;
  info.limits.texture_units = kNv30GdTextureUnits;
  info.limits.color_targets = family_.color_targets();
  info.limits.vertex_buffers = kNv30GdVertexBuffers;
  info.blend_constant = true;
  return info;
}

const Nv30Buffer* Nv30GraphicsDevice::buffer_of(const g::IBuffer* buffer) const {
  const Nv30GdBuffer* b = owned(buffers_, buffer);
  return b != nullptr ? b->buffer : nullptr;
}
const Nv30Buffer* Nv30GraphicsDevice::buffer_of(const g::IImage* image) const {
  const Nv30GdImage* i = owned(images_, image);
  return i != nullptr ? i->buffer : nullptr;
}

// --- resources -------------------------------------------------------------------------------------------------------------------------

g::IBuffer* Nv30GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (size == 0 || size > 0xffffffffull || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.buffers();
  if (manager == nullptr) [[unlikely]] return nullptr;
  Nv30GdBuffer* b = buffers_.emplace(allocator_, size);
  if (b == nullptr) [[unlikely]] return nullptr;
  Nv30BufferDesc desc;
  desc.bytes = (size + kNv30PageBytes - 1) & ~(kNv30PageBytes - 1);
  desc.mappable = true;
  if (!b->init() || manager->create(desc, &b->buffer) != Nv30Status::Ok) [[unlikely]] {
    (void)buffers_.erase(b);
    return nullptr;
  }
  return b;
}

void Nv30GraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  Nv30GdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) [[unlikely]] return;
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.kept_buffers();
  if (manager != nullptr) (void)manager->destroy(b->buffer);
  (void)buffers_.erase(b);
}

g::IImage* Nv30GraphicsDevice::create_image(const g::ImageDesc& desc) {
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.buffers();
  if (manager == nullptr) [[unlikely]] return nullptr;
  Nv30GdImage* i = images_.emplace(*this, desc);
  if (i == nullptr) [[unlikely]] return nullptr;
  if (!i->plan(chip_.curie)) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  Nv30BufferDesc b;
  b.bytes = (i->bytes() + kNv30PageBytes - 1) & ~(kNv30PageBytes - 1);
  // Render targets live in VRAM (the COLOR and ZETA DMA objects are VRAM); textures and presented images may live in the GART.
  const bool target = (desc.usage & (g::kImageColorAttachment | g::kImageDepthAttachment)) != 0;
  b.domains = target ? kNv30DomainVram : kNv30DomainVram | kNv30DomainGart;
  b.preferred = kNv30DomainVram;
  b.mappable = true;
  if (manager->create(b, &i->buffer) != Nv30Status::Ok) [[unlikely]] {
    (void)images_.erase(i);
    return nullptr;
  }
  return i;
}

void Nv30GraphicsDevice::destroy_image(g::IImage* image) {
  Nv30GdImage* i = owned(images_, image);
  if (i == nullptr) [[unlikely]] return;
  GdLock guard(backend_.lock());
  Nv30BufferManager* manager = backend_.kept_buffers();
  if (manager != nullptr) (void)manager->destroy(i->buffer);
  (void)images_.erase(i);
}

g::IShaderModule* Nv30GraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "no TGSI text (the NV30/NV40 device compiles TGSI only)";
    return nullptr;
  }
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] {
    shader_message_ = "only vertex and fragment programs (section 11: no other stage)";
    return nullptr;
  }
  const bool vertex = desc.stage == g::ShaderStage::Vertex;
  gpu::ShaderSource source;
  source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  gpu::ShaderBinary binary(allocator_);
  if (compiler_.compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  Nv30GdShader* s = shaders_.emplace(allocator_, desc.stage);
  if (s == nullptr) [[unlikely]] return nullptr;
  const ConstByteView code = binary.code.view();
  bool ok = s->uniforms.append(binary.uniforms.view());
  if (vertex) {
    ok = ok && code.size() != 0 && code.size() % 16 == 0 && s->vp_words.resize(code.size() / 4);
    for (uint64_t w = 0; ok && w < code.size() / 4; ++w) s->vp_words[w] = load32(code, w * 4);
    // The constant image is uploaded from constant 0 (the compiler's indices already start there): it must fit the family's memory.
    ok = ok && s->uniforms.count() % 4 == 0 && s->uniforms.count() / 4 <= family_.vp_constants() &&
         s->vp_words.count() / 4 <= family_.vp_slots();
  } else {
    ok = ok && code.size() != 0 && s->fp_code.resize(code.size()) && s->fp_code.view().copy_from(code);
  }
  for (const gpu::ShaderUniform& u : s->uniforms.view()) {
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      s->reads_constants = true;
      ok = ok && u.index < kNv30GdConstantRows && u.component < 4;
    }
  }
  if (!ok) [[unlikely]] {
    shader_message_ = "the program does not fit the device (code, constants or push-constant rows)";
    (void)shaders_.erase(s);
    return nullptr;
  }
  s->metadata = binary.metadata;
  return s;
}

void Nv30GraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  Nv30GdShader* s = owned(shaders_, module);
  if (s != nullptr) (void)shaders_.erase(s);
}

g::IPipeline* Nv30GraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  const Nv30GdShader* vs = owned(shaders_, desc.vertex_shader);
  const Nv30GdShader* fs = owned(shaders_, desc.fragment_shader);
  if (vs == nullptr || fs == nullptr || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Features the device does not offer.
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr || desc.stream_output_count != 0 ||
      desc.tessellation_stores || desc.geometry_stores || desc.vertex_stores || desc.fragment_stores || desc.stencil.enable ||
      desc.logic_op_enable || desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || desc.multisample || desc.alpha_to_coverage ||
      desc.independent_blend || desc.conservative || !desc.depth_clip || desc.clip_distances != 0 || desc.cull_distances != 0 ||
      desc.depth_bias.enabled() || bits_of(desc.depth_bias_slope) != 0 || bits_of(desc.depth_bias_units) != 0 || desc.points.enable ||
      desc.line_mode != g::LineMode::Aliased || desc.forced_samples != 0 || desc.provoking_last) [[unlikely]] {
    return nullptr;
  }
  if (desc.attribute_count > kNv30VertexAttributes || desc.varying_count > kNv30GdVaryings || desc.texture_count > kNv30GdTextureUnits ||
      desc.color_target_count == 0 || desc.color_target_count > family_.color_targets()) [[unlikely]] {
    return nullptr;
  }
  Nv30GdPipeline p;
  p.vs = vs;
  p.fs = fs;
  p.texture_count = desc.texture_count;
  p.color_targets = desc.color_target_count;
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    const uint32_t format = static_cast<uint32_t>(a.format);
    if (a.location >= kNv30VertexAttributes || (locations >> a.location & 1u) != 0 || format > static_cast<uint32_t>(g::VertexFormat::Float4) ||
        a.per_instance || a.slot >= kNv30GdVertexBuffers || a.offset > kMaxVertexOffset) [[unlikely]] {
      return nullptr;   // a repeated input, a format other than Float1-Float4 (kFeatureVertexFormats is not offered), instancing
    }
    const uint32_t stride = a.slot == 0 ? desc.vertex_stride : desc.slot_strides[a.slot];
    if (stride > 255) [[unlikely]] return nullptr;   // VTXFMT bits 15:8
    locations |= 1u << a.location;
    Nv30GdAttribute& out = p.attributes[p.attribute_count++];
    out.location = static_cast<uint8_t>(a.location);
    out.slot = a.slot;
    out.components = static_cast<uint8_t>(format + 1);
    out.offset = a.offset;
    out.stride = stride;
  }
  // Every input the vertex program reads needs an attribute; every coordinate and texture the fragment program reads must be there.
  if ((vs->metadata.attributes_used & ~locations) != 0) [[unlikely]] return nullptr;
  const uint32_t coordinates_read = fs->metadata.target[kNv30FpTargetAttributes] >> 4 & 0x3ffu;
  if ((coordinates_read & ~vs->metadata.target[kNv30VpTargetTexcoords]) != 0) [[unlikely]] return nullptr;
  if (desc.texture_count < 32 && (fs->metadata.samplers_used >> desc.texture_count) != 0) [[unlikely]] return nullptr;

  // Blending: custom state, or the pipeline's alpha_blend (source over destination), or none.
  g::BlendState blend = desc.blend;
  if (!blend.custom) {
    blend = g::BlendState();
    blend.enable = desc.alpha_blend;
    blend.src_color = blend.src_alpha = g::BlendFactor::SrcAlpha;
    blend.dst_color = blend.dst_alpha = g::BlendFactor::InvSrcAlpha;
  }
  bool ok = p.add(m::ALPHA_FUNC_ENABLE, 0);
  if (blend.enable) {
    uint32_t sc = 0, dc = 0, sa = 0, da = 0, op_color = 0, op_alpha = 0;
    if (!blend_factor(blend.src_color, &sc) || !blend_factor(blend.dst_color, &dc) || !blend_factor(blend.src_alpha, &sa) ||
        !blend_factor(blend.dst_alpha, &da) || !blend_op(blend.color_op, &op_color) || !blend_op(blend.alpha_op, &op_alpha)) [[unlikely]] {
      return nullptr;   // the dual-source factors (kFeature2DualSourceBlend is not offered)
    }
    // Rankine has one BLEND_EQUATION for colour and alpha; Curie splits it (RGB 15:0, ALPHA 31:16).
    if (!family_.curie && op_color != op_alpha) [[unlikely]] return nullptr;
    const uint32_t equation = family_.curie ? op_color | op_alpha << 16 : op_color;
    ok = ok && p.add(m::BLEND_FUNC_ENABLE, 1) && p.add(m::BLEND_FUNC_SRC, sc | sa << 16) && p.add(m::BLEND_FUNC_DST, dc | da << 16) &&
         p.add(m::BLEND_EQUATION, equation);
    if (blend.uses_constant()) {
      const uint32_t color = uint32_t{unorm8(blend.constant[3])} << 24 | uint32_t{unorm8(blend.constant[0])} << 16 |
                             uint32_t{unorm8(blend.constant[1])} << 8 | unorm8(blend.constant[2]);
      ok = ok && p.add(m::BLEND_COLOR, color);
    }
  } else {
    ok = ok && p.add(m::BLEND_FUNC_ENABLE, 0);
  }
  // COLOR_MASK (write_mask: bit 0 red .. bit 3 alpha); Curie applies the same mask to targets 1-3 through MRT_COLOR_MASK.
  const uint32_t mask = blend.write_mask;
  const uint32_t color_mask = ((mask & 1u) ? m::COLOR_MASK_R : 0u) | ((mask & 2u) ? m::COLOR_MASK_G : 0u) | ((mask & 4u) ? m::COLOR_MASK_B : 0u) |
                              ((mask & 8u) ? m::COLOR_MASK_A : 0u);
  ok = ok && p.add(m::COLOR_MASK, color_mask);
  if (family_.curie) {
    uint32_t mrt = 0;
    for (uint32_t t = 0; t < 3; ++t) {
      const uint32_t base = t * 4;   // BUFFER1 A/R/G/B are 0x10/0x20/0x40/0x80, each next buffer four bits up
      mrt |= ((mask & 8u) ? m::MRT_COLOR_MASK_BUFFER1_A : 0u) << base | ((mask & 1u) ? m::MRT_COLOR_MASK_BUFFER1_R : 0u) << base |
             ((mask & 2u) ? m::MRT_COLOR_MASK_BUFFER1_G : 0u) << base | ((mask & 4u) ? m::MRT_COLOR_MASK_BUFFER1_B : 0u) << base;
    }
    ok = ok && p.add(m::MRT_COLOR_MASK, mrt);
  }
  // Depth: a write without a test is a test that always passes (the hardware writes depth only when testing).
  p.depth_test = desc.depth_test || desc.depth_write;
  p.depth_write = desc.depth_write;
  const g::CompareOp compare = desc.depth_test ? desc.depth_compare : g::CompareOp::Always;
  ok = ok && p.add(m::DEPTH_FUNC, m::DEPTH_FUNC_NEVER + static_cast<uint32_t>(compare)) && p.add(m::STENCIL_ENABLE(0), 0) &&
       p.add(m::STENCIL_ENABLE(1), 0) && p.add(m::POLYGON_OFFSET_FILL_ENABLE, 0);
  // Culling. The winding: the interface judges it on screen with +Y down, the hardware in window coordinates with +Y up, so the
  // sense flips.
  const bool cull = desc.cull_mode != g::CullMode::None;
  ok = ok && p.add(m::CULL_FACE_ENABLE, cull ? 1u : 0u) &&
       p.add(m::CULL_FACE, desc.cull_mode == g::CullMode::Front ? m::CULL_FACE_FRONT : m::CULL_FACE_BACK) &&
       p.add(m::FRONT_FACE, desc.front_face == g::FrontFace::CounterClockwise ? m::FRONT_FACE_CW : m::FRONT_FACE_CCW) &&
       p.add(m::POLYGON_MODE_FRONT, m::POLYGON_MODE_FRONT_FILL) && p.add(m::POLYGON_MODE_BACK, m::POLYGON_MODE_BACK_FILL) &&
       p.add(m::SHADE_MODEL, m::SHADE_MODEL_SMOOTH);
  if (!ok) [[unlikely]] return nullptr;
  Nv30GdPipeline* made = pipelines_.emplace(p);
  return made;
}

void Nv30GraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  Nv30GdPipeline* p = owned(pipelines_, pipeline);
  if (p != nullptr) (void)pipelines_.erase(p);
}

g::ICommandBuffer* Nv30GraphicsDevice::create_command_buffer() { return recorders_.emplace(allocator_, kNv30GdConstantBytes); }

void Nv30GraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  Nv30GdCommands* c = owned(recorders_, commands);
  if (c != nullptr) (void)recorders_.erase(c);
}

// --- submit ----------------------------------------------------------------------------------------------------------------------------

bool Nv30GraphicsDevice::use(Nv30Buffer* b, uint8_t domains) {
  Nv30BufferManager* manager = backend_.buffers();
  if (manager == nullptr || b == nullptr) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
  for (Nv30Buffer* u : used_) {
    if (u == b) return (b->domain() & domains) != 0 || fail(Nv30GdFailure::Placement);
  }
  if ((b->domain() & domains) == 0 && manager->place(b, domains) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::Placement);
  if (!used_.push_back(b)) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  manager->pin(b);
  return true;
}

void Nv30GraphicsDevice::unpin_used(bool fenced, uint32_t sequence) {
  Nv30BufferManager* manager = backend_.kept_buffers();
  if (manager != nullptr) {
    for (Nv30Buffer* b : used_) {
      if (fenced) manager->mark_used(b, sequence);
      manager->unpin(b);
    }
  }
  used_.clear();
}

bool Nv30GraphicsDevice::flush(uint32_t* sequence) {
  INv30MethodSink* sink = backend_.sink();
  if (sink == nullptr) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
  const Nv30Status sent = stream_.replay(*sink);
  stream_.clear();
  // Whatever part reached the ring runs: fence it either way, so that the buffers it reads are not reused before it finished.
  const Nv30Status fenced = backend_.fence(sequence);
  const Nv30Status waited = fenced == Nv30Status::Ok ? backend_.wait(*sequence) : fenced;
  ++batches_;
  if (sent != Nv30Status::Ok || waited != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::ChannelFailed);
  return true;
}

bool Nv30GraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = Nv30GdFailure::None;
  failure_line_ = 0;
  Nv30GdCommands* recording = owned(recorders_, commands);
  if (!ready_ || recording == nullptr || !recording->end()) [[unlikely]] return fail(Nv30GdFailure::NotRecorded);
  GdLock guard(backend_.lock());
  if (backend_.buffers() == nullptr || backend_.sink() == nullptr) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
  // After a resume the objects are gone: make them again and send the start-up before anything else.
  if (backend_.objects_lost() && !open_and_start()) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
  ++submit_stamp_;
  ++submits_;
  stream_.clear();
  used_.clear();
  arena_used_ = 0;
  loaded_vs_ = nullptr;
  state_pipeline_ = nullptr;
  textures_enabled_ = 0xff;   // every unit is disabled by the first draw that does not sample it
  bool ok = use(arena_, kNv30DomainVram) && translate(*recording);
  uint32_t sequence = 0;
  bool fenced = false;
  if (ok && !stream_.empty()) {
    ok = flush(&sequence);
    fenced = true;
  }
  stream_.clear();
  unpin_used(fenced, sequence);
  return ok;
}

bool Nv30GraphicsDevice::translate(const Nv30GdCommands& recording) {
  Draw d;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording.constants();
  for (const g::RecordedCommand c : recording.commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass) [[unlikely]] return fail(Nv30GdFailure::BadPass);
        if (!begin_pass(pass, c.pass)) [[unlikely]] return false;
        in_pass = true;
        d.pipeline_dirty = d.viewport_dirty = d.textures_dirty = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(Nv30GdFailure::BadPass);
        in_pass = false;
        break;
      case Type::BindPipeline:
        d.pipeline = owned(pipelines_, c.pipeline);
        if (d.pipeline == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
        d.pipeline_dirty = d.constants_dirty = d.textures_dirty = d.vertices_dirty = true;
        break;
      case Type::BindVertexBuffer:
        if (c.unit >= kNv30GdVertexBuffers) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
        d.vertex[c.unit] = owned(buffers_, c.buffer);
        d.vertex_offset[c.unit] = c.offset;
        if (c.buffer != nullptr && d.vertex[c.unit] == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
        d.vertices_dirty = true;
        break;
      case Type::BindIndexBuffer:
        d.index = owned(buffers_, c.buffer);
        d.index_offset = c.offset;
        d.index_type = c.index_type;
        if (c.buffer != nullptr && d.index == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed)) [[unlikely]] return fail(Nv30GdFailure::NotRecorded);
        d.constants = pushed;
        d.constants_dirty = true;
        break;
      }
      case Type::BindTexture: {
        if (c.unit >= kNv30GdTextureUnits) [[unlikely]] return fail(Nv30GdFailure::TextureRefused);
        // A view is taken only when it is the whole (one-level, one-layer) image.
        const g::TextureView& v = c.texture_view;
        if (c.has_view && (v.kind != g::TextureKind::Texture2D || v.base_level != 0 || v.level_count > 1 || v.first_layer != 0 ||
                           v.layer_count > 1)) [[unlikely]] {
          return fail(Nv30GdFailure::Unsupported);
        }
        d.texture[c.unit] = owned(images_, c.image);
        d.sampler[c.unit] = c.sampler;
        if (d.texture[c.unit] == nullptr) [[unlikely]] return fail(Nv30GdFailure::TextureRefused);
        d.textures_dirty = true;
        break;
      }
      case Type::SetViewport:
        d.viewport = c.viewport;
        d.has_viewport = true;
        d.viewport_dirty = true;
        break;
      case Type::SetScissor:
        d.scissor = c.scissor;
        d.has_scissor = true;
        d.viewport_dirty = true;
        break;
      case Type::SetViewportAt:
      case Type::SetScissorAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] return fail(Nv30GdFailure::Unsupported);   // one viewport
        if (c.type == Type::SetViewportAt) {
          d.viewport = c.viewport;
          d.has_viewport = true;
        } else {
          d.scissor = c.scissor;
          d.has_scissor = true;
        }
        d.viewport_dirty = true;
        break;
      case Type::SetTopology: d.topology = c.topology; break;
      case Type::Draw:
      case Type::DrawIndexed:
        if (!in_pass) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
        if (!emit_draw(pass, d, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(Nv30GdFailure::Unsupported);   // queries, compute, copies, resolves, storage: features this device does not offer
    }
  }
  if (in_pass) [[unlikely]] return fail(Nv30GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool Nv30GraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  const uint32_t count = pass.color != nullptr ? pass.color_target_count : 0;
  if (count > family_.color_targets() || (count == 0 && pass.depth == nullptr)) [[unlikely]] return fail(Nv30GdFailure::BadPass);
  for (uint32_t i = 0; i <= g::kMaxColorTargets; ++i) {
    if (pass.first_layer[i] != 0 || pass.level[i] != 0) [[unlikely]] return fail(Nv30GdFailure::BadPass);   // one level, one layer
  }
  for (uint32_t i = 0; i < count; ++i) {
    Nv30GdImage* image = owned(images_, i == 0 ? pass.color : pass.extra_colors[i - 1]);
    if (image == nullptr || image->depth() || (image->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(Nv30GdFailure::BadPass);
    if (i == 0) {
      p.width = image->extent().width;
      p.height = image->extent().height;
    } else if (image->extent().width != p.width || image->extent().height != p.height || image->rt_format() != p.color[0]->rt_format() ||
               image->swizzled() != p.color[0]->swizzled()) [[unlikely]] {
      return fail(Nv30GdFailure::BadPass);   // one RT_FORMAT, one size and one layout for every target
    }
    for (uint32_t j = 0; j < i; ++j) {
      if (p.color[j] == image) [[unlikely]] return fail(Nv30GdFailure::BadPass);
    }
    p.color[i] = image;
  }
  p.color_count = count;
  if (pass.depth != nullptr) {
    p.depth = owned(images_, pass.depth);
    if (p.depth == nullptr || !p.depth->depth()) [[unlikely]] return fail(Nv30GdFailure::BadPass);
    if (count == 0) {
      p.width = p.depth->extent().width;
      p.height = p.depth->extent().height;
    } else if (p.depth->extent().width != p.width || p.depth->extent().height != p.height) [[unlikely]] {
      return fail(Nv30GdFailure::BadPass);
    }
  }
  Nv30RenderTargets rt;
  rt.width = p.width;
  rt.height = p.height;
  rt.color_count = count;
  rt.format = count != 0 ? p.color[0]->rt_format() : Nv30ColorFormat::A8R8G8B8;
  rt.swizzled = count != 0 && p.color[0]->swizzled();
  for (uint32_t i = 0; i < count; ++i) {
    if (!use(p.color[i]->buffer, kNv30DomainVram)) [[unlikely]] return false;
    rt.color[i].offset = static_cast<uint32_t>(p.color[i]->buffer->offset());
    rt.color[i].pitch = p.color[i]->pitch();
  }
  if (p.depth != nullptr) {
    if (!use(p.depth->buffer, kNv30DomainVram)) [[unlikely]] return false;
    rt.zeta = Nv30ZetaFormat::Z24S8;
    rt.depth.offset = static_cast<uint32_t>(p.depth->buffer->offset());
    rt.depth.pitch = p.depth->pitch();
  }
  if (nv30_set_render_targets(stream_, family_, rt, &p.origin) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::BadPass);

  // The clear covers the scissor rectangle (section 11): the whole target.
  uint32_t buffers = 0;
  if (pass.clear_color && count != 0) buffers |= kNv30ClearColor;
  if ((pass.clear_depth || pass.clear_stencil) && p.depth != nullptr) buffers |= kNv30ClearDepth | kNv30ClearStencil;
  if (buffers == 0) return true;
  uint32_t color = 0, depth = 0;
  const g::Vec4& v = pass.clear_color_value;
  if (count != 0 && nv30_pack_clear_color(rt.format, unorm8(v.x), unorm8(v.y), unorm8(v.z), unorm8(v.w), 0, &color) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::StateRefused);
  }
  if (p.depth != nullptr) {
    // Z24S8: the depth in bits 31:8, the stencil (never tested here) in bits 7:0; CLEAR_BUFFERS says which of the two are written.
    const uint32_t depth24 = f_unorm(bits_of(pass.clear_depth_value), kFloatDepth24, 0xffffff);
    if (nv30_pack_clear_depth(true, depth24, pass.clear_stencil_value, &depth) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    if (!pass.clear_depth) buffers &= ~kNv30ClearDepth;
  }
  if (nv30_set_scissor(stream_, 0, 0, p.width, p.height) != Nv30Status::Ok ||
      nv30_clear(stream_, family_, depth, color, buffers) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::StateRefused);
  }
  return true;
}

bool Nv30GraphicsDevice::emit_pipeline(const Nv30GdPipeline& pipeline, const Pass& p) {
  for (uint32_t i = 0; i < pipeline.state_count; ++i) {
    const uint32_t value[1] = {pipeline.state[i][1]};
    if (stream_.method(kNv30Sub3d, pipeline.state[i][0], ArrayView<const uint32_t>(value, 1)) != Nv30Status::Ok) [[unlikely]] {
      return fail(Nv30GdFailure::OutOfMemory);
    }
  }
  // Depth testing needs a depth target in the pass.
  const bool depth = p.depth != nullptr;
  const uint32_t depth_words[2] = {pipeline.depth_write && depth ? 1u : 0u, pipeline.depth_test && depth ? 1u : 0u};
  if (stream_.method(kNv30Sub3d, m::DEPTH_WRITE_ENABLE, ArrayView<const uint32_t>(depth_words, 2)) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::OutOfMemory);
  }
  const Nv30GdShader& vs = *pipeline.vs;
  if (loaded_vs_ != &vs) {
    if (nv30_upload_vertex_program(stream_, family_, 0, vs.vp_words.view()) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    loaded_vs_ = &vs;
  }
  Nv30VertexProgramBind bind;
  bind.start_slot = 0;
  bind.attrib_en = vs.metadata.target[kNv30VpTargetAttribEn];
  bind.result_en = vs.metadata.target[kNv30VpTargetResultEn];
  if (nv30_bind_vertex_program(stream_, family_, bind) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
  state_pipeline_ = &pipeline;
  return true;
}

bool Nv30GraphicsDevice::emit_vertex_constants(const Nv30GdPipeline& pipeline, ConstByteView constants) {
  // The push constants as words (rows the draw did not push read 0).
  for (uint32_t& w : constant_words_) w = 0;
  const uint64_t words = (constants.size() < kNv30GdConstantBytes ? constants.size() : kNv30GdConstantBytes) / 4;
  for (uint64_t i = 0; i < words; ++i) constant_words_[i] = load32(constants, i * 4);
  const Nv30GdShader& vs = *pipeline.vs;
  const uint64_t count = vs.uniforms.count();
  if (count == 0) return true;
  List<uint32_t> values(allocator_);
  if (!values.resize(count)) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  for (uint64_t i = 0; i < count; ++i) {
    const gpu::ShaderUniform& u = vs.uniforms[i];
    values[i] = u.kind == gpu::ShaderUniform::Kind::Constant ? constant_words_[uint32_t{u.index} * 4 + u.component] : u.bits;
  }
  if (nv30_upload_vertex_constants(stream_, family_, 0, values.view()) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
  return true;
}

bool Nv30GraphicsDevice::emit_fragment_program(const Nv30GdPipeline& pipeline, ConstByteView constants) {
  (void)constants;   // constant_words_ holds them (emit_vertex_constants ran first)
  const Nv30GdShader& fs = *pipeline.fs;
  const uint64_t bytes = fs.fp_code.count();
  if (!scratch_.resize(bytes) || !scratch_.view().copy_from(fs.fp_code.view())) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  const Nv30ShaderIsa isa = chip_.curie ? Nv30ShaderIsa::Curie : Nv30ShaderIsa::Rankine;
  if (!nv30_fp_write_constants(isa, scratch_.view(), fs.uniforms.view(), ArrayView<const uint32_t>(constant_words_, kNv30GdConstantRows * 4)))
      [[unlikely]] {
    return fail(Nv30GdFailure::StateRefused);
  }
  if (bytes > arena_bytes_) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
  uint64_t at = (arena_used_ + kNv30GdFpAlignment - 1) & ~uint64_t{kNv30GdFpAlignment - 1};
  if (at > arena_bytes_ - bytes) {
    // The arena is full: what was translated so far runs first, then the arena is reused.
    uint32_t sequence = 0;
    if (!flush(&sequence)) [[unlikely]] return false;
    at = 0;
  }
  Nv30BufferManager* manager = backend_.buffers();
  if (manager == nullptr || manager->write(arena_, at, ConstByteView(scratch_.view())) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::NotRunning);
  }
  arena_used_ = at + bytes;
  Nv30FragmentProgramBind bind;
  bind.offset = static_cast<uint32_t>(arena_->offset() + at);
  bind.dma1 = false;
  bind.control = fs.metadata.target[kNv30FpTargetControl];
  bind.tex_units = fs.metadata.target[kNv30FpTargetTexUnits];
  if (nv30_bind_fragment_program(stream_, family_, bind) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
  return true;
}

bool Nv30GraphicsDevice::emit_textures(const Nv30GdPipeline& pipeline, Draw& d) {
  const uint32_t used = pipeline.fs->metadata.samplers_used & 0xffu;
  for (uint32_t unit = 0; unit < kNv30GdTextureUnits; ++unit) {
    if ((used >> unit & 1u) == 0) {
      if ((textures_enabled_ >> unit & 1u) != 0 && nv30_disable_texture(stream_, unit) != Nv30Status::Ok) [[unlikely]] {
        return fail(Nv30GdFailure::OutOfMemory);
      }
      continue;
    }
    Nv30GdImage* image = d.texture[unit];
    if (image == nullptr || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(Nv30GdFailure::TextureRefused);
    const g::SamplerDesc& s = d.sampler[unit];
    if (s.mip_filter != g::MipFilter::None && s.mip_filter != g::MipFilter::Nearest && s.mip_filter != g::MipFilter::Linear) [[unlikely]] {
      return fail(Nv30GdFailure::TextureRefused);
    }
    const auto wrap = [](g::AddressMode mode, Nv30Wrap* out) {
      if (mode != g::AddressMode::Repeat && mode != g::AddressMode::ClampToEdge) return false;   // kFeatureAddressModes is not offered
      *out = mode == g::AddressMode::Repeat ? Nv30Wrap::Repeat : Nv30Wrap::ClampToEdge;
      return true;
    };
    Nv30TextureDesc t;
    if (!wrap(s.address_u, &t.wrap_s) || !wrap(s.address_v, &t.wrap_t) || s.unnormalized || s.custom_border ||
        s.reduction != g::SamplerReduction::Weighted || s.max_anisotropy > 1) [[unlikely]] {
      return fail(Nv30GdFailure::TextureRefused);
    }
    if (!use(image->buffer, kNv30DomainVram | kNv30DomainGart)) [[unlikely]] return false;
    t.format = Nv30TexelFormat::A8R8G8B8;
    t.layout = image->swizzled() ? Nv30TextureLayout::Swizzled : Nv30TextureLayout::Linear;
    t.dimensions = 2;
    t.width = image->extent().width;
    t.height = image->extent().height;
    t.levels = 1;
    t.pitch = image->swizzled() ? 0 : image->pitch();
    t.offset = static_cast<uint32_t>(image->buffer->offset());
    t.gart = image->buffer->domain() == kNv30DomainGart;
    t.wrap_r = Nv30Wrap::Repeat;
    const g::Filter mag = g::magnification_filter(s);
    t.min_filter = s.filter == g::Filter::Linear ? Nv30Filter::Linear : Nv30Filter::Nearest;
    t.mag_filter = mag == g::Filter::Linear ? Nv30Filter::Linear : Nv30Filter::Nearest;
    t.mip_filter = Nv30MipFilter::None;   // one level: the mip filter has nothing to choose from
    if (image->rgba()) {
      // R8G8B8A8 in memory read through the A8R8G8B8 code: the red field holds blue and the blue field red.
      t.swizzle[0] = Nv30SwizzleSource::Z;
      t.swizzle[2] = Nv30SwizzleSource::X;
    }
    Nv30TextureWords words;
    if (nv30_texture_words(chip_.curie, t, &words) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::TextureRefused);
    if (nv30_set_texture(stream_, family_, unit, words) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::TextureRefused);
  }
  // A texture may have been drawn into by an earlier pass: the texture cache must not keep the old texels (Curie).
  if (used != 0 && nv30_flush_texture_cache(stream_, family_) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  textures_enabled_ = used;
  return true;
}

bool Nv30GraphicsDevice::emit_viewport(const Pass& p, const Draw& d) {
  // Without set_viewport the viewport is the whole target, depth 0..1.
  const g::Viewport& v = d.viewport;
  const uint32_t x = d.has_viewport ? bits_of(v.x) : kFloatZero, y = d.has_viewport ? bits_of(v.y) : kFloatZero;
  const uint32_t w = d.has_viewport ? bits_of(v.width) : f_from(p.width), h = d.has_viewport ? bits_of(v.height) : f_from(p.height);
  const uint32_t z0 = d.has_viewport ? bits_of(v.min_depth) : kFloatZero, z1 = d.has_viewport ? bits_of(v.max_depth) : kFloatOne;
  // The window the transform maps to: the viewport's pixels inside the target (a negative size flips the viewport).
  const uint32_t x_end = f_add(x, w), y_end = f_add(y, h);
  const uint32_t x0 = f_to_unsigned(f_min(x, x_end), sf::Rounding::Down), x1 = f_to_unsigned(f_max(x, x_end), sf::Rounding::Up);
  const uint32_t y0 = f_to_unsigned(f_min(y, y_end), sf::Rounding::Down), y1 = f_to_unsigned(f_max(y, y_end), sf::Rounding::Up);
  const uint32_t wx0 = x0 < p.width ? x0 : p.width, wx1 = x1 < p.width ? x1 : p.width;
  const uint32_t wy0 = y0 < p.height ? y0 : p.height, wy1 = y1 < p.height ? y1 : p.height;
  // The scissor: the one set, inside the target, or the whole target.
  int64_t sx0 = 0, sy0 = 0, sx1 = p.width, sy1 = p.height;
  if (d.has_scissor) {
    sx0 = d.scissor.x;
    sy0 = d.scissor.y;
    sx1 = sx0 + int64_t{d.scissor.width};
    sy1 = sy0 + int64_t{d.scissor.height};
    sx0 = sx0 < 0 ? 0 : sx0;
    sy0 = sy0 < 0 ? 0 : sy0;
    sx1 = sx1 > p.width ? p.width : sx1;
    sy1 = sy1 > p.height ? p.height : sy1;
  }
  if (wx1 <= wx0 || wy1 <= wy0 || sx1 <= sx0 || sy1 <= sy0) return false;   // nothing to draw

  const uint32_t half_w = f_mul(w, kFloatHalf), half_h = f_mul(h, kFloatHalf);
  Nv30Viewport out;
  out.x = static_cast<uint16_t>(wx0 + p.origin.x);
  out.y = static_cast<uint16_t>(wy0 + p.origin.y);
  out.width = static_cast<uint16_t>(wx1 - wx0);
  out.height = static_cast<uint16_t>(wy1 - wy0);
  out.translate[0] = f_add(f_add(x, half_w), f_from(p.origin.x));
  out.translate[1] = f_add(f_add(y, half_h), f_from(p.origin.y));
  out.translate[2] = z0;
  out.translate[3] = kFloatZero;
  out.scale[0] = half_w;
  out.scale[1] = half_h;
  out.scale[2] = f_sub(z1, z0);
  out.scale[3] = kFloatZero;
  out.depth_near = f_min(z0, z1);
  out.depth_far = f_max(z0, z1);
  return nv30_set_viewport(stream_, out) == Nv30Status::Ok &&
         nv30_set_scissor(stream_, static_cast<uint32_t>(sx0) + p.origin.x, static_cast<uint32_t>(sy0) + p.origin.y,
                          static_cast<uint32_t>(sx1 - sx0), static_cast<uint32_t>(sy1 - sy0)) == Nv30Status::Ok;
}

bool Nv30GraphicsDevice::emit_vertices(const Nv30GdPipeline& pipeline, const Draw& d) {
  Nv30VertexAttribute attributes[kNv30VertexAttributes];
  Nv30BufferManager* manager = backend_.buffers();
  for (uint32_t i = 0; i < pipeline.attribute_count; ++i) {
    const Nv30GdAttribute& a = pipeline.attributes[i];
    Nv30GdBuffer* b = d.vertex[a.slot];
    if (b == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
    if (!use(b->buffer, kNv30DomainVram | kNv30DomainGart)) [[unlikely]] return false;
    if (manager == nullptr || !b->flush(*manager)) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
    const uint64_t offset = b->buffer->offset() + d.vertex_offset[a.slot] + a.offset;
    if (d.vertex_offset[a.slot] > b->size() || offset > kMaxVertexOffset) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    Nv30VertexAttribute& out = attributes[a.location];
    out.enabled = true;
    out.offset = static_cast<uint32_t>(offset);
    out.gart = b->buffer->domain() == kNv30DomainGart;
    out.type = Nv30VertexType::V32Float;
    out.components = a.components;
    out.stride = static_cast<uint8_t>(a.stride);
  }
  if (nv30_set_vertex_attributes(stream_, ArrayView<const Nv30VertexAttribute>(attributes, kNv30VertexAttributes)) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::StateRefused);
  }
  return true;
}

bool Nv30GraphicsDevice::emit_draw(Pass& p, Draw& d, const g::RecordedCommand& c, bool indexed) {
  if (d.pipeline == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
  const Nv30GdPipeline& pipeline = *d.pipeline;
  if (pipeline.color_targets > p.color_count && p.color_count != 0) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
  if (c.instance_count == 0 || c.count == 0) return true;   // nothing to draw
  if (c.instance_count != 1 || c.first_instance != 0) [[unlikely]] return fail(Nv30GdFailure::Unsupported);   // no instancing
  bool known = false;
  const Nv30Primitive primitive = primitive_of(d.topology, &known);
  if (!known) [[unlikely]] return fail(Nv30GdFailure::Unsupported);
  for (uint32_t unit = 0; unit < p.color_count; ++unit) {
    for (uint32_t t = 0; t < kNv30GdTextureUnits; ++t) {
      if (d.texture[t] == p.color[unit] && (pipeline.fs->metadata.samplers_used >> t & 1u) != 0) [[unlikely]] {
        return fail(Nv30GdFailure::TextureRefused);   // a target sampled in its own pass
      }
    }
  }
  if (d.viewport_dirty) {
    d.empty_window = !emit_viewport(p, d);
    d.viewport_dirty = false;
  }
  if (d.empty_window) return true;   // the viewport or scissor covers nothing: the draw has no pixels
  if (d.pipeline_dirty || state_pipeline_ != &pipeline) {
    if (!emit_pipeline(pipeline, p)) [[unlikely]] return false;
    d.pipeline_dirty = false;
    d.constants_dirty = true;
  }
  if (d.constants_dirty) {
    if (!emit_vertex_constants(pipeline, d.constants) || !emit_fragment_program(pipeline, d.constants)) [[unlikely]] return false;
    d.constants_dirty = false;
  }
  if (d.textures_dirty) {
    if (!emit_textures(pipeline, d)) [[unlikely]] return false;
    d.textures_dirty = false;
  }
  if (d.vertices_dirty) {
    if (!emit_vertices(pipeline, d)) [[unlikely]] return false;
    d.vertices_dirty = false;
  }
  // Mesa writes the vertex cache invalidate after every state validation (section 11).
  if (nv30_invalidate_vertex_cache(stream_) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  if (!indexed) {
    if (nv30_draw_arrays(stream_, primitive, c.first, c.count) != Nv30Status::Ok) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    return true;
  }
  Nv30GdBuffer* index = d.index;
  if (index == nullptr) [[unlikely]] return fail(Nv30GdFailure::BadDraw);
  const uint32_t size = d.index_type == g::IndexType::Uint16 ? 2 : 4;
  const uint64_t room = d.index_offset <= index->size() ? (index->size() - d.index_offset) / size : 0;
  if (c.first > room || c.count > room - c.first) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
  if (family_.index_buffers()) {
    // Indices from memory (the 0x4097 class): the buffer must be on the GPU with what the CPU wrote.
    Nv30BufferManager* manager = backend_.buffers();
    if (!use(index->buffer, kNv30DomainVram | kNv30DomainGart)) [[unlikely]] return false;
    if (manager == nullptr || !index->flush(*manager)) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
    const uint64_t offset = index->buffer->offset() + d.index_offset;
    if (offset > 0xffffffffull) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    Nv30IndexBuffer ib;
    ib.offset = static_cast<uint32_t>(offset);
    ib.gart = index->buffer->domain() == kNv30DomainGart;
    ib.sixteen_bit = size == 2;
    if (nv30_draw_indexed(stream_, family_, primitive, ib, c.first, c.count, c.vertex_offset) != Nv30Status::Ok) [[unlikely]] {
      return fail(Nv30GdFailure::StateRefused);
    }
    return true;
  }
  // Inline indices (every other class, section 11), read from the buffer's CPU copy; the vertex offset is added here.
  const ConstByteView bytes = index->contents().subview(d.index_offset + uint64_t{c.first} * size, uint64_t{c.count} * size);
  if (size == 2 && c.vertex_offset == 0) {
    List<uint16_t> list(allocator_);
    if (!list.resize(c.count)) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
    for (uint32_t i = 0; i < c.count; ++i) list[i] = static_cast<uint16_t>(bytes[2 * i] | bytes[2 * i + 1] << 8);
    if (nv30_draw_inline_u16(stream_, family_, primitive, ArrayView<const uint16_t>(list.view()), 0) != Nv30Status::Ok) [[unlikely]] {
      return fail(Nv30GdFailure::StateRefused);
    }
    return true;
  }
  List<uint32_t> list(allocator_);
  if (!list.resize(c.count)) [[unlikely]] return fail(Nv30GdFailure::OutOfMemory);
  for (uint32_t i = 0; i < c.count; ++i) {
    const int64_t value = (size == 2 ? int64_t{bytes[2 * i] | bytes[2 * i + 1] << 8} : int64_t{load32(bytes, 4 * uint64_t{i})}) + c.vertex_offset;
    if (value < 0 || value > 0xffffffffll) [[unlikely]] return fail(Nv30GdFailure::StateRefused);
    list[i] = static_cast<uint32_t>(value);
  }
  if (nv30_draw_inline_u32(stream_, family_, primitive, ArrayView<const uint32_t>(list.view()), 0) != Nv30Status::Ok) [[unlikely]] {
    return fail(Nv30GdFailure::StateRefused);
  }
  return true;
}

bool Nv30GraphicsDevice::present(g::IImage* image) {
  failure_ = Nv30GdFailure::None;
  failure_line_ = 0;
  Nv30GdImage* i = owned(images_, image);
  if (!ready_ || i == nullptr || (i->usage() & g::kImagePresent) == 0 || i->depth() || i->rgba() || i->swizzled()) [[unlikely]] {
    return fail(Nv30GdFailure::BadPass);   // the scanout is XRGB8888: a B8G8R8A8 present image only
  }
  GdLock guard(backend_.lock());
  Nv30GdScanout scanout;
  if (backend_.buffers() == nullptr || !backend_.scanout(&scanout)) [[unlikely]] return fail(Nv30GdFailure::NotRunning);
  used_.clear();
  if (!use(i->buffer, kNv30DomainVram | kNv30DomainGart)) [[unlikely]] {
    unpin_used(false, 0);
    return false;
  }
  const uint32_t width = i->extent().width < scanout.width ? i->extent().width : scanout.width;
  const uint32_t height = i->extent().height < scanout.height ? i->extent().height : scanout.height;
  Nv30Copy copy;
  const bool vram = i->buffer->domain() == kNv30DomainVram;
  copy.src_handle = vram ? kNv30HandleVram : kNv30HandleGart;
  copy.dst_handle = kNv30HandleVram;
  copy.src_offset = static_cast<uint32_t>(i->buffer->offset());
  copy.dst_offset = scanout.offset;
  copy.src_pitch = static_cast<int32_t>(i->pitch());
  copy.dst_pitch = static_cast<int32_t>(scanout.pitch);
  copy.line_bytes = width * 4;
  copy.lines = height;
  uint32_t sequence = 0;
  bool ok = width != 0 && height != 0;
  bool fenced = false;
  if (ok) {
    ok = backend_.copy(copy) == Nv30Status::Ok;
    // Fence whatever reached the ring.
    fenced = backend_.fence(&sequence) == Nv30Status::Ok;
    ok = ok && fenced && backend_.wait(sequence) == Nv30Status::Ok;
  }
  unpin_used(fenced, sequence);
  if (!ok) [[unlikely]] return fail(Nv30GdFailure::ChannelFailed);
  return true;
}

// --- the device's GPU side ---------------------------------------------------------------------------------------------------------------

Nv30DeviceGdBackend::~Nv30DeviceGdBackend() = default;

Nv30Status Nv30DeviceGdBackend::open_objects(Nv30GdObjects* out) {
  if (out == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  Nv30Objects* objects = device_.objects();
  Nv30Gart* gart = device_.gart();
  Nv30KernelChannel* channel = device_.channel();
  Nv30BufferManager* manager = device_.buffers();
  if (objects == nullptr || gart == nullptr || channel == nullptr || manager == nullptr) [[unlikely]] return Nv30Status::NoDevice;
  if (!channel->has_gart()) [[unlikely]] return Nv30Status::Unsupported;   // the 3D object's TEXTURE1 and VTXBUF1 slots name the GART
  if (made_count_ != 0) close_objects();
  if (notifiers_ == nullptr) {
    // Section 11: one GART page for the notifiers, the fence notifier at its start (4 KiB aligned). Pinned: its GART offset is fixed.
    Nv30BufferDesc desc;
    desc.bytes = kNv30PageBytes;
    desc.domains = kNv30DomainGart;
    desc.preferred = kNv30DomainGart;
    const Nv30Status made = manager->create(desc, &notifiers_);
    if (made != Nv30Status::Ok) [[unlikely]] {
      notifiers_ = nullptr;
      return made;
    }
    manager->pin(notifiers_);
  }
  const bool big_endian = device_.config().host_big_endian;
  const Nv30Chip& chip = device_.chip();
  const uint32_t object_bytes = chip.rankine ? kNv30RankineObjectBytes : kNv30CurieObjectBytes;
  const uint64_t page = notifiers_->offset();
  const auto bind = [&](uint32_t handle, Optional<uint32_t> instance, uint32_t bytes) {
    if (!instance.has_value()) [[unlikely]] return false;
    if (objects->bind(kNv30KernelChannelId, handle, Nv30Engine::Graphics, instance) != nv_memfifo::NvMemFifoRamhtStatus::Ok) [[unlikely]] {
      (void)objects->destroy(instance.value(), bytes);
      return false;
    }
    made_[made_count_++] = Made{handle, instance.value(), bytes};
    return true;
  };
  namespace mf = nv_memfifo;
  const bool ok =
      bind(kNv30GdHandle3d, objects->create_graphics(chip.row.class_3d, big_endian), object_bytes) &&
      bind(kNv30GdHandleNull, objects->create_graphics(0x0030, big_endian), object_bytes) &&
      bind(kNv30GdHandleFence,
           gart->create_dma_object(*objects, mf::kNvmfDmaInMemory, mf::NvMemFifoDmaAccess::ReadWrite, page + kNv30GdFenceOffset, kNv30GdFenceBytes),
           16) &&
      bind(kNv30GdHandleNotify,
           gart->create_dma_object(*objects, mf::kNvmfDmaInMemory, mf::NvMemFifoDmaAccess::ReadWrite, page + kNv30GdNotifyOffset, kNv30GdNotifyBytes),
           16) &&
      bind(kNv30GdHandleQuery,
           gart->create_dma_object(*objects, mf::kNvmfDmaInMemory, mf::NvMemFifoDmaAccess::ReadWrite, page + kNv30GdQueryOffset, kNv30GdQueryBytes),
           16);
  if (!ok) [[unlikely]] {
    close_objects();
    return Nv30Status::OutOfMemory;
  }
  out->three_d = kNv30GdHandle3d;
  out->dma.vram = kNv30HandleVram;
  out->dma.gart = kNv30HandleGart;
  out->dma.null_object = kNv30GdHandleNull;
  out->dma.notify = kNv30GdHandleNotify;
  out->dma.fence = kNv30GdHandleFence;
  out->dma.query = kNv30GdHandleQuery;
  return Nv30Status::Ok;
}

void Nv30DeviceGdBackend::close_objects() {
  Nv30Objects* objects = device_.objects();
  if (objects != nullptr) {
    while (made_count_ != 0) {
      const Made& made = made_[--made_count_];
      (void)objects->unbind(kNv30KernelChannelId, made.handle);
      (void)objects->destroy(made.instance, made.bytes);
    }
  }
  made_count_ = 0;
  Nv30BufferManager* manager = device_.kept_buffers();
  if (manager != nullptr && notifiers_ != nullptr) {
    manager->unpin(notifiers_);
    (void)manager->destroy(notifiers_);
  }
  notifiers_ = nullptr;
}

void Nv30DeviceGdBackend::forget() { made_count_ = 0; }

bool Nv30DeviceGdBackend::objects_lost() {
  Nv30Objects* objects = device_.objects();
  if (objects == nullptr) return false;   // not running: the submit is refused before
  if (made_count_ == 0) return true;
  if (objects->lookup(kNv30KernelChannelId, kNv30GdHandle3d).has_value()) return false;
  forget();   // instance memory was rebuilt: the instances may belong to other objects now
  return true;
}

Nv30BufferManager* Nv30DeviceGdBackend::buffers() { return device_.buffers(); }
Nv30BufferManager* Nv30DeviceGdBackend::kept_buffers() { return device_.kept_buffers(); }

INv30MethodSink* Nv30DeviceGdBackend::sink() {
  Nv30KernelChannel* channel = device_.channel();
  if (channel == nullptr) [[unlikely]] return nullptr;
  methods_.reset();
  methods_.emplace(*channel);
  return &methods_.value();
}

Nv30Status Nv30DeviceGdBackend::copy(const Nv30Copy& copy) {
  Nv30KernelChannel* channel = device_.channel();
  return channel != nullptr ? channel->copy(copy) : Nv30Status::NoDevice;
}

Nv30Status Nv30DeviceGdBackend::fence(uint32_t* sequence) {
  Nv30KernelChannel* channel = device_.channel();
  return channel != nullptr ? channel->fence(sequence) : Nv30Status::NoDevice;
}

Nv30Status Nv30DeviceGdBackend::wait(uint32_t sequence) {
  Nv30KernelChannel* channel = device_.channel();
  return channel != nullptr ? channel->wait(sequence) : Nv30Status::NoDevice;
}

bool Nv30DeviceGdBackend::scanout(Nv30GdScanout* out) {
  if (display_ == nullptr || out == nullptr) return false;
  DisplayMode mode{0, 0};
  if (!display_->mode_info(display_->current_mode(), &mode)) [[unlikely]] return false;
  // Nv30DisplayDevice's framebuffer: VRAM from offset 0, 4 bytes a pixel, the pitch rounded up to 64.
  out->offset = 0;
  out->pitch = Nv30DisplayDevice::pitch_for(mode.width);
  out->width = mode.width;
  out->height = mode.height;
  return out->pitch != 0;
}

kernel::Mutex* Nv30DeviceGdBackend::lock() { return &device_.lock(); }

}  // namespace hardware::nv_nv30

#endif  // NV30_GRAPHICS_DEVICE
