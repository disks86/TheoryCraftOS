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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMqdLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g7 = reg::gfx7;
namespace mqd = tables;

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
              "7.9: a big-endian host also needs ENDIAN_SWAP = 2 in CP_HQD_PQ_CONTROL, whose position the document does not give");

constexpr uint32_t kCpfDebugBit = 1u << 23;            // 7.9 step 2
constexpr uint32_t kEopSizeCode = 8;                   // log2(2048 / 8)
constexpr uint32_t kRptrBlockCode = 9;                 // log2(4096 / 8)
// 7.9 step 4.9: enable, 1 ms scale, duration 10 (Registers companion: QUANTUM_EN, QUANTUM_SCALE_1MS, QUANTUM_DURATION(x) = x << 8).
constexpr uint32_t kQuantumDurationShift = 8;
constexpr uint32_t kQuantum = g7::kQuantumEn | g7::kQuantumScale1ms | 10u << kQuantumDurationShift;
constexpr uint32_t kFiller = 0xFFFF1000u;              // 10.1: GFX7 type-3 NOP with the maximum count
constexpr uint32_t kTestInitial = 0xCAFEDEAD;
constexpr uint32_t kTestValue = 0xDEADBEEF;
constexpr uint32_t kDescriptorBytes = 4096;
constexpr uint32_t kDoorbellSlots = 1u << 21;          // DOORBELL_OFFSET 22:2

// The queue registers the MQD mirrors in words 51 to 85, in register order (Structures companion).
constexpr uint32_t kFirstQueueWord = mqd::kMqdWordCpMqdBaseAddrLo;   // 51
constexpr uint32_t kLastQueueWord = mqd::kMqdWordCpMqdControl;       // 85
constexpr uint32_t kFirstWrittenWord = mqd::kMqdWordCpHqdVmid;       // 54
static_assert(mqd::kMqdLayout[kFirstQueueWord].register_offset == g7::kCpMqdBaseAddr);
static_assert(mqd::kMqdLayout[kLastQueueWord].register_offset == g7::kCpMqdControl);
static_assert(mqd::kMqdLayout[kFirstWrittenWord].register_offset == g7::kCpHqdVmid);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdActive].register_offset == g7::kCpHqdActive);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdQuantum].register_offset == g7::kCpHqdQuantum);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdPqControl].register_offset == g7::kCpHqdPqControl);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdPqDoorbellControl].register_offset == g7::kCpHqdPqDoorbellControl);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdPqWptrPollAddrLo].register_offset == g7::kCpHqdPqWptrPollAddr);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdPqRptrReportAddrLo].register_offset == g7::kCpHqdPqRptrReportAddr);
static_assert(mqd::kMqdLayout[mqd::kMqdWordCpHqdPqBaseLo].register_offset == g7::kCpHqdPqBase);
static_assert(mqd::kMqdWords * 4 <= AmdSiComputeQueue::kRptrReportOffset);
static_assert(AmdSiComputeQueue::kWptrShadowOffset - AmdSiComputeQueue::kRptrReportOffset >= 128);  // apart on 128-byte lines too
static_assert(kEopBytesPerPipe <= kPageBytes);
// The register offsets of words 51 to 85 follow each other.
constexpr bool queue_words_consecutive() {
  for (uint32_t w = kFirstQueueWord; w < kLastQueueWord; ++w) {
    if (mqd::kMqdLayout[w + 1].register_offset != mqd::kMqdLayout[w].register_offset + 4) return false;
  }
  return true;
}
static_assert(queue_words_consecutive());
// The COMPUTE_STATIC_THREAD_MGMT_SE0..3 words: all CUs enabled (7.9).
constexpr uint32_t kStaticThreadWords[4] = {mqd::kMqdWordComputeStaticThreadMgmtSe0, mqd::kMqdWordComputeStaticThreadMgmtSe1,
                                            mqd::kMqdWordComputeStaticThreadMgmtSe2, mqd::kMqdWordComputeStaticThreadMgmtSe3};

uint32_t log2_of(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }
uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }


}  // namespace

bool compute_queue_valid(Chip chip, ComputeQueueId id) {
  if (chip >= Chip::Count) [[unlikely]] return false;
  const ChipInfo& info = chip_info(chip);
  return info.generation == Generation::Gfx7 && id.me >= 1 && id.me <= info.mec_count && id.pipe < kMecPipes &&
         id.queue < kMecQueuesPerPipe;
}

// --- MEC ----------------------------------------------------------------------------------------------------------------------------

