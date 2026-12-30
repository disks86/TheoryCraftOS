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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsDevice.hpp"

#if defined(AMD_R600_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600FetchShader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

namespace hardware::amd_r600 {

namespace g = graphics;
namespace sf = emulation::softfloat;
using gd::bits_of;

namespace {

constexpr uint64_t kPageBytes = 4096;
constexpr uint64_t kUploadReserve = 4096;            // more than one draw's constants (1 KiB at 256) or one clear's (rectangle, colour)
constexpr uint32_t kFloatExponent = 0x7F800000u;

bool colour_format_of(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }
// Infinity or NaN (all exponent bits set).
bool not_finite(uint32_t bits) { return (bits & kFloatExponent) == kFloatExponent; }
uint32_t f_from_uint(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_integer(sf::Format::F32, value, false, 0, env));
}

uint32_t load32(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}
void store32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}
// 0xAARRGGBB <-> the memory word of an R8G8B8A8 pixel (R in the low byte): red and blue change places, both ways.
uint32_t swap_red_blue(uint32_t w) { return (w & 0xFF00FF00u) | (w & 0xFFu) << 16 | (w >> 16 & 0xFFu); }

// The words of a GTT block (4 KiB aligned and a whole number of pages: AmdR600GdBackend::allocate), checked by cast().
ArrayView<uint32_t> words_of(ByteView bytes) { return bytes.cast<uint32_t>(); }

uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

const char* amd_r600_gd_failure_name(AmdR600GdFailure failure) {
  switch (failure) {
    case AmdR600GdFailure::None: return "none";
    case AmdR600GdFailure::NotRecorded: return "not a recorded command buffer of this device";
    case AmdR600GdFailure::BadPass: return "bad render pass";
    case AmdR600GdFailure::BadDraw: return "bad draw";
    case AmdR600GdFailure::StateRefused: return "state the registers or the command checker refused";
    case AmdR600GdFailure::TextureRefused: return "texture refused";
    case AmdR600GdFailure::Unsupported: return "unsupported command";
    case AmdR600GdFailure::OutOfMemory: return "out of memory";
    case AmdR600GdFailure::NotRunning: return "the GPU is not running";
    case AmdR600GdFailure::GpuFailed: return "the GPU did not finish";
  }
  return "?";
}

// --- Conversions ---------------------------------------------------------------------------------------------------------------

namespace gd {

bool blend_factor_code(g::BlendFactor factor, bool alpha, uint8_t* code) {
  // BLEND_* codes of CB_BLENDn_CONTROL (StateRegisters companion; the same layout as R600's CB_BLEND_CONTROL, 11.4).
  uint32_t c = 0;
  switch (factor) {
    case g::BlendFactor::Zero: c = st::kCbBlendControl_BlendZero; break;
    case g::BlendFactor::One: c = st::kCbBlendControl_BlendOne; break;
    case g::BlendFactor::SrcColor: c = st::kCbBlendControl_BlendSrcColor; break;
    case g::BlendFactor::InvSrcColor: c = st::kCbBlendControl_BlendOneMinusSrcColor; break;
    case g::BlendFactor::SrcAlpha: c = st::kCbBlendControl_BlendSrcAlpha; break;
    case g::BlendFactor::InvSrcAlpha: c = st::kCbBlendControl_BlendOneMinusSrcAlpha; break;
    case g::BlendFactor::DstColor: c = st::kCbBlendControl_BlendDstColor; break;
    case g::BlendFactor::InvDstColor: c = st::kCbBlendControl_BlendOneMinusDstColor; break;
    case g::BlendFactor::DstAlpha: c = st::kCbBlendControl_BlendDstAlpha; break;
    case g::BlendFactor::InvDstAlpha: c = st::kCbBlendControl_BlendOneMinusDstAlpha; break;
    case g::BlendFactor::SrcAlphaSaturate: c = st::kCbBlendControl_BlendSrcAlphaSaturate; break;
    case g::BlendFactor::ConstantColor: c = alpha ? st::kCbBlendControl_BlendConstAlpha : st::kCbBlendControl_BlendConstColor; break;
    case g::BlendFactor::InvConstantColor:
      c = alpha ? st::kCbBlendControl_BlendOneMinusConstAlpha : st::kCbBlendControl_BlendOneMinusConstColor;
      break;
    case g::BlendFactor::ConstantAlpha: c = st::kCbBlendControl_BlendConstAlpha; break;
    case g::BlendFactor::InvConstantAlpha: c = st::kCbBlendControl_BlendOneMinusConstAlpha; break;
    default: return false;   // the dual-source factors: the shader backend has no second colour output for target 0
  }
  *code = static_cast<uint8_t>(c);
  return true;
}

uint8_t blend_op_code(g::BlendOp op) {
  switch (op) {
    case g::BlendOp::Subtract: return st::kCbBlendControl_CombSrcMinusDst;
    case g::BlendOp::ReverseSubtract: return st::kCbBlendControl_CombDstMinusSrc;
    case g::BlendOp::Min: return st::kCbBlendControl_CombMinDstSrc;
    case g::BlendOp::Max: return st::kCbBlendControl_CombMaxDstSrc;
    default: return st::kCbBlendControl_CombDstPlusSrc;
  }
}

bool blend_of(const g::BlendState& b, AmdR600Blend* out) {
  AmdR600Blend r;
  r.enable = true;
  r.separate_alpha = true;
  r.colour_func = blend_op_code(b.color_op);
  r.alpha_func = blend_op_code(b.alpha_op);
  if (!blend_factor_code(b.src_color, false, &r.colour_src) || !blend_factor_code(b.dst_color, false, &r.colour_dst) ||
      !blend_factor_code(b.src_alpha, true, &r.alpha_src) || !blend_factor_code(b.dst_alpha, true, &r.alpha_dst)) [[unlikely]] {
    return false;
  }
  // 11.4: for min and max the factors must be ONE (the operation ignores them).
  const bool colour_minmax = b.color_op == g::BlendOp::Min || b.color_op == g::BlendOp::Max;
  const bool alpha_minmax = b.alpha_op == g::BlendOp::Min || b.alpha_op == g::BlendOp::Max;
  if (colour_minmax) r.colour_src = r.colour_dst = st::kCbBlendControl_BlendOne;
  if (alpha_minmax) r.alpha_src = r.alpha_dst = st::kCbBlendControl_BlendOne;
  *out = r;
  return true;
}

// FRAG_NEVER .. FRAG_ALWAYS (0..7) are numbered as CompareOp (Gallium's PIPE_FUNC_*).
uint8_t compare_code(g::CompareOp op) { return static_cast<uint8_t>(static_cast<uint32_t>(op) & 7u); }

uint8_t stencil_op_code(g::StencilOp op) {
  switch (op) {
    case g::StencilOp::Keep: return st::kDbDepthControl_StencilKeep;
    case g::StencilOp::Zero: return st::kDbDepthControl_StencilZero;
    case g::StencilOp::Replace: return st::kDbDepthControl_StencilReplace;
    case g::StencilOp::IncrementClamp: return st::kDbDepthControl_StencilIncr;
    case g::StencilOp::DecrementClamp: return st::kDbDepthControl_StencilDecr;
    case g::StencilOp::Invert: return st::kDbDepthControl_StencilInvert;
    case g::StencilOp::IncrementWrap: return st::kDbDepthControl_StencilIncrWrap;
    case g::StencilOp::DecrementWrap: return st::kDbDepthControl_StencilDecrWrap;
  }
  return st::kDbDepthControl_StencilKeep;
}

uint8_t address_mode_code(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return st::kSqTexSamplerWord0_0_SqTexWrap;
    case g::AddressMode::MirrorRepeat: return st::kSqTexSamplerWord0_0_SqTexMirror;
    case g::AddressMode::ClampToBorder: return st::kSqTexSamplerWord0_0_SqTexClampBorder;
    case g::AddressMode::MirrorOnce: return st::kSqTexSamplerWord0_0_SqTexMirrorOnceLastTexel;
    case g::AddressMode::ClampToEdge: return st::kSqTexSamplerWord0_0_SqTexClampLastTexel;
  }
  return st::kSqTexSamplerWord0_0_SqTexClampLastTexel;
}

