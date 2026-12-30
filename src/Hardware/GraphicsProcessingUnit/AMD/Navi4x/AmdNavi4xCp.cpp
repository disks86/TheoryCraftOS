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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t kPage = kGpuPageBytes;
constexpr uint64_t kMapChunk = 64;   // GART pages mapped per call (a bounded stack array)
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_of(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

// The descriptor dword `index` (the caller checked the descriptor's length).
inline uint32_t at(ArrayView<const uint32_t> mqd, uint32_t index) { return mqd[index]; }

}  // namespace

const char* cp_status_name(CpStatus status) {
  switch (status) {
    case CpStatus::kOk: return "ok";
    case CpStatus::kBadConfig: return "bad queue configuration";
    case CpStatus::kNoMemory: return "no memory for the queue";
    case CpStatus::kNotReady: return "queue not ready";
    case CpStatus::kFull: return "ring full";
    case CpStatus::kTimeout: return "command processor time-out";
    case CpStatus::kFailed: return "MES command failed";
    case CpStatus::kUnsupported: return "not supported on this queue";
  }
  return "unknown";
}

// --- memory ------------------------------------------------------------------------------------------------------------------------------

CpStatus AmdNavi4xGartBuffer::allocate(uint64_t bytes) {
  if (mapped_) [[unlikely]] return CpStatus::kNotReady;
  if (bytes == 0 || bytes > kMaxPages * kPage) [[unlikely]] return CpStatus::kBadConfig;
  if (!memory_.allocate(allocator_, bytes, kPage)) [[unlikely]] return CpStatus::kNoMemory;
  const uint64_t pages = memory_.size() / kPage;
  const Optional<uint64_t> first = gart_.allocate(pages);
  if (!first.has_value()) [[unlikely]] {
    memory_.release();
    return CpStatus::kNoMemory;
  }
  for (uint64_t done = 0; done < pages;) {
    uint64_t bus[kMapChunk] = {};
    const uint64_t count = pages - done < kMapChunk ? pages - done : kMapChunk;
    for (uint64_t i = 0; i < count; ++i) bus[i] = memory_.bus() + (done + i) * kPage;
    if (gart_.map(first.value() + done, ArrayView<const uint64_t>(bus, count)) != MemoryStatus::kOk) [[unlikely]] {
      (void)gart_.unmap(first.value(), done);
      (void)gart_.release(first.value());
      memory_.release();
      return CpStatus::kNoMemory;
    }
    done += count;
  }
  first_page_ = first.value();
  pages_ = pages;
  gpu_ = gart_.gpu_address(first_page_);
  mapped_ = true;
  return CpStatus::kOk;
}

void AmdNavi4xGartBuffer::release() {
  if (!mapped_) return;
  (void)gart_.unmap(first_page_, pages_);
  (void)gart_.release(first_page_);
  memory_.release();
  mapped_ = false;
  gpu_ = first_page_ = pages_ = 0;
}

ArrayView<uint32_t> AmdNavi4xGartBuffer::words(uint64_t offset, uint64_t count) const {
  const uint64_t size = memory_.size();
  if (!mapped_ || (offset & 3) != 0 || offset > size || count > (size - offset) / 4) [[unlikely]] return ArrayView<uint32_t>();
  // The buffer is page aligned and `offset` a multiple of 4, so the words are aligned; they live as long as the DmaBuffer.
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(memory_.view().subview(offset, count * 4).data()), count);
}

void AmdNavi4xGartBuffer::clean(uint64_t offset, uint64_t length) const {
  const uint64_t size = memory_.size();
  if (!mapped_ || offset >= size) return;
  driver::dma_clean(memory_.view().subview(offset, length > size - offset ? size - offset : length));
}

void AmdNavi4xGartBuffer::invalidate(uint64_t offset, uint64_t length) const {
  const uint64_t size = memory_.size();
  if (!mapped_ || offset >= size) return;
  driver::dma_invalidate(memory_.view().subview(offset, length > size - offset ? size - offset : length));
}

CpStatus AmdNavi4xWriteback::initialize() {
  if (writeback_) [[unlikely]] return CpStatus::kNotReady;
  const CpStatus status = buffer_.allocate(uint64_t{amd_core::AmdCoreWriteback::kWords} * 4);
  if (status != CpStatus::kOk) [[unlikely]] return status;
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>::make(allocator_, buffer_.words(0, amd_core::AmdCoreWriteback::kWords),
                                                                 buffer_.gpu_address());
  if (!writeback_ || !writeback_->valid()) [[unlikely]] {
    writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
    buffer_.release();
    return CpStatus::kNoMemory;
  }
  return CpStatus::kOk;
}

void AmdNavi4xWriteback::shutdown() {
  writeback_ = UniquePointer<amd_core::AmdCoreWriteback>();
  buffer_.release();
}

// --- 7.3.4 kernel queues without MES ------------------------------------------------------------------------------------------------------

