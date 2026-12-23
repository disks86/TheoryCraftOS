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

// Rendering and compute state that the CP organises (docs/Hardware/Qualcomm/AdrenoCommandStream.md 11): draw-state groups (11.1), render-mode
// markers (11.2), the binning packets, visibility-stream sizing and overflow detection (11.3), draw initiators, draw and dispatch packets and
// load-state headers (11.4), and the amble types (11.5). Field positions come from the generated tables (AdrenoCsTables.hpp, from the Packets
// companion). The register state itself (VSC pipe registers, VFD_RENDER_MODE, tile registers) belongs to the per-generation units: they pass the
// register offsets in.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_cs {

// --- 11.1 Draw-state groups ---
inline constexpr uint32_t kDrawStateFlagDirty = 1u << 16;
inline constexpr uint32_t kDrawStateFlagDisable = 1u << 17;
inline constexpr uint32_t kDrawStateFlagDisableAll = 1u << 18;
inline constexpr uint32_t kDrawStateFlagLoadImmediate = 1u << 19;   // A5xx only
inline constexpr uint32_t kDrawStateFlagBinning = 1u << 20;         // A6xx+
inline constexpr uint32_t kDrawStateFlagGmem = 1u << 21;            // A6xx+
inline constexpr uint32_t kDrawStateFlagSysmem = 1u << 22;          // A6xx+
inline constexpr uint32_t kDrawStateMaxDwords = 0xFFFF;

struct DrawStateGroup {
  uint8_t id = 0;
  uint32_t flags = 0;     // the kDrawStateFlag* bits
  uint32_t dwords = 0;    // size of the group's IB (0 with DISABLE or DISABLE_ALL_GROUPS)
  uint64_t address = 0;   // IB address (32 bits on A4xx; 0 with DISABLE)
};

// One CP_SET_DRAW_STATE with every group in `groups` (2 dwords per group on A4xx, 3 from A5xx). `max_groups` is draw_state_groups() of the chip
// (32 or 64): it sets the GROUP_ID width. Refused (nothing written, BadArgument): an ID at or past `max_groups`, a size above 0xFFFF, a
// disabled group with a size or an address, an enabled group with no size or an address that is not dword aligned, LOAD_IMMED outside A5xx,
// the BINNING/GMEM/SYSMEM bits before A6xx, unknown flag bits, no groups. Before A4xx: NotInGeneration.
void set_draw_state(StreamWriter& out, ArrayView<const DrawStateGroup> groups, uint8_t max_groups);
// CP_SET_DRAW_STATE with DISABLE_ALL_GROUPS only (start of a command buffer, end of a binning pass or tile).
void disable_all_draw_state_groups(StreamWriter& out);
// CP_SET_DRAW_STATE_ENABLE_MASK (A5xx and later per the database).
void set_draw_state_enable_mask(StreamWriter& out, uint32_t mask);

// Decodes one group of a CP_SET_DRAW_STATE payload (for the walker and crash dumps); nothing when `payload` is too short for group `index`.
[[nodiscard]] Optional<DrawStateGroup> decode_draw_state_group(ArrayView<const uint32_t> payload, uint32_t index, Generation generation,
                                                               uint8_t max_groups);
// The number of groups in a payload of `dwords`, or nothing when it is not a whole number of groups.
[[nodiscard]] Optional<uint32_t> draw_state_group_count(uint32_t dwords, Generation generation);

// --- 11.2 Render-mode markers ---
// The CP_SET_MARKER dword for render mode `mode` (the a6xx_marker values) with the GMEM bit. Nothing when the mode does not exist on the
// generation: 15 (bin visibility end) only from A7xx, 32 to 36 only on A8xx, 9 to 11 and 16 to 31 nowhere; markers start on A6xx.
[[nodiscard]] Optional<uint32_t> marker_render_mode(Generation generation, uint32_t mode, bool uses_gmem);
// The IFPC marker: 0x101 forbids IFPC, 0x100 allows it.
constexpr uint32_t marker_ifpc(bool forbid) { return 0x100u | (forbid ? 1u : 0u); }
// The A7xx ray-tracing workaround bits that go with a marker (bits 9, 10, 11; see the Packets companion). Nothing outside A7xx.
[[nodiscard]] Optional<uint32_t> marker_ray_tracing(Generation generation, uint32_t marker, bool shader_uses_rt, bool rt_wa_start, bool rt_wa_end);
struct DecodedMarker {
  bool ifpc = false;          // bit 8 set: an IFPC marker
  bool forbid_ifpc = false;
  uint32_t mode = 0;          // render mode (bit 8 clear)
  bool uses_gmem = false;
};
DecodedMarker decode_marker(Generation generation, uint32_t value);
// Emits CP_SET_MARKER with a render mode; BadArgument for a mode marker_render_mode() refuses.
void set_render_mode(StreamWriter& out, uint32_t mode, bool uses_gmem);

