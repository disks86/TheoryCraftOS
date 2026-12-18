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

#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Emu.hpp"
#include "Math/FloatMath.hpp"

namespace rdna3 {

namespace {

inline float as_float(uint32_t bits) { return __builtin_bit_cast(float, bits); }
inline uint32_t as_bits(float f) { return __builtin_bit_cast(uint32_t, f); }
inline bool is_nan(float f) { return f != f; }
constexpr uint32_t kQuietNan = 0x7FC00000u;
constexpr uint32_t kNull = kCodeNull;

// a denormal is flushed to a zero of the same sign
inline float ftz(float f) {
  const uint32_t b = as_bits(f);
  return (b & 0x7F800000u) == 0 ? as_float(b & 0x80000000u) : f;
}
inline float floor_f(float f) {
  if (is_nan(f) || f >= 8388608.0f || f <= -8388608.0f) return f;
  const float t = static_cast<float>(static_cast<int32_t>(f));
  return t > f ? t - 1.0f : t;
}
inline float trunc_f(float f) {
  if (is_nan(f) || f >= 8388608.0f || f <= -8388608.0f) return f;
  return static_cast<float>(static_cast<int32_t>(f));
}
inline float ceil_f(float f) { return -floor_f(-f); }
inline float rndne_f(float f) {
  if (is_nan(f) || f >= 8388608.0f || f <= -8388608.0f) return f;
  const float fl = floor_f(f);
  const float diff = f - fl;
  if (diff < 0.5f) return fl;
  if (diff > 0.5f) return fl + 1.0f;
  return (static_cast<int32_t>(fl) & 1) ? fl + 1.0f : fl;       // a tie goes to the even one
}
float exp2_f(float x) {
  if (is_nan(x)) return x;
  if (x >= 128.0f) return as_float(0x7F800000u);
  if (x <= -150.0f) return 0.0f;
  return static_cast<float>(fmath::exp(static_cast<double>(x) * 0.69314718055994530942));
}
float log2_f(float x) {
  if (is_nan(x) || x < 0.0f) return as_float(kQuietNan);
  if (x == 0.0f) return as_float(0xFF800000u);
  if (as_bits(x) == 0x7F800000u) return x;
  return static_cast<float>(fmath::ln(static_cast<double>(x)) * 1.44269504088896340736);
}
float sqrt_f(float x) {
  if (is_nan(x) || x < 0.0f) return as_float(kQuietNan);
  if (x == 0.0f || as_bits(x) == 0x7F800000u) return x;
  return static_cast<float>(fmath::sqrt(static_cast<double>(x)));
}
float rcp_f(float x) {
  if (is_nan(x)) return x;
  if (x == 0.0f) return as_float(as_bits(x) & 0x80000000u ? 0xFF800000u : 0x7F800000u);
  if ((as_bits(x) & 0x7FFFFFFFu) == 0x7F800000u) return as_float(as_bits(x) & 0x80000000u);
  return static_cast<float>(1.0 / static_cast<double>(x));
}
float rsq_f(float x) {
  if (is_nan(x) || x < 0.0f) return as_float(kQuietNan);
  if (x == 0.0f) return as_float(as_bits(x) & 0x80000000u ? 0xFF800000u : 0x7F800000u);
  if (as_bits(x) == 0x7F800000u) return 0.0f;
  return static_cast<float>(1.0 / fmath::sqrt(static_cast<double>(x)));
}
constexpr double kTwoPi = 6.28318530717958647692;
// (the hardware reduces the angle to its fraction of a turn first; the result for |turns| above 256 is not specified)
float sin_f(float turns) {
  if (is_nan(turns) || (as_bits(turns) & 0x7FFFFFFFu) == 0x7F800000u) return as_float(kQuietNan);
  return static_cast<float>(fmath::sin(static_cast<double>(turns - floor_f(turns)) * kTwoPi));
}
float cos_f(float turns) {
  if (is_nan(turns) || (as_bits(turns) & 0x7FFFFFFFu) == 0x7F800000u) return as_float(kQuietNan);
  return static_cast<float>(fmath::cos(static_cast<double>(turns - floor_f(turns)) * kTwoPi));
}
float fract_f(float x) {
  if (is_nan(x)) return x;
  if ((as_bits(x) & 0x7FFFFFFFu) == 0x7F800000u) return as_float(kQuietNan);
  const float f = x - floor_f(x);
  return f >= 1.0f ? as_float(0x3F7FFFFFu) : f;
}
float min_f(float a, float b) { return is_nan(a) ? b : is_nan(b) ? a : (a < b ? a : b); }
float max_f(float a, float b) { return is_nan(a) ? b : is_nan(b) ? a : (a > b ? a : b); }
float med3_f(float a, float b, float c) { return max_f(min_f(a, b), min_f(max_f(a, b), c)); }

// a * b + c with one rounding: the product of two floats is exact in a double; the sum is rounded to odd in the double (TwoSum gives what the
// rounding lost), which makes the final rounding to a float the correctly rounded one.
float fma_f(float a, float b, float c) {
  const double p = static_cast<double>(a) * static_cast<double>(b);
  const double s = p + static_cast<double>(c);
  if (s - s != 0.0) return static_cast<float>(s);   // infinity or NaN
  const double bv = s - p;
  const double e = (p - (s - bv)) + (static_cast<double>(c) - bv);
  uint64_t bits = __builtin_bit_cast(uint64_t, s);
  if (e != 0.0 && (bits & 1) == 0) bits = ((e > 0.0) == (s > 0.0)) ? bits + 1 : bits - 1;
  return static_cast<float>(__builtin_bit_cast(double, bits));
}

// the conversion of a float to a signed / unsigned integer saturates; a NaN is 0
int32_t to_i32(float f) {
  if (is_nan(f)) return 0;
  if (f >= 2147483648.0f) return 0x7FFFFFFF;
  if (f <= -2147483648.0f) return static_cast<int32_t>(0x80000000u);
  return static_cast<int32_t>(f);
}
uint32_t to_u32(float f) {
  if (is_nan(f) || f <= 0.0f) return 0;
  if (f >= 4294967296.0f) return 0xFFFFFFFFu;
  return static_cast<uint32_t>(f);
}
// float32 to float16, round toward zero (v_cvt_pk_rtz_f16_f32)
uint16_t to_half_rtz(float f) {
  const uint32_t b = as_bits(f);
  const uint32_t sign = (b >> 16) & 0x8000u;
  const int32_t exponent = static_cast<int32_t>((b >> 23) & 0xFF) - 127 + 15;
  const uint32_t mantissa = b & 0x7FFFFFu;
  if (((b >> 23) & 0xFF) == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mantissa ? 0x200u : 0u));
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7BFFu);
  if (exponent <= 0) {
    if (exponent < -10) return static_cast<uint16_t>(sign);
    return static_cast<uint16_t>(sign | ((mantissa | 0x800000u) >> (14 - exponent)));
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13));
}
inline float clamp01(float f) { return is_nan(f) ? 0.0f : (f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f)); }

// The compare predicates of v_cmp_*_f32 by the low four bits of the opcode (f, lt, eq, le, gt, lg, ge, o, u, nge, nlg, ngt, nle, neq, nlt, t).
bool compare_f(uint32_t idx, float a, float b) {
  const bool nan = is_nan(a) || is_nan(b);
  switch (idx & 0xF) {
    case 0: return false;
    case 1: return !nan && a < b;
    case 2: return !nan && a == b;
    case 3: return !nan && a <= b;
    case 4: return !nan && a > b;
    case 5: return !nan && a != b;
    case 6: return !nan && a >= b;
    case 7: return !nan;
    case 8: return nan;
    case 9: return nan || !(a >= b);
    case 10: return nan || !(a != b);
    case 11: return nan || !(a > b);
    case 12: return nan || !(a <= b);
    case 13: return nan || a != b;
    case 14: return nan || !(a < b);
    default: return true;
  }
}
// ... and of v_cmp_*_i32 / _u32 by the low three (f, lt, eq, le, gt, ne, ge, t)
bool compare_i(uint32_t idx, int64_t a, int64_t b) {
  switch (idx & 7) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return true;
  }
}

// The inline constants of graphics 11 (the 32 bit patterns): the integers 0 .. 64 and -1 .. -16, and the floats.
bool inline_constant(uint32_t code, uint32_t* out) {
  if (code >= 128 && code <= 192) {
    *out = code - 128;
    return true;
  }
  if (code >= 193 && code <= 208) {
    *out = static_cast<uint32_t>(-static_cast<int32_t>(code - 192));
    return true;
  }
  static constexpr uint32_t kFloats[9] = {0x3F000000u, 0xBF000000u, 0x3F800000u, 0xBF800000u, 0x40000000u,
                                          0xC0000000u, 0x40800000u, 0xC0800000u, 0x3E22F983u};
  if (code >= 240 && code <= 248) {
    *out = kFloats[code - 240];
    return true;
  }
  return false;
}

