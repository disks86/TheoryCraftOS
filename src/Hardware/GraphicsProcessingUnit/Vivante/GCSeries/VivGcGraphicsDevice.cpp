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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGraphicsDevice.hpp"

#if defined(VIV_GC_GRAPHICS_DEVICE)

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcTileStatus.hpp"

namespace hardware::viv_gc {

using graphics::BlendFactor;
using graphics::BlendOp;
using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

constexpr uint32_t kScratchWords = kGdJobWords / 2;   // one draw's states (shader code in states, both uniform files) fit with room
constexpr uint32_t kJobEndWords = 16;                  // the closing flush
constexpr uint32_t kDescriptorBytes = kDescriptorWords * 4;
constexpr uint32_t kDescriptorPool = 256;              // HALTI5 descriptors one job can use
constexpr uint32_t kBpp = 4;                           // every image of this device: B8G8R8A8 or S8_UINT_Z24_UNORM

// A float's bit pattern (reading a float needs no floating-point arithmetic).
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

// round(clamp(f, 0, 1) x maximum) on bit patterns; NaN gives 0.
uint32_t unorm_from_bits(uint32_t f, uint32_t maximum) {
  if (f32::is_nan(f) || (f & f32::kSign) != 0 || f32::is_zero(f)) return 0;
  if (!f32::less(f, f32::kOne)) return maximum;
  const uint32_t scaled = f32::mul(f, f32::from_uint(maximum));
  // A finite value in [0, maximum]: its integer part rounded to nearest, ties to even.
  const uint32_t exponent = (scaled >> 23) & 0xFF;
  const uint64_t significand = (scaled & 0x7FFFFF) | (exponent ? 0x800000u : 0u);
  const int32_t shift = 150 - static_cast<int32_t>(exponent == 0 ? 1 : exponent);
  uint64_t value = 0;
  if (shift <= 0) {
    value = significand << static_cast<uint32_t>(-shift);
  } else if (shift < 64) {
    const uint64_t q = significand >> shift, rem = significand & ((uint64_t{1} << shift) - 1), half = uint64_t{1} << (shift - 1);
    value = q + uint64_t(rem > half || (rem == half && (q & 1) != 0));
  }
  return value > maximum ? maximum : static_cast<uint32_t>(value);
}

// IEEE binary16 of a binary32 bit pattern, rounded to nearest, ties to even.
uint16_t half_from_bits(uint32_t f) {
  const uint32_t sign = (f >> 16) & 0x8000, exponent = (f >> 23) & 0xFF;
  uint32_t mantissa = f & 0x7FFFFF;
  if (exponent == 0xFF) return static_cast<uint16_t>(sign | 0x7C00 | (mantissa ? 0x200 : 0));
  const int32_t he = static_cast<int32_t>(exponent) - 127 + 15;
  if (he >= 0x1F) return static_cast<uint16_t>(sign | 0x7C00);
  if (he <= 0) {
    if (he < -10) return static_cast<uint16_t>(sign);
    mantissa |= 0x800000;
    const uint32_t shift = static_cast<uint32_t>(14 - he);
    uint32_t h = mantissa >> shift;
    const uint32_t rem = mantissa & ((1u << shift) - 1), half = 1u << (shift - 1);
    h += uint32_t(rem > half || (rem == half && (h & 1) != 0));
    return static_cast<uint16_t>(sign | h);
  }
  uint32_t h = (static_cast<uint32_t>(he) << 10) | (mantissa >> 13);
  const uint32_t rem = mantissa & 0x1FFF;
  h += uint32_t(rem > 0x1000 || (rem == 0x1000 && (h & 1) != 0));   // (a carry into the exponent is the right rounding)
  return static_cast<uint16_t>(sign | h);
}

// The integer part of a non-negative float (truncated), saturated to `limit`; negative and NaN give 0.
uint32_t floor_to_uint(uint32_t f, uint32_t limit) {
  if (f32::is_nan(f) || (f & f32::kSign) != 0) return 0;
  const int32_t fixed = f32::to_fixed16(f);
  const uint32_t value = static_cast<uint32_t>(fixed) >> 16;
  return value > limit ? limit : value;
}
// The smallest integer at or above a non-negative float, saturated to `limit`.
uint32_t ceil_to_uint(uint32_t f, uint32_t limit) {
  if (f32::is_nan(f) || (f & f32::kSign) != 0) return 0;
  const int32_t fixed = f32::to_fixed16(f);
  const uint32_t value = (static_cast<uint32_t>(fixed) >> 16) + ((fixed & 0xFFFF) != 0 ? 1u : 0u);
  return value > limit ? limit : value;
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

constexpr uint8_t kBlendFactors[graphics::kBlendFactorCount] = {
    reg::kBlendFuncZero,          reg::kBlendFuncOne,
    reg::kBlendFuncSrcColor,      reg::kBlendFuncOneMinusSrcColor,
    reg::kBlendFuncSrcAlpha,      reg::kBlendFuncOneMinusSrcAlpha,
    reg::kBlendFuncDstColor,      reg::kBlendFuncOneMinusDstColor,
    reg::kBlendFuncDstAlpha,      reg::kBlendFuncOneMinusDstAlpha,
    reg::kBlendFuncSrcAlphaSaturate,
    reg::kBlendFuncConstantColor, reg::kBlendFuncOneMinusConstantColor,
    reg::kBlendFuncConstantAlpha, reg::kBlendFuncOneMinusConstantAlpha,
    0, 0, 0, 0,   // dual-source factors: refused by create_graphics_pipeline
};
constexpr uint8_t kBlendOps[5] = {reg::kBlendEqAdd, reg::kBlendEqSubtract, reg::kBlendEqReverseSubtract, reg::kBlendEqMin, reg::kBlendEqMax};

// A vertex format as an element of FE_DATA_TYPE; false for the formats the device does not fetch.
bool vertex_element_of(graphics::VertexFormat format, VivGcVertexElement* out) {
  using graphics::VertexType;
  const uint32_t components = graphics::vertex_format_components(format);
  out->components = static_cast<uint8_t>(components);
  out->normalize = VertexNormalize::Off;
  out->pure_integer = false;
  if (format == graphics::VertexFormat::Bgra8Unorm) {
    out->type = reg::kFeDataTypeUnsignedByteBgra;
    out->normalize = VertexNormalize::On;
    return true;
  }
  if (graphics::vertex_format_packed(format)) return false;
  switch (graphics::vertex_format_type(format)) {
    case VertexType::Float: out->type = reg::kFeDataTypeFloat; return true;
    case VertexType::Half: out->type = reg::kFeDataTypeHalfFloat; return true;
    case VertexType::Unorm8: out->type = reg::kFeDataTypeUnsignedByte; out->normalize = VertexNormalize::On; return true;
    case VertexType::Snorm8: out->type = reg::kFeDataTypeByte; out->normalize = VertexNormalize::On; return true;
    case VertexType::Unorm16: out->type = reg::kFeDataTypeUnsignedShort; out->normalize = VertexNormalize::On; return true;
    case VertexType::Snorm16: out->type = reg::kFeDataTypeShort; out->normalize = VertexNormalize::On; return true;
    default: return false;   // integer attributes: kFeatureVertexFormats is not offered
  }
}

bool wrap_of(graphics::AddressMode mode, TexWrap* out) {
  switch (mode) {
    case graphics::AddressMode::Repeat: *out = TexWrap::Repeat; return true;
    case graphics::AddressMode::ClampToEdge: *out = TexWrap::ClampToEdge; return true;
    case graphics::AddressMode::MirrorRepeat: *out = TexWrap::MirroredRepeat; return true;
    case graphics::AddressMode::ClampToBorder: *out = TexWrap::ClampToBorder; return true;
    default: return false;   // MirrorOnce: no TEXTURE_WRAPMODE for it
  }
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "job failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------

class VivGcGdBuffer final : public graphics::IBuffer {
 public:
  VivGcGdBuffer(VivGcGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~VivGcGdBuffer() { device_.release_mapped(memory_, address_); }
  [[nodiscard]] bool init() { return device_.allocate_mapped(size_, 64, &memory_, &address_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool) override {
    ByteView range;
    if (memory_.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else memory_.clean();
  }
  uint32_t address() const { return address_; }

 private:
  VivGcGraphicsDevice& device_;
  uint64_t size_;
  driver::DmaBuffer memory_;
  uint32_t address_ = 0;
};

class VivGcGdImage final : public graphics::IImage {
 public:
  VivGcGdImage(VivGcGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~VivGcGdImage() { device_.release_mapped(memory_, address_); }

  // Lays the image out for its use and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init(const VivGc3dCaps& caps, const LayoutCaps& layout_caps) {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.mip_levels != 1 || desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.stencil ||
        desc_.centre_samples) [[unlikely]]
      return false;
    const uint32_t usage = desc_.usage;
    const bool color_target = (usage & graphics::kImageColorAttachment) != 0, sampled = (usage & graphics::kImageSampled) != 0;
    if ((usage & graphics::kImageStorage) != 0) [[unlikely]] return false;
    if (desc_.format == Format::D32Float) {
      // Depth only: Depth32FAsS8Z24. Never sampled, presented or read by the CPU here (limits.sampled_depth is false).
      if ((usage & ~graphics::kImageDepthAttachment) != 0 || (usage & graphics::kImageDepthAttachment) == 0) [[unlikely]] return false;
      depth_ = true;
      format_ = kFormatS8UintZ24Unorm;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0) [[unlikely]] return false;
      format_ = kFormatB8g8r8a8Unorm;   // R8G8B8A8 is stored as B8G8R8A8: the CPU sees 0xAARRGGBB either way
    } else {
      return false;
    }
    ImageUse use;
    use.depth_stencil = depth_;
    use.rs_format = rs_format_of(caps, format_).has_value();
    use.blt_format = blt_format_of(caps, format_).has_value();
    use.bpp = kBpp;
    const bool sampler_only = !color_target && !depth_;
    Tiling tiling = choose_tiling(use, layout_caps);
    // On a core with two pixel pipes and no single-buffer mode the PE writes each half of a colour target through its own pipe, so a
    // render target takes the split form of its layout (as the depth buffer does in choose_tiling); the sampler cannot read that form.
    if (color_target && layout_caps.pixel_pipes == kSplitPipes && !layout_caps.single_buffer) {
      tiling = tiling == Tiling::SuperTiled ? Tiling::SplitSuperTiled : tiling == Tiling::Tiled ? Tiling::SplitTiled : tiling;
    }
    if (sampler_only) {
      // Only sampled: the first layout the sampler reads, tiled before super-tiled before linear.
      const Tiling order[] = {Tiling::Tiled, Tiling::SuperTiled, Tiling::Linear};
      bool found = false;
      for (const Tiling candidate : order) {
        const Halign halign = halign_code(candidate, layout_padding(candidate, layout_caps, true));
        if (sampler_reads_layout(caps, format_, candidate, halign)) {
          tiling = candidate;
          found = true;
          break;
        }
      }
      if (!found) [[unlikely]] return false;
    }
    ImageRequest request;
    request.width = w;
    request.height = h;
    request.bpp = kBpp;
    request.tiling = tiling;
    request.sampler_only = sampler_only;
    if (compute_layout(request, layout_caps, &layout_) != LayoutStatus::Done) [[unlikely]] return false;
    // A render target that is also a texture must be in a layout both the PE and the sampler take.
    if (sampled && !sampler_reads_layout(caps, format_, layout_.tiling, layout_.halign)) [[unlikely]] return false;
    if (!device_.allocate_mapped(layout_.size, 4096, &memory_, &address_)) [[unlikely]] return false;
    return true;
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }

  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth_ || out.size() < count) [[unlikely]] return false;
    memory_.invalidate();
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const Optional<uint64_t> at = texel_offset(x, y);
        if (!at) [[unlikely]] return false;
        out[uint64_t{y} * desc_.extent.width + x] = read_le32(bytes, *at);
      }
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth_ || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const Optional<uint64_t> at = texel_offset(x, y);
        if (!at) [[unlikely]] return false;
        write_le32(bytes, *at, pixels[uint64_t{y} * desc_.extent.width + x]);
      }
    }
    memory_.clean();
    return true;
  }

  bool depth() const { return depth_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t format_index() const { return format_; }
  uint32_t address() const { return address_; }
  const ImageLayout& layout() const { return layout_; }
  const LevelLayout& level() const { return layout_.levels[0]; }
  VivGcSurfaceDesc surface() const {
    VivGcSurfaceDesc s;
    s.format = format_;
    s.tiling = layout_.tiling;
    s.address = address_;
    s.stride = level().stride;
    s.padded_width = level().padded_width;
    s.padded_height = level().padded_height;
    s.bpp = kBpp;
    s.samples = 1;
    return s;
  }

 private:
  // The byte offset of a pixel in the memory (the split layouts' second half from the second pipe's base); empty when it lies outside.
  Optional<uint64_t> texel_offset(uint32_t x, uint32_t y) const {
    const SplitAddress a = texel_address(layout_.tiling, x, y, kBpp, level().stride);
    uint64_t offset = a.offset;
    if (a.pipe != 0) offset += level().layer_stride / kSplitPipes;
    if (offset > memory_.size() || memory_.size() - offset < kBpp) [[unlikely]] return {};
    return offset;
  }

  VivGcGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false;
  uint32_t format_ = 0;
  ImageLayout layout_;
  driver::DmaBuffer memory_;
  uint32_t address_ = 0;
};

