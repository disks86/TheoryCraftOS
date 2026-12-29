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

// The GT interrupts of docs/Hardware/Intel/Gen8Broadwell.md section 14 on the Gen8 GT model, with the values the document states:
//  - 14.3 the exact setup sequence on Broadwell GT2, GT3 and Cherryview (bank resets with both IIR writes and their posting reads,
//    0x09090909 / 0xf6f6f6f6 / 0x00000909, bank 2 left masked, the engine IMRs, the master last), display banks in standalone mode, a
//    dead device;
//  - 14.3 step 5 the waiter policy (0xfffff6f6 / 0xfffff6f7 / 0xf6f6ffff, posting reads, first and last waiter only);
//  - 14.4 the Broadwell and Cherryview orders (VLV_IER saved, zeroed and restored, VLV_IIR written back), every bank acknowledged with
//    the value read, the command streamer error (EIR read, EMR all-ones, EIR cleared, reset requested; masked in its bank until then),
//    the semaphore wait hint, PM events masked until pm_events_done, the PCU bank, the display path (gt_interrupt) that leaves the
//    master alone, an interrupt that is not ours, a dead device;
//  - threads: the fast routine and the deferred half racing on the bank IMR shadows.
#include <stdio.h>
#include <atomic>
#include <set>
#include <thread>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Interrupts.hpp"

using namespace hardware::intel_gen8;
using drivertest::IntelGen8Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMaster = 0x44200;
constexpr uint32_t imr(uint32_t bank) { return 0x44304 + 0x10 * bank; }
constexpr uint32_t iir(uint32_t bank) { return 0x44308 + 0x10 * bank; }
constexpr uint32_t ier(uint32_t bank) { return 0x4430c + 0x10 * bank; }

// The accesses of the interrupt registers and the engine IMR/EIR/EMR, without the forcewake traffic.
std::vector<RegisterModel::Access> irq_accesses(const RegisterModel& regs, size_t from = 0) {
  static const std::set<uint64_t> kForcewake = {0xa188, 0x130044, 0x13805c, 0x1300b0, 0x1300b4, 0x1300b8, 0x1300bc, 0x120008};
  std::vector<RegisterModel::Access> out;
  const auto all = regs.accesses();
  for (size_t i = from; i < all.size(); ++i)
    if (!kForcewake.count(all[i].offset)) out.push_back(all[i]);
  return out;
}

struct Step {
  uint32_t offset;
  uint32_t value;   // for a write
  bool write;
};
Step W(uint32_t o, uint32_t v) { return {o, v, true}; }
Step R(uint32_t o) { return {o, 0, false}; }

bool sequence_is(const std::vector<RegisterModel::Access>& got, const std::vector<Step>& want) {
  if (got.size() != want.size()) {
    printf("  %zu accesses, wanted %zu\n", got.size(), want.size());
    for (const auto& a : got) printf("   %s 0x%llx = 0x%llx\n", a.write ? "W" : "R", (unsigned long long)a.offset, (unsigned long long)a.value);
    return false;
  }
  for (size_t i = 0; i < want.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].write != want[i].write || (want[i].write && got[i].value != want[i].value)) {
      printf("  access %zu: %s 0x%llx = 0x%llx\n", i, got[i].write ? "W" : "R", (unsigned long long)got[i].offset,
             (unsigned long long)got[i].value);
      return false;
    }
  }
  return true;
}

void reset_steps(std::vector<Step>& s, uint32_t isr) {
  s.push_back(W(isr + 4, 0xffffffff));
  s.push_back(W(isr + 0xc, 0));
  s.push_back(W(isr + 8, 0xffffffff));
  s.push_back(R(isr + 8));
  s.push_back(W(isr + 8, 0xffffffff));
  s.push_back(R(isr + 8));
}

