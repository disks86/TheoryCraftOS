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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Memory.hpp"

namespace hardware::intel_gen8 {

using namespace intel_mem;

MemStatus gen8_probe_stolen(const IntelMemDevice& device, IntelMemUncore& uncore, driver::IRegisterSpace& config, uint64_t aperture_bytes,
                            bool virtualized, StolenLayout* out) {
  if (device.graphics_version != 800) [[unlikely]] return MemStatus::BadArgument;
  StolenSources sources;
  sources.device = &config;
  sources.aperture_bytes = aperture_bytes;
  sources.virtualized = virtualized;
  return probe_stolen(device, uncore, sources, out);
}

GgttConfig gen8_ggtt_config(const StolenLayout& layout, uint64_t aperture_bytes, uint64_t scratch_bus, uint64_t preserve_start, uint64_t preserve_bytes) {
  GgttConfig config;
  config.entries = layout.ggtt_entries;
  config.mappable_bytes = aperture_bytes < layout.ggtt_bytes ? aperture_bytes : layout.ggtt_bytes;
  config.scratch_bus = scratch_bus;
  config.use_scratch = true;
  config.wc_mapping = true;
  config.preserve_start = preserve_start;
  config.preserve_bytes = preserve_bytes;
  return config;
}

MemStatus gen8_invalidate_tlbs(IntelMemTlb& tlb, const Gen8DeviceInfo& device, Gen8EngineMask awake) {
  EngineInstance engines[kGen8EngineCount];
  uint32_t count = 0;
  for (uint32_t e = 0; e < kGen8EngineCount; ++e) {
    const Gen8Engine engine = static_cast<Gen8Engine>(e);
    if ((awake & engine_bit(engine)) == 0) continue;
    if (!gen8_has_engine(device, engine)) [[unlikely]] return MemStatus::BadArgument;
    const Gen8EngineInfo& info = gen8_engine_info(engine);
    engines[count++] = EngineInstance{info.engine_class, info.instance};
  }
  if (count == 0) return MemStatus::Ok;
  return tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(engines, count));
}

// ---------------------------------------------------------------- IntelGen8AddressSpace

IntelGen8AddressSpace::IntelGen8AddressSpace(const Gen8DeviceInfo& device, const IntelMemDevice& mem_device, allocators::IAllocator& allocator)
    : cherryview_(device.platform == Gen8Platform::Cherryview), tables_(mem_device, allocator) {}

MemStatus IntelGen8AddressSpace::initialize() {
  ready_ = false;
  PpgttOptions options;
  options.scratch = ScratchKind::Page;
  options.legacy_32bit = cherryview_;   // Cherryview: three levels, the four directories made at once (9.3)
  // 9.3: table pages must lie below 2^39; device memory from allocate_device is reachable by the device (39-bit DMA, 1.3).
  options.tables_below_4g = false;
  const MemStatus status = tables_.initialize(options);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (tables_.levels() != (cherryview_ ? 3u : 4u)) [[unlikely]] return MemStatus::Invalid;
  ready_ = true;
  return MemStatus::Ok;
}

bool IntelGen8AddressSpace::range_ok(uint64_t address, uint64_t bytes, uint64_t* start) const {
  uint64_t plain = 0;
  if (!gen8_decanonical(address, &plain)) [[unlikely]] return false;
  const uint64_t space = space_bytes();
  if (bytes == 0 || plain >= space || bytes > space - plain) [[unlikely]] return false;
  if (((plain | bytes) & 0xFFFu) != 0) [[unlikely]] return false;
  *start = plain;
  return true;
}

MemStatus IntelGen8AddressSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache, bool read_only) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  uint64_t start = 0;
  if (!range_ok(address, bytes, &start)) [[unlikely]] return MemStatus::BadArgument;
  // 9.3: page addresses are bits 38:12 (39-bit DMA).
  if ((physical & 0xFFFu) != 0 || physical >= (1ull << 39) || bytes > (1ull << 39) - physical) [[unlikely]] return MemStatus::BadArgument;
  PpgttMapping mapping;
  mapping.cache = cache;
  mapping.pat_index = static_cast<int16_t>(gen8_pat_index(cache));
  mapping.read_only = read_only;
  return tables_.map(start, physical, bytes, mapping, PageSize::Size4K);
}

MemStatus IntelGen8AddressSpace::unmap(uint64_t address, uint64_t bytes) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  uint64_t start = 0;
  if (!range_ok(address, bytes, &start)) [[unlikely]] return MemStatus::BadArgument;
  return tables_.unmap(start, bytes);
}

Optional<uint64_t> IntelGen8AddressSpace::translate(uint64_t address) const {
  uint64_t plain = 0;
  if (!ready_ || !gen8_decanonical(address, &plain) || plain >= space_bytes()) return {};
  return tables_.translate(plain);
}

bool IntelGen8AddressSpace::pte(uint64_t address, uint64_t* entry) const {
  uint64_t plain = 0;
  if (!ready_ || !gen8_decanonical(address, &plain) || plain >= space_bytes()) [[unlikely]] return false;
  uint32_t level = 0;
  return tables_.entry_for(plain, entry, &level);
}

bool IntelGen8AddressSpace::context_pdps(uint64_t (&pdp)[4]) const {
  if (!ready_) [[unlikely]] return false;
  if (!cherryview_) {
    pdp[0] = tables_.root();
    pdp[1] = pdp[2] = pdp[3] = 0;
    return true;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (!tables_.pdp(i, &pdp[i])) [[unlikely]] return false;
  }
  return true;
}

}  // namespace hardware::intel_gen8
