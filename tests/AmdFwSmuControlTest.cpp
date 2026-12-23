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

// Host test of AmdFwSmuControl against docs/Hardware/AMD/FirmwarePspSmu.md sections 7.3 step 9, 15.1 to 15.3.2 and 15.6: a PMFW model
// (tests/FakeAmdFwSmu.hpp) records every message with its argument, and the test checks the message order and encodings per back end, the
// per-back-end rules and firmware-version gates, and that a failing message stops the sequence.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;
using swsmu::Clock;
using swsmu::Feature;
using swsmu::Message;
using swsmu::PowerSource;
using swsmu::Workload;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

bool sent_is(const SwsmuRig& rig, std::initializer_list<SentMessage> expected) {
  const std::vector<SentMessage> want(expected);
  if (rig.fw->sent == want) return true;
  printf("  sent:");
  for (const auto& m : rig.fw->sent) printf(" (0x%x, 0x%x)", m.number, m.argument);
  printf("\n  want:");
  for (const auto& m : want) printf(" (0x%x, 0x%x)", m.number, m.argument);
  printf("\n");
  return false;
}

void test_policy_flags() {
  CHECK(clock_gating_flag(ClockGating::GfxPerfClk) == (uint64_t{1} << 33));
  CHECK(clock_gating_flag(ClockGating::GfxFgcg) == (uint64_t{1} << 31));
  CHECK(power_gating_flag(PowerGating::Vcn) == (1u << 14));
  PpFeatureMask mask;
  CHECK(mask.has(ppfeature::kGfxoff) && mask.has(ppfeature::kGfxDcs));
  mask.bits &= ~ppfeature::kOverdrive;
  CHECK(!mask.has(ppfeature::kOverdrive) && !mask.has(ppfeature::kOverdrive | ppfeature::kSclkDpm));
  CHECK(ppfeature::kAcg == 0x10000 && ppfeature::kOverdriveFuzzyFan == 0x800);
}

void test_features_high_low() {
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));   // Navi 1x: GetEnabledSmuFeaturesHigh / Low
  CHECK(rig.ok);
  CHECK(rig.number(Message::GetEnabledSmuFeatures) == swsmu::kAbsent);
  rig.output(Message::GetEnabledSmuFeaturesHigh, [](uint32_t) { return 0x00000012u; });
  rig.output(Message::GetEnabledSmuFeaturesLow, [](uint32_t) { return 0x80000001u; });
  uint64_t mask = 0;
  CHECK(rig.control->enabled_features(&mask) == SmuStatus::Ok);
  CHECK_EQ(mask, 0x0000001280000001ull);
  CHECK(sent_is(rig, {rig.msg(Message::GetEnabledSmuFeaturesHigh, 0), rig.msg(Message::GetEnabledSmuFeaturesLow, 0)}));

  // A feature's state from its back-end bit.
  const uint8_t gfx = rig.feature(Feature::DpmGfxclk);
  rig.output(Message::GetEnabledSmuFeaturesLow, [gfx](uint32_t) { return 1u << gfx; });
  bool on = false;
  CHECK(rig.control->feature_enabled(Feature::DpmGfxclk, &on) == SmuStatus::Ok && on);
  CHECK(rig.control->feature_enabled(Feature::DpmUclk, &on) == SmuStatus::Ok && !on);
  // A feature this back end does not have.
  rig.fw->sent.clear();
  CHECK(rig.control->feature_enabled(Feature::CclkDpm, &on) == SmuStatus::NotSupported);
  CHECK(rig.fw->sent.empty());

  // Enable / disable: Low (31:0), then High (63:32).
  rig.fw->sent.clear();
  CHECK(rig.control->set_features(0x0000000500000003ull, true) == SmuStatus::Ok);
  CHECK(rig.control->set_features(0x0000000600000004ull, false) == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::EnableSmuFeaturesLow, 3), rig.msg(Message::EnableSmuFeaturesHigh, 5),
                      rig.msg(Message::DisableSmuFeaturesLow, 4), rig.msg(Message::DisableSmuFeaturesHigh, 6)}));
  // A failing low half stops before the high half.
  rig.fw->sent.clear();
  rig.respond(Message::EnableSmuFeaturesLow, 0xFF);
  CHECK(rig.control->set_features(1, true) == SmuStatus::Failed);
  CHECK(sent_is(rig, {rig.msg(Message::EnableSmuFeaturesLow, 1)}));
  rig.respond(Message::EnableSmuFeaturesLow, 1);

  // One feature by its bit.
  rig.fw->sent.clear();
  const uint8_t fan = rig.feature(Feature::FanControl);
  CHECK(fan < 64);
  CHECK(rig.control->set_feature(Feature::FanControl, false) == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::DisableSmuFeaturesLow, static_cast<uint32_t>((uint64_t{1} << fan))),
                      rig.msg(Message::DisableSmuFeaturesHigh, static_cast<uint32_t>((uint64_t{1} << fan) >> 32))}));

  // All but one: the disable mask is all ones without the BACO bit.
  rig.fw->sent.clear();
  const uint8_t baco = rig.feature(Feature::Baco);
  CHECK(baco < 64);
  const uint64_t all_but = ~(uint64_t{1} << baco);
  CHECK(rig.control->disable_all_features_but(Feature::Baco) == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::DisableSmuFeaturesLow, static_cast<uint32_t>(all_but)),
                      rig.msg(Message::DisableSmuFeaturesHigh, static_cast<uint32_t>(all_but >> 32))}));

  // Allowed mask: High then Low; all-features messages.
  rig.fw->sent.clear();
  CHECK(rig.control->set_allowed_features(0x123456789ABCDEF0ull) == SmuStatus::Ok);
  CHECK_EQ(rig.control->allowed_features(), 0x123456789ABCDEF0ull);
  CHECK(rig.control->enable_all_features() == SmuStatus::Ok);
  CHECK(rig.control->disable_all_features() == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::SetAllowedFeaturesMaskHigh, 0x12345678), rig.msg(Message::SetAllowedFeaturesMaskLow, 0x9ABCDEF0),
                      rig.msg(Message::EnableAllSmuFeatures, 0), rig.msg(Message::DisableAllSmuFeatures, 0)}));
  // SCPM: none of these may be sent.
  rig.fw->sent.clear();
  rig.control->set_scpm(true);
  CHECK(rig.control->set_allowed_features(1) == SmuStatus::NotSupported);
  CHECK(rig.control->enable_all_features() == SmuStatus::NotSupported);
  CHECK(rig.control->disable_all_features() == SmuStatus::NotSupported);
  CHECK(rig.fw->sent.empty());
  CHECK_EQ(rig.control->allowed_features(), 0x123456789ABCDEF0ull);
}

