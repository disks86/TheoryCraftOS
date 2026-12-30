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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"

namespace hardware::amd_navi4x {

namespace {

namespace cs_err {
inline constexpr int kEinval = -22;
}

uint32_t flush_words(const Gfx12Job& j) {
  if (j.vm_flush) {
    // amd_core's 9.7 sequence: base low, base high, write-then-wait, PFP_SYNC_ME on a graphics ring, the LUT write.
    amd_core::RingVmFlush vm = j.vm;
    vm.pfp_sync = !j.compute;
    vm.semaphore = false;
    if (!j.pasid_mapping) vm.pasid_lut_reg = amd_core::kNoRegister;
    return amd_core::ring_vm_flush_words(vm);
  }
  return j.pasid_mapping ? job::kWriteRegWords : 0;
}

bool secure_at(const Gfx12Job& j, uint64_t i) { return i < j.secure.size() && j.secure[i]; }

// The number of places where the SECURE flag changes from one IB to the next (each costs an end and a start).
uint64_t secure_changes(const Gfx12Job& j) {
  uint64_t n = 0;
  for (uint64_t i = 1; i < j.ibs.size(); ++i) n += secure_at(j, i) != secure_at(j, i - 1);
  return n;
}

// The words from after the COND_EXEC count word to the end of the skipped part (the IBs).
uint64_t skipped_words(const Gfx12Job& j) {
  uint64_t n = j.pipeline_sync ? job::kWaitWords : 0;
  n += j.cleaner_shader ? job::kCleanerWords : 0;
  n += flush_words(j);
  n += (!j.compute && j.context_control) ? job::kContextControlWords : 0;
  n += j.memory_sync ? job::kAcquireMemWords : 0;
  n += uint64_t{job::kIbWords} * j.ibs.size();
  if (!j.compute && j.frame_control) n += uint64_t{job::kFrameControlWords} * 2 * (1 + secure_changes(j));
  return n;
}

}  // namespace

uint32_t gfx12_job_words(const Gfx12Job& j) {
  uint64_t n = skipped_words(j);
  n += j.cond_exec ? job::kCondExecWords : 0;
  n += j.user_fence ? job::kReleaseMemWords : 0;
  return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(n);
}

bool gfx12_job_valid(const Gfx12Job& j) {
  for (const amd_core::JobIb& ib : j.ibs) {
    const bool aligned = (ib.address & (job::kIbAlignBytes - 1)) == 0 && (ib.size_words & (job::kIbAlignBytes / 4 - 1)) == 0;
    if (!aligned | (ib.size_words == 0) | (ib.options.vmid > 15)) [[unlikely]] return false;
  }
  if ((j.vm_flush || j.pasid_mapping) && j.vm.vmid > 15) [[unlikely]] return false;
  if (j.pasid_mapping && j.vm.pasid_lut_reg == amd_core::kNoRegister) [[unlikely]] return false;
  if (j.cond_exec && ((j.cond_exec_address & 7) != 0 || skipped_words(j) > job::kCondExecMaxSkip)) [[unlikely]] return false;
  if (j.pipeline_sync && (j.sync_address & 3) != 0) [[unlikely]] return false;
  if (j.user_fence && (j.user_fence_address & 7) != 0) [[unlikely]] return false;
  if (!j.secure.empty() && j.secure.size() != j.ibs.size()) [[unlikely]] return false;
  // A compute ring has no FRAME_CONTROL: a secure IB cannot be honoured there.
  if (j.compute && secure_changes(j) + secure_at(j, 0) != 0) [[unlikely]] return false;
  return true;
}

void emit_gfx12_job(amd_core::AmdCorePm4Writer& w, const Gfx12Job& j) {
  if (!gfx12_job_valid(j)) [[unlikely]] {
    w.refuse();
    return;
  }
  const bool gfx = !j.compute;
  const amd_core::CpEngine engine = gfx ? amd_core::CpEngine::kPfp : amd_core::CpEngine::kMe;
  // COND_EXEC first: everything up to the end of the IBs is skipped when the slot reads 0 (a preempted queue).
  const uint32_t cond_index = j.cond_exec ? w.cond_exec(j.cond_exec_address).value_or(0u) : 0u;
  if (j.pipeline_sync) {
    w.wait_memory(j.sync_address, j.sync_value, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, job::kPipelineSyncInterval, engine);
  }
  // The cleaner shader inside the VM part: after the pipeline sync, before the TLB flush (10.2).
  if (j.cleaner_shader) {
    w.word(amd_core::pm4::type3_header(job::kOpRunCleanerShader, 0, j.compute));
    w.word(0);
  }
  if (j.vm_flush) {
    amd_core::RingVmFlush vm = j.vm;
    vm.pfp_sync = gfx;
    vm.semaphore = false;   // GFXHUB: no invalidation semaphore (9.4 step 1 is MMHUB's)
    if (!j.pasid_mapping) vm.pasid_lut_reg = amd_core::kNoRegister;
    amd_core::emit_ring_vm_flush(w, vm, gfx);
  } else if (j.pasid_mapping) {
    w.write_register(j.vm.pasid_lut_reg, j.vm.pasid, engine);
  }
  if (gfx && j.context_control) w.context_control(j.context_switch);
  if (j.memory_sync) {
    w.word(amd_core::pm4::type3_header(job::kOpAcquireMem, 6, j.compute));
    w.word(0);            // coherence control
    w.word(0xFFFFFFFFu);  // size
    w.word(0x00FFFFFFu);  // size high
    w.word(0);            // base
    w.word(0);            // base high
    w.word(0x0000000Au);  // poll interval
    w.word(job::kAcquireGcr);
  }
  const bool frames = gfx && j.frame_control;
  bool tmz = secure_at(j, 0);
  if (frames) w.frame_control(false, tmz);
  for (uint64_t i = 0; i < j.ibs.size(); ++i) {
    const amd_core::JobIb& ib = j.ibs[i];
    if (frames && secure_at(j, i) != tmz) {
      w.frame_control(true, tmz);
      tmz = !tmz;
      w.frame_control(false, tmz);
    }
    amd_core::IbOptions options = ib.options;
    options.compute = j.compute;
    w.indirect_buffer(ib.address, ib.size_words, options);
  }
  if (frames) w.frame_control(true, tmz);
  if (j.cond_exec) w.patch_cond_exec(cond_index);
  if (j.user_fence) {
    w.release_mem(j.user_fence_address, j.user_fence_value, amd_core::kFenceFlag64Bit | amd_core::kFenceFlagWritebackOnly);
  }
}

bool gfx12_ring_flush(const AmdNavi4xMmio& mmio, uint32_t engine, uint32_t vmid, uint64_t pde, amd_core::RingVmFlush* out) {
  if (vmid >= kHubVmids || engine >= kCpuFlushEngine) [[unlikely]] return false;
  const HubRegisters& h = hub_registers(Hub::kGfx);
  amd_core::RingVmFlush f;
  f.semaphore = false;
  f.req_reg = mmio.word(engine_register(h, h.inv_req0, engine));
  f.ack_reg = mmio.word(engine_register(h, h.inv_ack0, engine));
  f.base_lo_reg = mmio.word(context_register(h.context0_base_lo, h.context0_base_lo, h.context1_base_lo, vmid));
  f.base_hi_reg = mmio.word(context_register(h.context0_base_hi, h.context0_base_lo, h.context1_base_lo, vmid));
  f.engine = engine;
  f.vmid = vmid;
  f.request = invalidate_request(vmid, FlushType::kLegacy);
  f.pde = pde;
  f.pasid_lut_reg = mmio.word(reg::Reg{kIhVmid0Lut.block, kIhVmid0Lut.segment, kIhVmid0Lut.index + vmid});
  const bool missing = (f.req_reg == kNoWord) | (f.ack_reg == kNoWord) | (f.base_lo_reg == kNoWord) | (f.base_hi_reg == kNoWord);
  if (missing) [[unlikely]] return false;
  *out = f;
  return true;
}

// --- the scheduler's ring ----------------------------------------------------------------------------------------------------------------

AmdNavi4xJobRing::AmdNavi4xJobRing(allocators::IAllocator& allocator, AmdNavi4xCpRing& ring, AmdNavi4xMmio& mmio, AmdNavi4xTlb& tlb,
                                   amd_core::AmdCoreCsJobs& jobs, amd_core::AmdCoreVmidManager& vmids, IAmdNavi4xJobDevice& device,
                                   const JobRingConfig& config)
    : allocator_(allocator),
      ring_(ring),
      mmio_(mmio),
      tlb_(tlb),
      jobs_(jobs),
      vmids_(vmids),
      device_(device),
      config_(config),
      vm_fences_(allocator),
      failed_(allocator) {}

AmdNavi4xJobRing::~AmdNavi4xJobRing() { signal_vm_fences(~uint64_t{0}, amd_core::sched_err::kEcanceled); }

uint32_t AmdNavi4xJobRing::pending_vm_fences() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(vm_fences_.count());
}

