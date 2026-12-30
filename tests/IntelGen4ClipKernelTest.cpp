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

// The clip kernel of the Intel Gen4 unit (IntelGen4ClipKernel, Gen4Gen5.md 11.8, ExecutionUnitIsa.md 11.12.10) assembled for 965G, G45
// and Ironlake and run on the fixed-function thread model of tests/FakeIntelGen4Eu.hpp. Its output vertices are compared with a
// Sutherland-Hodgman clipper written here from the same definition (plane by plane, edges from the previous vertex, new vertices
// interpolated linearly in clip space at t = d0 / (d0 - d1)).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4Eu.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4ClipKernel.hpp"

using namespace hardware::intel_gen4;
namespace e = hardware::intel_eu;
using fake_intel_gen4_eu::FfThread;
using fake_intel_eu_shader::Placed;

static int g_failed = 0;
static size_t g_most_vertices = 0, g_empty = 0, g_created = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Group kGroups[] = {Group::I965G, Group::G45, Group::Ironlake};
const char* gname(Group g) { return g == Group::I965G ? "965G" : (g == Group::G45 ? "G45" : "Ironlake"); }

uint32_t fb(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }
float bf(uint32_t u) { float v; memcpy(&v, &u, 4); return v; }
bool near(float a, float b) { return fabsf(a - b) <= 2e-4f * (1.0f + fabsf(b)); }

// A vertex: its VUE as rows of 8 dwords (row 0 header and NDC, row 1 from DW0 the clip-space position).
struct Vertex {
  std::vector<float> f;   // nr * 8 floats (the header dwords as bit patterns)
};

struct Planes {
  float user[8][4] = {};
};

float distance(const ClipKernelDesc& d, const Planes& planes, const Vertex& v, uint32_t p) {
  const float x = v.f[8], y = v.f[9], z = v.f[10], w = v.f[11];
  switch (p) {
    case 0: return w + -z;
    case 1: return d.d3d_depth ? z : w + z;
    case 2: return w + -y;
    case 3: return w + y;
    case 4: return w + -x;
    case 5: return w + x;
    default: {
      const float* q = planes.user[p - 6];
      return ((x * q[0] + y * q[1]) + z * q[2]) + w * q[3];
    }
  }
}

Vertex intersect(const Vertex& a, const Vertex& b, float da, float db, uint32_t nr, bool gen4) {
  const float t = da * (1.0f / (da - db));
  Vertex n;
  n.f.assign(nr * 8, 0.0f);
  for (uint32_t i = 8; i < nr * 8; ++i) n.f[i] = (b.f[i] - a.f[i]) * t + a.f[i];
  for (uint32_t i = 0; i < 4; ++i) n.f[i] = a.f[i];
  if (gen4) n.f[3] = bf(fb(a.f[3]) & ~0x40u);
  const float inv = 1.0f / n.f[11];
  for (uint32_t i = 0; i < 4; ++i) n.f[4 + i] = n.f[8 + i] * inv;
  n.f[7] = inv;
  return n;
}

// The reference clipper: the output vertices (empty when the primitive is gone).
std::vector<Vertex> reference(const ClipKernelDesc& d, const Planes& planes, std::vector<Vertex> in, uint32_t mask, uint32_t nr, bool gen4) {
  const uint32_t planes_n = 6 + d.user_planes;
  if (d.primitive == e::ClipPrimitive::Triangle) {
    for (uint32_t p = 0; p < planes_n; ++p) {
      if (!((mask >> p) & 1u)) continue;
      std::vector<Vertex> out;
      Vertex prev = in.back();
      float dp = distance(d, planes, prev, p);
      for (const Vertex& cur : in) {
        const float dc = distance(d, planes, cur, p);
        if (dp >= 0) {
          if (dc >= 0) out.push_back(cur);
          else out.push_back(intersect(prev, cur, dp, dc, nr, gen4));
        } else if (dc >= 0) {
          out.push_back(intersect(prev, cur, dp, dc, nr, gen4));
          out.push_back(cur);
        }
        prev = cur;
        dp = dc;
      }
      in = out;
      if (in.size() < 3) return {};
    }
    return in;
  }
  if (d.primitive == e::ClipPrimitive::Line) {
    for (uint32_t p = 0; p < planes_n; ++p) {
      if (!((mask >> p) & 1u)) continue;
      const float da = distance(d, planes, in[0], p), db = distance(d, planes, in[1], p);
      if (da < 0 && db < 0) return {};
      if (da < 0) in[0] = intersect(in[0], in[1], da, db, nr, gen4);
      else if (db < 0) in[1] = intersect(in[0], in[1], da, db, nr, gen4);
    }
    return in;
  }
  for (uint32_t p = 0; p < planes_n; ++p)
    if (((mask >> p) & 1u) && distance(d, planes, in[0], p) < 0) return {};
  return in;
}