void test_features_single_message() {
  SwsmuRig rig(Chip::Other, ip(11, 5, 0));   // Van Gogh: GetEnabledSmuFeatures with 0 and 1
  CHECK(rig.ok);
  CHECK(rig.number(Message::GetEnabledSmuFeatures) != swsmu::kAbsent);
  rig.output(Message::GetEnabledSmuFeatures, [](uint32_t half) { return half == 0 ? 0xAAAA0000u : 0x5u; });
  uint64_t mask = 0;
  CHECK(rig.control->enabled_features(&mask) == SmuStatus::Ok);
  CHECK_EQ(mask, 0x00000005AAAA0000ull);
  CHECK(sent_is(rig, {rig.msg(Message::GetEnabledSmuFeatures, 0), rig.msg(Message::GetEnabledSmuFeatures, 1)}));
  // A failure of the first read is passed up and the second is not sent.
  rig.fw->sent.clear();
  rig.respond(Message::GetEnabledSmuFeatures, 0xFE);
  CHECK(rig.control->enabled_features(&mask) == SmuStatus::NotSupported);
  CHECK(rig.fw->sent.size() == 1);
}

void test_dpm_queries() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  CHECK(rig.ok);
  const uint32_t gfx = rig.clock(Clock::Gfxclk), mem = rig.clock(Clock::Uclk);
  CHECK(gfx < 0xFE && mem < 0xFE);
  rig.output(Message::GetDpmFreqByIndex, [](uint32_t arg) { return (arg & 0xFFFF) == 0xFF ? 0x80000003u : 500u + (arg & 0xFFFF) * 100; });
  uint32_t count = 0;
  bool fine = false;
  CHECK(rig.control->dpm_level_count(Clock::Gfxclk, &count, &fine) == SmuStatus::Ok);
  CHECK(count == 3 && fine);
  uint32_t mhz = 0;
  CHECK(rig.control->dpm_frequency(Clock::Uclk, 2, &mhz) == SmuStatus::Ok && mhz == 700);
  CHECK(rig.control->dpm_frequency(Clock::Uclk, 0xFF, &mhz) == SmuStatus::InvalidArgument);
  CHECK(sent_is(rig, {rig.msg(Message::GetDpmFreqByIndex, (gfx << 16) | 0xFF), rig.msg(Message::GetDpmFreqByIndex, (mem << 16) | 2)}));

  rig.fw->sent.clear();
  rig.output(Message::GetMaxDpmFreq, [](uint32_t) { return 2500u; });
  rig.output(Message::GetDcModeMaxDpmFreq, [](uint32_t) { return 1800u; });
  rig.output(Message::GetMinDpmFreq, [](uint32_t) { return 500u; });
  CHECK(rig.control->dpm_max(Clock::Gfxclk, false, &mhz) == SmuStatus::Ok && mhz == 2500);
  CHECK(rig.control->dpm_max(Clock::Gfxclk, true, &mhz) == SmuStatus::Ok && mhz == 1800);
  CHECK(rig.control->dpm_min(Clock::Gfxclk, &mhz) == SmuStatus::Ok && mhz == 500);
  CHECK(sent_is(rig, {rig.msg(Message::GetMaxDpmFreq, gfx << 16), rig.msg(Message::GetDcModeMaxDpmFreq, gfx << 16),
                      rig.msg(Message::GetMinDpmFreq, gfx << 16)}));
  // A clock the back end lacks is never sent.
  rig.fw->sent.clear();
  CHECK(rig.clock(Clock::Pixclk) >= 0xFE);
  CHECK(rig.control->dpm_min(Clock::Pixclk, &mhz) == SmuStatus::NotSupported);
  CHECK(rig.fw->sent.empty());

  // The boot-frequency fallback when the clock's DPM feature is off.
  uint32_t lo = 0, hi = 0;
  rig.output(Message::GetEnabledSmuFeaturesLow, [](uint32_t) { return 0u; });
  rig.output(Message::GetEnabledSmuFeaturesHigh, [](uint32_t) { return 0u; });
  CHECK(rig.control->clock_range(Clock::Gfxclk, Feature::DpmGfxclk, 210000, false, &lo, &hi) == SmuStatus::Ok);
  CHECK(lo == 2100 && hi == 2100);
  const uint8_t bit = rig.feature(Feature::DpmGfxclk);
  CHECK(bit < 32);
  rig.output(Message::GetEnabledSmuFeaturesLow, [bit](uint32_t) { return 1u << bit; });
  CHECK(rig.control->clock_range(Clock::Gfxclk, Feature::DpmGfxclk, 210000, true, &lo, &hi) == SmuStatus::Ok);
  CHECK(lo == 500 && hi == 1800);
}

