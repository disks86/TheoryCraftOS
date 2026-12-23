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

// The MDSS wrapper (DisplayMdpDpu.md 5.2, 9.3, 14.1) against a register model: version decoding, the UBWC values per MDSS version
// and SoC, the register writes and their order, the chained interrupt, and a wrapper that reads all ones.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint32_t version(uint32_t major, uint32_t minor, uint32_t step = 0) { return (major << 28) | (minor << 16) | step; }

static void test_version() {
  const HwVersion v = decode_hw_version(0x60020001);
  CHECK(v.major == 6 && v.minor == 2 && v.step == 1);
  CHECK(decode_hw_version(0xd0000000).major == 13);
  CHECK(hw_version_at_least(version(4, 0), 4, 0) && !hw_version_at_least(version(3, 15, 0xffff), 4, 0));
  CHECK(hw_version_at_least(version(6, 0, 1), 6, 0) && !hw_version_at_least(version(5, 9), 6, 0));
}

static void test_generation() {
  CHECK(identify_generation(version(4, 0)) == DisplayGeneration::Dpu);
  CHECK(identify_generation(version(13, 0, 2)) == DisplayGeneration::Dpu);
  CHECK(identify_generation(version(1, 7)) == DisplayGeneration::Dpu);    // MSM8996: both descriptions, the DPU one is current
  CHECK(identify_generation(version(1, 2)) == DisplayGeneration::Mdp5);   // MSM8x74
  CHECK(identify_generation(version(1, 9)) == DisplayGeneration::Mdp5);   // MSM8x94
  CHECK(identify_generation(version(4, 9)) == DisplayGeneration::Unknown);
  CHECK(identify_generation(0) == DisplayGeneration::Unknown && identify_generation(0xffffffffu) == DisplayGeneration::Unknown);
  CHECK(decode_mdp4_version(0x04020000).is_mdp4 && decode_mdp4_version(0x04020000).revision == 2);
  CHECK(!decode_mdp4_version(0x10070000).is_mdp4);
}

static void test_swizzle_and_tags() {
  CHECK(ubwc_swizzle({ubwc::kNone, 15, false, false}) == 0);
  CHECK(ubwc_swizzle({ubwc::k1p0, 14, false, false}) == 7);
  CHECK(ubwc_swizzle({ubwc::k1p0, 14, true, true}) == 7);   // UBWC 1.0 swizzles every level
  CHECK(ubwc_swizzle({ubwc::k4p0, 13, true, false}) == 4);
  CHECK(ubwc_swizzle({ubwc::k5p0, 16, true, true}) == 0);
  CHECK(ubwc_swizzle({ubwc::k3p0, 15, false, false}) == 6);
  CHECK(ubwc_version_tag(ubwc::kNone) == 0 && ubwc_version_tag(ubwc::k2p0) == 0 && ubwc_version_tag(ubwc::k3p0) == 1);
  CHECK(ubwc_version_tag(ubwc::k3p1) == 1 && ubwc_version_tag(ubwc::k4p0) == 2 && ubwc_version_tag(ubwc::version(4, 2)) == 2);
  CHECK(ubwc_version_tag(ubwc::k4p3) == 3 && ubwc_version_tag(ubwc::k5p0) == 4 && ubwc_version_tag(ubwc::k6p0) == 5);
  CHECK(ubwc_version_tag(ubwc::k7p0) == 6 && ubwc_version_tag(ubwc::version(8, 0)) == 6);
}

static void test_soc_table() {
  UbwcConfig c{};
  CHECK(ubwc_config_for_soc("sdm845", &c) && c.version == ubwc::k2p0 && c.highest_bank_bit == 15);
  CHECK(ubwc_config_for_soc("SA8775P", &c) && c.version == ubwc::k4p0 && c.highest_bank_bit == 13 && c.disable_swizzle_level2 && !c.disable_swizzle_level3);
  CHECK(ubwc_config_for_soc("qcm2290", &c) && c.version == ubwc::kNone && c.highest_bank_bit == 15);
  CHECK(ubwc_config_for_soc("sm8750", &c) && c.version == ubwc::k5p0 && c.highest_bank_bit == 16);
  CHECK(ubwc_config_for_soc("kaanapali", &c) && c.version == ubwc::k6p0);
  CHECK(ubwc_config_for_soc("eliza", &c) && c.version == ubwc::k5p0 && c.highest_bank_bit == 15);
  UbwcConfig untouched{ubwc::k1p0, 99, true, true};
  CHECK(!ubwc_config_for_soc("glymur", &untouched) && untouched.highest_bank_bit == 99);   // not in the documents: no guess
  CHECK(!ubwc_config_for_soc("", &untouched));
}

