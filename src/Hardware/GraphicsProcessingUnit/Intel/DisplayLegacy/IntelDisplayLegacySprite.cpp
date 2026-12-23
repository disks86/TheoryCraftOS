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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySprite.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kKiB = 1024;

// Per format: bytes per pixel, whether it is packed YUV, whether the two RGB channels are swapped against the block's base layout (the
// DVS/SPR "RGB order" bit), the DVS/SPR format field, the SP format field, and the packed YUV byte order field (shared by the three
// blocks: YUYV 0, UYVY 1, YVYU 2, VYUY 3). 0xFF: the block has no code for the format.
struct FormatRow {
  uint8_t cpp;
  bool yuv;
  bool bgr_order;
  uint8_t dvs;
  uint8_t sp;
  uint8_t yuv_order;
};
constexpr uint8_t kNone = 0xFF;
constexpr FormatRow kFormats[] = {
    {4, false, false, 2, 0x6, 0},          // Xrgb8888: DVS/SPR RGBX888, SP BGRX8888
    {4, false, true, 2, 0xE, 0},           // Xbgr8888: plus the order bit, SP RGBX8888
    {4, false, false, kNone, 0x7, 0},      // Argb8888: SP BGRA8888
    {4, false, false, kNone, 0xF, 0},      // Abgr8888: SP RGBA8888
    {4, false, false, 1, 0xA, 0},          // Xrgb2101010: DVS/SPR RGBX101010, SP BGRX1010102
    {4, false, true, 1, 0x8, 0},           // Xbgr2101010: plus the order bit, SP RGBX1010102
    {4, false, false, kNone, 0xB, 0},      // Argb2101010: SP BGRA1010102
    {4, false, false, kNone, 0x9, 0},      // Abgr2101010: SP RGBA1010102
    {8, false, false, 3, kNone, 0},        // Xrgb16161616F: DVS/SPR RGBX161616
    {8, false, true, 3, kNone, 0},         // Xbgr16161616F
    {2, false, false, kNone, 0x5, 0},      // Rgb565: SP BGR565
    {1, false, false, kNone, 0x2, 0},      // C8: SP 8BPP
    {2, true, false, 0, 0x0, 0},           // Yuyv
    {2, true, false, 0, 0x0, 2},           // Yvyu
    {2, true, false, 0, 0x0, 1},           // Uyvy
    {2, true, false, 0, 0x0, 3},           // Vyuy
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == static_cast<size_t>(SpriteFormat::Vyuy) + 1);

const FormatRow& row_of(SpriteFormat format) {
  const size_t index = static_cast<size_t>(format);
  if (index >= sizeof(kFormats) / sizeof(kFormats[0])) [[unlikely]] return kFormats[0];
  return kFormats[index];
}

// Bit sets of SpriteFormat per platform group.
constexpr uint32_t bit(SpriteFormat f) { return 1u << static_cast<uint32_t>(f); }
constexpr uint32_t kYuvFormats = bit(SpriteFormat::Yuyv) | bit(SpriteFormat::Yvyu) | bit(SpriteFormat::Uyvy) | bit(SpriteFormat::Vyuy);
constexpr uint32_t kG4xFormats = bit(SpriteFormat::Xrgb8888) | kYuvFormats;   // G4x and Ironlake
constexpr uint32_t kSnbFormats = kG4xFormats | bit(SpriteFormat::Xbgr8888) | bit(SpriteFormat::Xrgb2101010) | bit(SpriteFormat::Xbgr2101010) |
                                 bit(SpriteFormat::Xrgb16161616F) | bit(SpriteFormat::Xbgr16161616F);
constexpr uint32_t kVlvFormats = bit(SpriteFormat::C8) | bit(SpriteFormat::Rgb565) | bit(SpriteFormat::Xrgb8888) | bit(SpriteFormat::Xbgr8888) |
                                 bit(SpriteFormat::Argb8888) | bit(SpriteFormat::Abgr8888) | bit(SpriteFormat::Xbgr2101010) |
                                 bit(SpriteFormat::Abgr2101010) | kYuvFormats;
