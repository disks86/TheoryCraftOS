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

// The formats and the source pipes (DisplayMdpDpu.md 5.6, 5.6.1, 5.6.3, 9.2, 15.2, Formats companion) against hand-computed values
// and a register model: SRC_FORMAT / UNPACK_PATTERN per format (rotation swap included), UBWC_STATIC_CTRL per encoder version, the
// linear checks and the UBWC plane layout, the register sequences of a solo pipe and of each multirect rectangle (DPU 4 and the
// separate REC1 UBWC registers of DPU 8), the multirect rules, zero pixel extension, and QoS / CDP.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplaySspp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static void test_format_table() {
  CHECK(kFormatIdCount == 47);   // every name of the companion
  const PixelFormat* argb = find_format(FormatId::Argb8888, false);
  CHECK(argb != nullptr && argb->alpha && argb->bytes_per_pixel == 4 && argb->planes == 1 && !argb->ubwc());
  CHECK(encode_src_format(*argb, false) == 0x000237ffu && encode_unpack_pattern(*argb) == 0x03020001u);
  const PixelFormat* xrgb = find_format(FormatId::Xrgb8888, false);
  CHECK(encode_src_format(*xrgb, false) == 0x000236ffu);   // no SRCC3_EN without alpha
  const PixelFormat* nv12 = find_format(FormatId::Nv12, false);
  CHECK(nv12 != nullptr && nv12->yuv() && encode_src_format(*nv12, false) == 0x0192923fu && encode_unpack_pattern(*nv12) == 0x00000201u);
  const PixelFormat* uyvy = find_format(FormatId::Uyvy, false);
  CHECK(encode_src_format(*uyvy, false) == 0x0082b23fu && encode_unpack_pattern(*uyvy) == 0x00020001u);
  CHECK(((encode_src_format(*uyvy, true) >> 23) & 7) == 2 && (encode_src_format(*uyvy, true) & (1u << 11)) != 0);
  CHECK(((encode_src_format(*nv12, true) >> 23) & 7) == 3);   // 4:2:0 is not swapped
  const PixelFormat* p010 = find_format(FormatId::P010, false);
  CHECK(p010->dx() && (encode_src_format(*p010, false) & (1u << 18)) && (encode_src_format(*p010, false) & (1u << 14)) && !(encode_src_format(*p010, false) & (1u << 17)));
  const PixelFormat* rgb565 = find_format(FormatId::Rgb565, false);
  CHECK(encode_src_format(*rgb565, false) == (2u | 1u << 2 | 1u << 4 | 1u << 9 | 2u << 12 | 1u << 17));
  const PixelFormat* ubwc = find_format(FormatId::Argb8888, true);
  CHECK(ubwc != nullptr && ubwc->ubwc() && ubwc->tile_height == 4 && encode_src_format(*ubwc, false) == 0x800237ffu);
  CHECK(encode_unpack_pattern(*ubwc) == 0x03010002u);
  CHECK(find_format(FormatId::Nv12, true)->tile_height == 8 && find_format(FormatId::Yuv420, true) == nullptr);
  CHECK(encode_fetch_config(15) == (0x87u | 2u << 18));
}

static void test_ubwc_static() {
  const PixelFormat& argb = *find_format(FormatId::Argb8888, true);
  const PixelFormat& xrgb = *find_format(FormatId::Xrgb8888, true);
  const PixelFormat& ab30 = *find_format(FormatId::Abgr2101010, true);
  const PixelFormat& nv12 = *find_format(FormatId::Nv12, true);
  uint32_t v;
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k1p0, 7, 15, &v) == BlockError::None && v == 0x80000121u);
  CHECK(encode_ubwc_static_ctrl(xrgb, ubwc::k1p0, 7, 14, &v) == BlockError::None && v == 0x00000111u);
  CHECK(encode_ubwc_static_ctrl(xrgb, ubwc::k2p0, 6, 15, &v) == BlockError::None && v == 0x26u);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k2p0, 6, 15, &v) == BlockError::None && v == 0x80000026u);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k3p0, 6, 15, &v) == BlockError::None && v == 0x40000026u);
  CHECK(encode_ubwc_static_ctrl(nv12, ubwc::k3p1, 4, 16, &v) == BlockError::None && v == 0x40000034u);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k4p0, 6, 15, &v) == BlockError::None && v == 0x40000000u);
  CHECK(encode_ubwc_static_ctrl(nv12, ubwc::k4p3, 6, 15, &v) == BlockError::None && v == 0);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k5p0, 6, 15, &v) == BlockError::None && v == 0xc0000000u);
  CHECK(encode_ubwc_static_ctrl(ab30, ubwc::k6p0, 6, 15, &v) == BlockError::None && v == 0x40000000u);
  CHECK(encode_ubwc_static_ctrl(nv12, ubwc::k5p0, 6, 15, &v) == BlockError::None && v == 0);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k7p0, 6, 15, &v) == BlockError::None && v == 0x40000000u);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::kNone, 6, 15, &v) == BlockError::BadArgument && v == 0);
  CHECK(encode_ubwc_static_ctrl(argb, ubwc::k4p0, 6, 12, &v) == BlockError::BadArgument);
  CHECK(encode_ubwc_static_ctrl(*find_format(FormatId::Argb8888, false), ubwc::k4p0, 6, 15, &v) == BlockError::BadArgument);
}

