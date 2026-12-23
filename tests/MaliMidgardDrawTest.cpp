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

// Host test: the shader jobs, attributes and render-pass chains of docs/Hardware/Arm/MaliMidgard.md 10.3, 11.1 to 11.4 (MaliMidgardDraw,
// MaliMidgardAttributes, MaliMidgardChain): the padded encoding and the padded vertex count, invocation packing for compute and vertex work,
// the job task split, golden Draw and Primitive words, whole compute/vertex/tiler jobs and payloads that leave the header alone, attribute
// records, the 64-byte alignment rule, the instanced buffer types with the NPOT magic numbers worked by hand, the vertex and instance ID
// records, special inputs, the seven chain rules with a walk of the finished chain, and every refusal (bad values, full arenas, misaligned
// addresses) leaving the output untouched.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardAttributes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDraw.hpp"

using namespace hardware::mali_midgard;
namespace jt = hardware::mali_midgard::desc::enums::JobType;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static void test_padded() {
  CHECK(draw::encode_padded(1).value() == 0x00);
  CHECK(draw::encode_padded(3).value() == 0x20);
  CHECK(draw::encode_padded(12).value() == 0x22);   // 3 << 2
  CHECK(draw::encode_padded(9).value() == 0x80);    // odd 4
  CHECK(draw::encode_padded(15).value() == 0xE0);
  CHECK(draw::encode_padded(0x8000'0000u).value() == 31);
  CHECK(!draw::encode_padded(0).has_value());
  CHECK(!draw::encode_padded(17).has_value());     // 17 = 2 * 8 + 1: odd does not fit 3 bits
  for (uint32_t v = 1; v < 5000; ++v) {
    const Optional<uint8_t> e = draw::encode_padded(v);
    if (e.has_value()) CHECK(draw::decode_padded(e.value()) == v);
  }
  // The padded vertex count (11.3).
  for (uint32_t v = 0; v < 10; ++v) CHECK(draw::padded_vertex_count(v) == v);
  CHECK(draw::padded_vertex_count(11) == 12 && draw::padded_vertex_count(19) == 20 && draw::padded_vertex_count(16) == 16);
  CHECK(draw::padded_vertex_count(20) == 24);     // nibble 0b1010: 3 << (1 + 2)
  CHECK(draw::padded_vertex_count(33) == 36);     // nibble 8: 9 << 2
  CHECK(draw::padded_vertex_count(36) == 40);     // nibble 9: 5 << 3
  CHECK(draw::padded_vertex_count(100) == 112);   // nibble 12: 7 << 4
  CHECK(draw::padded_vertex_count(120) == 128);   // nibble 15: 1 << 7
  for (uint32_t v = 1; v < 200000; v += 7) {
    const uint32_t p = draw::padded_vertex_count(v);
    CHECK(p >= v && p < 2 * v + 2 && draw::encode_padded(p).has_value());
  }
  CHECK(draw::padded_vertex_count(0xFFFF'FFFFu) == 0);   // 1 << 32 does not fit
}

static void test_invocation() {
  const Optional<draw::Invocation> inv = draw::compute_invocation(4, 4, 1, 8, 2, 3);
  CHECK(inv.has_value());
  const draw::Invocation& i = inv.value();
  CHECK(i.invocations == (3u | 3u << 2 | 7u << 4 | 1u << 7 | 2u << 8));
  CHECK(i.size_y_shift == 2 && i.size_z_shift == 4 && i.workgroups_x_shift == 4 && i.workgroups_y_shift == 7 && i.workgroups_z_shift == 8);
  CHECK(i.thread_group_split == 4);
  uint32_t w[2] = {0xDEAD, 0xBEEF};
  CHECK(draw::encode_invocation(Words(w, 2), i));
  CHECK(w[0] == 0x2FF && w[1] == (2u | 4u << 5 | 4u << 10 | 7u << 16 | 8u << 22 | 4u << 28));
  draw::Invocation back;
  CHECK(draw::decode_invocation(ConstWords(w, 2), &back) && back.invocations == i.invocations && back.workgroups_y_shift == 7);
  CHECK(!draw::decode_invocation(ConstWords(w, 1), &back));
  CHECK(!draw::encode_invocation(Words(w, 1), i));
  CHECK(!draw::compute_invocation(0, 1, 1, 1, 1, 1).has_value());
  CHECK(!draw::compute_invocation(1, 1, 1, 65536, 65536, 2).has_value());   // 33 bits
  CHECK(draw::compute_invocation(1, 1, 1, 65536, 65536, 1).has_value());    // exactly 32
  // Vertex work.
  const draw::Invocation v = draw::vertex_invocation(3, 1).value();
  CHECK(v.invocations == 2 && v.workgroups_z_shift == 32 && v.thread_group_split == 2 && v.size_y_shift == 0 && v.workgroups_x_shift == 0);
  CHECK(draw::encode_invocation(Words(w, 2), v) && w[1] == (32u << 22 | 2u << 28));
  const draw::Invocation vi = draw::vertex_invocation(20, 5).value();   // padded 24
  CHECK(vi.invocations == (23u | 4u << 5) && vi.workgroups_y_shift == 0 && vi.workgroups_z_shift == 5 && vi.thread_group_split == 2);
  CHECK(!draw::vertex_invocation(0, 1).has_value());
  // Job task split.
  CHECK(draw::compute_job_task_split(8, 8, 1).value() == 9);
  CHECK(draw::compute_job_task_split(1, 1, 1).value() == 3);
  CHECK(draw::compute_job_task_split(256, 1, 1).value() == 11);
  CHECK(!draw::compute_job_task_split(65535, 1, 1).has_value());
  CHECK(!draw::compute_job_task_split(0, 1, 1).has_value());
}

static draw::DrawDescriptor sample_draw(uint8_t architecture) {
  draw::DrawDescriptor d;
  d.cull_back_face = true;
  d.instance_size = 12;
  d.offset_start = -3;
  d.position = 0x0400'0000;
  d.state = 0x0300'0040;
  d.attribute_buffers = 0x0300'0100;
  d.attributes = 0x0300'0208;
  d.varying_buffers = 0x0300'0300;
  d.varyings = 0x0300'0400;
  d.uniform_buffers = 0x0300'0508;
  d.push_uniforms = 0x0300'0610;
  d.textures = 0x0300'0708;
  d.samplers = 0x0300'0820;
  d.viewport = 0x0300'0920;
  d.thread_storage = architecture == 4 ? 0x0500'0000 : 0x0500'0000 | 0x5;
  return d;
}

static void test_draw() {
  uint32_t w[draw::kDrawWords];
  memset(w, 0xFF, sizeof(w));
  const draw::DrawDescriptor d = sample_draw(5);
  CHECK(draw::encode_draw(Words(w, draw::kDrawWords), 5, d));
  CHECK(w[0] == (7u | 1u << 7 | 0x22u << 16 | 0x00u << 24));
  CHECK(w[1] == 0xFFFFFFFD && w[2] == 0 && w[3] == 0);
  CHECK(w[4] == 0x0400'0000 && w[5] == 0);
  CHECK(w[14] == 0x0300'0040 && w[16] == 0x0300'0100 && w[18] == 0x0300'0208 && w[28] == 0x0500'0005 && w[29] == 0);
  CHECK(w[6] == 0x0300'0508 && w[8] == 0x0300'0708 && w[10] == 0x0300'0820 && w[12] == 0x0300'0610 && w[24] == 0x0300'0920);
  // Refusals leave the view as it was.
  uint32_t before[draw::kDrawWords];
  memcpy(before, w, sizeof(w));
  draw::DrawDescriptor bad = d;
  bad.state = 0x0300'0020;   // RSD not 64-byte aligned
  CHECK(!draw::encode_draw(Words(w, draw::kDrawWords), 5, bad));
  bad = d;
  bad.instance_size = 17;   // no padded form
  CHECK(!draw::encode_draw(Words(w, draw::kDrawWords), 5, bad));
  bad = d;
  bad.occlusion_mode = desc::enums::OcclusionMode::kCounter;   // without a counter address
  CHECK(!draw::encode_draw(Words(w, draw::kDrawWords), 5, bad));
  bad.occlusion = 0x0600'0000;
  CHECK(draw::valid_draw(5, bad));
  bad = d;
  bad.thread_storage = 0x0500'0000;   // v5 needs the MFBD tag
  CHECK(!draw::encode_draw(Words(w, draw::kDrawWords), 5, bad));
  bad = d;
  bad.exclude_filtered_perf_counters = true;
  CHECK(!draw::valid_draw(4, bad));
  CHECK(!draw::valid_draw(6, d));
  CHECK(!draw::encode_draw(Words(w, draw::kDrawWords - 1), 5, d));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
  // v4 needs the SFBD itself, 64-byte aligned.
  CHECK(draw::valid_draw(4, sample_draw(4)) && !draw::valid_draw(4, sample_draw(5)));
  // v5's extra bit.
  bad = d;
  bad.exclude_filtered_perf_counters = true;
  CHECK(draw::encode_draw(Words(w, draw::kDrawWords), 5, bad) && (w[0] & (1u << 9)) != 0);
}

static void test_primitive() {
  draw::PrimitiveState p;
  p.draw_mode = desc::enums::DrawMode::kTriangles;
  p.index_type = desc::enums::IndexType::kUint16;
  p.index_count = 6;
  p.indices = 0x0100'0002;
  p.base_vertex_offset = -1;
  uint32_t w[6];
  memset(w, 0xAA, sizeof(w));
  CHECK(draw::encode_primitive(Words(w, 6), p));
  CHECK(w[0] == (8u | 2u << 8 | 1u << 15 | 1u << 16 | 1u << 17 | 6u << 26));
  CHECK(w[1] == 0xFFFFFFFF && w[2] == 0 && w[3] == 5 && w[4] == 0x0100'0002 && w[5] == 0);
  // Lines: the provoking-vertex bit is always 1.
  p.draw_mode = desc::enums::DrawMode::kLineStrip;
  p.first_provoking_vertex = false;
  CHECK(draw::encode_primitive(Words(w, 6), p) && (w[0] & (1u << 15)) != 0);
  p.draw_mode = desc::enums::DrawMode::kTriangles;
  CHECK(draw::encode_primitive(Words(w, 6), p) && (w[0] & (1u << 15)) == 0);
  // Explicit restart.
  p.primitive_restart = desc::enums::PrimitiveRestart::kExplicit;
  p.primitive_restart_index = 0xFFFE;
  CHECK(draw::encode_primitive(Words(w, 6), p) && w[2] == 0xFFFE && ((w[0] >> 19) & 3) == 3);
  // Refusals.
  uint32_t before[6];
  memcpy(before, w, sizeof(w));
  draw::PrimitiveState bad = p;
  bad.indices = 0x0100'0003;   // not aligned to 16-bit indices
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad = p;
  bad.index_type = desc::enums::IndexType::kNone;   // indices without a type
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad.indices = 0;   // restart needs indices
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad = p;
  bad.index_count = 0;
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad = p;
  bad.draw_mode = 7;   // not a Draw Mode value
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad = p;
  bad.primitive_restart = desc::enums::PrimitiveRestart::kImplicit;   // an index with implicit restart
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  bad = p;
  bad.point_size_array_format = desc::enums::PointSizeArrayFormat::kFp16;   // point sizes on triangles
  CHECK(!draw::encode_primitive(Words(w, 6), bad));
  CHECK(!draw::encode_primitive(Words(w, 5), p));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
}

static void test_jobs() {
  // A tiler job: header and every section in place.
  uint32_t job[draw::kTilerJobWords];
  memset(job, 0xEE, sizeof(job));
  draw::PrimitiveState p;
  p.draw_mode = desc::enums::DrawMode::kPoints;
  p.index_count = 3;
  p.point_size_array_format = desc::enums::PointSizeArrayFormat::kFp16;
  draw::PrimitiveSize size;
  size.size_array = 0x0700'0000;
  const draw::Invocation inv = draw::vertex_invocation(3, 1).value();
  jobs::JobHeader h;
  h.index = 3;
  h.dependency1 = 1;
  h.dependency2 = 2;
  CHECK(draw::encode_tiler_job(Words(job, draw::kTilerJobWords), 5, h, inv, p, sample_draw(5), size));
  jobs::JobHeader back;
  CHECK(jobs::decode_header(ConstWords(job, 8), &back) && back.type == jt::kTiler && back.index == 3 && back.dependency2 == 2);
  CHECK(job[8] == 2 && job[10] == (1u | 2u << 11 | 1u << 15 | 1u << 16 | 1u << 17 | 6u << 26) && job[13] == 2);
  CHECK(job[16] == (7u | 1u << 7 | 0x22u << 16) && job[46] == 0x0700'0000 && job[47] == 0);
  // The fixed point size.
  p.point_size_array_format = 0;
  size.size_array = 0;
  CHECK(draw::encode_tiler_job(Words(job, draw::kTilerJobWords), 5, h, inv, p, sample_draw(5), size) && job[46] == 0x3F800000);
  // A point-size array without the FP16 format, a tiler job without position, a short view: refused.
  size.size_array = 0x0700'0000;
  CHECK(!draw::encode_tiler_job(Words(job, draw::kTilerJobWords), 5, h, inv, p, sample_draw(5), size));
  size.size_array = 0;
  draw::DrawDescriptor no_position = sample_draw(5);
  no_position.position = 0;
  CHECK(!draw::encode_tiler_job(Words(job, draw::kTilerJobWords), 5, h, inv, p, no_position, size));
  CHECK(!draw::encode_tiler_job(Words(job, draw::kTilerJobWords - 1), 5, h, inv, p, sample_draw(5), size));

  // Payload encoders leave the header alone.
  uint32_t marked[draw::kComputeJobWordsV4];
  for (uint32_t i = 0; i < draw::kComputeJobWordsV4; ++i) marked[i] = 0xC0DE0000u + i;
  CHECK(draw::encode_shader_job_payload(Words(marked, draw::kComputeJobWordsV4), 4, inv, draw::kVertexJobTaskSplit, sample_draw(4)));
  for (uint32_t i = 0; i < 8; ++i) CHECK(marked[i] == 0xC0DE0000u + i);
  CHECK(marked[10] == 5u << 26 && marked[11] == 0 && marked[46] == 0 && marked[47] == 0);   // v4 padding written as zero
  // Compute: type 4, barrier, the task split, 46 words on v5.
  uint32_t compute[draw::kComputeJobWordsV5 + 2];
  memset(compute, 0x55, sizeof(compute));
  const draw::Invocation ci = draw::compute_invocation(8, 8, 1, 4, 4, 1).value();
  jobs::JobHeader ch;
  ch.index = 1;
  CHECK(draw::encode_compute_job(Words(compute, draw::kComputeJobWordsV5), 5, ch, ci, draw::compute_job_task_split(8, 8, 1).value(),
                                 sample_draw(5)));
  CHECK(jobs::decode_header(ConstWords(compute, 8), &back) && back.type == jt::kCompute && back.barrier);
  CHECK(compute[10] == 9u << 26 && compute[46] == 0x55555555);   // nothing past 184 bytes on v5
  CHECK(!draw::encode_compute_job(Words(compute, draw::kComputeJobWordsV4 - 1), 4, ch, ci, 9, sample_draw(4)));   // v4 needs 192 bytes
  CHECK(!draw::encode_compute_job(Words(compute, draw::kComputeJobWordsV5), 5, ch, ci, 16, sample_draw(5)));   // split above 4 bits
  // Vertex: type 5, split 5.
  CHECK(draw::encode_vertex_job(Words(compute, draw::kComputeJobWordsV5), 5, ch, inv, sample_draw(5)));
  CHECK(jobs::decode_header(ConstWords(compute, 8), &back) && back.type == jt::kVertex && !back.barrier && compute[10] == 5u << 26);
  jobs::JobHeader bad_header;
  bad_header.index = 1;
  bad_header.dependency1 = 1;   // depends on itself
  CHECK(!draw::encode_vertex_job(Words(compute, draw::kComputeJobWordsV5), 5, bad_header, inv, sample_draw(5)));
}

static void test_attributes() {
  uint32_t w[8];
  memset(w, 0xFF, sizeof(w));
  CHECK(attributes::encode_record(Words(w, 2), attributes::Record{3, 0x12345, -4}));
  CHECK(w[0] == (3u | 1u << 9 | 0x12345u << 10) && w[1] == 0xFFFFFFFC);
  CHECK(!attributes::encode_record(Words(w, 2), attributes::Record{512, 0, 0}));
  CHECK(!attributes::encode_record(Words(w, 2), attributes::Record{0, 1u << 22, 0}));
  CHECK(!attributes::encode_record(Words(w, 1), attributes::Record{0, 0, 0}));

  const attributes::AlignedBuffer a = attributes::align_buffer(0x1000'0028, 100).value();
  CHECK(a.pointer == 0x1000'0000 && a.size == 140 && a.offset_adjust == 40);
  CHECK(!attributes::align_buffer(0x1000'0028, 0xFFFF'FFF0u).has_value());
  CHECK(!attributes::align_buffer(uint64_t{1} << 48, 4).has_value());

  attributes::Buffer b;
  b.address = 0x1000'0028;
  b.stride = 12;
  b.size = 100;
  attributes::BufferEncoding e;
  // Not instanced.
  CHECK(attributes::encode_buffer(Words(w, 8), 0, b, false, 0, &e) && e.records == 1 && e.offset_adjust == 40);
  CHECK(w[0] == 0x1000'0001 && w[1] == 0 && w[2] == 12 && w[3] == 140);
  b.rate = attributes::Rate::kPerInstance;
  CHECK(attributes::encode_buffer(Words(w, 8), 0, b, false, 0, &e) && w[2] == 0);
  // Instanced per vertex: 1D modulus, divisor = the padded count 24 (3 << 3).
  b.rate = attributes::Rate::kPerVertex;
  CHECK(attributes::encode_buffer(Words(w, 8), 1, b, true, 24, &e) && (w[0] & 0x3F) == 3 && w[1] == 0x23u << 24 && w[2] == 12);
  // Per instance, POT: 8 x 2 = 16.
  b.rate = attributes::Rate::kPerInstance;
  b.divisor = 2;
  CHECK(attributes::encode_buffer(Words(w, 8), 1, b, true, 8, &e) && (w[0] & 0x3F) == 2 && w[1] == 4u << 24 && e.records == 1);
  // Per instance, NPOT: 12 x 1 = 12 -> r 3, numerator 715827883, E 0 (worked by hand from 11.3).
  b.divisor = 1;
  memset(w, 0xFF, sizeof(w));
  CHECK(attributes::encode_buffer(Words(w, 8), 2, b, true, 12, &e) && e.records == 2);
  CHECK((w[0] & 0x3F) == 4 && w[1] == 3u << 24);
  CHECK(w[4] == 32 && w[5] == 715827883u && w[6] == 0 && w[7] == 1);
  CHECK(!attributes::encode_buffer(Words(w, 8), 3, b, true, 12, &e));   // continuation records at even indices only
  CHECK(!attributes::encode_buffer(Words(w, 4), 2, b, true, 12, &e));   // no room for the continuation
  // Divisor 0: every instance reads element 0.
  b.divisor = 0;
  CHECK(attributes::encode_buffer(Words(w, 8), 1, b, true, 12, &e) && (w[0] & 0x3F) == 1 && w[2] == 0);
  b.divisor = 0x8000'0000u;   // padded x divisor beyond 32 bits
  CHECK(!attributes::encode_buffer(Words(w, 8), 0, b, true, 12, &e));
  b.address = 0;
  CHECK(!attributes::encode_buffer(Words(w, 8), 0, b, false, 0, &e));

  // NPOT with E = 1: d = 7 -> r 2, numerator 306783378.
  const attributes::NpotDivisor n7 = attributes::npot_divisor(7).value();
  CHECK(n7.r == 2 && n7.numerator == 306783378u && n7.e == 1);
  CHECK(!attributes::npot_divisor(8).has_value() && !attributes::npot_divisor(2).has_value());
  // The magic number approximates 2^(32 + r) / d for every d.
  for (uint32_t d = 3; d < 100000; d += 3) {
    if ((d & (d - 1)) == 0) continue;
    const attributes::NpotDivisor n = attributes::npot_divisor(d).value();
    const uint64_t fi = uint64_t{n.numerator} + (uint64_t{1} << 31);
    const uint64_t target = uint64_t{1} << (32 + n.r);
    CHECK(fi * d + d >= target && fi * d <= target + d);
  }

  // Vertex ID.
  CHECK(attributes::encode_vertex_id(Words(w, 4), true, 24) && w[0] == 34 && w[1] == (3u << 24 | 1u << 29));
  CHECK(attributes::encode_vertex_id(Words(w, 4), false, 0) && w[1] == 0x9F00'0000u && w[3] == 0);
  CHECK(!attributes::encode_vertex_id(Words(w, 4), true, 17));
  // Instance ID.
  CHECK(attributes::encode_instance_id(Words(w, 4), false, 0) && w[0] == 36 && w[1] == 0x3F00'0000u && w[2] == 0x7FFF'FFFFu);
  CHECK(attributes::encode_instance_id(Words(w, 4), true, 1) && w[2] == 0x7FFF'FFFFu);
  CHECK(attributes::encode_instance_id(Words(w, 4), true, 16) && w[1] == 3u << 24 && w[2] == 0);
  CHECK(attributes::encode_instance_id(Words(w, 4), true, 12) && w[1] == 3u << 24 && w[2] == 715827883u);
  CHECK(!attributes::encode_instance_id(Words(w, 3), true, 12));
  // Special inputs.
  CHECK(attributes::encode_special_input(Words(w, 4), attributes::SpecialInput::kPointCoord, true) && w[0] == 97 && w[1] == 0);
  CHECK(attributes::encode_special_input(Words(w, 4), attributes::SpecialInput::kPointCoord) && w[0] == 33);
  CHECK(attributes::encode_special_input(Words(w, 4), attributes::SpecialInput::kFrontFacing) && w[0] == 38);
  CHECK(attributes::encode_special_input(Words(w, 4), attributes::SpecialInput::kFragCoord) && w[0] == 37);
  // Varyings.
  CHECK(attributes::varying_buffer_bytes(100, attributes::kPositionStride).value() == 1600);
  CHECK(!attributes::varying_buffer_bytes(0x1000'0000u, 16).has_value() && !attributes::varying_buffer_bytes(0, 16).has_value());
  CHECK(attributes::encode_varying_buffer(Words(w, 4), 0x0800'0040, 2, 200) && w[0] == 0x0800'0041 && w[2] == 2 && w[3] == 200);
  CHECK(!attributes::encode_varying_buffer(Words(w, 4), 0x0800'0020, 2, 200));
  CHECK(!attributes::encode_varying_buffer(Words(w, 4), 0x0800'0040, 0, 200));
}

static void test_chain() {
  static uint32_t arena[1024];
  memset(arena, 0, sizeof(arena));
  const uint64_t va = 0x0400'0000;
  chain::ChainBuilder builder(Words(arena, 1024), va);
  chain::Job v1, t1, c, v2, t2;
  CHECK(builder.add_draw(draw::kComputeJobWordsV5, draw::kTilerJobWords, &v1, &t1));
  CHECK(v1.index == 1 && t1.index == 3 && builder.write_value_index() == 2 && v1.va == va && t1.va == va + 192);
  CHECK(builder.add_compute(draw::kComputeJobWordsV5, &c) && c.index == 4);
  CHECK(builder.add_draw(draw::kComputeJobWordsV5, draw::kTilerJobWords, &v2, &t2) && v2.index == 5 && t2.index == 6);
  // The caller encodes payloads; finish() must keep them.
  t2.words[20] = 0x1234'5678;
  uint64_t head = 0;
  const uint64_t polygon_list = 0x0900'0000;
  CHECK(builder.finish(polygon_list, &head));
  CHECK(t2.words[20] == 0x1234'5678);
  CHECK(head == va + 5 * 192);   // the write-value job after the five jobs
  // Walk the chain from its head.
  struct Expect {
    uint32_t type;
    uint16_t index, dep1, dep2;
    bool barrier;
  };
  const Expect expect[6] = {{jt::kWriteValue, 2, 0, 0, false}, {jt::kVertex, 1, 0, 0, false}, {jt::kTiler, 3, 1, 2, false},
                            {jt::kCompute, 4, 0, 0, true},     {jt::kVertex, 5, 0, 0, false}, {jt::kTiler, 6, 5, 3, false}};
  uint64_t at = head;
  for (const Expect& x : expect) {
    CHECK(at >= va && at < va + sizeof(arena));
    if (at < va || at >= va + sizeof(arena)) break;
    const uint32_t offset = static_cast<uint32_t>((at - va) / 4);
    jobs::JobHeader h;
    CHECK(jobs::decode_header(ConstWords(arena + offset, 8), &h));
    CHECK(h.type == x.type && h.index == x.index && h.dependency1 == x.dep1 && h.dependency2 == x.dep2 && h.barrier == x.barrier);
    if (x.type == jt::kWriteValue) CHECK(arena[offset + 8] == polygon_list && arena[offset + 9] == 0 && arena[offset + 10] == 3);
    at = h.next;
  }
  CHECK(at == 0);
  CHECK(!builder.finish(polygon_list, &head));   // once only
  chain::Job extra;
  CHECK(!builder.add_compute(16, &extra));

  // A compute-only chain: no write-value job, finish(0) is fine.
  chain::ChainBuilder compute_only(Words(arena, 96), va);
  CHECK(compute_only.add_compute(draw::kComputeJobWordsV5, &c) && compute_only.add_compute(draw::kComputeJobWordsV5, &c));
  CHECK(compute_only.finish(0, &head) && head == va && !compute_only.has_tiler());
  jobs::JobHeader h;
  CHECK(jobs::decode_header(ConstWords(arena, 8), &h) && h.next == va + 192 && h.barrier && h.index == 1);
  CHECK(jobs::decode_header(ConstWords(arena + 48, 8), &h) && h.next == 0 && h.index == 2);

  // Room for the draw but not the write-value job: refused and nothing changed.
  chain::ChainBuilder small(Words(arena, 96), va);
  CHECK(!small.add_draw(draw::kComputeJobWordsV5, draw::kTilerJobWords, &v1, &t1) && small.job_count() == 0);
  // Room for draw + write-value exactly: a later compute job may not take the write-value block.
  chain::ChainBuilder exact(Words(arena, 112), va);
  CHECK(exact.add_draw(draw::kComputeJobWordsV5, draw::kTilerJobWords, &v1, &t1));
  CHECK(!exact.add_compute(16, &c) && exact.job_count() == 2);
  CHECK(!exact.finish(0, &head));                 // a tiler chain needs the polygon list
  CHECK(!exact.finish(polygon_list + 4, &head));   // 8-byte aligned
  CHECK(exact.finish(polygon_list, &head) && head == va + 96 * 4);
  // Empty chains, misaligned arenas, too-small jobs.
  chain::ChainBuilder empty(Words(arena, 64), va);
  CHECK(!empty.finish(polygon_list, &head));
  CHECK(!empty.add_compute(7, &c));
  chain::ChainBuilder misaligned(Words(arena, 64), va + 32);
  CHECK(!misaligned.add_compute(16, &c));

  // The fragment chain.
  uint32_t fragment[jobs::kFragmentJobWordsV5];
  jobs::FragmentJob f;
  f.header.index = 9;           // overridden: index 1, no dependencies
  f.header.dependency1 = 3;
  f.max_x = 119;
  f.max_y = 67;
  f.framebuffer = 0x0500'0000 | 1;
  CHECK(chain::encode_fragment_chain(Words(fragment, jobs::kFragmentJobWordsV5), 5, f));
  CHECK(jobs::decode_header(ConstWords(fragment, 8), &h) && h.type == jt::kFragment && h.index == 1 && h.dependency1 == 0 && h.next == 0);
}

int main() {
  test_padded();
  test_invocation();
  test_draw();
  test_primitive();
  test_jobs();
  test_attributes();
  test_chain();
  if (g_failed != 0) {
    printf("MaliMidgardDrawTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardDrawTest: all passed\n");
  return 0;
}
