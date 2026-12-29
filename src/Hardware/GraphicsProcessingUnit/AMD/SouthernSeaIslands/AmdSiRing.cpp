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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

constexpr uint32_t kTestInitial = 0xCAFEDEAD;
constexpr uint32_t kTestValue = 0xDEADBEEF;
constexpr uint32_t kRptrBlockLog2 = 9;               // log2(4096 / 8): the read-pointer report block (7.8 step 2)
constexpr uint64_t kRingSettleUs = 1000;             // 7.8 step 2: 1 ms before the second control write
constexpr uint32_t kCePartitionGfx6[2] = {0xC000, 0xE000};
constexpr uint32_t kCePartitionGfx7[2] = {0x8000, 0x8000};
constexpr uint32_t kFillerGfx6 = 0x80000000u;        // type-2 packet (10.1)
constexpr uint32_t kFillerGfx7 = 0xFFFF1000u;        // type-3 NOP with the maximum count (10.1)

// A word view of scratch memory the driver owns: DmaBuffer blocks are at least cache-line aligned (so 4-byte aligned), the size is a multiple
// of 4 here, and the view lives no longer than the buffer it was made from.
ArrayView<uint32_t> word_view(ByteView bytes) { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4); }

struct RingRegisters {
  uint32_t cntl, base, rptr_addr, rptr_addr_hi, wptr, rptr;
};

// GFX6 rings 0 to 2 (the GFX7 ring 0 registers sit at the same offsets).
constexpr RingRegisters kRingRegisters[3] = {
    {g6::kCpRb0Cntl, g6::kCpRb0Base, g6::kCpRb0RptrAddr, g6::kCpRb0RptrAddrHi, g6::kCpRb0Wptr, g6::kCpRb0Rptr},
    {g6::kCpRb1Cntl, g6::kCpRb1Base, g6::kCpRb1RptrAddr, g6::kCpRb1RptrAddrHi, g6::kCpRb1Wptr, g6::kCpRb1Rptr},
    {g6::kCpRb2Cntl, g6::kCpRb2Base, g6::kCpRb2RptrAddr, g6::kCpRb2RptrAddrHi, g6::kCpRb2Wptr, g6::kCpRb2Rptr},
};
static_assert(g7::kCpRb0Cntl == g6::kCpRb0Cntl && g7::kCpRb0Base == g6::kCpRb0Base && g7::kCpRb0Wptr == g6::kCpRb0Wptr &&
              g7::kCpRb0RptrAddr == g6::kCpRb0RptrAddr && g7::kCpRb0RptrAddrHi == g6::kCpRb0RptrAddrHi && g7::kCpRb0Rptr == g6::kCpRb0Rptr);

uint32_t ring_count(Generation generation) { return generation == Generation::Gfx6 ? 3 : 1; }

uint32_t log2_of(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }

}  // namespace

// The GPU writes the write-back words behind the CPU's back: read them as single aligned 32-bit loads so a value is never torn. The page
// is 4 KiB aligned and every offset passed here is a multiple of 4 below 4096 (checked by the callers), so the pointer is aligned and inside
// the live DmaBuffer for the duration of the load.
uint32_t load_device_word(ByteView memory, uint32_t offset) {
  const ByteView word = memory.subview(offset, 4);
  driver::dma_invalidate(word);
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
}

void store_device_word(ByteView memory, uint32_t offset, uint32_t value) {
  const ByteView word = memory.subview(offset, 4);
  __atomic_store_n(reinterpret_cast<uint32_t*>(word.data()), value, __ATOMIC_RELEASE);
  driver::dma_clean(word);
}

// --- Write-back page -------------------------------------------------------------------------------------------------------------------

