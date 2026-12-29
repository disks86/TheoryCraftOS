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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Kernels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4KernelCode.hpp"

namespace hardware::intel_gen4 {

namespace e = intel_eu;
using e::Mnemonic;
using e::Operand;
using e::Type;
using kcode::Code;

// --- Selectors and constants -------------------------------------------------------------------------------------------------------

bool mpeg2_key_valid(const Mpeg2KernelKey& k) {
  if (k.picture == Mpeg2Picture::Field && k.field_dct) [[unlikely]] return false;
  if (k.prediction == Mpeg2Prediction::Intra) return k.motion == Mpeg2Motion::FramePrediction;
  if (k.picture == Mpeg2Picture::Frame) return k.motion != Mpeg2Motion::Prediction16x8;
  return k.motion != Mpeg2Motion::FramePrediction;
}

bool mpeg2_selector_key(Mpeg2Picture picture, uint32_t selector, Mpeg2KernelKey* out) {
  const uint32_t limit = picture == Mpeg2Picture::Frame ? kMpeg2FrameSelectors : kMpeg2FieldSelectors;
  if (selector >= limit) [[unlikely]] return false;
  // 3.1: 0 intra, 1/2 forward, 3 dual prime (delivered as bidirectional field prediction), 4/5 backward, 6/7 bidirectional; the odd
  // ones field prediction in frame pictures and 16x8 in field pictures; 8..15 the same with field DCT.
  static constexpr Mpeg2Prediction kPrediction[8] = {Mpeg2Prediction::Intra,         Mpeg2Prediction::Forward,
                                                     Mpeg2Prediction::Forward,       Mpeg2Prediction::Bidirectional,
                                                     Mpeg2Prediction::Backward,      Mpeg2Prediction::Backward,
                                                     Mpeg2Prediction::Bidirectional, Mpeg2Prediction::Bidirectional};
  const uint32_t s = selector & 7u;
  Mpeg2KernelKey k;
  k.picture = picture;
  k.prediction = kPrediction[s];
  k.field_dct = selector >= 8;
  const bool second_form = s == 2 || s == 5 || s == 7;
  if (picture == Mpeg2Picture::Frame) {
    k.motion = (second_form || s == 3) ? Mpeg2Motion::FieldPrediction : Mpeg2Motion::FramePrediction;
  } else {
    k.motion = second_form ? Mpeg2Motion::Prediction16x8 : Mpeg2Motion::FieldPrediction;
  }
  if (k.prediction == Mpeg2Prediction::Intra) k.motion = Mpeg2Motion::FramePrediction;
  *out = k;
  return true;
}

uint32_t mpeg2_quantiser_scale(bool q_scale_type, uint32_t code) {
  // ISO/IEC 13818-2 table 7-6.
  static constexpr uint8_t kNonLinear[32] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 18,  20,  22,
                                             24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};
  if (code == 0 || code > 31) [[unlikely]] return 0;
  return q_scale_type ? kNonLinear[code] : 2u * code;
}

MemStatus build_mpeg2_constants(const uint8_t (&intra_matrix)[64], const uint8_t (&non_intra_matrix)[64], bool q_scale_type,
                                ArrayView<uint8_t> out) {
  if (out.size() != kMpeg2ConstantBytes) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < 64; ++i)
    if (intra_matrix[i] == 0 || non_intra_matrix[i] == 0) [[unlikely]] return MemStatus::BadArgument;
  out.fill(0);
  for (uint32_t i = 0; i < 64; ++i) {
    out[i] = intra_matrix[i];
    out[64 + i] = non_intra_matrix[i];
  }
  for (uint32_t code = 1; code < 32; ++code) out[128 + code] = static_cast<uint8_t>(mpeg2_quantiser_scale(q_scale_type, code));
  return MemStatus::Ok;
}

