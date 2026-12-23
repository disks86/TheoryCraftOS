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

// The layer mixer (DisplayMdpDpu.md 5.5, 12.3, section 18 item 16) against a register model: the blending table of 12.3, the three
// constant-alpha layouts (DPU < 4, 4..11, >= 12), the alpha-output bits in OP_MODE and in BLENDn_OP bit 30, output size and the
// right-mixer bit, the border colour in both precisions, the DPU >= 12 source selection, and the mixer MISR.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayLm.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static void test_blend_table() {
  using namespace blend_op;
  // No blending, or a format without alpha: FG_CONST / BG_CONST, a and 0xffff - a.
  BlendSetup s = compute_blend(0x8000, PixelBlendMode::None, true);
  CHECK(s.op == (0u | 1u << 8) && s.fg_alpha == 0x8000 && s.bg_alpha == 0x7fff);
  s = compute_blend(0xffff, PixelBlendMode::Premultiplied, false);
  CHECK(s.op == 0x100 && s.fg_alpha == 0xffff && s.bg_alpha == 0);
  // Premultiplied.
  s = compute_blend(0xffff, PixelBlendMode::Premultiplied, true);
  CHECK(s.op == (2u << 8 | kBgInv) && s.fg_alpha == 0xffff && s.bg_alpha == 0);
  s = compute_blend(0x4000, PixelBlendMode::Premultiplied, true);
  CHECK(s.op == (2u << 8 | kBgMod | kBgInvMod) && s.fg_alpha == 0x4000 && s.bg_alpha == 0x4000);
  // Coverage.
  s = compute_blend(0xffff, PixelBlendMode::Coverage, true);
  CHECK(s.op == (2u | 2u << 8 | kBgInv) && s.bg_alpha == 0);
  s = compute_blend(0x1234, PixelBlendMode::Coverage, true);
  CHECK(s.op == (2u | 2u << 8 | kFgMod | kFgInvMod | kBgMod | kBgInvMod) && s.fg_alpha == 0x1234 && s.bg_alpha == 0x1234);
  CHECK(kFgMod == 8 && kFgInvMod == 16 && kBgInv == 0x400 && kBgMod == 0x800 && kBgInvMod == 0x1000);
}

static void test_blend_registers() {
  const BlendSetup setup = compute_blend(0x8000, PixelBlendMode::Coverage, true);   // fg = bg = 0x8000
  // DPU 4 (SDM845 LM_0 at 0x44000, stage bases 0x20, 0x38, ...): CONST_ALPHA at +4, then OP.
  {
    const Catalog& c = *find_catalog(4, 0);
    RegisterModel mdp("mdp", kMdpLength);
    Lm lm(mdp, c, c.lm[0]);
    CHECK(lm.set_blend(2, setup) == BlockError::None);
    CHECK(mdp.wrote_exactly({{0x44038 + 4, 0x80u | 0x80u << 16}, {0x44038, setup.op}}));
    CHECK(lm.set_blend(0, setup) == BlockError::BadArgument && lm.set_blend(12, setup) == BlockError::BadArgument);
    CHECK(lm.set_blend(11, setup) == BlockError::None && mdp.peek(0x44110) == setup.op);
  }
  // DPU 3 (MSM8998, below 4): FG_ALPHA at +4, BG_ALPHA at +8 (8-bit), then OP.
  {
    const Catalog& c = *find_catalog(3, 0);
    RegisterModel mdp("mdp", kMdpLength);
    Lm lm(mdp, c, c.lm[0]);
    const uint32_t stage1 = c.lm[0].base + c.lm[0].stage_base[0];
    const BlendSetup none = compute_blend(0xc000, PixelBlendMode::None, true);
    CHECK(lm.set_blend(1, none) == BlockError::None);
    CHECK(mdp.wrote_exactly({{stage1 + 4, 0xc0}, {stage1 + 8, 0x3f}, {stage1, 0x100}}));
    CHECK(lm.set_blend(c.lm[0].stage_count + 1, none) == BlockError::BadArgument);
  }
  // DPU 12 (SM8750, stage bases from 0x40): 10-bit CONST_ALPHA at +8.
  {
    const Catalog& c = *find_catalog(12, 0);
    RegisterModel mdp("mdp", kMdpLength);
    Lm lm(mdp, c, c.lm[0]);
    const uint32_t stage1 = c.lm[0].base + c.lm[0].stage_base[0];
    CHECK(c.lm[0].stage_base[0] == 0x40);
    CHECK(lm.set_blend(1, setup) == BlockError::None);
    CHECK(mdp.wrote_exactly({{stage1 + 8, 0x200u | 0x200u << 16}, {stage1, setup.op}}));
  }
}