uint32_t outcodes(const ClipKernelDesc& d, const Planes& planes, const std::vector<Vertex>& vs) {
  uint32_t mask = 0;
  for (const Vertex& v : vs)
    for (uint32_t p = 0; p < 6u + d.user_planes; ++p) mask |= uint32_t(distance(d, planes, v, p) < 0) << p;
  return mask;
}

struct Case {
  const char* name;
  float pos[3][4];
};

const Case kTriangles[] = {
    {"inside", {{-0.5f, -0.5f, 0.1f, 1}, {0.5f, -0.5f, 0.2f, 1}, {0, 0.5f, 0.3f, 1}}},
    {"right edge", {{-0.5f, -0.5f, 0, 1}, {1.8f, -0.2f, 0, 1}, {0.2f, 0.6f, 0, 1}}},
    {"two planes", {{-1.6f, -0.5f, 0, 1}, {1.7f, -0.4f, 0.5f, 1.2f}, {0.1f, 2.5f, -0.4f, 1.5f}}},
    {"near plane", {{-0.5f, -0.5f, -2.0f, 1}, {0.5f, -0.5f, 0.5f, 1}, {0, 0.5f, 0.2f, 1}}},
    {"all six", {{-3.0f, -3.0f, -3.0f, 1}, {3.0f, -2.5f, 2.6f, 1}, {0.2f, 3.5f, 0.1f, 1}}},
    {"outside", {{2.0f, 0, 0, 1}, {3.0f, 0.5f, 0, 1}, {2.5f, -0.5f, 0, 1}}},
    {"behind the eye", {{0.2f, 0.1f, 0.5f, -1}, {0.6f, 0.3f, 0.2f, 1}, {-0.5f, 0.4f, 0.1f, 1}}},
};

std::vector<Vertex> make_vertices(const Case& c, uint32_t inputs, uint32_t nr, bool gen4) {
  std::vector<Vertex> vs(inputs);
  for (uint32_t k = 0; k < inputs; ++k) {
    Vertex& v = vs[k];
    v.f.assign(nr * 8, 0.0f);
    const float w = c.pos[k][3];
    v.f[3] = bf(gen4 && w < 0 ? 0x40u : 0u);
    for (uint32_t i = 0; i < 4; ++i) v.f[8 + i] = c.pos[k][i];
    for (uint32_t i = 0; i < 3; ++i) v.f[4 + i] = c.pos[k][i] / w;
    v.f[7] = 1.0f / w;
    for (uint32_t i = 12; i < nr * 8; ++i) v.f[i] = float(i) * 0.25f + float(k) * 3.5f - 1.0f;
  }
  return vs;
}

bool load(Group group, const IntelGen4FfKernel& k, std::vector<Placed>& code) {
  const e::DeviceTraits d = eu_device(group);
  return fake_intel_gen4_eu::decode_program(d, k.code.qwords.view().data(), k.code.qwords.count(), code);
}

