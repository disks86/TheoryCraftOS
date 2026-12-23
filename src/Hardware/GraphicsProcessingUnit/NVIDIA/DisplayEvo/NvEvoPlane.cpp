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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"

namespace hardware::nv_evo {
namespace {

namespace b5 = evo::c507c;
namespace b9 = evo::c907c;
namespace o5 = evo::c507e;
namespace o9 = evo::c907e;
namespace w3 = nvd::cc37e;
namespace w5 = nvd::cc57e;
namespace wa = nvd::cca7e;

// The classes of a family agree in every method used here (companions); these checks keep it so.
static_assert(evo::c857c::SurfaceSetStorage::kPitch.bits == 12 && evo::c837c::SurfaceSetStorage::kPitch.bits == 10 && b9::SurfaceSetStorage::kPitch.bits == 13 &&
              evo::c927c::SurfaceSetStorage::kPitch.bits == 13 && evo::c927c::SurfaceSetOffset::offset(0, 0) == b9::SurfaceSetOffset::offset(0, 0) &&
              evo::c857c::SurfaceSetOffset::offset(0, 0) == b5::SurfaceSetOffset::offset(0, 0));
static_assert(evo::c827c::SetContextDmasIso::offset(0) == b5::SetContextDmaIso::offset() && b9::SetContextDmasIso::offset(0) == b5::SetContextDmaIso::offset());
static_assert(b9::SetBaseLutLo::kEnable.mask() == b5::SetBaseLutLo::kEnable.mask() && b9::SetBaseLutLo::kEnableUseCoreLut == b5::SetBaseLutLo::kEnableUseCoreLut);
static_assert(evo::c917e::SurfaceSetOffset::offset(0) == o9::SurfaceSetOffset::offset() && evo::c917e::SetContextDmasIso::offset(0) == o5::SetContextDmaIso::offset() &&
              evo::c857e::SurfaceSetStorage::kPitch.bits == 12 && evo::c837e::SetOverlayLutLo::offset() == o9::SetOverlayLutLo::offset());
static_assert(evo::c917b::SetPointsOut::offset(0) == evo::c507b::SetPointOut::offset());
static_assert(nvd::cc67e::SetSizeIn::offset() == w5::SetSizeIn::offset() && wa::SetCompositionFactorSelect::offset() == w3::SetCompositionFactorSelect::offset() &&
              wa::SetIlutControl::offset() == w5::SetIlutControl::offset() && nvd::cc67e::SetCsc11control::offset() == w5::SetCsc11control::offset() &&
              w5::SetPresentControl::offset() == w3::SetPresentControl::offset() && wa::SetPlanarStorage::offset(0) == w3::SetPlanarStorage::offset(0));
static_assert(nvd::cca7b::SetPointOut::offset(0) == nvd::cc37b::SetPointOut::offset(0) && nvd::cca7b::Update::offset() == nvd::cc37b::Update::offset());

constexpr bool fits(driver::RegisterField f, uint32_t v) { return f.place(v) >> f.shift == v; }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return y << 16 | x; }

bool contains(const uint8_t* list, uint32_t count, uint8_t value) {
  for (uint32_t i = 0; i < count; ++i)
    if (list[i] == value) return true;
  return false;
}

// FORMAT values each class names (9.1 and the companions).
constexpr uint8_t kBaseFormats[] = {0x1e, 0xca, 0xcf, 0xd1, 0xd5, 0xe8, 0xe9,   // 507c on
                                    0x22, 0x23, 0xc6,                           // 907c on
                                    0xdf,                                       // 917c on
                                    0x24};                                      // 927c
bool base_format_ok(uint16_t cls, uint8_t f) {
  const uint32_t n = cls >= 0x927c ? 12u : cls >= 0x917c ? 11u : cls >= 0x907c ? 10u : 7u;
  return contains(kBaseFormats, n, f);
}
constexpr uint8_t kOverlayFormats[] = {0x28, 0x29, 0xcf, 0xe9,   // 507e on
                                       0xd1,                     // 827e on
                                       0x22, 0xca, 0xc6, 0x23,   // 907e on
                                       0xdf};                    // 917e
bool overlay_format_ok(uint16_t cls, uint8_t f) {
  const uint32_t n = cls >= 0x917e ? 10u : cls >= 0x907e ? 9u : cls >= 0x827e ? 5u : 4u;
  return contains(kOverlayFormats, n, f);
}
// Single-plane window formats (the planar and semi-planar YUV codes need planes 1 and 2, which this encoder does not program).
constexpr uint8_t kWindowFormats[] = {0x1e, 0x2f, 0xe8, 0xe9, 0x2e, 0xcf, 0xe6, 0xd5, 0xf9, 0xdf, 0xd1, 0x22, 0x24, 0x23, 0xc6, 0xca, 0x28, 0x29};

bool sync_ok(const NvEvoFlipSync& s, uint32_t align) {
  return (!s.notifier || ((s.notifier_offset & (align - 1)) == 0 && s.notifier_offset < 0x1000)) &&
         (!s.semaphore || ((s.semaphore_offset & (align - 1)) == 0 && s.semaphore_offset < 0x1000));
}

// The EVO surface words (SURFACE_SET_OFFSET, SIZE, STORAGE, PARAMS without format-specific fields), checked against the class's fields.
struct EvoSurface {
  uint32_t offset8 = 0, size = 0, storage = 0;
};
NvEvoStatus evo_surface(const NvEvoPlaneSurface& s, bool evo2, uint32_t pitch_bits, EvoSurface& out) {
  const driver::RegisterField pitch_field{8, static_cast<uint8_t>(pitch_bits)};
  const driver::RegisterField size_field{0, static_cast<uint8_t>(evo2 ? 16 : 15)};
  const uint32_t units = s.block_linear ? s.pitch / 64u : s.pitch >> 8;
  const uint32_t align = s.block_linear ? 63u : 255u;
  if ((s.image.offset & 0xffu) != 0 || (s.image.offset >> 40) != 0 || s.pitch == 0 || (s.pitch & align) != 0 || s.width == 0 || s.height == 0 ||
      !fits(size_field, s.width) || !fits(size_field, s.height) || !fits(pitch_field, units) || s.block_height > 5) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  out.offset8 = static_cast<uint32_t>(s.image.offset >> 8);
  out.size = xy(s.width, s.height);
  const uint32_t layout_bit = evo2 ? 24u : 20u;   // MEMORY_LAYOUT: 1 pitch, 0 block-linear
  out.storage = (s.block_linear ? s.block_height : 0u) | pitch_field.place(units) | (s.block_linear ? 0u : 1u << layout_bit);
  return NvEvoStatus::Ok;
}

struct Adder {
  NvEvoMethodList& out;
  NvEvoStatus s = NvEvoStatus::Ok;
  void operator()(uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok) s = out.add(offset, data);
  }
};

