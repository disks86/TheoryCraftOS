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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGraphicsDevice.hpp"

#if defined(ADRENO_A2XX_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Graphics/Graphics3D/Mipmaps.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

using adreno_cs::Generation;
using graphics::Format;
using graphics::PrimitiveTopology;
using graphics::RecordedCommand;
using graphics::RecordedCommandType;

namespace {

namespace sf = emulation::softfloat;

constexpr uint32_t kBpp = 4;                       // every image of this device: B8G8R8A8 or D24S8
constexpr uint32_t kVsInstructions = 0x180;        // SQ_INST_STORE_MANAGMENT 0x180 (7 step 13): the pixel programs start there
constexpr uint32_t kInstructionBytes = kInstructionDwords * 4;
constexpr uint32_t kFloat255 = 0x437F0000u, kFloatHalf = 0x3F000000u;
constexpr uint32_t kShaderRows = 256;               // rows of a stage's constant file

// A float's bit pattern (reading a float needs no floating-point arithmetic).
inline uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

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
// The value clamped to [0, 1]; NaN and -0 give +0.
uint32_t clamp_unit(uint32_t f) {
  if (sf::is_nan(sf::Format::F32, f) || (f & 0x80000000u) != 0) return kFloatZero;
  return f > kFloatOne ? kFloatOne : f;   // (positive floats order as their bit patterns)
}
// round(clamp(f, 0, 1) x 255).
uint8_t unorm8_of(uint32_t f) {
  sf::Env env;
  const uint32_t scaled = f_mul(clamp_unit(f), kFloat255);
  return static_cast<uint8_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, 8, true, 0, env));
}
// f x 2^fraction_bits as a signed 32-bit integer, rounded as `mode`, saturated (NaN gives 0).
int32_t fixed_of(uint32_t f, sf::Rounding mode, uint32_t fraction_bits) {
  sf::Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, f, mode, 32, false, fraction_bits, env)));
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
// Copies `words` into `memory` at byte `at`, little-endian; false when they do not fit.
[[nodiscard]] bool store_words(ByteView memory, uint64_t at, ArrayView<const uint32_t> words) {
  if (at > memory.size() || words.size() > (memory.size() - at) / 4) [[unlikely]] return false;
  for (uint64_t i = 0; i < words.size(); ++i) write_le32(memory, at + i * 4, words[i]);
  return true;
}

namespace bf = reg::e::adreno_rb_blend_factor;
namespace bo = reg::e::a2xx_rb_blend_opcode;
constexpr uint8_t kBlendFactors[graphics::kBlendFactorCount] = {
    bf::kFactorZero,          bf::kFactorOne,
    bf::kFactorSrcColor,      bf::kFactorOneMinusSrcColor,
    bf::kFactorSrcAlpha,      bf::kFactorOneMinusSrcAlpha,
    bf::kFactorDstColor,      bf::kFactorOneMinusDstColor,
    bf::kFactorDstAlpha,      bf::kFactorOneMinusDstAlpha,
    bf::kFactorSrcAlphaSaturate,
    bf::kFactorConstantColor, bf::kFactorOneMinusConstantColor,
    bf::kFactorConstantAlpha, bf::kFactorOneMinusConstantAlpha,
    0, 0, 0, 0,   // dual-source factors: refused by create_graphics_pipeline (the compiler exports one colour)
};
// graphics::BlendOp (Add, Subtract, ReverseSubtract, Min, Max) as a2xx_rb_blend_opcode.
constexpr uint8_t kBlendOps[5] = {bo::kBlend2DstPlusSrc, bo::kBlend2SrcMinusDst, bo::kBlend2DstMinusSrc, bo::kBlend2MinDstSrc, bo::kBlend2MaxDstSrc};

// graphics::CompareOp and graphics::StencilOp are numbered as adreno_compare_func and adreno_stencil_op.
static_assert(reg::e::adreno_compare_func::kFuncLequal == static_cast<uint32_t>(graphics::CompareOp::LessEqual));
static_assert(reg::e::adreno_compare_func::kFuncAlways == static_cast<uint32_t>(graphics::CompareOp::Always));
static_assert(reg::e::adreno_stencil_op::kStencilIncrWrap == static_cast<uint32_t>(graphics::StencilOp::IncrementWrap));
static_assert(reg::e::adreno_stencil_op::kStencilDecrWrap == static_cast<uint32_t>(graphics::StencilOp::DecrementWrap));

StencilFace stencil_face(const graphics::StencilState& s) {
  StencilFace f;
  f.func = static_cast<uint8_t>(static_cast<uint32_t>(s.compare) & 7);
  f.fail = static_cast<uint8_t>(static_cast<uint32_t>(s.fail_op) & 7);
  f.zfail = static_cast<uint8_t>(static_cast<uint32_t>(s.depth_fail_op) & 7);
  f.zpass = static_cast<uint8_t>(static_cast<uint32_t>(s.pass_op) & 7);
  f.ref = s.reference;
  f.mask = s.compare_mask;
  f.writemask = s.write_mask;
  return f;
}

// A vertex attribute as the fetch reads it; empty for the formats the device does not fetch (integers: the ALUs have no integer data path, so an
// integer attribute cannot reach the shader as its bits; the packed 10/10/10/2 and 11/11/10 words have no vertex form in the document).
Optional<isa::VertexFetchFormat> attribute_fetch(graphics::VertexFormat format, uint32_t stride, uint32_t offset) {
  using graphics::VertexFormat;
  using graphics::VertexType;
  if (format == VertexFormat::Bgra8Unorm || format == VertexFormat::Bgrx8Unorm) {
    Optional<isa::VertexFetchFormat> f = vertex_attribute_fetch(ChannelType::Unorm, 8, 4, 0, stride, offset);
    if (!f) [[unlikely]] return {};
    // The bytes are B, G, R, (A): the shader's x takes the third, z the first.
    f.value().dst_swizzle = isa::fetch_dst_swizzle(isa::kDstZ, isa::kDstY, isa::kDstX, format == VertexFormat::Bgra8Unorm ? isa::kDstW : isa::kDstOne);
    return f;
  }
  if (graphics::vertex_format_packed(format)) return {};
  const uint32_t channels = graphics::vertex_format_components(format);
  switch (graphics::vertex_format_type(format)) {
    case VertexType::Float: return vertex_attribute_fetch(ChannelType::Float, 32, channels, 0, stride, offset);
    case VertexType::Half: return vertex_attribute_fetch(ChannelType::Float, 16, channels, 0, stride, offset);
    case VertexType::Unorm8: return vertex_attribute_fetch(ChannelType::Unorm, 8, channels, 0, stride, offset);
    case VertexType::Snorm8: return vertex_attribute_fetch(ChannelType::Snorm, 8, channels, 0, stride, offset);
    case VertexType::Unorm16: return vertex_attribute_fetch(ChannelType::Unorm, 16, channels, 0, stride, offset);
    case VertexType::Snorm16: return vertex_attribute_fetch(ChannelType::Snorm, 16, channels, 0, stride, offset);
    default: return {};
  }
}

// graphics::AddressMode as sq_tex_clamp; ClampToBorder is refused (which colour each sq_tex_border_color value gives is not in the document).
Optional<uint8_t> clamp_of(graphics::AddressMode mode) {
  namespace c = reg::e::sq_tex_clamp;
  switch (mode) {
    case graphics::AddressMode::Repeat: return static_cast<uint8_t>(c::kSqTexWrap);
    case graphics::AddressMode::ClampToEdge: return static_cast<uint8_t>(c::kSqTexClampLastTexel);
    case graphics::AddressMode::MirrorRepeat: return static_cast<uint8_t>(c::kSqTexMirror);
    case graphics::AddressMode::MirrorOnce: return static_cast<uint8_t>(c::kSqTexMirrorOnceLastTexel);
    default: return {};
  }
}