// The VOP3 opcode space of graphics 11: VOPC 0x000 .., VOP2 0x100 .., VOP1 0x180 .., then the VOP3-only instructions.
constexpr uint32_t kVop3FromVop2 = 0x100, kVop3FromVop1 = 0x180, kVop3Native = 0x200;
constexpr uint32_t op_of(auto o) { return static_cast<uint32_t>(o); }

// A buffer descriptor (V#) of graphics 11.
struct BufferDesc {
  uint64_t base = 0;
  uint32_t stride = 0, num_records = 0, swizzle = 0, format = 0, index_stride = 0, oob = 0;
  uint32_t dst_sel[4] = {};
  bool add_tid = false;
};
BufferDesc decode_buffer(ArrayView<const uint32_t> v) {   // (4 dwords)
  BufferDesc d;
  d.base = uint64_t{v[0]} | (uint64_t{v[1] & 0xFFFF} << 32);
  d.stride = (v[1] >> 16) & 0x3FFF;
  d.swizzle = v[1] >> 30;
  d.num_records = v[2];
  for (uint32_t i = 0; i < 4; ++i) d.dst_sel[i] = (v[3] >> (3 * i)) & 7;
  d.format = (v[3] >> 12) & 0x3F;
  d.index_stride = 8u << ((v[3] >> 21) & 3);
  d.add_tid = (v[3] >> 23) & 1;
  d.oob = (v[3] >> 28) & 3;
  return d;
}

// The byte offset of `offset` in record `index` (the address without the base and the scalar offset): plain, or swizzled in elements of the
// descriptor's size, index_stride records interleaved (the ISA guide's "swizzled buffer addressing").
uint64_t buffer_offset(const BufferDesc& d, uint64_t index, uint64_t offset) {
  if (d.swizzle == 0) return index * d.stride + offset;
  const uint64_t element = 2u << d.swizzle;   // 1: 4 bytes, 2: 8, 3: 16
  const uint64_t index_msb = index / d.index_stride, index_lsb = index % d.index_stride;
  const uint64_t offset_msb = offset / element, offset_lsb = offset % element;
  return (index_msb * d.stride + offset_msb * element) * d.index_stride + index_lsb * element + offset_lsb;
}

// Out of range by the descriptor's OOB_SELECT (graphics 11): 0 index or the record's bytes, 1 index, 2 an empty buffer, 3 the bytes (or, swizzled
// with a stride, as 0).
bool out_of_range(const BufferDesc& d, uint64_t index, uint64_t offset, uint64_t payload) {
  switch (d.oob) {
    case 0: return index >= d.num_records || offset + payload > d.stride;
    case 1: return index >= d.num_records;
    case 2: return d.num_records == 0;
    default:
      if (d.swizzle != 0 && d.stride != 0) return index >= d.num_records || offset + payload > d.stride;
      return buffer_offset(d, index, offset) + payload > d.num_records;
  }
}

// The typed formats a buffer_load_format reads: the bytes of an element, the components, unorm8 or float32.
struct BufferFormat {
  uint32_t bytes = 0, components = 0;
  bool unorm8 = false;
};
BufferFormat buffer_format(uint32_t format) {
  switch (format) {
    case 22: return {4, 1, false};     // 32_FLOAT
    case 50: return {8, 2, false};     // 32_32_FLOAT
    case 60: return {12, 3, false};    // 32_32_32_FLOAT
    case 63: return {16, 4, false};    // 32_32_32_32_FLOAT
    case 42: return {4, 4, true};      // 8_8_8_8_UNORM
    default: return {};
  }
}

}  // namespace

void Wave::reset(uint32_t lanes) {
  for (uint32_t& s : sgpr) s = 0;
  for (auto& row : vgpr)
    for (uint32_t& v : row) v = 0;
  sgpr[kCodeExecLo] = lanes >= 32 ? 0xFFFFFFFFu : ((1u << lanes) - 1);
  scc = false;
  pc = 0;
  steps = 0;
  status = Status::Running;
  problem = nullptr;
  pending_count_ = 0;
}

float Wave::vgpr_f(uint32_t reg, uint32_t lane) const { return as_float(vgpr[reg & 255][lane % kWaveSize]); }
void Wave::set_vgpr_f(uint32_t reg, uint32_t lane, float value) { vgpr[reg & 255][lane % kWaveSize] = as_bits(value); }

// ---- operands and the counters --------------------------------------------------------------------------------------------------------------------------------------------

bool Wave::scalar_src(uint32_t code, uint32_t literal, uint32_t* out) const {
  if (code <= 107 || code == kCodeM0 || code == kCodeExecLo || code == kCodeExecHi) {
    *out = sgpr[code];
    return true;
  }
  if (inline_constant(code, out)) return true;
  switch (code) {
    case kNull: *out = 0; return true;
    case kCodeVccz: *out = vcc() == 0; return true;
    case kCodeExecz: *out = exec() == 0; return true;
    case kCodeScc: *out = scc; return true;
    case kCodeLiteral: *out = literal; return true;
    default: return false;   // trap temporaries, reserved codes, a vector register where a scalar is wanted
  }
}

bool Wave::put_sdst(uint32_t code, uint32_t value) {
  if (code <= 107 || code == kCodeM0 || code == kCodeExecLo || code == kCodeExecHi) {
    sgpr[code] = value;
    return true;
  }
  return code == kNull;
}

void Wave::track(Counter counter, bool scalar, uint32_t first, uint32_t count, bool source) {
  if (pending_count_ == kMaxPending) {   // (the hardware stalls until the oldest is done)
    for (uint32_t i = 1; i < pending_count_; ++i) pending_[i - 1] = pending_[i];
    --pending_count_;
  }
  pending_[pending_count_++] = Pending{static_cast<uint8_t>(counter), scalar, source, static_cast<uint16_t>(first), static_cast<uint16_t>(count)};
}

// s_waitcnt: the counter at most `allowed`. Vector memory and exports finish in order (the oldest go first); scalar memory does not, so only a
// wait for zero says which loads have landed.
void Wave::wait(Counter counter, uint32_t allowed) {
  uint32_t outstanding = 0;
  for (uint32_t i = 0; i < pending_count_; ++i) outstanding += pending_[i].counter == counter;
  if (outstanding <= allowed) return;
  uint32_t drop = counter == kLgkm ? (allowed == 0 ? outstanding : 0) : outstanding - allowed;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < pending_count_; ++i) {
    if (pending_[i].counter == counter && drop > 0) {
      --drop;
      continue;
    }
    pending_[kept++] = pending_[i];
  }
  pending_count_ = kept;
}

bool Wave::busy(bool scalar, uint32_t first, uint32_t count, bool writing) const {
  for (uint32_t i = 0; i < pending_count_; ++i) {
    const Pending& p = pending_[i];
    if (p.scalar == scalar && (writing || !p.source) && first < uint32_t{p.first} + p.count && p.first < first + count) return true;
  }
  return false;
}

bool Wave::code_busy(uint32_t code, uint32_t count) const {
  if (code >= 256) return busy(false, code - 256, count, false);
  if (code < 106) return busy(true, code, count, false);
  return false;
}

