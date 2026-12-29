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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGraphicsDevice.hpp"

#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxState.hpp"
#include "Utility/String.hpp"

namespace hardware::adreno_a8xx {

using graphics::Format;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
namespace sf = emulation::softfloat;
namespace ir3 = adreno_ir3;
namespace fmt6 = hw::a6xx_format;
namespace swp = hw::a3xx_color_swap;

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

// --- The format table ---------------------------------------------------------------------------------------------------------------------

namespace {
constexpr GdFormat kGdFormats[] = {
    {Format::B8G8R8A8Unorm, fmt6::kFmt6_8_8_8_8Unorm, swp::kWxyz, 4, true, false},   // B, G, R, A in memory
    {Format::R8G8B8A8Unorm, fmt6::kFmt6_8_8_8_8Unorm, swp::kWzyx, 4, true, false},   // R, G, B, A in memory
    {Format::D32Float, fmt6::kFmt6_32Float, swp::kWzyx, 4, false, true},
};
}  // namespace

const GdFormat* gd_format(Format format) {
  for (const GdFormat& f : kGdFormats)
    if (f.format == format) return &f;
  return nullptr;
}

// --- GPU memory of the 3D device --------------------------------------------------------------------------------------------------------

bool AdrenoA8xxGdMemory::allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out) {
  constexpr uint64_t kPage = 4096;
  *out = adreno_gmu::GpuBuffer{};
  if (bytes == 0 || bytes > UINT64_MAX - (kPage - 1)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  Block* block = blocks_.emplace();
  if (!block) [[unlikely]] return false;
  if (!block->memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] {
    (void)blocks_.erase(block);
    return false;
  }
  // The zeroes the allocation wrote must be in memory before the GPU can reach the buffer.
  block->memory.clean();
  uint64_t iova = 0;
  if (space_.map(block->memory.bus(), rounded, flags, &iova, kPage) != adreno_cs::VmStatus::Ok) [[unlikely]] {
    (void)blocks_.erase(block);
    return false;
  }
  block->gpu_address = iova;
  out->host = block->memory.view();
  out->gpu_address = iova;
  return true;
}

bool AdrenoA8xxGdMemory::allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) {
  if (privileged) [[unlikely]] {
    *out = adreno_gmu::GpuBuffer{};
    return false;
  }
  return allocate(bytes, 0, out);
}

void AdrenoA8xxGdMemory::release(const adreno_gmu::GpuBuffer& buffer) {
  if (buffer.gpu_address == 0) return;
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    Block* block = blocks_.element(cursor);
    if (block->gpu_address == buffer.gpu_address && block->memory.view().data() == buffer.host.data()) {
      (void)space_.unmap(block->gpu_address);   // flushes the TLB through the space's bank
      (void)blocks_.erase(block);
      return;
    }
  }
}

void AdrenoA8xxGdMemory::release_all() {
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) (void)space_.unmap(blocks_.element(cursor)->gpu_address);
  blocks_.clear();
}

// --- The queue of a running device ------------------------------------------------------------------------------------------------------

AdrenoA8xxDeviceQueue::AdrenoA8xxDeviceQueue(allocators::IAllocator& allocator, AdrenoA8xxDevice& device, uint64_t timeout_us)
    : allocator_(allocator), device_(device), timeout_us_(timeout_us) {}

AdrenoA8xxDeviceQueue::~AdrenoA8xxDeviceQueue() {
  memory_ = UniquePointer<AdrenoA8xxGdMemory>();
  if (space_) space_->set_tlb(nullptr);
  space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
}

bool AdrenoA8xxDeviceQueue::initialize() {
  if (memory_) return true;
  if (device_.state() != DeviceState::Running || !device_.tlb()) [[unlikely]] return false;
  space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(allocator_, allocator_, adreno_cs::SpaceKind::Process, device_.ias(),
                                                                device_.coherent_walk());
  if (!space_ || !space_->initialize()) [[unlikely]] {
    space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
    return false;
  }
  space_->set_tlb(device_.tlb());
  memory_ = UniquePointer<AdrenoA8xxGdMemory>::make(allocator_, allocator_, *space_);
  if (!memory_) [[unlikely]] {
    space_->set_tlb(nullptr);
    space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
    return false;
  }
  return true;
}

