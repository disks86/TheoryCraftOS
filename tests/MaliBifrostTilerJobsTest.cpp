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

// The jobs of a draw (MaliBifrostTilerJobs, docs/Hardware/Arm/MaliBifrost.md sections 10 and 11 "Tiler jobs and IDVS"): the Draw Mode values of both
// architectures, the Primitive descriptor bit for bit (positions taken from MaliBifrost.Descriptors.md, not from the generated header), the Primitive
// Size, the compute / vertex, tiler and indexed-vertex job layouts (header, invocation, primitive, tiler pointer and the Draw copies at the document's
// offsets), the provoking-vertex rule, the scoreboard (indices, Dependency 1 / 2, barriers), every refusal leaving nothing usable, short views, and
// the Primitive reader under truncation and single-bit flips.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTilerJobs.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
namespace jt = hardware::mali_bifrost::desc::common::job_type;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t word(const uint8_t* bytes, uint32_t index) {
  uint32_t w = 0;
  memcpy(&w, bytes + 4 * index, 4);
  return w;
}
uint64_t dword(const uint8_t* bytes, uint32_t index) { return uint64_t{word(bytes, index)} | uint64_t{word(bytes, index + 1)} << 32; }
bool all_zero(const uint8_t* bytes, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i)
    if (bytes[i]) return false;
  return true;
}

void test_draw_modes() {
  // The Draw Mode table: the same values on both architectures, QuadStrip (15) on v6 only.
  const struct { DrawMode mode; uint32_t value; } modes[] = {
      {DrawMode::Points, 1}, {DrawMode::Lines, 2}, {DrawMode::LineStrip, 4}, {DrawMode::LineLoop, 6}, {DrawMode::Triangles, 8},
      {DrawMode::TriangleStrip, 10}, {DrawMode::TriangleFan, 12}, {DrawMode::Polygon, 13}, {DrawMode::Quads, 14},
  };
  for (const auto& m : modes) {
    uint32_t v6 = 0, v7 = 0;
    CHECK(draw_mode_value(6, m.mode, &v6) && v6 == m.value);
    CHECK(draw_mode_value(7, m.mode, &v7) && v7 == m.value);
  }
  uint32_t v = 0;
  CHECK(draw_mode_value(6, DrawMode::QuadStrip, &v) && v == 15);
  CHECK(!draw_mode_value(7, DrawMode::QuadStrip, &v));
  CHECK(!draw_mode_value(5, DrawMode::Points, &v) && !draw_mode_value(9, DrawMode::Points, &v));
  CHECK(!draw_mode_value(7, static_cast<DrawMode>(10), &v));
  CHECK(is_line_mode(DrawMode::Lines) && is_line_mode(DrawMode::LineStrip) && is_line_mode(DrawMode::LineLoop) && !is_line_mode(DrawMode::Triangles));

  // Provoking vertex: lines always take the first in the Primitive and choose through the Draw.
  CHECK(provoking_vertex(DrawMode::Lines, false).primitive_first && provoking_vertex(DrawMode::Lines, false).draw_flat_shading_vertex == 0);
  CHECK(provoking_vertex(DrawMode::LineStrip, true).primitive_first && provoking_vertex(DrawMode::LineStrip, true).draw_flat_shading_vertex == 1);
  CHECK(!provoking_vertex(DrawMode::Triangles, false).primitive_first && provoking_vertex(DrawMode::Triangles, true).primitive_first);
}

