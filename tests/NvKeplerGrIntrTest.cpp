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

// The PGRAPH interrupt (docs/Hardware/Nvidia/NVE0Kepler.md 14.4, 10.9) against a BAR0 model whose INTR, TRAP and GPC status
// registers are write-one-to-clear: the trapped method, the software method SET_SHADER_EXCEPTIONS, ILLEGAL_MTHD/CLASS, DATA_ERROR,
// FECS for each firmware, every trap unit down to the SM, bits nobody knows, the event limit, and a device that is gone.
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrIntr.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;

namespace {

NvKeplerGrTopology small() {
  NvKeplerGrTopology t;
  t.gpcs = 2;
  t.rops = 2;
  t.tpcs[0] = 2;
  t.tpcs[1] = 2;
  t.tpc_max = 2;
  t.tpc_total = 4;
  return t;
}

void w1c(RegisterModel& bar0, uint64_t offset, uint64_t value) { bar0.define(offset).reset_value(value).write_one_to_clear(); }

void idle_and_dead() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  NvKeplerGrIntr r;
  CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::Ok && r.status == 0 && r.count == 0);
  CHECK(bar0.writes().empty());
  CHECK(nvk_gr_intr(bar0, small(), true, nullptr) == NvKeplerStatus::BadArgument);
  bar0.set_dead(true);
  CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::DeviceLost);
  CHECK(bar0.writes().empty());
}

void software_method() {
  for (const uint32_t klass : {0xa097u, 0xa1c0u}) {
    for (const uint32_t data : {1u, 0u}) {
      RegisterModel bar0("bar0", nvktest::kBar0Bytes);
      w1c(bar0, 0x400100, kGrIntrNotify | kGrIntrIllegalMthd);
      bar0.poke(0x400704, (1u << 16) | 0x1528);
      bar0.poke(0x400708, data);
      bar0.poke(0x404204, klass);
      bar0.poke(0x409b00, 0xf0012345);
      NvKeplerGrIntr r;
      CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::Ok);
      CHECK(r.subchannel == 1 && r.method == 0x1528 && r.data == data && r.class_id == klass && r.instance == 0x00012345);
      CHECK(r.software_method && r.count == 0);
      const uint32_t v = data ? 0xffffffffu : 0;
      CHECK(bar0.wrote_exactly({{0x400100, kGrIntrNotify}, {0x419e44, v}, {0x419e4c, v}, {0x400100, kGrIntrIllegalMthd}, {0x400500, 0x00010001}}));
      CHECK(bar0.peek(0x400100) == 0);
    }
  }
  // Not the method, or not a 3D/compute class: no write, reported.
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  CHECK(!nvk_gr_software_method(bar0, 0xa097, 0x1524, 1));
  CHECK(!nvk_gr_software_method(bar0, 0x902d, 0x1528, 1));
  CHECK(bar0.writes().empty());
}

void illegal_and_data_error() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  w1c(bar0, 0x400100, kGrIntrIllegalMthd | kGrIntrIllegalClass | kGrIntrDataError | 0x00000400);
  bar0.poke(0x400704, (5u << 16) | 0x0f00);   // subchannel 5: no class register
  bar0.poke(0x400708, 0x77);
  bar0.poke(0x400110, 0x0b);
  NvKeplerGrIntr r;
  CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::Ok);
  CHECK(r.subchannel == 5 && r.class_id == 0 && bar0.read_count(0x404214) == 0);
  CHECK(r.count == 4 && !r.software_method);
  CHECK(r.events[0].kind == NvKeplerGrEventKind::IllegalMethod && r.events[0].status == 0x0f00 && r.events[0].detail[1] == 0x77);
  CHECK(r.events[1].kind == NvKeplerGrEventKind::IllegalClass);
  CHECK(r.events[2].kind == NvKeplerGrEventKind::DataError && r.events[2].status == 0x0b);
  CHECK(r.events[3].kind == NvKeplerGrEventKind::Unknown && r.events[3].status == 0x400);
  CHECK(bar0.peek(0x400100) == 0);   // everything acknowledged, the unknown bit too
  CHECK(bar0.writes().back().offset == 0x400500);
  CHECK(nvk_gr_data_error_name(0x0b) != nullptr && nvk_gr_data_error_name(0x01) == nullptr);
  CHECK(nvk_gr_data_error_name(0x48) != nullptr);
}

