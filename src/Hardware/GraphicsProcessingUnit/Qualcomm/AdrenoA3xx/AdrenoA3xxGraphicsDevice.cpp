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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGraphicsDevice.hpp"

#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxTexture.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
namespace sf = emulation::softfloat;
namespace g = graphics;

namespace {

constexpr uint32_t kFloatHalf = 0x3f000000;
constexpr uint32_t kContext = 1;   // the context the device's jobs run in (AdrenoA3xxGpu::submit)

// The internal shaders (TGSI): AdrenoA3xxGmem's blit programs and the clears.
enum Internal : uint32_t { kSolidVs, kSolidFs, kBlitVs, kBlitFs, kDepthFs, kClearFs1 };
constexpr const char* kSolidVsText = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kSolidFsText = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 0.0, 0.0, 0.0, 1.0 }\n0: MOV OUT[0], IMM[0]\n1: END\n";
constexpr const char* kBlitVsText =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
constexpr const char* kBlitFsText = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                                    "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
constexpr const char* kDepthFsText = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
                                     "DCL TEMP[0]\n0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MOV OUT[0].z, TEMP[0].xxxx\n2: END\n";
constexpr const char* kClearFsText[kGdColorTargets] = {
    "FRAG\nDCL OUT[0], COLOR[0]\nDCL CONST[0]\n0: MOV OUT[0], CONST[0]\n1: END\n",
    "FRAG\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL CONST[0]\n0: MOV OUT[0], CONST[0]\n1: MOV OUT[1], CONST[0]\n2: END\n",
    "FRAG\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL CONST[0]\n0: MOV OUT[0], CONST[0]\n1: MOV OUT[1], CONST[0]\n"
    "2: MOV OUT[2], CONST[0]\n3: END\n",
    "FRAG\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL OUT[3], COLOR[3]\nDCL CONST[0]\n0: MOV OUT[0], CONST[0]\n"
    "1: MOV OUT[1], CONST[0]\n2: MOV OUT[2], CONST[0]\n3: MOV OUT[3], CONST[0]\n4: END\n",
};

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

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers) ---
uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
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
uint32_t f_from(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}

adreno_ir3::ChipInfo ir3_chip(const ChipConfig& chip) {
  // A305B reports GPU id 0 (1.1): its instruction set is the A305's.
  const uint32_t id = chip.valid() && chip.info->gpu_id != 0 ? chip.info->gpu_id : 305;
  const Optional<adreno_ir3::ChipInfo> info = adreno_ir3::identify_gpu_id(id);
  return info.has_value() ? info.value() : adreno_ir3::ChipInfo();
}

// The A3xx format of an interface image format (Format::Count: not one this device keeps).
Format image_format(g::Format f) {
  switch (f) {
    case g::Format::B8G8R8A8Unorm: return Format::B8g8r8a8Unorm;
    case g::Format::R8G8B8A8Unorm: return Format::R8g8b8a8Unorm;
    case g::Format::D32Float: return Format::Z32Float;
    default: return Format::Count;
  }
}

// The four float formats of a vertex attribute (kFeatureVertexFormats is not offered).
Format vertex_format(g::VertexFormat f) {
  switch (f) {
    case g::VertexFormat::Float1: return Format::R32Float;
    case g::VertexFormat::Float2: return Format::R32g32Float;
    case g::VertexFormat::Float3: return Format::R32g32b32Float;
    case g::VertexFormat::Float4: return Format::R32g32b32a32Float;
    default: return Format::Count;
  }
}

// adreno_rb_blend_factor of an interface factor; false for the dual-source ones (kFeature2DualSourceBlend is not offered).
bool blend_factor(g::BlendFactor f, uint32_t* out) {
  namespace bf = enums::adreno_rb_blend_factor;
  static constexpr uint8_t kFactors[] = {bf::kFactorZero, bf::kFactorOne, bf::kFactorSrcColor, bf::kFactorOneMinusSrcColor, bf::kFactorSrcAlpha,
                                         bf::kFactorOneMinusSrcAlpha, bf::kFactorDstColor, bf::kFactorOneMinusDstColor, bf::kFactorDstAlpha,
                                         bf::kFactorOneMinusDstAlpha, bf::kFactorSrcAlphaSaturate, bf::kFactorConstantColor,
                                         bf::kFactorOneMinusConstantColor, bf::kFactorConstantAlpha, bf::kFactorOneMinusConstantAlpha};
  const uint32_t index = static_cast<uint32_t>(f);
  if (index >= sizeof(kFactors)) [[unlikely]] return false;
  *out = kFactors[index];
  return true;
}
// a3xx_rb_blend_opcode: Add, Subtract (src - dst), ReverseSubtract (dst - src), Min, Max.
bool wrap_mode(g::AddressMode m, Wrap* out) {
  if (m != g::AddressMode::Repeat && m != g::AddressMode::ClampToEdge) [[unlikely]] return false;   // the others need kFeatureAddressModes
  *out = m == g::AddressMode::Repeat ? Wrap::Repeat : Wrap::ClampToEdge;
  return true;
}
bool nonzero(float value) { return (bits_of(value) & 0x7fffffffu) != 0; }

