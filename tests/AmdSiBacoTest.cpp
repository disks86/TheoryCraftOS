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

// Host test of BACO (docs/Hardware/AMD/SouthernSeaIslands.Baco.md, main document 15.6) against FakeAmdSiGpu with a BACO_CNTL model that
// answers the handshake the way the companion's polls expect (BACO_MODE after the enter request; power good, the 0x1C00 field, bit 8 and
// BACO_MODE clear along the exit). Covered: the generated tables against the companion's rows (counts and samples), the board test, every
// register the sequences leave changed (direct and through the SMC pair), the order of the tables, the poll time-outs and where they stop,
// the "already in that state" cases, the 20 ms regulator rule, the reset's enter-then-exit rule, and the chips without BACO.
#include <stdio.h>
#include <algorithm>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBaco.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::Bonaire, bool model = true) : gpu(Gen::Gfx7), access(gpu.bar, Generation::Gfx7, time), baco(access, chip) {
    gpu.smc_poke(0xC050015C, 0x2);   // the SPLL status bit the bypass-clock table polls
    if (model) {
      gpu.bar.define(kBacoCntl).on_write([this](uint64_t v) {
        uint32_t s = static_cast<uint32_t>(v);
        if (v & 0x8) s |= 0x40;                                         // BACO entered
        if ((v & 0x40) && (v & 0x10) && !(v & 0x8)) s |= 0x200;         // exit: power good
        if ((v & 0x200) && (v & 0x4)) s |= 0x1C00;
        if ((v & 0x1C00) && (v & 0x80)) s |= 0x100;
        if ((v & 0x100) && !(v & 0x1)) s &= ~0x40u;                     // BACO left
        gpu.bar.poke(kBacoCntl, s);
      });
    }
  }
  size_t first_write(uint64_t offset) const {
    const auto writes = gpu.bar.writes();
    for (size_t i = 0; i < writes.size(); ++i) {
      if (writes[i].offset == offset) return i;
    }
    return SIZE_MAX;
  }
  size_t last_write(uint64_t offset) const {
    const auto writes = gpu.bar.writes();
    size_t found = SIZE_MAX;
    for (size_t i = 0; i < writes.size(); ++i) {
      if (writes[i].offset == offset) found = i;
    }
    return found;
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiBaco baco;
};

void test_tables() {
  // Step counts of the companion's seven tables.
  CHECK_EQ(sizeof(tables::kBacoGpio) / sizeof(tables::BacoStep), 10);
  CHECK_EQ(sizeof(tables::kBacoEnableFbReqRej) / sizeof(tables::BacoStep), 3);
  CHECK_EQ(sizeof(tables::kBacoUseBclk) / sizeof(tables::BacoStep), 19);
  CHECK_EQ(sizeof(tables::kBacoTurnOffPlls) / sizeof(tables::BacoStep), 34);
  CHECK_EQ(sizeof(tables::kBacoEnterBaco) / sizeof(tables::BacoStep), 10);
  CHECK_EQ(sizeof(tables::kBacoExitBaco) / sizeof(tables::BacoStep), 12);
  CHECK_EQ(sizeof(tables::kBacoCleanBaco) / sizeof(tables::BacoStep), 3);
  // Samples: use_bclk step 4 (update 0x204 mask 0x400000 shift 22 value 1), exit step 4 (wait 20 ms), enter step 10 (poll BACO_MODE).
  CHECK(tables::kBacoUseBclk[3].op == tables::BacoOp::Update && tables::kBacoUseBclk[3].offset == 0x204 &&
        tables::kBacoUseBclk[3].mask == 0x400000 && tables::kBacoUseBclk[3].shift == 22 && tables::kBacoUseBclk[3].value == 1);
  CHECK(tables::kBacoExitBaco[3].op == tables::BacoOp::Wait && tables::kBacoExitBaco[3].value == 20);
  CHECK(tables::kBacoEnterBaco[9].op == tables::BacoOp::Poll && tables::kBacoEnterBaco[9].mask == 0x40 && tables::kBacoEnterBaco[9].value == 0x40);
  CHECK(tables::kBacoGpio[3].op == tables::BacoOp::Write && tables::kBacoGpio[3].offset == 0x608 && tables::kBacoGpio[3].value == 0xFF77FFFF);
  CHECK(tables::kBacoCleanBaco[2].offset == 0xC150);
}

void test_supported() {
  CHECK(baco_supported(Chip::Bonaire, true, kStrapBifPxCapable));
  CHECK(baco_supported(Chip::Hawaii, true, 0xFFFFFFFF));
  CHECK(!baco_supported(Chip::Hawaii, false, kStrapBifPxCapable));
  CHECK(!baco_supported(Chip::Bonaire, true, ~kStrapBifPxCapable));
  CHECK(!baco_supported(Chip::Kaveri, true, kStrapBifPxCapable));
  CHECK(!baco_supported(Chip::Tahiti, true, kStrapBifPxCapable));
  Rig rig;
  rig.gpu.bar.poke(kCcBifBxFusestrap0, 0x2);
  CHECK_EQ(rig.baco.fusestrap(), 2);
  CHECK(baco_supported(Chip::Bonaire, true, rig.baco.fusestrap()));
}

