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

// The A5xx 3D device; see AdrenoA5xxGraphicsDevice.hpp and docs/Hardware/Qualcomm/AdrenoA5xx.md 11.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGraphicsDevice.hpp"

#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPipelineState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::QueryKind;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

namespace sf = emulation::softfloat;
namespace e = enums;

constexpr uint32_t kColorFormat = e::a5xx_color_fmt::kRb5R8g8b8a8Unorm;   // B8G8R8A8 and R8G8B8A8: RB5_R8G8B8A8_UNORM (0x30), the swap tells them apart
constexpr uint32_t kTextureFormat = 0x30;                                  // TFMT5_8_8_8_8_UNORM (the Formats companion)
constexpr uint32_t kHiddenCoordinate = kMaxRegisterCoordinate;            // a scissor there covers no pixel of an image of at most kGdMaxDimension
static_assert(kHiddenCoordinate >= kGdMaxDimension, "the hiding scissor must lie outside every target");

// A float's bit pattern (reading a float needs no floating-point arithmetic).
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

uint32_t f_of_uint(uint32_t n) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, n, env));
}
// The value clamped to [0, 1]; NaN and -0 give +0.
uint32_t clamp_unit(uint32_t f) {
  if (sf::is_nan(sf::Format::F32, f) || (f & 0x80000000u) != 0) return kF32Zero;
  return f > kF32One ? kF32One : f;   // (positive floats order as their bit patterns)
}

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
uint64_t read_le64(ConstByteView bytes, uint64_t at) { return uint64_t{read_le32(bytes, at)} | uint64_t{read_le32(bytes, at + 4)} << 32; }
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
constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

// graphics::BlendFactor (by its numbering) as adreno_rb_blend_factor.
constexpr uint8_t kBlendFactors[graphics::kBlendFactorCount] = {
    e::adreno_rb_blend_factor::kFactorZero,
    e::adreno_rb_blend_factor::kFactorOne,
    e::adreno_rb_blend_factor::kFactorSrcColor,
    e::adreno_rb_blend_factor::kFactorOneMinusSrcColor,
    e::adreno_rb_blend_factor::kFactorSrcAlpha,
    e::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha,
    e::adreno_rb_blend_factor::kFactorDstColor,
    e::adreno_rb_blend_factor::kFactorOneMinusDstColor,
    e::adreno_rb_blend_factor::kFactorDstAlpha,
    e::adreno_rb_blend_factor::kFactorOneMinusDstAlpha,
    e::adreno_rb_blend_factor::kFactorSrcAlphaSaturate,
    e::adreno_rb_blend_factor::kFactorConstantColor,
    e::adreno_rb_blend_factor::kFactorOneMinusConstantColor,
    e::adreno_rb_blend_factor::kFactorConstantAlpha,
    e::adreno_rb_blend_factor::kFactorOneMinusConstantAlpha,
    e::adreno_rb_blend_factor::kFactorSrc1Color,
    e::adreno_rb_blend_factor::kFactorOneMinusSrc1Color,
    e::adreno_rb_blend_factor::kFactorSrc1Alpha,
    e::adreno_rb_blend_factor::kFactorOneMinusSrc1Alpha,
};
// graphics::LogicOp (Direct3D's numbering) as a3xx_rop_code.
constexpr uint8_t kRops[graphics::kLogicOpCount] = {
    e::a3xx_rop_code::kRopClear,   e::a3xx_rop_code::kRopSet,      e::a3xx_rop_code::kRopCopy,      e::a3xx_rop_code::kRopCopyInverted,
    e::a3xx_rop_code::kRopNoop,    e::a3xx_rop_code::kRopInvert,   e::a3xx_rop_code::kRopAnd,       e::a3xx_rop_code::kRopNand,
    e::a3xx_rop_code::kRopOr,      e::a3xx_rop_code::kRopNor,      e::a3xx_rop_code::kRopXor,       e::a3xx_rop_code::kRopEquiv,
    e::a3xx_rop_code::kRopAndReverse, e::a3xx_rop_code::kRopAndInverted, e::a3xx_rop_code::kRopOrReverse, e::a3xx_rop_code::kRopOrInverted,
};
// graphics::CompareOp, StencilOp and BlendOp are numbered as adreno_compare_func, adreno_stencil_op and a3xx_rb_blend_opcode.
static_assert(static_cast<uint32_t>(graphics::CompareOp::Always) == e::adreno_compare_func::kFuncAlways);
static_assert(static_cast<uint32_t>(graphics::CompareOp::LessEqual) == e::adreno_compare_func::kFuncLequal);
static_assert(static_cast<uint32_t>(graphics::StencilOp::DecrementWrap) == e::adreno_stencil_op::kStencilDecrWrap);
static_assert(static_cast<uint32_t>(graphics::BlendOp::ReverseSubtract) == e::a3xx_rb_blend_opcode::kBlendDstMinusSrc);
static_assert(static_cast<uint32_t>(graphics::BlendOp::Max) == e::a3xx_rb_blend_opcode::kBlendMaxDstSrc);

uint8_t compare_of(graphics::CompareOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7); }
uint8_t stencil_op_of(graphics::StencilOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7); }

// A pipeline's blend state for one target: custom as given, else source over destination (`over`) or none.
BlendTarget blend_target(const graphics::BlendState& b, bool over) {
  BlendTarget t;
  if (!b.custom) {
    t.blend = over;
    t.rgb_src = e::adreno_rb_blend_factor::kFactorSrcAlpha;
    t.rgb_dst = t.alpha_dst = e::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha;
    t.alpha_src = e::adreno_rb_blend_factor::kFactorOne;
    if (!over) t.rgb_src = t.alpha_src = 1, t.rgb_dst = t.alpha_dst = 0;
    return t;
  }
  t.blend = b.enable;
  t.rgb_src = kBlendFactors[static_cast<uint32_t>(b.src_color) % graphics::kBlendFactorCount];
  t.rgb_dst = kBlendFactors[static_cast<uint32_t>(b.dst_color) % graphics::kBlendFactorCount];
  t.alpha_src = kBlendFactors[static_cast<uint32_t>(b.src_alpha) % graphics::kBlendFactorCount];
  t.alpha_dst = kBlendFactors[static_cast<uint32_t>(b.dst_alpha) % graphics::kBlendFactorCount];
  t.rgb_op = static_cast<uint8_t>(static_cast<uint32_t>(b.color_op) % 5);
  t.alpha_op = static_cast<uint8_t>(static_cast<uint32_t>(b.alpha_op) % 5);
  t.write_mask = b.write_mask & 0xF;
  return t;
}

// The name of a vertex format in the Formats companion's table (vertex_format()), written into `buffer`. Empty for the one the fetcher has no code
// for (Bgrx8Unorm: B8G8R8X8_UNORM has no vertex form, so its fourth component could not be made 1).
StringView vertex_format_name(graphics::VertexFormat format, char (&buffer)[32]) {
  using graphics::VertexFormat;
  switch (format) {
    case VertexFormat::Bgra8Unorm: return StringView("B8G8R8A8_UNORM");
    case VertexFormat::Rgb10A2Unorm: return StringView("R10G10B10A2_UNORM");
    case VertexFormat::Rgb10A2Uint: return StringView("R10G10B10A2_UINT");
    case VertexFormat::Rg11B10Float: return StringView("R11G11B10_FLOAT");
    case VertexFormat::Bgrx8Unorm: return StringView();
    default: break;
  }
  // graphics::VertexType: the channel width and the type suffix.
  static constexpr const char* kWidth[12] = {"32", "8", "8", "8", "8", "16", "16", "16", "16", "16", "32", "32"};
  static constexpr const char* kSuffix[12] = {"_FLOAT", "_UNORM", "_SNORM", "_UINT", "_SINT", "_UNORM", "_SNORM", "_UINT", "_SINT", "_FLOAT", "_UINT", "_SINT"};
  static constexpr char kChannel[4] = {'R', 'G', 'B', 'A'};
  const uint32_t type = static_cast<uint32_t>(graphics::vertex_format_type(format));
  const uint32_t components = graphics::vertex_format_components(format);
  if (type >= 12 || components == 0 || components > 4) [[unlikely]] return StringView();
  uint32_t n = 0;
  auto put = [&](const char* text) {
    for (const char* p = text; *p != 0 && n + 1 < sizeof(buffer); ++p) buffer[n++] = *p;
  };
  for (uint32_t c = 0; c < components; ++c) {
    const char channel[2] = {kChannel[c], 0};
    put(channel);
    put(kWidth[type]);
  }
  put(kSuffix[type]);
  buffer[n] = 0;
  return StringView(buffer, n);
}

Wrap wrap_of(graphics::AddressMode mode) {
  switch (mode) {
    case graphics::AddressMode::Repeat: return Wrap::Repeat;
    case graphics::AddressMode::ClampToEdge: return Wrap::ClampToEdge;
    case graphics::AddressMode::MirrorRepeat: return Wrap::MirrorRepeat;
    case graphics::AddressMode::ClampToBorder: return Wrap::ClampToBorder;
    case graphics::AddressMode::MirrorOnce: return Wrap::MirrorClampToEdge;
  }
  return Wrap::Repeat;
}

