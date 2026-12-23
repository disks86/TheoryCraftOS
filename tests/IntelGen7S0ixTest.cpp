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

// Bay Trail S0ix of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15: the suspend handshake in its order, every timeout (wells,
// GFX clock, allow-wake acknowledge) with what is undone, the 65 registers saved and restored in order with the masked and live-bit
// rules, the run-time resume's clock gating, a dead GT, and the other chips refused.
#include <stdio.h>
#include <atomic>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7S0ix.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;
using W = drivertest::RegisterModel::Write;
using S = IntelGen7S0ix;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// The Gunit's wake control as section 15 describes it: SURVIVABILITY bit 3 follows bit 2 (when the clock answers); PW_STATUS bit 0
// follows WAKE_CTRL bit 0 (when the acknowledge answers, else it keeps its value); bits 5 and 7 the wells; bit 1 write-one-to-clear.
struct Soc {
  Soc() : v(variant(0x0f31)), mmio(gt.regs), s0ix(mmio, time, v) {
    gt.regs.define(S::kSurvivability).on_write([this](uint64_t value) {
      const uint32_t x = static_cast<uint32_t>(value);
      gt.regs.poke(S::kSurvivability, clock_answers && (x & S::kForceGfxClock) ? (x | S::kGfxClockRunning) : (x & ~S::kGfxClockRunning));
    });
    gt.regs.define(S::kPwStatus).on_read([this](uint64_t) -> uint64_t {
      if (ack_answers) ack = static_cast<uint32_t>(gt.regs.peek(S::kWakeCtrl)) & 1u;
      return wells | ack | (forbidden.load() ? S::kAccessWhileForbidden : 0u);
    }).on_write([this](uint64_t value) {
      if (value & S::kAccessWhileForbidden) forbidden = false;
    });
    gt.regs.poke(S::kWakeCtrl, S::kAllowWake | S::kMediaContextExists | S::kRenderContextExists);
    for (uint32_t n = 0; n < doc::kS0ixRegisterCount; ++n) {
      const uint32_t offset = doc::kS0ixRegisters[n].offset;
      if (offset == S::kWakeCtrl || offset == S::kSurvivability) continue;
      gt.regs.poke(offset, value_of(offset));
    }
  }
  static uint32_t value_of(uint32_t offset) { return 0x5a000000u ^ (offset * 2654435761u >> 8); }
  size_t index(uint32_t offset, uint32_t value, size_t from = 0) const {
    const auto all = gt.regs.writes();
    for (size_t i = from; i < all.size(); ++i)
      if (all[i].offset == offset && all[i].value == value) return i;
    return SIZE_MAX;
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7RawMmio mmio;
  IntelGen7S0ix s0ix;
  bool clock_answers = true, ack_answers = true;
  uint32_t wells = 0, ack = 1;
  std::atomic<bool> forbidden{false};
};

void test_table() {
  CHECK(doc::kS0ixRegisterCount == 65);
  CHECK(doc::kS0ixRegisters[0].offset == 0x4028 && doc::kS0ixRegisters[64].offset == 0x182064);
  uint32_t masked = 0, keep0 = 0, keep2 = 0, lra = 0, scratch = 0;
  for (const auto& r : doc::kS0ixRegisters) {
    masked += r.restore == doc::S0ixRestore::Masked;
    keep0 += r.restore == doc::S0ixRestore::KeepBit0;
    keep2 += r.restore == doc::S0ixRestore::KeepBit2;
    lra += r.offset >= 0x403c && r.offset <= 0x406c;
    scratch += r.offset >= 0x4f100 && r.offset <= 0x4f11c;
  }
  CHECK(masked == 1 && keep0 == 1 && keep2 == 1 && lra == 13 && scratch == 8);
}

void test_suspend_resume() {
  Soc soc;
  soc.forbidden = true;
  CHECK(soc.s0ix.resume(false) == MemStatus::NotReady);
  CHECK(soc.s0ix.suspend() == MemStatus::Ok && soc.s0ix.saved());
  CHECK(!soc.s0ix.notes().wells_still_up && !soc.s0ix.notes().contexts_missing && soc.s0ix.notes().access_while_forbidden);
  CHECK(!soc.forbidden.load());
  // The order: clear the flag, force the clock, forbid wake, (save), release the clock.
  const uint32_t wake = S::kMediaContextExists | S::kRenderContextExists;
  CHECK(soc.gt.regs.wrote_exactly({{S::kPwStatus, S::kAccessWhileForbidden}, {S::kSurvivability, S::kForceGfxClock},
                                   {S::kWakeCtrl, wake}, {S::kSurvivability, S::kGfxClockRunning}}));   // (bit 3 read back and written: a status bit)
  // Every register of the list read after wake was forbidden and before the clock was released.
  const auto accesses = soc.gt.regs.accesses();
  size_t forbid = 0, release = 0, reads = 0;
  for (size_t i = 0; i < accesses.size(); ++i) {
    if (accesses[i].write && accesses[i].offset == S::kWakeCtrl) forbid = i;
    if (accesses[i].write && accesses[i].offset == S::kSurvivability) release = i;   // the last: the release
  }
  for (size_t i = forbid; i < release; ++i) reads += !accesses[i].write && accesses[i].offset != S::kPwStatus && accesses[i].offset != S::kWakeCtrl;
  CHECK(reads >= doc::kS0ixRegisterCount - 2);
  for (uint32_t n = 0; n < doc::kS0ixRegisterCount; ++n) {
    const uint32_t offset = doc::kS0ixRegisters[n].offset;
    if (offset != S::kWakeCtrl && offset != S::kSurvivability) CHECK(soc.s0ix.saved_value(n) == Soc::value_of(offset));
  }
  CHECK(soc.s0ix.saved_value(1000) == 0);

  // S0ix: the registers lose their values.
  for (const auto& r : doc::kS0ixRegisters)
    if (r.offset != S::kWakeCtrl && r.offset != S::kSurvivability) soc.gt.regs.poke(r.offset, 0);
  soc.forbidden = true;
  soc.gt.regs.clear_log();
  CHECK(soc.s0ix.resume(false) == MemStatus::Ok && !soc.s0ix.saved());
  // Clock forced on first, then the list in order, then wake allowed, then the clock released, then the flag cleared.
  std::vector<W> want = {{S::kSurvivability, S::kForceGfxClock}};
  for (uint32_t n = 0; n < doc::kS0ixRegisterCount; ++n) {
    const auto& r = doc::kS0ixRegisters[n];
    uint32_t value = soc.s0ix.saved_value(n);
    if (r.restore == doc::S0ixRestore::Masked) value |= 0xffff0000u;
    if (r.restore == doc::S0ixRestore::KeepBit0) value &= ~1u;                                       // live bit 0: still 0
    if (r.restore == doc::S0ixRestore::KeepBit2) value = (value & ~4u) | S::kForceGfxClock;          // live bit 2: forced
    want.push_back({r.offset, value});
  }
  want.push_back({S::kWakeCtrl, wake | S::kAllowWake});
  want.push_back({S::kSurvivability, S::kGfxClockRunning});
  want.push_back({S::kPwStatus, S::kAccessWhileForbidden});
  CHECK(soc.gt.regs.wrote_exactly(want));
  CHECK(soc.gt.regs.peek(0x4090) == Soc::value_of(0x4090));
  CHECK(soc.s0ix.notes().access_while_forbidden);
  CHECK(soc.s0ix.resume(false) == MemStatus::NotReady);   // the state is used once

  // A run-time resume also programs the clock gating of section 7 step 6.
  CHECK(soc.s0ix.suspend() == MemStatus::Ok);
  soc.gt.regs.clear_log();
  CHECK(soc.s0ix.resume(true) == MemStatus::Ok);
  const RegisterOpList gating = clock_gating_ops(soc.v);
  CHECK(gating.view().size() > 0);
  CHECK(soc.index(0x182060, 1u << 8) != SIZE_MAX && soc.index(0x182060, 1u << 8) > soc.index(S::kWakeCtrl, wake | S::kAllowWake));
  CHECK(soc.gt.regs.violations().empty());
}

void test_suspend_failures() {
  {
    // Wells still up after 3 ms and the context bits missing: noted, the suspend goes on.
    Soc soc;
    soc.wells = S::kMediaWellUp;
    soc.gt.regs.poke(S::kWakeCtrl, S::kAllowWake | S::kRenderContextExists);
    CHECK(soc.s0ix.suspend() == MemStatus::Ok && soc.s0ix.notes().wells_still_up && soc.s0ix.notes().contexts_missing);
    CHECK(soc.time.total_delay_us() >= S::kWellsTimeoutUs);
  }
  {
    // The GFX clock never runs: 20 ms, the force released, nothing forbidden, nothing saved.
    Soc soc;
    soc.clock_answers = false;
    CHECK(soc.s0ix.suspend() == MemStatus::Timeout && !soc.s0ix.saved());
    CHECK(soc.time.total_delay_us() >= S::kClockTimeoutUs);
    CHECK((soc.gt.regs.peek(S::kSurvivability) & S::kForceGfxClock) == 0);
    CHECK(soc.gt.regs.writes_to(S::kWakeCtrl).empty());
  }
  {
    // Wake requests are not acknowledged as forbidden: 3 ms, wake allowed again, the clock released.
    Soc soc;
    soc.ack_answers = false;
    CHECK(soc.s0ix.suspend() == MemStatus::Timeout && !soc.s0ix.saved());
    CHECK((soc.gt.regs.peek(S::kWakeCtrl) & S::kAllowWake) != 0);
    CHECK((soc.gt.regs.peek(S::kSurvivability) & S::kForceGfxClock) == 0);
  }
  {
    // A dead GT.
    Soc soc;
    soc.gt.regs.set_dead(true);
    CHECK(soc.s0ix.suspend() == MemStatus::Dead && !soc.s0ix.saved());
  }
  // Accesses failing at every point of the suspend: an error, never a saved state that is not complete.
  for (uint32_t budget = 0; budget < 90; ++budget) {
    Soc soc;
    drivertest::FailingGen7Mmio failing(soc.gt.regs, budget);
    IntelGen7S0ix s0ix(failing, soc.time, soc.v);
    const MemStatus s = s0ix.suspend();
    CHECK((s == MemStatus::Ok) == s0ix.saved());
    if (s != MemStatus::Ok) CHECK(s == MemStatus::NoWake);
  }
  // Ivy Bridge and Haswell: no S0ix.
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7S0ix ivb(mmio, time, variant(0x0162));
  CHECK(ivb.suspend() == MemStatus::Unsupported && ivb.resume(false) == MemStatus::Unsupported && gt.regs.write_count() == 0);
}

void test_resume_failures() {
  {
    // The clock does not start at resume: nothing restored, the state kept for another try.
    Soc soc;
    CHECK(soc.s0ix.suspend() == MemStatus::Ok);
    soc.clock_answers = false;
    soc.gt.regs.clear_log();
    CHECK(soc.s0ix.resume(false) == MemStatus::Timeout && soc.s0ix.saved());
    CHECK(soc.gt.regs.writes_to(0x4028).empty());
    soc.clock_answers = true;
    CHECK(soc.s0ix.resume(false) == MemStatus::Ok);
  }
  {
    // The allow-wake acknowledge does not come: registers restored, the clock released, Timeout.
    Soc soc;
    CHECK(soc.s0ix.suspend() == MemStatus::Ok);
    soc.ack_answers = false;
    soc.gt.regs.clear_log();
    CHECK(soc.s0ix.resume(false) == MemStatus::Timeout);
    CHECK(soc.gt.regs.writes_to(0x182064).size() == 1 && (soc.gt.regs.peek(S::kSurvivability) & S::kForceGfxClock) == 0);
  }
  // Failing at every point of the resume: an error and the state kept, or the whole resume done.
  size_t suspend_cost = 0, resume_cost = 0;
  {
    Soc probe;
    CHECK(probe.s0ix.suspend() == MemStatus::Ok);
    suspend_cost = probe.gt.regs.accesses().size();
    CHECK(probe.s0ix.resume(false) == MemStatus::Ok);
    resume_cost = probe.gt.regs.accesses().size() - suspend_cost;
  }
  CHECK(resume_cost > doc::kS0ixRegisterCount);
  for (size_t k = 0; k <= resume_cost; ++k) {
    Soc soc;
    drivertest::FailingGen7Mmio failing(soc.gt.regs, static_cast<uint32_t>(suspend_cost + k));
    IntelGen7S0ix s0ix(failing, soc.time, soc.v);
    CHECK(s0ix.suspend() == MemStatus::Ok);
    const MemStatus s = s0ix.resume(false);
    if (k < resume_cost) CHECK(s == MemStatus::NoWake && s0ix.saved());
    else CHECK(s == MemStatus::Ok && !s0ix.saved());
  }
}

}  // namespace

int main() {
  test_table();
  test_suspend_resume();
  test_suspend_failures();
  test_resume_failures();
  if (g_failed) {
    printf("IntelGen7S0ixTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7S0ixTest: all passed\n");
  return 0;
}
