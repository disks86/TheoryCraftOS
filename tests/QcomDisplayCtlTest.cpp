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

// The CTL block (DisplayMdpDpu.md 5.4, 12.1) against a register model: the CTL_FLUSH bits per version, the blend-stage words of 5.4.2,
// CTL_TOP in both layouts, the active registers, the flush order (sub-block registers before CTL_FLUSH), and SW_RESET with its 2 ms
// timeout on the fake clock.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCtl.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_flush_bits() {
  CHECK(flush_bit_sspp(4, SsppId::Vig0) == 1u << 0 && flush_bit_sspp(4, SsppId::Vig3) == 1u << 18);
  CHECK(flush_bit_sspp(4, SsppId::Rgb2) == 1u << 5 && flush_bit_sspp(4, SsppId::Rgb3) == 1u << 19);
  CHECK(flush_bit_sspp(4, SsppId::Dma0) == 1u << 11 && flush_bit_sspp(4, SsppId::Dma3) == 1u << 25);
  CHECK(flush_bit_sspp(6, SsppId::Dma4) == 0 && flush_bit_sspp(7, SsppId::Dma4) == 1u << 13 && flush_bit_sspp(7, SsppId::Dma5) == 1u << 14);
  CHECK(flush_bit_sspp(3, SsppId::Cursor0) == 1u << 22 && flush_bit_sspp(5, SsppId::Cursor0) == 0);
  CHECK(flush_bit_mixer(0) == 1u << 6 && flush_bit_mixer(4) == 1u << 10 && flush_bit_mixer(5) == 1u << 20);
  CHECK(flush_bit_mixer(6) == 1u << 21 && flush_bit_mixer(7) == 1u << 27 && flush_bit_mixer(8) == 0);
  CHECK(flush_bit_dspp(4, 0) == 1u << 13 && flush_bit_dspp(4, 3) == 1u << 21 && flush_bit_dspp(4, 4) == 0);
  CHECK(flush_bit_dspp(7, 0) == kFlushDsppGroup && flush_bit_dspp(7, 5) == kFlushDsppGroup);
  CHECK(flush_bit_intf_legacy(0) == 1u << 31 && flush_bit_intf_legacy(3) == 1u << 28 && flush_bit_intf_legacy(4) == 0);
}