constexpr uint32_t kChvPipeBFormats = kVlvFormats | bit(SpriteFormat::Xrgb2101010) | bit(SpriteFormat::Argb2101010);

bool hsw_or_bdw(Platform p) { return is_ddi(p); }
bool cherryview_pipe_b(Platform p, uint8_t pipe) { return p == Platform::Cherryview && pipe == kPipeB; }

// The register instance of a sprite: the pipe for DVS and SPR, 2 * pipe + sprite for SP.
uint8_t instance_of(SpriteFamily family, uint8_t pipe, uint8_t sprite) {
  return family == SpriteFamily::Valleyview ? static_cast<uint8_t>(2 * pipe + sprite) : pipe;
}

// The largest downscale factor (source / destination) of a scaling sprite, 0 where sprites cannot scale. Upscaling has no limit.
uint32_t max_downscale(Platform p) {
  switch (sprite_family(p)) {
    case SpriteFamily::G4x:
    case SpriteFamily::Ironlake: return 16;
    case SpriteFamily::IvyBridge: return p == Platform::IvyBridge ? 2 : 0;   // Haswell/Broadwell sprites do not scale
    default: return 0;
  }
}

bool is_multiple(uint32_t value, uint32_t alignment) { return alignment <= 1 || value % alignment == 0; }

}  // namespace

SpriteFamily sprite_family(Platform p) {
  if (is_vlv_or_chv(p)) return SpriteFamily::Valleyview;
  if (is_g4x(p)) return SpriteFamily::G4x;
  if (p == Platform::Ironlake || p == Platform::SandyBridge) return SpriteFamily::Ironlake;
  if (p == Platform::IvyBridge || hsw_or_bdw(p)) return SpriteFamily::IvyBridge;
  return SpriteFamily::None;
}

uint8_t sprite_bytes_per_pixel(SpriteFormat format) { return row_of(format).cpp; }
bool sprite_format_is_yuv(SpriteFormat format) { return row_of(format).yuv; }

bool sprite_format_supported(Platform p, uint8_t pipe, SpriteFormat format) {
  uint32_t allowed = 0;
  switch (sprite_family(p)) {
    case SpriteFamily::None: return false;
    case SpriteFamily::G4x: allowed = kG4xFormats; break;
    case SpriteFamily::Ironlake: allowed = p == Platform::SandyBridge ? kSnbFormats : kG4xFormats; break;
    case SpriteFamily::IvyBridge: allowed = kSnbFormats; break;
    case SpriteFamily::Valleyview: allowed = cherryview_pipe_b(p, pipe) ? kChvPipeBFormats : kVlvFormats; break;
  }
  return (allowed & bit(format)) != 0;
}

uint32_t max_sprite_stride(Platform p, SpriteFormat format, Tiling tiling) {
  const uint32_t cpp = sprite_bytes_per_pixel(format);
  const uint32_t tiled_limit = 4096 * cpp < 16 * kKiB ? 4096 * cpp : 16 * kKiB;
  switch (sprite_family(p)) {
    case SpriteFamily::None: return 0;
    case SpriteFamily::Valleyview: return tiling == Tiling::X ? tiled_limit : 32 * kKiB;
    case SpriteFamily::IvyBridge:
      if (hsw_or_bdw(p)) return 8192 * cpp < 16 * kKiB ? 8192 * cpp : 16 * kKiB;
      return tiling == Tiling::X ? tiled_limit : 16 * kKiB;
    case SpriteFamily::G4x:
    case SpriteFamily::Ironlake: return tiling == Tiling::X ? tiled_limit : 16 * kKiB;
  }
  return 0;
}

uint32_t sprite_surface_alignment(Platform p, bool vtd) {
  const bool vtd_platform = p == Platform::SandyBridge || p == Platform::IvyBridge || hsw_or_bdw(p);
  return vtd && vtd_platform ? 128 * kKiB : 4 * kKiB;
}