bool AmdSiWriteback::create(allocators::IAllocator& allocator, AmdSiGart& gart) {
  destroy();
  if (!page_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  const Optional<uint64_t> gpu = gart.map_buffer(driver::dma_bus_address(page_.view().data()), kPageBytes, true);
  if (!gpu.has_value()) [[unlikely]] {
    page_.release();
    return false;
  }
  gart_ = &gart;
  gpu_ = gpu.value();
  return true;
}

void AmdSiWriteback::destroy() {
  if (!gart_) return;
  (void)gart_->unmap_buffer(gpu_);
  page_.release();
  gart_ = nullptr;
  gpu_ = 0;
}

uint32_t AmdSiWriteback::read32(uint32_t offset) const {
  if (!gart_ || offset > AmdSiWriteback::kPageWords * 4 - 4 || (offset & 3) != 0) [[unlikely]] return 0;
  return load_device_word(page_.view(), offset);
}

void AmdSiWriteback::write32(uint32_t offset, uint32_t value) {
  if (!gart_ || offset > AmdSiWriteback::kPageWords * 4 - 4 || (offset & 3) != 0) [[unlikely]] return;
  store_device_word(page_.view(), offset, value);
}

// --- CP ring -----------------------------------------------------------------------------------------------------------------------------

bool AmdSiCpRing::create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t bytes) {
  destroy();
  if (index_ >= ring_count(access_.generation())) [[unlikely]] return false;
  if (bytes < kMinBytes || bytes > kMaxBytes || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  if (!ring_.allocate(allocator, bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  const Optional<uint64_t> gpu = gart.map_buffer(driver::dma_bus_address(ring_.view().data()), bytes, true);
  if (!gpu.has_value()) [[unlikely]] {
    ring_.release();
    return false;
  }
  gart_ = &gart;
  gpu_ = gpu.value();
  bytes_ = bytes;
  wptr_ = 0;
  return true;
}

void AmdSiCpRing::destroy() {
  if (!gart_) return;
  (void)gart_->unmap_buffer(gpu_);
  ring_.release();
  gart_ = nullptr;
  writeback_ = nullptr;
  gpu_ = 0;
  bytes_ = 0;
  wptr_ = 0;
}

uint32_t AmdSiCpRing::rptr_register() const { return kRingRegisters[index_].rptr; }
uint32_t AmdSiCpRing::wptr_register() const { return kRingRegisters[index_].wptr; }
uint32_t AmdSiCpRing::cntl_register() const { return kRingRegisters[index_].cntl; }

void AmdSiCpRing::program(AmdSiWriteback* writeback) {
  if (!gart_) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  const RingRegisters& r = kRingRegisters[index_];
  const bool gfx6 = access_.generation() == Generation::Gfx6;
  writeback_ = writeback != nullptr && writeback->ready() ? writeback : nullptr;
  uint32_t cntl = log2_of(bytes_ / 8) << g6::kCpRb0Cntl_RbBufszShift | kRptrBlockLog2 << g6::kCpRb0Cntl_RbBlkszShift;
  if (!writeback_) cntl |= g6::kCpRb0Cntl_RbNoUpdate.mask();
  access_.write(r.cntl, cntl | g6::kCpRb0Cntl_RbRptrWrEna.mask());
  access_.write(r.wptr, 0);
  wptr_ = 0;
  const uint64_t report = writeback_ ? writeback_->rptr_gpu(index_) : 0;
  access_.write(r.rptr_addr, static_cast<uint32_t>(report) & 0xFFFFFFFCu);
  access_.write(r.rptr_addr_hi, static_cast<uint32_t>(report >> 32) & 0xFF);
  if (index_ == 0) access_.write(gfx6 ? g6::kScratchUmsk : g7::kScratchUmsk, writeback_ ? 0xFFu : 0u);
  if (writeback_) writeback_->write32(AmdSiWriteback::kRptrOffset + AmdSiWriteback::kRptrStride * index_, 0);
  access_.time().delay_us(kRingSettleUs);
  access_.write(r.cntl, cntl);
  access_.write(r.base, static_cast<uint32_t>(gpu_ >> 8));
  if (!gfx6) access_.write(g7::kCpRb0BaseHi, static_cast<uint32_t>((gpu_ >> 8) >> 32));
}

uint32_t AmdSiCpRing::read_pointer() {
  const uint32_t mask = bytes_ / 4 - 1;
  if (writeback_) return writeback_->rptr(index_) & mask;
  return access_.read(kRingRegisters[index_].rptr) & mask;
}

uint32_t AmdSiCpRing::free_words() {
  if (!gart_) [[unlikely]] return 0;
  const uint32_t mask = bytes_ / 4 - 1;
  return (read_pointer() - wptr_ - 1) & mask;
}

bool AmdSiCpRing::submit(ArrayView<const uint32_t> packets) {
  if (!gart_ || packets.empty()) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  const uint32_t size_words = bytes_ / 4;
  if (packets.size() >= size_words) [[unlikely]] return false;
  const uint32_t mask = size_words - 1;
  const uint32_t count = static_cast<uint32_t>(packets.size());
  const uint32_t pad = (kAlignWords - ((wptr_ + count) & (kAlignWords - 1))) & (kAlignWords - 1);
  if (count + pad > free_words()) return false;   // the CP has not caught up: the caller retries later
  const ByteView ring = ring_.view();
  uint32_t at = wptr_;
  for (const uint32_t word : packets) {
    store_device_word(ring, at * 4, word);
    at = (at + 1) & mask;
  }
  const uint32_t filler = access_.generation() == Generation::Gfx6 ? kFillerGfx6 : kFillerGfx7;
  for (uint32_t i = 0; i < pad; ++i) {
    store_device_word(ring, at * 4, filler);
    at = (at + 1) & mask;
  }
  wptr_ = at;
  access_.write(kRingRegisters[index_].wptr, wptr_);
  (void)access_.read(kRingRegisters[index_].wptr);   // 10.2: read back to post the write
  return true;
}

// --- 7.11 ------------------------------------------------------------------------------------------------------------------------------

const char* ring_test_status_name(RingTestStatus status) {
  switch (status) {
    case RingTestStatus::Passed: return "passed";
    case RingTestStatus::SubmitFailed: return "submit failed";
    case RingTestStatus::Timeout: return "timed out";
    case RingTestStatus::WrongValue: return "wrong value";
    case RingTestStatus::NoMemory: return "out of memory";
  }
  return "unknown";
}

RingTestStatus ring_test(AmdSiRegisterAccess& access, AmdSiCpRing& ring) {
  const uint32_t scratch = AmdSiPm4Writer::scratch_register(access.generation());
  access.write(scratch, kTestInitial);
  uint32_t words[3] = {};
  AmdSiPm4Writer writer(access.generation(), words);
  writer.scratch_write(kTestValue);
  if (!writer.ok() || !ring.submit(writer.written())) [[unlikely]] return RingTestStatus::SubmitFailed;
  if (!access.wait(scratch, 0xFFFFFFFFu, kTestValue)) [[unlikely]] return RingTestStatus::Timeout;
  return RingTestStatus::Passed;
}

RingTestStatus ib_test(AmdSiRegisterAccess& access, AmdSiCpRing& ring, allocators::IAllocator& allocator, AmdSiGart& gart,
                       AmdSiWriteback& writeback, uint32_t fence_slot, uint32_t sequence, uint8_t ib_opcode, const IbFenceWaiter* waiter) {
  if (fence_slot >= AmdSiWriteback::kFenceSlots || !writeback.ready()) [[unlikely]] return RingTestStatus::SubmitFailed;
  const Generation generation = access.generation();
  driver::DmaBuffer ib;
  if (!ib.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return RingTestStatus::NoMemory;
  const Optional<uint64_t> ib_gpu = gart.map_buffer(driver::dma_bus_address(ib.view().data()), kPageBytes, true);
  if (!ib_gpu.has_value()) [[unlikely]] return RingTestStatus::NoMemory;

  // The IB: the scratch write padded to 8 words (10.3).
  uint32_t ib_words[8] = {};
  AmdSiPm4Writer body(generation, ib_words, ib_opcode);
  body.scratch_write(kTestValue);
  body.pad(8);
  const ByteView ib_memory = ib.view();
  for (uint32_t i = 0; i < body.position(); ++i) store_device_word(ib_memory, i * 4, ib_words[i]);

  const uint32_t scratch = AmdSiPm4Writer::scratch_register(generation);
  access.write(scratch, kTestInitial);
  const uint32_t fence_offset = AmdSiWriteback::kFenceOffset + 8 * fence_slot;
  writeback.write32(fence_offset, sequence - 1);

  // INDIRECT_BUFFER 4 words, the fence (GFX6 COHER_CNTL2 3 + SURFACE_SYNC 5 + EOP 6; GFX7 two EOPs 12).
  uint32_t ring_words[32] = {};
  AmdSiPm4Writer packets(generation, ring_words, ib_opcode);
  packets.indirect_buffer(IbEngine::Draw, ib_gpu.value(), body.position(), 0);
  packets.fence(RingKind::Graphics, writeback.fence_gpu(fence_slot), sequence, true);
  RingTestStatus status = RingTestStatus::Passed;
  if (!body.ok() || !packets.ok() || !ring.submit(packets.written())) [[unlikely]] {
    status = RingTestStatus::SubmitFailed;
  } else {
    bool arrived = false;
    if (waiter && waiter->wait) {
      arrived = waiter->wait(waiter->context, kIbFenceTimeoutUs);   // the fence interrupt, through the device's fence driver
    } else {
      // No fence driver: the word itself is polled, 1 us per step for 1 s.
      uint64_t waited = 0;
      while (writeback.read32(fence_offset) != sequence && waited < kIbFenceTimeoutUs) {
        access.time().delay_us(1);
        ++waited;
      }
      arrived = writeback.read32(fence_offset) == sequence;
    }
    if (!arrived) [[unlikely]] {
      status = RingTestStatus::Timeout;
    } else if (access.read(scratch) != kTestValue) [[unlikely]] {
      status = RingTestStatus::WrongValue;
    }
  }
  // Unmapped before the memory goes back: a CP that is late still finds no page there rather than reused memory.
  (void)gart.unmap_buffer(ib_gpu.value());
  return status;
}

// --- 7.8 ring start --------------------------------------------------------------------------------------------------------------------

CpStartResult start_cp_rings(AmdSiRegisterAccess& access, Chip chip, AmdSiCpRing* const (&rings)[3], AmdSiWriteback& writeback,
                             StartStateStyle style, allocators::IAllocator& allocator) {
  CpStartResult result;
  const Generation generation = access.generation();
  const bool gfx6 = generation == Generation::Gfx6;
  const uint32_t count = ring_count(generation);
  for (uint32_t i = 0; i < count; ++i) {
    if (rings[i] == nullptr || !rings[i]->ready() || rings[i]->index() != i) [[unlikely]] return result;
  }
  const uint32_t scratch_addr = static_cast<uint32_t>((writeback.gpu() + AmdSiWriteback::kScratchOffset) >> 8);

  // Step 1.
  if (gfx6) {
    access.write(g6::kCpSemWaitTimer, 0);
    access.write(g6::kCpSemIncompleteTimerCntl, 0);
    access.write(g6::kCpRbWptrDelay, 0);
    access.write(g6::kCpDebug, 0);
    access.write(g6::kScratchAddr, scratch_addr);
  } else {
    access.write(g7::kCpSemWaitTimer, 0);
    if (chip != Chip::Hawaii) access.write(g7::kCpSemIncompleteTimerCntl, 0);
    access.write(g7::kCpRbWptrDelay, 0);
    access.write(g7::kCpRbVmid, 0);
    access.write(g7::kScratchAddr, scratch_addr);
  }
  // Step 2.
  for (uint32_t i = 0; i < count; ++i) rings[i]->program(writeback.ready() ? &writeback : nullptr);

  // Step 3. The start-up frame is built in a scratch buffer sized for the larger of the two frames.
  const uint32_t frame_words = start_state_words(generation, style) + 8;
  driver::DmaBuffer frame;
  if (!frame.allocate(allocator, uint64_t{frame_words} * 4, kCacheLineBytes)) [[unlikely]] return result;
  AmdSiPm4Writer writer(generation, word_view(frame.view()));
  const uint32_t hardware_contexts = kHardwareContexts;
  if (gfx6) {
    writer.me_initialize(hardware_contexts);
    writer.set_ce_partition_bases(kCePartitionGfx6[0], kCePartitionGfx6[1]);
    if (!writer.ok() || !rings[0]->submit(writer.written())) [[unlikely]] return result;
    access.write(g6::kCpMeCntl, 0);
  } else {
    access.write(g7::kCpMaxContext, hardware_contexts - 1);
    access.write(g7::kCpEndianSwap, 0);
    access.write(g7::kCpDeviceId, 1);
    access.write(g7::kCpMeCntl, 0);
  }
  writer.reset();
  if (!gfx6) writer.set_ce_partition_bases(kCePartitionGfx7[0], kCePartitionGfx7[1]);
  emit_start_state(writer, chip, style);
  if (!writer.ok() || !rings[0]->submit(writer.written())) [[unlikely]] return result;

  // Step 4 (GFX6): CLEAR_STATE on each compute ring.
  for (uint32_t i = 1; i < count; ++i) {
    writer.reset();
    writer.clear_state(true);
    if (!writer.ok() || !rings[i]->submit(writer.written())) [[unlikely]] return result;
  }

  // Step 5.
  bool all = true;
  for (uint32_t i = 0; i < count; ++i) {
    result.ring_test[i] = ring_test(access, *rings[i]);
    all &= result.ring_test[i] == RingTestStatus::Passed;
  }
  result.ok = all;
  return result;
}

}  // namespace hardware::amd_si