static void test_layout() {
  SurfaceLayout l;
  SurfaceBuffer b{};
  // Linear interleaved.
  b.address[0] = 0x10000000, b.pitch[0] = 7680;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 1920, 1080, b, &l) == BlockError::None);
  CHECK(l.plane_address[0] == 0x10000000 && l.pitch[0] == 7680 && l.ystride0() == 7680 && l.ystride1() == 0 && l.plane_address[1] == 0);
  b.pitch[0] = 7676;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 1920, 1080, b, &l) == BlockError::BadArgument);
  b.pitch[0] = 0x10000;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 1920, 1080, b, &l) == BlockError::BadArgument);
  b.pitch[0] = 7680, b.address[0] = 0x100000000ull;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 1920, 1080, b, &l) == BlockError::BadArgument);
  b.address[0] = 0x1000;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 0x4000, 10, b, &l) == BlockError::BadArgument);
  CHECK(layout_surface(*find_format(FormatId::Argb8888, false), 1920, 0, b, &l) == BlockError::BadArgument);
  // Linear NV12 and planar YUV420.
  const PixelFormat& nv12 = *find_format(FormatId::Nv12, false);
  b = SurfaceBuffer{{0x1000, 0x2000, 0, 0}, {1920, 1920, 0, 0}};
  CHECK(layout_surface(nv12, 1920, 1080, b, &l) == BlockError::None && l.ystride0() == (1920u | 1920u << 16) && l.plane_address[1] == 0x2000);
  b.pitch[1] = 1919;
  CHECK(layout_surface(nv12, 1920, 1080, b, &l) == BlockError::BadArgument);
  b.pitch[1] = 1920;
  CHECK(layout_surface(nv12, 1921, 1080, b, &l) == BlockError::BadArgument && layout_surface(nv12, 1920, 1081, b, &l) == BlockError::BadArgument);
  const PixelFormat& yuv420 = *find_format(FormatId::Yuv420, false);
  b = SurfaceBuffer{{0x1000, 0x2000, 0x3000, 0}, {1920, 960, 960, 0}};
  CHECK(layout_surface(yuv420, 1920, 1080, b, &l) == BlockError::None && l.ystride1() == 960 && l.plane_address[2] == 0x3000);
  b.pitch[2] = 959;
  CHECK(layout_surface(yuv420, 1920, 1080, b, &l) == BlockError::BadArgument);
  const PixelFormat& p010 = *find_format(FormatId::P010, false);
  b = SurfaceBuffer{{0x1000, 0x2000, 0, 0}, {3840, 3840, 0, 0}};
  CHECK(layout_surface(p010, 1920, 1080, b, &l) == BlockError::None);
  b.pitch[0] = 3839;
  CHECK(layout_surface(p010, 1920, 1080, b, &l) == BlockError::BadArgument);

  // UBWC RGB 1920x1080 (worked from 9.2).
  b = SurfaceBuffer{{0x20000000, 0, 0, 0}, {0, 0, 0, 0}};
  CHECK(layout_surface(*find_format(FormatId::Argb8888, true), 1920, 1080, b, &l) == BlockError::None);
  CHECK(l.pitch[0] == 7680 && l.plane_size[0] == 8355840 && l.pitch[2] == 128 && l.plane_size[2] == 36864);
  CHECK(l.plane_address[2] == 0x20000000 && l.plane_address[0] == 0x20000000 + 36864 && l.plane_address[1] == 0 && l.plane_address[3] == 0);
  CHECK(l.total_size == 8355840ull + 36864ull && l.ystride0() == 7680 && l.ystride1() == 128);
  // UBWC NV12.
  CHECK(layout_surface(*find_format(FormatId::Nv12, true), 1920, 1080, b, &l) == BlockError::None);
  CHECK(l.pitch[0] == 1920 && l.plane_size[0] == 2088960 && l.pitch[1] == 1920 && l.plane_size[1] == 1044480);
  CHECK(l.pitch[2] == 64 && l.plane_size[2] == 12288 && l.pitch[3] == 64 && l.plane_size[3] == 8192);
  CHECK(l.plane_address[2] == 0x20000000 && l.plane_address[0] == 0x20000000 + 12288 && l.plane_address[3] == 0x20000000 + 2101248 &&
        l.plane_address[1] == 0x20000000 + 2109440 && l.total_size == 3153920);
  // UBWC P010.
  CHECK(layout_surface(*find_format(FormatId::P010, true), 1920, 1080, b, &l) == BlockError::None);
  CHECK(l.pitch[0] == 3840 && l.plane_size[0] == 4177920 && l.plane_size[1] == 2088960 && l.plane_size[2] == 20480 && l.plane_size[3] == 12288);
  // A buffer that would cross 4 GiB.
  b.address[0] = 0xffff0000ull;
  CHECK(layout_surface(*find_format(FormatId::Argb8888, true), 1920, 1080, b, &l) == BlockError::BadArgument);
}

