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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;
using intel_mem::Platform;

// ---------------------------------------------------------------- the list

void IntelSklWaList::add(uint32_t reg, WaKind kind, uint32_t clear, uint32_t set) {
  if (!ok_) [[unlikely]] return;
  if (kind == WaKind::Masked && ((clear | set) >> 16) != 0) [[unlikely]] {
    ok_ = false;   // a masked register has 16 value bits
    return;
  }
  for (uint32_t i = 0; i < count_; ++i) {
    WaEntry& e = entries_[i];
    if (e.reg != reg) continue;
    if (e.kind != kind || kind == WaKind::Write) [[unlikely]] {
      ok_ = false;   // two kinds of access to one register, or two whole-register writes: a contradiction in the list
      return;
    }
    // The later entry wins on a bit both name.
    e.clear = (e.clear & ~set) | clear;
    e.set = (e.set & ~clear) | set;
    return;
  }
  if (count_ >= kCapacity) [[unlikely]] {
    ok_ = false;
    return;
  }
  entries_[count_++] = WaEntry{reg, kind, clear, set};
}

const WaEntry* IntelSklWaList::find(uint32_t reg) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].reg == reg) return &entries_[i];
  return nullptr;
}

// ---------------------------------------------------------------- 16.1, 16.5

void gt_workarounds(const IntelSklIdentity& id, const IntelSklTopology& topology, IntelSklWaList& list) {
  // MCR_SELECTOR: the first enabled slice and its first enabled subslice (6.3).
  list.add(wa::kMcrSelector, WaKind::ReadModifyWrite, wa::kMcrMask,
           (topology.first_slice() << wa::kMcrSliceShift) | (topology.first_subslice() << wa::kMcrSubsliceShift));
  if (!id.coffee_or_comet()) list.rmw_set(wa::kGamEcochk, 1u << 8);   // ECOCHK_DIS_TLB: Skylake, Broxton, Kaby Lake, Gemini Lake
  if (id.big_core()) list.rmw_set(wa::kMmcdMiscCtrl, (1u << 31) | (1u << 27));   // parts with an LLC
  list.rmw_set(wa::kGamEcochk, 1u << 25);                                         // disable HDC invalidation
  if (id.big_core()) list.rmw_set(wa::kUcgctl4, 1u << 14);                        // EU GA unit clock gate disable
  if (id.stepping_before(Platform::Skylake, Stepping::H0) || id.kaby_lake() || id.coffee_or_comet())
    list.rmw_set(wa::kGamtEcoRegRwIa, 1u << 18);                                  // in-place decompression
  if (id.stepping_before(Platform::KabyLake, Stepping::C0)) list.rmw_set(wa::kGamtChknBitReg, 1u << 28);   // no dynamic credit sharing
}

void clock_gating_workarounds(const IntelSklIdentity& id, IntelSklWaList& list) {
  if (id.skylake()) list.rmw_clear(wa::kMisccpctl, 1u << 0);                      // DOP clock gate enable off
  if (id.big_core()) list.rmw_set(wa::kFbcLlcReadCtrl, 1u << 30);                 // fully open (Comet Lake runs the Coffee Lake routine)
  const bool kbl_early = id.stepping_before(Platform::KabyLake, Stepping::C0);
  if (kbl_early || id.broxton()) list.rmw_set(wa::kUcgctl6, 1u << 14);           // SDE unit clock gate disable
  if (kbl_early) list.rmw_set(wa::kUcgctl1, 1u << 22);                            // GAM unit clock gate disable
  if (id.broxton()) list.rmw_set(wa::kUcgctl6, 1u << 28);                         // HDC unit clock gate disable for HDC requests
}

// ---------------------------------------------------------------- 16.3

