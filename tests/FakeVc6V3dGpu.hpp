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

// Host tests only: a model of a V3D that takes jobs, written from docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 5, 9, 10 and 14, on top of
// the register model of FakeVc6V3dHardware.hpp, and a board harness around it (DMA memory, time, interrupt lines, the power domain, clock and reset
// of section 4, a platform device). Offsets are typed from the document's tables, not taken from the unit's generated header.
//
// What the model does:
//   - A bin job starts at the write of CT0QEA (0x168), a render job at CT1QEA (0x16c), a CSD job at QUEUED_CFG0, a TFU job at ICFG. At the start it
//     checks what the document requires before that write: the MMU programmed since the last power-on or reset, the caches invalidated since the last
//     job (L2TCACTL flush, then SLCACTL = 0x0f0f0f0f), BPOS written 0 (bin), every other job register written since the last start (CSD CFG1-6, and
//     CFG7 = 0 on 7.1; TFU IIA..COEF0), ICFG's IOC bit. It walks the page table in memory (MMU_PT_PA_BASE << 12, one 32-bit entry per 4 KiB page,
//     valid 28, writeable 29, frame 23:0) for the control list, the tile allocation and every overflow block it is given.
//   - Completion raises FLDONE (core bit 1), FRDONE (0), CSDDONE (7 below 7.1, 6 on 7.1) or the hub's TFUC (1), at once (`auto_complete`) or when
//     the test calls complete(). A bin job that needs overflow memory (`overflow_requests`) raises OUTOMEM (2) first and again after each block it
//     gets (BPOA then BPOS), and holds FLDONE back while a request is pending (4.1 and later).
//   - An interrupt bit is set in INT_STS whatever the mask; the line is pulled (FakeInterruptLines::raise) only when an unmasked bit is set. With
//     one line number for hub and core both blocks share it (BCM2711).
//   - Power: off (the domain off, or held in reset) makes the hub, core and SMS windows read all-ones; any access while off is a violation. Power-on
//     or a reset forgets the MMU programming and every job in progress.
//   - The translations used are cached as a TLB that MMU_CTL.TLB_CLEAR empties: a page whose entry changed in memory without a clear is counted in
//     `stale_translations` (the driver forgot a flush, section 9.3).
//   - CT0CA/CT1CA read a fixed value per job, or advance on every read with `*_progress`; CSD CURRENT_CFG4 counts down with `csd_progress`.
//   - PCTR n reads `counters[n]`; PCTR_CLR zeroes the counters it names.
//   - GFXH-1897 (a 0 written to a busy L2TCACTL bit) is a violation below 7.1 only, where the erratum applies (section 10.5).
//
// Assumptions of this model (the document does not say): INT_MSK_STS reads 0 (all unmasked) after reset; a reset or power-off loses the queued
// jobs without an interrupt; the CLE's read-ahead is not modelled beyond the check that the pages after the list are mapped.
#pragma once
#include <stdint.h>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc6V3dHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"

namespace drivertest {

class FakeVc6V3dGpu {
 public:
  // Core window (section 5.8, 5.9, 5.10, 5.12, 5.13).
  static constexpr uint64_t kSlcactl = 0x024, kCt0ca = 0x110, kCt1ca = 0x114, kCt0ra = 0x118, kCt1ra = 0x11c, kCt0qts = 0x15c, kCt0qba = 0x160,
                            kCt1qba = 0x164, kCt0qea = 0x168, kCt1qea = 0x16c, kCt0qma = 0x170, kCt0qms = 0x174, kBpoa = 0x308, kBpos = 0x30c,
                            kPctrEn = 0x650, kPctrClr = 0x654, kOverflow = 0x658, kPctrSrc = 0x660, kPctr0 = 0x680, kErrStat = 0xf20;
  static constexpr uint64_t kMmuPtPaBase = 0x1204;
  uint64_t csd_cfg(uint32_t n) const { return (version_ >= 71 ? 0x930 : 0x904) + 4 * n; }
  uint64_t csd_current_cfg4() const { return version_ >= 71 ? 0x968 : 0x930; }
  uint64_t tfu(uint32_t index) const { return (version_ >= 71 ? 0x700 : 0x400) + index; }   // CS 0, SU 4, ICFG 8, IIA 0xc, ...
  uint32_t frdone() const { return 1u << 0; }
  uint32_t fldone() const { return 1u << 1; }
  uint32_t outomem() const { return 1u << 2; }
  uint32_t csddone() const { return version_ >= 71 ? 1u << 6 : 1u << 7; }
  static constexpr uint32_t kTfuc = 1u << 1;

