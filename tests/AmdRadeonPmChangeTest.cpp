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

// The profile/dynpm clock change and the dynpm decisions (RadeonKmsCore/AmdRadeonPmChange) against docs/Hardware/AMD/RadeonKmsCore.md
// 15.2: the exact step order going up and going down, the clamp to the BIOS defaults, the Barts-to-Cayman multi-head memory rule (and
// where it does not apply), a family that cannot change the memory clock, no CRTC active, dynpm outside the blank, every failure, and
// the dynpm state machine through its 100 ms ticks (plan, cancel, act after 200 ms, pause with two CRTCs, minimum with none), also
// from several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmChange.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Log = std::vector<std::string>;

struct Hooks final : IAmdRadeonPmHooks {
  Log log;
  bool idle = true, blank_comes = true, inside = true, engine_ok = true, memory_ok = true;
  bool wait_rings_idle() override { log.push_back("idle"); return idle; }
  void unmap_vram() override { log.push_back("unmap"); }
  void vblank_hold(uint32_t mask, bool hold) override { log.push_back((hold ? "hold " : "release ") + std::to_string(mask)); }
  bool wait_vblank(uint32_t mask, uint64_t timeout_us) override {
    log.push_back("wait " + std::to_string(mask) + " " + std::to_string(timeout_us));
    return blank_comes;
  }
  bool in_vblank(uint32_t) override { log.push_back("in_vblank"); return inside; }
  void set_voltage_misc(uint32_t state, uint32_t mode) override { log.push_back("misc " + std::to_string(state) + "/" + std::to_string(mode)); }
  bool set_engine_clock(uint32_t clock) override { log.push_back("engine " + std::to_string(clock)); return engine_ok; }
  bool set_memory_clock(uint32_t clock) override { log.push_back("memory " + std::to_string(clock)); return memory_ok; }
  void bandwidth_update() override { log.push_back("bandwidth"); }
};

const AmdRadeonChip kRv770(Family::RV770, flag::kPcie, 0x9440), kBarts(Family::Barts, flag::kPcie, 0x6738),
    kCayman(Family::Cayman, flag::kPcie, 0x6718), kAruba(Family::Aruba, flag::kIgp, 0x9900);

PmChangeRequest request(uint32_t engine, uint32_t memory, uint32_t state, uint32_t mode, uint32_t crtcs = 1,
                        PmMethod method = PmMethod::Profile) {
  PmChangeRequest r;
  r.method = method;
  r.target = {engine, memory, state, mode};
  r.crtc_mask = crtcs;
  return r;
}

const PmChangeLimits kLimits{75000, 90000, true, false};

void change_order() {
  {
    // Up: misc first, then engine, then memory.
    Hooks h;
    PmClockState current{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, h, request(60000, 80000, 2, 1, 0x3), kLimits, &current) == PmChangeStatus::Ok);
    CHECK(h.log == (Log{"idle", "unmap", "hold 3", "wait 3 200000", "misc 2/1", "engine 60000", "memory 80000", "bandwidth", "release 3"}));
    CHECK(current.engine == 60000 && current.memory == 80000 && current.state == 2 && current.mode == 1);
  }
  {
    // Down: engine, memory, then misc. The clamp: 99000/99000 above the defaults.
    Hooks h;
    PmClockState current{80000, 90000, 2, 2};
    CHECK(pm_change_clocks(kRv770, h, request(30000, 99000, 0, 0), kLimits, &current) == PmChangeStatus::Ok);
    CHECK(h.log == (Log{"idle", "unmap", "hold 1", "wait 1 200000", "engine 30000", "misc 0/0", "bandwidth", "release 1"}));
    CHECK(current.memory == 90000);   // clamped to 90000 = current: not written
    Hooks up;
    PmClockState c2{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, up, request(99000, 99000, 1, 0), kLimits, &c2) == PmChangeStatus::Ok);
    CHECK(c2.engine == 75000 && c2.memory == 90000);
  }
  {
    // Same engine, the memory clock fixed in the family, the same state: unchanged, nothing done.
    Hooks h;
    PmClockState current{30000, 40000, 1, 0};
    PmChangeLimits fixed = kLimits;
    fixed.memory_clock_changeable = false;
    CHECK(pm_change_clocks(kRv770, h, request(30000, 80000, 1, 0), fixed, &current) == PmChangeStatus::Unchanged && h.log.empty());
    CHECK(pm_change_clocks(kRv770, h, request(40000, 80000, 1, 0), fixed, &current) == PmChangeStatus::Ok);
    CHECK(h.log == (Log{"idle", "unmap", "hold 1", "wait 1 200000", "misc 1/0", "engine 40000", "bandwidth", "release 1"}));
    CHECK(current.memory == 40000);
  }
  {
    // No active CRTC: no vertical-blank steps. A blank that never comes: the profile method goes on.
    Hooks h;
    PmClockState current{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, h, request(40000, 40000, 1, 0, 0), kLimits, &current) == PmChangeStatus::Ok);
    CHECK(h.log == (Log{"idle", "unmap", "misc 1/0", "engine 40000", "bandwidth"}));
    Hooks late;
    late.blank_comes = false;
    PmClockState c2{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, late, request(40000, 40000, 1, 0), kLimits, &c2) == PmChangeStatus::Ok && c2.engine == 40000);
  }
}

