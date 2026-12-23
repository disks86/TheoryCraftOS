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

// Host tests only: a model of BAR 0 of an Xe-HPG / Xe-LPG device, written from docs/Hardware/Intel/XeHPG.md (not from the driver).
//
// What it models:
//  - forcewake (6.2): every request register of both GTs is a masked register; its acknowledge register follows the stored request bits
//    0 and 15 at once (or never, for a domain made deaf with `deaf_domain`);
//  - the pcode mailbox (15.5): a write with bit 31 runs the command; DGFX_PCODE_STATUS (0x7e) answers "init complete" (data bit 0) from the
//    `pcode_ready_after`-th command on, with bit 31 when `link_downgraded`; power setup 0x7c subcommands 4/5 read and write a stored limit;
//    any other command answers status 1 (illegal command); `pcode_busy_reads` reads of bit 31 stay set before it clears;
//  - the driver FLR (15.4): a write setting GU_CNTL bit 31 keeps it set for `flr_busy_us` of model time, then clears it and sets GU_DEBUG
//    bit 31 after another `flr_done_us`; `flr_hangs` keeps bit 31 set for ever, `flr_never_reports` never sets GU_DEBUG; GU_DEBUG bit 31 is
//    write-one-to-clear; GU_CNTL bit 7 (LMEM_INIT) is a read-only bit of the reset value;
//  - the fuse, memory-layout and GMD_ID registers as plain values set by the configure_* helpers;
//  - the MCR selectors and the Meteor Lake steering semaphore (a read of 0xfd0 returns 1 when the lock was free and takes it; a write of 1
//    frees it); MCR registers are plain storage (every instance holds the same value: a multicast write and a steered read agree).
//
// Assumptions of this model (switches where a point is unverified):
//  - forcewake acknowledges at once: the tests of timeouts make a domain deaf instead of slow;
//  - the pcode mailbox finishes a command within `pcode_busy_reads` reads, independent of time;
//  - FLR timings are in model time (FakeDriverTime), so a 3 s wait costs nothing.
#pragma once
#include <stdint.h>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace xehpgtest {

constexpr uint32_t kMedia = 0x380000;

class FakeXeHpgBar0 {
 public:
  explicit FakeXeHpgBar0(drivertest::FakeDriverTime& time, drivertest::EventLog* log = nullptr) : regs("bar0", 16u << 20, log), time_(time) {
    for (uint32_t base : {0u, kMedia}) {
      wire_forcewake(base + 0xa188, base + 0x130044, base + 0xdfc);   // GT: the DG2 and the Meteor Lake acknowledge
      wire_forcewake(base + 0xa278, base + 0xd84);      // RENDER
      for (uint32_t n = 0; n < 8; ++n) wire_forcewake(base + 0xa540 + 4 * n, base + 0xd50 + 4 * n);
      for (uint32_t n = 0; n < 4; ++n) wire_forcewake(base + 0xa560 + 4 * n, base + 0xd70 + 4 * n);
      wire_forcewake(base + 0xa618, base + 0xdf8);      // GSC
    }
    wire_pcode();
    wire_flr();
  }

