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

// An assembler for the AMD GCN/RDNA shader instruction set of every generation, GFX6 to GFX13 (docs/Hardware/AMD/GcnShaderIsa.md
// section 5.2 and 5.9.2): one method per instruction format, each taking the generation-independent opcode enumerations of
// AmdIsaOpcodes.hpp and Operands of AmdIsaOperands.hpp and writing the words of the target's encoding.
//
// Errors are sticky: the first failure (an instruction the target lacks, an operand that does not fit, a literal the format cannot take,
// memory running out) is kept in status(), together with the dword index at which it happened, and nothing is written for the failing
// instruction. Code is usable only when status() is EncodeStatus::Ok; finish() is the [[nodiscard]] check a caller makes.
//
// GFX12.5 VGPR MSBs (5.9.5): the assembler knows the MSB value in force (set_vgpr_msb() emits s_set_vgpr_msb and records it) and refuses
// a VGPR operand whose bits 9:8 differ from the MSBs of its slot, so code it accepts addresses the registers its operands name.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaCachePolicy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaOperands.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_isa {

enum class EncodeStatus : uint8_t {
  Ok,
  OutOfMemory,
  NotOnTarget,        // the instruction, the format or a field does not exist on this generation
  BadOperand,         // an operand that cannot be named here (encode_operand failed, or the wrong kind for the field)
  LiteralNotAllowed,  // a literal in a format or generation that takes none (VOP3 before GFX10, SOPK, DPP, SDWA)
  TwoLiterals,        // two different literal values in one instruction
  FieldRange,         // an immediate, offset, mask or count that does not fit its field
  VgprMsb,            // GFX12.5: a VGPR whose bits 9:8 differ from the MSBs in force for its slot
  VopdPairing,        // two VOPD halves that break a pairing rule (vopd_check says which)
};
const char* encode_status_name(EncodeStatus status);

// The VOP3 modifiers (5.2.3, 5.3): abs and neg per source (bit n = source n), opsel (bits 0-2 the sources' high halves, bit 3 the
// destination's; GFX9+), clamp, omod (0 none, 1 x2, 2 x4, 3 /2).
struct Vop3Mods {
  uint8_t abs = 0, neg = 0, opsel = 0;
  bool clamp = false;
  uint8_t omod = 0;
};

// VOP3P modifiers (5.2.3): neg_lo / neg_hi per source, opsel / opsel_hi per source (opsel_hi defaults to "high half reads the high half").
struct Vop3pMods {
  uint8_t neg_lo = 0, neg_hi = 0, opsel = 0, opsel_hi = 7;
  bool clamp = false;
};

