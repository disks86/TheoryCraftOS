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

// Host test of the render pass (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.5): the bin-control values with and without LRZ feedback, the bin
// visiting order and clipping, the GMEM pass with hardware binning decoded packet by packet (bin preamble, VSC setup, overflow check, the
// per-bin CP_SET_BIN_DATA5 and conditional loads and stores), the GMEM pass without binning, the sysmem pass, the overflow follow-up, and
// every refusal (nothing appended).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRenderPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;
namespace mk = hardware::adreno_cs::enums::a6xx_marker;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;
const EventTarget kScratch{0x10000, 7};

StreamDevice device(uint16_t revn) {
  const Optional<StreamDevice> d = stream_device(revn, 0);
  if (!d) {
    printf("FAILED: no stream device for %u\n", revn);
    ++g_failed;
    return StreamDevice{};
  }
  return *d;
}

template <typename F>
void expect_refused(int line, F emit) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit(w);
  if (w.ok() || list.count() != 0) {
    printf("FAILED line %d: not refused (ok %d, %llu dwords)\n", line, w.ok(), (unsigned long long)list.count());
    ++g_failed;
  }
}

// 200 x 100 at (16, 32) in bins of 64 x 48: a 4 x 3 grid in two pipes of 2 x 3.
BinLayout hand_layout(bool binning) {
  BinLayout l;
  l.bin_w = 64;
  l.bin_h = 48;
  l.nbins_x = 4;
  l.nbins_y = 3;
  l.pipes = 2;
  l.pipe[0] = VscPipe{0, 0, 2, 3, 0};
  l.pipe[1] = VscPipe{2, 0, 2, 3, 0};
  l.tpp_x = 2;
  l.tpp_y = 3;
  l.binning = binning;
  return l;
}
const RenderArea kArea{16, 32, 200, 100};

uint32_t xy(uint32_t x, uint32_t y) { return x | (y << 16); }

const IbRef kPreamble{0x20000, 12}, kPrologue{0x21000, 30}, kBuffers{0x22000, 40}, kDraws{0x23000, 100}, kClears{0x24000, 16};
const IbRef kLoad0{0x25000, 20}, kLoad1{0x25800, 22}, kStore0{0x26000, 24};

BinningMemory binning_memory() {
  BinningMemory m;
  const Optional<adreno_cs::VscLayout> v = adreno_cs::vsc_layout(2);
  if (v) m.vsc = *v;
  m.draw_base = 0x100000;
  m.prim_base = 0x200000;
  m.overflow_word = 0x300000;
  m.visibility = 0x300100;
  return m;
}

GmemPass gmem_pass(const BinLayout& layout, const IbRef* loads, uint32_t nloads, const IbRef* stores, uint32_t nstores) {
  GmemPass p;
  p.layout = &layout;
  p.area = kArea;
  p.border_colors = 0x40000;
  p.bin_preamble = kPreamble;
  p.prologue = kPrologue;
  p.buffers = kBuffers;
  p.rb_render_cntl = 0x00010000;
  p.draws = kDraws;
  p.loads = ArrayView<const IbRef>(loads, nloads);
  p.clears = kClears;
  p.stores = ArrayView<const IbRef>(stores, nstores);
  p.binning = binning_memory();
  p.scratch = kScratch;
  return p;
}

bool is_ib(const fakeadreno6::Item& it, const IbRef& ib) {
  return !it.is_reg && it.opcode == op::kCpIndirectBuffer && it.payload.size() == 3 && it.payload[0] == uint32_t(ib.address) &&
         it.payload[1] == uint32_t(ib.address >> 32) && it.payload[2] == ib.dwords;
}
bool is_marker(const fakeadreno6::Item& it, uint32_t mode, bool gmem) {
  return !it.is_reg && it.opcode == op::kCpSetMarker && it.payload.size() == 1 && it.payload[0] == (mode | (gmem ? 0x10u : 0u));
}
int find_ib(const fakeadreno6::Stream& s, const IbRef& ib, size_t from = 0) {
  for (size_t i = from; i < s.items.size(); ++i) {
    if (is_ib(s.items[i], ib)) return static_cast<int>(i);
  }
  return -1;
}
int find_marker(const fakeadreno6::Stream& s, uint32_t mode, bool gmem, size_t from = 0) {
  for (size_t i = from; i < s.items.size(); ++i) {
    if (is_marker(s.items[i], mode, gmem)) return static_cast<int>(i);
  }
  return -1;
}
size_t count_ib(const fakeadreno6::Stream& s, const IbRef& ib) {
  size_t n = 0;
  for (const auto& it : s.items) n += is_ib(it, ib);
  return n;
}

