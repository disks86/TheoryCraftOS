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

// The SM 7.0+ texture, surface, ray-tracing and matrix instructions (NAK tables Tex, Tld, Tld4, Tmml, Txd, Txq, SuLd, SuSt, SuAtom, TtuOpen,
// TtuSt, TtuLd, TtuGo, TtuMacroFuse, Hmma, Imma, Ldsm and Movm of docs/Hardware/Nvidia/ShaderIsa.Sm70Volta.md, and their helper tables). Every
// opcode, field position and enumeration value comes from the generated rows; the enumerations of the header are checked against the text.
//
// Where the tables leave a constraint open the unit follows NAK (status file, Open gaps): the matrix instructions, LDSM and MOVM need SM 7.5;
// IMMA shapes other than M8N8K16 and the HMMA M16N8K4 shape need SM 8.0; IMMA element widths per shape; formatted surface accesses take the
// channel masks R, RG and RGBA only. The constant-buffer texture forms are refused from SM 10.0, where the table's own SM 10.0 fields (the
// uniform register at 40, the offset mode at 57:56) overlap their 19-bit handle reference at 58:40.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Writer.hpp"

namespace hardware::nv_isa {

using namespace sm70_writer;

namespace {

constexpr const char* kTexDim = "set_tex_dim (SM70Encoder)";
static_assert(sm70_value(kTexDim, "always", "dim", "_1D") == static_cast<uint32_t>(Sm70TexDim::D1));
static_assert(sm70_value(kTexDim, "always", "dim", "_2D") == static_cast<uint32_t>(Sm70TexDim::D2));
static_assert(sm70_value(kTexDim, "always", "dim", "_3D") == static_cast<uint32_t>(Sm70TexDim::D3));
static_assert(sm70_value(kTexDim, "always", "dim", "Cube") == static_cast<uint32_t>(Sm70TexDim::Cube));
static_assert(sm70_value(kTexDim, "always", "dim", "Array1D") == static_cast<uint32_t>(Sm70TexDim::Array1D));
static_assert(sm70_value(kTexDim, "always", "dim", "Array2D") == static_cast<uint32_t>(Sm70TexDim::Array2D));
static_assert(sm70_value(kTexDim, "always", "dim", "ArrayCube") == static_cast<uint32_t>(Sm70TexDim::ArrayCube));

constexpr const char* kLodMode = "set_tex_lod_mode (SM70Encoder)";
static_assert(sm70_value(kLodMode, "always", "lod_mode", "Auto") == static_cast<uint32_t>(Sm70LodMode::Auto));
static_assert(sm70_value(kLodMode, "always", "lod_mode", "Zero") == static_cast<uint32_t>(Sm70LodMode::Zero));
static_assert(sm70_value(kLodMode, "always", "lod_mode", "Bias") == static_cast<uint32_t>(Sm70LodMode::Bias));
static_assert(sm70_value(kLodMode, "always", "lod_mode", "Lod") == static_cast<uint32_t>(Sm70LodMode::Lod));
static_assert(sm70_value(kLodMode, "always", "lod_mode", "Clamp") == static_cast<uint32_t>(Sm70LodMode::Clamp));
static_assert(sm70_value(kLodMode, "always", "lod_mode", "BiasClamp") == static_cast<uint32_t>(Sm70LodMode::BiasClamp));
// The SM 10.0 split form uses the same values.
static_assert(sm70_value("set_tex_lod_mode2 (SM70Encoder)", "always", "value split", "BiasClamp") == static_cast<uint32_t>(Sm70LodMode::BiasClamp));
static_assert(sm70_value("Tex", "if e.sm >= 100", "lod_mode split", "Clamp") == static_cast<uint32_t>(Sm70LodMode::Clamp));

constexpr const char* kDeriv = "set_tex_deriv_mode (SM70Encoder)";
static_assert(sm70_value(kDeriv, "always", "deriv_mode", "Auto") == static_cast<uint32_t>(Sm70DerivMode::Auto));
static_assert(sm70_value(kDeriv, "always", "deriv_mode", "NonDivergent") == static_cast<uint32_t>(Sm70DerivMode::NonDivergent));
// ForceDivergent and DerivXY are written as "{ assert!(sm >= 100 && sm < 110); 2 }" and "{ assert!(sm >= 120); 3 }" in the row: the values
// 2 and 3 and their shader models are taken from that text by hand.
static_assert(static_cast<uint32_t>(Sm70DerivMode::ForceDivergent) == 2 && static_cast<uint32_t>(Sm70DerivMode::DerivXY) == 3);

static_assert(sm70_value("Tld4", "always", "offset_mode", "unused") == static_cast<uint32_t>(Sm70TexOffset::None));
static_assert(sm70_value("Tld4", "always", "offset_mode", "AddOffI") == static_cast<uint32_t>(Sm70TexOffset::AddOffI));
static_assert(sm70_value("Tld4", "always", "offset_mode", "PerPx") == static_cast<uint32_t>(Sm70TexOffset::PerPx));
static_assert(sm70_value("Tex", "if e.sm >= 100", "offset_mode", "AddOffI") == static_cast<uint32_t>(Sm70TexOffset::AddOffI));
static_assert(sm70_value("Txq", "always", "query", "Dimension") == static_cast<uint32_t>(Sm70TexQuery::Dimension));
static_assert(sm70_value("Txq", "always", "query", "TextureType") == static_cast<uint32_t>(Sm70TexQuery::TextureType));
static_assert(sm70_value("Txq", "always", "query", "SamplerPos") == static_cast<uint32_t>(Sm70TexQuery::SamplerPos));

constexpr const char* kImageDim = "set_image_dim (SM70Encoder)";
static_assert(sm70_value(kImageDim, "always", "dim", "_1D") == static_cast<uint32_t>(Sm70ImageDim::D1));
static_assert(sm70_value(kImageDim, "always", "dim", "_1DBuffer") == static_cast<uint32_t>(Sm70ImageDim::D1Buffer));
static_assert(sm70_value(kImageDim, "always", "dim", "_1DArray") == static_cast<uint32_t>(Sm70ImageDim::D1Array));
static_assert(sm70_value(kImageDim, "always", "dim", "_2D") == static_cast<uint32_t>(Sm70ImageDim::D2));
static_assert(sm70_value(kImageDim, "always", "dim", "_2DArray") == static_cast<uint32_t>(Sm70ImageDim::D2Array));
static_assert(sm70_value(kImageDim, "always", "dim", "_3D") == static_cast<uint32_t>(Sm70ImageDim::D3));

// set_tex_cb_ref: inside the instruction's 19-bit field, the handle's byte offset / 4 in 13:0 and the constant buffer in 18:14.
constexpr BitRange kCbRefOffset = sm70_field("set_tex_cb_ref (SM70Encoder)", "always", "constant-buffer byte offset");
constexpr BitRange kCbRefIndex = sm70_field("set_tex_cb_ref (SM70Encoder)", "always", "constant-buffer index");
static_assert(kCbRefOffset.lo == 0 && kCbRefIndex.lo == kCbRefOffset.width && kCbRefOffset.width + kCbRefIndex.width == 19);

bool valid_dim(Sm70TexDim dim) {
  const uint32_t value = static_cast<uint32_t>(dim);
  return value <= 7 && value != 6;
}

// The fields every texture instruction shares, looked up per instruction (the tables are separate and must agree with what the code assumes).
struct TexLayout {
  uint32_t opcode_cbuf, opcode_bindless, opcode_bindless_sm100;   // 0: the form does not exist
  BitRange cb_ref, bindless_bit, bindless_bit_sm100;
  BitRange dst0, dst1, src0, src1, fault;   // fault width 0: none
  BitRange dim, channel_mask;
  uint32_t uniform_handle, uniform_offset;  // SM 10.0+ uniform register fields (0: none)
};

// Writes the handle reference, the destinations, the sources, the dimension and the channel mask, and the SM 10.0+ zero uniform registers.
void tex_common(Writer& w, const Generation& g, const TexLayout& l, const Sm70TexRef& tex, const Sm70Dst& dst0, const Sm70Dst& dst1,
                uint8_t fault, const Sm70Src& src0, const Sm70Src* src1, Sm70TexDim dim, uint8_t channel_mask) {
  const bool sm100 = g.sm >= 100;
  if (!tex.bindless) {
    if (sm100) [[unlikely]] return w.fail(Sm70Status::WrongGeneration);
    if ((tex.cb_offset & 3) != 0 || tex.cb_index >= (1u << kCbRefIndex.width)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
    w.opcode(l.opcode_cbuf);
    w.at(l.cb_ref.lo + kCbRefOffset.lo, kCbRefOffset.width, tex.cb_offset / 4u);
    w.at(l.cb_ref.lo + kCbRefIndex.lo, kCbRefIndex.width, tex.cb_index);
  } else if (sm100 && l.opcode_bindless_sm100 != 0) {
    w.opcode(l.opcode_bindless_sm100);
    w.flag(l.bindless_bit_sm100, true);
  } else {
    w.opcode(l.opcode_bindless);
    w.flag(l.bindless_bit, true);
  }
  w.dst(l.dst0.lo, dst0);
  w.dst(l.dst1.lo, dst1);   // none: 255
  if (l.fault.width != 0) w.pred_dst(l.fault, fault);
  w.gpr(l.src0.lo, src0);
  if (src1 != nullptr) w.gpr(l.src1.lo, *src1);
  if (sm100) {
    w.ureg(l.uniform_handle, Sm70Src::zero());
    if (l.uniform_offset != 0) w.ureg(l.uniform_offset, Sm70Src::zero());
  }
  if (!valid_dim(dim)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.field(l.dim, static_cast<uint32_t>(dim));
  if (channel_mask == 0) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.field(l.channel_mask, channel_mask);
}

// The offset mode: one bit (AddOffI) before SM 10.0, two bits (57:56) from; PerPx is not encodable in either.
void tex_offset_mode(Writer& w, const Generation& g, BitRange sm100_field, BitRange old_bit, Sm70TexOffset offset) {
  if (offset == Sm70TexOffset::PerPx || static_cast<uint32_t>(offset) > 2) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  if (g.sm >= 100) {
    w.field(sm100_field, static_cast<uint32_t>(offset));
  } else {
    w.flag(old_bit, offset == Sm70TexOffset::AddOffI);
  }
}

// The derivative mode: SM 10.0+ two bits (ForceDivergent only on SM 10.x, DerivXY from SM 12.0); before, the one NDV bit.
void tex_deriv_mode(Writer& w, const Generation& g, BitRange sm100_field, BitRange ndv_bit, Sm70DerivMode deriv) {
  if (static_cast<uint32_t>(deriv) > 3) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (g.sm >= 100) {
    if (deriv == Sm70DerivMode::ForceDivergent && g.sm >= 110) [[unlikely]] return w.fail(Sm70Status::WrongGeneration);
    if (deriv == Sm70DerivMode::DerivXY && g.sm < 120) [[unlikely]] return w.fail(Sm70Status::WrongGeneration);
    w.field(sm100_field, static_cast<uint32_t>(deriv));
    return;
  }
  if (deriv == Sm70DerivMode::ForceDivergent || deriv == Sm70DerivMode::DerivXY) [[unlikely]] return w.fail(Sm70Status::WrongGeneration);
  w.flag(ndv_bit, deriv == Sm70DerivMode::NonDivergent);
}

void tex_lod_mode(Writer& w, const Generation& g, BitRange split_lo, BitRange split_hi, BitRange old_field, Sm70LodMode lod) {
  if (static_cast<uint32_t>(lod) > 5) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (g.sm >= 100) {
    w.split(split_lo, split_hi, static_cast<uint32_t>(lod));
  } else {
    w.field(old_field, static_cast<uint32_t>(lod));
  }
}

void eviction(Writer& w, BitRange field, Sm70Eviction e) {
  if (static_cast<uint32_t>(e) > 5) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.field(field, static_cast<uint32_t>(e));
}

// Formatted surface accesses take R, RG or RGBA (NAK's rule; status file).
bool valid_image_mask(uint8_t mask) { return mask == 0x1 || mask == 0x3 || mask == 0xf; }
bool valid_image_dim(Sm70ImageDim dim) { return static_cast<uint32_t>(dim) <= 5; }
bool valid_mem_type(Sm70MemType type) { return static_cast<uint32_t>(type) <= 6; }

// The surface atomic's type: always the 3-bit table (the SuAtom row says so).
uint32_t surface_atom_type(Sm70AtomType type) {
  constexpr const char* kAtomType = "set_atom_type (SM70Encoder)";
  switch (type) {
    case Sm70AtomType::U32: return sm70_value(kAtomType, "otherwise", "atom_type", "U32");
    case Sm70AtomType::I32: return sm70_value(kAtomType, "otherwise", "atom_type", "I32");
    case Sm70AtomType::U64: return sm70_value(kAtomType, "otherwise", "atom_type", "U64");
    case Sm70AtomType::F32: return sm70_value(kAtomType, "otherwise", "atom_type", "F32");
    case Sm70AtomType::F16x2: return sm70_value(kAtomType, "otherwise", "atom_type", "F16v2");
    case Sm70AtomType::I64: return sm70_value(kAtomType, "otherwise", "atom_type", "I64");
    case Sm70AtomType::F64: return sm70_value(kAtomType, "otherwise", "atom_type", "F64");
  }
  return 8;   // not a type: does not fit the 3-bit field
}

}  // namespace

// --- textures -----------------------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70Tex& op, InstructionBits* out) const {
  static constexpr TexLayout kLayout = {
      sm70_opcode("Tex", "tex is c[] constant"), sm70_opcode("Tex", "tex is Bindless; otherwise"), sm70_opcode("Tex", "tex is Bindless; if e.sm >= 100"),
      sm70_field("Tex", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Tex", "tex is Bindless; otherwise", "true"),
      sm70_field("Tex", "tex is Bindless; if e.sm >= 100", "true"),
      sm70_field("Tex", "always", "dst0"), sm70_field("Tex", "if let register = dst1", "reg"), sm70_field("Tex", "always", "src0"),
      sm70_field("Tex", "always", "src1"), sm70_field("Tex", "always", "fault"),
      sm70_field("Tex", "always", "set_tex_dim"), sm70_field("Tex", "always", "set_tex_channel_mask"),
      sm70_field_at("Tex", "if e.sm >= 100", "45:40", "URZ/RZ").lo, sm70_field_at("Tex", "if e.sm >= 100", "53:48", "URZ/RZ").lo};
  static_assert(sm70_field("Tex", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kScalar = sm70_field("Tex", "always", "scalar");
  constexpr BitRange kOffset100 = sm70_field("Tex", "if e.sm >= 100", "offset_mode");
  constexpr BitRange kOffsetBit = sm70_field("Tex", "otherwise", "offset_mode == AddOffI");
  constexpr BitRange kDeriv100 = sm70_field("Tex", "if e.sm >= 100", "set_tex_deriv_mode");
  constexpr BitRange kNdv = sm70_field("Tex", "otherwise", "set_tex_ndv");
  constexpr BitRange kZCmpr = sm70_field("Tex", "always", "z_cmpr");
  constexpr BitRange kEviction = sm70_field("Tex", "always", "set_eviction_priority");
  constexpr BitRange kLodLo = sm70_field("Tex", "if e.sm >= 100", "lod_mode split");
  constexpr BitRange kLodHi = sm70_field2("Tex", "if e.sm >= 100", "lod_mode split");
  constexpr BitRange kLod = sm70_field("Tex", "otherwise", "set_tex_lod_mode");
  constexpr BitRange kNodep = sm70_field("Tex", "always", "nodep");
  Writer w(generation_, op.guard);
  tex_common(w, generation_, kLayout, op.tex, op.dst0, op.dst1, op.fault, op.src0, &op.src1, op.dim, op.channel_mask);
  w.flag(kScalar, op.scalar);
  tex_offset_mode(w, generation_, kOffset100, kOffsetBit, op.offset);
  tex_deriv_mode(w, generation_, kDeriv100, kNdv, op.deriv);
  w.flag(kZCmpr, op.z_cmpr);
  eviction(w, kEviction, op.eviction);
  tex_lod_mode(w, generation_, kLodLo, kLodHi, kLod, op.lod);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Tld& op, InstructionBits* out) const {
  static constexpr TexLayout kLayout = {
      sm70_opcode("Tld", "tex is c[] constant"), sm70_opcode("Tld", "tex is Bindless; otherwise"), sm70_opcode("Tld", "tex is Bindless; if e.sm >= 100"),
      sm70_field("Tld", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Tld", "tex is Bindless; otherwise", "true"),
      sm70_field("Tld", "tex is Bindless; if e.sm >= 100", "true"),
      sm70_field("Tld", "always", "dst0"), sm70_field("Tld", "if let register = dst1", "reg"), sm70_field("Tld", "always", "src0"),
      sm70_field("Tld", "always", "src1"), sm70_field("Tld", "always", "fault"),
      sm70_field("Tld", "always", "set_tex_dim"), sm70_field("Tld", "always", "set_tex_channel_mask"),
      sm70_field_at("Tld", "if e.sm >= 100", "45:40", "URZ/RZ").lo, sm70_field_at("Tld", "if e.sm >= 100", "53:48", "URZ/RZ").lo};
  static_assert(sm70_field("Tld", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kScalar = sm70_field("Tld", "always", "scalar");
  constexpr BitRange kOffset100 = sm70_field("Tld", "if e.sm >= 100", "offset_mode");
  constexpr BitRange kOffsetBit = sm70_field("Tld", "otherwise", "offset_mode == AddOffI");
  constexpr BitRange kMs120 = sm70_field("Tld", "if e.sm >= 120", "is_ms");
  constexpr BitRange kMs = sm70_field("Tld", "otherwise", "is_ms");
  constexpr BitRange kEviction = sm70_field("Tld", "always", "set_eviction_priority");
  constexpr BitRange kLodLo = sm70_field("Tld", "if e.sm >= 100", "lod_mode split");
  constexpr BitRange kLodHi = sm70_field2("Tld", "if e.sm >= 100", "lod_mode split");
  constexpr BitRange kLod = sm70_field("Tld", "otherwise", "set_tex_lod_mode");
  constexpr BitRange kNodep = sm70_field("Tld", "always", "nodep");
  Writer w(generation_, op.guard);
  tex_common(w, generation_, kLayout, op.tex, op.dst0, op.dst1, op.fault, op.src0, &op.src1, op.dim, op.channel_mask);
  w.flag(kScalar, op.scalar);
  tex_offset_mode(w, generation_, kOffset100, kOffsetBit, op.offset);
  w.flag(generation_.sm >= 120 ? kMs120 : kMs, op.multisample);
  eviction(w, kEviction, op.eviction);
  tex_lod_mode(w, generation_, kLodLo, kLodHi, kLod, op.lod);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Tld4& op, InstructionBits* out) const {
  static constexpr TexLayout kLayout = {
      sm70_opcode("Tld4", "tex is c[] constant"), sm70_opcode("Tld4", "tex is Bindless; otherwise"), sm70_opcode("Tld4", "tex is Bindless; if e.sm >= 100"),
      sm70_field("Tld4", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Tld4", "tex is Bindless; otherwise", "true"),
      sm70_field("Tld4", "tex is Bindless; if e.sm >= 100", "true"),
      sm70_field("Tld4", "always", "dst0"), sm70_field("Tld4", "if let register = dst1", "reg"), sm70_field("Tld4", "always", "src0"),
      sm70_field("Tld4", "always", "src1"), sm70_field("Tld4", "always", "fault"),
      sm70_field("Tld4", "always", "set_tex_dim"), sm70_field("Tld4", "always", "set_tex_channel_mask"),
      sm70_field_at("Tld4", "if e.sm >= 100", "45:40", "URZ/RZ").lo, sm70_field_at("Tld4", "if e.sm >= 100", "53:48", "URZ/RZ").lo};
  static_assert(sm70_field("Tld4", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kScalar = sm70_field("Tld4", "always", "scalar");
  constexpr BitRange kOffset = sm70_field("Tld4", "always", "offset_mode");
  constexpr BitRange kZCmpr = sm70_field("Tld4", "always", "z_cmpr");
  constexpr BitRange kEviction = sm70_field("Tld4", "always", "set_eviction_priority");
  constexpr BitRange kComp = sm70_field("Tld4", "always", "comp");
  constexpr BitRange kNodep = sm70_field("Tld4", "always", "nodep");
  Writer w(generation_, op.guard);
  tex_common(w, generation_, kLayout, op.tex, op.dst0, op.dst1, op.fault, op.src0, &op.src1, op.dim, op.channel_mask);
  w.flag(kScalar, op.scalar);
  // TLD4 keeps its two-bit offset mode (PerPx included) on every generation.
  if (static_cast<uint32_t>(op.offset) > 2) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kOffset, static_cast<uint32_t>(op.offset));
  w.flag(kZCmpr, op.z_cmpr);
  eviction(w, kEviction, op.eviction);
  w.field(kComp, op.component);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Tmml& op, InstructionBits* out) const {
  // TMML has one bindless opcode on every generation (no SM 10.0 form), no fault predicate and no second uniform register.
  static constexpr TexLayout kLayout = {
      sm70_opcode("Tmml", "tex is c[] constant"), sm70_opcode("Tmml", "tex is Bindless"), 0,
      sm70_field("Tmml", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Tmml", "tex is Bindless", "true"), BitRange{},
      sm70_field("Tmml", "always", "dst0"), sm70_field("Tmml", "if let register = dst1", "reg"), sm70_field("Tmml", "always", "src0"),
      sm70_field("Tmml", "always", "src1"), BitRange{},
      sm70_field("Tmml", "always", "set_tex_dim"), sm70_field("Tmml", "always", "set_tex_channel_mask"),
      sm70_field("Tmml", "if e.sm >= 100", "URZ/RZ").lo, 0};
  static_assert(sm70_field("Tmml", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kDeriv100 = sm70_field("Tmml", "if e.sm >= 100", "set_tex_deriv_mode");
  constexpr BitRange kNdv = sm70_field("Tmml", "otherwise", "set_tex_ndv");
  constexpr BitRange kNodep = sm70_field("Tmml", "always", "nodep");
  Writer w(generation_, op.guard);
  tex_common(w, generation_, kLayout, op.tex, op.dst0, op.dst1, kSm70True, op.src0, &op.src1, op.dim, op.channel_mask);
  tex_deriv_mode(w, generation_, kDeriv100, kNdv, op.deriv);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Txd& op, InstructionBits* out) const {
  static constexpr TexLayout kLayout = {
      sm70_opcode("Txd", "tex is c[] constant"), sm70_opcode("Txd", "tex is Bindless; otherwise"), sm70_opcode("Txd", "tex is Bindless; if e.sm >= 100"),
      sm70_field("Txd", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Txd", "tex is Bindless; otherwise", "true"),
      sm70_field("Txd", "tex is Bindless; if e.sm >= 100", "true"),
      sm70_field("Txd", "always", "dst0"), sm70_field("Txd", "if let register = dst1", "reg"), sm70_field("Txd", "always", "src0"),
      sm70_field("Txd", "always", "src1"), sm70_field("Txd", "always", "fault"),
      sm70_field("Txd", "always", "set_tex_dim"), sm70_field("Txd", "always", "set_tex_channel_mask"),
      sm70_field_at("Txd", "if e.sm >= 100", "45:40", "URZ/RZ").lo, sm70_field_at("Txd", "if e.sm >= 100", "53:48", "URZ/RZ").lo};
  static_assert(sm70_field("Txd", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kOffset100 = sm70_field("Txd", "if e.sm >= 100", "offset_mode");
  constexpr BitRange kOffsetBit = sm70_field("Txd", "otherwise", "offset_mode == AddOffI");
  constexpr BitRange kEviction = sm70_field("Txd", "always", "set_eviction_priority");
  constexpr BitRange kNodep = sm70_field("Txd", "always", "nodep");
  Writer w(generation_, op.guard);
  tex_common(w, generation_, kLayout, op.tex, op.dst0, op.dst1, op.fault, op.src0, &op.src1, op.dim, op.channel_mask);
  tex_offset_mode(w, generation_, kOffset100, kOffsetBit, op.offset);
  eviction(w, kEviction, op.eviction);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Txq& op, InstructionBits* out) const {
  static constexpr TexLayout kLayout = {
      sm70_opcode("Txq", "tex is c[] constant"), sm70_opcode("Txq", "tex is Bindless"), 0,
      sm70_field("Txq", "tex is c[] constant", "set_tex_cb_ref"), sm70_field("Txq", "tex is Bindless", "true"), BitRange{},
      sm70_field("Txq", "always", "dst0"), sm70_field("Txq", "if let register = dst1", "reg"), sm70_field("Txq", "always", "src"),
      BitRange{}, BitRange{}, BitRange{}, sm70_field("Txq", "always", "set_tex_channel_mask"),
      sm70_field("Txq", "if e.sm >= 100", "URZ/RZ").lo, 0};
  static_assert(sm70_field("Txq", "otherwise", "255").lo == kLayout.dst1.lo);
  constexpr BitRange kQuery = sm70_field("Txq", "always", "query");
  constexpr BitRange kNodep = sm70_field("Txq", "always", "nodep");
  Writer w(generation_, op.guard);
  // TXQ has no dimension field: tex_common gets a valid dimension and a zero-width field is not written.
  const bool sm100 = generation_.sm >= 100;
  if (!op.tex.bindless) {
    if (sm100) [[unlikely]] return Sm70Status::WrongGeneration;
    if ((op.tex.cb_offset & 3) != 0 || op.tex.cb_index >= (1u << kCbRefIndex.width)) [[unlikely]] return Sm70Status::OutOfRange;
    w.opcode(kLayout.opcode_cbuf);
    w.at(kLayout.cb_ref.lo + kCbRefOffset.lo, kCbRefOffset.width, op.tex.cb_offset / 4u);
    w.at(kLayout.cb_ref.lo + kCbRefIndex.lo, kCbRefIndex.width, op.tex.cb_index);
  } else {
    w.opcode(kLayout.opcode_bindless);
    w.flag(kLayout.bindless_bit, true);
  }
  w.dst(kLayout.dst0.lo, op.dst0);
  w.dst(kLayout.dst1.lo, op.dst1);
  w.gpr(kLayout.src0.lo, op.src);
  if (sm100) w.ureg(kLayout.uniform_handle, Sm70Src::zero());
  if (static_cast<uint32_t>(op.query) > 2) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kQuery, static_cast<uint32_t>(op.query));
  if (op.channel_mask == 0) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kLayout.channel_mask, op.channel_mask);
  w.flag(kNodep, op.nodep);
  return w.finish(out);
}

// --- surfaces -------------------------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70SuLd& op, InstructionBits* out) const {
  constexpr uint32_t kBinary = sm70_opcode("SuLd", "image_access is Binary(mem_type)");
  constexpr uint32_t kFormatted = sm70_opcode("SuLd", "image_access is Formatted(channel_mask)");
  constexpr BitRange kType = sm70_field("SuLd", "image_access is Binary(mem_type)", "set_mem_type");
  constexpr BitRange kMask = sm70_field("SuLd", "image_access is Formatted(channel_mask)", "set_image_channel_mask");
  constexpr BitRange kDst = sm70_field("SuLd", "always", "dst");
  constexpr BitRange kCoord = sm70_field("SuLd", "always", "coord");
  constexpr BitRange kHandle = sm70_field("SuLd", "always", "handle");
  constexpr BitRange kFault = sm70_field("SuLd", "always", "fault");
  constexpr BitRange kUniform = sm70_field("SuLd", "if e.sm >= 120", "URZ/RZ");
  constexpr BitRange kDim = sm70_field("SuLd", "always", "set_image_dim");
  constexpr BitRange kOrder = sm70_field("SuLd", "always", "set_mem_order");
  constexpr BitRange kEviction = sm70_field("SuLd", "always", "set_eviction_priority");
  static_assert(kOrder.lo == kCombinedSm80.lo && kOrder.width == kCombinedSm80.width);
  Writer w(generation_, op.guard);
  if (!w.require(present_src(op.coord) && present_src(op.handle))) return w.status();
  if (op.access.formatted) {
    if (!valid_image_mask(op.access.channel_mask)) [[unlikely]] return Sm70Status::OutOfRange;
    w.opcode(kFormatted);
    w.field(kMask, op.access.channel_mask);
  } else {
    if (!valid_mem_type(op.access.type)) [[unlikely]] return Sm70Status::OutOfRange;
    w.opcode(kBinary);
    w.field(kType, static_cast<uint32_t>(op.access.type));
  }
  w.dst(kDst.lo, op.dst);
  w.gpr(kCoord.lo, op.coord);
  w.gpr(kHandle.lo, op.handle);
  w.pred_dst(kFault, op.fault);
  if (generation_.sm >= 120) w.ureg(kUniform.lo, Sm70Src::zero());
  if (!valid_image_dim(op.dim)) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kDim, static_cast<uint32_t>(op.dim));
  mem_order(w, generation_, op.order, op.scope);
  eviction(w, kEviction, op.eviction);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70SuSt& op, InstructionBits* out) const {
  constexpr uint32_t kBinary = sm70_opcode("SuSt", "image_access is Binary(mem_type)");
  constexpr uint32_t kFormatted = sm70_opcode("SuSt", "image_access is Formatted(channel_mask)");
  constexpr BitRange kType = sm70_field("SuSt", "image_access is Binary(mem_type)", "set_mem_type");
  constexpr BitRange kMask = sm70_field("SuSt", "image_access is Formatted(channel_mask)", "set_image_channel_mask");
  constexpr BitRange kCoord = sm70_field("SuSt", "always", "coord");
  constexpr BitRange kData = sm70_field("SuSt", "always", "data");
  constexpr BitRange kHandle = sm70_field("SuSt", "always", "handle");
  constexpr BitRange kUniform = sm70_field("SuSt", "if e.sm >= 120", "URZ/RZ");
  constexpr BitRange kDim = sm70_field("SuSt", "always", "set_image_dim");
  constexpr BitRange kOrder = sm70_field("SuSt", "always", "set_mem_order");
  constexpr BitRange kEviction = sm70_field("SuSt", "always", "set_eviction_priority");
  static_assert(kOrder.lo == kCombinedSm80.lo && kOrder.width == kCombinedSm80.width);
  Writer w(generation_, op.guard);
  if (!w.require(present_src(op.coord) && present_src(op.data) && present_src(op.handle))) return w.status();
  if (op.access.formatted) {
    if (!valid_image_mask(op.access.channel_mask)) [[unlikely]] return Sm70Status::OutOfRange;
    w.opcode(kFormatted);
    w.field(kMask, op.access.channel_mask);
  } else {
    if (!valid_mem_type(op.access.type)) [[unlikely]] return Sm70Status::OutOfRange;
    w.opcode(kBinary);
    w.field(kType, static_cast<uint32_t>(op.access.type));
  }
  w.gpr(kCoord.lo, op.coord);
  w.gpr(kData.lo, op.data);
  w.gpr(kHandle.lo, op.handle);
  if (generation_.sm >= 120) w.ureg(kUniform.lo, Sm70Src::zero());
  if (!valid_image_dim(op.dim)) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kDim, static_cast<uint32_t>(op.dim));
  mem_order(w, generation_, op.order, op.scope);
  eviction(w, kEviction, op.eviction);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70SuAtom& op, InstructionBits* out) const {
  constexpr uint32_t kRed = sm70_opcode("SuAtom", "if dst.is_none()");
  constexpr BitRange kRedOp = sm70_field("SuAtom", "if dst.is_none()", "set_atom_op");
  constexpr uint32_t kCas = sm70_opcode("SuAtom", "else if let CmpExch(cmp_src) = atom_op");
  constexpr uint32_t kAtom = sm70_opcode("SuAtom", "otherwise");
  constexpr BitRange kAtomOp = sm70_field("SuAtom", "otherwise", "set_atom_op");
  constexpr BitRange kDst = sm70_field("SuAtom", "always", "dst");
  constexpr BitRange kCoord = sm70_field("SuAtom", "always", "coord");
  constexpr BitRange kData = sm70_field("SuAtom", "always", "data");
  constexpr BitRange kHandle = sm70_field("SuAtom", "always", "handle");
  constexpr BitRange kFault = sm70_field("SuAtom", "always", "fault");
  constexpr BitRange kUniform = sm70_field("SuAtom", "if e.sm >= 120", "URZ/RZ");
  constexpr BitRange kDim = sm70_field("SuAtom", "always", "set_image_dim");
  constexpr BitRange kOrder = sm70_field("SuAtom", "always", "set_mem_order");
  constexpr BitRange kEviction = sm70_field("SuAtom", "always", "set_eviction_priority");
  constexpr BitRange kBa = sm70_field("SuAtom", "always", "false");
  constexpr BitRange kType = sm70_field("SuAtom", "always", "set_atom_type");
  static_assert(kOrder.lo == kCombinedSm80.lo && kOrder.width == kCombinedSm80.width);
  Writer w(generation_, op.guard);
  if (!w.require(present_src(op.coord) && present_src(op.data) && present_src(op.handle))) return w.status();
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  if (static_cast<uint32_t>(op.op) > static_cast<uint32_t>(Sm70AtomOp::CmpExch)) [[unlikely]] return Sm70Status::OutOfRange;
  if (op.dst.none) {
    // The reduction form: a 3-bit operation (Exch does not fit, CmpExch is not encodable).
    if (cas) [[unlikely]] return Sm70Status::BadOperand;
    w.opcode(kRed);
    w.field(kRedOp, static_cast<uint32_t>(op.op));
  } else if (cas) {
    w.opcode(kCas);   // compare and new value packed in data
  } else {
    w.opcode(kAtom);
    w.field(kAtomOp, static_cast<uint32_t>(op.op));
  }
  w.dst(kDst.lo, op.dst);
  w.gpr(kCoord.lo, op.coord);
  w.gpr(kData.lo, op.data);
  w.gpr(kHandle.lo, op.handle);
  w.pred_dst(kFault, op.fault);
  if (generation_.sm >= 120) w.ureg(kUniform.lo, Sm70Src::zero());
  if (!valid_image_dim(op.dim)) [[unlikely]] return Sm70Status::OutOfRange;
  w.field(kDim, static_cast<uint32_t>(op.dim));
  mem_order(w, generation_, op.order, op.scope);
  eviction(w, kEviction, op.eviction);
  w.flag(kBa, false);
  w.field(kType, surface_atom_type(op.type));
  return w.finish(out);
}

// --- shared-memory matrices (E5b) ------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70Ldsm& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Ldsm", "always");
  constexpr BitRange kDst = sm70_field("Ldsm", "always", "dst");
  constexpr BitRange kAddr = sm70_field("Ldsm", "always", "addr");
  constexpr BitRange kUAddr = sm70_field("Ldsm", "always", "uniform_addr");
  constexpr BitRange kOffset = sm70_field("Ldsm", "always", "offset");
  constexpr BitRange kCount = sm70_field("Ldsm", "always", "mat_count");
  constexpr BitRange kSize = sm70_field("Ldsm", "always", "mat_size");
  constexpr BitRange kUniformBit = sm70_field("Ldsm", "always", "!uniform_addr.is_zero()");
  constexpr uint32_t kCount1 = sm70_value("Ldsm", "always", "mat_count", "1");
  constexpr uint32_t kCount2 = sm70_value("Ldsm", "always", "mat_count", "2");
  constexpr uint32_t kCount4 = sm70_value("Ldsm", "always", "mat_count", "4");
  constexpr uint32_t kM8N8 = sm70_value("Ldsm", "always", "mat_size", "M8N8");
  constexpr uint32_t kMT8N8 = sm70_value("Ldsm", "always", "mat_size", "MT8N8");
  Writer w(generation_, op.guard);
  if (generation_.sm < 75) [[unlikely]] return Sm70Status::WrongGeneration;
  uint32_t count = 0;
  if (op.mat_count == 1) {
    count = kCount1;
  } else if (op.mat_count == 2) {
    count = kCount2;
  } else if (op.mat_count == 4) {
    count = kCount4;
  } else [[unlikely]] {
    return Sm70Status::OutOfRange;
  }
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kAddr.lo, op.addr);
  w.ureg(kUAddr.lo, op.uniform_addr);
  w.signed_field(kOffset.lo, kOffset.width, op.offset);
  w.field(kCount, count);
  w.field(kSize, op.transposed ? kMT8N8 : kM8N8);
  w.flag(kUniformBit, op.uniform_addr.kind != Sm70Src::Kind::Zero);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Movm& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Movm", "always");
  constexpr BitRange kDst = sm70_field("Movm", "always", "dst");
  constexpr BitRange kSrc = sm70_field("Movm", "always", "src");
  constexpr BitRange kShape = sm70_field("Movm", "always", "0");
  Writer w(generation_, op.guard);
  if (generation_.sm < 75) [[unlikely]] return Sm70Status::WrongGeneration;
  if (!w.require(present_src(op.src))) return w.status();
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kSrc.lo, op.src);
  w.field(kShape, 0);
  return w.finish(out);
}

// --- ray tracing (E7b) ----------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70TtuOpen& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.opcode(sm70_opcode("TtuOpen", "always"));
  w.flag(sm70_field("TtuOpen", "always", "dual"), op.dual);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70TtuSt& op, InstructionBits* out) const {
  constexpr BitRange kSrc0 = sm70_field("TtuSt", "always", "src0");
  constexpr BitRange kSrc1 = sm70_field("TtuSt", "always", "src1");
  constexpr BitRange kOffset = sm70_field("TtuSt", "always", "offset");
  Writer w(generation_, op.guard);
  if (!w.require(present_src(op.src0) && present_src(op.src1))) return w.status();
  w.opcode(sm70_opcode("TtuSt", "always"));
  w.gpr(kSrc0.lo, op.src0);
  w.gpr(kSrc1.lo, op.src1);
  w.field(kOffset, op.offset);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70TtuLd& op, InstructionBits* out) const {
  constexpr BitRange kDst0 = sm70_field("TtuLd", "always", "dst0");
  constexpr BitRange kDst1 = sm70_field("TtuLd", "if let register = dst1", "reg");
  constexpr BitRange kUnused = sm70_field("TtuLd", "always", "unused");
  constexpr BitRange kOffset = sm70_field("TtuLd", "always", "offset");
  constexpr BitRange kClose = sm70_field("TtuLd", "always", "close");
  static_assert(sm70_field("TtuLd", "otherwise", "255").lo == kDst1.lo);
  Writer w(generation_, op.guard);
  w.opcode(sm70_opcode("TtuLd", "always"));
  w.dst(kDst0.lo, op.dst0);
  w.dst(kDst1.lo, op.dst1);
  w.pred_dst(kUnused, kSm70True);
  w.field(kOffset, op.offset);
  w.flag(kClose, op.close);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70TtuGo& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.opcode(sm70_opcode("TtuGo", "always"));
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70TtuMacroFuse& op, InstructionBits* out) const {
  Writer w(generation_, op.guard);
  w.opcode(sm70_opcode("TtuMacroFuse", "always"));
  w.field(sm70_field("TtuMacroFuse", "always", "imm"), op.imm);
  return w.finish(out);
}

// --- tensor cores (E7b) -----------------------------------------------------------------------------------------------------------------------

Sm70Status Sm70Encoder::encode(const Sm70Hmma& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Hmma", "always");
  constexpr BitRange kDst = sm70_field("Hmma", "always", "dst:");
  constexpr BitRange kSrc0 = sm70_field("Hmma", "always", "src0");
  constexpr BitRange kSrc1 = sm70_field("Hmma", "always", "src1");
  constexpr BitRange kSrc2 = sm70_field("Hmma", "always", "src2");
  constexpr BitRange kPred = sm70_field("Hmma", "if e.sm >= 90", "true: uniform predicate");
  constexpr BitRange kPredNot = sm70_field("Hmma", "if e.sm >= 90", "true: invert");
  constexpr BitRange kSizeLo = sm70_field("Hmma", "always", "value split");
  constexpr BitRange kSizeHi = sm70_field2("Hmma", "always", "value split");
  constexpr BitRange kDstF32 = sm70_field("Hmma", "always", "dst_type == F32");
  constexpr BitRange kSrcType = sm70_field("Hmma", "always", "src_type");
  constexpr uint32_t kK8 = sm70_value("Hmma", "always", "value split", "M16N8K8");
  constexpr uint32_t kK16 = sm70_value("Hmma", "always", "value split", "M16N8K16");
  constexpr uint32_t kK4 = sm70_value("Hmma", "always", "value split", "M16N8K4");
  constexpr uint32_t kF16 = sm70_value("Hmma", "always", "src_type", "F16");
  Writer w(generation_, op.guard);
  if (generation_.sm < 75) [[unlikely]] return Sm70Status::WrongGeneration;
  if (!w.require(present_src(op.src0) && present_src(op.src1) && present_src(op.src2))) return w.status();
  // Sources: F16 only ("_ = not encodable"); accumulator F16 or F32.
  if (op.src_type != Sm70MmaFloat::F16 || (op.dst_type != Sm70MmaFloat::F16 && op.dst_type != Sm70MmaFloat::F32)) [[unlikely]] {
    return Sm70Status::BadOperand;
  }
  uint32_t size = 0;
  switch (op.size) {
    case Sm70HmmaSize::M16N8K8: size = kK8; break;
    case Sm70HmmaSize::M16N8K16: size = kK16; break;
    case Sm70HmmaSize::M16N8K4:
      if (generation_.sm < 80) [[unlikely]] return Sm70Status::WrongGeneration;
      size = kK4;
      break;
    default: [[unlikely]] return Sm70Status::OutOfRange;
  }
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kSrc0.lo, op.src0);
  w.gpr(kSrc1.lo, op.src1);
  w.gpr(kSrc2.lo, op.src2);
  if (generation_.sm >= 90) w.rev_pred_src(kPred, kPredNot, Sm70Pred::always());
  w.split(kSizeLo, kSizeHi, size);
  w.flag(kDstF32, op.dst_type == Sm70MmaFloat::F32);
  w.field(kSrcType, kF16);
  return w.finish(out);
}

Sm70Status Sm70Encoder::encode(const Sm70Imma& op, InstructionBits* out) const {
  constexpr uint32_t kOp = sm70_opcode("Imma", "always");
  constexpr BitRange kDst = sm70_field("Imma", "always", "dst");
  constexpr BitRange kSrc0 = sm70_field("Imma", "always", "src0");
  constexpr BitRange kSrc1 = sm70_field("Imma", "always", "src1");
  constexpr BitRange kSrc2 = sm70_field("Imma", "always", "src2");
  constexpr BitRange kColumn = sm70_field("Imma", "always", "true");
  constexpr BitRange kPred = sm70_field("Imma", "if e.sm >= 90", "true: uniform predicate");
  constexpr BitRange kPredNot = sm70_field("Imma", "if e.sm >= 90", "true: invert");
  constexpr BitRange kSizeLo = sm70_field("Imma", "always", "value split");
  constexpr BitRange kSizeHi = sm70_field2("Imma", "always", "value split");
  constexpr BitRange kSignedA = sm70_field("Imma", "always", "src_types[0].is_signed()");
  constexpr BitRange kSignedB = sm70_field("Imma", "always", "src_types[1].is_signed()");
  constexpr BitRange kSaturate = sm70_field("Imma", "always", "saturate");
  constexpr BitRange kFourA = sm70_field("Imma", "always", "src_types[0].bits() == 4");
  constexpr BitRange kFourB = sm70_field("Imma", "always", "src_types[1].bits() == 4");
  constexpr uint32_t kSizes[] = {
      sm70_value("Imma", "always", "value split", "M8N8K16"), sm70_value("Imma", "always", "value split", "M8N8K32"),
      sm70_value("Imma", "always", "value split", "M16N8K16"), sm70_value("Imma", "always", "value split", "M16N8K32"),
      sm70_value("Imma", "always", "value split", "M16N8K64")};
  Writer w(generation_, op.guard);
  if (generation_.sm < 75) [[unlikely]] return Sm70Status::WrongGeneration;
  if (!w.require(present_src(op.src0) && present_src(op.src1) && present_src(op.src2))) return w.status();
  const uint32_t size_index = static_cast<uint32_t>(op.size);
  if (size_index >= sizeof(kSizes) / sizeof(kSizes[0])) [[unlikely]] return Sm70Status::OutOfRange;
  if (op.size != Sm70ImmaSize::M8N8K16 && generation_.sm < 80) [[unlikely]] return Sm70Status::WrongGeneration;
  // Element widths per shape (NAK's rule): K32 of M8N8 and K64 take 4-bit elements, M16N8K32 4 or 8 bits, K16 8 bits.
  const bool four = op.a.bits == 4 && op.b.bits == 4;
  const bool eight = op.a.bits == 8 && op.b.bits == 8;
  const bool mixed = (op.a.bits == 4 || op.a.bits == 8) && (op.b.bits == 4 || op.b.bits == 8);
  bool widths_ok = false;
  switch (op.size) {
    case Sm70ImmaSize::M8N8K32:
    case Sm70ImmaSize::M16N8K64: widths_ok = four; break;
    case Sm70ImmaSize::M16N8K32: widths_ok = mixed; break;
    case Sm70ImmaSize::M8N8K16:
    case Sm70ImmaSize::M16N8K16: widths_ok = eight; break;
  }
  if (!widths_ok) [[unlikely]] return Sm70Status::BadOperand;
  w.opcode(kOp);
  w.dst(kDst.lo, op.dst);
  w.gpr(kSrc0.lo, op.src0);
  w.gpr(kSrc1.lo, op.src1);
  w.gpr(kSrc2.lo, op.src2);
  w.flag(kColumn, true);
  if (generation_.sm >= 90) w.rev_pred_src(kPred, kPredNot, Sm70Pred::always());
  w.split(kSizeLo, kSizeHi, kSizes[size_index]);
  w.flag(kSignedA, op.a.is_signed);
  w.flag(kSignedB, op.b.is_signed);
  w.flag(kSaturate, op.saturate);
  w.flag(kFourA, op.a.bits == 4);
  w.flag(kFourB, op.b.bits == 4);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