void test_soft_hard_limits() {
  {
    // MP1 13: the soft maximum is rounded up by one MHz; 0xFFFF is automatic, 0 the automatic minimum.
    SwsmuRig rig(Chip::Other, ip(13, 0, 7));
    CHECK(rig.ok);
    const uint32_t gfx = rig.clock(Clock::Gfxclk);
    CHECK(rig.control->set_soft_max(Clock::Gfxclk, 2000) == SmuStatus::Ok);
    CHECK(rig.control->set_soft_min(Clock::Gfxclk, 500) == SmuStatus::Ok);
    CHECK(rig.control->set_soft_max_automatic(Clock::Gfxclk) == SmuStatus::Ok);
    CHECK(rig.control->set_soft_min_automatic(Clock::Gfxclk) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxByFreq, (gfx << 16) | 2001), rig.msg(Message::SetSoftMinByFreq, (gfx << 16) | 500),
                        rig.msg(Message::SetSoftMaxByFreq, (gfx << 16) | 0xFFFF), rig.msg(Message::SetSoftMinByFreq, gfx << 16)}));
    // 0xFFFE + 1 would read as "automatic".
    rig.fw->sent.clear();
    CHECK(rig.control->set_soft_max(Clock::Gfxclk, 0xFFFE) == SmuStatus::InvalidArgument);
    CHECK(rig.control->set_soft_max(Clock::Gfxclk, 0xFFFD) == SmuStatus::Ok);
    CHECK(rig.control->set_soft_min(Clock::Gfxclk, 0x10000) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.size() == 1);
    // Soft range: maximum first; a failure of the maximum stops the minimum.
    rig.fw->sent.clear();
    CHECK(rig.control->set_soft_range(Clock::Gfxclk, 800, 1200) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxByFreq, (gfx << 16) | 1201), rig.msg(Message::SetSoftMinByFreq, (gfx << 16) | 800)}));
    CHECK(rig.control->set_soft_range(Clock::Gfxclk, 1300, 1200) == SmuStatus::InvalidArgument);
    rig.fw->sent.clear();
    rig.respond(Message::SetSoftMaxByFreq, 0xFD);
    CHECK(rig.control->set_soft_range(Clock::Gfxclk, 800, 1200) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.size() == 1);
  }
  {
    // MP1 11: no rounding; hard range maximum first.
    SwsmuRig rig(Chip::Other, ip(11, 0, 7));
    CHECK(rig.ok);
    const uint32_t mem = rig.clock(Clock::Uclk);
    CHECK(rig.control->set_soft_max(Clock::Uclk, 1000) == SmuStatus::Ok);
    CHECK(rig.control->set_hard_range(Clock::Uclk, 96, 1000) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxByFreq, (mem << 16) | 1000), rig.msg(Message::SetHardMaxByFreq, (mem << 16) | 1000),
                        rig.msg(Message::SetHardMinByFreq, (mem << 16) | 96)}));
    CHECK(rig.control->set_hard_range(Clock::Uclk, 1001, 1000) == SmuStatus::InvalidArgument);
    CHECK(rig.control->set_soft_max(Clock::Uclk, 0xFFFE) == SmuStatus::Ok);
  }
}

