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

// Section 7 (steps 6 to 11) and section 10 "Ring bring-up" of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md through the unit's
// MemoryAndSubmission GT hooks, on a register model of the ring registers:
//
//  - the eleven bring-up steps in order on each engine of each chip, with the values the document gives;
//  - the TLB flush only on an idle ring, HEAD written again until it reads back (Haswell's dropped first write), RING_CTL valid;
//  - the hook order: clock gating, GT setup, PPGTT enable, the PPGTT, the rings; engine workarounds; interrupts, default context;
//  - every failure (an access failing at each point, a status page that does not read back, RING_CTL never valid, the PPGTT or the
//    stages failing) leaves no ring running, the interrupts off and the PPGTT as it was before the call;
//  - suspend and resume (the PPGTT kept, the interrupts re-enabled by apply_workarounds), and an engine restart after a reset.
#include <stdio.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Gt.hpp"

using namespace hardware::intel_gen7;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

constexpr Engine kAll[] = {Engine::Render, Engine::Video, Engine::Blitter, Engine::VideoEnhance};

struct Slots final : IIntelGen7DirectorySlots {
  bool full = false;
  uint32_t allocated = 0, released = 0;
  MemStatus allocate_directory(uint64_t* first) override {
    if (full) return MemStatus::NoSpace;
    ++allocated;
    *first = 0x10000;
    return MemStatus::Ok;
  }
  MemStatus write_directory(uint64_t, ArrayView<const uint32_t>) override { return MemStatus::Ok; }
  void release_directory(uint64_t) override { ++released; }
};

struct Stages final : IIntelGen7GtStages {
  std::vector<const char*>* log = nullptr;
  MemStatus irq = MemStatus::Ok, context = MemStatus::Ok;
  bool enabled = false;
  uint32_t contexts = 0;
  MemStatus enable_interrupts() override {
    log->push_back("irq on");
    enabled = irq == MemStatus::Ok;
    return irq;
  }
  void disable_interrupts() override {
    log->push_back("irq off");
    enabled = false;
  }
  MemStatus create_default_context() override {
    log->push_back("context");
    contexts += context == MemStatus::Ok;
    return context;
  }
};

// An IIntelGen7Mmio over the model that fails every access from the `budget`-th one on.
struct Mmio final : IIntelGen7Mmio {
  explicit Mmio(RegisterModel& m) : raw(m) {}
  bool read32(uint32_t offset, uint32_t* value) override { return take() && raw.read32(offset, value); }
  bool write32(uint32_t offset, uint32_t value) override { return take() && raw.write32(offset, value); }
  bool take() {
    if (budget == 0) return false;
    if (budget > 0) --budget;
    return true;
  }
  IntelGen7RawMmio raw;
  int64_t budget = -1;   // -1: no limit
};

struct Rig {
  explicit Rig(uint16_t device)
      : v(variant(device)), m("bar0", 0x200000), mmio(m), reset(mmio, time, v), rings(mmio, time, reset, v),
        ppgtt(v, arena, slots, scratch), hooks(mmio, rings, ppgtt, stages, v, memory(), GtSetupOptions{}) {
    stages.log = &log;
    if (scratch.initialize(v, arena) != MemStatus::Ok) printf("scratch failed\n");
    for (Engine e : kAll) {
      const uint32_t base = engine_base(e);
      m.define(base + 0x9c).on_write([this, base](uint64_t value) {   // RING_MI_MODE: masked; idle while stopped
        uint32_t& mode = mi_mode[base];
        const uint32_t mask = static_cast<uint32_t>(value >> 16);
        mode = (mode & ~mask) | (static_cast<uint32_t>(value) & mask);
        uint32_t shown = mode & 0xffffu;
        if (mode & kMiModeStopRing) shown |= kMiModeIdle;
        m.poke(base + 0x9c, shown);
      });
      m.define(base + 0xc0).self_clearing(kInstpmSyncFlush, 1);   // RING_INSTPM: the sync flush clears after a read
      m.define(base + 0x34).on_write([this, base](uint64_t value) {   // RING_HEAD: Haswell may drop the first write
        if (drop_head_writes > 0 && value != 0) {
          --drop_head_writes;
          m.poke(base + 0x34, 0);
        }
      });
      m.define(base + 0x3c).on_write([this, base](uint64_t value) {   // RING_CTL: valid never shows when `ctl_stuck`
        if (ctl_stuck) m.poke(base + 0x3c, value & ~1ull);
      });
      m.define(status_page_register(e)).on_write([this, e](uint64_t value) {
        if (hws_wrong) m.poke(status_page_register(e), value ^ 0x1000);
      });
    }
  }
  static Gen7EngineMemory memory() {
    Gen7EngineMemory g;
    for (uint32_t i = 0; i < kEngineCount; ++i) {
      g.status_page[i] = 0x00100000u + 0x1000u * i;
      g.ring[i] = 0x00200000u + 0x10000u * i;
    }
    return g;
  }
  bool rings_off() {
    for (Engine e : kAll) {
      if (has_engine(v, e) && (m.peek(engine_base(e) + 0x3c) & 1u) != 0 && (mi_mode[engine_base(e)] & kMiModeStopRing) == 0) return false;
    }
    return true;
  }