namespace {

// --- Registers ---------------------------------------------------------------------------------------------------------------------

constexpr uint16_t kIntraW = 1, kNonIntraW = 3, kScaleTable = 5;
constexpr uint16_t kParam = 1 + kMpeg2ConstantRegisters;   // 3.1's R1
constexpr uint16_t kCoef = kParam + 1;                     // 24 registers at most
constexpr uint16_t kRes = kCoef + 24;                      // the residual: 4 registers per block, row r at (r / 2), byte (r & 1) * 16
constexpr uint16_t kX = kRes + 24, kT = kX + 8, kU = kT + 8;   // the transform's three 8-register blocks
constexpr uint16_t kBuf = kX;                              // the reference rows of a prediction (17 registers), after the transforms
constexpr uint16_t kP = kU + 8, kQ = kP + 16;              // the two predictions, one row per register
constexpr uint16_t kS = kQ + 16;                           // scalars of the block loop
constexpr uint16_t kM = kS + 1;                            // scalars of a prediction piece
constexpr uint16_t kA = kM + 1;                            // addresses and the macroblock position
constexpr uint16_t kY = kA + 1;                            // the read header's row
constexpr uint16_t kF = kY + 1;                            // field-picture scalars
constexpr uint16_t kHeader = kF + 1, kTmp = kHeader + 1, kTmp2 = kTmp + 1;
constexpr uint16_t kEnd = 127;
static_assert(kBuf + 17 <= kP, "the prediction's reference rows overlap the predictions");
static_assert(kTmp2 < kEnd, "the kernel's registers do not fit");

// S: .0 block index, .1 coefficient address, .2 residual address, .3 coded-block bit, .4 quantiser scale (word), .5 intra DC shift,
//    .6 mismatch control enabled, .7 temporary.
// M: .0 mvx, .1 mvy, .2 hx, .3 hy, .4 x, .5 y, .6 x & 3, .7 x & ~3.
// A: .0..3 the four interpolation addresses, .4 mbx, .5 mby, .6 temporary, .7 read variant.
// F: .0 the picture's parity (1 bottom field), .1 second field of a P picture.
Operand sc(uint16_t r, uint32_t i, Type t = Type::D) { return kcode::scalar(r, i, t); }
Operand scd(uint16_t r, uint32_t i, Type t = Type::D) { return e::grf_dst(r, static_cast<uint8_t>(4 * i), t); }
Operand wimm(int32_t v) { return e::immediate(Type::W, static_cast<uint16_t>(v)); }
Operand reg_src(uint16_t r, uint8_t at, Type t, uint8_t n) {
  return e::grf(r, at, t, e::Region{n, n, 1});
}
Operand ind(int16_t imm, Type t, uint8_t n) {
  Operand o = kcode::ind_src(imm, t, n);
  o.region = n == 1 ? e::kScalarRegion : e::Region{n, n, 1};
  return o;
}

// The constants of the inverse DCT: a(k, n) = c(k) cos((2n + 1) k pi / 16), c(0) = sqrt(1/8), c(k) = 1/2 otherwise.
float cos16(uint32_t m) {
  static constexpr float kCos[9] = {1.0f,
                                    0.98078528040323044913f,
                                    0.92387953251128675613f,
                                    0.83146961230254523708f,
                                    0.70710678118654752440f,
                                    0.55557023301960222474f,
                                    0.38268343236508977173f,
                                    0.19509032201612826785f,
                                    0.0f};
  m &= 31u;
  if (m > 16) m = 32 - m;   // cos(2 pi - t) = cos(t)
  if (m > 8) return -kCos[16 - m];
  return kCos[m];
}
float basis(uint32_t k, uint32_t n) {
  const float c = k == 0 ? 0.35355339059327376220f : 0.5f;
  return c * cos16((2 * n + 1) * k);
}

struct Piece {
  bool chroma = false;
  uint8_t plane = 0;             // 0 Y, 1 Cb, 2 Cr
  uint8_t mv = 4;                // the vector's dword in R1 (4..7)
  int8_t select_bit = -1;        // the R1.0 bit naming the reference field; -1: frame access
  bool backward = false;
  bool same_frame = false;       // field pictures, forward: the second field of a P picture may read the current frame
  uint32_t y_shift = 4;          // origin row = (mby << y_shift) + y_add
  uint32_t y_add = 0;
  uint32_t rows = 16;
  uint16_t dst = kP;
  uint32_t dst_row = 0, dst_step = 1;
};

class Mpeg2Code {
 public:
  Mpeg2Code(Code& c, const Mpeg2KernelKey& key) : c_(c), k_(key), g_(c.device().generation) {}

  void set_a0(const Operand& address) {
    Operand w = address;
    w.type = Type::UW;
    c_.op(Mnemonic::Mov, 1, kcode::a0_dst(), w);
  }

  // Clamp n elements of `v` (type t) to [lo, hi]: CMP into f0.0 and a predicated SEL keeping the value where it is in range.
  void clamp(uint8_t n, const Operand& dst, const Operand& src, const Operand& lo, const Operand& hi) {
    c_.cmp(n, kcode::kLe, src, hi);
    c_.op_pred(Mnemonic::Sel, n, dst, src, hi);
    c_.cmp(n, kcode::kGe, src, lo);
    c_.op_pred(Mnemonic::Sel, n, dst, src, lo);
  }

