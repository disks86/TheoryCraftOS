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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsCp.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_cs {

// --- Doorbell ---

WptrStatus WptrDoorbell::write_fenced(uint32_t wptr) {
  cp_.write32(wptr_, wptr);
  if (!fence_) return WptrStatus::Written;
  // Two rounds of 1 ms: poll the fence status; each time the write was dropped, wait 10 us and write WPTR again.
  for (int round = 0; round < 2; ++round) {
    if (round == 1) cp_.write32(wptr_, wptr);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const bool through = driver::IRegisterSpace::poll(time_, kAhbFenceTimeoutUs, 0, [&] {
      if ((fence_->read32(fence_status_) & kAhbFenceWptrDropped) == 0) return true;
      time_.delay_us(kAhbFenceRetryUs);
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      cp_.write32(wptr_, wptr);
      return false;
    });
    if (through) return WptrStatus::Written;
  }
  return WptrStatus::TimedOut;
}

WptrStatus WptrDoorbell::ring(uint32_t wptr, bool preempting, bool current) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the ring contents reach memory before the doorbell
  if (preempting || !current) {
    pending_ = wptr;
    deferred_ = true;
    return WptrStatus::Deferred;
  }
  deferred_ = false;
  return write_fenced(wptr);
}

WptrStatus WptrDoorbell::flush_deferred() {
  if (!deferred_) return WptrStatus::Written;
  deferred_ = false;
  return write_fenced(pending_);
}

// --- Idle ---

