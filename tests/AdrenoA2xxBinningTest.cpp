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

// Host test of A20x hardware binning (AdrenoA2xxBinning, compile_tgsi_binning; docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "A20x hardware binning", M1):
// the pipe layout and tile codes, the stream and mapping constants against the document's formulas computed on the host, every packet builder and
// its refusals, the in-place rewrite of CP_DRAW_INDX_BIN (both forms, every refusal), and the binning variant of a vertex shader: its CF layout (8
// ALLOC MEMORY / EXEC pairs), the eA and eM0 instructions (absolute constants through bit 61), the exports run on the shader-core model for each pipe
// count after patch_binning_pipes, its refusals, and memory failure.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxShader.hpp"
#include "FakeAdrenoA2xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using namespace a2xxtest;
using drivertest::DmaArena;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena* g_arena = nullptr;

float float_of(uint32_t bits) {
  float f;
  memcpy(&f, &bits, 4);
  return f;
}
// Within `ulps` units in the last place.
bool close_bits(uint32_t got, float want, uint32_t ulps = 1) {
  const uint32_t w = bits_of(want);
  if ((got ^ w) & 0x80000000u) return got == w || (fabsf(float_of(got)) == 0 && want == 0);
  const uint32_t d = got > w ? got - w : w - got;
  return d <= ulps;
}

BinPlan plan_of(uint32_t nx, uint32_t ny, uint32_t bin_w = 128, uint32_t bin_h = 96, uint32_t ox = 0, uint32_t oy = 0) {
  BinPlan p;
  p.nx = nx;
  p.ny = ny;
  p.bin_w = bin_w;
  p.bin_h = bin_h;
  p.origin_x = ox;
  p.origin_y = oy;
  p.width = nx * bin_w;
  p.height = ny * bin_h;
  return p;
}

void test_pipes() {
  PipePlan pp;
  CHECK(!plan_pipes(plan_of(1, 1), pp) && pp.pipes() == 0);
  CHECK(!plan_pipes(plan_of(2, 1), pp));              // 2 tiles: not binned
  CHECK(!plan_pipes(plan_of(1, 2), pp));
  CHECK(plan_pipes(plan_of(3, 1), pp) && pp.columns == 1 && pp.rows == 1);
  CHECK(plan_pipes(plan_of(6, 6), pp) && pp.pipes() == 1);
  CHECK(plan_pipes(plan_of(7, 6), pp) && pp.columns == 2 && pp.rows == 1);
  CHECK(plan_pipes(plan_of(24, 12), pp) && pp.columns == 4 && pp.rows == 2 && pp.pipes() == 8);
  CHECK(!plan_pipes(plan_of(25, 12), pp) && pp.pipes() == 0);   // 10 pipes
  CHECK(!plan_pipes(plan_of(13, 13), pp));                      // 9 pipes
  CHECK(!plan_pipes(plan_of(4, 1, 0, 32), pp));                 // no bin size

  // Pipe of a tile and its code: ((row % 6 + 1) << 3) | (column % 6 + 1).
  CHECK(plan_pipes(plan_of(13, 7), pp) && pp.columns == 3 && pp.rows == 2);
  const auto t = [](uint32_t column, uint32_t row) {
    Tile tile;
    tile.column = column;
    tile.row = row;
    return tile;
  };
  CHECK_EQ(tile_pipe(pp, t(0, 0)), 0);
  CHECK_EQ(tile_pipe(pp, t(5, 5)), 0);
  CHECK_EQ(tile_pipe(pp, t(6, 0)), 1);
  CHECK_EQ(tile_pipe(pp, t(12, 0)), 2);
  CHECK_EQ(tile_pipe(pp, t(0, 6)), 3);
  CHECK_EQ(tile_pipe(pp, t(12, 6)), 5);
  CHECK_EQ(tile_bin_code(t(0, 0)), 0x09);
  CHECK_EQ(tile_bin_code(t(5, 5)), 0x36);
  CHECK_EQ(tile_bin_code(t(6, 0)), 0x09);
  CHECK_EQ(tile_bin_code(t(8, 7)), (2u << 3) | 3u);
  for (uint32_t r = 0; r < 12; ++r) {
    for (uint32_t c = 0; c < 12; ++c) {
      const uint32_t code = tile_bin_code(t(c, r));
      CHECK(reg::kVgtCurrentBinIdMin_Row.take(code) >= 1 && reg::kVgtCurrentBinIdMin_Row.take(code) <= 6);
      CHECK(reg::kVgtCurrentBinIdMin_Column.take(code) >= 1 && reg::kVgtCurrentBinIdMin_Column.take(code) <= 6);
    }
  }
}