void btc_memory_rule() {
  PmChangeLimits mc = kLimits;
  mc.mc_firmware = true;
  for (const PmProfileIndex index : {PmProfileIndex::LowMh, PmProfileIndex::MidMh}) {
    PmChangeRequest r = request(30000, 15000, 1, 0);
    r.profile = index;
    r.high_mh_memory = 85000;
    CHECK(pm_clamp_target(kBarts, r, mc).memory == 85000);
    CHECK(pm_clamp_target(kCayman, r, mc).memory == 85000);
    CHECK(pm_clamp_target(kRv770, r, mc).memory == 15000);    // not BTC
    CHECK(pm_clamp_target(kAruba, r, mc).memory == 15000);    // after Cayman
    CHECK(pm_clamp_target(kBarts, r, kLimits).memory == 15000);   // no MC firmware
    r.method = PmMethod::Dynpm;
    CHECK(pm_clamp_target(kBarts, r, mc).memory == 15000);    // the profile method only
    r.method = PmMethod::Profile;
    r.high_mh_memory = 95000;
    CHECK(pm_clamp_target(kBarts, r, mc).memory == 90000);    // still clamped
  }
  for (const PmProfileIndex index : {PmProfileIndex::Default, PmProfileIndex::LowSh, PmProfileIndex::MidSh, PmProfileIndex::HighSh,
                                     PmProfileIndex::HighMh}) {
    PmChangeRequest r = request(30000, 15000, 1, 0);
    r.profile = index;
    r.high_mh_memory = 85000;
    CHECK(pm_clamp_target(kBarts, r, mc).memory == 15000);
  }
  CHECK(pm_restore_btc_defaults(kBarts, true) && pm_restore_btc_defaults(kCayman, true));
  CHECK(!pm_restore_btc_defaults(kBarts, false) && !pm_restore_btc_defaults(kRv770, true) && !pm_restore_btc_defaults(kAruba, true));
  PmChangeLimits none{0, 0, true, false};
  CHECK(pm_clamp_target(kRv770, request(123456, 654321, 0, 0), none).engine == 123456);
}

void failures() {
  {
    Hooks h;
    h.idle = false;
    PmClockState current{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, h, request(40000, 40000, 1, 0), kLimits, &current) == PmChangeStatus::RingsBusy);
    CHECK(h.log == Log{"idle"} && current.engine == 30000);
  }
  {
    Hooks h;
    h.inside = false;
    PmClockState current{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, h, request(40000, 40000, 1, 0, 1, PmMethod::Dynpm), kLimits, &current) == PmChangeStatus::NotInVblank);
    CHECK(h.log == (Log{"idle", "unmap", "hold 1", "wait 1 200000", "in_vblank", "release 1"}) && current.engine == 30000);
    Hooks in;
    CHECK(pm_change_clocks(kRv770, in, request(40000, 40000, 1, 0, 1, PmMethod::Dynpm), kLimits, &current) == PmChangeStatus::Ok);
  }
  {
    Hooks h;
    h.engine_ok = false;
    PmClockState current{30000, 40000, 0, 0};
    CHECK(pm_change_clocks(kRv770, h, request(40000, 50000, 1, 0), kLimits, &current) == PmChangeStatus::EngineFailed);
    CHECK(h.log == (Log{"idle", "unmap", "hold 1", "wait 1 200000", "misc 1/0", "engine 40000", "bandwidth", "release 1"}));
    CHECK(current.engine == 30000 && current.memory == 40000);
  }
  {
    Hooks h;
    h.memory_ok = false;
    PmClockState current{60000, 40000, 2, 0};
    CHECK(pm_change_clocks(kRv770, h, request(40000, 50000, 1, 0), kLimits, &current) == PmChangeStatus::MemoryFailed);
    CHECK(h.log == (Log{"idle", "unmap", "hold 1", "wait 1 200000", "engine 40000", "memory 50000", "misc 1/0", "bandwidth", "release 1"}));
    CHECK(current.engine == 40000 && current.memory == 40000);
  }
  CHECK(pm_change_status_name(PmChangeStatus::NotInVblank)[0] != '?');
}