const char* idle_status_name(IdleStatus status) {
  static constexpr const char* kNames[] = {"idle", "ring not drained", "busy"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < 3 ? kNames[index] : "unknown";
}

IdleStatus wait_idle(IRptrReader& rptr, uint32_t wptr, ICpIdleTest& test, driver::ITimeSource& time, uint64_t timeout_us) {
  if (!driver::IRegisterSpace::poll(time, timeout_us, 10, [&] { return rptr.read_rptr() == wptr; })) [[unlikely]] return IdleStatus::RingNotDrained;
  if (!driver::IRegisterSpace::poll(time, timeout_us, 10, [&] { return test.idle(); })) [[unlikely]] return IdleStatus::Busy;
  return IdleStatus::Idle;
}

// --- Secure mode ---

SecureExit secure_exit(Generation generation, ZapResult zap) {
  if (generation < Generation::A5xx) return SecureExit::NotNeeded;
  switch (zap) {
    case ZapResult::Loaded: return SecureExit::SetSecureMode0;
    case ZapResult::NoNode: return SecureExit::TrustCntlZero;
    case ZapResult::PasUnavailable: return SecureExit::RetryLater;
    case ZapResult::Failed: return SecureExit::Fail;
  }
  return SecureExit::Fail;
}

// --- Bring-up ---

const char* bring_up_error_name(BringUpError error) {
  static constexpr const char* kNames[] = {"none",     "protect table",      "firmware", "ring", "out of memory", "stream", "doorbell timed out",
                                           "CP not idle", "zap shader failed", "zap shader: retry later", "preemption setup"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 11 ? kNames[index] : "unknown";
}

BringUpError submit_to_ring(Ring& ring, const Memptrs& memptrs, Generation generation, const RptrPolicy& policy, allocators::IAllocator& allocator,
                            ArrayView<const uint32_t> stream, WptrDoorbell& doorbell, IRptrReader& rptr, driver::ITimeSource& time,
                            bool where_am_i_allowed) {
  if (ring.write_stream(generation, stream, rptr, time) != RingStatus::Ok) [[unlikely]] return BringUpError::Stream;
  if (policy.source == RptrSource::WhereAmI && where_am_i_allowed) {
    List<uint32_t> where(allocator);
    StreamWriter writer(generation, where);
    writer.where_am_i(memptrs.address_of(kMemptrsRptr));
    if (!writer.ok()) [[unlikely]] return BringUpError::OutOfMemory;
    if (ring.write_stream(generation, where.view(), rptr, time) != RingStatus::Ok) [[unlikely]] return BringUpError::Stream;
  }
  if (doorbell.ring(ring.commit()) == WptrStatus::TimedOut) [[unlikely]] return BringUpError::Doorbell;
  return BringUpError::None;
}

namespace {

BringUpError load_firmware(driver::IRegisterSpace& registers, const CpBringUp& p) {
  if (!uses_pkt4_pkt7(p.generation)) {
    if (!p.pm4 || !p.pfp) [[unlikely]] return BringUpError::Firmware;
    if (upload_through_ports(registers, p.generation, *p.pm4, *p.pfp) != LoadError::None) [[unlikely]] return BringUpError::Firmware;
    if (p.queue_thresholds != 0 && p.generation <= Generation::A3xx)
      registers.write32(reg_byte(cp_registers(p.generation).queue_thresholds), p.queue_thresholds);
    return BringUpError::None;
  }
  if (program_instruction_bases(registers, p.generation, p.pm4_or_sqe_address, p.pfp_address, p.aqe_address, p.aqe_lpac) != LoadError::None) [[unlikely]]
    return BringUpError::Firmware;
  return BringUpError::None;
}

BringUpError program_ring(driver::IRegisterSpace& registers, const CpBringUp& p) {
  const CpRegisters& cp = cp_registers(p.generation);
  uint32_t cntl = 0;
  if (!rb_cntl_value(p.ring->size_dwords() * 4, p.rptr_block_bytes, !p.rptr.no_update, &cntl)) [[unlikely]] return BringUpError::Ring;
  if (cp.rb_base_64) {
    registers.write64_split(reg_byte(cp.rb_base), p.ring->gpu_address());
  } else {
    if (p.ring->gpu_address() > 0xFFFFFFFFull) [[unlikely]] return BringUpError::Ring;
    registers.write32(reg_byte(cp.rb_base), static_cast<uint32_t>(p.ring->gpu_address()));
  }
  registers.write32(reg_byte(cp.rb_cntl), cntl);
  if (p.rptr.shadow_buffer) {
    registers.write64_split(reg_byte(cp.rb_rptr_addr), p.memptrs->address_of(kMemptrsRptr));
    if (cp.bv_rb_rptr_addr != kNoRegister) registers.write64_split(reg_byte(cp.bv_rb_rptr_addr), p.memptrs->address_of(kMemptrsBvRptr));
    p.memptrs->set_rptr(0);
    p.memptrs->set_bv_rptr(0);
    p.memptrs->clean();
  }
  return BringUpError::None;
}

void start_cp(driver::IRegisterSpace& registers, Generation generation) {
  const CpRegisters& cp = cp_registers(generation);
  if (generation <= Generation::A4xx) registers.write32(reg_byte(cp.me_cntl), 0);
  else if (generation == Generation::A5xx) registers.write32(reg_byte(cp.pfp_me_cntl), 0);
  else registers.write32(reg_byte(cp.sqe_cntl), 1);
}

}  // namespace

bool halt_cp(driver::IRegisterSpace& registers, Generation generation) {
  const CpRegisters& cp = cp_registers(generation);
  if (generation <= Generation::A4xx) {
    registers.write32(reg_byte(cp.me_cntl), kMeCntlHalt);
    return true;
  }
  if (generation >= Generation::A6xx) {
    registers.write32(reg_byte(cp.sqe_cntl), kSqeCntlHalt);
    return true;
  }
  // A5xx: the document gives only the release value (0) of CP_PFP_ME_CNTL, not a halt value (status file, open gaps).
  return false;
}

// Steps 8 to 10, after the CP was started.
BringUpError run_started_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& p, WptrDoorbell& doorbell,
                            IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time);

// Step 9 (below bring_up_cp).
BringUpError leave_secure_mode(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& p, WptrDoorbell& doorbell,
                               IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time);

BringUpError bring_up_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& p, WptrDoorbell& doorbell,
                         IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time) {
  if (!p.ring || !p.memptrs || !p.ring->ready() || !p.memptrs->valid()) [[unlikely]] return BringUpError::Ring;
  // Step 1.
  if (p.generation <= Generation::A4xx && p.halt_first) (void)halt_me(registers, p.generation);
  // Step 2.
  if (p.generation >= Generation::A3xx) {
    if (program_protect(registers, p.generation, p.protect_table, p.pipes) != InitError::None) [[unlikely]] return BringUpError::Protect;
    if (program_apriv(registers, p.generation, p.has_apriv, p.pipes, p.apriv_pipes) != InitError::None) [[unlikely]] return BringUpError::Protect;
  }
  // Step 3.
  p.ring->reset();
  p.memptrs->set_rptr(0);
  p.memptrs->set_bv_fence(p.last_fence_completed);
  if (fence_before(p.last_fence_issued, p.memptrs->fence())) p.memptrs->set_fence(p.last_fence_issued);
  p.memptrs->clean();
  // Step 4.
  const BringUpError firmware = load_firmware(registers, p);
  if (firmware != BringUpError::None) [[unlikely]] return firmware;
  // Step 5.
  const BringUpError ring = program_ring(registers, p);
  if (ring != BringUpError::None) [[unlikely]] return ring;
  // Step 6.
  if (p.preemption != nullptr && p.generation >= Generation::A5xx && !p.preemption->program()) [[unlikely]] return BringUpError::Preemption;
  // Step 7.
  start_cp(registers, p.generation);
  const BringUpError started = run_started_cp(registers, allocator, p, doorbell, rptr, idle, time);
  // A failed bring-up does not leave the CP running.
  if (started != BringUpError::None) [[unlikely]] (void)halt_cp(registers, p.generation);
  return started;
}

