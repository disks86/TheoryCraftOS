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

// Host test of the ray tracing structures of docs/Hardware/Intel/XeHPG.md section 11.5 (IntelXeHpgRayTracing.cpp). Expected bytes and
// dwords are worked out by hand from the tables of 11.5:
//  - BINDLESS_SHADER_RECORD and the shader binding table handles with Mesa's local-argument offsets;
//  - RT_DISPATCH_GLOBALS, the scratch layout and its software-stack rounding, the ray query buffer and its two globals;
//  - the addressing formulas (DSS ID, SyncStackID, asynchronous / synchronous stacks, hot zones, software stacks);
//  - the trampoline's group shape, inline parameters and the COMPUTE_WALKER of a direct and an indirect launch;
//  - internal nodes: hand-quantized examples, then random boxes checked against an exact decode (every child inside its quantized box,
//    the bounds tight and the exponent the smallest allowed); leaves, instance leaves, MemRay, MemHit, the traversal stack (every
//    random image decodes and re-encodes to itself, every truncation refused), commit / ray query records, messages;
//  - every refusal: each argument out of its field or against a rule, and nothing written on failure.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <random>
#include <vector>

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRayTracing.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float bitsf(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint64_t le64(const uint8_t* p) { return uint64_t{le32(p)} | (uint64_t{le32(p + 4)} << 32); }

XeHpgIdentity discrete(uint16_t id = 0x56A0) {
  XeHpgIdentity out;
  if (identify(id, 8, nullptr, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

struct Batch {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Batch(uint32_t dwords) : space(dwords, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), dwords)) {}
  uint32_t operator[](uint32_t i) const { return space[i]; }
  uint32_t count() const { return static_cast<uint32_t>(w.count()); }
};

// ------------------------------------------------------------------------------------------------ records and handles

void test_records() {
  XeHpgShaderRecord r;
  r.kernel_start = 0x12340;
  r.local_argument_offset = 4;
  uint64_t v = 0;
  CHECK(encode_shader_record(r, &v) == XeHpgStatus::Ok && v == 0x12344);
  r.simd = XeHpgBtdSimd::Simd8;
  r.push_constants = true;
  CHECK(encode_shader_record(r, &v) == XeHpgStatus::Ok && v == (0x12340u | 0x10u | 0x8u | 4u));
  XeHpgShaderRecord back;
  CHECK(decode_shader_record(v, &back) == XeHpgStatus::Ok && back.kernel_start == 0x12340 && back.local_argument_offset == 4 &&
        back.push_constants && back.simd == XeHpgBtdSimd::Simd8);
  CHECK(decode_shader_record(v | 0x20, &back) == XeHpgStatus::Invalid);               // reserved bit 5
  CHECK(decode_shader_record(v | (uint64_t{1} << 32), &back) == XeHpgStatus::Invalid);   // dword 1 unused
  r.kernel_start = 0x12344;
  CHECK(encode_shader_record(r, &v) == XeHpgStatus::BadArgument);
  r.kernel_start = 0x40;
  r.local_argument_offset = 8;
  CHECK(encode_shader_record(r, &v) == XeHpgStatus::BadArgument);
  r.local_argument_offset = 0;
  r.simd = static_cast<XeHpgBtdSimd>(2);
  CHECK(encode_shader_record(r, &v) == XeHpgStatus::BadArgument);
  CHECK(local_argument_address(0x1000, 4) == 0x1020 && local_argument_address(0x1008, 3) == 0x1020);

  XeHpgShaderRef raygen{true, 0x800, XeHpgBtdSimd::Simd16};
  XeHpgSbtHandle h;
  CHECK(encode_general_handle(raygen, &h) == XeHpgStatus::Ok);
  CHECK(le64(h.bytes) == 0x804);   // offset 4: handle + 32
  for (uint32_t i = 8; i < 32; ++i) CHECK(h.bytes[i] == 0);
  CHECK(encode_general_handle(XeHpgShaderRef{}, &h) == XeHpgStatus::Ok && le64(h.bytes) == 0);   // a null miss shader

  XeHpgShaderRef closest{true, 0x1000, XeHpgBtdSimd::Simd8};
  XeHpgShaderRef any{true, 0x2000, XeHpgBtdSimd::Simd16};
  CHECK(encode_hit_group_handle(XeHpgHitGroupKind::Triangles, closest, any, &h) == XeHpgStatus::Ok);
  CHECK(le64(h.bytes) == (0x1000u | 0x10u | 4u) && le64(h.bytes + 8) == (0x2000u | 3u));
  CHECK(le64(h.bytes + 16) == 0 && le64(h.bytes + 24) == 0);
  CHECK(encode_hit_group_handle(XeHpgHitGroupKind::Triangles, closest, XeHpgShaderRef{}, &h) == XeHpgStatus::Ok && le64(h.bytes + 8) == 0);
  CHECK(encode_hit_group_handle(XeHpgHitGroupKind::Procedural, closest, XeHpgShaderRef{}, &h) == XeHpgStatus::BadArgument);
  CHECK(encode_hit_group_handle(XeHpgHitGroupKind::Procedural, XeHpgShaderRef{}, any, &h) == XeHpgStatus::Ok && le64(h.bytes) == 0 &&
        le64(h.bytes + 8) == 0x2003);
  XeHpgShaderRef bad{true, 0x1001, XeHpgBtdSimd::Simd16};
  CHECK(encode_general_handle(bad, &h) == XeHpgStatus::BadArgument);
  CHECK(encode_hit_group_handle(XeHpgHitGroupKind::Triangles, bad, any, &h) == XeHpgStatus::BadArgument);
  CHECK(encode_hit_group_handle(static_cast<XeHpgHitGroupKind>(5), closest, any, &h) == XeHpgStatus::BadArgument);
}

// ------------------------------------------------------------------------------------------------ globals and scratch

XeHpgRtGlobals sample_globals() {
  XeHpgRtGlobals g;
  g.mem_base = 0x0000123456789000ull;
  g.call_stack_handler = 0x0000400000000040ull;
  g.async_stack_bytes = 320;
  g.stacks_per_dss = 512;
  g.depth_test_less_equal = true;
  g.hit_group = {0x00007000A0000000ull, 64};
  g.miss = {0x0000000080001000ull, 32};
  g.callable = {0x0000000080002000ull, 0x1000};
  g.sw_stack_bytes = 192;
  g.launch[0] = 1920;
  g.launch[1] = 1080;
  g.launch[2] = 1;
  g.resume_shader_table = 0x0000000090000000ull;
  return g;
}

void test_globals() {
  XeHpgRtGlobalsImage img;
  XeHpgRtGlobals g = sample_globals();
  CHECK(encode_rt_globals(g, &img) == XeHpgStatus::Ok);
  const uint32_t want[20] = {0x56789000, 0x1234, 0x40, 0x4000, 5, 512, 2, 1, 0xA0000000, 0x00407000, 0x80001000, 0x00200000,
                             3, 1920, 1080, 1, 0x80002000, 0x10000000, 0x90000000, 0};
  for (uint32_t i = 0; i < 20; ++i) CHECK(img.dwords[i] == want[i]);
  CHECK(sizeof(img) == kRtGlobalsBytes);

  XeHpgRtGlobalsImage untouched;
  untouched.dwords[0] = 0x5A5A5A5A;
  XeHpgRtGlobals b = g;
  b.mem_base = uint64_t{1} << 48;
  CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument && untouched.dwords[0] == 0x5A5A5A5A);
  b = g; b.call_stack_handler = uint64_t{1} << 48; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.resume_shader_table = uint64_t{1} << 48; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.hit_group.base = uint64_t{1} << 48; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.miss.base = uint64_t{1} << 48; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.callable.base = uint64_t{1} << 48; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.async_stack_bytes = 330; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.sw_stack_bytes = 100; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.stacks_per_dss = 0; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  b = g; b.stacks_per_dss = 65536; CHECK(encode_rt_globals(b, &untouched) == XeHpgStatus::BadArgument);
  CHECK(untouched.dwords[0] == 0x5A5A5A5A);
}

void test_scratch() {
  XeHpgRtScratchLayout l;
  CHECK(plan_rt_scratch(16, 512, 100, &l) == XeHpgStatus::Ok);
  CHECK(l.stack_ids == 8192 && l.hot_zone_bytes == 131072 && l.mem_base_offset == 131072 && l.hw_stack_bytes == 320);
  CHECK(l.sw_stack_offset == 131072 + 320ull * 8192);
  CHECK(l.sw_stack_bytes == 192);   // 100 -> 128, a power of two above 64: + 64
  CHECK(l.total_bytes == l.sw_stack_offset + 192ull * 8192);
  CHECK(plan_rt_scratch(1, 1, 64, &l) == XeHpgStatus::Ok && l.sw_stack_bytes == 64);    // 64 itself stays
  CHECK(plan_rt_scratch(1, 1, 0, &l) == XeHpgStatus::Ok && l.sw_stack_bytes == 0 && l.total_bytes == 16 + 320);
  CHECK(plan_rt_scratch(1, 1, 129, &l) == XeHpgStatus::Ok && l.sw_stack_bytes == 192);   // 192: not a power of two
  CHECK(plan_rt_scratch(1, 1, 256, &l) == XeHpgStatus::Ok && l.sw_stack_bytes == 320);
  CHECK(plan_rt_scratch(32, 65535, 0xFFFFFFFFu - 127u, &l) == XeHpgStatus::Ok);
  CHECK(plan_rt_scratch(0, 1, 0, &l) == XeHpgStatus::BadArgument);
  CHECK(plan_rt_scratch(33, 1, 0, &l) == XeHpgStatus::BadArgument);
  CHECK(plan_rt_scratch(1, 0, 0, &l) == XeHpgStatus::BadArgument);
  CHECK(plan_rt_scratch(1, 65536, 0, &l) == XeHpgStatus::BadArgument);
  CHECK(plan_rt_scratch(1, 1, 0xFFFFFFFFu - 126u, &l) == XeHpgStatus::BadArgument);

  XeHpgTopology topo;
  topo.geometry_dss = 0x0F0F;   // highest DSS 11
  CHECK(rt_dss_id_bound(topo) == 12 && btd_buffer_bytes(topo, 2048) == 12 * 2048);
  CHECK(rt_dss_id_bound(XeHpgTopology{}) == 0);

  XeHpgRtGlobals g;
  CHECK(plan_rt_scratch(12, 512, 128, &l) == XeHpgStatus::Ok);
  CHECK(apply_rt_scratch(l, 512, 0x100000000ull, &g) == XeHpgStatus::Ok);
  CHECK(g.mem_base == 0x100000000ull + 16ull * 12 * 512 && g.async_stack_bytes == 320 && g.stacks_per_dss == 512 && g.sw_stack_bytes == 192);
  CHECK(apply_rt_scratch(l, 500, 0x100000000ull, &g) == XeHpgStatus::BadArgument);   // 12 * 512 is no multiple of 500
  CHECK(apply_rt_scratch(l, 512, 0x100000020ull, &g) == XeHpgStatus::BadArgument);
  CHECK(apply_rt_scratch(l, 512, (uint64_t{1} << 48) - 4096, &g) == XeHpgStatus::BadArgument);

  // Addresses: DSS 3, stack 7.
  uint64_t a = 0;
  uint32_t id = 0;
  CHECK(rt_async_stack_id(3, 7, 512, &id) == XeHpgStatus::Ok && id == 3 * 512 + 7);
  CHECK(rt_async_stack_id(3, 512, 512, &id) == XeHpgStatus::BadArgument);
  CHECK(rt_async_stack_id(32, 0, 512, &id) == XeHpgStatus::BadArgument);
  CHECK(rt_async_stack_address(g, 3, 7, &a) == XeHpgStatus::Ok && a == g.mem_base + uint64_t{id} * 320);
  CHECK(rt_hot_zone_address(g, 12, 3, 7, &a) == XeHpgStatus::Ok && a == 0x100000000ull + 16ull * id);   // hot zones start the buffer
  CHECK(rt_hot_zone_address(g, 12, 12, 7, &a) == XeHpgStatus::BadArgument);
  CHECK(rt_sw_stack_address(g, 12, 3, 7, &a) == XeHpgStatus::Ok && a == 0x100000000ull + l.sw_stack_offset + 192ull * id);
  CHECK(rt_sw_stack_address(g, 0, 0, 0, &a) == XeHpgStatus::BadArgument);
  XeHpgRtGlobals low = g;
  low.mem_base = 16;
  CHECK(rt_hot_zone_address(low, 12, 3, 7, &a) == XeHpgStatus::BadArgument);   // the zones would start below 0
}

void test_ray_query() {
  XeHpgRayQueryLayout l;
  CHECK(plan_ray_query_buffer(8, &l) == XeHpgStatus::Ok);
  CHECK(l.half_bytes == 8ull * 2048 * 256 && l.total_bytes == 2 * l.half_bytes && l.mem_base_offset[0] == l.half_bytes &&
        l.mem_base_offset[1] == l.total_bytes);
  CHECK(plan_ray_query_buffer(0, &l) == XeHpgStatus::BadArgument && plan_ray_query_buffer(33, &l) == XeHpgStatus::BadArgument);
  CHECK(plan_ray_query_buffer(8, &l) == XeHpgStatus::Ok);
  XeHpgRtGlobalsImage two[2];
  CHECK(encode_ray_query_globals(l, 0x200000000ull, 0x300000000ull, two) == XeHpgStatus::Ok);
  const uint64_t end0 = 0x200000000ull + l.half_bytes, end1 = 0x200000000ull + l.total_bytes;
  CHECK(two[0].dwords[0] == static_cast<uint32_t>(end0) && two[0].dwords[1] == static_cast<uint32_t>(end0 >> 32));
  CHECK(two[1].dwords[0] == static_cast<uint32_t>(end1) && two[1].dwords[1] == static_cast<uint32_t>(end1 >> 32));
  for (const XeHpgRtGlobalsImage& g : two) {
    CHECK(g.dwords[4] == 4 && g.dwords[5] == 2048 && g.dwords[6] == 2 && g.dwords[18] == 0 && g.dwords[19] == 3);
    CHECK(g.dwords[13] == 0 && g.dwords[14] == 0 && g.dwords[15] == 0);
  }
  CHECK(kRayQuerySecondGlobalsOffset == 128);
  CHECK(encode_ray_query_globals(l, 0x200000010ull, 0, two) == XeHpgStatus::BadArgument);
  CHECK(encode_ray_query_globals(l, (uint64_t{1} << 48) - 4096, 0, two) == XeHpgStatus::BadArgument);
  XeHpgRayQueryLayout broken = l;
  broken.mem_base_offset[1] = 0;
  CHECK(encode_ray_query_globals(broken, 0x200000000ull, 0, two) == XeHpgStatus::BadArgument);

  // Synchronous stacks: downwards from the mem base.
  XeHpgRtGlobals g;
  g.mem_base = 0x10000000;
  g.stacks_per_dss = 2048;
  uint64_t a = 0;
  CHECK(rt_sync_stack_address(g, 0, 0, &a) == XeHpgStatus::Ok && a == 0x10000000 - 256);
  CHECK(rt_sync_stack_address(g, 2, 5, &a) == XeHpgStatus::Ok && a == 0x10000000 - (2ull * 2048 + 6) * 256);
  CHECK(rt_sync_stack_address(g, 0, 2048, &a) == XeHpgStatus::BadArgument);
  g.mem_base = 255;
  CHECK(rt_sync_stack_address(g, 0, 0, &a) == XeHpgStatus::BadArgument);

  // sr0: slice 2, dual subslice 3 -> DSS 11; EU thread 5, sr0 bits 5:4 = 2, bit 8, bit 7.
  const uint32_t sr0 = (2u << 11) | (3u << 9) | (1u << 8) | (1u << 7) | (2u << 4) | 5u;
  CHECK(rt_dss_id(sr0) == 11);
  CHECK(rt_sync_stack_id(sr0, 9) == (9u | (5u << 4) | (2u << 7) | (1u << 9) | (1u << 10)));
  CHECK(rt_sync_stack_id(0, 15) == 15 && rt_sync_stack_id(0xFFFFFFFFu, 15) == 2047);
}

// ------------------------------------------------------------------------------------------------ tracing

void test_trace() {
  uint32_t s[3] = {};
  CHECK(trace_group_shape(1, 1024, s) == XeHpgStatus::Ok && s[0] == 256 && s[1] == 1 && s[2] == 1);
  CHECK(trace_group_shape(1, 64, s) == XeHpgStatus::Ok && s[0] == 64 && s[1] == 1);
  CHECK(trace_group_shape(1080, 1024, s) == XeHpgStatus::Ok && s[0] == 8 && s[1] == 64);
  CHECK(trace_group_shape(1080, 256, s) == XeHpgStatus::Ok && s[0] == 8 && s[1] == 32);
  CHECK(trace_group_shape(1080, 32, s) == XeHpgStatus::Ok && s[0] == 8 && s[1] == 4);
  CHECK(trace_group_shape(1080, 3, s) == XeHpgStatus::Ok && s[0] * s[1] <= 3 && s[0] == 2 && s[1] == 1);
  CHECK(trace_group_shape(1080, 1, s) == XeHpgStatus::Ok && s[0] == 1 && s[1] == 1);
  CHECK(trace_group_shape(8, 0, s) == XeHpgStatus::BadArgument && trace_group_shape(8, 1025, s) == XeHpgStatus::BadArgument);

  XeHpgTrampolineParams p;
  p.globals_address = 0x123456780040ull;
  p.raygen_record = 0x9000;
  p.local_log2[0] = 3;
  p.local_log2[1] = 6;
  uint32_t inl[8] = {};
  CHECK(encode_trampoline_params(p, inl) == XeHpgStatus::Ok);
  CHECK(inl[0] == 0x56780040 && inl[1] == 0x1234 && inl[2] == 0x9000 && inl[3] == 0 && inl[4] == 0x00060300 && inl[5] == 0 && inl[7] == 0);
  p.indirect = true;
  CHECK(encode_trampoline_params(p, inl) == XeHpgStatus::Ok && inl[4] == 0x00060301);
  XeHpgTrampolineParams q = p; q.globals_address = 0x1020; CHECK(encode_trampoline_params(q, inl) == XeHpgStatus::BadArgument);
  q = p; q.globals_address = 0; CHECK(encode_trampoline_params(q, inl) == XeHpgStatus::BadArgument);
  q = p; q.raygen_record = 0x9004; CHECK(encode_trampoline_params(q, inl) == XeHpgStatus::BadArgument);
  q = p; q.local_log2[2] = 2; CHECK(encode_trampoline_params(q, inl) == XeHpgStatus::BadArgument);   // 2^11 invocations

  const XeHpgIdentity g10 = discrete();
  XeHpgTraceLaunch t;
  t.trampoline.kernel_start = 0x4000;
  t.simd = 16;
  t.max_invocations = 512;
  t.globals_address = 0x100040;
  t.raygen_record = 0x200008;
  t.launch[0] = 1920;
  t.launch[1] = 1080;
  Batch b(64);
  CHECK(emit_trace_rays(g10, b.w, t) == XeHpgStatus::Ok && b.count() == 39);
  CHECK(b[0] == 0x72080025);
  CHECK((b[6] & 0x3FF) == 7 && ((b[6] >> 10) & 0x3FF) == 63);   // 8 x 64
  CHECK(b[7] == 240 && b[8] == 17 && b[9] == 1);                 // 1920 / 8, ceil(1080 / 64)
  CHECK(b[18] == 0x4000);
  CHECK(b[31] == 0x100040 && b[32] == 0 && b[33] == 0x200008 && b[34] == 0 && b[35] == 0x00060300);
  CHECK((b[23] & 0x3FF) == 32);                                  // 512 invocations / SIMD16

  // Indirect: the group counts from memory, then the walker with Indirect Parameter Enable.
  t.indirect = true;
  t.group_counts_address = 0x3000;
  Batch c(64);
  CHECK(emit_trace_rays(g10, c.w, t) == XeHpgStatus::Ok && c.count() == 12 + 39);
  CHECK(c[0] == 0x14800002 && c[1] == 0x2500 && c[2] == 0x3000 && c[4] == 0x14800002 && c[5] == 0x2504 && c[8] == 0x14800002 && c[9] == 0x2508);
  CHECK(c[12] == (0x72080025u | (1u << 10)) && c[19] == 0 && c[20] == 0 && c[21] == 0 && (c[12 + 35] & 1u) == 1u);

  // Refusals leave the batch untouched.
  XeHpgTraceLaunch bad = t;
  bad.group_counts_address = 0;
  Batch d(64);
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  bad = t;
  bad.simd = 12;   // the walker refuses it before the group counts are written
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  bad = t;
  bad.group_counts_address = 0x3002;
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  for (uint32_t room = 0; room < 12 + 39; ++room) {
    Batch e(room);
    CHECK(emit_trace_rays(g10, e.w, t) == XeHpgStatus::NoSpace && e.count() == 0);
  }
  bad = t;
  bad.indirect = false;
  bad.launch[2] = 0;
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  bad = t;
  bad.max_invocations = 0;
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  bad = t;
  bad.raygen_record = 0x200001;
  CHECK(emit_trace_rays(g10, d.w, bad) == XeHpgStatus::BadArgument && d.count() == 0);
  CHECK(emit_trace_rays(XeHpgIdentity{}, d.w, t) == XeHpgStatus::BadArgument && d.count() == 0);
}

// ------------------------------------------------------------------------------------------------ acceleration structure

XeHpgAabb box(float x0, float y0, float z0, float x1, float y1, float z1) {
  XeHpgAabb b;
  b.min[0] = fbits(x0); b.min[1] = fbits(y0); b.min[2] = fbits(z0);
  b.max[0] = fbits(x1); b.max[1] = fbits(y1); b.max[2] = fbits(z1);
  return b;
}

void test_internal_node_by_hand() {
  XeHpgInternalNode n;
  n.child_block_offset = -3;
  n.node_type = XeHpgNodeType::Internal;
  n.child_count = 2;
  n.children[0].box = box(0, 1, 1000, 1, 1.5f, 1000);
  n.children[0].type = XeHpgNodeType::Quad;
  n.children[0].blocks = 2;
  n.children[1].box = box(1, 1, 1000, 2, 1.25f, 1000);
  n.children[1].type = XeHpgNodeType::Instance;
  n.children[1].blocks = 2;
  XeHpgBvhBlock out;
  CHECK(encode_internal_node(n, &out) == XeHpgStatus::Ok);
  const uint8_t* b = out.bytes;
  CHECK(le32(b) == fbits(0) && le32(b + 4) == fbits(1) && le32(b + 8) == fbits(1000));
  CHECK(le32(b + 12) == 0xFFFFFFFDu && b[16] == 0 && b[17] == 0 && b[21] == 0xFF);
  // x: lower 0, extent 2: 2 * 2^(8 - e) <= 255 first at e = 2 (128 cells of 1/64).
  // y: lower 1.0 (ulp 2^-23: e >= -15), extent 0.5: e = 0 (cells of 1/256).
  // z: lower 1000.0 (ulp 2^-14: e >= -6), extent 0: e = -6.
  CHECK(static_cast<int8_t>(b[18]) == 2 && static_cast<int8_t>(b[19]) == 0 && static_cast<int8_t>(b[20]) == -6);
  CHECK(b[22] == (2u | (4u << 2)) && b[23] == (2u | (1u << 2)));
  for (uint32_t c = 2; c < 6; ++c) CHECK(b[22 + c] == (7u << 2));
  CHECK(b[28] == 0 && b[34] == 64 && b[29] == 64 && b[35] == 128);   // lower_x, upper_x
  CHECK(b[40] == 0 && b[46] == 128 && b[41] == 0 && b[47] == 64);    // lower_y, upper_y
  CHECK(b[52] == 0 && b[58] == 0 && b[53] == 0 && b[59] == 0);       // z: degenerate
  for (uint32_t c = 2; c < 6; ++c) CHECK(b[28 + c] == 0x80 && b[34 + c] == 0 && b[40 + c] == 0 && b[46 + c] == 0 && b[52 + c] == 0);
  XeHpgDecodedBounds d;
  CHECK(decode_internal_child(out, 1, &d) && d.lower_q[0] == 64 && d.upper_q[0] == 128 && d.exponent[0] == 2);
  CHECK(!decode_internal_child(out, 2, &d) && !decode_internal_child(out, 6, &d));

  // A leaf-typed node: the start primitive in bits 5:2, unused slots 0.
  XeHpgInternalNode leafy;
  leafy.node_type = XeHpgNodeType::Quad;
  leafy.child_count = 1;
  leafy.children[0].box = box(-1, -1, -1, 1, 1, 1);
  leafy.children[0].type = XeHpgNodeType::Quad;
  leafy.children[0].blocks = 3;
  leafy.children[0].start_primitive = 5;
  leafy.node_mask = 0x0F;
  CHECK(encode_internal_node(leafy, &out) == XeHpgStatus::Ok);
  CHECK(out.bytes[16] == 4 && out.bytes[21] == 0x0F && out.bytes[22] == (3u | (5u << 2)) && out.bytes[23] == 0);
  // lower -1 (ulp 2^-23), extent 2: e = 2, the child spans cells 0 to 128.
  CHECK(static_cast<int8_t>(out.bytes[18]) == 2 && out.bytes[28] == 0 && out.bytes[34] == 128);

  // Refusals: nothing written.
  XeHpgBvhBlock keep;
  keep.bytes[0] = 0x77;
  XeHpgInternalNode bad = n;
  bad.child_count = 0; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad.child_count = 7; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.node_type = static_cast<XeHpgNodeType>(2); CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.children[0].type = XeHpgNodeType::Invalid; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.children[0].start_primitive = 1; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.children[1].blocks = 1; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);   // instance: 2 blocks
  bad = n; bad.children[0].blocks = 4; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);   // quad: 1 to 3
  bad = n; bad.children[0].blocks = 0; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.children[0].type = XeHpgNodeType::Internal; bad.children[0].blocks = 2;
  CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = leafy; bad.children[0].type = XeHpgNodeType::Procedural; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = leafy; bad.children[0].start_primitive = 16; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  bad = n; bad.children[1].box.min[1] = 0x7FC00000u; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);   // NaN
  bad = n; bad.children[1].box.max[2] = 0x7F800000u; CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);   // infinity
  bad = n; bad.children[0].box = box(1, 1, 1, 0, 2, 2); CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);   // min > max
  bad = n; bad.children[0].box = box(-3e38f, 0, 0, 3e38f, 0, 0); CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::BadArgument);
  CHECK(keep.bytes[0] == 0x77);
  // The widest extent that fits: 255 * 2^119.
  bad = n;
  bad.child_count = 1;
  bad.children[0].box = box(0, 0, 0, ldexpf(255.0f, 119), 0, 0);
  CHECK(encode_internal_node(bad, &keep) == XeHpgStatus::Ok && static_cast<int8_t>(keep.bytes[18]) == 127 && keep.bytes[34] == 255);
}

