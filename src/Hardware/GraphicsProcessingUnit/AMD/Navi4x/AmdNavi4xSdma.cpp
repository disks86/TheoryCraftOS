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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t kPage = kGpuPageBytes;
constexpr uint64_t kMaxRingPages = uint64_t{kSdmaMaxRingDwords} * 4 / kPage + 1;   // the ring and the write-back page

constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// A view of 32-bit words over DMA memory: the buffer is page aligned and its size a multiple of the page, and every sub-range this file
// takes starts at a multiple of 4, so the words are aligned; they live as long as the DmaBuffer, which the ring owns.
ArrayView<uint32_t> words_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}
// One aligned word of the write-back page that the engine writes and the CPU reads (or the reverse), accessed atomically so the compiler
// neither caches nor tears it. `offset` is one of the fixed, naturally aligned write-back offsets.
template <class T>
T* shared_word(ByteView page, uint64_t offset) {
  return reinterpret_cast<T*>(page.subview(offset, sizeof(T)).data());
}

}  // namespace

const char* sdma_status_name(SdmaStatus status) {
  switch (status) {
    case SdmaStatus::kOk: return "ok";
    case SdmaStatus::kBadConfig: return "bad SDMA queue configuration";
    case SdmaStatus::kTimeout: return "SDMA time-out";
    case SdmaStatus::kNoMemory: return "no memory for the SDMA ring";
    case SdmaStatus::kNotReady: return "SDMA ring not ready";
    case SdmaStatus::kFull: return "SDMA ring full";
  }
  return "unknown";
}

// --- 7.5 register sequences ---------------------------------------------------------------------------------------------------------------