void test_primitive() {
  uint8_t bytes[24];
  memset(bytes, 0xEE, sizeof(bytes));
  PrimitiveFields f;
  f.mode = DrawMode::TriangleStrip;
  f.index_bytes = 2;
  f.count = 300;
  f.indices = 0x12345678ABCull;
  f.base_vertex = -5;
  f.restart = RestartMode::Explicit;
  f.restart_index = 0xFFFE;
  f.first_provoking_vertex = false;
  f.secondary_shader = true;
  f.point_size = PointSizeSource::ArrayFp16;
  f.low_depth_cull = true;
  f.high_depth_cull = false;
  CHECK(write_primitive(ByteView(bytes), 7, f));
  // Word 0: mode [7:0], index type [10:8] (UINT16 = 2), point size array [12:11] (FP16 = 2), provoking [15], low cull [16], high cull [17],
  // secondary [18], restart [20:19] (explicit 3), job task split [31:26] (6).
  const uint32_t w0 = 10u | 2u << 8 | 2u << 11 | 0u << 15 | 1u << 16 | 0u << 17 | 1u << 18 | 3u << 19 | 6u << 26;
  CHECK(word(bytes, 0) == w0);
  CHECK(word(bytes, 1) == static_cast<uint32_t>(-5));
  CHECK(word(bytes, 2) == 0xFFFE);
  CHECK(word(bytes, 3) == 299);   // count - 1
  CHECK(dword(bytes, 4) == 0x12345678ABCull);
  PrimitiveFields back;
  CHECK(read_primitive(ConstByteView(bytes), 7, &back));
  CHECK(back.mode == f.mode && back.index_bytes == 2 && back.count == 300 && back.indices == f.indices && back.base_vertex == -5);
  CHECK(back.restart == RestartMode::Explicit && back.restart_index == 0xFFFE && !back.first_provoking_vertex && back.secondary_shader);
  CHECK(back.point_size == PointSizeSource::ArrayFp16 && back.low_depth_cull && !back.high_depth_cull && back.job_task_split == 6);

  // A plain draw: no index type, no restart, count stored minus one, implicit restart index 0.
  PrimitiveFields plain;
  plain.mode = DrawMode::Points;
  plain.count = 1;
  CHECK(write_primitive(ByteView(bytes), 6, plain));
  CHECK(word(bytes, 0) == (1u | 1u << 15 | 1u << 16 | 1u << 17 | 6u << 26) && word(bytes, 2) == 0 && word(bytes, 3) == 0 && dword(bytes, 4) == 0);
  // Implicit restart writes no index; 32-bit indices take any explicit index.
  PrimitiveFields implicit = f;
  implicit.restart = RestartMode::Implicit;
  CHECK(write_primitive(ByteView(bytes), 7, implicit) && ((word(bytes, 0) >> 19) & 3) == 2 && word(bytes, 2) == 0);
  PrimitiveFields wide = f;
  wide.index_bytes = 4;
  wide.indices = 0x1000;
  wide.restart_index = 0xFFFFFFFFu;
  CHECK(write_primitive(ByteView(bytes), 7, wide) && ((word(bytes, 0) >> 8) & 7) == 3 && word(bytes, 2) == 0xFFFFFFFFu);
  PrimitiveFields byte_indices = f;
  byte_indices.index_bytes = 1;
  byte_indices.restart_index = 0xFF;
  byte_indices.indices = 0x1001;   // (one-byte indices need no alignment)
  CHECK(write_primitive(ByteView(bytes), 7, byte_indices) && ((word(bytes, 0) >> 8) & 7) == 1);

  // Refusals leave the view untouched.
  memset(bytes, 0xAB, sizeof(bytes));
  auto refused = [&](const PrimitiveFields& p, uint32_t arch) {
    const bool ok = write_primitive(ByteView(bytes), arch, p);
    for (uint8_t b : bytes)
      if (b != 0xAB) return false;
    return !ok;
  };
  PrimitiveFields bad = f;
  bad.count = 0;
  CHECK(refused(bad, 7));
  bad = f;
  bad.index_bytes = 3;
  CHECK(refused(bad, 7));
  bad = f;
  bad.indices = 0;
  CHECK(refused(bad, 7));
  bad = f;
  bad.indices = 0x1001;   // two-byte indices at an odd address
  CHECK(refused(bad, 7));
  bad = plain;
  bad.indices = 0x1000;   // indices without an index size
  CHECK(refused(bad, 7));
  bad = plain;
  bad.restart = RestartMode::Implicit;   // restart without indices
  CHECK(refused(bad, 7));
  bad = byte_indices;
  bad.restart_index = 0x100;
  CHECK(refused(bad, 7));
  bad = f;
  bad.job_task_split = 64;
  CHECK(refused(bad, 7));
  bad = f;
  bad.mode = DrawMode::QuadStrip;
  CHECK(refused(bad, 7));
  bad.mode = DrawMode::QuadStrip;
  bad.restart = RestartMode::None;
  CHECK(write_primitive(ByteView(bytes), 6, bad));
  CHECK(!write_primitive(ByteView(bytes).first(23), 7, f));
  CHECK(!read_primitive(ConstByteView(bytes).first(23), 7, &back));

  // The reader under every truncation and every single-bit flip: never out of bounds; a flip in the mode field to a value that is no mode is refused.
  CHECK(write_primitive(ByteView(bytes), 7, f));
  for (uint32_t n = 0; n < sizeof(bytes); ++n) CHECK(!read_primitive(ConstByteView(bytes).first(n), 7, &back));
  uint32_t decoded = 0;
  for (uint32_t bit = 0; bit < 8 * sizeof(bytes); ++bit) {
    uint8_t flipped[24];
    memcpy(flipped, bytes, sizeof(bytes));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (read_primitive(ConstByteView(flipped), 7, &back)) {
      ++decoded;
      uint8_t again[24];
      // What was read back writes the same bits again when it is a valid primitive.
      if (write_primitive(ByteView(again), 7, back)) CHECK(memcmp(again, flipped, 24) == 0 || bit / 32 == 0);
    }
  }
  CHECK(decoded > 100);
}

