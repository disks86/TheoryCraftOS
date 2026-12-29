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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklOa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kMaxLriRegisters = 126;
constexpr uint32_t kRenderBase = 0x2000;

bool same_text(const char* a, const char* b) {
  if (!a || !b) [[unlikely]] return false;
  while (*a != 0 && *a == *b) ++a, ++b;
  return *a == *b;
}

uint64_t var_of(const OaVariables& vars, oa::CondOp op) {
  switch (op) {
    case oa::CondOp::SliceMask: return vars.get(oa::Var::SliceMask);
    case oa::CondOp::SubsliceMask: return vars.get(oa::Var::SubsliceMask);
    case oa::CondOp::SkuRevisionId: return vars.get(oa::Var::SkuRevisionId);
    default: return 0;
  }
}

}  // namespace

uint32_t oa_report_bytes(OaFormat format) {
  switch (format) {
    case OaFormat::A12: return 64;
    case OaFormat::A12B8C8: return 128;
    case OaFormat::A32u40A4u32B8C8: return 256;
    case OaFormat::C4B8: return 64;
  }
  return 0;
}

bool oa_platform(const IntelSklIdentity& id, oa::Platform* out) {
  if (!out) [[unlikely]] return false;
  const GtSize gt = id.gt;
  if (id.broxton()) return *out = oa::Platform::Bxt, true;
  if (id.gemini_lake()) return *out = oa::Platform::Glk, true;
  if (id.skylake()) {
    if (gt == GtSize::Gt2) return *out = oa::Platform::SklGt2, true;
    if (gt == GtSize::Gt3) return *out = oa::Platform::SklGt3, true;
    if (gt == GtSize::Gt4) return *out = oa::Platform::SklGt4, true;
    return false;
  }
  if (id.kaby_lake()) {
    if (gt == GtSize::Gt2) return *out = oa::Platform::KblGt2, true;
    if (gt == GtSize::Gt3) return *out = oa::Platform::KblGt3, true;
    return false;
  }
  if (id.coffee_or_comet()) {
    if (gt == GtSize::Gt2) return *out = oa::Platform::CflGt2, true;
    if (gt == GtSize::Gt3) return *out = oa::Platform::CflGt3, true;
    return false;
  }
  return false;
}

const oa::MetricSet* oa_find_set(oa::Platform platform, const char* symbol) {
  for (const oa::MetricSet& set : oa::kMetricSets)
    if (set.platform == platform && same_text(set.symbol, symbol)) return &set;
  return nullptr;
}

const oa::MetricSet* oa_find_set_by_guid(const char* guid) {
  for (const oa::MetricSet& set : oa::kMetricSets)
    if (same_text(set.guid, guid)) return &set;
  return nullptr;
}

OaVariables oa_variables(const IntelSklIdentity& identity, const IntelSklTopology& topology, uint64_t timestamp_hz, uint64_t min_hz,
                         uint64_t max_hz) {
  OaVariables v;
  uint64_t subslices = 0;
  for (uint32_t s = 0; s < kMaxSlices; ++s)
    subslices |= (topology.slice_mask >> s & 1) ? uint64_t{topology.subslice_mask} << (s * kMaxSubslices) : 0;
  v.set(oa::Var::GpuTimestampFrequency, timestamp_hz);
  v.set(oa::Var::GpuMinFrequency, min_hz);
  v.set(oa::Var::GpuMaxFrequency, max_hz);
  v.set(oa::Var::EuCoresTotalCount, topology.eu_total);
  v.set(oa::Var::EuSlicesTotalCount, topology.slice_count);
  v.set(oa::Var::EuSubslicesTotalCount, topology.subslice_total);
  v.set(oa::Var::EuThreadsCount, features_of(identity).threads_per_eu);
  v.set(oa::Var::SliceMask, topology.slice_mask);
  v.set(oa::Var::SubsliceMask, subslices);
  v.set(oa::Var::SkuRevisionId, identity.revision);
  return v;
}

bool oa_row_applies(const oa::ConfigRow& row, const OaVariables& vars, bool* holds) {
  if (!holds) [[unlikely]] return false;
  if (row.condition_count == 0) return *holds = true, true;
  if (uint32_t{row.condition_first} + row.condition_count > oa::kConditionCount) [[unlikely]] return false;
  uint64_t stack[8];
  uint32_t depth = 0;
  for (uint32_t i = 0; i < row.condition_count; ++i) {
    const oa::CondToken& t = oa::kConditions[row.condition_first + i];
    switch (t.op) {
      case oa::CondOp::Number:
      case oa::CondOp::SliceMask:
      case oa::CondOp::SubsliceMask:
      case oa::CondOp::SkuRevisionId:
        if (depth == 8) [[unlikely]] return false;
        stack[depth++] = t.op == oa::CondOp::Number ? t.value : var_of(vars, t.op);
        break;
      default: {
        if (depth < 2) [[unlikely]] return false;
        const uint64_t b = stack[--depth];
        const uint64_t a = stack[depth - 1];
        uint64_t r = 0;
        if (t.op == oa::CondOp::BitAnd) r = (a & b) != 0;
        else if (t.op == oa::CondOp::Ugte) r = a >= b;
        else if (t.op == oa::CondOp::Ult) r = a < b;
        else r = (a != 0) & (b != 0);   // LogicalAnd
        stack[depth - 1] = r;
      }
    }
  }
  if (depth != 1) [[unlikely]] return false;
  *holds = stack[0] != 0;
  return true;
}

