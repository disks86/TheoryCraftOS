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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"

namespace hardware::intel_icl {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

MemStatus probe_memory(const IclDevice& device, intel_mem::IntelMemUncore& uncore, const IclBusResources& bus, IclMemoryLayout* out) {
  if (!device.valid() || bus.config == nullptr || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (bus.bar0_bytes != kBar0Bytes) [[unlikely]] return MemStatus::BadArgument;
  // GGMS (bits 7:6): the PTE array is (1 << GGMS) MiB, 0 = none. It lives in the upper 8 MiB of BAR 0, so GGMS 3 is the largest.
  const uint32_t control = bus.config->read16(kGmchControl);
  if (control == 0xFFFFu) [[unlikely]] return MemStatus::Dead;
  const uint32_t ggms = (control >> 6) & 3u;
  if (ggms == 0) [[unlikely]] return MemStatus::Invalid;
  intel_mem::StolenSources sources;
  sources.device = bus.config;
  IclMemoryLayout layout;
  const MemStatus s = intel_mem::probe_stolen(device.mem, uncore, sources, &layout.stolen);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (layout.stolen.gtt_bytes == 0 || layout.stolen.gtt_bytes > kGttWindowBytes) [[unlikely]] return MemStatus::Invalid;
  if (layout.stolen.ggtt_entries * kGgttEntryBytes > kGttWindowBytes) [[unlikely]] return MemStatus::Invalid;
  const uint64_t space = layout.stolen.ggtt_bytes;
  layout.aperture_bytes = bus.bar2_bytes < space ? bus.bar2_bytes : space;
  // Section 4: the usable stolen range is [BDSM, reserved base), and its first page is best left unused.
  const uint64_t usable = layout.stolen.allocatable_bytes();
  if (usable > kStolenPage) {
    layout.stolen_first_usable = layout.stolen.stolen_base + kStolenPage;
    layout.stolen_usable_bytes = usable - kStolenPage;
  }
  *out = layout;
  return MemStatus::Ok;
}

intel_mem::GgttConfig ggtt_config(const IclMemoryLayout& layout, uint64_t scratch_bus, uint64_t fb_start, uint64_t fb_bytes, bool guc) {
  intel_mem::GgttConfig c;
  c.entries = layout.stolen.ggtt_entries;
  c.mappable_bytes = layout.aperture_bytes;
  c.scratch_bus = scratch_bus;
  c.use_scratch = true;
  c.wc_mapping = false;   // 4: the hardware drops bursts wider than 64 bits; plain uncached stores, no flush through 0x101008
  c.guc = guc;
  c.wopcm_bytes = guc ? kWopcmBytes : 0;
  c.guc_running = guc;
  if (fb_bytes != 0) {
    c.preserve_start = fb_start;
    c.preserve_bytes = fb_bytes;
  }
  return c;
}

uint32_t pat_index(CacheLevel cache) {
  // 9.1: cached objects PAT index 4 (bit 7), uncached 3 (bits 3 and 4), write-through/display 2 (bit 4).
  switch (cache) {
    case CacheLevel::Cached: return 4;
    case CacheLevel::Uncached: return 3;
    case CacheLevel::DisplayWriteThrough: return 2;
  }
  return 3;
}

uint64_t ppgtt_limit(IclPlatform platform) { return uint64_t{1} << platform_facts(platform).ppgtt_address_bits; }

IntelIclPpgtt::IntelIclPpgtt(const IclDevice& device, allocators::IAllocator& allocator)
    : tables_(device.mem, allocator), limit_(ppgtt_limit(device.platform())) {}

MemStatus IntelIclPpgtt::initialize() {
  intel_mem::PpgttOptions options;
  options.scratch = intel_mem::ScratchKind::Page;   // 9.1: unused entries point at a scratch page or table
  const MemStatus s = tables_.initialize(options);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (tables_.levels() != 4) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

MemStatus IntelIclPpgtt::map(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache, intel_mem::PageSize size, bool read_only) {
  if (read_only) [[unlikely]] return MemStatus::BadArgument;
  if (bytes == 0 || address >= limit_ || bytes > limit_ - address) [[unlikely]] return MemStatus::BadArgument;
  if (!dma_range_ok(physical, bytes)) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::PpgttMapping mapping;
  mapping.cache = cache;
  mapping.pat_index = static_cast<int16_t>(pat_index(cache));
  return tables_.map(address, physical, bytes, mapping, size);
}

MemStatus IntelIclPpgtt::unmap(uint64_t address, uint64_t bytes) {
  if (bytes == 0 || address >= limit_ || bytes > limit_ - address) [[unlikely]] return MemStatus::BadArgument;
  return tables_.unmap(address, bytes);
}

bool tlb_register(const IclTopology& topology, IclEngine engine, uint32_t* offset) {
  if (!topology.has(engine)) [[unlikely]] return false;
  switch (engine) {
    case IclEngine::Rcs0: *offset = 0x4260; return true;
    case IclEngine::Bcs0: *offset = 0x426C; return true;
    case IclEngine::Vecs0: *offset = 0x4270; return true;
    case IclEngine::Vcs0: *offset = 0x4264; return true;
    case IclEngine::Vcs2: *offset = topology.has(IclEngine::Vcs0) ? 0x4268 : 0x4264; return true;
  }
  return false;
}

MemStatus invalidate_tlbs(intel_mem::IntelMemTlb& tlb, const IclTopology& topology) {
  // intel_mem numbers the two video registers by instance 0 and 1; the Gen11 boxes are VCS0 and VCS2 (see tlb_register()).
  intel_mem::EngineInstance awake[kIclEngineCount];
  uint32_t count = 0;
  uint8_t video_slot = 0;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    const IclEngine engine = static_cast<IclEngine>(i);
    if (!topology.has(engine)) continue;
    const IclEngineInfo& info = engine_info(engine);
    intel_mem::EngineInstance e;
    e.engine_class = info.engine_class;
    e.instance = info.engine_class == intel_mem::EngineClass::Video ? video_slot++ : info.instance;
    awake[count++] = e;
  }
  return tlb.invalidate_ppgtt(ArrayView<const intel_mem::EngineInstance>(awake, count));
}

MemStatus apply_gtt_workarounds(intel_mem::IntelMemUncore& uncore) {
  // (no 64 KiB GAMW bit from gen 11; "uses 2 MiB pages" is what selects the value 0 in intel_mem)
  return intel_mem::IntelMemQuirks::apply_gtt_workarounds(uncore, false, true);
}

}  // namespace hardware::intel_icl
