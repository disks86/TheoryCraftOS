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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {
namespace {

constexpr const char* kSpaceNames[kIndexSpaceCount] = {"PCIE", "MC RS400", "MC RS600", "MC RS690", "MC RV515", "MC RS780", "PCIE port", "RCU",
                                                       "UVD context", "SMC", "CG", "PIF PHY0", "PIF PHY1", "CIK PCIE", "DIDT"};

}  // namespace

const char* index_space_name(IndexSpace space) {
  const uint32_t index = static_cast<uint32_t>(space);
  return index < kIndexSpaceCount ? kSpaceNames[index] : "unknown";
}

bool memory_controller_space(const AmdRadeonChip& chip, IndexSpace* out) {
  switch (chip.family()) {
    case Family::RS400:
    case Family::RS480: *out = IndexSpace::McRs400; return true;
    case Family::RS600: *out = IndexSpace::McRs600; return true;
    case Family::RS690:
    case Family::RS740: *out = IndexSpace::McRs690; return true;
    case Family::RV515:
    case Family::R520:
    case Family::RV530:
    case Family::RV560:
    case Family::RV570:
    case Family::R580: *out = IndexSpace::McRv515; return true;
    case Family::RS780:
    case Family::RS880: *out = IndexSpace::McRs780; return true;
    default: return false;
  }
}

AmdRadeonRegisterAccess::AmdRadeonRegisterAccess(driver::IRegisterSpace& space, const AmdRadeonChip& chip, driver::ITimeSource& time)
    : space_(space), chip_(chip), time_(time) {}

// ---- 6.1

uint32_t AmdRadeonRegisterAccess::read(uint32_t reg) {
  if ((reg & 3) != 0) [[unlikely]] {
    __atomic_fetch_add(&rejected_, 1, __ATOMIC_RELAXED);
    return 0xffffffffu;
  }
  if (uint64_t{reg} + 4 <= space_.length()) return space_.read32(reg);
  return read_through_index(reg);
}

void AmdRadeonRegisterAccess::write(uint32_t reg, uint32_t value) {
  if ((reg & 3) != 0) [[unlikely]] {
    __atomic_fetch_add(&rejected_, 1, __ATOMIC_RELAXED);
    return;
  }
  if (uint64_t{reg} + 4 <= space_.length()) {
    space_.write32(reg, value);
    return;
  }
  write_through_index(reg, value);
}

uint32_t AmdRadeonRegisterAccess::update(uint32_t reg, uint32_t mask, uint32_t value) {
  const uint32_t old = read(reg);
  write(reg, (old & ~mask) | (value & mask));
  return old;
}

uint32_t AmdRadeonRegisterAccess::read_through_index(uint32_t reg) {
  kernel::ScopedMutex guard(mm_lock_);
  space_.write32(kMmIndex, reg);
  return space_.read32(kMmData);
}

void AmdRadeonRegisterAccess::write_through_index(uint32_t reg, uint32_t value) {
  kernel::ScopedMutex guard(mm_lock_);
  space_.write32(kMmIndex, reg);
  space_.write32(kMmData, value);
}

// ---- 6.1 step 5

bool AmdRadeonRegisterAccess::io_read(uint32_t reg, uint32_t* value) {
  if (io_ == nullptr) [[unlikely]] return false;
  if ((reg & 3) != 0) [[unlikely]] {
    __atomic_fetch_add(&rejected_, 1, __ATOMIC_RELAXED);
    return false;
  }
  if (uint64_t{reg} + 4 <= io_->length()) {
    *value = io_->read32(reg);
    return true;
  }
  if (io_->length() < 8) [[unlikely]] return false;   // not even the index/data pair: a broken BAR
  kernel::ScopedMutex guard(io_lock_);
  io_->write32(kMmIndex, reg);
  *value = io_->read32(kMmData);
  return true;
}

bool AmdRadeonRegisterAccess::io_write(uint32_t reg, uint32_t value) {
  if (io_ == nullptr) [[unlikely]] return false;
  if ((reg & 3) != 0) [[unlikely]] {
    __atomic_fetch_add(&rejected_, 1, __ATOMIC_RELAXED);
    return false;
  }
  if (uint64_t{reg} + 4 <= io_->length()) {
    io_->write32(reg, value);
    return true;
  }
  if (io_->length() < 8) [[unlikely]] return false;
  kernel::ScopedMutex guard(io_lock_);
  io_->write32(kMmIndex, reg);
  io_->write32(kMmData, value);
  return true;
}

// ---- 6.2

bool AmdRadeonRegisterAccess::r300_a11() {
  int8_t known = __atomic_load_n(&r300_a11_, __ATOMIC_ACQUIRE);
  if (known < 0) {
    // Only an R300 can have the erratum; other chips never read CONFIG_CNTL for it. Two threads may both read it: same answer.
    known = chip_.is(Family::R300) && (space_.read32(kConfigCntl) & kRevisionMask) == kRevisionA11 ? 1 : 0;
    __atomic_store_n(&r300_a11_, known, __ATOMIC_RELEASE);
  }
  return known == 1;
}

void AmdRadeonRegisterAccess::pll_after_index() {
  if (chip_.pll_dummy_reads()) {
    (void)space_.read32(kClockCntlData);
    (void)space_.read32(kCrtcGenCntl);
  }
}

void AmdRadeonRegisterAccess::pll_after_data() {
  if (chip_.pll_delay()) time_.delay_us(kPllDelayUs);
  if (r300_a11()) {
    // Save the index register, write it back without the register number and the write enable, read the data register, restore.
    const uint32_t saved = space_.read32(kClockCntlIndex);
    space_.write32(kClockCntlIndex, saved & ~(kPllIndexMask | kPllWriteEnable));
    (void)space_.read32(kClockCntlData);
    space_.write32(kClockCntlIndex, saved);
  }
}

void AmdRadeonRegisterAccess::select_pll_divider_set(uint32_t set) {
  kernel::ScopedMutex guard(pll_lock_);
  const uint32_t index = space_.read32(kClockCntlIndex);
  space_.write32(kClockCntlIndex, (index & ~0x300u) | (set & 3u) << 8);
  pll_after_index();
}

void AmdRadeonRegisterAccess::pll_park_index() {
  kernel::ScopedMutex guard(pll_lock_);
  space_.write32(kClockCntlIndex, 0);
}

uint32_t AmdRadeonRegisterAccess::pll_read_locked(uint32_t reg) {
  space_.write8(kClockCntlIndex, static_cast<uint8_t>(reg & kPllIndexMask));
  pll_after_index();
  const uint32_t value = space_.read32(kClockCntlData);
  pll_after_data();
  return value;
}

void AmdRadeonRegisterAccess::pll_write_locked(uint32_t reg, uint32_t value) {
  space_.write8(kClockCntlIndex, static_cast<uint8_t>((reg & kPllIndexMask) | kPllWriteEnable));
  pll_after_index();
  space_.write32(kClockCntlData, value);
  pll_after_data();
}

uint32_t AmdRadeonRegisterAccess::pll_read(uint32_t reg) {
  (void)r300_a11();   // read CONFIG_CNTL outside the PLL sequence
  kernel::ScopedMutex guard(pll_lock_);
  return pll_read_locked(reg);
}

void AmdRadeonRegisterAccess::pll_write(uint32_t reg, uint32_t value) {
  (void)r300_a11();
  kernel::ScopedMutex guard(pll_lock_);
  pll_write_locked(reg, value);
}

uint32_t AmdRadeonRegisterAccess::pll_update(uint32_t reg, uint32_t mask, uint32_t value) {
  (void)r300_a11();
  kernel::ScopedMutex guard(pll_lock_);
  const uint32_t old = pll_read_locked(reg);
  pll_write_locked(reg, (old & ~mask) | (value & mask));
  return old;
}

// ---- 5.2

AmdRadeonRegisterAccess::Pair AmdRadeonRegisterAccess::pair_of(IndexSpace space) {
  // Index and data offsets of section 5.2, in the order of IndexSpace.
  static constexpr Pair kPairs[kIndexSpaceCount] = {
      {0x0030, 0x0034}, {0x0168, 0x016c}, {0x0070, 0x0074}, {0x0078, 0x007c}, {0x0070, 0x0074}, {0x28f8, 0x28fc}, {0x0038, 0x003c}, {0x0100, 0x0104},
      {0xf4a0, 0xf4a4}, {0x0200, 0x0204}, {0x08f8, 0x08fc}, {0x0008, 0x000c}, {0x0010, 0x0014}, {0x0038, 0x003c}, {0xca00, 0xca04},
  };
  return kPairs[static_cast<uint32_t>(space)];
}

uint32_t AmdRadeonRegisterAccess::index_value(IndexSpace space, uint32_t reg, bool write) const {
  switch (space) {
    case IndexSpace::Pcie: return reg & pcie_mask_;
    case IndexSpace::McRs400: return (reg & 0xff) | (write ? 0x100u : 0u);                         // bits 7:0, bit 8 write enable
    case IndexSpace::McRs600: return (reg & 0xffff) | (1u << 21) | (write ? 1u << 23 : 0u);         // bit 21 always, bit 23 write enable
    case IndexSpace::McRs690:
    case IndexSpace::McRs780: return (reg & 0x1ff) | (write ? 1u << 9 : 0u);                        // bits 8:0, bit 9 write enable
    case IndexSpace::McRv515: return (write ? 0xff0000u : 0x7f0000u) | (reg & 0xffff);
    case IndexSpace::Rcu: return reg & 0x1fff;
    case IndexSpace::UvdContext: return reg & 0x1ff;
    case IndexSpace::Cg:
    case IndexSpace::PifPhy0:
    case IndexSpace::PifPhy1: return reg & 0xffff;
    case IndexSpace::PciePort:
    case IndexSpace::Smc:
    case IndexSpace::CikPcie:
    case IndexSpace::Didt: return reg;
  }
  return reg;
}

uint32_t AmdRadeonRegisterAccess::indexed_read_locked(IndexSpace space, uint32_t reg) {
  const Pair pair = pair_of(space);
  space_.write32(pair.index, index_value(space, reg, false));
  if (space == IndexSpace::PciePort || space == IndexSpace::CikPcie) (void)space_.read32(pair.index);   // read the index back
  const uint32_t value = space_.read32(pair.data);
  switch (space) {
    case IndexSpace::McRs400: space_.write32(pair.index, 0xff); break;            // park the index
    case IndexSpace::McRs690:
    case IndexSpace::McRs780: space_.write32(pair.index, 0x1ff); break;           // the address field all ones (see the status file)
    case IndexSpace::McRv515: space_.write32(pair.index, 0); break;
    default: break;
  }
  return value;
}

void AmdRadeonRegisterAccess::indexed_write_locked(IndexSpace space, uint32_t reg, uint32_t value) {
  const Pair pair = pair_of(space);
  space_.write32(pair.index, index_value(space, reg, true));
  if (space == IndexSpace::PciePort || space == IndexSpace::CikPcie) (void)space_.read32(pair.index);
  space_.write32(pair.data, value);
  switch (space) {
    case IndexSpace::CikPcie: (void)space_.read32(pair.data); break;               // read the data back after a write
    case IndexSpace::McRs400: space_.write32(pair.index, 0xff); break;
    case IndexSpace::McRs690:
    case IndexSpace::McRs780: space_.write32(pair.index, 0x7f); break;
    case IndexSpace::McRv515: space_.write32(pair.index, 0); break;
    default: break;
  }
}

uint32_t AmdRadeonRegisterAccess::indexed_read(IndexSpace space, uint32_t reg) {
  kernel::ScopedMutex guard(pair_locks_[static_cast<uint32_t>(space)]);
  return indexed_read_locked(space, reg);
}

void AmdRadeonRegisterAccess::indexed_write(IndexSpace space, uint32_t reg, uint32_t value) {
  kernel::ScopedMutex guard(pair_locks_[static_cast<uint32_t>(space)]);
  indexed_write_locked(space, reg, value);
}

uint32_t AmdRadeonRegisterAccess::indexed_update(IndexSpace space, uint32_t reg, uint32_t mask, uint32_t value) {
  kernel::ScopedMutex guard(pair_locks_[static_cast<uint32_t>(space)]);
  const uint32_t old = indexed_read_locked(space, reg);
  indexed_write_locked(space, reg, (old & ~mask) | (value & mask));
  return old;
}

// ---- 6.3

void AmdRadeonRegisterAccess::program_golden(ArrayView<const GoldenRegister> table) {
  for (const GoldenRegister& entry : table) {
    if (entry.and_mask == 0xffffffffu) {
      write(entry.reg, entry.or_value);
      continue;
    }
    const uint32_t value = (read(entry.reg) & ~entry.and_mask) | (entry.or_value & entry.and_mask);
    write(entry.reg, value);
  }
}

// ---- ATOM host

uint32_t AmdRadeonAtomHost::read_register(uint32_t reg) { return access_.read(reg << 2); }

void AmdRadeonAtomHost::write_register(uint32_t reg, uint32_t value) { access_.write(reg << 2, value); }

uint32_t AmdRadeonAtomHost::read_io(uint32_t reg) {
  uint32_t value = 0;
  if (access_.has_io() && access_.io_read(reg << 2, &value)) return value;
  return access_.read(reg << 2);
}

void AmdRadeonAtomHost::write_io(uint32_t reg, uint32_t value) {
  if (access_.has_io() && access_.io_write(reg << 2, value)) return;
  access_.write(reg << 2, value);
}

uint32_t AmdRadeonAtomHost::read_mc(uint32_t reg) {
  IndexSpace space;
  if (!memory_controller_space(access_.chip(), &space)) {
    ++unserved_;
    return 0;
  }
  return access_.indexed_read(space, reg);
}

void AmdRadeonAtomHost::write_mc(uint32_t reg, uint32_t value) {
  IndexSpace space;
  if (!memory_controller_space(access_.chip(), &space)) {
    ++unserved_;
    return;
  }
  access_.indexed_write(space, reg, value);
}

uint32_t AmdRadeonAtomHost::read_pll(uint32_t reg) {
  if (!pll_available()) {
    ++unserved_;
    return 0;
  }
  return access_.pll_read(reg);
}

void AmdRadeonAtomHost::write_pll(uint32_t reg, uint32_t value) {
  if (!pll_available()) {
    ++unserved_;
    return;
  }
  access_.pll_write(reg, value);
}

void AmdRadeonAtomHost::delay_us(uint32_t microseconds) { access_.time().delay_us(microseconds); }

void AmdRadeonAtomHost::delay_ms(uint32_t milliseconds) { access_.time().delay_us(uint64_t{milliseconds} * 1000); }

uint64_t AmdRadeonAtomHost::now_us() { return access_.time().now_us(); }

}  // namespace hardware::amd_radeon