static void test_sspp_registers() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& dma0 = *c.find_sspp(SsppId::Dma0);
  const uint32_t p = dma0.base;
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(p + 0x38).reset_value(0x00006006u);   // FLIP bits set and bits outside the managed set
  Sspp sspp(mdp, c, dma0);
  SsppFormatSetup setup;
  setup.format = find_format(FormatId::Argb8888, true);
  const SsppUbwc ubwc{ubwc::k3p0, 6, 15};
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, ubwc) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x30, 0x800237ffu}, {p + 0x34, 0x03010002u}, {p + 0x38, 0x80000007u},
                           {p + 0x48, 0x80087u}, {p + 0x44, 0x40000026u}, {p + 0x138, 0x80000000u}}));
  CHECK(mdp.peek(p + 0x38) == 0x80000007u);   // BWC | PE_OVERRIDE set, both flips cleared, bits 1 and 2 kept
  // Linear, flipped, solid fill: no FETCH_CONFIG or UBWC_STATIC, the error status still cleared.
  mdp.clear_log();
  setup = SsppFormatSetup{};
  setup.format = find_format(FormatId::Xrgb8888, false);
  setup.flip_lr = true, setup.flip_ud = true, setup.solid_fill = true, setup.constant_color = 0xff102030u;
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, ubwc) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x30, 0x000236ffu | 1u << 22}, {p + 0x34, 0x03020001u}, {p + 0x38, 0x80006006u}, {p + 0x3c, 0xff102030u}, {p + 0x138, 0x80000000u}}));
  // YUV on a DMA pipe (no CSC), a UBWC format without UBWC.
  setup = SsppFormatSetup{};
  setup.format = find_format(FormatId::Nv12, false);
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, ubwc) == BlockError::BadArgument);
  setup.format = find_format(FormatId::Argb8888, true);
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, SsppUbwc{ubwc::kNone, 0, 15}) == BlockError::BadArgument);
  setup.format = nullptr;
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, ubwc) == BlockError::BadArgument);

  // Rect 1 on DPU 4: REC1 copies, shared UBWC registers.
  mdp.clear_log();
  setup.format = find_format(FormatId::Argb8888, true);
  CHECK(sspp.set_format(SsppRectIndex::Rect1, setup, ubwc) == BlockError::None);
  CHECK(mdp.writes_to(p + 0x174).size() == 1 && mdp.writes_to(p + 0x178).size() == 1 && mdp.writes_to(p + 0x17c).size() == 1);
  CHECK(mdp.writes_to(p + 0x44).size() == 1 && mdp.writes_to(p + 0x138).size() == 1 && mdp.writes_to(p + 0x1c0).empty());
  // Rect 1 on DPU 8: its own UBWC registers.
  const Catalog& c8 = *find_catalog(8, 0);
  const SsppConfig* smart = nullptr;
  for (const SsppConfig& pipe : c8.sspp)
    if ((pipe.features & feature::kSsppSmartDmaV2) && pipe.type == SsppType::Dma && smart == nullptr) smart = &pipe;
  CHECK(smart != nullptr);
  RegisterModel mdp8("mdp", kMdpLength);
  Sspp sspp8(mdp8, c8, *smart);
  CHECK(sspp8.set_format(SsppRectIndex::Rect1, setup, ubwc) == BlockError::None);
  CHECK(mdp8.writes_to(smart->base + 0x1c0).size() == 1 && mdp8.writes_to(smart->base + 0x1c8) == std::vector<uint64_t>{0x80000000u});
  CHECK(mdp8.writes_to(smart->base + 0x44).empty());

  // Rectangles.
  mdp.clear_log();
  CHECK(sspp.set_rect(SsppRectIndex::Solo, {16, 32, 1920, 1080, 100, 200, 1920, 1080}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x0, 1080u << 16 | 1920u}, {p + 0x8, 32u << 16 | 16u}, {p + 0xc, 1080u << 16 | 1920u}, {p + 0x10, 200u << 16 | 100u}}));
  mdp.clear_log();
  CHECK(sspp.set_rect(SsppRectIndex::Rect1, {0, 0, 640, 480, 1280, 0, 640, 480}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x16c, 480u << 16 | 640u}, {p + 0x168, 0}, {p + 0x160, 480u << 16 | 640u}, {p + 0x164, 1280}}));
  CHECK(sspp.set_rect(SsppRectIndex::Solo, {0, 0, 1920, 1080, 0, 0, 960, 540}) == BlockError::BadArgument);   // DMA cannot scale
  CHECK(sspp.set_rect(SsppRectIndex::Solo, {0, 0, 2561, 10, 0, 0, 2561, 10}) == BlockError::BadArgument);    // above max_linewidth
  CHECK(sspp.set_rect(SsppRectIndex::Solo, {0, 0, 0, 10, 0, 0, 0, 10}) == BlockError::BadArgument);
  Sspp vig(mdp, c, *c.find_sspp(SsppId::Vig0));
  CHECK(vig.set_rect(SsppRectIndex::Solo, {0, 0, 1920, 1080, 0, 0, 960, 540}) == BlockError::None);

  // Addresses: solo, then rect 0 / rect 1 halves.
  SurfaceLayout layout{};
  layout.plane_address[0] = 0x1000, layout.plane_address[1] = 0x2000, layout.plane_address[2] = 0x3000, layout.plane_address[3] = 0x4000;
  layout.pitch[0] = 7680, layout.pitch[1] = 64, layout.pitch[2] = 128, layout.pitch[3] = 32;
  mdp.clear_log();
  CHECK(sspp.set_addresses(SsppRectIndex::Solo, layout) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x14, 0x1000}, {p + 0x18, 0x2000}, {p + 0x1c, 0x3000}, {p + 0x20, 0x4000}, {p + 0x24, 7680u | 64u << 16}, {p + 0x28, 128u | 32u << 16}}));
  mdp.poke(p + 0x24, 0), mdp.poke(p + 0x28, 0);
  CHECK(sspp.set_addresses(SsppRectIndex::Rect0, layout) == BlockError::None);
  SurfaceLayout other{};
  other.plane_address[0] = 0x9000, other.plane_address[2] = 0x8000, other.pitch[0] = 2560, other.pitch[2] = 64;
  CHECK(sspp.set_addresses(SsppRectIndex::Rect1, other) == BlockError::None);
  CHECK(mdp.peek(p + 0x14) == 0x1000 && mdp.peek(p + 0x1c) == 0x3000 && mdp.peek(p + 0x18) == 0x9000 && mdp.peek(p + 0x20) == 0x8000);
  CHECK(mdp.peek(p + 0x24) == (7680u | 2560u << 16) && mdp.peek(p + 0x28) == (128u | 64u << 16));

  // MULTIRECT_OPMODE.
  CHECK(sspp.set_multirect(SsppRectIndex::Solo, MultirectMode::None) == BlockError::None && mdp.peek(p + 0x170) == 0);
  CHECK(sspp.set_multirect(SsppRectIndex::Rect0, MultirectMode::Parallel) == BlockError::None && mdp.peek(p + 0x170) == 1);
  CHECK(sspp.set_multirect(SsppRectIndex::Rect1, MultirectMode::Parallel) == BlockError::None && mdp.peek(p + 0x170) == 3);
  CHECK(sspp.set_multirect(SsppRectIndex::Rect1, MultirectMode::TimeMultiplexed) == BlockError::None && mdp.peek(p + 0x170) == 7);
  CHECK(sspp.set_multirect(SsppRectIndex::Rect0, MultirectMode::None) == BlockError::BadArgument);
  CHECK(sspp.set_multirect(SsppRectIndex::Solo, MultirectMode::Parallel) == BlockError::BadArgument);
  // A pipe without SmartDMA has no rectangle 1 (MSM8998 DMA pipes).
  const Catalog& c3 = *find_catalog(3, 0);
  const SsppConfig* plain = nullptr;
  for (const SsppConfig& pipe : c3.sspp)
    if ((pipe.features & feature::kSsppSmartDmaV2) == 0 && plain == nullptr) plain = &pipe;
  CHECK(plain != nullptr);
  Sspp plain_sspp(mdp, c3, *plain);
  mdp.clear_log();
  CHECK(plain_sspp.set_rect(SsppRectIndex::Rect1, {0, 0, 10, 10, 0, 0, 10, 10}) == BlockError::Unsupported);
  CHECK(plain_sspp.set_multirect(SsppRectIndex::Solo, MultirectMode::None) == BlockError::None && mdp.write_count() == 0);
}