void run_case(Group group, const ClipKernelDesc& d, const Case& c, const Planes& planes, uint32_t extra_dw2 = 0, bool no_depth_clip = false) {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  CHECK(build_clip_kernel(arena, group, d, k) == KernelStatus::Ok);
  const uint32_t nr = (d.vue_slots + 1) / 2;
  CHECK(k.vertex_read_length == nr);
  std::vector<Placed> code;
  CHECK(load(group, k, code));
  const bool gen4 = group == Group::I965G;
  const uint32_t inputs = e::clip_input_vertices(d.primitive);
  std::vector<Vertex> vs = make_vertices(c, inputs, nr, gen4);
  // The fixed function's outcodes: the planes the vertices are outside of (fixed in 31:26, user from bit 14).
  const uint32_t mask = outcodes(d, planes, vs);
  uint32_t dw2 = ((mask & 0x3Fu) << 26) | (((mask >> 6) & 0xFFu) << 14) | extra_dw2;
  const uint32_t topology = d.primitive == e::ClipPrimitive::Triangle ? e::prim::kTriList
                            : d.primitive == e::ClipPrimitive::Line ? e::prim::kLineList : e::prim::kPointList;
  dw2 |= topology;
  // Flat slots: the reference sees every vertex with the provoking vertex's value.
  std::vector<Vertex> ref_in = vs;
  const uint32_t provoking = clip_provoking_vertex(d);
  for (uint32_t s = 3; s < d.vue_slots; ++s)
    if ((d.flat_slots >> s) & 1u)
      for (Vertex& v : ref_in)
        for (uint32_t i = 0; i < 4; ++i) v.f[s * 4 + i] = vs[provoking].f[s * 4 + i];
  uint32_t ref_mask = mask;
  if ((gen4 && (extra_dw2 & (1u << 20))) || (extra_dw2 & (1u << 13))) ref_mask |= 0x3F;
  if (no_depth_clip) ref_mask &= ~3u;
  const std::vector<Vertex> expect = reference(d, planes, ref_in, ref_mask, nr, gen4);

  FfThread th(eu_generation(group));
  th.sync_stage = true;
  th.set_r0(0x30, dw2, 0x9);
  uint32_t reg = 1;
  if (d.user_planes) {
    for (uint32_t p = 0; p < 6 + d.user_planes; ++p)
      for (uint32_t i = 0; i < 4; ++i)
        th.m.set_dword(reg + p / 2, (p & 1) * 4 + i, fb(p < 6 ? 0.0f : planes.user[p - 6][i]));   // fixed rows unused by the kernel
    reg += clip_constant_registers(d);
  }
  for (uint32_t v = 0; v < inputs; ++v)
    for (uint32_t r = 0; r < nr; ++r)
      for (uint32_t dw = 0; dw < 8; ++dw) th.m.set_dword(reg + v * nr + r, dw, fb(vs[v].f[r * 8 + dw]));
  const bool ran = th.run(code);
  if (!ran) printf("  [%s %s] %s\n", gname(group), c.name, th.error ? th.error : "?");
  CHECK(ran);
  CHECK(th.ff_syncs == (group == Group::Ironlake ? 1u : 0u));
  if (th.completed.size() != expect.size()) {
    printf("  [%s %s prim %d] %zu vertices, expected %zu\n", gname(group), c.name, int(d.primitive), th.completed.size(), expect.size());
    ++g_failed;
    return;
  }
  const uint32_t out_topology = d.primitive == e::ClipPrimitive::Triangle ? e::prim::kTriFan
                                : d.primitive == e::ClipPrimitive::Line ? e::prim::kLineStrip : e::prim::kPointList;
  g_most_vertices = expect.size() > g_most_vertices ? expect.size() : g_most_vertices;
  g_empty += expect.empty();
  if (expect.empty()) {
    CHECK(!th.messages.empty() && th.messages.back().eot && th.messages.back().rows == 0 && !th.messages.back().used);
    return;
  }
  for (uint32_t i = 0; i < expect.size(); ++i) {
    const fake_intel_gen4_eu::UrbEntry& entry = th.entries[th.completed[i]];
    const uint32_t want_dw2 = (out_topology << 2) | (i == 0 ? 2u : 0u) | (i + 1 == expect.size() ? 1u : 0u);
    CHECK(entry.dw2 == want_dw2);
    CHECK(entry.rows.size() == nr);
    if (entry.rows.size() != nr) continue;
    CHECK(entry.rows[0][3] == fb(expect[i].f[3]));
    bool is_input = false;
    for (const Vertex& v : vs) is_input = is_input || v.f[8] == expect[i].f[8];
    g_created += !is_input;
    for (uint32_t j = 4; j < nr * 8; ++j) {
      const float got = bf(entry.rows[j / 8][j % 8]), want = expect[i].f[j];
      if (!near(got, want)) {
        printf("  [%s %s prim %d] vertex %u dword %u: %g, expected %g\n", gname(group), c.name, int(d.primitive), i, j, got, want);
        ++g_failed;
        break;
      }
    }
  }
  CHECK(th.indirect_accesses > 0);
}

void test_triangles() {
  const Planes none;
  for (Group g : kGroups)
    for (uint32_t slots : {3u, 6u, 11u})
      for (const Case& c : kTriangles) {
        ClipKernelDesc d;
        d.vue_slots = slots;
        run_case(g, d, c, none);
      }
}

void test_d3d_and_flat() {
  const Planes none;
  for (Group g : kGroups) {
    ClipKernelDesc d;
    d.vue_slots = 8;
    d.d3d_depth = true;
    d.flat_slots = (1u << 4) | (1u << 7);
    for (const Case& c : kTriangles) run_case(g, d, c, none);
    d.first_vertex_convention = true;
    for (const Case& c : kTriangles) run_case(g, d, c, none);
  }
}

