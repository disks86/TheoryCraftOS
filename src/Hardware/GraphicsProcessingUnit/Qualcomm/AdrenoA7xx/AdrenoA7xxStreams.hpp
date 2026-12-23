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

// The user-space command-stream state of the Adreno A7xx GPUs, as data and streams for the 3D device
// (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 7.5, 7.6, 11.1 to 11.3):
//
//   static_registers()        7.5: the non-context ("magic") registers written once per command buffer, per chip column, with the three
//                             adjustments user space makes (LINEAR_MIPMAP_FALLBACK_IN_BLOCKS, TP_UBWC_FLAG_HINT, EOLM_ENABLE) and the
//                             optional A750 INDEPENDENT_ICACHE_MISS; the A702's own short list
//   build_start_state()       7.6: the seven steps every A7xx command buffer starts with
//   BinStream                 11.1 to 11.3: CP_THREAD_CONTROL with the selected pipes tracked, the on-chip memory slots, the timestamps, the
//                             BR/BV counters and the concurrent-binning protocol of a render pass
//
// Pure functions and a stream builder over adreno_cs::StreamWriter: no device access, usable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a7xx {

// One register write of a fixed list: dword offset and value.
struct RegisterWrite {
  uint32_t offset;
  uint32_t value;
};

// ------------------------------------------------------------------------------------------------------------------- 7.5

struct StaticRegisterOptions {
  // A750 only: user space may set SP_CHICKEN_BITS_2.INDEPENDENT_ICACHE_MISS. Refused (false) on any other chip.
  bool independent_icache_miss = false;
};

// The A702's list from the text of section 7.5 (an A6xx design; PC_POWER_CNTL, VFD_POWER_CNTL and HLSQ_DBG_ECO_CNTL have the offsets of
// AdrenoA6xx.Tables.md, which lists the same registers in the same order for the A6xx GPUs).
inline constexpr uint32_t kA702StaticRegisterCount = 12;
// The largest list static_registers() can return.
inline constexpr uint32_t kMaxStaticRegisters = tables::kStaticRegisterCount;

// The writes of the chip's column in table order, "-" entries left out, with the adjustments applied. `out` must hold the chip's list
// (kMaxStaticRegisters always suffices). False (nothing written, *count 0) when `out` is too small or an option does not apply to the chip.
[[nodiscard]] bool static_registers(const ChipConfig& chip, const StaticRegisterOptions& options, ArrayView<RegisterWrite> out, uint32_t* count);

// ------------------------------------------------------------------------------------------------------------------- 7.6

enum class StartStateStatus : uint8_t {
  Ok,
  NotA7xx,       // the A702 (an A6xx design) has no BV pipe and no A7xx start state: its streams follow AdrenoA6xx.md
  BadArgument,   // visibility_streams 0 or over 16 bits, an unaligned border-colour base or amble, an option that does not apply
  NoCcuLayout,   // the sysmem CCU carve-out does not fit the chip's GMEM (a catalog inconsistency)
  Writer,        // the stream writer failed (its error says why: out of memory, mostly)
};
const char* start_state_status_name(StartStateStatus status);

// Values of step 4 that the document names without giving them: the 3D device supplies them.
struct StartStateInput {
  uint32_t visibility_streams = 0;            // step 6: the BR offset, the number of visibility-stream buffers rotated through (1 to 0xffff)
  uint64_t gfx_border_color_base = 0;         // TPL1_GFX_BORDER_COLOR_BASE (dword aligned)
  uint64_t cs_border_color_base = 0;          // TPL1_CS_BORDER_COLOR_BASE (dword aligned)
  uint32_t lrz_quality_lookup[2] = {0, 0};    // GRAS_LRZ_QUALITY_LOOKUP_TABLE(0..1)
  uint32_t tpl1_mode_cntl = 0;                // TPL1_MODE_CNTL
  ArrayView<const RegisterWrite> tessellation;   // the tessellation buffer sizes, written in order after the bicubic table
  uint64_t bin_preamble = 0;                  // step 7: the BIN_PREAMBLE amble for BR and BV (0 with 0 dwords: none)
  uint32_t bin_preamble_dwords = 0;
  StaticRegisterOptions statics;
};

