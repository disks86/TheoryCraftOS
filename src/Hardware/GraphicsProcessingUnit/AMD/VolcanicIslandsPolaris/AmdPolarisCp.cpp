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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"

namespace hardware::amd_polaris {
namespace {

namespace mqdw = reg::vi_mqd;
namespace mqda = reg::vi_mqd_allocation;

// A big-endian CPU asks the CP to swap the ring and the queues (7.4.7 step 3.2, 10.5). Every target of this OS is little-endian; the
// bits follow the build's byte order all the same.
constexpr bool kHostBigEndian = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
uint32_t log2_of(uint64_t value) { return static_cast<uint32_t>(63 - __builtin_clzll(value)); }

// The registers of the MQD's register block: CP_MQD_BASE_ADDR (word 128) .. CP_HQD_EOP_DONES (word 181), consecutive.
static_assert(mqdw::kCpMqdBaseAddrLo == 128 && mqdw::kCpHqdEopDones == 181);
static_assert(reg::kCpHqdEopDones - reg::kCpMqdBaseAddr == mqdw::kCpHqdEopDones - mqdw::kCpMqdBaseAddrLo);
static_assert(reg::kCpHqdVmid - reg::kCpMqdBaseAddr == mqdw::kCpHqdVmid - mqdw::kCpMqdBaseAddrLo);
static_assert(reg::kCpHqdEopControl - reg::kCpMqdBaseAddr == mqdw::kCpHqdEopControl - mqdw::kCpMqdBaseAddrLo);
static_assert(reg::kCpHqdError - reg::kCpMqdBaseAddr == mqdw::kCpHqdError - mqdw::kCpMqdBaseAddrLo);
static_assert(reg::kCpMqdControl - reg::kCpMqdBaseAddr == mqdw::kCpMqdControl - mqdw::kCpMqdBaseAddrLo);
static_assert(mqda::kDynamicCuMask == 514 && mqda::kDynamicRbMask == 515 && mqda::kDwords * 4 <= kGpuPageBytes);

uint32_t word_of(uint32_t index) { return mqdw::kCpMqdBaseAddrLo + (index - reg::kCpMqdBaseAddr); }

void set_field(ArrayView<uint32_t> mqd, uint32_t word, driver::RegisterField field, uint32_t value) {
  mqd[word] = (mqd[word] & ~field.mask()) | field.place(value);
}

constexpr uint32_t kCpHalt = reg::kCpMeCntl_MeHalt.mask() | reg::kCpMeCntl_PfpHalt.mask() | reg::kCpMeCntl_CeHalt.mask();
constexpr uint32_t kMecHalt = reg::kCpMecCntl_MecMe1Halt.mask() | reg::kCpMecCntl_MecMe2Halt.mask();

}  // namespace

const char* cp_status_name(CpStatus status) {
  switch (status) {
    case CpStatus::Done: return "done";
    case CpStatus::BadArgument: return "bad argument";
    case CpStatus::NotRunning: return "ring not running";
    case CpStatus::RingFull: return "ring full";
    case CpStatus::TooLong: return "submission too long";
    case CpStatus::BuildFailed: return "building the commands failed";
    case CpStatus::Timeout: return "timeout";
    case CpStatus::WrongValue: return "wrong value";
    case CpStatus::NoQueue: return "no queue for the KIQ";
  }
  return "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- 10.6 assignment

CpStatus assign_cp_queues(const ChipInfo& info, uint32_t num_kcq, CpQueueAssignment* out) {
  CpQueueAssignment result;
  const uint32_t count = num_kcq > kMaxKernelComputeRings ? kDefaultKernelComputeRings : num_kcq;
  result.spread = info.mec_count >= 2 && info.chip != Chip::Polaris11;
  bool used[2 * kPipesPerMec * kQueuesPerPipe] = {};
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t pipe = result.spread ? i % kPipesPerMec : 0;
    const uint32_t queue = result.spread ? i / kPipesPerMec : i;
    result.compute[i] = {1, pipe, queue};
    used[pipe * kQueuesPerPipe + queue] = true;
  }
  result.compute_count = count;
  // The highest free queue bit with queue 0, not on MEC2 pipes 2 and 3, searched downwards from the last MEC.
  const uint32_t mecs = info.mec_count >= 2 ? 2 : 1;
  for (uint32_t bit = mecs * kPipesPerMec * kQueuesPerPipe; bit-- > 0;) {
    const uint32_t mec = bit / (kPipesPerMec * kQueuesPerPipe), pipe = (bit / kQueuesPerPipe) % kPipesPerMec, queue = bit % kQueuesPerPipe;
    if (used[bit] || queue != 0 || (mec == 1 && pipe >= 2)) continue;
    result.kiq = {mec + 1, pipe, queue};
    *out = result;
    return CpStatus::Done;
  }
  return CpStatus::NoQueue;
}

uint32_t rlc_cp_schedulers_value(uint32_t current, const CpQueueId& kiq) {
  return (current & ~0xFFu) | (kiq.queue & 7) | (kiq.pipe & 3) << 3 | (kiq.me & 3) << 5;
}

// ------------------------------------------------------------------------------------------------------------------- memory

bool cp_ring_config_valid(const CpRingConfig& c, bool queue) {
  const uint64_t bytes = c.ring.size();
  const bool ring = bytes >= kCpRingMinBytes && bytes <= kCpRingMaxBytes && power_of_two(bytes) && (c.ring_address & 0xFF) == 0 &&
                    c.ring_address < kMcAddressLimit && c.ring_address <= kMcAddressLimit - bytes;
  const bool wb = c.writeback.size() >= kCpWbBytes && (c.writeback_address & 7) == 0 && c.writeback_address < kMcAddressLimit - kCpWbBytes;
  if (!queue) return ring && wb;
  const bool mqd = c.mqd.size() >= uint64_t{kMqdAllocationDwords} * 4 && (c.mqd_address & 0xFF) == 0 && c.mqd_address < kMcAddressLimit;
  const bool eop = c.eop.size() >= kEopBytes && (c.eop_address & 0xFF) == 0 && c.eop_address < kMcAddressLimit;
  return ring && wb && mqd && eop;
}

VmResult AmdPolarisCpRingMemory::allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, bool queue, uint64_t ring_bytes) {
  release();
  if (ring_bytes < kCpRingMinBytes || ring_bytes > kCpRingMaxBytes || !power_of_two(ring_bytes)) [[unlikely]] return VmResult::BadRange;
  const uint64_t pages = queue ? 3 : 1;   // write-back, then (queues) the MQD and the EOP buffer
  const VmResult result = buffer_.allocate(allocator, gart, ring_bytes + pages * kGpuPageBytes);
  if (result != VmResult::Done) [[unlikely]] return result;
  config_.ring = buffer_.view().first(ring_bytes);
  config_.ring_address = buffer_.gpu_address();
  config_.writeback = buffer_.view().subview(ring_bytes, kGpuPageBytes);
  config_.writeback_address = buffer_.gpu_address(ring_bytes);
  if (queue) {
    config_.mqd = buffer_.view().subview(ring_bytes + kGpuPageBytes, kGpuPageBytes);
    config_.mqd_address = buffer_.gpu_address(ring_bytes + kGpuPageBytes);
    config_.eop = buffer_.view().subview(ring_bytes + 2 * kGpuPageBytes, kEopBytes);
    config_.eop_address = buffer_.gpu_address(ring_bytes + 2 * kGpuPageBytes);
  }
  return VmResult::Done;
}

