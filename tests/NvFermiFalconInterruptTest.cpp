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

// The copy-engine and PMU Falcon interrupts of NVC0Fermi.md sections 14.2 and 8.5 (NvFermiFalconInterrupt) against register models:
// the pending computation with enables and routing, the copy-engine error record and its channel, the PMU access fault (with and
// without the valid bit), message and debug bits, the start/stop enables, and GF117 without a PMU.
#include <string.h>
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFalconInterrupt.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

void pending() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x104008, 0x0000005f);   // status: bits 0-4, 6
  bar0.poke(0x10401c, 0x00010051);   // enabled 0, 4, 6; bit 0 routed away
  CHECK(nvf_falcon_pending(bar0, 0x104000) == 0x50);
}

void copy_engine() {
  for (uint32_t n : {0u, 1u}) {
    RegisterModel bar0("bar0", kBar0);
    const uint32_t base = 0x104000 + n * 0x1000;
    bar0.poke(base + 0x008, 0x50);
    bar0.poke(base + 0x01c, 0xff);
    bar0.poke(base + 0x040, 0x2u << 27 | 0x0c0u << 16 | 0x2);   // subchannel 2, method 0x300, INVALID_ENUM
    bar0.poke(base + 0x044, 0x1234);
    bar0.poke(base + 0x050, 0xc0012345);
    NvFermiCeReport r;
    CHECK(nvf_ce_interrupt(bar0, n, &r) == NvFermiStatus::Ok);
    CHECK(r.pending == 0x50 && r.halt && r.error && r.error_code == 2 && r.method == 0x300 && r.subchannel == 2);
    CHECK(r.data == 0x1234 && r.channel_instance == 0x12345000 && r.channel_error && r.other == 0);
    CHECK(strcmp(nvf_ce_error_name(r.error_code), "INVALID_ENUM") == 0);
    CHECK(bar0.wrote_exactly({{base + 0x004, 0x50}}));
  }
  RegisterModel bar0("bar0", kBar0);
  NvFermiCeReport r;
  CHECK(nvf_ce_interrupt(bar0, 0, &r) == NvFermiStatus::Ok && r.pending == 0 && bar0.writes().empty());
  CHECK(nvf_ce_interrupt(bar0, 2, &r) == NvFermiStatus::BadArgument);
  bar0.poke(0x104008, 0x101);
  bar0.poke(0x10401c, 0x101);
  CHECK(nvf_ce_interrupt(bar0, 0, &r) == NvFermiStatus::Ok && r.other == 0x101 && !r.error && !r.channel_error);
  CHECK(bar0.read_count(0x104040) == 0);
  CHECK(strcmp(nvf_ce_error_name(1), "ILLEGAL_MTHD") == 0 && strcmp(nvf_ce_error_name(3), "INVALID_BITFIELD") == 0);
  CHECK(strcmp(nvf_ce_error_name(4), "") == 0);
}

void pmu() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x10a008, 0x2e0);
    bar0.poke(0x10a01c, 0xffff);
    bar0.poke(0x10a16c, 0x80abcdef);
    bar0.poke(0x10a168, 0x55);
    bar0.poke(0x10a7a0, 0x100);
    bar0.poke(0x10a7a4, 0x200);
    NvFermiPmuReport r;
    CHECK(nvf_pmu_interrupt(gf100, bar0, &r) == NvFermiStatus::Ok);
    CHECK(r.access_fault && r.fault_address == 0xabcdef && r.fault_data == 0x55 && r.message && r.debug);
    CHECK(r.debug_address == 0x100 && r.debug_value == 0x200 && r.other == 0x200 && !r.halt);
    CHECK(bar0.wrote_exactly({{0x10a16c, 0}, {0x10a004, 0x2e0}}));
  }
  {
    // Bit 5 without the fault-valid bit: nothing read beyond 0x10a16c, nothing cleared there.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x10a008, 0x30);
    bar0.poke(0x10a01c, 0xffff);
    NvFermiPmuReport r;
    CHECK(nvf_pmu_interrupt(gf100, bar0, &r) == NvFermiStatus::Ok && !r.access_fault && r.halt && !r.message);
    CHECK(bar0.wrote_exactly({{0x10a004, 0x30}}) && bar0.read_count(0x10a168) == 0);
  }
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvf_pmu_interrupts_start(gf100, bar0) == NvFermiStatus::Ok);
  CHECK(nvf_pmu_interrupts_stop(gf100, bar0) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x10a010, 0xe0}, {0x10a014, 0x60}}));
  // GF117 has no PMU (1.4).
  const NvFermiChip gf117 = nvfermitest::chip(0xd7);
  RegisterModel none("bar0", kBar0);
  NvFermiPmuReport r;
  CHECK(nvf_pmu_interrupt(gf117, none, &r) == NvFermiStatus::Unsupported);
  CHECK(nvf_pmu_interrupts_start(gf117, none) == NvFermiStatus::Unsupported);
  CHECK(nvf_pmu_interrupts_stop(gf117, none) == NvFermiStatus::Unsupported);
  CHECK(none.writes().empty() && none.accesses().empty());
}

}  // namespace

int main() {
  pending();
  copy_engine();
  pmu();
  return nvfermitest::report("NvFermiFalconInterruptTest");
}