bool AdrenoA8xxDeviceQueue::run(uint64_t address, uint32_t dwords) {
  if (!memory_) [[unlikely]] return false;
  const adreno_cs::SubmitCmd cmd{address, dwords, adreno_cs::CmdType::Buffer};
  SubmitRequest request;
  request.ring = 0;
  request.context_seqno = kGdContextSeqno;
  request.has_pagetable = true;
  request.ttbr0 = space_->ttbr();
  request.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
  SubmitResult result = device_.submit(request);
  // Full is an ordinary outcome (eight submits of other users in flight): let the oldest retire and try again, within the job's time.
  for (uint64_t waited = 0; result.status == SubmitStatus::Full && waited < timeout_us_; waited += kWaitSliceUs) {
    driver::FenceTimeline* timeline = device_.timeline(0);
    const uint64_t oldest = timeline ? timeline->last_signalled() + 1 : 0;
    (void)device_.wait(0, oldest, kWaitSliceUs);
    result = device_.submit(request);
  }
  if (result.status != SubmitStatus::Ok) [[unlikely]] return false;
  return device_.wait(0, result.fence, timeout_us_) == driver::FenceStatus::Done;
}

// --- Helpers ----------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kHalf = 0x3f000000u, k255 = 0x437f0000u, k256 = 0x43800000u;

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
// The float clamped to [lo, hi] (a NaN becomes lo) and converted with `mode`.
int64_t f32_to_int_clamped(uint32_t value, int64_t lo, int64_t hi, sf::Rounding mode) {
  sf::Env env;
  env.mode = mode;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
int64_t f32_round_clamped(uint32_t value, int64_t lo, int64_t hi) { return f32_to_int_clamped(value, lo, hi, sf::Rounding::NearestEven); }
int64_t f32_floor_clamped(uint32_t value, int64_t lo, int64_t hi) { return f32_to_int_clamped(value, lo, hi, sf::Rounding::Down); }
int64_t f32_ceil_clamped(uint32_t value, int64_t lo, int64_t hi) { return f32_to_int_clamped(value, lo, hi, sf::Rounding::Up); }
// A colour channel as UNORM8: clamp to [0, 1], times 255, rounded.
uint32_t unorm8(float value) { return static_cast<uint32_t>(f32_round_clamped(f32_mul(bits(value), k255), 0, 255)); }
// A float as ufixed radix 8 in [0, max] (the sampler's 12-bit LOD fields), and the signed 13-bit bias.
uint32_t lod_fixed(float value, uint32_t max) { return static_cast<uint32_t>(f32_round_clamped(f32_mul(bits(value), k256), 0, max)); }
int32_t lod_bias_fixed(float value) { return static_cast<int32_t>(f32_round_clamped(f32_mul(bits(value), k256), -4096, 4095)); }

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

namespace cmp = hw::adreno_compare_func;
namespace sop = hw::adreno_stencil_op;
namespace bf = hw::adreno_rb_blend_factor;
namespace bop = hw::a3xx_rb_blend_opcode;
namespace prim = hw::pc_di_primtype;
namespace tex = hw::a6xx_tex_filter;
namespace clamp = hw::a6xx_tex_clamp;

constexpr uint8_t kCompare[8] = {cmp::kFuncNever, cmp::kFuncLess, cmp::kFuncEqual, cmp::kFuncLequal,
                                 cmp::kFuncGreater, cmp::kFuncNotequal, cmp::kFuncGequal, cmp::kFuncAlways};
uint8_t compare_of(graphics::CompareOp op) { return kCompare[static_cast<uint32_t>(op) & 7]; }
constexpr uint8_t kStencilOps[8] = {sop::kStencilKeep,      sop::kStencilZero,   sop::kStencilReplace,  sop::kStencilIncrClamp,
                                    sop::kStencilDecrClamp, sop::kStencilInvert, sop::kStencilIncrWrap, sop::kStencilDecrWrap};
uint8_t stencil_op_of(graphics::StencilOp op) { return kStencilOps[static_cast<uint32_t>(op) & 7]; }
// BlendFactor (Zero .. InvConstantAlpha; the Src1 ones are refused before) as adreno_rb_blend_factor.
constexpr uint8_t kFactors[graphics::kBlendFactorCount] = {
    bf::kFactorZero,           bf::kFactorOne,           bf::kFactorSrcColor,      bf::kFactorOneMinusSrcColor,      bf::kFactorSrcAlpha,
    bf::kFactorOneMinusSrcAlpha, bf::kFactorDstColor,    bf::kFactorOneMinusDstColor, bf::kFactorDstAlpha,           bf::kFactorOneMinusDstAlpha,
    bf::kFactorSrcAlphaSaturate, bf::kFactorConstantColor, bf::kFactorOneMinusConstantColor, bf::kFactorConstantAlpha,
    bf::kFactorOneMinusConstantAlpha, bf::kFactorSrc1Color, bf::kFactorOneMinusSrc1Color, bf::kFactorSrc1Alpha, bf::kFactorOneMinusSrc1Alpha};
uint8_t factor_of(graphics::BlendFactor f) { return kFactors[static_cast<uint32_t>(f) < graphics::kBlendFactorCount ? static_cast<uint32_t>(f) : 0]; }
constexpr uint8_t kBlendOps[5] = {bop::kBlendDstPlusSrc, bop::kBlendSrcMinusDst, bop::kBlendDstMinusSrc, bop::kBlendMinDstSrc, bop::kBlendMaxDstSrc};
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
  // Min and Max ignore the factors (keep them ONE so nothing depends on it).
  if (b.color_op == graphics::BlendOp::Min || b.color_op == graphics::BlendOp::Max) t.src_rgb = t.dst_rgb = bf::kFactorOne;
  if (b.alpha_op == graphics::BlendOp::Min || b.alpha_op == graphics::BlendOp::Max) t.src_alpha = t.dst_alpha = bf::kFactorOne;
  return t;
}