class VivGcGdShaderModule final : public graphics::IShaderModule {
 public:
  VivGcGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage) : stage_(stage), binary_(allocator), words_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  // Compiles the TGSI text; the code as 32-bit words for the state functions.
  [[nodiscard]] gpu::ShaderError compile(const VivGcShaderBackend& backend, const char* tgsi) {
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = StringView(tgsi);
    gpu::ShaderOptions options;
    options.color_targets = 1;
    const gpu::ShaderError error = backend.compile(source, options, binary_);
    if (error != gpu::ShaderError::None) [[unlikely]] return error;
    const ConstByteView code = ConstByteView(binary_.code.view());
    if (code.size() % (kShaderInstructionWords * 4) != 0 || !words_.resize(code.size() / 4)) [[unlikely]] return gpu::ShaderError::OutOfMemory;
    for (uint64_t i = 0; i < words_.count(); ++i) words_[i] = read_le32(code, i * 4);
    return gpu::ShaderError::None;
  }
  const char* message() const { return binary_.message; }
  const gpu::ShaderMetadata& metadata() const { return binary_.metadata; }
  ArrayView<const gpu::ShaderUniform> uniforms() const { return ArrayView<const gpu::ShaderUniform>(binary_.uniforms.view()); }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_.view()); }

 private:
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
  List<uint32_t> words_;
};