void test_bin_cntl() {
  const StreamDevice a630 = device(630), a650 = device(650);
  CHECK(!a630.properties->has_lrz_feedback);
  CHECK(a650.properties->has_lrz_feedback);
  // 64 x 48: BINW 2, BINH 3.
  Optional<uint32_t> v = bin_cntl(*a630.properties, 64, 48, kBinningPass, kBuffersInGmem);
  CHECK(v.has_value());
  if (v) CHECK_EQ(*v, 2u | (3u << 8) | (1u << 18));
  v = bin_cntl(*a630.properties, 64, 48, kRenderingPass, kBuffersInGmem);
  if (v) CHECK_EQ(*v, 2u | (3u << 8) | (1u << 21));   // FORCE_LRZ_WRITE_DIS
  v = bin_cntl(*a650.properties, 64, 48, kRenderingPass, kBuffersInGmem);
  if (v) CHECK_EQ(*v, 2u | (3u << 8) | (2u << 24));   // LRZ_FEEDBACK_ZMODE_MASK = EARLY_Z_LATE_Z
  v = bin_cntl(*a650.properties, 64, 48, kBinningPass, kBuffersInGmem);
  if (v) CHECK_EQ(*v, 2u | (3u << 8) | (1u << 18));   // no feedback bits while binning
  v = bin_cntl(*a630.properties, 0, 0, kRenderingPass, kBuffersInSysmem);
  if (v) CHECK_EQ(*v, (3u << 22) | (1u << 21));
  // Field limits: BINW 6 bits of 32 (2016 max), BINH 7 bits of 16 (2032 max).
  CHECK(bin_cntl(*a630.properties, 2016, 2032, kRenderingPass, kBuffersInGmem).has_value());
  CHECK(!bin_cntl(*a630.properties, 2048, 16, kRenderingPass, kBuffersInGmem).has_value());
  CHECK(!bin_cntl(*a630.properties, 32, 2048, kRenderingPass, kBuffersInGmem).has_value());
  CHECK(!bin_cntl(*a630.properties, 48, 16, kRenderingPass, kBuffersInGmem).has_value());   // not a multiple of 32
  CHECK(!bin_cntl(*a630.properties, 32, 24, kRenderingPass, kBuffersInGmem).has_value());   // not a multiple of 16
  CHECK(!bin_cntl(*a630.properties, 32, 16, 2, kBuffersInGmem).has_value());
  CHECK(!bin_cntl(*a630.properties, 32, 16, kRenderingPass, 1).has_value());
}

void test_bin_visits() {
  const BinLayout l = hand_layout(true);
  BinVisit v[16];
  const uint32_t n = bin_visits(l, kArea, ArrayView<BinVisit>(v, 16));
  CHECK_EQ(n, 12u);
  // Pipe 0 first, row by row: (0,0) (1,0) (0,1) (1,1) (0,2) (1,2).
  CHECK_EQ(v[0].x, 16u); CHECK_EQ(v[0].y, 32u); CHECK_EQ(v[0].x1, 79u); CHECK_EQ(v[0].y1, 79u);
  CHECK_EQ(v[1].x, 80u); CHECK_EQ(v[1].index_in_pipe, 1u);
  CHECK_EQ(v[2].x, 16u); CHECK_EQ(v[2].y, 80u); CHECK_EQ(v[2].index_in_pipe, 2u);
  CHECK_EQ(v[5].pipe, 0u); CHECK_EQ(v[5].index_in_pipe, 5u); CHECK_EQ(v[5].bins_in_pipe, 6u);
  // The last row is clipped to the area (32 + 100 - 1 = 131).
  CHECK_EQ(v[4].y, 128u); CHECK_EQ(v[4].y1, 131u);
  // Pipe 1: the last column is clipped (16 + 200 - 1 = 215).
  CHECK_EQ(v[6].pipe, 1u); CHECK_EQ(v[6].x, 144u); CHECK_EQ(v[6].index_in_pipe, 0u);
  CHECK_EQ(v[7].x, 208u); CHECK_EQ(v[7].x1, 215u);
  CHECK_EQ(v[11].x, 208u); CHECK_EQ(v[11].y, 128u); CHECK_EQ(v[11].x1, 215u); CHECK_EQ(v[11].y1, 131u); CHECK_EQ(v[11].index_in_pipe, 5u);

  // Too small an output.
  CHECK_EQ(bin_visits(l, kArea, ArrayView<BinVisit>(v, 11)), 0u);
  // Overlapping pipes.
  BinLayout bad = l;
  bad.pipe[1] = VscPipe{1, 0, 2, 3, 0};
  CHECK_EQ(bin_visits(bad, kArea, ArrayView<BinVisit>(v, 16)), 0u);
  // A bin in no pipe.
  bad = l;
  bad.pipe[1] = VscPipe{2, 0, 2, 2, 0};
  CHECK_EQ(bin_visits(bad, kArea, ArrayView<BinVisit>(v, 16)), 0u);
  // A pipe leaving the grid.
  bad = l;
  bad.pipe[1] = VscPipe{3, 0, 2, 3, 0};
  CHECK_EQ(bin_visits(bad, kArea, ArrayView<BinVisit>(v, 16)), 0u);
  // An empty column (the grid is wider than the area needs) and a grid that does not cover the area.
  bad = l;
  bad.nbins_x = 5;
  CHECK_EQ(bin_visits(bad, kArea, ArrayView<BinVisit>(v, 16)), 0u);
  bad = l;
  bad.bin_w = 32;
  CHECK_EQ(bin_visits(bad, kArea, ArrayView<BinVisit>(v, 16)), 0u);
  // An area beyond the 14-bit fields, an empty area.
  CHECK_EQ(bin_visits(l, RenderArea{16300, 0, 200, 100}, ArrayView<BinVisit>(v, 16)), 0u);
  CHECK_EQ(bin_visits(l, RenderArea{0, 0, 0, 100}, ArrayView<BinVisit>(v, 16)), 0u);
  // A pipe of more than 32 bins: 33 x 1 bins of 32 pixels.
  BinLayout wide;
  wide.bin_w = 32;
  wide.bin_h = 16;
  wide.nbins_x = 33;
  wide.nbins_y = 1;
  wide.pipes = 1;
  wide.pipe[0] = VscPipe{0, 0, 33, 1, 0};
  BinVisit many[40];
  CHECK_EQ(bin_visits(wide, RenderArea{0, 0, 33 * 32, 16}, ArrayView<BinVisit>(many, 40)), 0u);
  wide.pipes = 2;
  wide.pipe[0] = VscPipe{0, 0, 32, 1, 0};
  wide.pipe[1] = VscPipe{32, 0, 1, 1, 0};
  CHECK_EQ(bin_visits(wide, RenderArea{0, 0, 33 * 32, 16}, ArrayView<BinVisit>(many, 40)), 33u);
}

