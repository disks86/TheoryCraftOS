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

// Host test of the GC 11 resets (K7; Navi3x.md 15.4, FirmwarePspSmu.md 15.8 and 15.9) against the FirmwarePspSmu unit's SMU and PSP models
// (tests/FakeAmdFwSmu.hpp, tests/FakeAmdFwPsp.hpp, read only): the method per MP1 version and the forced option, mode 1 through Mode1Reset
// (13.0.7) and the debug mailbox (13.0.0) with the host steps in order and the memory-size poll, no reset path when the SMU has none and there
// is no PSP (the PSP path is AmdNavi3xResetPspTest), the failures (SMU refusal, configuration space, memory size stuck at all ones), mode 2 with GfxDriverResetRecovery, BACO,
// PrepareMp1ForReset, and four threads resetting at once.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"

using namespace hardware::amd_navi3x;
namespace amd_fw = hardware::amd_fw;
namespace amd_core = hardware::amd_core;
using amd_fw::swsmu::Message;
using amd_fw::SmuStatus;
using amd_fw_test::SentMessage;
using amd_fw_test::SwsmuRig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch0 = 0x5C9;
constexpr uint32_t kMemsizeWord = 0x0DE3;   // any dword of the register BAR that the models do not use

struct Host final : IResetHost {
  std::vector<std::string> log;
  bool save_ok = true, restore_ok = true, bootloader_ok = true;
  bool hung = false;
  void set_engine_hung_flag(bool h) override {
    hung = h;
    log.push_back(h ? "hung" : "unhung");
  }
  bool save_pci_config() override {
    log.push_back("save");
    return save_ok;
  }
  bool restore_pci_config() override {
    log.push_back("restore");
    return restore_ok;
  }
  void set_bus_master(bool enabled) override { log.push_back(enabled ? "bm on" : "bm off"); }
  bool wait_psp_bootloader() override {
    log.push_back("bootloader");
    return bootloader_ok;
  }
};

bool log_is(const Host& host, std::initializer_list<const char*> want) {
  std::vector<std::string> w;
  for (const char* s : want) w.emplace_back(s);
  if (host.log == w) return true;
  printf("  log:");
  for (const auto& s : host.log) printf(" [%s]", s.c_str());
  printf("\n");
  return false;
}

bool sent_is_simple(const SwsmuRig& rig, std::initializer_list<SentMessage> expected) {
  const std::vector<SentMessage> want(expected);
  if (rig.fw->sent == want) return true;
  printf("  sent:");
  for (const auto& m : rig.fw->sent) printf(" (0x%x, 0x%x)", m.number, m.argument);
  printf("\n");
  return false;
}

void test_method_choice() {
  Optional<amd_core::ResetMethod> none;
  CHECK(choose_reset_method(IpVersion{13, 0, 0}, true, none) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 7}, true, none) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 10}, false, none) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 4}, true, none) == ResetMethod::kMode2);
  CHECK(choose_reset_method(IpVersion{14, 0, 5}, false, none) == ResetMethod::kMode2);
  CHECK(choose_reset_method(IpVersion{15, 0, 9}, false, none) == ResetMethod::kMode2);
  CHECK(choose_reset_method(IpVersion{13, 0, 8}, true, none) == ResetMethod::kBaco);
  CHECK(choose_reset_method(IpVersion{13, 0, 8}, false, none) == ResetMethod::kMode1);
  // Forced: BACO only where supported, mode 2 only on the APUs, mode 1 always; the other core methods fall back to the default.
  CHECK(choose_reset_method(IpVersion{13, 0, 0}, true, amd_core::ResetMethod::kBaco) == ResetMethod::kBaco);
  CHECK(choose_reset_method(IpVersion{13, 0, 0}, false, amd_core::ResetMethod::kBaco) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 0}, true, amd_core::ResetMethod::kMode2) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 4}, false, amd_core::ResetMethod::kMode1) == ResetMethod::kMode1);
  CHECK(choose_reset_method(IpVersion{13, 0, 4}, false, amd_core::ResetMethod::kPci) == ResetMethod::kMode2);
  CHECK(core_reset_method(ResetMethod::kBaco) == amd_core::ResetMethod::kBaco);
  CHECK(core_reset_method(ResetMethod::kMode2) == amd_core::ResetMethod::kMode2);
}