class VivGcGdPipeline final : public graphics::IPipeline {
 public:
  explicit VivGcGdPipeline(const VivGcGdShaderModule& vs, const VivGcGdShaderModule& ps) : vs_(vs), ps_(ps) {}
  ~VivGcGdPipeline() {
    if (device_) device_->release_mapped(code_, code_address_);
  }
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  const VivGcGdShaderModule& vs_;
  const VivGcGdShaderModule& ps_;
  VivGcGraphicsDevice* device_ = nullptr;   // set once code_ is mapped
  VivGcShaderLink link;
  ShaderPlacement placement = ShaderPlacement::SeparateStates;
  driver::DmaBuffer code_;                  // memory placements: VS at 0, PS at ps_offset
  uint32_t code_address_ = 0, ps_offset = 0;
  VivGcVertexElement elements[kMaxVsInputs];
  uint32_t element_count = 0;
  uint32_t stride = 0;
  uint64_t attribute_end = 0;               // bytes of a vertex the attributes reach
  uint32_t texture_count = 0;
  VivGcRasterizer rasterizer;
  VivGcBlendTarget blend;
  VivGcBlendColor blend_color;
  uint8_t write_mask = 0xF;
  bool blend_reads_destination = false;
  bool depth_test = false, depth_write = false;
  CompareFunc depth_func = CompareFunc::LessEqual;
  bool early_z = true;
  bool vertex_instance_id = false;
  uint32_t id_register = 0;
};

// --- The device ----------------------------------------------------------------------------------------------------------------------

VivGcGraphicsDevice::VivGcGraphicsDevice(allocators::IAllocator& allocator, VivGcGpu& gpu, const VivGcShaderBackend& backend)
    : allocator_(allocator), gpu_(gpu), backend_(backend), caps_(backend.caps()), job_(allocator), scratch_(allocator), relocations_(allocator),
      buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

VivGcGraphicsDevice::~VivGcGraphicsDevice() {
  // The resources go before the memory of the device itself; every job finished inside its submit().
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_mapped(descriptors_, descriptors_address_);
  release_mapped(dummy_, dummy_address_);
}

bool VivGcGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!gpu_.started() || gpu_.vg_core() || !gpu_.identity().pipe_3d() || !backend_.ready()) [[unlikely]] return false;
  caps_ = backend_.caps();
  layout_caps_ = layout_caps(gpu_.identity());
  if (!job_.resize(kGdJobWords) || !scratch_.resize(kScratchWords) || !relocations_.reserve(1024)) [[unlikely]] return false;
  if (!allocate_mapped(4096, 4096, &dummy_, &dummy_address_)) [[unlikely]] return false;
  if (caps_.halti_at_least(5) && !allocate_mapped(uint64_t{kDescriptorPool} * kDescriptorBytes, 4096, &descriptors_, &descriptors_address_)) [[unlikely]] {
    // Unmap and free the dummy target again, so that a later initialize() does not free memory the core still maps.
    release_mapped(dummy_, dummy_address_);
    dummy_address_ = 0;
    return false;
  }
  ready_ = true;
  return true;
}

bool VivGcGraphicsDevice::allocate_mapped(uint64_t bytes, uint64_t alignment, driver::DmaBuffer* memory, uint32_t* gpu_address) {
  *gpu_address = 0;
  if (bytes == 0 || bytes > (uint64_t{1} << 31)) [[unlikely]] return false;
  const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};   // the MMU maps whole pages
  if (!memory->allocate(allocator_, rounded, alignment < 4096 ? 4096 : alignment)) [[unlikely]] return false;
  if (gpu_.map_buffer(memory->bus(), memory->size(), false, gpu_address) != MapStatus::Done) [[unlikely]] {
    memory->release();
    *gpu_address = 0;
    return false;
  }
  return true;
}

void VivGcGraphicsDevice::release_mapped(driver::DmaBuffer& memory, uint32_t gpu_address) {
  if (!memory.valid()) return;
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (gpu_address != 0) (void)gpu_.unmap_buffer(gpu_address, memory.size());
  memory.release();
}

graphics::DeviceInfo VivGcGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Vivante GC";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState;
  d.blend_constant = true;
  d.limits.vertex_attributes = caps_.vertex_elements < graphics::kMaxVertexAttributes ? caps_.vertex_elements : graphics::kMaxVertexAttributes;
  d.limits.varyings = caps_.max_varyings < graphics::kMaxVaryings ? caps_.max_varyings : graphics::kMaxVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = 1;
  d.limits.vertex_buffers = 1;
  return d;
}

uint32_t VivGcGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const VivGcGdBuffer* b = static_cast<const VivGcGdBuffer*>(buffer);
  return b && buffers_.contains(b) ? b->address() : 0;
}
uint32_t VivGcGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const VivGcGdImage* i = static_cast<const VivGcGdImage*>(image);
  return i && images_.contains(i) ? i->address() : 0;
}

graphics::IBuffer* VivGcGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  (void)usage;   // every buffer is GPU-readable memory in the core's address space
  if (!ready_ || size == 0) [[unlikely]] return nullptr;
  VivGcGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void VivGcGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  VivGcGdBuffer* b = static_cast<VivGcGdBuffer*>(buffer);
  if (b && buffers_.contains(b)) (void)buffers_.erase(b);
}

graphics::IImage* VivGcGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  VivGcGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init(caps_, layout_caps_)) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void VivGcGraphicsDevice::destroy_image(graphics::IImage* image) {
  VivGcGdImage* i = static_cast<VivGcGdImage*>(image);
  if (i && images_.contains(i)) (void)images_.erase(i);
}

graphics::IShaderModule* VivGcGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  VivGcGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(backend_, desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void VivGcGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  VivGcGdShaderModule* m = static_cast<VivGcGdShaderModule*>(module);
  if (m && modules_.contains(m)) (void)modules_.erase(m);
}

