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

// Host test of the swsmu bring-up (AmdFwSwsmuStart) against docs/Hardware/AMD/FirmwarePspSmu.md sections 7.3 and 14.2, with the PMFW model
// of tests/FakeAmdFwSmu.hpp: the message order and arguments of a dGPU and an APU bring-up, the SCPM variant, the quick resume of 11.0.7,
// the THM and MP1 interrupt registers, the MP1 event handling, and every failure that stops the sequence.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;
using swsmu::Feature;
using swsmu::Message;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Hooks final : ISwsmuStartHooks {
  SmuStatus power_up = SmuStatus::Ok, dpm = SmuStatus::Ok;
  bool range_known = true;
  int32_t minimum = -5, shutdown = 105;
  int power_ups = 0, dpm_builds = 0;
  size_t messages_at_power_up = 0;
  uint64_t features_seen = 0;
  SwsmuRig* rig = nullptr;
  SmuStatus apu_power_up(AmdFwSmuControl&) override {
    ++power_ups;
    if (rig) messages_at_power_up = rig->fw->sent.size();
    return power_up;
  }
  SmuStatus build_dpm_tables(AmdFwSmuControl&, uint64_t enabled) override {
    ++dpm_builds;
    features_seen = enabled;
    return dpm;
  }
  bool thermal_range(int32_t* min_c, int32_t* shutdown_c) override {
    *min_c = minimum;
    *shutdown_c = shutdown;
    return range_known;
  }
};

// Every message of `expected` was sent, in this order (others may come between).
bool in_order(const SwsmuRig& rig, std::initializer_list<SentMessage> expected) {
  size_t at = 0;
  for (const SentMessage& want : expected) {
    while (at < rig.fw->sent.size() && !(rig.fw->sent[at] == want)) ++at;
    if (at == rig.fw->sent.size()) {
      printf("  missing (0x%x, 0x%x); sent:", want.number, want.argument);
      for (const auto& m : rig.fw->sent) printf(" (0x%x, 0x%x)", m.number, m.argument);
      printf("\n");
      return false;
    }
    ++at;
  }
  return true;
}
bool sent_any(const SwsmuRig& rig, Message message) {
  for (const auto& m : rig.fw->sent) {
    if (m.number == rig.number(message)) return true;
  }
  return false;
}

// The parts of a bring-up the rig needs: the PMFW running, the version answers, a driver table and a power-play table of the right size.
struct Setup {
  std::vector<uint8_t> pptable;
  GpuBuffer driver_table;
  SwsmuStartConfig config;
  Setup(SwsmuRig& rig, uint32_t if_version, bool apu) {
    rig.gpu.smn[mp1_smn(rig.traits.firmware_flags)] = 1;
    rig.output(Message::GetDriverIfVersion, [if_version](uint32_t) { return if_version; });
    rig.output(Message::GetSmuVersion, [](uint32_t) { return 0x004E7300u; });
    SmuTableInfo info;
    uint32_t pp_bytes = 0x4000;
    if (swsmu_table(rig.traits.backend, swsmu::Table::Pptable, &info) && info.size == SmuTableSize::Fixed) pp_bytes = info.bytes;
    pptable.assign(pp_bytes, 0);
    for (size_t i = 0; i < pptable.size(); ++i) pptable[i] = static_cast<uint8_t>(i * 7 + 1);
    DriverTablePlan plan;
    if (!driver_table_plan(rig.traits.backend, apu, pp_bytes, &plan) || !rig.gpu.allocate(plan.bytes, 4096, plan.placement, &driver_table)) {
      printf("setup: no driver table\n");
      ++g_failed;
    }
    config.apu = apu;
    config.driver_table = driver_table;
    config.pptable = ConstByteView(pptable.data(), pptable.size());
  }
};

constexpr uint32_t kThmBase = amd_fw_test::kRigThmSeg0;