static void test_blend_encoding() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  LayerWords w;
  // Empty: only the border colour bit.
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(), &w) == CtlError::None);
  CHECK(w.word[0] == (1u << 24) && w.word[1] == 0 && w.word[2] == 0 && w.word[3] == 0 && w.word[4] == 0);
  // VIG0 base (stage 0 -> 1), DMA0 stage 2 -> 3 at 18, VIG1 stage 7 -> 0 at 3 with the overflow bit at LAYER_EXT 2.
  const StagedPipe a[] = {{SsppId::Vig0, 0, 0}, {SsppId::Dma0, 0, 2}, {SsppId::Vig1, 0, 7}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(a), &w) == CtlError::None);
  CHECK(w.word[0] == ((1u << 24) | (1u << 0) | (3u << 18) | (0u << 3)) && w.word[1] == (1u << 2));
  // Multirect: VIG2 rect 1 stage 3 -> LAYER_EXT3 4 at 8; DMA1 rect 1 stage 5 -> LAYER_EXT2 6 at 12; DMA3 rect 0 stage 10 -> EXT2 11 at 4.
  const StagedPipe b[] = {{SsppId::Vig2, 1, 3}, {SsppId::Dma1, 1, 5}, {SsppId::Dma3, 0, 10}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(b), &w) == CtlError::None);
  CHECK(w.word[0] == (1u << 24) && w.word[3] == (4u << 8) && w.word[2] == ((6u << 12) | (11u << 4)));
  // RGB3 on MSM8996 (DPU 1.7, RGB pipes): stage 8 -> 9: low bits 1 at 29, overflow at EXT 14.
  const Catalog& msm8996 = *find_catalog(1, 7);
  const StagedPipe c[] = {{SsppId::Rgb3, 0, 6}};
  CHECK(encode_blend_stages(msm8996, ArrayView<const StagedPipe>(c), &w) == CtlError::None);
  CHECK(w.word[0] == ((1u << 24) | (7u << 29)) && w.word[1] == 0);

  // Failures: a pipe the DPU does not have, rect 1 without multirect, a rect above 1, a stage past the blend stages.
  const StagedPipe no_pipe[] = {{SsppId::Dma4, 0, 1}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(no_pipe), &w) == CtlError::NoSuchBlock);
  const StagedPipe rgb_rect1[] = {{SsppId::Rgb0, 1, 1}};
  CHECK(encode_blend_stages(msm8996, ArrayView<const StagedPipe>(rgb_rect1), &w) == CtlError::BadRect);
  const StagedPipe vig_rect1_no_sdma[] = {{SsppId::Vig0, 1, 1}};
  CHECK(encode_blend_stages(msm8996, ArrayView<const StagedPipe>(vig_rect1_no_sdma), &w) == CtlError::BadRect);
  const StagedPipe rect2[] = {{SsppId::Vig0, 2, 1}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(rect2), &w) == CtlError::BadRect);
  const StagedPipe deep[] = {{SsppId::Vig0, 0, 12}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(deep), &w) == CtlError::BadStage);
  const StagedPipe deepest_ok[] = {{SsppId::Vig0, 0, 11}};
  CHECK(encode_blend_stages(sdm845, ArrayView<const StagedPipe>(deepest_ok), &w) == CtlError::None && w.word[0] == ((1u << 24) | 4u) && w.word[1] == 1u);

  // DPU 9 (SM8550) has DMA4/5 in LAYER_EXT4.
  const Catalog& sm8550 = *find_catalog(9, 0);
  const StagedPipe d[] = {{SsppId::Dma4, 0, 1}, {SsppId::Dma5, 1, 2}};
  CHECK(encode_blend_stages(sm8550, ArrayView<const StagedPipe>(d), &w) == CtlError::None);
  CHECK(w.word[4] == ((2u << 0) | (3u << 12)));
}

static void test_set_blend_stages() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp("mdp", 0x200000);
  Ctl ctl(mdp, sdm845, *sdm845.find_ctl(0));
  const StagedPipe a[] = {{SsppId::Vig0, 0, 0}, {SsppId::Dma0, 0, 1}};
  CHECK(ctl.set_blend_stages(5, ArrayView<const StagedPipe>(a)) == CtlError::None);
  // LM_5 is at 0x24 (not 0x14, CTL_TOP); EXT at 0x40 + 4 * 5; no LAYER_EXT4 before DPU 9.
  CHECK(mdp.wrote_exactly({{0x1024, (1u << 24) | 1u | (2u << 18)}, {0x1054, 0}, {0x1084, 0}, {0x10b4, 0}}));
  mdp.clear_log();
  CHECK(ctl.set_blend_stages(3, ArrayView<const StagedPipe>(a)) == CtlError::NoSuchBlock);   // SDM845 has no LM_3
  CHECK(mdp.write_count() == 0);
  CHECK(ctl.clear_all_blend_stages() == CtlError::None);
  CHECK(mdp.writes_to(0x1000).size() == 1 && mdp.writes_to(0x1000)[0] == (1u << 24));
  CHECK(mdp.write_count() == 4 * 4);   // four mixers, four words each

  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp9("mdp", 0x200000);
  Ctl ctl9(mdp9, sm8550, *sm8550.find_ctl(1));
  CHECK(ctl9.set_blend_stages(1, ArrayView<const StagedPipe>(a)) == CtlError::None);
  const uint32_t base = sm8550.find_ctl(1)->base;
  CHECK(mdp9.wrote_exactly({{base + 0x4, (1u << 24) | 1u | (2u << 18)}, {base + 0x44, 0}, {base + 0x74, 0}, {base + 0xa4, 0}, {base + 0xbc, 0}}));

  const Catalog& sm8750 = *find_catalog(12, 0);
  RegisterModel mdp12("mdp", 0x200000);
  Ctl ctl12(mdp12, sm8750, sm8750.ctl[0]);
  CHECK(ctl12.set_blend_stages(0, ArrayView<const StagedPipe>(a)) == CtlError::Unsupported);   // stages live in the LM there
  CHECK(ctl12.clear_all_blend_stages() == CtlError::Unsupported);
  CHECK(mdp12.write_count() == 0);
}

