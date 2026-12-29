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

// The 3D command-stream builder of the R600/R700 unit (R600R700/AmdR600Command, docs/Hardware/AMD/R600R700.md 11.1 to 11.13 and
// the rendering rows of section 16). A whole frame (start of stream, targets, state, shaders, resources, flushes, draws, queries,
// stream-out, predication, end of stream) is built for R600, RV610, RV670, RS780 and RV770 and run through the unit's own kernel
// checker (AmdR600Cs), which must accept every packet, register and relocation and the surfaces at each draw. Then the register
// values of the register model are checked against the document: the start-of-stream block and pools per chip, the per-family
// flush bits, the R6xx draw quirks, the guard band, sample locations, blend and depth words, and the refusals, sticky errors and
// every out-of-memory point.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Command.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Cs.hpp"

using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using hardware::amd_radeon::Family;
using Cmd = AmdR600CmdStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kR600 = AmdR600Chip::for_tests(Family::R600, 0x9400);
const AmdR600Chip kRv610 = AmdR600Chip::for_tests(Family::RV610, 0x94C1);
const AmdR600Chip kRv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
const AmdR600Chip kRs780 = AmdR600Chip::for_tests(Family::RS780, 0x9610, true);
const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
const AmdR600Tiling kTiling{4, 2, 256};

// Handles of the test's buffers; each is 1 MiB, 256-byte aligned, linear.
enum : uint32_t { kColour = 11, kProgram = 12, kVertices = 13, kConstants = 14, kTexture = 15, kIndices = 16, kQuery = 17, kStream = 18,
                  kFilled = 19, kDepth = 20 };

// A host float as the builder's bit pattern.
uint32_t F(float v) { return __builtin_bit_cast(uint32_t, v); }
AmdR600Viewport viewport(float x, float y, float w, float h) {
  AmdR600Viewport v;
  v.x = F(x);
  v.y = F(y);
  v.width = F(w);
  v.height = F(h);
  return v;
}

AmdR600FormatId id(const char* name) {
  AmdR600FormatId out = 0;
  if (!find_format(name, &out)) printf("no format %s\n", name);
  return out;
}

// The last value each SET_CONFIG_REG / SET_CONTEXT_REG gave a register, and the other packets, from a finished stream.
struct Model {
  uint32_t reg[512];
  uint32_t value[512];
  uint32_t count = 0;
  uint32_t opcodes[256] = {};   // packets per opcode
  uint32_t events[64] = {};     // EVENT_WRITE per event type
  uint32_t last_coher = 0;      // the last SURFACE_SYNC's CP_COHER_CNTL
  uint32_t surface_syncs = 0;

  bool get(uint32_t r, uint32_t* v) const {
    for (uint32_t i = count; i-- > 0;) {
      if (reg[i] == r) {
        *v = value[i];
        return true;
      }
    }
    return false;
  }
  uint32_t at(uint32_t r) const {
    uint32_t v = 0xDEADBEEF;
    (void)get(r, &v);
    return v;
  }
};

void read_model(ArrayView<const uint32_t> w, Model* m) {
  for (uint64_t i = 0; i < w.size();) {
    const uint32_t h = w[i];
    if ((h >> 30) != 3) {
      ++i;
      continue;
    }
    const uint32_t count = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
    ++m->opcodes[op];
    if ((op == 0x68 || op == 0x69) && i + 1 + count <= w.size()) {
      const uint32_t base = op == 0x68 ? 0x8000 : 0x28000;
      for (uint32_t k = 1; k < count && m->count < 512; ++k) {
        m->reg[m->count] = base + (w[i + 1] + k - 1) * 4;
        m->value[m->count++] = w[i + 1 + k];
      }
    }
    if (op == 0x46) ++m->events[w[i + 1] & 0x3F];
    if (op == 0x43) {
      m->last_coher = w[i + 1];
      ++m->surface_syncs;
    }
    i += 1 + count;
  }
}

// Runs the checker over a copy of the stream with every handle mapped to its own 1 MiB buffer.
AmdR600CsResult check(const AmdR600Chip& chip, const AmdR600CommandStream& s, FakeAmdR600Alloc& alloc) {
  List<uint32_t> ib(alloc);
  CHECK(ib.append(s.words()));
  AmdR600CsRelocation relocs[16];
  const uint64_t n = s.relocations().size();
  CHECK(n <= 16);
  for (uint64_t i = 0; i < n && i < 16; ++i) relocs[i] = {0x10000000ull * (i + 1), 1u << 20, 0};
  AmdR600CsOptions options;
  options.keep_tiling = true;
  return check_cs_stream(chip, kTiling, ib.view(), ArrayView<const AmdR600CsRelocation>(relocs, n < 16 ? n : 16), options);
}

AmdR600ProgramInfo program_info(uint32_t gprs) {
  AmdR600ProgramInfo info;
  info.num_gprs = gprs;
  info.resources = gprs | 1u << 21;
  return info;
}