// The FMT6 vertex format of Float1 .. Float4 (kFeatureVertexFormats, the others, is not offered).
constexpr uint8_t kFloatFormats[4] = {fmt6::kFmt6_32Float, fmt6::kFmt6_32_32Float, fmt6::kFmt6_32_32_32Float, fmt6::kFmt6_32_32_32_32Float};

// The resolve's blit scissor covers the render area rounded up to 16 x 4 pixels (AdrenoA8xxPass, A6xx 11.7): a stored attachment gets the
// rows up to the next multiple of 4 written too.
constexpr uint32_t kStoreRowAlign = 4;

}  // namespace

// --- Resources --------------------------------------------------------------------------------------------------------------------------

class AdrenoA8xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA8xxGdBuffer(AdrenoA8xxGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AdrenoA8xxGdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.host.first(size_); }
  void unmap() override { device_.queue_.clean(memory_.host.first(size_)); }
  uint64_t address() const { return memory_.gpu_address; }

 private:
  AdrenoA8xxGraphicsDevice& device_;
  uint64_t size_;
  adreno_gmu::GpuBuffer memory_{};
};

class AdrenoA8xxGdImage final : public graphics::IImage {
 public:
  AdrenoA8xxGdImage(AdrenoA8xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA8xxGdImage() {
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
    format_ = gd_format(desc_.format);
    if (!format_) [[unlikely]] return false;
    SurfaceInput in;
    in.width = w;
    in.height = h;
    in.bytes_per_pixel = format_->cpp;
    in.levels = desc_.mip_levels;
    if (format_->depth) {
      // DEPTH6_32 with the separate S8 plane, both TILE6_3: drawn into, never sampled, presented or read by the CPU.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      stencil_ = desc_.stencil;
      in.depth_stencil = true;
    } else {
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
      // A stored colour attachment gets the rows up to a multiple of 4 written: with mip levels those rows would be level 1's.
      if ((usage & graphics::kImageColorAttachment) != 0 && desc_.mip_levels > 1 && h % kStoreRowAlign != 0) [[unlikely]] return false;
    }
    if (surface_layout(in, &layout_) != LayoutStatus::Ok) [[unlikely]] return false;
    if (!device_.allocate(layout_.size + slack(layout_), &memory_)) [[unlikely]] return false;
    if (stencil_) {
      in.bytes_per_pixel = 1;
      if (surface_layout(in, &stencil_layout_) != LayoutStatus::Ok || !device_.allocate(stencil_layout_.size + slack(stencil_layout_), &stencil_memory_))
          [[unlikely]]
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
    if (!format_->color || level >= desc_.mip_levels) [[unlikely]] return false;
    const SurfaceLevel& l = layout_.level[level];
    if (pixels.size() != uint64_t{l.width} * l.height) [[unlikely]] return false;
    const bool swap = format_->swap == swp::kWzyx;   // R first in memory: the CPU's 0xAARRGGBB has B first
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        uint64_t offset = 0;
        if (!linear_offset(layout_, level, x, y, &offset)) [[unlikely]] return false;
        const uint32_t v = pixels[uint64_t{y} * l.width + x];
        store32(memory_.host, offset, swap ? swap_red_blue(v) : v);
      }
    }
    device_.queue_.clean(memory_.host.subview(l.offset, l.size));
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (!format_->color || level >= desc_.mip_levels) [[unlikely]] return false;
    const SurfaceLevel& l = layout_.level[level];
    if (out.size() < uint64_t{l.width} * l.height) [[unlikely]] return false;
    device_.queue_.invalidate(memory_.host.subview(l.offset, l.size));
    const bool swap = format_->swap == swp::kWzyx;
    for (uint32_t y = 0; y < l.height; ++y) {
      for (uint32_t x = 0; x < l.width; ++x) {
        uint64_t offset = 0;
        if (!linear_offset(layout_, level, x, y, &offset)) [[unlikely]] return false;
        const uint32_t v = load32(memory_.host, offset);
        out[uint64_t{y} * l.width + x] = swap ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return format_->depth; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  const GdFormat& gd() const { return *format_; }
  uint64_t address() const { return memory_.gpu_address; }
  uint64_t stencil_address() const { return stencil_memory_.gpu_address; }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }

 private:
  // The rows a store writes past the surface (a single-level surface whose height is not a multiple of 4; TILE6_3 rows are aligned already).
  static uint64_t slack(const SurfaceLayout& l) {
    const uint32_t rows = (l.level[0].height + kStoreRowAlign - 1) / kStoreRowAlign * kStoreRowAlign;
    return rows > l.level[0].rows ? uint64_t{rows - l.level[0].rows} * l.level[0].pitch : 0;
  }

  AdrenoA8xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  const GdFormat* format_ = nullptr;
  bool stencil_ = false;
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

class AdrenoA8xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA8xxGdShaderModule(AdrenoA8xxGraphicsDevice& device, allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : device_(device), stage_(stage), text_(allocator), shader_(allocator) {}
  ~AdrenoA8xxGdShaderModule() { device_.release(shader_.code); }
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
    device_.queue_.clean(out->code.host.first(code.size()));
    return gpu::ShaderError::None;
  }
  const char* message() const { return shader_.binary.message; }
  const GdShader& shader() const { return shader_; }

 private:
  AdrenoA8xxGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  String text_;
  GdShader shader_;
};

class AdrenoA8xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA8xxGdPipeline(AdrenoA8xxGraphicsDevice& device, allocators::IAllocator& allocator, const AdrenoA8xxGdShaderModule& vs,
                       const AdrenoA8xxGdShaderModule& fs)
      : device_(device), vs_(vs), fs_module_(fs), own_fs_(allocator) {}
  ~AdrenoA8xxGdPipeline() { device_.release(own_fs_.code); }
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
  AdrenoA8xxGraphicsDevice& device_;
  const AdrenoA8xxGdShaderModule& vs_;
  const AdrenoA8xxGdShaderModule& fs_module_;
  GdShader own_fs_;
};

// --- The device -------------------------------------------------------------------------------------------------------------------------

AdrenoA8xxGraphicsDevice::AdrenoA8xxGraphicsDevice(allocators::IAllocator& allocator, uint32_t chip_id, uint32_t gmem_bytes, IAdrenoA8xxGdQueue& queue)
    : allocator_(allocator), chip_id_(chip_id), gmem_bytes_(gmem_bytes), queue_(queue), main_(allocator), draws_(allocator), buffers_(allocator),
      images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

AdrenoA8xxGraphicsDevice::~AdrenoA8xxGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
}

