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

// Host test of the A3xx rendering state streams (AdrenoA3xxState, AdrenoA3xxBins) against docs/Hardware/Qualcomm/AdrenoA3xx.md 11.2, 11.4, 11.5,
// 11.6, 11.9, 11.10 and 16, decoded packet by packet: the batch state restore (with the A320 RMW and the patch-level-0 dummy draw, per chip), the
// private-memory plan and registers, constant loads (direct, indirect with the alignment rule and the WFI, address tables padded with 0xffffffff),
// vertex fetch (slots, SWITCHNEXT before system values, the dummy slot), draws (initiator fields, index sizes, instancing, the index range and bias,
// restart, the dummy draw before each draw on patch level 0), the bin layout (alignment, the 992 limit, the GMEM fit, the placement, the neighbour
// choice), the pipe assignment and bin indices, the binning decision, the VSC registers and the per-bin selection, and every refusal.
#include <stdio.h>
#include <tuple>
#include <vector>
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "DmaArena.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxStream;
using adreno_cs::StreamWriter;
using adreno_cs::Generation;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc(16ull << 20);

struct Stream {
  List<uint32_t> words{g_alloc};
  StreamWriter out{Generation::A3xx, words};
  A3xxStream decode() const {
    std::vector<uint32_t> copy;
    for (const uint32_t w : words.view()) copy.push_back(w);
    return A3xxStream(copy);
  }
};

void test_state_restore() {
  // A320.2: the RMW, no dummy draw (patch 2).
  {
    Stream s;
    emit_state_restore(s.out, chip_config(0x03020002), 0x40001000);
    CHECK(s.out.ok());
    const A3xxStream d = s.decode();
    CHECK(d.error.empty());
    CHECK(d.steps[0].kind == drivertest::A3xxStep::Kind::Packet && d.steps[0].opcode == pkt::kOpRegRmw);
    CHECK(d.steps[0].payload.size() >= 3 && d.steps[0].payload[0] == reg::kRbbmClockCtl && d.steps[0].payload[1] == 0xfffcffff && d.steps[0].payload[2] == 0);
    CHECK(d.steps[1].opcode == pkt::kOpWaitForIdle && d.steps[2].opcode == pkt::kOpInvalidateState && d.steps[2].payload[0] == 0x7fff);
    CHECK(d.reg(reg::kPcVertexReuseBlockCntl) == 0xb && d.reg(reg::kGrasScControl) == 0);
    CHECK(d.reg(reg::kRbMsaaControl) == 0xffff0400 && d.reg(reg::kRbAlphaRef) == 0 && d.reg(reg::kGrasClGbClipAdj) == 0);
    CHECK(d.reg(reg::kGrasTseDebugEco) == 1 && d.reg(reg::kTpl1TpVsTexOffset) == 0 && d.reg(reg::kTpl1TpFsTexOffset) == 0x00e01010);
    CHECK(d.reg(reg::kVpcVaryCylwrapEnable0) == 0 && d.reg(reg::kVpcVaryCylwrapEnable1) == 0);
    CHECK(d.reg(reg::kUnknown0e43) == 1 && d.reg(reg::kUnknown0f03) == 1 && d.reg(reg::kUnknown0ee0) == 3 && d.reg(reg::kUnknown0c3d) == 1);
    CHECK(d.reg(reg::kHlsqPerfcounter0Select) == 0 && d.reg(reg::kHlsqConstVspresvRangeReg) == 0 && d.reg(reg::kHlsqConstFspresvRangeReg) == 0);
    CHECK(d.reg(reg::kUcheCacheInvalidate0Reg) == 0 && d.reg(reg::kUcheCacheInvalidate1Reg) == 0x90000000);
    // The UCHE invalidate comes after a WFI.
    const int inval = d.write_index(reg::kUcheCacheInvalidate0Reg);
    CHECK(inval > 0 && d.steps[inval - 1].opcode == pkt::kOpWaitForIdle);
    CHECK(d.reg(reg::kGrasClClipCntl) == 0 && d.reg(reg::kGrasSuPointMinmax) == 0xffc00010 && d.reg(reg::kGrasSuPointSize) == 8);
    CHECK(d.reg(reg::kPcRestartIndex) == 0xffffffff && d.reg(reg::kRbWindowOffset) == 0);
    CHECK(d.reg(reg::kRbBlendRed) == 0 && d.reg(reg::kRbBlendGreen) == 0 && d.reg(reg::kRbBlendBlue) == 0 && d.reg(reg::kRbBlendAlpha) == 0x3c0000ff);
    for (uint32_t p = 0; p < 6; ++p)
      CHECK(d.reg(reg::kGrasClUserPlaneX.at(p)) == 0 && d.reg(reg::kGrasClUserPlaneY.at(p)) == 0 && d.reg(reg::kGrasClUserPlaneZ.at(p)) == 0 &&
            d.reg(reg::kGrasClUserPlaneW.at(p)) == 0);
    CHECK(d.reg(reg::kPcVstreamControl) == 0);
    const int flush = d.packet_index(pkt::kOpEventWrite);
    CHECK(flush > 0 && d.steps[flush].payload[0] == pkt::kEventCacheFlush);
    CHECK(d.packets(pkt::kOpDrawIndx).empty());
    const auto nops = d.packets(pkt::kOpNop);
    CHECK(nops.size() == 1 && nops[0] == std::vector<uint32_t>({0, 0, 0, 0}));
    CHECK(d.steps[d.steps.size() - 2].opcode == pkt::kOpWaitForIdle && d.reg(reg::kCpScratchReg4) == 0x40001000);
  }
  // A320.0 and A306 (patch level 0): the dummy draw with VIS_CULL ignore before the NOPs; A306 has no RMW. A330.1: neither.
  for (const uint32_t id : {0x03020000u, 0x03000600u, 0x03030001u, 0x03000520u}) {
    Stream s;
    emit_state_restore(s.out, chip_config(id));
    const A3xxStream d = s.decode();
    const bool p0 = patch_level_0(id);
    const auto draws = d.packets(pkt::kOpDrawIndx);
    CHECK(s.out.ok() && draws.size() == (p0 ? 1u : 0u));
    if (p0) CHECK(draws[0] == std::vector<uint32_t>({0, 0x00004081, 0}));   // PRIM 1 | auto-index (2 << 6) | bit 14, VIS_CULL ignore
    CHECK((d.packets(pkt::kOpRegRmw).size() == 1) == (id == 0x03020000u));
    CHECK(!d.has(reg::kCpScratchReg4));
    if (p0) CHECK(d.packet_index(pkt::kOpDrawIndx) < d.packet_index(pkt::kOpNop));
  }
  Stream bad;
  emit_state_restore(bad.out, ChipConfig());
  CHECK(!bad.out.ok() && bad.words.count() == 0);
}

