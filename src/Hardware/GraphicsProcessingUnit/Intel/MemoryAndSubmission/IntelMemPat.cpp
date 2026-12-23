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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPatTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

using T = PatMemType;
constexpr uint32_t kLlc = 1, kLlcEllc = 2, kEllcOnly = 0;

// Broadwell (9.5): WB + LLC; WC + LLC/eLLC; WT + LLC/eLLC; UC; WB + LLC/eLLC ages 0 to 3.
constexpr uint32_t kBroadwell[8] = {gen8_pat(T::WriteBack, kLlc, 0),      gen8_pat(T::WriteCombining, kLlcEllc, 0), gen8_pat(T::WriteThrough, kLlcEllc, 0),
                                    gen8_pat(T::Uncached, 0, 0),          gen8_pat(T::WriteBack, kLlcEllc, 0),      gen8_pat(T::WriteBack, kLlcEllc, 1),
                                    gen8_pat(T::WriteBack, kLlcEllc, 2), gen8_pat(T::WriteBack, kLlcEllc, 3)};
// Skylake class (and Ice Lake): as Broadwell with entry 2 = WB + eLLC override.
constexpr uint32_t kSkylake[8] = {kBroadwell[0], kBroadwell[1], gen8_pat(T::WriteBack, kEllcOnly, 0), kBroadwell[3],
                                  kBroadwell[4], kBroadwell[5], kBroadwell[6],                        kBroadwell[7]};
// Cherryview, Broxton, Geminilake: only the snoop bit matters.
constexpr uint32_t kSnoop = 1u << 6;
constexpr uint32_t kChv[8] = {kSnoop, 0, 0, 0, kSnoop, kSnoop, kSnoop, kSnoop};
// Gen 12 (Xe_LP) and DG2: WB, WC, WT, UC, WB x 4.
constexpr uint32_t kGen12[8] = {3, 1, 2, 0, 3, 3, 3, 3};
// Ponte Vecchio (the xe driver's table): UC, WC, WT, WB, then WT/WB in class of service 1 and 2 (bits 3:2).
constexpr uint32_t kPvc[8] = {0, 1, 2, 3, 2 | (1u << 2), 3 | (1u << 2), 2 | (2u << 2), 3 | (2u << 2)};
// Meteor Lake: 0 = WB, 1 = WT, 2 = UC, 3 = WB + 1-way coherent, 4 = WB + 2-way coherent.
constexpr uint32_t kMtl[5] = {0x0, 0x4, 0xc, 0x2, 0x3};

constexpr bool skylake_class(Platform p) { return p == Platform::Skylake || p == Platform::KabyLake || p == Platform::CoffeeLake || p == Platform::CometLake; }
constexpr bool chv_class(Platform p) { return p == Platform::Cherryview || p == Platform::Broxton || p == Platform::Geminilake; }

uint32_t xe2_value(const pattable::Entry& e) { return xe2_pat(e.no_promote, e.compression, e.l3_class, e.l3_policy, e.l4_policy, e.coherency); }

}  // namespace

bool IntelMemPat::table(const IntelMemDevice& d, bool media_gt, PatWrite (&out)[kMaxWrites], uint32_t* count) {
  *count = 0;
  const uint32_t v = d.graphics_version;
  const Platform p = d.platform;
  uint32_t n = 0;
  auto add = [&](uint32_t offset, uint32_t value) { if (n < kMaxWrites) out[n++] = {offset, value}; };
  auto bytes = [](const uint32_t (&t)[8], uint32_t first) { return t[first] | (t[first + 1] << 8) | (t[first + 2] << 16) | (t[first + 3] << 24); };
  if (v < 800 || (v >= 1000 && v < 1100)) return false;
  if (v < 1000) {
    const uint32_t (&t)[8] = chv_class(p) ? kChv : skylake_class(p) ? kSkylake : kBroadwell;
    add(kGen8PatLow, bytes(t, 0));
    add(kGen8PatHigh, bytes(t, 4));
  } else if (v < 1200) {
    for (uint32_t i = 0; i < 8; ++i) add(kGen11PatIndex + 4 * i, kSkylake[i]);
  } else if (p == Platform::PonteVecchio) {
    for (uint32_t i = 0; i < 8; ++i) add(kGen12PatIndex + 4 * i, kPvc[i]);
  } else if (v < 1270) {
    if (p == Platform::XeHpSdv) return false;   // not in the document's table
    for (uint32_t i = 0; i < 8; ++i) add(kGen12PatIndex + 4 * i, kGen12[i]);
  } else if (v < 2000) {
    for (uint32_t i = 0; i < 5; ++i) add(kGen12PatIndex + 4 * i, kMtl[i]);
  } else {
    const bool xe3 = v >= 3000, xe3p = v >= 3500;
    const uint32_t limit = v == 2001 ? 28 : 32;   // 20.01: only the first 28 entries
    for (const pattable::Entry& e : pattable::kXe2) {
      if (e.index >= limit || (e.xe3_only && !xe3) || (e.xe3p_only && !xe3p)) continue;
      add(e.index < 8 ? kGen12PatIndex + 4u * e.index : kXe2PatIndexHigh + 4u * (e.index - 8u), xe2_value(e));
    }
    if (!media_gt) {
      add(kPatAts, xe2_value(pattable::kPatAts));
      if (platform_info(p).discrete) add(kPatPta, xe2_value(pattable::kPatPta));
    }
  }
  *count = n;
  return true;
}

MemStatus IntelMemPat::program(IntelMemUncore& uncore, IntelMemMcr* mcr) {
  PatWrite writes[kMaxWrites];
  uint32_t count = 0;
  const IntelMemDevice& d = uncore.device();
  if (!table(d, uncore.media_gt(), writes, &count)) [[unlikely]] return MemStatus::Unsupported;
  const bool multicast = d.graphics_version >= 1250 && !uncore.media_gt();
  if (multicast && !mcr) [[unlikely]] return MemStatus::NotReady;
  for (uint32_t i = 0; i < count; ++i) {
    const PatWrite& w = writes[i];
    if (multicast) {
      const MemStatus st = mcr->write_multicast(w.offset, w.value);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    } else if (!uncore.write32(w.offset, w.value)) [[unlikely]] {
      return MemStatus::NoWake;
    }
  }
  return MemStatus::Ok;
}

uint32_t IntelMemPat::index_for(const IntelMemDevice& d, CacheLevel cache) {
  const uint32_t v = d.graphics_version;
  uint32_t uc = 3, cached = 0, wt = 2;
  if (v < 1200) cached = 4;
  else if (d.platform == Platform::PonteVecchio) uc = 0, cached = 3, wt = 2;
  else if (v >= 2000) uc = 3, cached = 2, wt = 15;
  else if (v >= 1270) uc = 2, cached = 3, wt = 1;
  return cache == CacheLevel::Uncached ? uc : cache == CacheLevel::Cached ? cached : wt;
}

uint32_t IntelMemPat::directory_index(const IntelMemDevice& d) { return d.platform == Platform::PonteVecchio ? 3u : 0u; }

}  // namespace hardware::intel_mem
