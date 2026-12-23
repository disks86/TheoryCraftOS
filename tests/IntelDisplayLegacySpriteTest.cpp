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

// Sprite planes (DisplayLegacy.md section 5.3, alignment of section 9, sprite colour of 5.6) against a register model. Every expected
// value is worked out by hand in the comment beside it.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySprite.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::make_chip;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static Sprite sprite_of(uint8_t pipe, SpriteFormat format, uint32_t stride, uint16_t w, uint16_t h, uint32_t surface) {
  Sprite s;
  s.pipe = pipe;
  s.format = format;
  s.stride = stride;
  s.src_w = s.dst_w = w;
  s.src_h = s.dst_h = h;
  s.pipe_w = 1920;
  s.pipe_h = 1080;
  s.surface = surface;
  return s;
}

static SpriteCheck check_on(Platform platform, const Sprite& s) { return check_sprite(make_chip(platform), s); }

static void test_families_and_limits() {
  CHECK(sprite_family(Platform::I965GM) == SpriteFamily::None && sprite_family(Platform::Pineview) == SpriteFamily::None);
  CHECK(sprite_family(Platform::G45) == SpriteFamily::G4x && sprite_family(Platform::GM45) == SpriteFamily::G4x);
  CHECK(sprite_family(Platform::Ironlake) == SpriteFamily::Ironlake && sprite_family(Platform::SandyBridge) == SpriteFamily::Ironlake);
  CHECK(sprite_family(Platform::IvyBridge) == SpriteFamily::IvyBridge && sprite_family(Platform::Broadwell) == SpriteFamily::IvyBridge);
  CHECK(sprite_family(Platform::Valleyview) == SpriteFamily::Valleyview && sprite_family(Platform::Cherryview) == SpriteFamily::Valleyview);

  // Formats per platform group.
  CHECK(sprite_format_supported(Platform::G45, 0, SpriteFormat::Xrgb8888) && sprite_format_supported(Platform::G45, 0, SpriteFormat::Vyuy));
  CHECK(!sprite_format_supported(Platform::G45, 0, SpriteFormat::Xbgr8888));
  CHECK(!sprite_format_supported(Platform::Ironlake, 0, SpriteFormat::Xrgb2101010));
  CHECK(sprite_format_supported(Platform::SandyBridge, 0, SpriteFormat::Xbgr16161616F));
  CHECK(sprite_format_supported(Platform::Broadwell, 2, SpriteFormat::Xbgr2101010));
  CHECK(!sprite_format_supported(Platform::Haswell, 0, SpriteFormat::C8));
  CHECK(sprite_format_supported(Platform::Valleyview, 0, SpriteFormat::C8) && sprite_format_supported(Platform::Valleyview, 1, SpriteFormat::Abgr2101010));
  CHECK(!sprite_format_supported(Platform::Valleyview, 1, SpriteFormat::Xrgb2101010));
  CHECK(!sprite_format_supported(Platform::Cherryview, 0, SpriteFormat::Argb2101010));
  CHECK(sprite_format_supported(Platform::Cherryview, 1, SpriteFormat::Argb2101010));
  CHECK(!sprite_format_supported(Platform::Cherryview, 1, SpriteFormat::Xrgb16161616F));
  CHECK(!sprite_format_supported(Platform::I945G, 0, SpriteFormat::Xrgb8888));
  CHECK(sprite_bytes_per_pixel(SpriteFormat::Yuyv) == 2 && sprite_bytes_per_pixel(SpriteFormat::C8) == 1 &&
        sprite_bytes_per_pixel(SpriteFormat::Xrgb16161616F) == 8);
  CHECK(sprite_format_is_yuv(SpriteFormat::Uyvy) && !sprite_format_is_yuv(SpriteFormat::Rgb565));

  // Strides: X-tiled min(4096 * cpp, 16 KiB); linear 16 KiB (32 KiB on VLV/CHV); HSW/BDW min(8192 * cpp, 16 KiB).
  CHECK(max_sprite_stride(Platform::G45, SpriteFormat::Yuyv, Tiling::X) == 8192);
  CHECK(max_sprite_stride(Platform::SandyBridge, SpriteFormat::Xrgb8888, Tiling::X) == 16384);
  CHECK(max_sprite_stride(Platform::IvyBridge, SpriteFormat::Xrgb8888, Tiling::Linear) == 16384);
  CHECK(max_sprite_stride(Platform::Haswell, SpriteFormat::Yuyv, Tiling::Linear) == 16384);
  CHECK(max_sprite_stride(Platform::Valleyview, SpriteFormat::C8, Tiling::X) == 4096);
  CHECK(max_sprite_stride(Platform::Cherryview, SpriteFormat::C8, Tiling::Linear) == 32768);
  CHECK(max_sprite_stride(Platform::I965G, SpriteFormat::Xrgb8888, Tiling::Linear) == 0);
  CHECK(sprite_surface_alignment(Platform::G45, true) == 4096 && sprite_surface_alignment(Platform::SandyBridge, true) == 128 * 1024 &&
        sprite_surface_alignment(Platform::Broadwell, false) == 4096);
}