void test_constants() {
  CHECK_EQ(bin_stream_bytes(0), 0);
  CHECK_EQ(bin_stream_bytes(1), 0x10000);
  CHECK_EQ(bin_stream_bytes(0x10000), 0x10000);
  CHECK_EQ(bin_stream_bytes(0x10001), 0x20000);
  CHECK_EQ(bin_stream_bytes(0x7F0000), 0x7F0000);
  CHECK_EQ(bin_stream_bytes(0x7F0001), 0);   // aligned it no longer fits W [22:0]
  CHECK_EQ(bin_stream_bytes(0xFFFFFFFFu), 0);

  uint32_t s[4] = {};
  CHECK(bin_stream_constant(0x00123400, 0x20000, s));
  CHECK_EQ(s[0], (0x00123400u >> 2) | 0x40000000u);
  CHECK_EQ(s[1], 0);
  CHECK_EQ(s[2], 0x4B00D000u);
  CHECK_EQ(s[3], 0x4B000000u | 0x20000u);
  CHECK(bin_stream_constant(0xFFFFFFFCu, 0x10000, s) && s[0] == (0x3FFFFFFFu | 0x40000000u));
  CHECK(!bin_stream_constant(0x00123402, 0x10000, s));
  CHECK(!bin_stream_constant(0x00123400, 0, s));
  CHECK(!bin_stream_constant(0x00123400, 0x800000, s));

  // The mapping against the document: mul = 1 / (bin x 8), off = -pipe origin / 8 + 0.125 - mul x area origin, both x 256/255.
  const BinPlan plans[] = {plan_of(24, 12, 128, 96), plan_of(13, 7, 512, 32, 64, 32), plan_of(3, 1, 32, 8192), plan_of(18, 12, 96, 160, 4096, 0)};
  for (const BinPlan& plan : plans) {
    PipePlan pp;
    CHECK(plan_pipes(plan, pp));
    for (uint32_t pipe = 0; pipe < pp.pipes(); ++pipe) {
      uint32_t m[8] = {};
      CHECK(bin_pipe_constants(plan, pp, pipe, m));
      const double px = 6.0 * (pipe % pp.columns), py = 6.0 * (pipe / pp.columns);
      const double mx = 1.0 / (plan.bin_w * 8.0), my = 1.0 / (plan.bin_h * 8.0);
      const double ox = (-px / 8 + 0.125 - mx * plan.origin_x) * 256.0 / 255.0, oy = (-py / 8 + 0.125 - my * plan.origin_y) * 256.0 / 255.0;
      CHECK(close_bits(m[0], static_cast<float>(ox)));
      CHECK(close_bits(m[1], static_cast<float>(oy)));
      CHECK_EQ(m[2], bits_of(0.5f));
      CHECK_EQ(m[3], 0);
      CHECK(close_bits(m[4], static_cast<float>(mx * 256.0 / 255.0)));
      CHECK(close_bits(m[5], static_cast<float>(my * 256.0 / 255.0)));
      CHECK_EQ(m[6], 0);
      CHECK_EQ(m[7], 0);
      // A window position in the pipe's tile (c, r) maps into the eighth c + 1 (x) and r + 1 (y); outside the pipe into 0 or 7.
      for (int c = -1; c <= 6; ++c) {
        const double wx = plan.origin_x + (px + c + 0.5) * plan.bin_w;
        const double v = float_of(m[4]) * wx + float_of(m[0]);
        const int eighth = static_cast<int>(floor(v * 255.0 / 256.0 * 8.0));
        CHECK(eighth == c + 1);
      }
    }
    uint32_t m[8];
    CHECK(!bin_pipe_constants(plan, pp, pp.pipes(), m));
  }
  uint32_t m[8];
  CHECK(!bin_pipe_constants(plan_of(4, 1), PipePlan(), 0, m));

  // The frame's constants: absolute C3 onward, then VS C67 onward.
  const BinPlan plan = plan_of(13, 7, 64, 64);
  PipePlan pp;
  CHECK(plan_pipes(plan, pp) && pp.pipes() == 6);
  const uint32_t addresses[6] = {0x100000, 0x110000, 0x120000, 0x130000, 0x140000, 0x150000};
  List<uint32_t> list(*g_arena);
  StreamWriter w(adreno_cs::Generation::A2xx, list);
  emit_bin_frame_constants(w, plan, pp, ArrayView<const uint32_t>(addresses), 0x10000);
  CHECK(w.ok());
  const std::vector<Item> items = parse(list);
  CHECK(items.size() == 2 && items[0].opcode == 0x2d && items[1].opcode == 0x2d);
  if (items.size() == 2) {
    CHECK_EQ(items[0].payload[0], 0x0000000Cu);
    CHECK_EQ(items[0].payload.size(), 1 + 6 * 4);
    CHECK_EQ(items[0].payload[1 + 4 * 5], (0x150000u >> 2) | 0x40000000u);
    CHECK_EQ(items[0].payload[4 + 4 * 5], 0x4B010000u);
    CHECK_EQ(items[1].payload[0], 0x0000018Cu);
    CHECK_EQ(items[1].payload.size(), 1 + 6 * 8);
    uint32_t m5[8];
    CHECK(bin_pipe_constants(plan, pp, 5, m5));
    CHECK(memcmp(&items[1].payload[1 + 5 * 8], m5, sizeof(m5)) == 0);
  }
  const auto refused = [&](ArrayView<const uint32_t> a, uint32_t bytes, const PipePlan& p) {
    List<uint32_t> l(*g_arena);
    StreamWriter r(adreno_cs::Generation::A2xx, l);
    emit_bin_frame_constants(r, plan, p, a, bytes);
    return !r.ok() && l.count() == 0;
  };
  CHECK(refused(ArrayView<const uint32_t>(addresses).first(5), 0x10000, pp));   // one address short
  CHECK(refused(ArrayView<const uint32_t>(addresses), 0, pp));                  // no stream
  CHECK(refused(ArrayView<const uint32_t>(addresses), 0x10000, PipePlan()));    // no pipes
  const uint32_t misaligned[6] = {0x100000, 0x110002, 0x120000, 0x130000, 0x140000, 0x150000};
  CHECK(refused(ArrayView<const uint32_t>(misaligned), 0x10000, pp));

  // VS C64 = (vertices, 0, 0, 0) at header 0x180.
  List<uint32_t> c64(*g_arena);
  StreamWriter w64(adreno_cs::Generation::A2xx, c64);
  emit_bin_vertex_offset(w64, 12345);
  const std::vector<Item> i64 = parse(c64);
  CHECK(i64.size() == 1 && i64[0].opcode == 0x2d && i64[0].payload.size() == 5 && i64[0].payload[0] == 0x180 && i64[0].payload[1] == bits_of(12345.0f) &&
        i64[0].payload[2] == 0 && i64[0].payload[4] == 0);
}