bool oa_set_writes(const oa::MetricSet& set, const OaVariables& vars, ArrayView<RegisterWrite> out, uint32_t* count) {
  if (!count || uint32_t{set.row_first} + set.row_count > oa::kConfigRowCount) [[unlikely]] return false;
  uint32_t n = 0;
  // The rows are in NOA, OA, FLEX order in the table (the generator refuses any other order).
  for (uint32_t r = 0; r < set.row_count; ++r) {
    const oa::ConfigRow& row = oa::kConfigRows[set.row_first + r];
    bool holds = false;
    if (!oa_row_applies(row, vars, &holds)) [[unlikely]] return false;
    if (!holds) continue;
    if (row.write_first + uint64_t{row.write_count} > oa::kWriteCount) [[unlikely]] return false;
    for (uint32_t i = 0; i < row.write_count; ++i) {
      const oa::RegisterWrite& w = oa::kWrites[row.write_first + i];
      if (n < out.size()) out[n] = RegisterWrite{w.offset, w.value};
      ++n;
    }
  }
  *count = n;
  return true;
}

uint32_t oa_config_dwords(const oa::MetricSet& set, const OaVariables& vars) {
  uint32_t count = 0;
  if (!oa_set_writes(set, vars, ArrayView<RegisterWrite>(), &count)) [[unlikely]] return 0;
  const uint32_t commands = (count + kMaxLriRegisters - 1) / kMaxLriRegisters;
  return commands + 2 * count;
}

MemStatus oa_emit_config(const IntelMemCommands& commands, IntelMemCommandWriter& w, const oa::MetricSet& set, const OaVariables& vars) {
  uint32_t count = 0;
  if (!oa_set_writes(set, vars, ArrayView<RegisterWrite>(), &count) || count == 0) [[unlikely]] return MemStatus::Invalid;
  if (!w.room(oa_config_dwords(set, vars))) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  // Walk the writes again in chunks of one MI_LOAD_REGISTER_IMM each.
  RegisterWrite chunk[kMaxLriRegisters];
  uint32_t used = 0;
  for (uint32_t r = 0; r < set.row_count; ++r) {
    const oa::ConfigRow& row = oa::kConfigRows[set.row_first + r];
    bool holds = false;
    if (!oa_row_applies(row, vars, &holds)) [[unlikely]] return MemStatus::Invalid;
    if (!holds) continue;
    for (uint32_t i = 0; i < row.write_count; ++i) {
      const oa::RegisterWrite& rw = oa::kWrites[row.write_first + i];
      chunk[used++] = RegisterWrite{rw.offset, rw.value};
      if (used == kMaxLriRegisters) {
        const MemStatus s = commands.load_register_imm(w, ArrayView<const RegisterWrite>(chunk, used));
        if (s != MemStatus::Ok) [[unlikely]] return s;
        used = 0;
      }
    }
  }
  if (used != 0) return commands.load_register_imm(w, ArrayView<const RegisterWrite>(chunk, used));
  return MemStatus::Ok;
}

bool oa_context_values(const oa::MetricSet* set, const OaVariables& vars, const IntelSklTopology& topology, bool periodic,
                       uint32_t timer_exponent, OaContextValues* out) {
  if (!out || timer_exponent > 63) [[unlikely]] return false;
  *out = OaContextValues{};
  if (!set) return true;
  // Bits 7:2 the timer exponent, bit 1 the timer, bit 0 counter resume (the counters carry on across a context restore).
  out->context_control = timer_exponent << 2 | (periodic ? 2u : 0u) | 1u;
  for (uint32_t r = 0; r < set->row_count; ++r) {
    const oa::ConfigRow& row = oa::kConfigRows[set->row_first + r];
    if (row.kind != oa::RowKind::Flex) continue;
    bool holds = false;
    if (!oa_row_applies(row, vars, &holds)) [[unlikely]] return false;
    if (!holds) continue;
    for (uint32_t i = 0; i < row.write_count; ++i) {
      const oa::RegisterWrite& w = oa::kWrites[row.write_first + i];
      for (uint32_t n = 0; n < 7; ++n) out->flex[n] = w.offset == oareg::kFlex[n] ? w.value : out->flex[n];
    }
  }
  out->power_clock_state = topology.power_clock_state();
  return true;
}