void test_mode1_smu() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 7));
  CHECK(rig.ok);
  amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
  amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
  Host host;
  AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
  // The memory size reads all ones for 30 us after the message, then the VRAM size.
  int reads = 0;
  rig.gpu.mmio.define(uint64_t{kMemsizeWord} * 4).on_read([&](uint64_t) -> uint64_t { return ++reads <= 30 ? 0xFFFFFFFFu : 0x6000u; });
  ResetReport report;
  CHECK(reset.mode1(false, &report) == ResetStatus::kOk);
  CHECK(log_is(host, {"hung", "save", "bm off", "restore", "bootloader", "unhung"}));
  CHECK(sent_is_simple(rig, {rig.msg(Message::Mode1Reset, 0)}));
  CHECK(!report.through_psp && report.smu == SmuStatus::Ok && reads == 31);

  // The SMU refuses: no PSP attempt, configuration space restored, the hung flag left set.
  host.log.clear();
  rig.fw->sent.clear();
  rig.respond(Message::Mode1Reset, 0xFF);
  CHECK(reset.reset(amd_core::ResetMethod::kMode1, false, &report) == ResetStatus::kSmuFailed);
  CHECK(log_is(host, {"hung", "save", "bm off", "restore"}) && host.hung && report.mode1 == amd_core::Mode1Status::kResetFailed);
  rig.respond(Message::Mode1Reset, 1);

  // The configuration space cannot be saved: nothing is sent.
  host.log.clear();
  rig.fw->sent.clear();
  host.save_ok = false;
  CHECK(reset.mode1(false, &report) == ResetStatus::kPciFailed && rig.fw->sent.empty());
  host.save_ok = true;
  // Restore fails after the reset.
  host.restore_ok = false;
  CHECK(reset.mode1(false, &report) == ResetStatus::kPciFailed);
  host.restore_ok = true;
  // The bootloader does not come back; the memory size stays all ones.
  host.bootloader_ok = false;
  CHECK(reset.mode1(false, &report) == ResetStatus::kTimeout && report.mode1 == amd_core::Mode1Status::kBootloaderTimeout);
  host.bootloader_ok = true;
  rig.gpu.mmio.define(uint64_t{kMemsizeWord} * 4).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
  CHECK(reset.mode1(false, &report) == ResetStatus::kTimeout && report.mode1 == amd_core::Mode1Status::kMemsizeTimeout && host.hung);
}

void test_mode1_debug_mailbox() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 0));
  CHECK(rig.ok && rig.traits.has_debug_mailbox);
  amd_fw::ResolvedMailbox debug;
  CHECK(amd_fw::resolve_mailbox(rig.gpu, rig.traits.debug, &debug));
  amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, &debug, kScratch0);
  amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
  Host host;
  AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
  const uint64_t from = rig.gpu.mmio.write_count();
  CHECK(reset.mode1(false) == ResetStatus::kOk);
  CHECK(rig.fw->sent.empty());   // nothing on the ordinary mailbox
  CHECK(rig.gpu.mmio.wrote_exactly({{debug.arguments[0], 0}, {debug.message, 2}, {debug.response, 0}}, from));
}

// MP1 12 has no SMU mode-1 path, and without a PSP nothing can reset: kNotSupported, configuration space restored, nothing sent.
void test_mode1_no_path() {
  SwsmuRig rig(amd_fw::Chip::Renoir, amd_fw::ip(12, 0, 0));
  CHECK(rig.ok);
  amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
  amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
  Host host;
  AmdNavi3xReset bare(mmio, host, &power, nullptr, kMemsizeWord);
  ResetReport report;
  CHECK(bare.mode1(false, &report) == ResetStatus::kNotSupported);
  CHECK(report.smu == SmuStatus::NotSupported && report.psp == PspResetResult::kNotSupported && !report.through_psp && rig.fw->sent.empty());
  CHECK(log_is(host, {"hung", "save", "bm off", "restore"}));
  AmdNavi3xReset nothing(mmio, host, nullptr, nullptr, kMemsizeWord);
  CHECK(nothing.mode1(false, &report) == ResetStatus::kNotSupported);
  CHECK(nothing.mode2() == ResetStatus::kNotSupported && nothing.baco(false) == ResetStatus::kNotSupported &&
        nothing.prepare() == ResetStatus::kNotSupported);
}

