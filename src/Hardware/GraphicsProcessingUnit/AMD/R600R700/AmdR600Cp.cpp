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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

using amd_radeon::RingIndex;
namespace wb = amd_radeon::writeback;

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
constexpr uint32_t kRbBlkszLog = 9;                // log2(4096 / 8), 10.4 step 2
constexpr uint32_t kMinRingBytes = 4096;
constexpr uint32_t kMaxRingBytes = 8u << 20;
constexpr uint32_t kCpDebugValue = (1u << 27) | (1u << 28);
constexpr uint32_t kMeRelease = 0xFF;
// SURFACE_SYNC of the fence (10.6): TC, VC, SH actions (R7xx: and FULL_CACHE_ENA), the whole range, poll interval 10.
constexpr uint32_t kFenceCoher = r6::kPacket3SurfaceSync_Packet3TcActionEna.mask() | r6::kPacket3SurfaceSync_Packet3VcActionEna.mask() |
                                 r6::kPacket3SurfaceSync_Packet3ShActionEna.mask();
constexpr uint32_t kEventIndexEop = 5;
constexpr uint32_t kDataSel32 = 1, kIntSelOnWrite = 2;
constexpr uint32_t kMemWrite32Bit = 1u << 18;

uint32_t high8(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xFF; }

}  // namespace

// The one place where the write-back page is read as words: the page is 4 KiB aligned (the DMA allocation) and `offset` is a
// multiple of 4 inside it, so the word is aligned and lies inside the mapping; the atomic load makes every call read memory, since
// the chip writes the page behind the compiler's back.
uint32_t AmdR600Writeback::read(uint32_t offset) const {
  if (!enabled() || (offset & 3) != 0 || offset > wb::kPageBytes - 4) [[unlikely]] return 0;
  const uint32_t* word = reinterpret_cast<const uint32_t*>(cpu.data() + offset);
  return __atomic_load_n(word, __ATOMIC_ACQUIRE);
}

// The same alignment and bounds argument as read(); the release store orders the preset before the packet that the chip runs.
bool AmdR600Writeback::write(uint32_t offset, uint32_t value) const {
  if (!enabled() || (offset & 3) != 0 || offset > wb::kPageBytes - 4) [[unlikely]] return false;
  uint32_t* word = reinterpret_cast<uint32_t*>(cpu.data() + offset);
  __atomic_store_n(word, value, __ATOMIC_RELEASE);
  return true;
}

AmdR600EngineBusy read_engine_busy(AmdR600Mmio& mmio) {
  const uint32_t grbm = mmio.read(r6::kGrbmStatus);
  const uint32_t dma = mmio.read(r6::kDmaStatusReg);
  AmdR600EngineBusy busy;
  busy.grbm = (grbm & kGrbmEeBusy) != 0;
  busy.gfx = (grbm & kGrbmGfxBusyMask) != 0 || busy.grbm;
  busy.cp = (grbm & kGrbmCpBusyMask) != 0 || busy.grbm;
  busy.dma = (dma & r6::kDmaStatusReg_DmaIdle.mask()) == 0;
  return busy;
}

const char* cp_status_name(AmdR600CpStatus status) {
  switch (status) {
    case AmdR600CpStatus::Ok: return "ok";
    case AmdR600CpStatus::NotReady: return "ring not set up";
    case AmdR600CpStatus::BadRing: return "ring buffer of a size or address the CP cannot use";
    case AmdR600CpStatus::NoRoom: return "no room on the ring";
  }
  return "unknown";
}

