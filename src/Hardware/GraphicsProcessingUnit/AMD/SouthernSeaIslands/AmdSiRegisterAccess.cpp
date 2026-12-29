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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

const char* indirect_space_name(IndirectSpace space) {
  static constexpr const char* kNames[kIndirectSpaceCount] = {"SMC", "PCIE", "PCIE port", "PIF PHY0", "PIF PHY1", "CG", "UVD context", "DIDT",
                                                              "MC I/O debug"};
  const uint32_t index = static_cast<uint32_t>(space);
  return index < kIndirectSpaceCount ? kNames[index] : "unknown";
}

bool AmdSiRegisterAccess::pair(IndirectSpace space, Pair* out) const {
  const bool gfx6 = generation_ == Generation::Gfx6;
  switch (space) {
    case IndirectSpace::Smc: *out = {0x200, 0x204, 0xFFFFFFFFu, false}; return true;
    case IndirectSpace::Pcie:
      *out = gfx6 ? Pair{0x30, 0x34, 0xFFFFFFFFu, false} : Pair{0x38, 0x3C, 0xFFFFFFFFu, true};
      return true;
    case IndirectSpace::PciePort: *out = {0x38, 0x3C, 0xFFu, true}; return gfx6;
    case IndirectSpace::PifPhy0: *out = {0x8, 0xC, 0xFFFFu, false}; return gfx6;
    case IndirectSpace::PifPhy1: *out = {0x10, 0x14, 0xFFFFu, false}; return gfx6;
    case IndirectSpace::ClockGen: *out = {0x8F8, 0x8FC, 0xFFFFu, false}; return gfx6;
    case IndirectSpace::UvdContext: *out = {0xF4A0, 0xF4A4, 0x1FFu, false}; return true;
    case IndirectSpace::Didt: *out = {0xCA00, 0xCA04, 0xFFFFFFFFu, false}; return !gfx6;
    case IndirectSpace::McIoDebug: *out = {0x2A44, 0x2A48, 0xFFFFFFFFu, false}; return true;
    case IndirectSpace::Count: break;
  }
  return false;
}

bool AmdSiRegisterAccess::available(IndirectSpace space) const {
  Pair unused;
  return pair(space, &unused);
}

// --- 6.1

uint32_t AmdSiRegisterAccess::read_locked(uint32_t offset) {
  bar_.write32(kMmIndex, offset);
  return bar_.read32(kMmData);
}

void AmdSiRegisterAccess::write_locked(uint32_t offset, uint32_t value) {
  bar_.write32(kMmIndex, offset);
  bar_.write32(kMmData, value);
}

uint32_t AmdSiRegisterAccess::read(uint32_t offset) {
  if (uint64_t{offset} + 4 <= bar_.length()) return bar_.read32(offset);
  kernel::ScopedMutex lock(mm_index_mutex_);
  return read_locked(offset);
}

void AmdSiRegisterAccess::write(uint32_t offset, uint32_t value) {
  if (uint64_t{offset} + 4 <= bar_.length()) {
    bar_.write32(offset, value);
    return;
  }
  kernel::ScopedMutex lock(mm_index_mutex_);
  write_locked(offset, value);
}

uint32_t AmdSiRegisterAccess::update(uint32_t offset, uint32_t mask, uint32_t value) {
  const uint32_t old = read(offset);
  write(offset, (old & ~mask) | (value & mask));
  return old;
}

void AmdSiRegisterAccess::write_if_changed(uint32_t offset, uint32_t value) {
  if (read(offset) != value) write(offset, value);
}

// --- 6.2

uint32_t AmdSiRegisterAccess::pair_read_locked(const Pair& p, uint32_t index) {
  bar_.write32(p.index, index & p.index_mask);
  if (p.readback) (void)bar_.read32(p.index);
  return bar_.read32(p.data);
}