// ------------------------------------------------------------------------------------------------------------------- 10.5 MQD

bool mqd_word_of_register(uint32_t index, uint32_t* word) {
  if (index < reg::kCpMqdBaseAddr || index > reg::kCpHqdEopDones) return false;
  *word = word_of(index);
  return true;
}

bool mqd_init(AmdPolarisAccess& access, const MqdParams& p, ArrayView<uint32_t> mqd) {
  const bool id_ok = (p.id.me == 1 || p.id.me == 2) && p.id.pipe < kPipesPerMec && p.id.queue < kQueuesPerPipe;
  const bool ring_ok = p.ring_bytes >= kCpRingMinBytes && p.ring_bytes <= kCpRingMaxBytes && power_of_two(p.ring_bytes);
  const bool aligned = ((p.mqd_address | p.eop_address | p.ring_address) & 0xFF) == 0 && ((p.rptr_address | p.wptr_address) & 3) == 0;
  const bool doorbell_ok = p.doorbell <= reg::kDoorbellMaxAssignment;
  if (!id_ok || !ring_ok || !aligned || !doorbell_ok || mqd.size() != kMqdAllocationDwords) [[unlikely]] return false;
  mqd.fill(0);
  // "Current register values" of the whole register block first; the table's fields go on top.
  for (uint32_t index = reg::kCpMqdBaseAddr; index <= reg::kCpHqdEopDones; ++index) mqd[word_of(index)] = access.read(index);

  mqd[mqdw::kHeader] = kMqdHeader;
  mqd[mqdw::kComputePipelinestatEnable] = 1;
  mqd[mqdw::kComputeStaticThreadMgmtSe0] = 0xFFFFFFFFu;
  mqd[mqdw::kComputeStaticThreadMgmtSe1] = 0xFFFFFFFFu;
  mqd[mqdw::kComputeStaticThreadMgmtSe2] = 0xFFFFFFFFu;
  mqd[mqdw::kComputeStaticThreadMgmtSe3] = 0xFFFFFFFFu;
  mqd[mqdw::kComputeMiscReserved] = 3;
  const uint64_t masks = p.mqd_address + uint64_t{mqda::kDynamicCuMask} * 4;
  mqd[mqdw::kDynamicCuMaskAddrLo] = lo32(masks);
  mqd[mqdw::kDynamicCuMaskAddrHi] = hi32(masks);
  mqd[mqda::kDynamicCuMask] = 0xFFFFFFFFu;
  mqd[mqda::kDynamicRbMask] = 0xFFFFFFFFu;

  mqd[mqdw::kCpHqdEopBaseAddrLo] = lo32(p.eop_address >> 8);
  mqd[mqdw::kCpHqdEopBaseAddrHi] = hi32(p.eop_address >> 8);
  set_field(mqd, mqdw::kCpHqdEopControl, reg::kCpHqdEopControl_EopSize, log2_of(kEopBytes / 4) - 1);
  mqd[mqdw::kCpMqdBaseAddrLo] = lo32(p.mqd_address) & 0xFFFFFFFCu;
  mqd[mqdw::kCpMqdBaseAddrHi] = hi32(p.mqd_address);
  set_field(mqd, mqdw::kCpMqdControl, reg::kCpMqdControl_Vmid, 0);
  mqd[mqdw::kCpHqdPqBaseLo] = lo32(p.ring_address >> 8);
  mqd[mqdw::kCpHqdPqBaseHi] = hi32(p.ring_address >> 8);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_QueueSize, log2_of(p.ring_bytes / 4) - 1);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_RptrBlockSize, log2_of(kGpuPageBytes / 4) - 1);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_UnordDispatch, 0);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_RoqPqIbFlip, 0);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_PrivState, 1);
  set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_KmdQueue, 1);
  if (kHostBigEndian) set_field(mqd, mqdw::kCpHqdPqControl, reg::kCpHqdPqControl_EndianSwap, 1);
  mqd[mqdw::kCpHqdPqRptrReportAddrLo] = lo32(p.rptr_address) & 0xFFFFFFFCu;
  mqd[mqdw::kCpHqdPqRptrReportAddrHi] = hi32(p.rptr_address) & 0xFFFF;
  mqd[mqdw::kCpHqdPqWptrPollAddrLo] = lo32(p.wptr_address) & 0xFFFFFFFCu;
  mqd[mqdw::kCpHqdPqWptrPollAddrHi] = hi32(p.wptr_address) & 0xFFFF;
  set_field(mqd, mqdw::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellOffset, p.doorbell);
  set_field(mqd, mqdw::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellEn, 1);
  set_field(mqd, mqdw::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellSource, 0);
  set_field(mqd, mqdw::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellHit, 0);
  mqd[mqdw::kCpHqdPqWptr] = 0;   // cp_hqd_pq_rptr keeps the current CP_HQD_PQ_RPTR read above
  mqd[mqdw::kCpHqdVmid] = 0;
  set_field(mqd, mqdw::kCpHqdPersistentState, reg::kCpHqdPersistentState_PreloadSize, kMqdPreloadSize);
  set_field(mqd, mqdw::kCpHqdIbControl, reg::kCpHqdIbControl_MinIbAvailSize, 3);
  set_field(mqd, mqdw::kCpHqdIbControl, reg::kCpHqdIbControl_Mtype, kMtypeUc);
  set_field(mqd, mqdw::kCpHqdIqTimer, reg::kCpHqdIqTimer_Mtype, kMtypeUc);
  set_field(mqd, mqdw::kCpHqdCtxSaveControl, reg::kCpHqdCtxSaveControl_Mtype, kMtypeUc);
  if (!p.kiq) {
    set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumEn, 1);
    set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumScale, 1);
    set_field(mqd, mqdw::kCpHqdQuantum, reg::kCpHqdQuantum_QuantumDuration, 10);
  }
  mqd[mqdw::kCpHqdPipePriority] = p.high_priority ? 2 : 0;
  mqd[mqdw::kCpHqdQueuePriority] = p.high_priority ? 15 : 0;
  mqd[mqdw::kCpHqdActive] = p.kiq ? 1 : 0;
  return true;
}

