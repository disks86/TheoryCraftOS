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

// The frame of a 3D batch on these chips (docs/Hardware/Intel/Gen4Gen5.md 11.1, 11.2, 11.15, 11.16):
//
//  - STATE_BASE_ADDRESS with the reference setting (general 0, surface = the state buffer, indirect object 0, instruction = the program
//    cache on Ironlake, general upper bound 0xFFFFF000, the other bounds 0), every modify-enable bit set.
//  - The batch prologue of 11.2: MI_FLUSH, PIPELINE_SELECT 3D, STATE_SIP 0, 3DSTATE_AA_LINE_PARAMETERS 0 (G4X/ILK),
//    3DSTATE_POLY_STIPPLE_OFFSET 0, STATE_BASE_ADDRESS, 3DSTATE_VF_STATISTICS.
//  - The draw-state block in the order 11.1, 11.3 and 11.4 require: (Ironlake: MI_FLUSH immediately before) 3DSTATE_PIPELINED_POINTERS,
//    3DSTATE_BINDING_TABLE_POINTERS (VS and PS only), URB_FENCE (padded for the 64-byte erratum), CS_URB_STATE, CONSTANT_BUFFER, and the
//    965 source-depth workaround. It is re-emitted after every STATE_BASE_ADDRESS, since the hardware latches resolved addresses.
//  - The flush rules of 11.15 (`RenderFlushTracker`): a render-cache flush (PIPE_CONTROL write-cache flush, plus the texture-cache flush
//    on G4X/ILK) before sampling a surface rendered in the same batch; MI_FLUSH between 3D and BLT use of a surface, both ways.
//  - The queries of 11.16: occlusion snapshots (PIPE_CONTROL depth count with depth stall), timestamp snapshots, the result arithmetic
//    (end - start; the timestamp in nanoseconds at mainline's rate: 965 FSB / 4 with the 36-bit wrap, G4X 1024 ns and Ironlake 1000 ns
//    per tick of the upper dword).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4StateCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Urb.hpp"

namespace hardware::intel_gen4 {

// --- 11.1

struct BaseAddressSetting {
  uint32_t general = 0;                       // 4 KiB aligned
  uint32_t surface = 0;                       // the batch's state buffer, 4 KiB aligned
  uint32_t indirect_object = 0;
  uint32_t instruction = 0;                   // Ironlake: the program cache; must be 0 on 965/G4X (no such base)
  uint32_t general_upper_bound = 0xFFFFF000;  // the reference value
};
inline constexpr uint32_t kStateBaseAddressMaxDwords = 8;
// BadArgument for a base that is not 4 KiB aligned or an instruction base on 965/G4X.
[[nodiscard]] MemStatus emit_state_base_address(GenIndex gen, const BaseAddressSetting& s, IntelMemCommandWriter& w);
inline StateBases bases_of(const BaseAddressSetting& s) { return StateBases{s.general, s.surface, s.instruction}; }

// --- 11.2

struct BatchPrologue {
  BaseAddressSetting bases;
  bool statistics = false;                    // 3DSTATE_VF_STATISTICS enable
};
uint32_t prologue_dwords(GenIndex gen);
[[nodiscard]] MemStatus emit_batch_prologue(GenIndex gen, const BatchPrologue& prologue, IntelMemCommandWriter& w);

// --- 11.1, 11.3, 11.4: the draw-state block

// GGTT addresses of the unit states (resolved against the general base); 32-byte aligned, COLOR_CALC_STATE 64-byte aligned.
struct UnitStatePointers {
  uint32_t vs = 0;
  bool gs_enable = false;
  uint32_t gs = 0;                            // 0 when the GS is disabled
  bool clip_enable = true;
  uint32_t clip = 0;
  uint32_t sf = 0;
  uint32_t wm = 0;
  uint32_t cc = 0;
};
// Binding tables (GGTT addresses resolved against the surface base): only the VS and PS tables are used (11.1); 0 = none.
struct BindingTables {
  uint32_t vs = 0;
  uint32_t ps = 0;
};
struct ConstantBufferSetting {
  bool valid = false;
  uint32_t address = 0;                       // 64-byte aligned GGTT address of the CURBE
  uint32_t units = 0;                         // csize
  bool kernel_reads_source_depth = false;     // the 965 workaround of 11.4
};
struct DrawStateBlock {
  UnitStatePointers units;
  BindingTables binding;
  UrbLayout urb;
  ConstantBufferSetting curbe;
};
// `batch_dword_offset` is the batch offset of the writer's first dword (for the URB_FENCE erratum). BadArgument for a misaligned or
// out-of-base pointer, a CURBE whose size disagrees with the URB's CS entries, or an enabled GS without a state.
[[nodiscard]] MemStatus emit_draw_state(Group group, const StateBases& bases, const DrawStateBlock& block, uint64_t batch_dword_offset,
                                        IntelMemCommandWriter& w);
// The two commands alone (for tests and for re-emission after STATE_BASE_ADDRESS when the URB does not change).
[[nodiscard]] MemStatus emit_pipelined_pointers(GenIndex gen, const StateBases& bases, const UnitStatePointers& p, IntelMemCommandWriter& w);
[[nodiscard]] MemStatus emit_binding_table_pointers(GenIndex gen, const StateBases& bases, const BindingTables& t, IntelMemCommandWriter& w);

// --- 11.15

// The flushes a batch needs between uses of a surface. A surface is named by its GGTT base address. Up to kTracked surfaces are
// remembered per batch; when more are written than fit, the tracker flushes conservatively (every later read flushes).
class RenderFlushTracker {
 public:
  static constexpr uint32_t kTracked = 16;
  explicit RenderFlushTracker(GenIndex gen) : gen_(gen) {}

