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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGraphicsDevice.hpp"

#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"

namespace hardware::amd_navi4x {

namespace {

namespace g = graphics;
namespace sf = emulation::softfloat;
namespace abi = amd_isa::tgsi_abi;
using amd_core::AmdCorePm4Writer;

static_assert(kGdTableBytes == abi::kTableBytes && kGdVertexAttributes == abi::kMaxAttributes && kGdTextureUnits == abi::kMaxSamplers,
              "the descriptor table of the compiler's ABI");
static_assert(abi::kImageOffset == 256 && abi::kImageBytes == 32 && abi::kSamplerOffset == 768 && abi::kSamplerBytes == 16,
              "T# at 256 + 32 u, S# at 768 + 16 u");
static_assert(kGdPushConstantBytes % 16 == 0 && kGdPushConstantBytes <= g::kMaxPushConstantBytes, "push constants in whole rows");

constexpr uint32_t kOne = 0x3F800000u, kMinusOne = 0xBF800000u;
// The upper bounds of the IB words the walk adds (measured: a pass's target and fixed-function registers, its barrier and the clear's
// own registers stay below kPassWords; a draw's viewport, bindings, user data, primitive type and draw packet below kDrawWords).
constexpr uint64_t kPassWords = 512, kDrawWords = 256, kFixedExtraWords = 64;
constexpr uint64_t kClearDataBytes = kGdTableBytes + 16 + 6 * 16;   // table, the colour row, six vertices
constexpr uint64_t kFenceBytes = 256;
constexpr uint32_t kWaitInterval = 0x20;

uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }
uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The one reinterpretation of the file: queue memory is handed out 256-byte aligned, in whole pages, and stays mapped until it is
// released, so its bytes can be seen as 32-bit words (the IB, the descriptor table and the pixels are all made of them).
ArrayView<uint32_t> words_of(ByteView bytes) {
  if ((reinterpret_cast<uintptr_t>(bytes.data()) & 3) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// 0xAARRGGBB to and from the memory word of a target: B8G8R8A8 is that word; R8G8B8A8 has red and blue exchanged.
uint32_t swap_red_blue(uint32_t p) { return (p & 0xFF00FF00u) | ((p & 0xFFu) << 16) | ((p >> 16) & 0xFFu); }
uint32_t pixel_word(g::Format f, uint32_t argb) { return f == g::Format::R8G8B8A8Unorm ? swap_red_blue(argb) : argb; }

gd::ColorFormat color_format_of(g::Format f) { return f == g::Format::R8G8B8A8Unorm ? gd::ColorFormat::kR8G8B8A8Unorm : gd::ColorFormat::kB8G8R8A8Unorm; }

bool color_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }

constexpr char kClearVertexShader[] = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n  0: MOV OUT[0], IN[0]\n  1: END\n";
constexpr char kClearPixelShader[] = "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0]\n  0: MOV OUT[0], CONST[0]\n  1: END\n";

// 10.2 / Structures section 7: ACQUIRE_MEM over the whole address range with the kernel's invalidate-and-write-back GCR word.
void acquire_all(AmdCorePm4Writer& w) {
  w.word(amd_core::pm4::type3_header(job::kOpAcquireMem, 6, false));
  w.word(0);
  w.word(0xFFFFFFFFu);
  w.word(0x00FFFFFFu);
  w.word(0);
  w.word(0);
  w.word(0x0000000Au);
  w.word(job::kAcquireGcr);
}

// The registers that depend on both the pipeline and the pass: no colour export format, shader mask or target mask without a colour
// target, no depth test without a depth target (DB_Z_INFO is INVALID then).
void binding_registers(uint32_t color_format, uint32_t target_mask, uint32_t depth_control, bool color, bool depth, gd::RegList& out) {
  out.set(gfx::kSpiShaderColFormat, color ? color_format : 0);
  out.set(gfx::kCbShaderMask, color && (color_format & 0xF) != 0 ? 0xFu : 0u);
  out.set(gfx::kCbTargetMask, color ? target_mask : 0);
  out.set(gfx::kDbDepthControl, depth ? depth_control : 0);
}

}  // namespace

// ---------------------------------------------------------------- objects

ByteView AmdNavi4xGraphicsDevice::Buffer::map() { return memory_.cpu.first(size_); }

bool AmdNavi4xGraphicsDevice::Image::read_pixels(ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{extent_.width} * extent_.height;
  if (depth() || out.size() != count) [[unlikely]] return false;
  const ArrayView<uint32_t> words = words_of(memory_.cpu);
  if (words.size() < uint64_t{pitch_} * extent_.height) [[unlikely]] return false;
  for (uint32_t y = 0; y < extent_.height; ++y) {
    const ArrayView<uint32_t> row = words.subview(uint64_t{y} * pitch_, extent_.width);
    const ArrayView<uint32_t> to = out.subview(uint64_t{y} * extent_.width, extent_.width);
    for (uint32_t x = 0; x < extent_.width; ++x) to[x] = pixel_word(format_, row[x]);   // (the exchange is its own inverse)
  }
  return true;
}

bool AmdNavi4xGraphicsDevice::Image::write_pixels(ArrayView<const uint32_t> pixels) {
  return write_rect(g::Rect2D{0, 0, extent_.width, extent_.height}, pixels, extent_.width);
}

bool AmdNavi4xGraphicsDevice::Image::write_rect(const g::Rect2D& r, ArrayView<const uint32_t> pixels, uint32_t pitch) {
  if (depth() || r.width == 0 || r.height == 0 || r.x < 0 || r.y < 0 || pitch < r.width) [[unlikely]] return false;
  const uint64_t x0 = static_cast<uint32_t>(r.x), y0 = static_cast<uint32_t>(r.y);
  if (r.width > extent_.width || x0 > extent_.width - r.width || r.height > extent_.height || y0 > extent_.height - r.height) [[unlikely]] return false;
  if (pixels.size() < uint64_t{pitch} * (r.height - 1) + r.width) [[unlikely]] return false;
  const ArrayView<uint32_t> words = words_of(memory_.cpu);
  if (words.size() < uint64_t{pitch_} * extent_.height) [[unlikely]] return false;
  for (uint32_t y = 0; y < r.height; ++y) {
    const ArrayView<const uint32_t> from = pixels.subview(uint64_t{y} * pitch, r.width);
    const ArrayView<uint32_t> row = words.subview((y0 + y) * pitch_ + x0, r.width);
    for (uint32_t x = 0; x < r.width; ++x) row[x] = pixel_word(format_, from[x]);
  }
  return true;
}

// ---------------------------------------------------------------- the device

AmdNavi4xGraphicsDevice::AmdNavi4xGraphicsDevice(allocators::IAllocator& allocator, IAmdNavi4xGdQueue& queue, const GdDeviceConfig& config)
    : allocator_(allocator), queue_(queue), config_(config), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      command_buffers_(allocator), fixed_(allocator), clear_stages_(allocator) {}

AmdNavi4xGraphicsDevice::~AmdNavi4xGraphicsDevice() {
  // The objects give their memory back to the queue as the Hives destroy them; then the device's own.
  command_buffers_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  if (border_colors_.valid()) queue_.release(border_colors_);
  if (rings_.valid()) queue_.release(rings_);
}

uint32_t AmdNavi4xGraphicsDevice::live_objects() const {
  // (the two clear shaders are the device's own)
  const uint64_t n = buffers_.count() + images_.count() + modules_.count() + pipelines_.count() + command_buffers_.count();
  const uint64_t own = (clear_vs_ != nullptr) + (clear_ps_ != nullptr);
  return static_cast<uint32_t>(n - own);
}

GdDeviceStatus AmdNavi4xGraphicsDevice::initialize() {
  if (ready_) return GdDeviceStatus::kOk;
  const Optional<amd_isa::IsaTarget> target = amd_isa::target_for_gc_ip(config_.gc_major, config_.gc_minor, config_.gc_revision);
  if (!target || target->level != amd_isa::GfxLevel::Gfx12) [[unlikely]] return GdDeviceStatus::kNoTarget;
  target_ = *target;
  backend_ = UniquePointer<amd_isa::AmdIsaShaderBackend>::make(allocator_, allocator_, target_);
  if (!backend_) [[unlikely]] return GdDeviceStatus::kNoMemory;
  if (!backend_->supports(gpu::ShaderBackendStage::Vertex) || !backend_->supports(gpu::ShaderBackendStage::Fragment)) [[unlikely]] {
    return GdDeviceStatus::kNoTarget;
  }

  // The border colour table (11.2 TA_BC_BASE; every sampler here uses transparent black, entry 0) and the geometry rings.
  if (!border_colors_.valid() && !queue_.allocate(kGdBorderTableBytes, 256, &border_colors_)) [[unlikely]] return GdDeviceStatus::kNoMemory;
  border_colors_.cpu.fill(0);
  const Optional<gd::GeometryRingLayout> layout = gd::geometry_ring_layout(config_.shader_engines);
  if (!layout) [[unlikely]] return GdDeviceStatus::kState;
  ring_layout_ = *layout;
  if (!rings_.valid() && !queue_.allocate_device(ring_layout_.total_bytes, gd::kRing64K, &rings_)) [[unlikely]] return GdDeviceStatus::kNoMemory;

  fixed_.clear();
  gd::PreambleInputs pre;
  pre.shader_window = queue_.shader_window();
  pre.border_color_address = border_colors_.gpu;
  pre.rb_mask = config_.rb_mask;
  pre.cu_mask = config_.cu_mask;
  if (!gd::preamble_registers(pre, fixed_) || !gd::geometry_ring_registers(ring_layout_, rings_.gpu, fixed_)) [[unlikely]] return GdDeviceStatus::kState;
  gd::point_line_registers(fixed_);
  if (!fixed_.ok()) [[unlikely]] return GdDeviceStatus::kNoMemory;

  if (clear_vs_ == nullptr && !compile(kClearVertexShader, g::ShaderStage::Vertex, &clear_vs_)) [[unlikely]] return GdDeviceStatus::kShaders;
  if (clear_ps_ == nullptr && !compile(kClearPixelShader, g::ShaderStage::Fragment, &clear_ps_)) [[unlikely]] return GdDeviceStatus::kShaders;
  clear_stages_.clear();
  if (gd::vertex_stage_registers(target_, clear_vs_->code_address(), clear_vs_->metadata(), config_.cu_mask, clear_stages_) != gd::StageStatus::kOk ||
      gd::link_registers(clear_vs_->metadata(), clear_ps_->metadata(), clear_stages_) != gd::StageStatus::kOk ||
      gd::pixel_stage_registers(target_, clear_ps_->code_address(), clear_ps_->metadata(), config_.cu_mask, clear_stages_) != gd::StageStatus::kOk)
      [[unlikely]] {
    return GdDeviceStatus::kShaders;
  }
  clear_color_format_ = clear_ps_->metadata().target[amd_isa::kTargetColorFormat];
  ready_ = true;
  error_ = "";
  return GdDeviceStatus::kOk;
}

g::DeviceInfo AmdNavi4xGraphicsDevice::info() const {
  g::DeviceLimits limits;
  limits.vertex_attributes = kGdVertexAttributes;
  limits.varyings = g::kMaxVaryings;
  limits.texture_units = kGdTextureUnits;
  limits.color_targets = 1;
  limits.vertex_buffers = kGdVertexBuffers;
  return g::DeviceInfo{config_.name, g::DeviceKind::Gpu, true, kGdPushConstantBytes, g::kFeatureLines, 0, limits, false, 0, 0, 0, false};
}

AmdNavi4xGraphicsDevice::Buffer* AmdNavi4xGraphicsDevice::own_buffer(g::IBuffer* buffer) const {
  Buffer* b = static_cast<Buffer*>(buffer);
  return b != nullptr && buffers_.contains(b) ? b : nullptr;
}

AmdNavi4xGraphicsDevice::Image* AmdNavi4xGraphicsDevice::own_image(g::IImage* image) const {
  Image* i = static_cast<Image*>(image);
  return i != nullptr && images_.contains(i) ? i : nullptr;
}

g::IBuffer* AmdNavi4xGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (!ready_) [[unlikely]] return refuse<g::IBuffer>(__LINE__, "the device is not initialised");
  // Storage, stream output and constant buffers belong to features the device does not offer.
  if ((usage & (g::kBufferStorage | g::kBufferStreamOutput | g::kBufferConstant)) != 0) [[unlikely]] {
    return refuse<g::IBuffer>(__LINE__, "a buffer usage the device does not take");
  }
  if (size == 0 || size > kGdMaxCpuBlock) [[unlikely]] return refuse<g::IBuffer>(__LINE__, "a buffer size outside 1 byte to 256 MiB");
  GdMemory memory;
  if (!queue_.allocate(align_up(size, 256), 256, &memory)) [[unlikely]] return refuse<g::IBuffer>(__LINE__, "no memory for the buffer");
  memory.cpu.fill(0);
  Buffer* b = buffers_.emplace(queue_, memory, size, usage);
  if (b == nullptr) [[unlikely]] {
    queue_.release(memory);
    return refuse<g::IBuffer>(__LINE__, "no memory for the buffer object");
  }
  return b;
}

