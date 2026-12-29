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

// TGSI fragment programs compiled for the R300/R400 fragment shader (docs/Hardware/AMD/R300.md 11.10, through AmdR300Fragment) and the
// R500 fragment shader (11.11, through AmdR300FragmentR500), behind gpu::IShaderBackend (AmdR300ShaderBackend calls it).
//
//   inputs      IN[i] arrives in temporary i: ShaderMetadata::inputs[i].location is the temporary the RS block (11.9) must route that
//               interpolator into. POSITION (the window position the vertex stage passes as a texture coordinate), COLOR, GENERIC and
//               FOG inputs; FACE is refused (the RS block has no face input).
//   temporaries TEMP[t] follows the inputs, then one temporary per output, then (R300/R400) the predicate rows of IF, then the
//               compiler's scratch rows and the swizzle-legalisation rows. 32 temporaries on the R300 group, 64 on the R400 class
//               (extended mode), 128 on R500.
//   outputs     COLOR[n] is colour target n (0-3; COLOR[0] goes to every bound target with FS_COLOR0_WRITES_ALL_CBUFS); POSITION.z is the
//               depth output. Each output is built in its temporary and written by output instructions at the end of the program.
//   constants   CONST[n] is constant n, the immediates follow, then the compiler's own rows (sine/cosine). ShaderBinary::uniforms
//               is the whole image as IEEE words (Constant / Literal), to be loaded from constant 0 with append_us_constants (which
//               converts to the 24-bit format) or append_r5_constants. 32 rows on R300/R400, 256 on R500.
//   operations  every float operation of the parsed form, as RGB/alpha pairs: the native operations (MAD, DP3, DP4, D2A, MIN, MAX,
//               CMP, FRC, and the scalar alpha operations replicated into RGB by SOP), the rest built from them; SIN/COS by range
//               reduction and a polynomial on R300/R400 and by the R500 sine/cosine opcodes on fract(x / 2 pi). R300/R400 swizzles
//               without a selector are built in a temporary first (11.10).
//   textures    TEX (sample), TXB (LOD bias in Q), KILL, KILL_IF; TXL on R500 only (explicit LOD, operation 5). On R300/R400 the
//               coordinates are an unswizzled temporary (others are moved first), and a texture read that depends on an ALU result
//               of the same node starts a new node: at most 4 nodes (3 levels of dependent reads).
//   flow        IF / ELSE / ENDIF: R500 flow control (the condition written as the ALU result, NotEqual); R300/R400 have no branches,
//               so both sides run and every write inside is selected by a predicate (CMP on -1 / 0 masks, nested by multiplication).
//   refused     (Unsupported) the integer and mask operations and UIF, TXL on R300/R400, array textures (the texture unit has 2D, 3D
//               and cube coordinates only), FACE inputs, outputs other than COLOR[0-3] and POSITION. TooLarge: more temporaries,
//               constants, instructions or texture indirections than the chip has, or code above ShaderOptions::max_code_bytes.
//
// ShaderBinary::code: R300/R400, per ALU instruction the five words RGB instruction, RGB address, alpha instruction, alpha address,
// extension address, then the texture instruction words; R500, six words per instruction (the instruction memory image). The control
// registers are ShaderMetadata::target words (names below); fragment_us_program / fragment_r5_program rebuild the program for
// append_us_program / append_r5_program.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Fragment.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentR500.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::amd_r300 {

// ShaderMetadata::target words of a fragment program.
inline constexpr uint32_t kFsConfig = 0;          // US_CONFIG
inline constexpr uint32_t kFsPixsize = 1;         // US_PIXSIZE
inline constexpr uint32_t kFsCodeOffset = 2;      // R300/R400 US_CODE_OFFSET
inline constexpr uint32_t kFsCodeExt = 3;         // R400 US_CODE_EXT
inline constexpr uint32_t kFsCodeAddr0 = 4;       // R300/R400 US_CODE_ADDR_0 .. _3 (words 4-7)
inline constexpr uint32_t kFsWFmt = 8;            // US_W_FMT
inline constexpr uint32_t kFsDepthSrc = 9;        // FG_DEPTH_SRC
inline constexpr uint32_t kFsAluCount = 10;       // R300/R400 ALU instructions; R500 instructions
inline constexpr uint32_t kFsTexCount = 11;       // R300/R400 texture instructions
inline constexpr uint32_t kFsFlags = 12;          // kFsFlag* below
inline constexpr uint32_t kFsFcCtrl = 13;         // R500 US_FC_CTRL
inline constexpr uint32_t kFsR5CodeAddr = 14;     // R500 US_CODE_ADDR
inline constexpr uint32_t kFsR5CodeRange = 15;    // R500 US_CODE_RANGE
inline constexpr uint32_t kFsNodes = 16;          // R300/R400 nodes used
inline constexpr uint32_t kFsBranchDepth = 17;    // deepest IF nesting (R500 flow control or R300/R400 predicates)

inline constexpr uint32_t kFsFlagExtended = 1u << 0;   // R400 extended mode
inline constexpr uint32_t kFsFlagR400 = 1u << 1;       // US_CODE_EXT / US_CODE_BANK written
inline constexpr uint32_t kFsFlagR500 = 1u << 2;
inline constexpr uint32_t kFsFlagLoops = 1u << 3;      // R500 integer constant 0 written
inline constexpr uint32_t kFsFlagKills = 1u << 4;
inline constexpr uint32_t kFsFlagDepth = 1u << 5;

// The fragment compiler itself.
[[nodiscard]] gpu::ShaderError compile_fragment_tgsi(allocators::IAllocator& allocator, const AmdR300Chip& chip,
                                                     const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                                     gpu::ShaderBinary& out);

// The bits of component `component` (0-3) of a TGSI immediate (also used by the vertex compiler).
uint32_t tgsi_immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component);

// The program of a compiled binary, for append_us_program (R300/R400) or append_r5_program (R500). False when the binary is not a
// fragment program of that kind or its code does not match its counts.
[[nodiscard]] bool fragment_us_program(const gpu::ShaderBinary& binary, UsProgram* out);
[[nodiscard]] bool fragment_r5_program(const gpu::ShaderBinary& binary, R5Program* out);

}  // namespace hardware::amd_r300
