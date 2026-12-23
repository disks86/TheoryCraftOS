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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t kRegisterPollInterval = 0x20;   // 10.5: register polls
constexpr uint32_t kFencePollInterval = 4;         // 10.5: fence polls
// Packet sizes in words (10.5).
constexpr uint32_t kWaitWords = 7, kWriteRegWords = 5, kReleaseMemWords = 8, kIbWords = 4, kCondExecWords = 5;
constexpr uint32_t kContextControlWords = 3, kFrameControlWords = 2, kOneWordPacket = 2;
}  // namespace

// --- 6.9 HDP ---------------------------------------------------------------------------------------------------------------------------

uint32_t hdp_remap_hole_byte(IpVersion nbio, uint32_t cpu_page_bytes) {
  if (nbio.major == 7 && nbio.minor == 9) return 0x1A000;
  if (nbio.major == 7 && nbio.minor == 11) return 0x44000;
  return 0x80000u - cpu_page_bytes;
}

bool hdp_uses_remap(const HdpPlatform& p) { return !p.virtual_function && p.cpu_page_bytes == 4096; }

bool hdp_flush_needed(const HdpPlatform& p) { return !p.x86_apu_not_passed_through && !p.xgmi_cpu_attached; }

bool hdp_has_read_cache_invalidate(IpVersion hdp) {
  if (hdp.major == 4) return !(hdp.minor == 4 && (hdp.revision == 0 || hdp.revision == 2 || hdp.revision == 5));
  return hdp.major == 5 && hdp.minor == 0;
}

Optional<uint32_t> hdp_flush_bit_cp(uint32_t me, uint32_t pipe) {
  if (me == 0 && pipe < 2) return 1u << pipe;            // CP0, CP1
  if (me == 1 && pipe < 4) return 1u << (2 + pipe);      // CP2 .. CP5
  if (me == 2 && pipe < 4) return 1u << (6 + pipe);      // CP6 .. CP9
  return {};
}

Optional<uint32_t> hdp_flush_bit_sdma(uint32_t instance) {
  if (instance < 2) return 1u << (10 + instance);
  return {};
}

HdpFlushPlan hdp_flush_plan(const HdpPlatform& platform, const HdpRegisters& registers, bool kiq_running) {
  HdpFlushPlan plan;
  if (!hdp_flush_needed(platform)) return plan;
  if (platform.sriov_runtime && kiq_running) {
    plan.path = HdpPath::kKiq;
    plan.reg = registers.nbio_flush_cntl;
    return plan;
  }
  if (hdp_uses_remap(platform)) {
    plan.path = HdpPath::kRemap;
    plan.reg = hdp_remap_hole_byte(platform.nbio, platform.cpu_page_bytes) / 4;
    return plan;
  }
  plan.path = HdpPath::kNbio;
  plan.reg = registers.nbio_flush_cntl;
  return plan;
}

bool hdp_flush_cpu(AmdCoreMmio& mmio, const HdpFlushPlan& plan, const HdpRegisters& registers) {
  if (plan.path == HdpPath::kSkipped) return true;
  if (plan.path == HdpPath::kKiq || plan.reg == kNoRegister) [[unlikely]] return false;
  mmio.write(plan.reg, 0);
  (void)mmio.read(registers.memsize);   // the read makes sure the write has landed
  return true;
}

void hdp_invalidate_cpu(AmdCoreMmio& mmio, const HdpPlatform& platform, const HdpRegisters& registers) {
  if (!hdp_flush_needed(platform) || !hdp_has_read_cache_invalidate(platform.hdp) || registers.read_cache_invalidate == kNoRegister) return;
  mmio.write(registers.read_cache_invalidate, 1);
  (void)mmio.read(registers.read_cache_invalidate);
}

// --- 9.7 ring VM flush ------------------------------------------------------------------------------------------------------------------

bool ring_vm_flush_for(const AmdCoreVmHub& hub, uint32_t engine, uint32_t vmid, FlushType type, uint64_t pde, bool semaphore, RingVmFlush* out) {
  if (engine >= kInvalidationEngines || vmid > 15) [[unlikely]] return false;
  const reg::HubLayout& l = hub.layout();
  RingVmFlush f;
  uint32_t sem = 0, req = 0, ack = 0, lo = 0, hi = 0;
  if (!hub.word(l.inv_sem, &sem) || !hub.word(l.inv_req, &req) || !hub.word(l.inv_ack, &ack) || !hub.word(l.context0_base_lo, &lo) ||
      !hub.word(l.context0_base_hi, &hi)) [[unlikely]] {
    return false;
  }
  f.semaphore = semaphore;
  f.sem_reg = sem + engine;
  f.req_reg = req + engine;
  f.ack_reg = ack + engine;
  f.base_lo_reg = lo + 2 * vmid;
  f.base_hi_reg = hi + 2 * vmid;
  f.engine = engine;
  f.request = invalidate_request(l, vmid, type);
  f.vmid = vmid;
  f.pde = pde;
  *out = f;
  return true;
}

