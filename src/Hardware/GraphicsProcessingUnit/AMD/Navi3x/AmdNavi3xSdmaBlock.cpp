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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdmaBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcBlock.hpp"

namespace hardware::amd_navi3x {

namespace {

amd_core::RingConfig sdma_ring_config(uint32_t instance) {
  amd_core::RingConfig c;
  c.type = amd_core::RingType::kSdma;
  c.wptr_64 = true;   // SDMA 4 and later (AmdgpuCore.md 10.1)
  c.use_doorbell = true;
  c.doorbell_slot = doorbell::slot(doorbell::sdma_engine(instance));
  c.doorbell_64 = true;
  return c;
}

}  // namespace

const char* sdma_block_status_name(SdmaBlockStatus status) {
  switch (status) {
    case SdmaBlockStatus::kOk: return "ok";
    case SdmaBlockStatus::kBadConfig: return "bad configuration";
    case SdmaBlockStatus::kMemory: return "ring memory";
    case SdmaBlockStatus::kNoWriteback: return "no write-back slot";
    case SdmaBlockStatus::kNoObject: return "out of memory";
    case SdmaBlockStatus::kStart: return "SDMA start failed";
    case SdmaBlockStatus::kRoute: return "SDMA doorbell route failed";
    case SdmaBlockStatus::kRingTest: return "SDMA ring test failed";
    case SdmaBlockStatus::kNotReady: return "not ready";
    case SdmaBlockStatus::kReset: return "SDMA reset failed";
  }
  return "unknown";
}

uint64_t AmdNavi3xSdmaBlock::ring_bytes() {
  const Optional<uint32_t> words =
      amd_core::ring_size_words(kMaxDwordsPerSubmission, amd_core::ring_defaults(amd_core::RingType::kSdma).hw_submissions);
  return words.has_value() ? uint64_t{*words} * 4 : 0;
}

AmdNavi3xSdmaBlock::~AmdNavi3xSdmaBlock() {
  hw_fini();
  sw_fini();
}

ArrayView<uint32_t> AmdNavi3xSdmaBlock::ring_memory(uint32_t instance) const {
  ByteView bytes;
  ArrayView<uint32_t> words;
  const uint64_t size = ring_bytes();
  if (instance >= config_.instances || !ring_memory_.valid() || !ring_memory_.cpu.try_subview(size * instance, size, &bytes) ||
      !bytes.try_cast<uint32_t>(&words)) {
    return ArrayView<uint32_t>();
  }
  return words;
}

bool AmdNavi3xSdmaBlock::sw_init() {
  if (sw_done_) return true;
  status_ = SdmaBlockStatus::kOk;
  memory_status_ = MemoryStatus::kOk;
  if (!config_.doorbells || !config_.nbio || config_.instances == 0 || config_.instances > kMaxInstances) [[unlikely]] {
    return fail(SdmaBlockStatus::kBadConfig);
  }
  const uint64_t size = ring_bytes();
  if (size == 0) [[unlikely]] return fail(SdmaBlockStatus::kBadConfig);
  // Each ring starts on a page (sdma_start needs 256-byte alignment; the ring size is a multiple of a page).
  memory_status_ = memory_.allocate(size * config_.instances, &ring_memory_);
  if (memory_status_ != MemoryStatus::kOk) [[unlikely]] {
    if (ring_memory_.valid()) (void)memory_.release(ring_memory_);
    ring_memory_ = GttBuffer{};
    return fail(SdmaBlockStatus::kMemory);
  }
  sw_done_ = true;
  return true;
}

bool AmdNavi3xSdmaBlock::build_rings(amd_core::AmdCoreWriteback& wb) {
  const uint64_t size = ring_bytes();
  for (uint32_t i = 0; i < config_.instances; ++i) {
    const ArrayView<uint32_t> words = ring_memory(i);
    if (words.empty()) [[unlikely]] return fail(SdmaBlockStatus::kMemory);
    rings_[i] = UniquePointer<amd_core::AmdCoreRing>::make(allocator_, sdma_ring_config(i), words, ring_memory_.gpu + size * i, wb, mmio_,
                                                           config_.doorbells);
    if (!rings_[i]) [[unlikely]] return fail(SdmaBlockStatus::kNoObject);
    const amd_core::RingError e = rings_[i]->init();
    if (e != amd_core::RingError::kNone) [[unlikely]] {
      return fail(e == amd_core::RingError::kBadConfig ? SdmaBlockStatus::kBadConfig : SdmaBlockStatus::kNoWriteback);
    }
  }
  return true;
}

bool AmdNavi3xSdmaBlock::start_all() {
  failed_instance_ = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < config_.instances; ++i) {
    amd_core::AmdCoreRing& ring = *rings_[i];
    SdmaRingSetup setup;
    setup.ring_gpu = ring.gpu_address();
    setup.ring_bytes = ring.size_words() * 4;
    setup.rptr_report_gpu = ring.slot_address(ring.rptr_slot());
    setup.wptr_poll_gpu = ring.slot_address(ring.wptr_slot());
    setup.doorbell_slot = ring.config().doorbell_slot;
    setup.sriov = config_.sriov;
    setup.usec_timeout_us = config_.usec_timeout_us;
    sdma_status_ = sdma_start(gc_, i, setup);
    if (sdma_status_ != SdmaStatus::kOk && sdma_status_ != SdmaStatus::kNotApplicable) [[unlikely]] {
      failed_instance_ = i;
      stop_all();
      return fail(SdmaBlockStatus::kStart);
    }
    // Step 8, instance 0: the SDMA doorbells of every instance are routed to the engines (15.1).
    if (i == 0 && !config_.sriov) {
      nbio_status_ = config_.nbio->route_sdma(doorbell::slot(doorbell::kSdma0), config_.instances);
      if (nbio_status_ != NbioStatus::kOk) [[unlikely]] {
        failed_instance_ = i;
        stop_all();
        return fail(SdmaBlockStatus::kRoute);
      }
      routed_ = true;
    }
  }
  // Step 11 on each instance; every instance is tested so that each one that fails is marked not ready.
  bool ok = true;
  for (uint32_t i = 0; i < config_.instances; ++i) {
    const SdmaStatus s = sdma_ring_test(*rings_[i], time_, config_.usec_timeout_us);
    if (s != SdmaStatus::kOk && ok) [[unlikely]] {
      ok = false;
      sdma_status_ = s;
      failed_instance_ = i;
    }
  }
  if (!ok) [[unlikely]] {
    stop_all();
    return fail(SdmaBlockStatus::kRingTest);
  }
  sdma_status_ = SdmaStatus::kOk;
  running_ = true;
  return true;
}