void AmdNavi4xGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  if (Buffer* b = own_buffer(buffer)) (void)buffers_.erase(b);
}

g::IImage* AmdNavi4xGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return refuse<g::IImage>(__LINE__, "the device is not initialised");
  const uint32_t w = desc.extent.width, h = desc.extent.height;
  if (w == 0 || h == 0 || w > kGdMaxImageDimension || h > kGdMaxImageDimension) [[unlikely]] return refuse<g::IImage>(__LINE__, "an image size outside 1 to 16384");
  if (desc.stencil || desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D || desc.samples != 1 || desc.centre_samples) [[unlikely]] {
    return refuse<g::IImage>(__LINE__, "stencil, mip levels, texture kinds and multisampling are not taken");
  }
  GdMemory memory;
  if (desc.format == g::Format::D32Float) {
    // A 64KB_2D depth surface in GPU-only memory (11.6): drawn into, never sampled, presented or read back.
    if (desc.usage != g::kImageDepthAttachment) [[unlikely]] return refuse<g::IImage>(__LINE__, "a depth image is a depth attachment only");
    if (!queue_.allocate_device(gd::depth_surface_bytes(w, h), kGdMaxAlignment, &memory)) [[unlikely]] {
      return refuse<g::IImage>(__LINE__, "no memory for the depth image");
    }
    Image* image = images_.emplace(queue_, memory, desc, 0u);
    if (image == nullptr) [[unlikely]] {
      queue_.release(memory);
      return refuse<g::IImage>(__LINE__, "no memory for the image object");
    }
    return image;
  }
  constexpr uint32_t kColorUsage = g::kImageColorAttachment | g::kImageSampled | g::kImagePresent;
  if (!color_format(desc.format) || desc.usage == 0 || (desc.usage & ~kColorUsage) != 0) [[unlikely]] {
    return refuse<g::IImage>(__LINE__, "a colour format or usage the device does not take");
  }
  // A linear surface whose pitch is the one CB derives from MIP0_WIDTH (11.5), which the texture descriptor is given too.
  const uint32_t pitch = gd::linear_pitch_texels(w);
  const uint64_t bytes = uint64_t{pitch} * h * 4;
  if (!queue_.allocate(align_up(bytes, 256), 256, &memory)) [[unlikely]] return refuse<g::IImage>(__LINE__, "no memory for the image");
  memory.cpu.fill(0);
  Image* image = images_.emplace(queue_, memory, desc, pitch);
  if (image == nullptr) [[unlikely]] {
    queue_.release(memory);
    return refuse<g::IImage>(__LINE__, "no memory for the image object");
  }
  return image;
}

