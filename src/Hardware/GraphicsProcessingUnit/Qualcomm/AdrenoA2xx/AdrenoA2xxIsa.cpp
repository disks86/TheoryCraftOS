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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx::isa {

namespace {

constexpr uint64_t field_mask(uint32_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

// --- 48-bit CF access ---
constexpr uint32_t get48(uint64_t bits, IsaField f) { return static_cast<uint32_t>((bits >> f.low) & field_mask(f.bits)); }
// A field wider than 32 bits (the reserved runs), only ever compared with zero.
constexpr bool any48(uint64_t bits, IsaField f) { return ((bits >> f.low) & field_mask(f.bits)) != 0; }
// Places `value` into `f`; false when it does not fit (the bits are then left as they were).
bool put48(uint64_t& bits, IsaField f, uint32_t value) {
  if (uint64_t{value} > field_mask(f.bits)) [[unlikely]] return false;
  bits |= uint64_t{value} << f.low;
  return true;
}

// --- 96-bit slot access: lo = dwords 0 and 1, hi = dword 2 ---
struct Bits96 {
  uint64_t lo = 0;
  uint32_t hi = 0;
};
Bits96 load96(ArrayView<const uint32_t> w) { return {uint64_t{w[0]} | uint64_t{w[1]} << 32, w[2]}; }
void store96(const Bits96& b, ArrayView<uint32_t> w) {
  w[0] = static_cast<uint32_t>(b.lo);
  w[1] = static_cast<uint32_t>(b.lo >> 32);
  w[2] = b.hi;
}
uint32_t get96(const Bits96& b, IsaField f) {
  if (f.low >= 64) return static_cast<uint32_t>((uint64_t{b.hi} >> (f.low - 64)) & field_mask(f.bits));
  if (f.low + f.bits <= 64) return static_cast<uint32_t>((b.lo >> f.low) & field_mask(f.bits));
  const uint32_t low_bits = 64u - f.low;   // a field across bit 64 (none in the generated layouts, kept general)
  return static_cast<uint32_t>(((b.lo >> f.low) | uint64_t{b.hi} << low_bits) & field_mask(f.bits));
}
bool put96(Bits96& b, IsaField f, uint32_t value) {
  if (uint64_t{value} > field_mask(f.bits)) [[unlikely]] return false;
  if (f.low >= 64) {
    b.hi |= value << (f.low - 64);
  } else if (f.low + f.bits <= 64) {
    b.lo |= uint64_t{value} << f.low;
  } else {
    const uint32_t low_bits = 64u - f.low;
    b.lo |= uint64_t{value} << f.low;
    b.hi |= static_cast<uint32_t>(uint64_t{value} >> low_bits);
  }
  return true;
}
// Two fields that follow each other, read as one (the Xenos-wide addresses).
constexpr IsaField join(IsaField low, IsaField high) { return {low.low, static_cast<uint8_t>(low.bits + high.bits)}; }
constexpr IsaField sub(IsaField f, uint8_t offset, uint8_t bits) { return {static_cast<uint8_t>(f.low + offset), bits}; }

// The Xenos readings of the CF layouts (Isa companion).
static_assert(cf_exec::kReserved0.low == cf_exec::kAddress.low + cf_exec::kAddress.bits);
constexpr IsaField kExecAddress = join(cf_exec::kAddress, cf_exec::kReserved0);   // 11:0
static_assert(kExecAddress.low == 0 && kExecAddress.bits == 12);
constexpr IsaField kExecPredicateClean = sub(cf_exec::kBoolAddr, 7, 1);           // bit 41
constexpr IsaField kExecUnusedBool = sub(cf_exec::kBoolAddr, 0, 7);               // 40:34
static_assert(kExecPredicateClean.low == 41 && kExecUnusedBool.low == 34);

constexpr IsaField kLoopAddress = {cf_loop::kAddress.low, 13};                      // 12:0
constexpr IsaField kLoopRepeat = sub(cf_loop::kReserved0, 3, 1);                   // bit 13
constexpr IsaField kLoopReservedLow = sub(cf_loop::kReserved0, 4, 2);              // 15:14
constexpr IsaField kLoopBreak = sub(cf_loop::kReserved1, 0, 1);                    // bit 21
constexpr IsaField kLoopReservedMid = sub(cf_loop::kReserved1, 1, 20);             // 41:22
constexpr IsaField kLoopCondition = sub(cf_loop::kReserved1, 21, 1);               // bit 42
static_assert(cf_loop::kReserved0.low == 10 && cf_loop::kReserved0.bits == 6 && cf_loop::kReserved1.low == 21 && cf_loop::kReserved1.bits == 22);
static_assert(kLoopRepeat.low == 13 && kLoopBreak.low == 21 && kLoopCondition.low == 42);

constexpr IsaField kJmpAddress = join(cf_jmp_call::kAddress, cf_jmp_call::kReserved0);   // 12:0
static_assert(kJmpAddress.low == 0 && kJmpAddress.bits == 13 && cf_jmp_call::kForceCall.low == 13);

constexpr bool is_cond_bool_exec(uint8_t op) {
  return op == kCfCondExec || op == kCfCondExecEnd || op == kCfCondExecPredClean || op == kCfCondExecPredCleanEnd;
}

template <typename T, uint64_t N>
constexpr bool contains(const T (&values)[N], uint32_t value) {
  bool found = false;
  for (const T v : values) found |= v == value;
  return found;
}

}  // namespace

bool cf_is_exec(uint8_t op) {
  return (op >= kCfExec && op <= kCfCondPredExecEnd) | (op == kCfCondExecPredClean) | (op == kCfCondExecPredCleanEnd);
}
bool cf_ends_program(uint8_t op) { return op == kCfExecEnd; }

bool encode_cf(const CfInstruction& cf, uint64_t& out) {
  uint64_t bits = 0;
  bool ok = cf.opcode < 16;
  const uint8_t op = cf.opcode;
  if (cf_is_exec(op)) {
    const bool cond_bool = is_cond_bool_exec(op);
    const uint32_t used_serialize_bits = 2u * cf.count;
    ok &= cf.count <= kMaxExecSlots;
    ok &= (cf.serialize >> used_serialize_bits) == 0;   // no serialize bits for slots the exec does not run
    ok &= put48(bits, kExecAddress, cf.address);
    ok &= put48(bits, cf_exec::kCount, cf.count);
    ok &= put48(bits, cf_exec::kYield, cf.yield);
    ok &= put48(bits, cf_exec::kSerialize, cf.serialize);
    ok &= put48(bits, cf_exec::kVc, cf.vc);
    if (cond_bool) {
      ok &= !cf.predicate_clean;
      ok &= put48(bits, cf_exec::kBoolAddr, cf.bool_addr);
    } else {
      ok &= cf.bool_addr == 0;
      ok &= put48(bits, kExecPredicateClean, cf.predicate_clean);
    }
    ok &= put48(bits, cf_exec::kCondition, cf.condition);
    ok &= put48(bits, cf_exec::kAddressMode, cf.address_mode);
  } else if (op == kCfLoopStart || op == kCfLoopEnd) {
    const bool end = op == kCfLoopEnd;
    ok &= end ? !cf.is_repeat : !cf.predicated_break && !cf.condition;
    ok &= put48(bits, kLoopAddress, cf.address);
    ok &= put48(bits, kLoopRepeat, cf.is_repeat);
    ok &= put48(bits, cf_loop::kLoopId, cf.loop_id);
    ok &= put48(bits, kLoopBreak, cf.predicated_break);
    ok &= put48(bits, kLoopCondition, cf.condition);
    ok &= put48(bits, cf_loop::kAddressMode, cf.address_mode);
  } else if (op == kCfCondCall || op == kCfReturn || op == kCfCondJmp) {
    ok &= op == kCfCondJmp || !cf.direction;
    ok &= put48(bits, kJmpAddress, cf.address);
    ok &= put48(bits, cf_jmp_call::kForceCall, cf.force_call);
    ok &= put48(bits, cf_jmp_call::kPredicatedJmp, cf.predicated_jmp);
    ok &= put48(bits, cf_jmp_call::kDirection, cf.direction);
    ok &= put48(bits, cf_jmp_call::kBoolAddr, cf.bool_addr);
    ok &= put48(bits, cf_jmp_call::kCondition, cf.condition);
    ok &= put48(bits, cf_jmp_call::kAddressMode, cf.address_mode);
  } else if (op == kCfAlloc) {
    ok &= put48(bits, cf_alloc::kSize, cf.size);
    ok &= put48(bits, cf_alloc::kNoSerial, cf.no_serial);
    ok &= put48(bits, cf_alloc::kBufferSelect, cf.buffer_select);
    ok &= put48(bits, cf_alloc::kAllocMode, cf.alloc_mode);
  }
  // NOP and MARK_VS_FETCH_DONE carry nothing but the opcode.
  ok &= put48(bits, cf_exec::kOpc, op & 0xFu);
  if (!ok) [[unlikely]] return false;
  out = bits;
  return true;
}

bool decode_cf(uint64_t bits, CfInstruction& out) {
  if (bits >> 48) [[unlikely]] return false;
  CfInstruction cf;
  const uint8_t op = static_cast<uint8_t>(get48(bits, cf_exec::kOpc));
  cf.opcode = op;
  if (cf_is_exec(op)) {
    cf.address = static_cast<uint16_t>(get48(bits, kExecAddress));
    cf.count = static_cast<uint8_t>(get48(bits, cf_exec::kCount));
    cf.yield = get48(bits, cf_exec::kYield) != 0;
    cf.serialize = static_cast<uint16_t>(get48(bits, cf_exec::kSerialize));
    cf.vc = static_cast<uint8_t>(get48(bits, cf_exec::kVc));
    if (is_cond_bool_exec(op)) {
      cf.bool_addr = static_cast<uint8_t>(get48(bits, cf_exec::kBoolAddr));
    } else {
      if (any48(bits, kExecUnusedBool)) [[unlikely]] return false;
      cf.predicate_clean = get48(bits, kExecPredicateClean) != 0;
    }
    cf.condition = get48(bits, cf_exec::kCondition) != 0;
    cf.address_mode = static_cast<uint8_t>(get48(bits, cf_exec::kAddressMode));
    if (cf.count > kMaxExecSlots || (cf.serialize >> (2u * cf.count)) != 0) [[unlikely]] return false;
  } else if (op == kCfLoopStart || op == kCfLoopEnd) {
    if (any48(bits, kLoopReservedLow) || any48(bits, kLoopReservedMid)) [[unlikely]] return false;
    cf.address = static_cast<uint16_t>(get48(bits, kLoopAddress));
    cf.is_repeat = get48(bits, kLoopRepeat) != 0;
    cf.loop_id = static_cast<uint8_t>(get48(bits, cf_loop::kLoopId));
    cf.predicated_break = get48(bits, kLoopBreak) != 0;
    cf.condition = get48(bits, kLoopCondition) != 0;
    cf.address_mode = static_cast<uint8_t>(get48(bits, cf_loop::kAddressMode));
    const bool end = op == kCfLoopEnd;
    if (end ? cf.is_repeat : (cf.predicated_break || cf.condition)) [[unlikely]] return false;
  } else if (op == kCfCondCall || op == kCfReturn || op == kCfCondJmp) {
    if (any48(bits, cf_jmp_call::kReserved1)) [[unlikely]] return false;
    cf.address = static_cast<uint16_t>(get48(bits, kJmpAddress));
    cf.force_call = get48(bits, cf_jmp_call::kForceCall) != 0;
    cf.predicated_jmp = get48(bits, cf_jmp_call::kPredicatedJmp) != 0;
    cf.direction = get48(bits, cf_jmp_call::kDirection) != 0;
    cf.bool_addr = static_cast<uint8_t>(get48(bits, cf_jmp_call::kBoolAddr));
    cf.condition = get48(bits, cf_jmp_call::kCondition) != 0;
    cf.address_mode = static_cast<uint8_t>(get48(bits, cf_jmp_call::kAddressMode));
    if (op != kCfCondJmp && cf.direction) [[unlikely]] return false;
  } else if (op == kCfAlloc) {
    if (any48(bits, cf_alloc::kReserved0)) [[unlikely]] return false;
    cf.size = static_cast<uint8_t>(get48(bits, cf_alloc::kSize));
    cf.no_serial = get48(bits, cf_alloc::kNoSerial) != 0;
    cf.buffer_select = static_cast<uint8_t>(get48(bits, cf_alloc::kBufferSelect));
    cf.alloc_mode = get48(bits, cf_alloc::kAllocMode) != 0;
  } else {
    // NOP, MARK_VS_FETCH_DONE: nothing but the opcode.
    if ((bits & field_mask(cf_exec::kOpc.low)) != 0) [[unlikely]] return false;
  }
  out = cf;
  return true;
}

// --- ALU ---
bool vector_opcode_known(uint8_t op) { return op < 32 && (op != 30); }
bool scalar_opcode_known(uint8_t op) { return op <= kScaSqrtIeee || (op >= kScaMulConst0 && op <= kScaRetainPrev) || op == kScaScalarNone; }
uint8_t vector_sources(uint8_t op) {
  for (const OpcodeName& name : kVecNames) {
    if (name.value == op) return name.sources;
  }
  return 0;
}

namespace {
struct SourceFields {
  IsaField reg, select, abs, sel, swiz, negate;
};
constexpr SourceFields kSources[3] = {
    {alu::kSrc1Reg, alu::kSrc1RegSelect, alu::kSrc1RegAbs, alu::kSrc1Sel, alu::kSrc1Swiz, alu::kSrc1RegNegate},
    {alu::kSrc2Reg, alu::kSrc2RegSelect, alu::kSrc2RegAbs, alu::kSrc2Sel, alu::kSrc2Swiz, alu::kSrc2RegNegate},
    {alu::kSrc3Reg, alu::kSrc3RegSelect, alu::kSrc3RegAbs, alu::kSrc3Sel, alu::kSrc3Swiz, alu::kSrc3RegNegate},
};
// The source byte: register (5:0), relative (6), absolute (7); or a constant index (7:0).
constexpr IsaField source_byte(const SourceFields& s) { return {s.reg.low, 8}; }
static_assert(alu::kSrc1RegSelect.low == alu::kSrc1Reg.low + 6 && alu::kSrc1RegAbs.low == alu::kSrc1Reg.low + 7);
static_assert(alu::kSrc2RegSelect.low == alu::kSrc2Reg.low + 6 && alu::kSrc2RegAbs.low == alu::kSrc2Reg.low + 7);
static_assert(alu::kSrc3RegSelect.low == alu::kSrc3Reg.low + 6 && alu::kSrc3RegAbs.low == alu::kSrc3Reg.low + 7);
}  // namespace

bool encode_alu(const AluInstruction& a, ArrayView<uint32_t> out) {
  if (out.size() < kSlotDwords) [[unlikely]] return false;
  Bits96 b;
  bool ok = vector_opcode_known(a.vector_opcode) && scalar_opcode_known(a.scalar_opcode);
  ok &= a.vector_opcode != kVecVectorNone || a.vector_write_mask == 0;
  ok &= put96(b, alu::kVectorDest, a.vector_dest);
  ok &= put96(b, alu::kVectorDestRel, a.vector_dest_rel);
  ok &= put96(b, alu::kLowPrecision16bFp, a.abs_constants);
  ok &= put96(b, alu::kScalarDest, a.scalar_dest);
  ok &= put96(b, alu::kScalarDestRel, a.scalar_dest_rel);
  ok &= put96(b, alu::kExportData, a.export_data);
  ok &= put96(b, alu::kVectorWriteMask, a.vector_write_mask);
  ok &= put96(b, alu::kScalarWriteMask, a.scalar_write_mask);
  ok &= put96(b, alu::kVectorClamp, a.vector_clamp);
  ok &= put96(b, alu::kScalarClamp, a.scalar_clamp);
  ok &= put96(b, alu::kScalarOpc, a.scalar_opcode);
  ok &= put96(b, alu::kPredSelect, a.pred_select);
  ok &= put96(b, alu::kRelativeAddr, a.relative_addr);
  ok &= put96(b, alu::kConst1RelAbs, a.const1_relative);
  ok &= put96(b, alu::kConst0RelAbs, a.const0_relative);
  ok &= put96(b, alu::kVectorOpc, a.vector_opcode);
  for (uint32_t i = 0; i < 3; ++i) {
    const AluSource& s = a.src[i];
    const SourceFields& f = kSources[i];
    if (s.is_register) {
      ok &= s.index < kRegisters;
      ok &= put96(b, source_byte(f), static_cast<uint32_t>(s.index & 0x3Fu) | uint32_t{s.relative} << 6 | uint32_t{s.absolute} << 7);
    } else {
      ok &= !s.relative && !s.absolute;
      ok &= put96(b, source_byte(f), s.index);
    }
    ok &= put96(b, f.sel, s.is_register);
    ok &= put96(b, f.swiz, s.swizzle);
    ok &= put96(b, f.negate, s.negate);
  }
  if (!ok) [[unlikely]] return false;
  store96(b, out);
  return true;
}

bool decode_alu(ArrayView<const uint32_t> words, AluInstruction& out) {
  if (words.size() < kSlotDwords) [[unlikely]] return false;
  const Bits96 b = load96(words);
  AluInstruction a;
  a.vector_opcode = static_cast<uint8_t>(get96(b, alu::kVectorOpc));
  a.scalar_opcode = static_cast<uint8_t>(get96(b, alu::kScalarOpc));
  a.vector_dest = static_cast<uint8_t>(get96(b, alu::kVectorDest));
  a.vector_dest_rel = get96(b, alu::kVectorDestRel) != 0;
  a.abs_constants = get96(b, alu::kLowPrecision16bFp) != 0;
  a.scalar_dest = static_cast<uint8_t>(get96(b, alu::kScalarDest));
  a.scalar_dest_rel = get96(b, alu::kScalarDestRel) != 0;
  a.export_data = get96(b, alu::kExportData) != 0;
  a.vector_write_mask = static_cast<uint8_t>(get96(b, alu::kVectorWriteMask));
  a.scalar_write_mask = static_cast<uint8_t>(get96(b, alu::kScalarWriteMask));
  a.vector_clamp = get96(b, alu::kVectorClamp) != 0;
  a.scalar_clamp = get96(b, alu::kScalarClamp) != 0;
  a.pred_select = static_cast<uint8_t>(get96(b, alu::kPredSelect));
  a.relative_addr = get96(b, alu::kRelativeAddr) != 0;
  a.const1_relative = get96(b, alu::kConst1RelAbs) != 0;
  a.const0_relative = get96(b, alu::kConst0RelAbs) != 0;
  for (uint32_t i = 0; i < 3; ++i) {
    const SourceFields& f = kSources[i];
    AluSource& s = a.src[i];
    const uint32_t byte = get96(b, source_byte(f));
    s.is_register = get96(b, f.sel) != 0;
    s.index = static_cast<uint8_t>(s.is_register ? byte & 0x3Fu : byte);
    s.relative = s.is_register && (byte & 0x40u) != 0;
    s.absolute = s.is_register && (byte & 0x80u) != 0;
    s.swizzle = static_cast<uint8_t>(get96(b, f.swiz));
    s.negate = get96(b, f.negate) != 0;
  }
  if (!vector_opcode_known(a.vector_opcode) || !scalar_opcode_known(a.scalar_opcode)) [[unlikely]] return false;
  if (a.vector_opcode == kVecVectorNone && a.vector_write_mask != 0) [[unlikely]] return false;
  out = a;
  return true;
}

// --- Fetches ---
bool fetch_opcode_known(uint8_t op) {
  bool known = false;
  for (const OpcodeName& name : kFetchNames) known |= name.value == op;
  return known && op != kFetchTexReserved4;
}
bool surface_format_known(uint32_t format) { return contains(reg::e::a2xx_sq_surfaceformat::kValues, format); }

bool encode_texture_fetch(const TextureFetch& f, ArrayView<uint32_t> out) {
  if (out.size() < kSlotDwords) [[unlikely]] return false;
  Bits96 b;
  bool ok = fetch_opcode_known(f.opcode) && f.opcode != kFetchVtxFetch;
  ok &= contains(kAnisoFilterValues, f.aniso_filter) && contains(kArbitraryFilterValues, f.arbitrary_filter);
  ok &= put96(b, tex_fetch::kOpc, f.opcode);
  ok &= put96(b, tex_fetch::kSrcReg, f.src_reg);
  ok &= put96(b, tex_fetch::kSrcRegAm, f.src_relative);
  ok &= put96(b, tex_fetch::kDstReg, f.dst_reg);
  ok &= put96(b, tex_fetch::kDstRegAm, f.dst_relative);
  ok &= put96(b, tex_fetch::kFetchValidOnly, f.fetch_valid_only);
  ok &= put96(b, tex_fetch::kConstIdx, f.const_index);
  ok &= put96(b, tex_fetch::kTxCoordDenorm, f.unnormalized);
  ok &= put96(b, tex_fetch::kSrcSwiz, f.src_swizzle);
  ok &= put96(b, tex_fetch::kDstSwiz, f.dst_swizzle);
  ok &= put96(b, tex_fetch::kMagFilter, f.mag_filter);
  ok &= put96(b, tex_fetch::kMinFilter, f.min_filter);
  ok &= put96(b, tex_fetch::kMipFilter, f.mip_filter);
  ok &= put96(b, tex_fetch::kAnisoFilter, f.aniso_filter);
  ok &= put96(b, tex_fetch::kArbitraryFilter, f.arbitrary_filter);
  ok &= put96(b, tex_fetch::kVolMagFilter, f.vol_mag_filter);
  ok &= put96(b, tex_fetch::kVolMinFilter, f.vol_min_filter);
  ok &= put96(b, tex_fetch::kUseCompLod, f.use_comp_lod);
  ok &= put96(b, tex_fetch::kUseRegLod, f.use_reg_lod);
  ok &= put96(b, tex_fetch::kPredSelect, f.predicated);
  ok &= put96(b, tex_fetch::kUseRegGradients, f.use_reg_gradients);
  ok &= put96(b, tex_fetch::kSampleLocation, f.sample_location);
  ok &= put96(b, tex_fetch::kLodBias, f.lod_bias);
  ok &= put96(b, tex_fetch::kDimension, f.dimension);
  ok &= put96(b, tex_fetch::kOffsetX, f.offset_x);
  ok &= put96(b, tex_fetch::kOffsetY, f.offset_y);
  ok &= put96(b, tex_fetch::kOffsetZ, f.offset_z);
  ok &= put96(b, tex_fetch::kPredCondition, f.pred_condition);
  if (!ok) [[unlikely]] return false;
  store96(b, out);
  return true;
}

bool decode_texture_fetch(ArrayView<const uint32_t> words, TextureFetch& out) {
  if (words.size() < kSlotDwords) [[unlikely]] return false;
  const Bits96 b = load96(words);
  TextureFetch f;
  f.opcode = static_cast<uint8_t>(get96(b, tex_fetch::kOpc));
  f.src_reg = static_cast<uint8_t>(get96(b, tex_fetch::kSrcReg));
  f.src_relative = get96(b, tex_fetch::kSrcRegAm) != 0;
  f.dst_reg = static_cast<uint8_t>(get96(b, tex_fetch::kDstReg));
  f.dst_relative = get96(b, tex_fetch::kDstRegAm) != 0;
  f.fetch_valid_only = get96(b, tex_fetch::kFetchValidOnly) != 0;
  f.const_index = static_cast<uint8_t>(get96(b, tex_fetch::kConstIdx));
  f.unnormalized = get96(b, tex_fetch::kTxCoordDenorm) != 0;
  f.src_swizzle = static_cast<uint8_t>(get96(b, tex_fetch::kSrcSwiz));
  f.dst_swizzle = static_cast<uint16_t>(get96(b, tex_fetch::kDstSwiz));
  f.mag_filter = static_cast<uint8_t>(get96(b, tex_fetch::kMagFilter));
  f.min_filter = static_cast<uint8_t>(get96(b, tex_fetch::kMinFilter));
  f.mip_filter = static_cast<uint8_t>(get96(b, tex_fetch::kMipFilter));
  f.aniso_filter = static_cast<uint8_t>(get96(b, tex_fetch::kAnisoFilter));
  f.arbitrary_filter = static_cast<uint8_t>(get96(b, tex_fetch::kArbitraryFilter));
  f.vol_mag_filter = static_cast<uint8_t>(get96(b, tex_fetch::kVolMagFilter));
  f.vol_min_filter = static_cast<uint8_t>(get96(b, tex_fetch::kVolMinFilter));
  f.use_comp_lod = get96(b, tex_fetch::kUseCompLod) != 0;
  f.use_reg_lod = static_cast<uint8_t>(get96(b, tex_fetch::kUseRegLod));
  f.predicated = get96(b, tex_fetch::kPredSelect) != 0;
  f.use_reg_gradients = get96(b, tex_fetch::kUseRegGradients) != 0;
  f.sample_location = static_cast<uint8_t>(get96(b, tex_fetch::kSampleLocation));
  f.lod_bias = static_cast<uint8_t>(get96(b, tex_fetch::kLodBias));
  f.dimension = static_cast<uint8_t>(get96(b, tex_fetch::kDimension));
  f.offset_x = static_cast<uint8_t>(get96(b, tex_fetch::kOffsetX));
  f.offset_y = static_cast<uint8_t>(get96(b, tex_fetch::kOffsetY));
  f.offset_z = static_cast<uint8_t>(get96(b, tex_fetch::kOffsetZ));
  f.pred_condition = get96(b, tex_fetch::kPredCondition) != 0;
  if (!fetch_opcode_known(f.opcode) || f.opcode == kFetchVtxFetch) [[unlikely]] return false;
  if (get96(b, tex_fetch::kUnused) != 0) [[unlikely]] return false;
  if (!contains(kAnisoFilterValues, f.aniso_filter) || !contains(kArbitraryFilterValues, f.arbitrary_filter)) [[unlikely]] return false;
  out = f;
  return true;
}

bool encode_vertex_fetch(const VertexFetch& f, ArrayView<uint32_t> out) {
  if (out.size() < kSlotDwords) [[unlikely]] return false;
  Bits96 b;
  bool ok = f.const_index_sel <= 2 && surface_format_known(f.format) && f.exp_adjust >= -32 && f.exp_adjust <= 31;
  ok &= put96(b, vtx_fetch::kOpc, kFetchVtxFetch);
  ok &= put96(b, vtx_fetch::kSrcReg, f.src_reg);
  ok &= put96(b, vtx_fetch::kSrcRegAm, f.src_relative);
  ok &= put96(b, vtx_fetch::kDstReg, f.dst_reg);
  ok &= put96(b, vtx_fetch::kDstRegAm, f.dst_relative);
  ok &= put96(b, vtx_fetch::kMustBeOne, 1);
  ok &= put96(b, vtx_fetch::kConstIndex, f.const_index);
  ok &= put96(b, vtx_fetch::kConstIndexSel, f.const_index_sel);
  ok &= put96(b, vtx_fetch::kReserved0, f.prefetch_count);
  ok &= put96(b, vtx_fetch::kSrcSwiz, f.src_swizzle);
  ok &= put96(b, vtx_fetch::kDstSwiz, f.dst_swizzle);
  ok &= put96(b, vtx_fetch::kFormatCompAll, f.is_signed);
  ok &= put96(b, vtx_fetch::kNumFormatAll, f.integer);
  ok &= put96(b, vtx_fetch::kSignedRfModeAll, f.signed_rf_mode);
  ok &= put96(b, vtx_fetch::kReserved1, f.round_index);
  ok &= put96(b, vtx_fetch::kFormat, f.format);
  ok &= put96(b, vtx_fetch::kExpAdjustAll, static_cast<uint32_t>(f.exp_adjust) & 0x3Fu);
  ok &= put96(b, vtx_fetch::kReserved3, f.mini_fetch);
  ok &= put96(b, vtx_fetch::kPredSelect, f.predicated);
  ok &= put96(b, vtx_fetch::kStride, f.stride);
  ok &= put96(b, vtx_fetch::kOffset, f.offset);
  ok &= put96(b, vtx_fetch::kPredCondition, f.pred_condition);
  if (!ok) [[unlikely]] return false;
  store96(b, out);
  return true;
}

bool decode_vertex_fetch(ArrayView<const uint32_t> words, VertexFetch& out) {
  if (words.size() < kSlotDwords) [[unlikely]] return false;
  const Bits96 b = load96(words);
  if (get96(b, vtx_fetch::kOpc) != kFetchVtxFetch || get96(b, vtx_fetch::kMustBeOne) != 1) [[unlikely]] return false;
  if (get96(b, vtx_fetch::kReserved2) != 0 || get96(b, vtx_fetch::kReserved4) != 0) [[unlikely]] return false;
  VertexFetch f;
  f.src_reg = static_cast<uint8_t>(get96(b, vtx_fetch::kSrcReg));
  f.src_relative = get96(b, vtx_fetch::kSrcRegAm) != 0;
  f.dst_reg = static_cast<uint8_t>(get96(b, vtx_fetch::kDstReg));
  f.dst_relative = get96(b, vtx_fetch::kDstRegAm) != 0;
  f.const_index = static_cast<uint8_t>(get96(b, vtx_fetch::kConstIndex));
  f.const_index_sel = static_cast<uint8_t>(get96(b, vtx_fetch::kConstIndexSel));
  f.prefetch_count = static_cast<uint8_t>(get96(b, vtx_fetch::kReserved0));
  f.src_swizzle = static_cast<uint8_t>(get96(b, vtx_fetch::kSrcSwiz));
  f.dst_swizzle = static_cast<uint16_t>(get96(b, vtx_fetch::kDstSwiz));
  f.is_signed = get96(b, vtx_fetch::kFormatCompAll) != 0;
  f.integer = get96(b, vtx_fetch::kNumFormatAll) != 0;
  f.signed_rf_mode = get96(b, vtx_fetch::kSignedRfModeAll) != 0;
  f.round_index = get96(b, vtx_fetch::kReserved1) != 0;
  f.format = static_cast<uint8_t>(get96(b, vtx_fetch::kFormat));
  // exp_adjust is a signed 6-bit field: sign-extend without a branch.
  const uint32_t exp = get96(b, vtx_fetch::kExpAdjustAll);
  f.exp_adjust = static_cast<int8_t>(static_cast<int32_t>(exp ^ 0x20u) - 0x20);
  f.mini_fetch = get96(b, vtx_fetch::kReserved3) != 0;
  f.predicated = get96(b, vtx_fetch::kPredSelect) != 0;
  f.stride = static_cast<uint8_t>(get96(b, vtx_fetch::kStride));
  f.offset = get96(b, vtx_fetch::kOffset);
  f.pred_condition = get96(b, vtx_fetch::kPredCondition) != 0;
  if (f.const_index_sel > 2 || !surface_format_known(f.format)) [[unlikely]] return false;
  out = f;
  return true;
}

// --- Programs ---
const char* program_error_name(ProgramError error) {
  switch (error) {
    case ProgramError::None: return "none";
    case ProgramError::Truncated: return "truncated";
    case ProgramError::TooLarge: return "too large";
    case ProgramError::BadCf: return "bad CF instruction";
    case ProgramError::BadExecAddress: return "bad exec address";
    case ProgramError::BadTarget: return "bad jump target";
    case ProgramError::NoEnd: return "no EXEC_END";
    case ProgramError::SlotConflict: return "slot kind conflict";
    case ProgramError::UnusedSlot: return "unused slot";
    case ProgramError::BadAlu: return "bad ALU instruction";
    case ProgramError::BadFetch: return "bad fetch instruction";
    case ProgramError::BadArgument: return "bad argument";
    case ProgramError::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

namespace {

// CF instruction `index` of the program: 2k in the low 48 bits of slot k, 2k + 1 in the high 48 bits.
uint64_t cf_bits(ArrayView<const uint32_t> words, uint32_t index) {
  const uint32_t slot = index / 2;
  const uint32_t w0 = words[slot * 3], w1 = words[slot * 3 + 1], w2 = words[slot * 3 + 2];
  if ((index & 1u) == 0) return uint64_t{w0} | uint64_t{w1 & 0xFFFFu} << 32;
  return uint64_t{w1 >> 16} | uint64_t{w2} << 16;
}
void put_cf_pair(uint64_t low, uint64_t high, ArrayView<uint32_t> slot) {
  slot[0] = static_cast<uint32_t>(low);
  slot[1] = static_cast<uint32_t>(low >> 32) | static_cast<uint32_t>(high << 16);
  slot[2] = static_cast<uint32_t>(high >> 16);
}

// Slot kinds while decoding: 0 not run yet, else SlotKind + 1.
constexpr uint8_t kUnseen = 0;

}  // namespace

ProgramError decode_program(ArrayView<const uint32_t> words, Program& out) {
  out.cf.clear();
  out.slots.clear();
  out.cf_slots = 0;
  if (words.empty() || words.size() % kSlotDwords != 0) [[unlikely]] return ProgramError::Truncated;
  if (words.size() / kSlotDwords > kMaxProgramSlots) [[unlikely]] return ProgramError::TooLarge;
  const uint32_t total = static_cast<uint32_t>(words.size() / kSlotDwords);

  // The CF program: pairs until the first slot an exec runs (or the end).
  uint32_t limit = total;
  uint32_t slot = 0;
  bool has_end = false;
  ProgramError error = ProgramError::None;
  while (slot < limit) {
    for (uint32_t half = 0; half < 2; ++half) {
      CfInstruction cf;
      if (!decode_cf(cf_bits(words, slot * 2 + half), cf)) [[unlikely]] {
        error = ProgramError::BadCf;
        break;
      }
      if (cf_is_exec(cf.opcode) && cf.count > 0) {
        // The exec's slots must lie after the slot holding it and inside the program.
        if (cf.address <= slot || uint32_t{cf.address} + cf.count > total) [[unlikely]] {
          error = ProgramError::BadExecAddress;
          break;
        }
        limit = cf.address < limit ? cf.address : limit;
      } else if (cf_is_exec(cf.opcode) && cf.address > total) [[unlikely]] {
        error = ProgramError::BadExecAddress;
        break;
      }
      has_end |= cf_ends_program(cf.opcode);
      if (!out.cf.push_back(cf)) [[unlikely]] {
        error = ProgramError::OutOfMemory;
        break;
      }
    }
    if (error != ProgramError::None) [[unlikely]] break;
    ++slot;
  }
  if (error == ProgramError::None && !has_end) [[unlikely]] error = ProgramError::NoEnd;
  const uint32_t cf_slots = slot;
  const uint32_t cf_count = cf_slots * 2;
  const uint32_t instructions = total - cf_slots;

  // Every exec's slots: their kinds (bit 0 of each slot's serialize pair), with no slot given two kinds; then every slot must be run.
  List<uint8_t> kinds(out.allocator);
  if (error == ProgramError::None && !kinds.resize(instructions)) [[unlikely]] error = ProgramError::OutOfMemory;
  for (uint32_t i = 0; error == ProgramError::None && i < out.cf.count(); ++i) {
    const CfInstruction& cf = out.cf[i];
    const bool targets_cf = cf.opcode == kCfLoopStart || cf.opcode == kCfLoopEnd || cf.opcode == kCfCondCall || cf.opcode == kCfCondJmp;
    if (targets_cf && cf.address >= cf_count) [[unlikely]] {
      error = ProgramError::BadTarget;
      break;
    }
    if (!cf_is_exec(cf.opcode)) continue;
    for (uint32_t k = 0; k < cf.count; ++k) {
      const uint32_t index = cf.address + k - cf_slots;   // address >= cf_slots: the walk stopped at the lowest address
      const uint8_t kind = static_cast<uint8_t>(((cf.serialize >> (2 * k)) & 1u) ? 2 : 1);   // fetch (vertex or texture: from its opcode) or ALU
      if (kinds[index] != kUnseen && kinds[index] != kind) [[unlikely]] {
        error = ProgramError::SlotConflict;
        break;
      }
      kinds[index] = kind;
    }
  }
  for (uint32_t i = 0; error == ProgramError::None && i < instructions; ++i) {
    if (kinds[i] == kUnseen) [[unlikely]] {
      error = ProgramError::UnusedSlot;
      break;
    }
    const ArrayView<const uint32_t> w = words.subview((cf_slots + i) * kSlotDwords, kSlotDwords);
    Instruction instruction;
    if (kinds[i] == 1) {
      instruction.kind = SlotKind::Alu;
      if (!decode_alu(w, instruction.alu)) [[unlikely]] error = ProgramError::BadAlu;
    } else if ((w[0] & 0x1Fu) == kFetchVtxFetch) {
      instruction.kind = SlotKind::VertexFetch;
      if (!decode_vertex_fetch(w, instruction.vertex)) [[unlikely]] error = ProgramError::BadFetch;
    } else {
      instruction.kind = SlotKind::TextureFetch;
      if (!decode_texture_fetch(w, instruction.texture)) [[unlikely]] error = ProgramError::BadFetch;
    }
    if (error == ProgramError::None && !out.slots.push_back(instruction)) [[unlikely]] error = ProgramError::OutOfMemory;
  }
  if (error != ProgramError::None) [[unlikely]] {
    out.cf.clear();
    out.slots.clear();
    return error;
  }
  out.cf_slots = cf_slots;
  return ProgramError::None;
}

ProgramError encode_program(const Program& program, List<uint32_t>& words) {
  words.clear();
  const uint64_t cf_count = program.cf.count();
  const uint64_t cf_slots = (cf_count + 1) / 2;
  if (cf_slots != program.cf_slots || cf_count == 0) [[unlikely]] return ProgramError::BadArgument;
  if (cf_slots + program.slots.count() > kMaxProgramSlots) [[unlikely]] return ProgramError::TooLarge;
  if (!words.resize((cf_slots + program.slots.count()) * kSlotDwords)) [[unlikely]] return ProgramError::OutOfMemory;
  ArrayView<uint32_t> out = words.view();
  ProgramError error = ProgramError::None;
  for (uint64_t k = 0; k < cf_slots && error == ProgramError::None; ++k) {
    uint64_t low = 0, high = 0;
    const CfInstruction nop;
    if (!encode_cf(program.cf[2 * k], low) || !encode_cf(2 * k + 1 < cf_count ? program.cf[2 * k + 1] : nop, high)) [[unlikely]] {
      error = ProgramError::BadCf;
      break;
    }
    put_cf_pair(low, high, out.subview(k * kSlotDwords, kSlotDwords));
  }
  for (uint64_t i = 0; i < program.slots.count() && error == ProgramError::None; ++i) {
    const Instruction& instruction = program.slots[i];
    const ArrayView<uint32_t> w = out.subview((cf_slots + i) * kSlotDwords, kSlotDwords);
    switch (instruction.kind) {
      case SlotKind::Alu:
        if (!encode_alu(instruction.alu, w)) [[unlikely]] error = ProgramError::BadAlu;
        break;
      case SlotKind::VertexFetch:
        if (!encode_vertex_fetch(instruction.vertex, w)) [[unlikely]] error = ProgramError::BadFetch;
        break;
      case SlotKind::TextureFetch:
        if (!encode_texture_fetch(instruction.texture, w)) [[unlikely]] error = ProgramError::BadFetch;
        break;
    }
  }
  if (error != ProgramError::None) [[unlikely]] words.clear();
  return error;
}

// --- The builder ---
ProgramBuilder::ProgramBuilder(allocators::IAllocator& allocator, uint32_t max_slots)
    : allocator_(allocator), entries_(allocator), max_slots_(max_slots < kMaxProgramSlots ? max_slots : kMaxProgramSlots) {}

void ProgramBuilder::alloc(uint8_t buffer_select, uint8_t size) {
  if (error_ != ProgramError::None) [[unlikely]] return;
  if (buffer_select > kBufferSqMemory || buffer_select == kBufferSqNoAlloc || size > 15) [[unlikely]] {
    fail(ProgramError::BadArgument);
    return;
  }
  Entry entry;
  entry.is_alloc = true;
  entry.buffer_select = buffer_select;
  entry.size = size;
  if (!entries_.push_back(entry)) [[unlikely]] fail(ProgramError::OutOfMemory);
}

uint32_t ProgramBuilder::add(const Instruction& instruction) {
  if (error_ != ProgramError::None) [[unlikely]] return UINT32_MAX;
  // Check the instruction now, so that the failure names the call.
  uint32_t scratch[kSlotDwords] = {};
  const ArrayView<uint32_t> w(scratch, kSlotDwords);
  const bool ok = instruction.kind == SlotKind::Alu           ? encode_alu(instruction.alu, w)
                  : instruction.kind == SlotKind::VertexFetch ? encode_vertex_fetch(instruction.vertex, w)
                                                              : encode_texture_fetch(instruction.texture, w);
  if (!ok) [[unlikely]] {
    fail(instruction.kind == SlotKind::Alu ? ProgramError::BadAlu : ProgramError::BadFetch);
    return UINT32_MAX;
  }
  if (slot_count_ >= max_slots_) [[unlikely]] {
    fail(ProgramError::TooLarge);
    return UINT32_MAX;
  }
  Entry entry;
  entry.instruction = instruction;
  if (!entries_.push_back(entry)) [[unlikely]] {
    fail(ProgramError::OutOfMemory);
    return UINT32_MAX;
  }
  return slot_count_++;
}

uint32_t ProgramBuilder::alu(const AluInstruction& alu) {
  Instruction instruction;
  instruction.kind = SlotKind::Alu;
  instruction.alu = alu;
  return add(instruction);
}

uint32_t ProgramBuilder::texture_fetch(const TextureFetch& fetch) {
  Instruction instruction;
  instruction.kind = SlotKind::TextureFetch;
  instruction.texture = fetch;
  return add(instruction);
}

uint32_t ProgramBuilder::vertex_fetch(const VertexFetch& fetch) {
  Instruction instruction;
  instruction.kind = SlotKind::VertexFetch;
  instruction.vertex = fetch;
  // Mesa's values for the prefetch count and the mini-fetch bit (11, Shader instruction set).
  instruction.vertex.prefetch_count = seen_vertex_fetch_ ? 2 : 3;
  instruction.vertex.mini_fetch = seen_vertex_fetch_;
  const uint32_t ordinal = add(instruction);
  seen_vertex_fetch_ |= ordinal != UINT32_MAX;
  return ordinal;
}

ProgramError ProgramBuilder::finish(List<uint32_t>& words, ProgramInfo* info) {
  words.clear();
  if (error_ != ProgramError::None) [[unlikely]] return error_;
  if (slot_count_ == 0 || entries_.view().back().is_alloc) [[unlikely]] return ProgramError::BadArgument;

  Program program(allocator_);
  // The CF list with exec addresses relative to the first instruction slot; fixed once the CF length is known.
  int32_t current_exec = -1;     // index in program.cf
  SlotKind current_kind = SlotKind::Alu;
  bool after_alloc = false;
  int32_t highest = -1;
  uint32_t execs = 0;
  for (const Entry& entry : entries_) {
    if (entry.is_alloc) {
      CfInstruction cf;
      cf.opcode = kCfAlloc;
      cf.buffer_select = entry.buffer_select;
      cf.size = entry.size;
      if (!program.cf.push_back(cf)) [[unlikely]] return ProgramError::OutOfMemory;
      after_alloc = true;
      continue;
    }
    const SlotKind kind = entry.instruction.kind;
    const bool changed = current_exec >= 0 && kind != current_kind;
    const bool full = current_exec >= 0 && program.cf[static_cast<uint32_t>(current_exec)].count == kMaxExecSlots;
    if (current_exec < 0 || changed || full || after_alloc) {
      CfInstruction cf;
      cf.opcode = kCfExec;
      cf.address = static_cast<uint16_t>(program.slots.count());
      // Wait for the earlier results on the first slot after a change of kind (Mesa).
      cf.serialize = changed ? 2u : 0u;
      if (!program.cf.push_back(cf)) [[unlikely]] return ProgramError::OutOfMemory;
      current_exec = static_cast<int32_t>(program.cf.count() - 1);
      ++execs;
    }
    CfInstruction& exec = program.cf[static_cast<uint32_t>(current_exec)];
    exec.serialize |= static_cast<uint16_t>((kind != SlotKind::Alu ? 1u : 0u) << (2 * exec.count));
    ++exec.count;
    current_kind = kind;
    after_alloc = false;
    const int32_t used = highest_register(entry.instruction);
    highest = used > highest ? used : highest;
    if (!program.slots.push_back(entry.instruction)) [[unlikely]] return ProgramError::OutOfMemory;
  }
  program.cf[static_cast<uint32_t>(current_exec)].opcode = kCfExecEnd;
  if (program.cf.count() % 2 != 0) {
    if (!program.cf.push_back(CfInstruction())) [[unlikely]] return ProgramError::OutOfMemory;   // the padding NOP
  }
  program.cf_slots = static_cast<uint32_t>(program.cf.count() / 2);
  if (uint64_t{program.cf_slots} + program.slots.count() > max_slots_) [[unlikely]] return ProgramError::TooLarge;
  for (CfInstruction& cf : program.cf) {
    if (cf_is_exec(cf.opcode)) cf.address = static_cast<uint16_t>(cf.address + program.cf_slots);
  }
  const ProgramError error = encode_program(program, words);
  if (error != ProgramError::None) [[unlikely]] return error;
  if (info) {
    info->cf_slots = program.cf_slots;
    info->slots = static_cast<uint32_t>(program.slots.count());
    info->execs = execs;
    info->highest_register = highest;
  }
  return ProgramError::None;
}

int32_t highest_register(const Instruction& instruction) {
  int32_t highest = -1;
  const auto use = [&highest](uint32_t reg) { highest = static_cast<int32_t>(reg) > highest ? static_cast<int32_t>(reg) : highest; };
  switch (instruction.kind) {
    case SlotKind::Alu: {
      const AluInstruction& a = instruction.alu;
      if (!a.export_data && a.vector_write_mask != 0) use(a.vector_dest);
      if (!a.export_data && a.scalar_write_mask != 0) use(a.scalar_dest);
      const uint32_t vector_reads = vector_sources(a.vector_opcode);
      for (uint32_t i = 0; i < 3; ++i) {
        const bool read = i < vector_reads || (i == 2 && a.scalar_opcode != kScaScalarNone);
        if (read && a.src[i].is_register) use(a.src[i].index);
      }
      // The *_CONST_* scalar ops read a register whose number comes from the opcode's bit 0, src3_sel and src3_swiz bits 5:2 (Isa companion).
      if (a.scalar_opcode >= kScaMulConst0 && a.scalar_opcode <= kScaSubConst1) {
        use((a.scalar_opcode & 1u) | uint32_t{a.src[2].is_register} << 1 | ((a.src[2].swizzle >> 2) & 0xFu) << 2);
      }
      break;
    }
    case SlotKind::VertexFetch:
      use(instruction.vertex.src_reg);
      if (instruction.vertex.dst_swizzle != kDstSwizzleAllMasked) use(instruction.vertex.dst_reg);
      break;
    case SlotKind::TextureFetch:
      use(instruction.texture.src_reg);
      if (instruction.texture.dst_swizzle != kDstSwizzleAllMasked) use(instruction.texture.dst_reg);
      break;
  }
  return highest;
}

bool patch_vertex_fetch(ArrayView<uint32_t> program, uint32_t slot, const VertexFetchFormat& format) {
  ArrayView<uint32_t> w;
  if (!program.try_subview(uint64_t{slot} * kSlotDwords, kSlotDwords, &w)) [[unlikely]] return false;
  VertexFetch fetch;
  if (!decode_vertex_fetch(w, fetch)) [[unlikely]] return false;
  fetch.format = format.format;
  fetch.is_signed = format.is_signed;
  fetch.integer = format.integer;
  fetch.exp_adjust = format.exp_adjust;
  fetch.dst_swizzle = format.dst_swizzle;
  fetch.stride = format.stride;
  fetch.offset = format.offset;
  fetch.const_index = format.const_index;
  fetch.const_index_sel = format.const_index_sel;
  uint32_t scratch[kSlotDwords] = {};
  const ArrayView<uint32_t> encoded(scratch, kSlotDwords);
  if (!encode_vertex_fetch(fetch, encoded)) [[unlikely]] return false;
  return w.copy_from(ArrayView<const uint32_t>(scratch, kSlotDwords));
}

}  // namespace hardware::adreno_a2xx::isa