void test_user_planes() {
  Planes planes;
  const float q[8][4] = {{1, 0, 0, 0.3f}, {0, -1, 0, 0.4f}, {0.5f, 0.5f, 0, 0.2f}, {-1, 0.2f, 0, 0.6f},
                         {0, 0, 1, 0.5f}, {0.3f, -0.7f, 0.1f, 0.5f}, {-0.2f, -0.3f, 0, 0.7f}, {0.1f, 1, 0, 0.45f}};
  memcpy(planes.user, q, sizeof(q));
  for (Group g : kGroups) {
    const uint32_t limit = g == Group::I965G ? 6u : 8u;
    for (uint32_t n : {1u, 3u, limit}) {
      ClipKernelDesc d;
      d.vue_slots = 6;
      d.user_planes = n;
      for (const Case& c : kTriangles) run_case(g, d, c, planes);
      d.primitive = e::ClipPrimitive::Line;
      for (const Case& c : kTriangles) run_case(g, d, c, planes);
      d.primitive = e::ClipPrimitive::Point;
      for (const Case& c : kTriangles) run_case(g, d, c, planes);
    }
  }
}

void test_lines_points() {
  const Planes none;
  for (Group g : kGroups)
    for (uint32_t slots : {3u, 9u}) {
      ClipKernelDesc d;
      d.vue_slots = slots;
      d.primitive = e::ClipPrimitive::Line;
      d.flat_slots = 1u << 5;
      for (const Case& c : kTriangles) run_case(g, d, c, none);
      d.primitive = e::ClipPrimitive::Point;
      d.flat_slots = 0;
      for (const Case& c : kTriangles) run_case(g, d, c, none);
    }
}

// Without depth clipping the near and far planes leave the mask: every class is clipped against x and y only.
void test_depth_clip_off() {
  const Planes none;
  for (Group g : kGroups) {
    ClipKernelDesc d;
    d.vue_slots = 6;
    d.depth_clip = false;
    for (const e::ClipPrimitive prim : {e::ClipPrimitive::Triangle, e::ClipPrimitive::Line, e::ClipPrimitive::Point}) {
      d.primitive = prim;
      for (const Case& c : kTriangles) run_case(g, d, c, none, 0, true);
    }
    // The untrusted outcodes still leave the z planes out.
    d.primitive = e::ClipPrimitive::Triangle;
    for (const Case& c : kTriangles) run_case(g, d, c, none, g == Group::I965G ? 1u << 20 : 1u << 13, true);
  }
}

// --- The rasterizer state: wireframe, culling, depth bias ------------------------------------------------------------------------------

struct RasterCase {
  const char* name;
  float pos[3][4];
};
// Triangles of both windings, inside, clipped against one and several planes, behind the eye, partly outside the depth range.
const RasterCase kRasterTriangles[] = {
    {"inside cw", {{-0.5f, -0.5f, 0.1f, 1}, {0.5f, -0.4f, 0.2f, 1}, {0, 0.5f, 0.3f, 1}}},
    {"inside ccw", {{-0.5f, -0.5f, 0.1f, 1}, {0, 0.5f, 0.3f, 1}, {0.5f, -0.4f, 0.2f, 1}}},
    {"right edge", {{-0.5f, -0.5f, 0.2f, 1}, {1.8f, -0.2f, 0.4f, 1}, {0.2f, 0.6f, 0.6f, 1}}},
    {"two planes ccw", {{-1.6f, -0.5f, 0.1f, 1}, {0.1f, 2.5f, 0.4f, 1.5f}, {1.7f, -0.4f, 0.5f, 1.2f}}},
    {"far plane", {{-0.5f, -0.5f, 0.2f, 1}, {0.6f, -0.5f, 1.8f, 1}, {0, 0.5f, 0.5f, 1}}},
    {"all four", {{-3.0f, -3.0f, 0.3f, 1}, {3.0f, -2.5f, 0.6f, 1}, {0.2f, 3.5f, 0.1f, 1}}},
    {"behind the eye", {{0.2f, 0.1f, 0.5f, -1}, {0.6f, 0.3f, 0.2f, 1}, {-0.5f, 0.4f, 0.1f, 1}}},
    {"steep", {{-0.6f, -0.6f, 0.05f, 1}, {0.6f, -0.55f, 0.9f, 1}, {-0.5f, 0.6f, 0.07f, 1}}},
    {"corner cut", {{-0.5f, -0.5f, 0.3f, 1}, {3.0f, 0.5f, 0.4f, 1}, {0.5f, 3.0f, 0.5f, 1}}},   // the edge 1-2 lies wholly outside
};

struct Flagged {
  Vertex v;
  bool flag = false;   // the edge from this vertex to the next is an edge of the triangle
};