const char* sprite_check_name(SpriteCheck check) {
  switch (check) {
    case SpriteCheck::Ok: return "ok";
    case SpriteCheck::NoSprites: return "no sprites";
    case SpriteCheck::NoSuchSprite: return "no such sprite";
    case SpriteCheck::FormatUnsupported: return "format unsupported";
    case SpriteCheck::EmptySprite: return "empty sprite";
    case SpriteCheck::OutsidePipe: return "outside pipe";
    case SpriteCheck::StrideTooLarge: return "stride too large";
    case SpriteCheck::StrideMisaligned: return "stride misaligned";
    case SpriteCheck::StrideTooSmall: return "stride too small";
    case SpriteCheck::SurfaceMisaligned: return "surface misaligned";
    case SpriteCheck::OffsetTooLarge: return "offset too large";
    case SpriteCheck::OddYuvPosition: return "odd yuv position";
    case SpriteCheck::ScalingUnsupported: return "scaling unsupported";
    case SpriteCheck::ScaleOutOfRange: return "scale out of range";
    case SpriteCheck::ScaledSourceSize: return "scaled source size";
    case SpriteCheck::ScaledFetchTooWide: return "scaled fetch too wide";
    case SpriteCheck::RotationUnsupported: return "rotation unsupported";
    case SpriteCheck::KeyUnsupported: return "key unsupported";
    case SpriteCheck::CscUnsupported: return "csc unsupported";
  }
  return "unknown";
}

SpriteCheck check_sprite(const Chip& chip, const Sprite& s) {
  const Platform p = chip.platform;
  const SpriteFamily family = sprite_family(p);
  if (family == SpriteFamily::None) [[unlikely]] return SpriteCheck::NoSprites;
  const Capabilities caps = capabilities(chip);
  if (s.pipe >= caps.pipes || s.sprite >= caps.sprites_per_pipe) [[unlikely]] return SpriteCheck::NoSuchSprite;
  if (!sprite_format_supported(p, s.pipe, s.format)) [[unlikely]] return SpriteCheck::FormatUnsupported;
  if ((s.src_w == 0) | (s.src_h == 0) | (s.dst_w == 0) | (s.dst_h == 0)) [[unlikely]] return SpriteCheck::EmptySprite;
  // The destination must lie inside the pipe (section 5.3 positions are unsigned; the caller clips against the pipe).
  if (s.dst_x < 0 || s.dst_y < 0 || static_cast<int64_t>(s.dst_x) + s.dst_w > s.pipe_w || static_cast<int64_t>(s.dst_y) + s.dst_h > s.pipe_h)
      [[unlikely]] {
    return SpriteCheck::OutsidePipe;
  }
  const FormatRow& row = row_of(s.format);
  const uint32_t cpp = row.cpp;
  if (s.stride > max_sprite_stride(p, s.format, s.tiling)) [[unlikely]] return SpriteCheck::StrideTooLarge;
  const uint32_t stride_unit = s.tiling == Tiling::X ? 512u : 64u;
  if (s.stride == 0 || s.stride % stride_unit != 0) [[unlikely]] return SpriteCheck::StrideMisaligned;
  if (static_cast<uint64_t>(s.src_x) + s.src_w > s.stride / cpp) [[unlikely]] return SpriteCheck::StrideTooSmall;
  if (!is_multiple(s.surface, sprite_surface_alignment(p, s.vtd))) [[unlikely]] return SpriteCheck::SurfaceMisaligned;
  if (row.yuv && (((s.src_x | s.src_w) & 1u) != 0)) [[unlikely]] return SpriteCheck::OddYuvPosition;
  if (s.reflect_x && (!cherryview_pipe_b(p, s.pipe) || s.rotate_180)) [[unlikely]] return SpriteCheck::RotationUnsupported;
  if (s.key == SpriteKeyMode::Destination && family == SpriteFamily::Valleyview) [[unlikely]] return SpriteCheck::KeyUnsupported;
  if (s.csc && (family == SpriteFamily::G4x || family == SpriteFamily::Valleyview)) [[unlikely]] return SpriteCheck::CscUnsupported;

  const bool scaled = (s.src_w != s.dst_w) | (s.src_h != s.dst_h);
  if (scaled) {
    const uint32_t factor = max_downscale(p);
    if (factor == 0 || cpp == 8) [[unlikely]] return SpriteCheck::ScalingUnsupported;   // fp16 sources never scale
    if (s.src_w > factor * s.dst_w || s.src_h > factor * s.dst_h) [[unlikely]] return SpriteCheck::ScaleOutOfRange;
    const uint32_t min_height = s.interlaced ? 6u : 3u;
    if (s.src_w < 3 || s.src_h < min_height || s.src_w > 2048 || s.src_h > 2048 || (s.interlaced && (s.src_h & 1u))) [[unlikely]] {
      return SpriteCheck::ScaledSourceSize;
    }
    const uint32_t fetch = ((static_cast<uint32_t>(s.src_x) * cpp) & 63u) + static_cast<uint32_t>(s.src_w) * cpp;
    if (fetch > 4096 || s.stride > 4096) [[unlikely]] return SpriteCheck::ScaledFetchTooWide;
  }

  // The offset registers: x and y of the last pixel read, 4095 each in the X-tiled tile offset, x 8191 and y 4095 in SPROFFSET (Haswell,
  // Broadwell); the byte address of the last pixel must stay inside 32 bits.
  const uint32_t last_x = static_cast<uint32_t>(s.src_x) + s.src_w - 1;
  const uint32_t last_y = static_cast<uint32_t>(s.src_y) + s.src_h - 1;
  if (hsw_or_bdw(p)) {
    if (last_x > 8191 || last_y > 4095) [[unlikely]] return SpriteCheck::OffsetTooLarge;
  } else if (s.tiling == Tiling::X) {
    if (last_x > 4095 || last_y > 4095) [[unlikely]] return SpriteCheck::OffsetTooLarge;
  }
  const uint64_t end = static_cast<uint64_t>(s.surface) + static_cast<uint64_t>(last_y) * s.stride + static_cast<uint64_t>(last_x) * cpp;
  if (end > 0xFFFFFFFFull) [[unlikely]] return SpriteCheck::OffsetTooLarge;
  return SpriteCheck::Ok;
}