AmdR600Sampler sampler_of(const g::SamplerDesc& s) {
  // What kFeature2SamplerState and the later features add (anisotropy, a custom border colour, reductions, unnormalized coordinates,
  // comparisons) is not offered, so those fields keep their defaults, as the interface says for a device without them.
  AmdR600Sampler r;
  r.wrap[0] = address_mode_code(s.address_u);
  r.wrap[1] = address_mode_code(s.address_v);
  r.wrap[2] = st::kSqTexSamplerWord0_0_SqTexClampLastTexel;
  r.min = s.filter == g::Filter::Linear ? st::kSqTexSamplerWord0_0_SqTexXyFilterBilinear : st::kSqTexSamplerWord0_0_SqTexXyFilterPoint;
  r.mag = g::magnification_filter(s) == g::Filter::Linear ? st::kSqTexSamplerWord0_0_SqTexXyFilterBilinear
                                                          : st::kSqTexSamplerWord0_0_SqTexXyFilterPoint;
  r.mip = static_cast<uint8_t>(s.mip_filter);   // MIP_FILTER none 0, point 1, linear 2 (11.7) in MipFilter's order
  r.max_aniso = 0;
  switch (s.border) {
    case g::BorderColor::OpaqueBlack: r.border = st::kSqTexSamplerWord0_0_SqTexBorderColorOpaqueBlack; break;
    case g::BorderColor::OpaqueWhite: r.border = st::kSqTexSamplerWord0_0_SqTexBorderColorOpaqueWhite; break;
    default: r.border = st::kSqTexSamplerWord0_0_SqTexBorderColorTransBlack; break;
  }
  r.compare_enable = false;
  r.array_target = false;
  // The LODs as floats; the builder turns them into the 6-fractional-bit fields (the images have one level, so they clamp nothing,
  // but they are what was asked).
  r.min_lod = bits_of(s.min_lod);
  r.max_lod = bits_of(s.max_lod);
  r.lod_bias = bits_of(s.lod_bias);
  return r;
}

bool primitive_code(g::PrimitiveTopology topology, uint32_t* code) {
  switch (topology) {
    case g::PrimitiveTopology::TriangleList: *code = kPrimTriList; return true;
    case g::PrimitiveTopology::LineList: *code = kPrimLineList; return true;
    case g::PrimitiveTopology::PointList: *code = kPrimPointList; return true;
    default: return false;   // patches and adjacency need stages these chips do not have or the device does not offer
  }
}

const char* vertex_format_name(g::VertexFormat format) {
  switch (format) {
    case g::VertexFormat::Float1: return "R32_FLOAT";
    case g::VertexFormat::Float2: return "R32G32_FLOAT";
    case g::VertexFormat::Float3: return "R32G32B32_FLOAT";
    case g::VertexFormat::Float4: return "R32G32B32A32_FLOAT";
    default: return nullptr;
  }
}

}  // namespace gd

// --- Resources ---------------------------------------------------------------------------------------------------------------

class AmdR600GdBuffer final : public g::IBuffer {
 public:
  AmdR600GdBuffer(AmdR600GdMemory* memory, uint64_t size, uint32_t usage) : memory_(memory), size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_->cpu.first(size_); }
  void unmap() override {}
  AmdR600GdMemory* memory() const { return memory_; }
  uint32_t usage() const { return usage_; }

 private:
  AmdR600GdMemory* memory_;
  uint64_t size_;
  uint32_t usage_;
};

class AmdR600GdImage final : public g::IImage {
 public:
  AmdR600GdImage(const g::ImageDesc& desc, AmdR600GdMemory* memory, const AmdR600SurfaceLayout& layout, AmdR600FormatId format,
                 AmdR600ArrayMode mode, uint8_t bpe)
      : desc_(desc), memory_(memory), layout_(layout), format_id_(format), mode_(mode), bpe_(bpe) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    if (!colour() || out.size() != pixels()) [[unlikely]] return false;
    const ConstByteView bytes(memory_->cpu);
    const uint64_t pitch = uint64_t{layout_.levels[0].pitch} * 4;
    const bool swap = desc_.format == g::Format::R8G8B8A8Unorm;
    uint64_t at = 0;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t w = load32(bytes, y * pitch + uint64_t{x} * 4);
        out[at++] = swap ? swap_red_blue(w) : w;
      }
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> in) override {
    if (!colour() || in.size() != pixels()) [[unlikely]] return false;
    const uint64_t pitch = uint64_t{layout_.levels[0].pitch} * 4;
    const bool swap = desc_.format == g::Format::R8G8B8A8Unorm;
    uint64_t at = 0;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t p = in[at++];
        store32(memory_->cpu, y * pitch + uint64_t{x} * 4, swap ? swap_red_blue(p) : p);
      }
    }
    return true;
  }
  bool colour() const { return colour_format_of(desc_.format); }
  bool has_stencil() const { return desc_.stencil; }
  uint64_t pixels() const { return uint64_t{desc_.extent.width} * desc_.extent.height; }
  const g::ImageDesc& desc() const { return desc_; }
  AmdR600GdMemory* memory() const { return memory_; }
  const AmdR600SurfaceLayout& layout() const { return layout_; }
  AmdR600FormatId format_id() const { return format_id_; }
  AmdR600ArrayMode mode() const { return mode_; }
  uint8_t bpe() const { return bpe_; }

 private:
  g::ImageDesc desc_;
  AmdR600GdMemory* memory_;
  AmdR600SurfaceLayout layout_;
  AmdR600FormatId format_id_;
  AmdR600ArrayMode mode_;
  uint8_t bpe_;
};

class AmdR600GdShader final : public g::IShaderModule {
 public:
  AmdR600GdShader(allocators::IAllocator& allocator, g::ShaderStage stage) : text_(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer& text() { return text_; }
  StringView source() const { return StringView(ConstByteView(text_.view())); }

 private:
  ByteBuffer text_;
  g::ShaderStage stage_;
};

class AmdR600GdPipeline final : public g::IPipeline {
 public:
  uint32_t constant_bytes() const override { return constant_rows() * 16; }
  uint32_t constant_rows() const { return vs.constant_rows > ps.constant_rows ? vs.constant_rows : ps.constant_rows; }

