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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;

intel_mem::IntelMemForcewake::Config forcewake_config(const IclDevice& device, const IclTopology* topology) {
  intel_mem::IntelMemForcewake::Config c;
  c.device = device.mem;
  c.media_gt = false;
  c.engines = topology ? media_engines(*topology) : intel_mem::MediaEngineMask{0, 0};
  return c;
}

MemStatus boot_topology(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const IclDevice& device, IclFuses* fuses, IclTopology* topology) {
  if (!device.valid()) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemForcewake fw(bar0, time, forcewake_config(device, nullptr));
  const intel_mem::ForcewakeStatus reset = fw.reset();
  if (reset == intel_mem::ForcewakeStatus::Dead) [[unlikely]] return MemStatus::Dead;
  if (reset != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  intel_mem::IntelMemUncore uncore(bar0, time, fw, device.mem);
  if (!uncore.start()) [[unlikely]] return MemStatus::Dead;
  // The fuses sit in the GT well (0x8D00-0x94CF). Held here, so that put_now() lets it sleep before this object goes away.
  const intel_mem::DomainMask gt = intel_mem::domain_bit(intel_mem::Domain::Gt);
  const intel_mem::ForcewakeStatus wake = fw.get(gt);
  if (wake == intel_mem::ForcewakeStatus::Dead) [[unlikely]] return MemStatus::Dead;
  if (wake != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return MemStatus::NoWake;
  IclFuses read;
  const MemStatus s = read_fuses(uncore, &read);
  fw.put_now(gt);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  IclTopology decoded;
  const MemStatus d = decode_topology(device.platform(), read, &decoded);
  if (d != MemStatus::Ok) [[unlikely]] return d;
  *fuses = read;
  *topology = decoded;
  return MemStatus::Ok;
}

MemStatus measure_clocks(intel_mem::IntelMemUncore& uncore, IclClocks* out) {
  IclClocks c;
  MemStatus s = intel_mem::IntelMemClock::read(uncore, &c.timestamp);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = intel_mem::IntelMemClock::read_context(uncore, &c.context);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!c.timestamp.valid() || !c.context.valid()) [[unlikely]] return MemStatus::Invalid;
  *out = c;
  return MemStatus::Ok;
}

uint64_t context_tick_ns(const IclClocks& clocks) {
  return clocks.context.valid() ? 1'000'000'000'000ull / clocks.context.millihertz : 0;
}

namespace {
intel_mem::Rc6Config rc6_config(const IclTopology& topology) {
  intel_mem::Rc6Config c;
  c.engines = engine_set(topology);
  // intel_mem derives PG_ENABLE from the video engines (HCP and MFX gating per VDBOX), which 15.1 step 8 keeps out of Gen11 (0x7 only).
  // It gets no video engines; enable_rc6() writes their RING_MAX_IDLE itself.
  c.engines.video = 0;
  return c;
}
intel_mem::RpsConfig rps_config(const IclClocks& clocks) {
  intel_mem::RpsConfig c;
  c.clock = clocks.timestamp;   // 15.2 step 2: the frequency of 7.2 steps 1-2
  c.up_percent = 95;
  c.down_percent = 85;
  c.guc_submission = false;
  c.idle_at_efficient = false;
  return c;
}
}  // namespace

IntelIclPower::IntelIclPower(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, intel_mem::IntelMemInterrupts* interrupts,
                             const IclTopology& topology, const IclClocks& clocks)
    : uncore_(uncore), clocks_(clocks), video_engines_(topology.engines & (engine_bit(IclEngine::Vcs0) | engine_bit(IclEngine::Vcs2))),
      rc6_(uncore, pcode, rc6_config(topology)), rps_(uncore, pcode, interrupts, rps_config(clocks)) {}

MemStatus IntelIclPower::enable_rc6() {
  // Step 1 before step 4's GuC register, so that RC6 is off while anything changes; intel_mem's sequence then repeats step 1.
  if (!uncore_.write32(intel_mem::IntelMemRc6::kRcControl, 0)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore_.write32(kGucMaxIdleCount, kMaxIdleCount)) [[unlikely]] return MemStatus::NoWake;
  // Step 4 for the video engines (intel_mem writes the other classes in its sequence), while RC6 is still off.
  static constexpr IclEngine kVideo[] = {IclEngine::Vcs0, IclEngine::Vcs2};
  for (IclEngine e : kVideo) {
    if ((video_engines_ & engine_bit(e)) == 0) continue;
    if (!uncore_.write32(engine_info(e).base + intel_mem::reg::kRingMaxIdleEngine, kMaxIdleCount)) [[unlikely]] return MemStatus::NoWake;
  }
  const MemStatus s = rc6_.enable();
  rc6_on_ = s == MemStatus::Ok;
  return s;
}

MemStatus IntelIclPower::disable_rc6() {
  const MemStatus s = rc6_.disable();
  if (s == MemStatus::Ok) rc6_on_ = false;
  return s;
}

MemStatus IntelIclPower::park() { return rc6_.force(intel_mem::Rc6ForcedState::Rc6); }

MemStatus IntelIclPower::rc6_residency_us(uint64_t* us) {
  uint64_t ns = 0;
  const MemStatus s = rc6_.residency_ns(intel_mem::Rc6Counter::Rc6, &ns);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *us = ns / 1000;
  return MemStatus::Ok;
}

MemStatus IntelIclPower::check_rc6_residency(uint64_t wait_us, bool* advanced) {
  uint64_t first = 0, second = 0;
  MemStatus s = rc6_.read_counter(intel_mem::Rc6Counter::Rc6, &first);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uncore_.time().delay_us(wait_us);
  s = rc6_.read_counter(intel_mem::Rc6Counter::Rc6, &second);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *advanced = second != first;
  return MemStatus::Ok;
}

uint32_t IntelIclPower::pmintrmsk_policy() {
  const intel_mem::IntelMemRpsGovernor& g = rps_.governor();
  uint32_t mask = 0xFFFFFFFFu;
  if (g.current() < g.soft_max()) mask &= ~uint32_t{intel_mem::kPmUpThreshold};
  if (g.current() > g.soft_min()) mask &= ~uint32_t{intel_mem::kPmDownThreshold};
  return mask;
}

MemStatus IntelIclPower::write_pmintrmsk(uint32_t value) {
  return uncore_.write32(intel_mem::IntelMemRps::kPmIntrMsk, value) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelIclPower::enable_rps() {
  MemStatus s = rps_.read_limits();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = rps_.enable();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  rps_on_ = true;
  // 15.2 step 5: intel_mem unmasks both threshold events; Gen11 unmasks each only while the request can still move that way.
  s = write_pmintrmsk(pmintrmsk_policy());
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)rps_.disable();
    rps_on_ = false;
    return s;
  }
  s = rps_.program_ring_frequencies(0);   // Gen9 and later: the IA ratio is left 0 for the CPU frequency driver
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)rps_.disable();
    rps_on_ = false;
    return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclPower::disable_rps() {
  const MemStatus s = rps_.disable();
  if (s == MemStatus::Ok) rps_on_ = false;
  return s;
}

MemStatus IntelIclPower::on_pm_events(uint16_t events) {
  if (!rps_on_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = rps_.on_events(events);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return write_pmintrmsk(pmintrmsk_policy());   // step 6: reprogrammed after each change
}

MemStatus IntelIclPower::idle() {
  if (!rps_on_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = rps_.idle();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return write_pmintrmsk(0xFFFFFFFFu);   // 15.2 end: idle at the minimum with the events masked
}

MemStatus IntelIclPower::busy() {
  if (!rps_on_) [[unlikely]] return MemStatus::NotReady;
  return write_pmintrmsk(pmintrmsk_policy());
}

MemStatus IntelIclPower::boost() {
  if (!rps_on_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = rps_.boost();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return write_pmintrmsk(pmintrmsk_policy());
}

}  // namespace hardware::intel_icl
