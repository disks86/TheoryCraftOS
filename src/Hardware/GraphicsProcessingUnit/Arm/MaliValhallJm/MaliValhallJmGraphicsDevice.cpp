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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGraphicsDevice.hpp"

#if defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFrameShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmImageLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTiler.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_valhall_jm {

namespace sf = emulation::softfloat;
namespace g = graphics;
namespace vt = mali_isa::valhall_target;
using formats::PixelFormat;

namespace {

constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3F000000u, kFloatOne = 0x3F800000u, kFloat65535 = 0x477FFF00u;
constexpr uint64_t kStaticBytes = 4096;
constexpr uint64_t kStaticSamplerOffset = 64, kStaticSamplePositionsOffset = 128;
static_assert(kStaticSamplePositionsOffset + state::kSamplePositionBufferBytes <= kStaticBytes);
constexpr uint64_t kCodeAlign = 128;
constexpr uint64_t kDescriptorsStart = kGdVertexJobBytes + kGdFragmentJobBytes;
static_assert(kDescriptorsStart < kGdArenaBytes);

// The element of `hive` that `object` is (null for one of another device, a destroyed one, or null).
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

// --- float bit patterns (the interface hands floats; nothing here computes with FP registers)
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
// [0, 1] (NaN to 0) times 65535, to nearest even: the UNORM16 of a colour channel.
uint16_t unorm16_of(uint32_t value) {
  sf::Env env;
  uint32_t v = static_cast<uint32_t>(sf::arm_minmax(sf::Format::F32, value, kFloatZero, true, true, env));
  v = static_cast<uint32_t>(sf::arm_minmax(sf::Format::F32, v, kFloatOne, false, true, env));
  if (sf::is_nan(sf::Format::F32, v)) v = kFloatZero;
  const uint64_t scaled = sf::mul(sf::Format::F32, v, kFloat65535, env);
  return static_cast<uint16_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, 16, true, 0, env));
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

Optional<PixelFormat> colour_format(g::Format format) {
  if (format == g::Format::B8G8R8A8Unorm) return PixelFormat::kB8G8R8A8_UNORM;
  if (format == g::Format::R8G8B8A8Unorm) return PixelFormat::kR8G8B8A8_UNORM;
  return Optional<PixelFormat>();
}

// The vertex formats the back end reads as f32 without conversion (LD_ATTR_IMM .f32): 32-bit floats.
Optional<PixelFormat> vertex_format(g::VertexFormat format) {
  switch (format) {
    case g::VertexFormat::Float1: return PixelFormat::kR32_FLOAT;
    case g::VertexFormat::Float2: return PixelFormat::kR32G32_FLOAT;
    case g::VertexFormat::Float3: return PixelFormat::kR32G32B32_FLOAT;
    case g::VertexFormat::Float4: return PixelFormat::kR32G32B32A32_FLOAT;
    default: return Optional<PixelFormat>();
  }
}

uint32_t wrap_of(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return desc::WrapMode::kRepeat;
    case g::AddressMode::ClampToEdge: return desc::WrapMode::kClampToEdge;
    case g::AddressMode::MirrorRepeat: return desc::WrapMode::kMirroredRepeat;
    case g::AddressMode::ClampToBorder: return desc::WrapMode::kClampToBorder;
    case g::AddressMode::MirrorOnce: return desc::WrapMode::kMirroredClampToEdge;
  }
  return desc::WrapMode::kRepeat;
}

// The register allocation field of a target word (2: 32 registers, 0: 64) as the work registers of ShaderProgramDesc.
uint32_t work_registers_of(uint32_t allocation) { return allocation == 0 ? 64 : 32; }

// The pre-frame program that copies targets 0 .. n-1 into the tile buffer: SAMP[i] is target i, read at the pixel centre in texel coordinates
// (the sampler has unnormalized coordinates and nearest filtering).
bool preload_text(uint32_t targets, ByteBuffer& out) {
  static constexpr char kDigits[] = "01234567";
  auto put = [&](const char* text) { return out.append(StringView(text).bytes()); };
  bool ok = put("FRAG\nDCL IN[0], POSITION, LINEAR\n");
  for (uint32_t i = 0; i < targets; ++i) {
    const char d[2] = {kDigits[i], 0};
    ok = ok && put("DCL OUT[") && put(d) && put("], COLOR[") && put(d) && put("]\nDCL SAMP[") && put(d) && put("]\nDCL SVIEW[") && put(d) &&
         put("], 2D, FLOAT\n");
  }
  for (uint32_t i = 0; i < targets; ++i) {
    const char d[2] = {kDigits[i], 0};
    ok = ok && put("TEX OUT[") && put(d) && put("], IN[0], SAMP[") && put(d) && put("], 2D\n");
  }
  return ok && put("END\n");
}

// The viewport transform appended to a vertex program (the position the tiler reads: Mesa's form, see the header): every write of the POSITION
// output goes to a new temporary T, then before END:  RCP R.x, T.w;  MUL T.xyz, T, R.xxxx;  MAD OUT.xyz, T, CONST[30], CONST[31];  MOV OUT.w, R.x.
// False (with `message`) for a program without room for two temporaries or with constants in the rows the transform takes.
bool append_viewport_transform(gcn::TgsiShader& shader, const char** message) {
  int32_t position = -1;
  for (uint32_t k = 0; k < shader.outputs && k < gcn::TgsiShader::kMaxOutputs; ++k)
    if (shader.output_semantic[k] == gcn::TgsiSemantic::Position) position = static_cast<int32_t>(k);
  if (position < 0) return true;   // (the back end refuses it with its own message)
  if (shader.consts > kGdViewportRow) [[unlikely]] {
    *message = "the vertex program reads CONST[30] or above (rows the viewport transform takes)";
    return false;
  }
  if (shader.temps + 2 > gcn::TgsiShader::kMaxTemps) [[unlikely]] {
    *message = "the vertex program has no room for the viewport transform's temporaries";
    return false;
  }
  const uint16_t t = static_cast<uint16_t>(shader.temps), r = static_cast<uint16_t>(shader.temps + 1), out = static_cast<uint16_t>(position);
  uint64_t end = shader.instructions.count();
  for (uint64_t i = 0; i < shader.instructions.count(); ++i) {
    gcn::TgsiInst& inst = shader.instructions[i];
    if (inst.dst.file == gcn::TgsiFile::Out && inst.dst.index == out) {
      inst.dst.file = gcn::TgsiFile::Temp;
      inst.dst.index = t;
    }
    if (inst.op == gcn::TgsiOp::End) end = i;
  }
  auto src = [](gcn::TgsiFile file, uint16_t index, uint8_t swizzle) {
    gcn::TgsiSrc s;
    s.file = file;
    s.index = index;
    if (swizzle < 4) s.swizzle[0] = s.swizzle[1] = s.swizzle[2] = s.swizzle[3] = swizzle;
    return s;
  };
  auto dst = [](gcn::TgsiFile file, uint16_t index, uint8_t mask) {
    gcn::TgsiDst d;
    d.file = file;
    d.index = index;
    d.mask = mask;
    return d;
  };
  gcn::TgsiInst code[4];
  code[0].op = gcn::TgsiOp::Rcp;
  code[0].dst = dst(gcn::TgsiFile::Temp, r, 0x1);
  code[0].src[0] = src(gcn::TgsiFile::Temp, t, 3);
  code[0].src_count = 1;
  code[1].op = gcn::TgsiOp::Mul;
  code[1].dst = dst(gcn::TgsiFile::Temp, t, 0x7);
  code[1].src[0] = src(gcn::TgsiFile::Temp, t, 0xFF);
  code[1].src[1] = src(gcn::TgsiFile::Temp, r, 0);
  code[1].src_count = 2;
  code[2].op = gcn::TgsiOp::Mad;
  code[2].dst = dst(gcn::TgsiFile::Out, out, 0x7);
  code[2].src[0] = src(gcn::TgsiFile::Temp, t, 0xFF);
  code[2].src[1] = src(gcn::TgsiFile::Const, kGdViewportRow, 0xFF);
  code[2].src[2] = src(gcn::TgsiFile::Const, kGdViewportRow + 1, 0xFF);
  code[2].src_count = 3;
  code[3].op = gcn::TgsiOp::Mov;
  code[3].dst = dst(gcn::TgsiFile::Out, out, 0x8);
  code[3].src[0] = src(gcn::TgsiFile::Temp, r, 0);
  code[3].src_count = 1;
  for (uint32_t i = 0; i < 4; ++i) {
    if (!shader.instructions.insert(end + i, code[i])) [[unlikely]] {
      *message = "out of memory";
      return false;
    }
  }
  shader.temps += 2;
  shader.consts = kGdViewportRow + 2;
  return true;
}

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused", "too large",
                                           "out of memory", "submit refused", "job failed", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------------

