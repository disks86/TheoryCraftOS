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

// Host test model of the MCU firmware of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 5.2, 5.4, 6, 8.2, 8.4..8.7), on top of
// tests/FakeMaliCsfGpu.hpp. It is written from the document, with its own offsets (it includes nothing of the unit):
//   - MCU_CONTROL / MCU_STATUS: AUTO boots the firmware after `boot_delay_us`, 0 disables it after `stop_delay_us`;
//   - the firmware reaches memory only through AS0: it walks the LPAE stage-1 tables AS_TRANSTAB points at (9.1), and checks the attributes of the
//     interface section (writable, not executable, non-cacheable) and of the code section (read-only, executable);
//   - at boot it writes the global, CSG and CS control blocks of 8.5 into the interface section (a layout that fits the section), clears
//     halt_status, sets MCU_STATUS ENABLED and raises JOB_IRQ bit 31;
//   - doorbell 0 makes it look at the GLB req word after `response_delay_us`: host events (CFG_*, PROTM_ENTER, PERFCNT_SAMPLE, PING,
//     FWCFG_UPDATE, CFG_EVICTION_TIMER) are acknowledged by toggling ack, configuration bits (HALT or STATE, PERFCNT_ENABLE, COUNTER_ENABLE,
//     IDLE_ENABLE, ITER_TRACE_ENABLE, YIELD_ENABLE) copied into ack; a change of ack under ack_irq_mask raises JOB_IRQ bit 31; a halt request
//     sets MCU_STATUS HALT after `halt_delay_us`; a debug_req DEBUG_RUN with RUN_MODE 1 writes the core-dump save area and toggles debug_ack;
//   - `on_glb_doorbell` (a board's hook) runs after each look at the GLB words of a running firmware: the CSG side of the firmware
//     (tests/FakeMaliCsfBoard.hpp runs tests/FakeMaliCsfCsgFirmware.hpp there);
//   - inject_fatal() sets MCU_STATUS FATAL, the GLB ack FATAL level, halt_status and fatal_info; write_log() appends to the "fwlog" trace buffer
//     the host described in the firmware's variables (8.2 TRACE_BUFFER).
//
// Assumptions of this model (where the document leaves the behaviour open):
//   - The firmware writes the control blocks at every boot (the document only says the host reads them at the first one) and does not touch the
//     GLB ack word at boot, so a halted firmware's state survives a fast restart.
//   - A halted firmware ignores doorbells; booting with the halt still requested in GLB req is recorded as a violation (8.7: the fast restart
//     clears it first).
//   - The interface version decides HALT (< 4.1.0: bit 0 as a level) versus STATE (>= 4.1.0) as in 8.6.
//   - Delays are driver-waited time (FakeDriverTime::at); a switch drops the answer altogether.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfGpu.hpp"

namespace drivertest {

class FakeMaliCsfMcu {
 public:
  struct Config {
    uint32_t version = 0x0300'0000;       // interface 3.0.0 (HALT bit); 0x0401'0000 for the STATE field
    uint32_t features = 0;
    uint32_t group_num = 8, stream_num = 8;
    uint32_t csg_features = 1, suspend_size = 0x8000, protm_suspend_size = 0x4000;
    uint32_t cs_features = 95u | 8u << 8 | 7u << 16;   // 96 work registers, 8 scoreboards, compute, fragment, tiler
    uint32_t perfcnt_size = 0x0001'0010, prfcnt_features = 1;
    uint32_t shared_va = 0x0400'0000, shared_bytes = 0x10000;
    uint32_t code_va = 0x0080'0000;
    uint32_t core_dump_va = 0;            // the CORE_DUMP save area (0: no core dump)
    uint32_t verbosity_va = 0;            // the "Log verbosity" CONFIG variable, recorded at each FWCFG_UPDATE
    uint32_t fwlog_vars_va = 0;           // the "fwlog" TRACE_BUFFER variables: size, insert, extract, data, enable (+0x00..+0x10)
    uint64_t boot_delay_us = 400, response_delay_us = 20, halt_delay_us = 50, stop_delay_us = 30;
  };
  enum class LayoutFault { None, VersionZero, GlbInputOutside, GroupNumLow, GroupNumHigh, StreamNumLow, StreamNumHigh, GroupMismatch,
                           StreamMismatch, Misaligned, CsOutputOutside };
  struct GlbSnapshot {
    uint32_t req = 0, ack_irq_mask = 0, poweroff_timer = 0, idle_timer = 0, progress_timer = 0;
    uint64_t core_en_mask = 0;
  };
  struct TraceDescription {
    uint32_t size = 0, insert_va = 0, extract_va = 0, data_va = 0, enable[2] = {};
  };

