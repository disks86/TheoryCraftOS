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

// Suspend, resume and GPU reset (RadeonKmsCore/AmdRadeonPowerCycle) against docs/Hardware/AMD/RadeonKmsCore.md 7.5 and 15.4: the exact
// order of every step for suspend (with the hibernation freeze of discrete Evergreen and later, and D3hot otherwise), resume on legacy,
// AVIVO and DCE4 boards with and without ATOM, the BIOS scratch registers kept across, the fence drain and its forced completion when
// a ring is locked up, the refusal with open VCE sessions, each failure stopping where the document says, the ring backup with
// wrap-around, its replay after the reset, the forced completion where a ring has no saved read pointer, the second reset without
// replay when the IB tests fail, and the PCI-config reset on Southern Islands only.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPowerCycle.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Log = std::vector<std::string>;

struct Hooks final : IAmdRadeonPowerHooks {
  Log log;
  bool evict_ok = true, uvd_ok = true, suspend_ok = true, resume_ok = true, reset_ok = true, agp_ok = true, pinned_ok = true,
       cursor_ok = true;
  int ib_fail_count = 0;   // the next calls of ib_tests() that fail
  uint64_t cursor_limit = ~0ull;
  bool rptr_known[kRingCount] = {true, true, true, true, true, true, true, true};
  uint32_t rptr[kRingCount] = {};
  RegisterModel* mmio = nullptr;
  uint32_t scratch0 = 0;   // the register the family resume clobbers

  void displays_off() override { log.push_back("displays_off"); }
  void unpin_scanout() override { log.push_back("unpin_scanout"); }
  bool evict_vram() override { log.push_back("evict_vram"); return evict_ok; }
  bool close_uvd_sessions() override { log.push_back("close_uvd"); return uvd_ok; }
  void pm_suspend() override { log.push_back("pm_suspend"); }
  void pm_resume() override { log.push_back("pm_resume"); }
  bool family_suspend() override { log.push_back("family_suspend"); return suspend_ok; }
  bool family_resume() override {
    log.push_back("family_resume");
    if (mmio != nullptr) mmio->poke(scratch0, 0x5555);   // the resume leaves other values in the scratch registers
    return resume_ok;
  }
  bool family_reset() override { log.push_back("family_reset"); return reset_ok; }
  bool ib_tests() override {
    log.push_back("ib_tests");
    if (ib_fail_count > 0) {
      --ib_fail_count;
      return false;
    }
    return true;
  }
  void hpd_disable() override { log.push_back("hpd_disable"); }
  void hpd_enable() override { log.push_back("hpd_enable"); }
  void agp_suspend() override { log.push_back("agp_suspend"); }
  bool agp_resume() override { log.push_back("agp_resume"); return agp_ok; }
  bool evict_pinned() override { log.push_back("evict_pinned"); return pinned_ok; }
  void pci_save_state() override { log.push_back("pci_save"); }
  void pci_restore_state() override { log.push_back("pci_restore"); }
  void pci_d3hot() override { log.push_back("d3hot"); }
  void pci_d0() override { log.push_back("d0"); }
  bool pin_cursors(uint64_t limit) override {
    log.push_back("pin_cursors");
    cursor_limit = limit;
    return cursor_ok;
  }
  void encoder_init() override { log.push_back("encoder_init"); }
  void display_pll_init() override { log.push_back("display_pll_init"); }
  void backlight_restore() override { log.push_back("backlight_restore"); }
  void restore_modes() override { log.push_back("restore_modes"); }
  bool next_rptr(RingIndex ring, uint32_t* out) override {
    const uint32_t i = static_cast<uint32_t>(ring);
    if (!rptr_known[i]) return false;
    *out = rptr[i];
    return true;
  }
};