void AmdNavi4xGraphicsDevice::destroy_image(g::IImage* image) {
  if (Image* i = own_image(image)) (void)images_.erase(i);
}

bool AmdNavi4xGraphicsDevice::compile(const char* tgsi, g::ShaderStage stage, ShaderModule** out) {
  *out = nullptr;
  if (tgsi == nullptr || (stage != g::ShaderStage::Vertex && stage != g::ShaderStage::Fragment)) [[unlikely]] {
    return fail(__LINE__, "only vertex and fragment shaders in TGSI text");
  }
  gpu::ShaderSource source;
  source.stage = stage == g::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(tgsi);
  gpu::ShaderOptions options;
  options.color_targets = 1;
  gpu::ShaderBinary binary(allocator_);
  if (backend_->compile(source, options, binary) != gpu::ShaderError::None) [[unlikely]] return fail(__LINE__, binary.message);
  const gpu::ShaderMetadata& m = binary.metadata;
  if (m.target[amd_isa::kTargetAbi] != amd_isa::kAbiTgsiNgg || m.target[amd_isa::kTargetWaveSize] != 32 || m.code_alignment > amd_isa::kShaderCodeAlignment ||
      binary.code.size() == 0 || binary.code.size() != m.code_bytes) [[unlikely]] {
    return fail(__LINE__, "the compiler gave code of another ABI");
  }
  GdMemory code;
  if (!queue_.allocate(align_up(binary.code.size(), amd_isa::kShaderCodeAlignment), amd_isa::kShaderCodeAlignment, &code)) [[unlikely]] {
    return fail(__LINE__, "no memory for the shader code");
  }
  code.cpu.fill(0);
  if (!code.cpu.copy_from(binary.code.view())) [[unlikely]] {
    queue_.release(code);
    return fail(__LINE__, "the shader code does not fit");
  }
  ShaderModule* module = modules_.emplace(queue_, code, m, stage);
  if (module == nullptr) [[unlikely]] {
    queue_.release(code);
    return fail(__LINE__, "no memory for the shader module");
  }
  *out = module;
  return true;
}

g::IShaderModule* AmdNavi4xGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  if (!ready_) [[unlikely]] return refuse<g::IShaderModule>(__LINE__, "the device is not initialised");
  // What needs a feature the device does not offer is refused rather than run wrong.
  if (desc.rasterizer_ordered || desc.sample_shading || desc.writes_coverage || desc.writes_point_size || desc.tgsi_bindings.storage_count != 0 ||
      desc.tgsi_bindings.image_count != 0 || desc.tgsi_bindings.texel_count != 0 || desc.tgsi_bindings.constant_buffers != 0) [[unlikely]] {
    return refuse<g::IShaderModule>(__LINE__, "a shader that needs a feature the device does not offer");
  }
  ShaderModule* module = nullptr;
  if (!compile(desc.tgsi, desc.stage, &module)) [[unlikely]] return nullptr;
  return module;
}

void AmdNavi4xGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  ShaderModule* m = static_cast<ShaderModule*>(module);
  if (m == nullptr || m == clear_vs_ || m == clear_ps_ || !modules_.contains(m)) return;
  (void)modules_.erase(m);
}

