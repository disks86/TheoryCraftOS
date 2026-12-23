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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::CacheLevel;
using intel_mem::EngineClass;
using intel_mem::MemStatus;

XeLpBarLayout bar_layout(const XeLpFeatures& features) {
  XeLpBarLayout b;
  b.register_bytes = features.discrete ? 4 * kMiB : 2 * kMiB;
  b.bar2_local_memory = features.local_memory;
  return b;
}

MemStatus decode_gmch(uint32_t control, XeLpGmch* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if ((control & 0xFFFFu) == 0xFFFFu) [[unlikely]] return MemStatus::Dead;
  XeLpGmch g;
  g.ggms = (control >> 6) & 3u;
  g.gms = (control >> 8) & 0xFFu;
  if (g.ggms == 0) [[unlikely]] return MemStatus::Invalid;   // no GGTT: nothing a driver can run on
  g.gtt_bytes = (uint64_t{1} << g.ggms) * kMiB;
  g.ggtt_entries = g.gtt_bytes / 8;
  g.ggtt_address_space = g.ggtt_entries * 4096;
  *out = g;
  return MemStatus::Ok;
}

MemStatus decode_dg1_local_memory(uint64_t gsm_raw, uint64_t dsm_raw, uint64_t bar2_bytes, XeLpLocalMemory* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (gsm_raw == ~uint64_t{0} || dsm_raw == ~uint64_t{0}) [[unlikely]] return MemStatus::Dead;
  if (bar2_bytes <= kLmemReserved || (bar2_bytes & (kMiB - 1)) != 0) [[unlikely]] return MemStatus::Invalid;
  XeLpLocalMemory m;
  m.bar_bytes = bar2_bytes;
  m.gsm_base = gsm_raw & kBaseMask;
  m.dsm_base = dsm_raw & kBaseMask;
  if (m.gsm_base <= kLmemReserved || m.gsm_base > bar2_bytes) [[unlikely]] return MemStatus::Invalid;
  if (m.dsm_base < kLmemReserved || m.dsm_base >= bar2_bytes) [[unlikely]] return MemStatus::Invalid;
  m.lmem_end = m.gsm_base;
  m.stolen_start = m.dsm_base;
  m.stolen_bytes = (bar2_bytes - m.dsm_base) & ~(kMiB - 1);
  if (m.allocatable_end() <= m.lmem_start) [[unlikely]] return MemStatus::Invalid;   // no local memory left to hand out
  *out = m;
  return MemStatus::Ok;
}

namespace {

[[nodiscard]] MemStatus read64(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint64_t* value) {
  uint32_t low = 0, high = 0;
  if (!uncore.read32(offset, &low) || !uncore.read32(offset + 4, &high)) [[unlikely]] return MemStatus::NoWake;
  *value = (uint64_t{high} << 32) | low;
  return MemStatus::Ok;
}

}  // namespace

MemStatus read_dg1_local_memory(intel_mem::IntelMemUncore& uncore, uint64_t bar2_bytes, XeLpLocalMemory* out) {
  uint64_t gsm = 0, dsm = 0;
  MemStatus st = read64(uncore, kGsmBase, &gsm);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = read64(uncore, kDsmBase, &dsm);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return decode_dg1_local_memory(gsm, dsm, bar2_bytes, out);
}

