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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGraphicsDevice.hpp"

#if defined(ADRENO_A7XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxStreams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "Utility/String.hpp"

namespace hardware::adreno_a7xx {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
namespace sf = emulation::softfloat;
namespace ir3 = adreno_ir3;

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "not recorded";
    case GdFailure::BadPass: return "bad render pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::StateRefused: return "state refused";
    case GdFailure::TextureRefused: return "texture refused";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Unsupported: return "unsupported command";
  }
  return "?";
}

// --- The queue of a running device ------------------------------------------------------------------------------------------------------

adreno_gmu::IAdrenoGmuGpuMemory& AdrenoA7xxDeviceQueue::memory() { return device_.gpu_memory(); }

bool AdrenoA7xxDeviceQueue::run(uint64_t address, uint32_t dwords) {
  const adreno_cs::SubmitCmd cmd{address, dwords, adreno_cs::CmdType::Buffer};
  DeviceSubmit request;
  request.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
  request.ttbr0 = device_.gpu_memory().kernel_ttbr();
  uint64_t fence = 0;
  if (device_.submit(request, &fence) != SubmitStatus::Ok) [[unlikely]] return false;
  return device_.wait(0, fence, timeout_us_) == driver::FenceStatus::Done;
}

// --- Helpers ----------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kOne = 0x3f800000u, kHalf = 0x3f000000u, k255 = 0x437f0000u;

uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }

