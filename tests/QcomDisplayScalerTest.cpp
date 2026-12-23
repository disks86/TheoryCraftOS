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

// The pipe scalers and the CSC (DisplayMdpDpu.md 5.6.3, 5.7, 5.8) against a register model: the CSC packing and the three DPU tables;
// the QSEED3 default configuration for each register encoding (0x1002, QSEED3LITE, QSEED4) with exact write order; the disabled
// scaler; the detail-enhancer packing; both LUT layouts and the bank swap; QSEED2 steps, SCALE_CONFIG under both filter policies and the
// field limits; the downstream non-zero pixel extension worked out by hand; the VIG CSC of both precisions.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplaySspp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static const SsppConfig* first_pipe(const Catalog& c, ScalerKind kind, uint32_t feature_bit = 0) {
  for (const SsppConfig& p : c.sspp)
    if (p.scaler == kind && (p.features & feature_bit) == feature_bit) return &p;
  return nullptr;
}

static void test_csc_packing() {
  RegisterModel mdp("mdp", kMdpLength);
  write_csc(mdp, 0x100, csc_yuv_to_rgb_10bit(), CscPrecision::Bits10);
  CHECK(mdp.wrote_exactly({{0x100, 0x254}, {0x104, 0x331u | 0x254u << 16}, {0x108, 0x1f37u | 0x1e60u << 16}, {0x10c, 0x254u | 0x409u << 16},
                           {0x110, 0}, {0x114, 0x40u << 16 | 0x3ac}, {0x118, 0x40u << 16 | 0x3c0}, {0x11c, 0x40u << 16 | 0x3c0},
                           {0x120, 0x3ff}, {0x124, 0x3ff}, {0x128, 0x3ff}, {0x12c, 0xffc0}, {0x130, 0xfe00}, {0x134, 0xfe00},
                           {0x138, 0}, {0x13c, 0}, {0x140, 0}}));
  RegisterModel eight("mdp", kMdpLength);
  write_csc(eight, 0, csc_yuv_to_rgb_8bit(), CscPrecision::Bits8);
  CHECK(eight.peek(0x14) == (0x10u << 8 | 0xeb) && eight.peek(0x18) == (0x10u << 8 | 0xf0) && eight.peek(0x20) == 0xff && eight.peek(0x2c) == 0xfff0);
  RegisterModel rgb("mdp", kMdpLength);
  write_csc(rgb, 0, csc_rgb_to_yuv_10bit(), CscPrecision::Bits10);
  CHECK(rgb.peek(0x00) == (0x083u | 0x102u << 16) && rgb.peek(0x04) == (0x032u | 0x1fb5u << 16) && rgb.peek(0x08) == (0x1f6cu | 0x0e1u << 16));
  CHECK(rgb.peek(0x0c) == (0x0e1u | 0x1f45u << 16) && rgb.peek(0x10) == 0x1fdc);
  CHECK(rgb.peek(0x14) == 0x3ff && rgb.peek(0x20) == (0x40u << 16 | 0x3ac) && rgb.peek(0x24) == (0x40u << 16 | 0x3c0));
  CHECK(rgb.peek(0x38) == 0x40 && rgb.peek(0x3c) == 0x200 && rgb.peek(0x40) == 0x200 && rgb.peek(0x2c) == 0);
  // S15.16 to S4.9: 1.0 = 0x10000 -> 0x200; -1.0 -> 0x1e00 (13-bit two's complement).
  CHECK(csc_coefficient_from_s15_16(0x10000) == 0x200 && csc_coefficient_from_s15_16(-0x10000) == 0x1e00);
}

