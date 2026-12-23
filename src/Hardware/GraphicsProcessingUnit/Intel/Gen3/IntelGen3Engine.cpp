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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Engine.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint64_t kPage = 4096;

// The one place the status page is read as a dword: the page is a DmaBuffer (page aligned, so every dword offset is 4-byte aligned) that
// lives as long as the engine; the GPU writes it, so the load is atomic (not cached in a register by the compiler).
uint32_t load_status_dword(ByteView page, uint32_t offset) {
  const ByteView word = page.subview(offset, 4);
  driver::dma_invalidate(ConstByteView(word));
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
}

// 6: a full memory barrier before the TAIL write that hands the commands to the hardware.
void full_barrier() {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#if defined(__x86_64__)
  __builtin_ia32_mfence();
#endif
}

}  // namespace

Status IntelGen3Engine::init(ArrayView<uint32_t> ring, uint64_t ring_ggtt, ByteView status, uint64_t status_address, uint64_t tlb_scratch_ggtt) {
  ready_ = false;
  if (status.size() < kPage || (status_address & (kPage - 1)) != 0 || status_address >= k4G) [[unlikely]] return Status::BadArgument;
  if ((driver::dma_bus_address(status.data()) & 3u) != 0) [[unlikely]] return Status::BadArgument;
  if (chip_.tlb_workaround()) {
    if (tlb_scratch_ggtt == 0 || (tlb_scratch_ggtt & (kPage - 1)) != 0 || tlb_scratch_ggtt > k4G - kTlbScratchBytes) [[unlikely]] return Status::BadArgument;
  }
  const Status rs = ring_.init(ring, ring_ggtt, chip_.mem_device(), true);
  if (rs != Status::Ok) [[unlikely]] return rs;
  status_ = status;
  status_address_ = status_address;
  tlb_scratch_ = tlb_scratch_ggtt;
  seqno_ = completed();
  ready_ = true;
  return Status::Ok;
}

Status IntelGen3Engine::stop_ring_registers() {
  // 10.2 start step 1, repeated for up to 20 ms until HEAD reads 0.
  bool dead = false;
  const bool stopped = driver::IRegisterSpace::poll(time_, kStopHeadTimeoutUs, kPollUs, [&] {
    const uint32_t tail = mmio_.read32(reg::kRingTail);
    mmio_.write32(reg::kRingHead, tail);
    (void)mmio_.read32(reg::kRingHead);
    mmio_.write32(reg::kRingCtl, 0);
    (void)mmio_.read32(reg::kRingCtl);
    mmio_.write32(reg::kRingHead, 0);
    mmio_.write32(reg::kRingTail, 0);
    const uint32_t head = mmio_.read32(reg::kRingHead);
    dead = head == 0xFFFFFFFFu;
    return dead || (head & reg::kHeadAddr) == 0;
  });
  if (dead) [[unlikely]] return Status::Dead;
  return stopped ? Status::Ok : Status::Timeout;
}