void mqd_commit(AmdPolarisAccess& access, ArrayView<const uint32_t> mqd, bool tonga) {
  if (mqd.size() < kMqdAllocationDwords) [[unlikely]] return;
  // Step 1.
  access.update(reg::kCpPqWptrPollCntl, reg::kCpPqWptrPollCntl_En.mask(), 0);
  // Step 2.
  for (uint32_t index = reg::kCpHqdVmid; index <= reg::kCpHqdEopControl; ++index) access.write(index, mqd[word_of(index)]);
  // Step 3: Tonga leaves the EOP pointers alone (erratum).
  if (!tonga) {
    access.write(reg::kCpHqdEopRptr, mqd[mqdw::kCpHqdEopRptr]);
    access.write(reg::kCpHqdEopWptr, mqd[mqdw::kCpHqdEopWptr]);
    access.write(reg::kCpHqdEopWptrMem, mqd[mqdw::kCpHqdEopWptrMem]);
  }
  // Step 4.
  for (uint32_t index = reg::kCpHqdEopEvents; index <= reg::kCpHqdError; ++index) access.write(index, mqd[word_of(index)]);
  // Step 5: the queue becomes active last.
  for (uint32_t index = reg::kCpMqdBaseAddr; index <= reg::kCpHqdActive; ++index) access.write(index, mqd[word_of(index)]);
}

bool mqd_deactivate(AmdPolarisAccess& access, uint32_t request) {
  bool inactive = true;
  if (reg::kCpHqdActive_Active.take(access.read(reg::kCpHqdActive))) {
    access.write(reg::kCpHqdDequeueRequest, request);
    inactive = access.wait(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask(), 0);
  }
  access.write(reg::kCpHqdDequeueRequest, 0);
  access.write(reg::kCpHqdPqRptr, 0);
  access.write(reg::kCpHqdPqWptr, 0);
  return inactive;
}

// ------------------------------------------------------------------------------------------------------------------- the ring

void AmdPolarisCpRing::attach(const CpRingConfig& config, Pm4Ring kind, const CpQueueId& id, uint32_t doorbell, bool register_publish) {
  kernel::ScopedMutex guard(mutex_);
  set_running(false);
  config_ = config;
  kind_ = kind;
  id_ = id;
  doorbell_ = doorbell;
  register_publish_ = register_publish;
  mask_ = static_cast<uint32_t>(config.ring.size() / 4 - 1);
  __atomic_store_n(&wptr_, 0u, __ATOMIC_RELEASE);
  store_shared_dword(config_.writeback, kCpWbRptr, 0);
  store_shared_dword(config_.writeback, kCpWbWptr, 0);
  store_shared_dword(config_.writeback, kCpWbFence, last_sequence());
  driver::dma_clean(config_.writeback.first(kCpWbBytes));
}

void AmdPolarisCpRing::fill_with_nops() {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t words = config_.ring.size() / 4;
  for (uint64_t i = 0; i < words; ++i) store_shared_dword(config_.ring, i * 4, kPm4NopPad);
  driver::dma_clean(config_.ring);
}