void test_packets() {
  const uint32_t cntl = bin_program_cntl(7);
  CHECK_EQ(reg::kSqProgramCntl_VsRegs.take(cntl), 7);
  CHECK_EQ(reg::kSqProgramCntl_PsRegs.take(cntl), 0x80);
  CHECK_EQ(reg::kSqProgramCntl_VsExportMode.take(cntl), 0);
  CHECK_EQ(reg::kSqProgramCntl_VsExportCount.take(cntl), 0);
  CHECK_EQ(reg::kSqProgramCntl_GenIndexVtx.take(cntl), 1);
  CHECK_EQ(reg::kSqProgramCntl_PsExportMode.take(cntl), 2);
  CHECK_EQ((reg::kSqProgramCntl_VsResource.take(cntl) & reg::kSqProgramCntl_PsResource.take(cntl)), 1);
  CHECK_EQ(bin_mode_control(), 1u << 30);

  {
    List<uint32_t> list(*g_arena);
    StreamWriter w(adreno_cs::Generation::A2xx, list);
    emit_bin_pass(w, 0x200000, 77);
    CHECK(w.ok());
    const std::vector<Item> items = parse(list);
    CHECK(matches(items, 0, {R(reg::kVgtVertexReuseBlockCntl, 0), P(0x37), R(reg::kVgtVertexReuseBlockCntl, 2)}));
    if (items.size() == 3) CHECK(items[1].payload[0] == 0x200000 && items[1].payload[1] == 77);
    List<uint32_t> bad(*g_arena);
    StreamWriter b(adreno_cs::Generation::A2xx, bad);
    emit_bin_pass(b, 0x200002, 77);
    CHECK(!b.ok() && bad.count() == 0);
    List<uint32_t> bad2(*g_arena);
    StreamWriter b2(adreno_cs::Generation::A2xx, bad2);
    emit_bin_pass(b2, 0x200000, 0);
    CHECK(!b2.ok() && bad2.count() == 0);
  }
  {
    List<uint32_t> list(*g_arena);
    StreamWriter w(adreno_cs::Generation::A2xx, list);
    Tile t;
    t.column = 7;
    t.row = 2;
    emit_bin_tile(w, t, 0x330000);
    CHECK(w.ok());
    const std::vector<Item> items = parse(list);
    CHECK(matches(items, 0, {R(reg::kVgtCurrentBinIdMin, 0x1A), R(reg::kVgtCurrentBinIdMax, 0x1A), P(0x4b)}));
    if (items.size() == 3) CHECK(items[2].payload.size() == 1 && items[2].payload[0] == 0x330000);
    List<uint32_t> bad(*g_arena);
    StreamWriter b(adreno_cs::Generation::A2xx, bad);
    emit_bin_tile(b, t, 0);
    CHECK(!b.ok() && bad.count() == 0);
  }

  // Which draws read bin data.
  const ChipInfo& a200 = chip_info(Model::A200);
  const ChipInfo& a220 = chip_info(Model::A220);
  DrawCall d;
  d.prim = Primitive::TriList;
  d.source = IndexSource::AutoIndex;
  d.first = 30;
  d.count = 300;
  d.dummy_indices_address = 0x4040;
  CHECK(draw_bins(a200, d));
  CHECK(!draw_bins(a220, d));
  DrawCall p = d;
  p.prim = Primitive::PointListPsize;
  CHECK(!draw_bins(a200, p));
  p.prim = Primitive::PointList;
  CHECK(!draw_bins(a200, p));
  DrawCall big = d;
  big.count = kMaxDrawVertices + 1;
  CHECK(!draw_bins(a200, big));
  big.count = kMaxDrawVertices;
  CHECK(draw_bins(a200, big));
  DrawCall dma = d;
  dma.source = IndexSource::Dma;
  dma.index_address = 0x8000;
  CHECK(!draw_bins(a200, dma));
  DrawCall nodummy = d;
  nodummy.dummy_indices_address = 0;
  CHECK(!draw_bins(a200, nodummy));

  // The draw: VGT_INDX_OFFSET, TC invalidate, the DMA workaround, CP_DRAW_INDX_BIN, CP_WAIT_FOR_IDLE.
  List<uint32_t> list(*g_arena);
  list.push_back(0x80000000u);   // something before the writer's start
  StreamWriter w(adreno_cs::Generation::A2xx, list);
  d.face_cull = FaceCull::Back;
  const uint32_t at = emit_bin_draw(w, a200, d, 4321);
  CHECK(w.ok());
  const std::vector<Item> items = parse(list);
  CHECK(matches(items, 0, {R(reg::kVgtIndxOffset, 30), R(reg::kTcCntlStatus, 1), P(0x52), P(0x34), P(0x34), P(0x26)}));
  const uint32_t initiator = a20x_initiator(Primitive::TriList, IndexSource::AutoIndex, IndexSize::Bits16, 300, FaceCull::Back);
  if (items.size() == 6) {
    CHECK(items[4].payload == std::vector<uint32_t>({0u, initiator | (3u << 14), 4321u, 300u}));
    CHECK(items[3].payload[1] == kA20xDummyInitiator && items[3].payload[4] == 0x4040);
  }
  CHECK_EQ(list[1 + at] >> 30, 3);
  CHECK_EQ((list[1 + at] >> 8) & 0xFF, 0x34);
  CHECK_EQ(list[1 + at + 3], 4321);

  // The rewrite: NOP [0], CP_DRAW_INDX [0, initiator without bits 14 and 15], the same length.
  const uint64_t length = list.count();
  CHECK(rewrite_bin_draw(list.view(), 1 + at));
  CHECK_EQ(list.count(), length);
  const std::vector<Item> after = parse(list);
  CHECK(matches(after, 0, {R(reg::kVgtIndxOffset, 30), R(reg::kTcCntlStatus, 1), P(0x52), P(0x34), P(0x10), P(0x22), P(0x26)}));
  if (after.size() == 7) {
    CHECK(after[4].payload == std::vector<uint32_t>({0u}));
    CHECK(after[5].payload == std::vector<uint32_t>({0u, initiator}));
  }
  CHECK(!rewrite_bin_draw(list.view(), 1 + at));     // already rewritten: a NOP there now
  CHECK(!rewrite_bin_draw(list.view(), length));     // past the end

  // The DMA form (7 dwords) keeps its index address and size; a truncated or foreign packet is refused unchanged.
  const uint32_t dma_init = a20x_initiator(Primitive::TriStrip, IndexSource::Dma, IndexSize::Bits32, 9) | (3u << 14);
  uint32_t ib[7] = {adreno_cs::pkt3(0x34, 6), 0, dma_init, 12, 9, 0x9000, 36};
  CHECK(rewrite_bin_draw(ArrayView<uint32_t>(ib), 0));
  const uint32_t want[7] = {adreno_cs::pkt3(0x10, 1), 0, adreno_cs::pkt3(0x22, 4), 0, dma_init & ~(3u << 14), 0x9000, 36};
  CHECK(memcmp(ib, want, sizeof(ib)) == 0);
  uint32_t cut[6] = {adreno_cs::pkt3(0x34, 6), 0, dma_init, 12, 9, 0x9000};
  uint32_t cut_copy[6];
  memcpy(cut_copy, cut, sizeof(cut));
  CHECK(!rewrite_bin_draw(ArrayView<uint32_t>(cut), 0));
  CHECK(memcmp(cut, cut_copy, sizeof(cut)) == 0);
  uint32_t odd[6] = {adreno_cs::pkt3(0x34, 5), 0, dma_init, 12, 9, 0x9000};
  CHECK(!rewrite_bin_draw(ArrayView<uint32_t>(odd), 0));
  uint32_t other[5] = {adreno_cs::pkt3(0x22, 4), 0, 0, 0, 0};
  CHECK(!rewrite_bin_draw(ArrayView<uint32_t>(other), 0));
  uint32_t type0[5] = {0x00032000u, 0, 0, 0, 0};
  CHECK(!rewrite_bin_draw(ArrayView<uint32_t>(type0), 0));

  // A draw that does not bin is refused with nothing appended.
  List<uint32_t> bad(*g_arena);
  StreamWriter b(adreno_cs::Generation::A2xx, bad);
  (void)emit_bin_draw(b, a220, d, 0);
  CHECK(!b.ok() && bad.count() == 0);
}

