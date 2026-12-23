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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"

namespace hardware::amd_video {

namespace {

// The 10.4 table as Mesa's byte addresses; PACKET0 takes them >> 2.
constexpr uint32_t kVcn10CmdByte = 0x2070C, kVcn10Data0Byte = 0x20710, kVcn10Data1Byte = 0x20714, kVcn10EngineCntlByte = 0x20718;
constexpr uint32_t kVcn20Cmd = 0x503, kVcn20Data0 = 0x504, kVcn20Data1 = 0x505, kVcn20Data2 = 0x54C, kVcn20EngineCntl = 0x506;
constexpr uint32_t kVcn25CmdByte = 0x3C, kVcn25Data0Byte = 0x40, kVcn25Data1Byte = 0x44, kVcn25Data2Byte = 0x1A0, kVcn25EngineCntlByte = 0x9B4;

// The table agrees with the register header: Mesa's VCN 1.0 numbers are segment 1 at 0x7E00 (the base AmdVcn1Ring uses), VCN 2.0's are the
// internal offsets of the decode ring, VCN 2.5's internal bytes are the ring's internal dwords x 4.
static_assert(kVcn10CmdByte / 4 == AmdVideoDecodeBridge::kVcn10Segment1 + reg::vcn10::kUvdGpcomVcpuCmd.dword);
static_assert(kVcn10Data0Byte / 4 == AmdVideoDecodeBridge::kVcn10Segment1 + reg::vcn10::kUvdGpcomVcpuData0.dword);
static_assert(kVcn10Data1Byte / 4 == AmdVideoDecodeBridge::kVcn10Segment1 + reg::vcn10::kUvdGpcomVcpuData1.dword);
static_assert(kVcn20Cmd == reg::local::vcn_v2_0::kUvdGpcomVcpuCmdInternalOffset);
static_assert(kVcn20Data0 == reg::local::vcn_v2_0::kUvdGpcomVcpuData0InternalOffset);
static_assert(kVcn25CmdByte / 4 == reg::local::vcn_v2_5::kUvdGpcomVcpuCmdInternalOffset);
static_assert(kVcn25Data0Byte / 4 == reg::local::vcn_v2_5::kUvdGpcomVcpuData0InternalOffset);
static_assert(kVcn25Data1Byte / 4 == reg::local::vcn_v2_5::kUvdGpcomVcpuData1InternalOffset);

constexpr uint32_t kIbSizeAlignDwords = ib_alignment(HwIp::VcnDec).size_bytes / 4;   // 16
static_assert(kIbSizeAlignDwords == 16);

bool unified_model(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn40:
    case VcnModel::Vcn403:
    case VcnModel::Vcn405:
    case VcnModel::Vcn50:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: return true;
    default: return false;
  }
}

constexpr bool canonical_48(uint64_t address) {
  const uint64_t top = address >> 47;
  return top == 0 || top == (uint64_t{1} << 17) - 1;
}

// The slot of rvcn_decode_buffer_t a command fills.
uint64_t* unified_slot(DecodeBuffers& b, uint32_t command) {
  switch (command) {
    case dec_cmd::kMessage: return &b.message;
    case dec_cmd::kDpb: return &b.dpb;
    case dec_cmd::kTarget: return &b.target;
    case dec_cmd::kFeedback: return &b.feedback;
    case dec_cmd::kProbTable: return &b.prob_table;
    case dec_cmd::kSessionContext: return &b.session_context;
    case dec_cmd::kBitstream: return &b.bitstream;
    case dec_cmd::kItScaling: return &b.it_scaling;
    case dec_cmd::kContext: return &b.context;
    case dec_cmd::kSubsample: return &b.subsample;
    default: return nullptr;
  }
}

bool known_command(uint32_t command) {
  DecodeBuffers scratch;
  return unified_slot(scratch, command) != nullptr;
}

}  // namespace