void test_private_memory() {
  PrivateMemoryPlan plan;
  CHECK(plan_private_memory(0, chip_config(0x03020002), &plan) && plan.per_fiber == 0 && plan.total == 0);
  CHECK(plan_private_memory(100, chip_config(0x03020002), &plan));
  CHECK(plan.per_fiber == 128 && plan.per_sp == 65536 && plan.total == 4 * 65536);   // A320: 4 SPs
  CHECK(plan_private_memory(129, chip_config(0x03000600), &plan) && plan.per_fiber == 256 && plan.per_sp == 131072 && plan.total == 131072);
  // HWSTACKOFFSET (16 bits of 128 bytes) binds first: 127 * 128 per fiber is the largest; MEMSIZEPERITEM's 255 * 128 is past it.
  CHECK(plan_private_memory(127 * 128, chip_config(0x03030000), &plan) && plan.per_sp == 127 * 128 * 512);
  CHECK(!plan_private_memory(127 * 128 + 1, chip_config(0x03030000), &plan));
  CHECK(!plan_private_memory(255 * 128 + 1, chip_config(0x03030000), &plan));
  CHECK(!plan_private_memory(128, ChipConfig(), &plan));
  {
    Stream s;
    CHECK(plan_private_memory(100, chip_config(0x03020002), &plan));
    emit_private_memory(s.out, ShaderStage::Vertex, plan, 0x50000000);
    emit_private_memory(s.out, ShaderStage::Fragment, plan, 0x50000000);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok());
    // MEMSIZEPERITEM 1 (128 >> 7), HWSTACKOFFSET 512 (65536 >> 7); TOTALPVTMEMSIZE 64 (65536 >> 10).
    CHECK(d.reg(reg::kSpVsPvtMemParam) == (1u | 512u << 8) && d.reg(reg::kSpVsPvtMemAddr) == 0x50000000 && d.reg(reg::kSpVsPvtMemSize) == 64);
    CHECK(d.reg(reg::kSpFsPvtMemParam) == (1u | 512u << 8) && d.reg(reg::kSpFsPvtMemAddr) == 0x50000000 && d.reg(reg::kSpFsPvtMemSize) == 64);
  }
  {
    Stream s;
    PrivateMemoryPlan none;
    emit_private_memory(s.out, ShaderStage::Vertex, none, 0);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.reg(reg::kSpVsPvtMemParam) == 0 && d.reg(reg::kSpVsPvtMemAddr) == 0 && d.reg(reg::kSpVsPvtMemSize) == 0);
    emit_private_memory(s.out, ShaderStage::Vertex, plan, 0x50000010);   // misaligned
    CHECK(!s.out.ok());
  }
}