class MaliValhallJmGdBuffer final : public g::IBuffer {
 public:
  MaliValhallJmGdBuffer() = default;
  [[nodiscard]] bool init(allocators::IAllocator& allocator, MaliValhallJmVm& vm, uint64_t size) {
    size_ = size;
    if (!memory_.allocate(allocator, size, 4096)) [[unlikely]] return false;
    if (vm.map(memory_.bus(), memory_.size(), kMapRead | kMapWrite, &va_) != MapError::None) [[unlikely]] {
      memory_.release();
      return false;
    }
    memory_.clean();
    return true;
  }
  void release(MaliValhallJmVm& vm) {
    if (va_ != 0) (void)vm.unmap(va_);
    va_ = 0;
    memory_.release();
  }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  uint64_t va() const { return va_; }

 private:
  driver::DmaBuffer memory_;
  uint64_t va_ = 0, size_ = 0;
};

class MaliValhallJmGdImage final : public g::IImage {
 public:
  explicit MaliValhallJmGdImage(const g::ImageDesc& desc) : desc_(desc) {}

  // Level 0 of a linear B8G8R8A8 / R8G8B8A8 colour image (a target, a texture, or both) or of a D32Float depth target.
  [[nodiscard]] bool init(allocators::IAllocator& allocator, MaliValhallJmVm& vm) {
    const g::ImageDesc& d = desc_;
    if (d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension || d.samples != 1 ||
        d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.stencil || d.centre_samples) [[unlikely]] {
      return false;
    }
    layout::ImageDesc image;
    image.width = d.extent.width;
    image.height = d.extent.height;
    if (d.format == g::Format::D32Float) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return false;   // (no depth textures: kFeature2DepthTextures is not offered)
      image.format = PixelFormat::kZ32_FLOAT;
    } else {
      const Optional<PixelFormat> format = colour_format(d.format);
      if (!format || d.usage == 0 || (d.usage & ~uint32_t{g::kImageColorAttachment | g::kImagePresent | g::kImageSampled}) != 0) [[unlikely]] {
        return false;
      }
      image.format = *format;
    }
    format_ = image.format;
    if (layout::compute(image, layout_) != layout::LayoutError::None) [[unlikely]] return false;
    if (!memory_.allocate(allocator, layout_.size, 4096)) [[unlikely]] return false;
    if (vm.map(memory_.bus(), memory_.size(), kMapRead | kMapWrite, &va_) != MapError::None) [[unlikely]] {
      memory_.release();
      return false;
    }
    memory_.clean();
    return true;
  }
  void release(MaliValhallJmVm& vm) {
    if (va_ != 0) (void)vm.unmap(va_);
    va_ = 0;
    memory_.release();
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || out.size() < count) [[unlikely]] return false;
    memory_.invalidate();
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ConstByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load32(row, uint64_t{x} * 4));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch(), uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) store32(row, uint64_t{x} * 4, to_argb(pixels[uint64_t{y} * desc_.extent.width + x]));
    }
    memory_.clean();
    return true;
  }
  // The depth values of a D32Float target (their bit patterns copied: no arithmetic).
  bool read_depth_subresource(uint32_t level, uint32_t layer, ArrayView<float> depth_out, ArrayView<uint8_t> stencil) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!depth() || level != 0 || layer != 0 || depth_out.size() < count || !stencil.empty()) [[unlikely]] return false;
    memory_.invalidate();
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < desc_.extent.height; ++y)
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        depth_out[uint64_t{y} * desc_.extent.width + x] = __builtin_bit_cast(float, load32(bytes, uint64_t{y} * pitch() + uint64_t{x} * 4));
      }
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  PixelFormat pixel_format() const { return format_; }
  uint64_t va() const { return va_; }
  uint64_t pitch() const { return layout_.levels[0].row_stride; }
  uint64_t surface_stride() const { return layout_.levels[0].surface_stride; }
  void clean() { memory_.clean(); }
  void invalidate() { memory_.invalidate(); }

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  PixelFormat format_ = PixelFormat::kR8G8B8A8_UNORM;
  layout::ImageLayout layout_;
  driver::DmaBuffer memory_;
  uint64_t va_ = 0;
};

class MaliValhallJmGdShaderModule final : public g::IShaderModule {
 public:
  MaliValhallJmGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), uniforms(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;                    // the TGSI program (a fragment program is compiled again for a pipeline with more targets)
  gpu::ShaderMetadata metadata;
  List<gpu::ShaderUniform> uniforms;  // the FAU words in push order
  uint64_t code_va = 0;               // where the code is (the position program at 0 for a vertex module)
  uint64_t code_bytes = 0;

 private:
  g::ShaderStage stage_;
};

// A vertex shader input the pipeline feeds (IN[location]).
struct GdInput {
  bool used = false;
  PixelFormat format = PixelFormat::kR32G32B32A32_FLOAT;
  uint8_t slot = 0;
  uint32_t offset = 0;
  uint32_t stride = 0;
  bool per_instance = false;
  uint32_t divisor = 1;
};

class MaliValhallJmGdPipeline final : public g::IPipeline {
 public:
  explicit MaliValhallJmGdPipeline(allocators::IAllocator& allocator)
      : vs_program(allocator, g::ShaderStage::Vertex), fs_program(allocator, g::ShaderStage::Fragment) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }
  // The programs run, copied from the modules (or the fragment one compiled again for this pipeline's targets), so that the modules may be
  // destroyed while the pipeline lives (their code stays in the code buffer while any pipeline does).
  const MaliValhallJmGdShaderModule* vs = nullptr;
  const MaliValhallJmGdShaderModule* fs = nullptr;   // null: no fragment program
  MaliValhallJmGdShaderModule vs_program, fs_program;
  GdInput inputs[kGdVertexAttributes];
  uint32_t attribute_count = 0;                      // descriptors in table 1 (the highest input used + 1)
  uint32_t slots_used = 0;                           // bit n: vertex buffer n is read
  uint32_t samplers_used = 0;                        // bit n: texture unit n is sampled
  uint32_t colour_targets = 1;
  bool point_size = false;
  uint32_t fixed_point_size = kFloatOne;
  bool cull_front = false, cull_back = false, front_ccw = true;
  bool depth_clip = true;
  state::DepthStencilState depth;
  bool alpha_blend = false;
};

namespace {
// The compiled program of `from` (not its text) into `to`.
[[nodiscard]] bool copy_program(MaliValhallJmGdShaderModule& to, const MaliValhallJmGdShaderModule& from) {
  to.metadata = from.metadata;
  to.code_va = from.code_va;
  to.code_bytes = from.code_bytes;
  to.uniforms.clear();
  return to.uniforms.append(ArrayView<const gpu::ShaderUniform>(from.uniforms.view().data(), from.uniforms.count()));
}
}  // namespace

// --- the device -------------------------------------------------------------------------------------------------------------------------------

