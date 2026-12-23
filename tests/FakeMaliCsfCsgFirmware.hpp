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

// Host test model of the CSG / CS side of a running Mali CSF firmware (docs/Hardware/Arm/MaliValhallCsf.md 5.4, 5.6, 6, 8.5, 10.2..10.5, 10.7,
// 10.10), written from the document with its own offsets (it includes nothing of the unit). It owns:
//   - the shared interface section (MCU VA 0x04000000) as plain memory, with the control blocks of 8.5 written at construction;
//   - a register model of the MMIO window's doorbell pages: doorbell 0 makes it look at GLB doorbell_req, then at the req word of every CSG whose
//     bit toggled, after `response_delay_us` of driver-waited time;
//   - per CSG: STATE requests applied and copied into ack (with checks: START needs an AS, SUSPEND only from a running group, RESUME only after a
//     suspend), ENDPOINT_CONFIG and STATUS_UPDATE toggled back; a change of ack under ack_irq_mask raises JOB IRQ bit n (collected in `irq`);
//     the CSG doorbell_req toggles make it look at those CS req words: STATE and the IDLE_* configuration copied into ack, with checks on a START
//     (ring fields, doorbell id n + 1, ack_irq_mask all ones);
//   - injection of firmware events: GLB IDLE, CSG SYNC_UPDATE / IDLE / PROGRESS_TIMER_EVENT, CS FATAL / FAULT / TILER_OOM / PROTM_PENDING with
//     their fault words (toggled in ack, cs_irq_req toggled, the IRQ bit raised), and the CS status words a status update or a suspend reports.
//
// Assumptions of this model (where the document leaves the behaviour open):
//   - Requests of a CSG are looked at only when its GLB doorbell bit toggled, and its CS requests only when their CSG doorbell bit toggled or the
//     group starts or resumes (so a STOP written without a doorbell stays pending in req, as the document allows).
//   - The JOB IRQ line is the `irq` accumulator: the test plays the interrupt routine (reads and clears it).
//   - `ignore_csg` drops every answer of a CSG; `ignore_state` drops the answer to one STATE value only.
//   - Placement: by default the model owns the section and writes the control blocks itself (the offsets below). The second constructor runs it
//     on memory another model owns (tests/FakeMaliCsfBoard.hpp: the interface section the MCU model published), with that model's block
//     offsets; it then defines no doorbell registers, and look() is what doorbell 0 does.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeMaliCsfCsgFirmware {
 public:
  static constexpr uint32_t kSectionVa = 0x0400'0000;
  static constexpr uint32_t kGlbIn = 0x8000, kGlbOut = 0x9000;
  static constexpr uint32_t kCsgStride = 0x200, kCsStride = 0x0C;
  static constexpr uint32_t kDoorbellBase = 0x80000, kDoorbellStride = 0x10000;

  struct Config {
    uint32_t version = 0x0300'0000;
    uint32_t group_num = 8, stream_num = 8;
    uint32_t cs_features = 95u | 8u << 8 | 7u << 16;
    uint32_t doorbells = 24;
    uint64_t response_delay_us = 20;
    uint32_t perfcnt_size = 0, prfcnt_features = 0;   // the global control block's counter fields (8.5, 10.12)
  };
  // Where the blocks are, as offsets into the section.
  struct Placement {
    uint32_t glb_in = kGlbIn, glb_out = kGlbOut;
    uint32_t csg_in_base = 0xA000, csg_in_stride = 0x100, csg_out_base = 0xA080, csg_out_stride = 0x100;
    uint32_t cs_in_base = 0xC000, cs_in_stride = 0x200, cs_out_base = 0xC100, cs_out_stride = 0x200;
  };
  struct Group {
    uint32_t state = 0;             // last applied STATE (0 terminate / never started, 1 start, 2 suspend, 3 resume)
    bool running = false, suspended = false;
    uint32_t starts = 0, resumes = 0, suspends = 0, terminates = 0, endpoint_configs = 0, status_updates = 0;
    uint32_t endpoint = 0;          // endpoint_req (or the low word of endpoint_req2) at the last ENDPOINT_CONFIG
    uint32_t config = 0;
    uint64_t allow_compute = 0, allow_fragment = 0, suspend_buf = 0, protm_suspend_buf = 0;
    uint32_t allow_other = 0;
    uint32_t cs_started = 0;        // bit j: CS j STATE START acknowledged
  };

  FakeMaliCsfCsgFirmware(FakeDriverTime& time, const Config& config) : time_(time), config_(config), gpu_("gpu", 0x200000) {
    memory_.assign(section_bytes(), 0);
    mem_ = memory_.data();
    mem_bytes_ = memory_.size();
    write_layout();
    gpu_.define(kDoorbellBase).on_write([this](uint64_t) {
      ++doorbell0;
      if (config_.response_delay_us == 0) process();
      else time_.at(config_.response_delay_us, [this] { process(); });
    });
    for (uint32_t n = 1; n < config_.doorbells; ++n) gpu_.define(kDoorbellBase + kDoorbellStride * n).on_write([this, n](uint64_t) { ++kicks[n]; });
    groups.assign(config_.group_num, Group{});
  }
  // On memory another model owns (see Placement above).
  FakeMaliCsfCsgFirmware(FakeDriverTime& time, const Config& config, const Placement& placement, uint8_t* memory, uint64_t bytes)
      : time_(time), config_(config), gpu_("gpu", 0x1000), place_(placement), mem_(memory), mem_bytes_(bytes) {
    groups.assign(config_.group_num, Group{});
  }
  // What doorbell 0 makes the firmware do (the GLB doorbell bits, then the CSGs whose bit toggled), now.
  void look() { process(); }

  // --- Switches.
  std::vector<bool> ignore_csg = std::vector<bool>(32, false);
  std::vector<int> ignore_state = std::vector<int>(32, -1);   // a STATE value this CSG never answers

  // Runs first whenever doorbell 0 is looked at (a test's model of other GLB requests, such as the counters of 10.12).
  std::function<void()> on_doorbell0;

  // --- What happened.
  uint32_t doorbell0 = 0, kicks[64] = {};
  uint32_t irq = 0;                   // JOB IRQ bits raised and not taken yet
  std::vector<Group> groups;
  std::vector<std::string> violations;

  RegisterModel& gpu() { return gpu_; }
  uint8_t* memory() { return mem_; }
  uint64_t memory_bytes() const { return mem_bytes_; }
  uint32_t take_irq() {
    const uint32_t bits = irq;
    irq = 0;
    return bits;
  }

  // Offsets of the blocks (in the section).
  uint32_t csg_in(uint32_t n) const { return place_.csg_in_base + n * place_.csg_in_stride; }
  uint32_t csg_out(uint32_t n) const { return place_.csg_out_base + n * place_.csg_out_stride; }
  uint32_t cs_in(uint32_t n, uint32_t j) const { return place_.cs_in_base + (n * config_.stream_num + j) * place_.cs_in_stride; }
  uint32_t cs_out(uint32_t n, uint32_t j) const { return place_.cs_out_base + (n * config_.stream_num + j) * place_.cs_out_stride; }

  uint32_t r32(uint32_t offset) const {
    uint32_t v = 0xFFFFFFFFu;
    if (uint64_t{offset} + 4 <= mem_bytes_) memcpy(&v, mem_ + offset, 4);
    return v;
  }
  void w32(uint32_t offset, uint32_t value) {
    if (uint64_t{offset} + 4 <= mem_bytes_) memcpy(mem_ + offset, &value, 4);
  }
  uint64_t r64(uint32_t offset) const { return r32(offset) | uint64_t{r32(offset + 4)} << 32; }
  void w64(uint32_t offset, uint64_t value) {
    w32(offset, static_cast<uint32_t>(value));
    w32(offset + 4, static_cast<uint32_t>(value >> 32));
  }

  // --- Firmware events.
  void raise_global_idle() {
    w32(place_.glb_out, r32(place_.glb_out) ^ (1u << 26));
    irq |= 1u << 31;
  }
  void raise_csg_event(uint32_t n, uint32_t bits) {
    w32(csg_out(n), r32(csg_out(n)) ^ bits);
    irq |= 1u << n;
  }
  // `bits`: FATAL 30, FAULT 31, TILER_OOM 26, PROTM_PENDING 27.
  void raise_cs_event(uint32_t n, uint32_t j, uint32_t bits, uint32_t word = 0, uint64_t info = 0) {
    if (bits & (1u << 30)) {
      w32(cs_out(n, j) + 0x84, word);
      w64(cs_out(n, j) + 0x90, info);
    }
    if (bits & (1u << 31)) {
      w32(cs_out(n, j) + 0x80, word);
      w64(cs_out(n, j) + 0x88, info);
    }
    w32(cs_out(n, j), r32(cs_out(n, j)) ^ bits);
    w32(csg_out(n) + 0x0C, r32(csg_out(n) + 0x0C) ^ (1u << j));
    irq |= 1u << n;
  }
  void set_heap_counters(uint32_t n, uint32_t j, uint32_t vt_start, uint32_t vt_end, uint32_t frag_end, uint64_t heap_address) {
    w32(cs_out(n, j) + 0xC0, vt_start);
    w32(cs_out(n, j) + 0xC4, vt_end);
    w32(cs_out(n, j) + 0xCC, frag_end);
    w64(cs_out(n, j) + 0xD0, heap_address);
  }
  // The CS status words (10.2) reported from now on.
  void set_cs_status(uint32_t n, uint32_t j, uint32_t blocked_reason, uint32_t scoreboards, uint32_t wait = 0, uint64_t sync_ptr = 0,
                     uint64_t sync_value = 0, uint64_t cmd_ptr = 0) {
    w64(cs_out(n, j) + 0x40, cmd_ptr);
    w32(cs_out(n, j) + 0x48, wait);
    w64(cs_out(n, j) + 0x50, sync_ptr);
    w32(cs_out(n, j) + 0x58, static_cast<uint32_t>(sync_value));
    w32(cs_out(n, j) + 0x64, static_cast<uint32_t>(sync_value >> 32));
    w32(cs_out(n, j) + 0x5C, scoreboards);
    w32(cs_out(n, j) + 0x60, blocked_reason);
  }
  void set_group_idle(uint32_t n, bool idle) { w32(csg_out(n) + 0x18, idle ? 1 : 0); }
  void set_progress_state(uint32_t n, uint32_t endpoint) { w32(csg_out(n) + 0x1C, endpoint); }

 private:
  uint64_t section_bytes() const { return 0xC000 + uint64_t{config_.group_num} * config_.stream_num * 0x200; }

  void write_layout() {
    w32(0x00, config_.version);
    w32(0x08, kSectionVa + kGlbIn);
    w32(0x0C, kSectionVa + kGlbOut);
    w32(0x10, config_.group_num);
    w32(0x14, kCsgStride);
    w32(0x18, config_.perfcnt_size);
    w32(0x20, config_.prfcnt_features);
    for (uint32_t n = 0; n < config_.group_num; ++n) {
      const uint32_t c = 0x1000 + n * kCsgStride;
      w32(c + 0x00, 1);
      w32(c + 0x04, kSectionVa + csg_in(n));
      w32(c + 0x08, kSectionVa + csg_out(n));
      w32(c + 0x0C, 0x8000);
      w32(c + 0x10, 0x4000);
      w32(c + 0x14, config_.stream_num);
      w32(c + 0x18, kCsStride);
      for (uint32_t j = 0; j < config_.stream_num; ++j) {
        const uint32_t s = c + 0x40 + j * kCsStride;
        w32(s + 0x00, config_.cs_features);
        w32(s + 0x04, kSectionVa + cs_in(n, j));
        w32(s + 0x08, kSectionVa + cs_out(n, j));
      }
    }
  }

  void violation(const std::string& text) { violations.push_back(text); }

  void process() {
    if (on_doorbell0) on_doorbell0();
    const uint32_t req = r32(place_.glb_in + 0x08), ack = r32(place_.glb_out + 0x08);
    w32(place_.glb_out + 0x08, req);
    for (uint32_t changed = req ^ ack; changed != 0; changed &= changed - 1) {
      const uint32_t n = static_cast<uint32_t>(__builtin_ctz(changed));
      if (n >= config_.group_num) {
        violation("GLB doorbell bit " + std::to_string(n) + " without a CSG");
        continue;
      }
      process_csg(n);
    }
  }

  void process_csg(uint32_t n) {
    if (ignore_csg[n]) return;
    Group& g = groups[n];
    const uint32_t req = r32(csg_in(n)), ack = r32(csg_out(n));
    uint32_t next = ack;
    bool look_at_all_cs = false;
    const uint32_t state = req & 7;
    if (state != (ack & 7) && ignore_state[n] != static_cast<int>(state)) {
      if (state == 1 || state == 3) {
        const uint32_t as = r32(csg_in(n) + 0x50) & 0xF;
        if (as == 0) violation("CSG " + std::to_string(n) + " started without an AS");
        if (state == 3 && !g.suspended) violation("CSG " + std::to_string(n) + " resumed without a suspend");
        if (state == 1) ++g.starts;
        else ++g.resumes;
        g.config = r32(csg_in(n) + 0x50);
        g.allow_compute = r64(csg_in(n) + 0x20);
        g.allow_fragment = r64(csg_in(n) + 0x28);
        g.allow_other = r32(csg_in(n) + 0x30);
        g.suspend_buf = r64(csg_in(n) + 0x40);
        g.protm_suspend_buf = r64(csg_in(n) + 0x48);
        if (r32(csg_in(n) + 0x04) != 0xFFFFFFFFu) violation("CSG " + std::to_string(n) + " ack_irq_mask not all ones");
        g.running = true;
        g.suspended = false;
        look_at_all_cs = true;
      } else if (state == 2) {
        if (!g.running) violation("CSG " + std::to_string(n) + " suspended while not running");
        ++g.suspends;
        g.running = false;
        g.suspended = true;
      } else if (state == 0) {
        ++g.terminates;
        g.running = g.suspended = false;
      } else {
        violation("CSG " + std::to_string(n) + " STATE " + std::to_string(state));
      }
      g.state = state;
      next = (next & ~7u) | state;
    }
    if ((req ^ ack) & (1u << 4)) {
      ++g.endpoint_configs;
      g.endpoint = r32(csg_in(n) + (config_.version >= 0x0400'0000 ? 0x38 : 0x34));
      next ^= 1u << 4;
    }
    if ((req ^ ack) & (1u << 5)) {
      ++g.status_updates;
      next ^= 1u << 5;
    }
    // The CSG doorbell: CS requests.
    const uint32_t db_req = r32(csg_in(n) + 0x08), db_ack = r32(csg_out(n) + 0x08);
    w32(csg_out(n) + 0x08, db_req);
    const uint32_t streams = config_.stream_num >= 32 ? 0xFFFFFFFFu : (1u << config_.stream_num) - 1;
    for (uint32_t cs = look_at_all_cs ? ((db_req ^ db_ack) | streams) & streams : (db_req ^ db_ack) & streams; cs != 0; cs &= cs - 1)
      process_cs(n, static_cast<uint32_t>(__builtin_ctz(cs)));
    w32(csg_out(n), next);
    if ((next ^ ack) & r32(csg_in(n) + 0x04)) irq |= 1u << n;
  }

  void process_cs(uint32_t n, uint32_t j) {
    Group& g = groups[n];
    const uint32_t req = r32(cs_in(n, j)), ack = r32(cs_out(n, j));
    const uint32_t config_bits = 7u | 0x1F00u;   // STATE and IDLE_* (10.2)
    if (((req ^ ack) & config_bits) == 0) return;
    if ((req & 7) == 1 && (ack & 7) != 1) {
      const std::string id = "CS " + std::to_string(n) + "/" + std::to_string(j);
      const uint32_t size = r32(cs_in(n, j) + 0x18);
      if (size == 0 || (size & (size - 1)) != 0) violation(id + " ring size");
      if (r64(cs_in(n, j) + 0x10) == 0) violation(id + " ring base");
      if (r64(cs_in(n, j) + 0x38) != r64(cs_in(n, j) + 0x30) + 0x1000) violation(id + " pointer page halves");
      if (((r32(cs_in(n, j) + 0x04) >> 8) & 0xFF) != n + 1) violation(id + " doorbell id");
      if (r32(cs_in(n, j) + 0x0C) != 0xFFFFFFFFu) violation(id + " ack_irq_mask");
      g.cs_started |= 1u << j;
    }
    if ((req & 7) == 0) g.cs_started &= ~(1u << j);
    w32(cs_out(n, j), (ack & ~config_bits) | (req & config_bits));
  }

  FakeDriverTime& time_;
  Config config_;
  RegisterModel gpu_;
  Placement place_;
  std::vector<uint8_t> memory_;
  uint8_t* mem_ = nullptr;
  uint64_t mem_bytes_ = 0;
};

}  // namespace drivertest
