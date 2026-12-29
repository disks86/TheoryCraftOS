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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace ni = reg::ni;
using amd_radeon::RingIndex;

constexpr uint32_t kRptrRegister[3] = {ni::kCpRb0Rptr, ni::kCpRb1Rptr, ni::kCpRb2Rptr};
constexpr uint32_t kWptrRegister[3] = {ni::kCpRb0Wptr, ni::kCpRb1Wptr, ni::kCpRb2Wptr};
static_assert(ni::kCpRb0Rptr == eg::kCpRbRptr && ni::kCpRb0Wptr == eg::kCpRbWptr);

uint32_t index_of(RingIndex index) { return static_cast<uint32_t>(index); }

}  // namespace

uint32_t AmdEvergreenGfxRing::read_rptr() {
  // 10.1: all three rings' CP_RBn_RPTR_ADDR point at wb + 1024, so only ring 0 reads the mirror.
  if (ring_ == 0 && !writeback_.empty()) return wb::load(writeback_, wb::kCpRptr);
  return hw_.mmio.read32(kRptrRegister[ring_]);
}

void AmdEvergreenGfxRing::write_wptr(uint32_t wptr) {
  hw_.mmio.write32(kWptrRegister[ring_], wptr);
  (void)hw_.mmio.read32(kWptrRegister[ring_]);   // posting read (6.2; R600R700.md 10.4 on the Evergreen path)
}

void AmdEvergreenGfxRing::hdp_flush_register() { hw_.mmio.write32(eg::kHdpMemCoherencyFlushCntl, 1); }

void AmdEvergreenGfxScratch::emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) {
  (void)pm4::emit_set_config_reg(ring, register_, value);
}

uint32_t AmdEvergreenGfxScratch::ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) {
  AmdEvergreenWordWriter writer(ib);
  if (!pm4::emit_set_config_reg(writer, register_, value) || writer.overflowed()) [[unlikely]] return 0;
  return writer.used();
}

uint32_t AmdEvergreenFenceSource::read_fence_slot() {
  if (!writeback_.empty()) return wb::load(writeback_, slot_);
  return mmio_ != nullptr && scratch_ != 0 ? mmio_->read32(scratch_) : 0;
}

bool AmdEvergreenFenceSource::locked_up() {
  // Asked only while a fence of the ring is waited for, so fences are outstanding.
  return ring_.lockup_check(pointers_.read_rptr() & ring_.mask(), time_.now_us(), lockup_timeout_us_, true);
}

bool AmdEvergreenRingPackets::gfx(RingIndex index) const {
  return index == RingIndex::Gfx || (chip_.cayman_path() && (index == RingIndex::Cp1 || index == RingIndex::Cp2));
}

int AmdEvergreenRingPackets::dma_engine(RingIndex index) const {
  if (index == RingIndex::Dma0) return 0;
  if (index == RingIndex::Dma1 && chip_.has_second_dma()) return 1;
  return -1;
}

pm4::IbCallConfig AmdEvergreenRingPackets::ib_config(RingIndex index) const {
  pm4::IbCallConfig config;
  config.cayman = chip_.cayman_path();
  config.rptr_save_register = config_.rptr_save_register;
  config.next_rptr_address = config_.writeback_address != 0 ? config_.writeback_address + wb::next_rptr_slot(index_of(index)) : 0;
  return config;
}

pm4::FenceConfig AmdEvergreenRingPackets::fence_config(RingIndex index) const {
  pm4::FenceConfig config;
  config.cayman = chip_.cayman_path();
  config.fence_address = config_.writeback_address != 0 ? config_.writeback_address + wb::fence_slot(index_of(index)) : 0;
  config.fence_scratch_register = config_.fence_scratch_register;
  return config;
}

uint32_t AmdEvergreenRingPackets::ib_words(RingIndex index) const {
  if (gfx(index)) return pm4::ib_call_words(ib_config(index));
  if (dma_engine(index) >= 0) return dma::write_words(1) + 7 + dma::kIbPacketWords;
  if (index == RingIndex::Uvd && uvd_) return amd_radeon::uvd_packet::kIbWords;
  if (vce(index)) return kVceIbWords;
  return 0;
}

uint32_t AmdEvergreenRingPackets::fence_words(RingIndex index) const {
  if (gfx(index)) return pm4::fence_words(fence_config(index));
  if (dma_engine(index) >= 0) return dma::kFenceWords;
  if (index == RingIndex::Uvd && uvd_) return amd_radeon::uvd_packet::kFenceWords;
  if (vce(index)) return kVceFenceWords;
  return 0;
}