// --- The binning variant ---

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : binary(std::make_unique<gpu::ShaderBinary>(a)) {}
  std::unique_ptr<gpu::ShaderBinary> binary;
  ShaderError error = ShaderError::None;
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w(binary->code.size() / 4);
    for (size_t i = 0; i < w.size(); ++i) {
      const ConstByteView b = binary->code.view().subview(i * 4, 4);
      w[i] = b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24;
    }
    return w;
  }
};

Compiled compile_binning(allocators::IAllocator& allocator, const std::string& text, bool vertex = true) {
  Compiled c(allocator);
  AdrenoA2xxShaderBackend backend(allocator);
  gpu::ShaderSource src;
  src.stage = vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  src.text = StringView(text.c_str(), text.size());
  c.error = backend.compile_binning(src, gpu::ShaderOptions(), *c.binary);
  return c;
}

Vec4 v4(float x, float y, float z, float w) {
  Vec4 v;
  v[0] = x;
  v[1] = y;
  v[2] = z;
  v[3] = w;
  return v;
}

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], PSIZE\nDCL CONST[0..1]\nDCL TEMP[0]\n"
    "0: MUL TEMP[0], IN[0], CONST[0]\n1: ADD OUT[0], TEMP[0], CONST[1]\n2: MOV OUT[1], IN[1]\n3: MOV OUT[2], IN[1].xxxx\n4: END\n";

