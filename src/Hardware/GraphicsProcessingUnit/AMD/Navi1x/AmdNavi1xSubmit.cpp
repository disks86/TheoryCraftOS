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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStructures.hpp"

namespace hardware::amd_navi1x {

namespace {
using amd_core::AmdCorePm4Writer;
using amd_core::CpEngine;

// PM4 opcodes of the Navi1x.Structures.md opcode table.
constexpr uint8_t kOpContextControl = 0x28, kOpWriteData = 0x37, kOpIndirectBuffer = 0x3F, kOpEventWrite = 0x46, kOpReleaseMem = 0x49,
                  kOpAcquireMem = 0x58;

// The barrier's RELEASE_MEM (11.10 step 2): DATA_SEL 1 (32-bit value), INT_SEL 3 (send after the write confirm), DST_SEL 0 (memory).
constexpr uint32_t kBarrierDataSel = 1u << 29, kBarrierIntSel = 3u << 24;
constexpr uint32_t kTimestampEventIndex = 5, kPartialFlushEventIndex = 4;
// WRITE_DATA control of the context-save records (10.4): DST_SEL 8 (context-save area), WR_CONFIRM, ENGINE_SEL 2 (CE) or 1 (PFP).
constexpr uint32_t kWriteDataCsa = 8u << 8 | 1u << 20;
constexpr uint32_t kEngineCe = 2u << 30, kEnginePfp = 1u << 30;
constexpr uint64_t kCsaPage = 4096;
constexpr uint32_t kNoRingSlot = 0xFFFFFFFFu;   // AmdCoreRing's value for a slot the ring does not have
constexpr uint64_t kCsaMetadataBytes = uint64_t{layout::gfx_meta_data::kDwords} * 4;

constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
constexpr uint32_t header(uint8_t opcode, uint32_t payload_words) { return amd_core::pm4::type3_header(opcode, payload_words - 1); }

bool is_timestamp_event(uint32_t type) {
  return type == event::kCacheFlushAndInvTs || type == event::kBottomOfPipeTs || type == event::kFlushAndInvDbDataTs ||
         type == event::kFlushAndInvCbDataTs;
}
bool is_graphics_event(uint32_t type) {
  return type == event::kVsPartialFlush || type == event::kPsPartialFlush || type == event::kFlushAndInvDbMeta ||
         type == event::kFlushAndInvCbMeta || type == event::kFlushAndInvDbDataTs || type == event::kFlushAndInvCbDataTs ||
         type == event::kCacheFlushAndInvTs;
}

// A WRITE_DATA of `values` (or zeros when empty, `words` of them) to the context-save area at `address`.
void write_csa_record(AmdCorePm4Writer& w, uint32_t engine, uint64_t address, ArrayView<const uint32_t> values, uint32_t words,
                      bool has_gds, uint32_t gds_lo_index, uint64_t gds_address) {
  w.word(header(kOpWriteData, 3 + words));
  w.word(kWriteDataCsa | engine);
  w.word(lo32(address));
  w.word(hi32(address));
  for (uint32_t i = 0; i < words; ++i) {
    uint32_t value = values.size() == 0 ? 0u : values[i];
    // The draw-engine record's GDS backup address is always the area's (a resumed record keeps every other field).
    value = has_gds && i == gds_lo_index ? lo32(gds_address) : value;
    value = has_gds && i == gds_lo_index + 1 ? hi32(gds_address) : value;
    w.word(value);
  }
}
}  // namespace

// --- ACQUIRE_MEM ----------------------------------------------------------------------------------------------------------------------

void emit_acquire_mem(AmdCorePm4Writer& w, RingKind kind, uint32_t gcr_word, bool pfp) {
  if (kind == RingKind::kKiq || (pfp && kind != RingKind::kGfx) || (gcr_word & ~gcr::kValid) != 0 || w.room() < kAcquireMemWords) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(header(kOpAcquireMem, 7));
  w.word(pfp ? 1u : 0u);   // engine select (graphics: 0 micro engine, 1 pre-fetch parser)
  w.word(kAcquireMemSize);
  w.word(kAcquireMemSizeHi);
  w.word(0);
  w.word(0);
  w.word(kAcquireMemPollInterval);
  w.word(gcr_word);
}

// --- EVENT_WRITE ----------------------------------------------------------------------------------------------------------------------

uint32_t event_index(uint32_t type) {
  if (type == event::kCsPartialFlush || type == event::kVsPartialFlush || type == event::kPsPartialFlush) return kPartialFlushEventIndex;
  if (is_timestamp_event(type)) return kTimestampEventIndex;
  return 0;
}

bool event_samples(uint32_t type) {
  // ZPASS_DONE, SAMPLE_PIPELINESTAT, SAMPLE_STREAMOUTSTATS and SAMPLE_STREAMOUTSTATS1..3 (1, 2, 3), 11.9 and 11.13.
  return type == event::kZpassDone || type == event::kSamplePipelineStat || type == event::kSampleStreamoutStats || (type >= 1 && type <= 3);
}

void emit_event_write(AmdCorePm4Writer& w, RingKind kind, uint32_t type) {
  if (type > 63 || event_samples(type) || is_timestamp_event(type) || kind == RingKind::kKiq ||
      (kind == RingKind::kCompute && is_graphics_event(type)) || w.room() < kEventWriteWords) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(header(kOpEventWrite, 1));
  w.word(type | event_index(type) << 8);
}

// --- barrier ----------------------------------------------------------------------------------------------------------------------------

BarrierPlan plan_barrier(const BarrierRequest& r) {
  BarrierPlan p;
  // Step 1: the cache operations.
  uint32_t ops = 0;
  ops |= r.instruction_cache ? gcr::kGliInvAll : 0u;
  ops |= r.scalar_reads ? gcr::kGlkInv : 0u;
  ops |= r.vector_reads ? gcr::kGlvInv : 0u;
  ops |= (r.scalar_reads || r.vector_reads) ? gcr::kGl1Inv : 0u;
  ops |= r.l2_invalidate ? gcr::kGl2Inv | gcr::kGl2Wb : 0u;
  ops |= r.l2_writeback ? gcr::kGl2Wb : 0u;
  ops |= (r.l2_invalidate || r.l2_writeback || r.l2_metadata_invalidate) ? gcr::kGlmInv | gcr::kGlmWb : 0u;
  // Step 2: the end-of-pipe event, with every operation it can carry.
  if (r.flush_cb && r.flush_db) {
    p.eop_event = event::kCacheFlushAndInvTs;
  } else if (r.flush_cb) {
    p.meta_event = event::kFlushAndInvCbMeta;
    p.eop_event = event::kFlushAndInvCbDataTs;
  } else if (r.flush_db) {
    p.meta_event = event::kFlushAndInvDbMeta;
    p.eop_event = event::kFlushAndInvDbDataTs;
  } else if (r.bottom_of_pipe) {
    p.eop_event = event::kBottomOfPipeTs;
  }
  if (p.eop_event != 0) {
    p.release_gcr = (ops & gcr::kReleasable) | gcr::kSeqForward;
    ops &= ~gcr::kReleasable;
  } else {
    // Step 3: the end-of-pipe event waits for every shader stage; without one the waits are events.
    if (r.wait_geometry) p.shader_events[p.shader_event_count++] = event::kVsPartialFlush;
    if (r.wait_pixel) p.shader_events[p.shader_event_count++] = event::kPsPartialFlush;
    if (r.wait_compute) p.shader_events[p.shader_event_count++] = event::kCsPartialFlush;
  }
  // Step 4.
  if ((ops & ~gcr::kModifiers) != 0) {
    p.acquire_gcr = ops;
    p.acquire_pfp = r.parser_wait;
  } else {
    p.pfp_sync = r.parser_wait;
  }
  return p;
}

uint32_t barrier_words(const BarrierPlan& p) {
  return (p.meta_event != 0 ? kEventWriteWords : 0u) + (p.eop_event != 0 ? kFenceWords + kPipelineSyncWords : 0u) +
         p.shader_event_count * kEventWriteWords + (p.acquire_gcr != 0 ? kAcquireMemWords : 0u) + (p.pfp_sync ? 2u : 0u);
}

void emit_barrier(AmdCorePm4Writer& w, RingKind kind, const BarrierPlan& p, uint64_t counter_address, uint32_t counter_value) {
  const bool compute_misuse = kind == RingKind::kCompute && (p.meta_event != 0 || is_graphics_event(p.eop_event) || p.acquire_pfp || p.pfp_sync);
  if (kind == RingKind::kKiq || compute_misuse || p.shader_event_count > 3 || (p.release_gcr & ~gcr::kReleasable) != 0 ||
      (p.eop_event != 0 && (counter_address & 3) != 0) || w.room() < barrier_words(p)) [[unlikely]] {
    w.refuse();
    return;
  }
  if (p.meta_event != 0) emit_event_write(w, kind, p.meta_event);
  if (p.eop_event != 0) {
    w.word(header(kOpReleaseMem, 7));
    w.word(p.eop_event | kTimestampEventIndex << 8 | gcr::to_release_mem(p.release_gcr));
    w.word(kBarrierDataSel | kBarrierIntSel);
    w.word(lo32(counter_address));
    w.word(hi32(counter_address));
    w.word(counter_value);
    w.word(0);
    w.word(0);
    w.wait_memory(counter_address, counter_value, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, kBarrierWaitInterval, CpEngine::kMe);
  }
  for (uint32_t i = 0; i < p.shader_event_count; ++i) emit_event_write(w, kind, p.shader_events[i]);
  if (p.acquire_gcr != 0) emit_acquire_mem(w, kind, p.acquire_gcr, p.acquire_pfp);
  if (p.pfp_sync) w.pfp_sync_me();
}

// --- CONTEXT_CONTROL ------------------------------------------------------------------------------------------------------------------

uint32_t context_control_load(const ContextControl& c) {
  const bool ce_ram = c.context_switch ? c.preamble : c.first_preamble;
  return kContextControlLoadEnable | (c.context_switch ? kContextControlSwitchLoads : 0u) | (ce_ram ? kContextControlCeRam : 0u);
}

void emit_context_control(AmdCorePm4Writer& w, RingKind kind, const ContextControl& c, bool clear_state) {
  if (kind != RingKind::kGfx || w.room() < kContextControlWords) [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(header(kOpContextControl, 2));
  w.word(clear_state ? kContextControlLoadEnable : context_control_load(c));
  w.word(clear_state ? kContextControlLoadEnable : 0u);
}

// --- indirect buffers -------------------------------------------------------------------------------------------------------------------

void emit_ib(AmdCorePm4Writer& w, RingKind kind, const IbRequest& ib) {
  amd_core::IbOptions options;
  options.compute = kind == RingKind::kCompute;
  options.vmid = ib.vmid;
  options.preemptible = ib.preemptible;
  options.pre_resume = ib.resume;
  const Optional<uint32_t> control = w.ib_control(ib.size_words, options);
  if (kind == RingKind::kKiq || !control || (ib.address & 3) != 0 || (ib.constant_engine && kind != RingKind::kGfx) || w.room() < kIbWords)
      [[unlikely]] {
    w.refuse();
    return;
  }
  w.word(header(ib.constant_engine ? kIndirectBufferCnst : kOpIndirectBuffer, 3));
  w.word(lo32(ib.address));
  w.word(hi32(ib.address));
  w.word(control.value());
}

// --- fences -----------------------------------------------------------------------------------------------------------------------------

void emit_fence(AmdCorePm4Writer& w, RingKind kind, uint64_t address, uint64_t sequence, bool wide, bool interrupt) {
  if (kind == RingKind::kKiq) [[unlikely]] {
    w.refuse();
    return;
  }
  w.release_mem(address, sequence, (wide ? amd_core::kFenceFlag64Bit : 0u) | (interrupt ? amd_core::kFenceFlagInterrupt : 0u));
}

void emit_pipeline_sync(AmdCorePm4Writer& w, RingKind kind, uint64_t fence_address, uint32_t sequence) {
  if (kind == RingKind::kKiq) [[unlikely]] {
    w.refuse();
    return;
  }
  w.wait_memory(fence_address, sequence, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, kPipelineSyncInterval,
                kind == RingKind::kGfx ? CpEngine::kPfp : CpEngine::kMe);
}

// --- context-save metadata ------------------------------------------------------------------------------------------------------------

Optional<uint64_t> csa_gds_backup_address(const CsaLayout& csa) {
  if ((csa.address & (kCsaPage - 1)) != 0 || csa.bytes < kCsaMetadataBytes || csa.address > ~uint64_t{0} - csa.bytes ||
      csa.gds_bytes > csa.bytes - kCsaMetadataBytes) [[unlikely]] {
    return {};
  }
  const uint64_t end = csa.address + csa.bytes;
  const uint64_t tail = end - csa.gds_bytes;   // at or after the metadata (checked above)
  if (tail > ~uint64_t{0} - (kCsaPage - 1)) [[unlikely]] return {};
  const uint64_t rounded = (tail + (kCsaPage - 1)) & ~(kCsaPage - 1);
  if (rounded > end || csa.gds_bytes > end - rounded) [[unlikely]] return {};
  return rounded;
}

void emit_csa_metadata(AmdCorePm4Writer& w, RingKind kind, const CsaLayout& csa, ArrayView<const uint32_t> ce_resume,
                       ArrayView<const uint32_t> de_resume) {
  const Optional<uint64_t> gds = csa_gds_backup_address(csa);
  const bool bad_resume = (ce_resume.size() != 0 && ce_resume.size() != layout::ce_ib_state::kDwords) ||
                          (de_resume.size() != 0 && de_resume.size() != layout::de_ib_state::kDwords);
  if (kind != RingKind::kGfx || !gds || bad_resume || w.room() < kCsaMetadataWords) [[unlikely]] {
    w.refuse();
    return;
  }
  write_csa_record(w, kEngineCe, csa.address + 4ull * layout::gfx_meta_data::kCePayload, ce_resume, layout::ce_ib_state::kDwords,
                   false, 0, 0);
  write_csa_record(w, kEnginePfp, csa.address + 4ull * layout::gfx_meta_data::kDePayload, de_resume, layout::de_ib_state::kDwords,
                   true, layout::de_ib_state::kGdsBackupAddrlo, gds.value());
}
static_assert(layout::de_ib_state::kGdsBackupAddrhi == layout::de_ib_state::kGdsBackupAddrlo + 1, "the GDS backup address pair");
static_assert(kCsaMetadataWords == 4 + layout::ce_ib_state::kDwords + 4 + layout::de_ib_state::kDwords, "two WRITE_DATA records");

// --- one submission ---------------------------------------------------------------------------------------------------------------------

namespace {
bool job_has_preemptible(const Navi1xJob& job) {
  for (const IbRequest& ib : job.ibs) {
    if (ib.preemptible) return true;
  }
  return false;
}
bool job_valid(const Navi1xJob& job) {
  const bool gfx = job.kind == RingKind::kGfx;
  if (job.kind == RingKind::kKiq) return false;
  if (!gfx && (job.context_control || job.frame_control || job.csa != nullptr || job.switch_buffer)) return false;
  if (job.hdp_flush && hdp_flush_ring_bit(job.kind, job.pipe) == 0) return false;
  // A preemptible graphics buffer needs its context-save area (10.4).
  if (gfx && job_has_preemptible(job) && job.csa == nullptr) return false;
  return true;
}
}  // namespace

uint32_t job_words(const Navi1xJob& job) {
  const bool gfx = job.kind == RingKind::kGfx;
  uint32_t words = 0;
  words += job.pipeline_sync ? kPipelineSyncWords : 0u;
  words += job.cond_exec ? 5u : 0u;
  words += job.hdp_flush ? 7u : 0u;
  words += gfx && job.context_control ? kContextControlWords : 0u;
  words += gfx && job.frame_control ? 2u * 2u : 0u;
  words += gfx && job.csa != nullptr && job_has_preemptible(job) ? kCsaMetadataWords : 0u;
  words += static_cast<uint32_t>(job.ibs.size()) * kIbWords;
  words += kFenceWords;
  words += gfx && job.switch_buffer ? 2u : 0u;
  return words;
}

void emit_job(AmdCorePm4Writer& w, const Navi1xJob& job, uint64_t fence_address, uint32_t last_sequence, uint32_t sequence,
              uint64_t cond_exec_address) {
  if (!job_valid(job) || job.ibs.size() > 0xFFFF || w.room() < job_words(job)) [[unlikely]] {
    w.refuse();
    return;
  }
  const bool gfx = job.kind == RingKind::kGfx;
  if (job.pipeline_sync) emit_pipeline_sync(w, job.kind, fence_address, last_sequence);
  // A plain index (a failed COND_EXEC marks the writer failed and patch_cond_exec() then writes nothing).
  const uint32_t cond = job.cond_exec ? w.cond_exec(cond_exec_address).value_or(0u) : 0u;
  if (job.hdp_flush) emit_hdp_flush(w, job.kind, job.pipe);
  if (gfx && job.context_control) emit_context_control(w, job.kind, job.context);
  if (gfx && job.frame_control) w.frame_control(false, job.tmz);
  bool metadata_written = false;
  for (const IbRequest& ib : job.ibs) {
    if (gfx && ib.preemptible && !metadata_written) {
      emit_csa_metadata(w, job.kind, *job.csa, job.ce_resume, job.de_resume);
      metadata_written = true;
    }
    emit_ib(w, job.kind, ib);
  }
  if (gfx && job.frame_control) w.frame_control(true, job.tmz);
  emit_fence(w, job.kind, fence_address, sequence, false, job.interrupt);
  if (job.cond_exec) w.patch_cond_exec(cond);
  if (gfx && job.switch_buffer) w.switch_buffer();
}

SubmitStatus AmdNavi1xRingSubmitter::submit(const Navi1xJob& job, uint64_t* sequence, bool can_sleep) {
  const RingKind ring_kind = ring_.type() == amd_core::RingType::kGfx ? RingKind::kGfx
                             : ring_.type() == amd_core::RingType::kCompute ? RingKind::kCompute
                                                                           : RingKind::kKiq;
  if (sequence == nullptr || job.kind != ring_kind || !job_valid(job) || (job.cond_exec && ring_.cond_exec_slot() == kNoRingSlot))
      [[unlikely]] {
    return SubmitStatus::kBadRequest;
  }
  if (!ring_.ready()) [[unlikely]] return SubmitStatus::kNotReady;
  if (can_sleep) {
    lock_.lock();
  } else if (!lock_.try_lock()) [[unlikely]] {
    return SubmitStatus::kBusy;
  }
  Navi1xJob effective = job;
  // The first job of a ring has nothing to wait for.
  effective.pipeline_sync = job.pipeline_sync && submitted_;
  const uint32_t words = job_words(effective);
  const Optional<uint64_t> next = fences_.next();
  uint32_t start = 0;
  if (!next || ring_.begin(words, &start) != amd_core::RingError::kNone) [[unlikely]] {
    lock_.unlock();
    return SubmitStatus::kNoRoom;
  }
  amd_core::AmdCorePm4Writer w(ring_.words(), start, words, amd_core::CpGeneration::kGfx10);
  const uint32_t value = static_cast<uint32_t>(next.value());
  emit_job(w, effective, ring_.slot_address(ring_.fence_slot()), last_sequence_, value, ring_.slot_address(ring_.cond_exec_slot()));
  if (!w.ok() || w.written() != words) [[unlikely]] {
    ring_.undo();
    lock_.unlock();
    return SubmitStatus::kBadRequest;
  }
  ring_.commit(w.written());
  last_sequence_ = value;
  submitted_ = true;
  lock_.unlock();
  *sequence = next.value();
  return SubmitStatus::kOk;
}

// --- 10.6 IB test -----------------------------------------------------------------------------------------------------------------------

amd_core::RingTestResult ib_test(amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences, ArrayView<uint32_t> ib, uint64_t ib_address,
                                 uint32_t timeout_ms) {
  if (ring.type() != amd_core::RingType::kGfx && ring.type() != amd_core::RingType::kCompute) [[unlikely]] {
    return amd_core::RingTestResult::kBadPacket;
  }
  if (!ring.ready()) [[unlikely]] return amd_core::RingTestResult::kNotReady;
  return amd_core::ib_test_pm4(ring, fences, amd_core::CpGeneration::kGfx10, ib, ib_address, timeout_ms);
}

}  // namespace hardware::amd_navi1x
