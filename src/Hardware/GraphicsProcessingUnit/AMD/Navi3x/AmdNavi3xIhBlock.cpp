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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIhBlock.hpp"

namespace hardware::amd_navi3x {

const char* ih_block_status_name(IhBlockStatus status) {
  switch (status) {
    case IhBlockStatus::kOk: return "ok";
    case IhBlockStatus::kUnsupported: return "unsupported OSSSYS";
    case IhBlockStatus::kMemory: return "ring memory failed";
    case IhBlockStatus::kNoWriteback: return "no write-back slot";
    case IhBlockStatus::kRing: return "IH ring refused";
    case IhBlockStatus::kIh: return "IH step failed";
    case IhBlockStatus::kNotReady: return "stage out of order";
  }
  return "?";
}

AmdNavi3xIhBlock::~AmdNavi3xIhBlock() {
  hw_fini();
  sw_fini();
}

bool AmdNavi3xIhBlock::fail(IhBlockStatus status) {
  status_ = status;
  return false;
}

bool AmdNavi3xIhBlock::allocate(uint32_t ring_bytes, bool bus_address, RingSlot* slot) {
  // In bus-address mode the IH writes its pointer copies in the two words after the ring (14.1).
  const uint64_t bytes = uint64_t{ring_bytes} + (bus_address ? 8u : 0u);
  GttBuffer b;
  memory_status_ = memory_.allocate(bytes, &b);
  if (memory_status_ != MemoryStatus::kOk) [[unlikely]] {
    // A buffer whose only failure was the TLB flush is still handed out: give it back.
    if (b.valid()) (void)memory_.release(b);
    return fail(IhBlockStatus::kMemory);
  }
  slot->buffer = b;
  return true;
}

bool AmdNavi3xIhBlock::sw_init() {
  status_ = IhBlockStatus::kOk;
  if (!ih_.supported()) [[unlikely]] return fail(IhBlockStatus::kUnsupported);
  if (ring0_.buffer.valid()) [[unlikely]] return fail(IhBlockStatus::kNotReady);
  plan_ = ih_.plan_for(config_.psp_load, config_.msi);
  if (!allocate(plan_.ring0_bytes, plan_.ring0_config.bus_address, &ring0_)) [[unlikely]] return false;
  if (plan_.has_ring1 && !allocate(plan_.ring1_bytes, plan_.ring1_config.bus_address, &ring1_)) [[unlikely]] {
    release(&ring0_);
    return false;
  }
  return true;
}

bool AmdNavi3xIhBlock::build_ring(const amd_core::IhRingConfig& ring_config, uint32_t ring_bytes, amd_core::AmdCoreWriteback& wb,
                                  RingSlot* slot) {
  ArrayView<uint32_t> words;
  if (!slot->buffer.cpu.try_cast<uint32_t>(&words)) [[unlikely]] return fail(IhBlockStatus::kMemory);
  words.fill(0);
  const uint64_t address = ring_config.bus_address ? slot->buffer.bus : slot->buffer.gpu;
  amd_core::AmdCoreIhRing& ring = slot->ring.emplace(ring_config, words, address, wb, mmio_, config_.doorbells);
  const amd_core::IhError e = ring.init(ring_bytes);
  if (e != amd_core::IhError::kNone) [[unlikely]] {
    slot->ring.reset();
    return fail(e == amd_core::IhError::kNoWriteback ? IhBlockStatus::kNoWriteback : IhBlockStatus::kRing);
  }
  return true;
}

bool AmdNavi3xIhBlock::hw_init() {
  status_ = IhBlockStatus::kOk;
  if (!ring0_.buffer.valid() || hw_up_) [[unlikely]] return fail(IhBlockStatus::kNotReady);
  amd_core::AmdCoreWriteback* wb = writeback_.ih_writeback();
  if (wb == nullptr || !wb->valid()) [[unlikely]] return fail(IhBlockStatus::kNoWriteback);
  if (!build_ring(plan_.ring0_config, plan_.ring0_bytes, *wb, &ring0_)) [[unlikely]] return false;
  if (plan_.has_ring1 && !build_ring(plan_.ring1_config, plan_.ring1_bytes, *wb, &ring1_)) [[unlikely]] {
    ring0_.ring.reset();
    return false;
  }
  IhSetup setup;
  setup.dummy_page_bus = memory_.dummy_page_bus();
  setup.psp_load = config_.psp_load;
  setup.msi = config_.msi;
  ih_status_ = ih_.init(setup, *ring0_.ring, ring1_.ring.get());
  if (ih_status_ != IhStatus::kOk) [[unlikely]] {
    ih_.release();
    ring1_.ring.reset();
    ring0_.ring.reset();
    return fail(IhBlockStatus::kIh);
  }
  hw_up_ = true;
  return true;
}

void AmdNavi3xIhBlock::set_clock_gating(bool enable) {
  const IhStatus s = ih_.set_clock_gating(enable);
  if (s != IhStatus::kOk) [[unlikely]] {
    ih_status_ = s;
    status_ = IhBlockStatus::kIh;
  }
}

void AmdNavi3xIhBlock::set_power_gating(bool enable) {
  const IhStatus s = enable ? ih_.enable_sram_power_gating() : ih_.disable_sram_power_gating();
  if (s != IhStatus::kOk) [[unlikely]] {
    ih_status_ = s;
    status_ = IhBlockStatus::kIh;
  }
}

bool AmdNavi3xIhBlock::suspend() {
  if (!hw_up_) [[unlikely]] return fail(IhBlockStatus::kNotReady);
  ih_.disable();
  return true;
}

bool AmdNavi3xIhBlock::resume() {
  status_ = IhBlockStatus::kOk;
  if (!hw_up_) [[unlikely]] return fail(IhBlockStatus::kNotReady);
  ih_status_ = ih_.resume();
  if (ih_status_ != IhStatus::kOk) [[unlikely]] {
    ih_.disable();
    return fail(IhBlockStatus::kIh);
  }
  return true;
}

void AmdNavi3xIhBlock::hw_fini() {
  if (!hw_up_) return;
  ih_.release();
  ring1_.ring.reset();
  ring0_.ring.reset();
  hw_up_ = false;
}

void AmdNavi3xIhBlock::release(RingSlot* slot) {
  slot->ring.reset();
  if (slot->buffer.valid()) {
    const MemoryStatus s = memory_.release(slot->buffer);
    if (s != MemoryStatus::kOk) [[unlikely]] memory_status_ = s;
  }
  slot->buffer = GttBuffer{};
}

void AmdNavi3xIhBlock::sw_fini() {
  hw_fini();
  release(&ring1_);
  release(&ring0_);
}

}  // namespace hardware::amd_navi3x
