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

// The DPU TOP block (DisplayMdpDpu.md 5.3, 7.2 step 3, 12.2, 15.3) against a register model: the splash stop and its 16 ms wait, the
// clock-force bits (TOP clk_ctrls before DPU 9, the per-client registers from DPU 9), the split display table, MDP_VSYNC_SEL fields,
// the watchdog timers, the audio core select, the DP PHY routing, and the danger/safe status decoding; every version gate.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

static void test_splash_stop() {
  const Catalog& sdm845 = *find_catalog(4, 0);   // INTF0..3 at 0x6a000, 0x6a800, 0x6b000, 0x6b800
  RegisterModel mdp("mdp", kMdpLength);
  FakeDriverTime time;
  mdp.define(0x6a800).reset_value(1);   // the bootloader left INTF1 (DSI) running
  mdp.define(0x6b800).reset_value(1);   // and INTF3
  Top top(mdp, sdm845);
  CHECK(top.stop_splash(time) == 2);
  CHECK(mdp.wrote_exactly({{0x6a800, 0}, {0x6b800, 0}}));
  CHECK(mdp.read_count(0x6a000) == 1 && mdp.read_count(0x6b000) == 1);   // every INTF was looked at
  CHECK(time.total_delay_us() == 16'000);
  // Nothing running: no write and no wait.
  RegisterModel quiet("mdp", kMdpLength);
  FakeDriverTime time2;
  Top top2(quiet, sdm845);
  CHECK(top2.stop_splash(time2) == 0 && quiet.write_count() == 0 && time2.total_delay_us() == 0);
  // DPU 13 (INTF moved to the 0x18d000 range): the catalog bases are used as they are.
  const Catalog& kaanapali = *find_catalog(13, 0);
  RegisterModel big("mdp", kMdpLength);
  FakeDriverTime time3;
  big.define(kaanapali.intf[1].base).reset_value(1);
  Top top3(big, kaanapali);
  CHECK(top3.stop_splash(time3) == 1 && big.wrote_exactly({{kaanapali.intf[1].base, 0}}) && time3.total_delay_us() == 16'000);
  CHECK(big.violations().empty() && mdp.violations().empty());
}

static void test_clock_force() {
  const Catalog& sdm845 = *find_catalog(4, 0);   // VIG0 0x2ac:0, DMA0 0x2ac:8, DMA3 0x2c4:8
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(0x2ac).reset_value(0x10);           // an unrelated bit that must stay
  Top top(mdp, sdm845);
  bool changed = false;
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Vig0), true, &changed) == BlockError::None && changed);
  CHECK(mdp.peek(0x2ac) == 0x11);
  // Already on: no write, nothing to undo.
  const uint64_t writes = mdp.write_count();
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Vig0), true, &changed) == BlockError::None && !changed && mdp.write_count() == writes);
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Dma0), true, &changed) == BlockError::None && changed && mdp.peek(0x2ac) == 0x111);
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Vig0), false, &changed) == BlockError::None && changed && mdp.peek(0x2ac) == 0x110);
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Dma3), true, &changed) == BlockError::None && mdp.peek(0x2c4) == 0x100);
  // No such pipe on SDM845, a WB without a TOP control, no client.
  CHECK(top.force_clock(ClockClientRef::for_sspp(SsppId::Dma4), true, &changed) == BlockError::NoSuchBlock && !changed);
  CHECK(top.force_clock(ClockClientRef::for_wb(2), true, &changed) == BlockError::NoSuchBlock);
  CHECK(top.force_clock(ClockClientRef{}, true, &changed) == BlockError::NoSuchBlock);
  // SM8150 has WB2 at 0x2bc bit 16.
  const Catalog& sm8150 = *find_catalog(5, 0);
  RegisterModel mdp5("mdp", kMdpLength);
  Top top5(mdp5, sm8150);
  CHECK(top5.force_clock(ClockClientRef::for_wb(2), true, &changed) == BlockError::None && changed && mdp5.peek(0x2bc) == (1u << 16));
  // DPU 9 (SM8550): SSPP + 0x330 bit 0 and WB + 0x178 bit 0.
  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp9("mdp", kMdpLength);
  Top top9(mdp9, sm8550);
  const SsppConfig* dma2 = sm8550.find_sspp(SsppId::Dma2);
  CHECK(dma2 != nullptr);
  const ClockForceLocation where = top9.clock_force_location(ClockClientRef::for_sspp(SsppId::Dma2));
  CHECK(where.present && where.offset == dma2->base + 0x330 && where.bit == 0);
  CHECK(top9.force_clock(ClockClientRef::for_sspp(SsppId::Dma2), true, &changed) == BlockError::None && mdp9.peek(dma2->base + 0x330) == 1);
  const WbConfig* wb2 = sm8550.find_wb(2);
  CHECK(wb2 != nullptr);
  CHECK(top9.force_clock(ClockClientRef::for_wb(2), true, &changed) == BlockError::None && mdp9.peek(wb2->base + 0x178) == 1);
  CHECK(mdp.violations().empty() && mdp9.violations().empty());
}

