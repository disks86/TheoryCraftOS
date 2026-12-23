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

// PFIFO / PBDMA interrupts, the MMU fault decode and the channel recovery of the Maxwell/Pascal unit against
// docs/Hardware/Nvidia/MaxwellPascal.md 5.8, 14.3 and 14.4 (and NVE0Kepler.md 14.3 and 15.7, which 14.3 builds on): the info word in both
// layouts (cross-checked field by field against MemoryAndFifo's independent decoder over many words), the names of 14.3, every PFIFO
// cause with its exact register traffic, the PBDMA software-method slots, the NOP replacement and PB_HEADER reset, INTR_1, the order of
// the acknowledgements, unknown bits masked off, a dead GPU, the recovery sequence of a TSG with its timeouts and a failed engine reset,
// and the context-switch timeout's forced faults.
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifoIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using A = hardware::nv_memfifo::NvMemFifoAperture;

namespace {

// GR (engine 0, fault ID 0) on runlist 0 served by PBDMA 0 and 1; CE0 (engine 1, fault ID 0x15) on runlist 2 served by PBDMA 2.
NvMaxwellFifoInfo fifo_info() {
  NvMaxwellFifoInfo f;
  f.channels = 512;
  f.pbdma_mask = 0x7;
  f.pbdma_count = 3;
  f.pbdma_runlists[0] = 1u << 0;
  f.pbdma_runlists[1] = 1u << 0;
  f.pbdma_runlists[2] = 1u << 2;
  f.engine_count = 2;
  f.engines[0].kind = NvMaxwellEngineKind::Gr;
  f.engines[0].engine_id = 0;
  f.engines[0].runlist = 0;
  f.engines[0].has_fault_id = true;
  f.engines[0].fault_id = 0;
  f.engines[0].has_reset = true;
  f.engines[0].reset = 12;
  f.engines[1].kind = NvMaxwellEngineKind::Ce;
  f.engines[1].engine_id = 1;
  f.engines[1].runlist = 2;
  f.engines[1].has_fault_id = true;
  f.engines[1].fault_id = 0x15;
  return f;
}

struct Events final : INvMaxwellFifoEvents {
  std::vector<NvMaxwellMmuFault> faults;
  std::vector<uint32_t> bars;
  std::vector<std::string> log;
  bool handle_sw = true;
  int ctxsw = 0, nonstall = 0;
  void mmu_fault(const NvMaxwellMmuFault& f) override { faults.push_back(f); }
  void bar_fault(uint32_t bar) override { bars.push_back(bar); }
  bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override {
    log.push_back("sw " + std::to_string(pbdma) + " " + std::to_string(channel) + " " + std::to_string(subchannel) + " " +
                  std::to_string(method) + " " + std::to_string(data));
    return handle_sw;
  }
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override {
    log.push_back("err " + std::to_string(pbdma) + " " + std::to_string(channel) + " " + std::to_string(intr0) + " " + std::to_string(intr1) +
                  (fatal ? " fatal" : ""));
  }
  void ctxsw_timeout() override { ++ctxsw; }
  void non_stall() override { ++nonstall; }
};

// PFIFO's interrupt registers as write-one-to-clear status words.
void define_status(nvmaxtest::Bar0& bar0) {
  bar0.define(reg::kFifoIntr).write_one_to_clear();
  bar0.define(reg::kFifoFaultPending).write_one_to_clear();
  bar0.define(reg::kFifoPbdmaPending).write_one_to_clear();
  bar0.define(reg::kFifoChswError).write_one_to_clear();
  bar0.define(reg::kFifoRunlistIntr).write_one_to_clear();
  for (uint32_t n = 0; n < 4; ++n) {
    bar0.define(reg::kPbdmaBase + reg::kPbdmaStride * n + reg::kPbdmaIntr0).write_one_to_clear();
    bar0.define(reg::kPbdmaBase + reg::kPbdmaStride * n + reg::kPbdmaIntr1).write_one_to_clear();
  }
  bar0.poke(reg::kFifoIntrEnable, 0xffffffff);
}

void test_decode() {
  const NvMaxwellChip gm = nvmaxtest::chip(0x124), gp = nvmaxtest::chip(0x134);
  const NvMaxwellFifoInfo fifo = fifo_info();
  NvMaxwellMmuFault f;
  // Maxwell: reason 3:0, hub bit 6, write bit 7, client 13:8, GPC 28:24.
  CHECK(nvmaxwell_decode_fault(gm, &fifo, 0, 0x00012345, 0x89abc000, 0x12, (3u << 24) | (0x0e << 8) | (1u << 7) | 0x2, &f));
  CHECK_EQ(f.instance, 0x12345000ull);
  CHECK_EQ(f.address, 0x1289abc000ull);
  CHECK_EQ(f.reason, 2u);
  CHECK(!f.hub);
  CHECK(f.write());
  CHECK_EQ(f.client, 0x0eu);
  CHECK_EQ(f.gpc, 3u);
  CHECK(strcmp(f.reason_name, "PTE") == 0);
  CHECK(strcmp(f.client_name, "GPCCS") == 0);
  CHECK(strcmp(f.unit_name, "GR") == 0);
  CHECK_EQ(f.engine, 0);
  CHECK(nvmaxwell_decode_fault(gm, &fifo, 5, 0, 0, 0, (1u << 6) | (0x05 << 8) | 0xf, &f));
  CHECK(f.hub && strcmp(f.client_name, "FECS") == 0 && strcmp(f.reason_name, "INFO_TYPE_POISONED") == 0);
  CHECK(strcmp(f.unit_name, "BAR2") == 0);
  CHECK_EQ(f.engine, -1);
  // Pascal: reason 4:0, hub bit 20, access 18:16, client 14:8.
  CHECK(nvmaxwell_decode_fault(gp, &fifo, 0x15, 0, 0, 0, (1u << 20) | (1u << 16) | (0x1f << 8) | 0x10, &f));
  CHECK(f.hub && f.write() && f.client == 0x1f && f.reason == 0x10);
  CHECK(strcmp(f.client_name, "AFALCON") == 0);
  CHECK(strcmp(f.reason_name, "UNKNOWN") == 0);
  CHECK(strcmp(f.unit_name, "CE") == 0);
  CHECK(nvmaxwell_decode_fault(gp, &fifo, 1, 0, 0, 0, 0x24 << 8, &f));
  CHECK(strcmp(f.client_name, "GPC_RGG_UTLB") == 0);
  CHECK(!nvmaxwell_decode_fault(gp, &fifo, 32, 0, 0, 0, 0, &f));
  // Fixed units per family.
  CHECK(strcmp(nvmaxwell_fault_unit_name(gm, nullptr, 6), "SCHED") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gp, nullptr, 6), "HOST0") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gm, nullptr, 0x0f), "HOSTSR") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gp, nullptr, 0x10), "HOST10") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gm, nullptr, 2), "CAPTURE") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gp, nullptr, 2), "UNKNOWN") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gp, nullptr, 0x1f), "PHYSICAL") == 0);
  CHECK(strcmp(nvmaxwell_fault_unit_name(gm, nullptr, 0x17), "PMU") == 0);
  CHECK(strcmp(nvmaxwell_bind_error_name(0xb), "UNBIND_WHILE_PARKED") == 0);
  CHECK(strcmp(nvmaxwell_pbdma_intr0_name(23), "DEVICE") == 0);
  CHECK(nvmaxwell_pbdma_intr0_name(24) == nullptr);
  CHECK(strcmp(nvmaxwell_pbdma_intr1_name(4), "HCE_ILLEGAL_CLASS") == 0);
  CHECK(strcmp(nvmaxwell_pfifo_intr_name(29), "PBDMA_INTR") == 0);
  // Cross-check with MemoryAndFifo's own reading of the same words.
  for (const uint16_t chipset : {0x117, 0x124, 0x132, 0x134, 0x13b}) {
    const NvMaxwellChip c = nvmaxtest::chip(chipset);
    hardware::nv_memfifo::NvMemFifoChip mf;
    CHECK(nvmaxwell_memfifo_chip(c, &mf) == NvMaxwellStatus::Ok);
    uint32_t x = 0x12345678;
    for (int i = 0; i < 2000; ++i) {
      x = x * 1664525u + 1013904223u;
      hardware::nv_memfifo::NvMemFifoMmuFault theirs;
      NvMaxwellMmuFault ours;
      CHECK(nvmaxwell_decode_fault(c, nullptr, 7, x >> 4, x, ~x, x, &ours));
      CHECK(hardware::nv_memfifo::nvmf_decode_fault_unit(mf, 7, x >> 4, x, ~x, x, &theirs));
      CHECK_EQ(ours.reason, theirs.reason);
      CHECK_EQ(ours.hub, theirs.hub);
      CHECK_EQ(ours.access, theirs.access);
      CHECK_EQ(ours.client, theirs.client);
      CHECK_EQ(ours.gpc, theirs.gpc);
      CHECK_EQ(ours.address, theirs.address);
    }
  }
}