// The scissor inside the pass (the whole pass without one); x1/y1 exclusive, never below x0/y0.
ScissorRect pass_scissor(bool has_scissor, const graphics::Rect2D& scissor, uint32_t width, uint32_t height) {
  ScissorRect r{0, 0, width, height};
  if (!has_scissor) return r;
  const int64_t x0 = scissor.x < 0 ? 0 : scissor.x, y0 = scissor.y < 0 ? 0 : scissor.y;
  const int64_t x1 = int64_t{scissor.x} + scissor.width, y1 = int64_t{scissor.y} + scissor.height;
  r.x0 = static_cast<uint32_t>(x0 > width ? width : x0);
  r.y0 = static_cast<uint32_t>(y0 > height ? height : y0);
  r.x1 = static_cast<uint32_t>(x1 < int64_t{r.x0} ? r.x0 : x1 > width ? width : x1);
  r.y1 = static_cast<uint32_t>(y1 < int64_t{r.y0} ? r.y0 : y1 > height ? height : y1);
  return r;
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

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  static constexpr const char* kNames[] = {"none", "not recorded", "bad pass", "bad draw", "state refused", "texture refused",
                                           "out of memory", "submit refused", "job failed", "unsupported command"};
  const uint32_t i = static_cast<uint32_t>(failure);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

// --- Resources -----------------------------------------------------------------------------------------------------------------------------------

class AdrenoA2xxGdBuffer final : public graphics::IBuffer {
 public:
  AdrenoA2xxGdBuffer(AdrenoA2xxGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AdrenoA2xxGdBuffer() { device_.release_mapped(memory_, address_); }
  [[nodiscard]] bool init() { return device_.allocate_mapped(size_, Access::ReadWrite, &memory_, &address_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.view().first(size_); }
  void unmap() override { memory_.clean(); }
  void unmap_range(uint64_t offset, uint64_t size, bool) override {
    ByteView range;
    if (memory_.view().try_subview(offset, size, &range)) driver::dma_clean(range);
    else memory_.clean();
  }
  uint32_t address() const { return address_; }
  // The bytes the GPU may read from the buffer's start: its pages (the fetch of a three-channel attribute reads past the attribute, section 11).
  uint64_t mapped_bytes() const { return memory_.size(); }

 private:
  AdrenoA2xxGraphicsDevice& device_;
  uint64_t size_;
  driver::DmaBuffer memory_;
  uint32_t address_ = 0;
};

class AdrenoA2xxGdImage final : public graphics::IImage {
 public:
  AdrenoA2xxGdImage(AdrenoA2xxGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AdrenoA2xxGdImage() { device_.release_mapped(memory_, address_); }

  // Lays the image out (linear, Mesa's rules: section 9) and allocates it. False: a format, size or use this device does not take, or no memory.
  [[nodiscard]] bool init() {
    const uint32_t w = desc_.extent.width, h = desc_.extent.height;
    if (w == 0 || h == 0 || w > kGdMaxDimension || h > kGdMaxDimension) [[unlikely]] return false;
    if (desc_.samples != 1 || desc_.layers != 1 || desc_.kind != graphics::TextureKind::Texture2D || desc_.centre_samples) [[unlikely]] return false;
    const uint32_t usage = desc_.usage;
    if ((usage & graphics::kImageStorage) != 0 || desc_.mip_levels == 0 || desc_.mip_levels > graphics::mip_level_limit(desc_.extent) ||
        desc_.mip_levels > kMaxMipLevels) [[unlikely]]
      return false;
    if (desc_.format == Format::D32Float) {
      // Depth (and stencil) as 24/8: drawn into, never sampled, presented or read by the CPU (limits.sampled_depth is false).
      if (usage != graphics::kImageDepthAttachment || desc_.mip_levels != 1) [[unlikely]] return false;
      depth_ = true;
      stencil_ = desc_.stencil;
    } else if (desc_.format == Format::B8G8R8A8Unorm || desc_.format == Format::R8G8B8A8Unorm) {
      if ((usage & graphics::kImageDepthAttachment) != 0 || desc_.stencil) [[unlikely]] return false;
    } else {
      return false;
    }
    SurfaceDesc surface;
    surface.kind = SurfaceKind::Texture2d;
    surface.width = w;
    surface.height = h;
    surface.levels = desc_.mip_levels;
    surface.block_bytes = kBpp;
    if (surface_layout(surface, layout_) != LayoutError::None) [[unlikely]] return false;
    return device_.allocate_mapped(layout_.total_bytes, Access::ReadWrite, &memory_, &address_);
  }

  graphics::Extent2D extent() const override { return desc_.extent; }
  Format format() const override { return desc_.format; }
  uint32_t mip_levels() const override { return desc_.mip_levels; }

  bool read_pixels(ArrayView<uint32_t> out) override { return read_mip_pixels(0, out); }
  bool write_pixels(ArrayView<const uint32_t> pixels) override { return write_mip_pixels(0, pixels); }
  bool write_mip_pixels(uint32_t level, ArrayView<const uint32_t> pixels) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (pixels.size() != uint64_t{w} * h) [[unlikely]] return false;
    const LevelLayout& l = layout_.level[level];
    const ByteView bytes = memory_.view();
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = uint64_t{l.offset} + uint64_t{y} * l.pitch_bytes;
      for (uint32_t x = 0; x < w; ++x) write_le32(bytes, row + uint64_t{x} * kBpp, pixels[uint64_t{y} * w + x]);
    }
    memory_.clean();
    return true;
  }
  bool read_mip_pixels(uint32_t level, ArrayView<uint32_t> out) override {
    if (depth_ || level >= desc_.mip_levels) [[unlikely]] return false;
    const uint32_t w = graphics::mip_extent(desc_.extent.width, level), h = graphics::mip_extent(desc_.extent.height, level);
    if (out.size() < uint64_t{w} * h) [[unlikely]] return false;
    memory_.invalidate();
    const LevelLayout& l = layout_.level[level];
    const ConstByteView bytes = memory_.view();
    for (uint32_t y = 0; y < h; ++y) {
      const uint64_t row = uint64_t{l.offset} + uint64_t{y} * l.pitch_bytes;
      for (uint32_t x = 0; x < w; ++x) out[uint64_t{y} * w + x] = read_le32(bytes, row + uint64_t{x} * kBpp);
    }
    return true;
  }

  bool depth() const { return depth_; }
  bool stencil() const { return stencil_; }
  uint32_t usage() const { return desc_.usage; }
  uint32_t address() const { return address_; }
  const SurfaceLayout& layout() const { return layout_; }
  // Level 0's row pitch in pixels (a multiple of 32: the layout aligns it to 32 blocks).
  uint32_t pitch_pixels() const { return layout_.level[0].pitch_bytes / kBpp; }

 private:
  AdrenoA2xxGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  bool depth_ = false, stencil_ = false;
  SurfaceLayout layout_;
  driver::DmaBuffer memory_;
  uint32_t address_ = 0;
};

class AdrenoA2xxGdShaderModule final : public graphics::IShaderModule {
 public:
  AdrenoA2xxGdShaderModule(allocators::IAllocator& allocator, graphics::ShaderStage stage)
      : stage_(stage), binary_(allocator), words_(allocator), bin_binary_(allocator), bin_words_(allocator) {}
  graphics::ShaderStage stage() const override { return stage_; }

  // Compiles the TGSI text for the stage's part of the instruction store; the code as 32-bit words.
  [[nodiscard]] gpu::ShaderError compile(const AdrenoA2xxShaderBackend& backend, const ChipInfo& chip, const char* tgsi) {
    gpu::ShaderSource source;
    const bool vertex = stage_ == graphics::ShaderStage::Vertex;
    source.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.text = StringView(tgsi);
    gpu::ShaderOptions options;
    options.color_targets = 1;
    options.target_revision = chip.a20x ? kRevisionA20x : kRevisionA22x;   // gl_FragCoord adds the A20x tile origin (PS C64)
    options.max_code_bytes = (vertex ? kVsInstructions : chip.istore_instructions - kVsInstructions) * kInstructionBytes;
    const gpu::ShaderError error = backend.compile(source, options, binary_);
    if (error != gpu::ShaderError::None) [[unlikely]] return error;
    const ConstByteView code = ConstByteView(binary_.code.view());
    if (code.size() == 0 || code.size() % kInstructionBytes != 0 || !words_.resize(code.size() / 4)) [[unlikely]] return gpu::ShaderError::OutOfMemory;
    for (uint64_t i = 0; i < words_.count(); ++i) words_[i] = read_le32(code, i * 4);
    // A20x: the binning variant (M1). A program that has none (its constant rows reach the pipe constants, or memory ran out) is drawn without bin
    // data; that is not an error.
    if (vertex && chip.a20x && backend.compile_binning(source, options, bin_binary_) == gpu::ShaderError::None) {
      const ConstByteView bin = ConstByteView(bin_binary_.code.view());
      if (bin.size() != 0 && bin.size() % kInstructionBytes == 0 && bin_words_.resize(bin.size() / 4)) {
        for (uint64_t i = 0; i < bin_words_.count(); ++i) bin_words_[i] = read_le32(bin, i * 4);
        bins_ = true;
      }
    }
    return gpu::ShaderError::None;
  }
  bool bins() const { return bins_; }
  const gpu::ShaderMetadata& bin_metadata() const { return bin_binary_.metadata; }
  ArrayView<const uint32_t> bin_words() const { return ArrayView<const uint32_t>(bin_words_.view()); }
  const char* message() const { return binary_.message; }
  const gpu::ShaderMetadata& metadata() const { return binary_.metadata; }
  ArrayView<const gpu::ShaderUniform> uniforms() const { return ArrayView<const gpu::ShaderUniform>(binary_.uniforms.view()); }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_.view()); }

 private:
  graphics::ShaderStage stage_;
  gpu::ShaderBinary binary_;
  List<uint32_t> words_;
  gpu::ShaderBinary bin_binary_;
  List<uint32_t> bin_words_;
  bool bins_ = false;
};

class AdrenoA2xxGdPipeline final : public graphics::IPipeline {
 public:
  AdrenoA2xxGdPipeline(allocators::IAllocator& allocator, const AdrenoA2xxGdShaderModule& vs, const AdrenoA2xxGdShaderModule& ps)
      : vs_(vs), ps_(ps), vs_words(allocator), bin_words(allocator) {}
  uint32_t constant_bytes() const override { return kGdPushConstantBytes; }

