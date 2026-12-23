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

// Engine interrupts of the Intel memory-and-submission unit (MemoryAndSubmission.md section 14) against the GT register model: the
// registers and bits of every generation, the gen 11 enable/mask programming and the selector/identity handshake (with an identity that
// never becomes valid), class 4 sources, RING_IMR policy with waiters (also from several threads), and a device that reads all-ones.
//
// Model assumptions (readings of the document): IIR, GTIIR, PMIIR, the gen 8 IIRs, the gen 11 DW and identity registers are
// write-one-to-clear; a gen 11 selector write makes the identity of that bit valid at once (or never, for a bit the test marks lost).
#include <stdio.h>
#include <map>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;
using W = drivertest::RegisterModel::Write;
using I = IntelMemInterrupts;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// The gen 11 identity model: a selector write makes the identity of (bank, bit) valid.
struct Gen11Identities {
  std::map<uint32_t, uint32_t> values;   // key bank * 32 + bit -> identity (without bit 31)
  std::map<uint32_t, bool> lost;
  void attach(IntelMemRig& rig) {
    for (uint32_t bank = 0; bank < 2; ++bank) {
      rig.gt.regs.define(I::gen11_dw(bank)).write_one_to_clear();
      rig.gt.regs.define(I::gen11_identity(bank)).write_one_to_clear();
      rig.gt.regs.define(I::gen11_selector(bank)).on_write([this, &rig, bank](uint64_t v) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(v));
        const uint32_t key = bank * 32 + bit;
        if (lost.count(key)) return;
        rig.gt.regs.poke(I::gen11_identity(bank), (1u << 31) | values[key]);
      });
    }
  }
};

void test_gen2_and_g4x() {
  // i830: the registers are 16 bits wide; only the render user interrupt (bit 1) is this unit's.
  {
    IntelMemRig rig(Platform::I830);
    for (uint32_t r : {I::kIer, I::kIir, I::kImr}) rig.gt.regs.define(r).width(2);
    rig.gt.regs.define(I::kIir).write_one_to_clear();
    rig.gt.regs.poke(I::kIer, 0x0040);   // a display bit the family unit set
    rig.gt.regs.poke(I::kImr, 0xFFFF);
    InterruptConfig c;
    c.engines.render = 1;
    IntelMemInterrupts irq(rig.uncore, c);
    CHECK(irq.reset() == MemStatus::Ok);
    CHECK(irq.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kIer) == 0x0042);
    CHECK(rig.gt.regs.peek(I::kImr) == 0xFFFD);
    CHECK(rig.gt.regs.violations().empty());
    rig.gt.regs.poke(I::kIir, 0x0042);
    uint32_t master = 0;
    CHECK(irq.fast_check(&master));
    CHECK(master == 0x2);
    InterruptReport r;
    CHECK(irq.service(master, &r) == MemStatus::Ok);
    CHECK(r.events_of(EngineClass::Render, 0) == kEventUser);
    CHECK(rig.gt.regs.peek(I::kIir) == 0x0040);   // the display bit is left for the family unit
    CHECK(!irq.fast_check(&master));
    // Waiters change nothing on gen 2 to 4 (the shared IMR keeps the bit unmasked).
    rig.gt.regs.clear_log();
    CHECK(irq.add_waiter(EngineClass::Render, 0) == MemStatus::Ok);
    CHECK(rig.gt.regs.write_count() == 0);
    CHECK(irq.remove_waiter(EngineClass::Render, 0) == MemStatus::Ok);
    CHECK(irq.remove_waiter(EngineClass::Render, 0) == MemStatus::BadArgument);
    CHECK(irq.add_waiter(EngineClass::Copy, 0) == MemStatus::BadArgument);
    CHECK(rig.gt.regs.violations().empty());
  }
  // G4x: render bit 1, video bit 25.
  {
    IntelMemRig rig(Platform::G4x);
    rig.gt.regs.define(I::kIir).write_one_to_clear();
    rig.gt.regs.poke(I::kImr, 0xFFFFFFFF);
    InterruptConfig c;
    c.engines.render = 1;
    c.engines.video = 1;
    IntelMemInterrupts irq(rig.uncore, c);
    CHECK(irq.reset() == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{I::kIir, 0x02000002}}));
    CHECK(irq.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kIer) == 0x02000002);
    CHECK(rig.gt.regs.peek(I::kImr) == 0xFDFFFFFD);
    rig.gt.regs.poke(I::kIir, 0x02000000 | 0x80);
    uint32_t master = 0;
    CHECK(irq.fast_check(&master));
    InterruptReport r;
    CHECK(irq.service(master, &r) == MemStatus::Ok);
    CHECK(r.engine_count == 1 && r.events_of(EngineClass::Video, 0) == kEventUser);
    CHECK(rig.gt.regs.peek(I::kIir) == 0x80);
    // Dead.
    rig.gt.regs.set_dead(true);
    CHECK(!irq.fast_check(&master));
    CHECK(master == 0xFFFFFFFF);
    CHECK(irq.service(master, &r) == MemStatus::Dead);
    CHECK(irq.reset() == MemStatus::Dead);
    CHECK(irq.enable() == MemStatus::Dead);
  }
}