// DPU 13 (5.6.2): common block at the pipe base, REC0 at +0x1000, REC1 at +0x3000.
static void test_sspp_v13() {
  const Catalog& c13 = *find_catalog(13, 0);
  const SsppConfig& dma0 = *c13.find_sspp(SsppId::Dma0);
  CHECK(dma0.rec0_rec1);
  const uint32_t p = dma0.base, r0 = p + 0x1000, r1 = p + 0x3000;
  RegisterModel mdp("mdp", kMdpLength);
  Sspp sspp(mdp, c13, dma0);
  SsppFormatSetup setup;
  setup.format = find_format(FormatId::Argb8888, true);
  const SsppUbwc ubwc{ubwc::k4p0, 6, 16};
  CHECK(sspp.set_format(SsppRectIndex::Solo, setup, ubwc) == BlockError::None);
  // No FETCH_CONFIG in this layout; UBWC 4.0 RGB = BIT(30).
  CHECK(mdp.wrote_exactly({{r0 + 0x0, 0x800237ffu}, {r0 + 0x4, 0x03010002u}, {r0 + 0x8, 0x80000001u}, {r0 + 0x90, 0x40000000u}, {r0 + 0xd0, 0x80000000u}}));
  mdp.clear_log();
  setup.format = find_format(FormatId::Xrgb8888, false);
  setup.solid_fill = true, setup.constant_color = 0x11223344u;
  CHECK(sspp.set_format(SsppRectIndex::Rect1, setup, ubwc) == BlockError::None);
  CHECK(mdp.wrote_exactly({{r1 + 0x0, 0x000236ffu | 1u << 22}, {r1 + 0x4, 0x03020001u}, {r1 + 0x8, 0x80000000u}, {r1 + 0xc, 0x11223344u}, {r1 + 0xd0, 0x80000000u}}));

  mdp.clear_log();
  CHECK(sspp.set_rect(SsppRectIndex::Rect0, {1, 2, 640, 480, 3, 4, 640, 480}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{r0 + 0x14, 480u << 16 | 640u}, {r0 + 0x18, 2u << 16 | 1u}, {r0 + 0x1c, 480u << 16 | 640u}, {r0 + 0x20, 4u << 16 | 3u}}));
  mdp.clear_log();
  CHECK(sspp.set_rect(SsppRectIndex::Rect1, {0, 0, 640, 480, 640, 0, 640, 480}) == BlockError::None);
  CHECK(mdp.writes_to(r1 + 0x14).size() == 1 && mdp.writes_to(r1 + 0x20) == std::vector<uint64_t>{640});

  // Each rectangle has its own four addresses; strides pair planes 0/2 and 1/3.
  SurfaceLayout layout{};
  layout.plane_address[0] = 0x1000, layout.plane_address[1] = 0x2000, layout.plane_address[2] = 0x3000, layout.plane_address[3] = 0x4000;
  layout.pitch[0] = 7680, layout.pitch[1] = 64, layout.pitch[2] = 128, layout.pitch[3] = 32;
  mdp.clear_log();
  CHECK(sspp.set_addresses(SsppRectIndex::Rect1, layout) == BlockError::None);
  CHECK(mdp.wrote_exactly({{r1 + 0x4c, 0x1000}, {r1 + 0x50, 0x2000}, {r1 + 0x54, 0x3000}, {r1 + 0x58, 0x4000}, {r1 + 0x5c, 7680u | 128u << 16},
                           {r1 + 0x60, 64u | 32u << 16}}));
  mdp.clear_log();
  CHECK(sspp.set_addresses(SsppRectIndex::Solo, layout) == BlockError::None && mdp.writes_to(r0 + 0x4c).size() == 1 && mdp.writes_to(r1 + 0x4c).empty());

  // MULTI_REC_OP_MODE in the common block.
  CHECK(sspp.set_multirect(SsppRectIndex::Rect0, MultirectMode::Parallel) == BlockError::None && mdp.peek(p + 0x10) == 1);
  CHECK(sspp.set_multirect(SsppRectIndex::Rect1, MultirectMode::TimeMultiplexed) == BlockError::None && mdp.peek(p + 0x10) == 7);
  CHECK(sspp.set_multirect(SsppRectIndex::Solo, MultirectMode::None) == BlockError::None && mdp.peek(p + 0x10) == 0);

  // Pixel extension: C0 and the ODX pair, no REQ_PIXELS; the computed QSEED2 extension does not exist here.
  mdp.clear_log();
  CHECK(sspp.set_zero_pixel_extension(*find_format(FormatId::Argb8888, false), 1920, 1080) == BlockError::None);
  CHECK(mdp.wrote_exactly({{r0 + 0x24, 0}, {r0 + 0x28, 0}, {r0 + 0x40, 0}, {r0 + 0x44, 0}}));
  CHECK(sspp.set_pixel_extension(PixelExtension{}) == BlockError::Unsupported);

  // QoS: the common block, then the rectangle's CDP.
  const PixelFormat& argb = *find_format(FormatId::Argb8888, false);
  const PerfConfig& perf = *c13.perf;
  const uint32_t level = creq_fill_level(argb, 1920, false, c13.caps->pixel_ram_size);
  const uint64_t creq = select_creq_lut(perf.qos_lut[0], level);
  mdp.clear_log();
  CHECK(sspp.set_qos(SsppRectIndex::Rect1, argb, 1920, true, false) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x2c, perf.danger_lut[0]}, {p + 0x30, perf.safe_lut[0]}, {p + 0x34, static_cast<uint32_t>(creq)},
                           {p + 0x38, static_cast<uint32_t>(creq >> 32)}, {p + 0x28, 1}, {r1 + 0x78, 0x9}}));
  CHECK(mdp.violations().empty());

  // TOP's clock force for a DPU 13 pipe is CMN_CLK_CTRL at the pipe base.
  Top top(mdp, c13);
  const ClockForceLocation where = top.clock_force_location(ClockClientRef::for_sspp(SsppId::Dma0));
  CHECK(where.present && where.offset == p && where.bit == 0);
}

