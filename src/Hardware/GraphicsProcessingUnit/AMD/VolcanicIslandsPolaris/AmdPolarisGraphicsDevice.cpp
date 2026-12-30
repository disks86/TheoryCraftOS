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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGraphicsDevice.hpp"

#if defined(AMD_POLARIS_GRAPHICS_DEVICE)

#include <initializer_list>
#include "Emulation/SoftFloat.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRender.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

namespace hardware::amd_polaris {

namespace sf = emulation::softfloat;
using namespace gfx3d;

// ------------------------------------------------------------------------------------------------------------------- the queue

AmdPolarisDeviceQueue::AmdPolarisDeviceQueue(allocators::IAllocator& allocator, AmdPolarisEngines& engines, uint64_t timeout_us)
    : allocator_(allocator), engines_(engines), timeout_us_(timeout_us), buffers_(allocator) {}

AmdPolarisDeviceQueue::~AmdPolarisDeviceQueue() {
  if (prepared_) release(fence_);
  buffers_.clear();
}

bool AmdPolarisDeviceQueue::allocate(uint64_t bytes, GdMemory* out) {
  AmdPolarisGart* gart = engines_.gart();
  if (gart == nullptr || bytes == 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return false;
  AmdPolarisGartBuffer* buffer = buffers_.emplace();
  if (buffer == nullptr) [[unlikely]] return false;
  const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
  if (buffer->allocate(allocator_, *gart, rounded) != VmResult::Done) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return false;
  }
  buffer->view().fill(0);
  driver::dma_clean(buffer->view());
  out->cpu = buffer->view().first(bytes);
  out->gpu = buffer->gpu_address();
  return true;
}

void AmdPolarisDeviceQueue::release(GdMemory& memory) {
  if (memory.gpu == 0) return;
  ObjectCursor cursor;
  for (bool more = buffers_.first(&cursor); more; more = buffers_.next(&cursor)) {
    if (buffers_.element(cursor)->gpu_address() == memory.gpu) {
      (void)buffers_.erase(&cursor);
      break;
    }
  }
  memory = GdMemory{};
}

void AmdPolarisDeviceQueue::clean(ConstByteView bytes) { driver::dma_clean(bytes); }
void AmdPolarisDeviceQueue::invalidate(ConstByteView bytes) { driver::dma_invalidate(bytes); }

bool AmdPolarisDeviceQueue::prepare() {
  if (prepared_) return true;
  // The fence slot, and from 4096 the context-save area (vi_gfx_meta_data, the GDS backup 4096 bytes after it: 10.9).
  if (!allocate(4096 + 2 * 4096 + kPm4CsaGdsBackupOffset, &fence_)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

bool AmdPolarisDeviceQueue::run(uint64_t address, uint32_t dwords) {
  if (!engines_.running() || dwords == 0 || (dwords % kPm4IbAlignDwords) != 0 || (address & 31) != 0) [[unlikely]] return false;
  if (!prepare()) [[unlikely]] return false;
  const Pm4Ib ib{address, dwords, false};
  Pm4GraphicsJob job;
  job.ibs = ArrayView<const Pm4Ib>(&ib, 1);
  job.context_switch = first_job_;
  job.fence_address = fence_.gpu;
  job.sequence = jobs_ + 1;
  job.interrupt = false;
  Pm4SriovMetadata metadata;
  if (engines_.virtual_function()) {
    metadata.csa_address = fence_.gpu + 4096;
    metadata.chained = pm4_metadata_chained(engines_.firmware().ce().feature_version, engines_.firmware().pfp().feature_version);
    job.sriov = &metadata;
    job.preemptible = true;
  }
  AmdPolarisCpRing& ring = engines_.cp().graphics();
  uint32_t sequence = 0;
  const CpStatus status = ring.submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return pm4_graphics_job(writer, job); }, true, &sequence);
  if (status != CpStatus::Done) [[unlikely]] return false;
  first_job_ = false;
  ++jobs_;
  return ring.wait_fence(sequence, timeout_us_);
}

// ------------------------------------------------------------------------------------------------------------------- helpers

namespace {

constexpr uint32_t kOne = 0x3F800000u, kHalf = 0x3F000000u, k255 = 0x437F0000u, k256 = 0x43800000u;
// CMASK of a multisampled surface in the compressed state (4 bits a tile: 0xC; Mesa's initial value, status file gaps), and the FMASK of
// every sample in fragment 0.
constexpr uint8_t kGdCmaskCompressed = 0xCC;
constexpr uint32_t kGdCmaskCompressedWord = 0xCCCCCCCCu, kGdFmaskFragment0 = 0;

// The float's IEEE bits (the interface hands floats; nothing computes with them outside emulation::softfloat).
uint32_t bits(float value) { return __builtin_bit_cast(uint32_t, value); }
uint32_t f32_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f32_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f32_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
int64_t f32_round(uint32_t value, int64_t lo, int64_t hi) {
  sf::Env env;
  if (sf::is_nan(sf::Format::F32, value)) return lo;
  const int64_t v = sf::to_int(sf::Format::F32, value, 64, false, env);
  return v < lo ? lo : v > hi ? hi : v;
}
uint32_t unorm8(float value) { return static_cast<uint32_t>(f32_round(f32_mul(bits(value), k255), 0, 255)); }
int64_t fixed8(float value, int64_t lo, int64_t hi) { return f32_round(f32_mul(bits(value), k256), lo, hi); }

void store32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
uint32_t load32(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}
constexpr uint32_t swap_red_blue(uint32_t v) { return (v & 0xFF00FF00u) | (v >> 16 & 0xFFu) | (v & 0xFFu) << 16; }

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

Optional<amd_isa::Chip> isa_chip(Chip chip) {
  switch (chip) {
    case Chip::Topaz: return amd_isa::Chip::Iceland;
    case Chip::Tonga: return amd_isa::Chip::Tonga;
    case Chip::Fiji: return amd_isa::Chip::Fiji;
    case Chip::Carrizo: return amd_isa::Chip::Carrizo;
    case Chip::Stoney: return amd_isa::Chip::Stoney;
    case Chip::Polaris10: return amd_isa::Chip::Polaris10;
    case Chip::Polaris11: return amd_isa::Chip::Polaris11;
    case Chip::Polaris12: return amd_isa::Chip::Polaris12;
    case Chip::VegaM: return amd_isa::Chip::VegaM;
    default: break;
  }
  return {};
}

// A vertex format as a buffer descriptor: data and number format, the selects of R, G, B, A, and the bytes one element takes.
struct VertexFetch {
  uint8_t data = 0, number = 0, bytes = 0;
  uint8_t sel[4] = {0, 0, 0, 0};
};
Optional<VertexFetch> vertex_fetch(graphics::VertexFormat format) {
  using VF = graphics::VertexFormat;
  const uint32_t f = static_cast<uint32_t>(format);
  constexpr uint8_t kX = 4, kY = 5, kZ = 6, kW = 7, k0 = 0, k1 = 1;
  auto make = [&](uint8_t data, uint8_t number, uint8_t bytes, uint32_t components) {
    VertexFetch v;
    v.data = data;
    v.number = number;
    v.bytes = bytes;
    const uint8_t all[4] = {kX, kY, kZ, kW};
    for (uint32_t c = 0; c < 4; ++c) v.sel[c] = c < components ? all[c] : (c == 3 ? k1 : k0);
    return v;
  };
  constexpr uint8_t kData8[4] = {BUF_DATA_FORMAT::BUF_DATA_FORMAT_8, BUF_DATA_FORMAT::BUF_DATA_FORMAT_8_8, 0, BUF_DATA_FORMAT::BUF_DATA_FORMAT_8_8_8_8};
  constexpr uint8_t kData16[4] = {BUF_DATA_FORMAT::BUF_DATA_FORMAT_16, BUF_DATA_FORMAT::BUF_DATA_FORMAT_16_16, 0,
                                  BUF_DATA_FORMAT::BUF_DATA_FORMAT_16_16_16_16};
  constexpr uint8_t kData32[4] = {BUF_DATA_FORMAT::BUF_DATA_FORMAT_32, BUF_DATA_FORMAT::BUF_DATA_FORMAT_32_32, BUF_DATA_FORMAT::BUF_DATA_FORMAT_32_32_32,
                                  BUF_DATA_FORMAT::BUF_DATA_FORMAT_32_32_32_32};
  if (f <= static_cast<uint32_t>(VF::Float4)) return make(kData32[f], BUF_NUM_FORMAT::BUF_NUM_FORMAT_FLOAT, static_cast<uint8_t>(4 * (f + 1)), f + 1);
  if (f >= 4 && f < 20) {   // 8-bit groups: Unorm, Snorm, Uint, Sint (x1 .. x4); three components cannot be one fetch (4.2)
    const uint32_t n = (f - 4) % 4, group = (f - 4) / 4;
    if (n == 2) return {};
    constexpr uint8_t kNumbers[4] = {BUF_NUM_FORMAT::BUF_NUM_FORMAT_UNORM, BUF_NUM_FORMAT::BUF_NUM_FORMAT_SNORM, BUF_NUM_FORMAT::BUF_NUM_FORMAT_UINT,
                                     BUF_NUM_FORMAT::BUF_NUM_FORMAT_SINT};
    return make(kData8[n], kNumbers[group], static_cast<uint8_t>(n + 1), n + 1);
  }
  if (f >= 20 && f < 40) {  // 16-bit groups: Unorm, Snorm, Uint, Sint, Half
    const uint32_t n = (f - 20) % 4, group = (f - 20) / 4;
    if (n == 2) return {};
    constexpr uint8_t kNumbers[5] = {BUF_NUM_FORMAT::BUF_NUM_FORMAT_UNORM, BUF_NUM_FORMAT::BUF_NUM_FORMAT_SNORM, BUF_NUM_FORMAT::BUF_NUM_FORMAT_UINT,
                                     BUF_NUM_FORMAT::BUF_NUM_FORMAT_SINT, BUF_NUM_FORMAT::BUF_NUM_FORMAT_FLOAT};
    return make(kData16[n], kNumbers[group], static_cast<uint8_t>(2 * (n + 1)), n + 1);
  }
  if (f >= 40 && f < 48) {  // 32-bit integers
    const uint32_t n = (f - 40) % 4;
    const uint8_t number = f < 44 ? BUF_NUM_FORMAT::BUF_NUM_FORMAT_UINT : BUF_NUM_FORMAT::BUF_NUM_FORMAT_SINT;
    return make(kData32[n], number, static_cast<uint8_t>(4 * (n + 1)), n + 1);
  }
  VertexFetch v;
  switch (format) {
    case VF::Bgra8Unorm:
    case VF::Bgrx8Unorm:
      v = make(BUF_DATA_FORMAT::BUF_DATA_FORMAT_8_8_8_8, BUF_NUM_FORMAT::BUF_NUM_FORMAT_UNORM, 4, 4);
      v.sel[0] = kZ;
      v.sel[2] = kX;
      if (format == VF::Bgrx8Unorm) v.sel[3] = k1;
      return v;
    case VF::Rgb10A2Unorm: return make(BUF_DATA_FORMAT::BUF_DATA_FORMAT_2_10_10_10, BUF_NUM_FORMAT::BUF_NUM_FORMAT_UNORM, 4, 4);
    case VF::Rgb10A2Uint: return make(BUF_DATA_FORMAT::BUF_DATA_FORMAT_2_10_10_10, BUF_NUM_FORMAT::BUF_NUM_FORMAT_UINT, 4, 4);
    case VF::Rg11B10Float: return make(BUF_DATA_FORMAT::BUF_DATA_FORMAT_10_11_11, BUF_NUM_FORMAT::BUF_NUM_FORMAT_FLOAT, 4, 3);
    default: return {};
  }
}

uint32_t address_mode(graphics::AddressMode mode) {
  switch (mode) {
    case graphics::AddressMode::Repeat: return SQ_TEX_CLAMP::SQ_TEX_WRAP;
    case graphics::AddressMode::ClampToEdge: return SQ_TEX_CLAMP::SQ_TEX_CLAMP_LAST_TEXEL;
    case graphics::AddressMode::MirrorRepeat: return SQ_TEX_CLAMP::SQ_TEX_MIRROR;
    case graphics::AddressMode::ClampToBorder: return SQ_TEX_CLAMP::SQ_TEX_CLAMP_BORDER;
    case graphics::AddressMode::MirrorOnce: return SQ_TEX_CLAMP::SQ_TEX_MIRROR_ONCE_LAST_TEXEL;
  }
  return SQ_TEX_CLAMP::SQ_TEX_WRAP;
}

constexpr uint32_t kCompare[8] = {SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_NEVER,  SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_LESS,
                                  SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_EQUAL,  SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_LESSEQUAL,
                                  SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_GREATER, SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_NOTEQUAL,
                                  SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_GREATEREQUAL, SQ_TEX_DEPTH_COMPARE::SQ_TEX_DEPTH_COMPARE_ALWAYS};

// The sampler words of a SamplerDesc; false for what the descriptor cannot express here (a custom border colour: the border table's
// layout is not in the documents; min / max reduction: only single-channel formats reduce, 3, and the device's formats have four).
bool sampler_words(const graphics::SamplerDesc& s, ArrayView<uint32_t> out) {
  if (s.custom_border || s.reduction != graphics::SamplerReduction::Weighted || s.max_anisotropy == 0 ||
      s.max_anisotropy > graphics::kMaxAnisotropy) [[unlikely]] {
    return false;
  }
  SamplerArgs a;
  a.clamp_x = address_mode(s.address_u);
  a.clamp_y = address_mode(s.address_v);
  a.clamp_z = SQ_TEX_CLAMP::SQ_TEX_CLAMP_LAST_TEXEL;
  // 1x, 2x, 4x, 8x, 16x: log2 of the largest power of two at most max_anisotropy.
  a.max_aniso_ratio = 31u - static_cast<uint32_t>(__builtin_clz(s.max_anisotropy));
  a.compare = s.compare != graphics::CompareOp::Never;
  a.compare_func = kCompare[static_cast<uint32_t>(s.compare) & 7];
  a.unnormalized = s.unnormalized;
  a.min_linear = s.filter == graphics::Filter::Linear;
  a.mag_linear = graphics::magnification_filter(s) == graphics::Filter::Linear;
  a.mip_filter = s.mip_filter == graphics::MipFilter::None      ? SQ_TEX_MIP_FILTER::SQ_TEX_MIP_FILTER_NONE
                 : s.mip_filter == graphics::MipFilter::Nearest ? SQ_TEX_MIP_FILTER::SQ_TEX_MIP_FILTER_POINT
                                                                : SQ_TEX_MIP_FILTER::SQ_TEX_MIP_FILTER_LINEAR;
  a.min_lod_4_8 = static_cast<uint32_t>(fixed8(s.min_lod, 0, 15 << 8));
  a.max_lod_4_8 = static_cast<uint32_t>(fixed8(s.max_lod, 0, 15 << 8));
  if (a.max_lod_4_8 < a.min_lod_4_8) a.max_lod_4_8 = a.min_lod_4_8;
  a.lod_bias_4_8 = static_cast<int32_t>(fixed8(s.lod_bias, -(16 << 8), 16 << 8));
  a.border_type = s.border == graphics::BorderColor::TransparentBlack ? SQ_TEX_BORDER_COLOR::SQ_TEX_BORDER_COLOR_TRANS_BLACK
                  : s.border == graphics::BorderColor::OpaqueBlack    ? SQ_TEX_BORDER_COLOR::SQ_TEX_BORDER_COLOR_OPAQUE_BLACK
                                                                      : SQ_TEX_BORDER_COLOR::SQ_TEX_BORDER_COLOR_OPAQUE_WHITE;
  return sampler_descriptor(a, out) == DescriptorResult::Ok;
}

// The interface's blend factors as CB_BLENDn_CONTROL factors (11.3, Registers `BlendOp`), in BlendFactor order. The Src1 factors map
// to the hardware's dual-source factors but are refused before (kFeature2DualSourceBlend is not offered).
constexpr uint8_t kBlendFactor[graphics::kBlendFactorCount] = {
    BlendOp::BLEND_ZERO,           BlendOp::BLEND_ONE,                 BlendOp::BLEND_SRC_COLOR,       BlendOp::BLEND_ONE_MINUS_SRC_COLOR,
    BlendOp::BLEND_SRC_ALPHA,      BlendOp::BLEND_ONE_MINUS_SRC_ALPHA, BlendOp::BLEND_DST_COLOR,       BlendOp::BLEND_ONE_MINUS_DST_COLOR,
    BlendOp::BLEND_DST_ALPHA,      BlendOp::BLEND_ONE_MINUS_DST_ALPHA, BlendOp::BLEND_SRC_ALPHA_SATURATE, BlendOp::BLEND_CONSTANT_COLOR,
    BlendOp::BLEND_ONE_MINUS_CONSTANT_COLOR, BlendOp::BLEND_CONSTANT_ALPHA, BlendOp::BLEND_ONE_MINUS_CONSTANT_ALPHA, BlendOp::BLEND_SRC1_COLOR,
    BlendOp::BLEND_INV_SRC1_COLOR, BlendOp::BLEND_SRC1_ALPHA,          BlendOp::BLEND_INV_SRC1_ALPHA,
};
// BlendOp (Add, Subtract, ReverseSubtract, Min, Max) as the combine function.
constexpr uint8_t kCombine[5] = {CombFunc::COMB_DST_PLUS_SRC, CombFunc::COMB_SRC_MINUS_DST, CombFunc::COMB_DST_MINUS_SRC,
                                 CombFunc::COMB_MIN_DST_SRC, CombFunc::COMB_MAX_DST_SRC};

// CB_BLEND0_CONTROL of a blend state (kFeatureBlendState). Min and Max ignore the factors (the interface's rule): their factors are
// written ONE so that the result is min / max of the plain colours whatever the hardware does with factors there.
uint32_t blend_control(const graphics::BlendState& b) {
  if (!b.enable) return CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_ONE) | CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE);
  const uint32_t color_op = static_cast<uint32_t>(b.color_op) < 5 ? static_cast<uint32_t>(b.color_op) : 0;
  const uint32_t alpha_op = static_cast<uint32_t>(b.alpha_op) < 5 ? static_cast<uint32_t>(b.alpha_op) : 0;
  const bool color_minmax = color_op >= 3, alpha_minmax = alpha_op >= 3;
  auto factor = [](graphics::BlendFactor f) {
    const uint32_t i = static_cast<uint32_t>(f);
    return i < graphics::kBlendFactorCount ? kBlendFactor[i] : BlendOp::BLEND_ONE;
  };
  return CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(color_minmax ? BlendOp::BLEND_ONE : factor(b.src_color)) |
         CB_BLEND0_CONTROL.COLOR_DESTBLEND.put(color_minmax ? BlendOp::BLEND_ONE : factor(b.dst_color)) |
         CB_BLEND0_CONTROL.COLOR_COMB_FCN.put(kCombine[color_op]) |
         CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(alpha_minmax ? BlendOp::BLEND_ONE : factor(b.src_alpha)) |
         CB_BLEND0_CONTROL.ALPHA_DESTBLEND.put(alpha_minmax ? BlendOp::BLEND_ONE : factor(b.dst_alpha)) |
         CB_BLEND0_CONTROL.ALPHA_COMB_FCN.put(kCombine[alpha_op]) | CB_BLEND0_CONTROL.SEPARATE_ALPHA_BLEND.put(1) |
         CB_BLEND0_CONTROL.ENABLE.put(1);
}

