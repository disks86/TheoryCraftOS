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

// Kepler PFIFO (docs/Hardware/Nvidia/NVE0Kepler.md 5.4, 7.8, 14.3): the bring-up through MemoryAndFifo on GK104 and GK208 (the PBDMA
// TIMEOUT write), its refusals, every bit of the PFIFO interrupt with its handling, the MMU fault units with the BAR and IFB steps and
// the names of 14.3's tables, the PBDMA walk (software method, fatal mask, METHOD0 reset, INTR_1, the 0x0025a0 acknowledgement), and
// ENGINE_STATUS with its owner rule.
#include <string>
#include <vector>
#include "FakeNvKeplerPtop.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;
namespace nv_memfifo = hardware::nv_memfifo;

namespace {

// A board whose 0x000204 keeps the bits of `pbdmas` only (the probe of 7.6) and whose PTOP is kepler_board().
void board(RegisterModel& bar0, uint32_t pbdmas) {
  bar0.define(0x000204).read_only(~uint64_t{pbdmas});
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  bar0.poke(0x002390, 0x1);
  bar0.poke(0x002394, 0x6);
  bar0.poke(0x002398, 0x8);
}

void memfifo_chip() {
  for (uint16_t chipset : {0xe4, 0xe7, 0xe6, 0xf0, 0xf1, 0x106, 0x108}) {
    nv_memfifo::NvMemFifoChip m;
    CHECK(nvk_memfifo_chip(nvktest::chip(chipset), &m) == NvKeplerStatus::Ok);
    CHECK(m.channels == nvktest::chip(chipset).channels);
  }
  NvKeplerChip changed = nvktest::chip(0xe4);
  changed.channels = 1024;
  nv_memfifo::NvMemFifoChip m;
  CHECK(nvk_memfifo_chip(changed, &m) == NvKeplerStatus::BadState);
  CHECK(nvk_memfifo_chip(NvKeplerChip{}, &m) == NvKeplerStatus::UnknownChip);
  CHECK(nvk_memfifo_chip(changed, nullptr) == NvKeplerStatus::BadArgument);
  CHECK(nvk_userd_bytes(nvktest::chip(0xe4)) == 2u << 20 && nvk_userd_bytes(nvktest::chip(0x108)) == 512u << 10);
}

void init() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, 0x7);
    NvKeplerFifoState fifo;
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0x108), 0x00200000, &fifo) == NvKeplerStatus::Ok);
    CHECK(fifo.pbdmas.mask == 0x7 && fifo.pbdmas.count == 3);
    CHECK(fifo.pbdmas.runlists[1] == 0x6 && fifo.pbdmas.runlists[2] == 0x8);
    CHECK(fifo.engines[NvKeplerEngineKind::Ce1].present && fifo.engines[NvKeplerEngineKind::Ce1].fault_id == 0x16);
    // 7.8: PBDMA mask, interrupt enables of every PBDMA with GK208's TIMEOUT, runlist interrupts, USERD, then PFIFO's own interrupts.
    CHECK(bar0.wrote_in_order({{0x000204, 0xffffffff}, {0x000204, 0x7}, {0x040108, 0xffffffff}, {0x04010c, 0xfffffeff},
                               {0x040148, 0xffffffff}, {0x04014c, 0xffffffff}, {0x04012c, 0x000f4240}, {0x044108, 0xffffffff},
                               {0x04412c, 0x000f4240}, {0x002254, 0x10000200}, {0x002100, 0xffffffff}, {0x002140, 0x7fffffff}}));
    CHECK(bar0.writes_to(0x04612c).size() == 0);   // PBDMA 3 does not exist
    CHECK(bar0.writes_to(0x002a04).size() == 1 && (bar0.peek(0x002a04) & 0xbfffffff) == 0xbfffffff);
    CHECK(bar0.writes_to(0x04013c).size() == 1);   // INTR_STALL bits 0x10000100 cleared
    CHECK(bar0.violations().empty());
  }
  {
    // GK104 writes no PBDMA TIMEOUT.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, 0x7);
    NvKeplerFifoState fifo;
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), 0, &fifo) == NvKeplerStatus::Ok);
    CHECK(bar0.writes_to(0x04012c).empty() && bar0.writes_to(0x04212c).empty());
    CHECK(bar0.writes_to(0x002254).back() == 0x10000000);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, 0x7);
    NvKeplerFifoState fifo;
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), 0x1800, &fifo) == NvKeplerStatus::BadArgument);   // not 4 KiB aligned
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), uint64_t{1} << 40, &fifo) == NvKeplerStatus::BadArgument);
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), 0, nullptr) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, 0);   // the probe reads nothing back
    NvKeplerFifoState fifo;
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), 0, &fifo) == NvKeplerStatus::DeviceLost);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, 0x7);
    std::vector<nvktest::PtopRecord> no_gr = nvktest::kepler_board();
    no_gr.erase(no_gr.begin());
    nvktest::write_ptop(bar0, no_gr);
    NvKeplerFifoState fifo;
    CHECK(nvk_fifo_init(bar0, nvktest::chip(0xe4), 0, &fifo) == NvKeplerStatus::BadState);
  }
}