bool decode_ib_regs(VcnModel model, DecodeIbRegs* out) {
  DecodeIbRegs r;
  DecodeRingRegs ring;
  switch (model) {
    case VcnModel::Vcn10:
      r.cmd = kVcn10CmdByte / 4;
      r.data0 = kVcn10Data0Byte / 4;
      r.data1 = kVcn10Data1Byte / 4;
      r.engine_cntl = kVcn10EngineCntlByte / 4;
      r.data2 = 0;
      if (!decode_ring_regs(model, AmdVideoDecodeBridge::kVcn10Segment1, &ring)) [[unlikely]] return false;
      break;
    case VcnModel::Vcn20:
      r.cmd = kVcn20Cmd;
      r.data0 = kVcn20Data0;
      r.data1 = kVcn20Data1;
      r.engine_cntl = kVcn20EngineCntl;
      r.data2 = kVcn20Data2;
      if (!decode_ring_regs(model, 0, &ring)) [[unlikely]] return false;
      break;
    case VcnModel::Vcn25:
    case VcnModel::Vcn30:
      r.cmd = kVcn25CmdByte / 4;
      r.data0 = kVcn25Data0Byte / 4;
      r.data1 = kVcn25Data1Byte / 4;
      r.engine_cntl = kVcn25EngineCntlByte / 4;
      r.data2 = kVcn25Data2Byte / 4;
      if (!decode_ring_regs(model, 0, &ring)) [[unlikely]] return false;
      break;
    default: return false;
  }
  r.no_op = ring.no_op;
  *out = r;
  return true;
}

const char* decode_ib_error_name(DecodeIbError error) {
  switch (error) {
    case DecodeIbError::None: return "none";
    case DecodeIbError::Malformed: return "malformed IB";
    case DecodeIbError::TooManyBuffers: return "too many buffers";
    case DecodeIbError::UnknownCommand: return "unknown buffer command";
    case DecodeIbError::DuplicateBuffer: return "buffer named twice";
    case DecodeIbError::NoMessage: return "no message buffer";
    case DecodeIbError::TooLong: return "IB too long";
    case DecodeIbError::BadAddress: return "address out of range";
  }
  return "unknown";
}

DecodeIbError parse_decode_ib(ArrayView<const uint32_t> ib, const DecodeIbRegs& regs, DecodeIbJob* out) {
  DecodeIbJob job;
  uint32_t data0 = 0, data1 = 0;
  bool message = false;
  for (uint64_t i = 0; i < ib.size();) {
    const uint32_t header = ib[i];
    if (header == kPacket2) {
      ++i;
      continue;
    }
    if ((header >> 16) != 0 || i + 1 >= ib.size()) [[unlikely]] return DecodeIbError::Malformed;   // type 0, one value, and the value present
    const uint32_t reg = header & 0xFFFFu, value = ib[i + 1];
    i += 2;
    if (reg == regs.no_op) continue;
    if (job.start) [[unlikely]] return DecodeIbError::Malformed;   // nothing but padding after the start
    if (reg == regs.data0) {
      data0 = value;
    } else if (reg == regs.data1) {
      data1 = value;
    } else if (reg == regs.engine_cntl) {
      if (value != 1) [[unlikely]] return DecodeIbError::Malformed;
      job.start = true;
    } else if (reg == regs.cmd) {
      if ((value & 1u) != 0) [[unlikely]] return DecodeIbError::Malformed;
      const uint32_t command = value >> 1;
      if (!known_command(command)) [[unlikely]] return DecodeIbError::UnknownCommand;
      for (uint32_t k = 0; k < job.count; ++k)
        if (job.buffers[k].command == command) [[unlikely]] return DecodeIbError::DuplicateBuffer;
      if (job.count >= DecodeIbJob::kMaxBuffers) [[unlikely]] return DecodeIbError::TooManyBuffers;
      job.buffers[job.count++] = DecodeIbBuffer{command, (uint64_t{data1} << 32) | data0};
      message |= command == dec_cmd::kMessage;
    } else [[unlikely]] {
      return DecodeIbError::Malformed;
    }
  }
  if (!message) [[unlikely]] return DecodeIbError::NoMessage;
  *out = job;
  return DecodeIbError::None;
}