std::vector<Step> setup_steps(bool cherryview, bool vcs1, bool standalone) {
  std::vector<Step> s = {W(kMaster, 0), R(kMaster)};
  for (uint32_t bank = 0; bank < 4; ++bank) reset_steps(s, 0x44300 + 0x10 * bank);
  reset_steps(s, 0x444e0);
  if (standalone && cherryview) {
    s.push_back(W(0x1820a0, 0));
    s.push_back(W(0x1820a4, 0xffffffff));
    s.push_back(R(0x1820a4));
    s.push_back(W(0x1820a4, 0xffffffff));
    s.push_back(R(0x1820a4));
  } else if (standalone) {
    for (uint32_t isr : {0x44400u, 0x44410u, 0x44420u, 0x44440u, 0x44460u}) reset_steps(s, isr);
  }
  s.push_back(W(ier(0), 0x09090909));
  s.push_back(W(imr(0), 0xf6f6f6f6));
  s.push_back(W(ier(1), 0x09090909));   // both halves, VCS1 or not
  s.push_back(W(imr(1), 0xf6f6f6f6));
  s.push_back(W(ier(3), 0x00000909));
  s.push_back(W(imr(3), 0xfffff6f6));
  // Engine IMRs in the order of 5.1 (RCS, VCS0, VCS1, BCS, VECS): no waiter yet.
  const uint32_t idle_low = 0xfffff6f7, idle_high = 0xf6f7ffff;
  s.push_back(W(0x020a8, idle_low));
  s.push_back(R(0x020a8));
  s.push_back(W(0x120a8, idle_low));
  s.push_back(R(0x120a8));
  if (vcs1) {
    s.push_back(W(0x1c0a8, idle_high));
    s.push_back(R(0x1c0a8));
  }
  s.push_back(W(0x220a8, idle_high));
  s.push_back(R(0x220a8));
  s.push_back(W(0x1a0a8, idle_low));
  s.push_back(R(0x1a0a8));
  if (standalone) s.push_back(W(kMaster, 0x80000000));
  return s;
}

void make_iir_w1c(RegisterModel& regs) {
  for (uint32_t bank = 0; bank < 4; ++bank) regs.define(iir(bank)).write_one_to_clear();
  regs.define(0x444e8).write_one_to_clear();
  regs.define(0x1820a4).write_one_to_clear();
  for (uint32_t base : {0x2000u, 0x12000u, 0x1c000u, 0x22000u, 0x1a000u}) regs.define(base + 0xb0).write_one_to_clear();
}

// ---------------------------------------------------------------- 14.3

void test_values() {
  CHECK(IntelGen8Interrupts::ring_imr_value(Gen8Engine::Rcs, true) == 0xfffff6f6u);
  CHECK(IntelGen8Interrupts::ring_imr_value(Gen8Engine::Rcs, false) == 0xfffff6f7u);
  CHECK(IntelGen8Interrupts::ring_imr_value(Gen8Engine::Bcs, true) == 0xf6f6ffffu);
  CHECK(IntelGen8Interrupts::ring_imr_value(Gen8Engine::Vcs1, false) == 0xf6f7ffffu);
  CHECK(IntelGen8Interrupts::ring_imr_value(Gen8Engine::Vecs, true) == 0xfffff6f6u);
  CHECK(IntelGen8Interrupts::bank_enable(0) == 0x09090909u && IntelGen8Interrupts::bank_enable(1) == 0x09090909u);
  CHECK(IntelGen8Interrupts::bank_enable(2) == 0 && IntelGen8Interrupts::bank_enable(3) == 0x00000909u);
}