void test_simple_causes() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  const NvMaxwellFifoInfo fifo = fifo_info();
  nvmaxtest::Bar0 bar0;
  define_status(bar0);
  Events ev;
  bar0.poke(reg::kFifoIntr, kPfifoBindError | kPfifoPioError | kPfifoSchedError | kPfifoChswError | kPfifoFbFlushTimeout | kPfifoLbError |
                                kPfifoDroppedMmuFault | kPfifoRunlistEvent | kPfifoNonStall);
  bar0.poke(reg::kFifoBindError, 0x105);
  bar0.poke(reg::kFifoSchedError, 0x0a);
  bar0.poke(reg::kFifoChswError, 0x40);
  bar0.poke(reg::kFifoRunlistIntr, 0x5);
  bar0.poke(reg::kFifoFaultPending, 0x0);
  NvMaxwellFifoReport r;
  nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
  CHECK(r.read == NvMaxwellStatus::Ok);
  CHECK_EQ(r.bind_code, 5u);
  CHECK_EQ(r.sched_code, 0x0au);
  CHECK(r.ctxsw_timeout);
  CHECK_EQ(ev.ctxsw, 1);
  CHECK_EQ(r.chsw_status, 0x40u);
  CHECK_EQ(r.runlist_events, 5u);
  CHECK(r.non_stall);
  CHECK_EQ(ev.nonstall, 1);
  CHECK_EQ(r.masked, 0u);
  CHECK_EQ(bar0.peek(reg::kFifoIntr), 0u);
  CHECK(bar0.wrote_exactly({{reg::kFifoIntr, kPfifoBindError},
                            {reg::kFifoIntr, kPfifoPioError},
                            {reg::kFifoIntr, kPfifoSchedError},
                            {reg::kFifoChswError, 0x40},
                            {reg::kFifoIntr, kPfifoChswError},
                            {reg::kFifoIntr, kPfifoFbFlushTimeout},
                            {reg::kFifoIntr, kPfifoLbError},
                            {reg::kFifoIntr, kPfifoDroppedMmuFault},
                            {reg::kFifoRunlistIntr, 5},
                            {reg::kFifoIntr, kPfifoRunlistEvent},
                            {reg::kFifoIntr, kPfifoNonStall}}));
  // A cause the document does not name: acknowledged and masked off.
  nvmaxtest::Bar0 odd;
  define_status(odd);
  odd.poke(reg::kFifoIntr, 0x4);
  nvmaxwell_fifo_intr(chip, fifo, odd, ev, &r);
  CHECK_EQ(r.masked, 0x4u);
  CHECK(odd.wrote_exactly({{reg::kFifoIntr, 0x4}, {reg::kFifoIntrEnable, 0xfffffffb}}));
  // Disabled bits are not looked at.
  nvmaxtest::Bar0 off;
  define_status(off);
  off.poke(reg::kFifoIntrEnable, 0);
  off.poke(reg::kFifoIntr, kPfifoBindError);
  nvmaxwell_fifo_intr(chip, fifo, off, ev, &r);
  CHECK(off.writes().empty());
  // A dead GPU, a PRI error: nothing written.
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  nvmaxwell_fifo_intr(chip, fifo, dead, ev, &r);
  CHECK(r.read == NvMaxwellStatus::DeviceLost);
  CHECK(dead.writes().empty());
  nvmaxtest::Bar0 pri;
  pri.poke(reg::kFifoIntr, 0xbadf1001);
  nvmaxwell_fifo_intr(chip, fifo, pri, ev, &r);
  CHECK(r.read == NvMaxwellStatus::PrivError);
  CHECK(pri.writes().empty());
}

