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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint64_t kDefaultJobTimeoutUs = uint64_t{amd_core::kDefaultJobTimeoutMs} * 1000;
// An SDMA INDIRECT takes a 32-byte aligned IB (10.7); a CP INDIRECT_BUFFER a 4-byte aligned one of fewer than 2^20 words (10.5).
constexpr uint64_t kSdmaIbAlign = 32;
constexpr uint32_t kMaxIbWords = (1u << 20) - 1;

bool ibs_valid(ArrayView<const JobIb> ibs, bool sdma) {
  if (ibs.size() == 0 || ibs.size() > kMaxJobIbs) [[unlikely]] return false;
  const uint64_t align = sdma ? kSdmaIbAlign : 4;
  bool ok = true;
  for (const JobIb& ib : ibs) ok &= ib.words != 0 && ib.words <= kMaxIbWords && (ib.gpu & (align - 1)) == 0 && (ib.gpu >> 48) == 0;
  return ok;
}

}  // namespace

const char* ring_submit_status_name(RingSubmitStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad ring", "bad job", "stopped", "busy", "no room", "timeout", "failed"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

AmdNavi3xKernelRings::AmdNavi3xKernelRings(AmdNavi3xGc& gc, allocators::IAllocator& allocator, driver::ITimeSource& time,
                                           uint64_t job_timeout_us)
    : gc_(gc), allocator_(allocator), time_(time), job_timeout_us_(job_timeout_us != 0 ? job_timeout_us : kDefaultJobTimeoutUs) {}

bool AmdNavi3xKernelRings::add(amd_core::AmdCoreRing& ring, const KernelRingInfo& info) {
  if (count_ >= kMaxRings || !ring.ready()) [[unlikely]] return false;
  for (uint32_t i = 0; i < count_; ++i) {
    const Ring& r = *rings_[i];
    const bool same_slot = r.info.kind == info.kind && r.info.me == info.me && r.info.pipe == info.pipe && r.info.queue == info.queue;
    if (r.ring == &ring || same_slot) [[unlikely]] return false;
  }
  if (info.hw_submissions == 0 || 2 * info.hw_submissions > Ring::kMaxTrackedJobs) [[unlikely]] return false;
  UniquePointer<Ring> made = UniquePointer<Ring>::make(allocator_);
  if (!made) [[unlikely]] return false;
  made->fences = UniquePointer<amd_core::AmdCoreFences>::make(allocator_, ring.writeback(), ring.fence_slot(), info.hw_submissions, time_);
  if (!made->fences || !made->fences->valid()) [[unlikely]] return false;
  made->ring = &ring;
  made->info = info;
  rings_[count_++] = static_cast<UniquePointer<Ring>&&>(made);
  return true;
}

bool AmdNavi3xKernelRings::add_cp_ring(amd_core::AmdCoreRing& ring, const KernelQueueSlot& slot) {
  KernelRingInfo info;
  if (ring.type() == amd_core::RingType::kGfx) {
    info.kind = KernelRingKind::kGfx;
  } else if (ring.type() == amd_core::RingType::kCompute) {
    info.kind = KernelRingKind::kCompute;
  } else [[unlikely]] {
    return false;
  }
  // A gfx ring is on ME 0, a compute ring on ME 1 or 2 (3).
  const bool me_ok = info.kind == KernelRingKind::kGfx ? slot.me == 0 : (slot.me == 1 || slot.me == 2);
  if (!me_ok) [[unlikely]] return false;
  info.me = slot.me;
  info.pipe = slot.pipe;
  info.queue = slot.queue;
  info.hw_submissions = amd_core::ring_defaults(ring.type()).hw_submissions;
  return add(ring, info);
}

bool AmdNavi3xKernelRings::add_sdma_ring(amd_core::AmdCoreRing& ring, uint32_t instance) {
  if (ring.type() != amd_core::RingType::kSdma || instance >= AmdNavi3xIrqRouter::kMaxSdmaInstances) [[unlikely]] return false;
  KernelRingInfo info;
  info.kind = KernelRingKind::kSdma;
  info.pipe = static_cast<uint8_t>(instance);
  info.hw_submissions = amd_core::ring_defaults(ring.type()).hw_submissions;
  return add(ring, info);
}

bool AmdNavi3xKernelRings::bind_interrupts(AmdNavi3xIrqRouter& router) {
  for (uint32_t i = 0; i < count_; ++i) {
    Ring& r = *rings_[i];
    const bool bound = r.info.kind == KernelRingKind::kSdma ? router.bind_sdma_ring(r.info.pipe, *r.fences)
                                                            : router.bind_kernel_ring(r.info.me, r.info.pipe, r.info.queue, *r.fences);
    if (!bound) [[unlikely]] return false;
  }
  return true;
}

void AmdNavi3xKernelRings::clear() {
  for (uint32_t i = 0; i < count_; ++i) {
    force_completion(i);
    rings_[i] = UniquePointer<Ring>();
  }
  count_ = 0;
}

Optional<uint32_t> AmdNavi3xKernelRings::find(KernelRingKind kind, uint32_t nth) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (rings_[i]->info.kind != kind) continue;
    if (nth == 0) return i;
    --nth;
  }
  return {};
}