bool AmdNavi4xGraphicsDevice::build_pipeline(const ShaderModule& vs, const ShaderModule& ps, const gd::RasterState& raster, Pipeline& out) {
  // Stages, link, the fixed-function state, then the pixel stage (its DB_SHADER_CONTROL replaces raster_registers').
  const gd::StageStatus v = gd::vertex_stage_registers(target_, vs.code_address(), vs.metadata(), config_.cu_mask, out.registers);
  if (v != gd::StageStatus::kOk) [[unlikely]] return fail(__LINE__, "the vertex stage registers were refused");
  if (gd::link_registers(vs.metadata(), ps.metadata(), out.registers) != gd::StageStatus::kOk) [[unlikely]] {
    return fail(__LINE__, "the pixel inputs could not be linked to the vertex parameters");
  }
  if (!gd::raster_registers(raster, out.registers)) [[unlikely]] return fail(__LINE__, "the raster state was refused");
  const Optional<uint32_t> depth = out.registers.find(gfx::kDbDepthControl), mask = out.registers.find(gfx::kCbTargetMask);
  const gd::StageStatus p = gd::pixel_stage_registers(target_, ps.code_address(), ps.metadata(), config_.cu_mask, out.registers);
  if (p != gd::StageStatus::kOk) [[unlikely]] return fail(__LINE__, "the pixel stage registers were refused");
  if (!out.registers.ok() || !depth || !mask) [[unlikely]] return fail(__LINE__, "no memory for the pipeline registers");
  out.depth_control = *depth;
  out.target_mask = *mask;
  out.color_format = ps.metadata().target[amd_isa::kTargetColorFormat];
  out.parameters = gd::vertex_parameters(vs.metadata());
  const uint32_t vs_rows = vs.metadata().constant_rows, ps_rows = ps.metadata().constant_rows;
  out.constant_rows = vs_rows > ps_rows ? vs_rows : ps_rows;
  if (uint64_t{out.constant_rows} * 16 > kGdPushConstantBytes) [[unlikely]] return fail(__LINE__, "the shaders read more constants than the device takes");
  return true;
}

g::IPipeline* AmdNavi4xGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return refuse<g::IPipeline>(__LINE__, "the device is not initialised");
  const ShaderModule* vs = static_cast<const ShaderModule*>(desc.vertex_shader);
  const ShaderModule* ps = static_cast<const ShaderModule*>(desc.fragment_shader);
  if (vs == nullptr || ps == nullptr || !modules_.contains(vs) || !modules_.contains(ps) || vs->stage() != g::ShaderStage::Vertex ||
      ps->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    return refuse<g::IPipeline>(__LINE__, "a pipeline needs a vertex and a fragment shader of this device");
  }
  // Geometry, tessellation and stream output need features the device does not have; drawing without them would be wrong, not less.
  if (desc.geometry_shader != nullptr || desc.hull_shader != nullptr || desc.domain_shader != nullptr || desc.stream_output_count != 0 ||
      desc.vertex_stores || desc.fragment_stores) [[unlikely]] {
    return refuse<g::IPipeline>(__LINE__, "geometry, tessellation, stream output and stores are not taken");
  }
  if (desc.texture_count > kGdTextureUnits || desc.varying_count > g::kMaxVaryings || desc.attribute_count > kGdVertexAttributes ||
      desc.cull_mode > g::CullMode::Front) [[unlikely]] {
    return refuse<g::IPipeline>(__LINE__, "more textures, varyings or attributes than the device takes");
  }
  const gpu::ShaderMetadata& vm = vs->metadata();
  const gpu::ShaderMetadata& pm = ps->metadata();
  if (desc.texture_count < 32 && (pm.samplers_used >> desc.texture_count) != 0) [[unlikely]] {
    return refuse<g::IPipeline>(__LINE__, "the fragment shader samples a unit beyond texture_count");
  }
  Pipeline* pipe = pipelines_.emplace(allocator_);
  if (pipe == nullptr) [[unlikely]] return refuse<g::IPipeline>(__LINE__, "no memory for the pipeline");
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    const uint32_t f = static_cast<uint32_t>(a.format);
    const uint32_t stride = a.slot == 0 ? desc.vertex_stride : a.slot < kGdVertexBuffers ? desc.slot_strides[a.slot] : 0;
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers || f > static_cast<uint32_t>(g::VertexFormat::Float4) || (a.offset & 3) != 0 ||
        a.offset >= 2048 || (stride & 3) != 0 || stride >= 16384 || (locations >> a.location & 1) != 0) [[unlikely]] {
      (void)pipelines_.erase(pipe);
      return refuse<g::IPipeline>(__LINE__, "a vertex attribute the device does not take (format, slot, offset, stride)");
    }
    locations |= 1u << a.location;
    PipelineAttribute& p = pipe->attributes[pipe->attribute_count++];
    p.location = a.location;
    p.offset = a.offset;
    p.slot = a.slot;
    p.format = static_cast<gd::BufferFormat>(f);
    p.components = static_cast<uint8_t>(f + 1);
    pipe->strides[a.slot] = stride;
  }
  if ((vm.attributes_used & ~locations) != 0) [[unlikely]] {
    (void)pipelines_.erase(pipe);
    return refuse<g::IPipeline>(__LINE__, "the vertex shader reads an input no attribute feeds");
  }
  pipe->texture_count = desc.texture_count;
  gd::RasterState raster;
  raster.cull = desc.cull_mode == g::CullMode::Back ? gd::Cull::kBack : desc.cull_mode == g::CullMode::Front ? gd::Cull::kFront : gd::Cull::kNone;
  raster.front_clockwise = desc.front_face == g::FrontFace::Clockwise;
  raster.depth_test = desc.depth_test;
  raster.depth_write = desc.depth_write;
  raster.depth_func = gd::CompareFunc::kLessEqual;   // (depth_compare belongs to kFeatureBlendState)
  raster.alpha_blend = desc.alpha_blend;
  raster.color_write = true;
  if (!build_pipeline(*vs, *ps, raster, *pipe)) [[unlikely]] {
    (void)pipelines_.erase(pipe);
    return nullptr;
  }
  return pipe;
}

void AmdNavi4xGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  Pipeline* p = static_cast<Pipeline*>(pipeline);
  if (p != nullptr && pipelines_.contains(p)) (void)pipelines_.erase(p);
}

g::ICommandBuffer* AmdNavi4xGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return refuse<g::ICommandBuffer>(__LINE__, "the device is not initialised");
  Commands* c = command_buffers_.emplace(allocator_);
  if (c == nullptr) [[unlikely]] return refuse<g::ICommandBuffer>(__LINE__, "no memory for the command buffer");
  return c;
}

void AmdNavi4xGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  Commands* c = static_cast<Commands*>(commands);
  if (c != nullptr && command_buffers_.contains(c)) (void)command_buffers_.erase(c);
}

bool AmdNavi4xGraphicsDevice::present(g::IImage* image) {
  (void)image;
  // The unit has no display engine (H6c): there is no screen to show the image on.
  return fail(__LINE__, "no display");
}

// ---------------------------------------------------------------- submit

struct AmdNavi4xGraphicsDevice::Encoder {
  explicit Encoder(allocators::IAllocator& allocator) : scratch(allocator) {}
  bool emit = false;              // false: the measuring walk (checks, data bytes and the IB bound); true: the walk that writes
  AmdCorePm4Writer* w = nullptr;
  ByteView data_cpu;
  uint64_t data_gpu = 0;
  uint64_t data_bytes = 0;
  uint64_t ib_bound = 0;
  uint64_t draws = 0;
  gd::RegList scratch;