// Fixed values of step 4.
inline constexpr uint32_t kStartRbCcuCntl = (2u << 2) | (3u << 5);   // fast clear on, CONCURRENT_RESOLVE_MODE_2, CONCURRENT_UNRESOLVE_MODE_FULL
inline constexpr uint32_t kStartSpModeCntl = 1u | (2u << 1);         // CONSTANT_DEMOTION_ENABLE, ISAMMODE_GL
inline constexpr uint32_t kStartVfdModeCntl = 3;                     // VERTEX | INSTANCE
inline constexpr uint32_t kStartRbModeCntl = 0x10, kStartGrasModeCntl = 2, kStartSpRegProgId3 = 0xfc, kStartSpPerfctrShaderMask = 0x3f;
inline constexpr uint32_t kStartRbUnknown8e09 = 7;
// Step 3: every stage's state and UAV bit (7:0) and both bindless masks 0xff.
inline constexpr uint32_t kStartSpUpdateCntl = 0xffu | (0xffu << 9) | (0xffu << 17);

// Appends the start state of section 7.6 to `out` (an A7xx writer). On failure the stream may hold a part of it: discard the buffer.
[[nodiscard]] StartStateStatus build_start_state(const ChipConfig& chip, const StartStateInput& input, adreno_cs::StreamWriter& out);

// ------------------------------------------------------------------------------------------------------------------- 11.1 - 11.3

// Mesa's assignment of the 16 on-chip dwords (11.3; a software convention). Slots 0 to 7 are shared by BR and BV, 8 to 15 private per pipe.
enum class OnChipSlot : uint8_t {
  BrCbTimestamp = 0,
  BvCbTimestamp = 1,
  BvDeterminationFinished = 2,
  BvDisabled = 3,
  Barrier = 4,
  ResourceListOverflow = 5,
  BrRbDone = 6,
  BvRbDone = 7,
};
inline constexpr uint32_t kOnChipSlots = 16, kOnChipSharedSlots = 8;

// Predicate bit 2: "concurrent binning enabled" for this render pass (11.2 step 2).
inline constexpr uint32_t kPredicateCbEnabled = 2;

// Why user space runs a render pass without concurrent binning (11.2): any one of them disables it.
struct ConcurrentBinningConditions {
  bool transform_feedback = false;
  bool primitives_generated_query = false;
  bool vertex_statistics_query = false;
  bool hardware_binning = true;       // false: no binning pass at all
  bool lrz_fast_clear = true;         // false: unavailable
  bool lrz_fast_clear_partial = false;
  bool disabled_by_configuration = false;
};
bool concurrent_binning_allowed(const ConcurrentBinningConditions& conditions);

enum class TimestampOp : uint8_t { Clear = 0, AddGlobal = 1, AddLocal = 2 };
enum class PipeCountOp : uint8_t { ClearBvBr = 1, SetBrOffset = 2, BrWaitForBv = 3, BvWaitForBr = 4 };
enum class EventSource : uint8_t { User32 = 0, User64 = 1, TimestampSum = 2, AlwaysOn = 3, Registers = 4 };
enum class TimestampWait : uint8_t { Ge32 = 0, Ge64 = 1, GeTimestampSum = 2 };

// A stream builder that knows which pipes the packets go to. It appends to `stream` through its own A7xx StreamWriter (writer() for the
// packets this class does not cover), starts with both pipes selected (the state at the start of a command buffer) and refuses, with
// WriterError::BadArgument on the writer, what the hardware or the firmware does not allow:
//   - a CP_WAIT_TIMESTAMP while BV is selected, alone or with BR (it deadlocks with preemption in released firmware, 11.2): use wait_on_chip() there;
//   - an on-chip slot over 15, a field value wider than its field;
//   - a BR/BV count wait from the other pipe (BV_WAIT_FOR_BR on BV alone, BR_WAIT_FOR_BV on BR alone);
//   - a conditional body over 2^24 - 1 dwords.
// A conditional body must be whole packets built for A7xx (another StreamWriter on a scratch list). Errors are kept by the writer: build the
// whole stream, then check ok(); on failure the stream may hold a part and is to be discarded.
class BinStream {
 public:
  explicit BinStream(List<uint32_t>& stream) : stream_(stream), out_(adreno_cs::Generation::A7xx, stream) {}
  BinStream(const BinStream&) = delete;
  BinStream& operator=(const BinStream&) = delete;

  bool ok() const { return out_.ok(); }
  adreno_cs::WriterError error() const { return out_.error(); }
  adreno_cs::StreamWriter& writer() { return out_; }
  // The pipes the next packets go to: adreno_cs::kThreadBr, kThreadBv or kThreadBoth.
  uint32_t pipes() const { return pipes_; }

  // 11.1: CP_THREAD_CONTROL. `pipes` 1 to 3; `sync` sets SYNC_THREADS, `concurrent_bin_disable` CONCURRENT_BIN_DISABLE.
  void select(uint32_t pipes, bool sync = false, bool concurrent_bin_disable = false);