CpStatus kiq_program_hqd(AmdNavi4xMmio& mmio, GrbmBanks& banks, const KiqHqdConfig& c) {
  const uint64_t dword = uint64_t{c.doorbell_index} * 2;
  if (c.mqd.size() < mqd_compute::kDwords || c.me > 3 || c.pipe > 3 || c.queue > 7 ||
      (c.doorbell && dword > reg::kCpMecDoorbellRangeLower_DoorbellRangeLower.mask() >> 2)) [[unlikely]] {
    return CpStatus::kBadConfig;
  }
  namespace m = mqd_compute;
  const ArrayView<const uint32_t> q = c.mqd;
  set_kiq(mmio, c.me, c.pipe, c.queue);   // step 1
  GrbmBanks::Selection selection(banks, c.me, c.pipe, c.queue, 0);
  if (c.virtual_function) mmio.write(reg::kCpHqdActive, 0);                                  // 2.1
  (void)mmio.write_field(reg::kCpPqWptrPollCntl, reg::kCpPqWptrPollCntl_En, 0);               // 2.2
  mmio.write(reg::kCpHqdEopBaseAddr, at(q, m::kCpHqdEopBaseAddrLo));                          // 2.3
  mmio.write(reg::kCpHqdEopBaseAddrHi, at(q, m::kCpHqdEopBaseAddrHi));
  mmio.write(reg::kCpHqdEopControl, at(q, m::kCpHqdEopControl));
  mmio.write(reg::kCpHqdPqDoorbellControl, at(q, m::kCpHqdPqDoorbellControl));
  if ((mmio.read(reg::kCpHqdActive) & reg::kCpHqdActive_Active.mask()) != 0) {                 // 2.4
    mmio.write(reg::kCpHqdDequeueRequest, 1);
    if (!mmio.poll(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask(), 0)) [[unlikely]] return CpStatus::kTimeout;
    mmio.write(reg::kCpHqdDequeueRequest, at(q, m::kCpHqdDequeueRequest));
    mmio.write(reg::kCpHqdPqRptr, at(q, m::kCpHqdPqRptr));
    mmio.write(reg::kCpHqdPqWptrLo, at(q, m::kCpHqdPqWptrLo));
    mmio.write(reg::kCpHqdPqWptrHi, at(q, m::kCpHqdPqWptrHi));
  }
  mmio.write(reg::kCpMqdBaseAddr, at(q, m::kCpMqdBaseAddrLo));                                // 2.5
  mmio.write(reg::kCpMqdBaseAddrHi, at(q, m::kCpMqdBaseAddrHi));
  mmio.write(reg::kCpMqdControl, at(q, m::kCpMqdControl));
  mmio.write(reg::kCpHqdPqBase, at(q, m::kCpHqdPqBaseLo));
  mmio.write(reg::kCpHqdPqBaseHi, at(q, m::kCpHqdPqBaseHi));
  mmio.write(reg::kCpHqdPqControl, at(q, m::kCpHqdPqControl));
  mmio.write(reg::kCpHqdPqRptrReportAddr, at(q, m::kCpHqdPqRptrReportAddrLo));
  mmio.write(reg::kCpHqdPqRptrReportAddrHi, at(q, m::kCpHqdPqRptrReportAddrHi));
  mmio.write(reg::kCpHqdPqWptrPollAddr, at(q, m::kCpHqdPqWptrPollAddrLo));
  mmio.write(reg::kCpHqdPqWptrPollAddrHi, at(q, m::kCpHqdPqWptrPollAddrHi));
  if (c.doorbell) {                                                                            // 2.6
    mmio.write(reg::kCpMecDoorbellRangeLower, doorbell::byte_range_value(c.doorbell_index));
    mmio.write(reg::kCpMecDoorbellRangeUpper, doorbell::byte_range_value(doorbell::kComputeUserQueueLast));
  }
  mmio.write(reg::kCpHqdPqDoorbellControl, at(q, m::kCpHqdPqDoorbellControl));                // 2.7
  mmio.write(reg::kCpHqdPqWptrLo, at(q, m::kCpHqdPqWptrLo));
  mmio.write(reg::kCpHqdPqWptrHi, at(q, m::kCpHqdPqWptrHi));
  mmio.write(reg::kCpHqdVmid, at(q, m::kCpHqdVmid));
  mmio.write(reg::kCpHqdPersistentState, at(q, m::kCpHqdPersistentState));
  mmio.write(reg::kCpHqdActive, at(q, m::kCpHqdActive));
  if (c.doorbell) (void)mmio.write_field(kCpPqStatus, kCpPqStatus_DoorbellEnable, 1);          // 2.8
  return CpStatus::kOk;
}

CpStatus legacy_rb_cntl(uint32_t ring_bytes, uint32_t* out) {
  if (!power_of_two(ring_bytes) || ring_bytes < 32) [[unlikely]] return CpStatus::kBadConfig;
  const uint32_t bufsz = log2_of(ring_bytes / 8);
  *out = reg::kCpRb0Cntl_RbBufsz.place(bufsz) | reg::kCpRb0Cntl_RbBlksz.place(bufsz - 2) | reg::kCpRb0Cntl_KmdQueue.place(1);
  return CpStatus::kOk;
}

CpStatus gfx_ring0_program(AmdNavi4xMmio& mmio, GrbmBanks& banks, const LegacyGfxRingConfig& c) {
  uint32_t cntl = 0;
  const uint64_t dword = uint64_t{c.doorbell_index} * 2;
  const bool addresses_ok = (c.ring_address & 0xFF) == 0 && c.ring_address < (uint64_t{1} << 48) && (c.rptr_address & 3) == 0 &&
                            (c.wptr_shadow_address & 3) == 0 && c.rptr_address < (uint64_t{1} << 48) &&
                            c.wptr_shadow_address < (uint64_t{1} << 48);
  if (legacy_rb_cntl(c.ring_bytes, &cntl) != CpStatus::kOk || !addresses_ok || c.hw_contexts == 0 || c.hw_contexts > 8 ||
      dword > (reg::kCpRbDoorbellRangeLower_DoorbellRangeLower.mask() >> 2)) [[unlikely]] {
    return CpStatus::kBadConfig;
  }
  mmio.write(reg::kCpRbWptrDelay, 0);                                                          // 1
  mmio.write(reg::kCpRbVmid, 0);
  {
    GrbmBanks::Selection selection(banks, kMeGfx, 0, 0, 0);                                    // 2
    mmio.write(reg::kCpRb0Cntl, cntl);                                                         // 3
    mmio.write(reg::kCpRb0Wptr, 0);                                                            // 4
    mmio.write(reg::kCpRb0WptrHi, 0);
    mmio.write(reg::kCpRb0RptrAddr, lo32(c.rptr_address) & ~3u);
    mmio.write(reg::kCpRb0RptrAddrHi, reg::kCpRb0RptrAddrHi_RbRptrAddrHi.place(hi32(c.rptr_address)));
    mmio.write(reg::kCpRbWptrPollAddrLo, lo32(c.wptr_shadow_address) & ~3u);
    mmio.write(reg::kCpRbWptrPollAddrHi, reg::kCpRbWptrPollAddrHi_RbWptrPollAddrHi.place(hi32(c.wptr_shadow_address)));
    mmio.delay_us(kLegacyRingCntlDelayUs);                                                     // 5
    mmio.write(reg::kCpRb0Cntl, cntl);
    const uint64_t base = c.ring_address >> 8;                                                 // 6
    mmio.write(reg::kCpRb0Base, lo32(base));
    mmio.write(reg::kCpRb0BaseHi, reg::kCpRb0BaseHi_RbBaseHi.place(hi32(base)));
    mmio.write(reg::kCpRbActive, reg::kCpRbActive_Active.mask());                              // 7
    if (c.doorbell) {                                                                          // 8
      (void)mmio.update(reg::kCpRbDoorbellControl,
                        reg::kCpRbDoorbellControl_DoorbellOffset.mask() | reg::kCpRbDoorbellControl_DoorbellEn.mask(),
                        reg::kCpRbDoorbellControl_DoorbellOffset.place(static_cast<uint32_t>(dword)) |
                            reg::kCpRbDoorbellControl_DoorbellEn.mask());
    } else {
      (void)mmio.write_field(reg::kCpRbDoorbellControl, reg::kCpRbDoorbellControl_DoorbellEn, 0);
    }
    (void)mmio.write_field(reg::kCpRbDoorbellRangeLower, reg::kCpRbDoorbellRangeLower_DoorbellRangeLower, static_cast<uint32_t>(dword));
    mmio.write(reg::kCpRbDoorbellRangeUpper, reg::kCpRbDoorbellRangeUpper_DoorbellRangeUpper.mask());
  }
  program_cp_constants(mmio, c.hw_contexts);                                                   // 9
  return gfx_unhalt(mmio) ? CpStatus::kOk : CpStatus::kTimeout;
}

