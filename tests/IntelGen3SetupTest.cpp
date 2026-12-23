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

// The fixed setup and the interrupts of the Gen3 unit (docs/Hardware/Intel/Gen3.md 7 steps 9 to 13, 14.1, 14.2, 15.1): exact register
// write sequences per chip class, the user interrupt masked unless a waiter exists (also with several threads), and the handler order.
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Setup.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen3;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

void test_clear_fences() {
  RegisterModel g2("mmio", 512 * 1024);
  CHECK(clear_fences(chip_of(0x2582), g2) == Status::Ok);
  std::vector<W> want;
  for (uint32_t i = 0; i < 8; ++i) want.push_back({0x2000 + 4 * i, 0});
  CHECK(g2.wrote_exactly(want));
  for (uint32_t i = 0; i < 8; ++i) CHECK(g2.read_count(0x2000 + 4 * i) == 1);
  RegisterModel g3("mmio", 512 * 1024);
  CHECK(clear_fences(chip_of(0x2772), g3) == Status::Ok);
  CHECK(g3.write_count() == 16 && g3.writes()[8].offset == 0x3000 && g3.writes()[15].offset == 0x301c);
  // Each write is followed by its read.
  const auto acc = g3.accesses();
  for (size_t i = 0; i + 1 < acc.size(); i += 2) CHECK(acc[i].write && !acc[i + 1].write && acc[i].offset == acc[i + 1].offset);
  g3.set_dead(true);
  CHECK(clear_fences(chip_of(0x2772), g3) == Status::Dead);
}

void test_clear_error_state() {
  RegisterModel m("mmio", 512 * 1024);
  CHECK(clear_error_state(chip_of(0x2772), m) == 0);
  CHECK(m.wrote_exactly({{reg::kPgtblEr, 0}, {reg::kIpeir, 0}, {reg::kEir, 0}}));
  // Gen2: no PGTBL_ER write.
  RegisterModel g2("mmio", 512 * 1024);
  CHECK(clear_error_state(chip_of(0x2572), g2) == 0);
  CHECK(g2.wrote_exactly({{reg::kIpeir, 0}, {reg::kEir, 0}}));
  // Bits that stay: into EMR, master error to IIR.
  RegisterModel s("mmio", 512 * 1024);
  s.define(reg::kEir).read_only().reset_value(0x11);
  s.poke(reg::kEmr, 0x0f000000);
  CHECK(clear_error_state(chip_of(0x2772), s) == 0x11);
  CHECK(s.wrote_exactly({{reg::kPgtblEr, 0}, {reg::kIpeir, 0}, {reg::kEir, 0}, {reg::kEmr, 0x0f000011}, {reg::kIir, 0x8000}}));
}

void test_unused_rings() {
  RegisterModel i830("mmio", 512 * 1024);
  idle_unused_rings(chip_of(0x3577), i830);
  std::vector<W> want;
  for (uint32_t base : {0x2010u, 0x20d0u, 0x20e0u, 0x20f0u, 0x2100u}) {
    want.push_back({base + 0x3c, 0});
    want.push_back({base + 0x34, 0});
    want.push_back({base + 0x30, 0});
    want.push_back({base + 0x38, 0});
  }
  CHECK(i830.wrote_exactly(want));
  RegisterModel g3("mmio", 512 * 1024);
  idle_unused_rings(chip_of(0xa011), g3);
  CHECK(g3.wrote_exactly({{0x204c, 0}, {0x2044, 0}, {0x2040, 0}, {0x2048, 0}, {0x205c, 0}, {0x2054, 0}, {0x2050, 0}, {0x2058, 0}}));
  RegisterModel g2("mmio", 512 * 1024);
  idle_unused_rings(chip_of(0x2572), g2);
  CHECK(g2.write_count() == 8 && g2.writes()[0].offset == 0x210c && g2.writes()[4].offset == 0x211c);
}