  const AdrenoA2xxGdShaderModule& vs_;
  const AdrenoA2xxGdShaderModule& ps_;
  List<uint32_t> vs_words;          // the vertex program with its fetches patched for the vertex layout (L3)
  List<uint32_t> bin_words;         // A20x: its binning variant patched the same way (empty: the pipeline draws without bin data)
  uint32_t bin_first_cf = 0;        // the binning variant's first export EXEC (kTargetBinningCf)
  uint32_t bin_program_cntl = 0;    // SQ_PROGRAM_CNTL of the binning variant
  uint32_t program_cntl = 0;        // SQ_PROGRAM_CNTL
  uint32_t context_misc = 0;        // SQ_CONTEXT_MISC
  uint32_t stride = 0;
  bool fetches = false;             // the vertex program reads the vertex buffer
  uint64_t attribute_end = 0;       // bytes of a vertex the attributes reach
  uint32_t texture_count = 0;
  RasterState raster;
  DepthStencilState depth_stencil;  // the depth part applies when the pass has a depth image, the stencil part when it has a stencil plane
  BlendState blend;
  bool ps_kills = false;
};

// --- The device ----------------------------------------------------------------------------------------------------------------------------------

namespace {
uint32_t clamp_limit(uint32_t value, uint32_t largest) { return value == 0 || value > largest ? largest : value; }
}  // namespace

AdrenoA2xxGraphicsDevice::AdrenoA2xxGraphicsDevice(allocators::IAllocator& allocator, AdrenoA2xxGpu& gpu, const AdrenoA2xxShaderBackend& backend,
                                                   const GdLimits& limits)
    : allocator_(allocator), gpu_(gpu), backend_(backend), draw_ib_dwords_(clamp_limit(limits.draw_ib_dwords, kGdDrawIbDwords)),
      main_ib_dwords_(clamp_limit(limits.main_ib_dwords, kGdMainIbDwords)), texcoord_tiles_(clamp_limit(limits.texcoord_tiles, kGdTexcoordTiles)),
      programs_(allocator), bin_ib_dwords_(clamp_limit(limits.bin_ib_dwords, kGdBinIbDwords)),
      bin_vertices_(clamp_limit(limits.bin_vertices, kGdBinStreamBytes)), binning_(limits.binning), main_(allocator), draws_(allocator),
      resolve_(allocator), scratch_(allocator), tile_(allocator), bin_(allocator), bin_scratch_(allocator), bin_head_(allocator),
      bin_program_(allocator), bin_positions_(allocator), buffers_(allocator), images_(allocator), modules_(allocator), pipelines_(allocator),
      recorders_(allocator) {}

AdrenoA2xxGraphicsDevice::~AdrenoA2xxGraphicsDevice() {
  // The resources go before the device's own memory; every job finished inside its submit().
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  release_device_memory();
}

void AdrenoA2xxGraphicsDevice::release_device_memory() {
  release_mapped(bin_streams_, bin_streams_address_);
  release_mapped(dummy_, dummy_address_);
  release_mapped(streams_, stream_address_);
  release_mapped(helper_, helper_address_);
  dummy_address_ = stream_address_ = helper_address_ = bin_streams_address_ = 0;
}

bool AdrenoA2xxGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!gpu_.ready()) [[unlikely]] return false;
  chip_ = &gpu_.chip().info();
  if (!programs_.built() && programs_.build() != isa::ProgramError::None) [[unlikely]] return false;
  const bool reserved = main_.reserve(kGdMainIbDwords) && draws_.reserve(kGdDrawIbDwords) && resolve_.reserve(kGdResolveIbDwords) &&
                        scratch_.reserve(4096) && tile_.reserve(1024) && bin_scratch_.reserve(4096) && bin_head_.reserve(128) &&
                        bin_program_.reserve(kVsInstructions * kInstructionDwords);
  if (!reserved) [[unlikely]] return false;
  if (!allocate_mapped(kHelperBufferBytes, Access::ReadWrite, &helper_, &helper_address_) ||
      !allocate_mapped(kGdStreamBytes, Access::Read, &streams_, &stream_address_) ||
      !allocate_mapped(kLevelAlignBytes, Access::ReadWrite, &dummy_, &dummy_address_)) [[unlikely]] {
    release_device_memory();
    return false;
  }
  // A20x binning: one stream per pipe, written by the GPU's memory export and read by CP_DRAW_INDX_BIN.
  binning_ = binning_ && chip_->a20x;
  if (binning_ && !allocate_mapped(uint64_t{kBinMaxPipes} * kGdBinStreamBytes, Access::ReadWrite, &bin_streams_, &bin_streams_address_)) [[unlikely]] {
    release_device_memory();
    return false;
  }
  // The helper buffer's positions, texture coordinates and zero indices; the scissor dword is rewritten per tile by the CP.
  uint32_t helper[kHelperBufferDwords] = {};
  if (!helper_buffer_contents(ArrayView<uint32_t>(helper, kHelperBufferDwords), 0) ||
      !store_words(helper_.view(), 0, ArrayView<const uint32_t>(helper, kHelperBufferDwords))) [[unlikely]] {
    release_device_memory();
    return false;
  }
  helper_.clean();
  ready_ = true;
  return true;
}

bool AdrenoA2xxGraphicsDevice::allocate_mapped(uint64_t bytes, Access access, driver::DmaBuffer* memory, uint32_t* gpu_address) {
  *gpu_address = 0;
  if (bytes == 0 || bytes > kVaBytes) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};   // the MMU maps whole pages
  // Below 4 GiB: a page-table entry holds a 32-bit physical address (section 9).
  if (!memory->allocate(allocator_, rounded, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  if (gpu_.address_space().map(memory->bus(), memory->size(), access, gpu_address) != MapStatus::Done) [[unlikely]] {
    memory->release();
    *gpu_address = 0;
    return false;
  }
  return true;
}

void AdrenoA2xxGraphicsDevice::release_mapped(driver::DmaBuffer& memory, uint32_t gpu_address) {
  if (!memory.valid()) return;
  // submit() waits for its jobs: nothing of this device is in flight when a resource goes.
  if (gpu_address != 0) (void)gpu_.address_space().unmap(gpu_address);
  memory.release();
}

graphics::DeviceInfo AdrenoA2xxGraphicsDevice::info() const {
  graphics::DeviceInfo d{};
  d.name = "Qualcomm Adreno 2xx";
  d.kind = graphics::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdPushConstantBytes;
  d.features = graphics::kFeatureLines | graphics::kFeatureBlendState;
  d.blend_constant = true;
  d.limits.vertex_attributes = graphics::kMaxVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = 1;
  d.limits.vertex_buffers = 1;
  d.limits.stencil = true;
  return d;
}

uint32_t AdrenoA2xxGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AdrenoA2xxGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint32_t AdrenoA2xxGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AdrenoA2xxGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}