  AmdR600GdMemory* code = nullptr;
  uint64_t vs_offset = 0, ps_offset = 0;   // the fetch shader at 0
  AmdR600ProgramInfo fetch_info, vs_info, ps_info;
  gpu::ShaderMetadata vs, ps;
  uint32_t slots_used = 0;                 // vertex buffers the fetch shader reads (bit per slot)
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t color_targets = 1;
  g::GraphicsPipelineDesc desc;            // the rasterizer, depth, stencil and blend state as given
};

// --- The device --------------------------------------------------------------------------------------------------------------

namespace {

// The object of `hive` that `object` (an interface pointer a caller handed in) is, or null when it is none of them (another device's,
// a foreign implementation, freed). A downcast of a pointer that is not of the derived type is undefined, so the hive is asked by
// address instead: the reinterpret_cast only forms an address to compare (the pointer is never dereferenced), and the element comes
// back from the hive itself, typed. The interface is the only, non-virtual base, so it sits at offset 0 of the element; the upcast
// comparison makes sure of it.
template <typename T, typename Base>
T* owned(const Hive<T>& hive, const Base* object) {
  if (!object) return nullptr;
  ObjectCursor cursor;
  if (!hive.cursor_of(reinterpret_cast<const T*>(object), &cursor)) return nullptr;
  T* element = hive.element(cursor);
  return static_cast<const Base*>(element) == object ? element : nullptr;
}

}  // namespace

struct AmdR600GraphicsDevice::Pass {
  bool active = false;
  AmdR600GdImage* color[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AmdR600GdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  g::Format format = g::Format::Undefined;
};

struct AmdR600GraphicsDevice::Draw {
  const AmdR600GdPipeline* pipeline = nullptr;
  AmdR600GdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  AmdR600GdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  bool viewport_set = false;
  uint32_t viewport[6] = {};      // x, y, width, height, min depth, max depth (float bits)
  bool scissor_set = false;
  g::Rect2D scissor;
  AmdR600GdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  ConstByteView constants;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

AmdR600GraphicsDevice::AmdR600GraphicsDevice(allocators::IAllocator& allocator, AmdR600GdBackend& backend, uint32_t stream_dwords,
                                             uint64_t upload_bytes)
    : allocator_(allocator),
      backend_(backend),
      chip_(backend.chip()),
      tiling_(backend.tiling()),
      compiler_(backend.chip(), allocator),
      stream_dwords_(stream_dwords),
      upload_bytes_(upload_bytes),
      referenced_(allocator),
      relocations_(allocator),
      buffers_(allocator),
      images_(allocator),
      shaders_(allocator),
      pipelines_(allocator),
      recorders_(allocator) {
  (void)name_.append(StringView("AMD Radeon ("));
  (void)name_.append(StringView(chip_.family_name()));
  (void)name_.append(StringView(")"));
}

AmdR600GraphicsDevice::~AmdR600GraphicsDevice() { release(); }

void AmdR600GraphicsDevice::release() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) backend_.release(buffers_.element(cursor)->memory());
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) backend_.release(images_.element(cursor)->memory());
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) backend_.release(pipelines_.element(cursor)->code);
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  shaders_.clear();
  recorders_.clear();
  stream_ = UniquePointer<AmdR600CommandStream>();
  blitter_ = UniquePointer<AmdR600Blitter>();
  if (ib_) backend_.release(ib_);
  if (upload_) backend_.release(upload_);
  if (blit_code_) backend_.release(blit_code_);
  ib_ = upload_ = blit_code_ = nullptr;
  ready_ = false;
}

bool AmdR600GraphicsDevice::initialize() {
  if (ready_) return true;
  if (!tiling_.valid() || stream_dwords_ < kGdDrawReserve * 2 || upload_bytes_ < kUploadReserve * 2 || (upload_bytes_ & 3) != 0)
      [[unlikely]] {
    return false;
  }
  if (!find_format(StringView("B8G8R8A8_UNORM"), &bgra8_) || !find_format(StringView("R8G8B8A8_UNORM"), &rgba8_) ||
      !find_format(StringView("Z32_FLOAT"), &z32_) || !find_format(StringView("Z32_FLOAT_S8X24_UINT"), &z32s8_)) [[unlikely]] {
    return false;
  }
  // The blit programs (11.15) in a block of their own; the stream names it handle 0 (and the upload area handle 1) in every IB.
  List<uint32_t> image(allocator_);
  if (build_blit_shaders(chip_, allocator_, image, &blit_shaders_) != AmdR600AsmStatus::Ok || image.count() == 0) [[unlikely]] {
    return false;
  }
  blit_shaders_.place(0, 0);
  ib_ = backend_.allocate(uint64_t{stream_dwords_} * 4);
  upload_ = backend_.allocate(upload_bytes_);
  blit_code_ = backend_.allocate(image.count() * 4);
  blitter_ = UniquePointer<AmdR600Blitter>::make(allocator_, chip_, tiling_, blit_shaders_);
  if (!ib_ || !upload_ || !blit_code_ || !blitter_ || ib_->cpu.size() < uint64_t{stream_dwords_} * 4 || upload_->cpu.size() < upload_bytes_ ||
      !words_of(blit_code_->cpu).first(image.count()).copy_from(image.view())) [[unlikely]] {
    release();
    return false;
  }
  arena_.base = {1, 0};
  arena_.cpu = words_of(upload_->cpu.first(upload_bytes_));
  arena_.reset();
  ready_ = true;
  return true;
}

g::DeviceInfo AmdR600GraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = name_.c_str();
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdConstantBytes;
  d.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureAddressModes;
  // 11.4: PER_MRT_BLEND exists on every chip after R600; R600 itself has one CB_BLEND_CONTROL for all targets.
  if (!chip_.is(amd_radeon::Family::R600)) d.features |= g::kFeatureIndependentBlend;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColorTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  d.limits.stencil = true;
  d.blend_constant = true;
  return d;
}

AmdR600GdImage* AmdR600GraphicsDevice::own_image(g::IImage* image) {
  return owned(images_, image);
}
AmdR600GdBuffer* AmdR600GraphicsDevice::own_buffer(g::IBuffer* buffer) {
  return owned(buffers_, buffer);
}

const AmdR600GdMemory* AmdR600GraphicsDevice::memory_of(const g::IBuffer* buffer) const {
  const AmdR600GdBuffer* mine = owned(buffers_, buffer);
  return mine ? mine->memory() : nullptr;
}
const AmdR600GdMemory* AmdR600GraphicsDevice::memory_of(const g::IImage* image) const {
  const AmdR600GdImage* mine = owned(images_, image);
  return mine ? mine->memory() : nullptr;
}
const AmdR600GdMemory* AmdR600GraphicsDevice::code_of(const g::IPipeline* pipeline) const {
  const AmdR600GdPipeline* mine = owned(pipelines_, pipeline);
  return mine ? mine->code : nullptr;
}
const AmdR600SurfaceLayout* AmdR600GraphicsDevice::layout_of(const g::IImage* image) const {
  const AmdR600GdImage* mine = owned(images_, image);
  return mine ? &mine->layout() : nullptr;
}

g::IBuffer* AmdR600GraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex;
  if (!ready_ || size == 0 || (usage & ~kTaken) != 0 || size > kGdMaxBufferBytes) [[unlikely]] return nullptr;
  AmdR600GdMemory* memory = backend_.allocate(size);
  if (!memory) [[unlikely]] return nullptr;
  AmdR600GdBuffer* buffer = buffers_.emplace(memory, size, usage);
  if (!buffer) [[unlikely]] {
    backend_.release(memory);
    return nullptr;
  }
  return buffer;
}

void AmdR600GraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  AmdR600GdBuffer* mine = own_buffer(buffer);
  if (!mine) return;
  backend_.release(mine->memory());
  (void)buffers_.erase(mine);
}

g::IImage* AmdR600GraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const g::Extent2D e = desc.extent;
  if (e.width == 0 || e.height == 0 || e.width > kMaxSurfaceDimension || e.height > kMaxSurfaceDimension) [[unlikely]] return nullptr;
  if (desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D || desc.layers != 1 || desc.samples != 1 || desc.centre_samples)
      [[unlikely]] {
    return nullptr;
  }
  AmdR600SurfaceDesc s;
  s.kind = AmdR600SurfaceKind::Plain2D;
  s.width = e.width;
  s.height = e.height;
  AmdR600FormatId format = 0;
  if (colour_format_of(desc.format)) {
    constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImageSampled | g::kImagePresent;
    if (desc.stencil || desc.usage == 0 || (desc.usage & ~kColourUsage) != 0) [[unlikely]] return nullptr;
    s.mode = AmdR600ArrayMode::LinearAligned;   // the CPU reads and writes the rows
    s.block = AmdR600Block{1, 1, 4};
    format = desc.format == g::Format::B8G8R8A8Unorm ? bgra8_ : rgba8_;
  } else if (desc.format == g::Format::D32Float) {
    if (desc.usage != g::kImageDepthAttachment) [[unlikely]] return nullptr;   // sampled depth is not offered (limits.sampled_depth)
    s.mode = AmdR600ArrayMode::Tiled1DThin;    // a depth buffer is never linear (11.2)
    // Z32_FLOAT: one 4-byte element; Z32_FLOAT_S8X24_UINT (X24_8_32_FLOAT): the depth float, the stencil byte and 24 unused bits.
    s.block = AmdR600Block{1, 1, static_cast<uint8_t>(desc.stencil ? 8 : 4)};
    format = desc.stencil ? z32s8_ : z32_;
  } else {
    return nullptr;
  }
  AmdR600SurfaceLayout layout;
  if (surface_layout(s, tiling_, &layout) != AmdR600SurfaceStatus::Ok) [[unlikely]] return nullptr;
  if (layout.align.base > kPageBytes || layout.total_bytes == 0) [[unlikely]] return nullptr;   // the backend aligns to 4 KiB
  AmdR600GdMemory* memory = backend_.allocate(layout.total_bytes);
  if (!memory) [[unlikely]] return nullptr;
  memory->tiling = s.mode == AmdR600ArrayMode::Tiled1DThin ? kCsTilingMicro : 0;
  AmdR600GdImage* image = images_.emplace(desc, memory, layout, format, s.mode, s.block.bytes);
  if (!image) [[unlikely]] {
    backend_.release(memory);
    return nullptr;
  }
  return image;
}