static void test_g4x_yuv() {
  // G45 pipe B, YUYV 640x480 at (100, 50), BT.709: DVS block at 0x73180. DVSCNTR = enable | YUV422 (0) | order YUYV (0) | BT709 (bit 18)
  // | pipe gamma (bit 30) = 0xC0040000. The scaler is written 0 (unscaled). The G4x gamma follows the arming write, points 1..6 of the
  // uneven ramp ((1, 2, 4, 8, 16, 24) << 8) / 32 = 8, 16, 32, 64, 128, 192 from DVSGAMC_G4X(1, 0) = 0x731E0 + 5 * 4 downwards.
  Rig rig(Platform::G45);
  Sprite s = sprite_of(1, SpriteFormat::Yuyv, 1280, 640, 480, 0x200000);
  s.dst_x = 100;
  s.dst_y = 50;
  s.matrix = YuvMatrix::Bt709;
  CHECK(program_sprite(rig.io, s) == DisplayStatus::Ok);
  CHECK(same_writes(display_writes(rig.mmio), {{0x73188, 1280},
                                                {0x7318C, 0x00320064},
                                                {0x73190, 0x01DF027F},
                                                {0x73184, 0},
                                                {0x731A4, 0},
                                                {0x73204, 0},
                                                {0x73180, 0xC0040000},
                                                {0x7319C, 0x200000},
                                                {0x731F4, 0x080808},
                                                {0x731F0, 0x101010},
                                                {0x731EC, 0x202020},
                                                {0x731E8, 0x404040},
                                                {0x731E4, 0x808080},
                                                {0x731E0, 0xC0C0C0}}));
  // Full range sets the range-correction disable (bit 27); RGB loads no sprite gamma.
  Rig rgb(Platform::G45);
  Sprite r = sprite_of(0, SpriteFormat::Xrgb8888, 2560, 640, 480, 0x10000);
  r.gamma = false;
  CHECK(program_sprite(rgb.io, r) == DisplayStatus::Ok);
  CHECK(display_writes(rgb.mmio).size() == 8 && rgb.mmio.peek(0x72180) == 0x84000000);
  Sprite f = sprite_of(0, SpriteFormat::Uyvy, 1280, 640, 480, 0x10000);
  f.range = YuvRange::Full;
  const Optional<SpriteRegisters> full = compute_sprite(make_chip(Platform::G45), f);
  CHECK(full && full->control == (0xC0000000u | 0x08000000u | 0x10000u) && full->gamma == SpriteGammaLoad::G4xLinear);
}