RingSubmitStatus AmdNavi3xKernelRings::write_words(Ring& r, ArrayView<const JobIb> ibs, uint64_t fence_gpu, uint64_t value, bool interrupt,
                                                   uint32_t* written) {
  amd_core::AmdCoreRing& ring = *r.ring;
  uint32_t start = 0;
  if (ring.begin(kKernelJobWords, &start) != amd_core::RingError::kNone) return RingSubmitStatus::kNoRoom;
  if (r.info.kind == KernelRingKind::kSdma) {
    amd_core::AmdCoreSdmaWriter w(ring.words(), start, kKernelJobWords, amd_core::SdmaVersion::k6);
    for (const JobIb& ib : ibs) w.indirect(ib.gpu, ib.words, 0);
    w.fence(fence_gpu, value, false, interrupt);
    if (!w.ok()) [[unlikely]] {
      ring.undo();
      return RingSubmitStatus::kNoRoom;
    }
    *written = w.written();
    return RingSubmitStatus::kOk;
  }
  amd_core::AmdCorePm4Writer w(ring.words(), start, kKernelJobWords, amd_core::CpGeneration::kGfx11);
  GfxJob job;
  job.compute = r.info.kind == KernelRingKind::kCompute;
  job.context_switch = r.first_job;
  job.ibs = ibs;
  job.fence_gpu = fence_gpu;
  job.sequence = value;
  job.fence_flags = interrupt ? amd_core::kFenceFlagInterrupt : 0;
  const SubmitStatus status = emit_job(gc_, w, job);
  if (status != SubmitStatus::kOk) [[unlikely]] {
    ring.undo();
    return status == SubmitStatus::kBadJob ? RingSubmitStatus::kBadJob : RingSubmitStatus::kNoRoom;
  }
  *written = w.written();
  return RingSubmitStatus::kOk;
}

RingSubmitStatus AmdNavi3xKernelRings::write_job(Ring& r, ArrayView<const JobIb> ibs, uint64_t* sequence) {
  amd_core::AmdCoreRing& ring = *r.ring;
  amd_core::AmdCoreFences& fences = *r.fences;
  // The ring's lock is held, so the next sequence is the one after the last emitted. Its fence slot must be free (2 x hw_submissions in
  // flight at most); the number is taken from the timeline only once the job is in the ring, so that a job that could not be written never
  // holds a number the engine will not write.
  const uint64_t candidate = fences.last_emitted() + 1;
  if (candidate > fences.slots() && candidate - fences.slots() > fences.process()) return RingSubmitStatus::kBusy;
  uint32_t written = 0;
  const RingSubmitStatus status = write_words(r, ibs, ring.slot_address(ring.fence_slot()), candidate, true, &written);
  if (status != RingSubmitStatus::kOk) return status;
  const Optional<uint64_t> taken = fences.next();
  if (!taken || *taken != candidate) [[unlikely]] {
    // (cannot happen while the lock is held and the slot was checked: refuse rather than publish a fence nobody waits for)
    ring.undo();
    return RingSubmitStatus::kBusy;
  }
  Ring::Job& job = r.jobs[candidate % Ring::kMaxTrackedJobs];
  job.submitted_us = time_.now_us();
  job.ib_count = static_cast<uint32_t>(ibs.size());
  job.scheduled = false;
  for (uint32_t i = 0; i < job.ib_count; ++i) job.ibs[i] = ibs[i];
  ring.commit(written);
  r.first_job = false;
  *sequence = candidate;
  return RingSubmitStatus::kOk;
}