BringUpError run_started_cp(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& p, WptrDoorbell& doorbell,
                            IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time) {
  // Step 8.
  List<uint32_t> stream(allocator);
  StreamWriter writer(p.generation, stream);
  write_me_init(writer, p.me_init);
  if (!writer.ok()) [[unlikely]] return writer.error() == WriterError::OutOfMemory ? BringUpError::OutOfMemory : BringUpError::Stream;
  BringUpError sent = submit_to_ring(*p.ring, *p.memptrs, p.generation, p.rptr, allocator, stream.view(), doorbell, rptr, time);
  if (sent != BringUpError::None) [[unlikely]] return sent;
  if (wait_idle(rptr, p.ring->committed(), idle, time) != IdleStatus::Idle) [[unlikely]] return BringUpError::NotIdle;
  // Step 9.
  const BringUpError secure = leave_secure_mode(registers, allocator, p, doorbell, rptr, idle, time);
  if (secure != BringUpError::None) [[unlikely]] return secure;
  // Step 10.
  if (!p.start_preemption) return BringUpError::None;
  if (p.generation < Generation::A6xx || p.preempt_start.generation != p.generation) [[unlikely]] return BringUpError::Preemption;
  List<uint32_t> start(allocator);
  StreamWriter start_writer(p.generation, start);
  emit_preemption_start(start_writer, p.preempt_start);
  if (!start_writer.ok()) [[unlikely]] return start_writer.error() == WriterError::OutOfMemory ? BringUpError::OutOfMemory : BringUpError::Preemption;
  sent = submit_to_ring(*p.ring, *p.memptrs, p.generation, p.rptr, allocator, start.view(), doorbell, rptr, time);
  if (sent != BringUpError::None) [[unlikely]] return sent;
  if (wait_idle(rptr, p.ring->committed(), idle, time) != IdleStatus::Idle) [[unlikely]] return BringUpError::NotIdle;
  return BringUpError::None;
}

BringUpError leave_secure_mode(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const CpBringUp& p, WptrDoorbell& doorbell,
                               IRptrReader& rptr, ICpIdleTest& idle, driver::ITimeSource& time) {
  switch (secure_exit(p.generation, p.zap)) {
    case SecureExit::NotNeeded:
      return BringUpError::None;
    case SecureExit::SetSecureMode0: {
      List<uint32_t> secure(allocator);
      StreamWriter secure_writer(p.generation, secure);
      secure_writer.set_secure_mode(false);
      if (!secure_writer.ok()) [[unlikely]] return BringUpError::OutOfMemory;
      const BringUpError sent = submit_to_ring(*p.ring, *p.memptrs, p.generation, p.rptr, allocator, secure.view(), doorbell, rptr, time);
      if (sent != BringUpError::None) [[unlikely]] return sent;
      if (wait_idle(rptr, p.ring->committed(), idle, time) != IdleStatus::Idle) [[unlikely]] return BringUpError::NotIdle;
      return BringUpError::None;
    }
    case SecureExit::TrustCntlZero:
      if (p.secvid_trust_cntl == kNoRegister) [[unlikely]] return BringUpError::ZapFailed;
      registers.write32(reg_byte(p.secvid_trust_cntl), 0);
      return BringUpError::None;
    case SecureExit::RetryLater:
      return BringUpError::ZapRetry;
    case SecureExit::Fail:
      return BringUpError::ZapFailed;
  }
  return BringUpError::ZapFailed;
}

}  // namespace hardware::adreno_cs
