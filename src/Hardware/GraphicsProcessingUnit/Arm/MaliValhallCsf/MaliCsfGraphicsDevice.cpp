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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGraphicsDevice.hpp"

#if defined(MALI_CSF_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfIncremental.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfTiler.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_csf {

namespace sf = emulation::softfloat;
namespace g = graphics;
namespace vt = mali_isa::valhall_target;

namespace {

constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3F00'0000u, kFloatOne = 0x3F80'0000u, kFloat255 = 0x437F'0000u;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kStaticBytes = 4096;
constexpr uint64_t kCodeAlign = 128;
static_assert(MaliCsfGraphicsDevice::kStaticSamplePositions + kSamplePositionBytes <= MaliCsfGraphicsDevice::kStaticOomContext);
static_assert(MaliCsfGraphicsDevice::kStaticOomContext + kOomContextBytes <= kStaticBytes);
static_assert(MaliCsfGraphicsDevice::kStaticOomContext % kOomContextAlignment == 0);
// The stream buffer: the main stream first, the passes' OOM handlers at its end.
constexpr uint64_t kHandlersOffset = kGdStreamBytes - uint64_t{kGdPassesPerSubmit} * kGdHandlerBytes;

// CS registers of the stream (outside every staging register: the IDVS SRs end at r65 on v12+, the FRAGMENT SRs at r55 on v14; the kernel's top
// four registers are r92..r95 with 96 work registers, the 10.9 minimum the board and every documented firmware have).
constexpr uint32_t kRangeReg = 68, kScratchReg = 72, kHeapReg = 76, kCounterReg = 80, kAddressReg = 84, kLengthReg = 86, kHandlerReg = 88;
constexpr uint32_t kLowestWorkRegisters = 96;
// Scoreboard entries: the main stream's (entry 0 is the kernel sequence's flush, 10.8) and the OOM handler's own three.
constexpr uint32_t kEndpointSlot = 1, kOtherSlot = 2, kFinishSlot = 3, kHandlerEndpoint = 4, kHandlerOther = 5, kHandlerFinish = 6;
// The end-of-pass cache flush signals its own entry (it waits for the three main ones, and may not wait on the entry it signals).
constexpr uint32_t kFlushSlot = 7;
constexpr uint32_t kMainEntries = 1u << kEndpointSlot | 1u << kOtherSlot | 1u << kFinishSlot;

// The element of `hive` that `object` is (null for one of another device, a destroyed one, or null).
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

// --- float bit patterns (the interface hands floats; the arithmetic is emulation::softfloat's)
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
// An unsigned integer as a float (exact below 2^24, the image sizes here).
float float_of(uint32_t value) {
  sf::Env env;
  return __builtin_bit_cast(float, static_cast<uint32_t>(sf::from_integer(sf::Format::F32, value, false, 0, env)));
}
// [0, 1] (NaN to 0) times 255 to nearest even: an 8-bit unorm channel.
uint32_t unorm8_of(uint32_t value) {
  sf::Env env;
  uint32_t v = static_cast<uint32_t>(sf::arm_minmax(sf::Format::F32, value, kFloatZero, true, true, env));
  v = static_cast<uint32_t>(sf::arm_minmax(sf::Format::F32, v, kFloatOne, false, true, env));
  if (sf::is_nan(sf::Format::F32, v)) v = kFloatZero;
  const uint64_t scaled = sf::mul(sf::Format::F32, v, kFloat255, env);
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, 8, true, 0, env));
}
// A float rounded down (or up) to a signed 32-bit integer, saturating; NaN gives 0.
int32_t to_int(uint32_t value, bool up) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) return 0;
  return static_cast<int32_t>(sf::to_integer_saturating(sf::Format::F32, value, up ? sf::Rounding::Up : sf::Rounding::Down, 32, false, 0, env));
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) bytes[at + k] = static_cast<uint8_t>(value >> (8 * k));
}

// The command-stream memory as 64-bit instructions. Safe: context memory is page aligned and a multiple of the page in size, and the views are
// taken from the stream buffer, which lives until shutdown().
ArrayView<uint64_t> instruction_words(ByteView bytes) {
  return ArrayView<uint64_t>(reinterpret_cast<uint64_t*>(bytes.data()), bytes.size() / sizeof(uint64_t));
}

Optional<VertexFormat> vertex_format(g::VertexFormat format) {
  switch (format) {
    case g::VertexFormat::Float1: return VertexFormat::Float1;
    case g::VertexFormat::Float2: return VertexFormat::Float2;
    case g::VertexFormat::Float3: return VertexFormat::Float3;
    case g::VertexFormat::Float4: return VertexFormat::Float4;
    default: return Optional<VertexFormat>();
  }
}

WrapMode wrap_of(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return WrapMode::Repeat;
    case g::AddressMode::ClampToEdge: return WrapMode::ClampToEdge;
    case g::AddressMode::MirrorRepeat: return WrapMode::MirroredRepeat;
    case g::AddressMode::ClampToBorder: return WrapMode::ClampToBorder;
    case g::AddressMode::MirrorOnce: return WrapMode::MirroredClampToEdge;
  }
  return WrapMode::Repeat;
}

// The pre-frame program that copies targets 0 .. n-1 into the tile buffer: SAMP[i] is target i, read at the pixel's centre (gl_FragCoord.xy) in
// texel coordinates (its sampler has unnormalized coordinates and nearest filters).
[[nodiscard]] bool preload_text(uint32_t targets, ByteBuffer& out) {
  auto put = [&](const char* text) { return out.append(StringView(text).bytes()); };
  auto digit = [](uint32_t i) {
    static constexpr char kDigits[] = "01234567";
    return StringView(&kDigits[i & 7], 1).bytes();
  };
  bool ok = put("FRAG\nDCL IN[0], POSITION, LINEAR\n");
  for (uint32_t i = 0; i < targets; ++i) {
    ok = ok && put("DCL OUT[") && out.append(digit(i)) && put("], COLOR[") && out.append(digit(i)) && put("]\nDCL SAMP[") && out.append(digit(i)) &&
         put("]\nDCL SVIEW[") && out.append(digit(i)) && put("], 2D, FLOAT\n");
  }
  for (uint32_t i = 0; i < targets; ++i)
    ok = ok && put("TEX OUT[") && out.append(digit(i)) && put("], IN[0], SAMP[") && out.append(digit(i)) && put("], 2D\n");
  return ok && put("END\n");
}