  FakeMaliCsfMcu(FakeMaliCsfGpu& gpu, FakeDriverTime& time, const Config& config) : gpu_(gpu), time_(time), config_(config) {
    RegisterModel& r = gpu_.registers();
    r.define(kMcuControl).on_write([this](uint64_t value) { control(static_cast<uint32_t>(value)); });
    r.define(kMcuStatus).reset_value(0);
    r.define(kDoorbell0).on_write([this](uint64_t) { doorbell(); });
    for (uint32_t n = 1; n < 24; ++n) r.define(kDoorbell0 + 0x10000 * n).on_write([this, n](uint64_t) { ++doorbells[n]; });
    compute_layout();
  }

  // --- Switches.
  bool boot_never = false, boot_fatal = false, ignore_requests = false, ignore_pings = false, halt_never = false, stop_never = false;
  bool core_dump_invalid = false, ignore_debug = false;
  uint32_t drop_boots = 0;                  // the next boots of this many MCU_CONTROL writes do not happen
  LayoutFault layout_fault = LayoutFault::None;
  std::function<void()> on_glb_doorbell;

  // --- What happened.
  uint32_t boots = 0, pings = 0, halts = 0, fwcfg_updates = 0, doorbells[24] = {};
  std::vector<uint32_t> mcu_control_writes, verbosity_at_update;
  std::vector<std::string> violations;
  GlbSnapshot glb;
  TraceDescription trace;
  bool trace_described = false;

  uint32_t status() const { return static_cast<uint32_t>(gpu_.registers().peek(kMcuStatus)); }
  const Config& config() const { return config_; }

  // The firmware's view of its memory: AS0's translation of a VA, or nullptr when it is not mapped. `entry` gets the leaf entry.
  uint8_t* translate(uint64_t va, uint64_t* entry = nullptr) const {
    const uint64_t transtab = gpu_.read64(kAs0 + 0x00), transcfg = gpu_.read64(kAs0 + 0x30);
    if ((transcfg & 0xF) != 6 || transtab == 0) return nullptr;
    const uint32_t va_bits = 55 - static_cast<uint32_t>((transcfg >> 6) & 0x1F);
    if (va_bits < 25 || va_bits > 48 || (va >> va_bits) != 0) return nullptr;
    uint32_t level = va_bits > 39 ? 0 : va_bits > 30 ? 1 : 2;
    uint64_t table = transtab & 0x0000'FFFF'FFFF'F000ull;
    for (;; ++level) {
      const uint32_t shift = 12 + 9 * (3 - level);
      const uint64_t index = (va >> shift) & 0x1FF;
      uint64_t descriptor;
      memcpy(&descriptor, reinterpret_cast<const uint8_t*>(table) + index * 8, 8);
      if ((descriptor & 1) == 0) return nullptr;
      const uint64_t address = descriptor & 0x0000'FFFF'FFFF'F000ull;
      if (level == 3 || (descriptor & 3) == 1) {
        if (level == 3 && (descriptor & 3) != 3) return nullptr;
        if (level == 0) return nullptr;
        if (entry) *entry = descriptor;
        return reinterpret_cast<uint8_t*>(address + (va & ((uint64_t{1} << shift) - 1)));
      }
      table = address;
    }
  }
  bool read_word(uint64_t va, uint32_t* out) const {
    uint8_t* p = translate(va);
    if (!p) return false;
    memcpy(out, p, 4);
    return true;
  }
  bool write_word(uint64_t va, uint32_t value) const {
    uint8_t* p = translate(va);
    if (!p) return false;
    memcpy(p, &value, 4);
    return true;
  }
  // Words of the interface section by offset (the host's view is the same memory).
  uint32_t shared(uint32_t offset) const {
    uint32_t v = 0;
    (void)read_word(config_.shared_va + offset, &v);
    return v;
  }
  void set_shared(uint32_t offset, uint32_t value) const { (void)write_word(config_.shared_va + offset, value); }
  uint32_t glb_input_offset() const { return kGlbInput; }
  uint32_t glb_output_offset() const { return kGlbOutput; }