AmdR600CpStatus AmdR600GfxRing::init(ArrayView<uint32_t> words, uint64_t gpu) {
  const uint64_t bytes = words.size() * 4;
  if (bytes < kMinRingBytes || bytes > kMaxRingBytes || (bytes & (bytes - 1)) != 0 || (gpu & 0xFF) != 0 || (gpu >> 40) != 0) [[unlikely]] {
    return AmdR600CpStatus::BadRing;
  }
  if (!ring_.init(words, pm4::kType2, kRingAlignWords)) [[unlikely]] return AmdR600CpStatus::BadRing;
  gpu_ = gpu;
  const uint32_t s = static_cast<uint32_t>(__builtin_ctzll(bytes / 8));
  rb_cntl_ = (kRbBlkszLog << 8) | s | (kBigEndianHost ? r6::kCpRbCntl_BufSwap_32bit : 0);
  if (!writeback_.enabled()) rb_cntl_ |= r6::kCpRbCntl_RbNoUpdate.mask();
  return AmdR600CpStatus::Ok;
}

AmdR600CpStatus AmdR600GfxRing::start() {
  if (!ring_.ready()) [[unlikely]] return AmdR600CpStatus::NotReady;
  mmio_.write(r6::kGrbmSoftReset, r6::kGrbmSoftReset_SoftResetCp.mask());                       // step 1
  mmio_.posting_read(r6::kGrbmSoftReset);
  mmio_.time().delay_us(kCpSoftResetDelayUs);
  mmio_.write(r6::kGrbmSoftReset, 0);
  const uint32_t v = rb_cntl_;                                                                   // step 2 (with step 6's bit)
  mmio_.write(r6::kCpRbCntl, v & ~r6::kCpRbCntl_RbNoUpdate.mask());
  mmio_.write(r6::kCpSemWaitTimer, 0);                                                           // step 3
  mmio_.write(r6::kCpRbWptrDelay, 0);
  mmio_.write(r6::kCpRbCntl, (v & ~r6::kCpRbCntl_RbNoUpdate.mask()) | r6::kCpRbCntl_RbRptrWrEna.mask());   // step 4
  mmio_.write(r6::kCpRbRptrWr, 0);
  mmio_.write(r6::kCpRbWptr, 0);
  const uint64_t rptr_address = writeback_.gpu + wb::kCpRptr;                                    // step 5
  mmio_.write(r6::kCpRbRptrAddr, static_cast<uint32_t>(rptr_address) & 0xFFFFFFFCu);
  mmio_.write(r6::kCpRbRptrAddrHi, high8(rptr_address));
  mmio_.write(r6::kScratchAddr, static_cast<uint32_t>(writeback_.gpu >> 8));                     // step 6
  mmio_.write(r6::kScratchUmsk, writeback_.enabled() ? 0xFF : 0);
  mmio_.time().delay_us(kCpStartDelayUs);                                                        // step 7
  mmio_.write(r6::kCpRbCntl, v);
  mmio_.write(r6::kCpRbBase, static_cast<uint32_t>(gpu_ >> 8));
  mmio_.write(r6::kCpDebug, kCpDebugValue);
  if (!ring_.restart_at(0)) [[unlikely]] return AmdR600CpStatus::NotReady;                       // the CP starts at word 0
  if (ring_.try_allocate(7) != amd_radeon::RingStatus::Ok) [[unlikely]] return AmdR600CpStatus::NoRoom;   // step 8
  const AmdR600Chip& chip = mmio_.chip();
  ring_.write(pm4::type3(pm4::kMeInitialize, 6));
  ring_.write(0x00000001);
  ring_.write(chip.r7xx() ? 0x00000000 : 0x00000003);
  ring_.write(static_cast<uint32_t>(chip.capacity().hw_contexts) - 1);
  ring_.write(r6::kPacket3MeInitialize_Packet3MeInitializeDeviceId.place(1));
  ring_.write(0);
  ring_.write(0);
  ring_.commit(false);
  mmio_.write(r6::kCpMeCntl, kMeRelease);                                                        // step 9
  ring_.lockup_reset(read_rptr(), mmio_.time().now_us());
  started_ = true;
  return AmdR600CpStatus::Ok;
}

void AmdR600GfxRing::halt() {
  const AmdR600Chip& chip = mmio_.chip();
  mmio_.write(r6::kCpMeCntl, r6::kCpMeCntl_CpMeHalt.mask() | (chip.r7xx() ? r6::kCpMeCntl_CpPfpHalt.mask() : 0));
  mmio_.write(r6::kScratchUmsk, 0);
  started_ = false;
}