void AmdSiRegisterAccess::pair_write_locked(const Pair& p, uint32_t index, uint32_t value) {
  bar_.write32(p.index, index & p.index_mask);
  if (p.readback) (void)bar_.read32(p.index);
  bar_.write32(p.data, value);
  if (p.readback) (void)bar_.read32(p.data);
}

bool AmdSiRegisterAccess::indirect_read(IndirectSpace space, uint32_t index, uint32_t* value) {
  Pair p;
  if (!pair(space, &p)) [[unlikely]] return false;
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(space)]);
  *value = pair_read_locked(p, index);
  return true;
}

bool AmdSiRegisterAccess::indirect_write(IndirectSpace space, uint32_t index, uint32_t value) {
  Pair p;
  if (!pair(space, &p)) [[unlikely]] return false;
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(space)]);
  pair_write_locked(p, index, value);
  return true;
}

bool AmdSiRegisterAccess::indirect_update(IndirectSpace space, uint32_t index, uint32_t mask, uint32_t value) {
  Pair p;
  if (!pair(space, &p)) [[unlikely]] return false;
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(space)]);
  const uint32_t old = pair_read_locked(p, index);
  pair_write_locked(p, index, (old & ~mask) | (value & mask));
  return true;
}

uint32_t AmdSiRegisterAccess::smc_read(uint32_t address) {
  uint32_t value = 0;
  (void)indirect_read(IndirectSpace::Smc, address, &value);   // the SMC pair exists on both generations
  return value;
}

void AmdSiRegisterAccess::smc_write(uint32_t address, uint32_t value) { (void)indirect_write(IndirectSpace::Smc, address, value); }

uint32_t AmdSiRegisterAccess::smc_update(uint32_t address, uint32_t mask, uint32_t value) {
  Pair p;
  (void)pair(IndirectSpace::Smc, &p);
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)]);
  const uint32_t old = pair_read_locked(p, address);
  pair_write_locked(p, address, (old & ~mask) | (value & mask));
  return old;
}

void AmdSiRegisterAccess::smc_write_auto_increment(uint32_t address, ArrayView<const uint32_t> words) {
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)]);
  const uint32_t cntl = smc_access_cntl();
  bar_.write32(0x200, address);
  bar_.write32(cntl, bar_.read32(cntl) | 1u);
  for (uint32_t word : words) bar_.write32(0x204, word);
  bar_.write32(cntl, bar_.read32(cntl) & ~1u);
}

bool AmdSiRegisterAccess::smc_upload_big_endian(uint32_t address, ConstByteView bytes) {
  if ((bytes.size() & 3) != 0) [[unlikely]] return false;
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)]);
  const uint32_t cntl = smc_access_cntl();
  bar_.write32(0x200, address);
  bar_.write32(cntl, bar_.read32(cntl) | 1u);
  for (uint64_t at = 0; at < bytes.size(); at += 4) {
    const uint32_t word = (uint32_t{bytes[at]} << 24) | (uint32_t{bytes[at + 1]} << 16) | (uint32_t{bytes[at + 2]} << 8) | bytes[at + 3];
    bar_.write32(0x204, word);
  }
  bar_.write32(cntl, bar_.read32(cntl) & ~1u);
  return true;
}

namespace {
void put_rom_word(ByteView out, uint64_t at, uint32_t word) {
  out[at] = static_cast<uint8_t>(word);
  out[at + 1] = static_cast<uint8_t>(word >> 8);
  out[at + 2] = static_cast<uint8_t>(word >> 16);
  out[at + 3] = static_cast<uint8_t>(word >> 24);
}
}  // namespace

