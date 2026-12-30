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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;
namespace g10 = amd_core::packet::pm4_gfx10;
using amd_core::AmdCorePm4Writer;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t kPage = 4096;
constexpr uint32_t kDstSelPreemptMeta = 8;   // WRITE_DATA DST_SEL 8: the CP's preemption metadata (Navi1x.md 10.5)
constexpr uint32_t kEngineSelDe = 1;
constexpr uint32_t kMaxIbWords = (1u << 20) - 1;

// The words a WRITE_DATA of the DE record takes: header, control, address low, high, 27 data words.
constexpr uint32_t kDeMetaPacketWords = 4 + kDeMetaDwords;

bool ib_ok(const JobIb& ib) { return ib.words != 0 && ib.words <= kMaxIbWords && (ib.gpu & 3) == 0 && (ib.gpu >> 48) == 0; }

void emit_de_meta(AmdCorePm4Writer& w, const GfxJob& job) {
  if (w.room() < kDeMetaPacketWords) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint64_t address = job.csa_gpu + uint64_t{kDeMetaDwordOffset} * 4;
  w.word(amd_core::pm4::type3_header(g10::write_data::kOpcode, kDeMetaPacketWords - 2));
  w.word(g10::write_data::kDstSel.place(kDstSelPreemptMeta) | g10::write_data::kWrConfirm.place(1) |
         kEngineSelDe << g10::write_data::kWriteDataEngineSelShift);
  w.word(lo32(address));
  w.word(hi32(address));
  const bool resume = job.pre_resume && job.de_resume_payload.size() == kDeMetaDwords;
  for (uint32_t i = 0; i < kDeMetaDwords; ++i) {
    uint32_t value = resume ? job.de_resume_payload[i] : 0;
    value = i == kDeMetaGdsBackupLo ? lo32(job.gds_backup_gpu) : value;
    value = i == kDeMetaGdsBackupHi ? hi32(job.gds_backup_gpu) : value;
    w.word(value);
  }
}

}  // namespace

const char* submit_status_name(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::kOk: return "ok";
    case SubmitStatus::kBadJob: return "bad job";
    case SubmitStatus::kNoRoom: return "no room";
    case SubmitStatus::kTimeout: return "timeout";
    case SubmitStatus::kNotReady: return "not ready";
    case SubmitStatus::kUnreachable: return "unreachable";
  }
  return "?";
}

Optional<uint64_t> csa_gds_backup_address(uint64_t csa_gpu, uint64_t csa_bytes, uint64_t gds_bytes) {
  if (gds_bytes > csa_bytes || csa_bytes < kGfxMetaDataBytes || csa_gpu > ~uint64_t{0} - csa_bytes) [[unlikely]] return {};
  const uint64_t start = csa_gpu + csa_bytes - gds_bytes;
  if (start > ~uint64_t{0} - (kPage - 1)) [[unlikely]] return {};
  const uint64_t aligned = (start + kPage - 1) & ~(kPage - 1);
  // The GDS image must stay inside the CSA and past the metadata block.
  if (aligned - csa_gpu < kGfxMetaDataBytes || aligned - csa_gpu > csa_bytes - gds_bytes) [[unlikely]] return {};
  return aligned;
}

uint32_t job_words(const GfxJob& job) {
  // Packet sizes (header included): COND_EXEC 5, WRITE_DATA of a register 5, WAIT_REG_MEM 7, CONTEXT_CONTROL 3, FRAME_CONTROL 2,
  // ACQUIRE_MEM 8, INDIRECT_BUFFER 4, RELEASE_MEM 8.
  constexpr uint32_t kCondExec = 5, kWriteReg = 5, kWait = 7, kContextControl = 3, kFrameControl = 2, kAcquire = 8, kIb = 4, kRelease = 8;
  const bool gfx = !job.compute;
  const bool needs_de_meta = gfx && job.f32_firmware && job.vmid != 0;
  uint64_t n = 0;
  n += job.cond_exec ? kCondExec : 0;
  // The VM switch of 9.5: (MMHUB) semaphore wait, the two base words, REQ / ACK, (MMHUB) semaphore release; counted with the semaphore.
  n += job.hub != nullptr ? kWait + 2 * kWriteReg + kWait + kWriteReg : 0;
  n += job.vm_extra.size();
  n += job.pipeline_sync ? kWait : 0;
  n += gfx ? kContextControl + 2 * kFrameControl : 0;
  n += job.memory_sync ? kAcquire : 0;
  const uint32_t per_ib = kIb + (needs_de_meta ? kDeMetaPacketWords : 0) + (job.set_gds_max_wave_id ? kWriteReg : 0);
  n += uint64_t{per_ib} * job.ibs.size();
  // An end and a new begin wherever the TMZ state changes between two IBs.
  if (gfx && job.per_ib_secure) {
    for (size_t i = 1; i < job.ibs.size(); ++i) n += job.ibs[i].secure != job.ibs[i - 1].secure ? 2 * kFrameControl : 0;
  }
  n += job.user_fence ? kRelease : 0;
  n += kRelease;
  return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(n);
}