// A ring that never executes (the chip is locked up): the read pointer stays where the test puts it; the fence slot is the test's.
struct TestRing final : IAmdRadeonRingHardware, AmdRadeonFenceRing::ISource {
  explicit TestRing(uint32_t words = 64) : ring(*this), fences(*this), memory(words, 0), backup(words, 0) {
    CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x80000000u, 4));
  }
  uint32_t read_rptr() override { return rptr; }
  void write_wptr(uint32_t wptr) override { written.push_back(wptr); }
  uint32_t read_fence_slot() override { return slot; }
  bool locked_up() override { return locked; }
  // Emits `words` words 1, 2, ... (plus padding), with a fence number taken.
  uint64_t submit(uint32_t words, uint32_t first) {
    CHECK(ring.try_allocate(words) == RingStatus::Ok);
    for (uint32_t i = 0; i < words; ++i) ring.write(first + i);
    ring.commit(false);
    return fences.next();
  }
  AmdRadeonRing ring;
  AmdRadeonFenceRing fences;
  std::vector<uint32_t> memory, backup, written;
  uint32_t rptr = 0, slot = 0;
  bool locked = false;
};

struct Board {
  Board(Family family, uint32_t flags = flag::kPcie, bool atom = true)
      : mmio("mmio", 0x10000), access(mmio, AmdRadeonChip(family, flags, 0x6798), time) {
    rings[0] = {RingIndex::Gfx, &gfx.ring, &gfx.fences, ArrayView<uint32_t>(gfx.backup.data(), gfx.backup.size())};
    rings[1] = {RingIndex::Dma0, &dma.ring, &dma.fences, ArrayView<uint32_t>(dma.backup.data(), dma.backup.size())};
    hooks.mmio = &mmio;
    hooks.scratch0 = AmdRadeonBios::scratch_register(access.chip(), 0);
    for (uint32_t i = 0; i < AmdRadeonBios::kScratchCount; ++i) mmio.poke(AmdRadeonBios::scratch_register(access.chip(), i), 0x100 + i);
    PowerCycleConfig config;
    config.access = &access;
    config.hooks = &hooks;
    config.rings = ArrayView<PowerRing>(rings, 2);
    config.vce_sessions = &vce;
    config.atom_bios = atom;
    cycle = std::make_unique<AmdRadeonPowerCycle>(config);
  }
  bool scratch_kept() const {
    for (uint32_t i = 0; i < AmdRadeonBios::kScratchCount; ++i) {
      if (mmio.peek(AmdRadeonBios::scratch_register(access.chip(), i)) != 0x100 + i) return false;
    }
    return true;
  }
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonRegisterAccess access;
  Hooks hooks;
  TestRing gfx, dma;
  PowerRing rings[2];
  AmdRadeonVceSessions vce;
  std::unique_ptr<AmdRadeonPowerCycle> cycle;
};

const Log kSuspendD3 = {"displays_off", "unpin_scanout", "evict_vram", "close_uvd", "pm_suspend", "family_suspend", "hpd_disable",
                        "agp_suspend", "evict_pinned", "pci_save", "d3hot"};