void test_clock_gating() {
  // Gen3 (945G): D_STATE read-modify-write, then the masked writes.
  RegisterModel m("mmio", 512 * 1024);
  m.poke(reg::kDState, 0x40);
  CHECK(apply_clock_gating(chip_of(0x2772), m) == Status::Ok);
  CHECK(m.wrote_exactly({{reg::kDState, 0x4b}, {reg::kEcoskpd, 0x00010000}, {reg::kInstpm, 0x08000800}, {reg::kMiArbState, 0x08000800},
                         {reg::kMiArbState, 0x00040004}}));
  // Pineview: ECOSKPD bit 3 first.
  RegisterModel p("mmio", 512 * 1024);
  CHECK(apply_clock_gating(chip_of(0xa001), p) == Status::Ok);
  CHECK(p.wrote_exactly({{reg::kDState, 0x0b}, {reg::kEcoskpd, 0x00080008}, {reg::kEcoskpd, 0x00010000}, {reg::kInstpm, 0x08000800},
                         {reg::kMiArbState, 0x08000800}, {reg::kMiArbState, 0x00040004}}));
  // 85x and 865G.
  for (uint16_t id : {uint16_t{0x3582}, uint16_t{0x2572}}) {
    RegisterModel g("mmio", 512 * 1024);
    CHECK(apply_clock_gating(chip_of(id), g) == Status::Ok);
    CHECK(g.wrote_exactly({{reg::kRenclkGateD1, 1}, {reg::kMiState, 0x00030002}, {reg::kMemMode, 0x00040004}, {reg::kScpd0, 0x00400040}}));
  }
  // i830 and 845G.
  for (uint16_t id : {uint16_t{0x3577}, uint16_t{0x2562}}) {
    RegisterModel g("mmio", 512 * 1024);
    CHECK(apply_clock_gating(chip_of(id), g) == Status::Ok);
    CHECK(g.wrote_exactly({{reg::kMemMode, 0x000c000c}}));
  }
  RegisterModel d("mmio", 512 * 1024);
  d.set_dead(true);
  CHECK(apply_clock_gating(chip_of(0x2772), d) == Status::Dead);
}

// --- interrupts

struct FakeDisplay final : IIntelGen3DisplayInterrupts {
  std::vector<std::string>& log;
  uint32_t bits = reg::kIrqPipeAEvent | reg::kIrqPipeBEvent;
  explicit FakeDisplay(std::vector<std::string>& l) : log(l) {}
  void mask_and_clear() override { log.push_back("display mask"); }
  uint32_t always_unmasked() override { return bits; }
  void acknowledge(uint32_t iir) override { log.push_back("display ack " + std::to_string(iir)); }
  void handle() override { log.push_back("display handle"); }
};

struct FakeCompletion final : IIntelGen3Completion {
  std::vector<std::string>& log;
  explicit FakeCompletion(std::vector<std::string>& l) : log(l) {}
  void complete() override { log.push_back("complete"); }
};

void test_disable_and_clear() {
  std::vector<std::string> log;
  FakeDisplay display(log);
  RegisterModel m("mmio", 512 * 1024);
  IntelGen3Interrupts irq(chip_of(0x2772), m, &display);
  irq.disable_and_clear();
  CHECK(log.size() == 1 && log[0] == "display mask");
  CHECK(m.wrote_exactly({{reg::kEmr, 0xffffffff}, {reg::kEir, 0xffffffff}, {reg::kEir, 0xffffffff}, {reg::kImr, 0xffffffff},
                         {reg::kIer, 0}, {reg::kIir, 0xffffffff}, {reg::kIir, 0xffffffff}}));
  CHECK(m.read_count(reg::kEmr) == 1 && m.read_count(reg::kEir) == 2 && m.read_count(reg::kImr) == 1 && m.read_count(reg::kIir) == 2);
  CHECK(irq.imr() == 0xffffffff);
}

void test_enable_and_waiters() {
  std::vector<std::string> log;
  FakeDisplay display(log);
  RegisterModel m("mmio", 512 * 1024);
  m.define(reg::kIir).write_one_to_clear();
  IntelGen3Interrupts irq(chip_of(0x2772), m, &display);   // 945G: no FBC page-table quirk
  irq.enable();
  const uint32_t always = reg::kIrqPipeAEvent | reg::kIrqPipeBEvent | reg::kIrqMasterError;
  CHECK(irq.error_mask() == ~(reg::kErrRefreshTimer | reg::kErrPageTable));
  CHECK(m.wrote_exactly({{reg::kEir, 0xffffffff}, {reg::kEir, 0xffffffff}, {reg::kEmr, ~0x12u}, {reg::kIer, always | 2u}, {reg::kImr, ~always}}));
  CHECK(irq.imr() == ~always && (irq.imr() & reg::kIrqUser));
  // A waiter unmasks bit 1; a second changes nothing; the last one masks it again.
  m.clear_log();
  irq.add_waiter();
  irq.add_waiter();
  CHECK(m.wrote_exactly({{reg::kImr, ~always & ~2u}}));
  irq.remove_waiter();
  CHECK(m.write_count() == 1);
  irq.remove_waiter();
  CHECK(m.wrote_exactly({{reg::kImr, ~always & ~2u}, {reg::kImr, ~always}}));
  irq.remove_waiter();   // unbalanced: ignored
  CHECK(m.write_count() == 2);
  // Display bits change through the same copy; the user bit is not theirs.
  m.clear_log();
  irq.add_waiter();
  irq.update_display_mask(reg::kIrqPipeAVblank | reg::kIrqUser, 0);
  CHECK(irq.imr() == (~always & ~2u & ~reg::kIrqPipeAVblank));
  irq.update_display_mask(reg::kIrqPipeAVblank, reg::kIrqPipeAVblank);
  irq.update_display_mask(reg::kIrqPipeAVblank, reg::kIrqPipeAVblank);   // no change: no write
  CHECK(m.writes_to(reg::kImr).size() == 3);
  irq.remove_waiter();
  // FBC chips keep the page-table error masked.
  for (uint16_t id : {uint16_t{0x3582}, uint16_t{0x2572}, uint16_t{0x2592}, uint16_t{0x27a2}, uint16_t{0x27ae}}) {
    RegisterModel f("mmio", 512 * 1024);
    IntelGen3Interrupts i(chip_of(id), f);
    i.enable();
    CHECK(f.writes_to(reg::kEmr) == std::vector<uint64_t>{~uint64_t{0x2} & 0xffffffffu});
    CHECK(f.writes_to(reg::kIer) == std::vector<uint64_t>{0x8002});
  }
  // A pending IIR at enable is cleared twice.
  RegisterModel p("mmio", 512 * 1024);
  p.poke(reg::kIir, 0x80);
  IntelGen3Interrupts pi(chip_of(0x2772), p);
  pi.enable();
  CHECK(p.writes_to(reg::kIir).size() == 2);
  // Enabled again with a waiter outstanding (after a reset): the user bit stays unmasked.
  RegisterModel r("mmio", 512 * 1024);
  IntelGen3Interrupts ri(chip_of(0x2772), r);
  ri.add_waiter();
  ri.enable();
  CHECK((ri.imr() & reg::kIrqUser) == 0 && (r.writes_to(reg::kImr).back() & reg::kIrqUser) == 0);
}