static void test_snb_scaled_rotated_keyed() {
  // Sandy Bridge pipe A, x8b8g8r8 X-tiled 960x540 upscaled to 1920x1080, rotated, through the pipe CSC, destination key.
  // Offsets name the last pixel (959, 539): DVSLINOFF 539 * 4096 + 959 * 4 = 0x21BEFC, DVSTILEOFF 0x021B03BF. DVSSCALE = enable |
  // 959 << 16 | 539 = 0x83BF021B. DVSCNTR = enable | RGBX888 (2 << 25) | xBGR order (20) | tiled (10) | rotate (15) | gamma (30) | CSC (24)
  // | trickle feed disable (14, Sandy Bridge) | destination key (2) = 0xC510C404.
  Rig rig(Platform::SandyBridge, Pch::CougarPoint);
  Sprite s = sprite_of(0, SpriteFormat::Xbgr8888, 4096, 960, 540, 0x400000);
  s.tiling = Tiling::X;
  s.dst_w = 1920;
  s.dst_h = 1080;
  s.rotate_180 = true;
  s.csc = true;
  s.key = SpriteKeyMode::Destination;
  s.key_min = 0x0000FF;
  s.key_mask = 0xFFFFFF;
  s.key_max = 0x0000FF;
  CHECK(program_sprite(rig.io, s) == DisplayStatus::Ok);
  CHECK(same_writes(display_writes(rig.mmio), {{0x72188, 4096},
                                                {0x7218C, 0},
                                                {0x72190, 0x0437077F},
                                                {0x72184, 0x21BEFC},
                                                {0x721A4, 0x021B03BF},
                                                {0x72204, 0x83BF021B},
                                                {0x72194, 0xFF},
                                                {0x72198, 0xFFFFFF},
                                                {0x721A0, 0xFF},
                                                {0x72180, 0xC510C404},
                                                {0x7219C, 0x400000}}));
  // Ironlake YUV: the 16-point ramp (i << 10) / 16 in all three 10-bit lanes, then DVSGAMCMAX_ILK 1024 three times.
  Rig ilk(Platform::Ironlake, Pch::IbexPeak);
  CHECK(program_sprite(ilk.io, sprite_of(1, SpriteFormat::Vyuy, 1280, 640, 480, 0)) == DisplayStatus::Ok);
  CHECK(ilk.mmio.peek(0x73180) == (0xC0000000u | 0x30000u));          // no trickle-feed bit on Ironlake; VYUY order 3
  CHECK(ilk.mmio.peek(0x73300) == 0 && ilk.mmio.peek(0x73304) == 0x04010040 && ilk.mmio.peek(0x7333C) == ((960u << 20) | (960u << 10) | 960u));
  CHECK(ilk.mmio.peek(0x73340) == 1024 && ilk.mmio.peek(0x73344) == 1024 && ilk.mmio.peek(0x73348) == 1024);
}

