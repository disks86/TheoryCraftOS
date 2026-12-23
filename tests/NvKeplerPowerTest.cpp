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

// PGOB and clock gating (docs/Hardware/Nvidia/NVE0Kepler.md 15.4, 15.5) against a BAR0 model: the GK104 fuse decides, the PMC and
// 0x020004 framing, the PRIV workaround controls of each GK104-family chip, the GK110 table with its busy bit, polls that run out,
// the FB BLCG list of each FB generation, and ELCG on and off.
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPower.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kFusePgob = 0x021100 + 0x31c;

void war_ready(RegisterModel& bar0) {
  bar0.define(0x00c800).on_write([&bar0](uint64_t v) {
    if (v != 0) bar0.poke(0x00c800, v | 0x40000000);
  });
}

void pgob_gk104() {
  {
    // Fuse bit clear: nothing switched.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(0x0e4), &r) == NvKeplerStatus::Ok && !r.applied);
    CHECK(bar0.writes_to(0x000200).empty() && bar0.writes_to(0x020004).empty());
    CHECK(bar0.peek(0x022400) == 0 && bar0.peek(0x021000) == 0);   // the fuse window closed again
  }
  for (const uint16_t chipset : {uint16_t{0x0e4}, uint16_t{0x0e6}, uint16_t{0x0e7}}) {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    war_ready(bar0);
    bar0.poke(kFusePgob, 1);
    bar0.poke(0x000200, 0x00001100);
    bar0.poke(0x020004, 0x00000005);
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(chipset), &r) == NvKeplerStatus::Ok && r.applied && r.timeouts == 0);
    // Steps 1 and 6: PGRAPH off, BLG on, ... BLG off, PGRAPH on.
    CHECK(bar0.wrote_in_order({{0x000200, 0x00000100}, {0x000200, 0x08000100}, {0x000200, 0x00000100}, {0x000200, 0x00001100}}));
    // Step 3: bits 31:30 = 01 (disable), the other bits kept.
    CHECK(bar0.peek(0x020004) == 0x40000005);
    CHECK(time.total_delay_us() >= 100'000);   // two 50 ms waits
    // Step 7: the chip's controls, each twice.
    const uint32_t gk104[] = {0x04, 0x06, 0x0c, 0x0e}, gk106[] = {0x02, 0x04, 0x0a}, gk107[] = {0x02};
    const uint32_t* list = chipset == 0x0e4 ? gk104 : chipset == 0x0e6 ? gk106 : gk107;
    const uint32_t count = chipset == 0x0e4 ? 4 : chipset == 0x0e6 ? 3 : 1;
    uint32_t controls = 0;
    for (const uint64_t v : bar0.writes_to(0x00c800)) controls += v != 0;
    CHECK(controls == count * 2);
    for (uint32_t i = 0; i < count; ++i)
      CHECK(bar0.wrote_in_order({{0x00c800, 0x8000a41f | (list[i] << 24)}, {0x00c800, 0x80000421 | (list[i] << 24)}}));
    CHECK(bar0.writes_to(0x00c804).size() == count * 7);
  }
  {
    // PRIV workaround never ready: the polls run out, counted, and the sequence still reports success.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(kFusePgob, 1);
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(0x0e7), &r) == NvKeplerStatus::Ok && r.applied && r.timeouts == 2);
    CHECK(bar0.writes_to(0x00c804).empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.set_dead(true);
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(0x0e4), &r) == NvKeplerStatus::DeviceLost);
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(0x0e4), nullptr) == NvKeplerStatus::BadArgument);
  }
}

void pgob_gk110() {
  constexpr uint64_t kTable[] = {0x020520, 0x020524, 0x020530, 0x02052c, 0x020528};
  for (const uint16_t chipset : {uint16_t{0x0f0}, uint16_t{0x0f1}, uint16_t{0x108}, uint16_t{0x106}}) {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    for (const uint64_t at : kTable) bar0.define(at).on_write([&bar0, at](uint64_t v) { bar0.poke(at, v & 0x7fffffff); });
    bar0.poke(0x000200, 0x00001100);
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(chipset), &r) == NvKeplerStatus::Ok && r.applied && r.timeouts == 0);
    // No fuse check on these chips, the table in the document's order.
    CHECK(bar0.read_count(kFusePgob) == 0);
    CHECK(bar0.wrote_in_order({{0x000200, 0x00000100}, {0x020520, 0xfffffffc}, {0x020524, 0xfffffffe}, {0x020524, 0xffffffe0},
                               {0x020530, 0xfffffffe}, {0x02052c, 0xfffffffa}, {0x02052c, 0xff80fc00}, {0x020528, 0xfffffffe},
                               {0x020528, 0xfffffffc}, {0x000200, 0x00001100}}));
    uint32_t table = 0;
    for (const uint64_t at : kTable) table += static_cast<uint32_t>(bar0.writes_to(at).size());
    CHECK(table == 16);
    CHECK(bar0.writes_to(0x00c800).empty());
  }
  {
    // The busy bit never clears: every one of the 16 polls runs out; the sequence finishes.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    NvKeplerPgob r;
    CHECK(nvk_pgob_disable(bar0, time, nvktest::chip(0x0f0), &r) == NvKeplerStatus::Ok && r.timeouts == 16);
  }
}

void fb_blcg() {
  RegisterModel gk104("bar0", nvktest::kBar0Bytes), gk110("bar0", nvktest::kBar0Bytes);
  nvk_fb_blcg(gk104, nvktest::chip(0x0e4));
  nvk_fb_blcg(gk110, nvktest::chip(0x0f0));
  // 15.5: the two lists differ only in 0x100d10 and 0x100d48.
  CHECK(gk104.peek(0x100d10) == 0xc244 && gk110.peek(0x100d10) == 0xc242);
  CHECK(gk104.peek(0x100d48) == 0x0242 && gk110.peek(0x100d48) == 0xc242);
  const auto a = gk104.writes(), b = gk110.writes();
  CHECK(!a.empty() && a.size() == b.size());
  uint32_t differ = 0;
  for (uint64_t i = 0; i < a.size() && i < b.size(); ++i) {
    CHECK(a[i].offset == b[i].offset);
    differ += a[i].value != b[i].value;
  }
  CHECK(differ == 2);
  // GK208 uses the gk110 list.
  RegisterModel gk208("bar0", nvktest::kBar0Bytes);
  nvk_fb_blcg(gk208, nvktest::chip(0x108));
  CHECK(gk208.peek(0x100d10) == 0xc242 && gk208.writes().size() == b.size());
}

void elcg() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.poke(0x020210, 0xffff0000);
  nvk_elcg_enable(bar0, kGateGr | kGateCe0 | 0x100);   // a bit outside the eight engines is ignored
  CHECK(bar0.wrote_exactly({{0x020200, 0x4500}, {0x020210, 0xffff4500}, {0x020288, 0x1000}, {0x02028c, 0x1000}, {0x020200, 0x4545},
                            {0x020210, 0xffff4545}}));
  const uint64_t from = bar0.writes().size();
  nvk_elcg_disable(bar0, kGateGr | kGateCe0);
  CHECK(bar0.wrote_exactly({{0x020200, 0x4554}, {0x020210, 0xffff4554}}, from));
  RegisterModel all("bar0", nvktest::kBar0Bytes);
  nvk_elcg_enable(all, kGateAll);
  CHECK(all.peek(0x02021c) == 0x4545 && all.writes().size() == 18);
}

}  // namespace

int main() {
  pgob_gk104();
  pgob_gk110();
  fb_blcg();
  elcg();
  return nvktest::report("NvKeplerPowerTest");
}