graphics::IBuffer* AdrenoA2xxGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  // Storage, stream-output and constant buffers belong to features this device does not offer.
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AdrenoA2xxGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AdrenoA2xxGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AdrenoA2xxGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AdrenoA2xxGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  AdrenoA2xxGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AdrenoA2xxGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AdrenoA2xxGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AdrenoA2xxGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_) [[unlikely]] return nullptr;
  if ((desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment) || !desc.tgsi) [[unlikely]] {
    shader_message_ = "only TGSI vertex and fragment shaders";
    return nullptr;
  }
  AdrenoA2xxGdShaderModule* module = modules_.emplace(allocator_, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (module->compile(backend_, *chip_, desc.tgsi) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = module->message();
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AdrenoA2xxGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AdrenoA2xxGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AdrenoA2xxGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const AdrenoA2xxGdShaderModule* vs = owned(modules_, desc.vertex_shader);
  const AdrenoA2xxGdShaderModule* ps = owned(modules_, desc.fragment_shader);
  if (!vs || !ps || vs->stage() != graphics::ShaderStage::Vertex ||
      ps->stage() != graphics::ShaderStage::Fragment) [[unlikely]]
    return nullptr;
  // What the device does not offer (other stages, targets, multisampling, stores, streams, the rasterizer and blend features of later feature
  // words) is refused rather than ignored.
  const bool other_stages = desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0;
  const bool stores = desc.vertex_stores || desc.fragment_stores || desc.geometry_stores || desc.tessellation_stores;
  const bool raster_features = desc.fill_mode != graphics::FillMode::Solid || desc.depth_bias.enabled() || desc.depth_bias_modes != 0 ||
                               !desc.depth_clip || desc.separate_back_stencil || desc.conservative || desc.forced_samples != 0 ||
                               desc.provoking_last || desc.separate_back_fill || desc.points.enable || desc.line_mode != graphics::LineMode::Aliased ||
                               desc.clip_distances != 0 || desc.cull_distances != 0;
  if (other_stages || stores || raster_features || desc.color_target_count != 1 || desc.multisample || desc.alpha_to_coverage ||
      desc.independent_blend || desc.logic_op_enable || desc.attribute_count > graphics::kMaxVertexAttributes || desc.texture_count > kGdTextureUnits)
      [[unlikely]]
    return nullptr;
  const gpu::ShaderMetadata& vmd = vs->metadata();
  const gpu::ShaderMetadata& pmd = ps->metadata();
  const uint32_t texture_mask = desc.texture_count >= 32 ? ~0u : (1u << desc.texture_count) - 1;
  if (vmd.samplers_used != 0 || (pmd.samplers_used & ~texture_mask) != 0) [[unlikely]] return nullptr;   // vertex textures are not offered
  // Flat inputs: no source says how SQ_INTERPOLATOR_CNTL.PARAM_SHADE selects flat shading (section 11), so they are refused, not interpolated.
  if (pmd.target[kTargetFlatInputs] != 0) [[unlikely]] return nullptr;
  const graphics::BlendState& b = desc.blend;
  if (b.custom && b.uses_dual_source()) [[unlikely]] return nullptr;

  // Every interpolated input of the pixel shader is exported by the vertex shader at the same link location.
  const uint32_t vs_parameters = vmd.target[kTargetParameters], ps_inputs = pmd.target[kTargetParameters];
  if (vs_parameters < 1 || vs_parameters > kMaxParameters || ps_inputs > kMaxParameters - 1 || ps_inputs > vs_parameters) [[unlikely]] return nullptr;
  for (uint32_t i = 0; i < pmd.input_count; ++i) {
    const uint16_t location = pmd.inputs[i].location;
    if (location == gpu::ShaderLink::kNoLocation) continue;
    bool found = false;
    for (uint32_t o = 0; o < vmd.output_count; ++o) found |= vmd.outputs[o].location == location;
    if (!found) [[unlikely]] return nullptr;
  }

  AdrenoA2xxGdPipeline* p = pipelines_.emplace(allocator_, *vs, *ps);
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&]() -> graphics::IPipeline* {
    (void)pipelines_.erase(p);
    return nullptr;
  };
  if (!p->vs_words.append(vs->words())) [[unlikely]] return refuse();
  p->program_cntl = reg::kSqProgramCntl_VsRegs.place(vmd.target[kTargetRegsField]) | reg::kSqProgramCntl_PsRegs.place(pmd.target[kTargetRegsField]) |
                    reg::kSqProgramCntl_VsResource.place(1) | reg::kSqProgramCntl_PsResource.place(1) |
                    reg::kSqProgramCntl_VsExportCount.place(vs_parameters - 1) | reg::kSqProgramCntl_VsExportMode.place(vmd.target[kTargetExportMode]) |
                    reg::kSqProgramCntl_PsExportMode.place(2) | reg::kSqProgramCntl_ParamGen.place(pmd.target[kTargetParamGen] != 0 ? 1u : 0u);
  // The param input (gl_FragCoord, FACE) at R(ps_inputs) needs PARAM_GEN and SC_OUTPUT_SCREEN_XY (11 "Shaders and program state").
  p->context_misc = reg::kSqContextMisc_ScSampleCntl.place(reg::e::a2xx_sq_sample_cntl::kCentersOnly) | reg::kSqContextMisc_ParamGenPos.place(ps_inputs) |
                    reg::kSqContextMisc_ScOutputScreenXy.place(pmd.target[kTargetParamGen] != 0 ? 1u : 0u);

  // The vertex fetches: IN[i] reads the attribute at location i from the one vertex stream (slot 20, sub-slot 0) with the pipeline's stride.
  p->stride = desc.vertex_stride;
  bool bin_slots_ok = vs->bins() && p->bin_words.append(vs->bin_words());
  for (uint32_t i = 0; i < vmd.input_count && kTargetFetchSlot + i < gpu::ShaderMetadata::kTargetWords; ++i) {
    const uint32_t slot = vmd.target[kTargetFetchSlot + i];
    if (slot == kNoFetch) continue;
    const graphics::VertexAttribute* attribute = nullptr;
    for (uint32_t a = 0; a < desc.attribute_count; ++a)
      if (desc.attributes[a].location == i) attribute = &desc.attributes[a];
    if (!attribute || attribute->slot != 0 || attribute->per_instance) [[unlikely]] return refuse();
    const Optional<isa::VertexFetchFormat> fetch = attribute_fetch(attribute->format, desc.vertex_stride, attribute->offset);
    if (!fetch || !isa::patch_vertex_fetch(p->vs_words.view(), slot, fetch.value())) [[unlikely]] return refuse();
    if (bin_slots_ok) {
      const uint32_t bin_slot = vs->bin_metadata().target[kTargetFetchSlot + i];
      bin_slots_ok = bin_slot != kNoFetch && isa::patch_vertex_fetch(p->bin_words.view(), bin_slot, fetch.value());
    }
    p->fetches = true;
    const uint64_t end = uint64_t{attribute->offset} + graphics::vertex_format_bytes(attribute->format);
    p->attribute_end = end > p->attribute_end ? end : p->attribute_end;
  }
  p->texture_count = desc.texture_count;
  if (bin_slots_ok) {
    p->bin_first_cf = vs->bin_metadata().target[kTargetBinningCf];
    p->bin_program_cntl = bin_program_cntl(vs->bin_metadata().target[kTargetRegsField]);
  } else {
    p->bin_words.clear();
  }

  RasterState& r = p->raster;
  r.cull_front = desc.cull_mode == graphics::CullMode::Front;
  r.cull_back = desc.cull_mode == graphics::CullMode::Back;
  r.front_clockwise = desc.front_face == graphics::FrontFace::Clockwise;   // FACE: 1 = clockwise is front, judged as the window is (y down)
  r.dx_clip_space = true;                                                  // clip-space z in [0, w]
  r.pixel_center_ogl = true;                                               // pixel centres at .5, as Vulkan's

  DepthStencilState& ds = p->depth_stencil;
  ds.depth_test = desc.depth_test;
  ds.depth_write = desc.depth_test && desc.depth_write;   // (no test means no write, as Vulkan's depthWriteEnable only acts with the test)
  ds.depth_func = static_cast<uint8_t>(static_cast<uint32_t>(desc.depth_compare) & 7);
  ds.stencil = desc.stencil.enable;
  ds.front = ds.back = stencil_face(desc.stencil);

  BlendState& blend = p->blend;
  if (b.custom) {
    blend.enable = b.enable;
    blend.color_src = kBlendFactors[static_cast<uint32_t>(b.src_color) % graphics::kBlendFactorCount];
    blend.color_dst = kBlendFactors[static_cast<uint32_t>(b.dst_color) % graphics::kBlendFactorCount];
    blend.alpha_src = kBlendFactors[static_cast<uint32_t>(b.src_alpha) % graphics::kBlendFactorCount];
    blend.alpha_dst = kBlendFactors[static_cast<uint32_t>(b.dst_alpha) % graphics::kBlendFactorCount];
    blend.color_op = kBlendOps[static_cast<uint32_t>(b.color_op) % 5];
    blend.alpha_op = kBlendOps[static_cast<uint32_t>(b.alpha_op) % 5];
    blend.color_mask = b.write_mask & 0xF;
    for (uint32_t c = 0; c < 4; ++c) blend.constant[c] = unorm8_of(bits_of(b.constant[c]));
  } else if (desc.alpha_blend) {
    blend.enable = true;
    blend.color_src = blend.alpha_src = bf::kFactorSrcAlpha;
    blend.color_dst = blend.alpha_dst = bf::kFactorOneMinusSrcAlpha;
  }
  p->ps_kills = pmd.discards;
  return p;
}
void AdrenoA2xxGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AdrenoA2xxGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AdrenoA2xxGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AdrenoA2xxGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AdrenoA2xxGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

// --- Submission ----------------------------------------------------------------------------------------------------------------------------------

namespace {
namespace dirty {
constexpr uint32_t kProgram = 1u << 0;     // the programs and SQ_PROGRAM_CNTL / SQ_CONTEXT_MISC / SQ_INTERPOLATOR_CNTL
constexpr uint32_t kState = 1u << 1;       // the fixed-function state with the viewport and scissor
constexpr uint32_t kConstants = 1u << 2;   // both stages' constant rows
constexpr uint32_t kTextures = 1u << 3;    // the texture fetch constants
constexpr uint32_t kAll = 0xF;
}  // namespace dirty
}  // namespace

struct AdrenoA2xxGraphicsDevice::PassState {
  // Bound by the recording.
  const AdrenoA2xxGdPipeline* pipeline = nullptr;
  AdrenoA2xxGdBuffer* vertex_buffer = nullptr;
  uint64_t vertex_offset = 0;
  AdrenoA2xxGdBuffer* index_buffer = nullptr;
  uint64_t index_offset = 0;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  ConstByteView constants;
  graphics::Viewport viewport;
  graphics::Rect2D scissor;
  bool has_scissor = false;
  PrimitiveTopology topology = PrimitiveTopology::TriangleList;
  struct Texture {
    AdrenoA2xxGdImage* image = nullptr;
    graphics::SamplerDesc sampler;
  } textures[kGdTextureUnits];
  // The pass.
  bool in_pass = false;
  AdrenoA2xxGdImage* color = nullptr;
  AdrenoA2xxGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  // The frame being built.
  GmemFrame frame;
  bool cleared = false;     // the draw IB starts with the pass's clears
  uint32_t draws = 0;       // draws in the draw IB
  uint32_t dirty = dirty::kAll;
  // A20x binning of the frame being built.
  bool binning = false;     // the frame bins (more than 2 tiles in at most 8 pipes) until it gives up
  PipePlan pipes;
  uint32_t bin_vertices = 0;                         // vertices of the binned draws so far (the next one's stream offset)
  const AdrenoA2xxGdPipeline* bin_pipeline = nullptr;   // the program the binning IB has loaded
  const AdrenoA2xxGdPipeline* bin_pending = nullptr;    // the program the draw being built loads into it
};

