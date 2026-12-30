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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSriov.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kRootLowBit = 4;    // root entry pointer bits high:4, in 64 KiB units
constexpr uint32_t kPteLowBit = 5;     // page-table entry pointer bits high:5, in 2 MiB units
constexpr uint32_t kRootShift = 16;    // log2(64 KiB)
constexpr uint32_t kPteShift = 21;     // log2(2 MiB)
constexpr uint32_t kGgttBatch = 256;   // GGTT entries handed to IntelMemGgtt::bind_raw at a time (on the stack)

constexpr uint32_t field_mask(uint32_t high, uint32_t low) { return ((high - low + 1u) >= 32u ? ~0u : ((1u << (high - low + 1u)) - 1u)) << low; }

bool sriov_part(const XeHpgIdentity& identity) { return identity.valid() && facts(identity.family()).sriov; }

}  // namespace

XeHpgStatus detect_virtual_function(driver::IRegisterSpace& bar0, bool* is_vf) {
  const uint32_t value = bar0.read32(kVfCapReg);
  if (value == 0xffffffffu) [[unlikely]] return XeHpgStatus::Dead;
  *is_vf = (value & kVfCapIsVf) != 0;
  return XeHpgStatus::Ok;
}

uint32_t sriov_total_vfs(const XeHpgIdentity& identity, uint16_t advertised) {
  if (!sriov_part(identity)) return 0;
  return advertised < kSriovMaxVfs ? advertised : kSriovMaxVfs;
}