void test_mmu_faults() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x134);
  const NvMaxwellFifoInfo fifo = fifo_info();
  nvmaxtest::Bar0 bar0;
  define_status(bar0);
  Events ev;
  bar0.poke(reg::kFifoIntr, kPfifoMmuFault);
  bar0.poke(reg::kFifoFaultPending, (1u << 0) | (1u << 4) | (1u << 0x15));
  bar0.poke(reg::kFifoFaultUnit + 0x0, 0x00001234);
  bar0.poke(reg::kFifoFaultUnit + 0xc, 0x2);
  bar0.poke(reg::kFifoFaultUnit + 0x40 + 0xc, 0x1);
  bar0.poke(reg::kFifoFaultUnit + 0x150, 0x00005678);
  bar0.poke(reg::kFifoEngineFault + 4 * 0, 0x100);   // GR's fault was forced by the ctxsw timeout recovery
  NvMaxwellFifoReport r;
  nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
  CHECK_EQ(r.fault_units, (1u << 0) | (1u << 4) | (1u << 0x15));
  CHECK_EQ(ev.faults.size(), 3u);
  if (ev.faults.size() == 3) {
    CHECK(ev.faults[0].unit == 0 && ev.faults[0].forced && ev.faults[0].instance == 0x1234000);
    CHECK(ev.faults[1].unit == 4 && !ev.faults[1].forced && strcmp(ev.faults[1].unit_name, "BAR1") == 0);
    CHECK(ev.faults[2].unit == 0x15 && !ev.faults[2].forced && ev.faults[2].instance == 0x5678000);
  }
  CHECK(ev.bars.size() == 1 && ev.bars[0] == 1);
  CHECK(bar0.wrote_exactly({{reg::kFifoFaultPending, 1u << 0},
                            {reg::kFifoFaultPending, 1u << 4},
                            {reg::kFifoFaultPending, 1u << 0x15},
                            {reg::kFifoIntr, kPfifoMmuFault}}));
  CHECK_EQ(bar0.peek(reg::kFifoFaultPending), 0u);
}

