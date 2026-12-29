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

// The interrupt tree (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 14) against a register model whose IIRs are
// write-one-to-clear: the reset and enable sequences of the three chips (standalone and under DisplayLegacy), the waiters' RING_IMR /
// GTIMR / PMIMR order, the handler of Ivy Bridge / Haswell and of Bay Trail as exact access lists, the routine stopped at every one of
// its accesses and finished by the thread half, an interrupt arriving while the thread half owns the handler, dead devices, the RPS
// masking, and everything used from several threads at once.
#include <stdio.h>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Interrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;
namespace mem = hardware::intel_mem;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kOnes = 0xffffffffu;
constexpr uint32_t kDeier = 0x4400c, kDeimr = 0x44004, kDeiir = 0x44008;
constexpr uint32_t kSdeier = 0xc400c, kSdeimr = 0xc4004, kSdeiir = 0xc4008;
constexpr uint32_t kGtimr = 0x44014, kGtiir = 0x44018, kGtier = 0x4401c;
constexpr uint32_t kPmimr = 0x44024, kPmiir = 0x44028, kPmier = 0x4402c;
constexpr uint32_t kVlvIer = 0x1820a0, kVlvIir = 0x1820a4, kVlvImr = 0x1820a8;
constexpr uint32_t kRenderImr = 0x20a8, kVideoImr = 0x120a8, kBlitterImr = 0x220a8, kVeboxImr = 0x1a0a8;
constexpr uint32_t kRps = mem::kPmRpsEvents;   // 0x76

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// The register access of the handler over a model. Try accesses can be made to fail (the lock of the serialized BAR taken): the
// `fail_try`-th try (counting from 0) fails, or all of them with `fail_all`. A hook can run during a blocking access (an interrupt
// arriving while the thread half works).
class FakeIrqBar final : public IIntelGen7IrqBar {
 public:
  explicit FakeIrqBar(RegisterModel& m) : m_(m) {}
  bool try_read32(uint32_t offset, uint32_t* value) override {
    if (fail()) return false;
    *value = m_.read32(offset);
    return true;
  }
  bool try_write32(uint32_t offset, uint32_t value) override {
    if (fail()) return false;
    m_.write32(offset, value);
    return true;
  }
  uint32_t read32(uint32_t offset) override {
    ++blocking;
    run_hook();
    return m_.read32(offset);
  }
  void write32(uint32_t offset, uint32_t value) override {
    ++blocking;
    run_hook();
    m_.write32(offset, value);
  }
  int fail_try = -1;
  bool fail_all = false;
  std::atomic<uint32_t> tries{0}, blocking{0};
  std::function<void()> hook;   // runs once, at the next blocking access (single-threaded tests only)

 private:
  bool fail() {
    const uint32_t i = tries++;
    return fail_all || static_cast<int>(i) == fail_try;
  }
  void run_hook() {
    if (fail_try < 0 || !hook) return;   // (only the stop tests set a hook, and always with fail_try)
    auto h = std::move(hook);
    hook = nullptr;
    h();
  }
  RegisterModel& m_;
};

void define_irqs(RegisterModel& m) {
  for (uint32_t iir : {kDeiir, kSdeiir, kGtiir, kPmiir, kVlvIir}) m.define(iir).write_one_to_clear();
}

struct Rig {
  explicit Rig(uint16_t device, Gen7InterruptConfig config = {})
      : v(variant(device)), m("bar0", 0x200000), bar(m), mmio(m), irq(bar, mmio, v, config) {
    define_irqs(m);
  }
  Gen7Variant v;
  RegisterModel m;
  FakeIrqBar bar;
  IntelGen7RawMmio mmio;
  IntelGen7Interrupts irq;
};

Gen7InterruptConfig standalone(bool pch = false) {
  Gen7InterruptConfig c;
  c.own_tree = true;
  c.pch = pch;
  return c;
}

using W = RegisterModel::Write;

std::vector<W> set_reset(uint32_t imr, uint32_t iir, uint32_t ier) { return {{imr, kOnes}, {ier, 0}, {iir, kOnes}, {iir, kOnes}}; }
void append(std::vector<W>& to, const std::vector<W>& more) { to.insert(to.end(), more.begin(), more.end()); }