SubmitStatus emit_job(AmdNavi3xGc& gc, AmdCorePm4Writer& w, const GfxJob& job) {
  bool ibs_ok = job.ibs.size() != 0;
  bool any_secure = false, any_preemptible = false;
  for (const JobIb& ib : job.ibs) {
    ibs_ok &= ib_ok(ib);
    any_secure |= ib.secure;
    any_preemptible |= ib.preemptible;
  }
  const bool needs_de_meta = !job.compute && job.f32_firmware && job.vmid != 0;
  const bool compute_bad = job.compute && (job.preemptible || job.pre_resume || job.tmz || any_secure || any_preemptible);
  if (!ibs_ok || job.vmid > 15 || w.generation() != amd_core::CpGeneration::kGfx11 || (job.cond_exec && (job.cond_exec_gpu & 3) != 0) ||
      (job.pipeline_sync && (job.previous_fence_gpu & 3) != 0) || compute_bad ||
      (needs_de_meta && (job.csa_gpu == 0 || (job.csa_gpu & 3) != 0)) ||
      (job.pre_resume && needs_de_meta && job.de_resume_payload.size() != kDeMetaDwords) || (!job.compute && job.set_gds_max_wave_id) ||
      (job.user_fence && ((job.user_fence_gpu & 7) != 0 || job.user_fence_gpu == 0 || (job.user_fence_gpu >> 48) != 0)) ||
      (job.per_ib_secure && job.tmz)) [[unlikely]] {
    w.refuse();
    return SubmitStatus::kBadJob;
  }
  // 1.
  Optional<uint32_t> cond_count;
  if (job.cond_exec) {
    cond_count = w.cond_exec(job.cond_exec_gpu, false);
    if (!cond_count) [[unlikely]] return SubmitStatus::kNoRoom;
  }
  // 2.
  if (job.hub != nullptr) {
    if (!job.hub->emit_vm_flush(w, job.vm_engine, job.vmid, job.pde, job.vm_semaphore)) [[unlikely]] {
      return w.ok() ? SubmitStatus::kBadJob : SubmitStatus::kNoRoom;
    }
  }
  for (const uint32_t word : job.vm_extra) w.word(word);
  if (job.pipeline_sync) {
    w.wait_memory(job.previous_fence_gpu, job.previous_sequence, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, kPipelineSyncInterval,
                  job.compute ? amd_core::CpEngine::kMe : amd_core::CpEngine::kPfp);
  }
  // 3, 4. The TMZ state of the frame: the job's, or the first IB's when it follows each IB.
  bool frame_tmz = job.per_ib_secure ? job.ibs[0].secure : job.tmz;
  if (!job.compute) {
    w.context_control(job.context_switch);
    w.frame_control(false, frame_tmz);
  }
  if (job.memory_sync) emit_acquire_mem_all(w);
  // 5.
  for (const JobIb& ib : job.ibs) {
    if (!job.compute && job.per_ib_secure && ib.secure != frame_tmz) {
      w.frame_control(true, frame_tmz);
      frame_tmz = ib.secure;
      w.frame_control(false, frame_tmz);
    }
    if (needs_de_meta) emit_de_meta(w, job);
    if (job.set_gds_max_wave_id) {
      // The document names SET_CONFIG_REG; GDS_COMPUTE_MAX_WAVE_ID (dword 0x3348) lies outside the 10.3 config range, so it is written
      // with WRITE_DATA (status file).
      w.write_register(reg::gc_dword(gc.at<gc::GdsComputeMaxWaveId>()), gc::GdsComputeMaxWaveId::kMaxWaveId.place(job.gds_max_wave_id),
                       amd_core::CpEngine::kMe, false);
    }
    amd_core::IbOptions options;
    options.compute = job.compute;
    options.vmid = job.vmid;
    options.preemptible = !job.compute && (job.preemptible || ib.preemptible);
    options.pre_resume = !job.compute && job.pre_resume;
    w.indirect_buffer(ib.gpu, ib.words, options);
  }
  if (cond_count) w.patch_cond_exec(*cond_count);
  // The CS user fence (64 bits, no interrupt: the ring fence after it raises the interrupt), then 6 and the frame end.
  if (job.user_fence) {
    w.release_mem(job.user_fence_gpu, job.user_fence_value, amd_core::kFenceFlag64Bit | (job.fence_flags & amd_core::kFenceFlagWritebackOnly));
  }
  w.release_mem(job.fence_gpu, job.sequence, job.fence_flags);
  if (!job.compute) w.frame_control(true, frame_tmz);
  return w.ok() ? SubmitStatus::kOk : SubmitStatus::kNoRoom;
}

