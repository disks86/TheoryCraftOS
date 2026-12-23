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

// The new and changed packets and events of A8xx (docs/Hardware/Qualcomm/AdrenoA8xx.md section 10, "New and changed packets and events"; the
// encodings are AdrenoCommandStream's tables, which this file checks against the document's values at compile time):
//
// - CP_SET_MARKER in its A8xx form (MODE 6:0, USES_GMEM 7, MARKER_MODE 8) and the five new render-mode markers;
// - CP_MEMORY_MAP_UPDATE, CP_BARRIER, and the events SUBPASS_SLICE_FENCE, DEPTH_BUFFER_FLIP, CCH_FAST_CLEAR_CLEAN;
// - the POLL_SYSTEM_VARIABLE poll source (4) in CP_COND_WRITE5 dword 0. CP_WAIT_REG_MEM is listed with it too, but its POLL field is two bits
//   wide in the packet tables (5:4), so 4 cannot be encoded there: wait_reg_mem_word() refuses it (status file, open gaps);
// - the indirect-draw fetch limit ((1 << 20) - 1) * 4 bytes per packet and Mesa's split of a multi-draw into packets of at most that size
//   divided by the stride (one draw at least);
// - the counter barrier (a wait-for-idle, then CP_BARRIER 1) and the MEM_TO_REG then REG_RMW order (a wait-for-idle between), as emitters;
// - AdrenoA8xxHazardChecker, a stream visitor that finds the two A8xx ordering rules broken in a stream (a CP_REG_RMW reading a register a
//   CP_MEM_TO_REG wrote with no wait-for-idle between; an indirect draw after a CP memory write with no CP_WAIT_FOR_ME between) and an indirect
//   multi-draw that would fetch more than the limit.
//
// Everything here is pure functions and a visitor without shared state.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a8xx {

// --- Opcodes and events of section 10 ---
inline constexpr uint8_t kCpMemoryMapUpdate = 0x58, kCpBarrier = 0x59;
inline constexpr uint8_t kEventSubpassSliceFence = 0x36, kEventDepthBufferFlip = 0x3d, kEventCchFastClearClean = 0x1b;
static_assert(adreno_cs::op::kCpMemoryMapUpdate == kCpMemoryMapUpdate && adreno_cs::op::kCpBarrier == kCpBarrier);
static_assert(adreno_cs::event::kSubpassSliceFence == kEventSubpassSliceFence && adreno_cs::event::kDepthBufferFlip == kEventDepthBufferFlip &&
              adreno_cs::event::kCchFastClearClean == kEventCchFastClearClean);

// --- CP_SET_MARKER (A8xx form) ---
inline constexpr uint32_t kMarkerRm8DepthPassStart = 32, kMarkerRm8DepthPassEnd = 33, kMarkerRm8SetRenderTarget = 34, kMarkerPgmemOn = 35,
                          kMarkerPgmemOff = 36;
static_assert(adreno_cs::enums::a6xx_marker::kRm8DepthPassStart == kMarkerRm8DepthPassStart && adreno_cs::enums::a6xx_marker::kRm8DepthPassEnd == kMarkerRm8DepthPassEnd &&
              adreno_cs::enums::a6xx_marker::kRm8SetRenderTarget == kMarkerRm8SetRenderTarget && adreno_cs::enums::a6xx_marker::kRm8PgmemOn == kMarkerPgmemOn &&
              adreno_cs::enums::a6xx_marker::kRm8PgmemOff == kMarkerPgmemOff);
inline constexpr uint32_t kMarkerModeShift = 8, kMarkerUsesGmem = 1u << 7, kMarkerModeMask = 0x7f;
// SET_RENDER_MODE (MARKER_MODE 0): the render mode in bits 6:0, USES_GMEM in bit 7. Empty for a mode that does not fit seven bits.
[[nodiscard]] Optional<uint32_t> set_marker_render_mode(uint32_t mode, bool uses_gmem);
// SET_IFPC_MODE (MARKER_MODE 1): IFPC_MODE in bit 0 (0 enable, 1 disable).
constexpr uint32_t set_marker_ifpc_mode(bool disable_ifpc) { return (1u << kMarkerModeShift) | (disable_ifpc ? 1u : 0u); }