void fecs() {
  {
    // nouveau's firmware: a bad firmware method (code 3) and the watchdog bit.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    w1c(bar0, 0x400100, kGrIntrFecs);
    bar0.poke(0x409c18, 0x00080001);
    bar0.poke(0x409814, 3);
    bar0.poke(0x409808, 0xa097);
    bar0.poke(0x40980c, 0x10abc);
    bar0.poke(0x409810, 0x99);
    NvKeplerGrIntr r;
    CHECK(nvk_gr_intr(bar0, small(), false, &r) == NvKeplerStatus::Ok);
    CHECK(r.count == 1 && r.events[0].kind == NvKeplerGrEventKind::Fecs && r.events[0].status == 0x00080001);
    CHECK(r.events[0].detail[0] == 3 && r.events[0].detail[1] == 0xa097 && r.events[0].detail[2] == 0x10abc && r.fecs_method_data == 0x99);
    CHECK(r.fecs_watchdog);
    CHECK(bar0.wrote_exactly({{0x409c20, 0x00080001}, {0x400100, kGrIntrFecs}, {0x400500, 0x00010001}}));
  }
  {
    // NVIDIA's firmware: no mailbox decode, everything reported and acknowledged.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    w1c(bar0, 0x400100, kGrIntrFecs);
    bar0.poke(0x409c18, 0x00080001);
    NvKeplerGrIntr r;
    CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::Ok);
    CHECK(r.count == 1 && r.events[0].detail[0] == 0 && !r.fecs_watchdog && bar0.read_count(0x409814) == 0);
    CHECK(bar0.peek(0x409c20) == 0x00080001);
  }
}