// pc_di_primtype of a list topology and its vertices per primitive; 0 for what the device does not draw.
uint32_t primitive_of(PrimitiveTopology t, uint32_t* vertices) {
  switch (t) {
    case PrimitiveTopology::TriangleList: *vertices = 3; return penum::pc_di_primtype::kDiPtTrilist;
    case PrimitiveTopology::LineList: *vertices = 2; return penum::pc_di_primtype::kDiPtLinelist;
    case PrimitiveTopology::PointList: *vertices = 1; return penum::pc_di_primtype::kDiPtPointlist;
    default: *vertices = 0; return 0;
  }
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

uint32_t clamp_limit(uint32_t value, uint32_t largest) { return value == 0 || value > largest ? largest : value; }

// The built-in clear program: the position as the vertex buffer holds it, the colour in c0 written to every target.
constexpr const char* kClearVs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
constexpr const char* kClearFs =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\n0: MOV OUT[0], CONST[0]\n1: END\n";

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "job failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------------------

class AdrenoA5xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA5xxGdBuffer(AdrenoA5xxGraphicsDevice& device, uint64_t size, uint32_t usage) : device_(device), size_(size), usage_(usage) {}
  ~AdrenoA5xxGdBuffer() { device_.release(memory_); }
  [[nodiscard]] bool init() { return device_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool) override {
    ByteView range;
    if (memory_.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else memory_.clean();
  }
  bool read_back() override {
    memory_.invalidate();
    return true;
  }
  uint64_t address() const { return memory_.gpu_address(); }
  uint32_t usage() const { return usage_; }

 private:
  AdrenoA5xxGraphicsDevice& device_;
  uint64_t size_;
  uint32_t usage_;
  AdrenoA5xxGpuBuffer memory_;
};

class AdrenoA5xxGdImage final : public graphics::IImage {
 public:
  AdrenoA5xxGdImage(AdrenoA5xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA5xxGdImage() {
    device_.release(memory_);
    device_.release(stencil_memory_);
  }

  // Lays the image out (linear) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxSurfaceLevels) [[unlikely]]
      return false;
    SurfaceDesc surface;
    surface.width = w;
    surface.height = h;
    surface.levels = desc_.mip_levels;
    surface.cpp = 4;
    if (desc_.format == Format::D32Float) {
      // Depth (and stencil) as Z32F with the separate S8 surface: drawn into, never sampled, presented or read by the CPU.
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      stencil_ = desc_.stencil;
    } else {
      if (desc_.format != Format::B8G8R8A8Unorm && desc_.format != Format::R8G8B8A8Unorm) [[unlikely]] return false;
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil || usage == 0) [[unlikely]] return false;
      swap_ = desc_.format == Format::B8G8R8A8Unorm ? e::a3xx_color_swap::kWxyz : e::a3xx_color_swap::kWzyx;
    }
    if (compute_layout(surface, &layout_) != LayoutError::None || !device_.allocate(layout_.total_bytes, &memory_)) [[unlikely]] return false;
    if (stencil_) {
      SurfaceDesc plane = surface;
      plane.cpp = 1;
      if (compute_layout(plane, &stencil_layout_) != LayoutError::None || !device_.allocate(stencil_layout_.total_bytes, &stencil_memory_)) [[unlikely]]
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
    const LevelLayout& l = layout_.level[level];
    const uint32_t width = level_extent(desc_.extent.width, level), height = level_extent(desc_.extent.height, level);
    if (pixels.size() != uint64_t{width} * height) [[unlikely]] return false;
    const bool swap = desc_.format == Format::R8G8B8A8Unorm;
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < height; ++y) {
      const uint64_t row = l.offset + uint64_t{y} * l.pitch;
      for (uint32_t x = 0; x < width; ++x) {
        const uint32_t v = pixels[uint64_t{y} * width + x];
        write_le32(bytes, row + uint64_t{x} * 4, swap ? swap_red_blue(v) : v);
      }
    }
    memory_.clean();
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const LevelLayout& l = layout_.level[level];
    const uint32_t width = level_extent(desc_.extent.width, level), height = level_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{width} * height) [[unlikely]] return false;
    memory_.invalidate();
    const bool swap = desc_.format == Format::R8G8B8A8Unorm;
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < height; ++y) {
      const uint64_t row = l.offset + uint64_t{y} * l.pitch;
      for (uint32_t x = 0; x < width; ++x) {
        const uint32_t v = read_le32(bytes, row + uint64_t{x} * 4);
        out[uint64_t{y} * width + x] = swap ? swap_red_blue(v) : v;
      }
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  uint8_t swap() const { return swap_; }
  uint64_t address() const { return memory_.gpu_address(); }
  uint64_t stencil_address() const { return stencil_memory_.gpu_address(); }
  const SurfaceLayout& layout() const { return layout_; }
  const SurfaceLayout& stencil_layout() const { return stencil_layout_; }

  ColorTarget color_target(bool load) const {
    ColorTarget t;
    t.address = memory_.gpu_address();
    t.pitch = layout_.level[0].pitch;
    t.array_pitch = static_cast<uint32_t>(round_up(layout_.level[0].bytes, 64));
    t.color_format = static_cast<uint8_t>(kColorFormat);
    t.swap = swap_;
    t.cpp = 4;
    t.load = load;
    t.store = true;
    return t;
  }
  void depth_target(bool load_depth, bool load_stencil, DepthTarget* t) const {
    t->present = true;
    t->format = DepthFormat::Z32F;
    t->address = memory_.gpu_address();
    t->pitch = layout_.level[0].pitch;
    t->array_pitch = static_cast<uint32_t>(round_up(layout_.level[0].bytes, 64));
    t->load = load_depth;
    t->store = true;
    t->separate_stencil = stencil_;
    if (stencil_) {
      t->stencil_address = stencil_memory_.gpu_address();
      t->stencil_pitch = stencil_layout_.level[0].pitch;
      t->stencil_array_pitch = static_cast<uint32_t>(round_up(stencil_layout_.level[0].bytes, 64));
      t->stencil_load = load_stencil;
      t->stencil_store = true;
    }
  }

 private:
  static uint32_t level_extent(uint32_t size, uint32_t level) {
    const uint32_t v = level >= 32 ? 0 : size >> level;
    return v ? v : 1;
  }

  AdrenoA5xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, stencil_ = false;
  uint8_t swap_ = 0;
  SurfaceLayout layout_;
  SurfaceLayout stencil_layout_;
  AdrenoA5xxGpuBuffer memory_;
  AdrenoA5xxGpuBuffer stencil_memory_;
};

class AdrenoA5xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA5xxGdShaderModule(AdrenoA5xxGraphicsDevice& device, allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : device_(device), stage_(stage), binary_(allocator) {}
  ~AdrenoA5xxGdShaderModule() { device_.release(code_); }
  graphics::ShaderStage stage() const override { return stage_; }

  // Compiles the TGSI text for the stage and puts the code in GPU memory (the program state preloads it from there).
  [[nodiscard]] bool compile(allocators::IAllocator& allocator, const adreno_ir3::ChipInfo& chip, const char* tgsi) {
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = StringView(tgsi);
    gpu::ShaderOptions options;
    options.color_targets = kGdColorTargets;   // (COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS reaches every target the pipeline has)
    if (compile_shader(allocator, chip, source, options, binary_) != ProgramError::None) [[unlikely]] return false;
    const ConstByteView code = binary_.code.view();
    if (code.size() == 0 || !device_.allocate(code.size(), &code_) || !code_.view().first(code.size()).copy_from(code)) [[unlikely]] {
      binary_.message = "out of GPU memory for the code";
      return false;
    }
    code_.clean();
    if (stage_from_binary(chip, binary_, code_.gpu_address(), &state_) != ProgramError::None) [[unlikely]] {
      binary_.message = "the program does not fit the stage registers";
      return false;
    }
    return true;
  }
  const char* message() const { return binary_.message; }
  const gpu::ShaderBinary& binary() const { return binary_; }
  const gpu::ShaderMetadata& metadata() const { return binary_.metadata; }
  const StageState& state() const { return state_; }

 private:
  AdrenoA5xxGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
  AdrenoA5xxGpuBuffer code_;
  StageState state_;
};

class AdrenoA5xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA5xxGdPipeline(const AdrenoA5xxGdShaderModule& vs, const AdrenoA5xxGdShaderModule& fs) : vs_module(vs), fs_module(fs) {}
  uint32_t constant_bytes() const override { return constant_bytes_; }

  const AdrenoA5xxGdShaderModule& vs_module;
  const AdrenoA5xxGdShaderModule& fs_module;
  GraphicsProgram program;   // (program.linkage is &linkage: the hive keeps the pipeline in place)
  Linkage linkage;
  VertexElement elements[graphics::kMaxVertexAttributes];
  uint32_t element_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t slots_used = 0;   // bit n: vertex buffer n is read
  uint8_t vertex_id = kNoRegister, instance_id = kNoRegister;
  StreamOutTarget so_targets[graphics::kMaxStreamOutputEntries];
  StreamOut so;
  uint32_t so_used = 0;      // bit n: stream-output buffer n is written
  bool hidden = false;       // rasterized_stream -1: nothing drawn (the scissor lies outside the target)
  BlendDesc blend;
  uint32_t color_targets = 1;
  DepthStencilDesc depth_stencil;   // the depth part applies when the pass has a depth image, the stencil part when it has a stencil plane
  FragmentDepthUse fragment;
  RasterizerDesc raster;
  uint32_t texture_count = 0;
  uint32_t vs_constlen = 0, fs_constlen = 0;
  uint32_t constant_bytes_ = 0;
};

// --- The device ----------------------------------------------------------------------------------------------------------------------------------

AdrenoA5xxGraphicsDevice::AdrenoA5xxGraphicsDevice(const GdConfig& config)
    : allocator_(*config.allocator), device_(config.device), map_(config.map), chip_(config.chip), hbb_(config.highest_bank_bit),
      mode_(config.options.mode), draw_ib_dwords_(clamp_limit(config.options.draw_ib_dwords, kGdDrawIbDwords)),
      upload_bytes_(clamp_limit(config.options.upload_bytes, kGdUploadBytes)), clear_vs_(*config.allocator), clear_fs_(*config.allocator),
      main_(*config.allocator), draws_(*config.allocator), scratch_(*config.allocator), constants_(*config.allocator), buffers_(*config.allocator),
      images_(*config.allocator), modules_(*config.allocator), pipelines_(*config.allocator), recorders_(*config.allocator) {}

AdrenoA5xxGraphicsDevice::~AdrenoA5xxGraphicsDevice() {
  // The resources go before the device's own memory; every job finished inside its submit().
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_device_memory();
}