void test_ironlake() {
  IntelMemRig rig(Platform::Ironlake);
  rig.gt.regs.define(I::kGtIir).write_one_to_clear();
  InterruptConfig c;
  c.engines.render = 1;
  c.engines.video = 1;
  IntelMemInterrupts irq(rig.uncore, c);
  CHECK(irq.reset() == MemStatus::Ok);
  CHECK(irq.enable() == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGtIer) == 0x21);
  CHECK(rig.gt.regs.peek(I::kGtImr) == 0xFFFFFFFF);
  // A waiter on the video engine unmasks bit 5 in GTIMR; a second waiter changes nothing; the last one masks it again.
  CHECK(irq.add_waiter(EngineClass::Video, 0) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGtImr) == 0xFFFFFFDF);
  CHECK(irq.add_waiter(EngineClass::Video, 0) == MemStatus::Ok);
  CHECK(irq.add_waiter(EngineClass::Render, 0) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGtImr) == 0xFFFFFFDE);
  CHECK(irq.waiters(EngineClass::Video, 0) == 2);
  CHECK(irq.remove_waiter(EngineClass::Video, 0) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGtImr) == 0xFFFFFFDE);
  CHECK(irq.remove_waiter(EngineClass::Video, 0) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGtImr) == 0xFFFFFFFE);
  // No RING_IMR before gen 6.
  CHECK(rig.gt.regs.writes_to(0x20a8).empty());
  rig.gt.regs.poke(I::kGtIir, 0x21);
  uint32_t master = 0;
  CHECK(irq.fast_check(&master));
  InterruptReport r;
  CHECK(irq.service(master, &r) == MemStatus::Ok);
  CHECK(r.events_of(EngineClass::Render, 0) == kEventUser && r.events_of(EngineClass::Video, 0) == kEventUser);
  CHECK(rig.gt.regs.peek(I::kGtIir) == 0);
  CHECK(irq.set_pm_events(kPmUpThreshold) == MemStatus::Unsupported);
}