// VGT_DI_PRIM_TYPE of a topology (11.3; Registers' enumeration): lists of triangles, lines and points. Lines are one pixel wide and
// points one pixel (PA_SU_LINE_CNTL, PA_SU_POINT_SIZE, set once per submit); the others need stages the device does not offer.
Optional<uint32_t> primitive_type(graphics::PrimitiveTopology topology) {
  switch (topology) {
    case graphics::PrimitiveTopology::TriangleList: return uint32_t{VGT_DI_PRIM_TYPE::DI_PT_TRILIST};
    case graphics::PrimitiveTopology::LineList: return uint32_t{VGT_DI_PRIM_TYPE::DI_PT_LINELIST};
    case graphics::PrimitiveTopology::PointList: return uint32_t{VGT_DI_PRIM_TYPE::DI_PT_POINTLIST};
    case graphics::PrimitiveTopology::PatchList:
    case graphics::PrimitiveTopology::LineListAdjacency:
    case graphics::PrimitiveTopology::TriangleListAdjacency: break;
  }
  return {};
}

// The blend state of colour target n (kFeatureIndependentBlend: target 0 takes `blend` or alpha_blend, target n >= 1 target_blend[n - 1]
// as it is, a state that is not custom meaning no blending and every channel written; without independent_blend every target takes target
// 0's). Null when the pipeline's own blend (alpha_blend or none) applies.
const graphics::BlendState* target_blend_state(const graphics::GraphicsPipelineDesc& d, uint32_t n) {
  if (n == 0 || !d.independent_blend) return d.blend.custom ? &d.blend : nullptr;
  const graphics::BlendState& b = d.target_blend[n - 1];
  return b.custom ? &b : nullptr;
}

// CB_BLENDn_CONTROL and the 4-bit write mask of colour target n.
struct TargetBlend {
  uint32_t control = 0, mask = 0xF;
};
TargetBlend target_blend(const graphics::GraphicsPipelineDesc& d, uint32_t n) {
  if (const graphics::BlendState* b = target_blend_state(d, n)) return TargetBlend{blend_control(*b), b->write_mask & 0xFu};
  const bool alpha = (n == 0 || !d.independent_blend) && d.alpha_blend;   // (a target of its own that is not custom: no blending)
  if (alpha) {
    return TargetBlend{CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_SRC_ALPHA) | CB_BLEND0_CONTROL.COLOR_DESTBLEND.put(BlendOp::BLEND_ONE_MINUS_SRC_ALPHA) |
                           CB_BLEND0_CONTROL.COLOR_COMB_FCN.put(CombFunc::COMB_DST_PLUS_SRC) | CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE) |
                           CB_BLEND0_CONTROL.ALPHA_DESTBLEND.put(BlendOp::BLEND_ONE_MINUS_SRC_ALPHA) |
                           CB_BLEND0_CONTROL.ALPHA_COMB_FCN.put(CombFunc::COMB_DST_PLUS_SRC) | CB_BLEND0_CONTROL.SEPARATE_ALPHA_BLEND.put(1) |
                           CB_BLEND0_CONTROL.ENABLE.put(1),
                       0xF};
  }
  return TargetBlend{CB_BLEND0_CONTROL.COLOR_SRCBLEND.put(BlendOp::BLEND_ONE) | CB_BLEND0_CONTROL.ALPHA_SRCBLEND.put(BlendOp::BLEND_ONE), 0xF};
}

// SPI_PS_INPUT_ENA needs one of the barycentric enables (the hardware hangs on a PS without one: Mesa forces PERSP_CENTER).
uint32_t ps_input_ena(uint32_t ena) { return (ena & 0x7F) ? ena : ena | SPI_PS_INPUT_ENA.PERSP_CENTER_ENA.put(1); }

}  // namespace

const char* gd_failure_name(GdFailure failure) {
  switch (failure) {
    case GdFailure::None: return "none";
    case GdFailure::NotRecorded: return "not recorded";
    case GdFailure::BadPass: return "bad pass";
    case GdFailure::BadDraw: return "bad draw";
    case GdFailure::StateRefused: return "state refused";
    case GdFailure::TextureRefused: return "texture refused";
    case GdFailure::OutOfMemory: return "out of memory";
    case GdFailure::JobFailed: return "job failed";
    case GdFailure::Unsupported: return "unsupported";
  }
  return "?";
}

// ------------------------------------------------------------------------------------------------------------------- resources

class AmdPolarisGdBuffer final : public graphics::IBuffer {
 public:
  AmdPolarisGdBuffer(AmdPolarisGraphicsDevice& device, uint64_t size) : device_(device), size_(size) {}
  ~AmdPolarisGdBuffer() { device_.queue_.release(memory_); }
  [[nodiscard]] bool init() { return device_.queue_.allocate(size_, &memory_); }
  uint64_t size() const override { return size_; }
  ByteView map() override { return memory_.cpu.first(size_); }
  void unmap() override { device_.queue_.clean(memory_.cpu.first(size_)); }
  bool read_back() override {
    device_.queue_.invalidate(memory_.cpu.first(size_));
    return true;
  }
  uint64_t address() const { return memory_.gpu; }

 private:
  AmdPolarisGraphicsDevice& device_;
  uint64_t size_;
  GdMemory memory_{};
};

// The surface a texture unit reads from an image: the image itself, or for a multisampled colour image (which the user cannot sample) its
// single-sample resolve surface, which only the resolve's own copy draw binds.
struct GdSampledSurface {
  uint64_t address = 0;
  uint32_t pitch = 0, tile_index = 0;
};

class AmdPolarisGdImage final : public graphics::IImage {
 public:
  AmdPolarisGdImage(AmdPolarisGraphicsDevice& device, const graphics::ImageDesc& desc) : device_(device), desc_(desc) {}
  ~AmdPolarisGdImage() { device_.queue_.release(memory_); }
  [[nodiscard]] bool init() {
    samples_ = desc_.samples > 1 ? desc_.samples : 1;
    if (samples_ > 1) return depth() ? init_msaa_depth() : init_msaa_colour();
    if (depth()) {
      // A depth image: 1D thin tiled with depth micro tiles (the DB reads no linear surfaces), SouthernSeaIslands.md 9.8.
      const Optional<Tiled1dLayout> layout = tiled_1d_thin_layout(desc_.extent.width, desc_.extent.height, 32);
      if (!layout.has_value()) [[unlikely]] return false;
      layout_ = layout.value();
      pitch_ = layout_.pitch;
      rows_ = layout_.height;
      bytes_ = layout_.slice_bytes;
      span_ = bytes_;
      tile_index_ = device_.depth_index_;
      return device_.queue_.allocate(bytes_, &memory_);
    }
    // Linear aligned: the pitch a multiple of 64 texels, the height of the allocation a multiple of 8 rows (whole 8 x 8 tiles for the CB's
    // PITCH and SLICE tile counts).
    pitch_ = (desc_.extent.width + kGdLinearPitchAlign - 1) / kGdLinearPitchAlign * kGdLinearPitchAlign;
    rows_ = (desc_.extent.height + 7) / 8 * 8;
    bytes_ = uint64_t{pitch_} * rows_ * 4;
    span_ = bytes_;
    tile_index_ = device_.linear_index_;
    return device_.queue_.allocate(bytes_, &memory_);
  }
  bool depth() const { return desc_.format == graphics::Format::D32Float; }
  uint32_t samples() const { return samples_; }
  graphics::Extent2D extent() const override { return desc_.extent; }
  graphics::Format format() const override { return desc_.format; }
  bool read_pixels(ArrayView<uint32_t> out) override {
    const uint64_t texels = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || samples_ > 1 || out.size() < texels) [[unlikely]] return false;
    device_.queue_.invalidate(memory_.cpu);
    const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t v = load32(memory_.cpu, (uint64_t{y} * pitch_ + x) * 4);
        out[uint64_t{y} * desc_.extent.width + x] = rgba ? swap_red_blue(v) : v;
      }
    }
    return true;
  }
  bool write_pixels(ArrayView<const uint32_t> pixels) override {
    const uint64_t texels = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (depth() || samples_ > 1 || pixels.size() < texels) [[unlikely]] return false;
    const bool rgba = desc_.format == graphics::Format::R8G8B8A8Unorm;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const uint32_t v = pixels[uint64_t{y} * desc_.extent.width + x];
        store32(memory_.cpu, (uint64_t{y} * pitch_ + x) * 4, rgba ? swap_red_blue(v) : v);
      }
    }
    device_.queue_.clean(memory_.cpu);
    return true;
  }
  // A CP DMA copy (11.5) moves the bytes: the images must keep texels the same way, which every single-sample colour image of this device
  // of the same format does (linear aligned, four bytes a texel).
  bool copies_from(const graphics::IImage& source) const override {
    const AmdPolarisGdImage* other = owned(device_.images_, &source);
    return other != nullptr && other != this && other->desc_.format == desc_.format && !depth() && samples_ == 1 && other->samples_ == 1;
  }
  // The depth plane through the CPU, detiled (SouthernSeaIslands.md 9.9: the depth micro-tile order of a 1D thin surface). Level 0,
  // layer 0, no stencil plane (the device makes none); not of a multisampled image (the interface reads none by pixels).
  bool read_depth_subresource(uint32_t level, uint32_t layer, ArrayView<float> out, ArrayView<uint8_t> stencil) override {
    const uint64_t texels = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!depth() || samples_ > 1 || level != 0 || layer != 0 || !stencil.empty() || (!out.empty() && out.size() != texels)) [[unlikely]] return false;
    if (out.empty()) return true;
    device_.queue_.invalidate(memory_.cpu);
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const Optional<uint64_t> offset = tiled_1d_thin_offset(layout_, amd_polaris::MicroTileMode::Depth, x, y);
        if (!offset.has_value()) [[unlikely]] return false;
        out[uint64_t{y} * desc_.extent.width + x] = __builtin_bit_cast(float, load32(memory_.cpu, offset.value()));
      }
    }
    return true;
  }
  bool write_depth_subresource(uint32_t level, uint32_t layer, ArrayView<const float> in, ArrayView<const uint8_t> stencil) override {
    const uint64_t texels = uint64_t{desc_.extent.width} * desc_.extent.height;
    if (!depth() || samples_ > 1 || level != 0 || layer != 0 || !stencil.empty() || (!in.empty() && in.size() != texels)) [[unlikely]] return false;
    if (in.empty()) return true;
    for (uint32_t y = 0; y < desc_.extent.height; ++y) {
      for (uint32_t x = 0; x < desc_.extent.width; ++x) {
        const Optional<uint64_t> offset = tiled_1d_thin_offset(layout_, amd_polaris::MicroTileMode::Depth, x, y);
        if (!offset.has_value()) [[unlikely]] return false;
        store32(memory_.cpu, offset.value(), __builtin_bit_cast(uint32_t, in[uint64_t{y} * desc_.extent.width + x]));
      }
    }
    device_.queue_.clean(memory_.cpu);
    return true;
  }
  // kFeature2DepthCopies: the whole of another image of this device with the same layout - a depth image of the same extent and samples
  // (the depth plane: the device makes no stencil), or a multisampled colour image of the same format, extent and samples (the colour of
  // every sample, with its FMASK and CMASK, which say which sample holds which fragment) - copied byte for byte on the GPU. Level 0,
  // layer 0 (the device makes no levels or layers).
  bool copy_subresource(graphics::IImage& source, uint32_t level, uint32_t layer, uint32_t source_level, uint32_t source_layer, uint32_t planes) override {
    const AmdPolarisGdImage* other = owned(device_.images_, &source);
    const bool kind_ok = depth() || samples_ > 1;
    if (other == nullptr || other == this || !kind_ok || other->depth() != depth() || other->samples_ != samples_ ||
        other->desc_.format != desc_.format || level != 0 || layer != 0 || source_level != 0 || source_layer != 0 || planes != 1 ||
        other->desc_.extent.width != desc_.extent.width || other->desc_.extent.height != desc_.extent.height || other->span_ != span_) [[unlikely]] {
      return false;
    }
    return device_.copy_surface(address(), other->address(), span_);
  }
  const graphics::ImageDesc& desc() const { return desc_; }
  uint64_t address() const { return memory_.gpu + offset_; }
  uint32_t pitch() const { return pitch_; }
  uint32_t rows() const { return rows_; }
  uint64_t bytes() const { return bytes_; }
  uint32_t tile_index() const { return tile_index_; }
  bool tiled_2d() const { return samples_ > 1; }
  const Tiled2dLayout& layout_2d() const { return layout_2d_; }
  // Multisampled colour images.
  uint64_t fmask_address() const { return address() + fmask_offset_; }
  uint64_t cmask_address() const { return address() + cmask_offset_; }
  uint64_t resolve_address() const { return address() + resolve_offset_; }
  const FmaskLayout& fmask() const { return fmask_; }
  const CmaskLayout& cmask() const { return cmask_; }
  const Tiled2dLayout& resolve_layout() const { return resolve_; }
  GdSampledSurface sampled_surface() const {
    if (samples_ > 1) return GdSampledSurface{resolve_address(), resolve_.pitch, device_.msaa_index_};
    return GdSampledSurface{address(), pitch_, tile_index_};
  }
  PolarisFormat polaris_format() const {
    return desc_.format == graphics::Format::R8G8B8A8Unorm ? PolarisFormat::R8G8B8A8Unorm : PolarisFormat::B8G8R8A8Unorm;
  }

 private:
  // One allocation for the surfaces of a 2D image: `bytes` after a start aligned to `alignment` (a power of two: every base alignment of
  // 9.8 and 9.10 is one), which the queue's 4096-byte alignment does not give.
  [[nodiscard]] bool allocate_aligned(uint64_t bytes, uint64_t alignment) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 || bytes > (uint64_t{1} << 32)) [[unlikely]] return false;
    if (!device_.queue_.allocate(bytes + alignment, &memory_)) [[unlikely]] return false;
    offset_ = ((memory_.gpu + alignment - 1) & ~(alignment - 1)) - memory_.gpu;
    return true;
  }
  static uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
  // A multisampled colour image: the samples 2D tiled with tile index 14 (9.8), then its FMASK (9.10: unresolved, one fragment a sample),
  // its CMASK (9.10) and the single-sample 2D surface resolves write, each at its own base alignment. The CMASK starts in the compressed
  // state (0xC in every tile, as Mesa initialises it: status file, gaps) and the FMASK at zero (every sample in fragment 0), which with the
  // zeroed colour is a consistent image.
  [[nodiscard]] bool init_msaa_colour() {
    const tables::TileTable& table = *device_.chip_.info->tile_table;
    const TileMode mode = decode_tile_mode(table.tile[device_.msaa_index_]);
    const uint32_t row = device_.chip_.row_size_kib * 1024;
    Tiled2dInput in;
    in.width = desc_.extent.width;
    in.height = desc_.extent.height;
    in.bits_per_element = 32;
    in.samples = samples_;
    in.row_size_bytes = row;
    const Optional<Tiled2dLayout> colour = tiled_2d_thin_layout(mode, table.macro, table.macro_written, in);
    in.samples = 1;
    const Optional<Tiled2dLayout> resolve = tiled_2d_thin_layout(mode, table.macro, table.macro_written, in);
    const Optional<FmaskLayout> fmask = fmask_layout(mode, table.macro, table.macro_written, in.width, in.height, samples_, samples_, row);
    if (!colour.has_value() || !resolve.has_value() || !fmask.has_value()) [[unlikely]] return false;
    const Optional<CmaskLayout> cmask = cmask_layout(colour->pitch, colour->height, device_.chip_.gfx.tile_pipes);
    if (!cmask.has_value()) [[unlikely]] return false;
    layout_2d_ = colour.value();
    resolve_ = resolve.value();
    fmask_ = fmask.value();
    cmask_ = cmask.value();
    pitch_ = layout_2d_.pitch;
    rows_ = layout_2d_.height;
    bytes_ = layout_2d_.bytes;
    tile_index_ = device_.msaa_index_;
    fmask_offset_ = align_up(bytes_, fmask_.surface.base_alignment);
    cmask_offset_ = align_up(fmask_offset_ + fmask_.surface.bytes, cmask_.base_alignment);
    span_ = cmask_offset_ + cmask_.slice_bytes;
    resolve_offset_ = align_up(span_, resolve_.base_alignment);
    uint64_t alignment = layout_2d_.base_alignment;
    for (const uint64_t a : {fmask_.surface.base_alignment, cmask_.base_alignment, resolve_.base_alignment}) alignment = a > alignment ? a : alignment;
    if (!allocate_aligned(resolve_offset_ + resolve_.bytes, alignment)) [[unlikely]] return false;
    ByteView cmask_bytes = memory_.cpu.subview(offset_ + cmask_offset_, cmask_.slice_bytes);
    cmask_bytes.fill(kGdCmaskCompressed);
    device_.queue_.clean(cmask_bytes);
    return true;
  }
  // A multisampled depth image: 2D tiled with the depth entry of its sample count (AmdPolarisGraphicsDevice::msaa_depth_tile_index).
  [[nodiscard]] bool init_msaa_depth() {
    const tables::TileTable& table = *device_.chip_.info->tile_table;
    tile_index_ = device_.msaa_depth_tile_index(samples_);
    if (tile_index_ == kGdNoTileIndex) [[unlikely]] return false;
    Tiled2dInput in;
    in.width = desc_.extent.width;
    in.height = desc_.extent.height;
    in.bits_per_element = 32;
    in.samples = samples_;
    in.depth = true;
    in.row_size_bytes = device_.chip_.row_size_kib * 1024;
    const Optional<Tiled2dLayout> layout = tiled_2d_thin_layout(decode_tile_mode(table.tile[tile_index_]), table.macro, table.macro_written, in);
    if (!layout.has_value()) [[unlikely]] return false;
    layout_2d_ = layout.value();
    pitch_ = layout_2d_.pitch;
    rows_ = layout_2d_.height;
    bytes_ = layout_2d_.bytes;
    span_ = bytes_;
    return allocate_aligned(bytes_, layout_2d_.base_alignment);
  }

  AmdPolarisGraphicsDevice& device_;
  graphics::ImageDesc desc_;
  uint32_t samples_ = 1;
  uint32_t pitch_ = 0, rows_ = 0;
  uint64_t bytes_ = 0;    // the colour or depth surface (every sample)
  uint64_t span_ = 0;     // the bytes copy_subresource moves: the surface and, multisampled colour, its FMASK and CMASK
  uint32_t tile_index_ = 0;
  Tiled1dLayout layout_{};      // single-sample depth images
  Tiled2dLayout layout_2d_{};   // multisampled images
  Tiled2dLayout resolve_{};
  FmaskLayout fmask_{};
  CmaskLayout cmask_{};
  uint64_t offset_ = 0;         // of the surface from the allocation's start
  uint64_t fmask_offset_ = 0, cmask_offset_ = 0, resolve_offset_ = 0;   // from the surface
  GdMemory memory_{};
};