static void test_downstream_fill_level() {
  const PixelFormat& argb = *find_format(FormatId::Argb8888, false);
  const PixelFormat& argb_ubwc = *find_format(FormatId::Argb8888, true);
  const PixelFormat& nv12 = *find_format(FormatId::Nv12, false);
  const PixelFormat& nv16 = *find_format(FormatId::Nv16, false);
  // Interleaved: (ram - unused) * 2 / d with unused 6 * 128 and d = (1920 + 32) * 4.
  CHECK(downstream_fill_level(argb, 1920, false, false, 51200) == (51200u - 768u) * 2u / 7808u);
  // Flipped linear: a line of flip space; a flipped UBWC fetch costs nothing.
  CHECK(downstream_fill_level(argb, 1920, true, false, 51200) == (51200u - 768u - 7808u) * 2u / 7808u);
  CHECK(downstream_fill_level(argb_ubwc, 1920, true, false, 51200) == (51200u - 768u) * 2u / 7808u);
  // Parallel multirect: half the RAM.
  CHECK(downstream_fill_level(argb, 1920, false, true, 51200) == (25600u - 768u) * 2u / 7808u);
  // Pseudo-planar: 23 * 128 unused, 4:2:0 without the factor 2.
  CHECK(downstream_fill_level(nv12, 1920, false, false, 51200) == (25600u - 2944u) / 3904u);
  CHECK(downstream_fill_level(nv16, 1920, false, false, 51200) == (25600u - 2944u) * 2u / 3904u);
  // RAM smaller than what is taken: level 0, no wrap.
  CHECK(downstream_fill_level(argb, 4096, true, true, 4096) == 0);

  // Through set_qos: the downstream rule uses the widest rectangle.
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& dma0 = *c.find_sspp(SsppId::Dma0);
  RegisterModel mdp("mdp", kMdpLength);
  Sspp sspp(mdp, c, dma0);
  SsppQosRequest request;
  request.format = &argb;
  request.src_width = 640;
  request.widest_src_width = 1920;
  request.parallel_multirect = true;
  request.rule = FillLevelRule::Downstream;
  CHECK(sspp.set_qos(SsppRectIndex::Rect0, request) == BlockError::None);
  const uint64_t expect = select_creq_lut(c.perf->qos_lut[0], downstream_fill_level(argb, 1920, false, true, c.caps->pixel_ram_size));
  CHECK(mdp.peek(dma0.base + 0x74) == static_cast<uint32_t>(expect) && mdp.peek(dma0.base + 0x78) == static_cast<uint32_t>(expect >> 32));
  request.format = nullptr;
  mdp.clear_log();
  CHECK(sspp.set_qos(SsppRectIndex::Rect0, request) == BlockError::BadArgument && mdp.write_count() == 0);
}