void test_sandybridge_and_haswell() {
  {
    IntelMemRig rig(Platform::SandyBridge);
    rig.gt.regs.define(I::kGtIir).write_one_to_clear();
    rig.gt.regs.define(I::kPmIir).write_one_to_clear();
    InterruptConfig c;
    c.engines.render = 1;
    c.engines.video = 1;
    c.engines.copy = 1;
    c.pm_events = kPmUpThreshold | kPmDownThreshold | kPmDownTimeout;
    IntelMemInterrupts irq(rig.uncore, c);
    CHECK(irq.reset() == MemStatus::Ok);
    // Reset: GT and PM masked and disabled, HWSTAM and RING_IMR all-ones on every engine.
    CHECK(rig.gt.regs.wrote_in_order({{I::kGtImr, 0xFFFFFFFF}, {I::kGtIer, 0}, {I::kPmImr, 0xFFFFFFFF}, {I::kPmIer, 0},
                                      {0x2098, 0xFFFFFFFF}, {0x20a8, 0xFFFFFFFF}, {0x12098, 0xFFFFFFFF}, {0x120a8, 0xFFFFFFFF},
                                      {0x22098, 0xFFFFFFFF}, {0x220a8, 0xFFFFFFFF}}));
    rig.gt.regs.clear_log();
    CHECK(irq.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kGtIer) == (1u | 8u | 0x1000u | 0x400000u));
    CHECK(rig.gt.regs.peek(I::kGtImr) == ~(1u | 8u | 0x1000u | 0x400000u));
    CHECK(rig.gt.regs.peek(I::kPmIer) == 0x70);
    CHECK(rig.gt.regs.peek(I::kPmImr) == ~0x70u);
    // Ring mode: RING_IMR keeps everything masked until someone waits.
    CHECK(rig.gt.regs.peek(0x20a8) == 0xFFFFFFFF);
    CHECK(irq.add_waiter(EngineClass::Copy, 0) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x220a8) == 0xFFFFFFFE);
    CHECK(irq.remove_waiter(EngineClass::Copy, 0) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x220a8) == 0xFFFFFFFF);
    // Events: render error and blitter user in GTIIR, RPS up threshold in PMIIR.
    rig.gt.regs.poke(I::kGtIir, 0x400008);
    rig.gt.regs.poke(I::kPmIir, 0x20);
    uint32_t master = 0;
    CHECK(irq.fast_check(&master));
    InterruptReport r;
    CHECK(irq.service(master, &r) == MemStatus::Ok);
    CHECK(r.events_of(EngineClass::Render, 0) == kEventError);
    CHECK(r.events_of(EngineClass::Copy, 0) == kEventUser);
    CHECK(r.pm_events == kPmUpThreshold);
    CHECK(rig.gt.regs.peek(I::kGtIir) == 0 && rig.gt.regs.peek(I::kPmIir) == 0);
    // Only PM pending is still pending.
    rig.gt.regs.poke(I::kPmIir, 0x10);
    CHECK(irq.fast_check(&master));
    CHECK(irq.set_pm_events(kPmUpEiExpired) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kPmIer) == 0x4);
    rig.gt.regs.poke(I::kPmIir, 0x10);   // no longer enabled
    rig.gt.regs.poke(I::kGtIir, 0);
    CHECK(!irq.fast_check(&master));
  }
  // Haswell: the video enhance user interrupt is PM bit 10.
  {
    IntelMemRig rig(Platform::Haswell);
    rig.gt.regs.define(I::kGtIir).write_one_to_clear();
    rig.gt.regs.define(I::kPmIir).write_one_to_clear();
    InterruptConfig c;
    c.engines.render = 1;
    c.engines.video_enhance = 1;
    IntelMemInterrupts irq(rig.uncore, c);
    CHECK(irq.reset() == MemStatus::Ok);
    CHECK(irq.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kPmIer) == 0x400);
    rig.gt.regs.poke(I::kPmIir, 0x400);
    uint32_t master = 0;
    CHECK(irq.fast_check(&master));
    InterruptReport r;
    CHECK(irq.service(master, &r) == MemStatus::Ok);
    CHECK(r.events_of(EngineClass::VideoEnhance, 0) == kEventUser);
    CHECK(r.pm_events == 0);
    // The video enhance bit survives a change of the RPS events.
    CHECK(irq.set_pm_events(kPmUpThreshold) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(I::kPmIer) == 0x420);
    CHECK(irq.add_waiter(EngineClass::VideoEnhance, 0) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0x1a0a8) == 0xFFFFFFFE);
  }
}