  void prologue() {
    // The macroblock position (R1.3: vertical 26:20, horizontal 10:4).
    c_.op(Mnemonic::Shr, 1, scd(kA, 4, Type::UD), sc(kParam, 3, Type::UD), kcode::udimm(4));
    c_.op(Mnemonic::And, 1, scd(kA, 4, Type::UD), sc(kA, 4, Type::UD), kcode::udimm(0x7F));
    c_.op(Mnemonic::Shr, 1, scd(kA, 5, Type::UD), sc(kParam, 3, Type::UD), kcode::udimm(20));
    c_.op(Mnemonic::And, 1, scd(kA, 5, Type::UD), sc(kA, 5, Type::UD), kcode::udimm(0x7F));
    if (k_.picture == Mpeg2Picture::Field) {
      // The parity from the picture structure (R1.2 17:16: 1 top, 2 bottom) and whether a forward reference of the opposite parity
      // is the first field of this frame: the second field (R1.0 bit 27) of a P picture (R1.2 19:18 = 2).
      c_.op(Mnemonic::Shr, 1, scd(kF, 0, Type::UD), sc(kParam, 2, Type::UD), kcode::udimm(17));
      c_.op(Mnemonic::And, 1, scd(kF, 0, Type::UD), sc(kF, 0, Type::UD), kcode::udimm(1));
      c_.op(Mnemonic::Shr, 1, scd(kF, 1, Type::UD), sc(kParam, 0, Type::UD), kcode::udimm(27));
      c_.op(Mnemonic::And, 1, scd(kF, 1, Type::UD), sc(kF, 1, Type::UD), kcode::udimm(1));
      c_.op(Mnemonic::Shr, 1, scd(kF, 2, Type::UD), sc(kParam, 2, Type::UD), kcode::udimm(18));
      c_.op(Mnemonic::And, 1, scd(kF, 2, Type::UD), sc(kF, 2, Type::UD), kcode::udimm(3));
      c_.cmp(1, kcode::kNz, sc(kF, 2, Type::UD), kcode::udimm(2));
      c_.op_pred(Mnemonic::Mov, 1, scd(kF, 1, Type::UD), kcode::udimm(0));
    }
    {
      // The quantiser scale from the table in r5 (indexed by quantiser_scale_code, R1.2 4:0).
      c_.op(Mnemonic::And, 1, scd(kS, 7, Type::UD), sc(kParam, 2, Type::UD), kcode::udimm(31));
      c_.op(Mnemonic::Add, 1, scd(kS, 7, Type::UD), sc(kS, 7, Type::UD), kcode::udimm(kScaleTable * 32u));
      set_a0(sc(kS, 7, Type::UD));
      c_.op(Mnemonic::Mov, 1, scd(kS, 4, Type::W), ind(0, Type::UB, 1));
      // Intra DC multiplier 8 >> intra_dc_precision (R1.2 14:13) as a shift.
      c_.op(Mnemonic::Shr, 1, scd(kS, 5, Type::UD), sc(kParam, 2, Type::UD), kcode::udimm(13));
      c_.op(Mnemonic::And, 1, scd(kS, 5, Type::UD), sc(kS, 5, Type::UD), kcode::udimm(3));
      c_.op(Mnemonic::Add, 1, scd(kS, 5, Type::D), neg(sc(kS, 5, Type::D)), kcode::dimm(3));
      // Mismatch control unless R1.2 bit 12 disables it.
      c_.op(Mnemonic::Shr, 1, scd(kS, 6, Type::UD), sc(kParam, 2, Type::UD), kcode::udimm(12));
      c_.op(Mnemonic::And, 1, scd(kS, 6, Type::UD), sc(kS, 6, Type::UD), kcode::udimm(1));
      c_.op(Mnemonic::Xor, 1, scd(kS, 6, Type::UD), sc(kS, 6, Type::UD), kcode::udimm(1));
    }
  }

  static Operand neg(Operand o) {
    o.negate = true;
    return o;
  }

  // --- Dequantisation and inverse DCT of the blocks --------------------------------------------------------------------------------

  void blocks() {
    const bool intra = k_.prediction == Mpeg2Prediction::Intra;
    c_.op(Mnemonic::Mov, 1, scd(kS, 0, Type::UD), kcode::udimm(0));
    c_.op(Mnemonic::Mov, 1, scd(kS, 1, Type::UD), kcode::udimm(kCoef * 32u));
    c_.op(Mnemonic::Mov, 1, scd(kS, 2, Type::UD), kcode::udimm(kRes * 32u));
    c_.op(Mnemonic::Mov, 1, scd(kS, 3, Type::UD), kcode::udimm(1u << 11));   // R1.2 11:6, block 0 (Y0) the most significant bit
    const e::Label loop = c_.label(), uncoded = c_.label(), next = c_.label();
    c_.bind(loop);
    if (!intra) {
      // An intra macroblock codes every block; otherwise the coded block pattern says which ones have coefficients.
      c_.test(1, sc(kParam, 2, Type::UD), sc(kS, 3, Type::UD));
      c_.jump_if(uncoded, true);
    }
    dequantise(intra);
    idct();
    if (!intra) {
      c_.jump(next);
      c_.bind(uncoded);
      set_a0(sc(kS, 2, Type::UD));
      for (int16_t i = 0; i < 4; ++i) c_.op(Mnemonic::Mov, 8, kcode::ind_dst(static_cast<int16_t>(i * 32), Type::UD), kcode::udimm(0));
    }
    c_.bind(next);
    c_.op(Mnemonic::Shr, 1, scd(kS, 3, Type::UD), sc(kS, 3, Type::UD), kcode::udimm(1));
    c_.op(Mnemonic::Add, 1, scd(kS, 2, Type::UD), sc(kS, 2, Type::UD), kcode::udimm(128));
    c_.op(Mnemonic::Add, 1, scd(kS, 0, Type::UD), sc(kS, 0, Type::UD), kcode::udimm(1));
    c_.cmp(1, kcode::kL, sc(kS, 0, Type::UD), kcode::udimm(6));
    c_.jump_if(loop);
  }