void test_enter_and_exit() {
  Rig rig(Chip::Hawaii);
  rig.gpu.bar.poke(0x6510, 0x80000000);   // DC_GPIO_GENERIC_MASK: the update ORs into what is there
  rig.gpu.bar.poke(0x2BB0, 0x00000800);   // MPLL_CNTL_MODE
  rig.gpu.bar.poke(0x2BA0, 0x00000300);
  rig.gpu.bar.poke(0x2B50, 0x00000031);
  rig.gpu.bar.poke(0x5490, 0x1);
  rig.gpu.smc_poke(0xC0500144, 0x00C00000);
  rig.gpu.smc_poke(0xC0500170, 0x08000000);
  rig.gpu.smc_poke(0xC0500204, 0x00001C01);
  rig.gpu.smc_poke(0xC05001A4, 0x8);
  rig.gpu.smc_poke(0xC05001AC, 0xFFFFFF);
  BacoResult r = rig.baco.enter();
  CHECK(r.status == BacoStatus::Done);
  CHECK(rig.baco.in_baco());
  // GPIO pads.
  CHECK_EQ(rig.gpu.bar.peek(0x608), 0xFF77FFFF);
  CHECK_EQ(rig.gpu.bar.peek(0x6520), 0xFFFFFFFF);
  CHECK_EQ(rig.gpu.bar.peek(0x6510), 0x83333333);
  CHECK_EQ(rig.gpu.bar.peek(0x6590), 0x1111);
  // Framebuffer requests rejected.
  CHECK_EQ(rig.gpu.smc_peek(0xC0300024) & 1, 1);
  CHECK_EQ(rig.gpu.bar.peek(0x5490), 0);
  // Bypass clocks and PLLs off (SMC space and direct registers).
  CHECK_EQ(rig.gpu.smc_peek(0xC0500140), 0x9);           // bit 3 (use_bclk), bit 0 set, bit 1 clear (turn_off_plls)
  CHECK_EQ(rig.gpu.smc_peek(0xC0500144), 0);             // bits 22 and 23 set and cleared again
  CHECK_EQ(rig.gpu.smc_peek(0xC0500170), 0x06000000);    // bit 26 and 25 set, 27 cleared
  CHECK_EQ(rig.gpu.smc_peek(0xC050019C), 0x0400);        // MPLL_CLKOUT_SEL 2, then 4
  CHECK_EQ(rig.gpu.smc_peek(0xC0500204), 0);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001A4), 0);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001AC), 0x020202);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001A8), 0x0202);
  CHECK_EQ(rig.gpu.bar.peek(0x2BB0), 0x80000100);
  CHECK_EQ(rig.gpu.bar.peek(0x2BD4), 6);
  for (uint64_t o : {0x2930u, 0x2948u, 0x2934u, 0x294Cu}) CHECK_EQ(rig.gpu.bar.peek(o), 0x7740);
  CHECK_EQ(rig.gpu.bar.peek(0x2BA0), 0);
  CHECK_EQ(rig.gpu.bar.peek(0x2B50), 0x01);
  CHECK_EQ(rig.gpu.bar.peek(0x04F0) & 1, 1);
  CHECK_EQ(rig.gpu.bar.peek(0x5C1C) & 7, 7);
  // The tables in order: GPIO, FB reject, bypass clock, PLLs, then BACO_CNTL.
  CHECK(rig.first_write(0x610) < rig.first_write(0x5490));
  CHECK(rig.last_write(0x5490) < rig.first_write(0x2BB0));
  CHECK(rig.first_write(0x04F0) < rig.first_write(0x2BD4));
  CHECK(rig.last_write(0x2B50) < rig.first_write(kBacoCntl));
  // The SMC data accesses went through the pair to the addresses the tables name.
  bool smc_seen = false;
  for (const auto& w : rig.gpu.smc_writes()) smc_seen |= w.first == 0xC0500140;
  CHECK(smc_seen);
  // Entering again: already in BACO, nothing written.
  const uint64_t writes = rig.gpu.bar.write_count();
  CHECK(rig.baco.enter().status == BacoStatus::AlreadyInState);
  CHECK_EQ(rig.gpu.bar.write_count(), writes);

  // Leave 30 ms later: no extra wait before the exit table, which waits its own 20 ms.
  rig.time.advance(30000);
  const uint64_t delay = rig.time.total_delay_us();
  r = rig.baco.exit();
  CHECK(r.status == BacoStatus::Done);
  CHECK(r.table == BacoTable::Clean);
  CHECK(!rig.baco.in_baco());
  CHECK_EQ(rig.time.total_delay_us() - delay, 20000);
  CHECK_EQ(rig.gpu.bar.peek(kBacoCntl) & 0x9F, 0x84);   // BACO_EN and the other requests as the exit table left them
  // Clean-up.
  CHECK_EQ(rig.gpu.bar.peek(0x173C), 0);
  CHECK_EQ(rig.gpu.bar.peek(0x1740), 0);
  CHECK(rig.first_write(0xC150) != SIZE_MAX);
  CHECK(rig.baco.exit().status == BacoStatus::AlreadyInState);
}

