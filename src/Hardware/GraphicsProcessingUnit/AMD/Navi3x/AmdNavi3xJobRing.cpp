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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xJobRing.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"

namespace hardware::amd_navi3x {

namespace {
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
}  // namespace

AmdNavi3xJobRing::AmdNavi3xJobRing(allocators::IAllocator& allocator, AmdNavi3xKernelRings& rings, AmdNavi3xGc& gc, AmdNavi3xHub* gfxhub,
                                   amd_core::AmdCoreCsJobs& jobs, amd_core::AmdCoreVmidManager& vmids, IJobRingDevice& device,
                                   const JobRingConfig& config)
    : allocator_(allocator),
      rings_(rings),
      gc_(gc),
      gfxhub_(gfxhub),
      jobs_(jobs),
      vmids_(vmids),
      device_(device),
      config_(config),
      emission_(allocator),
      ibs_(allocator),
      emitted_(allocator),
      vm_fences_(allocator),
      failed_(allocator) {
  const KernelRingInfo* info = rings_.info(config_.kernel_ring);
  kind_ = info != nullptr ? info->kind : KernelRingKind::kGfx;
  // 9.5 step 5 (the PASID lookup table) has no register index in the document, and it names no SPM VMID register: the VMID manager is
  // told the ring cannot emit either. The GDS switch is a CP-ring piece (11.4).
  abilities_.vm_flush = true;
  abilities_.pasid_mapping = false;
  abilities_.spm_update = false;
  abilities_.gds_switch = kind_ != KernelRingKind::kSdma;
  abilities_.compute_vm_bug = false;
}

AmdNavi3xJobRing::~AmdNavi3xJobRing() {
  // Nobody may wait forever on a VM fence of a ring that is going away.
  signal_vm_fences(~uint64_t{0}, job_ring::kEcanceled);
}

// --- the frame ---------------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xJobRing::build(uint32_t* words) {
  const amd_core::AmdCsEmission& e = emission_;
  const bool sdma = kind_ == KernelRingKind::kSdma;
  const bool compute = kind_ == KernelRingKind::kCompute;
  if (e.ibs.count() == 0 || e.vmid > 15) [[unlikely]] return false;
  // A flush needs the hub (and the ring's engine, which is the kernel's own one past 16).
  if (e.vm.vm_flush && (gfxhub_ == nullptr || config_.vm_engine >= kDriverEngine)) [[unlikely]] return false;
  ibs_.clear();
  if (!ibs_.reserve(e.ibs.count())) [[unlikely]] return false;
  for (size_t i = 0; i < e.ibs.count(); ++i) {
    const amd_core::JobIb& in = e.ibs[i];
    JobIb ib;
    ib.gpu = in.address;
    ib.words = in.size_words;
    ib.preemptible = in.options.preemptible;
    ib.secure = i < e.secure.count() && e.secure[i];
    // A compute ring has no TMZ frame (10.5 step 4 is a gfx packet): a secure compute IB cannot be carried. An SDMA INDIRECT has no TMZ
    // bit either; its copies carry their own (as the reference driver, the flag is not used there).
    if (compute && ib.secure) [[unlikely]] return false;
    if (sdma) ib.secure = false;
    if (!ibs_.push_back(ib)) [[unlikely]] return false;
  }
  if (sdma) {
    for (const JobIb& ib : ibs_) {
      // (10.7: an INDIRECT takes a 32-byte aligned IB; its size limit is checked by the packet writer)
      if ((ib.gpu & 31) != 0) [[unlikely]] return false;
    }
    const uint64_t n = uint64_t{job_ring::kSdmaFixedWords} + uint64_t{job_ring::kSdmaPerIbWords} * ibs_.count();
    if (n > 0xFFFFFFFFull) [[unlikely]] return false;
    *words = static_cast<uint32_t>(n);
    return true;
  }
  // The GDS switch words (11.4), written verbatim after the VM switch.
  gds_count_ = 0;
  if (e.vm.gds_switch) {
    state::GdsAllocation gds;
    gds.gds_base = e.resources.gds_base;
    gds.gds_size = e.resources.gds_size;
    gds.gws_base = e.resources.gws_base;
    gds.gws_size = e.resources.gws_size;
    gds.oa_base = e.resources.oa_base;
    gds.oa_size = e.resources.oa_size;
    amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(gds_words_, job_ring::kGdsSwitchWords), amd_core::CpGeneration::kGfx11);
    if (!state::emit_gds_switch(gc_, w, e.vmid, gds)) [[unlikely]] return false;
    gds_count_ = w.written();
  }
  GfxJob& j = job_;
  j = GfxJob();
  j.compute = compute;
  if (e.vm.vm_flush) {
    j.hub = gfxhub_;
    j.vm_engine = config_.vm_engine;
    j.pde = e.pd_address;
    j.vm_semaphore = false;   // GFXHUB takes no semaphore (9.5)
  }
  j.vm_extra = ArrayView<const uint32_t>(gds_words_, gds_count_);
  j.pipeline_sync = e.pipeline_sync;
  j.vmid = e.vmid;
  j.ibs = ibs_.view();
  j.per_ib_secure = !compute;
  j.memory_sync = e.memory_sync;
  // F32 firmware keeps the draw-engine metadata in the CSA; without one (no CP_GFX_SHADOW chunk) there is no record to write (status file).
  j.f32_firmware = !compute && config_.f32_firmware && e.csa_va != 0;
  j.csa_gpu = e.csa_va;
  j.gds_backup_gpu = e.gds_va;
  j.set_gds_max_wave_id = compute && e.reset_gds_max_wave;
  j.gds_max_wave_id = config_.gds_max_wave_id;
  j.user_fence = e.user_fence;
  j.user_fence_gpu = e.user_fence_address;
  j.user_fence_value = e.user_fence_value;
  // (10.5 step 6 has no write-back-only form on GC 11: the TC_WB_NOT_INVALIDATE request changes nothing in the RELEASE_MEM)
  j.fence_flags = amd_core::kFenceFlagInterrupt | (e.fence_writeback_only ? amd_core::kFenceFlagWritebackOnly : 0);
  // The context switch is counted in job_words() whatever it is; the fence fields are filled in write_pm4.
  *words = job_words(j);
  return *words != 0xFFFFFFFFu;
}