void emit_acquire_mem_all(AmdCorePm4Writer& w) {
  if (w.room() < 8) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(amd_core::pm4::type3_header(g10::acquire_mem::kOpcode, 6));
  w.word(0);            // COHER_CNTL
  w.word(0xFFFFFFFFu);  // size
  w.word(0x00FFFFFFu);  // size high
  w.word(0);            // base
  w.word(0);            // base high
  w.word(0x0000000Au);  // poll interval
  w.word(kAcquireMemGcrAll);
}

SubmitStatus emit_shadow_binding(AmdCorePm4Writer& w, const ShadowBinding& b) {
  constexpr uint64_t kAlignMask = kShadowBindingAlign - 1;
  const bool aligned = ((b.shadow_gpu | b.gds_backup_gpu | b.csa_gpu) & kAlignMask) == 0;
  const bool in_range = ((b.shadow_gpu | b.gds_backup_gpu | b.csa_gpu) >> 48) == 0;
  if (!aligned || !in_range || (b.cond_exec_gpu & 3) != 0 || b.ib_vmid > 15 || (b.shadow_gpu == 0 && b.ib_vmid != 0) ||
      w.generation() != amd_core::CpGeneration::kGfx11) [[unlikely]] {
    w.refuse();
    return SubmitStatus::kBadJob;
  }
  constexpr uint32_t kBodyWords = 8;
  const Optional<uint32_t> count = w.cond_exec(b.cond_exec_gpu, false);
  if (!count || w.room() < kBodyWords + 1) [[unlikely]] {
    w.refuse();
    return SubmitStatus::kNoRoom;
  }
  namespace q = g10::set_q_preemption_mode;
  w.word(amd_core::pm4::type3_header(q::kOpcode, kBodyWords - 1));
  // The low address words carry address bits [31:8] in place: the low byte is zero by the alignment check.
  w.word(lo32(b.shadow_gpu));
  w.word(hi32(b.shadow_gpu));
  w.word(lo32(b.gds_backup_gpu));
  w.word(hi32(b.gds_backup_gpu));
  w.word(lo32(b.csa_gpu));
  w.word(hi32(b.csa_gpu));
  w.word(b.ib_vmid << q::kIbVmidShift);
  w.word(static_cast<uint32_t>(q::kInitShadowMem.place(b.init_shadow ? 1 : 0)));
  w.patch_cond_exec(*count);
  return w.ok() ? SubmitStatus::kOk : SubmitStatus::kNoRoom;
}

namespace {

// Reserves `words` on `ring`, runs `emit` on a writer over the reservation and commits it; nothing is committed on failure.
template <class Emit>
SubmitStatus submit(amd_core::AmdCoreRing& ring, uint32_t words, Emit emit) {
  uint32_t start = 0;
  const amd_core::RingError error = ring.begin(words, &start);
  if (error != amd_core::RingError::kNone) [[unlikely]] {
    return error == amd_core::RingError::kNotReady ? SubmitStatus::kNotReady : SubmitStatus::kNoRoom;
  }
  AmdCorePm4Writer w(ring.words(), start, words, amd_core::CpGeneration::kGfx11);
  emit(w);
  if (!w.ok()) [[unlikely]] {
    ring.undo();
    return SubmitStatus::kNoRoom;
  }
  ring.commit(w.written());
  return SubmitStatus::kOk;
}

bool gfx_or_compute(const amd_core::AmdCoreRing& ring) {
  return ring.type() == amd_core::RingType::kGfx || ring.type() == amd_core::RingType::kCompute || ring.type() == amd_core::RingType::kKiq;
}

}  // namespace

