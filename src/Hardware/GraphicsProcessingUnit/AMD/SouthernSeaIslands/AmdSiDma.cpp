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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

constexpr uint32_t kTestInitial = 0xCAFEDEAD;
constexpr uint32_t kTestValue = 0xDEADBEEF;
constexpr uint64_t kSoftResetUs = 50;             // 7.10 step 1 / 2
constexpr uint32_t kPointerMask = 0x3FFFC;        // 7.10: pointers are byte offsets
constexpr uint32_t kCmdVmidForce = 1u << 31;      // 7.10 GFX6 step 6

static_assert(g6::kDma1RegisterOffset == kDmaEngineStride && g7::kSdma1RegisterOffset == kDmaEngineStride);
static_assert(g7::kSdma1Cntl == g7::kSdma0Cntl + kDmaEngineStride);

uint32_t log2_of(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }

// A word view of a DmaBuffer the driver owns: blocks are at least cache-line aligned, the size here is a multiple of 4, and the view does
// not outlive the buffer.
ArrayView<uint32_t> word_view(ByteView bytes) { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4); }

void soft_reset(AmdSiRegisterAccess& access, uint32_t bits) {
  const uint32_t reset = g6::kSrbmSoftReset;   // the same offset on GFX7
  access.write(reset, access.read(reset) | bits);
  (void)access.read(reset);
  access.time().delay_us(kSoftResetUs);
  access.write(reset, access.read(reset) & ~bits);
  (void)access.read(reset);
}
static_assert(g6::kSrbmSoftReset == g7::kSrbmSoftReset);

uint32_t engine_register(uint32_t engine0_register, uint32_t engine) { return engine0_register + kDmaEngineStride * engine; }

// Polls the write-back word at `offset` for `wanted`, 1 us per step, `polls` times after the first read.
bool poll_word(AmdSiRegisterAccess& access, AmdSiWriteback& writeback, uint32_t offset, uint32_t wanted, uint64_t polls) {
  for (uint64_t i = 0; i < polls; ++i) {
    if (writeback.read32(offset) == wanted) return true;
    access.time().delay_us(1);
  }
  return writeback.read32(offset) == wanted;
}

}  // namespace

// --- Ring ----------------------------------------------------------------------------------------------------------------------------------