XeHpgStatus ggtt_vf_entry(const XeHpgIdentity& identity, uint32_t vf, uint64_t* entry) {
  if (!sriov_part(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  if (vf == 0 || vf > kSriovMaxVfs) [[unlikely]] return XeHpgStatus::BadArgument;
  *entry = (uint64_t{vf} << kGgttVfShift) | kGgttPresent;
  return XeHpgStatus::Ok;
}

XeHpgStatus assign_ggtt_to_vf(const XeHpgIdentity& identity, intel_mem::IntelMemGgtt& ggtt, uint64_t address, uint64_t bytes, uint32_t vf) {
  uint64_t entry = 0;
  const XeHpgStatus st = ggtt_vf_entry(identity, vf, &entry);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  constexpr uint64_t kPage = intel_mem::IntelMemGgtt::kPage;
  if (bytes == 0 || ((address | bytes) & (kPage - 1)) != 0 || address > UINT64_MAX - bytes) [[unlikely]] return XeHpgStatus::BadArgument;
  uint64_t entries[kGgttBatch];
  for (uint64_t& e : entries) e = entry;
  uint64_t pages = bytes / kPage;
  uint64_t at = address;
  while (pages != 0) {
    const uint64_t n = pages < kGgttBatch ? pages : kGgttBatch;
    const intel_mem::MemStatus ms = ggtt.bind_raw(at, ArrayView<const uint64_t>(entries, n));
    if (ms != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(ms);
    pages -= n;
    at += n * kPage;
  }
  return XeHpgStatus::Ok;
}

LmttFormat lmtt_format(LmttWidth width) {
  if (width == LmttWidth::Bits35) return {22, 18, 16384, 1ull << 35};
  return {24, 20, 65536, 1ull << 37};
}

bool lmtt_root_entry(LmttWidth width, uint64_t page_table, uint32_t* entry) {
  const LmttFormat f = lmtt_format(width);
  if ((page_table & (kLmttTableAlignment - 1)) != 0 || page_table >= f.space_bytes) [[unlikely]] return false;
  const uint64_t units = page_table >> kRootShift;
  const uint32_t mask = field_mask(f.root_high_bit, kRootLowBit);
  const uint64_t placed = units << kRootLowBit;
  if ((placed & ~uint64_t{mask}) != 0) [[unlikely]] return false;   // (cannot happen below the space; kept as a guard)
  *entry = static_cast<uint32_t>(placed) | kLmttValid;
  return true;
}

bool lmtt_page_entry(LmttWidth width, uint64_t physical, uint32_t* entry) {
  const LmttFormat f = lmtt_format(width);
  if ((physical & (kLmttPageBytes - 1)) != 0 || physical >= f.space_bytes) [[unlikely]] return false;
  const uint64_t placed = (physical >> kPteShift) << kPteLowBit;
  if ((placed & ~uint64_t{field_mask(f.pte_high_bit, kPteLowBit)}) != 0) [[unlikely]] return false;
  *entry = static_cast<uint32_t>(placed) | kLmttValid;
  return true;
}

uint64_t lmtt_root_address(LmttWidth width, uint32_t entry) {
  if ((entry & kLmttValid) == 0) return 0;
  const uint32_t mask = field_mask(lmtt_format(width).root_high_bit, kRootLowBit);
  return uint64_t{(entry & mask) >> kRootLowBit} << kRootShift;
}

uint64_t lmtt_page_address(LmttWidth width, uint32_t entry) {
  if ((entry & kLmttValid) == 0) return 0;
  const uint32_t mask = field_mask(lmtt_format(width).pte_high_bit, kPteLowBit);
  return uint64_t{(entry & mask) >> kPteLowBit} << kPteShift;
}

bool lmem_cfg_value(LmttWidth width, uint64_t directory, uint32_t* value) {
  if ((directory & (kLmttTableAlignment - 1)) != 0 || directory >= lmtt_format(width).space_bytes) [[unlikely]] return false;
  const uint64_t units = directory >> kRootShift;
  if (units > kLmemCfgDirectoryMask) [[unlikely]] return false;
  *value = kLmemCfgEnable | static_cast<uint32_t>(units);
  return true;
}

bool XeHpgLmtt::window_reaches(uint64_t offset, uint64_t bytes) const {
  const uint64_t length = window_.length();
  return bytes <= length && offset <= length - bytes;
}

void XeHpgLmtt::clear_table(uint64_t table, uint64_t bytes) {
  for (uint64_t at = 0; at < bytes; at += 8) window_.write64(table + at, 0);
}

XeHpgStatus XeHpgLmtt::initialize() {
  if (!sriov_part(identity_)) [[unlikely]] return XeHpgStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  if (directory_.bytes != 0) [[unlikely]] return XeHpgStatus::Busy;
  const uint64_t root_bytes = uint64_t{kLmttRootEntries} * kLmttEntryBytes;
  LocalAllocation dir;
  XeHpgStatus st = local_.allocate(root_bytes, kLmttTableAlignment, true, &dir);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint32_t probe = 0;
  if (!window_reaches(dir.offset, root_bytes) || !lmem_cfg_value(width_, dir.offset, &probe)) [[unlikely]] {
    (void)local_.release(dir.offset);
    return XeHpgStatus::Invalid;
  }
  clear_table(dir.offset, root_bytes);
  if (window_.read32(dir.offset) == 0xffffffffu) [[unlikely]] {
    (void)local_.release(dir.offset);
    return XeHpgStatus::Dead;
  }
  directory_ = dir;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgLmtt::enable(intel_mem::IntelMemUncore& primary) {
  uint32_t value = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (directory_.bytes == 0) [[unlikely]] return XeHpgStatus::NotReady;
    if (!lmem_cfg_value(width_, directory_.offset, &value)) [[unlikely]] return XeHpgStatus::Invalid;
  }
  if (!primary.write32(kLmemCfg, value)) [[unlikely]] return XeHpgStatus::NoWake;
  uint32_t back = 0;
  if (!primary.read32(kLmemCfg, &back)) [[unlikely]] return XeHpgStatus::NoWake;
  if (back == 0xffffffffu) [[unlikely]] return XeHpgStatus::Dead;
  if (back != value) [[unlikely]] return XeHpgStatus::Invalid;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgLmtt::disable(intel_mem::IntelMemUncore& primary) {
  if (!primary.write32(kLmemCfg, 0)) [[unlikely]] return XeHpgStatus::NoWake;
  uint32_t back = 0;
  if (!primary.read32(kLmemCfg, &back)) [[unlikely]] return XeHpgStatus::NoWake;
  if (back == 0xffffffffu) [[unlikely]] return XeHpgStatus::Dead;
  if (back != 0) [[unlikely]] return XeHpgStatus::Invalid;
  return XeHpgStatus::Ok;
}

void XeHpgLmtt::shutdown_locked() {
  for (LocalAllocation& t : tables_) {
    if (t.bytes == 0) continue;
    (void)local_.release(t.offset);
    t = {};
  }
  if (directory_.bytes != 0) {
    (void)local_.release(directory_.offset);
    directory_ = {};
  }
}

void XeHpgLmtt::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  shutdown_locked();
}

XeHpgStatus XeHpgLmtt::assign(uint32_t vf, ArrayView<const uint64_t> chunks) {
  if (vf == 0 || vf > kSriovMaxVfs) [[unlikely]] return XeHpgStatus::BadArgument;
  const LmttFormat f = lmtt_format(width_);
  if (chunks.size() == 0 || chunks.size() > f.entries_per_table) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t usable = local_.usable_bytes();
  for (const uint64_t chunk : chunks) {
    uint32_t unused = 0;
    if (!lmtt_page_entry(width_, chunk, &unused) || chunk >= usable || usable - chunk < kLmttPageBytes) [[unlikely]]
      return XeHpgStatus::BadArgument;
  }
  kernel::ScopedMutex lock(mutex_);
  if (directory_.bytes == 0) [[unlikely]] return XeHpgStatus::NotReady;
  if (tables_[vf].bytes != 0) [[unlikely]] return XeHpgStatus::Busy;
  const uint64_t table_bytes = lmtt_table_bytes(width_);
  LocalAllocation table;
  XeHpgStatus st = local_.allocate(table_bytes, kLmttTableAlignment, true, &table);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint32_t root = 0;
  if (!window_reaches(table.offset, table_bytes) || !lmtt_root_entry(width_, table.offset, &root)) [[unlikely]] {
    (void)local_.release(table.offset);
    return XeHpgStatus::Invalid;
  }
  // The table first (every entry: the mapped ones, then the rest invalid), the root entry that makes it visible last.
  uint32_t index = 0;
  for (const uint64_t chunk : chunks) {
    uint32_t pte = 0;
    (void)lmtt_page_entry(width_, chunk, &pte);   // (checked above)
    write_entry(table.offset, index++, pte);
  }
  if ((index & 1u) != 0 && index < f.entries_per_table) write_entry(table.offset, index++, 0);
  clear_table(table.offset + uint64_t{index} * kLmttEntryBytes, table_bytes - uint64_t{index} * kLmttEntryBytes);
  write_entry(directory_.offset, vf, root);
  const uint32_t back = read_entry(directory_.offset, vf);
  if (back != root) [[unlikely]] {
    write_entry(directory_.offset, vf, 0);
    (void)local_.release(table.offset);
    return back == 0xffffffffu ? XeHpgStatus::Dead : XeHpgStatus::Invalid;
  }
  tables_[vf] = table;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgLmtt::release(uint32_t vf) {
  if (vf == 0 || vf > kSriovMaxVfs) [[unlikely]] return XeHpgStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (tables_[vf].bytes == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  write_entry(directory_.offset, vf, 0);
  (void)local_.release(tables_[vf].offset);
  tables_[vf] = {};
  return XeHpgStatus::Ok;
}

uint64_t XeHpgLmtt::table_of(uint32_t vf) const {
  if (vf == 0 || vf > kSriovMaxVfs) return 0;
  return tables_[vf].offset;
}

Optional<uint64_t> XeHpgLmtt::translate(uint32_t vf, uint64_t offset) {
  if (vf == 0 || vf > kSriovMaxVfs) [[unlikely]] return {};
  const LmttFormat f = lmtt_format(width_);
  const uint64_t page = offset >> kPteShift;
  if (page >= f.entries_per_table) [[unlikely]] return {};
  kernel::ScopedMutex lock(mutex_);
  if (directory_.bytes == 0) [[unlikely]] return {};
  const uint32_t root = read_entry(directory_.offset, vf);
  if ((root & kLmttValid) == 0) return {};
  const uint64_t table = lmtt_root_address(width_, root);
  if (!window_reaches(table, lmtt_table_bytes(width_))) [[unlikely]] return {};
  const uint32_t pte = read_entry(table, static_cast<uint32_t>(page));
  if ((pte & kLmttValid) == 0) return {};
  return lmtt_page_address(width_, pte) | (offset & (kLmttPageBytes - 1));
}

}  // namespace hardware::intel_xehpg