RingSubmitStatus AmdNavi3xKernelRings::submit(uint32_t index, ArrayView<const JobIb> ibs, uint64_t* sequence, uint64_t slot_wait_us) {
  if (index >= count_) [[unlikely]] return RingSubmitStatus::kBadRing;
  Ring& r = *rings_[index];
  if (!ibs_valid(ibs, r.info.kind == KernelRingKind::kSdma)) [[unlikely]] return RingSubmitStatus::kBadJob;
  const uint64_t start = time_.now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(r.lock);
      if (r.stopped) [[unlikely]] return RingSubmitStatus::kStopped;
      if (!r.ring->ready()) [[unlikely]] return RingSubmitStatus::kBadRing;
      const RingSubmitStatus status = write_job(r, ibs, sequence);
      if (status != RingSubmitStatus::kBusy && status != RingSubmitStatus::kNoRoom) return status;
      if (time_.now_us() - start >= slot_wait_us) return status;
    }
    // (a full ring or every fence slot in use: wait for the engine outside the lock)
    time_.delay_us(10);
    (void)r.fences->process();
  }
}

RingSubmitStatus AmdNavi3xKernelRings::wait(uint32_t index, uint64_t sequence, uint64_t timeout_us) {
  if (index >= count_) [[unlikely]] return RingSubmitStatus::kBadRing;
  amd_core::AmdCoreFences& fences = *rings_[index]->fences;
  if (sequence == 0 || sequence > fences.last_emitted()) [[unlikely]] return RingSubmitStatus::kBadJob;
  switch (fences.wait(sequence, timeout_us)) {
    case driver::FenceStatus::Done: return failed(index, sequence) ? RingSubmitStatus::kFailed : RingSubmitStatus::kOk;
    case driver::FenceStatus::Failed: return RingSubmitStatus::kFailed;
    case driver::FenceStatus::TimedOut: break;
  }
  return RingSubmitStatus::kTimeout;
}

RingSubmitStatus AmdNavi3xKernelRings::run(uint32_t index, ArrayView<const JobIb> ibs, uint64_t timeout_us) {
  uint64_t sequence = 0;
  const RingSubmitStatus status = submit(index, ibs, &sequence, timeout_us);
  if (status != RingSubmitStatus::kOk) [[unlikely]] return status;
  return wait(index, sequence, timeout_us);
}

bool AmdNavi3xKernelRings::words_fit(uint32_t index, uint32_t words) const {
  if (index >= count_) [[unlikely]] return false;
  return words != 0 && uint64_t{words} <= rings_[index]->ring->words().size() / 2;
}

RingSubmitStatus AmdNavi3xKernelRings::submit_frame(uint32_t index, uint32_t words, IRingFrame& frame, uint64_t* sequence) {
  if (index >= count_) [[unlikely]] return RingSubmitStatus::kBadRing;
  if (!words_fit(index, words)) [[unlikely]] return RingSubmitStatus::kNoRoom;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  if (r.stopped) return RingSubmitStatus::kStopped;
  amd_core::AmdCoreRing& ring = *r.ring;
  if (!ring.ready()) [[unlikely]] return RingSubmitStatus::kBadRing;
  amd_core::AmdCoreFences& fences = *r.fences;
  // As write_job: the fence slot must be free, and the number is taken only once the frame is in the ring.
  const uint64_t candidate = fences.last_emitted() + 1;
  if (candidate > fences.slots() && candidate - fences.slots() > fences.process()) return RingSubmitStatus::kBusy;
  uint32_t start = 0;
  if (ring.begin(words, &start) != amd_core::RingError::kNone) return RingSubmitStatus::kNoRoom;
  RingFrameContext context;
  context.kind = r.info.kind;
  context.first_job = r.first_job;
  context.fence_gpu = ring.slot_address(ring.fence_slot());
  context.sequence = candidate;
  context.previous = candidate - 1;
  uint32_t written = 0;
  bool ok = false;
  if (r.info.kind == KernelRingKind::kSdma) {
    amd_core::AmdCoreSdmaWriter w(ring.words(), start, words, amd_core::SdmaVersion::k6);
    ok = frame.write_sdma(context, w) && w.ok();
    written = w.written();
  } else {
    amd_core::AmdCorePm4Writer w(ring.words(), start, words, amd_core::CpGeneration::kGfx11);
    ok = frame.write_pm4(context, w) && w.ok();
    written = w.written();
  }
  if (!ok || written == 0) [[unlikely]] {
    ring.undo();
    return RingSubmitStatus::kBadJob;
  }
  const Optional<uint64_t> taken = fences.next();
  if (!taken || *taken != candidate) [[unlikely]] {
    ring.undo();
    return RingSubmitStatus::kBusy;
  }
  Ring::Job& job = r.jobs[candidate % Ring::kMaxTrackedJobs];
  job.submitted_us = time_.now_us();
  job.ib_count = 0;
  job.scheduled = true;
  ring.commit(written);
  r.first_job = false;
  *sequence = candidate;
  return RingSubmitStatus::kOk;
}