void test_primitive_size() {
  uint8_t bytes[8];
  memset(bytes, 0xCC, sizeof(bytes));
  PrimitiveSize size;
  size.fixed_size_bits = 0x40800000u;   // 4.0
  CHECK(write_primitive_size(ByteView(bytes), PointSizeSource::Fixed, size) && word(bytes, 0) == 0x40800000u && word(bytes, 1) == 0);
  size.size_array = 0xABCDEF000ull;
  CHECK(write_primitive_size(ByteView(bytes), PointSizeSource::ArrayFp32, size) && dword(bytes, 0) == 0xABCDEF000ull);
  size.size_array = 0;
  CHECK(!write_primitive_size(ByteView(bytes), PointSizeSource::ArrayFp16, size));
  CHECK(!write_primitive_size(ByteView(bytes).first(7), PointSizeSource::Fixed, size));
}

void fill_draw(uint8_t* draw, uint8_t seed) {
  for (uint32_t i = 0; i < kDrawBytes; ++i) draw[i] = static_cast<uint8_t>(seed + i * 7);
}

void test_compute_and_vertex_jobs() {
  alignas(64) uint8_t job[kComputeJobBytes + 16];
  uint8_t draw[kDrawBytes];
  fill_draw(draw, 3);
  InvocationFields inv;
  CHECK(compute_invocation({8, 4, 1}, {16, 2, 3}, &inv));
  JobHeader header;
  header.type = jt::kCompute;
  header.index = 1;
  header.barrier = true;
  header.next = 0x40000;
  memset(job, 0x5A, sizeof(job));
  CHECK(write_compute_job(ByteView(job), header, inv, compute_job_task_split({8, 4, 1}), ConstByteView(draw)));
  // Header word 4: Is 64b [0], type [7:1] = 4, barrier [8]; index [31:16]; next at words 6-7.
  CHECK(word(job, 4) == (1u | 4u << 1 | 1u << 8 | 1u << 16) && dword(job, 6) == 0x40000);
  // Invocation at 32: the packed counter, then the shifts.
  CHECK(word(job, 8) == inv.invocations);
  CHECK(word(job, 9) == (inv.size_y_shift | inv.size_z_shift << 5 | inv.workgroups_x_shift << 10 | inv.workgroups_y_shift << 16 |
                         inv.workgroups_z_shift << 22 | inv.thread_group_split << 28));
  // Compute Job Parameters at 40: Job Task Split in bits [29:26] of its first word (ceil(log2(size + 1)): 4 + 3 + 1 = 8 for 8 x 4 x 1).
  CHECK(word(job, 10) == 8u << 26 && all_zero(job + 44, 20));
  CHECK(memcmp(job + 64, draw, kDrawBytes) == 0);
  CHECK(job[kComputeJobBytes] == 0x5A);   // nothing past the job
  // A vertex job: type 5, split 5.
  header.type = jt::kVertex;
  header.barrier = false;
  CHECK(write_compute_job(ByteView(job), header, inv, kVertexJobTaskSplit, ConstByteView(draw)) && ((word(job, 4) >> 1) & 0x7F) == 5);
  CHECK(word(job, 10) == 5u << 26);
  // Refusals.
  header.type = jt::kTiler;
  CHECK(!write_compute_job(ByteView(job), header, inv, 5, ConstByteView(draw)));
  header.type = jt::kCompute;
  CHECK(!write_compute_job(ByteView(job), header, inv, 16, ConstByteView(draw)));
  CHECK(!write_compute_job(ByteView(job), header, inv, 5, ConstByteView(draw).first(127)));
  CHECK(!write_compute_job(ByteView(job).first(kComputeJobBytes - 1), header, inv, 5, ConstByteView(draw)));
  header.index = 0;
  CHECK(!write_compute_job(ByteView(job), header, inv, 5, ConstByteView(draw)));
}

