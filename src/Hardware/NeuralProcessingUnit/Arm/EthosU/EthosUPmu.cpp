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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUPmu.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosURegisters.hpp"

namespace hardware::ethos_u {

namespace {

namespace r = reg::u65;
// The block has the same layout on every device; only its base differs (5.3).
static_assert(reg::u85::kPmcr == r::kPmcr + 0x1000 && reg::u85::kPmevcntr == r::kPmevcntr + 0x1000 && reg::u85::kPmevtyper == r::kPmevtyper + 0x1000);
static_assert(reg::u85::kPmccntr == r::kPmccntr + 0x1000 && reg::u85::kPmccntrCfg == r::kPmccntrCfg + 0x1000);
static_assert(reg::u55::kPmcr == r::kPmcr && reg::u55::kPmevcntr == r::kPmevcntr && reg::u55::kPmccntr == r::kPmccntr);

constexpr uint32_t kCntEn = 1u << r::kPmcr_CntEn.shift;
constexpr uint32_t kEventCntRst = 1u << r::kPmcr_EventCntRst.shift;
constexpr uint32_t kCycleCntRst = 1u << r::kPmcr_CycleCntRst.shift;
constexpr uint32_t kCycleCounterBit = 1u << 31;   // PMCNTENSET/CLR bit 31
constexpr uint32_t kHighMask = 0xFFFF;            // PMCCNTR_HI holds bits 47:32 in 15:0
constexpr uint64_t kEventWrap = uint64_t{1} << 32;   // the event counters are 32 bits
constexpr uint64_t kCycleWrap = uint64_t{1} << 48;   // the cycle counter 48 (5.3)

bool in_bitmap(const uint32_t* words, uint32_t last, uint16_t event) {
  if (event > last) return false;
  return (words[event / 32] >> (event % 32)) & 1u;
}

}  // namespace

void EthosUPmu::attach(driver::IRegisterSpace& registers, const Identity& identity, uint32_t counters) {
  registers_ = &registers;
  product_ = identity.product;
  base_ = identity.pmu_base();
  counters_ = counters > kMaxPmuCounters ? kMaxPmuCounters : counters;
}

bool EthosUPmu::event_defined(uint16_t event) const {
  // The U55 list is the U65 list (EthosU.U55.md section 8).
  if (product_ == Product::U85) return in_bitmap(reg::kU85Events, reg::kU85EventLast, event);
  return in_bitmap(reg::kU65Events, reg::kU65EventLast, event);
}

uint32_t EthosUPmu::enable_mask() const { return kCycleCounterBit | ((1u << set_.count) - 1u); }

PmuError EthosUPmu::configure(const PmuCounterSet& set) {
  if (!registers_) [[unlikely]] return PmuError::NotAttached;
  if (set.count > counters_) [[unlikely]] return PmuError::TooManyCounters;
  for (uint32_t i = 0; i < set.count; ++i) {
    if (!event_defined(set.events[i])) [[unlikely]] return PmuError::UnknownEvent;
  }
  set_ = set;
  for (uint64_t& total : totals_) total = 0;
  cycles_ = 0;
  overflows_ = 0;
  return PmuError::None;
}

void EthosUPmu::start() {
  if (!registers_) [[unlikely]] return;
  driver::IRegisterSpace& regs = *registers_;
  regs.write32(offset(r::kPmcr), kCntEn);
  regs.write32(offset(r::kPmccntrCfg), kPmuCycleConfig);
  for (uint32_t i = 0; i < set_.count; ++i) regs.write32(offset(r::kPmevtyper) + 4 * i, r::kPmevtyper_EvType.place(set_.events[i]));
  regs.write32(offset(r::kPmcntenset), enable_mask());
  // P3: stale overflow flags cleared, and an overflow interrupt for every counter of the set (5.3 PMINTSET), so that a counter that wraps is folded into
  // the totals (collect() from the interrupt's thread half) before it can wrap a second time.
  regs.write32(offset(r::kPmovsclr), enable_mask());
  regs.write32(offset(r::kPmintset), enable_mask());
  regs.write32(offset(r::kPmcr), kCntEn | kEventCntRst | kCycleCntRst);
  active_ = true;
}

uint64_t EthosUPmu::read_cycles() {
  driver::IRegisterSpace& regs = *registers_;
  const uint32_t lo_at = offset(r::kPmccntr), hi_at = lo_at + 4;
  uint32_t high = regs.read32(hi_at) & kHighMask;
  uint32_t low = regs.read32(lo_at);
  const uint32_t again = regs.read32(hi_at) & kHighMask;
  if (again != high) {   // the low half wrapped between the reads: read it again under the new high half
    high = again;
    low = regs.read32(lo_at);
  }
  return (uint64_t{high} << 32) | low;
}

static uint64_t fold_overflow(uint64_t value, uint64_t wrap, bool before, bool after) {
  // `before`: the counter had wrapped when its value was read, so the value counts from the wrap. `after` only: it wrapped between the read and the
  // second look at the flags, so it reached the wrap (the few events after it are lost with the reset that follows, as any after the read are).
  if (before) return wrap + value;
  return after ? wrap : value;
}

void EthosUPmu::collect() {
  if (!registers_ || !active_) return;
  driver::IRegisterSpace& regs = *registers_;
  const uint32_t mask = enable_mask();
  const uint32_t before = regs.read32(offset(r::kPmovsset)) & mask;
  uint32_t values[kMaxPmuCounters] = {};
  for (uint32_t i = 0; i < set_.count; ++i) values[i] = regs.read32(offset(r::kPmevcntr) + 4 * i);
  const uint64_t cycles = read_cycles();
  const uint32_t after = regs.read32(offset(r::kPmovsset)) & mask;
  regs.write32(offset(r::kPmcr), kCntEn | kEventCntRst | kCycleCntRst);
  if (after != 0) regs.write32(offset(r::kPmovsclr), after);
  for (uint32_t i = 0; i < set_.count; ++i) {
    totals_[i] += fold_overflow(values[i], kEventWrap, (before >> i) & 1u, (after >> i) & 1u);
  }
  cycles_ += fold_overflow(cycles, kCycleWrap, before & kCycleCounterBit, after & kCycleCounterBit);
  overflows_ += static_cast<uint32_t>(__builtin_popcount(after));
}

void EthosUPmu::stop() {
  if (!registers_ || !active_) return;
  collect();
  registers_->write32(offset(r::kPmcntenclr), enable_mask());
  registers_->write32(offset(r::kPmintclr), enable_mask());
  registers_->write32(offset(r::kPmcr), 0);
  active_ = false;
}

void EthosUPmu::restore() {
  if (active_) start();
}

}  // namespace hardware::ethos_u