Status IntelGen3Engine::start(bool keep_requests) {
  if (!ready_) [[unlikely]] return Status::NotReady;
  if (broken_) {   // the request that was committed but never handed over is dropped with the ring
    keep_requests = false;
    broken_ = false;
  }
  const Status stopped = stop_ring_registers();
  if (stopped != Status::Ok) [[unlikely]] return stopped;
  // 2. The status page.
  mmio_.write32(reg::kHwsPga, status_page_value());
  if (!chip_.physical_status_page()) (void)mmio_.read32(reg::kHwsPga);
  // 3. Everything masked from the status page but the user interrupt.
  mmio_.write32(reg::kHwstam, reg::kHwstamRender);
  // 4. A HEAD read, then START.
  (void)mmio_.read32(reg::kRingHead);
  mmio_.write32(reg::kRingStart, static_cast<uint32_t>(ring_.ggtt()));
  // 5. The software head into HEAD until it reads back, then into TAIL.
  if (!keep_requests) (void)ring_.reset(0);
  const uint32_t head = ring_.head();
  uint32_t last = 0;
  const bool took = driver::IRegisterSpace::poll(time_, kHeadTimeoutUs, kPollUs, [&] {
    mmio_.write32(reg::kRingHead, head);
    last = mmio_.read32(reg::kRingHead);
    return last == 0xFFFFFFFFu || (last & reg::kHeadAddr) == head;
  });
  if (last == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
  if (!took) [[unlikely]] return Status::Timeout;
  mmio_.write32(reg::kRingTail, head);
  if ((mmio_.read32(reg::kRingHead) & reg::kHeadAddr) != (mmio_.read32(reg::kRingTail) & reg::kTailAddr)) [[unlikely]] return Status::Invalid;
  // 6. Enable, wait for VALID.
  mmio_.write32(reg::kRingCtl, ring_.control_value());
  uint32_t control = 0;
  if (!mmio_.poll32(reg::kRingCtl, reg::kRingCtlValid, reg::kRingCtlValid, time_, kValidTimeoutUs, kPollUs, &control)) [[unlikely]] {
    return control == 0xFFFFFFFFu ? Status::Dead : Status::Timeout;
  }
  // 7. Clear the stop bit.
  if (chip_.gen3()) {
    mmio_.write32(reg::kMiMode, reg::masked_clear(reg::kMiModeStop));
    (void)mmio_.read32(reg::kMiMode);
  }
  // 8. Queued requests.
  if (keep_requests && ring_.tail() != head) {
    full_barrier();
    mmio_.write32(reg::kRingTail, ring_.tail());
  }
  return Status::Ok;
}

Status IntelGen3Engine::stop() {
  if (chip_.gen2()) return Status::Ok;
  mmio_.write32(reg::kMiMode, reg::masked_set(reg::kMiModeStop));
  bool idle_bit = mmio_.poll32(reg::kMiMode, reg::kMiModeIdle, reg::kMiModeIdle, time_, kIdleBusyUs, kPollUs);
  if (!idle_bit) idle_bit = mmio_.poll32(reg::kMiMode, reg::kMiModeIdle, reg::kMiModeIdle, time_, kStopTimeoutUs, 1'000);
  const uint32_t mode = mmio_.read32(reg::kMiMode);
  if (mode == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
  if (mode & reg::kMiModeIdle) return Status::Ok;
  const uint32_t head = mmio_.read32(reg::kRingHead) & reg::kHeadAddr, tail = mmio_.read32(reg::kRingTail) & reg::kTailAddr;
  return head == tail ? Status::Ok : Status::Timeout;
}

bool IntelGen3Engine::idle() {
  const uint32_t head = mmio_.read32(reg::kRingHead), tail = mmio_.read32(reg::kRingTail);
  if (head == 0xFFFFFFFFu) [[unlikely]] return false;
  if ((head & reg::kHeadAddr) != (tail & reg::kTailAddr)) return false;
  return chip_.gen2() || (mmio_.read32(reg::kMiMode) & reg::kMiModeIdle) != 0;
}

uint32_t IntelGen3Engine::request_dwords(const BatchSubmit& batch) const {
  uint32_t n = kFlushDwords + kBatchStartDwords + kBreadcrumbDwords;
  if (chip_.tlb_workaround()) n += kTlbEvictDwords + (batch.pinned ? 0 : kTlbCopyDwords);
  return n;
}

bool IntelGen3Engine::emit_request(intel_mem::IntelMemCommandWriter& w, const BatchSubmit& batch, uint32_t seqno) {
  bool ok = true;
  // 1. Flush (with invalidate), the twelve delaying stores, the flush again.
  const uint32_t flush = mi::kMiFlush | (batch.invalidate ? mi::kMiReadFlush : 0u);
  ok &= w.emit(flush);
  for (int i = 0; i < 12; ++i) {
    ok &= w.emit(mi::kMiStoreDwordIndex);
    ok &= w.emit(kStatusScratchOffset);
    ok &= w.emit(0);
    ok &= w.emit(mi::kMiFlush | mi::kMiNoWriteFlush);
  }
  ok &= w.emit(flush);
  // 2. i830/845G: the TLB eviction blit into the scratch area, and the copy of an unpinned batch into it (16).
  uint64_t address = batch.address;
  if (chip_.tlb_workaround()) {
    const uint32_t scratch = static_cast<uint32_t>(tlb_scratch_);
    const uint32_t evict[kTlbEvictDwords] = {mi::kColorBltCmd | mi::kBltWriteRgba, 0x03f01000, (2u << 16) | 4u, scratch, 0xdeadbeef, mi::kMiNoop};
    ok &= w.emit(ArrayView<const uint32_t>(evict));
    if (!batch.pinned) {
      const uint32_t pages = static_cast<uint32_t>((uint64_t{batch.bytes} + kPage - 1) / kPage);
      const uint32_t copy[kTlbCopyDwords] = {(mi::kSrcCopyBltCmd | mi::kBltWriteRgba) + 4u, 0x03cc1000, (pages << 16) | 4096u, scratch, 4096,
                                             static_cast<uint32_t>(batch.address), mi::kMiFlush, mi::kMiNoop};
      ok &= w.emit(ArrayView<const uint32_t>(copy));
      address = tlb_scratch_;
    }
  }
  // 3. Batch start with GTT addressing; bit 0 for every batch that is not the kernel's.
  ok &= w.emit(mi::kMiBatchBufferStart | mi::kMiBatchGtt);
  ok &= w.emit(static_cast<uint32_t>(address) | (batch.privilege == BatchPrivilege::User ? mi::kMiBatchNonSecure : 0u));
  // 4. Breadcrumb.
  ok &= w.emit(mi::kMiFlush);
  for (int i = 0; i < 16; ++i) {
    ok &= w.emit(mi::kMiStoreDwordIndex);
    ok &= w.emit(kStatusScratchOffset);
    ok &= w.emit(seqno);
  }
  for (int i = 0; i < 8; ++i) {
    ok &= w.emit(mi::kMiStoreDwordIndex);
    ok &= w.emit(kStatusSeqnoOffset);
    ok &= w.emit(seqno);
  }
  ok &= w.emit(mi::kMiUserInterrupt);
  return ok;
}

Status IntelGen3Engine::submit(const BatchSubmit& batch, uint32_t* seqno, ConstByteView written) {
  *seqno = 0;
  if (!ready_) [[unlikely]] return Status::NotReady;
  if (broken_) [[unlikely]] return Status::Dead;
  if ((batch.address & 3u) != 0 || batch.address >= k4G || batch.bytes == 0 || (batch.bytes & 7u) != 0) [[unlikely]] return Status::BadArgument;
  if (batch.bytes > k4G - batch.address) [[unlikely]] return Status::BadArgument;
  if (chip_.batch_single_page() && (batch.address & (kPage - 1)) + batch.bytes > kPage) [[unlikely]] return Status::BadArgument;
  if (chip_.tlb_workaround() && !batch.pinned && batch.bytes > kTlbScratchBytes) [[unlikely]] return Status::BadArgument;
  intel_mem::IntelMemCommandWriter w;
  const Status begun = ring_.begin(request_dwords(batch), &w);
  if (begun != Status::Ok) return begun;   // NoSpace: normal, the caller waits for space
  const uint32_t next = seqno_ + 1;
  if (!emit_request(w, batch, next)) [[unlikely]] {
    ring_.abandon();
    return Status::BadArgument;
  }
  const Status committed = ring_.commit(w);
  if (committed != Status::Ok) [[unlikely]] return committed;
  if (flush_) {
    const Status flushed = flush_->flush(written);
    if (flushed != Status::Ok) [[unlikely]] {
      broken_ = true;
      return flushed;
    }
  }
  full_barrier();
  mmio_.write32(reg::kRingTail, ring_.tail());
  seqno_ = next;
  spans_[next % kTracked] = Span{next, ring_.tail()};
  *seqno = next;
  return Status::Ok;
}

bool IntelGen3Engine::skip_guilty() {
  const uint32_t guilty = completed() + 1;
  if (static_cast<int32_t>(seqno_ - guilty) < 0) return true;   // nothing outstanding: nothing to skip
  const Span& span = spans_[guilty % kTracked];
  if (span.seqno != guilty || static_cast<int32_t>(seqno_ - guilty) >= static_cast<int32_t>(kTracked)) [[unlikely]] {
    (void)ring_.reset(0);
    return false;
  }
  return ring_.set_head(span.end % ring_.size()) == Status::Ok;
}

Status IntelGen3Engine::wait_for_space(uint32_t dwords, uint64_t timeout_us) {
  if (!ready_) [[unlikely]] return Status::NotReady;
  const uint32_t bytes = ((dwords + 1u) & ~1u) * 4u;
  if (dwords == 0 || bytes > ring_.usable_end() - intel_mem::IntelMemRing::kReserve) [[unlikely]] return Status::BadArgument;
  bool dead = false;
  const auto fits = [&] {
    const uint32_t tail = ring_.tail();
    const uint32_t fill = tail + bytes > ring_.usable_end() ? ring_.size() - tail : 0;
    return ring_.space() >= fill + bytes;
  };
  if (fits()) return Status::Ok;
  const bool ok = driver::IRegisterSpace::poll(time_, timeout_us, kPollUs, [&] {
    const uint32_t head = mmio_.read32(reg::kRingHead);
    if (head == 0xFFFFFFFFu) [[unlikely]] {
      dead = true;
      return true;
    }
    ring_.set_head_from_register(head);
    return fits();
  });
  if (dead) [[unlikely]] return Status::Dead;
  return ok ? Status::Ok : Status::Timeout;
}

uint32_t IntelGen3Engine::completed() const { return load_status_dword(status_, kStatusSeqnoOffset); }

}  // namespace hardware::intel_gen3