Optional<SpriteRegisters> compute_sprite(const Chip& chip, const Sprite& s, SpriteCheck* why) {
  const SpriteCheck check = check_sprite(chip, s);
  if (why) *why = check;
  if (check != SpriteCheck::Ok) [[unlikely]] return {};
  const Platform p = chip.platform;
  const SpriteFamily family = sprite_family(p);
  const FormatRow& row = row_of(s.format);
  const uint32_t cpp = row.cpp;

  SpriteRegisters r;
  r.family = family;
  r.pipe = s.pipe;
  r.index = instance_of(family, s.pipe, s.sprite);
  r.stride = s.stride;
  r.position = (static_cast<uint32_t>(s.dst_y) << 16) | static_cast<uint32_t>(s.dst_x);
  r.size = (static_cast<uint32_t>(s.dst_h - 1u) << 16) | static_cast<uint32_t>(s.dst_w - 1u);

  // Offsets of the first pixel read; with 180-degree rotation (or Cherryview's mirror) the last one, except on Haswell/Broadwell, whose
  // hardware does that itself (the primary plane rule of section 5.2).
  uint32_t x = s.src_x, y = s.src_y;
  if (!hsw_or_bdw(p)) {
    if (s.rotate_180) {
      x += s.src_w - 1u;
      y += s.src_h - 1u;
    } else if (s.reflect_x) {
      x += s.src_w - 1u;
    }
  }
  r.hsw_offset = hsw_or_bdw(p);
  r.linoff = y * s.stride + x * cpp;
  r.tileoff = (y << 16) | x;
  r.surface = s.surface;

  const bool scaled = (s.src_w != s.dst_w) | (s.src_h != s.dst_h);
  r.has_scaler = family == SpriteFamily::G4x || family == SpriteFamily::Ironlake || p == Platform::IvyBridge;
  if (scaled) {
    r.scale = reg::kSpriteScaleEnable | reg::kSpriteSrcWidthMask.place(s.src_w - 1u) | reg::kSpriteSrcHeightMask.place(s.src_h - 1u);
  }

  r.key = s.key != SpriteKeyMode::None;
  if (r.key) {
    r.key_min = s.key_min;
    r.key_mask = s.key_mask;
    r.key_max = s.key_max;
  }

  const bool tiled = s.tiling == Tiling::X;
  const bool bt709 = row.yuv && s.matrix == YuvMatrix::Bt709;
  const bool full_range = row.yuv && s.range == YuvRange::Full;
  uint32_t control = 0;
  switch (family) {
    case SpriteFamily::G4x:
    case SpriteFamily::Ironlake:
      control = reg::kDvsEnable | reg::kDvsFormatMask.place(row.dvs);
      control |= row.bgr_order ? reg::kDvsRgbOrderXbgr : 0u;
      control |= row.yuv ? reg::kDvsYuvOrderMask.place(row.yuv_order) : 0u;
      control |= bt709 ? reg::kDvsYuvFormatBt709 : 0u;
      control |= full_range ? reg::kDvsYuvRangeCorrectionDisable : 0u;
      control |= tiled ? reg::kDvsTiled : 0u;
      control |= s.rotate_180 ? reg::kDvsRotate180 : 0u;
      control |= s.key == SpriteKeyMode::Destination ? reg::kDvsDestKey : (s.key == SpriteKeyMode::Source ? reg::kDvsSourceKey : 0u);
      control |= s.gamma ? reg::kDvsPipeGammaEnable : 0u;
      control |= s.csc ? reg::kDvsPipeCscEnable : 0u;
      control |= p == Platform::SandyBridge ? reg::kDvsTrickleFeedDisable : 0u;
      r.gamma = row.yuv ? (family == SpriteFamily::G4x ? SpriteGammaLoad::G4xLinear : SpriteGammaLoad::IronlakeLinear) : SpriteGammaLoad::None;
      break;
    case SpriteFamily::IvyBridge: {
      // Ivy Bridge and Haswell fp16 sprites read at a quarter amplitude: the sprite gamma multiplies by four. Everything else bypasses
      // the sprite gamma.
      const bool fp16_boost = cpp == 8 && (p == Platform::IvyBridge || p == Platform::Haswell);
      control = reg::kSpriteEnable | reg::kSpriteFormatMask.place(row.dvs);
      control |= row.bgr_order ? reg::kSpriteRgbOrderRgbx : 0u;
      control |= row.yuv ? reg::kSpriteYuvOrderMask.place(row.yuv_order) : 0u;
      control |= bt709 ? reg::kSpriteYuvToRgbCscFormatBt709 : 0u;
      control |= full_range ? reg::kSpriteYuvRangeCorrectionDisable : 0u;
      control |= fp16_boost ? 0u : reg::kSpritePlaneGammaDisable;
      control |= tiled ? reg::kSpriteTiled : 0u;
      control |= s.rotate_180 ? reg::kSpriteRotate180 : 0u;
      control |= s.key == SpriteKeyMode::Destination ? reg::kSpriteDestKey : (s.key == SpriteKeyMode::Source ? reg::kSpriteSourceKey : 0u);
      control |= s.gamma ? reg::kSpritePipeGammaEnable : 0u;
      control |= s.csc ? reg::kSpritePipeCscEnable : 0u;
      control |= p == Platform::IvyBridge ? reg::kSpriteTrickleFeedDisable : 0u;
      r.gamma = fp16_boost ? SpriteGammaLoad::IvbFp16Boost : SpriteGammaLoad::None;
      break;
    }
    case SpriteFamily::Valleyview:
      control = reg::kSpEnable | reg::kSpFormatMask.place(row.sp);
      control |= row.yuv ? reg::kSpYuvOrderMask.place(row.yuv_order) : 0u;
      control |= bt709 ? reg::kSpYuvFormatBt709 : 0u;
      control |= tiled ? reg::kSpTiled : 0u;
      control |= s.rotate_180 ? reg::kSpRotate180 : 0u;
      control |= s.reflect_x ? reg::kSpMirror : 0u;
      control |= s.key == SpriteKeyMode::Source ? reg::kSpSourceKey : 0u;
      control |= s.gamma ? reg::kSpPipeGammaEnable : 0u;
      r.gamma = row.yuv ? SpriteGammaLoad::VlvLinear : SpriteGammaLoad::None;
      r.const_alpha = true;
      r.chv_csc = row.yuv && cherryview_pipe_b(p, s.pipe);
      r.matrix = s.matrix;
      r.color_control = true;
      r.clrc = sprite_color_control(row.yuv && s.range == YuvRange::Limited);
      break;
    case SpriteFamily::None: break;
  }
  r.control = control;
  return r;
}