void traps() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  w1c(bar0, 0x400100, kGrIntrTrap);
  w1c(bar0, 0x400108, kGrTrapDispatch | kGrTrapMacro | kGrTrapSked | kGrTrapGpc | kGrTrapRop | 0x4);
  bar0.poke(0x404000, 0xc0000123);
  bar0.poke(0x404490, 0x5);
  bar0.poke(0x404494, 0x40);
  bar0.poke(0x40449c, 0x1234);
  bar0.poke(0x407020, 0x40000007);
  w1c(bar0, 0x400118, 0x2);   // GPC 1
  w1c(bar0, 0x508000 + 0x2c90, 0x1 | 0x4 | (1u << 17) | 0x100);
  bar0.poke(0x508420, 0xc0000042);
  bar0.poke(0x508434, 0xa);
  bar0.poke(0x508438, 0xb);
  bar0.poke(0x50843c, 0xc);
  bar0.poke(0x509028, 0x8);
  bar0.poke(0x50c800 + 0x508, 0x3);   // TPC 1 of GPC 1: TEX and SM
  bar0.poke(0x50c800 + 0x224, 0x11);
  bar0.poke(0x50c800 + 0x648, 0x10005);
  bar0.poke(0x50c800 + 0x650, 0x4);
  bar0.poke(0x410070, 0x1);
  bar0.poke(0x410544, 0x2);
  NvKeplerGrIntr r;
  CHECK(nvk_gr_intr(bar0, small(), true, &r) == NvKeplerStatus::Ok);
  CHECK(!r.truncated);
  // Front end.
  CHECK(r.events[0].kind == NvKeplerGrEventKind::FrontEndTrap && r.events[0].unit == 0 && r.events[0].status == 0x123);
  CHECK(r.events[1].unit == 7 && r.events[1].status == 0x5 && r.events[1].detail[0] == 0x40 && r.events[1].detail[1] == 0x1234);
  CHECK(r.events[2].unit == 8 && r.events[2].status == 0x7);
  CHECK(bar0.wrote_in_order({{0x404000, 0xc0000000}, {0x400108, 0x1}, {0x404490, 0xc0000000}, {0x400108, 0x80}, {0x407020, 0x40000000},
                             {0x400108, 0x100}}));
  // GPC 1: its ROP with the details, unit 2 (0x1028), TPC 1 (TEX, SM), and the unknown bit 8.
  CHECK(r.events[3].kind == NvKeplerGrEventKind::GpcTrap && r.events[3].gpc == 1 && r.events[3].unit == 0 && r.events[3].status == 0x42);
  CHECK(r.events[3].detail[0] == 0xa && r.events[3].detail[2] == 0xc);
  CHECK(r.events[4].kind == NvKeplerGrEventKind::GpcTrap && r.events[4].unit == 2 && r.events[4].status == 0x8);
  CHECK(r.events[5].kind == NvKeplerGrEventKind::TpcTrap && r.events[5].tpc == 1 && r.events[5].unit == 0 && r.events[5].status == 0x11);
  CHECK(r.events[6].kind == NvKeplerGrEventKind::SmTrap && r.events[6].status == 5 && r.events[6].detail[0] == 0x4);
  CHECK(nvk_sm_warp_error_name(r.events[6].status) != nullptr && nvk_sm_global_error_name(r.events[6].detail[0]) != nullptr);
  CHECK(r.events[7].kind == NvKeplerGrEventKind::Unknown && r.events[7].unit == 2 && r.events[7].status == 0x100);
  CHECK(bar0.wrote_in_order({{0x508420, 0xc0000000}, {0x50ac90, 0x1}, {0x509028, 0xc0000000}, {0x50ac90, 0x4}, {0x50ca24, 0xc0000000},
                             {0x50ce48, 0}, {0x50ce50, 0x4}, {0x50ac90, 1u << 17}, {0x50ac90, 0x100}, {0x400118, 0x2}, {0x400108, kGrTrapGpc}}));
  CHECK(bar0.peek(0x50ac90) == 0 && bar0.peek(0x400118) == 0);
  // ROPs: both read and cleared.
  CHECK(r.events[8].kind == NvKeplerGrEventKind::RopTrap && r.events[8].unit == 0 && r.events[8].status == 1);
  CHECK(r.events[9].unit == 1 && r.events[9].detail[0] == 2);
  CHECK(bar0.wrote_in_order({{0x410070, 0xc0000000}, {0x410144, 0xc0000000}, {0x410470, 0xc0000000}, {0x410544, 0xc0000000},
                             {0x400108, kGrTrapRop}}));
  // The unknown trap bit, then TRAP acknowledged.
  CHECK(r.events[10].kind == NvKeplerGrEventKind::Unknown && r.events[10].unit == 1 && r.events[10].status == 0x4 && r.count == 11);
  CHECK(bar0.peek(0x400108) == 0 && bar0.peek(0x400100) == 0);
  CHECK(bar0.writes().back().offset == 0x400500);
  CHECK(nvk_gr_trap_name(kGrTrapSked) != nullptr && nvk_gr_trap_name(0x4) == nullptr);
}

void truncated() {
  // Every unit of 4 GPCs with 2 TPCs reports: more events than the record holds. The rest is still acknowledged.
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  NvKeplerGrTopology t = small();
  t.gpcs = 4;
  t.tpcs[2] = t.tpcs[3] = 2;
  w1c(bar0, 0x400100, kGrIntrTrap);
  w1c(bar0, 0x400108, kGrTrapGpc);
  w1c(bar0, 0x400118, 0xf);
  for (uint32_t g = 0; g < 4; ++g) {
    w1c(bar0, 0x500000 + g * 0x8000 + 0x2c90, 0x0003000f);
    for (uint32_t tpc = 0; tpc < 2; ++tpc) bar0.poke(0x504000 + g * 0x8000 + tpc * 0x800 + 0x508, 0x1f);
  }
  NvKeplerGrIntr r;
  CHECK(nvk_gr_intr(bar0, t, true, &r) == NvKeplerStatus::Ok);
  CHECK(r.truncated && r.count == kNvKeplerMaxGrEvents);
  for (uint32_t g = 0; g < 4; ++g) CHECK(bar0.peek(0x500000 + g * 0x8000 + 0x2c90) == 0);
  CHECK(bar0.peek(0x400118) == 0 && bar0.peek(0x400108) == 0 && bar0.peek(0x400100) == 0);
}

}  // namespace

int main() {
  idle_and_dead();
  software_method();
  illegal_and_data_error();
  fecs();
  traps();
  truncated();
  return nvktest::report("NvKeplerGrIntrTest");
}
