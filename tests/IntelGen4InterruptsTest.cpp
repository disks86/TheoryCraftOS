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

// Interrupts of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md section 14) on the register model: the exact reset and enable
// sequences of both schemes (965: EMR ~0x12; G4X: EMR ~0x3A and the video user bit; Ironlake: GT and DE registers, the PCU event on mobile
// parts only, the master enable last), user interrupts masked until a waiter exists, the handler (identity read, the master error with
// a stuck level error toggled through EMR, PGTBL_ER recorded, display bits handed over before the acknowledge, a second event latched
// behind the first, a shared line, a dead device), the Ironlake handler's DEIER bracket, argument checks, and waiters from several
// threads while the handler runs.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kG45 = 0x2E22, kIlkM = 0x0046, kIlkD = 0x0042;

// The writes since `from` without the Ironlake wake writes (0 to 0x209C).
std::vector<RegisterModel::Write> writes_since(const RegisterModel& regs, size_t from = 0) {
  std::vector<RegisterModel::Write> out;
  const std::vector<RegisterModel::Write> all = regs.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (!(all[i].offset == 0x209C && all[i].value == 0)) out.push_back(all[i]);
  return out;
}
bool same(const std::vector<RegisterModel::Write>& a, const std::vector<RegisterModel::Write>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].offset != b[i].offset || a[i].value != b[i].value) return false;
  return true;
}
void dump(const std::vector<RegisterModel::Write>& w) {
  for (const auto& x : w) printf("  %#llx <- %#llx\n", (unsigned long long)x.offset, (unsigned long long)x.value);
}

struct Display final : IIntelGen4DisplayInterrupts {
  std::atomic<uint32_t> seen{0};
  std::atomic<uint32_t> calls{0};
  RegisterModel* regs = nullptr;
  uint32_t iir = 0;
  bool iir_was_pending = false;
  void service(uint32_t identity) override {
    seen |= identity;
    ++calls;
    if (regs) iir_was_pending = regs->peek(iir) != 0;   // 14.1 step 3 runs before the acknowledge
  }
};

constexpr uint32_t kPipeAEvent = 1u << 6;   // a display bit of IIR (DisplayLegacy's)

void define_i9xx(IntelGen4Rig& rig) {
  rig.regs.define(0x20A4).write_one_to_clear();   // IIR
  rig.regs.define(0x20B0).write_one_to_clear();   // EIR
}

void test_965_reset_enable() {
  IntelGen4Rig rig(kG965);
  define_i9xx(rig);
  IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
  CHECK(irq.reset() == MemStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x2098, 0xFFFFFFFFu}, {0x20A8, 0xFFFFFFFFu}, {0x20A0, 0}, {0x20A4, 0xFFFFFFFFu}, {0x20A4, 0xFFFFFFFFu},
                                {0x20B4, 0xFFFFFFFFu}, {0x20B0, 0xFFFFFFFFu}, {0x20B0, 0xFFFFFFFFu}}));
  CHECK(rig.regs.read_count(0x20A8) >= 1 && rig.regs.read_count(0x20A4) >= 2);
  Display display;
  const size_t mark = rig.regs.writes().size();
  CHECK(irq.enable(kPipeAEvent, &display) == MemStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x20B4, ~0x12u}, {0x20A0, (1u << 1) | (1u << 15) | kPipeAEvent}, {0x20A8, ~(kPipeAEvent | (1u << 15))}},
                               mark));
  CHECK(irq.emr() == ~0x12u && irq.enabled() && !irq.stale_identity());
  // The 965 has no video ring: no waiter for it.
  CHECK(irq.add_waiter(Engine::Video) == MemStatus::BadArgument);
  CHECK(irq.remove_waiter(Engine::Render) == MemStatus::BadArgument);
  // Overlapping and orphaned display bits.
  CHECK(irq.enable(1u << 15, &display) == MemStatus::BadArgument);
  CHECK(irq.enable(kPipeAEvent, nullptr) == MemStatus::BadArgument);
  // Dead device.
  rig.regs.set_dead(true);
  CHECK(irq.reset() == MemStatus::Dead);
}