bool AmdEvergreenRingPackets::emit_semaphore(amd_radeon::AmdRadeonRing& ring, RingIndex index, uint64_t address, bool wait) {
  if (gfx(index)) return pm4::emit_semaphore(ring, address, wait);
  if (dma_engine(index) >= 0) return dma::emit_semaphore(ring, address, wait);
  if (index == RingIndex::Uvd && uvd_) return uvd_->emit_semaphore(ring, index, address, wait);
  if (amd_radeon::IAmdRadeonCpPackets* packets = vce(index)) return packets->emit_semaphore(ring, index, address, wait);
  return false;
}

void AmdEvergreenRingPackets::emit_vm_flush(amd_radeon::AmdRadeonRing& ring, RingIndex index, uint32_t vm_id, uint64_t directory_address) {
  // UVD has no VM (13.1): a flush on its ring is refused like any other (the UVD packets write nothing for it either).
  bool ok = false;
  if (chip_.cayman_path()) {
    if (gfx(index)) ok = pm4::emit_vm_flush(ring, vm_id, directory_address);
    else if (dma_engine(index) >= 0) ok = dma::emit_vm_flush(ring, vm_id, directory_address);
  }
  if (!ok) [[unlikely]] refuse();
}

void AmdEvergreenRingPackets::emit_ib(amd_radeon::AmdRadeonRing& ring, RingIndex index, const amd_radeon::IbCall& call) {
  if (call.constant) [[unlikely]] {   // constant-engine IBs are Tahiti and later
    refuse();
    return;
  }
  if (index == RingIndex::Uvd) {
    if (!uvd_ || call.vm_id != 0) [[unlikely]] {
      refuse();
      return;
    }
    uvd_->emit_ib(ring, index, call);
    return;
  }
  if (index == RingIndex::Vce1 || index == RingIndex::Vce2) {
    // VCE IBs run without a VM (13.2).
    amd_radeon::IAmdRadeonCpPackets* packets = vce(index);
    if (!packets || call.vm_id != 0) [[unlikely]] {
      refuse();
      return;
    }
    packets->emit_ib(ring, index, call);
    return;
  }
  if (gfx(index)) {
    const pm4::IbCallConfig config = ib_config(index);
    if (!pm4::emit_ib_call(ring, config, (ring.wptr() + pm4::kModeControlWords) & ring.mask(), call.address, call.words, call.vm_id))
        [[unlikely]] refuse();
    return;
  }
  const int engine = dma_engine(index);
  if (engine < 0) [[unlikely]] {
    refuse();
    return;
  }
  const bool cayman = chip_.cayman_path();
  // Check the packet before writing the bookkeeping, so that a refusal writes nothing.
  if ((call.address & 0x1F) != 0 || call.address > dma::kAddressMask40 || call.words == 0 || call.words > dma::kMaxCount ||
      call.vm_id > 15 || (!cayman && call.vm_id != 0)) [[unlikely]] {
    refuse();
    return;
  }
  if (config_.writeback_address != 0) {
    const uint32_t after_write = ring.wptr() + dma::write_words(1);
    const uint32_t next = (after_write + ((5u - (after_write & 7)) & 7) + dma::kIbPacketWords) & ring.mask();
    const uint32_t data[1] = {next};
    (void)dma::emit_write(ring, config_.writeback_address + wb::next_rptr_slot(index_of(index)), ArrayView<const uint32_t>(data));
  }
  while ((ring.wptr() & 7) != 5 && ring.remaining() != 0) ring.write(dma::kNop);
  (void)dma::emit_ib_packet(ring, cayman, call.address, call.words, call.vm_id);
}

void AmdEvergreenRingPackets::emit_fence(amd_radeon::AmdRadeonRing& ring, RingIndex index, uint64_t seq) {
  bool ok = false;
  if (gfx(index)) {
    ok = pm4::emit_fence(ring, fence_config(index), static_cast<uint32_t>(seq));
  } else if (dma_engine(index) >= 0 && config_.writeback_address != 0) {
    ok = dma::emit_fence(ring, config_.writeback_address + wb::fence_slot(index_of(index)), static_cast<uint32_t>(seq));
  } else if (index == RingIndex::Uvd && uvd_) {
    uvd_->emit_fence(ring, index, seq);
    ok = true;
  } else if (amd_radeon::IAmdRadeonCpPackets* packets = vce(index)) {
    packets->emit_fence(ring, index, seq);
    ok = true;
  }
  if (!ok) [[unlikely]] refuse();
}

}  // namespace hardware::amd_evergreen
