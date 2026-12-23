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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdma.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint32_t kTilingConfigMask = 0x70;   // 13.2 step 2.2: GB_ADDR_CONFIG & 0x70

// A big-endian CPU asks the engine to swap the ring, the read-pointer write-back and IBs (13.2 steps 2.4 and 2.10). Every target of this
// OS is little-endian; the bits are set from the build's byte order all the same.
constexpr bool kHostBigEndian = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

}  // namespace

uint32_t sdma_phase_quantum(uint32_t quantum) {
  if (quantum == 0) return 0;
  constexpr uint64_t kValueMax = reg::kSdma0Phase0Quantum_Value.mask() >> reg::kSdma0Phase0Quantum_Value.shift;
  constexpr uint32_t kUnitMax = reg::kSdma0Phase0Quantum_Unit.mask() >> reg::kSdma0Phase0Quantum_Unit.shift;
  uint64_t value = quantum;
  uint32_t unit = 0;
  while (value > kValueMax) {
    value = (value + 1) >> 1;
    ++unit;
  }
  if (unit > kUnitMax) [[unlikely]] {
    value = kValueMax;
    unit = kUnitMax;
  }
  return reg::kSdma0Phase0Quantum_Value.place(static_cast<uint32_t>(value)) | reg::kSdma0Phase0Quantum_Unit.place(unit);
}

uint32_t sdma_soft_reset_bit(uint32_t engine) {
  return engine == 0 ? reg::kSrbmSoftReset_SoftResetSdma.mask() : reg::kSrbmSoftReset_SoftResetSdma1.mask();
}

uint32_t sdma_busy_bit(uint32_t engine) { return engine == 0 ? reg::kSrbmStatus2_SdmaBusy.mask() : reg::kSrbmStatus2_Sdma1Busy.mask(); }

SdmaPublish sdma_publish_mode(const ChipInfo& info, bool sriov) {
  if (info.sdma.major < 3) return SdmaPublish::Register;
  return sriov ? SdmaPublish::Polled : SdmaPublish::Doorbell;
}

const char* sdma_status_name(SdmaStatus status) {
  switch (status) {
    case SdmaStatus::Done: return "done";
    case SdmaStatus::BadArgument: return "bad argument";
    case SdmaStatus::NotRunning: return "ring not running";
    case SdmaStatus::RingFull: return "ring full";
    case SdmaStatus::TooLong: return "submission too long";
    case SdmaStatus::BuildFailed: return "building the commands failed";
    case SdmaStatus::Timeout: return "timeout";
    case SdmaStatus::WrongValue: return "wrong value";
  }
  return "unknown";
}

bool sdma_ring_config_valid(const SdmaRingConfig& config) {
  const uint64_t bytes = config.ring.size();
  return bytes >= kSdmaRingMinBytes && bytes <= kSdmaRingMaxBytes && (bytes & (bytes - 1)) == 0 && (config.ring_address & 0xFF) == 0 &&
         config.ring_address < kMcAddressLimit && config.ring_address <= kMcAddressLimit - bytes &&
         config.writeback.size() >= kSdmaWbBytes && (config.writeback_address & 7) == 0 &&
         config.writeback_address < kMcAddressLimit - kSdmaWbBytes;
}

// ------------------------------------------------------------------------------------------------------------------- memory

VmResult AmdPolarisSdmaRingMemory::allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t ring_bytes) {
  release();
  if (ring_bytes < kSdmaRingMinBytes || ring_bytes > kSdmaRingMaxBytes || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] {
    return VmResult::BadRange;
  }
  const VmResult result = buffer_.allocate(allocator, gart, ring_bytes + kGpuPageBytes);
  if (result != VmResult::Done) [[unlikely]] return result;
  config_.ring = buffer_.view().first(ring_bytes);
  config_.ring_address = buffer_.gpu_address();
  config_.writeback = buffer_.view().subview(ring_bytes, kGpuPageBytes);
  config_.writeback_address = buffer_.gpu_address(ring_bytes);
  return VmResult::Done;
}

// ------------------------------------------------------------------------------------------------------------------- the ring

