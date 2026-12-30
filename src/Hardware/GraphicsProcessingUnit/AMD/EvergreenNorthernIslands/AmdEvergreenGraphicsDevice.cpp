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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGraphicsDevice.hpp"

#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_evergreen {

namespace st = reg::st;
namespace g = graphics;
namespace sf = emulation::softfloat;
using shader_state::HwStage;
using shader_state::Stage;

namespace {

// --- Float bits (no floating-point registers: the AArch64 and RISC-V kernels have none).
constexpr uint32_t kFloatZero = 0, kFloatHalf = 0x3F000000u, kFloatOne = 0x3F800000u, kFloat255 = 0x437F0000u;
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
bool f_less(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
bool f_nan(uint32_t a) { return (a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu) != 0; }
// Clamped to [0, 1]; NaN becomes 0.
uint32_t f_clamp01(uint32_t a) {
  if (f_nan(a) || f_less(a, kFloatZero)) return kFloatZero;
  return f_less(kFloatOne, a) ? kFloatOne : a;
}
uint32_t f_to_unorm8(uint32_t a) {
  sf::Env env;
  const uint32_t scaled = f_mul(f_clamp01(a), kFloat255);
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, scaled, sf::Rounding::NearestEven, 8, true, 0, env));
}
// A float that is an integer from -32768 to 32767 (a pixel coordinate); false for anything else (NaN, a fraction is truncated).
bool f_to_int(uint32_t a, int32_t* out) {
  if (f_nan(a)) [[unlikely]] return false;
  sf::Env env;
  const int64_t v = sf::to_int(sf::Format::F32, a, 32, true, env);
  if (v < -32768 || v > 32767) [[unlikely]] return false;
  *out = static_cast<int32_t>(v);
  return true;
}

// The IB's words over its memory (4 KiB aligned and a whole number of pages: AmdEvergreenGdBackend::allocate), checked by cast().
ArrayView<uint32_t> words_of(ByteView bytes) { return bytes.cast<uint32_t>(); }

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

bool colour_format(g::Format f) { return f == g::Format::B8G8R8A8Unorm || f == g::Format::R8G8B8A8Unorm; }

constexpr uint32_t kFmt8888 = 0x1A;                                     // FMT_8_8_8_8 / COLOR_8_8_8_8 (StateRegisters companion)
constexpr uint32_t kFmtFloat[4] = {0x0E, 0x1E, 0x30, 0x23};             // FMT_32_FLOAT .. FMT_32_32_32_32_FLOAT
constexpr uint32_t kNumFormatScaled = 2;                                // SQ_NUM_FORMAT_SCALED: floats (neither normalised nor integer)
constexpr uint32_t kDrawInitiatorDma = 0, kDrawInitiatorAuto = 2;       // VGT_DRAW_INITIATOR SOURCE_SELECT
constexpr uint32_t kNumInstancesWords = 2, kIndexTypeWords = 2, kDrawIndexWords = 5, kDrawAutoWords = 3;
constexpr uint32_t kAllTargets = (1u << kGdColorTargets) - 1;

framebuffer::ColorFormat colour_of(g::Format f) {
  framebuffer::ColorFormat c;
  c.format = st::kCbColor0Info_Color8888;
  c.number_type = st::kCbColor0Info_NumberUnorm;
  // B8G8R8A8: byte 0 is blue, the ALT order of 8_8_8_8; R8G8B8A8 is the standard order (11.2).
  c.comp_swap = f == g::Format::B8G8R8A8Unorm ? st::kCbColor0Info_SwapAlt : st::kCbColor0Info_SwapStd;
  c.endian = 0;
  c.has_alpha = true;
  return c;
}

}  // namespace

const char* amd_evergreen_gd_failure_name(AmdEvergreenGdFailure failure) {
  switch (failure) {
    case AmdEvergreenGdFailure::None: return "none";
    case AmdEvergreenGdFailure::NotRecorded: return "not a recorded command buffer of this device";
    case AmdEvergreenGdFailure::BadPass: return "bad render pass";
    case AmdEvergreenGdFailure::BadDraw: return "bad draw";
    case AmdEvergreenGdFailure::StateRefused: return "state the registers cannot hold";
    case AmdEvergreenGdFailure::TextureRefused: return "texture refused";
    case AmdEvergreenGdFailure::Unsupported: return "unsupported command";
    case AmdEvergreenGdFailure::OutOfMemory: return "out of memory";
    case AmdEvergreenGdFailure::NotRunning: return "the GPU is not running";
    case AmdEvergreenGdFailure::GpuFailed: return "the GPU did not finish";
  }
  return "?";
}

// --- Conversions ---------------------------------------------------------------------------------------------------------------

