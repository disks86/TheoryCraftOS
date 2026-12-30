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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUsc.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

using namespace usc_isa;
using gcn::TgsiFile;
using gcn::TgsiOp;

namespace {

// Float bit patterns (the kernel computes no floating point).
constexpr uint32_t kF32One = 0x3F800000u, kF32NegZero = 0x80000000u, kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kF32Half = 0x3F000000u, kF32Quarter = 0x3E800000u, kF32InvTwoPi = 0x3E22F983u, kF32TwoPi = 0x40C90FDBu;
constexpr uint32_t kF32Neg2Pow23 = 0xCB000000u;
constexpr uint32_t kF32Unorm8Scale = 0x437F0000u;   // 255.0f
constexpr uint32_t kMaxColourTargets = 8;
// sin(u) = u * (c0 + c1 u^2 + ... + c7 u^14), ck = (-1)^k / (2k + 1)!: the Taylor series, accurate to 1e-6 for |u| <= pi.
constexpr uint32_t kSinCoefficients[8] = {0x3F800000u, 0xBE2AAAABu, 0x3C088889u, 0xB9500D01u, 0x3638EF1Du, 0xB2D7322Bu, 0x2F309231u, 0xAB573F9Fu};

// Special constant registers (the SC bank, regbank special).
constexpr uint16_t kScZero = 0, kScIntOne = 1, kScFloatOne = 64, kScNegZero = 141, kScAllOnes = 143;
// Pixel output registers in the special bank: pixout0..3, pixout4..7.
constexpr uint16_t pixout_register(uint32_t n) { return static_cast<uint16_t>(n < 4 ? static_cast<uint32_t>(Sr::kPixout0) + n : static_cast<uint32_t>(Sr::kPixout4) + n - 4); }
constexpr uint32_t kPixelOutputRegisters = 8;

constexpr uint32_t kMaxLiterals = 64;
constexpr uint32_t kMaxNesting = 64;   // IF levels (one bit each in Translator::else_seen_)
constexpr uint32_t kNone = 0xFFFFFFFFu;

// Vertex input formats (UscVertexFormat, numbered as graphics::VertexFormat).
enum class VType : uint8_t { Float, Unorm8, Snorm8, Uint8, Sint8, Unorm16, Snorm16, Uint16, Sint16, Half, Uint32, Sint32 };
constexpr uint32_t kFirstPacked = static_cast<uint32_t>(UscVertexFormat::Bgra8Unorm);
constexpr bool vertex_packed(UscVertexFormat f) { return static_cast<uint32_t>(f) >= kFirstPacked; }
constexpr VType vertex_type(UscVertexFormat f) { return vertex_packed(f) ? VType::Unorm8 : static_cast<VType>(static_cast<uint32_t>(f) / 4); }
constexpr uint32_t vertex_components(UscVertexFormat f) {
  if (f == UscVertexFormat::Rg11B10Float || f == UscVertexFormat::Bgrx8Unorm) return 3;
  return vertex_packed(f) ? 4 : static_cast<uint32_t>(f) % 4 + 1;
}
constexpr bool vertex_integer(UscVertexFormat f) {
  if (f == UscVertexFormat::Rgb10A2Uint) return true;
  if (vertex_packed(f)) return false;
  const VType t = vertex_type(f);
  return t == VType::Uint8 || t == VType::Sint8 || t == VType::Uint16 || t == VType::Sint16 || t == VType::Uint32 || t == VType::Sint32;
}
// Whether the program converts the input (everything but 32-bit floats and integers, which are read where the PDS put them).
constexpr bool vertex_converts(UscVertexFormat f) {
  if (vertex_packed(f)) return true;
  const VType t = vertex_type(f);
  return t != VType::Float && t != VType::Uint32 && t != VType::Sint32;
}
constexpr uint32_t vertex_field_bits(VType t) {
  switch (t) {
    case VType::Unorm8: case VType::Snorm8: case VType::Uint8: case VType::Sint8: return 8;
    case VType::Unorm16: case VType::Snorm16: case VType::Uint16: case VType::Sint16: case VType::Half: return 16;
    default: return 32;
  }
}
// The divisors of the normalised fields as floats, and their reciprocals rounded to nearest (2^n - 1 for unorm, 2^(n-1) - 1 for snorm).
struct NormDivisor {
  uint32_t bits;
  uint32_t divisor, reciprocal;
};
constexpr NormDivisor kUnormDivisors[] = {{2, 0x40400000u, 0x3EAAAAABu}, {8, 0x437F0000u, 0x3B808081u}, {10, 0x447FC000u, 0x3A802008u},
                                          {16, 0x477FFF00u, 0x37800080u}};
constexpr NormDivisor kSnormDivisors[] = {{8, 0x42FE0000u, 0x3C010204u}, {16, 0x46FFFE00u, 0x38000100u}};
constexpr uint32_t kF32NegOne = 0xBF800000u;
constexpr uint32_t kF32Rebias = 112u << 23;   // (127 - 15) << 23: a 5-bit exponent of bias 15 moved to the bias 127 of binary32

// An operand: a register and the source modifiers asked for (absolute value first, then negation).
struct Opnd {
  Regbank bank = Regbank::kSpecial;
  uint16_t index = 0;
  bool neg = false, abs = false;
  bool valid = false;
};
constexpr Opnd make_reg(Regbank bank, uint32_t index) {
  Opnd o;
  o.bank = bank;
  o.index = static_cast<uint16_t>(index);
  o.valid = true;
  return o;
}
constexpr Opnd negated(Opnd o) { o.neg = !o.neg; return o; }
constexpr Opnd absolute(Opnd o) { o.abs = true; o.neg = false; return o; }
constexpr bool has_modifiers(const Opnd& o) { return o.neg || o.abs; }
constexpr bool is_shared(const Opnd& o) { return o.bank == Regbank::kShared; }

// ---- one instruction group, before encoding -----------------------------------------------------------------------------------------------

struct PartSpec {
  bool present = false;
  BitSet set = BitSet::kMain;
  uint32_t variant = 0;
  static constexpr uint32_t kMaxValues = 20;   // the most free fields of a variant the backend emits (smp_extabc: 18)
  UscValue values[kMaxValues];
  uint32_t count = 0;
  bool overflow = false;                       // a value past kMaxValues was dropped: the group is not encoded
  void add(UscValue v) {
    if (count >= kMaxValues) [[unlikely]] {
      overflow = true;
      return;
    }
    values[count++] = v;
  }
};

struct Spec {
  UscGroupKind kind = UscGroupKind::Main;
  PartSpec phase[kUscPhases];
  Opnd src[6];
  bool mux = false;
  Is0Sel is0 = Is0Sel::kS0;
  Is1Sel is1 = Is1Sel::kFt0;
  Is2Sel is2 = Is2Sel::kFt1;
  Is3Sel is3 = Is3Sel::kFt0;
  Is4Sel is4 = Is4Sel::kFt0;
  Is5Sel is5 = Is5Sel::kFt0;
  Opnd w0;
  bool end = false;
  uint32_t miscctl = 0;
  Ctrlop ctrlop = Ctrlop::kNop;
  Cc cc = Cc::kE1Zx;   // run when the instance's execute flag Pe is set (ExZx: whatever Pe holds)
};

// The source-block forms (PowerVrRogue.UscIsa.md bit set src) by the fields each slot uses, in the table's order: the first that holds
// the operands is the shortest.
constexpr uint8_t kNoField = 0xFF;
struct SrcForm {
  SrcVariant variant;
  bool upper;
  uint8_t slots;
  uint8_t sb[3], s[3];
  uint8_t mux;
};
constexpr uint8_t f(SrcField x) { return static_cast<uint8_t>(x); }
constexpr SrcForm kSrcForms[] = {
    {SrcVariant::k1lo1b6i, false, 1, {f(SrcField::kSbA1bitB0), kNoField, kNoField}, {f(SrcField::kSA6bitB0), kNoField, kNoField}, kNoField},
    {SrcVariant::k1lo3b11i2m, false, 1, {f(SrcField::kSbA3bitB1), kNoField, kNoField}, {f(SrcField::kSA11bitB2), kNoField, kNoField},
     f(SrcField::kMux2bitB1)},
    {SrcVariant::k2lo1b6i1b5i, false, 2, {f(SrcField::kSbA1bitB0), f(SrcField::kSbB1bitB1), kNoField},
     {f(SrcField::kSA6bitB0), f(SrcField::kSB5bitB1), kNoField}, kNoField},
    {SrcVariant::k2lo2b7i2b7i2m, false, 2, {f(SrcField::kSbA2bitB2), f(SrcField::kSbB2bitB2), kNoField},
     {f(SrcField::kSA7bitB2), f(SrcField::kSB7bitB2), kNoField}, f(SrcField::kMux2bitB2)},
    {SrcVariant::k2lo3b11i2b8i3m, false, 2, {f(SrcField::kSbA3bitB3), f(SrcField::kSbB2bitB2), kNoField},
     {f(SrcField::kSA11bitB3), f(SrcField::kSB8bitB3), kNoField}, f(SrcField::kMux3bitB3)},
    {SrcVariant::k3lo2b7i2b7i2b6i2m, false, 3, {f(SrcField::kSbA2bitB2), f(SrcField::kSbB2bitB2), f(SrcField::kSbC2bitB3)},
     {f(SrcField::kSA7bitB2), f(SrcField::kSB7bitB2), f(SrcField::kSC6bitB3)}, f(SrcField::kMux2bitB2)},
    {SrcVariant::k3lo3b8i2b8i3b8i3m, false, 3, {f(SrcField::kSbA3bitB4), f(SrcField::kSbB2bitB2), f(SrcField::kSbC3bitB4)},
     {f(SrcField::kSA8bitB4), f(SrcField::kSB8bitB4), f(SrcField::kSC8bitB4)}, f(SrcField::kMux3bitB4)},
    {SrcVariant::k3lo3b11i2b8i3b11i3m, false, 3, {f(SrcField::kSbA3bitB4), f(SrcField::kSbB2bitB2), f(SrcField::kSbC3bitB4)},
     {f(SrcField::kSA11bitB5), f(SrcField::kSB8bitB4), f(SrcField::kSC11bitB5)}, f(SrcField::kMux3bitB4)},
    {SrcVariant::k1up1b6i, true, 1, {f(SrcField::kSbA1bitB0), kNoField, kNoField}, {f(SrcField::kSA6bitB0), kNoField, kNoField}, kNoField},
    {SrcVariant::k1up3b11i, true, 1, {f(SrcField::kSbA3bitB1), kNoField, kNoField}, {f(SrcField::kSA11bitB2), kNoField, kNoField}, kNoField},
    {SrcVariant::k2up1b6i1b5i, true, 2, {f(SrcField::kSbA1bitB0), f(SrcField::kSbB1bitB1), kNoField},
     {f(SrcField::kSA6bitB0), f(SrcField::kSB5bitB1), kNoField}, kNoField},
    {SrcVariant::k2up2b7i2b7i, true, 2, {f(SrcField::kSbA2bitB2), f(SrcField::kSbB2bitB2), kNoField},
     {f(SrcField::kSA7bitB2), f(SrcField::kSB7bitB2), kNoField}, kNoField},
    {SrcVariant::k2up3b11i2b8i, true, 2, {f(SrcField::kSbA3bitB3), f(SrcField::kSbB2bitB2), kNoField},
     {f(SrcField::kSA11bitB3), f(SrcField::kSB8bitB3), kNoField}, kNoField},
    {SrcVariant::k3up2b7i2b7i2b6i, true, 3, {f(SrcField::kSbA2bitB2), f(SrcField::kSbB2bitB2), f(SrcField::kSbC2bitB3)},
     {f(SrcField::kSA7bitB2), f(SrcField::kSB7bitB2), f(SrcField::kSC6bitB3)}, kNoField},
    {SrcVariant::k3up3b8i2b8i2b8i, true, 3, {f(SrcField::kSbA3bitB4), f(SrcField::kSbB2bitB2), f(SrcField::kSbC2bitB3)},
     {f(SrcField::kSA8bitB4), f(SrcField::kSB8bitB4), f(SrcField::kSC8bitB4)}, kNoField},
    {SrcVariant::k3up3b11i2b8i2b8i, true, 3, {f(SrcField::kSbA3bitB4), f(SrcField::kSbB2bitB2), f(SrcField::kSbC2bitB3)},
     {f(SrcField::kSA11bitB5), f(SrcField::kSB8bitB4), f(SrcField::kSC8bitB4)}, kNoField},
};

constexpr uint32_t bits_needed(uint32_t v) { return v == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(v)); }
bool fits(uint8_t field, uint32_t value) { return bits_needed(value) <= usc_fields(BitSet::kSrc)[field].bits; }