  void inject_fatal(uint32_t halt_status, uint64_t info, bool ack_bit, bool status_fatal) {
    if (ack_bit) set_shared(kGlbOutput, shared(kGlbOutput) | (1u << 27));
    set_shared(kGlbOutput + 0x10, halt_status);
    set_shared(kGlbOutput + 0x20, static_cast<uint32_t>(info));
    set_shared(kGlbOutput + 0x24, static_cast<uint32_t>(info >> 32));
    if (status_fatal) gpu_.registers().poke(kMcuStatus, 3);
    gpu_.registers().poke_bits(kJobIrqRawstat, 1u << 31);
  }
  // Appends `text` to the fwlog buffer the host described, wrapping, and moves the firmware's insert offset. False without a description.
  bool write_log(const std::string& text) {
    if (!trace_described || trace.size == 0) return false;
    uint32_t insert = 0;
    if (!read_word(trace.insert_va, &insert) || insert >= trace.size) return false;
    for (char c : text) {
      uint8_t* p = translate(trace.data_va + insert);
      if (!p) return false;
      *p = static_cast<uint8_t>(c);
      insert = (insert + 1) % trace.size;
    }
    return write_word(trace.insert_va, insert);
  }

  static constexpr uint32_t kMcuControl = 0x700, kMcuStatus = 0x704, kDoorbell0 = 0x80000, kJobIrqRawstat = 0x1000, kAs0 = 0x2400;
  static constexpr uint32_t kGlbInput = 0x3000, kGlbOutput = 0x4000, kCsgInputBase = 0x5000, kCsgOutputBase = 0x7000, kCsBase = 0x8000;
  static constexpr uint32_t kGroupStride = 0x100, kStreamStride = 0x10;

