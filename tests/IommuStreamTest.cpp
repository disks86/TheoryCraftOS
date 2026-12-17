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

// The IOMMUs of ARM (SMMUv3, and SMMUv2 as far as it is turned off) and RISC-V: what the firmware's tables say, the page tables, and DmaProtection against
// simulated units. Those act on each register access (tests/simulated_mmio), check the order the specifications ask for, walk the tables with walkers written
// from the specifications, and keep everything cached that a real one may keep until it is told to forget it. A device of the firmware works throughout: the
// tests look after every register write.
#include <stdio.h>
#include <string.h>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "IommuTestMachine.hpp"

using Kind = DmaRemappingUnit::Kind;
using Result = DmaProtection::Result;
using Entries = IommuPageFormat::Entries;

namespace {

uint64_t word(uint64_t address) { return __atomic_load_n(reinterpret_cast<const uint64_t*>(address), __ATOMIC_ACQUIRE); }
uint64_t bits(uint64_t v, int high, int low) { return (v >> low) & (~uint64_t{0} >> (63 - (high - low))); }
uint64_t at(const void* p) { return reinterpret_cast<uint64_t>(p); }

// What every simulated unit has.
class Unit : public ISimulatedRegisters {
 public:
  explicit Unit(uint64_t base) : base_(base) { g_simulated_registers[base] = this; }
  virtual ~Unit() { g_simulated_registers.erase(base_); }
  uint64_t base() const { return base_; }

  uint64_t read(uint64_t offset, uint32_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return on_read(offset, bytes);
  }
  void write(uint64_t offset, uint32_t bytes, uint64_t value) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (!frozen) on_write(offset, bytes, value);
    if (after_write) after_write();
  }
  // A request of a device. True: it reaches memory (at the same address, or the test fails).
  bool reach(uint32_t stream, uint64_t address, bool writes = true) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    uint64_t out = address;
    const bool ok = translate(stream, address, writes, &out);
    if (ok) CHECK(out == address);
    return ok;
  }
  virtual bool translating() const = 0;
  virtual bool passing() const = 0;                        // everything goes through as it is

  bool frozen = false;                                     // answers nothing any more
  std::function<void()> after_write;
  bool last_was_registers = false;                         // the last request went to memory of the type of registers
  uint32_t held = 0;                                       // requests that wait for software
  uint32_t commands = 0;

 protected:
  virtual uint64_t on_read(uint64_t offset, uint32_t bytes) = 0;
  virtual void on_write(uint64_t offset, uint32_t bytes, uint64_t value) = 0;
  virtual bool translate(uint32_t stream, uint64_t address, bool writes, uint64_t* out) = 0;

 private:
  uint64_t base_;
  std::recursive_mutex mutex_;
};

struct Translation { uint64_t page = 0; bool ok = false, registers = false; };

// ARM SMMUv3, IHI 0070.
class Smmu final : public Unit {
 public:
  struct Options {
    bool stage1 = true, stage2 = false, coherent = true, two_levels = true, ats = true, hypervisor = false, one_page = false;
    uint32_t stall_model = 1, size_code = 5, id_bits = 18, command_bits = 10, event_bits = 10;
  };
  Smmu(uint64_t base, Options o) : Unit(base), o_(o) {}
  bool translating() const override { return control_ & 1; }
  bool passing() const override { return !translating() && !(bypass_ & (1u << 20)); }

  // As a firmware might leave it.
  void left_aborting() { bypass_ = 1u << 20 | 5; }
  void left_translating(uint64_t empty_table) {
    table_ = empty_table;
    shape_ = 4;
    control_ = control_done_ = 0xD;
    command_queue_ = empty_table | 4;
    event_queue_ = empty_table | 4;
    interrupts_ = 7;
    errors_ = 1 << 2;
  }
  // A request that says it is translated already.
  bool reach_translated(uint32_t stream, uint64_t address) {
    if (!translating()) return passing();
    if (!(control_ & 16)) return true;                     // (not looked at: it passes)
    const Stream s = look_up(stream);
    (void)address;
    return s.ok && s.ats;
  }
  void break_command_queue() { errors_ ^= 1; }

 private:
  struct Stream {
    bool ok = false, bypass = false, stage1 = false, stall = false, ats = false;
    uint16_t tag = 0;
    uint64_t root = 0;
    uint32_t input = 0, level = 0, output = 0;             // bits; the level the walk starts at; bits
    uint64_t types = 0;
    uint8_t error = 0;
  };
  static constexpr uint32_t kSizes[8] = {32, 36, 40, 42, 44, 48, 52, 52};

  uint64_t on_read(uint64_t offset, uint32_t size) override {
    CHECK(size == 4);
    switch (offset) {
      case 0x00: return (o_.stage2 ? 1u : 0) | (o_.stage1 ? 2u : 0) | 2u << 2 | (o_.coherent ? 1u << 4 : 0) | (o_.hypervisor ? 1u << 9 : 0) | (o_.ats ? 1u << 10 : 0) | 1u << 12 |
                         o_.stall_model << 24 | (o_.two_levels ? 1u << 27 : 0);
      case 0x04: return o_.id_bits | 10u << 6 | o_.event_bits << 16 | o_.command_bits << 21;
      case 0x14: return o_.size_code | 1u << 4 | 1u << 6;
      case 0x20: return control_;
      case 0x24:
        if (!frozen && control_done_ != control_ && ++lag_ > 2) control_done_ = control_, lag_ = 0;
        return control_done_;
      case 0x44: return bypass_ | (!frozen && bypass_updates_ && --bypass_updates_ ? 1u << 31 : 0);
      case 0x50: case 0x54: return interrupts_;
      case 0x60: return errors_;
      case 0x64: return errors_seen_;
      case 0x9C: if (!frozen) serve(); return command_head_ | command_error_ << 24;
      case 0x98: return command_tail_;
      case 0x88: return shape_;
      case 0xA8: case 0x100A8: CHECK((offset > 0x10000) != o_.one_page); return event_tail_;
      case 0xAC: case 0x100AC: CHECK((offset > 0x10000) != o_.one_page); return event_head_;
    }
    CHECK(!"a register that is not simulated");
    return 0;
  }
  void on_write(uint64_t offset, uint32_t size, uint64_t v) override {
    const uint32_t w = static_cast<uint32_t>(v);
    const bool on = control_ & 1, commands_on = control_ & 8, events_on = control_ & 4;
    CHECK(size == (offset == 0x80 || offset == 0x90 || offset == 0xA0 ? 8u : 4u));
    switch (offset) {
      case 0x20:
        CHECK(control_done_ == control_ && !(w & ~0x1Fu));
        if ((w & 1) && !on) CHECK((w & 8) && (w & 4) && (!o_.ats || (w & 16)));
        control_ = w;
        break;
      case 0x28: CHECK(!on && !commands_on && !events_on); CHECK(w == (o_.coherent ? 0xD75u : 0u)); break;
      case 0x2C: CHECK(!on && !(w & 1) && (w & 4)); break;
      case 0x44: CHECK((w >> 31) && !bypass_updates_); bypass_ = w & ~(1u << 31); bypass_updates_ = 3; break;
      case 0x50: interrupts_ = w; break;
      case 0x64: errors_seen_ = w; break;
      case 0x80: CHECK(!on); table_ = bits(v, 51, 6) << 6; break;
      case 0x88: CHECK(!on); shape_ = w; break;
      case 0x90: CHECK(!commands_on && (v & 31) <= o_.command_bits); command_queue_ = v; break;
      case 0x98: if (commands_on) CHECK(command_error_ == 0); command_tail_ = w; break;
      case 0x9C: CHECK(!commands_on); command_head_ = w; command_error_ = 0; break;
      case 0xA0: CHECK(!events_on && (v & 31) <= o_.event_bits); event_queue_ = v; break;
      case 0xA8: case 0x100A8: CHECK(!events_on && (offset > 0x10000) != o_.one_page); event_tail_ = w; break;
      case 0xAC: case 0x100AC: CHECK((offset > 0x10000) != o_.one_page); event_head_ = w; break;
      default: CHECK(!"a register that is not simulated");
    }
  }

