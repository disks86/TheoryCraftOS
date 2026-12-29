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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGraphicsDevice.hpp"

#if defined(ADRENO_A6XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRenderPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxState.hpp"
#include "Utility/String.hpp"

namespace hardware::adreno_a6xx {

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

adreno_gmu::IAdrenoGmuGpuMemory& AdrenoA6xxDeviceQueue::memory() { return memory_; }
void AdrenoA6xxDeviceQueue::clean(ConstByteView bytes) { driver::dma_clean(bytes); }
void AdrenoA6xxDeviceQueue::invalidate(ConstByteView bytes) { driver::dma_invalidate(bytes); }

bool AdrenoA6xxDeviceQueue::run(uint64_t address, uint32_t dwords) {
  const adreno_cs::SubmitCmd cmd{address, dwords, adreno_cs::CmdType::Buffer};
  AdrenoA6xxSubmission job;
  job.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
  job.context_id = kGdContextId;
  uint64_t fence = 0;
  if (gpu_.submit(job, &fence) != GpuStatus::Ok) [[unlikely]] return false;
  return gpu_.wait(fence, timeout_us_) == driver::FenceStatus::Done;
}

// --- Helpers ----------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kHalf = 0x3f000000u, k255 = 0x437f0000u, k256 = 0x43800000u;

// The float's IEEE bits (the interface hands floats; nothing computes with them outside emulation::softfloat).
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
// The float converted to an integer with `mode`, clamped to [lo, hi] (a NaN becomes lo).
int64_t f32_to_int(uint32_t value, sf::Rounding mode, int64_t lo, int64_t hi) {
  sf::Env env;
  env.mode = mode;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
int64_t f32_round(uint32_t value, int64_t lo, int64_t hi) { return f32_to_int(value, sf::Rounding::NearestEven, lo, hi); }
// A colour channel as UNORM8: clamp to [0, 1], times 255, rounded.
uint32_t unorm8(float value) { return static_cast<uint32_t>(f32_round(f32_mul(bits(value), k255), 0, 255)); }
// A float as 4.8 fixed point (the sampler LOD fields) in [lo, hi].
int64_t fixed8(float value, int64_t lo, int64_t hi) { return f32_round(f32_mul(bits(value), k256), lo, hi); }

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

// graphics::CompareOp is in adreno_compare_func order (NEVER .. ALWAYS), graphics::StencilOp in adreno_stencil_op order (KEEP .. DECR_WRAP);
// both enums are checked by these asserts so that the casts below stay right.
static_assert(static_cast<uint32_t>(graphics::CompareOp::Always) == hw::kFuncAlways);
static_assert(static_cast<uint32_t>(graphics::CompareOp::LessEqual) == hw::kFuncLequal);
static_assert(static_cast<uint32_t>(graphics::StencilOp::DecrementWrap) == hw::kStencilOpMax);
static_assert(static_cast<uint32_t>(graphics::StencilOp::Replace) == hw::kStencilReplace);
uint8_t compare_of(graphics::CompareOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7); }
uint8_t stencil_op_of(graphics::StencilOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7); }

// graphics::BlendFactor (Zero .. InvSrc1Alpha) as adreno_rb_blend_factor (AdrenoA6xx.CpAndDescriptors.md).
constexpr uint8_t kFactors[graphics::kBlendFactorCount] = {
    0,  1,  4,  5,  6,  7,  8,  9,  10, 11,   // Zero One SrcColor InvSrcColor SrcAlpha InvSrcAlpha DstColor InvDstColor DstAlpha InvDstAlpha
    16,                                       // SrcAlphaSaturate
    12, 13, 14, 15,                           // ConstantColor InvConstantColor ConstantAlpha InvConstantAlpha
    20, 21, 22, 23};                          // Src1Color InvSrc1Color Src1Alpha InvSrc1Alpha (refused before: no dual-source blending)
uint8_t factor_of(graphics::BlendFactor f) {
  const uint32_t i = static_cast<uint32_t>(f);
  return kFactors[i < graphics::kBlendFactorCount ? i : 0];
}
// graphics::BlendOp Add, Subtract, ReverseSubtract, Min, Max as a3xx_rb_blend_opcode.
constexpr uint8_t kBlendOps[5] = {0, 1, 2, 3, 4};
uint8_t blend_op_of(graphics::BlendOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return kBlendOps[i < 5 ? i : 0];
}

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
  // MIN and MAX ignore the factors; keep them ONE so that nothing depends on it.
  if (b.color_op == graphics::BlendOp::Min || b.color_op == graphics::BlendOp::Max) t.src_rgb = t.dst_rgb = hw::kFactorOne;
  if (b.alpha_op == graphics::BlendOp::Min || b.alpha_op == graphics::BlendOp::Max) t.src_alpha = t.dst_alpha = hw::kFactorOne;
  return t;
}

// The vertex formats of Float1 .. Float4 (kFeatureVertexFormats, the others, is not offered).
constexpr ApiFormat kFloatFormats[4] = {ApiFormat::R32_FLOAT, ApiFormat::R32G32_FLOAT, ApiFormat::R32G32B32_FLOAT, ApiFormat::R32G32B32A32_FLOAT};

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

// Draw-state dirtiness (what a command changed since the group was last bound).
constexpr uint32_t kDirtyPipeline = 1u << 0, kDirtyVertex = 1u << 1, kDirtyTextures = 1u << 2, kDirtyConstants = 1u << 3,
                   kDirtyViewport = 1u << 4;

// Per textured draw: 16 texture descriptors (64-byte aligned) and 16 samplers.
constexpr uint64_t kTextureTableBytes = uint64_t{kGdTextureUnits} * kTextureDescriptorDwords * 4;
constexpr uint64_t kSamplerTableBytes = uint64_t{kGdTextureUnits} * kSamplerDescriptorDwords * 4;

}  // namespace

// --- Resources --------------------------------------------------------------------------------------------------------------------------

class AdrenoA6xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA6xxGdBuffer(AdrenoA6xxGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AdrenoA6xxGdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.host.first(size_); }
  // The CPU view is cacheable (AdrenoA6xxGpuMemory, status file E1): what the CPU wrote is cleaned to memory.
  void unmap() override { device_.queue_.clean(memory_.host.first(size_)); }
  bool read_back() override {
    device_.queue_.invalidate(memory_.host.first(size_));
    return true;
  }
  uint64_t address() const { return memory_.gpu_address; }

 private:
  AdrenoA6xxGraphicsDevice& device_;
  uint64_t size_;
  adreno_gmu::GpuBuffer memory_{};
};