bool AmdSiDmaRing::create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t bytes) {
  destroy();
  if (engine_ >= kDmaEngineCount) [[unlikely]] return false;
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

void AmdSiDmaRing::destroy() {
  if (!gart_) return;
  if (enabled_) disable();
  (void)gart_->unmap_buffer(gpu_);
  ring_.release();
  gart_ = nullptr;
  writeback_ = nullptr;
  gpu_ = 0;
  bytes_ = 0;
  wptr_ = 0;
}

void AmdSiDmaRing::program(AmdSiWriteback* writeback) {
  if (!gart_) [[unlikely]] return;
  kernel::ScopedMutex lock(mutex_);
  writeback_ = writeback != nullptr && writeback->ready() ? writeback : nullptr;
  const uint64_t report = writeback_ ? writeback_->dma_rptr_gpu(engine_) : 0;
  if (writeback_) writeback_->write32(AmdSiWriteback::kDmaRptrOffset + AmdSiWriteback::kDmaStride * engine_, 0);
  const uint32_t size = log2_of(bytes_ / 4);
  wptr_ = 0;
  if (access_.generation() == Generation::Gfx6) {
    // Step 2 (the semaphore timers) is not written: the document gives no offsets for the GFX6 DMA_SEM_* registers (status file).
    uint32_t cntl = size << g6::kDmaRbCntl_DmaRbSizeShift;
    if (writeback_) cntl |= g6::kDmaRbCntl_DmaRptrWritebackEnable.mask();
    access_.write(register_offset(g6::kDmaRbCntl), cntl);                                                   // step 3
    access_.write(register_offset(g6::kDmaRbRptr), 0);
    access_.write(register_offset(g6::kDmaRbWptr), 0);
    access_.write(register_offset(g6::kDmaRbRptrAddrHi), static_cast<uint32_t>(report >> 32) & 0xFF);       // step 4
    access_.write(register_offset(g6::kDmaRbRptrAddrLo), static_cast<uint32_t>(report) & 0xFFFFFFFCu);
    access_.write(register_offset(g6::kDmaRbBase), static_cast<uint32_t>(gpu_ >> 8));                         // step 5
    access_.write(register_offset(g6::kDmaIbCntl), g6::kDmaIbCntl_DmaIbEnable.mask() | kCmdVmidForce);       // step 6
    access_.update(register_offset(g6::kDmaCntl), g6::kDmaCntl_CtxemptyIntEnable.mask(), 0);                  // step 7
    access_.write(register_offset(g6::kDmaRbWptr), wptr_ << 2);                                               // step 8
    access_.write(register_offset(g6::kDmaRbCntl), cntl | g6::kDmaRbCntl_DmaRbEnable.mask());
  } else {
    access_.update(register_offset(g7::kSdma0Cntl), g7::kSdma0Cntl_AutoCtxswEnable.mask(), 0);              // step 5
    access_.write(register_offset(g7::kSdma0SemIncompleteTimerCntl), 0);                                      // step 6
    access_.write(register_offset(g7::kSdma0SemWaitFailTimerCntl), 0);
    uint32_t cntl = size << g7::kSdma0GfxRbCntl_SdmaRbSizeShift;
    if (writeback_) cntl |= g7::kSdma0GfxRbCntl_SdmaRptrWritebackEnable.mask();
    access_.write(register_offset(g7::kSdma0GfxRbCntl), cntl);
    access_.write(register_offset(g7::kSdma0GfxRbRptr), 0);
    access_.write(register_offset(g7::kSdma0GfxRbWptr), 0);
    access_.write(register_offset(g7::kSdma0GfxRbRptrAddrHi), static_cast<uint32_t>(report >> 32));
    access_.write(register_offset(g7::kSdma0GfxRbRptrAddrLo), static_cast<uint32_t>(report) & 0xFFFFFFFCu);
    access_.write(register_offset(g7::kSdma0GfxRbBase), static_cast<uint32_t>(gpu_ >> 8));
    access_.write(register_offset(g7::kSdma0GfxRbBaseHi), static_cast<uint32_t>(gpu_ >> 40));
    access_.write(register_offset(g7::kSdma0GfxRbWptr), wptr_ << 2);
    access_.write(register_offset(g7::kSdma0GfxRbCntl), cntl | g7::kSdma0GfxRbCntl_SdmaRbEnable.mask());
    access_.write(register_offset(g7::kSdma0GfxIbCntl), g7::kSdma0GfxIbCntl_SdmaIbEnable.mask());
  }
  enabled_ = true;
}

void AmdSiDmaRing::disable() {
  kernel::ScopedMutex lock(mutex_);
  if (access_.generation() == Generation::Gfx6) {
    access_.update(register_offset(g6::kDmaRbCntl), g6::kDmaRbCntl_DmaRbEnable.mask(), 0);
  } else {
    access_.update(register_offset(g7::kSdma0GfxRbCntl), g7::kSdma0GfxRbCntl_SdmaRbEnable.mask(), 0);
    access_.update(register_offset(g7::kSdma0GfxIbCntl), g7::kSdma0GfxIbCntl_SdmaIbEnable.mask(), 0);
  }
  enabled_ = false;
}

uint32_t AmdSiDmaRing::read_pointer() {
  const uint32_t mask = bytes_ / 4 - 1;
  uint32_t value = 0;
  if (writeback_) {
    value = writeback_->read32(AmdSiWriteback::kDmaRptrOffset + AmdSiWriteback::kDmaStride * engine_);
  } else {
    value = access_.read(register_offset(access_.generation() == Generation::Gfx6 ? g6::kDmaRbRptr : g7::kSdma0GfxRbRptr));
  }
  return ((value & kPointerMask) >> 2) & mask;
}

uint32_t AmdSiDmaRing::free_words() {
  if (!gart_) [[unlikely]] return 0;
  const uint32_t mask = bytes_ / 4 - 1;
  return (read_pointer() - wptr_ - 1) & mask;
}

bool AmdSiDmaRing::submit(ArrayView<const uint32_t> packets) {
  if (!gart_ || !enabled_ || packets.empty()) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  const uint32_t size_words = bytes_ / 4;
  if (packets.size() >= size_words) [[unlikely]] return false;
  const uint32_t mask = size_words - 1;
  const uint32_t count = static_cast<uint32_t>(packets.size());
  const uint32_t pad = (kDmaAlignWords - (count & (kDmaAlignWords - 1))) & (kDmaAlignWords - 1);
  if (count + pad > free_words()) return false;   // the engine has not caught up: the caller retries later
  const ByteView ring = ring_.view();
  uint32_t at = wptr_;
  for (const uint32_t word : packets) {
    store_device_word(ring, at * 4, word);
    at = (at + 1) & mask;
  }
  const uint32_t filler = access_.generation() == Generation::Gfx6 ? kDmaNopGfx6 : kDmaNopGfx7;
  for (uint32_t i = 0; i < pad; ++i) {
    store_device_word(ring, at * 4, filler);
    at = (at + 1) & mask;
  }
  wptr_ = at;
  const uint32_t wptr_register = register_offset(access_.generation() == Generation::Gfx6 ? g6::kDmaRbWptr : g7::kSdma0GfxRbWptr);
  access_.write(wptr_register, wptr_ << 2);
  (void)access_.read(wptr_register);   // post the write
  return true;
}

// --- Engines -------------------------------------------------------------------------------------------------------------------------------

void halt_sdma(AmdSiRegisterAccess& access, bool halt) {
  if (access.generation() != Generation::Gfx7) [[unlikely]] return;
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    access.update(engine_register(g7::kSdma0MeCntl, e), g7::kSdma0MeCntl_SdmaHalt.mask(), halt ? g7::kSdma0MeCntl_SdmaHalt.mask() : 0);
  }
}