void test_values() {
  Rig ivb(0x0162), hsw3(0x0422), byt(0x0155);
  CHECK(ivb.irq.parity_bits() == 0x20 && hsw3.irq.parity_bits() == 0x820 && byt.irq.parity_bits() == 0);
  CHECK(ivb.irq.gt_enable_bits() == 0x00401021 && hsw3.irq.gt_enable_bits() == 0x00401821 && byt.irq.gt_enable_bits() == 0x00401001);
  CHECK(ivb.irq.ring_imr_value(Engine::Render, false) == 0xffffffdf && ivb.irq.ring_imr_value(Engine::Render, true) == 0xffffffde);
  CHECK(hsw3.irq.ring_imr_value(Engine::Render, false) == 0xfffff7df && byt.irq.ring_imr_value(Engine::Render, false) == kOnes);
  CHECK(ivb.irq.ring_imr_value(Engine::Video, true) == ~(1u << 12) && ivb.irq.ring_imr_value(Engine::Blitter, true) == ~(1u << 22));
  CHECK(hsw3.irq.ring_imr_value(Engine::VideoEnhance, true) == ~(1u << 10) && hsw3.irq.ring_imr_value(Engine::Video, false) == kOnes);
  CHECK(IntelGen7Interrupts::error_bit(Engine::Render) == 8 && IntelGen7Interrupts::error_bit(Engine::Video) == (1u << 15) &&
        IntelGen7Interrupts::error_bit(Engine::Blitter) == (1u << 25) && IntelGen7Interrupts::error_bit(Engine::VideoEnhance) == (1u << 12));
}

void test_reset() {
  // Ivy Bridge standalone with a PCH: master first, then DE, SDE, GT, PM, each IIR cleared twice with a read in between.
  {
    Rig r(0x0162, standalone(true));
    CHECK(r.irq.reset() == MemStatus::Ok);
    std::vector<W> want{{kDeier, 0}};
    append(want, set_reset(kDeimr, kDeiir, kDeier));
    append(want, set_reset(kSdeimr, kSdeiir, kSdeier));
    append(want, set_reset(kGtimr, kGtiir, kGtier));
    append(want, set_reset(kPmimr, kPmiir, kPmier));
    CHECK(r.m.wrote_exactly(want));
    for (uint32_t iir : {kDeiir, kSdeiir, kGtiir, kPmiir}) CHECK(r.m.read_count(iir) == 1);
    const auto acc = r.m.accesses();
    // The read of each IIR sits between its two clears.
    for (size_t i = 0; i + 2 < acc.size(); ++i) {
      if (!acc[i].write && acc[i].offset == kGtiir) CHECK(acc[i - 1].write && acc[i - 1].offset == kGtiir && acc[i + 1].offset == kGtiir);
    }
  }
  // Haswell standalone: no SDE handling (the PCH rule is Ivy Bridge's).
  {
    Rig r(0x0412, standalone(true));
    CHECK(r.irq.reset() == MemStatus::Ok);
    CHECK(r.m.writes_to(kSdeier).empty() && r.m.read_count(kSdeiir) == 0);
  }
  // Under DisplayLegacy: the GT and PM sets only.
  {
    Rig r(0x0412);
    CHECK(r.irq.reset() == MemStatus::Ok);
    std::vector<W> want = set_reset(kGtimr, kGtiir, kGtier);
    append(want, set_reset(kPmimr, kPmiir, kPmier));
    CHECK(r.m.wrote_exactly(want));
  }
  // Bay Trail standalone: VLV_MASTER_IER, then the VLV set.
  {
    Rig r(0x0155, standalone(true));
    CHECK(r.irq.reset() == MemStatus::Ok);
    std::vector<W> want{{kDeier, 0}};
    append(want, set_reset(kVlvImr, kVlvIir, kVlvIer));
    append(want, set_reset(kGtimr, kGtiir, kGtier));
    append(want, set_reset(kPmimr, kPmiir, kPmier));
    CHECK(r.m.wrote_exactly(want));
  }
  // Dead.
  {
    Rig r(0x0162);
    r.m.set_dead(true);
    CHECK(r.irq.reset() == MemStatus::Dead);
    CHECK(r.irq.take_events().dead);
  }
}