// DPP16 (GFX8+; 5.2.4). ctrl is the dpp_ctrl value of the table (quad_perm, row_shl ...). The DPP dword carries src0's abs/neg here.
struct Dpp16 {
  uint16_t ctrl = 0xE4;            // quad_perm(0,1,2,3): the identity
  uint8_t row_mask = 0xF, bank_mask = 0xF;
  bool bound_ctrl = false, fetch_inactive = false;
  bool src0_abs = false, src0_neg = false, src1_abs = false, src1_neg = false;
};
// DPP8 (GFX10+): eight 3-bit lane selects.
struct Dpp8 {
  uint8_t lanes[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  bool fetch_inactive = false;     // GFX11+ (marker 234)
};
// SDWA (GFX8 to GFX10.3): selects 0-3 byte, 4 word 0, 5 word 1, 6 dword; dst_unused 0 pad, 1 sign-extend, 2 preserve.
struct Sdwa {
  uint8_t dst_sel = 6, dst_unused = 0, src0_sel = 6, src1_sel = 6;
  bool src0_sext = false, src1_sext = false, src0_abs = false, src0_neg = false, src1_abs = false, src1_neg = false;
  bool clamp = false;
  uint8_t omod = 0;
  Operand vopc_sdst;               // VOPC: write this SGPR instead of VCC (None: VCC)
};
// Which extension word a VOP1/VOP2/VOPC (or, GFX11+, a VOP3/VOP3P) instruction carries.
struct VopExtension {
  enum class Kind : uint8_t { None, Dpp16, Dpp8, Sdwa } kind = Kind::None;
  Dpp16 dpp16;
  Dpp8 dpp8;
  Sdwa sdwa;
};

// DPP16 control values (5.2.4).
namespace dpp {
constexpr uint16_t quad_perm(uint32_t l0, uint32_t l1, uint32_t l2, uint32_t l3) {
  return static_cast<uint16_t>((l0 & 3) | (l1 & 3) << 2 | (l2 & 3) << 4 | (l3 & 3) << 6);
}
constexpr uint16_t row_shl(uint32_t n) { return static_cast<uint16_t>(0x100 + n); }   // 1-15
constexpr uint16_t row_shr(uint32_t n) { return static_cast<uint16_t>(0x110 + n); }   // 1-15
constexpr uint16_t row_ror(uint32_t n) { return static_cast<uint16_t>(0x120 + n); }   // 1-15
inline constexpr uint16_t kWaveShl1 = 0x130, kWaveRol1 = 0x134, kWaveShr1 = 0x138, kWaveRor1 = 0x13C;   // GFX8, GFX9
inline constexpr uint16_t kRowMirror = 0x140, kRowHalfMirror = 0x141;
inline constexpr uint16_t kRowBcast15 = 0x142, kRowBcast31 = 0x143;                                     // GFX8, GFX9
constexpr uint16_t row_share(uint32_t n) { return static_cast<uint16_t>(0x150 + (n & 15)); }         // GFX10+
constexpr uint16_t row_xmask(uint32_t n) { return static_cast<uint16_t>(0x160 + (n & 15)); }         // GFX10+
// Whether `ctrl` is a defined control value on the target.
[[nodiscard]] bool valid(const IsaTarget& target, uint16_t ctrl);
}  // namespace dpp

// A VOP3 opcode: a VOP3-only instruction, or a VOP1/VOP2/VOPC/VINTRP instruction promoted to VOP3 (5.2.3).
struct Vop3Opcode {
  Format format = Format::Vop3;
  uint16_t index = 0;
};
constexpr Vop3Opcode vop3_op(Vop3 op) { return Vop3Opcode{Format::Vop3, static_cast<uint16_t>(op)}; }
constexpr Vop3Opcode vop3_op(Vop1 op) { return Vop3Opcode{Format::Vop1, static_cast<uint16_t>(op)}; }
constexpr Vop3Opcode vop3_op(Vop2 op) { return Vop3Opcode{Format::Vop2, static_cast<uint16_t>(op)}; }
constexpr Vop3Opcode vop3_op(Vopc op) { return Vop3Opcode{Format::Vopc, static_cast<uint16_t>(op)}; }
constexpr Vop3Opcode vop3_op(Vintrp op) { return Vop3Opcode{Format::Vintrp, static_cast<uint16_t>(op)}; }
// The VOP3 opcode number on `target` (VOPC + 0, VOP2 + 0x100, VOP1 + 0x180 or + 0x140 on GFX8/9, VINTRP + 0x270 on GFX8/9 and + 0x200 on
// GFX10/10.3 as LLVM encodes it); kNo when the instruction or its VOP3 form does not exist there.
uint16_t vop3_promoted_opcode(const IsaTarget& target, Vop3Opcode op);

// A VOPD half (5.2.3): dst a VGPR; src0 any 9-bit source; vsrc1 a VGPR (None for v_dual_mov_b32); for VOPD3 also vsrc2.
struct VopdHalf {
  Operand dst, src0, vsrc1, vsrc2;
};
// Why a VOPD pair is refused (the rules of 5.2.3, numbered as there).
enum class VopdViolation : uint8_t {
  None,
  NotOnTarget,       // an opcode the level lacks, or VOPD before GFX11 / VOPD3 before GFX12.5
  NotVgpr,           // a destination or vsrc that is not a VGPR
  DstParity,         // rule 1: vdstX and vdstY of equal parity (two-dword VOPD)
  DstOverlap,        // rule 1 / 5.9.4: the halves write the same register
  Src0Bank,          // rule 2: src0X and src0Y in one bank
  Vsrc1Bank,         // rule 2
  Src2Parity,        // rule 2: the accumulators of two fmac/dot2acc halves of equal parity
  Src0Parity,        // rule 3 (GFX11.0, GFX11.5): src0X and src0Y of equal parity
  Vsrc1Parity,       // rule 3
  Literal,           // rule 5: two different literals, or a literal where the form takes none
  ScalarCount,       // rule 5: a half reading two scalar values, or the pair reading more than two
  MissingK,          // v_dual_fmaak/fmamk without its literal K, or a K for halves that take none
};
const char* vopd_violation_name(VopdViolation v);

// Scalar memory arguments (5.2.2, 5.7).
struct SmemArgs {
  Operand sdata;               // the destination (loads) or data (stores); for the GFX12 prefetches use sgpr(length)
  uint32_t sbase = 0;          // first SGPR of the address pair or buffer descriptor (even)
  int32_t offset = 0;          // byte offset (dword multiple on GFX6/7)
  Operand soffset;             // an SGPR offset (None: none); on GFX6/7/8 not together with an immediate offset
  bool glc = false, dlc = false;
  uint8_t scope = 0, th = 0;   // GFX12+ cache policy (th: the two low bits only)
  bool nv = false, scale_offset = false;   // GFX12.5, GFX13
};

// ---------------------------------------------------------------- memory, interpolation and export formats (5.2.5 - 5.2.10)
//
// Data and address operands are VGPRs (None where the instruction has none: the field is written 0). On CDNA gfx90a and later the data
// operands (vdst, vdata, DS data) may be AGPRs instead: the instruction then carries the acc bit (5.8), and all of its data operands must
// be of the one kind. Cache-policy bits come in a CachePolicy (AmdIsaCachePolicy.hpp); a bit the target lacks is refused (NotOnTarget).

// LDS/GDS (5.2.6). read2/write2 forms take two 8-bit offsets in units of the element size; the other forms one 16-bit byte offset
// (set_offset). gds: GFX6 to GFX11.
struct DsArgs {
  Operand vdst, addr, data0, data1;
  uint8_t offset0 = 0, offset1 = 0;
  bool gds = false;
  void set_offset(uint16_t bytes) {
    offset0 = static_cast<uint8_t>(bytes);
    offset1 = static_cast<uint8_t>(bytes >> 8);
  }
};

// MUBUF / MTBUF (GFX6 to GFX11) and VBUFFER (GFX12+) (5.2.7, 5.9.2, 5.9.3).
struct BufferArgs {
  Operand vdata;              // the first data register
  Operand vaddr;              // index, offset, both (a pair: index first) or the GFX6/7 addr64 address; None when none is used
  uint32_t srsrc = 0;         // the first SGPR of the four-dword descriptor (a multiple of 4)
  Operand rsrc_index;         // GFX13 indexed resource (5.9.3): an SGPR or other 32-bit scalar operand (rsrcidx(sN)) or a VGPR
                              // (rsrcidx(vN)); None: the descriptor is in srsrc
  Operand soffset;            // an SGPR, M0 or (before GFX12) an inline constant; None: no offset (inline 0 before GFX12, NULL after)
  uint32_t offset = 0;        // byte offset: 12 bits before GFX12, 24 bits (unsigned) from GFX12 on
  bool idxen = false, offen = false;
  bool addr64 = false;        // GFX6/7 MUBUF
  bool lds = false;           // MUBUF GFX6 to GFX11: load into LDS
  bool tfe = false;
  CachePolicy cache;
  uint8_t format = 0;         // MTBUF and the GFX12 typed VBUFFER: the 7-bit format field (GFX6-9: dfmt and nfmt as the device docs pack them)
};

// MIMG (GFX6 to GFX11), VIMAGE and VSAMPLE (GFX12+) (5.2.8, 5.9.2, 5.9.3).
struct ImageArgs {
  Operand vdata;
  ArrayView<const Operand> vaddr;   // the address VGPRs in order. A run of consecutive registers is one contiguous address; anything else
                                    // is a non-sequential address (NSA, GFX10+), within the limits of the level (5.2.8). The last entry may
                                    // start a contiguous vector holding the remaining components (GFX11, GFX12).
  uint32_t srsrc = 0;               // the first SGPR of the resource (a multiple of 4)
  uint32_t ssamp = 0;               // the first SGPR of the sampler (a multiple of 4); used by the sampling instructions
  Operand rsrc_index;               // GFX13 indexed resource, as BufferArgs::rsrc_index
  uint8_t dmask = 0xF;
  uint8_t dim = 0;                  // GFX10+: 0 1D, 1 2D, 2 3D, 3 cube, 4 1D array, 5 2D array, 6 2D MSAA, 7 2D MSAA array
  bool da = false;                  // GFX6 to GFX9: array
  bool unrm = false, r128 = false, a16 = false, d16 = false, tfe = false, lwe = false;
  CachePolicy cache;
};

// FLAT / GLOBAL / SCRATCH (GFX7 to GFX11) and VFLAT (GFX12+) (5.2.9, 5.9.2).
struct FlatArgs {
  Operand vdst;               // loads and returning atomics
  Operand addr;               // the VGPR address (a pair), or the 32-bit VGPR offset with saddr; None for a scratch access by saddr only
  Operand data;               // stores and atomics
  Operand saddr;              // GLOBAL: an SGPR pair base; SCRATCH: an SGPR offset; None: off
  int32_t offset = 0;         // byte offset (per level: GFX9 0..4095 flat, -4096..4095 global/scratch; GFX10 -2048..2047, flat 0;
                              // GFX11 -4096..4095; GFX12 -8 MiB .. 8 MiB - 1)
  bool lds = false;           // GFX9, GFX10: a global/scratch load into LDS
  bool scale_offset = false;  // GFX12.5, GFX13
  CachePolicy cache;
};

// EXP (5.2.10). Targets 0-7 MRT, 8 MRTZ, 9 NULL (GFX6-10.3), 12-16 POS0-4, 20 PRIM (GFX10+), 21/22 dual-source blend (GFX11+),
// 32-63 PARAM0-31 (GFX6-10.3).
namespace exp_target {
inline constexpr uint8_t kMrt0 = 0, kMrtz = 8, kNull = 9, kPos0 = 12, kPrim = 20, kDualSrc0 = 21, kDualSrc1 = 22, kParam0 = 32;
}
struct ExportArgs {
  uint8_t target = 0;
  uint8_t enable = 0xF;       // channel mask
  Operand src[4];             // VGPRs; None for disabled channels
  bool done = false;
  bool vm = false;            // GFX6 to GFX10.3
  bool compr = false;         // GFX6 to GFX10.3
  bool row_en = false;        // GFX11+
};

// VINTERP (GFX11+, 5.2.5): neg per source, opsel, clamp and the export wait count.
struct VinterpMods {
  uint8_t neg = 0, opsel = 0, wait_exp = 0;
  bool clamp = false;
};

// CDNA VOP3P-MAI fields (5.8): cbsz 0-7, abid 0-15, blgp 0-7.
struct MaiMods {
  uint8_t cbsz = 0, abid = 0, blgp = 0;
};
// gfx950 scaled MFMA: the two scale sources of the v_mfma_ld_scale_b32 pair, with their opsel (2 bits) and opsel_hi (2 bits).
struct MfmaScale {
  Operand src0, src1;
  uint8_t opsel = 0, opsel_hi = 0;
};
// The packed f32 VALU of CDNA gfx90a and later (5.8), VOP3P opcodes.
enum class CdnaPackedF32 : uint8_t { v_pk_fma_f32 = 0x30, v_pk_mul_f32 = 0x31, v_pk_add_f32 = 0x32, v_pk_mov_b32 = 0x33 };

// GFX12.5 scaled WMMA (VOP3PX2, 5.9.2): the matrix formats and scales.
struct WmmaScaleMods {
  uint8_t a_format = 0, b_format = 0;               // 0-7 (the f8f6f4 shape only; the f4 shape has no format field)
  uint8_t a_scale = 0, b_scale = 0;                 // scale selector, 0 or 1
  uint8_t a_scale_format = 0, b_scale_format = 0;   // 0-3
  bool a_reuse = false, b_reuse = false, clamp = false;
  uint8_t neg_lo = 0, neg_hi = 0;                   // per source (bit n = source n)
};

class AmdIsaAssembler {
 public:
  AmdIsaAssembler(allocators::IAllocator& allocator, const IsaTarget& target) : words_(allocator), target_(target) {}