Optional<uint64_t> AmdNavi4xJobRing::emit_fence_only(uint64_t cookie, int error) {
  if (error != 0) {
    kernel::ScopedMutex guard(lock_);
    if (!failed_.push_back(Failed{cookie, error})) [[unlikely]] return {};   // tried again once memory is back
    __atomic_fetch_add(&refused_, 1, __ATOMIC_RELAXED);
  }
  uint64_t sequence = 0;
  const CpStatus status = ring_.submit_fenced(0, true, &sequence, [](amd_core::AmdCorePm4Writer&) {});
  if (status != CpStatus::kOk) [[unlikely]] {
    if (error != 0) {
      kernel::ScopedMutex guard(lock_);
      (void)failed_.remove_at(failed_.count() - 1);
      __atomic_fetch_sub(&refused_, 1, __ATOMIC_RELAXED);
    }
    return {};   // a full ring: the job stays queued
  }
  return sequence;
}

Optional<uint64_t> AmdNavi4xJobRing::emit(uint64_t cookie, bool cancelled) {
  if (!ring_.initialized()) [[unlikely]] return {};
  if (cancelled) return emit_fence_only(cookie, 0);
  amd_core::AmdCsEmission e(allocator_);
  amd_core::AmdFenceRef wait;
  const uint32_t resets = device_.gpu_reset_counter();
  amd_core::AmdCoreVmidManager::RingAbilities abilities;
  abilities.gds_switch = false;   // GC 12 has no GDS, GWS or OA (17: GDS reported as zero)
  abilities.spm_update = false;   // the streaming monitor is not driven by the kernel rings
  const int prepared = jobs_.prepare(cookie, vmids_, ring_wait_, compute(), resets, abilities, &e, &wait);
  if (prepared == amd_core::sched_err::kEnomem) [[unlikely]] return {};   // tried again at the next run()
  if (prepared != 0) [[unlikely]] return emit_fence_only(cookie, prepared);
  if (wait) return {};   // no VMID free yet: the job is tried again once its fence has signalled

  amd_core::AmdCoreRing* core = ring_.ring();
  amd_core::AmdCoreFences* fences = ring_.fences();
  Gfx12Job j;
  j.compute = compute();
  j.cond_exec = config_.cond_exec && !j.compute;
  j.cond_exec_address = core->slot_address(core->cond_exec_slot());
  // The previous fence is read inside the ring's lock (below): the 3D device's kernel jobs share the ring, so a value read here could
  // be overtaken, and an "equal" wait on an overtaken fence would never end. Sized and checked with the wait in place.
  j.pipeline_sync = e.pipeline_sync;
  j.sync_address = ring_.fence_address();
  const bool new_process = first_ || e.pasid != last_pasid_;
  j.cleaner_shader = config_.cleaner_shader && config_.enforce_isolation && new_process;
  j.vm_flush = e.vm.vm_flush;
  j.pasid_mapping = e.vm.pasid_mapping;
  if ((j.vm_flush || j.pasid_mapping) && !gfx12_ring_flush(mmio_, config_.flush_engine, e.vmid, e.pd_address, &j.vm)) [[unlikely]] {
    return emit_fence_only(cookie, cs_err::kEinval);
  }
  j.vm.pasid = e.pasid;
  j.context_control = !j.compute;
  const bool context_switch = first_ || e.pd_address != last_vm_;
  j.context_switch = context_switch;
  j.memory_sync = e.memory_sync;
  j.ibs = e.ibs.view();
  j.frame_control = !j.compute;
  j.secure = e.secure.view();
  j.user_fence = e.user_fence;
  j.user_fence_address = e.user_fence_address;
  j.user_fence_value = e.user_fence_value;
  if (!gfx12_job_valid(j)) [[unlikely]] return emit_fence_only(cookie, cs_err::kEinval);

  // The VM fence must exist before the frame goes out: it is signalled when the job's ring fence is seen.
  amd_core::AmdFenceRef vm_fence;
  if (e.vm.emits_fence()) {
    vm_fence = amd_core::AmdFenceRef::make(allocator_);
    if (!vm_fence) [[unlikely]] return {};
  }
  {
    // Room for the failure record first, so that a refused frame can never finish as if it had run.
    kernel::ScopedMutex guard(lock_);
    if (!failed_.reserve(failed_.count() + 1)) [[unlikely]] return {};
  }
  uint64_t sequence = 0;
  const uint32_t words = gfx12_job_words(j);
  const bool sync = j.pipeline_sync;
  uint64_t kernel_jobs = 0;
  const CpStatus status = ring_.submit_fenced(words, true, &sequence, [&](amd_core::AmdCorePm4Writer& w) {
    // Under the ring's lock: this job's number is taken, so the one before it is the ring's previous fence, and a kernel job of the 3D
    // device (which counts itself under the same lock) is either before this job or after it.
    const uint64_t previous = fences->last_emitted() - 1;
    j.pipeline_sync = sync && previous != 0;
    j.sync_value = static_cast<uint32_t>(previous);
    kernel_jobs = ring_.kernel_jobs();
    j.context_switch = context_switch || kernel_jobs != last_kernel_jobs_;
    emit_gfx12_job(w, j);
  });
  if (status == CpStatus::kFull) return {};
  if (status != CpStatus::kOk) [[unlikely]] {
    // A frame larger than half the ring is refused before anything is reserved: the job fails behind a fence of its own.
    if (sequence == 0) return status == CpStatus::kBadConfig ? emit_fence_only(cookie, cs_err::kEinval) : Optional<uint64_t>();
    // Otherwise submit_fenced() published the fence alone in place of the refused frame: that fence retires the job, which fails.
    {
      kernel::ScopedMutex guard(lock_);
      (void)failed_.push_back(Failed{cookie, cs_err::kEinval});   // cannot fail: reserved above (only emit() adds records)
      __atomic_fetch_add(&refused_, 1, __ATOMIC_RELAXED);
    }
    return sequence;
  }
  if (vm_fence) {
    kernel::ScopedMutex guard(lock_);
    // Without the record the fence could never be signalled: the VM part is then reported as not flushed (the VMID forgets the
    // flush and the next job of this VM flushes again), which is always safe.
    if (!vm_fences_.push_back(VmFence{sequence, vm_fence})) [[unlikely]] vm_fence = amd_core::AmdFenceRef();
  }
  if (j.pasid_mapping) tlb_.record_pasid(Hub::kGfx, e.vmid, static_cast<uint16_t>(e.pasid));
  if (j.cleaner_shader) __atomic_fetch_add(&cleaner_runs_, 1, __ATOMIC_RELAXED);
  jobs_.emitted(cookie, vmids_, vm_fence, resets);
  first_ = false;
  last_kernel_jobs_ = kernel_jobs;
  last_vm_ = e.pd_address;
  last_pasid_ = e.pasid;
  return sequence;
}