void test_tiler_jobs() {
  alignas(64) uint8_t job[kIndexedVertexJobBytes + 8];
  uint8_t fragment_draw[kDrawBytes], vertex_draw[kDrawBytes];
  fill_draw(fragment_draw, 11);
  fill_draw(vertex_draw, 101);
  InvocationFields inv;
  CHECK(vertex_invocation(36, 1, &inv));
  PrimitiveFields prim;
  prim.mode = DrawMode::Triangles;
  prim.count = 36;
  PrimitiveSize size;
  JobHeader header;
  header.index = 2;
  header.dependency1 = 1;
  memset(job, 0x77, sizeof(job));
  CHECK(write_tiler_job(ByteView(job), header, 7, inv, prim, size, 0x80000040ull, ConstByteView(fragment_draw)));
  CHECK(word(job, 4) == (1u | 7u << 1 | 2u << 16) && word(job, 5) == 1);   // type 7 (forced), dependency 1 = 1
  CHECK(word(job, 8) == 35 && ((word(job, 9) >> 22) & 0x3F) == 32 && (word(job, 9) >> 28) == 2);   // 36 vertices: n - 1, Z shift 32, split 2
  CHECK((word(job, 10) & 0xFF) == 8 && word(job, 13) == 35);   // Primitive at 40: mode, index count - 1 at byte 52
  CHECK(word(job, 16) == 0x3F800000u);                         // Primitive Size at 64: 1.0
  CHECK(dword(job, 18) == 0x80000040ull);                      // Tiler pointer at 72
  CHECK(all_zero(job + 80, 48));                               // padding
  CHECK(memcmp(job + 128, fragment_draw, kDrawBytes) == 0);
  CHECK(job[kTilerJobBytes] == 0x77);
  CHECK(!write_tiler_job(ByteView(job), header, 7, inv, prim, size, 0x80000020ull, ConstByteView(fragment_draw)));   // context not 64-aligned
  CHECK(!write_tiler_job(ByteView(job), header, 7, inv, prim, size, 0, ConstByteView(fragment_draw)));
  CHECK(!write_tiler_job(ByteView(job).first(255), header, 7, inv, prim, size, 0x1000, ConstByteView(fragment_draw)));
  PrimitiveFields bad = prim;
  bad.count = 0;
  CHECK(!write_tiler_job(ByteView(job), header, 7, inv, bad, size, 0x1000, ConstByteView(fragment_draw)) && all_zero(job, kTilerJobBytes));
  bad = prim;
  bad.point_size = PointSizeSource::ArrayFp32;   // the array address is missing
  CHECK(!write_tiler_job(ByteView(job), header, 7, inv, bad, size, 0x1000, ConstByteView(fragment_draw)));

  // IDVS: type 10, both Draws, the secondary shader bit.
  memset(job, 0x77, sizeof(job));
  prim.secondary_shader = true;
  prim.index_bytes = 4;
  prim.indices = 0x200000;
  header.dependency1 = 0;
  header.dependency2 = 1;
  CHECK(write_indexed_vertex_job(ByteView(job), header, 6, inv, prim, size, 0x40000, ConstByteView(fragment_draw), ConstByteView(vertex_draw)));
  CHECK(((word(job, 4) >> 1) & 0x7F) == 10 && (word(job, 5) >> 16) == 1);
  CHECK(((word(job, 10) >> 18) & 1) == 1 && ((word(job, 10) >> 8) & 7) == 3 && dword(job, 14) == 0x200000);
  CHECK(dword(job, 18) == 0x40000);
  CHECK(memcmp(job + 128, fragment_draw, kDrawBytes) == 0 && memcmp(job + 256, vertex_draw, kDrawBytes) == 0);
  CHECK(job[kIndexedVertexJobBytes] == 0x77);
  CHECK(!write_indexed_vertex_job(ByteView(job), header, 7, inv, prim, size, 0x40000, ConstByteView(fragment_draw), ConstByteView(vertex_draw).first(64)));
  CHECK(!write_indexed_vertex_job(ByteView(job).first(383), header, 7, inv, prim, size, 0x40000, ConstByteView(fragment_draw),
                                  ConstByteView(vertex_draw)));
}