void test_power_limit_and_source() {
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 0));
    CHECK(rig.ok);
    const uint32_t ac = rig.power_source(PowerSource::Ac), dc = rig.power_source(PowerSource::Dc);
    rig.output(Message::GetPptLimit, [](uint32_t) { return 180u; });
    uint32_t watts = 0;
    CHECK(rig.control->set_power_limit(PowerSource::Dc, 150) == SmuStatus::Ok);
    CHECK(rig.control->power_limit(PowerSource::Ac, &watts) == SmuStatus::Ok && watts == 180);
    CHECK(rig.control->notify_power_source(PowerSource::Dc) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetPptLimit, (dc << 16) | 150), rig.msg(Message::GetPptLimit, ac << 16),
                        rig.msg(Message::NotifyPowerSource, dc)}));
    CHECK(rig.control->set_power_limit(PowerSource::Ac, 0x10000) == SmuStatus::InvalidArgument);
  }
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    CHECK(rig.ok);
    const uint32_t ac = rig.power_source(PowerSource::Ac);
    uint32_t watts = 0;
    rig.output(Message::GetPptLimit, [](uint32_t) { return 355u; });
    CHECK(rig.control->set_power_limit(PowerSource::Ac, 0x12345) == SmuStatus::Ok);   // SMU 13: the watts alone
    CHECK(rig.control->power_limit(PowerSource::Ac, &watts) == SmuStatus::Ok && watts == 355);
    CHECK(sent_is(rig, {rig.msg(Message::SetPptLimit, 0x12345), rig.msg(Message::GetPptLimit, ac << 16)}));
  }
  {
    // MP1 15: no encoding in the document.
    SwsmuRig rig(Chip::Other, ip(15, 0, 8));
    CHECK(rig.ok);
    uint32_t watts = 0;
    CHECK(rig.control->set_power_limit(PowerSource::Ac, 100) == SmuStatus::NotSupported);
    CHECK(rig.control->power_limit(PowerSource::Ac, &watts) == SmuStatus::NotSupported);
    CHECK(rig.fw->sent.empty());
  }
  {
    // XGMI: 1 = D0, 0 = D3 (Arcturus has the message).
    SwsmuRig rig(Chip::Arcturus, ip(11, 0, 2));
    CHECK(rig.ok);
    CHECK(rig.number(Message::SetXgmiMode) != swsmu::kAbsent);
    CHECK(rig.control->set_xgmi_d0(true) == SmuStatus::Ok);
    CHECK(rig.control->set_xgmi_d0(false) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetXgmiMode, 1), rig.msg(Message::SetXgmiMode, 0)}));
  }
}