// The source block of one triple (S0-S2 or S3-S5); no bytes when nothing in it is used.
[[nodiscard]] bool pack_sources(const Spec& spec, bool upper, UscPart* out) {
  *out = UscPart{};
  const uint32_t base = upper ? 3 : 0;
  const bool mux = !upper && spec.mux;
  uint32_t highest = 0;
  for (uint32_t k = 0; k < 3; ++k) {
    if (spec.src[base + k].valid) highest = k + 1;
  }
  if (highest == 0 && !mux) return true;
  for (const SrcForm& form : kSrcForms) {
    if (form.upper != upper || form.slots < highest) continue;
    if (mux && (form.mux == kNoField || !fits(form.mux, static_cast<uint32_t>(spec.is0)))) continue;
    bool ok = true;
    for (uint32_t k = 0; k < form.slots && ok; ++k) {
      const Opnd& o = spec.src[base + k];
      if (!o.valid) continue;
      ok = fits(form.sb[k], static_cast<uint32_t>(o.bank)) && fits(form.s[k], o.index);
    }
    if (!ok) continue;
    UscValue values[7];
    uint32_t n = 0;
    for (uint32_t k = 0; k < form.slots; ++k) {
      const Opnd& o = spec.src[base + k];
      values[n++] = UscValue{form.sb[k], o.valid ? static_cast<uint32_t>(o.bank) : 0u};
      values[n++] = UscValue{form.s[k], o.valid ? o.index : 0u};
    }
    if (form.mux != kNoField) values[n++] = UscValue{form.mux, mux ? static_cast<uint32_t>(spec.is0) : 0u};
    return usc_pack(BitSet::kSrc, form.variant, ArrayView<const UscValue>(values, n), out) == UscStatus::Ok;
  }
  return false;
}

[[nodiscard]] bool pack_destination(const Opnd& w0, UscPart* out) {
  *out = UscPart{};
  if (!w0.valid) return true;
  const uint32_t bank = static_cast<uint32_t>(w0.bank);
  if (bank < 2 && w0.index < 64) {
    const UscValue v[] = {usc_value(DstField::kDbN1bitB0, bank), usc_value(DstField::kDN6bitB0, static_cast<uint32_t>(w0.index))};
    return usc_pack(BitSet::kDst, DstVariant::k11b6i, ArrayView<const UscValue>(v), out) == UscStatus::Ok;
  }
  const UscValue v[] = {usc_value(DstField::kDbN3bitB1, bank), usc_value(DstField::kDN11bitB1, static_cast<uint32_t>(w0.index))};
  return usc_pack(BitSet::kDst, DstVariant::k13b11i, ArrayView<const UscValue>(v), out) == UscStatus::Ok;
}

[[nodiscard]] bool build_group(const Spec& spec, UscGroup* g) {
  *g = UscGroup{};
  g->kind = spec.kind;
  g->w0p = spec.w0.valid;
  g->end = spec.end;
  g->miscctl = spec.miscctl;
  g->ctrlop = spec.ctrlop;
  g->cc = spec.cc;
  for (uint32_t p = 0; p < kUscPhases; ++p) {
    const PartSpec& part = spec.phase[p];
    if (!part.present) continue;
    g->phase_present[p] = true;
    if (part.overflow) [[unlikely]] return false;
    if (usc_pack(part.set, part.variant, ArrayView<const UscValue>(part.values, part.count), &g->phases[p]) != UscStatus::Ok) [[unlikely]]
      return false;
  }
  if (!pack_sources(spec, false, &g->lower_sources) || !pack_sources(spec, true, &g->upper_sources)) [[unlikely]] return false;
  if (spec.kind == UscGroupKind::Main) {
    const UscValue iss[] = {usc_value(IssField::kIs5, spec.is5), usc_value(IssField::kIs4, spec.is4), usc_value(IssField::kIs3, spec.is3),
                            usc_value(IssField::kIs2, spec.is2), usc_value(IssField::kIs1, spec.is1)};
    if (usc_pack(BitSet::kIss, IssVariant::kIss, ArrayView<const UscValue>(iss), &g->iss) != UscStatus::Ok) [[unlikely]] return false;
  }
  return pack_destination(spec.w0, &g->destinations);
}

// Phase-0 / phase-1 bypass with the operand's modifiers (main sngl byp).
void set_bypass(PartSpec* part, const Opnd& a) {
  part->present = true;
  part->set = BitSet::kMain;
  part->count = 0;
  if (has_modifiers(a)) {
    part->variant = static_cast<uint32_t>(MainVariant::kSnglExt);
    part->add(usc_value(MainField::kSnglOp, SnglOp::kByp));
    part->add(usc_value(MainField::kS0negSngl, a.neg ? 1u : 0u));
    part->add(usc_value(MainField::kS0absSngl, a.abs ? 1u : 0u));
  } else {
    part->variant = static_cast<uint32_t>(MainVariant::kSngl);
    part->add(usc_value(MainField::kSnglOp, SnglOp::kByp));
  }
}

// A phase-2 test: the short form for an F32 test of z..ne without the phase-2 end flag, else the extended one.
void set_test(PartSpec* part, TstOp op, TstType type, bool p2end, bool pwen = false) {
  part->present = true;
  part->set = BitSet::kMain;
  part->count = 0;
  if (type == TstType::kF32 && static_cast<uint32_t>(op) <= static_cast<uint32_t>(TstOp::kNe) && !p2end) {
    part->variant = static_cast<uint32_t>(MainVariant::kTst);
    part->add(usc_value(MainField::kTstOp3bit, op));
    part->add(usc_value(MainField::kPwenTst, pwen ? 1u : 0u));
  } else {
    part->variant = static_cast<uint32_t>(MainVariant::kTstExt);
    part->add(usc_value(MainField::kTstOp4bit, op));
    part->add(usc_value(MainField::kPwenTst, pwen ? 1u : 0u));
    part->add(usc_value(MainField::kTstType, type));
    part->add(usc_value(MainField::kP2endTst, p2end ? 1u : 0u));
    part->add(usc_value(MainField::kTstElem, 0u));
  }
}

void set_movc(PartSpec* part, Movw01 w0_when_true) {
  part->present = true;
  part->set = BitSet::kMain;
  part->variant = static_cast<uint32_t>(MainVariant::kMovc);
  part->count = 0;
  part->add(usc_value(MainField::kMovw1, Movw01::kFt0));
  part->add(usc_value(MainField::kMovw0, w0_when_true));
}

// Bitwise phase 0 that only passes S2 through to FT2 (count, bit mask and first shift bypassed; FT3 counts S2, unused).
void set_bitwise_pass_s2(PartSpec* part) {
  part->present = true;
  part->set = BitSet::kBitwise;
  part->variant = static_cast<uint32_t>(BitwiseVariant::kPhase0Src);
  part->count = 0;
  part->add(usc_value(BitwiseField::kCountSrc, CountSrc::kS2));
  part->add(usc_value(BitwiseField::kCountOp, CountOp::kByp));
  part->add(usc_value(BitwiseField::kBitmaskSrcOp, BitmaskSrcOp::kByp));
  part->add(usc_value(BitwiseField::kShift1Op, Shift1Op::kByp));
}

// Bitwise phase 1: FT4 = FT2 op S3, neither operand masked by FT1.
void set_bitwise_logical(PartSpec* part, LogicalOp op) {
  part->present = true;
  part->set = BitSet::kBitwise;
  part->variant = static_cast<uint32_t>(BitwiseVariant::kPhase1);
  part->count = 0;
  part->add(usc_value(BitwiseField::kMskb, 0u));
  part->add(usc_value(BitwiseField::kMska, 0u));
  part->add(usc_value(BitwiseField::kLogicalOp, op));
}

// Bitwise phase 2: FT5 = FT4 shifted by S4, no predicate write (the bit test's fields are left at zero).
void set_bitwise_shift(PartSpec* part, Shift2Op op) {
  part->present = true;
  part->set = BitSet::kBitwise;
  part->variant = static_cast<uint32_t>(BitwiseVariant::kPhase2);
  part->count = 0;
  part->add(usc_value(BitwiseField::kPwen, 0u));
  part->add(usc_value(BitwiseField::kTstSrc, BwTstSrc::kFt5));
  part->add(usc_value(BitwiseField::kTstOp, BwTstOp::kZ));
  part->add(usc_value(BitwiseField::kShift2Op, op));
}

enum class Fail : uint8_t { None, Unsupported, TooLarge, OutOfMemory, Parse, Internal };

// ---- the translator -----------------------------------------------------------------------------------------------------------------------

class Translator {
 public:
  Translator(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options, const UscColourFormat* formats,
             const UscVertexFormat* inputs, uint32_t added_point_size, ArrayView<const gpu::ShaderLink> flat_outputs, gpu::ShaderBinary& out)
      : allocator_(allocator), p_(program), options_(options), formats_(formats), inputs_(inputs), added_point_size_(added_point_size),
        flat_outputs_(flat_outputs), out_(out), groups_(allocator) {}

  [[nodiscard]] gpu::ShaderError run();

 private:
  // Failure, with the static message and the TGSI line.
  bool fail(Fail kind, const char* message) {
    if (fail_ == Fail::None) {
      fail_ = kind;
      out_.message = message;
      out_.line = line_;
    }
    return false;
  }

  bool emit(const Spec& spec);
  [[nodiscard]] bool layout();
  [[nodiscard]] bool prologue();
  [[nodiscard]] bool epilogue();
  [[nodiscard]] bool translate(const gcn::TgsiInst& inst);
  [[nodiscard]] bool finish();

  // Operands.
  Opnd scratch() {
    if (scratch_used_ >= kUscScratchRegisters) {
      fail(Fail::TooLarge, "the expansion needs more scratch registers than the backend keeps");
      return make_reg(Regbank::kTemp, scratch_base_);
    }
    return make_reg(Regbank::kTemp, scratch_base_ + scratch_used_++);
  }
  Opnd constant(uint32_t bits);
  [[nodiscard]] bool fetch(const gcn::TgsiSrc& s, uint32_t component, Opnd* out);
  [[nodiscard]] bool target(const gcn::TgsiDst& d, uint32_t component, Opnd* out);

  // Scalar operations: d is a temporary or a pixel output register without modifiers.
  bool mov(const Opnd& d, const Opnd& a);
  bool add(const Opnd& d, Opnd a, Opnd b, bool sat = false);
  bool mul(const Opnd& d, Opnd a, Opnd b);
  bool mad(const Opnd& d, Opnd a, Opnd b, Opnd c);
  bool floor(const Opnd& d, const Opnd& a);
  bool ceil(const Opnd& d, const Opnd& a);
  bool complex(const Opnd& d, SnglOp op, const Opnd& a);
  bool minmax(const Opnd& d, Opnd a, Opnd b, TstType type, bool max);
  bool select(const Opnd& d, Opnd cond, TstOp op, TstType type, Opnd when_true, Opnd when_false);
  bool compare(const Opnd& d, Opnd a, Opnd b, TstOp op, TstType type, uint16_t true_constant);
  bool imadd(const Opnd& d, Opnd a, Opnd b, Opnd c, bool is_signed);
  bool umul_hi(const Opnd& d, Opnd a, Opnd b);
  bool logical(const Opnd& d, Opnd a, Opnd b, LogicalOp op);
  bool shift(const Opnd& d, Opnd a, Opnd amount, Shift2Op op);
  bool pack(const Opnd& d, const Opnd& a, PckFormat format);
  bool unpack(const Opnd& d, Opnd a, PckFormat format);
  bool sin_cos(const Opnd& d, const Opnd& x, bool cosine);
  bool round_even(const Opnd& d, const Opnd& x);
  bool trunc(const Opnd& d, const Opnd& x);
  bool sign(const Opnd& d, const Opnd& x);
  bool uvsw(uint32_t address, const Opnd& value, bool last);
  bool wdf();
  // Vertex inputs (compile_vertex): the conversion of IN[i] from its memory format into its four temporaries.
  [[nodiscard]] bool convert_input(uint32_t input);
  bool field(const Opnd& d, const Opnd& raw, uint32_t offset, uint32_t bits, bool is_signed);
  bool divide_exact(const Opnd& d, const Opnd& x, uint32_t divisor_bits, uint32_t reciprocal_bits);
  bool small_float(const Opnd& d, const Opnd& magnitude, uint32_t mantissa_bits);
  // TEX / TXB / TXL: one SMP backend group, WDF, then the moves to the destination.
  bool texture(const gcn::TgsiInst& inst);
  // Conditional execution (UscSemantics section 9): IF / UIF, ELSE, ENDIF on the execution-mask counter.
  bool branch_if(const gcn::TgsiSrc& src, bool integer);
  bool cnd(Cndinst instruction, Pcnd condition);

  // Operands without modifiers (copied when they have some), and out of the shared bank where a slot cannot read it.
  Opnd plain(const Opnd& a);
  Opnd plain_int(const Opnd& a);
  Opnd unshared(const Opnd& a);

  allocators::IAllocator& allocator_;
  const gcn::TgsiShader& p_;
  const gpu::ShaderOptions& options_;
  const UscColourFormat* formats_;   // kMaxColourTargets entries
  const UscVertexFormat* inputs_;    // gcn::TgsiShader::kMaxInputs entries
  uint32_t added_point_size_;        // vertex: the point size written in place of the program's (float bits), kNone for the program's own
  ArrayView<const gpu::ShaderLink> flat_outputs_;   // vertex: the outputs (by semantic and index) laid out after the others
  gpu::ShaderBinary& out_;
  List<UscGroup> groups_;
  Fail fail_ = Fail::None;
  uint32_t line_ = 0;