bool AdrenoA2xxGraphicsDevice::plan_frame(PassState& s, const graphics::RenderPassBegin* clears) {
  draws_.clear();
  bin_.clear();
  bin_positions_.clear();
  s.bin_vertices = 0;
  s.bin_pipeline = s.bin_pending = nullptr;
  s.draws = 0;
  s.cleared = false;
  s.dirty = dirty::kAll;
  GmemFrame& f = s.frame;
  f = GmemFrame();
  f.width = s.width;
  f.height = s.height;
  f.helper_address = helper_address_;
  // The colour surface: the pass's image, or for a depth-only pass the dummy page, which is neither restored nor stored (the GMEM colour half is
  // still drawn into, and nothing reads it).
  const Optional<GmemSurface> color = s.color ? color_surface(ColorFormat::B8G8R8A8, s.color->address(), s.color->pitch_pixels())
                                              : color_surface(ColorFormat::B8G8R8A8, dummy_address_, align_up(s.width, kSurfaceAlignBlocks));
  if (!color) [[unlikely]] return fail(GdFailure::StateRefused);
  f.color = color.value();
  f.color.restore = s.color != nullptr && !(clears && clears->clear_color);
  f.color.store = s.color != nullptr;
  if (s.depth) {
    const Optional<GmemSurface> depth = depth_surface(DepthFormat::D24S8, s.depth->address(), s.depth->pitch_pixels());
    if (!depth) [[unlikely]] return fail(GdFailure::StateRefused);
    f.depth = depth.value();
    // Restored unless the clear takes all of it: the depth, and the stencil when the image has a stencil plane (without one its bits hold nothing
    // and are cleared with the depth).
    f.depth.restore = !(clears && clears->clear_depth && (clears->clear_stencil || !s.depth->stencil()));
    f.depth.store = true;
  }
  // The A20x fast clear needs its 32 KiB alignment of the depth half in a frame that clears (section 11).
  const bool any_clear = clears && ((clears->clear_color && s.color) || (s.depth && (clears->clear_depth || (s.depth->stencil() && clears->clear_stencil))));
  const bool fast_clear_layout = chip_->a20x && any_clear;
  if (plan_bins(0, 0, s.width, s.height, kBpp, s.depth ? kBpp : 0, fast_clear_layout, chip_->gmem_bytes, f.plan) != BinError::None) [[unlikely]]
    return fail(GdFailure::BadPass);
  if (!gmem_frame_valid(f)) [[unlikely]] return fail(GdFailure::StateRefused);
  s.binning = binning_ && plan_pipes(f.plan, s.pipes);
  return true;
}

bool AdrenoA2xxGraphicsDevice::emit_clears(PassState& s, const graphics::RenderPassBegin& pass) {
  ClearRequest r;
  r.color = pass.clear_color && s.color;
  r.depth = pass.clear_depth && s.depth;
  // Without a stencil plane the stencil bits hold nothing: they are cleared with the depth (which lets the A20x fast clear take the 24/8 buffer).
  r.stencil = s.depth && (s.depth->stencil() ? pass.clear_stencil : r.depth);
  if (!r.color && !r.depth && !r.stencil) return true;
  const graphics::Vec4 c = pass.clear_color_value;
  const uint32_t rgba[4] = {clamp_unit(bits_of(c.x)), clamp_unit(bits_of(c.y)), clamp_unit(bits_of(c.z)), clamp_unit(bits_of(c.w))};
  const uint8_t bytes[4] = {unorm8_of(rgba[0]), unorm8_of(rgba[1]), unorm8_of(rgba[2]), unorm8_of(rgba[3])};
  r.color_rgba8 = uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
  for (uint32_t i = 0; i < 4; ++i) r.color_floats[i] = rgba[i];
  r.depth_bits = clamp_unit(bits_of(pass.clear_depth_value));
  r.stencil_value = pass.clear_stencil_value;
  r.depth_format = DepthFormat::D24S8;
  r.width = s.width;
  r.height = s.height;

  StreamWriter w(Generation::A2xx, draws_);
  const GmemFrame& f = s.frame;
  bool fast = false;
  if (chip_->a20x) {
    FastClearTile t;
    t.bin_w = f.plan.bin_w;
    t.bin_h = f.plan.bin_h;
    t.color_cpp = s.color ? kBpp : 0;
    t.depth_cpp = s.depth ? kBpp : 0;
    t.gmem = f.plan.gmem;
    t.surface_info = reg::kRbSurfaceInfo_SurfacePitch.place(f.plan.bin_w);
    t.color_info = gmem_color_info(f.color, 0, true);
    t.depth_info = gmem_depth_info(f);
    fast = fast_clear_usable(*chip_, r, t);
    // The colour as the B8G8R8A8 memory holds it (bytes B, G, R, A): GMEM is copied to memory unchanged by the resolve.
    const uint32_t packed = uint32_t{bytes[2]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[0]} << 16 | uint32_t{bytes[3]} << 24;
    if (fast) emit_fast_clear_a20x(w, *chip_, r, t, packed, programs_, helper_address_);
  }
  if (!fast) emit_clear(w, *chip_, r, programs_, helper_address_);
  if (!w.ok() || draws_.count() > draw_ib_dwords_) [[unlikely]] return fail(w.error() == adreno_cs::WriterError::OutOfMemory ? GdFailure::OutOfMemory : GdFailure::StateRefused);
  s.cleared = true;
  s.dirty = dirty::kAll;   // the clear loads the solid-colour program and state of its own
  return true;
}

bool AdrenoA2xxGraphicsDevice::emit_textures(StreamWriter& w, PassState& s) {
  const AdrenoA2xxGdPipeline& p = *s.pipeline;
  uint32_t words[kGdTextureUnits * kTextureConstantDwords] = {};
  const RenderTargetFormat rt = render_target_format(ColorFormat::B8G8R8A8);
  for (uint32_t unit = 0; unit < p.texture_count; ++unit) {
    const PassState::Texture& t = s.textures[unit];
    if (!t.image) [[unlikely]] return fail(GdFailure::TextureRefused);
    const AdrenoA2xxGdImage& image = *t.image;
    const graphics::SamplerDesc& sampler = t.sampler;
    // Comparison, anisotropy, custom borders, reductions and unnormalised coordinates belong to features this device does not offer.
    if (sampler.max_anisotropy > 1 || sampler.custom_border || sampler.reduction != graphics::SamplerReduction::Weighted || sampler.unnormalized)
        [[unlikely]]
      return fail(GdFailure::TextureRefused);
    const Optional<uint8_t> clamp_u = clamp_of(sampler.address_u), clamp_v = clamp_of(sampler.address_v);
    if (!clamp_u || !clamp_v) [[unlikely]] return fail(GdFailure::TextureRefused);
    TextureConstant c;
    c.kind = SurfaceKind::Texture2d;
    c.width = image.extent().width;
    c.height = image.extent().height;
    c.pitch_field = image.layout().texture_pitch_field();
    c.base_address = image.address() + image.layout().level[0].offset;
    c.format.format = rt.fetch;
    c.format.sign = rt.sign;
    c.format.bytes = kBpp;
    c.format.channels = 4;
    color_format_swizzle(ColorFormat::B8G8R8A8, c.swizzle);
    c.clamp_x = clamp_u.value();
    c.clamp_y = c.clamp_z = clamp_v.value();
    namespace tf = reg::e::sq_tex_filter;
    c.min_filter = static_cast<uint8_t>(sampler.filter == graphics::Filter::Linear ? tf::kSqTexFilterBilinear : tf::kSqTexFilterPoint);
    c.mag_filter = static_cast<uint8_t>(graphics::magnification_filter(sampler) == graphics::Filter::Linear ? tf::kSqTexFilterBilinear : tf::kSqTexFilterPoint);
    const uint32_t levels = image.mip_levels();
    if (sampler.mip_filter == graphics::MipFilter::None || levels == 1) {
      c.mip_filter = static_cast<uint8_t>(tf::kSqTexFilterBasemap);
    } else {
      c.mip_filter = static_cast<uint8_t>(sampler.mip_filter == graphics::MipFilter::Linear ? tf::kSqTexFilterBilinear : tf::kSqTexFilterPoint);
      // The level range (whole levels of the clamps) and the bias in 1/32 (signed, 10 bits).
      const int32_t last = static_cast<int32_t>(levels - 1);
      int32_t min_level = fixed_of(bits_of(sampler.min_lod), sf::Rounding::TowardZero, 0);
      int32_t max_level = fixed_of(bits_of(sampler.max_lod), sf::Rounding::TowardZero, 0);
      min_level = min_level < 0 ? 0 : min_level > last ? last : min_level;
      max_level = max_level < min_level ? min_level : max_level > last ? last : max_level;
      c.mip_min_level = static_cast<uint8_t>(min_level);
      c.mip_max_level = static_cast<uint8_t>(max_level);
      const int32_t bias = fixed_of(bits_of(sampler.lod_bias), sf::Rounding::NearestEven, 5);
      c.lod_bias = bias < -512 ? -512 : bias > 511 ? 511 : bias;
      c.mip_address = image.address() + image.layout().level[1].offset;
    }
    if (!texture_constant(c, ArrayView<uint32_t>(words + unit * kTextureConstantDwords, kTextureConstantDwords))) [[unlikely]]
      return fail(GdFailure::TextureRefused);
  }
  if (p.texture_count != 0) emit_texture_constants(w, 0, ArrayView<const uint32_t>(words, p.texture_count * kTextureConstantDwords));
  return true;
}