void test_enable() {
  // Ivy Bridge standalone.
  {
    Rig r(0x0162, standalone());
    CHECK(r.irq.reset() == MemStatus::Ok);
    r.m.clear_log();
    CHECK(r.irq.enable() == MemStatus::Ok);
    CHECK(r.m.wrote_exactly({{kGtimr, 0xffffffdf}, {kGtier, 0x00401021}, {kPmimr, kOnes}, {kPmier, 0},
                             {kRenderImr, 0xffffffdf}, {kVideoImr, kOnes}, {kBlitterImr, kOnes}, {kDeier, 0x80000000}}));
    CHECK(r.m.read_count(kRenderImr) == 1 && r.m.read_count(kVideoImr) == 1 && r.m.read_count(kBlitterImr) == 1);
    CHECK(r.irq.gtimr() == 0xffffffdf && r.irq.pmimr() == kOnes);
  }
  // Haswell GT3 under DisplayLegacy, with RPS events and a render waiter carried over a reset.
  {
    Rig r(0x0422);
    r.irq.set_rps_events(kRps);
    CHECK(r.irq.add_waiter(Engine::Render) == MemStatus::Ok);
    CHECK(r.irq.reset() == MemStatus::Ok);
    r.m.clear_log();
    CHECK(r.irq.enable() == MemStatus::Ok);
    CHECK(r.m.wrote_exactly({{kGtimr, 0xfffff7df}, {kGtier, 0x00401821}, {kPmimr, ~kRps}, {kPmier, 0x400 | kRps},
                             {kRenderImr, 0xfffff7de}, {kGtimr, 0xfffff7de}, {kVideoImr, kOnes}, {kBlitterImr, kOnes},
                             {kVeboxImr, kOnes}}));
    CHECK(r.m.writes_to(kDeier).empty());
  }
  // Bay Trail standalone.
  {
    Rig r(0x0155, standalone());
    CHECK(r.irq.enable() == MemStatus::Ok);
    CHECK(r.m.wrote_exactly({{kGtimr, kOnes}, {kGtier, 0x00401001}, {kPmimr, kOnes}, {kPmier, 0}, {kRenderImr, kOnes},
                             {kVideoImr, kOnes}, {kBlitterImr, kOnes}, {kDeier, 0x80000000}}));
  }
  // Dead, and an engine that cannot be reached.
  {
    Rig r(0x0162);
    r.m.set_dead(true);
    CHECK(r.irq.enable() == MemStatus::Dead && r.m.write_count() == 0);
  }
  {
    Rig r(0x0162);
    drivertest::FailingGen7Mmio failing(r.m, 0);
    IntelGen7Interrupts irq(r.bar, failing, r.v, {});
    CHECK(irq.enable() == MemStatus::NoWake);
  }
}

