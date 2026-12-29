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
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dGraphicsDevice.hpp"

#if defined(VC4_V3D_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/BuiltinShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"

namespace hardware::vc4_v3d {

using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;
namespace sf = emulation::softfloat;

namespace {

constexpr uint32_t kCpp = 4;                       // every image: B8G8R8A8 colour, or 24-bit Z with 8-bit stencil
constexpr uint32_t kFloatOne = 0x3f800000, kFloat255 = 0x437f0000;
constexpr uint32_t kPositionWords = kBuiltinPositionWords;
constexpr uint32_t kCoordinateShader = 0, kColorVertexShader = 1, kTexturedVertexShader = 2;

uint32_t fmul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t fadd(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t float_of_uint(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
// a >= b for a float a (NaN: false) and a non-negative float b, on bit patterns: non-negative floats order as their patterns.
bool at_least(uint32_t a, uint32_t b) { return (a & 0x80000000u) == 0 && a <= 0x7f800000u && a >= b; }

// round(clamp(f, 0, 1) * 255); NaN gives 0.
uint8_t unorm8(uint32_t f) {
  if (sf::is_nan(sf::Format::F32, f) || (f & 0x80000000u) != 0) return 0;
  sf::Env env;
  const uint64_t value = sf::to_integer_saturating(sf::Format::F32, fmul(f, kFloat255), sf::Rounding::NearestEven, 32, true, 0, env);
  return static_cast<uint8_t>(value > 255 ? 255 : value);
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

// Float1..Float4 only (kFeatureVertexFormats is not offered): the component count, or 0.
uint32_t float_components(graphics::VertexFormat format) {
  const uint32_t value = static_cast<uint32_t>(format);
  return value <= static_cast<uint32_t>(graphics::VertexFormat::Float4) ? value + 1 : 0;
}

bool wrap_of(graphics::AddressMode mode, Wrap* out) {
  switch (mode) {
    case graphics::AddressMode::Repeat: *out = Wrap::Repeat; return true;
    case graphics::AddressMode::ClampToEdge: *out = Wrap::Clamp; return true;
    default: return false;   // kFeatureAddressModes is not offered
  }
}

constexpr bool power_of_two(uint32_t n) { return n != 0 && (n & (n - 1)) == 0; }

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "job failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------------------

// Vertex and index data: the CPU reads it at submit (the vertex half of the built-in programs runs there), so it lives in ordinary memory.
class Vc4V3dGdBuffer final : public graphics::IBuffer {
 public:
  Vc4V3dGdBuffer(allocators::IAllocator& allocator, uint64_t size) : bytes_(allocator), size_(size) {}
  [[nodiscard]] bool init() { return bytes_.put_zeros(size_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return bytes_.writable_view(); }
  void unmap() override {}
  ConstByteView contents() const { return bytes_.view(); }

 private:
  ByteBuffer bytes_;
  uint64_t size_;
};

class Vc4V3dGdImage final : public graphics::IImage {
 public:
  Vc4V3dGdImage(Vc4V3dDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~Vc4V3dGdImage() {
    if (gpu_) (void)device_.destroy_buffer(gpu_);   // (an image is not in use: submit() waited for every job)
  }

  // Lays the image out (a mip chain of T/LT levels, section 9) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.stencil || desc_.centre_samples ||
        desc_.mip_levels == 0) [[unlikely]]
      return false;
    const uint32_t usage = desc_.usage;
    constexpr uint32_t kColorUses = graphics::kImageColorAttachment | graphics::kImageSampled | graphics::kImagePresent;
    if (desc_.format == Format::D32Float) {
      // The tile buffer's Z/stencil, stored by the general store (never sampled or read by the CPU: limits.sampled_depth is false).
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & ~kColorUses) != 0 || usage == 0) [[unlikely]] return false;
    } else {
      return false;
    }
    // More than one level: power-of-two sides, where Mesa's chain rule (the hardware's) and the interface's halving agree.
    if (desc_.mip_levels > 1 && (!power_of_two(w) || !power_of_two(h))) [[unlikely]] return false;
    TextureShape shape;
    shape.width = w;
    shape.height = h;
    shape.levels = desc_.mip_levels;
    shape.cpp = kCpp;
    const Optional<MipChain> chain = mip_chain(shape);
    if (!chain.has_value() || chain.value().bytes > kMaxBufferBytes) [[unlikely]] return false;
    chain_ = chain.value();
    if (device_.create_buffer(static_cast<uint32_t>(chain_.bytes), BufferKind::User, &gpu_) != BufferError::None) [[unlikely]] {
      gpu_ = nullptr;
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
    const uint32_t w = level_width(level), h = level_height(level);
    if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
    const ByteView bytes = gpu_->view();
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const Optional<uint64_t> at = texel_offset(level, x, y);
        if (!at.has_value()) [[unlikely]] return false;
        write_le32(bytes, at.value(), pixels[uint64_t{y} * w + x]);
      }
    }
    gpu_->clean();
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = level_width(level), h = level_height(level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    gpu_->invalidate();
    const ConstByteView bytes = gpu_->view();
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const Optional<uint64_t> at = texel_offset(level, x, y);
        if (!at.has_value()) [[unlikely]] return false;
        out[uint64_t{y} * w + x] = read_le32(bytes, at.value());
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  uint32_t usage() const { return desc_.usage; }
  Vc4V3dBuffer* gpu() const { return gpu_; }
  const MipChain& chain() const { return chain_; }
  // The surface offset and layout of level 0 (a render target, a texture's base).
  uint32_t base_offset() const { return static_cast<uint32_t>(chain_.offsets[0]); }
  Layout base_layout() const { return chain_.layouts[0]; }
  uint32_t level_width(uint32_t level) const { return level_extent(desc_.extent.width, level, LevelRule::Mesa); }
  uint32_t level_height(uint32_t level) const { return level_extent(desc_.extent.height, level, LevelRule::Mesa); }

 private:
  Optional<uint64_t> texel_offset(uint32_t level, uint32_t x, uint32_t y) const {
    const Optional<uint64_t> in_level = element_offset(chain_.layouts[level], kCpp, level_width(level), level_height(level), x, y);
    if (!in_level.has_value()) [[unlikely]] return {};
    const uint64_t at = chain_.offsets[level] + in_level.value();
    if (at > gpu_->view().size() || gpu_->view().size() - at < kCpp) [[unlikely]] return {};
    return at;
  }

  Vc4V3dDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false;
  MipChain chain_;
  Vc4V3dBuffer* gpu_ = nullptr;
};

class Vc4V3dGdShaderModule final : public graphics::IShaderModule {
 public:
  Vc4V3dGdShaderModule(graphics::ShaderStage stage, GdProgram program, bool matrix_rows, bool flip_y)
      : stage_(stage), program_(program), matrix_rows_(matrix_rows), flip_y_(flip_y) {}
  graphics::ShaderStage stage() const override { return stage_; }
  GdProgram program() const { return program_; }
  bool matrix_rows() const { return matrix_rows_; }
  bool flip_y() const { return flip_y_; }

 private:
  graphics::ShaderStage stage_;
  GdProgram program_;
  bool matrix_rows_, flip_y_;
};

class Vc4V3dGdPipeline final : public graphics::IPipeline {
 public:
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  GdProgram program = GdProgram::Colored;
  bool matrix_rows = false, flip_y = false;
  uint32_t stride = 0;
  uint32_t position_offset = 0, position_components = 0;
  uint32_t varying_offset = 0, varying_components = 0;   // 0: not given (the defaults 0, 0, 0, 1)
  graphics::CullMode cull = graphics::CullMode::Back;
  graphics::FrontFace front = graphics::FrontFace::CounterClockwise;
  bool depth_test = false, depth_write = false, blend = false;
};

// --- The device ------------------------------------------------------------------------------------------------------------------------------------

struct Vc4V3dGraphicsDevice::PassState {
  bool in_pass = false;
  Vc4V3dGdImage* color = nullptr;
  Vc4V3dGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  bool first_job = true;
  bool clear_color = false, clear_depth = false;
  graphics::Vec4 clear_value;
  uint32_t clear_depth_bits = kFloatOne;

  const Vc4V3dGdPipeline* pipeline = nullptr;
  const Vc4V3dGdBuffer* vertex = nullptr;
  uint64_t vertex_offset = 0;
  const Vc4V3dGdBuffer* index = nullptr;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint64_t index_offset = 0;
  ConstByteView constants;
  Vc4V3dGdImage* texture = nullptr;
  graphics::SamplerDesc sampler;
  bool viewport_set = false, scissor_set = false;
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;

  // The draw being emitted.
  uint32_t fs = 0, vs = 0, varyings = 0;
  uint32_t vertex_bytes = 0;
  ViewportState view;
  TextureWords texture_words;
};

struct Vc4V3dGraphicsDevice::DrawSource {
  ConstByteView vertices;   // the vertex buffer from its bound offset
  ConstByteView indices;    // the index buffer from its bound offset (indexed draws)
  uint32_t index_bytes = 2;
  uint32_t matrix[16] = {};
};

Vc4V3dGraphicsDevice::Vc4V3dGraphicsDevice(allocators::IAllocator& allocator, Vc4V3dDevice& device)
    : allocator_(allocator), device_(device), bcl_(allocator), records_(allocator), uniforms_(allocator), staging_(allocator),
      job_buffers_(allocator), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {}

Vc4V3dGraphicsDevice::~Vc4V3dGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_shaders();
}

void Vc4V3dGraphicsDevice::release_shaders() {
  for (Vc4V3dBuffer*& shader : shaders_) {
    if (shader) (void)device_.destroy_buffer(shader);   // (no job holds it: every submit waited)
    shader = nullptr;
  }
  ready_ = false;
}

bool Vc4V3dGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started()) [[unlikely]] return false;
  struct Program {
    BuiltinShader shader;
    BuiltinShaderOptions options;
  };
  Program programs[kShaderCount];
  programs[kCoordinateShader] = {BuiltinShader::Coordinate, {}};
  programs[kColorVertexShader] = {BuiltinShader::Vertex, {}};
  programs[kColorVertexShader].options.varyings = kColorVaryings;
  programs[kTexturedVertexShader] = {BuiltinShader::Vertex, {}};
  programs[kTexturedVertexShader].options.varyings = kTexturedVaryings;
  for (uint32_t variant = 0; variant < 8; ++variant) {
    {
      {
        const GdProgram program = variant & 4 ? GdProgram::Textured : GdProgram::Colored;
        const bool depth = (variant & 2) != 0, blend = (variant & 1) != 0;
        Program& p = programs[fragment_shader_index(program, depth, blend)];
        p.shader = program == GdProgram::Textured ? BuiltinShader::Textured : BuiltinShader::VaryingColor;
        p.options.depth = depth;
        p.options.blend = blend;
      }
    }
  }
  List<uint64_t> words(allocator_);
  ByteBuffer code(allocator_);
  for (uint32_t i = 0; i < kShaderCount; ++i) {
    words.clear();
    code.clear();
    if (!build_builtin_shader(programs[i].shader, programs[i].options, words)) [[unlikely]] {
      release_shaders();
      return false;
    }
    for (uint64_t word : words) {
      if (!code.put32(static_cast<uint32_t>(word)) || !code.put32(static_cast<uint32_t>(word >> 32))) [[unlikely]] {
        release_shaders();
        return false;
      }
    }
    if (device_.create_shader_buffer(code.view(), &shaders_[i]) != BufferError::None || !shaders_[i]->shader()) [[unlikely]] {
      shaders_[i] = nullptr;
      release_shaders();
      return false;
    }
    uniform_bytes_[i] = shaders_[i]->shader()->uniforms_src_size;
  }
  ready_ = true;
  return true;
}

graphics::DeviceInfo Vc4V3dGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Broadcom VideoCore IV 3D (V3D 2.x)";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines;
  d.limits.vertex_attributes = 2;   // the position and the colour or texture coordinate
  d.limits.varyings = 1;            // one vec4 (the colour) or its first two components (the coordinate)
  d.limits.texture_units = 1;
  d.limits.color_targets = 1;
  d.limits.vertex_buffers = 1;
  return d;
}