SdmaStatus sdma_queue_start(AmdNavi4xMmio& mmio, uint32_t engine, const SdmaQueueConfig& c) {
  const bool size_ok = power_of_two(c.ring_dwords) && c.ring_dwords >= kSdmaMinRingDwords && c.ring_dwords <= kSdmaMaxRingDwords;
  const bool aligned = (c.ring_address & 0xFF) == 0 && (c.rptr_report_address & 3) == 0 && (c.wptr_shadow_address & 3) == 0;
  if (engine >= kSdmaEngines || !size_ok || !aligned || c.wptr_dwords > (~uint64_t{0} >> 2) || c.doorbell_index > doorbell::kLast)
      [[unlikely]] {
    return SdmaStatus::kBadConfig;
  }
  auto r = [engine](reg::Reg engine0) { return sdma_reg(engine0, engine); };
  const uint32_t rb_size = static_cast<uint32_t>(__builtin_ctz(c.ring_dwords));
  const uint64_t pointer = c.wptr_dwords << 2;

  // 3.1: size and privilege (the ring stays disabled until 3.10).
  uint32_t cntl = mmio.read(r(reg::kSdma0Queue0RbCntl));
  cntl &= ~(reg::kSdma0Queue0RbCntl_RbEnable.mask() | reg::kSdma0Queue0RbCntl_RbSize.mask() | reg::kSdma0Queue0RbCntl_RbPriv.mask());
  cntl |= reg::kSdma0Queue0RbCntl_RbSize.place(rb_size) | reg::kSdma0Queue0RbCntl_RbPriv.place(1);
  mmio.write(r(reg::kSdma0Queue0RbCntl), cntl);
  // 3.2: pointers.
  mmio.write(r(reg::kSdma0Queue0RbRptr), lo32(pointer));
  mmio.write(r(reg::kSdma0Queue0RbRptrHi), hi32(pointer));
  mmio.write(r(reg::kSdma0Queue0RbWptr), lo32(pointer));
  mmio.write(r(reg::kSdma0Queue0RbWptrHi), hi32(pointer));
  // 3.3: the write-pointer shadow and the read-pointer report.
  mmio.write(r(reg::kSdma0Queue0RbWptrPollAddrLo), lo32(c.wptr_shadow_address));
  mmio.write(r(reg::kSdma0Queue0RbWptrPollAddrHi), hi32(c.wptr_shadow_address));
  mmio.write(r(reg::kSdma0Queue0RbRptrAddrHi), hi32(c.rptr_report_address));
  mmio.write(r(reg::kSdma0Queue0RbRptrAddrLo), lo32(c.rptr_report_address) & ~3u);
  // 3.4: read-pointer write-back on, the register write-pointer poll off, the MCU poll of the shadow on.
  cntl |= reg::kSdma0Queue0RbCntl_RptrWritebackEnable.mask() | reg::kSdma0Queue0RbCntl_McuWptrPollEnable.mask();
  cntl &= ~reg::kSdma0Queue0RbCntl_WptrPollEnable.mask();
  mmio.write(r(reg::kSdma0Queue0RbCntl), cntl);
  // 3.5: the ring base.
  mmio.write(r(reg::kSdma0Queue0RbBase), lo32(c.ring_address >> 8));
  mmio.write(r(reg::kSdma0Queue0RbBaseHi), reg::kSdma0Queue0RbBaseHi_Addr.place(static_cast<uint32_t>(c.ring_address >> 40)));
  // 3.6: the write pointer and the doorbell under MINOR_PTR_UPDATE.
  mmio.write(r(reg::kSdma0Queue0MinorPtrUpdate), 1);
  mmio.write(r(reg::kSdma0Queue0RbWptr), lo32(pointer));
  mmio.write(r(reg::kSdma0Queue0RbWptrHi), hi32(pointer));
  (void)mmio.write_field(r(reg::kSdma0Queue0Doorbell), reg::kSdma0Queue0Doorbell_Enable, 1);
  (void)mmio.write_field(r(reg::kSdma0Queue0DoorbellOffset), reg::kSdma0Queue0DoorbellOffset_Offset, doorbell::dword_index(c.doorbell_index));
  if (engine == 0 && s2a_program_sdma(mmio, doorbell::kSdmaEngine[0], kSdmaEngines) != S2aStatus::kOk) [[unlikely]] {
    mmio.write(r(reg::kSdma0Queue0MinorPtrUpdate), 0);
    return SdmaStatus::kBadConfig;
  }
  mmio.write(r(reg::kSdma0Queue0MinorPtrUpdate), 0);
  // 3.7: the hang watchdog.
  (void)mmio.write_field(r(reg::kSdma0WatchdogCntl), reg::kSdma0WatchdogCntl_QueueHangCount, sdma_hang_count(c.hang_timeout_ms));
  // 3.8: UTCL1 response mode and redo delay; the L2 policies (the AND with 0x00FF0FFF also clears bits 31:24).
  (void)mmio.update(r(reg::kSdma0Utcl1Cntl), reg::kSdma0Utcl1Cntl_RespMode.mask() | reg::kSdma0Utcl1Cntl_RedoDelay.mask(),
                    reg::kSdma0Utcl1Cntl_RespMode.place(3) | reg::kSdma0Utcl1Cntl_RedoDelay.place(9));
  uint32_t page = mmio.read(r(reg::kSdma0Utcl1Page)) & 0x00FF0FFFu;
  page |= reg::kSdma0Utcl1Page_RdL2Policy.place(kSdmaRbPolicyNoAllocate) | reg::kSdma0Utcl1Page_WrL2Policy.place(kSdmaWbPolicyBypass);
  mmio.write(r(reg::kSdma0Utcl1Page), page);
  // 3.9: the MCU running.
  (void)mmio.update(r(reg::kSdma0McuCntl), reg::kSdma0McuCntl_Halt.mask() | reg::kSdma0McuCntl_Reset.mask(), 0);
  // 3.10: the ring and indirect buffers enabled.
  mmio.write(r(reg::kSdma0Queue0RbCntl), cntl | reg::kSdma0Queue0RbCntl_RbEnable.mask());
  (void)mmio.write_field(r(reg::kSdma0Queue0IbCntl), reg::kSdma0Queue0IbCntl_IbEnable, 1);
  return SdmaStatus::kOk;
}

void sdma_set_trap(AmdNavi4xMmio& mmio, uint32_t engine, bool enable) {
  (void)mmio.write_field(sdma_reg(reg::kSdma0Cntl, engine), reg::kSdma0Cntl_TrapEnable, enable ? 1 : 0);
}

