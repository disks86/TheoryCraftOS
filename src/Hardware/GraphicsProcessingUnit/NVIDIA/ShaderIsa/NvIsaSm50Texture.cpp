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

// The SM 5.x / 6.x texture and surface instructions (NAK tables Tex, Tld, Tld4, Tmml, Txd, Txq, SuLd, SuSt and SuAtom of
// docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md, with the GM107 codegen tables for what NAK leaves out: the bound-texture TEX opcode, the
// immediate surface handle, the surface atomic types).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Writer.hpp"

namespace hardware::nv_isa {

using namespace sm50_writer;

namespace {

constexpr const char* kDim = "set_tex_dim (SM50Encoder)";
static_assert(sm50_value(kDim, "always", "dim", "_1D") == uint32_t(Sm50TexDim::D1) && sm50_value(kDim, "always", "dim", "Array1D") == uint32_t(Sm50TexDim::Array1D) &&
              sm50_value(kDim, "always", "dim", "_2D") == uint32_t(Sm50TexDim::D2) && sm50_value(kDim, "always", "dim", "Array2D") == uint32_t(Sm50TexDim::Array2D) &&
              sm50_value(kDim, "always", "dim", "_3D") == uint32_t(Sm50TexDim::D3) && sm50_value(kDim, "always", "dim", "Cube") == uint32_t(Sm50TexDim::Cube) &&
              sm50_value(kDim, "always", "dim", "ArrayCube") == uint32_t(Sm50TexDim::ArrayCube));
constexpr const char* kLod = "set_tex_lod_mode (SM50Encoder)";
static_assert(sm50_value(kLod, "always", "lod_mode", "Auto") == uint32_t(Sm50LodMode::Auto) && sm50_value(kLod, "always", "lod_mode", "Zero") == uint32_t(Sm50LodMode::Zero) &&
              sm50_value(kLod, "always", "lod_mode", "Bias") == uint32_t(Sm50LodMode::Bias) && sm50_value(kLod, "always", "lod_mode", "Lod") == uint32_t(Sm50LodMode::Lod));
constexpr const char* kImageDim = "set_image_dim (SM50Encoder)";
static_assert(sm50_value(kImageDim, "always", "dim", "_1D") == uint32_t(Sm70ImageDim::D1) &&
              sm50_value(kImageDim, "always", "dim", "_1DBuffer") == uint32_t(Sm70ImageDim::D1Buffer) &&
              sm50_value(kImageDim, "always", "dim", "_1DArray") == uint32_t(Sm70ImageDim::D1Array) &&
              sm50_value(kImageDim, "always", "dim", "_2D") == uint32_t(Sm70ImageDim::D2) &&
              sm50_value(kImageDim, "always", "dim", "_2DArray") == uint32_t(Sm70ImageDim::D2Array) &&
              sm50_value(kImageDim, "always", "dim", "_3D") == uint32_t(Sm70ImageDim::D3));

// The registers a channel mask writes (the number of its set bits; a 4-bit table instead of popcount, which needs no target instruction).
constexpr uint8_t kMaskRegisters[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};
constexpr uint32_t kTexIndexLimit = 1u << 13;   // the 48:36 index of the bound forms

bool dim_ok(Sm50TexDim dim) {
  const uint32_t d = static_cast<uint32_t>(dim);
  return d <= 7 && d != 5;
}
bool is_reg(const Sm70Src& s) { return Writer::is_reg(s) && Writer::no_modifiers(s); }

// The fields every sampling table shares at the same place: dst0 7:0, src0 15:8, src1 27:20, dim 30:28, channel mask 34:31, nodep 49. Each
// table's own rows are checked against these positions where the operation is encoded.
void sample_common(Writer& w, const Sm70Dst& dst, const Sm70Src& src0, const Sm70Src& src1, Sm50TexDim dim, uint8_t mask, bool nodep) {
  if (!dim_ok(dim) || mask == 0 || mask > 0xf) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (!is_reg(src0) || !is_reg(src1)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.dst_vec(kDst, dst, kMaskRegisters[mask]);
  w.gpr(kSrc0, src0);
  w.gpr(kSrcB, src1);
  w.at(28, 3, static_cast<uint32_t>(dim));
  w.at(31, 4, mask);
  w.at(49, 1, nodep ? 1 : 0);
}
// Checks that a table writes the shared fields where sample_common puts them.
consteval bool shared_layout(const char* instruction, bool has_src1, bool has_dim) {
  bool ok = sm50_field(instruction, "always", "dst0").lo == kDst && sm50_field(instruction, "always", "set_tex_channel_mask").lo == 31 &&
            sm50_field(instruction, "always", "nodep").lo == 49;
  if (has_src1) ok = ok && sm50_field(instruction, "always", "src0").lo == kSrc0 && sm50_field(instruction, "always", "src1").lo == kSrcB;
  if (has_dim) ok = ok && sm50_field(instruction, "always", "set_tex_dim").lo == 28 && sm50_field(instruction, "always", "set_tex_dim").width == 3;
  return ok;
}
static_assert(shared_layout("Tex", true, true) && shared_layout("Tld", true, true) && shared_layout("Tld4", true, true) &&
              shared_layout("Tmml", true, true) && shared_layout("Txd", true, true) && shared_layout("Txq", false, false));

// The bound index (48:36) of a bound form; refused above 13 bits.
constexpr BitRange kIndex = sm50_field("Tex", "tex is Bound(idx)", "idx");
static_assert(kIndex.lo == 36 && kIndex.width == 13);
void bound_index(Writer& w, const Sm50TexRef& tex) {
  if (tex.index >= kTexIndexLimit) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  w.field(kIndex, tex.index);
}

// --- surfaces ---

constexpr const char* kBinary = "image_access is Binary(mem_type)";
constexpr const char* kFormatted = "image_access is Formatted(channel_mask)";
constexpr const char* kSuHandle = "SUHandle (shared field helper)";
constexpr BitRange kSuHandleImmFlag = codegen_field(kSuHandle, "otherwise", "51");
constexpr BitRange kSuHandleImm = codegen_field(kSuHandle, "otherwise", "48:36");
static_assert(codegen_number(kSuHandle, "otherwise", "51") == 1 && codegen_field(kSuHandle, "if src(s).getFile() == FILE_GPR", "46:39").lo == kSrc2);

bool image_mask_ok(uint8_t mask) { return mask == 0x1 || mask == 0x3 || mask == 0xf; }
uint32_t image_registers(const Sm70ImageAccess& access) {
  if (access.formatted) return kMaskRegisters[access.channel_mask & 0xf];
  return access.type == Sm70MemType::B128 ? 4 : access.type == Sm70MemType::B64 ? 2 : 1;
}

// The surface access (binary or formatted) at 52 and 23:20, the dimension 35:33, the coordinates and the handle (GPR 46:39 or the
// immediate slot).
template <bool kLoad>
void surface_access(Writer& w, const Sm70ImageAccess& access, Sm70ImageDim dim, const Sm70Src& coord, const Sm70Src& handle) {
  constexpr const char* kName = kLoad ? "SuLd" : "SuSt";
  constexpr BitRange kBinaryFlag = sm50_field(kName, kBinary, "true");
  constexpr BitRange kType = sm50_field(kName, kBinary, "set_mem_type");
  constexpr BitRange kMask = sm50_field(kName, kFormatted, "set_image_channel_mask");
  static_assert(kBinaryFlag.lo == sm50_field(kName, kFormatted, "false").lo && kType.lo == kMask.lo);
  constexpr BitRange kImageDimField = sm50_field(kName, "always", "set_image_dim");
  constexpr BitRange kCoord = sm50_field(kName, "always", "coord");
  constexpr BitRange kHandle = sm50_field(kName, "always", "handle");
  if (static_cast<uint32_t>(dim) > static_cast<uint32_t>(Sm70ImageDim::D3)) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
  if (access.formatted ? !image_mask_ok(access.channel_mask) : static_cast<uint32_t>(access.type) > static_cast<uint32_t>(Sm70MemType::B128)) [[unlikely]] {
    return w.fail(Sm70Status::OutOfRange);
  }
  if (!is_reg(coord)) [[unlikely]] return w.fail(Sm70Status::BadOperand);
  w.flag(kBinaryFlag, !access.formatted);
  if (access.formatted) {
    w.field(kMask, access.channel_mask);
  } else {
    w.field(kType, static_cast<uint32_t>(access.type));
  }
  w.field(kImageDimField, static_cast<uint32_t>(dim));
  w.gpr(kCoord.lo, coord);
  switch (handle.kind) {
    case Sm70Src::Kind::Gpr:
    case Sm70Src::Kind::Zero:
      if (!Writer::no_modifiers(handle)) [[unlikely]] return w.fail(Sm70Status::BadModifier);
      w.gpr(kHandle.lo, handle);
      return;
    case Sm70Src::Kind::Imm32:
      if (handle.neg || handle.abs) [[unlikely]] return w.fail(Sm70Status::BadModifier);
      if (handle.imm >= kTexIndexLimit) [[unlikely]] return w.fail(Sm70Status::OutOfRange);
      w.field(kSuHandleImmFlag, 1);
      w.field(kSuHandleImm, handle.imm);
      return;
    default:
      break;
  }
  w.fail(Sm70Status::BadOperand);
}

uint32_t surface_atom_type(Sm70AtomType type) {
  constexpr const char* kSuRed = "SUREDx (shared field helper)";
  switch (type) {
    case Sm70AtomType::U32: return 0;   // "where type = 0": the default
    case Sm70AtomType::I32: return codegen_number(kSuRed, "dType is TYPE_S32", "-");
    case Sm70AtomType::U64: return codegen_number(kSuRed, "dType is TYPE_U64", "-");
    case Sm70AtomType::F32: return codegen_number(kSuRed, "dType is TYPE_F32", "-");
    case Sm70AtomType::I64: return codegen_number(kSuRed, "dType is TYPE_S64", "-");
    case Sm70AtomType::F64:
    case Sm70AtomType::F16x2: break;
  }
  return 0xff;
}

}  // namespace

Sm50Status Sm50Encoder::encode(const Sm50Tex& op, InstructionBits* out) const {
  constexpr const char* kB = "tex is Bound(idx)";
  constexpr const char* kL = "tex is Bindless";
  // The bound opcode is codegen's: NAK's table writes 0x0380, which leaves 63:58 clear and would not decode as TEX (see the Open gaps).
  constexpr uint32_t kBoundOpcode = codegen_opcode16("TEX", "otherwise");
  static_assert(sm50_opcode("Tex", kL) == codegen_opcode16("TEX", "if tex.rIndirectSrc >= 0"));
  static_assert(codegen_field("TEX", "otherwise", "56:55").lo == sm50_field("Tex", kB, "set_tex_lod_mode").lo &&
                codegen_field("TEX", "otherwise", "54").lo == sm50_field("Tex", kB, "offset_mode").lo &&
                codegen_field("TEX", "if tex.rIndirectSrc >= 0", "38:37").lo == sm50_field("Tex", kL, "set_tex_lod_mode").lo &&
                sm50_field("Tex", "always", "set_tex_ndv").lo == 35 && sm50_field("Tex", "always", "z_cmpr").lo == 50);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.lod) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);   // per-pixel offsets are TLD4's
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  const bool aoffi = op.offset == Sm50TexOffset::AddOffI;
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Tex", kL));
    w.flag(sm50_field("Tex", kL, "offset_mode"), aoffi);
    w.field(sm50_field("Tex", kL, "set_tex_lod_mode"), static_cast<uint32_t>(op.lod));
  } else {
    w.opcode(kBoundOpcode);
    bound_index(w, op.tex);
    w.flag(sm50_field("Tex", kB, "offset_mode"), aoffi);
    w.field(sm50_field("Tex", kB, "set_tex_lod_mode"), static_cast<uint32_t>(op.lod));
  }
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm50_field("Tex", "always", "set_tex_ndv"), op.non_divergent);
  w.flag(sm50_field("Tex", "always", "z_cmpr"), op.z_cmpr);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Tld& op, InstructionBits* out) const {
  constexpr const char* kB = "tex is Bound(idx)";
  static_assert(sm50_opcode("Tld", kB) == codegen_opcode16("TLD", "otherwise") &&
                sm50_opcode("Tld", "tex is Bindless") == codegen_opcode16("TLD", "if tex.rIndirectSrc >= 0"));
  static_assert(sm50_field("Tld", kB, "idx").lo == kIndex.lo);
  Writer w(generation_, op.guard);
  // TLD fetches level zero or a given level only (bit 55), and takes immediate offsets only.
  if (op.lod != Sm50LodMode::Zero && op.lod != Sm50LodMode::Lod) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Tld", "tex is Bindless"));
  } else {
    w.opcode(sm50_opcode("Tld", kB));
    bound_index(w, op.tex);
  }
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm50_field("Tld", "always", "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  w.flag(sm50_field("Tld", "always", "is_ms"), op.multisample);
  w.flag(sm50_field("Tld", "always", "lod_mode == Lod"), op.lod == Sm50LodMode::Lod);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Tld4& op, InstructionBits* out) const {
  constexpr const char* kB = "tex is Bound(idx)";
  constexpr const char* kL = "tex is Bindless";
  static_assert(sm50_opcode("Tld4", kB) == codegen_opcode16("TLD4", "otherwise") &&
                sm50_opcode("Tld4", kL) == codegen_opcode16("TLD4", "if tex.rIndirectSrc >= 0"));
  static_assert(sm50_field("Tld4", kB, "comp").lo == codegen_field("TLD4", "otherwise", "57:56").lo &&
                sm50_field("Tld4", kL, "comp").lo == codegen_field("TLD4", "if tex.rIndirectSrc >= 0", "39:38").lo);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2 && op.component <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Tld4", kL));
    w.field(sm50_field("Tld4", kL, "offset_mode"), static_cast<uint32_t>(op.offset));
    w.field(sm50_field("Tld4", kL, "comp"), op.component);
  } else {
    w.opcode(sm50_opcode("Tld4", kB));
    bound_index(w, op.tex);
    w.field(sm50_field("Tld4", kB, "offset_mode"), static_cast<uint32_t>(op.offset));
    w.field(sm50_field("Tld4", kB, "comp"), op.component);
  }
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.at(sm50_field("Tld4", "always", "false").lo, 1, literal("Tld4", "always", "35"));
  w.flag(sm50_field("Tld4", "always", "z_cmpr"), op.z_cmpr);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Tmml& op, InstructionBits* out) const {
  static_assert(sm50_opcode("Tmml", "tex is Bound(idx)") == codegen_opcode16("TMML", "otherwise") &&
                sm50_opcode("Tmml", "tex is Bindless") == codegen_opcode16("TMML", "if tex.rIndirectSrc >= 0"));
  Writer w(generation_, op.guard);
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Tmml", "tex is Bindless"));
  } else {
    w.opcode(sm50_opcode("Tmml", "tex is Bound(idx)"));
    bound_index(w, op.tex);
  }
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm50_field("Tmml", "always", "set_tex_ndv"), op.non_divergent);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Txd& op, InstructionBits* out) const {
  static_assert(sm50_opcode("Txd", "tex is Bound(idx)") == codegen_opcode16("TXD", "otherwise") &&
                sm50_opcode("Txd", "tex is Bindless") == codegen_opcode16("TXD", "if tex.rIndirectSrc >= 0"));
  Writer w(generation_, op.guard);
  if (op.offset == Sm50TexOffset::PerPx) [[unlikely]] w.fail(Sm70Status::BadModifier);
  if (!w.require(static_cast<uint32_t>(op.offset) <= 2, Sm70Status::OutOfRange)) return w.finish(out);
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Txd", "tex is Bindless"));
  } else {
    w.opcode(sm50_opcode("Txd", "tex is Bound(idx)"));
    bound_index(w, op.tex);
  }
  sample_common(w, op.dst, op.src0, op.src1, op.dim, op.channel_mask, op.nodep);
  w.flag(sm50_field("Txd", "always", "offset_mode == AddOffI"), op.offset == Sm50TexOffset::AddOffI);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50Txq& op, InstructionBits* out) const {
  static_assert(sm50_opcode("Txq", "tex is Bound(idx)") == codegen_opcode16("TXQ", "otherwise") &&
                sm50_opcode("Txq", "tex is Bindless") == codegen_opcode16("TXQ", "if tex.rIndirectSrc >= 0"));
  static_assert(sm50_value("Txq", "always", "query", "Dimension") == uint32_t(Sm50TexQuery::Dimension) &&
                sm50_value("Txq", "always", "query", "TextureType") == uint32_t(Sm50TexQuery::TextureType) &&
                sm50_value("Txq", "always", "query", "SamplerPos") == uint32_t(Sm50TexQuery::SamplerPos) &&
                codegen_number("TXQ", "tex.query is TXQ_SAMPLE_POSITION", "-") == uint32_t(Sm50TexQuery::SamplerPos));
  Writer w(generation_, op.guard);
  const uint32_t query = static_cast<uint32_t>(op.query);
  if (!w.require((query == 1 || query == 2 || query == 5) && op.channel_mask != 0 && op.channel_mask <= 0xf, Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  if (!w.require(is_reg(op.src))) return w.finish(out);
  if (op.tex.bindless) {
    w.opcode(sm50_opcode("Txq", "tex is Bindless"));
  } else {
    w.opcode(sm50_opcode("Txq", "tex is Bound(idx)"));
    bound_index(w, op.tex);
  }
  w.dst_vec(kDst, op.dst, kMaskRegisters[op.channel_mask]);
  w.gpr(sm50_field("Txq", "always", "src").lo, op.src);
  w.field(sm50_field("Txq", "always", "query"), query);
  w.field(sm50_field("Txq", "always", "set_tex_channel_mask"), op.channel_mask);
  w.flag(sm50_field("Txq", "always", "nodep"), op.nodep);
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50SuLd& op, InstructionBits* out) const {
  static_assert(sm50_opcode("SuLd", "always") == codegen_opcode16("SULDx (shared field helper)") &&
                sm50_field("SuLd", "always", "set_ld_cache_op").lo == 24 && sm50_field("SuLd", "always", "dst").lo == kDst);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  w.opcode(sm50_opcode("SuLd", "always"));
  surface_access<true>(w, op.access, op.dim, op.coord, op.handle);
  if (!w.good()) return w.finish(out);
  w.dst_vec(kDst, op.dst, image_registers(op.access));
  w.field(sm50_field("SuLd", "always", "set_ld_cache_op"), static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50SuSt& op, InstructionBits* out) const {
  static_assert(sm50_opcode("SuSt", "always") == codegen_opcode16("SUSTx (shared field helper)") &&
                sm50_field("SuSt", "always", "set_st_cache_op").lo == 24 && sm50_field("SuSt", "always", "data").lo == kDst);
  Writer w(generation_, op.guard);
  if (!w.require(static_cast<uint32_t>(op.cache) <= 3, Sm70Status::OutOfRange)) return w.finish(out);
  if (!w.require(is_reg(op.data))) return w.finish(out);
  w.opcode(sm50_opcode("SuSt", "always"));
  surface_access<false>(w, op.access, op.dim, op.coord, op.handle);
  if (!w.good()) return w.finish(out);
  w.gpr_vec(kDst, op.data, image_registers(op.access));
  w.field(sm50_field("SuSt", "always", "set_st_cache_op"), static_cast<uint32_t>(op.cache));
  return w.finish(out);
}

Sm50Status Sm50Encoder::encode(const Sm50SuAtom& op, InstructionBits* out) const {
  constexpr uint32_t kCasOpcode = sm50_opcode("SuAtom", "if let CmpExch(cmp_src) = atom_op");
  constexpr uint32_t kOpcode = sm50_opcode("SuAtom", "otherwise");
  constexpr const char* kSuRed = "SUREDx (shared field helper)";
  static_assert(kCasOpcode == codegen_opcode16(kSuRed, "if subOp == ATOM_CAS") && kOpcode == codegen_opcode16(kSuRed, "otherwise"));
  constexpr BitRange kOp = sm50_field("SuAtom", "otherwise", "set_atom_op");
  constexpr BitRange kType = sm50_field("SuAtom", "always", "atom_type");
  static_assert(kOp.lo == codegen_field(kSuRed, "always", "32:29").lo && kType.lo == codegen_field(kSuRed, "always", "38:36").lo &&
                codegen_number(kSuRed, "if subOp == ATOM_CAS", "-") == 0);
  constexpr BitRange kBinaryFlag = sm50_field_at("SuAtom", "always", "52", "true");
  Writer w(generation_, op.guard);
  const bool cas = op.op == Sm70AtomOp::CmpExch;
  const bool wide = op.type == Sm70AtomType::U64 || op.type == Sm70AtomType::I64;
  if (!w.require(static_cast<uint32_t>(op.op) <= static_cast<uint32_t>(Sm70AtomOp::CmpExch) &&
                 static_cast<uint32_t>(op.dim) <= static_cast<uint32_t>(Sm70ImageDim::D3), Sm70Status::OutOfRange)) {
    return w.finish(out);
  }
  const uint32_t type = surface_atom_type(op.type);
  if (type > 7 || (op.type == Sm70AtomType::F32 && op.op != Sm70AtomOp::Add)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (cas && op.dst.none) [[unlikely]] w.fail(Sm70Status::BadOperand);
  // The immediate handle slot (48:36) would cover the type at 38:36: only a register handle.
  if (!is_reg(op.data) || !is_reg(op.coord) || !is_reg(op.handle)) [[unlikely]] w.fail(Sm70Status::BadOperand);
  if (!w.good()) return w.finish(out);
  if (cas) {
    w.opcode(kCasOpcode);
  } else {
    w.opcode(kOpcode);
    w.field(kOp, static_cast<uint32_t>(op.op));
  }
  w.field(sm50_field("SuAtom", "always", "set_image_dim"), static_cast<uint32_t>(op.dim));
  w.field(kType, type);
  w.field(kBinaryFlag, literal("SuAtom", "always", "52"));
  w.dst_vec(sm50_field("SuAtom", "always", "dst").lo, op.dst, wide ? 2 : 1);
  w.gpr_vec(sm50_field("SuAtom", "always", "data").lo, op.data, (wide ? 2 : 1) * (cas ? 2 : 1));
  w.gpr(sm50_field("SuAtom", "always", "coord").lo, op.coord);
  w.gpr(sm50_field("SuAtom", "always", "handle").lo, op.handle);
  return w.finish(out);
}

}  // namespace hardware::nv_isa