bool AmdNavi3xKernelRings::scheduled_job(uint32_t index, uint64_t sequence) const {
  if (index >= count_) [[unlikely]] return false;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  const uint64_t emitted = r.fences->last_emitted();
  // Only the sequences whose record has not been taken by a newer job.
  if (sequence == 0 || sequence > emitted || emitted - sequence >= Ring::kMaxTrackedJobs) [[unlikely]] return false;
  return r.jobs[sequence % Ring::kMaxTrackedJobs].scheduled;
}

RingSubmitStatus AmdNavi3xKernelRings::write_fence_only(Ring& r, uint64_t value, uint32_t* written) {
  amd_core::AmdCoreRing& ring = *r.ring;
  constexpr uint32_t kFenceOnlyWords = 16;
  uint32_t start = 0;
  if (ring.begin(kFenceOnlyWords, &start) != amd_core::RingError::kNone) [[unlikely]] return RingSubmitStatus::kNoRoom;
  const uint64_t fence_gpu = ring.slot_address(ring.fence_slot());
  bool ok = false;
  if (r.info.kind == KernelRingKind::kSdma) {
    amd_core::AmdCoreSdmaWriter w(ring.words(), start, kFenceOnlyWords, amd_core::SdmaVersion::k6);
    w.fence(fence_gpu, value, false, true);
    ok = w.ok();
    *written = w.written();
  } else {
    amd_core::AmdCorePm4Writer w(ring.words(), start, kFenceOnlyWords, amd_core::CpGeneration::kGfx11);
    w.release_mem(fence_gpu, value, amd_core::kFenceFlagInterrupt);
    ok = w.ok();
    *written = w.written();
  }
  if (!ok) [[unlikely]] {
    ring.undo();
    return RingSubmitStatus::kNoRoom;
  }
  return RingSubmitStatus::kOk;
}

void AmdNavi3xKernelRings::process() {
  for (uint32_t i = 0; i < count_; ++i) (void)rings_[i]->fences->process();
}

void AmdNavi3xKernelRings::stop(uint32_t index) {
  if (index >= count_) [[unlikely]] return;
  kernel::ScopedMutex guard(rings_[index]->lock);
  rings_[index]->stopped = true;
}

void AmdNavi3xKernelRings::stop_all() {
  for (uint32_t i = 0; i < count_; ++i) stop(i);
}

bool AmdNavi3xKernelRings::stopped(uint32_t index) const {
  if (index >= count_) [[unlikely]] return true;
  kernel::ScopedMutex guard(rings_[index]->lock);
  return rings_[index]->stopped;
}

Optional<uint64_t> AmdNavi3xKernelRings::guilty(uint32_t index) {
  if (index >= count_) [[unlikely]] return {};
  amd_core::AmdCoreFences& fences = *rings_[index]->fences;
  const uint64_t done = fences.process();
  if (done >= fences.last_emitted()) return {};
  return done + 1;
}

bool AmdNavi3xKernelRings::hung(uint32_t index) {
  const Optional<uint64_t> oldest = guilty(index);
  if (!oldest) return false;
  Ring& r = *rings_[index];
  uint64_t submitted = 0;
  {
    kernel::ScopedMutex guard(r.lock);
    submitted = r.jobs[*oldest % Ring::kMaxTrackedJobs].submitted_us;
  }
  return time_.now_us() - submitted >= job_timeout_us_;
}

