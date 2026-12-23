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

// The A4xx 3D device; see AdrenoA4xxGraphicsDevice.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGraphicsDevice.hpp"

#if defined(ADRENO_A4XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using formats::ApiFormat;
using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
namespace ir3 = hardware::adreno_ir3;

namespace {

namespace sf = emulation::softfloat;

constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3f000000u, kFloatOneBits = 0x3f800000u, kFloatMinusOne = 0xbf800000u;
constexpr uint32_t kMaxConstantVec4 = 264;   // the larger stage area (VS)

// A float's bit pattern (reading a float needs no floating-point arithmetic).
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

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
uint32_t f_of_uint(uint32_t n) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, n, env));
}
// The value clamped to [0, 1]; NaN and -0 give +0.
uint32_t clamp_unit(uint32_t f) {
  if (sf::is_nan(sf::Format::F32, f) || (f & 0x80000000u) != 0) return kFloatZero;
  return f > kFloatOneBits ? kFloatOneBits : f;   // (positive floats order as their bit patterns)
}
// The smaller and the larger of two floats that are not NaN (NaN takes the other's place).
void order(uint32_t a, uint32_t b, uint32_t* lo, uint32_t* hi) {
  sf::Env env;
  *lo = static_cast<uint32_t>(sf::minimum(sf::Format::F32, a, b, env));
  *hi = static_cast<uint32_t>(sf::maximum(sf::Format::F32, a, b, env));
}

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
void write_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}
// Copies `words` into `memory` at byte `at`, little-endian; false when they do not fit.
[[nodiscard]] bool store_words(ByteView memory, uint64_t at, ArrayView<const uint32_t> words) {
  if (at > memory.size() || words.size() > (memory.size() - at) / 4) [[unlikely]] return false;
  for (uint64_t i = 0; i < words.size(); ++i) write_le32(memory, at + i * 4, words[i]);
  return true;
}
// 0xAARRGGBB with red and blue swapped: the word an R8G8B8A8 pixel is in memory.
constexpr uint32_t swap_red_blue(uint32_t v) { return (v & 0xff00ff00u) | ((v >> 16) & 0xffu) | ((v & 0xffu) << 16); }

// graphics::BlendFactor (by its numbering) as this unit's BlendFactor; the dual-source ones are refused by create_graphics_pipeline.
constexpr BlendFactor kBlendFactors[graphics::kBlendFactorCount] = {
    BlendFactor::Zero,          BlendFactor::One,
    BlendFactor::SrcColor,      BlendFactor::OneMinusSrcColor,
    BlendFactor::SrcAlpha,      BlendFactor::OneMinusSrcAlpha,
    BlendFactor::DstColor,      BlendFactor::OneMinusDstColor,
    BlendFactor::DstAlpha,      BlendFactor::OneMinusDstAlpha,
    BlendFactor::SrcAlphaSaturate,
    BlendFactor::ConstantColor, BlendFactor::OneMinusConstantColor,
    BlendFactor::ConstantAlpha, BlendFactor::OneMinusConstantAlpha,
    BlendFactor::Zero,          BlendFactor::Zero, BlendFactor::Zero, BlendFactor::Zero,
};
// graphics::CompareOp, StencilOp and BlendOp are numbered as this unit's CompareFunc, StencilOp and BlendOp.
static_assert(static_cast<uint32_t>(CompareFunc::LessEqual) == static_cast<uint32_t>(graphics::CompareOp::LessEqual));
static_assert(static_cast<uint32_t>(CompareFunc::Always) == static_cast<uint32_t>(graphics::CompareOp::Always));
static_assert(static_cast<uint32_t>(StencilOp::DecrementWrap) == static_cast<uint32_t>(graphics::StencilOp::DecrementWrap));
static_assert(static_cast<uint32_t>(BlendOp::Max) == static_cast<uint32_t>(graphics::BlendOp::Max));

CompareFunc compare_of(graphics::CompareOp op) { return static_cast<CompareFunc>(static_cast<uint32_t>(op) & 7); }
StencilOp stencil_op_of(graphics::StencilOp op) { return static_cast<StencilOp>(static_cast<uint32_t>(op) & 7); }

BlendTarget blend_target(const graphics::BlendState& b) {
  BlendTarget t;
  t.blend = b.enable;
  t.rgb_src = kBlendFactors[static_cast<uint32_t>(b.src_color) % graphics::kBlendFactorCount];
  t.rgb_dst = kBlendFactors[static_cast<uint32_t>(b.dst_color) % graphics::kBlendFactorCount];
  t.alpha_src = kBlendFactors[static_cast<uint32_t>(b.src_alpha) % graphics::kBlendFactorCount];
  t.alpha_dst = kBlendFactors[static_cast<uint32_t>(b.dst_alpha) % graphics::kBlendFactorCount];
  t.rgb_op = static_cast<BlendOp>(static_cast<uint32_t>(b.color_op) % 5);
  t.alpha_op = static_cast<BlendOp>(static_cast<uint32_t>(b.alpha_op) % 5);
  t.write_mask = b.write_mask & 0xf;
  return t;
}

// The vertex-fetch format of a graphics::VertexFormat: the format of the same layout in the A4xx table. Empty for the one the fetcher has no code
// for (Bgrx8Unorm: B8G8R8X8_UNORM has no vertex code, so its fourth component could not be made 1).
Optional<ApiFormat> vertex_api_format(graphics::VertexFormat format) {
  using graphics::VertexFormat;
  using graphics::VertexType;
  switch (format) {
    case VertexFormat::Bgra8Unorm: return ApiFormat::B8G8R8A8_UNORM;
    case VertexFormat::Rgb10A2Unorm: return ApiFormat::R10G10B10A2_UNORM;
    case VertexFormat::Rgb10A2Uint: return ApiFormat::R10G10B10A2_UINT;
    case VertexFormat::Rg11B10Float: return ApiFormat::R11G11B10_FLOAT;
    case VertexFormat::Bgrx8Unorm: return {};
    default: break;
  }
  // [type][components - 1]
  static constexpr ApiFormat kTable[12][4] = {
      {ApiFormat::R32_FLOAT, ApiFormat::R32G32_FLOAT, ApiFormat::R32G32B32_FLOAT, ApiFormat::R32G32B32A32_FLOAT},
      {ApiFormat::R8_UNORM, ApiFormat::R8G8_UNORM, ApiFormat::R8G8B8_UNORM, ApiFormat::R8G8B8A8_UNORM},
      {ApiFormat::R8_SNORM, ApiFormat::R8G8_SNORM, ApiFormat::R8G8B8_SNORM, ApiFormat::R8G8B8A8_SNORM},
      {ApiFormat::R8_UINT, ApiFormat::R8G8_UINT, ApiFormat::R8G8B8_UINT, ApiFormat::R8G8B8A8_UINT},
      {ApiFormat::R8_SINT, ApiFormat::R8G8_SINT, ApiFormat::R8G8B8_SINT, ApiFormat::R8G8B8A8_SINT},
      {ApiFormat::R16_UNORM, ApiFormat::R16G16_UNORM, ApiFormat::R16G16B16_UNORM, ApiFormat::R16G16B16A16_UNORM},
      {ApiFormat::R16_SNORM, ApiFormat::R16G16_SNORM, ApiFormat::R16G16B16_SNORM, ApiFormat::R16G16B16A16_SNORM},
      {ApiFormat::R16_UINT, ApiFormat::R16G16_UINT, ApiFormat::R16G16B16_UINT, ApiFormat::R16G16B16A16_UINT},
      {ApiFormat::R16_SINT, ApiFormat::R16G16_SINT, ApiFormat::R16G16B16_SINT, ApiFormat::R16G16B16A16_SINT},
      {ApiFormat::R16_FLOAT, ApiFormat::R16G16_FLOAT, ApiFormat::R16G16B16_FLOAT, ApiFormat::R16G16B16A16_FLOAT},
      {ApiFormat::R32_UINT, ApiFormat::R32G32_UINT, ApiFormat::R32G32B32_UINT, ApiFormat::R32G32B32A32_UINT},
      {ApiFormat::R32_SINT, ApiFormat::R32G32_SINT, ApiFormat::R32G32B32_SINT, ApiFormat::R32G32B32A32_SINT},
  };
  const uint32_t type = static_cast<uint32_t>(graphics::vertex_format_type(format));
  const uint32_t components = graphics::vertex_format_components(format);
  if (type >= 12 || components == 0 || components > 4) [[unlikely]] return {};
  const ApiFormat api = kTable[type][components - 1];
  if (!vertex_format(api)) [[unlikely]] return {};
  return api;
}

