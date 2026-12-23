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

// The video overlay (DisplayLegacy.md section 5.3.1, companion DisplayLegacy.Overlay.md) against a register model, a register image page
// in host memory and a fake PCI bus. Every expected value is worked out by hand in the comment beside it.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyPci.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyOverlay.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::FakePci;
using intel_display_legacy_test::make_chip;
using intel_display_legacy_test::Rig;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static uint32_t u32_at(const std::vector<uint8_t>& page, uint32_t offset) {
  return uint32_t{page[offset]} | uint32_t{page[offset + 1]} << 8 | uint32_t{page[offset + 2]} << 16 | uint32_t{page[offset + 3]} << 24;
}
static uint16_t u16_at(const std::vector<uint8_t>& page, uint32_t offset) {
  return static_cast<uint16_t>(page[offset] | page[offset + 1] << 8);
}

static bool same_flip(const OverlayFlip& flip, std::vector<uint32_t> want) {
  if (flip.count != want.size()) return false;
  for (size_t i = 0; i < want.size(); ++i) {
    if (flip.dwords[i] != want[i]) return false;
  }
  return true;
}

static OverlayImage packed_image(uint32_t buffer) {
  OverlayImage image;
  image.format = OverlayFormat::Yuyv;
  image.buffer = buffer;
  image.buffer_size = 1u << 20;
  image.stride_y = 1472;   // 23 * 64, holds 720 * 2 bytes
  image.src_w = 720;
  image.src_h = 480;
  image.dst_x = 100;
  image.dst_y = 50;
  image.dst_w = 1440;
  image.dst_h = 960;
  return image;
}

static OverlayPipe active_pipe() {
  OverlayPipe pipe;
  pipe.active = true;
  pipe.width = 1920;
  pipe.height = 1080;
  pipe.gamma_enabled = true;
  pipe.gamma_8bit = true;
  return pipe;
}