void test_bin_preamble() {
  const StreamDevice d = device(630);
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  const IbRef statics{0x50000, 8};
  emit_bin_preamble(w, d, false, statics, 0x300100);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  CHECK(is_ib(s.items[0], statics));
  const int wfi = s.find_packet(op::kCpWaitForIdle);
  const int ccu = s.find_reg(kRbCcuCntl);
  CcuPlacement placement;
  CHECK(ccu_placement(d.gmem, CcuMode::Gmem, false, &placement));
  CHECK(wfi > 0 && ccu > wfi);
  CHECK_EQ(s.reg(kRbCcuCntl), placement.rb_ccu_cntl);
  const int m2r = s.find_packet(op::kCpMemToReg);
  CHECK(m2r > ccu);
  if (m2r >= 0) {
    const auto& p = s.items[m2r].payload;
    CHECK_EQ(p[0] & 0x3ffff, kVscChannelVisibility);
    CHECK_EQ((p[0] >> 19) & 0x7ff, 32u);
    CHECK_EQ(p[1], 0x300100u);
  }
  // Without binning: no visibility restore; without static registers: no call.
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  emit_bin_preamble(w2, d, false, IbRef{}, 0);
  const fakeadreno6::Stream s2 = fakeadreno6::parse(l2);
  CHECK(w2.ok() && s2.ok);
  CHECK(s2.find_packet(op::kCpMemToReg) < 0);
  CHECK(s2.find_packet(op::kCpIndirectBuffer) < 0);
  CHECK(s2.has_reg(kRbCcuCntl));
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_bin_preamble(o, d, false, IbRef{0x50000, 0}, 0); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_bin_preamble(o, d, false, IbRef{0x50002, 4}, 0); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_bin_preamble(o, d, false, IbRef{}, 0x300102); });
}