DecodeIbError write_decode_ib(ArrayView<uint32_t> out, VcnModel model, const DecodeIbJob& job, bool signature, uint32_t* dwords) {
  bool message = false;
  for (uint32_t k = 0; k < job.count && k < DecodeIbJob::kMaxBuffers; ++k) message |= job.buffers[k].command == dec_cmd::kMessage;
  if (job.count > DecodeIbJob::kMaxBuffers) [[unlikely]] return DecodeIbError::TooManyBuffers;
  if (!message) [[unlikely]] return DecodeIbError::NoMessage;
  DwordWriter w(out);
  if (unified_model(model)) {
    // 10.7: one slot per buffer; the engine is started by the package itself (a message-only package creates or destroys).
    DecodeBuffers buffers;
    for (uint32_t k = 0; k < job.count; ++k) {
      uint64_t* slot = unified_slot(buffers, job.buffers[k].command);
      if (!slot) [[unlikely]] return DecodeIbError::UnknownCommand;
      if (*slot != 0) [[unlikely]] return DecodeIbError::DuplicateBuffer;
      if (!canonical_48(job.buffers[k].address)) [[unlikely]] return DecodeIbError::BadAddress;
      *slot = job.buffers[k].address;
    }
    if (buffers.message == 0) [[unlikely]] return DecodeIbError::BadAddress;   // a message at address 0 cannot be named in the package
    if (!unified_decode_ib(w, buffers, signature)) [[unlikely]] return DecodeIbError::TooLong;
    *dwords = static_cast<uint32_t>(w.position());
    return DecodeIbError::None;
  }
  DecodeIbRegs regs;
  if (!decode_ib_regs(model, &regs)) [[unlikely]] return DecodeIbError::Malformed;
  for (uint32_t k = 0; k < job.count; ++k)
    if (!known_command(job.buffers[k].command)) [[unlikely]] return DecodeIbError::UnknownCommand;
  return write_gpcom_decode_ib(out, regs, job, dwords);
}

DecodeIbError write_gpcom_decode_ib(ArrayView<uint32_t> out, const DecodeIbRegs& regs, const DecodeIbJob& job, uint32_t* dwords) {
  if (job.count > DecodeIbJob::kMaxBuffers) [[unlikely]] return DecodeIbError::TooManyBuffers;
  DwordWriter w(out);
  for (uint32_t k = 0; k < job.count; ++k) {
    const DecodeIbBuffer& b = job.buffers[k];
    w.put(packet0(regs.data0));
    w.put(static_cast<uint32_t>(b.address));
    w.put(packet0(regs.data1));
    w.put(static_cast<uint32_t>(b.address >> 32));
    w.put(packet0(regs.cmd));
    w.put(b.command << 1);
  }
  if (job.start) {
    w.put(packet0(regs.engine_cntl));
    w.put(1);
  }
  // Every value is a pair, so the count is even and the pad is whole NO_OP pairs.
  while (w.ok() && w.position() % kIbSizeAlignDwords != 0) {
    w.put(packet0(regs.no_op));
    w.put(0);
  }
  if (!w.ok()) [[unlikely]] return DecodeIbError::TooLong;
  *dwords = static_cast<uint32_t>(w.position());
  return DecodeIbError::None;
}

// The only place the bridge's buffers are seen as dwords: DmaBuffer blocks are at least cache-line aligned and a multiple of their
// alignment in size, so the start is 4-byte aligned and size / 4 dwords lie inside; the views live as long as the buffers (members of the
// bridge, released together; the same for the UVD bridge).
ArrayView<uint32_t> bridge_dwords(const driver::DmaBuffer& buffer) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(buffer.view().data()), buffer.size() / 4);
}
// The CPU address of a buffer as MmioRegion takes it (AmdVcn1Ring and AmdUvd6Ring read and write its ring, IB and fence through MmioRegion): the window
// is exactly the buffer, which outlives every ring built on the bridge.
MmioRegion bridge_region(const driver::DmaBuffer& buffer) {
  return MmioRegion(reinterpret_cast<uint64_t>(buffer.view().data()), buffer.size());
}