// ---- scalar ALU -----------------------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::exec_sop1(uint32_t w, uint32_t literal) {
  const uint32_t op = (w >> 8) & 0xFF, sdst = (w >> 16) & 0x7F, code = w & 0xFF;
  const Sop1 o = static_cast<Sop1>(op);
  if (o == Sop1::s_mov_b64) {
    uint64_t v = 0;
    if (code < 106 && (code & 1) == 0) {
      v = uint64_t{sgpr[code]} | uint64_t{sgpr[code + 1]} << 32;
    } else {
      uint32_t lo = 0;
      if (!scalar_src(code, literal, &lo)) [[unlikely]] return fail(Status::BadInstruction, "s_mov_b64: a source that is not a pair");
      v = (code >= 128 && code <= 208) ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(lo))) : uint64_t{lo};
    }
    if (sdst >= 106 || (sdst & 1) || code_busy(code, 2) || code_busy(sdst, 2)) [[unlikely]]
      return fail(code_busy(code, 2) ? Status::Hazard : Status::BadInstruction, "s_mov_b64: the destination is not a pair, or a source in flight");
    sgpr[sdst] = static_cast<uint32_t>(v);
    sgpr[sdst + 1] = static_cast<uint32_t>(v >> 32);
    return Status::Running;
  }
  uint32_t a = 0;
  if (!scalar_src(code, literal, &a)) [[unlikely]] return fail(Status::BadInstruction, "SOP1: a source it cannot read");
  if (code_busy(code) || code_busy(sdst)) [[unlikely]] return fail(Status::Hazard, "SOP1: a scalar register read before its load was waited for");
  uint32_t r = 0;
  const uint32_t old_exec = exec();
  switch (o) {
    case Sop1::s_mov_b32: r = a; break;
    case Sop1::s_cmov_b32:
      if (!scc) return Status::Running;
      r = a;
      break;
    case Sop1::s_not_b32: r = ~a; scc = r != 0; break;
    case Sop1::s_wqm_b32:       // whole quad mode: a quad (four consecutive lanes) with any lane set has all of them set
      for (uint32_t q = 0; q < 8; ++q)
        if ((a >> (4 * q)) & 0xF) r |= 0xFu << (4 * q);
      scc = r != 0;
      break;
    case Sop1::s_and_saveexec_b32: sgpr[kCodeExecLo] = a & old_exec; r = old_exec; scc = exec() != 0; break;
    case Sop1::s_or_saveexec_b32: sgpr[kCodeExecLo] = a | old_exec; r = old_exec; scc = exec() != 0; break;
    case Sop1::s_xor_saveexec_b32: sgpr[kCodeExecLo] = a ^ old_exec; r = old_exec; scc = exec() != 0; break;
    case Sop1::s_and_not1_saveexec_b32: sgpr[kCodeExecLo] = a & ~old_exec; r = old_exec; scc = exec() != 0; break;
    default: return fail(Status::BadInstruction, "SOP1: an opcode the emulator does not know");
  }
  if (!put_sdst(sdst, r)) [[unlikely]] return fail(Status::BadInstruction, "SOP1: a destination that is not writable");
  return Status::Running;
}

Status Wave::exec_sop2(uint32_t w, uint32_t literal) {
  const uint32_t op = (w >> 23) & 0x7F, sdst = (w >> 16) & 0x7F, c1 = (w >> 8) & 0xFF, c0 = w & 0xFF;
  uint32_t a = 0, b = 0;
  if (!scalar_src(c0, literal, &a) || !scalar_src(c1, literal, &b)) [[unlikely]] return fail(Status::BadInstruction, "SOP2: a source it cannot read");
  if (code_busy(c0) || code_busy(c1) || code_busy(sdst)) [[unlikely]] return fail(Status::Hazard, "SOP2: a scalar register read before its load was waited for");
  uint32_t r = 0;
  switch (static_cast<Sop2>(op)) {
    case Sop2::s_add_u32: { const uint64_t s = uint64_t{a} + b; r = static_cast<uint32_t>(s); scc = (s >> 32) != 0; break; }
    case Sop2::s_sub_u32: r = a - b; scc = b > a; break;
    case Sop2::s_add_i32: r = a + b; scc = ((~(a ^ b)) & (a ^ r)) >> 31; break;
    case Sop2::s_sub_i32: r = a - b; scc = ((a ^ b) & (a ^ r)) >> 31; break;
    case Sop2::s_addc_u32: { const uint64_t s = uint64_t{a} + b + scc; r = static_cast<uint32_t>(s); scc = (s >> 32) != 0; break; }
    case Sop2::s_subb_u32: { const uint64_t s = uint64_t{b} + scc; r = a - static_cast<uint32_t>(s); scc = s > a; break; }
    case Sop2::s_min_i32: scc = static_cast<int32_t>(a) < static_cast<int32_t>(b); r = scc ? a : b; break;
    case Sop2::s_min_u32: scc = a < b; r = scc ? a : b; break;
    case Sop2::s_max_i32: scc = static_cast<int32_t>(a) > static_cast<int32_t>(b); r = scc ? a : b; break;
    case Sop2::s_max_u32: scc = a > b; r = scc ? a : b; break;
    case Sop2::s_and_b32: r = a & b; scc = r != 0; break;
    case Sop2::s_or_b32: r = a | b; scc = r != 0; break;
    case Sop2::s_xor_b32: r = a ^ b; scc = r != 0; break;
    case Sop2::s_and_not1_b32: r = a & ~b; scc = r != 0; break;
    case Sop2::s_or_not1_b32: r = a | ~b; scc = r != 0; break;
    case Sop2::s_nand_b32: r = ~(a & b); scc = r != 0; break;
    case Sop2::s_nor_b32: r = ~(a | b); scc = r != 0; break;
    case Sop2::s_lshl_b32: r = a << (b & 31); scc = r != 0; break;
    case Sop2::s_lshr_b32: r = a >> (b & 31); scc = r != 0; break;
    case Sop2::s_ashr_i32: r = static_cast<uint32_t>(static_cast<int32_t>(a) >> (b & 31)); scc = r != 0; break;
    case Sop2::s_mul_i32: r = a * b; break;
    case Sop2::s_cselect_b32: r = scc ? a : b; break;
    case Sop2::s_bfe_u32: {       // offset in b[4:0], width in b[22:16]
      const uint32_t offset = b & 31, width = (b >> 16) & 0x7F;
      const uint32_t mask = width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1;
      r = (a >> offset) & mask;
      scc = r != 0;
      break;
    }
    default: return fail(Status::BadInstruction, "SOP2: an opcode the emulator does not know");
  }
  if (!put_sdst(sdst, r)) [[unlikely]] return fail(Status::BadInstruction, "SOP2: a destination that is not writable");
  return Status::Running;
}

Status Wave::exec_sopk(uint32_t w) {
  const uint32_t op = (w >> 23) & 0x1F, sdst = (w >> 16) & 0x7F;
  const uint32_t imm = w & 0xFFFF;
  const uint32_t simm = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm)));
  uint32_t old = 0;
  if (!scalar_src(sdst, 0, &old) || sdst >= 128) [[unlikely]] return fail(Status::BadInstruction, "SOPK: a register it cannot use");
  if (code_busy(sdst)) [[unlikely]] return fail(Status::Hazard, "SOPK: a scalar register read before its load was waited for");
  uint32_t r = 0;
  switch (static_cast<Sopk>(op)) {
    case Sopk::s_movk_i32: r = simm; break;
    case Sopk::s_cmovk_i32:
      if (!scc) return Status::Running;
      r = simm;
      break;
    case Sopk::s_addk_i32: r = old + simm; scc = ((~(old ^ simm)) & (old ^ r)) >> 31; break;
    case Sopk::s_mulk_i32: r = old * simm; break;
    case Sopk::s_waitcnt_vscnt: return Status::Running;        // (stores are not tracked: nothing reads what they wrote)
    case Sopk::s_waitcnt_expcnt: wait(kExp, old + imm); return Status::Running;   // the counter at most SGPR + simm16 (NULL: the immediate)
    default: return fail(Status::BadInstruction, "SOPK: an opcode the emulator does not know");
  }
  if (!put_sdst(sdst, r)) [[unlikely]] return fail(Status::BadInstruction, "SOPK: a destination that is not writable");
  return Status::Running;
}

Status Wave::exec_sopc(uint32_t w, uint32_t literal) {
  const uint32_t op = (w >> 16) & 0x7F, c0 = w & 0xFF, c1 = (w >> 8) & 0xFF;
  uint32_t a = 0, b = 0;
  if (!scalar_src(c0, literal, &a) || !scalar_src(c1, literal, &b)) [[unlikely]] return fail(Status::BadInstruction, "SOPC: a source it cannot read");
  if (code_busy(c0) || code_busy(c1)) [[unlikely]] return fail(Status::Hazard, "SOPC: a scalar register read before its load was waited for");
  const int32_t sa = static_cast<int32_t>(a), sb = static_cast<int32_t>(b);
  switch (static_cast<Sopc>(op)) {
    case Sopc::s_cmp_eq_i32: case Sopc::s_cmp_eq_u32: scc = a == b; break;
    case Sopc::s_cmp_lg_i32: case Sopc::s_cmp_lg_u32: scc = a != b; break;
    case Sopc::s_cmp_gt_i32: scc = sa > sb; break;
    case Sopc::s_cmp_ge_i32: scc = sa >= sb; break;
    case Sopc::s_cmp_lt_i32: scc = sa < sb; break;
    case Sopc::s_cmp_le_i32: scc = sa <= sb; break;
    case Sopc::s_cmp_gt_u32: scc = a > b; break;
    case Sopc::s_cmp_ge_u32: scc = a >= b; break;
    case Sopc::s_cmp_lt_u32: scc = a < b; break;
    case Sopc::s_cmp_le_u32: scc = a <= b; break;
    default: return fail(Status::BadInstruction, "SOPC: an opcode the emulator does not know");
  }
  return Status::Running;
}