// --- 11.3 Binning ---
inline constexpr uint32_t kVscInitialDrawPitch = 0x440;
inline constexpr uint32_t kVscInitialPrimPitch = 0x1040;
inline constexpr uint32_t kVscPresizeAlign = 0x4000;
inline constexpr uint32_t kVscLimitSlack = 64;       // the VSC limit registers get pitch - 64
inline constexpr uint32_t kVscMaxPipes = 32;
inline constexpr uint32_t kVscMaxTilesPerPipe = 32;  // the VSC_SIZE field holds 6 bits, a pipe groups up to 32 tiles (11.3)

// The two stream buffers of 11.3 step 1.
struct VscLayout {
  uint32_t pipes = 0;
  uint32_t draw_pitch = 0, prim_pitch = 0;
  uint64_t draw_bytes() const { return uint64_t{pipes} * draw_pitch + uint64_t{pipes} * 4; }   // draw streams, then one size dword per pipe
  uint64_t size_area_offset() const { return uint64_t{pipes} * draw_pitch; }
  uint64_t prim_bytes() const { return uint64_t{pipes} * prim_pitch; }
  uint32_t draw_limit() const { return draw_pitch - kVscLimitSlack; }
  uint32_t prim_limit() const { return prim_pitch - kVscLimitSlack; }
  uint64_t draw_stream(uint64_t base, uint32_t pipe) const { return base + uint64_t{pipe} * draw_pitch; }
  uint64_t size_dword(uint64_t base, uint32_t pipe) const { return base + size_area_offset() + uint64_t{pipe} * 4; }
  uint64_t prim_stream(uint64_t base, uint32_t pipe) const { return base + uint64_t{pipe} * prim_pitch; }
};
// A layout with the initial pitches, or with estimated stream sizes rounded up to 0x4000 (0 keeps the initial pitch). Nothing for 0 or more than
// 32 pipes, or an estimate that does not fit in 32 bits once rounded.
[[nodiscard]] Optional<VscLayout> vsc_layout(uint32_t pipes, uint64_t draw_estimate = 0, uint64_t prim_estimate = 0);

// CP_SET_BIN_DATA5 (A6xx and later): the tile `tile` of `tiles_in_pipe` tiles of a pipe, with the pipe's draw stream, size dword and primitive
// stream. `vsc_mask` 16 bits (A7xx: 0 is read as 1). With `absolute_mask` (A7xx only) the mask is a 32-bit dword of its own. Refused: tile not
// below tiles_in_pipe, tiles_in_pipe 0 or above 32, a mask above 16 bits without absolute_mask, unaligned addresses.
struct BinData5 {
  uint32_t vsc_mask = 0;
  uint32_t tiles_in_pipe = 0;
  uint32_t tile = 0;
  bool absolute_mask = false;
  uint64_t draw_stream = 0, size_dword = 0, prim_stream = 0;
};
void set_bin_data5(StreamWriter& out, const BinData5& bin);
// CP_SET_BIN_DATA5_OFFSET: offsets from the VSC base registers (A6xx) or pseudo registers 8, 9, 10 (A7xx).
void set_bin_data5_offset(StreamWriter& out, const BinData5& bin, uint32_t draw_offset, uint32_t size_offset, uint32_t prim_offset);

// Step 3 of 11.3: per pipe two CP_COND_WRITE5 polling VSC_PIPE_DATA_DRAW_SIZE(i) and VSC_PIPE_DATA_PRIM_SIZE(i) (the per-generation register
// offsets, `draw_size_reg + i` and `prim_size_reg + i`) against pitch - 64, writing 1 + draw pitch or 3 + prim pitch to `overflow_word`; then
// CP_WAIT_MEM_WRITES, CP_SET_VISIBILITY_OVERRIDE 0, CP_SET_MODE 0 and on A7xx and later the bin-visibility-end marker.
void emit_vsc_overflow_check(StreamWriter& out, const VscLayout& layout, uint32_t draw_size_reg, uint32_t prim_size_reg, uint64_t overflow_word);

enum class VscOverflow : uint8_t { None, Draw, Prim, Stale, Corrupt };
struct VscOverflowResult {
  VscOverflow kind = VscOverflow::None;
  uint32_t pitch_at_overflow = 0;
};
// Reads the overflow word after the batch. Bits 1:0 say which stream (1 draw, 3 primitive); the rest is the pitch in use. A pitch below the
// current one is stale. Any other low bits, or a pitch that is not one of the layout's pitch values or smaller, is Corrupt.
VscOverflowResult decode_vsc_overflow(uint32_t word, const VscLayout& current);
// The layout for later batches: the overflowing stream's pitch doubled (Draw or Prim), otherwise unchanged. Nothing when doubling overflows 32 bits.
[[nodiscard]] Optional<VscLayout> grow_vsc_layout(const VscLayout& current, VscOverflowResult overflow);

void set_visibility_override(StreamWriter& out, bool override_stream);   // A5xx and later
void set_mode(StreamWriter& out, uint32_t mode);                         // A6xx and later
void skip_ib2_enable(StreamWriter& out, bool global, bool enable);       // CP_SKIP_IB2_ENABLE_GLOBAL / _LOCAL, A5xx and later