bool AmdSiMec::start(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t pipe_mask) {
  stop();
  if (access_.generation() != Generation::Gfx7 || chip_ >= Chip::Count || pipe_mask == 0) [[unlikely]] return false;
  const uint32_t mecs = chip_info(chip_).mec_count;
  if (mecs == 0 || mecs > kMaxMecs || (pipe_mask >> (mecs * kMecPipes)) != 0) [[unlikely]] return false;
  // The buffers first, so that a failure leaves the MEC as it was.
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    if ((pipe_mask & (1u << slot)) == 0) continue;
    if (!eop_[slot].allocate(allocator, kEopBytesPerPipe, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] {
      gart_ = &gart;
      pipe_mask_ = pipe_mask;
      stop();
      return false;
    }
    const Optional<uint64_t> gpu = gart.map_buffer(driver::dma_bus_address(eop_[slot].view().data()), kEopBytesPerPipe, true);
    if (!gpu.has_value()) [[unlikely]] {
      eop_[slot].release();
      gart_ = &gart;
      pipe_mask_ = pipe_mask;
      stop();
      return false;
    }
    eop_gpu_[slot] = gpu.value();
  }
  gart_ = &gart;
  pipe_mask_ = pipe_mask;
  AmdSiCp cp(access_, chip_);
  cp.halt_compute(false);                                                 // step 1 (with its 50 us)
  access_.write(g7::kCpCpfDebug, access_.read(g7::kCpCpfDebug) | kCpfDebugBit);   // step 2
  for (uint32_t slot = 0; slot < kSlots; ++slot) {                        // step 3
    if ((pipe_mask & (1u << slot)) == 0) continue;
    const uint64_t address = eop_gpu_[slot] >> 8;
    AmdSiRegisterAccess::SrbmSelection select(access_, 1 + slot / kMecPipes, slot % kMecPipes, 0, 0);
    access_.write(g7::kCpHpdEopBaseAddr, lo(address));
    access_.write(g7::kCpHpdEopBaseAddrHi, hi(address));
    access_.write(g7::kCpHpdEopVmid, 0);
    access_.update(g7::kCpHpdEopControl, g7::kCpHpdEopControl_EopSize.mask(), g7::kCpHpdEopControl_EopSize.place(kEopSizeCode));
  }
  return true;
}

void AmdSiMec::stop() {
  if (pipe_mask_ == 0) return;
  AmdSiCp cp(access_, chip_);
  cp.halt_compute(true);
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    if (eop_gpu_[slot] != 0) (void)gart_->unmap_buffer(eop_gpu_[slot]);
    eop_gpu_[slot] = 0;
    eop_[slot].release();
  }
  pipe_mask_ = 0;
  gart_ = nullptr;
}

uint64_t AmdSiMec::eop_gpu(uint32_t me, uint32_t pipe) const {
  if (me < 1 || me > kMaxMecs || pipe >= kMecPipes) [[unlikely]] return 0;
  return eop_gpu_[(me - 1) * kMecPipes + pipe];
}

ByteView AmdSiMec::eop_memory(uint32_t me, uint32_t pipe) const {
  if (me < 1 || me > kMaxMecs || pipe >= kMecPipes) [[unlikely]] return {};
  return eop_[(me - 1) * kMecPipes + pipe].view();
}

// --- Queue --------------------------------------------------------------------------------------------------------------------------

