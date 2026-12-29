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

// TGSI to ir2, the A2xx shader backend (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Shaders and program state", "Vertex input", "Textures",
// "Shader instruction set"; the Isa companion; the contract's section 4.4):
//
//   registers   vertex shader: R0.x the vertex index, IN[i] in R(1 + i) (fetched at the start), then TEMP, OUT, scratch, the if-nesting masks;
//               pixel shader: the interpolated inputs in R0-R15 (by link location), then TEMP, OUT, scratch, masks. 64 registers in all.
//   constants   CONST[i] in Ci, the immediates after them, then one internal row (0, 1, 0.5, 1.5); rows 64-66 are skipped (VS C64 the binning vertex
//               offset, C65/C66 the viewport translate and scale the draw state writes; PS C64 the A20x tile offset). ShaderBinary::uniforms lists
//               every row's four values in order: CONST components, literal bits, or Target (bits = the reserved constant number).
//   linkage     a fixed location per semantic so that both stages agree without seeing each other: COLOR[0..1] -> 0..1, GENERIC[0..13] -> 2..15
//               (VS parameter export n, PS input register Rn); VS POSITION -> export 62, PSIZE -> export 63.x; PS COLOR[0] -> export 0, POSITION.z
//               (depth) -> export 61.
//   operations  every float TGSI operation the parsed form has, one ir2 operation per slot (vector or scalar): the direct vector ops, the
//               transcendental scalar ops replicated, DIV per component, POW, LRP, XPD, CMP, SSG, CEIL, ROUND (to nearest even), the comparisons,
//               KILL / KILL_IF, TEX / TXB / TXL in 1D, 2D, 3D and cube (CUBEv, 1 / |m|, + 1.5), IF / ELSE / ENDIF through the predicate bit: each
//               nesting level keeps its active mask in a register (parent x (cond != 0), else parent - that), and PRED_SETNEs of the innermost
//               mask predicates the block's instructions (pred_select 3, predicated fetches).
//   refused     (ShaderError::Unsupported) the integer and mask operations (the A2xx ALUs compute in float only: there is no integer data path to
//               lower them to), UIF, array textures (A2xx has none), outputs and inputs of other semantics, a vertex shader without
//               POSITION, a pixel shader that reads gl_FragCoord.z or .w (no source says where the hardware puts them). Over 64 registers,
//               128 constant rows, 384 slots or max_code_bytes: TooLarge.
//   param input pixel-shader POSITION (gl_FragCoord) and FACE come from the generated param input (11 "Shaders and program state"): with
//               SQ_PROGRAM_CNTL.PARAM_GEN and SQ_CONTEXT_MISC.SC_OUTPUT_SCREEN_XY set, R(n) holds |x|, |y| = the window pixel and the sign of x
//               = back-facing, n = PARAM_GEN_POS = the interpolated inputs (at most 15). The prologue computes
//                 POSITION.xy = |R(n).xy| + 0.5 (+ PS C64.xy, the tile origin, on A20x: target_revision kRevisionA20x; quirk table)
//                 FACE        = (1 / R(n).x >= 0 ? 1 : -1, 0, 0, 1): RECIP_IEEE keeps the sign of a zero (+-0 -> +-infinity), so a
//                               back-facing pixel in window column 0 (R(n).x = -0) still reads as back-facing.
//               into registers of their own; ShaderMetadata::target[kTargetParamGen] = 1 tells the device to set the two bits.
//
// Texture constants: pixel-shader sampler i reads texture constant i (0-15), vertex-shader sampler i constant 16 + i (at most 4, below the vertex
// streams at 20). Vertex input i is fetched from stream i (slot 20 + i / 3, sub-slot i % 3) as 32_32_32_32_FLOAT, stride 16; the device rewrites
// the fetch for the real layout with isa::patch_vertex_fetch at the slot target word kTargetFetchSlot + i names.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"