void test_gmem_binning() {
  const StreamDevice d = device(630);
  const BinLayout layout = hand_layout(true);
  const IbRef loads[2] = {kLoad0, kLoad1};
  const IbRef stores[2] = {kStore0, IbRef{}};   // an absent IB is skipped and not counted
  const GmemPass pass = gmem_pass(layout, loads, 2, stores, 2);
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_gmem_pass(w, d, pass);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);

  // Step 2: the state restore (SP_UPDATE_CNTL is its third step) then CP_SET_AMBLE BIN_PREAMBLE.
  const int amble = s.find_packet(op::kCpSetAmble);
  CHECK(amble > 0);
  if (amble >= 0) {
    const auto& p = s.items[amble].payload;
    CHECK_EQ(p[0], 0x20000u);
    CHECK_EQ(p[1], 0u);
    CHECK_EQ(p[2], 12u | (1u << 20));
  }
  // Step 3: LRZ_FLUSH, the prologue, then the three invalidates.
  const int prologue = find_ib(s, kPrologue);
  CHECK(prologue > amble);
  CHECK(!s.items[prologue - 1].is_reg && s.items[prologue - 1].opcode == op::kCpEventWrite &&
        (s.items[prologue - 1].payload[0] & 0xff) == 0x26);
  CHECK((s.items[prologue + 1].payload[0] & 0xff) == 0x19);
  CHECK((s.items[prologue + 2].payload[0] & 0xff) == 0x18);
  CHECK((s.items[prologue + 3].payload[0] & 0xff) == 0x31);
  // Step 4: IB2 skipping global off, local on; RB_CCU_CNTL for GMEM after a wait for idle; the buffers.
  CHECK(s.items[prologue + 4].opcode == op::kCpSkipIb2EnableGlobal && s.items[prologue + 4].payload[0] == 0);
  CHECK(s.items[prologue + 5].opcode == op::kCpSkipIb2EnableLocal && s.items[prologue + 5].payload[0] == 1);
  CHECK(s.items[prologue + 6].opcode == op::kCpWaitForIdle);
  CcuPlacement gm;
  CHECK(ccu_placement(d.gmem, CcuMode::Gmem, false, &gm));
  CHECK(s.items[prologue + 7].is_reg && s.items[prologue + 7].reg == kRbCcuCntl && s.items[prologue + 7].value == gm.rb_ccu_cntl);
  const int buffers = find_ib(s, kBuffers);
  CHECK_EQ(buffers, prologue + 8);

  // Step 5.1: VPC_SO_OVERRIDE 0, bin size for binning, RB_RENDER_CNTL FS_DISABLE.
  const int so = s.find_reg(kVpcSoOverride, buffers);
  CHECK(so == buffers + 1);
  CHECK_EQ(s.items[so].value, 0u);
  const uint32_t binning_cntl = 2u | (3u << 8) | (1u << 18);
  CHECK(s.items[so + 1].reg == kGrasScBinCntl && s.items[so + 1].value == binning_cntl);
  CHECK(s.items[so + 2].reg == kRbCntl && s.items[so + 2].value == binning_cntl);
  CHECK(s.items[so + 3].reg == kVfdRenderMode && s.items[so + 3].value == 1);
  CHECK(s.items[so + 4].reg == kRbResolveCntl3 && s.items[so + 4].value == (2u | (3u << 8)));
  CHECK(s.items[so + 5].reg == kRbRenderCntl && s.items[so + 5].value == (1u << 7));
  // Step 5.2: full-area scissor, the visibility marker, override 1, mode 1, wait for idle.
  CHECK(s.items[so + 6].reg == kGrasScWindowScissorTl && s.items[so + 6].value == xy(16, 32));
  CHECK(s.items[so + 7].reg == kGrasScWindowScissorBr && s.items[so + 7].value == xy(215, 131));
  CHECK(s.items[so + 8].reg == kGrasA2dScissorTl && s.items[so + 8].value == xy(16, 32));
  CHECK(s.items[so + 9].reg == kGrasA2dScissorBr && s.items[so + 9].value == xy(215, 131));
  CHECK(is_marker(s.items[so + 10], mk::kRm6BinVisibility, false));
  CHECK(s.items[so + 11].opcode == op::kCpSetVisibilityOverride && s.items[so + 11].payload[0] == 1);
  CHECK(s.items[so + 12].opcode == op::kCpSetMode && s.items[so + 12].payload[0] == 1);
  CHECK(s.items[so + 13].opcode == op::kCpWaitForIdle);
  // Step 5.3 and 5.4: VFD_RENDER_MODE, then the VSC registers in the document's order.
  CHECK(s.items[so + 14].reg == kVfdRenderMode && s.items[so + 14].value == 1);
  const int vsc = so + 15;
  CHECK(s.items[vsc].reg == kVscBinSize && s.items[vsc].value == (2u | (3u << 8)));
  CHECK(s.items[vsc + 1].reg == kVscExpandedBinCntl && s.items[vsc + 1].value == ((4u << 1) | (3u << 11)));
  CHECK(s.items[vsc + 2].reg == kVscPipeConfig && s.items[vsc + 2].value == ((2u << 20) | (3u << 26)));
  CHECK(s.items[vsc + 3].reg == kVscPipeConfig + 1 && s.items[vsc + 3].value == (2u | (2u << 20) | (3u << 26)));
  for (uint32_t i = 2; i < 32; ++i) CHECK(s.items[vsc + 2 + i].reg == kVscPipeConfig + i && s.items[vsc + 2 + i].value == 0);
  const BinningMemory m = binning_memory();
  CHECK_EQ(s.reg(kVscPipeDataPrimBase), 0x200000u);
  CHECK_EQ(s.reg(kVscPipeDataPrimBase + 1), 0u);
  CHECK_EQ(s.reg(kVscPipeDataPrimStride), m.vsc.prim_pitch);
  CHECK_EQ(s.reg(kVscPipeDataPrimLength), m.vsc.prim_pitch - 64);
  CHECK_EQ(s.reg(kVscPipeDataDrawBase), 0x100000u);
  CHECK_EQ(s.reg(kVscPipeDataDrawStride), m.vsc.draw_pitch);
  CHECK_EQ(s.reg(kVscPipeDataDrawLength), m.vsc.draw_pitch - 64);
  CHECK_EQ(s.reg(kVscSizeBase), 0x100000u + 2 * m.vsc.draw_pitch);
  CHECK(s.find_reg(kVscPipeDataPrimBase) < s.find_reg(kVscPipeDataDrawBase));
  CHECK(s.find_reg(kVscPipeDataDrawLength) < s.find_reg(kVscSizeBase));
  // Step 5.5 - 5.8.
  const int size_base = s.find_reg(kVscSizeBase);
  const int start = size_base + 2;
  CHECK(s.items[start].opcode == op::kCpEventWrite && (s.items[start].payload[0] & 0xff) == 0x2c);
  CHECK(s.items[start + 1].reg == kRbWindowOffset && s.items[start + 1].value == 0);
  CHECK(s.items[start + 2].reg == kTpl1WindowOffset && s.items[start + 2].value == 0);
  CHECK(is_ib(s.items[start + 3], kDraws));
  CHECK(s.items[start + 4].opcode == op::kCpSetDrawState);
  CHECK((s.items[start + 5].payload[0] & 0xff) == 0x2d);
  CHECK((s.items[start + 6].payload[0] & 0xff) == 0x04);
  CHECK_EQ(s.items[start + 6].payload[1], kScratch.address);
  CHECK(s.items[start + 7].opcode == op::kCpWaitForIdle);
  CHECK(s.items[start + 8].opcode == op::kCpWaitForMe);
  // Step 5.9: two CP_COND_WRITE5 per pipe, then the waits and step 5.10.
  CHECK_EQ(s.count_packets(op::kCpCondWrite5), 4u);
  const int cw = start + 9;
  CHECK(s.items[cw].opcode == op::kCpCondWrite5);
  CHECK_EQ(s.items[cw].payload[1], kVscPipeDataDrawSize);
  CHECK_EQ(s.items[cw + 1].payload[1], kVscPipeDataPrimSize);
  CHECK_EQ(s.items[cw + 2].payload[1], kVscPipeDataDrawSize + 1);
  CHECK(s.items[cw + 4].opcode == op::kCpWaitMemWrites);
  CHECK(s.items[cw + 5].opcode == op::kCpSetVisibilityOverride && s.items[cw + 5].payload[0] == 0);
  CHECK(s.items[cw + 6].opcode == op::kCpSetMode && s.items[cw + 6].payload[0] == 0);
  // Step 5.11.
  const int so2 = cw + 7;
  CHECK(s.items[so2].reg == kVpcSoOverride && s.items[so2].value == 1);
  const uint32_t render_cntl = 2u | (3u << 8) | (1u << 21);
  CHECK(s.items[so2 + 1].reg == kGrasScBinCntl && s.items[so2 + 1].value == render_cntl);
  CHECK(s.items[so2 + 2].reg == kRbCntl && s.items[so2 + 2].value == render_cntl);
  CHECK(s.items[so2 + 3].reg == kVfdRenderMode && s.items[so2 + 3].value == 0);
  CHECK(s.items[so2 + 5].reg == kRbRenderCntl && s.items[so2 + 5].value == 0x00010000u);
  CHECK(s.items[so2 + 6].opcode == op::kCpSkipIb2EnableGlobal && s.items[so2 + 6].payload[0] == 1);
  CHECK(s.items[so2 + 7].opcode == op::kCpRegToMem);
  CHECK_EQ(s.items[so2 + 7].payload[0] & 0x3ffff, kVscChannelVisibility);
  CHECK_EQ((s.items[so2 + 7].payload[0] >> 18) & 0xfff, 32u);
  CHECK_EQ(s.items[so2 + 7].payload[1], 0x300100u);

  // Step 6: twelve bins, each with its marker pair, window offsets, CP_SET_BIN_DATA5 and the conditional IBs.
  CHECK_EQ(s.count_packets(op::kCpSetBinData5), 12u);
  CHECK_EQ(count_ib(s, kDraws), 13u);   // binning pass + 12 bins
  CHECK_EQ(count_ib(s, kLoad0), 12u);
  CHECK_EQ(count_ib(s, kLoad1), 12u);
  CHECK_EQ(count_ib(s, kStore0), 12u);
  CHECK_EQ(count_ib(s, kClears), 12u);
  CHECK_EQ(s.count_packets(op::kCpRegTest), 24u);
  CHECK_EQ(s.count_packets(op::kCpCondRegExec), 24u);
  // Bin 7 (pipe 1, index 1): origin (208, 32), clipped to x 215.
  int at = so2 + 8;
  for (int bin = 0; bin < 7; ++bin) at = find_marker(s, mk::kRm6BinRenderEnd, true, at) + 1;
  CHECK(is_marker(s.items[at], mk::kRm6BinRenderStart, true));
  CHECK(s.items[at + 1].reg == kGrasScWindowScissorTl && s.items[at + 1].value == xy(208, 32));
  CHECK(s.items[at + 2].reg == kGrasScWindowScissorBr && s.items[at + 2].value == xy(215, 79));
  CHECK(s.items[at + 3].reg == kGrasA2dScissorTl && s.items[at + 3].value == xy(208, 32));
  CHECK(s.items[at + 4].reg == kGrasA2dScissorBr && s.items[at + 4].value == xy(215, 79));
  CHECK(s.items[at + 5].reg == kRbWindowOffset && s.items[at + 5].value == xy(208, 32));
  CHECK(s.items[at + 6].reg == kRbResolveWindowOffset && s.items[at + 6].value == xy(208, 32));
  CHECK(s.items[at + 7].reg == kSpWindowOffset && s.items[at + 7].value == xy(208, 32));
  CHECK(s.items[at + 8].reg == kTpl1WindowOffset && s.items[at + 8].value == xy(208, 32));
  CHECK(s.items[at + 9].opcode == op::kCpWaitForMe);
  CHECK(s.items[at + 10].opcode == op::kCpSetMode && s.items[at + 10].payload[0] == 0);
  const auto& bd = s.items[at + 11];
  CHECK(bd.opcode == op::kCpSetBinData5 && bd.payload.size() == 7);
  if (bd.payload.size() == 7) {
    CHECK_EQ(bd.payload[0], (6u << 16) | (1u << 22));   // VSC_SIZE 6, VSC_N 1
    CHECK_EQ(bd.payload[1], 0x100000u + m.vsc.draw_pitch);
    CHECK_EQ(bd.payload[3], 0x100000u + 2 * m.vsc.draw_pitch + 4);
    CHECK_EQ(bd.payload[5], 0x200000u + m.vsc.prim_pitch);
  }
  CHECK(s.items[at + 12].opcode == op::kCpSetVisibilityOverride && s.items[at + 12].payload[0] == 0);
  // Loads: CP_REG_TEST on VSC_CHANNEL_VISIBILITY[1] bit 1 with SKIP_WAIT_FOR_ME, then PRED_TEST over two IB packets.
  CHECK(s.items[at + 13].opcode == op::kCpRegTest);
  CHECK_EQ(s.items[at + 13].payload[0], (kVscChannelVisibility + 1) | (1u << 20) | (1u << 25));
  CHECK(s.items[at + 14].opcode == op::kCpCondRegExec);
  CHECK_EQ(s.items[at + 14].payload[0] >> 28, hardware::adreno_cs::enums::compare_mode::kPredTest);
  CHECK_EQ(s.items[at + 14].payload[1], 8u);
  CHECK(is_ib(s.items[at + 15], kLoad0));
  CHECK(is_ib(s.items[at + 16], kLoad1));
  CHECK(is_ib(s.items[at + 17], kClears));
  CHECK(is_ib(s.items[at + 18], kDraws));
  CHECK(is_marker(s.items[at + 19], mk::kRm6BinEndOfDraws, true));
  CHECK(s.items[at + 20].opcode == op::kCpSetDrawState);
  CHECK(s.items[at + 21].opcode == op::kCpSkipIb2EnableLocal && s.items[at + 21].payload[0] == 0);
  CHECK(is_marker(s.items[at + 22], mk::kRm6BinResolve, true));
  CHECK(s.items[at + 23].opcode == op::kCpRegTest);
  CHECK_EQ(s.items[at + 24].payload[1], 4u);   // one store
  CHECK(is_ib(s.items[at + 25], kStore0));
  CHECK(is_marker(s.items[at + 26], mk::kRm6BinRenderEnd, true));

  // Step 7.
  const size_t n = s.items.size();
  CHECK(s.items[n - 3].reg == kGrasLrzCntl && s.items[n - 3].value == 1);
  CHECK((s.items[n - 2].payload[0] & 0xff) == 0x26);
  CHECK((s.items[n - 1].payload[0] & 0xff) == 0x1a);
  CHECK_EQ(s.items[n - 1].payload[1], kScratch.address);
  CHECK_EQ(s.items[n - 1].payload[3], kScratch.value);
}