bool AdrenoA5xxGraphicsDevice::allocate(uint64_t bytes, AdrenoA5xxGpuBuffer* out) {
  if (bytes == 0 || bytes > UINT32_MAX || !map_) [[unlikely]] return false;
  return out->create(allocator_, *map_, bytes, kMapReadWrite);
}

void AdrenoA5xxGraphicsDevice::release(AdrenoA5xxGpuBuffer& buffer) {
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes. A failed unmap keeps the memory (the GPU may reach it).
  if (map_) (void)buffer.release(*map_);
}

void AdrenoA5xxGraphicsDevice::release_device_memory() {
  release(queries_);
  release(streams_);
  release(helper_);
  release(code_);
}

bool AdrenoA5xxGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!device_ || !map_ || !chip_ || !device_->running()) [[unlikely]] return false;
  const Optional<adreno_ir3::ChipInfo> ir3 = ir3_chip(chip_->chip_ids[0]);
  if (!ir3.has_value()) [[unlikely]] return false;
  ir3_ = *ir3;
  // The clear program.
  gpu::ShaderSource vs_source, fs_source;
  vs_source.stage = gpu::ShaderBackendStage::Vertex;
  vs_source.text = StringView(kClearVs);
  fs_source.stage = gpu::ShaderBackendStage::Fragment;
  fs_source.text = StringView(kClearFs);
  gpu::ShaderOptions fs_options;
  fs_options.color_targets = kGdColorTargets;
  if (compile_shader(allocator_, ir3_, vs_source, gpu::ShaderOptions(), clear_vs_) != ProgramError::None ||
      compile_shader(allocator_, ir3_, fs_source, fs_options, clear_fs_) != ProgramError::None) [[unlikely]]
    return false;
  const gpu::ShaderMetadata& vmd = clear_vs_.metadata;
  if (vmd.input_count == 0 || vmd.inputs[0].location == gpu::ShaderLink::kNoLocation) [[unlikely]] return false;
  clear_position_regid_ = static_cast<uint8_t>(vmd.inputs[0].location);
  clear_position_mask_ = adreno_ir3::target_input_mask(vmd.target, 0);
  const uint64_t vs_bytes = round_up(clear_vs_.code.size(), 256);
  if (!allocate(vs_bytes + clear_fs_.code.size(), &code_) || !code_.view().first(clear_vs_.code.size()).copy_from(clear_vs_.code.view()) ||
      !code_.view().subview(vs_bytes, clear_fs_.code.size()).copy_from(clear_fs_.code.view())) [[unlikely]] {
    release_device_memory();
    return false;
  }
  code_.clean();
  VertexOutput vo[kMaxOutputEntries];
  FragmentInput fi[kMaxOutputEntries];
  const Optional<uint32_t> nv = vertex_outputs_of(clear_vs_, ArrayView<VertexOutput>(vo, kMaxOutputEntries));
  const Optional<uint32_t> nf = fragment_inputs_of(clear_fs_, ArrayView<FragmentInput>(fi, kMaxOutputEntries));
  if (!nv.has_value() || !nf.has_value() || stage_from_binary(ir3_, clear_vs_, code_.gpu_address(), &clear_vs_state_) != ProgramError::None ||
      stage_from_binary(ir3_, clear_fs_, code_.gpu_address() + vs_bytes, &clear_fs_state_) != ProgramError::None ||
      link_varyings(ir3_, ArrayView<const VertexOutput>(vo, *nv), ArrayView<const FragmentInput>(fi, *nf), LinkOptions(), &clear_linkage_) !=
          ProgramError::None) [[unlikely]] {
    release_device_memory();
    return false;
  }
  const bool reserved = main_.reserve(4096) && draws_.reserve(4096) && scratch_.reserve(2048) && constants_.reserve(kGdPushConstantBytes);
  if (!reserved || !allocate(kGdHelperBytes, &helper_) || !allocate(kGdStreamBytes, &streams_) || !allocate(kGdQueryMemory, &queries_)) [[unlikely]] {
    release_device_memory();
    return false;
  }
  // The clear quad: a strip of two triangles over the clip space, z 0, w 1.
  const uint32_t quad[16] = {kF32MinusOne, kF32MinusOne, kF32Zero, kF32One, kF32One, kF32MinusOne, kF32Zero, kF32One,
                             kF32MinusOne, kF32One,      kF32Zero, kF32One, kF32One, kF32One,      kF32Zero, kF32One};
  if (!store_words(helper_.view(), kGdQuadOffset, ArrayView<const uint32_t>(quad, 16))) [[unlikely]] {
    release_device_memory();
    return false;
  }
  helper_.clean();
  render_.chip = chip_;
  render_.hbb = hbb_;
  render_.timestamp_address = helper_.gpu_address() + kGdTimestampOffset;
  render_.timestamp = 0;
  if (!render_.valid()) [[unlikely]] {
    release_device_memory();
    return false;
  }
  // What one occlusion end takes, for the reserve every frame keeps for the ends of its open queries.
  List<uint32_t> probe(allocator_);
  StreamWriter w(adreno_cs::Generation::A5xx, probe);
  QuerySlots slots;
  slots.start = 16, slots.end = 32, slots.result = 48;
  if (emit_occlusion_end(w, slots) != QueryError::None) [[unlikely]] {
    release_device_memory();
    return false;
  }
  occlusion_end_dwords_ = w.dwords();
  clock_epoch_ = uint64_t{device_->recoveries()} + device_->runtime_suspends();
  ready_ = true;
  return true;
}

graphics::DeviceInfo AdrenoA5xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 5xx";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState | graphics::kFeatureInstancing | graphics::kFeatureMultipleTargets |
               graphics::kFeatureIndependentBlend | graphics::kFeatureOcclusionQueries | graphics::kFeatureTimestampQueries |
               graphics::kFeatureStreamOutput | graphics::kFeatureAddressModes;
  d.features2 = graphics::kFeature2LogicOps;
  d.features3 = graphics::kFeature3ProvokingVertexLast;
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

uint64_t AdrenoA5xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA5xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AdrenoA5xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA5xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AdrenoA5xxGraphicsDevice::stencil_address(const graphics::IImage* image) const {
  const AdrenoA5xxGdImage* i = owned(images_, image);
  return i ? i->stencil_address() : 0;
}