  // ISO/IEC 13818-2 7.4.2 on the next coded block: X (D) the levels, T (D) the coefficients, then X (F) for the transform.
  void dequantise(bool intra) {
    set_a0(sc(kS, 1, Type::UD));
    for (uint16_t r = 0; r < 8; ++r) c_.op(Mnemonic::Mov, 8, kcode::d(kX + r, 0), ind(static_cast<int16_t>(r * 16), Type::W, 8));
    c_.op(Mnemonic::Add, 1, scd(kS, 1, Type::UD), sc(kS, 1, Type::UD), kcode::udimm(128));
    const uint16_t matrix = intra ? kIntraW : kNonIntraW;
    for (uint16_t r = 0; r < 8; ++r) {
      const Operand x = kcode::d(kX + r, 0, 8), t = kcode::d(kT + r, 0, 8), u = kcode::d(kU, 0, 8);
      const Operand td = kcode::d(kT + r, 0), ud = kcode::d(kU, 0);
      // 2 QF + k: k = 0 for intra blocks, sign(QF) otherwise.
      c_.op(Mnemonic::Shl, 8, td, x, kcode::udimm(1));
      if (!intra) {
        c_.op(Mnemonic::Asr, 8, ud, x, kcode::udimm(31));          // -1 where QF < 0
        c_.op(Mnemonic::Add, 8, td, t, u);
        c_.op(Mnemonic::Asr, 8, ud, neg(x), kcode::udimm(31));     // -1 where QF > 0
        c_.op(Mnemonic::Add, 8, td, t, neg(u));
      }
      // x W[v][u] (the 16-bit source first: these chips multiply 16 x 32 bits), x quantiser_scale.
      c_.op(Mnemonic::Mul, 8, td, reg_src(static_cast<uint16_t>(matrix + r / 4), static_cast<uint8_t>((r % 4) * 8), Type::UB, 8), t);
      c_.op(Mnemonic::Mul, 8, td, sc(kS, 4, Type::W), t);
      // / 32 toward zero: add 31 to negative values before the arithmetic shift.
      c_.op(Mnemonic::Asr, 8, ud, t, kcode::udimm(31));
      c_.op(Mnemonic::And, 8, ud, u, kcode::udimm(31));
      c_.op(Mnemonic::Add, 8, td, t, u);
      c_.op(Mnemonic::Asr, 8, td, t, kcode::udimm(5));
      clamp(8, td, t, kcode::dimm(-2048), kcode::dimm(2047));
    }
    if (intra) {
      // F[0][0] = intra_dc_mult x QF[0][0].
      c_.op(Mnemonic::Shl, 1, kcode::d(kT, 0), sc(kX, 0), sc(kS, 5, Type::UD));
      clamp(1, kcode::d(kT, 0), sc(kT, 0), kcode::dimm(-2048), kcode::dimm(2047));
    }
    // Mismatch control (7.4.4): when the sum of the coefficients is even, toggle the least significant bit of F[7][7]. The sum's parity
    // is the XOR of all the coefficients' low bits.
    c_.op(Mnemonic::Xor, 8, kcode::d(kU, 0), kcode::d(kT, 0, 8), kcode::d(kT + 1, 0, 8));
    for (uint16_t r = 2; r < 8; ++r) c_.op(Mnemonic::Xor, 8, kcode::d(kU, 0), kcode::d(kU, 0, 8), kcode::d(kT + r, 0, 8));
    c_.op(Mnemonic::Xor, 4, kcode::d(kU, 0), reg_src(kU, 0, Type::D, 4), reg_src(kU, 16, Type::D, 4));
    c_.op(Mnemonic::Xor, 2, kcode::d(kU, 0), reg_src(kU, 0, Type::D, 2), reg_src(kU, 8, Type::D, 2));
    c_.op(Mnemonic::Xor, 1, kcode::d(kU, 0), sc(kU, 0), sc(kU, 1));
    c_.op(Mnemonic::Xor, 1, kcode::d(kU, 0), sc(kU, 0), kcode::dimm(1));
    c_.op(Mnemonic::And, 1, kcode::d(kU, 0), sc(kU, 0), sc(kS, 6));
    c_.op(Mnemonic::And, 1, kcode::d(kU, 0), sc(kU, 0), kcode::dimm(1));
    c_.op(Mnemonic::Xor, 1, kcode::d(kT + 7, 28), sc(kT + 7, 7), sc(kU, 0));
    for (uint16_t r = 0; r < 8; ++r) c_.op(Mnemonic::Mov, 8, kcode::f(kX + r, 0), kcode::d(kT + r, 0, 8));
  }