  // `bytes` of the per-submit data (256-byte aligned); in the writing walk its CPU view and GPU address.
  [[nodiscard]] bool take(uint64_t bytes, ArrayView<uint32_t>* cpu, uint64_t* gpu) {
    bytes = align_up(bytes, kGdDrawDataAlign);
    const uint64_t at = data_bytes;
    data_bytes += bytes;
    if (!emit) return true;
    ByteView view;
    if (!data_cpu.try_subview(at, bytes, &view)) [[unlikely]] return false;
    *cpu = words_of(view);
    *gpu = data_gpu + at;
    return cpu->size() == bytes / 4;
  }
};

namespace {

struct VertexBinding {
  AmdNavi4xGraphicsDevice::Buffer* buffer = nullptr;
  uint64_t offset = 0;
};
struct TextureBinding {
  AmdNavi4xGraphicsDevice::Image* image = nullptr;
  bool linear = false, clamp_u = false, clamp_v = false;
};

struct WalkState {
  bool in_pass = false;
  AmdNavi4xGraphicsDevice::Image* color = nullptr;
  AmdNavi4xGraphicsDevice::Image* depth = nullptr;
  g::Extent2D extent;
  const AmdNavi4xGraphicsDevice::Pipeline* pipeline = nullptr;
  bool pipeline_dirty = true, viewport_dirty = true;
  VertexBinding vertex[kGdVertexBuffers];
  AmdNavi4xGraphicsDevice::Buffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  TextureBinding textures[kGdTextureUnits];
  ConstByteView constants;
  gd::ViewportBits viewport;
  g::Rect2D scissor;
  gd::Topology topology = gd::Topology::kTriangleList;
  int32_t emitted_topology = -1;
  uint32_t passes = 0;
  uint64_t fence_gpu = 0;   // the current pass's end-of-pass fence
};

gd::ViewportBits full_viewport(g::Extent2D e) {
  sf::Env env;
  gd::ViewportBits v;
  v.width = static_cast<uint32_t>(sf::from_int(sf::Format::F32, e.width, env));
  v.height = static_cast<uint32_t>(sf::from_int(sf::Format::F32, e.height, env));
  return v;
}

// The 11.4 vertex buffer descriptor of attribute `a` for a draw whose vertex 0 is element `base` of its buffer. False when the draw
// starts before the buffer (a negative vertex offset beyond the bind offset).
bool attribute_descriptor(const AmdNavi4xGraphicsDevice::PipelineAttribute& a, uint32_t stride, const VertexBinding& vb, int64_t base,
                          ArrayView<uint32_t> out4) {
  const int64_t start = static_cast<int64_t>(vb.offset) + base * static_cast<int64_t>(stride) + a.offset;
  if (start < 0) [[unlikely]] return false;
  const uint64_t size = vb.buffer->size(), element = 4u * a.components;
  gd::BufferDescriptor d;
  d.stride = stride;
  d.format = a.format;
  d.components = a.components;
  const uint64_t s = static_cast<uint64_t>(start);
  if (s >= size) {
    d.address = vb.buffer->gpu();   // nothing of the buffer is left: every fetch is out of range and reads 0
    d.num_records = 0;
  } else {
    const uint64_t left = size - s;
    const uint64_t records = stride == 0 ? left : left < element ? 0 : (left - element) / stride + 1;
    d.address = vb.buffer->gpu() + s;
    d.num_records = static_cast<uint32_t>(records > 0xFFFFFFFFull ? 0xFFFFFFFFull : records);
  }
  return gd::buffer_descriptor(d, out4);
}

}  // namespace