struct MaliValhallJmGraphicsDevice::DrawState {
  const MaliValhallJmGdPipeline* pipeline = nullptr;
  const MaliValhallJmGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const MaliValhallJmGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  MaliValhallJmGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct MaliValhallJmGraphicsDevice::Pass {
  explicit Pass(ByteView jobs, uint64_t va) : chain(jobs, va) {}
  MaliValhallJmGdImage* colour[kGdColourTargets] = {};
  MaliValhallJmGdImage* depth = nullptr;
  uint32_t colour_count = 0;
  uint32_t width = 0, height = 0;
  bool clear_colour = false, clear_depth = false;
  uint16_t clear_value[4] = {};       // UNORM16
  uint32_t clear_depth_value = kFloatOne;
  uint64_t tiler_context = 0;
  uint32_t draws = 0;
  MaliValhallJmChainBuilder chain;   // the malloc vertex jobs (slot 1)
};

MaliValhallJmGraphicsDevice::MaliValhallJmGraphicsDevice(allocators::IAllocator& allocator, MaliValhallJmDevice& device)
    : allocator_(allocator), device_(device), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      recorders_(allocator) {
  (void)name_.assign("Arm Mali Valhall (job manager)");
}

MaliValhallJmGraphicsDevice::~MaliValhallJmGraphicsDevice() { release_device_memory(); }

void MaliValhallJmGraphicsDevice::release_device_memory() {
  if (vm_) {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) buffers_.element(cursor)->release(*vm_);
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) images_.element(cursor)->release(*vm_);
  }
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  modules_.clear();
  recorders_.clear();
  for (MaliValhallJmGdShaderModule*& p : preload_) p = nullptr;
  if (vm_) {
    if (heap_va_ != 0) (void)vm_->unmap(heap_va_);
    if (code_va_ != 0) (void)vm_->unmap(code_va_);
    if (arena_va_ != 0) (void)vm_->unmap(arena_va_);
    if (static_va_ != 0) (void)vm_->unmap(static_va_);
  }
  heap_va_ = code_va_ = arena_va_ = static_va_ = 0;
  code_.release();
  arena_.release();
  static_.release();
  vm_ = UniquePointer<MaliValhallJmVm>();
  backend_ = UniquePointer<mali_isa::MaliIsaValhallBackend>();
  ready_ = false;
}

bool MaliValhallJmGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_.started() || !device_.identity().model) [[unlikely]] return false;
  const GpuId& id = device_.identity().id;
  arch_ = static_cast<uint8_t>(id.arch_major << 4 | (id.arch_minor & 0xF));
  for (uint32_t i = 0; i < 4; ++i) texture_features_[i] = device_.raw_features().texture_features[i];
  (void)name_.assign("Arm ");
  (void)name_.append(device_.identity().model->name);
  backend_ = UniquePointer<mali_isa::MaliIsaValhallBackend>::make(allocator_, allocator_, arch_);
  vm_ = UniquePointer<MaliValhallJmVm>::make(allocator_, allocator_, device_.mmu());
  bool ok = backend_ && vm_ && vm_->initialize();
  // The code (executable, below 16 MiB of the 9.4 window), the arena, the static descriptors, the heap.
  ok = ok && code_.allocate(allocator_, kGdCodeBytes, 4096) && vm_->map(code_.bus(), code_.size(), kMapRead | kMapExecute, &code_va_) == MapError::None;
  ok = ok && arena_.allocate(allocator_, kGdArenaBytes, 4096) &&
       vm_->map(arena_.bus(), arena_.size(), kMapRead | kMapWrite, &arena_va_) == MapError::None;
  ok = ok && static_.allocate(allocator_, kStaticBytes, 4096) &&
       vm_->map(static_.bus(), static_.size(), kMapRead | kMapWrite, &static_va_) == MapError::None;
  ok = ok && vm_->map_heap(kGdHeapBytes, &heap_va_) == MapError::None;
  if (ok) {
    // Local Storage without TLS or WLS (the back end spills nothing, TGSI has no shared memory), the default sampler, the sample positions.
    state::LocalStorageDesc storage;
    state::SamplerState sampler;
    ok = state::write_local_storage(static_.view().first(state::kSamplerBytes), storage) == state::StateError::None &&
         state::write_sampler(static_.view().subview(kStaticSamplerOffset, state::kSamplerBytes), sampler) == state::StateError::None &&
         state::write_sample_positions(static_.view().subview(kStaticSamplePositionsOffset, state::kSamplePositionBufferBytes)) ==
             state::StateError::None;
    static_.clean();
  }
  if (!ok) [[unlikely]] {
    release_device_memory();
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo MaliValhallJmGraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = name_.c_str();
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = g::kFeatureInstancing | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureAddressModes;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColourTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  return d;
}

uint64_t MaliValhallJmGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const MaliValhallJmGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint64_t MaliValhallJmGraphicsDevice::gpu_address(const g::IImage* image) const {
  const MaliValhallJmGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
uint64_t MaliValhallJmGraphicsDevice::shader_address(const g::IShaderModule* module) const {
  const MaliValhallJmGdShaderModule* m = owned(modules_, module);
  return m ? m->code_va : 0;
}

g::IBuffer* MaliValhallJmGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_) [[unlikely]] return nullptr;
  if (size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliValhallJmGdBuffer* buffer = buffers_.emplace();
  if (!buffer) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!buffer->init(allocator_, *vm_, size)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  return buffer;
}

void MaliValhallJmGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  MaliValhallJmGdBuffer* b = owned(buffers_, buffer);
  if (!b) return;
  b->release(*vm_);
  (void)buffers_.erase(b);
}

g::IImage* MaliValhallJmGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  MaliValhallJmGdImage* image = images_.emplace(desc);
  if (!image) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!image->init(allocator_, *vm_)) [[unlikely]] {
    image->release(*vm_);
    (void)images_.erase(image);
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  return image;
}

void MaliValhallJmGraphicsDevice::destroy_image(g::IImage* image) {
  MaliValhallJmGdImage* i = owned(images_, image);
  if (!i) return;
  i->release(*vm_);
  (void)images_.erase(i);
}

// Code goes into the executable buffer, 128-byte aligned, one module after another. The space is taken back when no module and no pipeline is
// left (code addresses stay put while any program may still be named by a descriptor).
// Compiles `text` for `stage` into `module` (code placed, metadata and uniforms kept). A vertex program gets the viewport transform first.
bool MaliValhallJmGraphicsDevice::compile_into(MaliValhallJmGdShaderModule& module, g::ShaderStage stage, ConstByteView text, uint32_t colour_targets) {
  const StringView source(reinterpret_cast<const char*>(text.data()), text.size());
  gcn::TgsiShader shader(allocator_);
  uint32_t line = 0;
  shader_message_ = "";
  if (!gcn::parse_tgsi(allocator_, source, &shader, &shader_message_, &line)) [[unlikely]] return fail(GdFailure::StateRefused);
  if ((stage == g::ShaderStage::Fragment) != shader.fragment) [[unlikely]] {
    shader_message_ = "the program is of another stage";
    return fail(GdFailure::StateRefused);
  }
  if (stage == g::ShaderStage::Vertex && !append_viewport_transform(shader, &shader_message_)) [[unlikely]] return fail(GdFailure::StateRefused);
  gpu::ShaderSource src;
  src.stage = stage == g::ShaderStage::Fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  src.text = source;
  src.parsed = &shader;
  gpu::ShaderOptions options;
  options.color_targets = colour_targets;
  gpu::ShaderBinary binary(allocator_);
  const gpu::ShaderError error = backend_->compile(src, options, binary);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    return fail(error == gpu::ShaderError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  }
  if (stage == g::ShaderStage::Fragment && (binary.metadata.target[vt::kFlags] & vt::kFlagAttributeVaryings) != 0) [[unlikely]] {
    // Varyings at 256 bytes and above go through Attribute descriptors in resource table 61, which a table whose count is a 6-bit field padded to
    // four cannot hold (status file, open gaps): GENERIC[0..15] only.
    shader_message_ = "the fragment program reads a varying beyond GENERIC[15] (COLOR, FOG or a higher GENERIC)";
    return fail(GdFailure::Unsupported);
  }
  for (const gpu::ShaderUniform& u : binary.uniforms) {
    if (u.kind == gpu::ShaderUniform::Kind::Target) [[unlikely]] {
      shader_message_ = "the program needs a back-end word the device does not supply";
      return fail(GdFailure::Unsupported);
    }
  }
  module.metadata = binary.metadata;
  module.uniforms.clear();
  if (!module.uniforms.append(ArrayView<const gpu::ShaderUniform>(binary.uniforms.view().data(), binary.uniforms.count()))) [[unlikely]] {
    return fail(GdFailure::OutOfMemory);
  }
  const uint64_t bytes = binary.code.size();
  const uint64_t start = (code_used_ + kCodeAlign - 1) & ~(kCodeAlign - 1);
  if (bytes == 0 || start > kGdCodeBytes || bytes > kGdCodeBytes - start) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!code_.view().subview(start, bytes).copy_from(binary.code.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  code_.clean();
  module.code_va = code_va_ + start;
  module.code_bytes = bytes;
  code_used_ = start + bytes;
  return true;
}

g::IShaderModule* MaliValhallJmGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliValhallJmGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!module->text.append(StringView(desc.tgsi).bytes()) || !compile_into(*module, desc.stage, module->text.view(), 1)) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void MaliValhallJmGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  MaliValhallJmGdShaderModule* m = owned(modules_, module);
  if (!m) return;
  for (MaliValhallJmGdShaderModule* p : preload_)
    if (p == m) return;   // (the device's own programs stay)
  (void)modules_.erase(m);
  if (modules_.count() == 0 && pipelines_.count() == 0) code_used_ = 0;
}

