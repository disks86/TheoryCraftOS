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

// Host tests only: a model of a Mali Utgard GPU's register region (Mali-400, Mali-450 or Mali-470), written from docs/Hardware/Arm/MaliUtgard.md and
// MaliUtgard.Registers.md, not from the driver. It is an IRegisterSpace over the whole region (the driver gives each unit a RegisterWindow of it) and
// behaves as the document says the units do; what the document does not say is listed below and can be switched.
//
// Assumptions of this model (the document is silent or unverified on these):
//   - Command completion is immediate unless a switch delays it: a PMU command raises INT_RAWSTAT bit 0 at once (pmu_stuck: never), an L2 command keeps
//     COMMAND_BUSY for `l2_busy_reads` reads of STATUS (l2_stuck: forever), an MMU stall takes effect at once (mmu_stall_stuck: never), a GP or PP
//     soft reset completes at once (gp_soft_reset_stuck / pp_soft_reset_stuck: never), STOP_BUS stops the bus at once (bus_stop_stuck: never), and a
//     hard reset makes PERF_CNT_0_LIMIT ignore writes for `hard_reset_probes` write/read pairs (hard_reset_stuck: forever).
//   - Mali-400's PMU raises no completion for a power-down that leaves every domain off (7.3); every other command completes.
//   - A unit whose PMU domain is off answers reads with 0 and drops writes; such an access is a violation. Without a PMU every domain is on.
//   - Registers outside the units of 4.1 and absent units (a PP that is not built in) answer 0 and drop writes; an access is a violation, except the
//     DTE_ADDR of an absent PP MMU slot of the layout: the probe of 7.2 writes and reads it to find out that nothing is there.
//   - Reads through the PP and PP MMU broadcast regions are violations: how they combine the units is unknown (6), so the driver must not use them.
//   - MMU HARD_RESET returns the MMU to: DTE_ADDR 0, paging off, no stall, no fault, interrupts masked and clear. DTE_ADDR keeps bits 31:12. A
//     DTE_ADDR write while paging is on and the MMU is neither stalled nor in the page-fault state is a violation (5.3).
//   - A GP or PP soft reset clears the processor's raw interrupts, then raises RESET_COMPLETED (the PP's raw register is then exactly 0x1000); the PP's
//     frame and write-back registers go back to their reset values (11.7: word 3 = 0x2, word 18 = 0x75, the rest 0). A hard reset does the same once
//     the scratch register holds again.
//   - Jobs complete only when the test says so (gp_complete, pp_complete) unless `auto_complete` is set, which finishes a job at its start command.
//   - INT_RAWSTAT of GP, PP and MMU: a written 1 sets the bit (5.1, 5.2, 5.3).
//   - Performance counters (5.1, 5.2, 5.4): a GP or PP counter whose ENABLE bit 0 is set restarts from 0 when its processor starts a job and, when the
//     job ends, adds the count the test gave its event (`gp_event_counts`, `pp_event_counts`); VALUE is read-only. Writing a counter's SRC while it is
//     enabled is a violation (5.1: the event is selected, then enabled). An L2 counter counts while its SRC is not 0 (`l2_tick`); writing VAL sets it.
//     Soft and hard resets leave the counter registers alone (the document does not say what they do to them).
#pragma once
#include <stdint.h>
#include <array>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"   // (the Model enumeration only)
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace drivertest {

class FakeMaliUtgardGpu final : public hardware::driver::IRegisterSpace {
 public:
  using Model = hardware::mali_utgard::Model;
  struct Access {
    uint64_t offset;
    uint32_t value;
    bool write;
  };
  struct Write {
    uint64_t offset;
    uint32_t value;
  };
  struct GpStart {
    uint32_t vs_start, vs_end, plbu_start, plbu_end, heap_start, heap_end, command;
  };
  struct PpStart {
    uint32_t pp;
    std::array<uint32_t, 23> frame;
    std::array<uint32_t, 36> wb;
  };

  // The region of a `model` GPU with the PPs of `pp_mask` built in. `pmu`: the PMU exists. Lengths follow 4.1.
  FakeMaliUtgardGpu(Model model, uint32_t pp_mask, bool pmu, EventLog* log = nullptr) : model_(model), pp_mask_(pp_mask), has_pmu_(pmu), log_(log) {
    length_ = model == Model::Mali400 ? 0x10000 : (pp_mask & 0xF0u) ? 0x30000 : 0x17100;
    gp_version = model == Model::Mali400 ? 0x0B070101u : model == Model::Mali450 ? 0x0D070100u : 0x0D070000u;
    pp_version = model == Model::Mali400 ? 0xCD070101u : model == Model::Mali450 ? 0xCF070100u : 0xCF080000u;
    pmu_off_ = pmu ? all_domains() : 0;   // everything off at power-on
    for (uint32_t i = 0; i < 3; ++i) l2_[i].size = 0x07110206u;   // 128-bit bus, 128 KiB, 4-way, 64-byte lines
    for (uint32_t i = 0; i < 8; ++i) reset_pp_frame(pp_[i]);
  }

  // Runs the jobs (tests/FakeMaliUtgardRenderer.hpp): called at the start command, under the model's lock, with the MMU's page directory. What it
  // returns is raised at once (a job with an executor completes at its start, like auto_complete).
  struct GpOutcome {
    uint32_t raw = 0;            // GP raw bits to raise (the END bits, or PLBU_OUT_OF_MEM alone to pause the PLBU, or error bits)
    uint32_t heap_pointer = 0;   // with PLBU_OUT_OF_MEM: where the allocation stopped (the end of the range)
  };
  struct DlbuState {
    uint32_t vbase = 0, fb_dim = 0, conf = 0, start = 0, pp_mask = 0;
  };
  class Executor {
   public:
    virtual ~Executor() = default;
    virtual GpOutcome run_gp(const GpStart& start, uint32_t dte) = 0;
    // UPDATE_PLBU_ALLOC while the PLBU waits for heap: the new range.
    virtual GpOutcome resume_gp(uint32_t heap_start, uint32_t heap_end, uint32_t dte) = 0;
    // PP `pp` starts (frame and WB words as written); returns the PP raw bits to raise.
    virtual uint32_t run_pp(const PpStart& start, uint32_t dte, const DlbuState& dlbu) = 0;
  };
  Executor* executor = nullptr;

  // --- Switches.
  bool auto_complete = false;
  bool pmu_stuck = false;
  uint32_t l2_busy_reads = 1;
  bool l2_stuck = false;
  bool mmu_stall_stuck = false;
  bool mmu_reset_stuck = false;
  bool mmu_paging_stuck = false;
  bool gp_soft_reset_stuck = false;
  bool pp_soft_reset_stuck = false;
  bool bus_stop_stuck = false;
  bool hard_reset_stuck = false;
  uint32_t hard_reset_probes = 2;
  uint32_t gp_version, pp_version;
  std::map<uint32_t, uint32_t> gp_event_counts, pp_event_counts;   // what one job adds to a counter counting that event

  // --- The IRegisterSpace.
  uint64_t length() const override { return length_; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3) != 0 || offset >= length_) {
      violation("read of " + std::to_string(bytes) + " bytes at " + hex(offset));
      return ~uint64_t{0} >> (64 - 8 * (bytes > 8 ? 8 : bytes ? bytes : 1));
    }
    const uint32_t value = read_locked(static_cast<uint32_t>(offset));
    accesses_.push_back({offset, value, false});
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3) != 0 || offset >= length_) {
      violation("write of " + std::to_string(bytes) + " bytes at " + hex(offset));
      return;
    }
    accesses_.push_back({offset, static_cast<uint32_t>(value), true});
    if (log_) log_->add("mali write " + hex(offset) + " " + hex(static_cast<uint32_t>(value)));
    write_locked(static_cast<uint32_t>(offset), static_cast<uint32_t>(value));
  }

  // --- What happened.
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  std::vector<Write> writes(uint64_t from = 0) const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<Write> out;
    for (uint64_t i = from; i < accesses_.size(); ++i)
      if (accesses_[i].write) out.push_back({accesses_[i].offset, accesses_[i].value});
    return out;
  }
  // The writes inside [base, base + bytes), offsets relative to base.
  std::vector<Write> writes_in(uint64_t base, uint64_t bytes, uint64_t from = 0) const {
    std::vector<Write> out;
    for (const Write& w : writes(from))
      if (w.offset >= base && w.offset - base < bytes) out.push_back({w.offset - base, w.value});
    return out;
  }
  uint64_t access_count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return accesses_.size();
  }
  uint64_t read_count(uint64_t offset) const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t n = 0;
    for (const Access& a : accesses_) n += !a.write && a.offset == offset;
    return n;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    accesses_.clear();
    violations_.clear();
  }

  // --- State for the test to look at or change.
  uint32_t pmu_off() const { std::lock_guard<std::mutex> g(mutex_); return pmu_off_; }
  void set_pmu_off(uint32_t off) { std::lock_guard<std::mutex> g(mutex_); pmu_off_ = off; }
  uint32_t l2_flushes(uint32_t l2) const { std::lock_guard<std::mutex> g(mutex_); return l2_[l2].flushes; }
  std::vector<uint32_t> l2_pages_cleared(uint32_t l2) const { std::lock_guard<std::mutex> g(mutex_); return l2_[l2].pages; }
  uint32_t l2_enable(uint32_t l2) const { std::lock_guard<std::mutex> g(mutex_); return l2_[l2].enable; }
  uint32_t l2_max_reads(uint32_t l2) const { std::lock_guard<std::mutex> g(mutex_); return l2_[l2].max_reads; }

  // MMU index: 0 = GP MMU, 1 + i = PP MMU i.
  struct MmuView {
    uint32_t dte;
    bool paging, stalled, fault;
    uint32_t int_mask, raw, zaps, resets;
  };
  MmuView mmu(uint32_t index) const {
    std::lock_guard<std::mutex> g(mutex_);
    const Mmu& m = mmu_[index];
    return {m.dte, m.paging, m.stalled, m.fault, m.int_mask, m.raw, m.zaps, m.resets};
  }
  // The MMU takes a page fault at `address` (5.3, 14): page-fault state, raw PAGE_FAULT, STATUS bus id and direction.
  void mmu_fault(uint32_t index, uint32_t address, bool write, uint32_t bus_id) {
    std::lock_guard<std::mutex> g(mutex_);
    Mmu& m = mmu_[index];
    m.fault = true;
    m.fault_address = address;
    m.fault_write = write;
    m.bus_id = bus_id & 0x1F;
    m.raw |= hardware::mali_utgard::reg::kMmuIntPageFault;
  }
  void mmu_bus_error(uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    mmu_[index].raw |= hardware::mali_utgard::reg::kMmuIntReadBusError;
  }

  std::vector<GpStart> gp_starts() const { std::lock_guard<std::mutex> g(mutex_); return gp_starts_; }
  std::vector<PpStart> pp_starts() const { std::lock_guard<std::mutex> g(mutex_); return pp_starts_; }
  bool gp_running() const { std::lock_guard<std::mutex> g(mutex_); return gp_.vs_active || gp_.plbu_active; }
  uint32_t gp_raw() const { std::lock_guard<std::mutex> g(mutex_); return gp_.raw; }
  uint32_t gp_mask() const { std::lock_guard<std::mutex> g(mutex_); return gp_.mask; }
  uint32_t gp_latched_heap_start() const { std::lock_guard<std::mutex> g(mutex_); return gp_.latched_start; }
  uint32_t gp_latched_heap_end() const { std::lock_guard<std::mutex> g(mutex_); return gp_.latched_end; }
  uint32_t gp_hard_resets() const { std::lock_guard<std::mutex> g(mutex_); return gp_.hard_resets; }
  uint32_t gp_soft_resets() const { std::lock_guard<std::mutex> g(mutex_); return gp_.soft_resets; }
  // The VS list ends (`vs`) and/or the PLBU list ends (`plbu`): END_CMD_LST raw bits, the active bits go off.
  void gp_complete(bool vs, bool plbu) {
    std::lock_guard<std::mutex> g(mutex_);
    namespace r = hardware::mali_utgard::reg;
    const bool was_running = gp_.vs_active || gp_.plbu_active;
    if (vs && gp_.vs_active) gp_.vs_active = false, gp_.raw |= r::kGpIrqVsEndCmdLst;
    if (plbu && gp_.plbu_active) gp_.plbu_active = false, gp_.raw |= r::kGpIrqPlbuEndCmdLst;
    if (was_running && !gp_.vs_active && !gp_.plbu_active) gp_count_job();
  }
  // An error interrupt (any GP raw bits); the PLBU's allocation pointer moves to `heap_pointer` when non-zero (out of memory: the end of the range).
  void gp_raise(uint32_t bits, uint32_t heap_pointer = 0) {
    std::lock_guard<std::mutex> g(mutex_);
    gp_.raw |= bits;
    if (heap_pointer) gp_.heap_pointer = heap_pointer;
  }

  uint32_t pp_raw(uint32_t pp) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].raw; }
  uint32_t pp_int_mask(uint32_t pp) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].mask; }
  bool pp_rendering(uint32_t pp) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].rendering; }
  uint32_t pp_frame_word(uint32_t pp, uint32_t word) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].frame[word]; }
  uint32_t pp_wb_word(uint32_t pp, uint32_t unit, uint32_t word) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].wb[unit * 12 + word]; }
  uint32_t pp_hard_resets(uint32_t pp) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].hard_resets; }
  uint32_t pp_soft_resets(uint32_t pp) const { std::lock_guard<std::mutex> g(mutex_); return pp_[pp].soft_resets; }
  void pp_complete(uint32_t pp) {
    std::lock_guard<std::mutex> g(mutex_);
    if (!pp_[pp].rendering) return;
    pp_[pp].rendering = false;
    pp_[pp].raw |= hardware::mali_utgard::reg::kPpIrqEndOfFrame;
    pp_count_job(pp_[pp]);
  }
  void pp_raise(uint32_t pp, uint32_t bits) {
    std::lock_guard<std::mutex> g(mutex_);
    pp_[pp].raw |= bits;
  }
  // Counter n of the GP / of PP `pp`: its ENABLE, SRC and VALUE registers.
  struct CounterView {
    uint32_t enable, source, value;
  };
  CounterView gp_counter(uint32_t n) const { std::lock_guard<std::mutex> g(mutex_); return {gp_.perf[n], gp_.perf[2 + n], gp_.perf[4 + n]}; }
  CounterView pp_counter(uint32_t pp, uint32_t n) const { std::lock_guard<std::mutex> g(mutex_); return {pp_[pp].perf[4 * n], pp_[pp].perf[4 * n + 1], pp_[pp].perf[4 * n + 3]}; }
  CounterView l2_counter(uint32_t l2, uint32_t n) const { std::lock_guard<std::mutex> g(mutex_); return {l2_[l2].src[n] != 0, l2_[l2].src[n], l2_[l2].val[n]}; }
  // The L2 cache counts `amount` events on each counter that has a source.
  void l2_tick(uint32_t l2, uint32_t amount) {
    std::lock_guard<std::mutex> g(mutex_);
    for (uint32_t n = 0; n < 2; ++n)
      if (l2_[l2].src[n] != 0) l2_[l2].val[n] += amount;
  }
  uint32_t bcast_mask() const { std::lock_guard<std::mutex> g(mutex_); return bcast_mask_; }
  uint32_t bcast_interrupts() const { std::lock_guard<std::mutex> g(mutex_); return bcast_interrupts_; }
  uint32_t dlbu(uint32_t word) const { std::lock_guard<std::mutex> g(mutex_); return dlbu_[word]; }

 private:
  struct L2 {
    uint32_t size = 0, enable = 0, max_reads = 0, busy_left = 0, flushes = 0, src[2] = {}, val[2] = {};
    std::vector<uint32_t> pages;
  };
  struct Mmu {
    uint32_t dte = 0, int_mask = 0, raw = 0, fault_address = 0, bus_id = 0, zaps = 0, resets = 0;
    bool paging = false, stalled = false, fault = false, fault_write = false;
  };
  struct Gp {
    uint32_t regs[6] = {};
    uint32_t raw = 0, mask = 0, limit = 0, latched_start = 0, latched_end = 0, heap_pointer = 0, perf[6] = {};
    uint32_t hard_resets = 0, soft_resets = 0, reset_probes_left = 0, write_bound = 0;
    bool vs_active = false, plbu_active = false, bus_stopped = false, in_reset = false, waiting_heap = false;
  };
  struct Pp {
    uint32_t frame[23] = {};
    uint32_t wb[36] = {};
    uint32_t raw = 0, mask = 0, limit = 0, perf[8] = {}, perfmon[2] = {}, write_bound = 0;
    uint32_t hard_resets = 0, soft_resets = 0, reset_probes_left = 0;
    bool rendering = false, bus_stopped = false, in_reset = false;
  };

  static void reset_pp_frame(Pp& pp) {
    for (uint32_t& w : pp.frame) w = 0;
    for (uint32_t& w : pp.wb) w = 0;
    pp.frame[3] = 0x2;
    pp.frame[18] = 0x75;
  }
  void violation(const std::string& what) {
    violations_.push_back(what);
    if (log_) log_->add("mali violation " + what);
  }

  // --- Where an offset lands.
  enum class Unit { None, Gp, Pmu, GpMmu, PpMmu, Pp, L2, Bcast, Dlbu, PpMmuBroadcast, PpBroadcast, AbsentMmuProbe };
  struct Place {
    Unit unit = Unit::None;
    uint32_t index = 0, offset = 0;
  };
  // The unit bases of 4.1, typed in from the document's table (not taken from the driver).
  static constexpr uint32_t kPp[8] = {0x08000, 0x0A000, 0x0C000, 0x0E000, 0x28000, 0x2A000, 0x2C000, 0x2E000};
  static constexpr uint32_t kPpMmu[8] = {0x04000, 0x05000, 0x06000, 0x07000, 0x1C000, 0x1D000, 0x1E000, 0x1F000};
  Place place(uint32_t offset) const {
    const auto inside = [&](uint32_t base, uint32_t window) { return offset >= base && offset - base < window; };
    if (inside(0x00000, 0x100)) return {Unit::Gp, 0, offset};
    if (has_pmu_ && inside(0x02000, 0x100)) return {Unit::Pmu, 0, offset - 0x02000};
    if (inside(0x03000, 0x100)) return {Unit::GpMmu, 0, offset - 0x03000};
    if (model_ == Model::Mali450) {
      if (inside(0x10000, 0x200)) return {Unit::L2, 0, offset - 0x10000};
      if (inside(0x01000, 0x200)) return {Unit::L2, 1, offset - 0x01000};
      if ((pp_mask_ & 0xF0u) && inside(0x11000, 0x200)) return {Unit::L2, 2, offset - 0x11000};
    } else if (inside(0x01000, 0x200)) {
      return {Unit::L2, 0, offset - 0x01000};
    }
    const uint32_t pps = model_ == Model::Mali450 ? 8 : 4;
    for (uint32_t i = 0; i < pps; ++i) {
      if ((pp_mask_ >> i & 1u) == 0) continue;
      if (inside(kPp[i], 0x1100)) return {Unit::Pp, i, offset - kPp[i]};
      if (inside(kPpMmu[i], 0x100)) return {Unit::PpMmu, i, offset - kPpMmu[i]};
    }
    for (uint32_t i = 0; i < pps; ++i)
      if ((pp_mask_ >> i & 1u) == 0 && offset == kPpMmu[i]) return {Unit::AbsentMmuProbe, i, 0};
    if (model_ != Model::Mali400) {
      if (inside(0x13000, 0x1000)) return {Unit::Bcast, 0, offset - 0x13000};
      if (inside(0x14000, 0x400)) return {Unit::Dlbu, 0, offset - 0x14000};
      if (inside(0x15000, 0x100)) return {Unit::PpMmuBroadcast, 0, offset - 0x15000};
      if (inside(0x16000, 0x1100)) return {Unit::PpBroadcast, 0, offset - 0x16000};
    }
    return {};
  }
  // The PMU domains of 5.5, from the document's table.
  uint32_t all_domains() const { return model_ == Model::Mali400 ? 0x3Fu : model_ == Model::Mali450 ? 0x0Fu : 0x03u; }
  uint32_t domain_of(const Place& p) const {
    const bool pp = p.unit == Unit::Pp || p.unit == Unit::PpMmu;
    switch (model_) {
      case Model::Mali400:
        if (p.unit == Unit::Gp || p.unit == Unit::GpMmu) return 1u << 0;
        if (p.unit == Unit::L2) return 1u << 1;
        return pp ? 1u << (2 + p.index) : 0;
      case Model::Mali450:
        if (p.unit == Unit::Gp || p.unit == Unit::GpMmu) return 1u << 0;
        if (p.unit == Unit::L2) return p.index == 0 ? 1u << 0 : p.index == 1 ? 1u << 1 : 1u << 3;
        return pp ? (p.index == 0 ? 1u << 1 : p.index < 4 ? 1u << 2 : 1u << 3) : 0;
      case Model::Mali470:
        if (p.unit == Unit::Gp || p.unit == Unit::GpMmu || p.unit == Unit::L2) return 1u << 0;
        return pp ? (p.index == 0 ? 1u << 0 : 1u << 1) : 0;
    }
    return 0;
  }
  bool powered(const Place& p) const { return !has_pmu_ || (pmu_off_ & domain_of(p)) == 0; }

  uint32_t read_locked(uint32_t offset) {
    const Place p = place(offset);
    if (p.unit == Unit::None) {
      violation("read of no unit at " + hex(offset));
      return 0;
    }
    if (!powered(p)) {
      violation("read of a powered-off unit at " + hex(offset));
      return 0;
    }
    switch (p.unit) {
      case Unit::Gp: return gp_read(p.offset);
      case Unit::Pmu: return pmu_read(p.offset);
      case Unit::GpMmu: return mmu_read(mmu_[0], p.offset);
      case Unit::PpMmu: return mmu_read(mmu_[1 + p.index], p.offset);
      case Unit::Pp: return pp_read(pp_[p.index], p.offset);
      case Unit::L2: return l2_read(l2_[p.index], p.offset);
      case Unit::Bcast: return p.offset == 0 ? bcast_mask_ : p.offset == 4 ? bcast_interrupts_ : 0;
      case Unit::Dlbu: return p.offset < 0x1C ? dlbu_[p.offset / 4] : 0;
      case Unit::PpMmuBroadcast: case Unit::PpBroadcast:
        violation("read through a broadcast region at " + hex(offset));
        return 0;
      case Unit::AbsentMmuProbe: return 0;
      case Unit::None: break;
    }
    return 0;
  }
  void write_locked(uint32_t offset, uint32_t value) {
    const Place p = place(offset);
    if (p.unit == Unit::None) {
      violation("write of no unit at " + hex(offset));
      return;
    }
    if (!powered(p)) {
      violation("write of a powered-off unit at " + hex(offset));
      return;
    }
    switch (p.unit) {
      case Unit::Gp: gp_write(p.offset, value); return;
      case Unit::Pmu: pmu_write(p.offset, value); return;
      case Unit::GpMmu: mmu_write(mmu_[0], p.offset, value); return;
      case Unit::PpMmu: mmu_write(mmu_[1 + p.index], p.offset, value); return;
      case Unit::Pp: pp_write(p.index, p.offset, value); return;
      case Unit::L2: l2_write(l2_[p.index], p.offset, value); return;
      case Unit::Bcast:
        if (p.offset == 0) bcast_mask_ = value;
        else if (p.offset == 4) bcast_interrupts_ = value;
        return;
      case Unit::Dlbu:
        if (p.offset < 0x1C) dlbu_[p.offset / 4] = value;
        return;
      case Unit::PpMmuBroadcast:
        for (uint32_t i = 0; i < 8; ++i)
          if ((bcast_mask_ >> (16 + i) & 1u) && (pp_mask_ >> i & 1u)) mmu_write(mmu_[1 + i], p.offset, value);
        return;
      case Unit::PpBroadcast:
        for (uint32_t i = 0; i < 8; ++i)
          if ((bcast_mask_ >> i & 1u) && (pp_mask_ >> i & 1u)) pp_write(i, p.offset, value);
        return;
      case Unit::AbsentMmuProbe: return;
      case Unit::None: return;
    }
  }

  // --- PMU (5.5).
  uint32_t pmu_read(uint32_t offset) {
    namespace r = hardware::mali_utgard::reg;
    switch (offset) {
      case r::kPmuStatus: return pmu_off_;
      case r::kPmuIntMask: return pmu_mask_;
      case r::kPmuIntRawstat: return pmu_raw_;
      case r::kPmuSwDelay: return pmu_delay_;
    }
    return 0;
  }
  void pmu_write(uint32_t offset, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    const uint32_t all = all_domains();
    switch (offset) {
      case r::kPmuPowerUp:
        pmu_off_ &= ~value;
        if (!pmu_stuck) pmu_raw_ |= 1;
        return;
      case r::kPmuPowerDown:
        pmu_off_ |= value & all;
        // Mali-400: no completion when every domain is off (7.3).
        if (!pmu_stuck && !(model_ == Model::Mali400 && (pmu_off_ & all) == all)) pmu_raw_ |= 1;
        return;
      case r::kPmuIntMask: pmu_mask_ = value; return;
      case r::kPmuIntClear: pmu_raw_ &= ~value; return;
      case r::kPmuSwDelay: pmu_delay_ = value; return;
    }
  }

  // --- L2 cache (5.4).
  uint32_t l2_read(L2& l2, uint32_t offset) {
    namespace r = hardware::mali_utgard::reg;
    switch (offset) {
      case r::kL2Size: return l2.size;
      case r::kL2Status: {
        const uint32_t busy = l2.busy_left > 0 || l2_stuck ? r::kL2StatusCommandBusy : 0u;
        if (l2.busy_left) --l2.busy_left;
        return busy;
      }
      case r::kL2MaxReads: return l2.max_reads;
      case r::kL2Enable: return l2.enable;
      case r::kL2PerfcntSrc0: return l2.src[0];
      case r::kL2PerfcntVal0: return l2.val[0];
      case r::kL2PerfcntSrc1: return l2.src[1];
      case r::kL2PerfcntVal1: return l2.val[1];
    }
    return 0;
  }
  void l2_write(L2& l2, uint32_t offset, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    switch (offset) {
      case r::kL2Command:
      case r::kL2ClearPage:
        if (l2.busy_left > 0 || l2_stuck) {
          violation("L2 command while COMMAND_BUSY (ignored)");
          return;
        }
        if (offset == r::kL2Command && (value & r::kL2CommandClearAll)) ++l2.flushes;
        if (offset == r::kL2ClearPage) l2.pages.push_back(value);
        l2.busy_left = l2_busy_reads;
        return;
      case r::kL2MaxReads: l2.max_reads = value; return;
      case r::kL2Enable: l2.enable = value; return;
      case r::kL2PerfcntSrc0: l2.src[0] = value; return;
      case r::kL2PerfcntVal0: l2.val[0] = value; return;
      case r::kL2PerfcntSrc1: l2.src[1] = value; return;
      case r::kL2PerfcntVal1: l2.val[1] = value; return;
    }
  }

  // --- MMU (5.3).
  uint32_t mmu_read(Mmu& m, uint32_t offset) {
    namespace r = hardware::mali_utgard::reg;
    switch (offset) {
      case r::kMmuDteAddr: return m.dte;
      case r::kMmuStatus:
        return (m.paging ? r::kMmuStatusPagingEnabled : 0u) | (m.fault ? r::kMmuStatusPageFaultActive : 0u) |
               (m.stalled ? r::kMmuStatusStallActive : r::kMmuStatusStallNotActive) | r::kMmuStatusIdle | r::kMmuStatusReplayBufferEmpty |
               (m.fault && m.fault_write ? r::kMmuStatusPageFaultIsWrite : 0u) | (m.fault ? m.bus_id << 6 : 0u);
      case r::kMmuPageFaultAddr: return m.fault_address;
      case r::kMmuIntRawstat: return m.raw;
      case r::kMmuIntMask: return m.int_mask;
      case r::kMmuIntStatus: return m.raw & m.int_mask;
    }
    return 0;
  }
  void mmu_write(Mmu& m, uint32_t offset, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    switch (offset) {
      case r::kMmuDteAddr:
        if (m.paging && !m.stalled && !m.fault) violation("DTE_ADDR changed while paging and not stalled");
        m.dte = value & 0xFFFFF000u;
        return;
      case r::kMmuCommand:
        switch (value) {
          case r::kMmuCommandEnablePaging: if (!mmu_paging_stuck) m.paging = true; return;
          case r::kMmuCommandDisablePaging: m.paging = false; return;
          case r::kMmuCommandEnableStall:
            if (!m.paging || m.fault) violation("ENABLE_STALL with paging off or a fault active");
            else if (!mmu_stall_stuck) m.stalled = true;
            return;
          case r::kMmuCommandDisableStall: m.stalled = false; return;
          case r::kMmuCommandZapCache: ++m.zaps; return;
          case r::kMmuCommandPageFaultDone: m.fault = false; m.raw &= ~r::kMmuIntPageFault; return;
          case r::kMmuCommandHardReset:
            ++m.resets;
            if (mmu_reset_stuck) return;
            m.dte = 0, m.paging = false, m.stalled = false, m.fault = false, m.int_mask = 0, m.raw = 0;
            return;
        }
        violation("MMU command " + hex(value));
        return;
      case r::kMmuIntRawstat: m.raw |= value & 3u; return;
      case r::kMmuIntClear: m.raw &= ~value; return;
      case r::kMmuIntMask: m.int_mask = value; return;
      case r::kMmuZapOneLine: violation("ZAP_ONE_LINE used (its operand is unknown)"); return;
    }
  }

  // --- GP (5.1).
  uint32_t gp_read(uint32_t offset) {
    namespace r = hardware::mali_utgard::reg;
    if (offset < 0x18 && offset != r::kGpPlbuAllocStartAddr) return gp_.regs[offset / 4];
    switch (offset) {
      case r::kGpPlbuAllocStartAddr: return gp_.heap_pointer ? gp_.heap_pointer : gp_.regs[4];
      case r::kGpIntRawstat: return gp_.raw;
      case r::kGpIntMask: return gp_.mask;
      case r::kGpIntStat: return gp_.raw & gp_.mask;
      case r::kGpPerfCnt0Limit: return gp_.limit;
      case r::kGpStatus:
        return (gp_.vs_active ? r::kGpStatusVsActive : 0u) | (gp_.plbu_active ? r::kGpStatusPlbuActive : 0u) | (gp_.bus_stopped ? r::kGpStatusBusStopped : 0u);
      case r::kGpVersion: return gp_version;
      case r::kGpVsclStartAddrRead: return gp_.regs[0];
      case r::kGpPlbclStartAddrRead: return gp_.regs[2];
      case r::kGpWriteBoundLow: return gp_.write_bound;
    }
    if (offset >= r::kGpPerfCnt0Enable && offset <= r::kGpPerfCnt1Value) return gp_.perf[(offset - r::kGpPerfCnt0Enable) / 4];
    return 0;
  }
  void gp_write(uint32_t offset, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    if (offset < 0x18) {
      gp_.regs[offset / 4] = value;
      if (offset == r::kGpPlbuAllocStartAddr) gp_.heap_pointer = 0;
      return;
    }
    switch (offset) {
      case r::kGpCmd: gp_command(value); return;
      case r::kGpIntRawstat: gp_.raw |= value; return;
      case r::kGpIntClear: gp_.raw &= ~value; return;
      case r::kGpIntMask: gp_.mask = value; return;
      case r::kGpWriteBoundLow: gp_.write_bound = value; return;
      case r::kGpPerfCnt0Limit:
        if (gp_.in_reset) {
          if (!hard_reset_stuck && gp_.reset_probes_left > 0 && --gp_.reset_probes_left == 0) finish_gp_reset();
          return;
        }
        gp_.limit = value;
        return;
    }
    if (offset >= r::kGpPerfCnt0Enable && offset <= r::kGpPerfCnt1Src) {
      const uint32_t index = (offset - r::kGpPerfCnt0Enable) / 4;
      if (index >= 2 && (gp_.perf[index - 2] & 1u)) violation("GP counter source changed while it is enabled");
      gp_.perf[index] = value;
    }
  }
  void gp_count_job() {
    for (uint32_t n = 0; n < 2; ++n)
      if (gp_.perf[n] & 1u) gp_.perf[4 + n] += gp_event_counts.count(gp_.perf[2 + n]) ? gp_event_counts[gp_.perf[2 + n]] : 0u;
  }
  void pp_count_job(Pp& pp) {
    for (uint32_t n = 0; n < 2; ++n)
      if (pp.perf[4 * n] & 1u) pp.perf[4 * n + 3] += pp_event_counts.count(pp.perf[4 * n + 1]) ? pp_event_counts[pp.perf[4 * n + 1]] : 0u;
  }
  void apply_gp_outcome(const GpOutcome& o) {
    namespace r = hardware::mali_utgard::reg;
    gp_.raw |= o.raw;
    if (o.raw == r::kGpIrqPlbuOutOfMem) {   // paused: the PLBU waits for UPDATE_PLBU_ALLOC
      gp_.vs_active = false;
      gp_.heap_pointer = o.heap_pointer;
      gp_.waiting_heap = true;
      return;
    }
    gp_.waiting_heap = false;
    gp_.vs_active = gp_.plbu_active = false;
    if ((o.raw & r::kGpIrqMaskError) == 0) gp_count_job();
  }
  void gp_command(uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    if (value & r::kGpCmdUpdatePlbuAlloc) {
      gp_.latched_start = gp_.regs[4];
      gp_.latched_end = gp_.regs[5];
      if (executor && gp_.waiting_heap && gp_.plbu_active) apply_gp_outcome(executor->resume_gp(gp_.latched_start, gp_.latched_end, mmu_[0].dte));
    }
    if (value & (r::kGpCmdStartVs | r::kGpCmdStartPlbu)) {
      if (gp_.vs_active || gp_.plbu_active) violation("GP started while running");
      gp_starts_.push_back({gp_.regs[0], gp_.regs[1], gp_.regs[2], gp_.regs[3], gp_.regs[4], gp_.regs[5], value});
      gp_.vs_active = (value & r::kGpCmdStartVs) != 0;
      gp_.plbu_active = (value & r::kGpCmdStartPlbu) != 0;
      for (uint32_t n = 0; n < 2; ++n)
        if (gp_.perf[n] & 1u) gp_.perf[4 + n] = 0;
      if (executor) {
        apply_gp_outcome(executor->run_gp(gp_starts_.back(), mmu_[0].dte));
      } else if (auto_complete) {
        if (gp_.vs_active) gp_.raw |= r::kGpIrqVsEndCmdLst;
        if (gp_.plbu_active) gp_.raw |= r::kGpIrqPlbuEndCmdLst;
        gp_.vs_active = gp_.plbu_active = false;
        gp_count_job();
      }
    }
    if (value & r::kGpCmdStopBus) {
      if (!bus_stop_stuck) gp_.bus_stopped = true;
    }
    if (value & r::kGpCmdReset) {
      ++gp_.hard_resets;
      gp_.in_reset = true;
      gp_.reset_probes_left = hard_reset_probes;
    }
    if (value & r::kGpCmdSoftReset) {
      ++gp_.soft_resets;
      if (!gp_soft_reset_stuck) {
        gp_.vs_active = gp_.plbu_active = gp_.waiting_heap = false;
        gp_.raw = r::kGpIrqResetCompleted;
      }
    }
  }
  void finish_gp_reset() {
    gp_.in_reset = false;
    gp_.vs_active = gp_.plbu_active = gp_.bus_stopped = gp_.waiting_heap = false;
    gp_.raw = 0;
    gp_.mask = 0;
    gp_.limit = 0;
    gp_.heap_pointer = 0;
  }

  // --- PP (5.2).
  uint32_t pp_read(Pp& pp, uint32_t offset) {
    namespace r = hardware::mali_utgard::reg;
    if (offset < 23 * 4) return pp.frame[offset / 4];
    if (offset >= 0x100 && offset < 0x400 && (offset & 0xFF) < 0x30) return pp.wb[((offset >> 8) - 1) * 12 + (offset & 0xFF) / 4];
    switch (offset) {
      case r::kPpVersion: return pp_version;
      case r::kPpStatus: return (pp.rendering ? r::kPpStatusRenderingActive : 0u) | (pp.bus_stopped ? r::kPpStatusBusStopped : 0u);
      case r::kPpIntRawstat: return pp.raw;
      case r::kPpIntMask: return pp.mask;
      case r::kPpIntStatus: return pp.raw & pp.mask;
      case r::kPpPerfCnt0Limit: return pp.limit;
      case r::kPpWriteBoundaryLow: return pp.write_bound;
      case r::kPpPerfmonContr: return pp.perfmon[0];
      case r::kPpPerfmonBase: return pp.perfmon[1];
      case r::kPpPerfCnt0Enable: return pp.perf[0];
      case r::kPpPerfCnt0Src: return pp.perf[1];
      case r::kPpPerfCnt0Value: return pp.perf[3];
      case r::kPpPerfCnt1Enable: return pp.perf[4];
      case r::kPpPerfCnt1Src: return pp.perf[5];
      case r::kPpPerfCnt1Limit: return pp.perf[6];
      case r::kPpPerfCnt1Value: return pp.perf[7];
    }
    return 0;
  }
  void pp_write(uint32_t index, uint32_t offset, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    Pp& pp = pp_[index];
    if (offset < 23 * 4) {
      pp.frame[offset / 4] = value;
      return;
    }
    if (offset >= 0x100 && offset < 0x400 && (offset & 0xFF) < 0x30) {
      pp.wb[((offset >> 8) - 1) * 12 + (offset & 0xFF) / 4] = value;
      return;
    }
    switch (offset) {
      case r::kPpCtrl: pp_control(index, value); return;
      case r::kPpIntRawstat: pp.raw |= value; return;
      case r::kPpIntClear: pp.raw &= ~value; return;
      case r::kPpIntMask: pp.mask = value; return;
      case r::kPpWriteBoundaryLow: pp.write_bound = value; return;
      case r::kPpPerfmonContr: pp.perfmon[0] = value; return;
      case r::kPpPerfmonBase: pp.perfmon[1] = value; return;
      case r::kPpPerfCnt0Enable: pp.perf[0] = value; return;
      case r::kPpPerfCnt1Enable: pp.perf[4] = value; return;
      case r::kPpPerfCnt1Limit: pp.perf[6] = value; return;
      case r::kPpPerfCnt0Src:
      case r::kPpPerfCnt1Src: {
        const uint32_t n = offset == r::kPpPerfCnt0Src ? 0u : 1u;
        if (pp.perf[4 * n] & 1u) violation("PP counter source changed while it is enabled");
        pp.perf[4 * n + 1] = value;
        return;
      }
      case r::kPpPerfCnt0Limit:
        if (pp.in_reset) {
          if (!hard_reset_stuck && pp.reset_probes_left > 0 && --pp.reset_probes_left == 0) finish_pp_reset(pp);
          return;
        }
        pp.limit = value;
        return;
    }
  }
  void pp_control(uint32_t index, uint32_t value) {
    namespace r = hardware::mali_utgard::reg;
    Pp& pp = pp_[index];
    if (value & r::kPpCtrlStartRendering) {
      if (pp.rendering) violation("PP started while rendering");
      PpStart start{index, {}, {}};
      for (uint32_t i = 0; i < 23; ++i) start.frame[i] = pp.frame[i];
      for (uint32_t i = 0; i < 36; ++i) start.wb[i] = pp.wb[i];
      pp_starts_.push_back(start);
      pp.rendering = true;
      for (uint32_t n = 0; n < 2; ++n)
        if (pp.perf[4 * n] & 1u) pp.perf[4 * n + 3] = 0;
      if (executor) {
        namespace rr = hardware::mali_utgard::reg;
        const DlbuState dlbu{dlbu_[2], dlbu_[3], dlbu_[4], dlbu_[5], dlbu_[6]};
        const uint32_t raw = executor->run_pp(start, mmu_[1 + index].dte, dlbu);
        pp.rendering = false;
        pp.raw |= raw;
        if ((raw & rr::kPpIrqMaskError) == 0) pp_count_job(pp);
      } else if (auto_complete) {
        pp.rendering = false;
        pp.raw |= r::kPpIrqEndOfFrame;
        pp_count_job(pp);
      }
    }
    if (value & r::kPpCtrlStopBus) {
      if (!bus_stop_stuck) pp.bus_stopped = true;
    }
    if (value & r::kPpCtrlForceReset) {
      ++pp.hard_resets;
      pp.in_reset = true;
      pp.reset_probes_left = hard_reset_probes;
    }
    if (value & r::kPpCtrlSoftReset) {
      ++pp.soft_resets;
      if (!pp_soft_reset_stuck) {
        pp.rendering = false;
        reset_pp_frame(pp);
        pp.raw = r::kPpIrqResetCompleted;
      }
    }
  }
  void finish_pp_reset(Pp& pp) {
    pp.in_reset = false;
    pp.rendering = pp.bus_stopped = false;
    reset_pp_frame(pp);
    pp.raw = 0;
    pp.mask = 0;
    pp.limit = 0;
  }

  Model model_;
  uint32_t pp_mask_;
  bool has_pmu_;
  EventLog* log_;
  uint64_t length_;
  mutable std::mutex mutex_;
  std::vector<Access> accesses_;
  std::vector<std::string> violations_;
  uint32_t pmu_off_ = 0, pmu_mask_ = 0, pmu_raw_ = 0, pmu_delay_ = 0;
  L2 l2_[3];
  Mmu mmu_[9];
  Gp gp_;
  Pp pp_[8];
  uint32_t bcast_mask_ = 0, bcast_interrupts_ = 0;
  uint32_t dlbu_[7] = {};
  std::vector<GpStart> gp_starts_;
  std::vector<PpStart> pp_starts_;
};

}  // namespace drivertest