// The viewport (the whole pass when none was set): scale (w/2, h/2, max - min), offset (x + w/2, y + h/2, min).
ViewportState viewport_of(const graphics::Viewport& v, uint32_t width, uint32_t height) {
  uint32_t vx = kFloatZero, vy = kFloatZero, vw = float_bits_of_uint(width), vh = float_bits_of_uint(height), zmin = kFloatZero, zmax = kFloatOne;
  if (!(bits_of(v.width) == 0 && bits_of(v.height) == 0)) {
    vx = bits_of(v.x), vy = bits_of(v.y), vw = bits_of(v.width), vh = bits_of(v.height);
    zmin = bits_of(v.min_depth), zmax = bits_of(v.max_depth);
  }
  ViewportState out;
  out.scale[0] = f_mul(vw, kFloatHalf);
  out.scale[1] = f_mul(vh, kFloatHalf);
  out.scale[2] = f_sub(zmax, zmin);
  out.offset[0] = f_add(vx, out.scale[0]);
  out.offset[1] = f_add(vy, out.scale[1]);
  out.offset[2] = zmin;
  return out;
}

bool AdrenoA2xxGraphicsDevice::stage_constants(const PassState& s, bool vertex, ArrayView<uint32_t> values, uint64_t& rows) const {
  // CONST components from the push constants (0 past what was pushed), the literal rows, 0 for the reserved rows (never written from here).
  const AdrenoA2xxGdPipeline& p = *s.pipeline;
  const ArrayView<const gpu::ShaderUniform> uniforms = vertex ? p.vs_.uniforms() : p.ps_.uniforms();
  rows = uniforms.size() / 4;
  if (uniforms.size() % 4 != 0 || uniforms.size() > values.size()) [[unlikely]] return false;
  for (uint64_t i = 0; i < uniforms.size(); ++i) {
    const gpu::ShaderUniform& u = uniforms[i];
    uint32_t value = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const uint64_t at = uint64_t{u.index} * 16 + uint64_t{u.component} * 4;
      value = at + 4 <= s.constants.size() ? read_le32(s.constants, at) : 0;
    } else if (u.kind == gpu::ShaderUniform::Kind::Target) {
      value = 0;
    }
    values[i] = value;
  }
  return true;
}

bool AdrenoA2xxGraphicsDevice::emit_bin_entry(PassState& s, const DrawCall& draw, const VertexBuffer* stream) {
  // One binned draw in the binning IB (11 "A20x hardware binning" step 5): the binning program when it changes, the VS constants, C65/C66, the
  // blend control and colour mask, FACE_KILL, C64 = the frame's binned vertices so far, the vertex stream and the draw.
  const AdrenoA2xxGdPipeline& p = *s.pipeline;
  bin_scratch_.clear();
  StreamWriter b(Generation::A2xx, bin_scratch_);
  s.bin_pending = s.bin_pipeline;
  if (s.bin_pipeline != &p) {
    bin_program_.clear();
    if (!bin_program_.append(ArrayView<const uint32_t>(p.bin_words.view()))) [[unlikely]] return fail(GdFailure::OutOfMemory);
    if (!patch_binning_pipes(bin_program_.view(), p.bin_first_cf, s.pipes.pipes())) [[unlikely]] return fail(GdFailure::StateRefused);
    im_load_immediate(b, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(bin_program_.view()));
    set_context_register(b, reg::kSqProgramCntl, p.bin_program_cntl);
    set_context_register(b, reg::kSqContextMisc, p.context_misc);
    s.bin_pending = &p;
  }
  uint32_t values[kShaderRows * 4];
  uint64_t rows = 0;
  if (!stage_constants(s, true, ArrayView<uint32_t>(values), rows) || rows > kReservedRowFirst) [[unlikely]] return fail(GdFailure::StateRefused);
  if (rows != 0) emit_shader_constants(b, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(values, rows * 4));
  const ViewportState v = viewport_of(s.viewport, s.width, s.height);
  const uint32_t viewport_rows[8] = {v.offset[0], v.offset[1], v.offset[2], kFloatZero, v.scale[0], v.scale[1], v.scale[2], kFloatZero};
  emit_shader_constants(b, ShaderStage::Vertex, kBinningTranslateRow, ArrayView<const uint32_t>(viewport_rows));
  set_context_register(b, reg::kRbBlendControl, blend_control(p.blend));
  set_context_register(b, reg::kRbColorMask, p.blend.color_mask);
  set_context_register(b, reg::kPaSuScModeCntl, bin_mode_control());
  emit_bin_vertex_offset(b, s.bin_vertices);
  if (stream) emit_vertex_buffers(b, ArrayView<const VertexBuffer>(stream, 1));
  emit_draw(b, *chip_, draw);
  if (!b.ok()) [[unlikely]] return b.error() == adreno_cs::WriterError::OutOfMemory ? fail(GdFailure::OutOfMemory) : fail(GdFailure::StateRefused);
  return true;
}