static void test_qseed3_yuv_downscale() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& pipe = *first_pipe(c, ScalerKind::Qseed3);
  RegisterModel mdp("mdp", kMdpLength);
  const uint32_t s = pipe.base + pipe.scaler_base;
  mdp.poke(s, qseed3_reg::kVersionLite);
  SsppScaler scaler(mdp, pipe);
  const ScaleRequest r{find_format(FormatId::Nv12, false), 1920, 1080, 1280, 720, false};
  CHECK(scaler.setup_qseed3(r, nullptr) == BlockError::None);
  const uint32_t op = 1u | 3u << 16 | 1u << 12 | 3u << 24 | 1u << 31 | 1u << 14;
  CHECK(mdp.wrote_exactly({{s + 0x90, 0}, {s + 0x94, 0}, {s + 0x98, 0}, {s + 0x9c, 0}, {s + 0x10, 0x300000}, {s + 0x14, 0x300000},
                           {s + 0x18, 0x180000}, {s + 0x1c, 0x180000}, {s + 0x20, 0x03040304}, {s + 0x40, 1920u | 1080u << 16},
                           {s + 0x44, 960u | 540u << 16}, {s + 0x48, 1280u | 720u << 16}, {s + 0x04, op}}));
  // The version is read once.
  CHECK(scaler.setup_qseed3(r, nullptr) == BlockError::None && mdp.read_count(s) == 1);
}

static void test_qseed3_versions() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& pipe = *first_pipe(c, ScalerKind::Qseed3);
  const uint32_t s = pipe.base + pipe.scaler_base;
  const ScaleRequest up{find_format(FormatId::Argb8888, false), 100, 100, 200, 200, false};
  // 0x1002: one 6-bit PHASE_INIT register, the alpha filter in bit 30.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, qseed3_reg::kVersion12);
    SsppScaler scaler(mdp, pipe);
    CHECK(scaler.setup_qseed3(up, nullptr) == BlockError::None);
    CHECK(mdp.writes_to(s + 0x0c).size() == 1 && mdp.writes_to(s + 0x90).empty());
    CHECK(mdp.peek(s + 0x10) == 0x100000 && mdp.peek(s + 0x18) == 0x100000 && mdp.peek(s + 0x20) == 0x03040304);
    CHECK(mdp.peek(s + 0x04) == (1u | 3u << 16 | 1u << 31 | 1u << 14 | 1u << 10 | 1u << 30));
  }
  // QSEED4: vertical preload 2, alpha filter in [30:29].
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, qseed3_reg::kVersionQseed4);
    SsppScaler scaler(mdp, pipe);
    CHECK(scaler.setup_qseed3(up, nullptr) == BlockError::None);
    CHECK(mdp.peek(s + 0x20) == 0x02040204 && mdp.peek(s + 0x04) == (1u | 3u << 16 | 1u << 31 | 1u << 14 | 1u << 10 | 1u << 29));
  }
  // An unscaled RGB plane: only OP_MODE, with the 8-bit and alpha bits.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, 0x2004);
    SsppScaler scaler(mdp, pipe);
    const ScaleRequest same{find_format(FormatId::Xrgb8888, false), 640, 480, 640, 480, false};
    CHECK(scaler.setup_qseed3(same, nullptr) == BlockError::None && mdp.wrote_exactly({{s + 0x04, 1u << 14}}));
    const ScaleRequest p010{find_format(FormatId::P010, false), 640, 480, 640, 480, false};
    CHECK(scaler.setup_qseed3(p010, nullptr) == BlockError::None && (mdp.peek(s + 0x04) & (1u << 14)) == 0 && (mdp.peek(s + 0x04) & 1u) == 1);
  }
  // Failures write nothing.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, 0x2004);
    SsppScaler scaler(mdp, pipe);
    const ScaleRequest eight{find_format(FormatId::Argb8888, false), 800, 100, 100, 100, false};   // step 8 << 21 needs 25 bits
    CHECK(scaler.setup_qseed3(eight, nullptr) == BlockError::BadArgument);
    const ScaleRequest odd{find_format(FormatId::Nv12, false), 101, 100, 100, 100, false};
    CHECK(scaler.setup_qseed3(odd, nullptr) == BlockError::BadArgument);
    const ScaleRequest empty{find_format(FormatId::Nv12, false), 0, 100, 100, 100, false};
    CHECK(scaler.setup_qseed3(empty, nullptr) == BlockError::BadArgument);
    const ScaleRequest none{nullptr, 100, 100, 100, 100, false};
    CHECK(scaler.setup_qseed3(none, nullptr) == BlockError::BadArgument);
    const ScaleRequest rotated{find_format(FormatId::Nv12, false), 100, 200, 200, 100, true};
    CHECK(scaler.setup_qseed3(rotated, nullptr) == BlockError::BadArgument);   // no inline rotation on SDM845
    CHECK(mdp.writes().empty());
  }
  // A scaler that reads all ones (unpowered): Unsupported, and the version is read again next time.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.set_dead(true);
    SsppScaler scaler(mdp, pipe);
    CHECK(scaler.setup_qseed3(up, nullptr) == BlockError::Unsupported);
    mdp.set_dead(false);
    mdp.poke(s, 0x2004);
    CHECK(scaler.hw_version() == 0x2004);
  }
  // Not a QSEED3 pipe.
  {
    RegisterModel mdp("mdp", kMdpLength);
    const SsppConfig* dma = first_pipe(c, ScalerKind::None);
    SsppScaler scaler(mdp, *dma);
    CHECK(scaler.setup_qseed3(up, nullptr) == BlockError::NoSuchBlock && scaler.hw_version() == 0 && mdp.accesses().empty());
  }
}

