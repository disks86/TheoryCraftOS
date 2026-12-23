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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostMmu.hpp"

namespace hardware::mali_bifrost {

namespace {

driver::PageTableShape four_levels() {
  driver::PageTableShape s;
  s.levels = 4;
  for (uint32_t level = 0; level < 4; ++level) s.index_bits[level] = 9;
  s.page_shift = 12;
  s.entry_bytes = 8;
  return s;
}

uint32_t fls64(uint64_t value) { return value ? 64u - static_cast<uint32_t>(__builtin_clzll(value)) : 0u; }

uint64_t attribute_index(uint64_t flags) { return (flags & map_flag::kCached) ? 1u : 0u; }

}  // namespace

// --- Mali LPAE

driver::PageTableShape MaliLpaeFormat::shape() { return four_levels(); }

uint64_t MaliLpaeFormat::table_entry(uint64_t table_bus_address, uint32_t) const { return (table_bus_address & lpae::kAddressMask) | lpae::kTable; }

uint64_t MaliLpaeFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  uint64_t entry = (physical & lpae::kAddressMask) | lpae::kLeaf | attribute_index(flags) << lpae::kAttrIndexShift | lpae::kShareOuter;
  entry |= (flags & map_flag::kRead) ? lpae::kRead : 0;
  entry |= (flags & map_flag::kWrite) ? lpae::kWrite : 0;
  entry |= (flags & map_flag::kExecute) ? 0 : lpae::kExecuteNever;
  return entry;
}

bool MaliLpaeFormat::present(uint64_t entry, uint32_t) const { return (entry & lpae::kTypeMask) != 0; }
bool MaliLpaeFormat::is_block(uint64_t entry, uint32_t level) const { return level < 3 && (entry & lpae::kTypeMask) == lpae::kLeaf; }
uint64_t MaliLpaeFormat::table_address(uint64_t entry, uint32_t) const { return entry & lpae::kAddressMask; }
uint64_t MaliLpaeFormat::leaf_address(uint64_t entry, uint32_t) const { return entry & lpae::kAddressMask; }

void MaliLpaeFormat::entries_written(ConstByteView entries, bool) const {
  // Without a coherent walk the GPU reads the tables from memory: every entry written (and every fresh, empty table) is cleaned out of the CPU's caches.
  if (!coherent_) driver::dma_clean(entries);
}

// --- AArch64 4K

driver::PageTableShape MaliAarch64Format::shape() { return four_levels(); }

uint64_t MaliAarch64Format::table_entry(uint64_t table_bus_address, uint32_t) const { return (table_bus_address & aarch64::kAddressMask) | aarch64::kTable; }

uint64_t MaliAarch64Format::leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const {
  uint64_t entry = (physical & aarch64::kAddressMask) | (level == 3 ? aarch64::kPage : aarch64::kBlock) | aarch64::kAccessFlag | aarch64::kShareOuter |
                   aarch64::kApUnprivileged | attribute_index(flags) << aarch64::kAttrIndexShift;
  entry |= (flags & map_flag::kWrite) ? 0 : aarch64::kApReadOnly;
  entry |= (flags & map_flag::kExecute) ? 0 : (aarch64::kPrivilegedExecuteNever | aarch64::kUnprivilegedExecuteNever);
  return entry;
}

bool MaliAarch64Format::present(uint64_t entry, uint32_t) const { return (entry & aarch64::kValid) != 0; }
bool MaliAarch64Format::is_block(uint64_t entry, uint32_t level) const { return level < 3 && (entry & aarch64::kTypeMask) == aarch64::kBlock; }
uint64_t MaliAarch64Format::table_address(uint64_t entry, uint32_t) const { return entry & aarch64::kAddressMask; }
uint64_t MaliAarch64Format::leaf_address(uint64_t entry, uint32_t) const { return entry & aarch64::kAddressMask; }

void MaliAarch64Format::entries_written(ConstByteView entries, bool) const {
  if (!coherent_) driver::dma_clean(entries);
}

// --- Address-space values

AsSetup lpae_setup(uint64_t root, bool coherent) {
  AsSetup setup;
  setup.transtab = (root & reg::kAsTranstabLegacyBaseMask) | reg::kAsTranstabReadInner | reg::kAsTranstabAdrmodeTableWalk;
  if (coherent) setup.transtab |= reg::kAsTranstabShareOuter;
  setup.memattr = lpae::kMemattr;
  setup.transcfg = reg::kAsTranscfgAdrmodeLegacy;
  return setup;
}

uint8_t memattr_from_mair_byte(uint8_t mair, bool coherent) {
  const uint32_t outer = mair >> 4, inner = mair & 0xF;
  const bool write_back = (outer & 3) != 0 && (outer & 4) != 0 && (inner & 4) != 0;
  if (!write_back) {
    // Write-through, non-cacheable and device memory: non-cacheable, explicit allocation with no allocate bits, Midgard inner shareability.
    return static_cast<uint8_t>(reg::kMemattrMemtype.place(1) | reg::kMemattrAllocSel.place(3) | reg::kMemattrShare.place(0));
  }
  // Midgard-inner shareability without coherency: the hardware does not allow inner/outer shareable write-back memory when coherency is off.
  return static_cast<uint8_t>(reg::kMemattrMemtype.place(2) | reg::kMemattrAllocSel.place(3) | (inner & reg::kMemattrAllocW) | (inner & reg::kMemattrAllocR) |
                              reg::kMemattrShare.place(coherent ? 1 : 0));
}