static void test_active_registers() {
  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp("mdp", 0x200000);
  const uint32_t base = sm8550.ctl[0].base;
  Ctl ctl(mdp, sm8550, sm8550.ctl[0]);
  const SsppId pipes[] = {SsppId::Vig1, SsppId::Dma0, SsppId::Dma5};
  CHECK(ctl.set_fetch_pipes(ArrayView<const SsppId>(pipes)) == CtlError::None);
  CHECK(mdp.wrote_exactly({{base + 0xfc, (1u << 17) | 1u | (1u << 5)}}));
  const SsppId no_rgb[] = {SsppId::Rgb0};
  CHECK(ctl.set_fetch_pipes(ArrayView<const SsppId>(no_rgb)) == CtlError::NoSuchBlock);
  const uint8_t mixers[] = {0, 1};
  CHECK(ctl.set_active_mixers(ArrayView<const uint8_t>(mixers)) == CtlError::Unsupported);

  const Catalog& sm8750 = *find_catalog(12, 0);
  RegisterModel mdp12("mdp", 0x200000);
  const uint32_t base12 = sm8750.ctl[0].base;
  Ctl ctl12(mdp12, sm8750, sm8750.ctl[0]);
  const SsppId p12[] = {SsppId::Vig0};
  CHECK(ctl12.set_fetch_pipes(ArrayView<const SsppId>(p12)) == CtlError::None);
  CHECK(mdp12.wrote_exactly({{base12 + 0xfc, 1u << 16}, {base12 + 0x12c, 1u << 16}}));
  mdp12.clear_log();
  CHECK(ctl12.set_active_mixers(ArrayView<const uint8_t>(mixers)) == CtlError::None);
  CHECK(mdp12.wrote_exactly({{base12 + 0x130, 3u}}));
  const uint8_t bad_mixer[] = {9};
  CHECK(ctl12.set_active_mixers(ArrayView<const uint8_t>(bad_mixer)) == CtlError::NoSuchBlock);

  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp4("mdp", 0x200000);
  Ctl ctl4(mdp4, sdm845, sdm845.ctl[0]);
  CHECK(ctl4.set_fetch_pipes(ArrayView<const SsppId>(pipes)) == CtlError::Unsupported);
  CHECK(mdp4.write_count() == 0);
}

static void test_ctl_top() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  uint32_t top = 0;
  CtlPathConfig video;
  video.intf = 1;
  CHECK(encode_ctl_top(sdm845, video, &top) == CtlError::None && top == (1u << 4));
  CtlPathConfig cmd;
  cmd.intf = 2;
  cmd.command_mode = true;
  cmd.stream = 1;
  cmd.mode_3d = 1;
  CHECK(encode_ctl_top(sdm845, cmd, &top) == CtlError::None && top == ((2u << 4) | (1u << 17) | (1u << 15) | (1u << 19)));
  cmd.mode_3d = 3;
  CHECK(encode_ctl_top(sdm845, cmd, &top) == CtlError::None && top == ((2u << 4) | (1u << 17) | (1u << 15) | (1u << 19) | (2u << 20)));
  CtlPathConfig bad;
  bad.intf = 7;
  CHECK(encode_ctl_top(sdm845, bad, &top) == CtlError::NoSuchBlock && top == 0);
  CtlPathConfig wb;
  wb.wb = 2;
  CHECK(encode_ctl_top(sdm845, wb, &top) == CtlError::NoSuchBlock);   // SDM845 has no writeback in the catalog
  const Catalog& sm8150 = *find_catalog(5, 0);
  CHECK(encode_ctl_top(sm8150, cmd, &top) == CtlError::None && top == (1u << 17));       // CTL v1, no group id before DPU 7
  const Catalog& sm8550 = *find_catalog(9, 0);
  CHECK(encode_ctl_top(sm8550, video, &top) == CtlError::None && top == (0xfu << 28));
  CHECK(encode_ctl_top(sm8550, cmd, &top) == CtlError::None && top == ((0xfu << 28) | (1u << 17)));
}