static void test_alpha_out_and_output() {
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(0x44000).reset_value(0x40000003u);   // bit 30 kept, old stage bits replaced
  Lm lm(mdp, c, c.lm[0]);
  CHECK(lm.set_alpha_out(0x6) == BlockError::None && mdp.peek(0x44000) == 0x40000006u);
  CHECK(lm.set_alpha_out(1u << 12) == BlockError::BadArgument && mdp.peek(0x44000) == 0x40000006u);   // 11 stages
  CHECK(lm.set_output(1080, 2400, true) == BlockError::None && mdp.peek(0x44004) == (2400u << 16 | 1080u) && mdp.peek(0x44000) == 0xc0000006u);
  CHECK(lm.set_output(1080, 2400, false) == BlockError::None && mdp.peek(0x44000) == 0x40000006u);
  CHECK(lm.set_output(c.caps->max_mixer_width + 1, 100, false) == BlockError::BadArgument);
  CHECK(lm.set_output(0, 100, false) == BlockError::BadArgument && lm.set_output(100, 0x10000, false) == BlockError::BadArgument);
  lm.set_border_color({0xfff, 0x123, 0x456, 0x1abc});
  CHECK(mdp.peek(0x44008) == (0xfffu | 0x123u << 16) && mdp.peek(0x44010) == (0x456u | 0xabcu << 16));

  // DPU 12: bit 30 of each stage's BLENDn_OP; border colour at 0x1c / 0x20 in 10 bits.
  const Catalog& c12 = *find_catalog(12, 0);
  RegisterModel mdp12("mdp", kMdpLength);
  Lm lm12(mdp12, c12, c12.lm[1]);
  const LmConfig& cfg = c12.lm[1];
  mdp12.define(cfg.base + cfg.stage_base[1]).reset_value(0x40000105u);   // stage 2 had the bit
  CHECK(lm12.set_alpha_out(0x2) == BlockError::None);
  CHECK(mdp12.peek(cfg.base + cfg.stage_base[0]) == 0x40000000u && mdp12.peek(cfg.base + cfg.stage_base[1]) == 0x105u);
  CHECK(mdp12.writes().size() == cfg.stage_count);
  CHECK(mdp12.peek(cfg.base) == 0);   // OP_MODE untouched
  lm12.set_border_color({0xfff, 0x400, 0x004, 0});
  CHECK(mdp12.peek(cfg.base + 0x1c) == (0x3ffu | 0x100u << 16) && mdp12.peek(cfg.base + 0x20) == 1u);
}

static void test_source_select() {
  uint32_t byte;
  CHECK(encode_stage_source({SsppId::Vig2, 1}, &byte) == BlockError::None && byte == (1u << 6 | 1u << 4 | 2u));
  CHECK(encode_stage_source({SsppId::Dma5, 0}, &byte) == BlockError::None && byte == 5u);
  CHECK(encode_stage_source({SsppId::Rgb0, 0}, &byte) == BlockError::BadArgument && byte == 0xc0);
  CHECK(encode_stage_source({SsppId::Cursor0, 0}, &byte) == BlockError::BadArgument);
  CHECK(encode_stage_source({SsppId::Dma0, 2}, &byte) == BlockError::BadArgument);

  const Catalog& c12 = *find_catalog(12, 0);
  const LmConfig& cfg = c12.lm[0];
  RegisterModel mdp("mdp", kMdpLength);
  Lm lm(mdp, c12, cfg);
  CHECK(lm.clear_stage_sources() == BlockError::None);
  CHECK(mdp.writes().size() == 1u + cfg.stage_count && mdp.peek(cfg.base + 0x14) == 0xc0c0 && mdp.peek(cfg.base + cfg.stage_base[3] + 4) == 0xc0c0);
  // Base layer: DMA1 rect 0; the second byte stays "none".
  CHECK(lm.set_stage_sources(0, {SsppId::Dma1, 0}, nullptr) == BlockError::None && mdp.peek(cfg.base + 0x14) == 0xc001);
  // Stage 2 with a source split (if the mixer has it): VIG0 rect 0 left, VIG0 rect 1 right.
  const StageSource right{SsppId::Vig0, 1};
  if (cfg.features & feature::kMixerSourceSplit) {
    CHECK(lm.set_stage_sources(2, {SsppId::Vig0, 0}, &right) == BlockError::None);
    CHECK(mdp.peek(cfg.base + cfg.stage_base[1] + 4) == (0x40u | 0x50u << 8));
  } else {
    CHECK(lm.set_stage_sources(2, {SsppId::Vig0, 0}, &right) == BlockError::Unsupported);
  }
  CHECK(lm.set_stage_sources(cfg.stage_count + 1, {SsppId::Vig0, 0}, nullptr) == BlockError::BadArgument);
  CHECK(lm.set_stage_sources(1, {SsppId::Rgb0, 0}, nullptr) == BlockError::BadArgument);
  // Before DPU 12 the CTL stages: Unsupported.
  const Catalog& c4 = *find_catalog(4, 0);
  Lm lm4(mdp, c4, c4.lm[0]);
  CHECK(lm4.set_stage_sources(0, {SsppId::Dma0, 0}, nullptr) == BlockError::Unsupported && lm4.clear_stage_sources() == BlockError::Unsupported);
}

static void test_misr() {
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  Lm lm(mdp, c, c.lm[1]);   // LM_1 at 0x45000
  uint32_t value = 7;
  CHECK(lm.read_misr(&value) == MisrRead::NotEnabled && value == 0);
  lm.start_misr();
  CHECK(mdp.wrote_exactly({{0x45310, 1u << 10}, {0x45310, (1u << 31) | (1u << 8) | 1u}}));
  CHECK(lm.read_misr(&value) == MisrRead::NotReady);
  mdp.poke_bits(0x45310, 1u << 9);
  mdp.define(0x45314).reset_value(0xdeadbeef);
  CHECK(lm.read_misr(&value) == MisrRead::Signature && value == 0xdeadbeef);
}

int main() {
  test_blend_table();
  test_blend_registers();
  test_alpha_out_and_output();
  test_source_select();
  test_misr();
  if (g_failed != 0) {
    printf("QcomDisplayLmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayLmTest: all passed\n");
  return 0;
}