void test_constants() {
  {
    Stream s;
    const uint32_t values[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    emit_hlsq_flush(s.out);
    emit_constants(s.out, ShaderStage::Fragment, 3, ArrayView<const uint32_t>(values, 8));
    const A3xxStream d = s.decode();
    CHECK(s.out.ok());
    CHECK(d.steps[0].opcode == pkt::kOpEventWrite && d.steps[0].payload[0] == pkt::kEventHlsqFlush);
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(loads.size() == 1 && loads[0].size() == 10);
    // DST_OFF 6 (vec4 3 * 2), SS_DIRECT, SB_FRAG_SHADER (6), NUM_UNIT 4 (8 dwords / 2); dword 1 ST_CONSTANTS.
    CHECK(loads[0][0] == (6u | 0u << 16 | 6u << 19 | 4u << 22) && loads[0][1] == 1 && loads[0][2] == 1 && loads[0][9] == 8);
  }
  {
    Stream s;
    emit_constants_indirect(s.out, ShaderStage::Vertex, 16, 4, 0x60000100);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.steps[0].opcode == pkt::kOpWaitForIdle);
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(loads.size() == 1 && loads[0] == std::vector<uint32_t>({32u | 4u << 16 | 4u << 19 | 8u << 22, 0x60000101}));
  }
  // The indirect rule: destination a multiple of 8 vec4, the address 4-byte aligned, the window.
  for (const auto& [first, count, address] : std::vector<std::tuple<uint32_t, uint32_t, uint32_t>>{
           {4, 4, 0x1000}, {8, 0, 0x1000}, {8, 4, 0x1002}, {248, 16, 0x1000}, {8, 4, 0}}) {
    Stream s;
    emit_constants_indirect(s.out, ShaderStage::Vertex, first, count, address);
    CHECK(!s.out.ok() && s.words.count() == 0);
  }
  {
    Stream s;
    const uint32_t values[3] = {1, 2, 3};   // not a whole vec4
    emit_constants(s.out, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(values, 3));
    CHECK(!s.out.ok());
  }
  {
    Stream s;
    const uint32_t values[8] = {};
    emit_constants(s.out, ShaderStage::Vertex, 255, ArrayView<const uint32_t>(values, 8));   // past vec4 256
    CHECK(!s.out.ok());
  }
  {
    Stream s;
    const uint32_t addresses[5] = {0x1000, 0x2000, 0x3000, 0x4000, 0x5000};
    emit_address_table(s.out, ShaderStage::Vertex, 10, ArrayView<const uint32_t>(addresses, 5));
    const A3xxStream d = s.decode();
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(s.out.ok() && loads.size() == 1 && loads[0].size() == 10);
    CHECK(loads[0][0] == (20u | 4u << 19 | 4u << 22) && loads[0][6] == 0x5000 && loads[0][7] == 0xffffffff && loads[0][9] == 0xffffffff);
    std::vector<uint32_t> many(kMaxAddressTable + 1, 0x1000);
    emit_address_table(s.out, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(many.data(), many.size()));
    CHECK(!s.out.ok());
  }
}