static void test_qseed3_rotation() {
  const Catalog& c = *find_catalog(7, 2);   // SC7280: inline rotation on a VIG pipe
  const SsppConfig* pipe = first_pipe(c, ScalerKind::Qseed3, feature::kSsppInlineRotation);
  CHECK(pipe != nullptr);
  if (pipe == nullptr) return;
  RegisterModel mdp("mdp", kMdpLength);
  const uint32_t s = pipe->base + pipe->scaler_base;
  mdp.poke(s, 0x3000);
  SsppScaler scaler(mdp, *pipe);
  // NV12 1080x1920 rotated to 1920x1080: the source turns, so no scaling remains (YUV still enables the scaler).
  const ScaleRequest r{find_format(FormatId::Nv12, false), 1080, 1920, 1920, 1080, true};
  CHECK(scaler.setup_qseed3(r, nullptr) == BlockError::None);
  CHECK(mdp.peek(s + 0x10) == 0x200000 && mdp.peek(s + 0x18) == 0x100000 && mdp.peek(s + 0x40) == (1920u | 1080u << 16) &&
        mdp.peek(s + 0x44) == (960u | 540u << 16));
}

static void test_detail_enhancer() {
  DetailEnhancer de{};
  de.sharpen_level1 = -2;
  de.sharpen_level2 = 0x7f;
  de.limit = 9;
  de.precision_shift = 5;
  de.clip = 3;
  de.blend = 0xa;
  de.quiet_threshold = 0x44;
  de.die_out = 0x2ff;
  de.threshold_low = 0x111;
  de.threshold_high = 0x222;
  de.adjust[0][0] = 1;
  de.adjust[0][1] = 2;
  de.adjust[0][2] = 0x3ff;
  de.adjust[2][1] = 5;
  const DetailEnhancerRegisters r = encode_detail_enhancer(de);
  CHECK(r.sharpen == (0x1feu | 0x7fu << 16));
  CHECK(r.sharpen_ctl == (9u << 9 | 5u << 13 | 3u << 16 | 0xau << 20));
  CHECK(r.shape_ctl == (0x44u | 0x2ffu << 16) && r.threshold == (0x111u | 0x222u << 16));
  CHECK(r.adjust[0] == (1u | 2u << 10 | 0x3ffu << 20) && r.adjust[1] == 0 && r.adjust[2] == 5u << 10);

  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& pipe = *first_pipe(c, ScalerKind::Qseed3);
  const uint32_t s = pipe.base + pipe.scaler_base;
  RegisterModel mdp("mdp", kMdpLength);
  mdp.poke(s, 0x2004);
  SsppScaler scaler(mdp, pipe);
  const ScaleRequest up{find_format(FormatId::Xrgb8888, false), 100, 100, 200, 200, false};
  CHECK(scaler.setup_qseed3(up, &de) == BlockError::None);
  const auto w = mdp.writes();
  CHECK(w.size() >= 7 && w[0].offset == s + 0x24 && w[0].value == r.sharpen && w[1].offset == s + 0x28 && w[6].offset == s + 0x3c);
  CHECK((mdp.peek(s + 0x04) & (1u << 8)) != 0);
  // The enhancer is ignored while the scaler is off.
  RegisterModel off("mdp", kMdpLength);
  off.poke(s, 0x2004);
  SsppScaler idle(off, pipe);
  const ScaleRequest same{find_format(FormatId::Xrgb8888, false), 100, 100, 100, 100, false};
  CHECK(idle.setup_qseed3(same, &de) == BlockError::None && off.wrote_exactly({{s + 0x04, 1u << 14}}));
}

