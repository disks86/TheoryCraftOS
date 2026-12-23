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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdBridge.hpp"

namespace hardware::amd_video {

namespace {

// The 10.4 table as Mesa's byte addresses; PACKET0 takes them >> 2.
constexpr uint32_t kUvdCmdByte = 0xEF0C, kUvdData0Byte = 0xEF10, kUvdData1Byte = 0xEF14, kUvdEngineCntlByte = 0xEF18;
constexpr uint32_t kUvd7CmdByte = 0x2070C, kUvd7Data0Byte = 0x20710, kUvd7Data1Byte = 0x20714, kUvd7EngineCntlByte = 0x20718;
// UVD 7's register segment 1 (the base of the SOC15 numbers of the table: 0x2070C / 4 = 0x7E00 + UVD_GPCOM_VCPU_CMD).
constexpr uint32_t kUvd7Segment1 = 0x7E00;

// The table agrees with the register header (every UVD version from 3.1 to 6.x has the same pre-SOC15 numbers).
static_assert(kUvdCmdByte / 4 == reg::uvd60::kUvdGpcomVcpuCmd.dword && kUvdCmdByte / 4 == reg::uvd42::kUvdGpcomVcpuCmd.dword);
static_assert(kUvdData0Byte / 4 == reg::uvd60::kUvdGpcomVcpuData0.dword && kUvdData1Byte / 4 == reg::uvd60::kUvdGpcomVcpuData1.dword);
static_assert(kUvdEngineCntlByte / 4 == reg::uvd42::kUvdEngineCntl.dword);
static_assert(kUvd7CmdByte / 4 == kUvd7Segment1 + reg::uvd70::kUvdGpcomVcpuCmd.dword);
static_assert(kUvd7Data0Byte / 4 == kUvd7Segment1 + reg::uvd70::kUvdGpcomVcpuData0.dword);
static_assert(kUvd7Data1Byte / 4 == kUvd7Segment1 + reg::uvd70::kUvdGpcomVcpuData1.dword);
static_assert(reg::uvd60::kUvdNoOp.dword == reg::uvd42::kUvdNoOp.dword && reg::uvd50::kUvdNoOp.dword == reg::uvd60::kUvdNoOp.dword);

// The commands a UVD decode IB may name (10.4: the VCN-only probability table, subsample and write memory are not among them).
bool uvd_command(uint32_t command) {
  switch (command) {
    case dec_cmd::kMessage:
    case dec_cmd::kDpb:
    case dec_cmd::kTarget:
    case dec_cmd::kFeedback:
    case dec_cmd::kSessionContext:
    case dec_cmd::kBitstream:
    case dec_cmd::kItScaling:
    case dec_cmd::kContext: return true;
    default: return false;
  }
}

// The CPU view of a mapped window, from `offset` on (the window checks nothing itself: the caller keeps offset within it). MmioRegion
// holds the CPU address of the mapping, which stays valid while the resolver's owner keeps it mapped.
ConstByteView window_view(const MmioRegion& region, uint64_t offset) {
  return ConstByteView(reinterpret_cast<const uint8_t*>(region.address() + offset), region.length() - offset);
}

}  // namespace

bool uvd_decode_ib_regs(UvdModel model, DecodeIbRegs* out) {
  DecodeIbRegs r;
  switch (model) {
    case UvdModel::Uvd31:
    case UvdModel::Uvd42:
    case UvdModel::Uvd50:
    case UvdModel::Uvd60:
      r.cmd = kUvdCmdByte / 4;
      r.data0 = kUvdData0Byte / 4;
      r.data1 = kUvdData1Byte / 4;
      r.engine_cntl = kUvdEngineCntlByte / 4;
      r.no_op = reg::uvd60::kUvdNoOp.dword;
      break;
    case UvdModel::Uvd70:
      r.cmd = kUvd7CmdByte / 4;
      r.data0 = kUvd7Data0Byte / 4;
      r.data1 = kUvd7Data1Byte / 4;
      r.engine_cntl = kUvd7EngineCntlByte / 4;
      r.no_op = kUvd7Segment1 + reg::uvd70::kUvdNoOp.dword;
      break;
    default: return false;
  }
  r.data2 = 0;
  *out = r;
  return true;
}

bool uvd_vm_mode(Chip chip) {
  switch (chip) {
    case Chip::Polaris10:
    case Chip::Polaris11:
    case Chip::Polaris12:
    case Chip::VegaM: return true;
    default: return uvd_model(chip_video(chip).uvd) == UvdModel::Uvd70;
  }
}

bool AmdVideoWindowResolver::resolve(uint64_t address, IbBuffer* out) {
  if (!cpu_.valid() || address < gpu_base_ || address - gpu_base_ >= cpu_.length()) [[unlikely]] return false;
  const uint64_t offset = address - gpu_base_;
  out->device_address = address;
  out->bytes = cpu_.length() - offset;
  out->cpu = window_view(cpu_, offset);
  return true;
}

BridgeStatus AmdVideoUvdDecodeBridge::init(allocators::IAllocator& allocator, const AmdVideoUvdBridgeConfig& config) {
  if (initialized_ || !config.ring || config.job_timeout_us == 0) [[unlikely]] return BridgeStatus::BadConfig;
  if (config.ring->flavor() != RingFlavor::Decode || config.ring->kind() != RingKind::Decode) [[unlikely]] return BridgeStatus::BadConfig;
  if (!uvd_decode_ib_regs(config.model, &target_regs_) || !uvd_decode_ib_regs(UvdModel::Uvd60, &source_regs_) ||
      !decode_ring_regs(UvdModel::Uvd60, 0, &ring_regs_)) [[unlikely]] {
    return BridgeStatus::BadConfig;
  }
  if (config.model == UvdModel::Uvd70 && !config.vm_mode) [[unlikely]] return BridgeStatus::BadConfig;
  if (!config.vm_mode) {
    if (!config.resolver || (config.max_sessions != 10 && config.max_sessions != kUvdMaxSessions)) [[unlikely]] return BridgeStatus::BadConfig;
    if (!uvd_check_config(config.model, config.vcpu_buffer, config.context_buffer, &check_)) [[unlikely]] return BridgeStatus::BadConfig;
    sessions_ = UniquePointer<UvdSessionTable>::make(allocator, config.max_sessions);
    if (!sessions_) [[unlikely]] return BridgeStatus::NoMemory;
  }

  if (!cpu_ring_.allocate(allocator, AmdUvd6::kRingBytes, 4096) || !cpu_ib_.allocate(allocator, AmdUvd6Ring::kIndirectBufferBytes, 4096) ||
      !cpu_fence_.allocate(allocator, AmdUvd6Ring::kFenceBytes, 64) ||
      !engine_ib_.allocate(allocator, AmdUvd6Ring::kIndirectBufferBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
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

uint32_t AmdVideoUvdDecodeBridge::read(uint32_t dword) {
  if (dword != kRptrRegister && dword != kContextIdRegister) return 0;
  kernel::ScopedMutex guard(mutex_);
  return dword == kRptrRegister ? rptr_ : context_id_;
}

void AmdVideoUvdDecodeBridge::write(uint32_t dword, uint32_t value) {
  if (!initialized_) [[unlikely]] return;
  kernel::ScopedMutex guard(mutex_);
  if (dword == kContextIdRegister) {
    context_id_ = value;
  } else if (dword == kWptrRegister) {
    run(value % kRingDwords);
  }
}

void AmdVideoUvdDecodeBridge::fail(Failure why) {
  __atomic_store_n(&last_failure_, static_cast<uint8_t>(why), __ATOMIC_RELAXED);
  __atomic_add_fetch(&failed_, 1, __ATOMIC_RELAXED);
  clock_.arm();
}

bool AmdVideoUvdDecodeBridge::parse_ring(uint32_t from, uint32_t to, RingJob* out) const {
  // 10.2 as AmdUvd6Ring frames a job: IB (VMID 0, BAR low, high, size), fence (CONTEXT_ID, DATA0, DATA1, CMD 0), trap (DATA0, DATA1, CMD 2),
  // NO_OP padding; or, for its ring test, CONTEXT_ID alone. Every word is a PACKET0 pair.
  uint32_t fence_cmd = 0, trap_cmd = 0;
  if (!gpcom_value(ring_regs_, DecodeCommand::Fence, &fence_cmd) || !gpcom_value(ring_regs_, DecodeCommand::Trap, &trap_cmd)) [[unlikely]]
    return false;
  const DecodeRingRegs& r = ring_regs_;
  uint32_t data0 = 0, data1 = 0, context = 0, vmid = 0, ib_low = 0, ib_high = 0;
  uint32_t ibs = 0, fences = 0, traps = 0, contexts = 0;
  RingJob job;
  for (uint32_t at = from; at != to;) {
    const uint32_t header = ring_words_[at];
    const uint32_t next = (at + 1) % kRingDwords;
    if (next == to || (header >> 16) != 0) [[unlikely]] return false;
    const uint32_t reg = header & 0xFFFFu, v = ring_words_[next];
    at = (next + 1) % kRingDwords;
    if (reg == r.no_op) continue;
    if (reg == r.data0) {
      data0 = v;
    } else if (reg == r.data1) {
      data1 = v;
    } else if (reg == r.context_id) {
      context = v;
      ++contexts;
    } else if (reg == r.ib_vmid) {
      vmid = v;
    } else if (reg == r.ib_low) {
      ib_low = v;
    } else if (reg == r.ib_high) {
      ib_high = v;
    } else if (reg == r.ib_size) {
      ++ibs;
      job.ib_address = (uint64_t{ib_high} << 32) | ib_low;
      job.ib_dwords = v;
    } else if (reg == r.cmd) {
      if (v == fence_cmd) {
        ++fences;
        job.fence_address = (uint64_t{data1 & 0xFFu} << 32) | data0;
        job.sequence = context;
      } else if (v == trap_cmd) {
        ++traps;
      } else [[unlikely]] {
        return false;
      }
    } else [[unlikely]] {
      return false;
    }
  }
  if (ibs == 0 && fences == 0 && traps == 0) {
    // Register writes alone: only UVD_CONTEXT_ID (AmdUvd6Ring's ring test).
    if (contexts == 0) [[unlikely]] return false;
    job.has_context = true;
    job.context = context;
    *out = job;
    return true;
  }
  if (ibs != 1 || fences != 1 || traps != 1 || vmid != 0) [[unlikely]] return false;
  if (job.ib_address != memory_.ib_gpu_address || job.ib_dwords == 0 || job.ib_dwords > kIbDwords) [[unlikely]] return false;
  if (job.fence_address != (memory_.fence_gpu_address & 0xFF'FFFF'FFFFull)) [[unlikely]] return false;
  job.has_ib = true;
  *out = job;
  return true;
}

DecodeIbError AmdVideoUvdDecodeBridge::translate(const DecodeIbJob& in, uint32_t* dwords) {
  DecodeIbJob job;
  for (uint32_t k = 0; k < in.count; ++k) {
    const DecodeIbBuffer& b = in.buffers[k];
    if (!uvd_command(b.command)) [[unlikely]] return DecodeIbError::UnknownCommand;
    // Physical mode: the firmware before Polaris has no session context buffer (section 11); it keeps the context in the VCPU buffer.
    if (!config_.vm_mode && b.command == dec_cmd::kSessionContext) continue;
    job.buffers[job.count++] = b;
  }
  job.start = in.start;
  return write_gpcom_decode_ib(engine_words_, target_regs_, job, dwords);
}

void AmdVideoUvdDecodeBridge::run(uint32_t wptr) {
  const uint32_t from = rptr_;
  rptr_ = wptr;   // the words are consumed whatever becomes of the job
  RingJob ring_job;
  if (!parse_ring(from, wptr, &ring_job)) [[unlikely]] {
    fail(Failure::RingMalformed);
    return;
  }
  if (!ring_job.has_ib) {
    context_id_ = ring_job.context;   // a ring of register writes, executed by the bridge itself
    return;
  }
  DecodeIbJob job;
  DecodeIbError error = parse_decode_ib(ib_words_.first(ring_job.ib_dwords), source_regs_, &job);
  uint32_t dwords = 0;
  if (error == DecodeIbError::None) error = translate(job, &dwords);
  if (error != DecodeIbError::None) [[unlikely]] {
    __atomic_store_n(&last_ib_error_, static_cast<uint8_t>(error), __ATOMIC_RELAXED);
    fail(Failure::IbRefused);
    return;
  }
  if (!config_.vm_mode) {
    // 10.4: the kernel's parse of a physical-mode IB, which relocates every buffer in place.
    const CheckStatus check = uvd_check_ib(engine_words_.first(dwords), check_, *config_.resolver, *sessions_, kOwner);
    if (check != CheckStatus::Ok) [[unlikely]] {
      __atomic_store_n(&last_check_, static_cast<uint8_t>(check), __ATOMIC_RELAXED);
      fail(Failure::CheckRefused);
      return;
    }
  }
  driver::dma_clean(ConstByteView(engine_ib_.view()).first(uint64_t{dwords} * 4));

  AmdVideoRingJob engine_job;
  engine_job.ib_address = engine_ib_.bus();
  engine_job.ib_dwords = dwords;
  engine_job.vmid = 0;   // the system context, as AmdUvd6Ring's own IB: the buffers carry MC addresses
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