void test_vertex_fetch() {
  VertexAttribute attributes[2];
  attributes[0].address = 0x70000000;
  attributes[0].stride = 20;
  attributes[0].element_bytes = 12;
  attributes[0].format = enums::a3xx_vtx_fmt::kVfmt323232Float;
  attributes[0].write_mask = 0x7;
  attributes[0].regid = regid(1, 0);
  attributes[1].address = 0x70000010;
  attributes[1].stride = 4;
  attributes[1].element_bytes = 4;
  attributes[1].format = enums::a3xx_vtx_fmt::kVfmt8888Uint;
  attributes[1].write_mask = 0xf;
  attributes[1].regid = regid(2, 0);
  attributes[1].integer = true;
  attributes[1].instanced = true;
  attributes[1].divisor = 3;
  {
    Stream s;
    VertexInputs inputs;
    inputs.attributes = ArrayView<const VertexAttribute>(attributes, 2);
    emit_vertex_fetch(s.out, inputs);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && vertex_input_components(inputs) == 7);
    const uint32_t f0 = d.reg(reg::kVfdFetchInstr0.at(0)), f1 = d.reg(reg::kVfdFetchInstr0.at(1));
    CHECK(reg::kVfdFetchInstr0_Fetchsize.take(f0) == 11 && reg::kVfdFetchInstr0_Bufstride.take(f0) == 20 &&
          reg::kVfdFetchInstr0_Switchnext.take(f0) == 1 && reg::kVfdFetchInstr0_Indexcode.take(f0) == 0 && reg::kVfdFetchInstr0_Steprate.take(f0) == 1 &&
          reg::kVfdFetchInstr0_Instanced.take(f0) == 0);
    CHECK(reg::kVfdFetchInstr0_Switchnext.take(f1) == 0 && reg::kVfdFetchInstr0_Indexcode.take(f1) == 1 && reg::kVfdFetchInstr0_Steprate.take(f1) == 3 &&
          reg::kVfdFetchInstr0_Instanced.take(f1) == 1);
    CHECK(d.reg(reg::kVfdFetchInstr1.at(0)) == 0x70000000 && d.reg(reg::kVfdFetchInstr1.at(1)) == 0x70000010);
    const uint32_t d0 = d.reg(reg::kVfdDecodeInstr.at(0)), d1 = d.reg(reg::kVfdDecodeInstr.at(1));
    CHECK(reg::kVfdDecodeInstr_Writemask.take(d0) == 7 && reg::kVfdDecodeInstr_Format.take(d0) == enums::a3xx_vtx_fmt::kVfmt323232Float &&
          reg::kVfdDecodeInstr_Regid.take(d0) == 4 && reg::kVfdDecodeInstr_Shiftcnt.take(d0) == 12 && reg::kVfdDecodeInstr_Constfill.take(d0) == 1 &&
          reg::kVfdDecodeInstr_Lastcompvalid.take(d0) == 1 && reg::kVfdDecodeInstr_Switchnext.take(d0) == 1 && reg::kVfdDecodeInstr_Int.take(d0) == 0);
    CHECK(reg::kVfdDecodeInstr_Int.take(d1) == 1 && reg::kVfdDecodeInstr_Switchnext.take(d1) == 0 && reg::kVfdDecodeInstr_Regid.take(d1) == 8);
    const uint32_t c0 = d.reg(reg::kVfdControl0);
    CHECK(reg::kVfdControl0_Totalattrtovs.take(c0) == 7 && reg::kVfdControl0_Packetsize.take(c0) == 2 &&
          reg::kVfdControl0_Strmdecinstrcnt.take(c0) == 2 && reg::kVfdControl0_Strmfetchinstrcnt.take(c0) == 2);
    CHECK(d.reg(reg::kVfdControl1) == (1u | 0xfcu << 16 | 0xfcu << 24) && d.reg(reg::kVfdVsThreadingThreshold) == (15u | 0xfcu << 8));
  }
  {
    // A system value after the attributes: SWITCHNEXT on the last one too.
    Stream s;
    VertexInputs inputs;
    inputs.attributes = ArrayView<const VertexAttribute>(attributes, 2);
    inputs.vertex_id_regid = regid(3, 0);
    inputs.vertex_count_regid = regid(3, 1);
    emit_vertex_fetch(s.out, inputs);
    const A3xxStream d = s.decode();
    CHECK(reg::kVfdFetchInstr0_Switchnext.take(d.reg(reg::kVfdFetchInstr0.at(1))) == 1 && reg::kVfdDecodeInstr_Switchnext.take(d.reg(reg::kVfdDecodeInstr.at(1))) == 1);
    CHECK(reg::kVfdControl1_Regid4vtx.take(d.reg(reg::kVfdControl1)) == 12 && reg::kVfdVsThreadingThreshold_RegidVtxcnt.take(d.reg(reg::kVfdVsThreadingThreshold)) == 13);
  }
  {
    // No attributes: the dummy slot.
    Stream s;
    VertexInputs inputs;
    inputs.dummy_address = 0x71000000;
    inputs.instance_id_regid = regid(0, 1);
    emit_vertex_fetch(s.out, inputs);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && vertex_input_components(inputs) == 1);
    CHECK(d.reg(reg::kVfdFetchInstr0.at(0)) == (1u << 24 | 1u << 17) && d.reg(reg::kVfdFetchInstr1.at(0)) == 0x71000000);
    const uint32_t dec = d.reg(reg::kVfdDecodeInstr.at(0));
    CHECK(dec == (1u << 4 | 1u | enums::a3xx_vtx_fmt::kVfmt8Unorm << 6 | 1u << 24 | 1u << 29 | 1u << 30));
    CHECK(reg::kVfdControl0_Strmfetchinstrcnt.take(d.reg(reg::kVfdControl0)) == 1 && reg::kVfdControl0_Totalattrtovs.take(d.reg(reg::kVfdControl0)) == 1);
    Stream t;
    VertexInputs no_address;
    emit_vertex_fetch(t.out, no_address);
    CHECK(!t.out.ok());
  }
  // Refusals: 17 slots, a stride over 511, an element of 0 or 32 bytes (SHIFTCNT is 5 bits), an empty mask.
  {
    std::vector<VertexAttribute> many(17, attributes[0]);
    Stream s;
    VertexInputs inputs;
    inputs.attributes = ArrayView<const VertexAttribute>(many.data(), many.size());
    emit_vertex_fetch(s.out, inputs);
    CHECK(!s.out.ok() && s.words.count() == 0);
  }
  for (int which = 0; which < 4; ++which) {
    VertexAttribute a = attributes[0];
    if (which == 0) a.stride = 512;
    if (which == 1) a.element_bytes = 0;
    if (which == 2) a.element_bytes = 32;
    if (which == 3) a.write_mask = 0;
    Stream s;
    VertexInputs inputs;
    inputs.attributes = ArrayView<const VertexAttribute>(&a, 1);
    emit_vertex_fetch(s.out, inputs);
    CHECK(!s.out.ok() && s.words.count() == 0);
  }
}