  // Register layout.
  uint32_t out_base_ = 0, in_base_ = 0, scratch_base_ = 0, temporaries_ = 0;
  uint32_t scratch_used_ = 0;
  uint32_t imm_base_ = 0, literal_base_ = 0;
  uint32_t literals_[kMaxLiterals] = {};
  uint32_t literal_count_ = 0;
  // Outputs written, inputs read.
  uint32_t outputs_written_ = 0;
  uint32_t constant_rows_ = 0;
  uint32_t attributes_ = 0;
  uint32_t converted_ = 0;   // vertex: bit i, IN[i] is converted into its temporaries by the prologue
  // Varying slots: per input (fragment) or output (vertex), kNone for none.
  uint32_t slot_[gcn::TgsiShader::kMaxOutputs] = {};
  uint32_t slots_ = 0;
  uint32_t flat_slots_ = 0;   // vertex: the last flat_slots_ slots are the outputs flat_outputs_ names
  uint32_t point_size_output_ = kNone;
  bool point_size_ = false;   // vertex: the UVS has a point size (the program's PSIZE output or added_point_size_)
  uint32_t depth_output_ = kNone;   // fragment: the POSITION output whose z is the depth fed back through DEPTHF
  bool perspective_ = false;
  // Fragment: the POSITION input (kNone without one), the components the program may read (bit c, from every swizzle that names it), and
  // the coefficient set its z is iterated into (kNone when z is not read).
  uint32_t position_input_ = kNone;
  uint32_t position_reads_ = 0;
  uint32_t z_set_ = kNone;
  // Conditional execution: the temporary holding the instance's mask count (kNone without IF / UIF), the IF nesting depth and, per level,
  // whether its ELSE was seen (bit n for depth n + 1).
  uint32_t mask_register_ = kNone;
  uint32_t depth_ = 0;
  uint64_t else_seen_ = 0;
  // Textures: the shared register of each sampled SAMP's state block (kNone when it is not sampled), the samplers sampled, the blocks.
  uint32_t texture_base_[gcn::TgsiShader::kMaxSamplers] = {};
  uint32_t samplers_used_ = 0;
  uint32_t texture_first_ = kNone, texture_count_ = 0;
};

bool Translator::emit(const Spec& spec) {
  if (fail_ != Fail::None) return false;
  UscGroup g;
  if (!build_group(spec, &g)) [[unlikely]] return fail(Fail::Internal, "an instruction group could not be encoded");
  if (!groups_.push_back(g)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
  return true;
}

Opnd Translator::constant(uint32_t bits) {
  switch (bits) {
    case 0: return make_reg(Regbank::kSpecial, kScZero);
    case 1: return make_reg(Regbank::kSpecial, kScIntOne);
    case kF32One: return make_reg(Regbank::kSpecial, kScFloatOne);
    case kF32NegZero: return make_reg(Regbank::kSpecial, kScNegZero);
    case kAllOnes: return make_reg(Regbank::kSpecial, kScAllOnes);
    default: break;
  }
  for (uint32_t i = 0; i < literal_count_; ++i) {
    if (literals_[i] == bits) return make_reg(Regbank::kShared, literal_base_ + i);
  }
  if (literal_count_ >= kMaxLiterals || literal_base_ + literal_count_ >= kUscSharedRegisters) [[unlikely]] {
    fail(Fail::TooLarge, "more literal constants than the shared registers hold");
    return make_reg(Regbank::kSpecial, kScZero);
  }
  literals_[literal_count_] = bits;
  return make_reg(Regbank::kShared, literal_base_ + literal_count_++);
}

bool Translator::fetch(const gcn::TgsiSrc& s, uint32_t component, Opnd* out) {
  const uint32_t c = s.swizzle[component & 3] & 3;
  Opnd o;
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= p_.temps) [[unlikely]] return fail(Fail::Parse, "TEMP index past its declaration");
      o = make_reg(Regbank::kTemp, 4u * s.index + c);
      break;
    case TgsiFile::In:
      if (s.index >= p_.inputs) [[unlikely]] return fail(Fail::Parse, "IN index past its declaration");
      if (p_.fragment) {
        if (slot_[s.index] == kNone && s.index != position_input_) [[unlikely]]
          return fail(Fail::Unsupported, "the fragment face input is not translated yet");
        o = make_reg(Regbank::kTemp, in_base_ + 4u * s.index + c);
      } else {
        attributes_ |= 1u << s.index;
        const UscVertexFormat f = inputs_[s.index];
        if (c >= vertex_components(f)) {
          // A component the format does not have: 0, the fourth 1 (an integer format's integer 1).
          o = constant(c < 3 ? 0u : vertex_integer(f) ? 1u : kF32One);
        } else if (converted_ & (1u << s.index)) {
          o = make_reg(Regbank::kTemp, in_base_ + 4u * s.index + c);
        } else {
          o = make_reg(Regbank::kVtxin, 4u * s.index + c);
        }
      }
      break;
    case TgsiFile::Const:
      if (s.index >= p_.consts) [[unlikely]] return fail(Fail::Parse, "CONST index past its declaration");
      o = make_reg(Regbank::kShared, 4u * s.index + c);
      if (s.index + 1u > constant_rows_) constant_rows_ = s.index + 1u;
      break;
    case TgsiFile::Imm:
      if (s.index >= p_.immediates.count()) [[unlikely]] return fail(Fail::Parse, "IMM index past its declaration");
      o = make_reg(Regbank::kShared, imm_base_ + 4u * s.index + c);
      break;
    case TgsiFile::Out:
      if (s.index >= p_.outputs) [[unlikely]] return fail(Fail::Parse, "OUT index past its declaration");
      o = make_reg(Regbank::kTemp, out_base_ + 4u * s.index + c);
      break;
    default:
      return fail(Fail::Parse, "a source of an unknown register file");
  }
  o.abs = s.absolute;
  o.neg = s.negate;
  *out = o;
  return true;
}

bool Translator::target(const gcn::TgsiDst& d, uint32_t component, Opnd* out) {
  switch (d.file) {
    case TgsiFile::Temp:
      if (d.index >= p_.temps) [[unlikely]] return fail(Fail::Parse, "TEMP index past its declaration");
      *out = make_reg(Regbank::kTemp, 4u * d.index + component);
      return true;
    case TgsiFile::Out:
      if (d.index >= p_.outputs) [[unlikely]] return fail(Fail::Parse, "OUT index past its declaration");
      outputs_written_ |= 1u << d.index;
      *out = make_reg(Regbank::kTemp, out_base_ + 4u * d.index + component);
      return true;
    default:
      return fail(Fail::Parse, "a destination that is not TEMP or OUT");
  }
}

// ---- scalar operations ----------------------------------------------------------------------------------------------------------------------

Opnd Translator::plain(const Opnd& a) {
  if (!has_modifiers(a)) return a;
  const Opnd t = scratch();
  mov(t, a);
  return t;
}

Opnd Translator::plain_int(const Opnd& a) {
  if (!has_modifiers(a)) return a;
  const Opnd t = scratch();
  imadd(t, a, constant(1), constant(0), true);
  return t;
}

Opnd Translator::unshared(const Opnd& a) {
  if (!is_shared(a)) return a;
  const Opnd t = scratch();
  mov(t, a);
  return t;
}