const MaliValhallJmGdShaderModule* MaliValhallJmGraphicsDevice::preload_program(uint32_t targets) {
  if (targets == 0 || targets > kGdColourTargets) [[unlikely]] return nullptr;
  if (preload_[targets - 1]) return preload_[targets - 1];
  MaliValhallJmGdShaderModule* module = modules_.emplace(allocator_, g::ShaderStage::Fragment);
  if (!module) [[unlikely]] return nullptr;
  if (!preload_text(targets, module->text) || !compile_into(*module, g::ShaderStage::Fragment, module->text.view(), targets)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  preload_[targets - 1] = module;
  return module;
}

g::IPipeline* MaliValhallJmGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  const MaliValhallJmGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const MaliValhallJmGdShaderModule* fs = owned(modules_, d.fragment_shader);
  const bool refused = !vs || vs->stage() != g::ShaderStage::Vertex || (d.fragment_shader && (!fs || fs->stage() != g::ShaderStage::Fragment));
  // What the device does not offer (DeviceInfo): every one of these is refused rather than ignored.
  const bool unsupported = d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0 || d.multisample ||
                           d.alpha_to_coverage || d.stencil.enable || d.separate_back_stencil || d.clip_distances != 0 || d.cull_distances != 0 ||
                           d.conservative || d.fill_mode != g::FillMode::Solid || d.separate_back_fill || d.depth_bias.enabled() ||
                           d.depth_bias_modes != 0 || d.logic_op_enable || d.line_mode != g::LineMode::Aliased || d.forced_samples != 0 ||
                           d.provoking_last || d.independent_blend || d.blend.custom || d.vertex_stores || d.fragment_stores ||
                           d.geometry_stores || d.tessellation_stores || d.points.enable;
  if (refused) [[unlikely]] {
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  if (unsupported || d.color_target_count == 0 || d.color_target_count > kGdColourTargets || d.texture_count > kGdTextureUnits ||
      d.attribute_count > g::kMaxVertexAttributes || d.varying_count > kGdVaryings) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliValhallJmGdPipeline* p = pipelines_.emplace(allocator_);
  if (!p) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  auto refuse = [&](GdFailure why) -> g::IPipeline* {
    (void)pipelines_.erase(p);
    (void)fail(why);
    return nullptr;
  };
  if (!copy_program(p->vs_program, *vs)) [[unlikely]] return refuse(GdFailure::OutOfMemory);
  p->vs = &p->vs_program;
  p->colour_targets = d.color_target_count;
  // Inputs: every IN[i] the vertex program fetches needs an attribute at location i.
  const uint32_t fetched = vs->metadata.attributes_used;
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const g::VertexAttribute& a = d.attributes[i];
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers) [[unlikely]] return refuse(GdFailure::Unsupported);
    const Optional<PixelFormat> format = vertex_format(a.format);
    if (!format) [[unlikely]] return refuse(GdFailure::Unsupported);
    GdInput& in = p->inputs[a.location];
    in.used = true;
    in.format = *format;
    in.slot = a.slot;
    in.offset = a.offset;
    in.stride = a.slot == 0 ? d.vertex_stride : d.slot_strides[a.slot];
    in.per_instance = a.per_instance;
    in.divisor = a.step_rate;
  }
  for (uint32_t i = 0; i < kGdVertexAttributes; ++i) {
    if ((fetched >> i & 1) == 0) continue;
    if (!p->inputs[i].used) [[unlikely]] return refuse(GdFailure::StateRefused);
    p->attribute_count = i + 1;
    p->slots_used |= 1u << p->inputs[i].slot;
  }
  p->point_size = (vs->metadata.target[vt::kFlags] & vt::kFlagPointSize) != 0;
  p->fixed_point_size = bits_of(d.points.size);
  // The fragment program, compiled again when the pipeline has more targets than the module was compiled for.
  if (fs) {
    if (d.color_target_count == 1) {
      if (!copy_program(p->fs_program, *fs)) [[unlikely]] return refuse(GdFailure::OutOfMemory);
    } else {
      if (!p->fs_program.text.append(fs->text.view()) ||
          !compile_into(p->fs_program, g::ShaderStage::Fragment, p->fs_program.text.view(), d.color_target_count)) [[unlikely]] {
        return refuse(GdFailure::StateRefused);
      }
    }
    p->fs = &p->fs_program;
    p->samplers_used = p->fs->metadata.samplers_used;
    const uint32_t units = d.texture_count >= 32 ? ~0u : (1u << d.texture_count) - 1;
    if ((p->samplers_used & ~units) != 0) [[unlikely]] return refuse(GdFailure::StateRefused);
  }
  p->cull_back = d.cull_mode == g::CullMode::Back;
  p->cull_front = d.cull_mode == g::CullMode::Front;
  p->front_ccw = d.front_face == g::FrontFace::CounterClockwise;
  p->depth_clip = d.depth_clip;
  p->depth.depth_test = d.depth_test;
  p->depth.depth_function = desc::Func::kLequal;   // (without kFeatureBlendState the depth test is LessEqual)
  p->depth.depth_write = d.depth_test && d.depth_write;
  p->depth.shader_writes_depth = p->fs && p->fs->metadata.writes_depth;
  p->alpha_blend = d.alpha_blend;
  return p;
}

void MaliValhallJmGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  MaliValhallJmGdPipeline* p = owned(pipelines_, pipeline);
  if (p) (void)pipelines_.erase(p);
  if (modules_.count() == 0 && pipelines_.count() == 0) code_used_ = 0;
}

g::ICommandBuffer* MaliValhallJmGraphicsDevice::create_command_buffer() {
  begin_call();
  MaliValhallJmGdCommands* commands = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (!commands) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  return commands;
}

void MaliValhallJmGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  MaliValhallJmGdCommands* c = owned(recorders_, commands);
  if (c) (void)recorders_.erase(c);
}

bool MaliValhallJmGraphicsDevice::present(g::IImage* image) {
  begin_call();
  (void)image;
  return fail(GdFailure::Unsupported);
}

// --- recording to jobs --------------------------------------------------------------------------------------------------------------------------