  struct StartedJob {
    char kind = '?';          // 'b' bin, 'r' render, 'c' CSD, 't' TFU
    uint32_t start = 0, end = 0, qma = 0, qms = 0, qts = 0;
    uint32_t regs[13] = {};
  };

  FakeVc6V3dGpu(uint32_t version, EventLog* log = nullptr, uint32_t ip_revision = 0) : hw(version, log, ip_revision), version_(version) {
    RegisterModel& core = hw.core;
    RegisterModel& hub = hw.hub;
    for (uint64_t r : {kCt0qba, kCt1qba, kCt0qma, kCt0qms, kCt0qts, kBpoa, kOverflow, kErrStat}) core.define(r);
    for (uint64_t r = kPctrSrc; r < kPctrSrc + 0x20; r += 4) core.define(r);
    core.define(kSlcactl).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      if (v == 0x0f0f0f0f && hw.l2t_flushes.load() != l2t_at_last_job_) invalidated_ = true;
    });
    core.define(kBpos).on_write([this](uint64_t v) { on_bpos(static_cast<uint32_t>(v)); });
    core.define(kCt0qea).on_write([this](uint64_t v) { start_bin(static_cast<uint32_t>(v)); });
    core.define(kCt1qea).on_write([this](uint64_t v) { start_render(static_cast<uint32_t>(v)); });
    core.define(kCt0ca).on_read([this](uint64_t) { return uint64_t{address_read(true, bin_progress)}; });
    core.define(kCt1ca).on_read([this](uint64_t) { return uint64_t{address_read(false, render_progress)}; });
    core.define(kCt0ra);
    core.define(kCt1ra);
    for (uint32_t n = 1; n < 8; ++n) core.define(csd_cfg(n)).on_write([this, n](uint64_t) {
      std::lock_guard<std::mutex> g(mutex_);
      csd_written_ |= 1u << n;
    });
    core.define(csd_cfg(0)).on_write([this](uint64_t v) { start_csd(static_cast<uint32_t>(v)); });
    core.define(csd_current_cfg4()).on_read([this](uint64_t) {
      std::lock_guard<std::mutex> g(mutex_);
      if (csd_progress && csd_remaining_ > 0) --csd_remaining_;
      return uint64_t{csd_remaining_};
    });
    core.define(kPctrEn).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      enabled_at_us_ = (v & 1u) && time ? time->now_us() : 0;
    });
    core.define(kPctrClr).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      for (uint32_t n = 0; n < 32; ++n)
        if (v & (1ull << n)) counters[n] = 0;
    });
    for (uint32_t n = 0; n < 32; ++n) core.define(kPctr0 + 4 * n).on_read([this, n](uint64_t) {
      std::lock_guard<std::mutex> g(mutex_);
      // Counter 0 on the cycle source (32 on 4.x, 0 on 7.1) counts clock_hz while enabled (section 15.5).
      const uint32_t cycle_source = version_ >= 71 ? 0u : 32u;
      const bool cycles = n == 0 && clock_hz && time && (hw.core.peek(kPctrEn) & 1u) && (hw.core.peek(kPctrSrc) & 0xFFu) == cycle_source;
      if (cycles) return uint64_t{(clock_hz * (time->now_us() - enabled_at_us_) / 1'000'000) & 0xFFFFFFFFu};
      return uint64_t{counters[n]};
    });
    hub.define(kMmuPtPaBase).on_write([this](uint64_t) {
      std::lock_guard<std::mutex> g(mutex_);
      mmu_programmed_ = true;
    });
    for (uint32_t i = 0xc; i <= (version >= 71 ? 0x34u : 0x30u); i += 4) hub.define(tfu(i)).on_write([this, i](uint64_t) {
      std::lock_guard<std::mutex> g(mutex_);
      tfu_written_ |= 1u << (i / 4);
    });
    hub.define(tfu(8)).on_write([this](uint64_t v) { start_tfu(static_cast<uint32_t>(v)); });
    for (uint64_t r : {FakeVc6V3dHardware::kBridgeSwInit0, FakeVc6V3dHardware::kBridgeSwInit1}) hw.bridge.define(r).on_write([this](uint64_t v) {
      if (v != 0) reset_pulse();   // (the V3D_CLK_108 software-init bit asserted)
    });
  }

  // --- what the test switches
  FakeInterruptLines* lines = nullptr;
  uint32_t hub_line = 0, core_line = 0;
  std::atomic<bool> auto_complete{true};
  bool hang_bin = false, hang_render = false, hang_csd = false, hang_tfu = false;
  bool bin_progress = false, render_progress = false, csd_progress = false;
  uint32_t overflow_requests = 0;   // OUTOMEM requests every bin job makes
  uint32_t counters[32] = {};
  uint32_t job_counts[32] = {};       // added to the counters at the start of every bin, render and CSD job
  const hardware::driver::ITimeSource* time = nullptr;
  uint64_t clock_hz = 0;

  // --- what the test looks at
  FakeVc6V3dHardware hw;
  std::vector<StartedJob> started() const {
    std::lock_guard<std::mutex> g(mutex_);
    return started_;
  }
  uint32_t started_count(char kind) const {
    std::lock_guard<std::mutex> g(mutex_);
    uint32_t n = 0;
    for (const StartedJob& j : started_) n += j.kind == kind;
    return n;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> g(mutex_);
    std::vector<std::string> all = violations_;
    for (const RegisterModel* m : {&hw.hub, &hw.core, &hw.sms, &hw.gca, &hw.bridge})
      for (const std::string& v : m->violations()) all.push_back(m == &hw.hub ? "hub: " + v : "core: " + v);
    if (version_ < 71 && hw.gfxh1897_violations.load()) all.push_back("GFXH-1897: a busy L2TCACTL bit was written 0");
    return all;
  }
  uint32_t overflow_given() const { return overflow_given_.load(); }
  uint32_t stale_translations() const { return stale_.load(); }
  uint32_t resets() const { return resets_.load(); }
  bool powered() const {
    std::lock_guard<std::mutex> g(mutex_);
    return powered_;
  }
  bool bin_running() const {
    std::lock_guard<std::mutex> g(mutex_);
    return bin_.active;
  }

  // --- what the board calls
  void set_powered(bool on) {
    std::lock_guard<std::mutex> g(mutex_);
    set_powered_locked(on);
  }
  // The V3D reset (the PM block's, the bridge's): every job and the MMU programming are lost.
  void reset_pulse() {
    std::lock_guard<std::mutex> g(mutex_);
    ++resets_;
    forget_locked();
  }
  // Finish what runs (when auto_complete is off, or after a hang switch was cleared).
  void complete(char kind) {
    uint32_t core_bits = 0, hub_bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (kind == 'b' && bin_.active && overflow_left_ == 0) bin_.active = false, core_bits = fldone();
      if (kind == 'r' && render_.active) render_.active = false, core_bits = frdone();
      if (kind == 'c' && csd_.active) csd_.active = false, core_bits = csddone();
      if (kind == 't' && tfu_.active) tfu_.active = false, hub_bits = kTfuc;
    }
    if (core_bits) raise_core(core_bits);
    if (hub_bits) raise_hub(hub_bits);
  }
  // An OUTOMEM that arrives after the bin job ended (the early-OOM race of section 10.3).
  void late_out_of_memory() { raise_core(outomem()); }
  // An MMU fault as section 14.3 sees it: MMU_CTL status, VIO_ID, VIO_ADDR, the hub bit.
  void fault(uint32_t ctl_status_bit, uint32_t axi_id, uint32_t address, uint32_t hub_bit) {
    hw.latch_mmu_fault(ctl_status_bit, axi_id, address, 0);
    raise_hub(hub_bit);
  }
  void raise_core(uint32_t bits) {
    hw.raise_core(bits);
    pull(hw.core, FakeVc6V3dHardware::kCoreIntMskSts, bits, core_line);
  }
  void raise_hub(uint32_t bits) {
    hw.raise_hub(bits);
    pull(hw.hub, FakeVc6V3dHardware::kHubIntMskSts, bits, hub_line);
  }
  // A translation as the GPU makes it; false: invalid (or not writeable for a write).
  bool translate(uint32_t address, bool write) {
    std::lock_guard<std::mutex> g(mutex_);
    return translate_locked(address, write);
  }

 private:
  struct Running {
    bool active = false;
    uint32_t address = 0;
  };

  void pull(RegisterModel& block, uint64_t mask_register, uint32_t bits, uint32_t line) {
    if (!lines) return;
    if ((bits & ~static_cast<uint32_t>(block.peek(mask_register))) == 0) return;
    (void)lines->raise(line);
  }

  void set_powered_locked(bool on) {
    if (on == powered_) return;
    if (!on) {
      for (RegisterModel* m : {&hw.hub, &hw.core, &hw.sms}) m->set_dead(true);
      accesses_at_off_ = total_accesses();
      forget_locked();
    } else {
      if (total_accesses() != accesses_at_off_) violations_.push_back("a register was accessed while V3D was powered off");
      for (RegisterModel* m : {&hw.hub, &hw.core, &hw.sms}) m->set_dead(false);
      forget_locked();
    }
    powered_ = on;
  }
  uint64_t total_accesses() const { return hw.hub.accesses().size() + hw.core.accesses().size() + hw.sms.accesses().size(); }
  void forget_locked() {
    mmu_programmed_ = false;
    bin_ = render_ = csd_ = tfu_ = Running{};
    overflow_left_ = 0;
    tlb_.clear();
  }

  bool translate_locked(uint32_t address, bool write) {
    if (hw.tlb_clears.load() != tlb_clears_seen_) {
      tlb_.clear();
      tlb_clears_seen_ = hw.tlb_clears.load();
    }
    const uint64_t base = hw.hub.peek(kMmuPtPaBase) << 12;
    if (base == 0) return false;
    const uint32_t page = address >> 12;
    const uint32_t entry = *reinterpret_cast<const uint32_t*>(base + 4ull * page);   // (the table is DmaArena memory: its bus address is its pointer)
    const auto cached = tlb_.find(page);
    if (cached != tlb_.end() && cached->second != entry) ++stale_;
    tlb_[page] = entry;
    if ((entry & (1u << 28)) == 0) return false;
    if (write && (entry & (1u << 29)) == 0) return false;
    return true;
  }
  bool range_ok(uint32_t start, uint64_t bytes, bool write) {
    for (uint64_t a = start & ~0xFFFull; a < uint64_t{start} + bytes; a += 4096)
      if (!translate_locked(static_cast<uint32_t>(a), write)) return false;
    return true;
  }
  void common_checks(const char* what) {
    for (uint32_t n = 0; n < 32; ++n) counters[n] += job_counts[n];
    if (!powered_) violations_.push_back(std::string(what) + " started while powered off");
    if (!mmu_programmed_ || (hw.mmu_ctl() & 1u) == 0) violations_.push_back(std::string(what) + " started with the MMU not programmed");
    if (!invalidated_) violations_.push_back(std::string(what) + " started without the caches invalidated");
    invalidated_ = false;
    l2t_at_last_job_ = hw.l2t_flushes.load();
  }

  void start_bin(uint32_t end) {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      StartedJob job;
      job.kind = 'b';
      job.start = static_cast<uint32_t>(hw.core.peek(kCt0qba));
      job.end = end;
      job.qma = static_cast<uint32_t>(hw.core.peek(kCt0qma));
      job.qms = static_cast<uint32_t>(hw.core.peek(kCt0qms));
      job.qts = static_cast<uint32_t>(hw.core.peek(kCt0qts));
      started_.push_back(job);
      common_checks("bin job");
      if (bin_.active) violations_.push_back("bin job started while one runs");
      if (!bpos_zeroed_) violations_.push_back("bin job started without BPOS = 0");
      bpos_zeroed_ = false;
      if (job.end <= job.start || !range_ok(job.start, job.end - job.start, false)) violations_.push_back("bin list not mapped");
      if (job.qma && !range_ok(job.qma, job.qms, true)) violations_.push_back("tile allocation not mapped writeable");
      if (job.qts && (job.qts & 2u) == 0) violations_.push_back("CT0QTS without ENABLE");
      bin_.active = true;
      bin_.address = job.start;
      overflow_left_ = overflow_requests;
      if (overflow_left_) bits = outomem();
      else if (auto_complete && !hang_bin) bin_.active = false, bits = fldone();
    }
    if (bits) raise_core(bits);
  }
  void on_bpos(uint32_t bytes) {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (bytes == 0) {
        bpos_zeroed_ = true;
        return;
      }
      if (!bin_.active || overflow_left_ == 0) {
        violations_.push_back("overflow memory given without a request");
        return;
      }
      const uint32_t address = static_cast<uint32_t>(hw.core.peek(kBpoa));
      if (!range_ok(address, bytes, true)) violations_.push_back("overflow block not mapped writeable");
      ++overflow_given_;
      --overflow_left_;
      if (overflow_left_) bits = outomem();
      else if (auto_complete && !hang_bin) bin_.active = false, bits = fldone();
    }
    raise_core(bits);
  }
  void start_render(uint32_t end) {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      StartedJob job;
      job.kind = 'r';
      job.start = static_cast<uint32_t>(hw.core.peek(kCt1qba));
      job.end = end;
      started_.push_back(job);
      common_checks("render job");
      if (render_.active) violations_.push_back("render job started while one runs");
      if (job.end <= job.start || !range_ok(job.start, job.end - job.start, false)) violations_.push_back("render list not mapped");
      render_.active = true;
      render_.address = job.start;
      if (auto_complete && !hang_render) render_.active = false, bits = frdone();
    }
    if (bits) raise_core(bits);
  }
  void start_csd(uint32_t cfg0) {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      StartedJob job;
      job.kind = 'c';
      job.regs[0] = cfg0;
      for (uint32_t n = 1; n < 8; ++n) job.regs[n] = static_cast<uint32_t>(hw.core.peek(csd_cfg(n)));
      started_.push_back(job);
      common_checks("CSD job");
      const uint32_t wanted = version_ >= 71 ? 0xFEu : 0x7Eu;   // CFG1-6, and CFG7 on 7.1
      if ((csd_written_ & wanted) != wanted) violations_.push_back("CSD started without CFG1-6 (and CFG7 on 7.1) written");
      if (version_ >= 71 && job.regs[7] != 0) violations_.push_back("CSD CFG7 not 0");
      if ((cfg0 >> 16) == 0) violations_.push_back("CSD started with a zero workgroup count");
      csd_written_ = 0;
      csd_.active = true;
      csd_remaining_ = job.regs[4];
      if (auto_complete && !hang_csd) csd_.active = false, bits = csddone();
    }
    if (bits) raise_core(bits);
  }
  void start_tfu(uint32_t icfg) {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> g(mutex_);
      StartedJob job;
      job.kind = 't';
      job.regs[0] = icfg;
      for (uint32_t i = 0xc, k = 1; i <= 0x34 && k < 13; i += 4, ++k) job.regs[k] = static_cast<uint32_t>(hw.hub.peek(tfu(i)));
      started_.push_back(job);
      if (!powered_) violations_.push_back("TFU job started while powered off");
      if (!mmu_programmed_) violations_.push_back("TFU job started with the MMU not programmed");
      if ((icfg & 1u) == 0) violations_.push_back("TFU ICFG without IOC");
      // IIA 0xc, ICA 0x10, IIS 0x14, IUA 0x18, (IOC 0x1c on 7.1), IOA, IOS, COEF0.
      // Bits i/4 of 0xc..0x24 on 4.x (IIA..COEF0; COEF1-3 at 0x28-0x30 too when COEF0.USECOEF, bit 31), of 0xc..0x34 on 7.1 (COEF1-3 always).
      const uint32_t coefficients = (static_cast<uint32_t>(hw.hub.peek(tfu(0x24))) >> 31) != 0 ? 0x1C00u : 0u;
      const uint32_t wanted = version_ >= 71 ? 0x3FF8u : 0x03F8u | coefficients;
      if ((tfu_written_ & wanted) != wanted) violations_.push_back("TFU started without its registers written");
      tfu_written_ = 0;
      if (tfu_.active) violations_.push_back("TFU job started while one runs");
      tfu_.active = true;
      if (auto_complete && !hang_tfu) tfu_.active = false, bits = kTfuc;
    }
    if (bits) raise_hub(bits);
  }
  uint32_t address_read(bool bin, bool progress) {
    std::lock_guard<std::mutex> g(mutex_);
    Running& r = bin ? bin_ : render_;
    if (r.active && progress) r.address += 16;
    return r.address;
  }

  uint32_t version_;
  mutable std::mutex mutex_;
  std::vector<StartedJob> started_;
  std::vector<std::string> violations_;
  Running bin_, render_, csd_, tfu_;
  uint32_t overflow_left_ = 0, csd_remaining_ = 0, csd_written_ = 0, tfu_written_ = 0;
  bool powered_ = false, mmu_programmed_ = false, invalidated_ = false, bpos_zeroed_ = false;
  uint32_t l2t_at_last_job_ = 0, tlb_clears_seen_ = 0;
  uint64_t accesses_at_off_ = 0, enabled_at_us_ = 0;
  std::map<uint32_t, uint32_t> tlb_;
  std::atomic<uint32_t> overflow_given_{0}, stale_{0}, resets_{0};
};