uint32_t f32_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f32_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f32_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
// The float clamped to [lo, hi] (a NaN becomes lo) and rounded to the nearest integer.
int64_t f32_round_clamped(uint32_t value, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
// Floor of a float, clamped.
int64_t f32_floor_clamped(uint32_t value, int64_t lo, int64_t hi) {
  sf::Env env;
  env.mode = sf::Rounding::Down;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
int64_t f32_ceil_clamped(uint32_t value, int64_t lo, int64_t hi) {
  sf::Env env;
  env.mode = sf::Rounding::Up;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
// A colour channel as UNORM8: clamp to [0, 1], times 255, rounded.
uint32_t unorm8(float value) { return static_cast<uint32_t>(f32_round_clamped(f32_mul(bits(value), k255), 0, 255)); }
// A float as ufixed radix 8 in [0, max] (the sampler's LOD fields).
uint32_t lod_fixed(float value, uint32_t max) { return static_cast<uint32_t>(f32_round_clamped(f32_mul(bits(value), 0x43800000u), 0, max)); }
int32_t lod_bias_fixed(float value) { return static_cast<int32_t>(f32_round_clamped(f32_mul(bits(value), 0x43800000u), -4096, 4095)); }

uint32_t load32(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}
void store32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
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

constexpr uint8_t kCompare[8] = {hw::kFuncNever, hw::kFuncLess,     hw::kFuncEqual, hw::kFuncLequal,
                                 hw::kFuncGreater, hw::kFuncNotequal, hw::kFuncGequal, hw::kFuncAlways};
uint8_t compare_of(graphics::CompareOp op) { return kCompare[static_cast<uint32_t>(op) & 7]; }
constexpr uint8_t kStencilOps[8] = {hw::kStencilKeep,      hw::kStencilZero,   hw::kStencilReplace,  hw::kStencilIncrClamp,
                                    hw::kStencilDecrClamp, hw::kStencilInvert, hw::kStencilIncrWrap, hw::kStencilDecrWrap};
uint8_t stencil_op_of(graphics::StencilOp op) { return kStencilOps[static_cast<uint32_t>(op) & 7]; }
// BlendFactor (Zero .. InvConstantAlpha; the Src1 ones are refused before) as adreno_rb_blend_factor.
constexpr uint8_t kFactors[graphics::kBlendFactorCount] = {
    hw::kFactorZero,          hw::kFactorOne,          hw::kFactorSrcColor,      hw::kFactorOneMinusSrcColor,     hw::kFactorSrcAlpha,
    hw::kFactorOneMinusSrcAlpha, hw::kFactorDstColor,  hw::kFactorOneMinusDstColor, hw::kFactorDstAlpha,          hw::kFactorOneMinusDstAlpha,
    hw::kFactorSrcAlphaSaturate, hw::kFactorConstantColor, hw::kFactorOneMinusConstantColor, hw::kFactorConstantAlpha,
    hw::kFactorOneMinusConstantAlpha, hw::kFactorSrc1Color, hw::kFactorOneMinusSrc1Color, hw::kFactorSrc1Alpha, hw::kFactorOneMinusSrc1Alpha};
uint8_t factor_of(graphics::BlendFactor f) { return kFactors[static_cast<uint32_t>(f) < graphics::kBlendFactorCount ? static_cast<uint32_t>(f) : 0]; }
constexpr uint8_t kBlendOps[5] = {hw::kBlendDstPlusSrc, hw::kBlendSrcMinusDst, hw::kBlendDstMinusSrc, hw::kBlendMinDstSrc, hw::kBlendMaxDstSrc};
uint8_t blend_op_of(graphics::BlendOp op) { return kBlendOps[static_cast<uint32_t>(op) < 5 ? static_cast<uint32_t>(op) : 0]; }

BlendTarget blend_target_of(const graphics::BlendState& b) {
  BlendTarget t;
  t.write_mask = b.write_mask & 0xf;
  if (!b.enable) return t;
  t.enable = true;
  t.src_rgb = factor_of(b.src_color);
  t.dst_rgb = factor_of(b.dst_color);
  t.src_alpha = factor_of(b.src_alpha);
  t.dst_alpha = factor_of(b.dst_alpha);
  t.op_rgb = blend_op_of(b.color_op);
  t.op_alpha = blend_op_of(b.alpha_op);
  // Min and Max ignore the factors (the hardware's too, but keep them ONE so nothing depends on it).
  if (b.color_op == graphics::BlendOp::Min || b.color_op == graphics::BlendOp::Max) t.src_rgb = t.dst_rgb = hw::kFactorOne;
  if (b.alpha_op == graphics::BlendOp::Min || b.alpha_op == graphics::BlendOp::Max) t.src_alpha = t.dst_alpha = hw::kFactorOne;
  return t;
}

// The FMT6 vertex format of Float1 .. Float4 (kFeatureVertexFormats, the others, is not offered).
constexpr const char* kFloatFormats[4] = {"R32_FLOAT", "R32G32_FLOAT", "R32G32B32_FLOAT", "R32G32B32A32_FLOAT"};

}  // namespace

// --- Resources --------------------------------------------------------------------------------------------------------------------------

class AdrenoA7xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA7xxGdBuffer(AdrenoA7xxGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AdrenoA7xxGdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.host.first(size_); }
  void unmap() override {}   // the memory is write-combined: nothing to clean
  uint64_t address() const { return memory_.gpu_address; }

 private:
  AdrenoA7xxGraphicsDevice& device_;
  uint64_t size_;
  adreno_gmu::GpuBuffer memory_{};
};

class AdrenoA7xxGdImage final : public graphics::IImage {
 public:
  AdrenoA7xxGdImage(AdrenoA7xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA7xxGdImage() {
    device_.release(memory_);
    device_.release(stencil_memory_);
  }

  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxSurfaceLevels) [[unlikely]]
      return false;
    SurfaceInput in;
    in.width = w;
    in.height = h;
    in.bytes_per_pixel = 4;
    in.levels = desc_.mip_levels;
    in.tiled = true;
    if (desc_.format == Format::D32Float) {
      // Z32_FLOAT with the separate S8 plane: drawn into, never sampled, presented or read by the CPU.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      stencil_ = desc_.stencil;
      in.depth_stencil = true;
    } else {
      if (desc_.format == Format::B8G8R8A8Unorm) swap_ = kSwapWxyz;
      else if (desc_.format == Format::R8G8B8A8Unorm) swap_ = kSwapWzyx;
      else [[unlikely]] return false;
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
    }
    if (surface_layout(in, &layout_) != LayoutStatus::Ok || !device_.allocate(layout_.size, &memory_)) [[unlikely]] return false;
    if (stencil_) {
      in.bytes_per_pixel = 1;
      if (surface_layout(in, &stencil_layout_) != LayoutStatus::Ok || !device_.allocate(stencil_layout_.size, &stencil_memory_)) [[unlikely]]
        return false;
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
    const SurfaceLevel& l = layout_.level[level];
    if (pixels.size() != uint64_t{l.width} * l.height) [[unlikely]] return false;
    const bool swap = rgba_in_memory();
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        uint64_t offset = 0;
        if (!pixel_offset(layout_, device_.swizzle_, level, x, y, &offset)) [[unlikely]] return false;
        const uint32_t v = pixels[uint64_t{y} * l.width + x];
        store32(memory_.host, l.offset + offset, swap ? swap_red_blue(v) : v);
      }
    }
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const SurfaceLevel& l = layout_.level[level];
    if (out.size() < uint64_t{l.width} * l.height) [[unlikely]] return false;
    const bool swap = rgba_in_memory();
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        uint64_t offset = 0;
        if (!pixel_offset(layout_, device_.swizzle_, level, x, y, &offset)) [[unlikely]] return false;
        const uint32_t v = load32(memory_.host, l.offset + offset);
        out[uint64_t{y} * l.width + x] = swap ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  uint8_t swap() const { return swap_; }
  uint64_t address() const { return memory_.gpu_address; }
  uint64_t stencil_address() const { return stencil_memory_.gpu_address; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }

 private:
  // The order of the components in memory: a TILE6_3 surface is always WZYX (R first, section 9.4 with the swap rule of the descriptors), a
  // linear one (level 0 narrower than 16) the format's swap.
  bool rgba_in_memory() const { return surface_swap(layout_.tile_mode(), swap_) == kSwapWzyx; }

  AdrenoA7xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, stencil_ = false;
  uint8_t swap_ = kSwapWzyx;
  SurfaceLayout layout_;
  SurfaceLayout stencil_layout_;
  adreno_gmu::GpuBuffer memory_{};
  adreno_gmu::GpuBuffer stencil_memory_{};
};

// A compiled shader in GPU memory.
struct GdShader {
  explicit GdShader(allocators::IAllocator& allocator) : binary(allocator) {}
  gpu::ShaderBinary binary;
  adreno_gmu::GpuBuffer code{};
};

