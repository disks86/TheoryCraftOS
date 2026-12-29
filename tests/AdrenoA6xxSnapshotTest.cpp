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

// Host test of the Adreno A6xx state capture (docs/Hardware/Qualcomm/AdrenoA6xx.md 6.4-6.6, Tables.md section 5): the banked cluster, HLSQ and
// shader reads (aperture and select values, both contexts, the a650 / a660 rules, registers restored), the indexed CP pairs with the memory-pool
// freeze, the debug buses and the A630 VBIF test bus, the generated lists, and the whole capture through the crash dumper and directly (same
// words), with a dumper that hangs, an SMMU stall, GX off and out-of-memory at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxSnapshot.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using drivertest::FakeAdrenoA6xxBankedGpu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
using namespace reg::gpu;

struct World {
  drivertest::FakeAdrenoGmuGpuMemory memory;
  FakeAdrenoA6xxBankedGpu gpu{&memory};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeAdrenoA6xxCxDbgc cx;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;
  adreno_gmu::AdrenoGmuRegisterMap map;
  adreno_gmu::AdrenoGmuCrashDumper dumper;
  bool ok = true;

  explicit World(uint32_t chip_id) {
    StringView machine[1] = {StringView("vendor,board")};
    ok &= find_chip(chip_id, ArrayView<const StringView>(machine, 1), &chip);
    if (!ok) return;
    power = chip.gmu->power;
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    ok &= map.bind(*chip.gmu, power, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    if (!ok) printf("world setup failed for %08x\n", chip_id);
  }
  CaptureInput input(bool with_dumper) {
    CaptureInput in;
    in.map = &map;
    in.chip = chip;
    in.power = power;
    in.time = &time;
    in.dumper = with_dumper ? &dumper : nullptr;
    in.cx_dbgc = &cx;
    in.gpu_initialized = true;
    in.after_hang = true;
    return in;
  }
};

uint32_t aperture(snapshot::ClusterId id, uint32_t ctx) { return (uint32_t(id) << 8) | (ctx << 4) | ctx; }

void test_tables() {
  // Tables.md section 5, as generated.
  CHECK(sizeof(snapshot::kClusters) / sizeof(snapshot::kClusters[0]) == 7);
  CHECK(snapshot::kClusters[0].id == snapshot::ClusterId::Gras && snapshot::kClusters[0].ranges.size() == 9);
  CHECK(snapshot::kClusters[1].has_select && snapshot::kClusters[1].select == 0 && snapshot::kClusters[2].select == 9);
  CHECK(uint32_t(snapshot::ClusterId::Fe) == 0 && uint32_t(snapshot::ClusterId::VpcPs) == 6 && uint32_t(snapshot::ClusterId::None) == 7);
  CHECK(sizeof(snapshot::kDbgAhbClusters) / sizeof(snapshot::kDbgAhbClusters[0]) == 15);
  CHECK(snapshot::kDbgAhbClusters[0].base == 0x2e000 && snapshot::kDbgAhbClusters[0].state_type == 0x41);
  CHECK(sizeof(snapshot::kHlsqRegisters) / sizeof(snapshot::kHlsqRegisters[0]) == 3 && snapshot::kHlsqRegisters[2].state_type == 0);
  const snapshot::ShaderBlock& first = snapshot::kShaderBlocks[0];
  CHECK(first.type == 0x9 && first.dwords == 0x200);
  const snapshot::ShaderBlock& last = snapshot::kShaderBlocks[sizeof(snapshot::kShaderBlocks) / sizeof(snapshot::kShaderBlocks[0]) - 1];
  CHECK(last.type == 0x73 && last.dwords == 0x200);
  CHECK(range_words(snapshot::kA6xxAhbRegisters) == 5 && snapshot::kA660Registers[0].first == 0xe3c);
  CHECK(sizeof(snapshot::kA6xxDebugbusBlocks) / sizeof(snapshot::kA6xxDebugbusBlocks[0]) == 39);
  CHECK(sizeof(snapshot::kA650DebugbusBlocks) / sizeof(snapshot::kA650DebugbusBlocks[0]) == 13);
  CHECK(snapshot::kA6xxCxDebugbusBlocks[0].block == snapshot::DebugBusBlock::GmuCx && snapshot::kA6xxCxDebugbusBlocks[1].block == snapshot::DebugBusBlock::Cx);
  CHECK(uint8_t(snapshot::DebugBusBlock::Sptp5) == 0x5d && uint8_t(snapshot::DebugBusBlock::Vbif) == 0x3);
  // The 6.4 encodings.
  CHECK(cluster_aperture_value(snapshot::ClusterId::Ps, 1) == 0x511 && hlsq_select_value(0x21, 1) == 0x2300 && shader_select_value(0x29, 2) == 0x2902);
  CHECK(hlsq_aperture_register(0x2a000, 0xa800) == kHlsqDbgAhbReadAperture);
  CHECK(reg::gpu::kCpLpacProgFifoSize == 0xb34);
}

void test_direct_clusters() {
  World w(0x06030001);   // A630
  CHECK(w.ok);
  w.gpu.poke(kCpApertureCntlCd, 0x77);
  w.gpu.poke(kRbSubBlockSelCntlCd, 0x3);
  for (const snapshot::Cluster& c : snapshot::kClusters) {
    std::vector<uint32_t> out(range_words(c.ranges));
    for (uint32_t ctx = 0; ctx < 2; ++ctx) {
      CHECK(read_cluster_direct(w.map, *w.chip.entry, c, ctx, ArrayView<uint32_t>(out.data(), out.size())));
      uint64_t at = 0;
      bool all = true;
      for (const snapshot::Range& r : c.ranges)
        for (uint32_t reg = r.first; reg <= r.last; ++reg)
          all &= out[at++] == FakeAdrenoA6xxBankedGpu::cluster_value(reg, aperture(c.id, ctx), c.has_select ? c.select : 3);
      CHECK(all);
    }
    // Refusals: a third context, a wrong size.
    CHECK(!read_cluster_direct(w.map, *w.chip.entry, c, 2, ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(!read_cluster_direct(w.map, *w.chip.entry, c, 0, ArrayView<uint32_t>(out.data(), out.size() - 1)));
  }
  // The aperture and the select are left as found.
  CHECK(w.gpu.peek(kCpApertureCntlCd) == 0x77 && w.gpu.peek(kRbSubBlockSelCntlCd) == 0x3);
  // The PS row without a select: PS on A630, VPC_PS on the a650 family; the 0x9807 FE row only on the a660 family.
  const snapshot::Cluster& plain_ps = snapshot::kClusters[3];
  CHECK(cluster_read_id(*w.chip.entry, plain_ps) == snapshot::ClusterId::Ps && !cluster_read_on(*w.chip.entry, snapshot::kClusters[6]));
  World a650(0x06050002), a660(0x06060001);
  CHECK(cluster_read_id(*a650.chip.entry, plain_ps) == snapshot::ClusterId::VpcPs && !cluster_read_on(*a650.chip.entry, snapshot::kClusters[6]));
  CHECK(cluster_read_on(*a660.chip.entry, snapshot::kClusters[6]) && cluster_read_id(*a660.chip.entry, snapshot::kClusters[0]) == snapshot::ClusterId::Gras);
  std::vector<uint32_t> out(range_words(plain_ps.ranges));
  CHECK(read_cluster_direct(a650.map, *a650.chip.entry, plain_ps, 1, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[0] == FakeAdrenoA6xxBankedGpu::cluster_value(0x9200, aperture(snapshot::ClusterId::VpcPs, 1), 0));
}

void test_direct_hlsq_and_shader() {
  World w(0x06040001);   // A640
  w.gpu.poke(kHlsqDbgReadSel, 0x1234);
  for (const snapshot::DbgAhbCluster& c : snapshot::kDbgAhbClusters) {
    std::vector<uint32_t> out(range_words(c.ranges));
    for (uint32_t ctx = 0; ctx < 2; ++ctx) {
      CHECK(read_dbgahb_direct(w.map, c, ctx, ArrayView<uint32_t>(out.data(), out.size())));
      uint64_t at = 0;
      bool all = true;
      for (const snapshot::Range& r : c.ranges)
        for (uint32_t reg = r.first; reg <= r.last; ++reg)
          all &= out[at++] == drivertest::a6xx_banked_value(reg - c.base / 4, 0x10000 + ((c.state_type + 2 * ctx) << 8));
      CHECK(all);
    }
    CHECK(!read_dbgahb_direct(w.map, c, 2, ArrayView<uint32_t>(out.data(), out.size())));
  }
  for (const snapshot::HlsqRegisters& l : snapshot::kHlsqRegisters) {
    std::vector<uint32_t> out(range_words(l.ranges));
    CHECK(read_hlsq_direct(w.map, l, ArrayView<uint32_t>(out.data(), out.size())));
    CHECK(out[0] == drivertest::a6xx_banked_value(l.ranges[0].first - l.base / 4, 0x10000 + (l.state_type << 8)));
  }
  const snapshot::ShaderBlock& block = snapshot::kShaderBlocks[6];   // SP_INST_DATA
  std::vector<uint32_t> out(block.dwords);
  CHECK(read_shader_bank_direct(w.map, block, 2, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[0] == drivertest::a6xx_banked_value(0, 0x10000 + ((block.type << 8) | 2)) &&
        out[block.dwords - 1] == drivertest::a6xx_banked_value(block.dwords - 1, 0x10000 + ((block.type << 8) | 2)));
  CHECK(!read_shader_bank_direct(w.map, block, 3, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(w.gpu.peek(kHlsqDbgReadSel) == 0x1234);
  // The RB lists with their select.
  std::vector<uint32_t> rbp(range_words(snapshot::kA6xxRbRbpRegisters));
  CHECK(read_list_direct(w.map, snapshot::kA6xxRbRbpRegisters, true, kRbSelectRbp, ArrayView<uint32_t>(rbp.data(), rbp.size())));
  CHECK(rbp[0] == drivertest::a6xx_banked_value(0x8e01, 0x709));
}

void test_cp_indexed() {
  World a630(0x06030001), a650(0x06050002);
  std::vector<uint32_t> out(0x8000);
  const ArrayView<uint32_t> view(out.data(), out.size());
  uint32_t words = 0;
  CHECK(cp_indexed_words(a630.map, a630.chip, CpIndexedPort::SqeStat) == 0x33 && cp_indexed_words(a630.map, a630.chip, CpIndexedPort::DrawState) == 0x100);
  CHECK(cp_indexed_words(a630.map, a630.chip, CpIndexedPort::UcodeDbg) == 0x8000 && cp_indexed_words(a630.map, a630.chip, CpIndexedPort::MemPool) == 0x2060);
  CHECK(cp_indexed_words(a630.map, a630.chip, CpIndexedPort::Roq) == (0x02000140u >> 14));
  CHECK(read_cp_indexed(a630.map, a630.chip, CpIndexedPort::DrawState, view, &words) && words == 0x100);
  CHECK(out[0] == FakeAdrenoA6xxBankedGpu::port_value(1, 0) && out[0xff] == FakeAdrenoA6xxBankedGpu::port_value(1, 0xff));
  CHECK(!read_cp_indexed(a630.map, a630.chip, CpIndexedPort::DrawState, view.first(0xff), &words) && words == 0);
  // The memory pool on A630: the size zeroed for the read and restored, the saved size put in word 0x2000.
  a630.gpu.poke(kCpMemPoolSize, 128);
  a630.gpu.writes_log.clear();
  CHECK(read_cp_indexed(a630.map, a630.chip, CpIndexedPort::MemPool, view, &words) && words == 0x2060);
  CHECK(out[0x2000] == 128 && out[0x1fff] == FakeAdrenoA6xxBankedGpu::port_value(4, 0x1fff) && a630.gpu.peek(kCpMemPoolSize) == 128);
  CHECK(!a630.gpu.writes_log.empty() && a630.gpu.writes_log.front() == std::make_pair(kCpMemPoolSize, 0u));
  // On the a650 family CP_CHICKEN_DBG bit 2 freezes it instead.
  a650.gpu.poke(kCpChickenDbg, 0x1);
  a650.gpu.writes_log.clear();
  CHECK(read_cp_indexed(a650.map, a650.chip, CpIndexedPort::MemPool, view, &words) && words == 0x2060);
  CHECK(a650.gpu.writes_log.front() == std::make_pair(kCpChickenDbg, 0x5u) && a650.gpu.peek(kCpChickenDbg) == 0x1);
  CHECK(out[0x2000] == FakeAdrenoA6xxBankedGpu::port_value(4, 0x2000));
}

void test_debug_bus() {
  World w(0x06050002);   // A650: GBIF, a650 family
  const DebugBusController gx = gx_debug_bus(w.gpu);
  program_debug_bus(gx);
  CHECK(w.gpu.peek(kDbgcCfgDbgbusCntlt) == 0xf0000000 && w.gpu.peek(kDbgcCfgDbgbusCntlm) == 0x0f000000);
  CHECK(w.gpu.peek(kDbgcCfgDbgbusBytel0) == 0x76543210 && w.gpu.peek(kDbgcCfgDbgbusBytel1) == 0xfedcba98);
  std::vector<uint32_t> out(0x200);
  const uint64_t delays = w.time.delay_count();
  CHECK(read_debug_bus(gx, 0x1, 0x100, w.time, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(out[0] == drivertest::a6xx_banked_value(0x100, 0x30002) && out[1] == drivertest::a6xx_banked_value(0x100, 0x30001));
  CHECK(out[0x1ff] == drivertest::a6xx_banked_value(0x1ff, 0x30001) && w.time.delay_count() - delays == 0x100);
  CHECK(!read_debug_bus(gx, 0x1, 0x101, w.time, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(!read_debug_bus(gx, 0x1, 0x10, w.time, ArrayView<uint32_t>(out.data(), 0x21)));
  snapshot::DebugBusEntry blocks[kMaxGxDebugBusBlocks];
  CHECK(gx_debug_bus_blocks(*w.chip.entry, ArrayView<snapshot::DebugBusEntry>(blocks, kMaxGxDebugBusBlocks)) == 39 + 1 + 13);
  CHECK(blocks[39].block == snapshot::DebugBusBlock::Vbif && blocks[40].block == snapshot::DebugBusBlock::Rb2);
  World a630(0x06030001), a640(0x06040001);
  CHECK(gx_debug_bus_blocks(*a630.chip.entry, ArrayView<snapshot::DebugBusEntry>(blocks, kMaxGxDebugBusBlocks)) == 39);
  CHECK(gx_debug_bus_blocks(*a640.chip.entry, ArrayView<snapshot::DebugBusEntry>(blocks, kMaxGxDebugBusBlocks)) == 40);
  CHECK(gx_debug_bus_blocks(*w.chip.entry, ArrayView<snapshot::DebugBusEntry>(blocks, 10)) == 10);
  // The CX controller.
  const DebugBusController cx = cx_debug_bus(w.cx);
  program_debug_bus(cx);
  CHECK(w.cx.peek(reg::cx_dbgc::kCfgDbgbusCntlt) == 0xf0000000 && w.cx.peek(reg::cx_dbgc::kCfgDbgbusBytel1) == 0xfedcba98);
  CHECK(read_debug_bus(cx, 0x17, 2, w.time, ArrayView<uint32_t>(out.data(), 4)) && out[2] == drivertest::a6xx_banked_value(0x1701, 0x50002));
}

void test_vbif_test_bus() {
  World w(0x06030001);
  w.gpu.poke(kVbifClkon, 0x1);
  std::vector<uint32_t> out(kVbifTestBusWords);
  CHECK(read_vbif_test_bus(w.gpu, ArrayView<uint32_t>(out.data(), out.size())));
  CHECK(w.gpu.peek(kVbifClkon) == 0x1);
  // Arbiter 1 entry 3, XIN AXI port 4 entry 17, XIN core 3 entry 11.
  CHECK(out[16 + 3] == drivertest::a6xx_banked_value(3, 0x40000 ^ (1u << 17) ^ (2u << 28)));
  CHECK(out[32 + 4 * 18 + 17] == drivertest::a6xx_banked_value(17, 0x40000 ^ (1u << 4) ^ (2u << 28)));
  CHECK(out[32 + 90 + 3 * 12 + 11] == drivertest::a6xx_banked_value(11, 0x40000 ^ (1u << 3) ^ (1u << 28)));
  bool none_bad = true;
  for (const uint32_t v : out) none_bad &= v != 0xbad;
  CHECK(none_bad);
  CHECK(!read_vbif_test_bus(w.gpu, ArrayView<uint32_t>(out.data(), out.size() - 1)));
}

// Every section's words compared between two snapshots.
bool same_snapshot(const AdrenoA6xxSnapshot& a, const AdrenoA6xxSnapshot& b) {
  if (a.sections().size() != b.sections().size() || a.total_words() != b.total_words()) return false;
  for (uint64_t i = 0; i < a.sections().size(); ++i) {
    const SnapshotSection& x = a.sections()[i];
    const SnapshotSection* y = b.find(x.kind, x.index, x.context, x.first_register);
    if (!y || y->words != x.words) return false;
    const ArrayView<const uint32_t> wx = a.words(x), wy = b.words(*y);
    for (uint64_t j = 0; j < wx.size(); ++j) {
      if (wx[j] != wy[j]) {
        printf("  differs: %s %u ctx %u reg 0x%x word %llu: %08x / %08x\n", section_kind_name(x.kind), x.index, x.context, x.first_register,
               static_cast<unsigned long long>(j), wx[j], wy[j]);
        return false;
      }
    }
  }
  return true;
}

void test_capture(uint32_t chip_id) {
  World w(chip_id);
  CHECK(w.ok);
  if (!w.ok) return;
  const bool gmu = w.power != adreno_gmu::PowerControl::Wrapper;
  CHECK(w.dumper.allocate(w.memory) == adreno_gmu::AdrenoGmuCrashDumper::Status::Ok);
  // After a hang the dumper halts the SQE (CP_SQE_CNTL = 3) before it runs; start from that state so both captures read the same plain list.
  w.gpu.poke(kCpSqeCntl, 3);
  AdrenoA6xxSnapshot with_dumper(w.arena), direct(w.arena);
  // A first capture leaves the dumper's own registers (0x900-0x903, in the plain list) as every later capture finds them.
  CHECK(capture_state(w.input(true), with_dumper).ok());
  w.gpu.dumper_runs = 0;
  const CaptureReport r1 = capture_state(w.input(true), with_dumper);
  CHECK(r1.ok() && r1.used_dumper && r1.dumper == adreno_gmu::AdrenoGmuCrashDumper::Status::Ok && r1.dumper_runs >= 2);
  CHECK(w.gpu.dumper_runs == r1.dumper_runs && r1.sections == with_dumper.sections().size());
  const CaptureReport r2 = capture_state(w.input(false), direct);
  CHECK(r2.ok() && !r2.used_dumper && r2.dumper_runs == 0);
  CHECK(same_snapshot(with_dumper, direct));
  // The cluster words are the banked values of their aperture.
  const snapshot::Cluster& gras = snapshot::kClusters[0];
  const SnapshotSection* s = with_dumper.find(SectionKind::Cluster, 0, 1, gras.ranges[1].first);
  CHECK(s && s->words == gras.ranges[1].count() &&
        with_dumper.words(*s)[2] == FakeAdrenoA6xxBankedGpu::cluster_value(gras.ranges[1].first + 2, aperture(snapshot::ClusterId::Gras, 1), 0));
  const SnapshotSection* rbp = with_dumper.find(SectionKind::Cluster, 2, 0, 0x88f0);
  CHECK(rbp && with_dumper.words(*rbp)[0] == FakeAdrenoA6xxBankedGpu::cluster_value(0x88f0, aperture(snapshot::ClusterId::Ps, 0), 9));
  const SnapshotSection* shader = with_dumper.find(SectionKind::Shader, 0, 2, kHlsqDbgAhbReadAperture);
  CHECK(shader && shader->words == 0x200 && with_dumper.words(*shader)[5] == drivertest::a6xx_banked_value(5, 0x10000 + 0x902));
  CHECK((with_dumper.find(SectionKind::Cluster, 6, 0, 0x9807) != nullptr) == is_a660_family(*w.chip.entry));
  // Plain lists, the CP pairs and the buses.
  CHECK(with_dumper.find(SectionKind::Registers, uint16_t(PlainList::A6xx), 0, 0) != nullptr);
  CHECK((with_dumper.find(SectionKind::Registers, uint16_t(PlainList::Gbif), 0, 0x3c00) != nullptr) == has_gbif(*w.chip.entry));
  CHECK((with_dumper.find(SectionKind::Registers, uint16_t(PlainList::Vbif), 0, 0x3000) != nullptr) == !has_gbif(*w.chip.entry));
  const SnapshotSection* draw = with_dumper.find(SectionKind::CpIndexed, uint16_t(CpIndexedPort::DrawState));
  CHECK(draw && draw->words == 0x100);
  const SnapshotSection* cp = with_dumper.find(SectionKind::DebugBus, 0x1);
  CHECK(cp && cp->words == 0x200 && with_dumper.words(*cp)[1] == drivertest::a6xx_banked_value(0x100, 0x30001));
  CHECK(with_dumper.find(SectionKind::CxDebugBus, 0x13) != nullptr && with_dumper.find(SectionKind::CxDebugBus, 0x17) != nullptr);
  CHECK((with_dumper.find(SectionKind::VbifTestBus, 0) != nullptr) == !has_gbif(*w.chip.entry));
  CHECK((with_dumper.find(SectionKind::Gmu, uint16_t(PlainList::GmuCx), 0, 0x1f400) != nullptr) == gmu);
  CHECK((with_dumper.find(SectionKind::Rscc, uint16_t(PlainList::GmuRscc), 0, 0x8c) != nullptr) == gmu);

  // A dumper that never finishes: 10 ms, then the planned reads are made directly and the dumper is left alone.
  w.gpu.dumper_hang = true;
  AdrenoA6xxSnapshot hung(w.arena);
  const uint64_t start = w.time.now_us();
  const CaptureReport r3 = capture_state(w.input(true), hung);
  CHECK(r3.ok() && r3.dumper == adreno_gmu::AdrenoGmuCrashDumper::Status::Timeout && r3.dumper_runs == 1);
  CHECK(w.time.now_us() - start >= adreno_gmu::AdrenoGmuCrashDumper::kTimeoutUs && same_snapshot(hung, direct));
  w.gpu.dumper_hang = false;
  // An SMMU stalled on a fault: the dumper refuses, the CPU reads.
  CaptureInput stalled = w.input(true);
  stalled.smmu_stalled = true;
  AdrenoA6xxSnapshot s4(w.arena);
  const CaptureReport r4 = capture_state(stalled, s4);
  CHECK(r4.ok() && r4.dumper == adreno_gmu::AdrenoGmuCrashDumper::Status::SmmuStalled && same_snapshot(s4, direct));
  // Not initialized since power-up: refused as well.
  CaptureInput fresh = w.input(true);
  fresh.gpu_initialized = false;
  const CaptureReport r5 = capture_state(fresh, s4);
  CHECK(r5.ok() && r5.dumper == adreno_gmu::AdrenoGmuCrashDumper::Status::NotInitialized && same_snapshot(s4, direct));
  w.dumper.release(w.memory);
}

void test_gx_off_and_memory() {
  World w(0x06030001);   // A630, a GMU part
  // GX off (SPTPRAC_PWR_CLK_STATUS bits 6/7 set): only the GMU lists.
  w.gmu.poke(w.map.gmu_byte(adreno_gmu::reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0xc0);
  AdrenoA6xxSnapshot s(w.arena);
  CaptureReport r = capture_state(w.input(false), s);
  CHECK(r.gx_off && !r.ok() && s.find(SectionKind::Gmu, uint16_t(PlainList::GmuCx), 0, 0x1f400) != nullptr);
  CHECK(s.find(SectionKind::Gmu, uint16_t(PlainList::GmuGx), 0, 0x1a800) == nullptr && s.find(SectionKind::Registers, 0) == nullptr);
  w.gmu.poke(w.map.gmu_byte(adreno_gmu::reg::gmu::kGmuSptpracPwrClkStatusA6xx), 0);
  // Out of memory at every allocation: the capture stops and says so, nothing leaks (DmaArena checks at the end).
  bool every = true;
  for (uint32_t n = 0; n < 64; ++n) {
    w.arena.fail_after(n);
    AdrenoA6xxSnapshot t(w.arena);
    const CaptureReport rt = capture_state(w.input(false), t);
    w.arena.clear_failures();
    if (!rt.out_of_memory) break;
    every &= !rt.ok();
  }
  CHECK(every);
  // A missing input.
  CaptureInput bad = w.input(false);
  bad.time = nullptr;
  CHECK(!capture_state(bad, s).ok());
}

}  // namespace

int main() {
  test_tables();
  test_direct_clusters();
  test_direct_hlsq_and_shader();
  test_cp_indexed();
  test_debug_bus();
  test_vbif_test_bus();
  test_capture(0x06030001);   // A630: GMU, VBIF
  test_capture(0x06010000);   // A610: wrapper
  test_capture(0x06050002);   // A650: a650 family
  test_capture(0x06060001);   // A660: a660 family
  test_gx_off_and_memory();
  if (g_failed) {
    printf("AdrenoA6xxSnapshotTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxSnapshotTest: all passed\n");
  return 0;
}