bool AmdNavi4xGraphicsDevice::walk(Commands& commands, Encoder& e) {
  WalkState s;
  AmdCorePm4Writer* w = e.w;
  const uint64_t ring = rings_.gpu + ring_layout_.attribute_offset;
  e.ib_bound = fixed_.emit_words() + gd::kPixelPipeStatWords + kFixedExtraWords;
  if (e.emit) {
    fixed_.emit(*w);
    gd::pixel_pipe_stat_control(*w, config_.rb_mask);
    gd::num_instances(*w, 1);   // (instancing is a feature the device does not offer: one instance a draw)
  }

  const auto emit_user_data = [&](uint64_t constants, uint64_t table, uint32_t parameters) -> bool {
    uint32_t gs[gd::kVsUserSgprs] = {static_cast<uint32_t>(constants), static_cast<uint32_t>(constants >> 32), static_cast<uint32_t>(table),
                                     static_cast<uint32_t>(table >> 32)};
    if (!gd::attribute_ring_descriptor(ring, parameters, ArrayView<uint32_t>(gs + 4, 4))) [[unlikely]] return false;
    const uint32_t ps[gd::kPsUserSgprs] = {gs[0], gs[1], gs[2], gs[3]};
    e.scratch.clear();
    e.scratch.set_run(gfx::kSpiShaderUserDataGs0, ArrayView<const uint32_t>(gs, gd::kVsUserSgprs));
    e.scratch.set_run(gfx::kSpiShaderUserDataPs0, ArrayView<const uint32_t>(ps, gd::kPsUserSgprs));
    e.scratch.emit(*w);
    return e.scratch.ok();
  };

  for (const g::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass: {
        if (s.in_pass) [[unlikely]] return fail(__LINE__, "a render pass inside a render pass");
        Image* color = c.pass.color ? own_image(c.pass.color) : nullptr;
        Image* depth = c.pass.depth ? own_image(c.pass.depth) : nullptr;
        if ((c.pass.color && (color == nullptr || color->depth() || (color->usage() & g::kImageColorAttachment) == 0)) ||
            (c.pass.depth && (depth == nullptr || !depth->depth())) || (color == nullptr && depth == nullptr)) [[unlikely]] {
          return fail(__LINE__, "a render pass target that is not an attachment of this device");
        }
        if (c.pass.level[0] != 0 || c.pass.level[g::kMaxColorTargets] != 0 || c.pass.first_layer[0] != 0 || c.pass.first_layer[g::kMaxColorTargets] != 0)
            [[unlikely]] {
          return fail(__LINE__, "a level or layer of an image with one");
        }
        const g::Extent2D extent = color ? color->extent() : depth->extent();
        if (depth && (depth->extent().width < extent.width || depth->extent().height < extent.height)) [[unlikely]] {
          return fail(__LINE__, "a depth target smaller than the pass");
        }
        s.in_pass = true;
        s.color = color;
        s.depth = depth;
        s.extent = extent;
        s.viewport = full_viewport(extent);
        s.scissor = g::Rect2D{0, 0, extent.width, extent.height};
        s.pipeline_dirty = s.viewport_dirty = true;
        ++s.passes;
        const bool clear_color = color && c.pass.clear_color, clear_depth = depth && c.pass.clear_depth;
        const uint32_t depth_bits = bits(c.pass.clear_depth_value);
        if (clear_depth && sf::is_nan(sf::Format::F32, depth_bits)) [[unlikely]] return fail(__LINE__, "a clear depth that is not a number");
        e.ib_bound += kPassWords + clear_stages_.emit_words();
        ArrayView<uint32_t> fence;
        uint64_t fence_gpu = 0;
        if (!e.take(kFenceBytes, &fence, &fence_gpu)) [[unlikely]] return fail(__LINE__, "the per-submit data does not hold the pass");
        ArrayView<uint32_t> clear;
        uint64_t clear_gpu = 0;
        if ((clear_color || clear_depth) && !e.take(kClearDataBytes, &clear, &clear_gpu)) [[unlikely]] {
          return fail(__LINE__, "the per-submit data does not hold the clear");
        }
        (void)fence;
        if (!e.emit) {
          if (clear_color || clear_depth) ++e.draws;
          break;
        }
        s.fence_gpu = fence_gpu;
        e.scratch.clear();
        if (color) {
          gd::ColorTarget t;
          t.address = color->gpu();
          t.width = color->extent().width;
          t.height = color->extent().height;
          t.pitch_texels = color->pitch_texels();
          t.format = color_format_of(color->format());
          if (!gd::color_target_registers(t, e.scratch)) [[unlikely]] return fail(__LINE__, "the colour target was refused");
        } else {
          gd::no_color_target(e.scratch);
        }
        if (depth) {
          if (!gd::depth_target_registers(gd::DepthTarget{depth->gpu(), depth->extent().width, depth->extent().height}, e.scratch)) [[unlikely]] {
            return fail(__LINE__, "the depth target was refused");
          }
        } else {
          gd::no_depth_target(e.scratch);
        }
        e.scratch.emit(*w);
        if (!e.scratch.ok()) [[unlikely]] return fail(__LINE__, "no memory for the target registers");
        if (!clear_color && !clear_depth) break;
        // The clear: a rectangle over the pass in clip space at the clear depth, coloured by the pixel shader's CONST[0], with the
        // depth test always passing and writing where depth is cleared and colour writes only where colour is.
        const uint32_t z = clear_depth ? depth_bits : 0;
        const uint32_t corners[6][2] = {{kMinusOne, kMinusOne}, {kOne, kMinusOne}, {kMinusOne, kOne}, {kMinusOne, kOne}, {kOne, kMinusOne}, {kOne, kOne}};
        const uint32_t vertices_at = kGdTableBytes / 4 + 4;
        for (uint32_t v = 0; v < 6; ++v) {
          clear[vertices_at + 4 * v + 0] = corners[v][0];
          clear[vertices_at + 4 * v + 1] = corners[v][1];
          clear[vertices_at + 4 * v + 2] = z;
          clear[vertices_at + 4 * v + 3] = kOne;
        }
        const g::Vec4 cv = c.pass.clear_color_value;
        clear[kGdTableBytes / 4 + 0] = bits(cv.x);
        clear[kGdTableBytes / 4 + 1] = bits(cv.y);
        clear[kGdTableBytes / 4 + 2] = bits(cv.z);
        clear[kGdTableBytes / 4 + 3] = bits(cv.w);
        gd::BufferDescriptor vb;
        vb.address = clear_gpu + uint64_t{vertices_at} * 4;
        vb.stride = 16;
        vb.num_records = 6;
        if (!gd::buffer_descriptor(vb, clear.subview(0, 4))) [[unlikely]] return fail(__LINE__, "the clear vertices were refused");
        gd::RasterState raster;
        raster.depth_test = clear_depth;
        raster.depth_write = clear_depth;
        raster.depth_func = gd::CompareFunc::kAlways;
        raster.color_write = clear_color;
        e.scratch.clear();
        e.scratch.append(clear_stages_);
        if (!gd::raster_registers(raster, e.scratch)) [[unlikely]] return fail(__LINE__, "the clear state was refused");
        const Optional<uint32_t> depth_control = e.scratch.find(gfx::kDbDepthControl), mask = e.scratch.find(gfx::kCbTargetMask);
        // (raster_registers wrote DB_SHADER_CONTROL after the pixel stage's: the clear shader neither kills nor writes depth, so its
        // value, early Z then late Z, is the same)
        binding_registers(clear_color_format_, mask ? *mask : 0, depth_control ? *depth_control : 0, color != nullptr, depth != nullptr, e.scratch);
        const gd::Rect whole{0, 0, extent.width, extent.height};
        if (!gd::viewport_registers(whole, whole, e.scratch)) [[unlikely]] return fail(__LINE__, "the clear viewport was refused");
        e.scratch.emit(*w);
        if (!e.scratch.ok() || !emit_user_data(clear_gpu + kGdTableBytes, clear_gpu, gd::vertex_parameters(clear_vs_->metadata()))) [[unlikely]] {
          return fail(__LINE__, "the clear registers were refused");
        }
        gd::primitive_type(*w, gd::Topology::kTriangleList);
        s.emitted_topology = static_cast<int32_t>(gd::Topology::kTriangleList);
        gd::draw_auto(*w, 6);
        ++e.draws;
        break;
      }
      case g::RecordedCommandType::EndRenderPass: {
        if (!s.in_pass) [[unlikely]] return fail(__LINE__, "the end of a render pass that did not begin");
        s.in_pass = false;
        if (e.emit) {
          // CB and DB flushed and invalidated at the end of the pipe, the CP waiting for it, then every cache invalidated: what the
          // pass wrote is in memory before the next pass (or the CPU) reads it.
          const uint32_t sequence = s.passes;
          w->release_mem(s.fence_gpu, sequence, 0);
          w->wait_memory(s.fence_gpu, sequence, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, kWaitInterval, amd_core::CpEngine::kPfp);
          acquire_all(*w);
        }
        break;
      }
      case g::RecordedCommandType::BindPipeline: {
        const Pipeline* p = static_cast<const Pipeline*>(c.pipeline);
        if (p != nullptr && !pipelines_.contains(p)) [[unlikely]] return fail(__LINE__, "a pipeline of another device");
        if (p != s.pipeline) s.pipeline_dirty = true;
        s.pipeline = p;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        Buffer* b = c.buffer ? own_buffer(c.buffer) : nullptr;
        if (c.unit >= kGdVertexBuffers || (c.buffer && b == nullptr) || (c.offset & 3) != 0) [[unlikely]] {
          return fail(__LINE__, "a vertex buffer of another device, slot or offset");
        }
        s.vertex[c.unit] = VertexBinding{b, c.offset};
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        Buffer* b = c.buffer ? own_buffer(c.buffer) : nullptr;
        const uint64_t size = c.index_type == g::IndexType::Uint32 ? 4 : 2;
        if ((c.buffer && b == nullptr) || c.offset % size != 0) [[unlikely]] return fail(__LINE__, "an index buffer of another device or offset");
        s.index = b;
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      }
      case g::RecordedCommandType::PushConstants: {
        ConstByteView bytes;
        if (!commands.constants().try_subview(c.constants_offset, c.constants_size, &bytes)) [[unlikely]] return fail(__LINE__, "the constants are not recorded");
        s.constants = bytes;
        break;
      }
      case g::RecordedCommandType::BindTexture: {
        Image* image = c.image ? own_image(c.image) : nullptr;
        if (c.unit >= kGdTextureUnits || image == nullptr || image->depth() || (image->usage() & g::kImageSampled) == 0) [[unlikely]] {
          return fail(__LINE__, "a texture that is not a sampled image of this device");
        }
        if (c.has_view && (c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0 || c.texture_view.first_layer != 0)) [[unlikely]] {
          return fail(__LINE__, "a texture view of a level, layer or kind the image does not have");
        }
        // Nearest or bilinear, repeat or clamp to the edge texel: the base interface (the other address modes need kFeatureAddressModes).
        s.textures[c.unit] = TextureBinding{image, c.sampler.filter == g::Filter::Linear, c.sampler.address_u != g::AddressMode::Repeat,
                                            c.sampler.address_v != g::AddressMode::Repeat};
        break;
      }
      case g::RecordedCommandType::SetViewport: {
        const g::Viewport& v = c.viewport;
        s.viewport = gd::ViewportBits{bits(v.x), bits(v.y), bits(v.width), bits(v.height), bits(v.min_depth), bits(v.max_depth)};
        if (!gd::viewport_words(s.viewport)) [[unlikely]] return fail(__LINE__, "a viewport outside +-32768 or depths outside 0..1");
        s.viewport_dirty = true;
        break;
      }
      case g::RecordedCommandType::SetScissor: {
        if (!s.in_pass) [[unlikely]] return fail(__LINE__, "a scissor outside a render pass");
        const int64_t x0 = c.scissor.x > 0 ? c.scissor.x : 0, y0 = c.scissor.y > 0 ? c.scissor.y : 0;
        int64_t x1 = int64_t{c.scissor.x} + c.scissor.width, y1 = int64_t{c.scissor.y} + c.scissor.height;
        x1 = x1 < s.extent.width ? x1 : s.extent.width;
        y1 = y1 < s.extent.height ? y1 : s.extent.height;
        s.scissor = g::Rect2D{static_cast<int32_t>(x0), static_cast<int32_t>(y0), x1 > x0 ? static_cast<uint32_t>(x1 - x0) : 0u,
                              y1 > y0 ? static_cast<uint32_t>(y1 - y0) : 0u};
        s.viewport_dirty = true;
        break;
      }
      case g::RecordedCommandType::SetTopology: {
        switch (c.topology) {
          case g::PrimitiveTopology::TriangleList: s.topology = gd::Topology::kTriangleList; break;
          case g::PrimitiveTopology::LineList: s.topology = gd::Topology::kLineList; break;
          case g::PrimitiveTopology::PointList: s.topology = gd::Topology::kPointList; break;
          default: return fail(__LINE__, "patches and adjacency need features the device does not offer");
        }
        break;
      }
      case g::RecordedCommandType::Draw:
      case g::RecordedCommandType::DrawIndexed: {
        const bool indexed = c.type == g::RecordedCommandType::DrawIndexed;
        const Pipeline* p = s.pipeline;
        if (!s.in_pass || p == nullptr) [[unlikely]] return fail(__LINE__, "a draw outside a render pass or without a pipeline");
        for (uint32_t i = 0; i < p->attribute_count; ++i) {
          if (s.vertex[p->attributes[i].slot].buffer == nullptr) [[unlikely]] return fail(__LINE__, "a draw without the vertex buffer of an attribute");
        }
        for (uint32_t u = 0; u < p->texture_count; ++u) {
          if (s.textures[u].image == nullptr) [[unlikely]] return fail(__LINE__, "a draw without a texture the pipeline samples");
        }
        uint64_t index_address = 0, max_indices = 0;
        if (indexed) {
          if (s.index == nullptr) [[unlikely]] return fail(__LINE__, "an indexed draw without an index buffer");
          const uint64_t size = s.index_type == g::IndexType::Uint32 ? 4 : 2;
          if (s.index_offset > s.index->size()) [[unlikely]] return fail(__LINE__, "an index buffer offset beyond the buffer");
          max_indices = (s.index->size() - s.index_offset) / size;
          if (c.first > max_indices || c.count > max_indices - c.first) [[unlikely]] return fail(__LINE__, "indices beyond the index buffer");
          index_address = s.index->gpu() + s.index_offset;
        }
        if (c.count == 0 || c.instance_count == 0) break;   // nothing to draw
        const int64_t base = indexed ? int64_t{c.vertex_offset} : int64_t{c.first};
        for (uint32_t i = 0; i < p->attribute_count; ++i) {
          const PipelineAttribute& a = p->attributes[i];
          if (int64_t(s.vertex[a.slot].offset) + base * int64_t(p->strides[a.slot]) + a.offset < 0) [[unlikely]] {
            return fail(__LINE__, "a vertex offset before the start of a vertex buffer");
          }
        }
        if (s.scissor.width == 0 || s.scissor.height == 0) break;   // the scissor leaves nothing of the pass
        e.ib_bound += kDrawWords + p->registers.emit_words();
        ArrayView<uint32_t> data;
        uint64_t data_gpu = 0;
        if (!e.take(kGdTableBytes + uint64_t{p->constant_rows} * 16, &data, &data_gpu)) [[unlikely]] {
          return fail(__LINE__, "the per-submit data does not hold the draw");
        }
        ++e.draws;
        if (!e.emit) break;
        // The descriptor table: V# of each attribute, T# and S# of each texture unit.
        for (uint32_t i = 0; i < p->attribute_count; ++i) {
          const PipelineAttribute& a = p->attributes[i];
          if (!attribute_descriptor(a, p->strides[a.slot], s.vertex[a.slot], base, data.subview(4 * a.location, 4))) [[unlikely]] {
            return fail(__LINE__, "a vertex buffer descriptor was refused");
          }
        }
        for (uint32_t u = 0; u < p->texture_count; ++u) {
          const TextureBinding& t = s.textures[u];
          gd::ImageDescriptor image;
          image.address = t.image->gpu();
          image.width = t.image->extent().width;
          image.height = t.image->extent().height;
          image.pitch_texels = t.image->pitch_texels();
          image.format = color_format_of(t.image->format());
          const ArrayView<uint32_t> sampler = data.subview((abi::kSamplerOffset + abi::kSamplerBytes * u) / 4, 4);
          if (!gd::image_descriptor(image, data.subview((abi::kImageOffset + abi::kImageBytes * u) / 4, 8)) ||
              !gd::sampler_descriptor(gd::SamplerDescriptor{t.linear, t.clamp_u}, sampler)) [[unlikely]] {
            return fail(__LINE__, "a texture descriptor was refused");
          }
          // (the encoder clamps both axes alike; the second axis takes its own mode)
          constexpr uint32_t kClampLastTexel = 2;
          sampler[0] = (sampler[0] & ~gfx::desc::kSqImgSampWord0_ClampY.place(7)) | gfx::desc::kSqImgSampWord0_ClampY.place(t.clamp_v ? kClampLastTexel : 0);
        }
        // The constants: what was pushed, the rows beyond it 0 (the data block is cleared before the walk).
        const uint64_t rows_bytes = uint64_t{p->constant_rows} * 16;
        const uint64_t copy = s.constants.size() < rows_bytes ? s.constants.size() : rows_bytes;
        for (uint64_t k = 0; k + 4 <= copy; k += 4) {
          data[kGdTableBytes / 4 + k / 4] = uint32_t{s.constants[k]} | uint32_t{s.constants[k + 1]} << 8 | uint32_t{s.constants[k + 2]} << 16 |
                                            uint32_t{s.constants[k + 3]} << 24;
        }
        e.scratch.clear();
        if (s.pipeline_dirty) {
          e.scratch.append(p->registers);
          binding_registers(p->color_format, p->target_mask, p->depth_control, s.color != nullptr, s.depth != nullptr, e.scratch);
        }
        if (s.viewport_dirty || s.pipeline_dirty) {
          // (a clear in between left its own viewport)
          const gd::Rect scissor{s.scissor.x, s.scissor.y, s.scissor.width, s.scissor.height};
          if (!gd::viewport_float_registers(s.viewport, scissor, e.scratch)) [[unlikely]] return fail(__LINE__, "the viewport was refused");
        }
        e.scratch.emit(*w);
        if (!e.scratch.ok()) [[unlikely]] return fail(__LINE__, "no memory for the draw registers");
        s.pipeline_dirty = s.viewport_dirty = false;
        if (!emit_user_data(data_gpu + kGdTableBytes, data_gpu, p->parameters)) [[unlikely]] return fail(__LINE__, "the user data was refused");
        if (s.emitted_topology != static_cast<int32_t>(s.topology)) {
          gd::primitive_type(*w, s.topology);
          s.emitted_topology = static_cast<int32_t>(s.topology);
        }
        if (indexed) {
          gd::draw_indexed(*w, s.index_type == g::IndexType::Uint32 ? gd::IndexType::k32 : gd::IndexType::k16, index_address,
                           static_cast<uint32_t>(max_indices > 0xFFFFFFFFull ? 0xFFFFFFFFull : max_indices), c.first, c.count);
        } else {
          gd::draw_auto(*w, c.count);
        }
        break;
      }
      default:
        // Queries, compute, stream output, storage, resolves, copies and the per-sample, multi-view and shading-rate state belong to
        // features the device does not offer: as the interface says, it ignores them.
        break;
    }
    if (e.emit && !w->ok()) [[unlikely]] return fail(__LINE__, "the IB is longer than its bound");
  }
  if (s.in_pass) [[unlikely]] return fail(__LINE__, "a render pass that does not end");
  return true;
}