void test_waiters() {
  Rig r(0x0422);
  CHECK(r.irq.enable() == MemStatus::Ok);
  r.m.clear_log();
  CHECK(r.irq.add_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(r.m.wrote_exactly({{kRenderImr, 0xfffff7de}, {kGtimr, 0xfffff7de}}));
  // RING_IMR is read back between the two writes.
  {
    const auto acc = r.m.accesses();
    CHECK(acc.size() == 3 && acc[0].write && acc[0].offset == kRenderImr && !acc[1].write && acc[1].offset == kRenderImr &&
          acc[2].write && acc[2].offset == kGtimr);
  }
  r.m.clear_log();
  CHECK(r.irq.add_waiter(Engine::Render) == MemStatus::Ok && r.m.accesses().empty() && r.irq.waiters(Engine::Render) == 2);
  CHECK(r.irq.add_waiter(Engine::Blitter) == MemStatus::Ok);
  CHECK(r.m.wrote_exactly({{kBlitterImr, ~(1u << 22)}, {kGtimr, 0xfffff7de & ~(1u << 22)}}));
  r.m.clear_log();
  CHECK(r.irq.add_waiter(Engine::VideoEnhance) == MemStatus::Ok);
  CHECK(r.m.wrote_exactly({{kVeboxImr, ~(1u << 10)}, {kPmimr, ~(1u << 10)}}));
  CHECK(r.irq.pmimr() == ~(1u << 10));
  r.m.clear_log();
  CHECK(r.irq.remove_waiter(Engine::Render) == MemStatus::Ok && r.m.accesses().empty());
  CHECK(r.irq.remove_waiter(Engine::Render) == MemStatus::Ok);
  CHECK(r.m.wrote_exactly({{kRenderImr, 0xfffff7df}, {kGtimr, 0xfffff7df & ~(1u << 22)}}));
  r.m.clear_log();
  CHECK(r.irq.remove_waiter(Engine::VideoEnhance) == MemStatus::Ok && r.irq.remove_waiter(Engine::Blitter) == MemStatus::Ok);
  CHECK(r.m.wrote_exactly({{kVeboxImr, kOnes}, {kPmimr, kOnes}, {kBlitterImr, kOnes}, {kGtimr, 0xfffff7df}}));
  CHECK(r.irq.remove_waiter(Engine::Video) == MemStatus::BadArgument);

  // The VEBOX is Haswell's.
  Rig ivb(0x0162);
  CHECK(ivb.irq.add_waiter(Engine::VideoEnhance) == MemStatus::BadArgument && ivb.m.accesses().empty());
  CHECK(ivb.irq.add_waiter(static_cast<Engine>(7)) == MemStatus::BadArgument);
  // RING_IMR unreachable: nothing changes.
  {
    drivertest::FailingGen7Mmio failing(ivb.m, 1);   // the write goes, the read back fails
    IntelGen7Interrupts irq(ivb.bar, failing, ivb.v, {});
    CHECK(irq.add_waiter(Engine::Video) == MemStatus::NoWake && irq.waiters(Engine::Video) == 0);
    CHECK(ivb.m.writes_to(kGtimr).empty());
  }
  // Read back all-ones: dead.
  {
    Rig d(0x0162);
    d.m.define(kVideoImr).script({kOnes});
    CHECK(d.irq.add_waiter(Engine::Video) == MemStatus::Dead && d.irq.waiters(Engine::Video) == 0 && d.m.writes_to(kGtimr).empty());
  }
}

// The handler of Ivy Bridge (with a PCH) as an exact list.
struct IvbPending {
  uint32_t gt = 0x21, de = 0x1, pm = 0x24 | 0x400;
};
void pend_ivb(Rig& r, const IvbPending& p) {
  r.m.poke(kDeier, 0x80000000u | 0x10);
  r.m.poke(kSdeier, 0x5);
  r.m.poke(kGtiir, p.gt);
  r.m.poke(kDeiir, p.de);
  r.m.poke(kPmiir, p.pm);
}
const std::vector<RegisterModel::Access> ivb_handler_accesses() {
  return {{kDeier, 0x80000010, 4, false}, {kDeier, 0x10, 4, true},  {kSdeier, 5, 4, false},    {kSdeier, 0, 4, true},
          {kGtiir, 0x21, 4, false},       {kGtiir, 0x21, 4, true},  {kDeiir, 1, 4, false},     {kDeiir, 1, 4, true},
          {kPmiir, 0x424, 4, false},      {kPmiir, 0x424, 4, true}, {kPmimr, ~(kRps & ~0x24u), 4, true}, {kSdeier, 5, 4, true},
          {kDeier, 0x80000010, 4, true}};
}
bool same_accesses(const std::vector<RegisterModel::Access>& got, const std::vector<RegisterModel::Access>& want) {
  if (got.size() != want.size()) return false;
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].write != want[i].write || static_cast<uint32_t>(got[i].value) != static_cast<uint32_t>(want[i].value)) {
      printf("  access %zu: %llx %llx %d\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value, got[i].write);
      return false;
    }
  }
  return true;
}

void check_ivb_events(const Gen7InterruptEvents& ev) {
  CHECK(ev.engine[0] == mem::kEventUser && ev.engine[1] == 0 && ev.engine[2] == 0 && ev.engine[3] == 0);   // (PM bit 10: Ivy Bridge has no VEBOX)
  CHECK(ev.parity == 0x20 && ev.rps == 0x24 && ev.display == 1 && !ev.dead);
}

