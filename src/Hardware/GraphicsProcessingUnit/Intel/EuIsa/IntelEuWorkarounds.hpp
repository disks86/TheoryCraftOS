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

// The quirks and workarounds of docs/Hardware/Intel/ExecutionUnitIsa.md section 16 (checklist item J1).
//
// Every row of the table is a Workaround; workaround_applies() says whether it applies to a device (its platform, stepping and
// generation). They are carried out in four places:
//
//   - apply_workarounds(): the rows that change a program's instructions, run on the logical program before control-flow linking and the
//     scoreboard pass (18 item 9): the EOT payload range check, WaClearArfDependenciesBeforeEot, Wa_1407528679 (the "any channel live"
//     predicate), Wa_14015360517, Wa_22013689345, Wa_18035690555, Wa_14010017096 (the accumulator clear), Wa_22016140776, Wa_1604601757,
//     Wa_16012383669 (detected and refused, see the status file), Wa_14014063774, cr0 thread control, the Gen6 MATH restrictions and the
//     dword multiply lowering.
//   - scoreboard_workaround_options(): the rows the scoreboard pass carries out (Wa_14013672992, Wa_14010017096's EOT dependency, the
//     scoreboard part of Wa_1407528679); Wa_22012725308 and the cr0 rule from Gen12 are part of the pass itself (rule 7).
//   - The message builders: Wa_14012437816 (lsc_fence_for_device below sets LscFence::wa_14012437816), the sampler header DW2 and state
//     pointer mask (sampler_header_code), the Gen4/5 scratch write commit (legacy_scratch_message), the replicated render target write
//     refused from Gen12 (render_target_write_descriptor), Wa_220160235 (link_control_flow), the Gen12.5 long-pipe SWSB code
//     (encode_swsb), the CHV/BXT/GLK 64-bit restrictions (validate).
//   - Decisions a compiler makes before it emits code, answered by the functions at the end: Wa_14012688258, Wa_14017468336,
//     Wa_22012766191, Wa_18019110168, Wa_16020916187, and the instruction sequence of Wa_1805992985.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// The rows of section 16, in its order.
enum class Workaround : uint8_t {
  EotRegisterRange,                  // Gen6 and later
  Wa220160235,                       // Gen8, Gen9
  ClearArfDependenciesBeforeEot,     // Cherryview and all Gen9
  Restricted64Bit,                   // CHV, BXT, GLK
  NoReplicatedRenderTargetWrite,     // Gen12 and later
  Wa1407528679,                      // TGL, RKL, DG1, ADL, RPL
  Wa14015360517,                     // TGL, RKL, DG1, ADL, RPL, DG2, ATS-M, MTL, ARL
  Wa22012725308,                     // Gen12.5
  Wa22013689345,                     // DG2, ATS-M, ARL-U
  Wa14012437816,                     // DG2, ATS-M, ARL-U
  Wa18035690555,                     // LNL, BMG, PTL, WCL, NVL-U
  Wa14010017096,                     // TGL, RKL, DG1, ADL, RPL
  Wa14013672992,                     // TGL, RKL, DG1, ADL, RPL, DG2, ATS-M
  Wa22016140776,                     // LNL, BMG, PTL, WCL, NVL-U
  Wa1604601757,                      // Gen12 and later (Mesa's reach; the document's platforms are TGL and DG1)
  Wa16012383669,                     // Xe2 and later (Mesa's reach)
  Wa18019110168,                     // DG2, ATS-M (all steppings), ARL-U A0 to B0
  Wa16020916187,                     // BMG (all steppings), LNL A0 to B0
  Wa1805992985,                      // ICL, EHL
  Wa14012688258,                     // DG2, ATS-M
  Wa14014063774,                     // DG2, ATS-M, MTL, ARL
  Wa14017468336,                     // Gen11 to Gen12.5
  Wa22012766191,                     // DG2, ATS-M, ARL-U (the condition), Mesa: every generation before Xe2
  LongPipeSwsbCode,                  // Gen12.5
  Cr0Access,                         // all
  Gen4ScratchWriteCommit,            // Gen4, Gen5
  Gen6Math,                          // Gen6
  DwordMultiply,                     // Gen4 to Gen7.5, and parts without a 32x32 multiply
  SamplerHeaderDw2,                  // Gen7 and later
  SamplerStatePointerMask,           // Gen11 and later
};
inline constexpr uint32_t kWorkaroundCount = 30;

const char* workaround_name(Workaround w);
// Whether `w` applies to `device`. A stepping range "A0 to B0" is read as from A0 up to, not including, B0 (the convention of the
// workaround lists the document cites); kSteppingProduction is past every range.
bool workaround_applies(const DeviceTraits& device, Workaround w);

// --- The program pass --------------------------------------------------------------------------------------------------------------------

enum class WorkaroundStatus : uint8_t {
  Ok,
  EotPayloadRange,       // an EOT SEND whose payload is not in r112 to r127 (the register allocator must place it there)
  NeedsScratch,          // a rewrite needs temporary registers (or the live-channel flag) the options do not give
  PredicatedNoMaskSend,  // Wa_1407528679: a NoMask SEND inside control flow is already predicated, so it cannot take the "any live" one
  RegionRestricted,      // Wa_16012383669: an Xe2 source region the pass cannot rewrite (see the status file)
  Unsupported,           // a dword multiply or Gen6 MATH the lowering cannot express (saturation, accumulator write, abs on the split
                         // source, indirect operands)
  OutOfMemory,
};
const char* workaround_status_name(WorkaroundStatus status);