void test_gen8() {
  IntelMemRig rig(Platform::Broadwell);
  for (uint32_t b = 0; b < 4; ++b) rig.gt.regs.define(I::gen8_iir(b)).write_one_to_clear();
  InterruptConfig c;
  c.engines.render = 1;
  c.engines.copy = 1;
  c.engines.video = 3;
  c.engines.video_enhance = 1;
  c.execlists = true;
  c.pm_events = kPmUpThreshold | kPmDownThreshold;
  IntelMemInterrupts irq(rig.uncore, c);
  CHECK(irq.reset() == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(I::kGen8MasterIrq) == 0);
  rig.gt.regs.clear_log();
  CHECK(irq.enable() == MemStatus::Ok);
  const uint32_t field = 0x0909;   // user, error, context switch, semaphore
  CHECK(rig.gt.regs.peek(I::gen8_ier(0)) == (field | field << 16));
  CHECK(rig.gt.regs.peek(I::gen8_imr(0)) == ~(field | field << 16));
  CHECK(rig.gt.regs.peek(I::gen8_ier(1)) == (field | field << 16));
  CHECK(rig.gt.regs.peek(I::gen8_ier(2)) == 0x30);
  CHECK(rig.gt.regs.peek(I::gen8_ier(3)) == field);
  // Execlist mode: RING_IMR unmasks context switch and error at once; the master enable is the last write.
  CHECK(rig.gt.regs.peek(0x20a8) == ~0x108u);
  const std::vector<W> writes = rig.gt.regs.writes();
  CHECK(!writes.empty() && writes.back().offset == I::kGen8MasterIrq && writes.back().value == 0x80000000u);
  CHECK(irq.add_waiter(EngineClass::Render, 0) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(0x20a8) == ~0x109u);
  // Interrupt: blitter context switch and video 1 user; a display bit (16) in the master is left alone.
  rig.gt.regs.poke(I::gen8_iir(0), 0x01000000);
  rig.gt.regs.poke(I::gen8_iir(1), 0x00010000);
  rig.gt.regs.poke(I::gen8_iir(2), 0x20);
  rig.gt.regs.define(I::kGen8MasterIrq).on_read([](uint64_t v) -> uint64_t { return v | 0x1000a; });
  uint32_t master = 0;
  rig.gt.regs.clear_log();
  CHECK(irq.fast_check(&master, false));
  CHECK(rig.gt.regs.wrote_exactly({{I::kGen8MasterIrq, 0}}));
  InterruptReport r;
  CHECK(irq.service(master, &r) == MemStatus::Ok);
  CHECK(r.events_of(EngineClass::Copy, 0) == kEventContextSwitch);
  CHECK(r.events_of(EngineClass::Video, 1) == kEventUser);
  CHECK(r.pm_events == kPmUpThreshold);
  CHECK(rig.gt.regs.peek(I::gen8_iir(0)) == 0 && rig.gt.regs.peek(I::gen8_iir(1)) == 0 && rig.gt.regs.peek(I::gen8_iir(2)) == 0);
  CHECK((rig.gt.regs.peek(I::kGen8MasterIrq) & 0x80000000u) != 0);
  // Nothing of the GT pending: the master comes back on at once.
  rig.gt.regs.define(I::kGen8MasterIrq).on_read([](uint64_t v) -> uint64_t { return v | 0x10000; });
  CHECK(!irq.fast_check(&master));
  CHECK(rig.gt.regs.peek(I::kGen8MasterIrq) == 0x80000000u);
  // A device that died between the routine and the thread.
  rig.gt.regs.define(I::kGen8MasterIrq).on_read([](uint64_t v) -> uint64_t { return v | 1; });
  CHECK(irq.fast_check(&master, false));
  rig.gt.regs.set_dead(true);
  CHECK(irq.service(master, &r) == MemStatus::Dead);
}

