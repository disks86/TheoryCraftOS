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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOverlay.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOverlayTables.hpp"
#include "Math/FloatMath.hpp"

namespace hardware::intel_display_legacy {

namespace {

namespace ov = overlay;

// Ring commands of the render ring (docs/Hardware/Intel/Gen3.md, MI commands table).
constexpr uint32_t kMiNoop = 0x00000000;
constexpr uint32_t kMiWaitForEvent = 0x01800000;
constexpr uint32_t kMiWaitForOverlayFlip = 1u << 16;
constexpr uint32_t kMiOverlayFlip = 0x08800000;
constexpr uint32_t kFlipContinue = 0u << 21;
constexpr uint32_t kFlipOn = 1u << 21;
constexpr uint32_t kFlipOff = 2u << 21;
constexpr uint32_t kOfcUpdate = 1u;   // dword 1 bit 0: reload the filter coefficients

// GEN2_ISR (section 14.1) and its overlay flip-pending bit (section 5.3.1); the generated table has no Gen2 interrupt registers.
constexpr reg::Reg kGen2Isr{0x20AC, reg::Base::Absolute, 0, 0, 0, {}};
constexpr uint32_t kOverlayFlipPending = 1u << 9;
constexpr uint32_t kDovstaUnderrun = 1u << 17;

// I830_CLOCK_GATE: byte 0xC8 of the host bridge's configuration space, bit 2 I830_L2_CACHE_CLOCK_GATE_DISABLE (section 5.3.1).
constexpr PciAddress kHostBridge{0, 0, 0};
constexpr uint16_t kI830ClockGate = 0xC8;
constexpr uint32_t kI830L2CacheClockGateDisable = 1u << 2;

constexpr uint32_t kPhases = 17;

bool legacy_limits(Platform p) { return p == Platform::I830 || p == Platform::I845G; }
bool is_i965(Platform p) { return p == Platform::I965G || p == Platform::I965GM; }

uint32_t round_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// Non-negative x to the nearest integer, halves up (the image has no libm).
uint64_t round_non_negative(double x) { return static_cast<uint64_t>(x + 0.5); }

double power_of_two(int32_t exponent) {
  double value = 1.0;
  for (int32_t i = 0; i < exponent; ++i) value *= 2.0;
  for (int32_t i = 0; i > exponent; --i) value *= 0.5;
  return value;
}

}  // namespace

bool overlay_format_is_planar(OverlayFormat format) {
  return format == OverlayFormat::Yuv422Planar || format == OverlayFormat::Yuv420Planar || format == OverlayFormat::Yuv411Planar ||
         format == OverlayFormat::Yuv410Planar;
}

uint8_t overlay_uv_horizontal_subsampling(OverlayFormat format) {
  return (format == OverlayFormat::Yuv411Planar || format == OverlayFormat::Yuv410Planar) ? 4 : 2;
}

uint8_t overlay_uv_vertical_subsampling(OverlayFormat format) {
  return (format == OverlayFormat::Yuv420Planar || format == OverlayFormat::Yuv410Planar) ? 2 : 1;
}

OverlayScale overlay_scale(uint16_t src_w, uint16_t src_h, uint16_t dst_w, uint16_t dst_h, uint8_t uv_hsub, uint8_t uv_vsub) {
  OverlayScale s;
  const uint32_t hsub = uv_hsub ? uv_hsub : 1, vsub = uv_vsub ? uv_vsub : 1;
  // Step 1: ((src - 1) << 12) / dst, or 1.0 for a destination of one pixel.
  uint32_t x = dst_w > 1 ? (static_cast<uint32_t>(src_w > 0 ? src_w - 1 : 0) << 12) / dst_w : 1u << 12;
  uint32_t y = dst_h > 1 ? (static_cast<uint32_t>(src_h > 0 ? src_h - 1 : 0) << 12) / dst_h : 1u << 12;
  // Step 2: the UV steps, then the Y steps rebuilt from them so the two keep an exact ratio.
  s.x_uv = x / hsub;
  s.y_uv = y / vsub;
  s.x = s.x_uv * hsub;
  s.y = s.y_uv * vsub;
  // Step 3.
  s.yrgbscale = ((s.y & 0xFFFu) << 20) | ((s.x >> 12) << 16) | ((s.x & 0xFFFu) << 3);
  s.uvscale = ((s.y_uv & 0xFFFu) << 20) | ((s.x_uv >> 12) << 16) | ((s.x_uv & 0xFFFu) << 3);
  s.uvscalev = ((s.y >> 12) << 16) | (s.y_uv >> 12);
  return s;
}

uint32_t overlay_swidthsw(bool gen2, uint32_t address, uint32_t width_bytes) {
  const uint32_t alignment = gen2 ? 32u : 64u;
  const uint32_t sw = round_up((address & (alignment - 1)) + width_bytes, alignment);
  // The subtraction is 32 on every generation (the reference driver); sw is at least one alignment unit here.
  return sw == 0 ? 0 : (sw - 32) >> 3;
}

OverlayColorKey overlay_color_key(PixelFormat primary, uint32_t c) {
  OverlayColorKey key;
  switch (primary) {
    case PixelFormat::C8: {
      const uint32_t index = c & 0xFFu;
      key.value = (index << 16) | (index << 8) | index;
      key.mask = 0;
      break;
    }
    case PixelFormat::Rgb565:
      key.value = ((c & 0xF800u) << 8) | ((c & 0x7E0u) << 5) | ((c & 0x1Fu) << 3);
      key.mask = ov::kClkRgb16Mask;
      break;
    case PixelFormat::Xrgb1555:
      key.value = ((c & 0x7C00u) << 9) | ((c & 0x3E0u) << 6) | ((c & 0x1Fu) << 3);
      key.mask = ov::kClkRgb15Mask;
      break;
    case PixelFormat::Xrgb2101010:
    case PixelFormat::Xbgr2101010:
    case PixelFormat::Argb2101010:
    case PixelFormat::Abgr2101010:
      key.value = ((c & 0x3FC00000u) >> 6) | ((c & 0xFF000u) >> 4) | ((c & 0x3FCu) >> 2);
      key.mask = 0;
      break;
    default:
      key.value = c & 0xFFFFFFu;
      key.mask = ov::kClkRgb24Mask;
      break;
  }
  return key;
}

uint16_t encode_overlay_coefficient(double value, uint8_t significant) {
  const bool negative = value < 0.0;
  const double magnitude = negative ? -value : value;
  const uint32_t limit = 1u << significant;
  uint32_t exponent = 0;
  uint32_t mantissa = limit - 1;   // clamp: |c| at or above 2.0
  // Largest exponent first: k = 0 is exponent 3 (the finest step), k = 3 exponent 0.
  for (int32_t k = 0; k < 4; ++k) {
    const uint64_t m = round_non_negative(magnitude * power_of_two(significant + 2 - k));
    if (m < limit) {
      exponent = static_cast<uint32_t>(3 - k);
      mantissa = static_cast<uint32_t>(m);
      break;
    }
  }
  return static_cast<uint16_t>((negative ? 0x8000u : 0u) | (exponent << 12) | (mantissa << (12 - significant)));
}

double decode_overlay_coefficient(uint16_t word) {
  const uint32_t exponent = (word >> 12) & 7u;
  if (exponent > 3) [[unlikely]] return 0.0;   // reserved codes
  const double magnitude = static_cast<double>(word & 0xFFFu) * power_of_two(-(11 + static_cast<int32_t>(exponent)));
  return (word & 0x8000u) ? -magnitude : magnitude;
}

bool compute_overlay_filter(uint32_t scale, uint8_t taps, bool horizontal, bool y, ArrayView<uint16_t> out) {
  if ((taps != 3 && taps != 5) || out.size() < kPhases * taps) [[unlikely]] return false;
  constexpr double kPi = 3.14159265358979323846;
  const uint32_t centre = (taps - 1u) / 2u;
  const uint8_t outer_bits = horizontal ? 7 : 6;
  const uint8_t centre_bits = horizontal ? 9 : (y ? 8 : 6);
  auto bits_of = [&](uint32_t tap) { return tap == centre ? centre_bits : outer_bits; };

  // Cutoff: the scale step clamped to 1.0 .. 3.0.
  double cutoff = static_cast<double>(scale) / 4096.0;
  cutoff = cutoff < 1.0 ? 1.0 : (cutoff > 3.0 ? 3.0 : cutoff);

  // The windowed sinc over 2N points, N = taps * 16 per side; point k sits (k - N) / 2N taps from the centre.
  const uint32_t n = taps * 16u;
  double raw[5 * 32];
  for (uint32_t k = 0; k < 2 * n; ++k) {
    const double position = static_cast<double>(taps) * (static_cast<double>(k) - static_cast<double>(n)) / (2.0 * static_cast<double>(n));
    const double argument = kPi * position / cutoff;
    const double sinc = argument == 0.0 ? 1.0 : fmath::sin(argument) / argument;
    const double window = 0.5 - 0.5 * fmath::cos(kPi * static_cast<double>(k) / static_cast<double>(n));
    raw[k] = sinc * window;
  }

  // Order in which rounding error goes back: the centre tap, then its neighbours outwards.
  uint32_t order[5];
  uint32_t count = 0;
  order[count++] = centre;
  for (uint32_t d = 1; d <= centre; ++d) {
    order[count++] = centre - d;
    order[count++] = centre + d;
  }

  for (uint32_t phase = 0; phase < kPhases; ++phase) {
    double sum = 0.0;
    for (uint32_t tap = 0; tap < taps; ++tap) sum += raw[phase + 32 * tap];
    double decoded[5];
    uint16_t words[5];
    for (uint32_t tap = 0; tap < taps; ++tap) {
      const double c = sum != 0.0 ? raw[phase + 32 * tap] / sum : (tap == centre ? 1.0 : 0.0);
      words[tap] = encode_overlay_coefficient(c, bits_of(tap));
      decoded[tap] = decode_overlay_coefficient(words[tap]);
    }
    // The decoded values are multiples of 2^-14, so these sums are exact.
    for (uint32_t i = 0; i < count; ++i) {
      double total = 0.0;
      for (uint32_t tap = 0; tap < taps; ++tap) total += decoded[tap];
      if (total == 1.0) break;
      const uint32_t tap = order[i];
      words[tap] = encode_overlay_coefficient(decoded[tap] + (1.0 - total), bits_of(tap));
      decoded[tap] = decode_overlay_coefficient(words[tap]);
    }
    for (uint32_t tap = 0; tap < taps; ++tap) out[phase * taps + tap] = words[tap];
  }
  return true;
}

const char* overlay_check_name(OverlayCheck check) {
  switch (check) {
    case OverlayCheck::Ok: return "ok";
    case OverlayCheck::NoOverlay: return "no overlay";
    case OverlayCheck::NoSuchPipe: return "no such pipe";
    case OverlayCheck::PipeInactive: return "pipe inactive";
    case OverlayCheck::DoubleWide: return "double wide";
    case OverlayCheck::Tiled: return "tiled";
    case OverlayCheck::SourceTooLarge: return "source too large";
    case OverlayCheck::SourceTooSmall: return "source too small";
    case OverlayCheck::WidthNotSubsampled: return "width not subsampled";
    case OverlayCheck::PackedOffset: return "packed offset";
    case OverlayCheck::StrideMisaligned: return "stride misaligned";
    case OverlayCheck::StrideOutOfRange: return "stride out of range";
    case OverlayCheck::BufferTooSmall: return "buffer too small";
    case OverlayCheck::OutsidePipe: return "outside pipe";
    case OverlayCheck::DownscaleTooLarge: return "downscale too large";
  }
  return "unknown";
}

OverlayCheck check_overlay_image(const Chip& chip, const OverlayImage& image, const OverlayPipe& pipe) {
  const Platform p = chip.platform;
  const Capabilities caps = capabilities(chip);
  if (!caps.overlay) [[unlikely]] return OverlayCheck::NoOverlay;
  if (image.pipe >= caps.pipes) [[unlikely]] return OverlayCheck::NoSuchPipe;
  if (!pipe.active) [[unlikely]] return OverlayCheck::PipeInactive;
  if (pipe.double_wide) [[unlikely]] return OverlayCheck::DoubleWide;
  if (image.tiled) [[unlikely]] return OverlayCheck::Tiled;

  const uint32_t max_w = legacy_limits(p) ? ov::kImageMaxWidthLegacy : ov::kImageMaxWidth;
  const uint32_t max_h = legacy_limits(p) ? ov::kImageMaxHeightLegacy : ov::kImageMaxHeight;
  if (image.src_w > max_w || image.src_h > max_h) [[unlikely]] return OverlayCheck::SourceTooLarge;
  // At least four times the taps: 5 horizontal, 3 vertical.
  if (image.src_w < ov::kNHorizYTaps * 4 || image.src_h < ov::kNVertYTaps * 4) [[unlikely]] return OverlayCheck::SourceTooSmall;
  const bool planar = overlay_format_is_planar(image.format);
  const uint32_t hsub = overlay_uv_horizontal_subsampling(image.format);
  const uint32_t vsub = overlay_uv_vertical_subsampling(image.format);
  if (image.src_w % hsub != 0) [[unlikely]] return OverlayCheck::WidthNotSubsampled;
  if (!planar && image.offset_y % 4 != 0) [[unlikely]] return OverlayCheck::PackedOffset;

  const uint32_t stride_mask = legacy_limits(p) ? 255u : 63u;
  if ((image.stride_y & stride_mask) != 0 || (planar && (image.stride_uv & stride_mask) != 0)) [[unlikely]] {
    return OverlayCheck::StrideMisaligned;
  }
  const uint32_t width_bytes = planar ? image.src_w : image.src_w * 2u;
  const uint32_t uv_width = image.src_w / hsub;
  if (is_i965(p) && image.stride_y < 512) [[unlikely]] return OverlayCheck::StrideOutOfRange;
  if (image.stride_y > (planar ? 4096u : 8192u) || width_bytes > image.stride_y) [[unlikely]] return OverlayCheck::StrideOutOfRange;
  if (planar && (image.stride_uv > 2048 || uv_width > image.stride_uv)) [[unlikely]] return OverlayCheck::StrideOutOfRange;

  const uint64_t size = image.buffer_size;
  if (static_cast<uint64_t>(image.offset_y) + static_cast<uint64_t>(image.stride_y) * image.src_h > size) [[unlikely]] {
    return OverlayCheck::BufferTooSmall;
  }
  if (planar) {
    const uint64_t uv_lines = (static_cast<uint64_t>(image.src_h) + vsub - 1) / vsub;
    const uint64_t uv_bytes = static_cast<uint64_t>(image.stride_uv) * uv_lines;
    if (image.offset_u + uv_bytes > size || image.offset_v + uv_bytes > size) [[unlikely]] return OverlayCheck::BufferTooSmall;
  }
  if (static_cast<uint64_t>(image.buffer) + size > 0x100000000ull) [[unlikely]] return OverlayCheck::BufferTooSmall;

  if (image.dst_w == 0 || image.dst_h == 0 || image.dst_x < 0 || image.dst_y < 0 ||
      static_cast<int64_t>(image.dst_x) + image.dst_w > pipe.width || static_cast<int64_t>(image.dst_y) + image.dst_h > pipe.height)
      [[unlikely]] {
    return OverlayCheck::OutsidePipe;
  }
  if (image.src_w >= 8u * image.dst_w || image.src_h >= 8u * image.dst_h) [[unlikely]] return OverlayCheck::DownscaleTooLarge;
  return OverlayCheck::Ok;
}

// --- The overlay object

IntelDisplayLegacyOverlay::IntelDisplayLegacyOverlay(const DisplayIo& io, ByteView page, uint32_t page_address, const IPciBus* pci)
    : io_(io), page_(page), page_address_(page_address), pci_(pci) {
  if (!capabilities(io.chip()).overlay) [[unlikely]] {
    status_ = DisplayStatus::WrongPlatform;
    return;
  }
  if (page.size() < ov::image::kSize || (page_address & 0xFFFu) != 0 || (io.platform() == Platform::I830 && pci == nullptr)) [[unlikely]] {
    status_ = DisplayStatus::InvalidArgument;
    return;
  }
  write_attributes();
}

void IntelDisplayLegacyOverlay::store32(uint16_t offset, uint32_t value) {
  ByteView field = page_.subview(offset, 4);
  for (uint32_t i = 0; i < 4; ++i) field[i] = static_cast<uint8_t>(value >> (8 * i));
}

void IntelDisplayLegacyOverlay::store16(uint16_t offset, uint16_t value) {
  ByteView field = page_.subview(offset, 2);
  field[0] = static_cast<uint8_t>(value);
  field[1] = static_cast<uint8_t>(value >> 8);
}

void IntelDisplayLegacyOverlay::write_attributes() {
  const OverlayAttributes& a = attributes_;
  store32(ov::image::kOclrc0.byte, (static_cast<uint32_t>(a.contrast) << 18) | (static_cast<uint32_t>(a.brightness) & 0xFFu));
  store32(ov::image::kOclrc1.byte, a.saturation);
}

uint32_t IntelDisplayLegacyOverlay::pfit_vertical_ratio() const {
  // i965: the vertical field of PFIT_PGM_RATIOS (the fitter reports its automatic ratio there); Gen2/Gen3: the automatic or the
  // programmed ratios, whichever PFIT_CONTROL uses. 4096 = 1.0.
  if (is_gen4(io_.platform())) return reg::kPfitVertScaleMask965.take(io_.read(reg::kPfitPgmRatios));
  const bool automatic = (io_.read(reg::kPfitControl) & reg::kPfitVertAutoScale) != 0;
  return reg::kPfitVertScaleMask.take(io_.read(automatic ? reg::kPfitAutoRatios : reg::kPfitPgmRatios));
}

void IntelDisplayLegacyOverlay::load_filters(const OverlayScale& scale) {
  uint16_t y_words[kPhases * 5];
  uint16_t uv_words[kPhases * 3];
  bool computed = false;
  if (attributes_.filter == OverlayFilter::Computed) {
    computed = compute_overlay_filter(scale.x, 5, true, true, ArrayView<uint16_t>(y_words)) &&
               compute_overlay_filter(scale.x_uv, 3, true, false, ArrayView<uint16_t>(uv_words));
  }
  if (!computed) {
    for (uint32_t phase = 0; phase < kPhases; ++phase) {
      for (uint32_t tap = 0; tap < 5; ++tap) y_words[phase * 5 + tap] = ov::kYStaticHorizontalCoefficients[phase][tap];
      for (uint32_t tap = 0; tap < 3; ++tap) uv_words[phase * 3 + tap] = ov::kUvStaticHorizontalCoefficients[phase][tap];
    }
  }
  // The vertical tables stay as they are (zero): only the horizontal ones are loaded (section 5.3.1 step 4).
  uint32_t index = 0;
  for (const uint16_t word : y_words) store16(static_cast<uint16_t>(ov::image::kYHcoefs.byte + 2 * index++), word);
  index = 0;
  for (const uint16_t word : uv_words) store16(static_cast<uint16_t>(ov::image::kUvHcoefs.byte + 2 * index++), word);
}

void IntelDisplayLegacyOverlay::emit_flip(OverlayFlip* flip, uint32_t mode, bool filter_update) const {
  flip->dwords[flip->count++] = kMiOverlayFlip | mode;
  flip->dwords[flip->count++] = page_address_ | (filter_update ? kOfcUpdate : 0u);
}

void IntelDisplayLegacyOverlay::i830_clock_gating(bool overlay_on) {
  if (io_.platform() != Platform::I830 || pci_ == nullptr) return;
  io_.write(reg::kDspclkGateD, overlay_on ? reg::kOvrunitClockGateDisable : 0u);
  const uint32_t value = pci_->read32(kHostBridge, kI830ClockGate);
  const uint32_t next = overlay_on ? (value | kI830L2CacheClockGateDisable) : (value & ~kI830L2CacheClockGateDisable);
  if (next != value) pci_->write32(kHostBridge, kI830ClockGate, next);
}

DisplayStatus IntelDisplayLegacyOverlay::put_image(const OverlayImage& image, const OverlayPipe& pipe, OverlayFlip* flip, OverlayCheck* why) {
  *flip = OverlayFlip{};
  if (status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::WrongState;
  const OverlayCheck check = check_overlay_image(io_.chip(), image, pipe);
  if (why) *why = check;
  if (check != OverlayCheck::Ok) [[unlikely]] return DisplayStatus::InvalidArgument;

  if (on_ && pipe_ != image.pipe) {
    // OCONFIG (the pipe) may only change while the overlay is off.
    const DisplayStatus status = switch_off(flip);
    flip->retry = true;
    return status;
  }
  if (on_ && (io_.read(kGen2Isr) & kOverlayFlipPending) != 0) {
    // The previous flip has not happened: wait for it before the image is rewritten.
    flip->action = OverlayAction::WaitPendingFlip;
    flip->retry = true;
    flip->dwords[flip->count++] = kMiWaitForEvent | kMiWaitForOverlayFlip;
    flip->dwords[flip->count++] = kMiNoop;
    return DisplayStatus::Ok;
  }

  const Platform p = io_.platform();
  const bool planar = overlay_format_is_planar(image.format);
  const uint8_t hsub = overlay_uv_horizontal_subsampling(image.format);
  const uint8_t vsub = overlay_uv_vertical_subsampling(image.format);

  // Destination, following the GMCH panel fitter's vertical scaling of a wide pipe.
  uint32_t dst_y = static_cast<uint32_t>(image.dst_y);
  uint32_t dst_h = image.dst_h;
  if (pipe.width > 1024 && pipe.panel_fitter) {
    const uint32_t ratio = pfit_vertical_ratio();
    if (ratio != 0) {
      dst_y = (dst_y << 12) / ratio;
      dst_h = ((dst_h << 12) / ratio) + 1;   // the division rounds down
    }
  }

  const uint32_t y_address = image.buffer + image.offset_y;
  const uint32_t u_address = image.buffer + image.offset_u;
  const uint32_t v_address = image.buffer + image.offset_v;
  const bool gen2 = is_gen2(p);
  const uint32_t uv_width = image.src_w / hsub;
  store32(ov::image::kObuf0Y.byte, y_address);
  uint32_t swidth = image.src_w;
  uint32_t swidthsw = overlay_swidthsw(gen2, y_address, planar ? image.src_w : image.src_w * 2u);
  uint32_t sheight = image.src_h;
  uint32_t ostride = image.stride_y;
  if (planar) {
    store32(ov::image::kObuf0U.byte, u_address);
    store32(ov::image::kObuf0V.byte, v_address);
    ostride |= image.stride_uv << 16;
    swidth |= uv_width << 16;
    const uint32_t u_sw = overlay_swidthsw(gen2, u_address, uv_width);
    const uint32_t v_sw = overlay_swidthsw(gen2, v_address, uv_width);
    swidthsw |= (u_sw > v_sw ? u_sw : v_sw) << 16;
    sheight |= (static_cast<uint32_t>(image.src_h) / vsub) << 16;
  }
  store32(ov::image::kOstride.byte, ostride);
  store32(ov::image::kSwidth.byte, swidth);
  store32(ov::image::kSwidthsw.byte, swidthsw);
  store32(ov::image::kSheight.byte, sheight);
  store32(ov::image::kDwinpos.byte, (dst_y << 16) | static_cast<uint32_t>(image.dst_x));
  store32(ov::image::kDwinsz.byte, (dst_h << 16) | image.dst_w);

  const OverlayScale scale = overlay_scale(image.src_w, image.src_h, image.dst_w, static_cast<uint16_t>(dst_h > 0xFFFF ? 0xFFFF : dst_h), hsub, vsub);
  const bool scale_changed = !have_scale_ || scale.x != last_x_scale_ || scale.y != last_y_scale_;
  store32(ov::image::kYrgbscale.byte, scale.yrgbscale);
  store32(ov::image::kUvscale.byte, scale.uvscale);
  store32(ov::image::kUvscalev.byte, scale.uvscalev);
  if (scale_changed || !on_) load_filters(scale);
  have_scale_ = true;
  last_x_scale_ = scale.x;
  last_y_scale_ = scale.y;

  write_attributes();
  const OverlayColorKey key = overlay_color_key(pipe.primary, attributes_.color_key);
  store32(ov::image::kDclrkv.byte, key.value);
  store32(ov::image::kDclrkm.byte, key.mask | (attributes_.key_enabled ? ov::kDstKeyEnable : 0u));
  store32(ov::image::kSclrkvh.byte, 0);
  store32(ov::image::kSclrkvl.byte, 0);
  store32(ov::image::kSclrken.byte, 0);

  uint32_t command = ov::kOcmdEnable | ov::kOcmdBufTypeFrame | ov::kOcmdBuffer0;
  switch (image.format) {
    case OverlayFormat::Yuyv: command |= ov::kOcmdYuv422Packed; break;
    case OverlayFormat::Yvyu: command |= ov::kOcmdYuv422Packed | ov::kOcmdUvSwap; break;
    case OverlayFormat::Uyvy: command |= ov::kOcmdYuv422Packed | ov::kOcmdYSwap; break;
    case OverlayFormat::Vyuy: command |= ov::kOcmdYuv422Packed | ov::kOcmdYAndUvSwap; break;
    case OverlayFormat::Yuv422Planar: command |= ov::kOcmdYuv422Planar; break;
    case OverlayFormat::Yuv420Planar: command |= ov::kOcmdYuv420Planar; break;
    case OverlayFormat::Yuv411Planar:
    case OverlayFormat::Yuv410Planar: command |= ov::kOcmdYuv410Planar; break;
  }
  store32(ov::image::kOcmd.byte, command);

  if (!on_) {
    uint32_t config = image.pipe == kPipeB ? ov::kOconfPipeB : ov::kOconfPipeA;
    config |= pipe.gamma_enabled ? ov::kOconfGamma2Enable : 0u;
    config |= (pipe.gamma_enabled && pipe.gamma_8bit) ? ov::kOconfCcOut8BIT : 0u;
    config |= is_i965(p) ? ov::kOconfCscModeBt709 : ov::kOconfCscModeBt601;
    store32(ov::image::kOconfig.byte, config);
    i830_clock_gating(true);
    flip->action = OverlayAction::SwitchOn;
    emit_flip(flip, kFlipOn, true);
    flip->dwords[flip->count++] = kMiWaitForEvent | kMiWaitForOverlayFlip;
    flip->dwords[flip->count++] = kMiNoop;
    on_ = true;
    pipe_ = image.pipe;
    old_buffer_ = 0;
    current_buffer_ = image.buffer;
    return DisplayStatus::Ok;
  }
  // The previous flip has happened (ISR clear): the buffer before it is no longer read.
  flip->action = OverlayAction::Continue;
  flip->released_buffer = old_buffer_ != image.buffer && old_buffer_ != current_buffer_ ? old_buffer_ : 0;
  emit_flip(flip, kFlipContinue, scale_changed);
  old_buffer_ = current_buffer_ != image.buffer ? current_buffer_ : 0;
  current_buffer_ = image.buffer;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyOverlay::switch_off(OverlayFlip* flip) {
  *flip = OverlayFlip{};
  if (status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::WrongState;
  if (!on_) return DisplayStatus::Ok;
  // The overlay may hang when switched off without a filter reload: reload with a continue first, then switch off with another.
  flip->action = OverlayAction::SwitchOff;
  emit_flip(flip, kFlipContinue, true);
  flip->dwords[flip->count++] = kMiWaitForEvent | kMiWaitForOverlayFlip;
  emit_flip(flip, kFlipOff, true);
  flip->dwords[flip->count++] = kMiWaitForEvent | kMiWaitForOverlayFlip;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyOverlay::pipe_disabling(uint8_t pipe, OverlayFlip* flip) {
  *flip = OverlayFlip{};
  if (status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::WrongState;
  if (!on_ || pipe_ != pipe) return DisplayStatus::Ok;
  return switch_off(flip);
}

OverlayReleased IntelDisplayLegacyOverlay::completed(const OverlayFlip& flip) {
  OverlayReleased released;
  auto release = [&](uint32_t buffer) {
    if (buffer != 0) released.buffers[released.count++] = buffer;
  };
  switch (flip.action) {
    case OverlayAction::None:
    case OverlayAction::SwitchOn:
    case OverlayAction::Continue: break;
    case OverlayAction::WaitPendingFlip:
      release(old_buffer_ != current_buffer_ ? old_buffer_ : 0);
      old_buffer_ = 0;
      break;
    case OverlayAction::SwitchOff:
      if (!on_) break;
      i830_clock_gating(false);
      release(old_buffer_ != current_buffer_ ? old_buffer_ : 0);
      release(current_buffer_);
      old_buffer_ = current_buffer_ = 0;
      on_ = false;
      break;
  }
  return released;
}

DisplayStatus IntelDisplayLegacyOverlay::set_attributes(const OverlayAttributes& attributes) {
  if (status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::WrongState;
  if (attributes.brightness < -128 || attributes.brightness > 127 || attributes.contrast > 255 || attributes.saturation > 1023) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  attributes_ = attributes;
  write_attributes();
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyOverlay::set_gamma(const uint32_t (&gamma)[6]) {
  if (status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::WrongState;
  if (is_gen2(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (on_) [[unlikely]] return DisplayStatus::WrongState;
  for (const uint32_t point : gamma) {
    if ((point >> 24) != 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  for (uint32_t shift = 0; shift < 24; shift += 8) {
    uint32_t previous = 0;
    for (const uint32_t point : gamma) {
      const uint32_t byte = (point >> shift) & 0xFFu;
      if (byte <= previous) [[unlikely]] return DisplayStatus::InvalidArgument;
      previous = byte;
    }
    if (previous >= 0xFF || previous == 0x80) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  io_.write(reg::kOgamc5, gamma[5]);
  io_.write(reg::kOgamc4, gamma[4]);
  io_.write(reg::kOgamc3, gamma[3]);
  io_.write(reg::kOgamc2, gamma[2]);
  io_.write(reg::kOgamc1, gamma[1]);
  io_.write(reg::kOgamc0, gamma[0]);
  return DisplayStatus::Ok;
}

bool IntelDisplayLegacyOverlay::underrun() const {
  if (status_ != DisplayStatus::Ok) [[unlikely]] return false;
  return (io_.read(reg::kDovsta) & kDovstaUnderrun) != 0;
}

}  // namespace hardware::intel_display_legacy