  const IsaTarget& target() const { return target_; }
  EncodeStatus status() const { return status_; }
  uint32_t error_at() const { return error_at_; }      // the dword index of the instruction that failed first
  [[nodiscard]] EncodeStatus finish() const { return status_; }
  ArrayView<const uint32_t> words() const { return words_.view(); }
  uint32_t size() const { return static_cast<uint32_t>(words_.count()); }   // dwords

  // Scalar ALU (5.2.1). sopk: for s_setreg_imm32_b32 pass the value as `literal` (it follows the instruction).
  void sop2(Sop2 op, const Operand& sdst, const Operand& src0, const Operand& src1);
  void sop1(Sop1 op, const Operand& sdst, const Operand& src0);
  void sopc(Sopc op, const Operand& src0, const Operand& src1);
  void sopk(Sopk op, const Operand& sdst, uint16_t simm16);
  void sopk_literal(Sopk op, const Operand& sdst, uint16_t simm16, uint32_t literal);
  void sopp(Sopp op, uint16_t simm16 = 0);
  // A SOPP branch to the dword index `target_dword` of this code (branch target = PC + 4 + simm16 * 4).
  void branch(Sopp op, uint32_t target_dword);
  // A SOPP branch whose target is not known yet: returns the dword index to give patch_branch().
  uint32_t branch_forward(Sopp op);
  void patch_branch(uint32_t at, uint32_t target_dword);

