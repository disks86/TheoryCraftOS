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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"

namespace hardware::amd_isa {

namespace {

// The CDNA VOP3P-MAI opcodes with their own layout (5.8), as the assembler writes them.
constexpr uint16_t kMfmaLdScale = 0x2C, kAccvgprRead = 0x58, kAccvgprWrite = 0x59;
constexpr uint16_t kCdnaPackedFirst = 0x30, kCdnaPackedLast = 0x33;
constexpr const char* kCdnaPackedNames[] = {"v_pk_fma_f32", "v_pk_mul_f32", "v_pk_add_f32", "v_pk_mov_b32"};

constexpr bool level_in(const IsaTarget& t, GfxLevel lo, GfxLevel hi) {
  return static_cast<uint8_t>(t.level) >= static_cast<uint8_t>(lo) && static_cast<uint8_t>(t.level) <= static_cast<uint8_t>(hi);
}

uint8_t cdna_bit(Cdna c) {
  switch (c) {
    case Cdna::Gfx908: return kCdnaGfx908;
    case Cdna::Gfx90a: return kCdnaGfx90a;
    case Cdna::Gfx942: return kCdnaGfx942;
    case Cdna::Gfx950: return kCdnaGfx950;
    default: return 0;
  }
}

class Decoder {
 public:
  Decoder(const IsaTarget& t, ArrayView<const uint32_t> code, DecodedInstruction* out) : t_(t), code_(code), out_(out) {}

  DecodeStatus run(uint32_t w0) {
    if ((w0 >> 31) == 0) return valu32(w0);
    if ((w0 >> 30) == 2) return scalar(w0);
    return other(w0);
  }

 private:
  const IsaTarget& t_;
  ArrayView<const uint32_t> code_;
  DecodedInstruction* out_;
  uint8_t literal_ = 0;   // literal dwords claimed so far

  bool word(uint32_t i, uint32_t* w) const { return code_.try_get(i, w); }

  // Finds `opcode` in `format`'s column for the level (with gfx1251's additions) and records the instruction.
  bool lookup(Format format, uint16_t opcode) {
    uint32_t index = 0;
    bool found = find_opcode(format, opcode_column(t_.level), opcode, &index);
    if (!found && t_.level == GfxLevel::Gfx12_5 && (t_.quirks & kQuirkGfx1251) != 0) {
      for (const Gfx1251Opcode& g : kGfx1251Opcodes) {
        if (g.format == static_cast<uint8_t>(format) && g.opcode == opcode) {
          index = g.index;
          found = true;
          break;
        }
      }
    }
    if (!found) return false;
    out_->format = format;
    out_->index = static_cast<uint16_t>(index);
    out_->opcode = opcode;
    out_->name = format_table(format).names[index];
    return true;
  }

  // A source operand field. 255 claims a 32-bit literal (several fields may share it), 254 a 64-bit one where `allow64` (GFX12.5/13
  // non-VOP3 formats, 5.9.6); any other number must exist in the level's operand space.
  bool source(uint16_t code, bool nine_bits, bool allow32, bool allow64) {
    if (code == kOperandLiteral) {
      if (!allow32 || literal_ == 2) [[unlikely]] return false;
      literal_ = 1;
      return true;
    }
    if (code == kOperandLiteral64) {
      if (!allow64 || below(t_, GfxLevel::Gfx12_5) || literal_ == 1) [[unlikely]] return false;
      literal_ = 2;
      return true;
    }
    Operand o;
    if (!decode_operand(t_, code, nine_bits, &o)) [[unlikely]] return false;
    return o.kind != OperandKind::Literal && o.kind != OperandKind::Literal64;
  }