void test_pbdma() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  const NvMaxwellFifoInfo fifo = fifo_info();
  const uint32_t b1 = reg::kPbdmaBase + reg::kPbdmaStride * 1;
  {
    // DEVICE: slots 0 (subchannel 6) and 2 (subchannel 7) are software methods, slot 1 (subchannel 2) and 3 (0) are not touched.
    nvmaxtest::Bar0 bar0;
    define_status(bar0);
    Events ev;
    bar0.poke(reg::kFifoIntr, kPfifoPbdma);
    bar0.poke(reg::kFifoPbdmaPending, 1u << 1);
    bar0.poke(b1 + reg::kPbdmaIntr0, kPbdmaIntrDevice);
    bar0.poke(b1 + reg::kPbdmaIntr0Enable, 0xfffffeff);
    bar0.poke(b1 + reg::kPbdmaChannel, 0x7005);
    bar0.poke(b1 + 0xc0, 0x80460100);   // subchannel 6, method 0x100
    bar0.poke(b1 + 0xc4, 0x11);
    bar0.poke(b1 + 0xc8, 0x80420200);   // subchannel 2
    bar0.poke(b1 + 0xd0, 0x80470104);   // subchannel 7, method 0x104
    bar0.poke(b1 + 0xd4, 0x22);
    NvMaxwellFifoReport r;
    nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
    CHECK_EQ(r.software_methods, 2u);
    CHECK(ev.log.size() == 2 && ev.log[0] == "sw 1 5 6 256 17" && ev.log[1] == "sw 1 5 7 260 34");
    CHECK(bar0.wrote_exactly({{b1 + 0xc0, kPbdmaMethodNop},
                              {b1 + 0xd0, kPbdmaMethodNop},
                              {b1 + reg::kPbdmaIntr0, kPbdmaIntrDevice},
                              {reg::kFifoPbdmaPending, 1u << 1},
                              {reg::kFifoIntr, kPfifoPbdma}}));
    CHECK_EQ(r.fatal_pbdmas, 0u);
  }
  {
    // A software method nobody takes is reported as an error.
    nvmaxtest::Bar0 bar0;
    define_status(bar0);
    Events ev;
    ev.handle_sw = false;
    bar0.poke(reg::kFifoIntr, kPfifoPbdma);
    bar0.poke(reg::kFifoPbdmaPending, 1u << 1);
    bar0.poke(b1 + reg::kPbdmaIntr0, kPbdmaIntrDevice);
    bar0.poke(b1 + reg::kPbdmaIntr0Enable, 0xffffffff);
    bar0.poke(b1 + 0xc0, 0x80450010);
    NvMaxwellFifoReport r;
    nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
    CHECK(ev.log.size() == 2 && ev.log[1] == "err 1 0 8388608 0");
  }
  {
    // PBENTRY with an HCE error: fatal, METHOD0 NOP, PB_HEADER reset, both statuses written back, then the PBDMA bit.
    nvmaxtest::Bar0 bar0;
    define_status(bar0);
    Events ev;
    bar0.poke(reg::kFifoIntr, kPfifoPbdma);
    bar0.poke(reg::kFifoPbdmaPending, 1u << 1);
    bar0.poke(b1 + reg::kPbdmaIntr0, kPbdmaIntrPbentry | 0x100);   // 0x100 (LBREQ) is disabled by the init's enable 0xfffffeff
    bar0.poke(b1 + reg::kPbdmaIntr0Enable, 0xfffffeff);
    bar0.poke(b1 + reg::kPbdmaIntr1, 0x8);
    bar0.poke(b1 + reg::kPbdmaIntr1Enable, 0xffffffff);
    bar0.poke(b1 + reg::kPbdmaChannel, 9);
    NvMaxwellFifoReport r;
    nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
    CHECK(ev.log.size() == 1 && ev.log[0] == "err 1 9 262144 8 fatal");
    CHECK_EQ(r.fatal_pbdmas, 1u << 1);
    CHECK(bar0.wrote_exactly({{b1 + reg::kPbdmaMethod0, kPbdmaMethodNop},
                              {b1 + reg::kPbdmaPbHeader, kPbdmaPbHeaderReset},
                              {b1 + reg::kPbdmaIntr0, kPbdmaIntrPbentry},
                              {b1 + reg::kPbdmaIntr1, 0x8},
                              {reg::kFifoPbdmaPending, 1u << 1},
                              {reg::kFifoIntr, kPfifoPbdma}}));
    CHECK_EQ(bar0.read_count(b1 + reg::kPbdmaHceInfo0), 1u);
    CHECK_EQ(bar0.peek(b1 + reg::kPbdmaIntr0), 0x100u);   // the disabled cause stays
  }
  {
    // A PBDMA bit outside the mask is only acknowledged.
    nvmaxtest::Bar0 bar0;
    define_status(bar0);
    Events ev;
    bar0.poke(reg::kFifoIntr, kPfifoPbdma);
    bar0.poke(reg::kFifoPbdmaPending, 1u << 3);
    NvMaxwellFifoReport r;
    nvmaxwell_fifo_intr(chip, fifo, bar0, ev, &r);
    CHECK(bar0.wrote_exactly({{reg::kFifoPbdmaPending, 1u << 3}, {reg::kFifoIntr, kPfifoPbdma}}));
  }
}