Optional<uint32_t> AmdNavi3xKernelRings::find_hung() {
  for (uint32_t i = 0; i < count_; ++i)
    if (faulted(i) || hung(i)) return i;
  return {};
}

Optional<uint32_t> AmdNavi3xKernelRings::note_fault(uint8_t me, uint8_t pipe, uint8_t queue) {
  for (uint32_t i = 0; i < count_; ++i) {
    const KernelRingInfo& info = rings_[i]->info;
    if (info.kind == KernelRingKind::kSdma || info.me != me || info.pipe != pipe || info.queue != queue) continue;
    __atomic_store_n(&rings_[i]->faulted, true, __ATOMIC_RELEASE);
    return i;
  }
  return {};
}

void AmdNavi3xKernelRings::force_completion(uint32_t index) {
  if (index >= count_) [[unlikely]] return;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  const uint64_t before = r.fences->process();
  const uint64_t emitted = r.fences->last_emitted();
  r.fences->force_completion();
  if (emitted > before) __atomic_add_fetch(&abandoned_, emitted - before, __ATOMIC_RELAXED);
}

void AmdNavi3xKernelRings::restart(uint32_t index, bool publish) {
  if (index >= count_) [[unlikely]] return;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  if (publish) r.ring->publish();
  // (a queue programmed again starts without the previous job's context: the next job switches context)
  r.first_job = true;
  r.stopped = false;
  __atomic_store_n(&r.faulted, false, __ATOMIC_RELEASE);
}

void AmdNavi3xKernelRings::note_failed(Ring& r, uint64_t sequence) {
  if (is_failed(r, sequence)) return;
  r.failed[r.failed_next % Ring::kFailedRecords] = sequence;
  ++r.failed_next;
}

bool AmdNavi3xKernelRings::is_failed(const Ring& r, uint64_t sequence) {
  const uint32_t kept = r.failed_next < Ring::kFailedRecords ? r.failed_next : Ring::kFailedRecords;
  bool found = false;
  for (uint32_t i = 0; i < kept; ++i) found |= r.failed[i] == sequence;
  return found;
}

bool AmdNavi3xKernelRings::mark_failed(uint32_t index, uint64_t sequence) {
  if (index >= count_) [[unlikely]] return false;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  if (sequence == 0 || sequence > r.fences->last_emitted()) [[unlikely]] return false;
  note_failed(r, sequence);
  return true;
}

bool AmdNavi3xKernelRings::failed(uint32_t index, uint64_t sequence) const {
  if (index >= count_) [[unlikely]] return false;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  return is_failed(r, sequence);
}

uint32_t AmdNavi3xKernelRings::resubmit(uint32_t index, bool skip_guilty) {
  if (index >= count_) [[unlikely]] return 0;
  Ring& r = *rings_[index];
  kernel::ScopedMutex guard(r.lock);
  amd_core::AmdCoreRing& ring = *r.ring;
  amd_core::AmdCoreFences& fences = *r.fences;
  const uint64_t done = fences.process();
  const uint64_t emitted = fences.last_emitted();
  // (the queue was programmed again: its first job switches context)
  r.first_job = true;
  if (done >= emitted) return 0;
  const uint64_t fence_gpu = ring.slot_address(ring.fence_slot());
  uint64_t next = done + 1;
  // The engine starts from an empty ring, so its fence slot holds no sequence of this timeline; a job the CPU finishes is written there
  // (the timeline then signals it, and the failed mark makes its waiters see kFailed).
  auto finish_failed = [&](uint64_t last) {
    for (uint64_t s = next; s <= last; ++s) note_failed(r, s);
    ring.writeback().write64(ring.fence_slot(), last);
    (void)fences.process();
    next = last + 1;
  };
  if (skip_guilty) finish_failed(next);
  uint32_t replayed = 0;
  const uint64_t now = time_.now_us();
  bool tail_scheduled = false;   // the newest jobs looked at so far were a scheduler's: their sequences still need a fence
  for (uint64_t s = next; s <= emitted; ++s) {
    Ring::Job& job = r.jobs[s % Ring::kMaxTrackedJobs];
    if (job.scheduled) {
      // (its scheduler writes it again; the timeline passes it with the next fence on the ring)
      job.submitted_us = now;
      tail_scheduled = true;
      continue;
    }
    uint32_t written = 0;
    const RingSubmitStatus status =
        write_words(r, ArrayView<const JobIb>(job.ibs, job.ib_count), fence_gpu, s, true, &written);
    if (status != RingSubmitStatus::kOk) [[unlikely]] {
      next = s;
      finish_failed(emitted);
      tail_scheduled = false;
      break;
    }
    ring.commit(written);
    r.first_job = false;
    job.submitted_us = now;
    tail_scheduled = false;
    ++replayed;
  }
  if (tail_scheduled) {
    uint32_t written = 0;
    if (write_fence_only(r, emitted, &written) == RingSubmitStatus::kOk) {
      ring.commit(written);
    } else [[unlikely]] {
      // (cannot happen on an empty ring) the CPU completes them instead
      ring.writeback().write64(ring.fence_slot(), emitted);
      (void)fences.process();
    }
  }
  return replayed;
}