void test_handler_ivb() {
  {
    Rig r(0x0162, standalone(true));
    r.irq.set_rps_events(kRps);
    pend_ivb(r, {});
    r.m.clear_log();
    CHECK(r.irq.handle());
    CHECK(same_accesses(r.m.accesses(), ivb_handler_accesses()));
    CHECK(r.m.peek(kGtiir) == 0 && r.m.peek(kDeiir) == 0 && r.m.peek(kPmiir) == 0);
    const Gen7InterruptEvents ev = r.irq.take_events();
    check_ivb_events(ev);
    CHECK(ev.deferred == 0);
    CHECK(r.irq.pmimr() == ~(kRps & ~0x24u));
    // Again: nothing is pending now.
    CHECK(!r.irq.take_events().any());
    r.m.clear_log();
    r.irq.rps_work_done();
    CHECK(r.m.wrote_exactly({{kPmimr, ~kRps}}));
    // Nothing pending: still the master toggle of steps 1 and 5, not ours.
    r.m.clear_log();
    CHECK(!r.irq.handle());
    CHECK(r.m.wrote_exactly({{kDeier, 0x10}, {kSdeier, 0}, {kSdeier, 5}, {kDeier, 0x80000010}}));
    CHECK(!r.irq.gt_interrupt(0));   // (the standalone object is not DisplayLegacy's GT hook)
  }
  // Haswell GT3: VEBOX user interrupt in PM bit 10, both parity slices.
  {
    Rig r(0x0422, standalone());
    r.m.poke(kDeier, 0x80000000u);
    r.m.poke(kGtiir, 0x820 | (1u << 12) | (1u << 25));
    r.m.poke(kPmiir, 0x400 | 0x1000);
    CHECK(r.irq.handle());
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[1] == mem::kEventUser && ev.engine[2] == mem::kEventError && ev.engine[3] == (mem::kEventUser | mem::kEventError));
    CHECK(ev.parity == 0x820 && ev.rps == 0);
    CHECK(r.m.writes_to(kPmimr).empty());   // (no RPS event: PMIMR untouched)
  }
  // Dead device: no write at all.
  {
    Rig r(0x0162, standalone(true));
    r.m.set_dead(true);
    CHECK(!r.irq.handle());
    CHECK(r.m.write_count() == 0 && r.irq.take_events().dead);
  }
}

void test_handler_byt() {
  {
    Rig r(0x0155, standalone());
    r.m.clear_log();
    CHECK(!r.irq.handle());   // nothing pending: not this device's, and only the three reads
    CHECK(r.m.write_count() == 0 && r.m.read_count(kGtiir) == 1 && r.m.read_count(kPmiir) == 1 && r.m.read_count(kVlvIir) == 1);
  }
  {
    Rig r(0x0155, standalone());
    r.irq.set_rps_events(kRps);
    r.m.poke(kVlvIer, 0x3);
    r.m.poke(kGtiir, 1u << 22);
    r.m.poke(kPmiir, 0x2);
    r.m.poke(kVlvIir, 0x40);
    r.m.clear_log();
    CHECK(r.irq.handle());
    const std::vector<RegisterModel::Access> want{
        {kGtiir, 1u << 22, 4, false}, {kPmiir, 2, 4, false},     {kVlvIir, 0x40, 4, false}, {kDeier, 0, 4, true},
        {kVlvIer, 3, 4, false},       {kVlvIer, 0, 4, true},     {kGtiir, 1u << 22, 4, true}, {kPmiir, 2, 4, true},
        {kPmimr, ~(kRps & ~2u), 4, true}, {kVlvIir, 0x40, 4, true}, {kVlvIer, 3, 4, true},  {kDeier, 0x80000000, 4, true}};
    CHECK(same_accesses(r.m.accesses(), want));
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[2] == mem::kEventUser && ev.rps == 2 && ev.display == 0x40 && ev.parity == 0);
  }
  {
    Rig r(0x0155, standalone());
    r.m.set_dead(true);
    CHECK(!r.irq.handle() && r.m.write_count() == 0 && r.irq.take_events().dead);
  }
}

void test_gt_hook() {
  Rig r(0x0412);
  r.m.poke(kGtiir, 1u);
  r.m.poke(kPmiir, 0x400);
  CHECK(r.irq.gt_interrupt(0));
  CHECK(r.m.wrote_exactly({{kGtiir, 1}, {kPmiir, 0x400}}));
  CHECK(!r.irq.handle());   // (not standalone)
  Gen7InterruptEvents ev = r.irq.take_events();
  CHECK(ev.engine[0] == mem::kEventUser && ev.engine[3] == mem::kEventUser);
  r.m.clear_log();
  CHECK(!r.irq.gt_interrupt(0));   // nothing pending
  CHECK(r.m.write_count() == 0);
  r.m.set_dead(true);
  CHECK(!r.irq.gt_interrupt(0) && r.irq.take_events().dead);
}