bool AmdSiComputeQueue::create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t ring_bytes) {
  destroy();
  if (access_.generation() != Generation::Gfx7 || !compute_queue_valid(chip_, id_)) [[unlikely]] return false;
  if (ring_bytes < kMinBytes || ring_bytes > kMaxBytes || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return false;
  if (!ring_.allocate(allocator, ring_bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  if (!page_.allocate(allocator, kDescriptorBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] {
    ring_.release();
    return false;
  }
  const Optional<uint64_t> ring_gpu = gart.map_buffer(driver::dma_bus_address(ring_.view().data()), ring_bytes, true);
  if (!ring_gpu.has_value()) [[unlikely]] {
    release();
    return false;
  }
  const Optional<uint64_t> page_gpu = gart.map_buffer(driver::dma_bus_address(page_.view().data()), kDescriptorBytes, true);
  if (!page_gpu.has_value()) [[unlikely]] {
    (void)gart.unmap_buffer(ring_gpu.value());
    release();
    return false;
  }
  gart_ = &gart;
  ring_gpu_ = ring_gpu.value();
  page_gpu_ = page_gpu.value();
  bytes_ = ring_bytes;
  wptr_ = 0;
  return true;
}

void AmdSiComputeQueue::release() {
  ring_.release();
  page_.release();
  gart_ = nullptr;
  doorbells_ = nullptr;
  ring_gpu_ = 0;
  page_gpu_ = 0;
  bytes_ = 0;
  wptr_ = 0;
  doorbell_ = 0;
  programmed_ = false;
}

void AmdSiComputeQueue::destroy() {
  if (!gart_) return;
  {
    kernel::ScopedMutex lock(mutex_);
    if (programmed_) {
      // The queue stops reading its ring and descriptor before they go back (7.9 step 4.3).
      AmdSiRegisterAccess::SrbmSelection select(access_, id_.me, id_.pipe, id_.queue, 0);
      (void)dequeue_selected();
    }
  }
  (void)gart_->unmap_buffer(ring_gpu_);
  (void)gart_->unmap_buffer(page_gpu_);
  release();
}

bool AmdSiComputeQueue::dequeue_selected() {
  if ((access_.read(g7::kCpHqdActive) & 1) == 0) return true;
  access_.write(g7::kCpHqdDequeueRequest, 1);
  const bool idle = access_.wait(g7::kCpHqdActive, 1, 0);
  access_.write(g7::kCpHqdDequeueRequest, 0);
  access_.write(g7::kCpHqdPqRptr, 0);
  access_.write(g7::kCpHqdPqWptr, 0);
  return idle;
}

uint32_t AmdSiComputeQueue::mqd_word(uint32_t index) const {
  if (!gart_ || index >= mqd::kMqdWords) [[unlikely]] return 0;
  return load_device_word(page_.view(), kMqdOffset + index * 4);
}

ComputeProgramStatus AmdSiComputeQueue::program(driver::IRegisterSpace* doorbells, uint32_t slot) {
  if (!gart_) [[unlikely]] return ComputeProgramStatus::NotCreated;
  if (doorbells == nullptr || slot >= kDoorbellSlots || uint64_t{slot} * 4 + 4 > doorbells->length()) [[unlikely]] {
    return ComputeProgramStatus::BadDoorbell;
  }
  kernel::ScopedMutex lock(mutex_);
  const ByteView page = page_.view();
  const uint64_t mqd_gpu = page_gpu_ + kMqdOffset;
  const uint64_t rptr_gpu = page_gpu_ + kRptrReportOffset;
  const uint64_t wptr_gpu = page_gpu_ + kWptrShadowOffset;
  store_device_word(page, kRptrReportOffset, 0);
  store_device_word(page, kWptrShadowOffset, 0);
  wptr_ = 0;

  AmdSiRegisterAccess::SrbmSelection select(access_, id_.me, id_.pipe, id_.queue, 0);
  // 4.1 and 4.2.
  access_.update(g7::kCpPqWptrPollCntl, g7::kCpPqWptrPollCntl_WptrPollEn.mask(), 0);
  access_.update(g7::kCpHqdPqDoorbellControl, g7::kCpHqdPqDoorbellControl_DoorbellEn.mask(),
                 g7::kCpHqdPqDoorbellControl_DoorbellEn.mask());
  // 4.3.
  const bool dequeued = dequeue_selected();

  // The MQD in memory: the header, the COMPUTE_* words (all zero but the static thread management masks), the queue words from the
  // registers' current contents with the values of steps 4.4 to 4.9 in place.
  uint32_t words[mqd::kMqdWords] = {};
  words[mqd::kMqdWordHeader] = mqd::kMqdHeaderValue;
  for (const uint32_t w : kStaticThreadWords) words[w] = 0xFFFFFFFFu;
  for (uint32_t w = kFirstQueueWord; w <= kLastQueueWord; ++w) words[w] = access_.read(mqd::kMqdLayout[w].register_offset);
  words[mqd::kMqdWordCpMqdBaseAddrLo] = lo(mqd_gpu) & 0xFFFFFFFCu;                                         // 4.4
  words[mqd::kMqdWordCpMqdBaseAddrHi] = hi(mqd_gpu);
  words[mqd::kMqdWordCpMqdControl] &= ~g7::kCpMqdControl_MqdVmid.mask();
  words[mqd::kMqdWordCpHqdPqBaseLo] = lo(ring_gpu_ >> 8);                                                   // 4.5
  words[mqd::kMqdWordCpHqdPqBaseHi] = hi(ring_gpu_ >> 8);
  uint32_t control = words[mqd::kMqdWordCpHqdPqControl];                                                    // 4.6
  control &= ~(g7::kCpHqdPqControl_QueueSize.mask() | g7::kCpHqdPqControl_RptrBlockSize.mask() |
               g7::kCpHqdPqControl_UnordDispatch.mask() | g7::kCpHqdPqControl_RoqPqIbFlip.mask() | g7::kCpHqdPqControl_PqVolatile.mask());
  control |= g7::kCpHqdPqControl_QueueSize.place(log2_of(bytes_ / 8)) | g7::kCpHqdPqControl_RptrBlockSize.place(kRptrBlockCode) |
             g7::kCpHqdPqControl_PrivState.mask() | g7::kCpHqdPqControl_KmdQueue.mask();
  words[mqd::kMqdWordCpHqdPqControl] = control;
  words[mqd::kMqdWordCpHqdPqWptrPollAddrLo] = lo(wptr_gpu) & 0xFFFFFFFCu;                                   // 4.7
  words[mqd::kMqdWordCpHqdPqWptrPollAddrHi] = hi(wptr_gpu) & 0xFFFF;
  words[mqd::kMqdWordCpHqdPqRptrReportAddrLo] = lo(rptr_gpu) & 0xFFFFFFFCu;
  words[mqd::kMqdWordCpHqdPqRptrReportAddrHi] = hi(rptr_gpu) & 0xFFFF;
  uint32_t bell = words[mqd::kMqdWordCpHqdPqDoorbellControl];                                               // 4.8
  bell &= ~(g7::kCpHqdPqDoorbellControl_DoorbellOffset.mask() | g7::kCpHqdPqDoorbellControl_DoorbellSource.mask() |
            g7::kCpHqdPqDoorbellControl_DoorbellHit.mask());
  bell |= g7::kCpHqdPqDoorbellControl_DoorbellOffset.place(slot) | g7::kCpHqdPqDoorbellControl_DoorbellEn.mask();
  words[mqd::kMqdWordCpHqdPqDoorbellControl] = bell;
  words[mqd::kMqdWordCpHqdPqWptr] = 0;                                                                      // 4.9
  words[mqd::kMqdWordCpHqdVmid] = 0;
  words[mqd::kMqdWordCpHqdQuantum] = kQuantum;
  words[mqd::kMqdWordCpHqdActive] = 1;
  for (uint32_t w = 0; w < mqd::kMqdWords; ++w) store_device_word(page, kMqdOffset + w * 4, words[w]);

  // The registers: words 54 to 85, then 51 to 53 (the queue goes active last).
  for (uint32_t w = kFirstWrittenWord; w <= kLastQueueWord; ++w) access_.write(mqd::kMqdLayout[w].register_offset, words[w]);
  for (uint32_t w = kFirstQueueWord; w < kFirstWrittenWord; ++w) access_.write(mqd::kMqdLayout[w].register_offset, words[w]);

  doorbells_ = doorbells;
  doorbell_ = slot;
  programmed_ = true;
  return dequeued ? ComputeProgramStatus::Programmed : ComputeProgramStatus::DequeueTimedOut;
}

uint32_t AmdSiComputeQueue::read_pointer() {
  if (!gart_) [[unlikely]] return 0;
  return load_device_word(page_.view(), kRptrReportOffset) & (bytes_ / 4 - 1);
}

uint32_t AmdSiComputeQueue::free_words() {
  if (!gart_) [[unlikely]] return 0;
  return (read_pointer() - wptr_ - 1) & (bytes_ / 4 - 1);
}

bool AmdSiComputeQueue::submit(ArrayView<const uint32_t> packets) {
  if (!gart_ || packets.empty()) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  if (!programmed_) [[unlikely]] return false;
  const uint32_t size_words = bytes_ / 4;
  if (packets.size() >= size_words) [[unlikely]] return false;
  const uint32_t mask = size_words - 1;
  const uint32_t count = static_cast<uint32_t>(packets.size());
  const uint32_t pad = (kAlignWords - ((wptr_ + count) & (kAlignWords - 1))) & (kAlignWords - 1);
  if (count + pad > free_words()) return false;   // the queue has not caught up: the caller retries later
  const ByteView ring = ring_.view();
  uint32_t at = wptr_;
  for (const uint32_t word : packets) {
    store_device_word(ring, at * 4, word);
    at = (at + 1) & mask;
  }
  for (uint32_t i = 0; i < pad; ++i) {
    store_device_word(ring, at * 4, kFiller);
    at = (at + 1) & mask;
  }
  wptr_ = at;
  // 10.2: the shadow word, then the doorbell (6.5).
  store_device_word(page_.view(), kWptrShadowOffset, wptr_);
  doorbells_->write32(uint64_t{doorbell_} * 4, wptr_);
  return true;
}

RingTestStatus compute_ring_test(AmdSiRegisterAccess& access, AmdSiComputeQueue& queue) {
  if (access.generation() != Generation::Gfx7) [[unlikely]] return RingTestStatus::SubmitFailed;
  const uint32_t scratch = AmdSiPm4Writer::scratch_register(Generation::Gfx7);
  access.write(scratch, kTestInitial);
  uint32_t words[3] = {};
  AmdSiPm4Writer writer(Generation::Gfx7, words);
  writer.scratch_write(kTestValue);
  if (!writer.ok() || !queue.submit(writer.written())) [[unlikely]] return RingTestStatus::SubmitFailed;
  if (!access.wait(scratch, 0xFFFFFFFFu, kTestValue)) [[unlikely]] return RingTestStatus::Timeout;
  return RingTestStatus::Passed;
}

}  // namespace hardware::amd_si