void test_workloads() {
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 0));
    CHECK(rig.ok);
    const uint32_t expected = (1u << rig.workload(Workload::Fullscreen3d)) | (1u << rig.workload(Workload::Video));
    CHECK(rig.control->set_workloads(workload_bit(Workload::Fullscreen3d) | workload_bit(Workload::Video)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetWorkloadMask, expected)}));
    // A profile the back end lacks, and bits beyond the vocabulary.
    rig.fw->sent.clear();
    CHECK(rig.control->set_workloads(workload_bit(Workload::Capped)) == SmuStatus::NotSupported);
    CHECK(rig.control->set_workloads(1u << swsmu::kWorkloadCount) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
  }
  {
    // Arcturus: the custom profile needs firmware >= 0x360D00.
    SwsmuRig rig(Chip::Arcturus, ip(11, 0, 2));
    CHECK(rig.ok);
    rig.control->set_smu_version(0x360C00);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Custom)) == SmuStatus::NotSupported);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    rig.control->set_smu_version(0x360D00);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Custom)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetWorkloadMask, 1u << rig.workload(Workload::Compute)),
                        rig.msg(Message::SetWorkloadMask, 1u << rig.workload(Workload::Custom))}));
  }
  {
    // 13.0.0 compute: the power-saving bit on 0x004E6601 and >= 0x004E7300, not on others.
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    CHECK(rig.ok);
    const uint32_t compute = 1u << rig.workload(Workload::Compute), saving = 1u << rig.workload(Workload::Powersaving);
    rig.control->set_smu_version(0x004E6600);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    rig.control->set_smu_version(0x004E6601);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    rig.control->set_smu_version(0x004E7200);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    rig.control->set_smu_version(0x004E7300);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Video)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetWorkloadMask, compute), rig.msg(Message::SetWorkloadMask, compute | saving),
                        rig.msg(Message::SetWorkloadMask, compute), rig.msg(Message::SetWorkloadMask, compute | saving),
                        rig.msg(Message::SetWorkloadMask, 1u << rig.workload(Workload::Video))}));
  }
  {
    // 13.0.10 (same back end): >= 0x00504500.
    SwsmuRig rig(Chip::Other, ip(13, 0, 10));
    CHECK(rig.ok);
    const uint32_t compute = 1u << rig.workload(Workload::Compute), saving = 1u << rig.workload(Workload::Powersaving);
    rig.control->set_smu_version(0x004E7300);   // a 13.0.0 version means nothing here
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    rig.control->set_smu_version(0x00504500);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetWorkloadMask, compute), rig.msg(Message::SetWorkloadMask, compute | saving)}));
  }
  {
    // 14.0.2: deep sleep off with compute, on otherwise; only the allowed deep-sleep features.
    SwsmuRig rig(Chip::Other, ip(14, 0, 2));
    CHECK(rig.ok);
    uint64_t ds = 0;
    for (Feature f : {Feature::DsGfxclk, Feature::DsUclk, Feature::DsFclk, Feature::DsSocclk, Feature::DsLclk, Feature::DsVcn, Feature::DsMp0clk,
                      Feature::DsMp1clk}) {
      if (rig.feature(f) < 64) ds |= uint64_t{1} << rig.feature(f);
    }
    CHECK(ds != 0);
    const uint32_t compute = 1u << rig.workload(Workload::Compute);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::DisableSmuFeaturesLow, static_cast<uint32_t>(ds)),
                        rig.msg(Message::DisableSmuFeaturesHigh, static_cast<uint32_t>(ds >> 32)), rig.msg(Message::SetWorkloadMask, compute)}));
    rig.fw->sent.clear();
    const uint8_t gfx_ds = rig.feature(Feature::DsGfxclk);
    CHECK(rig.control->set_allowed_features(uint64_t{1} << gfx_ds) == SmuStatus::Ok);
    rig.fw->sent.clear();
    CHECK(rig.control->set_workloads(workload_bit(Workload::BootupDefault)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::EnableSmuFeaturesLow, static_cast<uint32_t>(uint64_t{1} << gfx_ds)),
                        rig.msg(Message::EnableSmuFeaturesHigh, static_cast<uint32_t>((uint64_t{1} << gfx_ds) >> 32)),
                        rig.msg(Message::SetWorkloadMask, 1u << rig.workload(Workload::BootupDefault))}));
    // A failing deep-sleep change stops the workload message.
    rig.fw->sent.clear();
    rig.respond(Message::DisableSmuFeaturesLow, 0xFF);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::Failed);
    CHECK(rig.fw->sent.size() == 1);
  }
  {
    // APUs: ActiveProcessNotify.
    SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
    CHECK(rig.ok);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Video)) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::ActiveProcessNotify, 1u << rig.workload(Workload::Video))}));
  }
  {
    // A back end with no workload rule in the document.
    SwsmuRig rig(Chip::Other, ip(13, 0, 6));
    CHECK(rig.ok);
    CHECK(rig.control->set_workloads(workload_bit(Workload::Compute)) == SmuStatus::NotSupported);
    CHECK(rig.fw->sent.empty());
  }
}