SpriteGammaRamp sprite_gamma_ramp(SpriteGammaLoad load) {
  SpriteGammaRamp ramp;
  switch (load) {
    case SpriteGammaLoad::None: break;
    case SpriteGammaLoad::G4xLinear:
    case SpriteGammaLoad::VlvLinear: {
      // The eight points are unevenly spaced (inputs 0, 1, 2, 4, 8, 16, 24, 32 of 32); the end points are implicit, so the registers hold
      // points 1 to 6, each an 8-bit level in all three colours.
      static constexpr uint8_t kInputs[6] = {1, 2, 4, 8, 16, 24};
      ramp.count = 6;
      for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t v = (static_cast<uint32_t>(kInputs[i]) << 8) / 32;
        ramp.entries[i] = (v << 16) | (v << 8) | v;
      }
      break;
    }
    case SpriteGammaLoad::IronlakeLinear:
      ramp.count = 16;
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t v = (i << 10) / 16;
        ramp.entries[i] = (v << 20) | (v << 10) | v;
      }
      ramp.max_16 = 1u << 10;   // point 16: (16 << 10) / 16
      break;
    case SpriteGammaLoad::IvbFp16Boost:
      ramp.count = 16;
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t boosted = (4u * i << 10) / 16;
        const uint32_t v = boosted < 1023u ? boosted : 1023u;
        ramp.entries[i] = (v << 20) | (v << 10) | v;
      }
      ramp.max_16 = 1u << 10;   // min(4 * 16 * 1024 / 16, 1024)
      ramp.max_17 = 3u << 10;
      break;
  }
  return ramp;
}

