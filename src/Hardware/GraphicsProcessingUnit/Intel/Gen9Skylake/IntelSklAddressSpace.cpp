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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAddressSpace.hpp"

namespace hardware::intel_skl {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;
using intel_mem::PageSize;

CachePolicy cache_policy(const IntelSklIdentity& identity, ObjectKind kind, bool write_combined) {
  // 9.3: PAT 4 = WB LLC+eLLC (cached), 3 = uncached, 2 = WB eLLC override ("write-through/display"). On LP the table only carries the
  // snoop bit, set in entries 0 and 4 to 7: index 4 is the snooped (coherent) one, 3 and 2 are not snooped.
  // 9.4: MOCS 0x00 uncached, 0x02 "follow the page table" for external buffers, 0x04 cached for everything else.
  constexpr CachePolicy kPolicies[4] = {
      {CacheLevel::Cached, 4, 0x04, false},     // Default
      {CacheLevel::Cached, 4, 0x02, false},     // External
      {CacheLevel::Uncached, 3, 0x02, false},   // Scanout: the display does not snoop the LLC
      {CacheLevel::Uncached, 3, 0x00, false},   // Uncached
  };
  CachePolicy p = kPolicies[static_cast<uint8_t>(kind) & 3u];
  // 9.5: LP parts have no LLC; CPU writes must be flushed before the GPU reads unless the object is mapped write-combined or the GPU
  // snoops it (PAT 4 on LP snoops the CPU caches, so only the uncached kinds need the flush there).
  p.cpu_flush = identity.lp() && !write_combined && p.cache == CacheLevel::Uncached;
  return p;
}

IntelSklAddressSpace::IntelSklAddressSpace(const IntelSklIdentity& identity, allocators::IAllocator& allocator, bool allow_64k)
    : identity_(identity), ppgtt_(identity.mem_device(), allocator), allow_64k_(allow_64k) {}

MemStatus IntelSklAddressSpace::initialize() {
  const intel_mem::IntelMemDevice device = identity_.mem_device();
  if (device.graphics_version < 900 || device.graphics_version >= 1000) [[unlikely]] return MemStatus::Unsupported;
  intel_mem::PpgttOptions options;
  options.scratch = intel_mem::ScratchKind::Page;   // 9.2: unused entries never left non-present
  options.legacy_32bit = false;                     // 4-level, addressing mode 3
  const MemStatus st = ppgtt_.initialize(options);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (ppgtt_.levels() != 4) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

PageSize IntelSklAddressSpace::best_page_size(uint64_t address, uint64_t physical, uint64_t bytes) {
  const bool aligned = ((address | physical | bytes) & (k64KiB - 1)) == 0;
  return aligned && bytes != 0 ? PageSize::Size64K : PageSize::Size4K;
}

PageSize IntelSklAddressSpace::page_size_for(uint64_t address, uint64_t physical, uint64_t bytes) const {
  return allow_64k_ ? best_page_size(address, physical, bytes) : PageSize::Size4K;
}

MemStatus IntelSklAddressSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, ObjectKind kind, PageSize size, bool read_only) {
  if (size == PageSize::Size2M || size == PageSize::Size1G) [[unlikely]] return MemStatus::Unsupported;
  if (size == PageSize::Size64K && !allow_64k_) [[unlikely]] return MemStatus::Unsupported;   // 15.8 rule 2: a vGPU without bit 4
  if (static_cast<uint8_t>(kind) > static_cast<uint8_t>(ObjectKind::Uncached)) [[unlikely]] return MemStatus::BadArgument;
  const CachePolicy policy = cache_policy(identity_, kind);
  intel_mem::PpgttMapping mapping;
  mapping.cache = policy.cache;
  mapping.pat_index = static_cast<int16_t>(policy.pat_index);
  mapping.read_only = read_only;
  return ppgtt_.map(address, physical, bytes, mapping, size);
}

}  // namespace hardware::intel_skl
