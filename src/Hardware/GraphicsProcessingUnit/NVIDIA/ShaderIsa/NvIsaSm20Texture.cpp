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

// The SM 2.x / 3.0 texture instructions (NAK tables Tex, Tld, Tld4, Tmml, Txd and Txq of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md), in
// their bound (8-bit index) and bindless (index 0xff, bit 50) forms. The opcodes, the level-of-detail values and the query values are
// checked against the NVC0 codegen TEX and TXQ tables, which have the same values.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Writer.hpp"

namespace hardware::nv_isa {

using sm20_writer::Writer;
using sm20_writer::kDst;
using sm20_writer::kSrc0;
using sm20_writer::kSrc1;

namespace {

constexpr const char* kA = "always";
constexpr const char* kB = "tex is Bound(idx)";
constexpr const char* kL = "tex is Bindless";

constexpr const char* kDim = "set_tex_dim (SM20Encoder)";
static_assert(sm20_value(kDim, kA, "dim", "_1D") == uint32_t(Sm50TexDim::D1) && sm20_value(kDim, kA, "dim", "Array1D") == uint32_t(Sm50TexDim::Array1D) &&
              sm20_value(kDim, kA, "dim", "_2D") == uint32_t(Sm50TexDim::D2) && sm20_value(kDim, kA, "dim", "Array2D") == uint32_t(Sm50TexDim::Array2D) &&
              sm20_value(kDim, kA, "dim", "_3D") == uint32_t(Sm50TexDim::D3) && sm20_value(kDim, kA, "dim", "Cube") == uint32_t(Sm50TexDim::Cube) &&
              sm20_value(kDim, kA, "dim", "ArrayCube") == uint32_t(Sm50TexDim::ArrayCube));
constexpr const char* kLod = "set_tex_lod_mode (SM20Encoder)";
static_assert(sm20_value(kLod, kA, "lod_mode", "Auto") == uint32_t(Sm50LodMode::Auto) && sm20_value(kLod, kA, "lod_mode", "Zero") == uint32_t(Sm50LodMode::Zero) &&
              sm20_value(kLod, kA, "lod_mode", "Bias") == uint32_t(Sm50LodMode::Bias) && sm20_value(kLod, kA, "lod_mode", "Lod") == uint32_t(Sm50LodMode::Lod));
// codegen's TEX words: the opcodes of TEX, TLD (TXF), TLD4 (TXG), TMML (TXLQ) and TXD, and TXB / TXL as TEX with the level-of-detail
// mode Bias (2) / Lod (3) at 58:57.
static_assert(sm20_codegen_opcode("TEX", "op is OP_TEX", "63:32") == sm20_opcode("Tex", kA) &&
              sm20_codegen_opcode("TEX", "op is OP_TXF", "63:32") == sm20_opcode("Tld", kA) &&
              sm20_codegen_opcode("TEX", "op is OP_TXG", "63:32") == sm20_opcode("Tld4", kA) &&
              sm20_codegen_opcode("TEX", "op is OP_TXLQ", "63:32") == sm20_opcode("Tmml", kA) &&
              sm20_codegen_opcode("TEX", "op is OP_TXD", "63:32") == sm20_opcode("Txd", kA) &&
              sm20_codegen_opcode("TXQ", kA, "63:32") == sm20_opcode("Txq", kA));
static_assert(((sm20_codegen_word("TEX", "op is OP_TXB", "63:32") >> 25) & 3) == uint32_t(Sm50LodMode::Bias) &&
              ((sm20_codegen_word("TEX", "op is OP_TXL", "63:32") >> 25) & 3) == uint32_t(Sm50LodMode::Lod) &&
              ((sm20_codegen_word("TEX", "op is OP_TXB", "63:32") >> 26) & ~1u) == sm20_opcode("Tex", kA));

// The registers a channel mask writes (the number of its set bits).
constexpr uint8_t kMaskRegisters[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};

bool dim_ok(Sm50TexDim dim) {
  const uint32_t d = static_cast<uint32_t>(dim);
  return d <= 7 && d != 5;
}
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// The fields every table shares at the same place: the unit Tex, 0x2 at 8:7, nodep 9, dst0 19:14, src0 25:20, the channel mask 49:46,
// the bound index 39:32 with bit 50 clear (bindless: 0xff, bit 50 set); the sampling tables also src1 31:26 and the dimension 53:51.
consteval bool shared_layout(const char* instruction, bool sampling) {
  bool ok = sm20_unit(instruction, kA) == Sm20Unit::Tex && sm20_field(instruction, kA, "dst0").lo == kDst &&
            sm20_field(instruction, kA, "nodep").lo == 9 && sm20_field(instruction, kA, "0x2").lo == 7 &&
            sm20_literal(instruction, kA, "8:7") == 2 && sm20_field(instruction, kA, "set_tex_channel_mask").lo == 46 &&
            sm20_field(instruction, kA, "set_tex_channel_mask").width == 4 && sm20_field(instruction, kB, "idx").lo == 32 &&
            sm20_field(instruction, kB, "idx").width == 8 && sm20_field(instruction, kB, "false").lo == 50 &&
            sm20_field(instruction, kL, "0xff").lo == 32 && sm20_literal(instruction, kL, "39:32") == 0xff &&
            sm20_field(instruction, kL, "true").lo == 50;
  if (sampling) {
    ok = ok && sm20_field(instruction, kA, "src0").lo == kSrc0 && sm20_field(instruction, kA, "src1").lo == kSrc1 &&
         sm20_field(instruction, kA, "set_tex_dim").lo == 51 && sm20_field(instruction, kA, "set_tex_dim").width == 3;
  } else {
    ok = ok && sm20_field(instruction, kA, "src").lo == kSrc0;
  }
  return ok;
}
static_assert(shared_layout("Tex", true) && shared_layout("Tld", true) && shared_layout("Tld4", true) && shared_layout("Tmml", true) &&
              shared_layout("Txd", true) && shared_layout("Txq", false));
// codegen's TEX writes the texture at 32 (word 1 |= tex.r) and the sampler at 40 (tex.s), which NAK leaves 0: one texture-sampler pair.
static_assert(sm20_codegen_row("TEX", "if tex.rIndirectSrc >= 0 || tex.sIndirectSrc >= 0", "50").lo == 50);

constexpr uint32_t kBoundLimit = 0xff;   // 0xff is the bindless marker

// The opcode, the texture (bound index or bindless marker) and the shared fields.
template <const char* kName>
void common(Writer& w, const Sm50TexRef& tex, const Sm70Dst& dst, const Sm70Src& src0, uint8_t mask, bool nodep) {
  if (mask == 0 || mask > 0xf) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (!is_reg(src0)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if (!tex.bindless && tex.index >= kBoundLimit) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.opcode(sm20_unit(kName, kA), sm20_opcode(kName, kA));
  if (tex.bindless) {
    w.field(sm20_field(kName, kL, "0xff"), sm20_literal(kName, kL, "39:32"));
    w.flag(sm20_field(kName, kL, "true"), true);
  } else {
    w.field(sm20_field(kName, kB, "idx"), tex.index);
    w.flag(sm20_field(kName, kB, "false"), false);
  }
  w.field(sm20_field(kName, kA, "0x2"), sm20_literal(kName, kA, "8:7"));
  w.flag(sm20_field(kName, kA, "nodep"), nodep);
  w.dst_vec(kDst, dst, kMaskRegisters[mask]);
  w.gpr(kSrc0, src0);
  w.field(sm20_field(kName, kA, "set_tex_channel_mask"), mask);
}
template <const char* kName>
void sample_common(Writer& w, const Sm50TexRef& tex, const Sm70Dst& dst, const Sm70Src& src0, const Sm70Src& src1, Sm50TexDim dim, uint8_t mask,
                   bool nodep) {
  if (!dim_ok(dim)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (!is_reg(src1)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  common<kName>(w, tex, dst, src0, mask, nodep);
  w.gpr(kSrc1, src1);
  w.field(sm20_field(kName, kA, "set_tex_dim"), static_cast<uint32_t>(dim));
}

constexpr char kTex[] = "Tex";
constexpr char kTld[] = "Tld";
constexpr char kTld4[] = "Tld4";
constexpr char kTmml[] = "Tmml";
constexpr char kTxd[] = "Txd";
constexpr char kTxq[] = "Txq";

}  // namespace

Sm20Status Sm20Encoder::encode(const Sm20Tex& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.lod) <= 3 && static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);   // per-pixel offsets are TLD4's
  sample_common<kTex>(w, op.tex, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm20_field("Tex", kA, "set_tex_ndv"), op.non_divergent);
  w.flag(sm20_field("Tex", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  w.flag(sm20_field("Tex", kA, "z_cmpr"), op.z_cmpr);
  // 58:57 overlaps the opcode's lowest bit (0 in 0x20): written after it, as NAK does.
  w.field(sm20_field("Tex", kA, "set_tex_lod_mode"), static_cast<uint32_t>(op.lod));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Tld& op, InstructionBits* out) const {
  static_assert(sm20_value("Tld", kA, "lod_mode", "Zero") == 0 && sm20_value("Tld", kA, "lod_mode", "Lod") == 1); 
  Writer w(generation_, op.guard);
  // TLD fetches level zero or a given level only (bit 57), and takes immediate offsets only.
  if (op.lod != Sm50LodMode::Zero && op.lod != Sm50LodMode::Lod) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  sample_common<kTld>(w, op.tex, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm20_field("Tld", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  w.flag(sm20_field("Tld", kA, "is_ms"), op.multisample);
  w.flag(sm20_field("Tld", kA, "false"), false);
  w.field(sm20_field("Tld", kA, "lod_mode"), op.lod == Sm50LodMode::Lod ? sm20_value("Tld", kA, "lod_mode", "Lod") : sm20_value("Tld", kA, "lod_mode", "Zero"));
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Tld4& op, InstructionBits* out) const {
  static_assert(sm20_value("Tld4", kA, "offset_mode", "unused") == uint32_t(Sm50TexOffset::None) &&
                sm20_value("Tld4", kA, "offset_mode", "AddOffI") == uint32_t(Sm50TexOffset::AddOffI) &&
                sm20_value("Tld4", kA, "offset_mode", "PerPx") == uint32_t(Sm50TexOffset::PerPx));
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2 && op.component <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  sample_common<kTld4>(w, op.tex, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.field(sm20_field("Tld4", kA, "comp"), op.component);
  w.flag(sm20_field("Tld4", kA, "false"), false);
  w.field(sm20_field("Tld4", kA, "offset_mode"), static_cast<uint32_t>(op.offset));
  w.flag(sm20_field("Tld4", kA, "z_cmpr"), op.z_cmpr);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Tmml& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  sample_common<kTmml>(w, op.tex, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm20_field("Tmml", kA, "set_tex_ndv"), op.non_divergent);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Txd& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  sample_common<kTxd>(w, op.tex, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm20_field("Txd", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  return w.finish(out);
}

Sm20Status Sm20Encoder::encode(const Sm20Txq& op, InstructionBits* out) const {
  // The query values differ from SM 5.x's (Sm50TexQuery 1, 2, 5): NAK's SM20 rows and codegen's TXQ (0, 1, 2 << 22) agree.
  constexpr uint32_t kDims = sm20_value("Txq", kA, "query", "Dimension");
  constexpr uint32_t kType = sm20_value("Txq", kA, "query", "TextureType");
  constexpr uint32_t kSamplePos = sm20_value("Txq", kA, "query", "SamplerPos");
  static_assert(kDims == 0 && kType == 1 && kSamplePos == 2 &&
                sm20_codegen_row("TXQ", "tex.query is TXQ_TYPE", "54").lo == sm20_field("Txq", kA, "query").lo &&
                sm20_codegen_row("TXQ", "tex.query is TXQ_SAMPLE_POSITION", "55").lo == sm20_field("Txq", kA, "query").lo + 1);
  Writer w(generation_, op.guard);
  uint32_t query = 0;
  switch (op.query) {
    case Sm50TexQuery::Dimension: query = kDims; break;
    case Sm50TexQuery::TextureType: query = kType; break;
    case Sm50TexQuery::SamplerPos: query = kSamplePos; break;
    default:
      w.fail(Sm70Status::OutOfRange);
      return w.finish(out);
  }
  common<kTxq>(w, op.tex, op.dst, op.src, op.channel_mask, op.nodep);
  w.gpr(sm20_field("Txq", kA, "0: GPR").lo, Sm70Src::zero());
  w.field(sm20_field("Txq", kA, "query"), query);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