  // One pass of the 1-D transform over rows: out_n = sum_k a(k, n) in_k, by the even and odd halves (out_n = E_n + O_n,
  // out_{7-n} = E_n - O_n, since a(k, 7 - n) = (-1)^k a(k, n)). E in U0..U3, O in U4..U7.
  void pass(uint16_t in, uint16_t out) {
    for (uint32_t n = 0; n < 4; ++n) {
      for (uint32_t odd = 0; odd < 2; ++odd) {
        const uint16_t acc = static_cast<uint16_t>(kU + odd * 4 + n);
        for (uint32_t j = 0; j < 4; ++j) {
          const uint32_t k = 2 * j + odd;
          const Operand src = kcode::f(static_cast<uint16_t>(in + k), 0, 8);
          if (j == 0) {
            c_.op(Mnemonic::Mul, 8, kcode::f(acc, 0), src, kcode::fimm(basis(k, n)));
          } else {
            c_.op(Mnemonic::Mul, 8, kcode::f(kTmp, 0), src, kcode::fimm(basis(k, n)));
            c_.op(Mnemonic::Add, 8, kcode::f(acc, 0), kcode::f(acc, 0, 8), kcode::f(kTmp, 0, 8));
          }
        }
      }
    }
    for (uint16_t n = 0; n < 4; ++n) {
      const Operand ev = kcode::f(static_cast<uint16_t>(kU + n), 0, 8), od = kcode::f(static_cast<uint16_t>(kU + 4 + n), 0, 8);
      c_.op(Mnemonic::Add, 8, kcode::f(static_cast<uint16_t>(out + n), 0), ev, od);
      c_.op(Mnemonic::Add, 8, kcode::f(static_cast<uint16_t>(out + 7 - n), 0), ev, neg(od));
    }
  }
  // dst row k element n = src row n element k, two elements of a column at a time (a <8;1,0> region across two registers).
  void transpose(uint16_t src, uint16_t dst) {
    for (uint16_t k = 0; k < 8; ++k)
      for (uint16_t n = 0; n < 8; n += 2)
        c_.op(Mnemonic::Mov, 2, kcode::f(static_cast<uint16_t>(dst + k), static_cast<uint8_t>(4 * n)),
              e::grf(static_cast<uint16_t>(src + n), static_cast<uint8_t>(4 * k), Type::F, e::Region{8, 1, 0}));
  }

  void idct() {
    pass(kX, kT);        // columns: T_y = sum_v a(v, y) F_v
    transpose(kT, kX);
    pass(kX, kT);        // rows: T_x[y] = the sample at (x, y)
    transpose(kT, kX);   // X_y[x]
    set_a0(sc(kS, 2, Type::UD));
    for (uint16_t r = 0; r < 8; ++r) {
      const Operand x = kcode::f(static_cast<uint16_t>(kX + r), 0, 8), xd = kcode::f(static_cast<uint16_t>(kX + r), 0);
      // Round to nearest, halves up (floor(x + 0.5)), then saturate to [-256, 255] (IEEE 1180).
      c_.op(Mnemonic::Add, 8, xd, x, kcode::fimm(0.5f));
      c_.op(Mnemonic::Rndd, 8, xd, x);
      clamp(8, xd, x, kcode::fimm(-256.0f), kcode::fimm(255.0f));
      c_.op(Mnemonic::Mov, 8, kcode::ind_dst(static_cast<int16_t>(r * 16), Type::W), x);
    }
  }

  // --- Prediction -------------------------------------------------------------------------------------------------------------------

  void read_rows(const Piece& p, uint8_t bti, e::MediaFieldAccess field) {
    const uint32_t width = p.chroma ? 12u : 20u, pitch = p.chroma ? 16u : 32u, max_rows = p.chroma ? 16u : 8u;
    const uint32_t rows = p.rows + 1;
    for (uint32_t s = 0; s < rows; s += max_rows) {
      const uint32_t n = rows - s < max_rows ? rows - s : max_rows;
      c_.op(Mnemonic::Add, 1, scd(kY, 0), sc(kM, 5), kcode::dimm(static_cast<int32_t>(s)));
      e::MediaBlockMessage m;
      m.write = false;
      m.binding_table_index = bti;
      m.field = field;
      m.width = static_cast<uint8_t>(width);
      m.height = static_cast<uint8_t>(n);
      m.path = e::MediaReadPath::SamplerCache;
      c_.sequence(e::media_block_header_code(c_.device(), m, e::grf_dst(kHeader, 0, Type::UD), sc(kM, 7), sc(kY, 0)));
      e::MediaBlockSend send;
      send.message = m;
      send.payload = e::grf(kHeader, 0, Type::UD);
      send.response = e::grf_dst(static_cast<uint16_t>(kBuf + s * pitch / 32), 0, Type::UW);
      emit(e::build_media_block_send(c_.device(), send));
    }
  }

  void emit(const Optional<e::Instruction>& i) {
    if (!i.has_value()) [[unlikely]] {
      c_.sequence(Optional<e::InstructionSequence>{});   // records the failure
      return;
    }
    c_.emit(i.value());
  }

