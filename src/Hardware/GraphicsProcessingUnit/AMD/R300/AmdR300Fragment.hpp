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

// The fragment shader of the R300 and R400 groups (docs/Hardware/AMD/R300.md 11.10; also RS400/RS480 and, R400 class, RS600, RS690,
// RS740): texture instructions and the paired RGB/alpha ALU instructions (address and instruction words), the nodes with their
// right-aligned US_CODE_ADDR registers and the no-op ALU of a node without one, US_CONFIG / US_PIXSIZE / US_CODE_OFFSET, the
// argument selectors with the legalisation of swizzles the hardware has no selector for (extra moves), the 24-bit constant format,
// the R400 extended ("R390") mode with its code banks, US_CODE_EXT and the extension address words, the depth source registers, and
// the upload order.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace us_reg {
inline constexpr uint32_t kConfig = 0x4600, kPixsize = 0x4604, kCodeOffset = 0x4608, kCodeAddr0 = 0x4610, kTexInst0 = 0x4620;
inline constexpr uint32_t kWFmt = 0x46B4, kCodeBank = 0x46B8, kCodeExt = 0x46BC, kAluRgbAddr0 = 0x46C0, kAluAlphaAddr0 = 0x47C0;
inline constexpr uint32_t kAluRgbInst0 = 0x48C0, kAluAlphaInst0 = 0x49C0, kAluExtAddr0 = 0x4AC0, kFgDepthSrc = 0x4BD8;
inline constexpr uint32_t kConstant0 = 0x4C00;   // 16 bytes per constant: X, Y, Z, W
}  // namespace us_reg

enum class FragmentStatus : uint8_t {
  Ok,
  BadInstruction,   // an opcode or selector outside its table, a field outside its width, a dot product without its alpha pair
  BadProgram,       // no node or more than 4, a node outside the instruction lists, too many instructions or temporaries
  BadIndirection,   // a texture instruction reading a temporary written by an ALU instruction of the same node
  NeedsExtendedMode,// more than 64 ALU / 32 texture instructions or a temporary above 31 on a chip without the R400 extended mode
  BadConstants,
  NoMemory,
};
const char* fragment_status_name(FragmentStatus status);

// ------------------------------------------------------------------------------------------------------------ 24-bit constants
// IEEE single (bit pattern) to the 24-bit format: sign bit 23, exponent bits 22:16 with bias 63, the 16 high fraction bits. Zero and
// values below the smallest exponent become 0; values above the largest, and infinities, clamp to 0x7EFFFF with the sign; NaN
// becomes 0.
uint32_t us_float24(uint32_t ieee);

// ------------------------------------------------------------------------------------------------------------ texture instructions
enum class UsTexOp : uint8_t { Nop = 0, Sample = 1, Kill = 2, Projective = 3, LodBias = 4 };
struct UsTexInstruction {
  UsTexOp op = UsTexOp::Sample;
  uint8_t unit = 0;        // 0-15 (0 for kill)
  uint8_t source = 0;      // temporary with the coordinates (unswizzled); 0-31, 0-63 with the R400 extension bits
  uint8_t dest = 0;        // destination temporary (0 for kill)
};
[[nodiscard]] FragmentStatus encode_us_tex(const UsTexInstruction& tex, bool r400_extension, uint32_t* out);

// ------------------------------------------------------------------------------------------------------------ ALU instructions
// A source of the address words: a temporary (0-31, 0-63 in extended mode) or a constant (0-31).
struct UsAluSource {
  bool constant = false;
  uint8_t index = 0;
};
// Argument modifiers.
enum class UsArgMod : uint8_t { None = 0, Negate = 1, Absolute = 2, NegativeAbsolute = 3 };
struct UsArg {
  uint8_t select = 0;      // RGB: the 32 selectors of 11.10; alpha: 0-18
  UsArgMod mod = UsArgMod::None;
};
// Pre-subtract ("srcp"): 0 = 1 - 2 x src0, 1 = src1 - src0, 2 = src1 + src0, 3 = 1 - src0.
enum class UsPresub : uint8_t { OneMinus2Src0 = 0, Src1MinusSrc0 = 1, Src1PlusSrc0 = 2, OneMinusSrc0 = 3 };
enum class UsOmod : uint8_t { None = 0, Mul2 = 1, Mul4 = 2, Mul8 = 3, Div2 = 4, Div4 = 5, Div8 = 6, Disable = 7 };

enum class UsRgbOp : uint8_t { Mad = 0, Dp3 = 1, Dp4 = 2, D2a = 3, Min = 4, Max = 5, Cnd = 7, Cmp = 8, Frc = 9, Sop = 10 };
enum class UsAlphaOp : uint8_t { Mad = 0, Dp = 1, Min = 2, Max = 3, Cnd = 5, Cmp = 6, Frc = 7, Ex2 = 8, Ln2 = 9, Rcp = 10, Rsq = 11 };