class AmdPolarisGdShaderModule final : public graphics::IShaderModule {
 public:
  AmdPolarisGdShaderModule(AmdPolarisGraphicsDevice& device, graphics::ShaderStage stage) : device_(device), stage_(stage), program_(device.allocator_) {}
  ~AmdPolarisGdShaderModule() { device_.queue_.release(code_); }
  graphics::ShaderStage stage() const override { return stage_; }
  // Parses the text once (the program is kept for the variants below) and compiles it for one colour target.
  [[nodiscard]] bool compile(const char* tgsi) {
    const char* error = "";
    uint32_t line = 0;
    if (!gcn::parse_tgsi(device_.allocator_, StringView(tgsi), &program_, &error, &line)) [[unlikely]] {
      device_.shader_message_ = error;
      return false;
    }
    return compile_variant(1, &code_, &metadata_);
  }
  // The program compiled with ShaderOptions::color_targets `targets` into memory of its own (`*code`, released by the caller).
  [[nodiscard]] bool compile_variant(uint32_t targets, GdMemory* code, gpu::ShaderMetadata* metadata) const {
    gpu::ShaderSource source;
    source.stage = stage_ == graphics::ShaderStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
    source.parsed = &program_;
    gpu::ShaderOptions options;
    options.color_targets = targets;
    gpu::ShaderBinary binary(device_.allocator_);
    const gpu::ShaderError error = device_.backend_->compile(source, options, binary);
    if (error != gpu::ShaderError::None) [[unlikely]] {
      device_.shader_message_ = binary.message;
      return false;
    }
    if (binary.code.size() == 0 || !device_.queue_.allocate(binary.code.size(), code)) [[unlikely]] return false;
    *metadata = binary.metadata;
    code->cpu.copy_from(binary.code.view());
    device_.queue_.clean(code->cpu);
    return true;
  }
  // PROPERTY FS_COLOR0_WRITES_ALL_CBUFS: COLOR[0] goes to every colour target of the pipeline.
  bool broadcasts_color0() const { return program_.fragment && program_.color0_writes_all_cbufs; }
  const gpu::ShaderMetadata& metadata() const { return metadata_; }
  uint64_t address() const { return code_.gpu; }

 private:
  AmdPolarisGraphicsDevice& device_;
  graphics::ShaderStage stage_;
  gcn::TgsiShader program_;
  gpu::ShaderMetadata metadata_{};
  GdMemory code_{};
};

struct GdRegister {
  uint32_t index = 0, value = 0;
};
inline constexpr uint32_t kGdPipelineRegisters = 128;

class AmdPolarisGdPipeline final : public graphics::IPipeline {
 public:
  AmdPolarisGdPipeline(AmdPolarisGraphicsDevice& device, const graphics::GraphicsPipelineDesc& desc, const AmdPolarisGdShaderModule& vs,
                       const AmdPolarisGdShaderModule& fs)
      : device_(device), desc_(desc), vs_(vs), fs_(fs), fs_metadata_(fs.metadata()) {}
  ~AmdPolarisGdPipeline() { device_.queue_.release(fs_variant_); }
  // A fragment program of this pipeline's own: the module's broadcast of COLOR[0] compiled for desc().color_target_count targets.
  [[nodiscard]] bool compile_fragment_variant() {
    return fs_.compile_variant(desc_.color_target_count, &fs_variant_, &fs_metadata_);
  }
  const gpu::ShaderMetadata& fs_metadata() const { return fs_metadata_; }
  uint64_t fs_address() const { return fs_variant_.gpu ? fs_variant_.gpu : fs_.address(); }
  [[nodiscard]] bool add(uint32_t index, uint32_t value) {
    if (count_ >= kGdPipelineRegisters) [[unlikely]] return false;
    registers_[count_++] = GdRegister{index, value};
    return true;
  }
  ArrayView<const GdRegister> registers() const { return ArrayView<const GdRegister>(registers_, count_); }
  const graphics::GraphicsPipelineDesc& desc() const { return desc_; }
  const AmdPolarisGdShaderModule& vs() const { return vs_; }
  const AmdPolarisGdShaderModule& fs() const { return fs_; }
  // DB_DEPTH_CONTROL of the pipeline (11.3): the test with the pipeline's depth_compare (LEQUAL unless it says otherwise), writes only
  // with the test (as in OpenGL and Direct3D). Emitted by the draws of passes with a depth image; 0 in the others.
  uint32_t depth_control = 0;
  // The colour targets the pipeline draws into (desc().color_target_count, 1 .. 8).
  uint32_t targets() const { return desc_.color_target_count; }
  uint32_t constant_bytes() const override {
    const uint32_t rows = vs_.metadata().constant_rows > fs_metadata_.constant_rows ? vs_.metadata().constant_rows : fs_metadata_.constant_rows;
    return rows * 16;
  }

 private:
  AmdPolarisGraphicsDevice& device_;
  graphics::GraphicsPipelineDesc desc_;
  const AmdPolarisGdShaderModule& vs_;
  const AmdPolarisGdShaderModule& fs_;
  gpu::ShaderMetadata fs_metadata_;
  GdMemory fs_variant_{};
  GdRegister registers_[kGdPipelineRegisters];
  uint32_t count_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------- the device

AmdPolarisGraphicsDevice::AmdPolarisGraphicsDevice(allocators::IAllocator& allocator, const GdChip& chip, IAmdPolarisGdQueue& queue)
    : allocator_(allocator), chip_(chip), queue_(queue), ib_(allocator), buffers_(allocator), images_(allocator), modules_(allocator),
      pipelines_(allocator), recorders_(allocator) {}

AmdPolarisGraphicsDevice::~AmdPolarisGraphicsDevice() {
  recorders_.clear();
  pipelines_.clear();
  modules_.clear();
  images_.clear();
  buffers_.clear();
  queue_.release(scratch_);
}

bool AmdPolarisGraphicsDevice::initialize() {
  if (ready_) return true;
  if (chip_.info == nullptr || chip_.gfx.shader_engines == 0) [[unlikely]] return false;
  const Optional<amd_isa::Chip> chip = isa_chip(chip_.info->chip);
  if (!chip.has_value()) [[unlikely]] return false;
  const Optional<amd_isa::IsaTarget> target = amd_isa::target_for_chip(chip.value());
  if (!target.has_value()) [[unlikely]] return false;
  isa_ = target.value();
  // The tile-mode entry of the chip's table whose array mode is linear aligned.
  bool found = false;
  const tables::TileTable& table = *chip_.info->tile_table;
  for (uint32_t i = 0; i < 32 && !found; ++i) {
    if ((table.tile_written >> i & 1) && decode_tile_mode(table.tile[i]).array_mode == amd_polaris::ArrayMode::LinearAligned) {
      linear_index_ = i;
      found = true;
    }
  }
  if (!found) [[unlikely]] return false;
  // Depth surfaces: the first 1D thin entry with depth micro tiles that DB_Z_INFO.TILE_MODE_INDEX (3 bits) can name. Without one the
  // device makes no depth images.
  depth_index_ = kGdNoDepthIndex;
  for (uint32_t i = 0; i < 8 && depth_index_ == kGdNoDepthIndex; ++i) {
    const TileMode mode = decode_tile_mode(table.tile[i]);
    if ((table.tile_written >> i & 1) && mode.array_mode == amd_polaris::ArrayMode::Tiled1dThin1 && mode.micro_tile_mode == amd_polaris::MicroTileMode::Depth) {
      depth_index_ = i;
      depth_tile_word_ = table.tile[i];
    }
  }
  backend_ = UniquePointer<amd_isa::AmdIsaShaderBackend>::make(allocator_, allocator_, isa_);
  if (!backend_) [[unlikely]] return false;
  if (!queue_.allocate(8192, &scratch_)) [[unlikely]] {
    backend_ = UniquePointer<amd_isa::AmdIsaShaderBackend>();
    return false;
  }
  barrier_.counter_address = scratch_.gpu + 4096;
  barrier_.eop_bug_address = scratch_.gpu + 4104;
  ready_ = true;
  // Multisampling: the 2D thin entry of thin micro tiles at index 14 (colour surfaces, FMASKs and resolve surfaces), the memory row, the
  // chip's tile pipes for the CMASK, and the resolve's draws. Each sample count whose surfaces the tables lay out is offered.
  const TileMode msaa = decode_tile_mode(table.tile[kGdMsaaTileIndex]);
  const uint32_t row = chip_.row_size_kib;
  if ((table.tile_written >> kGdMsaaTileIndex & 1) && msaa.array_mode == amd_polaris::ArrayMode::Tiled2dThin1 &&
      msaa.micro_tile_mode == amd_polaris::MicroTileMode::Thin && (row == 1 || row == 2 || row == 4)) {
    msaa_index_ = kGdMsaaTileIndex;
    uint32_t counts = 0;
    for (const uint32_t samples : {2u, 4u, 8u}) counts |= layouts_for(samples) ? 1u << samples : 0u;
    if (counts != 0 && prepare_blit()) {
      sample_counts_ = counts;
    } else {
      msaa_index_ = kGdNoTileIndex;   // (prepare_blit gave back what it made)
    }
  }
  return true;
}

uint32_t AmdPolarisGraphicsDevice::msaa_depth_tile_index(uint32_t samples) const {
  // The 2D thin depth entries 0 .. 7 (DB_Z_INFO.TILE_MODE_INDEX has 3 bits). 9.8: the entry is chosen by the sample count and the bytes a
  // sample takes; this device takes the one whose tile split keeps the most samples of a 32-bit tile together: the largest split at most
  // min(row, samples * 256 bytes), else the smallest there is (status file: the documents give no finer rule).
  if (chip_.info == nullptr || (samples != 2 && samples != 4 && samples != 8) || chip_.row_size_kib == 0) [[unlikely]] return kGdNoTileIndex;
  const tables::TileTable& table = *chip_.info->tile_table;
  const uint32_t row = chip_.row_size_kib * 1024;
  const uint32_t wanted = samples * 256 < row ? samples * 256 : row;
  uint32_t best = kGdNoTileIndex, best_split = 0, smallest = kGdNoTileIndex, smallest_split = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    const TileMode mode = decode_tile_mode(table.tile[i]);
    if (!(table.tile_written >> i & 1) || mode.array_mode != amd_polaris::ArrayMode::Tiled2dThin1 ||
        mode.micro_tile_mode != amd_polaris::MicroTileMode::Depth) {
      continue;
    }
    if (mode.tile_split_bytes <= wanted && mode.tile_split_bytes > best_split) best = i, best_split = mode.tile_split_bytes;
    if (smallest == kGdNoTileIndex || mode.tile_split_bytes < smallest_split) smallest = i, smallest_split = mode.tile_split_bytes;
  }
  return best != kGdNoTileIndex ? best : smallest;
}

bool AmdPolarisGraphicsDevice::layouts_for(uint32_t samples) const {
  const tables::TileTable& table = *chip_.info->tile_table;
  const TileMode mode = decode_tile_mode(table.tile[msaa_index_]);
  const uint32_t row = chip_.row_size_kib * 1024;
  // The layouts do not depend on the size (only the padding does): any extent shows whether the tables take the element and samples.
  Tiled2dInput in;
  in.width = 64;
  in.height = 64;
  in.bits_per_element = 32;
  in.samples = samples;
  in.row_size_bytes = row;
  const bool colour = tiled_2d_thin_layout(mode, table.macro, table.macro_written, in).has_value() &&
                      fmask_layout(mode, table.macro, table.macro_written, 64, 64, samples, samples, row).has_value() &&
                      cmask_layout(64, 64, chip_.gfx.tile_pipes).has_value();
  in.samples = 1;
  const bool resolve = tiled_2d_thin_layout(mode, table.macro, table.macro_written, in).has_value();
  const uint32_t depth_index = msaa_depth_tile_index(samples);
  bool depth = false;
  if (depth_index != kGdNoTileIndex) {
    in.samples = samples;
    in.depth = true;
    depth = tiled_2d_thin_layout(decode_tile_mode(table.tile[depth_index]), table.macro, table.macro_written, in).has_value();
  }
  return colour && resolve && depth;
}