std::vector<Flagged> reference_flagged(const ClipKernelDesc& d, const std::vector<Vertex>& in, uint32_t mask, uint32_t nr, bool gen4) {
  const Planes none;
  std::vector<Flagged> poly;
  for (const Vertex& v : in) poly.push_back({v, true});
  for (uint32_t p = 0; p < 6; ++p) {
    if (!((mask >> p) & 1u)) continue;
    std::vector<Flagged> out;
    Flagged prev = poly.back();
    float dp = distance(d, none, prev.v, p);
    for (const Flagged& cur : poly) {
      const float dc = distance(d, none, cur.v, p);
      if (dp >= 0) {
        if (dc >= 0) out.push_back(cur);
        else out.push_back({intersect(prev.v, cur.v, dp, dc, nr, gen4), false});
      } else if (dc >= 0) {
        out.push_back({intersect(prev.v, cur.v, dp, dc, nr, gen4), prev.flag});
        out.push_back(cur);
      }
      prev = cur;
      dp = dc;
    }
    poly = out;
    if (poly.size() < 3) return {};
  }
  return poly;
}

double det3(const Vertex* v[3], uint32_t a, uint32_t b, uint32_t c) {
  auto at = [&](uint32_t k, uint32_t i) { return double(v[k]->f[8 + i]); };
  return at(0, a) * (at(1, b) * at(2, c) - at(2, b) * at(1, c)) - at(0, b) * (at(1, a) * at(2, c) - at(2, a) * at(1, c)) +
         at(0, c) * (at(1, a) * at(2, b) - at(2, a) * at(1, b));
}

// What the kernel should write: the vertices with their header DW2 in completion order (empty: nothing).
struct Expected {
  std::vector<Vertex> vertices;
  std::vector<uint32_t> dw2;
};

Expected expect_raster(const ClipKernelDesc& d, const ClipRasterInput& ri, const std::vector<Vertex>& in, uint32_t mask, uint32_t nr, bool gen4) {
  Expected x;
  const Vertex* v[3] = {&in[0], &in[1], &in[2]};
  const double nz = det3(v, 0, 1, 3);
  if (nz == 0) return x;
  const bool cw = nz / (double(ri.m00) * double(ri.m11)) > 0;
  const bool back = d.front_ccw ? cw : !cw;
  if (d.wireframe && ((d.cull_back && back) || (d.cull_front && !back))) return x;
  std::vector<Flagged> poly = reference_flagged(d, in, d.depth_clip ? mask : mask & ~3u, nr, gen4);
  if (poly.empty()) return x;
  if (d.depth_bias) {
    const double nx = det3(v, 1, 2, 3), ny = -det3(v, 0, 2, 3);
    const double dzdx = -double(ri.m22) * nx / (nz * double(ri.m00)), dzdy = -double(ri.m22) * ny / (nz * double(ri.m11));
    const float slope = float(fabs(dzdx) > fabs(dzdy) ? fabs(dzdx) : fabs(dzdy));
    float max_z = -3.402823466e38f;
    for (const Flagged& f : poly) {
      const float z = ri.m22 * f.v.f[6] + ri.m32;
      max_z = z > max_z ? z : max_z;
    }
    graphics::DepthBias b;
    b.constant = ri.constant;
    b.slope = ri.slope;
    b.clamp = ri.clamp;
    b.unorm_bits = ri.unorm_bits;
    const float bias = graphics::depth_bias_value(b, slope, max_z);
    const float offset = ri.m22 != 0 ? bias / ri.m22 : 0.0f;
    for (Flagged& f : poly) {
      f.v.f[6] += offset;
      f.v.f[10] += offset * f.v.f[11];
    }
  }
  if (!d.wireframe) {
    for (size_t i = 0; i < poly.size(); ++i) {
      x.vertices.push_back(poly[i].v);
      x.dw2.push_back((uint32_t(e::prim::kTriFan) << 2) | (i == 0 ? 2u : 0u) | (i + 1 == poly.size() ? 1u : 0u));
    }
    return x;
  }
  const uint32_t topology = back ? e::prim::kLineStripBf : e::prim::kLineStrip;
  for (size_t i = 0; i < poly.size(); ++i) {
    if (!poly[i].flag) continue;
    x.vertices.push_back(poly[i].v);
    x.dw2.push_back((topology << 2) | 2u);
    x.vertices.push_back(poly[(i + 1) % poly.size()].v);
    x.dw2.push_back((topology << 2) | 1u);
  }
  return x;
}

uint32_t g_raster_edges = 0, g_raster_back = 0, g_raster_culled = 0, g_raster_biased = 0, g_raster_clipped_edges = 0;