Vc4V3dBuffer* Vc4V3dGraphicsDevice::image_buffer(const graphics::IImage* image) const {
  const Vc4V3dGdImage* i = static_cast<const Vc4V3dGdImage*>(image);
  return i && images_.contains(i) ? i->gpu() : nullptr;
}

graphics::IBuffer* Vc4V3dGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex;
  if (!ready_ || size == 0 || size > kMaxBufferBytes || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  Vc4V3dGdBuffer* buffer = buffers_.emplace(allocator_, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}

void Vc4V3dGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  Vc4V3dGdBuffer* b = static_cast<Vc4V3dGdBuffer*>(buffer);
  if (b && buffers_.contains(b)) buffers_.erase(b);
}

graphics::IImage* Vc4V3dGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  Vc4V3dGdImage* image = images_.emplace(device_, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    images_.erase(image);
    return nullptr;
  }
  return image;
}

void Vc4V3dGraphicsDevice::destroy_image(graphics::IImage* image) {
  Vc4V3dGdImage* i = static_cast<Vc4V3dGdImage*>(image);
  if (i && images_.contains(i)) images_.erase(i);
}

graphics::IShaderModule* Vc4V3dGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  // What the built-in programs do not have: refused rather than ignored.
  if (desc.writes_point_size || desc.rasterizer_ordered || desc.sample_shading || desc.writes_coverage || desc.writes_depth) [[unlikely]] {
    shader_message_ = "the module asks for a feature the device does not offer";
    return nullptr;
  }
  using graphics::EuProgram;
  using graphics::QpuProgram;
  using graphics::ShaderStage;
  bool found = false;
  GdProgram program = GdProgram::Colored;
  if (desc.stage == ShaderStage::Vertex) {
    if (desc.qpu_program == QpuProgram::ColoredVertex) found = true;
    else if (desc.qpu_program == QpuProgram::None && desc.eu_program == EuProgram::TexturedVertex) found = true, program = GdProgram::Textured;
  } else if (desc.stage == ShaderStage::Fragment) {
    if (desc.qpu_program == QpuProgram::ColoredFragment) found = true;
    else if (desc.qpu_program == QpuProgram::None && desc.eu_program == EuProgram::TexturedFragment) found = true, program = GdProgram::Textured;
  }
  if (!found) [[unlikely]] {
    // TGSI needs a TGSI-to-QPU compiler, which the unit does not have (status file, open gaps).
    shader_message_ = "no built-in QPU program for this module (V3D 2.x has no TGSI compiler)";
    return nullptr;
  }
  const bool matrix_rows = program == GdProgram::Colored && desc.qpu_matrix_rows;
  const bool flip_y = program == GdProgram::Colored && desc.qpu_flip_y;
  return modules_.emplace(desc.stage, program, matrix_rows, flip_y);
}

