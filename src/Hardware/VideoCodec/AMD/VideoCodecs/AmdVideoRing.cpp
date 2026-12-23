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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn25.hpp"

namespace hardware::amd_video {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// The only place the unit's ring and fence memory is seen as dwords: both come from DmaBuffer, whose blocks are at least cache-line
// aligned and a multiple of the alignment in size, so the start is 4-byte aligned and size / 4 dwords lie inside the block; the view lives
// as long as the buffer (both are members of the ring, released together).
ArrayView<uint32_t> dwords_of(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}

}  // namespace

const char* ring_status_name(RingStatus status) {
  switch (status) {
    case RingStatus::Ok: return "ok";
    case RingStatus::BadConfig: return "bad configuration";
    case RingStatus::NoMemory: return "out of memory";
    case RingStatus::NotReady: return "ring not ready";
    case RingStatus::Full: return "ring full";
    case RingStatus::RegisterFault: return "register fault";
    case RingStatus::PowerFailed: return "power-up failed";
    case RingStatus::TestFailed: return "test failed";
  }
  return "unknown";
}

// --- ports

uint32_t AmdVideoRegisterPort::read_rptr() {
  regs_.clear_fault();
  const uint32_t value = regs_.read(rptr_);
  return regs_.fault() ? kAllOnes : value;
}

bool AmdVideoRegisterPort::write_wptr(uint32_t wptr) {
  regs_.clear_fault();
  regs_.write(wptr_, wptr);
  return !regs_.fault();
}

uint32_t AmdVideoDoorbellPort::read_rptr() {
  regs_.clear_fault();
  const uint32_t value = regs_.read(rptr_);
  return regs_.fault() ? kAllOnes : value;
}

bool AmdVideoDoorbellPort::write_wptr(uint32_t wptr) {
  doorbells_.write32(index_, wptr);
  return true;
}

uint32_t AmdVideoVcnDecodePort::read_rptr() {
  regs_.clear_fault();
  const uint32_t value = regs_.read(rptr_);
  return regs_.fault() ? kAllOnes : value;
}

bool AmdVideoVcnDecodePort::write_wptr(uint32_t wptr) { return vcn_.set_decode_wptr(model_, wptr) == EngineStatus::Ok; }

uint32_t AmdVideoVcn25DecodePort::read_rptr() {
  regs_.clear_fault();
  const uint32_t value = regs_.read(rptr_);
  return regs_.fault() ? kAllOnes : value;
}

bool AmdVideoVcn25DecodePort::write_wptr(uint32_t wptr) { return vcn_.set_decode_wptr(config_, wptr) == EngineStatus::Ok; }

// --- the ring

uint32_t AmdVideoRing::align_mask() const {
  switch (setup_.flavor) {
    case RingFlavor::Decode: return ring_align_mask(RingFormat::Decode);
    case RingFlavor::Vce: return ring_align_mask(RingFormat::EncodeVce, setup_.vce4);
    case RingFlavor::VceVm: return ring_align_mask(RingFormat::EncodeVceVm, setup_.vce4);
    case RingFlavor::UvdEncode:
    case RingFlavor::VcnEncode: return ring_align_mask(RingFormat::EncodeVcn);
    case RingFlavor::Jpeg:
    case RingFlavor::Jpeg10: return ring_align_mask(RingFormat::Jpeg);
  }
  return 0xF;
}

