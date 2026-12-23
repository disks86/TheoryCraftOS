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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint64_t kDmaLimit = 1ull << 46;   // 4.4

bool local_memory(const XeHpgIdentity& identity) { return facts(identity.entry->family).local_memory; }

}  // namespace

XeHpgStatus ggtt_config(const XeHpgIdentity& identity, uint64_t scratch, intel_mem::GgttConfig* out) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool local = local_memory(identity);
  const uint64_t alignment = local ? kLocalPage : 4096;
  if ((scratch & (alignment - 1)) != 0 || scratch >= kDmaLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::GgttConfig c;
  c.entries = kGgttEntries;
  c.mappable_bytes = 0;          // no GGTT aperture: BAR 2 is local memory (DG2) or the stolen window (Meteor Lake), 4.1
  c.scratch_bus = scratch;
  c.scratch_local = local;
  c.use_scratch = true;
  c.guc = true;
  c.wopcm_bytes = kWopcmBytes;
  c.wc_mapping = false;          // the GTT half of BAR 0 is mapped uncached (4.1, 9.3)
  c.guc_running = false;         // invalidate_ggtt() below is the family's flush
  *out = c;
  return XeHpgStatus::Ok;
}

XeHpgStatus ggtt_placement(const XeHpgIdentity& identity, uint64_t bytes, bool local, intel_mem::GgttPlacement* out, uint64_t* rounded) {
  if (!identity.valid() || bytes == 0 || bytes > kGgttGucTop) [[unlikely]] return XeHpgStatus::BadArgument;
  if (local && !local_memory(identity)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t granule = local ? kLocalPage : 4096;
  intel_mem::GgttPlacement p;
  p.mappable = false;
  p.guc = true;
  p.alignment = granule;
  *out = p;
  *rounded = (bytes + granule - 1) & ~(granule - 1);
  return XeHpgStatus::Ok;
}

XeHpgStatus ggtt_entry(const XeHpgIdentity& identity, uint64_t address, bool local, intel_mem::CacheLevel cache, uint64_t* entry) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (local && !local_memory(identity)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (address >= kDmaLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::GgttPage page;
  page.address = address;
  page.local = local;
  page.cache = cache;
  return from_mem_status(intel_mem::ggtt_encode(identity.mem(), page, entry));
}

XeHpgStatus invalidate_ggtt(intel_mem::IntelMemUncore& primary, intel_mem::IntelMemUncore* media, IXeHpgGucTlb* guc) {
  if (guc) {
    XeHpgStatus st = guc->invalidate_ggtt(GtKind::Primary);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    if (media) {
      st = guc->invalidate_ggtt(GtKind::Media);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
    return XeHpgStatus::Ok;
  }
  if (!primary.write32(kGucTlbInvCr, 1)) [[unlikely]] return XeHpgStatus::NoWake;
  if (media && !media->write32(kGucTlbInvCr, 1)) [[unlikely]] return XeHpgStatus::NoWake;
  return XeHpgStatus::Ok;
}

intel_mem::PpgttOptions ppgtt_options(const XeHpgIdentity&) {
  intel_mem::PpgttOptions o;
  o.scratch = intel_mem::ScratchKind::Page;   // Wa_22014953428 on DG2-G10/G12; harmless and kept on every part of the family
  o.legacy_32bit = false;
  o.tables_below_4g = false;
  return o;
}

bool ppgtt_page_size_ok(const XeHpgIdentity& identity, intel_mem::PageSize size, bool local) {
  if (!local) return true;
  if (!identity.valid() || !local_memory(identity)) return false;
  return size != intel_mem::PageSize::Size4K;
}

XeHpgStatus ppgtt_map(const XeHpgIdentity& identity, intel_mem::IntelMemPpgtt& ppgtt, uint64_t address, uint64_t physical, uint64_t bytes,
                      const intel_mem::PpgttMapping& mapping, intel_mem::PageSize size) {
  if (!identity.valid() || !ppgtt_page_size_ok(identity, size, mapping.local)) [[unlikely]] return XeHpgStatus::BadArgument;
  return from_mem_status(ppgtt.map(address, physical, bytes, mapping, size));
}

PatTable expected_pat(const XeHpgIdentity& identity) {
  PatTable t;
  if (!identity.valid()) return t;
  if (identity.dg2_class()) {
    const uint32_t v[4] = {3, 1, 2, 0};
    for (uint32_t x : v) t.values[t.count++] = x;
  } else {
    const uint32_t v[5] = {0x0, 0x4, 0xc, 0x2, 0x3};
    for (uint32_t x : v) t.values[t.count++] = x;
  }
  return t;
}

uint32_t pat_index(const XeHpgIdentity& identity, PatUse use) {
  static constexpr uint32_t kDg2[4] = {0, 0, 1, 3};      // Normal, CpuCached (write-back is coherent on DG2's PCIe path), Scanout, Uncached
  static constexpr uint32_t kMtl[4] = {0, 3, 1, 2};
  const uint32_t i = static_cast<uint32_t>(use) & 3u;
  return identity.valid() && identity.dg2_class() ? kDg2[i] : kMtl[i];
}

XeHpgStatus program_pat(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool media = uncore.media_gt();
  const PatTable want = expected_pat(identity);
  // IntelMemPat's table must be the one of 9.5 (every index the family uses; entries above are not used by this family).
  intel_mem::PatWrite writes[intel_mem::IntelMemPat::kMaxWrites];
  uint32_t count = 0;
  if (!intel_mem::IntelMemPat::table(identity.mem(), media, writes, &count)) [[unlikely]] return XeHpgStatus::Invalid;
  for (uint32_t i = 0; i < want.count; ++i) {
    const uint32_t offset = intel_mem::IntelMemPat::kGen12PatIndex + 4 * i;
    bool found = false;
    for (uint32_t k = 0; k < count; ++k)
      if (writes[k].offset == offset) found = writes[k].value == want.values[i];
    if (!found) [[unlikely]] return XeHpgStatus::Invalid;
  }
  // 9.5: MCR registers on DG2 and on the Meteor Lake media GT, plain registers on the Meteor Lake primary GT. IntelMemPat::program
  // multicasts on the primary GT from 12.50 on and writes the media GT plainly, which is the other way round on Meteor Lake (see the
  // integration requests), so the writes are made here.
  const bool multicast = identity.dg2_class() || media;
  for (uint32_t i = 0; i < want.count; ++i) {
    const uint32_t offset = intel_mem::IntelMemPat::kGen12PatIndex + 4 * i;
    if (multicast) {
      const intel_mem::MemStatus st = mcr.write_multicast(offset, want.values[i]);
      if (st != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(st);
    } else if (!uncore.write32(offset, want.values[i])) [[unlikely]] {
      return XeHpgStatus::NoWake;
    }
  }
  for (uint32_t i = 0; i < want.count; ++i) {
    const uint32_t offset = intel_mem::IntelMemPat::kGen12PatIndex + 4 * i;
    uint32_t back = 0;
    if (multicast) {
      const intel_mem::MemStatus st = mcr.read(offset, &back);
      if (st != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(st);
    } else if (!uncore.read32(offset, &back)) [[unlikely]] {
      return XeHpgStatus::NoWake;
    }
    if (back == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
    if (back != want.values[i]) [[unlikely]] return XeHpgStatus::Invalid;
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus invalidate_engine_tlbs(const XeHpgEngineList& engines, uint32_t awake, intel_mem::IntelMemTlb& tlb) {
  if (engines.count < 32 && (awake >> engines.count) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::EngineInstance list[kMaxEngines];
  uint32_t n = 0;
  for (uint32_t i = 0; i < engines.count; ++i) {
    if ((awake & (1u << i)) == 0) continue;
    list[n++] = {engines.engines[i].engine_class, engines.engines[i].instance};
  }
  if (n == 0) return XeHpgStatus::Ok;
  return from_mem_status(tlb.invalidate_ppgtt(ArrayView<const intel_mem::EngineInstance>(list, n)));
}

}  // namespace hardware::intel_xehpg
