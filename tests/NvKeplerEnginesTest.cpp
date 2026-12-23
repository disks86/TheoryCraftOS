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

// The Kepler engines and the PMC dispatch (docs/Hardware/Nvidia/NVE0Kepler.md 5.1, 5.3, 7.3 step 4, 14.1): a PTOP table written word
// by word from 5.3's field layout, the engine slots and their checks against table 5.1a, the INTR_MASK values, and the dispatch with
// its exact disarm / mask / re-arm / MSI writes.
#include <string>
#include <vector>
#include "FakeNvKeplerPtop.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerEngines.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;
using nvktest::PtopRecord;

namespace {

void decode() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  std::vector<PtopRecord> records = nvktest::kepler_board();
  records.push_back({0x0c, 0, 0, 0, 0, 0, 0, 0});   // VIC: not a Kepler engine, ignored
  nvktest::write_ptop(bar0, records);
  NvKeplerEngines e;
  CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok);
  CHECK(bar0.writes().empty());
  CHECK(e.ignored == 1 && e.duplicates == 0 && !e.truncated);
  const NvKeplerEngine& gr = e[NvKeplerEngineKind::Gr];
  CHECK(gr.present && gr.mmio_base == 0x400000 && gr.interrupt == 12 && gr.reset == 12 && gr.fault_id == 0 && gr.runlist == 0);
  const NvKeplerEngine& ce2 = e[NvKeplerEngineKind::Ce2];
  CHECK(ce2.present && ce2.fault_id == 0x1b && ce2.engine_id == 3 && ce2.runlist == 2 && ce2.interrupt == 7 && ce2.reset == 21);
  CHECK(e.reset_bit(NvKeplerEngineKind::Msenc) == (1u << 18));
  CHECK(e.interrupt_bit(NvKeplerEngineKind::Msenc) == (1u << 16));
  CHECK(e.interrupt_bit(NvKeplerEngineKind::Gr) == kNvKeplerPmcPgraph);
  NvKeplerEngineKind kind = NvKeplerEngineKind::Gr;
  CHECK(e.kind_of_interrupt(1u << 15, &kind) && kind == NvKeplerEngineKind::Msvld);
  CHECK(!e.kind_of_interrupt(1u << 30, &kind));
  CHECK(e.kind_of_fault(0x14, &kind) && kind == NvKeplerEngineKind::Mspdec);
  CHECK(e.kind_of_fault(0x16, &kind) && kind == NvKeplerEngineKind::Ce1);
  CHECK(!e.kind_of_fault(0x02, &kind));
  CHECK(std::string(nvk_engine_kind_name(NvKeplerEngineKind::Msppp)) == "MSPPP");
}

void board_without_copy_engine_2() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  std::vector<PtopRecord> records = nvktest::kepler_board();
  records.erase(records.begin() + 3);   // CE2
  records.push_back({0x13, 2, 0x1b, 3, 2, 7, 21, 0});   // the instanced form fills the empty CE2 slot
  records.push_back({0x13, 0, 0x15, 1, 1, 9, 22, 0});   // CE0 is already described: ignored
  nvktest::write_ptop(bar0, records);
  NvKeplerEngines e;
  CHECK(nvk_ptop_read(bar0, nvktest::chip(0xf0), &e) == NvKeplerStatus::Ok);
  CHECK(e[NvKeplerEngineKind::Ce2].present && e[NvKeplerEngineKind::Ce2].interrupt == 7);
  CHECK(e[NvKeplerEngineKind::Ce0].interrupt == 5 && e.ignored == 1);
}

NvKeplerStatus decode_with(void (*edit)(std::vector<PtopRecord>&)) {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  std::vector<PtopRecord> records = nvktest::kepler_board();
  edit(records);
  nvktest::write_ptop(bar0, records);
  NvKeplerEngines e;
  return nvk_ptop_read(bar0, nvktest::chip(0xe4), &e);
}

void refusals() {
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r.erase(r.begin()); }) == NvKeplerStatus::BadState);       // no GR
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[0].interrupt = 13; }) == NvKeplerStatus::BadState);     // GR not bit 12
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[1].interrupt = 8; }) == NvKeplerStatus::BadState);      // CE0 on PFIFO's bit
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[1].interrupt = 30; }) == NvKeplerStatus::BadState);     // ... on PRIV's
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[2].interrupt = 5; }) == NvKeplerStatus::BadState);      // CE0 and CE1 share
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[2].reset = 8; }) == NvKeplerStatus::BadState);          // PFIFO's enable bit
  CHECK(decode_with([](std::vector<PtopRecord>& r) { r[2].reset = 13; }) == NvKeplerStatus::BadState);         // PMU's enable bit
  {
    // A second record for a filled slot is counted and dropped (its bits are never looked at).
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    std::vector<PtopRecord> records = nvktest::kepler_board();
    records.push_back(records[1]);
    nvktest::write_ptop(bar0, records);
    NvKeplerEngines e;
    CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok && e.duplicates == 1);
  }
  {
    // GR without the interrupt field is given PGRAPH's fixed bit.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    std::vector<PtopRecord> records = nvktest::kepler_board();
    records[0].interrupt = -1;
    nvktest::write_ptop(bar0, records);
    NvKeplerEngines e;
    CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok);
    CHECK(e.interrupt_bit(NvKeplerEngineKind::Gr) == kNvKeplerPmcPgraph);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.set_dead(true);
    NvKeplerEngines e;
    CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::DeviceLost);
    NvKeplerChip unknown;
    CHECK(nvk_ptop_read(bar0, unknown, &e) == NvKeplerStatus::UnknownChip);
    CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), nullptr) == NvKeplerStatus::BadArgument);
  }
  {
    // A chain that runs off the end of the 64 words: the complete records are kept, the table is marked truncated.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    for (uint32_t i = 40; i < 64; ++i) bar0.poke(0x022700 + 4 * i, 0x80000001u);   // DATA words that all chain on
    NvKeplerEngines e;
    CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok);
    CHECK(e.truncated && e[NvKeplerEngineKind::Msenc].present);
  }
}

