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

// The video enhancement engine (VECS / VEBOX) of docs/Hardware/Intel/Gen8Broadwell.md 13.6 and its VideoCommands companion:
//
//  - VEBOX_STATE (12 dwords), VEBOX_SURFACE_STATE (7 dwords, input and output) and VEB_DI_IECP (20 dwords);
//  - the placement of the four state tables (DN/DI 10 dwords, IECP 97, gamut 38, vertex table 512), each in its own 4 KiB page;
//  - the per-frame sequence MI_FLUSH_DW, VEBOX_STATE, the two surface states, VEB_DI_IECP, MI_FLUSH_DW;
//  - the statistics layout (288 dwords per slice, two blocks on Broadwell; film-mode detection at 0x400, global noise estimate at 0x42c,
//    skin tone at 0x444) and the history a session carries between frames (previous input, the STMM pair, "first frame").
//
// The contents of the state tables (denoise, IECP and gamut parameters) are the caller's: the document gives their layout (VideoCommands
// companion) and sizes, not values to program.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

// ---------------------------------------------------------------- state tables
inline constexpr uint32_t kVeboxDndiDwords = 10, kVeboxIecpDwords = 97, kVeboxGamutDwords = 38, kVeboxVertexDwords = 512;
inline constexpr uint32_t kVeboxTablePage = 4096;
// The IECP table's parts in order (13.6 step 2): STD/STE, ACE, TCC, ProcAmp, CSC, alpha/AOI, colour correction matrix, black-level
// correction, forward gamma, front-end CSC.
inline constexpr uint32_t kVeboxIecpParts[10] = {29, 13, 11, 2, 8, 3, 9, 2, 12, 8};
// The dword offset of IECP part `index` (0 to 9) inside the table.
constexpr uint32_t vebox_iecp_offset(uint32_t index) {
  uint32_t at = 0;
  for (uint32_t i = 0; i < index && i < 10; ++i) at += kVeboxIecpParts[i];
  return at;
}

struct Gen8VeboxTables {
  uint64_t dndi = 0, iecp = 0, gamut = 0, vertex = 0;   // 4 KiB aligned 48-bit graphics addresses, four different pages
};
[[nodiscard]] bool gen8_vebox_tables_ok(const Gen8VeboxTables& tables);

// ---------------------------------------------------------------- statistics
inline constexpr uint32_t kVeboxStatisticsDwordsPerSlice = 288;
inline constexpr uint32_t kVeboxFilmModeOffset = 0x400, kVeboxGlobalNoiseOffset = 0x42c, kVeboxSkinToneOffset = 0x444;
// Statistics blocks per frame: two on Broadwell. The document gives no count for Cherryview; it is sized the same, which is never too small
// (see the status file's gaps).
constexpr uint32_t gen8_vebox_statistics_blocks(Gen8Platform) { return 2u; }
constexpr uint32_t gen8_vebox_statistics_bytes(Gen8Platform platform) {
  return gen8_vebox_statistics_blocks(platform) * kVeboxStatisticsDwordsPerSlice * 4;
}

// ---------------------------------------------------------------- VEBOX_STATE
enum class Gen8DiOutput : uint8_t { BothFrames = 0, PreviousOnly = 1, CurrentOnly = 2 };
struct Gen8VeboxState {
  Gen8DiOutput di_output = Gen8DiOutput::BothFrames;
  bool average_444_to_422 = true;   // bit 7: 1 averages
  bool average_422_to_420 = true;   // bit 6
  bool first_frame = false;         // bit 5: no valid previous frame
  bool di = false, dn = false, iecp = false, gamut_compression = false, gamut_expansion = false;
  Gen8VeboxTables tables;
};
[[nodiscard]] MemStatus gen8_vebox_state(const Gen8VeboxState& state, uint32_t (&dwords)[12]);

// ---------------------------------------------------------------- VEBOX_SURFACE_STATE
struct Gen8VeboxSurface {
  uint32_t width = 0, height = 0;   // pixels, 1 to 16384
  uint32_t format = 0;              // SurfaceFormat (4 bits: 0 YCRCBNORMAL ... 4 PLANAR4208 ...)
  bool interleave_chroma = false;
  uint32_t pitch = 0;               // bytes, 1 to 2^17
  bool half_pitch_chroma = false;
  bool tiled = false;
  bool y_tile_walk = false;
  uint32_t u_y_offset = 0, v_y_offset = 0;   // rows of the Cb and Cr planes (15 bits)
};
// `output`: DW1 bit 0 (0 the input and the denoised output, 1 the other outputs).
[[nodiscard]] MemStatus gen8_vebox_surface_state(const Gen8VeboxSurface& surface, bool output, uint32_t (&dwords)[7]);

// ---------------------------------------------------------------- VEB_DI_IECP
struct Gen8VeboxFrame {
  uint32_t width = 0;               // pixels processed
  uint32_t surface_width = 0;       // the surface's allocated width: the rounded end is not taken beyond it
  uint32_t mocs = 0;                // the surface control bits of every address (9.7)
  uint64_t current_input = 0, previous_input = 0, stmm_input = 0, stmm_output = 0;
  uint64_t denoised_output = 0, current_output = 0, previous_output = 0, statistics = 0;   // 4 KiB aligned; 0 for unused
};
[[nodiscard]] MemStatus gen8_veb_di_iecp(const Gen8VeboxFrame& frame, uint32_t (&dwords)[20]);

class IntelGen8Vebox {
 public:
  // The frame of 13.6: MI_FLUSH_DW; VEBOX_STATE; VEBOX_SURFACE_STATE input and output; VEB_DI_IECP; MI_FLUSH_DW. Checks everything first:
  // on failure nothing is written.
  [[nodiscard]] static MemStatus emit_frame(IntelMemCommandWriter& w, const Gen8VeboxState& state, const Gen8VeboxSurface& input,
                                            const Gen8VeboxSurface& output, const Gen8VeboxFrame& frame);
  static constexpr uint32_t kFrameDwords = 4 + 12 + 7 + 7 + 20 + 4;
};

// What a deinterlacing / denoising stream carries from one frame to the next (13.6 last paragraph): the previous input, the STMM history
// (two buffers used in turn: the output of one frame is the input of the next) and whether a previous frame exists. The statistics
// buffer is one and persists (the denoiser reads the previous frame's noise estimate).
class Gen8VeboxSession {
 public:
  Gen8VeboxSession(uint64_t stmm0, uint64_t stmm1, uint64_t statistics) : stmm_{stmm0, stmm1}, statistics_(statistics) {}
  // Fills the history fields of `frame` and `state` for a frame with `current_input`, then records it.
  void next(uint64_t current_input, Gen8VeboxFrame* frame, Gen8VeboxState* state);
  // A seek or a format change: the next frame is a first frame again.
  void restart() { frames_ = 0; }
  uint64_t frames() const { return frames_; }

 private:
  uint64_t stmm_[2];
  uint64_t statistics_;
  uint64_t previous_ = 0;
  uint64_t frames_ = 0;
};

}  // namespace hardware::intel_gen8
