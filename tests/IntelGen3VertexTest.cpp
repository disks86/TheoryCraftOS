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

// The Gen3 software vertex pipeline (docs/Hardware/Intel/Gen3.md 11.7, 11.11, 18.14): the viewport transform and the packing of 11.7
// dword by dword, clipping checked by area (a triangle covering the viewport must cover exactly the viewport), every vertex sent inside
// the viewport and 0 to 2048 also for geometry behind the eye and viewports larger than the target, attribute interpolation, lines and
// points, half floats, and the indirect draw chunks of 11.11 with S0 re-basing.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Vertex.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

float f_of(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
uint32_t bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

ClipVertex cv(float x, float y, float z, float w) {
  ClipVertex v;
  v.position[0] = x, v.position[1] = y, v.position[2] = z, v.position[3] = w;
  return v;
}

VertexSetup basic(PositionFormat position = PositionFormat::Xyzw) {
  VertexSetup s;
  s.format.position = position;
  s.viewport = {0, 0, 640, 480, 0, 1};
  s.target_width = 640;
  s.target_height = 480;
  return s;
}

// Area of the triangles in `out` (window x, y at dwords 0 and 1 of each vertex).
double area(const std::vector<uint32_t>& out, uint32_t vdw, uint32_t vertices) {
  double sum = 0;
  for (uint32_t t = 0; t + 2 < vertices; t += 3) {
    const double x0 = f_of(out[t * vdw]), y0 = f_of(out[t * vdw + 1]);
    const double x1 = f_of(out[(t + 1) * vdw]), y1 = f_of(out[(t + 1) * vdw + 1]);
    const double x2 = f_of(out[(t + 2) * vdw]), y2 = f_of(out[(t + 2) * vdw + 1]);
    sum += fabs((x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)) / 2;
  }
  return sum;
}

bool all_inside(const std::vector<uint32_t>& out, uint32_t vdw, uint32_t vertices, float x0, float y0, float x1, float y1, bool w_at_3) {
  for (uint32_t v = 0; v < vertices; ++v) {
    const float x = f_of(out[v * vdw]), y = f_of(out[v * vdw + 1]);
    if (!(x >= x0 && x <= x1 && y >= y0 && y <= y1)) return false;
    if (w_at_3) {
      const float w = f_of(out[v * vdw + 3]);
      if (!(w > 0.0f) || !isfinite(w)) return false;
    }
  }
  return true;
}

void test_half_and_color() {
  CHECK(float_to_half(1.0f) == 0x3c00 && float_to_half(0.5f) == 0x3800 && float_to_half(-2.0f) == 0xc000);
  CHECK(float_to_half(65504.0f) == 0x7bff && float_to_half(65520.0f) == 0x7c00 && float_to_half(1.0e9f) == 0x7c00);
  CHECK(float_to_half(0.1f) == 0x2e66 && float_to_half(0.0f) == 0 && float_to_half(-0.0f) == 0x8000);
  CHECK(float_to_half(5.9604645e-8f) == 0x0001 && float_to_half(1.0e-9f) == 0 && float_to_half(6.097555e-5f) == 0x03ff);
  CHECK(float_to_half(INFINITY) == 0x7c00 && (float_to_half(NAN) & 0x7c00) == 0x7c00 && (float_to_half(NAN) & 0x3ff) != 0);
  // Every half survives a round trip through float.
  for (uint32_t h = 0; h < 0x7c00; ++h) {
    const uint32_t e = h >> 10, m = h & 0x3ff;
    const float v = e == 0 ? ldexpf(static_cast<float>(m), -24) : ldexpf(static_cast<float>(m | 0x400), static_cast<int>(e) - 25);
    if (float_to_half(v) != h) {
      printf("  half %04x lost\n", h);
      ++g_failed;
      break;
    }
  }
  const float c[4] = {1.0f, 0.5f, 0.0f, 1.0f};
  CHECK(pack_argb(c) == 0xffff8000u);
  const float out_of_range[4] = {2.0f, -1.0f, NAN, 0.25f};
  CHECK(pack_argb(out_of_range) == ((64u << 24) | (255u << 16)));
}

void test_configure() {
  SoftwareVertexPipeline p;
  VertexSetup s = basic();
  CHECK(p.configure(s) && p.vertex_dwords() == 4);
  VertexSetup bad = s;
  bad.format.diffuse = true;   // no source
  CHECK(!p.configure(bad));
  bad = s;
  bad.format.texcoords[2] = TexCoordFormat::Float2;
  bad.texcoord[2] = 12;   // out of range
  CHECK(!p.configure(bad));
  bad = s;
  bad.viewport.width = 0;
  CHECK(!p.configure(bad));
  bad = s;
  bad.viewport.x = NAN;
  CHECK(!p.configure(bad));
  bad = s;
  bad.target_width = 4096;
  CHECK(!p.configure(bad));
  bad = s;
  for (TexCoordFormat& t : bad.format.texcoords) t = TexCoordFormat::Float4;
  for (int8_t& t : bad.texcoord) t = 0;
  bad.format.point_width = bad.format.diffuse = bad.format.specular_fog = bad.format.fog_parameter = true;
  bad.diffuse = bad.specular = bad.point_size = bad.fog = 1;
  CHECK(p.configure(bad) && p.vertex_dwords() == 40);   // 4 + 4 + 32 dwords: fits
  bad.format.position = PositionFormat::Xyzw;
  VertexSetup wide = bad;
  wide.format.texcoords[0] = TexCoordFormat::Float4;
  CHECK(p.configure(wide));
  SoftwareVertexPipeline q;
  std::vector<uint32_t> out(64);
  uint32_t n = 0;
  const ClipVertex v[3] = {cv(0, 0, 0, 1), cv(1, 0, 0, 1), cv(0, 1, 0, 1)};
  CHECK(q.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::NotReady);
}

void test_inside_triangle() {
  SoftwareVertexPipeline p;
  VertexSetup s = basic();
  s.format.diffuse = true;
  s.diffuse = 0;
  s.format.texcoords[0] = TexCoordFormat::Float2;
  s.texcoord[0] = 1;
  s.format.texcoords[1] = TexCoordFormat::Half2;
  s.texcoord[1] = 1;
  CHECK(p.configure(s) && p.vertex_dwords() == 4 + 1 + 2 + 1);
  ClipVertex v[3] = {cv(0, 0, 0, 1), cv(0.5f, 0, 0.5f, 2), cv(0, -1, -1, 1)};
  v[0].attributes[0][0] = 1, v[0].attributes[0][3] = 1;
  v[0].attributes[1][0] = 0.25f, v[0].attributes[1][1] = 0.75f;
  std::vector<uint32_t> out(256);
  uint32_t n = 0;
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 3);
  // (0, 0, 0, 1): the viewport centre, depth 0.5, W 1; y up: normalized -1 is the bottom row.
  CHECK(out[0] == bits(320) && out[1] == bits(240) && out[2] == bits(0.5f) && out[3] == bits(1.0f));
  CHECK(out[4] == 0xffff0000u && out[5] == bits(0.25f) && out[6] == bits(0.75f) && out[7] == (0x3400u | (0x3a00u << 16)));
  // (0.5, 0, 0.5, 2): x = 0.25 normalized, W = 1/2.
  CHECK(out[8] == bits(400) && out[9] == bits(240) && out[10] == bits(0.625f) && out[11] == bits(0.5f));
  CHECK(out[16] == bits(320) && out[17] == bits(480) && out[18] == bits(0.0f));
  // y down and depth 0 to 1.
  s.y_up = false;
  s.depth_zero_to_one = true;
  s.viewport.near_depth = 0.25f;
  s.viewport.far_depth = 0.75f;
  CHECK(p.configure(s));
  v[2] = cv(0, -1, 0.5f, 1);
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 3);
  CHECK(out[17] == bits(0) && out[18] == bits(0.5f) && out[2] == bits(0.25f));
  // Without W (XYZ), and XY only.
  VertexSetup xy = basic(PositionFormat::Xy);
  CHECK(p.configure(xy) && p.vertex_dwords() == 2);
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 3);
  CHECK(out[0] == bits(320) && out[2] == bits(400));
  VertexSetup xyw = basic(PositionFormat::Xyw);
  CHECK(p.configure(xyw) && p.vertex_dwords() == 3);
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok);
  CHECK(out[5] == bits(0.5f));
}