void AmdPolarisSdmaRing::attach(const SdmaRingConfig& config, const SdmaConfig& packets, SdmaPublish publish) {
  kernel::ScopedMutex guard(mutex_);
  set_running(false);
  config_ = config;
  packets_ = packets;
  publish_ = publish;
  mask_ = static_cast<uint32_t>(config.ring.size() / 4 - 1);
  __atomic_store_n(&wptr_, 0u, __ATOMIC_RELEASE);
  // The engine starts reading at 0 (step 2.5); the slot is cleared so that a stale value of an earlier run cannot be taken for progress.
  store_shared_dword(config_.writeback, kSdmaWbRptr, 0);
  store_shared_dword(config_.writeback, kSdmaWbWptr, 0);
  driver::dma_clean(config_.writeback.first(kSdmaWbBytes));
}

uint32_t AmdPolarisSdmaRing::read_pointer() const {
  if (config_.writeback.size() < kSdmaWbBytes) [[unlikely]] return 0;
  driver::dma_invalidate(config_.writeback.subview(kSdmaWbRptr, 4));
  return (load_shared_dword(config_.writeback, kSdmaWbRptr) >> 2) & mask_;
}

uint32_t AmdPolarisSdmaRing::free_dwords() const { return (read_pointer() - write_pointer() - 1) & mask_; }

uint32_t AmdPolarisSdmaRing::hardware_write_pointer() {
  if (publish_ == SdmaPublish::Polled) {
    driver::dma_invalidate(config_.writeback.subview(kSdmaWbWptr, 4));
    return (load_shared_dword(config_.writeback, kSdmaWbWptr) >> 2) & mask_;
  }
  return (access_.read(sdma_register(engine_, reg::kSdma0GfxRbWptr)) >> 2) & mask_;
}

uint32_t AmdPolarisSdmaRing::fence_value() const {
  if (config_.writeback.size() < kSdmaWbBytes) [[unlikely]] return 0;
  driver::dma_invalidate(config_.writeback.subview(kSdmaWbFence, 4));
  return load_shared_dword(config_.writeback, kSdmaWbFence);
}

bool AmdPolarisSdmaRing::wait_fence(uint32_t sequence, uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(access_.time(), timeout_us, 1, [&] { return fence_signaled(sequence); });
}

void AmdPolarisSdmaRing::on_trap() {
  __atomic_store_n(&trap_value_, fence_value(), __ATOMIC_RELEASE);
  __atomic_fetch_add(&traps_, 1, __ATOMIC_RELAXED);
}

bool AmdPolarisSdmaRing::wait_room_locked(uint32_t needed) {
  if (free_dwords() >= needed) return true;
  return driver::IRegisterSpace::poll(access_.time(), kUsecTimeout, 1, [&] { return free_dwords() >= needed; });
}

void AmdPolarisSdmaRing::copy_into_ring_locked(ArrayView<const uint32_t> words) {
  const uint32_t start = wptr_;
  uint32_t position = start;
  for (const uint32_t word : words) {
    store_shared_dword(config_.ring, uint64_t{position} * 4, word);
    position = (position + 1) & mask_;
  }
  // The CPU wrote, the engine will read: clean the written lines (two pieces when the words wrapped around the end).
  const uint64_t ring_dwords = uint64_t{mask_} + 1;
  const uint64_t first = words.size() < ring_dwords - start ? words.size() : ring_dwords - start;
  driver::dma_clean(config_.ring.subview(uint64_t{start} * 4, first * 4));
  if (first < words.size()) driver::dma_clean(config_.ring.first((words.size() - first) * 4));
  __atomic_store_n(&wptr_, position, __ATOMIC_RELEASE);
}