void AmdNavi4xJobRing::signal_vm_fences(uint64_t up_to, int error) {
  // Signalled outside the lock: a fence's callbacks may reach other schedulers.
  List<amd_core::AmdFenceRef> done(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    uint32_t taken = 0;
    for (const VmFence& f : vm_fences_) {
      if (f.sequence > up_to) break;
      if (!done.push_back(f.fence)) [[unlikely]] break;
      ++taken;
    }
    for (uint32_t i = 0; i < taken; ++i) vm_fences_.remove_at(0);
  }
  for (const amd_core::AmdFenceRef& fence : done) fence->signal(error);
}

uint64_t AmdNavi4xJobRing::signalled() {
  amd_core::AmdCoreFences* fences = ring_.fences();
  if (!fences) [[unlikely]] return 0;
  const uint64_t last = fences->process();
  signal_vm_fences(last, 0);
  return last;
}

void AmdNavi4xJobRing::force_completion() {
  ring_.force_completion();   // the fence memory too: the jobs emitted again sync on it (15.4)
  signal_vm_fences(~uint64_t{0}, amd_core::sched_err::kEcanceled);
  first_ = true;   // the next job switches the context and flushes as on a new ring
}

void AmdNavi4xJobRing::finished(uint64_t cookie, int error) {
  int result = error;
  {
    kernel::ScopedMutex guard(lock_);
    for (uint32_t i = 0; i < failed_.count(); ++i) {
      if (failed_[i].cookie != cookie) continue;
      if (result == 0) result = failed_[i].error;
      failed_.remove_at(i);
      break;
    }
  }
  jobs_.finished(cookie, result);
}

}  // namespace hardware::amd_navi4x