void test_setup() {
  struct Case {
    uint16_t id;
    bool chv, vcs1;
  };
  for (const Case& c : {Case{0x1616, false, false}, Case{0x162b, false, true}, Case{0x22b0, true, false}}) {
    for (bool standalone : {false, true}) {
      IntelGen8Rig rig(c.id);
      IntelGen8Interrupts irq(rig.uncore, rig.info);
      CHECK(irq.setup(standalone) == MemStatus::Ok);
      CHECK(sequence_is(irq_accesses(rig.gt.regs), setup_steps(c.chv, c.vcs1, standalone)));
      CHECK(rig.gt.regs.peek(ier(2)) == 0 && rig.gt.regs.peek(imr(2)) == 0xffffffffu);   // step 4
      // Teardown: everything masked again, every engine IMR all-ones.
      rig.gt.regs.clear_log();
      CHECK(irq.teardown(standalone) == MemStatus::Ok);
      CHECK(rig.gt.regs.peek(kMaster) == 0);
      for (uint32_t bank = 0; bank < 4; ++bank) CHECK(rig.gt.regs.peek(imr(bank)) == 0xffffffffu && rig.gt.regs.peek(ier(bank)) == 0);
      CHECK(rig.gt.regs.peek(0x020a8) == 0xffffffffu && rig.gt.regs.peek(0x220a8) == 0xffffffffu);
    }
  }
  // A dead device: the master reads all-ones after the first write, nothing else is written.
  IntelGen8Rig rig(0x1616);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  rig.gt.regs.set_dead(true);
  CHECK(irq.setup(true) == MemStatus::Dead);
  CHECK(rig.gt.regs.write_count() == 1);
}

void test_engine_imr_failure() {
  // The render well never wakes: the engine IMR cannot be written; setup fails and leaves every bank reset.
  IntelGen8Rig rig(0x1616);
  rig.gt.wells_answer = false;
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::NoWake);
  for (uint32_t bank = 0; bank < 4; ++bank) CHECK(rig.gt.regs.peek(imr(bank)) == 0xffffffffu && rig.gt.regs.peek(ier(bank)) == 0);
  CHECK(rig.gt.regs.writes_to(kMaster) == std::vector<uint64_t>{0});
}

void test_waiters() {
  IntelGen8Rig rig(0x1616);   // GT2: no VCS1
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(false) == MemStatus::Ok);
  rig.gt.regs.clear_log();
  CHECK(irq.add_waiter(Gen8Engine::Rcs) == MemStatus::Ok);
  CHECK(sequence_is(irq_accesses(rig.gt.regs), {W(0x020a8, 0xfffff6f6), R(0x020a8)}));
  rig.gt.regs.clear_log();
  CHECK(irq.add_waiter(Gen8Engine::Rcs) == MemStatus::Ok);   // a second waiter: nothing to write
  CHECK(irq_accesses(rig.gt.regs).empty());
  CHECK(irq.waiters(Gen8Engine::Rcs) == 2);
  CHECK(irq.remove_waiter(Gen8Engine::Rcs) == MemStatus::Ok);
  CHECK(irq_accesses(rig.gt.regs).empty());
  CHECK(irq.remove_waiter(Gen8Engine::Rcs) == MemStatus::Ok);
  CHECK(sequence_is(irq_accesses(rig.gt.regs), {W(0x020a8, 0xfffff6f7), R(0x020a8)}));
  CHECK(irq.remove_waiter(Gen8Engine::Rcs) == MemStatus::BadArgument);
  CHECK(irq.add_waiter(Gen8Engine::Vcs1) == MemStatus::BadArgument);
  CHECK(irq.add_waiter(Gen8Engine::Count) == MemStatus::BadArgument);
  rig.gt.regs.clear_log();
  CHECK(irq.add_waiter(Gen8Engine::Bcs) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(0x220a8) == 0xf6f6ffffu);
  // A waiter whose IMR cannot be written is not counted.
  IntelGen8Rig dead(0x1616);
  IntelGen8Interrupts irq2(dead.uncore, dead.info);
  dead.gt.wells_answer = false;
  CHECK(irq2.add_waiter(Gen8Engine::Rcs) == MemStatus::NoWake);
  CHECK(irq2.waiters(Gen8Engine::Rcs) == 0);
}

// ---------------------------------------------------------------- 14.4

