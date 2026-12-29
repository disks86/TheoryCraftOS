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

// Barriers and cache flushes of GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.8 over Navi1x.md 11.10): the GCR control word of ACQUIRE_MEM and
// its RELEASE_MEM placement, the barrier sequence (cache operations, the end-of-pipe event with its RELEASE_MEM and WAIT_REG_MEM, the
// partial flushes, ACQUIRE_MEM or PFP_SYNC_ME), and the rules for chips whose enabled L2 channel count is not a power of two (L2 not
// coherent between the render backends and the shader path) together with the metadata pipe-alignment rule.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeWrite.hpp"

namespace hardware::amd_navi2x {

// GCR_GENERAL_CNTL moved to MMIO 0x09F80 on GFX10.3 (11.8).
inline constexpr uint32_t kGcrGeneralCntlMmio = 0x09F80;

// The GCR control word in ACQUIRE_MEM (Navi1x.md 11.10).
namespace gcr {
inline constexpr uint32_t kGliInvAll = 1u << 0;     // GLI_INV [1:0] = 1 (all)
inline constexpr uint32_t kGliInvMask = 3u << 0;
inline constexpr uint32_t kGl1RangeMask = 3u << 2;
inline constexpr uint32_t kGlmWb = 1u << 4;
inline constexpr uint32_t kGlmInv = 1u << 5;
inline constexpr uint32_t kGlkWb = 1u << 6;
inline constexpr uint32_t kGlkInv = 1u << 7;
inline constexpr uint32_t kGlvInv = 1u << 8;
inline constexpr uint32_t kGl1Inv = 1u << 9;
inline constexpr uint32_t kGl2Us = 1u << 10;
inline constexpr uint32_t kGl2RangeMask = 3u << 11;
inline constexpr uint32_t kGl2Discard = 1u << 13;
inline constexpr uint32_t kGl2Inv = 1u << 14;
inline constexpr uint32_t kGl2Wb = 1u << 15;
inline constexpr uint32_t kSeqMask = 3u << 16;
inline constexpr uint32_t kSeqForward = 1u << 16;
inline constexpr uint32_t kRangeIsPa = 1u << 18;
// The operation bits (everything but the range and sequence modifiers).
inline constexpr uint32_t kOperations = kGliInvMask | kGlmWb | kGlmInv | kGlkWb | kGlkInv | kGlvInv | kGl1Inv | kGl2Discard | kGl2Inv | kGl2Wb;
}  // namespace gcr

// The same operations at their RELEASE_MEM positions (first payload dword; no instruction- or scalar-cache operation there).
uint32_t release_mem_gcr(uint32_t acquire_gcr);

// What a barrier must do (Navi1x.md 11.10 step 1 to 4).
struct BarrierRequest {
  bool inv_icache = false;          // instruction cache: GLI_INV
  bool inv_scalar = false;          // scalar reads: GLK_INV (+ GL1_INV)
  bool inv_vector = false;          // vector reads: GLV_INV (+ GL1_INV)
  bool inv_l2 = false;              // full L2 invalidate: GL2_INV | GL2_WB (+ GLM)
  bool wb_l2 = false;               // L2 write-back only: GL2_WB (+ GLM)
  bool inv_l2_metadata = false;     // GLM_INV | GLM_WB
  bool flush_cb = false, flush_db = false;
  bool bottom_of_pipe = false;      // wait for the bottom of the pipe without a CB/DB flush
  bool wait_vs = false, wait_ps = false, wait_cs = false;
  bool pfp_wait = false;            // the pre-fetch parser must also wait (index or indirect data written by the GPU)
  bool compute_queue = false;       // a compute queue: no CB/DB, no VS/PS waits, engine select 0
};
// The memory slot the end-of-pipe event writes and the barrier waits on (4-byte aligned).
struct BarrierCounter {
  uint64_t address = 0;
  uint32_t value = 0;
};

// The GCR word of step 1.
uint32_t barrier_gcr(const BarrierRequest& request);
// The whole barrier. An end-of-pipe event (CB/DB flush or bottom of pipe) needs `counter`; refused (writer failed, false) without one,
// for CB/DB or graphics waits on a compute queue, or without room.
[[nodiscard]] bool emit_barrier(AmdCorePm4Writer& w, const BarrierRequest& request, const BarrierCounter* counter);
// ACQUIRE_MEM over the whole address space with a GCR word (Navi1x.md 11.10: size 0xFFFFFFFF/0xFF, base 0, poll interval 0x0A).
void emit_acquire_mem(AmdCorePm4Writer& w, uint32_t gcr_word, bool pfp_engine);

// ---- Non-power-of-two L2 channel counts (11.8).

// The L2 channels left enabled: `total` TCCs minus those in the disable mask of 7.5 step 6.
uint32_t enabled_tccs(uint32_t total, uint32_t disabled_mask);
// L2 is not coherent between the render backends and the shader path when the enabled TCC count is not a power of two.
constexpr bool tcc_rb_non_coherent(uint32_t enabled) { return enabled != 0 && (enabled & (enabled - 1)) != 0; }

enum class Transition : uint8_t {
  kCbToShader,                 // CB writes, then shader reads (colour or its metadata)
  kDbToShader,                 // DB writes, then shader reads
  kImageStoreDccToCbDb,        // shader image stores into a DCC surface, then CB/DB use it
  kComputeMetaClearToCbImage,  // compute clear of CMASK or DCC, then CB or image stores use it
  kBufferCrossEngine,          // buffer writes by one engine, reads by another
};
// Adds the operations a transition needs to `request` (the table of 11.8). `shader_reads_metadata`: the shader reads the surface's
// metadata; `metadata_pipe_misaligned`: from the functions below.
void apply_transition(BarrierRequest* request, Transition transition, bool non_coherent, bool shader_reads_metadata,
                      bool metadata_pipe_misaligned);
// Whether an L2 flush between engines may be skipped (only on a coherent chip).
constexpr bool l2_flush_skippable(bool non_coherent) { return !non_coherent; }

// Metadata pipe alignment (11.8). All logs are log2 values; `pipes_log2` is GB_ADDR_CONFIG.NUM_PIPES. On a non-coherent chip every
// metadata surface counts as misaligned.
bool depth_meta_pipe_misaligned(uint32_t bpe_log2, uint32_t samples_log2, uint32_t pipes_log2, bool non_coherent);
bool color_meta_pipe_misaligned(uint32_t bpe_log2, uint32_t samples_log2, uint32_t pipes_log2, uint32_t max_compressed_frags_log2,
                                bool non_coherent);

}  // namespace hardware::amd_navi2x