// The viewport transform appended to a vertex program, so that the position the tiler reads is in framebuffer coordinates: every write of the
// POSITION output P goes to a new temporary T; before END come
//   RCP R.x, T.w;   MUL T.xyz, T, R.xxxx;   MAD P.xyz, T, CONST[30], CONST[31];   MOV P.w, R.x
// False (with `message`) for a program that reads the rows the transform takes or has no room for two more temporaries.
[[nodiscard]] bool add_viewport_transform(gcn::TgsiShader& shader, const char** message) {
  int32_t position = -1;
  for (uint32_t k = 0; k < shader.outputs && k < gcn::TgsiShader::kMaxOutputs; ++k)
    if (shader.output_semantic[k] == gcn::TgsiSemantic::Position) position = static_cast<int32_t>(k);
  if (position < 0) return true;   // (the back end refuses it with its own message)
  if (shader.consts > kGdViewportRow) [[unlikely]] {
    *message = "the vertex program reads CONST[30] or above (the rows of the viewport transform)";
    return false;
  }
  if (shader.temps + 2 > gcn::TgsiShader::kMaxTemps) [[unlikely]] {
    *message = "the vertex program has no room for the viewport transform's temporaries";
    return false;
  }
  const uint16_t t = static_cast<uint16_t>(shader.temps), r = static_cast<uint16_t>(shader.temps + 1), p = static_cast<uint16_t>(position);
  uint64_t end = shader.instructions.count();
  for (uint64_t i = 0; i < shader.instructions.count(); ++i) {
    gcn::TgsiInst& inst = shader.instructions[i];
    if (inst.dst.file == gcn::TgsiFile::Out && inst.dst.index == p) {
      inst.dst.file = gcn::TgsiFile::Temp;
      inst.dst.index = t;
    }
    if (inst.op == gcn::TgsiOp::End && end == shader.instructions.count()) end = i;
  }
  auto source = [](gcn::TgsiFile file, uint16_t index, int32_t broadcast) {
    gcn::TgsiSrc s;
    s.file = file;
    s.index = index;
    if (broadcast >= 0)
      for (uint8_t& c : s.swizzle) c = static_cast<uint8_t>(broadcast);
    return s;
  };
  auto target = [](gcn::TgsiFile file, uint16_t index, uint8_t mask) {
    gcn::TgsiDst d;
    d.file = file;
    d.index = index;
    d.mask = mask;
    return d;
  };
  gcn::TgsiInst code[4];
  code[0].op = gcn::TgsiOp::Rcp;
  code[0].dst = target(gcn::TgsiFile::Temp, r, 0x1);
  code[0].src[0] = source(gcn::TgsiFile::Temp, t, 3);
  code[0].src_count = 1;
  code[1].op = gcn::TgsiOp::Mul;
  code[1].dst = target(gcn::TgsiFile::Temp, t, 0x7);
  code[1].src[0] = source(gcn::TgsiFile::Temp, t, -1);
  code[1].src[1] = source(gcn::TgsiFile::Temp, r, 0);
  code[1].src_count = 2;
  code[2].op = gcn::TgsiOp::Mad;
  code[2].dst = target(gcn::TgsiFile::Out, p, 0x7);
  code[2].src[0] = source(gcn::TgsiFile::Temp, t, -1);
  code[2].src[1] = source(gcn::TgsiFile::Const, kGdViewportRow, -1);
  code[2].src[2] = source(gcn::TgsiFile::Const, kGdViewportRow + 1, -1);
  code[2].src_count = 3;
  code[3].op = gcn::TgsiOp::Mov;
  code[3].dst = target(gcn::TgsiFile::Out, p, 0x8);
  code[3].src[0] = source(gcn::TgsiFile::Temp, r, 0);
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
  static constexpr const char* kNames[] = {"none",         "not recorded", "bad pass",   "bad draw", "state refused", "texture refused",
                                           "too large",    "out of memory", "submit refused", "job failed", "busy", "unsupported"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- resources ---------------------------------------------------------------------------------------------------------------------------------

class MaliCsfGdBuffer final : public g::IBuffer {
 public:
  explicit MaliCsfGdBuffer(uint64_t size) : size_(size) {}
  [[nodiscard]] bool init(MaliCsfContext& context) { return context.allocate(size_, kMapNoExec, &memory_) == Status::Ok; }
  void release(MaliCsfContext& context) {
    context.free(memory_);
    memory_ = nullptr;
  }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_ ? memory_->host().first(size_) : ByteView(); }
  void unmap() override {
    if (memory_) memory_->clean();
  }
  uint64_t va() const { return memory_ ? memory_->va : 0; }

 private:
  uint64_t size_ = 0;
  ContextMemory* memory_ = nullptr;
};

class MaliCsfGdImage final : public g::IImage {
 public:
  explicit MaliCsfGdImage(const g::ImageDesc& desc) : desc_(desc) {}

  // Level 0 of a linear B8G8R8A8 / R8G8B8A8 colour image (a target, a texture, or both) or of a D32Float depth target; rows 64-byte aligned.
  // Unsupported for a description the device does not take, OutOfMemory when its memory could not be had.
  [[nodiscard]] Status init(MaliCsfContext& context) {
    const g::ImageDesc& d = desc_;
    if (d.extent.width == 0 || d.extent.height == 0 || d.extent.width > kGdMaxDimension || d.extent.height > kGdMaxDimension || d.samples != 1 ||
        d.mip_levels != 1 || d.kind != g::TextureKind::Texture2D || d.layers != 1 || d.stencil || d.centre_samples) [[unlikely]]
      return Status::Unsupported;
    if (d.format == g::Format::D32Float) {
      if (d.usage != g::kImageDepthAttachment) [[unlikely]] return Status::Unsupported;   // (no depth textures: kFeature2DepthTextures is not offered)
    } else {
      constexpr uint32_t kTaken = g::kImageColorAttachment | g::kImagePresent | g::kImageSampled;
      if ((d.format != g::Format::B8G8R8A8Unorm && d.format != g::Format::R8G8B8A8Unorm) || d.usage == 0 || (d.usage & ~kTaken) != 0) [[unlikely]]
        return Status::Unsupported;
    }
    pitch_ = (uint64_t{d.extent.width} * 4 + 63) & ~uint64_t{63};
    return context.allocate(pitch_ * d.extent.height, kMapNoExec, &memory_) == Status::Ok ? Status::Ok : Status::OutOfMemory;
  }
  void release(MaliCsfContext& context) {
    context.free(memory_);
    memory_ = nullptr;
  }

  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || memory_ == nullptr || out.size() < count) [[unlikely]] return false;
    memory_->invalidate();
    const ConstByteView bytes = memory_->host();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ConstByteView row = bytes.subview(uint64_t{y} * pitch_, uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) out[uint64_t{y} * desc_.extent.width + x] = to_argb(load32(row, uint64_t{x} * 4));
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || memory_ == nullptr || pixels.size() != count) [[unlikely]] return false;
    const ByteView bytes = memory_->host();
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      const ByteView row = bytes.subview(uint64_t{y} * pitch_, uint64_t{desc_.extent.width} * 4);
      for (uint32_t x = 0; x < desc_.extent.width; ++x) store32(row, uint64_t{x} * 4, to_argb(pixels[uint64_t{y} * desc_.extent.width + x]));
    }
    memory_->clean();
    return true;
  }
  // The depth values of a D32Float target (their bit patterns copied: no arithmetic).
  bool read_depth_subresource(uint32_t level, uint32_t layer, ArrayView<float> depth_out, ArrayView<uint8_t> stencil) override {
    const uint64_t count = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!depth() || memory_ == nullptr || level != 0 || layer != 0 || depth_out.size() < count || !stencil.empty()) [[unlikely]] return false;
    memory_->invalidate();
    const ConstByteView bytes = memory_->host();
    for (uint32_t y = 0; y < desc_.extent.height; ++y)
      for (uint32_t x = 0; x < desc_.extent.width; ++x)
        depth_out[uint64_t{y} * desc_.extent.width + x] = __builtin_bit_cast(float, load32(bytes, uint64_t{y} * pitch_ + uint64_t{x} * 4));
    return true;
  }

  bool depth() const { return desc_.format == g::Format::D32Float; }
  uint32_t usage() const { return desc_.usage; }
  ColorFormat colour_format() const { return desc_.format == g::Format::B8G8R8A8Unorm ? ColorFormat::B8G8R8A8Unorm : ColorFormat::R8G8B8A8Unorm; }
  uint64_t va() const { return memory_ ? memory_->va : 0; }
  uint32_t pitch() const { return static_cast<uint32_t>(pitch_); }
  void clean() {
    if (memory_) memory_->clean();
  }

 private:
  // 0xAARRGGBB to and from the memory word: B8G8R8A8 is that word already, R8G8B8A8 has red and blue exchanged (the swap is its own inverse).
  uint32_t to_argb(uint32_t word) const {
    if (desc_.format == g::Format::B8G8R8A8Unorm) return word;
    return (word & 0xFF00'FF00u) | (word >> 16 & 0xFFu) | (word & 0xFFu) << 16;
  }

  g::ImageDesc desc_;
  uint64_t pitch_ = 0;
  ContextMemory* memory_ = nullptr;
};

class MaliCsfGdShaderModule final : public g::IShaderModule {
 public:
  MaliCsfGdShaderModule(allocators::IAllocator& allocator, g::ShaderStage stage) : text(allocator), uniforms(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer text;                    // the TGSI program (a fragment program is compiled again for a pipeline with more targets)
  gpu::ShaderMetadata metadata;
  List<gpu::ShaderUniform> uniforms;  // the FAU words in push order
  uint64_t code_va = 0;               // where the code is (the position program at 0 for a vertex module)
  uint64_t code_bytes = 0;

 private:
  g::ShaderStage stage_;
};

namespace {
// The compiled program of `from` (not its text) into `to`.
[[nodiscard]] bool copy_program(MaliCsfGdShaderModule& to, const MaliCsfGdShaderModule& from) {
  to.metadata = from.metadata;
  to.code_va = from.code_va;
  to.code_bytes = from.code_bytes;
  to.uniforms.clear();
  return to.uniforms.append(ArrayView<const gpu::ShaderUniform>(from.uniforms.view().data(), from.uniforms.count()));
}
}  // namespace

// A vertex shader input the pipeline feeds (IN[location]).
struct GdInput {
  bool used = false;
  VertexFormat format = VertexFormat::Float4;
  uint8_t slot = 0;
  uint32_t offset = 0, stride = 0;
  bool per_instance = false;
  uint32_t divisor = 1;
};

class MaliCsfGdPipeline final : public g::IPipeline {
 public:
  explicit MaliCsfGdPipeline(allocators::IAllocator& allocator) : vs_program(allocator, g::ShaderStage::Vertex), fs_program(allocator, g::ShaderStage::Fragment) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }
  // The programs run, copied from the modules (or the fragment one compiled again for this pipeline's targets), so that the modules may be
  // destroyed while the pipeline lives (their code stays in the code buffer while any pipeline does).
  const MaliCsfGdShaderModule* vs = nullptr;
  const MaliCsfGdShaderModule* fs = nullptr;   // null: no fragment program
  MaliCsfGdShaderModule vs_program, fs_program;
  GdInput inputs[kGdVertexAttributes];
  uint32_t attribute_count = 0;                // descriptors in table 1 (the highest input used + 1)
  uint32_t slots_used = 0;                     // bit n: vertex buffer n is read
  uint32_t samplers_used = 0;                  // bit n: texture unit n is sampled
  uint32_t colour_targets = 1;
  bool point_size = false;                     // the vertex program writes gl_PointSize
  uint32_t fixed_point_size = kFloatOne;
  bool cull_front = false, cull_back = false, front_ccw = true;
  bool depth_clip = true;
  bool depth_test = false, depth_write = false;
  bool alpha_blend = false;
};