uint32_t blend_opcode(g::BlendOp op) {
  namespace bo = enums::a3xx_rb_blend_opcode;
  static constexpr uint8_t kOps[] = {bo::kBlendDstPlusSrc, bo::kBlendSrcMinusDst, bo::kBlendDstMinusSrc, bo::kBlendMinDstSrc, bo::kBlendMaxDstSrc};
  const uint32_t index = static_cast<uint32_t>(op);
  return index < sizeof(kOps) ? kOps[index] : bo::kBlendDstPlusSrc;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused", "too large",
                                           "out of memory", "submit refused", "job failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------

class AdrenoA3xxGdBuffer final : public g::IBuffer {
 public:
  AdrenoA3xxGdBuffer(allocators::IAllocator& allocator, uint64_t size) : allocator_(allocator), size_(size) {}
  [[nodiscard]] bool init() { return size_ <= 0xffffffffull && memory_.allocate(allocator_, size_, GpuObject::VertexBuffer) == GpuBuffer::Error::None; }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  uint32_t gpu_address() const { return memory_.gpu_address(); }

 private:
  allocators::IAllocator& allocator_;
  uint64_t size_;
  GpuBuffer memory_;
};

class AdrenoA3xxGdImage final : public g::IImage {
 public:
  AdrenoA3xxGdImage(allocators::IAllocator& allocator, const g::ImageDesc& desc) : allocator_(allocator), desc_(desc), format_(image_format(desc.format)) {}

  [[nodiscard]] bool init() {
    const g::ImageDesc& d = desc_;
    if (format_ == Format::Count || d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension ||
        d.extent.height > kGdMaxDimension || d.samples != 1 || d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 ||
        d.stencil || d.centre_samples) [[unlikely]]
      return false;
    if (depth()) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // no depth textures (kFeature2DepthTextures is not offered)
    } else if ((d.usage & ~uint32_t{g::kImageColorAttachment | g::kImagePresent | g::kImageSampled}) != 0 || d.usage == 0) [[unlikely]] {
      return false;
    }
    SurfaceDesc s;
    s.type = SurfaceType::Tex2D;
    s.width = d.extent.width;
    s.height = d.extent.height;
    s.cpp = format_row(format_)->bytes;
    if (compute_layout(s, &layout_) != LayoutError::None) [[unlikely]] return false;
    return memory_.allocate(allocator_, layout_.total_bytes, GpuObject::Texture) == GpuBuffer::Error::None;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || out.size() < count) [[unlikely]] return false;
    memory_.invalidate();
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load(row, x));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) store(row, x, to_argb(pixels[uint64_t{y} * desc_.extent.width + x]));
    }
    memory_.clean();
    return true;
  }

  bool depth() const { return format_ == Format::Z32Float; }
  uint32_t usage() const { return desc_.usage; }
  Format a3xx_format() const { return format_; }
  uint32_t gpu_address() const { return memory_.gpu_address(); }
  uint32_t pitch() const { return layout_.levels[0].pitch; }
  const SurfaceLayout& layout() const { return layout_; }
  GmemSurface surface() const {
    GmemSurface s;
    s.format = format_;
    s.address = gpu_address();
    s.pitch = pitch();
    s.tiled = false;
    return s;
  }
  void invalidate() { memory_.invalidate(); }

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (format_ == Format::B8g8r8a8Unorm) return word;
    return (word & 0xff00ff00u) | (word >> 16 & 0xffu) | (word & 0xffu) << 16;
  }
  static uint32_t load(ByteView row, uint32_t x) {
    return uint32_t{row[4 * x]} | uint32_t{row[4 * x + 1]} << 8 | uint32_t{row[4 * x + 2]} << 16 | uint32_t{row[4 * x + 3]} << 24;
  }
  static void store(ByteView row, uint32_t x, uint32_t word) {
    for (uint32_t k = 0; k < 4; ++k) row[4 * x + k] = static_cast<uint8_t>(word >> (8 * k));
  }

  allocators::IAllocator& allocator_;
  g::ImageDesc desc_;
  Format format_;
  SurfaceLayout layout_;
  GpuBuffer memory_;
};

class AdrenoA3xxGdShaderModule final : public g::IShaderModule {
 public:
  explicit AdrenoA3xxGdShaderModule(g::ShaderStage stage) : stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  GpuBuffer code;
  gpu::ShaderMetadata metadata;
  ShaderInfo info;

 private:
  g::ShaderStage stage_;
};

// A vertex shader input the pipeline feeds: where it comes from and how the fetch decodes it.
struct GdInput {
  uint8_t slot = 0;
  uint8_t regid = 0;
  uint8_t mask = 0;
  uint8_t vfd_format = 0;
  uint32_t offset = 0;        // in the vertex
  uint32_t element_bytes = 0;
  uint32_t stride = 0;
};

class AdrenoA3xxGdPipeline final : public g::IPipeline {
 public:
  const AdrenoA3xxGdShaderModule* vs = nullptr;
  const AdrenoA3xxGdShaderModule* fs = nullptr;
  GdInput inputs[g::kMaxVertexAttributes];
  uint32_t input_count = 0;
  uint32_t texture_count = 0;
  uint32_t color_targets = 1;
  RasterState raster;
  DepthStencilState dsa;
  BlendState blend;
};

// --- the device --------------------------------------------------------------------------------------------------------------------------

struct AdrenoA3xxGraphicsDevice::DrawState {
  const AdrenoA3xxGdPipeline* pipeline = nullptr;
  const AdrenoA3xxGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const AdrenoA3xxGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  AdrenoA3xxGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct AdrenoA3xxGraphicsDevice::Pass {
  AdrenoA3xxGdImage* colour[kGdColorTargets] = {};
  AdrenoA3xxGdImage* depth = nullptr;
  uint32_t colour_count = 0;
  uint32_t width = 0, height = 0;
  GmemFramebuffer fb;
  GmemLoadStore ops;
  GmemPlan plan;
  bool bypass = false;
  uint32_t bin_width = 0;           // RB_RENDER_CONTROL.BIN_WIDTH of the rendering stream
  bool clear_color = false, clear_depth = false;
  uint32_t clear_value[4] = {};     // float bits
  uint32_t clear_depth_value = 0;
  uint32_t draws = 0;               // draws in the current batch
};

AdrenoA3xxGraphicsDevice::AdrenoA3xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA3xxGpu& gpu, const ChipConfig& chip, uint32_t gmem_bytes,
                                                   const GdLimits& limits)
    : allocator_(allocator), gpu_(gpu), chip_(chip), gmem_bytes_(gmem_bytes), limits_(limits), backend_(allocator, ir3_chip(chip)),
      batch_(allocator), rendering_(allocator), binning_(allocator), scratch_words_(allocator), scratch_binning_(allocator), buffers_(allocator),
      images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {
  if (limits_.rendering_dwords == 0 || limits_.rendering_dwords > kGdRenderingDwords) limits_.rendering_dwords = kGdRenderingDwords;
  if (limits_.binning_dwords == 0 || limits_.binning_dwords > kGdBinningDwords) limits_.binning_dwords = kGdBinningDwords;
  (void)name_.assign("Qualcomm Adreno ");
  (void)name_.append(chip_.valid() ? chip_.info->name : "A3xx");
}

AdrenoA3xxGraphicsDevice::~AdrenoA3xxGraphicsDevice() { release_device_memory(); }

void AdrenoA3xxGraphicsDevice::release_device_memory() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  for (GpuBuffer& code : internal_code_) code.release();
  blit_vertices_.release();
  scratch_.release();
  vsc_size_.release();
  for (GpuBuffer& pipe : pipe_data_) pipe.release();
  streams_.release();
  ready_ = false;
}