struct Events final : INvKeplerFifoEvents {
  std::vector<std::string> log;
  std::vector<nv_memfifo::NvMemFifoMmuFault> faults;
  bool take_software = true;
  void mmu_fault(const nv_memfifo::NvMemFifoMmuFault& fault) override {
    faults.push_back(fault);
    log.push_back("fault " + std::to_string(fault.engine));
  }
  void rebind_bar(uint32_t bar) override { log.push_back("rebind " + std::to_string(bar)); }
  bool software_method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override {
    log.push_back("sw " + std::to_string(channel) + " " + std::to_string(subchannel) + " " + std::to_string(method) + " " +
                  std::to_string(data));
    return take_software;
  }
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override {
    log.push_back("pbdma " + std::to_string(pbdma) + " " + std::to_string(channel) + " " + std::to_string(intr0) + " " +
                  std::to_string(intr1) + (fatal ? " fatal" : ""));
  }
  void ctxsw_timeout() override { log.push_back("ctxsw"); }
  void runlist_event(uint32_t runlists) override { log.push_back("runlist " + std::to_string(runlists)); }
  void non_stall() override { log.push_back("nonstall"); }
};

NvKeplerFifoState fifo_of(uint16_t chipset) {
  NvKeplerFifoState fifo;
  if (nvk_memfifo_chip(nvktest::chip(chipset), &fifo.memfifo) != NvKeplerStatus::Ok) ++nvktest::g_failed;
  fifo.pbdmas.mask = 0x7;
  fifo.pbdmas.count = 3;
  return fifo;
}

RegisterModel& w1c(RegisterModel& bar0) {
  bar0.define(0x002100).write_one_to_clear();
  bar0.define(0x00259c).write_one_to_clear();
  bar0.define(0x0025a0).write_one_to_clear();
  bar0.define(0x002a00).write_one_to_clear();
  return bar0;
}