// --- 11.4 Draws, dispatches, state loads ---
struct DrawInitiator {
  uint32_t prim_type = 0;      // pc_di_primtype
  uint32_t source = 0;         // pc_di_src_sel
  uint32_t vis_cull = 0;       // pc_di_vis_cull_mode
  uint32_t index_size = 0;     // A2xx/A3xx: pc_di_index_size 0 (16-bit) or 1 (32-bit). A4xx+: a4xx_index_size 0/1/2 (8/16/32-bit)
  // A2xx/A3xx only.
  bool not_eop = false, small_index = false, pre_draw_initiator = false;
  uint32_t num_instances = 0;  // A2xx/A3xx: bits 31:24
  // A4xx and later only.
  uint32_t patch_type = 0;     // a6xx_patch_type
  bool gs_enable = false, tess_enable = false;
};
// The initiator dword for the generation (vgt_draw_initiator up to A3xx, vgt_draw_initiator_a4xx from A4xx). Nothing when a field is out of
// range, or a field of the other layout is set. The 8-bit index size of A2xx/A3xx (pc_di_index_size value 2) has no place in the 1-bit field:
// refused (open gap in the status file).
[[nodiscard]] Optional<uint32_t> draw_initiator(Generation generation, const DrawInitiator& init);
DrawInitiator decode_draw_initiator(Generation generation, uint32_t dword);

// CP_DRAW_INDX_OFFSET (A4xx+). A4xx: initiator, instances, count, first index, 32-bit index base, index buffer size in bytes. A5xx+: initiator,
// instances, count, first index, 64-bit index base, max indices.
struct IndexedDraw {
  DrawInitiator initiator;
  uint32_t instances = 1;
  uint32_t count = 0;
  uint32_t first_index = 0;
  uint64_t index_base = 0;
  uint32_t index_size_or_max = 0;   // A4xx: buffer size in bytes; A5xx+: max indices
};
void draw_indx_offset(StreamWriter& out, const IndexedDraw& draw);
// CP_DRAW_INDX (A2xx/A3xx): viz query, initiator, count, then index base and size when the source is DMA.
void draw_indx(StreamWriter& out, uint32_t viz_query, const DrawInitiator& init, uint32_t count, uint32_t index_base, uint32_t index_bytes);
// CP_EXEC_CS (A4xx+): group counts (each at least 1).
void exec_cs(StreamWriter& out, uint32_t x, uint32_t y, uint32_t z);

enum class LoadStateSource : uint8_t { Direct, Indirect, Bindless, Ubo };
struct LoadState {
  uint32_t block = 0;          // the generation's state-block enum (adreno_state_block, a4xx_state_block, a6xx_state_block)
  uint32_t type = 0;           // state type
  LoadStateSource source = LoadStateSource::Direct;
  uint32_t dst_offset = 0;
  uint32_t num_units = 0;
  uint64_t ext_address = 0;    // Indirect: dword-aligned source
};
// The header dwords of the generation's load-state packet: CP_LOAD_STATE (A3xx, 2 dwords), CP_LOAD_STATE4 (A4xx 2, A5xx 3), CP_LOAD_STATE6
// (A6xx+, 3). Returns the count, 0 when a field does not fit or the source does not exist on the generation (Bindless and Ubo are A6xx+).
[[nodiscard]] uint32_t load_state_header(Generation generation, const LoadState& state, uint32_t (&out)[3]);
// The packet: header, then `inline_data` for a Direct source (nothing for the others). `opcode` overrides the packet (CP_LOAD_STATE6_GEOM or
// _FRAG on A6xx+); 0 picks the generation's.
void load_state(StreamWriter& out, const LoadState& state, ArrayView<const uint32_t> inline_data, uint8_t opcode = 0);

// --- 11.5 Ambles ---
enum class AmbleType : uint8_t { Preamble = 0, BinPreamble = 1, Postamble = 2, KernelPostamble = 3 };
// Whether a stream may register the amble: the kernel postamble only from the ring (protected mode off).
constexpr bool amble_allowed(AmbleType type, bool from_ring) { return type != AmbleType::KernelPostamble || from_ring; }
// Whether the amble runs at a context switch: Preamble and BinPreamble when switching back to the context (BinPreamble only after a
// skip-save/restore preemption at a bin-render-end marker), the postambles when switching away (not for a CP_CONTEXT_SWITCH_YIELD switch).
struct AmbleTrigger {
  bool switching_to = false;           // switching back to the context (else away from it)
  bool skip_save_restore = false;      // the context was preempted at a bin-render-end marker with skip-save/restore
  bool caused_by_yield = false;        // the switch comes from CP_CONTEXT_SWITCH_YIELD
};
constexpr bool amble_runs(AmbleType type, AmbleTrigger t) {
  switch (type) {
    case AmbleType::Preamble: return t.switching_to;
    case AmbleType::BinPreamble: return t.switching_to && t.skip_save_restore;
    case AmbleType::Postamble:
    case AmbleType::KernelPostamble: return !t.switching_to && !t.caused_by_yield;
  }
  return false;
}

}  // namespace hardware::adreno_cs