// The colour formats of the device as A4xx formats.
Optional<ApiFormat> color_api_format(Format format) {
  switch (format) {
    case Format::B8G8R8A8Unorm: return ApiFormat::B8G8R8A8_UNORM;
    case Format::R8G8B8A8Unorm: return ApiFormat::R8G8B8A8_UNORM;
    default: return {};
  }
}

// graphics::AddressMode as Wrap; ClampToBorder and MirrorOnce belong to kFeatureAddressModes, which is not offered.
Optional<Wrap> wrap_of(graphics::AddressMode mode) {
  switch (mode) {
    case graphics::AddressMode::Repeat: return Wrap::Repeat;
    case graphics::AddressMode::ClampToEdge: return Wrap::ClampToEdge;
    case graphics::AddressMode::MirrorRepeat: return Wrap::MirrorRepeat;
    default: return {};
  }
}

// The scissor inside the pass (the whole pass without one), never past it.
Rect pass_scissor(bool has_scissor, const graphics::Rect2D& scissor, uint32_t width, uint32_t height) {
  Rect r{0, 0, width, height};
  if (!has_scissor) return r;
  const int64_t x0 = scissor.x < 0 ? 0 : scissor.x, y0 = scissor.y < 0 ? 0 : scissor.y;
  const int64_t x1 = int64_t{scissor.x} + scissor.width, y1 = int64_t{scissor.y} + scissor.height;
  const uint32_t cx0 = static_cast<uint32_t>(x0 > width ? width : x0), cy0 = static_cast<uint32_t>(y0 > height ? height : y0);
  const uint32_t cx1 = static_cast<uint32_t>(x1 < int64_t{cx0} ? cx0 : x1 > width ? width : x1);
  const uint32_t cy1 = static_cast<uint32_t>(y1 < int64_t{cy0} ? cy0 : y1 > height ? height : y1);
  return Rect{cx0, cy0, cx1 - cx0, cy1 - cy0};
}

// The element of `hive` that `object` (an interface pointer the caller passed) is, or null: found by walking the hive and comparing each element's
// interface address, so that a pointer that is not one of this device's objects is never cast to the device's type.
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

GdFailure writer_failure(const StreamWriter& w) { return w.error() == WriterError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::StateRefused; }

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "job failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------------------

class AdrenoA4xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA4xxGdBuffer(AdrenoA4xxGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AdrenoA4xxGdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool) override {
    ByteView range;
    if (memory_.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else memory_.clean();
  }
  uint32_t address() const { return memory_.gpu; }

 private:
  AdrenoA4xxGraphicsDevice& device_;
  uint64_t size_;
  GpuBuffer memory_;
};

