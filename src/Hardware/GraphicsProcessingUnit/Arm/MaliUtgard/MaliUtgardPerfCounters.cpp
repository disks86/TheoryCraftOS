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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

namespace {

template <uint32_t N>
bool in_table(const counters::Event (&table)[N], uint16_t event) {
  for (const counters::Event& e : table)
    if (e.number == event) return true;
  return false;
}

bool l2_event_valid(uint16_t event) {
  for (const counters::Event& e : counters::kL2Events)
    if (e.number == event) return true;
  // A port event: the base plus the port offset (Counters.md).
  for (const counters::PortEvent& e : counters::kL2PortEvents) {
    if (e.master && event == e.base + counters::kL2PortMaster) return true;
    if (event == e.base + counters::kL2PortAllSlaves) return true;
    for (uint32_t port = 0; port < counters::kL2SlavePorts; ++port)
      if (event == e.base + counters::l2_port_slave(port)) return true;
  }
  return false;
}

}  // namespace

bool counter_event_valid(CounterUnit unit, uint16_t event) {
  if (event == kCounterOff) return true;
  if (event > 0xFF) [[unlikely]] return false;
  switch (unit) {
    case CounterUnit::Gp: return in_table(counters::kGpEvents, event);
    case CounterUnit::Pp: return in_table(counters::kPpEvents, event);
    case CounterUnit::L2: return l2_event_valid(event);
  }
  return false;
}

bool counter_selection_valid(const CounterSelection& selection) {
  bool ok = true;
  for (uint32_t n = 0; n < 2; ++n) {
    ok &= counter_event_valid(CounterUnit::Gp, selection.gp.event[n]);
    ok &= counter_event_valid(CounterUnit::Pp, selection.pp.event[n]);
    ok &= counter_event_valid(CounterUnit::L2, selection.l2.event[n]);
  }
  return ok;
}

// --- GP and PP (5.1, 5.2).

uint32_t MaliUtgardProcessorCounters::enable_register(uint32_t n) const {
  if (kind_ == CounterUnit::Gp) return n == 0 ? reg::kGpPerfCnt0Enable : reg::kGpPerfCnt1Enable;
  return n == 0 ? reg::kPpPerfCnt0Enable : reg::kPpPerfCnt1Enable;
}
uint32_t MaliUtgardProcessorCounters::source_register(uint32_t n) const {
  if (kind_ == CounterUnit::Gp) return n == 0 ? reg::kGpPerfCnt0Src : reg::kGpPerfCnt1Src;
  return n == 0 ? reg::kPpPerfCnt0Src : reg::kPpPerfCnt1Src;
}
uint32_t MaliUtgardProcessorCounters::value_register(uint32_t n) const {
  if (kind_ == CounterUnit::Gp) return n == 0 ? reg::kGpPerfCnt0Value : reg::kGpPerfCnt1Value;
  return n == 0 ? reg::kPpPerfCnt0Value : reg::kPpPerfCnt1Value;
}

void MaliUtgardProcessorCounters::program(const CounterPair& pair) {
  for (uint32_t n = 0; n < 2; ++n) {
    if (pair.event[n] == kCounterOff) {
      unit_.write32(enable_register(n), 0);
      continue;
    }
    // 5.1: the event first, then the enable.
    unit_.write32(source_register(n), pair.event[n]);
    unit_.write32(enable_register(n), 1);
  }
}

void MaliUtgardProcessorCounters::read(const CounterPair& pair, uint32_t out[2]) {
  for (uint32_t n = 0; n < 2; ++n) out[n] = pair.event[n] == kCounterOff ? 0 : unit_.read32(value_register(n));
}

void MaliUtgardProcessorCounters::switch_off(const CounterPair& pair) {
  for (uint32_t n = 0; n < 2; ++n)
    if (pair.event[n] != kCounterOff) unit_.write32(enable_register(n), 0);
}

// --- L2 (5.4).

void MaliUtgardL2Counters::program(const CounterPair& pair) {
  static constexpr uint32_t kSource[2] = {reg::kL2PerfcntSrc0, reg::kL2PerfcntSrc1};
  static constexpr uint32_t kValue[2] = {reg::kL2PerfcntVal0, reg::kL2PerfcntVal1};
  for (uint32_t n = 0; n < 2; ++n) {
    l2_.write32(kSource[n], pair.event[n] == kCounterOff ? 0u : pair.event[n]);
    l2_.write32(kValue[n], 0);
  }
}

void MaliUtgardL2Counters::take(const CounterPair& pair, uint32_t out[2]) {
  static constexpr uint32_t kValue[2] = {reg::kL2PerfcntVal0, reg::kL2PerfcntVal1};
  for (uint32_t n = 0; n < 2; ++n) {
    out[n] = 0;
    if (pair.event[n] == kCounterOff) continue;
    out[n] = l2_.read32(kValue[n]);
    l2_.write32(kValue[n], 0);
  }
}

}  // namespace hardware::mali_utgard