  void predict(const Piece& p) {
    const Operand mvx = sc(kM, 0), mvy = sc(kM, 1);
    // Vector components: horizontal in bits 15:0, vertical in 31:16, both signed half samples.
    c_.op(Mnemonic::Mov, 1, scd(kM, 0), e::grf(kParam, static_cast<uint8_t>(4 * p.mv), Type::W, e::kScalarRegion));
    c_.op(Mnemonic::Mov, 1, scd(kM, 1), e::grf(kParam, static_cast<uint8_t>(4 * p.mv + 2), Type::W, e::kScalarRegion));
    if (p.chroma) {
      // 7.6.3.7: vector / 2 toward zero.
      for (uint32_t i = 0; i < 2; ++i) {
        c_.op(Mnemonic::Shr, 1, scd(kA, 6, Type::UD), sc(kM, i, Type::UD), kcode::udimm(31));
        c_.op(Mnemonic::Add, 1, scd(kM, i), sc(kM, i), sc(kA, 6));
        c_.op(Mnemonic::Asr, 1, scd(kM, i), sc(kM, i), kcode::udimm(1));
      }
    }
    c_.op(Mnemonic::And, 1, scd(kM, 2), mvx, kcode::dimm(1));
    c_.op(Mnemonic::And, 1, scd(kM, 3), mvy, kcode::dimm(1));
    c_.op(Mnemonic::Asr, 1, scd(kM, 0), mvx, kcode::udimm(1));
    c_.op(Mnemonic::Asr, 1, scd(kM, 1), mvy, kcode::udimm(1));
    c_.op(Mnemonic::Shl, 1, scd(kA, 6), sc(kA, 4), kcode::udimm(p.chroma ? 3u : 4u));
    c_.op(Mnemonic::Add, 1, scd(kM, 4), sc(kA, 6), mvx);
    c_.op(Mnemonic::Shl, 1, scd(kA, 6), sc(kA, 5), kcode::udimm(p.y_shift));
    c_.op(Mnemonic::Add, 1, scd(kA, 6), sc(kA, 6), kcode::dimm(static_cast<int32_t>(p.y_add)));
    c_.op(Mnemonic::Add, 1, scd(kM, 5), sc(kA, 6), mvy);
    // The reads start at a multiple of 4 bytes (the Gen4 data port's rule, kept on every chip); x & 3 is the offset into the rows.
    c_.op(Mnemonic::And, 1, scd(kM, 6), sc(kM, 4), kcode::dimm(3));
    c_.op(Mnemonic::And, 1, scd(kM, 7), sc(kM, 4), kcode::dimm(-4));

    const uint8_t ref = static_cast<uint8_t>((p.backward ? kMpeg2BackwardY : kMpeg2ForwardY) + p.plane);
    const uint8_t cur = static_cast<uint8_t>(kMpeg2DestinationY + p.plane);
    if (p.select_bit < 0) {
      read_rows(p, ref, e::MediaFieldAccess::Surface);
    } else {
      // Variant = parity | (from the current frame << 1).
      c_.op(Mnemonic::Shr, 1, scd(kA, 7, Type::UD), sc(kParam, 0, Type::UD), kcode::udimm(static_cast<uint32_t>(p.select_bit)));
      c_.op(Mnemonic::And, 1, scd(kA, 7, Type::UD), sc(kA, 7, Type::UD), kcode::udimm(1));
      uint32_t variants = 2;
      if (p.same_frame) {
        variants = 4;
        c_.op(Mnemonic::Xor, 1, scd(kA, 6, Type::UD), sc(kA, 7, Type::UD), sc(kF, 0, Type::UD));
        c_.op(Mnemonic::And, 1, scd(kA, 6, Type::UD), sc(kA, 6, Type::UD), sc(kF, 1, Type::UD));
        c_.op(Mnemonic::Shl, 1, scd(kA, 6, Type::UD), sc(kA, 6, Type::UD), kcode::udimm(1));
        c_.op(Mnemonic::Or, 1, scd(kA, 7, Type::UD), sc(kA, 7, Type::UD), sc(kA, 6, Type::UD));
      }
      const e::Label done = c_.label();
      for (uint32_t v = 0; v < variants; ++v) {
        const e::Label skip = c_.label();
        if (v + 1 < variants) {
          c_.cmp(1, kcode::kNz, sc(kA, 7, Type::UD), kcode::udimm(v));
          c_.jump_if(skip);
        }
        read_rows(p, (v & 2u) ? cur : ref, (v & 1u) ? e::MediaFieldAccess::BottomField : e::MediaFieldAccess::TopField);
        if (v + 1 < variants) c_.jump(done);
        c_.bind(skip);
      }
      c_.bind(done);
    }

    // (A + B + C + D + 2) >> 2 with B = the next sample when hx, C = the next row when hy (each the sample itself otherwise).
    const uint32_t pitch = p.chroma ? 16u : 32u;
    const uint8_t width = p.chroma ? 8 : 16;
    c_.op(Mnemonic::Add, 1, scd(kA, 0), sc(kM, 6), kcode::dimm(kBuf * 32));
    c_.op(Mnemonic::Add, 1, scd(kA, 1), sc(kA, 0), sc(kM, 2));
    c_.op(Mnemonic::Shl, 1, scd(kA, 6), sc(kM, 3), kcode::udimm(p.chroma ? 4u : 5u));
    c_.op(Mnemonic::Add, 1, scd(kA, 2), sc(kA, 0), sc(kA, 6));
    c_.op(Mnemonic::Add, 1, scd(kA, 3), sc(kA, 2), sc(kM, 2));
    for (uint32_t a = 0; a < 4; ++a) {
      set_a0(sc(kA, a, Type::UD));
      for (uint32_t r = 0; r < p.rows; ++r) {
        const uint16_t row = static_cast<uint16_t>(p.dst + p.dst_row + r * p.dst_step);
        const Operand src = ind(static_cast<int16_t>(r * pitch), Type::UB, width);
        if (a == 0) c_.op(Mnemonic::Mov, width, e::grf_dst(row, 0, Type::W), src);
        else c_.op(Mnemonic::Add, width, e::grf_dst(row, 0, Type::W), src, reg_src(row, 0, Type::W, width));
      }
    }
    for (uint32_t r = 0; r < p.rows; ++r) {
      const uint16_t row = static_cast<uint16_t>(p.dst + p.dst_row + r * p.dst_step);
      c_.op(Mnemonic::Add, width, e::grf_dst(row, 0, Type::W), reg_src(row, 0, Type::W, width), wimm(2));
      c_.op(Mnemonic::Shr, width, e::grf_dst(row, 0, Type::W), reg_src(row, 0, Type::W, width), wimm(2));
    }
  }