void test_draws() {
  const ChipConfig a320 = chip_config(0x03020002), a320p0 = chip_config(0x03020000);
  {
    Stream s;
    Draw draw;
    draw.primitive = Primitive::Triangles;
    draw.count = 3;
    draw.first_vertex = 10;
    emit_draw(s.out, a320, draw);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok());
    const auto draws = d.packets(pkt::kOpDrawIndx);
    CHECK(draws.size() == 1 && draws[0] == std::vector<uint32_t>({0, 4u | 2u << 6 | 1u << 14, 3}));
    CHECK(d.reg(reg::kVfdIndexMin) == 10 && d.reg(reg::kVfdIndexMax) == 12 && d.reg(reg::kVfdIndexOffset) == 10 && d.reg(reg::kVfdInstanceidOffset) == 0);
    CHECK(d.reg(reg::kPcRestartIndex) == 0xffffffff && d.reg(reg::kPcVertexReuseBlockCntl) == 0xb);
    CHECK(d.write_index(reg::kVfdIndexMin) < d.packet_index(pkt::kOpDrawIndx));
  }
  {
    // Indexed 16-bit with bias, instances, restart, binning visibility.
    Stream s;
    Draw draw;
    draw.primitive = Primitive::TriangleStrip;
    draw.count = 100;
    draw.index_size = IndexSize::U16;
    draw.index_address = 0x72000000;
    draw.first_index = 8;
    draw.first_vertex = static_cast<uint32_t>(-5);
    draw.min_index = 2;
    draw.max_index = 50;
    draw.instances = 4;
    draw.first_instance = 7;
    draw.restart = true;
    draw.restart_index = 0xffff;
    draw.use_visibility = true;
    emit_draw(s.out, a320, draw);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok());
    const auto draws = d.packets(pkt::kOpDrawIndx);
    CHECK(draws.size() == 1 && draws[0].size() == 5);
    CHECK(draws[0][1] == (6u | 0u << 6 | 1u << 9 | 1u << 14 | 3u << 24) && draws[0][2] == 100 && draws[0][3] == 0x72000010 && draws[0][4] == 200);
    CHECK(d.reg(reg::kVfdIndexMin) == 0 && d.reg(reg::kVfdIndexMax) == 45 && d.reg(reg::kVfdIndexOffset) == static_cast<uint32_t>(-5));
    CHECK(d.reg(reg::kVfdInstanceidOffset) == 7 && d.reg(reg::kPcRestartIndex) == 0xffff);
  }
  {
    // 8-bit and 32-bit index sizes; an unknown range stays 0 .. 0xffffffff.
    Draw draw;
    draw.count = 6;
    draw.index_address = 0x72000000;
    draw.index_size = IndexSize::U8;
    CHECK(draw_initiator(draw) == (4u | 1u << 13 | 1u << 14));
    draw.index_size = IndexSize::U32;
    CHECK(draw_initiator(draw) == (4u | 1u << 11 | 1u << 14));
    Stream s;
    draw.first_vertex = 100;
    emit_draw(s.out, a320, draw);
    const A3xxStream d = s.decode();
    CHECK(d.reg(reg::kVfdIndexMin) == 0 && d.reg(reg::kVfdIndexMax) == 0xffffffff && d.packets(pkt::kOpDrawIndx)[0][4] == 24);
  }
  {
    // Patch level 0: the dummy draw (VIS_CULL use) and HLSQ_CONST_VSPRESV_RANGE_REG = 0 before the draw.
    Stream s;
    Draw draw;
    draw.count = 3;
    emit_draw(s.out, a320p0, draw);
    const A3xxStream d = s.decode();
    const auto draws = d.packets(pkt::kOpDrawIndx);
    CHECK(s.out.ok() && draws.size() == 2 && draws[0] == std::vector<uint32_t>({0, 0x00004281, 0}));
    const int presv = d.write_index(reg::kHlsqConstVspresvRangeReg);
    CHECK(presv > d.packet_index(pkt::kOpDrawIndx) && presv < d.packet_index(pkt::kOpDrawIndx, d.packet_index(pkt::kOpDrawIndx) + 1));
  }
  {
    // A saturating non-indexed range.
    Stream s;
    Draw draw;
    draw.count = 10;
    draw.first_vertex = 0xfffffffa;
    emit_draw(s.out, a320, draw);
    CHECK(s.out.ok() && s.decode().reg(reg::kVfdIndexMax) == 0xffffffff);
  }
  // Refusals.
  for (int which = 0; which < 6; ++which) {
    Draw draw;
    draw.count = 3;
    if (which == 0) draw.count = 0;
    if (which == 1) draw.instances = 257;
    if (which == 2) draw.instances = 0;
    if (which == 3) draw.index_size = IndexSize::U16;   // no index buffer
    if (which == 4) draw.restart = true;               // not indexed
    if (which == 5) {
      draw.index_size = IndexSize::U32;
      draw.index_address = 0xfffffff0;
      draw.count = 8;
    }
    Stream s;
    emit_draw(s.out, a320, draw);
    CHECK(!s.out.ok() && s.words.count() == 0);
  }
  Stream s;
  Draw draw;
  draw.count = 3;
  emit_draw(s.out, ChipConfig(), draw);
  CHECK(!s.out.ok());
}