  // One command a look, so that waiting matters.
  void serve() {
    const uint32_t size = command_queue_ & 31, mask = (2u << size) - 1;
    if (!(control_done_ & 8) || (command_head_ & mask) == (command_tail_ & mask) || command_error_) return;
    const uint64_t entry = (bits(command_queue_, 51, 5) << 5) + (command_head_ & (mask >> 1)) * 16, w0 = word(entry), w1 = word(entry + 8);
    const uint32_t stream = static_cast<uint32_t>(w0 >> 32);
    const uint16_t vmid = static_cast<uint16_t>(w0 >> 32), asid = static_cast<uint16_t>(w0 >> 48);
    switch (w0 & 0xFF) {
      case 0x03:
        streams_.erase(stream);
        if (!(w1 & 1)) first_level_.erase(stream >> 8);
        break;
      case 0x04: CHECK((w1 & 31) == 31); streams_.clear(); first_level_.clear(); break;
      case 0x11: CHECK(o_.stage1 && vmid == 0); forget(asid, 0, ~uint64_t{0}); break;
      case 0x12: CHECK(o_.stage1 && vmid == 0 && !(w1 & 0xFFF)); forget(asid, w1, 4096); break;
      case 0x20: CHECK(o_.hypervisor); break;
      case 0x28: CHECK(o_.stage2); forget(vmid, 0, ~uint64_t{0}); break;
      case 0x2A: CHECK(o_.stage2 && !(w1 & 0xFFF)); forget(vmid, w1, 4096); break;
      case 0x30: pages_.clear(); break;
      case 0x44: CHECK(o_.stall_model != 1 && held > 0 && bits(w0, 13, 12) == 2 && (w1 & 0xFFFF) == 0x55); --held; break;
      case 0x46: CHECK(bits(w0, 13, 12) == 0); break;
      default: CHECK(!"a command that is not simulated");
    }
    ++commands;
    command_head_ = (command_head_ + 1) & mask;
  }
  void forget(uint16_t tag, uint64_t base, uint64_t bytes) {
    for (auto it = pages_.begin(); it != pages_.end();) it = it->first.first == tag && it->first.second - base < bytes ? pages_.erase(it) : ++it;
  }

  Stream bad(uint8_t error) const { Stream s; s.error = error; return s; }
  Stream look_up(uint32_t stream) {
    if (const auto known = streams_.find(stream); known != streams_.end()) return known->second;
    const uint32_t size = shape_ & 63;
    if (size > o_.id_bits) CHECK(!"a table longer than ids are");
    if (stream >> size) return bad(0x02);
    uint64_t entry;
    if (bits(shape_, 17, 16) == 1) {
      CHECK(o_.two_levels && bits(shape_, 10, 6) == 8 && table_ % (uint64_t{8} << (size - 8)) == 0);
      const uint32_t index = stream >> 8;
      if (!first_level_.count(index)) first_level_[index] = word(table_ + index * 8);
      const uint64_t first = first_level_[index];
      if ((first & 31) == 0) return bad(0x02);
      CHECK((first & 31) == 9 && (first & 0x3FC0) == 0);
      entry = (bits(first, 51, 6) << 6) + (stream & 255) * 64;
    } else {
      CHECK(bits(shape_, 17, 16) == 0 && table_ % (uint64_t{64} << size) == 0);
      entry = table_ + uint64_t{stream} * 64;
    }
    const Stream s = read_stream(entry);
    if (s.ok) streams_[stream] = s;
    return s;
  }
  Stream read_stream(uint64_t entry) {
    uint64_t w[8];
    for (int i = 0; i < 8; ++i) w[i] = word(entry + i * 8);
    Stream s;
    if (!(w[0] & 1)) return bad(0x04);
    CHECK(bits(w[1], 45, 44) == 1 && bits(w[1], 29, 28) == 0);
    s.output = kSizes[o_.size_code] < 48 ? kSizes[o_.size_code] : 48;
    const uint64_t what = bits(w[0], 3, 1);
    if (what == 4) { s.ok = s.bypass = true; return s; }
    if (what == 5) {
      if (!o_.stage1) return bad(0x04);
      CHECK(bits(w[0], 63, 59) == 0 && bits(w[1], 31, 30) == 0);
      if ((w[1] >> 27 & 1) && o_.stall_model != 0) return bad(0x04);
      CHECK(o_.stall_model != 0 || (w[1] >> 27 & 1));
      CHECK((bits(w[1], 7, 2) == 0x35) == o_.coherent);
      const uint64_t context = bits(w[0], 51, 6) << 6, c0 = word(context), c1 = word(context + 8), c3 = word(context + 24);
      if (!(c0 >> 31 & 1)) return bad(0x0A);
      CHECK((c0 >> 41 & 1) && (c0 >> 30 & 1) && !(c0 >> 14 & 1) && !(c0 >> 15 & 1) && bits(c0, 7, 6) == 0 && (c0 >> 45 & 1) && (c0 >> 46 & 1) && (c0 >> 47 & 1) && bits(c0, 43, 42) == 0);
      CHECK((c0 >> 44 & 1) == (o_.stall_model == 2) && bits(c0, 34, 32) <= o_.size_code);
      s.output = kSizes[bits(c0, 34, 32)];
      s.stall = c0 >> 44 & 1;
      s.input = 64 - static_cast<uint32_t>(c0 & 63);
      CHECK(s.input >= 25 && s.input <= 48);
      s.level = 4 - (s.input - 12 + 8) / 9;
      s.stage1 = true;
      s.tag = static_cast<uint16_t>(c0 >> 48);
      s.root = bits(c1, 51, 4) << 4;
      s.types = c3;
    } else if (what == 6) {
      if (!o_.stage2) return bad(0x04);
      const uint64_t v = w[2] >> 32;
      CHECK((w[2] >> 51 & 1) && !(w[2] >> 52 & 1) && (w[2] >> 58 & 1) && bits(v, 15, 14) == 0);
      CHECK((w[2] >> 57 & 1) == (o_.stall_model == 2) && bits(v, 18, 16) <= o_.size_code);
      s.stall = w[2] >> 57 & 1;
      s.output = kSizes[bits(v, 18, 16)];
      s.input = 64 - static_cast<uint32_t>(v & 63);
      s.level = 2 - static_cast<uint32_t>(bits(v, 7, 6));
      CHECK(s.input <= s.output);
      if (s.level == 0) CHECK(kSizes[o_.size_code] >= 44 && s.input >= 40 && s.input <= 48);
      else CHECK(s.level == 1 && s.input >= 31 && s.input <= 39);   // (no tables joined side by side)
      s.tag = static_cast<uint16_t>(w[2]);
      s.root = bits(w[3], 51, 4) << 4;
    } else {
      CHECK(what == 0);
      return bad(0x04);
    }
    CHECK((s.root & 4095) == 0 && s.tag != 0 && (s.root >> s.output) == 0);
    s.ok = true;
    return s;
  }
  // 0: found. Else the code of the event.
  uint8_t walk(const Stream& s, uint64_t address, Translation* out) const {
    if (address >> s.input) return 0x10;
    uint64_t table = s.root;
    for (uint32_t level = s.level;; ++level) {
      const uint32_t shift = 12 + 9 * (3 - level);
      const uint64_t e = word(table + ((address >> shift) & 511) * 8);
      if (!(e & 1)) return 0x10;
      const bool leaf = level == 3 || !(e & 2);
      if (!leaf) { table = bits(e, 47, 12) << 12; CHECK((table >> s.output) == 0 && bits(e, 63, 59) == 0); continue; }
      CHECK(level == 2 || (level == 3 && (e & 2)));
      const uint64_t size = uint64_t{1} << shift, page = bits(e, 47, 12) << 12;
      CHECK((page & (size - 1)) == 0 && (page >> s.output) == 0);
      CHECK(e >> 10 & 1);                                  // accessed
      if (s.stage1) {
        CHECK(bits(e, 7, 6) == 1 && (e >> 11 & 1));
        const uint8_t type = static_cast<uint8_t>(s.types >> (8 * bits(e, 4, 2)));
        CHECK(type == 0xFF || type == 0x04);
        out->registers = type == 0x04;
      } else {
        CHECK(bits(e, 7, 6) == 3 && !(e >> 11 & 1));
        CHECK(bits(e, 5, 2) == 0xF || bits(e, 5, 2) == 1);
        out->registers = bits(e, 5, 2) == 1;
      }
      out->page = (page | (address & (size - 1))) & ~uint64_t{4095};
      out->ok = true;
      return 0;
    }
  }
  bool translate(uint32_t stream, uint64_t address, bool writes, uint64_t* out) override {
    if (!translating()) return passing();
    const Stream s = look_up(stream);
    if (!s.ok) return refuse(stream, address, writes, s.error, false);
    if (s.bypass) return true;
    const auto key = std::make_pair(s.tag, address & ~uint64_t{4095});
    auto cached = pages_.find(key);
    if (cached == pages_.end()) {
      Translation t;
      if (const uint8_t error = walk(s, address, &t)) return refuse(stream, address, writes, error, s.stall);
      cached = pages_.emplace(key, t).first;
    }
    last_was_registers = cached->second.registers;
    *out = cached->second.page | (address & 4095);
    return true;
  }
  bool refuse(uint32_t stream, uint64_t address, bool writes, uint8_t error, bool stall) {
    if (!(control_ & 4)) return false;
    const uint32_t size = event_queue_ & 31, mask = (2u << size) - 1;
    if (((event_tail_ ^ event_head_) & mask) == 1u << size) {                    // full
      if (!((event_tail_ ^ event_head_) >> 31)) event_tail_ ^= 1u << 31;
      return false;
    }
    uint64_t* e = reinterpret_cast<uint64_t*>((bits(event_queue_, 51, 5) << 5) + uint64_t{event_tail_ & (mask >> 1)} * 32);
    held += stall;
    e[1] = (stall ? 0x55 | 1u << 31 : 0) | (writes ? 0 : uint64_t{1} << 35);
    e[2] = address;
    e[3] = 0;
    __atomic_store_n(&e[0], error | uint64_t{stream} << 32, __ATOMIC_RELEASE);
    event_tail_ = (event_tail_ & (1u << 31)) | ((event_tail_ + 1) & mask);
    return false;
  }