// Status file H1: the tree handed to DisplayLegacy and back. Handed over, handle() is not the handler and reset()/enable() leave the
// master and the display sets alone; taken back, the display sets are cleared (step 1) and the master set (step 5), exactly.
void test_tree_hand_over() {
  for (const uint16_t device : {uint16_t{0x0162}, uint16_t{0x0155}}) {
    Rig r(device, standalone(device == 0x0162));
    const bool byt = r.v.byt();
    CHECK(r.irq.own_tree());
    CHECK(r.irq.give_tree_to_display() == MemStatus::Ok);
    CHECK(!r.irq.own_tree());
    r.m.poke(kGtiir, 1u << 22);
    CHECK(!r.irq.handle());
    CHECK((r.m.peek(kGtiir) & (1u << 22)) != 0);
    CHECK(r.irq.gt_interrupt(0));   // DisplayLegacy's GT step
    CHECK(r.m.peek(kGtiir) == 0);
    // reset() and enable() with the display owning the tree: the GT and PM sets only.
    r.m.poke(kDeier, 0x80000041u);
    r.m.clear_log();
    CHECK(r.irq.reset() == MemStatus::Ok);
    CHECK(r.irq.enable() == MemStatus::Ok);
    CHECK(r.m.writes_to(kDeier).empty() && r.m.writes_to(kDeimr).empty() && r.m.writes_to(kSdeier).empty());
    CHECK(r.m.writes_to(kVlvIer).empty() && r.m.writes_to(kVlvImr).empty());
    CHECK(r.m.peek(kDeier) == 0x80000041u);
    // Back: the master off, the display sets reset, the master on.
    r.m.clear_log();
    CHECK(r.irq.take_tree_back() == MemStatus::Ok);
    CHECK(r.irq.own_tree());
    std::vector<W> want{{kDeier, 0}};
    if (byt) {
      append(want, set_reset(kVlvImr, kVlvIir, kVlvIer));
    } else {
      append(want, set_reset(kDeimr, kDeiir, kDeier));
      append(want, set_reset(kSdeimr, kSdeiir, kSdeier));
    }
    want.push_back({kDeier, 0x80000000u});
    CHECK(r.m.wrote_exactly(want));
    r.m.poke(kGtiir, 1u << 22);
    CHECK(r.irq.handle());   // the GT's own handler again
    CHECK(r.m.peek(kGtiir) == 0);
    (void)r.irq.take_events();
  }
  {  // A pass the routine left unfinished is finished before the hand-over: the master switched off at step 1 is switched on again.
    Rig r(0x0162, standalone(true));
    r.m.poke(kDeier, 0x80000000u);
    r.m.poke(kGtiir, 1u);
    r.bar.fail_try = 3;   // the routine stops at its fourth access (after DEIER was written without the master)
    CHECK(r.irq.handle());
    r.bar.fail_try = -1;
    CHECK((r.m.peek(kDeier) & 0x80000000u) == 0);
    CHECK(r.irq.give_tree_to_display() == MemStatus::Ok);
    CHECK(r.m.peek(kDeier) == 0x80000000u && r.m.peek(kGtiir) == 0);
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[0] == mem::kEventUser && ev.deferred >= 1);
  }
  {  // A dead device: the tree changes hands, but Dead is reported.
    Rig r(0x0412, standalone());
    r.m.set_dead(true);
    CHECK(r.irq.take_tree_back() == MemStatus::Dead);
  }
}