namespace gd {

bool blend_factor_code(g::BlendFactor factor, bool alpha, uint32_t* code) {
  // CB_BLEND0_CONTROL BLEND_* codes (StateRegisters companion). For the alpha factors the colour forms of a constant mean its alpha.
  switch (factor) {
    case g::BlendFactor::Zero: *code = st::kCbBlend0Control_BlendZero; return true;
    case g::BlendFactor::One: *code = st::kCbBlend0Control_BlendOne; return true;
    case g::BlendFactor::SrcColor: *code = st::kCbBlend0Control_BlendSrcColor; return true;
    case g::BlendFactor::InvSrcColor: *code = st::kCbBlend0Control_BlendOneMinusSrcColor; return true;
    case g::BlendFactor::SrcAlpha: *code = st::kCbBlend0Control_BlendSrcAlpha; return true;
    case g::BlendFactor::InvSrcAlpha: *code = st::kCbBlend0Control_BlendOneMinusSrcAlpha; return true;
    case g::BlendFactor::DstColor: *code = st::kCbBlend0Control_BlendDstColor; return true;
    case g::BlendFactor::InvDstColor: *code = st::kCbBlend0Control_BlendOneMinusDstColor; return true;
    case g::BlendFactor::DstAlpha: *code = st::kCbBlend0Control_BlendDstAlpha; return true;
    case g::BlendFactor::InvDstAlpha: *code = st::kCbBlend0Control_BlendOneMinusDstAlpha; return true;
    case g::BlendFactor::SrcAlphaSaturate: *code = st::kCbBlend0Control_BlendSrcAlphaSaturate; return true;
    case g::BlendFactor::ConstantColor:
      *code = alpha ? st::kCbBlend0Control_BlendConstAlpha : st::kCbBlend0Control_BlendConstColor;
      return true;
    case g::BlendFactor::InvConstantColor:
      *code = alpha ? st::kCbBlend0Control_BlendOneMinusConstAlpha : st::kCbBlend0Control_BlendOneMinusConstColor;
      return true;
    case g::BlendFactor::ConstantAlpha: *code = st::kCbBlend0Control_BlendConstAlpha; return true;
    case g::BlendFactor::InvConstantAlpha: *code = st::kCbBlend0Control_BlendOneMinusConstAlpha; return true;
    default: return false;   // the dual-source factors: the shader backend has no second colour output for target 0
  }
}

uint32_t blend_op_code(g::BlendOp op) {
  switch (op) {
    case g::BlendOp::Subtract: return st::kCbBlend0Control_CombSrcMinusDst;
    case g::BlendOp::ReverseSubtract: return st::kCbBlend0Control_CombDstMinusSrc;
    case g::BlendOp::Min: return st::kCbBlend0Control_CombMinDstSrc;
    case g::BlendOp::Max: return st::kCbBlend0Control_CombMaxDstSrc;
    default: return st::kCbBlend0Control_CombDstPlusSrc;
  }
}

// FRAG_NEVER .. FRAG_ALWAYS (0..7) are numbered as CompareOp (Gallium's PIPE_FUNC_*), and STENCIL_KEEP .. STENCIL_DECR_WRAP as StencilOp.
uint32_t compare_code(g::CompareOp op) { return static_cast<uint32_t>(op) & 7u; }
uint32_t stencil_op_code(g::StencilOp op) {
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

uint32_t address_mode_code(g::AddressMode mode) {
  switch (mode) {
    case g::AddressMode::Repeat: return st::kSqTexSamplerWord00_SqTexWrap;
    case g::AddressMode::MirrorRepeat: return st::kSqTexSamplerWord00_SqTexMirror;
    case g::AddressMode::ClampToBorder: return st::kSqTexSamplerWord00_SqTexClampBorder;
    case g::AddressMode::MirrorOnce: return st::kSqTexSamplerWord00_SqTexMirrorOnceLastTexel;
    default: return st::kSqTexSamplerWord00_SqTexClampLastTexel;
  }
}

bool vertex_format_code(g::VertexFormat format, uint32_t* code, uint32_t* components) {
  const uint32_t f = static_cast<uint32_t>(format);
  if (f > static_cast<uint32_t>(g::VertexFormat::Float4)) [[unlikely]] return false;
  *code = kFmtFloat[f];
  *components = f + 1;
  return true;
}

uint32_t pack_color(g::Format format, const uint32_t rgba[4]) {
  const uint32_t r = f_to_unorm8(rgba[0]), gr = f_to_unorm8(rgba[1]), b = f_to_unorm8(rgba[2]), a = f_to_unorm8(rgba[3]);
  return format == g::Format::R8G8B8A8Unorm ? (r | gr << 8 | b << 16 | a << 24) : (b | gr << 8 | r << 16 | a << 24);
}

shader_state::SamplerState sampler_state(const g::SamplerDesc& s) {
  // What kFeature2SamplerState and the later features add (anisotropy, a custom border colour, min/max reduction, unnormalized
  // coordinates) is not offered, so those fields keep their defaults, as the interface says for a device without them.
  shader_state::SamplerState state;
  state.clamp_x = address_mode_code(s.address_u);
  state.clamp_y = address_mode_code(s.address_v);
  state.clamp_z = st::kSqTexSamplerWord00_SqTexClampLastTexel;
  const bool linear_min = s.filter == g::Filter::Linear, linear_mag = g::magnification_filter(s) == g::Filter::Linear;
  state.min_filter = linear_min ? st::kSqTexSamplerWord00_SqTexXyFilterBilinear : st::kSqTexSamplerWord00_SqTexXyFilterPoint;
  state.mag_filter = linear_mag ? st::kSqTexSamplerWord00_SqTexXyFilterBilinear : st::kSqTexSamplerWord00_SqTexXyFilterPoint;
  state.z_filter = st::kSqTexSamplerWord00_SqTexZFilterNone;
  state.mip_filter = static_cast<uint32_t>(s.mip_filter);   // MIP_FILTER NONE, POINT, LINEAR in MipFilter's order
  // LODs in 1/256 (the images have one level, so these clamp nothing, but they are what was asked).
  state.min_lod = lod_fixed(bits_of(s.min_lod), 0, 15 * 256);
  state.max_lod = lod_fixed(bits_of(s.max_lod), 0, 15 * 256);
  state.lod_bias = lod_fixed(bits_of(s.lod_bias), -16 * 256, 16 * 256);
  switch (s.border) {
    case g::BorderColor::OpaqueBlack: state.border_type = shader_state::kBorderOpaqueBlack; break;
    case g::BorderColor::OpaqueWhite: state.border_type = shader_state::kBorderOpaqueWhite; break;
    default: state.border_type = shader_state::kBorderTransparentBlack; break;
  }
  return state;
}

int32_t lod_fixed(uint32_t value_bits, int32_t low, int32_t high) {
  const uint32_t scaled = f_mul(value_bits, 0x43800000u);   // x 256
  sf::Env env;
  int64_t v = f_nan(scaled) ? 0 : sf::to_int(sf::Format::F32, scaled, 32, true, env);
  v = v < low ? low : (v > high ? high : v);
  return static_cast<int32_t>(v);
}

void viewport_transform(const uint32_t vp[6], uint32_t out[6]) {
  // x_window = x_ndc * w/2 + (x + w/2); y likewise with +Y down (NDC -1 is the top row); z = z_ndc * (max - min) + min (clip-space
  // depth 0..1, DX_CLIP_SPACE_DEF).
  const uint32_t half_w = f_mul(vp[2], kFloatHalf), half_h = f_mul(vp[3], kFloatHalf);
  out[0] = half_w;
  out[1] = f_add(vp[0], half_w);
  out[2] = half_h;
  out[3] = f_add(vp[1], half_h);
  out[4] = f_sub(vp[5], vp[4]);
  out[5] = vp[4];
}

}  // namespace gd

// --- Resources ---------------------------------------------------------------------------------------------------------------

class AmdEvergreenGdBuffer final : public g::IBuffer {
 public:
  AmdEvergreenGdBuffer(AmdEvergreenGdMemory* memory, uint64_t size, uint32_t usage) : memory_(memory), size_(size), usage_(usage) {}
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_->cpu.first(size_); }
  void unmap() override {}
  AmdEvergreenGdMemory* memory() const { return memory_; }
  uint32_t usage() const { return usage_; }

 private:
  AmdEvergreenGdMemory* memory_;
  uint64_t size_;
  uint32_t usage_;
};

class AmdEvergreenGdImage final : public g::IImage {
 public:
  AmdEvergreenGdImage(const g::ImageDesc& desc, AmdEvergreenGdMemory* memory, const surface::SurfaceLayout& layout)
      : desc_(desc), memory_(memory), layout_(layout) {}
  g::Extent2D extent() const override { return desc_.extent; }
  g::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    if (!colour() || out.size() != pixels()) [[unlikely]] return false;
    const ConstByteView bytes(memory_->cpu);
    const uint64_t pitch = uint64_t{layout_.level[0].nblk_x} * 4;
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
  bool write_pixels(ArrayView<const uint32_t> pixels_in) override {
    if (!colour() || pixels_in.size() != pixels()) [[unlikely]] return false;
    const uint64_t pitch = uint64_t{layout_.level[0].nblk_x} * 4;
    const bool swap = desc_.format == g::Format::R8G8B8A8Unorm;
    uint64_t at = 0;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t p = pixels_in[at++];
        store32(memory_->cpu, y * pitch + uint64_t{x} * 4, swap ? swap_red_blue(p) : p);
      }
    }
    return true;
  }
  bool colour() const { return colour_format(desc_.format); }
  uint64_t pixels() const { return uint64_t{desc_.extent.width} * desc_.extent.height; }
  const g::ImageDesc& desc() const { return desc_; }
  AmdEvergreenGdMemory* memory() const { return memory_; }
  const surface::SurfaceLayout& layout() const { return layout_; }

 private:
  g::ImageDesc desc_;
  AmdEvergreenGdMemory* memory_;
  surface::SurfaceLayout layout_;
};

class AmdEvergreenGdShader final : public g::IShaderModule {
 public:
  AmdEvergreenGdShader(allocators::IAllocator& allocator, g::ShaderStage stage) : text_(allocator), stage_(stage) {}
  g::ShaderStage stage() const override { return stage_; }
  ByteBuffer& text() { return text_; }
  StringView source() const { return StringView(reinterpret_cast<const char*>(text_.view().data()), text_.view().size()); }

 private:
  ByteBuffer text_;
  g::ShaderStage stage_;
};

struct GdAttribute {
  uint32_t location = 0, slot = 0, offset = 0, format = 0, components = 0;
};

class AmdEvergreenGdPipeline final : public g::IPipeline {
 public:
  AmdEvergreenGdPipeline() = default;
  uint32_t constant_bytes() const override {
    const uint32_t rows = vs.constant_rows > ps.constant_rows ? vs.constant_rows : ps.constant_rows;
    return rows * 16;
  }
  AmdEvergreenGdMemory* code = nullptr;
  uint64_t vs_address = 0, ps_address = 0;
  gpu::ShaderMetadata vs, ps;
  GdAttribute attributes[kGdVertexAttributes];
  uint32_t attribute_count = 0;
  uint32_t strides[kGdVertexBuffers] = {};
  uint32_t color_targets = 1;
  g::GraphicsPipelineDesc desc;   // the rasterizer, depth, stencil and blend state as given
};

// --- The device --------------------------------------------------------------------------------------------------------------

struct AmdEvergreenGraphicsDevice::Pass {
  bool active = false;
  AmdEvergreenGdImage* color[kGdColorTargets] = {};
  uint32_t color_count = 0;
  AmdEvergreenGdImage* depth = nullptr;
  uint32_t width = 0, height = 0;
  g::Format format = g::Format::Undefined;
};

struct AmdEvergreenGraphicsDevice::Draw {
  const AmdEvergreenGdPipeline* pipeline = nullptr;
  AmdEvergreenGdBuffer* vertex[kGdVertexBuffers] = {};
  uint64_t vertex_offset[kGdVertexBuffers] = {};
  AmdEvergreenGdBuffer* index = nullptr;
  uint64_t index_offset = 0;
  g::IndexType index_type = g::IndexType::Uint16;
  bool viewport_set = false;
  uint32_t viewport[6] = {};      // x, y, width, height, min depth, max depth (float bits)
  bool scissor_set = false;
  g::Rect2D scissor;
  AmdEvergreenGdImage* texture[kGdTextureUnits] = {};
  g::SamplerDesc sampler[kGdTextureUnits];
  ConstByteView constants;
  g::PrimitiveTopology topology = g::PrimitiveTopology::TriangleList;
};