// A GB202 SURFACE_ADDRESS pair: HI, then LO with ADDRESS_LO 31:4, TARGET 3:2, (KIND 1), ENABLE 0.
void address_pair(Adder& add, uint32_t hi_offset, uint32_t lo_offset, const NvEvoSurfaceRef& ref, bool enable, bool block_linear = false) {
  if (!enable) {
    add(lo_offset, 0);
    return;
  }
  add(hi_offset, static_cast<uint32_t>(ref.offset >> 32));
  add(lo_offset, (static_cast<uint32_t>(ref.offset) & 0xfffffff0u) | (uint32_t{ref.target} & 3u) << 2 | (block_linear ? 2u : 0u) | 1u);
}

NvEvoStatus pio_point(NvEvoEngine& engine, const NvEvoChannelId& channel, uint32_t point_method, uint32_t update_method, int32_t x, int32_t y) {
  if (x < -32768 || x > 32767 || y < -32768 || y > 32767) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t point[1] = {(static_cast<uint32_t>(y) & 0xffffu) << 16 | (static_cast<uint32_t>(x) & 0xffffu)};
  const uint32_t update[1] = {0};
  if (const NvEvoStatus s = engine.pio_write(channel, point_method, ArrayView<const uint32_t>(point)); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return engine.pio_write(channel, update_method, ArrayView<const uint32_t>(update));
}

bool evo_display(const NvEvoChip& chip) { return chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2; }

uint32_t depth_code(uint32_t bpp) {   // PIXEL_DEPTH of the usage bounds: BPP_8 0, BPP_16 1, BPP_32 3, BPP_64 5 (16 = invalid)
  switch (bpp) {
    case 8: return 0;
    case 16: return 1;
    case 32: return 3;
    case 64: return 5;
    default: return 16;
  }
}
uint32_t lut_usage(uint32_t entries) { return entries == 0 ? 0u : entries == 257 ? 1u : entries == 1025 ? 2u : 3u; }   // 3 = invalid

}  // namespace