// The two draws of a resolve (11.3) cover the image with one triangle that reaches past it ((-1, -1), (3, -1), (-1, 3) in clip space; the
// clipper cuts it at the viewport), its second attribute the texture coordinate (0, 0) .. (2, 2) of the same corners, so that each pixel
// centre samples its own texel. The CB_RESOLVE draw exports a colour (the CB writes the resolved samples instead, 11.5); the copy samples
// the resolve surface with a nearest filter.
bool AmdPolarisGraphicsDevice::prepare_blit() {
  static const char kBlitVs[] =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: MOV OUT[1], IN[1]\n"
      "  2: END\n";
  static const char kBlitFs[] =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
      "  0: MOV OUT[0], IN[0]\n"
      "  1: END\n";
  static const char kBlitFsTex[] =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
      "  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
      "  1: END\n";
  graphics::ShaderModuleDesc sd;
  sd.stage = graphics::ShaderStage::Vertex;
  sd.tgsi = kBlitVs;
  blit_vs_ = create_shader_module(sd);
  sd.stage = graphics::ShaderStage::Fragment;
  sd.tgsi = kBlitFs;
  blit_fs_ = create_shader_module(sd);
  sd.tgsi = kBlitFsTex;
  blit_fs_tex_ = create_shader_module(sd);
  graphics::GraphicsPipelineDesc d;
  d.vertex_shader = blit_vs_;
  d.fragment_shader = blit_fs_;
  d.vertex_stride = 32;
  d.attributes[0] = graphics::VertexAttribute{0, graphics::VertexFormat::Float4, 0};
  d.attributes[1] = graphics::VertexAttribute{1, graphics::VertexFormat::Float4, 16};
  d.attribute_count = 2;
  d.varying_count = 1;
  d.cull_mode = graphics::CullMode::None;
  if (blit_vs_ != nullptr && blit_fs_ != nullptr && blit_fs_tex_ != nullptr) {
    blit_resolve_ = create_graphics_pipeline(d);
    d.fragment_shader = blit_fs_tex_;
    d.texture_count = 1;
    blit_copy_ = create_graphics_pipeline(d);
  }
  blit_vertices_ = create_buffer(96, graphics::kBufferVertex);
  if (blit_resolve_ == nullptr || blit_copy_ == nullptr || blit_vertices_ == nullptr) [[unlikely]] {
    destroy_buffer(blit_vertices_);
    destroy_pipeline(blit_copy_);
    destroy_pipeline(blit_resolve_);
    destroy_shader_module(blit_fs_tex_);
    destroy_shader_module(blit_fs_);
    destroy_shader_module(blit_vs_);
    blit_vertices_ = nullptr, blit_copy_ = nullptr, blit_resolve_ = nullptr, blit_fs_tex_ = nullptr, blit_fs_ = nullptr, blit_vs_ = nullptr;
    return false;
  }
  constexpr uint32_t kMinusOne = 0xBF800000u, kThree = 0x40400000u, kTwo = 0x40000000u;
  const uint32_t vertices[24] = {kMinusOne, kMinusOne, 0, kOne, 0,    0,    0, 0,    // position, texture coordinate
                                 kThree,    kMinusOne, 0, kOne, kTwo, 0,    0, 0,
                                 kMinusOne, kThree,    0, kOne, 0,    kTwo, 0, 0};
  ByteView bytes = blit_vertices_->map();
  for (uint32_t i = 0; i < 24; ++i) store32(bytes, 4u * i, vertices[i]);
  blit_vertices_->unmap();
  return true;
}

graphics::DeviceInfo AmdPolarisGraphicsDevice::info() const {
  graphics::DeviceInfo info{};
  info.name = chip_.info ? chip_.info->name : "AMD GFX8";
  info.kind = graphics::DeviceKind::Gpu;
  info.accelerated = true;
  info.max_push_constant_bytes = kGdPushConstantBytes;
  info.features = graphics::kFeatureBlendState | graphics::kFeatureLines | graphics::kFeatureMultipleTargets | graphics::kFeatureIndependentBlend |
                  (sample_counts_ != 0 ? graphics::kFeatureMultisample : 0u);
  info.sample_counts = sample_counts_;
  info.features2 = graphics::kFeature2DepthCopies;   // (copy_subresource and the depth plane through the CPU)
  info.blend_constant = true;
  info.limits.vertex_attributes = kGdVertexAttributes;
  info.limits.varyings = graphics::kMaxVaryings;
  info.limits.texture_units = kGdTextureUnits;
  info.limits.color_targets = graphics::kMaxColorTargets;   // CB_COLOR0 .. 7
  info.limits.vertex_buffers = graphics::kMaxVertexBuffers;
  return info;
}

uint64_t AmdPolarisGraphicsDevice::gpu_address(const graphics::IBuffer* buffer) const {
  const AmdPolarisGdBuffer* b = owned(buffers_, buffer);
  return b ? b->address() : 0;
}
uint64_t AmdPolarisGraphicsDevice::gpu_address(const graphics::IImage* image) const {
  const AmdPolarisGdImage* i = owned(images_, image);
  return i ? i->address() : 0;
}
uint64_t AmdPolarisGraphicsDevice::gpu_address_fmask(const graphics::IImage* image) const {
  const AmdPolarisGdImage* i = owned(images_, image);
  return i && i->tiled_2d() && !i->depth() ? i->fmask_address() : 0;
}
uint64_t AmdPolarisGraphicsDevice::gpu_address_cmask(const graphics::IImage* image) const {
  const AmdPolarisGdImage* i = owned(images_, image);
  return i && i->tiled_2d() && !i->depth() ? i->cmask_address() : 0;
}
uint64_t AmdPolarisGraphicsDevice::gpu_address_resolve(const graphics::IImage* image) const {
  const AmdPolarisGdImage* i = owned(images_, image);
  return i && i->tiled_2d() && !i->depth() ? i->resolve_address() : 0;
}
uint32_t AmdPolarisGraphicsDevice::image_pitch(const graphics::IImage* image) const {
  const AmdPolarisGdImage* i = owned(images_, image);
  return i ? i->pitch() : 0;
}

graphics::IBuffer* AmdPolarisGraphicsDevice::create_buffer(uint64_t size, uint32_t usage) {
  if (!ready_ || size == 0 || (usage & ~uint32_t{graphics::kBufferVertex | graphics::kBufferIndex}) != 0) [[unlikely]] return nullptr;
  AmdPolarisGdBuffer* buffer = buffers_.emplace(*this, size);
  if (!buffer) [[unlikely]] return nullptr;
  if (!buffer->init()) [[unlikely]] {
    (void)buffers_.erase(buffer);
    return nullptr;
  }
  return buffer;
}
void AmdPolarisGraphicsDevice::destroy_buffer(graphics::IBuffer* buffer) {
  if (AmdPolarisGdBuffer* b = owned(buffers_, buffer)) (void)buffers_.erase(b);
}

graphics::IImage* AmdPolarisGraphicsDevice::create_image(const graphics::ImageDesc& desc) {
  const bool colour = desc.format == graphics::Format::B8G8R8A8Unorm || desc.format == graphics::Format::R8G8B8A8Unorm;
  const bool depth = desc.format == graphics::Format::D32Float;
  // Colour images are targets, textures and scan-out; depth images (D32Float without stencil) only depth attachments: sampling one would
  // need the texture-compatible layouts of Descriptors 6.3, which the device does not make.
  // Multisampled images (kFeatureMultisample): a count of sample_counts(), a colour or depth attachment and nothing else, one layer.
  const bool msaa = desc.samples > 1;
  const uint32_t usage_ok = depth || msaa ? (depth ? graphics::kImageDepthAttachment : graphics::kImageColorAttachment)
                                          : graphics::kImageColorAttachment | graphics::kImagePresent | graphics::kImageSampled;
  const bool samples_ok = !msaa || (desc.samples <= 8 && ((sample_counts_ >> desc.samples) & 1) != 0 && desc.layers <= 1 &&
                                    desc.usage == usage_ok);
  if (!ready_ || !(colour || (depth && (msaa || depth_index_ != kGdNoDepthIndex) && desc.usage == graphics::kImageDepthAttachment)) || desc.stencil ||
      desc.mip_levels != 1 || desc.kind != graphics::TextureKind::Texture2D || !samples_ok ||
      desc.centre_samples || (desc.usage & ~usage_ok) != 0 || desc.extent.width == 0 || desc.extent.height == 0 ||
      desc.extent.width > kGdMaxDimension || desc.extent.height > kGdMaxDimension) [[unlikely]] {
    return nullptr;
  }
  AmdPolarisGdImage* image = images_.emplace(*this, desc);
  if (!image) [[unlikely]] return nullptr;
  if (!image->init()) [[unlikely]] {
    (void)images_.erase(image);
    return nullptr;
  }
  return image;
}
void AmdPolarisGraphicsDevice::destroy_image(graphics::IImage* image) {
  if (AmdPolarisGdImage* i = owned(images_, image)) (void)images_.erase(i);
}

graphics::IShaderModule* AmdPolarisGraphicsDevice::create_shader_module(const graphics::ShaderModuleDesc& desc) {
  shader_message_ = "";
  if (!ready_ || desc.tgsi == nullptr ||
      (desc.stage != graphics::ShaderStage::Vertex && desc.stage != graphics::ShaderStage::Fragment)) [[unlikely]] {
    return nullptr;
  }
  AmdPolarisGdShaderModule* module = modules_.emplace(*this, desc.stage);
  if (!module) [[unlikely]] return nullptr;
  if (!module->compile(desc.tgsi)) [[unlikely]] {
    (void)modules_.erase(module);
    return nullptr;
  }
  return module;
}
void AmdPolarisGraphicsDevice::destroy_shader_module(graphics::IShaderModule* module) {
  if (AmdPolarisGdShaderModule* m = owned(modules_, module)) (void)modules_.erase(m);
}

graphics::IPipeline* AmdPolarisGraphicsDevice::create_graphics_pipeline(const graphics::GraphicsPipelineDesc& d) {
  if (!ready_) [[unlikely]] return nullptr;
  const AmdPolarisGdShaderModule* vs = owned(modules_, d.vertex_shader);
  const AmdPolarisGdShaderModule* fs = owned(modules_, d.fragment_shader);
  if (vs == nullptr || fs == nullptr || vs->stage() != graphics::ShaderStage::Vertex || fs->stage() != graphics::ShaderStage::Fragment) [[unlikely]] {
    return nullptr;
  }
  // Stages and state of features the device does not offer: stencil, the other fill modes, line modes and point sizes (kFeature2RasterizerState,
  // kFeature2LineModes, kFeature3PointSize), logic operations, dual-source blending.
  if (d.geometry_shader || d.hull_shader || d.domain_shader || d.stencil.enable || d.stream_output_count != 0 || d.forced_samples != 0 ||
      d.fill_mode != graphics::FillMode::Solid || d.line_mode != graphics::LineMode::Aliased || d.points.enable || d.logic_op_enable ||
      d.attribute_count > kGdVertexAttributes || d.texture_count > kGdTextureUnits || d.varying_count > graphics::kMaxVaryings ||
      d.color_target_count == 0 || d.color_target_count > graphics::kMaxColorTargets) [[unlikely]] {
    return nullptr;
  }
  // The blend states of the targets: no dual-source factor, and one constant colour (the hardware has one, CB_BLEND_RED .. ALPHA).
  const float* constant = nullptr;
  for (uint32_t n = 0; n < d.color_target_count; ++n) {
    const graphics::BlendState* state = target_blend_state(d, n);
    if (state == nullptr) continue;
    if (state->uses_dual_source()) [[unlikely]] return nullptr;
    if (!state->uses_constant()) continue;
    if (constant != nullptr) {
      for (uint32_t c = 0; c < 4; ++c) {
        if (bits(constant[c]) != bits(state->constant[c])) [[unlikely]] return nullptr;
      }
    }
    constant = state->constant;
  }
  uint32_t declared = 0;
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    if (a.location >= kGdVertexAttributes || a.slot >= graphics::kMaxVertexBuffers || !vertex_fetch(a.format).has_value() ||
        (declared >> a.location & 1)) [[unlikely]] {
      return nullptr;
    }
    declared |= 1u << a.location;
  }
  const gpu::ShaderMetadata& vm = vs->metadata();
  if ((vm.attributes_used & ~declared) != 0) [[unlikely]] return nullptr;   // an input with no attribute
  AmdPolarisGdPipeline* p = pipelines_.emplace(*this, d, *vs, *fs);
  if (!p) [[unlikely]] return nullptr;
  // COLOR[0] written to every target (FS_COLOR0_WRITES_ALL_CBUFS) with more than one: the shader exports it once per target, so the
  // pipeline compiles the fragment program for its target count. The x86-64 compiler (kAbiGcnGfx8) exports COLOR[0] once whatever the
  // option says (integration request R10): such a pipeline is refused there rather than leaving targets 1 .. n - 1 unwritten.
  if (fs->broadcasts_color0() && d.color_target_count > 1) {
    if (fs->metadata().target[amd_isa::kTargetAbi] == amd_isa::kAbiGcnGfx8 || !p->compile_fragment_variant() ||
        (p->fs_metadata().target[amd_isa::kTargetFlags] & amd_isa::kTargetFlagColor0Broadcast) == 0) [[unlikely]] {
      (void)pipelines_.erase(p);
      return nullptr;
    }
  }
  const gpu::ShaderMetadata& fm = p->fs_metadata();
  // The colours the fragment shader writes: COLOR[0] .. COLOR[k - 1], k at most the pipeline's target count.
  const uint32_t colors = static_cast<uint32_t>(__builtin_popcount(fm.color_outputs));
  if (colors > d.color_target_count || (fm.color_outputs & (fm.color_outputs + 1)) != 0) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  bool ok = true;
  // Programs.
  for (const bool fragment : {false, true}) {
    const gpu::ShaderMetadata& m = fragment ? fm : vm;
    amd_isa::ShaderProgram program;
    program.stage = fragment ? amd_isa::HwStage::Ps : amd_isa::HwStage::Vs;
    program.vgprs = static_cast<uint16_t>(m.target[amd_isa::kTargetVgprs] ? m.target[amd_isa::kTargetVgprs] : 1);
    program.sgprs = static_cast<uint16_t>(m.target[amd_isa::kTargetSgprs] ? m.target[amd_isa::kTargetSgprs] : 1);
    program.user_sgprs = static_cast<uint8_t>(m.target[amd_isa::kTargetUserSgprs]);
    program.vgpr_comp_cnt = static_cast<uint8_t>(fragment ? 0 : m.target[amd_isa::kTargetVgprCompCnt]);
    amd_isa::ProgramRegisters regs;
    if (amd_isa::build_program_registers(isa_, program, fragment ? p->fs_address() : vs->address(), true, &regs) != amd_isa::ProgramStatus::Ok)
        [[unlikely]] {
      ok = false;
      break;
    }
    for (const amd_isa::RegWrite& w : regs.view()) ok = ok && p->add(w.address / 4, w.value);
  }
  // The shader interface (11.3).
  const uint32_t params = vm.target[amd_isa::kTargetParamExports];
  ok = ok && p->add(SPI_VS_OUT_CONFIG.kIndex, SPI_VS_OUT_CONFIG.VS_EXPORT_COUNT.put(params ? params - 1 : 0));
  ok = ok && p->add(SPI_SHADER_POS_FORMAT.kIndex, SPI_SHADER_POS_FORMAT.POS0_EXPORT_FORMAT.put(SPI_SHADER_FORMAT::SPI_SHADER_4COMP));
  ok = ok && p->add(PA_CL_VS_OUT_CNTL.kIndex, 0);   // (no USE_VTX_POINT_SIZE: points take PA_SU_POINT_SIZE)
  const uint32_t ena = ps_input_ena(fm.target[amd_isa::kTargetPsInputEna]);
  ok = ok && p->add(SPI_PS_INPUT_ENA.kIndex, ena) && p->add(SPI_PS_INPUT_ADDR.kIndex, ena);
  const uint32_t interp = fm.target[amd_isa::kTargetPsInputs];
  ok = ok && interp <= 32 && p->add(SPI_PS_IN_CONTROL.kIndex, SPI_PS_IN_CONTROL.NUM_INTERP.put(interp));
  // SPI_PS_INPUT_CNTL_n: the PS's parameter n reads the VS parameter of the same semantic (a default of 0 when the VS writes none).
  for (uint32_t n = 0; ok && n < interp; ++n) {
    uint32_t value = SPI_PS_INPUT_CNTL_0.OFFSET.put(0x20);
    for (uint32_t i = 0; i < fm.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
      const gpu::ShaderLink& in = fm.inputs[i];
      if (in.location != n) continue;
      for (uint32_t o = 0; o < vm.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
        const gpu::ShaderLink& out = vm.outputs[o];
        if (out.location != gpu::ShaderLink::kNoLocation && out.semantic == in.semantic && out.semantic_index == in.semantic_index) {
          value = SPI_PS_INPUT_CNTL_0.OFFSET.put(out.location) | SPI_PS_INPUT_CNTL_0.FLAT_SHADE.put(in.flat ? 1 : 0);
        }
      }
    }
    ok = p->add(SPI_PS_INPUT_CNTL_0.kIndex + n, value);
  }
  // The colour exports: 4 bits a target in SPI_SHADER_COL_FORMAT (the GFX8 ABI's 32_ABGR for each colour it exports, else what the
  // compiler reports) and CB_SHADER_MASK all four channels of each target exported, so that the CB writes no target the shader does not.
  const bool gcn_abi = fm.target[amd_isa::kTargetAbi] == amd_isa::kAbiGcnGfx8;
  uint32_t col_format = 0, shader_mask = 0;
  for (uint32_t n = 0; n < colors; ++n) {
    const uint32_t format = gcn_abi ? uint32_t{SPI_SHADER_EX_FORMAT::SPI_SHADER_32_ABGR} : fm.target[amd_isa::kTargetColorFormat] >> (4 * n) & 0xF;
    col_format |= format << (4 * n);
    shader_mask |= (format ? 0xFu : 0u) << (4 * n);
  }
  ok = ok && p->add(SPI_SHADER_COL_FORMAT.kIndex, col_format);
  ok = ok && p->add(SPI_SHADER_Z_FORMAT.kIndex, fm.target[amd_isa::kTargetZFormat]);
  ok = ok && p->add(CB_SHADER_MASK.kIndex, shader_mask);
  const bool late = fm.discards || fm.writes_depth;
  ok = ok && p->add(DB_SHADER_CONTROL.kIndex, DB_SHADER_CONTROL.Z_EXPORT_ENABLE.put(fm.writes_depth ? 1 : 0) |
                                                  DB_SHADER_CONTROL.KILL_ENABLE.put(fm.discards ? 1 : 0) |
                                                  DB_SHADER_CONTROL.Z_ORDER.put(late ? ZOrder::LATE_Z : ZOrder::EARLY_Z_THEN_LATE_Z));
  // Rasteriser: winding on screen with +Y down (FACE 0: counter-clockwise is the front). Lines and points are never culled (the
  // hardware culls polygons only), as the interface draws them.
  ok = ok && p->add(PA_SU_SC_MODE_CNTL.kIndex, PA_SU_SC_MODE_CNTL.CULL_FRONT.put(d.cull_mode == graphics::CullMode::Front ? 1 : 0) |
                                                   PA_SU_SC_MODE_CNTL.CULL_BACK.put(d.cull_mode == graphics::CullMode::Back ? 1 : 0) |
                                                   PA_SU_SC_MODE_CNTL.FACE.put(d.front_face == graphics::FrontFace::Clockwise ? 1 : 0));
  // Blending per target (CB_BLENDn_CONTROL, consecutive), the channels written (CB_TARGET_MASK: the target's write mask for each target the
  // pipeline draws, none for the others of the pass) and the constant colour (CB_BLEND_RED .. ALPHA, the float bits).
  static_assert(CB_BLEND1_CONTROL.kIndex == CB_BLEND0_CONTROL.kIndex + 1, "CB_BLENDn_CONTROL are consecutive");
  uint32_t target_mask = 0;
  for (uint32_t n = 0; ok && n < d.color_target_count; ++n) {
    const TargetBlend t = target_blend(d, n);
    ok = p->add(CB_BLEND0_CONTROL.kIndex + n, t.control);
    target_mask |= t.mask << (4 * n);
  }
  ok = ok && p->add(CB_TARGET_MASK.kIndex, target_mask);
  if (constant != nullptr) {
    for (uint32_t c = 0; ok && c < 4; ++c) ok = p->add(CB_BLEND_RED.kIndex + c, bits(constant[c]));
  }
  // The depth test compares with depth_compare (kFeatureBlendState; CompareOp has the CompareFrag order).
  p->depth_control = d.depth_test ? DB_DEPTH_CONTROL.Z_ENABLE.put(1) | DB_DEPTH_CONTROL.Z_WRITE_ENABLE.put(d.depth_write ? 1 : 0) |
                                        DB_DEPTH_CONTROL.ZFUNC.put(static_cast<uint32_t>(d.depth_compare) & 7)
                                  : 0;
  if (!ok) [[unlikely]] {
    (void)pipelines_.erase(p);
    return nullptr;
  }
  return p;
}
void AmdPolarisGraphicsDevice::destroy_pipeline(graphics::IPipeline* pipeline) {
  if (AmdPolarisGdPipeline* p = owned(pipelines_, pipeline)) (void)pipelines_.erase(p);
}