graphics::IPipeline* VivGcGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const VivGcGdShaderModule* vs = static_cast<const VivGcGdShaderModule*>(desc.vertex_shader);
  const VivGcGdShaderModule* ps = static_cast<const VivGcGdShaderModule*>(desc.fragment_shader);
  if (!vs || !ps || !modules_.contains(vs) || !modules_.contains(ps) || vs->stage() != graphics::ShaderStage::Vertex ||
      ps->stage() != graphics::ShaderStage::Fragment) [[unlikely]]
    return nullptr;
  // What the device does not offer (stages, targets, stencil, multisampling, stores, streams) is refused rather than ignored.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.color_target_count != 1 || desc.stencil.enable || desc.multisample ||
      desc.alpha_to_coverage || desc.vertex_stores || desc.fragment_stores || desc.attribute_count > graphics::kMaxVertexAttributes ||
      desc.texture_count > kGdTextureUnits) [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& vmd = vs->metadata();
  const gpu::ShaderMetadata& pmd = ps->metadata();
  if (vmd.samplers_used != 0 || (pmd.samplers_used & ~((1u << desc.texture_count) - 1)) != 0) [[unlikely]] return nullptr;
  const graphics::BlendState& b = desc.blend;
  if (b.custom && b.uses_dual_source()) [[unlikely]] return nullptr;

  VivGcGdPipeline* p = pipelines_.emplace(*vs, *ps);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> graphics::IPipeline* {
    (void)pipelines_.erase(p);
    return nullptr;
  };
  if (link_shader_interfaces(vmd, pmd, 1, &p->link) != ShaderLinkStatus::Ok) [[unlikely]] return refuse();
  const Optional<ShaderPlacement> placement = choose_shader_placement(caps_, p->link.vs.instructions, p->link.ps.instructions);
  if (!placement) [[unlikely]] return refuse();
  p->placement = *placement;
  if (!placement_in_states(p->placement)) {
    const uint64_t vs_bytes = vs->words().size() * 4, ps_bytes = ps->words().size() * 4;
    p->ps_offset = static_cast<uint32_t>((vs_bytes + kShaderCodeAlignment - 1) & ~uint64_t{kShaderCodeAlignment - 1});
    if (!allocate_mapped(p->ps_offset + ps_bytes, 4096, &p->code_, &p->code_address_)) [[unlikely]] return refuse();
    p->device_ = this;
    ByteView code = p->code_.view();
    for (uint64_t i = 0; i < vs->words().size(); ++i) write_le32(code, i * 4, vs->words()[i]);
    for (uint64_t i = 0; i < ps->words().size(); ++i) write_le32(code, p->ps_offset + i * 4, ps->words()[i]);
    p->code_.clean();
  }

  // Vertex elements in the order of the vertex shader's attribute inputs (IN[i] reads the attribute at location i).
  p->stride = desc.vertex_stride;
  for (uint32_t i = 0; i < vmd.input_count; ++i) {
    const gcn::TgsiSemantic semantic = vmd.inputs[i].semantic;
    if (semantic == gcn::TgsiSemantic::VertexId || semantic == gcn::TgsiSemantic::Instance) continue;
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot != 0 || attribute->per_instance || p->element_count >= kMaxVsInputs) [[unlikely]] return refuse();
    VivGcVertexElement& e = p->elements[p->element_count++];
    if (!vertex_element_of(attribute->format, &e) || attribute->offset > 0xFFFF) [[unlikely]] return refuse();
    e.stream = 0;
    e.offset = static_cast<uint16_t>(attribute->offset);
    const uint64_t end = uint64_t{attribute->offset} + graphics::vertex_format_bytes(attribute->format);
    p->attribute_end = end > p->attribute_end ? end : p->attribute_end;
  }
  if (p->element_count == 0) [[unlikely]] return refuse();   // the core fetches at least one attribute
  const uint32_t flags = vmd.target[shader_target::kFlags];
  p->vertex_instance_id = (flags & (shader_target::kFlagVertexId | shader_target::kFlagInstanceId)) != 0;
  p->id_register = vmd.target[shader_target::kIdRegister];
  p->texture_count = desc.texture_count;

  VivGcRasterizer& r = p->rasterizer;
  r.cull = desc.cull_mode == graphics::CullMode::None ? CullFace::None : desc.cull_mode == graphics::CullMode::Back ? CullFace::Back : CullFace::Front;
  // Gallium's front_ccw judges the winding with y up; the interface judges it on screen (y down): the opposite sense.
  r.front_ccw = desc.front_face == graphics::FrontFace::Clockwise;
  r.depth_bits = 24;

  if (b.custom) {
    p->blend.enable = b.enable;
    p->blend.src_rgb = kBlendFactors[static_cast<uint32_t>(b.src_color)];
    p->blend.dst_rgb = kBlendFactors[static_cast<uint32_t>(b.dst_color)];
    p->blend.src_alpha = kBlendFactors[static_cast<uint32_t>(b.src_alpha)];
    p->blend.dst_alpha = kBlendFactors[static_cast<uint32_t>(b.dst_alpha)];
    p->blend.eq_rgb = kBlendOps[static_cast<uint32_t>(b.color_op) % 5];
    p->blend.eq_alpha = kBlendOps[static_cast<uint32_t>(b.alpha_op) % 5];
    p->write_mask = b.write_mask & 0xF;
    const uint32_t c[4] = {bits_of(b.constant[0]), bits_of(b.constant[1]), bits_of(b.constant[2]), bits_of(b.constant[3])};
    p->blend_color = {static_cast<uint8_t>(unorm_from_bits(c[0], 255)), static_cast<uint8_t>(unorm_from_bits(c[1], 255)),
                      static_cast<uint8_t>(unorm_from_bits(c[2], 255)), static_cast<uint8_t>(unorm_from_bits(c[3], 255)),
                      half_from_bits(c[0]), half_from_bits(c[1]), half_from_bits(c[2]), half_from_bits(c[3])};
  } else if (desc.alpha_blend) {
    p->blend.enable = true;
    p->blend.src_rgb = p->blend.src_alpha = reg::kBlendFuncSrcAlpha;
    p->blend.dst_rgb = p->blend.dst_alpha = reg::kBlendFuncOneMinusSrcAlpha;
    p->blend.eq_rgb = p->blend.eq_alpha = reg::kBlendEqAdd;
  }
  auto reads_destination = [](uint8_t factor) {
    return factor == reg::kBlendFuncDstColor || factor == reg::kBlendFuncOneMinusDstColor || factor == reg::kBlendFuncDstAlpha ||
           factor == reg::kBlendFuncOneMinusDstAlpha || factor == reg::kBlendFuncSrcAlphaSaturate;
  };
  p->blend_reads_destination = p->write_mask != 0xF || (p->blend.enable && (p->blend.dst_rgb != reg::kBlendFuncZero ||
                                                                             p->blend.dst_alpha != reg::kBlendFuncZero ||
                                                                             reads_destination(p->blend.src_rgb) || reads_destination(p->blend.src_alpha)));
  // Depth: no test means no write (as Vulkan's depthWriteEnable only acts with the test).
  p->depth_test = desc.depth_test;
  p->depth_write = desc.depth_test && desc.depth_write;
  p->depth_func = static_cast<CompareFunc>(static_cast<uint32_t>(desc.depth_compare) & 7);   // CompareOp and the PE's order are the same
  p->early_z = !pmd.discards && !caps_.has(MesaFeature::NoEarlyZ);
  return p;
}
void VivGcGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  VivGcGdPipeline* p = static_cast<VivGcGdPipeline*>(pipeline);
  if (p && pipelines_.contains(p)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* VivGcGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void VivGcGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  VivGcGdCommands* r = static_cast<VivGcGdCommands*>(commands);
  if (r && recorders_.contains(r)) (void)recorders_.erase(r);
}