void test_gmem_without_binning() {
  const StreamDevice d = device(650);
  const BinLayout layout = hand_layout(false);
  const IbRef loads[1] = {kLoad0};
  const IbRef stores[1] = {kStore0};
  GmemPass pass = gmem_pass(layout, loads, 1, stores, 1);
  pass.binning = BinningMemory{};   // not used without binning
  pass.bin_preamble = IbRef{};
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_gmem_pass(w, d, pass);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  CHECK(s.find_packet(op::kCpSetAmble) < 0);
  CHECK(s.find_packet(op::kCpSetBinData5) < 0);
  CHECK(s.find_packet(op::kCpRegTest) < 0);
  CHECK(s.find_packet(op::kCpCondWrite5) < 0);
  CHECK(s.find_reg(kVscBinSize) < 0);
  CHECK(find_marker(s, mk::kRm6BinVisibility, false) < 0);
  CHECK(find_marker(s, mk::kRm6BinEndOfDraws, true) < 0);
  CHECK_EQ(count_ib(s, kDraws), 12u);
  CHECK_EQ(count_ib(s, kLoad0), 12u);
  // After the buffers: override 1, VPC_SO_OVERRIDE 0, the rendering bin size with LRZ feedback (A650).
  const int buffers = find_ib(s, kBuffers);
  CHECK(s.items[buffers + 1].opcode == op::kCpSetVisibilityOverride && s.items[buffers + 1].payload[0] == 1);
  CHECK(s.items[buffers + 2].reg == kVpcSoOverride && s.items[buffers + 2].value == 0);
  CHECK(s.items[buffers + 3].reg == kGrasScBinCntl && s.items[buffers + 3].value == (2u | (3u << 8) | (2u << 24)));
  // Plain loads and stores in each bin.
  const int first = find_marker(s, mk::kRm6BinRenderStart, true);
  CHECK(first > buffers);
  CHECK(is_ib(s.items[first + 9], kLoad0));
  CHECK(is_ib(s.items[first + 10], kClears));
  CHECK(is_ib(s.items[first + 11], kDraws));
  CHECK(s.items[first + 12].opcode == op::kCpSetDrawState);
  CHECK(s.items[first + 13].opcode == op::kCpSkipIb2EnableLocal);
  CHECK(is_marker(s.items[first + 14], mk::kRm6BinResolve, true));
  CHECK(is_ib(s.items[first + 15], kStore0));
  CHECK(is_marker(s.items[first + 16], mk::kRm6BinRenderEnd, true));
}

