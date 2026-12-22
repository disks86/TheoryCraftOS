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

// Host test model of the Rockchip IOMMU (v2) in front of one RKNN NPU core, written from docs/Hardware/Rockchip/RknnNpu.md section 9.2 independently of
// the driver (it packs and unpacks addresses itself): one or two MMU instances with their registers, the stall / paging / fault state machine, and the
// translation a device model needs: translate() walks the tables the driver built, in the host memory of a drivertest::DmaArena, and raises a page fault
// on the shared interrupt line when the driver got them wrong.
//
// Every register write is added to the EventLog as "<name>[<instance>] w <offset> <value>" ("iommu0[0] w 0x8 0x2"), a whole-cache flush also as
// "<name>[<i>] zap-all" and a one-line flush as "<name>[<i>] zap <iova>".
//
// Thread-safe. The interrupt line is raised with the model unlocked, so the driver's routine may write registers from inside it.
#pragma once
#include <stdint.h>
#include <string.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeRknnIommu {
 public:
  struct Write {
    uint32_t instance;
    uint32_t offset;
    uint32_t value;
    bool operator==(const Write& other) const { return instance == other.instance && offset == other.offset && value == other.value; }
  };

  // `instances` is 1 or 2. `lines` / `line`: where interrupts are raised (nullptr: nowhere; the raw status is still set).
  FakeRknnIommu(std::string name, uint32_t instances, DmaArena& arena, EventLog* log = nullptr, FakeInterruptLines* lines = nullptr, uint32_t line = 0)
      : name_(std::move(name)), arena_(arena), log_(log), lines_(lines), line_(line) {
    for (uint32_t i = 0; i < instances && i < 2; ++i) instances_.push_back(std::make_unique<Instance>(*this, i));
  }

  // --- Failure switches (set before the driver call they should break).
  bool never_stalls = false;            // COMMAND 2 is ignored
  bool reset_never_completes = false;   // COMMAND 6 leaves DTE_ADDR as it is
  bool reset_is_slow = false;           // COMMAND 6 clears DTE_ADDR only on the second read after it
  bool dte_readback_wrong = false;      // DTE_ADDR reads back with a bit flipped
  bool paging_never_enables = false;    // COMMAND 0 is ignored
  bool paging_never_disables = false;   // COMMAND 1 is ignored
  bool stall_never_ends = false;        // COMMAND 3 is ignored
  bool dead = false;                    // every read is all-ones, writes are dropped (no clock or no power)
  // translate() found pages that are mapped but not adjacent in host memory (not a driver error; the device model cannot use one pointer for them).
  bool crossed_noncontiguous = false;
  // translate() was asked while paging was off (the NPU would have used the IOVA as a physical address).
  uint32_t accesses_without_paging = 0;

  hardware::driver::IRegisterSpace& instance(uint32_t index) { return *instances_.at(index); }
  uint32_t instance_count() const { return static_cast<uint32_t>(instances_.size()); }

  // The host memory behind [iova, iova + bytes) as the NPU would reach it, or nullptr: paging is off, or a page is not mapped, lacks the permission, or
  // points outside live device memory. In the last three cases a page fault is raised (PAGE_FAULT_ADDR, STATUS bits 1 and 5, raw interrupt bit 0, the line).
  uint8_t* translate(uint32_t iova, uint32_t bytes, bool write) {
    uint8_t* first = nullptr;
    uint32_t fault_at = 0;
    bool fault = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      const State& s = instances_.at(0)->state;
      if (dead || !s.paging) {
        ++accesses_without_paging;
        return nullptr;
      }
      if (bytes == 0) return nullptr;
      const uint64_t end = uint64_t{iova} + bytes;
      uint64_t expected_next = 0;
      for (uint64_t page = iova & ~uint64_t{0xFFF}; page < end; page += 0x1000) {
        uint64_t physical = 0;
        if (page > 0xFFFFFFFFu || !walk(s.dte, static_cast<uint32_t>(page), write, &physical)) {
          fault = true;
          fault_at = page > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(page < iova ? iova : page);
          break;
        }
        const uint64_t from = page < iova ? iova : page;
        const uint64_t to = end < page + 0x1000 ? end : page + 0x1000;
        if (!arena_.device_range_ok(physical + (from - page), to - from)) {
          fault = true;   // the entry points at memory that is not (or no longer) device memory: on hardware a wild read; here reported as a fault
          fault_at = static_cast<uint32_t>(from);
          ++wild_entries_;
          break;
        }
        if (!first) {
          first = reinterpret_cast<uint8_t*>(physical + (iova - page));
        } else if (physical != expected_next) {
          crossed_noncontiguous = true;
          return nullptr;
        }
        expected_next = physical + 0x1000;
      }
      if (fault) {
        for (auto& instance : instances_) {
          State& state = instance->state;
          state.fault = true;
          state.fault_write = write;
          state.fault_address = fault_at;
          state.raw |= 1u;
        }
        ++faults_;
      }
    }
    if (!fault) return first;
    raise_if_pending();
    return nullptr;
  }
  // The bus error interrupt (raw status bit 1).
  void inject_bus_error() {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      for (auto& instance : instances_) instance->state.raw |= 2u;
    }
    raise_if_pending();
  }
  // Puts instance `index` into the state a firmware may leave: paging on with a page fault pending.
  void leave_stale_fault(uint32_t index, uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    State& s = instances_.at(index)->state;
    s.paging = true;
    s.fault = true;
    s.fault_address = address;
  }

  // --- State and history.
  bool paging(uint32_t index = 0) const { return locked(index).paging; }
  bool stalled(uint32_t index = 0) const { return locked(index).stall; }
  bool fault_active(uint32_t index = 0) const { return locked(index).fault; }
  uint32_t dte(uint32_t index = 0) const { return locked(index).dte; }
  uint32_t interrupt_mask(uint32_t index = 0) const { return locked(index).mask; }
  uint32_t raw_interrupts(uint32_t index = 0) const { return locked(index).raw; }
  uint32_t auto_gating(uint32_t index = 0) const { return locked(index).auto_gating; }
  uint32_t faults() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return faults_;
  }
  // Entries that were valid but pointed outside live device memory.
  uint32_t wild_entries() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return wild_entries_;
  }
  // The directory the IOMMU is pointed at, as a physical address (DTE_ADDR unpacked).
  uint64_t directory(uint32_t index = 0) const { return unpack(locked(index).dte); }
  // The two instances of a core's IOMMU must always be programmed alike: true if they are (or there is one).
  bool programmed_identically() const {
    std::lock_guard<std::mutex> guard(mutex_);
    if (instances_.size() < 2) return true;
    const State& a = instances_[0]->state;
    const State& b = instances_[1]->state;
    return a.dte == b.dte && a.paging == b.paging && a.stall == b.stall && a.mask == b.mask && a.auto_gating == b.auto_gating;
  }
  std::vector<Write> writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return writes_;
  }
  bool wrote_exactly(const std::vector<Write>& wanted, uint64_t from = 0) const {
    const std::vector<Write> all = writes();
    if (all.size() < from || all.size() - from != wanted.size()) return false;
    for (uint64_t i = 0; i < wanted.size(); ++i)
      if (!(all[from + i] == wanted[i])) return false;
    return true;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    writes_.clear();
  }
  std::vector<uint32_t> zapped_lines(uint32_t index = 0) const {
    std::vector<uint32_t> out;
    for (const Write& w : writes())
      if (w.instance == index && w.offset == 0x10) out.push_back(w.value);
    return out;
  }
  void dump_writes() const {
    for (const Write& w : writes()) fprintf(stderr, "  %s[%u] w %s %s\n", name_.c_str(), w.instance, hex(w.offset).c_str(), hex(w.value).c_str());
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  struct State {
    uint32_t dte = 0, mask = 0, raw = 0, auto_gating = 0, fault_address = 0;
    bool paging = false, stall = false, fault = false, fault_write = false;
    uint32_t slow_reset_reads = 0;   // DTE_ADDR reads still to answer the old value
    uint32_t dte_after_reset = 0;
  };
  class Instance final : public hardware::driver::IRegisterSpace {
   public:
    Instance(FakeRknnIommu& owner, uint32_t index) : owner_(owner), index_(index) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override { return owner_.read(index_, offset, bytes); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override { owner_.write(index_, offset, bytes, value); }
    uint64_t length() const override { return 0x100; }
    State state;

   private:
    FakeRknnIommu& owner_;
    uint32_t index_;
  };

  // The v2 packing, from the document's table: bits 31:12 as they are, 11:8 = address bits 35:32, 7:4 = address bits 39:36.
  static uint64_t unpack(uint32_t entry) { return uint64_t{entry & 0xFFFFF000u} | (uint64_t{(entry >> 8) & 0xF} << 32) | (uint64_t{(entry >> 4) & 0xF} << 36); }

  State locked(uint32_t index) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return instances_.at(index)->state;
  }
  bool read_entry(uint64_t table, uint32_t index, uint32_t* entry) const {
    if (!arena_.device_range_ok(table, 0x1000)) return false;
    memcpy(entry, reinterpret_cast<const uint8_t*>(table) + 4 * index, 4);
    return true;
  }
  // (mutex_ held) The physical page behind `page`, if both entries are valid, the tables are live device memory and the permission is there.
  bool walk(uint32_t dte_register, uint32_t page, bool write, uint64_t* physical) const {
    uint32_t dte = 0, pte = 0;
    if (!read_entry(unpack(dte_register), page >> 22, &dte) || !(dte & 1u)) return false;
    if (!read_entry(unpack(dte), (page >> 12) & 0x3FF, &pte) || !(pte & 1u)) return false;
    if (!(pte & (write ? 4u : 2u))) return false;
    *physical = unpack(pte);
    return true;
  }
  void raise_if_pending() {
    bool pending = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      for (auto& instance : instances_) pending |= (instance->state.raw & instance->state.mask) != 0;
    }
    if (pending && lines_) lines_->raise(line_);
  }
  void violation(const std::string& what) { violations_.push_back(name_ + ": " + what); }

  uint64_t read(uint32_t index, uint64_t offset, uint8_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3) != 0 || offset >= 0x100) {
      violation("read " + hex(offset) + " width " + std::to_string(bytes));
      return ~uint64_t{0};
    }
    if (dead) return 0xFFFFFFFFu;
    State& s = instances_[index]->state;
    switch (offset) {
      case 0x00:
        if (s.slow_reset_reads != 0 && --s.slow_reset_reads == 0) s.dte = s.dte_after_reset;
        return dte_readback_wrong ? s.dte ^ 0x00100000u : s.dte;
      case 0x04:
        return (s.paging ? 1u : 0) | (s.fault ? 2u : 0) | (s.stall ? 4u : 0) | (s.fault ? 0 : 8u) | 0x10u | (s.fault && s.fault_write ? 0x20u : 0) | (s.stall ? 0 : 0x80000000u);
      case 0x0C: return s.fault_address;
      case 0x14: return s.raw;
      case 0x1C: return s.mask;
      case 0x20: return s.raw & s.mask;
      case 0x24: return s.auto_gating;
      case 0x08: case 0x10: case 0x18: return 0;   // write-only
      default:
        violation("read of undefined register " + hex(offset));
        return 0;
    }
  }
  void write(uint32_t index, uint64_t offset, uint8_t bytes, uint64_t value64) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint32_t value = static_cast<uint32_t>(value64);
    if (bytes != 4 || (offset & 3) != 0 || offset >= 0x100) {
      violation("write " + hex(offset) + " width " + std::to_string(bytes));
      return;
    }
    writes_.push_back({index, static_cast<uint32_t>(offset), value});
    const std::string who = name_ + "[" + std::to_string(index) + "]";
    if (log_) log_->add(who + " w " + hex(offset) + " " + hex(value));
    if (dead) return;
    State& s = instances_[index]->state;
    switch (offset) {
      case 0x00: s.dte = value; s.slow_reset_reads = 0; break;
      case 0x08:
        switch (value) {
          case 0: if (!paging_never_enables) s.paging = true; break;
          case 1: if (!paging_never_disables) s.paging = false; break;
          case 2: if (!never_stalls && s.paging && !s.fault) s.stall = true; break;   // (a faulted instance never stalls; stall exists only with paging on)
          case 3: if (!stall_never_ends) s.stall = false; break;
          case 4: if (log_) log_->add(who + " zap-all"); break;
          case 5: s.fault = false; s.fault_write = false; break;
          case 6:
            if (reset_never_completes) break;
            s.paging = s.stall = s.fault = false;
            s.mask = 0;
            if (reset_is_slow) s.slow_reset_reads = 2, s.dte_after_reset = 0;
            else s.dte = 0;
            break;
          default: violation("unknown command " + hex(value));
        }
        break;
      case 0x10: if (log_) log_->add(who + " zap " + hex(value)); break;
      case 0x18: s.raw &= ~value; break;
      case 0x1C: s.mask = value & 3u; break;
      case 0x24: s.auto_gating = value; break;
      case 0x04: case 0x0C: case 0x14: case 0x20: violation("write to read-only register " + hex(offset)); break;
      default: violation("write to undefined register " + hex(offset));
    }
  }

  std::string name_;
  DmaArena& arena_;
  EventLog* log_;
  FakeInterruptLines* lines_;
  uint32_t line_;
  mutable std::mutex mutex_;
  std::vector<std::unique_ptr<Instance>> instances_;
  std::vector<Write> writes_;
  std::vector<std::string> violations_;
  uint32_t faults_ = 0, wild_entries_ = 0;
};

}  // namespace drivertest