void AmdR600GraphicsDevice::destroy_image(g::IImage* image) {
  AmdR600GdImage* mine = own_image(image);
  if (!mine) return;
  backend_.release(mine->memory());
  (void)images_.erase(mine);
}

g::IShaderModule* AmdR600GraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] {
    shader_message_ = "only vertex and fragment programs";
    return nullptr;
  }
  if (!desc.tgsi) [[unlikely]] {
    shader_message_ = "no TGSI text";
    return nullptr;
  }
  // The device-filled constant block (sampler comparisons, rasterizer values) and the features behind the other flags are not offered.
  if (desc.sampler_constants || desc.rasterizer_ordered || desc.writes_coverage || desc.sample_shading) [[unlikely]] {
    shader_message_ = "a shader feature this device does not offer";
    return nullptr;
  }
  AmdR600GdShader* shader = shaders_.emplace(allocator_, desc.stage);
  if (!shader) [[unlikely]] return nullptr;
  const StringView text(desc.tgsi);
  if (!shader->text().append(text.bytes())) [[unlikely]] {
    (void)shaders_.erase(shader);
    return nullptr;
  }
  // Compiled once here so that a program the backend refuses is refused at once (the pipeline compiles it again with its targets).
  gpu::ShaderBinary binary(allocator_);
  gpu::ShaderSource source;
  source.stage = desc.stage == g::ShaderStage::Fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = shader->source();
  if (compiler_.compile(source, gpu::ShaderOptions{}, binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = binary.message;
    (void)shaders_.erase(shader);
    return nullptr;
  }
  return shader;
}

void AmdR600GraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  AmdR600GdShader* mine = owned(shaders_, module);
  if (mine) (void)shaders_.erase(mine);
}

g::IPipeline* AmdR600GraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  const AmdR600GdShader* vs = owned(shaders_, desc.vertex_shader);
  const AmdR600GdShader* fs = owned(shaders_, desc.fragment_shader);
  if (!ready_ || !vs || !fs || vs->stage() != g::ShaderStage::Vertex ||
      fs->stage() != g::ShaderStage::Fragment) [[unlikely]] {
    return nullptr;
  }
  // What the device does not offer and that would change what the programs compute. The rasterizer fields of features it does not
  // advertise (kFeature2RasterizerState, kFeature2LogicOps, the kFeature3 ones, the depth bias) keep their defaults, as the interface
  // says, whatever the description holds.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count != 0 || desc.multisample ||
      desc.alpha_to_coverage || desc.clip_distances || desc.cull_distances || desc.vertex_stores || desc.fragment_stores ||
      desc.geometry_stores || desc.tessellation_stores) [[unlikely]] {
    shader_message_ = "a pipeline feature this device does not offer";
    return nullptr;
  }
  if (desc.color_target_count == 0 || desc.color_target_count > kGdColorTargets || desc.attribute_count > kGdVertexAttributes ||
      desc.texture_count > kGdTextureUnits || desc.varying_count > kGdVaryings) [[unlikely]] {
    return nullptr;
  }
  if (desc.independent_blend && chip_.is(amd_radeon::Family::R600)) [[unlikely]] {
    shader_message_ = "R600 has one blend state for all targets";
    return nullptr;
  }
  const uint32_t blend_states = desc.independent_blend ? desc.color_target_count : 1;
  for (uint32_t t = 0; t < blend_states; ++t) {
    const g::BlendState& b = t == 0 ? desc.blend : desc.target_blend[t - 1];
    AmdR600Blend unused;
    if (b.custom && b.enable && !gd::blend_of(b, &unused)) [[unlikely]] {
      shader_message_ = "dual-source blending is not offered";
      return nullptr;
    }
  }

  AmdR600GdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  auto refuse = [&](const char* message) -> g::IPipeline* {
    if (message) shader_message_ = message;
    if (p->code) backend_.release(p->code);
    (void)pipelines_.erase(p);
    return nullptr;
  };
  p->desc = desc;
  p->color_targets = desc.color_target_count;
  for (uint32_t s = 0; s < kGdVertexBuffers; ++s) {
    p->strides[s] = s == 0 ? desc.vertex_stride : desc.slot_strides[s];
    if (p->strides[s] > kGdMaxStride) [[unlikely]] return refuse("a vertex stride above 2047 bytes");
  }
  // The attributes by location (the vertex program's IN[i] is the attribute at location i).
  const g::VertexAttribute* by_location[kGdVertexAttributes] = {};
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers || a.per_instance || by_location[a.location] ||
        !gd::vertex_format_name(a.format) || a.offset > 0xFFFF) [[unlikely]] {
      return refuse("a vertex attribute this device does not take");
    }
    by_location[a.location] = &a;
  }

  // Both programs, the fragment one with the pipeline's target count.
  gpu::ShaderBinary vs_binary(allocator_), ps_binary(allocator_);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = vs->source();
  gpu::ShaderOptions options;
  if (compiler_.compile(source, options, vs_binary) != gpu::ShaderError::None) [[unlikely]] return refuse(vs_binary.message);
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = fs->source();
  options.color_targets = desc.color_target_count;
  if (compiler_.compile(source, options, ps_binary) != gpu::ShaderError::None) [[unlikely]] return refuse(ps_binary.message);
  const gpu::ShaderMetadata& vm = vs_binary.metadata;
  const gpu::ShaderMetadata& pm = ps_binary.metadata;
  // Every input the vertex program fetches needs an attribute; the samplers the fragment program reads are texture units; the vertex
  // program samples nothing (no VS textures are bound).
  uint32_t locations = 0;
  for (uint32_t l = 0; l < kGdVertexAttributes; ++l) locations |= by_location[l] ? 1u << l : 0u;
  if ((vm.attributes_used & ~locations) != 0 || vm.samplers_used != 0 || (pm.samplers_used >> kGdTextureUnits) != 0) [[unlikely]] {
    return refuse("a vertex input without an attribute, or a vertex program that samples");
  }
  if (pm.target[kR600TargetParameters] > kR600MaxParameters || vm.target[kR600TargetParameters] > kR600MaxParameters) [[unlikely]] {
    return refuse("too many parameters");
  }
  p->vs = vm;
  p->ps = pm;
  p->vs_info = amd_r600_program_info(vm);
  p->ps_info = amd_r600_program_info(pm);
  // 11.1: the programs must fit the chip's pools of the default split (no geometry shader).
  const AmdR600Pools& pools = pools_of(chip_);
  if (p->vs_info.num_gprs > pools.vs_gprs || p->ps_info.num_gprs > pools.ps_gprs) [[unlikely]] {
    return refuse("a program needs more GPRs than the chip's pool");
  }

  // The fetch shader: element i fills R(i + 1) for IN[i], up to the highest input the program reads. An input below that which is
  // declared but not read is fetched with a read attribute's format and place (the program never looks at the register).
  AmdR600VertexElement elements[kGdVertexAttributes];
  uint32_t count = 0;
  if (vm.attributes_used != 0) {
    count = 32 - static_cast<uint32_t>(__builtin_clz(vm.attributes_used));
    const g::VertexAttribute* filler = by_location[__builtin_ctz(vm.attributes_used)];
    for (uint32_t i = 0; i < count; ++i) {
      const g::VertexAttribute* a = (vm.attributes_used >> i & 1u) ? by_location[i] : filler;
      AmdR600VertexElement& e = elements[i];
      if (!find_format(StringView(gd::vertex_format_name(a->format)), &e.format)) [[unlikely]] return refuse("no vertex format");
      e.buffer = a->slot;
      e.offset = static_cast<uint16_t>(a->offset);
      e.instance_divisor = 0;
      p->slots_used |= 1u << a->slot;
    }
  }
  List<uint32_t> fetch(allocator_);
  if (build_fetch_shader(chip_, ArrayView<const AmdR600VertexElement>(elements, count), false, allocator_, fetch, &p->fetch_info) !=
      AmdR600AsmStatus::Ok) [[unlikely]] {
    return refuse("the fetch shader of this layout");
  }

  // One code block: the fetch shader, the vertex program and the fragment program, each at a 256-byte boundary (11.6).
  const uint64_t fetch_bytes = fetch.count() * 4;
  const uint64_t vs_bytes = vs_binary.code.view().size(), ps_bytes = ps_binary.code.view().size();
  p->vs_offset = align_up(fetch_bytes, kR600CodeAlignment);
  p->ps_offset = align_up(p->vs_offset + vs_bytes, kR600CodeAlignment);
  p->code = backend_.allocate(p->ps_offset + ps_bytes);
  ByteView fetch_part, vs_part, ps_part;
  if (!p->code || !p->code->cpu.try_subview(0, fetch_bytes, &fetch_part) || !p->code->cpu.try_subview(p->vs_offset, vs_bytes, &vs_part) ||
      !p->code->cpu.try_subview(p->ps_offset, ps_bytes, &ps_part)) [[unlikely]] {
    return refuse(nullptr);
  }
  for (uint64_t w = 0; w < fetch.count(); ++w) store32(fetch_part, w * 4, fetch[w]);
  if (!vs_part.copy_from(vs_binary.code.view()) || !ps_part.copy_from(ps_binary.code.view())) [[unlikely]] return refuse(nullptr);
  return p;
}