void test_waiters_from_threads() {
  RegisterModel m("mmio", 512 * 1024);
  IntelGen3Interrupts irq(chip_of(0x29c2), m);
  irq.enable();
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&irq, t] {
      for (int i = 0; i < 2000; ++i) {
        irq.add_waiter();
        if (t & 1) irq.update_display_mask(reg::kIrqPipeBVblank, (i & 1) ? reg::kIrqPipeBVblank : 0);
        irq.remove_waiter();
      }
    });
  }
  for (auto& t : threads) t.join();
  // Balanced: the user interrupt ends masked, and the register holds the software copy.
  CHECK((irq.imr() & reg::kIrqUser) != 0);
  CHECK(m.peek(reg::kImr) == irq.imr());
}

void test_handler() {
  std::vector<std::string> log;
  FakeDisplay display(log);
  FakeCompletion completion(log);
  RegisterModel m("mmio", 512 * 1024);
  m.define(reg::kIir).write_one_to_clear();
  m.define(reg::kEir).write_one_to_clear();
  IntelGen3Interrupts irq(chip_of(0x2772), m, &display);
  // Not ours.
  InterruptReport r = irq.handle(&completion);
  CHECK(!r.ours && log.empty() && m.write_count() == 0);
  // User interrupt and a pipe event.
  m.poke(reg::kIir, reg::kIrqUser | reg::kIrqPipeAEvent);
  m.clear_log();
  r = irq.handle(&completion);
  CHECK(r.ours && r.user && r.eir == 0);
  CHECK(m.wrote_exactly({{reg::kIir, 0x42}}));
  CHECK(log == (std::vector<std::string>{"display ack 66", "complete", "display handle"}));
  CHECK(m.peek(reg::kIir) == 0);
  // Master error that clears.
  log.clear();
  m.poke(reg::kIir, reg::kIrqMasterError);
  m.poke(reg::kEir, reg::kErrInstruction);
  m.poke(reg::kPgtblEr, 0x10);
  m.clear_log();
  r = irq.handle(&completion);
  CHECK(r.eir == 1 && r.stuck == 0 && r.pgtbl_er == 0x10 && !r.user);
  CHECK(m.wrote_exactly({{reg::kEir, 1}, {reg::kIir, 0x8000}}));
  CHECK(log == (std::vector<std::string>{"display ack 32768", "display handle"}));
  // Master error that sticks: the EMR dance.
  m.define(reg::kEir).write_one_to_clear(0).read_only();
  m.poke(reg::kEir, reg::kErrPageTable);
  m.poke(reg::kEmr, 0xffffffed);
  m.poke(reg::kIir, reg::kIrqMasterError);
  m.clear_log();
  r = irq.handle(nullptr);
  CHECK(r.eir == 0x10 && r.stuck == 0x10);
  CHECK(m.wrote_exactly({{reg::kEir, 0x10}, {reg::kEmr, 0xffffffff}, {reg::kEmr, 0xfffffffd}, {reg::kIir, 0x8000}}));
  // A device that went away.
  m.set_dead(true);
  r = irq.handle(&completion);
  CHECK(!r.ours);
}

}  // namespace

int main() {
  test_clear_fences();
  test_clear_error_state();
  test_unused_rings();
  test_clock_gating();
  test_disable_and_clear();
  test_enable_and_waiters();
  test_waiters_from_threads();
  test_handler();
  if (g_failed) {
    printf("IntelGen3SetupTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3SetupTest: all checks passed\n");
  return 0;
}
