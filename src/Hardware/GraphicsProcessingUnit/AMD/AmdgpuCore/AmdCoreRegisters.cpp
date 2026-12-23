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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint64_t kVramOffsetLimit = uint64_t{1} << 63;   // MM_INDEX_HI holds bits 62:31
constexpr uint32_t kDiscoverySignature = kDiscoveryBinarySignature;
constexpr uint64_t kDiscoveryTail = kDiscoveryTailBytes;
constexpr uint32_t kDiscoveryBytes = kDiscoveryDefaultBytes;
constexpr uint32_t kDiscoveryMaxBytes = 0x10000;   // binary_size is a 16-bit field: no binary is larger
}  // namespace

uint64_t smn_die_offset(uint16_t device, uint32_t die, SmnIp ip) {
  const uint16_t family = device >> 4;
  const bool multi_die = family == 0x74A || family == 0x74B || family == 0x75A || family == 0x75B;
  const bool moves = ip == SmnIp::kXgmi || ip == SmnIp::kNbio || ip == SmnIp::kMp0 || ip == SmnIp::kUmc || ip == SmnIp::kDf;
  if (!multi_die || !moves || die == 0) return 0;
  return (uint64_t{die & 3} << 32) | (uint64_t{1} << 34);
}

void AmdCoreMmio::set_pcie_pair(uint32_t index_word, uint32_t data_word, uint32_t index_hi_word) {
  kernel::ScopedMutex guard(pcie_lock_);
  pcie_index_ = index_word;
  pcie_data_ = data_word;
  pcie_index_hi_ = index_hi_word;
}

void AmdCoreMmio::set_pcie_port_pair(uint32_t index_word, uint32_t data_word) {
  kernel::ScopedMutex guard(port_lock_);
  port_index_ = index_word;
  port_data_ = data_word;
}

uint32_t AmdCoreMmio::read(uint32_t reg) {
  if (direct(reg)) return registers_.read32(uint64_t{reg} * 4);
  uint32_t value = 0xFFFFFFFFu;
  if (!pcie_read(uint64_t{reg} * 4, &value)) [[unlikely]] return 0xFFFFFFFFu;
  return value;
}

void AmdCoreMmio::write(uint32_t reg, uint32_t value) {
  if (direct(reg)) {
    registers_.write32(uint64_t{reg} * 4, value);
    return;
  }
  (void)pcie_write(uint64_t{reg} * 4, value);   // (a register outside both paths is dropped, as a write to a missing register is)
}

uint32_t AmdCoreMmio::update(uint32_t reg, uint32_t mask, uint32_t value) {
  const uint32_t old = read(reg);
  write(reg, (old & ~mask) | (value & mask));
  return old;
}

bool AmdCoreMmio::pcie_access(uint64_t address, uint32_t* value, bool write) {
  // Called with pcie_lock_ held.
  const bool extended = (address >> 32) != 0;
  if (!direct(pcie_index_) || !direct(pcie_data_)) [[unlikely]] return false;
  if (extended && (pcie_index_hi_ == 0 || !direct(pcie_index_hi_) || (address >> 40) != 0)) [[unlikely]] return false;
  const uint64_t index = uint64_t{pcie_index_} * 4, data = uint64_t{pcie_data_} * 4, index_hi = uint64_t{pcie_index_hi_} * 4;
  registers_.write32(index, static_cast<uint32_t>(address));
  (void)registers_.read32(index);   // read back: forces the write to land
  if (extended) {
    registers_.write32(index_hi, static_cast<uint32_t>(address >> 32) & 0xFFu);
    (void)registers_.read32(index_hi);
  }
  if (write) {
    registers_.write32(data, *value);
    (void)registers_.read32(data);
  } else {
    *value = registers_.read32(data);
  }
  if (extended) {   // so that a later 32-bit access is not redirected
    registers_.write32(index_hi, 0);
    (void)registers_.read32(index_hi);
  }
  return true;
}

bool AmdCoreMmio::pcie_read(uint64_t address, uint32_t* value) {
  kernel::ScopedMutex guard(pcie_lock_);
  uint32_t v = 0xFFFFFFFFu;
  const bool ok = pcie_access(address, &v, false);
  *value = ok ? v : 0xFFFFFFFFu;
  return ok;
}

bool AmdCoreMmio::pcie_write(uint64_t address, uint32_t value) {
  kernel::ScopedMutex guard(pcie_lock_);
  return pcie_access(address, &value, true);
}

bool AmdCoreMmio::pcie_read64(uint64_t address, uint64_t* value) {
  if (address > UINT64_MAX - 4) [[unlikely]] return false;
  kernel::ScopedMutex guard(pcie_lock_);
  uint32_t low = 0, high = 0;
  if (!pcie_access(address, &low, false) || !pcie_access(address + 4, &high, false)) [[unlikely]] {
    *value = ~uint64_t{0};
    return false;
  }
  *value = uint64_t{high} << 32 | low;
  return true;
}