void AmdR600GraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  AmdR600GdPipeline* mine = owned(pipelines_, pipeline);
  if (!mine) return;
  backend_.release(mine->code);
  (void)pipelines_.erase(mine);
}

g::ICommandBuffer* AmdR600GraphicsDevice::create_command_buffer() { return recorders_.emplace(allocator_, kGdConstantBytes); }

void AmdR600GraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  AmdR600GdCommands* mine = owned(recorders_, commands);
  if (mine) (void)recorders_.erase(mine);
}

// --- The stream --------------------------------------------------------------------------------------------------------------

bool AmdR600GraphicsDevice::handle(const AmdR600GdMemory* memory, uint32_t* out) {
  // A batch names a few dozen blocks; a scan is cheaper than a map.
  const uint64_t count = referenced_.count();
  for (uint64_t i = 0; i < count; ++i) {
    if (referenced_[i] == memory) {
      *out = static_cast<uint32_t>(i);
      return true;
    }
  }
  if (!referenced_.push_back(memory)) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  *out = static_cast<uint32_t>(count);
  return true;
}

bool AmdR600GraphicsDevice::ref(const AmdR600GdMemory* memory, uint64_t offset, AmdR600BufferRef* out) {
  uint32_t h = 0;
  if (!handle(memory, &h)) [[unlikely]] return false;
  *out = AmdR600BufferRef{h, offset};
  return true;
}

bool AmdR600GraphicsDevice::stream_ok() {
  if (stream_->status() == AmdR600CmdStatus::Ok) return true;
  stream_failure_ = stream_->status();
  return fail(stream_failure_ == AmdR600CmdStatus::OutOfMemory ? AmdR600GdFailure::OutOfMemory : AmdR600GdFailure::StateRefused);
}

bool AmdR600GraphicsDevice::room() const {
  const uint64_t words = stream_->words().size();
  return words + kGdDrawReserve <= stream_dwords_ && arena_.used_bytes + kUploadReserve <= upload_bytes_;
}

bool AmdR600GraphicsDevice::begin_stream() {
  stream_ = UniquePointer<AmdR600CommandStream>::make(allocator_, chip_, allocator_);
  if (!stream_) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  referenced_.clear();
  arena_.reset();
  // Handles 0 and 1: the blit programs and the upload area (blit_shaders_ and arena_ name them so).
  if (!referenced_.push_back(blit_code_) || !referenced_.push_back(upload_)) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  AmdR600CommandStream& cs = *stream_;
  cs.start_of_stream();
  cs.gpr_split();
  cs.geometry(AmdR600GeometryState{});
  // What the CPU wrote since the last IB (vertex data, textures, constants) must not be read from stale cache lines (11.9).
  cs.flush(kFlushConstants | kFlushVertexBuffers | kFlushTextures);
  return stream_ok();
}

bool AmdR600GraphicsDevice::flush() {
  AmdR600CommandStream& cs = *stream_;
  // 11.9: the colour and depth caches written back, so that the CPU and the next IB see the pixels; then the end of stream.
  cs.flush(kFlushPartialPs | kFlushWait3d | kFlushColour | kFlushDepth);
  cs.end_of_stream();
  if (!stream_ok()) [[unlikely]] return false;
  const ArrayView<const uint32_t> words = cs.words();
  if (words.size() > stream_dwords_) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  const ArrayView<uint32_t> ib = words_of(ib_->cpu).first(words.size());
  if (!ib.copy_from(words)) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  // The relocation table: where each named block is, its size and its tiling (10.9). The stream's own ARRAY_MODE fields are kept.
  const ArrayView<const uint32_t> handles = cs.relocations();
  if (!relocations_.resize(handles.size())) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  const ArrayView<AmdR600CsRelocation> table = relocations_.view();
  for (uint64_t i = 0; i < handles.size(); ++i) {
    const AmdR600GdMemory* const* memory = referenced_.get(handles[i]);
    if (!memory) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);
    table[i] = AmdR600CsRelocation{(*memory)->gpu_address, (*memory)->bytes, (*memory)->tiling};
  }
  AmdR600CsOptions options;
  options.keep_tiling = true;
  const AmdR600CsResult checked = check_cs_stream(chip_, tiling_, ib, relocations_.view(), options);
  if (checked.status != AmdR600CsStatus::Ok) [[unlikely]] {
    check_failure_ = checked;
    return fail(AmdR600GdFailure::StateRefused);
  }
  if (!backend_.running()) [[unlikely]] return fail(AmdR600GdFailure::NotRunning);
  ++batches_;
  if (!backend_.execute(ib_->gpu_address, static_cast<uint32_t>(words.size()))) [[unlikely]] return fail(AmdR600GdFailure::GpuFailed);
  stream_ = UniquePointer<AmdR600CommandStream>();
  return true;
}

bool AmdR600GraphicsDevice::flush_if_full(Pass& p, bool force) {
  if (!force && room()) return true;
  if (!flush() || !begin_stream()) [[unlikely]] return false;
  return !p.active || emit_pass_state(p);
}

// --- Submission --------------------------------------------------------------------------------------------------------------

bool AmdR600GraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = AmdR600GdFailure::None;
  failure_line_ = 0;
  stream_failure_ = AmdR600CmdStatus::Ok;
  check_failure_ = AmdR600CsResult{};
  AmdR600GdCommands* mine = owned(recorders_, commands);
  if (!mine || !mine->end()) [[unlikely]] return fail(AmdR600GdFailure::NotRecorded);
  if (!ready_ || !backend_.running()) [[unlikely]] return fail(AmdR600GdFailure::NotRunning);
  const bool ok = translate(*mine);
  stream_ = UniquePointer<AmdR600CommandStream>();
  if (!ok) [[unlikely]] return false;
  ++submits_;
  return true;
}