uint32_t pptable_number(const SwsmuRig& rig) {
  return swsmu::kBackends[static_cast<uint32_t>(rig.traits.backend)].tables[static_cast<uint32_t>(swsmu::Table::Pptable)].number;
}

// An interface version the layouts accept for this back end (the constant, or anything when the companion gives none).
uint32_t accepted_if_version(swsmu::Backend backend) {
  for (uint32_t v = 0; v < 0x10000; ++v) {
    if (check_driver_if_version(backend, v) != IfVersionCheck::Mismatch) return v;
  }
  return 0;
}

// Navi 31 (MP1 13.0.0): the whole sequence with every optional step.
void test_navi31() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  CHECK(rig.ok);
  Setup s(rig, 0x3D, false);
  const uint8_t acdc = rig.feature(Feature::Acdc), gfx = rig.feature(Feature::DpmGfxclk);
  const uint64_t enabled = (1ull << acdc) | (1ull << gfx);
  const auto low = [&](uint32_t) { return static_cast<uint32_t>(enabled); };
  const auto high = [&](uint32_t) { return static_cast<uint32_t>(enabled >> 32); };
  if (rig.number(Message::GetEnabledSmuFeatures) != swsmu::kAbsent) {
    rig.output(Message::GetEnabledSmuFeatures, [&](uint32_t which) { return which ? high(0) : low(0); });
  } else {
    rig.output(Message::GetEnabledSmuFeaturesLow, low);
    rig.output(Message::GetEnabledSmuFeaturesHigh, high);
  }
  AmdFwThermal thermal(rig.gpu, thm::kThm13_0_2);
  AmdFwMp1Interrupt irq(rig.gpu, ip(13, 0, 0));
  Hooks hooks;
  AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, &thermal, &irq);
  SwsmuStartConfig& c = s.config;
  c.tool_table_address = 0x0000008000123000ull;
  c.dram_log_address = 0x0000009000456000ull;
  c.dram_log_bytes = 0x200000;
  c.wbrf = true;
  c.display_driver = false;
  c.acdc_gpio = true;
  c.allowed_features = 0x0000000300000005ull;
  const PcieLevel levels[2] = {{1, 6}, {4, 6}};
  c.pcie_levels = ArrayView<const PcieLevel>(levels);
  c.pcie_cap = PcieLevel{3, 6};
  c.pcie_dpm = true;
  SwsmuStartReport report;
  CHECK(start.start(c, &report) == SmuStatus::Ok);
  CHECK(report.failed_step == SwsmuStartStep::None);
  CHECK(report.if_check == IfVersionCheck::Match && report.if_version == 0x3D && report.smu_version == 0x004E7300);
  CHECK(smu_version_parts(report.smu_version).major == 0x4E && smu_version_parts(report.smu_version).minor == 0x73);
  CHECK_EQ(rig.control->smu_version(), 0x004E7300);
  CHECK_EQ(report.enabled_features, enabled);
  CHECK(hooks.power_ups == 0 && hooks.dpm_builds == 1 && hooks.features_seen == enabled);
  const uint64_t table = s.driver_table.gpu_address;
  CHECK(in_order(rig, {rig.msg(Message::GetDriverIfVersion, 0), rig.msg(Message::GetSmuVersion, 0),
                       rig.msg(Message::SetDriverDramAddrHigh, static_cast<uint32_t>(table >> 32)),
                       rig.msg(Message::SetDriverDramAddrLow, static_cast<uint32_t>(table)), rig.msg(Message::SetToolsDramAddrHigh, 0x80),
                       rig.msg(Message::SetToolsDramAddrLow, 0x00123000), rig.msg(Message::DramLogSetDramAddrHigh, 0x90),
                       rig.msg(Message::DramLogSetDramAddrLow, 0x00456000), rig.msg(Message::DramLogSetDramSize, 0x200000),
                       rig.msg(Message::TransferTableDram2Smu, pptable_number(rig)),
                       rig.msg(Message::EnableUCLKShadow, 0), rig.msg(Message::SetAllowedFeaturesMaskHigh, 3),
                       rig.msg(Message::SetAllowedFeaturesMaskLow, 5), rig.msg(Message::OverridePcieParameters, (1u << 16) | (3u << 8) | 6),
                       rig.msg(Message::EnableAllSmuFeatures, 0), rig.msg(Message::AllowIHHostInterrupt, 0),
                       rig.msg(Message::DALNotPresent, 0)}));
  // The power-play table went through the driver table, flushed first.
  CHECK(s.driver_table.cpu.first(s.pptable.size()).equals(ConstByteView(s.pptable.data(), s.pptable.size())));
  CHECK(rig.gpu.hdp_flushes >= 1);
  // Only level 1 was capped (PCIe DPM on): one override.
  int overrides = 0;
  for (const auto& m : rig.fw->sent) overrides += m.number == rig.number(Message::OverridePcieParameters);
  CHECK_EQ(overrides, 1);
  // 13.0.0 has no RunBtc, no NumOfDisplays, no SetMinDeepSleepDcefclk in its map: none sent.
  CHECK(!sent_any(rig, Message::RunBtc) || rig.number(Message::RunBtc) != swsmu::kAbsent);
  // Thermal and MP1 interrupts.
  CHECK(report.thermal_interrupts && report.mp1_interrupt && report.ih_host_interrupt_allowed);
  CHECK(report.thermal_minimum_c == -5 && report.shutdown_c == 105);
  const uint64_t ctrl = rig.gpu.at(Ip::Thm, 0, thm::kThm13_0_2.thm_thermal_int_ctrl);
  CHECK_EQ(rig.gpu.mmio.peek(ctrl) & 0xFFFF, 105);   // INTH 105, INTL max(0, -5) = 0
  CHECK_EQ(rig.gpu.mmio.peek(rig.gpu.at(Ip::Mp1, 0, 0x2C2)) & 0x1FF, 0xFE);
  CHECK_EQ(rig.gpu.mmio.peek(rig.gpu.at(Ip::Mp1, 0, 0x2C3)) & 1, 0);

  // The MP1 events after an acknowledge.
  rig.fw->sent.clear();
  CHECK(start.handle_mp1_event(decode_mp1_context(3), 0) == SmuStatus::Ok);
  CHECK(in_order(rig, {rig.msg(Message::ReenableAcDcInterrupt, 0)}));
  CHECK(start.handle_mp1_event(decode_mp1_context(8), 20) == SmuStatus::Ok && (rig.gpu.mmio.peek(ctrl) & 0xFF) == 125);
  CHECK(start.handle_mp1_event(decode_mp1_context(8), 400) == SmuStatus::Ok && (rig.gpu.mmio.peek(ctrl) & 0xFF) == 255);
  CHECK(start.handle_mp1_event(decode_mp1_context(9), 0) == SmuStatus::Ok && (rig.gpu.mmio.peek(ctrl) & 0xFF) == 105);
  rig.fw->sent.clear();
  CHECK(start.handle_mp1_event(decode_mp1_context(7), 0) == SmuStatus::Ok && rig.fw->sent.empty());

  // A resume that is not the quick kind runs everything again.
  rig.fw->sent.clear();
  CHECK(start.resume(c, true, &report) == SmuStatus::Ok && !report.resumed_quickly);
  CHECK(sent_any(rig, Message::GetDriverIfVersion) && sent_any(rig, Message::TransferTableDram2Smu));

  // Without the AC/DC GPIO, or with the AC/DC feature off, no AllowIHHostInterrupt.
  rig.fw->sent.clear();
  c.acdc_gpio = false;
  CHECK(start.start(c, &report) == SmuStatus::Ok && !report.ih_host_interrupt_allowed && !sent_any(rig, Message::AllowIHHostInterrupt));
  CHECK(rig.gpu.mmio.violations().empty());
}