void test_scoreboard() {
  // A render pass's slot-1 chain as Mesa builds it: compute (barrier), vertex, tiler reading it, IDVS, vertex, tiler, a write value.
  JobScoreboard board;
  JobHeader h;
  CHECK(board.add(jt::kCompute, 0, &h) && h.index == 1 && h.barrier && h.dependency1 == 0 && h.dependency2 == 0);
  CHECK(board.add(jt::kVertex, 0, &h) && h.index == 2 && !h.barrier && h.dependency2 == 0);
  CHECK(board.add(jt::kTiler, 2, &h) && h.index == 3 && h.dependency1 == 2 && h.dependency2 == 0 && board.last_tiler_job() == 3);
  CHECK(board.add(jt::kIndexedVertex, 0, &h) && h.index == 4 && h.dependency1 == 0 && h.dependency2 == 3);
  CHECK(board.add(jt::kVertex, 0, &h) && h.index == 5);
  CHECK(board.add(jt::kTiler, 5, &h) && h.index == 6 && h.dependency1 == 5 && h.dependency2 == 4);
  CHECK(board.add(jt::kWriteValue, 0, &h) && h.index == 7 && h.dependency1 == 0 && h.dependency2 == 0 && !h.barrier);
  CHECK(board.count() == 7);
  // Refusals change nothing.
  CHECK(!board.add(jt::kFragment, 0, &h) && !board.add(jt::kNotStarted, 0, &h) && !board.add(jt::kGeometry, 0, &h) && !board.add(jt::kFused, 0, &h));
  CHECK(!board.add(11, 0, &h));
  CHECK(!board.add(jt::kTiler, 3, &h));   // job 3 is a tiler job, not a vertex job
  CHECK(!board.add(jt::kTiler, 8, &h));   // not earlier
  CHECK(!board.add(jt::kCompute, 2, &h)); // only tiler jobs read vertex output
  CHECK(board.count() == 7 && board.last_tiler_job() == 6);
  // Every header the board gives is accepted by the job writers.
  uint8_t job[64];
  JobHeader n;
  CHECK(board.add(jt::kNull, 0, &n) && write_null_job(ByteView(job), n));
  // The limit.
  board.reset();
  CHECK(board.count() == 0 && board.last_tiler_job() == 0);
  for (uint32_t i = 0; i < JobScoreboard::kMaxJobs; ++i) CHECK(board.add(i % 2 ? jt::kTiler : jt::kVertex, i % 2 ? static_cast<uint16_t>(i) : 0, &h));
  CHECK(h.index == JobScoreboard::kMaxJobs && h.dependency1 == JobScoreboard::kMaxJobs - 1 && h.dependency2 == JobScoreboard::kMaxJobs - 2);
  CHECK(!board.add(jt::kNull, 0, &h));
  // The fragment job.
  const JobHeader f = fragment_job_header();
  CHECK(f.type == jt::kFragment && f.index == 1 && f.dependency1 == 0 && f.dependency2 == 0 && f.next == 0);
}

}  // namespace

int main() {
  test_draw_modes();
  test_primitive();
  test_primitive_size();
  test_compute_and_vertex_jobs();
  test_tiler_jobs();
  test_scoreboard();
  if (g_failed) {
    printf("MaliBifrostTilerJobsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostTilerJobsTest: all passed\n");
  return 0;
}