// The board: one V3D node with its power domain, clock and reset (through a FakeResourceControl whose observer powers the model), its lines, memory
// and time. BCM2711 (4.2): one shared line 74. BCM2712 (7.1): hub 250, core 249. 3.3 and 4.1: hub 78, core 77, the bridge instead of a reset.
struct FakeVc6V3dBoard {
  explicit FakeVc6V3dBoard(uint32_t version, uint32_t ip_revision = 0)
      : time(&log), resources(log), lines(&log), gpu(version, &log, ip_revision), version(version) {
    const char* compatible = version == 33 ? "brcm,7268-v3d" : version == 41 ? "brcm,7278-v3d" : version == 42 ? "brcm,2711-v3d" : "brcm,2712-v3d";
    device = FakePlatformBus::make(version >= 71 ? "gpu@1002000000" : "gpu@7ec00000", compatible);
    FakePlatformBus::add_range(device, "hub", 0x7ec00000, 0x4000);
    FakePlatformBus::add_range(device, "core0", 0x7ec04000, version >= 71 ? 0x6000 : 0x4000);
    if (version >= 71) FakePlatformBus::add_range(device, "sms", 0x7ec30800, 0x700);
    if (version < 41) FakePlatformBus::add_range(device, "gca", 0x7ec04100, 0x100);
    if (version < 42) FakePlatformBus::add_range(device, "bridge", 0x7ec04000, 0x100);
    if (version == 42) {
      FakePlatformBus::add_interrupt(device, "", 74);
    } else {
      FakePlatformBus::add_interrupt(device, "", version >= 71 ? 250 : 78);
      FakePlatformBus::add_interrupt(device, "", version >= 71 ? 249 : 77);
    }
    using Kind = hardware::driver::PlatformReferenceKind;
    if (version >= 42) {
      FakePlatformBus::add_reference(device, Kind::PowerDomain, "", 1, {1});
      FakePlatformBus::add_reference(device, Kind::Reset, "", 1, {0});
    }
    FakePlatformBus::add_reference(device, Kind::Clock, "", 2, {5});
    gpu.lines = &lines;
    gpu.time = &time;
    gpu.hub_line = device.interrupts[0].number;
    gpu.core_line = device.interrupt_count > 1 ? device.interrupts[1].number : gpu.hub_line;
    resources.observer = [this](const char* call, const FakeResourceControl::Device&, const std::string&) {
      const std::string c = call;
      if (c == "power_on") gpu.set_powered(true);
      else if (c == "power_off") gpu.set_powered(false);
      else if (c == "reset_assert") gpu.reset_pulse();
    };
    if (version < 42) gpu.set_powered(true);   // (no power domain: the set-top-box parts are powered by the board)
  }