static void test_ivb_hsw_bdw() {
  // Ivy Bridge pipe C, fp16 256x256 linear: SPR block at 0x72280. SPRCTL = enable | RGBX161616 (3 << 25) | gamma | trickle feed disable,
  // without the plane-gamma disable (the fp16 boost ramp is loaded) = 0xC6004000. SPRSCALE (Ivy Bridge only) written 0.
  Rig rig(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(program_sprite(rig.io, sprite_of(2, SpriteFormat::Xrgb16161616F, 2048, 256, 256, 0x800000)) == DisplayStatus::Ok);
  const auto writes = display_writes(rig.mmio);
  CHECK(writes.size() == 8 + 16 + 6);
  CHECK(same_writes({writes.begin(), writes.begin() + 8}, {{0x72288, 2048},
                                                            {0x7228C, 0},
                                                            {0x72290, 0x00FF00FF},
                                                            {0x72284, 0},
                                                            {0x722A4, 0},
                                                            {0x72304, 0},
                                                            {0x72280, 0xC6004000},
                                                            {0x7229C, 0x800000}}));
  // Boost ramp: min(4 * i * 1024 / 16, 1023) = 0, 256, 512, 768, then 1023; SPRGAMC16 1024 and SPRGAMC17 3072 in each colour.
  CHECK(rig.mmio.peek(0x72400) == 0 && rig.mmio.peek(0x72404) == 0x10040100 && rig.mmio.peek(0x7240C) == ((768u << 20) | (768u << 10) | 768u));
  CHECK(rig.mmio.peek(0x72410) == 0x3FFFFFFF && rig.mmio.peek(0x7243C) == 0x3FFFFFFF);
  CHECK(rig.mmio.peek(0x72440) == 1024 && rig.mmio.peek(0x72448) == 1024 && rig.mmio.peek(0x7244C) == 3072 && rig.mmio.peek(0x72454) == 3072);

  // Haswell: SPROFFSET (y << 16 | x) instead of SPRLINOFF/SPRTILEOFF, no SPRSCALE, no trickle-feed bit, plane gamma disabled for 8888.
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  Sprite h = sprite_of(1, SpriteFormat::Xrgb8888, 8192, 800, 600, 0x1000000);
  h.src_x = 16;
  h.src_y = 4;
  h.rotate_180 = true;   // HSW/BDW hardware finds the last pixel: the offset stays (16, 4)
  CHECK(program_sprite(hsw.io, h) == DisplayStatus::Ok);
  CHECK(same_writes(display_writes(hsw.mmio), {{0x71288, 8192},
                                                {0x7128C, 0},
                                                {0x71290, 0x0257031F},
                                                {0x712A4, 0x00040010},
                                                {0x71280, 0xC4000000u | 0x2000u | 0x8000u},
                                                {0x7129C, 0x1000000}}));
  // Broadwell fp16: no boost (the quarter-amplitude erratum is Ivy Bridge and Haswell only).
  const Optional<SpriteRegisters> bdw = compute_sprite(make_chip(Platform::Broadwell), sprite_of(0, SpriteFormat::Xbgr16161616F, 2048, 256, 256, 0));
  CHECK(bdw && bdw->gamma == SpriteGammaLoad::None && bdw->control == (0xC6000000u | 0x100000u | 0x2000u) && !bdw->has_scaler);
  const Optional<SpriteRegisters> hsw16 = compute_sprite(make_chip(Platform::Haswell), sprite_of(0, SpriteFormat::Xrgb16161616F, 2048, 256, 256, 0));
  CHECK(hsw16 && hsw16->gamma == SpriteGammaLoad::IvbFp16Boost && (hsw16->control & 0x2000u) == 0);

  // Scaling: Ivy Bridge down to 2x, Haswell/Broadwell not at all.
  Sprite down = sprite_of(0, SpriteFormat::Xrgb8888, 4096, 1000, 500, 0);
  down.dst_w = 500;
  down.dst_h = 250;
  CHECK(check_on(Platform::IvyBridge, down) == SpriteCheck::Ok);
  down.dst_w = 499;
  CHECK(check_on(Platform::IvyBridge, down) == SpriteCheck::ScaleOutOfRange);
  CHECK(check_on(Platform::Haswell, down) == SpriteCheck::ScalingUnsupported);
  CHECK(check_on(Platform::Broadwell, down) == SpriteCheck::ScalingUnsupported);
}

static void test_vlv_chv() {
  // Cherryview pipe B sprite 1 (instance 3: SPCNTR 0x1F2480), UYVY 320x240 at (10, 20), mirrored, limited-range BT.601.
  // Mirror: x = 319, SPLINOFF 319 * 2 = 638, SPTILEOFF 319. SPCNTR = enable | YUV422 | UYVY (1 << 16) | mirror (8) | gamma = 0xC0010100.
  // SPCONSTALPHA 0, the pipe B sprite 1 CSC (0x1EE900..0x1EE934, 14 registers) before SPCNTR, SPCLRC0/1 after SPSURF (limited range:
  // contrast 75 << 18 | brightness -19 = 0x012C00ED, cosine 146), then SPGAMC from 0x1F24F4 downwards.
  Rig rig(Platform::Cherryview);
  Sprite s = sprite_of(1, SpriteFormat::Uyvy, 640, 320, 240, 0x30000);
  s.sprite = 1;
  s.dst_x = 10;
  s.dst_y = 20;
  s.reflect_x = true;
  CHECK(program_sprite(rig.io, s) == DisplayStatus::Ok);
  const auto writes = display_writes(rig.mmio);
  CHECK(writes.size() == 6 + 14 + 2 + 2 + 6);
  CHECK(same_writes({writes.begin(), writes.begin() + 6},
                    {{0x1F2488, 640}, {0x1F248C, 0x0014000A}, {0x1F2490, 0x00EF013F}, {0x1F2484, 638}, {0x1F24A4, 319}, {0x1F24A8, 0}}));
  CHECK(writes[6].offset == 0x1EE900 && writes[19].offset == 0x1EE934);
  CHECK(same_writes({writes.begin() + 20, writes.begin() + 24},
                    {{0x1F2480, 0xC0010100}, {0x1F249C, 0x30000}, {0x1F24D0, 0x012C00ED}, {0x1F24D4, 146}}));
  CHECK(writes[24].offset == 0x1F24F4 && writes[24].value == 0x080808 && writes[29].offset == 0x1F24E0 && writes[29].value == 0xC0C0C0);

  // Valleyview pipe A sprite 0 (instance 0), x8b8g8r8 with a source key: SP_FORMAT_RGBX8888 (0xE << 26), source key (22); RGB: neutral
  // colour controls (contrast 64 << 18, cosine 128), no CSC, no sprite gamma.
  Rig vlv(Platform::Valleyview);
  Sprite k = sprite_of(0, SpriteFormat::Xbgr8888, 4096, 1024, 768, 0x50000);
  k.key = SpriteKeyMode::Source;
  k.key_min = 0x101010;
  k.key_mask = 0x7;
  k.key_max = 0x202020;
  CHECK(program_sprite(vlv.io, k) == DisplayStatus::Ok);
  CHECK(same_writes(display_writes(vlv.mmio), {{0x1F2188, 4096},
                                                {0x1F218C, 0},
                                                {0x1F2190, 0x02FF03FF},
                                                {0x1F2184, 0},
                                                {0x1F21A4, 0},
                                                {0x1F21A8, 0},
                                                {0x1F2194, 0x101010},
                                                {0x1F2198, 0x7},
                                                {0x1F21A0, 0x202020},
                                                {0x1F2180, 0xF8400000u | 0x40000000u},
                                                {0x1F219C, 0x50000},
                                                {0x1F21D0, 64u << 18},
                                                {0x1F21D4, 128}}));
  CHECK(compute_sprite(make_chip(Platform::Valleyview), sprite_of(1, SpriteFormat::C8, 1024, 1024, 768, 0))->control ==
        (0xC0000000u | (2u << 26)));

  // Refusals of VLV/CHV.
  Sprite dk = k;
  dk.key = SpriteKeyMode::Destination;
  CHECK(check_on(Platform::Valleyview, dk) == SpriteCheck::KeyUnsupported);
  Sprite c = k;
  c.csc = true;
  CHECK(check_on(Platform::Cherryview, c) == SpriteCheck::CscUnsupported);
  Sprite m = k;
  m.reflect_x = true;
  CHECK(check_on(Platform::Valleyview, m) == SpriteCheck::RotationUnsupported);   // mirror: Cherryview pipe B only
  m.pipe = 1;
  m.rotate_180 = true;
  CHECK(check_on(Platform::Cherryview, m) == SpriteCheck::RotationUnsupported);   // not with the rotation
  Sprite scaled = k;
  scaled.dst_w = 512;
  CHECK(check_on(Platform::Valleyview, scaled) == SpriteCheck::ScalingUnsupported);
  Sprite third = k;
  third.sprite = 2;
  CHECK(check_on(Platform::Cherryview, third) == SpriteCheck::NoSuchSprite);
  Sprite pipe_c = k;
  pipe_c.pipe = 2;
  CHECK(check_on(Platform::Valleyview, pipe_c) == SpriteCheck::NoSuchSprite);
  CHECK(check_on(Platform::Cherryview, pipe_c) == SpriteCheck::Ok);
}

static void test_refusals() {
  Sprite base = sprite_of(0, SpriteFormat::Xrgb8888, 4096, 640, 480, 0x100000);
  {  // no sprites before G4x: WrongPlatform and nothing written
    Rig rig(Platform::I965GM, Pch::None, true);
    SpriteCheck why = SpriteCheck::Ok;
    CHECK(program_sprite(rig.io, base, &why) == DisplayStatus::WrongPlatform && why == SpriteCheck::NoSprites);
    CHECK(rig.mmio.writes().empty());
    CHECK(disable_sprite(rig.io, 0) == DisplayStatus::WrongPlatform);
  }
  {  // a refused state writes nothing and reports the reason
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    Sprite s = base;
    s.pipe = 2;
    SpriteCheck why = SpriteCheck::Ok;
    CHECK(program_sprite(rig.io, s, &why) == DisplayStatus::InvalidArgument && why == SpriteCheck::NoSuchSprite);
    CHECK(rig.mmio.writes().empty());
    CHECK(disable_sprite(rig.io, 2) == DisplayStatus::InvalidArgument && disable_sprite(rig.io, 0, 1) == DisplayStatus::InvalidArgument);
    CHECK(rig.mmio.writes().empty());
  }
  Sprite s = base;
  s.sprite = 1;
  CHECK(check_on(Platform::IvyBridge, s) == SpriteCheck::NoSuchSprite);
  s = base;
  s.format = SpriteFormat::Xbgr8888;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::FormatUnsupported);
  s = base;
  s.dst_w = 0;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::EmptySprite);
  s = base;
  s.dst_x = 1300;   // 1300 + 640 > 1920
  CHECK(check_on(Platform::G45, s) == SpriteCheck::OutsidePipe);
  s.dst_x = -1;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::OutsidePipe);
  s = base;
  s.stride = 16448;   // > 16 KiB linear
  CHECK(check_on(Platform::G45, s) == SpriteCheck::StrideTooLarge);
  CHECK(check_on(Platform::Valleyview, s) == SpriteCheck::Ok);   // 32 KiB there
  s.stride = 4100;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::StrideMisaligned);
  s.stride = 2624;
  s.tiling = Tiling::X;   // X-tiled: a multiple of 512
  CHECK(check_on(Platform::G45, s) == SpriteCheck::StrideMisaligned);
  s = base;
  s.stride = 2048;   // 512 pixels < 640
  CHECK(check_on(Platform::G45, s) == SpriteCheck::StrideTooSmall);
  s = base;
  s.surface = 0x101800;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::SurfaceMisaligned);
  s.surface = 0x101000;
  s.vtd = true;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::Ok);                        // the IOMMU rule starts at Sandy Bridge
  CHECK(check_on(Platform::SandyBridge, s) == SpriteCheck::SurfaceMisaligned);  // 128 KiB
  s = sprite_of(0, SpriteFormat::Yuyv, 2048, 640, 480, 0);
  s.src_x = 3;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::OddYuvPosition);
  s.src_x = 2;
  s.src_w = s.dst_w = 639;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::OddYuvPosition);
  s = base;
  s.tiling = Tiling::X;
  s.src_y = 4000;
  s.src_h = s.dst_h = 200;
  s.pipe_h = 2000;
  CHECK(check_on(Platform::SandyBridge, s) == SpriteCheck::OffsetTooLarge);   // last y 4199 > 4095
  s = base;
  s.surface = 0xFFF00000;   // + 479 * 4096 runs past 4 GiB
  CHECK(check_on(Platform::G45, s) == SpriteCheck::OffsetTooLarge);
  s = base;
  s.rotate_180 = true;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::Ok);
  s.reflect_x = true;
  s.rotate_180 = false;
  CHECK(check_on(Platform::IvyBridge, s) == SpriteCheck::RotationUnsupported);
  s = base;
  s.csc = true;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::CscUnsupported);   // G4x has no pipe CSC
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::Ok);
}