  Gen7Variant v;
  RegisterModel m;
  drivertest::FakeDriverTime time;
  Mmio mmio;
  IntelGen7Reset reset;
  IntelGen7Rings rings;
  drivertest::DmaArena arena{8u << 20};
  IntelGen7PpgttScratch scratch;
  Slots slots;
  IntelGen7Ppgtt ppgtt;
  std::vector<const char*> log;
  Stages stages;
  IntelGen7GtHooks hooks;
  std::map<uint32_t, uint32_t> mi_mode;
  uint32_t drop_head_writes = 0;
  bool ctl_stuck = false, hws_wrong = false;
};

// The bring-up writes of one engine in the document's order.
void test_bring_up(uint16_t device) {
  Rig r(device);
  CHECK(r.ppgtt.initialize() == MemStatus::Ok);
  for (Engine e : kAll) {
    const uint32_t base = engine_base(e);
    Gen7RingSetup s;
    s.status_page = 0x00345000;
    s.ring = 0x00800000;
    s.ring_size = 16 * 1024;
    s.pp_dir = r.ppgtt.pp_dir();
    if (!has_engine(r.v, e)) {
      CHECK(r.rings.bring_up(e, s) == MemStatus::BadArgument);
      continue;
    }
    CHECK(r.rings.bring_up(e, s) == MemStatus::Ok);
    CHECK(r.m.wrote_in_order({{base + 0x9c, 0x01000100},           // stop
                              {status_page_register(e), 0x00345000},
                              {base + 0x98, 0xffffffff},           // HWSTAM
                              {base + 0xc0, 0x02200220},           // TLB invalidate + sync flush (the stopped ring is idle)
                              {base + 0x38, 0x00800000},           // RING_START
                              {base + 0x220, 0xffffffff},
                              {base + 0x228, r.ppgtt.pp_dir()},
                              {base + 0x29c, 0x02000200},
                              {base + 0x34, 0},
                              {base + 0x30, 0},
                              {base + 0x3c, (16 * 1024 - 4096) | 1},
                              {base + 0x9c, 0x01000000}}));        // STOP_RING cleared
    CHECK((r.m.peek(base + 0x3c) & 1u) != 0);
  }
  // A resumed ring: HEAD at the given offset, TAIL first equal, then the real tail.
  Gen7RingSetup s;
  s.status_page = 0x1000;
  s.ring = 0x2000;
  s.head = 0x100;
  s.tail = 0x180;
  s.pp_dir = r.ppgtt.pp_dir();
  r.drop_head_writes = 1;   // Haswell's dropped first write: written again until it reads back
  CHECK(r.rings.bring_up(Engine::Blitter, s) == MemStatus::Ok);
  const auto heads = r.m.writes_to(0x22034);
  CHECK(heads.size() >= 3 && heads[heads.size() - 1] == 0x100 && heads[heads.size() - 2] == 0x100);
  const auto tails = r.m.writes_to(0x22030);
  CHECK(tails.size() >= 2 && tails[tails.size() - 2] == 0x100 && tails.back() == 0x180);
  // Arguments against section 10.
  Gen7RingSetup bad = s;
  bad.ring_size = 6000;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  bad = s, bad.ring_size = 4u << 20;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  bad = s, bad.ring = 0x2010;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  bad = s, bad.head = 0x104;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  bad = s, bad.tail = 16 * 1024;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  bad = s, bad.pp_dir = 0x1234;
  CHECK(r.rings.bring_up(Engine::Render, bad) == MemStatus::BadArgument);
  // The status page that does not read back, RING_CTL that never shows valid: Timeout, the ring left off.
  r.hws_wrong = true;
  CHECK(r.rings.bring_up(Engine::Render, s) == MemStatus::Timeout && r.m.peek(0x203c) == 0);
  r.hws_wrong = false;
  r.ctl_stuck = true;
  CHECK(r.rings.bring_up(Engine::Render, s) == MemStatus::Timeout && r.m.writes_to(0x203c).back() == 0);
  r.ctl_stuck = false;
  // HEAD that never reads back.
  r.drop_head_writes = 1u << 30;
  CHECK(r.rings.bring_up(Engine::Render, s) == MemStatus::Timeout);
  r.drop_head_writes = 0;
  // A device that answers all-ones.
  r.m.set_dead(true);
  CHECK(r.rings.bring_up(Engine::Render, s) == MemStatus::Dead);
  r.m.set_dead(false);
}