bool AmdSiRegisterAccess::read_rom(ByteView out) {
  if ((out.size() & 3) != 0) [[unlikely]] return false;
  if (generation_ == Generation::Gfx6) {
    kernel::ScopedMutex lock(mm_index_mutex_);   // the ROM pair is one shared resource like MM_INDEX; it takes the same lock
    bar_.write32(kRomIndexGfx6, 0);
    for (uint64_t at = 0; at < out.size(); at += 4) put_rom_word(out, at, bar_.read32(kRomDataGfx6));
    return true;
  }
  Pair p;
  (void)pair(IndirectSpace::Smc, &p);   // the SMC pair exists on both generations
  kernel::ScopedMutex lock(pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)]);
  pair_write_locked(p, kSmcRomIndex, 0);
  bar_.write32(p.index, kSmcRomData);
  // ROM_DATA auto-increments the ROM address; the SMC index stays on ROM_DATA (auto-increment of SMC_IND_ACCESS_CNTL is off outside an upload).
  for (uint64_t at = 0; at < out.size(); at += 4) put_rom_word(out, at, bar_.read32(p.data));
  return true;
}

AmdSiRegisterAccess::RomLock::RomLock(AmdSiRegisterAccess& access) : access_(access) {
  if (access_.generation_ == Generation::Gfx6) access_.mm_index_mutex_.lock();
  else access_.pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)].lock();
}

AmdSiRegisterAccess::RomLock::~RomLock() {
  if (access_.generation_ == Generation::Gfx6) access_.mm_index_mutex_.unlock();
  else access_.pair_mutex_[static_cast<uint32_t>(IndirectSpace::Smc)].unlock();
}

// --- 6.6

bool AmdSiRegisterAccess::wait(uint32_t offset, uint32_t mask, uint32_t wanted, uint32_t* last) {
  uint32_t value = read(offset);
  for (uint32_t poll = 0; (value & mask) != wanted && poll < kRegisterTimeoutPolls; ++poll) {
    time_.delay_us(1);
    value = read(offset);
  }
  if (last) *last = value;
  return (value & mask) == wanted;
}

bool AmdSiRegisterAccess::wait_smc(uint32_t address, uint32_t mask, uint32_t wanted, uint32_t* last) {
  uint32_t value = smc_read(address);
  for (uint32_t poll = 0; (value & mask) != wanted && poll < kRegisterTimeoutPolls; ++poll) {
    time_.delay_us(1);
    value = smc_read(address);
  }
  if (last) *last = value;
  return (value & mask) == wanted;
}

// --- 6.3

uint32_t AmdSiRegisterAccess::grbm_index_value(uint32_t se, uint32_t sh) {
  uint32_t value = 1u << 30;   // INSTANCE_BROADCAST_WRITES: the instance dimension is never selected here
  value |= se == kAll ? (1u << 31) : (se & 0xFF) << 16;
  value |= sh == kAll ? (1u << 29) : (sh & 0xFF) << 8;
  return value;
}

AmdSiRegisterAccess::GrbmSelection::GrbmSelection(AmdSiRegisterAccess& access, uint32_t se, uint32_t sh) : access_(access) {
  access_.grbm_mutex_.lock();
  access_.write(access_.grbm_gfx_index_offset(), grbm_index_value(se, sh));
}

void AmdSiRegisterAccess::GrbmSelection::select(uint32_t se, uint32_t sh) {
  access_.write(access_.grbm_gfx_index_offset(), grbm_index_value(se, sh));
}

AmdSiRegisterAccess::GrbmSelection::~GrbmSelection() {
  access_.write(access_.grbm_gfx_index_offset(), kGrbmBroadcast);
  access_.grbm_mutex_.unlock();
}

uint32_t AmdSiRegisterAccess::srbm_value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  return (pipe & 3) | ((me & 3) << 2) | ((vmid & 0xF) << 4) | ((queue & 7) << 8);
}

AmdSiRegisterAccess::SrbmSelection::SrbmSelection(AmdSiRegisterAccess& access, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid)
    : access_(access) {
  access_.srbm_mutex_.lock();
  if (access_.generation_ == Generation::Gfx7) access_.write(kSrbmGfxCntl, srbm_value(me, pipe, queue, vmid));
}

AmdSiRegisterAccess::SrbmSelection::~SrbmSelection() {
  if (access_.generation_ == Generation::Gfx7) access_.write(kSrbmGfxCntl, 0);
  access_.srbm_mutex_.unlock();
}

}  // namespace hardware::amd_si