Status Wave::exec_sopp(uint32_t w, uint32_t code_size) {
  const uint32_t op = (w >> 16) & 0x7F;
  const uint32_t imm = w & 0xFFFF;
  bool take = false;
  switch (static_cast<Sopp>(op)) {
    case Sopp::s_nop: case Sopp::s_setprio: case Sopp::s_waitcnt_depctr: case Sopp::s_barrier: return Status::Running;
    case Sopp::s_waitcnt:       // expcnt [2:0], lgkmcnt [9:4], vmcnt [15:10]
      wait(kExp, imm & 7);
      wait(kLgkm, (imm >> 4) & 0x3F);
      wait(kVm, (imm >> 10) & 0x3F);
      return Status::Running;
    case Sopp::s_endpgm: status = Status::Done; return Status::Done;
    case Sopp::s_branch: take = true; break;
    case Sopp::s_cbranch_scc0: take = !scc; break;
    case Sopp::s_cbranch_scc1: take = scc; break;
    case Sopp::s_cbranch_vccz: take = vcc() == 0; break;
    case Sopp::s_cbranch_vccnz: take = vcc() != 0; break;
    case Sopp::s_cbranch_execz: take = exec() == 0; break;
    case Sopp::s_cbranch_execnz: take = exec() != 0; break;
    default: return fail(Status::BadInstruction, "SOPP: an opcode the emulator does not know");
  }
  if (take) {
    const int64_t target = static_cast<int64_t>(pc) + 1 + static_cast<int16_t>(imm);
    if (target < 0 || target >= static_cast<int64_t>(code_size)) [[unlikely]] return fail(Status::BadBranch, "a branch out of the code");
    pc = static_cast<uint32_t>(target) - 1;          // (step adds the instruction's length)
  }
  return Status::Running;
}

// ---- scalar memory --------------------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::exec_smem(uint32_t w0, uint32_t w1, IEnvironment& env) {
  const uint32_t op = (w0 >> 18) & 0xFF, sdata = (w0 >> 6) & 0x7F, sbase = (w0 & 0x3F) * 2;
  uint32_t count = 0;
  bool buffer = false;
  switch (static_cast<Smem>(op)) {
    case Smem::s_load_b32: count = 1; break;
    case Smem::s_load_b64: count = 2; break;
    case Smem::s_load_b128: count = 4; break;
    case Smem::s_load_b256: count = 8; break;
    case Smem::s_load_b512: count = 16; break;
    case Smem::s_buffer_load_b32: count = 1; buffer = true; break;
    case Smem::s_buffer_load_b64: count = 2; buffer = true; break;
    case Smem::s_buffer_load_b128: count = 4; buffer = true; break;
    case Smem::s_buffer_load_b256: count = 8; buffer = true; break;
    case Smem::s_buffer_load_b512: count = 16; buffer = true; break;
    default: return fail(Status::BadInstruction, "SMEM: an opcode the emulator does not know");
  }
  if (!sgpr_range_ok(sdata, count) || !sgpr_range_ok(sbase, buffer ? 4 : 2)) [[unlikely]] return fail(Status::BadInstruction, "SMEM: registers past s105");
  const uint32_t soffset_code = w1 >> 25;
  uint32_t soffset = 0;
  if (!scalar_src(soffset_code, 0, &soffset) || soffset_code == kCodeLiteral) [[unlikely]] return fail(Status::BadInstruction, "SMEM: a bad offset register");
  if (busy(true, sbase, buffer ? 4 : 2) || code_busy(soffset_code) || busy(true, sdata, count)) [[unlikely]]
    return fail(Status::Hazard, "SMEM: the address registers or the destination still in flight");
  // the 21 bit signed immediate
  const int64_t imm = static_cast<int64_t>(static_cast<int32_t>((w1 & 0x1FFFFF) << 11) >> 11);
  uint64_t base = uint64_t{sgpr[sbase]} | (uint64_t{sgpr[sbase + 1] & 0xFFFF} << 32);
  const int64_t offset = imm + soffset;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t v = 0;
    if (buffer) {
      const int64_t at = offset + 4 * static_cast<int64_t>(i);
      if (at < 0 || static_cast<uint64_t>(at) + 4 > sgpr[sbase + 2]) {      // out of range: zero
        sgpr[sdata + i] = 0;
        continue;
      }
    }
    const uint64_t address = (base + static_cast<uint64_t>(offset + 4 * static_cast<int64_t>(i))) & 0xFFFFFFFFFFFCull;
    if (!env.load32(address, &v)) [[unlikely]] return fail(Status::MemoryFault, "SMEM: an address that is not mapped");
    sgpr[sdata + i] = v;
  }
  track(kLgkm, true, sdata, count);
  return Status::Running;
}

