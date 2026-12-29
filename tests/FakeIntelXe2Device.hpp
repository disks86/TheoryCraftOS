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

// A BAR 0 model of an Xe2/Xe3 device, written from docs/Hardware/Intel/Xe2Xe3.md (not from a driver), for the IntelXe2 host tests.
//
// Assumptions of this model (each one a reading of the document, not a measurement):
//  1. A forcewake request register is masked (6.2): bits 31:16 enable bits 15:0. Its acknowledge register mirrors bit 0 of the request
//     at once (Mode::Follow), never (Mode::Never), or after `ack_delay_reads` reads of the acknowledge register (Mode::Delayed).
//  2. GMD_ID (0xD8C, media 0x380D8C) is a plain read-only value.
//  3. The pcode mailbox: a write with bit 31 set starts a command; the handler decides the reply (error code, DATA0, DATA1) and how many
//     reads of the mailbox still see bit 31 set; then bit 31 reads 0 with the error code in bits 7:0 and the data registers hold the
//     reply. `pcode_never_done` keeps bit 31 set forever.
//  4. Every other register is plain storage that reads 0 until written (or poked).
//  5. Steering (6.3, add_steering): STEER_SEMAPHORE reads 1 while free, and that read takes it; it then reads 0 until 1 is written
//     to it. `semaphore_stuck` keeps it reading 0 (held by a firmware that died). MTL_MCR_SELECTOR is plain storage that resets to
//     bit 31 set. A replicated register (add_replicated) has one value per present (group, instance): a read returns the instance
//     the selector names, 0 for one that is not present (fused off or powered down); a write with selector bit 31 set reaches
//     every present instance, with bit 31 clear only the selected one. A masked replicated register keeps only bits 15:0, and a write
//     changes only the bits its upper half enables. Every access to the selector or to a replicated register
//     while the semaphore is not held, and every release of a semaphore that is not held, counts as a protocol error.
//  6. The GGTT (9.2, add_ggtt): `entries` 64-bit entries at BAR 0 + 8 MiB, plain storage, accessed as 8 bytes.
//  7. Interrupts (14.1, 14.4, add_interrupts): GT_INTR_DW(n) holds the pending source bits of word n and is write-1-to-clear. A
//     source raised with raise_gt() keeps its identity (class, instance, the 16 interrupt bits); writing one bit to
//     IIR_REG_SELECTOR(n) selects it, and INTR_IDENTITY_REG(n) then reads 0 for `identity_delay_reads` reads and afterwards
//     bit 31 | the identity (never valid with `identity_never`); writing the value back clears it. GFX_MSTR_IRQ reads bit n set
//     while GT_INTR_DW(n) is non-zero, plus the bits latched by raise_master() (write-1-to-clear). DG1_MSTR_TILE_INTR reads
//     bit 0 while GFX_MSTR_IRQ reads non-zero, plus the stored enable bit 31 (only bit 31 of a write is kept). Every other
//     interrupt register is plain storage, except the G-unit miscellaneous identity (0x444F8), which is write-1-to-clear.
//  8. The GuC of a GT (8.3, add_guc): GUC_STATUS holds bit 0 (held in reset) and the ukernel state in bits 15:8; BOOT_HASH_CHK bit 31
//     says the image was validated. Writing bit 31 of GUC_MAX_IDLE_COUNT (idle flow disable) makes the ukernel field read 0xF0 (ready)
//     after `ready_after_reads` reads and GUC_SRAM_STATUS bits 8:7 (handling) read 0 after `sram_busy_reads` reads. Writing bit 3 of
//     GDRST puts the GuC in reset at once (GUC_STATUS = 1, SRAM idle); bit 3 then reads back set for `reset_busy_reads` reads.
//  9. The function-level reset (15.5, add_flr): GU_CNTL bit 31 written as 1 starts the reset and reads back set for `busy_reads`
//     reads, then clear; when it clears, GU_DEBUG bit 31 (write-1-to-clear) becomes set (unless `completes` is false). The other
//     GU_CNTL bits are plain storage (bit 7, local memory initialised, starts set).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelXe2Device {
 public:
  enum class Mode { Follow, Never, Delayed };

  struct PcodeAnswer {
    uint32_t error = 0;
    uint32_t data0 = 0;
    uint32_t data1 = 0;
    uint32_t busy_reads = 0;
  };
  struct PcodeRequest {
    uint32_t command, param1, param2, data0, data1;
  };

  static constexpr uint64_t kBar0Bytes = 16u << 20;
  static constexpr uint32_t kMailbox = 0x138124, kData0 = 0x138128, kData1 = 0x13812C;

  explicit FakeIntelXe2Device(EventLog* log = nullptr) : regs("bar0", kBar0Bytes, log) {
    regs.define(kMailbox).on_write([this](uint64_t value) { mailbox_written(static_cast<uint32_t>(value)); });
    regs.define(kMailbox).on_read([this](uint64_t value) { return mailbox_read(value); });
  }

  // A forcewake well: request and acknowledge registers (BAR offsets).
  void add_well(uint32_t request, uint32_t ack, Mode mode = Mode::Follow, uint32_t ack_delay_reads = 0) {
    regs.define(request).on_write([this, request, ack, mode, ack_delay_reads](uint64_t value) {
      const uint32_t enable = static_cast<uint32_t>(value >> 16), bits = static_cast<uint32_t>(value & 0xFFFF);
      uint64_t stored = regs.peek(request) & 0xFFFF;   // a masked register keeps only the value bits
      stored = (stored & ~uint64_t{enable}) | (bits & enable);
      regs.poke(request, stored);
      if (mode == Mode::Follow) regs.poke(ack, stored & 1u);
      if (mode == Mode::Delayed) {
        std::lock_guard<std::mutex> guard(mutex_);
        pending_ack_[ack] = {static_cast<uint32_t>(stored & 1u), ack_delay_reads};
      }
    });
    if (mode == Mode::Delayed) {
      regs.define(ack).on_read([this, ack](uint64_t value) {
        std::lock_guard<std::mutex> guard(mutex_);
        auto found = pending_ack_.find(ack);
        if (found == pending_ack_.end()) return value;
        if (found->second.reads_left > 0) {
          --found->second.reads_left;
          return value;
        }
        const uint64_t next = found->second.value;
        pending_ack_.erase(found);
        return next;
      });
    }
  }

  // The Xe2 wells of both GTs (6.2): primary GT and render; media GT, VDBOX 0-7, VEBOX 0-3, GSC at + 0x380000.
  void add_xe2_wells(Mode mode = Mode::Follow) {
    add_well(0xA188, 0xDFC, mode);
    add_well(0xA278, 0xD84, mode);
    add_well(0x380000 + 0xA188, 0x380000 + 0xDFC, mode);
    for (uint32_t n = 0; n < 8; ++n) add_well(0x380000 + 0xA540 + 4 * n, 0x380000 + 0xD50 + 4 * n, mode);
    for (uint32_t n = 0; n < 4; ++n) add_well(0x380000 + 0xA560 + 4 * n, 0x380000 + 0xD70 + 4 * n, mode);
    add_well(0x380000 + 0xA618, 0x380000 + 0xDF8, mode);
  }

  static uint32_t gmd(uint32_t arch, uint32_t release, uint32_t revision) { return (arch << 22) | (release << 14) | revision; }
  void set_gmd_ids(uint32_t graphics, uint32_t media) {
    regs.poke(0xD8C, graphics);
    regs.poke(0x380D8C, media);
  }

  void set_pcode_handler(std::function<PcodeAnswer(const PcodeRequest&)> handler) {
    std::lock_guard<std::mutex> guard(mutex_);
    handler_ = std::move(handler);
  }
  void set_pcode_never_done(bool never) {
    std::lock_guard<std::mutex> guard(mutex_);
    never_done_ = never;
  }
  uint32_t pcode_commands() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return commands_;
  }

  // --- 6. GGTT entries
  static constexpr uint64_t kGgttBase = 8u << 20;
  void add_ggtt(uint64_t entries) {
    for (uint64_t i = 0; i < entries; ++i) regs.define(kGgttBase + 8 * i).width(8);
  }

  // --- 5. steering of one GT (`gt_base` 0 or 0x380000)
  static constexpr uint32_t kSemaphore = 0xFD0, kSelector = 0xFD4;

  void add_steering(uint32_t gt_base) {
    regs.define(gt_base + kSelector).reset_value(0x80000000u);
    regs.define(gt_base + kSelector).on_write([this, gt_base](uint64_t) { check_held(gt_base); });
    regs.define(gt_base + kSemaphore).on_read([this, gt_base](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      Steer& st = steer_[gt_base];
      if (st.stuck || st.held) return 0;
      st.held = true;
      ++st.takes;
      return 1;
    });
    regs.define(gt_base + kSemaphore).on_write([this, gt_base](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      Steer& st = steer_[gt_base];
      if ((value & 1) == 0) return;
      if (!st.held && !st.stuck) ++protocol_errors_;
      st.held = false;
    });
  }
  void set_semaphore_stuck(uint32_t gt_base, bool stuck) {
    std::lock_guard<std::mutex> guard(mutex_);
    steer_[gt_base].stuck = stuck;
  }
  uint32_t semaphore_takes(uint32_t gt_base) {
    std::lock_guard<std::mutex> guard(mutex_);
    return steer_[gt_base].takes;
  }
  bool semaphore_held(uint32_t gt_base) {
    std::lock_guard<std::mutex> guard(mutex_);
    return steer_[gt_base].held;
  }
  uint32_t protocol_errors() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return protocol_errors_;
  }

  // A replicated register at BAR offset `offset` of the GT at `gt_base`, present in the listed (group, instance) pairs.
  // `masked`: a masked register (bits 31:16 of a write enable bits 15:0; only the value bits are kept).
  void add_replicated(uint32_t gt_base, uint32_t offset, const std::vector<std::pair<uint32_t, uint32_t>>& present, uint32_t value = 0,
                      bool masked = false) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      auto& instances = replicated_[offset];
      for (const auto& p : present) instances[p] = value;
    }
    regs.define(offset).on_read([this, gt_base, offset](uint64_t) -> uint64_t {
      check_held(gt_base);
      const uint32_t selector = static_cast<uint32_t>(regs.peek(gt_base + kSelector));
      std::lock_guard<std::mutex> guard(mutex_);
      auto& instances = replicated_[offset];
      auto found = instances.find({(selector >> 8) & 0x1F, selector & 0xF});
      return found == instances.end() ? 0 : found->second;
    });
    regs.define(offset).on_write([this, gt_base, offset, masked](uint64_t value) {
      check_held(gt_base);
      const uint32_t selector = static_cast<uint32_t>(regs.peek(gt_base + kSelector));
      std::lock_guard<std::mutex> guard(mutex_);
      auto& instances = replicated_[offset];
      const uint32_t v = static_cast<uint32_t>(value);
      auto apply = [masked, v](uint32_t old) {
        if (!masked) return v;
        const uint32_t enable = v >> 16;
        return (old & 0xFFFFu & ~enable) | (v & enable);
      };
      ++replicated_writes_[offset];
      if (selector & 0x80000000u) {
        for (auto& entry : instances) entry.second = apply(entry.second);
        return;
      }
      auto found = instances.find({(selector >> 8) & 0x1F, selector & 0xF});
      if (found != instances.end()) found->second = apply(found->second);
    });
  }
  // The value of one instance (false: not present).
  bool instance_value(uint32_t offset, uint32_t group, uint32_t instance, uint32_t* out) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto& instances = replicated_[offset];
    auto found = instances.find({group, instance});
    if (found == instances.end()) return false;
    *out = found->second;
    return true;
  }
  void set_instance_value(uint32_t offset, uint32_t group, uint32_t instance, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    replicated_[offset][{group, instance}] = value;
  }
  // How many writes reached a replicated register (multicast or single-instance).
  uint32_t replicated_writes(uint32_t offset) {
    std::lock_guard<std::mutex> guard(mutex_);
    return replicated_writes_[offset];
  }

  // --- 7. interrupts
  static constexpr uint32_t kTileIntr = 0x190008, kMasterIrq = 0x190010, kGtIntrDw = 0x190018, kIntrIdentity = 0x190060,
                            kIirSelector = 0x190070, kGuMiscIdentity = 0x444F8;
  void add_interrupts() {
    for (uint32_t n = 0; n < 2; ++n) {
      regs.define(kGtIntrDw + 4 * n).on_read([this, n](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(mutex_);
        return irq_.pending[n];
      });
      regs.define(kGtIntrDw + 4 * n).on_write([this, n](uint64_t value) {
        std::lock_guard<std::mutex> guard(mutex_);
        irq_.pending[n] &= ~static_cast<uint32_t>(value);
      });
      regs.define(kIirSelector + 4 * n).on_write([this, n](uint64_t value) {
        std::lock_guard<std::mutex> guard(mutex_);
        const uint32_t v = static_cast<uint32_t>(value);
        if (v == 0 || (v & (v - 1)) != 0) ++irq_.selector_errors;   // exactly one bit
        irq_.selected[n] = v;
        irq_.reads_left[n] = irq_.identity_delay_reads;
        irq_.latched[n] = 0;
        for (uint32_t b = 0; b < 32; ++b) {
          if ((v >> b) & 1u && (irq_.pending[n] >> b) & 1u) irq_.latched[n] = 0x80000000u | irq_.identity[n][b];
        }
      });
      regs.define(kIntrIdentity + 4 * n).on_read([this, n](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> guard(mutex_);
        if (irq_.identity_never) return 0;
        if (irq_.reads_left[n] > 0) {
          --irq_.reads_left[n];
          return 0;
        }
        return irq_.latched[n];
      });
      regs.define(kIntrIdentity + 4 * n).on_write([this, n](uint64_t value) {
        std::lock_guard<std::mutex> guard(mutex_);
        if ((value & 0x80000000u) && static_cast<uint32_t>(value) == irq_.latched[n]) {
          irq_.latched[n] = 0;
          ++irq_.acknowledged;
        } else {
          ++irq_.selector_errors;
        }
      });
    }
    regs.define(kMasterIrq).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      return master_locked();
    });
    regs.define(kMasterIrq).on_write([this](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      irq_.master_latched &= ~static_cast<uint32_t>(value);
    });
    regs.define(kTileIntr).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      return (master_locked() != 0 ? 1u : 0u) | (irq_.master_enable ? 0x80000000u : 0u);
    });
    regs.define(kTileIntr).on_write([this](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      irq_.master_enable = (value & 0x80000000u) != 0;
    });
    regs.define(kGuMiscIdentity).write_one_to_clear();
  }
  // A source of GT interrupt word `word`, bit `bit`, whose identity reports `engine_class`, `instance` and `bits`.
  void raise_gt(uint32_t word, uint32_t bit, uint32_t engine_class, uint32_t instance, uint16_t bits) {
    std::lock_guard<std::mutex> guard(mutex_);
    irq_.pending[word] |= 1u << bit;
    irq_.identity[word][bit] = ((instance & 0x3Fu) << 20) | ((engine_class & 7u) << 16) | bits;
  }
  void raise_master(uint32_t bits) {
    std::lock_guard<std::mutex> guard(mutex_);
    irq_.master_latched |= bits;
  }
  void set_identity_delay(uint32_t reads, bool never = false) {
    std::lock_guard<std::mutex> guard(mutex_);
    irq_.identity_delay_reads = reads;
    irq_.identity_never = never;
  }
  bool master_enabled() {
    std::lock_guard<std::mutex> guard(mutex_);
    return irq_.master_enable;
  }
  uint32_t gt_pending(uint32_t word) {
    std::lock_guard<std::mutex> guard(mutex_);
    return irq_.pending[word];
  }
  uint32_t irq_acknowledged() {
    std::lock_guard<std::mutex> guard(mutex_);
    return irq_.acknowledged;
  }
  uint32_t irq_selector_errors() {
    std::lock_guard<std::mutex> guard(mutex_);
    return irq_.selector_errors;
  }

  // --- 8. the GuC of one GT (`gt_base` 0 or 0x380000)
  static constexpr uint32_t kGucStatus = 0xC000, kBootHashChk = 0xC010, kGucSramStatus = 0xC398, kGucMaxIdleCount = 0xC3E4;
  static constexpr uint32_t kGdrst = 0x941C, kGdrstGuc = 1u << 3;
  static constexpr uint32_t kNever = 0xFFFFFFFFu;
  struct GucBehaviour {
    bool in_reset = false;            // GUC_STATUS bit 0 at the start
    bool image_valid = true;          // BOOT_HASH_CHK bit 31
    uint8_t ukernel = 0x50;           // GUC_STATUS 15:8 while running (not ready)
    uint32_t ready_after_reads = 2;   // reads of GUC_STATUS after the idle-flow bit before the field reads 0xF0 (kNever: never)
    uint32_t sram_busy_reads = 1;     // reads of GUC_SRAM_STATUS after the idle-flow bit that still see the handling field (kNever)
    uint32_t reset_busy_reads = 1;    // reads of GDRST that still see bit 3 after it was written (kNever: never clears)
  };
  void add_guc(uint32_t gt_base, const GucBehaviour& behaviour) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      Guc& g = guc_[gt_base];
      g = Guc{};
      g.b = behaviour;
    }
    regs.poke(gt_base + kGucStatus, behaviour.in_reset ? 1u : (uint32_t{behaviour.ukernel} << 8));
    regs.poke(gt_base + kBootHashChk, behaviour.image_valid ? 0x80000000u : 0u);
    regs.poke(gt_base + kGucSramStatus, behaviour.in_reset ? 0u : (1u << 7));
    regs.define(gt_base + kGucMaxIdleCount).on_write([this, gt_base](uint64_t value) {
      if ((value & 0x80000000u) == 0) return;
      std::lock_guard<std::mutex> guard(mutex_);
      Guc& g = guc_[gt_base];
      if (!g.idle_disabled) g.idle_disabled = true, g.ready_left = g.b.ready_after_reads, g.sram_left = g.b.sram_busy_reads;
    });
    regs.define(gt_base + kGucStatus).on_read([this, gt_base](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      Guc& g = guc_[gt_base];
      if (g.reset || !g.idle_disabled || g.b.ready_after_reads == kNever) return value;
      if (g.ready_left > 0) {
        --g.ready_left;
        return value;
      }
      return (value & ~uint64_t{0xFF00}) | (uint64_t{0xF0} << 8);
    });
    regs.define(gt_base + kGucSramStatus).on_read([this, gt_base](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      Guc& g = guc_[gt_base];
      if (!g.idle_disabled || g.b.sram_busy_reads == kNever) return value;
      if (g.sram_left > 0) {
        --g.sram_left;
        return value;
      }
      return value & ~uint64_t{3u << 7};
    });
    regs.define(gt_base + kGdrst).on_write([this, gt_base](uint64_t value) {
      if ((value & kGdrstGuc) == 0) return;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        Guc& g = guc_[gt_base];
        g.reset = true;
        g.idle_disabled = false;
        g.resets += 1;
        g.reset_left = g.b.reset_busy_reads;
      }
      regs.poke(gt_base + kGucStatus, 1);   // held in reset (MIA_IN_RESET), no ukernel state
      regs.poke(gt_base + kGucSramStatus, 0);
    });
    regs.define(gt_base + kGdrst).on_read([this, gt_base](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      Guc& g = guc_[gt_base];
      if (g.b.reset_busy_reads == kNever) return value;
      if (g.reset_left > 0) {
        --g.reset_left;
        return value;
      }
      return value & ~uint64_t{kGdrstGuc};
    });
  }
  uint32_t guc_resets(uint32_t gt_base) {
    std::lock_guard<std::mutex> guard(mutex_);
    return guc_[gt_base].resets;
  }
  bool guc_idle_flow_disabled(uint32_t gt_base) {
    return (regs.peek(gt_base + kGucMaxIdleCount) & 0x80000000u) != 0;
  }

  // --- 9. the function-level reset of 15.5 (GU_CNTL_PROTECTED 0x10100C, GU_CNTL 0x101010, GU_DEBUG 0x101018)
  static constexpr uint32_t kGuCntlProtected = 0x10100C, kGuCntl = 0x101010, kGuDebug = 0x101018;
  struct FlrBehaviour {
    bool forbidden = false;           // GU_CNTL_PROTECTED bit 31
    uint32_t running_reads = 0;       // a reset already running at the start: reads of GU_CNTL that still see bit 31 (kNever)
    uint32_t busy_reads = 1;          // after the trigger, reads of GU_CNTL that still see bit 31 (kNever: never clears)
    bool completes = true;            // GU_DEBUG bit 31 is set when bit 31 of GU_CNTL clears
  };
  void add_flr(const FlrBehaviour& b) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      flr_ = Flr{};
      flr_.b = b;
      flr_.left = b.running_reads;
    }
    regs.poke(kGuCntlProtected, b.forbidden ? 0x80000000u : 0u);
    regs.poke(kGuCntl, (1u << 7) | (b.running_reads ? 0x80000000u : 0u));
    regs.define(kGuDebug).write_one_to_clear(0x80000000u);
    regs.define(kGuCntl).on_write([this](uint64_t value) {
      if ((value & 0x80000000u) == 0) return;
      std::lock_guard<std::mutex> guard(mutex_);
      ++flr_.count;
      flr_.left = flr_.b.busy_reads;
    });
    regs.define(kGuCntl).on_read([this](uint64_t value) {
      bool complete = false;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        if ((value & 0x80000000u) == 0) return value;
        const uint32_t never = flr_.count ? flr_.b.busy_reads : flr_.b.running_reads;
        if (never == kNever) return value;
        if (flr_.left > 0) {
          --flr_.left;
          return value;
        }
        complete = flr_.count != 0 && flr_.b.completes;
      }
      if (complete) regs.poke_bits(kGuDebug, 0x80000000u);   // (the model is unlocked inside a hook)
      return value & ~uint64_t{0x80000000u};
    });
  }
  uint32_t flr_count() {
    std::lock_guard<std::mutex> guard(mutex_);
    return flr_.count;
  }

  RegisterModel regs;

 private:
  struct Guc {
    GucBehaviour b;
    bool idle_disabled = false;
    bool reset = false;
    uint32_t ready_left = 0, sram_left = 0, reset_left = 0;
    uint32_t resets = 0;
  };
  std::map<uint32_t, Guc> guc_;
  struct Flr {
    FlrBehaviour b;
    uint32_t count = 0;
    uint32_t left = 0;
  };
  Flr flr_;

  struct Irq {
    uint32_t pending[2] = {};
    uint32_t identity[2][32] = {};
    uint32_t selected[2] = {};
    uint32_t latched[2] = {};
    uint32_t reads_left[2] = {};
    uint32_t identity_delay_reads = 0;
    bool identity_never = false;
    uint32_t master_latched = 0;
    bool master_enable = false;
    uint32_t acknowledged = 0;
    uint32_t selector_errors = 0;
  };
  uint32_t master_locked() const {
    return (irq_.pending[0] != 0 ? 1u : 0u) | (irq_.pending[1] != 0 ? 2u : 0u) | irq_.master_latched;
  }
  Irq irq_;

  struct Steer {
    bool held = false;
    bool stuck = false;
    uint32_t takes = 0;
  };
  void check_held(uint32_t gt_base) {
    std::lock_guard<std::mutex> guard(mutex_);
    Steer& st = steer_[gt_base];
    if (!st.held && !st.stuck) ++protocol_errors_;
  }

  struct PendingAck {
    uint32_t value;
    uint32_t reads_left;
  };

  void mailbox_written(uint32_t value) {
    if ((value & 0x80000000u) == 0) return;
    PcodeRequest request{value & 0xFF, (value >> 8) & 0xFF, (value >> 16) & 0xFF, static_cast<uint32_t>(regs.peek(kData0)),
                         static_cast<uint32_t>(regs.peek(kData1))};
    std::function<PcodeAnswer(const PcodeRequest&)> handler;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      handler = handler_;
      ++commands_;
    }
    PcodeAnswer answer = handler ? handler(request) : PcodeAnswer{};
    std::lock_guard<std::mutex> guard(mutex_);
    pending_ = answer;
    busy_ = true;
  }

  uint64_t mailbox_read(uint64_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!busy_) return value;
    if (never_done_) return value | 0x80000000u;
    if (pending_.busy_reads > 0) {
      --pending_.busy_reads;
      return value | 0x80000000u;
    }
    busy_ = false;
    regs.poke(kData0, pending_.data0);
    regs.poke(kData1, pending_.data1);
    return (value & 0x7FFFFF00u) | (pending_.error & 0xFF);
  }

  mutable std::mutex mutex_;
  std::map<uint32_t, PendingAck> pending_ack_;
  std::function<PcodeAnswer(const PcodeRequest&)> handler_;
  PcodeAnswer pending_;
  bool busy_ = false;
  bool never_done_ = false;
  uint32_t commands_ = 0;
  std::map<uint32_t, Steer> steer_;
  std::map<uint32_t, std::map<std::pair<uint32_t, uint32_t>, uint32_t>> replicated_;
  std::map<uint32_t, uint32_t> replicated_writes_;
  uint32_t protocol_errors_ = 0;
};

}  // namespace drivertest