bool AmdR600GraphicsDevice::translate(const AmdR600GdCommands& recording) {
  if (!begin_stream()) [[unlikely]] return false;
  Pass p;
  Draw d;
  const ConstByteView constants = recording.constants();
  for (const g::RecordedCommand c : recording.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass:
        if (p.active) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
        if (!begin_pass(p, c.pass)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::EndRenderPass:
        if (!p.active) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
        // What the pass drew is written back and the texture and vertex caches dropped, so that a later pass may sample it (11.9).
        stream_->flush(kFlushPartialPs | kFlushWait3d | kFlushColour | kFlushDepth | kFlushTextures | kFlushVertexBuffers);
        if (!stream_ok()) [[unlikely]] return false;
        p = Pass();
        break;
      case g::RecordedCommandType::BindPipeline: {
        const AmdR600GdPipeline* pipeline = owned(pipelines_, c.pipeline);
        if (!pipeline) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
        d.pipeline = pipeline;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
        AmdR600GdBuffer* buffer = own_buffer(c.buffer);
        if (c.buffer && !buffer) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
        d.vertex[c.unit] = buffer;
        d.vertex_offset[c.unit] = c.offset;
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        AmdR600GdBuffer* buffer = own_buffer(c.buffer);
        if (c.buffer && !buffer) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
        d.index = buffer;
        d.index_offset = c.offset;
        d.index_type = c.index_type;
        break;
      }
      case g::RecordedCommandType::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed)) [[unlikely]] {
          return fail(AmdR600GdFailure::NotRecorded);
        }
        d.constants = pushed;
        break;
      }
      case g::RecordedCommandType::BindTexture: {
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(AmdR600GdFailure::TextureRefused);
        AmdR600GdImage* image = own_image(c.image);
        if (c.image && (!image || !image->colour() || (image->desc().usage & g::kImageSampled) == 0)) [[unlikely]] {
          return fail(AmdR600GdFailure::TextureRefused);
        }
        // A view is the image itself or nothing this device has (one level, one layer).
        if (c.has_view && (c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0 ||
                           c.texture_view.first_layer != 0 || c.texture_view.level_count > 1 || c.texture_view.layer_count > 1))
            [[unlikely]] {
          return fail(AmdR600GdFailure::TextureRefused);
        }
        d.texture[c.unit] = image;
        d.sampler[c.unit] = c.sampler;
        break;
      }
      case g::RecordedCommandType::SetViewport:
        d.viewport_set = true;
        d.viewport[0] = bits_of(c.viewport.x);
        d.viewport[1] = bits_of(c.viewport.y);
        d.viewport[2] = bits_of(c.viewport.width);
        d.viewport[3] = bits_of(c.viewport.height);
        d.viewport[4] = bits_of(c.viewport.min_depth);
        d.viewport[5] = bits_of(c.viewport.max_depth);
        break;
      case g::RecordedCommandType::SetScissor:
        d.scissor_set = true;
        d.scissor = c.scissor;
        break;
      case g::RecordedCommandType::SetTopology: {
        uint32_t code = 0;
        if (!gd::primitive_code(c.topology, &code)) [[unlikely]] return fail(AmdR600GdFailure::Unsupported);
        d.topology = c.topology;
        break;
      }
      case g::RecordedCommandType::Draw:
        if (!emit_draw(p, d, c, false)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::DrawIndexed:
        if (!emit_draw(p, d, c, true)) [[unlikely]] return false;
        break;
      default:
        return fail(AmdR600GdFailure::Unsupported);
    }
  }
  if (p.active) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  return flush();
}

bool AmdR600GraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  Pass next;
  if (pass.color_target_count > kGdColorTargets) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n) {
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  }
  const uint32_t count = pass.color ? pass.color_target_count : 0;
  for (uint32_t i = 0; i < count; ++i) {
    g::IImage* given = i == 0 ? pass.color : pass.extra_colors[i - 1];
    AmdR600GdImage* image = own_image(given);
    if (!image || !image->colour() || (image->desc().usage & g::kImageColorAttachment) == 0) [[unlikely]] {
      return fail(AmdR600GdFailure::BadPass);
    }
    if (i == 0) next.format = image->desc().format;
    if (image->desc().format != next.format) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
    next.color[i] = image;
  }
  next.color_count = count;
  if (pass.depth) {
    next.depth = own_image(pass.depth);
    if (!next.depth || next.depth->desc().format != g::Format::D32Float) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  }
  const AmdR600GdImage* first = count ? next.color[0] : next.depth;
  if (!first) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  next.width = first->desc().extent.width;
  next.height = first->desc().extent.height;
  for (uint32_t i = 0; i < count; ++i) {
    if (next.color[i]->desc().extent.width != next.width || next.color[i]->desc().extent.height != next.height) [[unlikely]] {
      return fail(AmdR600GdFailure::BadPass);
    }
  }
  if (next.depth && (next.depth->desc().extent.width != next.width || next.depth->desc().extent.height != next.height)) [[unlikely]] {
    return fail(AmdR600GdFailure::BadPass);
  }
  next.active = true;
  p = next;
  if (!flush_if_full(p, false) || !emit_clears(p, pass)) [[unlikely]] return false;
  return emit_pass_state(p);
}

bool AmdR600GraphicsDevice::blit_surface(const AmdR600GdImage& image, AmdR600BlitSurface* out) {
  AmdR600BlitSurface s;
  if (!ref(image.memory(), 0, &s.buffer)) [[unlikely]] return false;
  s.format = image.format_id();
  s.block = AmdR600Block{1, 1, image.bpe()};
  s.mode = image.mode();
  s.kind = AmdR600SurfaceKind::Plain2D;
  s.samples = 1;
  s.depth_buffer = !image.colour();
  s.layout = &image.layout();
  *out = s;
  return true;
}