// ---- vector ALU -----------------------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::exec_valu(uint32_t w0, uint32_t w1, uint32_t literal) {
  enum Kind { K1, K2, KC, K3 } kind;
  uint32_t op = 0, vdst = 0, code[3] = {0, 0, 0}, nsrc = 0;
  uint32_t neg = 0, abs = 0, omod = 0, sdst = 0;
  bool clamp = false, e64 = false, vop3b = false;
  if ((w0 & 0xFE000000u) == 0x7E000000u) {
    kind = K1; op = (w0 >> 9) & 0xFF; vdst = (w0 >> 17) & 0xFF; code[0] = w0 & 0x1FF; nsrc = 1;
  } else if ((w0 & 0xFE000000u) == 0x7C000000u) {
    kind = KC; op = (w0 >> 17) & 0xFF; code[0] = w0 & 0x1FF; code[1] = 256 + ((w0 >> 9) & 0xFF); nsrc = 2;
  } else if ((w0 & 0x80000000u) == 0) {
    kind = K2; op = (w0 >> 25) & 0x3F; vdst = (w0 >> 17) & 0xFF; code[0] = w0 & 0x1FF; code[1] = 256 + ((w0 >> 9) & 0xFF); nsrc = 2;
  } else {
    e64 = true;
    const uint32_t full = (w0 >> 16) & 0x3FF;
    vdst = w0 & 0xFF;
    clamp = (w0 >> 15) & 1;
    code[0] = w1 & 0x1FF; code[1] = (w1 >> 9) & 0x1FF; code[2] = (w1 >> 18) & 0x1FF;
    omod = (w1 >> 27) & 3;
    neg = (w1 >> 29) & 7;
    vop3b = full == op_of(Vop3::v_add_co_u32);
    if (vop3b) {
      sdst = (w0 >> 8) & 0x7F;
    } else {
      abs = (w0 >> 8) & 7;
      if ((w0 >> 11) & 0xF) [[unlikely]] return fail(Status::BadInstruction, "VOP3: op_sel on a 32 bit instruction");
    }
    if (full < kVop3FromVop2) { kind = KC; op = full; nsrc = 2; sdst = vdst; }
    else if (full < kVop3FromVop1) { kind = K2; op = full - kVop3FromVop2; nsrc = op == op_of(Vop2::v_cndmask_b32) ? 3 : 2; }
    else if (full < kVop3Native) { kind = K1; op = full - kVop3FromVop1; nsrc = 1; }
    else { kind = K3; op = full; nsrc = 3; }
  }
  // the sources: a literal only where the encoding has one (the caller passes the dword after the instruction); at most two scalar values (the
  // constant bus of graphics 11: SGPRs and the literal) in a VOP3, one in the 32 bit encodings.
  uint32_t scalars[3] = {}, scalar_count = 0;
  for (uint32_t n = 0; n < nsrc; ++n) {
    const uint32_t c = code[n];
    if (c >= 256) continue;
    uint32_t v = 0;
    if (!scalar_src(c, literal, &v)) [[unlikely]] return fail(Status::BadInstruction, "VALU: a source it cannot read");
    if (c <= 127 || c == kCodeLiteral) {
      bool seen = false;
      for (uint32_t k = 0; k < scalar_count; ++k) seen |= scalars[k] == c;
      if (!seen) scalars[scalar_count++] = c;
    }
  }
  if (scalar_count > (e64 ? 2u : 1u)) [[unlikely]] return fail(Status::BadInstruction, "VALU: more scalar operands than the constant bus carries");
  for (uint32_t n = 0; n < nsrc; ++n)
    if (code_busy(code[n])) [[unlikely]] return fail(Status::Hazard, "VALU: a source still being loaded");

  const auto read = [&](uint32_t n, uint32_t lane) -> uint32_t {
    uint32_t v = 0;
    if (code[n] >= 256) return vgpr[code[n] - 256][lane];
    (void)scalar_src(code[n], literal, &v);   // (checked above)
    return v;
  };
  const auto fsrc = [&](uint32_t n, uint32_t lane) -> float {
    float f = ftz(as_float(read(n, lane)));
    if (abs >> n & 1) f = as_float(as_bits(f) & 0x7FFFFFFFu);
    if (neg >> n & 1) f = as_float(as_bits(f) ^ 0x80000000u);
    return f;
  };
  const uint32_t mask = exec();
  const auto lanes_do = [&](auto&& body) {
    for (uint32_t lane = 0; lane < kWaveSize; ++lane)
      if (mask >> lane & 1) body(lane);
  };
  // integer instructions take no source or output modifiers
  const auto integer_only = [&]() { return neg == 0 && abs == 0 && omod == 0 && !clamp; };

  if (kind == KC) {
    const bool is_f = op >= op_of(Vopc::v_cmp_f_f32) && op <= op_of(Vopc::v_cmp_t_f32);
    const bool is_i = op >= op_of(Vopc::v_cmp_f_i32) && op <= op_of(Vopc::v_cmp_t_u32);
    if (!is_f && !is_i) [[unlikely]] return fail(Status::BadInstruction, "VOPC: an opcode the emulator does not know");
    if ((is_i && !integer_only()) || omod != 0 || clamp) [[unlikely]] return fail(Status::BadInstruction, "VOPC: modifiers it does not take");
    uint32_t result = 0;
    lanes_do([&](uint32_t lane) {
      bool r;
      if (is_f) {
        r = compare_f(op, fsrc(0, lane), fsrc(1, lane));
      } else {
        const uint32_t a = read(0, lane), b = read(1, lane);
        const bool is_signed = op < op_of(Vopc::v_cmp_f_u32);
        r = compare_i(op, is_signed ? int64_t{static_cast<int32_t>(a)} : int64_t{a}, is_signed ? int64_t{static_cast<int32_t>(b)} : int64_t{b});
      }
      result |= uint32_t{r} << lane;
    });
    // (the lanes outside EXEC get 0)
    const uint32_t dst = e64 ? sdst : kCodeVccLo;
    if (code_busy(dst)) [[unlikely]] return fail(Status::Hazard, "VOPC: the destination still being loaded");
    if (!put_sdst(dst, result)) [[unlikely]] return fail(Status::BadInstruction, "VOPC: a destination that is not writable");
    return Status::Running;
  }

  // v_readfirstlane_b32: the first active lane's value (lane 0 when none is) into an SGPR
  if (kind == K1 && op == op_of(Vop1::v_readfirstlane_b32)) {
    if (!integer_only() || code_busy(vdst)) [[unlikely]] return fail(Status::BadInstruction, "v_readfirstlane_b32: modifiers or a busy destination");
    const uint32_t lane = mask ? static_cast<uint32_t>(__builtin_ctz(mask)) : 0;
    if (!put_sdst(vdst, read(0, lane))) [[unlikely]] return fail(Status::BadInstruction, "v_readfirstlane_b32: a destination that is not writable");
    return Status::Running;
  }
  if (busy(false, vdst, 1)) [[unlikely]] return fail(Status::Hazard, "VALU: the destination still being loaded or exported");

  // The result of each lane: an integer pattern, or a float that the output modifiers then apply to.
  enum class R { Int, Float };
  const auto finish = [&](uint32_t lane, uint32_t bits, R kind_of) {
    if (kind_of == R::Float) {
      float f = ftz(as_float(bits));
      if (omod == 1) f *= 2.0f; else if (omod == 2) f *= 4.0f; else if (omod == 3) f *= 0.5f;
      if (clamp) f = clamp01(f);
      bits = as_bits(ftz(f));
    }
    vgpr[vdst][lane] = bits;
  };

  if (kind == K1) {
    const Vop1 o = static_cast<Vop1>(op);
    switch (o) {
      case Vop1::v_nop: return Status::Running;
      case Vop1::v_mov_b32: case Vop1::v_not_b32: case Vop1::v_cvt_f32_i32: case Vop1::v_cvt_f32_u32:
        if (o == Vop1::v_mov_b32 || o == Vop1::v_not_b32 ? !integer_only() : (neg | abs) != 0) [[unlikely]]
          return fail(Status::BadInstruction, "VOP1: modifiers on an integer source");
        lanes_do([&](uint32_t lane) {
          const uint32_t a = read(0, lane);
          if (o == Vop1::v_mov_b32) finish(lane, a, R::Int);
          else if (o == Vop1::v_not_b32) finish(lane, ~a, R::Int);
          else if (o == Vop1::v_cvt_f32_i32) finish(lane, as_bits(static_cast<float>(static_cast<int32_t>(a))), R::Float);
          else finish(lane, as_bits(static_cast<float>(a)), R::Float);
        });
        return Status::Running;
      case Vop1::v_cvt_i32_f32: case Vop1::v_cvt_u32_f32:
        if (omod != 0 || clamp) [[unlikely]] return fail(Status::BadInstruction, "VOP1: output modifiers on an integer result");
        lanes_do([&](uint32_t lane) {
          const float a = fsrc(0, lane);
          finish(lane, o == Vop1::v_cvt_i32_f32 ? static_cast<uint32_t>(to_i32(a)) : to_u32(a), R::Int);
        });
        return Status::Running;
      case Vop1::v_fract_f32: case Vop1::v_trunc_f32: case Vop1::v_ceil_f32: case Vop1::v_rndne_f32: case Vop1::v_floor_f32: case Vop1::v_exp_f32:
      case Vop1::v_log_f32: case Vop1::v_rcp_f32: case Vop1::v_rcp_iflag_f32: case Vop1::v_rsq_f32: case Vop1::v_sqrt_f32: case Vop1::v_sin_f32:
      case Vop1::v_cos_f32:
        lanes_do([&](uint32_t lane) {
          const float a = fsrc(0, lane);
          float f = 0;
          switch (o) {
            case Vop1::v_fract_f32: f = fract_f(a); break;
            case Vop1::v_trunc_f32: f = trunc_f(a); break;
            case Vop1::v_ceil_f32: f = ceil_f(a); break;
            case Vop1::v_rndne_f32: f = rndne_f(a); break;
            case Vop1::v_floor_f32: f = floor_f(a); break;
            case Vop1::v_exp_f32: f = exp2_f(a); break;
            case Vop1::v_log_f32: f = log2_f(a); break;
            case Vop1::v_rsq_f32: f = rsq_f(a); break;
            case Vop1::v_sqrt_f32: f = sqrt_f(a); break;
            case Vop1::v_sin_f32: f = sin_f(a); break;
            case Vop1::v_cos_f32: f = cos_f(a); break;
            default: f = rcp_f(a); break;
          }
          finish(lane, as_bits(f), R::Float);
        });
        return Status::Running;
      default: return fail(Status::BadInstruction, "VOP1: an opcode the emulator does not know");
    }
  }

  if (kind == K2) {
    const Vop2 o = static_cast<Vop2>(op);
    switch (o) {
      case Vop2::v_cndmask_b32: {
        // the select: VCC in the 32 bit encoding, the scalar source in src2 of the VOP3 one (the modifiers act on the sign bit of the values)
        uint32_t select = vcc();
        if (e64) {
          if (code[2] >= 256 || !scalar_src(code[2], literal, &select)) [[unlikely]] return fail(Status::BadInstruction, "v_cndmask_b32: a select that is not scalar");
          if ((neg | abs) & 4 || omod != 0 || clamp) [[unlikely]] return fail(Status::BadInstruction, "v_cndmask_b32: modifiers it does not take");
        }
        if (code_busy(kCodeVccLo)) [[unlikely]] return fail(Status::Hazard, "v_cndmask_b32: VCC still being loaded");
        lanes_do([&](uint32_t lane) {
          uint32_t a = read(0, lane), b = read(1, lane);
          if (abs & 1) a &= 0x7FFFFFFFu;
          if (abs & 2) b &= 0x7FFFFFFFu;
          if (neg & 1) a ^= 0x80000000u;
          if (neg & 2) b ^= 0x80000000u;
          finish(lane, (select >> lane & 1) ? b : a, R::Int);
        });
        return Status::Running;
      }
      case Vop2::v_add_f32: case Vop2::v_sub_f32: case Vop2::v_subrev_f32: case Vop2::v_mul_f32: case Vop2::v_min_f32: case Vop2::v_max_f32:
      case Vop2::v_fmac_f32: case Vop2::v_fmamk_f32: case Vop2::v_fmaak_f32:
        lanes_do([&](uint32_t lane) {
          const float a = fsrc(0, lane), b = fsrc(1, lane);
          float f = 0;
          switch (o) {
            case Vop2::v_add_f32: f = a + b; break;
            case Vop2::v_sub_f32: f = a - b; break;
            case Vop2::v_subrev_f32: f = b - a; break;
            case Vop2::v_mul_f32: f = a * b; break;
            case Vop2::v_min_f32: f = min_f(a, b); break;
            case Vop2::v_max_f32: f = max_f(a, b); break;
            case Vop2::v_fmac_f32: f = fma_f(a, b, ftz(vgpr_f(vdst, lane))); break;
            case Vop2::v_fmamk_f32: f = fma_f(a, ftz(as_float(literal)), b); break;
            default: f = fma_f(a, b, ftz(as_float(literal))); break;       // v_fmaak_f32
          }
          finish(lane, as_bits(f), R::Float);
        });
        return Status::Running;
      case Vop2::v_cvt_pk_rtz_f16_f32:
        if (omod != 0 || clamp) [[unlikely]] return fail(Status::BadInstruction, "v_cvt_pk_rtz_f16_f32: output modifiers");
        lanes_do([&](uint32_t lane) { finish(lane, uint32_t{to_half_rtz(fsrc(0, lane))} | uint32_t{to_half_rtz(fsrc(1, lane))} << 16, R::Int); });
        return Status::Running;
      case Vop2::v_min_i32: case Vop2::v_max_i32: case Vop2::v_min_u32: case Vop2::v_max_u32: case Vop2::v_lshrrev_b32: case Vop2::v_ashrrev_i32:
      case Vop2::v_lshlrev_b32: case Vop2::v_and_b32: case Vop2::v_or_b32: case Vop2::v_xor_b32: case Vop2::v_mul_i32_i24: case Vop2::v_mul_u32_u24:
      case Vop2::v_add_nc_u32: case Vop2::v_sub_nc_u32: case Vop2::v_subrev_nc_u32:
        if (!integer_only()) [[unlikely]] return fail(Status::BadInstruction, "VOP2: modifiers on an integer instruction");
        lanes_do([&](uint32_t lane) {
          const uint32_t a = read(0, lane), b = read(1, lane);
          const int32_t sa = static_cast<int32_t>(a), sb = static_cast<int32_t>(b);
          uint32_t r = 0;
          switch (o) {
            case Vop2::v_min_i32: r = sa < sb ? a : b; break;
            case Vop2::v_max_i32: r = sa > sb ? a : b; break;
            case Vop2::v_min_u32: r = a < b ? a : b; break;
            case Vop2::v_max_u32: r = a > b ? a : b; break;
            case Vop2::v_lshrrev_b32: r = b >> (a & 31); break;
            case Vop2::v_ashrrev_i32: r = static_cast<uint32_t>(sb >> (a & 31)); break;
            case Vop2::v_lshlrev_b32: r = b << (a & 31); break;
            case Vop2::v_and_b32: r = a & b; break;
            case Vop2::v_or_b32: r = a | b; break;
            case Vop2::v_xor_b32: r = a ^ b; break;
            case Vop2::v_mul_i32_i24: r = static_cast<uint32_t>((static_cast<int32_t>(a << 8) >> 8) * (static_cast<int32_t>(b << 8) >> 8)); break;
            case Vop2::v_mul_u32_u24: r = (a & 0xFFFFFF) * (b & 0xFFFFFF); break;
            case Vop2::v_add_nc_u32: r = a + b; break;
            case Vop2::v_sub_nc_u32: r = a - b; break;
            default: r = b - a; break;       // v_subrev_nc_u32
          }
          finish(lane, r, R::Int);
        });
        return Status::Running;
      default: return fail(Status::BadInstruction, "VOP2: an opcode the emulator does not know");
    }
  }

  // the VOP3-only instructions
  const Vop3 o = static_cast<Vop3>(op);
  switch (o) {
    case Vop3::v_fma_f32: case Vop3::v_min3_f32: case Vop3::v_max3_f32: case Vop3::v_med3_f32:
      lanes_do([&](uint32_t lane) {
        const float a = fsrc(0, lane), b = fsrc(1, lane), c = fsrc(2, lane);
        float f;
        if (o == Vop3::v_fma_f32) f = fma_f(a, b, c);
        else if (o == Vop3::v_min3_f32) f = min_f(min_f(a, b), c);
        else if (o == Vop3::v_max3_f32) f = max_f(max_f(a, b), c);
        else f = med3_f(a, b, c);
        finish(lane, as_bits(f), R::Float);
      });
      return Status::Running;
    case Vop3::v_cubeid_f32: case Vop3::v_cubesc_f32: case Vop3::v_cubetc_f32: case Vop3::v_cubema_f32:
      // the face of the direction (x, y, z), the coordinates on it and twice the major axis: the major axis is z if |z| >= |x|, |y|, else y if
      // |y| >= |x|, else x (the ISA guide's pseudocode)
      lanes_do([&](uint32_t lane) {
        const float x = fsrc(0, lane), y = fsrc(1, lane), z = fsrc(2, lane);
        const float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, az = z < 0 ? -z : z;
        uint32_t face;
        if (az >= ax && az >= ay) face = z < 0 ? 5 : 4;
        else if (ay >= ax) face = y < 0 ? 3 : 2;
        else face = x < 0 ? 1 : 0;
        float sc, tc, ma;
        switch (face) {
          case 0: sc = -z; tc = -y; ma = x; break;
          case 1: sc = z; tc = -y; ma = x; break;
          case 2: sc = x; tc = z; ma = y; break;
          case 3: sc = x; tc = -z; ma = y; break;
          case 4: sc = x; tc = -y; ma = z; break;
          default: sc = -x; tc = -y; ma = z; break;
        }
        const float f = o == Vop3::v_cubeid_f32 ? static_cast<float>(face) : o == Vop3::v_cubesc_f32 ? sc : o == Vop3::v_cubetc_f32 ? tc : 2.0f * ma;
        finish(lane, as_bits(f), R::Float);
      });
      return Status::Running;
    case Vop3::v_ldexp_f32:
      if ((neg | abs) & 2) [[unlikely]] return fail(Status::BadInstruction, "v_ldexp_f32: modifiers on the exponent");
      lanes_do([&](uint32_t lane) {
        const float a = fsrc(0, lane);
        int32_t e = static_cast<int32_t>(read(1, lane));
        e = e > 300 ? 300 : (e < -300 ? -300 : e);
        double d = a;
        for (; e > 0; --e) d *= 2.0;
        for (; e < 0; ++e) d *= 0.5;
        finish(lane, as_bits(static_cast<float>(d)), R::Float);
      });
      return Status::Running;
    case Vop3::v_bfe_u32: case Vop3::v_bfe_i32: case Vop3::v_bfi_b32: case Vop3::v_mad_i32_i24: case Vop3::v_mad_u32_u24: case Vop3::v_mul_lo_u32:
    case Vop3::v_mul_hi_u32: case Vop3::v_mbcnt_lo_u32_b32:
      if (!integer_only()) [[unlikely]] return fail(Status::BadInstruction, "VOP3: modifiers on an integer instruction");
      lanes_do([&](uint32_t lane) {
        const uint32_t a = read(0, lane), b = read(1, lane), c = (o == Vop3::v_mul_lo_u32 || o == Vop3::v_mul_hi_u32 || o == Vop3::v_mbcnt_lo_u32_b32) ? 0 : read(2, lane);
        uint32_t r = 0;
        switch (o) {
          case Vop3::v_bfe_u32: case Vop3::v_bfe_i32: {
            const uint32_t offset = b & 31, width = c & 31;
            if (width == 0) break;
            const uint32_t field = (a >> offset) & ((width == 32 ? 0 : (1u << width)) - 1);
            r = o == Vop3::v_bfe_u32 || !(field >> (width - 1) & 1) ? field : field | ~((1u << width) - 1);
            break;
          }
          case Vop3::v_bfi_b32: r = (a & b) | (~a & c); break;
          case Vop3::v_mad_i32_i24: r = static_cast<uint32_t>((static_cast<int32_t>(a << 8) >> 8) * (static_cast<int32_t>(b << 8) >> 8)) + c; break;
          case Vop3::v_mad_u32_u24: r = (a & 0xFFFFFF) * (b & 0xFFFFFF) + c; break;
          case Vop3::v_mul_lo_u32: r = a * b; break;
          case Vop3::v_mul_hi_u32: r = static_cast<uint32_t>((uint64_t{a} * b) >> 32); break;
          default: r = static_cast<uint32_t>(__builtin_popcount(a & ((1u << lane) - 1))) + b; break;   // v_mbcnt_lo: the set bits below this lane
        }
        finish(lane, r, R::Int);
      });
      return Status::Running;
    case Vop3::v_add_co_u32: {       // VOP3b: the carry out to sdst
      if (omod != 0 || neg != 0) [[unlikely]] return fail(Status::BadInstruction, "v_add_co_u32: modifiers");
      uint32_t carry = 0;
      lanes_do([&](uint32_t lane) {
        const uint64_t s = uint64_t{read(0, lane)} + read(1, lane);
        carry |= uint32_t{(s >> 32) != 0} << lane;
        finish(lane, clamp && (s >> 32) ? 0xFFFFFFFFu : static_cast<uint32_t>(s), R::Int);
      });
      if (code_busy(sdst) || !put_sdst(sdst, carry)) [[unlikely]] return fail(Status::BadInstruction, "v_add_co_u32: a carry destination that is not writable");
      return Status::Running;
    }
    default: return fail(Status::BadInstruction, "VOP3: an opcode the emulator does not know");
  }
  (void)vop3b;
}