bool Translator::mov(const Opnd& d, const Opnd& a) {
  Spec s;
  set_bypass(&s.phase[0], a);
  s.src[0] = a;
  s.src[0].neg = s.src[0].abs = false;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::add(const Opnd& d, Opnd a, Opnd b, bool sat) {
  // S1 has only the absolute-value modifier and cannot read the shared bank: put the other operand there when it can go.
  if ((b.neg || is_shared(b)) && !a.neg && !is_shared(a)) {
    const Opnd t = a;
    a = b;
    b = t;
  }
  if (b.neg) {
    // a + (-b) with both negated: a * 1.0 + b in the multiply-add, which negates every source.
    Spec s;
    PartSpec& part = s.phase[0];
    part.present = true;
    part.variant = static_cast<uint32_t>(MainVariant::kFmadExt);
    part.add(usc_value(MainField::kS0negFma, a.neg ? 1u : 0u));
    part.add(usc_value(MainField::kS0absFma, a.abs ? 1u : 0u));
    part.add(usc_value(MainField::kS2negFma, b.neg ? 1u : 0u));
    part.add(usc_value(MainField::kSatFma, sat ? 1u : 0u));
    part.add(usc_value(MainField::kLpFma, 0u));
    part.add(usc_value(MainField::kS1absFma, 0u));
    part.add(usc_value(MainField::kS1negFma, 0u));
    part.add(usc_value(MainField::kS2flrFma, 0u));
    part.add(usc_value(MainField::kS2absFma, b.abs ? 1u : 0u));
    s.src[0] = a;
    s.src[1] = constant(kF32One);
    s.src[2] = b;
    s.is4 = Is4Sel::kFt0;
    s.w0 = d;
    return emit(s);
  }
  if (is_shared(b)) b = unshared(b);
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kFadd);
  part.add(usc_value(MainField::kSatFam, sat ? 1u : 0u));
  part.add(usc_value(MainField::kS0negFam, a.neg ? 1u : 0u));
  part.add(usc_value(MainField::kS0absFam, a.abs ? 1u : 0u));
  part.add(usc_value(MainField::kS1absFam, b.abs ? 1u : 0u));
  part.add(usc_value(MainField::kS0flrFam, 0u));
  s.src[0] = a;
  s.src[1] = b;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::mul(const Opnd& d, Opnd a, Opnd b) {
  // The sign of a product does not depend on which factor carries it: move b's negation to a (S1 has no negate).
  const bool neg = a.neg != b.neg;
  a.neg = false;
  b.neg = false;
  if (is_shared(b)) {
    if (!is_shared(a)) {
      const Opnd t = a;
      a = b;
      b = t;
    } else {
      b = unshared(b);
    }
  }
  a.neg = neg;
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kFmul);
  part.add(usc_value(MainField::kSatFam, 0u));
  part.add(usc_value(MainField::kS0negFam, a.neg ? 1u : 0u));
  part.add(usc_value(MainField::kS0absFam, a.abs ? 1u : 0u));
  part.add(usc_value(MainField::kS1absFam, b.abs ? 1u : 0u));
  part.add(usc_value(MainField::kS0flrFam, 0u));
  s.src[0] = a;
  s.src[1] = b;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::mad(const Opnd& d, Opnd a, Opnd b, Opnd c) {
  if (is_shared(b)) {
    if (!is_shared(a)) {
      const Opnd t = a;
      a = b;
      b = t;
    } else {
      b = unshared(b);
    }
  }
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  const bool ext = b.neg || b.abs || c.abs;
  part.variant = static_cast<uint32_t>(ext ? MainVariant::kFmadExt : MainVariant::kFmad);
  part.add(usc_value(MainField::kS0negFma, a.neg ? 1u : 0u));
  part.add(usc_value(MainField::kS0absFma, a.abs ? 1u : 0u));
  part.add(usc_value(MainField::kS2negFma, c.neg ? 1u : 0u));
  part.add(usc_value(MainField::kSatFma, 0u));
  if (ext) {
    part.add(usc_value(MainField::kLpFma, 0u));
    part.add(usc_value(MainField::kS1absFma, b.abs ? 1u : 0u));
    part.add(usc_value(MainField::kS1negFma, b.neg ? 1u : 0u));
    part.add(usc_value(MainField::kS2flrFma, 0u));
    part.add(usc_value(MainField::kS2absFma, c.abs ? 1u : 0u));
  }
  s.src[0] = a;
  s.src[1] = b;
  s.src[2] = c;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::floor(const Opnd& d, const Opnd& a) {
  // The floor modifier applies before absolute value and negation, so the operand is made plain first; floor(x) + -0 keeps -0.
  const Opnd x = plain(a);
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kFadd);
  part.add(usc_value(MainField::kS0flrFam, 1u));
  s.src[0] = x;
  s.src[1] = constant(kF32NegZero);
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::ceil(const Opnd& d, const Opnd& a) {
  // p0: floor(x) + 1, p1: floor(x) + -0; the test x == floor(x) (IS1 = FTE = IS0 = S0, IS2 = FT1) keeps FT1, else IS4 = FT0.
  const Opnd x = unshared(plain(a));
  Spec s;
  PartSpec& p0 = s.phase[0];
  p0.present = true;
  p0.variant = static_cast<uint32_t>(MainVariant::kFadd);
  p0.add(usc_value(MainField::kS0flrFam, 1u));
  PartSpec& p1 = s.phase[1];
  p1.present = true;
  p1.variant = static_cast<uint32_t>(MainVariant::kFadd);
  p1.add(usc_value(MainField::kS0flrFam, 1u));
  set_test(&s.phase[3], TstOp::kE, TstType::kF32, true);
  set_movc(&s.phase[4], Movw01::kFt1);
  s.src[0] = x;
  s.src[1] = constant(kF32One);
  s.src[3] = x;
  s.src[4] = constant(kF32NegZero);
  s.mux = true;
  s.is0 = Is0Sel::kS0;
  s.is1 = Is1Sel::kFte;
  s.is2 = Is2Sel::kFt1;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::complex(const Opnd& d, SnglOp op, const Opnd& a) {
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  if (has_modifiers(a)) {
    part.variant = static_cast<uint32_t>(MainVariant::kSnglExt);
    part.add(usc_value(MainField::kSnglOp, op));
    part.add(usc_value(MainField::kS0negSngl, a.neg ? 1u : 0u));
    part.add(usc_value(MainField::kS0absSngl, a.abs ? 1u : 0u));
  } else {
    part.variant = static_cast<uint32_t>(MainVariant::kSngl);
    part.add(usc_value(MainField::kSnglOp, op));
  }
  s.src[0] = a;
  s.src[0].neg = s.src[0].abs = false;
  s.w0 = d;   // the complex operations write W0 themselves
  return emit(s);
}

bool Translator::minmax(const Opnd& d, Opnd a, Opnd b, TstType type, bool max) {
  if (type != TstType::kF32) {
    a = plain_int(a);
    b = plain_int(b);
  }
  Spec s;
  set_bypass(&s.phase[0], a);
  set_bypass(&s.phase[1], b);
  set_test(&s.phase[3], max ? TstOp::kG : TstOp::kL, type, true);
  set_movc(&s.phase[4], Movw01::kFt0);
  s.src[0] = a;
  s.src[3] = b;
  s.src[0].neg = s.src[0].abs = s.src[3].neg = s.src[3].abs = false;
  s.is1 = Is1Sel::kFt0;
  s.is2 = Is2Sel::kFt1;
  s.is4 = Is4Sel::kFt1;
  s.w0 = d;
  return emit(s);
}

bool Translator::select(const Opnd& d, Opnd cond, TstOp op, TstType type, Opnd when_true, Opnd when_false) {
  cond = unshared(type == TstType::kF32 ? plain(cond) : plain_int(cond));
  if (type != TstType::kF32) {
    when_true = plain_int(when_true);
    when_false = plain_int(when_false);
  }
  Spec s;
  set_bypass(&s.phase[0], when_true);
  set_bypass(&s.phase[1], when_false);
  set_test(&s.phase[3], op, type, true);
  set_movc(&s.phase[4], Movw01::kFt0);
  s.src[0] = when_true;
  s.src[1] = cond;
  s.src[3] = when_false;
  s.src[0].neg = s.src[0].abs = s.src[3].neg = s.src[3].abs = false;
  s.mux = true;
  s.is0 = Is0Sel::kS1;
  s.is1 = Is1Sel::kFte;
  s.is4 = Is4Sel::kFt1;
  s.w0 = d;
  return emit(s);
}

bool Translator::compare(const Opnd& d, Opnd a, Opnd b, TstOp op, TstType type, uint16_t true_constant) {
  if (type != TstType::kF32) {
    a = plain_int(a);
    b = plain_int(b);
  }
  Spec s;
  set_bypass(&s.phase[0], a);
  set_bypass(&s.phase[1], b);
  set_test(&s.phase[3], op, type, false);
  PartSpec& pck = s.phase[2];
  pck.present = true;
  pck.variant = static_cast<uint32_t>(MainVariant::kPck);
  pck.add(usc_value(MainField::kProg, 0u));
  pck.add(usc_value(MainField::kRtz, 0u));
  pck.add(usc_value(MainField::kScale, 0u));
  pck.add(usc_value(MainField::kPckFormat, PckFormat::kZero));
  set_movc(&s.phase[4], Movw01::kFte);
  s.src[0] = a;
  s.src[1] = make_reg(Regbank::kSpecial, true_constant);
  s.src[3] = b;
  s.src[0].neg = s.src[0].abs = s.src[3].neg = s.src[3].abs = false;
  s.mux = true;
  s.is0 = Is0Sel::kS1;
  s.is1 = Is1Sel::kFt0;
  s.is2 = Is2Sel::kFt1;
  s.is4 = Is4Sel::kFt2;
  s.w0 = d;
  return emit(s);
}

bool Translator::imadd(const Opnd& d, Opnd a, Opnd b, Opnd c, bool is_signed) {
  if (is_shared(b)) {
    if (!is_shared(a)) {
      const Opnd t = a;
      a = b;
      b = t;
    } else {
      // Copy the raw bits out of the shared bank (a bypass without modifiers); the integer modifiers of b stay with the operand.
      Opnd raw = b;
      raw.neg = raw.abs = false;
      Opnd t = scratch();
      if (!mov(t, raw)) return false;
      t.neg = b.neg;
      t.abs = b.abs;
      b = t;
    }
  }
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  const bool ext = has_modifiers(a) || has_modifiers(b) || c.abs;
  part.variant = static_cast<uint32_t>(ext ? MainVariant::kInt3264Ext : MainVariant::kInt3264);
  part.add(usc_value(MainField::kSI3264, is_signed ? 1u : 0u));
  part.add(usc_value(MainField::kS2negI3264, c.neg ? 1u : 0u));
  part.add(usc_value(MainField::kInt3264Op, Int3264Op::kMadd32));
  if (ext) {
    part.add(usc_value(MainField::kCinI3264, 0u));
    part.add(usc_value(MainField::kS1negI3264, b.neg ? 1u : 0u));
    part.add(usc_value(MainField::kS0negI3264, a.neg ? 1u : 0u));
    part.add(usc_value(MainField::kS0absI3264, a.abs ? 1u : 0u));
    part.add(usc_value(MainField::kS1absI3264, b.abs ? 1u : 0u));
    part.add(usc_value(MainField::kS2absI3264, c.abs ? 1u : 0u));
  }
  s.src[0] = a;
  s.src[1] = b;
  s.src[2] = c;
  for (uint32_t k = 0; k < 3; ++k) s.src[k].neg = s.src[k].abs = false;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::umul_hi(const Opnd& d, Opnd a, Opnd b) {
  // UMADD64: S0 x S1 + (IS0 << 32 | S2), the low word to FT0 and the high word to FTE; both addend halves are 0 here (S2 and IS0 = S2 read
  // SC 0) and W0 takes FTE through IS4. S1 cannot read the shared bank.
  a = plain_int(a);
  b = plain_int(b);
  if (is_shared(b)) {
    if (!is_shared(a)) {
      const Opnd t = a;
      a = b;
      b = t;
    } else {
      b = unshared(b);
    }
  }
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kInt3264);
  part.add(usc_value(MainField::kSI3264, 0u));
  part.add(usc_value(MainField::kS2negI3264, 0u));
  part.add(usc_value(MainField::kInt3264Op, Int3264Op::kMadd64));
  s.src[0] = a;
  s.src[1] = b;
  s.src[2] = constant(0);
  s.mux = true;
  s.is0 = Is0Sel::kS2;
  s.is4 = Is4Sel::kFte;
  s.w0 = d;
  return emit(s);
}

bool Translator::logical(const Opnd& d, Opnd a, Opnd b, LogicalOp op) {
  // Bitwise group: phase 0 passes S2 = a to FT2, phase 1 FT4 = FT2 op S3 (S3 = b), W0 = FT4.
  a = plain_int(a);
  b = plain_int(b);
  Spec s;
  s.kind = UscGroupKind::Bitwise;
  set_bitwise_pass_s2(&s.phase[0]);
  set_bitwise_logical(&s.phase[1], op);
  s.src[2] = a;
  s.src[3] = b;
  s.w0 = d;
  return emit(s);
}

bool Translator::shift(const Opnd& d, Opnd a, Opnd amount, Shift2Op op) {
  // TGSI shifts use the low five bits of the count. The count goes through S4, whose bank field cannot name the shared bank, so it is
  // first masked into a temporary (n = amount AND 31). Then one bitwise group: FT2 = S2 = a, FT4 = FT2 OR 0 (S3 = SC 0), FT5 = FT4 shifted
  // by S4 = n, W0 = FT5.
  a = plain_int(a);
  const Opnd n = scratch();
  if (!logical(n, amount, constant(31), LogicalOp::kAnd)) return false;
  Spec s;
  s.kind = UscGroupKind::Bitwise;
  set_bitwise_pass_s2(&s.phase[0]);
  set_bitwise_logical(&s.phase[1], LogicalOp::kOr);
  set_bitwise_shift(&s.phase[2], op);
  s.src[2] = a;
  s.src[3] = constant(0);
  s.src[4] = n;
  s.w0 = d;
  return emit(s);
}

bool Translator::pack(const Opnd& d, const Opnd& a, PckFormat format) {
  // PCK of IS3 = FTE = IS0 = S2, rounding toward zero (TGSI F2I / F2U truncate).
  const Opnd x = plain(a);
  Spec s;
  PartSpec& part = s.phase[2];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kPck);
  part.add(usc_value(MainField::kProg, 0u));
  part.add(usc_value(MainField::kRtz, 1u));
  part.add(usc_value(MainField::kScale, 0u));
  part.add(usc_value(MainField::kPckFormat, format));
  s.src[2] = x;
  s.mux = true;
  s.is0 = Is0Sel::kS2;
  s.is3 = Is3Sel::kFte;
  s.is4 = Is4Sel::kFt2;
  s.w0 = d;
  return emit(s);
}

bool Translator::unpack(const Opnd& d, Opnd a, PckFormat format) {
  a = plain_int(a);
  Spec s;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.variant = static_cast<uint32_t>(MainVariant::kUpck);
  part.add(usc_value(MainField::kUpckElem, UpckElem::kE0));
  part.add(usc_value(MainField::kScaleRtz, 0u));
  part.add(usc_value(MainField::kPckFormat, format));
  s.src[0] = a;
  s.is4 = Is4Sel::kFt0;
  s.w0 = d;
  return emit(s);
}

bool Translator::sin_cos(const Opnd& d, const Opnd& x, bool cosine) {
  // t = x / 2pi (+ 1/4 for the cosine), reduced to [-1/2, 1/2) with t - floor(t + 1/2); u = 2pi t in [-pi, pi); sin(u) by the polynomial.
  const Opnd t = scratch();
  mul(t, x, constant(kF32InvTwoPi));
  if (cosine) add(t, t, constant(kF32Quarter));
  const Opnd r = scratch();
  add(r, t, constant(kF32Half));
  floor(r, r);
  add(t, t, negated(r));
  const Opnd u = scratch();
  mul(u, t, constant(kF32TwoPi));
  const Opnd u2 = scratch();
  mul(u2, u, u);
  const Opnd poly = scratch();
  mad(poly, constant(kSinCoefficients[7]), u2, constant(kSinCoefficients[6]));
  for (uint32_t k = 6; k-- > 0;) mad(poly, poly, u2, constant(kSinCoefficients[k]));
  return mul(d, u, poly);
}

bool Translator::round_even(const Opnd& d, const Opnd& x_in) {
  // r = floor(x + 1/2); x + 1/2 can round up (0.49999997 + 0.5 = 1.0), so r - x > 1/2 also steps back; a tie (r - x == 1/2) on an odd r
  // steps back to the even neighbour. |x| >= 2^23 is an integer already.
  const Opnd x = unshared(plain(x_in));
  const Opnd r = scratch();
  add(r, x, constant(kF32Half));
  floor(r, r);
  const Opnd diff = scratch();
  add(diff, r, negated(x));
  const Opnd h = scratch();
  mul(h, r, constant(kF32Half));
  const Opnd fl = scratch();
  floor(fl, h);
  const Opnd odd = scratch();
  compare(odd, fl, h, TstOp::kNe, TstType::kF32, kScFloatOne);
  const Opnd tie = scratch();
  compare(tie, diff, constant(kF32Half), TstOp::kE, TstType::kF32, kScFloatOne);
  const Opnd step = scratch();
  mul(step, tie, odd);
  const Opnd over = scratch();
  compare(over, diff, constant(kF32Half), TstOp::kG, TstType::kF32, kScFloatOne);
  add(step, step, over);
  add(r, r, negated(step));
  const Opnd big = scratch();
  add(big, constant(kF32Neg2Pow23), absolute(x));
  return select(d, big, TstOp::kGez, TstType::kF32, x, r);
}

bool Translator::trunc(const Opnd& d, const Opnd& x_in) {
  const Opnd x = unshared(plain(x_in));
  const Opnd m = scratch();
  mov(m, absolute(x));
  floor(m, m);
  return select(d, x, TstOp::kGez, TstType::kF32, m, negated(m));
}

bool Translator::sign(const Opnd& d, const Opnd& x_in) {
  const Opnd x = plain(x_in);
  const Opnd pos = scratch();
  compare(pos, x, constant(0), TstOp::kG, TstType::kF32, kScFloatOne);
  const Opnd neg = scratch();
  compare(neg, x, constant(0), TstOp::kL, TstType::kF32, kScFloatOne);
  return add(d, pos, negated(neg));
}

bool Translator::uvsw(uint32_t address, const Opnd& value, bool last) {
  // W0 = IS4 = FTE = IS0 = S0, written to the UVS at an immediate address; the last write also emits the vertex and ends the task.
  Spec s;
  PartSpec& be = s.phase[kUscPhaseBackend];
  be.present = true;
  be.set = BitSet::kBackend;
  be.variant = static_cast<uint32_t>(last ? BackendVariant::kUvswWriteEmitEndtaskImm : BackendVariant::kUvswWriteImm);
  be.add(usc_value(BackendField::kDsel, Dsel::kW0));
  be.add(usc_value(BackendField::kImmAddrUvsw, address));
  s.src[0] = value;
  s.mux = true;
  s.is0 = Is0Sel::kS0;
  s.is4 = Is4Sel::kFte;
  s.end = last;
  return emit(s);
}

// IF (float: entered when x != 0.0, so -0.0 does not enter and NaN does) and UIF (entered when the 32 bits are not zero). The running
// instances test x == 0 into P0; CNDST with the condition !P0 then leaves the count of an entering instance at 0 (Pe 1) and raises every other
// instance's count by one (Pe 0), including those already outside an enclosing block, which keeps the blocks nested.
bool Translator::branch_if(const gcn::TgsiSrc& src, bool integer) {
  if (depth_ >= kMaxNesting) [[unlikely]] return fail(Fail::TooLarge, "IF blocks nested deeper than the backend tracks");
  Opnd x;
  if (!fetch(src, 0, &x)) return false;
  if (integer) x = plain_int(x);   // an integer negate does not change zero, but a float sign flip would
  Spec s;
  set_bypass(&s.phase[0], x);
  set_test(&s.phase[3], TstOp::kZ, integer ? TstType::kU32 : TstType::kF32, false, true);
  s.src[0] = x;
  s.src[0].neg = s.src[0].abs = false;
  s.is1 = Is1Sel::kFt0;
  s.is4 = Is4Sel::kFt0;   // no destination: the group only writes P0
  if (!emit(s)) return false;
  ++depth_;
  else_seen_ &= ~(uint64_t{1} << (depth_ - 1));
  return cnd(Cndinst::kSt, Pcnd::kP0False);
}

// One CND* control group on the mask count (S0 in, W0 out), adjust 1, run by every instance whatever its Pe (cc ignorepe): ELSE is CNDEF with
// the condition always (count 0 goes to 1, count 1 back to 0, deeper counts stay), ENDIF is CNDEND (count above 1 lowered by one, else 0 and
// Pe 1).
bool Translator::cnd(Cndinst instruction, Pcnd condition) {
  if (mask_register_ == kNone) [[unlikely]] return fail(Fail::Internal, "conditional execution without a mask register");
  Spec s;
  s.kind = UscGroupKind::Control;
  s.ctrlop = Ctrlop::kCnd;
  s.cc = Cc::kExZx;
  PartSpec& part = s.phase[0];
  part.present = true;
  part.set = BitSet::kCtrl;
  part.variant = static_cast<uint32_t>(CtrlVariant::kCnd);
  part.add(usc_value(CtrlField::kAdjust, 1u));
  part.add(usc_value(CtrlField::kPcnd, condition));
  part.add(usc_value(CtrlField::kCndinst, instruction));
  s.src[0] = make_reg(Regbank::kTemp, mask_register_);
  s.w0 = s.src[0];
  return emit(s);
}

// ---- program structure --------------------------------------------------------------------------------------------------------------------

bool Translator::layout() {
  for (uint32_t& s : slot_) s = kNone;
  if (p_.fragment) {
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      const gcn::TgsiSemantic sem = p_.input_semantic[i];
      if (sem == gcn::TgsiSemantic::Face) continue;   // refused when read (fetch)
      if (sem == gcn::TgsiSemantic::Position) {
        if (position_input_ != kNone) [[unlikely]] return fail(Fail::Parse, "two fragment position inputs");
        position_input_ = i;
        continue;
      }
      slot_[i] = slots_++;
      perspective_ |= !p_.input_flat[i];
    }
    if (position_input_ != kNone) {
      // The components any source names (a swizzle entry counts whatever the write mask, so z and w are iterated only when a source names them).
      for (const gcn::TgsiInst& inst : p_.instructions) {
        for (uint32_t k = 0; k < inst.src_count && k < 3; ++k) {
          const gcn::TgsiSrc& s = inst.src[k];
          if (s.file != TgsiFile::In || s.index != position_input_) continue;
          for (uint8_t c : s.swizzle) position_reads_ |= 1u << (c & 3u);
        }
      }
      if (position_reads_ & 4u) z_set_ = 1 + 4 * slots_;
    }
    for (uint32_t i = 0; i < p_.outputs; ++i) {
      const gcn::TgsiSemantic sem = p_.output_semantic[i];
      if (sem == gcn::TgsiSemantic::Position) {
        if (depth_output_ != kNone) [[unlikely]] return fail(Fail::Parse, "two fragment depth outputs");
        depth_output_ = i;
        continue;
      }
      if (sem != gcn::TgsiSemantic::Color) [[unlikely]]
        return fail(Fail::Unsupported, "a fragment output other than a colour or the depth (POSITION)");
    }
  } else {
    // The varyings in two runs, each in declaration order: first those the fragment program interpolates, then those it reads flat
    // (flat_outputs_), as the PPP takes the f32_linear values of STATE_VARYING0 before the f32_flat ones.
    for (uint32_t run = 0; run < 2; ++run) {
      for (uint32_t i = 0; i < p_.outputs; ++i) {
        const gcn::TgsiSemantic sem = p_.output_semantic[i];
        if (sem == gcn::TgsiSemantic::Position) continue;
        if (sem == gcn::TgsiSemantic::PointSize) {
          point_size_output_ = i;
          continue;
        }
        bool flat = false;
        for (const gpu::ShaderLink& l : flat_outputs_) flat |= l.semantic == sem && l.semantic_index == p_.output_semantic_index[i];
        if (flat != (run == 1)) continue;
        slot_[i] = slots_++;
        flat_slots_ += flat ? 1u : 0u;
      }
    }
    point_size_ = point_size_output_ != kNone || added_point_size_ != kNone;
    const uint32_t uvs = 4 + 4 * slots_ + (point_size_ ? 1 : 0);
    if (uvs > kUscVertexOutputs) [[unlikely]] return fail(Fail::TooLarge, "more vertex outputs than the UVS holds");
  }
  if (!p_.fragment) {
    for (uint32_t i = 0; i < p_.inputs; ++i)
      if (vertex_converts(inputs_[i])) converted_ |= 1u << i;
  }
  out_base_ = 4 * p_.temps;
  in_base_ = out_base_ + 4 * p_.outputs;
  scratch_base_ = in_base_ + (p_.fragment || converted_ != 0 ? 4 * p_.inputs : 0);
  temporaries_ = scratch_base_ + kUscScratchRegisters;
  for (const gcn::TgsiInst& inst : p_.instructions) {
    if (inst.op == TgsiOp::If || inst.op == TgsiOp::Uif) {
      mask_register_ = temporaries_++;   // the execution-mask count, after the scratch registers
      break;
    }
  }
  if (temporaries_ > kUscTemporaryRegisters) [[unlikely]] return fail(Fail::TooLarge, "more temporaries than a USC instance has");
  imm_base_ = 4 * p_.consts;
  // A state block per sampled SAMP, in SAMP order, after the IMM rows; the literals after them.
  for (uint32_t& b : texture_base_) b = kNone;
  for (const gcn::TgsiInst& inst : p_.instructions) {
    if (inst.op != TgsiOp::Tex && inst.op != TgsiOp::Txb && inst.op != TgsiOp::Txl) continue;
    if (inst.sampler >= p_.samplers) [[unlikely]] {
      line_ = inst.line;
      return fail(Fail::Parse, "SAMP index past its declaration");
    }
    samplers_used_ |= 1u << inst.sampler;
  }
  uint32_t next = imm_base_ + 4 * static_cast<uint32_t>(p_.immediates.count());
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxSamplers; ++i) {
    if (!(samplers_used_ & (1u << i))) continue;
    if (texture_first_ == kNone) texture_first_ = next;
    texture_base_[i] = next;
    next += usc_uniform::kTextureStateWords;
    ++texture_count_;
  }
  literal_base_ = next;
  if (literal_base_ > kUscSharedRegisters) [[unlikely]] return fail(Fail::TooLarge, "more constants than the shared registers hold");
  return true;
}