// --- the device -------------------------------------------------------------------------------------------------------------------------------

struct MaliCsfGraphicsDevice::DrawState {
  const MaliCsfGdPipeline* pipeline = nullptr;
  const MaliCsfGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  const MaliCsfGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  ConstByteView constants;
  MaliCsfGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  bool has_viewport = false, has_scissor = false;
  g::Viewport viewport;
  g::Rect2D scissor;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

struct MaliCsfGraphicsDevice::Pass {
  MaliCsfGdImage* colour[kGdColourTargets] = {};
  MaliCsfGdImage* depth = nullptr;
  uint32_t colour_count = 0;
  uint32_t width = 0, height = 0;
  bool clear_colour = false, clear_depth = false;
  uint32_t clear_rgba8 = 0;
  uint32_t clear_depth_bits = kFloatOne;
  TilerEncoded tiler;
  FramebufferEncoded normal, continuing;
  uint32_t draws = 0;
};

// Turns one recording into the descriptors of the arena and the instructions of the stream.
class MaliCsfGraphicsDevice::Encoder {
 public:
  Encoder(MaliCsfGraphicsDevice& device, const CsEncoding& encoding, uint32_t cs_registers)
      : d_(device), arena_(device.arena_->host(), device.arena_->va),
        stream_(encoding, instruction_words(device.stream_->host().first(kHandlersOffset)), cs_registers), arch_(device.arch_) {}

  [[nodiscard]] bool begin_job();
  [[nodiscard]] bool begin_pass(Pass& p, const g::RenderPassBegin& pass);
  [[nodiscard]] bool draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed);
  [[nodiscard]] bool end_pass(Pass& p);
  [[nodiscard]] bool end_job(uint32_t* bytes);
  uint32_t passes() const { return passes_; }

 private:
  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) { return d_.fail(failure, line); }
  // A refused descriptor or instruction: OutOfMemory from the arena and a full stream are TooLarge, the rest StateRefused.
  bool refused(Status s, uint32_t line = __builtin_LINE()) {
    if (s == Status::OutOfMemory || stream_.error() == CsError::Full) return d_.fail(GdFailure::TooLarge, line);
    return d_.fail(GdFailure::StateRefused, line);
  }
  [[nodiscard]] bool alloc(uint64_t bytes, uint64_t align, ByteView* view, uint64_t* va, uint32_t line = __builtin_LINE()) {
    if (!arena_.allocate(bytes, align, view, va)) [[unlikely]] return d_.fail(GdFailure::TooLarge, line);
    return true;
  }
  [[nodiscard]] bool fau(const MaliCsfGdShaderModule& module, const DrawState* s, uint64_t* value);
  [[nodiscard]] bool spd(const ShaderProgramDesc& program, uint64_t* va);
  [[nodiscard]] bool spd_pair(const ShaderProgramDesc& first, const ShaderProgramDesc* second, uint64_t* va);
  [[nodiscard]] bool frame_shaders(Pass& p, uint64_t* dcds);
  [[nodiscard]] bool framebuffer(Pass& p, bool continuing, uint64_t dcds, FramebufferEncoded* out);

  MaliCsfGraphicsDevice& d_;
  DescriptorArena arena_;
  CsBuilder stream_;
  uint32_t arch_;
  uint32_t passes_ = 0;
  uint32_t zero_reg_ = 0;
};

MaliCsfGraphicsDevice::MaliCsfGraphicsDevice(allocators::IAllocator& allocator, MaliCsfDevice& device)
    : allocator_(allocator), device_(device), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator), recorders_(allocator) {
  (void)name_.assign("Arm Mali (CSF)");
}

MaliCsfGraphicsDevice::~MaliCsfGraphicsDevice() { shutdown(); }

void MaliCsfGraphicsDevice::shutdown() {
  if (pending_ != 0) (void)wait_pending();
  if (context_) {
    ObjectCursor cursor;
    for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) buffers_.element(cursor)->release(*context_);
    for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) images_.element(cursor)->release(*context_);
  }
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  modules_.clear();
  recorders_.clear();
  for (MaliCsfGdShaderModule*& p : preload_) p = nullptr;
  if (context_) {
    // (the queue is idle here: the heap of the context's VM goes first, then the group, the memory and the VM, MaliCsfContext::destroy)
    if (have_heap_) (void)device_.destroy_heap(context_->vm(), heap_.id);
    context_->destroy();
  }
  have_heap_ = false;
  heap_ = HeapInfo();
  code_ = arena_ = stream_ = static_ = nullptr;
  code_used_ = 0;
  context_ = UniquePointer<MaliCsfContext>();
  backend_ = UniquePointer<mali_isa::MaliIsaValhallBackend>();
  ready_ = false;
}

Status MaliCsfGraphicsDevice::initialize() {
  if (ready_) return Status::Ok;
  if (device_.state() != DeviceState::Active && device_.state() != DeviceState::Suspended) [[unlikely]] return Status::InvalidArgument;
  if (device_.state() == DeviceState::Suspended) {
    const Status woken = device_.wake();
    if (woken != Status::Ok) [[unlikely]] return woken;
  }
  const GpuId& id = device_.id();
  arch_ = id.arch_major;
  isa_arch_ = static_cast<uint8_t>(id.arch_major << 4 | (id.arch_minor & 0xF));
  if (arch_ < 10 || arch_ > 14) [[unlikely]] return Status::Unsupported;
  (void)name_.assign("Arm ");
  (void)name_.append(device_.name());
  const GpuInfo& info = device_.info();
  tile_budget_ = tile_budget(id, info);
  tiler_levels_ = info.tiler_max_levels();
  if (tiler_levels_ == 0 || tiler_levels_ > kHierarchyLevels) [[unlikely]] return Status::Unsupported;

  backend_ = UniquePointer<mali_isa::MaliIsaValhallBackend>::make(allocator_, allocator_, isa_arch_);
  context_ = UniquePointer<MaliCsfContext>::make(allocator_, device_, allocator_);
  if (!backend_ || !context_) [[unlikely]] {
    shutdown();
    return Status::OutOfMemory;
  }
  Status s = context_->create();
  if (s == Status::Ok && context_->cs_reg_count() < kLowestWorkRegisters) [[unlikely]] s = Status::Unsupported;
  if (s == Status::Ok) {
    HeapCreate heap;
    heap.initial_chunk_count = kGdInitialChunks;
    heap.max_chunks = kGdMaxChunks;
    heap.chunk_size = kGdChunkBytes;
    heap.target_in_flight = 1;
    s = device_.create_heap(context_->vm(), heap, &heap_);
    have_heap_ = s == Status::Ok;
  }
  if (s == Status::Ok) s = context_->allocate(kGdCodeBytes, kMapReadOnly, &code_);
  if (s == Status::Ok) s = context_->allocate(kGdArenaBytes, kMapNoExec, &arena_);
  if (s == Status::Ok) s = context_->allocate(kGdStreamBytes, kMapNoExec, &stream_);
  if (s == Status::Ok) s = context_->allocate(kStaticBytes, kMapNoExec, &static_);
  if (s == Status::Ok) {
    // Local Storage without TLS or WLS, the default sampler (every table has one, MaliValhallJm.md 11.3), the sample positions, the OOM context.
    const ByteView bytes = static_->host();
    const SamplerState sampler;
    s = encode_local_storage(arch_, bytes.subview(kStaticLocalStorage, kLocalStorageBytes));
    if (s == Status::Ok) s = encode_sampler(arch_, sampler, bytes.subview(kStaticSampler, kResourceDescriptorBytes));
    if (s == Status::Ok && !write_sample_positions(bytes.subview(kStaticSamplePositions, kSamplePositionBytes))) [[unlikely]] s = Status::InvalidArgument;
    if (s == Status::Ok) s = init_oom_context(bytes.subview(kStaticOomContext, kOomContextBytes));
    static_->clean();
  }
  if (s != Status::Ok) [[unlikely]] {
    shutdown();
    return s;
  }
  ready_ = true;
  return Status::Ok;
}

g::DeviceInfo MaliCsfGraphicsDevice::info() const {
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

uint64_t MaliCsfGraphicsDevice::gpu_address(const g::IBuffer* buffer) const {
  const MaliCsfGdBuffer* b = owned(buffers_, buffer);
  return b ? b->va() : 0;
}
uint64_t MaliCsfGraphicsDevice::gpu_address(const g::IImage* image) const {
  const MaliCsfGdImage* i = owned(images_, image);
  return i ? i->va() : 0;
}
uint64_t MaliCsfGraphicsDevice::shader_address(const g::IShaderModule* module) const {
  const MaliCsfGdShaderModule* m = owned(modules_, module);
  return m ? m->code_va : 0;
}

g::IBuffer* MaliCsfGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  begin_call();
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex | g::kBufferGpuOnly;
  if (!ready_) [[unlikely]] return nullptr;
  if (size == 0 || (usage & ~kTaken) != 0) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliCsfGdBuffer* buffer = buffers_.emplace(size);
  if (buffer == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!buffer->init(*context_)) [[unlikely]] {
    (void)buffers_.erase(buffer);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  return buffer;
}

void MaliCsfGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  MaliCsfGdBuffer* b = owned(buffers_, buffer);
  if (b == nullptr) return;
  if (pending_ != 0) (void)wait_pending();   // (the GPU may still read it)
  b->release(*context_);
  (void)buffers_.erase(b);
}