// ---- interpolation --------------------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::exec_ldsdir(uint32_t w, IEnvironment& env) {
  const uint32_t vdst = w & 0xFF, chan = (w >> 8) & 3, attr = (w >> 10) & 0x3F, op = (w >> 20) & 3;
  if (op != op_of(Ldsdir::lds_param_load)) [[unlikely]] return fail(Status::BadInstruction, "LDSDIR: only lds_param_load is emulated");
  if (busy(false, vdst, 1)) [[unlikely]] return fail(Status::Hazard, "lds_param_load: the destination still in flight");
  // (wait_vdst orders the load after VALU writes in flight: the emulator has none in flight)
  const uint32_t mask = exec();
  for (uint32_t quad = 0; quad < kWaveSize / 4; ++quad) {
    if (((mask >> (4 * quad)) & 0xF) == 0) continue;
    float p[3] = {0, 0, 0};
    env.param_load(m0(), attr, chan, quad, p);
    for (uint32_t k = 0; k < 4; ++k) {
      const uint32_t lane = 4 * quad + k;
      if (mask >> lane & 1) vgpr[vdst][lane] = k < 3 ? as_bits(p[k]) : kQuietNan;
    }
  }
  track(kExp, false, vdst, 1);
  return Status::Running;
}

Status Wave::exec_vinterp(uint32_t w0, uint32_t w1) {
  const uint32_t vdst = w0 & 0xFF, wait_exp = (w0 >> 8) & 7, op = (w0 >> 16) & 0x7F;
  const bool clamp = (w0 >> 15) & 1;
  const uint32_t code[3] = {w1 & 0x1FF, (w1 >> 9) & 0x1FF, (w1 >> 18) & 0x1FF}, neg = (w1 >> 29) & 7;
  if (op > op_of(Vinterp::v_interp_p2_f32) || ((w0 >> 11) & 0xF) != 0) [[unlikely]] return fail(Status::BadInstruction, "VINTERP: only the f32 steps are emulated");
  if (code[0] < 256 || code[1] < 256 || code[2] < 256) [[unlikely]] return fail(Status::BadInstruction, "VINTERP: a source that is not a VGPR");
  wait(kExp, wait_exp);
  for (uint32_t c : code)
    if (code_busy(c)) [[unlikely]] return fail(Status::Hazard, "VINTERP: a source still being loaded (wait_exp too high)");
  if (busy(false, vdst, 1)) [[unlikely]] return fail(Status::Hazard, "VINTERP: the destination still in flight");
  const auto value = [&](uint32_t n, uint32_t lane) {
    float f = ftz(as_float(vgpr[code[n] - 256][lane]));
    return (neg >> n & 1) ? -f : f;
  };
  // (the quad's other lanes are read whatever EXEC is; all lanes are computed before any is written)
  const uint32_t mask = exec();
  uint32_t out[kWaveSize] = {};
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    if (!(mask >> lane & 1)) continue;
    const uint32_t quad = lane & ~3u;
    float f = op == op_of(Vinterp::v_interp_p10_f32) ? fma_f(value(0, quad + 1), value(1, lane), value(2, quad))
                                                     : fma_f(value(0, quad + 2), value(1, lane), value(2, lane));
    f = ftz(f);
    if (clamp) f = clamp01(f);
    out[lane] = as_bits(f);
  }
  for (uint32_t lane = 0; lane < kWaveSize; ++lane)
    if (mask >> lane & 1) vgpr[vdst][lane] = out[lane];
  return Status::Running;
}