graphics::ICommandBuffer* AmdPolarisGraphicsDevice::create_command_buffer() {
  if (!ready_) [[unlikely]] return nullptr;
  return recorders_.emplace(allocator_, kGdPushConstantBytes);
}
void AmdPolarisGraphicsDevice::destroy_command_buffer(graphics::ICommandBuffer* commands) {
  if (AmdPolarisGdCommands* r = owned(recorders_, commands)) (void)recorders_.erase(r);
}

bool AmdPolarisGraphicsDevice::present(graphics::IImage* image) {
  // The display adapter (IDriverInstance::display()) that would scan the image out is not built yet (status file, K1).
  (void)image;
  return false;
}

// ------------------------------------------------------------------------------------------------------------------- submit

struct AmdPolarisGraphicsDevice::Builder {
  GdMemory arena{};
  uint64_t data_limit = 0, data_used = 0;
  AmdPolarisCommandWriter* writer = nullptr;
  bool overflow = false;
  GdJobInfo info{};
  // The pass being drawn: its colour targets (target is targets[0]) and its depth image.
  const AmdPolarisGdImage* target = nullptr;
  const AmdPolarisGdImage* targets[graphics::kMaxColorTargets] = {};
  uint32_t target_count = 0;
  const AmdPolarisGdImage* depth = nullptr;
  uint32_t samples = 1;   // the pass's samples per pixel (11.3: every attachment has them)
  // CB_COLORn_INFO may be set for n below this (the first pass of a submit turns off every target it does not use).
  uint32_t colour_bound = graphics::kMaxColorTargets;
  bool is_target(const AmdPolarisGdImage* image) const {
    for (uint32_t n = 0; n < target_count; ++n) {
      if (targets[n] == image) return true;
    }
    return false;
  }
  // Room for `bytes` of data (aligned to `align`); the CPU view and the GPU address.
  bool data(uint64_t bytes, uint64_t align, ByteView* cpu, uint64_t* gpu) {
    const uint64_t start = (data_used + align - 1) & ~(align - 1);
    if (start > data_limit || bytes > data_limit - start) [[unlikely]] {
      overflow = true;
      return false;
    }
    *cpu = arena.cpu.subview(start, bytes);
    *gpu = arena.gpu + start;
    data_used = start + bytes;
    return true;
  }
};

struct AmdPolarisGraphicsDevice::Bindings {
  const AmdPolarisGdPipeline* pipeline = nullptr;
  const AmdPolarisGdPipeline* emitted = nullptr;
  const AmdPolarisGdBuffer* vertex[graphics::kMaxVertexBuffers] = {};
  uint64_t vertex_offset[graphics::kMaxVertexBuffers] = {};
  const AmdPolarisGdBuffer* index = nullptr;
  graphics::IndexType index_type = graphics::IndexType::Uint16;
  uint64_t index_offset = 0;
  const AmdPolarisGdImage* texture[kGdTextureUnits] = {};
  graphics::SamplerDesc sampler[kGdTextureUnits] = {};
  uint32_t constants_offset = 0, constants_size = 0;
  graphics::PrimitiveTopology topology = graphics::PrimitiveTopology::TriangleList;
  // Viewport (float bits) and scissor; `dirty` when not yet emitted.
  uint32_t vx = 0, vy = 0, vw = 0, vh = 0, vmin = 0, vmax = kOne;
  graphics::Rect2D scissor{};
  bool region_dirty = true;
  bool in_pass = false;
  uint32_t depth_control = 0xFFFFFFFFu;   // DB_DEPTH_CONTROL as last emitted (none yet)
  // PA_SC_AA_CONFIG, DB_EQAA, PA_SC_MODE_CNTL_0, DB_ALPHA_TO_MASK as last emitted (msaa_emitted false: none yet).
  uint32_t msaa[4] = {};
  bool msaa_emitted = false;
  bool internal = false;   // the resolve's own draws: they sample a multisampled image's resolve surface
};

namespace {

// The multisample state of a draw (11.3; Registers PA_SC_AA_CONFIG, DB_EQAA, PA_SC_MODE_CNTL_0, DB_ALPHA_TO_MASK). Triangles of a pipeline
// with `multisample` in a pass of several samples are rasterised at the pass's sample positions: MSAA_NUM_SAMPLES, MSAA_EXPOSED_SAMPLES and
// the DB's anchor, mask-export and alpha-to-mask sample counts log2 of the samples, MAX_SAMPLE_DIST the farthest coordinate of the standard
// pattern (in sixteenths: 4, 6, 7 for 2, 4, 8 samples), MSAA_ENABLE. Everything else - a pipeline without multisample, lines and points,
// single-sample passes - is rasterised with one sample at the pixel centre, which covers every sample of the pixel (the interface's
// rule; Mesa programs a non-multisample rasteriser the same way: AA_CONFIG 0). Alpha to coverage only with multisample, with the dither
// offsets 3, 1, 0, 2 and OFFSET_ROUND that radeonsi writes (status file: the documents name the fields only). PA_SC_MODE_CNTL_0 keeps the
// viewport scissor on.
struct MsaaState {
  uint32_t regs[4] = {};
};
uint32_t max_sample_distance(uint32_t samples) {
  const graphics::SamplePosition* p = graphics::standard_sample_positions(samples);
  uint32_t distance = 0;
  for (uint32_t i = 0; p != nullptr && i < samples; ++i) {
    const uint32_t x = static_cast<uint32_t>(p[i].x < 0 ? -p[i].x : p[i].x), y = static_cast<uint32_t>(p[i].y < 0 ? -p[i].y : p[i].y);
    distance = x > distance ? x : distance;
    distance = y > distance ? y : distance;
  }
  return distance;
}
MsaaState msaa_state(uint32_t pass_samples, bool multisample, bool triangles, bool alpha_to_coverage) {
  MsaaState m;
  const bool on = pass_samples > 1 && multisample && triangles;
  const uint32_t log = pass_samples > 1 ? 31u - static_cast<uint32_t>(__builtin_clz(pass_samples)) : 0u;
  m.regs[0] = on ? PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES.put(log) | PA_SC_AA_CONFIG.MAX_SAMPLE_DIST.put(max_sample_distance(pass_samples)) |
                       PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES.put(log)
                 : 0u;
  m.regs[1] = on ? DB_EQAA.MAX_ANCHOR_SAMPLES.put(log) | DB_EQAA.MASK_EXPORT_NUM_SAMPLES.put(log) | DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES.put(log) : 0u;
  m.regs[2] = PA_SC_MODE_CNTL_0.VPORT_SCISSOR_ENABLE.put(1) | PA_SC_MODE_CNTL_0.MSAA_ENABLE.put(on ? 1 : 0);
  m.regs[3] = on && alpha_to_coverage ? DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE.put(1) | DB_ALPHA_TO_MASK.ALPHA_TO_MASK_OFFSET0.put(3) |
                                            DB_ALPHA_TO_MASK.ALPHA_TO_MASK_OFFSET1.put(1) | DB_ALPHA_TO_MASK.ALPHA_TO_MASK_OFFSET2.put(0) |
                                            DB_ALPHA_TO_MASK.ALPHA_TO_MASK_OFFSET3.put(2) | DB_ALPHA_TO_MASK.OFFSET_ROUND.put(1)
                                      : 0u;
  return m;
}

}  // namespace

// The standard sample positions of `samples` (IGraphicsDevice's Direct3D patterns, in sixteenths of a pixel, +y down) in the four pixels
// of a 2 x 2 quad (PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 .. X1Y1_3: 4 bits signed a coordinate, S0_X in bits 3:0), and the centroid priority:
// the samples ordered by their distance from the centre (PA_SC_CENTROID_PRIORITY_0/1 DISTANCE_0 .. 15, wrapping round the count).
bool AmdPolarisGraphicsDevice::sample_locations(AmdPolarisCommandWriter& w, uint32_t samples) {
  if (samples <= 1) return true;
  const graphics::SamplePosition* p = graphics::standard_sample_positions(samples);
  if (p == nullptr || samples > 16) [[unlikely]] return fail(GdFailure::StateRefused);
  uint32_t locs[4] = {};
  for (uint32_t i = 0; i < samples; ++i) {
    const uint32_t shift = (i % 4) * 8;
    locs[i / 4] |= (static_cast<uint32_t>(p[i].x) & 0xFu) << shift | (static_cast<uint32_t>(p[i].y) & 0xFu) << (shift + 4);
  }
  static_assert(PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_3.kIndex == PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0.kIndex + 15, "the sample locations are consecutive");
  uint32_t words[16];
  for (uint32_t k = 0; k < 16; ++k) words[k] = locs[k % 4];
  uint32_t order[16];
  uint32_t distance[16];
  for (uint32_t i = 0; i < samples; ++i) {
    order[i] = i;
    distance[i] = static_cast<uint32_t>(p[i].x * p[i].x + p[i].y * p[i].y);
  }
  for (uint32_t i = 1; i < samples; ++i) {   // insertion sort: stable, at most 16 entries
    for (uint32_t j = i; j > 0 && distance[order[j - 1]] > distance[order[j]]; --j) {
      const uint32_t t = order[j];
      order[j] = order[j - 1];
      order[j - 1] = t;
    }
  }
  uint32_t priority[2] = {};
  for (uint32_t k = 0; k < 16; ++k) priority[k / 8] |= order[k % samples] << (4 * (k % 8));
  static_assert(PA_SC_CENTROID_PRIORITY_1.kIndex == PA_SC_CENTROID_PRIORITY_0.kIndex + 1, "PA_SC_CENTROID_PRIORITY_0/1");
  return pm4_set_registers(w, PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0.kIndex, words) && pm4_set_registers(w, PA_SC_CENTROID_PRIORITY_0.kIndex, priority);
}