// --- 7.4 MES pipes -----------------------------------------------------------------------------------------------------------------------
namespace {

constexpr uint32_t mes_reset_bit(uint32_t pipe) {
  return pipe == 0 ? reg::kCpMesCntl_MesPipe0Reset.mask() : reg::kCpMesCntl_MesPipe1Reset.mask();
}

// The two start registers of the selected pipe.
void write_mes_start(AmdNavi4xMmio& mmio, uint64_t start) {
  const uint64_t words = start >> 2;
  mmio.write(reg::kCpMesPrgrmCntrStart, lo32(words));
  mmio.write(reg::kCpMesPrgrmCntrStartHi, reg::kCpMesPrgrmCntrStartHi_IpStart.place(hi32(words)));
}

}  // namespace

void mes_disable(AmdNavi4xMmio& mmio) {
  mmio.write(reg::kCpMesCntl, reg::kCpMesCntl_MesInvalidateIcache.mask() | reg::kCpMesCntl_MesPipe0Reset.mask() |
                                  reg::kCpMesCntl_MesPipe1Reset.mask() | reg::kCpMesCntl_MesHalt.mask());
}

bool mes_program_start(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, uint64_t start) {
  if (pipe >= kMesPipes) [[unlikely]] return false;
  GrbmBanks::Selection selection(banks, kMeMes, pipe, 0, 0);
  write_mes_start(mmio, start);
  return true;
}

bool mes_enable(AmdNavi4xMmio& mmio, GrbmBanks& banks, const MesEnableConfig& c) {
  if (c.pipes == 0 || c.pipes > kMesPipes) [[unlikely]] return false;
  for (uint32_t pipe = 0; pipe < c.pipes; ++pipe) {
    GrbmBanks::Selection selection(banks, kMeMes, pipe, 0, 0);
    if (c.event_log) {
      mmio.write(reg::kCpMesMscratchLo, lo32(c.scratch[pipe]));
      mmio.write(reg::kCpMesMscratchHi, hi32(c.scratch[pipe]));
    }
    (void)mmio.update(reg::kCpMesCntl, mes_reset_bit(pipe), mes_reset_bit(pipe));
    if (c.write_start) write_mes_start(mmio, c.start[pipe]);
    const uint32_t active = reg::kCpMesCntl_MesPipe0Active.mask() | (pipe == 1 ? reg::kCpMesCntl_MesPipe1Active.mask() : 0u);
    mmio.write(reg::kCpMesCntl, active);
  }
  mmio.delay_us(c.unified ? kMesUnifiedEnableWaitUs : kMesEnableWaitUs);
  return true;
}

bool mes_program_hqd(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe, ArrayView<const uint32_t> q) {
  if (q.size() < mqd_compute::kDwords || pipe >= kMesPipes) [[unlikely]] return false;
  namespace m = mqd_compute;
  GrbmBanks::Selection selection(banks, kMeMes, pipe, 0, 0);
  (void)mmio.write_field(reg::kCpHqdVmid, reg::kCpHqdVmid_Vmid, 0);
  (void)mmio.write_field(reg::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellEn, 0);
  mmio.write(reg::kCpMqdBaseAddr, at(q, m::kCpMqdBaseAddrLo));
  mmio.write(reg::kCpMqdBaseAddrHi, at(q, m::kCpMqdBaseAddrHi));
  mmio.write(reg::kCpMqdControl, 0);
  mmio.write(reg::kCpHqdPqBase, at(q, m::kCpHqdPqBaseLo));
  mmio.write(reg::kCpHqdPqBaseHi, at(q, m::kCpHqdPqBaseHi));
  mmio.write(reg::kCpHqdPqRptrReportAddr, at(q, m::kCpHqdPqRptrReportAddrLo));
  mmio.write(reg::kCpHqdPqRptrReportAddrHi, at(q, m::kCpHqdPqRptrReportAddrHi));
  mmio.write(reg::kCpHqdPqControl, at(q, m::kCpHqdPqControl));
  mmio.write(reg::kCpHqdPqWptrPollAddr, at(q, m::kCpHqdPqWptrPollAddrLo));
  mmio.write(reg::kCpHqdPqWptrPollAddrHi, at(q, m::kCpHqdPqWptrPollAddrHi));
  mmio.write(reg::kCpHqdPqDoorbellControl, at(q, m::kCpHqdPqDoorbellControl));
  mmio.write(reg::kCpHqdPersistentState, at(q, m::kCpHqdPersistentState));
  mmio.write(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask());
  return true;
}

uint32_t mes_version_word(AmdNavi4xMmio& mmio, GrbmBanks& banks, uint32_t pipe) {
  GrbmBanks::Selection selection(banks, kMeMes, pipe < kMesPipes ? pipe : 0, 0, 0);
  return mmio.read(reg::kCpMesGp3Lo);
}

void mes_set_unmapped_doorbell(AmdNavi4xMmio& mmio) {
  (void)mmio.update(reg::kCpUnmappedDoorbell, reg::kCpUnmappedDoorbell_ProcLsb.mask() | reg::kCpUnmappedDoorbell_Enable.mask(),
                    reg::kCpUnmappedDoorbell_ProcLsb.place(kMesUnmappedDoorbellProcLsb) | reg::kCpUnmappedDoorbell_Enable.mask());
}