void test_hooks(uint16_t device) {
  Rig r(device);
  CHECK(r.hooks.load_firmware(false) == MemStatus::Ok);
  CHECK(r.hooks.start_engines(false) == MemStatus::Ok);
  uint32_t expected = 0;
  for (Engine e : kAll) expected |= has_engine(r.v, e) ? engine_bit(e) : 0u;
  CHECK(r.hooks.started() == expected && r.ppgtt.ready());
  // Step 8's register values before the first ring.
  const auto writes = r.m.writes();
  size_t gac = 0, first_ring = 0;
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x14090 && gac == 0) gac = i + 1;
    if (writes[i].offset == 0x4080 && first_ring == 0) first_ring = i + 1;
  }
  CHECK(gac != 0 && first_ring != 0 && gac < first_ring);
  CHECK((r.m.peek(0x14090) & 0x300u) == 0x300u);
  CHECK(r.m.peek(0x2228) == r.ppgtt.pp_dir() && r.m.peek(0x22228) == r.ppgtt.pp_dir());
  CHECK(r.hooks.apply_workarounds(false) == MemStatus::Ok);
  CHECK(r.hooks.create_golden_contexts() == MemStatus::Ok);
  CHECK(r.log.size() == 2 && r.log[0] == std::string("irq on") && r.log[1] == std::string("context"));
  CHECK(r.hooks.interrupts_enabled() && r.stages.contexts == 1);
  // Suspend: interrupts off, rings stopped. Resume: the PPGTT kept, the rings back, interrupts again from apply_workarounds.
  r.hooks.stop_engines();
  CHECK(r.hooks.started() == 0 && !r.stages.enabled && r.rings_off());
  const uint32_t pp_dir = r.ppgtt.pp_dir();
  CHECK(r.hooks.start_engines(true) == MemStatus::Ok && r.ppgtt.pp_dir() == pp_dir && r.slots.allocated == 1);
  CHECK(r.hooks.apply_workarounds(true) == MemStatus::Ok && r.stages.enabled && r.stages.contexts == 1);
  // An engine restart after a reset resumes at the given head.
  CHECK(r.hooks.restart_engine(Engine::Video, 0x40) == MemStatus::Ok && r.m.writes_to(0x12034).back() == 0x40);
  CHECK(r.hooks.restart_engine(r.v.hsw() ? static_cast<Engine>(7) : Engine::VideoEnhance, 0) == MemStatus::BadArgument);
  r.hooks.stop_engines();
  CHECK(r.rings_off());
}

void test_failures(uint16_t device) {
  // An access failing at every point of start_engines(): no ring left running, the PPGTT not kept.
  uint32_t total = 0;
  {
    Rig r(device);
    CHECK(r.hooks.start_engines(false) == MemStatus::Ok);
    total = static_cast<uint32_t>(r.m.accesses().size());
  }
  for (uint32_t n = 0; n < total; n += 3) {
    Rig r(device);
    r.mmio.budget = n;
    const MemStatus st = r.hooks.start_engines(false);
    if (st == MemStatus::Ok) continue;
    CHECK(st == MemStatus::NoWake);
    CHECK(r.hooks.started() == 0 && !r.ppgtt.ready() && r.slots.allocated == r.slots.released);
  }
  // No directory slots.
  {
    Rig r(device);
    r.slots.full = true;
    CHECK(r.hooks.start_engines(false) == MemStatus::NoSpace && r.hooks.started() == 0);
  }
  // The last engine failing: the earlier ones stopped again.
  {
    Rig r(device);
    r.ctl_stuck = true;
    CHECK(r.hooks.start_engines(false) == MemStatus::Timeout && r.hooks.started() == 0 && !r.ppgtt.ready());
  }
  // A failing resume keeps the PPGTT (made on the first start).
  {
    Rig r(device);
    CHECK(r.hooks.start_engines(false) == MemStatus::Ok);
    r.hooks.stop_engines();
    r.ctl_stuck = true;
    CHECK(r.hooks.start_engines(true) == MemStatus::Timeout && r.ppgtt.ready() && r.hooks.started() == 0);
  }
  // The stages: interrupts refused, the default context refused (interrupts disabled again).
  {
    Rig r(device);
    CHECK(r.hooks.start_engines(false) == MemStatus::Ok);
    r.stages.irq = MemStatus::NoWake;
    CHECK(r.hooks.create_golden_contexts() == MemStatus::NoWake && !r.hooks.interrupts_enabled() && r.stages.contexts == 0);
    r.stages.irq = MemStatus::Ok;
    r.stages.context = MemStatus::Timeout;
    CHECK(r.hooks.create_golden_contexts() == MemStatus::Timeout && !r.hooks.interrupts_enabled() && !r.stages.enabled);
    r.hooks.stop_engines();
    CHECK(r.rings_off());
  }
}

}  // namespace

int main() {
  for (uint16_t device : {uint16_t{0x0162}, uint16_t{0x0f31}, uint16_t{0x0416}}) {
    test_bring_up(device);
    test_hooks(device);
    test_failures(device);
  }
  if (g_failed) {
    printf("IntelGen7GtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7GtTest: all passed\n");
  return 0;
}