void test_gen11() {
  IntelMemRig rig(Platform::TigerLake);
  Gen11Identities ids;
  ids.attach(rig);
  InterruptConfig c;
  c.engines.render = 1;
  c.engines.copy = 1;
  c.engines.video = 0b101;          // video decode 0 and 2
  c.engines.video_enhance = 1;
  c.execlists = true;
  c.pm_events = kPmUpThreshold | kPmDownThreshold;
  IntelMemInterrupts irq(rig.uncore, c);
  CHECK(irq.reset() == MemStatus::Ok);
  // Enables zero first, then every mask all-ones (12.00: the gen 12 masks too).
  CHECK(rig.gt.regs.wrote_in_order({{I::kGen11Master, 0}, {0x190030, 0}, {0x190034, 0}, {0x190044, 0}, {0x190090, 0xFFFFFFFF},
                                    {0x1900f4, 0xFFFFFFFF}, {0x1900b0, 0xFFFFFFFF}, {0x1900e4, 0xFFFFFFFF}}));
  rig.gt.regs.clear_log();
  CHECK(irq.enable() == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(0x190030) == 0x09090909u);
  CHECK(rig.gt.regs.peek(0x190034) == 0x09090909u);
  CHECK(rig.gt.regs.peek(0x19003c) == 0x00300000u);
  CHECK(rig.gt.regs.peek(0x190090) == 0xF6F6FFFFu);   // render in 31:16, reserved half masked
  CHECK(rig.gt.regs.peek(0x1900a0) == 0xF6F6FFFFu);
  CHECK(rig.gt.regs.peek(0x1900a8) == 0xF6F6FFFFu);   // video 0 present, video 1 absent
  CHECK(rig.gt.regs.peek(0x1900ac) == 0xF6F6FFFFu);   // video 2
  CHECK(rig.gt.regs.peek(0x1900d0) == 0xF6F6FFFFu);
  CHECK(rig.gt.regs.peek(0x1900ec) == 0xFFCFFFFFu);   // PM: up and down threshold unmasked
  CHECK(rig.gt.regs.peek(I::kGen11Master) == 0x80000000u);
  CHECK(rig.gt.regs.peek(0x1c00a8) == ~0x108u);
  CHECK(rig.gt.regs.peek(0x1d00a8) == ~0x108u);

  // The handshake: DW0 has render (bit 0), copy 0 (bit 15) and PM (bit 16); DW1 has video 2 (bit 2) and video enhance 0 (bit 31).
  ids.values[0] = (0u << 16) | (0u << 20) | kEventUser;
  ids.values[15] = (3u << 16) | (0u << 20) | kEventContextSwitch;
  ids.values[16] = (4u << 16) | (1u << 20) | kPmUpThreshold;
  ids.values[32 + 2] = (1u << 16) | (2u << 20) | (kEventUser | kEventError);
  ids.values[32 + 31] = (2u << 16) | (0u << 20) | kEventSemaphoreWait;
  rig.gt.regs.poke(I::gen11_dw(0), (1u << 0) | (1u << 15) | (1u << 16));
  rig.gt.regs.poke(I::gen11_dw(1), (1u << 2) | (1u << 31));
  rig.gt.regs.poke(I::kGen11Master, 0x80000003u);
  rig.gt.regs.define(I::kGen11Master).on_read([&rig](uint64_t v) -> uint64_t {
    return v | ((rig.gt.regs.peek(I::gen11_dw(0)) != 0) ? 1u : 0u) | ((rig.gt.regs.peek(I::gen11_dw(1)) != 0) ? 2u : 0u);
  });
  uint32_t master = 0;
  rig.gt.regs.clear_log();
  CHECK(irq.fast_check(&master));
  CHECK((master & 3u) == 3u);
  InterruptReport r;
  CHECK(irq.service(master, &r) == MemStatus::Ok);
  CHECK(r.events_of(EngineClass::Render, 0) == kEventUser);
  CHECK(r.events_of(EngineClass::Copy, 0) == kEventContextSwitch);
  CHECK(r.events_of(EngineClass::Video, 2) == (kEventUser | kEventError));
  CHECK(r.events_of(EngineClass::VideoEnhance, 0) == kEventSemaphoreWait);
  CHECK(r.pm_events == kPmUpThreshold);
  CHECK(r.lost_identities == 0);
  // Order for DW0: selector, identity cleared by writing it back, for each bit; the DW acknowledged last.
  const uint32_t id0 = 0x80000000u | kEventUser;
  CHECK(rig.gt.regs.wrote_in_order({{I::gen11_selector(0), 1}, {I::gen11_identity(0), id0}, {I::gen11_selector(0), 1u << 15},
                                    {I::gen11_selector(0), 1u << 16}, {I::gen11_dw(0), 0x18001}, {I::gen11_selector(1), 4},
                                    {I::gen11_dw(1), 0x80000004u}, {I::kGen11Master, 0x80000000u}}));
  CHECK(rig.gt.regs.peek(I::gen11_dw(0)) == 0 && rig.gt.regs.peek(I::gen11_dw(1)) == 0);

  // An identity that never becomes valid: counted as lost after 100 us, the other bits are still serviced and the DW acknowledged.
  ids.lost[15] = true;
  rig.gt.regs.poke(I::gen11_dw(0), (1u << 0) | (1u << 15));
  const uint64_t before = rig.time.now_us();
  CHECK(irq.fast_check(&master));
  CHECK(irq.service(master, &r) == MemStatus::Ok);
  CHECK(r.lost_identities == 1);
  CHECK(r.events_of(EngineClass::Render, 0) == kEventUser);
  CHECK(rig.time.now_us() - before >= I::kIdentityTimeoutUs);
  CHECK(rig.gt.regs.peek(I::gen11_dw(0)) == 0);
  ids.lost.clear();

  // Class 4 sources: GuC, the media GT's PM, the GSC engine; a class the document does not define is dropped.
  ids.values[25] = (4u << 16) | (0u << 20) | 0x2;
  ids.values[24] = (4u << 16) | (17u << 20) | kPmDownThreshold;
  ids.values[31] = (4u << 16) | (6u << 20) | kEventUser;
  ids.values[28] = (7u << 16) | 1;
  rig.gt.regs.poke(I::gen11_dw(0), (1u << 25) | (1u << 24) | (1u << 31) | (1u << 28));
  CHECK(irq.fast_check(&master));
  CHECK(irq.service(master, &r) == MemStatus::Ok);
  CHECK(r.other_count == 1 && r.others[0].source == static_cast<uint8_t>(OtherSource::Guc) && r.others[0].events == 2);
  CHECK(r.media_pm_events == kPmDownThreshold);
  CHECK(r.events_of(EngineClass::Other, 0) == kEventUser);
  CHECK(r.dropped == 1);

  // PM events changed later.
  CHECK(irq.set_pm_events(kPmUpEiExpired | 0x8000) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(0x19003c) == 0x00040000u);
  CHECK(rig.gt.regs.peek(0x1900ec) == 0xFFFBFFFFu);

  // Waiters on a video engine.
  CHECK(irq.add_waiter(EngineClass::Video, 2) == MemStatus::Ok);
  CHECK(rig.gt.regs.peek(0x1d00a8) == ~0x109u);
  CHECK(irq.add_waiter(EngineClass::Video, 1) == MemStatus::BadArgument);

  // Dead device.
  rig.gt.regs.set_dead(true);
  CHECK(!irq.fast_check(&master));
  CHECK(irq.service(0x1, &r) == MemStatus::Dead);
  CHECK(irq.reset() == MemStatus::Dead);
}

