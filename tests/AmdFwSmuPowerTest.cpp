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

// Host test of AmdFwSmuPower against docs/Hardware/AMD/FirmwarePspSmu.md sections 15.8 to 15.10: BACO / BAMACO entry and exit per MP1
// version (THM_BACO_CNTL bit 31 and the bit 8 poll on MP1 11, the BIOS scratch clears, the 10 ms waits), ArmD3, the mode-1 reset through the
// SMU or the debug mailbox with the RAS bit gates and waits, the mode-2 reset (asynchronous on the 13.0.6 class), the notices, and the
// suspend decision table.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::kRigThmSeg0;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;
using swsmu::Backend;
using swsmu::Feature;
using swsmu::Message;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch0 = 0x5C9;   // BIOS_SCRATCH_0 of the legacy images (AtomBios.md 5.1)
constexpr uint64_t kScratch6 = (kScratch0 + 6) * 4, kScratch7 = (kScratch0 + 7) * 4;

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

void test_entry_plans() {
  BacoEntryPlan p = baco_entry_plan(ip(11, 0, 0), false, false);
  CHECK(p.supported && p.set_thm_bit31 && p.argument == 0 && p.poll_exit);
  p = baco_entry_plan(ip(11, 0, 0), false, true);
  CHECK(p.supported && !p.set_thm_bit31 && p.argument == 1);
  CHECK(!baco_entry_plan(ip(11, 0, 0), true, false).supported);   // no BAMACO before Sienna Cichlid
  for (const IpVersion v : {ip(11, 0, 7), ip(11, 0, 11), ip(11, 0, 12), ip(11, 0, 13)}) {
    p = baco_entry_plan(v, true, true);
    CHECK(p.supported && !p.set_thm_bit31 && p.argument == 2 && p.poll_exit);
    CHECK(baco_entry_plan(v, false, false).argument == 0);
  }
  p = baco_entry_plan(ip(13, 0, 0), true, false);
  CHECK(p.supported && !p.set_thm_bit31 && p.argument == 2 && !p.poll_exit);
  CHECK(baco_entry_plan(ip(14, 0, 2), false, true).argument == 0);
  CHECK(!baco_entry_plan(ip(12, 0, 0), false, false).supported);
  CHECK(baco_usable(true, false, false) && baco_usable(true, true, true));
  CHECK(!baco_usable(true, true, false) && !baco_usable(false, false, false));
}