MemStatus oa_apply_context(ArrayView<uint32_t> state, const intel_mem::layout::Table& table, const OaContextValues& values) {
  const uint32_t last = oareg::kFlexSlot + 2 * 6 + 1;
  if (state.size() <= last) [[unlikely]] return MemStatus::BadArgument;
  // A table row for OACTXCONTROL, if the companion has one, must agree with the document's slot.
  const int32_t table_slot = intel_mem::context_value_slot(table, oareg::kContextControl - kRenderBase);
  if (table_slot >= 0 && static_cast<uint32_t>(table_slot) != oareg::kContextControlSlot + 1) [[unlikely]] return MemStatus::Invalid;
  int32_t power_slot = -1;
  if (values.power_clock_state != 0) {
    power_slot = intel_mem::context_value_slot(table, 0xC8);   // R_PWR_CLK_STATE, render base + 0xC8
    if (power_slot < 0 || static_cast<uint64_t>(power_slot) >= state.size()) [[unlikely]] return MemStatus::Unsupported;
  }
  // Check every offset slot before writing anything.
  auto slot_ok = [&](uint32_t slot, uint32_t reg) { return state[slot] == 0 || state[slot] == reg; };
  bool ok = slot_ok(oareg::kContextControlSlot, oareg::kContextControl);
  for (uint32_t n = 0; n < 7; ++n) ok = ok && slot_ok(oareg::kFlexSlot + 2 * n, oareg::kFlex[n]);
  if (!ok) [[unlikely]] return MemStatus::Invalid;
  state[oareg::kContextControlSlot] = oareg::kContextControl;
  state[oareg::kContextControlSlot + 1] = values.context_control;
  for (uint32_t n = 0; n < 7; ++n) {
    state[oareg::kFlexSlot + 2 * n] = oareg::kFlex[n];
    state[oareg::kFlexSlot + 2 * n + 1] = values.flex[n];
  }
  if (power_slot >= 0) state[static_cast<uint32_t>(power_slot)] = values.power_clock_state;
  return MemStatus::Ok;
}

MemStatus oa_emit_report_perf_count(IntelMemCommandWriter& w, uint64_t address, bool ggtt, uint32_t report_id) {
  if ((address & 63) != 0 || (!ggtt && address >= (uint64_t{1} << 48)) || (ggtt && address >= (uint64_t{1} << 32))) [[unlikely]]
    return MemStatus::BadArgument;
  ArrayView<uint32_t> p;
  const MemStatus s = begin_packet<packet::MiReportPerfCount>(w, &p);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  bool ok = packet_set(p, packet::MiReportPerfCount::kUseGlobalGtt, ggtt ? 1 : 0);
  ok = ok && packet_set(p, packet::MiReportPerfCount::kMemoryAddress, address >> 6);
  ok = ok && packet_set(p, packet::MiReportPerfCount::kReportId, report_id);
  return ok ? MemStatus::Ok : MemStatus::BadArgument;
}

// ---------------------------------------------------------------- reports

bool oa_parse_report(ArrayView<const uint32_t> r, OaFormat format, OaReport* out) {
  const uint32_t bytes = oa_report_bytes(format);
  if (!out || bytes == 0 || r.size() < bytes / 4) [[unlikely]] return false;
  *out = OaReport{};
  out->report_id = r[0];
  out->reason = (r[0] >> 19) & 0x3F;
  out->context_valid = (r[0] >> 16 & 1) != 0;
  out->timestamp = r[1];
  out->context_id = r[2] & 0x1FFFFF;
  out->gpu_clock = r[3];
  if (format != OaFormat::A32u40A4u32B8C8) return true;
  out->has_counters = true;
  for (uint32_t i = 0; i < 32; ++i) {
    const uint32_t high = (r[40 + i / 4] >> (8 * (i % 4))) & 0xFF;
    out->a[i] = uint64_t{high} << 32 | r[4 + i];
  }
  for (uint32_t i = 0; i < 4; ++i) out->a[32 + i] = r[36 + i];
  for (uint32_t i = 0; i < 8; ++i) out->b[i] = r[48 + i];
  for (uint32_t i = 0; i < 8; ++i) out->c[i] = r[56 + i];
  return true;
}

bool OaAccumulator::add(const OaReport& start, const OaReport& end) {
  if (!start.has_counters || !end.has_counters) [[unlikely]] return false;
  constexpr uint64_t k40 = (uint64_t{1} << 40) - 1;
  for (uint32_t i = 0; i < 32; ++i) a[i] += (end.a[i] - start.a[i]) & k40;
  for (uint32_t i = 32; i < 36; ++i) a[i] += static_cast<uint32_t>(end.a[i] - start.a[i]);
  for (uint32_t i = 0; i < 8; ++i) b[i] += static_cast<uint32_t>(end.b[i] - start.b[i]);
  for (uint32_t i = 0; i < 8; ++i) c[i] += static_cast<uint32_t>(end.c[i] - start.c[i]);
  gpu_time += static_cast<uint32_t>(end.timestamp - start.timestamp);
  gpu_clock += static_cast<uint32_t>(end.gpu_clock - start.gpu_clock);
  ++reports;
  return true;
}

// ---------------------------------------------------------------- IEEE double in integers