RingSubmitStatus AmdNavi3xKernelRings::test_ib(uint32_t index, ArrayView<uint32_t> memory, uint64_t memory_gpu, uint64_t timeout_us) {
  if (index >= count_) [[unlikely]] return RingSubmitStatus::kBadRing;
  if (memory.size() < kIbTestWords || (memory_gpu & 0xFF) != 0 || (memory_gpu >> 48) != 0) [[unlikely]] return RingSubmitStatus::kBadJob;
  constexpr uint32_t kTestWord = 8, kFenceWord = 10;
  constexpr uint32_t kPreset = 0xCAFEDEAD, kPattern = 0xDEADBEEF, kFenceValue = 1;
  Ring& r = *rings_[index];
  const bool sdma = r.info.kind == KernelRingKind::kSdma;
  // The IB at word 0: WRITE_DATA (DST_SEL 5, write confirm) or the SDMA linear WRITE plus three NOPs.
  const uint64_t test_gpu = memory_gpu + 4ull * kTestWord;
  const uint32_t pattern = kPattern;
  uint32_t ib_words = 0;
  if (sdma) {
    amd_core::AmdCoreSdmaWriter w(memory.first(kTestWord), amd_core::SdmaVersion::k6);
    w.write_linear(test_gpu, ArrayView<const uint32_t>(&pattern, 1));
    w.nop(1);
    w.nop(1);
    w.nop(1);
    if (!w.ok()) [[unlikely]] return RingSubmitStatus::kBadJob;
    ib_words = w.written();
  } else {
    amd_core::AmdCorePm4Writer w(memory.first(kTestWord), amd_core::CpGeneration::kGfx11);
    w.write_memory(test_gpu, ArrayView<const uint32_t>(&pattern, 1));
    if (!w.ok()) [[unlikely]] return RingSubmitStatus::kBadJob;
    ib_words = w.written();
  }
  __atomic_store_n(&memory[kTestWord], kPreset, __ATOMIC_RELEASE);
  __atomic_store_n(&memory[kFenceWord], 0u, __ATOMIC_RELEASE);
  const JobIb ib{memory_gpu, ib_words};
  {
    kernel::ScopedMutex guard(r.lock);
    if (!r.ring->ready()) [[unlikely]] return RingSubmitStatus::kBadRing;
    // (the test may be the first job of a queue programmed again: it switches context, and so does the job after it)
    r.first_job = true;
    uint32_t written = 0;
    const RingSubmitStatus status =
        write_words(r, ArrayView<const JobIb>(&ib, 1), memory_gpu + 4ull * kFenceWord, kFenceValue, false, &written);
    if (status != RingSubmitStatus::kOk) [[unlikely]] return status;
    r.ring->commit(written);
  }
  const uint64_t start = time_.now_us();
  while (__atomic_load_n(&memory[kFenceWord], __ATOMIC_ACQUIRE) != kFenceValue) {
    if (time_.now_us() - start >= timeout_us) [[unlikely]] {
      r.ring->set_ready(false);
      return RingSubmitStatus::kTimeout;
    }
    time_.delay_us(10);
  }
  if (__atomic_load_n(&memory[kTestWord], __ATOMIC_ACQUIRE) != kPattern) [[unlikely]] {
    r.ring->set_ready(false);
    return RingSubmitStatus::kFailed;
  }
  return RingSubmitStatus::kOk;
}

}  // namespace hardware::amd_navi3x