void Vc4V3dGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  Vc4V3dGdShaderModule* m = static_cast<Vc4V3dGdShaderModule*>(module);
  if (m && modules_.contains(m)) modules_.erase(m);
}

graphics::IPipeline* Vc4V3dGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const Vc4V3dGdShaderModule* vs = static_cast<const Vc4V3dGdShaderModule*>(desc.vertex_shader);
  const Vc4V3dGdShaderModule* fs = static_cast<const Vc4V3dGdShaderModule*>(desc.fragment_shader);
  if (!vs || !fs || !modules_.contains(vs) || !modules_.contains(fs)) [[unlikely]] return nullptr;
  if (vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment || vs->program() != fs->program()) [[unlikely]]
    return nullptr;
  const bool textured = vs->program() == GdProgram::Textured;
  if (desc.texture_count != (textured ? 1u : 0u)) [[unlikely]] return nullptr;
  // Features the device does not announce: refused, not ignored.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.stencil.enable || desc.blend.custom ||
      desc.independent_blend || desc.color_target_count != 1 || desc.multisample || desc.alpha_to_coverage || desc.clip_distances != 0 ||
      desc.cull_distances != 0 || desc.conservative || desc.fill_mode != graphics::FillMode::Solid || desc.depth_bias.enabled() ||
      !desc.depth_clip || desc.separate_back_stencil || desc.logic_op_enable || desc.line_mode != graphics::LineMode::Aliased ||
      desc.forced_samples != 0 || desc.points.enable || desc.vertex_stores || desc.fragment_stores || desc.geometry_stores ||
      desc.tessellation_stores || desc.depth_bias_modes != 0 || desc.attribute_count > graphics::kMaxVertexAttributes) [[unlikely]]
    return nullptr;
  Vc4V3dGdPipeline p;
  p.program = vs->program();
  p.matrix_rows = vs->matrix_rows();
  p.flip_y = vs->flip_y();
  p.stride = desc.vertex_stride;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const graphics::VertexAttribute& a = desc.attributes[i];
    const uint32_t components = float_components(a.format);
    if (a.location >= 2 || a.slot != 0 || a.per_instance || components == 0) [[unlikely]] return nullptr;
    if (a.location == 0) {
      if (p.position_components != 0) [[unlikely]] return nullptr;
      p.position_offset = a.offset;
      p.position_components = components;
    } else {
      if (p.varying_components != 0) [[unlikely]] return nullptr;
      p.varying_offset = a.offset;
      p.varying_components = components;
    }
  }
  if (p.position_components == 0) [[unlikely]] return nullptr;
  p.cull = desc.cull_mode;
  p.front = desc.front_face;
  p.depth_test = desc.depth_test;
  p.depth_write = desc.depth_test && desc.depth_write;
  p.blend = desc.alpha_blend;
  return pipelines_.emplace(p);
}

