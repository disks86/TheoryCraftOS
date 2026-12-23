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

// The DSC encoders (DisplayMdpDpu.md 5.12) against a register model: the initial-lines rule, the parameter checks, the DSC 1.1
// register words and their order, the DSC 1.2 encoder and control words (packed thresholds and ranges, DSC_CFG last), DSC_CTL with
// its parity rule, and disabling. The golden words are worked out by hand from the field layouts of 5.12.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

// A 1080x2400 panel, two 540-wide slices, 8 bpc, 8 bpp: the VESA 8bpc/8bpp rate-control tables.
static DscParameters panel() {
  DscParameters d;
  d.version_minor = 1;
  d.bits_per_component = 8;
  d.bits_per_pixel = 8 << 4;
  d.line_buf_depth = 9;
  d.block_pred_enable = true;
  d.convert_rgb = true;
  d.pic_width = 1080, d.pic_height = 2400, d.slice_width = 540, d.slice_height = 40, d.slice_count = 2;
  d.slice_chunk_size = 540;
  d.initial_xmit_delay = 512, d.initial_dec_delay = 526;
  d.initial_scale_value = 32;
  d.scale_increment_interval = 945, d.scale_decrement_interval = 7;
  d.first_line_bpg_offset = 12, d.second_line_bpg_offset = 0;
  d.nfl_bpg_offset = 1402, d.slice_bpg_offset = 1157, d.nsl_bpg_offset = 0, d.second_line_offset_adj = 0;
  d.initial_offset = 6144, d.final_offset = 4336;
  d.flatness_min_qp = 3, d.flatness_max_qp = 12;
  d.rc_model_size = 8192;
  d.rc_edge_factor = 6, d.rc_quant_incr_limit0 = 11, d.rc_quant_incr_limit1 = 11, d.rc_tgt_offset_high = 3, d.rc_tgt_offset_low = 3;
  const uint8_t thresh[kDscBufThresholds] = {14, 28, 42, 56, 70, 84, 98, 105, 112, 119, 121, 123, 125, 126};
  const uint8_t min_qp[kDscRcRanges] = {0, 0, 1, 1, 3, 3, 3, 3, 3, 3, 5, 5, 5, 7, 13};
  const uint8_t max_qp[kDscRcRanges] = {4, 4, 5, 6, 7, 7, 7, 8, 9, 10, 11, 12, 13, 13, 15};
  const int8_t bpg[kDscRcRanges] = {2, 0, 0, -2, -4, -6, -8, -8, -8, -10, -10, -12, -12, -12, -12};
  for (uint32_t i = 0; i < kDscBufThresholds; ++i) d.rc_buf_thresh[i] = thresh[i];
  for (uint32_t i = 0; i < kDscRcRanges; ++i) d.rc_range[i] = DscRcRange{min_qp[i], max_qp[i], bpg[i]};
  return d;
}

static void test_initial_lines() {
  DscParameters d = panel();
  // 3 * 84 + 512 + 47 = 811 pixels; two encoders, one slice each: ceil(811 / 540) = 2.
  CHECK(dsc_encoder_input_width(d, 2) == 540 && dsc_initial_lines(d, 2) == 2);
  // One encoder for both slices: + 3 * 84 = 1063 -> 2.
  CHECK(dsc_encoder_input_width(d, 1) == 1080 && dsc_initial_lines(d, 1) == 2);
  d.slice_width = 270;
  CHECK(dsc_initial_lines(d, 1) == 4);   // ceil(1063 / 270)
  CHECK(dsc_initial_lines(d, 4) == 4);   // ceil(811 / 270): one slice per encoder
  // 10 bpc: ssm 92 -> 3 * 92 + 512 + 47 = 835.
  d = panel();
  d.bits_per_component = 10;
  CHECK(dsc_initial_lines(d, 2) == 2);
  d.slice_width = 100, d.pic_width = 1000;
  CHECK(dsc_initial_lines(d, 10) == 9);   // ceil(835 / 100)
  // A width that is not a multiple of the slice width: (1050 / 100) * 100 / 2 = 500.
  d.pic_width = 1050;
  CHECK(dsc_encoder_input_width(d, 2) == 500);
  // Bad inputs.
  d.slice_width = 0;
  CHECK(dsc_initial_lines(d, 2) == 0 && dsc_encoder_input_width(d, 2) == 0);
  d = panel();
  CHECK(dsc_initial_lines(d, 0) == 0 && dsc_initial_lines(d, 3) == 0);   // more encoders than slices
  CHECK(dsc_flatness_det_thresh(8) == 2 && dsc_flatness_det_thresh(10) == 8 && dsc_flatness_det_thresh(12) == 32);
}

