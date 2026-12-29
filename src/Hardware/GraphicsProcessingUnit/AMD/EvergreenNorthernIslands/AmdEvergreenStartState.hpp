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

// The start-of-stream 3D state of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.1 (Cayman, Aruba) and 11.1a (Evergreen, BTC and
// Fusion), and the GPR allocation modes of 11.1a and 11.12 (dynamic GPRs, the static split a hull shader needs on Evergreen/BTC).
//
// The state is built as an ordered list of register writes (`StateWrites`) and then packed into PM4: consecutive registers of one
// space go into one SET_CONFIG_REG / SET_CONTEXT_REG / SET_LOOP_CONST / SET_CTL_CONST packet. Register offsets and fields come from
// the generated AmdEvergreenStateRegisters.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

struct StateWrite {
  uint32_t reg = 0;     // byte offset (config, context, loop-constant or control-constant space)
  uint32_t value = 0;
};

// A bounded, ordered list of register writes. Adding past the capacity is refused and remembered.
class StateWrites {
 public:
  static constexpr uint32_t kCapacity = 256;
  void add(uint32_t reg, uint32_t value) {
    if (count_ >= kCapacity) [[unlikely]] {
      overflow_ = true;
      return;
    }
    writes_[count_++] = StateWrite{reg, value};
  }
  // `count` consecutive registers from `reg`, all `value`.
  void add_run(uint32_t reg, uint32_t count, uint32_t value) {
    for (uint32_t i = 0; i < count; ++i) add(reg + 4 * i, value);
  }
  uint32_t count() const { return count_; }
  bool overflowed() const { return overflow_; }
  ArrayView<const StateWrite> view() const { return ArrayView<const StateWrite>(writes_, count_); }
  // The value last written to `reg`; false when the list does not write it.
  [[nodiscard]] bool find(uint32_t reg, uint32_t* value) const;

 private:
  StateWrite writes_[kCapacity];
  uint32_t count_ = 0;
  bool overflow_ = false;
};

// Which PM4 packet writes a register, and the offset in its body.
enum class StateSpace : uint8_t { Config, Context, LoopConst, CtlConst, None };
StateSpace state_space(uint32_t reg);

// Words `emit_state_writes` writes for `writes` (0 when a register belongs to no space).
uint32_t state_writes_words(ArrayView<const StateWrite> writes);
// Packs `writes` into SET_* packets, one per run of consecutive registers of one space. False (nothing written) when a register is
// in no space or misaligned.
[[nodiscard]] bool emit_state_writes(AmdEvergreenWordWriter& out, ArrayView<const StateWrite> writes);

// 11.1 / 11.1a: the register writes of the start state of `chip` (Cayman's form on the Cayman path, the Evergreen form otherwise).
// `streamout` says whether stream-out is supported (adds VGT_STRMOUT_DRAW_OPAQUE_OFFSET). False when the list overflowed.
[[nodiscard]] bool build_start_state(const AmdEvergreenChip& chip, bool streamout, StateWrites* out);

// The three packets that open the stream: CONTEXT_CONTROL, EVENT_WRITE PS_PARTIAL_FLUSH, EVENT_WRITE PIPELINESTAT_START.
inline constexpr uint32_t kStartPreambleWords = 3 + 2 + 2;
// Words of emit_start_state for `chip` (0 if the state cannot be built).
uint32_t start_state_words(const AmdEvergreenChip& chip, bool streamout);
// The whole start-of-stream IB: the preamble and the state of build_start_state. False, with nothing written, when `out` has less
// room than start_state_words.
[[nodiscard]] bool emit_start_state(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool streamout);

// 11.1a: threads and stack entries per SIMD for an Evergreen-path family (Cedar's row for any family the table does not name).
struct ThreadLimits {
  uint8_t ps_threads = 0, vs_gs_es_threads = 0, hs_ls_threads = 0;
  uint8_t stack_entries = 0;
};
ThreadLimits thread_limits(Family family);

// --- GPR allocation (11.1a; Evergreen, BTC and Fusion; Cayman always runs dynamic GPRs).
enum class GprMode : uint8_t { Dynamic, Static };
struct GprSplit {
  uint8_t ps = 0, vs = 0, gs = 0, es = 0, hs = 0, ls = 0;
  uint32_t total() const { return uint32_t{ps} + vs + gs + es + hs + ls; }
};
inline constexpr GprSplit kDefaultStaticSplit{93, 46, 31, 31, 23, 23};
inline constexpr uint32_t kClauseTempGprs = 4;          // NUM_CLAUSE_TEMP_GPRS, two sets of 4
inline constexpr uint32_t kStaticGprBudget = 247;      // 255 - 2 x 4 clause temporaries
inline constexpr uint32_t kDynamicGprLimit = 0x1E;     // every stage's SQ_DYN_GPR_RESOURCE_LIMIT_1 field (0 hangs)

enum class GprUpdate : uint8_t {
  Unchanged,   // the current configuration serves the draw
  Changed,     // emit_gpr_config must run before the draw
  Refused,     // the bound shaders need more than 247 GPRs: the draw is refused
};

// Tracks the configuration the CP last received. A new allocator assumes the dynamic mode of the start state.
class AmdEvergreenGprAllocator {
 public:
  explicit AmdEvergreenGprAllocator(const AmdEvergreenChip& chip) : cayman_(chip.cayman_path()) {}
  // Decides the configuration for a draw: `hull_shader` whether a tessellation (HS) shader is bound, `needs` the GPRs each bound
  // stage's shader uses (0 for an unbound stage). On Refused nothing changes.
  [[nodiscard]] GprUpdate prepare_draw(bool hull_shader, const GprSplit& needs);
  GprMode mode() const { return mode_; }
  const GprSplit& split() const { return split_; }

  // Words of emit_gpr_config for the current mode.
  uint32_t config_words() const;
  // The "config" state of the current mode: a 3D idle wait, SQ_GPR_RESOURCE_MGMT_1..3, SQ_DYN_GPR_CNTL_PS_FLUSH_REQ and, in dynamic
  // mode, SQ_DYN_GPR_RESOURCE_LIMIT_1. False (nothing written) when `out` lacks room or on the Cayman path, which has no config state.
  [[nodiscard]] bool emit_config(AmdEvergreenWordWriter& out) const;

 private:
  bool cayman_ = false;
  GprMode mode_ = GprMode::Dynamic;
  GprSplit split_{};
};

}  // namespace hardware::amd_evergreen