// A frame that touches every builder call.
void build_frame(const AmdR600Chip& chip, AmdR600CommandStream& s) {
  s.start_of_stream();
  s.gpr_split();
  AmdR600ColourTarget c;
  c.buffer = {kColour, 0};
  c.format = id("B8G8R8A8_UNORM");
  c.pitch = 64;
  c.height = 64;
  s.colour_target(0, c);
  for (uint32_t n = 1; n < 8; ++n) s.colour_target_off(n);
  s.depth_target_off();
  s.framebuffer(64, 64, 1);
  s.multisample(1, 0xFF);
  AmdR600BlendState blend;
  blend.target[0].enable = true;
  blend.target[0].colour_src = 4;   // SRC_ALPHA
  blend.target[0].colour_dst = 5;   // ONE_MINUS_SRC_ALPHA
  s.blend(blend);
  AmdR600DepthStencilState ds;
  s.depth_stencil(ds, AmdR600PixelShaderOutputs{}, false, false);
  AmdR600RasterState rs;
  rs.cull = AmdR600Cull::Front;
  s.rasterizer(rs, 24, false);
  const AmdR600Viewport vp = viewport(0, 0, 64, 64);
  s.viewports(ArrayView<const AmdR600Viewport>(&vp, 1), ArrayView<const AmdR600Scissor>(), false);
  const uint32_t plane[4] = {F(1), 0, 0, 0};
  s.clip_planes(ArrayView<const uint32_t>(plane, 4));
  s.shader(AmdR600ProgramStage::Fetch, {kProgram, 0}, program_info(2));
  s.shader(AmdR600ProgramStage::Vertex, {kProgram, 256}, program_info(3));
  s.shader(AmdR600ProgramStage::Pixel, {kProgram, 512}, program_info(2));
  AmdR600PixelInputs in;
  in.count = 1;
  in.semantic[0] = 1;
  s.pixel_inputs(in, 1, false);
  const uint8_t ids[1] = {1};
  s.vertex_outputs(ArrayView<const uint8_t>(ids, 1), 0);
  s.vertex_buffer(0, {kVertices, 0}, 4096, 16);
  s.constant_buffer(AmdR600ProgramStage::Vertex, 0, {kConstants, 0}, 64);
  AmdR600TextureView tex;
  tex.base = {kTexture, 0};
  tex.mips = {kTexture, 0};
  tex.format = id("R8G8B8A8_UNORM");
  tex.pitch = 64;
  tex.width = 64;
  tex.height = 64;
  s.texture(AmdR600ProgramStage::Pixel, 0, tex);
  AmdR600Sampler smp;
  smp.border = 3;
  s.sampler(AmdR600ProgramStage::Pixel, 0, smp);
  s.flush(kFlushTextures | kFlushVertexBuffers | kFlushConstants);
  s.occlusion_prepare({kQuery, 0}, 1);
  s.query_begin(AmdR600Query::Occlusion, {kQuery, 0});
  s.query_begin(AmdR600Query::PipelineStatistics, {kQuery, 4096});
  s.query_begin(AmdR600Query::TimeElapsed, {kQuery, 8192});
  AmdR600Draw d;
  d.primitive = kPrimTriList;
  d.count = 3;
  s.draw(d);
  d.indexed = true;
  d.indices = {kIndices, 64};
  d.count = 6;
  d.primitive = kPrimPointList;
  s.draw(d);
  s.query_end(AmdR600Query::Occlusion, {kQuery, 0});
  s.query_end(AmdR600Query::PipelineStatistics, {kQuery, 4096});
  s.query_end(AmdR600Query::TimeElapsed, {kQuery, 8192});
  s.query_end(AmdR600Query::Timestamp, {kQuery, 12288});
  // Stream-out: one buffer, then a draw from its filled size.
  const AmdR600BufferRef so[1] = {{kStream, 0}};
  const uint32_t size[1] = {1024}, stride[1] = {4}, offset[1] = {0};
  s.query_begin(AmdR600Query::StreamOutStatistics, {kQuery, 16384});
  s.streamout_begin(ArrayView<const AmdR600BufferRef>(so, 1), ArrayView<const uint32_t>(size, 1), ArrayView<const uint32_t>(stride, 1),
                    ArrayView<const uint32_t>(offset, 1), nullptr);
  d.indexed = false;
  d.primitive = kPrimPointList;
  s.draw(d);
  const AmdR600BufferRef filled[1] = {{kFilled, 0}};
  s.streamout_end(ArrayView<const AmdR600BufferRef>(filled, 1));
  s.query_end(AmdR600Query::StreamOutStatistics, {kQuery, 16384});
  s.flush(kFlushStreamOut | kFlushWait3d);
  s.predication({kQuery, 0}, 1, true, true, chip.capacity().backends ? chip.capacity().backends : 1);
  s.draw_auto(kPrimTriList, 4, {kFilled, 0});
  s.predication_off();
  s.flush(kFlushColour | kFlushPartialPs);
  s.end_of_stream();
}