void suspend_resume() {
  {
    Board b(Family::Tahiti);
    PowerReport report;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok && b.cycle->suspended());
    CHECK(b.hooks.log == kSuspendD3);
    CHECK(report.forced_rings == 0 && !report.asic_reset_freeze && !report.uvd_close_failed);
    b.hooks.log.clear();
    CHECK(b.cycle->resume(&report) == PowerStatus::Ok && !b.cycle->suspended());
    CHECK(b.hooks.log == (Log{"d0", "pci_restore", "agp_resume", "family_resume", "ib_tests", "pm_resume", "pin_cursors", "encoder_init",
                              "display_pll_init", "backlight_restore", "hpd_enable", "restore_modes"}));
    CHECK(b.scratch_kept() && b.hooks.cursor_limit == 0);
    CHECK(b.cycle->resume(&report) == PowerStatus::NotSuspended);
  }
  {
    // Freeze: a discrete Evergreen is reset and left on; an IGP and an older chip go to D3hot.
    Board b(Family::Cedar);
    PowerReport report;
    CHECK(b.cycle->suspend(SuspendKind::Freeze, &report) == PowerStatus::Ok && report.asic_reset_freeze);
    CHECK(b.hooks.log.back() == "family_reset" && b.hooks.log[b.hooks.log.size() - 2] == "pci_save");
    Board igp(Family::Palm, flag::kIgp);
    CHECK(igp.cycle->suspend(SuspendKind::Freeze, &report) == PowerStatus::Ok && !report.asic_reset_freeze && igp.hooks.log.back() == "d3hot");
    Board old(Family::RV770);
    CHECK(old.cycle->suspend(SuspendKind::Freeze, &report) == PowerStatus::Ok && old.hooks.log.back() == "d3hot");
    Board freeze_fails(Family::Cedar);
    freeze_fails.hooks.reset_ok = false;
    CHECK(freeze_fails.cycle->suspend(SuspendKind::Freeze, &report) == PowerStatus::ResetFailed && !freeze_fails.cycle->suspended());
  }
  {
    // A legacy board with a COMBIOS: the cursors below 128 MiB, no encoder tables. AVIVO with ATOM: encoder init but no display PLL.
    Board b(Family::RV280, flag::kAgp, false);
    PowerReport report;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok);
    b.hooks.log.clear();
    CHECK(b.cycle->resume(&report) == PowerStatus::Ok && b.hooks.cursor_limit == (128ull << 20));
    CHECK(b.hooks.log == (Log{"d0", "pci_restore", "agp_resume", "family_resume", "ib_tests", "pm_resume", "pin_cursors", "hpd_enable",
                              "restore_modes"}));
    Board a(Family::RV515);
    CHECK(a.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok);
    a.hooks.log.clear();
    CHECK(a.cycle->resume(&report) == PowerStatus::Ok);
    CHECK(a.hooks.log == (Log{"d0", "pci_restore", "agp_resume", "family_resume", "ib_tests", "pm_resume", "pin_cursors", "encoder_init",
                              "backlight_restore", "hpd_enable", "restore_modes"}));
  }
}

void suspend_failures() {
  PowerReport report;
  {
    Board b(Family::Tahiti);
    uint32_t slot = 0;
    CHECK(b.vce.claim(5, 1, &slot) == AmdRadeonVceSessions::Result::Allocated);
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::VideoBusy && b.hooks.log.empty());
    CHECK(b.vce.release(slot, 5));
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok);
  }
  {
    Board b(Family::Tahiti);
    b.hooks.evict_ok = false;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::EvictFailed && b.hooks.log.back() == "evict_vram");
  }
  {
    Board b(Family::Tahiti);
    b.hooks.uvd_ok = false;   // reported, the suspend goes on
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok && report.uvd_close_failed);
  }
  {
    Board b(Family::Tahiti);
    b.hooks.suspend_ok = false;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::SuspendFailed && b.hooks.log.back() == "family_suspend");
  }
  {
    Board b(Family::Tahiti);
    b.hooks.pinned_ok = false;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::EvictFailed && b.hooks.log.back() == "evict_pinned");
  }
  {
    // Resume failures: AGP stops it; a failed family resume forces every fence; failed IB tests and cursors are reported at the end.
    Board b(Family::Tahiti);
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok);
    b.hooks.agp_ok = false;
    CHECK(b.cycle->resume(&report) == PowerStatus::AgpFailed && b.cycle->suspended());
    b.hooks.agp_ok = true;
    b.hooks.resume_ok = false;
    const uint64_t fence = b.gfx.submit(4, 1);
    CHECK(b.cycle->resume(&report) == PowerStatus::ResumeFailed && report.forced_rings == 0x9);
    CHECK(b.gfx.fences.last_complete() >= fence);
    b.hooks.resume_ok = true;
    b.hooks.ib_fail_count = 1;
    b.hooks.cursor_ok = false;
    b.hooks.log.clear();
    CHECK(b.cycle->resume(&report) == PowerStatus::CursorFailed && report.ib_tests_failed && b.hooks.log.back() == "restore_modes");
  }
}