void stop_dma_engine(AmdSiRegisterAccess& access, uint32_t engine) {
  if (engine >= kDmaEngineCount) [[unlikely]] return;
  if (access.generation() == Generation::Gfx6) {
    access.update(engine_register(g6::kDmaRbCntl, engine), g6::kDmaRbCntl_DmaRbEnable.mask(), 0);
  } else {
    access.update(engine_register(g7::kSdma0MeCntl, engine), g7::kSdma0MeCntl_SdmaHalt.mask(), g7::kSdma0MeCntl_SdmaHalt.mask());
  }
}

void stop_dma_engines(AmdSiRegisterAccess& access) {
  if (access.generation() == Generation::Gfx6) {
    for (uint32_t e = 0; e < kDmaEngineCount; ++e) access.update(engine_register(g6::kDmaRbCntl, e), g6::kDmaRbCntl_DmaRbEnable.mask(), 0);
    soft_reset(access, g6::kSrbmSoftReset_SoftResetDma.mask() | g6::kSrbmSoftReset_SoftResetDma1.mask());
    return;
  }
  halt_sdma(access, true);
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    access.update(engine_register(g7::kSdma0GfxRbCntl, e), g7::kSdma0GfxRbCntl_SdmaRbEnable.mask(), 0);
    access.update(engine_register(g7::kSdma0GfxIbCntl, e), g7::kSdma0GfxIbCntl_SdmaIbEnable.mask(), 0);
  }
  soft_reset(access, g7::kSrbmSoftReset_SoftResetSdma.mask() | g7::kSrbmSoftReset_SoftResetSdma1.mask());
}

bool load_sdma_microcode(AmdSiRegisterAccess& access, const AmdSiFirmware& firmware) {
  if (access.generation() != Generation::Gfx7) [[unlikely]] return false;
  const AmdSiFirmwareImage* images[kDmaEngineCount] = {&firmware.image(FirmwareKind::Sdma), &firmware.image(FirmwareKind::Sdma1)};
  for (const AmdSiFirmwareImage* image : images) {
    if (!image->present() || image->word_count() == 0) [[unlikely]] return false;
  }
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    const AmdSiFirmwareImage& image = *images[e];
    access.write(engine_register(g7::kSdma0UcodeAddr, e), 0);
    for (uint32_t i = 0; i < image.word_count(); ++i) access.write(engine_register(g7::kSdma0UcodeData, e), image.word(i));
    access.write(engine_register(g7::kSdma0UcodeData, e), kSdmaUcodeVersion);
  }
  return true;
}

bool dma_engine_idle(AmdSiRegisterAccess& access, uint32_t engine) {
  if (engine >= kDmaEngineCount) [[unlikely]] return false;
  if (access.generation() == Generation::Gfx6) {
    return (access.read(engine_register(g6::kDmaStatusReg, engine)) & g6::kDmaStatusReg_DmaIdle.mask()) != 0;
  }
  return (access.read(engine_register(g7::kSdma0StatusReg, engine)) & g7::kSdma0StatusReg_SdmaIdle.mask()) != 0;
}

// --- 7.11 ----------------------------------------------------------------------------------------------------------------------------------