void Vc4V3dGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  Vc4V3dGdPipeline* p = static_cast<Vc4V3dGdPipeline*>(pipeline);
  if (p && pipelines_.contains(p)) pipelines_.erase(p);
}

graphics::ICommandBuffer* Vc4V3dGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}

void Vc4V3dGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  Vc4V3dGdCommands* c = static_cast<Vc4V3dGdCommands*>(commands);
  if (c && recorders_.contains(c)) recorders_.erase(c);
}

bool Vc4V3dGraphicsDevice::present(graphics::IImage* image) {
  Vc4V3dGdImage* i = static_cast<Vc4V3dGdImage*>(image);
  if (!display_ || !i || !images_.contains(i) || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

// --- Submission ------------------------------------------------------------------------------------------------------------------------------------

uint32_t Vc4V3dGraphicsDevice::job_buffer(Vc4V3dBuffer* buffer) {
  for (uint64_t i = 0; i < job_buffers_.count(); ++i)
    if (job_buffers_[i] == buffer) return static_cast<uint32_t>(i);
  if (!job_buffers_.push_back(buffer)) [[unlikely]] return UINT32_MAX;
  return static_cast<uint32_t>(job_buffers_.count() - 1);
}

bool Vc4V3dGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  Vc4V3dGdImage* color = static_cast<Vc4V3dGdImage*>(pass.color);
  Vc4V3dGdImage* depth = static_cast<Vc4V3dGdImage*>(pass.depth);
  if ((color && (!images_.contains(color) || color->depth() || !(color->usage() & graphics::kImageColorAttachment))) ||
      (depth && (!images_.contains(depth) || !depth->depth()))) [[unlikely]]
    return fail(GdFailure::BadPass);
  if (!color && !depth) [[unlikely]] return fail(GdFailure::BadPass);
  for (graphics::IImage* extra : pass.extra_colors)
    if (extra) [[unlikely]] return fail(GdFailure::BadPass);   // one colour target
  for (uint32_t i = 0; i <= graphics::kMaxColorTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.level[i] != 0 || pass.layer_count[i] != 1) [[unlikely]] return fail(GdFailure::BadPass);
  const graphics::Extent2D e = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != e.width || depth->extent().height != e.height)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.width = e.width;
  s.height = e.height;
  s.first_job = true;
  s.clear_color = color && pass.clear_color;
  s.clear_depth = depth && pass.clear_depth;
  s.clear_value = pass.clear_color_value;
  s.clear_depth_bits = bits_of(pass.clear_depth_value);
  start_job(s);
  return true;
}

void Vc4V3dGraphicsDevice::start_job(PassState&) {
  bcl_.clear();
  records_.clear();
  uniforms_.clear();
  staging_.clear();
  job_buffers_.clear();
  budget_.reset();
  record_count_ = 0;
  job_draws_ = 0;
}