uint32_t ring_vm_flush_words(const RingVmFlush& f) {
  return (f.semaphore ? kWaitWords + kWriteRegWords : 0) + 2 * kWriteRegWords + kWaitWords + (f.pfp_sync ? kOneWordPacket : 0) +
         (f.pasid_lut_reg != kNoRegister ? kWriteRegWords : 0);
}

void emit_ring_vm_flush(AmdCorePm4Writer& w, const RingVmFlush& f, bool gfx_ring) {
  const CpEngine engine = gfx_ring ? CpEngine::kPfp : CpEngine::kMe;
  if (f.vmid > 15) [[unlikely]] {
    w.refuse();
    return;
  }
  if (f.semaphore) w.wait_register(f.sem_reg, 1, 1, WaitFunction::kEqual, kRegisterPollInterval, CpEngine::kMe);
  w.write_register(f.base_lo_reg, lo32(f.pde), engine);
  w.write_register(f.base_hi_reg, hi32(f.pde), engine);
  w.write_then_wait(f.req_reg, f.ack_reg, f.request, 1u << f.vmid, kRegisterPollInterval, CpEngine::kMe);
  if (f.semaphore) w.write_register(f.sem_reg, 0, engine);
  if (f.pfp_sync) w.pfp_sync_me();
  if (f.pasid_lut_reg != kNoRegister) w.write_register(f.pasid_lut_reg, f.pasid, engine);
}

void emit_ring_vm_flush(AmdCoreSdmaWriter& w, const RingVmFlush& f) {
  if (f.semaphore) w.poll_register(f.sem_reg, 1, 1, SdmaPollFunction::kEqual, kSdmaHdpFlushInterval, kSdmaHdpFlushRetry);
  w.register_write(f.base_lo_reg, lo32(f.pde));
  w.register_write(f.base_hi_reg, hi32(f.pde));
  w.vm_invalidation(f.engine, f.request, f.vmid);
  if (f.semaphore) w.register_write(f.sem_reg, 0);
  if (f.pasid_lut_reg != kNoRegister) w.register_write(f.pasid_lut_reg, f.pasid);
}

// --- 10.4 submission frame --------------------------------------------------------------------------------------------------------------

uint32_t kernel_job_words(const KernelJob& j) {
  uint64_t n = 0;
  n += j.pipeline_sync ? kWaitWords : 0;
  n += j.vm_flush ? ring_vm_flush_words(j.vm) + kReleaseMemWords : 0;
  n += j.preamble.size();
  n += j.cond_exec ? kCondExecWords : 0;
  n += j.hdp_flush ? kWaitWords : 0;
  n += (!j.compute && j.context_control) ? kContextControlWords : 0;
  n += (!j.compute && j.frame_control) ? 2 * kFrameControlWords : 0;
  n += (j.compute && j.reset_gds_max_wave) ? kWriteRegWords : 0;
  n += uint64_t{kIbWords} * j.ibs.size();
  n += j.hdp_invalidate ? kWriteRegWords : 0;
  n += j.user_fence ? kReleaseMemWords : 0;
  n += kReleaseMemWords;
  n += (!j.compute && j.switch_buffer) ? kOneWordPacket : 0;
  return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(n);
}