namespace {
void stop_queue(AmdNavi4xMmio& mmio, uint32_t engine) {
  (void)mmio.write_field(sdma_reg(reg::kSdma0Queue0RbCntl, engine), reg::kSdma0Queue0RbCntl_RbEnable, 0);
  (void)mmio.write_field(sdma_reg(reg::kSdma0Queue0IbCntl, engine), reg::kSdma0Queue0IbCntl_IbEnable, 0);
}
}  // namespace

void sdma_stop(AmdNavi4xMmio& mmio) {
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) stop_queue(mmio, engine);
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) sdma_set_halt(mmio, engine, true);
}

bool sdma_idle(AmdNavi4xMmio& mmio) {
  bool idle = true;
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) {
    idle &= (mmio.read(sdma_reg(reg::kSdma0StatusReg, engine)) & reg::kSdma0StatusReg_Idle.mask()) != 0;
  }
  return idle;
}

void sdma_soft_reset(AmdNavi4xMmio& mmio, uint32_t engine) {
  if (engine >= kSdmaEngines) [[unlikely]] return;
  stop_queue(mmio, engine);
  const uint32_t halt_reset = reg::kSdma0McuCntl_Halt.mask() | reg::kSdma0McuCntl_Reset.mask();
  (void)mmio.update(sdma_reg(reg::kSdma0McuCntl, engine), halt_reset, halt_reset);
  mmio.write(sdma_reg(reg::kSdma0Queue0Preempt, engine), 0);
  mmio.delay_us(100);
  mmio.write(reg::kGrbmSoftReset, reg::kGrbmSoftReset_SoftResetSdma0.mask() << engine);
  (void)mmio.read(reg::kGrbmSoftReset);
  mmio.delay_us(100);
  mmio.write(reg::kGrbmSoftReset, 0);
  (void)mmio.read(reg::kGrbmSoftReset);
  mmio.delay_us(100);
}

// --- kernel ring ------------------------------------------------------------------------------------------------------------------------