  Options o_;
  uint32_t control_ = 0, control_done_ = 0, lag_ = 0, bypass_ = 0, bypass_updates_ = 0, interrupts_ = 0, errors_ = 0, errors_seen_ = 0, shape_ = 0;
  uint32_t command_head_ = 0, command_tail_ = 0, command_error_ = 0, event_head_ = 0, event_tail_ = 0;
  uint64_t table_ = 0, command_queue_ = 0, event_queue_ = 0;
  std::map<uint32_t, uint64_t> first_level_;
  std::map<uint32_t, Stream> streams_;
  std::map<std::pair<uint16_t, uint64_t>, Translation> pages_;
};

// RISC-V IOMMU 1.0.
class Riscv final : public Unit {
 public:
  struct Options {
    bool first39 = true, first48 = true, second39 = false, second48 = false, long_contexts = false, big_endian = false;
    uint32_t shapes = 0x1C;          // the directory modes it takes (bit 2: one level, 3: two, 4: three)
    uint32_t physical = 56;
  };
  Riscv(uint64_t base, Options o) : Unit(base), o_(o), features_(o.big_endian) {}
  bool translating() const override { return (directory_ & 15) > 1; }
  bool passing() const override { return (directory_ & 15) == 1; }
  void left_translating(uint64_t empty_table) {
    directory_ = 2 | (empty_table >> 12) << 10;
    command_queue_ = fault_queue_ = (empty_table >> 12) << 10 | 4;
    command_control_ = fault_control_ = 3 | 1u << 16;
    features_ = 4;
  }

 private:
  struct Device { bool ok = false, bypass = false, second = false; uint32_t tag = 0, levels = 0; uint64_t root = 0; uint16_t error = 0; };

  uint64_t on_read(uint64_t offset, uint32_t size) override {
    switch (offset) {
      case 0x00:
        CHECK(size == 8);
        return 0x10 | (o_.first39 ? 1u << 9 : 0) | (o_.first48 ? 1u << 10 : 0) | (o_.second39 ? 1u << 17 : 0) | (o_.second48 ? 1u << 18 : 0) | (o_.long_contexts ? 1u << 22 : 0) |
               uint64_t{o_.physical} << 32;
      case 0x08: return features_;
      case 0x10: return (size == 8 ? directory_ : static_cast<uint32_t>(directory_)) | (!frozen && directory_busy_ && --directory_busy_ ? 16 : 0);
      case 0x20: if (!frozen) serve(); return command_head_;
      case 0x24: return command_tail_;
      case 0x30: return fault_head_;
      case 0x34: return fault_tail_;
      case 0x48: return state(command_control_, command_busy_);
      case 0x4C: return state(fault_control_, fault_busy_);
      case 0x50: return 0;
    }
    CHECK(!"a register that is not simulated");
    return 0;
  }
  uint32_t state(uint32_t& control, uint32_t& busy) const {
    if (frozen) return control | (busy ? 1u << 17 : 0);
    if (busy && --busy) return control | 1u << 17;
    control = (control & ~(1u << 16)) | (control & 1) << 16;
    return control;
  }
  void control(uint32_t& control, uint32_t& busy, uint32_t w) {
    CHECK(!busy && !(w & 2));
    control = (control & ~(w & 0xF00) & ~3u) | (w & 1);
    busy = 3;
  }
  void on_write(uint64_t offset, uint32_t size, uint64_t v) override {
    const uint32_t w = static_cast<uint32_t>(v);
    CHECK(size == (offset == 0x10 || offset == 0x18 || offset == 0x28 ? 8u : 4u));
    switch (offset) {
      case 0x08: CHECK(!translating() && !(command_control_ >> 16 & 1) && !(fault_control_ >> 16 & 1)); features_ = w | (o_.big_endian ? 1 : 0); break;
      case 0x10: {
        CHECK(!directory_busy_);
        const uint32_t mode = v & 15;
        directory_busy_ = 3;
        if (mode > 1 && !(o_.shapes >> mode & 1)) break;       // (not taken: what was there stays)
        if (mode > 1) CHECK((command_control_ >> 16 & 1) && (fault_control_ >> 16 & 1) && bits(v, 63, 54) == 0 && bits(v, 9, 5) == 0);
        directory_ = v & ~uint64_t{16};
        break;
      }
      case 0x18: CHECK(!(command_control_ >> 16 & 1)); command_queue_ = v; break;
      case 0x24: CHECK((w >> ((command_queue_ & 31) + 1)) == 0); command_tail_ = w; break;
      case 0x28: CHECK(!(fault_control_ >> 16 & 1)); fault_queue_ = v; break;
      case 0x30: fault_head_ = w; break;
      case 0x48: if ((w & 1) && !(command_control_ & 1)) command_head_ = 0; control(command_control_, command_busy_, w); break;
      case 0x4C: if ((w & 1) && !(fault_control_ & 1)) fault_tail_ = 0; control(fault_control_, (w & 1) == (fault_control_ & 1) ? idle_ = 0 : fault_busy_, w); break;
      default: CHECK(!"a register that is not simulated");
    }
  }

  void serve() {
    const uint32_t count = 2u << (command_queue_ & 31);
    if (!(command_control_ >> 16 & 1) || command_head_ == command_tail_) return;
    const uint64_t entry = (bits(command_queue_, 53, 10) << 12) + command_head_ * 16, w0 = word(entry), w1 = word(entry + 8);
    const bool one_address = w0 >> 10 & 1;
    const uint64_t page = bits(w1, 61, 10) << 12;
    switch (w0 & 0x3FF) {
      case 1:                                              // first stage
        CHECK(!(w0 >> 33 & 1) && (o_.first39 || o_.first48));
        forget(false, w0 >> 32 & 1, static_cast<uint32_t>(bits(w0, 31, 12)), one_address, page);
        break;
      case 1 | 1u << 7:                                    // second
        CHECK(!(w0 >> 32 & 1) && (o_.second39 || o_.second48));
        forget(true, w0 >> 33 & 1, static_cast<uint32_t>(bits(w0, 59, 44)), one_address, page);
        break;
      case 2: CHECK((w0 >> 12 & 3) == 3 && !(w0 >> 10 & 1)); break;
      case 3:
        if (w0 >> 33 & 1) devices_.erase(static_cast<uint32_t>(w0 >> 40));   // (the upper levels stay)
        else devices_.clear(), upper_.clear();
        break;
      default: CHECK(!"a command that is not simulated");
    }
    ++commands;
    command_head_ = (command_head_ + 1) % count;
  }
  void forget(bool second, bool one_tag, uint32_t tag, bool one_address, uint64_t page) {
    for (auto it = pages_.begin(); it != pages_.end();) {
      const auto& [stage, of, address] = it->first;
      it = stage == second && (!one_tag || of == tag) && (!one_address || address == page) ? pages_.erase(it) : ++it;
    }
  }