  // --- configuration
  void configure_dg2_g10() {
    regs.poke(0x101010, 1u << 7);                      // GU_CNTL: LMEM_INIT
    regs.poke(0x9140, 0x00030005);                     // VCS0, VCS2, VECS0, VECS1
    regs.poke(0x913c, 0xFFFFFFFF);                     // 32 geometry DSS
    regs.poke(0x9144, 0xFFFFFFFF);                     // 32 compute DSS
    regs.poke(0x9134, 0xFF);                           // 16 EUs per DSS
    regs.poke(0x9118, 0xF);                            // four memory slices
    regs.poke(0x101800, 0);                            // one tile
    regs.poke(0xd00, (0u << 3) | (3u << 1));           // 24 MHz crystal, shift 3
    // 16 GiB of local memory: CCS store from 15.5 GiB, GSM at 15.9 GiB, DSM at 15.95 GiB, 4 MiB WOPCM (code 2).
    set_local_memory(16, 0, 15 * 1024 + 512, uint64_t{16} * 1024 - 100, uint64_t{16} * 1024 - 60, 2);
  }
  // The Meteor Lake steering semaphore at 0xfd0 of both GTs (on DG2 the same offset is a plain steering selector).
  void wire_semaphores() {
    for (uint32_t base : {0u, kMedia}) {
      regs.define(base + 0xfd0).on_read([this, base](uint64_t) -> uint64_t {
        bool& held = base ? media_semaphore_held_ : semaphore_held_;
        if (semaphore_stuck || held) return 0;
        held = true;
        return 1;
      }).on_write([this, base](uint64_t v) {
        if (v & 1) (base ? media_semaphore_held_ : semaphore_held_) = false;
      });
    }
  }
  void configure_mtl(uint32_t graphics_release = 70, uint32_t revision = 0) {
    wire_semaphores();
    regs.poke(0xd8c, (12u << 22) | (graphics_release << 14) | revision);
    regs.poke(kMedia + 0xd8c, (13u << 22) | (0u << 14) | revision);
    regs.poke(0x510a0, (14u << 22) | (0u << 14) | 0);
    regs.poke(kMedia + 0x9140, 0x00010005);            // media GT: VCS0, VCS2, VECS0
    regs.poke(0x913c, 0xFF);                           // 8 DSS
    regs.poke(0x9144, 0xFF);
    regs.poke(0x9134, 0xFF);
    regs.poke(0x9118, 0x1);
    regs.poke(0x9114, 0x1u << 4);
    regs.poke(0xd00, (1u << 3) | (1u << 1));           // 19.2 MHz, shift 1
    regs.poke(0x108040, (0xf3u << 8) | (3u << 6));     // GMS 0xf3 = 16 MiB, GGMS 3
    regs.poke(0x1082c0, 0u << 7);                      // WOPCM 1 MiB
  }
  // Local memory: sizes in GiB for the tile, addresses in MiB for the rest (as offsets into local memory, before the tile offset).
  void set_local_memory(uint32_t tile_gib, uint32_t offset_gib, uint64_t ccs_mib, uint64_t gsm_mib, uint64_t dsm_mib, uint32_t wopcm_code) {
    regs.poke(0x1083a0, (uint64_t{tile_gib} << 8) | (uint64_t{offset_gib} << 1));
    const uint64_t ccs = ccs_mib * (1u << 20) / (64 * 1024);
    regs.poke(0x4910, ccs << 8);
    const uint64_t base = uint64_t{offset_gib} << 30;
    const uint64_t gsm = base + (gsm_mib << 20), dsm = base + (dsm_mib << 20);
    regs.poke(0x108100, gsm & 0xFFFFFFFF);
    regs.poke(0x108104, gsm >> 32);
    regs.poke(0x1080c0, dsm & 0xFFFFFFFF);
    regs.poke(0x1080c4, dsm >> 32);
    regs.poke(0x1082c0, uint64_t{wopcm_code} << 7);
    regs.poke(0x1082c4, 0);
  }

  // --- failure switches
  std::set<uint32_t> deaf;              // acknowledge registers that never follow their request
  bool semaphore_stuck = false;
  uint32_t pcode_ready_after = 1;       // DGFX status reports complete from this command on (1 = the first)
  bool link_downgraded = false;
  uint32_t pcode_busy_reads = 0;        // reads of the mailbox that still see bit 31 after a command
  uint32_t pcode_error = 0;             // status code for every command (0: none)
  bool pcode_never_finishes = false;
  uint64_t flr_busy_us = 1'000, flr_done_us = 1'000;
  bool flr_hangs = false, flr_never_reports = false;

  // --- observations
  uint32_t pcode_commands() const { return pcode_commands_.load(); }
  uint32_t i1_limit = 0x1234;
  uint32_t flr_count() const { return flr_count_.load(); }

  drivertest::RegisterModel regs;