// RGB selector codes.
namespace us_rgb_sel {
inline constexpr uint8_t kSrc0Rgb = 0, kSrc1Rgb = 4, kSrc2Rgb = 8, kSrc0Rrr = 1, kSrc0Ggg = 2, kSrc0Bbb = 3, kSrc0Aaa = 12;
inline constexpr uint8_t kSrcpRgb = 15, kSrcpRrr = 16, kSrcpGgg = 17, kSrcpBbb = 18, kSrcpAaa = 19;
inline constexpr uint8_t kZero = 20, kOne = 21, kHalf = 22, kSrc0Gbr = 23, kSrc0Brg = 26, kSrc0Abg = 29;
}  // namespace us_rgb_sel
// Alpha selector codes.
namespace us_alpha_sel {
inline constexpr uint8_t kRgbSrc0R = 0, kRgbSrc0G = 1, kRgbSrc0B = 2, kSrc0A = 9, kSrc1A = 10, kSrc2A = 11, kSrcpR = 12;
inline constexpr uint8_t kSrcpA = 15, kZero = 16, kOne = 17, kHalf = 18;
}  // namespace us_alpha_sel

struct UsRgbHalf {
  UsAluSource src[3];
  uint8_t dest = 0;
  uint8_t write_mask = 0;       // temporary R, G, B
  uint8_t output_mask = 0;      // colour output R, G, B
  uint8_t target = 0;           // colour buffer 0-3
  UsArg arg[3];
  UsPresub presub = UsPresub::OneMinus2Src0;
  UsRgbOp op = UsRgbOp::Mad;
  UsOmod omod = UsOmod::None;
  bool clamp = false;
};
struct UsAlphaHalf {
  UsAluSource src[3];
  uint8_t dest = 0;
  bool write = false;           // temporary alpha
  bool output = false;          // output alpha
  uint8_t target = 0;
  bool depth = false;           // write the depth output
  UsArg arg[3];
  UsPresub presub = UsPresub::OneMinus2Src0;
  UsAlphaOp op = UsAlphaOp::Mad;
  UsOmod omod = UsOmod::None;
  bool clamp = false;
};
struct UsAluInstruction {
  UsRgbHalf rgb;
  UsAlphaHalf alpha;
  bool nop_after = false;       // RGB instruction word bit 31
};
// The no-op ALU instruction (no write, every argument 0.0).
UsAluInstruction us_alu_nop();

struct UsAluWords {
  uint32_t rgb_addr = 0, alpha_addr = 0, rgb_inst = 0, alpha_inst = 0;
  uint32_t ext_addr = 0;        // bit 5 of every register number (R400 extended mode)
};
[[nodiscard]] FragmentStatus encode_us_alu(const UsAluInstruction& alu, bool extended, UsAluWords* out);

// ------------------------------------------------------------------------------------------------------------ swizzles
// A component request of an RGB argument: R, G, B or A of the source, or 0.0, 1.0, 0.5.
enum class UsComponent : uint8_t { R = 0, G = 1, B = 2, A = 3, Zero = 4, One = 5, Half = 6 };
// The RGB selector for source `src` (0-2, or 3 for srcp) read as (x, y, z); false when the hardware has no such selector.
[[nodiscard]] bool us_rgb_selector(uint32_t src, UsComponent x, UsComponent y, UsComponent z, uint8_t* out);
// The alpha selector for one component of source `src` (0-2, 3 for srcp); false when none exists.
[[nodiscard]] bool us_alpha_selector(uint32_t src, UsComponent c, uint8_t* out);
// A swizzle without a selector is built in a temporary first: up to three moves, each writing the components that take the same
// replicated selector (RRR, GGG, BBB, the alpha splat, 0, 1, 0.5). `moves` receives (selector, write mask) pairs for one source.
struct UsSwizzleMove {
  uint8_t select = 0;           // an RGB selector of source 0
  uint8_t write_mask = 0;
};
uint32_t us_swizzle_moves(UsComponent x, UsComponent y, UsComponent z, UsSwizzleMove moves[3]);

// ------------------------------------------------------------------------------------------------------------ program
struct UsNode {
  uint32_t tex_first = 0, tex_count = 0;
  uint32_t alu_first = 0, alu_count = 0;   // 0: the encoder adds one no-op ALU instruction
};
struct UsProgramDesc {
  ArrayView<const UsTexInstruction> tex;
  ArrayView<const UsAluInstruction> alu;
  ArrayView<const UsNode> nodes;           // 1-4, in execution order, covering the lists in order
  uint32_t highest_temporary = 0;          // US_PIXSIZE
};

struct UsProgram {
  explicit UsProgram(allocators::IAllocator& allocator) : alu(allocator), tex(allocator) {}
  List<UsAluWords> alu;                    // after the no-ops of empty nodes
  List<uint32_t> tex;
  uint32_t config = 0, pixsize = 0, code_offset = 0, code_ext = 0;
  uint32_t code_addr[4] = {};
  uint32_t w_fmt = 0, fg_depth_src = 0;
  bool extended = false;                   // R400 extended mode in use
  bool r400 = false;                       // R400 class: US_CODE_EXT and US_CODE_BANK are always written
  bool writes_depth = false, writes_color = false, kills = false;
};

// Builds the register image: checks the nodes (in order, only the first without texture instructions, no texture read of a
// temporary written by an ALU instruction of the same node), adds no-op ALU instructions, picks the extended mode when needed (R400
// class only), and computes every control register.
[[nodiscard]] FragmentStatus build_us_program(const AmdR300Chip& chip, const UsProgramDesc& desc, UsProgram* out);
// The upload order of 11.10, with the depth source registers.
void append_us_program(AmdR300CommandWriter& writer, const UsProgram& program);
// Constants from `first` (0-31), four IEEE floats each, converted to the 24-bit format.
[[nodiscard]] FragmentStatus append_us_constants(AmdR300CommandWriter& writer, uint32_t first, ArrayView<const uint32_t> values);

}  // namespace hardware::amd_r300