SubmitStatus ring_test(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us) {
  if (!gfx_or_compute(ring)) [[unlikely]] return SubmitStatus::kBadJob;
  const reg::Reg scratch = gc.at<gc::ScratchReg0>();
  if (uint64_t{reg::gc_dword(scratch)} * 4 + 4 > gc.mmio().length()) [[unlikely]] return SubmitStatus::kUnreachable;
  gc.write(scratch, kRingTestPreset);
  const SubmitStatus queued = submit(ring, 3, [&](AmdCorePm4Writer& w) {
    w.set_register(amd_core::pm4::RegisterSpace::kUconfig, reg::gc_dword(scratch), kRingTestPattern);
  });
  if (queued != SubmitStatus::kOk) [[unlikely]] {
    ring.set_ready(false);
    return queued;
  }
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return gc.read(scratch) == kRingTestPattern; });
  ring.set_ready(done);
  return done ? SubmitStatus::kOk : SubmitStatus::kTimeout;
}

SubmitStatus submit_clear_state(AmdNavi3xGc& gc, amd_core::AmdCoreRing& ring, uint32_t gfx_ring, uint32_t tile_steering_override) {
  if (ring.type() != amd_core::RingType::kGfx || gfx_ring > 1) [[unlikely]] return SubmitStatus::kBadJob;
  // Ring 0 carries the whole buffer; ring 1 the two words of CLEAR_STATE 0.
  const uint32_t words = gfx_ring == 0 ? clear_state_words() : 2;
  if (gfx_ring == 0) program_gfx_context_limits(gc);
  return submit(ring, words, [&](AmdCorePm4Writer& w) { (void)emit_clear_state(w, gfx_ring, tile_steering_override); });
}

SubmitStatus ring_test_memory(amd_core::AmdCoreRing& ring, driver::ITimeSource& time, uint64_t timeout_us) {
  if (!gfx_or_compute(ring)) [[unlikely]] return SubmitStatus::kBadJob;
  amd_core::AmdCoreWriteback& wb = ring.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return SubmitStatus::kNoRoom;
  wb.write(*slot, kRingTestPreset);
  const uint32_t pattern = kRingTestPattern;
  const SubmitStatus queued =
      submit(ring, 5, [&](AmdCorePm4Writer& w) { w.write_memory(wb.gpu_address(*slot), ArrayView<const uint32_t>(&pattern, 1)); });
  if (queued != SubmitStatus::kOk) [[unlikely]] {
    wb.free(*slot);
    ring.set_ready(false);
    return queued;
  }
  const bool done = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return wb.read(*slot) == kRingTestPattern; });
  wb.free(*slot);
  ring.set_ready(done);
  return done ? SubmitStatus::kOk : SubmitStatus::kTimeout;
}

SubmitStatus ib_test(amd_core::AmdCoreRing& ring, ArrayView<uint32_t> ib, uint64_t ib_gpu, driver::ITimeSource& time, uint64_t timeout_us) {
  constexpr uint32_t kIbWords = 5;
  if (!gfx_or_compute(ring) || ib.size() < kIbWords || (ib_gpu & 3) != 0) [[unlikely]] return SubmitStatus::kBadJob;
  amd_core::AmdCoreWriteback& wb = ring.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return SubmitStatus::kNoRoom;
  wb.write(*slot, kRingTestPreset);
  const uint32_t pattern = kRingTestPattern;
  AmdCorePm4Writer ib_writer(ib.first(kIbWords), amd_core::CpGeneration::kGfx11);
  ib_writer.write_memory(wb.gpu_address(*slot), ArrayView<const uint32_t>(&pattern, 1));
  if (!ib_writer.ok()) [[unlikely]] {
    wb.free(*slot);
    return SubmitStatus::kBadJob;
  }
  const uint32_t fence = ring.fence_slot();
  const uint32_t sequence = wb.read(fence) + 1;
  const bool compute = ring.type() != amd_core::RingType::kGfx;
  const SubmitStatus queued = submit(ring, 4 + 8, [&](AmdCorePm4Writer& w) {
    amd_core::IbOptions options;
    options.compute = compute;
    w.indirect_buffer(ib_gpu, ib_writer.written(), options);
    w.release_mem(ring.slot_address(fence), sequence, 0);
  });
  if (queued != SubmitStatus::kOk) [[unlikely]] {
    wb.free(*slot);
    return queued;
  }
  const bool signalled = driver::IRegisterSpace::poll(time, timeout_us, 1, [&] { return wb.read(fence) == sequence; });
  const bool written = wb.read(*slot) == kRingTestPattern;
  wb.free(*slot);
  return signalled && written ? SubmitStatus::kOk : SubmitStatus::kTimeout;
}

}  // namespace hardware::amd_navi3x