  // Every piece of one plane for one direction into `dst`.
  void predict_plane(uint8_t plane, bool backward, uint16_t dst) {
    const bool chroma = plane != 0;
    Piece p;
    p.chroma = chroma;
    p.plane = plane;
    p.backward = backward;
    p.dst = dst;
    const uint8_t mv0 = backward ? 5 : 4, mv1 = backward ? 7 : 6;
    const int8_t sel0 = backward ? 29 : 28, sel1 = backward ? 31 : 30;
    const uint32_t mb_rows = chroma ? 8u : 16u, shift = chroma ? 3u : 4u;
    if (k_.picture == Mpeg2Picture::Frame) {
      if (k_.motion == Mpeg2Motion::FramePrediction) {
        p.mv = mv0;
        p.y_shift = shift;
        p.rows = mb_rows;
        predict(p);
        return;
      }
      // Field prediction in a frame picture: the top field's rows (0, 2, ...) from vector 0, the bottom field's from vector 1, each from
      // the reference field motion_vertical_field_select names, in field rows.
      p.y_shift = shift - 1;
      p.rows = mb_rows / 2;
      p.dst_step = 2;
      p.mv = mv0;
      p.select_bit = sel0;
      p.dst_row = 0;
      predict(p);
      p.mv = mv1;
      p.select_bit = sel1;
      p.dst_row = 1;
      predict(p);
      return;
    }
    p.same_frame = !backward;
    p.y_shift = shift;
    if (k_.motion == Mpeg2Motion::FieldPrediction) {
      p.mv = mv0;
      p.select_bit = sel0;
      p.rows = mb_rows;
      predict(p);
      return;
    }
    // 16x8: the upper half from vector 0, the lower half from vector 1.
    p.rows = mb_rows / 2;
    p.mv = mv0;
    p.select_bit = sel0;
    predict(p);
    p.mv = mv1;
    p.select_bit = sel1;
    p.y_add = mb_rows / 2;
    p.dst_row = mb_rows / 2;
    predict(p);
  }

  void prediction(uint8_t plane) {
    const uint8_t width = plane ? 8 : 16;
    const uint32_t rows = plane ? 8u : 16u;
    switch (k_.prediction) {
      case Mpeg2Prediction::Intra: return;
      case Mpeg2Prediction::Forward: predict_plane(plane, false, kP); return;
      case Mpeg2Prediction::Backward: predict_plane(plane, true, kP); return;
      case Mpeg2Prediction::Bidirectional:
        predict_plane(plane, false, kP);
        predict_plane(plane, true, kQ);
        for (uint16_t r = 0; r < rows; ++r) {
          const uint16_t p = static_cast<uint16_t>(kP + r), q = static_cast<uint16_t>(kQ + r);
          c_.op(Mnemonic::Add, width, e::grf_dst(p, 0, Type::W), reg_src(p, 0, Type::W, width), reg_src(q, 0, Type::W, width));
          c_.op(Mnemonic::Add, width, e::grf_dst(p, 0, Type::W), reg_src(p, 0, Type::W, width), wimm(1));
          c_.op(Mnemonic::Shr, width, e::grf_dst(p, 0, Type::W), reg_src(p, 0, Type::W, width), wimm(1));
        }
        return;
    }
  }

  // --- Reconstruction and the writes ------------------------------------------------------------------------------------------------

  static Operand residual(uint32_t block, uint32_t row) {
    return reg_src(static_cast<uint16_t>(kRes + 4 * block + row / 2), static_cast<uint8_t>((row & 1u) * 16), Type::W, 8);
  }

  // kTmp's first `width` words = prediction + residual (or the residual alone), saturated to [0, 255], packed into `n` = width / 2
  // words at message register `m`, byte `at`.
  void reconstruct_row(uint8_t width, uint16_t pred_row, const Operand& res_left, const Operand* res_right, uint16_t m, uint8_t at) {
    const bool intra = k_.prediction == Mpeg2Prediction::Intra;
    if (intra) c_.op(Mnemonic::Mov, 8, e::grf_dst(kTmp, 0, Type::W), res_left);
    else c_.op(Mnemonic::Add, 8, e::grf_dst(kTmp, 0, Type::W), reg_src(pred_row, 0, Type::W, 8), res_left);
    if (res_right) {
      if (intra) c_.op(Mnemonic::Mov, 8, e::grf_dst(kTmp, 16, Type::W), *res_right);
      else c_.op(Mnemonic::Add, 8, e::grf_dst(kTmp, 16, Type::W), reg_src(pred_row, 16, Type::W, 8), *res_right);
    }
    clamp(width, e::grf_dst(kTmp, 0, Type::W), reg_src(kTmp, 0, Type::W, width), wimm(0), wimm(255));
    // Byte pairs as words (even | odd << 8), so that no instruction writes packed bytes from words.
    const uint8_t n = static_cast<uint8_t>(width / 2);
    c_.op(Mnemonic::Shl, n, e::grf_dst(kTmp2, 0, Type::UW), e::grf(kTmp, 2, Type::UW, e::Region{16, 8, 2}), wimm(8));
    c_.op(Mnemonic::Or, n, kcode::mrf(m, at, Type::UW), e::grf(kTmp2, 0, Type::UW, e::Region{n, n, 1}),
          e::grf(kTmp, 0, Type::UW, e::Region{16, 8, 2}));
  }