void AmdPolarisSdmaRing::publish_locked() {
  const uint32_t bytes = wptr_ << 2;   // 13.1: registers, doorbells and the shadow take byte offsets
  switch (publish_) {
    case SdmaPublish::Doorbell:
      doorbells_->write32(doorbell_offset(sdma_doorbell(engine_)), bytes);
      break;
    case SdmaPublish::Register:
      access_.write(sdma_register(engine_, reg::kSdma0GfxRbWptr), bytes);
      break;
    case SdmaPublish::Polled:
      store_shared_dword(config_.writeback, kSdmaWbWptr, bytes);
      driver::dma_clean(config_.writeback.subview(kSdmaWbWptr, 4));
      break;
  }
}

SdmaStatus AmdPolarisSdmaRing::finish_locked(AmdPolarisCommandWriter& writer, bool fence, uint32_t* sequence) {
  const uint32_t next = sequence_ + 1;
  if (fence && !sdma_fence(writer, packets_, config_.writeback_address + kSdmaWbFence, next, false)) [[unlikely]] return SdmaStatus::TooLong;
  if (!sdma_pad(writer, packets_, wptr_, kSdmaRingAlignDwords)) [[unlikely]] return SdmaStatus::TooLong;
  const uint64_t used = writer.size();
  if (used == 0) return SdmaStatus::Done;   // nothing built, no fence: nothing to publish
  if (used > mask_) [[unlikely]] return SdmaStatus::TooLong;
  if (!wait_room_locked(static_cast<uint32_t>(used))) [[unlikely]] return SdmaStatus::RingFull;
  copy_into_ring_locked(writer.written());
  if (fence) __atomic_store_n(&sequence_, next, __ATOMIC_RELEASE);
  publish_locked();
  if (sequence) *sequence = fence ? next : sequence_;
  return SdmaStatus::Done;
}

SdmaStatus AmdPolarisSdmaRing::ring_test() {
  if (!running()) [[unlikely]] return SdmaStatus::NotRunning;
  store_shared_dword(config_.writeback, kSdmaWbTest, kRingTestPreset);
  driver::dma_clean(config_.writeback.subview(kSdmaWbTest, 4));
  const uint64_t slot = config_.writeback_address + kSdmaWbTest;
  const SdmaStatus submitted = submit([&](AmdPolarisCommandWriter& writer, uint64_t) { return sdma_ring_test(writer, slot); });
  if (submitted != SdmaStatus::Done) [[unlikely]] return submitted;
  const bool written = driver::IRegisterSpace::poll(access_.time(), kUsecTimeout, 1, [&] {
    driver::dma_invalidate(config_.writeback.subview(kSdmaWbTest, 4));
    return load_shared_dword(config_.writeback, kSdmaWbTest) == kRingTestValue;
  });
  return written ? SdmaStatus::Done : SdmaStatus::Timeout;
}

SdmaStatus AmdPolarisSdmaRing::ib_test(ByteView ib, uint64_t ib_address, uint64_t timeout_us) {
  if (ib.size() < kSdmaIbAlignDwords * 4 || (ib_address & 31) != 0 || ib_address >= kMcAddressLimit) [[unlikely]] {
    return SdmaStatus::BadArgument;
  }
  if (!running()) [[unlikely]] return SdmaStatus::NotRunning;
  store_shared_dword(config_.writeback, kSdmaWbTest, kRingTestPreset);
  driver::dma_clean(config_.writeback.subview(kSdmaWbTest, 4));
  // The IB: WRITE LINEAR of one dword (5 words), padded to 8.
  uint32_t words[kSdmaIbAlignDwords] = {};
  AmdPolarisCommandWriter writer(ArrayView<uint32_t>(words, kSdmaIbAlignDwords));
  if (!sdma_ring_test(writer, config_.writeback_address + kSdmaWbTest) || !sdma_pad(writer, packets_, 0, kSdmaIbAlignDwords)) [[unlikely]] {
    return SdmaStatus::TooLong;
  }
  const uint64_t dwords = writer.size();
  uint64_t offset = 0;
  for (const uint32_t word : writer.written()) {
    store_shared_dword(ib, offset, word);
    offset += 4;
  }
  driver::dma_clean(ib.first(dwords * 4));
  uint32_t sequence = 0;
  const SdmaStatus submitted = submit(
      [&](AmdPolarisCommandWriter& ring, uint64_t position) {
        return sdma_indirect(ring, position, 0, ib_address, static_cast<uint32_t>(dwords));
      },
      true, &sequence);
  if (submitted != SdmaStatus::Done) [[unlikely]] return submitted;
  if (!wait_fence(sequence, timeout_us)) [[unlikely]] return SdmaStatus::Timeout;
  driver::dma_invalidate(config_.writeback.subview(kSdmaWbTest, 4));
  return load_shared_dword(config_.writeback, kSdmaWbTest) == kRingTestValue ? SdmaStatus::Done : SdmaStatus::WrongValue;
}