static void test_pure_parts() {
  // 720x480 to 1440x960, packed 4:2:2: x = (719 << 12) / 1440 = 2045, x_uv = 1022, x = 2044; y = (479 << 12) / 960 = 2043 (vertical
  // subsampling 1). YRGBSCALE = 2043 << 20 | 0 << 16 | 2044 << 3 = 0x7FB03FE0; UVSCALE = 2043 << 20 | 1022 << 3 = 0x7FB01FF0; UVSCALEV 0.
  OverlayScale s = overlay_scale(720, 480, 1440, 960, 2, 1);
  CHECK(s.x == 2044 && s.x_uv == 1022 && s.y == 2043 && s.y_uv == 2043);
  CHECK(s.yrgbscale == 0x7FB03FE0 && s.uvscale == 0x7FB01FF0 && s.uvscalev == 0);
  // A one-pixel destination: 1.0 in both directions; UVSCALEV = 1 << 16 | (4096 >> 12).
  s = overlay_scale(100, 100, 1, 1, 2, 1);
  CHECK(s.x == 4096 && s.x_uv == 2048 && s.yrgbscale == 0x10000 && s.uvscalev == 0x10001);
  // 2x down horizontally: (1439 << 12) / 720 = 8186, x_uv = 4093: integer part 1 in 19:16, fraction 4090 << 3.
  s = overlay_scale(1440, 100, 720, 100, 2, 1);
  CHECK(s.x == 8186 && (s.yrgbscale & 0xFFFFF) == (0x10000u | (4090u << 3)));

  CHECK(overlay_swidthsw(true, 0x1000, 1440) == 176);    // round_up(1440, 32) = 1440; (1440 - 32) >> 3
  CHECK(overlay_swidthsw(false, 0x1010, 1440) == 180);   // round_up(16 + 1440, 64) = 1472; (1472 - 32) >> 3
  CHECK(overlay_swidthsw(false, 0x1000, 0) == 0);

  CHECK(overlay_format_is_planar(OverlayFormat::Yuv410Planar) && !overlay_format_is_planar(OverlayFormat::Vyuy));
  CHECK(overlay_uv_horizontal_subsampling(OverlayFormat::Yuv411Planar) == 4 && overlay_uv_vertical_subsampling(OverlayFormat::Yuv411Planar) == 1);
  CHECK(overlay_uv_horizontal_subsampling(OverlayFormat::Yuv410Planar) == 4 && overlay_uv_vertical_subsampling(OverlayFormat::Yuv410Planar) == 2);
  CHECK(overlay_uv_vertical_subsampling(OverlayFormat::Yuv420Planar) == 2 && overlay_uv_horizontal_subsampling(OverlayFormat::Uyvy) == 2);

  // Colour keys of the section 5.3.1 table.
  OverlayColorKey k = overlay_color_key(PixelFormat::C8, 0x1234AB);
  CHECK(k.value == 0xABABAB && k.mask == 0);
  k = overlay_color_key(PixelFormat::Rgb565, 0xFFFF);
  CHECK(k.value == 0xF8FCF8 && k.mask == 0x070307);
  k = overlay_color_key(PixelFormat::Xrgb1555, 0x7FFF);
  CHECK(k.value == 0xF8F8F8 && k.mask == 0x070707);
  k = overlay_color_key(PixelFormat::Xrgb2101010, 0x3FFFFFFF);
  CHECK(k.value == 0xFFFFFF && k.mask == 0);
  k = overlay_color_key(PixelFormat::Xrgb8888, 0xAA0101FE);
  CHECK(k.value == 0x0101FE && k.mask == 0);

  // Coefficient words: 1.0 = 0x0800 (9 bits), 0 = 0x3000, a negative zero 0xB000; 0.57421875 (0x1930 in the fixed table) with 9 bits
  // round-trips, with 7 bits it becomes 74 << 5 at exponent 1; 2.5 clamps to the largest word.
  CHECK(encode_overlay_coefficient(1.0, 9) == 0x0800);
  CHECK(encode_overlay_coefficient(0.0, 7) == 0x3000 && encode_overlay_coefficient(-0.0001, 7) == 0xB000);
  CHECK(decode_overlay_coefficient(0x1930) == 0.57421875 && encode_overlay_coefficient(0.57421875, 9) == 0x1930);
  CHECK(encode_overlay_coefficient(0.57421875, 7) == 0x1940);
  CHECK(decode_overlay_coefficient(0xB4A0) == -0.072265625);
  CHECK(encode_overlay_coefficient(2.5, 7) == 0x0FE0 && encode_overlay_coefficient(-3.0, 9) == 0x8FF8);
  CHECK(decode_overlay_coefficient(0x5000) == 0.0);   // reserved exponent
}

static void test_computed_filters() {
  uint16_t y[17 * 5];
  uint16_t uv[17 * 3];
  CHECK(compute_overlay_filter(4096, 5, true, true, ArrayView<uint16_t>(y)));
  CHECK(compute_overlay_filter(8192, 3, true, false, ArrayView<uint16_t>(uv)));
  for (uint32_t phase = 0; phase < 17; ++phase) {
    double sum_y = 0, sum_uv = 0;
    for (uint32_t tap = 0; tap < 5; ++tap) {
      const uint16_t word = y[phase * 5 + tap];
      sum_y += decode_overlay_coefficient(word);
      // Significant bits: the centre tap 9 (bits 2:0 zero), the others 7 (bits 4:0 zero); exponents 0 to 3.
      CHECK((word & (tap == 2 ? 0x7u : 0x1Fu)) == 0 && ((word >> 12) & 7u) <= 3);
    }
    for (uint32_t tap = 0; tap < 3; ++tap) {
      sum_uv += decode_overlay_coefficient(uv[phase * 3 + tap]);
      CHECK((uv[phase * 3 + tap] & (tap == 1 ? 0x7u : 0x1Fu)) == 0);
    }
    CHECK(sum_y == 1.0 && sum_uv == 1.0);
  }
  // Phase 16 at scale 1.0 samples the kernel's centre and its zero crossings: 1.0 on the centre tap, zero elsewhere.
  CHECK(y[16 * 5 + 2] == 0x0800);
  for (uint32_t tap : {0u, 1u, 3u, 4u}) CHECK(decode_overlay_coefficient(y[16 * 5 + tap]) == 0.0);
  // The low-pass of a 2x downscale is wider than that of 1:1: the outer taps of the middle phase carry more weight.
  CHECK(decode_overlay_coefficient(uv[8 * 3 + 0]) > 0.0 && decode_overlay_coefficient(uv[8 * 3 + 2]) > 0.0);
  // Vertical tables: 8 significant bits for the Y centre, 6 elsewhere.
  uint16_t v[17 * 3];
  CHECK(compute_overlay_filter(4096, 3, false, true, ArrayView<uint16_t>(v)));
  for (uint32_t phase = 0; phase < 17; ++phase) {
    CHECK((v[phase * 3 + 1] & 0xFu) == 0 && (v[phase * 3] & 0x3Fu) == 0 && (v[phase * 3 + 2] & 0x3Fu) == 0);
  }
  // Refusals: another tap count, a short output.
  uint16_t small[10];
  CHECK(!compute_overlay_filter(4096, 4, true, true, ArrayView<uint16_t>(y)));
  CHECK(!compute_overlay_filter(4096, 3, true, true, ArrayView<uint16_t>(small)));
}