void test_sysmem() {
  const StreamDevice d = device(630);
  SysmemPass p;
  p.area = RenderArea{0, 0, 1920, 1080};
  p.border_colors = 0x40000;
  p.prologue = kPrologue;
  p.tess_base = 0x7000000;
  p.buffers = kBuffers;
  p.clears = kClears;
  p.draws = kDraws;
  p.scratch = kScratch;
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_sysmem_pass(w, d, p);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  const int prologue = find_ib(s, kPrologue);
  CHECK(prologue > 0);
  CHECK((s.items[prologue - 1].payload[0] & 0xff) == 0x26);
  CHECK(is_marker(s.items[prologue + 1], mk::kRm6DirectRender, false));
  CHECK(s.items[prologue + 2].reg == kGrasScWindowScissorTl && s.items[prologue + 2].value == 0);
  CHECK(s.items[prologue + 3].reg == kGrasScWindowScissorBr && s.items[prologue + 3].value == xy(1919, 1079));
  CHECK(s.items[prologue + 6].reg == kPcTessBase && s.items[prologue + 6].value == 0x7000000u);
  CHECK(s.items[prologue + 8].opcode == op::kCpWaitForIdle);
  CHECK(s.items[prologue + 9].reg == kRbWindowOffset && s.items[prologue + 9].value == 0);
  CHECK(s.items[prologue + 10].reg == kRbResolveWindowOffset);
  CHECK(s.items[prologue + 11].reg == kSpWindowOffset);
  CHECK(s.items[prologue + 12].reg == kTpl1WindowOffset);
  CHECK(s.items[prologue + 13].reg == kGrasScBinCntl && s.items[prologue + 13].value == ((3u << 22) | (1u << 21)));
  CHECK(s.items[prologue + 14].reg == kRbCntl);
  CHECK(s.items[prologue + 15].reg == kVfdRenderMode && s.items[prologue + 15].value == 0);
  CHECK(s.items[prologue + 17].reg == kVpcSoOverride && s.items[prologue + 17].value == 0);
  CHECK(s.items[prologue + 18].opcode == op::kCpSkipIb2EnableGlobal && s.items[prologue + 18].payload[0] == 0);
  CHECK(s.items[prologue + 19].opcode == op::kCpSkipIb2EnableLocal && s.items[prologue + 19].payload[0] == 1);
  CHECK(s.items[prologue + 20].opcode == op::kCpSetVisibilityOverride && s.items[prologue + 20].payload[0] == 1);
  CHECK(is_ib(s.items[prologue + 21], kBuffers));
  CcuPlacement sm;
  CHECK(ccu_placement(d.gmem, CcuMode::Sysmem, false, &sm));
  CHECK(s.items[prologue + 23].reg == kRbCcuCntl && s.items[prologue + 23].value == sm.rb_ccu_cntl);
  // The clears between CCU flushes.
  const int clears = find_ib(s, kClears);
  CHECK_EQ(clears, prologue + 26);
  CHECK((s.items[clears - 2].payload[0] & 0xff) == 0x1d && (s.items[clears - 1].payload[0] & 0xff) == 0x1c);
  CHECK((s.items[clears + 1].payload[0] & 0xff) == 0x1d && (s.items[clears + 2].payload[0] & 0xff) == 0x1c);
  // Back to direct rendering after the 2D clears, then the draws.
  CHECK(s.items[clears + 3].opcode == op::kCpSetMarker && (s.items[clears + 3].payload[0] & 0xf) == 1);
  CHECK(is_ib(s.items[clears + 4], kDraws));
  // The end sequence.
  const std::vector<uint32_t> ev = s.events();
  const size_t e = ev.size();
  CHECK(e >= 7);
  const uint32_t tail[7] = {0x1d, 0x1c, 0x19, 0x18, 0x31, 0x04, 0x26};
  for (int i = 0; i < 7; ++i) CHECK_EQ(ev[e - 7 + i], tail[i]);
  const size_t n = s.items.size();
  CHECK(s.items[n - 3].opcode == op::kCpWaitForIdle);
  CHECK(s.items[n - 2].opcode == op::kCpSkipIb2EnableGlobal && s.items[n - 2].payload[0] == 0);
  // No marker of a GMEM pass.
  CHECK(find_marker(s, mk::kRm6BinRenderStart, true) < 0);

  // Without tessellation and clears: no PC_TESS_BASE, no flush bracket.
  p.tess_base = 0;
  p.clears = IbRef{};
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  emit_sysmem_pass(w2, d, p);
  const fakeadreno6::Stream s2 = fakeadreno6::parse(l2);
  CHECK(w2.ok() && s2.ok);
  CHECK(!s2.has_reg(kPcTessBase));
  CHECK_EQ(s2.events().size(), e - 4);
}