SdmaStatus AmdNavi4xSdmaRing::initialize(uint32_t dwords) {
  kernel::ScopedMutex guard(lock_);
  if (mapped_) [[unlikely]] return SdmaStatus::kNotReady;
  if (!power_of_two(dwords) || dwords < kSdmaMinRingDwords || dwords > kSdmaMaxRingDwords || engine_ >= kSdmaEngines) [[unlikely]] {
    return SdmaStatus::kBadConfig;
  }
  const uint64_t bytes = uint64_t{dwords} * 4 + kPage;
  if (!memory_.allocate(allocator_, bytes, kPage)) [[unlikely]] return SdmaStatus::kNoMemory;
  const uint64_t pages = memory_.size() / kPage;
  const Optional<uint64_t> first = pages <= kMaxRingPages ? gart_.allocate(pages) : Optional<uint64_t>();
  if (!first.has_value()) [[unlikely]] {
    memory_.release();
    return SdmaStatus::kNoMemory;
  }
  uint64_t bus[kMaxRingPages] = {};
  for (uint64_t i = 0; i < pages; ++i) bus[i] = memory_.bus() + i * kPage;
  if (gart_.map(first.value(), ArrayView<const uint64_t>(bus, pages)) != MemoryStatus::kOk) [[unlikely]] {
    (void)gart_.release(first.value());
    memory_.release();
    return SdmaStatus::kNoMemory;
  }
  first_page_ = first.value();
  pages_ = pages;
  gpu_address_ = gart_.gpu_address(first_page_);
  dwords_ = dwords;
  wptr_ = 0;
  fence_sequence_ = trailing_sequence_ = 0;
  mapped_ = true;
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi4xSdmaRing::start(bool restore, uint32_t hang_timeout_ms) {
  kernel::ScopedMutex guard(lock_);
  if (!mapped_) [[unlikely]] return SdmaStatus::kNotReady;
  if (!restore) {
    wptr_ = 0;
    __atomic_store_n(shared_word<uint64_t>(writeback(), kRptrOffset), uint64_t{0}, __ATOMIC_RELAXED);
    __atomic_store_n(shared_word<uint64_t>(writeback(), kWptrShadowOffset), uint64_t{0}, __ATOMIC_RELEASE);
    __atomic_store_n(shared_word<uint32_t>(writeback(), kTableFenceOffset), uint32_t{0}, __ATOMIC_RELEASE);
    table_sequence_ = 0;
  }
  SdmaQueueConfig config;
  config.ring_address = gpu_address_;
  config.ring_dwords = dwords_;
  config.rptr_report_address = writeback_gpu(kRptrOffset);
  config.wptr_shadow_address = writeback_gpu(kWptrShadowOffset);
  config.doorbell_index = doorbell::kSdmaEngine[engine_];
  config.wptr_dwords = wptr_;
  config.hang_timeout_ms = hang_timeout_ms;
  memory_.clean();
  const SdmaStatus status = sdma_queue_start(mmio_, engine_, config);
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  sdma_set_trap(mmio_, engine_, true);
  started_ = true;
  return SdmaStatus::kOk;
}

void AmdNavi4xSdmaRing::shutdown() {
  kernel::ScopedMutex guard(lock_);
  started_ = false;
  if (!mapped_) return;
  (void)gart_.unmap(first_page_, pages_);
  (void)gart_.release(first_page_);
  memory_.release();
  mapped_ = false;
  gpu_address_ = first_page_ = pages_ = wptr_ = 0;
  dwords_ = 0;
}

ArrayView<uint32_t> AmdNavi4xSdmaRing::ring_words() const {
  if (!memory_.valid()) return ArrayView<uint32_t>();
  return words_of(memory_.view().subview(0, ring_bytes()));
}

ByteView AmdNavi4xSdmaRing::writeback() const {
  if (!memory_.valid()) return ByteView();
  return memory_.view().subview(ring_bytes(), kPage);
}

uint64_t AmdNavi4xSdmaRing::rptr() const {
  if (!memory_.valid()) [[unlikely]] return 0;
  driver::dma_invalidate(writeback().subview(kRptrOffset, 8));
  return __atomic_load_n(shared_word<uint64_t>(writeback(), kRptrOffset), __ATOMIC_ACQUIRE) >> 2;
}

uint32_t AmdNavi4xSdmaRing::room() const {
  const uint64_t used = wptr_ - rptr();
  // A reported pointer ahead of ours (or a stale one more than a ring behind) leaves no room rather than an overrun.
  return used >= dwords_ ? 0 : static_cast<uint32_t>(dwords_ - used - 1);
}

uint32_t AmdNavi4xSdmaRing::load32(uint64_t offset) const {
  driver::dma_invalidate(writeback().subview(offset, 4));
  return __atomic_load_n(shared_word<uint32_t>(writeback(), offset), __ATOMIC_ACQUIRE);
}

void AmdNavi4xSdmaRing::store32(uint64_t offset, uint32_t value) {
  __atomic_store_n(shared_word<uint32_t>(writeback(), offset), value, __ATOMIC_RELEASE);
  driver::dma_clean(writeback().subview(offset, 4));
}

SdmaStatus AmdNavi4xSdmaRing::commit(amd_core::AmdCoreSdmaWriter& writer) {
  writer.nop((kSdmaRingAlignDwords - writer.position()) & (kSdmaRingAlignDwords - 1));
  if (!writer.ok()) [[unlikely]] return SdmaStatus::kFull;
  wptr_ += writer.written();
  memory_.clean();   // the packets reach memory before the engine is told
  const uint64_t pointer = wptr_ << 2;
  __atomic_store_n(shared_word<uint64_t>(writeback(), kWptrShadowOffset), pointer, __ATOMIC_RELEASE);
  driver::dma_clean(writeback().subview(kWptrShadowOffset, 8));
  doorbells_.write64(doorbell::byte_offset(doorbell::kSdmaEngine[engine_]), pointer);
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi4xSdmaRing::submit_words(ArrayView<const uint32_t> packets) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
  if (packets.size() == 0) [[unlikely]] return SdmaStatus::kBadConfig;
  const uint64_t available = room();
  const uint64_t end = wptr_ + packets.size();
  const uint64_t pad = (kSdmaRingAlignDwords - (end & (kSdmaRingAlignDwords - 1))) & (kSdmaRingAlignDwords - 1);
  if (packets.size() > available || pad > available - packets.size()) [[unlikely]] return SdmaStatus::kFull;
  ArrayView<uint32_t> words = ring_words();
  const uint64_t mask = words.size() - 1;   // a power of two (initialize)
  uint64_t at = wptr_;
  for (const uint32_t word : packets) words[at++ & mask] = word;
  // The padding NOP and the commit through amd_core's writer, started behind the packets.
  amd_core::AmdCoreSdmaWriter writer(words, static_cast<uint32_t>(end), static_cast<uint32_t>(available - packets.size()),
                                     kSdmaPacketVersion);
  const uint64_t before = wptr_;
  wptr_ = end;
  const SdmaStatus status = commit(writer);
  if (status != SdmaStatus::kOk) [[unlikely]] wptr_ = before;   // room was checked: not expected, but nothing is left committed
  return status;
}

namespace {
constexpr uint32_t kFenceDwords = 4;   // a 32-bit FENCE (10.6)
}  // namespace

uint32_t AmdNavi4xSdmaRing::max_fenced_dwords() const {
  // One dword of the ring always stays empty; the fence and up to 15 padding dwords follow the packets.
  const uint32_t overhead = 1 + kFenceDwords + (kSdmaRingAlignDwords - 1);
  return dwords_ > overhead ? dwords_ - overhead : 0;
}

SdmaStatus AmdNavi4xSdmaRing::place_fenced(ArrayView<const uint32_t> packets, uint32_t* sequence) {
  kernel::ScopedMutex guard(lock_);
  if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
  const uint64_t available = room();
  const uint64_t end = wptr_ + packets.size();
  const uint64_t pad = (kSdmaRingAlignDwords - ((end + kFenceDwords) & (kSdmaRingAlignDwords - 1))) & (kSdmaRingAlignDwords - 1);
  if (packets.size() + kFenceDwords + pad > available) return SdmaStatus::kFull;   // waited for by the caller
  ArrayView<uint32_t> words = ring_words();
  const uint64_t mask = words.size() - 1;
  uint64_t at = wptr_;
  for (const uint32_t word : packets) words[at++ & mask] = word;
  const uint32_t next = table_sequence_ + 1;
  amd_core::AmdCoreSdmaWriter writer(words, static_cast<uint32_t>(end), static_cast<uint32_t>(available - packets.size()),
                                     kSdmaPacketVersion);
  writer.fence32(writeback_gpu(kTableFenceOffset), next);
  const uint64_t before = wptr_;
  wptr_ = end;
  const SdmaStatus status = commit(writer);
  if (status != SdmaStatus::kOk) [[unlikely]] {
    wptr_ = before;   // room was checked: not expected, but nothing is left committed
    return status;
  }
  table_sequence_ = next;
  *sequence = next;
  return SdmaStatus::kOk;
}

SdmaStatus AmdNavi4xSdmaRing::submit_fenced(ArrayView<const uint32_t> packets) {
  if (packets.size() == 0 || packets.size() > max_fenced_dwords()) [[unlikely]] return SdmaStatus::kBadConfig;
  uint32_t sequence = 0;
  SdmaStatus status = SdmaStatus::kFull;
  (void)driver::IRegisterSpace::poll(mmio_.time(), kDeviceTimeoutUs, kPollIntervalUs, [&] {
    status = place_fenced(packets, &sequence);
    return status != SdmaStatus::kFull;
  });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  // Sequence numbers wrap: the fence has arrived once the slot is at or past ours.
  const bool done = driver::IRegisterSpace::poll(mmio_.time(), kDeviceTimeoutUs, kPollIntervalUs, [&] {
    return static_cast<int32_t>(load32(kTableFenceOffset) - sequence) >= 0;
  });
  return done ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

bool AmdNavi4xSdmaRing::wait_word(uint64_t offset, uint32_t value) {
  return driver::IRegisterSpace::poll(mmio_.time(), kDeviceTimeoutUs, kPollIntervalUs, [&] { return load32(offset) == value; });
}

SdmaStatus AmdNavi4xSdmaRing::ring_test() {
  if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
  store32(kTestSlotOffset, kTestSeed);
  const uint64_t slot = writeback_gpu(kTestSlotOffset);
  const uint32_t value[1] = {kTestValue};
  const SdmaStatus status = submit([&](amd_core::AmdCoreSdmaWriter& w) { w.write_linear(slot, ArrayView<const uint32_t>(value, 1)); });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  return wait_word(kTestSlotOffset, kTestValue) ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus AmdNavi4xSdmaRing::ib_test() {
  if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
  store32(kTestSlotOffset, kTestSeed);
  const uint64_t slot = writeback_gpu(kTestSlotOffset);
  const uint32_t value[1] = {kTestValue};
  ArrayView<uint32_t> ib = words_of(writeback().subview(kIbOffset, uint64_t{kIbDwords} * 4));
  amd_core::AmdCoreSdmaWriter ib_writer(ib, kSdmaPacketVersion);
  ib_writer.write_linear(slot, ArrayView<const uint32_t>(value, 1));
  for (int i = 0; i < 3; ++i) ib_writer.nop(1);
  if (!ib_writer.ok() || ib_writer.written() != kIbDwords) [[unlikely]] return SdmaStatus::kBadConfig;
  driver::dma_clean(writeback().subview(kIbOffset, uint64_t{kIbDwords} * 4));
  const uint32_t sequence = ++fence_sequence_;
  const uint64_t ib_address = writeback_gpu(kIbOffset), fence = writeback_gpu(kFenceOffset);
  const SdmaStatus status = submit([&](amd_core::AmdCoreSdmaWriter& w) {
    w.indirect(ib_address, kIbDwords, 0);
    w.fence32(fence, sequence);
  });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  if (!wait_word(kFenceOffset, sequence)) [[unlikely]] return SdmaStatus::kTimeout;
  return load32(kTestSlotOffset) == kTestValue ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

SdmaStatus AmdNavi4xSdmaRing::preempt() {
  if (!started_) [[unlikely]] return SdmaStatus::kNotReady;
  const uint32_t sequence = ++trailing_sequence_;
  const uint64_t trailing = writeback_gpu(kTrailingFenceOffset);
  const SdmaStatus status = submit([&](amd_core::AmdCoreSdmaWriter& w) { w.fence32(trailing, sequence); });
  if (status != SdmaStatus::kOk) [[unlikely]] return status;
  const reg::Reg preempt_reg = sdma_reg(reg::kSdma0Queue0Preempt, engine_);
  mmio_.write(preempt_reg, reg::kSdma0Queue0Preempt_IbPreempt.mask());
  const bool seen = wait_word(kTrailingFenceOffset, sequence);
  mmio_.write(preempt_reg, 0);
  return seen ? SdmaStatus::kOk : SdmaStatus::kTimeout;
}

// --- 15.4 SDMA queue recovery -----------------------------------------------------------------------------------------------------------

QueueResetStatus reset_sdma_queue(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, uint32_t engine, uint32_t queue, uint64_t timeout_us) {
  if (engine >= kSdmaEngines || queue >= kSdmaResetQueues) [[unlikely]] return QueueResetStatus::kBadQueue;
  RlcSafeModeScope safe(safe_mode);
  if (!safe.entered()) [[unlikely]] return QueueResetStatus::kSafeMode;
  const reg::Reg request = engine == 0 ? reg::kSdma0QueueResetReq : reg::kSdma1QueueResetReq;
  const uint32_t bit = 1u << queue;
  mmio.write(request, bit);
  if (!mmio.poll(request, bit, 0, timeout_us)) [[unlikely]] return QueueResetStatus::kTimeout;
  return QueueResetStatus::kOk;
}

QueueResetStatus recover_sdma_ring(AmdNavi4xMmio& mmio, RlcSafeMode& safe_mode, AmdNavi4xSdmaRing& ring, uint64_t timeout_us) {
  if (!ring.started()) [[unlikely]] return QueueResetStatus::kBadQueue;
  const QueueResetStatus status = reset_sdma_queue(mmio, safe_mode, ring.engine(), 0, timeout_us);
  if (status != QueueResetStatus::kOk) [[unlikely]] return status;
  if (ring.start(true) != SdmaStatus::kOk) [[unlikely]] return QueueResetStatus::kRemapFailed;
  return ring.ring_test() == SdmaStatus::kOk ? QueueResetStatus::kOk : QueueResetStatus::kRemapFailed;
}

}  // namespace hardware::amd_navi4x