// Random boxes on a grid of 2^-10 within +-1024: every value and sum is exact in double, so the check below is exact.
void test_internal_node_random() {
  std::mt19937 rng(1234);
  std::uniform_int_distribution<int32_t> coord(-(1 << 20), 1 << 20);
  std::uniform_int_distribution<int32_t> span(0, 1 << 14);
  std::uniform_int_distribution<int32_t> count(1, 6);
  uint32_t checked = 0;
  for (uint32_t iteration = 0; iteration < 3000; ++iteration) {
    XeHpgInternalNode n;
    n.node_type = XeHpgNodeType::Procedural;
    n.child_count = static_cast<uint32_t>(count(rng));
    const int32_t scale = (iteration % 3 == 0) ? 1 : (iteration % 3 == 1 ? 64 : 4096);   // big, medium and tiny extents
    for (uint32_t c = 0; c < n.child_count; ++c) {
      n.children[c].type = XeHpgNodeType::Procedural;
      for (uint32_t a = 0; a < 3; ++a) {
        const int32_t lo = coord(rng);
        const int32_t hi = lo + span(rng) / scale;
        n.children[c].box.min[a] = fbits(static_cast<float>(ldexp(lo, -10)));
        n.children[c].box.max[a] = fbits(static_cast<float>(ldexp(hi > (1 << 20) ? (1 << 20) : hi, -10)));
        if (bitsf(n.children[c].box.min[a]) > bitsf(n.children[c].box.max[a])) n.children[c].box.max[a] = n.children[c].box.min[a];
      }
    }
    XeHpgBvhBlock out;
    if (encode_internal_node(n, &out) != XeHpgStatus::Ok) {
      CHECK(false);
      continue;
    }
    for (uint32_t c = 0; c < n.child_count; ++c) {
      XeHpgDecodedBounds d;
      CHECK(decode_internal_child(out, c, &d));
      for (uint32_t a = 0; a < 3; ++a) {
        const double lower = bitsf(d.lower[a]);
        const double cell = ldexp(1.0, d.exponent[a] - 8);
        const double mn = bitsf(n.children[c].box.min[a]), mx = bitsf(n.children[c].box.max[a]);
        const double qlo = lower + cell * static_cast<double>(d.lower_q[a]);
        const double qhi = lower + cell * static_cast<double>(d.upper_q[a]);
        CHECK(qlo <= mn && qhi >= mx);                                       // conservative
        CHECK(d.lower_q[a] == 255 || lower + cell * static_cast<double>(d.lower_q[a] + 1) > mn);   // floor: tight
        CHECK(d.upper_q[a] == 0 || lower + cell * static_cast<double>(d.upper_q[a] - 1) < mx);     // ceil: tight
        ++checked;
      }
    }
    // The exponent is the smallest allowed: one less breaks the fit or goes finer than lower's unit in the last place.
    for (uint32_t a = 0; a < 3; ++a) {
      const int32_t e = static_cast<int8_t>(out.bytes[18 + a]);
      const double lower = bitsf(le32(out.bytes + 4 * a));
      double top = -1e30;
      for (uint32_t c = 0; c < n.child_count; ++c) top = fmax(top, static_cast<double>(bitsf(n.children[c].box.max[a])));
      int lexp = 0;
      (void)frexp(lower, &lexp);
      const int32_t ulp_exponent = lower == 0 ? -149 : lexp - 24;
      const bool finer_than_ulp = e - 1 - 8 < ulp_exponent;
      const bool too_small = ceil((top - lower) * ldexp(1.0, 8 - (e - 1))) > 255;
      CHECK(e == -128 || finer_than_ulp || too_small);
    }
  }
  CHECK(checked > 3000);
}

