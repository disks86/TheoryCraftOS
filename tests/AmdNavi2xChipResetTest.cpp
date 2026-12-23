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

// Host test of the whole-chip resets of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.1, 9.3; Navi1x.md 15.1; AmdgpuCore.md 7.4, 15.3) on the
// firmware unit's PMFW model: the method per reset row and module option, which methods lose VRAM, the reset-before-init test, mode 1
// (the platform steps in order, Mode1Reset, the PSP bootloader wait, the chip coming back), mode 2 (the seven steps, a refused message
// reported while the sequence goes on, the GFXHUB halted, saved and restored), BACO with the doorbell interrupt off around it under RAS,
// the PCI reset, and the failure paths (no SMU, a failed save or restore, a bootloader or memory-size time-out, a busy hub).
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xReset.hpp"

using namespace hardware::amd_navi2x;
using navi2xtest::Rig;
using navi2xtest::v;
namespace fw = hardware::amd_fw;
namespace sw = hardware::amd_fw::swsmu;
using fw::SmuStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMemsize = 0x0378C;
constexpr uint64_t kGrbmStatus2 = 0x08008, kGfxL2Cntl = 0x0A070;
constexpr uint64_t kDoorbellIntCntl = 0x03874;
constexpr uint32_t kGcBases[3] = {0x1260, 0xA000, 0x1C000};

struct Platform final : IResetPlatform {
  explicit Platform(std::vector<std::string>* log) : log_(log) {}
  void set_engine_hung_flag(bool hung) override { log_->push_back(hung ? "hung" : "not hung"); }
  bool save_pci_config() override {
    log_->push_back("save");
    return save_ok;
  }
  bool restore_pci_config() override {
    log_->push_back("restore");
    return restore_ok;
  }
  void set_bus_master(bool enabled) override { log_->push_back(enabled ? "bus master on" : "bus master off"); }
  bool pci_function_reset() override {
    log_->push_back("flr");
    return flr_ok;
  }
  bool save_ok = true, restore_ok = true, flr_ok = true;

 private:
  std::vector<std::string>* log_;
};

// A chip with its SMU, the register BAR shared by the reset, the hub and the NBIO, and the PSP bootloader ready.
struct Chip {
  Chip(IpVersion gc, IpVersion mp1, bool apu)
      : rig(gc, mp1, apu), mmio(rig.gpu.mmio, rig.time), platform(&log), gfxhub(mmio, gfxhub21_regs(), kGcBases),
        nbio(mmio, v(2, 3, 0)) {
    fw::PspRegisterMap map;
    uint64_t at = 0;
    if (fw::psp_registers(fw::ip(11, 0, 7), false, &map) && fw::register_offset(rig.gpu, map.name(fw::PspReg::C2p35), &at)) c2p35 = at;
    rig.gpu.mmio.poke(c2p35, 0x80000000u);
    ctx.mmio = &mmio;
    ctx.fw_device = &rig.gpu;
    ctx.platform = &platform;
    ctx.smu = rig.smu.get();
    ctx.gfxhub = &gfxhub;
    ctx.fb_start = 0x8000000000ull;
    ctx.fb_end = 0x83FFFFFFFFull;
    ctx.mp0 = v(11, 0, 7);
    ctx.nbio = &nbio;
    // The reset messages go in the same ordered list as the platform steps.
    if (rig.status != SmuSetupStatus::kOk) return;
    for (sw::Message m : {sw::Message::Mode1Reset, sw::Message::GfxDeviceDriverReset, sw::Message::EnterBaco, sw::Message::ExitBaco}) {
      if (rig.number(m) == sw::kAbsent) continue;
      const std::string entry = smu(m);
      rig.output(m, [this, entry](uint32_t) -> uint32_t {
        log.push_back(entry);
        return 0;
      });
    }
  }
  std::vector<std::string> log;
  Rig rig;
  hardware::amd_core::AmdCoreMmio mmio;
  Platform platform;
  AmdNavi2xHub gfxhub;
  AmdNavi2xNbio23 nbio;
  ResetContext ctx;
  uint64_t c2p35 = 0;
  std::string smu(sw::Message m) const { return "smu " + std::to_string(rig.number(m)); }
};