// --- Submission ----------------------------------------------------------------------------------------------------------------------

namespace {
namespace dirty {
constexpr uint32_t kPipeline = 1u << 0;
constexpr uint32_t kUniforms = 1u << 1;
constexpr uint32_t kTextures = 1u << 2;
constexpr uint32_t kViewport = 1u << 3;
constexpr uint32_t kVertices = 1u << 4;
constexpr uint32_t kAll = 0x1F;
}  // namespace dirty
}  // namespace

struct VivGcGraphicsDevice::DrawState {
  // Bound by the recording.
  const VivGcGdPipeline* pipeline = nullptr;
  VivGcGdBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  VivGcGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint32_t first_index = 0;   // of the indexed draw being emitted
  ConstByteView constants;
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  struct Texture {
    VivGcGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  // The pass.
  bool in_pass = false;
  VivGcGdImage* color = nullptr;
  VivGcGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  // The job being built.
  uint32_t words = 0;         // of job_
  uint32_t draws = 0;
  uint32_t descriptors = 0;   // of the HALTI5 pool
  uint32_t dirty = dirty::kAll;
};

// Appends `w`'s words to the job; false when they do not fit (with the closing flush).
bool VivGcGraphicsDevice::append(DrawState& s, const VivGcCommandWriter& w) {
  const uint32_t n = w.position();
  if (n > kGdJobWords - kJobEndWords || s.words > kGdJobWords - kJobEndWords - n) return false;
  ArrayView<uint32_t> job = job_.view();
  const ArrayView<uint32_t> words = w.written();
  for (uint32_t i = 0; i < n; ++i) job[s.words + i] = words[i];
  s.words += n;
  return true;
}

bool VivGcGraphicsDevice::start_job(DrawState& s, const graphics::RenderPassBegin* clears) {
  s.words = 0;
  s.draws = 0;
  s.descriptors = 0;
  s.dirty = dirty::kAll;
  VivGcCommandWriter w(scratch_.view());
  bool ok = emit_context_init(w, caps_) && emit_msaa(w, caps_, 1);
  // No tile status: this device keeps none, and the state left by another job may have one on.
  VivGcTsTarget none;
  const VivGcTsState ts{ArrayView<const VivGcTsTarget>(&none, 1), s.depth ? &none : nullptr, s.depth ? 24u : 0u};
  ok = ok && emit_tile_status(w, caps_, ts) && emit_state_change_flush(w, caps_, change::kAll);
  if (ok && clears) ok = emit_clears(w, s, *clears);
  if (!ok || !w.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!append(s, w)) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

bool VivGcGraphicsDevice::emit_clears(VivGcCommandWriter& w, const DrawState& s, const graphics::RenderPassBegin& pass) {
  const bool blt = caps_.has(MesaFeature::BltEngine);
  const bool color = pass.clear_color && s.color, depth = pass.clear_depth && s.depth;
  if (!color && !depth) return true;
  struct Clear {
    const VivGcGdImage* image;
    uint32_t value;
  } clears[2];
  uint32_t count = 0;
  if (color) {
    const graphics::Vec4 c = pass.clear_color_value;
    const uint32_t value = unorm_from_bits(bits_of(c.z), 255) | unorm_from_bits(bits_of(c.y), 255) << 8 | unorm_from_bits(bits_of(c.x), 255) << 16 |
                           unorm_from_bits(bits_of(c.w), 255) << 24;
    clears[count++] = {s.color, value};
  }
  if (depth) {
    // S8_UINT_Z24_UNORM: the depth in bits 31:8, the stencil in 7:0 (this device's depth images have no stencil plane to keep).
    const uint32_t value = unorm_from_bits(bits_of(pass.clear_depth_value), 0xFFFFFF) << 8 | pass.clear_stencil_value;
    clears[count++] = {s.depth, value};
  }
  if (blt) {
    if (!emit_blt_prepare(w, caps_)) [[unlikely]] return false;
    for (uint32_t i = 0; i < count; ++i) {
      const VivGcGdImage& image = *clears[i].image;
      const Optional<uint32_t> format = blt_format_of(caps_, image.format_index());
      if (!format) [[unlikely]] return false;
      VivGcBltClear c;
      c.dest.address = image.address();
      c.dest.tiling = image.layout().tiling;
      c.dest.stride = image.level().stride;
      c.dest.format = *format;
      c.dest.bpp = kBpp;
      c.width = image.level().width;
      c.height = image.level().height;
      c.value = uint64_t{clears[i].value} | uint64_t{clears[i].value} << 32;
      if (!emit_blt_clear(w, caps_, c)) [[unlikely]] return false;
    }
    return emit_blt_clear_finish(w, caps_, count == 2);
  }
  for (uint32_t i = 0; i < count; ++i) {
    const VivGcGdImage& image = *clears[i].image;
    VivGcRsClear c;
    c.address = image.address();
    c.tiling = image.layout().tiling;
    c.stride = image.level().stride;
    c.padded_width = image.level().padded_width;
    c.padded_height = image.level().padded_height;
    c.bpp = kBpp;
    c.value = uint64_t{clears[i].value} | uint64_t{clears[i].value} << 32;
    if (!emit_rs_clear(w, caps_, c)) [[unlikely]] return false;   // (it starts with the flush GC600 needs between two RS clears)
  }
  return true;
}

bool VivGcGraphicsDevice::finish_job(DrawState& s) {
  VivGcCommandWriter w(scratch_.view());
  if (!emit_flush_for_resolve(w) || !w.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  const uint32_t n = w.position();
  if (s.words > kGdJobWords - n) [[unlikely]] return fail(GdFailure::StateRefused);   // (kJobEndWords was kept free)
  ArrayView<uint32_t> job = job_.view();
  for (uint32_t i = 0; i < n; ++i) job[s.words + i] = w.written()[i];
  s.words += n;
  return run_job(job.first(s.words));
}

bool VivGcGraphicsDevice::run_job(ArrayView<const uint32_t> stream) {
  // MMUv1: the core checks the stream against the list of its address words (section 10 "Command validation").
  relocations_.clear();
  if (gpu_.identity().mmu == MmuVersion::V1) {
    uint64_t at = 0;
    while (at < stream.size()) {
      const uint32_t header = stream[at];
      const uint32_t length = user_command_words(header);
      if (length == 0 || length > stream.size() - at) [[unlikely]] return fail(GdFailure::StateRefused);
      if (cmd::opcode_of(header) == cmd::Opcode::LoadState) {
        const uint32_t count = (header >> 16) & 0x3FF, first = (header & 0xFFFF) * 4;
        for (uint32_t i = 0; i < count; ++i)
          if (is_address_state(first + i * 4) && !relocations_.push_back(static_cast<uint32_t>((at + 1 + i) * 4))) [[unlikely]]
            return fail(GdFailure::OutOfMemory);
      }
      at += length;
    }
  }
  VivGcJob job;
  job.stream = stream;
  job.relocation_offsets = ArrayView<const uint32_t>(relocations_.view());
  job.pipe = Pipe::ThreeD;
  uint64_t fence = 0;
  if (gpu_.submit(job, &fence) != SubmitStatus::Done) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (gpu_.wait(fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

// The states of one draw that changed since the last one of the job, then the draw.
bool VivGcGraphicsDevice::emit_draw_states(VivGcCommandWriter& w, DrawState& s, const VivGcDraw& draw) {
  const VivGcGdPipeline& p = *s.pipeline;
  // Every refusal is a state the core does not take (StateRefused, with its line); only a full descriptor pool returns false alone.
  auto refused = [this](uint32_t line = __builtin_LINE()) { return fail(GdFailure::StateRefused, line); };
  uint32_t changes = 0;
  if (s.dirty & dirty::kPipeline) changes |= change::kShader | change::kUniforms | change::kBlend | change::kDepthStencilAlpha;
  if (s.dirty & dirty::kUniforms) changes |= change::kUniforms;
  if ((s.dirty & dirty::kTextures) && p.texture_count != 0) changes |= change::kTexture | change::kSamplers;
  if (changes != 0 && !emit_state_change_flush(w, caps_, changes)) [[unlikely]] return refused();

  if (s.dirty & dirty::kPipeline) {
    const VivGcShaderCode vs{p.vs_.words(), p.code_address_};
    const VivGcShaderCode ps{p.ps_.words(), p.code_address_ ? p.code_address_ + p.ps_offset : 0};
    VivGcRasterizer rasterizer = p.rasterizer;
    rasterizer.depth_bits = s.depth ? 24 : 0;
    VivGcColorTarget color;
    if (s.color) {
      color.surface = s.color->surface();
      color.write_mask = p.write_mask;
      color.blend_reads_destination = p.blend_reads_destination;
    }
    VivGcSurfaceDesc depth;
    if (s.depth) depth = s.depth->surface();
    VivGcPixelState pixel;
    pixel.colors = s.color ? ArrayView<const VivGcColorTarget>(&color, 1) : ArrayView<const VivGcColorTarget>();
    pixel.depth = s.depth ? &depth : nullptr;
    pixel.dummy_address = dummy_address_;
    pixel.blend[0] = p.blend;
    pixel.blend_color = p.blend_color;
    pixel.zsa.depth_test = s.depth && p.depth_test;
    pixel.zsa.depth_write = s.depth && p.depth_write;
    pixel.zsa.depth_func = pixel.zsa.depth_test ? p.depth_func : CompareFunc::Always;
    pixel.zsa.early_z = p.early_z;
    if (!emit_shader_code(w, caps_, p.placement, vs, ps)) [[unlikely]] return refused();
    if (!emit_shader_link(w, caps_, p.placement, p.link.vs, ArrayView<const VivGcVarying>(p.link.varyings, p.link.varying_count), p.link.ps, false))
        [[unlikely]]
      return refused();
    if (!emit_rasterizer(w, caps_, rasterizer)) [[unlikely]] return refused();
    if (!emit_pixel_state(w, caps_, pixel)) [[unlikely]] return refused();
    if (!emit_vertex_elements(w, caps_, ArrayView<const VivGcVertexElement>(p.elements, p.element_count))) [[unlikely]] return refused();
    if (caps_.halti_at_least(5) && !emit_vertex_instance_id(w, caps_, p.vertex_instance_id, p.vertex_instance_id ? p.id_register : 0)) [[unlikely]]
      return refused();
  }

  if (s.dirty & (dirty::kPipeline | dirty::kUniforms)) {
    // The uniform files: the CONST rows from the push constants (0 past what was pushed), then the backend's literal rows.
    uint32_t vs_words[gpu::ShaderMetadata::kMaxUniforms], ps_words[gpu::ShaderMetadata::kMaxUniforms];
    auto fill = [&](ArrayView<const gpu::ShaderUniform> uniforms, uint32_t* out) -> bool {
      if (uniforms.size() > gpu::ShaderMetadata::kMaxUniforms) [[unlikely]] return false;
      for (uint64_t i = 0; i < uniforms.size(); ++i) {
        const gpu::ShaderUniform& u = uniforms[i];
        uint32_t value = u.bits;
        if (u.kind == gpu::ShaderUniform::Kind::Constant) {
          const uint64_t at = uint64_t{u.index} * 16 + uint64_t{u.component} * 4;
          value = at + 4 <= s.constants.size() ? read_le32(s.constants, at) : 0;
        }
        out[i] = value;
      }
      return true;
    };
    const ArrayView<const gpu::ShaderUniform> vu = p.vs_.uniforms(), pu = p.ps_.uniforms();
    if (!fill(vu, vs_words) || !fill(pu, ps_words)) [[unlikely]] return refused();
    if (!emit_uniforms(w, caps_, ArrayView<const uint32_t>(vs_words, vu.size()), ArrayView<const uint32_t>(ps_words, pu.size()))) [[unlikely]]
      return refused();
    if (!emit_shader_prefetch(w, caps_)) [[unlikely]] return refused();
  }

  if ((s.dirty & (dirty::kPipeline | dirty::kTextures)) && p.texture_count != 0) {
    if (!emit_textures(w, s)) [[unlikely]] return false;
  }

  if (s.dirty & (dirty::kPipeline | dirty::kViewport)) {
    // The viewport (the whole pass when none was set), as gallium's half-z scale and translate.
    uint32_t vx = f32::kZero, vy = f32::kZero, vw = f32::from_uint(s.width), vh = f32::from_uint(s.height);
    uint32_t zmin = f32::kZero, zmax = f32::kOne;
    if (!(bits_of(s.viewport.width) == 0 && bits_of(s.viewport.height) == 0)) {
      vx = bits_of(s.viewport.x), vy = bits_of(s.viewport.y), vw = bits_of(s.viewport.width), vh = bits_of(s.viewport.height);
      zmin = bits_of(s.viewport.min_depth), zmax = bits_of(s.viewport.max_depth);
    }
    VivGcViewport viewport;
    viewport.scale[0] = f32::scale(vw, -1);
    viewport.scale[1] = f32::scale(vh, -1);
    viewport.scale[2] = f32::sub(zmax, zmin);
    viewport.translate[0] = f32::add(vx, viewport.scale[0]);
    viewport.translate[1] = f32::add(vy, viewport.scale[1]);
    viewport.translate[2] = zmin;
    // The viewport's pixels inside the pass, and the scissor (the whole pass without one).
    VivGcRect32 rect{floor_to_uint(vx, s.width), floor_to_uint(vy, s.height), ceil_to_uint(f32::add(vx, vw), s.width),
                     ceil_to_uint(f32::add(vy, vh), s.height)};
    VivGcRect32 scissor{0, 0, s.width, s.height};
    if (s.has_scissor) {
      const int64_t x0 = s.scissor.x < 0 ? 0 : s.scissor.x, y0 = s.scissor.y < 0 ? 0 : s.scissor.y;
      const int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
      scissor.left = static_cast<uint32_t>(x0 > s.width ? s.width : x0);
      scissor.top = static_cast<uint32_t>(y0 > s.height ? s.height : y0);
      scissor.right = static_cast<uint32_t>(x1 < 0 ? 0 : x1 > s.width ? s.width : x1);
      scissor.bottom = static_cast<uint32_t>(y1 < 0 ? 0 : y1 > s.height ? s.height : y1);
    }
    if (!emit_viewport(w, viewport)) [[unlikely]] return refused();
    if (!emit_scissor(w, scissor, rect)) [[unlikely]] return refused();
  }

  if (s.dirty & (dirty::kPipeline | dirty::kVertices)) {
    const uint64_t address = uint64_t{s.vertex_buffer->address()} + s.vertex_offset;
    if (address > 0xFFFFFFFFu) [[unlikely]] return refused();
    const VivGcVertexStream stream{static_cast<uint32_t>(address), p.stride, 0};
    if (!emit_vertex_streams(w, caps_, ArrayView<const VivGcVertexStream>(&stream, 1))) [[unlikely]] return refused();
  }
  if (draw.indexed) {
    const uint64_t address = uint64_t{s.index_buffer->address()} + s.index_offset;
    if (address > 0xFFFFFFFFu) [[unlikely]] return refused();
    VivGcIndexBuffer indices;
    indices.address = static_cast<uint32_t>(address);
    indices.index_size = s.index_type == graphics::IndexType::Uint16 ? 2 : 4;
    indices.first_index = s.first_index;
    if (!emit_index_buffer(w, caps_, indices)) [[unlikely]] return refused();
  }
  if (!emit_vertex_reuse(w, caps_, draw.primitive)) [[unlikely]] return refused();
  if (!emit_draw(w, caps_, draw) || !w.ok()) [[unlikely]] return refused();
  return true;
}

bool VivGcGraphicsDevice::emit_textures(VivGcCommandWriter& w, DrawState& s) {
  const VivGcGdPipeline& p = *s.pipeline;
  const uint32_t base = p.ps_.metadata().target[shader_target::kSamplerBase];
  VivGcSamplerSlot slots[kGdTextureUnits];
  VivGcDescriptorSlot descriptors[kGdTextureUnits];
  for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
    const DrawState::Texture& t = s.textures[unit];
    if (!t.image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const VivGcGdImage& image = *t.image;
    VivGcSamplerState sampler;
    if (!wrap_of(t.sampler.address_u, &sampler.wrap_s) || !wrap_of(t.sampler.address_v, &sampler.wrap_t)) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    sampler.wrap_r = sampler.wrap_t;
    sampler.min = t.sampler.filter == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    sampler.mag = graphics::magnification_filter(t.sampler) == graphics::Filter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    sampler.mip = t.sampler.mip_filter == graphics::MipFilter::None ? TexFilter::None
                  : t.sampler.mip_filter == graphics::MipFilter::Linear ? TexFilter::Linear : TexFilter::Nearest;
    sampler.max_anisotropy = t.sampler.max_anisotropy == 0 ? 1 : t.sampler.max_anisotropy;
    if (sampler.max_anisotropy > 1 && sampler.min == TexFilter::Linear) sampler.min = sampler.mag = TexFilter::Anisotropic;
    sampler.lod_bias = bits_of(t.sampler.lod_bias);
    sampler.min_lod = bits_of(t.sampler.min_lod);
    sampler.max_lod = bits_of(t.sampler.max_lod);
    const uint32_t opaque = t.sampler.border == graphics::BorderColor::TransparentBlack ? f32::kZero : f32::kOne;
    const uint32_t white = t.sampler.border == graphics::BorderColor::OpaqueWhite ? f32::kOne : f32::kZero;
    sampler.border[0] = sampler.border[1] = sampler.border[2] = white;
    sampler.border[3] = opaque;
    if (t.sampler.custom_border)
      for (uint32_t c = 0; c < 4; ++c) sampler.border[c] = bits_of(t.sampler.border_rgba[c]);
    VivGcTextureView view;
    view.format = image.format_index();
    view.target = TexTarget::Tex2D;
    view.width = image.level().width;
    view.height = image.level().height;
    view.tiling = image.layout().tiling;
    view.halign = image.layout().halign;
    view.level_address[0] = image.address();
    view.stride = image.level().stride;
    view.layer_stride = static_cast<uint32_t>(image.level().layer_stride);
    if (!sampler_reads_layout(caps_, view.format, view.tiling, view.halign)) [[unlikely]] return fail(GdFailure::TextureRefused);
    if (caps_.halti_at_least(5)) {
      // The descriptor in the job's part of the pool (the slots of the pixel samplers start at PS_SAMPLER_BASE 0).
      if (s.descriptors >= kDescriptorPool) [[unlikely]] return false;
      const uint64_t at = uint64_t{s.descriptors++} * kDescriptorBytes;
      uint32_t words[kDescriptorWords] = {};
      if (build_descriptor(caps_, sampler, view, ArrayView<uint32_t>(words, kDescriptorWords)) != SamplerStatus::Done) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      ByteView memory = descriptors_.view();
      for (uint32_t i = 0; i < kDescriptorWords; ++i) write_le32(memory, at + i * 4, words[i]);
      ByteView written;
      if (memory.try_subview(at, kDescriptorBytes, &written)) driver::dma_clean(written);
      descriptors[unit].slot = unit + base;
      descriptors[unit].descriptor_address = descriptors_address_ + static_cast<uint32_t>(at);
      descriptors[unit].sampler = sampler;
      descriptors[unit].view = view;
    } else {
      slots[unit].slot = unit + base;
      slots[unit].active = true;
      if (compile_sampler_slot(caps_, sampler, view, &slots[unit].words) != SamplerStatus::Done) [[unlikely]] return fail(GdFailure::TextureRefused);
    }
  }
  const bool emitted = caps_.halti_at_least(5) ? emit_descriptor_slots(w, caps_, ArrayView<const VivGcDescriptorSlot>(descriptors, p.texture_count))
                                               : emit_sampler_slots(w, caps_, ArrayView<const VivGcSamplerSlot>(slots, p.texture_count));
  if (!emitted) [[unlikely]] return fail(GdFailure::TextureRefused);
  return true;
}

bool VivGcGraphicsDevice::draw(DrawState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline || !s.vertex_buffer) [[unlikely]] return fail(GdFailure::BadDraw);
  const bool indexed = c.type == RecordedCommandType::DrawIndexed;
  if (indexed && !s.index_buffer) [[unlikely]] return fail(GdFailure::BadDraw);
  VivGcDraw draw;
  switch (s.topology) {
    case PrimitiveTopology::TriangleList: draw.primitive = cmd::Primitive::Triangles; break;
    case PrimitiveTopology::LineList: draw.primitive = cmd::Primitive::Lines; break;
    case PrimitiveTopology::PointList: draw.primitive = cmd::Primitive::Points; break;
    default: return fail(GdFailure::BadDraw);
  }
  // kFeatureInstancing is not offered: more than one instance, or a first instance other than 0 (which the vertex shader would see), is
  // refused rather than drawn once. Nothing is drawn for no vertices or no instance.
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (c.count == 0 || c.instance_count == 0 || primitive_count(draw.primitive, c.count) == 0) return true;
  draw.indexed = indexed;
  draw.count = c.count;
  draw.instance_count = 1;
  const VivGcGdPipeline& p = *s.pipeline;
  const uint64_t vertex_bytes = s.vertex_buffer->size();
  if (indexed) {
    // The indices read lie in the index buffer (the vertices they name are the caller's to check: no robust access is offered).
    const uint64_t size = s.index_type == graphics::IndexType::Uint16 ? 2 : 4;
    const uint64_t end = s.index_offset + (uint64_t{c.first} + c.count) * size;
    if (s.index_offset % size != 0 || end > s.index_buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    draw.base_vertex = static_cast<uint32_t>(c.vertex_offset);   // added modulo 2^32, as the FE adds it
    s.first_index = c.first;
  } else {
    // The vertices read lie in the vertex buffer.
    const uint64_t last = uint64_t{c.first} + c.count - 1;
    if (s.vertex_offset > vertex_bytes || last > (vertex_bytes - s.vertex_offset) / (p.stride ? p.stride : 1) ||
        last * p.stride + p.attribute_end > vertex_bytes - s.vertex_offset) [[unlikely]]
      return fail(GdFailure::BadDraw);
    draw.first_vertex = c.first;
  }
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    VivGcCommandWriter w(scratch_.view());
    const uint32_t descriptors_before = s.descriptors;
    const GdFailure before = failure_;
    if (!emit_draw_states(w, s, draw)) {
      // A refused state ends the submit; a full descriptor pool ends the job (the draw goes into the next one).
      if (failure_ != before) [[unlikely]] return false;
      if (s.draws == 0) [[unlikely]] return fail(GdFailure::StateRefused);
      s.descriptors = descriptors_before;
    } else if (append(s, w)) {
      ++s.draws;
      s.dirty = 0;
      return true;
    } else if (s.draws == 0) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
    // The job is full: run it and start the next one, every state again.
    if (!finish_job(s) || !start_job(s, nullptr)) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);
}

bool VivGcGraphicsDevice::begin_pass(DrawState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  VivGcGdImage* color = static_cast<VivGcGdImage*>(pass.color);
  VivGcGdImage* depth = static_cast<VivGcGdImage*>(pass.depth);
  if ((color && (!images_.contains(color) || color->depth() || !(color->usage() & graphics::kImageColorAttachment))) ||
      (depth && (!images_.contains(depth) || !depth->depth())) || (!color && !depth) || pass.extra_colors[0] != nullptr) [[unlikely]]
    return fail(GdFailure::BadPass);
  const graphics::Extent2D size = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != size.width || depth->extent().height != size.height)) [[unlikely]] return fail(GdFailure::BadPass);
  // A texture bound in the pass must not be one of its targets.
  for (const DrawState::Texture& t : s.textures)
    if (t.image && (t.image == color || t.image == depth)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.width = size.width;
  s.height = size.height;
  return start_job(s, &pass);
}

bool VivGcGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  VivGcGdCommands* recorder = static_cast<VivGcGdCommands*>(commands);
  if (!ready_ || !recorder || !recorders_.contains(recorder) || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  const ConstByteView constants = recorder->constants();
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass:
        if (!begin_pass(s, c.pass)) [[unlikely]] return false;
        break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!finish_job(s)) [[unlikely]] return false;
        s.in_pass = false;
        s.color = s.depth = nullptr;
        break;
      case RecordedCommandType::BindPipeline: {
        const VivGcGdPipeline* p = static_cast<const VivGcGdPipeline*>(c.pipeline);
        if (!p || !pipelines_.contains(p)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        s.dirty |= dirty::kPipeline;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        VivGcGdBuffer* b = static_cast<VivGcGdBuffer*>(c.buffer);
        if (c.unit != 0 || (b && !buffers_.contains(b))) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex_buffer = b;
        s.vertex_offset = c.offset;
        s.dirty |= dirty::kVertices;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        VivGcGdBuffer* b = static_cast<VivGcGdBuffer*>(c.buffer);
        if (b && !buffers_.contains(b)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.index_buffer = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case RecordedCommandType::PushConstants:
        if (!constants.try_subview(c.constants_offset, c.constants_size, &s.constants)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.dirty |= dirty::kUniforms;
        break;
      case RecordedCommandType::BindTexture: {
        VivGcGdImage* image = static_cast<VivGcGdImage*>(c.image);
        if (c.unit >= kGdTextureUnits || !image || !images_.contains(image) || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        // A view is taken only when it is the whole image as a 2D texture (kFeature2MipmappedLayers is not offered).
        if (c.has_view && (c.texture_view.kind != graphics::TextureKind::Texture2D || c.texture_view.base_level != 0 ||
                           c.texture_view.level_count > 1 || c.texture_view.first_layer != 0 || c.texture_view.layer_count > 1)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        if (s.in_pass && (image == s.color || image == s.depth)) [[unlikely]] return fail(GdFailure::BadPass);
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        s.dirty |= dirty::kTextures;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.dirty |= dirty::kViewport;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        s.dirty |= dirty::kViewport;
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

bool VivGcGraphicsDevice::present(graphics::IImage* image) {
  VivGcGdImage* i = static_cast<VivGcGdImage*>(image);
  if (!display_ || !i || !images_.contains(i) || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::viv_gc

#endif  // VIV_GC_GRAPHICS_DEVICE