static void test_parameter_checks() {
  const DscParameters good = panel();
  CHECK(check_dsc_parameters(good, false) == BlockError::None && check_dsc_parameters(good, true) == BlockError::None);
  DscParameters d = good;
  d.bits_per_component = 12;
  CHECK(check_dsc_parameters(d, false) == BlockError::BadArgument && check_dsc_parameters(d, true) == BlockError::None);
  d.bits_per_component = 9;
  CHECK(check_dsc_parameters(d, true) == BlockError::BadArgument);
  d = good, d.version_minor = 2;
  CHECK(check_dsc_parameters(d, false) == BlockError::BadArgument && check_dsc_parameters(d, true) == BlockError::None);
  d = good, d.native_420 = true;   // native needs DSC 1.2
  CHECK(check_dsc_parameters(d, true) == BlockError::BadArgument);
  d.version_minor = 2;
  CHECK(check_dsc_parameters(d, true) == BlockError::None);
  d.native_422 = true;   // not both
  CHECK(check_dsc_parameters(d, true) == BlockError::BadArgument);
  d = good, d.version_minor = 2, d.native_422 = true, d.bits_per_pixel = 0x200;   // doubled to 0x400: beyond 10 bits
  CHECK(check_dsc_parameters(d, true) == BlockError::BadArgument);
  struct Breaker {
    void (*apply)(DscParameters&);
  };
  const Breaker breakers[] = {
      {[](DscParameters& p) { p.bits_per_pixel = 0; }},        {[](DscParameters& p) { p.bits_per_pixel = 0x400; }},
      {[](DscParameters& p) { p.line_buf_depth = 16; }},       {[](DscParameters& p) { p.initial_scale_value = 64; }},
      {[](DscParameters& p) { p.first_line_bpg_offset = 32; }}, {[](DscParameters& p) { p.second_line_bpg_offset = 32; }},
      {[](DscParameters& p) { p.flatness_min_qp = 32; }},      {[](DscParameters& p) { p.flatness_max_qp = 32; }},
      {[](DscParameters& p) { p.rc_edge_factor = 16; }},       {[](DscParameters& p) { p.rc_quant_incr_limit0 = 32; }},
      {[](DscParameters& p) { p.rc_quant_incr_limit1 = 32; }}, {[](DscParameters& p) { p.rc_tgt_offset_high = 16; }},
      {[](DscParameters& p) { p.rc_tgt_offset_low = 16; }},    {[](DscParameters& p) { p.pic_width = 0; }},
      {[](DscParameters& p) { p.pic_height = 0; }},            {[](DscParameters& p) { p.slice_width = 0; }},
      {[](DscParameters& p) { p.slice_height = 0; }},          {[](DscParameters& p) { p.slice_width = 1081; }},
      {[](DscParameters& p) { p.slice_height = 2401; }},       {[](DscParameters& p) { p.slice_count = 0; }},
      {[](DscParameters& p) { p.slice_chunk_size = 0; }},      {[](DscParameters& p) { p.rc_model_size = 0; }},
      {[](DscParameters& p) { p.rc_range[7].min_qp = 32; }},   {[](DscParameters& p) { p.rc_range[14].max_qp = 32; }},
      {[](DscParameters& p) { p.rc_range[3].bpg_offset = -33; }}, {[](DscParameters& p) { p.rc_range[0].bpg_offset = 32; }},
      {[](DscParameters& p) { p.scale_decrement_interval = 0x1000; }},
  };
  for (const Breaker& breaker : breakers) {
    d = good;
    breaker.apply(d);
    CHECK(check_dsc_parameters(d, false) == BlockError::BadArgument);
    CHECK(check_dsc_parameters(d, true) == BlockError::BadArgument);
  }
  // DSC 1.2 holds 11 bits of the decrement interval, DSC 1.1 the PPS's 12.
  d = good, d.scale_decrement_interval = 0x800;
  CHECK(check_dsc_parameters(d, false) == BlockError::None && check_dsc_parameters(d, true) == BlockError::BadArgument);
}