bool AdrenoA8xxGraphicsDevice::allocate(uint64_t bytes, adreno_gmu::GpuBuffer* out) {
  if (bytes == 0) [[unlikely]] return false;
  return queue_.memory().allocate_writable(bytes, false, out);
}

void AdrenoA8xxGraphicsDevice::release(adreno_gmu::GpuBuffer& buffer) {
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (buffer.gpu_address != 0) queue_.memory().release(buffer);
  buffer = adreno_gmu::GpuBuffer{};
}

bool AdrenoA8xxGraphicsDevice::initialize() {
  if (ready_) return true;
  device_ = user_device(chip_id_);
  const Optional<ir3::ChipInfo> isa = ir3::identify_chip(chip_id_);
  if (!device_ || !isa.has_value() || gmem_bytes_ == 0 || gmem_cache_layout(*device_, gmem_bytes_, true, &caches_) != LayoutStatus::Ok) [[unlikely]]
    return false;
  isa_ = *isa;
  backend_ = make_a8xx_shader_backend(allocator_, chip_id_);
  if (!backend_ || !main_.reserve(kGdMainIbDwords / 4)) [[unlikely]] {
    backend_ = UniquePointer<ir3::AdrenoIr3ShaderBackend>();
    return false;
  }
  ready_ = true;
  return true;
}