void drain() {
  {
    // Outstanding fences that complete: waited for, nothing forced.
    Board b(Family::Tahiti);
    const uint64_t fence = b.gfx.submit(4, 1);
    b.gfx.slot = static_cast<uint32_t>(fence);
    PowerReport report;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok && report.forced_rings == 0);
    CHECK(b.gfx.fences.last_complete() == fence);
  }
  {
    // The DMA ring is locked up: its wait ends in a deadlock (at the half-second check) and its fences are forced complete.
    Board b(Family::Tahiti);
    const uint64_t fence = b.dma.submit(4, 1);
    b.dma.locked = true;
    PowerReport report;
    CHECK(b.cycle->suspend(SuspendKind::Suspend, &report) == PowerStatus::Ok);
    CHECK(report.forced_rings == (1u << static_cast<uint32_t>(RingIndex::Dma0)));
    CHECK(b.dma.fences.last_complete() >= fence);
  }
}

void backup_replay() {
  {
    TestRing r(16);
    std::vector<uint32_t> out(16, 0);
    CHECK(ring_backup(r.ring, 0, ArrayView<uint32_t>(out.data(), out.size())) == 0);   // empty
    (void)r.submit(8, 1);                 // words 0..7
    r.rptr = 8;
    (void)r.submit(8, 11);                // words 8..15, the write pointer wraps to 0
    r.rptr = 12;
    (void)r.submit(4, 21);                // words 0..3
    CHECK(r.ring.wptr() == 4);
    CHECK(ring_backup(r.ring, 10, ArrayView<uint32_t>(out.data(), out.size())) == 10);
    CHECK(std::vector<uint32_t>(out.begin(), out.begin() + 10) == (std::vector<uint32_t>{13, 14, 15, 16, 17, 18, 21, 22, 23, 24}));
    CHECK(ring_backup(r.ring, 10 + 16, ArrayView<uint32_t>(out.data(), out.size())) == 10);   // the pointer is taken modulo the size
    CHECK(ring_backup(r.ring, 10, ArrayView<uint32_t>(out.data(), 9)) == 0);                  // does not fit
    TestRing fresh(16);
    r.rptr = 4;
    CHECK(ring_replay(fresh.ring, ArrayView<const uint32_t>(out.data(), 10)));
    CHECK(fresh.memory[0] == 13 && fresh.memory[9] == 24 && fresh.memory[10] == 0x80000000u && fresh.memory[11] == 0x80000000u);
    CHECK(fresh.written.back() == 12);
    CHECK(ring_replay(fresh.ring, ArrayView<const uint32_t>(out.data(), 0)));
    std::vector<uint32_t> big(17, 1);
    CHECK(!ring_replay(fresh.ring, ArrayView<const uint32_t>(big.data(), big.size())));
  }
}