struct WorkaroundOptions {
  uint8_t dispatch_width = 8;           // the kernel's SIMD width (Wa_14015360517, the Wa_1407528679 predicate)
  // GRFs the pass may use as temporaries, [scratch_first, scratch_first + scratch_count): free in the whole program. The rewrites need
  // at most four (the dword multiply of SIMD16), the Wa_22013689345 fence one.
  uint16_t scratch_first = 0, scratch_count = 0;
  // A flag subregister the program does not use, for Wa_1407528679's live-channel mask (a whole register, subregister 0, for SIMD32).
  bool scratch_flag_available = false;
  uint8_t scratch_flag_nr = 1, scratch_flag_subnr = 0;
};

struct WorkaroundReport {
  uint32_t failed_index = 0;            // the input instruction a failure refers to
  uint32_t applied = 0;                 // bit (1 << Workaround) for every row that changed the program
  bool applied_row(Workaround w) const { return (applied >> static_cast<uint8_t>(w)) & 1u; }
};

// Rewrites `program` into `out`. new_index[i] is where input instruction i's code starts in `out` (instructions inserted for it come before
// it, so a branch to i runs them); new_index has one more element, the end. The code of an instruction always ends with that instruction
// or its replacement, so its last element is new_index[i + 1] - 1. Branch offsets are not touched: run this before link_control_flow.
[[nodiscard]] WorkaroundStatus apply_workarounds(const DeviceTraits& device, ArrayView<const Instruction> program, const WorkaroundOptions& options,
                                                 allocators::IAllocator& allocator, List<Instruction>& out, List<uint32_t>& new_index,
                                                 WorkaroundReport* report = nullptr);

// Wa_16012383669: whether an instruction has an Xe2 sub-dword integer region (an integer destination narrower than 4 bytes counting its
// stride, and an integer source narrower than 4 bytes with a byte stride of 4 or more, or a byte source of a byte destination with a byte
// stride of 2 or more). Generation-independent: the caller decides with workaround_applies.
bool has_subdword_integer_region_restriction(const Instruction& inst);

// The scoreboard pass options section 16 asks for on `device`.
ScoreboardOptions scoreboard_workaround_options(const DeviceTraits& device);

// --- Message builders and compiler decisions -----------------------------------------------------------------------------------------

// `fence` with Wa_14012437816 set when it applies to `device`.
LscFence lsc_fence_for_device(const DeviceTraits& device, LscFence fence);

// Wa_14012688258: cube and cube-array sampling keeps U, V and R even when the trailing ones are 0 (do not lower
// SamplerPayloadRequest::parameters below the coordinates).
bool sampler_keeps_cube_coordinates(const DeviceTraits& device, bool cube);

// Wa_14017468336: the widest SIMD a fragment kernel may be dispatched with (8, 16 or 32). Dual-source blending is limited to SIMD8 on
// Gen11 to Gen12.5 (which also keeps a SIMD32 thread from sending a SIMD8 render target write with "last render target").
uint8_t fragment_max_dispatch_width(const DeviceTraits& device, bool dual_source_blend);

// Wa_22012766191: whether coarse pixel shading may be used. Not with MSAA when the shader writes or reads the sample mask, on every
// generation before Xe2 (Mesa's reach of the DG2, ATS-M and ARL-U row).
bool coarse_pixel_allowed(const DeviceTraits& device, bool multisampled, bool uses_sample_mask);

// Wa_18019110168: a mesh shader that writes per-primitive outputs and gl_ClipDistance must not hand per-primitive data to the fragment
// shader; the compiler turns each per-primitive attribute into a flat per-vertex attribute of the provoking vertex instead.
bool mesh_needs_flat_per_primitive_attributes(const DeviceTraits& device, bool writes_per_primitive, bool writes_clip_distance);
// Wa_16020916187: a mesh shader writing the primitive shading rate needs layer and viewport-index slots initialised to 0, and no
// auto-strip.
bool mesh_needs_layer_viewport_for_shading_rate(const DeviceTraits& device, bool writes_shading_rate);

// Wa_1805992985: the end of a SIMD8 tessellation evaluation thread on ICL and EHL. `urb_handles` is the payload register of the URB
// handles (one dword per channel), `temp` one free GRF outside the payload for the first live channel, and `payload` the six-register
// message (handles, channel masks, four data registers) in r112 to r127, overlapping neither of the others. The code: FBL of the dispatch mask (ce0) for the first live channel, its handle
// broadcast through a0 into every channel, a channel mask of 0x1 in every channel, four zero registers, and a SIMD8 URB write at global
// offset 0 with the per-channel mask and EOT. Empty when the workaround does not apply or an operand does not fit.
struct Wa1805992985Code {
  static constexpr uint32_t kCapacity = 16;
  Instruction items[kCapacity];
  uint32_t count = 0;
  ArrayView<const Instruction> view() const { return ArrayView<const Instruction>(items, count); }
};
[[nodiscard]] Optional<Wa1805992985Code> tes_end_of_thread_wa_1805992985(const DeviceTraits& device, const Operand& urb_handles,
                                                                          const Operand& temps, const Operand& payload);

}  // namespace hardware::intel_eu