  // Scalar memory (5.2.2).
  void smem(Smem op, const SmemArgs& args);

  // Vector ALU (5.2.3, 5.2.4). vsrc1 and vdst must be VGPRs; src0 may be anything a 9-bit source names. VOPC writes VCC (EXEC for v_cmpx
  // on GFX10+). v_madmk/v_madak/v_fmamk/v_fmaak take their constant K through vop2_k (vop2 refuses them): a 32-bit K, or a 64-bit one
  // for v_fmamk_f64/v_fmaak_f64 (GFX12.5, GFX13; written as a 64-bit literal, as LLVM does).
  void vop1(Vop1 op, const Operand& vdst, const Operand& src0, const VopExtension& ext = VopExtension());
  void vop2(Vop2 op, const Operand& vdst, const Operand& src0, const Operand& vsrc1, const VopExtension& ext = VopExtension());
  void vop2_k(Vop2 op, const Operand& vdst, const Operand& src0, const Operand& vsrc1, uint64_t k);
  void vopc(Vopc op, const Operand& src0, const Operand& vsrc1, const VopExtension& ext = VopExtension());
  // VOP3: `dst` is a VGPR, or a scalar destination for VOPC and the lane reads (it goes to [7:0]). `sdst` (not None) selects the VOP3b form
  // with the second, scalar result in w0 [14:8] (carry-out, v_div_scale, v_mad_u64_u32); abs and opsel must then be 0.
  void vop3(Vop3Opcode op, const Operand& dst, const Operand& src0, const Operand& src1, const Operand& src2, const Vop3Mods& mods = Vop3Mods(),
            const Operand& sdst = Operand(), const VopExtension& ext = VopExtension());
  void vop3p(Vop3p op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const Vop3pMods& mods = Vop3pMods(),
             const VopExtension& ext = VopExtension());

