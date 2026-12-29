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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBarrier.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDraw.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace ev = pipe::en::VgtEventType;
constexpr uint32_t kReleaseDataSel32 = 1;       // DATA_SEL: write a 32-bit value
constexpr uint32_t kReleaseIntSelConfirm = 3;   // INT_SEL: send after the write is confirmed
constexpr uint32_t kAcquireEngineSelShift = 31; // engine select in the first payload dword (above the coherency-control bits)
constexpr uint32_t kWaitInterval = 4;

constexpr uint32_t moved(uint32_t word, uint32_t from_shift, uint32_t bits, uint32_t to_shift) {
  return ((word >> from_shift) & ((1u << bits) - 1u)) << to_shift;
}

}  // namespace

uint32_t release_mem_gcr(uint32_t g) {
  return moved(g, 4, 1, 12) | moved(g, 5, 1, 13) | moved(g, 8, 1, 14) | moved(g, 9, 1, 15) | moved(g, 10, 1, 16) | moved(g, 11, 2, 17) |
         moved(g, 13, 1, 19) | moved(g, 14, 1, 20) | moved(g, 15, 1, 21) | moved(g, 16, 2, 22);
}

uint32_t barrier_gcr(const BarrierRequest& r) {
  uint32_t g = 0;
  g |= r.inv_icache ? gcr::kGliInvAll : 0u;
  g |= r.inv_scalar ? gcr::kGlkInv : 0u;
  g |= r.inv_vector ? gcr::kGlvInv : 0u;
  g |= (r.inv_scalar | r.inv_vector) ? gcr::kGl1Inv : 0u;
  g |= r.inv_l2 ? gcr::kGl2Inv | gcr::kGl2Wb : 0u;
  g |= r.wb_l2 ? gcr::kGl2Wb : 0u;
  g |= (r.inv_l2 | r.wb_l2 | r.inv_l2_metadata) ? gcr::kGlmInv | gcr::kGlmWb : 0u;
  return g;
}

void emit_acquire_mem(AmdCorePm4Writer& w, uint32_t gcr_word, bool pfp_engine) {
  if ((gcr_word & ~0x7FFFFu) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {uint32_t{pfp_engine} << kAcquireEngineSelShift, 0xFFFFFFFFu, 0xFFu, 0, 0, 0x0A, gcr_word};
  emit_type3(w, cp_packet::kAcquireMem, body);
}

bool emit_barrier(AmdCorePm4Writer& w, const BarrierRequest& r, const BarrierCounter* counter) {
  const bool cb_db = r.flush_cb || r.flush_db;
  const bool end_of_pipe = cb_db || r.bottom_of_pipe;
  if ((end_of_pipe && (!counter || (counter->address & 3) != 0 || counter->address >= (1ull << 48))) ||
      (r.compute_queue && (cb_db || r.wait_vs || r.wait_ps || r.pfp_wait))) [[unlikely]] {
    w.refuse();
    return false;
  }
  uint32_t g = barrier_gcr(r);
  if (end_of_pipe) {
    // Step 2: the end-of-pipe event carries every operation but GLI_INV and GLK_INV, in forward sequence.
    uint32_t event = ev::kBottomOfPipeTs;
    if (r.flush_cb && r.flush_db) {
      event = ev::kCacheFlushAndInvTsEvent;
    } else if (r.flush_cb) {
      emit_event_write(w, ev::kFlushAndInvCbMeta);
      event = ev::kFlushAndInvCbDataTs;
    } else if (r.flush_db) {
      emit_event_write(w, ev::kFlushAndInvDbMeta);
      event = ev::kFlushAndInvDbDataTs;
    }
    const uint32_t keep = g & (gcr::kGliInvMask | gcr::kGlkInv | gcr::kGlkWb);
    const uint32_t release = release_mem_gcr((g & ~keep) | gcr::kSeqForward);
    const uint32_t body[] = {event | 5u << 8 | release,
                             kReleaseDataSel32 << 29 | kReleaseIntSelConfirm << 24 | 0u << 16,
                             static_cast<uint32_t>(counter->address),
                             static_cast<uint32_t>(counter->address >> 32),
                             counter->value,
                             0,
                             0};
    emit_type3(w, cp_packet::kReleaseMem, body, r.compute_queue);
    w.wait_memory(counter->address, counter->value, 0xFFFFFFFFu, amd_core::WaitFunction::kEqual, kWaitInterval);
    g = keep;
  } else {
    // Step 3: wait for the shader stages.
    if (r.wait_vs) emit_event_write(w, ev::kVsPartialFlush);
    if (r.wait_ps) emit_event_write(w, ev::kPsPartialFlush);
    if (r.wait_cs) emit_event_write(w, ev::kCsPartialFlush, r.compute_queue);
  }
  // Step 4.
  if ((g & gcr::kOperations) != 0) {
    emit_acquire_mem(w, g, r.pfp_wait);
  } else if (r.pfp_wait) {
    w.pfp_sync_me();
  }
  return w.ok();
}

uint32_t enabled_tccs(uint32_t total, uint32_t disabled_mask) {
  const uint32_t limit = total >= 32 ? 0xFFFFFFFFu : (1u << total) - 1u;
  return total - static_cast<uint32_t>(__builtin_popcount(disabled_mask & limit));
}

void apply_transition(BarrierRequest* r, Transition t, bool non_coherent, bool shader_reads_metadata, bool metadata_pipe_misaligned) {
  switch (t) {
    case Transition::kCbToShader:
      r->flush_cb = true;
      if (non_coherent) {
        r->inv_l2 = true;
      } else if (shader_reads_metadata) {
        r->inv_l2_metadata = true;
      }
      break;
    case Transition::kDbToShader:
      r->flush_db = true;
      if (non_coherent || (shader_reads_metadata && metadata_pipe_misaligned)) {
        r->inv_l2 = true;
      } else if (shader_reads_metadata) {
        r->inv_l2_metadata = true;
      }
      break;
    case Transition::kImageStoreDccToCbDb:
    case Transition::kComputeMetaClearToCbImage:
      if (non_coherent) r->wb_l2 = true;
      break;
    case Transition::kBufferCrossEngine:
      if (non_coherent) r->wb_l2 = true;   // the L2 flush cannot be skipped
      break;
  }
}

bool depth_meta_pipe_misaligned(uint32_t bpe_log2, uint32_t samples_log2, uint32_t pipes_log2, bool non_coherent) {
  if (non_coherent) return true;
  return bpe_log2 + samples_log2 + pipes_log2 > 8;
}

bool color_meta_pipe_misaligned(uint32_t bpe_log2, uint32_t samples_log2, uint32_t pipes_log2, uint32_t max_compressed_frags_log2,
                                bool non_coherent) {
  if (non_coherent) return true;
  const uint32_t sum = bpe_log2 + samples_log2 + pipes_log2;
  const uint32_t overlap = sum > 8 ? sum - 8 : 0;
  const uint32_t lhs = samples_log2 < overlap ? samples_log2 : overlap;
  const uint32_t rhs = samples_log2 > max_compressed_frags_log2 ? samples_log2 - max_compressed_frags_log2 : 0;
  return lhs > rhs;
}

}  // namespace hardware::amd_navi2x