bool AmdNavi3xJobRing::write_pm4(const RingFrameContext& context, amd_core::AmdCorePm4Writer& w) {
  if (frame_ == Frame::kFenceOnly) {
    w.release_mem(context.fence_gpu, context.sequence, amd_core::kFenceFlagInterrupt);
    return w.ok();
  }
  GfxJob& j = job_;
  j.pipeline_sync = j.pipeline_sync && context.previous != 0;
  j.previous_fence_gpu = context.fence_gpu;
  j.previous_sequence = lo32(context.previous);
  // CONTEXT_CONTROL loads the whole state on the ring's first job and whenever the process (its page directory) changes.
  const bool changed = !have_last_pd_ || last_pd_ != emission_.pd_address;
  j.context_switch = context.first_job || changed;
  j.fence_gpu = context.fence_gpu;
  j.sequence = context.sequence;
  return emit_job(gc_, w, j) == SubmitStatus::kOk;
}

bool AmdNavi3xJobRing::write_sdma(const RingFrameContext& context, amd_core::AmdCoreSdmaWriter& w) {
  if (frame_ == Frame::kFenceOnly) {
    w.fence(context.fence_gpu, context.sequence, false, true);
    return w.ok();
  }
  const amd_core::AmdCsEmission& e = emission_;
  if (e.vm.vm_flush) {
    if (gfxhub_ == nullptr || !gfxhub_->emit_vm_flush(w, config_.vm_engine, e.vmid, e.pd_address)) [[unlikely]] return false;
  }
  if (e.pipeline_sync && context.previous != 0) w.pipeline_sync(context.fence_gpu, lo32(context.previous));
  for (const JobIb& ib : ibs_) w.indirect(ib.gpu, ib.words, e.vmid);
  if (e.user_fence) {
    if ((e.user_fence_address & 7) != 0 || e.user_fence_address == 0) [[unlikely]] return false;
    w.fence(e.user_fence_address, e.user_fence_value, true, false);
  }
  w.fence(context.fence_gpu, context.sequence, false, true);
  return w.ok();
}