void test_baco_mp1_11() {
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));
  CHECK(rig.ok);
  const thm::ThmLayout* thm = thm_layout(ip(11, 0, 2));
  CHECK(thm != nullptr);
  const uint64_t baco = 4 * (uint64_t{kRigThmSeg0} + thm->thm_baco_cntl);
  rig.gpu.mmio.poke(baco, 0x5);
  rig.gpu.mmio.poke(kScratch6, 0x1234);
  rig.gpu.mmio.poke(kScratch7, 0x5678);
  AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, thm, nullptr, kScratch0);
  const uint64_t before = rig.time.now_us();
  CHECK(power.enter_baco(false, false) == SmuStatus::Ok);
  CHECK_EQ(rig.gpu.mmio.peek(baco), 0x80000005u);
  CHECK(rig.time.now_us() - before >= kBacoEnterDelayUs);
  // The exit polls bit 8 until the firmware clears it (after three reads here).
  rig.gpu.mmio.poke(baco, kThmBacoCntlExitInProgress);
  int reads = 0;
  rig.gpu.mmio.define(baco).on_read([&](uint64_t v) { return ++reads > 3 ? (v & ~uint64_t{kThmBacoCntlExitInProgress}) : v; });
  CHECK(power.exit_baco() == SmuStatus::Ok);
  CHECK(rig.gpu.mmio.peek(kScratch6) == 0 && rig.gpu.mmio.peek(kScratch7) == 0);
  CHECK(reads == 4);
  CHECK(sent_is(rig, {rig.msg(Message::EnterBaco, 0), rig.msg(Message::ExitBaco, 0)}));
  // A bit that never clears: 100 polls of 1 ms, then Timeout.
  rig.gpu.mmio.define(baco).on_read([](uint64_t v) { return v | kThmBacoCntlExitInProgress; });
  const uint64_t start = rig.time.now_us();
  CHECK(power.exit_baco() == SmuStatus::Timeout);
  CHECK(rig.time.now_us() - start >= kBacoExitPolls * kBacoExitPollUs);
  // With RAS: EnterBaco 1, no THM write.
  rig.gpu.mmio.define(baco).on_read([](uint64_t v) { return v; });
  rig.gpu.mmio.poke(baco, 0);
  rig.fw->sent.clear();
  CHECK(power.enter_baco(false, true) == SmuStatus::Ok);
  CHECK(rig.gpu.mmio.peek(baco) == 0);
  CHECK(sent_is(rig, {rig.msg(Message::EnterBaco, 1)}));
  // BAMACO is refused here, before any write.
  rig.fw->sent.clear();
  CHECK(power.enter_baco(true, false) == SmuStatus::NotSupported && rig.fw->sent.empty());
  // A failing EnterBaco does not wait.
  rig.respond(Message::EnterBaco, 0xFF);
  const uint64_t t = rig.time.now_us();
  CHECK(power.enter_baco(false, true) == SmuStatus::Failed);
  CHECK(rig.time.now_us() == t);
  // Without a THM layout the bit-31 path cannot run.
  AmdFwSmuPower no_thm(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
  rig.fw->sent.clear();
  CHECK(no_thm.enter_baco(false, false) == SmuStatus::NotSupported && rig.fw->sent.empty());
}

void test_baco_arcturus() {
  SwsmuRig rig(Chip::Arcturus, ip(11, 0, 2));
  CHECK(rig.ok);
  const uint64_t baco = 4 * (uint64_t{kRigThmSeg0} + kThmBacoCntlArcturus);
  AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, thm_layout(ip(9, 0, 0)), nullptr, kScratch0);
  CHECK(power.enter_baco(false, false) == SmuStatus::Ok);
  CHECK_EQ(rig.gpu.mmio.peek(baco), kThmBacoCntlEntry);
  CHECK(power.baco_reset(false) == SmuStatus::Ok);
  CHECK(sent_is(rig, {rig.msg(Message::EnterBaco, 0), rig.msg(Message::EnterBaco, 0), rig.msg(Message::ExitBaco, 0)}));
}

void test_baco_mp1_13() {
  SwsmuRig rig(Chip::Other, ip(13, 0, 0));
  CHECK(rig.ok);
  rig.gpu.mmio.poke(kScratch6, 0xAA);
  rig.gpu.mmio.poke(kScratch7, 0xBB);
  AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, thm_layout(ip(13, 0, 2)), nullptr, kScratch0);
  CHECK(power.enter_baco(true, false) == SmuStatus::Ok);
  CHECK(power.exit_baco() == SmuStatus::Ok);
  CHECK(rig.gpu.mmio.peek(kScratch6) == 0 && rig.gpu.mmio.peek(kScratch7) == 0);
  CHECK(sent_is(rig, {rig.msg(Message::EnterBaco, 2), rig.msg(Message::ExitBaco, 0)}));
  // ArmD3 for runtime PM with audio, and its exit (10 ms, then ULPS).
  rig.fw->sent.clear();
  CHECK(power.arm_d3(BacoSequence::Bamaco) == SmuStatus::Ok);
  const uint64_t t = rig.time.now_us();
  CHECK(power.arm_d3_exit() == SmuStatus::Ok);
  CHECK(rig.time.now_us() - t >= kBacoEnterDelayUs);
  CHECK(sent_is(rig, {rig.msg(Message::ArmD3, 2), rig.msg(Message::ArmD3, 3)}));
  // A BIOS scratch base outside the BAR.
  AmdFwSmuPower bad(rig.gpu, rig.time, *rig.control, nullptr, nullptr, 0x40000000);
  CHECK(bad.exit_baco() == SmuStatus::InvalidArgument);
}