static void test_pixel_extension_and_qos() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& vig = *c.find_sspp(SsppId::Vig1);
  const uint32_t p = vig.base;
  RegisterModel mdp("mdp", kMdpLength);
  Sspp sspp(mdp, c, vig);
  CHECK(sspp.set_zero_pixel_extension(*find_format(FormatId::Nv12, false), 1920, 1080) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x100, 0}, {p + 0x104, 0}, {p + 0x108, 1080u << 16 | 1920u}, {p + 0x110, 0}, {p + 0x114, 0}, {p + 0x118, 540u << 16 | 960u},
                           {p + 0x120, 0}, {p + 0x124, 0}, {p + 0x128, 1080u << 16 | 1920u}}));
  CHECK(sspp.set_zero_pixel_extension(*find_format(FormatId::Argb8888, false), 0, 10) == BlockError::BadArgument);

  // Fill level: 2 * 51200 / ((1920 + 32) * 4) = 13 -> the linear entry {13, 0x222222223357}.
  const PixelFormat& argb = *find_format(FormatId::Argb8888, false);
  CHECK(creq_fill_level(argb, 1920, false, 51200) == 13 && creq_fill_level(argb, 1920, true, 51200) == 6);
  CHECK(creq_fill_level(*find_format(FormatId::Nv12, false), 1920, false, 51200) == 25600u / (1952u * 2u));
  CHECK(creq_fill_level(*find_format(FormatId::Nv16, false), 1920, false, 51200) == 51200u / (1952u * 2u));
  CHECK(select_creq_lut(c.perf->qos_lut[0], 13) == 0x222222223357ull && select_creq_lut(c.perf->qos_lut[0], 40) == 0x11222222223357ull);
  CHECK(select_creq_lut(ArrayView<const QosLutEntry>(), 3) == 0);
  CHECK(qos_usage(argb, true) == QosUsage::Linear && qos_usage(*find_format(FormatId::Argb8888, true), true) == QosUsage::Macrotile &&
        qos_usage(argb, false) == QosUsage::NonRealTime);
  mdp.clear_log();
  CHECK(sspp.set_qos(SsppRectIndex::Solo, argb, 1920, true, false) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x74, 0x22223357u}, {p + 0x78, 0x2222u}, {p + 0x60, 0xf}, {p + 0x64, 0xfff0}, {p + 0x6c, 1}, {p + 0x134, 0x9}}));
  // UBWC, non real time: NRT LUT 0, CDP without ENABLE but with the UBWC bits.
  mdp.clear_log();
  CHECK(sspp.set_qos(SsppRectIndex::Solo, *find_format(FormatId::Argb8888, true), 1920, false, false) == BlockError::None);
  CHECK(mdp.wrote_exactly({{p + 0x74, 0}, {p + 0x78, 0}, {p + 0x60, 0x0}, {p + 0x64, 0xffff}, {p + 0x6c, 0}, {p + 0x134, 0xe}}));
  // A cursor pipe: no danger/safe; DMA2 of SDM845 is one.
  const SsppConfig& dma2 = *c.find_sspp(SsppId::Dma2);
  Sspp cursor(mdp, c, dma2);
  CHECK(cursor.set_qos(SsppRectIndex::Rect1, argb, 256, true, false) == BlockError::None && mdp.peek(dma2.base + 0x6c) == 0 &&
        mdp.peek(dma2.base + 0x13c) == 0x9);
  // DPU 3 (MSM8998): one 32-bit CREQ_LUT.
  const Catalog& c3 = *find_catalog(3, 0);
  RegisterModel mdp3("mdp", kMdpLength);
  Sspp sspp3(mdp3, c3, c3.sspp[0]);
  CHECK(sspp3.set_qos(SsppRectIndex::Solo, argb, 1920, true, false) == BlockError::None);
  CHECK(mdp3.writes_to(c3.sspp[0].base + 0x68).size() == 1 && mdp3.writes_to(c3.sspp[0].base + 0x74).empty());
}