// ------------------------------------------------------------------------------------------------------------------- the engines

AmdPolarisSdma::AmdPolarisSdma(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells)
    : access_(access), doorbells_(doorbells), ring0_(access, doorbells, 0), ring1_(access, doorbells, 1) {}

void AmdPolarisSdma::apply_golden() { amd_polaris::apply_golden(access_, sdma_golden(access_.info().chip)); }

void AmdPolarisSdma::halt(uint32_t engine, bool halted) {
  if (engine >= engines()) [[unlikely]] return;
  access_.update(sdma_register(engine, reg::kSdma0F32Cntl), reg::kSdma0F32Cntl_Halt.mask(), reg::kSdma0F32Cntl_Halt.place(halted));
}

SdmaStatus AmdPolarisSdma::program(uint32_t engine, const SdmaRingConfig& config, const SdmaOptions& options) {
  const SdmaPublish publish = sdma_publish_mode(access_.info(), options.sriov);
  if (engine >= engines() || !sdma_ring_config_valid(config) || (publish == SdmaPublish::Doorbell && !doorbells_)) [[unlikely]] {
    return SdmaStatus::BadArgument;
  }
  const auto r = [engine](uint32_t sdma0_index) { return sdma_register(engine, sdma0_index); };
  // 2.1: the per-VMID registers, each VMID selected through SRBM_GFX_CNTL; the selection ends with SRBM_GFX_CNTL = 0.
  {
    AmdPolarisAccess::SrbmSelection selection(access_, 0, 0, 0, 0);
    for (uint32_t vmid = 0; vmid < 16; ++vmid) {
      if (vmid != 0) selection.select(0, 0, 0, vmid);
      access_.write(r(reg::kSdma0GfxVirtualAddr), 0);
      access_.write(r(reg::kSdma0GfxApe1Cntl), 0);
    }
  }
  // 2.2, 2.3.
  access_.write(r(reg::kSdma0TilingConfig), access_.read(reg::kGbAddrConfig) & kTilingConfigMask);
  access_.write(r(reg::kSdma0SemWaitFailTimerCntl), 0);
  // 2.4: the ring size in dwords as a power of two.
  const uint32_t size = static_cast<uint32_t>(__builtin_ctzll(config.ring.size() / 4));
  const uint32_t swaps = reg::kSdma0GfxRbCntl_RbSwapEnable.mask() | reg::kSdma0GfxRbCntl_RptrWritebackSwapEnable.mask();
  uint32_t rb_cntl = access_.read(r(reg::kSdma0GfxRbCntl));
  rb_cntl = (rb_cntl & ~(reg::kSdma0GfxRbCntl_RbSize.mask() | swaps)) | reg::kSdma0GfxRbCntl_RbSize.place(size) |
            (kHostBigEndian ? swaps : 0u);
  access_.write(r(reg::kSdma0GfxRbCntl), rb_cntl);
  // 2.5.
  access_.write(r(reg::kSdma0GfxRbRptr), 0);
  access_.write(r(reg::kSdma0GfxRbWptr), 0);
  access_.write(r(reg::kSdma0GfxIbRptr), 0);
  access_.write(r(reg::kSdma0GfxIbOffset), 0);
  // 2.6: the read-pointer write-back slot.
  const uint64_t rptr_slot = config.writeback_address + kSdmaWbRptr;
  access_.write(r(reg::kSdma0GfxRbRptrAddrHi), hi32(rptr_slot));
  access_.write(r(reg::kSdma0GfxRbRptrAddrLo), lo32(rptr_slot) & reg::kSdma0GfxRbRptrAddrLo_Addr.mask());
  rb_cntl |= reg::kSdma0GfxRbCntl_RptrWritebackEnable.mask();
  access_.write(r(reg::kSdma0GfxRbCntl), rb_cntl);
  // 2.7.
  access_.write(r(reg::kSdma0GfxRbBase), static_cast<uint32_t>(config.ring_address >> 8));
  access_.write(r(reg::kSdma0GfxRbBaseHi), static_cast<uint32_t>(config.ring_address >> 40));
  if (publish != SdmaPublish::Register) {
    // 2.8: the doorbell (disabled under SR-IOV: the pointer is polled).
    access_.write(r(reg::kSdma0GfxRbWptr), 0);
    access_.write(r(reg::kSdma0GfxDoorbell), reg::kSdma0GfxDoorbell_Offset.place(sdma_doorbell(engine)) |
                                                 reg::kSdma0GfxDoorbell_Enable.place(publish == SdmaPublish::Doorbell));
    // 2.9: the write-pointer shadow, polled only under SR-IOV.
    const uint64_t wptr_slot = config.writeback_address + kSdmaWbWptr;
    access_.write(r(reg::kSdma0GfxRbWptrPollAddrLo), lo32(wptr_slot) & reg::kSdma0GfxRbWptrPollAddrLo_Addr.mask());
    access_.write(r(reg::kSdma0GfxRbWptrPollAddrHi), hi32(wptr_slot));
    access_.update(r(reg::kSdma0GfxRbWptrPollCntl), reg::kSdma0GfxRbWptrPollCntl_Enable.mask(),
                   reg::kSdma0GfxRbWptrPollCntl_Enable.place(publish == SdmaPublish::Polled));
    if (publish == SdmaPublish::Polled) access_.write(r(reg::kSdma0GfxRbWptr), 0);
  }
  // 2.10.
  rb_cntl |= reg::kSdma0GfxRbCntl_RbEnable.mask();
  access_.write(r(reg::kSdma0GfxRbCntl), rb_cntl);
  const uint32_t ib_bits = reg::kSdma0GfxIbCntl_IbEnable.mask() | reg::kSdma0GfxIbCntl_IbSwapEnable.mask();
  access_.update(r(reg::kSdma0GfxIbCntl), ib_bits, reg::kSdma0GfxIbCntl_IbEnable.mask() | (kHostBigEndian ? reg::kSdma0GfxIbCntl_IbSwapEnable.mask() : 0u));
  ring(engine).attach(config, sdma_config(access_.info(), engine, options.feature_version[engine]), publish);
  return SdmaStatus::Done;
}