AmdEvergreenGraphicsDevice::AmdEvergreenGraphicsDevice(allocators::IAllocator& allocator, AmdEvergreenGdBackend& backend,
                                                       uint32_t stream_dwords, uint64_t upload_bytes)
    : allocator_(allocator),
      backend_(backend),
      chip_(backend.chip()),
      compiler_(allocator, backend.chip()),
      flusher_(backend.chip()),
      gprs_(backend.chip()),
      stream_dwords_(stream_dwords),
      upload_bytes_(upload_bytes),
      buffers_(allocator),
      images_(allocator),
      shaders_(allocator),
      pipelines_(allocator),
      recorders_(allocator) {
  (void)name_.append("AMD Radeon (");
  (void)name_.append(chip_.name());
  (void)name_.append(")");
}

AmdEvergreenGraphicsDevice::~AmdEvergreenGraphicsDevice() { release(); }

void AmdEvergreenGraphicsDevice::release() {
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) backend_.release(buffers_.element(cursor)->memory());
  for (bool more = images_.first(&cursor); more; more = images_.next(&cursor)) backend_.release(images_.element(cursor)->memory());
  for (bool more = pipelines_.first(&cursor); more; more = pipelines_.next(&cursor)) backend_.release(pipelines_.element(cursor)->code);
  buffers_.clear();
  images_.clear();
  pipelines_.clear();
  shaders_.clear();
  recorders_.clear();
  if (ib_) backend_.release(ib_);
  if (upload_) backend_.release(upload_);
  ib_ = upload_ = nullptr;
  ready_ = false;
}

bool AmdEvergreenGraphicsDevice::initialize() {
  if (ready_) return true;
  if (!surface::decode_tile_config(backend_.tile_config(), &tiling_)) [[unlikely]] return false;
  if (stream_dwords_ < kGdDrawReserve * 2 || upload_bytes_ < 4096) [[unlikely]] return false;
  ib_ = backend_.allocate(uint64_t{stream_dwords_} * 4);
  upload_ = backend_.allocate(upload_bytes_);
  if (!ib_ || !upload_ || ib_->cpu.size() < uint64_t{stream_dwords_} * 4 || upload_->cpu.size() < upload_bytes_) [[unlikely]] {
    release();
    return false;
  }
  ready_ = true;
  return true;
}

g::DeviceInfo AmdEvergreenGraphicsDevice::info() const {
  g::DeviceInfo d;
  d.name = name_.c_str();
  d.kind = g::DeviceKind::Gpu;
  d.accelerated = true;
  d.max_push_constant_bytes = kGdConstantBytes;
  d.features = g::kFeatureBlendState | g::kFeatureLines | g::kFeatureMultipleTargets | g::kFeatureIndependentBlend | g::kFeatureAddressModes;
  d.limits.vertex_attributes = kGdVertexAttributes;
  d.limits.varyings = kGdVaryings;
  d.limits.texture_units = kGdTextureUnits;
  d.limits.color_targets = kGdColorTargets;
  d.limits.vertex_buffers = kGdVertexBuffers;
  d.limits.stencil = true;
  d.blend_constant = true;
  return d;
}

AmdEvergreenGdImage* AmdEvergreenGraphicsDevice::own_image(g::IImage* image) {
  auto* mine = static_cast<AmdEvergreenGdImage*>(image);
  return image && images_.contains(mine) ? mine : nullptr;
}
AmdEvergreenGdBuffer* AmdEvergreenGraphicsDevice::own_buffer(g::IBuffer* buffer) {
  auto* mine = static_cast<AmdEvergreenGdBuffer*>(buffer);
  return buffer && buffers_.contains(mine) ? mine : nullptr;
}

const AmdEvergreenGdMemory* AmdEvergreenGraphicsDevice::memory_of(const g::IBuffer* buffer) const {
  const auto* mine = static_cast<const AmdEvergreenGdBuffer*>(buffer);
  return buffer && buffers_.contains(mine) ? mine->memory() : nullptr;
}
const AmdEvergreenGdMemory* AmdEvergreenGraphicsDevice::memory_of(const g::IImage* image) const {
  const auto* mine = static_cast<const AmdEvergreenGdImage*>(image);
  return image && images_.contains(mine) ? mine->memory() : nullptr;
}
const AmdEvergreenGdMemory* AmdEvergreenGraphicsDevice::code_of(const g::IPipeline* pipeline) const {
  const auto* mine = static_cast<const AmdEvergreenGdPipeline*>(pipeline);
  return pipeline && pipelines_.contains(mine) ? mine->code : nullptr;
}
const surface::SurfaceLayout* AmdEvergreenGraphicsDevice::layout_of(const g::IImage* image) const {
  const auto* mine = static_cast<const AmdEvergreenGdImage*>(image);
  return image && images_.contains(mine) ? &mine->layout() : nullptr;
}

g::IBuffer* AmdEvergreenGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  constexpr uint32_t kTaken = g::kBufferVertex | g::kBufferIndex;
  if (!ready_ || size == 0 || (usage & ~kTaken) != 0 || size > (uint64_t{1} << 32)) [[unlikely]] return nullptr;
  AmdEvergreenGdMemory* memory = backend_.allocate(size);
  if (!memory) [[unlikely]] return nullptr;
  AmdEvergreenGdBuffer* buffer = buffers_.emplace(memory, size, usage);
  if (!buffer) [[unlikely]] {
    backend_.release(memory);
    return nullptr;
  }
  return buffer;
}

void AmdEvergreenGraphicsDevice::destroy_buffer(g::IBuffer* buffer) {
  AmdEvergreenGdBuffer* mine = own_buffer(buffer);
  if (!mine) return;
  backend_.release(mine->memory());
  (void)buffers_.erase(mine);
}

g::IImage* AmdEvergreenGraphicsDevice::create_image(const g::ImageDesc& desc) {
  if (!ready_) [[unlikely]] return nullptr;
  const g::Extent2D e = desc.extent;
  if (e.width == 0 || e.height == 0 || e.width > surface::kMaxDimension || e.height > surface::kMaxDimension) [[unlikely]] return nullptr;
  if (desc.mip_levels != 1 || desc.kind != g::TextureKind::Texture2D || desc.layers != 1 || desc.samples != 1 || desc.centre_samples)
      [[unlikely]] {
    return nullptr;
  }
  surface::SurfaceRequest request;
  request.width = e.width;
  request.height = e.height;
  request.bpe = 4;
  request.cayman = chip_.cayman_path();
  request.choose_2d = true;   // the 2D parameters (sanity values for these 1D and linear surfaces)
  if (colour_format(desc.format)) {
    constexpr uint32_t kColourUsage = g::kImageColorAttachment | g::kImageSampled | g::kImagePresent;
    if (desc.stencil || desc.usage == 0 || (desc.usage & ~kColourUsage) != 0) [[unlikely]] return nullptr;
    request.mode = surface::ArrayMode::LinearAligned;   // the CPU reads and writes the rows
  } else if (desc.format == g::Format::D32Float) {
    if (desc.usage != g::kImageDepthAttachment) [[unlikely]] return nullptr;   // sampled depth is not offered (limits.sampled_depth)
    request.mode = surface::ArrayMode::Tiled1D;          // depth surfaces are never linear (11.3)
    request.depth_surface = true;
    request.has_stencil = desc.stencil;
  } else {
    return nullptr;
  }
  surface::SurfaceLayout layout;
  if (surface::layout_surface(tiling_, request, &layout) != surface::SurfaceError::Ok) [[unlikely]] return nullptr;
  if (layout.base_alignment > 4096 || layout.total_bytes == 0) [[unlikely]] return nullptr;   // the backend aligns to 4 KiB
  AmdEvergreenGdMemory* memory = backend_.allocate(layout.total_bytes);
  if (!memory) [[unlikely]] return nullptr;
  AmdEvergreenGdImage* image = images_.emplace(desc, memory, layout);
  if (!image) [[unlikely]] {
    backend_.release(memory);
    return nullptr;
  }
  return image;
}

void AmdEvergreenGraphicsDevice::destroy_image(g::IImage* image) {
  AmdEvergreenGdImage* mine = own_image(image);
  if (!mine) return;
  backend_.release(mine->memory());
  (void)images_.erase(mine);
}