class AdrenoA7xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA7xxGdShaderModule(AdrenoA7xxGraphicsDevice& device, allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : device_(device), stage_(stage), text_(allocator), shader_(allocator) {}
  ~AdrenoA7xxGdShaderModule() { device_.release(shader_.code); }
  graphics::ShaderStage stage() const override { return stage_; }

  [[nodiscard]] gpu::ShaderError compile(const char* tgsi) {
    if (!text_.assign(StringView(tgsi))) [[unlikely]] return gpu::ShaderError::OutOfMemory;
    return device_compile(1, &shader_);
  }
  // Compiles the module's text for `color_targets` targets into `out` (the fragment stage of a pipeline with several targets compiles its own).
  [[nodiscard]] gpu::ShaderError device_compile(uint32_t color_targets, GdShader* out) const {
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = text_.view();
    gpu::ShaderOptions options;
    options.color_targets = color_targets;
    const gpu::ShaderError error = device_.backend_->compile(source, options, out->binary);
    if (error != gpu::ShaderError::None) [[unlikely]] return error;
    const ConstByteView code = out->binary.code.view();
    if (code.size() == 0 || !device_.allocate(code.size(), &out->code) || !out->code.host.first(code.size()).copy_from(code)) [[unlikely]]
      return gpu::ShaderError::OutOfMemory;
    return gpu::ShaderError::None;
  }
  const char* message() const { return shader_.binary.message; }
  const GdShader& shader() const { return shader_; }

 private:
  AdrenoA7xxGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  String text_;
  GdShader shader_;
};

class AdrenoA7xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA7xxGdPipeline(AdrenoA7xxGraphicsDevice& device, allocators::IAllocator& allocator, const AdrenoA7xxGdShaderModule& vs,
                       const AdrenoA7xxGdShaderModule& fs)
      : device_(device), vs_(vs), fs_module_(fs), own_fs_(allocator) {}
  ~AdrenoA7xxGdPipeline() { device_.release(own_fs_.code); }
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  const GdShader& vs() const { return vs_.shader(); }
  const GdShader& fs() const { return color_targets > 1 ? own_fs_ : fs_module_.shader(); }
  [[nodiscard]] bool compile_targets() { return fs_module_.device_compile(color_targets, &own_fs_) == gpu::ShaderError::None; }

  AttributeFetch attributes[graphics::kMaxVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t slots_used = 0;   // bit n: an attribute reads vertex buffer n
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  RasterInput raster;
  BlendInput blend;

 private:
  AdrenoA7xxGraphicsDevice& device_;
  const AdrenoA7xxGdShaderModule& vs_;
  const AdrenoA7xxGdShaderModule& fs_module_;
  GdShader own_fs_;
};

// --- The device -------------------------------------------------------------------------------------------------------------------------

AdrenoA7xxGraphicsDevice::AdrenoA7xxGraphicsDevice(allocators::IAllocator& allocator, const ChipConfig& chip, IAdrenoA7xxGdQueue& queue)
    : allocator_(allocator), chip_(chip), queue_(queue), main_(allocator), draws_(allocator), buffers_(allocator), images_(allocator),
      modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

AdrenoA7xxGraphicsDevice::~AdrenoA7xxGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release(border_);
}

bool AdrenoA7xxGraphicsDevice::allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out) {
  if (bytes == 0) [[unlikely]] return false;
  return queue_.memory().allocate_writable(bytes, false, out);
}

void AdrenoA7xxGraphicsDevice::release(adreno_gmu::GpuBuffer& buffer) {
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (buffer.gpu_address != 0) queue_.memory().release(buffer);
  buffer = adreno_gmu::GpuBuffer{};
}

bool AdrenoA7xxGraphicsDevice::initialize() {
  if (ready_) return true;
  const Optional<ir3::ChipInfo> isa = ir3::identify_chip(chip_.chip_id);
  UbwcValues ubwc;
  if (!has_bv_pipe(chip_) || !isa.has_value() || !gmem_usable_bytes(chip_, &gmem_usable_) || !ubwc_values(chip_, chip_.ubwc, &ubwc)) [[unlikely]]
    return false;
  isa_ = *isa;
  swizzle_.eight_channel = ubwc.macrotile != 0;
  swizzle_.highest_bank_bit = ubwc.highest_bank_bit;
  swizzle_.levels = ubwc.swizzle;
  backend_ = make_shader_backend(allocator_, chip_.chip_id);
  if (!backend_ || !main_.reserve(kGdMainIbDwords / 4) || !allocate(kGdBorderColorBytes, &border_)) [[unlikely]] {
    backend_ = UniquePointer<ir3::AdrenoIr3ShaderBackend>();
    return false;
  }
  border_.host.fill(0);
  ready_ = true;
  return true;
}

graphics::DeviceInfo AdrenoA7xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 7xx";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
               graphics::kFeatureIndependentBlend;
  d.blend_constant = true;
  d.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColorTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  d.limits.shader_constant_bytes = kGdPushConstantBytes;
  d.limits.stencil = true;
  return d;
}

uint64_t AdrenoA7xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA7xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AdrenoA7xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA7xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AdrenoA7xxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AdrenoA7xxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}
const SurfaceLayout* AdrenoA7xxGraphicsDevice::layout(const graphics::IImage* image) const {
  const AdrenoA7xxGdImage* i = owned(images_, image);
  return i ? &i->layout() : nullptr;
}