namespace {

void write_gamma(const DisplayIo& io, const SpriteRegisters& r) {
  const SpriteGammaRamp ramp = sprite_gamma_ramp(r.gamma);
  switch (r.gamma) {
    case SpriteGammaLoad::None: break;
    case SpriteGammaLoad::G4xLinear:
      for (uint32_t i = 0; i < ramp.count; ++i) io.write(reg::kDvsgamcG4x, ramp.entries[i], r.index, i);
      break;
    case SpriteGammaLoad::VlvLinear:
      for (uint32_t i = 0; i < ramp.count; ++i) io.write(reg::kSpgamc, ramp.entries[i], r.index, i);
      break;
    case SpriteGammaLoad::IronlakeLinear:
      for (uint32_t i = 0; i < ramp.count; ++i) io.write(reg::kDvsgamcIlk, ramp.entries[i], r.index, i);
      for (uint32_t c = 0; c < 3; ++c) io.write(reg::kDvsgamcmaxIlk, ramp.max_16, r.index, c);
      break;
    case SpriteGammaLoad::IvbFp16Boost:
      for (uint32_t i = 0; i < ramp.count; ++i) io.write(reg::kSprgamc, ramp.entries[i], r.index, i);
      for (uint32_t c = 0; c < 3; ++c) io.write(reg::kSprgamc16, ramp.max_16, r.index, c);
      for (uint32_t c = 0; c < 3; ++c) io.write(reg::kSprgamc17, ramp.max_17, r.index, c);
      break;
  }
}

}  // namespace