bool MaliValhallJmGraphicsDevice::arena_alloc(uint64_t bytes, uint64_t align, ByteView* view, uint64_t* va) {
  const uint64_t start = (arena_used_ + align - 1) & ~(align - 1);
  if (start > kGdArenaBytes || bytes > kGdArenaBytes - start) [[unlikely]] return fail(GdFailure::TooLarge);
  *view = arena_.view().subview(start, bytes);
  view->fill(0);
  *va = arena_va_ + start;
  arena_used_ = start + bytes;
  return true;
}

// The FAU words of `module` for a draw: CONST rows 0..29 from the pushed constants (zero past what was pushed), rows 30 and 31 the viewport's
// scale and offset, literals as given. Empty programs get no array.
bool MaliValhallJmGraphicsDevice::fau_words(const MaliValhallJmGdShaderModule& module, const DrawState& s, uint64_t* va, uint32_t* words) {
  *va = 0;
  *words = static_cast<uint32_t>(module.uniforms.count());
  if (*words == 0) return true;
  ByteView out;
  if (!arena_alloc(uint64_t{*words} * 4 + 4, 8, &out, va)) [[unlikely]] return false;
  // The viewport (a whole-target default is set by the pass): scale (w/2, h/2, max - min), offset (x + w/2, y + h/2, min).
  const uint32_t half_w = f_mul(bits_of(s.viewport.width), kFloatHalf), half_h = f_mul(bits_of(s.viewport.height), kFloatHalf);
  const uint32_t viewport[8] = {half_w, half_h, f_sub(bits_of(s.viewport.max_depth), bits_of(s.viewport.min_depth)), kFloatZero,
                                f_add(bits_of(s.viewport.x), half_w), f_add(bits_of(s.viewport.y), half_h), bits_of(s.viewport.min_depth), kFloatOne};
  uint32_t j = 0;
  for (const gpu::ShaderUniform& u : module.uniforms) {
    uint32_t value = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint64_t byte = uint64_t{u.index} * 16 + static_cast<uint64_t>(u.component & 3u) * 4;
      if (u.index >= kGdViewportRow && u.index < kGdViewportRow + 2) value = viewport[(u.index - kGdViewportRow) * 4 + (u.component & 3)];
      else value = byte + 4 <= s.constants.size() ? load32(s.constants, byte) : 0;
    }
    store32(out, uint64_t{j} * 4, value);
    ++j;
  }
  return true;
}