bool AdrenoA2xxGraphicsDevice::emit_draw_states(StreamWriter& w, PassState& s, const RecordedCommand& c, bool indexed, uint32_t& bin_at) {
  bin_at = UINT32_MAX;
  const AdrenoA2xxGdPipeline& p = *s.pipeline;
  auto refused = [this](uint32_t line = __builtin_LINE()) { return fail(GdFailure::StateRefused, line); };

  if (s.dirty & dirty::kProgram) {
    im_load_immediate(w, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(p.vs_words.view()));
    im_load_immediate(w, ShaderStage::Pixel, 0, p.ps_.words());
    set_context_register(w, reg::kSqProgramCntl, p.program_cntl);
    set_context_register(w, reg::kSqContextMisc, p.context_misc);
    set_context_register(w, reg::kSqInterpolatorCntl, 0xFFFFFFFFu);   // as Mesa writes it (flat inputs are refused)
  }

  if (s.dirty & dirty::kState) {
    DrawState d;
    d.viewport = viewport_of(s.viewport, s.width, s.height);
    d.scissor = pass_scissor(s.has_scissor, s.scissor, s.width, s.height);
    d.raster = p.raster;
    if (s.depth) {
      d.depth_stencil = p.depth_stencil;
      d.depth_stencil.stencil = p.depth_stencil.stencil && s.depth->stencil();   // (without a stencil plane the test passes: no stencil test)
    }
    d.blend = p.blend;
    d.ps_kills = p.ps_kills;
    if (!draw_state_valid(d)) [[unlikely]] return refused();
    emit_draw_state(w, d);
  }

  if (s.dirty & dirty::kConstants) {
    // Both stages' constant rows; the reserved rows 64-66 (the viewport the draw state writes, the tile offset the tile setup writes) are left alone.
    for (uint32_t stage = 0; stage < 2; ++stage) {
      uint32_t values[kShaderRows * 4];
      uint64_t rows = 0;
      if (!stage_constants(s, stage == 0, ArrayView<uint32_t>(values), rows)) [[unlikely]] return refused();
      const ShaderStage which = stage == 0 ? ShaderStage::Vertex : ShaderStage::Pixel;
      const uint64_t low = rows < kReservedRowFirst ? rows : kReservedRowFirst;
      if (low != 0) emit_shader_constants(w, which, 0, ArrayView<const uint32_t>(values, low * 4));
      constexpr uint64_t kHigh = kReservedRowFirst + kReservedRows;
      if (rows > kHigh) emit_shader_constants(w, which, kHigh, ArrayView<const uint32_t>(values + kHigh * 4, (rows - kHigh) * 4));
    }
  }

  if ((s.dirty & dirty::kTextures) && p.texture_count != 0) {
    if (!emit_textures(w, s)) [[unlikely]] return false;
  }

  // The vertex stream (every draw: a base vertex moves its address).
  DrawCall draw;
  VertexBuffer stream;
  bool has_stream = false;
  if (p.fetches) {
    uint64_t address = uint64_t{s.vertex_buffer->address()} + s.vertex_offset;
    if (indexed && c.vertex_offset != 0) {
      // A base vertex is the stream's start moved by vertex_offset x stride: the indices stay as they are (VGT_INDX_OFFSET is 0 for indexed draws,
      // section 11). The moved start must lie in the buffer and keep the 4-byte alignment of the fetch constant.
      const int64_t moved = static_cast<int64_t>(address) + int64_t{c.vertex_offset} * int64_t{p.stride};
      if (moved < int64_t{s.vertex_buffer->address()} || moved >= static_cast<int64_t>(uint64_t{s.vertex_buffer->address()} + s.vertex_buffer->mapped_bytes()))
          [[unlikely]]
        return fail(GdFailure::Unsupported);
      address = static_cast<uint64_t>(moved);
    }
    const uint64_t end = uint64_t{s.vertex_buffer->address()} + s.vertex_buffer->mapped_bytes();
    stream.address = static_cast<uint32_t>(address);
    const uint64_t reach = (end - address) & ~uint64_t{3};
    stream.size_bytes = static_cast<uint32_t>(reach < kMaxVertexBufferBytes - 4 ? reach : kMaxVertexBufferBytes - 4);
    if (address % 4 != 0 || end - address < 4) [[unlikely]] return fail(GdFailure::BadDraw);
    emit_vertex_buffers(w, ArrayView<const VertexBuffer>(&stream, 1));
    has_stream = true;
  }
  switch (s.topology) {
    case PrimitiveTopology::TriangleList: draw.prim = Primitive::TriList; break;
    case PrimitiveTopology::LineList: draw.prim = Primitive::LineList; break;
    case PrimitiveTopology::PointList: draw.prim = Primitive::PointListPsize; break;   // (the primitive Mesa draws points with)
    default: return fail(GdFailure::Unsupported);
  }
  draw.count = c.count;
  if (indexed) {
    draw.source = IndexSource::Dma;
    draw.index_size = s.index_type == graphics::IndexType::Uint16 ? IndexSize::Bits16 : IndexSize::Bits32;
    draw.index_address = static_cast<uint32_t>(uint64_t{s.index_buffer->address()} + s.index_offset);
    draw.first = c.first;
    draw.dummy_indices_address = helper_address_ + kHelperIndicesOffset;
  } else {
    draw.source = IndexSource::AutoIndex;
    draw.first = c.first;
  }
  if (!draw_call_valid(*chip_, draw)) [[unlikely]] return fail(GdFailure::BadDraw);
  // A20x binning: a draw that can read bin data, of a pipeline with a binning variant, while the frame's streams have room for its vertices.
  draw.dummy_indices_address = helper_address_ + kHelperIndicesOffset;
  const bool binned = s.binning && !p.bin_words.empty() && draw_bins(*chip_, draw) && draw.count <= bin_vertices_ - s.bin_vertices;
  if (binned) {
    if (!emit_bin_entry(s, draw, has_stream ? &stream : nullptr)) [[unlikely]] return false;
    bin_at = emit_bin_draw(w, *chip_, draw, s.bin_vertices);
  } else {
    emit_draw(w, *chip_, draw);
  }
  if (!w.ok()) [[unlikely]] return w.error() == adreno_cs::WriterError::OutOfMemory ? fail(GdFailure::OutOfMemory) : refused();
  return true;
}

bool AdrenoA2xxGraphicsDevice::draw(PassState& s, const RecordedCommand& c) {
  if (!s.in_pass || !s.pipeline) [[unlikely]] return fail(GdFailure::BadDraw);
  const AdrenoA2xxGdPipeline& p = *s.pipeline;
  const bool indexed = c.type == RecordedCommandType::DrawIndexed;
  if ((p.fetches && !s.vertex_buffer) || (indexed && !s.index_buffer)) [[unlikely]] return fail(GdFailure::BadDraw);
  // Instancing is not offered (the vertex shader cannot read an instance number): more than one instance, or a first instance other than 0, is
  // refused rather than drawn once. Nothing is drawn for no vertices or no instance.
  if (c.instance_count > 1 || c.first_instance != 0) [[unlikely]] return fail(GdFailure::Unsupported);
  if (c.count == 0 || c.instance_count == 0) return true;
  if (indexed) {
    // The indices read lie in the index buffer (the vertices they name are the caller's to check: no robust access is offered).
    const uint64_t size = s.index_type == graphics::IndexType::Uint16 ? 2 : 4;
    const uint64_t end = s.index_offset + (uint64_t{c.first} + c.count) * size;
    if (s.index_offset % size != 0 || end > s.index_buffer->size()) [[unlikely]] return fail(GdFailure::BadDraw);
  } else if (p.fetches) {
    // The vertices read lie in the vertex buffer.
    const uint64_t bytes = s.vertex_buffer->size();
    const uint64_t last = uint64_t{c.first} + c.count - 1;
    if (s.vertex_offset > bytes || p.attribute_end > bytes - s.vertex_offset ||
        (p.stride != 0 && last > (bytes - s.vertex_offset - p.attribute_end) / p.stride)) [[unlikely]]
      return fail(GdFailure::BadDraw);
  }
  const ScissorRect visible = pass_scissor(s.has_scissor, s.scissor, s.width, s.height);
  if (visible.x1 == visible.x0 || visible.y1 == visible.y0) return true;   // a scissor outside the pass draws nothing

  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    scratch_.clear();
    StreamWriter w(Generation::A2xx, scratch_);
    uint32_t bin_at = UINT32_MAX;
    if (!emit_draw_states(w, s, c, indexed, bin_at)) [[unlikely]] return false;
    if (scratch_.count() <= draw_ib_dwords_ - draws_.count()) {
      if (bin_at != UINT32_MAX) {
        // The draw reads bin data: its CP_DRAW_INDX_BIN is remembered (for the rewrite when the frame does not bin) and its binning entry kept;
        // a binning IB that is full ends binning for this frame.
        if (!bin_positions_.push_back(static_cast<uint32_t>(draws_.count()) + bin_at)) [[unlikely]] return fail(GdFailure::OutOfMemory);
        if (bin_scratch_.count() <= bin_ib_dwords_ - bin_.count()) {
          if (!bin_.append(ArrayView<const uint32_t>(bin_scratch_.view()))) [[unlikely]] return fail(GdFailure::OutOfMemory);
          s.bin_pipeline = s.bin_pending;
        } else {
          s.binning = false;
        }
        s.bin_vertices += c.count;
      }
      if (!draws_.append(ArrayView<const uint32_t>(scratch_.view()))) [[unlikely]] return fail(GdFailure::OutOfMemory);
      ++s.draws;
      s.dirty = 0;
      return true;
    }
    // The draw IB is full: run the frame so far and go on in a new one (which restores the targets and emits every state again).
    if (s.draws == 0 && !s.cleared) [[unlikely]] break;
    if (!run_frame(s, true)) [[unlikely]] return false;
  }
  return fail(GdFailure::StateRefused);   // one draw does not fit an empty draw IB
}

bool AdrenoA2xxGraphicsDevice::run_job(uint32_t main_dwords) {
  if (!store_words(streams_.view(), kGdMainOffset, ArrayView<const uint32_t>(main_.view().first(main_dwords)))) [[unlikely]]
    return fail(GdFailure::StateRefused);
  streams_.clean();
  const CommandBuffer buffer{stream_address_ + kGdMainOffset, main_dwords, BufferKind::Buffer};
  uint64_t fence = 0;
  if (gpu_.submit(ArrayView<const CommandBuffer>(&buffer, 1), false, &fence) != GpuError::None) [[unlikely]] return fail(GdFailure::SubmitRefused);
  ++jobs_;
  if (gpu_.wait(fence, kGdWaitUs) != driver::FenceStatus::Done) [[unlikely]] return fail(GdFailure::JobFailed);
  return true;
}