graphics::IBuffer* AdrenoA7xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA7xxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA7xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA7xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA7xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA7xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA7xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA7xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA7xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  // The sampler comparisons (sampler_constants) and the GL translator's conventions (tgsi_gl: rows bottom first, the last vertex provoking)
  // are not supplied by this device.
  if (desc.sampler_constants || desc.tgsi_gl || desc.rasterizer_ordered) [[unlikely]] {
    shader_message_ = "sampler constants and GL conventions are not supported";
    return nullptr;
  }
  AdrenoA7xxGdShaderModule* module = modules_.emplace(*this, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA7xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA7xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA7xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA7xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA7xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // What the device does not offer is refused rather than drawn wrongly.
  const bool other_stages = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool raster_features = desc.fill_mode != graphics::FillMode::Solid || desc.depth_bias.enabled() || desc.depth_bias_modes != 0 ||
                               desc.conservative || desc.forced_samples != 0 || desc.provoking_last || desc.separate_back_fill || desc.points.enable ||
                               desc.line_mode != graphics::LineMode::Aliased || desc.clip_distances != 0 || desc.cull_distances != 0;
  if (other_stages || stores || raster_features || desc.color_target_count == 0 || desc.color_target_count > kGdColorTargets || desc.multisample ||
      desc.alpha_to_coverage || desc.logic_op_enable || desc.attribute_count > graphics::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits)
      [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& fmd = fs->shader().binary.metadata;
  const uint32_t sampled = fmd.samplers_used == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(fmd.samplers_used));
  if (sampled > desc.texture_count) [[unlikely]] return nullptr;   // the shader samples a unit the pipeline does not declare
  // Blend states: dual-source factors are not offered.
  const graphics::BlendState* states[kGdColorTargets];
  for (uint32_t i = 0; i < kGdColorTargets; ++i) states[i] = i == 0 || !desc.independent_blend ? &desc.blend : &desc.target_blend[i - 1];
  for (uint32_t i = 0; i < desc.color_target_count; ++i)
    if (states[i]->uses_dual_source()) [[unlikely]] return nullptr;

  AdrenoA7xxGdPipeline* p = pipelines_.emplace(*this, allocator_, *vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  p->color_targets = desc.color_target_count;
  if (p->color_targets > 1 && !p->compile_targets()) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  // Attributes (Float1 .. Float4) and strides.
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    const uint32_t format = static_cast<uint32_t>(a.format);
    if (format > static_cast<uint32_t>(graphics::VertexFormat::Float4) || a.slot >= kGdVertexBuffers || a.location >= graphics::kMaxVertexAttributes ||
        a.offset > 0xfff) [[unlikely]] {
      (void)pipelines_.erase(p);
      return nullptr;
    }
    const Optional<FormatCodes> codes = find_format(StringView(kFloatFormats[format]));
    if (!codes.has_value() || codes->vertex == kFmtNone) [[unlikely]] {
      (void)pipelines_.erase(p);
      return nullptr;
    }
    AttributeFetch& f = p->attributes[p->attribute_count++];
    f.input = static_cast<uint8_t>(a.location);
    f.buffer = a.slot;
    f.offset = static_cast<uint16_t>(a.offset);
    f.format = codes->vertex;
    f.swap = codes->swap;
    f.instanced = a.per_instance;
    // A step rate of 0 (every instance reads the first element) is the largest the field holds.
    f.step_rate = a.per_instance ? (a.step_rate == 0 ? 0xffffffffu : a.step_rate) : 0;
    p->slots_used |= 1u << a.slot;
  }
  p->strides[0] = desc.vertex_stride;
  for (uint32_t s = 1; s < kGdVertexBuffers; ++s) p->strides[s] = desc.slot_strides[s];
  p->texture_count = desc.texture_count;

  RasterInput& r = p->raster;
  r.cull_back = desc.cull_mode == graphics::CullMode::Back;
  r.cull_front = desc.cull_mode == graphics::CullMode::Front;
  r.front_cw = desc.front_face == graphics::FrontFace::Clockwise;
  r.depth_test = desc.depth_test;
  r.depth_write = desc.depth_write;
  r.depth_func = compare_of(desc.depth_compare);
  r.depth_clip = desc.depth_clip;
  r.late_z = fmd.discards || fmd.writes_depth;
  r.stencil = desc.stencil.enable;
  const auto face = [](const graphics::StencilState& st) {
    StencilFace f;
    f.func = compare_of(st.compare);
    f.fail = stencil_op_of(st.fail_op);
    f.zfail = stencil_op_of(st.depth_fail_op);
    f.zpass = stencil_op_of(st.pass_op);
    f.ref = st.reference;
    f.mask = st.compare_mask;
    f.write_mask = st.write_mask;
    return f;
  };
  r.front = face(desc.stencil);
  r.separate_back = desc.separate_back_stencil;
  r.back = desc.separate_back_stencil ? face(desc.back_stencil) : r.front;

  BlendInput& b = p->blend;
  b.independent = desc.independent_blend;
  for (uint32_t i = 0; i < kGdColorTargets; ++i) {
    const graphics::BlendState& st = *states[i];
    if (i == 0 && !st.custom && desc.alpha_blend) {
      // Source over destination.
      BlendTarget t;
      t.enable = true;
      t.src_rgb = t.src_alpha = hw::kFactorSrcAlpha;
      t.dst_rgb = t.dst_alpha = hw::kFactorOneMinusSrcAlpha;
      b.target[i] = t;
    } else if (st.custom || i > 0) {
      b.target[i] = st.custom ? blend_target_of(st) : BlendTarget{};
    }
    if (!desc.independent_blend && i > 0) b.target[i] = b.target[0];
  }
  if (desc.blend.custom)
    for (uint32_t c = 0; c < 4; ++c) b.constant[c] = bits(desc.blend.constant[c]);
  return p;
}
void AdrenoA7xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA7xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA7xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA7xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA7xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission -------------------------------------------------------------------------------------------------------------------------