  // 11.3: CP_MODIFY_TIMESTAMP (ADD 0 to 255).
  void modify_timestamp(TimestampOp op, uint32_t add);
  // CP_BV_BR_COUNT_OPS: SetBrOffset carries the offset (16 bits), the others none.
  void count_op(PipeCountOp op, uint32_t br_offset = 0);
  // CP_EVENT_WRITE7 to an on-chip slot: `event` (vgt_event_type), the value source and up to two payload dwords (User32 and User64 sources).
  void event_to_on_chip(uint8_t event, EventSource source, uint32_t slot, ArrayView<const uint32_t> payload);
  // CP_MEM_TO_OC_MEM: `dwords` (1 to 16) from `address` into the slots from `slot`.
  void memory_to_on_chip(uint64_t address, uint32_t slot, uint32_t dwords);
  // CP_WAIT_REG_MEM with POLL = ON_CHIP: wait until (slot & mask) compares with `reference`.
  void wait_on_chip(uint32_t slot, adreno_cs::Compare compare, uint32_t reference, uint32_t mask = 0xffffffffu, uint32_t delay = 0);
  // CP_WAIT_TIMESTAMP against an on-chip slot (WAIT_DST = ONCHIP) or memory (WAIT_DST = RAM): SRC_0 and SRC_1 the reference value (the high
  // half for Ge64). Refused while BV is selected.
  void wait_timestamp_on_chip(uint32_t slot, TimestampWait wait, uint32_t src0, uint32_t src1 = 0);
  void wait_timestamp_memory(uint64_t address, TimestampWait wait, uint32_t src0, uint32_t src1 = 0);
  // CP_REG_TEST setting predicate bit `pred_bit` from bit `bit` of a register or of an on-chip slot.
  void test_register(uint32_t reg, uint32_t bit, uint32_t pred_bit);
  void test_on_chip(uint32_t slot, uint32_t bit, uint32_t pred_bit);
  // CP_REG_TEST PRED_UPDATE: predicate bits in `mask` take `value` (dword 0 = PRED_UPDATE | SKIP_WAIT_FOR_ME).
  void update_predicates(uint32_t mask, uint32_t value);
  // CP_COND_REG_EXEC followed by `body`, executed only when the condition holds (DWORDS = body size, at most 24 bits).
  //   THREAD_MODE: on the pipes in `pipes`;  RENDER_MODE: in the render modes (binning, GMEM, sysmem) set;  PRED_TEST: when predicate
  //   `pred_bit` is set;  REG_COMPARE: comparing two on-chip slots (or two registers);  REG_COMPARE_IMM: a register with an immediate.
  void if_pipes(uint32_t pipes, ArrayView<const uint32_t> body);
  void if_render_mode(bool binning, bool gmem, bool sysmem, ArrayView<const uint32_t> body);
  void if_predicate(uint32_t pred_bit, ArrayView<const uint32_t> body);
  void if_on_chip_compare(uint32_t slot0, uint32_t slot1, ArrayView<const uint32_t> body);
  void if_register_compare(uint32_t reg0, uint32_t reg1, ArrayView<const uint32_t> body);
  void if_register_immediate(uint32_t reg, uint32_t immediate, ArrayView<const uint32_t> body);

  // 11.2: the opening of a render pass, steps 1 to 3: BOTH; the shared timestamp ADD_LOCAL 1; predicate bit 2 = `concurrent`; BV; wait
  // until the resource-list-overflow slot reads 0. Leaves BV selected.
  void begin_render_pass(bool concurrent);
  // 11.2 step 5, BV side: BV waits for BR (the BR offset), then `binning` (the binning pass), then writes the BV concurrent-binning timestamp
  // (CP_EVENT_WRITE7 of `timestamp_event` with TIMESTAMP_SUM into slot 1). Requires BV selected; leaves it selected.
  void bv_binning_pass(ArrayView<const uint32_t> binning, uint8_t timestamp_event);
  // 11.2 step 5, BR side: selects BR and waits for BV before the bins are rendered.
  void br_wait_for_binning();
  // 11.2 step 6: BR with CONCURRENT_BIN_DISABLE: the binning pass runs in order on BR.
  void disable_concurrent_binning();

 private:
  bool check(bool condition) {
    if (!condition) [[unlikely]] out_.reject(adreno_cs::WriterError::BadArgument);
    return condition && out_.ok();
  }
  void conditional(uint32_t dword0, ArrayView<const uint32_t> middle, ArrayView<const uint32_t> body);
  void timestamp_wait(uint32_t destination, uint32_t address_low, uint32_t address_high, TimestampWait wait, uint32_t src0, uint32_t src1);

  List<uint32_t>& stream_;
  adreno_cs::StreamWriter out_;
  uint32_t pipes_ = adreno_cs::kThreadBoth;
};

}  // namespace hardware::adreno_a7xx