bool AmdNavi4xGraphicsDevice::submit(g::ICommandBuffer* commands) {
  if (!ready_) [[unlikely]] return fail(__LINE__, "the device is not initialised");
  Commands* c = static_cast<Commands*>(commands);
  if (c == nullptr || !command_buffers_.contains(c)) [[unlikely]] return fail(__LINE__, "a command buffer of another device");
  if (!c->end()) [[unlikely]] return fail(__LINE__, "the recording failed");
  error_ = "";
  failure_line_ = 0;

  // First walk: every check, the data the draws need and the most IB words.
  Encoder measure(allocator_);
  if (!walk(*c, measure)) [[unlikely]] return false;
  const uint64_t ib_words = align_up(measure.ib_bound, kGdIbAlignDwords);
  if (ib_words > kGdMaxIbDwords) [[unlikely]] return fail(__LINE__, "the IB would be longer than INDIRECT_BUFFER takes");

  GdMemory data, ib;
  if (measure.data_bytes != 0 && !queue_.allocate(measure.data_bytes, kGdDrawDataAlign, &data)) [[unlikely]] {
    return fail(__LINE__, "no memory for the per-submit data");
  }
  if (!queue_.allocate(ib_words * 4, 256, &ib)) [[unlikely]] {
    if (data.valid()) queue_.release(data);
    return fail(__LINE__, "no memory for the IB");
  }
  const auto release = [&]() {
    if (data.valid()) queue_.release(data);
    queue_.release(ib);
  };
  if (data.valid()) data.cpu.fill(0);
  const ArrayView<uint32_t> words = words_of(ib.cpu);
  if (words.size() < ib_words) [[unlikely]] {
    release();
    return fail(__LINE__, "the IB memory is not word aligned");
  }
  AmdCorePm4Writer writer(words.first(ib_words), amd_core::CpGeneration::kGfx12);
  Encoder encoder(allocator_);
  encoder.emit = true;
  encoder.w = &writer;
  encoder.data_cpu = data.cpu;
  encoder.data_gpu = data.gpu;
  if (!walk(*c, encoder)) [[unlikely]] {
    release();
    return false;
  }
  if (encoder.data_bytes != measure.data_bytes || !writer.ok()) [[unlikely]] {
    release();
    return fail(__LINE__, "the two walks disagree");
  }
  const uint32_t used = writer.written();
  const uint32_t padded = static_cast<uint32_t>(align_up(used == 0 ? 1 : used, kGdIbAlignDwords));
  writer.pad(padded - used);
  if (!writer.ok()) [[unlikely]] {
    release();
    return fail(__LINE__, "the IB padding does not fit");
  }
  const bool ran = queue_.run(ib.gpu, padded);
  release();
  if (!ran) [[unlikely]] return fail(__LINE__, "the graphics ring did not run the IB");
  ++submits_;
  draws_ += encoder.draws;
  return true;
}

}  // namespace hardware::amd_navi4x

#endif  // AMD_NAVI4X_GRAPHICS_DEVICE