void test_apu_limits() {
  {
    SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 400, 1700) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Uclk, 800, 1600) == SmuStatus::Ok);   // through the FCLK pair
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Socclk, 300, 1000) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Vclk, 200, 900) == SmuStatus::Ok);    // unshifted
    CHECK(sent_is(rig, {rig.msg(Message::SetHardMinGfxClk, 400), rig.msg(Message::SetSoftMaxGfxClk, 1700),
                        rig.msg(Message::SetHardMinFclkByFreq, 800), rig.msg(Message::SetSoftMaxFclkByFreq, 1600),
                        rig.msg(Message::SetHardMinSocclkByFreq, 300), rig.msg(Message::SetSoftMaxSocclkByFreq, 1000),
                        rig.msg(Message::SetHardMinVcn, 200), rig.msg(Message::SetSoftMaxVcn, 900)}));
    rig.fw->sent.clear();
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Dclk, 200, 900) == SmuStatus::NotSupported);   // no DCLK limit
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Ispiclk, 200, 0) == SmuStatus::NotSupported);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 400, 1700, 1) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
  }
  {
    SwsmuRig rig(Chip::Other, ip(11, 5, 0));   // Van Gogh: VCLK << 16, DCLK unshifted
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Vclk, 200, 900) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Dclk, 150, 800) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Mclk, 150, 800) == SmuStatus::NotSupported);
    CHECK(sent_is(rig, {rig.msg(Message::SetHardMinVcn, 200u << 16), rig.msg(Message::SetSoftMaxVcn, 900u << 16),
                        rig.msg(Message::SetHardMinVcn, 150), rig.msg(Message::SetSoftMaxVcn, 800)}));
    // A failing minimum stops the maximum.
    rig.fw->sent.clear();
    rig.respond(Message::SetHardMinGfxClk, 0xFF);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 400, 1600) == SmuStatus::Failed);
    CHECK(rig.fw->sent.size() == 1);
  }
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 5));
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Fclk, 400, 1600) == SmuStatus::NotSupported);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Socclk, 400, 1600) == SmuStatus::NotSupported);
    CHECK(rig.fw->sent.empty());
  }
  {
    SwsmuRig rig(Chip::Other, ip(14, 0, 0));   // soft min gfx, VCN instances, ISP minimum, zero skipped
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 0, 2000) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Vclk, 300, 0, 1) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Dclk, 250, 700, 0) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Ispiclk, 400, 0) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Ispxclk, 500, 0) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxGfxClk, 2000), rig.msg(Message::SetHardMinVcn1, 300), rig.msg(Message::SetHardMinVcn0, 250),
                        rig.msg(Message::SetSoftMaxVcn0, 700), rig.msg(Message::SetHardMinIspiclkByFreq, 400),
                        rig.msg(Message::SetHardMinIspxclkByFreq, 500)}));
    rig.fw->sent.clear();
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Ispxclk, 500, 600) == SmuStatus::InvalidArgument);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Vclk, 300, 400, 2) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
  }
  {
    SwsmuRig rig(Chip::Other, ip(15, 0, 0), true);   // all soft, both ends always sent
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 0, 2000) == SmuStatus::Ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Fclk, 800, 1800) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMinGfxclk, 0), rig.msg(Message::SetSoftMaxGfxClk, 2000), rig.msg(Message::SetSoftMinFclk, 800),
                        rig.msg(Message::SetSoftMaxFclkByFreq, 1800)}));
  }
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 0));   // a dGPU
    CHECK(rig.ok);
    CHECK(rig.control->set_apu_clock_limits(ApuClock::Gfxclk, 400, 1700) == SmuStatus::NotSupported);
  }
}