void test_broadwell_handler() {
  IntelGen8Rig rig(0x162b);
  make_iir_w1c(rig.gt.regs);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::Ok);
  CHECK(irq.set_pm_events(hw::kPmUpThreshold | hw::kPmDownThreshold) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(ier(2)) == 0x30 && rig.gt.regs.peek(imr(2)) == 0xffffffcfu);

  // Not ours: no source bit, nothing written.
  rig.gt.regs.poke(kMaster, 0x80000000);
  rig.gt.regs.clear_log();
  CHECK(!irq.handle());
  CHECK(rig.gt.regs.write_count() == 0);

  // RCS: user, error and context switch; BCS: user; VCS1: semaphore wait; PM: up threshold; PCU bit 0.
  rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterRcs | hw::kMasterBcs | hw::kMasterVcs1 | hw::kMasterPm | hw::kMasterPcu);
  rig.gt.regs.poke(iir(0), 0x00010109);
  rig.gt.regs.poke(iir(1), 0x08000000);
  rig.gt.regs.poke(iir(2), 0x00000020);
  rig.gt.regs.poke(0x444e8, 0x1);
  rig.gt.regs.poke(0x020b0, 0x00010010);   // RCS EIR: an error in bits 15:0 (and a bit above)
  rig.gt.regs.poke(0x1c238, 0x00000042);   // VCS1 EXECLIST_STATUS_HI
  rig.gt.regs.clear_log();
  CHECK(irq.handle());
  CHECK(sequence_is(irq_accesses(rig.gt.regs),
                    {R(kMaster), W(kMaster, 0), R(iir(0)), W(iir(0), 0x00010109), W(imr(0), 0xf6f6f6fe), R(iir(1)), W(iir(1), 0x08000000),
                     R(iir(2)), W(iir(2), 0x20), W(imr(2), 0xffffffef), R(0x444e8), W(0x444e8, 0x1), W(kMaster, 0x80000000)}));
  CHECK(rig.gt.regs.peek(iir(0)) == 0 && rig.gt.regs.peek(iir(2)) == 0);

  rig.gt.regs.clear_log();
  Gen8InterruptWork work;
  CHECK(irq.take_work(&work) == MemStatus::Ok);
  CHECK(work.any());
  CHECK(work.events[static_cast<uint32_t>(Gen8Engine::Rcs)] == 0x0109);
  CHECK(work.events[static_cast<uint32_t>(Gen8Engine::Bcs)] == 0x0001);
  CHECK(work.events[static_cast<uint32_t>(Gen8Engine::Vcs1)] == 0x0800);
  CHECK(work.events[static_cast<uint32_t>(Gen8Engine::Vcs0)] == 0);
  CHECK(work.reset == engine_bit(Gen8Engine::Rcs) && work.eir[0] == 0x0010);
  CHECK(work.stalled == engine_bit(Gen8Engine::Vcs1) && work.stalled_context[static_cast<uint32_t>(Gen8Engine::Vcs1)] == 0x42);
  CHECK(work.pm_events == 0x20 && work.pcu == 1);
  CHECK(sequence_is(irq_accesses(rig.gt.regs), {R(0x020b0), W(0x020b4, 0xffffffff), W(0x020b0, 0x0010), W(imr(0), 0xf6f6f6f6), R(0x1c238)}));
  // PM events stay masked until the worker is done.
  CHECK(rig.gt.regs.peek(imr(2)) == 0xffffffefu);
  irq.pm_events_done();
  CHECK(rig.gt.regs.peek(imr(2)) == 0xffffffcfu);
  // Nothing new: an empty pass.
  CHECK(irq.take_work(&work) == MemStatus::Ok && !work.any());

  // An error event whose EIR is empty: no EMR write, no reset, unmasked again.
  rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterBcs);
  rig.gt.regs.poke(iir(0), 0x00080000);
  CHECK(irq.handle());
  CHECK(rig.gt.regs.peek(imr(0)) == 0xf6fef6f6u);
  rig.gt.regs.clear_log();
  CHECK(irq.take_work(&work) == MemStatus::Ok);
  CHECK(work.reset == 0 && work.events[static_cast<uint32_t>(Gen8Engine::Bcs)] == 0x0008);
  CHECK(rig.gt.regs.writes_to(0x220b4).empty() && rig.gt.regs.peek(imr(0)) == 0xf6f6f6f6u);

  // A bank whose master bit is clear is not read.
  rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterVecs);
  rig.gt.regs.poke(iir(0), 0x1);
  rig.gt.regs.clear_log();
  CHECK(irq.handle());
  CHECK(rig.gt.regs.read_count(iir(0)) == 0 && rig.gt.regs.read_count(iir(3)) == 1);

  // Dead: the master reads all-ones; nothing is written.
  rig.gt.regs.set_dead(true);
  rig.gt.regs.clear_log();
  CHECK(!irq.handle());
  CHECK(rig.gt.regs.write_count() == 0 && irq.dead_reads() == 1);
}