  // VOPD dual issue (GFX11+, wave32 code only). `k` is the literal K of v_dual_fmaak_f32 / v_dual_fmamk_f32 (one, shared by both halves).
  // The pair is checked with vopd_check first; a refused pair fails with VopdPairing (vopd_violation() says why).
  void vopd(VopdX opx, const VopdHalf& x, VopdY opy, const VopdHalf& y, const Operand& k = Operand());
  // VOPD3 (GFX12.5, GFX13): three sources per half and a negate bit per source (bit 0 src0X ... bit 5 vsrc2Y). Takes no literal.
  void vopd3(Vopd3X opx, const VopdHalf& x, Vopd3Y opy, const VopdHalf& y, uint8_t neg = 0);
  VopdViolation vopd_violation() const { return vopd_violation_; }

  // Memory, interpolation and export formats.
  void ds(Ds op, const DsArgs& args);
  void mubuf(Mubuf op, const BufferArgs& args);
  void mtbuf(Mtbuf op, const BufferArgs& args);
  void mimg(Mimg op, const ImageArgs& args);
  void flat(Flat op, const FlatArgs& args);
  void global(Global op, const FlatArgs& args);
  void scratch(Scratch op, const FlatArgs& args);
  void exp(const ExportArgs& args);
  // VINTRP (GFX6 to GFX10.3): vsrc is the i/j VGPR; attr 0-63, chan 0-3. v_interp_mov_f32 takes the vertex instead (0 P10, 1 P20, 2 P0).
  void vintrp(Vintrp op, const Operand& vdst, const Operand& vsrc, uint32_t attr, uint32_t chan);
  void vintrp_mov(const Operand& vdst, uint32_t vertex, uint32_t attr, uint32_t chan);
  // The VOP3 form of interpolation (GFX8 to GFX10.3): the 16-bit v_interp_p1ll/p1lv/p2 instructions (Vop3) and the promoted 32-bit VINTRP
  // instructions. src0 is the i/j (or data) operand, src2 the third operand (None when unused); `high` reads the high half of the
  // attribute. abs/neg bits index the VOP3 source slots (slot 0 holds the attribute word, slot 1 src0, slot 2 src2).
  void vintrp_vop3(Vop3Opcode op, const Operand& vdst, const Operand& src0, const Operand& src2, uint32_t attr, uint32_t chan, bool high,
                   const Vop3Mods& mods = Vop3Mods());
  void vinterp(Vinterp op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
               const VinterpMods& mods = VinterpMods());
  // LDSDIR (GFX11+): wait_vdst 0-15, wait_vsrc GFX12+.
  void ldsdir(Ldsdir op, const Operand& vdst, uint32_t attr, uint32_t chan, uint32_t wait_vdst = 0, bool wait_vsrc = false);