// ---- exports and vector memory ---------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::exec_exp(uint32_t w0, uint32_t w1, IEnvironment& env) {
  const uint32_t en = w0 & 0xF, target = (w0 >> 4) & 0x3F;
  const bool done = (w0 >> 11) & 1;
  // graphics 11: mrt0..7, mrtz, null, pos0..4, prim, the dual source targets; no parameters (they go through the attribute ring)
  const bool valid = target <= 9 || (target >= 12 && target <= 16) || (target >= 20 && target <= 22);
  // (bits 25:12 and 10 are reserved, except row_en (13), which a pixel or vertex shader does not use)
  if (!valid || (w0 & 0x03FFF400u) != 0) [[unlikely]] return fail(Status::BadInstruction, "EXP: a target or a bit graphics 11 does not have");
  const uint32_t reg[4] = {w1 & 0xFF, (w1 >> 8) & 0xFF, (w1 >> 16) & 0xFF, (w1 >> 24) & 0xFF};
  uint32_t values[kWaveSize][4] = {};
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(en >> i & 1)) continue;
    if (busy(false, reg[i], 1, false)) [[unlikely]] return fail(Status::Hazard, "EXP: a source still being loaded");
    for (uint32_t lane = 0; lane < kWaveSize; ++lane) values[lane][i] = vgpr[reg[i]][lane];
  }
  env.export_data(target, en, values, exec(), done);
  for (uint32_t i = 0; i < 4; ++i)
    if (en >> i & 1) track(kExp, false, reg[i], 1, true);
  return Status::Running;
}

Status Wave::exec_mubuf(uint32_t w0, uint32_t w1, IEnvironment& env) {
  const uint32_t inst_offset = w0 & 0xFFF, op = (w0 >> 18) & 0xFF;
  const bool lds = (w0 >> 16) & 1;
  const uint32_t vaddr = w1 & 0xFF, vdata = (w1 >> 8) & 0xFF, srsrc = ((w1 >> 16) & 0x1F) * 4, soffset_code = (w1 >> 24) & 0xFF;
  const bool tfe = (w1 >> 21) & 1, offen = (w1 >> 22) & 1, idxen = (w1 >> 23) & 1;
  uint32_t count = 0;
  bool format = false, store = false;
  switch (static_cast<Mubuf>(op)) {
    case Mubuf::buffer_load_format_x: count = 1; format = true; break;
    case Mubuf::buffer_load_format_xy: count = 2; format = true; break;
    case Mubuf::buffer_load_format_xyz: count = 3; format = true; break;
    case Mubuf::buffer_load_format_xyzw: count = 4; format = true; break;
    case Mubuf::buffer_load_b32: count = 1; break;
    case Mubuf::buffer_load_b64: count = 2; break;
    case Mubuf::buffer_load_b96: count = 3; break;
    case Mubuf::buffer_load_b128: count = 4; break;
    case Mubuf::buffer_store_b32: count = 1; store = true; break;
    case Mubuf::buffer_store_b64: count = 2; store = true; break;
    case Mubuf::buffer_store_b96: count = 3; store = true; break;
    case Mubuf::buffer_store_b128: count = 4; store = true; break;
    default: return fail(Status::BadInstruction, "MUBUF: an opcode the emulator does not know");
  }
  const uint32_t address_regs = uint32_t{idxen} + uint32_t{offen};
  if (lds || tfe || !sgpr_range_ok(srsrc, 4) || !vgpr_range_ok(vdata, count) || !vgpr_range_ok(vaddr, address_regs > 0 ? address_regs : 1)) [[unlikely]]
    return fail(Status::BadInstruction, "MUBUF: LDS / TFE forms or registers past the files");
  uint32_t soffset = 0;
  if (soffset_code == kCodeLiteral || !scalar_src(soffset_code, 0, &soffset)) [[unlikely]] return fail(Status::BadInstruction, "MUBUF: a bad scalar offset");
  if (busy(true, srsrc, 4) || code_busy(soffset_code) || (address_regs && busy(false, vaddr, address_regs, false)) || busy(false, vdata, count, !store)) [[unlikely]]
    return fail(Status::Hazard, "MUBUF: the descriptor, the address or the data still in flight");
  const BufferDesc d = decode_buffer(ArrayView<const uint32_t>(sgpr).subview(srsrc).first(4));
  const BufferFormat fmt = format ? buffer_format(d.format) : BufferFormat{};
  if (format && fmt.bytes == 0) [[unlikely]] return fail(Status::BadInstruction, "buffer_load_format: a format the emulator does not know");
  const uint32_t mask = exec();
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    if (!(mask >> lane & 1)) continue;
    // the index (idxen) and the offset (offen) from the VGPRs, the index first when both
    uint32_t reg = vaddr;
    uint64_t index = d.add_tid ? lane : 0, offset = inst_offset;
    if (idxen) index += vgpr[reg++][lane];
    if (offen) offset += vgpr[reg][lane];
    const uint64_t payload = format ? fmt.bytes : 4 * count;
    const bool oob = out_of_range(d, index, offset, payload);
    if (store) {
      if (oob) continue;      // (dropped)
      for (uint32_t i = 0; i < count; ++i) {
        const uint64_t address = d.base + soffset + buffer_offset(d, index, offset + 4 * i);
        if (!env.store32(address, vgpr[vdata + i][lane])) [[unlikely]] return fail(Status::MemoryFault, "MUBUF: a store to an address that is not mapped");
      }
      continue;
    }
    if (!format) {
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = 0;
        if (!oob && !env.load32(d.base + soffset + buffer_offset(d, index, offset + 4 * i), &v)) [[unlikely]]
          return fail(Status::MemoryFault, "MUBUF: a load from an address that is not mapped");
        vgpr[vdata + i][lane] = v;
      }
      continue;
    }
    // a typed load: the format's components (missing ones 0, 0, 0, 1; out of range all 0), then the descriptor's destination selects
    uint32_t comp[4] = {0, 0, 0, 0x3F800000u};
    if (oob) {
      comp[3] = 0;
    } else if (fmt.unorm8) {
      uint32_t v = 0;
      if (!env.load32(d.base + soffset + buffer_offset(d, index, offset), &v)) [[unlikely]] return fail(Status::MemoryFault, "MUBUF: a load from an address that is not mapped");
      for (uint32_t i = 0; i < 4; ++i) comp[i] = as_bits(static_cast<float>((v >> (8 * i)) & 0xFF) / 255.0f);
    } else {
      for (uint32_t i = 0; i < fmt.components; ++i)
        if (!env.load32(d.base + soffset + buffer_offset(d, index, offset + 4 * i), &comp[i])) [[unlikely]]
          return fail(Status::MemoryFault, "MUBUF: a load from an address that is not mapped");
    }
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t sel = d.dst_sel[i];
      vgpr[vdata + i][lane] = sel >= 4 ? comp[sel - 4] : sel == 1 ? 0x3F800000u : 0;
    }
  }
  if (!store) track(kVm, false, vdata, count);
  return Status::Running;
}