void emit_kernel_job(AmdCorePm4Writer& w, const KernelJob& j, uint64_t fence_address, uint64_t cond_exec_address) {
  const bool gfx = !j.compute;
  const CpEngine engine = gfx ? CpEngine::kPfp : CpEngine::kMe;
  // Step 2: the VM part.
  if (j.pipeline_sync) w.wait_memory(fence_address, j.last_sequence, 0xFFFFFFFFu, WaitFunction::kEqual, kFencePollInterval, engine);
  if (j.vm_flush) {
    RingVmFlush vm = j.vm;
    vm.pfp_sync = vm.pfp_sync && gfx;
    emit_ring_vm_flush(w, vm, gfx);
    w.release_mem(fence_address, j.vm_fence_sequence, 0);
  }
  // Step 3: the per-generation preamble, then the conditional execute.
  for (uint32_t word : j.preamble) w.word(word);
  // A plain index rather than an Optional (GCC 14 reports a false maybe-uninitialized on its storage at -O1). A failed COND_EXEC
  // marks the writer failed, and patch_cond_exec() then writes nothing, so the 0 of an absent result is never used.
  const uint32_t cond_index = j.cond_exec ? w.cond_exec(cond_exec_address).value_or(0u) : 0u;
  // Step 4.
  if (j.hdp_flush) w.write_then_wait(j.hdp_request_reg, j.hdp_done_reg, j.hdp_bit, j.hdp_bit, kRegisterPollInterval, engine);
  // Steps 5 and 6.
  if (gfx && j.context_control) w.context_control(j.context_switch);
  if (gfx && j.frame_control) w.frame_control(false, j.tmz);
  // Step 7 (compute: GDS_COMPUTE_MAX_WAVE_ID first).
  if (j.compute && j.reset_gds_max_wave) w.write_register(j.gds_max_wave_reg, j.gds_max_wave_value, CpEngine::kMe);
  for (const JobIb& ib : j.ibs) {
    IbOptions options = ib.options;
    options.compute = j.compute;
    w.indirect_buffer(ib.address, ib.size_words, options);
  }
  // Steps 8 and 9.
  if (gfx && j.frame_control) w.frame_control(true, j.tmz);
  if (j.hdp_invalidate) w.write_register(j.hdp_invalidate_reg, 1, engine);
  // Step 10.
  if (j.user_fence) w.release_mem(j.user_fence_address, j.user_fence_value, kFenceFlag64Bit | kFenceFlagWritebackOnly);
  w.release_mem(fence_address, j.sequence, j.interrupt ? kFenceFlagInterrupt : 0);
  // Step 11.
  if (j.cond_exec) w.patch_cond_exec(cond_index);
  // Step 12 (the commit is the caller's).
  if (gfx && j.switch_buffer) w.switch_buffer();
}

// --- 10.10 ring and IB tests ------------------------------------------------------------------------------------------------------------

RingTestResult ring_test_pm4(AmdCoreRing& ring, AmdCoreMmio& mmio, CpGeneration generation, uint32_t scratch_reg, bool kiq) {
  mmio.write(scratch_reg, kRingTestPreset);
  const uint32_t words = kiq ? kWriteRegWords : 3;
  uint32_t start = 0;
  if (ring.begin(words, &start) != RingError::kNone) [[unlikely]] return RingTestResult::kNoRoom;
  AmdCorePm4Writer w(ring.words(), start, words, generation);
  if (kiq) {
    w.write_register(scratch_reg, kRingTestValue);
  } else {
    w.set_register(pm4::RegisterSpace::kUconfig, scratch_reg, kRingTestValue);
  }
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return RingTestResult::kBadPacket;
  }
  ring.commit(w.written());
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    if (mmio.read(scratch_reg) == kRingTestValue) return RingTestResult::kPassed;
    mmio.time().delay_us(1);
  }
  ring.set_ready(false);
  return RingTestResult::kTimeout;
}

namespace {
// A write-back slot preset to the test pattern, given back on every path.
class TestSlot {
 public:
  explicit TestSlot(AmdCoreWriteback& wb) : wb_(wb) {
    const Optional<uint32_t> got = wb.allocate();
    if (got) {
      slot_ = got.value();
      wb.write(slot_, kRingTestPreset);
    }
  }
  ~TestSlot() {
    if (slot_ != kNone) wb_.free(slot_);
  }
  TestSlot(const TestSlot&) = delete;
  TestSlot& operator=(const TestSlot&) = delete;
  bool valid() const { return slot_ != kNone; }
  uint64_t address() const { return wb_.gpu_address(slot_); }
  uint32_t value() const { return wb_.read(slot_); }

 private:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  AmdCoreWriteback& wb_;
  uint32_t slot_ = kNone;
};
}  // namespace

RingTestResult ring_test_sdma(AmdCoreRing& ring, AmdCoreMmio& mmio, SdmaVersion version) {
  TestSlot slot(ring.writeback());
  if (!slot.valid()) [[unlikely]] return RingTestResult::kNoWriteback;
  constexpr uint32_t kWords = 5;
  uint32_t start = 0;
  if (ring.begin(kWords, &start) != RingError::kNone) [[unlikely]] return RingTestResult::kNoRoom;
  AmdCoreSdmaWriter w(ring.words(), start, kWords, version);
  const uint32_t value = kRingTestValue;
  w.write_linear(slot.address(), ArrayView<const uint32_t>(&value, 1));
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return RingTestResult::kBadPacket;
  }
  ring.commit(w.written());
  for (uint32_t i = 0; i < kRingTestReads; ++i) {
    if (slot.value() == kRingTestValue) return RingTestResult::kPassed;
    mmio.time().delay_us(1);
  }
  ring.set_ready(false);
  return RingTestResult::kTimeout;
}