void run_raster_case(Group group, const ClipKernelDesc& d, const RasterCase& c, const ClipRasterInput& ri) {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  CHECK(build_clip_kernel(arena, group, d, k) == KernelStatus::Ok);
  std::vector<Placed> code;
  CHECK(load(group, k, code));
  const bool gen4 = group == Group::I965G;
  const uint32_t nr = (d.vue_slots + 1) / 2;
  Case plain{c.name, {}};
  memcpy(plain.pos, c.pos, sizeof(plain.pos));
  const std::vector<Vertex> vs = make_vertices(plain, 3, nr, gen4);
  const Planes none;
  const uint32_t mask = outcodes(d, none, vs);
  const uint32_t dw2 = ((mask & 0x3Fu) << 26) | e::prim::kTriList;
  // Flat slots: the reference sees every vertex with the provoking vertex's value (the facing and slope use positions only).
  std::vector<Vertex> ref_in = vs;
  const uint32_t provoking = clip_provoking_vertex(d);
  for (uint32_t s = 3; s < d.vue_slots; ++s)
    if ((d.flat_slots >> s) & 1u)
      for (Vertex& v : ref_in)
        for (uint32_t i = 0; i < 4; ++i) v.f[s * 4 + i] = vs[provoking].f[s * 4 + i];
  const Expected want = expect_raster(d, ri, ref_in, mask, nr, gen4);

  FfThread th(eu_generation(group));
  th.sync_stage = true;
  th.set_r0(0x30, dw2, 0x9);
  uint32_t raster[kClipRasterDwords] = {};
  CHECK(fill_clip_raster_constants(ri, ArrayView<uint32_t>(raster, kClipRasterDwords)));
  CHECK(!fill_clip_raster_constants(ri, ArrayView<uint32_t>(raster, 8)));
  const uint32_t constants = clip_constant_registers(d);
  CHECK(constants == 6 && clip_raster_register(d) == 3);
  for (uint32_t i = 0; i < kClipRasterDwords; ++i) th.m.set_dword(1 + clip_raster_register(d) + i / 8, i % 8, raster[i]);
  const uint32_t first = 1 + constants;
  for (uint32_t v = 0; v < 3; ++v)
    for (uint32_t r = 0; r < nr; ++r)
      for (uint32_t dw = 0; dw < 8; ++dw) th.m.set_dword(first + v * nr + r, dw, fb(vs[v].f[r * 8 + dw]));
  const bool ran = th.run(code);
  if (!ran) printf("  [%s %s raster] %s\n", gname(group), c.name, th.error ? th.error : "?");
  CHECK(ran);
  CHECK(th.ff_syncs == (group == Group::Ironlake ? 1u : 0u));
  CHECK(!th.messages.empty() && th.messages.back().eot);
  if (th.completed.size() != want.vertices.size()) {
    printf("  [%s %s raster w%d b%d] %zu vertices, expected %zu\n", gname(group), c.name, int(d.wireframe), int(d.depth_bias), th.completed.size(),
           want.vertices.size());
    ++g_failed;
    return;
  }
  if (want.vertices.empty()) {
    ++g_raster_culled;
    CHECK(th.messages.back().rows == 0 && !th.messages.back().used);
    return;
  }
  if (d.wireframe) {
    g_raster_edges += uint32_t(want.vertices.size() / 2);
    g_raster_back += (want.dw2[0] >> 2) == e::prim::kLineStripBf;
    g_raster_clipped_edges += want.vertices.size() / 2 < 3;
    CHECK(th.messages.back().rows == 0 && !th.messages.back().used);   // the edges end with the header-only write
  }
  g_raster_biased += d.depth_bias;
  for (uint32_t i = 0; i < want.vertices.size(); ++i) {
    const fake_intel_gen4_eu::UrbEntry& entry = th.entries[th.completed[i]];
    CHECK(entry.dw2 == want.dw2[i]);
    CHECK(entry.rows.size() == nr);
    if (entry.rows.size() != nr) continue;
    CHECK(entry.rows[0][3] == fb(want.vertices[i].f[3]));
    for (uint32_t j = 4; j < nr * 8; ++j) {
      const float got = bf(entry.rows[j / 8][j % 8]), w = want.vertices[i].f[j];
      // (the bias's slope comes from a single-precision determinant in the kernel and a double one here)
      const bool ok = (j == 6 || j == 10) ? fabsf(got - w) <= 1e-4f * (1.0f + fabsf(w)) : near(got, w);
      if (!ok) {
        printf("  [%s %s raster w%d b%d] vertex %u dword %u: %.9g, expected %.9g\n", gname(group), c.name, int(d.wireframe), int(d.depth_bias), i, j, got,
               w);
        ++g_failed;
        break;
      }
    }
  }
}