namespace oafp {
namespace {

struct U128 {
  uint64_t hi = 0, lo = 0;
};
U128 shl(U128 v, uint32_t n) {
  if (n == 0) return v;
  if (n >= 128) return U128{};
  if (n >= 64) return U128{v.lo << (n - 64), 0};
  return U128{v.hi << n | v.lo >> (64 - n), v.lo << n};
}
U128 shr(U128 v, uint32_t n) {
  if (n == 0) return v;
  if (n >= 128) return U128{};
  if (n >= 64) return U128{0, v.hi >> (n - 64)};
  return U128{v.hi >> n, v.lo >> n | v.hi << (64 - n)};
}
U128 add128(U128 a, U128 b) {
  const uint64_t lo = a.lo + b.lo;
  return U128{a.hi + b.hi + (lo < a.lo), lo};
}
U128 sub128(U128 a, U128 b) {   // a >= b
  return U128{a.hi - b.hi - (a.lo < b.lo), a.lo - b.lo};
}
bool less128(U128 a, U128 b) { return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo); }
bool zero128(U128 a) { return (a.hi | a.lo) == 0; }
uint32_t bit_length(U128 v) {
  if (v.hi) return 128 - static_cast<uint32_t>(__builtin_clzll(v.hi));
  if (v.lo) return 64 - static_cast<uint32_t>(__builtin_clzll(v.lo));
  return 0;
}
U128 mul64(uint64_t a, uint64_t b) {
  // 32-bit halves: no 128-bit multiply helper is needed on any target.
  const uint64_t al = a & 0xFFFFFFFFu, ah = a >> 32, bl = b & 0xFFFFFFFFu, bh = b >> 32;
  const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
  const uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
  return U128{hh + (lh >> 32) + (hl >> 32) + (mid >> 32), (mid << 32) | (ll & 0xFFFFFFFFu)};
}

constexpr uint64_t kMantMask = (uint64_t{1} << 52) - 1;
constexpr uint64_t kSign = uint64_t{1} << 63;
constexpr uint64_t kInf = uint64_t{0x7FF} << 52;
constexpr uint64_t kNan = kInf | (uint64_t{1} << 51);

struct Unpacked {
  bool sign = false;
  bool zero = false, inf = false, nan = false;
  int32_t exp = 0;     // value = mant * 2^exp
  uint64_t mant = 0;   // [2^52, 2^53) for a finite nonzero value
};
Unpacked unpack(uint64_t bits) {
  Unpacked u;
  u.sign = (bits & kSign) != 0;
  const uint32_t e = static_cast<uint32_t>(bits >> 52) & 0x7FF;
  const uint64_t f = bits & kMantMask;
  if (e == 0x7FF) return f ? (u.nan = true, u) : (u.inf = true, u);
  if (e == 0) {
    if (f == 0) return u.zero = true, u;
    const uint32_t shift = static_cast<uint32_t>(__builtin_clzll(f)) - 11;   // bring the top bit to 52
    u.mant = f << shift;
    u.exp = -1074 - static_cast<int32_t>(shift);
    return u;
  }
  u.mant = f | (uint64_t{1} << 52);
  u.exp = static_cast<int32_t>(e) - 1075;
  return u;
}

// Rounds m * 2^exp (plus something below the last bit when `sticky`) to the nearest double, ties to even. Results below the normal
// range become zero and above it infinity (no counter equation comes near either).
uint64_t pack(bool sign, int32_t exp, U128 m, bool sticky) {
  const uint64_t s = sign ? kSign : 0;
  if (zero128(m)) return s;
  const uint32_t length = bit_length(m);
  uint64_t mant = 0;
  if (length > 53) {
    const uint32_t shift = length - 53;
    const U128 rest = sub128(m, shl(shr(m, shift), shift));
    const U128 half = shl(U128{0, 1}, shift - 1);
    mant = shr(m, shift).lo;
    exp += static_cast<int32_t>(shift);
    const bool above = less128(half, rest) || (!less128(rest, half) && sticky);
    const bool tie = !less128(half, rest) && !less128(rest, half) && !sticky;
    mant += (above || (tie && (mant & 1))) ? 1 : 0;
    if (mant >> 53) {
      mant >>= 1;
      ++exp;
    }
  } else {
    mant = shl(m, 53 - length).lo;
    exp -= static_cast<int32_t>(53 - length);
  }
  const int32_t biased = exp + 1075;
  if (biased >= 0x7FF) return s | kInf;
  if (biased <= 0) return s;
  return s | static_cast<uint64_t>(biased) << 52 | (mant & kMantMask);
}

// |a| < |b| for finite nonzero values.
bool magnitude_less(const Unpacked& a, const Unpacked& b) { return a.exp < b.exp || (a.exp == b.exp && a.mant < b.mant); }

uint64_t add_signed(uint64_t abits, uint64_t bbits, bool negate_b) {
  Unpacked a = unpack(abits), b = unpack(bbits);
  b.sign = b.sign != negate_b;
  if (a.nan || b.nan) return kNan;
  if (a.inf || b.inf) {
    if (a.inf && b.inf && a.sign != b.sign) return kNan;
    return (a.inf ? a.sign : b.sign) ? kSign | kInf : kInf;
  }
  if (a.zero && b.zero) return (a.sign && b.sign) ? kSign : 0;
  if (a.zero) return (bbits & ~kSign) | (b.sign ? kSign : 0);
  if (b.zero) return abits;
  if (magnitude_less(a, b)) {
    const Unpacked t = a;
    a = b;
    b = t;
  }
  const uint32_t diff = static_cast<uint32_t>(a.exp - b.exp);
  const U128 big{a.mant, 0};   // a.mant * 2^64, at exponent a.exp - 64
  U128 m;
  bool sticky = false;
  if (diff > 64) {
    // b lies wholly below the 64 guard bits: it only decides the rounding direction.
    m = a.sign == b.sign ? big : sub128(big, U128{0, 1});
    sticky = true;
  } else {
    const U128 small = shl(U128{0, b.mant}, 64 - diff);
    m = a.sign == b.sign ? add128(big, small) : sub128(big, small);
  }
  if (zero128(m)) return 0;
  return pack(a.sign, a.exp - 64, m, sticky);
}

}  // namespace