// The routine stopped at each of its accesses: the thread half finishes the pass, and the device sees the same accesses in the same
// order as an undisturbed pass (each access exactly once), with the same events.
void test_stops() {
  const auto all = ivb_handler_accesses();
  // The routine's own accesses (the PMIMR write is outside the numbered pass: tested separately below).
  // Try 10 is the PMIMR write: the pass goes on without it and the thread half writes PMIMR afterwards.
  for (int k = 0; k < 13; ++k) {
    Rig r(0x0162, standalone(true));
    r.irq.set_rps_events(kRps);
    pend_ivb(r, {});
    r.m.clear_log();
    r.bar.fail_try = k;
    CHECK(r.irq.handle());
    const Gen7InterruptEvents ev = r.irq.take_events();
    std::vector<RegisterModel::Access> want = all;
    if (k == 10) {
      const RegisterModel::Access pmimr = want[10];
      want.erase(want.begin() + 10);
      want.push_back(pmimr);
    }
    if (!same_accesses(r.m.accesses(), want)) printf("  (stop at %d)\n", k), ++g_failed;
    check_ivb_events(ev);
    CHECK(ev.deferred == (k == 10 ? 0u : 1u));
  }
  // Every try fails: the whole pass is the thread half's.
  {
    Rig r(0x0162, standalone(true));
    r.irq.set_rps_events(kRps);
    pend_ivb(r, {});
    r.m.clear_log();
    r.bar.fail_all = true;
    CHECK(r.irq.handle() && r.m.accesses().empty());
    check_ivb_events(r.irq.take_events());
    CHECK(same_accesses(r.m.accesses(), all));
  }
  // Bay Trail: every stop point.
  for (int k = 0; k < 10; ++k) {
    Rig r(0x0155, standalone());
    r.m.poke(kVlvIer, 0x3);
    r.m.poke(kGtiir, 1u);
    r.m.poke(kVlvIir, 0x40);
    r.m.clear_log();
    r.bar.fail_try = k;
    CHECK(r.irq.handle());
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[0] == mem::kEventUser && ev.display == 0x40 && ev.deferred == 1);
    CHECK(r.m.wrote_exactly({{kDeier, 0}, {kVlvIer, 0}, {kGtiir, 1}, {kVlvIir, 0x40}, {kVlvIer, 3}, {kDeier, 0x80000000}}));
    CHECK(r.m.peek(kDeier) == 0x80000000 && r.m.peek(kVlvIer) == 3);
  }
  // The GT hook.
  for (int k = 0; k < 4; ++k) {
    Rig r(0x0412);
    r.m.poke(kGtiir, 1u << 12);
    r.m.poke(kPmiir, 0x400);
    r.bar.fail_try = k;
    CHECK(r.irq.gt_interrupt(0));
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[1] == mem::kEventUser && ev.engine[3] == mem::kEventUser && ev.deferred == 1);
    CHECK(r.m.wrote_exactly({{kGtiir, 1u << 12}, {kPmiir, 0x400}}));
  }
  // The PMIMR write of the routine could not be made: the thread half writes it.
  {
    Rig r(0x0412);
    r.irq.set_rps_events(kRps);
    r.m.poke(kPmiir, 0x20);
    r.m.clear_log();
    r.bar.fail_try = 3;   // GTIIR read (0), PMIIR read, PMIIR ack, then the PMIMR write
    CHECK(r.irq.gt_interrupt(0));
    CHECK(r.m.wrote_exactly({{kPmiir, 0x20}}));
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.rps == 0x20 && ev.deferred == 0);
    CHECK(r.m.wrote_exactly({{kPmiir, 0x20}, {kPmimr, ~(kRps & ~0x20u)}}));
  }
  // An interrupt arriving while the thread half finishes a pass: claimed, and the thread half runs one more pass for it.
  {
    Rig r(0x0412);
    r.m.poke(kGtiir, 1u);
    r.bar.fail_try = 0;
    CHECK(r.irq.gt_interrupt(0));
    bool claimed = false;
    r.bar.hook = [&] {
      r.m.poke_bits(kGtiir, 1u << 22);
      claimed = r.irq.gt_interrupt(0);
    };
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(claimed && ev.deferred == 2);
    CHECK(ev.engine[0] == mem::kEventUser && ev.engine[2] == mem::kEventUser);
    CHECK(r.m.peek(kGtiir) == 0);
  }
  // An interrupt while a stopped pass waits for the thread half joins it.
  {
    Rig r(0x0412);
    r.m.poke(kGtiir, 1u);
    r.bar.fail_try = 1;
    CHECK(r.irq.gt_interrupt(0));
    const uint32_t tries = r.bar.tries;
    CHECK(r.irq.gt_interrupt(0) && r.bar.tries == tries);
    const Gen7InterruptEvents ev = r.irq.take_events();
    CHECK(ev.engine[0] == mem::kEventUser && ev.deferred == 2);
  }
}