bool mes_program_aggregated_doorbells(AmdNavi4xMmio& mmio, GrbmBanks& banks, const uint32_t (&doorbells)[5]) {
  static constexpr reg::Reg kControls[5] = {reg::kCpMesDoorbellControl1, reg::kCpMesDoorbellControl2, reg::kCpMesDoorbellControl3,
                                            reg::kCpMesDoorbellControl4, reg::kCpMesDoorbellControl5};
  constexpr reg::Field kOffset = reg::kCpMesDoorbellControl1_DoorbellOffset;
  for (const uint32_t d : doorbells) {
    if (d > (kOffset.mask() >> kOffset.shift)) [[unlikely]] return false;
  }
  GrbmBanks::Selection selection(banks, kMeMes, kMesPipeScheduler, 0, 0);
  for (uint32_t level = 0; level < 5; ++level) {
    mmio.write(kControls[level], kOffset.place(doorbells[level]) | reg::kCpMesDoorbellControl1_DoorbellEn.mask());
  }
  mmio.write(reg::kCpHqdGfxControl, reg::kCpHqdGfxControl_DbUpdatedMsgEn.mask());
  return true;
}

bool mes_stop_scheduler_queue(AmdNavi4xMmio& mmio, GrbmBanks& banks) {
  GrbmBanks::Selection selection(banks, kMeMes, kMesPipeScheduler, 0, 0);
  bool dequeued = true;
  if ((mmio.read(reg::kCpHqdActive) & reg::kCpHqdActive_Active.mask()) != 0) {
    mmio.write(reg::kCpHqdDequeueRequest, 1);
    dequeued = mmio.poll(reg::kCpHqdActive, reg::kCpHqdActive_Active.mask(), 0);
  }
  mmio.write(reg::kCpHqdPqDoorbellControl, reg::kCpHqdPqDoorbellControl_DoorbellHit.mask());
  mmio.write(reg::kCpHqdPqDoorbellControl, 0);
  mmio.write(reg::kCpHqdPqWptrLo, 0);
  mmio.write(reg::kCpHqdPqWptrHi, 0);
  mmio.write(reg::kCpHqdPqRptr, 0);
  return dequeued;
}

// --- kernel rings ---------------------------------------------------------------------------------------------------------------------------

CpStatus AmdNavi4xCpRing::initialize(uint32_t dwords, bool mes_frames) {
  kernel::ScopedMutex guard(lock_);
  if (!context_.valid()) [[unlikely]] return CpStatus::kBadConfig;
  if (ring_) [[unlikely]] return CpStatus::kNotReady;
  mes_frames_ = mes_frames;
  // One empty word separates full from empty, so a PM4 ring holds at least one 256-dword submission only from 512 dwords, and a MES
  // ring one command (a frame and its fence frame, 128 dwords) from 256.
  const uint32_t minimum = pm4() ? 2 * kPm4AlignDwords : 256;
  if (!power_of_two(dwords) || dwords < minimum || dwords > (1u << 20)) [[unlikely]] return CpStatus::kBadConfig;
  dwords_ = dwords;
  const CpStatus allocated = memory_.allocate(ring_bytes() + kAuxBytes);
  if (allocated != CpStatus::kOk) [[unlikely]] return allocated;

  amd_core::RingConfig config;
  switch (kind_) {
    case CpRingKind::kGfx: config.type = amd_core::RingType::kGfx; break;
    case CpRingKind::kCompute: config.type = amd_core::RingType::kCompute; break;
    case CpRingKind::kKiq: config.type = amd_core::RingType::kKiq; break;
    case CpRingKind::kMes: config.type = mes_frames ? amd_core::RingType::kMes : amd_core::RingType::kKiq; break;
  }
  config.align_words = pm4() ? kPm4AlignDwords : kMesAlignDwords;
  config.wptr_64 = true;
  config.use_doorbell = true;
  config.doorbell_slot = doorbell_dword();
  config.doorbell_64 = true;
  ring_ = UniquePointer<amd_core::AmdCoreRing>::make(*context_.allocator, config, memory_.words(0, dwords), memory_.gpu_address(),
                                                     *context_.writeback, *context_.core, context_.doorbells);
  if (!ring_) [[unlikely]] {
    memory_.release();
    return CpStatus::kNoMemory;
  }
  const amd_core::RingError error = ring_->init();
  if (error != amd_core::RingError::kNone) [[unlikely]] {
    ring_ = UniquePointer<amd_core::AmdCoreRing>();
    memory_.release();
    return error == amd_core::RingError::kNoWriteback ? CpStatus::kNoMemory : CpStatus::kBadConfig;
  }
  fences_ = UniquePointer<amd_core::AmdCoreFences>::make(*context_.allocator, *context_.writeback, ring_->fence_slot(),
                                                         amd_core::ring_defaults(config.type).hw_submissions, context_.mmio->time());
  if (!fences_ || !fences_->valid()) [[unlikely]] {
    fences_ = UniquePointer<amd_core::AmdCoreFences>();
    ring_ = UniquePointer<amd_core::AmdCoreRing>();
    memory_.release();
    return CpStatus::kNoMemory;
  }
  memory_.clean(0, memory_.bytes());
  return CpStatus::kOk;
}

void AmdNavi4xCpRing::shutdown() {
  kernel::ScopedMutex guard(lock_);
  fences_ = UniquePointer<amd_core::AmdCoreFences>();
  ring_ = UniquePointer<amd_core::AmdCoreRing>();   // gives the write-back slots back
  memory_.release();
  dwords_ = 0;
  saved_ = false;
}

ArrayView<uint32_t> AmdNavi4xCpRing::ring_words() const { return memory_.words(0, dwords_); }

ByteView AmdNavi4xCpRing::aux() const {
  if (!memory_.valid()) return ByteView();
  return memory_.view().subview(ring_bytes(), kAuxBytes);
}

ArrayView<const uint32_t> AmdNavi4xCpRing::descriptor() const {
  const ArrayView<uint32_t> words = memory_.words(ring_bytes() + kMqdOffset, mqd_compute::kDwords);
  return ArrayView<const uint32_t>(words.data(), words.size());
}

CpStatus AmdNavi4xCpRing::reserve(uint32_t max_words, uint32_t* start, uint32_t* room) {
  if (!ring_ || !ring_->ready()) [[unlikely]] return CpStatus::kNotReady;
  if (!pm4()) [[unlikely]] return CpStatus::kUnsupported;
  if (max_words == 0 || max_words > dwords_ / 2) [[unlikely]] return CpStatus::kBadConfig;
  // amd_core's ring reserves the words and the padding after them; every commit ends on the granule, so `start` is on it too.
  if (ring_->begin(max_words, start) != amd_core::RingError::kNone) [[unlikely]] return CpStatus::kFull;
  *room = (max_words + kPm4AlignDwords - 1) & ~(kPm4AlignDwords - 1);
  return CpStatus::kOk;
}