static void test_compute() {
  UbwcRegisters r{};
  // MDSS 3.x: nothing.
  CHECK(compute_ubwc_registers(version(3, 0), {ubwc::k1p0, 14, false, false}, &r) == UbwcStatus::NotWritten && !r.write_static && !r.write_ctrl);
  // 4.x, UBWC 2.0 HBB 15 (SDM845): swizzle & 1 = 0, HBB 2.
  CHECK(compute_ubwc_registers(version(4, 0), {ubwc::k2p0, 15, false, false}, &r) == UbwcStatus::Ok);
  CHECK(r.write_static && !r.write_ctrl && r.ubwc_static == (2u << 4));
  // 4.x, UBWC 1.0 HBB 14: swizzle 7 & 1, MIN_ACC_LEN 1.
  CHECK(compute_ubwc_registers(version(4, 1), {ubwc::k1p0, 14, false, false}, &r) == UbwcStatus::Ok && r.ubwc_static == (1u | (1u << 4) | (1u << 8)));
  // 5.x, UBWC 3.0 HBB 15 (SM8150): AMSBC, no macrotile.
  CHECK(compute_ubwc_registers(version(5, 0), {ubwc::k3p0, 15, false, false}, &r) == UbwcStatus::Ok && r.ubwc_static == ((2u << 4) | (1u << 10)));
  // 5.x, UBWC 3.1 HBB 16 (SC8180X): AMSBC and macrotile.
  CHECK(compute_ubwc_registers(version(5, 1), {ubwc::k3p1, 16, false, false}, &r) == UbwcStatus::Ok && r.ubwc_static == ((3u << 4) | (1u << 10) | (1u << 12)));
  CHECK(!r.write_ctrl);
  // 6.x, UBWC 4.0 HBB 16 (SM8250): full swizzle 6, bank spread, macrotile; CTRL_2 2, prediction 1. No AMSBC bit from 6.0 on.
  CHECK(compute_ubwc_registers(version(6, 0), {ubwc::k4p0, 16, false, false}, &r) == UbwcStatus::Ok);
  CHECK(r.ubwc_static == (6u | (1u << 3) | (3u << 4) | (1u << 12)) && r.write_ctrl && r.ctrl_2 == 2 && r.prediction_mode == 1);
  // 6.x, UBWC 2.0 HBB 14 (SC7180): swizzle 6, bank spread, no macrotile; tag 0, prediction 0.
  CHECK(compute_ubwc_registers(version(6, 2), {ubwc::k2p0, 14, false, false}, &r) == UbwcStatus::Ok);
  CHECK(r.ubwc_static == (6u | (1u << 3) | (1u << 4)) && r.ctrl_2 == 0 && r.prediction_mode == 0);
  // 6.5, no UBWC (QCM2290): HBB only and bank spread.
  CHECK(compute_ubwc_registers(version(6, 5), {ubwc::kNone, 15, false, false}, &r) == UbwcStatus::Ok && r.ubwc_static == ((1u << 3) | (2u << 4)));
  // 8.4, UBWC 4.0 HBB 13 with level 2 off (SA8775P): swizzle 4.
  CHECK(compute_ubwc_registers(version(8, 4), {ubwc::k4p0, 13, true, false}, &r) == UbwcStatus::Ok && r.ubwc_static == (4u | (1u << 3) | (1u << 12)));
  // 13.0, UBWC 6.0 (Kaanapali): tag 5.
  CHECK(compute_ubwc_registers(version(13, 0), {ubwc::k6p0, 16, false, false}, &r) == UbwcStatus::Ok && r.ctrl_2 == 5 && r.prediction_mode == 1);
  // Bad highest bank bits.
  CHECK(compute_ubwc_registers(version(6, 0), {ubwc::k4p0, 12, false, false}, &r) == UbwcStatus::BadHighestBankBit && !r.write_static);
  CHECK(compute_ubwc_registers(version(6, 0), {ubwc::k4p0, 21, false, false}, &r) == UbwcStatus::BadHighestBankBit);
  CHECK(compute_ubwc_registers(version(6, 0), {ubwc::k4p0, 20, false, false}, &r) == UbwcStatus::Ok && ((r.ubwc_static >> 4) & 7) == 7);
  CHECK(compute_ubwc_registers(0xffffffffu, {ubwc::k4p0, 16, false, false}, &r) == UbwcStatus::DeviceGone && !r.write_static);
}