// --- ISchedulerRing ----------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xJobRing::record(uint64_t cookie, uint64_t sequence, uint32_t vmid) {
  kernel::ScopedMutex guard(lock_);
  Emitted entry;
  entry.cookie = cookie;
  entry.sequence = sequence;
  entry.vmid = vmid;
  return emitted_.push_back(entry);
}

Optional<uint64_t> AmdNavi3xJobRing::emit_fence_only(uint64_t cookie, int error) {
  frame_ = Frame::kFenceOnly;
  uint64_t sequence = 0;
  if (rings_.submit_frame(config_.kernel_ring, job_ring::kFenceOnlyWords, *this, &sequence) != RingSubmitStatus::kOk) {
    // (tried again at the next run(), with the same outcome for the job)
    return {};
  }
  {
    kernel::ScopedMutex guard(lock_);
    Failed failed;
    failed.cookie = cookie;
    failed.error = error;
    // (out of memory: the job then finishes with the scheduler's error, still without having run its IBs)
    (void)failed_.push_back(failed);
  }
  (void)record(cookie, sequence, 0);
  __atomic_add_fetch(&refused_, 1u, __ATOMIC_RELAXED);
  return sequence;
}

Optional<uint64_t> AmdNavi3xJobRing::emit(uint64_t cookie, bool cancelled) {
  const uint32_t reset_counter = device_.gpu_reset_counter();
  if (cancelled) {
    // A guilty context or lost VRAM (AmdCoreScheduler::restart): the fence only, no IBs.
    frame_ = Frame::kFenceOnly;
    uint64_t sequence = 0;
    if (rings_.submit_frame(config_.kernel_ring, job_ring::kFenceOnlyWords, *this, &sequence) != RingSubmitStatus::kOk) return {};
    (void)record(cookie, sequence, 0);
    jobs_.emitted(cookie, vmids_, amd_core::AmdFenceRef(), reset_counter);
    return sequence;
  }
  amd_core::AmdFenceRef wait;
  const int prepared = jobs_.prepare(cookie, vmids_, ring_wait_, kind_ == KernelRingKind::kCompute, reset_counter, abilities_, &emission_, &wait);
  if (prepared != 0) [[unlikely]] return emit_fence_only(cookie, prepared);
  if (wait) {
    // No VMID yet: tried again at the next run() (the fence it waits for retires a job of some ring).
    __atomic_add_fetch(&vmid_waits_, 1u, __ATOMIC_RELAXED);
    return {};
  }
  uint32_t words = 0;
  if (!build(&words) || !rings_.words_fit(config_.kernel_ring, words)) [[unlikely]] return emit_fence_only(cookie, job_ring::kEinval);
  frame_ = Frame::kJob;
  uint64_t sequence = 0;
  const RingSubmitStatus status = rings_.submit_frame(config_.kernel_ring, words, *this, &sequence);
  if (status == RingSubmitStatus::kBadJob) [[unlikely]] return emit_fence_only(cookie, job_ring::kEinval);
  if (status != RingSubmitStatus::kOk) return {};
  amd_core::AmdFenceRef vm_fence;
  if (emission_.vm.emits_fence()) {
    vm_fence = amd_core::AmdFenceRef::make(allocator_);
    if (vm_fence) {
      kernel::ScopedMutex guard(lock_);
      VmFence entry;
      entry.sequence = sequence;
      entry.fence = vm_fence;
      // (out of memory: the VMID manager is told nothing was flushed, so the next job flushes again)
      if (!vm_fences_.push_back(entry)) [[unlikely]] vm_fence = amd_core::AmdFenceRef();
    }
  }
  {
    kernel::ScopedMutex guard(lock_);
    last_pd_ = emission_.pd_address;
    have_last_pd_ = true;
  }
  (void)record(cookie, sequence, emission_.vmid);
  jobs_.emitted(cookie, vmids_, vm_fence, reset_counter);
  return sequence;
}