uint64_t from_u64(uint64_t value) { return pack(false, 0, U128{0, value}, false); }
uint64_t add(uint64_t a, uint64_t b) { return add_signed(a, b, false); }
uint64_t sub(uint64_t a, uint64_t b) { return add_signed(a, b, true); }

uint64_t mul(uint64_t abits, uint64_t bbits) {
  const Unpacked a = unpack(abits), b = unpack(bbits);
  const bool sign = a.sign != b.sign;
  if (a.nan || b.nan || ((a.inf || b.inf) && (a.zero || b.zero))) return kNan;
  if (a.inf || b.inf) return (sign ? kSign : 0) | kInf;
  if (a.zero || b.zero) return sign ? kSign : 0;
  return pack(sign, a.exp + b.exp, mul64(a.mant, b.mant), false);
}

uint64_t div(uint64_t abits, uint64_t bbits) {
  const Unpacked a = unpack(abits), b = unpack(bbits);
  if (b.zero) return 0;   // the companion: division by zero gives 0
  const bool sign = a.sign != b.sign;
  if (a.nan || b.nan || (a.inf && b.inf)) return kNan;
  if (a.inf) return (sign ? kSign : 0) | kInf;
  if (a.zero || b.inf) return sign ? kSign : 0;
  // a.mant * 2^64 / b.mant by long division: the integer part (0 or 1), then 64 fraction bits; the remainder is the sticky bit.
  uint64_t r = a.mant;
  const uint64_t whole = r >= b.mant ? 1 : 0;
  r -= whole ? b.mant : 0;
  uint64_t q = 0;
  for (uint32_t i = 0; i < 64; ++i) {
    r <<= 1;   // r < b.mant < 2^53: no overflow
    const bool bit = r >= b.mant;
    r -= bit ? b.mant : 0;
    q = q << 1 | (bit ? 1 : 0);
  }
  return pack(sign, a.exp - b.exp - 64, U128{whole, q}, r != 0);
}

bool equal(uint64_t a, uint64_t b) {
  const Unpacked x = unpack(a), y = unpack(b);
  if (x.nan || y.nan) return false;
  if (x.zero && y.zero) return true;
  return a == b;
}

bool less(uint64_t a, uint64_t b) {
  const Unpacked x = unpack(a), y = unpack(b);
  if (x.nan || y.nan) return false;
  if (x.zero && y.zero) return false;
  if (x.sign != y.sign) return x.sign;
  // Same sign: compare the magnitudes as integers (the encoding is monotonic), reversed for negatives.
  const uint64_t mx = a & ~kSign, my = b & ~kSign;
  return x.sign ? my < mx : mx < my;
}

uint64_t max(uint64_t a, uint64_t b) { return less(b, a) ? a : b; }   // MAX(a, b): a > b ? a : b

uint64_t to_u64(uint64_t bits) {
  const Unpacked u = unpack(bits);
  if (u.nan || u.zero || u.sign) return 0;
  if (u.inf) return ~uint64_t{0};
  if (u.exp >= 0) return u.exp > 11 ? ~uint64_t{0} : u.mant << u.exp;
  return u.exp <= -64 ? 0 : u.mant >> -u.exp;
}

}  // namespace oafp

// ---------------------------------------------------------------- equations