uint32_t AmdR600GfxRing::read_rptr() {
  const uint32_t rptr = writeback_.enabled() ? writeback_.read(wb::kCpRptr) : mmio_.read(r6::kCpRbRptr);
  return rptr & ring_.mask();
}

void AmdR600GfxRing::write_wptr(uint32_t wptr) {
  mmio_.write(r6::kCpRbWptr, wptr);
  mmio_.posting_read(r6::kCpRbWptr);
}

bool AmdR600GfxRing::locked_up(uint64_t timeout_us) {
  const AmdR600EngineBusy busy = read_engine_busy(mmio_);
  const uint32_t rptr = read_rptr();
  const uint64_t now = mmio_.time().now_us();
  if (!busy.gfx && !busy.cp) {
    ring_.lockup_reset(rptr, now);   // idle engines: not a lockup, whatever the pointer does
    return false;
  }
  return ring_.lockup_check(rptr, now, timeout_us, true);
}

bool AmdR600CpPackets::gfx(RingIndex index) {
  if (index == RingIndex::Gfx) return true;
  __atomic_fetch_add(&misrouted_, 1, __ATOMIC_RELAXED);
  return false;
}

amd_radeon::IAmdRadeonCpPackets* AmdR600CpPackets::uvd(RingIndex index) {
  if (index != RingIndex::Uvd) return nullptr;
  amd_radeon::IAmdRadeonCpPackets* packets = __atomic_load_n(&uvd_, __ATOMIC_ACQUIRE);
  if (packets == nullptr) [[unlikely]] __atomic_fetch_add(&misrouted_, 1, __ATOMIC_RELAXED);
  return packets;
}

bool AmdR600CpPackets::emit_semaphore(amd_radeon::AmdRadeonRing& ring, RingIndex index, uint64_t address, bool wait) {
  if (index == RingIndex::Dma0) return dma_emit_semaphore(ring, address, wait);
  if (index == RingIndex::Uvd) {   // UVD 1.0 has none: false, and the scheduler waits on the CPU
    amd_radeon::IAmdRadeonCpPackets* packets = uvd(index);
    return packets != nullptr && packets->emit_semaphore(ring, index, address, wait);
  }
  if (index != RingIndex::Gfx || (address & 7) != 0) [[unlikely]] return false;   // nothing written: the scheduler waits on the CPU
  ring.write(pm4::type3(pm4::kMemSemaphore, 2));
  ring.write(static_cast<uint32_t>(address));
  ring.write(high8(address) | (wait ? r6::kPacket3MemSemaphore_Packet3SemSelWait | r6::kPacket3MemSemaphore_Packet3SemWaitOnSignal
                                    : r6::kPacket3MemSemaphore_Packet3SemSelSignal));
  return true;
}

void AmdR600CpPackets::emit_vm_flush(amd_radeon::AmdRadeonRing&, RingIndex, uint32_t, uint64_t) {
  __atomic_fetch_add(&misrouted_, 1, __ATOMIC_RELAXED);   // no VM on these chips: reaching here is a wiring error, counted
}