graphics::IBuffer* AdrenoA5xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage and constant buffers belong to features this device does not offer. (Stream output writes 32-bit offsets: a buffer below 4 GiB.)
  constexpr uint32_t kTaken = graphics::kBufferVertex | graphics::kBufferIndex | graphics::kBufferStreamOutput;
  if (!ready_ || size == 0 || size > UINT32_MAX || (usage & ~kTaken) != 0) [[unlikely]] return nullptr;
  AdrenoA5xxGdBuffer* buffer = buffers_.emplace(*this, size, usage);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA5xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA5xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA5xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA5xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA5xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA5xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA5xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  AdrenoA5xxGdShaderModule* module = modules_.emplace(*this, allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (!module->compile(allocator_, ir3_, desc.tgsi)) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA5xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA5xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA5xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA5xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA5xxGdShaderModule* fs = owned(modules_, desc.fragment_shader);
  if (!vs || !fs || vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment) [[unlikely]] return nullptr;
  // What the device does not offer (other stages, stores, multisampling, the rasterizer features of later feature words) is refused rather than ignored.
  const bool other_stages = desc.geometry_shader || desc.hull_shader || desc.domain_shader;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool raster_features = desc.fill_mode != graphics::FillMode::Solid || desc.depth_bias.enabled() || desc.depth_bias_modes != 0 ||
                               !desc.depth_clip || desc.separate_back_stencil || desc.conservative || desc.forced_samples != 0 ||
                               desc.separate_back_fill || desc.points.enable || desc.line_mode != graphics::LineMode::Aliased ||
                               desc.clip_distances != 0 || desc.cull_distances != 0;
  if (other_stages || stores || raster_features || desc.multisample || desc.alpha_to_coverage || desc.color_target_count == 0 ||
      desc.color_target_count > kGdColorTargets || desc.attribute_count > graphics::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits ||
      desc.stream_output_count > graphics::kMaxStreamOutputEntries || (desc.rasterized_stream != 0 && desc.rasterized_stream != -1)) [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& vmd = vs->metadata();
  const gpu::ShaderMetadata& fmd = fs->metadata();
  const uint32_t texture_mask = desc.texture_count >= 32 ? ~0u : (1u << desc.texture_count) - 1;
  if (vmd.samplers_used != 0 || (fmd.samplers_used & ~texture_mask) != 0) [[unlikely]] return nullptr;
  // Dual-source blending is not offered.
  if (desc.blend.custom && desc.blend.uses_dual_source()) [[unlikely]] return nullptr;
  if (desc.independent_blend)
    for (uint32_t n = 1; n < desc.color_target_count; ++n)
      if (desc.target_blend[n - 1].custom && desc.target_blend[n - 1].uses_dual_source()) [[unlikely]] return nullptr;

  AdrenoA5xxGdPipeline* p = pipelines_.emplace(*vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> graphics::IPipeline* {
    (void)pipelines_.erase(p);
    return nullptr;
  };

  // The vertex fetches: IN[i] reads the attribute at location i, into the registers the compiler gave the input.
  p->strides[0] = desc.vertex_stride;
  for (uint32_t slot = 1; slot < kGdVertexBuffers; ++slot) p->strides[slot] = desc.slot_strides[slot];
  for (uint32_t i = 0; i < vmd.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const uint8_t mask = adreno_ir3::target_input_mask(vmd.target, i);
    if (mask == 0 || vmd.inputs[i].location == gpu::ShaderLink::kNoLocation) continue;   // unused, or a system value
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot >= kGdVertexBuffers || p->element_count >= graphics::kMaxVertexAttributes) [[unlikely]] return refuse();
    char name_buffer[32];
    const StringView name = vertex_format_name(attribute->format, name_buffer);
    const Optional<VertexFormat> format = name.empty() ? Optional<VertexFormat>() : vertex_format(name);
    if (!format.has_value() || attribute->offset >= (1u << 12)) [[unlikely]] return refuse();
    VertexElement& el = p->elements[p->element_count++];
    el.buffer = attribute->slot;
    el.format = format->format;
    el.swap = format->swap;
    el.pure_integer = format->pure_integer;
    el.offset = attribute->offset;
    el.instanced = attribute->per_instance;
    // A step rate of 0 (every instance reads the first element) is the largest rate: no draw has that many instances.
    el.step_rate = attribute->per_instance ? (attribute->step_rate ? attribute->step_rate : 0xFFFFFFFFu) : 1;
    el.regid = static_cast<uint8_t>(vmd.inputs[i].location);
    el.writemask = mask;
    p->slots_used |= 1u << attribute->slot;
  }
  p->vertex_id = static_cast<uint8_t>(vmd.target[adreno_ir3::kTargetVertexId]);
  p->instance_id = static_cast<uint8_t>(vmd.target[adreno_ir3::kTargetInstanceId]);
  p->texture_count = desc.texture_count;

  // Stream output: entry n takes components of VS output `output` (0 the position, n GENERIC[n - 1]) into its buffer after the entries before it.
  VertexOutput vo[kMaxOutputEntries];
  FragmentInput fi[kMaxOutputEntries];
  const Optional<uint32_t> nv = vertex_outputs_of(vs->binary(), ArrayView<VertexOutput>(vo, kMaxOutputEntries));
  const Optional<uint32_t> nf = fragment_inputs_of(fs->binary(), ArrayView<FragmentInput>(fi, kMaxOutputEntries));
  if (!nv.has_value() || !nf.has_value()) [[unlikely]] return refuse();
  uint32_t filled[graphics::kMaxStreamOutputBuffers] = {};
  for (uint32_t n = 0; n < desc.stream_output_count; ++n) {
    const graphics::StreamOutputEntry& entry = desc.stream_output[n];
    if (entry.stream != 0 || entry.buffer >= graphics::kMaxStreamOutputBuffers || entry.component_count == 0 || entry.start_component > 3 ||
        entry.component_count > 4 - entry.start_component) [[unlikely]]
      return refuse();
    uint32_t found = ~0u;
    for (uint32_t t = 0; t < *nv; ++t) {
      const bool position = entry.output == 0 && vo[t].kind == OutputKind::Position;
      const bool varying = entry.output != 0 && vo[t].kind == OutputKind::Varying && vo[t].semantic == gcn::TgsiSemantic::Generic &&
                           vo[t].index == entry.output - 1;
      if (position || varying) found = t;
    }
    if (found == ~0u) [[unlikely]] return refuse();   // the vertex shader does not write that output
    StreamOutTarget& target = p->so_targets[n];
    target.output = found;
    target.first_component = entry.start_component;
    target.components = entry.component_count;
    target.buffer = entry.buffer;
    target.byte_offset = filled[entry.buffer];
    filled[entry.buffer] += 4u * entry.component_count;
    p->so_used |= 1u << entry.buffer;
  }
  for (uint32_t b = 0; b < graphics::kMaxStreamOutputBuffers; ++b) {
    if (((p->so_used >> b) & 1) == 0) continue;
    const uint32_t stride = desc.stream_output_stride[b];
    if (stride == 0 || (stride & 3) != 0 || stride < filled[b]) [[unlikely]] return refuse();
    p->so.strides[b] = stride;
  }
  p->so.targets = ArrayView<const StreamOutTarget>(p->so_targets, desc.stream_output_count);
  p->hidden = desc.rasterized_stream == -1;

  LinkOptions link;
  link.stream_out = desc.stream_output_count != 0 ? &p->so : nullptr;
  if (link_varyings(ir3_, ArrayView<const VertexOutput>(vo, *nv), ArrayView<const FragmentInput>(fi, *nf), link, &p->linkage) != ProgramError::None)
      [[unlikely]]
    return refuse();
  GraphicsProgram& program = p->program;
  program.vs = vs->state();
  program.fs = fs->state();
  program.linkage = &p->linkage;
  program.fs_outputs.render_targets = desc.color_target_count;
  for (uint32_t n = 0; n < desc.color_target_count; ++n) program.fs_outputs.formats[n].color_format = kColorFormat;
  if (fragment_state_of(fs->binary(), &program.fs_values, &program.fs_outputs) != ProgramError::None) [[unlikely]] return refuse();
  p->vs_constlen = program.vs.constlen;
  p->fs_constlen = program.fs.constlen;
  const uint32_t constlen = p->vs_constlen > p->fs_constlen ? p->vs_constlen : p->fs_constlen;
  if (constlen > kMaxGraphicsConstVec4) [[unlikely]] return refuse();
  p->constant_bytes_ = constlen * 16;
  p->color_targets = desc.color_target_count;

  // Blending: target 0 `blend` (or source over), target n its own with independent blending, else `blend` too.
  BlendDesc& b = p->blend;
  b.target_count = static_cast<uint8_t>(desc.color_target_count);
  b.independent = desc.independent_blend;
  for (uint32_t n = 0; n < desc.color_target_count; ++n) {
    const bool own = desc.independent_blend && n > 0;
    b.target[n] = blend_target(own ? desc.target_blend[n - 1] : desc.blend, !own && desc.alpha_blend);
  }
  for (uint32_t c = 0; c < 4; ++c) b.constant[c] = bits_of(desc.blend.constant[c]);
  b.logic_op = desc.logic_op_enable;
  b.rop = kRops[static_cast<uint32_t>(desc.logic_op) % graphics::kLogicOpCount];

  DepthStencilDesc& ds = p->depth_stencil;
  ds.depth_test = desc.depth_test;
  ds.depth_write = desc.depth_test && desc.depth_write;   // (no test means no write, as Vulkan's depthWriteEnable only acts with the test)
  ds.depth_func = compare_of(desc.depth_compare);
  ds.stencil_test = desc.stencil.enable;
  StencilFace face;
  face.func = compare_of(desc.stencil.compare);
  face.fail = stencil_op_of(desc.stencil.fail_op);
  face.zfail = stencil_op_of(desc.stencil.depth_fail_op);
  face.zpass = stencil_op_of(desc.stencil.pass_op);
  face.ref = desc.stencil.reference;
  face.mask = desc.stencil.compare_mask;
  face.write_mask = desc.stencil.write_mask;
  ds.front = ds.back = face;
  p->fragment.kills = fmd.discards;
  p->fragment.writes_depth = fmd.writes_depth;

  RasterizerDesc& r = p->raster;
  r.cull_front = desc.cull_mode == graphics::CullMode::Front;
  r.cull_back = desc.cull_mode == graphics::CullMode::Back;
  r.front_cw = desc.front_face == graphics::FrontFace::Clockwise;   // judged as the window shows it (y down)
  r.provoking_last = desc.provoking_last;
  r.primitive_restart = false;                                      // (the interface draws lists only)
  r.stride_in_vpc = p->linkage.stride;

  // Every emitter takes the state now, so that a draw never finds it refused.
  List<uint32_t> probe(allocator_);
  StreamWriter w(adreno_cs::Generation::A5xx, probe);
  if (emit_graphics_program(ir3_, w, program) != ProgramError::None || emit_stream_out(w, p->linkage, p->so) != ProgramError::None ||
      emit_blend(w, b) != StateError::None || emit_depth_stencil(w, ds, p->fragment) != StateError::None ||
      emit_rasterizer(w, r) != StateError::None) [[unlikely]]
    return refuse();
  return p;
}
void AdrenoA5xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA5xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA5xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA5xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA5xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission ----------------------------------------------------------------------------------------------------------------------------------

namespace {
namespace dirty {
constexpr uint32_t kProgram = 1u << 0;     // the program registers, the stream-out programme
constexpr uint32_t kVertex = 1u << 1;      // the vertex fetch
constexpr uint32_t kConstants = 1u << 2;   // both stages' constants
constexpr uint32_t kTextures = 1u << 3;    // textures, samplers, border colours, counts
constexpr uint32_t kState = 1u << 4;       // blending, depth/stencil, the rasterizer, the viewport, the scissors
constexpr uint32_t kAll = 0x1F;
}  // namespace dirty

constexpr uint32_t kQueryNone = 0xFF;
}  // namespace

struct AdrenoA5xxGraphicsDevice::PassState {
  // Bound by the recording.
  const AdrenoA5xxGdPipeline* pipeline = nullptr;
  struct VertexBinding {
    AdrenoA5xxGdBuffer* buffer = nullptr;
    uint64_t offset = 0;
  } vertex[kGdVertexBuffers];
  AdrenoA5xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  ViewportBits viewport;
  bool has_viewport = false;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  struct Texture {
    AdrenoA5xxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
    uint32_t first_level = 0, level_count = 1;
  } textures[kGdTextureUnits];
  struct StreamBinding {
    AdrenoA5xxGdBuffer* buffer = nullptr;
    uint32_t offset = 0, end = 0;   // bytes from the buffer's start
  } so[kStreamOutBuffers];
  // Queries (by slot): the kind of an open one (kQueryNone: not open), whether its occlusion begin is in the frame, whether it ended.
  uint8_t query_kind[graphics::kMaxOcclusionQueries];
  bool in_frame[graphics::kMaxOcclusionQueries] = {};
  bool ended[graphics::kMaxOcclusionQueries] = {};
  uint8_t ended_kind[graphics::kMaxOcclusionQueries] = {};
  uint16_t open_order[graphics::kMaxOcclusionQueries] = {};   // the open queries, the most recent last
  uint32_t open_count = 0;
  uint32_t frame_queries = 0;   // occlusion queries begun in the frame (each takes an end at its end)
  // The pass.
  bool in_pass = false;
  AdrenoA5xxGdImage* color[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AdrenoA5xxGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  bool sysmem_only = false;   // a draw of the pass writes stream output: system memory from there on
  // The frame being built.
  Framebuffer fb;
  BinLayout layout;
  bool gmem = false;
  uint32_t dirty = dirty::kAll;

  PassState() {
    for (uint8_t& k : query_kind) k = kQueryNone;
  }
  bool is_target(const AdrenoA5xxGdImage* image) const {
    if (image == depth) return image != nullptr;
    for (uint32_t n = 0; n < color_count; ++n)
      if (color[n] == image) return true;
    return false;
  }
};

QuerySlots AdrenoA5xxGraphicsDevice::query_slots(uint32_t slot) const {
  const uint64_t base = queries_.gpu_address() + uint64_t{slot} * kGdQueryBytes;
  QuerySlots q;
  q.start = base;
  q.end = base + 16;
  q.result = base + 32;
  return q;
}

bool AdrenoA5xxGraphicsDevice::upload(uint32_t bytes, uint32_t alignment, ByteView* cpu, uint64_t* gpu) {
  const uint64_t at = round_up(upload_used_, alignment);
  if (at > upload_bytes_ || bytes > upload_bytes_ - at) return false;   // (a full area: the frame is run first, not an error)
  if (!streams_.view().try_subview(kGdUploadOffset + at, bytes, cpu)) [[unlikely]] return false;
  *gpu = streams_.gpu_address() + kGdUploadOffset + at;
  upload_used_ = static_cast<uint32_t>(at + bytes);
  return true;
}

bool AdrenoA5xxGraphicsDevice::run_job() {
  if (main_.count() == 0) return true;
  StreamWriter w(adreno_cs::Generation::A5xx, main_);
  emit_uche_flush(w);   // stream output and query results reach memory before the fence
  if (!w.ok()) [[unlikely]] return fail(writer_failure(w));
  if (main_.count() > kGdMainIbDwords || draws_.count() > draw_ib_dwords_) [[unlikely]] return fail(GdFailure::StateRefused);
  if (!store_words(streams_.view(), kGdMainOffset, main_.view()) || !store_words(streams_.view(), kGdDrawOffset, draws_.view())) [[unlikely]]
    return fail(GdFailure::StateRefused);
  streams_.clean();
  A5xxCommand command;
  command.address = streams_.gpu_address() + kGdMainOffset;
  command.dwords = static_cast<uint32_t>(main_.count());
  A5xxSubmission submission;
  submission.ring = kGdRing;
  submission.context = kGdContext;
  submission.commands = ArrayView<const A5xxCommand>(&command, 1);
  uint64_t fence = 0;
  if (device_->submit(submission, &fence) != SubmitStatus::Ok) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (device_->wait(kGdRing, fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  main_.clear();
  upload_used_ = 0;
  return true;
}

bool AdrenoA5xxGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  // Levels and layers of targets belong to kFeature2MipmappedLayers and kFeature2LayeredTargets, which are not offered.
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n)
    if (pass.level[n] != 0 || pass.first_layer[n] != 0 || pass.layer_count[n] > 1) [[unlikely]] return fail(GdFailure::Unsupported);
  s.color_count = 0;
  for (AdrenoA5xxGdImage*& c : s.color) c = nullptr;
  graphics::IImage* const colors[kGdColorTargets] = {pass.color,           pass.extra_colors[0], pass.extra_colors[1], pass.extra_colors[2],
                                                     pass.extra_colors[3], pass.extra_colors[4], pass.extra_colors[5], pass.extra_colors[6]};
  for (graphics::IImage* image : colors) {
    if (!image) break;   // a gap ends the list
    AdrenoA5xxGdImage* c = owned(images_, image);
    if (!c || c->depth() || !(c->usage() & graphics::kImageColorAttachment)) [[unlikely]] return fail(GdFailure::BadPass);
    s.color[s.color_count++] = c;
  }
  AdrenoA5xxGdImage* depth = pass.depth ? owned(images_, pass.depth) : nullptr;
  if ((pass.depth && (!depth || !depth->depth())) || (s.color_count == 0 && !depth)) [[unlikely]] return fail(GdFailure::BadPass);
  const graphics::Extent2D size = s.color_count ? s.color[0]->extent() : depth->extent();
  for (uint32_t n = 0; n < s.color_count; ++n)
    if (s.color[n]->extent().width != size.width || s.color[n]->extent().height != size.height) [[unlikely]] return fail(GdFailure::BadPass);
  if (depth && (depth->extent().width != size.width || depth->extent().height != size.height)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.depth = depth;
  s.width = size.width;
  s.height = size.height;
  s.sysmem_only = false;
  // A texture bound in the pass must not be one of its targets.
  for (const PassState::Texture& t : s.textures)
    if (t.image && s.is_target(t.image)) [[unlikely]] return fail(GdFailure::BadPass);
  return start_frame(s, &pass);
}

bool AdrenoA5xxGraphicsDevice::start_frame(PassState& s, const graphics::RenderPassBegin* clears) {
  draws_.clear();
  s.dirty = dirty::kAll;
  s.frame_queries = 0;
  // A target is loaded unless the clear that starts the frame takes all of it.
  Framebuffer& fb = s.fb;
  fb = Framebuffer();
  fb.width = s.width;
  fb.height = s.height;
  fb.samples = 1;
  fb.color_count = static_cast<uint8_t>(s.color_count);
  const bool clear_color = clears && clears->clear_color;
  for (uint32_t n = 0; n < s.color_count; ++n) fb.color[n] = s.color[n]->color_target(!clear_color);
  if (s.depth) {
    const bool clear_depth = clears && clears->clear_depth;
    const bool clear_stencil = clears && clears->clear_stencil;
    s.depth->depth_target(!clear_depth, !clear_stencil, &fb.depth);
  }
  // GMEM when the targets fit its bins (and no draw of the pass writes stream output), else system memory.
  s.gmem = false;
  if (mode_ != GdMode::SystemMemory && !s.sysmem_only) {
    const RenderError layout = compute_bin_layout(*chip_, fb, GpuRect{0, 0, s.width, s.height}, &s.layout);
    s.gmem = layout == RenderError::None;
    if (!s.gmem && mode_ == GdMode::Gmem) [[unlikely]] return fail(GdFailure::BadPass);
  }
  // The clears first, then the begins of the occlusion queries already open (a clear is not counted).
  if (clears) {
    const graphics::RenderPassBegin& pass = *clears;
    scratch_.clear();
    StreamWriter w(adreno_cs::Generation::A5xx, scratch_);
    const Built built = build_clear(w, s, pass);
    if (built == Built::Failed) [[unlikely]] return false;
    if (built == Built::NoRoom || scratch_.count() > draw_ib_dwords_) [[unlikely]] return fail(GdFailure::StateRefused);
    if (!draws_.append(scratch_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
    s.dirty = dirty::kAll;
  }
  scratch_.clear();
  StreamWriter q(adreno_cs::Generation::A5xx, scratch_);
  for (uint32_t i = 0; i < s.open_count; ++i) {
    const uint32_t slot = s.open_order[i];
    if (s.query_kind[slot] != static_cast<uint8_t>(QueryKind::Occlusion)) continue;
    if (emit_occlusion_begin(q, query_slots(slot)) != QueryError::None) [[unlikely]] return fail(writer_failure(q));
    s.in_frame[slot] = true;
    ++s.frame_queries;
  }
  if (draws_.count() + scratch_.count() + uint64_t{s.frame_queries} * occlusion_end_dwords_ > draw_ib_dwords_) [[unlikely]]
    return fail(GdFailure::StateRefused);
  if (!draws_.append(scratch_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  return true;
}

bool AdrenoA5xxGraphicsDevice::end_frame(PassState& s) {
  // The ends of the occlusion queries begun in the frame (their counts go on in the next frame of the pass, or stop with the pass).
  StreamWriter q(adreno_cs::Generation::A5xx, draws_);
  for (uint32_t slot = 0; slot < graphics::kMaxOcclusionQueries; ++slot) {
    if (!s.in_frame[slot]) continue;
    if (emit_occlusion_end(q, query_slots(slot)) != QueryError::None) [[unlikely]] return fail(writer_failure(q));
    s.in_frame[slot] = false;
  }
  s.frame_queries = 0;
  if (draws_.count() == 0) return true;   // nothing cleared or drawn: the targets stay as they are
  if (draws_.count() > draw_ib_dwords_) [[unlikely]] return fail(GdFailure::StateRefused);
  // The pass, in a list of its own first: a main IB that would pass its size is run before it.
  scratch_.clear();
  StreamWriter w(adreno_cs::Generation::A5xx, scratch_);
  IbRef ib;
  ib.address = streams_.gpu_address() + kGdDrawOffset;
  ib.dwords = static_cast<uint32_t>(draws_.count());
  PassOptions options;
  const RenderError r = s.gmem ? emit_gmem_pass(w, render_, s.fb, s.layout, ib, options) : emit_sysmem_pass(w, render_, s.fb, ib, options);
  if (r != RenderError::None) [[unlikely]] return fail(r == RenderError::Stream ? writer_failure(w) : GdFailure::StateRefused);
  if (main_.count() + scratch_.count() + 64 > kGdMainIbDwords) {
    // (the loose packets before the pass run on their own; the draw IB waits in draws_, which run_job does not clear)
    List<uint32_t> keep(allocator_);
    if (!keep.append(draws_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
    draws_.clear();
    if (!run_job()) [[unlikely]] return false;
    if (!draws_.append(keep.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if (scratch_.count() + 64 > kGdMainIbDwords) [[unlikely]] return fail(GdFailure::StateRefused);
  }
  if (!main_.append(scratch_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
  ++frames_;
  last_gmem_ = s.gmem;
  last_bins_ = s.gmem ? s.layout.bin_count() : 0;
  if (!run_job()) [[unlikely]] return false;
  draws_.clear();
  return true;
}

template <typename Build>
bool AdrenoA5xxGraphicsDevice::append(PassState& s, Build&& build) {
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const uint32_t upload_mark = upload_used_;
    scratch_.clear();
    StreamWriter w(adreno_cs::Generation::A5xx, scratch_);
    const Built built = build(w);
    if (built == Built::Failed) [[unlikely]] return false;
    const uint64_t reserve = uint64_t{s.frame_queries + 1} * occlusion_end_dwords_;
    if (built == Built::Ok && draws_.count() + scratch_.count() + reserve <= draw_ib_dwords_) {
      if (!draws_.append(scratch_.view())) [[unlikely]] return fail(GdFailure::OutOfMemory);
      return true;
    }
    upload_used_ = upload_mark;
    if (attempt == 1) break;
    // The frame is full: run it, and go on in a new frame that loads every target.
    if (!end_frame(s) || !start_frame(s, nullptr)) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);   // it does not fit an empty frame
}

AdrenoA5xxGraphicsDevice::Built AdrenoA5xxGraphicsDevice::build_clear(StreamWriter& w, PassState& s, const graphics::RenderPassBegin& pass) {
  const bool color = pass.clear_color && s.color_count != 0;
  const bool depth = pass.clear_depth && s.depth;
  const bool stencil = pass.clear_stencil && s.depth && s.depth->stencil();
  if (!color && !depth && !stencil) return Built::Ok;
  // The clear program, its colour output written to every target of the pass.
  GraphicsProgram program;
  program.vs = clear_vs_state_;
  program.fs = clear_fs_state_;
  program.linkage = &clear_linkage_;
  program.fs_outputs.render_targets = s.color_count;
  for (uint32_t n = 0; n < s.color_count; ++n) program.fs_outputs.formats[n].color_format = kColorFormat;
  if (fragment_state_of(clear_fs_, &program.fs_values, &program.fs_outputs) != ProgramError::None ||
      emit_graphics_program(ir3_, w, program) != ProgramError::None || emit_stream_out(w, clear_linkage_, StreamOut()) != ProgramError::None)
      [[unlikely]] {
    fail(GdFailure::StateRefused);
    return Built::Failed;
  }
  w.write_register(reg::kVpcSoOverride, reg::kVpcSoOverride_SoDisable.place(1));
  // The quad, and the colour in c0 (clamped: the targets are normalised).
  const Optional<VertexFormat> position = vertex_format(StringView("R32G32B32A32_FLOAT"));
  VertexBufferBinding quad;
  quad.address = helper_.gpu_address() + kGdQuadOffset;
  quad.size = 64;
  quad.stride = 16;
  VertexElement el;
  el.format = position.has_value() ? position->format : 0;
  el.swap = position.has_value() ? position->swap : 0;
  el.regid = clear_position_regid_;
  el.writemask = clear_position_mask_;
  VertexFetch fetch;
  fetch.buffers = ArrayView<const VertexBufferBinding>(&quad, 1);
  fetch.elements = ArrayView<const VertexElement>(&el, 1);
  if (!position.has_value() || emit_vertex_fetch(w, fetch) != ProgramError::None) [[unlikely]] {
    fail(GdFailure::StateRefused);
    return Built::Failed;
  }
  const graphics::Vec4 c = pass.clear_color_value;
  const uint32_t rgba[4] = {clamp_unit(bits_of(c.x)), clamp_unit(bits_of(c.y)), clamp_unit(bits_of(c.z)), clamp_unit(bits_of(c.w))};
  uint8_t bytes[16];
  for (uint32_t i = 0; i < 16; ++i) bytes[i] = static_cast<uint8_t>(rgba[i / 4] >> (8 * (i % 4)));
  if (!constants_.resize(uint64_t{clear_fs_state_.constlen} * 16)) [[unlikely]] {
    fail(GdFailure::OutOfMemory);
    return Built::Failed;
  }
  constants_.view().fill(0);
  if (constants_.count() < 16 || !constants_.view().first(16).copy_from(ConstByteView(bytes, 16))) [[unlikely]] {
    fail(GdFailure::StateRefused);
    return Built::Failed;
  }
  emit_texture_count(w, ShaderStage::Vertex, 0);
  emit_texture_count(w, ShaderStage::Fragment, 0);
  BlendDesc blend;
  blend.target_count = static_cast<uint8_t>(s.color_count ? s.color_count : 1);
  for (uint32_t n = 0; n < kGdColorTargets; ++n) blend.target[n].write_mask = color ? 0xF : 0;
  DepthStencilDesc ds;
  ds.depth_test = depth;
  ds.depth_write = depth;
  ds.depth_func = e::adreno_compare_func::kFuncAlways;
  ds.stencil_test = stencil;
  StencilFace face;
  face.func = e::adreno_compare_func::kFuncAlways;
  face.fail = face.zfail = face.zpass = e::adreno_stencil_op::kStencilReplace;
  face.ref = pass.clear_stencil_value;
  ds.front = ds.back = face;
  RasterizerDesc raster;
  raster.stride_in_vpc = clear_linkage_.stride;
  raster.gmem = s.gmem;
  // The viewport over the pass, z the clear depth (scale 0).
  ViewportBits v;
  v.width = f_of_uint(s.width);
  v.height = f_of_uint(s.height);
  v.min_depth = v.max_depth = clamp_unit(bits_of(pass.clear_depth_value));
  const GpuRect all{0, 0, s.width, s.height};
  DrawDesc draw;
  draw.primitive = penum::pc_di_primtype::kDiPtTristrip;
  draw.count = 4;
  if (emit_constants(w, ShaderStage::Fragment, ConstByteView(constants_.view())) != StateError::None || emit_blend(w, blend) != StateError::None ||
      emit_depth_stencil(w, ds, FragmentDepthUse()) != StateError::None || emit_rasterizer(w, raster) != StateError::None ||
      emit_viewport(w, viewport_registers(v)) != StateError::None || emit_scissors(w, all, all) != StateError::None) [[unlikely]] {
    fail(writer_failure(w));
    return Built::Failed;
  }
  w.write_register(reg::kGrasLrzCntl, 0);
  if (emit_draw(w, draw) != DrawError::None || !w.ok()) [[unlikely]] {
    fail(writer_failure(w));
    return Built::Failed;
  }
  return Built::Ok;
}

AdrenoA5xxGraphicsDevice::Built AdrenoA5xxGraphicsDevice::build_textures(StreamWriter& w, PassState& s) {
  const AdrenoA5xxGdPipeline& p = *s.pipeline;
  emit_texture_count(w, ShaderStage::Vertex, 0);
  emit_texture_count(w, ShaderStage::Fragment, p.texture_count);
  if (p.texture_count == 0) return Built::Ok;
  uint32_t textures[kGdTextureUnits * kTextureDwords] = {};
  uint32_t samplers[kGdTextureUnits * kSamplerDwords] = {};
  ByteView borders;
  uint64_t border_address = 0;
  if (!upload(p.texture_count * kBorderColorBytes, kBorderColorBytes, &borders, &border_address)) return Built::NoRoom;
  for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
    const PassState::Texture& t = s.textures[unit];
    if (!t.image) [[unlikely]] {
      fail(GdFailure::TextureRefused);
      return Built::Failed;
    }
    TextureDesc td;
    td.address = t.image->address();
    td.width = t.image->extent().width;
    td.height = t.image->extent().height;
    td.texture_format = kTextureFormat;
    td.swap = t.image->swap();
    td.base_level = t.first_level;
    td.level_count = t.level_count;
    const graphics::SamplerDesc& g = t.sampler;
    SamplerDesc sd;
    sd.min = g.filter == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
    sd.mag = graphics::magnification_filter(g) == graphics::Filter::Linear ? Filter::Linear : Filter::Nearest;
    sd.mip = g.mip_filter == graphics::MipFilter::Linear ? MipFilter::Linear : g.mip_filter == graphics::MipFilter::Nearest ? MipFilter::Nearest : MipFilter::None;
    sd.wrap_s = wrap_of(g.address_u);
    sd.wrap_t = wrap_of(g.address_v);
    sd.wrap_r = Wrap::ClampToEdge;
    sd.max_anisotropy = g.max_anisotropy ? g.max_anisotropy : 1;
    sd.lod_bias_256 = lod_fixed(bits_of(g.lod_bias), -4096, 4095);
    sd.min_lod_256 = static_cast<uint32_t>(lod_fixed(bits_of(g.min_lod), 0, 4095));
    sd.max_lod_256 = static_cast<uint32_t>(lod_fixed(bits_of(g.max_lod), 0, 4095));
    sd.unnormalized = g.unnormalized;
    sd.border_color_index = border_color_entry(ShaderStage::Fragment, unit, 0);
    const graphics::Vec4 border = graphics::sampler_border_value(g);
    BorderColor bc;
    bc.value[0] = bits_of(border.x), bc.value[1] = bits_of(border.y), bc.value[2] = bits_of(border.z), bc.value[3] = bits_of(border.w);
    if (encode_texture(td, t.image->layout(), ArrayView<uint32_t>(textures + unit * kTextureDwords, kTextureDwords)) != DescriptorError::None ||
        encode_sampler(sd, ArrayView<uint32_t>(samplers + unit * kSamplerDwords, kSamplerDwords)) != DescriptorError::None ||
        encode_border_color(bc, borders.subview(uint64_t{unit} * kBorderColorBytes, kBorderColorBytes)) != DescriptorError::None) [[unlikely]] {
      fail(GdFailure::TextureRefused);
      return Built::Failed;
    }
  }
  driver::dma_clean(borders);
  if (emit_border_color_base(w, false, border_address) != DescriptorError::None ||
      emit_textures(w, ShaderStage::Fragment, 0, ArrayView<const uint32_t>(textures, uint64_t{p.texture_count} * kTextureDwords)) != DescriptorError::None ||
      emit_samplers(w, ShaderStage::Fragment, 0, ArrayView<const uint32_t>(samplers, uint64_t{p.texture_count} * kSamplerDwords)) != DescriptorError::None)
      [[unlikely]] {
    fail(writer_failure(w));
    return Built::Failed;
  }
  return Built::Ok;
}

AdrenoA5xxGraphicsDevice::Built AdrenoA5xxGraphicsDevice::build_draw(StreamWriter& w, PassState& s, const RecordedCommand& c, uint32_t* so_primitives) {
  const AdrenoA5xxGdPipeline& p = *s.pipeline;
  auto refused = [&](GdFailure why) {
    fail(why);
    return Built::Failed;
  };
  uint32_t vertices = 0;
  const uint32_t primitive = primitive_of(s.topology, &vertices);
  if (primitive == 0) [[unlikely]] return refused(GdFailure::Unsupported);
  if (s.dirty & dirty::kProgram) {
    if (emit_graphics_program(ir3_, w, p.program) != ProgramError::None || emit_stream_out(w, p.linkage, p.so) != ProgramError::None) [[unlikely]]
      return refused(GdFailure::StateRefused);
    w.write_register(reg::kVpcSoOverride, reg::kVpcSoOverride_SoDisable.place(p.so_used ? 0 : 1));
  }
  if (s.dirty & dirty::kVertex) {
    VertexBufferBinding buffers[kGdVertexBuffers];
    for (uint32_t n = 0; n < kGdVertexBuffers; ++n) {
      const PassState::VertexBinding& b = s.vertex[n];
      if (!b.buffer) continue;
      if (b.offset > b.buffer->size()) [[unlikely]] return refused(GdFailure::BadDraw);
      buffers[n].address = b.buffer->address() + b.offset;
      buffers[n].size = static_cast<uint32_t>(b.buffer->size() - b.offset);
      buffers[n].stride = p.strides[n];
    }
    VertexFetch fetch;
    fetch.buffers = ArrayView<const VertexBufferBinding>(buffers, kGdVertexBuffers);
    fetch.elements = ArrayView<const VertexElement>(p.elements, p.element_count);
    fetch.vertex_id = p.vertex_id;
    fetch.instance_id = p.instance_id;
    if (emit_vertex_fetch(w, fetch) != ProgramError::None) [[unlikely]] return refused(GdFailure::StateRefused);
  }
  if (s.dirty & dirty::kConstants) {
    // Each stage's constants: CONST[i] is c[i]; the constlen vec4 the code reads, from the push constants (0 past what was pushed).
    const uint32_t lengths[2] = {p.vs_constlen, p.fs_constlen};
    for (uint32_t stage = 0; stage < 2; ++stage) {
      const uint64_t bytes = uint64_t{lengths[stage]} * 16;
      if (bytes == 0) continue;
      if (!constants_.resize(bytes)) [[unlikely]] return refused(GdFailure::OutOfMemory);
      constants_.view().fill(0);
      const uint64_t pushed = s.constants.size() < bytes ? s.constants.size() : bytes;
      if (pushed && !constants_.view().first(pushed).copy_from(s.constants.first(pushed))) [[unlikely]] return refused(GdFailure::StateRefused);
      if (emit_constants(w, stage == 0 ? ShaderStage::Vertex : ShaderStage::Fragment, ConstByteView(constants_.view())) != StateError::None) [[unlikely]]
        return refused(GdFailure::StateRefused);
    }
  }
  if (s.dirty & dirty::kTextures) {
    const Built built = build_textures(w, s);
    if (built != Built::Ok) return built;
  }
  if (s.dirty & dirty::kState) {
    // Blending for every target of the pass (one the pipeline does not write keeps its contents).
    BlendDesc blend = p.blend;
    blend.target_count = static_cast<uint8_t>(s.color_count > p.color_targets ? s.color_count : p.color_targets);
    const uint32_t written = p.color_targets < s.color_count ? p.color_targets : s.color_count;
    for (uint32_t n = written; n < kGdColorTargets; ++n) blend.target[n] = BlendTarget{}, blend.target[n].write_mask = 0;
    // Depth and stencil only with a depth image, the stencil only with its plane.
    DepthStencilDesc ds = p.depth_stencil;
    if (!s.depth) ds.depth_test = ds.depth_write = false;
    if (!s.depth || !s.depth->stencil()) ds.stencil_test = false;
    RasterizerDesc raster = p.raster;
    raster.gmem = s.gmem;
    // The viewport (the whole target when none was set) and the scissor, both inside the target; a draw of a pipeline that draws nothing
    // (rasterized_stream -1) or with nothing left of them gets a scissor outside every target, so its stream output is still written.
    ViewportBits v = s.viewport;
    if (!s.has_viewport) {
      v = ViewportBits();
      v.width = f_of_uint(s.width);
      v.height = f_of_uint(s.height);
    }
    const GpuRect all{0, 0, s.width, s.height};
    GpuRect scissor = all;
    if (s.has_scissor) {
      const int64_t x0 = s.scissor.x < 0 ? 0 : s.scissor.x, y0 = s.scissor.y < 0 ? 0 : s.scissor.y;
      const int64_t x1 = int64_t{s.scissor.x} + s.scissor.width, y1 = int64_t{s.scissor.y} + s.scissor.height;
      scissor = x1 > x0 && y1 > y0 && x0 < s.width && y0 < s.height
                    ? intersect(all, GpuRect{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)})
                    : GpuRect{};
    }
    GpuRect view = viewport_rect(v, s.width, s.height);
    if (p.hidden || scissor.width == 0 || scissor.height == 0 || view.width == 0 || view.height == 0)
      scissor = view = GpuRect{kHiddenCoordinate, kHiddenCoordinate, 1, 1};
    if (emit_blend(w, blend) != StateError::None || emit_depth_stencil(w, ds, p.fragment) != StateError::None ||
        emit_rasterizer(w, raster) != StateError::None || emit_viewport(w, viewport_registers(v)) != StateError::None ||
        emit_scissors(w, scissor, view) != StateError::None) [[unlikely]]
      return refused(GdFailure::StateRefused);
    w.write_register(reg::kGrasLrzCntl, 0);
  }
  // The draw: its vertex or index range, and how many of its primitives the stream-output buffers take.
  const bool indexed = c.type == RecordedCommandType::DrawIndexed;
  DrawDesc draw;
  draw.primitive = primitive;
  draw.count = c.count;
  draw.instances = c.instance_count;
  draw.first_instance = c.first_instance;
  if (indexed) {
    const uint32_t size = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const AdrenoA5xxGdBuffer* ib = s.index_buffer;
    if (!ib || s.index_offset % size != 0 || s.index_offset > ib->size()) [[unlikely]] return refused(GdFailure::BadDraw);
    const uint64_t available = (ib->size() - s.index_offset) / size;
    if (c.first > available || c.count > available - c.first) [[unlikely]] return refused(GdFailure::BadDraw);
    draw.index = size == 4 ? IndexSize::U32 : IndexSize::U16;
    draw.index_address = ib->address() + s.index_offset + uint64_t{c.first} * size;
    draw.max_indices = static_cast<uint32_t>(available - c.first);
    draw.vertex_offset = c.vertex_offset;
  } else {
    draw.vertex_offset = static_cast<int32_t>(c.first);
  }
  *so_primitives = 0;
  if (p.so_used) {
    StreamOutBuffer buffers[kStreamOutBuffers];
    uint32_t strides[kStreamOutBuffers] = {};
    for (uint32_t n = 0; n < kStreamOutBuffers; ++n) {
      const PassState::StreamBinding& b = s.so[n];
      if (b.buffer) buffers[n] = StreamOutBuffer{true, b.buffer->address(), b.end, b.offset};
      strides[n] = p.so.strides[n];
    }
    const uint64_t primitives = uint64_t{c.count / vertices} * c.instance_count;
    const uint64_t fit = stream_out_fit(ArrayView<const StreamOutBuffer>(buffers, kStreamOutBuffers), strides, p.so_used, primitives, vertices);
    *so_primitives = static_cast<uint32_t>(fit);
    if (emit_stream_out_buffers(w, ArrayView<const StreamOutBuffer>(buffers, kStreamOutBuffers), p.so_used) != StateError::None) [[unlikely]]
      return refused(GdFailure::BadDraw);
  }
  if (emit_draw(w, draw) != DrawError::None) [[unlikely]] return refused(GdFailure::BadDraw);
  if (!w.ok()) [[unlikely]] return refused(writer_failure(w));
  return Built::Ok;
}

bool AdrenoA5xxGraphicsDevice::draw(PassState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA5xxGdPipeline& p = *s.pipeline;
  // (the pass has at least the targets the pipeline writes; a pass of a depth image alone takes any pipeline, its colours going nowhere)
  if (s.color_count != 0 && p.color_targets > s.color_count) [[unlikely]] return fail(GdFailure::BadDraw);
  for (uint32_t n = 0; n < kGdVertexBuffers; ++n)
    if (((p.slots_used >> n) & 1) != 0 && !s.vertex[n].buffer) [[unlikely]] return fail(GdFailure::BadDraw);
  for (uint32_t n = 0; n < kStreamOutBuffers; ++n)
    if (((p.so_used >> n) & 1) != 0 && !s.so[n].buffer) [[unlikely]] return fail(GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // nothing to draw
  // Stream output in GMEM would be written once per bin: the pass goes on in system memory.
  if (p.so_used && s.gmem) {
    s.sysmem_only = true;
    if (!end_frame(s) || !start_frame(s, nullptr)) [[unlikely]] return false;
  }
  uint32_t written = 0;
  if (!append(s, [&](StreamWriter& w) { return build_draw(w, s, c, &written); })) [[unlikely]] return false;
  s.dirty = 0;
  if (p.so_used) {
    uint32_t vertices = 0;
    (void)primitive_of(s.topology, &vertices);
    for (uint32_t n = 0; n < kStreamOutBuffers; ++n) {
      if (((p.so_used >> n) & 1) == 0) continue;
      PassState::StreamBinding& b = s.so[n];
      b.offset += written * vertices * p.so.strides[n];   // (stream_out_fit kept it at most `end`)
      b.buffer->set_stream_output_filled(b.offset);
    }
  }
  return true;
}

bool AdrenoA5xxGraphicsDevice::begin_query(PassState& s, uint32_t slot, QueryKind kind) {
  // Statistics queries are not offered: the interface has a device without the feature ignore them.
  const bool taken = kind == QueryKind::Occlusion || kind == QueryKind::Timestamp || kind == QueryKind::TimestampFrequency ||
                     kind == QueryKind::TimestampDisjoint;
  if (!taken || slot >= graphics::kMaxOcclusionQueries) return true;
  if (s.query_kind[slot] != kQueryNone || s.open_count >= graphics::kMaxOcclusionQueries) [[unlikely]] return fail(GdFailure::NotRecorded);
  s.query_kind[slot] = static_cast<uint8_t>(kind);
  s.ended[slot] = false;
  s.open_order[s.open_count++] = static_cast<uint16_t>(slot);
  if (kind != QueryKind::Occlusion || !s.in_pass) return true;   // (outside a pass the begin is emitted when a frame starts)
  const bool ok = append(s, [&](StreamWriter& w) {
    if (s.in_frame[slot]) return Built::Ok;   // (a new frame began it)
    if (emit_occlusion_begin(w, query_slots(slot)) != QueryError::None) [[unlikely]] {
      fail(writer_failure(w));
      return Built::Failed;
    }
    return Built::Ok;
  });
  if (!ok) [[unlikely]] return false;
  if (!s.in_frame[slot]) {
    s.in_frame[slot] = true;
    ++s.frame_queries;
  }
  return true;
}

bool AdrenoA5xxGraphicsDevice::end_query(PassState& s, uint32_t slot) {
  if (slot >= graphics::kMaxOcclusionQueries || s.query_kind[slot] == kQueryNone) return true;   // (a kind that was ignored, or never begun)
  const QueryKind kind = static_cast<QueryKind>(s.query_kind[slot]);
  uint32_t at = 0;
  while (at < s.open_count && s.open_order[at] != slot) ++at;
  for (uint32_t i = at; i + 1 < s.open_count; ++i) s.open_order[i] = s.open_order[i + 1];
  if (at < s.open_count) --s.open_count;
  s.query_kind[slot] = kQueryNone;
  s.ended[slot] = true;
  s.ended_kind[slot] = static_cast<uint8_t>(kind);
  if (kind == QueryKind::Occlusion) {
    if (!s.in_frame[slot]) return true;   // (its last frame ended it)
    const bool ok = append(s, [&](StreamWriter& w) {
      if (!s.in_frame[slot]) return Built::Ok;   // (the frame that held its begin was run: its end went with it)
      if (emit_occlusion_end(w, query_slots(slot)) != QueryError::None) [[unlikely]] {
        fail(writer_failure(w));
        return Built::Failed;
      }
      return Built::Ok;
    });
    if (!ok) [[unlikely]] return false;
    if (s.in_frame[slot]) {
      s.in_frame[slot] = false;
      --s.frame_queries;
    }
    return true;
  }
  if (kind != QueryKind::Timestamp) return true;   // (the frequency and the disjoint flag need no GPU work)
  // The always-on counter when the work before it is done: in the frame's draw IB inside a pass, else in the main IB.
  const uint64_t address = query_slots(slot).result;
  if (s.in_pass) {
    return append(s, [&](StreamWriter& w) {
      if (emit_timestamp(w, address) != QueryError::None) [[unlikely]] {
        fail(writer_failure(w));
        return Built::Failed;
      }
      return Built::Ok;
    });
  }
  if (main_.count() + 64 > kGdMainIbDwords && !run_job()) [[unlikely]] return false;
  StreamWriter w(adreno_cs::Generation::A5xx, main_);
  w.wait_for_idle();
  if (emit_timestamp(w, address) != QueryError::None) [[unlikely]] return fail(writer_failure(w));
  return true;
}

bool AdrenoA5xxGraphicsDevice::read_queries(PassState& s, AdrenoA5xxGdCommands& recorder) {
  queries_.invalidate();
  const ConstByteView memory = queries_.view();
  for (uint32_t slot = 0; slot < graphics::kMaxOcclusionQueries; ++slot) {
    if (!s.ended[slot]) continue;
    const uint64_t result = read_le64(memory, uint64_t{slot} * kGdQueryBytes + 32);
    uint64_t value = 0;
    switch (static_cast<QueryKind>(s.ended_kind[slot])) {
      case QueryKind::Occlusion: value = result; break;
      case QueryKind::Timestamp: value = result / kGdTickNsDenominator * kGdTickNsNumerator + result % kGdTickNsDenominator * kGdTickNsNumerator / kGdTickNsDenominator; break;
      case QueryKind::TimestampFrequency: value = 1'000'000'000; break;
      case QueryKind::TimestampDisjoint:
        value = clock_interrupted_ ? 1 : 0;
        clock_interrupted_ = false;   // (said once)
        break;
      default: continue;
    }
    recorder.set_occlusion_result(slot, value);
  }
  return true;
}

bool AdrenoA5xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA5xxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  // A reset or a power cycle of the GPU since the last submit interrupts the always-on clock.
  const uint64_t epoch = uint64_t{device_->recoveries()} + device_->runtime_suspends();
  if (epoch != clock_epoch_) clock_interrupted_ = true;
  // The query memory starts at zero (the occlusion counts are added to it).
  queries_.view().fill(0);
  queries_.clean();
  main_.clear();
  draws_.clear();
  upload_used_ = 0;
  UniquePointer<PassState> state = UniquePointer<PassState>::make(allocator_);
  if (!state) [[unlikely]] return fail(GdFailure::OutOfMemory);
  PassState& s = *state;
  const ConstByteView constants = recorder->constants();
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass:
        if (!begin_pass(s, c.pass)) [[unlikely]] return false;
        break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!end_frame(s)) [[unlikely]] return false;
        s.in_pass = false;
        s.color_count = 0;
        s.depth = nullptr;
        break;
      case RecordedCommandType::BindPipeline: {
        const AdrenoA5xxGdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        s.dirty = dirty::kAll;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        AdrenoA5xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kGdVertexBuffers || (c.buffer && !b)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit].buffer = b;
        s.vertex[c.unit].offset = c.offset;
        s.dirty |= dirty::kVertex;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        AdrenoA5xxGdBuffer* b = owned(buffers_, c.buffer);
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
        AdrenoA5xxGdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || image->depth() || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        uint32_t first = 0, count = image->mip_levels();
        if (c.has_view) {
          // A 2D view of some of the levels (layers and other kinds belong to features this device does not offer).
          graphics::TextureView view = c.texture_view;
          if (view.level_count == 0) view.level_count = image->mip_levels() - (view.base_level < image->mip_levels() ? view.base_level : 0);
          if (view.layer_count == 0) view.layer_count = 1;
          if (view.kind != graphics::TextureKind::Texture2D || !graphics::texture_view_fits(graphics::TextureKind::Texture2D, 1, image->mip_levels(), view))
              [[unlikely]]
            return fail(GdFailure::TextureRefused);
          first = view.base_level;
          count = view.level_count;
        }
        if (s.in_pass && s.is_target(image)) [[unlikely]] return fail(GdFailure::BadPass);
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        s.textures[c.unit].first_level = first;
        s.textures[c.unit].level_count = count;
        s.dirty |= dirty::kTextures;
        break;
      }
      case RecordedCommandType::SetViewport: {
        const graphics::Viewport& v = c.viewport;
        s.viewport.x = bits_of(v.x), s.viewport.y = bits_of(v.y), s.viewport.width = bits_of(v.width), s.viewport.height = bits_of(v.height);
        s.viewport.min_depth = bits_of(v.min_depth), s.viewport.max_depth = bits_of(v.max_depth);
        s.has_viewport = true;
        s.dirty |= dirty::kState;
        break;
      }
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
      case RecordedCommandType::BindStreamOutput: {
        AdrenoA5xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit >= kStreamOutBuffers || (c.buffer && (!b || !(b->usage() & graphics::kBufferStreamOutput)))) [[unlikely]] return fail(GdFailure::BadDraw);
        PassState::StreamBinding& binding = s.so[c.unit];
        binding = PassState::StreamBinding();
        if (!b) break;
        const uint64_t offset = c.offset == graphics::kStreamOutputAppend ? b->stream_output_filled() : c.offset;
        const uint64_t end = c.end == graphics::kStreamOutputNoEnd || c.end > b->size() ? b->size() : c.end;
        if (offset > end || (offset & 3) != 0) [[unlikely]] return fail(GdFailure::BadDraw);
        binding.buffer = b;
        binding.offset = static_cast<uint32_t>(offset);   // (buffers are below 4 GiB)
        binding.end = static_cast<uint32_t>(end & ~uint64_t{3});
        b->set_stream_output_filled(offset);
        break;
      }
      case RecordedCommandType::BeginQuery:
        if (!begin_query(s, c.unit, static_cast<QueryKind>(c.count & 0xFF))) [[unlikely]] return false;
        break;
      case RecordedCommandType::EndQuery: {
        uint32_t slot = c.unit;
        if (c.count == 0) {   // the most recent query still open
          if (s.open_count == 0) break;
          slot = s.open_order[s.open_count - 1];
        }
        if (!end_query(s, slot)) [[unlikely]] return false;
        break;
      }
      default:
        // Compute, resolves, copies, layered and multi-viewport state and the other optional commands: none of their feature bits is offered.
        return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a pass that never ended was never run
  if (!run_job()) [[unlikely]] return false;                     // the loose packets after the last pass (timestamps)
  clock_epoch_ = uint64_t{device_->recoveries()} + device_->runtime_suspends();
  return read_queries(s, *recorder);
}

bool AdrenoA5xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA5xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a5xx

#endif  // ADRENO_A5XX_GRAPHICS_DEVICE