static void test_luts() {
  const Catalog& c = *find_catalog(4, 0);
  const SsppConfig& pipe = *first_pipe(c, ScalerKind::Qseed3);
  const uint32_t s = pipe.base + pipe.scaler_base;
  std::vector<uint32_t> dir(200), sep(60 * 10), lite(33 * 10);
  for (uint32_t i = 0; i < dir.size(); ++i) dir[i] = 0x1000 + i;
  for (uint32_t i = 0; i < sep.size(); ++i) sep[i] = 0x2000 + i;
  for (uint32_t i = 0; i < lite.size(); ++i) lite[i] = 0x3000 + i;
  const ArrayView<const uint32_t> sep_table(sep.data(), sep.size()), lite_table(lite.data(), lite.size());
  CHECK(qseed3_lut_set(sep_table, 9, kQseed3LutWords).size() == 60 && qseed3_lut_set(sep_table, 9, kQseed3LutWords)[0] == 0x2000 + 540);
  CHECK(qseed3_lut_set(sep_table, 10, kQseed3LutWords).empty() && qseed3_lut_set(sep_table, 0xffffffffu, kQseed3LutWords).empty());
  // QSEED3 layout (register 0x1002): the directional LUT region by region, the Y separable LUT, then the swap bit.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, 0x1002);
    SsppScaler scaler(mdp, pipe);
    Qseed3Luts luts{};
    luts.directional = ArrayView<const uint32_t>(dir.data(), dir.size());
    luts.y_separable = qseed3_lut_set(sep_table, 2, kQseed3LutWords);
    CHECK(scaler.load_qseed3_luts(luts) == BlockError::None);
    const uint32_t lut = s + 0x100;
    CHECK(mdp.peek(lut) == 0x1000 && mdp.peek(lut + 71 * 4) == 0x1000 + 71 && mdp.peek(lut + 0x120) == 0x1000 + 72 &&
          mdp.peek(lut + 0x1e0) == 0x1000 + 120 && mdp.peek(lut + 0x2a0) == 0x1000 + 168 && mdp.peek(lut + 0x2a0 + 31 * 4) == 0x1000 + 199);
    CHECK(mdp.peek(lut + 0x380) == 0x2000 + 120 && mdp.peek(lut + 0x410) == 0x2000 + 144 && mdp.peek(lut + 0x4d0 + 11 * 4) == 0x2000 + 179);
    const auto w = mdp.writes();
    CHECK(w.size() == 200 + 60 + 1 && w.back().offset == s + 0x4c && w.back().value == 1);
    // Wrong sizes, or nothing to load: nothing written.
    RegisterModel bad("mdp", kMdpLength);
    bad.poke(s, 0x1002);
    SsppScaler refuse(bad, pipe);
    Qseed3Luts short_dir{};
    short_dir.directional = ArrayView<const uint32_t>(dir.data(), 199);
    CHECK(refuse.load_qseed3_luts(short_dir) == BlockError::BadArgument && refuse.load_qseed3_luts(Qseed3Luts{}) == BlockError::BadArgument);
    CHECK(bad.writes().empty());
  }
  // QSEED3LITE layout: the filter weight, Y at +0x100, UV at +0x300, then the swap bit; directional or circular LUTs are refused.
  {
    RegisterModel mdp("mdp", kMdpLength);
    mdp.poke(s, 0x2004);
    SsppScaler scaler(mdp, pipe);
    Qseed3Luts luts{};
    luts.y_separable = qseed3_lut_set(lite_table, 0, kQseed3LiteLutWords);
    luts.uv_separable = qseed3_lut_set(lite_table, 1, kQseed3LiteLutWords);
    luts.dir_filter_weight = 0x5a;
    CHECK(scaler.load_qseed3_luts(luts) == BlockError::None);
    const auto w = mdp.writes();
    CHECK(w.size() == 1 + 66 + 1 && w[0].offset == s + 0x60 && w[0].value == 0x5a && w[1].offset == s + 0x100 && w[1].value == 0x3000);
    CHECK(mdp.peek(s + 0x300) == 0x3000 + 33 && mdp.peek(s + 0x300 + 32 * 4) == 0x3000 + 65 && w.back().offset == s + 0x4c);
    Qseed3Luts wrong{};
    wrong.directional = ArrayView<const uint32_t>(dir.data(), dir.size());
    wrong.y_separable = luts.y_separable;
    RegisterModel bad("mdp", kMdpLength);
    bad.poke(s, 0x2004);
    SsppScaler refuse(bad, pipe);
    CHECK(refuse.load_qseed3_luts(wrong) == BlockError::BadArgument);
    Qseed3Luts long_lut{};
    long_lut.y_separable = ArrayView<const uint32_t>(lite.data(), 34);
    CHECK(refuse.load_qseed3_luts(long_lut) == BlockError::BadArgument && bad.writes().empty());
  }
}