  Device bad(uint16_t error) const { Device d; d.error = error; return d; }
  uint64_t upper(uint64_t address) {                       // an entry above the leaves, remembered
    if (!upper_.count(address)) upper_[address] = word(address);
    return upper_[address];
  }
  Device look_up(uint32_t id) {
    if (const auto known = devices_.find(id); known != devices_.end()) return known->second;
    const uint32_t levels = (directory_ & 15) - 1, low = o_.long_contexts ? 6 : 7, reached = low + 9 * (levels - 1);
    if (reached < 24 && id >> reached) return bad(260);
    uint64_t table = bits(directory_, 53, 10) << 12;
    for (uint32_t level = levels; level > 1; --level) {
      const uint64_t e = upper(table + ((id >> (low + 9 * (level - 2))) & 511) * 8);
      if (!(e & 1)) return bad(258);
      CHECK(bits(e, 63, 54) == 0 && bits(e, 9, 1) == 0);
      table = bits(e, 53, 10) << 12;
    }
    const uint32_t words = o_.long_contexts ? 8 : 4;
    const uint64_t entry = table + uint64_t{id & ((1u << low) - 1)} * words * 8;
    uint64_t w[8] = {};
    for (uint32_t i = 0; i < words; ++i) w[i] = word(entry + i * 8);
    if (!(w[0] & 1)) return bad(258);
    CHECK(w[0] == 1 && (w[2] & ~uint64_t{0xFFFFF000}) == 0 && bits(w[3], 59, 44) == 0 && !w[4] && !w[5] && !w[6] && !w[7]);
    Device d;
    d.ok = true;
    const uint32_t first = w[3] >> 60, second = w[1] >> 60;
    CHECK(!(first && second));
    d.bypass = !first && !second;
    d.second = second != 0;
    const uint32_t mode = first | second;
    if (!d.bypass) {
      CHECK(mode == 8 || mode == 9);
      CHECK(d.second ? (mode == 8 ? o_.second39 : o_.second48) : (mode == 8 ? o_.first39 : o_.first48));
    }
    d.levels = mode - 5;
    d.root = bits(d.second ? w[1] : w[3], 43, 0) << 12;
    if (d.second) CHECK((d.root & 0x3FFF) == 0);
    d.tag = static_cast<uint32_t>(d.second ? bits(w[1], 59, 44) : bits(w[2], 31, 12));
    if (!d.bypass) CHECK(d.tag != 0);
    devices_[id] = d;
    return d;
  }
  bool walk(const Device& d, uint64_t address, uint64_t* out) const {
    const uint32_t length = 12 + 9 * d.levels;
    if (d.second ? address >> (length + 2) : static_cast<uint64_t>(static_cast<int64_t>(address << (64 - length)) >> (64 - length)) != address) return false;
    uint64_t table = d.root;
    for (uint32_t level = d.levels; level > 0; --level) {
      const uint32_t shift = 12 + 9 * (level - 1), index = (address >> shift) & (d.second && level == d.levels ? 2047 : 511);
      const uint64_t e = word(table + index * 8), next = bits(e, 53, 10) << 12;
      if (!(e & 1)) return false;
      CHECK(bits(e, 63, 54) == 0 && bits(e, 9, 8) == 0 && (next >> o_.physical) == 0);
      if (!(e & 0xE)) { CHECK(bits(e, 7, 4) == 0); table = next; continue; }
      CHECK((e & 0xFF) == 0xD7 && level <= 2 && (next & ((uint64_t{1} << shift) - 1)) == 0);   // readable, writable, for users, accessed, dirty
      *out = (next | (address & ((uint64_t{1} << shift) - 1))) & ~uint64_t{4095};
      return true;
    }
    return false;
  }
  bool translate(uint32_t id, uint64_t address, bool writes, uint64_t* out) override {
    if (!translating()) return passing() || refuse(id, address, writes, 256);
    const Device d = look_up(id);
    if (!d.ok) return refuse(id, address, writes, d.error);
    if (d.bypass) return true;
    const auto key = std::make_tuple(d.second, d.tag, address & ~uint64_t{4095});
    auto cached = pages_.find(key);
    if (cached == pages_.end()) {
      uint64_t page = 0;
      const bool ok = walk(d, address, &page);
      cached = pages_.emplace(key, ok ? page : ~uint64_t{0}).first;   // (what is missing is remembered too)
    }
    if (cached->second == ~uint64_t{0}) return refuse(id, address, writes, d.second ? (writes ? 23 : 21) : (writes ? 15 : 13));
    last_was_registers = true;                             // (a page has no memory type here)
    *out = cached->second | (address & 4095);
    return true;
  }
  bool refuse(uint32_t id, uint64_t address, bool writes, uint16_t cause) {
    if (!(fault_control_ >> 16 & 1) || (fault_control_ & 0x300)) return false;
    const uint32_t count = 2u << (fault_queue_ & 31), next = (fault_tail_ + 1) % count;
    if (next == fault_head_) { fault_control_ |= 1u << 9; return false; }
    uint64_t* e = reinterpret_cast<uint64_t*>((bits(fault_queue_, 53, 10) << 12) + uint64_t{fault_tail_} * 32);
    e[1] = 0;
    e[2] = address;
    e[3] = 0;
    __atomic_store_n(&e[0], cause | uint64_t{writes ? 3u : 2u} << 34 | uint64_t{id} << 40, __ATOMIC_RELEASE);
    fault_tail_ = next;
    return false;
  }

  Options o_;
  uint32_t features_;
  uint64_t directory_ = 0, command_queue_ = 0, fault_queue_ = 0;
  uint32_t directory_busy_ = 0, command_control_ = 0, command_busy_ = 0, fault_control_ = 0, fault_busy_ = 0, idle_ = 0;
  uint32_t command_head_ = 0, command_tail_ = 0, fault_head_ = 0, fault_tail_ = 0;
  std::map<uint64_t, uint64_t> upper_;
  std::map<uint32_t, Device> devices_;
  std::map<std::tuple<bool, uint32_t, uint64_t>, uint64_t> pages_;
};

// SMMUv2: a control register with a bit that lets everything pass.
class OldSmmu final : public Unit {
 public:
  explicit OldSmmu(uint64_t base) : Unit(base) {}
  bool translating() const override { return !passing(); }
  bool passing() const override { return control_ & 1; }

 private:
  uint64_t on_read(uint64_t offset, uint32_t) override { CHECK(offset == 0); return control_; }
  void on_write(uint64_t offset, uint32_t, uint64_t v) override { CHECK(offset == 0); control_ = static_cast<uint32_t>(v); }
  bool translate(uint32_t, uint64_t, bool, uint64_t*) override { return passing(); }
  uint32_t control_ = 0x200000;
};

struct Mapper final : IRegisterMapper {
  bool refuse = false;
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    if (refuse || !g_simulated_registers.count(physical)) return false;
    *region = MmioRegion(physical, length);
    return true;
  }
};