static void test_split_display() {
  SplitPipeWords w;
  CHECK(encode_split_display({true, true, 2}, &w) == BlockError::None && w.lower == 0x12 && w.upper == 0x12);
  CHECK(encode_split_display({true, true, 1}, &w) == BlockError::None && w.lower == 0x102 && w.upper == 0x102);
  CHECK(encode_split_display({true, false, 2}, &w) == BlockError::None && w.lower == 0x10 && w.upper == 0x100);
  CHECK(encode_split_display({true, false, 1}, &w) == BlockError::None && w.lower == 0x100 && w.upper == 0x10);
  CHECK(encode_split_display({false, true, 2}, &w) == BlockError::None && w.lower == 0 && w.upper == 0);
  CHECK(encode_split_display({true, false, 0}, &w) == BlockError::BadArgument && w.lower == 0);
  CHECK(encode_split_display({true, false, 3}, &w) == BlockError::BadArgument);

  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(0x3f0).reset_value(0x80000000u);   // bits outside the fields stay
  mdp.define(0x028).reset_value(0x6);
  Top top(mdp, sdm845);
  CHECK(top.setup_split_display({true, true, 2}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{0x028, 0x7}, {0x3f0, 0x80000012u}, {0x2f8, 0x12}, {0x2f4, 1}}));
  mdp.clear_log();
  CHECK(top.setup_split_display({false, false, 1}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{0x028, 0x6}, {0x3f0, 0x80000000u}, {0x2f8, 0}, {0x2f4, 0}}));
  mdp.clear_log();
  CHECK(top.setup_split_display({true, false, 7}) == BlockError::BadArgument && mdp.write_count() == 0);
}

static void test_vsync_and_watchdog() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(0x414).reset_value(0xf0000000u);
  Top top(mdp, sdm845);
  CHECK(top.set_pingpong_vsync_source(0, vsync_source::watchdog(0)) == BlockError::None && mdp.peek(0x414) == (0xf0000000u | 0xfu << 12));
  CHECK(top.set_pingpong_vsync_source(1, vsync_source::intf(1)) == BlockError::None && mdp.peek(0x414) == (0xf0000000u | 0xfu << 12 | 4u << 8));
  CHECK(top.set_pingpong_vsync_source(3, vsync_source::gpio(2)) == BlockError::None && ((mdp.peek(0x414) >> 19) & 0xf) == 2);
  CHECK(top.set_pingpong_vsync_source(0, vsync_source::gpio(0)) == BlockError::None && ((mdp.peek(0x414) >> 12) & 0xf) == 0);
  CHECK(top.set_pingpong_vsync_source(4, 0) == BlockError::NoSuchBlock);   // SDM845 has PINGPONG_0..3
  CHECK(top.set_pingpong_vsync_source(0, 16) == BlockError::BadArgument);
  CHECK(vsync_source::watchdog(4) == 11 && vsync_source::intf(3) == 6);
  // Watchdog timer 2 at 0x420: LOAD, CTL = 1, CTL2 |= 0x101 (60 Hz: 20000).
  mdp.clear_log();
  mdp.define(0x424).reset_value(0x40);
  CHECK(top.start_watchdog(2, 60) == BlockError::None);
  CHECK(mdp.wrote_exactly({{0x428, 20000}, {0x420, 1}, {0x424, 0x141}}));
  CHECK(top.stop_watchdog(2) == BlockError::None && mdp.peek(0x424) == 0x140);
  CHECK(top.start_watchdog(5, 60) == BlockError::NoSuchBlock && top.start_watchdog(0, 0) == BlockError::BadArgument);
  CHECK(watchdog_load_for_fps(30) == 40000 && watchdog_load_for_fps(0) == 0);
  // DPU 5 has no MDP_VSYNC_SEL selection (the INTF selects); DPU 8 has no TOP watchdog.
  const Catalog& sm8150 = *find_catalog(5, 0);
  Top top5(mdp, sm8150);
  CHECK(top5.set_pingpong_vsync_source(0, 15) == BlockError::Unsupported);
  CHECK(top5.start_watchdog(0, 60) == BlockError::None);
  const Catalog& sc8280xp = *find_catalog(8, 0);
  Top top8(mdp, sc8280xp);
  CHECK(top8.start_watchdog(0, 60) == BlockError::Unsupported && top8.stop_watchdog(0) == BlockError::Unsupported);
}