RingTestStatus dma_ring_test(AmdSiRegisterAccess& access, AmdSiDmaRing& ring, AmdSiWriteback& writeback) {
  if (!writeback.ready() || !ring.ready()) [[unlikely]] return RingTestStatus::SubmitFailed;
  const uint32_t offset = AmdSiWriteback::kDmaTestOffset + AmdSiWriteback::kDmaStride * ring.engine();
  writeback.write32(offset, kTestInitial);
  uint32_t words[kDmaAlignWords] = {};
  AmdSiDmaWriter writer(access.generation(), words);
  const uint32_t value[1] = {kTestValue};
  writer.write(writeback.dma_test_gpu(ring.engine()), value);
  if (!writer.ok() || !ring.submit(writer.written())) [[unlikely]] return RingTestStatus::SubmitFailed;
  if (!poll_word(access, writeback, offset, kTestValue, kRegisterTimeoutPolls)) [[unlikely]] return RingTestStatus::Timeout;
  return RingTestStatus::Passed;
}

RingTestStatus dma_ib_test(AmdSiRegisterAccess& access, AmdSiDmaRing& ring, allocators::IAllocator& allocator, AmdSiGart& gart,
                           AmdSiWriteback& writeback, uint32_t fence_slot, uint32_t sequence, const IbFenceWaiter* waiter) {
  if (fence_slot >= AmdSiWriteback::kFenceSlots || !writeback.ready() || !ring.ready()) [[unlikely]] return RingTestStatus::SubmitFailed;
  const Generation generation = access.generation();
  driver::DmaBuffer ib;
  if (!ib.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return RingTestStatus::NoMemory;
  const Optional<uint64_t> ib_gpu = gart.map_buffer(driver::dma_bus_address(ib.view().data()), kPageBytes, true);
  if (!ib_gpu.has_value()) [[unlikely]] return RingTestStatus::NoMemory;

  const uint32_t test_offset = AmdSiWriteback::kDmaTestOffset + AmdSiWriteback::kDmaStride * ring.engine();
  const uint32_t fence_offset = AmdSiWriteback::kFenceOffset + 8 * fence_slot;
  writeback.write32(test_offset, kTestInitial);
  writeback.write32(fence_offset, sequence - 1);

  // The IB: the WRITE, padded to 8 words (9.3).
  AmdSiDmaWriter body(generation, word_view(ib.view()));
  const uint32_t value[1] = {kTestValue};
  body.write(writeback.dma_test_gpu(ring.engine()), value);
  body.pad(kDmaAlignWords);
  driver::dma_clean(ib.view().first(uint64_t{body.position()} * 4));

  // INDIRECT_BUFFER with its padding (at most 8 + 4), the fence sequence (at most 4 + 1 + 6).
  uint32_t ring_words[32] = {};
  AmdSiDmaWriter packets(generation, ring_words);
  packets.indirect_buffer(ib_gpu.value(), body.position(), 0);
  packets.fence_sequence(ring.engine(), writeback.fence_gpu(fence_slot), sequence, true);
  RingTestStatus status = RingTestStatus::Passed;
  if (!body.ok() || !packets.ok() || !ring.submit(packets.written())) [[unlikely]] {
    status = RingTestStatus::SubmitFailed;
  } else if (!(waiter && waiter->wait ? waiter->wait(waiter->context, kIbFenceTimeoutUs)
                                      : poll_word(access, writeback, fence_offset, sequence, kIbFenceTimeoutUs))) [[unlikely]] {
    status = RingTestStatus::Timeout;   // the trap interrupt through the device's fence driver, or the word polled
  } else if (writeback.read32(test_offset) != kTestValue) [[unlikely]] {
    status = RingTestStatus::WrongValue;
  }
  // Unmapped before the memory goes back: a late engine finds no page there rather than reused memory.
  (void)gart.unmap_buffer(ib_gpu.value());
  return status;
}

// --- 7.10 ----------------------------------------------------------------------------------------------------------------------------------

DmaStartResult start_dma_engines(AmdSiRegisterAccess& access, AmdSiDmaRing* const (&rings)[kDmaEngineCount], AmdSiWriteback& writeback,
                                 const AmdSiFirmware& firmware) {
  DmaStartResult result;
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    if (rings[e] == nullptr || !rings[e]->ready() || rings[e]->engine() != e) [[unlikely]] return result;
  }
  stop_dma_engines(access);
  if (access.generation() == Generation::Gfx7) {
    if (!load_sdma_microcode(access, firmware)) [[unlikely]] {
      result.microcode_missing = true;
      return result;
    }
    halt_sdma(access, false);
  }
  for (AmdSiDmaRing* ring : rings) ring->program(writeback.ready() ? &writeback : nullptr);
  bool all = true;
  for (uint32_t e = 0; e < kDmaEngineCount; ++e) {
    result.ring_test[e] = dma_ring_test(access, *rings[e], writeback);
    all &= result.ring_test[e] == RingTestStatus::Passed;
  }
  result.ok = all;
  return result;
}

}  // namespace hardware::amd_si