void engine_workarounds(const IntelSklIdentity& id, Engine engine, IntelSklWaList& list) {
  if (engine == Engine::Rcs0) {
    list.masked_set(wa::kFfSliceCsChicken1, 1u << 14);                            // per-context preemption control
    if (id.big_core()) list.rmw_set(wa::kGarbcntl, 1u << 7);                      // GAPS TSV credit disable
    if (id.broxton()) list.masked_set(wa::kFfSliceCsChicken2, 1u << 10);          // pooled EU load balancing fix disable
    list.masked_set(wa::kCsfeChicken1, 1u << 2);                                  // GPGPU sync switch preemption disable
    list.rmw_set(wa::kScratch1, 1u << 2);                                         // LBS SLA retry timer decrement enable
    if (id.lp()) list.add(wa::kL3sqcreg1, WaKind::ReadModifyWrite, 0x00FFC000u, ((62u >> 1) << 19) | ((2u >> 1) << 14));
    list.rmw_set(wa::kL3sqcreg4, 1u << 21);                                       // flush coherent lines
    // Together: L3 coherent atomics and the eviction performance fix disabled.
    list.rmw_clear(wa::kScratchLncf1, 1u << 0);
    list.rmw_clear(wa::kL3sqcreg4, 1u << 22);
    list.rmw_clear(wa::kScratch1, 1u << 8);
    return;
  }
  if (id.stepping_before(Platform::KabyLake, Stepping::F0)) list.write(engine_info(engine).base + wa::kSemaWaitPoll, 1);   // poll every microsecond
}

// ---------------------------------------------------------------- 16.2

void context_workarounds(const IntelSklIdentity& id, const IntelSklTopology& topology, IntelSklWaList& list) {
  const bool big = id.big_core();
  if (big) list.masked_set(wa::kCommonSliceChicken2, 1u << 13);                   // PBE compressed hash selection
  if (big) list.masked_set(wa::kHalfSliceChicken7, 1u << 8);                      // sampler hash for compressed read address
  list.masked_set(wa::kRowChicken, (1u << 15) | (1u << 8));                       // flow control, partial instruction shootdown disable
  list.masked_set(wa::kHalfSliceChicken7, (1u << 4) | (1u << 2));                 // YV12 bug fix, GPGPU preemption enable
  list.masked_set(wa::kCacheMode1, (1u << 6) | (1u << 1));                        // 4x4 STC optimisation off, partial resolve in VC off
  list.masked_clear(wa::kHalfSliceChicken5, 1u << 3);                             // CCS TLB prefetch off
  list.masked_set(wa::kHdcChicken0, (1u << 5) | (1u << 15));                      // context save/restore non-coherent, override disable
  list.masked_set(wa::kHdcChicken0, 1u << 4);                                     // force non-coherent
  if (big) list.masked_set(wa::kHalfSliceChicken3, 1u << 1);                      // sampler power bypass disable
  list.masked_set(wa::kHalfSliceChicken2, 1u << 13);                              // disable ST PO
  if (big) list.masked_field(wa::kCsChicken1, 0x7u, 2u << 1);                     // 3D object level off; GPGPU command level
  if (id.lp()) list.masked_set(wa::kWmChicken3, 1u << 9);                         // factor in the clear value for HiZ
  if (id.skylake()) {
    // IZ hashing: a slice with exactly one 7-EU subslice gets 3 - that subslice's index in its two-bit field.
    uint32_t mask = 0, value = 0;
    for (uint32_t s = 0; s < kMaxSlices; ++s) {
      const uint32_t seven = topology.subslice_7eu[s];
      if (seven == 0 || (seven & (seven - 1)) != 0) continue;
      const uint32_t subslice = static_cast<uint32_t>(__builtin_ctz(seven));
      mask |= 3u << (2 * s);
      value |= (3u - subslice) << (2 * s);
    }
    if (mask != 0) list.masked_field(wa::kGtMode, mask, value);
  }
  if (id.broxton()) list.masked_set(wa::kRowChicken, 1u << 5);                    // stall DOP gating disable
  if (id.broxton() || id.stepping_from(Platform::KabyLake, Stepping::C0) || id.gemini_lake() || id.coffee_or_comet())
    list.masked_set(wa::kCommonSliceChicken2, 1u << 8);                           // SBE replay buffer optimisation disable
  if (id.kaby_lake() || id.coffee_or_comet()) list.masked_set(wa::kHalfSliceChicken1, 1u << 4);   // SBE SS cache dispatch port sharing off
}