g::IImage* MaliCsfGraphicsDevice::create_image(const g::ImageDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  MaliCsfGdImage* image = images_.emplace(desc);
  if (image == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  const Status made = image->init(*context_);
  if (made != Status::Ok) [[unlikely]] {
    image->release(*context_);
    (void)images_.erase(image);
    (void)fail(made == Status::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::Unsupported);
    return nullptr;
  }
  return image;
}

void MaliCsfGraphicsDevice::destroy_image(g::IImage* image) {
  MaliCsfGdImage* i = owned(images_, image);
  if (i == nullptr) return;
  if (pending_ != 0) (void)wait_pending();
  i->release(*context_);
  (void)images_.erase(i);
}

// Code goes into the code buffer, 128-byte aligned, one program after another. The space is taken back when no module and no pipeline is left
// (code addresses stay put while any program may still be named by a descriptor).
bool MaliCsfGraphicsDevice::compile_into(MaliCsfGdShaderModule& module, g::ShaderStage stage, ConstByteView text, uint32_t colour_targets) {
  const StringView source(text);
  gcn::TgsiShader shader(allocator_);
  uint32_t line = 0;
  shader_message_ = "";
  if (!gcn::parse_tgsi(allocator_, source, &shader, &shader_message_, &line)) [[unlikely]] return fail(GdFailure::StateRefused);
  if ((stage == g::ShaderStage::Fragment) != shader.fragment) [[unlikely]] {
    shader_message_ = "the program is of another stage";
    return fail(GdFailure::StateRefused);
  }
  if (stage == g::ShaderStage::Vertex && !add_viewport_transform(shader, &shader_message_)) [[unlikely]] return fail(GdFailure::StateRefused);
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
    // Varyings past the LD_VAR_BUF range go through Attribute descriptors of resource table 61, which the 6-bit entry count of a resource table
    // (padded to four: at most 60 tables) cannot name (status file, open gaps).
    shader_message_ = "the fragment program reads a varying outside the LD_VAR_BUF range (COLOR, FOG or a high GENERIC)";
    return fail(GdFailure::Unsupported);
  }
  for (const gpu::ShaderUniform& u : binary.uniforms) {
    if (u.kind == gpu::ShaderUniform::Kind::Target) [[unlikely]] {
      shader_message_ = "the program needs a back-end word the device does not supply";
      return fail(GdFailure::Unsupported);
    }
  }
  if (binary.uniforms.count() > kMaxPushWords) [[unlikely]] {
    shader_message_ = "the program has more uniforms than one FAU array holds";
    return fail(GdFailure::Unsupported);
  }
  module.metadata = binary.metadata;
  module.uniforms.clear();
  if (!module.uniforms.append(ArrayView<const gpu::ShaderUniform>(binary.uniforms.view().data(), binary.uniforms.count()))) [[unlikely]]
    return fail(GdFailure::OutOfMemory);
  const uint64_t bytes = binary.code.size();
  const uint64_t start = (code_used_ + kCodeAlign - 1) & ~(kCodeAlign - 1);
  if (bytes == 0 || start > kGdCodeBytes || bytes > kGdCodeBytes - start) [[unlikely]] return fail(GdFailure::OutOfMemory);
  if (!code_->host().subview(start, bytes).copy_from(binary.code.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  code_->clean();
  module.code_va = code_->va + start;
  module.code_bytes = bytes;
  code_used_ = start + bytes;
  return true;
}

g::IShaderModule* MaliCsfGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) || desc.tgsi == nullptr) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment programs";
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliCsfGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (module == nullptr) [[unlikely]] {
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!module->text.append(StringView(desc.tgsi).bytes())) [[unlikely]] {
    (void)modules_.erase(module);
    (void)fail(GdFailure::OutOfMemory);
    return nullptr;
  }
  if (!compile_into(*module, desc.stage, module->text.view(), 1)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}

void MaliCsfGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  MaliCsfGdShaderModule* m = owned(modules_, module);
  if (m == nullptr) return;
  for (MaliCsfGdShaderModule* p : preload_)
    if (p == m) return;   // (the device's own programs stay)
  (void)modules_.erase(m);
  if (modules_.count() == 0 && pipelines_.count() == 0 && pending_ == 0) code_used_ = 0;
}