BinRequest request(uint32_t w, uint32_t h, uint32_t gmem, uint32_t c0, uint32_t depth = 0) {
  BinRequest r;
  r.width = w;
  r.height = h;
  r.gmem_bytes = gmem;
  r.colour_cpp[0] = c0;
  r.depth_cpp = depth;
  return r;
}

void test_bins() {
  BinLayout l;
  // Fits in one bin: 256 x 256 RGBA8 + Z24S8 in 512 KB.
  CHECK(compute_bins(request(256, 256, 512 * 1024, 4, 4), &l) == BinError::None);
  CHECK(l.columns == 1 && l.rows == 1 && l.bin_width == 256 && l.bin_height == 256 && l.colour_base[0] == 0 && l.depth_base == 256 * 1024);
  CHECK(l.gmem_used == 512 * 1024 && l.colour_base[1] == 0xffffffff && l.stencil_base == 0xffffffff);
  // 1920 x 1080 RGBA8 + Z24S8 in 512 KB (A320).
  CHECK(compute_bins(request(1920, 1080, 512 * 1024, 4, 4), &l) == BinError::None);
  CHECK(l.bin_width % 32 == 0 && l.bin_height % 32 == 0 && l.bin_width <= 992 && l.bin_height <= 992);
  CHECK(gmem_bytes_for(request(1920, 1080, 0, 4, 4), l.bin_width, l.bin_height) <= 512 * 1024);
  CHECK(l.columns * l.bin_width >= 1920 && l.rows * l.bin_height >= 1080 && (l.columns - 1) * l.bin_width < 1920 && (l.rows - 1) * l.bin_height < 1080);
  // A width beyond 992 needs at least two columns even with plenty of GMEM.
  CHECK(compute_bins(request(2000, 100, 64 * 1024 * 1024, 1), &l) == BinError::None && l.columns == 3 && l.bin_width == 672);
  // Placement: every buffer at a 16 KB boundary.
  BinRequest mrt = request(100, 100, 1024 * 1024, 4);
  mrt.colour_cpp[1] = 2;
  mrt.colour_cpp[3] = 8;
  mrt.depth_cpp = 4;
  mrt.stencil_cpp = 1;
  CHECK(compute_bins(mrt, &l) == BinError::None && l.bin_width == 128 && l.bin_height == 128);
  CHECK(l.colour_base[0] == 0 && l.colour_base[1] == 65536 && l.colour_base[2] == 0xffffffff && l.colour_base[3] == 98304);
  CHECK(l.depth_base == 98304 + 131072 && l.stencil_base == 98304 + 131072 + 65536 && l.gmem_used == 98304 + 131072 + 65536 + 16384);
  // The origin is rounded down to 32 and the area grows by it.
  BinRequest moved = request(100, 50, 1024 * 1024, 4);
  moved.x = 40;
  moved.y = 70;
  CHECK(compute_bins(moved, &l) == BinError::None && l.x == 32 && l.y == 64 && l.width == 108 && l.height == 56);
  // Does not fit: 16 targets worth of 16-byte pixels in a tiny GMEM.
  BinRequest huge = request(64, 64, 16 * 1024, 16, 16);
  huge.colour_cpp[1] = huge.colour_cpp[2] = huge.colour_cpp[3] = 16;
  CHECK(compute_bins(huge, &l) == BinError::DoesNotFit);
  CHECK(compute_bins(request(0, 10, 1024, 4), &l) == BinError::BadArgument);
  CHECK(compute_bins(request(10, 10, 1024 * 1024, 17), &l) == BinError::BadArgument);
  // Every layout of a range of sizes fits and covers the area.
  for (uint32_t w = 32; w <= 4096; w += 409)
    for (uint32_t h = 32; h <= 4096; h += 517)
      for (const uint32_t gmem : {128u * 1024, 512u * 1024, 1024u * 1024}) {
        const BinRequest r = request(w, h, gmem, 4, 4);
        CHECK(compute_bins(r, &l) == BinError::None);
        CHECK(gmem_bytes_for(r, l.bin_width, l.bin_height) <= gmem && l.bin_width <= 992 && l.bin_height <= 992);
        CHECK(l.columns * l.bin_width >= w && l.rows * l.bin_height >= h);
      }
}