CpStatus AmdNavi4xCpRing::finish(amd_core::AmdCorePm4Writer& writer, uint32_t start, uint32_t max_words) {
  const uint32_t written = writer.written();
  if (!writer.ok() || written > max_words) [[unlikely]] {
    ring_->undo();
    return CpStatus::kBadConfig;
  }
  // The padding as one-word NOPs, the same words amd_core's commit() writes, so the cleaned memory is what the engine reads.
  const uint32_t padding = (kPm4AlignDwords - (writer.position() & (kPm4AlignDwords - 1))) & (kPm4AlignDwords - 1);
  writer.pad(padding);
  const uint32_t total = writer.written();
  const uint32_t first = dwords_ - start < total ? dwords_ - start : total;
  memory_.clean(uint64_t{start} * 4, uint64_t{first} * 4);
  if (first < total) memory_.clean(0, uint64_t{total - first} * 4);
  ring_->commit(written);
  return CpStatus::kOk;
}

CpStatus AmdNavi4xCpRing::emit_fence(bool interrupt, uint64_t* sequence) {
  return submit_fenced(0, interrupt, sequence, [](amd_core::AmdCorePm4Writer&) {});
}

CpStatus AmdNavi4xCpRing::wait(uint64_t sequence, uint64_t timeout_us) {
  if (!fences_) [[unlikely]] return CpStatus::kNotReady;
  switch (fences_->wait(sequence, timeout_us, kPollIntervalUs)) {
    case driver::FenceStatus::Done: return CpStatus::kOk;
    case driver::FenceStatus::Failed: return CpStatus::kFailed;
    default: return CpStatus::kTimeout;
  }
}

uint32_t AmdNavi4xCpRing::load_slot() const {
  memory_.invalidate(ring_bytes() + kTestSlotOffset, 4);
  const ArrayView<uint32_t> slot = memory_.words(ring_bytes() + kTestSlotOffset, 1);
  return __atomic_load_n(&slot[0], __ATOMIC_ACQUIRE);
}

void AmdNavi4xCpRing::store_slot(uint32_t value) {
  const ArrayView<uint32_t> slot = memory_.words(ring_bytes() + kTestSlotOffset, 1);
  __atomic_store_n(&slot[0], value, __ATOMIC_RELEASE);
  memory_.clean(ring_bytes() + kTestSlotOffset, 4);
}

CpStatus AmdNavi4xCpRing::ring_test() {
  if (!ring_) [[unlikely]] return CpStatus::kNotReady;
  if (!pm4()) [[unlikely]] return CpStatus::kUnsupported;
  AmdNavi4xMmio& mmio = *context_.mmio;
  const uint32_t scratch = mmio.word(reg::kScratchReg0);
  mmio.write(reg::kScratchReg0, kRingTestSeed);
  const bool kiq = kind_ == CpRingKind::kKiq || kind_ == CpRingKind::kMes;
  const CpStatus status = submit(8, [&](amd_core::AmdCorePm4Writer& w) {
    if (kiq) {
      w.write_register(scratch, kRingTestValue, amd_core::CpEngine::kMe, false, true);
    } else {
      w.set_register(amd_core::pm4::RegisterSpace::kUconfig, scratch, kRingTestValue);
    }
  });
  if (status != CpStatus::kOk) [[unlikely]] return status;
  if (!mmio.poll(reg::kScratchReg0, 0xFFFFFFFFu, kRingTestValue)) [[unlikely]] {
    ring_->set_ready(false);
    return CpStatus::kTimeout;
  }
  return CpStatus::kOk;
}

CpStatus AmdNavi4xCpRing::ib_test() {
  if (!ring_) [[unlikely]] return CpStatus::kNotReady;
  if (kind_ != CpRingKind::kGfx && kind_ != CpRingKind::kCompute) [[unlikely]] return CpStatus::kUnsupported;
  store_slot(kRingTestSeed);
  const uint64_t slot = aux_gpu(kTestSlotOffset), ib_address = aux_gpu(kIbOffset);
  const uint32_t value[1] = {kRingTestValue};
  amd_core::AmdCorePm4Writer ib(memory_.words(ring_bytes() + kIbOffset, kIbDwords), amd_core::CpGeneration::kGfx12);
  ib.write_memory(slot, ArrayView<const uint32_t>(value, 1));
  ib.nop(kIbDwords - ib.written());
  if (!ib.ok() || ib.written() != kIbDwords) [[unlikely]] return CpStatus::kBadConfig;
  memory_.clean(ring_bytes() + kIbOffset, uint64_t{kIbDwords} * 4);
  amd_core::IbOptions options;
  options.compute = kind_ == CpRingKind::kCompute;
  uint64_t sequence = 0;
  const CpStatus status = submit_fenced(4, false, &sequence, [&](amd_core::AmdCorePm4Writer& w) {
    w.indirect_buffer(ib_address, kIbDwords, options);
  });
  if (status != CpStatus::kOk) [[unlikely]] return status;
  const CpStatus waited = wait(sequence);
  if (waited != CpStatus::kOk) [[unlikely]] return waited;
  return load_slot() == kRingTestValue ? CpStatus::kOk : CpStatus::kTimeout;
}

CpStatus AmdNavi4xCpRing::build_descriptor(uint32_t doorbell_control_default, uint32_t mes_quantum_default) {
  if (!ring_) [[unlikely]] return CpStatus::kNotReady;
  const ArrayView<uint32_t> out = memory_.words(ring_bytes() + kMqdOffset, mqd_compute::kDwords);
  MqdStatus status = MqdStatus::kOk;
  if (kind_ == CpRingKind::kGfx) {
    GfxQueueConfig c;
    c.mqd_address = mqd_address();
    c.ring_address = gpu_address();
    c.ring_bytes = static_cast<uint32_t>(ring_bytes());
    c.rptr_report_address = rptr_address();
    c.wptr_poll_address = wptr_address();
    c.doorbell_index = doorbell_dword();
    status = build_gfx_mqd(c, out);
  } else {
    ComputeQueueConfig c;
    c.kind = kind_ == CpRingKind::kCompute ? ComputeQueueKind::kKernel
                                           : (kind_ == CpRingKind::kKiq ? ComputeQueueKind::kKiq : ComputeQueueKind::kMes);
    c.mqd_address = mqd_address();
    c.ring_address = gpu_address();
    c.ring_bytes = static_cast<uint32_t>(ring_bytes());
    c.eop_address = eop_address();
    c.rptr_report_address = rptr_address();
    c.wptr_poll_address = wptr_address();
    c.doorbell = true;
    c.doorbell_index = doorbell_dword();
    c.doorbell_control_default = doorbell_control_default;
    c.mes_quantum_default = mes_quantum_default;
    status = build_compute_mqd(c, out);
  }
  if (status != MqdStatus::kOk) [[unlikely]] return CpStatus::kBadConfig;
  memory_.clean(ring_bytes() + kMqdOffset, uint64_t{mqd_compute::kDwords} * 4);
  if (!ArrayView<uint32_t>(saved_descriptor_).copy_from(ArrayView<const uint32_t>(out.data(), out.size()))) [[unlikely]] {
    return CpStatus::kBadConfig;
  }
  saved_ = true;
  return CpStatus::kOk;
}