void test_gen11_fields() {
  IntelMemRig rig(Platform::IceLake);
  InterruptConfig c;
  c.engines.render = 1;
  c.engines.video = 0xFF;
  IntelMemInterrupts irq(rig.uncore, c);
  uint32_t reg = 0;
  bool upper = false;
  CHECK(irq.gen11_mask_field(EngineClass::Video, 3, &reg, &upper) && reg == 0x1900ac && !upper);
  CHECK(!irq.gen11_mask_field(EngineClass::Video, 4, &reg, &upper));       // 12.00 and later only
  CHECK(!irq.gen11_mask_field(EngineClass::VideoEnhance, 2, &reg, &upper));
  CHECK(irq.gen11_mask_field(EngineClass::Compute, 3, &reg, &upper) && reg == 0x190104 && !upper);
  CHECK(!irq.gen11_mask_field(EngineClass::Copy, 1, &reg, &upper));
  // GuC submission: user interrupts only, RING_IMR all masked until someone waits.
  CHECK(irq.gen11_enable_field() == kEventUser);
  CHECK(I::ring_imr_value(false, false) == 0xFFFFFFFFu);
  CHECK(I::ring_imr_value(false, true) == 0xFFFFFFFEu);
  CHECK(I::ring_imr_value(true, false) == ~0x108u);
  // Ponte Vecchio: copy 1 to 8 in 0x190110 to 0x19011c.
  IntelMemRig pvc(Platform::PonteVecchio);
  IntelMemInterrupts p(pvc.uncore, c);
  CHECK(p.gen11_mask_field(EngineClass::Copy, 1, &reg, &upper) && reg == 0x190110 && upper);
  CHECK(p.gen11_mask_field(EngineClass::Copy, 2, &reg, &upper) && reg == 0x190110 && !upper);
  CHECK(p.gen11_mask_field(EngineClass::Copy, 8, &reg, &upper) && reg == 0x19011c && !upper);
  CHECK(!p.gen11_mask_field(EngineClass::Copy, 9, &reg, &upper));
  // Meteor Lake: the GSC engine's field and the media GT's RING_IMR through its own uncore.
  IntelMemRig mtl(Platform::MeteorLake);
  IntelMemRig media(Platform::MeteorLake, true);
  InterruptConfig m;
  m.engines.render = 1;
  m.engines.video = 1;
  m.engines.gsc = true;
  m.media_uncore = &media.uncore;
  IntelMemInterrupts mi(mtl.uncore, m);
  CHECK(mi.gen11_mask_field(EngineClass::Other, 0, &reg, &upper) && reg == 0x1900f4 && upper);
  CHECK(mi.reset() == MemStatus::Ok);
  CHECK(mi.enable() == MemStatus::Ok);
  CHECK(mtl.gt.regs.peek(0x190044) == 0x00010000u);
  CHECK(mtl.gt.regs.peek(0x1900f4) == 0xFFFEFFFFu);
  CHECK(media.gt.regs.peek(0x1c00a8) == 0xFFFFFFFFu);
  CHECK(media.gt.regs.peek(0x11a0a8) == 0xFFFFFFFFu);
  CHECK(mtl.gt.regs.writes_to(0x1c00a8).empty());
  CHECK(mi.add_waiter(EngineClass::Video, 0) == MemStatus::Ok);
  CHECK(media.gt.regs.peek(0x1c00a8) == 0xFFFFFFFEu);
}