 private:
  void later(uint64_t delay, std::function<void()> action) {
    if (delay) time_.at(delay, std::move(action));
    else action();
  }
  void compute_layout() {
    const uint32_t streams = config_.group_num * config_.stream_num;
    cs_output_base_ = kCsBase + streams * 0x60;
  }
  uint32_t csg_input(uint32_t i) const { return kCsgInputBase + i * 0x80; }
  uint32_t csg_output(uint32_t i) const { return kCsgOutputBase + i * 0x20; }
  uint32_t cs_input(uint32_t i, uint32_t j) const { return kCsBase + (i * config_.stream_num + j) * 0x60; }
  uint32_t cs_output(uint32_t i, uint32_t j) const { return cs_output_base_ + (i * config_.stream_num + j) * 0xE0; }
  bool v41() const { return config_.version >= 0x0401'0000; }

  void control(uint32_t value) {
    mcu_control_writes.push_back(value);
    if ((value & 3) == 2 || (value & 3) == 1) {
      later(config_.boot_delay_us, [this] { boot(); });
    } else if ((value & 3) == 0) {
      if (!stop_never) later(config_.stop_delay_us, [this] { gpu_.registers().poke(kMcuStatus, 0); });
    }
  }

  void boot() {
    uint64_t entry = 0;
    if (!translate(config_.shared_va, &entry)) {
      violations.push_back("boot: the interface section is not mapped through AS0");
      return;
    }
    if (entry & (1ull << 7)) violations.push_back("boot: the interface section is mapped read-only");
    if (((entry >> 53) & 3) != 3) violations.push_back("boot: the interface section is executable");
    if (((entry >> 2) & 7) != 0) violations.push_back("boot: the interface section is mapped cacheable");
    uint64_t code = 0;
    if (!translate(config_.code_va, &code)) violations.push_back("boot: the code section is not mapped");
    else if (((code >> 53) & 3) != 0 || (code & (1ull << 7)) == 0) violations.push_back("boot: the code section is not read-only executable");
    if (boot_never) return;
    if (drop_boots) {
      --drop_boots;
      return;
    }
    if (boot_fatal) {
      gpu_.registers().poke(kMcuStatus, 3);
      return;
    }
    const uint32_t req = shared(kGlbInput);
    if (v41() ? ((req >> 12) & 7) == 1 : (req & 1) != 0) violations.push_back("boot: GLB req still asks for a halt");
    write_layout();
    set_shared(kGlbOutput + 0x10, 0);   // halt_status
    describe_trace();
    ++boots;
    gpu_.registers().poke(kMcuStatus, 1);
    gpu_.registers().poke_bits(kJobIrqRawstat, 1u << 31);
  }

  void write_layout() {
    const Config& c = config_;
    const uint32_t base = c.shared_va;
    set_shared(0x00, layout_fault == LayoutFault::VersionZero ? 0 : c.version);
    set_shared(0x04, c.features);
    set_shared(0x08, layout_fault == LayoutFault::GlbInputOutside ? base + c.shared_bytes - 0x800 : base + kGlbInput);
    set_shared(0x0C, base + kGlbOutput);
    uint32_t groups = c.group_num;
    if (layout_fault == LayoutFault::GroupNumLow) groups = 2;
    if (layout_fault == LayoutFault::GroupNumHigh) groups = 32;
    set_shared(0x10, groups);
    set_shared(0x14, kGroupStride);
    set_shared(0x18, c.perfcnt_size);
    set_shared(0x1C, 0);
    set_shared(0x20, c.prfcnt_features);
    for (uint32_t i = 0; i < c.group_num; ++i) {
      const uint32_t at = 0x1000 + i * kGroupStride;
      set_shared(at + 0x00, layout_fault == LayoutFault::GroupMismatch && i == c.group_num - 1 ? c.csg_features ^ 1 : c.csg_features);
      set_shared(at + 0x04, base + csg_input(i) + (layout_fault == LayoutFault::Misaligned && i == 1 ? 2 : 0));
      set_shared(at + 0x08, base + csg_output(i));
      set_shared(at + 0x0C, c.suspend_size);
      set_shared(at + 0x10, c.protm_suspend_size);
      uint32_t streams = c.stream_num;
      if (layout_fault == LayoutFault::StreamNumLow) streams = 7;
      if (layout_fault == LayoutFault::StreamNumHigh) streams = 33;
      set_shared(at + 0x14, streams);
      set_shared(at + 0x18, kStreamStride);
      for (uint32_t j = 0; j < c.stream_num; ++j) {
        const uint32_t cs = at + 0x40 + j * kStreamStride;
        set_shared(cs + 0x00, layout_fault == LayoutFault::StreamMismatch && i == 2 && j == 3 ? c.cs_features + 1 : c.cs_features);
        set_shared(cs + 0x04, base + cs_input(i, j));
        set_shared(cs + 0x08, layout_fault == LayoutFault::CsOutputOutside && i == 1 && j == 1 ? base + c.shared_bytes - 0x20 : base + cs_output(i, j));
      }
    }
  }

  void describe_trace() {
    if (!config_.fwlog_vars_va) return;
    TraceDescription t;
    bool ok = read_word(config_.fwlog_vars_va + 0x00, &t.size) && read_word(config_.fwlog_vars_va + 0x04, &t.insert_va) &&
              read_word(config_.fwlog_vars_va + 0x08, &t.extract_va) && read_word(config_.fwlog_vars_va + 0x0C, &t.data_va) &&
              read_word(config_.fwlog_vars_va + 0x10, &t.enable[0]) && read_word(config_.fwlog_vars_va + 0x14, &t.enable[1]);
    trace_described = ok && t.size != 0;
    if (!trace_described) return;
    trace = t;
    uint64_t entry = 0;
    if (!translate(t.data_va, &entry) || !translate(t.data_va + t.size - 1)) violations.push_back("boot: the fwlog data buffer is not mapped");
    else if (entry & (1ull << 7)) violations.push_back("boot: the fwlog data buffer is read-only");
    if (!translate(t.insert_va) || !translate(t.extract_va)) violations.push_back("boot: the fwlog insert / extract slots are not mapped");
    if ((t.insert_va & 63) != 0 || (t.extract_va & 63) != 0) violations.push_back("boot: a fwlog slot is not line aligned");
  }

  void doorbell() {
    ++doorbells[0];
    if (ignore_requests) return;
    later(config_.response_delay_us, [this] { process(); });
  }

  void process() {
    if (status() != 1) return;   // (halted or disabled: doorbells are not looked at)
    const uint32_t req = shared(kGlbInput), ack = shared(kGlbOutput);
    uint32_t events = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 16);
    if (ignore_pings) events &= ~(1u << 8);
    uint32_t config = (1u << 5) | (1u << 7) | (1u << 10) | (1u << 11) | (1u << 15);
    const uint32_t halt_bits = v41() ? 0x7000u : 1u;
    if (!halt_never) config |= halt_bits;
    const uint32_t toggled = (req ^ ack) & events;
    uint32_t next = ack ^ toggled;
    next = (next & ~config) | (req & config);
    if (toggled & (1u << 8)) ++pings;
    if (toggled & (1u << 9)) {
      ++fwcfg_updates;
      uint32_t v = 0;
      if (config_.verbosity_va && read_word(config_.verbosity_va, &v)) verbosity_at_update.push_back(v);
      describe_trace();
    }
    if (toggled & ((1u << 1) | (1u << 2) | (1u << 3))) {
      glb.req = req;
      glb.ack_irq_mask = shared(kGlbInput + 0x04);
      glb.progress_timer = shared(kGlbInput + 0x10);
      glb.poweroff_timer = shared(kGlbInput + 0x14);
      glb.core_en_mask = shared(kGlbInput + 0x18) | uint64_t{shared(kGlbInput + 0x1C)} << 32;
      glb.idle_timer = shared(kGlbInput + 0x80);
    }
    set_shared(kGlbOutput, next);
    bool raise = ((next ^ ack) & shared(kGlbInput + 0x04)) != 0;
    // Debug requests (8.6 debug_req / debug_ack).
    const uint32_t dreq = shared(kGlbInput + 0xFFC), dack = shared(kGlbOutput + 0xFFC);
    if (((dreq ^ dack) & (1u << 23)) && !ignore_debug) {
      if ((dreq >> 24) == 1 && config_.core_dump_va) {
        (void)write_word(config_.core_dump_va, core_dump_invalid ? 0 : 1);
        for (uint32_t i = 0; i < 16; ++i) (void)write_word(config_.core_dump_va + 4 * (i + 1), 0x1000 + i);
      }
      set_shared(kGlbOutput + 0xFFC, ((dack ^ (1u << 23)) & 0x00FF'FFFFu) | (dreq & 0xFF00'0000u));
      raise = true;
    }
    const bool halt = !halt_never && (v41() ? ((req >> 12) & 7) == 1 : (req & 1) != 0);
    if (halt) {
      ++halts;
      later(config_.halt_delay_us, [this] { gpu_.registers().poke(kMcuStatus, 2); });
    }
    if (raise) gpu_.registers().poke_bits(kJobIrqRawstat, 1u << 31);
    if (on_glb_doorbell) on_glb_doorbell();
  }

  FakeMaliCsfGpu& gpu_;
  FakeDriverTime& time_;
  Config config_;
  uint32_t cs_output_base_ = 0;
};

}  // namespace drivertest