uint32_t AmdPolarisCpRing::read_pointer() const {
  if (config_.writeback.size() < kCpWbBytes) [[unlikely]] return 0;
  driver::dma_invalidate(config_.writeback.subview(kCpWbRptr, 4));
  return load_shared_dword(config_.writeback, kCpWbRptr) & mask_;
}

uint32_t AmdPolarisCpRing::free_dwords() const { return (read_pointer() - write_pointer() - 1) & mask_; }

uint32_t AmdPolarisCpRing::fence_value() const {
  if (config_.writeback.size() < kCpWbBytes) [[unlikely]] return 0;
  driver::dma_invalidate(config_.writeback.subview(kCpWbFence, 4));
  return load_shared_dword(config_.writeback, kCpWbFence);
}

bool AmdPolarisCpRing::wait_fence(uint32_t sequence, uint64_t timeout_us) {
  if (fence_failed(sequence)) [[unlikely]] return false;
  const bool signaled = driver::IRegisterSpace::poll(access_.time(), timeout_us, 1, [&] { return fence_signaled(sequence); });
  return signaled && !fence_failed(sequence);
}

void AmdPolarisCpRing::abandon_pending() {
  const uint32_t last = last_sequence();
  const uint32_t first = fence_value() + 1;
  if (static_cast<int32_t>(last - first) < 0) return;   // nothing was pending
  __atomic_store_n(&abandoned_first_, first, __ATOMIC_RELEASE);
  __atomic_store_n(&abandoned_last_, last, __ATOMIC_RELEASE);
}

bool AmdPolarisCpRing::fence_failed(uint32_t sequence) const {
  const uint32_t first = __atomic_load_n(&abandoned_first_, __ATOMIC_ACQUIRE);
  const uint32_t last = __atomic_load_n(&abandoned_last_, __ATOMIC_ACQUIRE);
  return static_cast<int32_t>(sequence - first) >= 0 && static_cast<int32_t>(last - sequence) >= 0 && first != 0;
}

void AmdPolarisCpRing::on_end_of_pipe() {
  __atomic_store_n(&eop_value_, fence_value(), __ATOMIC_RELEASE);
  __atomic_fetch_add(&eops_, 1, __ATOMIC_RELAXED);
}

bool AmdPolarisCpRing::wait_room_locked(uint32_t needed) {
  if (free_dwords() >= needed) return true;
  return driver::IRegisterSpace::poll(access_.time(), kUsecTimeout, 1, [&] { return free_dwords() >= needed; });
}

void AmdPolarisCpRing::copy_into_ring_locked(ArrayView<const uint32_t> words) {
  const uint32_t start = wptr_;
  uint32_t position = start;
  for (const uint32_t word : words) {
    store_shared_dword(config_.ring, uint64_t{position} * 4, word);
    position = (position + 1) & mask_;
  }
  const uint64_t ring_dwords = uint64_t{mask_} + 1;
  const uint64_t first = words.size() < ring_dwords - start ? words.size() : ring_dwords - start;
  driver::dma_clean(config_.ring.subview(uint64_t{start} * 4, first * 4));
  if (first < words.size()) driver::dma_clean(config_.ring.first((words.size() - first) * 4));
  __atomic_store_n(&wptr_, position, __ATOMIC_RELEASE);
}

void AmdPolarisCpRing::publish_locked() {
  // 10.7: the dword index to the shadow first, then the doorbell (Topaz graphics: CP_RB0_WPTR and a read-back).
  store_shared_dword(config_.writeback, kCpWbWptr, wptr_);
  driver::dma_clean(config_.writeback.subview(kCpWbWptr, 4));
  if (register_publish_) {
    access_.write(reg::kCpRb0Wptr, wptr_);
    (void)access_.read(reg::kCpRb0Wptr);
    return;
  }
  doorbells_->write32(doorbell_offset(doorbell_), wptr_);
}

CpStatus AmdPolarisCpRing::finish_locked(AmdPolarisCommandWriter& writer, bool fence, uint32_t* sequence) {
  const uint32_t next = sequence_ + 1;
  if (fence) {
    const uint64_t address = config_.writeback_address + kCpWbFence;
    bool built = false;
    switch (kind_) {
      case Pm4Ring::Graphics: built = pm4_fence_graphics(writer, address, next, false, true); break;
      case Pm4Ring::Compute: built = pm4_fence_compute(writer, address, next, false, true); break;
      case Pm4Ring::Kiq: built = pm4_fence_kiq(writer, address, next, false); break;
    }
    if (!built) [[unlikely]] return CpStatus::TooLong;
  }
  if (!pm4_pad(writer, wptr_, kPm4RingAlignDwords)) [[unlikely]] return CpStatus::TooLong;
  const uint64_t used = writer.size();
  if (used == 0) return CpStatus::Done;
  if (used > mask_) [[unlikely]] return CpStatus::TooLong;
  if (!wait_room_locked(static_cast<uint32_t>(used))) [[unlikely]] return CpStatus::RingFull;
  copy_into_ring_locked(writer.written());
  if (fence) __atomic_store_n(&sequence_, next, __ATOMIC_RELEASE);
  publish_locked();
  if (sequence) *sequence = fence ? next : sequence_;
  return CpStatus::Done;
}

CpStatus AmdPolarisCpRing::ring_test() {
  if (!running()) [[unlikely]] return CpStatus::NotRunning;
  access_.write(reg::kScratchReg0, kRingTestPreset);
  const CpStatus submitted = submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_ring_test(w); });
  if (submitted != CpStatus::Done) [[unlikely]] return submitted;
  if (!access_.wait(reg::kScratchReg0, 0xFFFFFFFFu, kRingTestValue)) [[unlikely]] return CpStatus::Timeout;
  return CpStatus::Done;
}