static void test_scaling_limits() {
  // G4x/Ironlake/Sandy Bridge: downscale to 16x, any upscale; the scaled source 3..2048 (interlaced: 6.. and even), fetch and stride at
  // most 4096 bytes; fp16 never scales.
  Sprite s = sprite_of(0, SpriteFormat::Xrgb8888, 4096, 960, 480, 0);
  s.dst_w = 60;
  s.dst_h = 30;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::Ok);
  s.dst_w = 59;
  CHECK(check_on(Platform::G45, s) == SpriteCheck::ScaleOutOfRange);
  s = sprite_of(0, SpriteFormat::Xrgb8888, 4096, 2, 100, 0);
  s.dst_w = 200;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::ScaledSourceSize);
  s = sprite_of(0, SpriteFormat::Xrgb8888, 4096, 100, 5, 0);
  s.dst_h = 10;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::Ok);
  s.interlaced = true;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::ScaledSourceSize);
  s.src_h = 7;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::ScaledSourceSize);   // odd
  s.src_h = 8;
  CHECK(check_on(Platform::Ironlake, s) == SpriteCheck::Ok);
  // Fetch: (src_x * cpp & 63) + src_w * cpp; with the stride check it never exceeds the stride, so the stride limit of 4096 decides.
  s = sprite_of(0, SpriteFormat::Xrgb8888, 8192, 1020, 100, 0);
  s.dst_w = 1000;
  CHECK(check_on(Platform::SandyBridge, s) == SpriteCheck::ScaledFetchTooWide);   // stride 8192 > 4096
  s.stride = 4096;
  s.src_x = 4;   // (16 & 63) + 4080 = 4096
  CHECK(check_on(Platform::SandyBridge, s) == SpriteCheck::Ok);
  s = sprite_of(0, SpriteFormat::Xrgb16161616F, 4096, 256, 256, 0);
  s.dst_w = 512;
  CHECK(check_on(Platform::SandyBridge, s) == SpriteCheck::ScalingUnsupported);
  // The same size is not scaling: the DVS scaler is written 0.
  const Optional<SpriteRegisters> r = compute_sprite(make_chip(Platform::G45), sprite_of(0, SpriteFormat::Xrgb8888, 4096, 100, 100, 0));
  CHECK(r && r->has_scaler && r->scale == 0);
}