static void test_dsc_1_1() {
  const Catalog& c = *find_catalog(4, 0);   // SDM845: DSC 1.1
  const DscConfig& block = c.dsc[1];
  CHECK(block.enc_len == 0);
  const uint32_t b = block.base;
  RegisterModel mdp("mdp", kMdpLength);
  Dsc dsc(mdp, c, block);
  CHECK(!dsc.is_1_2() && dsc.id() == 1);
  const DscParameters d = panel();
  CHECK(dsc.configure(d, dsc_mode::kVideo, 2) == BlockError::None);
  // ENC: lines 2 << 20 | last group ((540 + 2) mod 3 = 2) << 18 | bpp 128 << 8 | block pred << 7 | depth 9 << 3 | convert_rgb << 1.
  CHECK(mdp.wrote_in_order({{b + 0x00, 4}, {b + 0x04, 0x2880cau}, {b + 0x08, 1080u << 16 | 2400u}, {b + 0x0c, 540u << 16 | 40u},
                            {b + 0x10, 540u << 16}, {b + 0x14, 526u << 16 | 512u}, {b + 0x18, 32}, {b + 0x1c, 7}, {b + 0x20, 945},
                            {b + 0x24, 12}, {b + 0x28, 1402u << 16 | 1157u}, {b + 0x2c, 6144u << 16 | 4336u}, {b + 0x30, 0x983u},
                            {b + 0x34, 8192}, {b + 0x38, 3u << 18 | 3u << 14 | 11u << 9 | 11u << 4 | 6u}, {b + 0x3c, 14}}));
  CHECK(mdp.write_count() == 15 + 14 + 3 * 15);
  CHECK(mdp.peek(b + 0x3c + 4 * 13) == 126 && mdp.peek(b + 0x74 + 4 * 14) == 13 && mdp.peek(b + 0xb0 + 4 * 3) == 6);
  CHECK(mdp.peek(b + 0xec) == 2 && mdp.peek(b + 0xec + 4 * 3) == 0x3e && mdp.peek(b + 0xec + 4 * 14) == 0x34);   // -2, -12 in 6 bits
  // Command mode buffers one more line; 10-bit input sets bit 0.
  mdp.clear_log();
  DscParameters ten = d;
  ten.bits_per_component = 10;
  CHECK(dsc.configure(ten, dsc_mode::kSplitPanel, 2) == BlockError::None);
  CHECK(mdp.peek(b + 0x00) == 1 && mdp.peek(b + 0x04) == (0x3880cau | 1u) && mdp.peek(b + 0x30) == (8u << 10 | 12u << 5 | 3u));
  // Errors write nothing.
  mdp.clear_log();
  CHECK(dsc.configure(d, dsc_mode::kVideo, 0) == BlockError::BadArgument);
  CHECK(dsc.configure(d, dsc_mode::kVideo, 0x1000) == BlockError::BadArgument);
  CHECK(dsc.configure(d, 0, 0xfff) == BlockError::BadArgument);   // + 1 for command mode
  CHECK(dsc.configure(d, 8, 2) == BlockError::BadArgument);       // an unknown mode bit
  DscParameters twelve = d;
  twelve.bits_per_component = 12;
  CHECK(dsc.configure(twelve, dsc_mode::kVideo, 2) == BlockError::BadArgument);
  CHECK(mdp.write_count() == 0);
  dsc.disable();
  CHECK(mdp.wrote_exactly({{b + 0x00, 0}}));
  // No DSC_CTL before DPU 5.
  CHECK(dsc.bind_pingpong(1) == BlockError::Unsupported);

  // DPU 5 (SM8150): DSC_CTL at 0x1800 - 0x3fc * index from the DSC base.
  const Catalog& c5 = *find_catalog(5, 0);
  RegisterModel mdp5("mdp", kMdpLength);
  Dsc dsc5(mdp5, c5, c5.dsc[1]);
  CHECK(dsc5.bind_pingpong(3) == BlockError::None);
  CHECK(mdp5.wrote_exactly({{c5.dsc[1].base + 0x1800 - 0x3fc, 3}}));
  mdp5.clear_log();
  CHECK(dsc5.bind_pingpong(kNoBlock) == BlockError::None && mdp5.wrote_exactly({{c5.dsc[1].base + 0x1404, 0xf}}));
  mdp5.clear_log();
  CHECK(dsc5.bind_pingpong(2) == BlockError::BadArgument);   // even PINGPONG for an odd DSC
  CHECK(dsc5.bind_pingpong(9) == BlockError::NoSuchBlock);   // a CWB PINGPONG
  CHECK(dsc5.bind_pingpong(7) == (c5.find_pingpong(7) != nullptr ? BlockError::None : BlockError::NoSuchBlock));
  Dsc dsc5_0(mdp5, c5, c5.dsc[0]);
  mdp5.clear_log();
  CHECK(dsc5_0.bind_pingpong(0) == BlockError::None && mdp5.wrote_exactly({{c5.dsc[0].base + 0x1800, 0}}));
  CHECK(mdp.violations().empty() && mdp5.violations().empty());
}