const MaliCsfGdShaderModule* MaliCsfGraphicsDevice::preload_program(uint32_t targets) {
  if (targets == 0 || targets > kGdColourTargets) [[unlikely]] return nullptr;
  if (preload_[targets - 1] != nullptr) return preload_[targets - 1];
  MaliCsfGdShaderModule* module = modules_.emplace(allocator_, g::ShaderStage::Fragment);
  if (module == nullptr) [[unlikely]] return nullptr;
  if (!preload_text(targets, module->text) || !compile_into(*module, g::ShaderStage::Fragment, module->text.view(), targets)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  preload_[targets - 1] = module;
  return module;
}

g::IPipeline* MaliCsfGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& d) {
  begin_call();
  if (!ready_) [[unlikely]] return nullptr;
  const MaliCsfGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const MaliCsfGdShaderModule* fs = owned(modules_, d.fragment_shader);
  const bool refused = vs == nullptr || vs->stage() != g::ShaderStage::Vertex || (d.fragment_shader && (fs == nullptr || fs->stage() != g::ShaderStage::Fragment));
  // What the device does not offer (DeviceInfo): every one of these is refused rather than ignored.
  const bool unsupported = d.geometry_shader || d.hull_shader || d.domain_shader || d.stream_output_count != 0 || d.multisample || d.alpha_to_coverage ||
                           d.stencil.enable || d.separate_back_stencil || d.clip_distances != 0 || d.cull_distances != 0 || d.conservative ||
                           d.fill_mode != g::FillMode::Solid || d.separate_back_fill || d.depth_bias.enabled() || d.depth_bias_modes != 0 ||
                           d.logic_op_enable || d.line_mode != g::LineMode::Aliased || d.forced_samples != 0 || d.provoking_last || d.independent_blend ||
                           d.blend.custom || d.vertex_stores || d.fragment_stores || d.geometry_stores || d.tessellation_stores || d.points.enable;
  if (refused) [[unlikely]] {
    (void)fail(GdFailure::StateRefused);
    return nullptr;
  }
  if (unsupported || d.color_target_count == 0 || d.color_target_count > kGdColourTargets || d.texture_count > kGdTextureUnits ||
      d.attribute_count > g::kMaxVertexAttributes || d.varying_count > kGdVaryings) [[unlikely]] {
    (void)fail(GdFailure::Unsupported);
    return nullptr;
  }
  MaliCsfGdPipeline* p = pipelines_.emplace(allocator_);
  if (p == nullptr) [[unlikely]] {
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
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const g::VertexAttribute& a = d.attributes[i];
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers || a.offset > 0x7FFF'FFFFu) [[unlikely]] return refuse(GdFailure::Unsupported);
    const Optional<VertexFormat> format = vertex_format(a.format);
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
  const uint32_t fetched = vs->metadata.attributes_used;
  for (uint32_t i = 0; i < kGdVertexAttributes; ++i) {
    if ((fetched >> i & 1) == 0) continue;
    if (!p->inputs[i].used) [[unlikely]] return refuse(GdFailure::StateRefused);
    p->attribute_count = i + 1;
    p->slots_used |= 1u << p->inputs[i].slot;
  }
  p->point_size = (vs->metadata.target[vt::kFlags] & vt::kFlagPointSize) != 0;
  p->fixed_point_size = bits_of(d.points.size);
  if (fs != nullptr) {
    if (d.color_target_count == 1) {
      if (!copy_program(p->fs_program, *fs)) [[unlikely]] return refuse(GdFailure::OutOfMemory);
    } else {
      // (COLOR[0] written to every target, or the further COLOR outputs, need the program compiled for this many targets)
      if (!p->fs_program.text.append(fs->text.view())) [[unlikely]] return refuse(GdFailure::OutOfMemory);
      if (!compile_into(p->fs_program, g::ShaderStage::Fragment, p->fs_program.text.view(), d.color_target_count)) [[unlikely]] {
        (void)pipelines_.erase(p);
        return nullptr;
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
  p->depth_test = d.depth_test;   // (without kFeatureBlendState the depth test is LessEqual)
  p->depth_write = d.depth_test && d.depth_write;
  p->alpha_blend = d.alpha_blend;
  return p;
}

void MaliCsfGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  MaliCsfGdPipeline* p = owned(pipelines_, pipeline);
  if (p != nullptr) (void)pipelines_.erase(p);
  if (modules_.count() == 0 && pipelines_.count() == 0 && pending_ == 0) code_used_ = 0;
}

g::ICommandBuffer* MaliCsfGraphicsDevice::create_command_buffer() {
  begin_call();
  MaliCsfGdCommands* commands = recorders_.emplace(allocator_, kGdPushConstantBytes);
  if (commands == nullptr) [[unlikely]] (void)fail(GdFailure::OutOfMemory);
  return commands;
}

void MaliCsfGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  MaliCsfGdCommands* c = owned(recorders_, commands);
  if (c == nullptr) return;
  if (pending_commands_ == c) (void)wait_pending();
  (void)recorders_.erase(c);
}

bool MaliCsfGraphicsDevice::present(g::IImage* image) {
  begin_call();
  (void)image;
  return fail(GdFailure::Unsupported);   // (no display engine: sections 12 and 13)
}

// --- encoding -----------------------------------------------------------------------------------------------------------------------------------

bool MaliCsfGraphicsDevice::Encoder::begin_job() {
  zero_reg_ = stream_.usable_registers() - 1;   // holds 0: the cache flushes are never skipped (10.9)
  stream_.select_scoreboards(kEndpointSlot, kOtherSlot);
  stream_.request_resources(kResourceIdvs | kResourceTiler | kResourceFragment);
  const Status s = encode_heap_set(stream_, kHeapReg, d_.heap_.context_va);
  return s == Status::Ok || refused(s);
}

// The FAU array of `module` for a draw (or a frame shader, s null): CONST rows 0..29 from the pushed constants (zero past what was pushed), rows 30
// and 31 the viewport's scale and offset, literals as given. 0 for a program without uniforms.
bool MaliCsfGraphicsDevice::Encoder::fau(const MaliCsfGdShaderModule& module, const DrawState* s, uint64_t* value) {
  *value = 0;
  const uint32_t words = static_cast<uint32_t>(module.uniforms.count());
  if (words == 0) return true;
  const uint32_t count64 = (words + 1) / 2;
  ByteView out;
  uint64_t va = 0;
  if (!alloc(uint64_t{count64} * 8, 64, &out, &va)) [[unlikely]] return false;
  uint32_t viewport[8] = {};
  if (s != nullptr) {
    // scale (w/2, h/2, max - min), offset (x + w/2, y + h/2, min).
    const g::Viewport& v = s->viewport;
    const uint32_t half_w = f_mul(bits_of(v.width), kFloatHalf), half_h = f_mul(bits_of(v.height), kFloatHalf);
    const uint32_t rows[8] = {half_w, half_h, f_sub(bits_of(v.max_depth), bits_of(v.min_depth)), kFloatZero,
                              f_add(bits_of(v.x), half_w), f_add(bits_of(v.y), half_h), bits_of(v.min_depth), kFloatOne};
    for (uint32_t i = 0; i < 8; ++i) viewport[i] = rows[i];
  }
  uint32_t j = 0;
  for (const gpu::ShaderUniform& u : module.uniforms) {
    uint32_t word = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint64_t byte = uint64_t{u.index} * 16 + static_cast<uint64_t>(u.component & 3u) * 4;
      if (u.index >= kGdViewportRow && u.index < kGdViewportRow + 2) {
        word = viewport[(u.index - kGdViewportRow) * 4 + (u.component & 3u)];
      } else {
        word = s != nullptr && byte + 4 <= s->constants.size() ? load32(s->constants, byte) : 0;
      }
    }
    store32(out, uint64_t{j} * 4, word);
    ++j;
  }
  if (!fau_register_value(va, count64, value)) [[unlikely]] return fail(GdFailure::StateRefused);
  return true;
}

bool MaliCsfGraphicsDevice::Encoder::spd(const ShaderProgramDesc& program, uint64_t* va) {
  ByteView view;
  if (!alloc(kShaderProgramBytes, 32, &view, va)) [[unlikely]] return false;
  const Status s = encode_shader_program(arch_, program, view);
  return s == Status::Ok || refused(s);
}

bool MaliCsfGraphicsDevice::Encoder::spd_pair(const ShaderProgramDesc& first, const ShaderProgramDesc* second, uint64_t* va) {
  ByteView view;
  if (!alloc(uint64_t{kShaderProgramBytes} * (second ? 2 : 1), 32, &view, va)) [[unlikely]] return false;
  Status s = encode_shader_program(arch_, first, view.first(kShaderProgramBytes));
  if (s == Status::Ok && second != nullptr) s = encode_shader_program(arch_, *second, view.subview(kShaderProgramBytes, kShaderProgramBytes));
  return s == Status::Ok || refused(s);
}

// The colour load of the pass (MaliValhallJm.md 11.8, pre-frame 0): the program that samples every target at its pixel, the targets as textures with a
// nearest unnormalized sampler, a Depth/stencil descriptor that tests and writes nothing, Blend descriptors that replace every channel, and the three
// Draw records (pre-frame 0, pre-frame 1 and post-frame: only the first is used).
bool MaliCsfGraphicsDevice::Encoder::frame_shaders(Pass& p, uint64_t* dcds) {
  *dcds = 0;
  const MaliCsfGdShaderModule* program = d_.preload_program(p.colour_count);
  if (program == nullptr) [[unlikely]] return fail(GdFailure::StateRefused);
  const uint32_t n = p.colour_count;
  ByteView samplers, textures, planes, view;
  uint64_t samplers_va = 0, textures_va = 0, planes_va = 0;
  if (!alloc(uint64_t{n} * kResourceDescriptorBytes, 32, &samplers, &samplers_va) || !alloc(uint64_t{n} * kResourceDescriptorBytes, 32, &textures, &textures_va) ||
      !alloc(uint64_t{n} * kResourceDescriptorBytes, 32, &planes, &planes_va)) [[unlikely]]
    return false;
  SamplerState sampler;
  sampler.normalized = false;
  for (uint32_t i = 0; i < n; ++i) {
    TextureDesc t;
    t.format = p.colour[i]->colour_format();
    t.width = p.width;
    t.height = p.height;
    t.va = p.colour[i]->va();
    t.row_stride = p.colour[i]->pitch();
    const uint64_t at = uint64_t{i} * kResourceDescriptorBytes;
    Status s = encode_sampler(arch_, sampler, samplers.subview(at, kResourceDescriptorBytes));
    if (s == Status::Ok)
      s = encode_texture(arch_, t, textures.subview(at, kResourceDescriptorBytes), planes.subview(at, kResourceDescriptorBytes), planes_va + at);
    if (s != Status::Ok) [[unlikely]] return refused(s);
  }
  const ResourceEntry entries[5] = {{}, {}, {}, {samplers_va, n}, {textures_va, n}};
  uint64_t srt = 0;
  Status s = encode_resource_table(arch_, ArrayView<const ResourceEntry>(entries, 5), arena_, &srt);
  if (s != Status::Ok) [[unlikely]] return refused(s);
  ShaderProgramDesc fs;
  fs.stage = ShaderStage::Fragment;
  fs.binary = program->code_va;
  fs.register_allocation = program->metadata.target[vt::kRegisterAllocation];
  fs.preload_mask = program->metadata.target[vt::kPreloadMask] & 0xFFFF;
  fs.helper_threads = false;   // (one lookup at the pixel's own texel: no derivatives)
  FrameShaderDraw draw;
  if (!spd(fs, &draw.fragment.spd_va) || !fau(*program, nullptr, &draw.fragment.fau)) [[unlikely]] return false;
  draw.fragment.srt = srt;
  draw.fragment.tsd_va = d_.static_->va + kStaticLocalStorage;
  // The Depth/stencil and Blend descriptors: nothing tested, every channel of every target replaced.
  ByteView zs;
  if (!alloc(kDepthStencilBytes, 32, &zs, &draw.zsd_va)) [[unlikely]] return false;
  s = encode_depth_stencil(arch_, DepthStencilState(), zs);
  BlendTarget targets[kGdColourTargets];
  for (uint32_t i = 0; i < n; ++i) targets[i].format = p.colour[i]->colour_format();
  uint64_t blend_va = 0;
  if (s == Status::Ok) s = encode_blend_array(arch_, ArrayView<const BlendTarget>(targets, n), arena_, &blend_va, &draw.blend);
  DrawFlags flags;
  flags.fragment.present = true;
  flags.render_target_mask = (1u << n) - 1;
  if (s == Status::Ok) s = encode_dcd_flags(arch_, flags, &draw.dcd);
  if (s != Status::Ok) [[unlikely]] return refused(s);
  if (!alloc(uint64_t{kFrameShaderDcds} * kDrawRecordBytes, 64, &view, dcds)) [[unlikely]] return false;
  s = encode_frame_shader_draw(arch_, draw, view.first(kDrawRecordBytes));
  return s == Status::Ok || refused(s);
}

bool MaliCsfGraphicsDevice::Encoder::framebuffer(Pass& p, bool continuing, uint64_t dcds, FramebufferEncoded* out) {
  ColorTarget colours[kGdColourTargets];
  for (uint32_t i = 0; i < p.colour_count; ++i) {
    ColorTarget& c = colours[i];
    c.format = p.colour[i]->colour_format();
    c.va = p.colour[i]->va();
    c.row_stride = p.colour[i]->pitch();
    c.clear = p.clear_colour && !continuing;
    c.clear_rgba8 = p.clear_rgba8;
    c.store = true;
  }
  FramebufferDesc fb;
  fb.width = p.width;
  fb.height = p.height;
  fb.colors = ArrayView<const ColorTarget>(colours, p.colour_count);
  if (p.depth != nullptr) {
    fb.depth.format = DepthFormat::D32Float;
    fb.depth.va = p.depth->va();
    fb.depth.row_stride = p.depth->pitch();
    fb.depth.clear = p.clear_depth && !continuing;   // (else Z Preload Enable loads it)
    fb.depth.clear_depth_bits = p.clear_depth_bits;
    fb.depth.store = true;
  }
  const Status sized = select_tile_size(d_.tile_budget_, 4 * p.colour_count, p.depth ? 4 : 0, 1, &fb.tile);
  if (sized != Status::Ok) [[unlikely]] return refused(sized);
  fb.tiler_context_va = p.tiler.context_va;
  fb.sample_positions_va = d_.static_->va + kStaticSamplePositions;
  const bool load = continuing || !p.clear_colour;
  if (load) {
    fb.frame_shader_dcds_va = dcds;
    fb.pre_frame_0 = FrameShaderMode::Intersect;
  }
  const Status s = encode_framebuffer(arch_, fb, arena_, out);
  return s == Status::Ok || refused(s);
}

bool MaliCsfGraphicsDevice::Encoder::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  if (passes_ >= kGdPassesPerSubmit) [[unlikely]] return fail(GdFailure::TooLarge);
  MaliCsfGdImage* first = owned(d_.images_, pass.color);
  if (first == nullptr || first->depth() || (first->usage() & g::kImageColorAttachment) == 0) [[unlikely]] return fail(GdFailure::BadPass);
  p.colour[0] = first;
  p.colour_count = 1;
  p.width = first->extent().width;
  p.height = first->extent().height;
  bool gap = false;
  for (uint32_t i = 0; i + 1 < kGdColourTargets; ++i) {
    if (pass.extra_colors[i] == nullptr) {
      gap = true;
      continue;
    }
    MaliCsfGdImage* image = owned(d_.images_, pass.extra_colors[i]);
    if (gap || image == nullptr || image->depth() || (image->usage() & g::kImageColorAttachment) == 0 || image->extent().width != p.width ||
        image->extent().height != p.height) [[unlikely]]
      return fail(GdFailure::BadPass);
    p.colour[p.colour_count++] = image;
  }
  for (uint32_t i = 0; i <= kGdColourTargets; ++i)
    if (pass.first_layer[i] != 0 || pass.layer_count[i] != 1 || pass.level[i] != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (pass.depth != nullptr) {
    p.depth = owned(d_.images_, pass.depth);
    if (p.depth == nullptr || !p.depth->depth() || p.depth->extent().width != p.width || p.depth->extent().height != p.height) [[unlikely]]
      return fail(GdFailure::BadPass);
  }
  p.clear_colour = pass.clear_color;
  p.clear_rgba8 = unorm8_of(bits_of(pass.clear_color_value.x)) | unorm8_of(bits_of(pass.clear_color_value.y)) << 8 |
                  unorm8_of(bits_of(pass.clear_color_value.z)) << 16 | unorm8_of(bits_of(pass.clear_color_value.w)) << 24;
  p.clear_depth = pass.clear_depth;
  p.clear_depth_bits = bits_of(pass.clear_depth_value);

  // The tiler state of this frame (10.10), then the framebuffers it may need: the normal one (and the first of an incremental render), the
  // continuing one (the middle and last), both with the colour load when they load.
  TileSize tile;
  Status s = select_tile_size(d_.tile_budget_, 4 * p.colour_count, p.depth ? 4 : 0, 1, &tile);
  if (s != Status::Ok) [[unlikely]] return refused(s);
  TilerFrame frame;
  frame.width = p.width;
  frame.height = p.height;
  frame.tile_pixels = tile.tile_pixels;
  frame.sample_pattern = static_cast<uint32_t>(sample_pattern_for(1));
  frame.max_levels = d_.tiler_levels_;
  frame.first_chunk_va = d_.heap_.first_chunk_va;
  frame.chunk_size = kGdChunkBytes;
  s = encode_tiler(arch_, frame, arena_, &p.tiler);
  if (s != Status::Ok) [[unlikely]] return refused(s);
  uint64_t dcds = 0;
  if (!frame_shaders(p, &dcds) || !framebuffer(p, false, dcds, &p.normal) || !framebuffer(p, true, dcds, &p.continuing)) [[unlikely]] return false;

  // The TILER_OOM handler of this pass (at the end of the stream buffer), installed before the first draw.
  const uint64_t handler_offset = kHandlersOffset + uint64_t{passes_} * kGdHandlerBytes;
  CsBuilder handler(stream_.encoding(), instruction_words(d_.stream_->host().subview(handler_offset, kGdHandlerBytes)), d_.context_->cs_reg_count());
  IncrementalRender render;
  render.oom_context_va = d_.static_->va + kStaticOomContext;
  render.tiler_context_va = p.tiler.context_va;
  render.first = p.normal;
  render.middle = p.continuing;
  render.address_reg = kHandlerReg;
  render.counter_reg = kCounterReg;
  render.range_reg = kRangeReg;
  render.scratch_reg = kScratchReg;
  render.endpoint_slot = kHandlerEndpoint;
  render.other_slot = kHandlerOther;
  render.finish_slot = kHandlerFinish;
  render.main_endpoint_slot = kEndpointSlot;
  render.main_other_slot = kOtherSlot;
  s = encode_oom_handler(arch_, render, handler);
  if (s == Status::Ok && !handler.finish()) [[unlikely]] s = Status::Unsupported;
  if (s != Status::Ok) [[unlikely]] return handler.error() == CsError::Full ? fail(GdFailure::TooLarge) : refused(s);
  s = encode_install_oom_handler(stream_, d_.stream_->va + handler_offset, handler.bytes(), kAddressReg, kLengthReg);
  if (s == Status::Ok) s = encode_tiling_start(arch_, stream_, kOtherSlot);
  if (s != Status::Ok) [[unlikely]] return refused(s);
  ++passes_;
  return true;
}

bool MaliCsfGraphicsDevice::Encoder::draw(Pass& p, const DrawState& s, const g::RecordedCommand& c, bool indexed) {
  const MaliCsfGdPipeline* pl = s.pipeline;
  if (pl == nullptr || (pl->fs && pl->colour_targets > p.colour_count)) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // (nothing to draw)
  PrimitiveInfo primitive;
  switch (s.topology) {
    case g::PrimitiveTopology::TriangleList: primitive.topology = Topology::Triangles; break;
    case g::PrimitiveTopology::LineList: primitive.topology = Topology::Lines; break;
    case g::PrimitiveTopology::PointList: primitive.topology = Topology::Points; break;
    default: return fail(GdFailure::Unsupported);
  }
  const bool points = primitive.topology == Topology::Points;
  IdvsDraw draw;
  draw.count = c.count;
  draw.instance_count = c.instance_count;
  draw.first_instance = c.first_instance;
  draw.tiler_context_va = p.tiler.context_va;
  if (indexed) {
    if (s.index == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t size = s.index_type == g::IndexType::Uint16 ? 2 : 4;
    if (s.index_offset > s.index->size() || s.index_offset % size != 0 || uint64_t{c.first} + c.count > (s.index->size() - s.index_offset) / size) [[unlikely]]
      return fail(GdFailure::BadDraw);
    primitive.index_bytes = static_cast<uint32_t>(size);
    // (INDEX_OFFSET counts indices from the buffer's start: the binding's offset is folded into the address)
    draw.index_buffer_va = s.index->va() + s.index_offset;
    const uint64_t bytes = s.index->size() - s.index_offset;
    draw.index_buffer_bytes = static_cast<uint32_t>(bytes > 0xFFFF'FFFFu ? 0xFFFF'FFFFu : bytes);
    draw.first_index = c.first;
    draw.vertex_offset = c.vertex_offset;
  } else {
    draw.vertex_offset = static_cast<int32_t>(c.first);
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
  Status st = encode_scissor(arch_, static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y1), &draw.scissor);
  if (st != Status::Ok) [[unlikely]] return refused(st);
  // The viewport's pixels inside the target (v12+ Viewport registers) and its depth range (the depth clamps).
  {
    const g::Viewport& v = s.viewport;
    int64_t vx0 = to_int(bits_of(v.x), false), vy0 = to_int(bits_of(v.y), false);
    int64_t vx1 = int64_t{to_int(f_add(bits_of(v.x), bits_of(v.width)), true)} - 1, vy1 = int64_t{to_int(f_add(bits_of(v.y), bits_of(v.height)), true)} - 1;
    vx0 = vx0 < 0 ? 0 : vx0;
    vy0 = vy0 < 0 ? 0 : vy0;
    vx1 = vx1 > int64_t{p.width} - 1 ? int64_t{p.width} - 1 : vx1;
    vy1 = vy1 > int64_t{p.height} - 1 ? int64_t{p.height} - 1 : vy1;
    if (vx0 > vx1 || vy0 > vy1) return true;   // (the viewport lies outside the target)
    draw.viewport_min_x = static_cast<uint32_t>(vx0);
    draw.viewport_min_y = static_cast<uint32_t>(vy0);
    draw.viewport_max_x = static_cast<uint32_t>(vx1);
    draw.viewport_max_y = static_cast<uint32_t>(vy1);
    draw.min_depth_bits = bits_of(v.min_depth);
    draw.max_depth_bits = bits_of(v.max_depth);
  }

  // --- The vertex stage: attributes (table 1), vertex buffers (table 2), the IDVS programs, the FAU array, the local storage.
  ByteView view;
  uint64_t attributes_va = 0, buffers_va = 0;
  if (pl->attribute_count != 0) {
    if (!alloc(uint64_t{pl->attribute_count} * kResourceDescriptorBytes, 32, &view, &attributes_va)) [[unlikely]] return false;
    for (uint32_t i = 0; i < pl->attribute_count; ++i) {
      const GdInput& in = pl->inputs[i];
      const ByteView record = view.subview(uint64_t{i} * kResourceDescriptorBytes, kResourceDescriptorBytes);
      if (!in.used) {
        st = encode_null_descriptor(arch_, record);
      } else {
        AttributeDesc a;
        a.format = in.format;
        a.buffer_index = in.slot;
        a.offset = in.offset;
        a.stride = in.stride;
        a.per_instance = in.per_instance;
        a.divisor = in.divisor;
        st = encode_attribute(arch_, a, record);
      }
      if (st != Status::Ok) [[unlikely]] return refused(st);
    }
    if (!alloc(uint64_t{kGdVertexBuffers} * kResourceDescriptorBytes, 32, &view, &buffers_va)) [[unlikely]] return false;
    for (uint32_t slot = 0; slot < kGdVertexBuffers; ++slot) {
      const ByteView record = view.subview(uint64_t{slot} * kResourceDescriptorBytes, kResourceDescriptorBytes);
      if ((pl->slots_used >> slot & 1) == 0) {
        st = encode_null_descriptor(arch_, record);
      } else {
        const MaliCsfGdBuffer* buffer = s.vertex[slot];
        if (buffer == nullptr || s.vertex_offset[slot] >= buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
        st = encode_buffer(arch_, buffer->va() + s.vertex_offset[slot], buffer->size() - s.vertex_offset[slot], record);
      }
      if (st != Status::Ok) [[unlikely]] return refused(st);
    }
  }
  const ResourceEntry vertex_entries[3] = {{}, {attributes_va, pl->attribute_count}, {buffers_va, pl->attribute_count != 0 ? kGdVertexBuffers : 0}};
  st = encode_resource_table(arch_, ArrayView<const ResourceEntry>(vertex_entries, 3), arena_, &draw.vertex.srt);
  if (st != Status::Ok) [[unlikely]] return refused(st);
  const gpu::ShaderMetadata& vm = pl->vs->metadata;
  ShaderProgramDesc position;
  position.stage = ShaderStage::Vertex;
  position.warp_limit = WarpLimit::Half;
  // The position program with the point-size store for points that size themselves, else the one without it (MaliValhallJm.md 11.2).
  const bool sized_points = points && pl->point_size;
  const uint32_t no_size_offset = vm.target[vt::kNoPointSizeProgramOffset];
  if (sized_points || no_size_offset == 0) {
    position.binary = pl->vs->code_va;
    position.register_allocation = vm.target[vt::kRegisterAllocation];
    position.preload_mask = vm.target[vt::kPreloadMask] & 0xFFFF;
  } else {
    position.binary = pl->vs->code_va + no_size_offset;
    position.register_allocation = vm.target[vt::kNoPointSizeRegisterAllocation];
    position.preload_mask = vm.target[vt::kNoPointSizePreloadMask] & 0xFFFF;
  }
  const bool varying = vm.target[vt::kVaryingProgramOffset] != 0;
  ShaderProgramDesc varying_program;
  varying_program.stage = ShaderStage::Vertex;
  varying_program.warp_limit = WarpLimit::Full;
  varying_program.binary = pl->vs->code_va + vm.target[vt::kVaryingProgramOffset];
  varying_program.register_allocation = vm.target[vt::kVaryingRegisterAllocation];
  varying_program.preload_mask = vm.target[vt::kVaryingPreloadMask] & 0xFFFF;
  if (!spd_pair(position, varying ? &varying_program : nullptr, &draw.vertex.spd_va)) [[unlikely]] return false;
  draw.varying_spd_va = varying ? draw.vertex.spd_va + kShaderProgramBytes : 0;
  draw.varying_bytes = varying ? vm.target[vt::kVaryingBytes] : 0;
  draw.vertex.tsd_va = d_.static_->va + kStaticLocalStorage;
  if (!fau(*pl->vs, &s, &draw.vertex.fau)) [[unlikely]] return false;
  primitive.secondary_shader = varying;
  primitive.point_size = sized_points;
  primitive.depth_clip = pl->depth_clip;
  st = encode_primitive_flags(arch_, primitive, &draw.primitive_flags);
  if (st != Status::Ok) [[unlikely]] return refused(st);
  draw.primitive_size_bits = points && !sized_points && pl->fixed_point_size != 0 ? pl->fixed_point_size : kFloatOne;

  // --- Depth/stencil (nothing to test or write without a depth target), Blend, the DCD flags.
  DepthStencilState depth;
  if (p.depth != nullptr) {
    depth.depth_test = pl->depth_test;
    depth.depth_write = pl->depth_write;
    depth.depth_func = pl->depth_test ? CompareFunc::LessEqual : CompareFunc::Always;
    depth.shader_writes_depth = pl->fs && pl->fs->metadata.writes_depth;
  }
  ByteView zs;
  if (!alloc(kDepthStencilBytes, 32, &zs, &draw.zsd_va)) [[unlikely]] return false;
  st = encode_depth_stencil(arch_, depth, zs);
  if (st != Status::Ok) [[unlikely]] return refused(st);
  BlendTarget targets[kGdColourTargets];
  for (uint32_t i = 0; i < p.colour_count; ++i) {
    BlendTarget& t = targets[i];
    t.format = p.colour[i]->colour_format();
    t.write_mask = pl->fs && i < pl->colour_targets ? 0xF : 0;
    if (pl->alpha_blend) {
      t.enabled = true;
      t.color = {BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOp::Add};
      t.alpha = t.color;
    }
  }
  uint64_t blend_va = 0;
  st = encode_blend_array(arch_, ArrayView<const BlendTarget>(targets, p.colour_count), arena_, &blend_va, &draw.blend);
  if (st != Status::Ok) [[unlikely]] return st == Status::Unsupported ? fail(GdFailure::StateRefused) : refused(st);
  DrawFlags flags;
  flags.front_ccw = pl->front_ccw;
  flags.cull_front = pl->cull_front;
  flags.cull_back = pl->cull_back;
  flags.depth_stencil_written = depth.depth_write;
  flags.depth_stencil_trivial = depth_stencil_trivial(depth);

  // --- The fragment stage: samplers (table 3) and textures (table 4), its program, the FAU array.
  if (pl->fs != nullptr) {
    const gpu::ShaderMetadata& fm = pl->fs->metadata;
    flags.fragment.present = true;
    flags.fragment.writes_depth = fm.writes_depth;
    flags.fragment.discards = fm.discards;
    flags.render_target_mask = (1u << pl->colour_targets) - 1;
    const uint32_t units = pl->samplers_used == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(pl->samplers_used));
    uint64_t samplers_va = d_.static_->va + kStaticSampler, textures_va = 0;
    if (units != 0) {
      ByteView samplers, textures, planes;
      uint64_t planes_va = 0;
      if (!alloc(uint64_t{units} * kResourceDescriptorBytes, 32, &samplers, &samplers_va) ||
          !alloc(uint64_t{units} * kResourceDescriptorBytes, 32, &textures, &textures_va) || !alloc(uint64_t{units} * kResourceDescriptorBytes, 32, &planes, &planes_va))
          [[unlikely]]
        return false;
      for (uint32_t u = 0; u < units; ++u) {
        const uint64_t at = uint64_t{u} * kResourceDescriptorBytes;
        const ByteView sampler_out = samplers.subview(at, kResourceDescriptorBytes);
        const ByteView texture_out = textures.subview(at, kResourceDescriptorBytes);
        if ((pl->samplers_used >> u & 1) == 0) {
          st = encode_null_descriptor(arch_, texture_out);
          if (st == Status::Ok) st = encode_sampler(arch_, SamplerState(), sampler_out);
          if (st != Status::Ok) [[unlikely]] return refused(st);
          continue;
        }
        MaliCsfGdImage* image = s.texture[u];
        const g::SamplerDesc& sd = s.sampler[u];
        if (image == nullptr || image->depth() || (image->usage() & g::kImageSampled) == 0) [[unlikely]] return fail(GdFailure::TextureRefused);
        for (uint32_t t = 0; t < p.colour_count; ++t)
          if (p.colour[t] == image) [[unlikely]] return fail(GdFailure::TextureRefused);   // (a target read in its own pass)
        if (sd.compare != g::CompareOp::Never || sd.unnormalized || sd.max_anisotropy > 1 || sd.custom_border || (sd.separate_mag && sd.mag_filter != sd.filter) ||
            sd.reduction != g::SamplerReduction::Weighted || sd.mip_filter != g::MipFilter::None) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        SamplerState ss;
        ss.linear_min = ss.linear_mag = sd.filter == g::Filter::Linear;
        ss.wrap_s = wrap_of(sd.address_u);
        ss.wrap_t = wrap_of(sd.address_v);
        ss.wrap_r = WrapMode::ClampToEdge;
        const g::Vec4 border = g::border_color_value(sd.border);
        ss.border[0] = bits_of(border.x);
        ss.border[1] = bits_of(border.y);
        ss.border[2] = bits_of(border.z);
        ss.border[3] = bits_of(border.w);
        TextureDesc td;
        td.format = image->colour_format();
        td.width = image->extent().width;
        td.height = image->extent().height;
        td.va = image->va();
        td.row_stride = image->pitch();
        st = encode_sampler(arch_, ss, sampler_out);
        if (st == Status::Ok) st = encode_texture(arch_, td, texture_out, planes.subview(at, kResourceDescriptorBytes), planes_va + at);
        if (st != Status::Ok) [[unlikely]] return fail(GdFailure::TextureRefused);
      }
    }
    // (at least one sampler is always present, MaliValhallJm.md 11.3)
    const ResourceEntry fragment_entries[5] = {{}, {}, {}, {samplers_va, units == 0 ? 1u : units}, {textures_va, units}};
    st = encode_resource_table(arch_, ArrayView<const ResourceEntry>(fragment_entries, 5), arena_, &draw.fragment.srt);
    if (st != Status::Ok) [[unlikely]] return refused(st);
    ShaderProgramDesc program;
    program.stage = ShaderStage::Fragment;
    program.binary = pl->fs->code_va;
    program.register_allocation = fm.target[vt::kRegisterAllocation];
    program.preload_mask = fm.target[vt::kPreloadMask] & 0xFFFF;
    program.helper_threads = (fm.target[vt::kFlags] & vt::kFlagTextures) != 0;   // (derivatives of the texture coordinates)
    if (!spd(program, &draw.fragment.spd_va) || !fau(*pl->fs, &s, &draw.fragment.fau)) [[unlikely]] return false;
    draw.fragment.tsd_va = d_.static_->va + kStaticLocalStorage;
  } else {
    flags.render_target_mask = 0;
  }
  st = encode_dcd_flags(arch_, flags, &draw.dcd);
  if (st == Status::Ok) st = encode_idvs(arch_, draw, stream_);
  if (st != Status::Ok) [[unlikely]] return refused(st);
  ++p.draws;
  return true;
}

bool MaliCsfGraphicsDevice::Encoder::end_pass(Pass& p) {
  Status s = encode_tiling_finish(arch_, stream_, kEndpointSlot, kOtherSlot);
  FragmentJob job;
  job.tiler_context_va = p.tiler.context_va;
  job.range_reg = kRangeReg;
  job.scratch_reg = kScratchReg;
  job.endpoint_slot = kEndpointSlot;
  job.other_slot = kOtherSlot;
  job.finish_wait_mask = 1u << kEndpointSlot | 1u << kOtherSlot;
  job.finish_signal = kFinishSlot;
  if (s == Status::Ok) {
    s = encode_final_fragment(arch_, p.normal, p.continuing, d_.static_->va + kStaticOomContext, job, kCounterReg, kAddressReg, stream_);
  }
  if (s != Status::Ok) [[unlikely]] return refused(s);
  // The pass's writes reach memory (L2 clean), and the next pass's texture and load/store reads see them (LSC clean + invalidate, other caches
  // invalidated), once everything of the pass is done.
  stream_.move32(zero_reg_, 0);
  stream_.flush_caches(kCsFlushClean, kCsFlushCleanInvalidate, kCsFlushInvalidateOther, kMainEntries, kFlushSlot, zero_reg_);
  stream_.wait(1u << kFlushSlot);
  if (!stream_.ok()) [[unlikely]] return refused(Status::Unsupported);
  for (uint32_t i = 0; i < p.colour_count; ++i) p.colour[i]->clean();
  if (p.depth != nullptr) p.depth->clean();
  return true;
}

bool MaliCsfGraphicsDevice::Encoder::end_job(uint32_t* bytes) {
  stream_.request_resources(0);
  if (!stream_.finish()) [[unlikely]] return refused(Status::Unsupported);
  *bytes = stream_.bytes();
  return true;
}

// --- submission ---------------------------------------------------------------------------------------------------------------------------------

bool MaliCsfGraphicsDevice::wait_pending() {
  if (pending_ == 0) return true;
  const Status s = context_->wait(pending_, kGdWaitUs);
  pending_ = 0;
  pending_commands_ = nullptr;
  if (modules_.count() == 0 && pipelines_.count() == 0) code_used_ = 0;
  if (s != Status::Ok) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool MaliCsfGraphicsDevice::submit_start(g::ICommandBuffer* commands) {
  begin_call();
  MaliCsfGdCommands* recording = owned(recorders_, commands);
  if (!ready_ || recording == nullptr || !recording->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  if (pending_ != 0) [[unlikely]] return fail(GdFailure::Busy);
  Encoder e(*this, context_->encoding(), context_->cs_reg_count());
  if (!e.begin_job()) [[unlikely]] return false;
  DrawState s;
  Pass pass;
  bool in_pass = false;
  uint32_t draws = 0;
  for (const g::RecordedCommand c : recording->commands()) {
    switch (c.type) {
      case g::RecordedCommand::Type::BeginRenderPass:
        if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        pass = Pass();
        if (!e.begin_pass(pass, c.pass)) [[unlikely]] return false;
        in_pass = true;
        if (!s.has_viewport) {
          // (the whole target: the interface's default; the size converted by emulation::softfloat)
          s.viewport = g::Viewport();
          s.viewport.width = float_of(pass.width);
          s.viewport.height = float_of(pass.height);
          s.viewport.min_depth = __builtin_bit_cast(float, kFloatZero);
          s.viewport.max_depth = __builtin_bit_cast(float, kFloatOne);
        }
        break;
      case g::RecordedCommand::Type::EndRenderPass:
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!e.end_pass(pass)) [[unlikely]] return false;
        draws += pass.draws;
        in_pass = false;
        s.has_viewport = s.has_scissor = false;
        break;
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
        if (c.unit >= kGdTextureUnits || (c.has_view && (c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0))) [[unlikely]]
          return fail(GdFailure::TextureRefused);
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
        if (!in_pass) [[unlikely]] return fail(GdFailure::BadDraw);
        if (!e.draw(pass, s, c, c.type == g::RecordedCommand::Type::DrawIndexed)) [[unlikely]] return false;
        break;
      default: return fail(GdFailure::Unsupported);
    }
  }
  if (in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // (a pass that was never ended)
  uint32_t bytes = 0;
  if (!e.end_job(&bytes)) [[unlikely]] return false;
  if (e.passes() == 0) {
    // Nothing to run (no pass): done at once.
    last_passes_ = 0;
    last_draws_ = 0;
    stream_bytes_ = 0;
    return true;
  }
  arena_->clean();
  stream_->clean();
  uint64_t fence = 0;
  const Status submitted = context_->submit(stream_->va, bytes, &fence);
  if (submitted != Status::Ok) [[unlikely]] return fail(submitted == Status::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::SubmitRefused);
  stream_bytes_ = bytes;
  pending_ = fence;
  pending_commands_ = recording;
  ++jobs_;
  passes_ += e.passes();
  last_passes_ = e.passes();
  last_draws_ = draws;
  return true;
}

bool MaliCsfGraphicsDevice::submit_finish(g::ICommandBuffer* commands) {
  if (pending_ == 0) return failure_ == GdFailure::None;   // (nothing was submitted: a recording without passes)
  if (owned(recorders_, commands) != pending_commands_) [[unlikely]] {
    begin_call();
    return fail(GdFailure::NotRecorded);
  }
  return wait_pending();
}

bool MaliCsfGraphicsDevice::submit(g::ICommandBuffer* commands) {
  if (!submit_start(commands)) [[unlikely]] return false;
  return submit_finish(commands);
}

}  // namespace hardware::mali_csf

#endif  // defined(MALI_CSF_GRAPHICS_DEVICE)