RingStatus AmdVideoRing::init(allocators::IAllocator& allocator, const AmdVideoRingSetup& setup) {
  uint32_t order = 0;
  if (!ring_order(setup.ring_bytes, &order)) [[unlikely]] return RingStatus::BadConfig;
  if (ring_.valid()) [[unlikely]] return RingStatus::BadConfig;   // initialised once
  const bool jpeg10 = setup.flavor == RingFlavor::Jpeg10;
  if (jpeg10 && setup.jpeg10_patch_at > setup.ring_bytes / 4) [[unlikely]] return RingStatus::BadConfig;
  if (setup.flavor == RingFlavor::Decode && setup.decode.cmd == 0) [[unlikely]] return RingStatus::BadConfig;
  if (setup.flavor == RingFlavor::Jpeg && setup.jpeg.gpcom_cmd == 0) [[unlikely]] return RingStatus::BadConfig;
  if (jpeg10 && setup.jpeg10.gpcom_cmd == 0) [[unlikely]] return RingStatus::BadConfig;
  setup_ = setup;
  ring_bytes_ = setup.ring_bytes;
  const uint64_t allocated = uint64_t{setup.ring_bytes} + (jpeg10 ? kJpeg10PatchBytes : 0);
  if (!ring_.allocate(allocator, allocated, 4096, driver::DmaZone::Below4G)) [[unlikely]] return RingStatus::NoMemory;
  if (!fence_.allocate(allocator, kCacheLineBytes, kCacheLineBytes, driver::DmaZone::Below4G)) [[unlikely]] {
    ring_.release();
    return RingStatus::NoMemory;
  }
  ring_words_ = dwords_of(ring_);
  if (jpeg10) {
    DwordWriter w(ring_words_.subview(setup.jpeg10_patch_at, kJpeg10PatchDwords));
    jpeg10_patch(w, setup.jpeg10, ring_.bus());
    if (!w.ok() || w.position() != kJpeg10PatchDwords) [[unlikely]] {
      ring_.release();
      fence_.release();
      ring_words_ = ArrayView<uint32_t>();
      return RingStatus::BadConfig;
    }
  }
  ring_.clean();
  fence_.clean();
  return RingStatus::Ok;
}

void AmdVideoRing::attach(AmdVideoRingPort* port, AmdVideoRingUse* use) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&use_, use, __ATOMIC_RELEASE);
  __atomic_store_n(&port_, port, __ATOMIC_RELEASE);
}

void AmdVideoRing::detach() {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&port_, static_cast<AmdVideoRingPort*>(nullptr), __ATOMIC_RELEASE);
}

bool AmdVideoRing::attached() const {
  return __atomic_load_n(&port_, __ATOMIC_ACQUIRE) != nullptr;
}

void AmdVideoRing::set_wptr(uint32_t wptr) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&wptr_, wptr & (dwords() - 1), __ATOMIC_RELEASE);
}

bool AmdVideoRing::emit_flush(DwordWriter& w, const AmdVideoRingJob& job) const {
  switch (setup_.flavor) {
    case RingFlavor::Decode: return vm_flush_decode(w, setup_.decode, job.hub, job.vmid, job.page_directory);
    case RingFlavor::Vce: return false;   // physical mode has no VM
    case RingFlavor::VceVm:
      return setup_.vce4 ? vm_flush_encode(w, true, job.hub, job.vmid, job.page_directory) : vm_flush_ptb(w, job.vmid, job.page_directory);
    case RingFlavor::UvdEncode:
      return setup_.uvd_encode_ptb ? vm_flush_ptb(w, job.vmid, job.page_directory)
                                   : vm_flush_encode(w, false, job.hub, job.vmid, job.page_directory);
    case RingFlavor::VcnEncode: return vm_flush_encode(w, false, job.hub, job.vmid, job.page_directory);
    case RingFlavor::Jpeg: return vm_flush_jpeg(w, setup_.jpeg, job.hub, job.vmid, job.page_directory);
    case RingFlavor::Jpeg10: return vm_flush_jpeg10(w, setup_.jpeg10, job.hub, job.vmid, job.page_directory);
  }
  return false;
}

bool AmdVideoRing::emit_fence(DwordWriter& w, uint32_t sequence) const {
  const uint64_t address = fence_.bus();
  switch (setup_.flavor) {
    case RingFlavor::Decode: return decode_fence(w, setup_.decode, address, sequence);
    case RingFlavor::Vce:
    case RingFlavor::VceVm: enc_fence(w, address, sequence, true); return w.ok();
    case RingFlavor::UvdEncode:
    case RingFlavor::VcnEncode: enc_fence(w, address, sequence, false); return w.ok();
    case RingFlavor::Jpeg: jpeg_fence(w, setup_.jpeg, address, sequence); return w.ok();
    case RingFlavor::Jpeg10: jpeg10_fence(w, setup_.jpeg10, address, sequence); return w.ok();
  }
  return false;
}

