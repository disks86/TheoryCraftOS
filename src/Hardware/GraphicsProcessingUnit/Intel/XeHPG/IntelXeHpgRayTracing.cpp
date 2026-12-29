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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRayTracing.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kAddressLimit48 = uint64_t{1} << 48;
constexpr uint32_t kMaxDssIdBound = 32;      // the DSS ID is 5 bits of sr0
constexpr uint32_t kMaxStacksPerDss = 0xFFFF;// Num DSS RT Stacks is 16 bits

// Little-endian stores and loads through bounds-checked views.
void put8(ArrayView<uint8_t> b, uint32_t at, uint32_t v) { b[at] = static_cast<uint8_t>(v); }
void put16(ArrayView<uint8_t> b, uint32_t at, uint32_t v) {
  put8(b, at, v);
  put8(b, at + 1, v >> 8);
}
void put32(ArrayView<uint8_t> b, uint32_t at, uint32_t v) {
  put16(b, at, v);
  put16(b, at + 2, v >> 16);
}
void put48(ArrayView<uint8_t> b, uint32_t at, uint64_t v) {
  put32(b, at, static_cast<uint32_t>(v));
  put16(b, at + 4, static_cast<uint32_t>(v >> 32));
}
void put64(ArrayView<uint8_t> b, uint32_t at, uint64_t v) {
  put32(b, at, static_cast<uint32_t>(v));
  put32(b, at + 4, static_cast<uint32_t>(v >> 32));
}
uint32_t get32(ArrayView<const uint8_t> b, uint32_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
uint64_t get64(ArrayView<const uint8_t> b, uint32_t at) { return uint64_t{get32(b, at)} | (uint64_t{get32(b, at + 4)} << 32); }

ArrayView<uint8_t> view(XeHpgBvhBlock& block) { return ArrayView<uint8_t>(block.bytes, kBvhBlockBytes); }

// --- binary32 bit patterns in integer arithmetic.

struct FloatParts {
  bool negative = false;
  uint32_t mantissa = 0;   // value = (-1)^negative * mantissa * 2^exponent
  int32_t exponent = 0;    // also the exponent of one unit in the last place
};
bool float_parts(uint32_t bits, FloatParts* out) {
  const uint32_t field = (bits >> 23) & 0xFFu;
  if (field == 0xFFu) [[unlikely]] return false;   // infinity or NaN
  const uint32_t fraction = bits & 0x7FFFFFu;
  out->negative = (bits >> 31) != 0;
  out->mantissa = field == 0 ? fraction : (fraction | 0x800000u);
  out->exponent = field == 0 ? -149 : static_cast<int32_t>(field) - 150;
  return true;
}
// An order on finite values: -0 and +0 compare equal.
int64_t float_key(uint32_t bits) {
  const int64_t magnitude = bits & 0x7FFFFFFFu;
  return (bits >> 31) != 0 ? -magnitude : magnitude;
}

using Wide = __int128;
constexpr int32_t kFractionBits = 64;
constexpr Wide kSaturate = Wide{1} << 100;
// value * 2^k rounded towards minus infinity (`up` false) or plus infinity, saturated at +-2^100 (far above anything a node keeps).
Wide scaled(const FloatParts& p, int32_t k, bool up) {
  if (p.mantissa == 0) return 0;
  const int32_t shift = p.exponent + k;
  Wide magnitude = 0;
  bool inexact = false;
  if (shift >= 0) {
    magnitude = shift > 76 ? kSaturate : (Wide{p.mantissa} << shift);   // mantissa < 2^24
  } else if (shift > -32) {
    const uint32_t right = static_cast<uint32_t>(-shift);
    magnitude = Wide{p.mantissa >> right};
    inexact = (p.mantissa & ((1u << right) - 1u)) != 0;
  } else {
    inexact = true;
  }
  Wide value = p.negative ? -magnitude : magnitude;
  // An inexact magnitude lies strictly between |value| and |value| + 1.
  if (inexact) value += p.negative ? (up ? 0 : -1) : (up ? 1 : 0);
  return value;
}
// floor((b - lower) * 2^(8 - exp)) and ceil(...), computed conservatively at 2^-64 of a grid cell.
int64_t quantize_floor(const FloatParts& b, const FloatParts& lower, int32_t exp) {
  const int32_t k = 8 - exp + kFractionBits;
  const Wide d = scaled(b, k, false) - scaled(lower, k, true);
  return static_cast<int64_t>(d >> kFractionBits);   // arithmetic shift: floor
}
int64_t quantize_ceil(const FloatParts& b, const FloatParts& lower, int32_t exp) {
  const int32_t k = 8 - exp + kFractionBits;
  const Wide d = scaled(b, k, true) - scaled(lower, k, false);
  return static_cast<int64_t>(-((-d) >> kFractionBits));   // ceil(x) = -floor(-x)
}
uint8_t clamp_byte(int64_t v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

bool valid_shader_ref(const XeHpgShaderRef& s) {
  return !s.present || ((s.kernel_start & 63u) == 0 && (s.simd == XeHpgBtdSimd::Simd16 || s.simd == XeHpgBtdSimd::Simd8));
}
uint64_t record_of(const XeHpgShaderRef& s, uint8_t offset) {
  if (!s.present) return 0;
  uint64_t value = 0;
  XeHpgShaderRecord r;
  r.kernel_start = s.kernel_start;
  r.local_argument_offset = offset;
  r.simd = s.simd;
  (void)encode_shader_record(r, &value);   // valid_shader_ref was checked first
  return value;
}
void put_record(XeHpgSbtHandle* out, uint32_t at, uint64_t record) {
  put64(ArrayView<uint8_t>(out->bytes, kSbtHandleBytes), at, record);
}

bool valid_table(const XeHpgShaderTable& t) { return t.base < kAddressLimit48; }
uint32_t table_high(const XeHpgShaderTable& t) {
  return static_cast<uint32_t>(t.base >> 32) | (uint32_t{t.stride} << 16);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------- shader records and handles

XeHpgStatus encode_shader_record(const XeHpgShaderRecord& r, uint64_t* out) {
  if ((r.kernel_start & 63u) != 0 || r.local_argument_offset > 7u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (r.simd != XeHpgBtdSimd::Simd16 && r.simd != XeHpgBtdSimd::Simd8) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = uint64_t{r.kernel_start | (uint32_t{static_cast<uint8_t>(r.simd)} << 4) | (r.push_constants ? 8u : 0u) | r.local_argument_offset};
  return XeHpgStatus::Ok;
}

XeHpgStatus decode_shader_record(uint64_t value, XeHpgShaderRecord* out) {
  if ((value >> 32) != 0 || (value & 0x20u) != 0) [[unlikely]] return XeHpgStatus::Invalid;
  const uint32_t d = static_cast<uint32_t>(value);
  out->kernel_start = d & ~63u;
  out->local_argument_offset = static_cast<uint8_t>(d & 7u);
  out->push_constants = (d & 8u) != 0;
  out->simd = (d & 0x10u) != 0 ? XeHpgBtdSimd::Simd8 : XeHpgBtdSimd::Simd16;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_general_handle(const XeHpgShaderRef& shader, XeHpgSbtHandle* out) {
  if (!valid_shader_ref(shader)) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = XeHpgSbtHandle{};
  put_record(out, 0, record_of(shader, kLocalArgumentOffsetAt0));
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_hit_group_handle(XeHpgHitGroupKind kind, const XeHpgShaderRef& closest_hit, const XeHpgShaderRef& second,
                                    XeHpgSbtHandle* out) {
  if (kind != XeHpgHitGroupKind::Triangles && kind != XeHpgHitGroupKind::Procedural) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!valid_shader_ref(closest_hit) || !valid_shader_ref(second)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (kind == XeHpgHitGroupKind::Procedural && !second.present) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = XeHpgSbtHandle{};
  put_record(out, 0, record_of(closest_hit, kLocalArgumentOffsetAt0));
  put_record(out, 8, record_of(second, kLocalArgumentOffsetAt8));
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------ RT_DISPATCH_GLOBALS

XeHpgStatus encode_rt_globals(const XeHpgRtGlobals& g, XeHpgRtGlobalsImage* out) {
  if (g.mem_base >= kAddressLimit48 || g.call_stack_handler >= kAddressLimit48 || g.resume_shader_table >= kAddressLimit48) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (!valid_table(g.hit_group) || !valid_table(g.miss) || !valid_table(g.callable)) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((g.async_stack_bytes & 63u) != 0 || (g.sw_stack_bytes & 63u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (g.stacks_per_dss == 0 || g.stacks_per_dss > kMaxStacksPerDss) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgRtGlobalsImage image;
  uint32_t* d = image.dwords;
  d[0] = static_cast<uint32_t>(g.mem_base);
  d[1] = static_cast<uint32_t>(g.mem_base >> 32);
  d[2] = static_cast<uint32_t>(g.call_stack_handler);
  d[3] = static_cast<uint32_t>(g.call_stack_handler >> 32);
  d[4] = g.async_stack_bytes / 64u;
  d[5] = g.stacks_per_dss;
  d[6] = kRtMaxBvhLevels;
  d[7] = g.depth_test_less_equal ? 1u : 0u;
  d[8] = static_cast<uint32_t>(g.hit_group.base);
  d[9] = table_high(g.hit_group);
  d[10] = static_cast<uint32_t>(g.miss.base);
  d[11] = table_high(g.miss);
  d[12] = g.sw_stack_bytes / 64u;
  d[13] = g.launch[0];
  d[14] = g.launch[1];
  d[15] = g.launch[2];
  d[16] = static_cast<uint32_t>(g.callable.base);
  d[17] = table_high(g.callable);
  d[18] = static_cast<uint32_t>(g.resume_shader_table);
  d[19] = static_cast<uint32_t>(g.resume_shader_table >> 32);
  *out = image;
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------ scratch and ray queries

uint32_t rt_dss_id_bound(const XeHpgTopology& topology) {
  const uint32_t mask = topology.dss_mask();
  return mask == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(mask));
}

XeHpgStatus plan_rt_scratch(uint32_t dss_id_bound, uint32_t stacks_per_dss, uint32_t sw_stack_bytes, XeHpgRtScratchLayout* out) {
  if (dss_id_bound == 0 || dss_id_bound > kMaxDssIdBound) [[unlikely]] return XeHpgStatus::BadArgument;
  if (stacks_per_dss == 0 || stacks_per_dss > kMaxStacksPerDss) [[unlikely]] return XeHpgStatus::BadArgument;
  if (sw_stack_bytes > 0xFFFFFFFFu - 127u) [[unlikely]] return XeHpgStatus::BadArgument;   // room to round up and add 64
  uint32_t sw = (sw_stack_bytes + 63u) & ~63u;
  if (sw > 64u && (sw & (sw - 1u)) == 0) sw += 64u;   // a power of two above 64 gets one more line (11.5)
  XeHpgRtScratchLayout l;
  l.stack_ids = dss_id_bound * stacks_per_dss;       // at most 32 * 65535
  l.hot_zone_bytes = uint64_t{kRtHotZoneBytes} * l.stack_ids;
  l.mem_base_offset = l.hot_zone_bytes;
  l.hw_stack_bytes = kRtHardwareStackBytes;
  l.sw_stack_offset = l.mem_base_offset + uint64_t{kRtHardwareStackBytes} * l.stack_ids;
  l.sw_stack_bytes = sw;
  l.total_bytes = l.sw_stack_offset + uint64_t{sw} * l.stack_ids;   // below 2^21 * 2^32: no wrap
  *out = l;
  return XeHpgStatus::Ok;
}

XeHpgStatus apply_rt_scratch(const XeHpgRtScratchLayout& layout, uint32_t stacks_per_dss, uint64_t scratch_address, XeHpgRtGlobals* g) {
  if (stacks_per_dss == 0 || stacks_per_dss > kMaxStacksPerDss || layout.stack_ids == 0 || layout.stack_ids % stacks_per_dss != 0)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((scratch_address & 63u) != 0 || scratch_address >= kAddressLimit48 || layout.total_bytes > kAddressLimit48 - scratch_address)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  g->mem_base = scratch_address + layout.mem_base_offset;
  g->async_stack_bytes = layout.hw_stack_bytes;
  g->stacks_per_dss = stacks_per_dss;
  g->sw_stack_bytes = layout.sw_stack_bytes;
  return XeHpgStatus::Ok;
}

XeHpgStatus plan_ray_query_buffer(uint32_t dss_id_bound, XeHpgRayQueryLayout* out) {
  if (dss_id_bound == 0 || dss_id_bound > kMaxDssIdBound) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgRayQueryLayout l;
  l.half_bytes = uint64_t{dss_id_bound} * kRayQueryStacksPerDss * kRayQueryStackBytes;
  l.total_bytes = 2u * l.half_bytes;
  l.mem_base_offset[0] = l.half_bytes;
  l.mem_base_offset[1] = l.total_bytes;
  *out = l;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_ray_query_globals(const XeHpgRayQueryLayout& layout, uint64_t buffer_address, uint64_t shadow_buffer,
                                     XeHpgRtGlobalsImage out[2]) {
  if (layout.total_bytes == 0 || layout.total_bytes != 2u * layout.half_bytes || layout.mem_base_offset[0] != layout.half_bytes ||
      layout.mem_base_offset[1] != layout.total_bytes) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((buffer_address & 63u) != 0 || buffer_address >= kAddressLimit48 || layout.total_bytes > kAddressLimit48 - buffer_address) [[unlikely]]
    return XeHpgStatus::BadArgument;
  XeHpgRtGlobalsImage images[2];
  for (uint32_t half = 0; half < 2; ++half) {
    XeHpgRtGlobals g;
    g.mem_base = buffer_address + layout.mem_base_offset[half];
    g.async_stack_bytes = kRayQueryStackBytes;
    g.stacks_per_dss = kRayQueryStacksPerDss;
    g.resume_shader_table = shadow_buffer;
    g.launch[0] = g.launch[1] = g.launch[2] = 0;
    const XeHpgStatus s = encode_rt_globals(g, &images[half]);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  }
  out[0] = images[0];
  out[1] = images[1];
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ addressing

XeHpgStatus rt_async_stack_id(uint32_t dss_id, uint32_t stack_id, uint32_t stacks_per_dss, uint32_t* out) {
  if (dss_id >= kMaxDssIdBound || stacks_per_dss == 0 || stacks_per_dss > kMaxStacksPerDss || stack_id >= stacks_per_dss) [[unlikely]]
    return XeHpgStatus::BadArgument;
  *out = dss_id * stacks_per_dss + stack_id;
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_async_stack_address(const XeHpgRtGlobals& g, uint32_t dss_id, uint32_t stack_id, uint64_t* out) {
  uint32_t id = 0;
  const XeHpgStatus s = rt_async_stack_id(dss_id, stack_id, g.stacks_per_dss, &id);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *out = g.mem_base + uint64_t{id} * g.async_stack_bytes;   // < 2^21 * 2^32 + 2^48: no wrap
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_sync_stack_address(const XeHpgRtGlobals& g, uint32_t dss_id, uint32_t sync_stack_id, uint64_t* out) {
  if (dss_id >= kMaxDssIdBound || sync_stack_id >= kRayQueryStacksPerDss || g.stacks_per_dss == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t below = (uint64_t{dss_id} * g.stacks_per_dss + sync_stack_id + 1u) * kRayQueryStackBytes;
  if (below > g.mem_base) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = g.mem_base - below;
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_hot_zone_address(const XeHpgRtGlobals& g, uint32_t dss_id_bound, uint32_t dss_id, uint32_t stack_id, uint64_t* out) {
  if (dss_id_bound == 0 || dss_id_bound > kMaxDssIdBound || dss_id >= dss_id_bound) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t id = 0;
  const XeHpgStatus s = rt_async_stack_id(dss_id, stack_id, g.stacks_per_dss, &id);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint64_t zones = uint64_t{kRtHotZoneBytes} * dss_id_bound * g.stacks_per_dss;
  if (zones > g.mem_base) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = g.mem_base - zones + uint64_t{kRtHotZoneBytes} * id;
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_sw_stack_address(const XeHpgRtGlobals& g, uint32_t dss_id_bound, uint32_t dss_id, uint32_t stack_id, uint64_t* out) {
  if (dss_id_bound == 0 || dss_id_bound > kMaxDssIdBound || dss_id >= dss_id_bound) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t id = 0;
  const XeHpgStatus s = rt_async_stack_id(dss_id, stack_id, g.stacks_per_dss, &id);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint64_t hardware = uint64_t{dss_id_bound} * g.stacks_per_dss * g.async_stack_bytes;
  *out = g.mem_base + hardware + uint64_t{id} * g.sw_stack_bytes;
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ the trampoline

XeHpgStatus trace_group_shape(uint32_t height, uint32_t max_invocations, uint32_t shape[3]) {
  if (max_invocations == 0 || max_invocations > 1024u) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t x = height == 1 ? 256u : 8u;
  uint32_t y = height == 1 ? 1u : 64u;
  while (x * y > max_invocations) {   // x, y powers of two: ends at 1 x 1 at the latest
    if (y >= x) y >>= 1;
    else x >>= 1;
  }
  shape[0] = x;
  shape[1] = y;
  shape[2] = 1;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_trampoline_params(const XeHpgTrampolineParams& p, uint32_t out[8]) {
  if (p.globals_address == 0 || (p.globals_address & (kRtGlobalsAlignment - 1u)) != 0 || p.globals_address >= kAddressLimit48) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (p.raygen_record == 0 || (p.raygen_record & 7u) != 0 || p.raygen_record >= kAddressLimit48) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.local_log2[0] > 10 || p.local_log2[1] > 10 || p.local_log2[2] > 10 || p.local_log2[0] + p.local_log2[1] + p.local_log2[2] > 10)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  out[0] = static_cast<uint32_t>(p.globals_address);
  out[1] = static_cast<uint32_t>(p.globals_address >> 32);
  out[2] = static_cast<uint32_t>(p.raygen_record);
  out[3] = static_cast<uint32_t>(p.raygen_record >> 32);
  out[4] = (p.indirect ? 1u : 0u) | (uint32_t{p.local_log2[0]} << 8) | (uint32_t{p.local_log2[1]} << 16) | (uint32_t{p.local_log2[2]} << 24);
  out[5] = out[6] = out[7] = 0;
  return XeHpgStatus::Ok;
}

XeHpgStatus emit_trace_rays(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgTraceLaunch& launch) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!launch.indirect && (launch.launch[0] == 0 || launch.launch[1] == 0 || launch.launch[2] == 0)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  uint32_t shape[3] = {};
  XeHpgStatus s = trace_group_shape(launch.indirect ? 2u : launch.launch[1], launch.max_invocations, shape);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  XeHpgTrampolineParams params;
  params.globals_address = launch.globals_address;
  params.raygen_record = launch.raygen_record;
  params.indirect = launch.indirect;
  for (uint32_t a = 0; a < 3; ++a) params.local_log2[a] = static_cast<uint8_t>(__builtin_ctz(shape[a]));
  XeHpgDispatch d;
  s = encode_trampoline_params(params, d.inline_data);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  d.kernel = launch.trampoline;
  d.simd = launch.simd;
  d.emit_inline = true;
  d.indirect = launch.indirect;
  d.post_sync = launch.post_sync;
  for (uint32_t a = 0; a < 3; ++a) {
    d.local_size[a] = shape[a];
    d.group_count[a] = launch.indirect ? 0u : static_cast<uint32_t>((uint64_t{launch.launch[a]} + shape[a] - 1u) / shape[a]);
  }
  if (!launch.indirect) return emit_compute_walker(identity, w, d);
  // Indirect: the walker is built aside first so that a refused argument writes nothing, then the group counts and the walker.
  if (launch.group_counts_address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t walker[kComputeWalkerDwords] = {};
  IntelMemCommandWriter aside{ArrayView<uint32_t>(walker, kComputeWalkerDwords)};
  s = emit_compute_walker(identity, aside, d);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!w.room(kIndirectDispatchDimsDwords + kComputeWalkerDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  s = emit_indirect_dispatch_dims(w, launch.group_counts_address, false);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;   // the address is checked before the first dword
  if (!w.emit(aside.written())) [[unlikely]] return XeHpgStatus::NoSpace;   // room was checked above
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------- acceleration structure

XeHpgStatus encode_internal_node(const XeHpgInternalNode& node, XeHpgBvhBlock* out) {
  const XeHpgNodeType type = node.node_type;
  if (type != XeHpgNodeType::Internal && type != XeHpgNodeType::Instance && type != XeHpgNodeType::Procedural && type != XeHpgNodeType::Quad)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (node.child_count == 0 || node.child_count > kBvhMaxChildren) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool mixed = type == XeHpgNodeType::Internal;
  uint8_t child_byte[kBvhMaxChildren] = {};
  for (uint32_t c = 0; c < node.child_count; ++c) {
    const XeHpgBvhChild& child = node.children[c];
    const XeHpgNodeType t = child.type;
    if (mixed) {
      if (t != XeHpgNodeType::Internal && t != XeHpgNodeType::Instance && t != XeHpgNodeType::Procedural && t != XeHpgNodeType::Quad) [[unlikely]]
        return XeHpgStatus::BadArgument;
      if (child.start_primitive != 0) [[unlikely]] return XeHpgStatus::BadArgument;
    } else {
      if (t != type || child.start_primitive > 15u) [[unlikely]] return XeHpgStatus::BadArgument;
    }
    const uint8_t want = t == XeHpgNodeType::Instance ? 2u : 1u;
    const bool blocks_ok = t == XeHpgNodeType::Quad ? (child.blocks >= 1u && child.blocks <= 3u) : child.blocks == want;
    if (!blocks_ok) [[unlikely]] return XeHpgStatus::BadArgument;
    const uint32_t field = mixed ? static_cast<uint32_t>(t) : child.start_primitive;
    child_byte[c] = static_cast<uint8_t>(child.blocks | (field << 2));
  }
  XeHpgBvhBlock block;
  ArrayView<uint8_t> b = view(block);
  for (uint32_t axis = 0; axis < 3; ++axis) {
    // The node's corners on this axis: lower = the smallest minimum, top = the largest maximum.
    uint32_t lower_bits = node.children[0].box.min[axis];
    uint32_t top_bits = node.children[0].box.max[axis];
    for (uint32_t c = 0; c < node.child_count; ++c) {
      const XeHpgAabb& box = node.children[c].box;
      FloatParts p;
      if (!float_parts(box.min[axis], &p) || !float_parts(box.max[axis], &p)) [[unlikely]] return XeHpgStatus::BadArgument;
      if (float_key(box.min[axis]) > float_key(box.max[axis])) [[unlikely]] return XeHpgStatus::BadArgument;
      lower_bits = float_key(box.min[axis]) < float_key(lower_bits) ? box.min[axis] : lower_bits;
      top_bits = float_key(box.max[axis]) > float_key(top_bits) ? box.max[axis] : top_bits;
    }
    FloatParts lower, top;
    (void)float_parts(lower_bits, &lower);   // finite: checked above
    (void)float_parts(top_bits, &top);
    // The smallest exponent whose 255 cells hold the extent, with cells no finer than lower's unit in the last place. The fit is
    // monotonic in the exponent, so a binary search finds it.
    int32_t lo = lower.exponent + 8 < -128 ? -128 : lower.exponent + 8;
    int32_t hi = 127;
    if (lo > hi || quantize_ceil(top, lower, hi) > 255) [[unlikely]] return XeHpgStatus::BadArgument;
    while (lo < hi) {
      const int32_t mid = lo + (hi - lo) / 2;
      if (quantize_ceil(top, lower, mid) <= 255) hi = mid;
      else lo = mid + 1;
    }
    const int32_t exp = lo;
    put32(b, 4u * axis, lower_bits);
    put8(b, 18u + axis, static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(exp))));
    const uint32_t lower_at = 28u + 12u * axis, upper_at = lower_at + 6u;
    for (uint32_t c = 0; c < kBvhMaxChildren; ++c) {
      if (c >= node.child_count) {
        // An unused slot: lower greater than upper (lower_x = 0x80, upper_x = 0), the other axes zero.
        put8(b, lower_at + c, axis == 0 ? 0x80u : 0u);
        put8(b, upper_at + c, 0u);
        continue;
      }
      FloatParts mn, mx;
      (void)float_parts(node.children[c].box.min[axis], &mn);
      (void)float_parts(node.children[c].box.max[axis], &mx);
      put8(b, lower_at + c, clamp_byte(quantize_floor(mn, lower, exp)));
      put8(b, upper_at + c, clamp_byte(quantize_ceil(mx, lower, exp)));
    }
  }
  put32(b, 12, static_cast<uint32_t>(node.child_block_offset));
  put8(b, 16, static_cast<uint32_t>(type));
  put8(b, 17, 0);
  put8(b, 21, node.node_mask);
  for (uint32_t c = 0; c < kBvhMaxChildren; ++c)
    put8(b, 22u + c, c < node.child_count ? child_byte[c] : (mixed ? (static_cast<uint32_t>(XeHpgNodeType::Invalid) << 2) : 0u));
  *out = block;
  return XeHpgStatus::Ok;
}

bool decode_internal_child(const XeHpgBvhBlock& node, uint32_t slot, XeHpgDecodedBounds* out) {
  if (slot >= kBvhMaxChildren) [[unlikely]] return false;
  const ArrayView<const uint8_t> b(node.bytes, kBvhBlockBytes);
  if (b[28 + slot] > b[34 + slot]) return false;   // the invalid-slot marker
  for (uint32_t axis = 0; axis < 3; ++axis) {
    out->lower[axis] = get32(b, 4u * axis);
    out->exponent[axis] = static_cast<int8_t>(b[18 + axis]);
    out->lower_q[axis] = b[28 + 12 * axis + slot];
    out->upper_q[axis] = b[34 + 12 * axis + slot];
  }
  return true;
}

XeHpgStatus encode_leaf_descriptor(const XeHpgLeafDescriptor& d, uint32_t out[2]) {
  if (d.shader_index >= (1u << 24) || d.geometry_index >= (1u << 24)) [[unlikely]] return XeHpgStatus::BadArgument;
  out[0] = d.shader_index | (uint32_t{d.geometry_mask} << 24);
  out[1] = d.geometry_index | (d.disable_opacity_culling ? (1u << 29) : 0u) | (d.opaque ? (1u << 30) : 0u);   // sub-type 0
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_quad_leaf(const XeHpgQuadLeaf& leaf, XeHpgBvhBlock* out) {
  uint32_t descriptor[2] = {};
  const XeHpgStatus s = encode_leaf_descriptor(leaf.descriptor, descriptor);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (leaf.j[0] > 3 || leaf.j[1] > 3 || leaf.j[2] > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgBvhBlock block;
  ArrayView<uint8_t> b = view(block);
  put32(b, 0, descriptor[0]);
  put32(b, 4, descriptor[1]);
  put32(b, 8, leaf.primitive_index0);
  put32(b, 12, uint32_t{leaf.primitive_delta} | (uint32_t{leaf.j[0]} << 16) | (uint32_t{leaf.j[1]} << 18) | (uint32_t{leaf.j[2]} << 20) |
                   (leaf.last ? (1u << 22) : 0u));
  for (uint32_t v = 0; v < 4; ++v)
    for (uint32_t a = 0; a < 3; ++a) put32(b, 16u + 12u * v + 4u * a, leaf.vertex[v][a]);
  *out = block;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_triangle_leaf(const XeHpgLeafDescriptor& descriptor, uint32_t primitive_index, const uint32_t vertex[3][3], XeHpgBvhBlock* out) {
  XeHpgQuadLeaf leaf;
  leaf.descriptor = descriptor;
  leaf.primitive_index0 = primitive_index;
  for (uint32_t v = 0; v < 3; ++v)
    for (uint32_t a = 0; a < 3; ++a) leaf.vertex[v][a] = vertex[v][a];
  return encode_quad_leaf(leaf, out);
}

XeHpgStatus encode_procedural_leaf(const XeHpgLeafDescriptor& descriptor, ArrayView<const uint32_t> primitives, XeHpgBvhBlock* out) {
  const uint64_t n = primitives.size();
  if (n == 0 || n > kProceduralLeafMaxPrimitives) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t d[2] = {};
  const XeHpgStatus s = encode_leaf_descriptor(descriptor, d);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  XeHpgBvhBlock block;
  ArrayView<uint8_t> b = view(block);
  put32(b, 0, d[0]);
  put32(b, 4, d[1]);
  put32(b, 8, static_cast<uint32_t>(n) | (1u << (31u - static_cast<uint32_t>(n - 1u))));
  uint32_t at = 12;
  for (uint32_t index : primitives) {
    put32(b, at, index);
    at += 4;
  }
  *out = block;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_instance_leaf(const XeHpgInstanceLeaf& leaf, XeHpgBvhBlock out[2]) {
  if (leaf.hit_group_contribution >= (1u << 24)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (leaf.blas_address == 0 || (leaf.blas_address & 63u) != 0 || leaf.blas_address >= kAddressLimit48 - kBvhHeaderBytes) [[unlikely]]
    return XeHpgStatus::BadArgument;
  constexpr uint8_t kKnownFlags = kInstanceTriangleCullDisable | kInstanceFrontCounterClockwise | kInstanceForceOpaque | kInstanceForceNonOpaque;
  if ((leaf.flags & ~kKnownFlags) != 0 || (leaf.flags & (kInstanceForceOpaque | kInstanceForceNonOpaque)) ==
                                              (kInstanceForceOpaque | kInstanceForceNonOpaque)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  uint8_t flags = leaf.flags;
  if ((flags & (kInstanceForceOpaque | kInstanceForceNonOpaque)) == 0 && leaf.blas_all_opaque) flags |= kInstanceForceOpaque;
  uint8_t bytes[2 * kBvhBlockBytes] = {};
  ArrayView<uint8_t> b(bytes, sizeof(bytes));
  put32(b, 0, uint32_t{leaf.instance_mask} << 24);   // shader index unused: 0
  put32(b, 4, leaf.hit_group_contribution | (leaf.disable_opacity_culling ? (1u << 29) : 0u) | (leaf.opaque ? (1u << 30) : 0u));
  put64(b, 8, (leaf.blas_address + kBvhHeaderBytes) | (uint64_t{flags} << 48));
  for (uint32_t col = 0; col < 3; ++col)
    for (uint32_t a = 0; a < 3; ++a) {
      put32(b, 16u + 12u * col + 4u * a, leaf.world_to_object[col][a]);
      put32(b, 80u + 12u * col + 4u * a, leaf.object_to_world[col][a]);
    }
  for (uint32_t a = 0; a < 3; ++a) {
    put32(b, 52u + 4u * a, leaf.object_to_world_p[a]);
    put32(b, 116u + 4u * a, leaf.world_to_object_p[a]);
  }
  put64(b, 64, leaf.blas_address);
  put32(b, 72, leaf.instance_id);
  put32(b, 76, leaf.instance_index);
  for (uint32_t i = 0; i < kBvhBlockBytes; ++i) {
    out[0].bytes[i] = bytes[i];
    out[1].bytes[i] = bytes[kBvhBlockBytes + i];
  }
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ MemRay, MemHit

XeHpgStatus encode_mem_ray(const XeHpgMemRay& r, bool ray_query, ArrayView<uint8_t> out) {
  if (out.size() < 64u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (r.root_node >= kAddressLimit48 || r.instance_leaf >= kAddressLimit48 || r.flags >= 0x400u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!ray_query && (r.hit_group_base >= kAddressLimit48 || r.miss_record >= kAddressLimit48 || r.shader_index_multiplier > 15u)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  for (uint32_t a = 0; a < 3; ++a) {
    put32(out, 4u * a, r.origin[a]);
    put32(out, 12u + 4u * a, r.direction[a]);
  }
  put32(out, 24, r.t_near);
  put32(out, 28, r.t_far);
  put48(out, 32, r.root_node);
  put16(out, 38, r.flags);
  if (!ray_query) {
    put48(out, 40, r.hit_group_base);
    put16(out, 46, r.hit_group_stride);
    put48(out, 48, r.miss_record);
    put16(out, 54, uint32_t{r.shader_index_multiplier} << 8);
  }
  put48(out, 56, r.instance_leaf);
  put16(out, 62, r.mask);
  return XeHpgStatus::Ok;
}

XeHpgStatus decode_mem_hit(ArrayView<const uint8_t> in, XeHpgMemHit* out) {
  if (in.size() < 32u) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgMemHit h;
  h.t = get32(in, 0);
  h.u = get32(in, 4);
  h.v = get32(in, 8);
  const uint32_t d3 = get32(in, 12);
  h.primitive_delta = static_cast<uint16_t>(d3);
  h.valid = ((d3 >> 16) & 1u) != 0;
  h.leaf_type = static_cast<uint8_t>((d3 >> 17) & 7u);
  h.primitive_in_leaf = static_cast<uint8_t>((d3 >> 20) & 0xFu);
  h.bvh_level = static_cast<uint8_t>((d3 >> 24) & 7u);
  h.front_face = ((d3 >> 27) & 1u) != 0;
  h.done = ((d3 >> 28) & 1u) != 0;
  h.primitive_leaf = rt_leaf_address(get64(in, 16));
  h.instance_leaf = rt_leaf_address(get64(in, 24));
  *out = h;
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_commit_potential_hit(ArrayView<uint8_t> stack) {
  if (stack.size() < 64u) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < 32; ++i) stack[kStackCommittedHit + i] = stack[kStackPotentialHit + i];
  stack[kStackCommittedHit + 14] = static_cast<uint8_t>(stack[kStackCommittedHit + 14] | 1u);   // dword 3 bit 16: valid
  return XeHpgStatus::Ok;
}

XeHpgStatus ray_query_initialize(ArrayView<uint8_t> stack) {
  if (stack.size() < 64u) [[unlikely]] return XeHpgStatus::BadArgument;
  put32(stack, kStackCommittedHit + 12, 0);
  put32(stack, kStackPotentialHit + 12, 0);
  return XeHpgStatus::Ok;
}

XeHpgStatus ray_query_mark_done(ArrayView<uint8_t> stack) {
  if (stack.size() < 64u) [[unlikely]] return XeHpgStatus::BadArgument;
  stack[kStackPotentialHit + 15] = static_cast<uint8_t>(stack[kStackPotentialHit + 15] | 0x10u);   // dword 3 bit 28: done
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ traversal stack

XeHpgStatus decode_traversal_stack(ArrayView<const uint8_t> in, XeHpgTraversalStack* out) {
  if (in.size() < 32u) [[unlikely]] return XeHpgStatus::BadArgument;
  constexpr uint64_t k29 = (uint64_t{1} << 29) - 1u;
  const uint64_t q0 = get64(in, 0);
  const uint32_t d2 = get32(in, 8);
  XeHpgTraversalStack s;
  s.depth = static_cast<uint8_t>(q0 & 0x1Fu);
  s.restart_trail[0] = static_cast<uint32_t>((q0 >> 5) & k29);
  s.restart_trail[1] = static_cast<uint32_t>((q0 >> 34) & k29);
  s.restart_trail[2] = static_cast<uint32_t>(d2 & k29);
  s.last_child[0] = (q0 >> 63) != 0;
  for (uint32_t e = 1; e < 4; ++e) s.last_child[e] = ((d2 >> (28u + e)) & 1u) != 0;
  for (uint32_t e = 0; e < 4; ++e) {
    s.entry[e] = get32(in, 12u + 4u * e);
    s.node_info[e] = in[28 + e];
  }
  *out = s;
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_traversal_stack(const XeHpgTraversalStack& s, ArrayView<uint8_t> out) {
  constexpr uint32_t k29 = (1u << 29) - 1u;
  if (out.size() < 32u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.depth > 31u || s.restart_trail[0] > k29 || s.restart_trail[1] > k29 || s.restart_trail[2] > k29) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint64_t q0 = uint64_t{s.depth} | (uint64_t{s.restart_trail[0]} << 5) | (uint64_t{s.restart_trail[1]} << 34) |
                      (s.last_child[0] ? (uint64_t{1} << 63) : 0u);
  uint32_t d2 = s.restart_trail[2];
  for (uint32_t e = 1; e < 4; ++e) d2 |= s.last_child[e] ? (1u << (28u + e)) : 0u;
  put64(out, 0, q0);
  put32(out, 8, d2);
  for (uint32_t e = 0; e < 4; ++e) {
    put32(out, 12u + 4u * e, s.entry[e]);
    put8(out, 28u + e, s.node_info[e]);
  }
  return XeHpgStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------ messages

XeHpgStatus rt_message(XeHpgRtMessage message, uint32_t simd, XeHpgSendMessage* out) {
  if (simd != 8 && simd != 16) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgSendMessage m;
  switch (message) {
    case XeHpgRtMessage::TraceRay: m.sfid = kSfidRayTraceAccelerator; m.descriptor = 0u << 14; break;
    case XeHpgRtMessage::BindlessSpawn:
    case XeHpgRtMessage::BindlessRetire: m.sfid = kSfidBindlessThreadDispatch; m.descriptor = 1u << 14; break;
    default: return XeHpgStatus::BadArgument;
  }
  m.descriptor |= simd == 16 ? (1u << 8) : 0u;
  *out = m;
  return XeHpgStatus::Ok;
}

XeHpgStatus trace_ray_payload(uint32_t bvh_level, XeHpgTraceControl control, uint32_t stack_id, uint32_t* out) {
  const uint32_t c = static_cast<uint32_t>(control);
  if (bvh_level >= kRtMaxBvhLevels || c > 3u || stack_id > 2047u) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = bvh_level | (c << 8) | (stack_id << 16);
  return XeHpgStatus::Ok;
}

XeHpgStatus rt_first_payload(XeHpgRtMessage message, uint64_t globals_address, bool synchronous, uint32_t out[8]) {
  if (globals_address >= kAddressLimit48) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t d[8] = {};
  switch (message) {
    case XeHpgRtMessage::TraceRay:
      if ((globals_address & (kRtGlobalsAlignment - 1u)) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
      d[0] = static_cast<uint32_t>(globals_address);
      d[1] = static_cast<uint32_t>(globals_address >> 32);
      d[4] = synchronous ? 1u : 0u;
      break;
    case XeHpgRtMessage::BindlessSpawn:
      if (synchronous) [[unlikely]] return XeHpgStatus::BadArgument;
      d[0] = static_cast<uint32_t>(globals_address);
      d[1] = static_cast<uint32_t>(globals_address >> 32);
      break;
    case XeHpgRtMessage::BindlessRetire:
      if (synchronous) [[unlikely]] return XeHpgStatus::BadArgument;
      d[0] = 1u;   // release the stack ID
      break;
    default: return XeHpgStatus::BadArgument;
  }
  for (uint32_t i = 0; i < 8; ++i) out[i] = d[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus decode_hit_shader_type(uint32_t r0_dword3, XeHpgHitShader* out) {
  const uint32_t type = r0_dword3 & 0xFu;
  if (type > 3u) [[unlikely]] return XeHpgStatus::Invalid;
  *out = static_cast<XeHpgHitShader>(type);
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