static void test_audio_and_dp_phy() {
  RegisterModel mdp("mdp", kMdpLength);
  Top top4(mdp, *find_catalog(4, 0));
  CHECK(top4.select_audio_core_for_dp(true) == BlockError::None && mdp.peek(0x408) == 1);
  CHECK(top4.select_audio_core_for_dp(false) == BlockError::None && mdp.peek(0x408) == 0);
  Top top6(mdp, *find_catalog(6, 0));
  CHECK(top6.select_audio_core_for_dp(true) == BlockError::Unsupported);
  Top top3(mdp, *find_catalog(3, 0));
  CHECK(top3.select_audio_core_for_dp(true) == BlockError::Unsupported);

  uint32_t value;
  const uint8_t pair[2] = {0, 1};   // Linux's {1, 2} for SC8180X
  CHECK(encode_dp_phy_intf_sel(pair, &value) == BlockError::None && value == (1u | 2u << 3 | 1u << 6 | 2u << 9));
  const uint8_t crossed[2] = {2, 0};
  CHECK(encode_dp_phy_intf_sel(crossed, &value) == BlockError::None && value == (3u | 1u << 3 | 2u << 6 | 1u << 12));
  const uint8_t one[2] = {kNoBlock, 1};
  CHECK(encode_dp_phy_intf_sel(one, &value) == BlockError::None && value == (2u << 3 | 2u << 9));
  const uint8_t bad[2] = {3, 0};
  CHECK(encode_dp_phy_intf_sel(bad, &value) == BlockError::BadArgument && value == 0);
  const uint8_t same[2] = {1, 1};
  CHECK(encode_dp_phy_intf_sel(same, &value) == BlockError::BadArgument);

  const Catalog& sc8180x = *find_catalog(5, 1);
  mdp.define(0x460).reset_value(0x80000000u);
  Top top51(mdp, sc8180x);
  mdp.clear_log();
  CHECK(top51.set_dp_phy_routing(pair) == BlockError::None && mdp.peek(0x460) == (0x80000000u | 0x451u));
  CHECK(top4.set_dp_phy_routing(pair) == BlockError::Unsupported);
  CHECK(top51.set_dp_phy_routing(bad) == BlockError::BadArgument && mdp.peek(0x460) == (0x80000000u | 0x451u));
}

static void test_qos_status() {
  // MDP 1, VIG2 2, RGB3 3, DMA1 1, CURSOR0 2, DMA3 3.
  const uint32_t raw = 1u | 2u << 8 | 3u << 18 | 1u << 22 | 2u << 24 | 3u << 30;
  const QosStatusLevels levels = decode_qos_status(raw);
  CHECK(levels.mdp == 1 && levels.vig[2] == 2 && levels.vig[0] == 0 && levels.rgb[3] == 3 && levels.dma[1] == 1 && levels.cursor[0] == 2 &&
        levels.dma[3] == 3 && levels.dma[0] == 0 && levels.cursor[1] == 0);
  RegisterModel mdp("mdp", kMdpLength);
  mdp.define(0x360).reset_value(raw);
  mdp.define(0x364).reset_value(0x3u << 28);
  Top top(mdp, *find_catalog(4, 0));
  CHECK(top.danger_status().rgb[3] == 3 && top.safe_status().dma[2] == 3);
  mdp.define(0x000).reset_value(0x40000000u);
  CHECK(top.hw_revision() == 0x40000000u);
}

int main() {
  test_splash_stop();
  test_clock_force();
  test_split_display();
  test_vsync_and_watchdog();
  test_audio_and_dp_phy();
  test_qos_status();
  if (g_failed != 0) {
    printf("QcomDisplayTopTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayTopTest: all passed\n");
  return 0;
}