  // 3D rendering writes `surface` (a render target or the depth buffer). Emits MI_FLUSH first when the BLT engine wrote the surface
  // since the last flush.
  [[nodiscard]] MemStatus render_to(uint32_t surface, IntelMemCommandWriter& w);
  // The sampler will read `surface`: the render-cache flush when 3D rendering wrote it in this batch since the last flush.
  [[nodiscard]] MemStatus sample_from(uint32_t surface, IntelMemCommandWriter& w);
  // A BLT reads or writes `surface`: MI_FLUSH when 3D rendering wrote it since the last flush; a BLT write is remembered.
  [[nodiscard]] MemStatus blt_access(uint32_t surface, bool writes, IntelMemCommandWriter& w);
  // The 3D engine reads `surface` after a BLT wrote it (as a texture or a vertex/index buffer): MI_FLUSH.
  [[nodiscard]] MemStatus read_after_blt(uint32_t surface, IntelMemCommandWriter& w);
  // A new batch: nothing is pending (the request's flushes of 10.4 cover the batch boundary).
  void reset();

  uint32_t flushes_emitted() const { return flushes_; }

 private:
  enum class Writer : uint8_t { None, Render, Blt };
  struct Entry {
    uint32_t surface;
    Writer writer;
  };
  Writer writer_of(uint32_t surface) const;
  void remember(uint32_t surface, Writer writer);
  void forget_all();
  [[nodiscard]] MemStatus render_cache_flush(IntelMemCommandWriter& w);
  [[nodiscard]] MemStatus engine_switch_flush(IntelMemCommandWriter& w);

  GenIndex gen_;
  Entry entries_[kTracked] = {};
  uint32_t count_ = 0;
  bool overflow_render_ = false;   // more render targets written than tracked: treat every surface as rendered
  bool overflow_blt_ = false;
  uint32_t flushes_ = 0;
};

// --- 11.16

// PIPE_CONTROL writing the PS depth count (with depth stall) to the 8-byte aligned GGTT slot (start or end of an occlusion query).
[[nodiscard]] MemStatus emit_occlusion_snapshot(GenIndex gen, uint32_t slot, IntelMemCommandWriter& w);
// PIPE_CONTROL writing TIMESTAMP (0x2358) to the 8-byte aligned GGTT slot.
[[nodiscard]] MemStatus emit_timestamp_snapshot(GenIndex gen, uint32_t slot, IntelMemCommandWriter& w);
// Samples passed between two depth-count snapshots (the counter is 64 bits and is not reset between them).
inline uint64_t occlusion_result(uint64_t start, uint64_t end) { return end - start; }
// Nanoseconds between two timestamp snapshots (11.16, mainline's rate): G4X takes the upper dword in 1024 ns ticks, Ironlake in
// 1000 ns ticks (32-bit wrap); the 965 counts the whole value at FSB / 4 (`fsb_hz` from CLKCFG, 36-bit wrap as the reference assumes).
// Unsupported on the 965 without an FSB frequency.
[[nodiscard]] MemStatus timestamp_delta_ns(Group group, uint64_t fsb_hz, uint64_t start, uint64_t end, uint64_t* ns);
inline constexpr uint32_t kTimestampRegister = 0x2358;
inline constexpr uint32_t kTimestampBits965 = 36;

}  // namespace hardware::intel_gen4