using Bytes = std::vector<uint8_t>;
void put(Bytes& b, uint64_t value, int size) { for (int i = 0; i < size; ++i) b.push_back(static_cast<uint8_t>(i < 8 ? value >> (8 * i) : 0)); }
void set(Bytes& b, size_t where, uint64_t value, int size) { for (int i = 0; i < size; ++i) b[where + i] = static_cast<uint8_t>(value >> (8 * i)); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
struct Mapping { uint32_t input, count, output, target, flags = 0; };

// An IORT.
struct Iort {
  Bytes bytes = Bytes(48);
  uint32_t nodes = 0;
  Iort() { set(bytes, 40, 48, 4); }
  uint32_t node(uint8_t type, const Bytes& data, const std::vector<Mapping>& mappings) {
    const uint32_t offset = static_cast<uint32_t>(bytes.size());
    put(bytes, type, 1); put(bytes, 16 + data.size() + mappings.size() * 20, 2); put(bytes, 3, 1); put(bytes, nodes, 4);
    put(bytes, mappings.size(), 4); put(bytes, 16 + data.size(), 4);
    bytes.insert(bytes.end(), data.begin(), data.end());
    for (const Mapping& m : mappings) { put(bytes, m.input, 4); put(bytes, m.count - 1, 4); put(bytes, m.output, 4); put(bytes, m.target, 4); put(bytes, m.flags, 4); }
    set(bytes, 36, ++nodes, 4);
    return offset;
  }
  uint32_t smmu(uint64_t base, uint32_t flags = 0, uint32_t model = 0) {
    Bytes d;
    put(d, base, 8); put(d, flags, 4); put(d, 0, 4); put(d, 0, 8); put(d, model, 4); put(d, 0, 24);
    return node(4, d, {});
  }
  uint32_t old_smmu(uint64_t base) { Bytes d; put(d, base, 8); put(d, 0x10000, 8); put(d, 1, 4); put(d, 0, 40); return node(3, d, {}); }
  void root_complex(uint32_t segment, const std::vector<Mapping>& m) { Bytes d; put(d, 0, 8); put(d, 1, 4); put(d, segment, 4); put(d, 0, 4); node(2, d, m); }
  void component(const std::vector<Mapping>& m) { Bytes d; put(d, 0, 12); put(d, 0x30544546, 8); node(1, d, m); }
  void reserved(uint64_t base, uint64_t length, uint32_t attributes) {
    Bytes d;
    put(d, 1 | attributes << 2, 4); put(d, 1, 4); put(d, 28, 4); put(d, base, 8); put(d, length, 8); put(d, 0, 4);
    node(6, d, {});
  }
};
// A RIMT.
struct Rimt {
  Bytes bytes = Bytes(48);
  uint32_t nodes = 0;
  Rimt() { set(bytes, 40, 48, 4); }
  uint32_t node(uint8_t type, const Bytes& data) {
    const uint32_t offset = static_cast<uint32_t>(bytes.size());
    put(bytes, type, 1); put(bytes, 1, 1); put(bytes, 8 + data.size(), 2); put(bytes, 0, 2); put(bytes, nodes, 2);
    bytes.insert(bytes.end(), data.begin(), data.end());
    set(bytes, 36, ++nodes, 4);
    return offset;
  }
  uint32_t unit(uint64_t base, bool pci = false, uint16_t function = 0) {
    Bytes d;
    put(d, 0x534F4349, 8); put(d, pci ? 0 : base, 8); put(d, pci, 4); put(d, 0, 4); put(d, 0, 2); put(d, function, 2); put(d, 0, 4);
    return node(0, d);
  }
  static void mappings(Bytes& d, const std::vector<Mapping>& all) {
    for (const Mapping& m : all) { put(d, m.input, 4); put(d, m.count - 1, 4); put(d, m.output, 4); put(d, m.target, 4); put(d, 0, 4); }
  }
  void root_complex(uint16_t segment, const std::vector<Mapping>& m) {
    Bytes d;
    put(d, 0, 4); put(d, 0, 2); put(d, segment, 2); put(d, 20, 2); put(d, m.size(), 2);
    mappings(d, m);
    node(1, d);
  }
  void component(const std::vector<Mapping>& m) { Bytes d; put(d, 20, 2); put(d, m.size(), 2); put(d, 0x30544546, 8); mappings(d, m); node(2, d); }
};

constexpr PciAddress kDisk{0, 2, 0}, kNic{0, 3, 0}, kGpu{0, 1, 0}, kOldSound{3, 4, 0}, kOldNic{3, 5, 0}, kPlugged{7, 0, 0}, kFar{0x80, 3, 1};
constexpr uint64_t kReserved = 0x7F000000, kReservedRegisters = 0x7E000000, kInterrupts = 0x08080000, kMessageFrame = 0x08020000, kHartInterrupts = 0x28000000;
constexpr uint64_t kA = 0x09050000, kB = 0x09090000, kC = 0x090D0000, kOld = 0x09110000;
constexpr uint32_t kSplit = 0x7F00;   // requester ids below are behind unit A, the others behind B

struct Machine {
  Cpu cpu;
  Bus bus;
  Mapper mapper;
  Ram ram;
  allocators::Allocator allocator{ram};
  Bytes iort, rimt, madt = Bytes(44);
  std::vector<uint8_t> driven;

  Machine(void* low, void* high, uint64_t bytes) {
    ram.region = low;
    ram.bytes = bytes;
    memset(low, 0, 64);
    CHECK(allocator.initialize() && allocator.add_region(high, bytes));
    bus.add(kGpu, 3, 0, true);                              // the firmware shows its picture with it
    bus.add(kDisk, 1, 8, true);                             // and read the kernel from this
    bus.add(kNic, 2, 0, false);                             // has a firmware driver, not started yet
    bus.add({0, 4, 0}, 6, 4, true, 2, 4);                   // a root port, and behind it a bridge to conventional PCI
    bus.add({2, 0, 0}, 6, 4, true, 3, 7);
    bus.add(kOldSound, 4, 1, false);
    bus.add(kOldNic, 2, 0, true);
    bus.add(kFar, 2, 0, true);
    driven = {0, 0, 1, 1, 1, 0, 0, 0};
    put(madt, 0x0D, 1); put(madt, 24, 1); put(madt, 0, 6); put(madt, kMessageFrame, 8); put(madt, 0, 8);
    put(madt, 0x0F, 1); put(madt, 20, 1); put(madt, 0, 6); put(madt, kInterrupts, 8); put(madt, 0, 4);
    put(madt, 0x18, 1); put(madt, 36, 1); put(madt, 1, 2); put(madt, 1, 4); put(madt, 0, 16); put(madt, kHartInterrupts, 8); put(madt, 0x2000, 4);
  }
  DmaProtection::Machine description() {
    DmaProtection::Machine m;
    m.iort = view(iort);
    m.rimt = view(rimt);
    m.madt = view(madt);
    m.mapper = &mapper;
    m.pci = &bus;
    m.memory_end = 0x340000000ull;
    m.firmware_driven = ConstByteView(driven.data(), driven.size());
    return m;
  }
};

// `first_output`: what unit A calls requester 0. `platform`: an id of a device of the platform behind A, 0x110 of them.
void test_protection(Machine& m, Unit& a, Unit& b, Unit& c, uint32_t first_output, uint32_t platform, Kind kind, const char* what) {
  const int before = g_failed;
  const auto stream = [&](PciAddress d) { const uint32_t id = id_of(d); return id < kSplit ? first_output + id : id - kSplit; };
  const auto reach = [&](PciAddress d, uint64_t address, bool writes = true) { return (id_of(d) < kSplit ? a : b).reach(stream(d), address, writes); };
  const uint64_t kernel_memory = at(m.allocator.allocate(4096));
  // Once the unit let a device of the firmware through, it must never stop doing so.
  bool seen[2] = {false, false}, watch = true;
  a.after_write = [&] { if (watch && !a.frozen) { const bool ok = reach(kGpu, kernel_memory); CHECK(ok || !seen[0]); seen[0] |= ok; } };
  b.after_write = [&] { if (watch && !b.frozen) { const bool ok = reach(kFar, kernel_memory); CHECK(ok || !seen[1]); seen[1] |= ok; } };
  {
    DmaProtection protection(m.allocator, m.cpu);
    const Result started = protection.start(m.description());
    CHECK(started == Result::On);
    if (started != Result::On) {
      printf("  %s: did not start (%d)\n", what, static_cast<int>(started));
      a.after_write = b.after_write = {};
      return;
    }
    CHECK(m.allocator.set_device_memory_observer(&protection));
    CHECK(protection.on() && protection.unit_count() == 2 && protection.units_left_on() == 1 && protection.kind() == kind && a.translating() && b.translating() && c.passing());
    CHECK(protection.firmware_functions() == 5 && seen[0] && seen[1]);

    CHECK(reach(kGpu, kernel_memory) && reach(kDisk, kernel_memory) && reach(kNic, kernel_memory) && reach(kOldNic, kernel_memory) && reach(kFar, kernel_memory));
    CHECK(!reach(kPlugged, kernel_memory) && !reach({0x80, 3, 0}, kernel_memory) && !reach({0xFF, 31, 7}, kernel_memory) && !reach(kPlugged, 0) && !reach(kPlugged, ~uint64_t{0} >> 8));
    // Devices of the platform, which this kernel does not see, reach all; their neighbours do not.
    CHECK(a.reach(platform, kernel_memory) && a.reach(platform + 0x10F, kernel_memory) && a.reach(platform + 0x80, kernel_memory));
    CHECK(!a.reach(platform - 1, kernel_memory) && !a.reach(platform + 0x110, kernel_memory));
    // What everyone needs: the firmware's reserved memory, and where interrupt messages go. The latter are registers.
    const bool typed = kind == Kind::SmmuV3;
    for (const PciAddress d : {kPlugged, PciAddress{0x80, 1, 0}}) {
      Unit& u = id_of(d) < kSplit ? a : b;
      if (typed) {
        CHECK(reach(d, kReserved) && !u.last_was_registers && reach(d, kReserved + 0x1FFF) && !reach(d, kReserved + 0x2000) && !reach(d, kReserved - 1));
        CHECK(reach(d, kReservedRegisters) && u.last_was_registers);
        CHECK(reach(d, kInterrupts + 0x10040) && u.last_was_registers && !reach(d, kInterrupts) && !reach(d, kInterrupts + 0x20000) && reach(d, kMessageFrame + 0x40));
      }
      CHECK(reach(d, kHartInterrupts) && reach(d, kHartInterrupts + 0x1FFC) && !reach(d, kHartInterrupts + 0x2000));
    }
    // Requests from behind the bridge carry ids of the bridge, which follow the function that the firmware has there.
    CHECK(reach({3, 0, 0}, kernel_memory) && reach({2, 0, 0}, kernel_memory) && !reach(kOldSound, kernel_memory));
    claim_device_dma(kOldSound);
    CHECK(reach({3, 0, 0}, kernel_memory));
    claim_device_dma(kOldNic);
    CHECK(!reach({3, 0, 0}, kernel_memory) && !reach({2, 0, 0}, kernel_memory) && !reach(kOldNic, kernel_memory));

    claim_device_dma(kDisk);
    CHECK(!reach(kDisk, kernel_memory) && reach(kGpu, kernel_memory) && protection.firmware_functions() == 3 && protection.access(kDisk) == DmaAccess::DeviceMemory);
    release_device_dma(kDisk);
    release_device_dma(kDisk);
    CHECK(reach(kDisk, kernel_memory) && protection.firmware_functions() == 4 && protection.access(kDisk) == DmaAccess::Everything);
    claim_device_dma(kDisk);
    CHECK(!reach(kDisk, kernel_memory));
    // One in a run of ids that all had the same access so far.
    const PciAddress later{0x40, 1, 2}, beside{0x40, 1, 3};
    CHECK(!reach(later, kernel_memory) && !reach(beside, kernel_memory));
    release_device_dma(later);
    CHECK(reach(later, kernel_memory) && !reach(beside, kernel_memory));
    claim_device_dma(later);
    CHECK(!reach(later, kernel_memory) && !reach(beside, kernel_memory));

    // Memory of devices: there from the allocation to the freeing, to the byte of its pages.
    for (const uint64_t bytes : {uint64_t{100}, uint64_t{4096}, uint64_t{20000}, uint64_t{100000}, 3 * kMiB, 5 * kMiB + 4096}) {
      for (const bool anywhere : {false, true}) {
        uint8_t* p = static_cast<uint8_t*>(anywhere ? m.allocator.allocate_device(bytes, 4096) : m.allocator.allocate_dma(bytes, 64));
        CHECK(p);
        if (!p) continue;
        for (uint64_t o = 0; o < bytes; o += 4096) CHECK(reach(kDisk, at(p) + o) && reach({0x80, 1, 0}, at(p) + o));
        CHECK(reach(kDisk, at(p) + bytes - 1) && protection.reachable(at(p)));
        if (typed) CHECK(!a.last_was_registers);
        m.allocator.deallocate(p);
        m.allocator.trim();
        for (uint64_t o = 0; o < bytes; o += 4096) CHECK(!reach(kDisk, at(p) + o) && !reach({0x80, 1, 0}, at(p) + o));
        CHECK(!protection.reachable(at(p)));
      }
    }
    CHECK(m.allocator.device_bytes() == 0);

    // What was refused is noted by the PCI function, and more than fits is said to be lost.
    IommuFault fault;
    bool lost = false, any_lost = false;
    const auto drain = [&] {
      any_lost = false;
      for (;;) {
        lost = false;
        const bool found = protection.next_fault(&fault, &lost);
        any_lost |= lost;
        if (!found && !lost) return;
      }
    };
    watch = false;
    drain();
    CHECK(a.held == 0 && b.held == 0);
    const auto expect = [&](bool writes) {
      lost = false;
      CHECK(protection.next_fault(&fault, &lost) && !lost && fault.request && fault.pci && fault.write == writes && (fault.address & ~uint64_t{4095}) == kernel_memory);
    };
    CHECK(!reach(kDisk, kernel_memory + 0x10) && !reach(kPlugged, kernel_memory, false) && !reach({0x80, 1, 0}, kernel_memory));
    expect(true);
    CHECK(fault.requester == id_of(kDisk) && fault.stream == stream(kDisk));
    expect(false);
    CHECK(fault.requester == id_of(kPlugged));
    expect(true);
    CHECK(fault.requester == id_of({0x80, 1, 0}));
    CHECK(!protection.next_fault(&fault, &lost) && a.held == 0);
    for (int round = 0; round < 3; ++round) {
      for (int i = 0; i < 3000; ++i) (void)reach(kDisk, kernel_memory);
      drain();
      CHECK(any_lost);
      CHECK(!reach(kDisk, kernel_memory));
      expect(true);
    }
    drain();
    CHECK(a.held == 0 && !protection.broken());
    watch = true;

    // Several cores allocate, use and free device memory at the same time; nothing is reachable after it was freed.
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        t_core = t + 1;
        uint32_t seed = t + 7;
        for (int i = 0; i < 100; ++i) {
          seed = seed * 1103515245 + 12345;
          const uint64_t bytes = 20000 + (seed >> 8) % (i % 16 ? 200000 : 3 * kMiB);
          void* p = i & 1 ? m.allocator.allocate_device(bytes, 4096) : m.allocator.allocate_dma(bytes, 4096);
          if (!p) continue;
          CHECK(reach(kDisk, at(p)) && reach(kDisk, at(p) + bytes - 1));
          m.allocator.deallocate(p);
          const PciAddress own{0x20, static_cast<uint8_t>(t), 0};
          release_device_dma(own);
          CHECK(reach(own, kernel_memory));
          claim_device_dma(own);
          CHECK(!reach(own, kernel_memory));
        }
      });
    }
    for (std::thread& t : threads) t.join();
    CHECK(m.allocator.device_bytes() == 0 && !protection.broken());

    CHECK(m.allocator.set_device_memory_observer(nullptr));
    protection.stop();
    CHECK(!protection.on() && a.passing() && b.passing() && reach(kDisk, kernel_memory));
    // ... and once more, as after a suspend.
    seen[0] = seen[1] = false;
    CHECK(protection.start(m.description()) == Result::On && !reach(kPlugged, kernel_memory) && reach(kDisk, kernel_memory));
    protection.stop();
  }
  a.after_write = b.after_write = {};
  m.allocator.deallocate(reinterpret_cast<void*>(kernel_memory));
  m.allocator.trim();
  printf("  %s: %s\n", what, g_failed == before ? "ok" : "FAILED");
}