void test_cherryview_handler() {
  IntelGen8Rig rig(0x22b0);
  make_iir_w1c(rig.gt.regs);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::Ok);
  // Neither the master nor VLV_IIR: not ours.
  rig.gt.regs.clear_log();
  CHECK(!irq.handle());
  CHECK(rig.gt.regs.write_count() == 0);
  // The GT (RCS user interrupt) and a display bit in VLV_IIR.
  rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterRcs);
  rig.gt.regs.poke(iir(0), 0x1);
  rig.gt.regs.poke(0x1820a4, 0x40);
  rig.gt.regs.poke(0x1820a0, 0x1234);
  rig.gt.regs.clear_log();
  CHECK(irq.handle());
  CHECK(sequence_is(irq_accesses(rig.gt.regs),
                    {R(kMaster), R(0x1820a4), W(kMaster, 0), R(0x1820a0), W(0x1820a0, 0), R(iir(0)), W(iir(0), 1), W(0x1820a4, 0x40),
                     W(0x1820a0, 0x1234), W(kMaster, 0x80000000)}));
  // VLV_IIR alone is enough to be ours.
  rig.gt.regs.poke(kMaster, 0x80000000);
  rig.gt.regs.poke(0x1820a4, 0x80);
  CHECK(irq.handle());
  Gen8InterruptWork work;
  CHECK(irq.take_work(&work) == MemStatus::Ok);
  CHECK(work.events[0] == 0x1);
}

void test_display_path() {
  // The display handler owns the master: gt_interrupt reads and acknowledges the banks only.
  IntelGen8Rig rig(0x1616);
  make_iir_w1c(rig.gt.regs);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(false) == MemStatus::Ok);
  rig.gt.regs.poke(iir(1), 0x100);
  rig.gt.regs.clear_log();
  CHECK(irq.gt_interrupt(0x80000000u | hw::kMasterVcs0));
  CHECK(rig.gt.regs.writes_to(kMaster).empty() && rig.gt.regs.read_count(kMaster) == 0);
  CHECK(!irq.gt_interrupt(hw::kMasterVcs0));   // acknowledged: nothing left
  CHECK(!irq.gt_interrupt(hw::kMasterDePipeA));
  // Polling without a line.
  rig.gt.regs.poke(kMaster, hw::kMasterRcs);
  rig.gt.regs.poke(iir(0), 0x1);
  Gen8InterruptWork work;
  CHECK(irq.poll(false, &work) == MemStatus::Ok);
  CHECK(work.events[0] == 0x1 && work.events[1] == 0x100);
}