// --- Poll sources (CP_WAIT_REG_MEM, CP_COND_WRITE5 dword 0) ---
inline constexpr uint32_t kPollSystemVariable = 4;
static_assert(adreno_cs::enums::poll_memory_type::kPollSystemVariable == kPollSystemVariable);
// Dword 0 of CP_COND_WRITE5: FUNCTION 2:0, SIGNED_COMPARE 3, POLL 6:4, WRITE_MEMORY 8. Empty for a function above 7 or a poll source above 7.
[[nodiscard]] Optional<uint32_t> cond_write5_word(uint32_t function, bool signed_compare, uint32_t poll, bool write_memory);
// Dword 0 of CP_WAIT_REG_MEM: FUNCTION 2:0, SIGNED_COMPARE 3, POLL 5:4, WRITE_MEMORY 8. Empty for a value that does not fit, which includes
// POLL_SYSTEM_VARIABLE (header comment).
[[nodiscard]] Optional<uint32_t> wait_reg_mem_word(uint32_t function, bool signed_compare, uint32_t poll, bool write_memory);

// --- Indirect draws ---
inline constexpr uint64_t kIndirectFetchLimitBytes = ((uint64_t{1} << 20) - 1) * 4;
// The most draws one indirect multi-draw packet may carry for `stride` bytes per draw (at least one). `stride` 0 is taken as 4 (a draw's
// arguments are dwords).
constexpr uint32_t draws_per_indirect_packet(uint32_t stride) {
  const uint64_t s = stride == 0 ? 4 : stride;
  const uint64_t n = kIndirectFetchLimitBytes / s;
  return n == 0 ? 1u : (n > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(n));
}
// The number of packets a multi-draw of `draw_count` draws is split into (0 for no draws).
constexpr uint32_t indirect_packet_count(uint32_t draw_count, uint32_t stride) {
  const uint32_t per = draws_per_indirect_packet(stride);
  return draw_count / per + (draw_count % per != 0 ? 1u : 0u);
}
// Packet `index` of that split: the first draw and the number of draws in it. Empty past the last packet.
struct DrawPiece {
  uint32_t first = 0, count = 0;
  uint64_t argument_offset = 0;   // first * stride: the byte offset of the packet's arguments in the indirect buffer
};
[[nodiscard]] Optional<DrawPiece> indirect_piece(uint32_t draw_count, uint32_t stride, uint32_t index);

// --- Emitters (A8xx only: a writer for another generation records NotInGeneration) ---
// Mesa's counter barrier: CP_WAIT_FOR_IDLE, then CP_BARRIER with dword 1.
void emit_counter_barrier(adreno_cs::StreamWriter& writer);
// CP_MEM_TO_REG of `count` registers from `address`, then the wait-for-idle section 10 asks for, then CP_REG_RMW on `rmw_reg`.
void emit_mem_to_reg_then_rmw(adreno_cs::StreamWriter& writer, uint32_t reg, uint32_t count, uint64_t address, uint32_t rmw_reg, uint32_t and_mask,
                              uint32_t or_value);

// --- The hazard checker ---
enum class Hazard : uint8_t {
  None,
  RmwAfterMemToReg,          // a CP_REG_RMW reads a register a CP_MEM_TO_REG wrote, without CP_WAIT_FOR_IDLE between
  IndirectAfterCpWrite,      // an indirect draw after a CP memory write (MEM_WRITE, MEM_TO_MEM, REG_TO_MEM, EVENT_WRITE7 with data) without CP_WAIT_FOR_ME
  IndirectTooLarge,          // a CP_DRAW_INDIRECT_MULTI whose draw count times stride is over the fetch limit
};
const char* hazard_name(Hazard hazard);

class AdrenoA8xxHazardChecker final : public adreno_cs::IStreamVisitor {
 public:
  static constexpr uint32_t kMaxTracked = 16;   // MEM_TO_REG ranges kept between two wait-for-idles; more are merged into one span
  bool packet(const adreno_cs::StreamPacket& packet) override;
  Hazard first() const { return first_; }
  uint64_t first_address() const { return first_address_; }
  uint32_t count() const { return count_; }

 private:
  void found(Hazard hazard, uint64_t address);
  bool reg_written(uint32_t reg) const;
  void note_mem_to_reg(uint32_t first, uint32_t count);
  struct Span {
    uint32_t first, end;   // [first, end)
  };
  Span spans_[kMaxTracked] = {};
  uint32_t span_count_ = 0;
  bool cp_wrote_memory_ = false;
  Hazard first_ = Hazard::None;
  uint64_t first_address_ = 0;
  uint32_t count_ = 0;
};

}  // namespace hardware::adreno_a8xx