void AmdNavi4xCpRing::force_completion() {
  kernel::ScopedMutex guard(lock_);
  if (!ring_ || !fences_) [[unlikely]] return;
  force_completion_locked();
}

void AmdNavi4xCpRing::force_completion_locked() {
  fences_->force_completion();
  // The slot holds the low 32 bits of the sequence (the RELEASE_MEM of every fence writes 32 bits).
  context_.writeback->write(ring_->fence_slot(), static_cast<uint32_t>(fences_->last_emitted()));
}

CpStatus AmdNavi4xCpRing::restore_after_reset() {
  kernel::ScopedMutex guard(lock_);
  if (!ring_ || !fences_ || !saved_) [[unlikely]] return CpStatus::kNotReady;
  // The jobs on the ring died with the queue: their waiters are released (amd_core marks them failed), and the fence memory says so.
  force_completion_locked();
  const uint64_t wptr = ring_->write_pointer();
  const uint32_t position = ring_->position();
  ring_->words().fill(0u);
  const ArrayView<uint32_t> out = memory_.words(ring_bytes() + kMqdOffset, mqd_compute::kDwords);
  if (!out.copy_from(ArrayView<const uint32_t>(saved_descriptor_))) [[unlikely]] return CpStatus::kBadConfig;
  const uint32_t lo = static_cast<uint32_t>(wptr), hi = static_cast<uint32_t>(wptr >> 32);
  if (kind_ == CpRingKind::kGfx) {
    out[mqd_gfx::kCpGfxHqdRptr] = position;
    out[mqd_gfx::kCpGfxHqdWptr] = lo;
    out[mqd_gfx::kCpGfxHqdWptrHi] = hi;
  } else {
    out[mqd_compute::kCpHqdPqRptr] = position;
    out[mqd_compute::kCpHqdPqWptrLo] = lo;
    out[mqd_compute::kCpHqdPqWptrHi] = hi;
  }
  context_.writeback->write(ring_->rptr_slot(), position);
  context_.writeback->write64(ring_->wptr_slot(), wptr);
  memory_.clean(0, memory_.bytes());
  ring_->set_ready(true);
  return CpStatus::kOk;
}

// --- 7.4 / 10.4 MES --------------------------------------------------------------------------------------------------------------------------

CpStatus AmdNavi4xMes::from(amd_core::MesStatus status) {
  switch (status) {
    case amd_core::MesStatus::kOk: return CpStatus::kOk;
    case amd_core::MesStatus::kFailed: return CpStatus::kFailed;
    case amd_core::MesStatus::kTimeout: return CpStatus::kTimeout;
    case amd_core::MesStatus::kBusy:
    case amd_core::MesStatus::kNoRoom: return CpStatus::kFull;
    case amd_core::MesStatus::kNoWriteback: return CpStatus::kNoMemory;
    case amd_core::MesStatus::kBadRequest: return CpStatus::kBadConfig;
    case amd_core::MesStatus::kUnsupported: return CpStatus::kUnsupported;
    case amd_core::MesStatus::kNotReady: return CpStatus::kNotReady;
  }
  return CpStatus::kFailed;
}

CpStatus AmdNavi4xMes::from(amd_core::KiqStatus status) {
  switch (status) {
    case amd_core::KiqStatus::kOk: return CpStatus::kOk;
    case amd_core::KiqStatus::kBusy:
    case amd_core::KiqStatus::kNoRoom: return CpStatus::kFull;
    case amd_core::KiqStatus::kTimeout: return CpStatus::kTimeout;
    case amd_core::KiqStatus::kNoWriteback: return CpStatus::kNoMemory;
    case amd_core::KiqStatus::kBadRequest: return CpStatus::kBadConfig;
    case amd_core::KiqStatus::kNotReady: return CpStatus::kNotReady;
  }
  return CpStatus::kFailed;
}

CpStatus AmdNavi4xMes::fail(const char* step, CpStatus status) {
  stop();
  failed_step_ = step;
  return status;
}

amd_core::MesHwResources AmdNavi4xMes::resources(uint32_t pipe) const {
  amd_core::MesHwResources r;
  if (pipe == kMesPipeScheduler) {
    const uint32_t user_vmids = 0xFFFFu & ~((1u << config_.first_compute_vmid) - 1u);
    r.vmid_mask_gfxhub = r.vmid_mask_mmhub = user_vmids;
    const uint32_t compute = amd_core::mes_hqd_mask(kGcLimits.mec_queues_per_pipe, config_.kernel_compute_rings, kGcLimits.mec_pipes)
                                 .value_or(0);
    for (uint32_t i = 0; i < kGcLimits.mec_pipes; ++i) r.compute_hqd_mask[i] = compute;
    r.gfx_hqd_mask[0] = amd_core::mes_hqd_mask(kGcLimits.gfx_queues_per_pipe, kGcLimits.kernel_gfx_rings, kGcLimits.gfx_pipes_used)
                            .value_or(0);
    r.sdma_hqd_mask[0] = r.sdma_hqd_mask[1] = amd_core::kMesSdmaHqdMask;
    for (uint32_t i = 0; i < 5; ++i) r.aggregated_doorbells[i] = config_.aggregated_doorbells[i];
    r.paging_vmid = 0;
  }
  r.scheduler_context_address = page_address(pipe, kSchedulerContextPage);
  r.query_status_fence_address = page_address(pipe, kQueryFencePage);
  const SegmentBases& bases = context_.mmio->bases();
  auto copy = [&](reg::Block block, uint32_t (&out)[8]) {
    const uint32_t count = bases.count[static_cast<uint32_t>(block)];
    for (uint32_t i = 0; i < 5 && i < count; ++i) out[i] = bases.base[static_cast<uint32_t>(block)][i];
  };
  copy(reg::Block::kGc, r.gc_base);
  copy(reg::Block::kMmhub, r.mmhub_base);
  copy(reg::Block::kOsssys, r.osssys_base);
  r.disable_reset = r.disable_mes_log = r.use_different_vmid_compute = r.enable_reg_active_poll = true;
  r.enable_level_process_quantum_check = true;
  r.unmapped_doorbell_handling = 2;
  r.oversubscription_timer = amd_core::mes_oversubscription_timer(amd_core::MesGeneration::kMes12, config_.sriov,
                                                                  amd_core::decode_mes_version(versions_[pipe]).scheduler);
  r.limit_single_process = config_.limit_single_process;
  return r;
}