CpStatus AmdPolarisCpRing::ib_test(ByteView ib, uint64_t ib_address, uint64_t timeout_us) {
  if (!running()) [[unlikely]] return CpStatus::NotRunning;
  if (kind_ == Pm4Ring::Kiq || ib.size() < kPm4IbAlignDwords * 4 || (ib_address & (kPm4IbAlignDwords * 4 - 1)) != 0 ||
      (reinterpret_cast<uintptr_t>(ib.data()) & 3) != 0) [[unlikely]] {
    return CpStatus::BadArgument;
  }
  const uint64_t slot = config_.writeback_address + kCpWbTest;
  store_shared_dword(config_.writeback, kCpWbTest, kRingTestPreset);
  driver::dma_clean(config_.writeback.subview(kCpWbTest, 4));
  uint32_t words[kPm4IbAlignDwords * 2];
  AmdPolarisCommandWriter body(ArrayView<uint32_t>(words, kPm4IbAlignDwords * 2));
  const uint32_t value = kRingTestValue;
  if (!pm4_write_memory(body, Pm4Engine::Me, slot, ArrayView<const uint32_t>(&value, 1)) || !pm4_pad(body, 0, kPm4IbAlignDwords) ||
      body.size() * 4 > ib.size()) [[unlikely]] {
    return CpStatus::TooLong;
  }
  for (uint64_t i = 0; i < body.size(); ++i) store_shared_dword(ib, i * 4, words[i]);
  driver::dma_clean(ib.first(body.size() * 4));
  const uint32_t dwords = static_cast<uint32_t>(body.size());
  const Pm4Ring kind = kind_;
  uint32_t sequence = 0;
  const CpStatus submitted = submit(
      [&](AmdPolarisCommandWriter& w, uint64_t) {
        if (kind == Pm4Ring::Graphics) {
          // 10.3 steps 3 and 4 for a first job of VMID 0 without a preamble.
          return pm4_event_write(w, kEventVsPartialFlush, 4) && pm4_event_write(w, kEventVgtFlush, 0) &&
                 pm4_context_control(w, pm4_context_control_load(true, false, false)) &&
                 pm4_indirect_buffer(w, kind, false, ib_address, dwords, 0);
        }
        return pm4_indirect_buffer(w, kind, false, ib_address, dwords, 0);
      },
      true, &sequence);
  if (submitted != CpStatus::Done) [[unlikely]] return submitted;
  if (!wait_fence(sequence, timeout_us)) [[unlikely]] return CpStatus::Timeout;
  driver::dma_invalidate(config_.writeback.subview(kCpWbTest, 4));
  return load_shared_dword(config_.writeback, kCpWbTest) == kRingTestValue ? CpStatus::Done : CpStatus::WrongValue;
}

void AmdPolarisCpRing::store_mqd() {
  if (config_.mqd.size() < uint64_t{kMqdAllocationDwords} * 4) [[unlikely]] return;
  for (uint32_t i = 0; i < kMqdAllocationDwords; ++i) store_shared_dword(config_.mqd, uint64_t{i} * 4, mqd_[i]);
  driver::dma_clean(config_.mqd.first(uint64_t{kMqdAllocationDwords} * 4));
}

// ------------------------------------------------------------------------------------------------------------------- the engine

AmdPolarisCp::AmdPolarisCp(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells)
    : access_(access),
      doorbells_(doorbells),
      graphics_(access, doorbells),
      kiq_(access, doorbells),
      compute_{{access, doorbells}, {access, doorbells}, {access, doorbells}, {access, doorbells},
               {access, doorbells}, {access, doorbells}, {access, doorbells}, {access, doorbells}} {}

CpStatus AmdPolarisCp::assign(uint32_t num_kcq) { return assign_cp_queues(access_.info(), num_kcq, &queues_); }

AmdPolarisCpRing* AmdPolarisCp::ring_of(uint32_t ring_id) {
  const uint32_t pipe = ring_id & 3, me = (ring_id >> 2) & 3, queue = (ring_id >> 4) & 7;
  if (me == 0) return pipe == 0 ? &graphics_ : nullptr;
  for (uint32_t i = 0; i < queues_.compute_count; ++i) {
    const CpQueueId& id = queues_.compute[i];
    if (id.me == me && id.pipe == pipe && id.queue == queue) return &compute_[i];
  }
  const CpQueueId& k = queues_.kiq;
  if (k.me == me && k.pipe == pipe && k.queue == queue) return &kiq_;
  return nullptr;
}