void AmdNavi3xSdmaBlock::stop_all() {
  // A queue the stop cannot reach (a BAR too small) has nothing to stop; the undo has no failure to report.
  if (!config_.sriov) (void)sdma_stop(gc_, config_.instances);
  for (UniquePointer<amd_core::AmdCoreRing>& r : rings_) {
    if (r) r->set_ready(false);
  }
  running_ = false;
}

void AmdNavi3xSdmaBlock::destroy_rings() {
  for (UniquePointer<amd_core::AmdCoreRing>& r : rings_) r = UniquePointer<amd_core::AmdCoreRing>();
}

bool AmdNavi3xSdmaBlock::hw_init() {
  if (!sw_done_) [[unlikely]] return fail(SdmaBlockStatus::kNotReady);
  if (hw_done_) return true;
  status_ = SdmaBlockStatus::kOk;
  amd_core::AmdCoreWriteback* wb = writeback_.ih_writeback();
  if (!wb) [[unlikely]] return fail(SdmaBlockStatus::kNoWriteback);
  if (!build_rings(*wb) || !start_all()) [[unlikely]] {
    if (routed_) (void)config_.nbio->route_sdma(0, 0);
    routed_ = false;
    destroy_rings();
    return false;
  }
  hw_done_ = true;
  return true;
}

bool AmdNavi3xSdmaBlock::suspend() {
  if (!hw_done_) [[unlikely]] return fail(SdmaBlockStatus::kNotReady);
  if (running_) stop_all();
  return true;
}