void test_frames_pass_the_checker() {
  const AmdR600Chip* chips[] = {&kR600, &kRv610, &kRv670, &kRs780, &kRv770};
  for (const AmdR600Chip* chip : chips) {
    FakeAmdR600Alloc alloc;
    {
      AmdR600CommandStream s(*chip, alloc);
      build_frame(*chip, s);
      CHECK(s.status() == Cmd::Ok);
      const AmdR600CsResult r = check(*chip, s, alloc);
      if (r.status != AmdR600CsStatus::Ok) {
        printf("family %u: checker: %s at word %u reg 0x%X\n", static_cast<unsigned>(chip->family()), cs_status_name(r.status), r.word,
               r.reg);
      }
      CHECK(r.status == AmdR600CsStatus::Ok && r.draws == 4);
      Model m;
      read_model(s.words(), &m);
      CHECK(r.relocations == m.opcodes[0x10]);   // every NOP is a relocation
    }
    CHECK(alloc.live() == 0);
  }
}

void test_start_of_stream() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600CommandStream s(kR600, alloc);
    s.start_of_stream();
    s.gpr_split();
    const ArrayView<const uint32_t> w = s.words();
    CHECK(w[0] == (3u << 30 | 0x24u << 8) && w[1] == 0);                          // START_3D_CMDBUF on R600 itself
    CHECK(w[2] == (3u << 30 | 1u << 16 | 0x28u << 8) && w[3] == 0x80000000u && w[4] == 0x80000000u);
    CHECK(w[6] == (0x10u | 4u << 8) && w[8] == 0x19u);                              // PS_PARTIAL_FLUSH, PIPELINESTAT_START
    Model m;
    read_model(w, &m);
    // VC_ENABLE, ALU_INST_PREFER_VECTOR, priorities 0 1 2 3.
    CHECK(m.at(0x8C00) == (1u | 1u << 3 | 1u << 26 | 2u << 28 | 3u << 30));
    CHECK(m.at(0x8C04) == (192u | 56u << 16 | 4u << 28) && m.at(0x8C08) == 0 && m.at(0x8C0C) == (136u | 48u << 8 | 4u << 16 | 4u << 24));
    CHECK(m.at(0x8C10) == (128u | 128u << 16) && m.at(0x8C14) == 0);
    CHECK(m.at(0x9830) == 0x82000000u && m.at(0x9838) == 0x01020204 && m.at(0x286C8) == 1 && m.at(0x8D8C) == 0);
    CHECK(m.at(0x28A40) == 0 && m.at(0x281FC) == 0 && m.at(0x288C4) == 0 && m.at(0x28B28) == 0);
    CHECK(m.at(0x28AB4) == 1 && m.at(0x2820C) == 0xFFFF && m.at(0x28C30) == 0x01000000 && m.at(0x28C3C) == 0xFFFFFFFFu);
    CHECK(m.at(0x28034) == (8192u | 8192u << 16) && m.at(0x288E0) == 0xFFFFFFFFu && m.at(0x28400) == 0xFFFFFFFFu);
    uint32_t v;
    CHECK(!m.get(0x28230, &v) && !m.get(0x28A50, &v));                            // R7xx only
    CHECK(m.opcodes[0x6C] == 3);                                                    // three loop constants
  }
  {
    AmdR600CommandStream s(kRv770, alloc);
    s.start_of_stream();
    s.gpr_split();
    const ArrayView<const uint32_t> w = s.words();
    CHECK(w[0] == (3u << 30 | 1u << 16 | 0x28u << 8));                              // no START_3D_CMDBUF
    Model m;
    read_model(w, &m);
    CHECK(m.at(0x8C04) == (130u | 56u << 16 | 4u << 28) && m.at(0x8C08) == (31u | 31u << 16) &&
          m.at(0x8C0C) == (180u | 60u << 8 | 4u << 16 | 4u << 24) && m.at(0x8C14) == (128u | 128u << 16));
    CHECK(m.at(0x28A50) == 4 && m.at(0x8D8C) == 0x4000 && m.at(0x9830) == 0 && m.at(0x9838) == 0x00420204 && m.at(0x286C8) == 0);
    CHECK(m.at(0x28230) == 0xAAAAAAAAu && m.at(0x28350) == 0 && m.at(0x28354) == 0xF);
  }
  {
    // No vertex cache on RV610: VC_ENABLE clear; its pools.
    AmdR600CommandStream s(kRv610, alloc);
    s.start_of_stream();
    s.gpr_split(40);
    Model m;
    read_model(s.words(), &m);
    CHECK((m.at(0x8C00) & 1) == 0 && m.at(0x8C0C) == (120u | 40u << 8 | 16u << 16 | 16u << 24));
    CHECK(s.status() == Cmd::BadArgument);   // 40 is more than the 36 VS GPRs can give
  }
  {
    AmdR600CommandStream s(kRv770, alloc);
    s.gpr_split(40);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.at(0x8040) == 1u << 15 && m.at(0x8C04) == (121u | 47u << 16 | 4u << 28) && m.at(0x8C08) == (40u | 40u << 16));
  }
  CHECK(alloc.live() == 0);
}