void test_g4x_enable_and_waiters() {
  IntelGen4Rig rig(kG45);
  define_i9xx(rig);
  rig.regs.poke(0x20A4, 1u << 1);   // a stale identity: step 2 finds IIR not 0 and clears it
  IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
  CHECK(irq.enable(0, nullptr) == MemStatus::Ok);
  CHECK(irq.stale_identity());
  CHECK(rig.regs.peek(0x20A4) == 0);
  CHECK(rig.regs.writes_to(0x20B4).back() == ~0x3Au);
  CHECK(rig.regs.writes_to(0x20A0).back() == ((1u << 1) | (1u << 25) | (1u << 15)));
  CHECK(rig.regs.peek(0x20A8) == ~(1u << 15));
  // Waiters (14.3): the render bit unmasked while a waiter exists, the video bit likewise, once per first/last.
  size_t mark = rig.regs.writes().size();
  CHECK(irq.add_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(irq.add_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x20A8, ~((1u << 15) | (1u << 1))}}, mark));
  CHECK(irq.add_waiter(Engine::Video) == MemStatus::Ok);
  CHECK(rig.regs.peek(0x20A8) == ~((1u << 15) | (1u << 1) | (1u << 25)));
  CHECK(irq.waiters(Engine::Render) == 2 && irq.waiters(Engine::Video) == 1);
  CHECK(irq.remove_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(rig.regs.peek(0x20A8) == ~((1u << 15) | (1u << 1) | (1u << 25)));
  CHECK(irq.remove_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(irq.remove_waiter(Engine::Video) == MemStatus::Ok);
  CHECK(rig.regs.peek(0x20A8) == ~(1u << 15));
  // A reset with a waiter left: everything masked; enable() unmasks the waiter's bit again.
  CHECK(irq.add_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(irq.reset() == MemStatus::Ok);
  CHECK(rig.regs.peek(0x20A8) == 0xFFFFFFFFu);
  mark = rig.regs.writes().size();
  CHECK(irq.add_waiter(Engine::Render) == MemStatus::Ok);   // disabled: the count only
  CHECK(rig.regs.writes().size() == mark);
  CHECK(irq.enable(0, nullptr) == MemStatus::Ok);
  CHECK(rig.regs.peek(0x20A8) == ~((1u << 15) | (1u << 1)));
}

void test_i9xx_handler() {
  IntelGen4Rig rig(kG45);
  define_i9xx(rig);
  IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
  Display display;
  display.regs = &rig.regs;
  display.iir = 0x20A4;
  CHECK(irq.enable(kPipeAEvent, &display) == MemStatus::Ok);
  InterruptEvents e;
  // Not ours.
  CHECK(!irq.handle(&e) && !e.ours && !e.dead && e.rounds == 1);
  // Render user + display: the display is serviced before the acknowledge.
  rig.regs.poke(0x20A4, (1u << 1) | kPipeAEvent);
  size_t mark = rig.regs.writes().size();
  CHECK(irq.handle(&e));
  CHECK(e.render_user && !e.video_user && !e.error && e.display == kPipeAEvent);
  CHECK(display.seen == kPipeAEvent && display.iir_was_pending);
  CHECK(rig.regs.wrote_exactly({{0x20A4, (1u << 1) | kPipeAEvent}}, mark));
  // A second event latched behind the first: a second round.
  rig.regs.define(0x20A4).script({1u << 25, 1u << 1, 0});
  CHECK(irq.handle(&e));
  CHECK(e.video_user && e.render_user && e.rounds == 3);
  // Master error with a page-table error and a stuck refresh-timer error (level: it comes back after the write-back).
  rig.regs.define(0x20A4).script({});
  rig.regs.poke(0x20A4, 1u << 15);
  rig.regs.poke(0x20B0, (1u << 5) | (1u << 1));
  rig.regs.define(0x20B0).on_write([&](uint64_t) { rig.regs.poke_bits(0x20B0, 1u << 1); });
  rig.regs.poke(0x2024, 0xABCD0001u);
  mark = rig.regs.writes().size();
  CHECK(irq.handle(&e));
  CHECK(e.error && e.eir == ((1u << 5) | (1u << 1)) && e.stuck == (1u << 1));
  CHECK(e.page_table_error && e.pgtbl_er == 0xABCD0001u);
  CHECK(rig.regs.wrote_exactly({{0x20B0, (1u << 5) | (1u << 1)}, {0x20B4, 0xFFFFFFFFu}, {0x20B4, ~0x3Au | (1u << 1)},
                                {0x20A4, 1u << 15}},
                               mark));
  CHECK(irq.emr() == (~0x3Au | (1u << 1)));
  // Dead.
  rig.regs.set_dead(true);
  CHECK(!irq.handle(&e) && e.dead);
}

void test_965_page_table_bit() {
  IntelGen4Rig rig(kG965);
  define_i9xx(rig);
  IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
  CHECK(irq.enable(0, nullptr) == MemStatus::Ok);
  rig.regs.poke(0x20A4, 1u << 15);
  rig.regs.poke(0x20B0, 1u << 4);   // the 965's page-table bit
  InterruptEvents e;
  CHECK(irq.handle(&e) && e.page_table_error && e.stuck == 0);
  CHECK(rig.regs.writes_to(0x20B4).size() == 1);   // only enable's: nothing stuck, no toggle
  // The 965 has no video user bit: bit 25 is not reported.
  rig.regs.poke(0x20A4, 1u << 25);
  CHECK(irq.handle(&e) && !e.video_user);
}

void test_ironlake() {
  for (uint16_t id : {kIlkM, kIlkD}) {
    IntelGen4Rig rig(id);
    rig.regs.define(0x44008).write_one_to_clear();
    rig.regs.define(0x44018).write_one_to_clear();
    IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
    CHECK(irq.reset() == MemStatus::Ok);
    CHECK(same(writes_since(rig.regs), {{0x44004, 0xFFFFFFFFu}, {0x44014, 0xFFFFFFFFu}, {0x4400C, 0}, {0x4401C, 0},
                                        {0x44008, 0xFFFFFFFFu}, {0x44018, 0xFFFFFFFFu}, {0x44008, 0xFFFFFFFFu},
                                        {0x44018, 0xFFFFFFFFu}, {0x2098, 0xFFFFFFFFu}}));
    Display display;
    constexpr uint32_t kDePipeA = 1u << 7;
    size_t mark = rig.regs.writes().size();
    CHECK(irq.enable(kDePipeA, &display) == MemStatus::Ok);
    const uint32_t de = kDePipeA | (rig.row.mobile ? (1u << 25) : 0u);
    const auto w = writes_since(rig.regs, mark);
    // DEIER has the PCU event on mobile parts; DEIMR keeps it masked until DRPS unmasks it (15.3 step 12).
    CHECK(same(w, {{0x44014, 0xFFFFFFFFu}, {0x4401C, 0x21}, {0x44004, ~kDePipeA}, {0x4400C, de}, {0x4400C, de | (1u << 31)}}));
    if (g_failed) dump(w);
    if (rig.row.mobile) {
      CHECK(!irq.pcu_event_unmasked());
      mark = rig.regs.writes().size();
      CHECK(irq.set_pcu_event(true) == MemStatus::Ok && irq.pcu_event_unmasked());
      CHECK(same(writes_since(rig.regs, mark), {{0x44004, ~(kDePipeA | (1u << 25))}}));
      // The choice survives a reset and the enable after it (recovery, resume).
      CHECK(irq.reset() == MemStatus::Ok);
      CHECK(irq.enable(kDePipeA, &display) == MemStatus::Ok);
      CHECK(rig.regs.peek(0x44004) == ~(kDePipeA | (1u << 25)));
      CHECK(irq.set_pcu_event(false) == MemStatus::Ok);
      CHECK(rig.regs.peek(0x44004) == ~kDePipeA);
      // While disabled the choice is only kept.
      CHECK(irq.reset() == MemStatus::Ok);
      mark = rig.regs.writes().size();
      CHECK(irq.set_pcu_event(true) == MemStatus::Ok);
      CHECK(writes_since(rig.regs, mark).empty());
      CHECK(irq.enable(kDePipeA, &display) == MemStatus::Ok);
      CHECK(rig.regs.peek(0x44004) == ~(kDePipeA | (1u << 25)));
    } else {
      CHECK(irq.set_pcu_event(true) == MemStatus::Unsupported);
    }
    // Waiters on GTIMR.
    CHECK(irq.add_waiter(Engine::Video) == MemStatus::Ok);
    CHECK(rig.regs.peek(0x44014) == ~(1u << 5));
    CHECK(irq.remove_waiter(Engine::Video) == MemStatus::Ok);
    CHECK(rig.regs.peek(0x44014) == 0xFFFFFFFFu);
    // Handler: DEIER bracket, GT then DE, each written back.
    rig.regs.poke(0x44018, 0x1);
    rig.regs.poke(0x44008, (1u << 25) | kDePipeA);
    mark = rig.regs.writes().size();
    InterruptEvents e;
    CHECK(irq.handle(&e));
    CHECK(e.render_user && !e.video_user && e.pcu_event && e.display == kDePipeA && display.calls == 1);
    const auto h = writes_since(rig.regs, mark);
    CHECK(same(h, {{0x4400C, de}, {0x44018, 0x1}, {0x44008, (1u << 25) | kDePipeA}, {0x4400C, de | (1u << 31)}}));
    if (g_failed) dump(h);
    CHECK(rig.regs.peek(0x4400C) == (de | (1u << 31)));
    // Nothing pending: still bracketed, not ours.
    CHECK(!irq.handle(&e) && !e.ours);
    CHECK(rig.regs.peek(0x4400C) == (de | (1u << 31)));
    // 15.1 stuck errors on Ironlake: EMR and the GT master-error identity.
    mark = rig.regs.writes().size();
    irq.mask_stuck_errors(1u << 1);
    CHECK(same(writes_since(rig.regs, mark), {{0x20B4, 0xFFFFFFFFu}, {0x44018, 1u << 3}}));
    rig.regs.set_dead(true);
    CHECK(!irq.handle(&e) && e.dead);
  }
}

void test_threads() {
  IntelGen4Rig rig(kG45);
  define_i9xx(rig);
  IntelGen4Interrupts irq(rig.mmio, rig.row.group, rig.row.mobile);
  CHECK(irq.enable(0, nullptr) == MemStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> errors{0};
  std::thread handler([&] {
    InterruptEvents e;
    while (!stop) {
      rig.regs.poke_bits(0x20A4, 1u << 1);
      (void)irq.handle(&e);
    }
  });
  std::vector<std::thread> waiters;
  for (int t = 0; t < 4; ++t)
    waiters.emplace_back([&, t] {
      const Engine engine = (t & 1) ? Engine::Video : Engine::Render;
      for (int i = 0; i < 500; ++i) {
        if (irq.add_waiter(engine) != MemStatus::Ok) ++errors;
        if (irq.remove_waiter(engine) != MemStatus::Ok) ++errors;
      }
    });
  for (auto& t : waiters) t.join();
  stop = true;
  handler.join();
  CHECK(errors == 0);
  CHECK(irq.waiters(Engine::Render) == 0 && irq.waiters(Engine::Video) == 0);
  CHECK(rig.regs.peek(0x20A8) == ~(1u << 15));
}

}  // namespace

int main() {
  test_965_reset_enable();
  test_g4x_enable_and_waiters();
  test_i9xx_handler();
  test_965_page_table_bit();
  test_ironlake();
  test_threads();
  if (g_failed) {
    printf("IntelGen4InterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4InterruptsTest: all passed\n");
  return 0;
}