void gpu_reset() {
  {
    // GFX has commands after its saved read pointer: replayed; DMA has no saved pointer: forced complete.
    Board b(Family::Tahiti);
    const uint64_t gfx_fence = b.gfx.submit(8, 1);
    const uint64_t dma_fence = b.dma.submit(4, 1);
    b.hooks.rptr[0] = 4;
    b.hooks.rptr_known[static_cast<uint32_t>(RingIndex::Dma0)] = false;
    b.mmio.poke(b.hooks.scratch0, 0x100);
    PowerReport report;
    CHECK(b.cycle->gpu_reset(&report) == PowerStatus::Ok);
    CHECK(b.hooks.log == (Log{"family_suspend", "family_reset", "family_resume", "pm_resume", "encoder_init", "hpd_enable", "ib_tests"}));
    CHECK(report.resets == 1 && report.replayed_rings == 1 && report.forced_rings == (1u << static_cast<uint32_t>(RingIndex::Dma0)));
    CHECK(b.scratch_kept());
    CHECK(b.gfx.memory[8] == 5 && b.gfx.memory[11] == 8 && b.gfx.ring.wptr() == 12);   // words 4..7 again after the old ones
    CHECK(b.gfx.fences.last_complete() < gfx_fence && b.dma.fences.last_complete() >= dma_fence);
  }
  {
    // The IB tests fail with the replay: reset again without it (the replayed ring's fences forced), then they pass.
    Board b(Family::Tahiti);
    (void)b.gfx.submit(8, 1);
    b.hooks.ib_fail_count = 1;
    PowerReport report;
    CHECK(b.cycle->gpu_reset(&report) == PowerStatus::Ok);
    CHECK(report.resets == 2 && !report.ib_tests_failed && (report.forced_rings & 1) != 0);
    CHECK(b.hooks.log == (Log{"family_suspend", "family_reset", "family_resume", "pm_resume", "encoder_init", "hpd_enable", "ib_tests",
                              "family_suspend", "family_reset", "family_resume", "pm_resume", "encoder_init", "hpd_enable", "ib_tests"}));
  }
  {
    // Nothing replayed and the IB tests fail: no second reset. Twice failing: IbTestFailed after two resets.
    Board b(Family::Tahiti);
    b.hooks.ib_fail_count = 1;
    PowerReport report;
    CHECK(b.cycle->gpu_reset(&report) == PowerStatus::IbTestFailed && report.resets == 1 && report.ib_tests_failed);
    Board c(Family::Tahiti);
    (void)c.gfx.submit(8, 1);
    c.hooks.ib_fail_count = 2;
    CHECK(c.cycle->gpu_reset(&report) == PowerStatus::IbTestFailed && report.resets == 2 && report.ib_tests_failed);
  }
  {
    // A failed reset or resume: every fence forced, no IB test, the status says which.
    Board b(Family::Tahiti, flag::kPcie, false);
    const uint64_t fence = b.gfx.submit(8, 1);
    b.hooks.reset_ok = false;
    PowerReport report;
    CHECK(b.cycle->gpu_reset(&report) == PowerStatus::ResetFailed && report.forced_rings == 0x9 && report.replayed_rings == 0);
    CHECK(b.gfx.fences.last_complete() >= fence);
    CHECK(b.hooks.log == (Log{"family_suspend", "family_reset", "pm_resume", "hpd_enable"}));
    Board c(Family::Tahiti);
    c.hooks.resume_ok = false;
    CHECK(c.cycle->gpu_reset(&report) == PowerStatus::ResumeFailed && report.forced_rings == 0x9);
  }
  {
    // Two threads reset the same device: the second waits for the first, then runs its own.
    Board b(Family::Tahiti);
    PowerReport r1, r2;
    PowerStatus s1 = PowerStatus::ResetFailed, s2 = PowerStatus::ResetFailed;
    std::thread t1([&] { s1 = b.cycle->gpu_reset(&r1); });
    std::thread t2([&] { s2 = b.cycle->gpu_reset(&r2); });
    t1.join();
    t2.join();
    CHECK(s1 == PowerStatus::Ok && s2 == PowerStatus::Ok && b.hooks.log.size() == 14);
  }
}

struct Config final : IAmdRadeonPciConfig {
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  bool ok = true;
  bool config_write32(uint32_t offset, uint32_t value) override {
    writes.push_back({offset, value});
    return ok;
  }
};

void pci_reset() {
  Config config;
  CHECK(pci_config_reset(AmdRadeonChip(Family::Tahiti, flag::kPcie, 0x6798), config));
  CHECK(pci_config_reset(AmdRadeonChip(Family::Hawaii, flag::kPcie, 0x67b0), config));
  CHECK(config.writes == (std::vector<std::pair<uint32_t, uint32_t>>{{0x7c, 0x39d5e86b}, {0x7c, 0x39d5e86b}}));
  CHECK(!pci_config_reset(AmdRadeonChip(Family::Cayman, flag::kPcie, 0x6718), config) && config.writes.size() == 2);
  config.ok = false;
  CHECK(!pci_config_reset(AmdRadeonChip(Family::Verde, flag::kPcie, 0x6820), config));
  CHECK(power_status_name(PowerStatus::VideoBusy)[0] != '?');
}

}  // namespace

int main() {
  suspend_resume();
  suspend_failures();
  drain();
  backup_replay();
  gpu_reset();
  pci_reset();
  if (g_failed != 0) {
    printf("AmdRadeonPowerCycleTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonPowerCycleTest: all passed\n");
  return 0;
}