// ---------------------------------------------------------------- 16.4

bool whitelist(const IntelSklIdentity& id, Engine engine, IntelSklWhitelist* out) {
  if (!out) [[unlikely]] return false;
  IntelSklWhitelist w;
  const uint32_t nopid = engine_info(engine).base + wa::kNopid;
  for (uint32_t& slot : w.slots) slot = nopid;
  // Flags (access and range) exist on Coffee Lake and later Gen9.5 parts only.
  const bool flags_allowed = id.coffee_or_comet();
  uint32_t entries[kNonPrivSlots] = {};
  uint32_t count = 0;
  bool fits = true;
  auto push = [&](uint32_t offset, uint32_t flags) {
    if (count >= kNonPrivSlots || (flags != 0 && !flags_allowed)) {
      fits = false;
      return;
    }
    entries[count++] = (offset & 0x03FFFFFCu) | flags;
  };
  if (engine == Engine::Rcs0) {
    push(wa::kCtxPreempt, 0);
    push(wa::kCsChicken1, 0);
    push(wa::kHdcChicken1, 0);
    push(wa::kCommonSliceChicken2, 0);
    if (id.skylake() || id.kaby_lake()) push(wa::kL3sqcreg4, 0);
    if (id.gemini_lake()) push(wa::kSliceCommonEcoChicken1, 0);
    if (id.coffee_or_comet()) push(wa::kPsInvocationCount, kNonPrivReadOnly | kNonPrivRange4);
  } else if (id.comet_lake()) {
    push(engine_info(engine).base + wa::kCtxTimestamp, kNonPrivReadOnly);
  }
  if (!fits) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) w.slots[i] = entries[i];
  w.used = count;
  *out = w;
  return true;
}

// ---------------------------------------------------------------- MMIO

MemStatus apply_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklWaList& list) {
  if (!list.ok()) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < list.size(); ++i) {
    const WaEntry& e = list[i];
    uint32_t value = 0;
    switch (e.kind) {
      case WaKind::ReadModifyWrite: {
        uint32_t old = 0;
        if (!uncore.read32(e.reg, &old)) [[unlikely]] return MemStatus::NoWake;
        if (old == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
        value = (old & ~e.clear) | e.set;
        break;
      }
      case WaKind::Masked: value = e.masked_value(); break;
      case WaKind::Write: value = e.set; break;
    }
    if (!uncore.write32(e.reg, value)) [[unlikely]] return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

MemStatus verify_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklWaList& list, uint32_t* bad_reg) {
  if (!list.ok()) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < list.size(); ++i) {
    const WaEntry& e = list[i];
    uint32_t value = 0;
    if (!uncore.read32(e.reg, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == 0xFFFFFFFFu && e.expected() != 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if ((value & e.check_mask()) != e.expected()) [[unlikely]] {
      if (bad_reg) *bad_reg = e.reg;
      return MemStatus::Invalid;
    }
  }
  return MemStatus::Ok;
}

MemStatus apply_whitelist(intel_mem::IntelMemUncore& uncore, Engine engine, const IntelSklWhitelist& whitelist) {
  const uint32_t first = engine_info(engine).base + wa::kForceToNonPriv;
  for (uint32_t n = 0; n < kNonPrivSlots; ++n)
    if (!uncore.write32(first + 4 * n, whitelist.slots[n])) [[unlikely]] return MemStatus::NoWake;
  for (uint32_t n = 0; n < kNonPrivSlots; ++n) {
    uint32_t value = 0;
    if (!uncore.read32(first + 4 * n, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (value != whitelist.slots[n]) [[unlikely]] return MemStatus::Invalid;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
