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

// The command-stream pieces of the Adreno A6xx user-space library that every pass shares (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.1, 11.2,
// 11.8, 11.10 and section 16):
//
//   - the device a stream is built for (device-table row, resolved properties, magic register set, GMEM values);
//   - the pipeline events of 11.8 with the value-writing rule, the barrier in the document's flush order, and the RB_DBG_ECO_CNTL bit-24
//     bracket of QCTDD04536579 parts together with the blit_wfi_quirk wait;
//   - the draw-state groups of 11.2 with their pass masks;
//   - the command-stream start (state restore) of 11.1;
//   - RB_CCU_CNTL written after CP_WAIT_FOR_IDLE (11.4);
//   - compute dispatch (11.10);
//   - the quirk decisions of section 16 that change what a stream contains.
//
// Every emitter appends through an adreno_cs::StreamWriter for Generation::A6xx and records a refusal in it (BadArgument) rather than
// appending half a sequence; build the whole stream, then check writer.ok() once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::StreamWriter;

// ---- The device a stream is built for ----
struct StreamDevice {
  const tables::DeviceParams* params = nullptr;
  const tables::DeviceProperties* properties = nullptr;
  const tables::MagicSet* magic = nullptr;
  GmemDevice gmem;
  bool lrz_fast_clear() const { return properties->enable_lrz_fast_clear; }
};
// The stream device of a chip (revn, or the chip id when revn is 0). Empty when the device table or the magic register table has no row.
[[nodiscard]] Optional<StreamDevice> stream_device(uint16_t revn, uint64_t chip_id_with_bin);

// ---- 11.8 Events ----
enum class Event : uint8_t {
  CacheFlushTs = 0x04,
  WritePrimitiveCounts = 0x09,
  StartPrimitiveCtrs = 0x0b,
  StopPrimitiveCtrs = 0x0c,
  StartFragmentCtrs = 0x0d,
  StopFragmentCtrs = 0x0e,
  StartComputeCtrs = 0x0f,
  StopComputeCtrs = 0x10,
  FlushSo0 = 0x11,
  FlushSo1 = 0x12,
  FlushSo2 = 0x13,
  FlushSo3 = 0x14,
  ZpassDone = 0x15,
  RbDoneTs = 0x16,
  PcCcuInvalidateDepth = 0x18,
  PcCcuInvalidateColor = 0x19,
  PcCcuResolveTs = 0x1a,
  PcCcuFlushDepthTs = 0x1c,
  PcCcuFlushColorTs = 0x1d,
  CcuResolve = 0x1e,
  LrzClear = 0x25,
  LrzFlush = 0x26,   // LRZ_FLUSH_INVALIDATE
  VscBinningStart = 0x2c,
  VscBinningEnd = 0x2d,
  CacheInvalidate = 0x31,
  DebugLabel = 0x3f,
};
// Whether the event is one of the table's (11.8) and whether it writes a value (dword 0 with TIMESTAMP bit 30, address LO, HI, value) or not
// (dword 0 only).
bool is_a6xx_event(uint8_t code);
bool event_writes_value(Event event);

// Where the time-stamp events of a sequence write their value: a dword-aligned scratch address and the value. Several events may share it.
struct EventTarget {
  uint64_t address = 0;
  uint32_t value = 0;
};

// CP_EVENT_WRITE of `event`. A value-writing event needs a non-zero dword-aligned target; an event that writes no value takes none (target
// address 0). Anything else is refused (BadArgument). `irq` sets bit 31.
void emit_event(StreamWriter& out, Event event, const EventTarget& target = {}, bool irq = false);