class AdrenoA4xxGdImage final : public graphics::IImage {
 public:
  AdrenoA4xxGdImage(AdrenoA4xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA4xxGdImage() {
    device_.release(memory_);
    device_.release(stencil_memory_);
  }

  // Lays the image out (linear, section 9) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init(bool depth_allowed) {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxLevels) [[unlikely]]
      return false;
    SurfaceRequest request;
    request.width = w;
    request.height = h;
    request.levels = desc_.mip_levels;
    if (desc_.format == Format::D32Float) {
      // Depth (and stencil) as Z32_FLOAT with the separate S8 plane: drawn into, never sampled, presented or read by the CPU.
      if (!depth_allowed || usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      stencil_ = desc_.stencil;
      api_ = stencil_ ? ApiFormat::Z32_FLOAT_S8X24_UINT : ApiFormat::Z32_FLOAT;
      request.format = ApiFormat::Z32_FLOAT;
    } else {
      const Optional<ApiFormat> api = color_api_format(desc_.format);
      if (!api || (usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
      api_ = *api;
      request.format = *api;
    }
    if (!layout_surface(request, layout_) || !device_.allocate(layout_.total_size, &memory_)) [[unlikely]] return false;
    if (stencil_) {
      SurfaceRequest plane = request;
      plane.format = ApiFormat::S8_UINT;
      if (!layout_surface(plane, stencil_layout_) || !device_.allocate(stencil_layout_.total_size, &stencil_memory_)) [[unlikely]] return false;
    }
    return true;
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return desc_.mip_levels; }

  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const LevelLayout& l = layout_.levels[level];
    if (pixels.size() != uint64_t{l.width} * l.height) [[unlikely]] return false;
    const bool swap = api_ == ApiFormat::R8G8B8A8_UNORM;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < l.height; ++y) {
      const uint64_t row = uint64_t{l.offset} + uint64_t{y} * l.pitch;
      for (uint32_t x = 0; x < l.width; ++x) {
        const uint32_t v = pixels[uint64_t{y} * l.width + x];
        write_le32(bytes, row + uint64_t{x} * 4, swap ? swap_red_blue(v) : v);
      }
    }
    memory_.clean();
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const LevelLayout& l = layout_.levels[level];
    if (out.size() < uint64_t{l.width} * l.height) [[unlikely]] return false;
    memory_.invalidate();
    const bool swap = api_ == ApiFormat::R8G8B8A8_UNORM;
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < l.height; ++y) {
      const uint64_t row = uint64_t{l.offset} + uint64_t{y} * l.pitch;
      for (uint32_t x = 0; x < l.width; ++x) {
        const uint32_t v = read_le32(bytes, row + uint64_t{x} * 4);
        out[uint64_t{y} * l.width + x] = swap ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  ApiFormat api_format() const { return api_; }
  uint32_t address() const { return memory_.gpu; }
  uint32_t stencil_address() const { return stencil_memory_.gpu; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }
  // A view of level 0 (restores) or of the levels [first, last] (sampling).
  TextureView view(uint32_t first_level = 0, uint32_t last_level = 0) const {
    TextureView v;
    v.layout = &layout_;
    v.address = memory_.gpu;
    v.type = TextureType::Tex2D;
    v.first_level = first_level;
    v.last_level = last_level;
    return v;
  }
  TextureView stencil_view() const {
    TextureView v;
    v.layout = &stencil_layout_;
    v.address = stencil_memory_.gpu;
    v.format = ApiFormat::X32_S8X24_UINT;
    v.type = TextureType::Tex2D;
    return v;
  }

 private:
  AdrenoA4xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, stencil_ = false;
  ApiFormat api_ = ApiFormat::B8G8R8A8_UNORM;
  SurfaceLayout layout_;
  SurfaceLayout stencil_layout_;
  GpuBuffer memory_;
  GpuBuffer stencil_memory_;
};

class AdrenoA4xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA4xxGdShaderModule(AdrenoA4xxGraphicsDevice& device, allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : device_(device), stage_(stage), shader_(allocator) {}
  ~AdrenoA4xxGdShaderModule() { device_.release(code_); }
  graphics::ShaderStage stage() const override { return stage_; }

  // Compiles the TGSI text for the stage and puts the code in GPU memory (the program state loads it from there).
  [[nodiscard]] gpu::ShaderError compile(allocators::IAllocator& allocator, const ChipInfo& chip, const char* tgsi) {
    gpu::ShaderSource source;
    const bool vertex = stage_ == graphics::ShaderStage::Vertex;
    source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = StringView(tgsi);
    ShaderCompileOptions options;
    options.color_targets = 1;
    const gpu::ShaderError error = compile_shader(allocator, chip, source, options, shader_);
    if (error != gpu::ShaderError::None) [[unlikely]] return error;
    const ConstByteView code = shader_.binary.code.view();
    if (code.size() == 0 || !device_.allocate(code.size(), &code_) || !code_.view().first(code.size()).copy_from(code)) [[unlikely]]
      return gpu::ShaderError::OutOfMemory;
    code_.clean();
    return gpu::ShaderError::None;
  }
  const char* message() const { return shader_.binary.message; }
  const AdrenoA4xxShader& shader() const { return shader_; }
  const gpu::ShaderMetadata& metadata() const { return shader_.binary.metadata; }
  uint32_t address() const { return code_.gpu; }

 private:
  AdrenoA4xxGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  AdrenoA4xxShader shader_;
  GpuBuffer code_;
};

// One vertex attribute as the pipeline fetches it.
struct GdAttribute {
  uint8_t slot = 0;
  uint8_t write_mask = 0;
  uint8_t regid = 0;
  ApiFormat format = ApiFormat::R32G32B32A32_FLOAT;
  uint32_t offset = 0;
  uint32_t bytes = 0;
};

class AdrenoA4xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA4xxGdPipeline(const AdrenoA4xxGdShaderModule& vs, const AdrenoA4xxGdShaderModule& fs) : vs_(vs), fs_(fs) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  const AdrenoA4xxGdShaderModule& vs_;
  const AdrenoA4xxGdShaderModule& fs_;
  GdAttribute attributes[graphics::kMaxVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t texture_count = 0;
  uint32_t fs_input_components = 0;
  bool vs_writes_point_size = false;
  uint8_t vertex_id_regid = kRegidNone, instance_id_regid = kRegidNone;
  BlendTarget blend;
  bool blend_constant = false;
  uint32_t blend_rgba[4] = {};
  DepthStencilAlpha depth_stencil;   // the depth part applies when the pass has a depth image, the stencil part when it has a stencil plane
  FragmentDepthUse fragment;
  Rasterizer raster;
};

// --- The device ----------------------------------------------------------------------------------------------------------------------------------

namespace {
uint32_t clamp_limit(uint32_t value, uint32_t largest) { return value == 0 || value > largest ? largest : value; }
}  // namespace

AdrenoA4xxGraphicsDevice::AdrenoA4xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA4xxGpu& gpu, const GdOptions& options)
    : allocator_(allocator), gpu_(gpu), mode_(options.mode), draw_ib_dwords_(clamp_limit(options.draw_ib_dwords, kGdDrawIbDwords)),
      main_ib_dwords_(clamp_limit(options.main_ib_dwords, kGdMainIbDwords)), programs_(allocator), main_(allocator), draws_(allocator),
      binning_(allocator), scratch_(allocator), scratch_binning_(allocator), tile_(allocator), positions_(allocator), scratch_positions_(allocator),
      bins_(allocator), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

AdrenoA4xxGraphicsDevice::~AdrenoA4xxGraphicsDevice() {
  // The resources go before the device's own memory; every job finished inside its submit().
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_device_memory();
}

bool AdrenoA4xxGraphicsDevice::allocate(uint64_t bytes, GpuBuffer* out) {
  if (bytes == 0 || bytes > UINT32_MAX) [[unlikely]] return false;
  return gpu_.create_buffer(bytes, out);
}

void AdrenoA4xxGraphicsDevice::release(GpuBuffer& buffer) {
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (buffer.valid()) gpu_.destroy_buffer(&buffer);
}

void AdrenoA4xxGraphicsDevice::release_device_memory() {
  release(vsc_);
  release(streams_);
  release(helper_);
  release(code_);
}

bool AdrenoA4xxGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!gpu_.started() || !gpu_.chip()) [[unlikely]] return false;
  chip_ = gpu_.chip();
  gmem_ = mode_ == GdMode::Gmem || (mode_ == GdMode::Auto && !chip_->uses_ocmem);
  if (!programs_.ready() && programs_.compile(*chip_) != gpu::ShaderError::None) [[unlikely]] return false;
  const bool reserved = main_.reserve(main_ib_dwords_) && draws_.reserve(draw_ib_dwords_) && scratch_.reserve(4096) && tile_.reserve(2048) &&
                        (!gmem_ || (binning_.reserve(draw_ib_dwords_) && scratch_binning_.reserve(4096)));
  if (!reserved) [[unlikely]] return false;
  const uint32_t code_bytes = programs_.code_bytes();
  if (!allocate(code_bytes, &code_) || !programs_.write_code(code_.view()) || !programs_.place(code_.gpu) || !allocate(kGdHelperBytes, &helper_) ||
      !allocate(kGdStreamBytes, &streams_) || (gmem_ && !allocate(kGdVscBytes, &vsc_))) [[unlikely]] {
    release_device_memory();
    return false;
  }
  code_.clean();
  // The resolve rectangle, and the clear quad (a strip of two triangles over the clip space, z 0, w 1).
  const uint32_t quad[16] = {kFloatMinusOne, kFloatMinusOne, 0, kFloatOneBits, kFloatOneBits, kFloatMinusOne, 0, kFloatOneBits,
                             kFloatMinusOne, kFloatOneBits,  0, kFloatOneBits, kFloatOneBits, kFloatOneBits,  0, kFloatOneBits};
  if (!store_words(helper_.view(), kGdRectOffset, ArrayView<const uint32_t>(kRectPositions, 8)) ||
      !store_words(helper_.view(), kGdQuadOffset, ArrayView<const uint32_t>(quad, 16))) [[unlikely]] {
    release_device_memory();
    return false;
  }
  helper_.clean();
  ready_ = true;
  return true;
}

graphics::DeviceInfo AdrenoA4xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 4xx";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState;
  d.blend_constant = true;
  d.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = 1;
  d.limits.vertex_buffers = kGdVertexBuffers;
  d.limits.shader_constant_bytes = kGdPushConstantBytes;
  d.limits.stencil = gmem_;   // (a depth buffer needs GMEM: see the header)
  return d;
}