void test_wireframe() {
  ClipRasterInput ri;
  ri.m00 = 320;
  ri.m11 = 240;
  for (Group g : kGroups)
    for (const bool ccw : {true, false})
      for (uint32_t cull = 0; cull < 3; ++cull) {
        ClipKernelDesc d;
        d.vue_slots = 7;
        d.d3d_depth = true;
        d.wireframe = true;
        d.front_ccw = ccw;
        d.cull_back = cull == 1;
        d.cull_front = cull == 2;
        d.flat_slots = 1u << 5;
        for (const RasterCase& c : kRasterTriangles) run_raster_case(g, d, c, ri);
      }
  // A flipped viewport turns the facing round.
  ri.m11 = -240;
  for (Group g : kGroups) {
    ClipKernelDesc d;
    d.vue_slots = 4;
    d.d3d_depth = true;
    d.wireframe = true;
    d.cull_back = true;
    for (const RasterCase& c : kRasterTriangles) run_raster_case(g, d, c, ri);
  }
}

void test_depth_bias() {
  struct Bias {
    float constant, slope, clamp;
    uint8_t bits;
    float m22, m32;
  };
  const Bias kBiases[] = {
      {2000, 0, 0, 0, 1, 0},       {0, 1.5f, 0, 0, 1, 0},          {1000, 2, 0.01f, 0, 1, 0},     {-500, -1, -0.002f, 0, 1, 0},
      {3, 0.5f, 0, 24, 1, 0},       {40, 0.25f, 0, 16, 0.5f, 0.25f}, {1000, 1, 0, 0, -1, 1},        {1000, 1, 0, 0, 0, 0.5f},
      {0, 1e30f, 0, 0, 1, 0},
  };
  for (Group g : kGroups)
    for (const Bias& b : kBiases)
      for (const bool wire : {false, true}) {
        ClipRasterInput ri;
        ri.m00 = 400;
        ri.m11 = 300;
        ri.m22 = b.m22;
        ri.m32 = b.m32;
        ri.constant = b.constant;
        ri.slope = b.slope;
        ri.clamp = b.clamp;
        ri.unorm_bits = b.bits;
        ClipKernelDesc d;
        d.vue_slots = 6;
        d.d3d_depth = true;
        d.depth_bias = true;
        d.wireframe = wire;
        for (const bool clip : {true, false}) {
          d.depth_clip = clip;
          for (const RasterCase& c : kRasterTriangles) run_raster_case(g, d, c, ri);
        }
      }
}

void test_raster_constants() {
  ClipRasterInput ri;
  ri.m00 = 4;
  ri.m11 = -8;
  ri.m22 = 0.5f;
  ri.m32 = 0.25f;
  ri.constant = 7;
  ri.slope = 3;
  ri.clamp = -1;
  ri.unorm_bits = 16;
  uint32_t out[kClipRasterDwords];
  CHECK(fill_clip_raster_constants(ri, ArrayView<uint32_t>(out, kClipRasterDwords)));
  CHECK(bf(out[0]) == 0.25f && bf(out[1]) == -0.125f && bf(out[2]) == 0.5f && bf(out[3]) == 0.25f);
  CHECK(bf(out[4]) == 7 && bf(out[5]) == 3 && bf(out[6]) == -1 && bf(out[7]) == 1.0f / 65535.0f && bf(out[8]) == 2.0f);
  for (uint32_t i = 9; i < kClipRasterDwords; ++i) CHECK(out[i] == 0);
  ri.m00 = 0;
  ri.m22 = 0;
  ri.unorm_bits = 0;
  CHECK(fill_clip_raster_constants(ri, ArrayView<uint32_t>(out, kClipRasterDwords)));
  CHECK(out[0] == 0 && out[7] == 0 && out[8] == 0);
  // The layout: after the plane registers, padded to whole CURBE units.
  ClipKernelDesc d;
  CHECK(!clip_reads_raster(d) && clip_constant_registers(d) == 0);
  d.depth_bias = true;
  CHECK(clip_reads_raster(d) && clip_raster_register(d) == 3 && clip_constant_registers(d) == 6);
  d.user_planes = 2;
  CHECK(clip_raster_register(d) == 4 && clip_constant_registers(d) == 6);
  d.user_planes = 3;
  CHECK(clip_raster_register(d) == 5 && clip_constant_registers(d) == 8);
  d.primitive = e::ClipPrimitive::Line;
  CHECK(!clip_reads_raster(d));
}