CpStatus AmdPolarisCp::program_graphics(const CpRingConfig& config, const GfxConfig& gfx) {
  const ChipInfo& info = access_.info();
  const bool topaz = info.chip == Chip::Topaz;
  if (!cp_ring_config_valid(config, false) || gfx.hw_contexts == 0 || (!topaz && doorbells_ == nullptr)) [[unlikely]] {
    return CpStatus::BadArgument;
  }
  // Items 1 and 2.
  access_.write(reg::kCpRbWptrDelay, 0);
  access_.write(reg::kCpRbVmid, 0);
  const uint32_t bufsz = log2_of(config.ring.size() / 8);
  uint32_t cntl = reg::kCpRb0Cntl_RbBufsz.place(bufsz) | reg::kCpRb0Cntl_RbBlksz.place(bufsz - 2) | reg::kCpRb0Cntl_Mtype.place(3) |
                  reg::kCpRb0Cntl_MinIbAvailsz.place(1);
  if (kHostBigEndian) cntl |= reg::kCpRb0Cntl_BufSwap.place(1);
  access_.write(reg::kCpRb0Cntl, cntl);
  access_.write(reg::kCpRb0Cntl, cntl | reg::kCpRb0Cntl_RbRptrWrEna.mask());
  // Items 3 to 5.
  access_.write(reg::kCpRb0Wptr, 0);
  const uint64_t rptr = config.writeback_address + kCpWbRptr, wptr = config.writeback_address + kCpWbWptr;
  access_.write(reg::kCpRb0RptrAddr, lo32(rptr) & 0xFFFFFFFCu);
  access_.write(reg::kCpRb0RptrAddrHi, hi32(rptr) & 0xFF);
  access_.write(reg::kCpRbWptrPollAddrLo, lo32(wptr) & 0xFFFFFFFCu);
  access_.write(reg::kCpRbWptrPollAddrHi, hi32(wptr) & 0xFF);
  // Item 6.
  access_.time().delay_us(kCpRptrSettleUs);
  access_.write(reg::kCpRb0Cntl, cntl);
  // Item 7.
  access_.write(reg::kCpRb0Base, lo32(config.ring_address >> 8));
  access_.write(reg::kCpRb0BaseHi, hi32(config.ring_address >> 8));
  // Item 8.
  if (!topaz) {
    const uint32_t mask = reg::kCpRbDoorbellControl_DoorbellOffset.mask() | reg::kCpRbDoorbellControl_DoorbellHit.mask() |
                          reg::kCpRbDoorbellControl_DoorbellEn.mask();
    access_.update(reg::kCpRbDoorbellControl, mask,
                   reg::kCpRbDoorbellControl_DoorbellOffset.place(reg::kDoorbellGfxRing0) | reg::kCpRbDoorbellControl_DoorbellEn.mask());
    if (!info.apu) {
      access_.write(reg::kCpRbDoorbellRangeLower, reg::kCpRbDoorbellRangeLower_DoorbellRangeLower.place(reg::kDoorbellGfxRing0));
      access_.write(reg::kCpRbDoorbellRangeUpper, reg::kCpRbDoorbellRangeUpper_DoorbellRangeUpper.mask());
    }
  }
  // Item 9.
  graphics_.attach(config, Pm4Ring::Graphics, CpQueueId{0, 0, 0}, reg::kDoorbellGfxRing0, topaz);
  graphics_.fill_with_nops();
  access_.write(reg::kCpMaxContext, gfx.hw_contexts - 1);
  access_.write(reg::kCpEndianSwap, 0);
  access_.write(reg::kCpDeviceId, 1);
  // Item 10.
  access_.update(reg::kCpMeCntl, kCpHalt, 0);
  access_.time().delay_us(kCpUnhaltDelayUs);
  graphics_.set_running(true);
  return CpStatus::Done;
}

CpStatus AmdPolarisCp::start_graphics_stream(RasterPair raster) {
  return graphics_.submit([&](AmdPolarisCommandWriter& w, uint64_t) { return build_clear_state(w, raster) && pm4_set_ce_partition(w); });
}

CpStatus AmdPolarisCp::build_queue(AmdPolarisCpRing& ring, const CpRingConfig& config, Pm4Ring kind, const CpQueueId& id, uint32_t doorbell,
                                   bool kiq, bool high_priority) {
  ring.attach(config, kind, id, doorbell, false);
  MqdParams params;
  params.id = id;
  params.doorbell = doorbell;
  params.kiq = kiq;
  params.high_priority = high_priority;
  params.mqd_address = config.mqd_address;
  params.eop_address = config.eop_address;
  params.ring_address = config.ring_address;
  params.ring_bytes = config.ring.size();
  params.rptr_address = config.writeback_address + kCpWbRptr;
  params.wptr_address = config.writeback_address + kCpWbWptr;
  AmdPolarisAccess::SrbmSelection selection(access_, id.me, id.pipe, id.queue, 0);
  // 15.7: on resume the MQD saved at the first start is used verbatim (its pointers are 0, as built) instead of being rebuilt.
  const bool restore = restore_mqds_ && ring.mqd()[mqdw::kHeader] == kMqdHeader;
  // The KIQ's HQD may still hold the queue of an earlier start (a stop, a suspend, a driver before this one): it is taken down first
  // (10.5 "deactivating a queue directly", drain), which leaves CP_HQD_PQ_RPTR / _WPTR at 0, where attach() put the ring's pointers.
  // mqd_init() then reads that 0 as the current read pointer (10.4).
  if (kiq && !mqd_deactivate(access_, kDequeueDrain)) [[unlikely]] return CpStatus::Timeout;
  if (!restore && !mqd_init(access_, params, ring.mqd())) [[unlikely]] return CpStatus::BadArgument;
  if (kiq) mqd_commit(access_, ring.mqd(), access_.info().chip == Chip::Tonga);
  ring.store_mqd();
  return CpStatus::Done;
}

CpStatus AmdPolarisCp::start_kiq(const CpRingConfig& config) {
  if (!cp_ring_config_valid(config, true) || doorbells_ == nullptr || queues_.kiq.me == 0) [[unlikely]] return CpStatus::BadArgument;
  // Step 1.
  const uint32_t schedulers = rlc_cp_schedulers_value(access_.read(reg::kRlcCpSchedulers), queues_.kiq);
  access_.write(reg::kRlcCpSchedulers, schedulers);
  access_.write(reg::kRlcCpSchedulers, schedulers | 0x80);
  // Step 2.
  const CpStatus built = build_queue(kiq_, config, Pm4Ring::Kiq, queues_.kiq, reg::kDoorbellKiq, true, false);
  if (built != CpStatus::Done) [[unlikely]] return built;
  kiq_.set_running(true);
  return CpStatus::Done;
}