uint32_t AdrenoA4xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA4xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint32_t AdrenoA4xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA4xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint32_t AdrenoA4xxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AdrenoA4xxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}

graphics::IBuffer* AdrenoA4xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA4xxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA4xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA4xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA4xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA4xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init(gmem_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA4xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA4xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA4xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  AdrenoA4xxGdShaderModule* module = modules_.emplace(*this, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(allocator_, *chip_, desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA4xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA4xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA4xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA4xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA4xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // What the device does not offer (other stages, targets, multisampling, stores, streams, the rasterizer and blend features of later feature
  // words) is refused rather than ignored.
  const bool other_stages = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool raster_features = desc.fill_mode != graphics::FillMode::Solid || desc.depth_bias.enabled() || desc.depth_bias_modes != 0 ||
                               !desc.depth_clip || desc.separate_back_stencil || desc.conservative || desc.forced_samples != 0 ||
                               desc.provoking_last || desc.separate_back_fill || desc.points.enable || desc.line_mode != graphics::LineMode::Aliased ||
                               desc.clip_distances != 0 || desc.cull_distances != 0;
  if (other_stages || stores || raster_features || desc.color_target_count != 1 || desc.multisample || desc.alpha_to_coverage ||
      desc.independent_blend || desc.logic_op_enable || desc.attribute_count > graphics::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits)
      [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& vmd = vs->metadata();
  const gpu::ShaderMetadata& fmd = fs->metadata();
  const uint32_t texture_mask = desc.texture_count >= 32 ? ~0u : (1u << desc.texture_count) - 1;
  if (vmd.samplers_used != 0 || (fmd.samplers_used & ~texture_mask) != 0 || fs->shader().extra_count != 0) [[unlikely]] return nullptr;
  const graphics::BlendState& b = desc.blend;
  if (b.custom && b.uses_dual_source()) [[unlikely]] return nullptr;
  // The varyings must link (every input the fragment shader reads has a place in the vertex shader's registers).
  VaryingLink link;
  if (!link_varyings(vs->shader(), fs->shader(), false, PointSprite{}, &link)) [[unlikely]] return nullptr;

  AdrenoA4xxGdPipeline* p = pipelines_.emplace(*vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> graphics::IPipeline* {
    (void)pipelines_.erase(p);
    return nullptr;
  };
  // The vertex fetches: IN[i] reads the attribute at location i, into the registers the compiler gave the input.
  p->strides[0] = desc.vertex_stride;
  for (uint32_t slot = 1; slot < kGdVertexBuffers; ++slot) p->strides[slot] = desc.slot_strides[slot];
  for (uint32_t i = 0; i < vmd.input_count; ++i) {
    const uint8_t mask = ir3::target_input_mask(vmd.target, i);
    if (mask == 0 || vmd.inputs[i].location == gpu::ShaderLink::kNoLocation) continue;   // unused, or a system value
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    // Instancing is not offered: a per-instance attribute is refused rather than read per vertex.
    if (!attribute || attribute->slot >= kGdVertexBuffers || attribute->per_instance) [[unlikely]] return refuse();
    const Optional<ApiFormat> format = vertex_api_format(attribute->format);
    if (!format || p->attribute_count >= graphics::kMaxVertexAttributes || p->strides[attribute->slot] > 1023) [[unlikely]] return refuse();
    GdAttribute& g = p->attributes[p->attribute_count++];
    g.slot = attribute->slot;
    g.write_mask = mask;
    g.regid = static_cast<uint8_t>(vmd.inputs[i].location);
    g.format = *format;
    g.offset = attribute->offset;
    g.bytes = graphics::vertex_format_bytes(attribute->format);
  }
  p->vertex_id_regid = static_cast<uint8_t>(vmd.target[ir3::kTargetVertexId]);
  p->instance_id_regid = static_cast<uint8_t>(vmd.target[ir3::kTargetInstanceId]);
  p->texture_count = desc.texture_count;
  p->fs_input_components = link.components;
  p->vs_writes_point_size = vmd.target[ir3::kTargetPointSize] < kRegidNone;

  Rasterizer& r = p->raster;
  r.cull_front = desc.cull_mode == graphics::CullMode::Front;
  r.cull_back = desc.cull_mode == graphics::CullMode::Back;
  r.front_cw = desc.front_face == graphics::FrontFace::Clockwise;   // judged as the window shows it (y down)
  r.zero_to_one_depth = true;                                       // clip-space z in [0, w]
  r.per_vertex_point_size = p->vs_writes_point_size;

  DepthStencilAlpha& ds = p->depth_stencil;
  ds.depth_test = desc.depth_test;
  ds.depth_write = desc.depth_test && desc.depth_write;   // (no test means no write, as Vulkan's depthWriteEnable only acts with the test)
  ds.depth_func = compare_of(desc.depth_compare);
  ds.stencil = desc.stencil.enable;
  StencilFace face;
  face.func = compare_of(desc.stencil.compare);
  face.fail = stencil_op_of(desc.stencil.fail_op);
  face.zfail = stencil_op_of(desc.stencil.depth_fail_op);
  face.zpass = stencil_op_of(desc.stencil.pass_op);
  face.reference = desc.stencil.reference;
  face.value_mask = desc.stencil.compare_mask;
  face.write_mask = desc.stencil.write_mask;
  ds.front = ds.back = face;
  p->fragment.kills = fmd.discards;
  p->fragment.writes_depth = fmd.writes_depth;

  if (b.custom) {
    p->blend = blend_target(b);
    p->blend_constant = b.uses_constant();
    for (uint32_t c = 0; c < 4; ++c) p->blend_rgba[c] = bits_of(b.constant[c]);
  } else if (desc.alpha_blend) {
    p->blend.blend = true;
    p->blend.rgb_src = p->blend.alpha_src = BlendFactor::SrcAlpha;
    p->blend.rgb_dst = p->blend.alpha_dst = BlendFactor::OneMinusSrcAlpha;
  }
  return p;
}
void AdrenoA4xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA4xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA4xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA4xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA4xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission ----------------------------------------------------------------------------------------------------------------------------------

namespace {
namespace dirty {
constexpr uint32_t kProgram = 1u << 0;     // the program registers and the code loads
constexpr uint32_t kState = 1u << 1;       // blending, depth/stencil, the viewport, the scissor, the rasterizer
constexpr uint32_t kConstants = 1u << 2;   // both stages' constants
constexpr uint32_t kTextures = 1u << 3;    // samplers, descriptors, counts
constexpr uint32_t kAll = 0xF;
}  // namespace dirty
}  // namespace

struct AdrenoA4xxGraphicsDevice::PassState {
  // Bound by the recording.
  const AdrenoA4xxGdPipeline* pipeline = nullptr;
  struct VertexBinding {
    AdrenoA4xxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  AdrenoA4xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  struct Texture {
    AdrenoA4xxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
    uint32_t first_level = 0, last_level = 0;
  } textures[kGdTextureUnits];
  // The pass.
  bool in_pass = false;
  AdrenoA4xxGdImage* color = nullptr;
  AdrenoA4xxGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  // The frame being built.
  BinLayout layout;
  bool binning = false;
  bool restore_color = false, restore_depth = false;
  bool cleared = false;     // the rendering buffer holds the pass's clear
  uint32_t draws = 0;       // draws in the rendering buffer
  uint32_t dirty = dirty::kAll;

  Optional<ApiFormat> depth_format() const { return depth ? Optional<ApiFormat>(depth->api_format()) : Optional<ApiFormat>(); }
};

bool AdrenoA4xxGraphicsDevice::plan_frame(PassState& s, const graphics::RenderPassBegin* clears) {
  draws_.clear();
  binning_.clear();
  positions_.clear();
  s.draws = 0;
  s.cleared = false;
  s.dirty = dirty::kAll;
  s.binning = false;
  // A target is restored unless the clear that starts the frame takes all of it: the depth with its stencil plane when the image has one.
  s.restore_color = s.color != nullptr && !(clears && clears->clear_color);
  s.restore_depth = s.depth != nullptr && !(clears && clears->clear_depth && (clears->clear_stencil || !s.depth->stencil()));
  if (!gmem_) return true;
  BinRequest request;
  request.area = Rect{0, 0, s.width, s.height};
  request.color_cpp[0] = s.color ? 4 : 0;
  request.depth_cpp = s.depth ? 4 : 0;
  request.stencil_cpp = s.depth && s.depth->stencil() ? 1 : 0;
  request.gmem_bytes = chip_->gmem_bytes;
  if (!layout_bins(request, s.layout, bins_)) [[unlikely]] return fail(GdFailure::BadPass);
  s.binning = s.layout.binning;
  return true;
}

bool AdrenoA4xxGraphicsDevice::emit_clear_packets(StreamWriter& w, PassState& s, const graphics::RenderPassBegin& pass, bool binning,
                                                  DrawPositions* positions) {
  const bool color = pass.clear_color && s.color;
  const bool depth = pass.clear_depth && s.depth;
  const bool stencil = pass.clear_stencil && s.depth && s.depth->stencil();
  // The solid program over the clip-space quad, its colour constant the clear colour.
  const AdrenoA4xxShader& vs = programs_.shader(AdrenoA4xxBlitPrograms::kSolidVs);
  const gpu::ShaderMetadata& vmd = vs.binary.metadata;
  VertexAttribute position;
  position.address = helper_.gpu + kGdQuadOffset;
  position.size = 64;
  position.stride = 16;
  position.format = ApiFormat::R32G32B32A32_FLOAT;
  position.write_mask = vmd.input_count != 0 ? ir3::target_input_mask(vmd.target, 0) : 0;
  position.regid = vmd.input_count != 0 ? static_cast<uint8_t>(vmd.inputs[0].location) : 0;
  if (position.write_mask == 0) [[unlikely]] return fail(GdFailure::StateRefused);
  VertexInputs inputs;
  inputs.attributes = ArrayView<const VertexAttribute>(&position, 1);
  inputs.dummy_address = helper_.gpu;
  emit_vertex_fetch(w, inputs);

  ProgramState program;
  program.vs.shader = &vs;
  program.vs.address = programs_.address(AdrenoA4xxBlitPrograms::kSolidVs);
  program.fs.shader = &programs_.shader(AdrenoA4xxBlitPrograms::kSolidFs);
  program.fs.address = programs_.address(AdrenoA4xxBlitPrograms::kSolidFs);
  program.binning_pass = binning;
  if (s.color) program.targets[0].format = s.color->api_format();
  program.depth_stencil_bound = s.depth != nullptr;
  emit_program(w, program);
  const graphics::Vec4 c = pass.clear_color_value;
  const uint32_t rgba[4] = {clamp_unit(bits_of(c.x)), clamp_unit(bits_of(c.y)), clamp_unit(bits_of(c.z)), clamp_unit(bits_of(c.w))};
  emit_constants(w, Stage::Fragment, 0, ArrayView<const uint32_t>(rgba, 4));

  BlendState blend;
  blend.targets[0].write_mask = color ? 0xf : 0;
  TargetFormats targets;
  if (s.color) targets.formats[0] = s.color->api_format();
  emit_blend(w, blend, targets);
  DepthStencilAlpha ds;
  ds.depth_test = depth;
  ds.depth_write = depth;
  ds.depth_func = CompareFunc::Always;
  ds.stencil = stencil;
  StencilFace face;
  face.func = CompareFunc::Always;
  face.zpass = face.zfail = StencilOp::Replace;
  face.reference = pass.clear_stencil_value;
  ds.front = ds.back = face;
  emit_depth_stencil_alpha(w, ds, FragmentDepthUse{}, false);
  // The viewport over the pass, z the clear depth (scale 0).
  Viewport v;
  v.x_scale = v.x_offset = f_mul(f_of_uint(s.width), kFloatHalf);
  v.y_scale = v.y_offset = f_mul(f_of_uint(s.height), kFloatHalf);
  v.z_scale = 0;
  v.z_offset = clamp_unit(bits_of(pass.clear_depth_value));
  emit_viewport(w, v, s.depth_format());
  emit_scissor(w, Rect{0, 0, s.width, s.height});
  Rasterizer raster;
  raster.zero_to_one_depth = true;
  emit_rasterizer(w, raster, 0, false, false);
  Draw draw;
  draw.primitive = Primitive::TriangleStrip;
  draw.count = 4;
  emit_draw(w, draw, positions);
  if (!w.ok()) [[unlikely]] return fail(writer_failure(w));
  return true;
}

bool AdrenoA4xxGraphicsDevice::emit_draw_packets(StreamWriter& w, PassState& s, const RecordedCommand& c, bool binning, DrawPositions* positions) {
  const AdrenoA4xxGdPipeline& p = *s.pipeline;
  const bool indexed = c.type == RecordedCommandType::DrawIndexed;

  if (s.dirty & dirty::kProgram) {
    ProgramState program;
    program.vs.shader = &p.vs_.shader();
    program.vs.address = p.vs_.address();
    program.fs.shader = &p.fs_.shader();
    program.fs.address = p.fs_.address();
    program.binning_pass = binning;
    if (s.color) program.targets[0].format = s.color->api_format();
    program.depth_stencil_bound = s.depth != nullptr;
    emit_program(w, program);
  }

  if (s.dirty & dirty::kConstants) {
    // Each stage's constants: CONST[i] is c[i]; the constlen vec4 the code reads, from the push constants (0 past what was pushed).
    for (const AdrenoA4xxGdShaderModule* module : {&p.vs_, &p.fs_}) {
      const uint32_t vec4 = module->shader().constlen;
      if (vec4 == 0) continue;
      if (vec4 > kMaxConstantVec4) [[unlikely]] return fail(GdFailure::StateRefused);
      uint32_t values[kMaxConstantVec4 * 4];
      for (uint32_t i = 0; i < vec4 * 4; ++i) {
        const uint64_t at = uint64_t{i} * 4;
        values[i] = at + 4 <= s.constants.size() ? read_le32(s.constants, at) : 0;
      }
      emit_constants(w, module == &p.vs_ ? Stage::Vertex : Stage::Fragment, 0, ArrayView<const uint32_t>(values, vec4 * 4));
    }
  }

  if ((s.dirty & dirty::kTextures) && p.texture_count != 0) {
    uint32_t samplers[kGdTextureUnits * 2];
    uint32_t descriptors[kGdTextureUnits * 8];
    for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
      const PassState::Texture& t = s.textures[unit];
      if (!t.image) [[unlikely]] return fail(GdFailure::TextureRefused);
      const graphics::SamplerDesc& g = t.sampler;
      // Anisotropy, custom borders, reductions and unnormalised coordinates belong to features this device does not offer.
      if (g.max_anisotropy > 1 || g.custom_border || g.reduction != graphics::SamplerReduction::Weighted || g.unnormalized) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      const Optional<Wrap> wrap_u = wrap_of(g.address_u), wrap_v = wrap_of(g.address_v);
      if (!wrap_u || !wrap_v) [[unlikely]] return fail(GdFailure::TextureRefused);
      SamplerDesc d;
      d.min = g.filter == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
      d.mag = graphics::magnification_filter(g) == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
      d.mip = g.mip_filter == graphics::MipFilter::None ? MipFilter::None
              : g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : MipFilter::Nearest;
      d.wrap_s = *wrap_u;
      d.wrap_t = *wrap_v;
      d.wrap_r = Wrap::Repeat;
      d.lod_bias = bits_of(g.lod_bias);
      d.min_lod = bits_of(g.min_lod);
      d.max_lod = bits_of(g.max_lod);
      uint32_t sampler[2];
      uint32_t descriptor[8];
      if (!sampler_descriptor(d, sampler) || !texture_descriptor(t.image->view(t.first_level, t.last_level), descriptor)) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      samplers[unit * 2] = sampler[0];
      samplers[unit * 2 + 1] = sampler[1];
      for (uint32_t k = 0; k < 8; ++k) descriptors[unit * 8 + k] = descriptor[k];
    }
    emit_samplers(w, Stage::Fragment, ArrayView<const uint32_t>(samplers, p.texture_count * 2), true);
    emit_textures(w, Stage::Fragment, ArrayView<const uint32_t>(descriptors, p.texture_count * 8));
    TextureCounts counts;
    counts.fs = static_cast<uint8_t>(p.texture_count);
    emit_texture_counts(w, counts);
  }

  if (s.dirty & dirty::kState) {
    BlendState blend;
    blend.targets[0] = p.blend;
    TargetFormats targets;
    if (s.color) targets.formats[0] = s.color->api_format();
    emit_blend(w, blend, targets);
    if (p.blend_constant) emit_blend_color(w, p.blend_rgba);
    DepthStencilAlpha ds = p.depth_stencil;
    if (!s.depth) ds.depth_test = ds.depth_write = false;
    ds.stencil = ds.stencil && s.depth && s.depth->stencil();   // (without a stencil plane the test passes: no stencil test)
    emit_depth_stencil_alpha(w, ds, p.fragment, false);
    // The viewport (the whole pass when none was set): scale (w/2, h/2, max - min), offset (x + w/2, y + h/2, min).
    uint32_t vx = kFloatZero, vy = kFloatZero, vw = f_of_uint(s.width), vh = f_of_uint(s.height), zmin = kFloatZero, zmax = kFloatOneBits;
    if (!(bits_of(s.viewport.width) == 0 && bits_of(s.viewport.height) == 0)) {
      vx = bits_of(s.viewport.x), vy = bits_of(s.viewport.y), vw = bits_of(s.viewport.width), vh = bits_of(s.viewport.height);
      zmin = bits_of(s.viewport.min_depth), zmax = bits_of(s.viewport.max_depth);
    }
    Viewport v;
    v.x_scale = f_mul(vw, kFloatHalf);
    v.y_scale = f_mul(vh, kFloatHalf);
    v.z_scale = f_sub(zmax, zmin);
    v.x_offset = f_add(vx, v.x_scale);
    v.y_offset = f_add(vy, v.y_scale);
    v.z_offset = zmin;
    order(clamp_unit(zmin), clamp_unit(zmax), &v.depth_min, &v.depth_max);
    emit_viewport(w, v, s.depth_format());
    emit_scissor(w, pass_scissor(s.has_scissor, s.scissor, s.width, s.height));
    emit_rasterizer(w, p.raster, p.fs_input_components, p.vs_writes_point_size, false);
  }

  // The vertex fetch (every draw: the bindings may have changed).
  VertexAttribute attributes[graphics::kMaxVertexAttributes];
  for (uint32_t i = 0; i < p.attribute_count; ++i) {
    const GdAttribute& g = p.attributes[i];
    const PassState::VertexBinding& binding = s.vertex[g.slot];
    if (!binding.buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t start = binding.offset + g.offset;
    const uint64_t size = binding.buffer->size();
    if (start >= size || g.bytes > size - start) [[unlikely]] return fail(GdFailure::BadDraw);
    VertexAttribute& a = attributes[i];
    a.address = static_cast<uint32_t>(binding.buffer->address() + start);
    a.size = static_cast<uint32_t>(size - start);
    a.stride = p.strides[g.slot];
    a.format = g.format;
    a.write_mask = g.write_mask;
    a.regid = g.regid;
  }
  VertexInputs inputs;
  inputs.attributes = ArrayView<const VertexAttribute>(attributes, p.attribute_count);
  inputs.vertex_id_regid = p.vertex_id_regid;
  inputs.instance_id_regid = p.instance_id_regid;
  inputs.dummy_address = helper_.gpu;
  emit_vertex_fetch(w, inputs);

  Draw draw;
  switch (s.topology) {
    case PrimitiveTopology::TriangleList: draw.primitive = Primitive::Triangles; break;
    case PrimitiveTopology::LineList: draw.primitive = Primitive::Lines; break;
    case PrimitiveTopology::PointList: draw.primitive = Primitive::Points; break;   // (as Mesa's A4xx table: POINTLIST)
    default: return fail(GdFailure::Unsupported);
  }
  draw.count = c.count;
  if (indexed) {
    draw.index_size = s.index_type == graphics::IndexType::Uint16 ? IndexSize::U16 : IndexSize::U32;
    draw.index_address = static_cast<uint32_t>(s.index_buffer->address() + s.index_offset);
    draw.index_buffer_bytes = static_cast<uint32_t>(s.index_buffer->size() - s.index_offset);
    draw.first_index = c.first;
    draw.first_vertex = static_cast<uint32_t>(c.vertex_offset);   // the index bias, two's complement
  } else {
    draw.first_vertex = c.first;
  }
  emit_draw(w, draw, positions);
  if (!w.ok()) [[unlikely]] return fail(writer_failure(w));
  return true;
}

template <typename Build>
bool AdrenoA4xxGraphicsDevice::append_to_frame(PassState& s, Build&& build, bool is_clear) {
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    scratch_.clear();
    scratch_binning_.clear();
    scratch_positions_.clear();
    {
      StreamWriter w(Generation::A4xx, scratch_);
      if (!build(w, false, &scratch_positions_)) [[unlikely]] return false;
    }
    if (s.binning) {
      StreamWriter w(Generation::A4xx, scratch_binning_);
      if (!build(w, true, nullptr)) [[unlikely]] return false;
    }
    const bool fits = scratch_.count() <= draw_ib_dwords_ - draws_.count() && scratch_binning_.count() <= draw_ib_dwords_ - binning_.count();
    if (fits) {
      const uint32_t base = static_cast<uint32_t>(draws_.count());
      if (!draws_.append(ArrayView<const uint32_t>(scratch_.view())) || !binning_.append(ArrayView<const uint32_t>(scratch_binning_.view())))
          [[unlikely]]
        return fail(GdFailure::OutOfMemory);
      for (uint32_t at : scratch_positions_.view())
        if (!positions_.push_back(base + at)) [[unlikely]] return fail(GdFailure::OutOfMemory);
      if (is_clear) {
        s.cleared = true;
        s.dirty = dirty::kAll;   // the clear loads the solid program and state of its own
      } else {
        ++s.draws;
        s.dirty = 0;
      }
      return true;
    }
    // The rendering buffer is full: run the frame so far and go on in a new one (which restores the targets and emits every state again).
    if (s.draws == 0 && !s.cleared) [[unlikely]] break;
    if (!run_frame(s, true)) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);   // it does not fit an empty rendering buffer
}

bool AdrenoA4xxGraphicsDevice::emit_clear(PassState& s, const graphics::RenderPassBegin& pass) {
  const bool any = (pass.clear_color && s.color) || (s.depth && (pass.clear_depth || (pass.clear_stencil && s.depth->stencil())));
  if (!any) return true;
  return append_to_frame(
      s, [&](StreamWriter& w, bool binning, DrawPositions* positions) { return emit_clear_packets(w, s, pass, binning, positions); }, true);
}

bool AdrenoA4xxGraphicsDevice::draw(PassState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA4xxGdPipeline& p = *s.pipeline;
  const bool indexed = c.type == RecordedCommandType::DrawIndexed;
  if (indexed && !s.index_buffer) [[unlikely]] return fail(GdFailure::BadDraw);
  // Instancing is not offered: more than one instance, or a first instance other than 0, is refused rather than drawn once. Nothing is drawn for
  // no vertices or no instance.
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (c.count == 0 || c.instance_count == 0) return true;
  if (indexed) {
    // The indices read lie in the index buffer (the vertices they name are the caller's to check: no robust access is offered).
    const uint64_t size = s.index_type == graphics::IndexType::Uint16 ? 2 : 4;
    const uint64_t end = s.index_offset + (uint64_t{c.first} + c.count) * size;
    if (s.index_offset % size != 0 || end > s.index_buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
  } else {
    // The vertices read lie in their vertex buffers.
    const uint64_t last = uint64_t{c.first} + c.count - 1;
    for (uint32_t i = 0; i < p.attribute_count; ++i) {
      const GdAttribute& g = p.attributes[i];
      const PassState::VertexBinding& binding = s.vertex[g.slot];
      if (!binding.buffer) [[unlikely]] return fail(GdFailure::BadDraw);
      const uint64_t bytes = binding.buffer->size();
      const uint64_t end = binding.offset + g.offset + g.bytes;
      const uint64_t stride = p.strides[g.slot];
      if (binding.offset > bytes || end > bytes || (stride != 0 && last > (bytes - end) / stride)) [[unlikely]] return fail(GdFailure::BadDraw);
    }
  }
  const Rect visible = pass_scissor(s.has_scissor, s.scissor, s.width, s.height);
  if (visible.width == 0 || visible.height == 0) return true;   // a scissor outside the pass draws nothing
  return append_to_frame(
      s, [&](StreamWriter& w, bool binning, DrawPositions* positions) { return emit_draw_packets(w, s, c, binning, positions); }, false);
}

bool AdrenoA4xxGraphicsDevice::run_job(uint32_t main_dwords) {
  if (main_dwords == 0 || !store_words(streams_.view(), kGdMainOffset, ArrayView<const uint32_t>(main_.view().first(main_dwords)))) [[unlikely]]
    return fail(GdFailure::StateRefused);
  streams_.clean();
  GpuSubmit submit;
  submit.buffers[0] = {streams_.gpu + kGdMainOffset, main_dwords, CommandBufferType::Buffer};
  submit.count = 1;
  uint64_t fence = 0;
  if (gpu_.submit(submit, &fence) != GpuSubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (gpu_.wait(fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool AdrenoA4xxGraphicsDevice::run_tiled(PassState& s) {
  const BinLayout& layout = s.layout;
  const uint32_t fbw = s.width, fbh = s.height;
  if (s.binning && !patch_draw_visibility(draws_.view(), positions_.view(), Visibility::Use)) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!store_words(streams_.view(), kGdDrawOffset, ArrayView<const uint32_t>(draws_.view())) ||
      (s.binning && !store_words(streams_.view(), kGdBinningOffset, ArrayView<const uint32_t>(binning_.view())))) [[unlikely]]
    return fail(GdFailure::StateRefused);
  TileSetup setup;
  setup.framebuffer_width = fbw;
  setup.framebuffer_height = fbh;
  setup.size_address = vsc_.gpu;
  for (uint32_t pipe = 0; pipe < kVscPipes; ++pipe) setup.pipe_data[pipe] = vsc_.gpu + kVscSizeBufferBytes + pipe * kVscPipeDataBytes;
  if (s.binning) {
    setup.binning_ib = streams_.gpu + kGdBinningOffset;
    setup.binning_ib_dwords = static_cast<uint32_t>(binning_.count());
  }
  // The targets as the bins see them.
  RenderTarget color_target;
  MrtState mrt;
  mrt.gmem = true;
  mrt.bin_width = layout.bin_width;
  if (s.color) {
    color_target.format = s.color->api_format();
    color_target.gmem_base = layout.color_base[0];
    mrt.targets = ArrayView<const RenderTarget>(&color_target, 1);
  }
  BlitBuffers blit;
  blit.positions = helper_.gpu + kGdRectOffset;
  blit.coordinates = helper_.gpu + kGdCoordinatesOffset;
  const TextureView color_source = s.color ? s.color->view() : TextureView{};
  const TextureView depth_source = s.depth ? s.depth->view() : TextureView{};
  const TextureView stencil_source = s.depth && s.depth->stencil() ? s.depth->stencil_view() : TextureView{};
  const Optional<ApiFormat> depth_format = s.depth_format();

  auto start_job = [&]() -> bool {
    main_.clear();
    StreamWriter w(Generation::A4xx, main_);
    emit_batch_start(w);
    emit_tile_setup(w, layout, setup);
    return w.ok();
  };
  auto emit_bin = [&](StreamWriter& w, const Bin& bin) {
    emit_tile_prep(w, layout, depth_format);
    if (s.restore_color || s.restore_depth) {
      emit_restore_coordinates(w, blit.coordinates, bin, fbw, fbh);
      emit_restore_state(w, layout, bin, s.color ? 1 : 0);
      if (s.restore_color) emit_restore_color(w, programs_, mrt, ArrayView<const TextureView>(&color_source, 1), blit);
      if (s.restore_depth) {
        emit_restore_depth(w, programs_, layout, *depth_format, depth_source, s.depth->stencil() ? &stencil_source : nullptr, blit);
      }
      emit_restore_end(w, layout);
    }
    emit_render_prep(w, layout, bin, setup, mrt);
    w.indirect_buffer(streams_.gpu + kGdDrawOffset, static_cast<uint32_t>(draws_.count()));
    // The resolve: depth first, then the stencil plane, then the colour buffer.
    emit_resolve_state(w, fbw, fbh);
    emit_resolve_program(w, programs_, blit.positions);
    if (s.depth) {
      ResolveTarget t;
      t.format = ApiFormat::Z32_FLOAT;
      t.gmem_base = layout.depth_base;
      t.address = s.depth->address() + s.depth->layout().levels[0].offset;
      t.pitch = s.depth->layout().levels[0].pitch;
      emit_resolve_target(w, t);
      if (s.depth->stencil()) {
        ResolveTarget st;
        st.stencil_plane = true;
        st.gmem_base = layout.stencil_base;
        st.address = s.depth->stencil_address() + s.depth->stencil_layout().levels[0].offset;
        st.pitch = s.depth->stencil_layout().levels[0].pitch;
        emit_resolve_target(w, st);
      }
    }
    if (s.color) {
      ResolveTarget t;
      t.format = s.color->api_format();
      t.gmem_base = layout.color_base[0];
      t.address = s.color->address() + s.color->layout().levels[0].offset;
      t.pitch = s.color->layout().levels[0].pitch;
      emit_resolve_target(w, t);
    }
    emit_resolve_end(w);
  };

  if (!start_job()) [[unlikely]] return fail(GdFailure::StateRefused);
  uint32_t in_job = 0;
  for (const Bin& bin : bins_.view()) {
    for (uint32_t attempt = 0; attempt < 2; ++attempt) {
      tile_.clear();
      StreamWriter w(Generation::A4xx, tile_);
      emit_bin(w, bin);
      if (!w.ok()) [[unlikely]] return fail(writer_failure(w));
      if (tile_.count() <= main_ib_dwords_ - main_.count()) break;
      // The main buffer is full: run it, and put the bin first in the next job.
      if (attempt == 1 || in_job == 0) [[unlikely]] return fail(GdFailure::StateRefused);
      if (!run_job(static_cast<uint32_t>(main_.count()))) [[unlikely]] return false;
      if (!start_job()) [[unlikely]] return fail(GdFailure::StateRefused);
      in_job = 0;
    }
    if (!main_.append(ArrayView<const uint32_t>(tile_.view()))) [[unlikely]] return fail(GdFailure::OutOfMemory);
    ++in_job;
  }
  last_bins_ = static_cast<uint32_t>(bins_.count());
  last_binning_ = s.binning;
  return run_job(static_cast<uint32_t>(main_.count()));
}

bool AdrenoA4xxGraphicsDevice::run_frame(PassState& s, bool more) {
  if (s.draws != 0 || s.cleared) {
    if (gmem_) {
      if (!run_tiled(s)) [[unlikely]] return false;
    } else {
      // System memory: the draw initiators keep IGNORE_VISIBILITY (as written).
      if (!store_words(streams_.view(), kGdDrawOffset, ArrayView<const uint32_t>(draws_.view()))) [[unlikely]] return fail(GdFailure::StateRefused);
      RenderTarget target;
      target.format = s.color->api_format();
      target.address = s.color->address() + s.color->layout().levels[0].offset;
      target.pitch = s.color->layout().levels[0].pitch;
      MrtState mrt;
      mrt.targets = ArrayView<const RenderTarget>(&target, 1);
      main_.clear();
      StreamWriter w(Generation::A4xx, main_);
      emit_batch_start(w);
      emit_sysmem_setup(w, s.width, s.height, mrt);
      w.indirect_buffer(streams_.gpu + kGdDrawOffset, static_cast<uint32_t>(draws_.count()));
      if (!w.ok() || main_.count() > main_ib_dwords_) [[unlikely]] return fail(writer_failure(w));
      if (!run_job(static_cast<uint32_t>(main_.count()))) [[unlikely]] return false;
    }
    ++frames_;
  }
  if (!more) return true;
  return plan_frame(s, nullptr);
}

bool AdrenoA4xxGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  AdrenoA4xxGdImage* color = owned(images_, pass.color);
  AdrenoA4xxGdImage* depth = owned(images_, pass.depth);
  if ((pass.color && (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment))) || (pass.depth && (!depth || !depth->depth())) ||
      (!color && !depth) || pass.extra_colors[0] != nullptr) [[unlikely]]
    return fail(GdFailure::BadPass);
  // A depth-only pass has nothing to draw into in system memory (no depth images are made there).
  if (!gmem_ && !color) [[unlikely]] return fail(GdFailure::BadPass);
  // Layers and levels other than the first belong to features this device does not offer.
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n)
    if (pass.first_layer[n] != 0 || pass.layer_count[n] != 1 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  const graphics::Extent2D size = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != size.width || depth->extent().height != size.height)) [[unlikely]] return fail(GdFailure::BadPass);
  // A texture bound in the pass must not be one of its targets.
  for (const PassState::Texture& t : s.textures)
    if (t.image && (t.image == color || t.image == depth)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.width = size.width;
  s.height = size.height;
  if (!plan_frame(s, &pass)) [[unlikely]] return false;
  return emit_clear(s, pass);
}

bool AdrenoA4xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA4xxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  PassState s;
  const ConstByteView constants = recorder->constants();
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass:
        if (!begin_pass(s, c.pass)) [[unlikely]] return false;
        break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!run_frame(s, false)) [[unlikely]] return false;
        s.in_pass = false;
        s.color = s.depth = nullptr;
        break;
      case RecordedCommandType::BindPipeline: {
        const AdrenoA4xxGdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        s.dirty = dirty::kAll;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        AdrenoA4xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit].buffer = b;
        s.vertex[c.unit].offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        AdrenoA4xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.buffer && !b) [[unlikely]] return fail(GdFailure::BadDraw);
        s.index_buffer = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants:
        if (!constants.try_subview(c.constants_offset, c.constants_size, &s.constants)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.dirty |= dirty::kConstants;
        break;
      case RecordedCommandType::BindTexture: {
        AdrenoA4xxGdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || image->depth() || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        uint32_t first = 0, last = image->mip_levels() - 1;
        if (c.has_view) {
          // A 2D view of some of the levels (layers and other kinds belong to features this device does not offer).
          graphics::TextureView view = c.texture_view;
          if (view.level_count == 0) view.level_count = image->mip_levels() - (view.base_level < image->mip_levels() ? view.base_level : 0);
          if (view.layer_count == 0) view.layer_count = 1;
          if (view.kind != graphics::TextureKind::Texture2D || !graphics::texture_view_fits(graphics::TextureKind::Texture2D, 1, image->mip_levels(), view))
              [[unlikely]]
            return fail(GdFailure::TextureRefused);
          first = view.base_level;
          last = view.base_level + view.level_count - 1;
        }
        if (s.in_pass && (image == s.color || image == s.depth)) [[unlikely]] return fail(GdFailure::BadPass);
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        s.textures[c.unit].first_level = first;
        s.textures[c.unit].last_level = last;
        s.dirty |= dirty::kTextures;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.dirty |= dirty::kState;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        s.dirty |= dirty::kState;
        break;
      case RecordedCommandType::SetTopology:
        s.topology = c.topology;
        break;
      case RecordedCommandType::Draw:
      case RecordedCommandType::DrawIndexed:
        if (!draw(s, c)) [[unlikely]] return false;
        break;
      default:
        // Queries, compute, resolves, copies and the other optional commands: none of their feature bits is offered.
        return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a pass that never ended was never run
  return true;
}

bool AdrenoA4xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA4xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a4xx

#endif  // ADRENO_A4XX_GRAPHICS_DEVICE