// The master register handed between the display and the GT (14.4): to the display, written 0 and nothing else; back to the GT, the
// display banks of step 2 reset (and left disabled) and the master enable set, the GT banks untouched; the whole handler works again.
void test_hand_over() {
  for (uint16_t id : {uint16_t{0x1616}, uint16_t{0x22b0}}) {
    const bool chv = id == 0x22b0;
    IntelGen8Rig rig(id);
    make_iir_w1c(rig.gt.regs);
    IntelGen8Interrupts irq(rig.uncore, rig.info);
    CHECK(irq.setup(false) == MemStatus::Ok);
    rig.gt.regs.poke(kMaster, 0x80000000);   // the display's install set it
    rig.gt.regs.clear_log();
    CHECK(irq.hand_over_master(false) == MemStatus::Ok);
    CHECK(sequence_is(irq_accesses(rig.gt.regs), {R(kMaster), W(kMaster, 0)}));
    // Back to the GT after the display's uninstall wrote 0.
    rig.gt.regs.clear_log();
    CHECK(irq.hand_over_master(true) == MemStatus::Ok);
    std::vector<Step> want = {R(kMaster)};
    if (chv) {
      want.push_back(W(0x1820a0, 0));
      want.push_back(W(0x1820a4, 0xffffffff));
      want.push_back(R(0x1820a4));
      want.push_back(W(0x1820a4, 0xffffffff));
      want.push_back(R(0x1820a4));
    } else {
      for (uint32_t isr : {0x44400u, 0x44410u, 0x44420u, 0x44440u, 0x44460u}) reset_steps(want, isr);
    }
    want.push_back(W(kMaster, 0x80000000));
    CHECK(sequence_is(irq_accesses(rig.gt.regs), want));
    // Standalone now: handle() is the whole handler.
    rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterRcs);
    rig.gt.regs.poke(iir(0), 0x1);
    CHECK(irq.handle());
    Gen8InterruptWork work;
    CHECK(irq.take_work(&work) == MemStatus::Ok && work.events[0] == 0x1);
    CHECK((rig.gt.regs.peek(kMaster) & 0x80000000) != 0);
    // A device that reads all-ones: Dead, nothing written.
    rig.gt.regs.set_dead(true);
    rig.gt.regs.clear_log();
    CHECK(irq.hand_over_master(true) == MemStatus::Dead && irq.hand_over_master(false) == MemStatus::Dead);
    CHECK(rig.gt.regs.writes().empty());
    rig.gt.regs.set_dead(false);
  }
}

// ---------------------------------------------------------------- threads

void test_threads() {
  IntelGen8Rig rig(0x1616);
  make_iir_w1c(rig.gt.regs);
  IntelGen8Interrupts irq(rig.uncore, rig.info);
  CHECK(irq.setup(true) == MemStatus::Ok);
  CHECK(irq.set_pm_events(0x30) == MemStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> errors{0}, pm{0};
  std::thread fast([&] {
    for (int i = 0; i < 3000; ++i) {
      rig.gt.regs.poke(iir(0), 0x00080008);   // RCS and BCS errors
      rig.gt.regs.poke(iir(2), 0x10);
      rig.gt.regs.poke(kMaster, 0x80000000 | hw::kMasterRcs | hw::kMasterBcs | hw::kMasterPm);
      (void)irq.handle();
    }
    stop = true;
  });
  std::thread slow([&] {
    Gen8InterruptWork work;
    while (!stop) {
      if (irq.take_work(&work) == MemStatus::Ok) {
        errors += (work.events[0] & hw::kEngineError) != 0;
        pm += work.pm_events != 0;
      }
      irq.pm_events_done();
      (void)irq.add_waiter(Gen8Engine::Rcs);
      (void)irq.remove_waiter(Gen8Engine::Rcs);
    }
  });
  fast.join();
  slow.join();
  Gen8InterruptWork work;
  CHECK(irq.take_work(&work) == MemStatus::Ok);
  irq.pm_events_done();
  errors += (work.events[0] & hw::kEngineError) != 0;
  CHECK(errors.load() >= 1 && pm.load() + (work.pm_events != 0) >= 1);
  // Whatever the interleaving, the registers end at the shadows' final values.
  CHECK(rig.gt.regs.peek(imr(0)) == 0xf6f6f6f6u);
  CHECK(rig.gt.regs.peek(imr(2)) == 0xffffffcfu);
  CHECK(rig.gt.regs.peek(0x020a8) == 0xfffff6f7u && irq.waiters(Gen8Engine::Rcs) == 0);
  CHECK(rig.gt.regs.violations().empty());
}

}  // namespace

int main() {
  test_values();
  test_setup();
  test_engine_imr_failure();
  test_waiters();
  test_broadwell_handler();
  test_cherryview_handler();
  test_display_path();
  test_hand_over();
  test_threads();
  if (g_failed) {
    printf("IntelGen8InterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8InterruptsTest: all passed\n");
  return 0;
}