CpStatus AmdPolarisCp::restart_kiq() {
  const CpRingConfig config = kiq_.config();
  if (!cp_ring_config_valid(config, true) || queues_.kiq.me == 0) [[unlikely]] return CpStatus::BadArgument;
  // attach() resets the pointers and keeps the saved MQD (its write pointer is 0, as built).
  kiq_.attach(config, Pm4Ring::Kiq, queues_.kiq, reg::kDoorbellKiq, false);
  const ArrayView<uint32_t> saved = kiq_.mqd();
  config.ring.fill(0);
  driver::dma_clean(config.ring);
  const uint32_t schedulers = rlc_cp_schedulers_value(access_.read(reg::kRlcCpSchedulers), queues_.kiq);
  access_.write(reg::kRlcCpSchedulers, schedulers);
  access_.write(reg::kRlcCpSchedulers, schedulers | 0x80);
  {
    AmdPolarisAccess::SrbmSelection selection(access_, queues_.kiq.me, queues_.kiq.pipe, queues_.kiq.queue, 0);
    mqd_commit(access_, saved, access_.info().chip == Chip::Tonga);
  }
  kiq_.store_mqd();
  kiq_.set_running(true);
  return CpStatus::Done;
}

CpStatus AmdPolarisCp::start_compute(ArrayView<const CpRingConfig> configs) {
  if (configs.size() != queues_.compute_count || doorbells_ == nullptr) [[unlikely]] return CpStatus::BadArgument;
  for (const CpRingConfig& config : configs) {
    if (!cp_ring_config_valid(config, true)) [[unlikely]] return CpStatus::BadArgument;
  }
  if (!kiq_.running()) [[unlikely]] return CpStatus::NotRunning;
  access_.write(reg::kCpMecCntl, 0);
  access_.time().delay_us(kCpUnhaltDelayUs);
  uint64_t mask = 0;
  for (uint32_t i = 0; i < queues_.compute_count; ++i) {
    const bool high = i == 0 && queues_.compute_count > 1;
    const CpStatus built = build_queue(compute_[i], configs[i], Pm4Ring::Compute, queues_.compute[i], compute_ring_doorbell(i), false, high);
    if (built != CpStatus::Done) [[unlikely]] return built;
    mask |= kiq_queue_bit(queues_.compute[i].me, queues_.compute[i].pipe, queues_.compute[i].queue);
  }
  const Chip chip = access_.info().chip;
  if (chip != Chip::Topaz && chip != Chip::Tonga) {
    access_.write(reg::kCpMecDoorbellRangeLower, reg::kDoorbellKiq << 2);
    access_.write(reg::kCpMecDoorbellRangeUpper, reg::kDoorbellMecRing7 << 2);
  }
  access_.update(reg::kCpPqStatus, reg::kCpPqStatus_DoorbellEnable.mask(), reg::kCpPqStatus_DoorbellEnable.mask());
  if (queues_.compute_count == 0) return CpStatus::Done;
  const CpStatus mapped = kiq_.submit([&](AmdPolarisCommandWriter& w, uint64_t) {
    bool ok = pm4_set_resources(w, mask);
    for (uint32_t i = 0; ok && i < queues_.compute_count; ++i) {
      Pm4MapQueue q;
      q.doorbell = compute_ring_doorbell(i);
      q.me = queues_.compute[i].me;
      q.pipe = queues_.compute[i].pipe;
      q.queue = queues_.compute[i].queue;
      q.mqd_address = compute_[i].config().mqd_address;
      q.wptr_address = compute_[i].config().writeback_address + kCpWbWptr;
      ok = pm4_map_queues(w, q);
    }
    return ok;
  });
  if (mapped != CpStatus::Done) [[unlikely]] return mapped;
  const CpStatus tested = kiq_.ring_test();
  if (tested != CpStatus::Done) [[unlikely]] return tested;
  for (uint32_t i = 0; i < queues_.compute_count; ++i) compute_[i].set_running(true);
  return CpStatus::Done;
}

CpStatus AmdPolarisCp::start(const CpStartConfig& c) {
  if (c.gfx == nullptr || c.graphics == nullptr || c.kiq == nullptr || c.compute.size() != queues_.compute_count) [[unlikely]] {
    return CpStatus::BadArgument;
  }
  const bool discrete = !access_.info().apu;
  restore_mqds_ = c.restore_mqds;
  // Step 1.
  if (discrete) set_idle_busy_interrupts(access_, false);
  CpStatus status = start_kiq(*c.kiq);                                                       // step 2
  if (status == CpStatus::Done) status = program_graphics(*c.graphics, *c.gfx);              // step 3
  if (status == CpStatus::Done) status = start_graphics_stream(c.raster);
  if (status == CpStatus::Done) status = start_compute(c.compute);                           // step 4
  if (status == CpStatus::Done) status = graphics_.ring_test();                              // step 5
  if (status == CpStatus::Done) status = kiq_.ring_test();
  for (uint32_t i = 0; status == CpStatus::Done && i < queues_.compute_count; ++i) status = compute_[i].ring_test();
  restore_mqds_ = false;
  if (status != CpStatus::Done) [[unlikely]] {
    halt();
    return status;
  }
  set_idle_busy_interrupts(access_, true);
  return CpStatus::Done;
}

