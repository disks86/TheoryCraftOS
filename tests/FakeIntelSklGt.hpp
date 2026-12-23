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

// Host tests only: a model of a Gen9 GT's register BAR (BAR 0, 16 MiB) as docs/Hardware/Intel/Gen9Skylake.md describes it, written from
// the document and not from the driver, with the memory-and-submission unit's forcewake and uncore objects over it, so a test drives the
// unit exactly as the device instance does.
//
// Assumptions of this model (each one a reading of the document, not a measurement):
//  1. The three forcewake request registers (0xA278 render, 0xA188 GT, 0xA270 media) are masked registers (6.1); their acknowledge
//     registers (0x0D84, 0x130044, 0x0D88) mirror bits 0 and 15 of the request at once. `refuse_wake` keeps the acknowledge clear (a well
//     that never wakes).
//  2. A register the test declares masked (`masked(offset)`) behaves as section 5 says: bits 31:16 enable bits 15:0; a read returns the
//     value in bits 15:0 and zero in the mask half. The model declares every masked register the unit's lists name.
//  3. FUSE2 (0x9120) and EU_DISABLE (0x9134 + 4s) read what the test sets (`set_fuses`); writes to them are ignored (read only).
//  4. Every other register is plain storage that reads 0 until written (the RegisterModel default). `stuck(offset, mask)` makes the
//     bits of `mask` read 0 whatever is written (a bit that does not stick, 6.2).
//  5. Steered registers (6.3) are modelled as one copy (the selector does not change what a read returns) unless the test declares
//     them with `steered(offset, value_of)`: then a read returns value_of(slice, subslice) for the instance MCR_SELECTOR (0xFDC) names in
//     bits 27:26 and 25:24 at the moment of the read, and 0 for an instance `absent(slice, subslice)` says is fused off (6.3: "If the
//     selected instance is powered down or fused off the read returns zero").
//  6. The pcode mailbox (6.4: 0x138124, DATA0 0x138128, DATA1 0x13812C) runs a command when the mailbox is written with bit 31 set:
//     `pcode(handler)` gets (mailbox word, DATA0, DATA1) and returns {status code, reply DATA0}; the model then stores the reply in DATA0
//     and the status in bits 7:0 of the mailbox with bit 31 clear. `pcode_hang(true)` leaves bit 31 set (a firmware that never answers).
//  7. The GGTT entries (BAR 0 from 0x800000) are 64-bit registers once `gtt_entries(count)` declared them; they read 0 until
//     written (or poked: the firmware's entries).
//  8. The GT interrupt tree of section 14, once `interrupt_tree()` declared it: an event (`raise_gt(bank, bits)`) sets the bits of the
//     bank's IIR that its IMR leaves unmasked; IIR is write-one-to-clear and one event deep (the document's "two events deep" is not
//     modelled: the unit clears twice anyway); a master group bit (bits 6:0 of 0x44200) reads 1 while its half of a bank has a bit set
//     in both IIR and IER, whatever the master enable; the master stores only what is written (bit 31). Each engine's EIR (base + 0xB0)
//     is write-one-to-clear. Per-engine RING_IMR is plain storage: the tests check its value, the model does not gate on it.
//  9. Reset (15.6), once `reset_model()` declared it: MI_MODE (base + 0x9C) and RESET_CTL (base + 0xD0) are masked registers. Setting
//     STOP_RING (bit 8) sets MODE_IDLE (bit 9) at once unless `never_idle(base)`; clearing it clears MODE_IDLE. Setting the request bit
//     (bit 0) sets ready (bit 1) at once unless `never_ready(base)`; clearing it clears ready. Writing the catastrophic-error bit (bit 2)
//     as 1 clears it (`catastrophic(base)` sets it). GDRST (0x941C) reads 0 again on the read after a write unless `gdrst_stuck(true)`.
#pragma once
#include <stdint.h>
#include <map>
#include <set>
#include <functional>
#include <memory>
#include <mutex>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace drivertest {

class FakeIntelSklGt {
 public:
  static constexpr uint32_t kRenderRequest = 0xA278, kGtRequest = 0xA188, kMediaRequest = 0xA270;
  static constexpr uint32_t kRenderAck = 0x0D84, kGtAck = 0x130044, kMediaAck = 0x0D88;

  explicit FakeIntelSklGt(const hardware::intel_skl::IntelSklIdentity& identity)
      : identity_(identity), bar0_("bar0", 0x1000000, nullptr), device_(identity.mem_device()) {
    wire_well(kRenderRequest, kRenderAck);
    wire_well(kGtRequest, kGtAck);
    wire_well(kMediaRequest, kMediaAck);
    hardware::intel_mem::IntelMemForcewake::Config config;
    config.device = device_;
    forcewake_ = std::make_unique<hardware::intel_mem::IntelMemForcewake>(bar0_, time_, config);
    uncore_ = std::make_unique<hardware::intel_mem::IntelMemUncore>(bar0_, time_, *forcewake_, device_);
    set_fuses(0x02000000u, {0, 0, 0});   // one slice, every subslice and EU on
  }

