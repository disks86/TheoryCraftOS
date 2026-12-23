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

// Host tests only: a model of one Ethos-U55/U65/U85 at register level, written from docs/Hardware/Arm/EthosU.md sections 5, 7, 10.1-10.3, 14 and 15
// (not from the driver). It is a RegisterModel (every access is logged and can be asserted on) with the behaviour that spans registers added in hooks.
//
// What it does:
// - Every register of the device's map exists with its reset value (EthosURegisters.hpp, generated from the document's tables); ID and CONFIG as the
//   test sets them.
// - Hard reset at power-on and soft reset through RESET (5.1): STATUS.reset_status reads 1 for `reset_reads` reads of STATUS, then every register is back
//   at its reset value. While it is set only STATUS may be accessed: any other access is a violation (7.3 step 3).
// - The protection rules of RESET (5.1): a write is refused unless the host's privilege is at least the NPU's and its security not less secure; the new
//   levels come from pending_CSL only for a secure write and from pending_CPL only for a privileged one. PROT shows them.
// - CMD: bits 3:2 stored and read back; clear_irq clears irq_raised and pmu_irq_raised; clear_irq_history clears history bits; bit 0 starts the stream
//   at QBASE (QSIZE bytes) when stopped. Writing QBASE or QSIZE while stopped clears cmd_end_reached.
// - The stream runs when the test calls run() (or at once with `run_on_start`). The model's parser: header bits 13:10 must be 0 and the control field
//   0 or 1; the opcode must be in the device's command list; a CMD1 needs its payload word; NPU_OP_STOP ORs its mask into irq_history_mask, stops, sets
//   cmd_end_reached when it is the last word and raises the interrupt; NPU_OP_IRQ ORs its mask, raises the interrupt and pauses the model (state stays
//   1) until the next run(); parameter commands are kept (sticky until a reset, 10.2) and NPU_OP_DMA_START runs a 1D copy between two external
//   regions (10.4: offsets added to BASEP of the region, DMA0_LEN bytes) through `memory_ok` memory; other operations are accepted without being
//   executed unless `compute` is set (tests/FakeEthosUCompute.hpp then executes them and the other DMA modes). QREAD follows the parser.
// - The stream must lie in device memory (`memory_ok`): otherwise bus_status with faulting_channel 0 (command) and the port of QCONFIG.
// - PMU: PMCR.NUM_EVENT_CNT as on the device; the reset bits read 0 and zero the counters; tick(cycles, events) advances the enabled counters while
//   CNT_EN is set (the cycle counter is 48 bits, the event counters 32). A counter that wraps sets its PMOVSSET flag (bit i, bit 31 for the cycle
//   counter); PMOVSSET/PMOVSCLR read the flags and set/clear them with 1s; PMINTSET/PMINTCLR the same for the overflow interrupt enables. A wrap whose
//   interrupt is enabled sets STATUS.pmu_irq_raised and irq_raised and raises the interrupt (5.3, 14).
// - An interrupt is "raised" by calling `raise` (the test connects it to a FakeInterruptLines line) after the model's state is updated, never under
//   a lock.
//
// Assumptions of this model (where the document leaves the hardware open):
// - A stream that runs out of words without NPU_OP_STOP is a parse error (the document does not say what the parser does then).
// - A stream that stops before its last word stops without cmd_end_reached (14: Arm's drivers fail such a job).
// - `parse_error_at` / `bus_error` / `hang` switches inject the documented error states; ecc and branch faults are injected with fault_bits.
// - A DMA whose source or destination lies outside `memory_ok` memory ends the stream with bus_status (faulting_channel left 0: the document does not
//   give the DMA's channel number). 2D/3D modes, internal endpoints and indexed DMA are counted in unmodelled_dma() and copy nothing.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeEthosUCompute.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosURegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeEthosUNpu {
 public:
  enum class Kind { U55, U65, U85 };

  // ID and CONFIG of the documented reference parts (1.3, 11.8, U55.md 1).
  static constexpr uint32_t kIdU55 = 0x10104201, kIdU65 = 0x10066001, kIdU85 = 0x20007001;
  static constexpr uint32_t kConfigU55_256 = 0x00003008, kConfigU65_256 = 0x10003008, kConfigU85_256 = 0x20000008 | (1u << 8);

  FakeEthosUNpu(Kind kind, EventLog* log = nullptr, uint32_t id = 0, uint32_t config = 0)
      : kind_(kind), regs_("ethosu", kind == Kind::U85 ? 0x1400 : 0x1000, log) {
    id_ = id ? id : (kind == Kind::U55 ? kIdU55 : kind == Kind::U65 ? kIdU65 : kIdU85);
    config_ = config ? config : (kind == Kind::U55 ? kConfigU55_256 : kind == Kind::U65 ? kConfigU65_256 : kConfigU85_256);
    define_all();
    power_on();
  }

  RegisterModel& registers() { return regs_; }
  operator RegisterModel&() { return regs_; }

  // --- switches
  uint32_t reset_reads = 3;          // STATUS reads that still see reset_status after a reset
  bool reset_never_completes = false;
  bool host_privileged = true;       // the PPROT of the driver's APB accesses
  bool host_secure = false;
  bool por_privileged = false;       // PORPL/PORSL: the levels after a hard reset
  bool por_non_secure = true;
  bool run_on_start = false;         // run the stream inside the CMD write
  bool hang = false;                 // run() leaves the NPU running with QREAD where it is
  bool hang_moving = false;          // ... but QREAD advances by 4 on every read
  uint32_t parse_error_at = UINT32_MAX;   // a parse error at this byte offset
  bool bus_error = false;            // a bus error on the stream fetch
  uint32_t fault_bits = 0;           // extra STATUS error bits a run() sets (ecc_fault, wd_fault, branch_fault)
  uint32_t status_after_reset = 0;   // STATUS bits a completed reset leaves set (a fault that is reported again at once)
  std::function<bool(uint64_t, uint64_t)> memory_ok;   // the device memory the NPU may reach
  std::function<void()> raise;       // the interrupt line
  // When set, NPU_OP_CONV/DEPTHWISE/POOL/ELEMENTWISE and the DMA modes the 1D copy does not cover run through it (tests/FakeEthosUCompute.hpp),
  // with `compute_macs` and `compute_shram_bytes` as the configuration it models.
  FakeEthosUCompute* compute = nullptr;
  uint32_t compute_macs = 256, compute_shram_bytes = 48 * 1024;

  // --- state the tests look at
  uint32_t status() const { std::lock_guard<std::mutex> g(m_); return status_; }
  uint32_t prot() const { return static_cast<uint32_t>(regs_.peek(kProt)); }
  uint32_t resets() const { std::lock_guard<std::mutex> g(m_); return resets_; }
  uint32_t starts() const { std::lock_guard<std::mutex> g(m_); return starts_; }
  uint32_t interrupts() const { std::lock_guard<std::mutex> g(m_); return interrupts_; }
  std::vector<std::string> violations() const {
    std::vector<std::string> all = regs_.violations();
    std::lock_guard<std::mutex> g(m_);
    all.insert(all.end(), violations_.begin(), violations_.end());
    return all;
  }
  std::vector<uint32_t> executed() const { std::lock_guard<std::mutex> g(m_); return executed_; }   // codes of the commands run
  uint32_t dma_copies() const { std::lock_guard<std::mutex> g(m_); return dma_copies_; }
  uint32_t unmodelled_dma() const { std::lock_guard<std::mutex> g(m_); return unmodelled_dma_; }
  uint32_t computed() const { std::lock_guard<std::mutex> g(m_); return computed_; }          // operations and DMAs `compute` carried out
  uint32_t unmodelled_ops() const { std::lock_guard<std::mutex> g(m_); return unmodelled_ops_; }

  // A hard reset (power cycle): registers to their reset values, the levels from the power-on pins, the RAM clearing as reset_status.
  void power_on() {
    {
      std::lock_guard<std::mutex> g(m_);
      cpl_ = por_privileged;
      csl_ = por_non_secure;
      begin_reset_locked();
    }
  }
  void set_dead(bool dead) { regs_.set_dead(dead); }

  // Runs the stream started by CMD bit 0 (or continues it after NPU_OP_IRQ). False when nothing is pending.
  bool run() {
    bool raised = false;
    {
      std::lock_guard<std::mutex> g(m_);
      if (!pending_) return false;
      pending_ = false;
      raised = execute_locked();
    }
    if (raised && raise) raise();
    return true;
  }
  bool pending() const { std::lock_guard<std::mutex> g(m_); return pending_; }

  // Advances the PMU while it counts.
  void tick(uint64_t cycles, uint32_t events) {
    bool raised = false;
    {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t pmcr = static_cast<uint32_t>(regs_.peek(pmu(kPmcr)));
      if ((pmcr & 1) == 0) return;
      const uint32_t enabled = enabled_;
      uint32_t wrapped = 0;
      if (enabled & (1u << 31)) {
        const uint64_t next = cycles_ + cycles;
        if (next >> 48) wrapped |= 1u << 31;
        cycles_ = next & ((uint64_t{1} << 48) - 1);
      }
      for (uint32_t i = 0; i < counters(); ++i) {
        if ((enabled & (1u << i)) == 0) continue;
        const uint64_t next = uint64_t{event_count_[i]} + events;
        if (next >> 32) wrapped |= 1u << i;
        event_count_[i] = static_cast<uint32_t>(next);
      }
      raised = overflow_locked(wrapped);
    }
    if (raised && raise) raise();
  }
  uint32_t overflow_flags() const { std::lock_guard<std::mutex> g(m_); return overflow_; }
  uint32_t overflow_interrupts() const { std::lock_guard<std::mutex> g(m_); return overflow_enabled_; }
  void set_event_counter(uint32_t i, uint32_t value) { std::lock_guard<std::mutex> g(m_); event_count_[i] = value; }
  // The next read of PMEVCNTR[i] returns its value, after which the counter wraps to `after` (a wrap between the driver's reads).
  void wrap_after_next_read(uint32_t i, uint32_t after) { std::lock_guard<std::mutex> g(m_); wrap_after_read_[i] = true; wrap_to_[i] = after; }
  uint64_t cycle_counter() const { std::lock_guard<std::mutex> g(m_); return cycles_; }
  void set_cycle_counter(uint64_t value) { std::lock_guard<std::mutex> g(m_); cycles_ = value; }
  uint32_t event_type(uint32_t i) const { return static_cast<uint32_t>(regs_.peek(pmu(kPmevtyper) + 4 * i)); }
  uint32_t counters() const { return kind_ == Kind::U85 ? 8 : 4; }

  // The register offsets (the same on all three devices, 5.1; the PMU block moves on U85, 5.3).
  static constexpr uint32_t kId = 0x000, kStatus = 0x004, kCmd = 0x008, kReset = 0x00C, kQbase = 0x010, kQread = 0x018, kQconfig = 0x01C, kQsize = 0x020,
                            kProt = 0x024, kConfig = 0x028, kRegioncfg = 0x03C, kBasep = 0x080;
  static constexpr uint32_t kPmovsset = 0x18C, kPmovsclr = 0x190, kPmintset = 0x194, kPmintclr = 0x198;
  static constexpr uint32_t kPmcr = 0x180, kPmcntenset = 0x184, kPmcntenclr = 0x188, kPmccntr = 0x1A0, kPmccntrCfg = 0x1A8, kPmevcntr = 0x300,
                            kPmevtyper = 0x380;
  uint32_t pmu(uint32_t offset) const { return offset + (kind_ == Kind::U85 ? 0x1000 : 0); }

 private:
  template <class Map>
  void define_from(const Map& map) {
    for (const auto& info : map) {
      for (uint32_t n = 0; n < info.count; ++n) {
        const uint32_t base = info.offset + n * (info.count > 1 ? info.stride : 0);
        regs_.define(base).reset_value(info.reset);
        if (info.width == 64) regs_.define(base + 4).reset_value(0);
        offsets_.push_back(base);
        if (info.width == 64) offsets_.push_back(base + 4);
      }
    }
  }

  void define_all() {
    if (kind_ == Kind::U55) define_from(hardware::ethos_u::reg::u55::kRegisters);
    else if (kind_ == Kind::U65) define_from(hardware::ethos_u::reg::u65::kRegisters);
    else define_from(hardware::ethos_u::reg::u85::kRegisters);
    regs_.define(kId).reset_value(id_).read_only();
    regs_.define(kConfig).reset_value(config_).read_only();
    regs_.define(pmu(kPmcr)).reset_value(kind_ == Kind::U85 ? 0x4000 : 0x2000);
    // Every register but STATUS: accessed while a reset runs is a violation.
    for (uint32_t offset : offsets_) {
      if (offset == kStatus) continue;
      regs_.define(offset).on_read([this, offset](uint64_t v) { return guard_read(offset, v); });
    }
    regs_.define(kStatus).read_only().on_read([this](uint64_t) { return read_status(); });
    regs_.define(kReset).on_write([this](uint64_t v) { write_reset(static_cast<uint32_t>(v)); });
    regs_.define(kCmd).on_read([this](uint64_t v) { return guard_read(kCmd, v); }).on_write([this](uint64_t v) { write_cmd(static_cast<uint32_t>(v)); });
    regs_.define(kQbase).on_read([this](uint64_t v) { return guard_read(kQbase, v); }).on_write([this](uint64_t) { queue_written(kQbase); });
    regs_.define(kQbase + 4).on_read([this](uint64_t v) { return guard_read(kQbase + 4, v); }).on_write([this](uint64_t) { queue_written(kQbase + 4); });
    regs_.define(kQsize).on_read([this](uint64_t v) { return guard_read(kQsize, v); }).on_write([this](uint64_t) { queue_written(kQsize); });
    regs_.define(kQread).read_only().on_read([this](uint64_t) { return read_qread(); });
    regs_.define(kProt).read_only().on_read([this](uint64_t v) { return guard_read(kProt, v); });
    regs_.define(pmu(kPmcr)).on_read([this](uint64_t v) { return guard_read(pmu(kPmcr), v); }).on_write([this](uint64_t v) { write_pmcr(static_cast<uint32_t>(v)); });
    regs_.define(pmu(kPmcntenset)).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(m_); enabled_ |= static_cast<uint32_t>(v); note_write_locked(pmu(kPmcntenset)); });
    regs_.define(pmu(kPmcntenclr)).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(m_); enabled_ &= ~static_cast<uint32_t>(v); note_write_locked(pmu(kPmcntenclr)); });
    regs_.define(pmu(kPmovsset)).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(m_); return uint64_t{overflow_}; })
        .on_write([this](uint64_t v) { set_overflow(static_cast<uint32_t>(v)); });
    regs_.define(pmu(kPmovsclr)).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(m_); return uint64_t{overflow_}; })
        .on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(m_); note_write_locked(pmu(kPmovsclr)); overflow_ &= ~static_cast<uint32_t>(v); });
    regs_.define(pmu(kPmintset)).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(m_); return uint64_t{overflow_enabled_}; })
        .on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(m_); note_write_locked(pmu(kPmintset)); overflow_enabled_ |= static_cast<uint32_t>(v); });
    regs_.define(pmu(kPmintclr)).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(m_); return uint64_t{overflow_enabled_}; })
        .on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(m_); note_write_locked(pmu(kPmintclr)); overflow_enabled_ &= ~static_cast<uint32_t>(v); });
    regs_.define(pmu(kPmccntr)).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(m_); return uint64_t{static_cast<uint32_t>(cycles_)}; });
    regs_.define(pmu(kPmccntr) + 4).on_read([this](uint64_t) {
      std::lock_guard<std::mutex> g(m_);
      const uint64_t high = (cycles_ >> 32) & 0xFFFF;
      if (carry_on_high_read_) {   // a carry between the reads of the two halves
        carry_on_high_read_ = false;
        cycles_ = (cycles_ | 0xFFFFFFFFull) + 1;
      }
      return high;
    });
    for (uint32_t i = 0; i < counters(); ++i) {
      regs_.define(pmu(kPmevcntr) + 4 * i).on_read([this, i](uint64_t) {
        std::lock_guard<std::mutex> g(m_);
        const uint64_t value = event_count_[i];
        if (wrap_after_read_[i]) {
          wrap_after_read_[i] = false;
          event_count_[i] = wrap_to_[i];
          overflow_ |= 1u << i;
        }
        return value;
      });
    }
  }

 public:
  // The next read of PMCCNTR_HI is followed by a carry from the low half (to test the torn-read handling).
  void carry_after_next_high_read() { std::lock_guard<std::mutex> g(m_); carry_on_high_read_ = true; }

 private:
  // Returns whether the interrupt is to be raised.
  bool overflow_locked(uint32_t wrapped) {
    overflow_ |= wrapped;
    if ((wrapped & overflow_enabled_) == 0) return false;
    status_ |= (1u << 6) | (1u << 1);   // pmu_irq_raised and irq_raised
    ++interrupts_;
    return true;
  }
  void set_overflow(uint32_t bits) {
    bool raised = false;
    {
      std::lock_guard<std::mutex> g(m_);
      note_write_locked(pmu(kPmovsset));
      raised = overflow_locked(bits);
    }
    if (raised && raise) raise();
  }

  uint64_t guard_read(uint32_t offset, uint64_t value) {
    std::lock_guard<std::mutex> g(m_);
    if (resetting_) {
      violations_.push_back("register " + std::to_string(offset) + " read while reset_status is set");
      return 0;   // 5.1: other registers read 0 during the reset
    }
    return value;
  }
  void note_write_locked(uint32_t offset) {
    if (resetting_) violations_.push_back("register " + std::to_string(offset) + " written while reset_status is set");
  }

  void begin_reset_locked() {
    resetting_ = true;
    reset_left_ = reset_reads;
    pending_ = false;
    status_ = 1u << 3;
  }
  void finish_reset_locked() {
    resetting_ = false;
    // Every register and internal memory cleared (5: reset values).
    regs_.reset();
    regs_.poke(kProt, (cpl_ ? 1u : 0u) | (csl_ ? 2u : 0u));
    status_ = status_after_reset;
    enabled_ = 0;
    overflow_ = 0;
    overflow_enabled_ = 0;
    cycles_ = 0;
    for (uint32_t& c : event_count_) c = 0;
    offset_ = 0;
    params_.clear();
    ++resets_;
  }

  uint64_t param_address_locked(uint16_t code) const {
    const auto found = params_.find(code);
    if (found == params_.end()) return 0;
    const uint64_t high = kind_ == Kind::U55 ? 0 : uint64_t{found->second.first & 0xFFu};
    return (high << 32) | found->second.second;
  }
  uint16_t param_locked(uint16_t code) const {
    const auto found = params_.find(code);
    return found == params_.end() ? 0 : found->second.first;
  }
  uint64_t region_base_locked(uint32_t region) const {
    const uint64_t at = kBasep + 8 * region;
    return regs_.peek(static_cast<uint32_t>(at)) | (kind_ == Kind::U55 ? 0 : (regs_.peek(static_cast<uint32_t>(at + 4)) << 32));
  }
  FakeEthosUCompute::Context compute_context_locked() {
    FakeEthosUCompute::Context c;
    c.device = kind_ == Kind::U55 ? FakeEthosUCompute::Device::U55 : kind_ == Kind::U65 ? FakeEthosUCompute::Device::U65 : FakeEthosUCompute::Device::U85;
    c.macs = compute_macs;
    c.shram_bytes = compute_shram_bytes;
    c.param = [this](uint16_t code, uint16_t* param, uint32_t* payload) {
      const auto found = params_.find(code);
      if (found == params_.end()) return false;
      *param = found->second.first;
      *payload = found->second.second;
      return true;
    };
    c.region_base = [this](uint32_t region) { return region_base_locked(region); };
    c.memory_ok = [this](uint64_t address, uint64_t bytes) { return memory_ok && memory_ok(address, bytes); };
    return c;
  }
  // A compute operation through `compute`. False: a bus error.
  bool operation_locked(uint16_t code, uint16_t param) {
    if (!compute) return true;
    FakeEthosUCompute::Context c = compute_context_locked();
    const FakeEthosUCompute::Result r = compute->operation(c, code, param);
    if (r == FakeEthosUCompute::Result::BusError) return false;
    if (r == FakeEthosUCompute::Result::Done) ++computed_;
    else ++unmodelled_ops_;
    return true;
  }
  // NPU_OP_DMA_START (10.4). False: a bus error.
  bool dma_locked() {
    const uint16_t src_region = param_locked(0x0130), dst_region = param_locked(0x0131);
    const bool internal = ((src_region | dst_region) & 0x100) != 0;
    const uint32_t mode = (src_region >> 9) & 3;
    const bool indexed = kind_ == Kind::U85 && ((src_region | dst_region) & 0x800) != 0;
    if (internal || mode != 0 || indexed) {
      if (compute) {
        FakeEthosUCompute::Context c = compute_context_locked();
        const FakeEthosUCompute::Result r = compute->dma(c);
        if (r == FakeEthosUCompute::Result::BusError) return false;
        if (r == FakeEthosUCompute::Result::Done) {
          ++computed_;
          return true;
        }
      }
      ++unmodelled_dma_;
      return true;
    }
    const uint64_t length = param_address_locked(0x4032);
    const uint64_t src = region_base_locked(src_region & 7) + param_address_locked(0x4030);
    const uint64_t dst = region_base_locked(dst_region & 7) + param_address_locked(0x4031);
    if (length == 0) return true;
    if (!memory_ok || !memory_ok(src, length) || !memory_ok(dst, length)) return false;
    const uint8_t* from = hardware::driver::dma_pointer(src);
    uint8_t* to = hardware::driver::dma_pointer(dst);
    for (uint64_t k = 0; k < length; ++k) to[k] = from[k];
    ++dma_copies_;
    return true;
  }

  uint64_t read_status() {
    std::lock_guard<std::mutex> g(m_);
    if (resetting_ && !reset_never_completes) {
      if (reset_left_ == 0) {
        finish_reset_locked();
      } else {
        --reset_left_;
      }
    }
    return status_;
  }
  uint64_t read_qread() {
    std::lock_guard<std::mutex> g(m_);
    if (resetting_) violations_.push_back("QREAD read while reset_status is set");
    if (hang_moving && (status_ & 1)) offset_ += 4;
    return offset_;
  }

  void write_reset(uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    if (resetting_) {
      violations_.push_back("RESET written while reset_status is set");
      return;
    }
    // 5.1: refused unless privilege >= the NPU's and security not less secure than the NPU's.
    if ((cpl_ && !host_privileged) || (!csl_ && !host_secure)) {
      ++refused_resets_;
      return;
    }
    csl_ = host_secure ? (value & 2) != 0 : true;
    cpl_ = host_privileged ? (value & 1) != 0 : false;
    begin_reset_locked();
  }

  void write_cmd(uint32_t value) {
    bool raised = false;
    {
      std::lock_guard<std::mutex> g(m_);
      note_write_locked(kCmd);
      if (resetting_) return;
      if (value & 2) status_ &= ~((1u << 1) | (1u << 6));
      status_ &= ~(value & 0xFFFF0000u);
      regs_.poke(kCmd, value & 0xC);   // only the Q-channel enables read back
      if ((value & 1) && (status_ & 1) == 0) {
        ++starts_;
        offset_ = 0;
        status_ |= 1;
        stream_ = regs_.peek(kQbase) | (kind_ == Kind::U55 ? 0 : (regs_.peek(kQbase + 4) << 32));
        size_ = static_cast<uint32_t>(regs_.peek(kQsize));
        pending_ = true;
        if (run_on_start) {
          pending_ = false;
          raised = execute_locked();
        }
      }
    }
    if (raised && raise) raise();
  }

  void queue_written(uint32_t offset) {
    std::lock_guard<std::mutex> g(m_);
    note_write_locked(offset);
    if (status_ & 1) {
      violations_.push_back("QBASE/QSIZE written while the stream runs");
      return;
    }
    status_ &= ~(1u << 5);   // 10.1 step 4: clears cmd_end_reached
  }

  void write_pmcr(uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    note_write_locked(pmu(kPmcr));
    if (value & 2) for (uint32_t& c : event_count_) c = 0;
    if (value & 4) cycles_ = 0;
    const uint32_t num = kind_ == Kind::U85 ? 0x4000 : 0x2000;
    regs_.poke(pmu(kPmcr), (value & 0x9) | num);
  }

  bool command_known(uint16_t code, uint16_t param, uint32_t payload, bool* cmd1) const {
    auto look = [&](const auto& list) {
      for (const auto& c : list) {
        if (c.code == code) return true;
      }
      return false;
    };
    (void)param;
    (void)payload;
    *cmd1 = (code & 0x4000) != 0;
    if (kind_ == Kind::U55) return look(hardware::ethos_u::cmd::u55::kCommands);
    if (kind_ == Kind::U65) return look(hardware::ethos_u::cmd::u65::kCommands);
    return look(hardware::ethos_u::cmd::u85::kCommands);
  }

  void fail_locked(uint32_t bits, uint32_t channel) {
    status_ = (status_ & ~1u) | bits | (1u << 1) | (channel << 12);
    if (bits & (1u << 2)) {
      const uint32_t qconfig = static_cast<uint32_t>(regs_.peek(kQconfig)) & 3;
      if (qconfig >= 2) status_ |= 1u << 11;   // port M1 / AXI_EXT
    }
    ++interrupts_;
  }

  // Returns whether the interrupt is to be raised.
  bool execute_locked() {
    if (bus_error || (memory_ok && !memory_ok(stream_, size_))) {
      fail_locked(1u << 2, 0);
      return true;
    }
    if (hang) return false;
    const uint8_t* words = hardware::driver::dma_pointer(stream_);
    const uint32_t count = size_ / 4;
    auto word = [&](uint32_t i) {
      return static_cast<uint32_t>(words[4 * i]) | (static_cast<uint32_t>(words[4 * i + 1]) << 8) | (static_cast<uint32_t>(words[4 * i + 2]) << 16) |
             (static_cast<uint32_t>(words[4 * i + 3]) << 24);
    };
    uint32_t i = offset_ / 4;
    while (i < count) {
      offset_ = 4 * i;
      if (offset_ == parse_error_at) {
        fail_locked(1u << 4, 0);
        return true;
      }
      const uint32_t header = word(i);
      const uint16_t code = static_cast<uint16_t>(header & 0xFFFF);
      const uint16_t param = static_cast<uint16_t>(header >> 16);
      const uint32_t control = (header >> 14) & 3;
      bool cmd1 = false;
      if ((header & 0x3C00) != 0 || control > 1 || !command_known(code, param, 0, &cmd1)) {
        fail_locked(1u << 4, 0);
        return true;
      }
      if (cmd1 && i + 1 >= count) {
        fail_locked(1u << 4, 0);
        return true;
      }
      executed_.push_back(code);
      if (code >= 0x0100) params_[code] = {param, cmd1 ? word(i + 1) : 0u};
      i += cmd1 ? 2 : 1;
      if (code == 0x0010 && !dma_locked()) {   // NPU_OP_DMA_START
        fail_locked(1u << 2, 0);
        return true;
      }
      if ((code == 0x0002 || code == 0x0003 || code == 0x0005 || code == 0x0006) && !operation_locked(code, param)) {
        fail_locked(1u << 2, 0);
        return true;
      }
      if (code == 0x0000) {   // NPU_OP_STOP
        status_ = (status_ & ~1u) | (uint32_t{param} << 16) | (1u << 1) | fault_bits;
        if (i == count) status_ |= 1u << 5;
        offset_ = 4 * (i - 1);
        ++interrupts_;
        return true;
      }
      if (code == 0x0001) {   // NPU_OP_IRQ: raise, keep running (the model pauses here until the next run())
        status_ |= (uint32_t{param} << 16) | (1u << 1);
        offset_ = 4 * i;
        pending_ = true;
        ++interrupts_;
        return true;
      }
    }
    fail_locked(1u << 4, 0);   // ran out of words without a stop (assumption, see the top)
    return true;
  }

  Kind kind_;
  RegisterModel regs_;
  uint32_t id_ = 0, config_ = 0;
  std::vector<uint32_t> offsets_;
  mutable std::mutex m_;
  uint32_t status_ = 0;
  bool resetting_ = false;
  uint32_t reset_left_ = 0;
  bool cpl_ = false, csl_ = true;
  uint32_t resets_ = 0, refused_resets_ = 0, starts_ = 0, interrupts_ = 0;
  bool pending_ = false;
  uint64_t stream_ = 0;
  uint32_t size_ = 0;
  uint32_t offset_ = 0;
  uint32_t enabled_ = 0;
  uint64_t cycles_ = 0;
  uint32_t event_count_[8] = {};
  uint32_t overflow_ = 0, overflow_enabled_ = 0;
  bool wrap_after_read_[8] = {};
  uint32_t wrap_to_[8] = {};
  bool carry_on_high_read_ = false;
  std::vector<uint32_t> executed_;
  std::map<uint16_t, std::pair<uint16_t, uint32_t>> params_;
  uint32_t dma_copies_ = 0, unmodelled_dma_ = 0, computed_ = 0, unmodelled_ops_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