void test_pipes() {
  BinLayout l;
  l.columns = 5;
  l.rows = 3;
  l.bin_width = l.bin_height = 192;
  l.width = 960;
  l.height = 576;
  PipePlan p;
  CHECK(assign_pipes(l, &p));
  // 3 rows: tpp_y 1; 5 * 3 > 8: tpp_x 2 (3 * 3 = 9 > 8), 3 (2 * 3 = 6).
  CHECK(p.tiles_x == 3 && p.tiles_y == 1 && p.pipe_count == 6 && p.pipes_per_row == 2);
  CHECK(p.pipes[1].x == 3 && p.pipes[1].w == 2 && p.pipes[2].y == 1 && p.pipes[5].x == 3 && p.pipes[5].y == 2);
  CHECK(p.pipe_of(4, 2) == 5 && p.index_in_pipe(4, 2) == 1 && p.pipe_of(2, 0) == 0 && p.index_in_pipe(2, 0) == 2);
  CHECK(hardware_binning_possible(l, p));
  // Every bin belongs to exactly one pipe, at a distinct index.
  std::vector<std::vector<int>> seen(8);
  for (uint32_t r = 0; r < l.rows; ++r)
    for (uint32_t c = 0; c < l.columns; ++c) {
      const uint32_t pipe = p.pipe_of(c, r);
      const VscPipe& v = p.pipes[pipe];
      CHECK(pipe < p.pipe_count && c >= v.x && c < v.x + v.w && r >= v.y && r < v.y + v.h);
      seen[pipe].push_back(static_cast<int>(p.index_in_pipe(c, r)));
    }
  for (uint32_t i = 0; i < p.pipe_count; ++i)
    for (size_t k = 0; k < seen[i].size(); ++k) CHECK(seen[i][k] == static_cast<int>(k));
  // 20 rows: tpp_y grows by 2 until ceil(20 / tpp_y) <= 8 (tpp_y 3), then tpp_x.
  l.columns = 4;
  l.rows = 20;
  CHECK(assign_pipes(l, &p) && p.tiles_y == 3 && p.tiles_x == 4 && p.pipe_count == 7);
  // Two bins, or a nonzero origin: no hardware binning.
  l.columns = 2;
  l.rows = 1;
  CHECK(assign_pipes(l, &p) && !hardware_binning_possible(l, p));
  l.columns = 4;
  l.rows = 4;
  l.x = 32;
  CHECK(assign_pipes(l, &p) && !hardware_binning_possible(l, p));
  // A pipe with more than 32 bins (6 x 6 tiles): binning refused; more than 15 x 15: no plan.
  l.x = 0;
  l.columns = 12;
  l.rows = 12;
  CHECK(assign_pipes(l, &p) && p.tiles_y == 3);
  l.columns = 24;
  l.rows = 12;
  CHECK(assign_pipes(l, &p) && p.tiles_x == 12 && !hardware_binning_possible(l, p));   // 12 x 3 = 36 bins per pipe
  l.columns = 40;
  CHECK(!assign_pipes(l, &p));   // 20 bins wide per pipe
  l.columns = 200;
  l.rows = 1;
  CHECK(!assign_pipes(l, &p));
  l.columns = 0;
  CHECK(!assign_pipes(l, &p));
}