void test_regulator_wait() {
  // Exit right after enter: 20 ms before the table, 20 ms in it.
  {
    Rig rig;
    CHECK(rig.baco.enter().status == BacoStatus::Done);
    const uint64_t delay = rig.time.total_delay_us();
    CHECK(rig.baco.exit().status == BacoStatus::Done);
    CHECK_EQ(rig.time.total_delay_us() - delay, 40000);
  }
  // 5 ms after enter: 15 ms more.
  {
    Rig rig;
    CHECK(rig.baco.enter().status == BacoStatus::Done);
    rig.time.advance(5000);
    const uint64_t delay = rig.time.total_delay_us();
    CHECK(rig.baco.exit().status == BacoStatus::Done);
    CHECK_EQ(rig.time.total_delay_us() - delay, 35000);
  }
  // A chip found in BACO (entered by someone else): the full 20 ms.
  {
    Rig rig;
    rig.gpu.bar.poke(kBacoCntl, 0x4B);
    const uint64_t delay = rig.time.total_delay_us();
    CHECK(rig.baco.exit().status == BacoStatus::Done);
    CHECK_EQ(rig.time.total_delay_us() - delay, 40000);
  }
}

void test_failures() {
  // The SPLL status never comes: use_bclk step 6 times out after 5000 reads, 1 ms apart; BACO_CNTL never touched.
  {
    Rig rig;
    rig.gpu.smc_poke(0xC050015C, 0);
    const uint64_t before = rig.time.total_delay_us();
    BacoResult r = rig.baco.enter();
    CHECK(r.status == BacoStatus::PollTimeout);
    CHECK(r.table == BacoTable::UseBypassClock);
    CHECK_EQ(r.step, 6);
    CHECK_EQ(rig.time.total_delay_us() - before, kBacoPollReads * kBacoPollIntervalUs);
    CHECK(rig.first_write(kBacoCntl) == SIZE_MAX);
    CHECK(rig.first_write(0x04F0) == SIZE_MAX);   // turn_off_plls not started
    CHECK(baco_status_name(r.status) != nullptr && baco_table_name(r.table) != nullptr);
    // The reset stops there: no exit request.
    r = rig.baco.reset();
    CHECK(r.status == BacoStatus::PollTimeout);
    for (const auto& w : rig.gpu.bar.writes()) CHECK(w.offset != kBacoCntl);
  }
  // No BACO_MODE: enter step 10 times out, with the last value read.
  {
    Rig rig(Chip::Bonaire, false);
    BacoResult r = rig.baco.enter();
    CHECK(r.status == BacoStatus::PollTimeout);
    CHECK(r.table == BacoTable::Enter);
    CHECK_EQ(r.step, 10);
    CHECK_EQ(r.last_value & 0x40, 0);
    CHECK_EQ(r.last_value & 0xB, 0xB);
  }
  // Exit stuck at power good (step 5): the clean-up table does not run.
  {
    Rig rig(Chip::Bonaire, false);
    rig.gpu.bar.poke(kBacoCntl, 0x4B);
    BacoResult r = rig.baco.exit();
    CHECK(r.status == BacoStatus::PollTimeout);
    CHECK(r.table == BacoTable::Exit);
    CHECK_EQ(r.step, 5);
    CHECK(rig.first_write(0x173C) == SIZE_MAX);
  }
  // Chips without BACO.
  for (Chip chip : {Chip::Tahiti, Chip::Kaveri, Chip::Kabini}) {
    Rig rig(chip);
    CHECK(rig.baco.enter().status == BacoStatus::NotSupported);
    CHECK(rig.baco.exit().status == BacoStatus::NotSupported);
    CHECK(rig.baco.reset().status == BacoStatus::NotSupported);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
}

void test_reset() {
  Rig rig(Chip::Hawaii);
  BacoResult r = rig.baco.reset();
  CHECK(r.status == BacoStatus::Done);
  CHECK(!rig.baco.in_baco());
  CHECK(rig.first_write(0x610) < rig.first_write(0x173C));
  // Already in BACO: the reset leaves it.
  Rig found;
  found.gpu.bar.poke(kBacoCntl, 0x4B);
  CHECK(found.baco.reset().status == BacoStatus::Done);
  CHECK(!found.baco.in_baco());
  CHECK(found.first_write(0x610) == SIZE_MAX);   // the enter tables did not run
}

}  // namespace

int main() {
  test_tables();
  test_supported();
  test_enter_and_exit();
  test_regulator_wait();
  test_failures();
  test_reset();
  if (g_failed != 0) {
    printf("AmdSiBacoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiBacoTest: all passed\n");
  return 0;
}