MemStatus probe_memory(const XeLpIdentity& identity, intel_mem::IntelMemUncore& uncore, driver::IRegisterSpace* config, uint64_t bar2_bytes,
                       XeLpMemory* out) {
  if (out == nullptr || config == nullptr || !identity.valid()) [[unlikely]] return MemStatus::BadArgument;
  const XeLpFeatures features = features_of(identity);
  if (features.local_memory && bar2_bytes == 0) [[unlikely]] return MemStatus::BadArgument;
  XeLpMemory m;
  m.bar = bar_layout(features);
  MemStatus st = decode_gmch(config->read16(kGmchControl), &m.gmch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (features.local_memory) {
    st = read_dg1_local_memory(uncore, bar2_bytes, &m.local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    m.has_local = true;
  } else {
    m.aperture_bytes = bar2_bytes;
  }
  intel_mem::StolenSources sources;
  sources.device = config;
  sources.aperture_bytes = m.aperture_bytes;
  sources.local_memory_bytes = features.local_memory ? bar2_bytes : 0;
  st = intel_mem::probe_stolen(mem_device(identity), uncore, sources, &m.stolen);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The wave 1 probe and the Xe-LP reading of the same registers must agree.
  if (m.stolen.gtt_bytes != m.gmch.gtt_bytes || m.stolen.ggtt_entries != m.gmch.ggtt_entries) [[unlikely]] return MemStatus::Invalid;
  if (m.has_local) {
    if (!m.stolen.stolen_in_local_memory || m.stolen.stolen_base != m.local.stolen_start) [[unlikely]] return MemStatus::Invalid;
    // 4.1: stolen runs to the end of the BAR rounded down to 1 MiB. Keep the reserved area of the wave 1 probe inside it.
    m.stolen.stolen_bytes = m.local.stolen_bytes;
    if (m.stolen.reserved_bytes != 0 && m.stolen.reserved_base + m.stolen.reserved_bytes > m.stolen.stolen_end()) [[unlikely]] {
      m.stolen.stolen_usable = false;
    }
    m.stolen.stolen_usable = m.stolen.stolen_usable && m.stolen.stolen_bytes != 0;
  }
  *out = m;
  return MemStatus::Ok;
}

intel_mem::GgttConfig ggtt_config(const XeLpMemory& memory, uint64_t scratch_bus, bool scratch_local, bool guc, bool guc_running) {
  intel_mem::GgttConfig c;
  c.entries = memory.gmch.ggtt_entries;
  const uint64_t space = memory.gmch.ggtt_address_space;
  c.mappable_bytes = memory.aperture_bytes < space ? memory.aperture_bytes : space;
  c.scratch_bus = scratch_bus;
  c.scratch_local = scratch_local;
  c.use_scratch = true;
  c.guc = guc;
  c.wopcm_bytes = guc ? memory.stolen.wopcm_bytes : 0;
  c.wc_mapping = memory.bar.ggtt_write_combined;
  c.guc_running = guc_running;
  return c;
}

MemStatus ggtt_entry(const XeLpIdentity& identity, uint64_t address, bool local, uint64_t* entry) {
  if (entry == nullptr || !identity.valid()) [[unlikely]] return MemStatus::BadArgument;
  if (local && !features_of(identity).local_memory) [[unlikely]] return MemStatus::BadArgument;
  if ((address & 0xFFFu) != 0 || (address >> 46) != 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::GgttPage page;
  page.address = address;
  page.local = local;
  return intel_mem::ggtt_encode(mem_device(identity), page, entry);
}

uint32_t pat_index(CacheLevel cache) {
  switch (cache) {
    case CacheLevel::Uncached: return 3;
    case CacheLevel::Cached: return 0;
    case CacheLevel::DisplayWriteThrough: return 2;
  }
  return 3;
}

// ---------------------------------------------------------------- PPGTT

XeLpPpgtt::XeLpPpgtt(const XeLpIdentity& identity, allocators::IAllocator& allocator)
    : identity_(identity), tables_(mem_device(identity), allocator) {
  const XeLpFeatures f = features_of(identity);
  address_bits_ = f.ppgtt_bits;
  local_ok_ = f.local_memory;
}

MemStatus XeLpPpgtt::initialize() {
  if (!identity_.valid()) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = tables_.initialize();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (tables_.levels() != 4) [[unlikely]] return MemStatus::Invalid;   // 9.3: four levels on every Xe-LP part
  return MemStatus::Ok;
}

bool XeLpPpgtt::in_range(uint64_t address, uint64_t bytes) const {
  const uint64_t top = limit();
  return bytes != 0 && address < top && bytes <= top - address;
}

MemStatus XeLpPpgtt::map(uint64_t address, uint64_t physical, uint64_t bytes, const XeLpMapping& mapping, XeLpPageSize size) {
  if (!in_range(address, bytes)) [[unlikely]] return MemStatus::BadArgument;
  if (mapping.local && !local_ok_) [[unlikely]] return MemStatus::BadArgument;
  if (mapping.pat_index > 7) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::PpgttMapping m;
  m.cache = mapping.cache;
  m.pat_index = mapping.pat_index < 0 ? static_cast<int16_t>(pat_index(mapping.cache)) : mapping.pat_index;
  m.local = mapping.local;
  intel_mem::PageSize page = intel_mem::PageSize::Size4K;
  switch (size) {
    case XeLpPageSize::Size4K: page = intel_mem::PageSize::Size4K; break;
    case XeLpPageSize::Size64K: page = intel_mem::PageSize::Size64K; break;
    case XeLpPageSize::Size2M: page = intel_mem::PageSize::Size2M; break;
  }
  return tables_.map(address, physical, bytes, m, page);
}

MemStatus XeLpPpgtt::unmap(uint64_t address, uint64_t bytes) {
  if (!in_range(address, bytes)) [[unlikely]] return MemStatus::BadArgument;
  return tables_.unmap(address, bytes);
}

// ---------------------------------------------------------------- TLB

uint32_t tlb_engines(const XeLpTopology& topology, uint32_t awake, intel_mem::EngineInstance (&out)[8]) {
  uint32_t n = 0;
  if (awake & kAwakeRender) out[n++] = {EngineClass::Render, 0};
  if (awake & kAwakeCopy) out[n++] = {EngineClass::Copy, 0};
  for (uint32_t box = 0; box < 4 && n < 8; ++box)
    if ((awake & awake_video(box)) && ((topology.video >> box) & 1u)) out[n++] = {EngineClass::Video, static_cast<uint8_t>(box)};
  for (uint32_t box = 0; box < 2 && n < 8; ++box)
    if ((awake & awake_video_enhance(box)) && ((topology.video_enhance >> box) & 1u))
      out[n++] = {EngineClass::VideoEnhance, static_cast<uint8_t>(box)};
  return n;
}

MemStatus invalidate_tlbs(intel_mem::IntelMemTlb& tlb, const XeLpTopology& topology, uint32_t awake) {
  const uint32_t known = kAwakeRender | kAwakeCopy | (uint32_t{topology.video} << 8) | (uint32_t{topology.video_enhance} << 16);
  if ((awake & ~known) != 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::EngineInstance engines[8];
  const uint32_t count = tlb_engines(topology, awake, engines);
  if (count == 0) return MemStatus::Ok;   // nothing awake: no engine holds translations
  return tlb.invalidate_ppgtt(ArrayView<const intel_mem::EngineInstance>(engines, count));
}

MemStatus timestamp_clock(intel_mem::IntelMemUncore& uncore, intel_mem::GtClock* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  *out = intel_mem::GtClock{};
  const uint32_t version = uncore.device().graphics_version;
  if (version != 1200 && version != 1210) [[unlikely]] return MemStatus::BadArgument;
  return intel_mem::IntelMemClock::read(uncore, out);
}

}  // namespace hardware::intel_xelp
