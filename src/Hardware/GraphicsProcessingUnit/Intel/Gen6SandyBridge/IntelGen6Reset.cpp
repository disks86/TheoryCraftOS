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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Reset.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr Engine kEngines[kEngineCount] = {Engine::Render, Engine::Video, Engine::Blitter};
constexpr uint32_t kFaultRegisters[kEngineCount] = {reg::kRcsFaultReg, reg::kVcsFaultReg, reg::kBcsFaultReg};

constexpr bool selected(uint8_t mask, Engine engine) { return ((mask >> static_cast<uint32_t>(engine)) & 1u) != 0; }

// One register into `*value`; false when the access could not be made.
bool rd(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t* value) { return uncore.read32(offset, value); }

}  // namespace

uint32_t fault_register(Engine engine) { return kFaultRegisters[static_cast<uint32_t>(engine) % kEngineCount]; }

MemStatus capture_errors(intel_mem::IntelMemUncore& uncore, uint8_t engine_mask, ErrorRecord* record) {
  *record = ErrorRecord{};
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  record->time_us = uncore.time().now_us();
  bool ok = rd(uncore, reg::kEir, &record->eir);
  if (ok && record->eir == kAllOnes) [[unlikely]] return MemStatus::Dead;
  ok = ok && rd(uncore, reg::kEmr, &record->emr) && rd(uncore, reg::kEsr, &record->esr);
  ok = ok && rd(uncore, reg::kErrorGen6, &record->error_gen6) && rd(uncore, reg::kPgtblEr, &record->pgtbl_er);
  ok = ok && rd(uncore, reg::kInstdone1, &record->instdone1) && rd(uncore, reg::kRcsBase + reg::kCcid, &record->ccid);
  for (Engine engine : kEngines) {
    if (!ok) break;
    if (!selected(engine_mask, engine)) continue;
    const uint32_t base = engine_base(engine);
    EngineErrorState& e = record->engines[static_cast<uint32_t>(engine)];
    ok = rd(uncore, base + reg::kRingIpeir, &e.ipeir) && rd(uncore, base + reg::kRingIpehr, &e.ipehr) &&
         rd(uncore, base + reg::kRingInstdone, &e.instdone) && rd(uncore, base + reg::kRingActhd, &e.acthd) &&
         rd(uncore, base + reg::kRingHead, &e.head) && rd(uncore, base + reg::kRingTail, &e.tail) &&
         rd(uncore, base + reg::kRingCtl, &e.ctl) && rd(uncore, base + reg::kRingStart, &e.start) &&
         rd(uncore, base + reg::kRingBbaddr, &e.bbaddr) && rd(uncore, base + reg::kRingBbstate, &e.bbstate) &&
         rd(uncore, base + reg::kRingEir, &e.eir) && rd(uncore, base + reg::kRingEsr, &e.esr) &&
         rd(uncore, fault_register(engine), &e.fault);
    e.captured = ok;
  }
  if (!ok) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus clear_error_state(intel_mem::IntelMemUncore& uncore, uint8_t engine_mask, ClearReport* report) {
  *report = ClearReport{};
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  if (!uncore.write32(reg::kPgtblEr, 0) || !uncore.write32(reg::kIpeirI965, 0)) [[unlikely]] return MemStatus::NoWake;
  // EIR: the step writes 0; section 5.2 makes the register write-one-to-clear, so the bits still latched are written back as well before
  // the check (status file, "EIR clearing").
  uint32_t value = 0;
  if (!uncore.write32(reg::kEir, 0) || !uncore.read32(reg::kEir, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (value != 0) {
    if (!uncore.write32(reg::kEir, value) || !uncore.read32(reg::kEir, &value)) [[unlikely]] return MemStatus::NoWake;
  }
  if (value != 0) {
    uint32_t emr = 0;
    if (!uncore.read32(reg::kEmr, &emr) || !uncore.write32(reg::kEmr, emr | value) || !uncore.write32(reg::kGen2Iir, kGen2IirMasterError))
        [[unlikely]] {
      return MemStatus::NoWake;
    }
    report->stuck_eir = value;
  }
  for (Engine engine : kEngines) {
    if (!selected(engine_mask, engine)) continue;
    const uint32_t offset = fault_register(engine);
    uint32_t fault = 0;
    if (!uncore.read32(offset, &fault)) [[unlikely]] return MemStatus::NoWake;
    if (fault == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (!uncore.write32(offset, fault & ~1u) || !uncore.read32(offset, &fault)) [[unlikely]] return MemStatus::NoWake;
    if ((fault & 1u) != 0) report->stuck_faults = static_cast<uint8_t>(report->stuck_faults | (1u << static_cast<uint32_t>(engine)));
  }
  return MemStatus::Ok;
}

// Step 4: GDRST = 1, bit 0 polled for 2 ms, twice (the second request serialises with the first).
MemStatus IntelGen6Reset::request_and_wait() {
  driver::ITimeSource& time = uncore_.time();
  for (uint32_t round = 0; round < 2; ++round) {
    uncore_.raw_write32(reg::kGen6Gdrst, kGdrstFull);   // raw: GDRST is outside the FIFO check (5.4)
    uint32_t last = 0;
    const bool done = driver::IRegisterSpace::poll(time, kGdrstTimeoutUs, kGdrstPollUs, [&] {
      last = uncore_.raw_read32(reg::kGen6Gdrst);
      return last == kAllOnes || (last & kGdrstFull) == 0;
    });
    if (last == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if (!done) [[unlikely]] return MemStatus::Timeout;
  }
  return MemStatus::Ok;
}

// Steps 3 to 5: forcewake held for the request, the waits and the 50 us settle; released at the end of the scope.
MemStatus IntelGen6Reset::attempt() {
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus status = request_and_wait();
  if (status == MemStatus::Ok) uncore_.time().delay_us(kSettleUs);
  return status;
}

MemStatus IntelGen6Reset::reset(uint8_t engine_mask, ResetReport* report) {
  ResetReport local;
  ResetReport* r = report ? report : &local;
  *r = ResetReport{};
  // Step 2: every engine stopped; one that does not stop is reported and the reset goes on.
  for (Engine engine : kEngines) {
    if (!selected(engine_mask, engine)) continue;
    const MemStatus stopped = engines_.stop(engine, &r->stops[static_cast<uint32_t>(engine)]);
    if (stopped == MemStatus::Dead) [[unlikely]] return MemStatus::Dead;
    if (stopped != MemStatus::Ok) r->stop_failed = static_cast<uint8_t>(r->stop_failed | (1u << static_cast<uint32_t>(engine)));
  }
  // Steps 3 to 5, up to three times.
  MemStatus status = MemStatus::Timeout;
  for (uint32_t i = 0; i < kAttempts; ++i) {
    ++r->attempts;
    status = attempt();
    if (status != MemStatus::Timeout) break;
  }
  if (status == MemStatus::Timeout) [[unlikely]] {
    r->wedged = true;
    return status;
  }
  if (status != MemStatus::Ok) [[unlikely]] return status;
  // Step 6: forcewake bookkeeping (the request register cleared, counts forgotten), GTFIFODBG cleared.
  const intel_mem::ForcewakeStatus fw = uncore_.forcewake().reset();
  if (fw == intel_mem::ForcewakeStatus::Dead) [[unlikely]] return MemStatus::Dead;
  if (fw != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  if (!uncore_.start()) [[unlikely]] return MemStatus::Dead;
  // Step 7.
  return clear_error_state(uncore_, engine_mask, &r->cleared);
}

}  // namespace hardware::intel_gen6
