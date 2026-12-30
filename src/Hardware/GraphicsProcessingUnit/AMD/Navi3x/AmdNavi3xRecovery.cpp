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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"

namespace hardware::amd_navi3x {

namespace {
constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr int kEnodev = -19, kEnodata = -61, kEtime = -62;
}  // namespace

// --- the platform ------------------------------------------------------------------------------------------------------------------------

Optional<RecoveryReport> AmdNavi3xRecovery::check() {
  if (lost()) return {};
  rings_.process();
  const Optional<uint32_t> hung = rings_.find_hung();
  if (!hung) return {};
  return run(amd_core::RecoveryTrigger::kJobTimeout, hung);
}

RecoveryReport AmdNavi3xRecovery::recover(amd_core::RecoveryTrigger trigger) { return run(trigger, rings_.find_hung()); }

RecoveryReport AmdNavi3xRecovery::run(amd_core::RecoveryTrigger trigger, Optional<uint32_t> ring) {
  kernel::ScopedMutex guard(lock_);
  RecoveryReport report;
  report.trigger = trigger;
  if (lost()) [[unlikely]] {
    report.result.level = amd_core::RecoveryLevel::kNone;
    return report;
  }
  hung_ = ring.value_or(kNone);
  guilty_ = hung_ != kNone ? rings_.guilty(hung_).value_or(0) : 0;
  vram_lost_now_ = false;
  ib_failures_ = 0;
  // The guilty job fails whatever level recovers (its waves killed, or left out of the queue programmed again). A CS job gets ENODATA
  // from its scheduler, what it finishes with when soft recovery stops its waves (AmdgpuCore.md 10.6).
  guilty_vmid_ = Optional<uint32_t>();
  if (guilty_ != 0) {
    (void)rings_.mark_failed(hung_, guilty_);
    if (schedulers_ != nullptr && rings_.scheduled_job(hung_, guilty_)) {
      guilty_vmid_ = schedulers_->vmid_of(hung_, guilty_);
      schedulers_->set_guilty(hung_, guilty_, kEnodata);
    }
  }
  report.result = core_.recover(trigger, method_);
  report.ring = hung_;
  report.guilty = guilty_;
  report.ib_test_failures = ib_failures_;
  if (!report.result.recovered) [[unlikely]] {
    device_lost();
  } else if (report.result.level == amd_core::RecoveryLevel::kSoftRecovery) {
    // The ring was never stopped; its fault mark is cleared.
    rings_.restart(hung_, false);
  }
  __atomic_add_fetch(&recoveries_, 1u, __ATOMIC_RELAXED);
  hung_ = kNone;
  guilty_ = 0;
  guilty_vmid_ = Optional<uint32_t>();
  return report;
}

bool AmdNavi3xRecovery::soft_recovery_possible() {
  const KernelRingInfo* info = hung_ != kNone ? rings_.info(hung_) : nullptr;
  return info != nullptr && guilty_ != 0 && info->kind != KernelRingKind::kSdma && engines_.soft_recovery_supported();
}

bool AmdNavi3xRecovery::guilty_fence_signaled() {
  amd_core::AmdCoreFences* fences = hung_ != kNone ? rings_.fences(hung_) : nullptr;
  return fences != nullptr && guilty_ != 0 && fences->process() >= guilty_;
}

bool AmdNavi3xRecovery::reset_level(bool soft) {
  if (hung_ == kNone) [[unlikely]] return false;
  rings_.stop_all();
  if (schedulers_ != nullptr) {
    schedulers_->freeze_all();
    // A queue reset kills the guilty job: it is not run again (ETIME).
    if (guilty_vmid_) schedulers_->set_guilty(hung_, guilty_, kEtime);
  }
  uint32_t affected = 0;
  const bool ok = soft ? engines_.soft_reset(hung_, &affected) : engines_.reset_queue(hung_, &affected);
  // A failure leaves every ring stopped for the next level.
  if (!ok) [[unlikely]] return false;
  restart_after(affected);
  return true;
}

bool AmdNavi3xRecovery::reset_queue() { return reset_level(false); }
bool AmdNavi3xRecovery::soft_reset_ip() { return reset_level(true); }

void AmdNavi3xRecovery::restart_after(uint32_t affected) {
  for (uint32_t i = 0; i < rings_.count(); ++i) {
    if ((affected >> i & 1u) == 0) {
      rings_.restart(i, false);
      if (schedulers_ != nullptr) schedulers_->restart(i, false, true);
      continue;
    }
    amd_core::AmdCoreFences* fences = rings_.fences(i);
    // The guilty job is left out only while it is still the oldest unfinished one.
    const bool skip = i == hung_ && guilty_ != 0 && fences != nullptr && fences->process() < guilty_;
    (void)rings_.resubmit(i, skip);
    rings_.restart(i, true);
    // (after the kernel's own jobs: the scheduler's jobs get new sequences behind them)
    if (schedulers_ != nullptr) schedulers_->restart(i, true, true);
  }
}

void AmdNavi3xRecovery::stop_schedulers() {
  rings_.stop_all();
  if (schedulers_ != nullptr) schedulers_->freeze_all();
}

void AmdNavi3xRecovery::mark_guilty_job() {
  if (schedulers_ != nullptr && guilty_vmid_) schedulers_->blame(hung_, guilty_);
}

void AmdNavi3xRecovery::vram_lost() {
  vram_lost_now_ = true;
  __atomic_add_fetch(&vram_lost_count_, 1u, __ATOMIC_RELAXED);
  engines_.vram_lost();
}

bool AmdNavi3xRecovery::run_ib_tests() {
  uint64_t gpu = 0;
  const ArrayView<uint32_t> memory = engines_.ib_test_memory(&gpu);
  if (memory.size() < AmdNavi3xKernelRings::kIbTestWords) [[unlikely]] return false;
  // Every ring is tested, so that each one that fails is marked not ready (10.10).
  for (uint32_t i = 0; i < rings_.count(); ++i) ib_failures_ += rings_.test_ib(i, memory, gpu) != RingSubmitStatus::kOk;
  return ib_failures_ == 0;
}

void AmdNavi3xRecovery::restart_schedulers(bool resubmit_innocent) {
  // After lost VRAM the unfinished jobs' IBs and buffers are gone: they fail rather than run on whatever the memory now holds.
  // (the full reset forgot every VMID's page table: each VM flushes again)
  if (schedulers_ != nullptr) schedulers_->reset_vmids();
  if (vram_lost_now_ || !resubmit_innocent) {
    for (uint32_t i = 0; i < rings_.count(); ++i) {
      rings_.force_completion(i);
      rings_.restart(i, true);
      // The CS jobs are emitted as fences only (their VRAM-lost counter is old) or cancelled.
      if (schedulers_ != nullptr) schedulers_->restart(i, true, resubmit_innocent);
    }
    return;
  }
  restart_after(rings_.count() >= 32 ? 0xFFFFFFFFu : (1u << rings_.count()) - 1);
}

void AmdNavi3xRecovery::device_lost() {
  rings_.stop_all();
  for (uint32_t i = 0; i < rings_.count(); ++i) rings_.force_completion(i);
  if (schedulers_ != nullptr) schedulers_->kill(kEnodev);
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
}

// --- the engines -------------------------------------------------------------------------------------------------------------------------

AmdNavi3xRecoveryEngines::~AmdNavi3xRecoveryEngines() {
  if (page_.valid()) (void)device_.memory().release(page_);
}

bool AmdNavi3xRecoveryEngines::init() {
  if (config_.chip == nullptr || config_.reset_host == nullptr) [[unlikely]] return false;
  if (page_.valid()) return true;
  return device_.memory().allocate(kGpuPageBytes, &page_) == MemoryStatus::kOk;
}

ArrayView<uint32_t> AmdNavi3xRecoveryEngines::ib_test_memory(uint64_t* gpu) {
  ArrayView<uint32_t> words;
  if (!page_.valid() || !page_.cpu.try_cast<uint32_t>(&words) || words.size() < AmdNavi3xKernelRings::kIbTestWords) [[unlikely]] {
    return ArrayView<uint32_t>();
  }
  *gpu = page_.gpu;
  return words.first(AmdNavi3xKernelRings::kIbTestWords);
}

void AmdNavi3xRecoveryEngines::kill_waves(uint32_t vmid) {
  AmdNavi3xGcBlock* gc = device_.gc_block();
  if (gc == nullptr) [[unlikely]] return;
  // SQ_CMD CMD 3 (kill), MODE 1 (broadcast), CHECK_VMID 1, VM_ID, inside RLC safe mode (AmdgpuCore.md 15.2 level 1; the GC 11 fields of
  // Navi3x.KernelRegisters.md).
  using S = reg::gc::SqCmd;
  RlcSafeMode safe(gc->gc(), time_);
  if (!safe.entered()) [[unlikely]] return;
  const uint32_t value = 3u << S::kCmd.shift | 1u << S::kMode.shift | 1u << S::kCheckVmid.shift | (vmid & 0xFu) << S::kVmId.shift;
  gc->gc().write<S>(value);
}

Optional<uint32_t> AmdNavi3xRecoveryEngines::gc_ring(uint32_t ring) {
  AmdNavi3xGcBlock* gc = device_.gc_block();
  amd_core::AmdCoreRing* target = rings_.ring(ring);
  if (gc == nullptr || target == nullptr) [[unlikely]] return {};
  for (uint32_t i = 0; i < gc->ring_count(); ++i)
    if (gc->ring(i) == target) return i;
  return {};
}

uint32_t AmdNavi3xRecoveryEngines::to_kernel_bits(uint32_t gc_bits) {
  AmdNavi3xGcBlock* gc = device_.gc_block();
  uint32_t out = 0;
  if (gc == nullptr) [[unlikely]] return 0;
  for (uint32_t k = 0; k < rings_.count(); ++k) {
    for (uint32_t i = 0; i < gc->ring_count(); ++i) {
      if ((gc_bits >> i & 1u) != 0 && gc->ring(i) == rings_.ring(k)) out |= 1u << k;
    }
  }
  return out;
}

bool AmdNavi3xRecoveryEngines::reset_queue(uint32_t ring, uint32_t* affected) {
  *affected = 0;
  const KernelRingInfo* info = rings_.info(ring);
  if (info == nullptr) [[unlikely]] return false;
  if (info->kind == KernelRingKind::kSdma) {
    AmdNavi3xSdmaBlock* sdma = device_.sdma_block();
    if (sdma == nullptr) [[unlikely]] return false;
    *affected = 1u << ring;
    return sdma->reset_queue(info->pipe);
  }
  const Optional<uint32_t> index = gc_ring(ring);
  if (!index) [[unlikely]] return false;
  uint32_t bits = 0;
  const bool ok = device_.gc_block()->reset_ring(*index, &bits);
  *affected = to_kernel_bits(bits);
  return ok;
}

bool AmdNavi3xRecoveryEngines::soft_reset(uint32_t ring, uint32_t* affected) {
  *affected = 0;
  const KernelRingInfo* info = rings_.info(ring);
  if (info == nullptr) [[unlikely]] return false;
  if (info->kind == KernelRingKind::kSdma) {
    AmdNavi3xSdmaBlock* sdma = device_.sdma_block();
    if (sdma == nullptr) [[unlikely]] return false;
    *affected = 1u << ring;
    return sdma->soft_reset(info->pipe);
  }
  AmdNavi3xGcBlock* gc = device_.gc_block();
  if (gc == nullptr) [[unlikely]] return false;
  const bool ok = gc->soft_reset();
  // Every kernel CP queue was taken down and programmed again by the 7.3 step 14 list.
  *affected = to_kernel_bits(gc->ring_count() >= 32 ? 0xFFFFFFFFu : (1u << gc->ring_count()) - 1);
  if (!ok) [[unlikely]] return false;
  // 15.4 step 10: the soft reset also stopped the scheduler's queues; the MES resumes them.
  AmdNavi3xMesBlock* mes = device_.mes_block();
  if (mes != nullptr && mes->running() && mes->mes() != nullptr) {
    if (mes->mes()->resume_all() != amd_core::MesStatus::kOk) [[unlikely]] return false;
  }
  return true;
}

bool AmdNavi3xRecoveryEngines::reset_chip(amd_core::ResetMethod method) {
  AmdNavi3xSmu* smu = device_.smu();
  AmdNavi3xNbio* nbio = device_.nbio();
  uint32_t memsize_word = 0;
  if (smu == nullptr || nbio == nullptr || config_.reset_host == nullptr || !nbio->word(nbio->registers().memsize, &memsize_word)) [[unlikely]] {
    reset_status_ = ResetStatus::kNotSupported;
    return false;
  }
  // 15.9: the PMFW is told before the reset; a back end without the message still resets.
  (void)smu->prepare_for_reset();
  reset_status_ = smu->reset(method, false, mmio_, *config_.reset_host, memsize_word);
  return reset_status_ == ResetStatus::kOk;
}

}  // namespace hardware::amd_navi3x