void test_apu_overdrive() {
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 1));   // Yellow Carp
    CHECK(rig.ok);
    CHECK(rig.control->commit_apu_gfx_limits(600, 2200) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetHardMinGfxClk, 600), rig.msg(Message::SetSoftMaxGfxClk, 2200)}));
    CHECK(rig.control->commit_apu_gfx_limits(2300, 2200) == SmuStatus::InvalidArgument);
  }
  {
    SwsmuRig rig(Chip::Other, ip(15, 0, 0), true);
    CHECK(rig.ok);
    CHECK(rig.control->commit_apu_gfx_limits(600, 2200) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMinGfxclk, 600), rig.msg(Message::SetSoftMaxGfxClk, 2200)}));
  }
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 2));   // Aldebaran: the common soft range, MP1 13 rounding
    CHECK(rig.ok);
    const uint32_t gfx = rig.clock(Clock::Gfxclk);
    CHECK(rig.control->commit_apu_gfx_limits(500, 1700) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxByFreq, (gfx << 16) | 1701), rig.msg(Message::SetSoftMinByFreq, (gfx << 16) | 500)}));
  }
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 6));
    CHECK(rig.ok);
    const uint32_t uclk = rig.clock(Clock::Uclk), fclk = rig.clock(Clock::Fclk);
    ApuOverdrive od;
    od.gfx_min_mhz = 500;
    od.gfx_max_mhz = 2100;
    od.uclk_max_mhz = 1300;
    od.fclk_max_mhz = 1800;
    CHECK(rig.control->commit_apu_overdrive(od) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMinGfxclk, 500), rig.msg(Message::SetSoftMaxGfxClk, 2100),
                        rig.msg(Message::SetSoftMaxByFreq, (uclk << 16) | 1301), rig.msg(Message::SetSoftMaxByFreq, (fclk << 16) | 1801)}));
    rig.fw->sent.clear();
    ApuOverdrive only_max;
    only_max.gfx_max_mhz = 1900;
    CHECK(rig.control->commit_apu_overdrive(only_max) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMaxGfxClk, 1900)}));
    CHECK(rig.control->commit_apu_gfx_limits(1, 2) == SmuStatus::NotSupported);
  }
  {
    // Van Gogh CCLK: firmware and performance-level gates, (core << 20) | MHz.
    SwsmuRig rig(Chip::Other, ip(11, 5, 0));
    CHECK(rig.ok);
    rig.control->set_smu_version(0x43F1A00);
    CHECK(rig.control->set_cclk_limits(2, 1400, 3500, true) == SmuStatus::NotSupported);
    rig.control->set_smu_version(0x43F1B00);
    CHECK(rig.control->set_cclk_limits(2, 1400, 3500, false) == SmuStatus::NotSupported);
    CHECK(rig.control->set_cclk_limits(2, 1400, 3500, true) == SmuStatus::Ok);
    CHECK(rig.control->set_cclk_limits(4096, 1400, 3500, true) == SmuStatus::InvalidArgument);
    CHECK(sent_is(rig, {rig.msg(Message::SetSoftMinCclk, (2u << 20) | 1400), rig.msg(Message::SetSoftMaxCclk, (2u << 20) | 3500)}));
  }
  {
    // Cyan Skillfish: RequestGfxclk 1000..2000, VID = (1550 - mV) * 160 / 1000, 5118 = no override.
    SwsmuRig rig(Chip::CyanSkillfish2, ip(11, 0, 8));
    CHECK(rig.ok);
    CHECK(rig.control->request_gfxclk(999) == SmuStatus::InvalidArgument);
    CHECK(rig.control->request_gfxclk(2001) == SmuStatus::InvalidArgument);
    CHECK(rig.control->set_gfx_voltage(699) == SmuStatus::InvalidArgument);
    CHECK(rig.control->set_gfx_voltage(1130) == SmuStatus::InvalidArgument);
    CHECK(rig.fw->sent.empty());
    CHECK(rig.control->request_gfxclk(1500) == SmuStatus::Ok);
    CHECK(rig.control->set_gfx_voltage(700) == SmuStatus::Ok);
    CHECK(rig.control->set_gfx_voltage(1129) == SmuStatus::Ok);
    CHECK(rig.control->set_gfx_voltage(AmdFwSmuControl::kNoVoltageOverride) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::RequestGfxclk, 1500), rig.msg(Message::ForceGfxVid, 136), rig.msg(Message::ForceGfxVid, 67),
                        rig.msg(Message::UnforceGfxVid, 0)}));
  }
}