struct Hooks final : INvMaxwellRecoveryHooks {
  std::vector<uint32_t> reset;
  bool ok = true;
  bool reset_engine(const NvMaxwellEngine& e) override {
    reset.push_back(e.engine_id);
    return ok;
  }
};

struct Rig {
  NvMaxwellChip chip = nvmaxtest::chip(0x134);
  NvMaxwellFifoInfo fifo = fifo_info();
  drivertest::DmaArena arena{1u << 20};
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  NvMaxwellScheduler sched{arena, chip, fifo};
  std::vector<uint8_t> lists[2] = {std::vector<uint8_t>(0x1000), std::vector<uint8_t>(0x1000)};
  std::vector<uint8_t> inst[3] = {std::vector<uint8_t>(0x1000), std::vector<uint8_t>(0x1000), std::vector<uint8_t>(0x1000)};
  std::vector<uint8_t> userd[3] = {std::vector<uint8_t>(0x200), std::vector<uint8_t>(0x200), std::vector<uint8_t>(0x200)};
  Rig() {
    for (uint32_t id = 0; id < 16; ++id) bar0.define(reg::kFifoChannelControl + 8 * id).self_clearing(0xc00);
    NvMaxwellRunlistBuffer a, b;
    a.view = ByteView(lists[0].data(), lists[0].size());
    a.address = 0x800000;
    b.view = ByteView(lists[1].data(), lists[1].size());
    b.address = 0x801000;
    CHECK(sched.add_runlist(0, a, b) == NvMaxwellStatus::Ok);
    CHECK(sched.create_tsg(0, 7, {}) == NvMaxwellStatus::Ok);
    for (uint32_t i = 0; i < 3; ++i) {
      NvMaxwellChannelDesc d;
      d.id = 1 + i;
      d.runlist = 0;
      d.root.address = 0x100000;
      d.root.big_page_64k = true;
      d.root.limit = (uint64_t{1} << 49) - 1;
      d.memory.instance = ByteView(inst[i].data(), inst[i].size());
      d.memory.instance_address = 0x10000 + 0x1000 * i;
      d.memory.userd = ByteView(userd[i].data(), userd[i].size());
      d.memory.userd_address = 0x20000 + 0x200 * i;
      d.memory.gpfifo_address = 0x40000;
      d.memory.gpfifo_entries = 64;
      // Channels 1 and 2 in TSG 7, channel 3 in a TSG of its own.
      if (i == 2) CHECK(sched.create_tsg(0, 8, {}) == NvMaxwellStatus::Ok);
      CHECK(sched.open_channel(bar0, time, d, i < 2 ? 7u : 8u, 0) == NvMaxwellStatus::Ok);
    }
  }
};