void intr_bits() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  w1c(bar0);
  const NvKeplerFifoState fifo = fifo_of(0xe4);
  bar0.poke(0x002100, kNvKeplerFifoBindError | kNvKeplerFifoPioError | kNvKeplerFifoSchedError | kNvKeplerFifoChswError |
                          kNvKeplerFifoFbFlushTimeout | kNvKeplerFifoLbError | kNvKeplerFifoDroppedMmuFault | kNvKeplerFifoRunlist |
                          kNvKeplerFifoNonStall | 0x4u | 0x00020000u);
  bar0.poke(0x002140, 0xfffdffffu);   // bit 17 pending but not enabled: left alone
  bar0.poke(0x00252c, 0x105);
  bar0.poke(0x00254c, 0x0a);
  bar0.poke(0x00256c, 0x1234);
  bar0.poke(0x00259c, 0x00200000);
  bar0.poke(0x002a00, 0x3);
  Events events;
  NvKeplerFifoIntr r;
  CHECK(nvk_fifo_intr(bar0, fifo, events, &r) == NvKeplerStatus::Ok);
  CHECK(r.bind_code == 0x05 && std::string(nvk_fifo_bind_error_name(r.bind_code)) == "INVALID_RUNLIST");
  CHECK(r.sched_code == 0x0a && r.ctxsw_timeout && r.pio_error && r.fb_flush_timeout && r.lb_error && r.non_stall);
  CHECK(r.chsw_status == 0x1234 && bar0.writes_to(0x00256c).back() == 0x1234);
  CHECK(r.dropped_units == 0x00200000);
  CHECK(r.runlists == 0x3 && bar0.peek(0x002a00) == 0);
  CHECK((events.log == std::vector<std::string>{"ctxsw", "runlist 3", "nonstall"}));
  CHECK(r.masked == 0x4 && bar0.peek(0x002140) == (0xfffdffffu & ~0x4u));
  CHECK(r.handled == (r.status & kNvKeplerFifoNamed));
  CHECK(bar0.peek(0x002100) == 0x00020000u);   // everything but the disabled bit acknowledged
  CHECK(std::string(nvk_fifo_intr_name(27)) == "DROPPED_MMU_FAULT" && nvk_fifo_intr_name(2) == nullptr);
  CHECK(nvk_fifo_bind_error_name(4) == nullptr && std::string(nvk_fifo_bind_error_name(0xb)) == "UNBIND_WHILE_PARKED");
  // A SCHED_ERROR that is not CTXSW_TIMEOUT only reports its code.
  bar0.poke(0x002100, kNvKeplerFifoSchedError);
  bar0.poke(0x00254c, 0x03);
  Events quiet;
  CHECK(nvk_fifo_intr(bar0, fifo, quiet, &r) == NvKeplerStatus::Ok && !r.ctxsw_timeout && quiet.log.empty());
  CHECK(bar0.violations().empty());
}

void mmu_faults() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  w1c(bar0);
  const NvKeplerFifoState fifo = fifo_of(0xe4);
  bar0.poke(0x002100, kNvKeplerFifoMmuFault);
  bar0.poke(0x002140, 0x7fffffff);
  bar0.poke(0x00259c, (1u << 3) | (1u << 4) | (1u << 0x15));
  bar0.poke(0x001718, 0x00abcdef);
  // Unit 0x15 (CE0): instance 0x12345 << 12, VA 0x1_2345_6000, a write by hub client CE0 (0x01), reason PTE (2).
  bar0.poke(0x002800 + 0x15 * 16, 0x12345);
  bar0.poke(0x002804 + 0x15 * 16, 0x23456000);
  bar0.poke(0x002808 + 0x15 * 16, 0x1);
  bar0.poke(0x00280c + 0x15 * 16, (1u << 7) | (1u << 6) | (0x01u << 8) | 0x2);
  // Unit 4 (BAR1): GPC client 0x0e (GPCCS) of GPC 1, reason UNBOUND_INST_BLOCK (4).
  bar0.poke(0x00280c + 4 * 16, (1u << 24) | (0x0eu << 8) | 0x4);
  Events events;
  NvKeplerFifoIntr r;
  CHECK(nvk_fifo_intr(bar0, fifo, events, &r) == NvKeplerStatus::Ok);
  CHECK(r.fault_units == ((1u << 3) | (1u << 4) | (1u << 0x15)));
  CHECK((events.log == std::vector<std::string>{"fault 3", "rebind 1", "fault 4", "fault 21"}));
  CHECK(bar0.writes_to(0x001718).size() == 1 && bar0.writes_to(0x001718).back() == 0x00abcdef);
  CHECK(bar0.peek(0x00259c) == 0 && bar0.peek(0x002100) == 0);
  CHECK(bar0.wrote_in_order({{0x00259c, 1u << 3}, {0x00259c, 1u << 4}, {0x00259c, 1u << 0x15}, {0x002100, kNvKeplerFifoMmuFault}}));
  // The names are MemoryAndFifo's tables; they must agree with 14.3's gk104 tables.
  CHECK(events.faults.size() == 3);
  if (events.faults.size() == 3) {
    const nv_memfifo::NvMemFifoMmuFault& ce = events.faults[2];
    CHECK(ce.instance == uint64_t{0x12345} << 12 && ce.address == 0x123456000ull && ce.hub && ce.write());
    CHECK(std::string(ce.engine_name) == "CE0" && std::string(ce.reason_name) == "PTE" && std::string(ce.client_name) == "CE0");
    const nv_memfifo::NvMemFifoMmuFault& bar1 = events.faults[1];
    CHECK(std::string(bar1.engine_name) == "BAR1" && std::string(bar1.reason_name) == "UNBOUND_INST_BLOCK");
    CHECK(!bar1.hub && bar1.gpc == 1 && std::string(bar1.client_name) == "GPCCS");
    CHECK(std::string(events.faults[0].engine_name) == "IFB");
  }
  // BAR2 (unit 5) asks for its re-bind.
  bar0.poke(0x002100, kNvKeplerFifoMmuFault);
  bar0.poke(0x00259c, 1u << 5);
  Events bar2;
  CHECK(nvk_fifo_intr(bar0, fifo, bar2, &r) == NvKeplerStatus::Ok);
  CHECK((bar2.log == std::vector<std::string>{"rebind 2", "fault 5"}));
  CHECK(bar0.violations().empty());
}