static void test_dsc_1_2() {
  const Catalog& c = *find_catalog(7, 0);   // SM8350: DSC 1.2, encoder 1 of block 0 at +0x200, control at +0xf80
  const DscConfig& block = c.dsc[1];
  CHECK(block.enc_base == 0x200 && block.ctl_base == 0xf80 && (block.features & feature::kDscNative42xEn) == 0);
  const uint32_t b = block.base, e = b + 0x200, k = b + 0xf80;
  RegisterModel mdp("mdp", kMdpLength);
  Dsc dsc(mdp, c, block);
  CHECK(dsc.is_1_2());
  const DscParameters d = panel();
  CHECK(dsc.configure(d, dsc_mode::kMultiplex | dsc_mode::kVideo, 2) == BlockError::None);
  // CMN_MAIN_CNF: multiplex bit 1, one slice per encoder << 7. DF_CTRL: lines 2, VIDEO bit 9, (2400 / 1 - 1) << 18.
  // MAIN_CONF: minor 1 << 28 | bpp 128 << 10 | block pred << 20 | depth 9 << 6 | convert_rgb << 4 | bpc 8.
  CHECK(mdp.wrote_in_order({{b + 0x00, 0x82u}, {e + 0x00, 2u | 1u << 9 | 2399u << 18}, {e + 0x30, 0x10120258u}, {e + 0x34, 2400u << 16 | 1080u},
                            {e + 0x38, 40u << 16 | 540u}, {e + 0x3c, 540}, {e + 0x40, 526u << 16 | 512u}, {e + 0x44, 32}, {e + 0x48, 7u << 16 | 945u},
                            {e + 0x4c, 12}, {e + 0x50, 1157u << 16 | 1402u}, {e + 0x54, 4336u << 16 | 6144u}, {e + 0x58, 0}, {e + 0x5c, 0x983u},
                            {e + 0x60, 8192}, {e + 0x64, 3u << 24 | 3u << 20 | 11u << 13 | 11u << 8 | 6u}}));
  // Thresholds: four per word.
  CHECK(mdp.peek(e + 0x68) == 0x382a1c0eu && mdp.peek(e + 0x6c) == (70u | 84u << 8 | 98u << 16 | 105u << 24) &&
        mdp.peek(e + 0x70) == (112u | 119u << 8 | 121u << 16 | 123u << 24) && mdp.peek(e + 0x74) == 0x7e7du);
  // Ranges: five per word.
  CHECK(mdp.peek(e + 0x78) == 0x308400u && mdp.peek(e + 0x7c) == (3u | 3u << 5 | 3u << 10 | 3u << 15 | 3u << 20) &&
        mdp.peek(e + 0x80) == (5u | 5u << 5 | 5u << 10 | 7u << 15 | 13u << 20));
  CHECK(mdp.peek(e + 0x84) == (4u | 4u << 5 | 5u << 10 | 6u << 15 | 7u << 20) && mdp.peek(e + 0x8c) == (11u | 12u << 5 | 13u << 10 | 13u << 15 | 15u << 20));
  CHECK(mdp.peek(e + 0x90) == 0x3cf80002u && mdp.peek(e + 0x98) == (0x36u | 0x34u << 6 | 0x34u << 12 | 0x34u << 18 | 0x34u << 24));
  // DSC_CFG last: enable | 8 bpc | multiplex.
  CHECK(mdp.writes().back().offset == k + 0x04 && mdp.peek(k + 0x04) == 0x2801u);
  CHECK(mdp.write_count() == 16 + 4 + 9 + 1);

  // Command mode, split panel, no multiplex, YUV input, 10 bpc: slices per encoder = slice_count.
  mdp.clear_log();
  DscParameters yuv = d;
  yuv.convert_rgb = false, yuv.bits_per_component = 10;
  CHECK(dsc.configure(yuv, dsc_mode::kSplitPanel, 3) == BlockError::None);
  CHECK(mdp.peek(b) == (1u | 2u << 7) && mdp.peek(e) == (3u | 1199u << 18) && mdp.peek(k + 4) == (1u | 1u << 10 | 1u << 12 | 1u << 17));
  CHECK((mdp.peek(e + 0x30) & 0xfu) == 10 && (mdp.peek(e + 0x30) & (1u << 4)) == 0 && ((mdp.peek(e + 0x5c) >> 10) & 0xffu) == 8);
  // DSC 1.2 holds 8 bits of initial lines and 2 bits of slices per encoder.
  mdp.clear_log();
  CHECK(dsc.configure(d, dsc_mode::kVideo, 0x100) == BlockError::BadArgument);
  DscParameters four = d;
  four.slice_count = 4, four.slice_width = 270;
  CHECK(dsc.configure(four, dsc_mode::kVideo, 2) == BlockError::BadArgument);
  CHECK(dsc.configure(four, dsc_mode::kVideo | dsc_mode::kMultiplex, 2) == BlockError::None);
  CHECK(((mdp.peek(b) >> 7) & 3u) == 2);
  // Native 4:2:x needs the feature.
  mdp.clear_log();
  DscParameters native = d;
  native.version_minor = 2, native.native_420 = true;
  CHECK(dsc.configure(native, dsc_mode::kVideo, 2) == BlockError::Unsupported && mdp.write_count() == 0);
  const DscConfig& native_block = c.dsc[2];
  CHECK((native_block.features & feature::kDscNative42xEn) != 0 && native_block.enc_base == 0x100);
  Dsc dsc2(mdp, c, native_block);
  CHECK(dsc2.configure(native, dsc_mode::kVideo, 2) == BlockError::None);
  const uint32_t e2 = native_block.base + 0x100, k2 = native_block.base + 0xf00;
  // MAIN_CONF: minor 2, native 4:2:0 bit 21, bpp doubled; buffer halved; CFG native 4:2:0 bit 9.
  CHECK(mdp.peek(e2 + 0x30) == (2u << 28 | 1u << 21 | 256u << 10 | 1u << 20 | 9u << 6 | 1u << 4 | 8u));
  CHECK(mdp.peek(e2) == (2u | 1u << 9 | 599u << 18) && mdp.peek(k2 + 4) == (1u | 1u << 9 | 1u << 11));

  // DSC_CTL in the control sub-block; disable in the documented order.
  mdp.clear_log();
  CHECK(dsc.bind_pingpong(5) == BlockError::None && mdp.wrote_exactly({{k + 0x00, 5}}));
  mdp.clear_log();
  dsc.disable();
  CHECK(mdp.wrote_exactly({{k + 0x04, 0}, {e + 0x00, 0}, {e + 0x30, 0}}));
  CHECK(mdp.violations().empty());
}

int main() {
  test_initial_lines();
  test_parameter_checks();
  test_dsc_1_1();
  test_dsc_1_2();
  if (g_failed != 0) {
    printf("QcomDisplayDscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDscTest: all passed\n");
  return 0;
}