bool AmdCoreMmio::pcie_write64(uint64_t address, uint64_t value) {
  if (address > UINT64_MAX - 4) [[unlikely]] return false;
  kernel::ScopedMutex guard(pcie_lock_);
  uint32_t low = static_cast<uint32_t>(value), high = static_cast<uint32_t>(value >> 32);
  if (!pcie_access(address, &low, true)) [[unlikely]] return false;
  return pcie_access(address + 4, &high, true);
}

bool AmdCoreMmio::pcie_port_read(uint32_t reg, uint32_t* value) {
  kernel::ScopedMutex guard(port_lock_);
  if (port_index_ == 0 || !direct(port_index_) || !direct(port_data_)) [[unlikely]] {
    *value = 0xFFFFFFFFu;
    return false;
  }
  registers_.write32(uint64_t{port_index_} * 4, reg * 4);
  (void)registers_.read32(uint64_t{port_index_} * 4);
  *value = registers_.read32(uint64_t{port_data_} * 4);
  return true;
}

bool AmdCoreMmio::pcie_port_write(uint32_t reg, uint32_t value) {
  kernel::ScopedMutex guard(port_lock_);
  if (port_index_ == 0 || !direct(port_index_) || !direct(port_data_)) [[unlikely]] return false;
  registers_.write32(uint64_t{port_index_} * 4, reg * 4);
  (void)registers_.read32(uint64_t{port_index_} * 4);
  registers_.write32(uint64_t{port_data_} * 4, value);
  (void)registers_.read32(uint64_t{port_data_} * 4);
  return true;
}

uint32_t AmdCoreMmio::indexed_read(const IndexDataPair& pair, uint32_t index) {
  if (!direct(pair.index_word) || !direct(pair.data_word)) [[unlikely]] return 0xFFFFFFFFu;
  kernel::ScopedMutex guard(pair_lock_);
  registers_.write32(uint64_t{pair.index_word} * 4, index & pair.index_mask);
  if (pair.read_back_index) (void)registers_.read32(uint64_t{pair.index_word} * 4);
  return registers_.read32(uint64_t{pair.data_word} * 4);
}

void AmdCoreMmio::indexed_write(const IndexDataPair& pair, uint32_t index, uint32_t value) {
  if (!direct(pair.index_word) || !direct(pair.data_word)) [[unlikely]] return;
  kernel::ScopedMutex guard(pair_lock_);
  registers_.write32(uint64_t{pair.index_word} * 4, index & pair.index_mask);
  if (pair.read_back_index) (void)registers_.read32(uint64_t{pair.index_word} * 4);
  registers_.write32(uint64_t{pair.data_word} * 4, value);
  if (pair.read_back_index) (void)registers_.read32(uint64_t{pair.data_word} * 4);
}

void AmdCoreMmio::select_vram(uint64_t offset) {
  registers_.write32(uint64_t{fixed_reg::kMmIndex} * 4, (static_cast<uint32_t>(offset) & 0x7FFFFFFFu) | kMmIndexVram);
  registers_.write32(uint64_t{fixed_reg::kMmIndexHi} * 4, static_cast<uint32_t>(offset >> 31));
}

bool AmdCoreMmio::vram_read32(uint64_t offset, uint32_t* value) {
  if ((offset & 3) != 0 || offset >= kVramOffsetLimit) [[unlikely]] return false;
  kernel::ScopedMutex guard(mm_lock_);
  select_vram(offset);
  *value = registers_.read32(uint64_t{fixed_reg::kMmData} * 4);
  return true;
}

bool AmdCoreMmio::vram_write32(uint64_t offset, uint32_t value) {
  if ((offset & 3) != 0 || offset >= kVramOffsetLimit) [[unlikely]] return false;
  kernel::ScopedMutex guard(mm_lock_);
  select_vram(offset);
  registers_.write32(uint64_t{fixed_reg::kMmData} * 4, value);
  return true;
}

bool AmdCoreMmio::vram_read(uint64_t offset, ByteView out, driver::IRegisterSpace* aperture) {
  if ((offset & 3) != 0 || (out.size() & 3) != 0 || offset >= kVramOffsetLimit || out.size() > kVramOffsetLimit - offset) [[unlikely]]
    return false;
  const uint64_t window = aperture ? aperture->length() : 0;
  for (uint64_t at = 0; at < out.size(); at += 4) {
    const uint64_t address = offset + at;
    uint32_t word = 0;
    if (address < window && window - address >= 4) {
      word = aperture->read32(address);
    } else if (!vram_read32(address, &word)) [[unlikely]] {
      return false;
    }
    out[at] = static_cast<uint8_t>(word);
    out[at + 1] = static_cast<uint8_t>(word >> 8);
    out[at + 2] = static_cast<uint8_t>(word >> 16);
    out[at + 3] = static_cast<uint8_t>(word >> 24);
  }
  return true;
}