static void test_disable_and_ramps() {
  {  // Sandy Bridge pipe B: DVSCNTR 0, DVSSCALE 0, DVSSURF 0.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    CHECK(disable_sprite(rig.io, 1) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x73180, 0}, {0x73204, 0}, {0x7319C, 0}}));
  }
  {  // Ivy Bridge also clears SPRSCALE; Broadwell has none.
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(disable_sprite(ivb.io, 2) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(ivb.mmio), {{0x72280, 0}, {0x72304, 0}, {0x7229C, 0}}));
    Rig bdw(Platform::Broadwell, Pch::LynxPointH);
    CHECK(disable_sprite(bdw.io, 0) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(bdw.mmio), {{0x70280, 0}, {0x7029C, 0}}));
  }
  {  // Valleyview pipe A sprite 1: instance 1.
    Rig rig(Platform::Valleyview);
    CHECK(disable_sprite(rig.io, 0, 1) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1F2280, 0}, {0x1F229C, 0}}));
  }
  const SpriteGammaRamp none = sprite_gamma_ramp(SpriteGammaLoad::None);
  CHECK(none.count == 0);
  const SpriteGammaRamp ilk = sprite_gamma_ramp(SpriteGammaLoad::IronlakeLinear);
  CHECK(ilk.count == 16 && ilk.entries[15] == ((960u << 20) | (960u << 10) | 960u) && ilk.max_16 == 1024 && ilk.max_17 == 0);
  const SpriteGammaRamp vlv = sprite_gamma_ramp(SpriteGammaLoad::VlvLinear);
  CHECK(vlv.count == 6 && vlv.entries[0] == 0x080808 && vlv.entries[5] == 0xC0C0C0);
  for (uint32_t c = 0; c <= static_cast<uint32_t>(SpriteCheck::CscUnsupported); ++c) {
    CHECK(sprite_check_name(static_cast<SpriteCheck>(c))[0] != 'u');
  }
}

int main() {
  test_families_and_limits();
  test_g4x_yuv();
  test_snb_scaled_rotated_keyed();
  test_ivb_hsw_bdw();
  test_vlv_chv();
  test_refusals();
  test_scaling_limits();
  test_disable_and_ramps();
  if (g_failed) {
    printf("IntelDisplayLegacySpriteTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacySpriteTest: all passed\n");
  return 0;
}