void AmdR600CpPackets::emit_ib(amd_radeon::AmdRadeonRing& ring, RingIndex index, const amd_radeon::IbCall& call) {
  if (index == RingIndex::Dma0) {
    dma_emit_ib(ring, writeback_, call);
    return;
  }
  if (index == RingIndex::Uvd) {
    if (amd_radeon::IAmdRadeonCpPackets* packets = uvd(index)) packets->emit_ib(ring, index, call);
    return;
  }
  if (!gfx(index)) [[unlikely]] return;
  if (writeback_.enabled()) {   // 10.6 step 1, MEM_WRITE form
    const uint64_t slot = writeback_.gpu + wb::next_rptr(0);
    ring.write(pm4::type3(pm4::kMemWrite, 4));
    ring.write(static_cast<uint32_t>(slot) & ~3u);
    ring.write(high8(slot) | kMemWrite32Bit);
    ring.write(ring.wptr() + 2 + kIbWords);   // the pointer after this packet (5 words: this one is the fourth) and the IB call
    ring.write(0);
  } else {                      // SET_CONFIG_REG form
    pm4::set_config_reg(ring, scratch::reg(scratch::kNextRptr), ring.wptr() + 3 + kIbWords);
  }
  ring.write(pm4::type3(pm4::kIndirectBuffer, 3));   // step 2
  ring.write((static_cast<uint32_t>(call.address) & 0xFFFFFFFCu) | (kBigEndianHost ? 2u : 0u));
  ring.write(high8(call.address));
  ring.write(call.words);
}

void AmdR600CpPackets::emit_fence(amd_radeon::AmdRadeonRing& ring, RingIndex index, uint64_t seq) {
  if (index == RingIndex::Dma0) {
    dma_emit_fence(ring, writeback_, seq);
    return;
  }
  if (index == RingIndex::Uvd) {
    if (amd_radeon::IAmdRadeonCpPackets* packets = uvd(index)) packets->emit_fence(ring, index, seq);
    return;
  }
  if (!gfx(index)) [[unlikely]] return;
  ring.write(pm4::type3(pm4::kSurfaceSync, 4));   // step 1
  ring.write(kFenceCoher | (chip_.r7xx() ? r6::kPacket3SurfaceSync_Packet3FullCacheEna.mask() : 0));
  ring.write(0xFFFFFFFFu);
  ring.write(0);
  ring.write(10);
  if (writeback_.enabled()) {                     // step 2
    const uint64_t slot = writeback_.gpu + wb::fence(0);
    ring.write(pm4::type3(pm4::kEventWriteEop, 5));
    ring.write(r6::kPacket3EventWrite_EventType.place(r6::kVgtEventInitiator_CacheFlushAndInvEventTs) | (kEventIndexEop << 8));
    ring.write(static_cast<uint32_t>(slot) & ~3u);
    ring.write(high8(slot) | r6::kPacket3EventWriteEop_DataSel.place(kDataSel32) | r6::kPacket3EventWriteEop_IntSel.place(kIntSelOnWrite));
    ring.write(static_cast<uint32_t>(seq));
    ring.write(0);
    return;
  }
  ring.write(pm4::type3(pm4::kEventWrite, 1));    // step 3
  ring.write(r6::kPacket3EventWrite_EventType.place(r6::kVgtEventInitiator_CacheFlushAndInvEvent));
  pm4::set_config_reg(ring, r6::kWaitUntil, r6::kWaitUntil_Wait_3dIdleBit.mask() | r6::kWaitUntil_Wait_3dIdlecleanBit.mask());
  pm4::set_config_reg(ring, scratch::reg(scratch::kGfxFence), static_cast<uint32_t>(seq));
  ring.write(pm4::type0(r6::kCpIntStatus, 1));
  ring.write(r6::kCpIntStatus_RbIntStat.mask());
}

uint32_t AmdR600ScratchTest::read_scratch() { return mmio_.read(scratch::reg(scratch::kRingTest)); }
void AmdR600ScratchTest::write_scratch(uint32_t value) { mmio_.write(scratch::reg(scratch::kRingTest), value); }
void AmdR600ScratchTest::emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) {
  pm4::set_config_reg(ring, scratch::reg(scratch::kRingTest), value);
}
uint32_t AmdR600ScratchTest::ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) {
  pm4::IbWriter writer(ib);
  pm4::set_config_reg(writer, scratch::reg(scratch::kRingTest), value);
  return writer.ok() ? writer.used() : 0;
}

uint32_t AmdR600GfxFenceSource::read_fence_slot() {
  return writeback_.enabled() ? writeback_.read(wb::fence(0)) : mmio_.read(scratch::reg(scratch::kGfxFence));
}

}  // namespace hardware::amd_r600