bool AmdCoreMmio::wait(uint32_t reg, uint32_t mask, uint32_t expected, uint32_t iterations, uint32_t* last) {
  uint32_t value = read(reg);
  uint32_t previous = value;
  uint32_t count = 0;
  for (;;) {
    if ((value & mask) == expected) {
      if (last) *last = value;
      return true;
    }
    if (value != previous) {   // progress: the time-out counter starts again
      previous = value;
      count = 0;
    } else if (++count >= iterations) {
      break;
    }
    time_.delay_us(1);
    value = read(reg);
  }
  if (last) *last = value;
  return false;
}

LocateError locate_discovery(AmdCoreMmio& mmio, const LocateOptions& options, DiscoveryLocation* location) {
  // 1. Bare metal: the PSP boot firmware must have finished (poll every 1 ms, up to 2000 times).
  if (options.bare_metal && !options.virtual_function) {
    bool ready = false;
    for (uint32_t i = 0; i < 2000 && !ready; ++i) {
      ready = (mmio.read(fixed_reg::kMp0SmnC2pmsg33) & kPspBootDone) != 0;
      if (!ready) mmio.time().delay_us(1000);
    }
    if (!ready) [[unlikely]] return LocateError::kPspNotReady;
  }
  // 2. The VRAM size.
  uint32_t mib = mmio.read(fixed_reg::kRccConfigMemsize);
  if (mib == kMemsizeNotReady) [[unlikely]] return LocateError::kNotReady;
  if (options.virtual_function && mib == 0) mib = mmio.read(options.hw_debug_word);   // the whole register is the size in MiB
  location->vram_mib = mib;
  const uint64_t vram_bytes = uint64_t{mib} << 20;
  // 3. A VF with the host's critical-region table takes the entry from it.
  if (options.virtual_function && options.vf_critical_region) {
    if (options.vf_region_bytes == 0 || options.vf_region_bytes > 16 * 1024) [[unlikely]] return LocateError::kBadCriticalRegion;
    location->source = DiscoveryLocation::Source::kVram;
    location->offset = options.vf_region_offset;
    location->bytes = options.vf_region_bytes;
    return LocateError::kNone;
  }
  const bool has_default = vram_bytes >= kDiscoveryTail;
  const uint64_t default_offset = has_default ? vram_bytes - kDiscoveryTail : 0;
  if (options.virtual_function) {   // without the table: the default location, steps 4 to 6 skipped
    if (!has_default) [[unlikely]] return LocateError::kNotFound;
    location->source = DiscoveryLocation::Source::kVram;
    location->offset = default_offset;
    location->bytes = kDiscoveryBytes;
    return LocateError::kNone;
  }
  // 4. The signature at the default location.
  if (has_default) {
    uint8_t first[4] = {};
    if (mmio.vram_read(default_offset, ByteView(first, 4), options.aperture)) {
      const uint32_t signature = uint32_t{first[0]} | uint32_t{first[1]} << 8 | uint32_t{first[2]} << 16 | uint32_t{first[3]} << 24;
      if (signature == kDiscoverySignature) {
        location->source = DiscoveryLocation::Source::kVram;
        location->offset = default_offset;
        location->bytes = kDiscoveryBytes;
        return LocateError::kNone;
      }
    }
  }
  // 5. The location the firmware wrote to the scratch registers.
  const uint32_t scratch_size = mmio.read(fixed_reg::kDriverScratch2);
  if (scratch_size != 0) {
    if (scratch_size > kDiscoveryMaxBytes) [[unlikely]] return LocateError::kNotFound;
    location->source = DiscoveryLocation::Source::kVram;
    location->offset = uint64_t{mmio.read(fixed_reg::kDriverScratch1)} << 32 | mmio.read(fixed_reg::kDriverScratch0);
    location->bytes = scratch_size;
    return LocateError::kNone;
  }
  // 6. An APU with no carved-out VRAM: the end of the trusted-memory region in system memory.
  if (mib == 0 && options.tmr_bytes >= kDiscoveryTail && options.tmr_offset <= UINT64_MAX - options.tmr_bytes) {
    location->source = DiscoveryLocation::Source::kSystemMemory;
    location->offset = options.tmr_offset + options.tmr_bytes - kDiscoveryTail;
    location->bytes = kDiscoveryBytes;
    return LocateError::kNone;
  }
  return LocateError::kNotFound;
}

bool discovery_failure_has_ras_status(AmdCoreMmio& mmio) { return mmio.read(fixed_reg::kIpDiscoveryVersion) == 4; }

}  // namespace hardware::amd_core