namespace hardware::adreno_a2xx {

// ShaderMetadata::target words.
inline constexpr uint32_t kTargetRegsField = 0;        // SQ_PROGRAM_CNTL VS_REGS / PS_REGS: the highest register, 0x80 for none
inline constexpr uint32_t kTargetParameters = 1;       // VS: parameter exports (VS_EXPORT_COUNT + 1); PS: interpolated inputs (PARAM_GEN_POS)
inline constexpr uint32_t kTargetExportMode = 2;       // VS: VS_EXPORT_MODE (0 position only, 2 POSITION_2_VECTORS_SPRITE with point size)
inline constexpr uint32_t kTargetFlatInputs = 3;       // PS: bit n when input location n is flat
inline constexpr uint32_t kTargetSlots = 4;            // instruction slots after the CF program
inline constexpr uint32_t kTargetCfSlots = 5;          // slots the CF program takes
inline constexpr uint32_t kTargetBinningCf = 6;        // binning variant: the CF index of the first memory-export EXEC (kNoFetch otherwise)
inline constexpr uint32_t kTargetParamGen = 7;         // PS: 1 when the program reads the param input (PARAM_GEN, SC_OUTPUT_SCREEN_XY)
inline constexpr uint32_t kTargetFetchSlot = 8;       // VS: + i = the absolute slot of IN[i]'s vertex fetch (kNoFetch when not fetched)
inline constexpr uint32_t kNoFetch = 0xFFFFFFFFu;
inline constexpr uint32_t kVsSamplerBase = 16, kMaxVsSamplers = 4;
inline constexpr uint32_t kMaxParameters = 16;
inline constexpr uint32_t kMaxConstantRows = 128;
inline constexpr uint32_t kReservedRowFirst = 64, kReservedRows = 3;
inline constexpr uint32_t kMaxParamGenPos = 15;        // SQ_CONTEXT_MISC.PARAM_GEN_POS: the param input follows at most 15 interpolated inputs
inline constexpr uint32_t kPsTileOffsetRow = 64;       // A20x PS C64: the tile origin added to gl_FragCoord.xy
// ShaderOptions::target_revision: the generation to compile for (A20x is the oldest, 0).
inline constexpr uint32_t kRevisionA20x = 0, kRevisionA22x = 1;

// The link location of a semantic (COLOR 0-1, GENERIC 0-13), or ShaderLink::kNoLocation.
uint16_t link_location(gcn::TgsiSemantic semantic, uint32_t index);
// The physical constant row of logical row `n` (the reserved rows 64-66 skipped).
constexpr uint32_t constant_row(uint32_t n) { return n < kReservedRowFirst ? n : n + kReservedRows; }

// Compiles a parsed program. `out.code` gets the program words (little-endian), `out.uniforms` the constant rows, `out.metadata` the linkage and the
// target words.
[[nodiscard]] gpu::ShaderError compile_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                            gpu::ShaderBinary& out);

// --- The A20x binning variant of a vertex shader (11 "A20x hardware binning" step 2) ---
// The same program with every non-position output dropped (no point size, no parameter buffer: VS_EXPORT_MODE position only), followed by
//   wincoord = C66 x (position x 1 / max(position.w, 0)) + C65          (VS-relative rows: the viewport translate and scale), w = 0
//   index    = C64.x + R2.x                                              (the frame's earlier vertices and the register the hardware preloads)
// and, for each of the 8 pipes i, an ALLOC MEMORY and an EXEC of two exports:
//   export 32 (eA)  = C1.wyww x index + C(3 + i)      absolute constants 1 and 3-10, relative_addr (bit 61) set, as Mesa's working binning does
//   export 33 (eM0) = C(68 + 2i) x wincoord + C(67 + 2i)
// The vertex inputs start at R3 (not R1) so that R1 and R2 keep what the hardware put there. A program whose constant rows reach past row 63 is
// refused (Unsupported): the binning pass writes the pipe constants to VS C67-C82, where such a program keeps its own. ShaderMetadata::target
// [kTargetBinningCf] is the CF index of pipe 0's export EXEC; the device ends the program after the pipes in use (patch_binning_pipes).
inline constexpr uint32_t kBinningPipes = 8;
inline constexpr uint32_t kBinningIndexRegister = 2;          // R2.x
inline constexpr uint32_t kBinningMemoryConstantOne = 1;      // absolute C1 = (20000, 1, 0.5, 0) of the restore sequence: C1.wyww = (0, 1, 0, 0)
inline constexpr uint32_t kBinningStreamConstantFirst = 3;    // absolute C3-C10: the pipes' memory-export stream constants
inline constexpr uint32_t kBinningVertexOffsetRow = 64;       // VS C64.x: vertices of the frame's earlier draws
inline constexpr uint32_t kBinningTranslateRow = 65, kBinningScaleRow = 66;
inline constexpr uint32_t kBinningPipeConstantFirst = 67;     // VS C67 + 2i = offset, C68 + 2i = scale of pipe i
[[nodiscard]] gpu::ShaderError compile_tgsi_binning(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                                    gpu::ShaderBinary& out);
// Ends a binning program after `pipes` (1-8) pipes: CF instruction first_export_cf + 2 x (pipes - 1), an EXEC, becomes EXEC_END (step 3). False, with
// nothing changed, when that instruction is past the CF program or is not an EXEC or EXEC_END.
[[nodiscard]] bool patch_binning_pipes(ArrayView<uint32_t> program, uint32_t first_export_cf, uint32_t pipes);

class AdrenoA2xxShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit AdrenoA2xxShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "Adreno A2xx ir2"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;
  // The binning variant of a vertex shader (compile_tgsi_binning).
  [[nodiscard]] gpu::ShaderError compile_binning(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::adreno_a2xx