// The barrier of 11.8. Emitted in the document's order: CCU colour clean, CCU depth clean, CCU colour invalidate, CCU depth invalidate,
// UCHE clean (CACHE_FLUSH_TS), UCHE invalidate (CACHE_INVALIDATE), then CP_WAIT_MEM_WRITES, CP_WAIT_FOR_IDLE, CP_WAIT_FOR_ME. The cleans write
// their time stamp to `target`.
struct Barrier {
  bool ccu_color_clean = false, ccu_depth_clean = false;
  bool ccu_color_invalidate = false, ccu_depth_invalidate = false;
  bool uche_clean = false, uche_invalidate = false;
  bool wait_mem_writes = false, wait_for_idle = false, wait_for_me = false;
};
// The section 16 rule "clean before invalidate": an invalidate of a CCU that may hold dirty data must come with its clean. `dirty_color` and
// `dirty_depth` say whether the CCU may hold data (false only right at the command-stream start, 11.1 step 2). Refused (BadArgument): an
// invalidate of a dirty CCU without its clean; a barrier with nothing in it.
void emit_barrier(StreamWriter& out, const Barrier& barrier, const EventTarget& target, bool dirty_color = true, bool dirty_depth = true);
// Render-target writes then sampling (11.8): CCU colour clean and UCHE invalidate.
Barrier render_to_sample_barrier();

// The 2D-engine bracket of section 16: on blit_wfi_quirk parts a CP_WAIT_FOR_IDLE right before CP_BLIT; on QCTDD04536579 parts a wait for idle
// and RB_DBG_ECO_CNTL bit 24 set with CP_REG_RMW before it, and after it another wait for idle and the bit cleared. Both are nothing on other
// parts.
inline constexpr uint32_t kRbDbgEcoBlitBit = 1u << 24;
void emit_blit_begin_quirks(StreamWriter& out, const tables::DeviceProperties& properties);
void emit_blit_end_quirks(StreamWriter& out, const tables::DeviceProperties& properties);

// ---- 11.2 Draw-state groups ----
enum class StateGroup : uint8_t {
  ProgConfig = 0, Prog = 1, ProgBinning = 2, ProgInterp = 3, ProgFbRast = 4, Lrz = 5, VtxState = 6, Vbo = 7, Const = 8, DriverParams = 9,
  PrimitiveParams = 10, VsTex = 11, HsTex = 12, DsTex = 13, GsTex = 14, FsTex = 15, Rasterizer = 16, Zsa = 17, Blend = 18, Scissor = 19,
  BlendColor = 20, SampleLocations = 21, So = 22, VsBindless = 23, HsBindless = 24, DsBindless = 25, GsBindless = 26, FsBindless = 27,
  PrimModeSysmem = 28, PrimModeGmem = 29,
};
inline constexpr StateGroup kCsTex = StateGroup::VsTex;            // id 11 is also CS_TEX
inline constexpr StateGroup kCsBindless = StateGroup::VsBindless;  // id 23 is also CS_BINDLESS
inline constexpr uint32_t kStateGroupCount = 30;
// The passes the CP runs a group in (adreno_cs::kDrawStateFlagBinning / Gmem / Sysmem), from the table of 11.2.
uint32_t state_group_passes(StateGroup group);

struct StateGroupBinding {
  StateGroup group = StateGroup::ProgConfig;
  uint64_t address = 0;   // the group's IB; 0 with dwords 0 disables the group
  uint32_t dwords = 0;
};
// One CP_SET_DRAW_STATE with every binding, each enabled for its passes. `max_draw_states` is the device's (32 on A6xx). Refused: an address
// with no size or a size with no address, a group id the device cannot hold, nothing to bind.
void emit_draw_state(StreamWriter& out, ArrayView<const StateGroupBinding> bindings, uint32_t max_draw_states);

// ---- 11.1 Command-stream start ----
// `border_colors` is the GPU address of the border-colour table (TPL1_GFX_BORDER_COLOR_BASE and TPL1_CS_BORDER_COLOR_BASE).
// Steps 1-6: CP_SET_MODE 0; CCU colour/depth and UCHE invalidates; SP_UPDATE_CNTL with every stage, UAV and shared-constant bit and bindless
// mask 0x1f for graphics and compute; CP_WAIT_FOR_IDLE; the magic registers and the other non-context registers; the context registers;
// VFD_VERTEX_BUFFER[0..31].SIZE = 0; the border-colour bases; PC_DGEN_SU_CONSERVATIVE_RAS_CNTL = 0; SP_PS_CNTL_0 = 0 on early-preamble parts;
// CP_SET_DRAW_STATE DISABLE_ALL_GROUPS; RB_CCU_CNTL for sysmem. Refused: a device whose sysmem CCU placement does not fit, an unaligned
// border-colour address (128 bytes, the entry size Mesa uses; 0 is refused too).
void emit_state_restore(StreamWriter& out, const StreamDevice& device, uint64_t border_colors);
inline constexpr uint32_t kBorderColorAlign = 128;
// The SP_UPDATE_CNTL value of step 3.
uint32_t sp_update_cntl_all();