static void test_checks() {
  const OverlayPipe pipe = active_pipe();
  const Chip i915 = make_chip(Platform::I915GM, Pch::None, true);
  CHECK(check_overlay_image(i915, packed_image(0x400000), pipe) == OverlayCheck::Ok);
  CHECK(check_overlay_image(make_chip(Platform::G45), packed_image(0), pipe) == OverlayCheck::NoOverlay);
  OverlayImage img = packed_image(0);
  img.pipe = 1;
  CHECK(check_overlay_image(make_chip(Platform::I845G), img, pipe) == OverlayCheck::NoSuchPipe);
  OverlayPipe off = pipe;
  off.active = false;
  CHECK(check_overlay_image(i915, packed_image(0), off) == OverlayCheck::PipeInactive);
  OverlayPipe wide = pipe;
  wide.double_wide = true;
  CHECK(check_overlay_image(i915, packed_image(0), wide) == OverlayCheck::DoubleWide);
  img = packed_image(0);
  img.tiled = true;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Tiled);
  img = packed_image(0);
  img.src_w = 1100;
  img.stride_y = 2304;
  img.buffer_size = 2u << 20;
  CHECK(check_overlay_image(make_chip(Platform::I830), img, pipe) == OverlayCheck::SourceTooLarge);   // 1024 there
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img = packed_image(0);
  img.src_h = 2047;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::SourceTooLarge);
  img = packed_image(0);
  img.src_w = 18;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::SourceTooSmall);
  img = packed_image(0);
  img.src_h = 11;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::SourceTooSmall);
  img = packed_image(0);
  img.format = OverlayFormat::Yuv410Planar;
  img.src_w = 722;
  img.stride_uv = 256;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::WidthNotSubsampled);
  img = packed_image(0);
  img.offset_y = 2;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::PackedOffset);
  img.format = OverlayFormat::Yuv420Planar;   // planar planes have no offset rule
  img.stride_uv = 384;
  img.offset_u = 0x80000;
  img.offset_v = 0x90000;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img = packed_image(0);
  CHECK(check_overlay_image(make_chip(Platform::I830), img, pipe) == OverlayCheck::StrideMisaligned);   // 1472 is not 256-aligned
  img.stride_y = 1500;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideMisaligned);
  img = packed_image(0);
  img.src_w = 200;
  img.dst_w = 400;
  img.stride_y = 448;   // i965: the Y stride is at least 512
  CHECK(check_overlay_image(make_chip(Platform::I965GM, Pch::None, true), img, pipe) == OverlayCheck::StrideOutOfRange);
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img = packed_image(0);
  img.stride_y = 8256;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideOutOfRange);
  img.stride_y = 1024;   // a 1440-byte line does not fit
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideOutOfRange);
  img = packed_image(0);
  img.format = OverlayFormat::Yuv422Planar;
  img.stride_y = 4160;
  img.stride_uv = 384;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideOutOfRange);
  img.stride_y = 768;
  img.stride_uv = 2112;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideOutOfRange);
  img.stride_uv = 320;   // 360 chroma pixels do not fit
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::StrideOutOfRange);
  img = packed_image(0);
  img.buffer_size = 1472 * 480 - 1;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::BufferTooSmall);
  img.buffer_size = 1472 * 480;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img = packed_image(0);
  img.format = OverlayFormat::Yuv420Planar;
  img.stride_y = 768;
  img.stride_uv = 384;
  img.offset_u = 768 * 480;
  img.offset_v = img.offset_u + 384 * 240;
  img.buffer_size = img.offset_v + 384 * 240 - 1;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::BufferTooSmall);
  img.buffer_size += 1;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img = packed_image(0xFFF80000);   // the buffer would run past 4 GiB
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::BufferTooSmall);
  img = packed_image(0);
  img.dst_x = 500;   // 500 + 1440 > 1920
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::OutsidePipe);
  img.dst_x = -1;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::OutsidePipe);
  img = packed_image(0);
  img.dst_h = 0;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::OutsidePipe);
  img = packed_image(0);
  img.src_w = 160;
  img.dst_w = 20;   // 160 / 20 = 8: refused
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::DownscaleTooLarge);
  img.src_w = 158;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::Ok);
  img.src_h = 480;
  img.dst_h = 60;
  CHECK(check_overlay_image(i915, img, pipe) == OverlayCheck::DownscaleTooLarge);
  for (uint32_t c = 0; c <= static_cast<uint32_t>(OverlayCheck::DownscaleTooLarge); ++c) {
    CHECK(overlay_check_name(static_cast<OverlayCheck>(c))[0] != 'u');
  }
}