static void test_setup_reset_path() {
  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp("mdp", 0x200000);
  const CtlConfig& cfg = sm8550.ctl[0];
  const uint32_t base = cfg.base;
  Ctl ctl(mdp, sm8550, cfg);
  mdp.poke(base + 0xf4, 1u << 0);   // another path already drives INTF0
  CtlPathConfig path;
  path.intf = 1;
  path.intf_master = true;
  path.merge_3d = 0;
  path.dsc_mask = 3;
  CHECK(ctl.setup_path(path) == CtlError::None);
  CHECK(mdp.peek(base + 0x14) == 0xf0000000u);
  CHECK(mdp.peek(base + 0xf4) == 3u && mdp.peek(base + 0x134) == 2u && mdp.peek(base + 0xe4) == 1u && mdp.peek(base + 0xe8) == 3u);
  CHECK(mdp.wrote_in_order({{base + 0x14, 0xf0000000u}, {base + 0xf4, 3u}}));
  CHECK(ctl.reset_path(path) == CtlError::None);
  CHECK(mdp.peek(base + 0xf4) == 1u && mdp.peek(base + 0x134) == 0 && mdp.peek(base + 0xe4) == 0 && mdp.peek(base + 0xe8) == 0);
  CtlPathConfig bad;
  bad.merge_3d = 5;
  mdp.clear_log();
  CHECK(ctl.setup_path(bad) == CtlError::NoSuchBlock);
  CHECK(mdp.write_count() == 0);

  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp4("mdp", 0x200000);
  Ctl ctl4(mdp4, sdm845, sdm845.ctl[1]);
  CtlPathConfig p4;
  p4.intf = 1;
  CHECK(ctl4.setup_path(p4) == CtlError::None);
  CHECK(mdp4.wrote_exactly({{0x1214, 1u << 4}}));   // no active registers before CTL v1
  CHECK(ctl4.reset_path(p4) == CtlError::None && mdp4.peek(0x1214) == 0);
}