bool AmdVideoRing::emit_job(DwordWriter& w, const AmdVideoRingJob& job, uint32_t sequence) const {
  if (job.vmid > 15 || job.ib_dwords == 0) [[unlikely]] return false;
  const bool vcn_decode = setup_.flavor == RingFlavor::Decode && setup_.decode.vcn_commands;
  if (vcn_decode) decode_begin(w, setup_.decode);
  if (setup_.flavor == RingFlavor::Jpeg) jpeg_submission_start(w, setup_.jpeg);
  if (setup_.flavor == RingFlavor::Jpeg10) jpeg10_submission_start(w, setup_.jpeg10);
  if (job.flush && !emit_flush(w, job)) [[unlikely]] return false;
  bool ib_ok = true;
  switch (setup_.flavor) {
    case RingFlavor::Decode: ib_ok = decode_ib(w, setup_.decode, job.vmid, job.ib_address, job.ib_dwords); break;
    case RingFlavor::Vce:
      if (job.vmid != 0) [[unlikely]] return false;   // physical mode: the IB is fetched by its address
      vce_ib(w, job.ib_address, job.ib_dwords);
      break;
    case RingFlavor::VceVm:
    case RingFlavor::UvdEncode: vce_ib_vm(w, job.vmid, job.ib_address, job.ib_dwords); break;
    case RingFlavor::VcnEncode: vcn_enc_ib(w, job.vmid, job.ib_address, job.ib_dwords); break;
    case RingFlavor::Jpeg: ib_ok = jpeg_ib(w, setup_.jpeg, job.vmid, job.ib_address, job.ib_dwords, ring_.bus()); break;
    case RingFlavor::Jpeg10: ib_ok = jpeg10_ib(w, setup_.jpeg10, job.vmid, job.ib_address, job.ib_dwords, ring_.bus()); break;
  }
  if (!ib_ok) [[unlikely]] return false;
  if (!emit_fence(w, sequence)) [[unlikely]] return false;
  if (vcn_decode) decode_end(w, setup_.decode);
  if (setup_.flavor == RingFlavor::Jpeg) jpeg_submission_end(w, setup_.jpeg);
  if (setup_.flavor == RingFlavor::Jpeg10) jpeg10_submission_end(w, setup_.jpeg10);
  return w.ok();
}

bool AmdVideoRing::pad(DwordWriter& w) const {
  const uint64_t position = uint64_t{wptr_} + w.position();
  const RingFormat format = setup_.flavor == RingFlavor::Decode ? RingFormat::Decode
                            : (setup_.flavor == RingFlavor::Jpeg || setup_.flavor == RingFlavor::Jpeg10) ? RingFormat::Jpeg
                                                                                                         : RingFormat::EncodeVcn;
  return pad_ring(w, format, align_mask(), position, setup_.decode.no_op) && w.ok();
}

RingStatus AmdVideoRing::commit_locked(ArrayView<const uint32_t> words) {
  if (port_ == nullptr) [[unlikely]] return RingStatus::NotReady;
  const uint32_t size = dwords(), mask = size - 1;
  if (words.size() >= size) [[unlikely]] return RingStatus::BadConfig;
  const uint32_t rptr = port_->read_rptr();
  if (rptr == kAllOnes) [[unlikely]] return RingStatus::RegisterFault;
  // Free dwords between the write pointer and the read pointer, one kept empty so that a full ring never looks empty.
  const uint32_t free = (rptr - wptr_ - 1) & mask;
  if (words.size() > free) return RingStatus::Full;
  const uint32_t start = wptr_;
  const uint64_t first = words.size() < size - start ? words.size() : size - start;
  ring_words_.subview(start, first).copy_from(words.first(first));
  if (first < words.size()) ring_words_.first(words.size() - first).copy_from(words.subview(first));
  driver::dma_clean(ConstByteView(ring_.view()).subview(uint64_t{start} * 4, first * 4));
  if (first < words.size()) driver::dma_clean(ConstByteView(ring_.view()).first((words.size() - first) * 4));
  const uint32_t next = static_cast<uint32_t>((start + words.size()) & mask);
  if (!port_->write_wptr(next)) [[unlikely]] return RingStatus::RegisterFault;
  __atomic_store_n(&wptr_, next, __ATOMIC_RELEASE);
  return RingStatus::Ok;
}

RingStatus AmdVideoRing::submit_locked(const AmdVideoRingJob& job, uint64_t fence, uint64_t now_us) {
  (void)now_us;
  DwordWriter w(ArrayView<uint32_t>(staging_, kMaxSubmissionDwords));
  if (!emit_job(w, job, static_cast<uint32_t>(fence))) [[unlikely]] return RingStatus::BadConfig;
  if (!pad(w)) [[unlikely]] return RingStatus::BadConfig;
  return commit_locked(w.written());
}