void test_clipping() {
  SoftwareVertexPipeline p;
  VertexSetup s = basic();
  s.format.diffuse = true;
  s.diffuse = 0;
  CHECK(p.configure(s));
  const uint32_t vdw = p.vertex_dwords();
  std::vector<uint32_t> out(4096);
  uint32_t n = 0;
  // A triangle containing the whole view square: the clipped area is the viewport's.
  ClipVertex big[3] = {cv(-1, -1, 0, 1), cv(5, -1, 0, 1), cv(-1, 5, 0, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(big), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok);
  CHECK(n >= 6 && n % 3 == 0 && fabs(area(out, vdw, n) - 640.0 * 480.0) < 1.0);
  CHECK(all_inside(out, vdw, n, 0, 0, 640, 480, true));
  // Wholly outside: nothing.
  ClipVertex away[3] = {cv(2, 2, 0, 1), cv(3, 2, 0, 1), cv(2, 3, 0, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(away), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 0);
  // Behind the eye (negative w) and crossing it: no vertex with W <= 0 or outside the viewport.
  ClipVertex behind[3] = {cv(0, 0, 0, -1), cv(0.5f, 0.5f, 0, 1), cv(-0.5f, 0.5f, 0, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(behind), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok);
  CHECK(n >= 3 && all_inside(out, vdw, n, 0, 0, 640, 480, true));
  // Attributes are interpolated at the cut: an edge from x = -1 (red 0) to x = 3 (red 1) cut at the left edge... and the right one at 1.
  ClipVertex edge[3] = {cv(-1, -0.5f, 0, 1), cv(3, -0.5f, 0, 1), cv(-1, 0.5f, 0, 1)};
  edge[0].attributes[0][0] = 0, edge[1].attributes[0][0] = 1, edge[2].attributes[0][0] = 0;
  CHECK(p.triangles(ArrayView<const ClipVertex>(edge), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok);
  bool found = false;
  for (uint32_t v = 0; v < n; ++v)
    if (f_of(out[v * vdw]) == 640.0f && f_of(out[v * vdw + 1]) == 360.0f) found = ((out[v * vdw + 4] >> 16) & 0xff) == 128;
  CHECK(found);   // (1, -0.5) is half way: red 0.5 -> 128
  // Near and far planes.
  ClipVertex deep[3] = {cv(0, 0, -2, 1), cv(0.5f, 0, -2, 1), cv(0, 0.5f, -2, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(deep), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 0);
  ClipVertex across[3] = {cv(0, 0, -2, 1), cv(0.5f, 0, 2, 1), cv(0, 0.5f, 0, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(across), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n >= 3);
  for (uint32_t v = 0; v < n; ++v) CHECK(f_of(out[v * vdw + 2]) >= 0.0f && f_of(out[v * vdw + 2]) <= 1.0f);
  // A viewport larger than the target and past 2048: vertices stay inside the target.
  VertexSetup huge = s;
  huge.viewport = {-500, -500, 4000, 4000, 0, 1};
  huge.target_width = 2048;
  huge.target_height = 1536;
  CHECK(p.configure(huge));
  CHECK(p.triangles(ArrayView<const ClipVertex>(big), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok);
  CHECK(n > 0 && all_inside(out, vdw, n, 0, 0, 2048, 1536, true) && fabs(area(out, vdw, n) - 2048.0 * 1536.0) < 4.0);
  // A viewport beside the target: nothing.
  VertexSetup beside = s;
  beside.viewport = {700, 0, 100, 100, 0, 1};
  CHECK(p.configure(beside));
  CHECK(p.triangles(ArrayView<const ClipVertex>(big), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 0);
  // Many random triangles: always inside, always whole triangles.
  CHECK(p.configure(s));
  uint32_t seed = 12345;
  const auto rnd = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<float>(seed >> 8) / 16777216.0f * 6.0f - 3.0f;
  };
  for (int i = 0; i < 2000; ++i) {
    ClipVertex t[3] = {cv(rnd(), rnd(), rnd(), rnd()), cv(rnd(), rnd(), rnd(), rnd()), cv(rnd(), rnd(), rnd(), rnd())};
    if (p.triangles(ArrayView<const ClipVertex>(t), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) != Status::Ok || n % 3 != 0 ||
        !all_inside(out, vdw, n, 0, 0, 640, 480, true)) {
      printf("  random triangle %d failed\n", i);
      ++g_failed;
      break;
    }
  }
}

void test_indices_and_refusals() {
  SoftwareVertexPipeline p;
  CHECK(p.configure(basic()));
  std::vector<uint32_t> out(256);
  uint32_t n = 0;
  const ClipVertex v[4] = {cv(0, 0, 0, 1), cv(0.5f, 0, 0, 1), cv(0, 0.5f, 0, 1), cv(0.5f, 0.5f, 0, 1)};
  const uint16_t quad[6] = {0, 1, 2, 2, 1, 3};
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), ArrayView<const uint16_t>(quad), ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 6);
  CHECK(out[3 * 4] == bits(320) && out[3 * 4 + 1] == bits(120));   // vertex 2 again
  const uint16_t bad_index[3] = {0, 1, 4};
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), ArrayView<const uint16_t>(bad_index), ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::BadArgument);
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::BadArgument);   // 4 vertices
  ClipVertex nan_v[3] = {cv(NAN, 0, 0, 1), cv(0, 0, 0, 1), cv(0, 0, 0, 1)};
  CHECK(p.triangles(ArrayView<const ClipVertex>(nan_v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::BadArgument);
  CHECK(p.triangles(ArrayView<const ClipVertex>(v, 3), {}, ArrayView<uint32_t>(out.data(), 11), &n) == Status::NoSpace);
  CHECK(p.max_output_dwords(1) == 24 * 4);
}

void test_lines_points() {
  SoftwareVertexPipeline p;
  VertexSetup s = basic();
  s.format.point_width = true;
  s.point_size = 2;
  s.format.specular_fog = true;
  s.specular = 0;
  s.fog = 1;
  s.format.fog_parameter = true;
  CHECK(p.configure(s) && p.vertex_dwords() == 7);
  std::vector<uint32_t> out(256);
  uint32_t n = 0;
  ClipVertex line[2] = {cv(-3, 0, 0, 1), cv(0, 0, 0, 1)};
  line[0].attributes[2][0] = 1;
  line[1].attributes[2][0] = 4;
  line[1].attributes[0][0] = 1, line[1].attributes[1][0] = 0.5f;
  CHECK(p.lines(ArrayView<const ClipVertex>(line), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 2);
  CHECK(out[0] == bits(0) && out[1] == bits(240) && out[4] == bits(3.0f));   // cut at x = -1: two thirds along, point width 3
  CHECK(out[7] == bits(320) && out[11] == bits(4.0f) && out[12] == ((128u << 24) | (255u << 16)) && out[13] == bits(0.5f));
  ClipVertex outside[2] = {cv(-3, 0, 0, 1), cv(-2, 0, 0, 1)};
  CHECK(p.lines(ArrayView<const ClipVertex>(outside), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 0);
  CHECK(p.lines(ArrayView<const ClipVertex>(line, 1), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::BadArgument);
  const ClipVertex pts[3] = {cv(0, 0, 0, 1), cv(2, 0, 0, 1), cv(0.5f, 0.5f, 0, -1)};
  CHECK(p.points(ArrayView<const ClipVertex>(pts), ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 1);
  CHECK(p.points(ArrayView<const ClipVertex>(pts), ArrayView<uint32_t>(out.data(), 3), &n) == Status::NoSpace);
}

void test_indirect_chunks() {
  IndirectChunk chunks[8];
  uint32_t n = 0;
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0x100000, 8, 30, 300, ArrayView<IndirectChunk>(chunks), &n) == Status::Ok);
  CHECK(n == 1 && chunks[0].s0 == 0x100000 && chunks[0].first == 30 && chunks[0].count == 300);
  // A start past 0x1fffe: S0 moves to the first vertex.
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleStrip, 0x100000, 4, 0x20000, 10, ArrayView<IndirectChunk>(chunks), &n) == Status::Ok);
  CHECK(n == 1 && chunks[0].s0 == 0x100000 + 0x20000 * 16 && chunks[0].first == 0 && chunks[0].count == 10);
  // A long list: chunks of whole triangles (131070 vertices), S0 at each.
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0x10000, 3, 0, 300000, ArrayView<IndirectChunk>(chunks), &n) == Status::Ok);
  CHECK(n == 3 && chunks[0].count == 131070 && chunks[1].count == 131070 && chunks[2].count == 300000 - 2 * 131070);
  CHECK(chunks[1].s0 == 0x10000 + 131070u * 12 && chunks[2].s0 == 0x10000 + 2 * 131070u * 12 && chunks[2].first == 0);
  CHECK(draw_indirect_chunks(PrimitiveType::PointList, 0, 1, 0, 0x30000, ArrayView<IndirectChunk>(chunks), &n) == Status::Ok && n == 2 &&
        chunks[0].count == 0x1ffff);
  // Refusals.
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleStrip, 0, 4, 0, 0x20000, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0x10000000, 4, 0, 3, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0x0ffff000, 4, 0x20000, 3, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 2, 4, 0, 3, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0, 4, 0, 4, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0, 64, 0, 3, ArrayView<IndirectChunk>(chunks), &n) == Status::BadArgument);
  CHECK(draw_indirect_chunks(PrimitiveType::TriangleList, 0, 1, 0, 300000, ArrayView<IndirectChunk>(chunks, 2), &n) == Status::NoSpace);

  uint32_t space[32];
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  const IndirectChunk two[2] = {{0x1000, 5, 6}, {0x2000, 0, 3}};
  CHECK(emit_indirect_chunks(w, PrimitiveType::TriangleList, ArrayView<const IndirectChunk>(two)) == Status::Ok);
  const uint32_t expected[8] = {0x7d040010, 0x1000, 0x7f800006, 5, 0x7d040010, 0x2000, 0x7f800003, 0};
  CHECK(w.count() == 8 && memcmp(space, expected, sizeof expected) == 0);
  w = IntelMemCommandWriter(ArrayView<uint32_t>(space));
  const IndirectChunk bad[1] = {{0x1000, 0, 4}};
  CHECK(emit_indirect_chunks(w, PrimitiveType::TriangleList, ArrayView<const IndirectChunk>(bad)) == Status::BadArgument && w.count() == 0);
  uint32_t tiny[6];
  IntelMemCommandWriter small{ArrayView<uint32_t>(tiny)};
  CHECK(emit_indirect_chunks(small, PrimitiveType::TriangleList, ArrayView<const IndirectChunk>(two)) == Status::NoSpace && small.count() == 0);

  // The emitter learns of the new S0 and sends its own again.
  Chip c;
  CHECK(identify(0x2772, &c));
  IntelGen3StateEmitter e(c);
  FragmentProgramBuilder b;
  b.alu(AluOp::Mov, Reg{RegType::OC, 0}, kMaskAll, false, src(Reg{}, Channel::One, Channel::One, Channel::One, Channel::One));
  FragmentProgram prog;
  const char* message = nullptr;
  CHECK(b.finish(&prog, &message) == Status::Ok);
  RenderState s;
  s.color.address = 0x100000;
  s.color.pitch = 256;
  s.color.width = 64;
  s.color.height = 64;
  s.color.bytes = 256 * 64;
  s.rect.xmax = s.rect.ymax = 63;
  s.program = &prog;
  s.vertex_buffer = 0x40000;
  uint32_t batch[1024];
  IntelMemCommandWriter bw{ArrayView<uint32_t>(batch)};
  CHECK(e.emit(bw, s) == Status::Ok);
  bw = IntelMemCommandWriter(ArrayView<uint32_t>(batch));
  CHECK(e.emit(bw, s) == Status::Ok && bw.count() == 0);
  e.s0_changed(0x2000);
  CHECK(e.emit(bw, s) == Status::Ok && bw.count() == 8 && batch[0] == 0x7d0407f6 && batch[1] == 0x40000);
}

}  // namespace

