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

// Host tests only: a register model, the stand-in for a device behind driver::IRegisterSpace. A test describes how each register behaves (plain storage,
// read-only bits, write-one-to-clear, bits that clear themselves, clear-on-read, a scripted list of values, or a function), runs the driver's sequence
// against it and then asserts what was written and in which order. Unit agents build their device models on it: derive or compose, and put behaviour that
// spans registers (a command register that changes a status register) into on_write hooks.
//
//   drivertest::EventLog log;
//   drivertest::RegisterModel pc("pc", 0x1000, &log);
//   pc.define(0x24).write_one_to_clear(0x1FFFF).clears(0x28);       // INTERRUPT_CLEAR clears bits of INTERRUPT_STATUS
//   pc.define(0x08).on_write([&](uint64_t v) { if (v & 1) pc.poke(0x2C, 0x100); });
//   driver.start(pc);
//   CHECK(pc.wrote_in_order({{0x10, 1}, {0x10, 0x8000}, {0x08, 1}}));
//
// Every access is also a line in the shared EventLog ("pc w 0x10 0x1", "pc r 0x2c 0x100"), where it can be ordered against the other test doubles.
// Thread-safe (one mutex), so tests with several threads can share a model; hooks run with the mutex released.
#pragma once
#include <stdint.h>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class RegisterModel : public hardware::driver::IRegisterSpace {
 public:
  struct Access {
    uint64_t offset;
    uint64_t value;
    uint8_t bytes;
    bool write;
  };
  struct Write {
    uint64_t offset;
    uint64_t value;
  };

  class Register {
   public:
    // The value after reset() and at the start.
    Register& reset_value(uint64_t value) { reset_ = value_ = value; return *this; }
    // Bits a write cannot change.
    Register& read_only(uint64_t mask = ~uint64_t{0}) { read_only_ = mask; return *this; }
    // Bits that a written 1 clears (and a written 0 leaves).
    Register& write_one_to_clear(uint64_t mask = ~uint64_t{0}) { w1c_ = mask; return *this; }
    // A write-one-to-clear register that clears the bits of ANOTHER register (an INTERRUPT_CLEAR beside an INTERRUPT_STATUS); it stores nothing itself.
    Register& clears(uint64_t other_offset) { clears_ = other_offset; has_clears_ = true; return *this; }
    // Bits that read back as 0 after being written as 1 (a "go" bit, a reset request), once `reads` reads have still seen them set.
    Register& self_clearing(uint64_t mask, uint32_t reads = 0) { self_clear_ = mask; self_clear_reads_ = reads; return *this; }
    // Bits that a read clears.
    Register& clear_on_read(uint64_t mask = ~uint64_t{0}) { clear_on_read_ = mask; return *this; }
    // The next reads return these, in order, before the register's own value is used again.
    Register& script(std::initializer_list<uint64_t> values) { script_.insert(script_.end(), values); return *this; }
    // Called for every read with the value about to be returned; what it returns is returned instead (and stored).
    Register& on_read(std::function<uint64_t(uint64_t)> hook) { on_read_ = std::move(hook); return *this; }
    // Called after every write with the value written (before masking), with the model unlocked: it may poke() other registers.
    Register& on_write(std::function<void(uint64_t)> hook) { on_write_ = std::move(hook); return *this; }
    // A register of 1, 2 or 8 bytes (the default is 4). An access of another width is recorded in violations().
    Register& width(uint8_t bytes) { bytes_ = bytes; return *this; }

   private:
    friend class RegisterModel;
    uint64_t value_ = 0, reset_ = 0, read_only_ = 0, w1c_ = 0, self_clear_ = 0, clear_on_read_ = 0, clears_ = 0, pending_self_clear_ = 0;
    uint32_t self_clear_reads_ = 0, self_clear_left_ = 0;
    bool has_clears_ = false;
    uint8_t bytes_ = 4;
    std::deque<uint64_t> script_;
    std::function<uint64_t(uint64_t)> on_read_;
    std::function<void(uint64_t)> on_write_;
  };

  // `name` prefixes the model's lines in `log` (nullptr: no lines). In strict mode an access to a register that was not defined is a violation; otherwise it
  // is plain storage that reads 0 until written.
  RegisterModel(std::string name, uint64_t length, EventLog* log = nullptr, bool strict = false) : name_(std::move(name)), length_(length), log_(log), strict_(strict) {}

  Register& define(uint64_t offset) {
    std::lock_guard<std::mutex> guard(mutex_);
    return registers_[offset];
  }
  // Sets a register's value behind the driver's back (the device changed its status); not logged, no hooks.
  void poke(uint64_t offset, uint64_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    registers_[offset].value_ = value;
  }
  void poke_bits(uint64_t offset, uint64_t set, uint64_t clear = 0) {
    std::lock_guard<std::mutex> guard(mutex_);
    Register& r = registers_[offset];
    r.value_ = (r.value_ & ~clear) | set;
  }
  // The stored value, without the side effects of a read.
  uint64_t peek(uint64_t offset) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = registers_.find(offset);
    return found == registers_.end() ? 0 : found->second.value_;
  }
  // Every register back to its reset value; the logs are kept.
  void reset() {
    std::lock_guard<std::mutex> guard(mutex_);
    for (auto& [offset, r] : registers_) r.value_ = r.reset_, r.pending_self_clear_ = 0;
  }
  // Makes every read answer all-ones and drops writes: a device that lost its power or fell off the bus.
  void set_dead(bool dead) {
    std::lock_guard<std::mutex> guard(mutex_);
    dead_ = dead;
  }

  // --- hardware::driver::IRegisterSpace
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::function<uint64_t(uint64_t)> hook;
    uint64_t value = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!check(offset, bytes, false)) return mask_of(bytes);
      if (dead_) {
        record(offset, bytes, mask_of(bytes), false);
        return mask_of(bytes);
      }
      Register& r = registers_[offset];
      if (!r.script_.empty()) {
        value = r.script_.front();
        r.script_.pop_front();
      } else {
        value = r.value_;
        if (r.pending_self_clear_) {
          if (r.self_clear_left_ == 0) r.value_ &= ~r.pending_self_clear_, r.pending_self_clear_ = 0, value = r.value_;
          else --r.self_clear_left_;
        }
        r.value_ &= ~r.clear_on_read_;
      }
      hook = r.on_read_;
    }
    if (hook) {
      value = hook(value);
      std::lock_guard<std::mutex> guard(mutex_);
      registers_[offset].value_ = value;
    }
    value &= mask_of(bytes);
    std::lock_guard<std::mutex> guard(mutex_);
    record(offset, bytes, value, false);
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::function<void(uint64_t)> hook;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      value &= mask_of(bytes);
      if (!check(offset, bytes, true)) return;
      record(offset, bytes, value, true);
      if (dead_) return;
      Register& r = registers_[offset];
      if (r.has_clears_) {
        registers_[r.clears_].value_ &= ~(value & (r.w1c_ ? r.w1c_ : ~uint64_t{0}));
      } else {
        const uint64_t cleared = r.value_ & ~(value & r.w1c_);                     // write-one-to-clear bits
        const uint64_t plain = ~(r.read_only_ | r.w1c_);                           // bits a write stores
        r.value_ = (cleared & ~plain) | (value & plain);
        if (value & r.self_clear_) r.pending_self_clear_ = value & r.self_clear_, r.self_clear_left_ = r.self_clear_reads_;
      }
      hook = registers_[offset].on_write_;
    }
    if (hook) hook(value);
  }
  uint64_t length() const override { return length_; }

  // --- What happened.
  std::vector<Access> accesses() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return accesses_;
  }
  std::vector<Write> writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<Write> out;
    for (const Access& a : accesses_)
      if (a.write) out.push_back({a.offset, a.value});
    return out;
  }
  // The values written to one register, in order.
  std::vector<uint64_t> writes_to(uint64_t offset) const {
    std::vector<uint64_t> out;
    for (const Write& w : writes())
      if (w.offset == offset) out.push_back(w.value);
    return out;
  }
  uint64_t read_count(uint64_t offset) const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t n = 0;
    for (const Access& a : accesses_) n += !a.write && a.offset == offset;
    return n;
  }
  // True if these writes happened in this order (other writes may lie between them).
  bool wrote_in_order(const std::vector<Write>& wanted) const {
    const std::vector<Write> all = writes();
    uint64_t at = 0;
    for (const Write& w : wanted) {
      while (at < all.size() && !(all[at].offset == w.offset && all[at].value == w.value)) ++at;
      if (at == all.size()) return false;
      ++at;
    }
    return true;
  }
  // True if the writes since `from` (an index into writes()) are exactly `wanted`, nothing else and nothing between.
  bool wrote_exactly(const std::vector<Write>& wanted, uint64_t from = 0) const {
    const std::vector<Write> all = writes();
    if (all.size() < from || all.size() - from != wanted.size()) return false;
    for (uint64_t i = 0; i < wanted.size(); ++i)
      if (all[from + i].offset != wanted[i].offset || all[from + i].value != wanted[i].value) return false;
    return true;
  }
  uint64_t write_count() const { return writes().size(); }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    accesses_.clear();
  }
  // Accesses outside the space, misaligned, of the wrong width, or (strict) to an undefined register. A correct driver leaves it empty.
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  void dump_writes() const {
    for (const Write& w : writes()) fprintf(stderr, "  %s w %s %s\n", name_.c_str(), hex(w.offset).c_str(), hex(w.value).c_str());
  }
  const std::string& name() const { return name_; }

 private:
  static uint64_t mask_of(uint8_t bytes) { return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (bytes * 8)) - 1; }
  bool check(uint64_t offset, uint8_t bytes, bool write) {
    const char* kind = write ? " write " : " read ";
    if ((bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8) || offset > length_ || bytes > length_ - offset || (offset & (bytes - 1)) != 0) {
      violations_.push_back(name_ + kind + hex(offset) + " width " + std::to_string(bytes) + ": outside the space or misaligned");
      return false;
    }
    const auto found = registers_.find(offset);
    if (found == registers_.end()) {
      if (strict_) violations_.push_back(name_ + kind + hex(offset) + ": no such register");
    } else if (found->second.bytes_ != bytes) {
      violations_.push_back(name_ + kind + hex(offset) + " width " + std::to_string(bytes) + ": the register has " + std::to_string(found->second.bytes_) + " bytes");
    }
    return true;
  }
  void record(uint64_t offset, uint8_t bytes, uint64_t value, bool write) {
    accesses_.push_back({offset, value, bytes, write});
    if (log_) log_->add(name_ + (write ? " w " : " r ") + hex(offset) + " " + hex(value));
  }

  std::string name_;
  uint64_t length_;
  EventLog* log_;
  bool strict_;
  bool dead_ = false;
  mutable std::mutex mutex_;
  std::map<uint64_t, Register> registers_;
  std::vector<Access> accesses_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