// The CB_COLORn registers (11.3, Descriptors 6.2, SouthernSeaIslands.md 9.10 step 4), consecutive: BASE, PITCH, SLICE, VIEW, INFO, ATTRIB,
// DCC_CONTROL, CMASK, CMASK_SLICE, FMASK, FMASK_SLICE, CLEAR_WORD0/1, DCC_BASE. Bases are addresses >> 8 (no tile swizzle, no DCC, no fast
// clear). A single-sample surface has no FMASK or CMASK: the FMASK base and tile index name the colour surface itself (9.10 step 4, as Mesa
// does), and the CMASK base too. A multisampled one: NUM_SAMPLES and NUM_FRAGMENTS log2 of its samples (one fragment a sample), FMASK
// compression on (INFO.COMPRESSION), its FMASK (tile index 14, FMASK_TILE_MAX, the slice) and CMASK. `resolve_surface`: the image's
// single-sample resolve surface (2D, tile index 14) instead of the image.
bool AmdPolarisGraphicsDevice::colour_target(AmdPolarisCommandWriter& w, uint32_t n, const AmdPolarisGdImage* t, bool resolve_surface) {
  const PolarisFormatInfo& f = format_info(t->polaris_format());
  uint32_t info = CB_COLOR0_INFO.FORMAT.put(f.cb_format) | CB_COLOR0_INFO.NUMBER_TYPE.put(f.cb_number) | CB_COLOR0_INFO.COMP_SWAP.put(f.cb_swap) |
                  CB_COLOR0_INFO.BLEND_CLAMP.put(1);
  uint64_t base = t->address();
  uint32_t pitch = t->pitch(), rows = t->rows(), tile = t->tile_index(), attrib = 0, pitch_reg = 0;
  uint64_t cmask = 0, fmask = 0;
  uint32_t cmask_slice = 0, fmask_slice = 0;
  if (resolve_surface) {
    base = t->resolve_address();
    pitch = t->resolve_layout().pitch;
    rows = t->resolve_layout().height;
    tile = msaa_index_;
  }
  const bool msaa = !resolve_surface && t->samples() > 1;
  if (msaa) {
    const uint32_t log = 31u - static_cast<uint32_t>(__builtin_clz(t->samples()));
    info |= CB_COLOR0_INFO.COMPRESSION.put(1);
    attrib = CB_COLOR0_ATTRIB.NUM_SAMPLES.put(log) | CB_COLOR0_ATTRIB.NUM_FRAGMENTS.put(log) | CB_COLOR0_ATTRIB.FMASK_TILE_MODE_INDEX.put(msaa_index_);
    pitch_reg = CB_COLOR0_PITCH.FMASK_TILE_MAX.put(t->fmask().pitch_tile_max);
    cmask = t->cmask_address();
    cmask_slice = CB_COLOR0_CMASK_SLICE.TILE_MAX.put(t->cmask().slice_tile_max);
    fmask = t->fmask_address();
    fmask_slice = CB_COLOR0_FMASK_SLICE.TILE_MAX.put(t->fmask().slice_tile_max);
  } else {
    attrib = CB_COLOR0_ATTRIB.FMASK_TILE_MODE_INDEX.put(tile);
    cmask = base;
    fmask = base;
  }
  attrib |= CB_COLOR0_ATTRIB.TILE_MODE_INDEX.put(tile);
  pitch_reg |= CB_COLOR0_PITCH.TILE_MAX.put(pitch / 8 - 1);
  const uint32_t words[] = {
      static_cast<uint32_t>(base >> 8),                                        // BASE
      pitch_reg,                                                                // PITCH
      CB_COLOR0_SLICE.TILE_MAX.put(pitch * rows / 64 - 1),                      // SLICE
      0,                                                                        // VIEW
      info,                                                                     // INFO
      attrib,                                                                   // ATTRIB
      0,                                                                        // DCC_CONTROL
      static_cast<uint32_t>(cmask >> 8), cmask_slice,                           // CMASK, CMASK_SLICE
      static_cast<uint32_t>(fmask >> 8), fmask_slice,                           // FMASK, FMASK_SLICE
      0, 0, 0,                                                                  // CLEAR_WORD0, CLEAR_WORD1, DCC_BASE
  };
  static_assert(CB_COLOR0_DCC_BASE.kIndex == CB_COLOR0_BASE.kIndex + 13 && CB_COLOR0_FMASK.kIndex == CB_COLOR0_BASE.kIndex + 9 &&
                    CB_COLOR0_CMASK.kIndex == CB_COLOR0_BASE.kIndex + 7,
                "the CB_COLORn registers are consecutive");
  return pm4_set_registers(w, CB_COLOR0_BASE.kIndex + n * kGdColorTargetStride, words);
}

// The depth target of a pass (11.3, Registers): a 1D thin Z_32_FLOAT surface without HTILE (TILE_SURFACE_ENABLE 0, so no
// DB_HTILE_* and no fast clear) and without stencil (DB_STENCIL_INFO FORMAT invalid); DB_DEPTH_INFO carries the entry's array mode
// and pipe configuration with ADDR5_SWIZZLE_MASK 1 (no texture-compatible HTILE, Descriptors 6.3); HiZ and HiS forced off. Its clear
// is a CP DMA fill with the depth value: a fill of one value is the same in any tiling. Without a depth image the DB's targets are off.
bool AmdPolarisGraphicsDevice::depth_target(AmdPolarisCommandWriter& w, const AmdPolarisGdImage* depth, const graphics::RenderPassBegin& pass) {
  if (depth == nullptr) {
    const uint32_t none[] = {0, 0};   // DB_Z_INFO, DB_STENCIL_INFO
    return pm4_set_registers(w, DB_Z_INFO.kIndex, none);
  }
  if (pass.clear_depth) {
    if (pm4_dma_fill(w, depth->address(), bits(pass.clear_depth_value), depth->bytes()) != RenderStatus::Ok) [[unlikely]] return false;
  }
  // The image's entry: the 1D thin one (depth_index_), or for a multisampled image its 2D thin entry, whose macro-tile parameters
  // DB_DEPTH_INFO also carries (the codes of the entry the layout used, 9.8) and whose samples DB_Z_INFO.NUM_SAMPLES gives as log2.
  const uint32_t tile_word = chip_.info->tile_table->tile[depth->tile_index()];
  const TileMode mode = decode_tile_mode(tile_word);
  const uint32_t base = static_cast<uint32_t>(depth->address() >> 8);
  uint32_t info = DB_DEPTH_INFO.ADDR5_SWIZZLE_MASK.put(1) | DB_DEPTH_INFO.ARRAY_MODE.put(static_cast<uint32_t>(mode.array_mode)) |
                  DB_DEPTH_INFO.PIPE_CONFIG.put(mode.pipe_config);
  if (depth->tiled_2d()) {
    const MacroTileMode& m = depth->layout_2d().macro;
    info |= DB_DEPTH_INFO.BANK_WIDTH.put(macro_field_code(m.bank_width)) | DB_DEPTH_INFO.BANK_HEIGHT.put(macro_field_code(m.bank_height)) |
            DB_DEPTH_INFO.MACRO_TILE_ASPECT.put(macro_field_code(m.macro_aspect)) | DB_DEPTH_INFO.NUM_BANKS.put(bank_count_code(m.banks));
  }
  const uint32_t log_samples = 31u - static_cast<uint32_t>(__builtin_clz(depth->samples()));
  const uint32_t z_info = DB_Z_INFO.FORMAT.put(ZFormat::Z_32_FLOAT) | DB_Z_INFO.NUM_SAMPLES.put(log_samples) |
                          DB_Z_INFO.TILE_SPLIT.put(reg::kGbTileMode0_TileSplit.take(tile_word)) | DB_Z_INFO.TILE_MODE_INDEX.put(depth->tile_index());
  // DB_DEPTH_INFO, DB_Z_INFO, DB_STENCIL_INFO, the Z and stencil read and write bases, DB_DEPTH_SIZE, DB_DEPTH_SLICE are consecutive.
  const uint32_t words[] = {info, z_info, 0, base, base, base, base,
                            DB_DEPTH_SIZE.PITCH_TILE_MAX.put(depth->pitch() / 8 - 1) | DB_DEPTH_SIZE.HEIGHT_TILE_MAX.put(depth->rows() / 8 - 1),
                            DB_DEPTH_SLICE.SLICE_TILE_MAX.put(depth->pitch() * depth->rows() / 64 - 1)};
  bool ok = pm4_set_registers(w, DB_DEPTH_INFO.kIndex, words);
  ok = ok && pm4_set_register(w, DB_DEPTH_VIEW.kIndex, 0);
  ok = ok && pm4_set_register(w, DB_HTILE_SURFACE.kIndex, 0);
  ok = ok && pm4_set_register(w, DB_DEPTH_CLEAR.kIndex, bits(pass.clear_depth_value));
  ok = ok && pm4_set_register(w, DB_RENDER_OVERRIDE.kIndex, DB_RENDER_OVERRIDE.FORCE_HIZ_ENABLE.put(ForceControl::FORCE_DISABLE) |
                                                              DB_RENDER_OVERRIDE.FORCE_HIS_ENABLE0.put(ForceControl::FORCE_DISABLE) |
                                                              DB_RENDER_OVERRIDE.FORCE_HIS_ENABLE1.put(ForceControl::FORCE_DISABLE));
  return ok;
}

// The colour targets of a pass (kFeatureMultipleTargets): `color` and the extra_colors after it, colour attachments of this device of the
// first one's extent, each once, with no gap (kFeature4ColorTargetGaps is not offered; empty slots after the last image are not targets).
// Each is cleared by a CP DMA fill with the clear colour in its own byte order (11.5) and bound as CB_COLORn (n = 0 .. 7 at a stride of
// 0x3C bytes, 11.3); the targets an earlier pass of the submit had and this one has not are turned off (CB_COLORn_INFO FORMAT invalid).
bool AmdPolarisGraphicsDevice::begin_pass(Builder& b, const graphics::RenderPassBegin& pass) {
  AmdPolarisCommandWriter& w = *b.writer;
  const AmdPolarisGdImage* target = owned(images_, pass.color);
  if (target == nullptr || (target->desc().usage & graphics::kImageColorAttachment) == 0) [[unlikely]] return fail(GdFailure::BadPass);
  const uint32_t width = target->desc().extent.width, height = target->desc().extent.height;
  const AmdPolarisGdImage* targets[graphics::kMaxColorTargets] = {target};
  uint32_t count = 1;
  for (uint32_t n = 0; n + 1 < graphics::kMaxColorTargets; ++n) {
    if (pass.extra_colors[n] == nullptr) continue;
    const AmdPolarisGdImage* extra = owned(images_, pass.extra_colors[n]);
    if (extra == nullptr || n + 1 != count || (extra->desc().usage & graphics::kImageColorAttachment) == 0 || extra->desc().extent.width != width ||
        extra->desc().extent.height != height) [[unlikely]] {
      return fail(GdFailure::BadPass);
    }
    for (uint32_t k = 0; k < count; ++k) {
      if (targets[k] == extra) [[unlikely]] return fail(GdFailure::BadPass);   // one image twice
    }
    targets[count++] = extra;
  }
  if (pass.color_target_count > graphics::kMaxColorTargets) [[unlikely]] return fail(GdFailure::BadPass);
  const AmdPolarisGdImage* depth = nullptr;
  if (pass.depth != nullptr) {
    depth = owned(images_, pass.depth);
    // A depth image of this device at least as large as the colour targets (the pass is the colour targets' size).
    if (depth == nullptr || !depth->depth() || depth->desc().extent.width < width || depth->desc().extent.height < height) [[unlikely]] {
      return fail(GdFailure::BadPass);
    }
  }
  // Every attachment of a pass has the same samples per pixel (ImageDesc::samples).
  const uint32_t samples = target->samples();
  for (uint32_t n = 1; n < count; ++n) {
    if (targets[n]->samples() != samples) [[unlikely]] return fail(GdFailure::BadPass);
  }
  if (depth != nullptr && depth->samples() != samples) [[unlikely]] return fail(GdFailure::BadPass);
  b.target = target;
  for (uint32_t n = 0; n < graphics::kMaxColorTargets; ++n) b.targets[n] = targets[n];
  b.target_count = count;
  b.depth = depth;
  b.samples = samples;
  bool ok = true;
  static_assert(CB_COLOR1_BASE.kIndex == CB_COLOR0_BASE.kIndex + kGdColorTargetStride, "CB_COLORn are 0x3C bytes apart");
  static_assert(CB_COLOR7_INFO.kIndex == CB_COLOR0_INFO.kIndex + 7 * kGdColorTargetStride, "CB_COLOR7_INFO");
  for (uint32_t n = 0; ok && n < count; ++n) {
    const AmdPolarisGdImage* t = targets[n];
    // The clear (11.5): a CP DMA fill of the whole surface with the packed colour.
    if (pass.clear_color) {
      const uint32_t r = unorm8(pass.clear_color_value.x), g = unorm8(pass.clear_color_value.y), bl = unorm8(pass.clear_color_value.z),
                     a = unorm8(pass.clear_color_value.w);
      const bool rgba = t->desc().format == graphics::Format::R8G8B8A8Unorm;
      const uint32_t value = rgba ? (r | g << 8 | bl << 16 | a << 24) : (bl | g << 8 | r << 16 | a << 24);
      // Every sample of every pixel takes the colour (a fill is the same in any tiling); a multisampled surface's FMASK goes back to
      // every sample in fragment 0 and its CMASK to the compressed state, which with that colour is the cleared image.
      bool filled = pm4_dma_fill(w, t->address(), value, t->bytes()) == RenderStatus::Ok;
      if (t->samples() > 1) {
        filled = filled && pm4_dma_fill(w, t->fmask_address(), kGdFmaskFragment0, t->fmask().surface.bytes) == RenderStatus::Ok &&
                 pm4_dma_fill(w, t->cmask_address(), kGdCmaskCompressedWord, t->cmask().slice_bytes) == RenderStatus::Ok;
      }
      if (!filled) [[unlikely]] {
        b.overflow = !w.ok();
        return b.overflow ? false : fail(GdFailure::StateRefused);
      }
      ++b.info.clears;
    }
    ok = colour_target(w, n, t, false);
  }
  for (uint32_t n = count; ok && n < b.colour_bound; ++n) ok = pm4_set_register(w, CB_COLOR0_INFO.kIndex + n * kGdColorTargetStride, 0);
  b.colour_bound = count;
  // Every channel of every target until a pipeline's draw sets its own mask.
  ok = ok && pm4_set_register(w, CB_TARGET_MASK.kIndex, count == 8 ? 0xFFFFFFFFu : (1u << (4 * count)) - 1u);
  const uint32_t window[] = {PA_SC_WINDOW_SCISSOR_TL.WINDOW_OFFSET_DISABLE.put(1),
                             PA_SC_WINDOW_SCISSOR_BR.BR_X.put(width) | PA_SC_WINDOW_SCISSOR_BR.BR_Y.put(height)};
  ok = ok && pm4_set_registers(w, PA_SC_WINDOW_SCISSOR_TL.kIndex, window);
  const uint32_t screen[] = {0, PA_SC_SCREEN_SCISSOR_BR.BR_X.put(width) | PA_SC_SCREEN_SCISSOR_BR.BR_Y.put(height)};
  ok = ok && pm4_set_registers(w, PA_SC_SCREEN_SCISSOR_TL.kIndex, screen);
  ok = ok && depth_target(w, depth, pass);
  ok = ok && sample_locations(w, samples);
  if (!ok) [[unlikely]] {
    b.overflow = !w.ok();
    return b.overflow ? false : fail(GdFailure::StateRefused);
  }
  ++b.info.passes;
  return true;
}