void test_recovery() {
  {
    Rig rig;
    Hooks hooks;
    // GR holds TSG 7 (prev id 7, prev is TSG); CE is idle.
    rig.bar0.poke(reg::kFifoEngineStatus + 0, 0x80001007);
    const size_t mark = rig.bar0.writes().size();
    NvMaxwellRecoveryReport rep;
    CHECK(nvmaxwell_fifo_recover(rig.chip, rig.fifo, rig.sched, rig.bar0, rig.time, hooks, 2, &rep) == NvMaxwellStatus::Ok);
    CHECK(rep.tsg && rep.group == 7 && rep.channels == 2 && rep.runlist == 0);
    CHECK(!rep.preempt_timed_out && !rep.pbdmas_timed_out);
    CHECK(hooks.reset.size() == 1 && hooks.reset[0] == 0);
    CHECK_EQ(rep.engines_reset, 1u);
    CHECK(rig.bar0.wrote_exactly({{reg::kFifoRunlistBlock, 0x1},
                                  {0x800004 + 8, 0x800},
                                  {0x800004 + 16, 0x800},
                                  {reg::kFifoPreempt, 0x01000007},
                                  {reg::kFifoRunlistBase, 0x00000801u},
                                  {reg::kFifoRunlistSubmit, 2},
                                  {reg::kFifoRunlistFaultClear, 0x1},
                                  {reg::kFifoRunlistBlock, 0x0}},
                                 mark));
    CHECK_EQ(rig.bar0.read_count(reg::kFifoPbdmaStatus + 0), 1u);   // PBDMAs 0 and 1 serve runlist 0
    CHECK_EQ(rig.bar0.read_count(reg::kFifoPbdmaStatus + 4), 1u);
    CHECK_EQ(rig.bar0.read_count(reg::kFifoPbdmaStatus + 8), 0u);
    CHECK_EQ(rig.sched.runlist_entries(0), 2u);   // TSG 8 with channel 3 is left
    const Optional<NvMaxwellChannelRecord> dead = rig.sched.find_channel(1);
    CHECK(dead.has_value() && dead.value().dead);
    CHECK(rig.sched.close_channel(rig.bar0, rig.time, 1) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_fifo_recover(rig.chip, rig.fifo, rig.sched, rig.bar0, rig.time, hooks, 99, &rep) == NvMaxwellStatus::BadArgument);
  }
  {
    // The preempt and a PBDMA hang; the engine is faulted and its reset fails: every step still runs.
    Rig rig;
    Hooks hooks;
    hooks.ok = false;
    rig.bar0.poke(reg::kFifoEngineStatus + 0, 0x40000000);   // faulted, holding nothing
    rig.bar0.poke(reg::kFifoPreempt, 1u << 20);
    rig.bar0.define(reg::kFifoPreempt).read_only();
    rig.bar0.poke(reg::kFifoPbdmaStatus + 4, 0x2000);
    FakeDriverTime t;
    NvMaxwellRecoveryReport rep;
    CHECK(nvmaxwell_fifo_recover(rig.chip, rig.fifo, rig.sched, rig.bar0, t, hooks, 3, &rep) == NvMaxwellStatus::ResetFailed);
    CHECK(rep.preempt_timed_out && rep.pbdmas_timed_out);
    CHECK_EQ(rep.faulted_engines, 1u);
    CHECK_EQ(rep.engines_reset_failed, 1u);
    CHECK(t.total_delay_us() >= 4'000'000);
    CHECK_EQ(rig.bar0.writes_to(reg::kFifoRunlistFaultClear).size(), 1u);
    CHECK_EQ(rig.bar0.writes_to(reg::kFifoRunlistBlock).back(), 0u);
    CHECK_EQ(rig.sched.runlist_entries(0), 3u);   // TSG 7 with its two channels remains
  }
}