bool AmdR600GraphicsDevice::emit_clears(Pass& p, const g::RenderPassBegin& pass) {
  const bool colour = pass.clear_color && p.color_count != 0;
  const bool depth = pass.clear_depth && p.depth;
  const bool stencil = pass.clear_stencil && p.depth && p.depth->has_stencil();
  if (!colour && !depth && !stencil) return true;
  AmdR600BlitSurface colours[kGdColorTargets];
  AmdR600BlitSurface depth_surface;
  AmdR600ClearRequest q;
  for (uint32_t i = 0; i < p.color_count; ++i) {
    if (!blit_surface(*p.color[i], &colours[i])) [[unlikely]] return false;
    q.colour[i] = &colours[i];
  }
  if (p.depth) {
    if (!blit_surface(*p.depth, &depth_surface)) [[unlikely]] return false;
    q.depth = &depth_surface;
  }
  // The clear program exports the colour as floats: the colour buffer converts them to its UNORM channels (11.15).
  q.clear_colour = colour ? static_cast<uint8_t>((1u << p.color_count) - 1) : 0;
  q.colour_value[0] = bits_of(pass.clear_color_value.x);
  q.colour_value[1] = bits_of(pass.clear_color_value.y);
  q.colour_value[2] = bits_of(pass.clear_color_value.z);
  q.colour_value[3] = bits_of(pass.clear_color_value.w);
  q.clear_depth = depth;
  q.clear_stencil = stencil;
  q.depth_value = bits_of(pass.clear_depth_value);
  q.stencil_value = pass.clear_stencil_value;
  if (not_finite(q.depth_value) && depth) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);
  AmdR600ClearResult result;
  switch (blitter_->clear(*stream_, arena_, q, &result)) {
    case AmdR600BlitStatus::Ok: break;
    case AmdR600BlitStatus::UploadFull: return fail(AmdR600GdFailure::OutOfMemory);   // (room() keeps a clear's worth free)
    case AmdR600BlitStatus::StreamError: return stream_ok();
    default: return fail(AmdR600GdFailure::StateRefused);
  }
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_pass_state(const Pass& p) {
  AmdR600CommandStream& cs = *stream_;
  for (uint32_t i = 0; i < kGdColorTargets; ++i) {
    if (i >= p.color_count) {
      cs.colour_target_off(i);
      continue;
    }
    const AmdR600GdImage& image = *p.color[i];
    AmdR600ColourTarget t;
    if (!ref(image.memory(), 0, &t.buffer)) [[unlikely]] return false;
    t.format = image.format_id();
    t.mode = image.mode();
    t.pitch = image.layout().levels[0].pitch;
    t.height = image.layout().levels[0].aligned_height;
    cs.colour_target(i, t);
  }
  if (p.depth) {
    const AmdR600GdImage& image = *p.depth;
    AmdR600DepthTarget t;
    if (!ref(image.memory(), 0, &t.buffer)) [[unlikely]] return false;
    t.format = image.format_id();
    t.mode = image.mode();
    t.pitch = image.layout().levels[0].pitch;
    t.height = image.layout().levels[0].aligned_height;
    cs.depth_target(t);
  } else {
    cs.depth_target_off();
  }
  cs.framebuffer(p.width, p.height, p.color_count);
  cs.multisample(1, 0xFF);
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_draw(Pass& p, const Draw& d, const g::RecordedCommand& c, bool indexed) {
  if (!p.active || !d.pipeline) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
  const AmdR600GdPipeline& pipe = *d.pipeline;
  if (pipe.color_targets > (p.color_count ? p.color_count : 1)) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // nothing to draw
  for (uint32_t s = 0; s < kGdVertexBuffers; ++s) {
    if ((pipe.slots_used >> s & 1u) && !d.vertex[s]) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
  }
  // The index range of the draw.
  uint64_t index_start = 0;
  if (indexed) {
    if (!d.index) [[unlikely]] return fail(AmdR600GdFailure::BadDraw);
    const uint64_t size = d.index_type == g::IndexType::Uint32 ? 4 : 2;
    const uint64_t buffer = d.index->size();
    if (d.index_offset > buffer || uint64_t{c.first} * size > buffer - d.index_offset) [[unlikely]] {
      return fail(AmdR600GdFailure::StateRefused);
    }
    index_start = d.index_offset + uint64_t{c.first} * size;
    if (uint64_t{c.count} * size > buffer - index_start || (index_start & (size - 1)) != 0) [[unlikely]] {
      return fail(AmdR600GdFailure::StateRefused);
    }
  }
  uint32_t primitive = 0;
  if (!gd::primitive_code(d.topology, &primitive)) [[unlikely]] return fail(AmdR600GdFailure::Unsupported);
  if (!flush_if_full(p, false)) [[unlikely]] return false;
  if (!emit_programs(pipe) || !emit_constants(pipe, d) || !emit_vertex_buffers(pipe, d) || !emit_textures(pipe, d) ||
      !emit_fixed_state(p, pipe, d)) [[unlikely]] {
    return false;
  }
  // 11.8: the draw. A non-indexed draw from vertex `first` takes it as the index offset (VGT_INDX_OFFSET applies to the generated
  // indices, as the builder's index_bias does for both forms).
  AmdR600Draw draw;
  draw.primitive = primitive;
  draw.count = c.count;
  draw.instances = c.instance_count;
  draw.start_instance = c.first_instance;
  if (!indexed && c.first > static_cast<uint32_t>(INT32_MAX)) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);
  draw.index_bias = indexed ? c.vertex_offset : static_cast<int32_t>(c.first);
  draw.indexed = indexed;
  if (indexed) {
    draw.index32 = d.index_type == g::IndexType::Uint32;
    if (!ref(d.index->memory(), index_start, &draw.indices)) [[unlikely]] return false;
  }
  stream_->draw(draw);
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_programs(const AmdR600GdPipeline& pipe) {
  AmdR600CommandStream& cs = *stream_;
  AmdR600BufferRef at;
  if (!ref(pipe.code, 0, &at)) [[unlikely]] return false;
  cs.shader(AmdR600ProgramStage::Fetch, at, pipe.fetch_info);
  cs.shader(AmdR600ProgramStage::Vertex, AmdR600BufferRef{at.handle, pipe.vs_offset}, pipe.vs_info);
  cs.shader(AmdR600ProgramStage::Pixel, AmdR600BufferRef{at.handle, pipe.ps_offset}, pipe.ps_info);
  // The linkage of the backend's metadata (AmdR600ShaderBackend.hpp): the vertex parameters' semantic ids in export order, PSIZE in
  // the misc vector (11.5), and the pixel parameters with their ids, flat bits, the position and the face GPRs (11.6).
  const gpu::ShaderMetadata& vs = pipe.vs;
  const gpu::ShaderMetadata& ps = pipe.ps;
  uint8_t ids[kR600MaxParameters];
  const uint32_t outputs = vs.target[kR600TargetParameters];
  for (uint32_t i = 0; i < outputs; ++i) ids[i] = amd_r600_parameter_semantic(vs, i);
  const bool point_size = (vs.target[kR600TargetMisc] & kR600MiscPointSize) != 0;
  const uint32_t out_cntl = point_size ? st::kPaClVsOutCntl_UseVtxPointSize.place(1) | st::kPaClVsOutCntl_VsOutMiscVecEna.place(1) : 0;
  cs.vertex_outputs(ArrayView<const uint8_t>(ids, outputs), out_cntl);
  AmdR600PixelInputs in;
  const uint32_t inputs = ps.target[kR600TargetParameters];
  in.count = static_cast<uint8_t>(inputs);
  for (uint32_t i = 0; i < inputs; ++i) {
    in.semantic[i] = amd_r600_parameter_semantic(ps, i);
    in.flat[i] = (ps.target[kR600TargetFlat] >> i & 1u) != 0;
  }
  in.position = ps.target[kR600TargetPositionGpr] != kR600TargetNone;
  in.position_gpr = static_cast<uint8_t>(in.position ? ps.target[kR600TargetPositionGpr] : 0);
  in.front_face = ps.target[kR600TargetFaceGpr] != kR600TargetNone;
  in.front_face_gpr = static_cast<uint8_t>(in.front_face ? ps.target[kR600TargetFaceGpr] : 0);
  cs.pixel_inputs(in, pipe.ps_info.pixel_exports, pipe.ps_info.exports_depth);
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_constants(const AmdR600GdPipeline& pipe, const Draw& d) {
  const uint32_t rows = pipe.constant_rows();
  if (rows == 0) return true;
  // CONST[n] of both programs: the pushed constants in the upload area (zeros past what was pushed), whole 256-byte units (11.7: the
  // size register counts them and the hardware may read all of a unit).
  const uint64_t bytes = align_up(uint64_t{rows} * 16, 256);
  AmdR600BufferRef where;
  ArrayView<uint32_t> slot;
  if (!arena_.take(bytes, 256, &where, &slot)) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);   // (room() keeps it free)
  slot.fill(0);
  const uint64_t pushed = (d.constants.size() < bytes ? d.constants.size() : bytes) / 4;
  for (uint64_t w = 0; w < pushed; ++w) slot[w] = load32(d.constants, w * 4);
  stream_->constant_buffer(AmdR600ProgramStage::Vertex, 0, where, static_cast<uint32_t>(bytes));
  stream_->constant_buffer(AmdR600ProgramStage::Pixel, 0, where, static_cast<uint32_t>(bytes));
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_vertex_buffers(const AmdR600GdPipeline& pipe, const Draw& d) {
  for (uint32_t s = 0; s < kGdVertexBuffers; ++s) {
    if (!(pipe.slots_used >> s & 1u)) continue;
    const AmdR600GdBuffer& buffer = *d.vertex[s];
    const uint64_t offset = d.vertex_offset[s];
    if (offset >= buffer.size()) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);
    // The fetch clamps at the resource's size (11.7: word 1 is the size - 1 from the offset).
    AmdR600BufferRef at;
    if (!ref(buffer.memory(), offset, &at)) [[unlikely]] return false;
    stream_->vertex_buffer(s, at, static_cast<uint32_t>(buffer.size() - offset), pipe.strides[s]);
  }
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_textures(const AmdR600GdPipeline& pipe, const Draw& d) {
  const uint32_t used = pipe.ps.samplers_used;
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
    if (!(used >> u & 1u)) continue;
    const AmdR600GdImage* image = d.texture[u];
    if (!image) [[unlikely]] return fail(AmdR600GdFailure::TextureRefused);
    const AmdR600Level& level = image->layout().levels[0];
    AmdR600TextureView view;
    if (!ref(image->memory(), 0, &view.base)) [[unlikely]] return false;
    view.mips = view.base;
    view.format = image->format_id();   // the companion's selects turn B8G8R8A8 memory into R, G, B, A (11.14)
    view.dim = 1;                       // SQ_TEX_DIM 2D
    view.mode = image->mode();
    view.pitch = level.pitch;
    view.width = image->desc().extent.width;
    view.height = image->desc().extent.height;
    stream_->texture(AmdR600ProgramStage::Pixel, u, view);
    stream_->sampler(AmdR600ProgramStage::Pixel, u, gd::sampler_of(d.sampler[u]));
    if (stream_->status() == AmdR600CmdStatus::BadArgument) [[unlikely]] {
      stream_failure_ = stream_->status();
      return fail(AmdR600GdFailure::TextureRefused);
    }
  }
  return stream_ok();
}

bool AmdR600GraphicsDevice::emit_fixed_state(const Pass& p, const AmdR600GdPipeline& pipe, const Draw& d) {
  AmdR600CommandStream& cs = *stream_;
  const g::GraphicsPipelineDesc& desc = pipe.desc;

  // 11.4: blending and the colour write masks, one state per target (independent blend) or the first one for all.
  AmdR600BlendState blend;
  blend.independent = desc.independent_blend;
  blend.colour_mask = 0;
  bool constant_set = false;
  for (uint32_t t = 0; t < kGdColorTargets; ++t) {
    if (t >= pipe.color_targets || t >= p.color_count) continue;
    const g::BlendState& b = (desc.independent_blend && t != 0) ? desc.target_blend[t - 1] : desc.blend;
    blend.colour_mask |= uint32_t{b.custom ? static_cast<uint8_t>(b.write_mask & 0xFu) : uint8_t{0xF}} << (4 * t);
    AmdR600Blend& out = blend.target[t];
    if (b.custom && b.enable) {
      if (!gd::blend_of(b, &out)) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);   // (checked at pipeline creation)
      if (b.uses_constant() && !constant_set) {
        constant_set = true;
        for (uint32_t i = 0; i < 4; ++i) blend.constant[i] = bits_of(b.constant[i]);
      }
    } else if (!b.custom && desc.alpha_blend) {
      // Source over destination: src_alpha, 1 - src_alpha for colour and alpha.
      out.enable = true;
      out.separate_alpha = true;
      out.colour_src = out.alpha_src = st::kCbBlendControl_BlendSrcAlpha;
      out.colour_dst = out.alpha_dst = st::kCbBlendControl_BlendOneMinusSrcAlpha;
      out.colour_func = out.alpha_func = st::kCbBlendControl_CombDstPlusSrc;
    }
  }
  if (p.color_count == 0) blend.colour_mask = 0;
  cs.blend(blend);

  // 11.4: depth and stencil, against the pass's depth image (none: both off).
  AmdR600DepthStencilState ds;
  ds.depth_test = p.depth && desc.depth_test;
  ds.depth_write = ds.depth_test && desc.depth_write;
  ds.depth_func = gd::compare_code(desc.depth_compare);
  const g::StencilState& s = desc.stencil;
  ds.stencil = s.enable && p.depth && p.depth->has_stencil();
  ds.two_sided = false;   // the front state for both faces
  ds.front.func = gd::compare_code(s.compare);
  ds.front.fail = gd::stencil_op_code(s.fail_op);
  ds.front.zpass = gd::stencil_op_code(s.pass_op);
  ds.front.zfail = gd::stencil_op_code(s.depth_fail_op);
  ds.front.ref = s.reference;
  ds.front.read_mask = s.compare_mask;
  ds.front.write_mask = s.write_mask;
  ds.back = ds.front;
  AmdR600PixelShaderOutputs outputs;
  outputs.exports_depth = pipe.ps_info.exports_depth;
  outputs.kills = pipe.ps_info.kills;
  cs.depth_stencil(ds, outputs, false, false);

  // 11.5: culling (triangles only) and winding as seen on screen, clip space 0..1, the scissor on.
  AmdR600RasterState raster;
  const bool triangles = d.topology == g::PrimitiveTopology::TriangleList;
  raster.cull = !triangles || desc.cull_mode == g::CullMode::None ? AmdR600Cull::None
                : desc.cull_mode == g::CullMode::Back                ? AmdR600Cull::Back
                                                                      : AmdR600Cull::Front;
  raster.front_cw = desc.front_face == g::FrontFace::Clockwise;
  raster.provoking_last = false;   // the interface's first-vertex convention
  raster.clip_halfz = true;
  raster.scissor = true;
  cs.rasterizer(raster, 32, true);

  // 11.5: the viewport (the whole pass unless one was set) and the scissor (the set one, or the viewport's box) inside the target.
  AmdR600Viewport vp;
  if (d.viewport_set) {
    for (uint32_t i = 0; i < 6; ++i) {
      if (not_finite(d.viewport[i])) [[unlikely]] return fail(AmdR600GdFailure::StateRefused);
    }
    // Width above 0; height not 0 (a negative one flips the image, which the builder's scale and box take).
    if ((d.viewport[2] & 0x7FFFFFFFu) == 0 || (d.viewport[2] >> 31) != 0 || (d.viewport[3] & 0x7FFFFFFFu) == 0) [[unlikely]] {
      return fail(AmdR600GdFailure::StateRefused);
    }
    vp = AmdR600Viewport{d.viewport[0], d.viewport[1], d.viewport[2], d.viewport[3], d.viewport[4], d.viewport[5]};
  } else {
    vp = AmdR600Viewport{kF32Zero, kF32Zero, f_from_uint(p.width), f_from_uint(p.height), kF32Zero, kF32One};
  }
  AmdR600Scissor scissor{0, 0, p.width, p.height};
  if (d.scissor_set) {
    int64_t x0 = d.scissor.x, y0 = d.scissor.y;
    int64_t x1 = x0 + d.scissor.width, y1 = y0 + d.scissor.height;
    const int64_t w = p.width, h = p.height;
    x0 = x0 < 0 ? 0 : (x0 > w ? w : x0);
    y0 = y0 < 0 ? 0 : (y0 > h ? h : y0);
    x1 = x1 < x0 ? x0 : (x1 > w ? w : x1);
    y1 = y1 < y0 ? y0 : (y1 > h ? h : y1);
    scissor = AmdR600Scissor{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1 - x0),
                             static_cast<uint32_t>(y1 - y0)};
  }
  cs.viewports(ArrayView<const AmdR600Viewport>(&vp, 1), ArrayView<const AmdR600Scissor>(&scissor, 1), true);
  cs.multisample(1, 0xFF);
  cs.geometry(AmdR600GeometryState{});
  return stream_ok();
}