 private:
  void wire_forcewake(uint32_t request, uint32_t ack, uint32_t second_ack = 0) {
    regs.define(request).on_write([this, request, ack, second_ack](uint64_t v) {
      const uint32_t mask = static_cast<uint32_t>(v >> 16), value = static_cast<uint32_t>(v & 0xFFFF);
      const uint32_t old = static_cast<uint32_t>(stored_request(request));
      const uint32_t now = (old & ~mask) | (value & mask);
      set_request(request, now);
      if (!deaf.count(ack)) regs.poke(ack, now & 0x8001);
      if (second_ack && !deaf.count(second_ack)) regs.poke(second_ack, now & 0x8001);
    }).on_read([this, request](uint64_t) -> uint64_t { return stored_request(request); });
  }
  uint64_t stored_request(uint32_t request) {
    std::lock_guard<std::mutex> guard(mutex_);
    return requests_[request];
  }
  void set_request(uint32_t request, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    requests_[request] = value;
  }

  void wire_pcode() {
    regs.define(0x138124).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0) return;
      ++pcode_commands_;
      const uint32_t command = static_cast<uint32_t>(v & 0xFF), param1 = static_cast<uint32_t>((v >> 8) & 0xFF);
      uint32_t status = pcode_error;
      if (status == 0) {
        if (command == 0x7e && param1 == 0) {
          uint32_t data = pcode_commands_.load() >= pcode_ready_after ? 1u : 0u;
          if (link_downgraded) data |= 1u << 31;
          regs.poke(0x138128, data);
        } else if (command == 0x7c && param1 == 4) {
          regs.poke(0x138128, i1_limit);
        } else if (command == 0x7c && param1 == 5) {
          i1_limit = static_cast<uint32_t>(regs.peek(0x138128));
        } else {
          status = 1;
        }
      }
      busy_left_ = pcode_never_finishes ? ~0u : pcode_busy_reads;
      regs.poke(0x138124, (busy_left_ ? (1u << 31) : 0u) | (v & 0x00FFFF00u) | status);
    }).on_read([this](uint64_t value) -> uint64_t {
      if ((value & (1u << 31)) && busy_left_ != ~0u) {
        if (busy_left_ == 0) return value & ~uint64_t{1u << 31};
        --busy_left_;
      }
      return value;
    });
  }

  void wire_flr() {
    regs.define(0x101018).write_one_to_clear(1u << 31);
    regs.define(0x101010).read_only(1u << 7).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0) return;
      ++flr_count_;
      if (flr_hangs) return;
      time_.at(flr_busy_us, [this] {
        regs.poke_bits(0x101010, 0, 1u << 31);
        if (!flr_never_reports) time_.at(flr_done_us, [this] { regs.poke_bits(0x101018, 1u << 31); });
      });
    });
  }

  drivertest::FakeDriverTime& time_;
  std::mutex mutex_;
  std::map<uint32_t, uint64_t> requests_;
  bool semaphore_held_ = false, media_semaphore_held_ = false;
  std::atomic<uint32_t> pcode_commands_{0};
  uint32_t busy_left_ = 0;
  std::atomic<uint32_t> flr_count_{0};
};

}  // namespace xehpgtest

// A GT of the device as the driver builds it from the memory-and-submission unit: forcewake wells, register access and steering, over the
// model above. Include the unit headers before this part is used.
#ifdef XEHPG_TEST_RIG
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"

namespace xehpgtest {

struct GtRig {
  GtRig(FakeXeHpgBar0& bar0, drivertest::FakeDriverTime& time, const hardware::intel_xehpg::XeHpgIdentity& identity, bool media,
        hardware::intel_mem::SteerTopology topology, hardware::intel_mem::MediaEngineMask engines = {0xFF, 0x0F})
      : forcewake(bar0.regs, time, config(identity, media, engines)),
        uncore(bar0.regs, time, forcewake, identity.mem(), media),
        mcr(uncore, topology) {}
  static hardware::intel_mem::IntelMemForcewake::Config config(const hardware::intel_xehpg::XeHpgIdentity& identity, bool media,
                                                               hardware::intel_mem::MediaEngineMask engines) {
    hardware::intel_mem::IntelMemForcewake::Config c;
    c.device = identity.mem();
    c.media_gt = media;
    c.engines = engines;
    return c;
  }
  hardware::intel_mem::IntelMemForcewake forcewake;
  hardware::intel_mem::IntelMemUncore uncore;
  hardware::intel_mem::IntelMemMcr mcr;
};

}  // namespace xehpgtest
#endif