namespace {

struct StackValue {
  bool is_float = false;
  uint64_t u = 0;    // integer
  uint64_t f = 0;    // double bits
};
uint64_t as_float(const StackValue& v) { return v.is_float ? v.f : oafp::from_u64(v.u); }

constexpr uint32_t kMaxDepth = 8;      // counter references nest at most this deep
constexpr uint32_t kStackSize = 32;

const oa::Counter* variant(uint32_t set, uint32_t symbol, oa::Platform platform) {
  if (set >= oa::kCounterSetCount) [[unlikely]] return nullptr;
  const oa::CounterSet& cs = oa::kCounterSets[set];
  for (uint32_t i = 0; i < cs.counter_count; ++i) {
    const oa::Counter& c = oa::kCounters[cs.counter_first + i];
    if (c.symbol == symbol && (c.platforms >> static_cast<uint32_t>(platform) & 1)) return &c;
  }
  return nullptr;
}

OaEvalStatus evaluate(const oa::Counter& counter, oa::Platform platform, const OaAccumulator& d, const OaVariables& vars, bool maximum,
                      uint32_t depth, StackValue* result) {
  if (depth > kMaxDepth) [[unlikely]] return OaEvalStatus::Malformed;
  const uint32_t first = maximum ? counter.maximum_first : counter.equation_first;
  const uint32_t count = maximum ? counter.maximum_count : counter.equation_count;
  if (first + uint64_t{count} > oa::kEquationCount) [[unlikely]] return OaEvalStatus::Malformed;
  if (count == 0) {
    *result = StackValue{};
    return OaEvalStatus::Ok;
  }
  StackValue stack[kStackSize];
  uint32_t sp = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const oa::EqToken& t = oa::kEquations[first + i];
    StackValue v;
    bool push = true;
    switch (t.op) {
      case oa::EqOp::Number: v.u = t.value; break;
      case oa::EqOp::Var:
        if (t.value >= static_cast<uint32_t>(oa::Var::Count)) [[unlikely]] return OaEvalStatus::Malformed;
        v.u = vars.value[t.value];
        break;
      case oa::EqOp::ReadA:
        if (t.value >= 36) [[unlikely]] return OaEvalStatus::Malformed;
        v.u = d.a[t.value];
        break;
      case oa::EqOp::ReadB:
        if (t.value >= 8) [[unlikely]] return OaEvalStatus::Malformed;
        v.u = d.b[t.value];
        break;
      case oa::EqOp::ReadC:
        if (t.value >= 8) [[unlikely]] return OaEvalStatus::Malformed;
        v.u = d.c[t.value];
        break;
      case oa::EqOp::ReadPerfCnt: return OaEvalStatus::Unsupported;
      case oa::EqOp::GpuTime: v.u = d.gpu_time; break;
      case oa::EqOp::GpuClock: v.u = d.gpu_clock; break;
      case oa::EqOp::Counter: {
        const oa::Counter* ref = variant(counter.set, t.value, platform);
        if (!ref) [[unlikely]] return OaEvalStatus::NotOnPlatform;
        const OaEvalStatus s = evaluate(*ref, platform, d, vars, false, depth + 1, &v);
        if (s != OaEvalStatus::Ok) [[unlikely]] return s;
        break;
      }
      default: {
        push = false;
        if (sp < 2) [[unlikely]] return OaEvalStatus::Malformed;
        const StackValue b = stack[--sp];
        const StackValue a = stack[sp - 1];
        const bool any_float = a.is_float || b.is_float;
        StackValue r;
        switch (t.op) {
          case oa::EqOp::UAdd:
          case oa::EqOp::FAdd:
            if (any_float || t.op == oa::EqOp::FAdd) r = StackValue{true, 0, oafp::add(as_float(a), as_float(b))};
            else r.u = a.u + b.u;
            break;
          case oa::EqOp::USub:
          case oa::EqOp::FSub:
            if (any_float || t.op == oa::EqOp::FSub) r = StackValue{true, 0, oafp::sub(as_float(a), as_float(b))};
            else r.u = a.u - b.u;
            break;
          case oa::EqOp::UMul:
          case oa::EqOp::FMul:
            if (any_float || t.op == oa::EqOp::FMul) r = StackValue{true, 0, oafp::mul(as_float(a), as_float(b))};
            else r.u = a.u * b.u;
            break;
          case oa::EqOp::UDiv:
          case oa::EqOp::FDiv:
            if (any_float || t.op == oa::EqOp::FDiv) r = StackValue{true, 0, oafp::div(as_float(a), as_float(b))};
            else r.u = b.u ? a.u / b.u : 0;
            break;
          case oa::EqOp::UMin:
            if (any_float) r = StackValue{true, 0, oafp::less(as_float(a), as_float(b)) ? as_float(a) : as_float(b)};
            else r.u = a.u < b.u ? a.u : b.u;
            break;
          case oa::EqOp::FMax: r = StackValue{true, 0, oafp::max(as_float(a), as_float(b))}; break;
          case oa::EqOp::BitAnd:
          case oa::EqOp::Shl:
          case oa::EqOp::Shr:
            if (any_float) [[unlikely]] return OaEvalStatus::Malformed;
            r.u = t.op == oa::EqOp::BitAnd ? a.u & b.u : t.op == oa::EqOp::Shl ? (b.u >= 64 ? 0 : a.u << b.u) : (b.u >= 64 ? 0 : a.u >> b.u);
            break;
          case oa::EqOp::Ugte: r.u = any_float ? !oafp::less(as_float(a), as_float(b)) : a.u >= b.u; break;
          case oa::EqOp::Ugt: r.u = any_float ? oafp::less(as_float(b), as_float(a)) : a.u > b.u; break;
          case oa::EqOp::Ulte: r.u = any_float ? !oafp::less(as_float(b), as_float(a)) : a.u <= b.u; break;
          case oa::EqOp::Ult: r.u = any_float ? oafp::less(as_float(a), as_float(b)) : a.u < b.u; break;
          default: return OaEvalStatus::Malformed;
        }
        stack[sp - 1] = r;
      }
    }
    if (push) {
      if (sp == kStackSize) [[unlikely]] return OaEvalStatus::Malformed;
      stack[sp++] = v;
    }
  }
  if (sp != 1) [[unlikely]] return OaEvalStatus::Malformed;
  // The counter's type decides the result: a double assigned to an unsigned counter truncates, an integer becomes a double.
  StackValue r = stack[0];
  if (counter.is_float && !r.is_float) r = StackValue{true, 0, oafp::from_u64(r.u)};
  else if (!counter.is_float && r.is_float) r = StackValue{false, oafp::to_u64(r.f), 0};
  *result = r;
  return OaEvalStatus::Ok;
}

}  // namespace