// The 965's negative 1/W flag and the bad-outcodes flag: the kernel clips against all six fixed planes.
void test_untrusted_outcodes() {
  const Planes none;
  ClipKernelDesc d;
  d.vue_slots = 5;
  for (const Case& c : kTriangles) {
    run_case(Group::I965G, d, c, none, 1u << 20);
    run_case(Group::G45, d, c, none, 1u << 13);
    run_case(Group::Ironlake, d, c, none, 1u << 13);
  }
}

void test_refusals() {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  ClipKernelDesc d;
  d.vue_slots = 2;
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.vue_slots = 29;
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.vue_slots = 6;
  d.user_planes = 7;
  CHECK(build_clip_kernel(arena, Group::I965G, d, k) == KernelStatus::BadArgument);
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::Ok);
  d.user_planes = 9;
  CHECK(build_clip_kernel(arena, Group::Ironlake, d, k) == KernelStatus::BadArgument);
  d.user_planes = 0;
  d.flat_slots = 1u << 2;
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.flat_slots = 0;
  d.primitive = static_cast<e::ClipPrimitive>(5);
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  // The triangle options on lines and points.
  for (const e::ClipPrimitive prim : {e::ClipPrimitive::Line, e::ClipPrimitive::Point})
    for (uint32_t option = 0; option < 4; ++option) {
      ClipKernelDesc o;
      o.vue_slots = 6;
      o.primitive = prim;
      o.wireframe = option == 0;
      o.depth_bias = option == 1;
      o.cull_back = option == 2;
      o.cull_front = option == 3;
      CHECK(build_clip_kernel(arena, Group::G45, o, k) == KernelStatus::BadArgument);
      o.primitive = e::ClipPrimitive::Triangle;
      CHECK(build_clip_kernel(arena, Group::G45, o, k) == KernelStatus::Ok);
    }
  // Too large: 28 slots, 8 user planes, triangles (3 + 28 pool vertices of 14 registers).
  d.primitive = e::ClipPrimitive::Triangle;
  d.vue_slots = 28;
  d.user_planes = 8;
  CHECK(build_clip_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  CHECK(clip_pool_vertices(d) == 3 + 2 * 14);
  CHECK(clip_constant_registers(d) == 7);
}

void test_out_of_memory() {
  // Every allocation of the build failing in turn, for a plain kernel and one with the rasterizer state.
  for (const bool raster : {false, true}) {
    bool done = false;
    uint32_t failures = 0;
    for (uint32_t n = 0; n < 10000 && !done; ++n) {
      drivertest::DmaArena arena;
      const uint64_t before = arena.live_heap_allocations();
      KernelStatus s;
      {
        IntelGen4FfKernel k(arena);
        arena.fail_after(n);
        ClipKernelDesc d;
        d.vue_slots = 7;
        d.user_planes = 2;
        d.wireframe = raster;
        d.depth_bias = raster;
        s = build_clip_kernel(arena, Group::Ironlake, d, k);
        arena.clear_failures();
      }
      CHECK(s == KernelStatus::Ok || s == KernelStatus::OutOfMemory);
      CHECK(arena.live_heap_allocations() == before);
      failures += s == KernelStatus::OutOfMemory;
      done = s == KernelStatus::Ok;
    }
    CHECK(done && failures > 0);
  }
}

}  // namespace

int main() {
  test_triangles();
  test_d3d_and_flat();
  test_user_planes();
  test_lines_points();
  test_untrusted_outcodes();
  test_depth_clip_off();
  test_raster_constants();
  test_wireframe();
  test_depth_bias();
  // The raster cases must have drawn edges of both facings, culled triangles, kept clipped polygons' plane edges out and biased.
  CHECK(g_raster_edges > 100 && g_raster_back > 10 && g_raster_culled > 10 && g_raster_biased > 100 && g_raster_clipped_edges > 10);
  printf("wireframe: %u edges, %u back-facing primitives, %u culled or empty, %u with fewer than three edges; %u biased\n", g_raster_edges,
         g_raster_back, g_raster_culled, g_raster_clipped_edges, g_raster_biased);
  test_refusals();
  test_out_of_memory();
  // The cases must have exercised clipping: polygons grown past 5 vertices, created vertices, primitives removed.
  CHECK(g_most_vertices >= 6 && g_created > 100 && g_empty > 10);
  printf("largest output %zu vertices, %zu created vertices, %zu primitives removed\n", g_most_vertices, g_created, g_empty);
  if (g_failed) {
    printf("IntelGen4ClipKernelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4ClipKernelTest: all passed\n");
  return 0;
}