void test_waiter_threads() {
  IntelMemRig rig(Platform::Skylake);
  InterruptConfig c;
  c.engines.render = 1;
  c.engines.copy = 1;
  c.execlists = true;
  IntelMemInterrupts irq(rig.uncore, c);
  CHECK(irq.reset() == MemStatus::Ok);
  CHECK(irq.enable() == MemStatus::Ok);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&irq, t] {
      const EngineClass e = (t & 1) ? EngineClass::Copy : EngineClass::Render;
      for (int i = 0; i < 300; ++i) {
        CHECK(irq.add_waiter(e, 0) == MemStatus::Ok);
        CHECK(irq.remove_waiter(e, 0) == MemStatus::Ok);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(irq.waiters(EngineClass::Render, 0) == 0 && irq.waiters(EngineClass::Copy, 0) == 0);
  CHECK(rig.gt.regs.peek(0x20a8) == ~0x108u);
  CHECK(rig.gt.regs.peek(0x220a8) == ~0x108u);
}

}  // namespace

int main() {
  test_gen2_and_g4x();
  test_ironlake();
  test_sandybridge_and_haswell();
  test_gen8();
  test_gen11();
  test_gen11_fields();
  test_waiter_threads();
  if (g_failed) {
    printf("IntelMemInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemInterruptsTest: all passed\n");
  return 0;
}