struct AdrenoA7xxGraphicsDevice::PassState {
  bool in_pass = false;
  AdrenoA7xxGdImage* colors[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AdrenoA7xxGdImage* depth = nullptr;
  graphics::RenderPassBegin pass;
  uint32_t width = 0, height = 0;
  const AdrenoA7xxGdPipeline* pipeline = nullptr;
  const AdrenoA7xxGdPipeline* emitted = nullptr;   // the pipeline whose state the draw buffer holds
  struct Vertex {
    AdrenoA7xxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  AdrenoA7xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  bool constants_dirty = true;
  struct Texture {
    AdrenoA7xxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  bool textures_dirty = true;
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  bool viewport_dirty = true;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // The pass's texture and sampler tables in GPU memory.
  adreno_gmu::GpuBuffer descriptors{};
  uint64_t descriptors_used = 0;
};

namespace {
// Per draw that samples: 16 texture descriptors (64-byte aligned) and 16 samplers.
constexpr uint64_t kDescriptorSetBytes = uint64_t{kGdTextureUnits} * kTextureDescriptorBytes + uint64_t{kGdTextureUnits} * kSamplerDescriptorBytes;
}  // namespace

bool AdrenoA7xxGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass, uint32_t textured_draws) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  AdrenoA7xxGdImage* color = owned(images_, pass.color);
  if (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
  s.colors[0] = color;
  s.color_count = 1;
  for (uint32_t i = 0; i < kGdColorTargets - 1 && pass.extra_colors[i]; ++i) {
    AdrenoA7xxGdImage* extra = owned(images_, pass.extra_colors[i]);
    if (!extra || extra->depth() || !(extra->usage() & graphics::kImageColorAttachment) || extra->extent().width != color->extent().width ||
        extra->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    s.colors[s.color_count++] = extra;
  }
  s.depth = nullptr;
  if (pass.depth) {
    AdrenoA7xxGdImage* depth = owned(images_, pass.depth);
    if (!depth || !depth->depth() || depth->extent().width != color->extent().width || depth->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    s.depth = depth;
  }
  // A pass may not draw into an image it samples.
  for (const PassState::Texture& t : s.textures)
    for (uint32_t i = 0; i < s.color_count; ++i)
      if (t.image == s.colors[i]) [[unlikely]] return fail(GdFailure::BadPass);
  s.pass = pass;
  s.width = color->extent().width;
  s.height = color->extent().height;
  s.in_pass = true;
  s.emitted = nullptr;
  s.constants_dirty = s.textures_dirty = s.viewport_dirty = true;
  draws_.clear();
  s.descriptors_used = 0;
  if (textured_draws != 0 && !allocate(uint64_t{textured_draws} * kDescriptorSetBytes, &s.descriptors)) [[unlikely]]
    return fail(GdFailure::OutOfMemory);
  return true;
}

bool AdrenoA7xxGraphicsDevice::emit_textures(PassState& s) {
  const AdrenoA7xxGdPipeline& p = *s.pipeline;
  const uint64_t base = s.descriptors_used;
  if (s.descriptors.gpu_address == 0 || base + kDescriptorSetBytes > s.descriptors.host.size()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint64_t samplers = base + uint64_t{kGdTextureUnits} * kTextureDescriptorBytes;
  for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
    const PassState::Texture& t = s.textures[unit];
    if (!t.image || t.image->depth() || !(t.image->usage() & graphics::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
    TextureDescriptorInput ti;
    ti.format = kFmt8888Unorm;   // both colour formats: B8G8R8A8 by its swap
    ti.swap = t.image->swap();
    ti.base = t.image->address();
    uint32_t tex[kTextureDescriptorDwords];
    const graphics::SamplerDesc& sd = t.sampler;
    // Address modes beyond repeat, clamp-to-edge and mirrored repeat belong to kFeatureAddressModes.
    const auto wrap = [](graphics::AddressMode m) -> int32_t {
      switch (m) {
        case graphics::AddressMode::Repeat: return hw::kTexRepeat;
        case graphics::AddressMode::ClampToEdge: return hw::kTexClampToEdge;
        case graphics::AddressMode::MirrorRepeat: return hw::kTexMirrorRepeat;
        default: return -1;
      }
    };
    const int32_t ws = wrap(sd.address_u), wt = wrap(sd.address_v);
    if (ws < 0 || wt < 0 || sd.unnormalized || sd.reduction != graphics::SamplerReduction::Weighted) [[unlikely]] return fail(GdFailure::TextureRefused);
    SamplerDescriptorInput si;
    const uint8_t min = sd.filter == graphics::Filter::Linear ? hw::kTexLinear : hw::kTexNearest;
    si.min = min;
    si.mag = sd.separate_mag ? (sd.mag_filter == graphics::Filter::Linear ? hw::kTexLinear : hw::kTexNearest) : min;
    si.wrap_s = static_cast<uint8_t>(ws);
    si.wrap_t = static_cast<uint8_t>(wt);
    si.wrap_r = hw::kTexRepeat;
    uint32_t aniso = 0;
    for (uint32_t a = sd.max_anisotropy; a > 1 && aniso < 4; a >>= 1) ++aniso;
    si.aniso = static_cast<uint8_t>(aniso);
    // Levels: none uses level 0 alone; the max LOD is the last level (or the sampler's, when lower).
    const uint32_t last = (t.image->mip_levels() - 1) * 256;
    si.mip_linear = sd.mip_filter == graphics::MipFilter::Linear;
    si.min_lod = sd.mip_filter == graphics::MipFilter::None ? 0 : lod_fixed(sd.min_lod, last);
    si.max_lod = sd.mip_filter == graphics::MipFilter::None ? 0 : lod_fixed(sd.max_lod, last);
    if (si.max_lod < si.min_lod) si.max_lod = si.min_lod;
    si.lod_bias = lod_bias_fixed(sd.lod_bias);
    uint32_t smp[kSamplerDescriptorDwords];
    if (!texture_descriptor(t.image->layout(), ti, tex) || !sampler_descriptor(si, smp)) [[unlikely]] return fail(GdFailure::TextureRefused);
    if (!s.descriptors.host.subview(base + uint64_t{unit} * kTextureDescriptorBytes, kTextureDescriptorBytes)
             .copy_from(words_as_bytes(ArrayView<const uint32_t>(tex, kTextureDescriptorDwords))) ||
        !s.descriptors.host.subview(samplers + uint64_t{unit} * kSamplerDescriptorBytes, kSamplerDescriptorBytes)
             .copy_from(words_as_bytes(ArrayView<const uint32_t>(smp, kSamplerDescriptorDwords)))) [[unlikely]]
      return fail(GdFailure::OutOfMemory);
  }
  s.descriptors_used += kDescriptorSetBytes;
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, draws_);
  const StateStatus st = adreno_a7xx::emit_textures(s.descriptors.gpu_address + base, s.descriptors.gpu_address + samplers, p.texture_count, w);
  if (st != StateStatus::Ok) [[unlikely]] return fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  return true;
}

bool AdrenoA7xxGraphicsDevice::draw(PassState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA7xxGdPipeline& p = *s.pipeline;
  if (p.color_targets > s.color_count) [[unlikely]] return fail(GdFailure::BadPass);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, draws_);
  const auto refused = [&](StateStatus st) { return fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused); };
  const bool new_pipeline = s.emitted != &p;
  if (new_pipeline) {
    ProgramInput in;
    in.isa = &isa_;
    in.vs = &p.vs().binary.metadata;
    in.vs_code = p.vs().code.gpu_address;
    in.fs = &p.fs().binary.metadata;
    in.fs_code = p.fs().code.gpu_address;
    in.color_targets = p.color_targets;
    in.attributes = ArrayView<const AttributeFetch>(p.attributes, p.attribute_count);
    StateStatus st = emit_program(in, w, nullptr);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    // Depth and stencil apply when the pass has a depth image (and the stencil test when it has a stencil plane).
    RasterInput r = p.raster;
    if (!s.depth) r.depth_test = r.depth_write = false;
    if (!s.depth || !s.depth->stencil()) r.stencil = false;
    st = emit_raster(r, w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    BlendInput b = p.blend;
    b.targets = s.color_count;
    for (uint32_t i = p.color_targets; i < s.color_count; ++i) b.target[i] = BlendTarget{false, 1, 0, 0, 1, 0, 0, 0};   // not written
    st = emit_blend(b, w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    s.emitted = &p;
  }
  if (new_pipeline || s.viewport_dirty) {
    graphics::Viewport v = s.viewport;
    if (!s.has_viewport) {
      v.x = v.y = 0;
      v.width = static_cast<float>(s.width);
      v.height = static_cast<float>(s.height);
      v.min_depth = 0;
      v.max_depth = 1;
    }
    ViewportInput vi;
    const uint32_t half_w = f32_mul(bits(v.width), kHalf), half_h = f32_mul(bits(v.height), kHalf);
    vi.scale[0] = half_w;
    vi.scale[1] = half_h;
    vi.scale[2] = f32_sub(bits(v.max_depth), bits(v.min_depth));
    vi.offset[0] = f32_add(bits(v.x), half_w);
    vi.offset[1] = f32_add(bits(v.y), half_h);
    vi.offset[2] = bits(v.min_depth);
    const bool depth_ordered = f32_round_clamped(f32_sub(bits(v.max_depth), bits(v.min_depth)), -1, 1) >= 0;
    vi.z_min = depth_ordered ? bits(v.min_depth) : bits(v.max_depth);
    vi.z_max = depth_ordered ? bits(v.max_depth) : bits(v.min_depth);
    // The viewport's pixels inside the framebuffer.
    const int64_t w_max = s.width - 1, h_max = s.height - 1;
    const int64_t x0 = f32_floor_clamped(bits(v.x), 0, w_max + 1), y0 = f32_floor_clamped(bits(v.y), 0, h_max + 1);
    const int64_t x1 = f32_ceil_clamped(f32_add(bits(v.x), bits(v.width)), 0, w_max + 1) - 1;
    const int64_t y1 = f32_ceil_clamped(f32_add(bits(v.y), bits(v.height)), 0, h_max + 1) - 1;
    vi.viewport.empty = x0 > x1 || y0 > y1 || x0 > w_max || y0 > h_max;
    if (!vi.viewport.empty) vi.viewport = {static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y1), false};
    // The scissor inside the framebuffer.
    int64_t sx0 = 0, sy0 = 0, sx1 = w_max, sy1 = h_max;
    if (s.has_scissor) {
      sx0 = s.scissor.x < 0 ? 0 : s.scissor.x;
      sy0 = s.scissor.y < 0 ? 0 : s.scissor.y;
      sx1 = int64_t{s.scissor.x} + s.scissor.width - 1;
      sy1 = int64_t{s.scissor.y} + s.scissor.height - 1;
      sx1 = sx1 > w_max ? w_max : sx1;
      sy1 = sy1 > h_max ? h_max : sy1;
    }
    vi.scissor.empty = sx0 > sx1 || sy0 > sy1;
    if (!vi.scissor.empty) vi.scissor = {static_cast<uint32_t>(sx0), static_cast<uint32_t>(sy0), static_cast<uint32_t>(sx1), static_cast<uint32_t>(sy1), false};
    const StateStatus st = emit_viewport(vi, w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    s.viewport_dirty = false;
  }
  // Vertex buffers: every slot the pipeline reads must be bound.
  VertexBuffer vb[kGdVertexBuffers];
  uint32_t vb_count = 0;
  for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
    if ((p.slots_used >> slot & 1) == 0) continue;
    const PassState::Vertex& v = s.vertex[slot];
    if (!v.buffer || v.offset >= v.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = v.buffer->size() - v.offset;
    vb[slot] = {v.buffer->address() + v.offset, size > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(size), p.strides[slot]};
    vb_count = slot + 1;
  }
  StateStatus st = emit_vertex_buffers(ArrayView<const VertexBuffer>(vb, vb_count), w);
  if (st != StateStatus::Ok) [[unlikely]] return refused(st);
  if (p.texture_count != 0 && (new_pipeline || s.textures_dirty)) {
    if (!emit_textures(s)) [[unlikely]] return false;
    s.textures_dirty = false;
  }
  if (new_pipeline || s.constants_dirty) {
    const uint64_t words = s.constants.size() / 4;
    List<uint32_t> constants(allocator_);
    if (!constants.resize(words)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    for (uint64_t i = 0; i < words; ++i) constants[i] = load32(s.constants, i * 4);
    const ArrayView<const uint32_t> view(constants.view());
    st = emit_constants(isa_, ir3::Stage::Vertex, p.vs().binary.metadata.target[ir3::kTargetConstlen], view, w);
    if (st == StateStatus::Ok) st = emit_constants(isa_, ir3::Stage::Fragment, p.fs().binary.metadata.target[ir3::kTargetConstlen], view, w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    s.constants_dirty = false;
  }
  DrawInput d;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: d.primitive = hw::kPrimTriList; break;
    case graphics::PrimitiveTopology::LineList: d.primitive = hw::kPrimLineList; break;
    case graphics::PrimitiveTopology::PointList: d.primitive = hw::kPrimPointList; break;
    default: return fail(GdFailure::Unsupported);   // patches and adjacency need stages this device does not offer
  }
  d.count = c.count;
  d.instances = c.instance_count;
  d.first_instance = c.first_instance;
  if (c.type == RecordedCommandType::DrawIndexed) {
    if (!s.index_buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const uint64_t start = s.index_offset + uint64_t{c.first} * size;
    if (start >= s.index_buffer->size() || (s.index_buffer->size() - start) / size < c.count) [[unlikely]] return fail(GdFailure::BadDraw);
    d.indexed = true;
    d.index_size = size == 4 ? hw::kIndexSize32 : hw::kIndexSize16;
    d.index_address = s.index_buffer->address() + start;
    const uint64_t max = (s.index_buffer->size() - start) / size;
    d.max_indices = max > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(max);
    d.vertex_offset = c.vertex_offset;
  } else {
    d.first_vertex = c.first;
  }
  st = emit_draw(d, w);
  if (st != StateStatus::Ok) [[unlikely]] return refused(st);
  return true;
}

bool AdrenoA7xxGraphicsDevice::run_pass(PassState& s) {
  // The attachments' bins (11.3): colours of 4 bytes, the depth of 4, the stencil plane of 1.
  GmemInput gi;
  gi.width = s.width;
  gi.height = s.height;
  gi.usable_bytes = gmem_usable_;
  for (uint32_t i = 0; i < s.color_count; ++i) gi.buffer_cpp[gi.buffers++] = 4;
  if (s.depth) gi.buffer_cpp[gi.buffers++] = 4;
  if (s.depth && s.depth->stencil()) gi.buffer_cpp[gi.buffers++] = 1;
  GmemLayout g;
  if (gmem_layout(chip_, gi, &g) != LayoutStatus::Ok) [[unlikely]] return fail(GdFailure::StateRefused);

  // The pass's attachments: colours cleared or loaded, everything stored.
  PassInput p;
  p.chip = &chip_;
  p.width = s.width;
  p.height = s.height;
  p.colors = s.color_count;
  p.gmem = &g;
  const graphics::Vec4& cc = s.pass.clear_color_value;
  const uint32_t clear_rgba = unorm8(cc.x) | unorm8(cc.y) << 8 | unorm8(cc.z) << 16 | unorm8(cc.w) << 24;
  const auto attachment = [](const SurfaceLayout& l, uint64_t address, uint8_t format, uint8_t swap, bool clear, uint32_t value) {
    PassAttachment a;
    a.present = true;
    a.format = format;
    a.swap = swap;
    a.tile_mode = l.tile_mode();
    a.address = address;
    a.pitch = l.level[0].pitch;
    a.array_pitch = static_cast<uint32_t>(l.level[0].size);
    a.clear = clear;
    a.load = !clear;
    a.clear_value[0] = value;
    return a;
  };
  for (uint32_t i = 0; i < s.color_count; ++i)
    p.color[i] = attachment(s.colors[i]->layout(), s.colors[i]->address(), kFmt8888Unorm, s.colors[i]->swap(), s.pass.clear_color, clear_rgba);
  if (s.depth) {
    p.depth = attachment(s.depth->layout(), s.depth->address(), kFmt32Float, kSwapWzyx, s.pass.clear_depth, bits(s.pass.clear_depth_value));
    if (s.depth->stencil())
      p.stencil = attachment(s.depth->stencil_layout(), s.depth->stencil_address(), kFmt8Uint, kSwapWzyx, s.pass.clear_stencil, s.pass.clear_stencil_value);
  }

  // The draw buffer (IB2) and the main buffer (IB1) in memory of their own for this job.
  adreno_gmu::GpuBuffer draws{}, main{};
  const auto done = [&](bool ok) {
    release(draws);
    release(main);
    release(s.descriptors);
    return ok;
  };
  if (draws_.count() != 0) {
    if (draws_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return done(fail(GdFailure::StateRefused));
    if (!allocate(draws_.count() * 4, &draws) || !draws.host.first(draws_.count() * 4).copy_from(words_as_bytes(draws_.view()))) [[unlikely]]
      return done(fail(GdFailure::OutOfMemory));
    p.draws = draws.gpu_address;
    p.draw_dwords = static_cast<uint32_t>(draws_.count());
  }
  main_.clear();
  adreno_cs::StreamWriter w(adreno_cs::Generation::A7xx, main_);
  StartStateInput start;
  start.visibility_streams = 1;
  start.gfx_border_color_base = border_.gpu_address;
  start.cs_border_color_base = border_.gpu_address;
  const StartStateStatus ss = build_start_state(chip_, start, w);
  if (ss != StartStateStatus::Ok) [[unlikely]] return done(fail(ss == StartStateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused));
  const StateStatus st = emit_render_pass(p, w);
  if (st != StateStatus::Ok) [[unlikely]] return done(fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused));
  if (main_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return done(fail(GdFailure::StateRefused));
  if (!allocate(main_.count() * 4, &main) || !main.host.first(main_.count() * 4).copy_from(words_as_bytes(main_.view()))) [[unlikely]]
    return done(fail(GdFailure::OutOfMemory));
  if (!queue_.run(main.gpu_address, static_cast<uint32_t>(main_.count()))) [[unlikely]] return done(fail(GdFailure::JobFailed));
  ++jobs_;
  last_bins_ = g;
  return done(true);
}

bool AdrenoA7xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA7xxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  PassState s;
  const ConstByteView constants = recorder->constants();
  const graphics::RecordedCommands list = recorder->commands();
  for (uint64_t index = 0; index < list.count(); ++index) {
    const RecordedCommand c = list[index];
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass: {
        // The draws of the pass that sample, for the size of its descriptor tables.
        uint32_t textured = 0;
        const AdrenoA7xxGdPipeline* bound = s.pipeline;
        for (uint64_t k = index + 1; k < list.count(); ++k) {
          const RecordedCommand n = list[k];
          if (n.type == RecordedCommandType::EndRenderPass) break;
          if (n.type == RecordedCommandType::BindPipeline) bound = owned(pipelines_, n.pipeline);
          if ((n.type == RecordedCommandType::Draw || n.type == RecordedCommandType::DrawIndexed) && bound && bound->texture_count != 0) ++textured;
        }
        if (!begin_pass(s, c.pass, textured)) [[unlikely]] return done_submit(s, false);
        break;
      }
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return done_submit(s, fail(GdFailure::BadPass));
        s.in_pass = false;
        if (!run_pass(s)) [[unlikely]] return false;
        break;
      case RecordedCommandType::BindPipeline: {
        const AdrenoA7xxGdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] return done_submit(s, fail(GdFailure::BadDraw));
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        AdrenoA7xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] return done_submit(s, fail(GdFailure::BadDraw));
        s.vertex[c.unit].buffer = b;
        s.vertex[c.unit].offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        AdrenoA7xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.buffer && !b) [[unlikely]] return done_submit(s, fail(GdFailure::BadDraw));
        s.index_buffer = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants:
        if (!constants.try_subview(c.constants_offset, c.constants_size, &s.constants)) [[unlikely]]
          return done_submit(s, fail(GdFailure::NotRecorded));
        s.constants_dirty = true;
        break;
      case RecordedCommandType::BindTexture: {
        AdrenoA7xxGdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || image->depth() || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
          return done_submit(s, fail(GdFailure::TextureRefused));
        if (s.in_pass)
          for (uint32_t i = 0; i < s.color_count; ++i)
            if (image == s.colors[i]) [[unlikely]] return done_submit(s, fail(GdFailure::BadPass));
        // A view selects levels and layers (kFeature2MipmappedLayers, not offered): the whole image is bound.
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        s.textures_dirty = true;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        s.viewport_dirty = true;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        s.viewport_dirty = true;
        break;
      case RecordedCommandType::SetTopology:
        s.topology = c.topology;
        break;
      case RecordedCommandType::Draw:
      case RecordedCommandType::DrawIndexed:
        if (!draw(s, c)) [[unlikely]] return done_submit(s, false);
        break;
      default:
        // Queries, compute, resolves, copies and the other optional commands: none of their feature bits is offered.
        return done_submit(s, fail(GdFailure::Unsupported));
    }
  }
  if (s.in_pass) [[unlikely]] return done_submit(s, fail(GdFailure::BadPass));   // a pass that never ended was never run
  return true;
}

bool AdrenoA7xxGraphicsDevice::done_submit(PassState& s, bool ok) {
  release(s.descriptors);
  return ok;
}

bool AdrenoA7xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA7xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a7xx

#endif  // ADRENO_A7XX_GRAPHICS_DEVICE