void sources() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  NvKeplerEngines e;
  CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok);
  const uint32_t units = nvk_pmc_unit_bit(NvKeplerPmcUnit::Pfifo) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Pgraph) |
                         nvk_pmc_unit_bit(NvKeplerPmcUnit::Pfb) | nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce0) |
                         nvk_pmc_unit_bit(NvKeplerPmcUnit::Msppp) | nvk_pmc_unit_bit(NvKeplerPmcUnit::PrivRing);
  CHECK(nvk_pmc_sources(e, units) == (0x100u | 0x1000u | 0x08002000u | (1u << 5) | (1u << 1) | 0x40000000u));
  CHECK(nvk_pmc_sources(e, 0) == 0);
  NvKeplerEngines none;   // engines absent: their units have no bits
  CHECK(nvk_pmc_sources(none, nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce1)) == 0);
  CHECK(std::string(nvk_pmc_unit_name(NvKeplerPmcUnit::Ltc)) == "LTC");
}

struct Handlers final : INvKeplerPmcHandlers {
  std::vector<std::string> calls;
  uint32_t refuse = 0;   // nvk_pmc_unit_bit values that answer "no handler"
  bool handle(NvKeplerPmcUnit unit, uint32_t leaf) override {
    calls.push_back(std::string(nvk_pmc_unit_name(unit)) + "/" + std::to_string(leaf));
    return (refuse & nvk_pmc_unit_bit(unit)) == 0;
  }
};

void dispatch() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  NvKeplerEngines e;
  CHECK(nvk_ptop_read(bar0, nvktest::chip(0xe4), &e) == NvKeplerStatus::Ok);
  {
    bar0.poke(0x000100, 0x40000000u | 0x1000u | 0x100u | (1u << 5) | (1u << 3) | 0x00002000u);
    bar0.poke(0x000640, 0xffffffffu);
    bar0.poke(0x000104, 0x100u | (1u << 6));
    bar0.poke(0x000644, 0x100u);   // CE1 pending on leaf 1 but not enabled there: not dispatched
    Handlers h;
    h.refuse = nvk_pmc_unit_bit(NvKeplerPmcUnit::Ce0);
    NvKeplerPmcDispatch d;
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_pmc_dispatch(bar0, e, h, true, &d) == NvKeplerStatus::Ok);
    CHECK((h.calls == std::vector<std::string>{"PFIFO/0", "PGRAPH/0", "PFB/0", "PRIV/0", "CE0/0", "PFIFO/1"}));
    CHECK(d.pending[0] == bar0.peek(0x000100) && d.pending[1] == 0x100u);
    CHECK(d.masked[0] == ((1u << 5) | (1u << 3)) && d.masked[1] == 0);
    CHECK(d.handled_units[1] == nvk_pmc_unit_bit(NvKeplerPmcUnit::Pfifo));
    CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}, {0x000640, 0xffffffffu & ~((1u << 5) | (1u << 3))}, {0x000140, 1},
                              {0x000144, 1}, {0x088068, 0xff}},
                             from));
    CHECK(bar0.read_count(0x000140) >= 1);   // the disarm is posted by a read
  }
  {
    // Nothing pending: re-armed, no MSI write, nothing masked.
    bar0.poke(0x000100, 0);
    bar0.poke(0x000104, 0);
    Handlers h;
    NvKeplerPmcDispatch d;
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_pmc_dispatch(bar0, e, h, true, &d) == NvKeplerStatus::Ok);
    CHECK(!d.ours() && h.calls.empty());
    CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}, {0x000140, 1}, {0x000144, 1}}, from));
  }
  {
    // Legacy interrupts: no MSI re-arm.
    bar0.poke(0x000100, 0x00100000u);
    bar0.poke(0x000640, 0x00100000u);
    Handlers h;
    NvKeplerPmcDispatch d;
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_pmc_dispatch(bar0, e, h, false, &d) == NvKeplerStatus::Ok);
    CHECK((h.calls == std::vector<std::string>{"PTIMER/0"}));
    CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}, {0x000140, 1}, {0x000144, 1}}, from));
  }
  {
    bar0.set_dead(true);
    Handlers h;
    NvKeplerPmcDispatch d;
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_pmc_dispatch(bar0, e, h, true, &d) == NvKeplerStatus::DeviceLost);
    CHECK(d.device_lost && h.calls.empty());
    CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}}, from));   // left disarmed
    CHECK(nvk_pmc_dispatch(bar0, e, h, true, nullptr) == NvKeplerStatus::BadArgument);
  }
  CHECK(bar0.violations().empty());
}

}  // namespace

int main() {
  decode();
  board_without_copy_engine_2();
  refusals();
  sources();
  dispatch();
  return nvktest::report("NvKeplerEnginesTest");
}