static void test_qseed2() {
  const Catalog& c = *find_catalog(1, 7);   // MSM8996
  const SsppConfig& vig = *first_pipe(c, ScalerKind::Qseed2);
  const uint32_t s = vig.base + vig.scaler_base;
  const ScaleRequest nv12_up{find_format(FormatId::Nv12, false), 100, 100, 200, 200, false};
  {
    RegisterModel mdp("mdp", kMdpLength);
    SsppScaler scaler(mdp, vig);
    CHECK(scaler.setup_qseed2(nv12_up, Qseed2FilterPolicy::Linux) == BlockError::None);
    const uint32_t config = 3u | 1u << 8 | 1u << 10 | 1u << 12 | 1u << 14 | 1u << 16 | 1u << 18;
    CHECK(mdp.wrote_exactly({{s + 0x10, 0x100000}, {s + 0x14, 0x100000}, {s + 0x18, 0x80000}, {s + 0x1c, 0x80000}, {s + 0x20, 0}, {s + 0x24, 0},
                             {s + 0x28, 0}, {s + 0x2c, 0}, {s + 0x04, config}}));
  }
  Qseed2Config q;
  CHECK(compute_qseed2(nv12_up, Qseed2FilterPolicy::Downstream, &q) == BlockError::None);
  CHECK(encode_qseed2_scale_config(q) == (3u | 3u << 8 | 3u << 10 | 1u << 12 | 1u << 14 | 3u << 16 | 3u << 18));
  // RGB downscale 2x: PCMN; downstream puts components 1 and 2 on nearest-neighbour. An unscaled RGB plane leaves scaling off.
  const ScaleRequest rgb_down{find_format(FormatId::Argb8888, false), 200, 100, 100, 100, false};
  CHECK(compute_qseed2(rgb_down, Qseed2FilterPolicy::Linux, &q) == BlockError::None && q.enable_x && !q.enable_y && q.step_x[0] == 0x400000 &&
        q.step_y[0] == 0x200000);
  CHECK(encode_qseed2_scale_config(q) == (1u | 2u << 8 | 1u << 10 | 2u << 12 | 1u << 14 | 2u << 16 | 1u << 18));
  CHECK(compute_qseed2(rgb_down, Qseed2FilterPolicy::Downstream, &q) == BlockError::None);
  CHECK(encode_qseed2_scale_config(q) == (1u | 2u << 8 | 1u << 10 | 2u << 16 | 1u << 18));
  // The 26-bit field: 31:1 fits, 32:1 does not.
  const ScaleRequest r31{find_format(FormatId::Argb8888, false), 31, 1, 1, 1, false};
  const ScaleRequest r32{find_format(FormatId::Argb8888, false), 32, 1, 1, 1, false};
  CHECK(compute_qseed2(r31, Qseed2FilterPolicy::Linux, &q) == BlockError::None && q.step_x[0] == 31u << 21);
  CHECK(compute_qseed2(r32, Qseed2FilterPolicy::Linux, &q) == BlockError::BadArgument);
  const ScaleRequest rotated{find_format(FormatId::Argb8888, false), 32, 16, 16, 32, true};
  CHECK(compute_qseed2(rotated, Qseed2FilterPolicy::Linux, &q) == BlockError::BadArgument);
  // The RGB pipes' scaler has the same layout but takes no YUV; a QSEED3 pipe has no QSEED2.
  const SsppConfig* rgb = first_pipe(c, ScalerKind::Rgb);
  RegisterModel mdp("mdp", kMdpLength);
  SsppScaler rgb_scaler(mdp, *rgb);
  CHECK(rgb_scaler.setup_qseed2(nv12_up, Qseed2FilterPolicy::Linux) == BlockError::BadArgument);
  CHECK(rgb_scaler.setup_qseed2(rgb_down, Qseed2FilterPolicy::Linux) == BlockError::None && mdp.peek(rgb->base + 0x200 + 0x10) == 0x400000);
  const Catalog& sdm845 = *find_catalog(4, 0);
  SsppScaler q3(mdp, *first_pipe(sdm845, ScalerKind::Qseed3));
  CHECK(q3.setup_qseed2(rgb_down, Qseed2FilterPolicy::Linux) == BlockError::NoSuchBlock);
}