uint64_t memattr_from_mair(uint64_t mair, bool coherent) {
  uint64_t out = 0;
  for (uint32_t byte = 0; byte < 8; ++byte) out |= uint64_t{memattr_from_mair_byte(static_cast<uint8_t>(mair >> (8 * byte)), coherent)} << (8 * byte);
  return out;
}

AsSetup aarch64_setup(uint64_t root, uint32_t va_bits, bool coherent) {
  AsSetup setup;
  setup.transtab = root & reg::kAsTranstabAarch64BaseMask;
  // INA_BITS is 55 minus the input address bits; a feature register that reads nothing sensible is taken as the 48 bits the tables cover.
  const uint32_t bits = va_bits >= 32 && va_bits <= 48 ? va_bits : 48;
  setup.transcfg = reg::kAsTranscfgAdrmodeAarch644k | uint64_t{55 - bits} << reg::kAsTranscfgInaBitsShift | reg::kAsTranscfgPtwMemattr.place(2) |
                   reg::kAsTranscfgPtwRa;
  if (coherent) setup.transcfg |= reg::kAsTranscfgPtwSh.place(2);
  setup.memattr = memattr_from_mair(aarch64::kMair, coherent);
  return setup;
}

uint64_t lock_region(uint64_t start, uint64_t bytes) {
  if (bytes == 0) bytes = 1;
  const uint64_t last = bytes - 1 > UINT64_MAX - start ? UINT64_MAX : start + (bytes - 1);
  uint32_t width = fls64(start ^ last);
  width = width < reg::kLockRegionMinLog2 ? reg::kLockRegionMinLog2 : width;
  width = width > reg::kLockRegionMaxLog2 ? reg::kLockRegionMaxLog2 : width;
  const uint32_t w = width - 1;   // the field value: log2(size) - 1, 14 to 47
  return (start & ~((uint64_t{1} << w) - 1)) | w;
}

// --- Commands

MmuStatus MaliBifrostMmuHw::wait_idle(uint32_t as) {
  const bool idle = registers_.poll32(reg::as(as, reg::kAsStatus), 1u, 0, time_, mmu_timing::kIdleTimeoutUs, mmu_timing::kIdleIntervalUs);
  return idle ? MmuStatus::Ok : MmuStatus::Timeout;
}

MmuStatus MaliBifrostMmuHw::command(uint32_t as, uint32_t value) {
  if (wait_idle(as) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  registers_.write32(reg::as(as, reg::kAsCommand), value);
  return MmuStatus::Ok;
}

MmuStatus MaliBifrostMmuHw::lock(uint32_t as, uint64_t start, uint64_t bytes) {
  if (wait_idle(as) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  registers_.write64_split(reg::as(as, reg::kAsLockaddrLo), lock_region(start, bytes));
  registers_.write32(reg::as(as, reg::kAsCommand), reg::kAsCommandLock);
  return MmuStatus::Ok;
}

MmuStatus MaliBifrostMmuHw::flush_range(uint32_t as, uint64_t start, uint64_t bytes, uint32_t operation) {
  if (lock(as, start, bytes) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  if (command(as, operation) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  return wait_idle(as);
}

MmuStatus MaliBifrostMmuHw::unlock_range(uint32_t as, uint64_t start, uint64_t bytes) {
  if (wait_idle(as) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  registers_.write64_split(reg::as(as, reg::kAsLockaddrLo), lock_region(start, bytes));
  registers_.write32(reg::as(as, reg::kAsCommand), reg::kAsCommandUnlock);
  return wait_idle(as);
}

MmuStatus MaliBifrostMmuHw::enable(uint32_t as, const AsSetup& setup) {
  if (flush_range(as, 0, uint64_t{1} << reg::kLockRegionMaxLog2, reg::kAsCommandFlushMem) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  registers_.write64_split(reg::as(as, reg::kAsTranstabLo), setup.transtab);
  registers_.write64_split(reg::as(as, reg::kAsMemattrLo), setup.memattr);
  registers_.write64_split(reg::as(as, reg::kAsTranscfgLo), setup.transcfg);
  if (command(as, reg::kAsCommandUpdate) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  return wait_idle(as);
}

MmuStatus MaliBifrostMmuHw::disable(uint32_t as) {
  if (flush_range(as, 0, uint64_t{1} << reg::kLockRegionMaxLog2, reg::kAsCommandFlushMem) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  registers_.write64_split(reg::as(as, reg::kAsTranstabLo), 0);
  registers_.write64_split(reg::as(as, reg::kAsMemattrLo), 0);
  registers_.write32(reg::as(as, reg::kAsTranscfgLo), reg::kAsTranscfgAdrmodeUnmapped);
  registers_.write32(reg::as(as, reg::kAsTranscfgHi), 0);
  if (command(as, reg::kAsCommandUpdate) != MmuStatus::Ok) [[unlikely]] return MmuStatus::Timeout;
  return wait_idle(as);
}

MaliBifrostMmuHw::Fault MaliBifrostMmuHw::read_fault(uint32_t as) {
  Fault fault;
  fault.status = registers_.read32(reg::as(as, reg::kAsFaultstatus));
  fault.address = registers_.read64_split(reg::as(as, reg::kAsFaultaddressLo));
  return fault;
}

}  // namespace hardware::mali_bifrost