void test_leaves() {
  XeHpgLeafDescriptor ld;
  ld.shader_index = 0x123456;
  ld.geometry_mask = 0xA5;
  ld.geometry_index = 0x654321;
  ld.opaque = true;
  uint32_t d[2] = {};
  CHECK(encode_leaf_descriptor(ld, d) == XeHpgStatus::Ok && d[0] == 0xA5123456u && d[1] == (0x654321u | (1u << 30)));
  ld.disable_opacity_culling = true;
  CHECK(encode_leaf_descriptor(ld, d) == XeHpgStatus::Ok && d[1] == (0x654321u | (3u << 29)));
  XeHpgLeafDescriptor bad = ld; bad.shader_index = 1u << 24; CHECK(encode_leaf_descriptor(bad, d) == XeHpgStatus::BadArgument);
  bad = ld; bad.geometry_index = 1u << 24; CHECK(encode_leaf_descriptor(bad, d) == XeHpgStatus::BadArgument);

  XeHpgQuadLeaf q;
  q.descriptor.shader_index = 7;
  q.descriptor.geometry_index = 7;
  q.primitive_index0 = 100;
  q.primitive_delta = 1;
  q.j[0] = 1; q.j[1] = 3; q.j[2] = 2;
  q.last = false;
  for (uint32_t v = 0; v < 4; ++v)
    for (uint32_t a = 0; a < 3; ++a) q.vertex[v][a] = 0x1000 * v + a;
  XeHpgBvhBlock out;
  CHECK(encode_quad_leaf(q, &out) == XeHpgStatus::Ok);
  CHECK(le32(out.bytes) == 0xFF000007u && le32(out.bytes + 4) == 7 && le32(out.bytes + 8) == 100);
  CHECK(le32(out.bytes + 12) == (1u | (1u << 16) | (3u << 18) | (2u << 20)));
  for (uint32_t v = 0; v < 4; ++v)
    for (uint32_t a = 0; a < 3; ++a) CHECK(le32(out.bytes + 16 + 12 * v + 4 * a) == 0x1000 * v + a);
  q.last = true;
  CHECK(encode_quad_leaf(q, &out) == XeHpgStatus::Ok && (le32(out.bytes + 12) >> 22) == 1u);
  XeHpgQuadLeaf qb = q; qb.j[1] = 4; CHECK(encode_quad_leaf(qb, &out) == XeHpgStatus::BadArgument);

  const uint32_t tri[3][3] = {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}};
  CHECK(encode_triangle_leaf(q.descriptor, 42, tri, &out) == XeHpgStatus::Ok);
  CHECK(le32(out.bytes + 8) == 42 && le32(out.bytes + 12) == (1u << 22));
  CHECK(le32(out.bytes + 16) == 1 && le32(out.bytes + 48) == 9 && le32(out.bytes + 52) == 0 && le32(out.bytes + 60) == 0);

  const uint32_t one[1] = {55};
  CHECK(encode_procedural_leaf(q.descriptor, ArrayView<const uint32_t>(one, 1), &out) == XeHpgStatus::Ok);
  CHECK(le32(out.bytes + 8) == 0x80000001u && le32(out.bytes + 12) == 55 && le32(out.bytes + 16) == 0);
  uint32_t many[14];
  for (uint32_t i = 0; i < 14; ++i) many[i] = 1000 + i;
  CHECK(encode_procedural_leaf(q.descriptor, ArrayView<const uint32_t>(many, 3), &out) == XeHpgStatus::Ok && le32(out.bytes + 8) == (3u | (1u << 29)));
  CHECK(encode_procedural_leaf(q.descriptor, ArrayView<const uint32_t>(many, 13), &out) == XeHpgStatus::Ok);
  CHECK(le32(out.bytes + 8) == (13u | (1u << 19)) && le32(out.bytes + 60) == 1012);
  CHECK(encode_procedural_leaf(q.descriptor, ArrayView<const uint32_t>(many, 14), &out) == XeHpgStatus::BadArgument);
  CHECK(encode_procedural_leaf(q.descriptor, ArrayView<const uint32_t>(), &out) == XeHpgStatus::BadArgument);

  XeHpgInstanceLeaf in;
  in.instance_mask = 0x0F;
  in.hit_group_contribution = 0x10;
  in.opaque = true;
  in.blas_address = 0x0000ABCD00001000ull;
  in.flags = kInstanceTriangleCullDisable | kInstanceFrontCounterClockwise;
  in.blas_all_opaque = true;
  for (uint32_t c = 0; c < 3; ++c)
    for (uint32_t a = 0; a < 3; ++a) {
      in.world_to_object[c][a] = 0x100 + 3 * c + a;
      in.object_to_world[c][a] = 0x200 + 3 * c + a;
    }
  for (uint32_t a = 0; a < 3; ++a) {
    in.world_to_object_p[a] = 0x300 + a;
    in.object_to_world_p[a] = 0x400 + a;
  }
  in.instance_id = 0xCAFE;
  in.instance_index = 9;
  XeHpgBvhBlock two[2];
  CHECK(encode_instance_leaf(in, two) == XeHpgStatus::Ok);
  uint8_t all[128];
  memcpy(all, two[0].bytes, 64);
  memcpy(all + 64, two[1].bytes, 64);
  CHECK(le32(all) == 0x0F000000u && le32(all + 4) == (0x10u | (1u << 30)));
  CHECK(le64(all + 8) == (0x0000ABCD00001100ull | (uint64_t{0x07} << 48)));   // root = header + 256; force opaque added
  CHECK(le32(all + 16) == 0x100 && le32(all + 48) == 0x108 && le32(all + 52) == 0x400 && le32(all + 60) == 0x402);
  CHECK(le64(all + 64) == 0x0000ABCD00001000ull && le32(all + 72) == 0xCAFE && le32(all + 76) == 9);
  CHECK(le32(all + 80) == 0x200 && le32(all + 112) == 0x208 && le32(all + 116) == 0x300 && le32(all + 124) == 0x302);
  in.flags = kInstanceForceNonOpaque;
  CHECK(encode_instance_leaf(in, two) == XeHpgStatus::Ok && (le64(two[0].bytes + 8) >> 48) == 0x08);   // a force flag given: kept
  XeHpgInstanceLeaf ib = in; ib.flags = kInstanceForceOpaque | kInstanceForceNonOpaque; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
  ib = in; ib.flags = 0x40; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
  ib = in; ib.blas_address = 0x1010; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
  ib = in; ib.blas_address = 0; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
  ib = in; ib.blas_address = (uint64_t{1} << 48) - 256; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
  ib = in; ib.hit_group_contribution = 1u << 24; CHECK(encode_instance_leaf(ib, two) == XeHpgStatus::BadArgument);
}