void pbdmas() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  w1c(bar0);
  bar0.define(0x040108).write_one_to_clear();
  bar0.define(0x044108).write_one_to_clear();
  bar0.define(0x044148).write_one_to_clear();
  const NvKeplerFifoState fifo = fifo_of(0xe4);
  bar0.poke(0x002100, kNvKeplerFifoPbdma);
  bar0.poke(0x002140, 0x7fffffff);
  bar0.poke(0x0025a0, 0x1u | 0x4u | 0x20u);   // PBDMA 0, 2, and 5 (not present)
  // PBDMA 0: a software method on subchannel 2, method 0x400, data 0x77, channel 0x12.
  bar0.poke(0x040108, kNvKeplerPbdmaDevice);
  bar0.poke(0x04010c, 0xfffffeff);
  bar0.poke(0x0400c0, (2u << 16) | 0x0400);
  bar0.poke(0x0400c4, 0x77);
  bar0.poke(0x040120, 0x12);
  bar0.poke(0x04014c, 0xffffffff);
  // PBDMA 2: GPFIFO (fatal) and MEMREQ, and an HCE ILLEGAL_MTHD, on channel 0x345.
  bar0.poke(0x044108, 0x2001);
  bar0.poke(0x04410c, 0xfffffeff);
  bar0.poke(0x044120, 0x00fff345);
  bar0.poke(0x044148, 0x8);
  bar0.poke(0x04414c, 0xffffffff);
  Events events;
  NvKeplerFifoIntr r;
  CHECK(nvk_fifo_intr(bar0, fifo, events, &r) == NvKeplerStatus::Ok);
  CHECK((events.log == std::vector<std::string>{"sw 18 2 1024 119", "pbdma 2 837 8193 8 fatal"}));
  CHECK(r.software_methods == 1 && r.fatal_pbdmas == 0x4 && r.pbdmas == 0x25);
  CHECK(bar0.wrote_in_order({{0x0400c0, 0x80600008}, {0x040108, kNvKeplerPbdmaDevice}, {0x0025a0, 0x1}, {0x0440c0, 0x80600008},
                             {0x044108, 0x2001}, {0x044148, 0x8}, {0x0025a0, 0x4}, {0x0025a0, 0x20}, {0x002100, kNvKeplerFifoPbdma}}));
  CHECK(bar0.writes_to(0x04a0c0).empty());   // PBDMA 5 has no registers: only acknowledged
  CHECK(bar0.peek(0x040108) == 0 && bar0.peek(0x044108) == 0 && bar0.peek(0x044148) == 0);
  // The same software method refused by the receiver is reported with its DEVICE bit.
  bar0.poke(0x002100, kNvKeplerFifoPbdma);
  bar0.poke(0x0025a0, 0x1);
  bar0.poke(0x0400c0, (2u << 16) | 0x0400);   // the first pass reset the method slot
  bar0.poke(0x040108, kNvKeplerPbdmaDevice);
  Events refusing;
  refusing.take_software = false;
  CHECK(nvk_fifo_intr(bar0, fifo, refusing, &r) == NvKeplerStatus::Ok);
  CHECK((refusing.log == std::vector<std::string>{"sw 18 2 1024 119", "pbdma 0 18 8388608 0"}));
  CHECK(std::string(nvk_pbdma_intr0_name(31)) == "SIGNATURE" && nvk_pbdma_intr0_name(24) == nullptr);
  CHECK(std::string(nvk_pbdma_intr1_name(4)) == "ILLEGAL_CLASS" && nvk_pbdma_intr1_name(5) == nullptr);
  CHECK(bar0.violations().empty());
}