static void test_program() {
  {
    RegisterModel mdss("mdss", 0x1000);
    mdss.define(mdss_reg::kHwVersion).reset_value(version(6, 0)).read_only();
    Mdss wrapper(mdss);
    UbwcConfig c{};
    CHECK(ubwc_config_for_soc("sm8250", &c));
    CHECK(wrapper.program_ubwc(c) == UbwcStatus::Ok);
    CHECK(mdss.wrote_exactly({{mdss_reg::kUbwcStatic, 0x103e}, {mdss_reg::kUbwcCtrl2, 2}, {mdss_reg::kUbwcPredictionMode, 1}}));
    CHECK(mdss.violations().empty());
  }
  {
    RegisterModel mdss("mdss", 0x1000);
    mdss.define(mdss_reg::kHwVersion).reset_value(version(4, 0)).read_only();
    Mdss wrapper(mdss);
    CHECK(wrapper.program_ubwc({ubwc::k2p0, 15, false, false}) == UbwcStatus::Ok);
    CHECK(mdss.wrote_exactly({{mdss_reg::kUbwcStatic, 0x20}}));   // no CTRL_2 below 6.0
  }
  {
    RegisterModel mdss("mdss", 0x1000);
    mdss.define(mdss_reg::kHwVersion).reset_value(version(3, 0)).read_only();
    Mdss wrapper(mdss);
    CHECK(wrapper.program_ubwc({ubwc::k1p0, 14, false, false}) == UbwcStatus::NotWritten);
    CHECK(mdss.write_count() == 0);
  }
  {
    RegisterModel mdss("mdss", 0x1000);
    mdss.define(mdss_reg::kHwVersion).reset_value(version(6, 0)).read_only();
    Mdss wrapper(mdss);
    CHECK(wrapper.program_ubwc({ubwc::k4p0, 3, false, false}) == UbwcStatus::BadHighestBankBit);
    CHECK(mdss.write_count() == 0);
    mdss.set_dead(true);
    CHECK(wrapper.program_ubwc({ubwc::k4p0, 16, false, false}) == UbwcStatus::DeviceGone);
    CHECK(mdss.write_count() == 0);
  }
}

static void test_dispatch() {
  RegisterModel mdss("mdss", 0x1000);
  mdss.define(mdss_reg::kHwIntrStatus).read_only();
  Mdss wrapper(mdss);
  std::vector<MdssChild> seen;
  auto handler = [](void* context, MdssChild child) { static_cast<std::vector<MdssChild>*>(context)->push_back(child); };
  CHECK(wrapper.dispatch(handler, &seen) == 0 && seen.empty());
  mdss.poke(mdss_reg::kHwIntrStatus, (1u << 12) | (1u << 0) | (1u << 5) | (1u << 2));   // bit 2 is no child
  CHECK(wrapper.dispatch(handler, &seen) == ((1u << 12) | 1u | (1u << 5)));
  CHECK(seen.size() == 3 && seen[0] == MdssChild::Mdp && seen[1] == MdssChild::Dsi1 && seen[2] == MdssChild::Edp);
  CHECK(mdss.write_count() == 0);   // the wrapper's summary is read-only: the children clear their sources
  seen.clear();
  mdss.set_dead(true);
  CHECK(wrapper.dispatch(handler, &seen) == 0 && seen.empty());
}

int main() {
  test_version();
  test_generation();
  test_swizzle_and_tags();
  test_soc_table();
  test_compute();
  test_program();
  test_dispatch();
  if (g_failed) {
    printf("QcomDisplayMdssTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdssTest: all passed\n");
  return 0;
}