class AdrenoA6xxGdImage final : public graphics::IImage {
 public:
  AdrenoA6xxGdImage(AdrenoA6xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA6xxGdImage() {
    device_.release(memory_);
    device_.release(stencil_memory_);
  }

  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxMipLevels) [[unlikely]]
      return false;
    LayoutRequest in;
    in.width = w;
    in.height = h;
    in.levels = desc_.mip_levels;
    if (desc_.format == Format::D32Float) {
      // Z32_FLOAT (TILE6_3: a depth surface cannot be linear) with the separate S8 plane: drawn into, never sampled, presented or read by the CPU.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      stencil_ = desc_.stencil;
      api_ = ApiFormat::Z32_FLOAT;
      in.format = api_;
      in.tiled = true;
    } else {
      if (desc_.format == Format::B8G8R8A8Unorm) api_ = ApiFormat::B8G8R8A8_UNORM;
      else if (desc_.format == Format::R8G8B8A8Unorm) api_ = ApiFormat::R8G8B8A8_UNORM;
      else [[unlikely]] return false;
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
      in.format = api_;
      in.tiled = device_.tiled_colour_;
    }
    if (layout_surface(device_.layout_device_, in, &layout_) != LayoutError::None) [[unlikely]] return false;
    if (!device_.allocate(layout_.size, &memory_)) [[unlikely]] return false;
    if (stencil_) {
      in.format = ApiFormat::S8_UINT;
      if (layout_surface(device_.layout_device_, in, &stencil_layout_) != LayoutError::None ||
          !device_.allocate(stencil_layout_.size, &stencil_memory_)) [[unlikely]]
        return false;
    }
    // The CPU's view of each level of a colour image: where a pixel is and in which order its components are.
    for (uint32_t level = 0; !depth_ && level < desc_.mip_levels; ++level) {
      const LevelLayout& l = layout_.level[level];
      FormatContext context;
      context.tile_mode = l.tile_mode;
      const Optional<FormatChoice> choice = choose_format(*device_.properties_, api_, FormatUse::Color, context);
      if (!choice.has_value() || !slice_offset(layout_, level, 0, 0, &level_offset_[level])) [[unlikely]] return false;
      rgba_[level] = choice->swap == formats::swap::kWZYX;
      if (l.tile_mode == kTile6_3 && !level_tile_addressing(layout_, level, device_.tiling_, &tiles_[level])) [[unlikely]] return false;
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
    const LevelLayout& l = layout_.level[level];
    if (pixels.size() != uint64_t{l.width} * l.height) [[unlikely]] return false;
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        const uint32_t v = pixels[uint64_t{y} * l.width + x];
        store32(memory_.host, pixel_offset(level, x, y), rgba_[level] ? swap_red_blue(v) : v);
      }
    }
    device_.queue_.clean(memory_.host);
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const LevelLayout& l = layout_.level[level];
    if (out.size() < uint64_t{l.width} * l.height) [[unlikely]] return false;
    device_.queue_.invalidate(memory_.host);
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        const uint32_t v = load32(memory_.host, pixel_offset(level, x, y));
        out[uint64_t{y} * l.width + x] = rgba_[level] ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  ApiFormat api_format() const { return api_; }
  uint64_t address() const { return memory_.gpu_address; }
  uint64_t stencil_address() const { return stencil_memory_.gpu_address; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }
  // After a job drew into the image: what the GPU wrote, for the CPU.
  void invalidate() {
    device_.queue_.invalidate(memory_.host);
    if (stencil_) device_.queue_.invalidate(stencil_memory_.host);
  }

 private:
  // Within the level's slice; the layout keeps every pixel of the level inside the surface (checked by its tests), and the views are
  // bounds-checked.
  uint64_t pixel_offset(uint32_t level, uint32_t x, uint32_t y) const {
    const LevelLayout& l = layout_.level[level];
    if (l.tile_mode == kTile6_3) return level_offset_[level] + tiled_offset(tiles_[level], x, y);
    return level_offset_[level] + uint64_t{y} * l.pitch + uint64_t{x} * 4;
  }

  AdrenoA6xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, stencil_ = false;
  ApiFormat api_ = ApiFormat::R8G8B8A8_UNORM;
  SurfaceLayout layout_;
  SurfaceLayout stencil_layout_;
  uint64_t level_offset_[kMaxMipLevels] = {};
  bool rgba_[kMaxMipLevels] = {};
  TileAddressing tiles_[kMaxMipLevels] = {};
  adreno_gmu::GpuBuffer memory_{};
  adreno_gmu::GpuBuffer stencil_memory_{};
};

class AdrenoA6xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA6xxGdShaderModule(AdrenoA6xxGraphicsDevice& device, allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : device_(device), stage_(stage), binary_(allocator) {}
  ~AdrenoA6xxGdShaderModule() { device_.release(code_); }
  graphics::ShaderStage stage() const override { return stage_; }

  [[nodiscard]] gpu::ShaderError compile(allocators::IAllocator& allocator, const char* tgsi) {
    gcn::TgsiShader parsed(allocator);
    const char* message = "";
    uint32_t line = 0;
    if (!gcn::parse_tgsi(allocator, StringView(tgsi), &parsed, &message, &line)) [[unlikely]] {
      binary_.message = message;
      return gpu::ShaderError::Parse;
    }
    color0_writes_all_ = parsed.color0_writes_all_cbufs;
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = StringView(tgsi);
    source.parsed = &parsed;
    const gpu::ShaderError error = device_.backend_->compile(source, gpu::ShaderOptions(), binary_);
    if (error != gpu::ShaderError::None) [[unlikely]] return error;
    const ConstByteView code = binary_.code.view();
    // The code is read by the SP only: in a buffer of its own, cleaned to memory.
    if (code.size() == 0 || !device_.allocate(code.size(), &code_) || !code_.host.first(code.size()).copy_from(code)) [[unlikely]]
      return gpu::ShaderError::OutOfMemory;
    device_.queue_.clean(code_.host);
    return gpu::ShaderError::None;
  }
  const char* message() const { return binary_.message; }
  const gpu::ShaderMetadata& metadata() const { return binary_.metadata; }
  uint64_t code_address() const { return code_.gpu_address; }
  bool color0_writes_all() const { return color0_writes_all_; }

 private:
  AdrenoA6xxGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
  adreno_gmu::GpuBuffer code_{};
  bool color0_writes_all_ = false;
};

class AdrenoA6xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA6xxGdPipeline(const AdrenoA6xxGdShaderModule& vs, const AdrenoA6xxGdShaderModule& fs) : vs(vs), fs(fs) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  const AdrenoA6xxGdShaderModule& vs;
  const AdrenoA6xxGdShaderModule& fs;
  AttributeFetch attributes[graphics::kMaxVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t slots_used = 0;   // bit n: an attribute reads vertex buffer n
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  RasterInput raster;
  BlendInput blend;
};

// --- The device -------------------------------------------------------------------------------------------------------------------------

AdrenoA6xxGraphicsDevice::AdrenoA6xxGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAdrenoA6xxGdQueue& queue)
    : allocator_(allocator), chip_(chip), queue_(queue), draws_(allocator), body_(allocator), main_(allocator), buffers_(allocator),
      images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

AdrenoA6xxGraphicsDevice::~AdrenoA6xxGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release(border_);
}

bool AdrenoA6xxGraphicsDevice::allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out) {
  if (bytes == 0) [[unlikely]] return false;
  return queue_.memory().allocate_writable(bytes, false, out);
}

void AdrenoA6xxGraphicsDevice::release(adreno_gmu::GpuBuffer& buffer) {
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (buffer.gpu_address != 0) queue_.memory().release(buffer);
  buffer = adreno_gmu::GpuBuffer{};
}