CpStatus AmdNavi4xMes::build_pipe_descriptor(AmdNavi4xCpRing& ring, uint32_t pipe) {
  uint32_t doorbell_default = 0, quantum_default = 0;
  {
    GrbmBanks::Selection selection(banks_, kMeMes, pipe, 0, 0);
    doorbell_default = context_.mmio->read(reg::kCpHqdPqDoorbellControl);
    quantum_default = context_.mmio->read(reg::kCpHqdQuantum);
  }
  return ring.build_descriptor(doorbell_default, quantum_default);
}

CpStatus AmdNavi4xMes::start(const MesStartConfig& config) {
  if (running_ || enabled_) [[unlikely]] return CpStatus::kNotReady;
  if (!context_.valid() || config.first_compute_vmid == 0 || config.first_compute_vmid > 15) [[unlikely]] return CpStatus::kBadConfig;
  config_ = config;
  failed_step_ = nullptr;
  AmdNavi4xMmio& mmio = *context_.mmio;

  // KIQ pipe, step 1; step 2 with MES disabled.
  set_kiq(mmio, kMeMes, kMesPipeKiq, 0);
  mes_disable(mmio);
  enabled_ = true;
  if (config.program_start) {
    for (uint32_t pipe = 0; pipe < kMesPipes; ++pipe) (void)mes_program_start(mmio, banks_, pipe, config.start[pipe]);
  }
  // The rings (requested size 1024 through the generic size rule), their pages and the per-pipe pages.
  const Optional<uint32_t> dwords =
      amd_core::ring_size_words(kMesRingRequestDwords, amd_core::ring_defaults(amd_core::RingType::kMes).hw_submissions);
  if (!dwords) [[unlikely]] return fail("ring size", CpStatus::kBadConfig);
  CpStatus status = kiq_.initialize(dwords.value(), config.unified);
  if (status == CpStatus::kOk) status = scheduler_.initialize(dwords.value(), true);
  if (status == CpStatus::kOk) status = pages_.allocate(kMesPipes * kPagesPerPipe * kGpuPageBytes);
  if (status != CpStatus::kOk) [[unlikely]] return fail("MES rings", status);

  // Step 3: enable both pipes.
  MesEnableConfig enable;
  enable.pipes = kMesPipes;
  enable.unified = config.unified;
  enable.write_start = config.program_start;
  enable.start[0] = config.start[0];
  enable.start[1] = config.start[1];
  (void)mes_enable(mmio, banks_, enable);

  // Step 4: the KIQ pipe's descriptor written into its queue registers.
  status = build_pipe_descriptor(kiq_, kMesPipeKiq);
  if (status != CpStatus::kOk) [[unlikely]] return fail("KIQ descriptor", status);
  (void)mes_program_hqd(mmio, banks_, kMesPipeKiq, kiq_.descriptor());
  // Step 5: both version words.
  for (uint32_t pipe = 0; pipe < kMesPipes; ++pipe) versions_[pipe] = mes_version_word(mmio, banks_, pipe);

  amd_core::AmdCoreMes::Config mes;
  mes.generation = amd_core::MesGeneration::kMes12;
  mes.sriov = config.sriov;
  mes.emulation = config.emulation;
  if (config.unified) {
    // Step 6: SET_HW_RSRC and SET_HW_RSRC_1 on the KIQ pipe.
    mes.version_word = versions_[kMesPipeKiq];
    kiq_mes_ = UniquePointer<amd_core::AmdCoreMes>::make(*context_.allocator, *kiq_.ring(), *kiq_.fences(), mes);
    if (!kiq_mes_) [[unlikely]] return fail("KIQ pipe", CpStatus::kNoMemory);
    status = from(kiq_mes_->set_hw_resources(resources(kMesPipeKiq)));
    if (status != CpStatus::kOk) [[unlikely]] return fail("KIQ SET_HW_RSRC", status);
    amd_core::MesHwResources1 r1;
    r1.resource_page = page_address(kMesPipeKiq, kResourcePage);
    r1.kiq_pipe = true;
    r1.kiq_firmware_version = amd_core::decode_mes_version(versions_[kMesPipeKiq]).scheduler;
    status = from(kiq_mes_->set_hw_resources_1(r1));
    if (status != CpStatus::kOk) [[unlikely]] return fail("KIQ SET_HW_RSRC_1", status);
  } else {
    kiq_pm4_ = UniquePointer<amd_core::AmdCoreKiq>::make(*context_.allocator, *kiq_.ring(), *kiq_.fences(),
                                                         amd_core::CpGeneration::kGfx12, mmio.time());
    if (!kiq_pm4_) [[unlikely]] return fail("KIQ pipe", CpStatus::kNoMemory);
  }

  // Scheduler pipe, step 1: the unmapped doorbell; step 2: its descriptor mapped through the KIQ pipe.
  mes_set_unmapped_doorbell(mmio);
  status = build_pipe_descriptor(scheduler_, kMesPipeScheduler);
  if (status != CpStatus::kOk) [[unlikely]] return fail("scheduler descriptor", status);
  if (config.unified) {
    amd_core::MesLegacyQueue queue;
    queue.pipe = kMesPipeScheduler;
    queue.queue = 0;
    queue.doorbell_offset = scheduler_.doorbell_dword();
    queue.mqd_address = scheduler_.mqd_address();
    queue.wptr_address = scheduler_.wptr_address();
    queue.scheduler_queue = true;
    status = from(kiq_mes_->map_legacy_queue(queue));
  } else {
    amd_core::MapQueue queue;
    queue.queue = 0;
    queue.pipe = kMesPipeScheduler;
    queue.me = 2;
    queue.engine = amd_core::KiqEngine::kMes;
    queue.doorbell_slot = scheduler_.doorbell_dword();
    queue.mqd_address = scheduler_.mqd_address();
    queue.wptr_address = scheduler_.wptr_address();
    status = from(kiq_pm4_->map_queue(queue));
  }
  if (status != CpStatus::kOk) [[unlikely]] return fail("map the scheduler queue", status);

  // Step 3: SET_HW_RSRC, and SET_HW_RSRC_1 from scheduler version 0x4B.
  mes.version_word = versions_[kMesPipeScheduler];
  scheduler_mes_ = UniquePointer<amd_core::AmdCoreMes>::make(*context_.allocator, *scheduler_.ring(), *scheduler_.fences(), mes);
  if (!scheduler_mes_) [[unlikely]] return fail("scheduler pipe", CpStatus::kNoMemory);
  status = from(scheduler_mes_->set_hw_resources(resources(kMesPipeScheduler)));
  if (status != CpStatus::kOk) [[unlikely]] return fail("SET_HW_RSRC", status);
  if (amd_core::mes_sends_hw_resources_1(amd_core::MesGeneration::kMes12, amd_core::MesPipe::kScheduler,
                                         amd_core::decode_mes_version(versions_[kMesPipeScheduler]).scheduler, config.unified)) {
    amd_core::MesHwResources1 r1;
    r1.resource_page = page_address(kMesPipeScheduler, kResourcePage);
    status = from(scheduler_mes_->set_hw_resources_1(r1));
    if (status != CpStatus::kOk) [[unlikely]] return fail("SET_HW_RSRC_1", status);
  }
  // Step 4: the aggregated doorbells; step 5: liveness.
  if (!mes_program_aggregated_doorbells(mmio, banks_, config.aggregated_doorbells)) [[unlikely]] {
    return fail("aggregated doorbells", CpStatus::kBadConfig);
  }
  status = from(scheduler_mes_->query_status());
  if (status != CpStatus::kOk) [[unlikely]] return fail("QUERY_SCHEDULER_STATUS", status);
  running_ = true;
  return CpStatus::kOk;
}