  // The DPP16 / DPP8 / SDWA marker in a src0 field: records the extension and checks the extension dword. `handled` is false when the
  // field is an ordinary operand.
  DecodeStatus extension(uint16_t src0, uint32_t ext_index, bool vop3, bool* handled) {
    *handled = true;
    if (src0 == kOperandSdwa && !vop3 && level_in(t_, GfxLevel::Gfx8, GfxLevel::Gfx10_3)) {
      out_->extension = DecodedExtension::Sdwa;
      uint32_t ext = 0;
      if (!word(ext_index, &ext)) [[unlikely]] return DecodeStatus::Truncated;
      const uint32_t dst_sel = (ext >> 8) & 7u, src0_sel = (ext >> 16) & 7u, src1_sel = (ext >> 24) & 7u;
      if (dst_sel > 6 || src0_sel > 6 || src1_sel > 6) [[unlikely]] return DecodeStatus::BadField;
      return DecodeStatus::Ok;
    }
    const bool vop3_ext_level = !vop3 || at_least(t_, GfxLevel::Gfx11);
    if (src0 == kOperandDpp16 && at_least(t_, GfxLevel::Gfx8) && vop3_ext_level) {
      out_->extension = DecodedExtension::Dpp16;
      uint32_t ext = 0;
      if (!word(ext_index, &ext)) [[unlikely]] return DecodeStatus::Truncated;
      if (!dpp::valid(t_, static_cast<uint16_t>((ext >> 8) & 0x1FFu))) [[unlikely]] return DecodeStatus::BadField;
      return DecodeStatus::Ok;
    }
    const bool dpp8_level = src0 == kOperandDpp8 ? at_least(t_, GfxLevel::Gfx10) : at_least(t_, GfxLevel::Gfx11);
    if ((src0 == kOperandDpp8 || src0 == kOperandDpp8Fi) && dpp8_level && vop3_ext_level) {
      out_->extension = DecodedExtension::Dpp8;
      uint32_t ext = 0;
      if (!word(ext_index, &ext)) [[unlikely]] return DecodeStatus::Truncated;
      return DecodeStatus::Ok;
    }
    *handled = false;
    return DecodeStatus::Ok;
  }

  // Sets the length: `base` own dwords, an extension dword, and the literal.
  DecodeStatus finish(uint32_t base) {
    const uint32_t ext = out_->extension != DecodedExtension::None ? 1u : 0u;
    const uint32_t total = base + ext + out_->nsa_dwords + literal_;
    out_->literal_dwords = literal_;
    out_->dwords = static_cast<uint8_t>(total);
    if (total > code_.size()) [[unlikely]] return DecodeStatus::Truncated;
    return DecodeStatus::Ok;
  }

  // ------------------------------------------------------------ scalar ALU (5.2.1)