static void test_i915gm_sequence() {
  Rig rig(Platform::I915GM, Pch::None, true);
  std::vector<uint8_t> page(4096, 0);
  IntelDisplayLegacyOverlay overlay(rig.io, ByteView(page.data(), page.size()), 0x1F000);
  CHECK(overlay.status() == DisplayStatus::Ok);
  const OverlayPipe pipe = active_pipe();

  // Switch on: the image of section 5.3.1 and MI_OVERLAY_FLIP | on, address | OFC_UPDATE, MI_WAIT_FOR_EVENT | overlay flip, MI_NOOP.
  OverlayFlip flip;
  CHECK(overlay.put_image(packed_image(0x400000), pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::SwitchOn && !flip.retry && flip.released_buffer == 0);
  CHECK(same_flip(flip, {0x08A00000, 0x1F001, 0x01810000, 0}));
  CHECK(u32_at(page, 0x00) == 0x400000 && u32_at(page, 0x18) == 1472 && u32_at(page, 0x34) == 720);
  CHECK(u32_at(page, 0x38) == 180 && u32_at(page, 0x3C) == 480);   // SWIDTHSW (round_up(1440, 64) - 32) >> 3
  CHECK(u32_at(page, 0x2C) == 0x00320064 && u32_at(page, 0x30) == 0x03C005A0);
  CHECK(u32_at(page, 0x40) == 0x7FB03FE0 && u32_at(page, 0x44) == 0x7FB01FF0 && u32_at(page, 0xA4) == 0);
  CHECK(u32_at(page, 0x48) == 0x012C00ED && u32_at(page, 0x4C) == 146);   // contrast 75 << 18 | brightness -19, saturation 146
  CHECK(u32_at(page, 0x50) == 0x0101FE && u32_at(page, 0x54) == 0x80000000);
  CHECK(u32_at(page, 0x64) == 0x10008);   // pipe A, gamma 2, colour-correction output 8 bit, BT.601
  CHECK(u32_at(page, 0x68) == 0x2001);    // enable, frame, buffer 0, YUV 4:2:2 packed, YUYV
  CHECK(u16_at(page, 0x300) == 0x3000 && u16_at(page, 0x302) == 0xB4A0 && u16_at(page, 0x300 + 2 * 84) == 0xB000);
  CHECK(u16_at(page, 0x600) == 0x3000 && u16_at(page, 0x602) == 0x1800 && u16_at(page, 0x600 + 2 * 50) == 0x3000);
  CHECK(u16_at(page, 0x200) == 0 && u16_at(page, 0x500) == 0);   // vertical tables untouched
  CHECK(overlay.on() && overlay.pipe() == 0);

  // The same scale with a new buffer: continue without the filter update; nothing to release yet.
  CHECK(overlay.put_image(packed_image(0x500000), pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::Continue && same_flip(flip, {0x08800000, 0x1F000}) && flip.released_buffer == 0);
  // A new scale: continue with the filter update; the first buffer is no longer read (the previous flip has happened).
  OverlayImage smaller = packed_image(0x600000);
  smaller.dst_w = 720;
  CHECK(overlay.put_image(smaller, pipe, &flip) == DisplayStatus::Ok);
  CHECK(same_flip(flip, {0x08800000, 0x1F001}) && flip.released_buffer == 0x400000);
  CHECK(u32_at(page, 0x30) == 0x03C002D0);

  // A flip still pending (GEN2_ISR bit 9): wait for it first; completing the wait releases the buffer before the last flip.
  rig.mmio.poke(0x20AC, 0x200);
  CHECK(overlay.put_image(packed_image(0x700000), pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::WaitPendingFlip && flip.retry && same_flip(flip, {0x01810000, 0}));
  CHECK(u32_at(page, 0x00) == 0x600000);   // the image was not touched
  OverlayReleased released = overlay.completed(flip);
  CHECK(released.count == 1 && released.buffers[0] == 0x500000);
  rig.mmio.poke(0x20AC, 0);
  CHECK(overlay.put_image(packed_image(0x700000), pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::Continue && flip.released_buffer == 0 && u32_at(page, 0x00) == 0x700000);

  // Gamma only while off.
  const uint32_t ramp[6] = {0x080808, 0x101010, 0x202020, 0x404040, 0x808080, 0xC0C0C0};
  CHECK(overlay.set_gamma(ramp) == DisplayStatus::WrongState);

  // Another pipe: the overlay goes off first (OCONFIG changes only while off).
  OverlayImage other = packed_image(0x800000);
  other.pipe = 1;
  CHECK(overlay.put_image(other, pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::SwitchOff && flip.retry);
  CHECK(same_flip(flip, {0x08800000, 0x1F001, 0x01810000, 0x08C00000, 0x1F001, 0x01810000}));
  released = overlay.completed(flip);
  CHECK(released.count == 2 && released.buffers[0] == 0x600000 && released.buffers[1] == 0x700000 && !overlay.on());
  CHECK(overlay.put_image(other, pipe, &flip) == DisplayStatus::Ok);
  CHECK(flip.action == OverlayAction::SwitchOn && overlay.pipe() == 1 && u32_at(page, 0x64) == (0x40000u | 0x10008u));

  // Pipe A being disabled leaves the overlay alone; pipe B switches it off.
  CHECK(overlay.pipe_disabling(0, &flip) == DisplayStatus::Ok && flip.action == OverlayAction::None && flip.count == 0);
  CHECK(overlay.pipe_disabling(1, &flip) == DisplayStatus::Ok && flip.action == OverlayAction::SwitchOff);
  released = overlay.completed(flip);
  CHECK(released.count == 1 && released.buffers[0] == 0x800000);
  CHECK(overlay.switch_off(&flip) == DisplayStatus::Ok && flip.action == OverlayAction::None);

  // Gamma: OGAMC5 at 0x30010 down to OGAMC0 at 0x30024.
  rig.mmio.clear_log();
  CHECK(overlay.set_gamma(ramp) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x30010) == 0xC0C0C0 && rig.mmio.peek(0x30020) == 0x101010 && rig.mmio.peek(0x30024) == 0x080808);
  const uint32_t erratum[6] = {0x080808, 0x101010, 0x202020, 0x404040, 0x707070, 0x808080};   // a byte of OGAMC5 is 0x80
  const uint32_t flat[6] = {0x080808, 0x101010, 0x101010, 0x404040, 0x808080, 0xC0C0C0};
  const uint32_t top[6] = {0x080808, 0x101010, 0x202020, 0x404040, 0x808080, 0xC0C0FF};
  const uint32_t high[6] = {0x01080808, 0x101010, 0x202020, 0x404040, 0x808080, 0xC0C0C0};
  const uint32_t green_zero[6] = {0x080008, 0x101010, 0x202020, 0x404040, 0x808080, 0xC0C0C0};
  rig.mmio.clear_log();
  CHECK(overlay.set_gamma(erratum) == DisplayStatus::InvalidArgument && overlay.set_gamma(flat) == DisplayStatus::InvalidArgument);
  CHECK(overlay.set_gamma(top) == DisplayStatus::InvalidArgument && overlay.set_gamma(high) == DisplayStatus::InvalidArgument);
  CHECK(overlay.set_gamma(green_zero) == DisplayStatus::InvalidArgument && rig.mmio.writes().empty());

  // Attributes: ranges, and the image follows at once.
  OverlayAttributes a;
  a.brightness = 128;
  CHECK(overlay.set_attributes(a) == DisplayStatus::InvalidArgument);
  a.brightness = -128;
  a.contrast = 256;
  CHECK(overlay.set_attributes(a) == DisplayStatus::InvalidArgument);
  a.contrast = 255;
  a.saturation = 1024;
  CHECK(overlay.set_attributes(a) == DisplayStatus::InvalidArgument);
  a.saturation = 1023;
  CHECK(overlay.set_attributes(a) == DisplayStatus::Ok);
  CHECK(u32_at(page, 0x48) == ((255u << 18) | 0x80u) && u32_at(page, 0x4C) == 1023);

  // DOVSTA bit 17.
  CHECK(!overlay.underrun());
  rig.mmio.poke(0x30008, 1u << 17);
  CHECK(overlay.underrun());
}

static void test_i965_planar_and_fitter() {
  Rig rig(Platform::I965GM, Pch::None, true);
  std::vector<uint8_t> page(4096, 0);
  IntelDisplayLegacyOverlay overlay(rig.io, ByteView(page.data(), page.size()), 0x2000000);
  // YV12 640x480 on pipe B, unscaled, keyed against a C8 primary, pipe gamma off.
  OverlayImage img;
  img.pipe = 1;
  img.format = OverlayFormat::Yuv420Planar;
  img.buffer = 0x1000000;
  img.buffer_size = 0x100000;
  img.stride_y = 1024;
  img.stride_uv = 512;
  img.offset_u = 0x78000;            // 1024 * 480
  img.offset_v = 0x96000;            // + 512 * 240
  img.src_w = img.dst_w = 640;
  img.src_h = img.dst_h = 480;
  OverlayPipe pipe = active_pipe();
  pipe.gamma_enabled = false;
  pipe.primary = PixelFormat::C8;
  OverlayFlip flip;
  CHECK(overlay.put_image(img, pipe, &flip) == DisplayStatus::Ok && flip.action == OverlayAction::SwitchOn);
  CHECK(u32_at(page, 0x08) == 0x1078000 && u32_at(page, 0x0C) == 0x1096000);
  CHECK(u32_at(page, 0x18) == 0x02000400);   // UV stride 512 << 16 | Y stride 1024
  CHECK(u32_at(page, 0x34) == 0x01400280);   // 320 << 16 | 640
  CHECK(u32_at(page, 0x38) == 0x0024004C);   // UV (320 - 32) >> 3 = 36, Y (640 - 32) >> 3 = 76
  CHECK(u32_at(page, 0x3C) == 0x00F001E0);   // 240 << 16 | 480
  // x = (639 << 12) / 640 = 4089: x_uv 2044, x 4088; y = (479 << 12) / 480 = 4087: y_uv 2043, y 4086.
  CHECK(u32_at(page, 0x40) == 0xFF607FC0 && u32_at(page, 0x44) == 0x7FB03FE0 && u32_at(page, 0xA4) == 0);
  CHECK(u32_at(page, 0x50) == 0xFEFEFE && u32_at(page, 0x54) == 0x80000000);   // key index 0xFE in all three bytes
  CHECK(u32_at(page, 0x64) == 0x40020);   // pipe B, BT.709 (i965)
  CHECK(u32_at(page, 0x68) == 0x3001);    // YUV 4:2:0 planar
  // Off, then the GMCH panel fitter on a pipe wider than 1024: i965 reads the vertical ratio from PFIT_PGM_RATIOS 28:16 (0xC00 = 0.75).
  CHECK(overlay.switch_off(&flip) == DisplayStatus::Ok);
  (void)overlay.completed(flip);
  rig.mmio.poke(0x61234, 0xC00u << 16);
  pipe.width = 1280;
  pipe.height = 768;
  pipe.panel_fitter = true;
  img.dst_y = 100;
  img.dst_h = 300;
  img.src_h = 300;
  CHECK(overlay.put_image(img, pipe, &flip) == DisplayStatus::Ok);
  // dst_y = (100 << 12) / 0xC00 = 133; dst_h = (300 << 12) / 0xC00 + 1 = 401.
  CHECK(u32_at(page, 0x2C) == (133u << 16) && u32_at(page, 0x30) == ((401u << 16) | 640u));
  // Gen3: the automatic ratios when PFIT_CONTROL has the vertical auto-scale bit, the programmed ones otherwise (31:20).
  Rig gen3(Platform::I945GM, Pch::None, true);
  std::vector<uint8_t> page3(4096, 0);
  IntelDisplayLegacyOverlay o3(gen3.io, ByteView(page3.data(), page3.size()), 0x3000);
  gen3.mmio.poke(0x61230, 0x80000200u);
  gen3.mmio.poke(0x61238, 0x400u << 20);   // 0.25
  gen3.mmio.poke(0x61234, 0x800u << 20);    // 0.5
  OverlayImage p = packed_image(0x400000);
  p.dst_x = 0;
  p.dst_w = 1000;
  p.dst_y = 10;
  p.dst_h = 100;
  CHECK(o3.put_image(p, pipe, &flip) == DisplayStatus::Ok);
  CHECK(u32_at(page3, 0x2C) == (40u << 16) && (u32_at(page3, 0x30) >> 16) == 401);   // (10 << 12) / 0x400, (100 << 12) / 0x400 + 1
  CHECK(o3.switch_off(&flip) == DisplayStatus::Ok);
  (void)o3.completed(flip);
  gen3.mmio.poke(0x61230, 0x80000000u);   // programmed ratios
  CHECK(o3.put_image(p, pipe, &flip) == DisplayStatus::Ok);
  CHECK(u32_at(page3, 0x2C) == (20u << 16) && (u32_at(page3, 0x30) >> 16) == 201);
  // A narrow pipe ignores the fitter.
  CHECK(o3.switch_off(&flip) == DisplayStatus::Ok);
  (void)o3.completed(flip);
  pipe.width = 1024;
  CHECK(o3.put_image(p, pipe, &flip) == DisplayStatus::Ok && (u32_at(page3, 0x30) >> 16) == 100);
}

static void test_computed_in_image() {
  Rig rig(Platform::G33);
  std::vector<uint8_t> page(4096, 0);
  IntelDisplayLegacyOverlay overlay(rig.io, ByteView(page.data(), page.size()), 0x5000);
  OverlayAttributes a;
  a.filter = OverlayFilter::Computed;
  CHECK(overlay.set_attributes(a) == DisplayStatus::Ok);
  OverlayFlip flip;
  CHECK(overlay.put_image(packed_image(0x400000), active_pipe(), &flip) == DisplayStatus::Ok);
  // The image holds compute_overlay_filter() of the Y step 2044 and the UV step 1022.
  uint16_t y[17 * 5], uv[17 * 3];
  CHECK(compute_overlay_filter(2044, 5, true, true, ArrayView<uint16_t>(y)) && compute_overlay_filter(1022, 3, true, false, ArrayView<uint16_t>(uv)));
  bool same = true;
  for (uint32_t i = 0; i < 17 * 5; ++i) same = same && u16_at(page, 0x300 + 2 * i) == y[i];
  for (uint32_t i = 0; i < 17 * 3; ++i) same = same && u16_at(page, 0x600 + 2 * i) == uv[i];
  CHECK(same);
}

static void test_i830_and_failures() {
  Rig rig(Platform::I830, Pch::None, true);
  std::vector<uint8_t> page(4096, 0);
  {  // i830 needs the host bridge for the clock-gate bit.
    IntelDisplayLegacyOverlay none(rig.io, ByteView(page.data(), page.size()), 0x1000);
    CHECK(none.status() == DisplayStatus::InvalidArgument);
    OverlayFlip flip;
    CHECK(none.put_image(packed_image(0), active_pipe(), &flip) == DisplayStatus::WrongState && flip.count == 0);
    CHECK(none.switch_off(&flip) == DisplayStatus::WrongState && !none.underrun());
  }
  FakePci pci;
  pci.add(0, 0, 0, 0x8086, 0x3575, 0x06, 0x00);
  pci.set_config(0, 0, 0, 0xC8, 0x11);
  IntelDisplayLegacyOverlay overlay(rig.io, ByteView(page.data(), page.size()), 0x1000, &pci);
  CHECK(overlay.status() == DisplayStatus::Ok);
  OverlayImage img = packed_image(0x400000);
  img.stride_y = 1536;   // 256-aligned on i830
  img.dst_w = 720;
  img.dst_h = 480;
  OverlayPipe pipe = active_pipe();
  pipe.width = 1024;
  pipe.height = 768;
  OverlayFlip flip;
  CHECK(overlay.put_image(img, pipe, &flip) == DisplayStatus::Ok && flip.action == OverlayAction::SwitchOn);
  // Before switching on: DSPCLK_GATE_D = OVRUNIT_CLOCK_GATE_DISABLE, host bridge byte 0xC8 bit 2 set.
  CHECK(rig.mmio.peek(0x6200) == 0x8);
  CHECK(pci.writes.size() == 1 && pci.writes[0].offset == 0xC8 && pci.writes[0].value == 0x15);
  CHECK(u32_at(page, 0x38) == 176);   // Gen2: round_up(1440, 32) = 1440, (1440 - 32) >> 3
  // Gen2 has no overlay gamma.
  const uint32_t ramp[6] = {0x080808, 0x101010, 0x202020, 0x404040, 0x808080, 0xC0C0C0};
  CHECK(overlay.set_gamma(ramp) == DisplayStatus::WrongPlatform);
  // After switching off: DSPCLK_GATE_D 0 and the bit cleared again.
  CHECK(overlay.switch_off(&flip) == DisplayStatus::Ok);
  pci.set_config(0, 0, 0, 0xC8, 0x15);
  (void)overlay.completed(flip);
  CHECK(rig.mmio.peek(0x6200) == 0 && pci.writes.size() == 2 && pci.writes[1].value == 0x11);

  // Construction refusals: no overlay on G4x, a short page, a misaligned page address.
  Rig g4x(Platform::G45);
  IntelDisplayLegacyOverlay no(g4x.io, ByteView(page.data(), page.size()), 0x1000);
  CHECK(no.status() == DisplayStatus::WrongPlatform);
  Rig gen3(Platform::I945G);
  std::vector<uint8_t> short_page(1000, 0);
  IntelDisplayLegacyOverlay small(gen3.io, ByteView(short_page.data(), short_page.size()), 0x1000);
  CHECK(small.status() == DisplayStatus::InvalidArgument);
  IntelDisplayLegacyOverlay misaligned(gen3.io, ByteView(page.data(), page.size()), 0x1800);
  CHECK(misaligned.status() == DisplayStatus::InvalidArgument);
  // A refused image changes nothing.
  IntelDisplayLegacyOverlay ok(gen3.io, ByteView(page.data(), page.size()), 0x1000);
  OverlayImage bad = packed_image(0x400000);
  bad.tiled = true;
  OverlayCheck why = OverlayCheck::Ok;
  CHECK(ok.put_image(bad, active_pipe(), &flip, &why) == DisplayStatus::InvalidArgument && why == OverlayCheck::Tiled && flip.count == 0);
  CHECK(!ok.on());
}

int main() {
  test_pure_parts();
  test_computed_filters();
  test_checks();
  test_i915gm_sequence();
  test_i965_planar_and_fitter();
  test_computed_in_image();
  test_i830_and_failures();
  if (g_failed) {
    printf("IntelDisplayLegacyOverlayTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyOverlayTest: all passed\n");
  return 0;
}