  // CDNA matrix instructions (5.8). `opcode` is a VOP3P-MAI opcode of GcnShaderIsa.CdnaMatrix.md defined on the target. vdst and src2 are
  // AGPRs or (gfx90a+) VGPRs, src2 may also be an inline constant; src0/src1 VGPRs or AGPRs.
  void mfma(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const MaiMods& mods = MaiMods());
  // gfx950: a v_mfma_scale_* instruction (the VOP3PX form): the v_mfma_ld_scale_b32 pair, then the MFMA pair with abid = 1.
  void mfma_scaled(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const MfmaScale& scale,
                   const MaiMods& mods = MaiMods());
  void accvgpr_read(const Operand& vdst, const Operand& asrc);   // VGPR <- AGPR
  void accvgpr_write(const Operand& adst, const Operand& src);   // AGPR <- VGPR or inline constant
  void cdna_pk_f32(CdnaPackedF32 op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2,
                   const Vop3pMods& mods = Vop3pMods());
  // GFX12.5 scaled WMMA (VOP3PX2): `op` is one of the v_wmma_scale*_ instructions; the matching v_wmma_ld_scale*_paired instruction is
  // chosen from it. scale_src0/1 are 9-bit sources (VGPRs or SGPRs) and are not subject to the VGPR MSBs.
  void wmma_scaled(Vop3p op, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const Operand& scale_src0,
                   const Operand& scale_src1, const WmmaScaleMods& mods = WmmaScaleMods());