bool Translator::prologue() {
  // Every instance starts in the program's outermost level: mask count 0 (Pe is 1 when an instance starts).
  if (mask_register_ != kNone && !mov(make_reg(Regbank::kTemp, mask_register_), constant(0))) return false;
  if (!p_.fragment) {
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      if (!(converted_ & (1u << i))) continue;
      scratch_used_ = 0;
      if (!convert_input(i)) return false;
    }
    scratch_used_ = 0;
    return true;
  }
  bool any = false;
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    if (slot_[i] == kNone) continue;
    // Four components from coefficient sets 1 + 4 slot .. + 3 into the input's temporaries; perspective-correct with the W set 0.
    const bool persp = !p_.input_flat[i];
    Spec s;
    PartSpec& be = s.phase[kUscPhaseBackend];
    be.present = true;
    be.set = BitSet::kBackend;
    be.variant = static_cast<uint32_t>(BackendVariant::kFitr);
    be.add(usc_value(BackendField::kPFitr, persp ? 1u : 0u));
    be.add(usc_value(BackendField::kDrc, 0u));
    be.add(usc_value(BackendField::kIterMode, IterMode::kPixel));
    be.add(usc_value(BackendField::kSatFitr, 0u));
    be.add(usc_value(BackendField::kCountFitr, 4u));
    s.src[0] = make_reg(Regbank::kCoeff, 4u * (1u + 4u * slot_[i]));
    if (persp) s.src[2] = make_reg(Regbank::kCoeff, 0);
    s.src[3] = make_reg(Regbank::kTemp, in_base_ + 4u * i);
    if (!emit(s)) return false;
    any = true;
  }
  if (position_input_ != kNone) {
    // The fragment's position: x and y from the special registers x_p / y_p, z and w iterated (1D, without perspective) from their sets.
    const uint32_t base = in_base_ + 4u * position_input_;
    if (!mov(make_reg(Regbank::kTemp, base), make_reg(Regbank::kSpecial, static_cast<uint32_t>(Sr::kXP))) ||
        !mov(make_reg(Regbank::kTemp, base + 1), make_reg(Regbank::kSpecial, static_cast<uint32_t>(Sr::kYP))))
      return false;
    const uint32_t sets[2] = {z_set_, (position_reads_ & 8u) ? 0u : kNone};
    for (uint32_t k = 0; k < 2; ++k) {
      if (sets[k] == kNone) continue;
      Spec s;
      PartSpec& be = s.phase[kUscPhaseBackend];
      be.present = true;
      be.set = BitSet::kBackend;
      be.variant = static_cast<uint32_t>(BackendVariant::kFitr);
      be.add(usc_value(BackendField::kPFitr, 0u));
      be.add(usc_value(BackendField::kDrc, 0u));
      be.add(usc_value(BackendField::kIterMode, IterMode::kPixel));
      be.add(usc_value(BackendField::kSatFitr, 0u));
      be.add(usc_value(BackendField::kCountFitr, 1u));
      s.src[0] = make_reg(Regbank::kCoeff, 4u * sets[k]);
      s.src[3] = make_reg(Regbank::kTemp, base + 2 + k);
      if (!emit(s)) return false;
      any = true;
    }
  }
  if (!any) return true;
  return wdf();
}

// WDF on data-return counter 0: the instance waits until every FITR and SMP issued on it has written its registers.
bool Translator::wdf() {
  Spec s;
  s.kind = UscGroupKind::Control;
  s.ctrlop = Ctrlop::kWdf;
  s.miscctl = 0;   // data-return counter 0
  s.phase[0].present = true;
  s.phase[0].set = BitSet::kCtrl;
  s.phase[0].variant = static_cast<uint32_t>(CtrlVariant::kWdf);
  return emit(s);
}

// The field of `bits` bits at bit `offset` of `raw`, zero- or sign-extended.
bool Translator::field(const Opnd& d, const Opnd& raw, uint32_t offset, uint32_t bits, bool is_signed) {
  if (bits >= 32) return mov(d, raw);
  if (is_signed) {
    // Up to the top, then arithmetically down.
    const uint32_t left = 32 - offset - bits;
    Opnd up = raw;
    if (left != 0) {
      up = scratch();
      if (!shift(up, raw, constant(left), Shift2Op::kLsl)) return false;
    }
    return shift(d, up, constant(32 - bits), Shift2Op::kAsrTwb);
  }
  const uint32_t mask = (1u << bits) - 1;
  if (offset == 0) return logical(d, raw, constant(mask), LogicalOp::kAnd);
  if (offset + bits == 32) return shift(d, raw, constant(offset), Shift2Op::kShr);
  const Opnd down = scratch();
  return shift(down, raw, constant(offset), Shift2Op::kShr) && logical(d, down, constant(mask), LogicalOp::kAnd);
}

// d = x / divisor, correctly rounded: q = x r, then q + (x - q divisor) r (r the reciprocal rounded to nearest).
bool Translator::divide_exact(const Opnd& d, const Opnd& x, uint32_t divisor_bits, uint32_t reciprocal_bits) {
  const Opnd q = scratch(), residual = scratch();
  return mul(q, x, constant(reciprocal_bits)) && mad(residual, q, constant(divisor_bits | kF32NegZero), x) && mad(d, residual, constant(reciprocal_bits), q);
}

// A float of a 5-bit exponent (bias 15) and `mantissa_bits` bits of mantissa, without its sign, to binary32 (see UscVertexFormat).
bool Translator::small_float(const Opnd& d, const Opnd& magnitude, uint32_t mantissa_bits) {
  const Opnd placed = scratch(), normal = scratch(), denormal = scratch(), special = scratch();
  const Opnd below = scratch(), finite = scratch(), above = scratch();
  const uint32_t denormal_scale = (113u - mantissa_bits) << 23;   // 2^(-14 - m)
  return shift(placed, magnitude, constant(23 - mantissa_bits), Shift2Op::kLsl) &&
         imadd(normal, placed, constant(1), constant(kF32Rebias), false) &&
         unpack(denormal, magnitude, PckFormat::kU32) && mul(denormal, denormal, constant(denormal_scale)) &&
         logical(special, placed, constant(0x7F800000u), LogicalOp::kOr) &&
         // exponent field 0: the denormal; 31: infinity or NaN; else the normal value.
         imadd(below, magnitude, constant(1), constant(0u - (1u << mantissa_bits)), true) &&
         select(finite, below, TstOp::kGez, TstType::kS32, normal, denormal) &&
         imadd(above, magnitude, constant(1), constant(0u - (31u << mantissa_bits)), true) &&
         select(d, above, TstOp::kGez, TstType::kS32, special, finite);
}