  DecodeStatus scalar(uint32_t w0) {
    const uint32_t top9 = w0 >> 23;
    const bool lit64 = at_least(t_, GfxLevel::Gfx12_5);
    const uint16_t s0 = w0 & 0xFFu, s1 = (w0 >> 8) & 0xFFu;
    if (top9 == 0x17F) {
      if (!lookup(Format::Sopp, (w0 >> 16) & 0x7Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
      return finish(1);
    }
    if (top9 == 0x17E) {
      if (!lookup(Format::Sopc, (w0 >> 16) & 0x7Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
      if (!source(s0, false, true, lit64) || !source(s1, false, true, lit64)) [[unlikely]] return DecodeStatus::BadOperand;
      return finish(1);
    }
    if (top9 == 0x17D) {
      if (!lookup(Format::Sop1, (w0 >> 8) & 0xFFu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
      if (!source(s0, false, true, lit64)) [[unlikely]] return DecodeStatus::BadOperand;
      return finish(1);
    }
    if ((w0 >> 28) == 0xB) {
      if (!lookup(Format::Sopk, (w0 >> 23) & 0x1Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
      if (out_->index == static_cast<uint16_t>(Sopk::s_setreg_imm32_b32)) literal_ = 1;   // its value follows as a literal
      return finish(1);
    }
    if (!lookup(Format::Sop2, (w0 >> 23) & 0x7Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    if (!source(s0, false, true, lit64) || !source(s1, false, true, lit64)) [[unlikely]] return DecodeStatus::BadOperand;
    return finish(1);
  }

  // ------------------------------------------------------------ VOP1, VOP2, VOPC (5.2.3, 5.2.4)

  bool k_instruction(bool* k64) const {
    *k64 = false;
    if (out_->format != Format::Vop2) return false;
    const Vop2 op = static_cast<Vop2>(out_->index);
    if (op == Vop2::v_fmamk_f64 || op == Vop2::v_fmaak_f64) {
      *k64 = true;   // K is a 64-bit literal (LLVM's GFX12.5/13 encodings)
      return true;
    }
    return op == Vop2::v_madmk_f32 || op == Vop2::v_madak_f32 || op == Vop2::v_madmk_f16 || op == Vop2::v_madak_f16 || op == Vop2::v_fmamk_f32 ||
           op == Vop2::v_fmaak_f32 || op == Vop2::v_fmamk_f16 || op == Vop2::v_fmaak_f16;
  }

  DecodeStatus valu32(uint32_t w0) {
    const uint32_t top7 = w0 >> 25;
    bool found = false;
    if (top7 == 0x3F) {
      found = lookup(Format::Vop1, (w0 >> 9) & 0xFFu);
    } else if (top7 == 0x3E) {
      found = lookup(Format::Vopc, (w0 >> 17) & 0xFFu);
    } else {
      found = lookup(Format::Vop2, static_cast<uint16_t>(top7));
    }
    if (!found) [[unlikely]] return DecodeStatus::UnknownOpcode;
    const uint16_t s0 = w0 & 0x1FFu;
    bool handled = false;
    const DecodeStatus st = extension(s0, 1, false, &handled);
    if (st != DecodeStatus::Ok) [[unlikely]] return st;
    bool k64 = false;
    const bool k = k_instruction(&k64);
    if (handled) {
      if (k) [[unlikely]] return DecodeStatus::BadOperand;   // K instructions take no DPP or SDWA
      return finish(1);
    }
    if (!source(s0, true, true, true)) [[unlikely]] return DecodeStatus::BadOperand;
    if (k) {
      // K is the literal; src0 may share it (the same width only).
      const uint8_t want = k64 ? 2 : 1;
      if (literal_ != 0 && literal_ != want) [[unlikely]] return DecodeStatus::BadOperand;
      literal_ = want;
    }
    return finish(1);
  }

  // ------------------------------------------------------------ VOP3, VOP3P, MAI (5.2.3, 5.8, 5.9.2)

  DecodeStatus vop3_sources(uint32_t w1, bool allow_ext) {
    const uint16_t s[3] = {static_cast<uint16_t>(w1 & 0x1FFu), static_cast<uint16_t>((w1 >> 9) & 0x1FFu), static_cast<uint16_t>((w1 >> 18) & 0x1FFu)};
    bool handled = false;
    if (allow_ext) {
      const DecodeStatus st = extension(s[0], 2, true, &handled);
      if (st != DecodeStatus::Ok) [[unlikely]] return st;
    }
    const bool literals = at_least(t_, GfxLevel::Gfx10) && !handled;   // one 32-bit literal from GFX10 on, never with DPP (5.1)
    for (uint32_t i = handled ? 1u : 0u; i < 3; ++i) {
      if (!source(s[i], true, literals, false)) [[unlikely]] return DecodeStatus::BadOperand;
    }
    return DecodeStatus::Ok;
  }

  // A VOP3 opcode: a VOP3-only instruction, or a promoted VOPC/VOP2/VOP1/VINTRP one (found by undoing the promotion and checking that
  // the assembler's promotion gives the same number back).
  bool lookup_vop3(uint16_t opc) {
    if (lookup(Format::Vop3, opc)) return true;
    const Vop3Family family = vop3_family(t_.level);
    struct Candidate {
      Format format;
      uint16_t offset;
    };
    const Candidate candidates[] = {{Format::Vopc, 0},
                                    {Format::Vop2, 0x100},
                                    {Format::Vop1, static_cast<uint16_t>(family == Vop3Family::Gfx8 ? 0x140 : 0x180)},
                                    {Format::Vintrp, static_cast<uint16_t>(family == Vop3Family::Gfx8 ? 0x270 : 0x200)}};
    for (const Candidate& c : candidates) {
      if (opc < c.offset) continue;
      uint32_t index = 0;
      if (!find_opcode(c.format, opcode_column(t_.level), static_cast<uint16_t>(opc - c.offset), &index)) continue;
      if (vop3_promoted_opcode(t_, Vop3Opcode{c.format, static_cast<uint16_t>(index)}) != opc) continue;
      out_->format = c.format;
      out_->index = static_cast<uint16_t>(index);
      out_->opcode = opc;
      out_->name = format_table(c.format).names[index];
      return true;
    }
    return false;
  }

  DecodeStatus vop3(uint32_t w0) {
    out_->vop3 = true;
    const Vop3Family family = vop3_family(t_.level);
    if (t_.level == GfxLevel::Gfx9 && ((w0 >> 23) & 7u) == 7u) return vop3p(w0);   // GFX9 VOP3P shares VOP3's prefix
    const uint16_t opc = family == Vop3Family::Gfx6 ? (w0 >> 17) & 0x1FFu : (w0 >> 16) & 0x3FFu;
    if (!lookup_vop3(opc)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    uint32_t w1 = 0;
    if (!word(1, &w1)) [[unlikely]] return DecodeStatus::Truncated;
    const DecodeStatus st = vop3_sources(w1, at_least(t_, GfxLevel::Gfx11));
    if (st != DecodeStatus::Ok) [[unlikely]] return st;
    return finish(2);
  }

  DecodeStatus cdna_mai(uint16_t opc, uint32_t w1) {
    const uint8_t bit = cdna_bit(t_.cdna);
    out_->format = Format::Vop3p;
    out_->index = opc;
    out_->opcode = opc;
    out_->cdna_matrix = true;
    if (opc == kAccvgprRead || opc == kAccvgprWrite) {
      out_->name = opc == kAccvgprRead ? "v_accvgpr_read_b32" : "v_accvgpr_write_b32";
      if (!source(w1 & 0x1FFu, true, false, false)) [[unlikely]] return DecodeStatus::BadOperand;
      return finish(2);
    }
    if (opc == kMfmaLdScale) {
      // gfx950 VOP3PX: the scale load, then the scaled MFMA in the next two dwords.
      if (t_.cdna != Cdna::Gfx950) [[unlikely]] return DecodeStatus::UnknownOpcode;
      uint32_t w2 = 0, w3 = 0;
      if (!word(2, &w2) || !word(3, &w3)) [[unlikely]] return DecodeStatus::Truncated;
      if ((w2 >> 23) != 0x1A7u) [[unlikely]] return DecodeStatus::BadField;
      const CdnaMatrixRow* row = find_cdna_matrix(static_cast<uint8_t>((w2 >> 16) & 0x7Fu), bit, true);
      if (row == nullptr) [[unlikely]] return DecodeStatus::BadField;
      out_->index = row->opcode;
      out_->opcode = row->opcode;
      out_->name = row->name;
      out_->scaled = true;
      if (!source(w1 & 0x1FFu, true, false, false) || !source((w1 >> 9) & 0x1FFu, true, false, false) ||
          !source(w3 & 0x1FFu, true, false, false) || !source((w3 >> 9) & 0x1FFu, true, false, false) ||
          !source((w3 >> 18) & 0x1FFu, true, false, false)) [[unlikely]] {
        return DecodeStatus::BadOperand;
      }
      return finish(4);
    }
    if (const CdnaMatrixRow* row = find_cdna_matrix(static_cast<uint8_t>(opc), bit, false)) {
      out_->name = row->name;
      if (!source(w1 & 0x1FFu, true, false, false) || !source((w1 >> 9) & 0x1FFu, true, false, false) ||
          !source((w1 >> 18) & 0x1FFu, true, false, false)) [[unlikely]] {
        return DecodeStatus::BadOperand;
      }
      return finish(2);
    }
    if (opc >= kCdnaPackedFirst && opc <= kCdnaPackedLast && t_.cdna != Cdna::Gfx908) {
      out_->name = kCdnaPackedNames[opc - kCdnaPackedFirst];
      const DecodeStatus st = vop3_sources(w1, false);
      if (st != DecodeStatus::Ok) [[unlikely]] return st;
      return finish(2);
    }
    out_->cdna_matrix = false;
    return DecodeStatus::UnknownOpcode;
  }

  DecodeStatus vop3p(uint32_t w0) {
    out_->vop3 = true;
    const bool gfx9 = t_.level == GfxLevel::Gfx9;
    const uint16_t opc = gfx9 ? (w0 >> 16) & 0x7Fu : (w0 >> 16) & 0xFFu;
    uint32_t w1 = 0;
    if (!word(1, &w1)) [[unlikely]] return DecodeStatus::Truncated;
    if (t_.cdna != Cdna::None) {
      const DecodeStatus st = cdna_mai(opc, w1);
      if (st != DecodeStatus::UnknownOpcode) return st;
      *out_ = DecodedInstruction{};   // not a matrix instruction: an ordinary VOP3P one
      out_->vop3 = true;
    }
    if (!lookup(Format::Vop3p, opc)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    const Vop3p op = static_cast<Vop3p>(out_->index);
    if (op == Vop3p::v_wmma_ld_scale_paired_b32 || op == Vop3p::v_wmma_ld_scale16_paired_b64) {
      // GFX12.5 VOP3PX2: the scale load pairs with the scaled WMMA in the next two dwords (5.9.2).
      uint32_t w2 = 0, w3 = 0;
      if (!word(2, &w2) || !word(3, &w3)) [[unlikely]] return DecodeStatus::Truncated;
      if ((w2 >> 24) != 0xCCu) [[unlikely]] return DecodeStatus::BadField;
      // The scaled WMMA shares its opcode with the unscaled one: match the opcode against the two scaled rows of the load's kind.
      const bool scale16 = op == Vop3p::v_wmma_ld_scale16_paired_b64;
      const Vop3p shapes[2] = {scale16 ? Vop3p::v_wmma_scale16_f32_16x16x128_f8f6f4 : Vop3p::v_wmma_scale_f32_16x16x128_f8f6f4,
                               scale16 ? Vop3p::v_wmma_scale16_f32_32x16x128_f4 : Vop3p::v_wmma_scale_f32_32x16x128_f4};
      const uint16_t main_opcode = (w2 >> 16) & 0xFFu;
      const OpcodeColumn column = opcode_column(t_.level);
      bool pairs = false;
      for (const Vop3p shape : shapes) {
        if (opcode_of(shape, column) != main_opcode) continue;
        out_->index = static_cast<uint16_t>(shape);
        out_->opcode = main_opcode;
        out_->name = name_of(shape);
        pairs = true;
        break;
      }
      if (!pairs) [[unlikely]] return DecodeStatus::BadField;
      out_->scaled = true;
      if (!source(w1 & 0x1FFu, true, false, false) || !source((w1 >> 9) & 0x1FFu, true, false, false)) [[unlikely]] return DecodeStatus::BadOperand;
      for (uint32_t shift = 0; shift < 27; shift += 9) {
        if (!source((w3 >> shift) & 0x1FFu, true, false, false)) [[unlikely]] return DecodeStatus::BadOperand;
      }
      return finish(4);
    }
    const DecodeStatus st = vop3_sources(w1, at_least(t_, GfxLevel::Gfx11));
    if (st != DecodeStatus::Ok) [[unlikely]] return st;
    return finish(2);
  }

  // ------------------------------------------------------------ VOPD, VOPD3 (5.2.3, 5.9.4)

  DecodeStatus vopd(uint32_t w0) {
    uint32_t w1 = 0;
    if (!lookup(Format::VopdY, (w0 >> 17) & 0x1Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    const uint16_t y = out_->index;
    if (!lookup(Format::VopdX, (w0 >> 22) & 0xFu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    out_->index_y = y;
    if (!word(1, &w1)) [[unlikely]] return DecodeStatus::Truncated;
    if (!source(w0 & 0x1FFu, true, true, false) || !source(w1 & 0x1FFu, true, true, false)) [[unlikely]] return DecodeStatus::BadOperand;
    const VopdX x = static_cast<VopdX>(out_->index);
    const VopdY yy = static_cast<VopdY>(y);
    if (x == VopdX::v_dual_fmamk_f32 || x == VopdX::v_dual_fmaak_f32 || yy == VopdY::v_dual_fmamk_f32 || yy == VopdY::v_dual_fmaak_f32) literal_ = 1;
    return finish(2);
  }

  DecodeStatus vopd3(uint32_t w0) {
    uint32_t w1 = 0;
    if (!lookup(Format::Vopd3Y, (w0 >> 12) & 0x3Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    const uint16_t y = out_->index;
    if (!lookup(Format::Vopd3X, (w0 >> 18) & 0x3Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    out_->index_y = y;
    if (!word(1, &w1)) [[unlikely]] return DecodeStatus::Truncated;
    // No literal in VOPD3 (5.9.4 gives no field for one).
    if (!source(w0 & 0x1FFu, true, false, false) || !source(w1 & 0x1FFu, true, false, false)) [[unlikely]] return DecodeStatus::BadOperand;
    return finish(3);
  }

  // ------------------------------------------------------------ memory and the rest (5.2.2, 5.2.5-5.2.10)

  DecodeStatus smem(uint32_t w0) {
    switch (smem_family(t_.level)) {
      case SmemFamily::Smrd: {
        if (!lookup(Format::Smem, (w0 >> 22) & 0x1Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
        const bool imm = ((w0 >> 8) & 1u) != 0;
        if (!imm && (w0 & 0xFFu) == kOperandLiteral) {
          if (t_.level != GfxLevel::Gfx7) [[unlikely]] return DecodeStatus::BadOperand;   // the literal offset is GFX7's
          literal_ = 1;
        }
        return finish(1);
      }
      case SmemFamily::Gfx8:
      case SmemFamily::Gfx10:
        if (!lookup(Format::Smem, (w0 >> 18) & 0xFFu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
        return finish(2);
      case SmemFamily::Gfx12:
        if (!lookup(Format::Smem, (w0 >> 13) & 0x3Fu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
        return finish(2);
    }
    return DecodeStatus::UnknownEncoding;
  }

  DecodeStatus simple(Format format, uint16_t opcode, uint32_t dwords) {
    if (!lookup(format, opcode)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    return finish(dwords);
  }

  DecodeStatus ds(uint32_t w0) {
    if (mem_family(t_.level) == MemFamily::Gfx8) {
      const bool acc = ((w0 >> 25) & 1u) != 0;
      const bool memory_acc = t_.cdna == Cdna::Gfx90a || t_.cdna == Cdna::Gfx942 || t_.cdna == Cdna::Gfx950;
      if (acc && !memory_acc) [[unlikely]] return DecodeStatus::BadField;
      return simple(Format::Ds, (w0 >> 17) & 0xFFu, 2);
    }
    return simple(Format::Ds, (w0 >> 18) & 0xFFu, 2);
  }

  DecodeStatus mubuf(uint32_t w0) {
    switch (mem_family(t_.level)) {
      case MemFamily::Gfx6:
      case MemFamily::Gfx8: return simple(Format::Mubuf, (w0 >> 18) & 0x7Fu, 2);
      case MemFamily::Gfx10: return simple(Format::Mubuf, static_cast<uint16_t>(((w0 >> 18) & 0x7Fu) | ((w0 >> 25) & 1u) << 7), 2);
      case MemFamily::Gfx11: return simple(Format::Mubuf, (w0 >> 18) & 0xFFu, 2);
      default: return DecodeStatus::UnknownEncoding;
    }
  }

  DecodeStatus mtbuf(uint32_t w0) {
    switch (mem_family(t_.level)) {
      case MemFamily::Gfx6: return simple(Format::Mtbuf, (w0 >> 16) & 7u, 2);
      case MemFamily::Gfx8:
      case MemFamily::Gfx11: return simple(Format::Mtbuf, (w0 >> 15) & 0xFu, 2);
      case MemFamily::Gfx10: {
        uint32_t w1 = 0;
        if (!word(1, &w1)) [[unlikely]] return DecodeStatus::Truncated;
        return simple(Format::Mtbuf, static_cast<uint16_t>(((w0 >> 16) & 7u) | ((w1 >> 21) & 1u) << 3), 2);
      }
      default: return DecodeStatus::UnknownEncoding;
    }
  }

  DecodeStatus vbuffer(uint32_t w0) {
    const uint16_t opc = (w0 >> 14) & 0xFFu;
    if (lookup(Format::Mtbuf, opc)) return finish(3);   // the typed opcodes have their own numbers (0x80+ / 0xe0+)
    return simple(Format::Mubuf, opc, 3);
  }

  DecodeStatus mimg(uint32_t w0) {
    if (mem_family(t_.level) == MemFamily::Gfx11) {
      out_->nsa_dwords = static_cast<uint8_t>(w0 & 1u);   // at most four extra addresses: one dword
      return simple(Format::Mimg, (w0 >> 18) & 0xFFu, 2);
    }
    if (mem_family(t_.level) == MemFamily::Gfx10) {
      out_->nsa_dwords = static_cast<uint8_t>((w0 >> 1) & 3u);
      if (out_->nsa_dwords == 3 && t_.level == GfxLevel::Gfx10) [[unlikely]] return DecodeStatus::BadField;   // GFX10.1: 5 addresses
    }
    return simple(Format::Mimg, static_cast<uint16_t>(((w0 >> 18) & 0x7Fu) | (w0 & 1u) << 7), 2);
  }

  DecodeStatus gfx12_image(uint32_t w0, bool sample) {
    if (!lookup(Format::Mimg, (w0 >> 14) & 0xFFu)) [[unlikely]] return DecodeStatus::UnknownOpcode;
    const bool is_sample = (flags_of(static_cast<Mimg>(out_->index)) & kOpSample) != 0;
    if (is_sample != sample) [[unlikely]] return DecodeStatus::UnknownOpcode;
    return finish(3);
  }

  DecodeStatus flat_segment(uint32_t seg, uint16_t opc, uint32_t dwords) {
    static constexpr Format kSegments[3] = {Format::Flat, Format::Scratch, Format::Global};
    if (seg > 2) [[unlikely]] return DecodeStatus::BadField;
    return simple(kSegments[seg], opc, dwords);
  }

  DecodeStatus flat(uint32_t w0) {
    const uint16_t opc = (w0 >> 18) & 0x7Fu;
    if (t_.level == GfxLevel::Gfx7 || t_.level == GfxLevel::Gfx8) return simple(Format::Flat, opc, 2);
    if (at_least(t_, GfxLevel::Gfx11)) return flat_segment((w0 >> 16) & 3u, opc, 2);
    return flat_segment((w0 >> 14) & 3u, opc, 2);
  }

  DecodeStatus exp() {
    if (t_.level == GfxLevel::Gfx12_5) [[unlikely]] return DecodeStatus::UnknownEncoding;   // compute only (5.9.1)
    out_->format = Format::Exp;
    out_->index = 0;
    out_->name = kExpNames[0];
    return finish(2);
  }

  DecodeStatus other(uint32_t w0) {
    const uint32_t top6 = w0 >> 26, top8 = w0 >> 24;
    const GfxLevel lv = t_.level;
    const bool gfx67 = lv == GfxLevel::Gfx6 || lv == GfxLevel::Gfx7;
    const bool gfx89 = lv == GfxLevel::Gfx8 || lv == GfxLevel::Gfx9;
    const bool gfx10 = lv == GfxLevel::Gfx10 || lv == GfxLevel::Gfx10_3;
    const bool gfx11 = at_least(t_, GfxLevel::Gfx11) && below(t_, GfxLevel::Gfx12);
    const bool gfx12 = at_least(t_, GfxLevel::Gfx12);
    switch (top6) {
      case 0x30:
        if (gfx67 || gfx89) return smem(w0);
        break;
      case 0x31:
        if (gfx67) return smem(w0);
        if (gfx89) return exp();
        if (gfx12) return vbuffer(w0);
        break;
      case 0x32:
        if (gfx67 || gfx10) return simple(Format::Vintrp, (w0 >> 16) & 3u, 1);
        if (gfx11 || gfx12) return vopd(w0);
        break;
      case 0x33:
        if (gfx67 || gfx89) break;
        if (top8 == 0xCC) return vop3p(w0);
        if (top8 == 0xCD && !gfx10) return simple(Format::Vinterp, (w0 >> 16) & 0x7Fu, 2);
        if (top8 == 0xCE && !gfx10) return simple(Format::Ldsdir, (w0 >> 20) & 3u, 1);
        if (top8 == 0xCF && at_least(t_, GfxLevel::Gfx12_5)) return vopd3(w0);
        break;
      case 0x34:
        if (gfx67 || gfx89) return vop3(w0);
        if (gfx12) return gfx12_image(w0, false);
        break;
      case 0x35:
        if (gfx89) return simple(Format::Vintrp, (w0 >> 16) & 3u, 1);
        if (!gfx67) return vop3(w0);
        break;
      case 0x36: return ds(w0);
      case 0x37:
        if (lv != GfxLevel::Gfx6 && !gfx12) return flat(w0);
        break;
      case 0x38:
        if (!gfx12) return mubuf(w0);
        break;
      case 0x39:
        if (gfx12) return gfx12_image(w0, true);
        break;
      case 0x3A:
        if (!gfx12) return mtbuf(w0);
        break;
      case 0x3B:
        if (gfx12) return flat_segment((w0 >> 24) & 3u, (w0 >> 14) & 0xFFu, 3);
        break;
      case 0x3C:
        if (!gfx12) return mimg(w0);
        break;
      case 0x3D:
        if (gfx10 || gfx11 || gfx12) return smem(w0);
        break;
      case 0x3E:
        if (!gfx89) return exp();
        break;
      default: break;
    }
    return DecodeStatus::UnknownEncoding;
  }
};

}  // namespace

const char* decode_status_name(DecodeStatus status) {
  switch (status) {
    case DecodeStatus::Ok: return "Ok";
    case DecodeStatus::Empty: return "Empty";
    case DecodeStatus::Truncated: return "Truncated";
    case DecodeStatus::UnknownEncoding: return "UnknownEncoding";
    case DecodeStatus::UnknownOpcode: return "UnknownOpcode";
    case DecodeStatus::BadOperand: return "BadOperand";
    case DecodeStatus::BadField: return "BadField";
  }
  return "?";
}

DecodeStatus decode_instruction(const IsaTarget& target, ArrayView<const uint32_t> code, DecodedInstruction* out) {
  *out = DecodedInstruction{};
  uint32_t w0 = 0;
  if (!code.try_get(0, &w0)) [[unlikely]] return DecodeStatus::Empty;
  Decoder decoder(target, code, out);
  return decoder.run(w0);
}

CodeCheck validate_code(const IsaTarget& target, ArrayView<const uint32_t> code) {
  CodeCheck check;
  if (code.empty()) [[unlikely]] {
    check.status = DecodeStatus::Empty;
    return check;
  }
  uint64_t at = 0;
  while (at < code.size()) {
    DecodedInstruction d;
    const DecodeStatus st = decode_instruction(target, code.subview(at), &d);
    if (st != DecodeStatus::Ok) [[unlikely]] {
      check.status = st;
      check.error_at = static_cast<uint32_t>(at);
      return check;
    }
    at += d.dwords;   // at least 1, and never past the end (decode_instruction checked the length)
    ++check.instructions;
  }
  return check;
}

}  // namespace hardware::amd_isa