namespace {
// Flat attributes take the provoking vertex's value (first, or last), POSITION is the window position and FACE the facing (11.10).
void test_flat_face_position() {
  SoftwareVertexPipeline p;
  VertexSetup s = basic();
  s.y_up = false;
  s.format.texcoords[0] = TexCoordFormat::Float4;
  s.texcoord[0] = 0;
  s.format.texcoords[1] = TexCoordFormat::Float4;
  s.format.texcoords[2] = TexCoordFormat::Float4;
  s.window_position_set = 1;
  s.face_set = 2;
  s.flat = 1u << 0;
  CHECK(p.configure(s) && p.vertex_dwords() == 4 + 12);
  ClipVertex v[3] = {cv(-1, -1, 0, 1), cv(1, -1, 0, 1), cv(-1, 1, 0, 1)};   // top left, top right, bottom left: clockwise on screen
  for (uint32_t k = 0; k < 3; ++k) v[k].attributes[0][0] = static_cast<float>(k + 1);
  std::vector<uint32_t> out(256);
  uint32_t n = 0;
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 3);
  const uint32_t vdw = 16;
  for (uint32_t k = 0; k < 3; ++k) {
    CHECK(f_of(out[k * vdw + 4]) == 1.0f);                                   // flat: the first vertex's value
    CHECK(f_of(out[k * vdw + 8]) == f_of(out[k * vdw]) && f_of(out[k * vdw + 9]) == f_of(out[k * vdw + 1]));   // window x, y
    CHECK(f_of(out[k * vdw + 11]) == 1.0f);                                  // 1/w
    CHECK(f_of(out[k * vdw + 12]) == -1.0f);                                 // clockwise: back facing with front_ccw
  }
  s.provoking_last = true;
  s.front_ccw = false;
  CHECK(p.configure(s));
  CHECK(p.triangles(ArrayView<const ClipVertex>(v), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 3);
  for (uint32_t k = 0; k < 3; ++k) CHECK(f_of(out[k * vdw + 4]) == 3.0f && f_of(out[k * vdw + 12]) == 1.0f);
  // Clipped: every piece keeps the facing and the flat value.
  ClipVertex big[3] = {cv(-3, -3, 0, 1), cv(3, -3, 0, 1), cv(-3, 3, 0, 1)};
  for (uint32_t k = 0; k < 3; ++k) big[k].attributes[0][0] = static_cast<float>(k + 5);
  CHECK(p.triangles(ArrayView<const ClipVertex>(big), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n >= 3);
  for (uint32_t k = 0; k < n && k * vdw + 12 < out.size(); ++k) CHECK(f_of(out[k * vdw + 4]) == 7.0f && f_of(out[k * vdw + 12]) == 1.0f);
  // Lines: flat from the provoking end, front facing.
  ClipVertex l[2] = {cv(-0.5f, 0, 0, 1), cv(0.5f, 0, 0, 1)};
  l[0].attributes[0][0] = 4, l[1].attributes[0][0] = 9;
  CHECK(p.lines(ArrayView<const ClipVertex>(l), {}, ArrayView<uint32_t>(out.data(), out.size()), &n) == Status::Ok && n == 2);
  CHECK(f_of(out[4]) == 9.0f && f_of(out[vdw + 4]) == 9.0f && f_of(out[12]) == 1.0f);
  // Refused: a filled set without a format, the same set twice, a set out of range.
  VertexSetup bad = s;
  bad.format.texcoords[2] = TexCoordFormat::None;
  CHECK(!p.configure(bad));
  bad = s;
  bad.face_set = 1;
  CHECK(!p.configure(bad));
  bad = s;
  bad.window_position_set = 8;
  CHECK(!p.configure(bad));
}
}  // namespace

int main() {
  test_half_and_color();
  test_configure();
  test_inside_triangle();
  test_clipping();
  test_indices_and_refusals();
  test_lines_points();
  test_indirect_chunks();
  test_flat_face_position();
  if (g_failed) {
    printf("IntelGen3VertexTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3VertexTest: all checks passed\n");
  return 0;
}
