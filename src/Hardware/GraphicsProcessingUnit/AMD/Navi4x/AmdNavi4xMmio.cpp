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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr amd_core::Ip kSlots[reg::kBlockCount] = {
    amd_core::Ip::kGc,    amd_core::Ip::kMmhub, amd_core::Ip::kAthub, amd_core::Ip::kOsssys, amd_core::Ip::kNbio, amd_core::Ip::kHdp,
    amd_core::Ip::kLsdma, amd_core::Ip::kSmuio, amd_core::Ip::kMp0,   amd_core::Ip::kMp1,    amd_core::Ip::kPcie,
};

}  // namespace

amd_core::Ip discovery_slot(reg::Block block) { return kSlots[static_cast<uint32_t>(block)]; }

bool block_required(reg::Block block) { return block != reg::Block::kLsdma && block != reg::Block::kPcie; }

bool bases_from_discovery(const amd_core::DiscoveryTable& table, SegmentBases* out, reg::Block* missing) {
  SegmentBases bases;
  for (uint32_t b = 0; b < reg::kBlockCount; ++b) {
    const reg::Block block = static_cast<reg::Block>(b);
    const amd_core::IpEntry* entry = table.find(kSlots[b], 0);
    if (entry == nullptr || entry->base_count == 0) {
      if (block_required(block)) [[unlikely]] {
        if (missing) *missing = block;
        return false;
      }
      continue;
    }
    const uint32_t count = entry->base_count < kMaxSegments ? entry->base_count : kMaxSegments;
    for (uint32_t s = 0; s < count; ++s) bases.base[b][s] = entry->base[s];
    bases.count[b] = static_cast<uint8_t>(count);
  }
  *out = bases;
  return true;
}

AmdNavi4xMmio::AmdNavi4xMmio(driver::IRegisterSpace& registers, driver::ITimeSource& time, const SegmentBases& bases)
    : registers_(registers), time_(time), bases_(bases) {
  const uint32_t index = word(reg::kBifBxPf0RsmuIndex), data = word(reg::kBifBxPf0RsmuData);
  // The pair itself must be directly reachable, or nothing beyond the window is.
  if (index != kNoWord && data != kNoWord && direct(index) && direct(data)) {
    rsmu_index_ = index;
    rsmu_data_ = data;
  }
}

uint32_t AmdNavi4xMmio::word(reg::Reg r) const {
  const uint32_t block = static_cast<uint32_t>(r.block);
  if (block >= reg::kBlockCount || !bases_.has(r.block, r.segment)) [[unlikely]] return kNoWord;
  const uint64_t address = uint64_t{bases_.base[block][r.segment]} + r.index;
  if (address >= kNoWord) [[unlikely]] return kNoWord;
  return static_cast<uint32_t>(address);
}

bool AmdNavi4xMmio::rsmu(uint32_t w, uint32_t* value, bool write) {
  if (rsmu_index_ == kNoWord || w > 0x3FFFFFFFu) [[unlikely]] return false;   // the byte address must fit the 32-bit index
  kernel::ScopedMutex guard(rsmu_lock_);
  registers_.write32(uint64_t{rsmu_index_} * 4, w * 4);
  if (write) {
    registers_.write32(uint64_t{rsmu_data_} * 4, *value);
  } else {
    *value = registers_.read32(uint64_t{rsmu_data_} * 4);
  }
  return true;
}

uint32_t AmdNavi4xMmio::read_word(uint32_t w) {
  if (direct(w)) return registers_.read32(uint64_t{w} * 4);
  uint32_t value = 0xFFFFFFFFu;
  if (!rsmu(w, &value, false)) [[unlikely]] return 0xFFFFFFFFu;
  return value;
}

void AmdNavi4xMmio::write_word(uint32_t w, uint32_t value) {
  if (direct(w)) {
    registers_.write32(uint64_t{w} * 4, value);
    return;
  }
  (void)rsmu(w, &value, true);   // (dropped when unreachable, as a write to a missing register is)
}

uint32_t AmdNavi4xMmio::smn_read32(uint32_t address) {
  kernel::ScopedMutex guard(smn_lock_);
  write(reg::kBifBx0PcieIndex, address);
  (void)read(reg::kBifBx0PcieIndex);
  return read(reg::kBifBx0PcieData);
}

void AmdNavi4xMmio::smn_write32(uint32_t address, uint32_t value) {
  kernel::ScopedMutex guard(smn_lock_);
  write(reg::kBifBx0PcieIndex, address);
  (void)read(reg::kBifBx0PcieIndex);
  write(reg::kBifBx0PcieData, value);
  (void)read(reg::kBifBx0PcieData);
}

uint32_t AmdNavi4xMmio::read(reg::Reg r) {
  const uint32_t w = word(r);
  if (w == kNoWord) [[unlikely]] return 0xFFFFFFFFu;
  return read_word(w);
}

void AmdNavi4xMmio::write(reg::Reg r, uint32_t value) {
  const uint32_t w = word(r);
  if (w == kNoWord) [[unlikely]] return;
  write_word(w, value);
}

uint32_t AmdNavi4xMmio::update(reg::Reg r, uint32_t mask, uint32_t value) {
  const uint32_t old = read(r);
  write(r, (old & ~mask) | (value & mask));
  return old;
}