RingStatus AmdVideoRing::submit(const AmdVideoRingJob& job, uint64_t now_us, uint64_t* fence) {
  *fence = 0;
  if (!ring_.valid()) [[unlikely]] return RingStatus::NotReady;
  AmdVideoRingUse* use = __atomic_load_n(&use_, __ATOMIC_ACQUIRE);
  if (use != nullptr && !use->begin_use(setup_.kind)) [[unlikely]] {
    use->end_use(setup_.kind);
    return RingStatus::PowerFailed;
  }
  RingStatus status;
  {
    kernel::ScopedMutex guard(mutex_);
    if (pending_count_ == kMaxInFlight) {
      status = RingStatus::Full;
    } else {
      // Only this ring creates fences on its timeline, always under mutex_: the next number is known before it is taken, so a refused
      // submission leaves no gap.
      const uint64_t next = timeline_.last_created() + 1;
      status = submit_locked(job, next, now_us);
      if (status == RingStatus::Ok) {
        const uint64_t created = timeline_.create();
        PendingJob& slot = pending_[(pending_head_ + pending_count_) % kMaxInFlight];
        slot.fence = created;
        slot.submitted_us = now_us;
        slot.job = job;
        ++pending_count_;
        *fence = created;
      }
    }
  }
  if (use != nullptr) use->end_use(setup_.kind);
  return status;
}

uint32_t AmdVideoRing::read_fence_slot() const {
  fence_.invalidate();
  // The slot is the first dword of a cache-line aligned DMA block (dwords_of); the device writes it whole.
  return __atomic_load_n(&dwords_of(fence_)[0], __ATOMIC_RELAXED);
}

uint32_t AmdVideoRing::process_fences() {
  if (!fence_.valid()) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t sequence = read_fence_slot();
  uint32_t finished = 0;
  uint64_t last = 0;
  // The slot holds the low 32 bits of the newest finished job's number; the jobs in flight are far fewer than 2^31, so a signed distance
  // tells passed from not yet reached across a wrap of the 32-bit sequence.
  while (pending_count_ != 0) {
    const PendingJob& oldest = pending_[pending_head_];
    if (static_cast<int32_t>(sequence - static_cast<uint32_t>(oldest.fence)) < 0) break;
    last = oldest.fence;
    pending_head_ = (pending_head_ + 1) % kMaxInFlight;
    --pending_count_;
    ++finished;
  }
  if (last != 0) timeline_.signal(last);
  return finished;
}

driver::FenceStatus AmdVideoRing::poll_wait(uint64_t fence, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us) {
  const uint64_t start = time.now_us();
  if (interval_us == 0) interval_us = 1;
  for (;;) {
    (void)process_fences();
    const driver::FenceStatus status = timeline_.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    if (time.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    time.delay_us(interval_us);
  }
}

bool AmdVideoRing::timed_out(uint64_t now_us) {
  kernel::ScopedMutex guard(mutex_);
  if (pending_count_ == 0) return false;
  const uint64_t submitted = pending_[pending_head_].submitted_us;
  return now_us >= submitted && now_us - submitted >= kJobTimeoutUs;
}

uint32_t AmdVideoRing::abandon_all() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t failed = 0;
  while (pending_count_ != 0) {
    timeline_.signal(pending_[pending_head_].fence, true);
    pending_head_ = (pending_head_ + 1) % kMaxInFlight;
    --pending_count_;
    ++failed;
  }
  return failed;
}

RingStatus AmdVideoRing::recover(bool resubmit, uint64_t now_us, uint32_t* failed) {
  *failed = 0;
  kernel::ScopedMutex guard(mutex_);
  if (pending_count_ == 0) return RingStatus::Ok;
  if (resubmit && port_ == nullptr) [[unlikely]] return RingStatus::NotReady;
  // The job the engine hung on: the oldest one (a ring executes in order).
  timeline_.signal(pending_[pending_head_].fence, true);
  pending_head_ = (pending_head_ + 1) % kMaxInFlight;
  --pending_count_;
  *failed = 1;
  return resubmit_locked(resubmit, now_us, failed);
}

RingStatus AmdVideoRing::resubmit_pending(uint64_t now_us, uint32_t* failed) {
  *failed = 0;
  kernel::ScopedMutex guard(mutex_);
  if (pending_count_ == 0) return RingStatus::Ok;
  if (port_ == nullptr) [[unlikely]] return RingStatus::NotReady;
  return resubmit_locked(true, now_us, failed);
}