void AmdPolarisSdma::enable_context_switch(const SdmaOptions& options) {
  if (sdma24()) return;   // 7.8: SDMA 2.4 has no SDMA0_CNTL context-switch or phase-quantum programming
  const uint32_t quantum = sdma_phase_quantum(options.phase_quantum);
  const uint32_t bits = reg::kSdma0Cntl_AutoCtxswEnable.mask() | reg::kSdma0Cntl_AtcL1Enable.mask();
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    access_.update(sdma_register(engine, reg::kSdma0Cntl), bits, bits);
    if (quantum != 0) {
      access_.write(sdma_register(engine, reg::kSdma0Phase0Quantum), quantum);
      access_.write(sdma_register(engine, reg::kSdma0Phase1Quantum), quantum);
    }
  }
}

SdmaStatus AmdPolarisSdma::start(ArrayView<const SdmaRingConfig> rings, const SdmaOptions& options) {
  if (rings.size() < engines()) [[unlikely]] return SdmaStatus::BadArgument;
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    if (!sdma_ring_config_valid(rings[engine])) [[unlikely]] return SdmaStatus::BadArgument;
  }
  if (sdma_publish_mode(access_.info(), options.sriov) == SdmaPublish::Doorbell && !doorbells_) [[unlikely]] return SdmaStatus::BadArgument;
  apply_golden();
  stop();
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    const SdmaStatus programmed = program(engine, rings[engine], options);
    if (programmed != SdmaStatus::Done) [[unlikely]] {
      stop();
      return programmed;
    }
  }
  for (uint32_t engine = 0; engine < engines(); ++engine) halt(engine, false);
  enable_context_switch(options);
  for (uint32_t engine = 0; engine < engines(); ++engine) ring(engine).set_running(true);
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    const SdmaStatus tested = ring(engine).ring_test();
    if (tested != SdmaStatus::Done) [[unlikely]] {
      stop();
      return tested;
    }
  }
  return SdmaStatus::Done;
}