bool AdrenoA2xxGraphicsDevice::run_frame(PassState& s, bool more) {
  if (s.draws != 0 || s.cleared) {
    const GmemFrame& f = s.frame;
    // The resolve IB and the draw IB, written once for every tile and job of the frame.
    resolve_.clear();
    {
      StreamWriter w(Generation::A2xx, resolve_);
      emit_gmem2mem(w, *chip_, f, programs_);
      if (!w.ok() || resolve_.count() > kGdResolveIbDwords) [[unlikely]] return fail(GdFailure::StateRefused);
    }
    // A20x binning: the binning IB (the frame's stream and mapping constants, then the entries), or, for a frame that does not bin after all, every
    // CP_DRAW_INDX_BIN rewritten into CP_DRAW_INDX.
    const bool binned = s.binning && !bin_positions_.empty();
    uint32_t bin_dwords = 0;
    if (binned) {
      uint32_t addresses[kBinMaxPipes] = {};
      for (uint32_t i = 0; i < s.pipes.pipes(); ++i) addresses[i] = bin_streams_address_ + i * kGdBinStreamBytes;
      bin_head_.clear();
      StreamWriter w(Generation::A2xx, bin_head_);
      emit_bin_frame_constants(w, f.plan, s.pipes, ArrayView<const uint32_t>(addresses).first(s.pipes.pipes()), bin_stream_bytes(s.bin_vertices));
      if (!w.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
      bin_dwords = static_cast<uint32_t>(bin_head_.count() + bin_.count());
      if (!store_words(streams_.view(), kGdBinOffset, ArrayView<const uint32_t>(bin_head_.view())) ||
          !store_words(streams_.view(), kGdBinOffset + uint64_t{bin_head_.count()} * 4, ArrayView<const uint32_t>(bin_.view())) ||
          bin_dwords > kGdBinIbDwords) [[unlikely]]
        return fail(GdFailure::StateRefused);
    } else {
      for (const uint32_t at : bin_positions_)
        if (!rewrite_bin_draw(draws_.view(), at)) [[unlikely]] return fail(GdFailure::StateRefused);
    }
    if (!store_words(streams_.view(), kGdDrawOffset, ArrayView<const uint32_t>(draws_.view())) ||
        !store_words(streams_.view(), kGdResolveOffset, ArrayView<const uint32_t>(resolve_.view()))) [[unlikely]]
      return fail(GdFailure::StateRefused);
    TileStreams streams;
    streams.draws_address = draws_.count() != 0 ? stream_address_ + kGdDrawOffset : 0;
    streams.draws_dwords = static_cast<uint32_t>(draws_.count());
    streams.resolve_address = resolve_.count() != 0 ? stream_address_ + kGdResolveOffset : 0;
    streams.resolve_dwords = static_cast<uint32_t>(resolve_.count());
    const bool restores = frame_needs_restore(f);

    // A job: the restore sequence (7) and the frame state, in the frame's first job the binning pass, then tiles until the main IB or the
    // texture-coordinate area is full.
    bool first_job = true;
    auto start_job = [&]() -> bool {
      main_.clear();
      StreamWriter w(Generation::A2xx, main_);
      emit_restore_state(w, *chip_);
      emit_gmem_frame_state(w, f);
      if (binned && first_job) emit_bin_pass(w, stream_address_ + kGdBinOffset, bin_dwords);
      first_job = false;
      return w.ok();
    };
    if (!start_job()) [[unlikely]] return fail(GdFailure::StateRefused);
    uint32_t in_job = 0;
    const uint32_t tiles = f.plan.tiles();
    for (uint32_t i = 0; i < tiles; ++i) {
      const Optional<Tile> t = tile(f.plan, i);
      if (!t) [[unlikely]] return fail(GdFailure::StateRefused);
      for (uint32_t attempt = 0; attempt < 2; ++attempt) {
        if (in_job == texcoord_tiles_) {
          if (!run_job(static_cast<uint32_t>(main_.count())) || !start_job()) [[unlikely]] return fail(GdFailure::StateRefused);
          in_job = 0;
        }
        if (restores) {
          uint32_t texcoords[6] = {};
          const uint32_t at = kGdTexcoordOffset + in_job * kHelperTexcoordsBytes;
          if (!restore_texcoords(f, t.value(), texcoords) || !store_words(streams_.view(), at, ArrayView<const uint32_t>(texcoords, 6))) [[unlikely]]
            return fail(GdFailure::StateRefused);
          streams.texcoord_address = stream_address_ + at;
        }
        streams.bin_stream_address = binned ? bin_streams_address_ + tile_pipe(s.pipes, t.value()) * kGdBinStreamBytes : 0;
        tile_.clear();
        StreamWriter w(Generation::A2xx, tile_);
        emit_tile(w, *chip_, f, t.value(), streams, programs_);
        if (!w.ok()) [[unlikely]] return fail(GdFailure::StateRefused);
        if (tile_.count() <= main_ib_dwords_ - main_.count()) break;
        // The main IB is full: run it, and put the tile first in the next job.
        if (attempt == 1 || in_job == 0) [[unlikely]] return fail(GdFailure::StateRefused);
        if (!run_job(static_cast<uint32_t>(main_.count())) || !start_job()) [[unlikely]] return fail(GdFailure::StateRefused);
        in_job = 0;
      }
      if (!main_.append(ArrayView<const uint32_t>(tile_.view()))) [[unlikely]] return fail(GdFailure::OutOfMemory);
      ++in_job;
    }
    if (!run_job(static_cast<uint32_t>(main_.count()))) [[unlikely]] return false;
    ++frames_;
    frames_binned_ += binned;
  }
  if (!more) return true;
  return plan_frame(s, nullptr);
}

bool AdrenoA2xxGraphicsDevice::begin_pass(PassState& s, const graphics::RenderPassBegin& pass) {
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  AdrenoA2xxGdImage* color = owned(images_, pass.color);
  AdrenoA2xxGdImage* depth = owned(images_, pass.depth);
  if ((pass.color && (!color || color->depth() || !(color->usage() & graphics::kImageColorAttachment))) || (pass.depth && (!depth || !depth->depth())) || (!color && !depth) || pass.extra_colors[0] != nullptr) [[unlikely]]
    return fail(GdFailure::BadPass);
  // Layers and levels other than the first belong to features this device does not offer.
  for (uint32_t n = 0; n <= graphics::kMaxColorTargets; ++n)
    if (pass.first_layer[n] != 0 || pass.layer_count[n] != 1 || pass.level[n] != 0) [[unlikely]] return fail(GdFailure::BadPass);
  const graphics::Extent2D size = color ? color->extent() : depth->extent();
  if (color && depth && (depth->extent().width != size.width || depth->extent().height != size.height)) [[unlikely]] return fail(GdFailure::BadPass);
  // A texture bound in the pass must not be one of its targets.
  for (const PassState::Texture& t : s.textures)
    if (t.image && (t.image == color || t.image == depth)) [[unlikely]] return fail(GdFailure::BadPass);
  s.in_pass = true;
  s.color = color;
  s.depth = depth;
  s.width = size.width;
  s.height = size.height;
  if (!plan_frame(s, &pass)) [[unlikely]] return false;
  return emit_clears(s, pass);
}

bool AdrenoA2xxGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  AdrenoA2xxGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || !recorder || !recorder->end()) [[unlikely]] return fail(GdFailure::NotRecorded);
  PassState s;
  const ConstByteView constants = recorder->constants();
  for (const RecordedCommand c : recorder->commands()) {
    switch (c.type) {
      case RecordedCommandType::BeginRenderPass:
        if (!begin_pass(s, c.pass)) [[unlikely]] return false;
        break;
      case RecordedCommandType::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!run_frame(s, false)) [[unlikely]] return false;
        s.in_pass = false;
        s.color = s.depth = nullptr;
        break;
      case RecordedCommandType::BindPipeline: {
        const AdrenoA2xxGdPipeline* p = owned(pipelines_, c.pipeline);
        if (!p) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        s.dirty = dirty::kAll;
        break;
      }
      case RecordedCommandType::BindVertexBuffer: {
        AdrenoA2xxGdBuffer* b = owned(buffers_, c.buffer);
        if (c.unit != 0 || (c.buffer && !b)) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex_buffer = b;
        s.vertex_offset = c.offset;
        break;
      }
      case RecordedCommandType::BindIndexBuffer: {
        AdrenoA2xxGdBuffer* b = owned(buffers_, c.buffer);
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
        AdrenoA2xxGdImage* image = owned(images_, c.image);
        if (c.unit >= kGdTextureUnits || !image || !(image->usage() & graphics::kImageSampled)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        // A view is taken only when it is the whole image as a 2D texture (kFeature2MipmappedLayers is not offered).
        if (c.has_view && (c.texture_view.kind != graphics::TextureKind::Texture2D || c.texture_view.base_level != 0 ||
                           (c.texture_view.level_count != 0 && c.texture_view.level_count != image->mip_levels()) || c.texture_view.first_layer != 0 ||
                           c.texture_view.layer_count > 1)) [[unlikely]]
          return fail(GdFailure::TextureRefused);
        if (s.in_pass && (image == s.color || image == s.depth)) [[unlikely]] return fail(GdFailure::BadPass);
        s.textures[c.unit].image = image;
        s.textures[c.unit].sampler = c.sampler;
        s.dirty |= dirty::kTextures;
        break;
      }
      case RecordedCommandType::SetViewport:
        s.viewport = c.viewport;
        s.dirty |= dirty::kState;
        break;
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
      default:
        // Queries, compute, resolves, copies and the other optional commands: none of their feature bits is offered.
        return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // a pass that never ended was never run
  return true;
}

bool AdrenoA2xxGraphicsDevice::present(graphics::IImage* image) {
  AdrenoA2xxGdImage* i = owned(images_, image);
  if (!display_ || !i || !(i->usage() & graphics::kImagePresent) || i->depth()) [[unlikely]] return false;
  const graphics::Extent2D e = i->extent();
  List<uint32_t> pixels(allocator_);
  if (!pixels.resize(uint64_t{e.width} * e.height) || !i->read_pixels(pixels.view())) [[unlikely]] return false;
  display_->blit(0, 0, e.width, e.height, pixels.view().data(), e.width);
  display_->present();
  return true;
}

}  // namespace hardware::adreno_a2xx

#endif  // ADRENO_A2XX_GRAPHICS_DEVICE