graphics::DeviceInfo AdrenoA8xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 8xx";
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

uint64_t AdrenoA8xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA8xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AdrenoA8xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA8xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AdrenoA8xxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AdrenoA8xxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}
const SurfaceLayout* AdrenoA8xxGraphicsDevice::layout(const graphics::IImage* image) const {
  const AdrenoA8xxGdImage* i = owned(images_, image);
  return i ? &i->layout() : nullptr;
}

graphics::IBuffer* AdrenoA8xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA8xxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA8xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA8xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA8xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA8xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA8xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA8xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA8xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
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
  AdrenoA8xxGdShaderModule* module = modules_.emplace(*this, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA8xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA8xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA8xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA8xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA8xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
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
  // Attributes (Float1 .. Float4) first, so a refusal needs no clean-up.
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    if (static_cast<uint32_t>(a.format) > static_cast<uint32_t>(graphics::VertexFormat::Float4) || a.slot >= kGdVertexBuffers ||
        a.location >= graphics::kMaxVertexAttributes || a.offset > 0xfff) [[unlikely]]
      return nullptr;
  }

  AdrenoA8xxGdPipeline* p = pipelines_.emplace(*this, allocator_, *vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  p->color_targets = desc.color_target_count;
  if (p->color_targets > 1 && !p->compile_targets()) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    AttributeFetch& f = p->attributes[p->attribute_count++];
    f.input = static_cast<uint8_t>(a.location);
    f.buffer = a.slot;
    f.offset = static_cast<uint16_t>(a.offset);
    f.format = kFloatFormats[static_cast<uint32_t>(a.format)];
    f.swap = swp::kWzyx;
    f.instanced = a.per_instance;
    // A step rate of 0 (every instance reads the first element) is the largest the field holds.
    f.step_rate = a.per_instance ? (a.step_rate == 0 ? 0xffffffffu : a.step_rate) : 1;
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
      t.src_rgb = t.src_alpha = bf::kFactorSrcAlpha;
      t.dst_rgb = t.dst_alpha = bf::kFactorOneMinusSrcAlpha;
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
void AdrenoA8xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA8xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA8xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA8xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA8xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission -------------------------------------------------------------------------------------------------------------------------

struct AdrenoA8xxGraphicsDevice::PassState {
  bool in_pass = false;
  AdrenoA8xxGdImage* colors[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AdrenoA8xxGdImage* depth = nullptr;
  graphics::RenderPassBegin pass;
  uint32_t width = 0, height = 0;
  const AdrenoA8xxGdPipeline* pipeline = nullptr;
  const AdrenoA8xxGdPipeline* emitted = nullptr;   // the pipeline whose state the draw buffer holds
  ProgramInfo program;                             // of `emitted`
  struct Vertex {
    AdrenoA8xxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  AdrenoA8xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  bool constants_dirty = true;
  struct Texture {
    AdrenoA8xxGdImage* image = nullptr;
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
constexpr uint64_t kTextureDescriptorBytes = desc::memobj::kDwords * 4, kSamplerDescriptorBytes = desc::samp::kDwords * 4;
// Per draw that samples: 16 texture descriptors (64-byte aligned) and 16 samplers (16-byte aligned).
constexpr uint64_t kDescriptorSetBytes = uint64_t{kGdTextureUnits} * kTextureDescriptorBytes + uint64_t{kGdTextureUnits} * kSamplerDescriptorBytes;
static_assert(kTextureDescriptorBytes == 64 && kSamplerDescriptorBytes == 16 && kDescriptorSetBytes % 64 == 0);

// Address modes beyond repeat, clamp-to-edge and mirrored repeat belong to kFeatureAddressModes. -1: not offered.
int32_t wrap_of(graphics::AddressMode m) {
  switch (m) {
    case graphics::AddressMode::Repeat: return clamp::kA6xxTexRepeat;
    case graphics::AddressMode::ClampToEdge: return clamp::kA6xxTexClampToEdge;
    case graphics::AddressMode::MirrorRepeat: return clamp::kA6xxTexMirrorRepeat;
    default: return -1;
  }
}
}  // namespace

bool AdrenoA8xxGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass, uint32_t textured_draws) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  AdrenoA8xxGdImage* color = owned(images_, pass.color);
  if (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
  s.colors[0] = color;
  s.color_count = 1;
  for (uint32_t i = 0; i < kGdColorTargets - 1 && pass.extra_colors[i]; ++i) {
    AdrenoA8xxGdImage* extra = owned(images_, pass.extra_colors[i]);
    if (!extra || extra->depth() || !(extra->usage() & graphics::kImageColorAttachment) || extra->extent().width != color->extent().width ||
        extra->extent().height != color->extent().height) [[unlikely]]
      return fail(GdFailure::BadPass);
    s.colors[s.color_count++] = extra;
  }
  s.depth = nullptr;
  if (pass.depth) {
    AdrenoA8xxGdImage* depth = owned(images_, pass.depth);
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

bool AdrenoA8xxGraphicsDevice::emit_textures(PassState& s) {
  const AdrenoA8xxGdPipeline& p = *s.pipeline;
  const uint64_t base = s.descriptors_used;
  if (s.descriptors.gpu_address == 0 || kDescriptorSetBytes > s.descriptors.host.size() - base) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint64_t samplers = base + uint64_t{kGdTextureUnits} * kTextureDescriptorBytes;
  for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
    const PassState::Texture& t = s.textures[unit];
    if (!t.image || !t.image->gd().color || !(t.image->usage() & graphics::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& sd = t.sampler;
    const int32_t ws = wrap_of(sd.address_u), wt = wrap_of(sd.address_v);
    if (ws < 0 || wt < 0 || sd.unnormalized || sd.reduction != graphics::SamplerReduction::Weighted) [[unlikely]] return fail(GdFailure::TextureRefused);
    const SurfaceLayout& l = t.image->layout();
    TextureDesc td;
    td.base = t.image->address();
    td.type = hw::a6xx_tex_type::kA6xxTex2d;
    td.width = l.level[0].width;
    td.height = l.level[0].height;
    td.format = t.image->gd().fmt6;
    td.swap = t.image->gd().swap;
    td.tile_mode = l.tile_mode;
    td.pitch = l.level[0].pitch;
    td.pitch_align_log2 = l.pitch_align_log2();
    td.mip_levels = l.levels - 1;   // MIPLVLS holds the levels after the first
    SamplerDesc smp;
    uint32_t aniso = 0;
    for (uint32_t a = sd.max_anisotropy; a > 1 && aniso < 4; a >>= 1) ++aniso;   // a6xx_tex_aniso: log2 of 1 .. 16
    const auto filter = [aniso](graphics::Filter f) -> uint32_t {
      if (f != graphics::Filter::Linear) return tex::kA6xxTexNearest;
      return aniso != 0 ? tex::kA6xxTexAniso : tex::kA6xxTexLinear;
    };
    smp.min = filter(sd.filter);
    smp.mag = filter(graphics::magnification_filter(sd));
    smp.aniso = aniso;
    smp.wrap_s = static_cast<uint32_t>(ws);
    smp.wrap_t = static_cast<uint32_t>(wt);
    smp.wrap_r = clamp::kA6xxTexRepeat;
    // Levels: none uses level 0 alone (MIPMAPING_DIS); the max LOD is the last level (or the sampler's, when lower).
    const uint32_t last = (t.image->mip_levels() - 1) * 256;
    const bool mips = sd.mip_filter != graphics::MipFilter::None;
    smp.mipmapping_disabled = !mips;
    smp.mip_filter_linear_near = sd.mip_filter == graphics::MipFilter::Linear;
    smp.min_lod = mips ? lod_fixed(sd.min_lod, last) : 0;
    smp.max_lod = mips ? lod_fixed(sd.max_lod, last) : 0;
    if (smp.max_lod < smp.min_lod) smp.max_lod = smp.min_lod;
    smp.lod_bias = lod_bias_fixed(sd.lod_bias);
    uint32_t tex_words[desc::memobj::kDwords] = {};
    uint32_t smp_words[desc::samp::kDwords] = {};
    if (build_texture(td, tex_words) != DescStatus::Ok || build_sampler(smp, smp_words) != DescStatus::Ok) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    if (!s.descriptors.host.subview(base + uint64_t{unit} * kTextureDescriptorBytes, kTextureDescriptorBytes)
             .copy_from(words_as_bytes(ArrayView<const uint32_t>(tex_words, desc::memobj::kDwords))) ||
        !s.descriptors.host.subview(samplers + uint64_t{unit} * kSamplerDescriptorBytes, kSamplerDescriptorBytes)
             .copy_from(words_as_bytes(ArrayView<const uint32_t>(smp_words, desc::samp::kDwords)))) [[unlikely]]
      return fail(GdFailure::OutOfMemory);
  }
  queue_.clean(s.descriptors.host.subview(base, kDescriptorSetBytes));
  s.descriptors_used += kDescriptorSetBytes;
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, draws_);
  const StateStatus st = adreno_a8xx::emit_textures(s.descriptors.gpu_address + base, s.descriptors.gpu_address + samplers, p.texture_count, w);
  if (st != StateStatus::Ok) [[unlikely]] return fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  return true;
}

bool AdrenoA8xxGraphicsDevice::draw(PassState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA8xxGdPipeline& p = *s.pipeline;
  if (p.color_targets > s.color_count) [[unlikely]] return fail(GdFailure::BadPass);
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, draws_);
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
    StateStatus st = emit_program(in, w, &s.program);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    // Depth and stencil apply when the pass has a depth image (and the stencil test when it has a stencil plane).
    RasterInput r = p.raster;
    r.late_z = s.program.fs_late_z;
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
    // The Z clamp is [min, max] in ascending order (a viewport may give max < min).
    const bool depth_ordered = (f32_sub(bits(v.max_depth), bits(v.min_depth)) >> 31) == 0;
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
    st = emit_constants(isa_, ir3::Stage::Vertex, s.program.vs_constlen, view, w);
    if (st == StateStatus::Ok) st = emit_constants(isa_, ir3::Stage::Fragment, s.program.fs_constlen, view, w);
    if (st != StateStatus::Ok) [[unlikely]] return refused(st);
    s.constants_dirty = false;
  }
  DrawInput d;
  switch (s.topology) {
    case graphics::PrimitiveTopology::TriangleList: d.primitive = prim::kDiPtTrilist; break;
    case graphics::PrimitiveTopology::LineList: d.primitive = prim::kDiPtLinelist; break;
    case graphics::PrimitiveTopology::PointList: d.primitive = prim::kDiPtPointlist; break;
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
    d.index_size = size == 4 ? hw::a4xx_index_size::kIndex4Size_32Bit : hw::a4xx_index_size::kIndex4Size_16Bit;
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

bool AdrenoA8xxGraphicsDevice::run_pass(PassState& s) {
  // The attachments' bins (A6xx 11.3 with the device's tile limits): colours of 4 bytes, the depth of 4, the stencil plane of 1.
  GmemInput gi;
  gi.width = s.width;
  gi.height = s.height;
  gi.usable_bytes = caches_.free_bytes;
  for (uint32_t i = 0; i < s.color_count; ++i) gi.buffer_cpp[gi.buffers++] = 4;
  if (s.depth) gi.buffer_cpp[gi.buffers++] = 4;
  if (s.depth && s.depth->stencil()) gi.buffer_cpp[gi.buffers++] = 1;
  GmemLayout g;

  // The draw buffer (IB2) and the main buffer (IB1) in memory of their own for this job.
  adreno_gmu::GpuBuffer draws{}, main{};
  const auto done = [&](bool ok) {
    release(draws);
    release(main);
    release(s.descriptors);
    return ok;
  };
  if (gmem_layout(*device_, gi, &g) != LayoutStatus::Ok) [[unlikely]] return done(fail(GdFailure::StateRefused));

  // The pass's attachments: colours cleared or loaded, everything stored.
  PassInput p;
  p.device = device_;
  p.gmem_bytes = gmem_bytes_;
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
    a.tile_mode = l.tile_mode;
    a.address = address;
    a.pitch = l.level[0].pitch;
    a.array_pitch = static_cast<uint32_t>(l.level[0].size);
    a.clear = clear;
    a.load = !clear;
    a.clear_value[0] = value;
    return a;
  };
  for (uint32_t i = 0; i < s.color_count; ++i) {
    const GdFormat& f = s.colors[i]->gd();
    p.color[i] = attachment(s.colors[i]->layout(), s.colors[i]->address(), f.fmt6, f.swap, s.pass.clear_color, clear_rgba);
  }
  if (s.depth) {
    p.depth = attachment(s.depth->layout(), s.depth->address(), fmt6::kFmt6_32Float, swp::kWzyx, s.pass.clear_depth, bits(s.pass.clear_depth_value));
    if (s.depth->stencil())
      p.stencil = attachment(s.depth->stencil_layout(), s.depth->stencil_address(), fmt6::kFmt6_8Uint, swp::kWzyx, s.pass.clear_stencil,
                             s.pass.clear_stencil_value);
  }

  if (draws_.count() != 0) {
    if (draws_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return done(fail(GdFailure::StateRefused));
    if (!allocate(draws_.count() * 4, &draws) || !draws.host.first(draws_.count() * 4).copy_from(words_as_bytes(draws_.view()))) [[unlikely]]
      return done(fail(GdFailure::OutOfMemory));
    queue_.clean(draws.host.first(draws_.count() * 4));
    p.draws = draws.gpu_address;
    p.draw_dwords = static_cast<uint32_t>(draws_.count());
  }
  main_.clear();
  adreno_cs::StreamWriter w(adreno_cs::Generation::A8xx, main_);
  emit_stream_start(w);
  const StateStatus st = emit_render_pass(p, w);
  if (st != StateStatus::Ok) [[unlikely]] return done(fail(st == StateStatus::Writer ? GdFailure::OutOfMemory : GdFailure::StateRefused));
  if (!w.ok()) [[unlikely]] return done(fail(GdFailure::OutOfMemory));
  if (main_.count() > adreno_cs::kMaxIbDwords) [[unlikely]] return done(fail(GdFailure::StateRefused));
  if (!allocate(main_.count() * 4, &main) || !main.host.first(main_.count() * 4).copy_from(words_as_bytes(main_.view()))) [[unlikely]]
    return done(fail(GdFailure::OutOfMemory));
  queue_.clean(main.host.first(main_.count() * 4));
  if (!queue_.run(main.gpu_address, static_cast<uint32_t>(main_.count()))) [[unlikely]] return done(fail(GdFailure::JobFailed));
  ++jobs_;
  last_bins_ = g;
  return done(true);
}

bool AdrenoA8xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA8xxGdCommands* recorder = owned(recorders_, commands);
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
        const AdrenoA8xxGdPipeline* bound = s.pipeline;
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
        const AdrenoA8xxGdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] return done_submit(s, fail(GdFailure::BadDraw));
        s.pipeline = p;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        AdrenoA8xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] return done_submit(s, fail(GdFailure::BadDraw));
        s.vertex[c.unit].buffer = b;
        s.vertex[c.unit].offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        AdrenoA8xxGdBuffer* b = owned(buffers_, c.buffer);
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
        AdrenoA8xxGdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !image->gd().color || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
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

bool AdrenoA8xxGraphicsDevice::done_submit(PassState& s, bool ok) {
  release(s.descriptors);
  return ok;
}

bool AdrenoA8xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA8xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || !i->gd().color) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a8xx

#endif  // ADRENO_A8XX_GRAPHICS_DEVICE