bool Translator::convert_input(uint32_t input) {
  const UscVertexFormat f = inputs_[input];
  const VType t = vertex_type(f);
  attributes_ |= 1u << input;   // (fetched by the vertex PDS program whether or not the program reads it)
  for (uint32_t c = 0; c < vertex_components(f); ++c) {
    scratch_used_ = 0;
    const Opnd d = make_reg(Regbank::kTemp, in_base_ + 4u * input + c);
    Opnd raw = make_reg(Regbank::kVtxin, 4u * input);
    uint32_t offset = 0, bits = 0;
    enum class Kind : uint8_t { Unorm, Snorm, Uint, Sint, Half, SmallFloat } kind = Kind::Unorm;
    switch (f) {
      case UscVertexFormat::Bgra8Unorm:
      case UscVertexFormat::Bgrx8Unorm: {
        constexpr uint32_t kByte[4] = {2, 1, 0, 3};   // B, G, R, A in memory read as (R, G, B, A)
        offset = 8 * kByte[c];
        bits = 8;
        break;
      }
      case UscVertexFormat::Rgb10A2Unorm:
      case UscVertexFormat::Rgb10A2Uint:
        offset = 10 * c;
        bits = c == 3 ? 2 : 10;
        kind = f == UscVertexFormat::Rgb10A2Uint ? Kind::Uint : Kind::Unorm;
        break;
      case UscVertexFormat::Rg11B10Float:
        offset = 11 * c;
        bits = c == 2 ? 10 : 11;
        kind = Kind::SmallFloat;
        break;
      default: {
        bits = vertex_field_bits(t);
        const uint32_t position = c * bits;
        raw = make_reg(Regbank::kVtxin, 4u * input + position / 32);
        offset = position % 32;
        switch (t) {
          case VType::Unorm8: case VType::Unorm16: kind = Kind::Unorm; break;
          case VType::Snorm8: case VType::Snorm16: kind = Kind::Snorm; break;
          case VType::Uint8: case VType::Uint16: kind = Kind::Uint; break;
          case VType::Sint8: case VType::Sint16: kind = Kind::Sint; break;
          case VType::Half: kind = Kind::Half; break;
          default: return fail(Fail::Internal, "a vertex format that needs no conversion");
        }
        break;
      }
    }
    bool ok = true;
    switch (kind) {
      case Kind::Unorm:
      case Kind::Snorm: {
        const bool snorm = kind == Kind::Snorm;
        const NormDivisor* divisor = nullptr;
        for (const NormDivisor& n : snorm ? ArrayView<const NormDivisor>(kSnormDivisors) : ArrayView<const NormDivisor>(kUnormDivisors))
          if (n.bits == bits) divisor = &n;
        if (divisor == nullptr) [[unlikely]] return fail(Fail::Internal, "a normalised field width without its divisor");
        const Opnd value = scratch(), as_float = scratch();
        ok = field(value, raw, offset, bits, snorm) && unpack(as_float, value, snorm ? PckFormat::kS32 : PckFormat::kU32);
        if (snorm) {
          const Opnd quotient = scratch();
          ok = ok && divide_exact(quotient, as_float, divisor->divisor, divisor->reciprocal) &&
               minmax(d, quotient, constant(kF32NegOne), TstType::kF32, true);   // (the most negative value is -1, as the one above it)
        } else {
          ok = ok && divide_exact(d, as_float, divisor->divisor, divisor->reciprocal);
        }
        break;
      }
      case Kind::Uint:
      case Kind::Sint: ok = field(d, raw, offset, bits, kind == Kind::Sint); break;
      case Kind::SmallFloat: {
        const Opnd value = scratch();
        ok = field(value, raw, offset, bits, false) && small_float(d, value, bits - 5);
        break;
      }
      case Kind::Half: {
        const Opnd h = scratch(), magnitude = scratch(), value = scratch(), sign = scratch(), placed = scratch();
        ok = field(h, raw, offset, 16, false) && logical(magnitude, h, constant(0x7FFFu), LogicalOp::kAnd) && small_float(value, magnitude, 10) &&
             logical(sign, h, constant(0x8000u), LogicalOp::kAnd) && shift(placed, sign, constant(16), Shift2Op::kLsl) &&
             logical(d, value, placed, LogicalOp::kOr);
        break;
      }
    }
    if (!ok || fail_ != Fail::None) return false;
  }
  return true;
}

// TEX / TXB / TXL (UscSemantics section 10, SMP): S0 the image state (four shared registers), S1 the first of the coordinates (consecutive
// temporaries: the target's coordinates, then the layer for an array), S2 the sampler state, S3 the LOD with PPLOD (TXB: a bias on the LOD the
// TPU derives; TXL, and TEX in a vertex program: the LOD itself), S4 the first of four consecutive temporaries the channels return to on
// data-return counter 0. WDF waits for them before the moves to the destination, which may be a source of the instruction.
bool Translator::texture(const gcn::TgsiInst& inst) {
  if (inst.sampler >= p_.samplers || texture_base_[inst.sampler] == kNone) [[unlikely]] return fail(Fail::Parse, "SAMP index past its declaration");
  uint32_t coords = 2;
  Dmn dmn = Dmn::k2d;
  bool array = false;
  switch (p_.sampler_target[inst.sampler]) {
    case gcn::TgsiShader::kTarget1D: coords = 1; dmn = Dmn::k1d; break;
    case gcn::TgsiShader::kTarget1DArray: coords = 1; dmn = Dmn::k1d; array = true; break;
    case gcn::TgsiShader::kTarget2D: break;
    case gcn::TgsiShader::kTarget2DArray: array = true; break;
    case gcn::TgsiShader::kTarget3D: case gcn::TgsiShader::kTargetCube: coords = 3; dmn = Dmn::k3d; break;
    case gcn::TgsiShader::kTargetCubeArray: coords = 3; dmn = Dmn::k3d; array = true; break;
    default: return fail(Fail::Parse, "a texture target the parser does not name");
  }
  const uint32_t n = coords + (array ? 1u : 0u);
  const bool explicit_lod = inst.op != TgsiOp::Tex;
  if (explicit_lod && n == 4) [[unlikely]]
    return fail(Fail::Unsupported, "TXB / TXL on a cube-map array (the LOD and the layer would both be .w)");
  const Lodm lodm = inst.op == TgsiOp::Txb ? Lodm::kBias : (inst.op == TgsiOp::Txl || !p_.fragment) ? Lodm::kReplace : Lodm::kNormal;

  Opnd coord[4];
  for (uint32_t k = 0; k < n; ++k) coord[k] = scratch();
  Opnd result[4];
  for (uint32_t c = 0; c < 4; ++c) result[c] = scratch();
  if (fail_ != Fail::None) return false;
  for (uint32_t k = 0; k < n; ++k) {
    Opnd a;
    if (!fetch(inst.src[0], k, &a) || !mov(coord[k], a)) return false;
  }
  Opnd lod;
  if (lodm != Lodm::kNormal) {
    if (explicit_lod) {
      if (!fetch(inst.src[0], 3, &lod)) return false;
      lod = plain(lod);
    } else {
      lod = constant(0);   // 0.0f
    }
  }

  Spec s;
  PartSpec& be = s.phase[kUscPhaseBackend];
  be.present = true;
  be.set = BitSet::kBackend;
  be.variant = static_cast<uint32_t>(array ? BackendVariant::kSmpExtabc : lodm != Lodm::kNormal ? BackendVariant::kSmpExta : BackendVariant::kSmpBrief);
  be.add(usc_value(BackendField::kFcnorm, 1u));
  be.add(usc_value(BackendField::kDrc, 0u));
  be.add(usc_value(BackendField::kDmn, dmn));
  be.add(usc_value(BackendField::kChan, 4u));
  be.add(usc_value(BackendField::kLodm, lodm));
  if (array || lodm != Lodm::kNormal) {
    be.add(usc_value(BackendField::kPplod, lodm != Lodm::kNormal ? 1u : 0u));
    be.add(usc_value(BackendField::kProj, 0u));
    be.add(usc_value(BackendField::kSbmode, Sbmode::kNone));
    be.add(usc_value(BackendField::kNncoords, 0u));
    be.add(usc_value(BackendField::kSno, 0u));
    be.add(usc_value(BackendField::kSoo, 0u));
    be.add(usc_value(BackendField::kTao, 0u));
  }
  if (array) {
    be.add(usc_value(BackendField::kF16, 0u));
    be.add(usc_value(BackendField::kSwap, 0u));
    be.add(usc_value(BackendField::kCachemodeSmpLdSt, 0u));
    be.add(usc_value(BackendField::kSmpW, 0u));
    be.add(usc_value(BackendField::kInteger, 0u));
    be.add(usc_value(BackendField::kArray, 1u));
  }
  s.src[0] = make_reg(Regbank::kShared, texture_base_[inst.sampler] + usc_uniform::kImageStateWord);
  s.src[1] = coord[0];
  s.src[2] = make_reg(Regbank::kShared, texture_base_[inst.sampler] + usc_uniform::kSamplerStateWord);
  s.src[3] = lodm != Lodm::kNormal ? lod : constant(0);
  s.src[4] = result[0];
  if (!emit(s) || !wdf()) return false;
  const uint32_t mask = inst.dst.mask & 0xF;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;
    Opnd d;
    if (!target(inst.dst, c, &d)) return false;
    if (inst.dst.saturate) add(d, result[c], constant(kF32NegZero), true);
    else mov(d, result[c]);
  }
  return fail_ == Fail::None;
}