void test_choice() {
  CHECK(choose_reset_method(ResetMethod::kMode1, ResetOption::kAuto, true) == Navi2xResetMethod::kMode1);
  CHECK(choose_reset_method(ResetMethod::kMode2, ResetOption::kAuto, true) == Navi2xResetMethod::kMode2);
  CHECK(choose_reset_method(ResetMethod::kBacoOrMode1, ResetOption::kAuto, true) == Navi2xResetMethod::kBaco);
  CHECK(choose_reset_method(ResetMethod::kBacoOrMode1, ResetOption::kAuto, false) == Navi2xResetMethod::kMode1);
  CHECK(choose_reset_method(ResetMethod::kMode2, ResetOption::kMode1, false) == Navi2xResetMethod::kMode1);
  CHECK(choose_reset_method(ResetMethod::kMode1, ResetOption::kMode2, false) == Navi2xResetMethod::kMode2);
  CHECK(choose_reset_method(ResetMethod::kMode1, ResetOption::kBaco, false) == Navi2xResetMethod::kBaco);
  CHECK(choose_reset_method(ResetMethod::kMode1, ResetOption::kPci, false) == Navi2xResetMethod::kPci);
  CHECK(reset_loses_vram(Navi2xResetMethod::kMode1) && reset_loses_vram(Navi2xResetMethod::kBaco) && reset_loses_vram(Navi2xResetMethod::kPci));
  CHECK(!reset_loses_vram(Navi2xResetMethod::kMode2));
  CHECK(std::string(reset_method_name(Navi2xResetMethod::kBaco)) == "BACO");
  CHECK(std::string(reset_status_name(Navi2xResetStatus::kMemsizeTimeout)) == "chip did not return");
}

void test_reset_before_init() {
  Chip chip(v(10, 3, 0), v(11, 0, 7), false);
  const uint32_t c2p81 = navi2xtest::kMp0Seg0 + kMp0C2pmsg81Offset;
  CHECK(!reset_needed_before_init(chip.mmio, navi2xtest::kMp0Seg0, false));   // the PSP has not run: no reset
  chip.rig.gpu.mmio.poke(uint64_t{c2p81} * 4, 0x1);
  CHECK(reset_needed_before_init(chip.mmio, navi2xtest::kMp0Seg0, false));
  CHECK(!reset_needed_before_init(chip.mmio, navi2xtest::kMp0Seg0, true));    // an APU never
  chip.rig.gpu.mmio.poke(uint64_t{c2p81} * 4, 0xFFFFFFFFu);                   // a device that does not answer
  CHECK(!reset_needed_before_init(chip.mmio, navi2xtest::kMp0Seg0, false));
}