bool AdrenoA3xxGraphicsDevice::compile_internal(const char* text, gpu::ShaderBackendStage stage, GpuBuffer& code, gpu::ShaderMetadata& metadata,
                                                ShaderInfo& info) {
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  gpu::ShaderBinary binary(allocator_);
  if (backend_.compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] return false;
  if (binary.code.size() == 0 || code.allocate(allocator_, binary.code.size(), GpuObject::ShaderCode) != GpuBuffer::Error::None) [[unlikely]]
    return false;
  if (!code.view().first(binary.code.size()).copy_from(binary.code.view())) [[unlikely]] return false;
  code.clean();
  metadata = binary.metadata;
  return shader_info_from(metadata, code.gpu_address(), &info) == ProgramError::None;
}

bool AdrenoA3xxGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!chip_.valid() || !gpu_.running()) [[unlikely]] return false;
  using St = gpu::ShaderBackendStage;
  const char* texts[kInternalShaders] = {kSolidVsText, kSolidFsText, kBlitVsText, kBlitFsText, kDepthFsText};
  St stages[kInternalShaders] = {St::Vertex, St::Fragment, St::Vertex, St::Fragment, St::Fragment};
  for (uint32_t n = 0; n < kGdColorTargets; ++n) {
    texts[kClearFs1 + n] = kClearFsText[n];
    stages[kClearFs1 + n] = St::Fragment;
  }
  bool ok = true;
  for (uint32_t i = 0; i < kInternalShaders && ok; ++i) ok = compile_internal(texts[i], stages[i], internal_code_[i], internal_metadata_[i], internal_info_[i]);
  ok = ok && blit_vertices_.allocate(allocator_, kBlitVertexBytes, GpuObject::VertexBuffer) == GpuBuffer::Error::None &&
       scratch_.allocate(allocator_, kA320ScratchBytes, GpuObject::ColourBuffer) == GpuBuffer::Error::None &&
       vsc_size_.allocate(allocator_, kVscSizeBufferBytes, GpuObject::VscSizeBuffer) == GpuBuffer::Error::None &&
       streams_.allocate(allocator_, kGdStreamBytes, GpuObject::IndirectBuffer) == GpuBuffer::Error::None;
  for (uint32_t p = 0; p < kVscPipes && ok; ++p) {
    ok = pipe_data_[p].allocate(allocator_, kGdPipeDataBytes, GpuObject::VscPipeData) == GpuBuffer::Error::None;
    if (ok) pipe_addresses_[p] = pipe_data_[p].gpu_address();
  }
  ok = ok && fill_blit_vertices(blit_vertices_.view());
  if (!ok) [[unlikely]] {
    release_device_memory();
    return false;
  }
  blit_vertices_.clean();
  gmem_shaders_ = GmemShaders();
  gmem_shaders_.solid_vs = &internal_info_[kSolidVs];
  gmem_shaders_.solid_fs = &internal_info_[kSolidFs];
  gmem_shaders_.blit_vs = &internal_info_[kBlitVs];
  gmem_shaders_.blit_fs = &internal_info_[kBlitFs];
  gmem_shaders_.depth_fs = &internal_info_[kDepthFs];
  gmem_shaders_.solid_position_regid = static_cast<uint8_t>(internal_metadata_[kSolidVs].inputs[0].location);
  gmem_shaders_.blit_position_regid = static_cast<uint8_t>(internal_metadata_[kBlitVs].inputs[0].location);
  gmem_shaders_.blit_texcoord_regid = static_cast<uint8_t>(internal_metadata_[kBlitVs].inputs[1].location);
  gmem_shaders_.vertices = blit_vertices_.gpu_address();
  gmem_shaders_.scratch = scratch_.gpu_address();
  ready_ = true;
  return true;
}

g::DeviceInfo AdrenoA3xxGraphicsDevice::info() const {
  g::DeviceInfo info{name_.c_str(), g::DeviceKind::Gpu, true, kGdPushConstantBytes, 0, 0, g::DeviceLimits(), false, 0, 0, 0, false};
  info.max_push_constant_bytes = kGdPushConstantBytes;
  info.features = g::kFeatureBlendState | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend;
  info.limits.vertex_attributes = g::kMaxVertexAttributes;
  info.limits.varyings = kGdVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = kGdColorTargets;
  info.limits.vertex_buffers = kGdVertexBuffers;
  info.blend_constant = true;
  return info;
}

uint32_t AdrenoA3xxGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const AdrenoA3xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->gpu_address() : 0;
}
uint32_t AdrenoA3xxGraphicsDevice::gpu_address(const g::IImage* image) const {
  const AdrenoA3xxGdImage* i = owned(images_, image);
  return i ? i->gpu_address() : 0;
}