  // GFX12.5: emits s_set_vgpr_msb with the new MSBs (each 0-3) and records them. Directly after an s_setreg of MODE it puts an s_nop
  // first (gfx1250 drops an s_set_vgpr_msb there, 5.9.5).
  void set_vgpr_msb(uint32_t dst, uint32_t src0, uint32_t src1, uint32_t src2);
  uint32_t vgpr_msb_dst() const { return msb_[0]; }
  // GFX12.5: whether the MSBs in force are known. An s_setreg of MODE makes them unknown (it may clobber MODE [19:12], 5.9.5) unless it
  // is an s_setreg_imm32_b32 that writes all of [19:12]; while unknown every VGPR operand fails with VgprMsb until set_vgpr_msb().
  bool vgpr_msb_known() const { return msb_known_; }
  // A branch target at the current position (5.9.5: the MSBs are zero at every branch target). On GFX12.5 a fall-through path with
  // non-zero MSBs gets an s_set_vgpr_msb 0 first. Returns the dword index for branch() / patch_branch(). Branches, calls and
  // s_setpc / s_swappc reset non-zero MSBs to zero themselves before they are emitted.
  uint32_t label();

  // Raw words (constant data, pre-encoded instructions). Counted like an instruction for error_at().
  void emit(uint32_t word);
  // Records a failure found by a helper that builds instructions on this assembler (emit_wait ...); sticky like the others.
  void set_error(EncodeStatus status) { (void)fail(status); }

 private:
  struct Literal {
    uint8_t dwords = 0;
    uint32_t lo = 0, hi = 0;
  };
  bool fail(EncodeStatus status);
  bool ok() const { return status_ == EncodeStatus::Ok; }
  // GFX12.5: s_set_vgpr_msb 0 when the MSBs are not known to be zero (before a control transfer, 5.9.5).
  void zero_vgpr_msb();
  // GFX12.5: the effect of an s_setreg on the MSBs in force; `literal` is the s_setreg_imm32_b32 value (null for s_setreg_b32).
  void track_setreg(uint16_t simm16, const uint32_t* literal);
  uint16_t column_opcode(Format format, uint32_t index);
  [[nodiscard]] bool operand(const Operand& op, Slot slot, uint32_t msb_slot, Literal* lit, uint16_t* code);
  [[nodiscard]] bool put(ArrayView<const uint32_t> words, const Literal& lit);
  [[nodiscard]] bool extension(const VopExtension& ext, const Operand& src0, bool vopc, uint16_t* src0_field, uint32_t* ext_word);
  [[nodiscard]] bool vop3p_words(uint16_t opc, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const Vop3pMods& mods,
                   const VopExtension& ext);
  // Memory helpers (AmdIsaMemory.cpp).
  [[nodiscard]] bool data_regs(ArrayView<const Operand* const> ops, bool* acc);
  [[nodiscard]] bool vgpr_field(const Operand& op, uint32_t msb_slot, uint16_t* code);
  [[nodiscard]] bool cache_bits_legacy(const CachePolicy& cache, bool dlc_allowed);
  [[nodiscard]] bool cache_bits_gfx12(const CachePolicy& cache, bool nv_allowed, bool fill_allowed);
  [[nodiscard]] bool resource_field(uint32_t srsrc, const Operand& index, uint16_t* field);
  void buffer(Format format, uint32_t index, const BufferArgs& args);
  void flat_segment(Format format, uint32_t index, uint32_t segment, const FlatArgs& args);
  [[nodiscard]] bool mai_words(uint8_t opcode, const Operand& vdst, const Operand& src0, const Operand& src1, const Operand& src2, const MaiMods& mods,
                 uint32_t* w0, uint32_t* w1);

  List<uint32_t> words_;
  IsaTarget target_;
  EncodeStatus status_ = EncodeStatus::Ok;
  uint32_t error_at_ = 0;
  uint8_t msb_[4] = {0, 0, 0, 0};   // GFX12.5 MSBs in force: dst, src0, src1, src2
  bool msb_known_ = true;
  uint32_t mode_setreg_end_ = UINT32_MAX;   // the dword index just after the last s_setreg of MODE (GFX12.5)
  VopdViolation vopd_violation_ = VopdViolation::None;
};

// The pairing rules of 5.2.3 for a two-dword VOPD on `target` (rules 1-5; rule 6 is the format's: it has no modifier fields). Rule 7 (swap
// the sources of a commutable half) is the caller's choice: try again with src0 and vsrc1 exchanged.
VopdViolation vopd_check(const IsaTarget& target, VopdX opx, const VopdHalf& x, VopdY opy, const VopdHalf& y, const Operand& k = Operand());

}  // namespace hardware::amd_isa