void AmdNavi3xJobRing::signal_vm_fences(uint64_t up_to, int error) {
  // The fences are signalled outside the lock (their callbacks may take other locks).
  amd_core::AmdFenceRef ready[8];
  for (;;) {
    uint32_t n = 0;
    {
      kernel::ScopedMutex guard(lock_);
      while (n < 8 && vm_fences_.count() != 0 && vm_fences_[0].sequence <= up_to) {
        ready[n++] = static_cast<amd_core::AmdFenceRef&&>(vm_fences_[0].fence);
        (void)vm_fences_.remove_at(0);
      }
    }
    for (uint32_t i = 0; i < n; ++i) {
      ready[i]->signal(error);
      ready[i] = amd_core::AmdFenceRef();
    }
    if (n < 8) return;
  }
}

uint64_t AmdNavi3xJobRing::signalled() {
  {
    kernel::ScopedMutex guard(lock_);
    if (frozen_) return frozen_value_;
  }
  amd_core::AmdCoreFences* fences = rings_.fences(config_.kernel_ring);
  if (fences == nullptr) [[unlikely]] return 0;
  const uint64_t done = fences->process();
  {
    kernel::ScopedMutex guard(lock_);
    last_signalled_ = done;
  }
  signal_vm_fences(done, 0);
  return done;
}

void AmdNavi3xJobRing::force_completion() {
  // The queue was programmed again (or the device reset): no emitted sequence of this ring will run. The scheduler emits its jobs again
  // with new sequences, or fails them; the VM parts they carried never ran.
  signal_vm_fences(~uint64_t{0}, job_ring::kEcanceled);
  kernel::ScopedMutex guard(lock_);
  emitted_.clear();
  have_last_pd_ = false;
  frozen_ = false;
}

void AmdNavi3xJobRing::finished(uint64_t cookie, int error) {
  int result = error;
  {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = 0; i < failed_.count(); ++i) {
      if (failed_[i].cookie != cookie) continue;
      // The ring's own refusal wins over a clean retirement (the job never ran).
      result = error != 0 ? error : failed_[i].error;
      (void)failed_.remove_at(i);
      break;
    }
    for (uint64_t i = 0; i < emitted_.count(); ++i) {
      if (emitted_[i].cookie != cookie) continue;
      (void)emitted_.remove_at(i);
      break;
    }
  }
  jobs_.finished(cookie, result);
}

void AmdNavi3xJobRing::freeze() {
  amd_core::AmdCoreFences* fences = rings_.fences(config_.kernel_ring);
  const uint64_t done = fences != nullptr ? fences->process() : 0;
  kernel::ScopedMutex guard(lock_);
  if (frozen_) return;
  frozen_ = true;
  frozen_value_ = done;
}

void AmdNavi3xJobRing::thaw() {
  kernel::ScopedMutex guard(lock_);
  frozen_ = false;
}

bool AmdNavi3xJobRing::frozen() const {
  kernel::ScopedMutex guard(lock_);
  return frozen_;
}

Optional<AmdNavi3xJobRing::InFlight> AmdNavi3xJobRing::oldest() const {
  kernel::ScopedMutex guard(lock_);
  if (emitted_.count() == 0) return {};
  InFlight out;
  out.sequence = emitted_[0].sequence;
  out.vmid = emitted_[0].vmid;
  return out;
}

Optional<uint32_t> AmdNavi3xJobRing::vmid_of(uint64_t sequence) const {
  kernel::ScopedMutex guard(lock_);
  for (const Emitted& entry : emitted_) {
    if (entry.sequence == sequence) return entry.vmid;
  }
  return {};
}

uint32_t AmdNavi3xJobRing::pending_vm_fences() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(vm_fences_.count());
}

uint32_t AmdNavi3xJobRing::in_flight() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(emitted_.count());
}

}  // namespace hardware::amd_navi3x