void dynpm() {
  AmdRadeonDynpm d;
  CHECK(d.state() == DynpmState::Disabled && d.tick(0, 5, true, true) == DynpmAction::None);
  CHECK(d.set_active_crtcs(1, 0) == DynpmAction::Upclock && d.state() == DynpmState::Active);
  CHECK(d.set_active_crtcs(1, 0) == DynpmAction::None);   // already running
  // Busy: an upclock planned at 100 ms, taken at 300 ms (200 ms later), not before.
  CHECK(d.tick(100'000, 3, true, true) == DynpmAction::None && d.planned() == DynpmAction::Upclock);
  CHECK(d.tick(200'000, 1, true, true) == DynpmAction::None);
  CHECK(d.tick(299'999, 4, true, true) == DynpmAction::None);
  CHECK(d.tick(300'000, 4, true, true) == DynpmAction::Upclock && d.planned() == DynpmAction::None);
  // At the top: no upclock planned.
  CHECK(d.tick(400'000, 9, false, true) == DynpmAction::None && d.planned() == DynpmAction::None);
  // Idle: a downclock planned, cancelled by a busy tick; planned again and taken.
  CHECK(d.tick(500'000, 0, false, true) == DynpmAction::None && d.planned() == DynpmAction::Downclock);
  CHECK(d.tick(600'000, 3, false, true) == DynpmAction::None && d.planned() == DynpmAction::None);
  CHECK(d.tick(700'000, 0, true, true) == DynpmAction::None && d.planned() == DynpmAction::Downclock);
  CHECK(d.tick(800'000, 2, true, true) == DynpmAction::None);   // 1 or 2 pending: neither plan changes
  CHECK(d.tick(900'000, 0, true, true) == DynpmAction::Downclock);
  // An upclock cancelled by an idle tick.
  CHECK(d.tick(1'000'000, 3, true, true) == DynpmAction::None && d.planned() == DynpmAction::Upclock);
  CHECK(d.tick(1'100'000, 0, true, true) == DynpmAction::None && d.planned() == DynpmAction::None);
  // At the bottom: no downclock.
  CHECK(d.tick(1'200'000, 0, true, false) == DynpmAction::None && d.planned() == DynpmAction::None);
  // Two CRTCs: paused at the default clocks, ticks do nothing; one again: restart with an upclock. None: the minimum.
  CHECK(d.tick(1'300'000, 3, true, true) == DynpmAction::None && d.planned() == DynpmAction::Upclock);
  CHECK(d.set_active_crtcs(2, 1'350'000) == DynpmAction::Default && d.state() == DynpmState::Paused && d.planned() == DynpmAction::None);
  CHECK(d.tick(2'000'000, 3, true, true) == DynpmAction::None);
  CHECK(d.set_active_crtcs(1, 2'100'000) == DynpmAction::Upclock && d.state() == DynpmState::Active);
  CHECK(d.set_active_crtcs(0, 2'200'000) == DynpmAction::Minimum && d.state() == DynpmState::Minimum);
  CHECK(d.tick(3'000'000, 0, true, true) == DynpmAction::None);
  d.disable();
  CHECK(d.state() == DynpmState::Disabled);
}

void dynpm_threads() {
  AmdRadeonDynpm d;
  CHECK(d.set_active_crtcs(1, 0) == DynpmAction::Upclock);
  std::atomic<uint32_t> actions{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint64_t i = 0; i < 2000; ++i) {
        const DynpmAction a = d.tick(i * 100'000 + t, (i / 10) % 2 == 0 ? 5 : 0, true, true);
        actions += a != DynpmAction::None;
        if (t == 0 && i % 500 == 0) (void)d.set_active_crtcs(i % 1000 == 0 ? 2 : 1, i * 100'000);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(actions > 0);
  const DynpmState s = d.state();
  CHECK(s == DynpmState::Active || s == DynpmState::Paused);
}

}  // namespace

int main() {
  change_order();
  btc_memory_rule();
  failures();
  dynpm();
  dynpm_threads();
  if (g_failed != 0) {
    printf("AmdRadeonPmChangeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonPmChangeTest: all passed\n");
  return 0;
}
