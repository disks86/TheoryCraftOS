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

// PINGPONG, MERGE_3D and CWB (DisplayMdpDpu.md 5.10, 5.11) against a register model: the dither words and their order, the DSC path
// of DPU < 7, the MERGE_3D mode encoding and the CWB mux, with every version gate and bad argument.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPingpong.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static void test_dither() {
  DitherConfig cfg = dither_for_6bpc_panel();
  uint32_t bitdepth;
  CHECK(encode_dither_bitdepth(cfg, &bitdepth) == BlockError::None && bitdepth == 0);
  DitherConfig mixed = cfg;
  mixed.bitdepth[0] = 7, mixed.bitdepth[1] = 8, mixed.bitdepth[2] = 5, mixed.bitdepth[3] = 8, mixed.temporal = true;
  CHECK(encode_dither_bitdepth(mixed, &bitdepth) == BlockError::None && bitdepth == (1u | 2u << 2 | 0u << 4 | 2u << 6 | 1u << 8));
  mixed.bitdepth[2] = 9;
  CHECK(encode_dither_bitdepth(mixed, &bitdepth) == BlockError::BadArgument && bitdepth == 0);

  // SDM845 PINGPONG_0: dither sub-block at +0x30e0.
  const Catalog& c = *find_catalog(4, 0);
  const PingpongConfig& pp_cfg = c.pingpong[0];
  CHECK(pp_cfg.dither_base == 0x30e0);
  RegisterModel mdp("mdp", kMdpLength);
  Pingpong pp(mdp, c, pp_cfg);
  CHECK(pp.set_dither(cfg) == BlockError::None);
  const uint32_t d = pp_cfg.base + 0x30e0;
  // 15 7 13 5 / 3 11 1 9 / 12 4 14 6 / 0 8 2 10, four 4-bit entries per word.
  CHECK(mdp.wrote_exactly({{d + 4, 0}, {d + 8, 0x5d7f}, {d + 12, 0x91b3}, {d + 16, 0x6e4c}, {d + 20, 0xa280}, {d, 1}}));
  mdp.clear_log();
  CHECK(pp.disable_dither() == BlockError::None && mdp.wrote_exactly({{d, 0}}));
  // Errors leave the registers alone.
  mdp.clear_log();
  DitherConfig bad = cfg;
  bad.matrix[5] = 16;
  CHECK(pp.set_dither(bad) == BlockError::BadArgument && mdp.write_count() == 0);
  bad = cfg;
  bad.bitdepth[1] = 12;
  CHECK(pp.set_dither(bad) == BlockError::BadArgument && mdp.write_count() == 0);
  // A PINGPONG without a dither block.
  for (const Catalog& any : catalogs()) {
    for (const PingpongConfig& block : any.pingpong) {
      if (block.dither_base != 0) continue;
      Pingpong none(mdp, any, block);
      CHECK(none.set_dither(cfg) == BlockError::NoSuchBlock && none.disable_dither() == BlockError::NoSuchBlock);
      CHECK(mdp.write_count() == 0);
    }
  }
  CHECK(pp.id() == 0 && pp.done_irq() == pp_cfg.irq_done && pp.read_pointer_irq() == pp_cfg.irq_rdptr);
}

static void test_dsc_path() {
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  const uint32_t b = c.pingpong[2].base;
  mdp.define(b + 0xc8).reset_value(0x5);
  Pingpong pp(mdp, c, c.pingpong[2]);
  CHECK(pp.enable_dsc() == BlockError::None);
  CHECK(mdp.wrote_exactly({{b + 0xa0, 1}, {b + 0xc8, 0x5u | 1u << 18}}));
  CHECK(pp.disable_dsc() == BlockError::None && mdp.peek(b + 0xa0) == 0 && mdp.peek(b + 0xc8) == 0x5);
  const Catalog& c7 = *find_catalog(7, 0);
  Pingpong pp7(mdp, c7, c7.pingpong[0]);
  mdp.clear_log();
  CHECK(pp7.enable_dsc() == BlockError::Unsupported && pp7.disable_dsc() == BlockError::Unsupported && mdp.write_count() == 0);
}

static void test_merge_3d_and_cwb() {
  CHECK(encode_merge_3d_mode(Merge3dMode::Off) == 0 && encode_merge_3d_mode(Merge3dMode::FrameInterleave) == 1);
  CHECK(encode_merge_3d_mode(Merge3dMode::HorizontalRowInterleave) == 3 && encode_merge_3d_mode(Merge3dMode::VerticalRowInterleave) == 5);
  const Catalog& c = *find_catalog(6, 0);
  CHECK(c.merge_3d.size() > 0);
  RegisterModel mdp("mdp", kMdpLength);
  Merge3d merge(mdp, c.merge_3d[0]);
  const uint32_t b = c.merge_3d[0].base;
  CHECK(merge.set_mode(Merge3dMode::HorizontalRowInterleave) == BlockError::None && mdp.wrote_exactly({{b, 0}, {b + 4, 3}}));
  CHECK(merge.set_mode(Merge3dMode::Off) == BlockError::None && mdp.peek(b + 4) == 0);
  mdp.clear_log();
  CHECK(merge.set_mode(static_cast<Merge3dMode>(5)) == BlockError::BadArgument && mdp.write_count() == 0);

  // CWB exists from SM8650 in the catalog; take the first DPU that has one.
  const Catalog* with_cwb = nullptr;
  for (const Catalog& any : catalogs())
    if (any.cwb.size() > 0 && with_cwb == nullptr) with_cwb = &any;
  CHECK(with_cwb != nullptr);
  if (with_cwb == nullptr) return;
  RegisterModel mdp2("mdp", kMdpLength);
  Cwb cwb(mdp2, *with_cwb, with_cwb->cwb[0]);
  const uint32_t w = with_cwb->cwb[0].base;
  CHECK(cwb.configure(1, CwbTap::DsppOut) == BlockError::None && mdp2.wrote_exactly({{w, 1}, {w + 4, 1}}));
  CHECK(cwb.configure(kNoBlock, CwbTap::MixerOut) == BlockError::None && mdp2.peek(w) == 0xf && mdp2.peek(w + 4) == 0);
  mdp2.clear_log();
  CHECK(cwb.configure(8, CwbTap::MixerOut) == BlockError::NoSuchBlock && mdp2.write_count() == 0);
  CHECK(cwb.configure(0, static_cast<CwbTap>(2)) == BlockError::BadArgument && mdp2.write_count() == 0);
}

int main() {
  test_dither();
  test_dsc_path();
  test_merge_3d_and_cwb();
  if (g_failed != 0) {
    printf("QcomDisplayPingpongTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayPingpongTest: all passed\n");
  return 0;
}