void test_mode1() {
  Chip chip(v(10, 3, 0), v(11, 0, 7), false);
  CHECK(chip.c2p35 != 0);
  AmdNavi2xReset reset(chip.ctx);
  ResetReport report;
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kOk);
  CHECK(report.method == Navi2xResetMethod::kMode1 && report.vram_lost && !report.hub_saved);
  const std::vector<std::string> want = {"hung", "save", "bus master off", chip.smu(sw::Message::Mode1Reset), "restore", "not hung"};
  CHECK(chip.log == want);
  CHECK_EQ(chip.rig.gpu.mmio.read_count(kGrbmStatus2) > 0, 1);   // the GFXHUB was halted first
  // The bootloader does not come back.
  chip.log.clear();
  chip.rig.gpu.mmio.poke(chip.c2p35, 0);
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kBootloaderTimeout);
  chip.rig.gpu.mmio.poke(chip.c2p35, 0x80000000u);
  // The chip does not come back.
  chip.rig.gpu.mmio.poke(kMemsize, 0xFFFFFFFFu);
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kMemsizeTimeout);
  chip.rig.gpu.mmio.poke(kMemsize, 0x4000);
  // The SMU refuses: the configuration space is still restored.
  chip.rig.respond(sw::Message::Mode1Reset, 0xFF);
  chip.log.clear();
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kResetFailed);
  CHECK(chip.log.size() >= 2 && chip.log.back() == "restore");
  chip.rig.respond(sw::Message::Mode1Reset, 1);
  // The save fails: nothing is reset.
  chip.platform.save_ok = false;
  chip.rig.fake->sent.clear();
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kSaveFailed);
  CHECK(chip.rig.fake->sent.empty());
  chip.platform.save_ok = true;
  chip.platform.restore_ok = false;
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kRestoreFailed);
  chip.platform.restore_ok = true;
  // A busy hub stops the reset before anything is sent.
  chip.rig.gpu.mmio.poke(kGrbmStatus2, 1u << 20);
  chip.rig.fake->sent.clear();
  CHECK(reset.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kHaltFailed);
  CHECK(chip.rig.fake->sent.empty());
  // No SMU: mode 1 cannot be done.
  ResetContext no_smu = chip.ctx;
  no_smu.smu = nullptr;
  no_smu.gfxhub = nullptr;
  AmdNavi2xReset bare(no_smu);
  CHECK(bare.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kNotSupported);
  CHECK(bare.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kNotSupported);
  CHECK(bare.reset(Navi2xResetMethod::kBaco, &report) == Navi2xResetStatus::kNotSupported);
  // No SMU but a PSP: mode 1 through the PSP's command (15.1 "through the SMU/PSP"), with the same sequence around it.
  {
    struct Psp final : IPspMode1Reset {
      std::vector<std::string>* log = nullptr;
      bool ok = true;
      int resets = 0;
      bool psp_mode1_reset() override {
        ++resets;
        log->push_back("psp mode 1");
        return ok;
      }
    } psp;
    psp.log = &chip.log;
    ResetContext psp_only = no_smu;
    psp_only.psp = &psp;
    chip.log.clear();
    AmdNavi2xReset through_psp(psp_only);
    CHECK(through_psp.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kOk);
    const std::vector<std::string> psp_want = {"hung", "save", "bus master off", "psp mode 1", "restore", "not hung"};
    CHECK(chip.log == psp_want);
    // With the SMU present the SMU's message is used and the PSP is not touched.
    ResetContext both = chip.ctx;
    both.psp = &psp;
    both.gfxhub = nullptr;
    CHECK(AmdNavi2xReset(both).reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kOk);
    CHECK_EQ(psp.resets, 1);
    // A refusal by the SMU is final: no second reset through the PSP.
    chip.rig.respond(sw::Message::Mode1Reset, 0xFF);
    CHECK(AmdNavi2xReset(both).reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kResetFailed);
    CHECK_EQ(psp.resets, 1);
    chip.rig.respond(sw::Message::Mode1Reset, 1);
    // The PSP does not take the command: the reset fails, the configuration space is still restored.
    psp.ok = false;
    chip.log.clear();
    CHECK(through_psp.reset(Navi2xResetMethod::kMode1, &report) == Navi2xResetStatus::kResetFailed);
    CHECK(chip.log.size() >= 2 && chip.log.back() == "restore");
  }
  // No firmware device or an unknown PSP: no bootloader wait.
  ResetContext no_psp = chip.ctx;
  no_psp.mp0 = v(99, 0, 0);
  CHECK(!AmdNavi2xReset(no_psp).wait_psp_bootloader());
}