bool AmdNavi3xSdmaBlock::resume() {
  if (!hw_done_) [[unlikely]] return fail(SdmaBlockStatus::kNotReady);
  if (running_) return true;
  status_ = SdmaBlockStatus::kOk;
  // The queues start again from pointer 0 (step 5 without a restore): the rings' pointers are zeroed with them.
  for (uint32_t i = 0; i < config_.instances; ++i) {
    const amd_core::RingError e = rings_[i]->init();
    if (e != amd_core::RingError::kNone) [[unlikely]] return fail(SdmaBlockStatus::kNoWriteback);
  }
  return start_all();
}

void AmdNavi3xSdmaBlock::hw_fini() {
  if (!hw_done_) return;
  if (running_) stop_all();
  if (routed_) (void)config_.nbio->route_sdma(0, 0);
  routed_ = false;
  destroy_rings();
  hw_done_ = false;
}

void AmdNavi3xSdmaBlock::sw_fini() {
  if (hw_done_) hw_fini();
  if (ring_memory_.valid()) (void)memory_.release(ring_memory_);
  ring_memory_ = GttBuffer{};
  sw_done_ = false;
}

bool AmdNavi3xSdmaBlock::restart_instance(uint32_t instance) {
  amd_core::AmdCoreRing& ring = *rings_[instance];
  // The kernel ring scheduler's fence timeline watches the ring's fence slot: taking the slots again must give it back.
  const uint32_t fence_slot = ring.fence_slot();
  if (ring.init() != amd_core::RingError::kNone || ring.fence_slot() != fence_slot) [[unlikely]] {
    ring.set_ready(false);
    failed_instance_ = instance;
    return fail(SdmaBlockStatus::kNoWriteback);
  }
  SdmaRingSetup setup;
  setup.ring_gpu = ring.gpu_address();
  setup.ring_bytes = ring.size_words() * 4;
  setup.rptr_report_gpu = ring.slot_address(ring.rptr_slot());
  setup.wptr_poll_gpu = ring.slot_address(ring.wptr_slot());
  setup.doorbell_slot = ring.config().doorbell_slot;
  setup.sriov = config_.sriov;
  setup.usec_timeout_us = config_.usec_timeout_us;
  sdma_status_ = sdma_start(gc_, instance, setup);
  if (sdma_status_ != SdmaStatus::kOk && sdma_status_ != SdmaStatus::kNotApplicable) [[unlikely]] {
    ring.set_ready(false);
    failed_instance_ = instance;
    return fail(SdmaBlockStatus::kStart);
  }
  sdma_status_ = sdma_ring_test(ring, time_, config_.usec_timeout_us);
  if (sdma_status_ != SdmaStatus::kOk) [[unlikely]] {
    failed_instance_ = instance;
    return fail(SdmaBlockStatus::kRingTest);
  }
  failed_instance_ = 0xFFFFFFFFu;
  status_ = SdmaBlockStatus::kOk;
  return true;
}

bool AmdNavi3xSdmaBlock::reset_queue(uint32_t instance) {
  if (!running_ || instance >= config_.instances || !rings_[instance]) [[unlikely]] return fail(SdmaBlockStatus::kNotReady);
  rings_[instance]->set_ready(false);
  sdma_status_ = sdma_queue_reset(gc_, instance, 0, time_, config_.usec_timeout_us);
  if (sdma_status_ != SdmaStatus::kOk) [[unlikely]] {
    failed_instance_ = instance;
    return fail(SdmaBlockStatus::kReset);
  }
  return restart_instance(instance);
}

bool AmdNavi3xSdmaBlock::soft_reset(uint32_t instance) {
  if (!running_ || instance >= config_.instances || !rings_[instance]) [[unlikely]] return fail(SdmaBlockStatus::kNotReady);
  rings_[instance]->set_ready(false);
  sdma_status_ = sdma_soft_reset(gc_, instance, time_);
  if (sdma_status_ != SdmaStatus::kOk) [[unlikely]] {
    failed_instance_ = instance;
    return fail(SdmaBlockStatus::kReset);
  }
  return restart_instance(instance);
}

}  // namespace hardware::amd_navi3x