uint32_t ib_test_timeout_ms(RingType type, bool xgmi_hive, bool sriov_runtime, bool virtual_function) {
  switch (type) {
    case RingType::kGfx:
    case RingType::kCompute:
    case RingType::kSdma:
    case RingType::kSdmaPage:
      if (sriov_runtime) return 8000;
      return xgmi_hive ? 2000 : 1000;
    case RingType::kVideo:
    case RingType::kJpeg:
      return virtual_function ? 8000 : 1000;
    case RingType::kKiq:
    case RingType::kMes:
      break;
  }
  return 1000;
}

namespace {
RingTestResult finish_ib_test(AmdCoreRing& ring, AmdCoreFences& fences, uint64_t sequence, const TestSlot& slot, uint32_t timeout_ms) {
  const driver::FenceStatus status = fences.wait(sequence, uint64_t{timeout_ms} * 1000);
  if (status != driver::FenceStatus::Done) [[unlikely]] {
    ring.set_ready(false);
    return RingTestResult::kFenceTimeout;
  }
  if (slot.value() != kRingTestValue) [[unlikely]] {
    ring.set_ready(false);
    return RingTestResult::kWrongValue;
  }
  return RingTestResult::kPassed;
}
}  // namespace

RingTestResult ib_test_pm4(AmdCoreRing& ring, AmdCoreFences& fences, CpGeneration generation, ArrayView<uint32_t> ib, uint64_t ib_address,
                           uint32_t timeout_ms) {
  TestSlot slot(ring.writeback());
  if (!slot.valid()) [[unlikely]] return RingTestResult::kNoWriteback;
  AmdCorePm4Writer body(ib, generation);
  const uint32_t value = kRingTestValue;
  body.write_memory(slot.address(), ArrayView<const uint32_t>(&value, 1));
  if (!body.ok()) [[unlikely]] return RingTestResult::kBadPacket;
  const Optional<uint64_t> sequence = fences.next();
  if (!sequence) [[unlikely]] return RingTestResult::kNoRoom;
  constexpr uint32_t kWords = kIbWords + kReleaseMemWords;
  uint32_t start = 0;
  if (ring.begin(kWords, &start) != RingError::kNone) [[unlikely]] return RingTestResult::kNoRoom;
  AmdCorePm4Writer w(ring.words(), start, kWords, generation);
  IbOptions options;
  options.compute = ring.type() == RingType::kCompute;
  w.indirect_buffer(ib_address, body.written(), options);
  w.release_mem(ring.slot_address(ring.fence_slot()), lo32(sequence.value()), kFenceFlagInterrupt);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return RingTestResult::kBadPacket;
  }
  ring.commit(w.written());
  return finish_ib_test(ring, fences, sequence.value(), slot, timeout_ms);
}

RingTestResult ib_test_sdma(AmdCoreRing& ring, AmdCoreFences& fences, SdmaVersion version, ArrayView<uint32_t> ib, uint64_t ib_address,
                            uint32_t timeout_ms) {
  TestSlot slot(ring.writeback());
  if (!slot.valid()) [[unlikely]] return RingTestResult::kNoWriteback;
  AmdCoreSdmaWriter body(ib, version);
  const uint32_t value = kRingTestValue;
  body.write_linear(slot.address(), ArrayView<const uint32_t>(&value, 1));
  body.nop(1);
  body.nop(1);
  body.nop(1);
  if (!body.ok()) [[unlikely]] return RingTestResult::kBadPacket;
  const Optional<uint64_t> sequence = fences.next();
  if (!sequence) [[unlikely]] return RingTestResult::kNoRoom;
  constexpr uint32_t kWords = 7 + kSdmaIndirectWords + 4 + 2;   // alignment NOPs, INDIRECT, FENCE, TRAP
  uint32_t start = 0;
  if (ring.begin(kWords, &start) != RingError::kNone) [[unlikely]] return RingTestResult::kNoRoom;
  AmdCoreSdmaWriter w(ring.words(), start, kWords, version);
  w.indirect(ib_address, body.written(), 0);
  w.fence(ring.slot_address(ring.fence_slot()), lo32(sequence.value()), false, true);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return RingTestResult::kBadPacket;
  }
  ring.commit(w.written());
  return finish_ib_test(ring, fences, sequence.value(), slot, timeout_ms);
}

}  // namespace hardware::amd_core