void write_sprite(const DisplayIo& io, const SpriteRegisters& r) {
  const uint8_t i = r.index;
  switch (r.family) {
    case SpriteFamily::None: return;
    case SpriteFamily::G4x:
    case SpriteFamily::Ironlake:
      io.write(reg::kDvsstride, r.stride, i);
      io.write(reg::kDvspos, r.position, i);
      io.write(reg::kDvssize, r.size, i);
      io.write(reg::kDvslinoff, r.linoff, i);
      io.write(reg::kDvstileoff, r.tileoff, i);
      io.write(reg::kDvsscale, r.scale, i);
      if (r.key) {
        io.write(reg::kDvskeyval, r.key_min, i);
        io.write(reg::kDvskeymsk, r.key_mask, i);
        io.write(reg::kDvskeymax, r.key_max, i);
      }
      io.write(reg::kDvscntr, r.control, i);
      io.write(reg::kDvssurf, r.surface, i);
      break;
    case SpriteFamily::IvyBridge:
      io.write(reg::kSprstride, r.stride, i);
      io.write(reg::kSprpos, r.position, i);
      io.write(reg::kSprsize, r.size, i);
      if (r.hsw_offset) {
        io.write(reg::kSproffset, r.tileoff, i);
      } else {
        io.write(reg::kSprlinoff, r.linoff, i);
        io.write(reg::kSprtileoff, r.tileoff, i);
      }
      if (r.has_scaler) io.write(reg::kSprscale, r.scale, i);
      if (r.key) {
        io.write(reg::kSprkeyval, r.key_min, i);
        io.write(reg::kSprkeymsk, r.key_mask, i);
        io.write(reg::kSprkeymax, r.key_max, i);
      }
      io.write(reg::kSprctl, r.control, i);
      io.write(reg::kSprsurf, r.surface, i);
      break;
    case SpriteFamily::Valleyview:
      io.write(reg::kSpstride, r.stride, i);
      io.write(reg::kSppos, r.position, i);
      io.write(reg::kSpsize, r.size, i);
      io.write(reg::kSplinoff, r.linoff, i);
      io.write(reg::kSptileoff, r.tileoff, i);
      io.write(reg::kSpconstalpha, 0, i);
      if (r.key) {
        io.write(reg::kSpkeyminval, r.key_min, i);
        io.write(reg::kSpkeymsk, r.key_mask, i);
        io.write(reg::kSpkeymaxval, r.key_max, i);
      }
      if (r.chv_csc) (void)program_chv_sprite_csc(io, static_cast<uint8_t>(i & 1u), r.matrix);   // pipe B: index 2 or 3
      io.write(reg::kSpcntr, r.control, i);
      io.write(reg::kSpsurf, r.surface, i);
      if (r.color_control) {
        io.write(reg::kSpclrc0, r.clrc.clrc0, i);
        io.write(reg::kSpclrc1, r.clrc.clrc1, i);
      }
      break;
  }
  write_gamma(io, r);
}

DisplayStatus program_sprite(const DisplayIo& io, const Sprite& sprite, SpriteCheck* why) {
  SpriteCheck check = SpriteCheck::Ok;
  const Optional<SpriteRegisters> registers = compute_sprite(io.chip(), sprite, &check);
  if (why) *why = check;
  if (check == SpriteCheck::NoSprites) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!registers) [[unlikely]] return DisplayStatus::InvalidArgument;
  write_sprite(io, *registers);
  return DisplayStatus::Ok;
}

DisplayStatus disable_sprite(const DisplayIo& io, uint8_t pipe, uint8_t sprite) {
  const Platform p = io.platform();
  const SpriteFamily family = sprite_family(p);
  if (family == SpriteFamily::None) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Capabilities caps = capabilities(io.chip());
  if (pipe >= caps.pipes || sprite >= caps.sprites_per_pipe) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t i = instance_of(family, pipe, sprite);
  switch (family) {
    case SpriteFamily::G4x:
    case SpriteFamily::Ironlake:
      io.write(reg::kDvscntr, 0, i);
      io.write(reg::kDvsscale, 0, i);
      io.write(reg::kDvssurf, 0, i);
      break;
    case SpriteFamily::IvyBridge:
      io.write(reg::kSprctl, 0, i);
      if (p == Platform::IvyBridge) io.write(reg::kSprscale, 0, i);
      io.write(reg::kSprsurf, 0, i);
      break;
    case SpriteFamily::Valleyview:
      io.write(reg::kSpcntr, 0, i);
      io.write(reg::kSpsurf, 0, i);
      break;
    case SpriteFamily::None: break;
  }
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