bool MaliValhallJmGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  MaliValhallJmGdImage* first = owned(images_, pass.color);
  if (!first || first->depth() || (first->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(GdFailure::BadPass);
  p.colour[0] = first;
  p.colour_count = 1;
  p.width = first->extent().width;
  p.height = first->extent().height;
  bool gap = false;
  for (uint32_t i = 0; i + 1 < kGdColourTargets; ++i) {
    if (!pass.extra_colors[i]) {
      gap = true;
      continue;
    }
    MaliValhallJmGdImage* image = owned(images_, pass.extra_colors[i]);
    if (gap || !image || image->depth() || (image->usage() & g::kImageColorAttachment) == 0 || image->extent().width != p.width ||
        image->extent().height != p.height) [[unlikely]] {
      return fail(GdFailure::BadPass);
    }
    p.colour[p.colour_count++] = image;
  }
  for (uint32_t i = 0; i <= kGdColourTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (pass.depth) {
    p.depth = owned(images_, pass.depth);
    if (!p.depth || !p.depth->depth() || p.depth->extent().width != p.width || p.depth->extent().height != p.height) [[unlikely]] {
      return fail(GdFailure::BadPass);
    }
  }
  p.clear_colour = pass.clear_color;
  p.clear_value[0] = unorm16_of(bits_of(pass.clear_color_value.x));
  p.clear_value[1] = unorm16_of(bits_of(pass.clear_color_value.y));
  p.clear_value[2] = unorm16_of(bits_of(pass.clear_color_value.z));
  p.clear_value[3] = unorm16_of(bits_of(pass.clear_color_value.w));
  p.clear_depth = pass.clear_depth;
  p.clear_depth_value = bits_of(pass.clear_depth_value);
  // The tiler: the heap descriptor and the context of this framebuffer (11.9).
  arena_used_ = kDescriptorsStart;
  ByteView heap_view, context_view;
  uint64_t heap_descriptor = 0;
  const Optional<uint32_t> mask = state::hierarchy_mask(device_.properties().tiler_max_levels, p.width, p.height, kGdHeapBytes);
  if (!mask) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!arena_alloc(32, 32, &heap_view, &heap_descriptor) || !arena_alloc(desc::TilerContext::kBytes, 64, &context_view, &p.tiler_context)) [[unlikely]] {
    return false;
  }
  if (state::write_tiler_heap(heap_view, heap_va_, kGdHeapBytes) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  state::TilerContextDesc context;
  context.heap = heap_descriptor;
  context.hierarchy_mask = *mask;
  context.width = p.width;
  context.height = p.height;
  if (state::write_tiler_context(context_view, context) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

bool MaliValhallJmGraphicsDevice::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const MaliValhallJmGdPipeline* pl = s.pipeline;
  if (!pl || (pl->fs && pl->colour_targets > p.colour_count)) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // (nothing to draw)
  uint32_t mode = desc::DrawMode::kTriangles;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: mode = desc::DrawMode::kTriangles; break;
    case g::PrimitiveTopology::LineList: mode = desc::DrawMode::kLines; break;
    case g::PrimitiveTopology::PointList: mode = desc::DrawMode::kPoints; break;
    default: return fail(GdFailure::Unsupported);
  }
  state::MallocVertexJobDesc job;
  job.draw_mode = mode;
  job.instance_count = c.instance_count;
  job.first_instance = c.first_instance;
  job.index_count = c.count;
  job.tiler = p.tiler_context;
  job.depth_clip = pl->depth_clip;
  if (indexed) {
    if (!s.index) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = s.index_type == g::IndexType::Uint16 ? 2 : 4;
    const uint64_t start = s.index_offset + uint64_t{c.first} * size;
    if (s.index_offset > s.index->size() || uint64_t{c.first} + c.count > (s.index->size() - s.index_offset) / size) [[unlikely]] {
      return fail(GdFailure::BadDraw);
    }
    job.index_type = s.index_type == g::IndexType::Uint16 ? desc::IndexType::kUint16 : desc::IndexType::kUint32;
    job.indices = s.index->va() + start;
    job.base_vertex = c.vertex_offset;
  } else {
    job.base_vertex = static_cast<int32_t>(c.first);
  }
  // Scissor: the set rectangle inside the target, else the whole target.
  int64_t x0 = 0, y0 = 0, x1 = int64_t{p.width} - 1, y1 = int64_t{p.height} - 1;
  if (s.has_scissor) {
    const int64_t sx0 = s.scissor.x, sy0 = s.scissor.y, sx1 = sx0 + int64_t{s.scissor.width} - 1, sy1 = sy0 + int64_t{s.scissor.height} - 1;
    x0 = sx0 > x0 ? sx0 : x0;
    y0 = sy0 > y0 ? sy0 : y0;
    x1 = sx1 < x1 ? sx1 : x1;
    y1 = sy1 < y1 ? sy1 : y1;
    if (s.scissor.width == 0 || s.scissor.height == 0 || x0 > x1 || y0 > y1) return true;   // (everything is scissored away)
  }
  job.scissor = {static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y1)};

  // --- The vertex stage: attributes (table 1), vertex buffers (table 2), the IDVS programs, the FAU array.
  ByteView view;
  uint64_t attributes_va = 0, buffers_va = 0;
  if (pl->attribute_count != 0) {
    if (!arena_alloc(uint64_t{pl->attribute_count} * state::kAttributeBytes, 32, &view, &attributes_va)) [[unlikely]] return false;
    for (uint32_t i = 0; i < pl->attribute_count; ++i) {
      const GdInput& in = pl->inputs[i];
      const ByteView record = view.subview(uint64_t{i} * state::kAttributeBytes, state::kAttributeBytes);
      if (!in.used) {
        if (state::write_null_descriptor(record) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
        continue;
      }
      state::AttributeDesc a;
      a.format = in.format;
      a.buffer_index = in.slot;
      a.offset = static_cast<int32_t>(in.offset);
      a.stride = in.stride;
      a.per_instance = in.per_instance;
      a.divisor = in.divisor;
      if (in.offset > 0x7FFFFFFFu || state::write_attribute(record, a) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
    }
    if (!arena_alloc(uint64_t{kGdVertexBuffers} * state::kDescriptorBytes, 32, &view, &buffers_va)) [[unlikely]] return false;
    for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
      const ByteView record = view.subview(uint64_t{slot} * state::kDescriptorBytes, state::kDescriptorBytes);
      if ((pl->slots_used >> slot & 1) == 0) {
        if (state::write_null_descriptor(record) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
        continue;
      }
      const MaliValhallJmGdBuffer* buffer = s.vertex[slot];
      if (!buffer || s.vertex_offset[slot] > buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
      if (state::write_vertex_buffer(record, buffer->va(), buffer->size(), s.vertex_offset[slot]) != state::StateError::None) [[unlikely]] {
        return fail(GdFailure::StateRefused);
      }
    }
  }
  uint64_t table_va = 0;
  uint32_t padded = 0;
  {
    state::ResourceEntry entries[3] = {};
    entries[state::kTableAttribute] = {attributes_va, pl->attribute_count};
    entries[state::kTableAttributeBuffer] = {buffers_va, pl->attribute_count != 0 ? kGdVertexBuffers : 0};
    if (!arena_alloc(4 * state::kResourceEntryBytes, state::kResourceTableAlign, &view, &table_va)) [[unlikely]] return false;
    if (state::write_resource_table(view, ArrayView<const state::ResourceEntry>(entries, 3), &padded) != state::StateError::None) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
  }
  const Optional<uint64_t> vertex_resources = state::resources_word(table_va, padded);
  if (!vertex_resources) [[unlikely]] return fail(GdFailure::StateRefused);
  const gpu::ShaderMetadata& vm = pl->vs->metadata;
  uint64_t programs_va = 0;
  if (!arena_alloc(3 * state::kShaderProgramBytes, 32, &view, &programs_va)) [[unlikely]] return false;
  {
    state::ShaderProgramDesc program;
    program.stage = desc::ShaderStage::kVertex;
    program.warp_limit = desc::WarpLimit::kHalf;
    // [0] the position program (with the point-size store when the program writes one), [1] the position program for other primitives.
    program.binary = pl->vs->code_va;
    program.work_registers = work_registers_of(vm.target[vt::kRegisterAllocation]);
    program.preload = uint64_t{vm.target[vt::kPreloadMask] & 0xFFFF} << 48;
    bool ok = state::write_shader_program(view.first(state::kShaderProgramBytes), program) == state::StateError::None;
    if (pl->point_size && vm.target[vt::kNoPointSizeProgramOffset] != 0) {
      program.binary = pl->vs->code_va + vm.target[vt::kNoPointSizeProgramOffset];
      program.work_registers = work_registers_of(vm.target[vt::kNoPointSizeRegisterAllocation]);
      program.preload = uint64_t{vm.target[vt::kNoPointSizePreloadMask] & 0xFFFF} << 48;
    }
    ok &= state::write_shader_program(view.subview(state::kShaderProgramBytes, state::kShaderProgramBytes), program) == state::StateError::None;
    // [2] the varying program.
    if (vm.target[vt::kVaryingProgramOffset] != 0) {
      program.binary = pl->vs->code_va + vm.target[vt::kVaryingProgramOffset];
      program.work_registers = work_registers_of(vm.target[vt::kVaryingRegisterAllocation]);
      program.preload = uint64_t{vm.target[vt::kVaryingPreloadMask] & 0xFFFF} << 48;
      program.warp_limit = desc::WarpLimit::kFull;
      ok &= state::write_shader_program(view.subview(2 * state::kShaderProgramBytes, state::kShaderProgramBytes), program) == state::StateError::None;
    }
    if (!ok) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  job.idvs_programs = programs_va;
  job.varying_shader = vm.target[vt::kVaryingProgramOffset] != 0;
  job.varying_bytes = job.varying_shader ? vm.target[vt::kVaryingBytes] : 0;
  job.writes_point_size = mode == desc::DrawMode::kPoints && pl->point_size;
  job.fixed_primitive_size = mode == desc::DrawMode::kPoints ? pl->fixed_point_size : kFloatOne;
  job.vertex.resources = *vertex_resources;
  job.vertex.thread_storage = static_va_;
  if (!fau_words(*pl->vs, s, &job.vertex.fau, &job.vertex.push_words)) [[unlikely]] return false;

  // --- The fragment stage: samplers (table 3) and textures (table 4), its program, the FAU array; Depth/stencil and Blend.
  state::DrawDesc& dd = job.draw;
  ByteView zs_view;
  if (!arena_alloc(state::kDepthStencilBytes, 32, &zs_view, &dd.depth_stencil)) [[unlikely]] return false;
  if (state::write_depth_stencil(zs_view, pl->depth) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  const bool depth_target = p.depth != nullptr;
  state::DepthStencilState effective = pl->depth;
  if (!depth_target) effective = state::DepthStencilState();   // (no depth target: nothing to test or write)
  if (!depth_target && state::write_depth_stencil(zs_view, effective) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  state::PixelKillInputs kill;
  kill.zs_writes = state::depth_stencil_writes(effective);
  kill.zs_always_passes = state::depth_stencil_always_passes(effective);
  kill.blend_opaque = !pl->alpha_blend;
  dd.front_face_ccw = pl->front_ccw;
  dd.cull_front = pl->cull_front;
  dd.cull_back = pl->cull_back;
  if (!pl->fs) {
    kill.fragment.present = false;
    dd.kill = state::select_pixel_kill(kill);
    dd.has_fragment_shader = false;
  } else {
    const gpu::ShaderMetadata& fm = pl->fs->metadata;
    kill.fragment.writes_depth = fm.writes_depth;
    kill.fragment.can_discard = fm.discards;
    dd.kill = state::select_pixel_kill(kill);
    dd.render_target_mask = static_cast<uint8_t>((1u << pl->colour_targets) - 1);
    // Blend descriptors: one per target of the pass (a target the program does not write is Off).
    ByteView blend_view;
    if (!arena_alloc(uint64_t{p.colour_count} * state::kBlendBytes, 16, &blend_view, &dd.blend)) [[unlikely]] return false;
    for (uint32_t i = 0; i < p.colour_count; ++i) {
      state::BlendTarget t;
      t.enabled = i < pl->colour_targets;
      t.format = p.colour[i]->pixel_format();
      t.render_target = i;
      if (pl->alpha_blend) {
        t.state.enable = true;
        t.state.rgb = {state::BlendOp::Add, state::BlendFactor::SrcAlpha, state::BlendFactor::OneMinusSrcAlpha};
        t.state.alpha = t.state.rgb;
      }
      if (state::write_blend(blend_view.subview(uint64_t{i} * state::kBlendBytes, state::kBlendBytes), t) != state::StateError::None) [[unlikely]] {
        return fail(GdFailure::StateRefused);
      }
    }
    dd.blend_count = p.colour_count;
    // Textures and samplers of every unit up to the highest one sampled.
    const uint32_t units = pl->samplers_used == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(pl->samplers_used));
    uint64_t samplers_va = static_va_ + kStaticSamplerOffset, textures_va = 0;
    if (units != 0) {
      ByteView samplers, textures, planes;
      uint64_t planes_va = 0;
      if (!arena_alloc(uint64_t{units} * state::kSamplerBytes, 32, &samplers, &samplers_va) ||
          !arena_alloc(uint64_t{units} * state::kTextureBytes, 32, &textures, &textures_va) ||
          !arena_alloc(uint64_t{units} * state::kPlaneBytes, 32, &planes, &planes_va)) [[unlikely]] {
        return false;
      }
      for (uint32_t u = 0; u < units; ++u) {
        const ByteView sampler_out = samplers.subview(uint64_t{u} * state::kSamplerBytes, state::kSamplerBytes);
        const ByteView texture_out = textures.subview(uint64_t{u} * state::kTextureBytes, state::kTextureBytes);
        if ((pl->samplers_used >> u & 1) == 0) {
          if (state::write_null_descriptor(texture_out) != state::StateError::None ||
              !sampler_out.copy_from(static_.view().subview(kStaticSamplerOffset, state::kSamplerBytes))) [[unlikely]] {
            return fail(GdFailure::StateRefused);
          }
          continue;
        }
        MaliValhallJmGdImage* image = s.texture[u];
        const g::SamplerDesc& sd = s.sampler[u];
        if (!image || image->depth() || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(GdFailure::TextureRefused);
        for (uint32_t t = 0; t < p.colour_count; ++t)
          if (p.colour[t] == image) [[unlikely]] return fail(GdFailure::TextureRefused);   // (a target read in its own pass)
        if (sd.compare != g::CompareOp::Never || sd.unnormalized || sd.max_anisotropy > 1 || sd.custom_border ||
            (sd.separate_mag && sd.mag_filter != sd.filter) || sd.reduction != g::SamplerReduction::Weighted || sd.mip_filter != g::MipFilter::None) [[unlikely]] {
          return fail(GdFailure::TextureRefused);
        }
        state::SamplerState ss;
        ss.min_filter = ss.mag_filter = sd.filter == g::Filter::Linear ? state::Filter::Linear : state::Filter::Nearest;
        ss.wrap_s = wrap_of(sd.address_u);
        ss.wrap_t = wrap_of(sd.address_v);
        ss.wrap_r = desc::WrapMode::kClampToEdge;
        const g::Vec4 border = g::border_color_value(sd.border);
        ss.border[0] = bits_of(border.x);
        ss.border[1] = bits_of(border.y);
        ss.border[2] = bits_of(border.z);
        ss.border[3] = bits_of(border.w);
        state::TextureView tv;
        tv.format = image->pixel_format();
        tv.modifier = layout::Modifier::Linear;
        tv.width = image->extent().width;
        tv.height = image->extent().height;
        tv.base = image->va();
        if (state::write_sampler(sampler_out, ss) != state::StateError::None ||
            state::write_texture(texture_out, planes.subview(uint64_t{u} * state::kPlaneBytes, state::kPlaneBytes),
                                 planes_va + uint64_t{u} * state::kPlaneBytes, tv, texture_features_) != state::StateError::None) [[unlikely]] {
          return fail(GdFailure::TextureRefused);
        }
      }
    }
    state::ResourceEntry entries[5] = {};
    entries[state::kTableSampler] = {samplers_va, units == 0 ? 1u : units};   // (at least one sampler is always present, 11.3)
    entries[state::kTableTexture] = {textures_va, units};
    uint64_t fs_table = 0;
    uint32_t fs_padded = 0;
    if (!arena_alloc(8 * state::kResourceEntryBytes, state::kResourceTableAlign, &view, &fs_table)) [[unlikely]] return false;
    if (state::write_resource_table(view, ArrayView<const state::ResourceEntry>(entries, 5), &fs_padded) != state::StateError::None) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
    const Optional<uint64_t> fs_resources = state::resources_word(fs_table, fs_padded);
    uint64_t program_va = 0;
    if (!fs_resources || !arena_alloc(state::kShaderProgramBytes, 32, &view, &program_va)) [[unlikely]] return fail(GdFailure::StateRefused);
    state::ShaderProgramDesc program;
    program.stage = desc::ShaderStage::kFragment;
    program.binary = pl->fs->code_va;
    program.work_registers = work_registers_of(fm.target[vt::kRegisterAllocation]);
    program.preload = uint64_t{fm.target[vt::kPreloadMask] & 0xFFFF} << 48;
    program.helper_threads = (fm.target[vt::kFlags] & vt::kFlagTextures) != 0;   // (derivatives of the texture coordinates)
    if (state::write_shader_program(view, program) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
    dd.fragment.resources = *fs_resources;
    dd.fragment.shader = program_va;
    dd.fragment.thread_storage = static_va_;
    if (!fau_words(*pl->fs, s, &dd.fragment.fau, &dd.fragment.push_words)) [[unlikely]] return false;
  }
  // The depth range clamps (11.6): the viewport's.
  dd.minimum_z = bits_of(s.viewport.min_depth);
  dd.maximum_z = bits_of(s.viewport.max_depth);
  const ChainError added = state::add_malloc_vertex_job(p.chain, job);
  if (added == ChainError::NoSpace || added == ChainError::TooManyJobs) [[unlikely]] return fail(GdFailure::TooLarge);
  if (added != ChainError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  ++p.draws;
  return true;
}

// The colour preload (11.8, pre-frame 0): the program that samples every target at its pixel, the targets as textures, a nearest sampler with
// unnormalized coordinates, the preload Depth/stencil and Blend descriptors, and the three Draw records.
bool MaliValhallJmGraphicsDevice::write_preload(Pass& p, uint64_t* draws) {
  const MaliValhallJmGdShaderModule* program = preload_program(p.colour_count);
  if (!program) [[unlikely]] return fail(GdFailure::OutOfMemory);
  ByteView samplers, textures, planes, view;
  uint64_t samplers_va = 0, textures_va = 0, planes_va = 0, table_va = 0, program_va = 0, zs_va = 0, blend_va = 0;
  const uint32_t n = p.colour_count;
  if (!arena_alloc(uint64_t{n} * state::kSamplerBytes, 32, &samplers, &samplers_va) ||
      !arena_alloc(uint64_t{n} * state::kTextureBytes, 32, &textures, &textures_va) ||
      !arena_alloc(uint64_t{n} * state::kPlaneBytes, 32, &planes, &planes_va)) [[unlikely]] {
    return false;
  }
  state::SamplerState ss;
  ss.normalized_coordinates = false;
  for (uint32_t i = 0; i < n; ++i) {
    state::TextureView tv;
    tv.format = p.colour[i]->pixel_format();
    tv.width = p.width;
    tv.height = p.height;
    tv.base = p.colour[i]->va();
    if (state::write_sampler(samplers.subview(uint64_t{i} * state::kSamplerBytes, state::kSamplerBytes), ss) != state::StateError::None ||
        state::write_texture(textures.subview(uint64_t{i} * state::kTextureBytes, state::kTextureBytes),
                             planes.subview(uint64_t{i} * state::kPlaneBytes, state::kPlaneBytes), planes_va + uint64_t{i} * state::kPlaneBytes, tv,
                             texture_features_) != state::StateError::None) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
  }
  state::ResourceEntry entries[5] = {};
  entries[state::kTableSampler] = {samplers_va, n};
  entries[state::kTableTexture] = {textures_va, n};
  uint32_t padded = 0;
  if (!arena_alloc(8 * state::kResourceEntryBytes, state::kResourceTableAlign, &view, &table_va)) [[unlikely]] return false;
  if (state::write_resource_table(view, ArrayView<const state::ResourceEntry>(entries, 5), &padded) != state::StateError::None) [[unlikely]] {
    return fail(GdFailure::StateRefused);
  }
  const Optional<uint64_t> resources = state::resources_word(table_va, padded);
  if (!resources || !arena_alloc(state::kShaderProgramBytes, 32, &view, &program_va)) [[unlikely]] return fail(GdFailure::StateRefused);
  state::ShaderProgramDesc desc_program;
  desc_program.stage = desc::ShaderStage::kFragment;
  desc_program.binary = program->code_va;
  desc_program.work_registers = work_registers_of(program->metadata.target[vt::kRegisterAllocation]);
  desc_program.preload = uint64_t{program->metadata.target[vt::kPreloadMask] & 0xFFFF} << 48;
  if (state::write_shader_program(view, desc_program) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  ByteView zs, blend;
  if (!arena_alloc(state::kDepthStencilBytes, 32, &zs, &zs_va) || !arena_alloc(uint64_t{n} * state::kBlendBytes, 16, &blend, &blend_va)) [[unlikely]] {
    return false;
  }
  if (state::write_preload_depth_stencil(zs, false, false) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  for (uint32_t i = 0; i < n; ++i)
    if (state::write_preload_blend(blend.subview(uint64_t{i} * state::kBlendBytes, state::kBlendBytes), p.colour[i]->pixel_format(), i) !=
        state::StateError::None) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
  state::FrameShaderDraw colour;
  colour.shader.resources = *resources;
  colour.shader.shader = program_va;
  colour.shader.thread_storage = static_va_;
  colour.depth_stencil = zs_va;
  colour.blend = blend_va;
  colour.blend_count = n;
  colour.render_target_mask = static_cast<uint8_t>((1u << n) - 1);
  state::FrameShaderSetup setup;
  setup.colour_preload = &colour;
  uint64_t draws_va = 0;
  if (!arena_alloc(state::kFrameShaderDrawsBytes, 64, &view, &draws_va)) [[unlikely]] return false;
  state::FrameShaders modes;
  if (state::write_frame_shader_draws(view, draws_va, setup, &modes) != state::StateError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  *draws = draws_va;
  return true;
}

bool MaliValhallJmGraphicsDevice::run_chain(uint32_t slot, const MaliValhallJmChainBuilder& chain) {
  arena_.clean();
  ChainSubmission submission;
  submission.slot = slot;
  submission.first_job = chain.first();
  submission.vm = vm_.get();
  submission.memory = ConstByteView(arena_.view());
  submission.memory_gpu_address = arena_va_;
  uint64_t fence = 0;
  if (device_.submit(submission, &fence) != SubmitError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++chains_;
  if (device_.wait(slot, fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool MaliValhallJmGraphicsDevice::end_pass(Pass& p) {
  // The draws on slot 1, then the fragment job on slot 0 (10.6: the fragment job reads what the tiler binned).
  if (p.draws != 0) {
    if (!run_chain(1, p.chain)) [[unlikely]] return false;
    last_vertex_chain_ = p.chain.first();
  } else {
    last_vertex_chain_ = 0;
  }
  state::ColourTarget targets[kGdColourTargets];
  for (uint32_t i = 0; i < p.colour_count; ++i) {
    state::ColourTarget& t = targets[i];
    t.format = p.colour[i]->pixel_format();
    t.base = p.colour[i]->va();
    t.row_stride = p.colour[i]->pitch();
    t.surface_stride = p.colour[i]->surface_stride();
    t.clear = p.clear_colour;
    if (p.clear_colour && state::pack_clear_unorm(t.format, p.clear_value, true, t.clear_words) != state::StateError::None) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
  }
  state::DepthStencilTarget zs;
  state::FramebufferDesc fb;
  if (p.depth) {
    zs.format = PixelFormat::kZ32_FLOAT;
    zs.modifier = layout::Modifier::Linear;
    zs.base = p.depth->va();
    zs.row_stride = p.depth->pitch();
    zs.surface_stride = p.depth->surface_stride();
    zs.clear_depth = p.clear_depth;
    zs.depth_clear = p.clear_depth_value;
    zs.preload_depth = !p.clear_depth;
    zs.write_depth = true;
    zs.write_stencil = false;
    fb.zs = &zs;
  }
  fb.width = p.width;
  fb.height = p.height;
  fb.sample_positions = static_va_ + kStaticSamplePositionsOffset;
  fb.tiler = p.draws != 0 ? p.tiler_context : 0;
  fb.colour = ArrayView<const state::ColourTarget>(targets, p.colour_count);
  if (!p.clear_colour) {
    if (!write_preload(p, &fb.frame_shaders.draws)) [[unlikely]] return false;
    fb.frame_shaders.pre_frame0 = desc::PrePostFrameShaderMode::kIntersect;
  }
  ByteView view;
  uint64_t fb_va = 0;
  if (!arena_alloc(state::framebuffer_bytes(p.colour_count, p.depth != nullptr), 64, &view, &fb_va)) [[unlikely]] return false;
  state::FramebufferResult result;
  if (state::write_framebuffer(view, fb_va, fb, *device_.identity().model, &result) != state::StateError::None) [[unlikely]] {
    return fail(GdFailure::StateRefused);
  }
  MaliValhallJmChainBuilder fragment(arena_.view().subview(kGdVertexJobBytes, kGdFragmentJobBytes), arena_va_ + kGdVertexJobBytes);
  state::FragmentJobDesc job;
  job.framebuffer_pointer = result.pointer;
  job.max_x = p.width - 1;
  job.max_y = p.height - 1;
  if (state::add_fragment_job(fragment, job) != ChainError::None) [[unlikely]] return fail(GdFailure::StateRefused);
  for (uint32_t i = 0; i < p.colour_count; ++i) p.colour[i]->clean();
  if (p.depth) p.depth->clean();
  if (!run_chain(0, fragment)) [[unlikely]] return false;
  last_fragment_chain_ = fragment.first();
  last_draws_ = p.draws;
  ++passes_;
  return true;
}

bool MaliValhallJmGraphicsDevice::submit(g::ICommandBuffer* commands) {
  begin_call();
  MaliValhallJmGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || !recording || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  DrawState s;
  UniquePointer<Pass> pass;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass: {
        if (pass) [[unlikely]] return fail(GdFailure::BadPass);
        pass = UniquePointer<Pass>::make(allocator_, arena_.view().first(kGdVertexJobBytes), arena_va_);
        if (!pass) [[unlikely]] return fail(GdFailure::OutOfMemory);
        if (!begin_pass(*pass, c.pass)) [[unlikely]] return false;
        if (!s.has_viewport) {
          s.viewport = g::Viewport{0, 0, static_cast<float>(pass->width), static_cast<float>(pass->height), 0, 1};
        }
        break;
      }
      case g::RecordedCommand::Type::EndRenderPass: {
        if (!pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!end_pass(*pass)) [[unlikely]] return false;
        pass = UniquePointer<Pass>();
        s.has_viewport = s.has_scissor = false;
        break;
      }
      case g::RecordedCommand::Type::BindPipeline: s.pipeline = owned(pipelines_, c.pipeline); break;
      case g::RecordedCommand::Type::BindVertexBuffer:
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = owned(buffers_, c.buffer);
        s.vertex_offset[c.unit] = c.offset;
        break;
      case g::RecordedCommand::Type::BindIndexBuffer:
        s.index = owned(buffers_, c.buffer);
        s.index_offset = c.offset;
        s.index_type = c.index_type;
        break;
      case g::RecordedCommand::Type::PushConstants: s.constants = recording->constants().subview(c.constants_offset, c.constants_size); break;
      case g::RecordedCommand::Type::BindTexture:
        if (c.unit >= kGdTextureUnits || (c.has_view && (c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0))) [[unlikely]] {
          return fail(GdFailure::TextureRefused);
        }
        s.texture[c.unit] = owned(images_, c.image);
        s.sampler[c.unit] = c.sampler;
        break;
      case g::RecordedCommand::Type::SetViewport:
        s.viewport = c.viewport;
        s.has_viewport = true;
        break;
      case g::RecordedCommand::Type::SetScissor:
        s.scissor = c.scissor;
        s.has_scissor = true;
        break;
      case g::RecordedCommand::Type::SetTopology: s.topology = c.topology; break;
      case g::RecordedCommand::Type::Draw:
      case g::RecordedCommand::Type::DrawIndexed:
        if (!pass) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!draw(*pass, s, c, c.type == g::RecordedCommand::Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);
    }
  }
  if (pass) [[unlikely]] return fail(GdFailure::BadPass);   // (a pass that was never ended)
  return true;
}

}  // namespace hardware::mali_valhall_jm

#endif  // defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)