Status Wave::exec_mimg(uint32_t w0, uint32_t w1, IEnvironment& env) {
  const uint32_t op = (w0 >> 18) & 0xFF, dmask = (w0 >> 8) & 0xF, dim = (w0 >> 2) & 7;
  const bool nsa = w0 & 1;
  const uint32_t vaddr = w1 & 0xFF, vdata = (w1 >> 8) & 0xFF, srsrc = ((w1 >> 16) & 0x1F) * 4, ssamp = ((w1 >> 26) & 0x1F) * 4;
  const Mimg o = static_cast<Mimg>(op);
  static constexpr uint8_t kCoords[8] = {1, 2, 3, 3, 2, 3, 0, 0};       // 1D, 2D, 3D, cube, 1D array, 2D array (no MSAA)
  const uint32_t coords = kCoords[dim];
  uint32_t extra = 0;
  bool derivatives = false;
  switch (o) {
    case Mimg::image_sample: derivatives = true; break;
    case Mimg::image_sample_b: derivatives = true; extra = 1; break;
    case Mimg::image_sample_l: extra = 1; break;
    case Mimg::image_sample_lz: break;
    default: return fail(Status::BadInstruction, "MIMG: an opcode the emulator does not know");
  }
  const uint32_t results = static_cast<uint32_t>(__builtin_popcount(dmask));
  // (NSA, A16, D16, TFE / LWE and the like change the register layout: not emulated)
  if (nsa || coords == 0 || results == 0 || (w1 & 0x03E00000u) != 0 || (w0 & 0x00030000u) != 0) [[unlikely]]
    return fail(Status::BadInstruction, "MIMG: a form the emulator does not know");
  const uint32_t address_count = coords + extra;
  if (!sgpr_range_ok(srsrc, 8) || !sgpr_range_ok(ssamp, 4) || !vgpr_range_ok(vaddr, address_count) || !vgpr_range_ok(vdata, results)) [[unlikely]]
    return fail(Status::BadInstruction, "MIMG: registers past the files");
  if (busy(true, srsrc, 8) || busy(true, ssamp, 4) || busy(false, vaddr, address_count, false) || busy(false, vdata, results)) [[unlikely]]
    return fail(Status::Hazard, "MIMG: the descriptors, the address or the destination still in flight");
  // the address registers: the bias first (image_sample_b), then the coordinates, then the lod (image_sample_l)
  const uint32_t first_coord = vaddr + (o == Mimg::image_sample_b ? 1 : 0);
  const uint32_t mask = exec();
  float out[kWaveSize][4] = {};
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    if (!(mask >> lane & 1)) continue;
    SampleRequest r;
    r.op = o;
    r.dim = static_cast<Dim>(dim);
    r.image = ArrayView<const uint32_t>(sgpr).subview(srsrc).first(8);
    r.sampler = ArrayView<const uint32_t>(sgpr).subview(ssamp).first(4);
    r.dmask = dmask;
    r.coord_count = coords;
    r.lane = lane;
    for (uint32_t i = 0; i < coords; ++i) r.coords[i] = vgpr_f(first_coord + i, lane);
    if (o == Mimg::image_sample_b) r.bias = vgpr_f(vaddr, lane);
    if (o == Mimg::image_sample_l) r.lod = vgpr_f(first_coord + coords, lane);
    r.derivatives = derivatives;
    if (derivatives) {
      const uint32_t quad = lane & ~3u;
      for (uint32_t i = 0; i < coords; ++i) {
        r.ddx[i] = vgpr_f(first_coord + i, quad + 1) - vgpr_f(first_coord + i, quad);
        r.ddy[i] = vgpr_f(first_coord + i, quad + 2) - vgpr_f(first_coord + i, quad);
      }
    }
    env.sample(r, out[lane]);
  }
  for (uint32_t lane = 0; lane < kWaveSize; ++lane) {
    if (!(mask >> lane & 1)) continue;
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; ++i)
      if (dmask >> i & 1) set_vgpr_f(vdata + n++, lane, out[lane][i]);
  }
  track(kVm, false, vdata, results);
  return Status::Running;
}

// ---- the loop -------------------------------------------------------------------------------------------------------------------------------------------------------------

Status Wave::step(ArrayView<const uint32_t> code, IEnvironment& env) {
  if (status != Status::Running) return status;
  if (pc >= code.size()) [[unlikely]] return fail(Status::BadInstruction, "the code ends without s_endpgm");
  const uint32_t length = instruction_length(code.subview(pc));
  if (length == 0) [[unlikely]] return fail(Status::BadInstruction, "an encoding the emulator does not know, or one cut short");
  const uint32_t w0 = code[pc];
  const uint32_t w1 = length > 1 ? code[pc + 1] : 0;
  const uint32_t w2 = length > 2 ? code[pc + 2] : 0;
  const uint32_t code_size = static_cast<uint32_t>(code.size());
  Status s;
  if ((w0 & 0xFF800000u) == 0xBE800000u) s = exec_sop1(w0, w1);
  else if ((w0 & 0xFF800000u) == 0xBF000000u) s = exec_sopc(w0, w1);
  else if ((w0 & 0xFF800000u) == 0xBF800000u) s = exec_sopp(w0, code_size);
  else if ((w0 & 0xF0000000u) == 0xB0000000u) s = exec_sopk(w0);
  else if ((w0 & 0xC0000000u) == 0x80000000u) s = exec_sop2(w0, w1);
  else if ((w0 & 0xFC000000u) == 0xD4000000u) s = exec_valu(w0, w1, w2);
  else if ((w0 & 0xFF800000u) == 0xCD000000u) s = exec_vinterp(w0, w1);
  else if ((w0 & 0xFFC00000u) == 0xCE000000u) s = exec_ldsdir(w0, env);
  else if ((w0 & 0xFC000000u) == 0xF4000000u) s = exec_smem(w0, w1, env);
  else if ((w0 & 0xFC000000u) == 0xF8000000u) s = exec_exp(w0, w1, env);
  else if ((w0 & 0xFC000000u) == 0xE0000000u) s = exec_mubuf(w0, w1, env);
  else if ((w0 & 0xFC000000u) == 0xF0000000u) s = exec_mimg(w0, w1, env);
  else if ((w0 & 0x80000000u) == 0) s = exec_valu(w0, 0, w1);       // VOP1, VOP2, VOPC: the literal follows the one dword
  else s = fail(Status::BadInstruction, "an encoding the emulator does not know");
  ++steps;
  if (s == Status::Running) pc += length;
  return s;
}

Status Wave::run(ArrayView<const uint32_t> code, IEnvironment& env, uint64_t max_steps) {
  while (status == Status::Running) {
    if (steps >= max_steps) [[unlikely]] return fail(Status::StepLimit, "the step limit");
    step(code, env);
  }
  return status;
}

}  // namespace rdna3