static void test_multirect_rules() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& dma0 = *c.find_sspp(SsppId::Dma0);
  const PixelFormat* argb = find_format(FormatId::Argb8888, false);
  const PixelFormat* ubwc = find_format(FormatId::Argb8888, true);
  const PixelFormat* nv12 = find_format(FormatId::Nv12, false);
  MultirectCandidate a{argb, {0, 0, 640, 480, 0, 0, 640, 480}, false};
  MultirectCandidate b{argb, {0, 0, 640, 480, 640, 0, 640, 480}, false};
  CHECK(choose_multirect(c, dma0, a, b) == MultirectMode::Parallel);
  b.rect.dst_x = 600;   // overlapping horizontally; linear tiles are 1 line, so 2 lines of separation suffice
  b.rect.dst_y = 482;
  CHECK(choose_multirect(c, dma0, a, b) == MultirectMode::TimeMultiplexed);
  b.rect.dst_y = 481;
  CHECK(choose_multirect(c, dma0, a, b) == MultirectMode::None);
  // UBWC: tile 4 lines -> 8 lines of separation; a source above half the line width cannot go parallel.
  a.format = ubwc, b.format = ubwc;
  b.rect.dst_y = 487;
  CHECK(choose_multirect(c, dma0, a, b) == MultirectMode::None);
  b.rect.dst_y = 488;
  CHECK(choose_multirect(c, dma0, a, b) == MultirectMode::TimeMultiplexed);
  MultirectCandidate wide_a{ubwc, {0, 0, 1281, 10, 0, 0, 1281, 10}, false};
  MultirectCandidate wide_b{ubwc, {0, 0, 100, 10, 1281, 0, 100, 10}, false};
  CHECK(choose_multirect(c, dma0, wide_a, wide_b) == MultirectMode::None);
  wide_a.rect.src_w = wide_a.rect.dst_w = 1280;
  CHECK(choose_multirect(c, dma0, wide_a, wide_b) == MultirectMode::Parallel);
  // Rule 1 failures: scaling, rotation, YUV, a pipe without SmartDMA.
  MultirectCandidate scaled = a;
  scaled.rect.dst_w = 320;
  CHECK(choose_multirect(c, dma0, scaled, b) == MultirectMode::None);
  MultirectCandidate rotated = a;
  rotated.rotate90 = true;
  CHECK(choose_multirect(c, dma0, rotated, b) == MultirectMode::None);
  MultirectCandidate yuv = a;
  yuv.format = nv12;
  CHECK(choose_multirect(c, dma0, yuv, b) == MultirectMode::None);
  const Catalog& c3 = *find_catalog(3, 0);
  for (const SsppConfig& pipe : c3.sspp)
    if ((pipe.features & feature::kSsppSmartDmaV2) == 0) CHECK(choose_multirect(c3, pipe, MultirectCandidate{argb, a.rect, false}, MultirectCandidate{argb, {0, 0, 640, 480, 640, 0, 640, 480}, false}) == MultirectMode::None);
}

int main() {
  test_format_table();
  test_ubwc_static();
  test_layout();
  test_sspp_registers();
  test_pixel_extension_and_qos();
  test_multirect_rules();
  test_sspp_v13();
  test_downstream_fill_level();
  if (g_failed != 0) {
    printf("QcomDisplaySsppTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplaySsppTest: all passed\n");
  return 0;
}
