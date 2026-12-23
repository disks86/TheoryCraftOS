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

// The chipset flush of gen 2 to 5 (docs/Hardware/Intel/MemoryAndSubmission.md 6.6) and TLB invalidation (9.6): GGTT changes per
// generation (with the GuC told where it runs), the gen 6/7 command-streamer TLB, and per-engine PPGTT invalidation on gen 8 to 12.74 with
// the 100 us + 4 ms completion poll and every forcewake domain held.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;
class IntelMemMcr;

class IntelMemChipsetFlush {
 public:
  static constexpr uint32_t kI830Hic = 0x70;              // MMIO, gen 2
  static constexpr uint32_t kHicFlush = 1u << 31;
  static constexpr uint64_t kHicTimeoutUs = 1'000'000, kHicPollUs = 50;
  static constexpr uint32_t kI915IfpAddr = 0x60;          // bridge config, 32 bits (915, 945)
  static constexpr uint32_t kI965IfpAddr = 0x70;          // bridge config, 64 bits (G33, Pineview, gen 4, gen 5)

  IntelMemChipsetFlush(IntelMemUncore& uncore, driver::ITimeSource& time);

  // Gen 2 to 5 need a flush; gen 6 and later do not (6.6).
  bool needed() const;
  // Gen 3 to 5: reads IFPADDR. If the firmware left the flush page disabled (bit 0 clear), writes `free_bus_page` (one page of unused bus
  // address space, which the family unit takes from the PCI resource allocator) with bit 0 set. `*page` gets the page's bus address, for the
  // caller to map uncached and hand to attach(). BadArgument if a page is needed and none (or an unaligned one) was given. Gen 2: nothing to
  // set up (Ok, `*page` 0).
  [[nodiscard]] MemStatus setup(driver::IRegisterSpace& bridge, uint64_t free_bus_page, uint64_t* page);
  // The uncached mapping of the flush page (gen 3 to 5).
  void attach(driver::IRegisterSpace& page) { page_ = &page; }

  // The flush, after the CPU wrote `written` (memory the GPU will read). Gen 2 cleans those CPU cache lines, sets I830_HIC bit 31 and
  // waits for it to clear (1 s). Gen 3 to 5 write 1 to the flush page. Gen 6+: nothing is needed (Ok). NotReady before attach() on gen 3-5.
  [[nodiscard]] MemStatus flush(ConstByteView written = {});

 private:
  IntelMemUncore& uncore_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* page_ = nullptr;
};

struct EngineInstance {
  EngineClass engine_class = EngineClass::Render;
  uint8_t instance = 0;
};

class IntelMemTlb {
 public:
  static constexpr uint32_t kGfxFlushControl = 0x2170;        // gen 3 to 5
  static constexpr uint32_t kGfxFlushControlGen6 = 0x101008;  // gen 6 and later
  static constexpr uint32_t kGen8Gtcr = 0x4274;               // GuC, gen 9 to 11
  static constexpr uint32_t kGen12GucTlbInv = 0xcee8;         // GuC, gen 12 and later
  static constexpr uint32_t kGen12OaTlbInv = 0xceec;
  static constexpr uint32_t kInstpm = 0xc0;                   // engine base + 0xc0, masked
  static constexpr uint32_t kInstpmTlbInvalidate = 1u << 9, kInstpmSyncFlush = 1u << 5;
  static constexpr uint64_t kInstpmTimeoutUs = 2'000;
  static constexpr uint64_t kBusyPollUs = 100, kTimeoutUs = 4'000;

  // `mcr` is needed on 12.55 to 12.74 (the invalidation registers are multicast there); `flush` on gen 3 to 5.
  IntelMemTlb(IntelMemUncore& uncore, IntelMemMcr* mcr = nullptr, IntelMemChipsetFlush* flush = nullptr);

  // GGTT entries changed (9.6). `wc_mapping`: the GTT is mapped write-combining (gen 8+ then needs the flush write). `guc_running`: tell
  // the GuC too (gen 9 and later). NotReady on gen 3 to 5 without a chipset flush object.
  [[nodiscard]] MemStatus invalidate_ggtt(bool wc_mapping, bool guc_running);
  // Gen 6, 7: the command streamer's own TLB of the engine at `engine_base`; the engine must be idle. Timeout after 2 ms.
  [[nodiscard]] MemStatus invalidate_engine_cs(uint32_t engine_base);
  // PPGTT entries removed or changed, gen 8 to 12.74: one invalidation per awake engine, then the completion poll. Gen 6/7 reload
  // PP_DIR_BASE at the next context switch instead, and 12.55+ with GuC submission ask the GuC: both Unsupported here.
  [[nodiscard]] MemStatus invalidate_ppgtt(ArrayView<const EngineInstance> awake_engines);

  // The TLB control register and the bit of an engine for PPGTT invalidation (9.6). False if the engine has none on this generation.
  // `masked`: the bit is written with its enable bit (bit << 16).
  [[nodiscard]] bool ppgtt_register(EngineInstance engine, uint32_t* offset, uint32_t* bit, bool* masked) const;

 private:
  [[nodiscard]] MemStatus write(uint32_t offset, uint32_t value, bool multicast);
  [[nodiscard]] MemStatus wait_clear(uint32_t offset, uint32_t bit, bool multicast);

  IntelMemUncore& uncore_;
  IntelMemMcr* mcr_;
  IntelMemChipsetFlush* flush_;
};

}  // namespace hardware::intel_mem