  // The device configuration a registration would build from the node.
  hardware::vc6_v3d::Vc6V3dDevice::Config config(const hardware::vc6_v3d::Vc6V3dChipInfo* chip) {
    hardware::vc6_v3d::Vc6V3dDevice::Config c;
    c.allocator = &arena;
    c.time = &time;
    c.chip = chip;
    c.hub = &gpu.hw.hub;
    c.core = &gpu.hw.core;
    c.sms = version >= 71 ? &gpu.hw.sms : nullptr;
    c.gca = version < 41 ? &gpu.hw.gca : nullptr;
    c.bridge = version < 42 ? &gpu.hw.bridge : nullptr;
    c.resources = &resources;
    c.device = &device;
    c.has_power_domain = version >= 42;
    c.has_clock = true;
    c.has_reset = version >= 42;
    c.interrupts = &lines;
    c.has_hub_line = true;
    c.hub_line = device.interrupts[0].number;
    c.has_core_line = device.interrupt_count > 1;
    c.core_line = c.has_core_line ? device.interrupts[1].number : 0;
    return c;
  }

  EventLog log;
  FakeDriverTime time;
  DmaArena arena{128ull << 20};
  FakeResourceControl resources;
  FakeInterruptLines lines;
  FakeVc6V3dGpu gpu;
  FakePlatformBus::Device device;
  uint32_t version;
};

}  // namespace drivertest