void test_mode1() {
  {
    // Sienna Cichlid: Mode1Reset, 500 ms, the mailbox starts over.
    SwsmuRig rig(Chip::Other, ip(11, 0, 7));
    CHECK(rig.ok);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    const uint64_t t = rig.time.now_us();
    CHECK(power.mode1_reset(false) == SmuStatus::Ok);
    CHECK(rig.time.now_us() - t >= kMode1WaitUs);
    CHECK(sent_is(rig, {rig.msg(Message::Mode1Reset, 0)}));
  }
  {
    // 13.0.0: the debug mailbox, message 2; the RAS bit from PMFW 0x004E4D00.
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    CHECK(rig.ok && rig.traits.has_debug_mailbox);
    ResolvedMailbox debug;
    CHECK(resolve_mailbox(rig.gpu, rig.traits.debug, &debug));
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, &debug, kScratch0);
    CHECK(AmdFwSmuPower::mode1_by_debug_mailbox(ip(13, 0, 0)) && !AmdFwSmuPower::mode1_by_debug_mailbox(ip(13, 0, 7)));
    rig.control->set_smu_version(0x004E4C00);
    rig.gpu.mmio.clear_log();
    uint64_t t = rig.time.now_us();
    CHECK(power.mode1_reset(true) == SmuStatus::Ok);
    CHECK(rig.time.now_us() - t >= kMode1WaitUs && rig.time.now_us() - t < kMode1WaitSmu14Us);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], 0}, {debug.message, 2}, {debug.response, 0}}));
    rig.control->set_smu_version(0x004E4D00);
    rig.gpu.mmio.clear_log();
    CHECK(power.mode1_reset(true) == SmuStatus::Ok);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], kDebugMode1RasFatal}, {debug.message, 2}, {debug.response, 0}}));
    rig.gpu.mmio.clear_log();
    CHECK(power.mode1_reset(false) == SmuStatus::Ok);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], 0}, {debug.message, 2}, {debug.response, 0}}));
    CHECK(rig.fw->sent.empty());   // nothing through the message mailbox
    // Without the debug mailbox resolved.
    AmdFwSmuPower none(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    CHECK(none.mode1_reset(false) == SmuStatus::NotSupported);
    (void)t;
  }
  {
    // 13.0.10: the RAS bit from 0x00501C00.
    SwsmuRig rig(Chip::Other, ip(13, 0, 10));
    CHECK(rig.ok);
    ResolvedMailbox debug;
    CHECK(resolve_mailbox(rig.gpu, rig.traits.debug, &debug));
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, &debug, kScratch0);
    rig.control->set_smu_version(0x00501B00);
    rig.gpu.mmio.clear_log();
    CHECK(power.mode1_reset(true) == SmuStatus::Ok);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], 0}, {debug.message, 2}, {debug.response, 0}}));
    rig.control->set_smu_version(0x00501C00);
    rig.gpu.mmio.clear_log();
    CHECK(power.mode1_reset(true) == SmuStatus::Ok);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], kDebugMode1RasFatal}, {debug.message, 2}, {debug.response, 0}}));
  }
  {
    // 14.0.2: no RAS bit, 1000 ms.
    SwsmuRig rig(Chip::Other, ip(14, 0, 2));
    CHECK(rig.ok);
    ResolvedMailbox debug;
    CHECK(resolve_mailbox(rig.gpu, rig.traits.debug, &debug));
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, &debug, kScratch0);
    rig.control->set_smu_version(0xFFFFFFFF);
    rig.gpu.mmio.clear_log();
    const uint64_t t = rig.time.now_us();
    CHECK(power.mode1_reset(true) == SmuStatus::Ok);
    CHECK(rig.time.now_us() - t >= kMode1WaitSmu14Us);
    CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], 0}, {debug.message, 2}, {debug.response, 0}}));
  }
  {
    // Renoir (MP1 12): no mode-1 path here.
    SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
    CHECK(rig.ok);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    CHECK(power.mode1_reset(false) == SmuStatus::NotSupported && rig.fw->sent.empty());
  }
  {
    // A failing Mode1Reset does not wait.
    SwsmuRig rig(Chip::Other, ip(11, 0, 7));
    CHECK(rig.ok);
    rig.respond(Message::Mode1Reset, 0xFF);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    const uint64_t t = rig.time.now_us();
    CHECK(power.mode1_reset(false) == SmuStatus::Failed);
    CHECK(rig.time.now_us() - t < kMode1WaitUs);
  }
}