static void test_pixel_extension() {
  // NV12 100x100 -> 200x200 with the CA luma filter (worked out from 5.6.3 by hand).
  PixelExtension e;
  const ScaleRequest nv12_up{find_format(FormatId::Nv12, false), 100, 100, 200, 200, false};
  CHECK(compute_qseed2_pixel_extension(nv12_up, true, &e) == BlockError::None);
  CHECK(e.group[0].left == 1 && e.group[0].right == 2 && e.group[0].top == 1 && e.group[0].bottom == 2);
  CHECK(e.group[0].lr() == 0x00020001u && e.group[0].tb() == 0x00020001u && e.group[0].req_pixels() == (103u << 16 | 103u));
  CHECK(e.group[1].left == 0 && e.group[1].right == 1 && e.group[1].top == 0 && e.group[1].bottom == 1);
  CHECK(e.group[1].lr() == 0x00010000u && e.group[1].req_pixels() == (51u << 16 | 51u));
  CHECK(e.group[2].left == 0 && e.group[2].right == 1 && e.group[2].req_pixels() == (101u << 16 | 101u));
  // Without CA the luma group has no left repeat.
  CHECK(compute_qseed2_pixel_extension(nv12_up, false, &e) == BlockError::None && e.group[0].left == 0 && e.group[0].right == 1);
  // RGB 200 -> 100 horizontally, unscaled vertically: downscale edges horizontally, nothing vertically.
  const ScaleRequest rgb_down{find_format(FormatId::Argb8888, false), 200, 100, 100, 100, false};
  CHECK(compute_qseed2_pixel_extension(rgb_down, false, &e) == BlockError::None);
  CHECK(e.group[0].left == 0 && e.group[0].right == 1 && e.group[0].top == 0 && e.group[0].bottom == 0 &&
        e.group[0].req_pixels() == (100u << 16 | 201u));
  // Signed fetch counts land in the fetch bytes.
  const PixelExtensionGroup g{-2, 3, -1, 0, 10, 10};
  CHECK(g.lr() == 0x0003fe00u && g.tb() == 0x0000ff00u && g.req_pixels() == (9u << 16 | 11u));
  CHECK(compute_qseed2_pixel_extension(ScaleRequest{nullptr, 1, 1, 1, 1, false}, false, &e) == BlockError::BadArgument);
  // The SSPP writes the three groups.
  const Catalog& c = *find_catalog(1, 7);
  const SsppConfig& vig = *first_pipe(c, ScalerKind::Qseed2);
  RegisterModel mdp("mdp", kMdpLength);
  Sspp sspp(mdp, c, vig);
  CHECK(compute_qseed2_pixel_extension(nv12_up, true, &e) == BlockError::None && sspp.set_pixel_extension(e) == BlockError::None);
  const uint32_t b = vig.base;
  CHECK(mdp.wrote_exactly({{b + 0x100, 0x00020001}, {b + 0x104, 0x00020001}, {b + 0x108, 103u << 16 | 103u}, {b + 0x110, 0x00010000},
                           {b + 0x114, 0x00010000}, {b + 0x118, 51u << 16 | 51u}, {b + 0x120, 0x00010000}, {b + 0x124, 0x00010000},
                           {b + 0x128, 101u << 16 | 101u}}));
}

