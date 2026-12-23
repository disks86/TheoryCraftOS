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

// Host tests only: the register BAR of a Gen7 GT as far as the tests of this unit need it, written from
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.md and not from the driver.
//
// Assumptions (each a reading of the document, not a measurement):
//  1. A masked register (section 6, "Masked registers") stores bits 15:0 where bits 31:16 of the write are set and keeps the others;
//     bits 31:16 read back as 0.
//  2. Every other register is plain storage (reads what was last written, or its reset value).
//  3. reset_gt() returns every register to its reset value, as a full GT reset does (the workaround registers lose their values).
//  4. follow_forcewake() (section 6, opt-in): the masked request registers FORCEWAKE_MT 0xa188, FORCEWAKE_VLV 0x1300b0 and
//     FORCEWAKE_MEDIA_VLV 0x1300b8 store their low 16 bits; the legacy FORCEWAKE 0xa18c stores a plain value. Each acknowledge shows bit 0
//     of its request at once (0x130040 and 0x130044 follow 0xa188, 0x130090 follows 0xa18c, 0x1300b4 and 0x1300bc the Bay Trail pair).
//     ECOBUS 0xa180 bit 5 reads `mt_enabled`. GEN6_GT_THREAD_STATUS reads 0, GTFIFOCTL 64 free entries. `awake()` says whether any request is set; with
//     `gate_registers` a read of a render-engine register (0x2000-0x3fff) made while no request is set returns 0 and a write is dropped
//     (the "RING_TAIL reads back only with forcewake" check of section 18 item 2).
//  5. pcode_model() (section 6, opt-in): a MAILBOX write with bit 31 records (command, DATA0, DATA1) in `pcode_log`; the busy bit then
//     reads set for `pcode_busy_reads` reads (all of them when `pcode_never_done`), after which MAILBOX reads `pcode_error` in bits 7:0
//     and a read command's reply (`pcode_reply`, called with the command and DATA0) is in DATA0 / DATA1.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelGen7Gt {
 public:
  explicit FakeIntelGen7Gt(EventLog* log = nullptr) : regs("bar0", 0x200000, log) {}

  // Makes `offset` a masked register whose value after reset is `reset`.
  void masked(uint32_t offset, uint32_t reset = 0) {
    {
      std::lock_guard<std::mutex> g(m_);
      masked_[offset] = reset & 0xffffu;
    }
    regs.define(offset).reset_value(reset & 0xffffu).on_write([this, offset](uint64_t v) {
      uint32_t now;
      {
        std::lock_guard<std::mutex> g(m_);
        const uint32_t mask = static_cast<uint32_t>(v >> 16) & 0xffffu;
        now = (masked_[offset] & ~mask) | (static_cast<uint32_t>(v) & mask);
        masked_[offset] = now;
      }
      regs.poke(offset, now);
    });
  }
  // A plain register with a reset value.
  void plain(uint32_t offset, uint32_t reset) {
    {
      std::lock_guard<std::mutex> g(m_);
      plain_[offset] = reset;
    }
    regs.define(offset).reset_value(reset);
  }
  // A full GT reset: every defined register back to its reset value.
  void reset_gt() {
    regs.reset();
    std::lock_guard<std::mutex> g(m_);
    for (auto& [offset, value] : masked_) value = static_cast<uint32_t>(regs.peek(offset));
  }

  void follow_forcewake(bool mt_enabled = true, bool gate_registers = false) {
    mt_enabled_ = mt_enabled;
    gate_ = gate_registers;
    for (const uint32_t request : {0xa188u, 0x1300b0u, 0x1300b8u}) {
      regs.define(request).on_write([this, request](uint64_t v) {
        std::lock_guard<std::mutex> g(m_);
        const uint32_t mask = static_cast<uint32_t>(v >> 16) & 0xffffu;
        requests_[request] = (requests_[request] & ~mask) | (static_cast<uint32_t>(v) & mask);
      });
    }
    regs.define(0xa18c).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      requests_[0xa18c] = static_cast<uint32_t>(v) & 1u;
    });
    const std::pair<uint32_t, uint32_t> acks[] = {{0x130040, 0xa188}, {0x130044, 0xa188}, {0x130090, 0xa18c}, {0x1300b4, 0x1300b0},
                                                  {0x1300bc, 0x1300b8}};
    for (const auto& [ack, request] : acks) {
      const uint32_t req = request;
      regs.define(ack).on_read([this, req](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> g(m_);
        return requests_[req] & 1u;
      });
    }
    regs.define(0xa180).on_read([this](uint64_t v) -> uint64_t { return mt_enabled_ ? (v | 0x20) : (v & ~uint64_t{0x20}); });
    regs.define(0x13805c).reset_value(0);
    regs.define(0x120008).reset_value(0x40);   // GTFIFOCTL: 64 free entries
    regs.poke(0x120008, 0x40);
  }
  struct PcodeCall {
    uint32_t command, data0, data1;
  };
  void pcode_model() {
    regs.define(0x138124).on_write([this](uint64_t v) {
      if ((v & 0x80000000u) == 0) return;
      const uint32_t d0 = static_cast<uint32_t>(regs.peek(0x138128)), d1 = static_cast<uint32_t>(regs.peek(0x13812c));
      std::lock_guard<std::mutex> g(m_);
      pcode_log.push_back({static_cast<uint32_t>(v) & 0x7fffffffu, d0, d1});
      pcode_left_ = pcode_busy_reads;
      pcode_pending_ = true;
    }).on_read([this](uint64_t v) -> uint64_t {
      uint32_t command = 0, d0 = 0;
      {
        std::lock_guard<std::mutex> g(m_);
        if (!pcode_pending_) return v;
        if (pcode_never_done || pcode_left_ > 0) {
          if (pcode_left_ > 0) --pcode_left_;
          return v | 0x80000000u;
        }
        pcode_pending_ = false;
        command = pcode_log.back().command & 0xffu;
        d0 = pcode_log.back().data0;
      }
      if (pcode_reply) {
        uint32_t r0 = d0, r1 = 0;
        pcode_reply(command, d0, &r0, &r1);
        regs.poke(0x138128, r0);
        regs.poke(0x13812c, r1);
      }
      return (v & 0x7fffff00u & ~0x80000000u) | (pcode_error & 0xffu);
    });
  }
  std::vector<PcodeCall> pcode_log;
  uint32_t pcode_busy_reads = 0;
  bool pcode_never_done = false;
  uint32_t pcode_error = 0;
  std::function<void(uint32_t command, uint32_t data0, uint32_t* reply0, uint32_t* reply1)> pcode_reply;

  bool awake() {
    std::lock_guard<std::mutex> g(m_);
    for (const auto& [request, value] : requests_)
      if (value & 1u) return true;
    return false;
  }
  // A render-engine register gated by the well (follow_forcewake with gate_registers): stores only while awake, reads 0 otherwise.
  void gated(uint32_t offset) {
    regs.define(offset).on_write([this, offset](uint64_t v) {
      if (gate_ && !awake()) regs.poke(offset, stored_[offset]);
      else {
        std::lock_guard<std::mutex> g(m_);
        stored_[offset] = static_cast<uint32_t>(v);
      }
    }).on_read([this, offset](uint64_t v) -> uint64_t { return (gate_ && !awake()) ? 0 : v; });
  }

  RegisterModel regs;

 private:
  bool mt_enabled_ = true, gate_ = false;
  bool pcode_pending_ = false;
  uint32_t pcode_left_ = 0;
  std::map<uint32_t, uint32_t> requests_;
  std::map<uint32_t, uint32_t> stored_;
  std::mutex m_;
  std::map<uint32_t, uint32_t> masked_;
  std::map<uint32_t, uint32_t> plain_;
};

// An IIntelGen7Mmio over a model whose accesses start failing after `budget` successful ones (a forcewake that stops answering).
class FailingGen7Mmio final : public hardware::intel_gen7::IIntelGen7Mmio {
 public:
  FailingGen7Mmio(hardware::driver::IRegisterSpace& bar0, uint32_t budget) : raw_(bar0), budget_(budget) {}
  bool read32(uint32_t offset, uint32_t* value) override {
    if (budget_ == 0) return false;
    --budget_;
    return raw_.read32(offset, value);
  }
  bool write32(uint32_t offset, uint32_t value) override {
    if (budget_ == 0) return false;
    --budget_;
    return raw_.write32(offset, value);
  }

 private:
  hardware::intel_gen7::IntelGen7RawMmio raw_;
  uint32_t budget_;
};

}  // namespace drivertest
