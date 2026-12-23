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

// The L2 and comptag code of NVC0Fermi.md sections 9.6, 9.7 and 5.5 (NvFermiLtc) against register models: the LTC layout on GF100
// and on GF108 (per-FBPA disable bits) with every refusal, the comptag sizing worked out by hand for several VRAM sizes and LTC counts,
// tag_base, the exact init writes with and without the eviction tuning, the comptag clear with its per-slice waits and timeout, and the
// L2 invalidate and flush.
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

void layouts() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  const NvFermiChip gf108 = nvfermitest::chip(0xc1);
  NvFermiLtcLayout l;
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 6);
    bar0.poke(0x022554, 0x4);
    bar0.poke(0x17e8dc, 0x20000000);
    CHECK(nvf_ltc_read_layout(gf100, bar0, &l) == NvFermiStatus::Ok);
    CHECK(l.fbp_count == 6 && l.fbp_enabled == 0x3b && l.ltc_count == 5 && l.lts_per_ltc == 2 && l.fbpas_per_fbp == 1);
    CHECK(bar0.writes().empty());
  }
  {
    // GF108: one partition of two FBPAs; with one FBPA disabled it still has memory.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 1);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0x1);
    bar0.poke(0x17e8dc, 0x20000000);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::Ok);
    CHECK(l.fbp_enabled == 1 && l.ltc_count == 1 && l.fbpas_per_fbp == 2);
    bar0.poke(0x022554, 0x3);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::DeviceError);   // both FBPAs off
    bar0.poke(0x022554, 0);
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 3);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::DeviceError);   // 3 FBPAs over 2 partitions
    bar0.poke(0x02243c, 0);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::DeviceError);
    bar0.poke(0x022438, 1);
    bar0.poke(0x02243c, 9);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::DeviceError);   // 9 FBPAs in one partition
    bar0.poke(0x02243c, 8);
    CHECK(nvf_ltc_read_layout(gf108, bar0, &l) == NvFermiStatus::Ok && l.fbpas_per_fbp == 8);
  }
  const struct {
    uint32_t fbps, disabled, slices;
    NvFermiStatus expect;
  } bad[] = {
      {0, 0, 0x20000000, NvFermiStatus::DeviceError},
      {17, 0, 0x20000000, NvFermiStatus::DeviceError},
      {4, 0xf, 0x20000000, NvFermiStatus::DeviceError},
      {4, 0, 0x0fffffff, NvFermiStatus::DeviceError},
  };
  for (const auto& b : bad) {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, b.fbps);
    bar0.poke(0x022554, b.disabled);
    bar0.poke(0x17e8dc, b.slices);
    l = NvFermiLtcLayout{};
    CHECK(nvf_ltc_read_layout(gf100, bar0, &l) == b.expect && l.ltc_count == 0);
  }
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_ltc_read_layout(gf100, dead, &l) == NvFermiStatus::NoDevice);
}

void plans() {
  NvFermiComptagPlan p;
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 2, &p) == NvFermiStatus::Ok);
  CHECK(p.tags == 2048 && p.align == 0x1000 && p.margin == 0x6000 && p.bytes == 0xc7000);
  CHECK(nvf_comptag_plan(uint64_t{64} << 30, true, 6, &p) == NvFermiStatus::Ok && p.tags == 65536);
  CHECK(nvf_comptag_plan(uint64_t{64} << 30, false, 6, &p) == NvFermiStatus::Ok && p.tags == 131072);
  CHECK(nvf_comptag_plan(uint64_t{128} << 30, false, 6, &p) == NvFermiStatus::Ok && p.tags == 131072);
  CHECK(nvf_comptag_plan(100ull << 20, false, 1, &p) == NvFermiStatus::Ok && p.tags == 256);   // 200 rounded up to 64
  CHECK(p.align == 0x800 && p.margin == 0x6000 && p.bytes == 4 * 0x6000 + 0x6000 + 0x800);
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 16, &p) == NvFermiStatus::Ok && p.align == 0x8000 && p.margin == 0x8000);
  CHECK(nvf_comptag_plan(0, false, 1, &p) == NvFermiStatus::Ok && p.tags == 0 && p.bytes == 0x6800);
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 0, &p) == NvFermiStatus::BadArgument);
  uint32_t base = 0;
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 2, &p) == NvFermiStatus::Ok);
  CHECK(nvf_comptag_base(p, 0x10000000, &base) == NvFermiStatus::Ok && base == 0x10006);
  CHECK(nvf_comptag_base(p, 0x10000800, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_comptag_base(p, uint64_t{1} << 40, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_comptag_base(NvFermiComptagPlan{}, 0, &base) == NvFermiStatus::BadArgument);
  NvFermiComptagPlan odd = p;   // ltc_count 3: align 0x1800, not a divisor of the address
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 3, &odd) == NvFermiStatus::Ok);
  CHECK(nvf_comptag_base(odd, 0x1000, &base) == NvFermiStatus::Ok && base == (0x1000 + 0x6000 + 0x17ff) / 0x1800);
}