bool Translator::epilogue() {
  const bool standalone = options_.standalone;
  if (!p_.fragment) {
    // Every component of every output, in UVS order; the last one ends the task.
    struct Write { uint32_t address; Opnd value; };
    Write writes[kUscVertexOutputs];
    uint32_t n = 0;
    for (uint32_t i = 0; i < p_.outputs; ++i) {
      const gcn::TgsiSemantic sem = p_.output_semantic[i];
      if (sem == gcn::TgsiSemantic::PointSize) continue;
      const uint32_t base = sem == gcn::TgsiSemantic::Position ? 0u : 4u + 4u * slot_[i];
      for (uint32_t c = 0; c < 4; ++c) writes[n++] = Write{base + c, make_reg(Regbank::kTemp, out_base_ + 4u * i + c)};
    }
    if (added_point_size_ != kNone) {
      writes[n++] = Write{4u + 4u * slots_, constant(added_point_size_)};   // (in place of the program's own)
    } else if (point_size_output_ != kNone) {
      writes[n++] = Write{4u + 4u * slots_, make_reg(Regbank::kTemp, out_base_ + 4u * point_size_output_)};
    }
    // Ascending UVS addresses.
    for (uint32_t i = 1; i < n; ++i) {
      for (uint32_t j = i; j > 0 && writes[j - 1].address > writes[j].address; --j) {
        const Write t = writes[j];
        writes[j] = writes[j - 1];
        writes[j - 1] = t;
      }
    }
    for (uint32_t i = 0; i < n; ++i) {
      if (!uvsw(writes[i].address, writes[i].value, standalone && i + 1 == n)) return false;
    }
    if (n == 0 && standalone) {
      Spec s;
      PartSpec& be = s.phase[kUscPhaseBackend];
      be.present = true;
      be.set = BitSet::kBackend;
      be.variant = static_cast<uint32_t>(BackendVariant::kUvswEmitEndtask);
      s.end = true;
      return emit(s);
    }
    out_.metadata.target[usc_target::kVertexOutputs] = 4 + 4 * slots_ + (point_size_ ? 1 : 0);
    return true;
  }
  // Fragment: COLOR[k] to target k (COLOR0 to every target with FS_COLOR0_WRITES_ALL_CBUFS). The targets take the pixel output registers in
  // order: four F32 values for an F32x4 target, one packed word for a U8888 target (pixel_output_base).
  if (options_.color_targets > kMaxColourTargets) [[unlikely]] return fail(Fail::TooLarge, "more than eight colour targets");
  uint32_t base[kMaxColourTargets] = {};
  uint32_t pixouts = 0;
  uint32_t packed = 0;
  for (uint32_t t = 0; t < options_.color_targets; ++t) {
    base[t] = pixouts;
    pixouts += formats_[t] == UscColourFormat::U8888 ? 1u : 4u;
    packed |= formats_[t] == UscColourFormat::U8888 ? 1u << t : 0u;
    out_.metadata.target[usc_target::kPixelOutputBases] |= (base[t] & 0xFu) << (4 * t);
  }
  out_.metadata.target[usc_target::kPixelOutputFormat] = packed;
  if (pixouts > kPixelOutputRegisters) [[unlikely]] return fail(Fail::TooLarge, "more colour targets than eight pixel output registers hold");
  struct Move { uint32_t pixout; uint32_t reg; };
  Move moves[kPixelOutputRegisters];
  uint32_t n = 0;
  // The packed words stay in the first scratch registers (one per U8888 target); each target's other temporaries are reused by the next.
  uint32_t kept = 0;
  uint32_t written = 0;   // pixel output registers written (kPixelOutputs)
  for (uint32_t i = 0; i < p_.outputs; ++i) {
    if (i == depth_output_) continue;
    const uint32_t k = p_.output_semantic_index[i];
    const bool all = p_.color0_writes_all_cbufs && k == 0;
    for (uint32_t t = 0; t < options_.color_targets; ++t) {
      if (!(all || t == k)) continue;
      out_.metadata.color_outputs |= 1u << t;
      const uint32_t end = base[t] + (formats_[t] == UscColourFormat::U8888 ? 1u : 4u);
      if (end > written) written = end;
      if (formats_[t] == UscColourFormat::F32x4) {
        for (uint32_t c = 0; c < 4; ++c) moves[n++] = Move{base[t] + c, out_base_ + 4u * i + c};
        continue;
      }
      // U8888: each channel clamped to [0, 1] (max first, so that NaN becomes 0), scaled by 255 and rounded (x * 255 + 0.5, truncated by
      // the U32 pack), shifted to bits 8c .. 8c + 7 and ORed into one word: red in the low byte.
      scratch_used_ = kept;
      const Opnd word = scratch();
      kept = scratch_used_;
      for (uint32_t c = 0; c < 4; ++c) {
        const Opnd v = c == 0 ? word : scratch();
        const Opnd colour = make_reg(Regbank::kTemp, out_base_ + 4u * i + c);
        if (!minmax(v, colour, constant(0), TstType::kF32, true) || !minmax(v, v, constant(kF32One), TstType::kF32, false) ||
            !mad(v, v, constant(kF32Unorm8Scale), constant(kF32Half)) || !pack(v, v, PckFormat::kU32))
          return false;
        if (c != 0 && (!shift(v, v, constant(8 * c), Shift2Op::kLsl) || !logical(word, word, v, LogicalOp::kOr))) return false;
      }
      if (fail_ != Fail::None) [[unlikely]] return false;
      moves[n++] = Move{base[t], word.index};
    }
  }
  // The depth (OUT[POSITION].z) first: DEPTHF feeds W0 = IS4 = FTE = IS0 = S0 back to the ISP (UscSemantics section 10); it ends the
  // program when no colour follows.
  if (depth_output_ != kNone) {
    Spec s;
    PartSpec& be = s.phase[kUscPhaseBackend];
    be.present = true;
    be.set = BitSet::kBackend;
    be.variant = static_cast<uint32_t>(BackendVariant::kVistestDepthf);
    s.src[0] = make_reg(Regbank::kTemp, out_base_ + 4u * depth_output_ + 2u);
    s.mux = true;
    s.is0 = Is0Sel::kS0;
    s.is4 = Is4Sel::kFte;
    s.end = standalone && n == 0;
    if (!emit(s)) return false;
  }
  for (uint32_t i = 0; i < n; ++i) {
    Spec s;
    set_bypass(&s.phase[0], Opnd{});
    s.src[0] = make_reg(Regbank::kTemp, moves[i].reg);
    s.is4 = Is4Sel::kFt0;
    s.w0 = make_reg(Regbank::kSpecial, pixout_register(moves[i].pixout));
    s.end = standalone && i + 1 == n;
    if (!emit(s)) return false;
  }
  out_.metadata.target[usc_target::kPixelOutputs] = written;
  if (n == 0 && depth_output_ == kNone && standalone) {
    Spec s;
    s.kind = UscGroupKind::Control;
    s.ctrlop = Ctrlop::kNop;
    s.miscctl = 1;   // end
    s.phase[0].present = true;
    s.phase[0].set = BitSet::kCtrl;
    s.phase[0].variant = static_cast<uint32_t>(CtrlVariant::kNop);
    return emit(s);
  }
  return true;
}

// Whether `inst` reads the register its destination writes (then all components are computed before any is written).
bool reads_destination(const gcn::TgsiInst& inst) {
  for (uint32_t k = 0; k < inst.src_count && k < 3; ++k) {
    if (inst.src[k].file == inst.dst.file && inst.src[k].index == inst.dst.index) return true;
  }
  return false;
}

bool is_scalar_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Pow:
    case TgsiOp::Sin: case TgsiOp::Cos: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4:
      return true;
    default:
      return false;
  }
}