bool AdrenoA6xxGraphicsDevice::initialize() {
  if (ready_) return true;
  if (chip_.entry == nullptr) [[unlikely]] return false;
  const uint64_t chip_id = chip_.chip_id;
  const Optional<StreamDevice> device = adreno_a6xx::stream_device(chip_.entry->revn, chip_id);
  const Optional<ir3::ChipInfo> isa = ir3::identify_chip(chip_.chip_id);
  if (!device.has_value() || !isa.has_value()) [[unlikely]] return false;
  device_ = *device;
  properties_ = device_.properties;
  isa_ = *isa;
  layout_device_ = layout_device(*properties_, chip_.ubwc.version);
  // The bank swizzle of TILE6_3 comes from the UBWC row (9.4); a SoC without one keeps its colour images linear.
  tiled_colour_ = false;
  if (chip_.ubwc.version != kUbwcNone) {
    const Optional<UbwcProgram> program = ubwc_program(chip_.ubwc, *chip_.entry);
    if (!program.has_value()) [[unlikely]] return false;
    tiling_.highest_bank_bit = program->highest_bank_bit;
    tiling_.swizzle_levels = program->swizzle;
    tiling_.macrotile_mode = program->macrotile_mode;
    tiled_colour_ = true;
  }
  // Every bin is written back with CCU_RESOLVE events only: the bins may use the whole GMEM (11.4).
  if (!usable_gmem(device_.gmem, GmemUse::Full, &gmem_usable_)) [[unlikely]] return false;
  const Optional<adreno_cs::VscLayout> vsc = adreno_cs::vsc_layout(1);
  if (!vsc.has_value()) [[unlikely]] return false;
  vsc_ = *vsc;
  backend_ = make_shader_backend(allocator_, chip_.chip_id);
  if (!backend_ || !allocate(kGdBorderColorBytes, &border_)) [[unlikely]] {
    backend_ = UniquePointer<ir3::AdrenoIr3ShaderBackend>();
    return false;
  }
  border_.host.fill(0);
  queue_.clean(border_.host);
  ready_ = true;
  return true;
}

graphics::DeviceInfo AdrenoA6xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 6xx";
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

uint64_t AdrenoA6xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA6xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AdrenoA6xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA6xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AdrenoA6xxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AdrenoA6xxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}
const SurfaceLayout* AdrenoA6xxGraphicsDevice::layout(const graphics::IImage* image) const {
  const AdrenoA6xxGdImage* i = owned(images_, image);
  return i ? &i->layout() : nullptr;
}
const SurfaceLayout* AdrenoA6xxGraphicsDevice::stencil_layout(const graphics::IImage* image) const {
  const AdrenoA6xxGdImage* i = owned(images_, image);
  return i && i->stencil() ? &i->stencil_layout() : nullptr;
}

graphics::IBuffer* AdrenoA6xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA6xxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA6xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA6xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA6xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA6xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA6xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA6xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA6xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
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
  AdrenoA6xxGdShaderModule* module = modules_.emplace(*this, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(allocator_, desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA6xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA6xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA6xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA6xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA6xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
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
  const gpu::ShaderMetadata& fmd = fs->metadata();
  const uint32_t sampled = fmd.samplers_used == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(fmd.samplers_used));
  if (sampled > desc.texture_count || vs->metadata().samplers_used != 0) [[unlikely]] return nullptr;   // vertex-stage textures: not offered
  // Blend states: dual-source factors are not offered.
  const graphics::BlendState* states[kGdColorTargets];
  for (uint32_t i = 0; i < kGdColorTargets; ++i) states[i] = i == 0 || !desc.independent_blend ? &desc.blend : &desc.target_blend[i - 1];
  for (uint32_t i = 0; i < desc.color_target_count; ++i)
    if (states[i]->uses_dual_source()) [[unlikely]] return nullptr;

  // Every field is checked before the pipeline exists.
  AttributeFetch attributes[graphics::kMaxVertexAttributes];
  uint32_t slots_used = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    const uint32_t format = static_cast<uint32_t>(a.format);
    if (format > static_cast<uint32_t>(graphics::VertexFormat::Float4) || a.slot >= kGdVertexBuffers || a.location >= graphics::kMaxVertexAttributes ||
        a.offset > 0xfff) [[unlikely]]
      return nullptr;
    const Optional<FormatChoice> codes = choose_format(*properties_, kFloatFormats[format], FormatUse::Vertex, FormatContext{});
    if (!codes.has_value()) [[unlikely]] return nullptr;
    AttributeFetch& f = attributes[i];
    f.input = static_cast<uint8_t>(a.location);
    f.buffer = a.slot;
    f.offset = static_cast<uint16_t>(a.offset);
    f.format = codes->format;
    f.swap = codes->swap;
    f.instanced = a.per_instance;
    // A step rate of 0 (every instance reads the first element) is the largest the register holds.
    f.step_rate = a.per_instance ? (a.step_rate == 0 ? 0xffffffffu : a.step_rate) : 1;
    slots_used |= 1u << a.slot;
  }
  if (desc.vertex_stride > 0xfff) [[unlikely]] return nullptr;
  for (uint32_t s = 1; s < kGdVertexBuffers; ++s)
    if (desc.slot_strides[s] > 0xfff) [[unlikely]] return nullptr;

  AdrenoA6xxGdPipeline* p = pipelines_.emplace(*vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  p->color_targets = desc.color_target_count;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) p->attributes[i] = attributes[i];
  p->attribute_count = desc.attribute_count;
  p->slots_used = slots_used;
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
void AdrenoA6xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA6xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA6xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA6xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA6xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission -------------------------------------------------------------------------------------------------------------------------

// What the commands outside draws have bound.
struct AdrenoA6xxGraphicsDevice::Bindings {
  const AdrenoA6xxGdPipeline* pipeline = nullptr;
  struct Vertex {
    AdrenoA6xxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  AdrenoA6xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  struct Texture {
    AdrenoA6xxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  graphics::Viewport viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
};

// One render pass being built.
struct AdrenoA6xxGraphicsDevice::Pass {
  graphics::RenderPassBegin begin;
  AdrenoA6xxGdImage* colors[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AdrenoA6xxGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  bool gmem = false;
  BinLayout bins;
  adreno_cs::VscLayout vsc{};
  // Draw state.
  const AdrenoA6xxGdPipeline* emitted = nullptr;   // the pipeline whose groups are bound
  bool first_draw = true;
  uint32_t dirty = ~0u;
  bool textures_bound = false, constants_bound = false;
  uint32_t draws = 0, state_groups = 0;
  // Where the job's own words are (arena addresses).
  uint64_t scratch = 0, overflow_word = 0, visibility = 0, vsc_draw = 0, vsc_prim = 0;
};

// The job's GPU memory: everything a job reads, placed one after the other. A job that does not fit is built again in a larger arena.
struct AdrenoA6xxGraphicsDevice::Arena {
  adreno_gmu::GpuBuffer memory{};
  uint64_t used = 0;
  bool overflow = false;