void test_flushes() {
  FakeAmdR600Alloc alloc;
  auto run = [&](const AmdR600Chip& chip, uint32_t what, Model* m) {
    AmdR600CommandStream s(chip, alloc);
    s.flush(what);
    CHECK(s.status() == Cmd::Ok);
    read_model(s.words(), m);
  };
  {
    // R6xx colour: the cache event only, no CB bits.
    Model m;
    run(kR600, kFlushColour, &m);
    CHECK(m.events[0x16] == 1 && m.surface_syncs == 0);
  }
  {
    Model m;
    run(kRv770, kFlushColour, &m);
    CHECK(m.events[0x16] == 1 && m.last_coher == (1u << 25 | 0xFFu << 6 | 1u << 28));
  }
  {
    Model m;
    run(kRv770, kFlushDepth | kFlushDepthMeta | kFlushColourMeta, &m);
    CHECK(m.events[0x2C] == 1 && m.events[0x2E] == 1 && m.last_coher == (1u << 26 | 1u << 14 | 1u << 28 | 1u << 20));
  }
  {
    // RV670 flush bug: CB1_DEST_BASE_ENA and DEST_BASE_0_ENA.
    Model m;
    run(kRv670, kFlushColour, &m);
    CHECK(m.last_coher == (1u << 7 | 1u));
  }
  {
    // Vertex buffers: VC on chips with a vertex cache, TC without; textures TC (+ VC); constants SH + VC.
    Model a, b, c, d;
    run(kRv770, kFlushVertexBuffers, &a);
    run(kRv610, kFlushVertexBuffers, &b);
    run(kRv770, kFlushTextures, &c);
    run(kRv770, kFlushConstants, &d);
    CHECK(a.last_coher == 1u << 24 && b.last_coher == 1u << 23 && c.last_coher == (1u << 23 | 1u << 24) && d.last_coher == (1u << 27 | 1u << 24));
  }
  {
    // R7xx stream-out: SO0..3 + SMX + the shader bits; R6xx: the cache event.
    Model a, b;
    run(kRv770, kFlushStreamOut, &a);
    run(kR600, kFlushStreamOut, &b);
    CHECK(a.last_coher == (0xFu << 2 | 1u << 28 | 1u << 27 | 1u << 24 | 1u << 23) && a.events[0x16] == 0);
    CHECK(b.events[0x16] == 1 && b.last_coher == (1u << 27 | 1u << 24 | 1u << 23));
  }
  {
    Model m;
    run(kRv770, kFlushWait3d | kFlushWaitDma | kFlushPartialPs, &m);
    CHECK(m.at(0x8040) == (1u << 15 | 1u << 8) && m.events[0x10] == 1 && m.surface_syncs == 0);
  }
  CHECK(alloc.live() == 0);
}

void test_draw_quirks() {
  FakeAmdR600Alloc alloc;
  AmdR600RasterState rs;
  rs.cull = AmdR600Cull::Both;
  AmdR600Draw d;
  d.primitive = kPrimPointList;
  d.count = 4;
  d.instances = 3;
  d.index_bias = 7;
  d.start_instance = 2;
  {
    AmdR600CommandStream s(kR600, alloc);
    s.rasterizer(rs, 24, false);
    s.shader(AmdR600ProgramStage::Geometry, {1, 0}, program_info(4));
    s.draw(d);
    Model m;
    read_model(s.words(), &m);
    // PS_PARTIAL_FLUSH before, SQ_NON_EVENT after; CULL_FRONT cleared for points; the GS wait on R600.
    CHECK(m.events[0x10] == 1 && m.events[0x26] == 1 && (m.at(0x28814) & 3) == 2 && m.at(0x8040) == 1u << 15);
    CHECK(m.at(0x8958) == 1 && m.at(0x28408) == 7 && m.opcodes[0x6F] == 1 && m.opcodes[0x2F] == 1 && m.opcodes[0x2D] == 1);
    d.primitive = kPrimTriList;
    s.draw(d);
    Model n;
    read_model(s.words(), &n);
    CHECK((n.at(0x28814) & 3) == 3);
  }
  {
    AmdR600CommandStream s(kRv670, alloc);
    s.shader(AmdR600ProgramStage::Geometry, {1, 0}, program_info(4));
    s.draw(d);
    Model m;
    read_model(s.words(), &m);
    uint32_t v;
    CHECK(m.events[0x26] == 1 && !m.get(0x8040, &v));   // no SMX wait on RV670
  }
  {
    AmdR600CommandStream s(kRv770, alloc);
    s.rasterizer(rs, 24, false);
    d.primitive = kPrimPointList;
    s.draw(d);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.events[0x10] == 0 && m.events[0x26] == 0 && (m.at(0x28814) & 3) == 3);
  }
  {
    // Indexed: INDEX_TYPE, DRAW_INDEX with its relocation; predicated draws carry the predicate bit.
    AmdR600CommandStream s(kRv770, alloc);
    d.indexed = true;
    d.index32 = true;
    d.indices = {5, 16};
    d.predicated = true;
    s.draw(d);
    const ArrayView<const uint32_t> w = s.words();
    bool found = false;
    for (uint64_t i = 0; i + 6 < w.size(); ++i) {
      if ((w[i] >> 30) == 3 && ((w[i] >> 8) & 0xFF) == 0x2B) {
        found = (w[i] & 1) && w[i + 1] == 16 && w[i + 2] == 0 && w[i + 3] == 4 && w[i + 4] == 0 && w[i + 5] == (3u << 30 | 0x10u << 8) &&
                w[i + 6] == 0;
      }
    }
    CHECK(found && s.relocations().size() == 1 && s.relocations()[0] == 5);
    d.indices = {5, 18};   // not 4-byte aligned
    s.draw(d);
    CHECK(s.status() == Cmd::BadArgument);
  }
  CHECK(alloc.live() == 0);
}