g::IBuffer* AdrenoA3xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{g::kBufferVertex | g::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA3xxGdBuffer* buffer = buffers_.emplace(allocator_, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA3xxGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (AdrenoA3xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

g::IImage* AdrenoA3xxGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA3xxGdImage* image = images_.emplace(allocator_, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA3xxGraphicsDevice::destroy_image(g::IImage* image) {
  if (AdrenoA3xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

g::IShaderModule* AdrenoA3xxGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if (!desc.tgsi || (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment)) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(desc.tgsi);
  gpu::ShaderBinary binary(allocator_);
  if (backend_.compile(source, gpu::ShaderOptions(), binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return nullptr;
  }
  AdrenoA3xxGdShaderModule* module = modules_.emplace(desc.stage);
  if (!module) [[unlikely]] return nullptr;
  const bool placed = binary.code.size() != 0 && module->code.allocate(allocator_, binary.code.size(), GpuObject::ShaderCode) == GpuBuffer::Error::None &&
                      module->code.view().first(binary.code.size()).copy_from(binary.code.view());
  if (!placed) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  module->code.clean();
  module->metadata = binary.metadata;
  if (shader_info_from(module->metadata, module->code.gpu_address(), &module->info) != ProgramError::None) [[unlikely]] {
    shader_message_ = "the compiled shader does not fit the A3xx program registers";
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA3xxGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  if (AdrenoA3xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

g::IPipeline* AdrenoA3xxGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA3xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA3xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != g::ShaderStage::Vertex || fs->stage() != g::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // Stages, outputs and state of features this device does not offer.
  const bool unsupported = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.tessellation_stores ||
                           desc.geometry_stores || desc.vertex_stores || desc.fragment_stores || desc.multisample || desc.alpha_to_coverage ||
                           desc.stencil.enable || desc.separate_back_stencil || desc.logic_op_enable || desc.clip_distances || desc.cull_distances ||
                           desc.conservative || desc.fill_mode != g::FillMode::Solid || desc.separate_back_fill || !desc.depth_clip ||
                           desc.forced_samples != 0 || nonzero(desc.depth_bias.constant) || nonzero(desc.depth_bias.slope) ||
                           nonzero(desc.depth_bias_slope) || nonzero(desc.depth_bias_units) ||
                           desc.line_mode != g::LineMode::Aliased;
  if (unsupported || desc.color_target_count == 0 || desc.color_target_count > kGdColorTargets || desc.texture_count > kGdTextureUnits ||
      desc.attribute_count > g::kMaxVertexAttributes || desc.varying_count > kGdVaryings) [[unlikely]]
    return nullptr;
  if ((fs->metadata.samplers_used >> desc.texture_count) != 0) [[unlikely]] return nullptr;   // a unit the pipeline does not declare

  AdrenoA3xxGdPipeline p;
  p.vs = vs;
  p.fs = fs;
  p.texture_count = desc.texture_count;
  p.color_targets = desc.color_target_count;
  // Vertex inputs: every attribute the vertex shader reads, in input order (11.6).
  const gpu::ShaderMetadata& md = vs->metadata;
  const uint32_t inputs = md.input_count < gpu::ShaderMetadata::kMaxInputs ? md.input_count : gpu::ShaderMetadata::kMaxInputs;
  for (uint32_t i = 0; i < inputs; ++i) {
    const uint8_t mask = adreno_ir3::target_input_mask(md.target, i);
    if (!(md.attributes_used >> i & 1) || mask == 0) continue;
    const g::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot >= kGdVertexBuffers || p.input_count >= g::kMaxVertexAttributes) [[unlikely]] return nullptr;
    const fmt::FormatRow* row = format_row(vertex_format(attribute->format));
    const uint32_t stride = attribute->slot == 0 ? desc.vertex_stride : desc.slot_strides[attribute->slot];
    if (!row || row->vertex == fmt::kNone || stride > 511 || md.inputs[i].location == gpu::ShaderLink::kNoLocation) [[unlikely]] return nullptr;
    GdInput& in = p.inputs[p.input_count++];
    in.slot = attribute->slot;
    in.regid = static_cast<uint8_t>(md.inputs[i].location);
    in.mask = mask;
    in.vfd_format = row->vertex;
    in.offset = attribute->offset;
    in.element_bytes = row->bytes;
    in.stride = stride;
  }
  // Rasterizer: culling and winding as seen on the screen (y down, as the GPU's window coordinates), clip-space depth 0..1.
  p.raster.cull_back = desc.cull_mode == g::CullMode::Back;
  p.raster.cull_front = desc.cull_mode == g::CullMode::Front;
  p.raster.front_cw = desc.front_face == g::FrontFace::Clockwise;
  p.raster.clip_halfz = true;
  p.raster.provoking_first = !desc.provoking_last;
  // Depth: adreno_compare_func has the interface's order (never ... always).
  p.dsa.depth_test = desc.depth_test;
  p.dsa.depth_write = desc.depth_test && desc.depth_write;
  p.dsa.depth_func = static_cast<uint32_t>(desc.depth_compare);
  // Blending: target 0 (and, without independent_blend, every target) takes `blend`, or alpha_blend's source-over when it is not custom; with
  // independent_blend target n takes target_blend[n - 1] as it is (not custom: no blending, every channel written).
  for (uint32_t t = 0; t < kGdColorTargets; ++t) {
    const bool own = t != 0 && desc.independent_blend;
    const g::BlendState& b = own ? desc.target_blend[t - 1] : desc.blend;
    BlendTarget& out = p.blend.target[t];
    namespace bf = enums::adreno_rb_blend_factor;
    if (!b.custom) {
      const bool over = !own && desc.alpha_blend;
      out.blend = over;
      out.rgb_src = out.alpha_src = over ? bf::kFactorSrcAlpha : bf::kFactorOne;
      out.rgb_dst = out.alpha_dst = over ? bf::kFactorOneMinusSrcAlpha : bf::kFactorZero;
      out.write_mask = 0xf;
      continue;
    }
    if (own && b.uses_constant()) {   // one constant colour for all targets (RB_BLEND_RED..ALPHA): it must be target 0's
      for (uint32_t k = 0; k < 4; ++k)
        if (bits_of(b.constant[k]) != bits_of(desc.blend.constant[k])) [[unlikely]] return nullptr;
    }
    out.blend = b.enable;
    if (!blend_factor(b.src_color, &out.rgb_src) || !blend_factor(b.dst_color, &out.rgb_dst) || !blend_factor(b.src_alpha, &out.alpha_src) ||
        !blend_factor(b.dst_alpha, &out.alpha_dst)) [[unlikely]]
      return nullptr;
    out.rgb_op = blend_opcode(b.color_op);
    out.alpha_op = blend_opcode(b.alpha_op);
    out.write_mask = b.write_mask & 0xf;
  }
  for (uint32_t k = 0; k < 4; ++k) p.blend.color[k] = bits_of(desc.blend.constant[k]);
  AdrenoA3xxGdPipeline* pipeline = pipelines_.emplace(p);
  return pipeline;
}
void AdrenoA3xxGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  if (AdrenoA3xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

g::ICommandBuffer* AdrenoA3xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA3xxGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  if (AdrenoA3xxGdCommands* c = owned(recorders_, commands)) (void)recorders_.erase(c);
}

// --- passes ------------------------------------------------------------------------------------------------------------------------------

bool AdrenoA3xxGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  p = Pass();
  AdrenoA3xxGdImage* targets[kGdColorTargets] = {owned(images_, pass.color)};
  for (uint32_t n = 1; n < kGdColorTargets; ++n) targets[n] = owned(images_, pass.extra_colors[n - 1]);
  // Further targets past the device's four, or an image of another device, are not taken.
  for (uint32_t n = kGdColorTargets - 1; n < g::kMaxColorTargets - 1; ++n)
    if (pass.extra_colors[n]) [[unlikely]] return fail(GdFailure::BadPass);
  if ((pass.color && !targets[0]) || (!pass.color && pass.extra_colors[0])) [[unlikely]] return fail(GdFailure::BadPass);
  for (uint32_t n = 0; n < kGdColorTargets; ++n) {
    const g::IImage* given = n == 0 ? pass.color : pass.extra_colors[n - 1];
    if (!given) break;
    if (!targets[n] || targets[n]->depth() || !(targets[n]->usage() & g::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
    p.colour[p.colour_count++] = targets[n];
  }
  for (uint32_t n = p.colour_count + 1; n < kGdColorTargets; ++n)
    if (pass.extra_colors[n - 1]) [[unlikely]] return fail(GdFailure::BadPass);   // a gap ends the list: nothing may follow it
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth()) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (p.colour_count == 0 && !p.depth) [[unlikely]] return fail(GdFailure::BadPass);
  const g::Extent2D extent = p.colour_count ? p.colour[0]->extent() : p.depth->extent();
  for (uint32_t n = 0; n < p.colour_count; ++n)
    if (p.colour[n]->extent().width != extent.width || p.colour[n]->extent().height != extent.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (p.depth && (p.depth->extent().width != extent.width || p.depth->extent().height != extent.height)) [[unlikely]] return fail(GdFailure::BadPass);
  p.width = extent.width;
  p.height = extent.height;

  p.fb.width = p.width;
  p.fb.height = p.height;
  p.fb.colour_count = p.colour_count;
  for (uint32_t n = 0; n < p.colour_count; ++n) p.fb.colour[n] = p.colour[n]->surface();
  if (p.depth) p.fb.depth = p.depth->surface();
  p.clear_color = pass.clear_color && p.colour_count != 0;
  p.clear_depth = pass.clear_depth && p.depth != nullptr;
  p.clear_value[0] = bits_of(pass.clear_color_value.x);
  p.clear_value[1] = bits_of(pass.clear_color_value.y);
  p.clear_value[2] = bits_of(pass.clear_color_value.z);
  p.clear_value[3] = bits_of(pass.clear_color_value.w);
  p.clear_depth_value = bits_of(pass.clear_depth_value);
  for (uint32_t n = 0; n < p.colour_count; ++n) p.ops.load_colour[n] = !p.clear_color;
  p.ops.load_depth = p.depth && !p.clear_depth;

  // GMEM rendering; a colour-only pass goes straight to memory when there is no GMEM or the targets do not fit it even in 32 x 32 bins.
  GmemError planned = gmem_bytes_ ? plan_gmem(p.fb, gmem_bytes_, limits_.allow_binning, &p.plan) : GmemError::DoesNotFit;
  if (planned == GmemError::DoesNotFit && !p.depth) {
    const Optional<uint32_t> width = bypass_bin_width(p.fb);
    if (!width.has_value()) [[unlikely]] return fail(GdFailure::StateRefused);
    p.bypass = true;
    p.bin_width = width.value();
  } else if (planned != GmemError::None) [[unlikely]] {
    return fail(GdFailure::StateRefused);
  } else {
    p.bin_width = p.plan.layout.bin_width;
  }
  return start_batch(p, true);
}

bool AdrenoA3xxGraphicsDevice::start_batch(Pass& p, bool first) {
  rendering_.clear();
  binning_.clear();
  p.draws = 0;
  if (!first) {
    // A pass that goes on after a batch ran: its targets hold what the batch stored, so every one is restored (bypass draws in memory: nothing to do).
    for (uint32_t n = 0; n < p.colour_count; ++n) p.ops.load_colour[n] = true;
    p.ops.load_depth = p.depth != nullptr;
    return true;
  }
  return (!p.clear_color && !p.clear_depth) || emit_clear(p);
}

// 11.11: a rectangle over the framebuffer with the solid vertex shader and a fragment shader writing c0 to every target; the viewport's z (scale 0,
// offset the clear depth) gives the depth, written with ZFUNC always.
bool AdrenoA3xxGraphicsDevice::emit_clear(Pass& p) {
  StreamWriter out(adreno_cs::Generation::A3xx, rendering_);
  ProgramOptions options;
  for (uint32_t n = 0; n < p.colour_count; ++n) options.targets[n].format = p.fb.colour[n].format;
  options.target_count = p.colour_count;
  const uint32_t fs = kClearFs1 + (p.colour_count ? p.colour_count - 1 : 0);
  ProgramState program;
  if (link_program(internal_info_[kSolidVs], internal_info_[fs], options, &program) != ProgramError::None) [[unlikely]]
    return fail(GdFailure::StateRefused);
  emit_program(out, program, false);
  emit_private_memory(out, ShaderStage::Vertex, PrivateMemoryPlan(), 0);
  emit_private_memory(out, ShaderStage::Fragment, PrivateMemoryPlan(), 0);
  emit_hlsq_flush(out);
  emit_constants(out, ShaderStage::Fragment, 0, ArrayView<const uint32_t>(p.clear_value, 4));
  VertexAttribute position;
  position.address = blit_vertices_.gpu_address();
  position.stride = kBlitPositionStride;
  position.element_bytes = kBlitPositionStride;
  position.format = enums::a3xx_vtx_fmt::kVfmt323232Float;
  position.write_mask = 0xf;
  position.regid = gmem_shaders_.solid_position_regid;
  VertexInputs inputs;
  inputs.attributes = ArrayView<const VertexAttribute>(&position, 1);
  emit_vertex_fetch(out, inputs);
  Viewport viewport;
  viewport.scale[0] = f_mul(f_from(p.width), kFloatHalf);
  viewport.scale[1] = f_mul(f_from(p.height), kFloatHalf);
  viewport.scale[2] = 0;
  viewport.translate[0] = viewport.scale[0];
  viewport.translate[1] = viewport.scale[1];
  viewport.translate[2] = p.clear_depth_value;
  emit_viewport(out, viewport);
  RasterState raster;
  raster.clip_halfz = true;
  RasterContext context;
  context.program = &program;
  context.framebuffer_width = p.width;
  context.framebuffer_height = p.height;
  context.depth_format = p.depth ? depth_format(p.fb.depth.format) : fmt::kNone;
  emit_rasterizer(out, raster, viewport, context);
  DepthStencilState dsa;
  dsa.depth_test = dsa.depth_write = p.clear_depth;
  dsa.depth_func = enums::adreno_compare_func::kFuncAlways;
  emit_depth_stencil_alpha(out, dsa, raster, *program.fs);
  BlendState blend;
  RenderTargetFormat targets[kMaxColourTargets];
  for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
    blend.target[n].write_mask = p.clear_color ? 0xf : 0;
    if (n < p.colour_count) targets[n].format = p.fb.colour[n].format;
  }
  emit_blend(out, blend, targets);
  RenderControlInputs control;
  control.gmem = !p.bypass;
  control.disable_color = !p.clear_color;
  uint32_t render = render_control(control, dsa, *program.fs);
  if (!patch_bin_width(&render, p.bin_width)) [[unlikely]] return fail(GdFailure::StateRefused);
  out.write_register(reg::kRbRenderControl, render);
  Draw rect;
  rect.primitive = Primitive::Rectangles;
  rect.count = kBlitPositions;
  rect.max_index = kBlitPositions - 1;
  emit_draw(out, chip_, rect);
  if (!out.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

// Everything one draw needs (the restore and resolve of each bin change it all), then the draw is emitted by the caller.
bool AdrenoA3xxGraphicsDevice::emit_draw_state(StreamWriter& out, Pass& p, const DrawState& s, const ProgramState& program, bool binning) {
  const AdrenoA3xxGdPipeline& pipe = *s.pipeline;
  emit_program(out, program, binning);
  emit_private_memory(out, ShaderStage::Vertex, PrivateMemoryPlan(), 0);   // (the ir3 compiler does not spill: no private memory)
  emit_private_memory(out, ShaderStage::Fragment, PrivateMemoryPlan(), 0);
  // Push constants: CONST[i] is c[i] in each stage; the rows a stage reads past the pushed ones read 0.
  const uint32_t stages = binning ? 1u : 2u;
  emit_hlsq_flush(out);
  for (uint32_t st = 0; st < stages; ++st) {
    const ShaderInfo& info = st == 0 ? pipe.vs->info : pipe.fs->info;
    const uint32_t rows = info.constlen < kStageConstantVec4 ? info.constlen : kStageConstantVec4;
    if (rows == 0) continue;
    for (uint32_t i = 0; i < rows * 4; ++i) {
      uint32_t word = 0;
      if (uint64_t{i} * 4 + 4 <= s.constants.size())
        word = uint32_t{s.constants[4 * i]} | uint32_t{s.constants[4 * i + 1]} << 8 | uint32_t{s.constants[4 * i + 2]} << 16 |
               uint32_t{s.constants[4 * i + 3]} << 24;
      constant_words_[i] = word;
    }
    emit_constants(out, st == 0 ? ShaderStage::Vertex : ShaderStage::Fragment, 0, ArrayView<const uint32_t>(constant_words_, rows * 4));
  }
  // Vertex fetch: each input from its bound buffer.
  VertexAttribute attributes[g::kMaxVertexAttributes];
  for (uint32_t i = 0; i < pipe.input_count; ++i) {
    const GdInput& in = pipe.inputs[i];
    const AdrenoA3xxGdBuffer* buffer = s.vertex[in.slot];
    if (!buffer) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t address = uint64_t{buffer->gpu_address()} + s.vertex_offset[in.slot] + in.offset;
    if (s.vertex_offset[in.slot] > buffer->size() || address > 0xffffffffull) [[unlikely]] return fail(GdFailure::BadDraw);
    VertexAttribute& a = attributes[i];
    a.address = static_cast<uint32_t>(address);
    a.stride = in.stride;
    a.element_bytes = in.element_bytes;
    a.format = in.vfd_format;
    a.write_mask = in.mask;
    a.regid = in.regid;
  }
  VertexInputs inputs;
  inputs.attributes = ArrayView<const VertexAttribute>(attributes, pipe.input_count);
  inputs.vertex_id_regid = static_cast<uint8_t>(pipe.vs->metadata.target[adreno_ir3::kTargetVertexId]);
  inputs.instance_id_regid = static_cast<uint8_t>(pipe.vs->metadata.target[adreno_ir3::kTargetInstanceId]);
  inputs.dummy_address = pipe.vs->info.address;
  emit_vertex_fetch(out, inputs);
  // Textures of the fragment shader (11.8).
  if (!binning && pipe.texture_count) {
    uint32_t samplers[kGdTextureUnits * kSamplerDwords];
    uint32_t descriptors[kGdTextureUnits * kDescriptorDwords];
    uint32_t mips[kGdTextureUnits * kMipAddressesPerTexture];
    const ArrayView<uint32_t> sampler_view(samplers), descriptor_view(descriptors), mip_view(mips);
    for (uint32_t u = 0; u < pipe.texture_count; ++u) {
      const AdrenoA3xxGdImage* image = s.texture[u];
      if (!image || image->depth() || !(image->usage() & g::kImageSampled)) [[unlikely]] return fail(GdFailure::TextureRefused);
      for (uint32_t n = 0; n < p.colour_count; ++n)
        if (p.colour[n] == image) [[unlikely]] return fail(GdFailure::BadPass);   // a target is not sampled in its own pass
      const g::SamplerDesc& sd = s.sampler[u];
      SamplerDesc sampler;
      sampler.min_filter = sd.filter == g::Filter::Linear ? Filter::Linear : Filter::Nearest;
      sampler.mag_filter = (sd.separate_mag ? sd.mag_filter : sd.filter) == g::Filter::Linear ? Filter::Linear : Filter::Nearest;
      // The other address modes, the border colour, comparison, anisotropy, LOD controls, reductions and unnormalised coordinates belong to
      // features this device does not offer (one-level images: the LOD values have nothing to choose between).
      if (!wrap_mode(sd.address_u, &sampler.wrap_s) || !wrap_mode(sd.address_v, &sampler.wrap_t) || sd.compare != g::CompareOp::Never ||
          sd.max_anisotropy > 1 || sd.reduction != g::SamplerReduction::Weighted || sd.unnormalized || sd.stencil) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      TextureView view;
      view.format = image->a3xx_format();
      view.type = SurfaceType::Tex2D;
      view.layout = &image->layout();
      view.width = image->extent().width;
      view.height = image->extent().height;
      view.address = image->gpu_address();
      uint32_t sampler_words[kSamplerDwords], descriptor[kDescriptorDwords], mip[kMipAddressesPerTexture];
      if (encode_sampler(sampler, is_power_of_two_texture(view), sampler_words) != TextureError::None ||
          encode_texture(view, u, descriptor, mip) != TextureError::None) [[unlikely]]
        return fail(GdFailure::TextureRefused);
      (void)sampler_view.subview(u * kSamplerDwords, kSamplerDwords).copy_from(ArrayView<const uint32_t>(sampler_words));
      (void)descriptor_view.subview(u * kDescriptorDwords, kDescriptorDwords).copy_from(ArrayView<const uint32_t>(descriptor));
      (void)mip_view.subview(u * kMipAddressesPerTexture, kMipAddressesPerTexture).copy_from(ArrayView<const uint32_t>(mip));
    }
    StageTextures t;
    t.samplers = ArrayView<const uint32_t>(samplers, pipe.texture_count * kSamplerDwords);
    t.descriptors = ArrayView<const uint32_t>(descriptors, pipe.texture_count * kDescriptorDwords);
    t.mips = ArrayView<const uint32_t>(mips, pipe.texture_count * kMipAddressesPerTexture);
    emit_textures(out, ShaderStage::Fragment, t, true);
  }
  // Viewport: x + w / 2 + ndc.x * w / 2, y + h / 2 + ndc.y * h / 2, min + ndc.z * (max - min); the whole framebuffer when none was set.
  Viewport viewport;
  const uint32_t vx = s.has_viewport ? bits_of(s.viewport.x) : 0, vy = s.has_viewport ? bits_of(s.viewport.y) : 0;
  const uint32_t vw = s.has_viewport ? bits_of(s.viewport.width) : f_from(p.width);
  const uint32_t vh = s.has_viewport ? bits_of(s.viewport.height) : f_from(p.height);
  const uint32_t vmin = s.has_viewport ? bits_of(s.viewport.min_depth) : 0, vmax = s.has_viewport ? bits_of(s.viewport.max_depth) : kFloatOne;
  viewport.scale[0] = f_mul(vw, kFloatHalf);
  viewport.scale[1] = f_mul(vh, kFloatHalf);
  viewport.scale[2] = f_sub(vmax, vmin);
  viewport.translate[0] = f_add(vx, viewport.scale[0]);
  viewport.translate[1] = f_add(vy, viewport.scale[1]);
  viewport.translate[2] = vmin;
  emit_viewport(out, viewport);
  RasterState raster = pipe.raster;
  if (s.has_scissor) {
    raster.scissor = true;
    raster.scissor_rect.x0 = s.scissor.x > 0 ? static_cast<uint32_t>(s.scissor.x) : 0;
    raster.scissor_rect.y0 = s.scissor.y > 0 ? static_cast<uint32_t>(s.scissor.y) : 0;
    const int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
    raster.scissor_rect.x1 = static_cast<uint32_t>((x1 < p.width ? x1 : p.width) - 1);
    raster.scissor_rect.y1 = static_cast<uint32_t>((y1 < p.height ? y1 : p.height) - 1);
  }
  RasterContext context;
  context.program = &program;
  context.framebuffer_width = p.width;
  context.framebuffer_height = p.height;
  context.depth_format = p.depth ? depth_format(p.fb.depth.format) : fmt::kNone;
  context.binning = binning;
  emit_rasterizer(out, raster, viewport, context);
  if (!binning) {
    DepthStencilState dsa = pipe.dsa;
    if (!p.depth) dsa.depth_test = dsa.depth_write = false;   // no depth attachment: no depth test
    emit_depth_stencil_alpha(out, dsa, raster, *program.fs);
    RenderTargetFormat targets[kMaxColourTargets];
    BlendState blend = pipe.blend;
    for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
      if (n < p.colour_count) targets[n].format = p.fb.colour[n].format;
      if (n >= pipe.color_targets) blend.target[n].write_mask = 0;   // a target the shader does not write keeps its contents
    }
    emit_blend(out, blend, targets);
    RenderControlInputs control;
    control.gmem = !p.bypass;
    uint32_t render = render_control(control, dsa, *program.fs);
    if (!patch_bin_width(&render, p.bin_width)) [[unlikely]] return fail(GdFailure::StateRefused);
    out.write_register(reg::kRbRenderControl, render);
  }
  return true;
}

bool AdrenoA3xxGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  if (s.topology != g::PrimitiveTopology::TriangleList || c.instance_count != 1 || c.first_instance != 0) [[unlikely]]
    return fail(GdFailure::Unsupported);   // lines, points and instancing are features this device does not offer
  if (c.count == 0) return true;
  if (s.pipeline->color_targets > p.colour_count && p.colour_count != 0) [[unlikely]] return fail(GdFailure::BadDraw);
  if (s.has_scissor && (s.scissor.width == 0 || s.scissor.height == 0 || int64_t{s.scissor.x} + s.scissor.width <= 0 ||
                        int64_t{s.scissor.y} + s.scissor.height <= 0 || (s.scissor.x > 0 && static_cast<uint32_t>(s.scissor.x) >= p.width) ||
                        (s.scissor.y > 0 && static_cast<uint32_t>(s.scissor.y) >= p.height)))
    return true;   // nothing inside the framebuffer
  // The program for the pass's target formats.
  ProgramOptions options;
  for (uint32_t n = 0; n < p.colour_count; ++n) options.targets[n].format = p.fb.colour[n].format;
  options.target_count = p.colour_count;
  ProgramState program;
  if (link_program(s.pipeline->vs->info, s.pipeline->fs->info, options, &program) != ProgramError::None) [[unlikely]]
    return fail(GdFailure::StateRefused);

  Draw d;
  d.primitive = Primitive::Triangles;
  d.count = c.count;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
    const uint64_t start = uint64_t{s.index->gpu_address()} + s.index_offset + uint64_t{c.first} * size;
    if (s.index_offset % size != 0 || s.index_offset + (uint64_t{c.first} + c.count) * size > s.index->size() || start > 0xffffffffull) [[unlikely]]
      return fail(GdFailure::BadDraw);
    d.index_size = size == 4 ? IndexSize::U32 : IndexSize::U16;
    d.index_address = static_cast<uint32_t>(s.index->gpu_address() + s.index_offset);
    d.first_index = c.first;
    d.first_vertex = static_cast<uint32_t>(c.vertex_offset);
  } else {
    // The vertices read lie inside their buffers (an indexed draw's indices are the recorder's to check: kFeature3BoundedVertexReads is not offered).
    for (uint32_t i = 0; i < s.pipeline->input_count; ++i) {
      const GdInput& in = s.pipeline->inputs[i];
      const AdrenoA3xxGdBuffer* buffer = s.vertex[in.slot];
      if (!buffer) [[unlikely]] return fail(GdFailure::BadDraw);
      const uint64_t end = s.vertex_offset[in.slot] + uint64_t{in.stride} * (uint64_t{c.first} + c.count - 1) + in.offset + in.element_bytes;
      if (end > buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
    }
    d.first_vertex = c.first;
    d.min_index = c.first;
    d.max_index = c.first + c.count - 1;
  }
  scratch_words_.clear();
  scratch_binning_.clear();
  {
    StreamWriter out(adreno_cs::Generation::A3xx, scratch_words_);
    if (!emit_draw_state(out, p, s, program, false)) [[unlikely]] return false;
    d.use_visibility = !p.bypass && p.plan.binning;
    emit_draw(out, chip_, d);
    if (!out.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  if (!p.bypass && p.plan.binning) {
    StreamWriter out(adreno_cs::Generation::A3xx, scratch_binning_);
    if (!emit_draw_state(out, p, s, program, true)) [[unlikely]] return false;
    d.use_visibility = false;
    emit_draw(out, chip_, d);
    if (!out.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  // A draw that would overflow a stream ends the batch: it runs, and the pass goes on in a new one that restores every target.
  const bool fits = rendering_.count() + scratch_words_.count() <= limits_.rendering_dwords &&
                    binning_.count() + scratch_binning_.count() <= limits_.binning_dwords;
  if (!fits) {
    if (scratch_words_.count() > limits_.rendering_dwords || scratch_binning_.count() > limits_.binning_dwords) [[unlikely]]
      return fail(GdFailure::TooLarge);
    if (!run_batch(p) || !start_batch(p, false)) [[unlikely]] return false;
  }
  if (!rendering_.append(scratch_words_.view()) || !binning_.append(scratch_binning_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  ++p.draws;
  return true;
}

bool AdrenoA3xxGraphicsDevice::run_batch(Pass& p) {
  if (rendering_.count() == 0) return true;   // no clear and no draw: the targets stay as they are
  const ByteView memory = streams_.view();
  auto place = [&](const List<uint32_t>& words, uint32_t offset) {
    const ByteView to = memory.subview(offset, words.count() * 4);
    for (uint64_t i = 0; i < words.count(); ++i)
      for (uint32_t k = 0; k < 4; ++k) to[4 * i + k] = static_cast<uint8_t>(words[i] >> (8 * k));
  };
  place(rendering_, kGdRenderingOffset);
  place(binning_, kGdBinningOffset);
  GmemStreams streams;
  streams.rendering = streams_.gpu_address() + kGdRenderingOffset;
  streams.rendering_dwords = static_cast<uint32_t>(rendering_.count());
  const bool binned = !p.bypass && p.plan.binning;
  if (binned) {
    streams.binning = streams_.gpu_address() + kGdBinningOffset;
    streams.binning_dwords = static_cast<uint32_t>(binning_.count());
  }
  batch_.clear();
  StreamWriter out(adreno_cs::Generation::A3xx, batch_);
  emit_state_restore(out, chip_);
  if (p.bypass) {
    if (check_bypass(p.fb, streams) != GmemError::None) [[unlikely]] return fail(GdFailure::StateRefused);
    emit_bypass_batch(out, p.fb, streams);
  } else {
    GmemBatch batch;
    batch.plan = &p.plan;
    batch.fb = &p.fb;
    batch.ops = p.ops;
    batch.shaders = &gmem_shaders_;
    batch.visibility.size_address = vsc_size_.gpu_address();
    batch.visibility.pipe_data = ArrayView<const uint32_t>(pipe_addresses_, kVscPipes);
    batch.visibility.pipe_data_bytes = kGdPipeDataBytes;
    batch.streams = streams;
    if (check_batch(chip_, batch) != GmemError::None) [[unlikely]] return fail(GdFailure::StateRefused);
    emit_gmem_batch(out, chip_, batch);
  }
  if (!out.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
  if (batch_.count() > kGdBatchDwords) [[unlikely]] return fail(GdFailure::TooLarge);
  place(batch_, kGdBatchOffset);
  streams_.clean();
  if (!run_job(static_cast<uint32_t>(batch_.count()))) [[unlikely]] return false;
  bypass_batches_ += p.bypass;
  binned_batches_ += binned;
  for (uint32_t n = 0; n < p.colour_count; ++n) p.colour[n]->invalidate();
  if (p.depth) p.depth->invalidate();
  return true;
}

bool AdrenoA3xxGraphicsDevice::run_job(uint32_t dwords) {
  adreno_cs::SubmitCmd cmd;
  cmd.address = streams_.gpu_address() + kGdBatchOffset;
  cmd.dwords = dwords;
  cmd.type = adreno_cs::CmdType::Buffer;
  uint64_t fence = 0;
  if (gpu_.submit(ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1), kContext, &fence) != AdrenoA3xxGpu::SubmitStatus::Ok) [[unlikely]]
    return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (gpu_.wait(fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool AdrenoA3xxGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA3xxGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  gpu_.service();   // (the hang check and the power ticks also run while each batch is waited for)
  DrawState s;
  Pass pass;
  bool in_pass = false;
  using Type = g::RecordedCommandType;
  const ConstByteView constants = recording->constants();
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case Type::BeginRenderPass:
        if (in_pass || !begin_pass(pass, c.pass)) [[unlikely]] return fail(GdFailure::BadPass);
        in_pass = true;
        break;
      case Type::EndRenderPass:
        if (!in_pass || !run_batch(pass)) [[unlikely]] return fail(GdFailure::BadPass);
        in_pass = false;
        break;
      case Type::BindPipeline:
        s.pipeline = owned(pipelines_, c.pipeline);
        if (!s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::BindVertexBuffer: {
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        if (c.buffer && !s.vertex[c.unit]) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      }
      case Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        if (c.buffer && !s.index) [[unlikely]] return fail(GdFailure::BadDraw);
        break;
      case Type::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(Slice(c.constants_offset, c.constants_size), &pushed)) [[unlikely]] return fail(GdFailure::NotRecorded);
        s.constants = pushed;
        break;
      }
      case Type::BindTexture:
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        if (c.has_view) [[unlikely]] return fail(GdFailure::Unsupported);   // texture views need kFeature2MipmappedLayers
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        if (!s.texture[c.unit]) [[unlikely]] return fail(GdFailure::TextureRefused);
        break;
      case Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case Type::SetTopology: s.topology = c.topology; break;
      case Type::Draw:
      case Type::DrawIndexed:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!draw(pass, s, c, c.type == Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);   // queries, compute, copies, resolves, storage: features this device does not offer
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a recording that ends inside a pass
  return true;
}

bool AdrenoA3xxGraphicsDevice::present(g::IImage* image) {
  AdrenoA3xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & g::kImagePresent) || i->depth()) [[unlikely]] return false;
  const g::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a3xx

#endif  // ADRENO_A3XX_GRAPHICS_DEVICE
