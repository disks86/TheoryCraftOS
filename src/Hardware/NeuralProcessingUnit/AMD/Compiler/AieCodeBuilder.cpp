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

#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieCodeBuilder.hpp"
#include "ObjectContainer/Array.hpp"

namespace hardware::aie {

namespace {
constexpr uint32_t kNone = ~0u;

constexpr uint32_t larger(uint32_t a, uint32_t b) { return a > b ? a : b; }
// `later` must start at least this many cycles after `earlier` for a write in cycle `w` to be seen by a read in cycle `r`, or the other orders below.
constexpr uint32_t apart(int32_t cycles) { return cycles > 0 ? static_cast<uint32_t>(cycles) : 0; }

// The smallest distance between the starts of two instructions of which `second` comes later in program order.
uint32_t distance(const Instruction& first, const Instruction& second) {
  const Accesses a = accesses_of(first), b = accesses_of(second);
  uint32_t least = 0;
  for (uint32_t i = 0; i < a.write_count; ++i) {
    for (uint32_t k = 0; k < b.read_count; ++k)
      if (a.writes[i].reg == b.reads[k].reg) least = larger(least, apart(int32_t{a.writes[i].cycle} - b.reads[k].cycle + 1));
    for (uint32_t k = 0; k < b.write_count; ++k)
      if (a.writes[i].reg == b.writes[k].reg) least = larger(least, apart(int32_t{a.writes[i].cycle} - b.writes[k].cycle + 1));
  }
  for (uint32_t i = 0; i < a.read_count; ++i)
    for (uint32_t k = 0; k < b.write_count; ++k)
      if (a.reads[i].reg == b.writes[k].reg) least = larger(least, apart(int32_t{a.reads[i].cycle} - b.writes[k].cycle));
  const bool memory_a = is_load(first.op) || is_store(first.op), memory_b = is_load(second.op) || is_store(second.op);
  if ((is_lock(first.op) && (memory_b || is_lock(second.op))) || (memory_a && is_lock(second.op))) least = larger(least, CodeBuilder::kLockDistance);
  return least;
}

// Cycles until everything an instruction does is done and visible to whatever starts then.
uint32_t settles_after(const Instruction& i) {
  const Accesses a = accesses_of(i);
  uint32_t cycles = 1;
  for (uint32_t k = 0; k < a.write_count; ++k) cycles = larger(cycles, a.writes[k].cycle);
  return is_store(i.op) || is_load(i.op) || is_lock(i.op) ? larger(cycles, CodeBuilder::kLockDistance) : cycles;
}
}  // namespace

bool loop_schedule_valid(ArrayView<const Instruction> body, uint32_t interval, ArrayView<const uint32_t> start) {
  if (interval == 0 || start.size() != body.size()) return false;
  for (uint64_t i = 0; i < body.size(); ++i) {
    for (uint64_t k = i + 1; k < body.size(); ++k) {
      if (start[i] % interval != start[k] % interval) continue;
      Bundle b;
      if (!b.place(body[i]) || !b.place(body[k])) return false;
    }
  }
  for (uint32_t reg = 0; reg < kRegisterCount; ++reg) {
    // The writes of one iteration must land in program order, and all of them before the first of the next iteration.
    uint32_t first_write = kNone, last_write = kNone;
    for (uint64_t i = 0; i < body.size(); ++i) {
      const Accesses a = accesses_of(body[i]);
      for (uint32_t k = 0; k < a.write_count; ++k) {
        if (a.writes[k].reg != reg) continue;
        const uint32_t at = start[i] + a.writes[k].cycle;
        if (last_write != kNone && at <= last_write) return false;
        first_write = first_write == kNone ? at : first_write;
        last_write = at;
      }
    }
    if (first_write == kNone) continue;  // never written: any read is right
    if (last_write >= first_write + interval) return false;
    // A read must come after the write before it in program order (perhaps the last one of the iteration before) and not after the next one.
    uint32_t previous = kNone;
    for (uint64_t i = 0; i < body.size(); ++i) {
      const Accesses a = accesses_of(body[i]);
      uint32_t next = first_write + interval, own = kNone;
      for (uint64_t later = i; later < body.size() && next == first_write + interval; ++later) {
        const Accesses w = accesses_of(body[later]);
        for (uint32_t k = 0; k < w.write_count; ++k)
          if (w.writes[k].reg == reg) next = start[later] + w.writes[k].cycle;
      }
      for (uint32_t k = 0; k < a.read_count; ++k) {
        if (a.reads[k].reg != reg) continue;
        const uint32_t at = start[i] + a.reads[k].cycle;
        if (at > next) return false;
        if (previous == kNone ? at + interval <= last_write : at <= previous) return false;
      }
      for (uint32_t k = 0; k < a.write_count; ++k)
        if (a.writes[k].reg == reg) own = start[i] + a.writes[k].cycle;
      previous = own != kNone ? own : previous;
    }
  }
  return true;
}

bool schedule_loop(ArrayView<const Instruction> body, uint32_t interval, ArrayView<uint32_t> start) {
  if (interval == 0 || interval > CodeBuilder::kMostInBlock || start.size() != body.size()) return false;
  Bundle table[CodeBuilder::kMostInBlock];  // what each cycle of the interval holds, from whichever iteration
  for (uint64_t i = 0; i < body.size(); ++i) {
    uint32_t at = 0;
    for (uint64_t k = 0; k < i; ++k) at = larger(at, start[k] + distance(body[k], body[i]));
    uint32_t tries = 0;
    while (tries < interval && !table[at % interval].place(body[i])) ++at, ++tries;
    if (tries == interval) return false;
    start[i] = at;
  }
  return loop_schedule_valid(body, interval, start);
}

void CodeBuilder::put(const Bundle& bundle) {
  const Optional<EncodedBundle> e = encode(bundle);
  if (!e || !code_.put32(static_cast<uint32_t>(e->low)) || !code_.put32(static_cast<uint32_t>(e->low >> 32)) || !code_.put32(static_cast<uint32_t>(e->high)) ||
      !code_.put32(static_cast<uint32_t>(e->high >> 32))) [[unlikely]]
    fail();
}

void CodeBuilder::add(const Instruction& i) {
  if (!ok_) return;
  if (is_jump(i.op) || !encodable(i)) [[unlikely]] return fail();
  if (block_.count() == kMostInBlock) flush();
  if (!block_.push_back(i)) [[unlikely]] fail();
}

void CodeBuilder::flush() {
  if (!ok_ || block_.count() == 0) return;
  // Every instruction goes to the first bundle with a free place that is far enough from all before it in program order. At worst each waits for the one
  // before it, so this many bundles are always enough.
  constexpr uint32_t kMostBundles = kMostInBlock * (kLockDistance + 1);
  Array<uint32_t, kMostInBlock> start;
  List<Bundle> bundles(allocator_);
  uint32_t length = 0;
  for (uint64_t i = 0; i < block_.count(); ++i) {
    uint32_t at = 0;
    for (uint64_t k = 0; k < i; ++k) at = larger(at, start[k] + distance(block_[k], block_[i]));
    for (;; ++at) {
      if (at >= kMostBundles) [[unlikely]] return fail();
      while (bundles.count() <= at)
        if (!bundles.push_back(Bundle())) [[unlikely]] return fail();
      if (bundles[at].place(block_[i])) break;
    }
    start[i] = at;
    length = larger(length, at + settles_after(block_[i]));
  }
  for (uint32_t t = 0; t < length; ++t) put(t < bundles.count() ? bundles[t] : Bundle());
  block_.clear();
}

uint32_t CodeBuilder::here() {
  flush();
  return static_cast<uint32_t>(code_.size());
}

void CodeBuilder::loop(uint32_t iterations, ArrayView<const Instruction> body, ArrayView<const Instruction> first, Register zero) {
  flush();
  if (!ok_) return;
  if (body.empty() || body.size() > kMostInBlock || (!first.empty() && first.size() != body.size())) [[unlikely]] return fail();
  for (uint64_t i = 0; i < body.size(); ++i)
    if (is_lock(body[i].op) || is_jump(body[i].op) || !encodable(body[i]) || (!first.empty() && (!encodable(first[i]) || slot_of(first[i].op) != slot_of(body[i].op)))) [[unlikely]]
      return fail();
  Array<uint32_t, kMostInBlock> starts;
  const ArrayView<uint32_t> start = starts.view().first(body.size());
  uint32_t interval = 1;
  while (interval <= kMostInBlock && !schedule_loop(body, interval, start)) ++interval;
  if (interval > kMostInBlock) [[unlikely]] return fail();
  last_interval_ = interval;
  uint32_t last_start = 0, settled = 0;
  for (uint64_t i = 0; i < body.size(); ++i) {
    last_start = larger(last_start, start[i]);
    settled = larger(settled, start[i] + settles_after(body[i]));
  }
  // Iteration n starts at n * interval. From iteration stages - 1 on until no new one starts, every stretch of `interval` bundles is the same: those are the
  // hardware loop. What comes before and after is written out. With a special first iteration, all of it has to be in the part before.
  const uint32_t stages = last_start / interval + 1, before = first.empty() ? stages - 1 : stages;
  if (iterations <= before || iterations - before > 127) [[unlikely]] return fail();
  const auto bundle_at = [&](uint32_t time, bool steady) {
    Bundle b;
    for (uint64_t i = 0; i < body.size(); ++i) {
      if (time < start[i] || (time - start[i]) % interval != 0) continue;
      const uint32_t n = (time - start[i]) / interval;
      if (!steady && n >= iterations) continue;
      if (!b.place(n == 0 && !first.empty() ? first[i] : body[i])) [[unlikely]] fail();
    }
    return b;
  };
  // The loop registers are set in the bundles before the loop, which have the place (a body has no scalar work); empty bundles go in front when the loop
  // would come too soon after.
  constexpr uint32_t kSetup = 3;
  const uint32_t prologue = before * interval;
  const uint32_t distance_to_end = prologue + interval - 1;  // from the first bundle to the last one of the loop
  const uint32_t needed = kSetup - 1 + kLoopSetupDistance;
  const uint32_t wait = larger(distance_to_end < needed ? needed - distance_to_end : 0, prologue < kSetup ? kSetup - prologue : 0);
  const uint32_t loop_start = static_cast<uint32_t>(code_.size()) + (wait + prologue) * kBundleBytes;
  const Instruction setup[kSetup] = {
      {Op::AddImmediateTo, kLoopCount, zero, kNoRegister, kNoRegister, 0, static_cast<int32_t>(iterations - before)},
      {Op::MoveImmediate, kLoopStart, kNoRegister, kNoRegister, kNoRegister, 0, static_cast<int32_t>(loop_start)},
      {Op::MoveImmediate, kLoopEnd, kNoRegister, kNoRegister, kNoRegister, 0, static_cast<int32_t>(loop_start + (interval - 1) * kBundleBytes)}};
  for (uint32_t t = 0; t < wait + prologue; ++t) {
    Bundle b = t < wait ? Bundle() : bundle_at(t - wait, false);
    if (t < kSetup && !b.place(setup[t])) [[unlikely]] return fail();
    put(b);
  }
  for (uint32_t t = 0; t < interval; ++t) put(bundle_at(prologue + t, true));
  const uint32_t end = (iterations - 1) * interval + settled;
  for (uint32_t t = iterations * interval; t < end; ++t) put(bundle_at(t, false));
}

void CodeBuilder::jump_with(const Instruction& i) {
  flush();
  if (!ok_) return;
  Bundle b;
  if (static_cast<uint32_t>(i.imm) >= code_.size() || !b.place(i)) [[unlikely]] return fail();
  put(b);
  for (uint32_t k = 0; k < kDelaySlots; ++k) put(Bundle());
}

void CodeBuilder::jump(uint32_t target) { jump_with({Op::Jump, kNoRegister, kNoRegister, kNoRegister, kNoRegister, 0, static_cast<int32_t>(target)}); }

void CodeBuilder::jump_if_not_zero(Register value, uint32_t target) {
  jump_with({Op::JumpIfNotZero, kNoRegister, value, kNoRegister, kNoRegister, 0, static_cast<int32_t>(target)});
}

}  // namespace hardware::aie