// 11.6 geometry pipeline, the GSVS item-size rounding and the RV770 8x sample-shading row of section 16.
void test_geometry() {
  const AmdR600Chip kRv630 = AmdR600Chip::for_tests(Family::RV630, 0x9589);
  CHECK(gsvs_itemsize_rounded(kRv610, 33) == 64 && gsvs_itemsize_rounded(kRv610, 32) == 32 && gsvs_itemsize_rounded(kRv610, 1) == 32);
  CHECK(gsvs_itemsize_rounded(kR600, 17) == 32 && gsvs_itemsize_rounded(kRv670, 16) == 16 && gsvs_itemsize_rounded(kRv630, 3) == 16);
  CHECK(gsvs_itemsize_rounded(kRs780, 17) == 17 && gsvs_itemsize_rounded(kRv770, 17) == 17);
  CHECK(gsvs_itemsize_rounded(kRv610, 0xFFFFFFFFu) == 0xFFFFFFE0u);   // no wrap
  const AmdR600Chip* chips[] = {&kR600, &kRv610, &kRv670, &kRs780, &kRv770};
  for (const AmdR600Chip* chip : chips) {
    FakeAmdR600Alloc alloc;
    {
      AmdR600CommandStream s(*chip, alloc);
      build_frame(*chip, s);
      CHECK(s.status() == Cmd::Ok);
      // Insert a geometry pipeline into a second stream and run it through the checker.
      AmdR600CommandStream g(*chip, alloc);
      g.start_of_stream();
      g.gpr_split(16);
      g.geometry_rings({kStream, 0}, 64 * 1024, {kStream, 128 * 1024}, 256 * 1024);
      AmdR600GeometryState gs;
      gs.enabled = true;
      gs.max_vertices = 200;
      gs.output_primitive = 2;
      gs.vertex_itemsize = 4;
      gs.esgs_itemsize = 8;
      gs.gsvs_itemsize = 17;
      gs.primitive_id = true;
      g.geometry(gs);
      g.end_of_stream();
      CHECK(g.status() == Cmd::Ok);
      const AmdR600CsResult r = check(*chip, g, alloc);
      if (r.status != AmdR600CsStatus::Ok) printf("geometry: %s at word %u reg 0x%X\n", cs_status_name(r.status), r.word, r.reg);
      CHECK(r.status == AmdR600CsStatus::Ok);
      Model m;
      read_model(g.words(), &m);
      CHECK(m.at(0x28A40) == (3u | 2u << 3));   // scenario G, CUT_MODE 256 for 200 vertices
      CHECK(m.at(0x28A6C) == 2 && m.at(0x28AB8) == 1 && m.at(0x28A84) == 1);
      CHECK(m.at(0x288A8) == 8 && m.at(0x288C8) == 4 && m.at(0x288AC) == gsvs_itemsize_rounded(*chip, 17));
      uint32_t v;
      CHECK(chip->r7xx() ? m.at(0x28B38) == 200 : !m.get(0x28B38, &v));
      CHECK(m.at(0x88C8) == 0x80 && m.at(0x88CC) == 0x100 && m.at(0x88E8) == 2);
      CHECK(m.at(0x8C44) == 256 && m.at(0x8C4C) == 1024 && m.at(0x8C48) == (128 * 1024) >> 8);
      CHECK(m.events[0x24] == 2);   // VGT_FLUSH before and after the ring change
      // Off again: scenario off, no vertex count, the item sizes 0.
      AmdR600CommandStream o(*chip, alloc);
      o.geometry(AmdR600GeometryState{});
      Model n;
      read_model(o.words(), &n);
      CHECK(n.at(0x28A40) == 0 && n.at(0x28AB8) == 0 && n.at(0x288AC) == 0 && n.at(0x28A84) == 0);
      // Refusals.
      AmdR600CommandStream b(*chip, alloc);
      gs.max_vertices = 1025;
      b.geometry(gs);
      CHECK(b.status() == Cmd::BadArgument && b.words().size() == 0);
      AmdR600CommandStream c(*chip, alloc);
      c.geometry_rings({kStream, 0x80}, 256, {kStream, 0}, 256);
      CHECK(c.status() == Cmd::BadArgument && c.words().size() == 0);
      AmdR600CommandStream d(*chip, alloc);
      d.geometry_rings({kStream, 0}, 300, {kStream, 0}, 256);
      CHECK(d.status() == Cmd::BadArgument);
      AmdR600CommandStream e(*chip, alloc);
      gs.max_vertices = 4;
      gs.gsvs_itemsize = 0x8000;
      e.geometry(gs);
      CHECK(e.status() == Cmd::BadArgument);
    }
    CHECK(alloc.live() == 0);
  }
  // The SMX wait after draws follows geometry(): on R600 with a geometry shader, none once it is off.
  {
    FakeAmdR600Alloc alloc;
    {
      AmdR600CommandStream s(kR600, alloc);
      AmdR600GeometryState gs;
      gs.enabled = true;
      s.geometry(gs);
      AmdR600Draw d;
      d.count = 3;
      s.draw(d);
      Model m;
      read_model(s.words(), &m);
      CHECK(m.at(0x8040) == 1u << 15);
      AmdR600CommandStream t(kR600, alloc);
      t.geometry(AmdR600GeometryState{});
      t.draw(d);
      Model n;
      read_model(t.words(), &n);
      uint32_t v;
      CHECK(!n.get(0x8040, &v));
    }
    CHECK(alloc.live() == 0);
  }
  // RV770 with 8x MSAA and sample shading: TILE_COVER_DISABLE (bit 13) in PA_SC_MODE_CNTL, also when the samples change later.
  {
    FakeAmdR600Alloc alloc;
    {
      AmdR600RasterState rs;
      rs.multisample = true;
      rs.sample_shading = true;
      AmdR600CommandStream s(kRv770, alloc);
      s.multisample(8, 0xFF);
      s.rasterizer(rs, 24, false);
      Model m;
      read_model(s.words(), &m);
      CHECK((m.at(0x28A4C) >> 13 & 1) == 1);
      s.multisample(4, 0xF);
      Model n;
      read_model(s.words(), &n);
      CHECK((n.at(0x28A4C) >> 13 & 1) == 0);
      const AmdR600Chip* others[] = {&kR600, &kRv670};
      for (const AmdR600Chip* chip : others) {
        AmdR600CommandStream t(*chip, alloc);
        t.multisample(8, 0xFF);
        t.rasterizer(rs, 24, false);
        Model k;
        read_model(t.words(), &k);
        CHECK((k.at(0x28A4C) >> 13 & 1) == 0);
      }
      AmdR600CommandStream u(kRv770, alloc);
      rs.sample_shading = false;
      u.multisample(8, 0xFF);
      u.rasterizer(rs, 24, false);
      Model k;
      read_model(u.words(), &k);
      CHECK((k.at(0x28A4C) >> 13 & 1) == 0);
    }
    CHECK(alloc.live() == 0);
  }
}