bool AmdPolarisGraphicsDevice::draw(Builder& b, Bindings& s, const DrawArgs& c, ConstByteView constants) {
  AmdPolarisCommandWriter& w = *b.writer;
  if (!s.in_pass || s.pipeline == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
  // The topologies of kFeatureLines: triangle, line and point lists (the adjacency lists need a geometry shader, patches tessellation).
  const Optional<uint32_t> primitive = primitive_type(s.topology);
  if (!primitive.has_value()) [[unlikely]] return fail(GdFailure::Unsupported);
  // The pipeline draws into its first color_target_count targets: the pass must have them.
  if (s.pipeline->targets() > b.target_count) [[unlikely]] return fail(GdFailure::BadDraw);
  const graphics::GraphicsPipelineDesc& d = s.pipeline->desc();
  const bool indexed = c.indexed;
  if (c.count == 0) return true;
  // The element the attributes start at: the first vertex, or the indexed draw's vertex offset (folded into each V# base, since the ABI has
  // no base-vertex user SGPR).
  const int64_t base_vertex = indexed ? int64_t{c.vertex_offset} : int64_t{c.first};
  // The descriptor table and the constants.
  ByteView table;
  uint64_t table_gpu = 0;
  if (!b.data(kGdTableBytes, 256, &table, &table_gpu)) [[unlikely]] return false;
  for (uint32_t i = 0; i < d.attribute_count; ++i) {
    const graphics::VertexAttribute& a = d.attributes[i];
    const AmdPolarisGdBuffer* buffer = s.vertex[a.slot];
    if (buffer == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t stride = a.slot == 0 ? d.vertex_stride : d.slot_strides[a.slot];
    const VertexFetch fetch = vertex_fetch(a.format).value();
    const int64_t start = static_cast<int64_t>(s.vertex_offset[a.slot] + a.offset) + base_vertex * int64_t{stride};
    if (start < 0 || static_cast<uint64_t>(start) > buffer->size() || stride >= (1u << 14)) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint64_t avail = buffer->size() - static_cast<uint64_t>(start);
    uint64_t records = stride ? (avail >= fetch.bytes ? (avail - fetch.bytes) / stride + 1 : 0) : avail;
    records = records > 0xFFFFFFFFu ? 0xFFFFFFFFu : records;
    BufferDescriptorArgs v;
    v.address = buffer->address() + static_cast<uint64_t>(start);
    v.stride = stride;
    v.num_records = static_cast<uint32_t>(records);
    v.data_format = fetch.data;
    v.num_format = fetch.number;
    for (uint32_t k = 0; k < 4; ++k) v.dst_sel[k] = fetch.sel[k];
    uint32_t words[kBufferDescriptorDwords];
    if (buffer_descriptor(v, ArrayView<uint32_t>(words, kBufferDescriptorDwords)) != DescriptorResult::Ok) [[unlikely]] {
      return fail(GdFailure::StateRefused);
    }
    for (uint32_t k = 0; k < kBufferDescriptorDwords; ++k) store32(table, 16u * a.location + 4u * k, words[k]);
  }
  for (uint32_t u = 0; u < d.texture_count; ++u) {
    const AmdPolarisGdImage* image = s.texture[u];
    if (image == nullptr || ((image->desc().usage & graphics::kImageSampled) == 0 && !s.internal)) [[unlikely]] return fail(GdFailure::TextureRefused);
    if (b.is_target(image)) [[unlikely]] return fail(GdFailure::BadPass);
    const GdSampledSurface surface = image->sampled_surface();
    ImageDescriptorArgs t;
    t.address = surface.address;
    t.format = image->polaris_format();
    t.width = image->desc().extent.width;
    t.height = image->desc().extent.height;
    t.pitch = surface.pitch;
    t.tiling_index = surface.tile_index;
    uint32_t words[kImageDescriptorDwords];
    uint32_t sampler[kSamplerDwords];
    if (image_descriptor(t, ArrayView<uint32_t>(words, kImageDescriptorDwords)) != DescriptorResult::Ok ||
        !sampler_words(s.sampler[u], ArrayView<uint32_t>(sampler, kSamplerDwords))) [[unlikely]] {
      return fail(GdFailure::TextureRefused);
    }
    for (uint32_t k = 0; k < kImageDescriptorDwords; ++k) store32(table, 256u + 32u * u + 4u * k, words[k]);
    for (uint32_t k = 0; k < kSamplerDwords; ++k) store32(table, 768u + 16u * u + 4u * k, sampler[k]);
  }
  uint64_t constants_gpu = scratch_.gpu;   // no constants: a zeroed block
  if (s.constants_size != 0) {
    ConstByteView pushed;
    if (!constants.try_subview(s.constants_offset, s.constants_size, &pushed)) [[unlikely]] return fail(GdFailure::BadDraw);
    ByteView block;
    if (!b.data(pushed.size(), 256, &block, &constants_gpu)) [[unlikely]] return false;
    block.copy_from(pushed);
  }
  bool ok = true;
  if (s.emitted != s.pipeline) {
    for (const GdRegister& r : s.pipeline->registers()) ok = ok && pm4_set_register(w, r.index, r.value);
    s.emitted = s.pipeline;
  }
  const uint32_t depth_control = b.depth ? s.pipeline->depth_control : 0;
  if (depth_control != s.depth_control) {
    ok = ok && pm4_set_register(w, DB_DEPTH_CONTROL.kIndex, depth_control);
    s.depth_control = depth_control;
  }
  // The multisample state of the draw (msaa_state): emitted when it changes.
  const MsaaState m = msaa_state(b.samples, d.multisample, s.topology == graphics::PrimitiveTopology::TriangleList, d.alpha_to_coverage);
  static_assert(PA_SC_AA_CONFIG.kIndex != DB_EQAA.kIndex, "");
  const uint32_t msaa_index[4] = {PA_SC_AA_CONFIG.kIndex, DB_EQAA.kIndex, PA_SC_MODE_CNTL_0.kIndex, DB_ALPHA_TO_MASK.kIndex};
  for (uint32_t k = 0; k < 4; ++k) {
    if (!s.msaa_emitted || s.msaa[k] != m.regs[k]) ok = ok && pm4_set_register(w, msaa_index[k], m.regs[k]);
    s.msaa[k] = m.regs[k];
  }
  s.msaa_emitted = true;
  if (s.region_dirty) {
    // PA_CL_VPORT_*: scale (w/2, h/2, max - min), offset (x + w/2, y + h/2, min); the scissor clamped to the target.
    const uint32_t hw = f32_mul(s.vw, kHalf), hh = f32_mul(s.vh, kHalf);
    const uint32_t viewport[] = {hw, f32_add(s.vx, hw), hh, f32_add(s.vy, hh), f32_sub(s.vmax, s.vmin), s.vmin};
    ok = ok && pm4_set_registers(w, PA_CL_VPORT_XSCALE.kIndex, viewport);
    // The depth a fragment keeps is clamped to the viewport's range (PA_SC_VPORT_ZMIN_0 / ZMAX_0), whichever way round it is given.
    sf::Env env;
    const bool reversed = sf::compare(sf::Format::F32, s.vmax, s.vmin, false, env) == sf::Order::Less;
    const uint32_t zrange[] = {reversed ? s.vmax : s.vmin, reversed ? s.vmin : s.vmax};
    ok = ok && pm4_set_registers(w, PA_SC_VPORT_ZMIN_0.kIndex, zrange);
    const int64_t tw = b.target->desc().extent.width, th = b.target->desc().extent.height;
    auto clamp = [](int64_t v, int64_t hi) { return static_cast<uint32_t>(v < 0 ? 0 : v > hi ? hi : v); };
    const uint32_t x0 = clamp(s.scissor.x, tw), y0 = clamp(s.scissor.y, th);
    const uint32_t x1 = clamp(int64_t{s.scissor.x} + s.scissor.width, tw), y1 = clamp(int64_t{s.scissor.y} + s.scissor.height, th);
    const uint32_t scissor[] = {PA_SC_VPORT_SCISSOR_0_TL.TL_X.put(x0) | PA_SC_VPORT_SCISSOR_0_TL.TL_Y.put(y0) |
                                    PA_SC_VPORT_SCISSOR_0_TL.WINDOW_OFFSET_DISABLE.put(1),
                                PA_SC_VPORT_SCISSOR_0_BR.BR_X.put(x1) | PA_SC_VPORT_SCISSOR_0_BR.BR_Y.put(y1)};
    ok = ok && pm4_set_registers(w, PA_SC_VPORT_SCISSOR_0_TL.kIndex, scissor);
    s.region_dirty = false;
  }
  // User SGPRs s[0:1] constants, s[2:3] the table, for the VS and the PS.
  const uint32_t user[] = {static_cast<uint32_t>(constants_gpu), static_cast<uint32_t>(constants_gpu >> 32), static_cast<uint32_t>(table_gpu),
                           static_cast<uint32_t>(table_gpu >> 32)};
  ok = ok && pm4_set_registers(w, SPI_SHADER_USER_DATA_VS_0.kIndex, user) && pm4_set_registers(w, SPI_SHADER_USER_DATA_PS_0.kIndex, user);
  if (!ok) [[unlikely]] {
    b.overflow = true;
    return false;
  }
  DirectDraw draw;
  draw.primitive = primitive.value();
  draw.count = c.count;
  draw.instances = 1;   // kFeatureInstancing not offered: one instance
  if (indexed) {
    if (s.index == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
    const uint32_t size = s.index_type == graphics::IndexType::Uint32 ? 4 : 2;
    const uint64_t first = s.index_offset + uint64_t{c.first} * size;
    if (first > s.index->size() || (s.index->size() - first) / size < c.count || (first & (size - 1)) != 0) [[unlikely]] {
      return fail(GdFailure::BadDraw);
    }
    const uint64_t max = (s.index->size() - first) / size;
    draw.indexed = true;
    draw.index_size = size == 4 ? IndexSize::U32 : IndexSize::U16;
    draw.index_address = s.index->address() + first;
    draw.max_indices = static_cast<uint32_t>(max > 0xFFFFFFFFu ? 0xFFFFFFFFu : max);
  }
  const RenderStatus status = pm4_draw(w, draw);
  if (status != RenderStatus::Ok) [[unlikely]] {
    if (status == RenderStatus::TooLong) {
      b.overflow = true;
      return false;
    }
    return fail(GdFailure::StateRefused);
  }
  ++b.info.draws;
  return true;
}

// ICommandBuffer::resolve_image (kFeatureMultisample): the samples of a multisampled colour image averaged into a single-sample colour image
// of the same format and extent. The CB resolves (11.5: CB_COLOR_CONTROL.MODE = CB_RESOLVE) from CB_COLOR0, the multisampled surface with
// its FMASK and CMASK, into CB_COLOR1 when a draw covers the pixels; the destination must be tiled with the source's micro-tile mode, which
// the device's linear-aligned images are not (Mesa's rule for GFX6 to GFX8, status file), so the resolve writes the source's own
// single-sample 2D surface (tile index 14, thin micro tiles like the source) and a second draw samples that surface into the destination.
// Both draws cover the image with one triangle; the CB and its metadata are flushed before and after the CB_RESOLVE draw (as Mesa does),
// the texture caches invalidated before the copy reads, and after it the destination is flushed and L2 written back as at the end of a pass.
// Depth resolves (kFeatureDepthResolve), the other modes (kFeatureResolveModes) and other layers (kFeature3MultisampleArrays) are not
// offered: Unsupported.
bool AmdPolarisGraphicsDevice::resolve(Builder& b, Bindings& s, const graphics::RecordedCommand& c) {
  AmdPolarisCommandWriter& w = *b.writer;
  const AmdPolarisGdImage* dst = owned(images_, c.image);
  const AmdPolarisGdImage* src = owned(images_, c.image2);
  if (dst == nullptr || src == nullptr || dst == src || src->samples() < 2 || dst->samples() != 1) [[unlikely]] return fail(GdFailure::BadDraw);
  if (src->depth() || c.count != static_cast<uint32_t>(graphics::ResolveMode::Average) || c.first != 0) [[unlikely]] {
    return fail(GdFailure::Unsupported);
  }
  if (dst->depth() || dst->desc().format != src->desc().format || dst->desc().extent.width != src->desc().extent.width ||
      dst->desc().extent.height != src->desc().extent.height || blit_resolve_ == nullptr) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  const AmdPolarisGdPipeline* resolve_pipeline = owned(pipelines_, static_cast<const graphics::IPipeline*>(blit_resolve_));
  const AmdPolarisGdPipeline* copy_pipeline = owned(pipelines_, static_cast<const graphics::IPipeline*>(blit_copy_));
  const AmdPolarisGdBuffer* vertices = owned(buffers_, static_cast<const graphics::IBuffer*>(blit_vertices_));
  if (resolve_pipeline == nullptr || copy_pipeline == nullptr || vertices == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
  const uint32_t width = src->desc().extent.width, height = src->desc().extent.height;
  sf::Env env;
  const uint32_t fw = static_cast<uint32_t>(sf::from_int(sf::Format::F32, width, env));
  const uint32_t fh = static_cast<uint32_t>(sf::from_int(sf::Format::F32, height, env));
  // The bindings of one of the two draws: the pipeline, the triangle, the whole image as viewport and scissor.
  auto blit = [&](const AmdPolarisGdPipeline* pipeline) {
    Bindings r;
    r.pipeline = pipeline;
    r.vertex[0] = vertices;
    r.in_pass = true;
    r.internal = true;
    r.vw = fw;
    r.vh = fh;
    r.scissor = graphics::Rect2D{0, 0, width, height};
    return r;
  };
  const uint32_t window[] = {PA_SC_WINDOW_SCISSOR_TL.WINDOW_OFFSET_DISABLE.put(1),
                             PA_SC_WINDOW_SCISSOR_BR.BR_X.put(width) | PA_SC_WINDOW_SCISSOR_BR.BR_Y.put(height)};
  const uint32_t screen[] = {0, PA_SC_SCREEN_SCISSOR_BR.BR_X.put(width) | PA_SC_SCREEN_SCISSOR_BR.BR_Y.put(height)};
  const uint32_t no_depth[] = {0, 0};   // DB_Z_INFO, DB_STENCIL_INFO
  // 1. CB_RESOLVE: CB_COLOR0 the source, CB_COLOR1 its resolve surface, the other targets off.
  bool ok = pm4_barrier(w, Pm4Ring::Graphics, barrier::kFlushCbData | barrier::kFlushCbMeta | barrier::kWaitPs, barrier_);
  ok = ok && pm4_set_register(w, CB_COLOR_CONTROL.kIndex, CB_COLOR_CONTROL.MODE.put(CBMode::CB_RESOLVE) | CB_COLOR_CONTROL.ROP3.put(0xCC));
  ok = ok && colour_target(w, 0, src, false) && colour_target(w, 1, src, true);
  for (uint32_t n = 2; ok && n < b.colour_bound; ++n) ok = pm4_set_register(w, CB_COLOR0_INFO.kIndex + n * kGdColorTargetStride, 0);
  b.colour_bound = 2;
  ok = ok && pm4_set_registers(w, PA_SC_WINDOW_SCISSOR_TL.kIndex, window) && pm4_set_registers(w, PA_SC_SCREEN_SCISSOR_TL.kIndex, screen);
  ok = ok && pm4_set_registers(w, DB_Z_INFO.kIndex, no_depth) && sample_locations(w, src->samples());
  if (!ok) [[unlikely]] {
    b.overflow = !w.ok();
    return b.overflow ? false : fail(GdFailure::StateRefused);
  }
  const AmdPolarisGdImage* resolve_targets[graphics::kMaxColorTargets] = {src};
  for (uint32_t n = 0; n < graphics::kMaxColorTargets; ++n) b.targets[n] = resolve_targets[n];
  b.target = src;
  b.target_count = 1;   // (the pipeline writes target 0; the CB writes target 1 itself)
  b.depth = nullptr;
  b.samples = src->samples();
  Bindings first = blit(resolve_pipeline);
  if (!draw(b, first, DrawArgs{false, 3, 0, 0}, ConstByteView())) return false;
  // CB_TARGET_MASK: the pipeline's draw wrote target 0's mask; target 1 (the resolve surface) is written by the CB in resolve mode.
  ok = pm4_set_register(w, CB_COLOR_CONTROL.kIndex, CB_COLOR_CONTROL.MODE.put(CBMode::CB_NORMAL) | CB_COLOR_CONTROL.ROP3.put(0xCC));
  ok = ok && pm4_barrier(w, Pm4Ring::Graphics,
                         barrier::kFlushCbData | barrier::kFlushCbMeta | barrier::kWaitPs | barrier::kWaitEndOfPipe | barrier::kInvL1 |
                             barrier::kInvKcache,
                         barrier_);
  // 2. The copy: CB_COLOR0 the destination, sampling the resolve surface.
  ok = ok && colour_target(w, 0, dst, false) && pm4_set_register(w, CB_COLOR0_INFO.kIndex + kGdColorTargetStride, 0);
  b.colour_bound = 1;
  if (!ok) [[unlikely]] {
    b.overflow = true;
    return false;
  }
  b.targets[0] = dst;
  b.target = dst;
  b.samples = 1;
  Bindings second = blit(copy_pipeline);
  second.texture[0] = src;
  second.sampler[0].filter = graphics::Filter::Nearest;
  second.sampler[0].address_u = graphics::AddressMode::ClampToEdge;
  second.sampler[0].address_v = graphics::AddressMode::ClampToEdge;
  if (!draw(b, second, DrawArgs{false, 3, 0, 0}, ConstByteView())) return false;
  if (!pm4_barrier(w, Pm4Ring::Graphics, barrier::kFlushCbData | barrier::kWaitPs | barrier::kWaitEndOfPipe | barrier::kWbL2, barrier_)) [[unlikely]] {
    b.overflow = true;
    return false;
  }
  b.target = nullptr;
  b.target_count = 0;
  b.targets[0] = nullptr;
  // What the user's next draw finds changed: the pipeline registers, the multisample state, the depth control, viewport and scissor.
  s.emitted = nullptr;
  s.msaa_emitted = false;
  s.depth_control = 0xFFFFFFFFu;
  s.region_dirty = true;
  ++b.info.resolves;
  return true;
}

// ICommandBuffer::copy_image between two images copies_from() accepts (11.5): CP DMA through L2, one packet run for the whole
// surface when the rows are whole and of the same pitch, else one per row. The pass before has flushed the CB and written L2 back
// (its end barrier), so the source is in memory; the last packet waits for the copy (CP_SYNC), then the vector L1 and the constant
// cache are invalidated for later draws that sample the destination and L2 is written back for the CPU.
bool AmdPolarisGraphicsDevice::copy(Builder& b, const graphics::RecordedCommand& c) {
  AmdPolarisCommandWriter& w = *b.writer;
  const AmdPolarisGdImage* dst = owned(images_, c.image);
  const AmdPolarisGdImage* src = owned(images_, c.image2);
  const uint32_t level = c.unit & 0xFFFF, source_level = c.unit >> 16;
  const uint64_t layer = c.offset & 0xFFFFFFFFu, source_layer = c.offset >> 32;
  if (dst == nullptr || src == nullptr || !dst->copies_from(*src) || level != 0 || source_level != 0 || layer != 0 || source_layer != 0)
      [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  const graphics::Rect2D& r = c.scissor;
  const uint64_t x = c.count, y = c.first;
  const graphics::Extent2D se = src->desc().extent, de = dst->desc().extent;
  if (r.x < 0 || r.y < 0 || uint64_t(r.x) + r.width > se.width || uint64_t(r.y) + r.height > se.height || x + r.width > de.width ||
      y + r.height > de.height) [[unlikely]] {
    return fail(GdFailure::BadDraw);
  }
  if (r.width == 0 || r.height == 0) return true;
  const uint64_t src_pitch = uint64_t{src->pitch()} * 4, dst_pitch = uint64_t{dst->pitch()} * 4;
  const uint64_t src_start = src->address() + uint64_t(r.y) * src_pitch + uint64_t(r.x) * 4;
  const uint64_t dst_start = dst->address() + y * dst_pitch + x * 4;
  const bool whole_rows = r.x == 0 && x == 0 && src_pitch == dst_pitch && uint64_t{r.width} * 4 == src_pitch;
  RenderStatus status = RenderStatus::Ok;
  if (whole_rows) {
    status = pm4_dma_copy(w, *chip_.info, dst_start, src_start, uint64_t{r.height} * src_pitch);
  } else {
    for (uint32_t row = 0; row < r.height && status == RenderStatus::Ok; ++row) {
      status = pm4_dma_copy(w, *chip_.info, dst_start + row * dst_pitch, src_start + row * src_pitch, uint64_t{r.width} * 4);
    }
  }
  if (status != RenderStatus::Ok) [[unlikely]] {
    b.overflow = status == RenderStatus::TooLong;
    return b.overflow ? false : fail(GdFailure::StateRefused);
  }
  if (!pm4_barrier(w, Pm4Ring::Graphics, barrier::kInvL1 | barrier::kInvKcache | barrier::kWbL2, barrier_)) [[unlikely]] {
    b.overflow = true;
    return false;
  }
  ++b.info.copies;
  return true;
}

// One job: the copy (the source is in memory: every pass that drew into it ended with its DB flushed and L2 written back, and submit() waited
// for it), then the vector L1 and constant caches invalidated for later draws and L2 written back for the CPU (as copy() does).
bool AmdPolarisGraphicsDevice::copy_surface(uint64_t destination, uint64_t source, uint64_t bytes) {
  if (!ready_ || bytes == 0) [[unlikely]] return false;
  // Seven dwords a packet of at most kDmaMaxBytes (with an unaligned head and tail), the barrier and the padding.
  const uint64_t packets = bytes / kDmaMaxBytes + 3;
  const uint64_t dwords = packets * 8 + 64;
  if (ib_.view().size() < dwords && !ib_.resize(dwords)) [[unlikely]] return false;
  AmdPolarisCommandWriter writer(ib_.view().first(dwords));
  if (pm4_dma_copy(writer, *chip_.info, destination, source, bytes) != RenderStatus::Ok ||
      !pm4_barrier(writer, Pm4Ring::Graphics, barrier::kInvL1 | barrier::kInvKcache | barrier::kWbL2, barrier_) ||
      !pm4_pad(writer, 0, kPm4IbAlignDwords)) [[unlikely]] {
    return false;
  }
  const ArrayView<const uint32_t> words = writer.written();
  GdMemory job{};
  if (!queue_.allocate(words.size() * 4, &job)) [[unlikely]] return false;
  for (uint64_t i = 0; i < words.size(); ++i) store32(job.cpu, i * 4, words[i]);
  queue_.clean(job.cpu);
  GdJobInfo info{};
  info.ib_dwords = static_cast<uint32_t>(words.size());
  info.copies = 1;
  info.ib_address = job.gpu;
  const bool ran = queue_.run(job.gpu, info.ib_dwords);
  last_job_ = info;
  queue_.release(job);
  if (!ran) [[unlikely]] return false;
  ++jobs_;
  return true;
}

bool AmdPolarisGraphicsDevice::build(const AmdPolarisGdCommands& commands, Builder& b, bool* overflow) {
  AmdPolarisCommandWriter& w = *b.writer;
  using T = graphics::RecordedCommand::Type;
  // The preamble (11.2), the state that no pipeline changes, and the caches invalidated so that the GPU sees what the CPU wrote.
  PreambleArgs preamble;
  preamble.chip = chip_.info;
  preamble.gfx = &chip_.gfx;
  preamble.raster = chip_.raster;
  preamble.border_color_address = scratch_.gpu;
  bool ok = pm4_graphics_preamble(w, preamble) == RenderStatus::Ok;
  const uint32_t guard_band[] = {kOne, kOne, kOne, kOne};   // PA_CL_GB_VERT_CLIP_ADJ .. PA_CL_GB_HORZ_DISC_ADJ
  ok = ok && pm4_set_registers(w, PA_CL_GB_VERT_CLIP_ADJ.kIndex, guard_band);
  ok = ok && pm4_set_register(w, PA_CL_CLIP_CNTL.kIndex, PA_CL_CLIP_CNTL.DX_CLIP_SPACE_DEF.put(1) | PA_CL_CLIP_CNTL.DX_LINEAR_ATTR_CLIP_ENA.put(1));
  ok = ok && pm4_set_register(w, PA_CL_VTE_CNTL.kIndex,
                              PA_CL_VTE_CNTL.VPORT_X_SCALE_ENA.put(1) | PA_CL_VTE_CNTL.VPORT_X_OFFSET_ENA.put(1) |
                                  PA_CL_VTE_CNTL.VPORT_Y_SCALE_ENA.put(1) | PA_CL_VTE_CNTL.VPORT_Y_OFFSET_ENA.put(1) |
                                  PA_CL_VTE_CNTL.VPORT_Z_SCALE_ENA.put(1) | PA_CL_VTE_CNTL.VPORT_Z_OFFSET_ENA.put(1) |
                                  PA_CL_VTE_CNTL.VTX_W0_FMT.put(1));
  ok = ok && pm4_set_register(w, PA_SU_VTX_CNTL.kIndex,
                              PA_SU_VTX_CNTL.PIX_CENTER.put(1) | PA_SU_VTX_CNTL.ROUND_MODE.put(PA_SU_VTX_CNTL__ROUND_MODE::X_ROUND_TO_EVEN) |
                                  PA_SU_VTX_CNTL.QUANT_MODE.put(QUANT_MODE::X_16_8_FIXED_POINT_1_256TH));
  const uint32_t aa_mask[] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  ok = ok && pm4_set_registers(w, PA_SC_AA_MASK_X0Y0_X1Y0.kIndex, aa_mask);
  ok = ok && pm4_set_register(w, PA_SC_AA_CONFIG.kIndex, 0);
  // Lines and points (kFeatureLines): PA_SU_POINT_SIZE and PA_SU_POINT_MINMAX are half sizes and PA_SU_LINE_CNTL a half width, in
  // 12.4 fixed point (status file, open gaps): 8 is half a pixel, so points are one pixel square (the pixel whose centre the square
  // holds: the one the vertex is in) and lines one pixel wide. PA_SC_LINE_CNTL: Direct3D's diamond-exit rule (DX10_DIAMOND_TEST_ENA,
  // the golden value) without the last pixel.
  const uint32_t point_line[] = {PA_SU_POINT_SIZE.HEIGHT.put(kGdHalfPixel12p4) | PA_SU_POINT_SIZE.WIDTH.put(kGdHalfPixel12p4),
                                 PA_SU_POINT_MINMAX.MIN_SIZE.put(kGdHalfPixel12p4) | PA_SU_POINT_MINMAX.MAX_SIZE.put(kGdHalfPixel12p4),
                                 PA_SU_LINE_CNTL.WIDTH.put(kGdHalfPixel12p4)};
  static_assert(PA_SU_LINE_CNTL.kIndex == PA_SU_POINT_SIZE.kIndex + 2 && PA_SU_POINT_MINMAX.kIndex == PA_SU_POINT_SIZE.kIndex + 1, "PA_SU_POINT_SIZE .. LINE_CNTL");
  ok = ok && pm4_set_registers(w, PA_SU_POINT_SIZE.kIndex, point_line);
  ok = ok && pm4_set_register(w, PA_SC_LINE_CNTL.kIndex, PA_SC_LINE_CNTL.DX10_DIAMOND_TEST_ENA.put(1));
  ok = ok && pm4_set_register(w, PA_SC_CLIPRECT_RULE.kIndex, 0xFFFF);
  ok = ok && pm4_set_register(w, PA_SC_WINDOW_OFFSET.kIndex, 0);
  ok = ok && pm4_set_register(w, CB_COLOR_CONTROL.kIndex, CB_COLOR_CONTROL.MODE.put(CBMode::CB_NORMAL) | CB_COLOR_CONTROL.ROP3.put(0xCC));
  const uint32_t no_depth[] = {0, 0};   // DB_Z_INFO, DB_STENCIL_INFO: FORMAT invalid, no depth or stencil target
  ok = ok && pm4_set_registers(w, DB_Z_INFO.kIndex, no_depth);
  ok = ok && pm4_set_register(w, DB_DEPTH_CONTROL.kIndex, 0) && pm4_set_register(w, DB_RENDER_CONTROL.kIndex, 0);
  ok = ok && pm4_set_register(w, VGT_SHADER_STAGES_EN.kIndex, 0) && pm4_set_register(w, VGT_GS_MODE.kIndex, 0);
  ok = ok && pm4_set_register(w, IA_MULTI_VGT_PARAM.kIndex, IA_MULTI_VGT_PARAM.PRIMGROUP_SIZE.put(127));
  ok = ok && pm4_barrier(w, Pm4Ring::Graphics, barrier::kInvIcache | barrier::kInvKcache | barrier::kInvL1 | barrier::kInvL2, barrier_);
  if (!ok) [[unlikely]] {
    *overflow = true;
    return false;
  }
  Bindings s;
  const ConstByteView constants = commands.constants();
  for (const graphics::RecordedCommand c : commands.commands()) {
    switch (c.type) {
      case T::BeginRenderPass: {
        if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        if (!begin_pass(b, c.pass)) {
          *overflow = b.overflow;
          return false;
        }
        s.in_pass = true;
        s.emitted = nullptr;   // the pass wrote CB_TARGET_MASK: the pipeline's state goes out again with the next draw
        s.vx = 0;
        s.vy = 0;
        sf::Env env;
        s.vw = static_cast<uint32_t>(sf::from_int(sf::Format::F32, b.target->desc().extent.width, env));
        s.vh = static_cast<uint32_t>(sf::from_int(sf::Format::F32, b.target->desc().extent.height, env));
        s.vmin = 0;
        s.vmax = kOne;
        s.scissor = graphics::Rect2D{0, 0, b.target->desc().extent.width, b.target->desc().extent.height};
        s.region_dirty = true;
        break;
      }
      case T::EndRenderPass:
        if (!s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
        // The colour data to memory (Descriptors 7): flush the CB, wait for the pipe, write L2 back.
        if (!pm4_barrier(w, Pm4Ring::Graphics,
                         barrier::kFlushCbData | (b.samples > 1 ? barrier::kFlushCbMeta : 0u) | (b.depth ? barrier::kFlushDbData : 0u) |
                             barrier::kWaitPs | barrier::kWaitEndOfPipe | barrier::kWbL2,
                         barrier_)) [[unlikely]] {
          *overflow = true;
          return false;
        }
        s.in_pass = false;
        b.target = nullptr;
        b.target_count = 0;
        b.depth = nullptr;
        b.samples = 1;
        break;
      case T::BindPipeline: {
        const AmdPolarisGdPipeline* p = owned(pipelines_, c.pipeline);
        if (c.pipeline != nullptr && p == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
        s.pipeline = p;
        break;
      }
      case T::BindVertexBuffer: {
        if (c.unit >= graphics::kMaxVertexBuffers) [[unlikely]] return fail(GdFailure::BadDraw);
        const AmdPolarisGdBuffer* buffer = owned(buffers_, c.buffer);
        if (c.buffer != nullptr && buffer == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
        s.vertex[c.unit] = buffer;
        s.vertex_offset[c.unit] = c.offset;
        break;
      }
      case T::BindIndexBuffer: {
        const AmdPolarisGdBuffer* buffer = owned(buffers_, c.buffer);
        if (c.buffer != nullptr && buffer == nullptr) [[unlikely]] return fail(GdFailure::BadDraw);
        s.index = buffer;
        s.index_type = c.index_type;
        s.index_offset = c.offset;
        break;
      }
      case T::PushConstants:
        s.constants_offset = c.constants_offset;
        s.constants_size = c.constants_size;
        break;
      case T::BindTexture: {
        if (c.unit >= kGdTextureUnits) [[unlikely]] return fail(GdFailure::TextureRefused);
        const AmdPolarisGdImage* image = owned(images_, c.image);
        if (c.image != nullptr && image == nullptr) [[unlikely]] return fail(GdFailure::TextureRefused);
        s.texture[c.unit] = image;
        s.sampler[c.unit] = c.sampler;
        break;
      }
      case T::SetViewport:
        s.vx = bits(c.viewport.x);
        s.vy = bits(c.viewport.y);
        s.vw = bits(c.viewport.width);
        s.vh = bits(c.viewport.height);
        s.vmin = bits(c.viewport.min_depth);
        s.vmax = bits(c.viewport.max_depth);
        s.region_dirty = true;
        break;
      case T::SetScissor:
        s.scissor = c.scissor;
        s.region_dirty = true;
        break;
      case T::SetTopology:
        s.topology = c.topology;
        break;
      case T::Draw:
      case T::DrawIndexed:
        if (!draw(b, s, DrawArgs{c.type == T::DrawIndexed, c.count, c.first, c.vertex_offset}, constants)) {
          *overflow = b.overflow;
          return false;
        }
        break;
      case T::Resolve:
        if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // outside a render pass only
        if (!resolve(b, s, c)) {
          *overflow = b.overflow;
          return false;
        }
        break;
      case T::CopyImage:
        if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);   // outside a render pass only
        if (!copy(b, c)) {
          *overflow = b.overflow;
          return false;
        }
        break;
      default:
        // Queries, compute, sample copies, stream output, storage and the other feature commands: features the device does not offer.
        return fail(GdFailure::Unsupported);
    }
  }
  if (s.in_pass) [[unlikely]] return fail(GdFailure::BadPass);
  if (!pm4_pad(w, 0, kPm4IbAlignDwords)) [[unlikely]] {
    *overflow = true;
    return false;
  }
  return true;
}

bool AmdPolarisGraphicsDevice::submit(graphics::ICommandBuffer* commands) {
  failure_ = GdFailure::None;
  failure_line_ = 0;
  const AmdPolarisGdCommands* recorder = owned(recorders_, commands);
  if (!ready_ || recorder == nullptr) [[unlikely]] return fail(GdFailure::NotRecorded);
  for (;;) {
    Builder b;
    if (!queue_.allocate(arena_bytes_, &b.arena)) [[unlikely]] return fail(GdFailure::OutOfMemory);
    b.data_limit = arena_bytes_ / 2;
    const uint64_t ib_dwords = (arena_bytes_ - b.data_limit) / 4;
    if (ib_.view().size() < ib_dwords && !ib_.resize(ib_dwords)) [[unlikely]] {
      queue_.release(b.arena);
      return fail(GdFailure::OutOfMemory);
    }
    AmdPolarisCommandWriter writer(ib_.view().first(ib_dwords));
    b.writer = &writer;
    bool overflow = false;
    const bool built = build(*recorder, b, &overflow);
    if (!built) {
      queue_.release(b.arena);
      if (!overflow || failure_ != GdFailure::None) return fail(GdFailure::StateRefused);
      if (arena_bytes_ >= kGdArenaMaxBytes) [[unlikely]] return fail(GdFailure::OutOfMemory);
      arena_bytes_ *= 2;
      continue;
    }
    // The IB after the data, then the arena to the GPU.
    const ArrayView<const uint32_t> words = writer.written();
    ByteView ib_bytes = b.arena.cpu.subview(b.data_limit, words.size() * 4);
    for (uint64_t i = 0; i < words.size(); ++i) store32(ib_bytes, i * 4, words[i]);
    queue_.clean(b.arena.cpu);
    b.info.ib_dwords = static_cast<uint32_t>(words.size());
    b.info.arena_bytes = arena_bytes_;
    b.info.ib_address = b.arena.gpu + b.data_limit;
    const bool ran = queue_.run(b.info.ib_address, b.info.ib_dwords);
    last_job_ = b.info;
    queue_.release(b.arena);
    if (!ran) [[unlikely]] return fail(GdFailure::JobFailed);
    ++jobs_;
    return true;
  }
}

}  // namespace hardware::amd_polaris

#endif  // AMD_POLARIS_GRAPHICS_DEVICE