RingStatus AmdVideoRing::resubmit_locked(bool resubmit, uint64_t now_us, uint32_t* failed) {
  if (!resubmit) {
    while (pending_count_ != 0) {
      timeline_.signal(pending_[pending_head_].fence, true);
      pending_head_ = (pending_head_ + 1) % kMaxInFlight;
      --pending_count_;
      ++*failed;
    }
    return RingStatus::Ok;
  }
  // The others again, in order, with their own sequence numbers; the restarted engine's pointers stand at wptr_.
  for (uint32_t i = 0; i < pending_count_; ++i) {
    PendingJob& job = pending_[(pending_head_ + i) % kMaxInFlight];
    job.submitted_us = now_us;   // the job timeout starts again with the emission on the restarted engine
    const RingStatus status = submit_locked(job.job, job.fence, now_us);
    if (status != RingStatus::Ok) [[unlikely]] {
      // A job that could not be emitted again fails, and with it every job still in flight: a timeline marks everything before a
      // signalled number finished, so failing one in the middle would report the earlier ones done before the engine ran them. Those
      // already emitted again may still run; nobody waits for their results.
      while (pending_count_ != 0) {
        timeline_.signal(pending_[pending_head_].fence, true);
        pending_head_ = (pending_head_ + 1) % kMaxInFlight;
        --pending_count_;
        ++*failed;
      }
      return status;
    }
  }
  return RingStatus::Ok;
}

RingStatus AmdVideoRing::ring_test(AmdVideoRegisters& regs, driver::ITimeSource& time) {
  if (!ring_.valid()) [[unlikely]] return RingStatus::NotReady;
  kernel::ScopedMutex guard(mutex_);
  if (port_ == nullptr) [[unlikely]] return RingStatus::NotReady;
  DwordWriter w(ArrayView<uint32_t>(staging_, kMaxSubmissionDwords));
  const bool encode_style = setup_.flavor == RingFlavor::Vce || setup_.flavor == RingFlavor::VceVm ||
                            setup_.flavor == RingFlavor::UvdEncode || setup_.flavor == RingFlavor::VcnEncode;
  uint32_t want = 0, before = 0;
  if (encode_style) {
    before = port_->read_rptr();
    if (before == kAllOnes) [[unlikely]] return RingStatus::RegisterFault;
    encode_ring_test(w);
  } else {
    if (!setup_.has_test_register) [[unlikely]] return RingStatus::BadConfig;
    regs.clear_fault();
    regs.write(setup_.test_register, kRingTestSeed);
    if (regs.fault()) [[unlikely]] return RingStatus::RegisterFault;
    if (setup_.flavor == RingFlavor::Decode) {
      decode_ring_test(w, setup_.test_packet_reg);
      want = kDecodeRingTestValue;
    } else if (setup_.flavor == RingFlavor::Jpeg) {
      jpeg_ring_test(w, setup_.jpeg);
      want = kJpegRingTestValue;
    } else {
      jpeg10_ring_test(w, setup_.jpeg10);
      want = kJpegRingTestValue;
    }
  }
  if (!pad(w)) [[unlikely]] return RingStatus::BadConfig;
  const RingStatus committed = commit_locked(w.written());
  if (committed != RingStatus::Ok) [[unlikely]] return committed;
  for (uint32_t i = 0; i < kTestReads; ++i) {
    if (encode_style) {
      const uint32_t now = port_->read_rptr();
      if (now != kAllOnes && now != before) return RingStatus::Ok;
    } else {
      regs.clear_fault();
      const uint32_t value = regs.read(setup_.test_register);
      if (!regs.fault() && value == want) return RingStatus::Ok;
    }
    time.delay_us(1);
  }
  return RingStatus::TestFailed;
}

RingStatus AmdVideoRing::ib_test(const AmdVideoRingJob& job, driver::ITimeSource& time, bool virtual_function) {
  uint64_t fence = 0;
  const RingStatus submitted = submit(job, time.now_us(), &fence);
  if (submitted != RingStatus::Ok) [[unlikely]] return submitted;
  const uint64_t timeout = virtual_function ? kIbTestTimeoutVfUs : kIbTestTimeoutUs;
  return poll_wait(fence, time, timeout) == driver::FenceStatus::Done ? RingStatus::Ok : RingStatus::TestFailed;
}

}  // namespace hardware::amd_video