void test_values() {
  // Guard band of a 640 x 480 viewport: clip (16383 - 320) / 320 and (16383 - 240) / 240, discard 1.
  const AmdR600GuardBand g = guard_band(viewport(0, 0, 640, 480), 0);
  CHECK(g.horz_clip == F(16063.0f / 320.0f) && g.vert_clip == F(16143.0f / 240.0f) && g.horz_disc == F(1) && g.vert_disc == F(1));
  const AmdR600GuardBand p = guard_band(viewport(0, 0, 640, 480), F(6));
  CHECK(p.horz_disc == F(1.0f + 6.0f / 640.0f) && p.vert_disc == F(1.0f + 6.0f / 480.0f));
  const AmdR600GuardBand z = guard_band(viewport(10, 10, 0, 0), 0);   // a scale of 0 becomes 0.5
  CHECK(z.horz_clip == F((16383.0f - 10.0f) / 0.5f));
  const AmdR600GuardBand o = guard_band(viewport(-0.5f, 2.5f, 10, 10), 0);   // the box is floor / ceil of the corners: -1..10, 2..13
  CHECK(o.horz_clip == F((16383.0f - 4.5f) / 5.5f) && o.vert_clip == F((16383.0f - 7.5f) / 5.5f));
  uint32_t w0, w1, dist;
  sample_locations(4, &w0, &w1, &dist);
  CHECK(w0 == 0xA66A22EEu && w1 == 0 && dist == 6);
  sample_locations(2, &w0, &w1, &dist);
  CHECK(w0 == 0xC44CC44Cu && dist == 4);
  sample_locations(8, &w0, &w1, &dist);
  CHECK(w0 == 0x35B3511Fu && w1 == 0x7BD79DF9u && dist == 7);
  CHECK(pools_of(kRs780).ps_threads == 120 && pools_of(AmdR600Chip::for_tests(Family::RV740, 0x94B3)).ps_gprs == 84);

  FakeAmdR600Alloc alloc;
  {
    AmdR600CommandStream s(kRv770, alloc);
    s.multisample(8, 0x0F);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.at(0x28C1C) == 0x35B3511Fu && m.at(0x28C20) == 0x7BD79DF9u && m.at(0x28C04) == (3u | 7u << 13) && m.at(0x28C48) == 0x0F0F0F0Fu);
    CHECK(m.at(0x28C00) == (1u << 10 | 1u << 9) && ((m.at(0x28D10) >> 21) & 0x1F) == 6);   // RV770 8x: MAX_TILES_IN_DTT 6
  }
  {
    AmdR600CommandStream s(kR600, alloc);
    s.multisample(4, 0xFF);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.at(0x8B44) == 0xA66A22EEu && (m.at(0x28D10) & 3) == 2);   // R6xx MSAA: HiZ forced off
  }
  {
    // Blend: R600 has one CB_BLEND_CONTROL, later chips eight; min/max force factor ONE; logic op replicated; constant floats.
    AmdR600BlendState b;
    b.target[0].enable = true;
    b.target[0].colour_func = 3;
    b.target[0].colour_src = 4;
    b.logic_op_enable = true;
    b.logic_op = 0x6;
    b.constant[0] = F(0.5f);
    AmdR600CommandStream s(kR600, alloc), t(kRv670, alloc);
    s.blend(b);
    t.blend(b);
    Model m, n;
    read_model(s.words(), &m);
    read_model(t.words(), &n);
    CHECK(m.at(0x28804) == (1u | 3u << 5 | 1u << 8 | 1u << 16) && n.at(0x2879C) == m.at(0x28804));
    CHECK(((m.at(0x28808) >> 16) & 0xFF) == 0x66 && ((m.at(0x28808) >> 8) & 0xFF) == 0xFF && m.at(0x28414) == 0x3F000000u);
    // No target bound: SPECIAL_OP DISABLE and an empty target mask.
    CHECK(((m.at(0x28808) >> 4) & 7) == 1 && m.at(0x28238) == 0);
  }
  {
    AmdR600DepthStencilState d;
    d.depth_test = true;
    d.depth_write = true;
    d.depth_func = 3;
    d.stencil = true;
    d.front.func = 7;
    d.front.zpass = 2;
    d.front.ref = 0x12;
    d.alpha_test = true;
    d.alpha_func = 4;
    d.alpha_ref = F(1);
    AmdR600PixelShaderOutputs ps;
    ps.kills = true;
    AmdR600CommandStream s(kRv770, alloc);
    s.depth_stencil(d, ps, true, true);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.at(0x28800) == (1u | 1u << 1 | 1u << 2 | 3u << 4 | 7u << 8 | 2u << 14 | 7u << 20 | 2u << 26));
    CHECK(m.at(0x28430) == (0x12u | 0xFFu << 8 | 0xFFu << 16) && m.at(0x28434) == m.at(0x28430));
    CHECK(m.at(0x28410) == (4u | 1u << 3 | 1u << 8) && m.at(0x28438) == 0x3F800000u);
    CHECK(m.at(0x2880C) == (1u << 6 | 0u << 4));                     // KILL_ENABLE, LATE_Z
    CHECK((m.at(0x28D10) & (1u << 6)) && (m.at(0x28D0C) & (1u << 11)));   // shader z order (alpha test + HTILE); no z-pass counting
  }
  {
    AmdR600RasterState r;
    r.offset_fill = true;
    r.offset_units = F(1);
    r.offset_scale = F(2);
    r.point_size = F(4);
    r.rasterizer_discard = true;
    AmdR600CommandStream s(kR600, alloc), t(kRv770, alloc);
    s.rasterizer(r, 16, false);
    t.rasterizer(r, 0, true);
    Model m, n;
    read_model(s.words(), &m);
    read_model(t.words(), &n);
    CHECK(m.at(0x28DF8) == (0xF0u) && m.at(0x28E00) == 0x42000000u && m.at(0x28E04) == 0x40800000u);   // -16; 32.0; 4.0
    CHECK(n.at(0x28DF8) == (0xE9u | 1u << 8) && n.at(0x28E04) == 0x3F800000u);                          // -23 float; 1.0
    CHECK(m.at(0x28A00) == (32u | 32u << 16) && m.at(0x28350) == 1 && (n.at(0x28810) & (1u << 22)));
    CHECK((m.at(0x28A4C) & (1u << 8)) && (n.at(0x28A4C) & (1u << 16 | 1u << 20 | 1u << 22)) == (1u << 16 | 1u << 20 | 1u << 22));
    CHECK(n.at(0x28C08) == (1u | 2u << 1 | 5u << 3) && n.at(0x28818) == 0x43F);
  }
  {
    // Viewport transform, depth range, scissor from the viewport box; sampler LODs in 4.6 (bias signed 12 bits).
    AmdR600CommandStream s(kRv770, alloc);
    const AmdR600Viewport v = viewport(0, 0, 640, 480);
    s.viewports(ArrayView<const AmdR600Viewport>(&v, 1), ArrayView<const AmdR600Scissor>(), false);
    AmdR600Sampler smp;
    smp.min_lod = F(1.5f);
    smp.max_lod = F(100.0f);
    smp.lod_bias = F(-1.0f);
    s.sampler(AmdR600ProgramStage::Vertex, 2, smp);
    CHECK(s.status() == Cmd::Ok);
    Model m;
    read_model(s.words(), &m);
    CHECK(m.at(0x2843C) == F(320) && m.at(0x28440) == F(320) && m.at(0x28444) == F(240) && m.at(0x28448) == F(240) &&
          m.at(0x2844C) == F(0.5f) && m.at(0x28450) == F(0.5f));
    CHECK(m.at(0x282D0) == F(0) && m.at(0x282D4) == F(1));
    CHECK(m.at(0x28250) == (1u << 31) && m.at(0x28254) == (640u | 480u << 16));
    const ArrayView<const uint32_t> w = s.words();
    bool found = false;
    for (uint64_t i = 0; i + 4 < w.size(); ++i) {
      if ((w[i] >> 30) == 3 && ((w[i] >> 8) & 0xFF) == 0x6E) {
        found = w[i + 1] == (18u + 2u) * 3 && w[i + 3] == (96u | (15u * 64u) << 10 | (0xFC0u) << 20) && w[i + 4] == 1u << 31;
      }
    }
    CHECK(found);
  }
  CHECK(alloc.live() == 0);
}