void test_mode2() {
  Chip chip(v(10, 3, 1), v(11, 5, 0), true);
  CHECK(chip.rig.status == SmuSetupStatus::kOk);
  chip.rig.gpu.mmio.poke(kGfxL2Cntl, 0x11);
  AmdNavi2xReset reset(chip.ctx);
  ResetReport report;
  chip.rig.gpu.mmio.clear_log();
  CHECK(reset.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kOk);
  CHECK(report.hub_saved && !report.vram_lost && !report.smu_refused);
  const std::vector<std::string> want = {"hung", "bus master off", "save", chip.smu(sw::Message::GfxDeviceDriverReset), "restore", "not hung"};
  CHECK(chip.log == want);
  CHECK(chip.rig.fake->sent.back() == chip.rig.msg(sw::Message::GfxDeviceDriverReset, 2));
  // The GFXHUB registers were written back after the reset.
  CHECK_EQ(chip.rig.gpu.mmio.peek(kGfxL2Cntl), 0x11);
  CHECK(!chip.rig.gpu.mmio.writes_to(kGfxL2Cntl).empty());
  // A refused message is reported; the sequence still restores and waits for the chip.
  chip.rig.respond(sw::Message::GfxDeviceDriverReset, 0xFF);
  chip.log.clear();
  CHECK(reset.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kResetFailed);
  CHECK(report.smu_refused);
  CHECK(chip.log.back() == "not hung");
  chip.rig.respond(sw::Message::GfxDeviceDriverReset, 1);
  // The chip does not come back: 100 000 polls 1 us apart.
  chip.rig.gpu.mmio.poke(kMemsize, 0xFFFFFFFFu);
  const uint64_t before = chip.rig.time.now_us();
  CHECK(reset.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kMemsizeTimeout);
  CHECK(chip.rig.time.now_us() - before >= kChipBackPolls);
  chip.rig.gpu.mmio.poke(kMemsize, 0x4000);
  // A failed save gives bus mastering back.
  chip.platform.save_ok = false;
  chip.log.clear();
  CHECK(reset.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kSaveFailed);
  CHECK(chip.log.back() == "bus master on");
  chip.platform.save_ok = true;
  chip.platform.restore_ok = false;
  CHECK(reset.reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kRestoreFailed);
  chip.platform.restore_ok = true;
  // The hub registers read all-ones: nothing to save, no reset.
  ResetContext dead = chip.ctx;
  chip.rig.gpu.mmio.set_dead(true);
  CHECK(AmdNavi2xReset(dead).reset(Navi2xResetMethod::kMode2, &report) == Navi2xResetStatus::kHaltFailed);
  chip.rig.gpu.mmio.set_dead(false);
}

void test_baco_and_pci() {
  Chip chip(v(10, 3, 0), v(11, 0, 7), false);
  chip.ctx.ras_active = true;
  uint32_t doorbell_writes = 0;
  uint64_t last_doorbell = 0;
  chip.rig.gpu.mmio.define(kDoorbellIntCntl).on_write([&](uint64_t value) {
    ++doorbell_writes;
    last_doorbell = value;
    chip.log.push_back(value & (1u << 24) ? "doorbell off" : "doorbell on");
  });
  AmdNavi2xReset reset(chip.ctx);
  ResetReport report;
  const Navi2xResetStatus status = reset.reset(Navi2xResetMethod::kBaco, &report);
  CHECK(status == Navi2xResetStatus::kOk);
  if (status != Navi2xResetStatus::kOk) printf("  BACO: %s\n", reset_status_name(status));
  CHECK(report.vram_lost);
  const std::vector<std::string> want = {"doorbell off", chip.smu(sw::Message::EnterBaco), chip.smu(sw::Message::ExitBaco), "doorbell on"};
  CHECK(chip.log == want);
  CHECK_EQ(last_doorbell & (1u << 24), 0);
  // Without RAS the doorbell interrupt is left alone; a refused entry is reported.
  chip.ctx.ras_active = false;
  AmdNavi2xReset plain(chip.ctx);
  chip.rig.respond(sw::Message::EnterBaco, 0xFF);
  doorbell_writes = 0;
  CHECK(plain.reset(Navi2xResetMethod::kBaco, &report) == Navi2xResetStatus::kResetFailed);
  CHECK_EQ(doorbell_writes, 0);
  // The PCI reset goes to the platform.
  chip.log.clear();
  CHECK(plain.reset(Navi2xResetMethod::kPci, &report) == Navi2xResetStatus::kOk);
  CHECK(chip.log == std::vector<std::string>{"flr"});
  chip.platform.flr_ok = false;
  CHECK(plain.reset(Navi2xResetMethod::kPci, &report) == Navi2xResetStatus::kNotSupported);
}

}  // namespace

int main() {
  test_choice();
  test_reset_before_init();
  test_mode1();
  test_mode2();
  test_baco_and_pci();
  if (g_failed) {
    printf("AmdNavi2xChipResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xChipResetTest: all passed\n");
  return 0;
}