OaEvalStatus oa_evaluate_counter(uint32_t counter, oa::Platform platform, const OaAccumulator& deltas, const OaVariables& vars, OaValue* out,
                                 bool maximum) {
  if (!out || counter >= oa::kCounterCount) [[unlikely]] return OaEvalStatus::Malformed;
  StackValue v;
  const OaEvalStatus s = evaluate(oa::kCounters[counter], platform, deltas, vars, maximum, 0, &v);
  if (s != OaEvalStatus::Ok) return s;
  *out = OaValue{v.is_float, v.is_float ? 0 : v.u, v.is_float ? v.f : 0};
  return OaEvalStatus::Ok;
}

OaEvalStatus oa_evaluate(uint32_t set, const char* symbol, oa::Platform platform, const OaAccumulator& deltas, const OaVariables& vars,
                         OaValue* out, bool maximum) {
  if (!out || set >= oa::kCounterSetCount) [[unlikely]] return OaEvalStatus::Malformed;
  const oa::CounterSet& cs = oa::kCounterSets[set];
  for (uint32_t i = 0; i < cs.counter_count; ++i) {
    const uint32_t index = cs.counter_first + i;
    const oa::Counter& c = oa::kCounters[index];
    if ((c.platforms >> static_cast<uint32_t>(platform) & 1) && c.symbol < oa::kSymbolCount && same_text(oa::kSymbols[c.symbol], symbol))
      return oa_evaluate_counter(index, platform, deltas, vars, out, maximum);
  }
  return OaEvalStatus::NotOnPlatform;
}

// ---------------------------------------------------------------- the stream