static void test_vig_csc() {
  const PixelFormat& nv12 = *find_format(FormatId::Nv12, false);
  const PixelFormat& argb = *find_format(FormatId::Argb8888, false);
  // 10-bit CSC (SDM845 VIG): matrix 4 bytes into the block, then OP bits 0 and 1.
  {
    const Catalog& c = *find_catalog(4, 0);
    const SsppConfig& vig = *first_pipe(c, ScalerKind::Qseed3);
    RegisterModel mdp("mdp", kMdpLength);
    SsppScaler scaler(mdp, vig);
    const uint32_t block = vig.base + vig.csc_base;
    mdp.poke(block, 0xf0);
    CHECK(scaler.setup_csc(nv12) == BlockError::None);
    const auto w = mdp.writes();
    CHECK(w.size() == 18 && w[0].offset == block + 4 && w[0].value == 0x254 && w[11].offset == block + 4 + 0x2c && w[11].value == 0xffc0);
    CHECK(w.back().offset == block && w.back().value == 0xf3);
    CHECK(scaler.setup_csc(argb) == BlockError::None && mdp.peek(block) == 0xf0 && mdp.writes().size() == 19);
  }
  // 8-bit CSC (MSM8996 VIG): matrix at the CSC base, enable bits 17/18 in VIG_OP_MODE at the scaler base.
  {
    const Catalog& c = *find_catalog(1, 7);
    const SsppConfig& vig = *first_pipe(c, ScalerKind::Qseed2);
    RegisterModel mdp("mdp", kMdpLength);
    SsppScaler scaler(mdp, vig);
    const uint32_t op = vig.base + vig.scaler_base;
    mdp.poke(op, 0x10 | 1u << 19);
    CHECK(scaler.setup_csc(nv12) == BlockError::None);
    CHECK(mdp.peek(vig.base + 0x320) == 0x254 && mdp.peek(vig.base + 0x320 + 0x14) == (0x10u << 8 | 0xeb) && mdp.peek(op) == (0x10u | 3u << 17));
    CHECK(scaler.setup_csc(argb) == BlockError::None && mdp.peek(op) == 0x10);
  }
  // A DMA pipe has no CSC: YUV is refused, RGB needs nothing.
  {
    const Catalog& c = *find_catalog(4, 0);
    const SsppConfig& dma = *first_pipe(c, ScalerKind::None);
    RegisterModel mdp("mdp", kMdpLength);
    SsppScaler scaler(mdp, dma);
    CHECK(scaler.setup_csc(nv12) == BlockError::NoSuchBlock && scaler.setup_csc(argb) == BlockError::None && mdp.accesses().empty());
  }
}

int main() {
  test_csc_packing();
  test_qseed3_yuv_downscale();
  test_qseed3_versions();
  test_qseed3_rotation();
  test_detail_enhancer();
  test_luts();
  test_qseed2();
  test_pixel_extension();
  test_vig_csc();
  if (g_failed != 0) {
    printf("QcomDisplayScalerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayScalerTest: all passed\n");
  return 0;
}