void test_refusals() {
  FakeAmdR600Alloc alloc;
  AmdR600CommandStream s(kRv770, alloc);
  s.start_of_stream();
  const uint64_t before = s.words().size();
  AmdR600ColourTarget c;
  c.buffer = {1, 0};
  c.format = id("B8G8R8A8_UNORM");
  c.pitch = 12;   // not a multiple of 8
  c.height = 64;
  s.colour_target(0, c);
  CHECK(s.status() == Cmd::BadArgument && s.words().size() == before);
  s.flush(kFlushColour);   // sticky
  CHECK(s.words().size() == before);
  for (int which = 0; which < 14; ++which) {
    AmdR600CommandStream t(kRv770, alloc);
    switch (which) {
      case 0: c.pitch = 64; c.format = id("DXT1_RGB"); t.colour_target(0, c); break;
      case 1: c.format = id("B8G8R8A8_UNORM"); c.buffer.offset = 128; t.colour_target(0, c); break;
      case 2: { AmdR600DepthTarget d; d.format = id("Z24_UNORM_S8_UINT"); d.pitch = 64; d.height = 64; d.mode = AmdR600ArrayMode::LinearAligned; t.depth_target(d); break; }
      case 3: t.multisample(3, 0xFF); break;
      case 4: t.shader(AmdR600ProgramStage::Pixel, {1, 100}, program_info(1)); break;
      case 5: t.vertex_buffer(16, {1, 0}, 16, 4); break;
      case 6: t.constant_buffer(AmdR600ProgramStage::Fetch, 0, {1, 0}, 16); break;
      case 7: { AmdR600Sampler smp; smp.mip = 3; t.sampler(AmdR600ProgramStage::Pixel, 0, smp); break; }
      case 8: { AmdR600Draw d; d.primitive = 9; d.count = 3; t.draw(d); break; }
      case 9: t.predication({1, 8}, 1, true, true, 1); break;
      case 10: { const AmdR600BufferRef f[1] = {{1, 0}}; t.streamout_end(ArrayView<const AmdR600BufferRef>(f, 1)); break; }
      case 11: t.query_begin(AmdR600Query::Occlusion, {1, 4}); break;
      case 12: { const AmdR600Viewport v[17] = {}; t.viewports(ArrayView<const AmdR600Viewport>(v, 17), ArrayView<const AmdR600Scissor>(), false); break; }
      case 13: t.context1(0x29000, 0); break;
    }
    CHECK(t.status() == Cmd::BadArgument && t.words().size() == 0);
  }
  {
    // Stream-out left running at the end of the stream.
    AmdR600CommandStream t(kRv770, alloc);
    const AmdR600BufferRef so[1] = {{1, 0}};
    const uint32_t one[1] = {64}, four[1] = {4}, zero[1] = {0};
    t.streamout_begin(ArrayView<const AmdR600BufferRef>(so, 1), ArrayView<const uint32_t>(one, 1), ArrayView<const uint32_t>(four, 1),
                      ArrayView<const uint32_t>(zero, 1), nullptr);
    CHECK(t.status() == Cmd::Ok);
    t.end_of_stream();
    CHECK(t.status() == Cmd::BadArgument);
  }
  {
    // Drawing nothing emits nothing.
    AmdR600CommandStream t(kRv770, alloc);
    AmdR600Draw d;
    t.draw(d);
    CHECK(t.status() == Cmd::Ok && t.words().size() == 0);
  }
  CHECK(cmd_status_name(Cmd::OutOfMemory)[0] == 'o');
}

void test_out_of_memory() {
  FakeAmdR600Alloc alloc;
  bool reached = false;
  for (int64_t n = 0; n < 200 && !reached; ++n) {
    alloc.fail_after(n);
    Cmd status;
    {
      AmdR600CommandStream s(kRv770, alloc);
      build_frame(kRv770, s);
      status = s.status();
      CHECK(status == Cmd::Ok || status == Cmd::OutOfMemory);
    }
    CHECK(alloc.live() == 0);
    reached = status == Cmd::Ok && alloc.failures() == 0;
  }
  alloc.fail_after(-1);
  CHECK(reached);
}

}  // namespace

int main() {
  test_frames_pass_the_checker();
  test_start_of_stream();
  test_flushes();
  test_draw_quirks();
  test_geometry();
  test_values();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("AmdR600CommandTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600CommandTest: all passed\n");
  return 0;
}