g::IShaderModule* AmdEvergreenGraphicsDevice::create_shader_module(const g::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (desc.stage != g::ShaderStage::Vertex && desc.stage != g::ShaderStage::Fragment) [[unlikely]] {
    shader_message_ = "only vertex and fragment programs";
    return nullptr;
  }
  if (!desc.tgsi) [[unlikely]] {
    shader_message_ = "no TGSI text";
    return nullptr;
  }
  // The device-filled constant block (sampler comparisons, rasterizer values) and storage are not offered.
  if (desc.sampler_constants || desc.rasterizer_ordered || desc.writes_coverage || desc.sample_shading || desc.writes_point_size)
      [[unlikely]] {
    shader_message_ = "a shader feature this device does not offer";
    return nullptr;
  }
  AmdEvergreenGdShader* shader = shaders_.emplace(allocator_, desc.stage);
  if (!shader) [[unlikely]] return nullptr;
  const StringView text(desc.tgsi);
  if (!shader->text().append(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()))) [[unlikely]] {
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

void AmdEvergreenGraphicsDevice::destroy_shader_module(g::IShaderModule* module) {
  auto* mine = static_cast<AmdEvergreenGdShader*>(module);
  if (module && shaders_.contains(mine)) (void)shaders_.erase(mine);
}

g::IPipeline* AmdEvergreenGraphicsDevice::create_graphics_pipeline(const g::GraphicsPipelineDesc& desc) {
  shader_message_ = "";
  auto* vs = const_cast<AmdEvergreenGdShader*>(static_cast<const AmdEvergreenGdShader*>(desc.vertex_shader));
  auto* fs = const_cast<AmdEvergreenGdShader*>(static_cast<const AmdEvergreenGdShader*>(desc.fragment_shader));
  if (!ready_ || !vs || !fs || !shaders_.contains(vs) || !shaders_.contains(fs) || vs->stage() != g::ShaderStage::Vertex ||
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
  // Blending: every factor the targets use must have a code.
  const uint32_t blend_states = desc.independent_blend ? desc.color_target_count : 1;
  for (uint32_t t = 0; t < blend_states; ++t) {
    const g::BlendState& b = t == 0 ? desc.blend : desc.target_blend[t - 1];
    if (!b.custom || !b.enable) continue;
    uint32_t code = 0;
    if (!gd::blend_factor_code(b.src_color, false, &code) || !gd::blend_factor_code(b.dst_color, false, &code) ||
        !gd::blend_factor_code(b.src_alpha, true, &code) || !gd::blend_factor_code(b.dst_alpha, true, &code)) [[unlikely]] {
      shader_message_ = "dual-source blending is not offered";
      return nullptr;
    }
  }

  AmdEvergreenGdPipeline* p = pipelines_.emplace();
  if (!p) [[unlikely]] return nullptr;
  p->desc = desc;
  p->color_targets = desc.color_target_count;
  for (uint32_t s = 0; s < kGdVertexBuffers; ++s) {
    p->strides[s] = s == 0 ? desc.vertex_stride : desc.slot_strides[s];
    if (p->strides[s] > kGdMaxStride) [[unlikely]] {
      (void)pipelines_.erase(p);
      return nullptr;
    }
  }
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const g::VertexAttribute& a = desc.attributes[i];
    GdAttribute& out = p->attributes[i];
    if (a.location >= kGdVertexAttributes || a.slot >= kGdVertexBuffers || a.per_instance || (locations >> a.location & 1u) ||
        !gd::vertex_format_code(a.format, &out.format, &out.components) || (a.offset & 3u) != 0) [[unlikely]] {
      (void)pipelines_.erase(p);
      return nullptr;
    }
    locations |= 1u << a.location;
    out.location = a.location;
    out.slot = a.slot;
    out.offset = a.offset;
  }
  p->attribute_count = desc.attribute_count;

  // Both programs, the fragment one with the pipeline's target count.
  gpu::ShaderBinary vs_binary(allocator_), ps_binary(allocator_);
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Vertex;
  source.text = vs->source();
  gpu::ShaderOptions options;
  if (compiler_.compile(source, options, vs_binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = vs_binary.message;
    (void)pipelines_.erase(p);
    return nullptr;
  }
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = fs->source();
  options.color_targets = desc.color_target_count;
  if (compiler_.compile(source, options, ps_binary) != gpu::ShaderError::None) [[unlikely]] {
    shader_message_ = ps_binary.message;
    (void)pipelines_.erase(p);
    return nullptr;
  }
  // Every input the vertex program fetches needs an attribute; the samplers it reads are texture units.
  if ((vs_binary.metadata.attributes_used & ~locations) != 0 || vs_binary.metadata.samplers_used != 0 ||
      (ps_binary.metadata.samplers_used >> kGdTextureUnits) != 0 || ps_binary.metadata.target[shader_target::kParamCount] > 16)
      [[unlikely]] {
    shader_message_ = "a vertex input without an attribute, or a vertex program that samples";
    (void)pipelines_.erase(p);
    return nullptr;
  }
  p->vs = vs_binary.metadata;
  p->ps = ps_binary.metadata;

  const uint64_t vs_bytes = vs_binary.code.view().size(), ps_bytes = ps_binary.code.view().size();
  const uint64_t ps_offset = (vs_bytes + kGdCodeAlignment - 1) & ~uint64_t{kGdCodeAlignment - 1};
  p->code = backend_.allocate(ps_offset + ps_bytes);
  ByteView vs_part, ps_part;
  if (!p->code || !p->code->cpu.try_subview(0, vs_bytes, &vs_part) || !p->code->cpu.try_subview(ps_offset, ps_bytes, &ps_part) ||
      !vs_part.copy_from(vs_binary.code.view()) || !ps_part.copy_from(ps_binary.code.view())) [[unlikely]] {
    if (p->code) backend_.release(p->code);
    (void)pipelines_.erase(p);
    return nullptr;
  }
  p->vs_address = p->code->gpu_address;
  p->ps_address = p->code->gpu_address + ps_offset;
  return p;
}

void AmdEvergreenGraphicsDevice::destroy_pipeline(g::IPipeline* pipeline) {
  auto* mine = static_cast<AmdEvergreenGdPipeline*>(pipeline);
  if (!pipeline || !pipelines_.contains(mine)) return;
  backend_.release(mine->code);
  (void)pipelines_.erase(mine);
}

g::ICommandBuffer* AmdEvergreenGraphicsDevice::create_command_buffer() { return recorders_.emplace(allocator_, kGdConstantBytes); }

void AmdEvergreenGraphicsDevice::destroy_command_buffer(g::ICommandBuffer* commands) {
  auto* mine = static_cast<AmdEvergreenGdCommands*>(commands);
  if (commands && recorders_.contains(mine)) (void)recorders_.erase(mine);
}

// --- The IB ------------------------------------------------------------------------------------------------------------------

bool AmdEvergreenGraphicsDevice::room(uint64_t words) const { return words <= uint64_t{stream_dwords_} - used_; }

bool AmdEvergreenGraphicsDevice::put_writes() {
  // The view is of writes_ itself: it is emptied only after the packets are written.
  const ArrayView<const StateWrite> list = writes_.view();
  const uint32_t words = state_writes_words(list);
  bool ok = !writes_.overflowed() && words != 0;
  if (ok && !room(words)) [[unlikely]] {
    writes_ = StateWrites();
    return fail(AmdEvergreenGdFailure::OutOfMemory);
  }
  if (ok) {
    AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
    ok = emit_state_writes(out, list) && out.used() == words;
  }
  writes_ = StateWrites();
  if (!ok) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  used_ += words;
  return true;
}

bool AmdEvergreenGraphicsDevice::begin_stream() {
  used_ = 0;
  upload_used_ = 0;
  gprs_ = AmdEvergreenGprAllocator(chip_);
  const uint32_t start_words = start_state_words(chip_, false);
  if (start_words == 0 || !room(start_words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  AmdEvergreenWordWriter start(words_of(ib_->cpu).subview(0, start_words));
  if (!emit_start_state(start, chip_, false)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  used_ = start.used();
  // What the CPU wrote since the last IB (vertex data, textures, constants) must not be read from stale cache lines.
  shader_state::FlushRequest invalidate;
  invalidate.constants = invalidate.vertex_buffers = invalidate.textures = true;
  const uint32_t words = flusher_.flush_words(invalidate);
  if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
  if (!flusher_.emit_flush(out, invalidate)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  used_ += out.used();
  return true;
}

bool AmdEvergreenGraphicsDevice::flush() {
  // The closing flush: the colour and depth caches written back, so that the CPU and the next IB see the pixels.
  shader_state::FlushRequest close;
  close.ps_partial_flush = close.wait_3d_idle = true;
  close.color_targets = kAllTargets;
  close.depth = true;
  const uint32_t words = flusher_.flush_words(close);
  if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
  if (!flusher_.emit_flush(out, close)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  used_ += out.used();
  if (!backend_.running()) [[unlikely]] return fail(AmdEvergreenGdFailure::NotRunning);
  ++batches_;
  if (!backend_.execute(ib_->gpu_address, used_)) [[unlikely]] return fail(AmdEvergreenGdFailure::GpuFailed);
  used_ = 0;
  upload_used_ = 0;
  return true;
}

bool AmdEvergreenGraphicsDevice::flush_if_full(Pass& p, bool force) {
  if (!force && room(kGdDrawReserve)) return true;
  if (!flush() || !begin_stream()) [[unlikely]] return false;
  return !p.active || emit_pass_state(p);
}

// --- Submission --------------------------------------------------------------------------------------------------------------

bool AmdEvergreenGraphicsDevice::submit(g::ICommandBuffer* commands) {
  failure_ = AmdEvergreenGdFailure::None;
  failure_line_ = 0;
  auto* mine = static_cast<AmdEvergreenGdCommands*>(commands);
  if (!commands || !recorders_.contains(mine) || !mine->end()) [[unlikely]] return fail(AmdEvergreenGdFailure::NotRecorded);
  if (!ready_ || !backend_.running()) [[unlikely]] return fail(AmdEvergreenGdFailure::NotRunning);
  const bool ok = translate(*mine);
  used_ = 0;
  upload_used_ = 0;
  if (!ok) [[unlikely]] return false;
  ++submits_;
  return true;
}

bool AmdEvergreenGraphicsDevice::translate(const AmdEvergreenGdCommands& recording) {
  if (!begin_stream()) [[unlikely]] return false;
  Pass p;
  Draw d;
  const ConstByteView constants = recording.constants();
  for (const g::RecordedCommand c : recording.commands()) {
    switch (c.type) {
      case g::RecordedCommandType::BeginRenderPass:
        if (p.active) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
        if (!begin_pass(p, c.pass)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::EndRenderPass: {
        if (!p.active) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
        // What the pass drew is written back and the texture and vertex caches dropped, so a later pass may sample it.
        shader_state::FlushRequest end;
        end.ps_partial_flush = end.wait_3d_idle = true;
        end.color_targets = (1u << p.color_count) - 1;
        end.depth = p.depth != nullptr;
        end.textures = end.vertex_buffers = true;
        const uint32_t words = flusher_.flush_words(end);
        if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
        AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
        if (!flusher_.emit_flush(out, end)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
        used_ += out.used();
        p = Pass();
        break;
      }
      case g::RecordedCommandType::BindPipeline: {
        const auto* pipeline = static_cast<const AmdEvergreenGdPipeline*>(c.pipeline);
        if (!pipeline || !pipelines_.contains(pipeline)) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
        d.pipeline = pipeline;
        break;
      }
      case g::RecordedCommandType::BindVertexBuffer: {
        if (c.unit >= kGdVertexBuffers) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
        AmdEvergreenGdBuffer* buffer = own_buffer(c.buffer);
        if (c.buffer && !buffer) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
        d.vertex[c.unit] = buffer;
        d.vertex_offset[c.unit] = c.offset;
        break;
      }
      case g::RecordedCommandType::BindIndexBuffer: {
        AmdEvergreenGdBuffer* buffer = own_buffer(c.buffer);
        if (c.buffer && !buffer) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
        d.index = buffer;
        d.index_offset = c.offset;
        d.index_type = c.index_type;
        break;
      }
      case g::RecordedCommandType::PushConstants: {
        ConstByteView pushed;
        if (!constants.try_subview(c.constants_offset, c.constants_size, &pushed)) [[unlikely]] {
          return fail(AmdEvergreenGdFailure::NotRecorded);
        }
        d.constants = pushed;
        break;
      }
      case g::RecordedCommandType::BindTexture: {
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(AmdEvergreenGdFailure::TextureRefused);
        AmdEvergreenGdImage* image = own_image(c.image);
        if (c.image && (!image || !image->colour() || (image->desc().usage & g::kImageSampled) == 0)) [[unlikely]] {
          return fail(AmdEvergreenGdFailure::TextureRefused);
        }
        // A view is the image itself or nothing this device has (one level, one layer).
        if (c.has_view && (c.texture_view.kind != g::TextureKind::Texture2D || c.texture_view.base_level != 0 ||
                           c.texture_view.first_layer != 0 || c.texture_view.level_count > 1 || c.texture_view.layer_count > 1))
            [[unlikely]] {
          return fail(AmdEvergreenGdFailure::TextureRefused);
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
      case g::RecordedCommandType::SetTopology:
        if (c.topology != g::PrimitiveTopology::TriangleList && c.topology != g::PrimitiveTopology::LineList &&
            c.topology != g::PrimitiveTopology::PointList) [[unlikely]] {
          return fail(AmdEvergreenGdFailure::Unsupported);
        }
        d.topology = c.topology;
        break;
      case g::RecordedCommandType::Draw:
        if (!emit_draw(p, d, c, false)) [[unlikely]] return false;
        break;
      case g::RecordedCommandType::DrawIndexed:
        if (!emit_draw(p, d, c, true)) [[unlikely]] return false;
        break;
      default:
        return fail(AmdEvergreenGdFailure::Unsupported);
    }
  }
  if (p.active) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  return flush();
}

bool AmdEvergreenGraphicsDevice::begin_pass(Pass& p, const g::RenderPassBegin& pass) {
  Pass next;
  if (pass.color_target_count > kGdColorTargets) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  for (uint32_t n = 0; n <= g::kMaxColorTargets; ++n) {
    if (pass.first_layer[n] != 0 || pass.level[n] != 0) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  }
  const uint32_t count = pass.color ? pass.color_target_count : 0;
  for (uint32_t i = 0; i < count; ++i) {
    g::IImage* given = i == 0 ? pass.color : pass.extra_colors[i - 1];
    AmdEvergreenGdImage* image = own_image(given);
    if (!image || !image->colour() || (image->desc().usage & g::kImageColorAttachment) == 0) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::BadPass);
    }
    if (i == 0) next.format = image->desc().format;
    if (image->desc().format != next.format) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
    next.color[i] = image;
  }
  next.color_count = count;
  if (pass.depth) {
    next.depth = own_image(pass.depth);
    if (!next.depth || next.depth->desc().format != g::Format::D32Float) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  }
  const AmdEvergreenGdImage* first = count ? next.color[0] : next.depth;
  if (!first) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  next.width = first->desc().extent.width;
  next.height = first->desc().extent.height;
  for (uint32_t i = 0; i < count; ++i) {
    if (next.color[i]->desc().extent.width != next.width || next.color[i]->desc().extent.height != next.height) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::BadPass);
    }
  }
  if (next.depth && (next.depth->desc().extent.width != next.width || next.depth->desc().extent.height != next.height)) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::BadPass);
  }
  next.active = true;
  p = next;
  if (!flush_if_full(p, false) || !emit_clears(p, pass)) [[unlikely]] return false;
  return emit_pass_state(p);
}

bool AmdEvergreenGraphicsDevice::emit_clears(Pass& p, const g::RenderPassBegin& pass) {
  const bool colour = pass.clear_color && p.color_count != 0;
  const bool depth = pass.clear_depth && p.depth;
  const bool stencil = pass.clear_stencil && p.depth && p.depth->layout().has_stencil;
  if (!colour && !depth && !stencil) return true;
  // Whatever the colour and depth caches hold of the targets goes back first, so it cannot land over the fill.
  shader_state::FlushRequest before;
  before.ps_partial_flush = before.wait_3d_idle = true;
  before.color_targets = kAllTargets;
  before.depth = true;
  uint64_t words = flusher_.flush_words(before);
  if (colour) {
    for (uint32_t i = 0; i < p.color_count; ++i) words += pm4::cp_dma_words(p.color[i]->layout().bytes);
  }
  if (depth) words += pm4::cp_dma_words(p.depth->layout().bytes);
  if (stencil) words += pm4::cp_dma_words(p.depth->layout().stencil_level[0].bytes);
  if (!room(words)) {
    if (!flush() || !begin_stream()) [[unlikely]] return false;
    if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  }
  AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
  if (!flusher_.emit_flush(out, before)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  if (colour) {
    const uint32_t rgba[4] = {bits_of(pass.clear_color_value.x), bits_of(pass.clear_color_value.y), bits_of(pass.clear_color_value.z),
                              bits_of(pass.clear_color_value.w)};
    const uint32_t value = gd::pack_color(p.format, rgba);
    for (uint32_t i = 0; i < p.color_count; ++i) {
      if (!pm4::emit_cp_dma_clear(out, p.color[i]->memory()->gpu_address, value, p.color[i]->layout().bytes)) [[unlikely]] {
        return fail(AmdEvergreenGdFailure::StateRefused);
      }
    }
  }
  if (depth && !pm4::emit_cp_dma_clear(out, p.depth->memory()->gpu_address, bits_of(pass.clear_depth_value), p.depth->layout().bytes))
      [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  if (stencil) {
    const uint32_t s = pass.clear_stencil_value;
    const uint64_t at = p.depth->memory()->gpu_address + p.depth->layout().stencil_offset;
    if (!pm4::emit_cp_dma_clear(out, at, s * 0x01010101u, p.depth->layout().stencil_level[0].bytes)) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::StateRefused);
    }
  }
  if (out.overflowed()) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  used_ += out.used();
  return true;
}

bool AmdEvergreenGraphicsDevice::emit_pass_state(const Pass& p) {
  for (uint32_t i = 0; i < kGdColorTargets; ++i) {
    framebuffer::FbError e = framebuffer::FbError::Ok;
    if (i < p.color_count) {
      framebuffer::ColorTarget t;
      t.layout = &p.color[i]->layout();
      t.base = p.color[i]->memory()->gpu_address;
      t.format = colour_of(p.format);
      e = framebuffer::build_color_target(chip_, tiling_, i, t, &writes_);
    } else {
      e = framebuffer::build_unused_color_target(i, &writes_);
    }
    if (e != framebuffer::FbError::Ok) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  }
  if (!put_writes()) [[unlikely]] return false;
  framebuffer::FbError e = framebuffer::FbError::Ok;
  if (p.depth) {
    framebuffer::DepthTarget t;
    t.layout = &p.depth->layout();
    t.base = p.depth->memory()->gpu_address;
    t.format = framebuffer::DepthFormat::Z32Float;
    t.stencil = p.depth->layout().has_stencil;
    e = framebuffer::build_depth_target(chip_, tiling_, t, &writes_);
  } else {
    e = framebuffer::build_null_depth_target(&writes_);
  }
  framebuffer::MsaaState msaa;
  if (e == framebuffer::FbError::Ok) e = framebuffer::build_window_scissor(chip_, p.width, p.height, &writes_);
  if (e == framebuffer::FbError::Ok) e = framebuffer::build_msaa_state(chip_, msaa, &writes_);
  if (e == framebuffer::FbError::Ok) e = framebuffer::build_db_control(chip_, framebuffer::DbControlState{}, &writes_);
  if (e == framebuffer::FbError::Ok) {
    e = framebuffer::build_raster_state(chip_, true, 16, 16, false, false, false, &writes_);   // one-pixel points and lines
  }
  if (e != framebuffer::FbError::Ok) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  // Every sample of every pixel may be written (PA_SC_AA_MASK; Cayman splits it per pixel of the 2x2 quad).
  if (chip_.cayman_path()) writes_.add(st::kCmPaScAaMaskX0y0X1y0, 0xFFFFFFFFu);
  writes_.add(st::kPaScAaMask, 0xFFFFFFFFu);
  writes_.add(st::kPaScModeCntl0, st::kPaScModeCntl0_VportScissorEnable.place(1));
  return put_writes();
}

bool AmdEvergreenGraphicsDevice::emit_draw(Pass& p, Draw& d, const g::RecordedCommand& c, bool indexed) {
  if (!p.active || !d.pipeline) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
  const AmdEvergreenGdPipeline& pipe = *d.pipeline;
  if (pipe.color_targets > (p.color_count ? p.color_count : 1)) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
  if (c.count == 0 || c.instance_count == 0) return true;   // nothing to draw
  for (uint32_t i = 0; i < pipe.attribute_count; ++i) {
    if (!d.vertex[pipe.attributes[i].slot]) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
  }
  // The index buffer range of the draw.
  uint64_t index_address = 0;
  if (indexed) {
    if (!d.index) [[unlikely]] return fail(AmdEvergreenGdFailure::BadDraw);
    const uint64_t size = d.index_type == g::IndexType::Uint32 ? 4 : 2;
    const uint64_t start = d.index_offset + uint64_t{c.first} * size, bytes = uint64_t{c.count} * size;
    if (d.index_offset > d.index->size() || start > d.index->size() || bytes > d.index->size() - start || (start & (size - 1)) != 0)
        [[unlikely]] {
      return fail(AmdEvergreenGdFailure::StateRefused);
    }
    index_address = d.index->memory()->gpu_address + start;
  }
  if (!flush_if_full(p, false)) [[unlikely]] return false;

  // The pushed constants, in the upload area for this draw (CONST[n] of both programs; zeros past what was pushed).
  const uint32_t rows = pipe.vs.constant_rows > pipe.ps.constant_rows ? pipe.vs.constant_rows : pipe.ps.constant_rows;
  // ALU_CONST_BUFFER_SIZE counts 256-byte units (16 constants), so the slot is a whole number of them: the hardware may read all of it.
  constexpr uint64_t kUnit = shader_state::kConstantBufferUnitBytes;
  const uint64_t const_bytes = ((rows ? uint64_t{rows} * 16 : 16) + kUnit - 1) & ~(kUnit - 1);
  uint64_t at = (upload_used_ + kUnit - 1) & ~(kUnit - 1);
  if (at > upload_bytes_ || const_bytes > upload_bytes_ - at) {
    if (!flush_if_full(p, true)) [[unlikely]] return false;
    at = 0;
    if (const_bytes > upload_bytes_) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  }
  ByteView slot;
  if (!upload_->cpu.try_subview(at, const_bytes, &slot)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  slot.fill(0);
  const uint64_t pushed = d.constants.size() < const_bytes ? d.constants.size() : const_bytes;
  if (pushed && !slot.first(pushed).copy_from(d.constants.first(pushed))) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  upload_used_ = at + const_bytes;

  if (!emit_draw_state(p, d, upload_->gpu_address + at) || !emit_textures(pipe, d) || !emit_vertex_buffers(pipe, d)) [[unlikely]] {
    return false;
  }
  // GPRs (11.1a): the plain VS/PS pipeline has no hull shader; the allocator writes a new configuration only on a change.
  GprSplit needs;
  needs.ps = static_cast<uint8_t>(pipe.ps.target[shader_target::kNumGprs]);
  needs.vs = static_cast<uint8_t>(pipe.vs.target[shader_target::kNumGprs]);
  const GprUpdate update = gprs_.prepare_draw(false, needs);
  if (update == GprUpdate::Refused) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  if (update == GprUpdate::Changed) {
    const uint32_t words = gprs_.config_words();
    if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
    AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
    if (!gprs_.emit_config(out)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
    used_ += out.used();
  }

  // The draw (R600R700.md 11.8): primitive type, index offsets, base vertex and first instance, instances, the draw packet.
  uint32_t prim = st::kVgtPrimitiveType_DiPtTrilist;
  if (d.topology == g::PrimitiveTopology::LineList) prim = st::kVgtPrimitiveType_DiPtLinelist;
  if (d.topology == g::PrimitiveTopology::PointList) prim = st::kVgtPrimitiveType_DiPtPointlist;
  writes_.add(st::kVgtMultiPrimIbResetEn, 0);
  writes_.add(st::kVgtIndxOffset, 0);
  writes_.add(st::kSqVtxBaseVtxLoc, indexed ? static_cast<uint32_t>(c.vertex_offset) : c.first);
  writes_.add(st::kSqVtxStartInstLoc, c.first_instance);
  if (!put_writes()) [[unlikely]] return false;
  const uint32_t words = pm4::kSetConfigRegWords + kNumInstancesWords + (indexed ? kIndexTypeWords + kDrawIndexWords : kDrawAutoWords);
  if (!room(words)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words));
  if (!pm4::emit_set_config_reg(out, st::kVgtPrimitiveType, prim)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  out.write(pm4::type3(st::kPkt3NumInstances, 1));
  out.write(c.instance_count);
  if (indexed) {
    out.write(pm4::type3(st::kPkt3IndexType, 1));
    out.write(d.index_type == g::IndexType::Uint32 ? 1u : 0u);   // little-endian indices: no swap (bits 3:2 zero)
    out.write(pm4::type3(st::kPkt3DrawIndex, 4));
    out.write(static_cast<uint32_t>(index_address));
    out.write(static_cast<uint32_t>(index_address >> 32) & 0xFFu);
    out.write(c.count);
    out.write(kDrawInitiatorDma);
  } else {
    out.write(pm4::type3(st::kPkt3DrawIndexAuto, 2));
    out.write(c.count);
    out.write(kDrawInitiatorAuto);
  }
  if (out.overflowed()) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  used_ += out.used();
  return true;
}

bool AmdEvergreenGraphicsDevice::emit_draw_state(const Pass& p, const Draw& d, uint64_t constants_address) {
  const AmdEvergreenGdPipeline& pipe = *d.pipeline;
  const g::GraphicsPipelineDesc& desc = pipe.desc;
  const gpu::ShaderMetadata& vs = pipe.vs;
  const gpu::ShaderMetadata& ps = pipe.ps;

  // 11.6: the two programs, the stage enables, the PS exports.
  shader_state::ShaderProgram program;
  program.address = pipe.vs_address;
  program.num_gprs = vs.target[shader_target::kNumGprs];
  program.stack_size = vs.target[shader_target::kStackSize];
  if (shader_state::build_shader_program(HwStage::VS, program, &writes_) != shader_state::StateError::Ok) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  program.address = pipe.ps_address;
  program.num_gprs = ps.target[shader_target::kNumGprs];
  program.stack_size = ps.target[shader_target::kStackSize];
  if (shader_state::build_shader_program(HwStage::PS, program, &writes_) != shader_state::StateError::Ok) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  uint32_t stages = 0;
  if (!shader_state::shader_stages_en(shader_state::PipelineShape{}, &stages)) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
  writes_.add(st::kVgtShaderStagesEn, stages);
  const uint32_t shader_mask = ps.target[shader_target::kCbShaderMask];
  uint32_t exports = 0;
  for (uint32_t t = 0; t < kGdColorTargets; ++t) exports += (shader_mask >> (4 * t) & 0xFu) != 0;
  writes_.add(st::kSqPgmExportsPs, st::kSqPgmExportsPs_ExportColors.place(exports) | st::kSqPgmExportsPs_ExportZ.place(ps.writes_depth));

  // The SPI linkage the backend computed (AmdEvergreenShaderBackend.hpp, shader_target).
  writes_.add(st::kSpiVsOutConfig, vs.target[shader_target::kSpiVsOutConfig]);
  for (uint32_t i = 0; i < 10; ++i) writes_.add(st::kSpiVsOutId0 + 4 * i, vs.target[shader_target::kSpiVsOutId0 + i]);
  writes_.add(st::kPaClVsOutCntl, vs.target[shader_target::kPaClVsOutCntl]);
  writes_.add(st::kSpiPsInControl0, ps.target[shader_target::kSpiPsInControl0]);
  writes_.add(st::kSpiPsInControl1, ps.target[shader_target::kSpiPsInControl1]);
  writes_.add(st::kSpiBarycCntl, ps.target[shader_target::kSpiBarycCntl]);
  const uint32_t params = ps.target[shader_target::kParamCount];
  for (uint32_t n = 0; n < params; ++n) writes_.add(st::kSpiPsInputCntl0 + 4 * n, ps.target[shader_target::kSpiPsInputCntl0 + n]);
  writes_.add(st::kDbShaderControl, ps.target[shader_target::kDbShaderControl]);
  if (!put_writes()) [[unlikely]] return false;

  // Constant buffer 0 of both stages: the pushed constants.
  const uint32_t rows = vs.constant_rows > ps.constant_rows ? vs.constant_rows : ps.constant_rows;
  const uint64_t const_bytes = rows ? uint64_t{rows} * 16 : 16;   // (rounded up to whole units by build_constant_buffer)
  if (shader_state::build_constant_buffer(Stage::VS, 0, constants_address, const_bytes, &writes_) != shader_state::StateError::Ok ||
      shader_state::build_constant_buffer(Stage::PS, 0, constants_address, const_bytes, &writes_) != shader_state::StateError::Ok)
      [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }

  // 11.5: colour write masks and blending, one state per target (independent blend) or the first for all.
  framebuffer::BlendTarget blend[framebuffer::kFullColorTargets];
  uint32_t write_mask = 0;
  bool constant_used = false;
  const g::BlendState* constant_state = nullptr;
  for (uint32_t t = 0; t < pipe.color_targets; ++t) {
    const g::BlendState& b = (desc.independent_blend && t != 0) ? desc.target_blend[t - 1] : desc.blend;
    write_mask |= (b.custom ? (b.write_mask & 0xFu) : 0xFu) << (4 * t);
    framebuffer::BlendTarget& out = blend[t];
    if (b.custom && b.enable) {
      out.enable = true;
      (void)gd::blend_factor_code(b.src_color, false, &out.color_src);   // checked at create_graphics_pipeline
      (void)gd::blend_factor_code(b.dst_color, false, &out.color_dst);
      (void)gd::blend_factor_code(b.src_alpha, true, &out.alpha_src);
      (void)gd::blend_factor_code(b.dst_alpha, true, &out.alpha_dst);
      out.color_func = gd::blend_op_code(b.color_op);
      out.alpha_func = gd::blend_op_code(b.alpha_op);
      out.separate_alpha = true;
      if (b.uses_constant() && !constant_used) {
        constant_used = true;
        constant_state = &b;
      }
    } else if (!b.custom && (t == 0 || !desc.independent_blend) && desc.alpha_blend) {
      // Source over destination: src_alpha, 1 - src_alpha for colour and alpha.
      out.enable = true;
      out.color_src = out.alpha_src = st::kCbBlend0Control_BlendSrcAlpha;
      out.color_dst = out.alpha_dst = st::kCbBlend0Control_BlendOneMinusSrcAlpha;
      out.separate_alpha = true;
    }
  }
  const framebuffer::CbMode mode = p.color_count ? framebuffer::CbMode::Normal : framebuffer::CbMode::Disable;
  const uint32_t bound = p.color_count ? (1u << p.color_count) - 1 : 0;
  const uint32_t target_mask = framebuffer::target_mask(write_mask, bound, p.color_count, 0);
  if (framebuffer::build_blend_state(mode, framebuffer::kRop3Copy, blend, &writes_) != framebuffer::FbError::Ok ||
      framebuffer::build_target_masks(target_mask, p.color_count ? shader_mask : 0, &writes_) != framebuffer::FbError::Ok) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  if (constant_state) {
    writes_.add(st::kCbBlendRed, bits_of(constant_state->constant[0]));
    writes_.add(st::kCbBlendGreen, bits_of(constant_state->constant[1]));
    writes_.add(st::kCbBlendBlue, bits_of(constant_state->constant[2]));
    writes_.add(st::kCbBlendAlpha, bits_of(constant_state->constant[3]));
  }
  writes_.add(st::kSxAlphaTestControl, 0);
  writes_.add(st::kDbAlphaToMask, framebuffer::db_alpha_to_mask(false, false));

  // 11.3: depth and stencil, against the pass's depth image (none: both off).
  uint32_t depth_control = 0;
  if (p.depth && desc.depth_test) {
    depth_control |= st::kDbDepthControl_ZEnable.place(1) | st::kDbDepthControl_ZWriteEnable.place(desc.depth_write) |
                     st::kDbDepthControl_Zfunc.place(gd::compare_code(desc.depth_compare));
  }
  const g::StencilState& s = desc.stencil;
  const bool stencil = s.enable && p.depth && p.depth->layout().has_stencil;
  if (stencil) {
    // BACKFACE_ENABLE clear: the front state is used for both faces.
    depth_control |= st::kDbDepthControl_StencilEnable.place(1) | st::kDbDepthControl_Stencilfunc.place(gd::compare_code(s.compare)) |
                     st::kDbDepthControl_Stencilfail.place(gd::stencil_op_code(s.fail_op)) |
                     st::kDbDepthControl_Stencilzpass.place(gd::stencil_op_code(s.pass_op)) |
                     st::kDbDepthControl_Stencilzfail.place(gd::stencil_op_code(s.depth_fail_op));
  }
  writes_.add(st::kDbDepthControl, depth_control);
  const uint32_t refmask = st::kDbStencilrefmask_Stencilref.place(s.reference) | st::kDbStencilrefmask_Stencilmask.place(s.compare_mask) |
                           st::kDbStencilrefmask_Stencilwritemask.place(s.write_mask);
  writes_.add(st::kDbStencilrefmask, refmask);
  writes_.add(st::kDbStencilrefmaskBf, refmask);
  if (!put_writes()) [[unlikely]] return false;

  // 11.5 and R600R700.md 11.5: culling and winding on screen (window y runs down, as the screen's), clip space, the viewport.
  const bool triangles = d.topology == g::PrimitiveTopology::TriangleList;
  const bool cull_back = triangles && desc.cull_mode == g::CullMode::Back, cull_front = triangles && desc.cull_mode == g::CullMode::Front;
  writes_.add(st::kPaSuScModeCntl, st::kPaSuScModeCntl_CullFront.place(cull_front) | st::kPaSuScModeCntl_CullBack.place(cull_back) |
                                       st::kPaSuScModeCntl_Face.place(desc.front_face == g::FrontFace::Clockwise));
  writes_.add(st::kPaClClipCntl, st::kPaClClipCntl_DxClipSpaceDef.place(1) | st::kPaClClipCntl_DxLinearAttrClipEna.place(1));
  writes_.add(st::kPaClVteCntl, st::kPaClVteCntl_VportXScaleEna.place(1) | st::kPaClVteCntl_VportXOffsetEna.place(1) |
                                    st::kPaClVteCntl_VportYScaleEna.place(1) | st::kPaClVteCntl_VportYOffsetEna.place(1) |
                                    st::kPaClVteCntl_VportZScaleEna.place(1) | st::kPaClVteCntl_VportZOffsetEna.place(1) |
                                    st::kPaClVteCntl_VtxW0Fmt.place(1));
  // No guard band: primitives are clipped at the viewport (adjust 1.0).
  writes_.add(st::kPaClGbVertClipAdj, kFloatOne);
  writes_.add(st::kPaClGbVertDiscAdj, kFloatOne);
  writes_.add(st::kPaClGbHorzClipAdj, kFloatOne);
  writes_.add(st::kPaClGbHorzDiscAdj, kFloatOne);
  uint32_t vp[6] = {0, 0, 0, 0, kFloatZero, kFloatOne};
  if (d.viewport_set) {
    for (uint32_t i = 0; i < 6; ++i) vp[i] = d.viewport[i];
  } else {
    sf::Env env;
    vp[2] = static_cast<uint32_t>(sf::from_integer(sf::Format::F32, p.width, false, 0, env));
    vp[3] = static_cast<uint32_t>(sf::from_integer(sf::Format::F32, p.height, false, 0, env));
  }
  int32_t vx = 0, vy = 0, vw = 0, vh = 0;
  if (!f_to_int(vp[0], &vx) || !f_to_int(vp[1], &vy) || !f_to_int(vp[2], &vw) || !f_to_int(vp[3], &vh) || vw <= 0 || vh <= 0 ||
      f_nan(vp[4]) || f_nan(vp[5])) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  uint32_t transform[6];
  gd::viewport_transform(vp, transform);
  for (uint32_t i = 0; i < 6; ++i) writes_.add(st::kPaClVportXscale0 + 4 * i, transform[i]);
  const bool depth_ordered = !f_less(vp[5], vp[4]);
  writes_.add(st::kPaScVportZmin0, f_clamp01(depth_ordered ? vp[4] : vp[5]));
  writes_.add(st::kPaScVportZmax0, f_clamp01(depth_ordered ? vp[5] : vp[4]));
  // The scissor: the set one (or the viewport's box) inside the target.
  int64_t x0 = vx, y0 = vy, x1 = int64_t{vx} + vw, y1 = int64_t{vy} + vh;
  if (d.scissor_set) {
    x0 = d.scissor.x;
    y0 = d.scissor.y;
    x1 = int64_t{d.scissor.x} + d.scissor.width;
    y1 = int64_t{d.scissor.y} + d.scissor.height;
  }
  const int64_t w = p.width, h = p.height;
  x0 = x0 < 0 ? 0 : (x0 > w ? w : x0);
  y0 = y0 < 0 ? 0 : (y0 > h ? h : y0);
  x1 = x1 < x0 ? x0 : (x1 > w ? w : x1);
  y1 = y1 < y0 ? y0 : (y1 > h ? h : y1);
  framebuffer::Scissor scissor{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1), static_cast<uint32_t>(y1)};
  if (framebuffer::build_viewport_scissor(chip_, 0, scissor, &writes_) != framebuffer::FbError::Ok) [[unlikely]] {
    return fail(AmdEvergreenGdFailure::StateRefused);
  }
  return put_writes();
}

bool AmdEvergreenGraphicsDevice::emit_textures(const AmdEvergreenGdPipeline& pipe, const Draw& d) {
  const uint32_t used = pipe.ps.samplers_used;
  for (uint32_t u = 0; u < kGdTextureUnits; ++u) {
    if (!(used >> u & 1u)) continue;
    const AmdEvergreenGdImage* image = d.texture[u];
    if (!image) [[unlikely]] return fail(AmdEvergreenGdFailure::TextureRefused);
    shader_state::TextureView view;
    view.layout = &image->layout();
    view.base = image->memory()->gpu_address;
    view.dim = shader_state::TextureDim::Tex2D;
    view.data_format = kFmt8888;
    view.num_format = 0;   // SQ_NUM_FORMAT_NORM
    if (image->desc().format == g::Format::B8G8R8A8Unorm) {
      // Byte 0 is blue: red is the third channel (11.7 DST_SEL).
      view.swizzle[0] = shader_state::kSelZ;
      view.swizzle[2] = shader_state::kSelX;
    }
    shader_state::ResourceWords words;
    uint32_t slot = 0;
    if (shader_state::texture_resource(chip_, tiling_, view, &words) != shader_state::StateError::Ok ||
        !shader_state::resource_slot(Stage::PS, u, &slot)) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::TextureRefused);
    }
    const shader_state::SamplerState state = gd::sampler_state(d.sampler[u]);
    const uint32_t words_needed = shader_state::kSetResourceWords + shader_state::sampler_emit_words(state);
    if (!room(words_needed)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
    AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, words_needed));
    if (shader_state::emit_resource(out, slot, words, false) != shader_state::StateError::Ok ||
        shader_state::emit_sampler(out, Stage::PS, u, state) != shader_state::StateError::Ok) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::TextureRefused);
    }
    used_ += out.used();
  }
  return true;
}

bool AmdEvergreenGraphicsDevice::emit_vertex_buffers(const AmdEvergreenGdPipeline& pipe, const Draw& d) {
  for (uint32_t i = 0; i < pipe.attribute_count; ++i) {
    const GdAttribute& a = pipe.attributes[i];
    const AmdEvergreenGdBuffer* buffer = d.vertex[a.slot];
    const uint64_t offset = d.vertex_offset[a.slot];
    if (offset > buffer->size() || a.offset >= buffer->size() - offset) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
    const uint64_t start = offset + a.offset;
    if ((start & 3u) != 0) [[unlikely]] return fail(AmdEvergreenGdFailure::StateRefused);
    shader_state::BufferView view;
    view.address = buffer->memory()->gpu_address + start;
    view.bytes = buffer->size() - start;
    view.stride = pipe.strides[a.slot];
    view.data_format = a.format;
    view.num_format = kNumFormatScaled;
    // Missing components read as 0 and w as 1 (the resource's DST_SEL, 11.7).
    for (uint32_t c = a.components; c < 4; ++c) view.swizzle[c] = c == 3 ? shader_state::kSel1 : shader_state::kSel0;
    view.elements = static_cast<uint32_t>(view.stride ? view.bytes / view.stride : 1);
    shader_state::ResourceWords words;
    uint32_t slot = 0;
    if (shader_state::buffer_resource(view, &words) != shader_state::StateError::Ok ||
        !shader_state::resource_slot(Stage::VS, kVertexBufferResource + a.location, &slot)) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::StateRefused);
    }
    if (!room(shader_state::kSetResourceWords)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
    AmdEvergreenWordWriter out(words_of(ib_->cpu).subview(used_, shader_state::kSetResourceWords));
    if (shader_state::emit_resource(out, slot, words, false) != shader_state::StateError::Ok) [[unlikely]] {
      return fail(AmdEvergreenGdFailure::StateRefused);
    }
    used_ += out.used();
  }
  return true;
}

bool AmdEvergreenGraphicsDevice::present(g::IImage* image) {
  failure_ = AmdEvergreenGdFailure::None;
  AmdEvergreenGdImage* mine = own_image(image);
  if (!mine || !mine->colour() || (mine->desc().usage & g::kImagePresent) == 0) [[unlikely]] return fail(AmdEvergreenGdFailure::BadPass);
  IGraphicsProcessingUnit* display = backend_.display();
  if (!display) [[unlikely]] return fail(AmdEvergreenGdFailure::Unsupported);
  const uint32_t w = mine->desc().extent.width < display->width() ? mine->desc().extent.width : display->width();
  const uint32_t h = mine->desc().extent.height < display->height() ? mine->desc().extent.height : display->height();
  List<uint32_t> row(allocator_);
  if (!row.resize(w)) [[unlikely]] return fail(AmdEvergreenGdFailure::OutOfMemory);
  const ConstByteView bytes(mine->memory()->cpu);
  const uint64_t pitch = uint64_t{mine->layout().level[0].nblk_x} * 4;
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

}  // namespace hardware::amd_evergreen

#endif  // AMD_EVERGREEN_GRAPHICS_DEVICE