static void test_flush() {
  // CTL v1 (DPU 9): sub-block registers, then CTL_FLUSH, then pending cleared.
  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp("mdp", 0x200000);
  const uint32_t base = sm8550.ctl[0].base;
  Ctl ctl(mdp, sm8550, sm8550.ctl[0]);
  CHECK(ctl.flush_sspp(SsppId::Vig0) == CtlError::None);
  CHECK(ctl.flush_mixer(1) == CtlError::None);
  CHECK(ctl.flush_intf(1) == CtlError::None);
  CHECK(ctl.flush_merge_3d(0) == CtlError::None);
  CHECK(ctl.flush_dspp(1, ctl_reg::kDsppFlushPcc | 0x100) == CtlError::None);   // unknown sub-block bits are dropped
  CHECK(ctl.flush_dsc(1) == CtlError::None);
  CHECK(ctl.flush_periph(0) == CtlError::None);
  const uint32_t want = 1u | (1u << 7) | kFlushCtl | kFlushIntf | kFlushMerge3d | kFlushDsppGroup | kFlushDsc | kFlushPeriph;
  CHECK(ctl.pending_flush() == want);
  ctl.trigger_flush();
  CHECK(mdp.wrote_exactly({{base + 0x100, 1u}, {base + 0x110, 2u}, {base + 0x104, 2u}, {base + 0x128, 1u}, {base + 0x140, 1u << 4}, {base + 0x18, want}}));
  CHECK(ctl.pending_flush() == 0);
  mdp.clear_log();
  ctl.trigger_flush();   // nothing pending: CTL_FLUSH 0 only
  CHECK(mdp.wrote_exactly({{base + 0x18, 0}}));

  // Failures leave nothing pending.
  CHECK(ctl.flush_sspp(SsppId::Rgb0) == CtlError::NoSuchBlock);
  CHECK(ctl.flush_mixer(7) == CtlError::NoSuchBlock);
  CHECK(ctl.flush_intf(8) == CtlError::NoSuchBlock);
  CHECK(ctl.flush_wb(0) == CtlError::NoSuchBlock);
  CHECK(ctl.flush_dspp(6, ctl_reg::kDsppFlushGc) == CtlError::NoSuchBlock);
  CHECK(ctl.pending_flush() == 0);
  CHECK(ctl.flush_wb(2) == CtlError::None && ctl.flush_cdm() == CtlError::None);
  mdp.clear_log();
  ctl.trigger_flush();
  CHECK(mdp.wrote_exactly({{base + 0x108, 1u << 2}, {base + 0x114, 1u}, {base + 0x18, kFlushWb | kFlushCdm}}));
  ctl.clear_pending();

  // Legacy (DPU 4): no sub-block registers; INTF timing bits; DSPP bits in CTL_FLUSH; no MERGE_3D/DSC/CWB/PERIPH group bits.
  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp4("mdp", 0x200000);
  Ctl ctl4(mdp4, sdm845, sdm845.ctl[0]);
  CHECK(ctl4.flush_intf(1) == CtlError::None);
  CHECK(ctl4.flush_dspp(3, ctl_reg::kDsppFlushPcc) == CtlError::None);
  CHECK(ctl4.flush_sspp(SsppId::Dma2) == CtlError::None);
  CHECK(ctl4.flush_dsc(0) == CtlError::Unsupported && ctl4.flush_merge_3d(0) == CtlError::Unsupported);
  CHECK(ctl4.flush_cwb(0) == CtlError::Unsupported && ctl4.flush_periph(0) == CtlError::Unsupported);
  ctl4.trigger_flush();
  CHECK(mdp4.wrote_exactly({{0x1018, (1u << 30) | (1u << 21) | (1u << 24)}}));

  // Flush done once the hardware cleared CTL_FLUSH.
  CHECK(!ctl4.flush_done());
  mdp4.poke(0x1018, 0);
  CHECK(ctl4.flush_done());

  // START and PREPARE.
  mdp4.clear_log();
  ctl4.trigger_start();
  ctl4.trigger_prepare();
  CHECK(mdp4.wrote_exactly({{0x101c, 1}, {0x10d0, 1}}));
}

static void test_reset() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  {
    RegisterModel mdp("mdp", 0x200000);
    mdp.define(0x1030).self_clearing(1, 3);   // bit 0 clears after three reads
    FakeDriverTime time;
    Ctl ctl(mdp, sdm845, sdm845.ctl[0]);
    CHECK(ctl.reset(time) == CtlError::None);
    CHECK(mdp.writes_to(0x1030).size() == 1 && mdp.writes_to(0x1030)[0] == 1);
    CHECK(time.total_delay_us() < 2000);
  }
  {
    RegisterModel mdp("mdp", 0x200000);   // a reset that never finishes
    FakeDriverTime time;
    Ctl ctl(mdp, sdm845, sdm845.ctl[0]);
    CHECK(ctl.reset(time) == CtlError::Timeout);
    CHECK(time.total_delay_us() >= 2000 && time.total_delay_us() < 2100);
  }
  {
    RegisterModel mdp("mdp", 0x200000);
    mdp.set_dead(true);
    FakeDriverTime time;
    Ctl ctl(mdp, sdm845, sdm845.ctl[0]);
    CHECK(ctl.reset(time) == CtlError::Timeout);
  }
}

int main() {
  test_flush_bits();
  test_blend_encoding();
  test_set_blend_stages();
  test_active_registers();
  test_ctl_top();
  test_setup_reset_path();
  test_flush();
  test_reset();
  if (g_failed) {
    printf("QcomDisplayCtlTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomDisplayCtlTest: all passed\n");
  return 0;
}