void test_vsc_and_bins() {
  BinLayout l;
  CHECK(compute_bins(request(960, 576, 128 * 1024, 4, 4), &l) == BinError::None);
  PipePlan p;
  CHECK(assign_pipes(l, &p));
  std::vector<uint32_t> data;
  for (uint32_t i = 0; i < 8; ++i) data.push_back(0x74000000 + i * 0x40000);
  {
    Stream s;
    emit_vsc_setup(s.out, l, p, 0x73000000, ArrayView<const uint32_t>(data.data(), data.size()), 0x40000);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.steps[0].kind == drivertest::A3xxStep::Kind::Write && d.steps[0].reg == reg::kVscBinSize);
    CHECK(d.reg(reg::kVscBinSize) == ((l.bin_width >> 5) | (l.bin_height >> 5) << 5) && d.reg(reg::kVscSizeAddress) == 0x73000000);
    for (uint32_t i = 0; i < 8; ++i) {
      if (i < p.pipe_count) {
        const VscPipe& v = p.pipes[i];
        CHECK(d.reg(reg::kVscPipeConfig.at(i)) == (v.x | v.y << 10 | v.w << 20 | v.h << 24));
        CHECK(d.reg(reg::kVscPipeDataAddress.at(i)) == data[i] && d.reg(reg::kVscPipeDataLength.at(i)) == 0x40000 - 32);
      } else {
        CHECK(d.reg(reg::kVscPipeConfig.at(i)) == 0 && d.reg(reg::kVscPipeDataAddress.at(i)) == 0);
      }
    }
  }
  {
    Stream s;
    emit_vsc_setup(s.out, l, p, 0x73000000, ArrayView<const uint32_t>(data.data(), 1), 0x40000);   // too few buffers
    CHECK(!s.out.ok());
  }
  // The last bin with hardware binning: HLSQ_FLUSH, WFI, VSTREAM, SET_BIN_DATA, SET_BIN clipped.
  {
    Stream s;
    const uint32_t column = l.columns - 1, row = l.rows - 1;
    emit_bin_select(s.out, l, &p, column, row, 0x73000000, ArrayView<const uint32_t>(data.data(), data.size()));
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.steps[0].opcode == pkt::kOpEventWrite && d.steps[1].opcode == pkt::kOpWaitForIdle);
    const uint32_t pipe = p.pipe_of(column, row);
    CHECK(d.reg(reg::kPcVstreamControl) == ((p.pipes[pipe].w * p.pipes[pipe].h) << 16 | p.index_in_pipe(column, row) << 22));
    CHECK(d.packets(pkt::kOpSetBinData)[0] == std::vector<uint32_t>({data[pipe], 0x73000000 + 4 * pipe}));
    const BinRect r = bin_rect(l, column, row);
    CHECK(r.x2 == 959 && r.y2 == 575);
    CHECK(d.packets(adreno_cs::op::kCpSetBin)[0] == std::vector<uint32_t>({0, r.x1 | r.y1 << 16, r.x2 | r.y2 << 16}));
  }
  {
    Stream s;
    emit_bin_select(s.out, l, nullptr, 0, 0, 0, ArrayView<const uint32_t>());
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.reg(reg::kPcVstreamControl) == 0 && d.packets(pkt::kOpSetBinData).empty());
    CHECK(d.packets(adreno_cs::op::kCpSetBin)[0][2] == ((l.bin_width - 1) | (l.bin_height - 1) << 16));
    emit_bin_select(s.out, l, nullptr, l.columns, 0, 0, ArrayView<const uint32_t>());
    CHECK(!s.out.ok());
  }
}

}  // namespace

int main() {
  test_state_restore();
  test_private_memory();
  test_constants();
  test_vertex_fetch();
  test_draws();
  test_bins();
  test_pipes();
  test_vsc_and_bins();
  if (g_failed) {
    printf("AdrenoA3xxStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxStateTest: all passed\n");
  return 0;
}