bool Vc4V3dGraphicsDevice::run_job(PassState& s) {
  const bool clears = s.first_job && (s.clear_color || s.clear_depth);
  if (job_draws_ == 0 && !clears) return true;   // nothing to draw and the targets keep what they hold
  submit_ = Vc4V3dSubmit{};
  Vc4V3dBuffer* staging = nullptr;
  if (job_draws_ != 0) {
    bcl_.increment_semaphore();
    bcl_.flush();
    if (!bcl_.ok()) [[unlikely]] return fail(GdFailure::OutOfMemory);
    // The staging buffer is the job's buffer 0 (the records and index packets were built with that index).
    if (staging_.size() == 0 || staging_.size() > kMaxBufferBytes) [[unlikely]] return fail(GdFailure::OutOfMemory);
    const BufferError error = device_.create_buffer(static_cast<uint32_t>(staging_.size()), BufferKind::User, &staging);
    if (error != BufferError::None) [[unlikely]] return fail(GdFailure::OutOfMemory);
    (void)staging->view().first(staging_.size()).copy_from(staging_.view());
    staging->clean();
    job_buffers_[0] = staging;
    submit_.bin_cl = bcl_.bytes();
    submit_.shader_rec = records_.view();
    submit_.uniforms = uniforms_.view();
    submit_.shader_rec_count = record_count_;
  } else if (job_buffers_.count() == 0 && !job_buffers_.push_back(nullptr)) [[unlikely]] {
    return fail(GdFailure::OutOfMemory);
  }
  submit_.width = static_cast<uint16_t>(s.width);
  submit_.height = static_cast<uint16_t>(s.height);
  submit_.max_x_tile = static_cast<uint8_t>((s.width + kGdTileBytes - 1) / kGdTileBytes - 1);
  submit_.max_y_tile = static_cast<uint8_t>((s.height + kGdTileBytes - 1) / kGdTileBytes - 1);
  submit_.flags = clears ? kSubmitUseClearColor : 0;
  if (s.color) {
    const uint32_t index = job_buffer(s.color->gpu());
    if (index == UINT32_MAX) [[unlikely]] return fail(GdFailure::OutOfMemory);
    const uint16_t layout = static_cast<uint16_t>(s.color->base_layout());
    submit_.color_write.hindex = index;
    submit_.color_write.offset = s.color->base_offset();
    submit_.color_write.bits = static_cast<uint16_t>(kRenderColorRgba8888 << kRenderColorFormatShift | layout << kRenderMemoryFormatShift);
    if (!(clears && s.clear_color)) {
      submit_.color_read.hindex = index;
      submit_.color_read.offset = s.color->base_offset();
      submit_.color_read.bits =
          static_cast<uint16_t>(kGeneralBufferColor | layout << 4 | packet::kLoadTileBufferGeneral_PixelColorFormat_Rgba8888 << 8);
    }
  }
  if (s.depth) {
    const uint32_t index = job_buffer(s.depth->gpu());
    if (index == UINT32_MAX) [[unlikely]] return fail(GdFailure::OutOfMemory);
    const uint16_t bits = static_cast<uint16_t>(kGeneralBufferZStencil | static_cast<uint16_t>(s.depth->base_layout()) << 4);
    submit_.zs_write.hindex = index;
    submit_.zs_write.offset = s.depth->base_offset();
    submit_.zs_write.bits = bits;
    if (!(clears && s.clear_depth)) {
      submit_.zs_read.hindex = index;
      submit_.zs_read.offset = s.depth->base_offset();
      submit_.zs_read.bits = bits;
    }
  }
  if (clears) {
    const graphics::Vec4 c = s.clear_value;
    const ClearValues values = clear_values(ColorTarget::Bgra8888, unorm8(bits_of(c.x)), unorm8(bits_of(c.y)), unorm8(bits_of(c.z)),
                                            unorm8(bits_of(c.w)), s.clear_depth_bits, 0);
    submit_.clear_color[0] = values.color[0];
    submit_.clear_color[1] = values.color[1];
    submit_.clear_z = values.z;
    submit_.clear_s = values.stencil;
  }
  // A render-only job has no staging buffer: its slot 0 is dropped from the list.
  ArrayView<Vc4V3dBuffer* const> buffers = job_buffers_.view();
  if (!staging) buffers = buffers.subview(1);
  if (!staging) {
    // (surface indices were taken with the empty slot 0 in place)
    if (submit_.color_write.hindex != kNoSurface) --submit_.color_write.hindex;
    if (submit_.color_read.hindex != kNoSurface) --submit_.color_read.hindex;
    if (submit_.zs_write.hindex != kNoSurface) --submit_.zs_write.hindex;
    if (submit_.zs_read.hindex != kNoSurface) --submit_.zs_read.hindex;
  }
  uint64_t seqno = 0;
  const SubmitError error = device_.submit(submit_, buffers, 0, &seqno);
  bool ok = true;
  if (error != SubmitError::None) [[unlikely]] {
    ok = fail(error == SubmitError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::SubmitRefused);
  } else {
    ++jobs_;
    if (device_.wait(seqno, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] ok = fail(GdFailure::JobFailed);
  }
  if (staging) {
    // (a job that did not finish still holds it: the device frees it when the job is retired)
    (void)device_.destroy_buffer(staging);
    job_buffers_[0] = nullptr;
  }
  s.first_job = false;
  return ok;
}

bool Vc4V3dGraphicsDevice::stage_vertices(const PassState& s, const DrawSource& source, uint64_t first, uint64_t count, bool from_indices,
                                          int64_t base, uint64_t* offset) {
  const Vc4V3dGdPipeline& p = *s.pipeline;
  if (!staging_.put_zeros((16 - staging_.size() % 16) % 16)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  *offset = staging_.size();
  if (staging_.size() > kMaxBufferBytes || count > (kMaxBufferBytes - staging_.size()) / s.vertex_bytes) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!staging_.reserve_more(count * s.vertex_bytes)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  for (uint64_t k = 0; k < count; ++k) {
    int64_t vertex = 0;
    if (from_indices) {
      const uint64_t at = (first + k) * source.index_bytes;
      if (at > source.indices.size() || source.indices.size() - at < source.index_bytes) [[unlikely]] return fail(GdFailure::BadDraw);
      const uint32_t index = source.index_bytes == 2 ? uint32_t(source.indices[at]) | uint32_t(source.indices[at + 1]) << 8
                                                     : read_le32(source.indices, at);
      vertex = int64_t{index} + base;
    } else {
      vertex = static_cast<int64_t>(first + k) + base;
    }
    if (vertex < 0) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t at = static_cast<uint64_t>(vertex) * p.stride;
    // The position (x, y, z, 1) through the matrix (column-major words: m[4c + i]).
    uint32_t in[4] = {0, 0, 0, kFloatOne};
    ConstByteView element;
    if (!source.vertices.try_subview(at + p.position_offset, 4ull * p.position_components, &element)) [[unlikely]] return fail(GdFailure::BadDraw);
    for (uint32_t c = 0; c < p.position_components && c < 3; ++c) in[c] = read_le32(element, 4ull * c);
    uint32_t words[kPositionWords + kColorVaryings];
    for (uint32_t i = 0; i < 4; ++i) {
      uint32_t sum = fmul(source.matrix[i], in[0]);
      for (uint32_t c = 1; c < 4; ++c) sum = fadd(sum, fmul(source.matrix[4 * c + i], in[c]));
      words[i] = sum;
    }
    // The varying: the colour (missing components 0, 0, 0, 1) or the texture coordinate (u, v).
    uint32_t varying[4] = {0, 0, 0, kFloatOne};
    if (p.varying_components != 0) {
      if (!source.vertices.try_subview(at + p.varying_offset, 4ull * p.varying_components, &element)) [[unlikely]] return fail(GdFailure::BadDraw);
      for (uint32_t c = 0; c < p.varying_components; ++c) varying[c] = read_le32(element, 4ull * c);
    }
    for (uint32_t c = 0; c < s.varyings; ++c) words[kPositionWords + c] = varying[c];
    for (uint32_t i = 0; i < kPositionWords + s.varyings; ++i)
      if (!staging_.put32(words[i])) [[unlikely]] return fail(GdFailure::OutOfMemory);
  }
  return true;
}

bool Vc4V3dGraphicsDevice::emit_draw_state(PassState& s) {
  const Vc4V3dGdPipeline& p = *s.pipeline;
  if (job_draws_ == 0) {
    // 10.3: the binning configuration (the device fills in the addresses), START_TILE_BINNING, the primitive list format. Slot 0 of the buffer
    // list is the staging buffer, allocated when the job runs.
    if (job_buffers_.count() == 0 && !job_buffers_.push_back(nullptr)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    bcl_.tile_binning_mode_config(0, 0, 0, static_cast<uint8_t>((s.width + kGdTileBytes - 1) / kGdTileBytes),
                                  static_cast<uint8_t>((s.height + kGdTileBytes - 1) / kGdTileBytes), 0);
    bcl_.start_tile_binning();
    bcl_.primitive_list_format(1, 2);
  }
  RasterState raster;
  raster.draw_front = p.cull != graphics::CullMode::Front;
  raster.draw_back = p.cull != graphics::CullMode::Back;
  raster.clockwise_front = p.front == graphics::FrontFace::Clockwise;
  raster.depth_test = p.depth_test && s.depth;
  raster.depth_func = CompareFunction::LessEqual;   // (no kFeatureBlendState: the interface's fixed comparison)
  raster.depth_write = p.depth_write && s.depth;
  bcl_.configuration_bits(configuration_bits(raster));
  ClipWindow window;
  if (s.scissor_set) window = clip_window(s.scissor.x, s.scissor.y, s.scissor.width, s.scissor.height, s.width, s.height);
  else window = clip_window(0, 0, s.width, s.height, s.width, s.height);
  bcl_.clip_window(window.left, window.bottom, window.width, window.height);
  bcl_.point_size(point_size_bits(kFloatOne));
  bcl_.line_width(kFloatOne);
  bcl_.clipper_xy_scaling(s.view.half_width, s.view.half_height);
  bcl_.clipper_z_scaling(s.view.z_scale, s.view.z_offset);
  bcl_.viewport_offset(s.view.offset_x, s.view.offset_y);
  if (!bcl_.ok()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  return true;
}

bool Vc4V3dGraphicsDevice::emit_record(PassState& s, uint64_t vertex_offset) {
  if (vertex_offset > 0xffffffffull - 16) [[unlikely]] return fail(GdFailure::OutOfMemory);
  const uint32_t fs = job_buffer(shaders_[s.fs]), vs = job_buffer(shaders_[s.vs]), cs = job_buffer(shaders_[kCoordinateShader]);
  uint32_t texture = 0;
  if (s.pipeline->program == GdProgram::Textured) texture = job_buffer(s.texture->gpu());
  if (fs == UINT32_MAX || vs == UINT32_MAX || cs == UINT32_MAX || texture == UINT32_MAX) [[unlikely]] return fail(GdFailure::OutOfMemory);
  // 11.2: the clip-space position (both shaders) and the varyings (vertex shader), interleaved in the staging buffer (buffer 0).
  AttributeDesc attributes[2];
  attributes[0].address = static_cast<uint32_t>(vertex_offset);
  attributes[0].bytes = 4 * kPositionWords;
  attributes[0].stride = s.vertex_bytes;
  attributes[0].cs = true;
  attributes[1].address = static_cast<uint32_t>(vertex_offset) + 4 * kPositionWords;
  attributes[1].bytes = 4 * s.varyings;
  attributes[1].stride = s.vertex_bytes;
  ShaderRecordDesc desc;
  desc.fs_single_threaded = true;
  desc.clipping = true;
  desc.fs_varyings = static_cast<uint8_t>(s.varyings);
  desc.attributes = ArrayView<const AttributeDesc>(attributes, 2);
  uint8_t record[kShaderRecordBytes + 2 * kAttributeRecordBytes] = {};
  ShaderRecordLayout layout;
  if (write_shader_record(desc, ByteView(record, sizeof record), &layout) != StateError::None || layout.extended || layout.attributes != 2) [[unlikely]]
    return fail(GdFailure::StateRefused);
  const uint32_t indices[5] = {fs, vs, cs, 0, 0};
  for (uint32_t index : indices)
    if (!records_.put32(index)) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!records_.append(ConstByteView(record, layout.bytes))) [[unlikely]] return fail(GdFailure::OutOfMemory);
  // The uniform streams, FS then VS then CS: the texture's buffer index and P0, P1; the screen-space scales of 11.5 for both vertex stages.
  bool ok = true;
  if (s.pipeline->program == GdProgram::Textured) {
    ok &= uniforms_.put32(texture);
    for (uint32_t i = 0; i < s.texture_words.count; ++i) ok &= uniforms_.put32(s.texture_words.p[i]);
  }
  for (uint32_t stage = 0; stage < 2; ++stage) {
    ok &= uniforms_.put32(s.view.shader_x_scale);
    ok &= uniforms_.put32(s.view.shader_y_scale);
    ok &= uniforms_.put32(s.view.z_scale);
    ok &= uniforms_.put32(s.view.z_offset);
  }
  if (!ok) [[unlikely]] return fail(GdFailure::OutOfMemory);
  bcl_.gl_shader_state(gl_shader_state_word(0, 2, false));
  ++record_count_;
  return true;
}

bool Vc4V3dGraphicsDevice::draw(PassState& s, const RecordedCommand& c, bool indexed) {
  if (!s.in_pass || !s.pipeline || !s.vertex) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.instance_count == 0 || c.count == 0) return true;
  if (c.instance_count != 1) [[unlikely]] return fail(GdFailure::Unsupported);   // kFeatureInstancing is not offered
  Primitive mode = Primitive::Triangles;
  uint32_t per_primitive = 3;
  switch (s.topology) {
    case PrimitiveTopology::TriangleList: break;
    case PrimitiveTopology::LineList: mode = Primitive::Lines, per_primitive = 2; break;
    case PrimitiveTopology::PointList: mode = Primitive::Points, per_primitive = 1; break;
    default: return fail(GdFailure::Unsupported);
  }
  const uint32_t count = c.count - c.count % per_primitive;   // (an incomplete last primitive is dropped)
  if (count == 0) return true;
  const Vc4V3dGdPipeline& p = *s.pipeline;
  if (s.constants.size() < kGdPushConstantBytes) [[unlikely]] return fail(GdFailure::BadDraw);
  if (s.scissor_set) {
    const ClipWindow window = clip_window(s.scissor.x, s.scissor.y, s.scissor.width, s.scissor.height, s.width, s.height);
    if (window.empty) return true;   // section 16: an empty clip window hangs the binner; the draw covers nothing
  }

  // The programs and their state.
  const bool textured = p.program == GdProgram::Textured;
  const bool depth = p.depth_test && s.depth;
  s.fs = fragment_shader_index(p.program, depth, p.blend);
  s.vs = textured ? kTexturedVertexShader : kColorVertexShader;
  s.varyings = textured ? kTexturedVaryings : kColorVaryings;
  s.vertex_bytes = 4 * (kPositionWords + s.varyings);
  ViewportDesc viewport;
  if (s.viewport_set) {
    viewport.x = bits_of(s.viewport.x), viewport.y = bits_of(s.viewport.y);
    viewport.width = bits_of(s.viewport.width), viewport.height = bits_of(s.viewport.height);
    viewport.min_depth = bits_of(s.viewport.min_depth), viewport.max_depth = bits_of(s.viewport.max_depth);
  } else {
    viewport.width = float_of_uint(s.width);
    viewport.height = float_of_uint(s.height);
  }
  if (viewport_state(viewport, &s.view) != StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  uint64_t texture_bytes = 0;
  if (textured) {
    Vc4V3dGdImage* t = s.texture;
    if (!t || !images_.contains(t) || t->depth() || !(t->usage() & graphics::kImageSampled) || t == s.color) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    const graphics::SamplerDesc& sm = s.sampler;
    // What P0..P3 cannot say: a bias or clamp of the level of detail, comparison, anisotropy, reductions, unnormalised coordinates.
    const bool lod_default = (bits_of(sm.lod_bias) & 0x7fffffffu) == 0 && (bits_of(sm.min_lod) & 0x7fffffffu) == 0 &&
                             at_least(bits_of(sm.max_lod), float_of_uint(t->mip_levels() - 1));
    if (!lod_default || sm.compare != graphics::CompareOp::Never || sm.max_anisotropy > 1 || sm.reduction != graphics::SamplerReduction::Weighted ||
        sm.unnormalized) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    TextureDesc td;
    td.base = t->base_offset();
    td.type = 0;   // RGBA8888 (the bytes of a B8G8R8A8 image, returned as they are and stored the same way)
    td.width = t->extent().width;
    td.height = t->extent().height;
    td.levels = t->mip_levels();
    if (!wrap_of(sm.address_u, &td.wrap_s) || !wrap_of(sm.address_v, &td.wrap_t)) [[unlikely]] return fail(GdFailure::TextureRefused);
    td.mag = graphics::magnification_filter(sm) == graphics::Filter::Linear ? MagFilter::Linear : MagFilter::Nearest;
    const bool linear = sm.filter == graphics::Filter::Linear;
    switch (sm.mip_filter) {
      case graphics::MipFilter::None: td.min = linear ? MinFilter::Linear : MinFilter::Nearest; break;
      case graphics::MipFilter::Nearest: td.min = linear ? MinFilter::LinearMipNearest : MinFilter::NearestMipNearest; break;
      case graphics::MipFilter::Linear: td.min = linear ? MinFilter::LinearMipLinear : MinFilter::NearestMipLinear; break;
    }
    if (texture_parameters(td, &s.texture_words) != StateError::None || s.texture_words.count != 2) [[unlikely]]
      return fail(GdFailure::TextureRefused);
    texture_bytes = t->gpu()->size();
  }

  DrawSource source;
  for (uint32_t i = 0; i < 16; ++i) source.matrix[i] = read_le32(s.constants, 4ull * i);
  graphics::kernel_matrix_words(source.matrix, p.matrix_rows, p.flip_y);
  const ConstByteView vertices = s.vertex->contents();
  if (s.vertex_offset > vertices.size()) [[unlikely]] return fail(GdFailure::BadDraw);
  source.vertices = vertices.subview(s.vertex_offset);

  // Indexed: the vertices the indices reach; drawn with 16-bit indices when they span at most 65536, else expanded into an array draw.
  bool expand = false;
  int64_t low = 0;
  uint32_t span = 0;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    source.index_bytes = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const ConstByteView all = s.index->contents();
    if (s.index_offset > all.size()) [[unlikely]] return fail(GdFailure::BadDraw);
    source.indices = all.subview(s.index_offset);
    const uint64_t first_byte = uint64_t{c.first} * source.index_bytes, bytes = uint64_t{count} * source.index_bytes;
    if (first_byte > source.indices.size() || source.indices.size() - first_byte < bytes) [[unlikely]] return fail(GdFailure::BadDraw);
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    for (uint32_t k = 0; k < count; ++k) {
      const uint64_t at = first_byte + uint64_t{k} * source.index_bytes;
      const uint32_t index = source.index_bytes == 2 ? uint32_t(source.indices[at]) | uint32_t(source.indices[at + 1]) << 8
                                                     : read_le32(source.indices, at);
      const int64_t v = int64_t{index} + c.vertex_offset;
      lo = v < lo ? v : lo;
      hi = v > hi ? v : hi;
    }
    if (lo < 0) [[unlikely]] return fail(GdFailure::BadDraw);
    expand = hi - lo > int64_t{kMaxArrayVertex};
    low = lo;
    span = expand ? 0 : static_cast<uint32_t>(hi - lo + 1);
  }

  // The job budget (HW-2116, 128 MiB): a draw that does not fit ends the job, and the pass goes on in a new one that loads its targets.
  const uint64_t vertex_count = indexed && !expand ? span : count;
  const uint64_t staged = vertex_count * s.vertex_bytes + (indexed && !expand ? uint64_t{count} * 2 + 16 : 0) + 16;
  uint32_t pieces = 1;
  if (!indexed || expand) pieces = Vc4V3dArraySplitter(mode, 0, count).pieces();
  if (!budget_.fits(pieces, staged + texture_bytes)) {
    if (!run_job(s)) [[unlikely]] return false;
    start_job(s);
  }
  budget_.add(pieces, staged + texture_bytes);
  if (!emit_draw_state(s)) [[unlikely]] return false;

  if (indexed && !expand) {
    uint64_t offset = 0;
    if (!stage_vertices(s, source, static_cast<uint64_t>(low), span, false, 0, &offset)) [[unlikely]] return false;
    // The indices rebased to the first vertex, 16-bit, at a 16-byte boundary after the vertices.
    if (!staging_.put_zeros((16 - staging_.size() % 16) % 16)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    const uint64_t index_at = staging_.size();
    for (uint32_t k = 0; k < count; ++k) {
      const uint64_t at = uint64_t{c.first + k} * source.index_bytes;
      const uint32_t index = source.index_bytes == 2 ? uint32_t(source.indices[at]) | uint32_t(source.indices[at + 1]) << 8
                                                     : read_le32(source.indices, at);
      if (!staging_.put16(static_cast<uint32_t>(int64_t{index} + c.vertex_offset - low))) [[unlikely]] return fail(GdFailure::OutOfMemory);
    }
    if (index_at > 0xffffffffull) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if (!emit_record(s, offset)) [[unlikely]] return false;
    bcl_.gem_handles(0, 0);
    bcl_.indexed_primitive(static_cast<uint32_t>(mode), packet::kGlIndexedPrimitive_IndexType_V16Bit, count, static_cast<uint32_t>(index_at),
                           span - 1);
  } else {
    uint64_t offset = 0;
    if (indexed) {
      if (!stage_vertices(s, source, c.first, count, true, c.vertex_offset, &offset)) [[unlikely]] return false;
    } else {
      if (!stage_vertices(s, source, c.first, count, false, 0, &offset)) [[unlikely]] return false;
    }
    // GFXH-515: pieces of at most 65535 vertices, each with its attributes rebased.
    Vc4V3dArraySplitter splitter(mode, 0, count);
    DrawPiece piece;
    while (splitter.next(&piece)) {
      if (!emit_record(s, offset + uint64_t{piece.rebase} * s.vertex_bytes)) [[unlikely]] return false;
      bcl_.array_primitive(static_cast<uint32_t>(piece.mode), piece.count, piece.first);
    }
    if (splitter.error() != DrawSplitError::None) [[unlikely]] return fail(GdFailure::BadDraw);
  }
  if (!bcl_.ok()) [[unlikely]] return fail(GdFailure::OutOfMemory);
  ++job_draws_;
  return true;
}

bool Vc4V3dGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  Vc4V3dGdCommands* recorder = static_cast<Vc4V3dGdCommands*>(commands);
  if (!ready_ || !recorder || !recorders_.contains(recorder) || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  PassState s;
  const ConstByteView constants = recorder->constants();
  for (const RecordedCommand c : recorder->commands()) {
    bool ok = true;
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass:
        ok = !s.in_pass ? begin_pass(s, c.pass) : fail(GdFailure::BadPass);
        break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] {
          ok = fail(GdFailure::BadPass);
          break;
        }
        ok = run_job(s);
        s.in_pass = false;
        break;
      case RecordedCommandType::BindPipeline: {
        const Vc4V3dGdPipeline* p = static_cast<const Vc4V3dGdPipeline*>(c.pipeline);
        ok = p && pipelines_.contains(p) ? (s.pipeline = p, true) : fail(GdFailure::BadDraw);
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        const Vc4V3dGdBuffer* b = static_cast<const Vc4V3dGdBuffer*>(c.buffer);
        if (c.unit != 0 || !b || !buffers_.contains(b)) [[unlikely]] {
          ok = fail(c.unit != 0 ? GdFailure::Unsupported : GdFailure::BadDraw);
          break;
        }
        s.vertex = b;
        s.vertex_offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        const Vc4V3dGdBuffer* b = static_cast<const Vc4V3dGdBuffer*>(c.buffer);
        if (!b || !buffers_.contains(b)) [[unlikely]] {
          ok = fail(GdFailure::BadDraw);
          break;
        }
        s.index = b;
        s.index_type = c.index_type;
        s.index_offset = c.offset;
        break;
      }
      case RecordedCommandType::PushConstants:
        ok = constants.try_subview(c.constants_offset, c.constants_size, &s.constants) ? true : fail(GdFailure::BadDraw);
        break;
      case RecordedCommandType::BindTexture:
        if (c.unit != 0 || c.has_view) [[unlikely]] {
          ok = fail(GdFailure::TextureRefused);
          break;
        }
        s.texture = static_cast<Vc4V3dGdImage*>(c.image);
        s.sampler = c.sampler;
        break;
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.viewport_set = true;
        break;
      case RecordedCommandType::SetScissor:
        s.scissor = c.scissor;
        s.scissor_set = true;
        break;
      case RecordedCommandType::SetViewportAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] {
          ok = fail(GdFailure::Unsupported);   // kFeature2Viewports is not offered
          break;
        }
        s.viewport = c.viewport;
        s.viewport_set = true;
        break;
      case RecordedCommandType::SetScissorAt:
        if (c.unit != 0 || c.count != 1) [[unlikely]] {
          ok = fail(GdFailure::Unsupported);
          break;
        }
        s.scissor = c.scissor;
        s.scissor_set = true;
        break;
      case RecordedCommandType::SetTopology:
        s.topology = c.topology;
        break;
      case RecordedCommandType::Draw:
        ok = draw(s, c, false);
        break;
      case RecordedCommandType::DrawIndexed:
        ok = draw(s, c, true);
        break;
      default:
        ok = fail(GdFailure::Unsupported);   // queries, compute, resolves, copies, storage, stream output, sample positions, shading rate, ...
        break;
    }
    if (!ok) [[unlikely]] return false;
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a pass that was never ended draws nothing
  return true;
}

}  // namespace hardware::vc4_v3d

#endif  // VC4_V3D_GRAPHICS_DEVICE