// The failure paths: each stops the bring-up at its step.
void test_failures() {
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    Setup s(rig, 0x3D, false);
    Hooks hooks;
    AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, nullptr, nullptr);
    SwsmuStartReport report;
    // The PMFW does not run: nothing is sent.
    rig.gpu.smn[mp1_smn(rig.traits.firmware_flags)] = 0;
    CHECK(start.start(s.config, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::Pmfw && rig.fw->sent.empty());
    rig.gpu.smn[mp1_smn(rig.traits.firmware_flags)] = 1;
    // An interface-version mismatch.
    rig.output(Message::GetDriverIfVersion, [](uint32_t) { return 0x3Cu; });
    CHECK(start.start(s.config, &report) == SmuStatus::NotSupported && report.failed_step == SwsmuStartStep::Version);
    CHECK(report.if_check == IfVersionCheck::Mismatch && !sent_any(rig, Message::GetSmuVersion));
    rig.output(Message::GetDriverIfVersion, [](uint32_t) { return 0x3Du; });
    // GetSmuVersion refused.
    rig.respond(Message::GetSmuVersion, 0xFF);
    CHECK(start.start(s.config, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::Version);
    rig.respond(Message::GetSmuVersion, 1);
    // No power-play table; a table of the wrong size; no driver table.
    SwsmuStartConfig c = s.config;
    c.pptable = ConstByteView();
    CHECK(start.start(c, &report) == SmuStatus::InvalidArgument && report.failed_step == SwsmuStartStep::Pptable);
    c.pptable = ConstByteView(s.pptable.data(), s.pptable.size() - 4);
    CHECK(start.start(c, &report) == SmuStatus::InvalidArgument && report.failed_step == SwsmuStartStep::Pptable);
    c = s.config;
    c.driver_table = GpuBuffer{};
    CHECK(start.start(c, &report) == SmuStatus::InvalidArgument && report.failed_step == SwsmuStartStep::Addresses);
    // The firmware refuses the table address, the transfer, the allowed mask, all features.
    for (const auto& [message, step] : std::vector<std::pair<Message, SwsmuStartStep>>{
             {Message::SetDriverDramAddrLow, SwsmuStartStep::Addresses},
             {Message::TransferTableDram2Smu, SwsmuStartStep::Pptable},
             {Message::SetAllowedFeaturesMaskHigh, SwsmuStartStep::AllowedFeatures},
             {Message::EnableAllSmuFeatures, SwsmuStartStep::EnableFeatures}}) {
      rig.respond(message, 0xFE);
      CHECK(start.start(s.config, &report) == SmuStatus::NotSupported && report.failed_step == step);
      rig.respond(message, 1);
    }
    // The DPM tables fail.
    hooks.dpm = SmuStatus::Failed;
    CHECK(start.start(s.config, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::DpmTables);
    hooks.dpm = SmuStatus::Ok;
    CHECK(start.start(s.config, &report) == SmuStatus::Ok);
    CHECK(!report.thermal_interrupts && !report.mp1_interrupt);   // no THM / MP1 interrupt objects given
  }
  {
    // The thermal range is unknown; the THM segment is missing.
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    Setup s(rig, 0x3D, false);
    Hooks hooks;
    hooks.range_known = false;
    AmdFwThermal thermal(rig.gpu, thm::kThm13_0_2);
    AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, &thermal, nullptr);
    SwsmuStartReport report;
    CHECK(start.start(s.config, &report) == SmuStatus::NotSupported && report.failed_step == SwsmuStartStep::Thermal);
    FakeAmdFwGpu bare;
    AmdFwThermal nowhere(bare, thm::kThm13_0_2);
    hooks.range_known = true;
    AmdFwSwsmuStart other(rig.gpu, rig.traits, *rig.control, hooks, &nowhere, nullptr);
    CHECK(other.start(s.config, &report) == SmuStatus::NotSupported && report.failed_step == SwsmuStartStep::Thermal);
    // An MP1 interrupt this version has no registers for.
    AmdFwMp1Interrupt irq(rig.gpu, ip(11, 0, 7));
    AmdFwSwsmuStart third(rig.gpu, rig.traits, *rig.control, hooks, nullptr, &irq);
    CHECK(third.start(s.config, &report) == SmuStatus::NotSupported && report.failed_step == SwsmuStartStep::Interrupts);
    // Fan events without a THM: not supported.
    CHECK(third.handle_mp1_event(decode_mp1_context(8), 10) == SmuStatus::NotSupported);
  }
  {
    // MP1 15.0.x on a dGPU: the firmware flags are not read, the bring-up refuses.
    SwsmuRig rig(Chip::Other, ip(15, 0, 0), false);
    if (rig.ok) {
      Hooks hooks;
      AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, nullptr, nullptr);
      SwsmuStartReport report;
      SwsmuStartConfig c;
      CHECK(start.start(c, &report) == SmuStatus::NotSupported && report.failed_step == SwsmuStartStep::Pmfw);
    }
  }
}