void dead() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.set_dead(true);
  Events events;
  NvKeplerFifoIntr r;
  CHECK(nvk_fifo_intr(bar0, fifo_of(0xe4), events, &r) == NvKeplerStatus::DeviceLost);
  CHECK(bar0.writes().empty() && events.log.empty());
  CHECK(nvk_fifo_intr(bar0, fifo_of(0xe4), events, nullptr) == NvKeplerStatus::BadArgument);
  CHECK(!nvk_engine_status_read(bar0, 0).has_value());
}

void engine_status() {
  // BUSY, CTXSW, LOAD only: NEXT (TSG 0x123) owns it.
  NvKeplerEngineStatus s = nvk_engine_status_decode(0x80000000u | 0x10000000u | (0x123u << 16) | 0x8000u | 0x2000u | 0x045u, false);
  CHECK(s.busy && s.ctxsw && s.load && !s.save && s.owner == 0x123 && s.owner_is_tsg && s.next_is_tsg && s.prev_id == 0x45);
  // LOAD and SAVE: NEXT while PGRAPH loads, else PREV.
  const uint32_t both = 0x80000000u | (0x123u << 16) | 0x8000u | 0x4000u | 0x2000u | 0x1000u | 0x045u;
  CHECK(nvk_engine_status_decode(both, true).owner == 0x123 && !nvk_engine_status_decode(both, true).owner_is_tsg);
  CHECK(nvk_engine_status_decode(both, false).owner == 0x45 && nvk_engine_status_decode(both, false).owner_is_tsg);
  // SAVE only: PREV. CTXSW clear with LOAD: PREV. Faulted bit decoded.
  CHECK(nvk_engine_status_decode(0x80000000u | (0x123u << 16) | 0x8000u | 0x4000u | 0x045u, true).owner == 0x45);
  CHECK(nvk_engine_status_decode(0x80000000u | (0x123u << 16) | 0x2000u | 0x045u, true).owner == 0x45);
  CHECK(nvk_engine_status_decode(0x40000000u, false).faulted);
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.poke(0x002640 + 3 * 8, 0x80000007u);
  CHECK(nvk_engine_status_read(bar0, 3).value() == 0x80000007u);
  CHECK(!nvk_engine_status_read(bar0, 32).has_value());
  bar0.poke(0x409808, 1u << 19);
  bar0.poke(0x40981c, 0);
  CHECK(nvk_gr_ctxsw_loading(bar0, true) && !nvk_gr_ctxsw_loading(bar0, false));
  bar0.poke(0x40981c, 1u << 6);
  CHECK(nvk_gr_ctxsw_loading(bar0, false));
}

}  // namespace

int main() {
  memfifo_chip();
  init();
  intr_bits();
  mmu_faults();
  pbdmas();
  dead();
  engine_status();
  return nvktest::report("NvKeplerFifoTest");
}