void AmdNavi4xMes::stop() {
  if (enabled_) {
    if (!config_.unified) (void)mes_stop_scheduler_queue(*context_.mmio, banks_);
    mes_disable(*context_.mmio);
  }
  scheduler_mes_ = UniquePointer<amd_core::AmdCoreMes>();
  kiq_mes_ = UniquePointer<amd_core::AmdCoreMes>();
  kiq_pm4_ = UniquePointer<amd_core::AmdCoreKiq>();
  kiq_.shutdown();
  scheduler_.shutdown();
  pages_.release();
  versions_[0] = versions_[1] = 0;
  running_ = enabled_ = false;
}

CpStatus AmdNavi4xMes::map_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue) {
  if (!running_) [[unlikely]] return CpStatus::kNotReady;
  if (ring.kind() != CpRingKind::kGfx && ring.kind() != CpRingKind::kCompute) [[unlikely]] return CpStatus::kUnsupported;
  if (!ring.initialized()) [[unlikely]] return CpStatus::kNotReady;
  const bool gfx = ring.kind() == CpRingKind::kGfx;
  if (config_.unified) {
    amd_core::MesLegacyQueue q;
    q.pipe = pipe;
    q.queue = queue;
    q.doorbell_offset = ring.doorbell_dword();
    q.mqd_address = ring.mqd_address();
    q.wptr_address = ring.wptr_address();
    q.type = gfx ? amd_core::MesQueueType::kGfx : amd_core::MesQueueType::kCompute;
    return from(scheduler_mes_->map_legacy_queue(q));
  }
  amd_core::MapQueue q;
  q.queue = queue;
  q.pipe = pipe;
  q.me = gfx ? kMeGfx : kMeMec;
  q.engine = gfx ? amd_core::KiqEngine::kGfx : amd_core::KiqEngine::kCompute;
  q.doorbell_slot = ring.doorbell_dword();
  q.mqd_address = ring.mqd_address();
  q.wptr_address = ring.wptr_address();
  return from(kiq_pm4_->map_queue(q));
}

CpStatus AmdNavi4xMes::unmap_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue) {
  if (!running_) [[unlikely]] return CpStatus::kNotReady;
  if (ring.kind() != CpRingKind::kGfx && ring.kind() != CpRingKind::kCompute) [[unlikely]] return CpStatus::kUnsupported;
  const bool gfx = ring.kind() == CpRingKind::kGfx;
  if (config_.unified) {
    return from(scheduler_mes_->unmap_legacy_queue(pipe, queue, ring.doorbell_dword(),
                                                   gfx ? amd_core::MesQueueType::kGfx : amd_core::MesQueueType::kCompute, false));
  }
  amd_core::UnmapQueue q;
  q.action = amd_core::UnmapAction::kReset;
  q.engine = gfx ? amd_core::KiqEngine::kGfx : amd_core::KiqEngine::kCompute;
  q.doorbell_slot = ring.doorbell_dword();
  return from(kiq_pm4_->unmap_queue(q));
}

CpStatus AmdNavi4xMes::reset_kernel_ring(AmdNavi4xCpRing& ring, uint32_t pipe, uint32_t queue) {
  if (!running_ || !scheduler_mes_) [[unlikely]] return CpStatus::kNotReady;
  if (ring.kind() != CpRingKind::kGfx && ring.kind() != CpRingKind::kCompute) [[unlikely]] return CpStatus::kUnsupported;
  if (!ring.initialized()) [[unlikely]] return CpStatus::kNotReady;
  if (ring.kind() == CpRingKind::kCompute) {
    return from(scheduler_mes_->reset_queue(amd_core::MesQueueType::kCompute, ring.doorbell_dword()));
  }
  amd_core::MesLegacyGfxReset r;
  r.pipe = pipe;
  r.queue = queue;
  r.vmid = 0;   // a kernel ring submits as VMID 0
  r.mqd_address = ring.mqd_address();
  r.doorbell_offset = ring.doorbell_dword();
  r.wptr_address = ring.wptr_address();
  return from(scheduler_mes_->reset_legacy_gfx_queue(r));
}

CpStatus AmdNavi4xMes::query_status() {
  if (!running_) [[unlikely]] return CpStatus::kNotReady;
  return from(scheduler_mes_->query_status());
}

}  // namespace hardware::amd_navi4x