void test_ctxsw_timeout() {
  const NvMaxwellFifoInfo fifo = fifo_info();
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kFifoIntrEnable, 0x7fffffff);
  bar0.poke(reg::kFifoEngineStatus + 0, 0x80008000);   // GR busy in a context switch
  bar0.poke(reg::kFifoEngineStatus + 8, 0x80000000);   // CE busy, no switch
  uint32_t forced = 0;
  CHECK(nvmaxwell_ctxsw_timeout_begin(fifo, bar0, &forced) == NvMaxwellStatus::Ok);
  CHECK_EQ(forced, 1u);
  CHECK(bar0.wrote_exactly({{reg::kFifoRunlistBlock, 1},
                            {reg::kFifoIntrEnable, 0x7ffffeff},
                            {reg::kFifoIntr, kPfifoSchedError},
                            {reg::kFifoEngineFault, 0x100},
                            {reg::kFifoRunlistBlock, 0}}));
  const size_t mark = bar0.writes().size();
  CHECK(nvmaxwell_ctxsw_timeout_end(fifo, bar0, 0) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kFifoEngineFault, 0}, {reg::kFifoIntrEnable, 0x7fffffff}}, mark));
  CHECK(nvmaxwell_ctxsw_timeout_end(fifo, bar0, 2) == NvMaxwellStatus::BadArgument);
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_ctxsw_timeout_begin(fifo, dead, &forced) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(forced, 0u);
}

}  // namespace

int main() {
  test_decode();
  test_simple_causes();
  test_mmu_faults();
  test_pbdma();
  test_recovery();
  test_ctxsw_timeout();
  return nvmaxtest::report("NvMaxwellFifoIntrTest");
}
