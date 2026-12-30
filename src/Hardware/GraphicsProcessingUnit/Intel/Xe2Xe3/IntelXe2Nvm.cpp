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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Nvm.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr NvmRegionId kExposed[] = {NvmRegionId::Descriptor, NvmRegionId::Gsc,       NvmRegionId::SystemController,
                                    NvmRegionId::Padding,    NvmRegionId::OptionRom, NvmRegionId::Dam};
constexpr uint32_t kAccessErrorBits = 0x7;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// Little-endian bytes of a register value into a view, and back.
void put_bytes(ByteView out, uint64_t value) {
  for (uint64_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t get_bytes(ConstByteView in) {
  uint64_t value = 0;
  for (uint64_t i = 0; i < in.size(); ++i) value |= uint64_t{in[i]} << (8 * i);
  return value;
}

}  // namespace

ArrayView<const NvmRegionId> exposed_nvm_regions() { return ArrayView<const NvmRegionId>(kExposed, sizeof kExposed / sizeof kExposed[0]); }

const char* nvm_region_name(NvmRegionId id) {
  switch (id) {
    case NvmRegionId::Descriptor: return "DESCRIPTOR";
    case NvmRegionId::Gsc: return "GSC";
    case NvmRegionId::SystemController: return "SYSCTRL";
    case NvmRegionId::Padding: return "PADDING";
    case NvmRegionId::OptionRom: return "OptionROM";
    case NvmRegionId::Dam: return "DAM";
  }
  return "?";
}

const char* nvm_status_name(NvmStatus status) {
  switch (status) {
    case NvmStatus::Ok: return "ok";
    case NvmStatus::NotProbed: return "not probed";
    case NvmStatus::Dead: return "device not answering";
    case NvmStatus::NoSignature: return "no valid flash signature";
    case NvmStatus::AccessError: return "access error";
    case NvmStatus::NoRegion: return "no such region";
    case NvmStatus::NoReadAccess: return "region not readable";
    case NvmStatus::NoWriteAccess: return "region not writable";
    case NvmStatus::OutOfRange: return "outside the region";
    case NvmStatus::Unaligned: return "not on 4 KiB blocks";
    case NvmStatus::EraseTimeout: return "erase did not complete";
  }
  return "?";
}

bool nvm_map_readable(uint32_t access_map, uint32_t region) {
  if (region >= kNvmRegionCount) [[unlikely]] return false;
  return ((access_map >> (region < 12 ? 8 + region : region - 12)) & 1u) != 0;
}

bool nvm_map_writable(uint32_t access_map, uint32_t region) {
  if (region >= kNvmRegionCount) [[unlikely]] return false;
  return ((access_map >> (region < 12 ? 20 + region : 4 + (region - 12))) & 1u) != 0;
}

NvmRegion nvm_decode_region(uint32_t word) {
  NvmRegion r;
  const uint32_t base = word & 0xFFFFu, limit = word >> 16;
  r.present = base < limit;   // a base not below the limit: absent
  r.base = base << 12;
  r.limit = (limit << 12) | 0xFFFu;
  return r;
}

bool nvm_options(const Xe2Identity& identity, IntelXe2Mmio& mmio, bool fdo_mode, NvmOptions* out) {
  // Only the platform is read: in boot survivability (15.6) the IP versions were never identified, and the flash is still offered.
  if (identity.platform >= Xe2Platform::Count || !identity.properties().nvm) [[unlikely]] return false;
  NvmOptions o;
  o.erase_non_posted = (mmio.read32(kGuCntlProtectedOffset) & kNvmErasePosted) == 0;
  o.write_override = identity.platform == Xe2Platform::CrescentIsland ? fdo_mode : (mmio.read32(kHeci2Fwsts2) & kHeciFwsts2NoOverride) == 0;
  *out = o;
  return true;
}

// --- Accesses

NvmStatus IntelXe2Nvm::check_error() {
  const uint32_t error = mmio_.read32(kNvmAccessError);
  if (error == kAllOnes) [[unlikely]] return NvmStatus::Dead;
  if ((error & kAccessErrorBits) != 0) [[unlikely]] {
    last_access_error_ = error;
    last_address_error_ = mmio_.read32(kNvmAddressError);
    mmio_.write32(kNvmAccessError, error);
    return NvmStatus::AccessError;
  }
  return NvmStatus::Ok;
}

NvmStatus IntelXe2Nvm::read32_at(uint32_t address, uint32_t* value) {
  mmio_.write32(kNvmAddress, address);
  *value = mmio_.read32(kNvmTrigger);
  return check_error();
}

NvmStatus IntelXe2Nvm::read64_at(uint32_t address, uint64_t* value) {
  mmio_.write32(kNvmAddress, address);
  *value = mmio_.read64(kNvmTrigger);
  return check_error();
}

NvmStatus IntelXe2Nvm::write32_at(uint32_t address, uint32_t value) {
  mmio_.write32(kNvmAddress, address);
  mmio_.write32(kNvmTrigger, value);
  return check_error();
}

NvmStatus IntelXe2Nvm::write64_at(uint32_t address, uint64_t value) {
  mmio_.write32(kNvmAddress, address);
  mmio_.write64(kNvmTrigger, value);
  return check_error();
}

// --- Probe

NvmStatus IntelXe2Nvm::probe(const NvmOptions& options) {
  kernel::ScopedMutex guard(mutex_);
  probed_ = false;
  options_ = options;
  // Step 1.
  const uint32_t error = mmio_.read32(kNvmAccessError);
  if (error == kAllOnes) [[unlikely]] return NvmStatus::Dead;
  if ((error & kAccessErrorBits) != 0) mmio_.write32(kNvmAccessError, error);
  mmio_.write32(kNvmRegionSelect, 0);
  const uint32_t signature = mmio_.read32(kNvmValidSignature);
  if (signature == kAllOnes) [[unlikely]] return NvmStatus::Dead;
  if (signature != kNvmSignature) [[unlikely]] return NvmStatus::NoSignature;
  // Step 2.
  uint32_t flmap1 = 0, access_map = 0;
  NvmStatus status = read32_at(kNvmFlmap1, &flmap1);
  if (status != NvmStatus::Ok) [[unlikely]] return status;
  const uint32_t master_base = (flmap1 & 0xFFu) * 16u;
  status = read32_at(master_base + 0x0C, &access_map);
  if (status != NvmStatus::Ok) [[unlikely]] return status;
  // Step 3.
  for (uint32_t n = 0; n < kNvmRegionCount; ++n) {
    uint32_t word = 0;
    status = read32_at(kNvmRegionTable + 4 * n, &word);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    NvmRegion r = nvm_decode_region(word);
    r.readable = r.present && nvm_map_readable(access_map, n);
    r.writable = r.present && nvm_map_writable(access_map, n);
    regions_[n] = r;
  }
  probed_ = true;
  return NvmStatus::Ok;
}

NvmStatus IntelXe2Nvm::check_range(uint32_t region, uint64_t offset, uint64_t bytes) const {
  if (!probed_) [[unlikely]] return NvmStatus::NotProbed;
  if (region >= kNvmRegionCount || !regions_[region].present) [[unlikely]] return NvmStatus::NoRegion;
  const uint64_t size = regions_[region].size();
  if (offset > size || bytes > size - offset) [[unlikely]] return NvmStatus::OutOfRange;
  return NvmStatus::Ok;
}

// --- Read

NvmStatus IntelXe2Nvm::read(uint32_t region, uint64_t offset, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  const NvmStatus range = check_range(region, offset, out.size());
  if (range != NvmStatus::Ok) [[unlikely]] return range;
  if (!regions_[region].readable) [[unlikely]] return NvmStatus::NoReadAccess;
  return read_locked(region, offset, out);
}

NvmStatus IntelXe2Nvm::read_locked(uint32_t region, uint64_t offset, ByteView out) {
  if (out.empty()) return NvmStatus::Ok;
  mmio_.write32(kNvmRegionSelect, region);
  // (check_range keeps every address below the region size, which is below 2^32.)
  uint64_t pos = offset, done = 0;
  const uint64_t total = out.size();
  NvmStatus status = NvmStatus::Ok;
  // An unaligned head: the 32-bit word that holds it.
  if ((pos & 3u) != 0) {
    const uint64_t aligned = pos & ~uint64_t{3};
    const uint64_t skip = pos - aligned;
    const uint64_t take = total < 4 - skip ? total : 4 - skip;
    uint32_t word = 0;
    status = read32_at(static_cast<uint32_t>(aligned), &word);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    put_bytes(out.subview(0, take), word >> (8 * skip));
    pos += take;
    done += take;
  }
  // One 32-bit access to reach 8-byte alignment (a 64-bit access must not be unaligned).
  if ((pos & 7u) != 0 && total - done >= 4) {
    uint32_t word = 0;
    status = read32_at(static_cast<uint32_t>(pos), &word);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    put_bytes(out.subview(done, 4), word);
    pos += 4;
    done += 4;
  }
  while (total - done >= 8) {
    uint64_t value = 0;
    status = read64_at(static_cast<uint32_t>(pos), &value);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    put_bytes(out.subview(done, 8), value);
    pos += 8;
    done += 8;
  }
  if (total - done >= 4) {
    uint32_t word = 0;
    status = read32_at(static_cast<uint32_t>(pos), &word);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    put_bytes(out.subview(done, 4), word);
    pos += 4;
    done += 4;
  }
  if (total - done > 0) {
    uint32_t word = 0;
    status = read32_at(static_cast<uint32_t>(pos), &word);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    put_bytes(out.subview(done, total - done), word);
  }
  return NvmStatus::Ok;
}

// --- Write

NvmStatus IntelXe2Nvm::write(uint32_t region, uint64_t offset, ConstByteView data) {
  kernel::ScopedMutex guard(mutex_);
  const NvmStatus range = check_range(region, offset, data.size());
  if (range != NvmStatus::Ok) [[unlikely]] return range;
  if (!regions_[region].writable && !options_.write_override) [[unlikely]] return NvmStatus::NoWriteAccess;
  return write_locked(region, offset, data);
}

NvmStatus IntelXe2Nvm::write_locked(uint32_t region, uint64_t offset, ConstByteView data) {
  if (data.empty()) return NvmStatus::Ok;
  mmio_.write32(kNvmRegionSelect, region);
  uint64_t pos = offset, done = 0;
  const uint64_t total = data.size();
  NvmStatus status = NvmStatus::Ok;
  // Read-modify-write of the word that holds `count` bytes at `pos` (head or tail).
  auto merge = [&](uint64_t at, uint64_t count) {
    const uint64_t aligned = at & ~uint64_t{3};
    const uint64_t shift = 8 * (at - aligned);
    uint32_t word = 0;
    NvmStatus s = read32_at(static_cast<uint32_t>(aligned), &word);
    if (s != NvmStatus::Ok) [[unlikely]] return s;
    const uint64_t mask = ((uint64_t{1} << (8 * count)) - 1) << shift;
    const uint64_t bytes = get_bytes(data.subview(done, count)) << shift;
    word = static_cast<uint32_t>((word & ~mask) | (bytes & mask));
    return write32_at(static_cast<uint32_t>(aligned), word);
  };
  if ((pos & 3u) != 0) {
    const uint64_t skip = pos & 3u;
    const uint64_t take = total < 4 - skip ? total : 4 - skip;
    status = merge(pos, take);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    pos += take;
    done += take;
  }
  if ((pos & 7u) != 0 && total - done >= 4) {
    status = write32_at(static_cast<uint32_t>(pos), static_cast<uint32_t>(get_bytes(data.subview(done, 4))));
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    pos += 4;
    done += 4;
  }
  while (total - done >= 8) {
    status = write64_at(static_cast<uint32_t>(pos), get_bytes(data.subview(done, 8)));
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    pos += 8;
    done += 8;
  }
  if (total - done >= 4) {
    status = write32_at(static_cast<uint32_t>(pos), static_cast<uint32_t>(get_bytes(data.subview(done, 4))));
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    pos += 4;
    done += 4;
  }
  if (total - done > 0) {
    status = merge(pos, total - done);
    if (status != NvmStatus::Ok) [[unlikely]] return status;
  }
  return NvmStatus::Ok;
}

// --- Erase

NvmStatus IntelXe2Nvm::erase(uint32_t region, uint64_t offset, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  const NvmStatus range = check_range(region, offset, bytes);
  if (range != NvmStatus::Ok) [[unlikely]] return range;
  if ((offset % kNvmEraseBlock) != 0 || (bytes % kNvmEraseBlock) != 0) [[unlikely]] return NvmStatus::Unaligned;
  if (!regions_[region].writable && !options_.write_override) [[unlikely]] return NvmStatus::NoWriteAccess;
  for (uint64_t at = offset; at < offset + bytes; at += kNvmEraseBlock) {
    if (at != offset) time_.delay_us(kNvmEraseGapUs);
    mmio_.write32(kNvmAddress, static_cast<uint32_t>(at));
    mmio_.write32(kNvmErase, (region << 24) | kNvmErase4KiB);
    NvmStatus status = check_error();
    if (status != NvmStatus::Ok) [[unlikely]] return status;
    if (!options_.erase_non_posted) continue;
    bool erased = false;
    for (uint32_t poll = 0; poll < kNvmErasePolls; ++poll) {
      const uint32_t debug = mmio_.read32(kNvmDebug);
      if (debug == kAllOnes) [[unlikely]] return NvmStatus::Dead;
      if ((debug & kNvmEraseDone) != 0) {
        erased = true;
        break;
      }
      time_.delay_us(kNvmErasePollUs);
    }
    if (!erased) [[unlikely]] return NvmStatus::EraseTimeout;
    mmio_.write32(kNvmDebug, kNvmEraseDone);   // write-1-to-clear: only the erase bit (the register also holds the FLR status)
  }
  return NvmStatus::Ok;
}

}  // namespace hardware::intel_xe2