  // FUSE2 and the EU_DISABLE registers of the three slices.
  void set_fuses(uint32_t fuse2, std::initializer_list<uint32_t> eu_disable) {
    bar0_.define(0x9120).reset_value(fuse2).read_only();
    uint32_t s = 0;
    for (uint32_t value : eu_disable) bar0_.define(0x9134 + 4 * s++).reset_value(value).read_only();
  }

  // A masked register (assumption 2).
  void masked(uint32_t offset) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      masked_regs_.insert(offset);
    }
    bar0_.define(offset).on_write([this, offset](uint64_t v) {
      uint32_t value;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        uint32_t& current = masked_[offset];
        const uint32_t enable = static_cast<uint32_t>(v >> 16) & 0xFFFFu;
        current = (current & ~enable) | (static_cast<uint32_t>(v) & enable);
        value = current & ~stuck_bits(offset);
      }
      bar0_.poke(offset, value);
    });
  }
  // Bits that read 0 whatever is written (assumption 4).
  void stuck(uint32_t offset, uint32_t mask) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      stuck_[offset] = mask;
    }
    bool is_masked;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      is_masked = masked_regs_.count(offset) != 0;
    }
    if (!is_masked) {
      bar0_.define(offset).on_write([this, offset](uint64_t v) {
        bar0_.poke(offset, static_cast<uint32_t>(v) & ~stuck_bits(offset));
      });
    }
  }
  // The first `count` GGTT entries as 64-bit registers (assumption 7).
  void gtt_entries(uint64_t count) {
    for (uint64_t i = 0; i < count; ++i) bar0_.define(0x800000 + i * 8).width(8);
  }

  // The interrupt tree (assumption 8).
  void interrupt_tree() {
    for (uint32_t n = 0; n < 4; ++n) bar0_.define(0x44308 + 0x10 * n).write_one_to_clear();
    for (uint32_t base : {0x2000u, 0x22000u, 0x12000u, 0x1C000u, 0x1A000u}) bar0_.define(base + 0xB0).write_one_to_clear();
    bar0_.define(0x44200).on_read([this](uint64_t value) -> uint64_t { return (value & 0x80000000u) | master_groups(); });
  }
  uint32_t master_groups() const {
    // Bank n's halves to master bits: 0 low render (0), 0 high blitter (1), 1 low VCS0 (2), 1 high VCS1 (3), 2 low PM (4),
    // 2 high GuC (5), 3 low VECS (6).
    static constexpr uint32_t kBits[4][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 32}};
    uint32_t groups = 0;
    for (uint32_t n = 0; n < 4; ++n) {
      const uint32_t live = static_cast<uint32_t>(bar0_.peek(0x44308 + 0x10 * n) & bar0_.peek(0x4430C + 0x10 * n));
      if ((live & 0xFFFFu) && kBits[n][0] < 32) groups |= 1u << kBits[n][0];
      if ((live >> 16) && kBits[n][1] < 32) groups |= 1u << kBits[n][1];
    }
    return groups;
  }
  // An event of a bank (assumption 8).
  void raise_gt(uint32_t bank, uint32_t bits) {
    const uint32_t unmasked = bits & ~static_cast<uint32_t>(bar0_.peek(0x44304 + 0x10 * bank));
    bar0_.poke_bits(0x44308 + 0x10 * bank, unmasked);
  }

  // Reset (assumption 9).
  void reset_model() {
    for (uint32_t base : {0x2000u, 0x22000u, 0x12000u, 0x1C000u, 0x1A000u}) {
      bar0_.define(base + 0x9C).on_write([this, base](uint64_t v) { masked_write(base + 0x9C, v, [this, base](uint32_t value) {
        const bool stop = (value & (1u << 8)) != 0;
        return stop && !in_set(never_idle_, base) ? (value | (1u << 9)) : (value & ~(1u << 9));
      }); });
      bar0_.define(base + 0xD0).on_write([this, base](uint64_t v) {
        const uint32_t word = static_cast<uint32_t>(v);
        if ((word & (1u << 18)) && (word & (1u << 2))) {   // catastrophic error written as 1: cleared
          std::lock_guard<std::mutex> guard(mutex_);
          masked_[base + 0xD0] &= ~(1u << 2);
        }
        masked_write(base + 0xD0, v & ~uint64_t{(1u << 18) | (1u << 2)}, [this, base](uint32_t value) {
          const bool request = (value & 1u) != 0;
          return request && !in_set(never_ready_, base) ? (value | 2u) : (value & ~2u);
        });
      });
    }
    bar0_.define(0x941C).on_read([this](uint64_t value) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      return gdrst_stuck_ ? value : 0;
    });
  }
  void never_idle(uint32_t base) {
    std::lock_guard<std::mutex> guard(mutex_);
    never_idle_.insert(base);
  }
  void never_ready(uint32_t base) {
    std::lock_guard<std::mutex> guard(mutex_);
    never_ready_.insert(base);
  }
  void catastrophic(uint32_t base) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      masked_[base + 0xD0] |= 1u << 2;
    }
    bar0_.poke(base + 0xD0, bar0_.peek(base + 0xD0) | (1u << 2));
  }
  void gdrst_stuck(bool stuck) {
    std::lock_guard<std::mutex> guard(mutex_);
    gdrst_stuck_ = stuck;
  }

  // A steered register with one value per instance (assumption 5).
  void steered(uint32_t offset, std::function<uint32_t(uint32_t slice, uint32_t subslice)> value_of) {
    bar0_.define(offset).on_read([this, value_of](uint64_t) -> uint64_t {
      const uint32_t selector = static_cast<uint32_t>(bar0_.peek(0xFDC));
      const uint32_t slice = (selector >> 26) & 3u, subslice = (selector >> 24) & 3u;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        if (absent_.count(slice * 4 + subslice)) return 0;
      }
      return value_of(slice, subslice);
    });
  }
  void absent(uint32_t slice, uint32_t subslice) {
    std::lock_guard<std::mutex> guard(mutex_);
    absent_.insert(slice * 4 + subslice);
  }

  // The pcode firmware (assumption 6).
  struct PcodeReply {
    uint32_t status;
    uint32_t data0;
  };
  void pcode(std::function<PcodeReply(uint32_t mailbox, uint32_t data0, uint32_t data1)> handler) {
    bar0_.define(0x138124).on_write([this, handler](uint64_t v) {
      const uint32_t word = static_cast<uint32_t>(v);
      if ((word & 0x80000000u) == 0) return;
      bool hang;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        hang = pcode_hang_;
      }
      if (hang) return;
      const PcodeReply reply = handler(word, static_cast<uint32_t>(bar0_.peek(0x138128)), static_cast<uint32_t>(bar0_.peek(0x13812C)));
      bar0_.poke(0x138128, reply.data0);
      bar0_.poke(0x138124, reply.status & 0xFFu);
    });
  }
  void pcode_hang(bool hang) {
    std::lock_guard<std::mutex> guard(mutex_);
    pcode_hang_ = hang;
  }

  // The well's acknowledge never comes (assumption 1).
  void refuse_wake(bool refuse) {
    std::lock_guard<std::mutex> guard(mutex_);
    refuse_wake_ = refuse;
  }

  RegisterModel& bar0() { return bar0_; }
  FakeDriverTime& time() { return time_; }
  hardware::intel_mem::IntelMemUncore& uncore() { return *uncore_; }
  hardware::intel_mem::IntelMemForcewake& forcewake() { return *forcewake_; }
  const hardware::intel_skl::IntelSklIdentity& identity() const { return identity_; }

 private:
  bool in_set(const std::set<uint32_t>& set, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    return set.count(value) != 0;
  }
  // A masked write (bits 31:16 enable 15:0) followed by the model's own rule for the result.
  void masked_write(uint32_t offset, uint64_t v, const std::function<uint32_t(uint32_t)>& rule) {
    uint32_t value;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      uint32_t& current = masked_[offset];
      const uint32_t enable = static_cast<uint32_t>(v >> 16) & 0xFFFFu;
      current = (current & ~enable) | (static_cast<uint32_t>(v) & enable);
      value = current;
    }
    value = rule(value);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      masked_[offset] = value;
    }
    bar0_.poke(offset, value);
  }
  uint32_t stuck_bits(uint32_t offset) const {
    const auto found = stuck_.find(offset);
    return found == stuck_.end() ? 0 : found->second;
  }
  void wire_well(uint32_t request, uint32_t ack) {
    bar0_.define(request).on_write([this, request, ack](uint64_t v) {
      uint32_t value;
      bool refuse;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        uint32_t& current = masked_[request];
        const uint32_t enable = static_cast<uint32_t>(v >> 16) & 0xFFFFu;
        current = (current & ~enable) | (static_cast<uint32_t>(v) & enable);
        value = current;
        refuse = refuse_wake_;
      }
      bar0_.poke(request, value);
      bar0_.poke(ack, refuse ? 0 : (value & 0x8001u));
    });
  }

  hardware::intel_skl::IntelSklIdentity identity_;
  FakeDriverTime time_;
  RegisterModel bar0_;
  hardware::intel_mem::IntelMemDevice device_;
  std::unique_ptr<hardware::intel_mem::IntelMemForcewake> forcewake_;
  std::unique_ptr<hardware::intel_mem::IntelMemUncore> uncore_;
  mutable std::mutex mutex_;
  std::map<uint32_t, uint32_t> masked_;
  std::map<uint32_t, uint32_t> stuck_;
  std::set<uint32_t> masked_regs_;
  std::set<uint32_t> absent_;
  bool refuse_wake_ = false;
  bool pcode_hang_ = false;
  std::set<uint32_t> never_idle_, never_ready_;
  bool gdrst_stuck_ = false;
};

// An identity for a device ID (CHECKed by the caller through valid platform).
inline hardware::intel_skl::IntelSklIdentity skl_identity(uint16_t device, uint8_t revision) {
  hardware::intel_skl::IntelSklIdentity id;
  (void)hardware::intel_skl::identify(device, revision, &id);
  return id;
}

}  // namespace drivertest