void test_refusals() {
  const StreamDevice d = device(630);
  const BinLayout layout = hand_layout(true);
  const IbRef loads[1] = {kLoad0};
  const IbRef stores[1] = {kStore0};
  const GmemPass good = gmem_pass(layout, loads, 1, stores, 1);
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_gmem_pass(w, d, good);
    CHECK(w.ok());
  }
  auto refuse = [&](int line, auto change) {
    GmemPass p = good;
    change(p);
    expect_refused(line, [&](StreamWriter& o) { emit_gmem_pass(o, d, p); });
  };
  refuse(__LINE__, [](GmemPass& p) { p.layout = nullptr; });
  refuse(__LINE__, [](GmemPass& p) { p.draws = IbRef{}; });
  refuse(__LINE__, [](GmemPass& p) { p.prologue = IbRef{0x1000, 0}; });
  refuse(__LINE__, [](GmemPass& p) { p.buffers = IbRef{0, 4}; });
  refuse(__LINE__, [](GmemPass& p) { p.clears = IbRef{0x1002, 4}; });
  refuse(__LINE__, [](GmemPass& p) { p.bin_preamble = IbRef{0x1000, 0}; });
  static const IbRef bad_load[1] = {IbRef{0x1001, 4}};
  refuse(__LINE__, [](GmemPass& p) { p.loads = ArrayView<const IbRef>(bad_load, 1); });
  refuse(__LINE__, [](GmemPass& p) { p.stores = ArrayView<const IbRef>(bad_load, 1); });
  refuse(__LINE__, [](GmemPass& p) { p.scratch = EventTarget{0, 1}; });
  refuse(__LINE__, [](GmemPass& p) { p.scratch = EventTarget{0x10002, 1}; });
  refuse(__LINE__, [](GmemPass& p) { p.area = RenderArea{16, 32, 300, 100}; });   // not covered
  refuse(__LINE__, [](GmemPass& p) { p.area = RenderArea{16300, 32, 200, 100}; });   // beyond 14 bits
  refuse(__LINE__, [](GmemPass& p) { p.binning.vsc.pipes = 3; });
  refuse(__LINE__, [](GmemPass& p) { p.binning.vsc.draw_pitch += 2; });   // stream pitches not dword aligned
  refuse(__LINE__, [](GmemPass& p) { p.binning.vsc.prim_pitch = 64; });     // no room above the 64-byte limit slack
  refuse(__LINE__, [](GmemPass& p) { p.binning.draw_base = 0; });
  refuse(__LINE__, [](GmemPass& p) { p.binning.prim_base = 0x200002; });
  refuse(__LINE__, [](GmemPass& p) { p.binning.overflow_word = 0x300001; });
  refuse(__LINE__, [](GmemPass& p) { p.binning.visibility = 0; });
  refuse(__LINE__, [](GmemPass& p) { p.binning.draw_base = ~uint64_t{0} - 0x100; });   // the streams would wrap
  refuse(__LINE__, [](GmemPass& p) { p.border_colors = 0; });
  // A bin size the bin-control fields cannot hold (a layout whose bins are 48 wide).
  BinLayout odd = layout;
  odd.bin_w = 48;
  odd.nbins_x = 5;
  odd.pipe[0] = VscPipe{0, 0, 3, 3, 0};
  odd.pipe[1] = VscPipe{3, 0, 2, 3, 0};
  refuse(__LINE__, [&](GmemPass& p) { p.layout = &odd; });
  // A failed writer stays failed and appends nothing.
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    w.reject(adreno_cs::WriterError::BadArgument);
    emit_gmem_pass(w, d, good);
    CHECK_EQ(list.count(), 0u);
  }

  SysmemPass sp;
  sp.area = RenderArea{0, 0, 64, 64};
  sp.border_colors = 0x40000;
  sp.draws = kDraws;
  sp.scratch = kScratch;
  auto refuse_sys = [&](int line, auto change) {
    SysmemPass p = sp;
    change(p);
    expect_refused(line, [&](StreamWriter& o) { emit_sysmem_pass(o, d, p); });
  };
  refuse_sys(__LINE__, [](SysmemPass& p) { p.draws = IbRef{}; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.area = RenderArea{0, 0, 0, 64}; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.area = RenderArea{0, 0, 16385, 64}; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.tess_base = 0x7000002; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.clears = IbRef{0x1000, 0}; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.scratch = EventTarget{}; });
  refuse_sys(__LINE__, [](SysmemPass& p) { p.border_colors = 0x40001; });
}