bool AmdR600GraphicsDevice::present(g::IImage* image) {
  failure_ = AmdR600GdFailure::None;
  failure_line_ = 0;
  AmdR600GdImage* mine = own_image(image);
  if (!mine || !mine->colour() || (mine->desc().usage & g::kImagePresent) == 0) [[unlikely]] return fail(AmdR600GdFailure::BadPass);
  IGraphicsProcessingUnit* display = backend_.display();
  if (!display) [[unlikely]] return fail(AmdR600GdFailure::Unsupported);
  const uint32_t w = mine->desc().extent.width < display->width() ? mine->desc().extent.width : display->width();
  const uint32_t h = mine->desc().extent.height < display->height() ? mine->desc().extent.height : display->height();
  if (w == 0 || h == 0) return true;
  List<uint32_t> row(allocator_);
  if (!row.resize(w)) [[unlikely]] return fail(AmdR600GdFailure::OutOfMemory);
  const ConstByteView bytes(mine->memory()->cpu);
  const uint64_t pitch = uint64_t{mine->layout().levels[0].pitch} * 4;
  const bool swap = mine->desc().format == g::Format::R8G8B8A8Unorm;
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t word = load32(bytes, y * pitch + uint64_t{x} * 4);
      row[x] = swap ? swap_red_blue(word) : word;
    }
    display->blit(0, y, w, 1, row.view().data(), w);
  }
  display->present();
  return true;
}

}  // namespace hardware::amd_r600

#endif  // AMD_R600_GRAPHICS_DEVICE