// ------------------------------------------------------------------------------------------------ run-time records

void test_records_runtime() {
  XeHpgMemRay r;
  for (uint32_t a = 0; a < 3; ++a) {
    r.origin[a] = 0x10 + a;
    r.direction[a] = 0x20 + a;
  }
  r.t_near = 0x30;
  r.t_far = 0x31;
  r.root_node = 0x0000123456789100ull;
  r.flags = kRayCullBackFacing | kRaySkipProcedural;
  r.hit_group_base = 0x0000222233334444ull;
  r.hit_group_stride = 64;
  r.miss_record = 0x0000555566667777ull;
  r.shader_index_multiplier = 2;
  r.instance_leaf = 0x0000000000008000ull;
  r.mask = 0x3C;
  uint8_t m[64];
  memset(m, 0xAA, sizeof(m));
  CHECK(encode_mem_ray(r, false, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::Ok);
  CHECK(le32(m) == 0x10 && le32(m + 8) == 0x12 && le32(m + 12) == 0x20 && le32(m + 20) == 0x22 && le32(m + 24) == 0x30 && le32(m + 28) == 0x31);
  CHECK(le64(m + 32) == (0x0000123456789100ull | (uint64_t{0x210} << 48)));
  CHECK(le64(m + 40) == (0x0000222233334444ull | (uint64_t{64} << 48)));
  CHECK(le64(m + 48) == (0x0000555566667777ull | (uint64_t{0x200} << 48)));
  CHECK(le64(m + 56) == (0x8000ull | (uint64_t{0x3C} << 48)));
  memset(m, 0xAA, sizeof(m));
  CHECK(encode_mem_ray(r, true, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::Ok);
  for (uint32_t i = 40; i < 56; ++i) CHECK(m[i] == 0xAA);   // a ray query leaves bytes 40 to 55
  CHECK(le64(m + 56) == (0x8000ull | (uint64_t{0x3C} << 48)));
  XeHpgMemRay rb = r; rb.flags = 0x400; CHECK(encode_mem_ray(rb, false, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::BadArgument);
  rb = r; rb.root_node = uint64_t{1} << 48; CHECK(encode_mem_ray(rb, true, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::BadArgument);
  rb = r; rb.miss_record = uint64_t{1} << 48; CHECK(encode_mem_ray(rb, false, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::BadArgument);
  CHECK(encode_mem_ray(rb, true, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::Ok);   // the ray query form does not write it
  rb = r; rb.shader_index_multiplier = 16; CHECK(encode_mem_ray(rb, false, ArrayView<uint8_t>(m, 64)) == XeHpgStatus::BadArgument);
  CHECK(encode_mem_ray(r, false, ArrayView<uint8_t>(m, 63)) == XeHpgStatus::BadArgument);

  // MemHit as the hardware writes it.
  uint8_t h[32] = {};
  const uint32_t t = fbits(2.5f);
  memcpy(h, &t, 4);
  const uint32_t d3 = 3u | (1u << 16) | (4u << 17) | (1u << 20) | (1u << 24) | (1u << 27) | (1u << 28);
  memcpy(h + 12, &d3, 4);
  const uint64_t prim = 0x1234ull | (uint64_t{0x3FFFFF} << 42);     // the hit group half must not leak into the address
  const uint64_t inst = (uint64_t{1} << 41) | 2u;                      // bit 47 after * 64: sign-extended
  memcpy(h + 16, &prim, 8);
  memcpy(h + 24, &inst, 8);
  XeHpgMemHit hit;
  CHECK(decode_mem_hit(ArrayView<const uint8_t>(h, 32), &hit) == XeHpgStatus::Ok);
  CHECK(hit.t == t && hit.primitive_delta == 3 && hit.valid && hit.leaf_type == 4 && hit.primitive_in_leaf == 1 && hit.bvh_level == 1 &&
        hit.front_face && hit.done);
  CHECK(hit.primitive_leaf == 0x1234ull * 64 && hit.instance_leaf == 0xFFFF800000000080ull);
  for (uint32_t n = 0; n < 32; ++n) CHECK(decode_mem_hit(ArrayView<const uint8_t>(h, n), &hit) == XeHpgStatus::BadArgument);
  CHECK(rt_leaf_address(0) == 0 && rt_leaf_address(1) == 64);

  // Commit, ray query start and end on one stack.
  uint8_t stack[320];
  for (uint32_t i = 0; i < sizeof(stack); ++i) stack[i] = static_cast<uint8_t>(i);
  CHECK(rt_commit_potential_hit(ArrayView<uint8_t>(stack, 320)) == XeHpgStatus::Ok);
  for (uint32_t i = 0; i < 32; ++i) CHECK(stack[i] == static_cast<uint8_t>(i == 14 ? ((32 + i) | 1) : 32 + i));
  CHECK(ray_query_initialize(ArrayView<uint8_t>(stack, 256)) == XeHpgStatus::Ok && le32(stack + 12) == 0 && le32(stack + 44) == 0);
  CHECK(le32(stack + 8) != 0 && stack[48] == 48);
  CHECK(ray_query_mark_done(ArrayView<uint8_t>(stack, 256)) == XeHpgStatus::Ok && le32(stack + 44) == (1u << 28) && le32(stack + 12) == 0);
  CHECK(rt_commit_potential_hit(ArrayView<uint8_t>(stack, 63)) == XeHpgStatus::BadArgument);
  CHECK(ray_query_initialize(ArrayView<uint8_t>(stack, 63)) == XeHpgStatus::BadArgument);
  CHECK(ray_query_mark_done(ArrayView<uint8_t>(stack, 0)) == XeHpgStatus::BadArgument);
}

void test_traversal_stack() {
  XeHpgTraversalStack s;
  s.depth = 17;
  s.restart_trail[0] = 0x1ABCDEF1;
  s.restart_trail[1] = 0x0123456;
  s.restart_trail[2] = 0x1FFFFFFF;
  s.last_child[0] = true;
  s.last_child[2] = true;
  s.entry[0] = 0x80000005u;
  s.entry[3] = 0x7FFFFFFFu;   // -1 block
  s.node_info[1] = 0x9C;
  uint8_t b[32];
  CHECK(encode_traversal_stack(s, ArrayView<uint8_t>(b, 32)) == XeHpgStatus::Ok);
  CHECK(le64(b) == (17ull | (uint64_t{0x1ABCDEF1} << 5) | (uint64_t{0x0123456} << 34) | (uint64_t{1} << 63)));
  CHECK(le32(b + 8) == (0x1FFFFFFFu | (1u << 30)));
  CHECK(le32(b + 12) == 0x80000005u && le32(b + 24) == 0x7FFFFFFFu && b[29] == 0x9C && b[28] == 0);
  CHECK(rt_short_stack_offset(0x7FFFFFFFu) == -1 && rt_short_stack_offset(0x80000005u) == 5);
  XeHpgTraversalStack bad = s; bad.depth = 32; CHECK(encode_traversal_stack(bad, ArrayView<uint8_t>(b, 32)) == XeHpgStatus::BadArgument);
  bad = s; bad.restart_trail[1] = 1u << 29; CHECK(encode_traversal_stack(bad, ArrayView<uint8_t>(b, 32)) == XeHpgStatus::BadArgument);
  CHECK(encode_traversal_stack(s, ArrayView<uint8_t>(b, 31)) == XeHpgStatus::BadArgument);

  // Any 32 bytes decode and encode back to themselves (every bit has exactly one field), and every truncation is refused.
  std::mt19937 rng(77);
  for (uint32_t iteration = 0; iteration < 2000; ++iteration) {
    uint8_t in[32], again[32];
    for (uint8_t& x : in) x = static_cast<uint8_t>(rng());
    XeHpgTraversalStack d;
    CHECK(decode_traversal_stack(ArrayView<const uint8_t>(in, 32), &d) == XeHpgStatus::Ok);
    CHECK(encode_traversal_stack(d, ArrayView<uint8_t>(again, 32)) == XeHpgStatus::Ok && memcmp(in, again, 32) == 0);
    // A bit flip changes exactly that bit of the re-encoded image.
    const uint32_t bit = iteration % 256;
    in[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(decode_traversal_stack(ArrayView<const uint8_t>(in, 32), &d) == XeHpgStatus::Ok);
    CHECK(encode_traversal_stack(d, ArrayView<uint8_t>(again, 32)) == XeHpgStatus::Ok && memcmp(in, again, 32) == 0);
  }
  uint8_t zero[32] = {};
  XeHpgTraversalStack d;
  for (uint32_t n = 0; n < 32; ++n) CHECK(decode_traversal_stack(ArrayView<const uint8_t>(zero, n), &d) == XeHpgStatus::BadArgument);
}

void test_messages() {
  XeHpgSendMessage m;
  CHECK(rt_message(XeHpgRtMessage::TraceRay, 16, &m) == XeHpgStatus::Ok && m.sfid == 8 && m.descriptor == (1u << 8));
  CHECK(rt_message(XeHpgRtMessage::TraceRay, 8, &m) == XeHpgStatus::Ok && m.sfid == 8 && m.descriptor == 0);
  CHECK(rt_message(XeHpgRtMessage::BindlessSpawn, 16, &m) == XeHpgStatus::Ok && m.sfid == 7 && m.descriptor == ((1u << 14) | (1u << 8)));
  CHECK(rt_message(XeHpgRtMessage::BindlessRetire, 8, &m) == XeHpgStatus::Ok && m.sfid == 7 && m.descriptor == (1u << 14));
  CHECK(rt_message(XeHpgRtMessage::TraceRay, 32, &m) == XeHpgStatus::BadArgument);
  CHECK(rt_message(static_cast<XeHpgRtMessage>(9), 16, &m) == XeHpgStatus::BadArgument);

  uint32_t p = 0;
  CHECK(trace_ray_payload(1, XeHpgTraceControl::Commit, 2047, &p) == XeHpgStatus::Ok && p == (1u | (2u << 8) | (2047u << 16)));
  CHECK(trace_ray_payload(0, XeHpgTraceControl::Initial, 0, &p) == XeHpgStatus::Ok && p == 0);
  CHECK(trace_ray_payload(2, XeHpgTraceControl::Initial, 0, &p) == XeHpgStatus::BadArgument);
  CHECK(trace_ray_payload(0, XeHpgTraceControl::Initial, 2048, &p) == XeHpgStatus::BadArgument);
  CHECK(trace_ray_payload(0, static_cast<XeHpgTraceControl>(5), 0, &p) == XeHpgStatus::BadArgument);   // "none": illegal

  uint32_t r[8];
  CHECK(rt_first_payload(XeHpgRtMessage::TraceRay, 0x0000123400000040ull, true, r) == XeHpgStatus::Ok);
  CHECK(r[0] == 0x40 && r[1] == 0x1234 && r[2] == 0 && r[3] == 0 && r[4] == 1 && r[7] == 0);
  CHECK(rt_first_payload(XeHpgRtMessage::TraceRay, 0x40, false, r) == XeHpgStatus::Ok && r[4] == 0);
  CHECK(rt_first_payload(XeHpgRtMessage::TraceRay, 0x48, false, r) == XeHpgStatus::BadArgument);
  CHECK(rt_first_payload(XeHpgRtMessage::BindlessSpawn, 0x0000123400000048ull, false, r) == XeHpgStatus::Ok && r[0] == 0x48 && r[1] == 0x1234);
  CHECK(rt_first_payload(XeHpgRtMessage::BindlessRetire, 0x48, false, r) == XeHpgStatus::Ok && r[0] == 1 && r[1] == 0);
  CHECK(rt_first_payload(XeHpgRtMessage::BindlessSpawn, 0x48, true, r) == XeHpgStatus::BadArgument);
  CHECK(rt_first_payload(XeHpgRtMessage::TraceRay, uint64_t{1} << 48, false, r) == XeHpgStatus::BadArgument);

  XeHpgHitShader type;
  CHECK(decode_hit_shader_type(0xFFFFFFF3u, &type) == XeHpgStatus::Ok && type == XeHpgHitShader::Intersection);
  CHECK(decode_hit_shader_type(1, &type) == XeHpgStatus::Ok && type == XeHpgHitShader::ClosestHit);
  CHECK(decode_hit_shader_type(4, &type) == XeHpgStatus::Invalid);
}

}  // namespace

int main() {
  test_records();
  test_globals();
  test_scratch();
  test_ray_query();
  test_trace();
  test_internal_node_by_hand();
  test_internal_node_random();
  test_leaves();
  test_records_runtime();
  test_traversal_stack();
  test_messages();
  if (g_failed != 0) {
    printf("IntelXeHpgRayTracingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgRayTracingTest: all passed\n");
  return 0;
}