bool Translator::translate(const gcn::TgsiInst& inst) {
  line_ = inst.line;
  scratch_used_ = 0;
  switch (inst.op) {
    case TgsiOp::End:
      if (depth_ != 0) [[unlikely]] return fail(Fail::Parse, "END inside an IF block");
      return true;
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl:
      if ((inst.dst.mask & 0xF) == 0) return true;
      return texture(inst);
    case TgsiOp::Kill: case TgsiOp::KillIf:
      return fail(Fail::Unsupported, "KILL is not translated yet");
    case TgsiOp::If: case TgsiOp::Uif:
      return branch_if(inst.src[0], inst.op == TgsiOp::Uif);
    case TgsiOp::Else: {
      if (depth_ == 0) [[unlikely]] return fail(Fail::Parse, "ELSE outside an IF block");
      const uint64_t bit = uint64_t{1} << (depth_ - 1);
      if (else_seen_ & bit) [[unlikely]] return fail(Fail::Parse, "a second ELSE in one IF block");
      else_seen_ |= bit;
      return cnd(Cndinst::kEf, Pcnd::kAlways);
    }
    case TgsiOp::EndIf:
      if (depth_ == 0) [[unlikely]] return fail(Fail::Parse, "ENDIF without IF");
      --depth_;
      return cnd(Cndinst::kEnd, Pcnd::kAlways);
    default:
      break;
  }
  const uint32_t mask = inst.dst.mask & 0xF;
  if (mask == 0) return true;

  // Scalar operations: one value from the x components, written to every component of the mask.
  if (is_scalar_op(inst.op)) {
    Opnd a, b;
    if (!fetch(inst.src[0], 0, &a)) return false;
    if (inst.src_count > 1 && !fetch(inst.src[1], 0, &b)) return false;
    const Opnd v = scratch();
    switch (inst.op) {
      case TgsiOp::Rcp: complex(v, SnglOp::kRcp, a); break;
      case TgsiOp::Rsq: complex(v, SnglOp::kRsq, a); break;
      case TgsiOp::Sqrt: complex(v, SnglOp::kRsq, a); complex(v, SnglOp::kRcp, v); break;
      case TgsiOp::Ex2: complex(v, SnglOp::kExp, a); break;
      case TgsiOp::Lg2: complex(v, SnglOp::kLog, a); break;
      case TgsiOp::Pow: complex(v, SnglOp::kLog, a); mul(v, v, b); complex(v, SnglOp::kExp, v); break;
      case TgsiOp::Sin: sin_cos(v, a, false); break;
      case TgsiOp::Cos: sin_cos(v, a, true); break;
      case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
        const uint32_t n = inst.op == TgsiOp::Dp2 ? 2 : inst.op == TgsiOp::Dp3 ? 3 : 4;
        for (uint32_t c = 0; c < n; ++c) {
          if (!fetch(inst.src[0], c, &a) || !fetch(inst.src[1], c, &b)) return false;
          if (c == 0) mul(v, a, b); else mad(v, a, b, v);
        }
        break;
      }
      default: break;
    }
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(mask & (1u << c))) continue;
      Opnd d;
      if (!target(inst.dst, c, &d)) return false;
      if (inst.dst.saturate) add(d, v, constant(kF32NegZero), true);
      else mov(d, v);
    }
    return fail_ == Fail::None;
  }

  // Component-wise operations.
  const bool staged = reads_destination(inst);
  Opnd results[4];
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;
    Opnd d;
    if (!target(inst.dst, c, &d)) return false;
    results[c] = staged ? scratch() : d;
  }
  // Each component's expansion reuses the scratch registers after the staged results.
  const uint32_t scratch_mark = scratch_used_;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;
    scratch_used_ = scratch_mark;
    Opnd a, b, cc;
    if (inst.src_count > 0 && !fetch(inst.src[0], c, &a)) return false;
    if (inst.src_count > 1 && !fetch(inst.src[1], c, &b)) return false;
    if (inst.src_count > 2 && !fetch(inst.src[2], c, &cc)) return false;
    const Opnd& d = results[c];
    switch (inst.op) {
      case TgsiOp::Mov: mov(d, a); break;
      case TgsiOp::Add: add(d, a, b); break;
      case TgsiOp::Sub: add(d, a, negated(b)); break;
      case TgsiOp::Mul: mul(d, a, b); break;
      case TgsiOp::Mad: mad(d, a, b, cc); break;
      case TgsiOp::Div: { const Opnd r = scratch(); complex(r, SnglOp::kRcp, b); mul(d, a, r); break; }
      case TgsiOp::Lrp: { const Opnd t = scratch(); add(t, b, negated(cc)); mad(d, a, t, cc); break; }
      case TgsiOp::Max: minmax(d, a, b, TstType::kF32, true); break;
      case TgsiOp::Min: minmax(d, a, b, TstType::kF32, false); break;
      case TgsiOp::Abs: mov(d, absolute(a)); break;
      case TgsiOp::Neg: mov(d, negated(a)); break;
      case TgsiOp::Frc: {
        const Opnd x = unshared(plain(a));
        Spec s;
        PartSpec& part = s.phase[0];
        part.present = true;
        part.variant = static_cast<uint32_t>(MainVariant::kFadd);
        part.add(usc_value(MainField::kS0negFam, 1u));
        part.add(usc_value(MainField::kS0flrFam, 1u));
        s.src[0] = x;
        s.src[1] = x;
        s.is4 = Is4Sel::kFt0;
        s.w0 = d;
        emit(s);   // -floor(x) + x
        break;
      }
      case TgsiOp::Flr: floor(d, a); break;
      case TgsiOp::Ceil: ceil(d, a); break;
      case TgsiOp::Trunc: trunc(d, a); break;
      case TgsiOp::Round: round_even(d, a); break;
      case TgsiOp::Ssg: sign(d, a); break;
      case TgsiOp::Xpd: {
        if (c == 3) { mov(d, constant(kF32One)); break; }
        static constexpr uint8_t kI[3] = {1, 2, 0}, kJ[3] = {2, 0, 1};
        Opnd ai, bj, aj, bi;
        if (!fetch(inst.src[0], kI[c], &ai) || !fetch(inst.src[1], kJ[c], &bj) || !fetch(inst.src[0], kJ[c], &aj) || !fetch(inst.src[1], kI[c], &bi))
          return false;
        const Opnd t = scratch();
        mul(t, aj, bi);
        mad(d, ai, bj, negated(t));
        break;
      }
      case TgsiOp::Cmp: select(d, a, TstOp::kGez, TstType::kF32, cc, b); break;
      case TgsiOp::Seq: compare(d, a, b, TstOp::kE, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Sne: compare(d, a, b, TstOp::kNe, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Sge: compare(d, a, b, TstOp::kGe, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Slt: compare(d, a, b, TstOp::kL, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Sgt: compare(d, a, b, TstOp::kG, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Sle: compare(d, a, b, TstOp::kLe, TstType::kF32, kScFloatOne); break;
      case TgsiOp::Fseq: compare(d, a, b, TstOp::kE, TstType::kF32, kScAllOnes); break;
      case TgsiOp::Fsne: compare(d, a, b, TstOp::kNe, TstType::kF32, kScAllOnes); break;
      case TgsiOp::Fslt: compare(d, a, b, TstOp::kL, TstType::kF32, kScAllOnes); break;
      case TgsiOp::Fsge: compare(d, a, b, TstOp::kGe, TstType::kF32, kScAllOnes); break;
      case TgsiOp::Useq: compare(d, a, b, TstOp::kE, TstType::kU32, kScAllOnes); break;
      case TgsiOp::Usne: compare(d, a, b, TstOp::kNe, TstType::kU32, kScAllOnes); break;
      case TgsiOp::Uslt: compare(d, a, b, TstOp::kL, TstType::kU32, kScAllOnes); break;
      case TgsiOp::Usge: compare(d, a, b, TstOp::kGe, TstType::kU32, kScAllOnes); break;
      case TgsiOp::Islt: compare(d, a, b, TstOp::kL, TstType::kS32, kScAllOnes); break;
      case TgsiOp::Isge: compare(d, a, b, TstOp::kGe, TstType::kS32, kScAllOnes); break;
      case TgsiOp::Uadd: imadd(d, a, constant(1), b, false); break;
      case TgsiOp::Umul: imadd(d, a, b, constant(0), false); break;
      case TgsiOp::Umad: imadd(d, a, b, cc, false); break;
      case TgsiOp::UmulHi: umul_hi(d, a, b); break;
      case TgsiOp::And: logical(d, a, b, LogicalOp::kAnd); break;
      case TgsiOp::Or: logical(d, a, b, LogicalOp::kOr); break;
      case TgsiOp::Xor: logical(d, a, b, LogicalOp::kXor); break;
      case TgsiOp::Not: logical(d, a, constant(kAllOnes), LogicalOp::kXor); break;
      case TgsiOp::Shl: shift(d, a, b, Shift2Op::kLsl); break;
      case TgsiOp::Ushr: shift(d, a, b, Shift2Op::kShr); break;
      case TgsiOp::Ishr: shift(d, a, b, Shift2Op::kAsrTwb); break;
      case TgsiOp::Ineg: imadd(d, negated(a), constant(1), constant(0), true); break;
      case TgsiOp::Imax: minmax(d, a, b, TstType::kS32, true); break;
      case TgsiOp::Imin: minmax(d, a, b, TstType::kS32, false); break;
      case TgsiOp::Umax: minmax(d, a, b, TstType::kU32, true); break;
      case TgsiOp::Umin: minmax(d, a, b, TstType::kU32, false); break;
      case TgsiOp::F2i: pack(d, a, PckFormat::kS32); break;
      case TgsiOp::F2u: pack(d, a, PckFormat::kU32); break;
      case TgsiOp::I2f: unpack(d, a, PckFormat::kS32); break;
      case TgsiOp::U2f: unpack(d, a, PckFormat::kU32); break;
      case TgsiOp::Ucmp: select(d, a, TstOp::kZ, TstType::kU32, cc, b); break;
      default:
        return fail(Fail::Unsupported, "an opcode this backend does not translate");
    }
    if (fail_ != Fail::None) return false;
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;
    Opnd d;
    if (!target(inst.dst, c, &d)) return false;
    if (inst.dst.saturate) add(d, results[c], constant(kF32NegZero), true);
    else if (staged) mov(d, results[c]);
  }
  return fail_ == Fail::None;
}

bool Translator::finish() {
  if (groups_.count() == 0) [[unlikely]] return fail(Fail::Internal, "no instruction groups");
  const uint64_t capacity = groups_.count() * kUscMaxGroupBytes + kUscIcacheAlign * 2;
  List<uint8_t> bytes(allocator_);
  if (!bytes.resize(capacity)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
  UscAssembly assembly;
  if (usc_assemble(groups_.view(), bytes.view(), &assembly) != UscStatus::Ok) [[unlikely]]
    return fail(Fail::Internal, "the instruction groups could not be assembled");
  if (options_.max_code_bytes != 0 && assembly.bytes > options_.max_code_bytes) [[unlikely]]
    return fail(Fail::TooLarge, "the code is larger than ShaderOptions::max_code_bytes");
  out_.code.clear();
  if (!out_.code.append(ConstByteView(bytes.view().first(assembly.bytes)))) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");

  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = p_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  m.code_bytes = assembly.bytes;
  m.code_alignment = kUscIcacheAlign;
  m.input_count = p_.inputs;
  for (uint32_t i = 0; i < p_.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = p_.input_semantic[i];
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    l.location = p_.fragment ? (slot_[i] == kNone ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(slot_[i])) : static_cast<uint16_t>(i);
  }
  m.output_count = p_.outputs;
  for (uint32_t i = 0; i < p_.outputs && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
    gpu::ShaderLink& l = m.outputs[i];
    l.semantic = p_.output_semantic[i];
    l.semantic_index = p_.output_semantic_index[i];
    l.location = p_.fragment ? (i == depth_output_ ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(p_.output_semantic_index[i]))
                             : (slot_[i] == kNone ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(slot_[i]));
  }
  m.attributes_used = p_.fragment ? 0 : attributes_;
  m.samplers_used = samplers_used_;
  m.constant_rows = constant_rows_;
  m.discards = false;
  m.writes_depth = depth_output_ != kNone;

  // The shared registers in order: CONST rows, IMM rows, literals.
  out_.uniforms.clear();
  for (uint32_t r = 0; r < p_.consts; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      u.kind = gpu::ShaderUniform::Kind::Constant;
      u.index = static_cast<uint16_t>(r);
      u.component = static_cast<uint8_t>(c);
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
    }
  }
  for (const gcn::TgsiImmediate& imm : p_.immediates) {
    static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
    // TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the kernel has no floating point, so the bits are read as
    // bytes within the object (trivially copyable, no padding, little-endian targets).
    const ConstByteView raw(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
    for (uint32_t c = 0; c < 4; ++c) {
      const ConstByteView v = raw.subview(c * 4, 4);
      gpu::ShaderUniform u;
      u.kind = gpu::ShaderUniform::Kind::Literal;
      u.bits = static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
    }
  }
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxSamplers; ++i) {
    if (texture_base_[i] == kNone) continue;
    for (uint32_t w = 0; w < usc_uniform::kTextureStateWords; ++w) {
      gpu::ShaderUniform u;
      u.kind = gpu::ShaderUniform::Kind::Target;
      u.bits = usc_uniform::texture_word(i, w);
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
    }
  }
  for (uint32_t i = 0; i < literal_count_; ++i) {
    gpu::ShaderUniform u;
    u.kind = gpu::ShaderUniform::Kind::Literal;
    u.bits = literals_[i];
    if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(Fail::OutOfMemory, "out of memory");
  }
  m.uniform_count = static_cast<uint32_t>(out_.uniforms.count());
  if (m.uniform_count > gpu::ShaderMetadata::kMaxUniforms) [[unlikely]] return fail(Fail::TooLarge, "more uniforms than ShaderMetadata counts");

  m.target[usc_target::kTemporaries] = temporaries_;
  m.target[usc_target::kSharedRegisters] = m.uniform_count;
  m.target[usc_target::kVertexInputs] = p_.fragment ? 0 : 4 * p_.inputs;
  m.target[usc_target::kPointSizeOffset] = (!p_.fragment && point_size_) ? 4 + 4 * slots_ : kNone;
  m.target[usc_target::kVaryingSlots] = slots_;
  m.target[usc_target::kFlatSlots] = p_.fragment ? 0 : flat_slots_;
  const bool position_w = (position_reads_ & 8u) != 0;
  uint32_t sets = slots_ != 0 ? 1 + 4 * slots_ : position_w ? 1 : 0;
  if (z_set_ != kNone) sets = z_set_ + 1;
  m.target[usc_target::kCoefficients] = p_.fragment ? 4 * sets : 0;
  m.target[usc_target::kCoefficientW] = p_.fragment && (perspective_ || position_w) ? 0 : kNone;
  m.target[usc_target::kCoefficientZ] = p_.fragment ? z_set_ : kNone;
  m.target[usc_target::kGroups] = assembly.groups;
  m.target[usc_target::kDepthFeedback] = depth_output_ != kNone ? 1u : 0u;
  m.target[usc_target::kTextureStateBase] = texture_first_;
  m.target[usc_target::kTextureCount] = texture_count_;
  uint32_t plain_2d = 0;
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxSamplers; ++i)
    plain_2d |= ((samplers_used_ >> i & 1u) != 0 && p_.sampler_target[i] == gcn::TgsiShader::kTarget2D ? 1u : 0u) << i;
  m.target[usc_target::kTextureTargets2D] = plain_2d;
  return true;
}

gpu::ShaderError Translator::run() {
  if (layout() && prologue()) {
    for (const gcn::TgsiInst& inst : p_.instructions) {
      if (!translate(inst)) break;
      if (inst.op == TgsiOp::End) break;
    }
    if (fail_ == Fail::None && depth_ != 0) [[unlikely]] fail(Fail::Parse, "an IF block without ENDIF");
    if (fail_ == Fail::None) {
      line_ = 0;
      if (epilogue() && !finish()) [[unlikely]] {
        // fail_ holds the reason
      }
    }
  }
  switch (fail_) {
    case Fail::None: return gpu::ShaderError::None;
    case Fail::Unsupported: return gpu::ShaderError::Unsupported;
    case Fail::TooLarge: return gpu::ShaderError::TooLarge;
    case Fail::OutOfMemory: return gpu::ShaderError::OutOfMemory;
    case Fail::Parse: return gpu::ShaderError::Parse;
    case Fail::Internal: return gpu::ShaderError::Unsupported;
  }
  return gpu::ShaderError::Unsupported;
}

}  // namespace

namespace {

gpu::ShaderError compile_program(allocators::IAllocator& allocator, const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                 ArrayView<const UscColourFormat> formats, ArrayView<const UscVertexFormat> inputs, uint32_t point_size,
                                 ArrayView<const gpu::ShaderLink> flat_outputs, gpu::ShaderBinary& out) {
  out.message = "";
  out.line = 0;
  out.metadata = gpu::ShaderMetadata{};
  if (source.stage != gpu::ShaderBackendStage::Vertex && source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    out.message = "the USC backend compiles vertex and fragment programs";
    return gpu::ShaderError::BadArgument;
  }
  UscColourFormat chosen[kMaxColourTargets] = {};
  for (uint32_t t = 0; t < kMaxColourTargets; ++t) {
    const UscColourFormat* f = formats.try_at(t);
    if (f == nullptr) break;
    if (*f != UscColourFormat::F32x4 && *f != UscColourFormat::U8888) [[unlikely]] {
      out.message = "a colour target format the USC backend does not know";
      return gpu::ShaderError::BadArgument;
    }
    chosen[t] = *f;
  }
  if (source.stage == gpu::ShaderBackendStage::Fragment && formats.size() < options.color_targets && options.color_targets <= kMaxColourTargets)
      [[unlikely]] {
    out.message = "fewer colour target formats than colour targets";
    return gpu::ShaderError::BadArgument;
  }
  UscVertexFormat vertex[gcn::TgsiShader::kMaxInputs];
  for (UscVertexFormat& f : vertex) f = UscVertexFormat::Float4;
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxInputs; ++i) {
    const UscVertexFormat* f = inputs.try_at(i);
    if (f == nullptr) break;
    if (static_cast<uint32_t>(*f) >= kUscVertexFormats) [[unlikely]] {
      out.message = "a vertex input format the USC backend does not know";
      return gpu::ShaderError::BadArgument;
    }
    vertex[i] = *f;
  }
  if (inputs.size() > gcn::TgsiShader::kMaxInputs) [[unlikely]] {
    out.message = "more vertex input formats than TGSI inputs";
    return gpu::ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator);
  gpu::ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  Translator translator(allocator, *program, options, chosen, vertex, point_size, flat_outputs, out);
  return translator.run();
}

}  // namespace

uint32_t usc_vertex_format_bytes(UscVertexFormat format) {
  const uint32_t value = static_cast<uint32_t>(format);
  if (value >= kUscVertexFormats) return 0;
  if (vertex_packed(format)) return 4;
  const uint32_t field = vertex_field_bits(vertex_type(format)) / 8;
  return field * vertex_components(format);
}

gpu::ShaderError PvrRogueShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  constexpr UscColourFormat kAllF32[kMaxColourTargets] = {};
  return compile_program(allocator_, source, options, ArrayView<const UscColourFormat>(kAllF32, kMaxColourTargets), ArrayView<const UscVertexFormat>(), kNone,
                         ArrayView<const gpu::ShaderLink>(), out);
}

gpu::ShaderError PvrRogueShaderBackend::compile_for_targets(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                                            ArrayView<const UscColourFormat> formats, gpu::ShaderBinary& out) const {
  return compile_program(allocator_, source, options, formats, ArrayView<const UscVertexFormat>(), kNone, ArrayView<const gpu::ShaderLink>(), out);
}

gpu::ShaderError PvrRogueShaderBackend::compile_vertex(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                                       ArrayView<const UscVertexFormat> inputs, gpu::ShaderBinary& out, bool point_size,
                                                       uint32_t point_size_bits, ArrayView<const gpu::ShaderLink> flat_outputs) const {
  if (source.stage != gpu::ShaderBackendStage::Vertex) [[unlikely]] {
    out.message = "vertex input formats are for vertex programs";
    return gpu::ShaderError::BadArgument;
  }
  constexpr UscColourFormat kAllF32[kMaxColourTargets] = {};
  return compile_program(allocator_, source, options, ArrayView<const UscColourFormat>(kAllF32, kMaxColourTargets), inputs,
                         point_size ? point_size_bits : kNone, flat_outputs, out);
}

bool usc_build_end_of_tile(uint32_t targets, uint32_t first_shared, ByteBuffer& code) {
  code.clear();
  if (targets == 0 || targets > kMaxColourTargets || first_shared > kUscSharedRegisters - 2 * targets) [[unlikely]] return false;
  UscGroup groups[kMaxColourTargets];
  for (uint32_t t = 0; t < targets; ++t) {
    const bool last = t + 1 == targets;
    Spec s;
    PartSpec& be = s.phase[kUscPhaseBackend];
    be.present = true;
    be.set = BitSet::kBackend;
    be.variant = static_cast<uint32_t>(BackendVariant::kEmitpix);
    be.add(usc_value(BackendField::kFreep, last ? 1u : 0u));
    s.src[0] = make_reg(Regbank::kShared, first_shared + 2 * t);       // PBE state word 0
    s.src[2] = make_reg(Regbank::kShared, first_shared + 2 * t + 1);   // PBE state word 1
    s.end = last;
    if (!build_group(s, &groups[t])) [[unlikely]] return false;
    groups[t].iss = UscPart{};   // EMITPIX reads its two sources directly: no internal source selector
  }
  uint8_t bytes[kMaxColourTargets * kUscMaxGroupBytes + 2 * kUscIcacheAlign] = {};
  UscAssembly assembly;
  if (usc_assemble(ArrayView<const UscGroup>(groups, targets), ArrayView<uint8_t>(bytes), &assembly) != UscStatus::Ok) [[unlikely]] return false;
  return code.append(ConstByteView(bytes, assembly.bytes));
}

}  // namespace hardware::pvr_rogue