void test_mode2_and_notices() {
  {
    // 13.0.6: GfxDeviceDriverReset 2, asynchronous (no response awaited), 200 ms, restore PCI config.
    SwsmuRig rig(Chip::Other, ip(13, 0, 6));
    CHECK(rig.ok);
    rig.fw->answer = false;
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    bool restore = false;
    const uint64_t t = rig.time.now_us();
    CHECK(power.mode2_reset(&restore) == SmuStatus::Ok);
    CHECK(restore);
    CHECK(rig.time.now_us() - t >= kMode2AsyncWaitUs);
    CHECK(sent_is(rig, {rig.msg(Message::GfxDeviceDriverReset, 2)}));
  }
  {
    SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
    CHECK(rig.ok);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    bool restore = true;
    CHECK(power.mode2_reset(&restore) == SmuStatus::Ok);
    CHECK(!restore);
    CHECK(sent_is(rig, {rig.msg(Message::GfxDeviceDriverReset, 2)}));
    // Waits for the response: no answer is a timeout.
    rig.fw->answer = false;
    CHECK(power.mode2_reset(&restore) == SmuStatus::Timeout);
  }
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 6));
    CHECK(rig.ok);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    CHECK(power.reset_recovery() == SmuStatus::Ok);
    CHECK(power.prepare_mp1(Mp1Notice::Unload) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::GfxDriverResetRecovery, 0), rig.msg(Message::PrepareMp1ForUnload, 0)}));
  }
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 0));   // Navi 1x has the shutdown and reset notices
    CHECK(rig.ok);
    AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    CHECK(power.prepare_mp1(Mp1Notice::Shutdown) == SmuStatus::Ok);
    CHECK(power.prepare_mp1(Mp1Notice::Reset) == SmuStatus::Ok);
    CHECK(sent_is(rig, {rig.msg(Message::PrepareMp1ForShutdown, 0), rig.msg(Message::PrepareMp1ForReset, 0)}));
    // Sienna Cichlid has neither: nothing is sent.
    SwsmuRig sc(Chip::Other, ip(11, 0, 7));
    CHECK(sc.ok);
    AmdFwSmuPower sc_power(sc.gpu, sc.time, *sc.control, nullptr, nullptr, kScratch0);
    CHECK(sc_power.prepare_mp1(Mp1Notice::Shutdown) == SmuStatus::NotSupported && sc.fw->sent.empty());
  }
}

SuspendInputs inputs(IpVersion mp1, Backend backend, IpVersion gc) {
  SuspendInputs in;
  in.mp1 = mp1;
  in.backend = backend;
  in.gc = gc;
  return in;
}