void AmdPolarisCp::stop_rings() {
  graphics_.set_running(false);
  kiq_.set_running(false);
  for (AmdPolarisCpRing& ring : compute_) ring.set_running(false);
}

void AmdPolarisCp::halt() {
  stop_rings();
  access_.update(reg::kCpMeCntl, kCpHalt, kCpHalt);
  access_.time().delay_us(kCpUnhaltDelayUs);
  access_.write(reg::kCpMecCntl, kMecHalt);
  access_.time().delay_us(kCpUnhaltDelayUs);
}

CpStatus AmdPolarisCp::unmap_compute() {
  if (!kiq_.running()) [[unlikely]] return CpStatus::NotRunning;
  for (uint32_t i = 0; i < queues_.compute_count; ++i) compute_[i].set_running(false);
  if (queues_.compute_count == 0) return CpStatus::Done;
  const CpStatus sent = kiq_.submit([&](AmdPolarisCommandWriter& w, uint64_t) {
    bool ok = true;
    for (uint32_t i = 0; ok && i < queues_.compute_count; ++i) ok = pm4_unmap_queues(w, Pm4UnmapAction::Reset, compute_ring_doorbell(i));
    return ok;
  });
  if (sent != CpStatus::Done) [[unlikely]] return sent;
  return kiq_.ring_test();
}

CpStatus AmdPolarisCp::stop(const GfxConfig& gfx, bool cg_pg_enabled, bool for_reset) {
  CpStatus first = CpStatus::Done;
  auto note = [&](CpStatus status) {
    if (first == CpStatus::Done && status != CpStatus::Done) first = status;
  };
  set_fault_interrupts(false);
  if (kiq_.running()) note(unmap_compute());
  const SafeModeResult safe = access_.enter_safe_mode(cg_pg_enabled);
  if (safe == SafeModeResult::ClockOrPowerTimeout || safe == SafeModeResult::AckTimeout) [[unlikely]] note(CpStatus::Timeout);
  if (!for_reset) {
    if (!access_.wait(reg::kGrbmStatus, reg::kGrbmStatus_GuiActive.mask(), 0)) [[unlikely]] note(CpStatus::Timeout);
    if (!access_.wait(reg::kGrbmStatus2, 0xFFFFFFFFu, kGrbmStatus2Idle)) [[unlikely]] note(CpStatus::Timeout);
  }
  halt();
  if (!rlc_stop(access_, gfx)) [[unlikely]] note(CpStatus::Timeout);
  if (!access_.exit_safe_mode()) [[unlikely]] note(CpStatus::Timeout);
  return first;
}

// ------------------------------------------------------------------------------------------------------------------- interrupts

void AmdPolarisCp::set_end_of_pipe_interrupts(bool enable) {
  set_gfx_interrupt(access_, GfxInterrupt::GraphicsEndOfPipe, enable);
  bool done[3][kPipesPerMec] = {};
  for (uint32_t i = 0; i < queues_.compute_count; ++i) {
    const CpQueueId& id = queues_.compute[i];
    if (id.me > 2 || id.pipe >= kPipesPerMec || done[id.me][id.pipe]) continue;
    done[id.me][id.pipe] = true;
    (void)set_compute_eop_interrupt(access_, id.me, id.pipe, enable);   // the assignment only produces MEC1 / MEC2 pipes 0..3
  }
}

void AmdPolarisCp::set_fault_interrupts(bool enable) {
  set_gfx_interrupt(access_, GfxInterrupt::PrivilegedRegister, enable);
  set_gfx_interrupt(access_, GfxInterrupt::PrivilegedInstruction, enable);
  set_gfx_interrupt(access_, GfxInterrupt::EccError, enable);
  set_gfx_interrupt(access_, GfxInterrupt::Sq, enable);
}

bool AmdPolarisCp::attach_interrupts(AmdPolarisIhSources& sources) {
  if (!sources.add(reg::kSrcCpEndOfPipe, &handler_)) [[unlikely]] return false;
  if (!sources.add(reg::kSrcCpPrivRegFault, &handler_)) [[unlikely]] {
    sources.remove(reg::kSrcCpEndOfPipe);
    return false;
  }
  if (!sources.add(reg::kSrcCpPrivInstrFault, &handler_)) [[unlikely]] {
    sources.remove(reg::kSrcCpEndOfPipe);
    sources.remove(reg::kSrcCpPrivRegFault);
    return false;
  }
  return true;
}

void AmdPolarisCp::detach_interrupts(AmdPolarisIhSources& sources) {
  sources.remove(reg::kSrcCpEndOfPipe);
  sources.remove(reg::kSrcCpPrivRegFault);
  sources.remove(reg::kSrcCpPrivInstrFault);
}

void AmdPolarisCp::handle(const IhEntry& entry) {
  if (entry.source == reg::kSrcCpEndOfPipe) {
    AmdPolarisCpRing* ring = ring_of(entry.ring);
    if (ring) ring->on_end_of_pipe();
    return;
  }
  if (entry.source == reg::kSrcCpPrivRegFault || entry.source == reg::kSrcCpPrivInstrFault) {
    // 14.3: the offending job must be cancelled and the ring recovered; the recovery (15.6) reads the ring kept here.
    __atomic_store_n(&last_fault_ring_, entry.ring, __ATOMIC_RELEASE);
    __atomic_fetch_add(&privileged_faults_, 1, __ATOMIC_RELAXED);
  }
}

}  // namespace hardware::amd_polaris