void test_overflow_follow_up() {
  const Optional<adreno_cs::VscLayout> v = adreno_cs::vsc_layout(2);
  CHECK(v.has_value());
  if (!v) return;
  Optional<adreno_cs::VscLayout> next = vsc_layout_after_job(0, *v);
  CHECK(next.has_value() && next->draw_pitch == v->draw_pitch && next->prim_pitch == v->prim_pitch);
  next = vsc_layout_after_job(1 + v->draw_pitch, *v);
  CHECK(next.has_value() && next->draw_pitch == 2 * v->draw_pitch && next->prim_pitch == v->prim_pitch);
  next = vsc_layout_after_job(3 + v->prim_pitch, *v);
  CHECK(next.has_value() && next->prim_pitch == 2 * v->prim_pitch && next->draw_pitch == v->draw_pitch);
  // Stale (an earlier, smaller pitch): unchanged.
  adreno_cs::VscLayout grown = *v;
  grown.draw_pitch *= 2;
  next = vsc_layout_after_job(1 + v->draw_pitch, grown);
  CHECK(next.has_value() && next->draw_pitch == grown.draw_pitch);
  // Corrupt: other low bits, or a pitch above the current one.
  CHECK(!vsc_layout_after_job(2 + v->draw_pitch, *v).has_value());
  CHECK(!vsc_layout_after_job(1 + 4 * v->draw_pitch, *v).has_value());
  // Bit flips of a valid word never give a larger-than-doubled pitch.
  const uint32_t word = 1 + v->draw_pitch;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    next = vsc_layout_after_job(word ^ (1u << bit), *v);
    if (next) CHECK(next->draw_pitch <= 2 * v->draw_pitch && next->prim_pitch <= 2 * v->prim_pitch);
  }
}

// A layout from the bin-layout code of 11.3 drives the pass end to end on every part with a GMEM.
void test_layouts_from_bin_layout() {
  const uint16_t parts[] = {610, 618, 630, 640, 650, 660, 680, 690};
  for (uint16_t revn : parts) {
    const Optional<StreamDevice> d = stream_device(revn, 0);
    if (!d) continue;
    const uint32_t cpp[1] = {4};
    BinRequest r;
    r.width = 1920;
    r.height = 1080;
    r.color_cpp = ArrayView<const uint32_t>(cpp, 1);
    r.depth_cpp = 4;
    uint32_t usable = 0;
    CHECK(usable_gmem(d->gmem, GmemUse::Full, &usable));
    r.usable_gmem = usable;
    BinLayout l;
    if (bin_layout(d->gmem, r, &l) != BinError::None) {
      printf("FAILED: no bin layout for %u\n", revn);
      ++g_failed;
      continue;
    }
    GmemPass p = gmem_pass(l, nullptr, 0, nullptr, 0);
    p.area = RenderArea{0, 0, 1920, 1080};
    const Optional<adreno_cs::VscLayout> v = adreno_cs::vsc_layout(l.pipes);
    if (v) p.binning.vsc = *v;
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_gmem_pass(w, *d, p);
    if (!w.ok()) {
      printf("FAILED: pass refused for %u\n", revn);
      ++g_failed;
      continue;
    }
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    CHECK_EQ(count_ib(s, kDraws), uint64_t{l.nbins_x} * l.nbins_y + (l.binning ? 1 : 0));
    CHECK_EQ(s.count_packets(op::kCpSetBinData5), l.binning ? uint64_t{l.nbins_x} * l.nbins_y : 0);
  }
}

}  // namespace

int main() {
  test_bin_cntl();
  test_bin_visits();
  test_bin_preamble();
  test_gmem_binning();
  test_gmem_without_binning();
  test_sysmem();
  test_refusals();
  test_overflow_follow_up();
  test_layouts_from_bin_layout();
  if (g_failed != 0) {
    printf("AdrenoA6xxRenderPassTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxRenderPassTest: all passed\n");
  return 0;
}