NvEvoStatus nv_evo_base_flip(const NvEvoChip& chip, const NvEvoBaseFlip& f, NvEvoMethodList& out) {
  const uint16_t cls = chip.classes.base;
  if (!evo_display(chip) || cls == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool evo2 = chip.family == NvEvoFamily::Evo2;
  Adder add{out};
  using P = b5::SetPresentControl;
  add(P::offset(), P::kBeginMode.place(f.enable && !f.vsync ? P::kBeginModeImmediate : P::kBeginModeNonTearing) |
                       P::kMinPresentInterval.place(f.enable && f.vsync ? 1u : 0u));
  if (!f.enable) {
    add(b5::SetContextDmaIso::offset(), 0);
    add(b5::SetContextDmaNotifier::offset(), 0);
    add(b5::SetContextDmaSemaphore::offset(), 0);
    return add.s;
  }
  const uint32_t pitch_bits = evo2 ? 13u : cls == 0x857c ? 12u : 10u;
  EvoSurface s;
  if (const NvEvoStatus st = evo_surface(f.surface, evo2, pitch_bits, s); st != NvEvoStatus::Ok) [[unlikely]] return st;
  if (!base_format_ok(cls, f.surface.format) || (cls != 0x507c && f.surface.kind != 0) || !fits(b5::SurfaceSetParams::kKind, f.surface.kind) ||
      !sync_ok(f.sync, 4)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  // Semaphore and notifier (9.4): offsets in 4-byte units, handle 0 disables.
  if (f.sync.semaphore) {
    add(b5::SetSemaphoreControl::offset(), b5::SetSemaphoreControl::kOffset.place(f.sync.semaphore_offset >> 2));
    add(b5::SetSemaphoreAcquire::offset(), f.sync.acquire);
    add(b5::SetSemaphoreRelease::offset(), f.sync.release);
  }
  add(b5::SetContextDmaSemaphore::offset(), f.sync.semaphore ? f.sync.sync.ctxdma : 0u);
  if (f.sync.notifier) {
    add(b5::SetNotifierControl::offset(), b5::SetNotifierControl::kMode.place(b5::SetNotifierControl::kModeWrite) |
                                              b5::SetNotifierControl::kOffset.place(f.sync.notifier_offset >> 2));
  }
  add(b5::SetContextDmaNotifier::offset(), f.sync.notifier ? f.sync.sync.ctxdma : 0u);
  add(b5::SetContextDmaIso::offset(), f.surface.image.ctxdma);
  // FP16 needs USE_GAIN_OFS with offset 0x64 (9.1, 10.4); gain 0.
  const bool fp16 = f.surface.format == 0xca;
  const uint32_t conversion = b5::SetConversion::kOfs.place(fp16 ? 0x64u : 0u);
  add(b5::SetProcessing::offset(), b5::SetProcessing::kUseGainOfs.place(fp16 ? 1u : 0u));
  if (evo2) {
    add(b9::SetConversionRed::offset(), conversion);
    add(b9::SetConversionGrn::offset(), conversion);
    add(b9::SetConversionBlu::offset(), conversion);
  } else {
    add(b5::SetConversion::offset(), conversion);
  }
  // PARAMS: format, super-sample X1, gamma linear, layout FRM; 507c kind and partition stride 256 (0).
  const uint32_t params = b5::SurfaceSetParams::kFormat.place(f.surface.format) | (cls == 0x507c ? b5::SurfaceSetParams::kKind.place(f.surface.kind) : 0u);
  if (evo2) {
    add(b9::SurfaceSetOffset::offset(0, 0), s.offset8);
    add(b9::SurfaceSetSize::offset(0), s.size);
    add(b9::SurfaceSetStorage::offset(0), s.storage);
    add(b9::SurfaceSetParams::offset(0), params);
  } else {
    add(b5::SurfaceSetOffset::offset(0, 0), s.offset8);
    add(b5::SurfaceSetSize::offset(0), s.size);
    add(b5::SurfaceSetStorage::offset(0), s.storage);
    add(b5::SurfaceSetParams::offset(0), params);
  }
  add(b5::SetBaseLutLo::offset(), b5::SetBaseLutLo::kEnable.place(f.use_core_lut ? b5::SetBaseLutLo::kEnableUseCoreLut : 0u));
  return add.s;
}

NvEvoStatus nv_evo_overlay_flip(const NvEvoChip& chip, const NvEvoOverlayFlip& f, NvEvoMethodList& out) {
  const uint16_t cls = chip.classes.overlay;
  if (!evo_display(chip) || cls == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool evo2 = chip.family == NvEvoFamily::Evo2;
  Adder add{out};
  using P = o5::SetPresentControl;
  // The overlay has no immediate mode: BEGIN_MODE ASAP, and an async flip is interval 0.
  add(P::offset(), P::kBeginMode.place(P::kBeginModeAsap) | P::kMinPresentInterval.place(f.enable && f.vsync ? 1u : 0u));
  if (!f.enable) {
    add(o5::SetContextDmaIso::offset(), 0);
    add(o5::SetContextDmaNotifier::offset(), 0);
    add(o5::SetContextDmaSemaphore::offset(), 0);
    return add.s;
  }
  EvoSurface s;
  if (const NvEvoStatus st = evo_surface(f.surface, evo2, evo2 ? 13u : cls == 0x857e ? 12u : 10u, s); st != NvEvoStatus::Ok) [[unlikely]] return st;
  const uint32_t out_width = f.out_width ? f.out_width : f.surface.width;
  if (!overlay_format_ok(cls, f.surface.format) || (cls != 0x507e && f.surface.kind != 0) || !fits(o5::SurfaceSetParams::kKind, f.surface.kind) ||
      f.surface.color_space > o5::SurfaceSetParams::kColorSpaceYuv709 || f.composition > overlay_composition::kOpaqueSuspendBase ||
      !fits(o5::SetPointIn::kX, f.src_x) || !fits(o5::SetPointIn::kY, f.src_y) || !fits(o5::SetSizeIn::kWidth, f.surface.width) ||
      !fits(o5::SetSizeIn::kHeight, f.surface.height) || !fits(o5::SetSizeOut::kWidth, out_width) || !sync_ok(f.sync, 4)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  if (f.sync.semaphore) {
    add(o5::SetSemaphoreAcquire::offset(), f.sync.acquire);
    add(o5::SetSemaphoreRelease::offset(), f.sync.release);
    add(o5::SetSemaphoreControl::offset(), o5::SetSemaphoreControl::kOffset.place(f.sync.semaphore_offset >> 2));
  }
  add(o5::SetContextDmaSemaphore::offset(), f.sync.semaphore ? f.sync.sync.ctxdma : 0u);
  if (f.sync.notifier) add(o5::SetNotifierControl::offset(), o5::SetNotifierControl::kOffset.place(f.sync.notifier_offset >> 2));
  add(o5::SetContextDmaNotifier::offset(), f.sync.notifier ? f.sync.sync.ctxdma : 0u);
  add(o5::SetContextDmaIso::offset(), f.surface.image.ctxdma);
  if (cls >= 0x837e) add(o9::SetOverlayLutLo::offset(), 0);   // overlay LUT off
  add(o5::SetPointIn::offset(), xy(f.src_x, f.src_y));
  add(o5::SetSizeIn::offset(), xy(f.surface.width, f.surface.height));
  add(o5::SetSizeOut::offset(), out_width);
  add(o5::SetCompositionControl::offset(), f.composition);
  if (f.composition != overlay_composition::kOpaqueSuspendBase) {
    if (evo2) {
      add(o9::SetKeyColorLo::offset(), f.key_color);
      add(o9::SetKeyColorHi::offset(), 0);
      add(o9::SetKeyMaskLo::offset(), f.key_mask);
      add(o9::SetKeyMaskHi::offset(), 0);
    } else {
      add(o5::SetKeyColor::offset(), f.key_color);
      add(o5::SetKeyMask::offset(), f.key_mask);
    }
  }
  if (evo2) {
    const bool fp16 = f.surface.format == 0xca;
    const uint32_t conversion = o9::SetConversionRed::kOfs.place(fp16 ? 0x64u : 0u);
    add(o9::SetProcessing::offset(), fp16 ? 1u : 0u);
    add(o9::SetConversionRed::offset(), conversion);
    add(o9::SetConversionGrn::offset(), conversion);
    add(o9::SetConversionBlu::offset(), conversion);
  }
  const uint32_t params = o5::SurfaceSetParams::kFormat.place(f.surface.format) | o5::SurfaceSetParams::kColorSpace.place(f.surface.color_space) |
                          (cls == 0x507e ? o5::SurfaceSetParams::kKind.place(f.surface.kind) : 0u);
  add(evo2 ? o9::SurfaceSetOffset::offset() : o5::SurfaceSetOffset::offset(), s.offset8);
  add(evo2 ? o9::SurfaceSetSize::offset() : o5::SurfaceSetSize::offset(), s.size);
  add(evo2 ? o9::SurfaceSetStorage::offset() : o5::SurfaceSetStorage::offset(), s.storage);
  add(evo2 ? o9::SurfaceSetParams::offset() : o5::SurfaceSetParams::offset(), params);
  return add.s;
}

NvEvoStatus nv_evo_overlay_move(NvEvoEngine& engine, const NvEvoChip& chip, uint32_t head, int32_t x, int32_t y) {
  if (!evo_display(chip) || chip.classes.overlay_imm == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  NvEvoChannelId channel;
  if (const NvEvoStatus s = nv_evo_channel(chip, NvEvoChannelKind::OverlayImm, head, channel); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return pio_point(engine, channel, evo::c507b::SetPointOut::offset(), evo::c507b::Update::offset(), x, y);
}

NvEvoStatus nv_evo_plane_usage_bounds(const NvEvoChip& chip, uint32_t head, const NvEvoPlaneUsage& u, NvEvoMethodList& out) {
  const NvEvoHeadLayout l = chip.head_layout;
  if (!evo_display(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= nv_evo_head_method_count(l)) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool evo2 = chip.family == NvEvoFamily::Evo2;
  const bool l917 = l == NvEvoHeadLayout::L917d;
  const uint32_t base_depth = depth_code(u.base_bpp);
  const uint32_t overlay_depth = depth_code(u.overlay_bpp);
  const bool base_ok = u.base_bpp == 0 || base_depth < 16;
  const bool overlay_ok = u.overlay_bpp == 0 || ((u.overlay_bpp == 16 || u.overlay_bpp == 32 || (evo2 && u.overlay_bpp == 64)));
  const bool luts_ok = lut_usage(u.base_lut) < 3 && lut_usage(u.output_lut) < 3 && lut_usage(u.overlay_lut) < 3;
  if (!base_ok || !overlay_ok || !luts_ok) [[unlikely]] return NvEvoStatus::BadArgument;
  using B = evo::c917d::HeadSetBaseChannelUsageBounds;
  using O = evo::c917d::HeadSetOverlayUsageBounds;
  uint32_t base = u.base_bpp ? B::kUsable.place(1) | B::kPixelDepth.place(base_depth) : 0u;   // super-sample X1 (0)
  uint32_t overlay = u.overlay_bpp ? O::kUsable.place(1) | O::kPixelDepth.place(overlay_depth) : 0u;
  if (l917) {
    if (u.base_bpp) base |= B::kBaseLut.place(lut_usage(u.base_lut)) | B::kOutputLut.place(lut_usage(u.output_lut));
    if (u.overlay_bpp) overlay |= O::kOverlayLut.place(lut_usage(u.overlay_lut));
  }
  Adder add{out};
  if (evo2) {
    add(evo::c907d::HeadSetBaseChannelUsageBounds::offset(head), base);
    add(evo::c907d::HeadSetOverlayUsageBounds::offset(head), overlay);
  } else {
    add(evo::c507d::HeadSetBaseChannelUsageBounds::offset(head), base);
    add(evo::c507d::HeadSetOverlayUsageBounds::offset(head), overlay);
  }
  return add.s;
}

NvEvoStatus nv_evo_window_flip(const NvEvoChip& chip, const NvEvoWindowFlip& f, NvEvoMethodList& out) {
  const NvEvoHeadLayout l = chip.head_layout;
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool c37 = l == NvEvoHeadLayout::Lc37d;
  const bool gb202 = l == NvEvoHeadLayout::Lca7d;
  Adder add{out};
  using P = w3::SetPresentControl;
  add(P::offset(), P::kMinPresentInterval.place(f.enable && f.vsync ? 1u : 0u) |
                       P::kBeginMode.place(f.enable && !f.vsync ? P::kBeginModeImmediate : P::kBeginModeNonTearing));   // timestamp mode off
  if (!f.enable) {
    if (gb202) {
      add(wa::SetSurfaceAddressLoIso::offset(0), 0);
      add(wa::SetSurfaceAddressLoNotifier::offset(), 0);
      add(wa::SetSurfaceAddressLoSemaphore::offset(), 0);
    } else {
      add(w3::SetContextDmaIso::offset(0), 0);
      add(w3::SetContextDmaNotifier::offset(), 0);
      add(w3::SetContextDmaSemaphore::offset(), 0);
    }
    return add.s;
  }
  const NvEvoPlaneSurface& s = f.surface;
  const uint32_t src_w = f.src_width ? f.src_width : s.width, src_h = f.src_height ? f.src_height : s.height;
  const uint32_t out_w = f.out_width ? f.out_width : src_w, out_h = f.out_height ? f.out_height : src_h;
  const driver::RegisterField rect = c37 ? w3::SetSizeIn::kWidth : w5::SetSizeIn::kWidth;   // 15 bits on c37e, 16 later
  const uint32_t pitch_units = s.block_linear ? s.pitch / 64u : s.pitch >> 6;
  const bool image_ok = gb202 ? (s.image.offset & 0xffu) == 0 && s.image.target <= surface_target::kPciCoherent
                              : (s.image.offset & 0xffu) == 0 && (s.image.offset >> 40) == 0;
  if (!image_ok || s.width == 0 || s.height == 0 || s.pitch == 0 || (s.pitch & 63u) != 0 || !fits(w3::SetSize::kWidth, s.width) ||
      !fits(w3::SetSize::kHeight, s.height) || !fits(w3::SetPlanarStorage::kPitch, pitch_units) || s.block_height > 5 || s.kind != 0 ||
      !contains(kWindowFormats, sizeof(kWindowFormats), s.format) || s.color_space > 3 || (!c37 && s.color_space != 0) ||
      !fits(rect, src_w) || !fits(rect, src_h) || !fits(rect, out_w) || !fits(rect, out_h) || f.src_x > 0xffffu || f.src_y > 0xffffu ||
      uint64_t{f.src_x} + src_w > s.width || uint64_t{f.src_y} + src_h > s.height || f.blend > window_blend::kCoverage || (f.csc && !c37) ||
      !sync_ok(f.sync, 16)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  for (const uint32_t w : f.csc_words)
    if (w >> 19) [[unlikely]] return NvEvoStatus::BadArgument;
  if (f.input_lut) {
    const bool lut_ok = c37 ? f.input_lut_entries == 256 || f.input_lut_entries == 1024 : f.input_lut_entries == 0 || f.input_lut_entries == 256 || f.input_lut_entries == 1024;
    if (!lut_ok || (f.input_lut_table.offset & 0xffu) != 0 || (!gb202 && (f.input_lut_table.offset >> 40) != 0)) [[unlikely]] return NvEvoStatus::BadArgument;
  }
  // Size, storage, params.
  add(w3::SetSize::offset(), xy(s.width, s.height));
  // STORAGE: BLOCK_HEIGHT; c37e/c57e MEMORY_LAYOUT (1 pitch); from c67e the layout is the ISO address's KIND bit (GB202) or the ctxdma.
  uint32_t storage = s.block_linear ? s.block_height : 0u;
  if (l == NvEvoHeadLayout::Lc37d || chip.classes.overlay == 0xc57e) storage |= s.block_linear ? 0u : w3::SetStorage::kMemoryLayout.place(w3::SetStorage::kMemoryLayoutPitch);
  add(w3::SetStorage::offset(), storage);
  uint32_t params = w3::SetParams::kFormat.place(s.format);
  if (c37) {
    // Colour space, input range bypass, de-gamma none, CSC as asked, no clamp, no UV swap.
    params |= w3::SetParams::kColorSpace.place(s.color_space) | w3::SetParams::kCsc.place(f.csc ? 1u : 0u);
  }
  add(w3::SetParams::offset(), params);
  add(w3::SetPlanarStorage::offset(0), w3::SetPlanarStorage::kPitch.place(pitch_units));
  if (gb202) {
    address_pair(add, wa::SetSurfaceAddressHiIso::offset(0), wa::SetSurfaceAddressLoIso::offset(0), s.image, true, s.block_linear);
  } else {
    add(w3::SetContextDmaIso::offset(0), s.image.ctxdma);
    add(w3::SetOffset::offset(0), static_cast<uint32_t>(s.image.offset >> 8));
  }
  add(w3::SetPointIn::offset(0), xy(f.src_x, f.src_y));
  add(w3::SetSizeIn::offset(), xy(src_w, src_h));
  add(w3::SetSizeOut::offset(), xy(out_w, out_h));
  // Input LUT.
  if (c37) {
    using C = w3::SetControlInputLut;
    if (f.input_lut) {
      add(C::offset(), C::kSize.place(f.input_lut_entries == 1024 ? C::kSizeSize1025 : C::kSizeSize257) | C::kRange.place(C::kRangeUnity) |
                           C::kOutputMode.place(C::kOutputModeInterpolate));
      add(w3::SetOffsetInputLut::offset(), static_cast<uint32_t>(f.input_lut_table.offset >> 8));
    }
    add(w3::SetContextDmaInputLut::offset(), f.input_lut ? f.input_lut_table.ctxdma : 0u);
    if (f.csc) {
      for (uint32_t i = 0; i < 12; ++i) add(w3::SetCscRed2red::offset() + i * 4u, f.csc_words[i]);
    }
  } else {
    using C = w5::SetIlutControl;
    if (f.input_lut) {
      add(C::offset(), C::kInterpolate.place(C::kInterpolateEnable) | C::kMode.place(C::kModeDirect10) | C::kSize.place(1029));
      if (gb202) {
        address_pair(add, wa::SetSurfaceAddressHiIlut::offset(), wa::SetSurfaceAddressLoIlut::offset(), f.input_lut_table, true);
      } else {
        add(w5::SetContextDmaIlut::offset(), f.input_lut_table.ctxdma);
        add(w5::SetOffsetIlut::offset(), static_cast<uint32_t>(f.input_lut_table.offset >> 8));
      }
    } else if (gb202) {
      add(wa::SetSurfaceAddressLoIlut::offset(), 0);
    } else {
      add(w5::SetContextDmaIlut::offset(), 0);
    }
    // Every colour stage off: the window is RGB in, RGB out.
    add(w5::SetCsc00control::offset(), 0);
    add(w5::SetCsc0lutControl::offset(), 0);
    add(w5::SetCsc01control::offset(), 0);
    add(w5::SetCsc10control::offset(), 0);
    add(w5::SetCsc1lutControl::offset(), 0);
    add(w5::SetCsc11control::offset(), 0);
  }
  // Composition: colour key off, depth; K1 the plane alpha; the factors of the blend (both match and no-match); full key ranges.
  using F = w3::SetCompositionFactorSelect;
  uint32_t src_color = F::kSrcColorFactorMatchSelectK1, dst_color = F::kDstColorFactorMatchSelectZero;
  uint32_t src_alpha = F::kSrcAlphaFactorMatchSelectK1, dst_alpha = F::kDstAlphaFactorMatchSelectZero;
  if (f.blend == window_blend::kPremultiplied) {
    dst_color = F::kDstColorFactorMatchSelectNegK1TimesSrc;
    dst_alpha = F::kDstAlphaFactorMatchSelectNegK1TimesSrc;
  } else if (f.blend == window_blend::kCoverage) {
    src_color = F::kSrcColorFactorMatchSelectK1TimesSrc;
    dst_color = F::kDstColorFactorMatchSelectNegK1TimesSrc;
    dst_alpha = F::kDstAlphaFactorMatchSelectNegK1TimesSrc;
  }
  const uint32_t factors = F::kSrcColorFactorMatchSelect.place(src_color) | F::kSrcColorFactorNoMatchSelect.place(src_color) |
                           F::kDstColorFactorMatchSelect.place(dst_color) | F::kDstColorFactorNoMatchSelect.place(dst_color) |
                           F::kSrcAlphaFactorMatchSelect.place(src_alpha) | F::kSrcAlphaFactorNoMatchSelect.place(src_alpha) |
                           F::kDstAlphaFactorMatchSelect.place(dst_alpha) | F::kDstAlphaFactorNoMatchSelect.place(dst_alpha);
  add(w3::SetCompositionControl::offset(), w3::SetCompositionControl::kColorKeySelect.place(w3::SetCompositionControl::kColorKeySelectDisable) |
                                               w3::SetCompositionControl::kDepth.place(f.depth));
  add(w3::SetCompositionConstantAlpha::offset(), w3::SetCompositionConstantAlpha::kK1.place(f.alpha));
  add(w3::SetCompositionFactorSelect::offset(), factors);
  const uint32_t full = 0xffffu << 16;   // MIN 0, MAX 0xffff
  add(w3::SetKeyAlpha::offset(), full);
  add(w3::SetKeyRedCr::offset(), full);
  add(w3::SetKeyGreenY::offset(), full);
  add(w3::SetKeyBlueCb::offset(), full);
  // Notifier (16-byte units, 11:4) and semaphore (16-byte units, 7:0).
  if (gb202) {
    NvEvoSurfaceRef notifier = f.sync.sync, semaphore = f.sync.sync;
    notifier.offset += f.sync.notifier_offset;
    semaphore.offset += f.sync.semaphore_offset;
    if (f.sync.notifier) add(wa::SetNotifierControl::offset(), wa::SetNotifierControl::kMode.place(wa::SetNotifierControl::kModeWrite));
    address_pair(add, wa::SetSurfaceAddressHiNotifier::offset(), wa::SetSurfaceAddressLoNotifier::offset(), notifier, f.sync.notifier);
    if (f.sync.semaphore) {
      add(wa::SetSemaphoreAcquire::offset(), f.sync.acquire);
      add(wa::SetSemaphoreRelease::offset(), f.sync.release);
    }
    address_pair(add, wa::SetSurfaceAddressHiSemaphore::offset(), wa::SetSurfaceAddressLoSemaphore::offset(), semaphore, f.sync.semaphore);
  } else {
    if (f.sync.notifier) {
      add(w3::SetNotifierControl::offset(), w3::SetNotifierControl::kMode.place(w3::SetNotifierControl::kModeWrite) |
                                                w3::SetNotifierControl::kOffset.place(f.sync.notifier_offset >> 4));
    }
    add(w3::SetContextDmaNotifier::offset(), f.sync.notifier ? f.sync.sync.ctxdma : 0u);
    if (f.sync.semaphore) {
      add(w3::SetSemaphoreControl::offset(), w3::SetSemaphoreControl::kOffset.place(f.sync.semaphore_offset >> 4));
      add(w3::SetSemaphoreAcquire::offset(), f.sync.acquire);
      add(w3::SetSemaphoreRelease::offset(), f.sync.release);
    }
    add(w3::SetContextDmaSemaphore::offset(), f.sync.semaphore ? f.sync.sync.ctxdma : 0u);
  }
  return add.s;
}

NvEvoStatus nv_evo_window_imm_point(const NvEvoChip& chip, int32_t x, int32_t y, NvEvoMethodList& out) {
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  if (x < -32768 || x > 32767 || y < -32768 || y > 32767) [[unlikely]] return NvEvoStatus::BadArgument;
  return out.add(nvd::cc37b::SetPointOut::offset(0), (static_cast<uint32_t>(y) & 0xffffu) << 16 | (static_cast<uint32_t>(x) & 0xffffu));
}

NvEvoStatus nv_evo_core_update(const NvEvoChip& chip, const NvEvoCoreInterlock& i, bool notify, uint32_t notifier_offset, NvEvoMethodList& out) {
  const NvEvoHeadLayout l = chip.head_layout;
  if (l == NvEvoHeadLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t heads = nv_evo_head_method_count(l);
  const uint32_t head_mask = (uint32_t{1} << heads) - 1;
  Adder add{out};
  if (evo_display(chip)) {
    if (((i.cursor_heads | i.base_heads | i.overlay_heads | i.overlay_imm_heads) & ~head_mask) != 0 || i.windows != 0 || (notifier_offset & 3u) != 0 ||
        notifier_offset >= 0x1000) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
    const uint32_t stride = chip.family == NvEvoFamily::Evo1 ? 8u : 4u;
    uint32_t word = 0;
    for (uint32_t h = 0; h < heads; ++h) {
      const uint32_t bits = (i.cursor_heads >> h & 1u) | (i.base_heads >> h & 1u) << 1 | (i.overlay_heads >> h & 1u) << 2 | (i.overlay_imm_heads >> h & 1u) << 3;
      word |= bits << (h * stride);
    }
    using N = evo::c507d::SetNotifierControl;
    const uint32_t control = N::kMode.place(N::kModeWrite) | N::kOffset.place(notifier_offset >> 2);
    if (notify) add(N::offset(), control | N::kNotify.place(N::kNotifyEnable));
    add(evo::c507d::Update::offset(), word);
    if (notify) add(N::offset(), control);
    return add.s;
  }
  if ((i.cursor_heads & ~head_mask) != 0 || (i.base_heads | i.overlay_heads | i.overlay_imm_heads) != 0 || (notifier_offset & 0xfu) != 0 ||
      notifier_offset >= 0x1000) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  using N = nvd::cc37d::SetNotifierControl;
  const uint32_t control = N::kMode.place(N::kModeWrite) | (l == NvEvoHeadLayout::Lca7d ? 0u : N::kOffset.place(notifier_offset >> 4));
  add(nvd::cc37d::SetInterlockFlags::offset(), i.cursor_heads);
  add(nvd::cc37d::SetWindowInterlockFlags::offset(), i.windows);
  if (notify) add(N::offset(), control | N::kNotify.place(N::kNotifyEnable));
  add(nvd::cc37d::Update::offset(), 1);   // bit 0 (RELEASE_ELV on GB202), SPECIAL_HANDLING none, INHIBIT_INTERRUPTS 0
  if (notify) add(N::offset(), control);
  return add.s;
}

NvEvoStatus nv_evo_base_update(const NvEvoChip& chip, bool interlock_core, NvEvoMethodList& out) {
  if (!evo_display(chip) || chip.classes.base == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  return out.add(b5::Update::offset(), interlock_core ? 1u : 0u);
}

NvEvoStatus nv_evo_overlay_update(const NvEvoChip& chip, bool interlock_core, NvEvoMethodList& out) {
  if (!evo_display(chip) || chip.classes.overlay == 0) [[unlikely]] return NvEvoStatus::Unsupported;
  return out.add(o5::Update::offset(), interlock_core ? 1u : 0u);
}

NvEvoStatus nv_evo_window_update(const NvEvoChip& chip, bool interlock_core, uint32_t cursor_heads, uint32_t windows, bool with_imm, NvEvoMethodList& out) {
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  if ((cursor_heads >> 8) != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  Adder add{out};
  add(w3::SetInterlockFlags::offset(), (interlock_core ? 1u : 0u) | cursor_heads << 1);
  add(w3::SetWindowInterlockFlags::offset(), windows);
  add(w3::Update::offset(), 1u | w3::Update::kInterlockWithWinImm.place(with_imm ? 1u : 0u));
  return add.s;
}

NvEvoStatus nv_evo_window_imm_update(const NvEvoChip& chip, bool interlock_window, NvEvoMethodList& out) {
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  return out.add(nvd::cc37b::Update::offset(), 1u | nvd::cc37b::Update::kInterlockWithWindow.place(interlock_window ? 1u : 0u));
}

NvEvoStatus nv_evo_window_owner(const NvEvoChip& chip, uint32_t window, uint32_t owner_head, NvEvoMethodList& out) {
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  if (window > 31 || (owner_head != kNvEvoWindowNoOwner && owner_head >= nv_evo_head_method_count(chip.head_layout))) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  return out.add(nvd::cc37d::WindowSetControl::offset(window), nvd::cc37d::WindowSetControl::kOwner.place(owner_head));
}

}  // namespace hardware::nv_evo