void AmdPolarisSdma::stop() {
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    ring(engine).set_running(false);
    access_.update(sdma_register(engine, reg::kSdma0GfxRbCntl), reg::kSdma0GfxRbCntl_RbEnable.mask(), 0);
    access_.update(sdma_register(engine, reg::kSdma0GfxIbCntl), reg::kSdma0GfxIbCntl_IbEnable.mask(), 0);
  }
  for (uint32_t engine = 0; engine < engines(); ++engine) halt(engine, true);
}

void AmdPolarisSdma::set_trap_interrupt(bool enable) {
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    access_.update(sdma_register(engine, reg::kSdma0Cntl), reg::kSdma0Cntl_TrapEnable.mask(), reg::kSdma0Cntl_TrapEnable.place(enable));
  }
}

void AmdPolarisSdma::soft_reset(uint32_t engine_mask) {
  uint32_t bits = 0;
  for (uint32_t engine = 0; engine < engines(); ++engine) {
    if ((engine_mask & (1u << engine)) == 0) continue;
    ring(engine).set_running(false);
    halt(engine, true);
    bits |= sdma_soft_reset_bit(engine);
  }
  if (bits == 0) return;
  uint32_t value = access_.read(reg::kSrbmSoftReset) | bits;
  access_.write(reg::kSrbmSoftReset, value);
  (void)access_.read(reg::kSrbmSoftReset);
  access_.time().delay_us(kSdmaResetDelayUs);
  value &= ~bits;
  access_.write(reg::kSrbmSoftReset, value);
  (void)access_.read(reg::kSrbmSoftReset);
  access_.time().delay_us(kSdmaResetDelayUs);
}

bool AmdPolarisSdma::busy(uint32_t engine) {
  if (engine >= engines()) [[unlikely]] return false;
  return (access_.read(reg::kSrbmStatus2) & sdma_busy_bit(engine)) != 0;
}

bool AmdPolarisSdma::idle(uint32_t engine) {
  if (engine >= engines()) [[unlikely]] return true;
  const bool status_idle = (access_.read(sdma_register(engine, reg::kSdma0StatusReg)) & reg::kSdma0StatusReg_Idle.mask()) != 0;
  return status_idle && !busy(engine);
}

bool AmdPolarisSdma::attach_interrupts(AmdPolarisIhSources& sources) {
  if (!sources.add(reg::kSrcSdmaTrap, &handler_)) [[unlikely]] return false;
  if (!sources.add(reg::kSrcSdmaSrbmWrite, &handler_)) [[unlikely]] {
    sources.remove(reg::kSrcSdmaTrap);
    return false;
  }
  return true;
}

void AmdPolarisSdma::detach_interrupts(AmdPolarisIhSources& sources) {
  sources.remove(reg::kSrcSdmaTrap);
  sources.remove(reg::kSrcSdmaSrbmWrite);
}

void AmdPolarisSdma::handle(const IhEntry& entry) {
  const SdmaRingId id = decode_sdma_ring_id(entry.ring);
  if (entry.source == reg::kSrcSdmaSrbmWrite) {
    __atomic_fetch_add(&illegal_writes_, 1, __ATOMIC_RELAXED);
    return;
  }
  // Source 224: queue 0 is the kernel ring; other queues belong to the compute scheduler's user queues.
  if (entry.source == reg::kSrcSdmaTrap && id.engine < engines() && id.queue == 0) ring(id.engine).on_trap();
}

}  // namespace hardware::amd_polaris