// RB_CCU_CNTL for `mode`, after a CP_WAIT_FOR_IDLE (11.4). `concurrent_resolve` is the part's. Refused when the placement does not fit.
void emit_ccu_placement(StreamWriter& out, const GmemDevice& device, CcuMode mode, bool concurrent_resolve, bool wait_for_idle = true);

// ---- 11.10 Compute ----
// The shader state the program supplies (its ir3 compile), written in this order: SP_CS_CONFIG, SP_CS_CONST_CONFIG, SP_CS_WGE_CNTL,
// SP_CS_WIE_CNTL_0, SP_CS_WIE_CNTL_1, SP_PS_WAVE_CNTL (thread size), SP_CS_CNTL_1.
struct ComputeProgramState {
  uint32_t sp_cs_config = 0;
  uint32_t sp_cs_const_config = 0;
  uint32_t sp_cs_wge_cntl = 0;
  uint32_t sp_cs_wie_cntl_0 = 0, sp_cs_wie_cntl_1 = 0;
  uint32_t sp_ps_wave_cntl = 0;
  uint32_t sp_cs_cntl_1 = 0;
};
void emit_compute_program_state(StreamWriter& out, const ComputeProgramState& state);

struct Dispatch {
  uint32_t local[3] = {1, 1, 1};     // work-group size, 1..1024 each (the 10-bit LOCALSIZE fields hold size - 1)
  uint32_t groups[3] = {1, 1, 1};    // direct dispatch: group counts, at least 1 each
  uint32_t offset[3] = {0, 0, 0};    // global offsets in invocations
  uint32_t dimensions = 3;           // KERNELDIM, 1..3
  uint64_t indirect = 0;             // non-zero: CP_EXEC_CS_INDIRECT reads the group counts from here (dword aligned)
};
// CP_SET_MARKER RM6_COMPUTE, SP_CS_NDRANGE_0..6 (local size, global size = local x groups, global offsets), SP_CS_KERNEL_GROUP_X/Y/Z = 1, then
// CP_EXEC_CS (0, x, y, z) or CP_EXEC_CS_INDIRECT (0, address, local size). Refused: a local size outside 1..1024, a direct group count of 0, a
// global size beyond 32 bits, dimensions outside 1..3, an unaligned indirect address.
void emit_dispatch(StreamWriter& out, const Dispatch& dispatch);

// ---- Section 16 decisions ----
// Before an indirect draw on indirect_draw_wfm_quirk parts: CP_WAIT_FOR_ME (nothing on other parts).
void emit_indirect_draw_prelude(StreamWriter& out, const tables::DeviceProperties& properties);
// Before CP_DRAW_AUTO on draw_auto_stale_stride_quirk parts the stride is written with a type-4 packet right before the draw; on other parts
// too (the register write is always needed for the draw), so this always writes PC_AUTO_VERTEX_STRIDE.
void emit_draw_auto_stride(StreamWriter& out, uint32_t stride);
struct PassContents {
  bool indirect_multi_draw_with_zero_vertices_possible = false;   // CP_DRAW_INDIRECT_MULTI that may carry zero-vertex, non-zero-instance draws
  bool conditional_rendering_starts_inside = false;               // the pass begins predication inside it
};
// Whether a pass that would bin must render in sysmem mode instead (indirect_multi_binning_quirk, predicated_binning_quirk).
bool pass_needs_sysmem(const tables::DeviceProperties& properties, const PassContents& contents);

}  // namespace hardware::adreno_a6xx