  // `bytes` (zeroed) at an `align`-byte boundary; 0 when they do not fit.
  uint64_t reserve(uint64_t bytes, uint64_t align) {
    const uint64_t at = align_up(used, align);
    if (overflow || at > memory.host.size() || bytes > memory.host.size() - at) [[unlikely]] {
      overflow = true;
      return 0;
    }
    memory.host.subview(at, bytes).fill(0);
    used = at + bytes;
    return memory.gpu_address + at;
  }
  // The words at a 64-byte boundary (where every IB and descriptor table may start); 0 when they do not fit.
  uint64_t put(ArrayView<const uint32_t> words) {
    const uint64_t address = reserve(words.size() * 4, 64);
    if (address == 0) [[unlikely]] return 0;
    const uint64_t at = address - memory.gpu_address;
    if (!memory.host.subview(at, words.size() * 4).copy_from(words_as_bytes(words))) [[unlikely]] {
      overflow = true;
      return 0;
    }
    return address;
  }
  ByteView host(uint64_t address, uint64_t bytes) const { return memory.host.subview(address - memory.gpu_address, bytes); }
};

bool AdrenoA6xxGraphicsDevice::bind(Bindings& b, const RecordedCommand& c, ConstByteView constants) {
  switch (c.type) {
    case RecordedCommandType::BindPipeline: {
      const AdrenoA6xxGdPipeline* p = owned(pipelines_, c.pipeline);
      if (!p) [[unlikely]] return fail(GdFailure::BadDraw);
      b.pipeline = p;
      return true;
    }
    case RecordedCommandType::BindVertexBuffer: {
      AdrenoA6xxGdBuffer* buffer = owned(buffers_, c.buffer);
      if (c.unit >= kGdVertexBuffers || (c.buffer && !buffer)) [[unlikely]] return fail(GdFailure::BadDraw);
      b.vertex[c.unit].buffer = buffer;
      b.vertex[c.unit].offset = c.offset;
      return true;
    }
    case RecordedCommandType::BindIndexBuffer: {
      AdrenoA6xxGdBuffer* buffer = owned(buffers_, c.buffer);
      if (c.buffer && !buffer) [[unlikely]] return fail(GdFailure::BadDraw);
      b.index_buffer = buffer;
      b.index_offset = c.offset;
      b.index_type = c.index_type;
      return true;
    }
    case RecordedCommandType::PushConstants:
      if (!constants.try_subview(c.constants_offset, c.constants_size, &b.constants)) [[unlikely]] return fail(GdFailure::NotRecorded);
      return true;
    case RecordedCommandType::BindTexture: {
      AdrenoA6xxGdImage* image = owned(images_, c.image);
      if (c.unit >= kGdTextureUnits || !image || image->depth() || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      // A view selects levels and layers (kFeature2MipmappedLayers, not offered): the whole image is bound.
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
      return fail(GdFailure::Unsupported);
  }
}

namespace {
uint32_t dirt_of(RecordedCommandType type) {
  switch (type) {
    case RecordedCommandType::BindPipeline: return kDirtyPipeline;
    case RecordedCommandType::BindVertexBuffer: return kDirtyVertex;
    case RecordedCommandType::PushConstants: return kDirtyConstants;
    case RecordedCommandType::BindTexture: return kDirtyTextures;
    case RecordedCommandType::SetViewport:
    case RecordedCommandType::SetScissor: return kDirtyViewport;
    default: return 0;
  }
}
}  // namespace

bool AdrenoA6xxGraphicsDevice::begin_pass(Pass& p, const graphics::RenderPassBegin& pass, bool has_draws) {
  AdrenoA6xxGdImage* color = owned(images_, pass.color);
  if (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
  // Layers and levels other than the first belong to kFeature2LayeredTargets / kFeature2MipmappedLayers.
  for (uint32_t i = 0; i <= kGdColorTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  p.colors[0] = color;
  p.color_count = 1;
  for (uint32_t i = 0; i < kGdColorTargets - 1 && pass.extra_colors[i]; ++i) {
    AdrenoA6xxGdImage* extra = owned(images_, pass.extra_colors[i]);
    if (!extra || extra->depth() || !(extra->usage() & graphics::kImageColorAttachment) || extra->extent().width != color->extent().width ||
        extra->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    p.colors[p.color_count++] = extra;
  }
  if (pass.depth) {
    AdrenoA6xxGdImage* depth = owned(images_, pass.depth);
    if (!depth || !depth->depth() || depth->extent().width != color->extent().width || depth->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    p.depth = depth;
  }
  p.begin = pass;
  p.width = color->extent().width;
  p.height = color->extent().height;

  // GMEM bins (11.3) unless they cannot hold the attachments or sysmem rendering is asked for.
  p.gmem = false;
  if (rendering_ != GdRendering::Sysmem) {
    uint32_t cpp[kGdColorTargets];
    for (uint32_t i = 0; i < p.color_count; ++i) cpp[i] = 4;
    BinRequest r;
    r.width = p.width;
    r.height = p.height;
    r.color_cpp = ArrayView<const uint32_t>(cpp, p.color_count);
    r.depth_cpp = p.depth ? 4 : 0;
    r.stencil_cpp = p.depth && p.depth->stencil() ? 1 : 0;
    r.usable_gmem = gmem_usable_;
    r.has_draws = has_draws;
    const BinError e = bin_layout(device_.gmem, r, &p.bins);
    if (e == BinError::None) {
      p.gmem = true;
    } else if (e == BinError::BadRequest || rendering_ == GdRendering::Gmem) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
  }
  if (p.gmem && p.bins.binning) {
    p.vsc = vsc_;
    p.vsc.pipes = p.bins.pipes;
  }
  return true;
}

bool AdrenoA6xxGraphicsDevice::emit_pass_textures(Pass& p, Arena& a, const Bindings& b, uint64_t* textures, uint64_t* samplers) {
  const AdrenoA6xxGdPipeline& pipe = *b.pipeline;
  const uint64_t tex = a.reserve(kTextureTableBytes, 64);
  const uint64_t smp = tex == 0 ? 0 : a.reserve(kSamplerTableBytes, 64);
  if (smp == 0) [[unlikely]] return false;   // the arena is too small: built again in a larger one
  for (uint32_t unit = 0; unit < pipe.texture_count; ++unit) {
    const Bindings::Texture& t = b.textures[unit];
    if (!t.image || t.image->depth() || !(t.image->usage() & graphics::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
    for (uint32_t i = 0; i < p.color_count; ++i)
      if (t.image == p.colors[i]) [[unlikely]] return fail(GdFailure::BadPass);   // a pass may not sample an image it draws into
    const graphics::SamplerDesc& sd = t.sampler;
    // Address modes beyond repeat, clamp-to-edge and mirrored repeat belong to kFeatureAddressModes; comparisons to depth textures.
    const auto wrap = [](graphics::AddressMode m) -> int32_t {
      switch (m) {
        case graphics::AddressMode::Repeat: return kWrapRepeat;
        case graphics::AddressMode::ClampToEdge: return kWrapClampToEdge;
        case graphics::AddressMode::MirrorRepeat: return kWrapMirrorRepeat;
        default: return -1;
      }
    };
    const int32_t ws = wrap(sd.address_u), wt = wrap(sd.address_v);
    if (ws < 0 || wt < 0 || sd.unnormalized || sd.reduction != graphics::SamplerReduction::Weighted || sd.compare != graphics::CompareOp::Never ||
        sd.stencil || sd.custom_border || sd.max_anisotropy == 0 || sd.max_anisotropy > graphics::kMaxAnisotropy) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    Sampler s;
    const uint8_t min = sd.filter == graphics::Filter::Linear ? kFilterLinear : kFilterNearest;
    const uint8_t mag = graphics::magnification_filter(sd) == graphics::Filter::Linear ? kFilterLinear : kFilterNearest;
    s.min_filter = sd.max_anisotropy > 1 && min == kFilterLinear ? kFilterAniso : min;
    s.mag_filter = sd.max_anisotropy > 1 && mag == kFilterLinear ? kFilterAniso : mag;
    // The descriptor takes 1, 2, 4, 8 or 16: the largest power of two not above the request.
    s.max_anisotropy = static_cast<uint8_t>(1u << (31 - __builtin_clz(uint32_t{sd.max_anisotropy})));
    s.wrap_s = static_cast<uint8_t>(ws);
    s.wrap_t = static_cast<uint8_t>(wt);
    s.wrap_r = kWrapRepeat;
    // Levels: MipFilter::None reads level 0 alone; otherwise the LOD range is the sampler's within the image's levels.
    const int64_t last = int64_t{t.image->mip_levels() - 1} * 256;
    s.mip_linear_near = s.mip_linear_far = sd.mip_filter == graphics::MipFilter::Linear;
    s.min_lod = sd.mip_filter == graphics::MipFilter::None ? 0 : static_cast<uint16_t>(fixed8(sd.min_lod, 0, last));
    s.max_lod = sd.mip_filter == graphics::MipFilter::None ? 0 : static_cast<uint16_t>(fixed8(sd.max_lod, 0, last));
    if (s.max_lod < s.min_lod) s.max_lod = s.min_lod;
    s.lod_bias = static_cast<int16_t>(fixed8(sd.lod_bias, -4096, 4095));
    TextureView v;
    v.layout = &t.image->layout();
    v.iova = t.image->address();
    v.format = t.image->api_format();
    v.type = TextureType::Tex2D;
    v.level_count = sd.mip_filter == graphics::MipFilter::None ? 1 : t.image->mip_levels();
    ByteView tex_host = a.host(tex + uint64_t{unit} * kTextureDescriptorDwords * 4, kTextureDescriptorDwords * 4);
    ByteView smp_host = a.host(smp + uint64_t{unit} * kSamplerDescriptorDwords * 4, kSamplerDescriptorDwords * 4);
    uint32_t td[kTextureDescriptorDwords], sdw[kSamplerDescriptorDwords];
    if (texture_descriptor(*properties_, v, ArrayView<uint32_t>(td, kTextureDescriptorDwords)) != DescriptorError::None ||
        sampler_descriptor(s, ArrayView<uint32_t>(sdw, kSamplerDescriptorDwords)) != DescriptorError::None) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    if (!tex_host.copy_from(words_as_bytes(ArrayView<const uint32_t>(td, kTextureDescriptorDwords))) ||
        !smp_host.copy_from(words_as_bytes(ArrayView<const uint32_t>(sdw, kSamplerDescriptorDwords)))) [[unlikely]]
      return fail(GdFailure::OutOfMemory);
  }
  *textures = tex;
  *samplers = smp;
  return true;
}

bool AdrenoA6xxGraphicsDevice::draw(Pass& p, Arena& a, Bindings& b, const RecordedCommand& c) {
  if (!b.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA6xxGdPipeline& pipe = *b.pipeline;
  if (pipe.color_targets > p.color_count) [[unlikely]] return fail(GdFailure::BadPass);
  const auto refused = [&](StateStatus st) { return fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused); };
  const bool all = p.first_draw;
  const bool new_pipeline = all || p.emitted != &pipe || (p.dirty & kDirtyPipeline) != 0;
  StateGroupBinding groups[12];
  uint32_t n = 0;
  // One group body: built in body_, placed in the arena, bound to `ids`.
  const auto group = [&](std::initializer_list<StateGroup> ids, auto&& build) -> bool {
    body_.clear();
    adreno_cs::StreamWriter w(adreno_cs::Generation::A6xx, body_);
    const StateStatus st = build(w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    if (!w.ok()) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if (body_.count() == 0) {
      // Nothing to bind (constants of a stage with constlen 0): the group is disabled.
      for (StateGroup id : ids) groups[n++] = StateGroupBinding{id, 0, 0};
      return true;
    }
    if (body_.count() > adreno_cs::kDrawStateMaxDwords) [[unlikely]] return fail(GdFailure::StateRefused);
    const uint64_t address = a.put(body_.view());
    if (address == 0) [[unlikely]] return false;   // the arena is too small: built again in a larger one
    for (StateGroup id : ids) groups[n++] = StateGroupBinding{id, address, static_cast<uint32_t>(body_.count())};
    return true;
  };

  if (new_pipeline) {
    ProgramInfo info;
    const bool ok = group({StateGroup::Prog, StateGroup::ProgBinning}, [&](adreno_cs::StreamWriter& w) {
      ProgramInput in;
      in.isa = &isa_;
      in.vs = &pipe.vs.metadata();
      in.vs_code = pipe.vs.code_address();
      in.fs = &pipe.fs.metadata();
      in.fs_code = pipe.fs.code_address();
      in.fs_color0_writes_all = pipe.fs.color0_writes_all();
      in.color_targets = pipe.color_targets;
      in.attributes = ArrayView<const AttributeFetch>(pipe.attributes, pipe.attribute_count);
      return emit_program(in, w, &info);
    });
    if (!ok) [[unlikely]] return false;
    // Depth and stencil apply when the pass has a depth image (and the stencil test when it has a stencil plane).
    if (!group({StateGroup::Rasterizer}, [&](adreno_cs::StreamWriter& w) {
          RasterInput r = pipe.raster;
          if (!p.depth) r.depth_test = r.depth_write = false;
          if (!p.depth || !p.depth->stencil()) r.stencil = false;
          r.late_z = info.fs_late_z;
          return emit_raster(r, w);
        })) [[unlikely]]
      return false;
    if (!group({StateGroup::Blend}, [&](adreno_cs::StreamWriter& w) {
          BlendInput bl = pipe.blend;
          bl.targets = p.color_count;
          for (uint32_t i = pipe.color_targets; i < p.color_count; ++i) bl.target[i] = BlendTarget{false, 1, 0, 0, 1, 0, 0, 0};   // not written
          return emit_blend(bl, w);
        })) [[unlikely]]
      return false;
  }
  if (all) {
    // LRZ (11.6) is off: the device keeps no LRZ buffer, so neither GRAS nor RB uses one (status file).
    if (!group({StateGroup::Lrz}, [](adreno_cs::StreamWriter& w) {
          w.write_register(reg::gpu::kGrasLrzCntl, 0);
          w.write_register(reg::gpu::kRbLrzCntl, 0);
          return StateStatus::Ok;
        })) [[unlikely]]
      return false;
  }
  if (new_pipeline || (p.dirty & kDirtyViewport) != 0) {
    if (!group({StateGroup::Scissor}, [&](adreno_cs::StreamWriter& w) {
          graphics::Viewport v = b.viewport;
          if (!b.has_viewport) {
            v.x = v.y = 0;
            v.width = static_cast<float>(p.width);
            v.height = static_cast<float>(p.height);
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
          // The Z clamp is the depth range in increasing order: max - min is not below zero (its sign bit clear, or -0).
          const uint32_t range = f32_sub(bits(v.max_depth), bits(v.min_depth));
          const bool ordered = (range & 0x80000000u) == 0 || range == 0x80000000u;
          vi.z_min = ordered ? bits(v.min_depth) : bits(v.max_depth);
          vi.z_max = ordered ? bits(v.max_depth) : bits(v.min_depth);
          // The viewport's pixels inside the framebuffer.
          const int64_t w_max = int64_t{p.width} - 1, h_max = int64_t{p.height} - 1;
          const int64_t x0 = f32_to_int(bits(v.x), sf::Rounding::Down, 0, w_max + 1), y0 = f32_to_int(bits(v.y), sf::Rounding::Down, 0, h_max + 1);
          const int64_t x1 = f32_to_int(f32_add(bits(v.x), bits(v.width)), sf::Rounding::Up, 0, w_max + 1) - 1;
          const int64_t y1 = f32_to_int(f32_add(bits(v.y), bits(v.height)), sf::Rounding::Up, 0, h_max + 1) - 1;
          vi.viewport.empty = x0 > x1 || y0 > y1 || x0 > w_max || y0 > h_max;
          if (!vi.viewport.empty)
            vi.viewport = {static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y1), false};
          // The scissor inside the framebuffer.
          int64_t sx0 = 0, sy0 = 0, sx1 = w_max, sy1 = h_max;
          if (b.has_scissor) {
            sx0 = b.scissor.x < 0 ? 0 : b.scissor.x;
            sy0 = b.scissor.y < 0 ? 0 : b.scissor.y;
            sx1 = int64_t{b.scissor.x} + b.scissor.width - 1;
            sy1 = int64_t{b.scissor.y} + b.scissor.height - 1;
            sx1 = sx1 > w_max ? w_max : sx1;
            sy1 = sy1 > h_max ? h_max : sy1;
          }
          vi.scissor.empty = sx0 > sx1 || sy0 > sy1;
          if (!vi.scissor.empty)
            vi.scissor = {static_cast<uint32_t>(sx0), static_cast<uint32_t>(sy0), static_cast<uint32_t>(sx1), static_cast<uint32_t>(sy1), false};
          return emit_viewport(vi, w);
        })) [[unlikely]]
      return false;
  }
  if (new_pipeline || (p.dirty & kDirtyVertex) != 0) {
    // Every slot the pipeline reads must be bound.
    VertexBuffer vb[kGdVertexBuffers];
    uint32_t vb_count = 0;
    for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
      if ((pipe.slots_used >> slot & 1) == 0) continue;
      const Bindings::Vertex& v = b.vertex[slot];
      if (!v.buffer || v.offset >= v.buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
      const uint64_t size = v.buffer->size() - v.offset;
      vb[slot] = {v.buffer->address() + v.offset, size > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(size), pipe.strides[slot]};
      vb_count = slot + 1;
    }
    if (!group({StateGroup::Vbo}, [&](adreno_cs::StreamWriter& w) { return emit_vertex_buffers(ArrayView<const VertexBuffer>(vb, vb_count), w); }))
        [[unlikely]]
      return false;
  }
  if (pipe.texture_count != 0 && (new_pipeline || (p.dirty & kDirtyTextures) != 0)) {
    uint64_t textures = 0, samplers = 0;
    if (!emit_pass_textures(p, a, b, &textures, &samplers)) [[unlikely]] return false;
    if (!group({StateGroup::FsTex}, [&](adreno_cs::StreamWriter& w) { return emit_textures(textures, samplers, pipe.texture_count, w); })) [[unlikely]]
      return false;
    p.textures_bound = true;
  } else if (pipe.texture_count == 0 && p.textures_bound) {
    groups[n++] = StateGroupBinding{StateGroup::FsTex, 0, 0};
    p.textures_bound = false;
  }
  if (new_pipeline || (p.dirty & kDirtyConstants) != 0) {
    const uint64_t words = b.constants.size() / 4;
    List<uint32_t> constants(allocator_);
    if (!constants.resize(words)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    for (uint64_t i = 0; i < words; ++i) constants[i] = load32(b.constants, i * 4);
    const ArrayView<const uint32_t> view(constants.view());
    if (!group({StateGroup::Const}, [&](adreno_cs::StreamWriter& w) {
          StateStatus st = emit_constants(isa_, ir3::Stage::Vertex, pipe.vs.metadata().target[ir3::kTargetConstlen], view, w);
          if (st == StateStatus::Ok) st = emit_constants(isa_, ir3::Stage::Fragment, pipe.fs.metadata().target[ir3::kTargetConstlen], view, w);
          return st;
        })) [[unlikely]]
      return false;
  }

  adreno_cs::StreamWriter w(adreno_cs::Generation::A6xx, draws_);
  // A disabled group that was never bound in this pass needs no packet; drop those at the first draw.
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n; ++i)
    if (!(all && groups[i].dwords == 0)) groups[kept++] = groups[i];
  if (kept != 0) emit_draw_state(w, ArrayView<const StateGroupBinding>(groups, kept), kGdMaxDrawStates);
  p.state_groups += kept;

  DrawInput d;
  switch (b.topology) {
    case graphics::PrimitiveTopology::TriangleList: d.primitive = hw::kPrimTriList; break;
    case graphics::PrimitiveTopology::LineList: d.primitive = hw::kPrimLineList; break;
    case graphics::PrimitiveTopology::PointList: d.primitive = hw::kPrimPointList; break;
    default: return fail(GdFailure::Unsupported);   // patches and adjacency need stages this device does not offer
  }
  d.count = c.count;
  d.instances = c.instance_count;
  d.first_instance = c.first_instance;
  d.use_visibility = p.gmem && p.bins.binning;
  if (c.type == RecordedCommandType::DrawIndexed) {
    if (!b.index_buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = b.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const uint64_t start = b.index_offset + uint64_t{c.first} * size;
    if (start >= b.index_buffer->size() || (b.index_buffer->size() - start) / size < c.count) [[unlikely]] return fail(GdFailure::BadDraw);
    d.indexed = true;
    d.index_size = size == 4 ? hw::kIndexSize32 : hw::kIndexSize16;
    d.index_address = b.index_buffer->address() + start;
    const uint64_t max = (b.index_buffer->size() - start) / size;
    d.max_indices = max > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(max);
    d.vertex_offset = c.vertex_offset;
  } else {
    d.first_vertex = c.first;
  }
  const StateStatus st = emit_draw(d, w);
  if (st != StateStatus::Ok) [[unlikely]] return refused(st);
  if (!w.ok()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  p.emitted = &pipe;
  p.first_draw = false;
  p.dirty = 0;
  ++p.draws;
  return true;
}

namespace {

// The ResolveSurface of an image's level 0.
ResolveSurface resolve_surface(const SurfaceLayout& layout, uint64_t base, uint8_t format, uint8_t swap) {
  ResolveSurface s;
  s.format = format;
  s.swap = swap;
  s.tile_mode = layout.level[0].tile_mode;
  s.base = base;
  s.pitch = layout.level[0].pitch;
  s.array_pitch = layout.layer_size;
  return s;
}

}  // namespace

bool AdrenoA6xxGraphicsDevice::finish_pass(Pass& p, Arena& a) {
  using adreno_cs::StreamWriter;
  const auto writer_failed = [&](const StreamWriter& w) { return fail(w.error() == adreno_cs::WriterError::BadArgument ? GdFailure::StateRefused
                                                                                                                         : GdFailure::OutOfMemory); };
  // Places body_ (built by `build`) in the arena as an IB; an empty body gives no IB.
  const auto ib = [&](IbRef* out, auto&& build) -> bool {
    body_.clear();
    StreamWriter w(adreno_cs::Generation::A6xx, body_);
    build(w);
    if (!w.ok()) [[unlikely]] return writer_failed(w);
    *out = IbRef{};
    if (body_.count() == 0) return true;
    if (body_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return fail(GdFailure::StateRefused);
    const uint64_t address = a.put(body_.view());
    if (address == 0) [[unlikely]] return false;
    *out = IbRef{address, static_cast<uint32_t>(body_.count())};
    return true;
  };

  // The job's words: the time-stamp scratch, the visibility save area and the overflow word (zeroed by reserve()).
  p.scratch = a.reserve(16, 16);
  p.visibility = a.reserve(kVisibilityDwords * 4, 64);
  p.overflow_word = a.reserve(4, 4);
  if (p.scratch == 0 || p.visibility == 0 || p.overflow_word == 0) [[unlikely]] return false;
  if (p.gmem && p.bins.binning) {
    p.vsc_draw = a.reserve(p.vsc.draw_bytes(), 64);
    p.vsc_prim = p.vsc_draw == 0 ? 0 : a.reserve(p.vsc.prim_bytes(), 64);
    if (p.vsc_prim == 0) [[unlikely]] return false;
  }

  // The attachments in the formats the RB and the resolve event take.
  struct Target {
    const SurfaceLayout* layout;
    uint64_t base;
    FormatChoice system;   // the system surface's format and swap
    bool depth;
    uint32_t gmem_offset;
    bool clear;
    ChannelValues api;     // the clear value, R, G, B, A codes
  };
  Target targets[kGdColorTargets + 2];
  uint32_t count = 0;
  const graphics::Vec4& cc = p.begin.clear_color_value;
  for (uint32_t i = 0; i < p.color_count; ++i) {
    FormatContext context;
    context.tile_mode = p.colors[i]->layout().level[0].tile_mode;
    const Optional<FormatChoice> f = choose_format(*properties_, p.colors[i]->api_format(), FormatUse::Color, context);
    if (!f.has_value()) [[unlikely]] return fail(GdFailure::StateRefused);
    Target& t = targets[count++];
    t = Target{&p.colors[i]->layout(), p.colors[i]->address(), *f, false, p.gmem ? p.bins.buffer_offset[i] : 0, p.begin.clear_color, {}};
    t.api.value[0] = unorm8(cc.x);
    t.api.value[1] = unorm8(cc.y);
    t.api.value[2] = unorm8(cc.z);
    t.api.value[3] = unorm8(cc.w);
  }
  const uint32_t depth_index = count;
  if (p.depth) {
    Target& t = targets[count++];
    t = Target{&p.depth->layout(), p.depth->address(), FormatChoice{formats::fmt6::k32_FLOAT, formats::swap::kWZYX}, true,
               p.gmem ? p.bins.buffer_offset[p.bins.depth_buffer] : 0, p.begin.clear_depth, {}};
    t.api.value[0] = bits(p.begin.clear_depth_value);
    if (p.depth->stencil()) {
      Target& s = targets[count++];
      s = Target{&p.depth->stencil_layout(), p.depth->stencil_address(), FormatChoice{formats::fmt6::k8_UINT, formats::swap::kWZYX}, true,
                 p.gmem ? p.bins.buffer_offset[p.bins.stencil_buffer] : 0, p.begin.clear_stencil, {}};
      s.api.value[0] = p.begin.clear_stencil_value;
    }
  }

  // Step 4: the framebuffer registers.
  IbRef buffers;
  if (!ib(&buffers, [&](StreamWriter& w) {
        FramebufferInput fb;
        fb.gmem = p.gmem;
        fb.colors = p.color_count;
        for (uint32_t i = 0; i < p.color_count; ++i) {
          const Target& t = targets[i];
          FramebufferColor& c = fb.color[i];
          c.format = t.system.format;
          c.swap = t.system.swap;
          c.tile_mode = t.layout->level[0].tile_mode;
          c.base = t.base;
          c.pitch = t.layout->level[0].pitch;
          c.array_pitch = t.layout->layer_size;
          c.gmem_offset = t.gmem_offset;
        }
        if (p.depth) {
          const Target& t = targets[depth_index];
          fb.has_depth = true;
          fb.depth = FramebufferDepth{formats::depth::kDEPTH6_32, t.base, t.layout->level[0].pitch, t.layout->layer_size, t.gmem_offset};
          if (p.depth->stencil()) {
            const Target& s = targets[depth_index + 1];
            fb.has_stencil = true;
            fb.stencil = FramebufferStencil{s.base, s.layout->level[0].pitch, s.layout->layer_size, s.gmem_offset};
          }
        }
        emit_framebuffer(w, fb);
      })) [[unlikely]]
    return false;

  // The draw buffer.
  IbRef draws;
  if (draws_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return fail(GdFailure::StateRefused);
  if (draws_.count() != 0) {
    const uint64_t address = a.put(draws_.view());
    if (address == 0) [[unlikely]] return false;
    draws = IbRef{address, static_cast<uint32_t>(draws_.count())};
  } else {
    // A pass without draws still clears and stores: its draw IB is a no-op.
    body_.clear();
    StreamWriter w(adreno_cs::Generation::A6xx, body_);
    w.nop(1);
    if (!w.ok()) [[unlikely]] return writer_failed(w);
    const uint64_t address = a.put(body_.view());
    if (address == 0) [[unlikely]] return false;
    draws = IbRef{address, static_cast<uint32_t>(body_.count())};
  }

  const EventTarget scratch{p.scratch, 0};
  main_.clear();
  StreamWriter out(adreno_cs::Generation::A6xx, main_);
  if (p.gmem) {
    // 11.7: loads of what is not cleared, the clears, and every store.
    IbRef loads, clears, stores;
    const auto job = [&](const Target& t, ResolveType type) {
      ResolveJob j;
      j.type = type;
      j.system = resolve_surface(*t.layout, t.base, t.system.format, t.system.swap);
      j.format = t.system.format;
      j.gmem_offset = t.gmem_offset;
      j.width = p.width;
      j.height = p.height;
      j.depth = t.depth;
      return j;
    };
    if (!ib(&loads, [&](StreamWriter& w) {
          for (uint32_t i = 0; i < count; ++i)
            if (!targets[i].clear) emit_resolve(w, job(targets[i], ResolveType::Load));
        }) ||
        !ib(&clears, [&](StreamWriter& w) {
          for (uint32_t i = 0; i < count; ++i) {
            const Target& t = targets[i];
            if (!t.clear) continue;
            ResolveJob j = job(t, ResolveType::Clear);
            // The bin buffer's order is WZYX; one channel for the depth and stencil planes.
            const Optional<ChannelValues> v = resolve_clear_value(t.system.format, formats::swap::kWZYX, t.api);
            if (!v.has_value()) [[unlikely]] return w.reject(adreno_cs::WriterError::BadArgument);
            j.clear = *v;
            j.clear_mask = t.depth ? 0x1 : 0xf;
            emit_resolve(w, j);
          }
        }) ||
        !ib(&stores, [&](StreamWriter& w) {
          for (uint32_t i = 0; i < count; ++i) emit_resolve(w, job(targets[i], ResolveType::Store));
        })) [[unlikely]]
      return false;
    IbRef preamble;
    if (!ib(&preamble, [&](StreamWriter& w) {
          emit_bin_preamble(w, device_, false, IbRef{}, p.bins.binning ? p.visibility : 0);
        })) [[unlikely]]
      return false;
    GmemPass g;
    g.layout = &p.bins;
    g.area = RenderArea{0, 0, p.width, p.height};
    g.border_colors = border_.gpu_address;
    g.bin_preamble = preamble;
    g.buffers = buffers;
    g.rb_render_cntl = framebuffer_render_cntl();
    g.draws = draws;
    g.loads = ArrayView<const IbRef>(&loads, loads.present() ? 1 : 0);
    g.clears = clears;
    g.stores = ArrayView<const IbRef>(&stores, stores.present() ? 1 : 0);
    if (p.bins.binning) g.binning = BinningMemory{p.vsc, p.vsc_draw, p.vsc_prim, p.overflow_word, p.visibility};
    g.scratch = scratch;
    emit_gmem_pass(out, device_, g);
  } else {
    // Sysmem: the clears with the 2D engine (11.9), each attachment that is not loaded.
    IbRef clears;
    bool any_clear = false;
    for (uint32_t i = 0; i < count; ++i) any_clear |= targets[i].clear;
    if (any_clear && !ib(&clears, [&](StreamWriter& w) {
          emit_blit_prologue(w, device_, scratch);
          for (uint32_t i = 0; i < count; ++i) {
            const Target& t = targets[i];
            if (!t.clear) continue;
            BlitSurface s;
            FormatContext context;
            context.tile_mode = t.layout->level[0].tile_mode;
            context.depth_as_color = t.depth;
            s.format = t.system.format;
            s.swap = t.system.swap;
            if (!t.depth) {
              const Optional<FormatChoice> f = choose_format(*properties_, t.layout->format, FormatUse::TwoD, context);
              if (!f.has_value()) [[unlikely]] return w.reject(adreno_cs::WriterError::BadArgument);
              s.format = f->format;
              s.swap = f->swap;
            }
            s.tile_mode = t.layout->level[0].tile_mode;
            s.base = t.base;
            s.pitch = t.layout->level[0].pitch;
            emit_blit_fill(w, device_, s, BlitRect{0, 0, p.width, p.height}, t.api);
          }
        })) [[unlikely]]
      return false;
    SysmemPass s;
    s.area = RenderArea{0, 0, p.width, p.height};
    s.border_colors = border_.gpu_address;
    s.buffers = buffers;
    s.clears = clears;
    s.draws = draws;
    s.scratch = scratch;
    emit_sysmem_pass(out, device_, s);
  }
  if (!out.ok()) [[unlikely]] return writer_failed(out);
  if (main_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

bool AdrenoA6xxGraphicsDevice::build_pass(Pass& p, Arena& a, const graphics::RecordedCommands& list, uint64_t begin, uint64_t end,
                                          ConstByteView constants, Bindings& b) {
  bool has_draws = false;
  for (uint64_t k = begin + 1; k < end; ++k) {
    const RecordedCommandType t = list[k].type;
    has_draws |= t == RecordedCommandType::Draw || t == RecordedCommandType::DrawIndexed;
  }
  if (!begin_pass(p, list[begin].pass, has_draws)) [[unlikely]] return false;
  draws_.clear();
  for (uint64_t k = begin + 1; k < end; ++k) {
    const RecordedCommand c = list[k];
    if (c.type == RecordedCommandType::Draw || c.type == RecordedCommandType::DrawIndexed) {
      if (!draw(p, a, b, c)) [[unlikely]] return false;
      continue;
    }
    if (c.type == RecordedCommandType::BeginRenderPass) [[unlikely]] return fail(GdFailure::BadPass);   // passes do not nest
    if (c.type == RecordedCommandType::BindTexture) {
      for (uint32_t i = 0; i < p.color_count; ++i)
        if (c.image == p.colors[i]) [[unlikely]] return fail(GdFailure::BadPass);
    }
    if (!bind(b, c, constants)) [[unlikely]] return false;
    p.dirty |= dirt_of(c.type);
  }
  return finish_pass(p, a);
}

bool AdrenoA6xxGraphicsDevice::run_pass(const graphics::RecordedCommands& list, uint64_t begin, uint64_t end, ConstByteView constants, Bindings& b) {
  uint32_t vsc_retries = 0;
  for (;;) {
    Arena a;
    if (!allocate(arena_bytes_, &a.memory)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    Pass p;
    Bindings work = b;
    if (!build_pass(p, a, list, begin, end, constants, work)) [[unlikely]] {
      release(a.memory);
      if (a.overflow && failure_ == GdFailure::None && arena_bytes_ < kGdArenaMaxBytes) {
        arena_bytes_ *= 2;   // kept for later jobs, as the VSC pitches are
        continue;
      }
      return a.overflow ? fail(GdFailure::OutOfMemory) : false;
    }
    const uint64_t main = a.put(main_.view());
    if (main == 0) [[unlikely]] {
      release(a.memory);
      if (arena_bytes_ < kGdArenaMaxBytes) {
        arena_bytes_ *= 2;
        continue;
      }
      return fail(GdFailure::OutOfMemory);
    }
    queue_.clean(a.memory.host.first(a.used));
    if (!queue_.run(main, static_cast<uint32_t>(main_.count()))) [[unlikely]] {
      release(a.memory);
      return fail(GdFailure::JobFailed);
    }
    ++jobs_;
    for (uint32_t i = 0; i < p.color_count; ++i) p.colors[i]->invalidate();
    if (p.depth) p.depth->invalidate();
    // 11.5 step 5.9: an overflowing stream lost primitives of some bins. The pitch grows for later passes and this pass runs again.
    if (p.gmem && p.bins.binning) {
      const ByteView word = a.host(p.overflow_word, 4);
      queue_.invalidate(word);
      const Optional<adreno_cs::VscLayout> grown = vsc_layout_after_job(load32(word, 0), p.vsc);
      if (!grown.has_value()) [[unlikely]] {
        release(a.memory);
        return fail(GdFailure::JobFailed);
      }
      if (grown->draw_pitch != p.vsc.draw_pitch || grown->prim_pitch != p.vsc.prim_pitch) {
        vsc_.draw_pitch = grown->draw_pitch;
        vsc_.prim_pitch = grown->prim_pitch;
        release(a.memory);
        if (++vsc_retries > kGdVscRetries) [[unlikely]] return fail(GdFailure::JobFailed);
        continue;
      }
    }
    last_job_ = GdJobInfo{p.gmem, p.bins, p.gmem && p.bins.binning, vsc_retries, a.memory.host.size(), p.draws, p.state_groups};
    release(a.memory);
    b = work;
    return true;
  }
}

bool AdrenoA6xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA6xxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  Bindings b;
  const ConstByteView constants = recorder->constants();
  const graphics::RecordedCommands list = recorder->commands();
  for (uint64_t index = 0; index < list.count(); ++index) {
    const RecordedCommand c = list[index];
    if (c.type == RecordedCommandType::BeginRenderPass) {
      uint64_t end = index + 1;
      while (end < list.count() && list[end].type != RecordedCommandType::EndRenderPass) ++end;
      if (end == list.count()) [[unlikely]] return fail(GdFailure::BadPass);   // a pass that never ended is never run
      if (!run_pass(list, index, end, constants, b)) [[unlikely]] return false;
      index = end;
      continue;
    }
    if (c.type == RecordedCommandType::EndRenderPass) [[unlikely]] return fail(GdFailure::BadPass);
    if (c.type == RecordedCommandType::Draw || c.type == RecordedCommandType::DrawIndexed) [[unlikely]] return fail(GdFailure::BadDraw);
    if (!bind(b, c, constants)) [[unlikely]] return false;
  }
  return true;
}

bool AdrenoA6xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA6xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a6xx

#endif  // ADRENO_A6XX_GRAPHICS_DEVICE