  void write_plane(uint8_t plane) {
    const bool chroma = plane != 0;
    if (!chroma) {
      for (uint32_t y = 0; y < 16; ++y) {
        const uint32_t left = k_.field_dct ? (y & 1u) * 2 : (y / 8) * 2;
        const uint32_t row = k_.field_dct ? y / 2 : y % 8;
        const Operand rl = residual(left, row), rr = residual(left + 1, row);
        reconstruct_row(16, static_cast<uint16_t>(kP + y), rl, &rr, static_cast<uint16_t>(1 + y / 2), static_cast<uint8_t>((y & 1u) * 16));
      }
    } else {
      for (uint32_t y = 0; y < 8; ++y)
        reconstruct_row(8, static_cast<uint16_t>(kP + y), residual(3u + plane, y), nullptr, static_cast<uint16_t>(1 + y / 4),
                        static_cast<uint8_t>((y % 4) * 8));
    }
    // The block's place: x = mbx * 16 (8), y = mby * 16 (8) in frame rows, or in the rows of the field picture's parity.
    c_.op(Mnemonic::Shl, 1, scd(kM, 7), sc(kA, 4), kcode::udimm(chroma ? 3u : 4u));
    c_.op(Mnemonic::Shl, 1, scd(kY, 0), sc(kA, 5), kcode::udimm(chroma ? 3u : 4u));
    e::MediaBlockMessage m;
    m.write = true;
    m.binding_table_index = static_cast<uint8_t>(kMpeg2DestinationY + plane);
    m.width = chroma ? 8 : 16;
    m.height = chroma ? 8 : 16;
    if (k_.picture == Mpeg2Picture::Frame) {
      write_send(m);
      return;
    }
    const e::Label bottom = c_.label(), done = c_.label();
    c_.cmp(1, kcode::kNz, sc(kF, 0, Type::UD), kcode::udimm(0));
    c_.jump_if(bottom);
    m.field = e::MediaFieldAccess::TopField;
    write_send(m);
    c_.jump(done);
    c_.bind(bottom);
    m.field = e::MediaFieldAccess::BottomField;
    write_send(m);
    c_.bind(done);
  }

  void write_send(const e::MediaBlockMessage& m) {
    c_.sequence(e::media_block_header_code(c_.device(), m, e::grf_dst(kHeader, 0, Type::UD), sc(kM, 7), sc(kY, 0)));
    e::MediaBlockSend send;
    send.message = m;
    send.payload = e::grf(kHeader, 0, Type::UD);
    emit(e::build_media_block_send(c_.device(), send));
  }

  void end() {
    c_.op(Mnemonic::Mov, 8, kcode::ud(kEnd, 0), kcode::reg(0));
    e::ThreadSpawnerMessage ts;   // the root thread's end: dereference its URB entry
    const Optional<e::Descriptor> desc = e::thread_spawner_descriptor(g_, ts);
    if (!desc.has_value()) [[unlikely]] {
      c_.sequence(Optional<e::InstructionSequence>{});
      return;
    }
    e::SendRequest req;
    req.sfid = 7;
    req.desc = desc.value();
    req.payload.src0 = e::grf(kEnd, 0, Type::UD);
    req.exec_size = 8;
    req.no_mask = true;
    req.eot = true;
    emit(e::build_send(c_.device(), req));
  }

 private:
  Code& c_;
  Mpeg2KernelKey k_;
  e::Generation g_;
};

}  // namespace

KernelStatus build_mpeg2_kernel(allocators::IAllocator& allocator, Group group, const Mpeg2KernelKey& key, IntelGen4FfKernel& out) {
  if (group == Group::I965G) [[unlikely]] return KernelStatus::Unsupported;
  if (!mpeg2_key_valid(key)) [[unlikely]] return KernelStatus::BadArgument;
  const e::DeviceTraits device = eu_device(group);
  e::KernelBuilder builder(allocator, device);
  Code c(builder);
  Mpeg2Code k(c, key);
  k.prologue();
  k.blocks();
  for (uint8_t plane = 0; plane < 3; ++plane) {
    k.prediction(plane);
    k.write_plane(plane);
  }
  k.end();
  const KernelStatus status = c.assemble(out.code);
  if (status != KernelStatus::Ok) [[unlikely]] return status;
  out.grf_registers = kMpeg2KernelRegisters;
  out.vertex_read_length = 0;
  out.output_vertices = 0;
  out.attribute_rows = 0;
  return KernelStatus::Ok;
}

}  // namespace hardware::intel_gen4