void test_arm(void* low, void* high, uint64_t bytes, Smmu::Options options, const char* what) {
  Machine m(low, high, bytes);
  Smmu a(kA, options), b(kB, options), c(kC, options);
  alignas(4096) static uint8_t empty[4096];
  a.left_translating(at(empty));
  b.left_aborting();
  c.left_aborting();
  const uint32_t output = options.two_levels && options.id_bits > 17 ? 0x20000 : 0, platform = output + kSplit + 0x40;
  Iort t;
  const uint32_t ua = t.smmu(kA, 0, options.one_page ? 2 : 0), ub = t.smmu(kB, 0, options.one_page ? 2 : 0), uc = t.smmu(kC, 0, options.one_page ? 2 : 0);
  t.node(0, Bytes(8), {});
  t.root_complex(0, {{0, kSplit, output, ua}, {kSplit, 0x10000 - kSplit, 0, ub}});
  t.root_complex(1, {{0, 0x10000, 0, uc}});
  t.component({{0, 0x110, platform, ua}});
  t.reserved(kReserved, 0x2000, 5);
  t.reserved(kReservedRegisters, 0x1000, 1);
  m.iort = t.bytes;
  test_protection(m, a, b, c, output, platform, Kind::SmmuV3, what);
  // A device that claims its address is translated already, where a unit can be asked for translations at all.
  if (!options.ats) return;
  DmaProtection protection(m.allocator, m.cpu);
  const Result again = protection.start(m.description());
  if (again != Result::On) printf("  again: %d, %llu free\n", static_cast<int>(again), static_cast<unsigned long long>(m.allocator.free_bytes()));
  CHECK(again == Result::On && !a.reach_translated(output + id_of(kPlugged), 0x1000) && !a.reach_translated(output + id_of(kDisk), 0x1000));
  protection.stop();
}