void AmdNavi4xMmio::update_if_changed(reg::Reg r, uint32_t mask, uint32_t value) {
  const uint32_t old = read(r);
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) write(r, next);
}

bool AmdNavi4xMmio::poll(reg::Reg r, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint32_t* last) {
  const uint64_t start = time_.now_us();
  for (;;) {
    const uint32_t value = read(r);
    if ((value & mask) == expected) {
      if (last) *last = value;
      return true;
    }
    if (time_.now_us() - start >= timeout_us) [[unlikely]] {
      if (last) *last = value;
      return false;
    }
    time_.delay_us(kPollIntervalUs);
  }
}

// --- GRBM_GFX_CNTL -------------------------------------------------------------------------------------------------------------------------

uint32_t GrbmBanks::value(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  return reg::kGrbmGfxCntl_Pipeid.place(pipe) | reg::kGrbmGfxCntl_Meid.place(me) | reg::kGrbmGfxCntl_Vmid.place(vmid) |
         reg::kGrbmGfxCntl_Queueid.place(queue);
}

GrbmBanks::Selection::Selection(GrbmBanks& banks, uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) : banks_(banks) {
  banks_.lock_.lock();
  banks_.mmio_.write(reg::kGrbmGfxCntl, value(me, pipe, queue, vmid));
}

void GrbmBanks::Selection::reselect(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  banks_.mmio_.write(reg::kGrbmGfxCntl, value(me, pipe, queue, vmid));
}

GrbmBanks::Selection::~Selection() {
  banks_.mmio_.write(reg::kGrbmGfxCntl, 0);
  banks_.lock_.unlock();
}

void GrbmBanks::CoreSelect::select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {
  banks_.mmio_.write(reg::kGrbmGfxCntl, value(me, pipe, queue, vmid));
}

// --- GRBM_GFX_INDEX ------------------------------------------------------------------------------------------------------------------------

uint32_t GfxIndex::value(uint32_t se, uint32_t sa, uint32_t instance) {
  uint32_t v = 0;
  v |= instance == kBroadcast ? reg::kGrbmGfxIndex_InstanceBroadcastWrites.place(1) : reg::kGrbmGfxIndex_InstanceIndex.place(instance);
  v |= sa == kBroadcast ? reg::kGrbmGfxIndex_SaBroadcastWrites.place(1) : reg::kGrbmGfxIndex_SaIndex.place(sa);
  v |= se == kBroadcast ? reg::kGrbmGfxIndex_SeBroadcastWrites.place(1) : reg::kGrbmGfxIndex_SeIndex.place(se);
  return v;
}

GfxIndex::Selection::Selection(GfxIndex& index, uint32_t se, uint32_t sa, uint32_t instance) : index_(index) {
  index_.lock_.lock();
  index_.mmio_.write(reg::kGrbmGfxIndex, value(se, sa, instance));
}

void GfxIndex::Selection::reselect(uint32_t se, uint32_t sa, uint32_t instance) {
  index_.mmio_.write(reg::kGrbmGfxIndex, value(se, sa, instance));
}

GfxIndex::Selection::~Selection() {
  index_.mmio_.write(reg::kGrbmGfxIndex, kGfxIndexBroadcast);
  index_.lock_.unlock();
}

// --- RLC safe mode -------------------------------------------------------------------------------------------------------------------------

bool RlcSafeMode::enter() {
  kernel::ScopedMutex guard(lock_);
  if (depth_ == 0) {
    const uint32_t cmd = reg::kRlcSafeMode_Cmd.place(1);
    mmio_.write(reg::kRlcSafeMode, cmd | reg::kRlcSafeMode_Message.place(1));
    if (!mmio_.poll(reg::kRlcSafeMode, cmd, 0)) [[unlikely]] return false;
  }
  ++depth_;
  return true;
}

void RlcSafeMode::leave() {
  kernel::ScopedMutex guard(lock_);
  if (depth_ == 0) [[unlikely]] return;   // unbalanced: nothing to leave
  if (--depth_ == 0) mmio_.write(reg::kRlcSafeMode, reg::kRlcSafeMode_Cmd.place(1));
}

uint32_t RlcSafeMode::depth() const {
  kernel::ScopedMutex guard(lock_);
  return depth_;
}

// --- SMUIO ---------------------------------------------------------------------------------------------------------------------------------

uint64_t read_gpu_clock(AmdNavi4xMmio& mmio) {
  const uint32_t upper = mmio.read(reg::kGoldenTscCountUpper);
  uint32_t lower = mmio.read(reg::kGoldenTscCountLower);
  const uint32_t upper_again = mmio.read(reg::kGoldenTscCountUpper);
  if (upper_again != upper) lower = mmio.read(reg::kGoldenTscCountLower);
  return (uint64_t{reg::kGoldenTscCountUpper_Goldentsccountupper.take(upper_again)} << 32) | lower;
}

void read_rom(AmdNavi4xMmio& mmio, uint32_t index, ArrayView<uint32_t> out) {
  mmio.write(reg::kRomIndex, index);
  for (uint32_t& value : out) value = mmio.read(reg::kRomData);
}

}  // namespace hardware::amd_navi4x