NvFermiLtcLayout two_ltcs() {
  NvFermiLtcLayout l;
  l.fbp_count = 2;
  l.fbp_enabled = 3;
  l.ltc_count = 2;
  l.lts_per_ltc = 2;
  return l;
}

void init() {
  for (uint32_t rops : {1u, 2u}) {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x17e820, 0x00300000);
    bar0.poke(0x17e8c0, 0x5);
    bar0.poke(0x17e91c, 0x00ff00ff);
    bar0.poke(0x121c74, rops);
    CHECK(nvf_ltc_init(bar0, two_ltcs(), 0x10006, true) == NvFermiStatus::Ok);
    if (rops == 1) {
      CHECK(bar0.wrote_exactly({{0x17e820, 0x00200000}, {0x17e8d8, 2}, {0x17e8d4, 0x10006}, {0x17e8c0, 0x7}, {0x17e91c, 0x00e900ff}}));
    } else {
      CHECK(bar0.wrote_exactly({{0x17e820, 0x00200000}, {0x17e8d8, 2}, {0x17e8d4, 0x10006}, {0x17e8c0, 0x7}}));
    }
  }
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x17e8c0, 0x7);
  CHECK(nvf_ltc_init(bar0, two_ltcs(), 1, false) == NvFermiStatus::Ok && bar0.writes_to(0x17e8c0).back() == 0x5);
  CHECK(nvf_ltc_init(bar0, NvFermiLtcLayout{}, 1, false) == NvFermiStatus::BadArgument);
}

void clears() {
  NvFermiComptagPlan p;
  CHECK(nvf_comptag_plan(uint64_t{1} << 30, false, 2, &p) == NvFermiStatus::Ok);
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x1410c8).script({1, 1, 0});
    bar0.define(0x1414c8).script({0});
    bar0.define(0x1430c8).script({1, 0});
    bar0.define(0x1434c8).script({0});
    CHECK(nvf_ltc_clear_comptags(bar0, time, two_ltcs(), p, 0, 2047) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x17e8cc, 0}, {0x17e8d0, 2047}, {0x17e8c8, 4}}));
    CHECK(bar0.read_count(0x1410c8) == 3 && bar0.read_count(0x1430c8) == 2 && bar0.read_count(0x1434c8) == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x1434c8, 1);   // the last slice never finishes
    CHECK(nvf_ltc_clear_comptags(bar0, time, two_ltcs(), p, 5, 5) == NvFermiStatus::Timeout);
    CHECK(time.total_delay_us() >= kNvfWaitUs);
  }
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(nvf_ltc_clear_comptags(bar0, time, two_ltcs(), p, 6, 5) == NvFermiStatus::BadArgument);
  CHECK(nvf_ltc_clear_comptags(bar0, time, two_ltcs(), p, 0, 2048) == NvFermiStatus::BadArgument);
  CHECK(nvf_ltc_clear_comptags(bar0, time, NvFermiLtcLayout{}, p, 0, 1) == NvFermiStatus::BadArgument);
  CHECK(bar0.writes().empty());
}

void l2_controls() {
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x070004).self_clearing(0x3, 2);
    bar0.define(0x070010).self_clearing(0x3, 1);
    CHECK(nvf_l2_invalidate(bar0, time) == NvFermiStatus::Ok);
    CHECK(nvf_l2_flush(bar0, time) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x070004, 1}, {0x070010, 1}}));
  }
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(nvf_l2_invalidate(bar0, time) == NvFermiStatus::Timeout);   // the written 1 stays
  CHECK(nvf_l2_flush(bar0, time) == NvFermiStatus::Timeout);
  CHECK(time.total_delay_us() >= 2 * kNvfWaitUs);
}

}  // namespace

int main() {
  layouts();
  plans();
  init();
  clears();
  l2_controls();
  return nvfermitest::report("NvFermiLtcTest");
}