void test_gfxoff() {
  for (const IpVersion v : {ip(11, 0, 0), ip(11, 0, 5), ip(11, 0, 7), ip(11, 0, 9), ip(11, 0, 11), ip(11, 0, 12), ip(11, 0, 13), ip(11, 5, 0),
                            ip(11, 5, 2), ip(13, 0, 0), ip(13, 0, 1), ip(13, 0, 3), ip(13, 0, 4), ip(13, 0, 5), ip(13, 0, 7), ip(13, 0, 8),
                            ip(13, 0, 10), ip(13, 0, 11)}) {
    CHECK(AmdFwSmuControl::gfxoff_by_message(v));
  }
  for (const IpVersion v : {ip(11, 0, 2), ip(11, 0, 8), ip(12, 0, 0), ip(13, 0, 2), ip(13, 0, 6), ip(14, 0, 0), ip(14, 0, 2), ip(15, 0, 0)}) {
    CHECK(!AmdFwSmuControl::gfxoff_by_message(v));
  }
  SwsmuRig rig(Chip::Other, ip(13, 0, 7));
  CHECK(rig.ok);
  CHECK(rig.control->set_gfxoff(false) == SmuStatus::Ok);
  CHECK(rig.control->set_gfxoff(true) == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::DisallowGfxOff, 0), rig.msg(Message::AllowGfxOff, 0)}));
  SwsmuRig other(Chip::Other, ip(14, 0, 2));
  CHECK(other.ok);
  CHECK(other.control->set_gfxoff(true) == SmuStatus::NotSupported && other.fw->sent.empty());
}

void test_pcie() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  CHECK(rig.ok);
  const PcieLevel table[2] = {{0, 6}, {3, 6}};   // Gen1 x16, Gen4 x16
  const uint32_t msg = rig.number(Message::OverridePcieParameters);
  // Without PCIe DPM every level gets the capped maximum (Gen3 x8 slot).
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {2, 4}, false) == SmuStatus::Ok);
  CHECK(sent_is(rig, {{msg, (0u << 16) | (2u << 8) | 4}, {msg, (1u << 16) | (2u << 8) | 4}}));
  // With PCIe DPM only the levels the cap changed.
  rig.fw->sent.clear();
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {4, 6}, true) == SmuStatus::Ok);
  CHECK(rig.fw->sent.empty());
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {2, 6}, true) == SmuStatus::Ok);
  CHECK(sent_is(rig, {{msg, (1u << 16) | (2u << 8) | 6}}));
  rig.fw->sent.clear();
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {4, 3}, true) == SmuStatus::Ok);
  CHECK(sent_is(rig, {{msg, (0u << 16) | (0u << 8) | 3}, {msg, (1u << 16) | (3u << 8) | 3}}));
  // Bad indices and an empty table.
  rig.fw->sent.clear();
  const PcieLevel bad[1] = {{5, 6}};
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(bad, 1), {2, 4}, false) == SmuStatus::InvalidArgument);
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {2, 8}, false) == SmuStatus::InvalidArgument);
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {2, 0}, false) == SmuStatus::InvalidArgument);
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(), {2, 4}, false) == SmuStatus::InvalidArgument);
  CHECK(rig.fw->sent.empty());
  // A failure stops the remaining levels.
  rig.respond(Message::OverridePcieParameters, 0xFF);
  CHECK(rig.control->override_pcie(ArrayView<const PcieLevel>(table, 2), {2, 4}, false) == SmuStatus::Failed);
  CHECK(rig.fw->sent.size() == 1);
}

void test_hung_firmware() {
  // A hung PMFW: every control call returns Hung and nothing more is written.
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));
  CHECK(rig.ok);
  rig.respond(Message::GetEnabledSmuFeaturesHigh, 0xFFFFFFFF);
  uint64_t mask = 0;
  CHECK(rig.control->enabled_features(&mask) == SmuStatus::Hung);
  CHECK(rig.control->set_soft_max(Clock::Gfxclk, 1000) == SmuStatus::Hung);
  CHECK(rig.fw->sent.size() == 1);
}

}  // namespace

int main() {
  test_policy_flags();
  test_features_high_low();
  test_features_single_message();
  test_dpm_queries();
  test_soft_hard_limits();
  test_power_limit_and_source();
  test_workloads();
  test_apu_limits();
  test_apu_overdrive();
  test_gfxoff();
  test_pcie();
  test_hung_firmware();
  if (g_failed) {
    printf("AmdFwSmuControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuControlTest: all passed\n");
  return 0;
}
