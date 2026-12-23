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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVceBridge.hpp"

namespace hardware::amd_video {

namespace {

// The command words AmdVce3Ring frames a job with are those of 10.5.
static_assert(AmdVce3Ring::kCmdNoOp == enc::kNoOp && AmdVce3Ring::kCmdEnd == enc::kEnd && AmdVce3Ring::kCmdIb == enc::kIb);
static_assert(AmdVce3Ring::kCmdFence == enc::kFence && AmdVce3Ring::kCmdTrap == enc::kTrap && AmdVce3Ring::kCmdIbVm == enc::kIbVm);
// Its ring registers are those of the unit's VCE 3 header.
static_assert(AmdVideoVceEncodeBridge::kRptrRegister == 0x8063 && AmdVideoVceEncodeBridge::kWptrRegister == 0x8064);

// The arguments that follow a command word of a job AmdVce3Ring frames; -1 for a word it never writes.
int arguments(uint32_t command) {
  switch (command) {
    case enc::kNoOp:
    case enc::kEnd:
    case enc::kTrap: return 0;
    case enc::kFence: return 3;
    case enc::kIbVm: return 4;
    default: return -1;
  }
}

}  // namespace

bool vce_vm_mode(Chip chip) {
  switch (chip) {
    case Chip::Stoney:
    case Chip::Polaris10:
    case Chip::Polaris11:
    case Chip::Polaris12:
    case Chip::VegaM: return true;
    default: return vce_model(chip_video(chip).vce) == VceModel::Vce40;
  }
}

bool vce_hw_config_allowed(Chip chip) { return chip == Chip::Kaveri || chip == Chip::Mullins || chip == Chip::Carrizo; }

uint32_t AmdVideoVceEncodeBridge::packet_dwords(ArrayView<const uint32_t> ib) {
  uint64_t idx = 0;
  while (idx < ib.size()) {
    const uint32_t bytes = ib[idx];
    if (bytes == 0) break;   // the padding starts
    if (bytes < 8 || (bytes & 3u) != 0 || bytes / 4 > ib.size() - idx) [[unlikely]] return 0;
    idx += bytes / 4;
  }
  for (const uint32_t padding : ib.subview(idx, ib.size() - idx)) {
    if (padding != 0) [[unlikely]] return 0;
  }
  return static_cast<uint32_t>(idx);
}

BridgeStatus AmdVideoVceEncodeBridge::init(allocators::IAllocator& allocator, const AmdVideoVceBridgeConfig& config) {
  if (initialized_ || !config.ring || config.job_timeout_us == 0 || config.model == VceModel::None) [[unlikely]] return BridgeStatus::BadConfig;
  const RingFlavor flavor = config.vm_mode ? RingFlavor::VceVm : RingFlavor::Vce;
  if (config.ring->flavor() != flavor || config.ring->kind() != RingKind::Encode) [[unlikely]] return BridgeStatus::BadConfig;
  // 8.3: VCE 1.0 and 2.0 have no VM mode; VCE 4 has nothing else.
  const bool old = config.model == VceModel::Vce10 || config.model == VceModel::Vce20;
  if ((config.vm_mode && old) || (!config.vm_mode && config.model == VceModel::Vce40)) [[unlikely]] return BridgeStatus::BadConfig;
  if (!config.vm_mode && !config.resolver) [[unlikely]] return BridgeStatus::BadConfig;

  check_ = VceCheckConfig();
  check_.physical = !config.vm_mode;
  check_.low4g = !config.vm_mode;   // physical mode is VCE 1-3 only: every relocated buffer below 4 GiB (9.1)
  check_.hw_config_allowed = config.hw_config_allowed;
  sessions_ = UniquePointer<VceSessionTable>::make(allocator);
  if (!sessions_) [[unlikely]] return BridgeStatus::NoMemory;

  if (!cpu_ring_.allocate(allocator, AmdVce3::kRingBytes, 4096) || !cpu_ib_.allocate(allocator, AmdVce3Ring::kIndirectBufferBytes, 4096) ||
      !cpu_fence_.allocate(allocator, AmdVce3Ring::kFenceBytes, 64) ||
      !engine_ib_.allocate(allocator, AmdVce3Ring::kIndirectBufferBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
    cpu_ring_.release();
    cpu_ib_.release();
    cpu_fence_.release();
    engine_ib_.release();
    sessions_.reset();
    return BridgeStatus::NoMemory;
  }
  ring_words_ = bridge_dwords(cpu_ring_);
  ib_words_ = bridge_dwords(cpu_ib_);
  engine_words_ = bridge_dwords(engine_ib_);
  ring_words_.fill(0);
  ib_words_.fill(0);
  bridge_dwords(cpu_fence_).fill(0);
  memory_.ring = bridge_region(cpu_ring_);
  memory_.ib = bridge_region(cpu_ib_);
  memory_.ib_gpu_address = cpu_ib_.bus();
  memory_.fence = bridge_region(cpu_fence_);
  memory_.fence_gpu_address = cpu_fence_.bus();
  config_ = config;
  initialized_ = true;
  return BridgeStatus::Ok;
}

uint32_t AmdVideoVceEncodeBridge::read(uint32_t dword) {
  if (dword != kRptrRegister) return 0;
  kernel::ScopedMutex guard(mutex_);
  return rptr_;
}

void AmdVideoVceEncodeBridge::write(uint32_t dword, uint32_t value) {
  if (!initialized_ || dword != kWptrRegister) return;
  kernel::ScopedMutex guard(mutex_);
  run(value % kRingDwords);
}

void AmdVideoVceEncodeBridge::fail(Failure why) {
  __atomic_store_n(&last_failure_, static_cast<uint8_t>(why), __ATOMIC_RELAXED);
  __atomic_add_fetch(&failed_, 1, __ATOMIC_RELAXED);
  clock_.arm();
}

bool AmdVideoVceEncodeBridge::parse_ring(uint32_t from, uint32_t to, RingJob* out) const {
  // 10.5 as AmdVce3Ring frames a job: IB_VM (VMID, low, high, length), FENCE (low, high, sequence), TRAP, END, NO_OP padding; or, for its
  // ring test, END alone.
  uint32_t ibs = 0, fences = 0, traps = 0, ends = 0;
  uint32_t args[4] = {};
  RingJob job;
  for (uint32_t at = from; at != to;) {
    const uint32_t command = ring_words_[at];
    at = (at + 1) % kRingDwords;
    const int count = arguments(command);
    if (count < 0) [[unlikely]] return false;
    for (int k = 0; k < count; ++k) {
      if (at == to) [[unlikely]] return false;   // the command's arguments run past the write pointer
      args[k] = ring_words_[at];
      at = (at + 1) % kRingDwords;
    }
    switch (command) {
      case enc::kIbVm:
        ++ibs;
        if (args[0] != 0) [[unlikely]] return false;   // the system context, as AmdVce3Ring always writes
        job.ib_address = (uint64_t{args[2]} << 32) | args[1];
        job.ib_dwords = args[3];
        break;
      case enc::kFence:
        ++fences;
        job.fence_address = (uint64_t{args[1]} << 32) | args[0];
        job.sequence = args[2];
        break;
      case enc::kTrap: ++traps; break;
      case enc::kEnd: ++ends; break;
      default: break;   // NO_OP
    }
  }
  if (ibs == 0 && fences == 0 && traps == 0) {
    if (ends == 0) [[unlikely]] return false;   // NO_OPs alone are no ring AmdVce3Ring writes
    *out = job;                                  // the ring test: nothing for the engine
    return true;
  }
  if (ibs != 1 || fences != 1 || traps != 1 || ends != 1) [[unlikely]] return false;
  if (job.ib_address != memory_.ib_gpu_address || job.ib_dwords == 0 || job.ib_dwords > kIbDwords) [[unlikely]] return false;
  if (job.fence_address != memory_.fence_gpu_address) [[unlikely]] return false;
  job.has_ib = true;
  *out = job;
  return true;
}

void AmdVideoVceEncodeBridge::run(uint32_t wptr) {
  const uint32_t from = rptr_;
  rptr_ = wptr;   // the words are consumed whatever becomes of the job
  RingJob ring_job;
  if (!parse_ring(from, wptr, &ring_job)) [[unlikely]] {
    fail(Failure::RingMalformed);
    return;
  }
  if (!ring_job.has_ib) return;   // END alone: AmdVce3Ring's ring test

  const uint32_t dwords = packet_dwords(ib_words_.first(ring_job.ib_dwords));
  if (dwords == 0) [[unlikely]] {
    fail(Failure::IbRefused);
    return;
  }
  ArrayView<uint32_t> ib = engine_words_.first(dwords);
  (void)ib.copy_from(ib_words_.first(dwords));   // the same size: cannot fail
  // 10.5: the kernel's walk of the IB; in physical mode it relocates every buffer in place.
  const CheckStatus check = vce_check_ib(ib, check_, config_.vm_mode ? nullptr : config_.resolver, *sessions_, kOwner);
  if (check != CheckStatus::Ok) [[unlikely]] {
    __atomic_store_n(&last_check_, static_cast<uint8_t>(check), __ATOMIC_RELAXED);
    fail(Failure::CheckRefused);
    return;
  }
  driver::dma_clean(ConstByteView(engine_ib_.view()).first(uint64_t{dwords} * 4));

  AmdVideoRingJob engine_job;
  engine_job.ib_address = engine_ib_.bus();
  engine_job.ib_dwords = dwords;
  engine_job.vmid = 0;   // physical mode has no VMID; VM mode runs in the system context, as AmdVce3Ring's own IB_VM
  RingStatus refused = RingStatus::Ok;
  switch (run_ring_job(*config_.ring, time_, engine_job, config_.job_timeout_us, &refused)) {
    case RingJobOutcome::Done: break;
    case RingJobOutcome::Refused:
      __atomic_store_n(&last_ring_status_, static_cast<uint8_t>(refused), __ATOMIC_RELAXED);
      fail(Failure::SubmitRefused);
      return;
    case RingJobOutcome::Timeout: fail(Failure::Timeout); return;
    case RingJobOutcome::Failed: fail(Failure::JobFailed); return;
  }
  memory_.fence.write32(0, ring_job.sequence);
  __atomic_add_fetch(&done_, 1, __ATOMIC_RELAXED);
}

}  // namespace hardware::amd_video
