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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"

namespace hardware::nv_evo {
namespace {

namespace e5 = evo::c507d;
namespace e8 = evo::c827d;
namespace e9 = evo::c907d;
namespace e91 = evo::c917d;
namespace n3 = nvd::cc37d;
namespace n5 = nvd::cc57d;
namespace na = nvd::cca7d;

// The classes that share a layout agree in every method used here (12.2.2 and the companions); these checks keep it so.
static_assert(evo::c887d::HeadSetViewportSizeOutMin::offset(1) == e8::HeadSetViewportSizeOutMin::offset(1));
static_assert(evo::c887d::HeadSetContextDmasIso::offset(1, 0) == e8::HeadSetContextDmasIso::offset(1, 0));
static_assert(evo::c987d::HeadSetDitherControl::offset(3) == e91::HeadSetDitherControl::offset(3));
static_assert(evo::c987d::HeadSetViewportSizeOutMax::offset(3) == e91::HeadSetViewportSizeOutMax::offset(3));
static_assert(evo::c987d::HeadSetParams::offset(2) == e9::HeadSetParams::offset(2) && e91::HeadSetParams::offset(2) == e9::HeadSetParams::offset(2));
static_assert(nvd::cc77d::HeadSetHeadUsageBounds::offset(7) == n5::HeadSetHeadUsageBounds::offset(7));
static_assert(nvd::cc77d::HeadSetControlOutputResource::kExtPacketWin.mask() == n5::HeadSetControlOutputResource::kExtPacketWin.mask());
static_assert(n3::HeadSetRasterSize::offset(1) == n5::HeadSetRasterSize::offset(1) && na::HeadSetRasterSize::offset(1) == 0x2864u);

constexpr bool fits(driver::RegisterField f, uint32_t v) { return f.place(v) >> f.shift == v; }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return y << 16 | x; }

// The offsets of the methods used by `view` and `mode` for one head (0 = the class has no such method).
struct HeadOffsets {
  uint32_t pixel_clock = 0, clock_config = 0, clock_max = 0, clock_hi = 0, clock_hi_max = 0;
  uint32_t control = 0, overscan = 0, raster_size = 0, sync_end = 0, blank_end = 0, blank_start = 0, vert_blank2 = 0, blank_dmi = 0;
  uint32_t default_base_color = 0;
  uint32_t scaler = 0, size_in = 0, size_out = 0, size_out_min = 0, size_out_max = 0;
  uint32_t dither = 0, procamp = 0;
  uint32_t raster_bits = 15;   // RASTER_SIZE width / height field width
};

HeadOffsets offsets(NvEvoHeadLayout layout, uint32_t h) {
  HeadOffsets o;
  switch (layout) {
    case NvEvoHeadLayout::L507d:
    case NvEvoHeadLayout::L827d:
      static_assert(e5::HeadSetRasterVertBlankDmi::offset(1) == e8::HeadSetRasterVertBlankDmi::offset(1) &&
                    e5::HeadSetDitherControl::offset(1) == e8::HeadSetDitherControl::offset(1));
      o.pixel_clock = e5::HeadSetPixelClock::offset(h);
      o.control = e5::HeadSetControl::offset(h);
      o.overscan = e5::HeadSetOverscanColor::offset(h);
      o.raster_size = e5::HeadSetRasterSize::offset(h);
      o.sync_end = e5::HeadSetRasterSyncEnd::offset(h);
      o.blank_end = e5::HeadSetRasterBlankEnd::offset(h);
      o.blank_start = e5::HeadSetRasterBlankStart::offset(h);
      o.vert_blank2 = e5::HeadSetRasterVertBlank2::offset(h);
      o.blank_dmi = e5::HeadSetRasterVertBlankDmi::offset(h);
      o.default_base_color = e5::HeadSetDefaultBaseColor::offset(h);
      o.scaler = e5::HeadSetControlOutputScaler::offset(h);
      o.size_in = e5::HeadSetViewportSizeIn::offset(h);
      o.size_out = e5::HeadSetViewportSizeOut::offset(h);
      o.size_out_min = e5::HeadSetViewportSizeOutMin::offset(h);
      o.dither = e5::HeadSetDitherControl::offset(h);
      o.procamp = e5::HeadSetProcamp::offset(h);
      break;
    case NvEvoHeadLayout::L907d:
    case NvEvoHeadLayout::L917d:
      o.pixel_clock = e9::HeadSetPixelClockFrequency::offset(h);
      o.clock_config = layout == NvEvoHeadLayout::L907d ? e9::HeadSetPixelClockConfiguration::offset(h) : 0u;
      o.clock_max = e9::HeadSetPixelClockFrequencyMax::offset(h);
      o.overscan = e9::HeadSetOverscanColor::offset(h);
      o.raster_size = e9::HeadSetRasterSize::offset(h);
      o.sync_end = e9::HeadSetRasterSyncEnd::offset(h);
      o.blank_end = e9::HeadSetRasterBlankEnd::offset(h);
      o.blank_start = e9::HeadSetRasterBlankStart::offset(h);
      o.vert_blank2 = e9::HeadSetRasterVertBlank2::offset(h);
      o.default_base_color = e9::HeadSetDefaultBaseColor::offset(h);
      o.scaler = e9::HeadSetControlOutputScaler::offset(h);
      o.size_in = e9::HeadSetViewportSizeIn::offset(h);
      o.size_out = e9::HeadSetViewportSizeOut::offset(h);
      o.size_out_min = e9::HeadSetViewportSizeOutMin::offset(h);
      o.size_out_max = e9::HeadSetViewportSizeOutMax::offset(h);
      // 917d moved the dither control (0x490 -> 0x4a0); everything else here is where 907d has it.
      o.dither = layout == NvEvoHeadLayout::L907d ? e9::HeadSetDitherControl::offset(h) : e91::HeadSetDitherControl::offset(h);
      o.procamp = e9::HeadSetProcamp::offset(h);
      break;
    case NvEvoHeadLayout::Lc37d:
    case NvEvoHeadLayout::Lc57d:
      static_assert(n3::HeadSetDitherControl::offset(2) == n5::HeadSetDitherControl::offset(2) &&
                    n3::HeadSetPixelClockFrequencyMax::offset(2) == n5::HeadSetPixelClockFrequencyMax::offset(2));
      o.pixel_clock = n3::HeadSetPixelClockFrequency::offset(h);
      o.clock_max = n3::HeadSetPixelClockFrequencyMax::offset(h);
      o.control = n3::HeadSetControl::offset(h);
      o.raster_size = n3::HeadSetRasterSize::offset(h);
      o.sync_end = n3::HeadSetRasterSyncEnd::offset(h);
      o.blank_end = n3::HeadSetRasterBlankEnd::offset(h);
      o.blank_start = n3::HeadSetRasterBlankStart::offset(h);
      o.vert_blank2 = n3::HeadSetRasterBlankStart::offset(h) + 4u;   // the unnamed word at 0x2074 (10.1)
      o.size_in = n3::HeadSetViewportSizeIn::offset(h);
      o.size_out = n3::HeadSetViewportSizeOut::offset(h);
      o.dither = n3::HeadSetDitherControl::offset(h);
      o.procamp = n3::HeadSetProcamp::offset(h);
      break;
    case NvEvoHeadLayout::Lca7d:
      o.pixel_clock = na::HeadSetPixelClockFrequency::offset(h);
      o.clock_max = na::HeadSetPixelClockFrequencyMax::offset(h);
      o.clock_hi = na::HeadSetPixelClockFrequencyHi::offset(h);
      o.clock_hi_max = na::HeadSetPixelClockFrequencyHiMax::offset(h);
      o.control = na::HeadSetControl::offset(h);
      o.raster_size = na::HeadSetRasterSize::offset(h);
      o.sync_end = na::HeadSetRasterSyncEnd::offset(h);
      o.blank_end = na::HeadSetRasterBlankEnd::offset(h);
      o.blank_start = na::HeadSetRasterBlankStart::offset(h);
      o.vert_blank2 = na::HeadSetRasterBlankStart::offset(h) + 4u;
      o.size_in = na::HeadSetViewportSizeIn::offset(h);
      o.size_out = na::HeadSetViewportSizeOut::offset(h);
      o.dither = na::HeadSetDitherControl::offset(h);
      o.procamp = na::HeadSetProcamp::offset(h);
      o.raster_bits = 16;
      break;
    default: break;
  }
  return o;
}

NvEvoStatus head_ok(const NvEvoChip& chip, uint32_t head) {
  if (chip.head_layout == NvEvoHeadLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= nv_evo_head_method_count(chip.head_layout)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

bool is_nvd(NvEvoHeadLayout l) { return l >= NvEvoHeadLayout::Lc37d; }
bool is_evo1(NvEvoHeadLayout l) { return l == NvEvoHeadLayout::L507d || l == NvEvoHeadLayout::L827d; }

// Surface formats of the EVO core head (the FORMAT values the class names: 9.1).
bool core_format_ok(NvEvoHeadLayout l, uint8_t f) {
  switch (f) {
    case 0x1e: case 0xca: case 0xcf: case 0xd1: case 0xd5: case 0xe8: case 0xe9: return true;
    case 0x22: case 0x23: case 0xc6: return l >= NvEvoHeadLayout::L907d;   // X2BL10GL10RL10_XRBIAS, R16G16B16A16(_NVBIAS)
    case 0xdf: return l == NvEvoHeadLayout::L917d;                          // A2R10G10B10
    default: return false;
  }
}

}  // namespace

uint32_t nv_evo_head_method_count(NvEvoHeadLayout layout) {
  switch (layout) {
    case NvEvoHeadLayout::L507d:
    case NvEvoHeadLayout::L827d: return 2;
    case NvEvoHeadLayout::L907d:
    case NvEvoHeadLayout::L917d: return 4;
    case NvEvoHeadLayout::Lc37d:
    case NvEvoHeadLayout::Lc57d:
    case NvEvoHeadLayout::Lca7d: return 8;
    default: return 0;
  }
}

NvEvoStatus nv_evo_head_view(const NvEvoChip& chip, uint32_t head, const NvEvoViewport& v, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const auto size = e5::HeadSetViewportSizeIn::kWidth;   // 15 bits each way in every class
  static_assert(e5::HeadSetViewportSizeIn::kHeight.bits == 15 && na::HeadSetViewportSizeOut::kWidth.bits == 15);
  if (v.in_width == 0 || v.in_height == 0 || v.out_width == 0 || v.out_height == 0 || !fits(size, v.in_width) || !fits(size, v.in_height) ||
      !fits(size, v.out_width) || !fits(size, v.out_height)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  const HeadOffsets o = offsets(chip.head_layout, head);
  const uint32_t in = xy(v.in_width, v.in_height), outsz = xy(v.out_width, v.out_height);
  NvEvoStatus s = NvEvoStatus::Ok;
  if (o.scaler != 0) s = out.add(o.scaler, 0);   // 1 tap each way, response bias 0
  if (s == NvEvoStatus::Ok) s = out.add(o.size_in, in);
  if (s == NvEvoStatus::Ok) s = out.add(o.size_out, outsz);
  if (s == NvEvoStatus::Ok && o.size_out_min != 0) s = out.add(o.size_out_min, outsz);
  if (s == NvEvoStatus::Ok && o.size_out_max != 0) s = out.add(o.size_out_max, outsz);
  return s;
}

NvEvoStatus nv_evo_head_mode(const NvEvoChip& chip, uint32_t head, const NvEvoRaster& r, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  const HeadOffsets o = offsets(l, head);
  NvEvoPixelClock clock;
  if (const NvEvoStatus s = nv_evo_pixel_clock(l, r.clock_khz, clock); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (clock.hertz && r.clock_hz != 0) clock.value = r.clock_hz;
  const driver::RegisterField wide{0, static_cast<uint8_t>(o.raster_bits)};
  const driver::RegisterField narrow = e5::HeadSetRasterSyncEnd::kX;   // 15 bits
  if (!fits(wide, r.h_active) || !fits(wide, r.v_active) || !fits(narrow, r.h_synce) || !fits(narrow, r.v_synce) ||
      !fits(narrow, r.h_blanke) || !fits(narrow, r.v_blanke) || !fits(narrow, r.h_blanks) || !fits(narrow, r.v_blanks) ||
      !fits(narrow, r.v_blank2s) || !fits(narrow, r.v_blank2e)) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  // 907d to 987d and NVDisplay take Hz in 31 bits; ca7d carries the bits above in the HI words.
  if (clock.hertz && o.clock_hi == 0 && clock.value > e9::HeadSetPixelClockFrequency::kHertz.mask()) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  NvEvoStatus s = NvEvoStatus::Ok;
  const auto add = [&](uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok && offset != 0) s = out.add(offset, data);
  };
  if (!clock.hertz) {
    add(o.pixel_clock, e5::HeadSetPixelClock::kFrequency.place(clock.value) | e5::HeadSetPixelClock::kMode.place(e5::HeadSetPixelClock::kModeClkCustom));
  } else {
    const uint32_t lo = clock.value & 0x7fffffffu;
    add(o.pixel_clock, lo);
    add(o.clock_config, e9::HeadSetPixelClockConfiguration::kMode.place(e9::HeadSetPixelClockConfiguration::kModeClkCustom));
    add(o.clock_max, lo);
    add(o.clock_hi, clock.value >> 31);
    add(o.clock_hi_max, clock.value >> 31);
  }
  if (is_evo1(l)) add(o.control, e5::HeadSetControl::kStructure.place(r.interlaced ? e5::HeadSetControl::kStructureInterlaced : 0u));
  if (is_nvd(l)) add(o.control, r.interlaced ? 1u : 0u);   // STRUCTURE, the EVO encoding (10.1)
  add(o.overscan, 0);
  add(o.raster_size, xy(r.h_active, r.v_active));
  add(o.sync_end, xy(r.h_synce, r.v_synce));
  add(o.blank_end, xy(r.h_blanke, r.v_blanke));
  add(o.blank_start, xy(r.h_blanks, r.v_blanks));
  // VERT_BLANK2: YSTART bits 14:0, YEND bits 30:16 (EVO); on NVDisplay the unnamed word, written for interlaced modes only.
  if (!is_nvd(l) || r.interlaced) add(o.vert_blank2, xy(r.v_blank2s, r.v_blank2e));
  // VERT_BLANK_DMI: 12 bits of microseconds; an underestimate is safe (12.2.1), so a longer blank is clamped.
  const uint32_t dmi_max = e5::HeadSetRasterVertBlankDmi::kDuration.mask();
  add(o.blank_dmi, r.blank_dmi_us < dmi_max ? r.blank_dmi_us : dmi_max);
  add(o.default_base_color, 0);
  return s;
}

NvEvoStatus nv_evo_head_core_surface(const NvEvoChip& chip, uint32_t head, const NvEvoCoreSurface& c, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  if (is_nvd(l)) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool c507 = l == NvEvoHeadLayout::L507d;
  const bool evo1 = is_evo1(l);
  const uint32_t ctxdma = evo1 ? (c507 ? e5::HeadSetContextDmaIso::offset(head) : e8::HeadSetContextDmasIso::offset(head, 0))
                               : e9::HeadSetContextDmasIso::offset(head);
  if (!c.enable) return out.add(ctxdma, 0);
  // The fields: SIZE 15 bits each; STORAGE PITCH 10 bits at 8 (EVO1) or 13 bits (907d+), MEMORY_LAYOUT bit 20 (EVO1) or 24 (907d+).
  const driver::RegisterField pitch_field = evo1 ? e5::HeadSetStorage::kPitch : e9::HeadSetStorage::kPitch;
  const driver::RegisterField layout_field = evo1 ? e5::HeadSetStorage::kMemoryLayout : e9::HeadSetStorage::kMemoryLayout;
  const uint32_t pitch_units = c.block_linear ? c.pitch / 64u : c.pitch >> 8;
  const uint32_t pitch_align = c.block_linear ? 63u : 255u;
  if ((c.offset & 0xffu) != 0 || (c.offset >> 8) > 0xffffffffu || (c.pitch & pitch_align) != 0 || c.pitch == 0 || c.width == 0 ||
      c.height == 0 || !fits(e5::HeadSetSize::kWidth, c.width) || !fits(e5::HeadSetSize::kHeight, c.height) ||
      !fits(pitch_field, pitch_units) || c.block_height > 5 || !core_format_ok(l, c.format) || (!c507 && c.kind != 0) ||
      !fits(e5::HeadSetParams::kKind, c.kind) || !fits(e5::HeadSetViewportPointIn::kX, c.x) || !fits(e5::HeadSetViewportPointIn::kY, c.y))
      [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  const uint32_t storage = e5::HeadSetStorage::kBlockHeight.place(c.block_linear ? c.block_height : 0u) | pitch_field.place(pitch_units) |
                           layout_field.place(c.block_linear ? e5::HeadSetStorage::kMemoryLayoutBlocklinear : e5::HeadSetStorage::kMemoryLayoutPitch);
  // PARAMS: FORMAT; 507d adds KIND and PART_STRIDE 256 (0); 827d on: SUPER_SAMPLE X1 and GAMMA linear (both 0).
  const uint32_t params = e5::HeadSetParams::kFormat.place(c.format) | (c507 ? e5::HeadSetParams::kKind.place(c.kind) : 0u);
  const uint32_t surface_offset = static_cast<uint32_t>(c.offset >> 8);
  NvEvoStatus s = NvEvoStatus::Ok;
  const auto add = [&](uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok) s = out.add(offset, data);
  };
  if (evo1) {
    add(e5::HeadSetOffset::offset(head, 0), surface_offset);
    add(e5::HeadSetSize::offset(head), xy(c.width, c.height));
    add(e5::HeadSetStorage::offset(head), storage);
    add(e5::HeadSetParams::offset(head), params);
    add(ctxdma, c.ctxdma);
    add(e5::HeadSetViewportPointIn::offset(head, 0), xy(c.x, c.y));
  } else {
    add(e9::HeadSetOffset::offset(head), surface_offset);
    add(e9::HeadSetSize::offset(head), xy(c.width, c.height));
    add(e9::HeadSetStorage::offset(head), storage);
    add(e9::HeadSetParams::offset(head), params);
    add(ctxdma, c.ctxdma);
    add(e9::HeadSetViewportPointIn::offset(head), xy(c.x, c.y));
  }
  return s;
}

NvEvoStatus nv_evo_head_dither(const NvEvoChip& chip, uint32_t head, const NvEvoDither& d, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint32_t word = 0;
  if (const NvEvoStatus s = nv_evo_dither_word(chip.head_layout, d, word); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return out.add(offsets(chip.head_layout, head).dither, word);
}

NvEvoStatus nv_evo_head_procamp(const NvEvoChip& chip, uint32_t head, const NvEvoSaturation& sat, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  if (sat.sat_cos > 0xfffu || sat.sat_sine > 0xfffu) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t word = 0;
  if (!is_nvd(l)) {
    // RGB, chroma LPF auto; 907d on: dynamic range VESA, range compression off (both 0).
    word = e5::HeadSetProcamp::kSatCos.place(sat.sat_cos) | e5::HeadSetProcamp::kSatSine.place(sat.sat_sine);
  } else if (l == NvEvoHeadLayout::Lc37d) {
    word = n3::HeadSetProcamp::kSatCos.place(sat.sat_cos) | n3::HeadSetProcamp::kSatSine.place(sat.sat_sine) |
           n3::HeadSetProcamp::kBlackLevel.place(n3::HeadSetProcamp::kBlackLevelGraphics);
  } else {
    if (sat.sat_cos != 0 || sat.sat_sine != 0) [[unlikely]] return NvEvoStatus::Unsupported;   // c57d on: no saturation fields
    word = 0;   // RGB, chroma LPF off, VESA
  }
  return out.add(offsets(l, head).procamp, word);
}

NvEvoStatus nv_evo_head_output_resource(const NvEvoChip& chip, uint32_t head, const NvEvoHeadOutput& o, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  if (is_evo1(l)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (o.depth > 9 || o.crc_mode > 2) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!is_nvd(l)) {
    using R = e9::HeadSetControlOutputResource;
    const uint32_t word = R::kCrcMode.place(o.crc_mode) | R::kHsyncPolarity.place(o.hsync_negative) | R::kVsyncPolarity.place(o.vsync_negative) |
                          R::kPixelDepth.place(o.depth);
    NvEvoStatus s = out.add(R::offset(head), word);
    // No locking, flip lock off, lock pins internal scan lock 0 / flip lock 0, stereo pin the head's own scan lock (12.2.2).
    if (s == NvEvoStatus::Ok) s = out.add(e9::HeadSetControl::offset(head), 0x31ec6000u | head << 25 | (o.interlaced ? 1u : 0u));
    return s;
  }
  using R3 = n3::HeadSetControlOutputResource;
  static_assert(R3::kPixelDepth.mask() == na::HeadSetControlOutputResource::kPixelDepth.mask() &&
                R3::kColorSpaceOverride.mask() == n5::HeadSetControlOutputResource::kColorSpaceOverride.mask());
  uint32_t word = R3::kCrcMode.place(o.crc_mode) | R3::kHsyncPolarity.place(o.hsync_negative) | R3::kVsyncPolarity.place(o.vsync_negative) |
                  R3::kPixelDepth.place(nv_evo_nvd_depth(o.depth));   // colour-space override off (0)
  if (l != NvEvoHeadLayout::Lc37d) word |= n5::HeadSetControlOutputResource::kExtPacketWin.place(n5::HeadSetControlOutputResource::kExtPacketWinNone);
  const uint32_t offset = l == NvEvoHeadLayout::Lca7d ? na::HeadSetControlOutputResource::offset(head) : R3::offset(head);
  return out.add(offset, word);
}

NvEvoStatus nv_evo_head_usage_bounds(const NvEvoChip& chip, uint32_t head, const NvEvoHeadUsage& u, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const NvEvoHeadLayout l = chip.head_layout;
  if (!is_nvd(l)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (u.cursor > n3::HeadSetHeadUsageBounds::kCursorUsageW256H256) [[unlikely]] return NvEvoStatus::BadArgument;
  if (l == NvEvoHeadLayout::Lc37d) {
    using U = n3::HeadSetHeadUsageBounds;
    const uint32_t word = U::kCursor.place(u.cursor) | U::kOutputLut.place(u.output_lut ? U::kOutputLutUsage1025 : U::kOutputLutUsageNone) |
                          U::kUpscalingAllowed.place(u.upscaling);
    return out.add(U::offset(head), word);
  }
  using U = n5::HeadSetHeadUsageBounds;
  static_assert(U::kOlutAllowed.mask() == na::HeadSetHeadUsageBounds::kOlutAllowed.mask() &&
                U::kOutputScalerTaps.mask() == na::HeadSetHeadUsageBounds::kOutputScalerTaps.mask());
  const uint32_t word = U::kCursor.place(u.cursor) | U::kOlutAllowed.place(u.output_lut) | U::kOutputScalerTaps.place(U::kOutputScalerTapsTaps2) |
                        U::kUpscalingAllowed.place(u.upscaling);
  return out.add(l == NvEvoHeadLayout::Lca7d ? na::HeadSetHeadUsageBounds::offset(head) : U::offset(head), word);
}

}  // namespace hardware::nv_evo