void test_riscv(void* low, void* high, uint64_t bytes, Riscv::Options options, const char* what) {
  Machine m(low, high, bytes);
  Riscv a(kA, options), b(kB, options), c(kC, options);
  alignas(4096) static uint8_t empty[4096];
  a.left_translating(at(empty));                            // (the others are off, which stops everything)
  const uint32_t output = options.shapes & 16 ? 0x20000 : 0, platform = output + kSplit + 0x40;
  Rimt t;
  const uint32_t ua = t.unit(kA), ub = t.unit(kB), uc = t.unit(kC);
  t.root_complex(0, {{0, kSplit, output, ua}, {kSplit, 0x10000 - kSplit, 0, ub}});
  t.root_complex(1, {{0, 0x10000, 0, uc}});
  t.component({{0, 0x110, platform, ua}});
  m.rimt = t.bytes;
  test_protection(m, a, b, c, output, platform, Kind::RiscV, what);
}

// RISC-V without a RIMT, as QEMU has it: the unit is a PCI function.
void test_riscv_in_pci(void* low, void* high, uint64_t bytes, bool listed) {
  Machine m(low, high, bytes);
  Riscv unit(kA, {});
  const PciAddress self{0, 9, 0};
  m.bus.add(self, 8, 6, false);
  m.bus.functions.back().bar = kA;
  m.bus.functions.back().command = 0;
  DmaProtection protection(m.allocator, m.cpu);
  DmaProtection::Machine d = m.description();
  CHECK(protection.start(d) == Result::NoUnits);             // (the class code means something else on other machines)
  Rimt t;
  if (listed) {
    const uint32_t u = t.unit(0, true, id_of(self));
    t.root_complex(0, {{0, 0x10000, 0, u}});
    m.rimt = t.bytes;
    d = m.description();
  } else {
    d.riscv_unit_in_pci = true;
  }
  const uint64_t kernel_memory = at(m.allocator.allocate(4096));
  CHECK(protection.start(d) == Result::On && (m.bus.read32(self, 4) & 6) == 6);
  CHECK(unit.reach(id_of(kGpu), kernel_memory) && !unit.reach(id_of(kPlugged), kernel_memory) && unit.reach(id_of(kPlugged), kHartInterrupts));
  protection.stop();
  CHECK(unit.passing());
  m.allocator.deallocate(reinterpret_cast<void*>(kernel_memory));
}

// A unit that stops answering must not let freed memory be used again, and one that never answers must not keep the machine from starting.
void test_stuck(void* low, void* high, uint64_t bytes, bool arm) {
  for (int how = 0; how < (arm ? 3 : 2); ++how) {
    Machine m(low, high, bytes);
    Smmu smmu(kA, {});
    Riscv riscv(kB, {});
    Unit& unit = arm ? static_cast<Unit&>(smmu) : riscv;
    Iort iort;
    Rimt rimt;
    if (arm) { const uint32_t u = iort.smmu(kA); iort.root_complex(0, {{0, 0x10000, 0, u}}); m.iort = iort.bytes; }
    else { const uint32_t u = rimt.unit(kB); rimt.root_complex(0, {{0, 0x10000, 0, u}}); m.rimt = rimt.bytes; }
    DmaProtection* protection = new DmaProtection(m.allocator, m.cpu);   // (what a hung unit may still look at is not freed)
    if (how == 1) {                                          // never answers
      if (arm) smmu.left_aborting();
      unit.frozen = true;
      CHECK(protection->start(m.description()) == Result::Stuck && !protection->on());
      continue;
    }
    CHECK(protection->start(m.description()) == Result::On && m.allocator.set_device_memory_observer(protection));
    if (how == 2) {                                          // says that a command was wrong
      smmu.break_command_queue();
      IommuFault fault;
      bool lost = false;
      CHECK(protection->next_fault(&fault, &lost) && !fault.request && fault.reason == SmmuV3Unit::kGlobalError && protection->broken());
      CHECK(!protection->next_fault(&fault, &lost));
      CHECK(m.allocator.set_device_memory_observer(nullptr));
      continue;
    }
    void* p = m.allocator.allocate_dma(64 * 1024, 4096);
    CHECK(p);
    const uint64_t held = m.allocator.device_bytes();
    unit.frozen = true;
    m.allocator.deallocate(p);
    CHECK(protection->broken() && m.allocator.device_bytes() == held);
    unit.frozen = false;
    CHECK(m.allocator.set_device_memory_observer(nullptr));
    protection->stop();
    CHECK(unit.passing());
  }
}

void test_refusals(void* low, void* high, uint64_t bytes) {
  const auto start = [&](const Bytes& iort, const Bytes& rimt, uint64_t memory_end = 0) {
    Machine m(low, high, bytes);
    m.iort = iort;
    m.rimt = rimt;
    DmaProtection::Machine d = m.description();
    if (memory_end) d.memory_end = memory_end;
    const uint64_t free = m.allocator.free_bytes();
    Result r;
    {
      DmaProtection p(m.allocator, m.cpu);
      r = p.start(d);
      CHECK(p.on() == (r == Result::On));
      p.stop();
    }
    m.allocator.trim();
    const uint64_t left = m.allocator.free_bytes();
    if (left + 256 * 1024 < free) printf("  result %d: %llu bytes are gone\n", static_cast<int>(r), static_cast<unsigned long long>(free - left)), ++g_failed;
    return r;
  };
  const auto arm = [&](Smmu::Options o, uint32_t output = 0, uint64_t memory_end = 0) {
    Smmu unit(kA, o);
    unit.left_aborting();
    Iort t;
    const uint32_t u = t.smmu(kA);
    t.root_complex(0, {{0, 0x10000, output, u}});
    const Result r = start(t.bytes, {}, memory_end);
    CHECK(unit.passing());
    return r;
  };
  CHECK(arm({}) == Result::On);
  CHECK(arm({.stage1 = false, .stage2 = false}) == Result::Unsupported);
  CHECK(arm({.id_bits = 32}, 0x7FFF0000) == Result::Unsupported);              // ids that no table of sensible size covers
  CHECK(arm({.id_bits = 12}) == Result::Unsupported);                          // the tables promise ids that the unit does not take
  CHECK(arm({.stage1 = false, .stage2 = true, .size_code = 3}, 0, uint64_t{1} << 40) == Result::Unsupported);   // memory beyond its 39 bits
  CHECK(arm({.stage1 = false, .stage2 = true, .size_code = 0}, 0, uint64_t{1} << 32) == Result::On);
  const auto riscv = [&](Riscv::Options o, uint64_t memory_end = 0) {
    Riscv unit(kA, o);
    Rimt t;
    const uint32_t u = t.unit(kA);
    t.root_complex(0, {{0, 0x10000, 0, u}});
    const Result r = start({}, t.bytes, memory_end);
    CHECK(unit.passing());
    return r;
  };
  CHECK(riscv({.first39 = false, .first48 = false}) == Result::Unsupported);
  CHECK(riscv({.big_endian = true}) == Result::Unsupported);
  CHECK(riscv({.shapes = 1 << 2}) == Result::Unsupported);                     // one level is not enough for all ids
  CHECK(riscv({.first48 = false}, uint64_t{1} << 39) == Result::Unsupported);
  CHECK(riscv({.first48 = false, .second39 = true}, uint64_t{1} << 39) == Result::On);
  CHECK(riscv({.shapes = 1 << 4}) == Result::On);

  // Old units are turned off, alone or beside a new one.
  OldSmmu old(kOld);
  Iort only;
  const uint32_t o = only.old_smmu(kOld);
  only.root_complex(0, {{0, 0x10000, 0, o}});
  CHECK(!old.passing() && start(only.bytes, {}) == Result::Unsupported && old.passing());
  OldSmmu second(kOld);
  Smmu unit(kA, {});
  Iort both;
  const uint32_t o2 = both.old_smmu(kOld), u2 = both.smmu(kA);
  both.root_complex(0, {{0, 0x100, 0, u2}, {0x100, 0xFF00, 0, o2}});
  Machine m(low, high, bytes);
  m.iort = both.bytes;
  DmaProtection p(m.allocator, m.cpu);
  CHECK(p.start(m.description()) == Result::On && p.old_units() == 1 && p.unit_count() == 1 && second.passing());
  CHECK(p.access(kPlugged) == DmaAccess::Everything && p.access({0, 8, 0}) == DmaAccess::DeviceMemory);   // (behind the old one; behind the new one)
  claim_device_dma(kOldNic);                                 // (no table has it)
  p.stop();
  m.mapper.refuse = true;
  CHECK(p.start(m.description()) == Result::NoRegisters);
}