RingJobOutcome run_ring_job(AmdVideoRing& ring, driver::ITimeSource& time, const AmdVideoRingJob& job, uint64_t timeout_us, RingStatus* refused) {
  const uint64_t start = time.now_us();
  uint64_t fence = 0;
  RingStatus status;
  for (;;) {
    status = ring.submit(job, time.now_us(), &fence);
    if (status != RingStatus::Full) break;
    // Room comes back as the engine finishes earlier jobs of the ring (another user's): poll them, within the job's time.
    (void)ring.process_fences();
    if (time.now_us() - start >= timeout_us) break;
    time.delay_us(100);
  }
  if (status != RingStatus::Ok) [[unlikely]] {
    *refused = status;
    return RingJobOutcome::Refused;
  }
  const uint64_t waited = time.now_us() - start;
  const uint64_t left = waited < timeout_us ? timeout_us - waited : 0;
  const driver::FenceStatus done = ring.poll_wait(fence, time, left, 100);
  if (done != driver::FenceStatus::Done) [[unlikely]] return done == driver::FenceStatus::Failed ? RingJobOutcome::Failed : RingJobOutcome::Timeout;
  return RingJobOutcome::Done;
}

// --- the bridge

uint64_t AmdVideoBridgeClock::now_us() const {
  const uint64_t base = time_.now_us();
  uint32_t state = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
  if (state == kArmed && __atomic_compare_exchange_n(&state_, &state, kJump, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    return base + __atomic_load_n(&skip_, __ATOMIC_ACQUIRE);   // the ring's deadline
  }
  if (state == kJump && __atomic_compare_exchange_n(&state_, &state, kIdle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    // Past any deadline: saturating, so that the clock cannot wrap after an absurd number of failures.
    const uint64_t skip = __atomic_load_n(&skip_, __ATOMIC_ACQUIRE);
    const uint64_t next = skip > UINT64_MAX / 2 ? skip : skip + kJumpUs;
    __atomic_store_n(&skip_, next, __ATOMIC_RELEASE);
  }
  return base + __atomic_load_n(&skip_, __ATOMIC_ACQUIRE);
}

BridgeStatus AmdVideoDecodeBridge::init(allocators::IAllocator& allocator, const AmdVideoDecodeBridgeConfig& config) {
  if (initialized_ || !config.ring || config.job_timeout_us == 0) [[unlikely]] return BridgeStatus::BadConfig;
  const bool unified = unified_model(config.model);
  DecodeIbRegs probe;
  if (!unified && !decode_ib_regs(config.model, &probe)) [[unlikely]] return BridgeStatus::BadConfig;
  const RingFlavor want = unified ? RingFlavor::VcnEncode : RingFlavor::Decode;
  if (config.ring->flavor() != want) [[unlikely]] return BridgeStatus::BadConfig;
  if (unified && config.ring->kind() != RingKind::Unified) [[unlikely]] return BridgeStatus::BadConfig;
  if ((config.model == VcnModel::Vcn30 || config.model == VcnModel::Vcn40) && config.instance != 0) [[unlikely]] return BridgeStatus::BadConfig;
  if (!decode_ib_regs(VcnModel::Vcn10, &source_regs_) || !decode_ring_regs(VcnModel::Vcn10, kVcn10Segment1, &ring_regs_)) [[unlikely]]
    return BridgeStatus::BadConfig;

  // CPU memory for AmdVcn1Ring, and the IB the engine fetches (below 4 GiB: every address rule of 9.1 holds there).
  if (!cpu_ring_.allocate(allocator, AmdVcn1::kRingBytes, 4096) || !cpu_ib_.allocate(allocator, AmdVcn1Ring::kIndirectBufferBytes, 4096) ||
      !cpu_fence_.allocate(allocator, AmdVcn1Ring::kFenceBytes, 64) ||
      !engine_ib_.allocate(allocator, AmdVcn1Ring::kIndirectBufferBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
    cpu_ring_.release();
    cpu_ib_.release();
    cpu_fence_.release();
    engine_ib_.release();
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

uint32_t AmdVideoDecodeBridge::read(uint32_t dword) {
  if (dword != kRptrRegister) return 0;
  kernel::ScopedMutex guard(mutex_);
  return rptr_;
}

void AmdVideoDecodeBridge::write(uint32_t dword, uint32_t value) {
  // Only the write pointer means anything: AmdVcn1Ring writes no other register.
  if (dword != kWptrRegister || !initialized_) [[unlikely]] return;
  kernel::ScopedMutex guard(mutex_);
  run(value % kRingDwords);
}

void AmdVideoDecodeBridge::fail(Failure why) {
  __atomic_store_n(&last_failure_, static_cast<uint8_t>(why), __ATOMIC_RELAXED);
  __atomic_add_fetch(&failed_, 1, __ATOMIC_RELAXED);
  clock_.arm();
}

bool AmdVideoDecodeBridge::parse_ring(uint32_t from, uint32_t to, RingJob* out) const {
  // 10.2 as AmdVcn1Ring frames a job: packet start, IB (VMID 0), fence, trap, packet end, NO_OP padding. Every word is a PACKET0 pair.
  uint32_t fence_cmd = 0, trap_cmd = 0, start_cmd = 0, end_cmd = 0;
  if (!gpcom_value(ring_regs_, DecodeCommand::Fence, &fence_cmd) || !gpcom_value(ring_regs_, DecodeCommand::Trap, &trap_cmd) ||
      !gpcom_value(ring_regs_, DecodeCommand::PacketStart, &start_cmd) || !gpcom_value(ring_regs_, DecodeCommand::PacketEnd, &end_cmd)) [[unlikely]]
    return false;
  const DecodeRingRegs& r = ring_regs_;
  uint32_t data0 = 0, data1 = 0, context = 0, vmid = 0, ib_low = 0, ib_high = 0;
  uint32_t ibs = 0, fences = 0;
  bool started = false, ended = false;
  RingJob job;
  for (uint32_t at = from; at != to;) {
    const uint32_t header = ring_words_[at];
    const uint32_t next = (at + 1) % kRingDwords;
    if (next == to || (header >> 16) != 0) [[unlikely]] return false;
    const uint32_t reg = header & 0xFFFFu, v = ring_words_[next];
    at = (next + 1) % kRingDwords;
    if (reg == r.no_op) continue;
    if (ended) [[unlikely]] return false;   // only padding after the end
    if (reg == r.data0) {
      data0 = v;
    } else if (reg == r.data1) {
      data1 = v;
    } else if (reg == r.context_id) {
      context = v;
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
      if (v == start_cmd) {
        started = true;
      } else if (v == end_cmd) {
        ended = true;
      } else if (v == fence_cmd) {
        ++fences;
        job.fence_address = (uint64_t{data1 & 0xFFu} << 32) | data0;
        job.sequence = context;
      } else if (v != trap_cmd) [[unlikely]] {
        return false;
      }
    } else [[unlikely]] {
      return false;
    }
  }
  if (!started || !ended || ibs != 1 || fences != 1 || vmid != 0) [[unlikely]] return false;
  if (job.ib_address != memory_.ib_gpu_address || job.ib_dwords == 0 || job.ib_dwords > kIbDwords) [[unlikely]] return false;
  if (job.fence_address != (memory_.fence_gpu_address & 0xFF'FFFF'FFFFull)) [[unlikely]] return false;
  *out = job;
  return true;
}

void AmdVideoDecodeBridge::run(uint32_t wptr) {
  const uint32_t from = rptr_;
  rptr_ = wptr;   // the words are consumed whatever becomes of the job
  RingJob ring_job;
  if (!parse_ring(from, wptr, &ring_job)) [[unlikely]] {
    fail(Failure::RingMalformed);
    return;
  }
  DecodeIbJob job;
  DecodeIbError error = parse_decode_ib(ib_words_.first(ring_job.ib_dwords), source_regs_, &job);
  uint32_t dwords = 0;
  if (error == DecodeIbError::None) error = write_decode_ib(engine_words_, config_.model, job, config_.signature, &dwords);
  if (error != DecodeIbError::None) [[unlikely]] {
    __atomic_store_n(&last_ib_error_, static_cast<uint8_t>(error), __ATOMIC_RELAXED);
    fail(Failure::IbRefused);
    return;
  }
  driver::dma_clean(ConstByteView(engine_ib_.view()).first(uint64_t{dwords} * 4));

  AmdVideoRingJob engine_job;
  engine_job.ib_address = engine_ib_.bus();
  engine_job.ib_dwords = dwords;
  engine_job.vmid = 0;   // the system context, as AmdVcn1Ring's own IB: the buffers carry MC addresses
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