void test_suspend_plan() {
  // The PMFW handles it on these MP1 versions.
  for (const IpVersion v : {ip(13, 0, 0), ip(13, 0, 7), ip(13, 0, 10), ip(14, 0, 2), ip(14, 0, 3)}) {
    const SuspendPlan p = suspend_plan(inputs(v, Backend::Smu13_0_0, ip(11, 0, 0)));
    CHECK(p.features == SuspendFeatures::Keep && !p.stop_rlc && !p.notify_rlc);
  }
  // Navi 1x/2x while uploading a custom power-play table.
  SuspendInputs in = inputs(ip(11, 0, 0), Backend::Navi10, ip(10, 1, 10));
  CHECK(suspend_plan(in).features == SuspendFeatures::DisableAll && suspend_plan(in).stop_rlc);
  in.uploading_custom_pptable = true;
  CHECK(suspend_plan(in).features == SuspendFeatures::Keep);
  // Entering BACO on 11.0.0/5/7/9 and 13.0.7, not on 11.0.2.
  in = inputs(ip(11, 0, 7), Backend::SiennaCichlid, ip(10, 3, 0));
  in.reason = SuspendReason::RuntimeBaco;
  in.baco_in_use = true;
  CHECK(suspend_plan(in).features == SuspendFeatures::Keep);
  in = inputs(ip(11, 0, 2), Backend::Arcturus, ip(9, 4, 1));
  in.reason = SuspendReason::RuntimeBaco;
  in.baco_in_use = true;
  SuspendPlan p = suspend_plan(in);
  CHECK(p.features == SuspendFeatures::KeepBacoOnly && !p.stop_rlc);   // GC 9.4.1 is below 9.4.2
  // GC 11+ APUs for reset and S0ix; with an IMU the RLC is not stopped.
  in = inputs(ip(14, 0, 0), Backend::Smu14_0_0, ip(11, 5, 0));
  in.apu = true;
  in.apu_has_imu = true;
  in.reason = SuspendReason::S0ix;
  CHECK(suspend_plan(in).features == SuspendFeatures::Keep);
  in.reason = SuspendReason::System;
  p = suspend_plan(in);
  CHECK(p.features == SuspendFeatures::DisableAll && !p.stop_rlc);
  // Van Gogh: S0ix keeps; otherwise notify the RLC.
  in = inputs(ip(11, 5, 0), Backend::Vangogh, ip(10, 3, 1));
  in.apu = true;
  in.reason = SuspendReason::S0ix;
  CHECK(suspend_plan(in).features == SuspendFeatures::Keep);
  in.reason = SuspendReason::System;
  p = suspend_plan(in);
  CHECK(p.features == SuspendFeatures::DisableAll && p.notify_rlc && p.stop_rlc);
  // SCPM: DisableAllSmuFeatures is not permitted; an SR-IOV VF never stops the RLC.
  in = inputs(ip(13, 0, 6), Backend::Smu13_0_6, ip(9, 4, 3));
  in.scpm = true;
  in.sriov_vf = true;
  p = suspend_plan(in);
  CHECK(p.features == SuspendFeatures::None && !p.stop_rlc);

  // The SMU part of a plan.
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));
  CHECK(rig.ok);
  AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
  SuspendPlan plan;
  plan.features = SuspendFeatures::KeepBacoOnly;
  CHECK(power.suspend(plan) == SmuStatus::Ok);
  plan.features = SuspendFeatures::DisableAll;
  CHECK(power.suspend(plan) == SmuStatus::Ok);
  plan.features = SuspendFeatures::Keep;
  CHECK(power.suspend(plan) == SmuStatus::Ok);
  const uint64_t keep = ~(uint64_t{1} << rig.feature(Feature::Baco));
  CHECK(sent_is(rig, {rig.msg(Message::DisableSmuFeaturesLow, static_cast<uint32_t>(keep)),
                      rig.msg(Message::DisableSmuFeaturesHigh, static_cast<uint32_t>(keep >> 32)), rig.msg(Message::DisableAllSmuFeatures, 0)}));
}

}  // namespace

int main() {
  test_entry_plans();
  test_baco_mp1_11();
  test_baco_arcturus();
  test_baco_mp1_13();
  test_mode1();
  test_mode2_and_notices();
  test_suspend_plan();
  if (g_failed) {
    printf("AmdFwSmuPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmuPowerTest: all passed\n");
  return 0;
}