void test_rps() {
  Rig r(0x0162);
  r.m.clear_log();
  r.irq.set_rps_events(mem::kPmUpThreshold);
  CHECK(r.m.wrote_exactly({{kPmier, 0x20}, {kPmimr, ~0x20u}}));
  r.m.poke(kPmiir, 0x20);
  CHECK(r.irq.gt_interrupt(0) && r.irq.pmimr() == kOnes);
  // Disabled while the work is due: stays masked after the work.
  r.irq.set_rps_events(0);
  CHECK(r.irq.take_events().rps == 0x20);
  r.irq.rps_work_done();
  CHECK(r.irq.pmimr() == kOnes && r.m.peek(kPmier) == 0);
  // Enabled again while nothing is due.
  r.irq.set_rps_events(kRps);
  CHECK(r.irq.pmimr() == ~kRps && r.m.peek(kPmimr) == ~kRps && r.m.peek(kPmier) == kRps);
}

void test_parity() {
  Rig r(0x0412);
  CHECK(r.irq.enable() == MemStatus::Ok);
  CHECK(r.irq.add_waiter(Engine::Render) == MemStatus::Ok);
  r.m.define(0xb008).reset_value(0x00193580).write_one_to_clear(1u << 13);
  r.m.define(0x9424).reset_value(0x5);
  r.m.clear_log();
  L3ParityReport report;
  CHECK(r.irq.run_parity(r.m, 0x20, &report) == MemStatus::Ok && report.count == 1 && report.errors[0].row == 100);
  CHECK(r.m.peek(kGtimr) == r.irq.gtimr() && r.irq.gtimr() == 0xffffffde);
  CHECK(r.m.writes_to(kGtimr).size() == 2);
}

// Waiters, the routine and the thread half at once (the model serializes each access; the routine runs on its own thread with try
// accesses failing now and then, as when the serialized BAR's lock is taken).
void test_threads() {
  Rig r(0x0422);
  CHECK(r.irq.enable() == MemStatus::Ok);
  r.irq.set_rps_events(kRps);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> raised{0};
  std::thread routine([&] {
    uint32_t n = 0;
    while (!stop.load()) {
      if ((n++ & 3) == 0) {
        r.m.poke_bits(kGtiir, 1u << 22);
        r.m.poke_bits(kPmiir, 0x20);
        raised.fetch_add(1);
      }
      (void)r.irq.gt_interrupt(0);
    }
  });
  std::atomic<uint32_t> rps_seen{0};
  std::thread half([&] {
    while (!stop.load()) {
      const Gen7InterruptEvents ev = r.irq.take_events();
      if (ev.rps != 0) {
        rps_seen.fetch_add(1);
        r.irq.rps_work_done();
      }
    }
  });
  std::atomic<int> failures{0};
  std::vector<std::thread> waiters;
  constexpr Engine kE[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};
  for (int t = 0; t < 4; ++t) {
    waiters.emplace_back([&, t] {
      for (int i = 0; i < 400; ++i) {
        const Engine e = kE[(t + i) & 3];
        if (r.irq.add_waiter(e) != MemStatus::Ok) failures.fetch_add(1);
        if (r.irq.remove_waiter(e) != MemStatus::Ok) failures.fetch_add(1);
      }
    });
  }
  for (auto& w : waiters) w.join();
  stop.store(true);
  routine.join();
  half.join();
  (void)r.irq.take_events();
  r.irq.rps_work_done();
  for (Engine e : kE) CHECK(r.irq.waiters(e) == 0);
  CHECK(r.m.peek(kGtimr) == 0xfffff7df && r.irq.gtimr() == 0xfffff7df);
  CHECK(r.m.peek(kRenderImr) == 0xfffff7df && r.m.peek(kVideoImr) == kOnes && r.m.peek(kBlitterImr) == kOnes && r.m.peek(kVeboxImr) == kOnes);
  CHECK(r.irq.pmimr() == ~kRps && r.m.peek(kPmimr) == ~kRps);
  CHECK(raised.load() > 0 && failures.load() == 0);
}

}  // namespace

int main() {
  test_values();
  test_reset();
  test_enable();
  test_waiters();
  test_handler_ivb();
  test_handler_byt();
  test_gt_hook();
  test_tree_hand_over();
  test_stops();
  test_rps();
  test_parity();
  test_threads();
  if (g_failed != 0) {
    printf("IntelGen7InterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7InterruptsTest: all passed\n");
  return 0;
}