void test_mode2_baco_prepare() {
  int prepared = 0;
  {
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 4), true);
    CHECK(rig.ok);
    amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
    ResetReport report;
    CHECK(reset.reset(amd_core::ResetMethod::kMode2, false, &report) == ResetStatus::kOk);
    if (rig.number(Message::GfxDriverResetRecovery) == amd_fw::swsmu::kAbsent) {
      CHECK(sent_is_simple(rig, {rig.msg(Message::GfxDeviceDriverReset, 2)}) && report.smu == SmuStatus::NotSupported);
    } else {
      CHECK(sent_is_simple(rig, {rig.msg(Message::GfxDeviceDriverReset, 2), rig.msg(Message::GfxDriverResetRecovery, 0)}));
    }
    CHECK(host.log.empty() && !report.restored_pci);
    // The reset refused: no recovery message.
    rig.fw->sent.clear();
    rig.respond(Message::GfxDeviceDriverReset, 0xFF);
    CHECK(reset.mode2(&report) == ResetStatus::kSmuFailed && rig.fw->sent.size() == 1);
    rig.respond(Message::GfxDeviceDriverReset, 1);
    // PrepareMp1ForReset.
    rig.fw->sent.clear();
    if (rig.number(Message::PrepareMp1ForReset) == amd_fw::swsmu::kAbsent) {
      CHECK(reset.prepare(&report) == ResetStatus::kNotSupported && rig.fw->sent.empty());
    } else {
      CHECK(reset.prepare(&report) == ResetStatus::kOk && sent_is_simple(rig, {rig.msg(Message::PrepareMp1ForReset, 0)}));
    }
    // LEGACY, LINK and PCI are not GC 11 methods.
    CHECK(reset.reset(amd_core::ResetMethod::kPci, false) == ResetStatus::kNotSupported);
    CHECK(reset.reset(amd_core::ResetMethod::kLegacy, false) == ResetStatus::kNotSupported);
  }
  {
    // BACO on 13.0.7: EnterBaco 0, ExitBaco, the BIOS scratch 6 / 7 clears.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 7));
    CHECK(rig.ok);
    amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
    rig.gpu.mmio.poke((kScratch0 + 6) * 4, 0x1234);
    CHECK(reset.reset(amd_core::ResetMethod::kBaco, false) == ResetStatus::kOk);
    CHECK(sent_is_simple(rig, {rig.msg(Message::EnterBaco, 0), rig.msg(Message::ExitBaco, 0)}));
    CHECK(rig.gpu.mmio.peek((kScratch0 + 6) * 4) == 0);
    // No Navi 3x PMFW has GfxDriverResetRecovery or PrepareMp1ForReset (FirmwarePspSmu.SmuMessages.md).
    CHECK(rig.number(Message::GfxDriverResetRecovery) == amd_fw::swsmu::kAbsent && reset.prepare() == ResetStatus::kNotSupported);
  }
  {
    // A back end with both (13.0.6): mode 2 sent asynchronously, the configuration space restored, then the recovery message; its
    // refusal is reported; PrepareMp1ForReset.
    SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 6));
    CHECK(rig.ok);
    amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
    ResetReport report;
    CHECK(reset.mode2(&report) == ResetStatus::kOk && report.restored_pci);
    CHECK(sent_is_simple(rig, {rig.msg(Message::GfxDeviceDriverReset, 2), rig.msg(Message::GfxDriverResetRecovery, 0)}));
    CHECK(log_is(host, {"restore"}));
    host.restore_ok = false;
    CHECK(reset.mode2(&report) == ResetStatus::kPciFailed);
    host.restore_ok = true;
    rig.respond(Message::GfxDriverResetRecovery, 0xFF);
    CHECK(reset.mode2(&report) == ResetStatus::kSmuFailed && report.smu == SmuStatus::Failed);
  }
  for (const amd_fw::IpVersion mp1 : {amd_fw::ip(11, 0, 7), amd_fw::ip(11, 0, 0)}) {
    // PrepareMp1ForReset where the back end has it.
    SwsmuRig rig(amd_fw::Chip::Other, mp1);
    CHECK(rig.ok);
    amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
    amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
    Host host;
    AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
    if (rig.number(Message::PrepareMp1ForReset) == amd_fw::swsmu::kAbsent) continue;
    ++prepared;
    CHECK(reset.prepare() == ResetStatus::kOk && sent_is_simple(rig, {rig.msg(Message::PrepareMp1ForReset, 0)}));
    rig.respond(Message::PrepareMp1ForReset, 0xFF);
    CHECK(reset.prepare() == ResetStatus::kSmuFailed);
  }
  CHECK(prepared > 0);
}

void test_threads() {
  SwsmuRig rig(amd_fw::Chip::Other, amd_fw::ip(13, 0, 7));
  CHECK(rig.ok);
  amd_fw::AmdFwSmuPower power(rig.gpu, rig.time, *rig.control, nullptr, nullptr, kScratch0);
  amd_core::AmdCoreMmio mmio(rig.gpu.mmio, rig.time);
  struct CountingHost final : IResetHost {
    std::atomic<int> inside{0}, overlaps{0}, resets{0};
    void set_engine_hung_flag(bool hung) override {
      if (hung) {
        if (inside.fetch_add(1) != 0) ++overlaps;
      } else {
        ++resets;
        inside.fetch_sub(1);
      }
    }
    bool save_pci_config() override { return true; }
    bool restore_pci_config() override { return true; }
    void set_bus_master(bool) override {}
    bool wait_psp_bootloader() override {
      std::this_thread::yield();
      return true;
    }
  } host;
  AmdNavi3xReset reset(mmio, host, &power, nullptr, kMemsizeWord);
  std::atomic<int> ok{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 25; ++i) ok += reset.mode1(false) == ResetStatus::kOk;
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(ok == 100 && host.resets == 100 && host.overlaps == 0 && rig.fw->sent.size() == 100);
}

}  // namespace

int main() {
  test_method_choice();
  test_mode1_smu();
  test_mode1_debug_mailbox();
  test_mode1_no_path();
  test_mode2_baco_prepare();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xResetTest: all passed\n");
  return 0;
}