MemStatus IntelSklOaStream::write(uint32_t offset, uint32_t value) {
  return uncore_.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelSklOaStream::read32(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return *value == kAllOnes ? MemStatus::Dead : MemStatus::Ok;
}

MemStatus IntelSklOaStream::start_buffer() {
  // Step 4: status, head, upper address, buffer with its size code and the GGTT bit, tail; then the memory cleared.
  uint32_t code = 0;
  while ((uint64_t{128 * 1024} << code) < config_.buffer.size() * 4) ++code;
  const uint32_t base = config_.buffer_ggtt;
  MemStatus s = write(oareg::kStatus, 0);
  if (s == MemStatus::Ok) s = write(oareg::kHead, base);
  if (s == MemStatus::Ok) s = write(oareg::kBufferUdw, 0);
  if (s == MemStatus::Ok) s = write(oareg::kBuffer, base | code << 3 | oareg::kBufferGgtt);
  if (s == MemStatus::Ok) s = write(oareg::kTail, base);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  config_.buffer.fill(0);
  head_ = base;
  // Step 5 (with the context filter for a single context).
  if (config_.single_context) {
    s = write(oareg::kContextId, config_.context_id);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  const uint32_t control = static_cast<uint32_t>(config_.format) << 2 | (config_.single_context ? oareg::kControlContextFilter : 0u) |
                           oareg::kControlEnable;
  return write(oareg::kControl, control);
}

MemStatus IntelSklOaStream::stop_counters() {
  MemStatus s = write(oareg::kControl, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t start = time_.now_us();
  for (;;) {
    uint32_t control = 0;
    s = read32(oareg::kControl, &control);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if ((control & oareg::kControlEnable) == 0) return MemStatus::Ok;
    if (time_.now_us() - start >= oareg::kStopTimeoutUs) [[unlikely]] return MemStatus::Timeout;
    time_.delay_us(oareg::kPollUs);
  }
}

void IntelSklOaStream::undo(uint32_t done) {
  // In reverse order of open(); every step is attempted even when an earlier one fails.
  if (done >= 6) (void)stop_counters();
  if (done >= 5) (void)write(oareg::kDebug, (oareg::kDebugNoClockRatioReports | oareg::kDebugIncludeClockRatio) << 16);
  if (done >= 4) {
    OaContextValues normal;
    normal.power_clock_state = config_.normal_power_clock_state;
    (void)host_.load_context_values(normal);
  }
  if (done >= 3) (void)write(oareg::kGdtChickenBits, saved_chicken_);
  if (done >= 2) (void)host_.set_rc6_allowed(true);
  if (done >= 1) uncore_.forcewake().put(intel_mem::domain_bit(intel_mem::Domain::Render));
}

MemStatus IntelSklOaStream::open(const OaStreamConfig& config, const OaVariables& vars, ArrayView<uint32_t> batch_space) {
  if (state_ != OaStreamState::Closed) [[unlikely]] return MemStatus::Busy;
  oa::Platform platform{};
  if (!config.set || !oa_platform(identity_, &platform) || config.set->platform != platform) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t report = oa_report_bytes(config.format);
  const uint64_t bytes = config.buffer.size() * 4;
  const bool power_of_two = bytes != 0 && (bytes & (bytes - 1)) == 0;
  if (report == 0 || !power_of_two || bytes < 128 * 1024 || bytes > 16 * 1024 * 1024) [[unlikely]] return MemStatus::BadArgument;
  if ((config.buffer_ggtt & 63) != 0 || uint64_t{config.buffer_ggtt} + bytes > (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  if (config.timer_exponent > 63 || config.context_id > 0x1FFFFF) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t batch_dwords = oa_config_dwords(*config.set, vars) + 1;
  if (batch_dwords == 1 || batch_space.size() < batch_dwords) [[unlikely]] return MemStatus::BadArgument;
  OaContextValues values;
  if (!oa_context_values(config.set, vars, topology_, config.periodic, config.timer_exponent, &values)) [[unlikely]]
    return MemStatus::Invalid;
  config_ = config;
  report_dwords_ = report / 4;

  // Step 1: render forcewake held for the stream, RC6 off.
  const intel_mem::ForcewakeStatus fw = uncore_.forcewake().get(intel_mem::domain_bit(intel_mem::Domain::Render));
  if (fw != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return fw == intel_mem::ForcewakeStatus::Dead ? MemStatus::Dead : MemStatus::NoWake;
  MemStatus s = host_.set_rc6_allowed(false);
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(2);   // RC6 allowed again: a refusal may have left it half changed
    return s;
  }
  s = read32(oareg::kGdtChickenBits, &saved_chicken_);
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(2);
    return s;
  }
  // Step 2: the per-context values.
  s = host_.load_context_values(values);
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(3);
    return s;
  }
  // Step 3: NOA, OA and FLEX programming as one batch, then the NOA settling delay.
  IntelMemCommandWriter w(batch_space);
  s = oa_emit_config(commands_, w, *config.set, vars);
  if (s == MemStatus::Ok) s = commands_.batch_buffer_end(w);
  if (s == MemStatus::Ok) s = host_.run_render_batch(w.written());
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(4);
    return s;
  }
  time_.delay_us(oareg::kNoaDelayUs);
  // OA_DEBUG as Linux sets it: no clock-ratio reports, the ratio in every report.
  constexpr uint32_t kDebugBits = oareg::kDebugNoClockRatioReports | oareg::kDebugIncludeClockRatio;
  s = write(oareg::kDebug, kDebugBits << 16 | kDebugBits);
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(4);
    return s;
  }
  // Steps 4 and 5.
  s = start_buffer();
  if (s != MemStatus::Ok) [[unlikely]] {
    undo(6);
    return s;
  }
  state_ = OaStreamState::Open;
  return MemStatus::Ok;
}

MemStatus IntelSklOaStream::read(ArrayView<uint32_t> out, OaReadResult* result) {
  if (!result) [[unlikely]] return MemStatus::BadArgument;
  *result = OaReadResult{};
  if (state_ != OaStreamState::Open) [[unlikely]] return MemStatus::NotReady;
  uint32_t status = 0;
  MemStatus s = read32(oareg::kStatus, &status);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((status & (oareg::kStatusBufferOverflow | oareg::kStatusOverrun)) != 0) {
    // The hardware stopped writing reports: restart the buffer; what was in it is dropped.
    result->overflowed = true;
    s = stop_counters();
    if (s == MemStatus::Ok) s = start_buffer();
    return s;
  }
  result->lost = (status & oareg::kStatusReportLost) != 0;
  result->counter_overflow = (status & oareg::kStatusCounterOverflow) != 0;
  if ((status & (oareg::kStatusReportLost | oareg::kStatusCounterOverflow)) != 0) {
    s = write(oareg::kStatus, 0);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  uint32_t tail = 0;
  s = read32(oareg::kTail, &tail);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  tail &= oareg::kPointerMask;
  const uint32_t base = config_.buffer_ggtt;
  const uint32_t size = static_cast<uint32_t>(config_.buffer.size() * 4);
  const uint32_t report_bytes = report_dwords_ * 4;
  if (tail < base || tail - base >= size || (tail - base) % report_bytes != 0) [[unlikely]] return MemStatus::Invalid;
  uint32_t copied = 0;
  while (head_ != tail && out.size() - copied >= report_dwords_) {
    ArrayView<uint32_t> report = config_.buffer.subview((head_ - base) / 4, report_dwords_);
    if (report[0] == 0) break;   // the tail moved ahead of a report still being written
    if (!out.subview(copied, report_dwords_).copy_from(ArrayView<const uint32_t>(report))) [[unlikely]] return MemStatus::Invalid;
    report[0] = 0;               // consumed: a stale report is never read twice
    copied += report_dwords_;
    ++result->reports;
    head_ += report_bytes;
    head_ = head_ - base == size ? base : head_;
  }
  return write(oareg::kHead, head_);
}

MemStatus IntelSklOaStream::close() {
  if (state_ != OaStreamState::Open) [[unlikely]] return MemStatus::NotReady;
  const MemStatus stopped = stop_counters();
  undo(5);
  state_ = OaStreamState::Closed;
  return stopped;
}

}  // namespace hardware::intel_skl