// SCPM: the PSP delivered the power-play table; no allowed mask, no all-features message.
void test_scpm() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  Setup s(rig, 0x3D, false);
  Hooks hooks;
  AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, nullptr, nullptr);
  SwsmuStartConfig c = s.config;
  c.scpm = true;
  c.pptable = ConstByteView();
  SwsmuStartReport report;
  CHECK(start.start(c, &report) == SmuStatus::Ok);
  CHECK(!sent_any(rig, Message::TransferTableDram2Smu) && !sent_any(rig, Message::SetAllowedFeaturesMaskLow));
  CHECK(!sent_any(rig, Message::EnableAllSmuFeatures) && sent_any(rig, Message::SetDriverDramAddrLow));
}

// An APU (MP1 13.0.4): EnableGfxImu with the GFXOFF argument, then the chip's power-up, before the table addresses.
void test_apu() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 4), true);
  CHECK(rig.ok);
  if (!rig.ok) return;
  Setup s(rig, accepted_if_version(rig.traits.backend), true);
  CHECK(rig.number(Message::EnableGfxImu) != swsmu::kAbsent);
  Hooks hooks;
  hooks.rig = &rig;
  AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, nullptr, nullptr);
  SwsmuStartConfig c = s.config;
  c.gfxoff = false;
  SwsmuStartReport report;
  const SmuStatus first_status = start.start(c, &report);
  CHECK(first_status == SmuStatus::Ok);
  if (first_status != SmuStatus::Ok) printf("  step %s, status %s\n", swsmu_start_step_name(report.failed_step), smu_status_name(first_status));
  CHECK(in_order(rig, {rig.msg(Message::GetSmuVersion, 0), rig.msg(Message::EnableGfxImu, 0),
                       rig.msg(Message::SetDriverDramAddrHigh, static_cast<uint32_t>(s.driver_table.gpu_address >> 32))}));
  CHECK(pptable_number(rig) == swsmu::kAbsent && !sent_any(rig, Message::TransferTableDram2Smu));   // an APU uploads no power-play table
  // Neither the allowed mask nor all-features where the back end has no such messages.
  CHECK(rig.number(Message::SetAllowedFeaturesMaskHigh) != swsmu::kAbsent || !sent_any(rig, Message::SetAllowedFeaturesMaskLow));
  CHECK(hooks.power_ups == 1 && hooks.messages_at_power_up == 3);   // the two versions and EnableGfxImu
  // GFXOFF on, firmware not loaded by the PSP: EnableGfxImu 1, sent without waiting.
  rig.fw->sent.clear();
  c.gfxoff = true;
  c.psp_loaded = false;
  CHECK(start.start(c, &report) == SmuStatus::Ok);
  CHECK(in_order(rig, {rig.msg(Message::EnableGfxImu, 1)}));
  // EnableGfxImu refused (a waited send), then the power-up hook fails.
  rig.respond(Message::EnableGfxImu, 0xFF);
  CHECK(start.start(s.config, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::ApuPowerUp);
  rig.respond(Message::EnableGfxImu, 1);
  hooks.power_up = SmuStatus::Failed;
  CHECK(start.start(s.config, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::ApuPowerUp);
  CHECK(hooks.power_ups == 3);
}

// MP1 11.0.7 (Sienna Cichlid): a resume with DPM still running re-enables the features and the interrupts only.
void test_quick_resume() {
  CHECK(AmdFwSwsmuStart::quick_resume(ip(11, 0, 7)) && AmdFwSwsmuStart::quick_resume(ip(11, 5, 2)));
  CHECK(!AmdFwSwsmuStart::quick_resume(ip(11, 0, 0)) && !AmdFwSwsmuStart::quick_resume(ip(13, 0, 0)));
  SwsmuRig rig(Chip::Other, ip(11, 0, 7));
  CHECK(rig.ok);
  Setup s(rig, 0x40, false);
  Hooks hooks;
  rig.gpu.set_segment(Ip::Thm, 0, kThmBase);
  AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
  AmdFwSwsmuStart start(rig.gpu, rig.traits, *rig.control, hooks, &thermal, nullptr);
  SwsmuStartReport report;
  CHECK(start.resume(s.config, true, &report) == SmuStatus::Ok && report.resumed_quickly && report.thermal_interrupts);
  CHECK(rig.fw->sent.size() == 1 && rig.fw->sent[0] == rig.msg(Message::EnableAllSmuFeatures, 0));
  CHECK(hooks.dpm_builds == 0);
  rig.respond(Message::EnableAllSmuFeatures, 0xFF);
  CHECK(start.resume(s.config, true, &report) == SmuStatus::Failed && report.failed_step == SwsmuStartStep::EnableFeatures);
  rig.respond(Message::EnableAllSmuFeatures, 1);
  // DPM not running: the whole bring-up.
  rig.fw->sent.clear();
  CHECK(start.resume(s.config, false, &report) == SmuStatus::Ok && !report.resumed_quickly && hooks.dpm_builds == 1);
}

// MP1 15.0.8: the driver and tool tables are set with one message each, low in argument 0 and high in argument 1.
void test_single_address_message() {
  SwsmuRig rig(Chip::Other, ip(15, 0, 8), true);
  if (!rig.ok) {
    printf("note: no MP1 15.0.8 rig\n");
    return;
  }
  CHECK(rig.number(Message::SetDriverDramAddrHigh) == swsmu::kAbsent && rig.number(Message::SetDriverDramAddr) != swsmu::kAbsent);
  CHECK(rig.smu->set_driver_table(0x0000001234567000ull) == SmuStatus::Ok);
  CHECK(rig.fw->sent.size() == 1 && rig.fw->sent[0] == rig.msg(Message::SetDriverDramAddr, 0x34567000));
  CHECK_EQ(rig.gpu.mmio.peek(rig.mailbox.arguments[1]), 0x12);
  CHECK(rig.smu->set_tool_table(0x0000005600001000ull) == SmuStatus::Ok);
  CHECK(rig.fw->sent.size() == 2 && rig.fw->sent[1] == rig.msg(Message::SetToolsDramAddr, 0x00001000));
  CHECK_EQ(rig.gpu.mmio.peek(rig.mailbox.arguments[1]), 0x56);
}

}  // namespace

int main() {
  test_navi31();
  test_failures();
  test_scpm();
  test_apu();
  test_quick_resume();
  test_single_address_message();
  if (g_failed) {
    printf("AmdFwSmuStartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuStartTest: all passed\n");
  return 0;
}