void test_page_table(void* low, void* high, uint64_t bytes, IommuPageFormat format) {
  Machine m(low, high, bytes);
  IommuPageTable t;
  t.initialize(format, IommuPageTable::allocate_root(m.allocator, format));
  CHECK(!format.wide_root || (t.root() & 0x3FFF) == 0);
  using R = IommuPageTable::Result;
  const auto map = [&](uint64_t base, uint64_t length) {
    R r;
    while ((r = t.map(base, length)) == R::NeedsTables) t.add_table(IommuPageTable::allocate_table(m.allocator));
    return r;
  };
  CHECK(map(0x1000, 0x1000) == R::Done && t.is_mapped(0x1FFF) && !t.is_mapped(0x2000) && !t.is_mapped(0xFFF));
  CHECK(map(t.limit(), 0x1000) == R::BadRange && map(t.limit() - 0x1000, 0x2000) == R::BadRange);
  CHECK(map(t.limit() - 0x1000, 0x1000) == R::Done && t.is_mapped(t.limit() - 1) && t.unmap(t.limit() - 0x1000, 0x1000) && !t.is_mapped(t.limit() - 1));
  const uint64_t a = 8 * kMiB - 0x3000, length = 0x3000 + 4 * kMiB + 0x5000;
  CHECK(map(a, length) == R::Done && !t.is_mapped(a - 1) && !t.is_mapped(a + length));
  for (uint64_t o = 0; o < length; o += kPage) CHECK(t.is_mapped(a + o));
  CHECK(map(a, length) == R::Done && !t.unmap(8 * kMiB, 0x1000) && t.is_mapped(8 * kMiB) && t.unmap(a, length));
  for (uint64_t o = 0; o < length; o += kPage) CHECK(!t.is_mapped(a + o));
  t.shutdown(m.allocator);
}

struct Collected final : IIommuTopologyVisitor, IDoorbellVisitor {
  std::vector<IommuRoute> routes;
  std::vector<std::pair<uint64_t, uint64_t>> reserved, doorbells;
  void route(const IommuRoute& r) override { routes.push_back(r); }
  void reserved_memory(uint64_t b, uint64_t n, bool) override { reserved.push_back({b, n}); }
  void doorbell(uint64_t b, uint64_t n) override { doorbells.push_back({b, n}); }
};

void check_tables(const Bytes& iort, const Bytes& rimt, const Bytes& madt) {
  DmaRemappingUnit units[4];
  const uint32_t count = find_stream_units(view(iort), view(rimt), units);
  CHECK(count <= 4);
  Collected c;
  visit_stream_tables(view(iort), view(rimt), ArrayView<const DmaRemappingUnit>(units, count), c);
  visit_interrupt_doorbells(view(madt), c);
  for (const IommuRoute& r : c.routes) CHECK(r.unit < count && r.first <= r.last && r.last_stream() >= r.stream && (!r.pci || r.last <= 0xFFFF));
  for (const auto& [base, length] : c.reserved) CHECK(length != 0 && base + length > base);
  for (const auto& [base, length] : c.doorbells) CHECK(length != 0 && base + length > base);
}

void test_tables(void* low, void* high, uint64_t bytes) {
  Iort i;
  const uint32_t ui = i.smmu(0x1000000, 1, 2), old = i.old_smmu(0x2000000), its = i.node(0, Bytes(8), {});
  i.root_complex(0, {{0x100, 0x80, 0x5000, ui}, {0x200, 0x10, 0, old}, {0x300, 0x10, 0, its}, {0xFFF0, 0x20, 0x9000, ui}, {0x10000, 1, 0, ui}});
  i.component({{7, 4, 0x77, ui, 1}});
  i.reserved(0x5000, 0x3000, 5);
  Rimt r;
  const uint32_t ur = r.unit(0x3000000);
  r.root_complex(3, {{0, 0x10000, 0x10000, ur}});
  Machine m(low, high, bytes);
  DmaRemappingUnit units[4];
  CHECK(find_stream_units(view(i.bytes), view(r.bytes), units) == 3);
  CHECK(units[0].kind == Kind::SmmuV3 && units[0].base == 0x1000000 && units[0].flags == (DmaRemappingUnit::kCoherentWalks | DmaRemappingUnit::kOnePage));
  CHECK(units[1].kind == Kind::SmmuV2 && units[1].base == 0x2000000 && units[2].kind == Kind::RiscV && units[2].base == 0x3000000);
  Collected c;
  visit_stream_tables(view(i.bytes), view(r.bytes), ArrayView<const DmaRemappingUnit>(units, 3), c);
  CHECK(c.routes.size() == 4 && c.reserved.size() == 1 && c.reserved[0].first == 0x5000 && c.reserved[0].second == 0x3000);
  if (c.routes.size() == 4) {
    CHECK(c.routes[0].first == 0x100 && c.routes[0].last == 0x17F && c.routes[0].stream == 0x5000 && c.routes[0].last_stream() == 0x507F && c.routes[0].pci && c.routes[0].unit == 0);
    CHECK(c.routes[1].last == 0xFFFF && c.routes[1].last_stream() == 0x900F);
    CHECK(!c.routes[2].pci && c.routes[2].stream == 0x77 && c.routes[2].last_stream() == 0x77);
    CHECK(c.routes[3].segment == 3 && c.routes[3].unit == 2 && c.routes[3].stream == 0x10000 && c.routes[3].last == 0xFFFF);
  }
  for (const Bytes* t : {&i.bytes, &r.bytes, &m.madt}) {
    const auto check = [&](const Bytes& changed) { check_tables(t == &i.bytes ? changed : i.bytes, t == &r.bytes ? changed : r.bytes, t == &m.madt ? changed : m.madt); };
    for (size_t n = 0; n <= t->size(); ++n) check(Bytes(t->begin(), t->begin() + static_cast<long>(n)));
    for (size_t bit = 0; bit < t->size() * 8; ++bit) {
      Bytes flipped = *t;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      check(flipped);
    }
  }
}

}  // namespace

int main() {
  run_interrupt_masking_as_a_process();
  constexpr uint64_t kBytes = 64 * kMiB;
  void* low = map_at(0x30000000ull, kBytes);
  void* high = map_at(0x300000000ull, kBytes);
  if (!low || !high) {
    printf("cannot map memory at the needed addresses here; skipped\n");
    return 0;
  }
  test_tables(low, high, kBytes);
  test_page_table(low, high, kBytes, {Entries::ArmStage1, 4, true, true, 48, false});
  test_page_table(low, high, kBytes, {Entries::ArmStage1, 4, true, true, 40, false});
  test_page_table(low, high, kBytes, {Entries::ArmStage2, 3, true, false, 39, false});
  test_page_table(low, high, kBytes, {Entries::RiscV, 4, true, true, 47, false});
  test_page_table(low, high, kBytes, {Entries::RiscV, 3, true, true, 39, true});

  test_arm(low, high, kBytes, {}, "SMMUv3");
  test_arm(low, high, kBytes, {.stage2 = true, .coherent = false, .hypervisor = true, .stall_model = 0, .size_code = 6}, "SMMUv3, past the caches, may hold requests");
  test_arm(low, high, kBytes, {.stage1 = false, .stage2 = true}, "SMMUv3, stage 2 with four levels");
  test_arm(low, high, kBytes, {.stage1 = false, .stage2 = true, .stall_model = 2, .size_code = 2}, "SMMUv3, stage 2 with three levels, holds requests");
  test_arm(low, high, kBytes, {.ats = false, .stall_model = 2, .size_code = 1}, "SMMUv3, holds requests, 36 bits");
  test_arm(low, high, kBytes, {.two_levels = false, .one_page = true, .id_bits = 16, .command_bits = 5, .event_bits = 4}, "SMMUv3, one table, short queues");
  test_riscv(low, high, kBytes, {}, "RISC-V");
  test_riscv(low, high, kBytes, {.long_contexts = true}, "RISC-V, long contexts");
  test_riscv(low, high, kBytes, {.first48 = false, .shapes = 1 << 3}, "RISC-V, Sv39, two levels");
  test_riscv(low, high, kBytes, {.first39 = false, .first48 = false, .second39 = true, .second48 = true}, "RISC-V, second stage");
  test_riscv(low, high, kBytes, {.first39 = false, .first48 = false, .second39 = true, .long_contexts = true, .shapes = 1 << 4, .physical = 39}, "RISC-V, second stage, Sv39x4");
  test_riscv_in_pci(low, high, kBytes, false);
  test_riscv_in_pci(low, high, kBytes, true);
  test_stuck(low, high, kBytes, true);
  test_stuck(low, high, kBytes, false);
  test_refusals(low, high, kBytes);
  printf(g_failed ? "IommuStreamTest: %d FAILED\n" : "IommuStreamTest: passed\n", g_failed.load());
  return g_failed != 0;
}
