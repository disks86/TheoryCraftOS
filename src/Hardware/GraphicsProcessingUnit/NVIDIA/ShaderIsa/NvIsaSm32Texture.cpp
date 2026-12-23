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

// The SM 3.2 - 3.7 texture instructions (NAK tables Tex, Tld, Tld4, Tmml, Txd and Txq of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md), in
// their bound (13-bit index) and bindless (handle in the source registers) forms. The bindless opcodes are checked against the GK110
// codegen TEX / TXQ tables, which have the same values.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Writer.hpp"

namespace hardware::nv_isa {

using sm32_writer::Writer;
using sm32_writer::kDst;
using sm32_writer::kSrc0;
using sm32_writer::kSrc1;

namespace {

constexpr const char* kA = "always";
constexpr const char* kB = "tex is Bound(idx)";
constexpr const char* kL = "tex is Bindless";

constexpr const char* kDim = "set_tex_dim (SM32Encoder)";
static_assert(sm32_value(kDim, kA, "dim", "_1D") == uint32_t(Sm50TexDim::D1) && sm32_value(kDim, kA, "dim", "Array1D") == uint32_t(Sm50TexDim::Array1D) &&
              sm32_value(kDim, kA, "dim", "_2D") == uint32_t(Sm50TexDim::D2) && sm32_value(kDim, kA, "dim", "Array2D") == uint32_t(Sm50TexDim::Array2D) &&
              sm32_value(kDim, kA, "dim", "_3D") == uint32_t(Sm50TexDim::D3) && sm32_value(kDim, kA, "dim", "Cube") == uint32_t(Sm50TexDim::Cube) &&
              sm32_value(kDim, kA, "dim", "ArrayCube") == uint32_t(Sm50TexDim::ArrayCube));
constexpr const char* kLod = "set_tex_lod_mode (SM32Encoder)";
static_assert(sm32_value(kLod, kA, "lod_mode", "Auto") == uint32_t(Sm50LodMode::Auto) && sm32_value(kLod, kA, "lod_mode", "Zero") == uint32_t(Sm50LodMode::Zero) &&
              sm32_value(kLod, kA, "lod_mode", "Bias") == uint32_t(Sm50LodMode::Bias) && sm32_value(kLod, kA, "lod_mode", "Lod") == uint32_t(Sm50LodMode::Lod));
// The bindless opcodes are codegen's indirect ones (word 1 = 0x7d800000 ...).
static_assert(sm32_opcode("Tex", kL) == sm32_codegen_opcode("TEX", "if ind; op is default") &&
              sm32_opcode("Tld", kL) == sm32_codegen_opcode("TEX", "if ind; op is OP_TXF") &&
              sm32_opcode("Tld4", kL) == sm32_codegen_opcode("TEX", "if ind; op is OP_TXG") &&
              sm32_opcode("Tmml", kL) == sm32_codegen_opcode("TEX", "if ind; op is OP_TXLQ") &&
              sm32_opcode("Txd", kL) == sm32_codegen_opcode("TEX", "if ind; op is OP_TXD"));
// The bound TEX and TLD4 opcodes agree with codegen (both put the index at 59:47); the bound TLD, TMML and TXD forms are codegen's (below).
static_assert(sm32_opcode("Tex", kB) == sm32_codegen_opcode("TEX", "otherwise; op is default") &&
              sm32_opcode("Tld4", kB) == sm32_codegen_opcode("TEX", "otherwise; op is OP_TXG"));

// The registers a channel mask writes (the number of its set bits).
constexpr uint8_t kMaskRegisters[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
constexpr uint32_t kTexIndexLimit = 1u << 13;

bool dim_ok(Sm50TexDim dim) {
  const uint32_t d = static_cast<uint32_t>(dim);
  return d <= 7 && d != 5;
}
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// The fields every table shares at the same place: dst0 9:2, src0 17:10, nodep 31, 0x2 at 33:32, the channel mask 37:34; the sampling
// tables also src1 30:23 and the dimension 40:38.
consteval bool shared_layout(const char* instruction, bool sampling) {
  bool ok = sm32_field(instruction, kA, "dst0").lo == kDst && sm32_field(instruction, kA, "nodep").lo == 31 &&
            sm32_field(instruction, kA, "0x2").lo == 32 && sm32_literal(instruction, kA, "33:32") == 2 &&
            sm32_field(instruction, kA, "channel_mask").lo == 34 && sm32_field(instruction, kA, "channel_mask").width == 4;
  if (sampling) {
    ok = ok && sm32_field(instruction, kA, "src0").lo == kSrc0 && sm32_field(instruction, kA, "src1").lo == kSrc1 &&
         sm32_field(instruction, kA, "set_tex_dim").lo == 38 && sm32_field(instruction, kA, "set_tex_dim").width == 3;
  } else {
    ok = ok && sm32_field(instruction, kA, "src").lo == kSrc0;
  }
  return ok;
}
static_assert(shared_layout("Tex", true) && shared_layout("Tld", true) && shared_layout("Tld4", true) && shared_layout("Tmml", true) &&
              shared_layout("Txd", true) && shared_layout("Txq", false));

void common(Writer& w, const Sm70Dst& dst, const Sm70Src& src0, uint8_t mask, bool nodep) {
  if (mask == 0 || mask > 0xf) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (!is_reg(src0)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.dst_vec(kDst, dst, kMaskRegisters[mask]);
  w.gpr(kSrc0, src0);
  w.at(31, 1, nodep ? 1 : 0);
  w.at(32, 2, 2);
  w.at(34, 4, mask);
}
void sample_common(Writer& w, const Sm70Dst& dst, const Sm70Src& src0, const Sm70Src& src1, Sm50TexDim dim, uint8_t mask, bool nodep) {
  if (!dim_ok(dim)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (!is_reg(src1)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  common(w, dst, src0, mask, nodep);
  w.gpr(kSrc1, src1);
  w.at(38, 3, static_cast<uint32_t>(dim));
}

// The opcode and form selector of the bound or bindless form, and the bound index (NAK's rows).
template <const char* kName>
void texture_ref(Writer& w, const Sm50TexRef& tex) {
  if (tex.bindless) {
    w.opcode(sm32_opcode(kName, kL), sm32_form_selector(kName, kL));
    return;
  }
  if (tex.index >= kTexIndexLimit) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.opcode(sm32_opcode(kName, kB), sm32_form_selector(kName, kB));
  w.field(sm32_field(kName, kB, "idx"), tex.index);
}

// The bound forms of TLD, TMML and TXD are codegen's (GK110 TEX table, "otherwise; op is OP_TXF / OP_TXLQ / OP_TXD"): the word-1 opcode,
// the form selector of word 0 and the index ("tex.r") position. NAK's rows put the index at 59:47, which for TMML (0x768) and TXD (0x760)
// would overwrite opcode bits 55-58; codegen, which Gallium uses on Kepler with the handle's constant-buffer word as the index, puts it at
// 41 (TMML, TXD) and 45 (TLD). The index keeps the 13 bits of the other bound forms.
struct CodegenBound {
  uint32_t opcode, form;
  BitRange index;
};
consteval CodegenBound codegen_bound(const char* condition) {
  const Sm70Row& word0 = sm32_codegen_row("TEX", condition, "31:0");
  CodegenBound b{sm32_codegen_opcode("TEX", condition), static_cast<uint32_t>(sm32_detail::hex_after(word0.field) & 3), BitRange{}};
  uint32_t matches = 0;
  for (const Sm70Row& row : kSm32CodegenRows) {
    if (sm70_detail::equal(row.instruction, "TEX") && sm70_detail::equal(row.condition, condition) && sm70_detail::equal(row.field, "tex.r")) {
      b.index = BitRange{static_cast<uint8_t>(sm70_detail::number_at(row.bits)), 13};
      ++matches;
    }
  }
  if (matches != 1) sm70_detail::lookup_failed();
  return b;
}
constexpr CodegenBound kTldBound = codegen_bound("otherwise; op is OP_TXF");
constexpr CodegenBound kTmmlBound = codegen_bound("otherwise; op is OP_TXLQ");
constexpr CodegenBound kTxdBound = codegen_bound("otherwise; op is OP_TXD");
// Same opcodes as NAK's bound rows; TLD's form selector too; the index clear of the opcode's set bits.
static_assert(kTldBound.opcode == sm32_opcode("Tld", kB) && kTmmlBound.opcode == sm32_opcode("Tmml", kB) && kTxdBound.opcode == sm32_opcode("Txd", kB) &&
              kTldBound.form == sm32_form_selector("Tld", kB) && kTmmlBound.form == 2 && kTxdBound.form == 2);
static_assert(kTldBound.index.lo == 45 && kTmmlBound.index.lo == 41 && kTxdBound.index.lo == 41);
consteval bool clear_of_opcode(const CodegenBound& b) {
  const uint64_t opcode_bits = uint64_t{b.opcode} << 52;
  const uint64_t index_bits = ((uint64_t{1} << b.index.width) - 1) << b.index.lo;
  return (opcode_bits & index_bits) == 0 && b.index.lo + b.index.width <= 64;
}
static_assert(clear_of_opcode(kTldBound) && clear_of_opcode(kTmmlBound) && clear_of_opcode(kTxdBound));
static_assert(sm32_field("Txd", kA, "offset_mode == AddOffI").lo >= kTxdBound.index.lo + kTxdBound.index.width &&
              sm32_field("Tld", kA, "lod_mode == Lod").lo < kTldBound.index.lo);

void codegen_ref(Writer& w, const Sm50TexRef& tex, const CodegenBound& bound, uint32_t bindless_opcode, uint32_t bindless_form) {
  if (tex.bindless) {
    w.opcode(bindless_opcode, bindless_form);
    return;
  }
  if (tex.index >= kTexIndexLimit) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.opcode(bound.opcode, bound.form);
  w.field(bound.index, tex.index);
}

constexpr char kTex[] = "Tex";
constexpr char kTld4[] = "Tld4";
constexpr char kTxq[] = "Txq";
static_assert(sm32_field("Tex", kB, "idx").lo == 47 && sm32_field("Tex", kB, "idx").width == 13 && sm32_field("Txq", kB, "idx").lo == 41 &&
              sm32_field("Txq", kB, "idx").width == 13);

}  // namespace

Sm32Status Sm32Encoder::encode(const Sm32Tex& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.lod) <= 3 && static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);   // per-pixel offsets are TLD4's
  texture_ref<kTex>(w, op.tex);
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm32_field("Tex", kA, "set_tex_ndv"), op.non_divergent);
  w.flag(sm32_field("Tex", kA, "z_cmpr"), op.z_cmpr);
  w.flag(sm32_field("Tex", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  w.field(sm32_field("Tex", kA, "set_tex_lod_mode"), static_cast<uint32_t>(op.lod));
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Tld& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  // TLD fetches level zero or a given level only (bit 44), and takes immediate offsets only.
  if (op.lod != Sm50LodMode::Zero && op.lod != Sm50LodMode::Lod) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  codegen_ref(w, op.tex, kTldBound, sm32_opcode("Tld", kL), sm32_form_selector("Tld", kL));
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm32_field("Tld", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  w.flag(sm32_field("Tld", kA, "false"), false);
  w.flag(sm32_field("Tld", kA, "is_ms"), op.multisample);
  w.flag(sm32_field("Tld", kA, "lod_mode == Lod"), op.lod == Sm50LodMode::Lod);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Tld4& op, InstructionBits* out) const {
  static_assert(sm32_value("Tld4", kA, "offset_mode", "unused") == uint32_t(Sm50TexOffset::None) &&
                sm32_value("Tld4", kA, "offset_mode", "AddOffI") == uint32_t(Sm50TexOffset::AddOffI) &&
                sm32_value("Tld4", kA, "offset_mode", "PerPx") == uint32_t(Sm50TexOffset::PerPx));
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2 && op.component <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  texture_ref<kTld4>(w, op.tex);
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm32_field("Tld4", kA, "z_cmpr"), op.z_cmpr);
  w.field(sm32_field("Tld4", kA, "offset_mode"), static_cast<uint32_t>(op.offset));
  w.field(sm32_field("Tld4", kA, "comp"), op.component);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Tmml& op, InstructionBits* out) const {
  constexpr BitRange kNdv = sm32_field("Tmml", kA, "set_tex_ndv");
  static_assert(kNdv.lo == kTmmlBound.index.lo);   // the bound form's index starts at the NDV bit
  Writer w(generation_, op.guard);
  // The bound form has its index where the bindless form has NDV: a bound TMML cannot be non-divergent.
  if (!op.tex.bindless && op.non_divergent) [[unlikely]] w.fail(Sm70Status::BadModifier);
  codegen_ref(w, op.tex, kTmmlBound, sm32_opcode("Tmml", kL), sm32_form_selector("Tmml", kL));
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  if (op.tex.bindless) w.flag(kNdv, op.non_divergent);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Txd& op, InstructionBits* out) const {
  static_assert(sm32_codegen_set_mask("TEX", "if tex.useOffsets == 1; op is OP_TXD", "54") == uint64_t{1} << sm32_field("Txd", kA, "offset_mode == AddOffI").lo);
  Writer w(generation_, op.guard);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  codegen_ref(w, op.tex, kTxdBound, sm32_opcode("Txd", kL), sm32_form_selector("Txd", kL));
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm32_field("Txd", kA, "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  return w.finish(out);
}

Sm32Status Sm32Encoder::encode(const Sm32Txq& op, InstructionBits* out) const {
  static_assert(sm32_value("Txq", kA, "query", "Dimension") == uint32_t(Sm50TexQuery::Dimension) &&
                sm32_value("Txq", kA, "query", "TextureType") == uint32_t(Sm50TexQuery::TextureType) &&
                sm32_value("Txq", kA, "query", "SamplerPos") == uint32_t(Sm50TexQuery::SamplerPos));
  // codegen's indirect TXQ is the bound one with bit 59 set: the two NAK opcodes differ in exactly that bit.
  static_assert(sm32_codegen_set_mask("TXQ", "if tex.rIndirectSrc >= 0", "59") == (uint64_t{sm32_opcode("Txq", kL) ^ sm32_opcode("Txq", kB)} << 52));
  Writer w(generation_, op.guard);
  const uint32_t query = static_cast<uint32_t>(op.query);
  if (!w.require(query == 1 || query == 2 || query == 5, Sm70Status::OutOfRange)) return w.finish(out);
  texture_ref<kTxq>(w, op.tex);
  common(w, op.dst, op.src, op.channel_mask, op.nodep);
  w.field(sm32_field("Txq", kA, "query"), query);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