void test_binning_shader() {
  const Compiled c = compile_binning(*g_arena, kVs);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) {
    printf("  compile_binning: %s (%s)\n", gpu::shader_error_name(c.error), c.binary->message);
    return;
  }
  const gpu::ShaderMetadata& m = c.binary->metadata;
  CHECK_EQ(m.target[kTargetParameters], 0);
  CHECK_EQ(m.target[kTargetExportMode], 0);
  // The inputs are fetched into R3 and R4 (R1 and R2 are left to the hardware).
  CHECK_EQ(m.target[kTargetFetchSlot + 0], m.target[kTargetCfSlots] + 0);
  const std::vector<uint32_t> words = c.words();
  isa::Program p(*g_arena);
  CHECK(isa::decode_program(ArrayView<const uint32_t>(words.data(), words.size()), p) == isa::ProgramError::None);
  // CF: ..., ALLOC POSITION, ..., then 8 x (ALLOC MEMORY, EXEC), the last EXEC_END.
  const uint32_t first = m.target[kTargetBinningCf];
  CHECK(first >= 1 && first + 15 <= p.cf.count());
  uint32_t position_allocs = 0, parameter_allocs = 0;
  for (const isa::CfInstruction& cf : p.cf) {
    position_allocs += cf.opcode == isa::kCfAlloc && cf.buffer_select == isa::kBufferSqPosition;
    parameter_allocs += cf.opcode == isa::kCfAlloc && cf.buffer_select == isa::kBufferSqParameterPixel;
  }
  CHECK_EQ(position_allocs, 1);
  CHECK_EQ(parameter_allocs, 0);
  for (uint32_t i = 0; i < kBinningPipes && first + 2 * i < p.cf.count(); ++i) {
    const isa::CfInstruction& alloc = p.cf[first + 2 * i - 1];
    const isa::CfInstruction& exec = p.cf[first + 2 * i];
    CHECK(alloc.opcode == isa::kCfAlloc && alloc.buffer_select == isa::kBufferSqMemory && alloc.size == 0);
    CHECK(exec.opcode == (i + 1 == kBinningPipes ? isa::kCfExecEnd : isa::kCfExec));
    CHECK_EQ(exec.count, 2);
    const isa::AluInstruction& ea = p.slots[exec.address - p.cf_slots].alu;
    const isa::AluInstruction& em = p.slots[exec.address - p.cf_slots + 1].alu;
    CHECK(ea.export_data && ea.vector_dest == isa::kExportMemoryAddress && ea.vector_opcode == isa::kVecMuladdv && ea.relative_addr);
    CHECK(!ea.src[0].is_register && ea.src[0].index == 1 && ea.src[0].swizzle == isa::alu_swizzle(3, 1, 3, 3));
    CHECK(ea.src[1].is_register && !ea.src[2].is_register && ea.src[2].index == 3 + i);
    CHECK(em.export_data && em.vector_dest == isa::kExportMemoryDataFirst && em.vector_opcode == isa::kVecMuladdv && !em.relative_addr);
    CHECK(!em.src[0].is_register && em.src[0].index == 68 + 2 * i && em.src[1].is_register && !em.src[2].is_register && em.src[2].index == 67 + 2 * i);
  }
  // No parameter or point-size export anywhere.
  for (const isa::Instruction& s : p.slots) {
    if (s.kind != isa::SlotKind::Alu || !s.alu.export_data) continue;
    const uint8_t e = s.alu.vector_dest;
    CHECK(e == isa::kExportVsPosition || e == isa::kExportMemoryAddress || e == isa::kExportMemoryDataFirst);
  }

  // Run on the model for every pipe count: the exports are those of the last pipe in use.
  const Vec4 position_in = v4(2, -4, 1, 2), scale = v4(2, 2, 2, 2), bias = v4(1, 1, 0, 2);
  const Vec4 translate = v4(160, 120, 0.25f, 0), vscale = v4(160, -120, 0.5f, 0);
  for (uint32_t pipes = 1; pipes <= kBinningPipes; ++pipes) {
    std::vector<uint32_t> w = words;
    CHECK(patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first, pipes));
    ShaderCore core;
    core.attributes[60] = position_in;   // IN[0]: stream 0
    core.attributes[61] = v4(9, 9, 9, 9);
    // The constant file: the shader's rows, then the binning rows.
    uint32_t row = 0, comp = 0;
    for (const gpu::ShaderUniform& u : c.binary->uniforms) {
      float value = 0;
      if (u.kind == gpu::ShaderUniform::Kind::Constant) value = u.index == 0 ? scale[u.component] : bias[u.component];
      else if (u.kind == gpu::ShaderUniform::Kind::Literal) memcpy(&value, &u.bits, 4);
      core.c[row][comp] = value;
      if (++comp == 4) {
        comp = 0;
        ++row;
      }
    }
    // The model's file is stage-relative and unbased: the absolute C1 and C3 + i of the binning exports sit at those numbers (overlapping the
    // shader's CONST[1], which the expected values below take from the exported position).
    core.c[1] = v4(20000, 1, 0.5f, 0);
    for (uint32_t i = 0; i < kBinningPipes; ++i) core.c[3 + i] = v4(1000.0f * (i + 1), 8388608.0f, 0, 0);
    core.c[64] = v4(100, 0, 0, 0);
    core.c[65] = translate;
    core.c[66] = vscale;
    for (uint32_t i = 0; i < kBinningPipes; ++i) {
      core.c[67 + 2 * i] = v4(0.125f * i, 0.0625f * i, 0.5f, 0);
      core.c[68 + 2 * i] = v4(0.001f, 0.002f, 0, 0);
    }
    core.r[2] = v4(7, 0, 0, 0);   // the preloaded vertex index
    CHECK(core.run(*g_arena, ArrayView<const uint32_t>(w.data(), w.size())));
    const uint32_t i = pipes - 1;
    CHECK(core.exported[isa::kExportMemoryAddress] && core.exported[isa::kExportMemoryDataFirst] && core.exported[isa::kExportVsPosition]);
    // eA = C1.wyww x (C64.x + R2.x) + C(3 + i) = (1000 (i + 1), 2^23 + 107, 0, 0)
    const Vec4& ea = core.exports[isa::kExportMemoryAddress];
    CHECK(ea[0] == 1000.0f * (pipes) && ea[1] == 8388608.0f + 107.0f && ea[2] == 0 && ea[3] == 0);
    // wincoord = C66 x position / max(w, 0) + C65; eM0 = C(68 + 2i) x wincoord + C(67 + 2i).
    const Vec4& pos = core.exports[isa::kExportVsPosition];
    const float wx = vscale[0] * (pos[0] / pos[3]) + translate[0], wy = vscale[1] * (pos[1] / pos[3]) + translate[1];
    const Vec4& em = core.exports[isa::kExportMemoryDataFirst];
    CHECK(fabsf(em[0] - (0.001f * wx + 0.125f * i)) < 1e-5f);
    CHECK(fabsf(em[1] - (0.002f * wy + 0.0625f * i)) < 1e-5f);
    CHECK(em[2] == 0.5f && em[3] == 0);
  }

  // patch_binning_pipes refusals leave the program unchanged.
  std::vector<uint32_t> w = words;
  CHECK(!patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first, 0));
  CHECK(!patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first, 9));
  CHECK(!patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first - 1, 1));    // an ALLOC
  CHECK(!patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first + 60, 1));   // past the CF program
  CHECK(!patch_binning_pipes(ArrayView<uint32_t>(w.data(), 2), first, 1));                // not a whole slot
  CHECK(w == words);
  CHECK(patch_binning_pipes(ArrayView<uint32_t>(w.data(), w.size()), first, 8));          // already EXEC_END: unchanged
  CHECK(w == words);

  // Refusals: a pixel shader, constant rows past 63, a program without position.
  CHECK(compile_binning(*g_arena, "FRAG\nDCL OUT[0], COLOR\n0: MOV OUT[0], IMM[0]\n1: END\n", false).error == ShaderError::BadArgument);
  {
    const Compiled big = compile_binning(*g_arena, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..63]\n0: MUL OUT[0], IN[0], CONST[63]\n1: END\n");
    if (big.error != ShaderError::Unsupported) printf("  64 CONST rows: %s (%s)\n", gpu::shader_error_name(big.error), big.binary->message);
    CHECK(big.error == ShaderError::Unsupported);
  }
  CHECK(compile_binning(*g_arena, "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  // Up to 63 rows (CONST, immediates and the internal row) still bin.
  CHECK(compile_binning(*g_arena, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..62]\n0: MUL OUT[0], IN[0], CONST[62]\n1: END\n").error ==
        ShaderError::None);
  // The normal compile reports no binning CF.
  {
    Compiled n(*g_arena);
    AdrenoA2xxShaderBackend backend(*g_arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Vertex;
    src.text = StringView(kVs);
    CHECK(backend.compile(src, gpu::ShaderOptions(), *n.binary) == ShaderError::None);
    CHECK_EQ(n.binary->metadata.target[kTargetBinningCf], kNoFetch);
  }
}

void test_binning_memory() {
  // Memory failure at every allocation of the binning compile: an error, nothing kept.
  const uint64_t heap = g_arena->live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 400 && !done; ++n) {
    gpu::ShaderBinary b(*g_arena);
    AdrenoA2xxShaderBackend backend(*g_arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Vertex;
    src.text = StringView(kVs);
    g_arena->fail_after(n);
    const ShaderError e = backend.compile_binning(src, gpu::ShaderOptions(), b);
    g_arena->clear_failures();
    done = e == ShaderError::None;
    if (!done) CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Parse);
  }
  CHECK(done);
  CHECK_EQ(g_arena->live_heap_allocations(), heap);
}

}  // namespace

int main() {
  DmaArena arena;
  g_arena = &arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_pipes();
  test_constants();
  test_packets();
  test_binning_shader();
  test_binning_memory();
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxBinningTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxBinningTest: all passed\n");
  return 0;
}
