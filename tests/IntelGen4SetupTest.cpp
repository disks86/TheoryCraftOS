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

// The render register set-up of the Gen4Gen5 unit on the register model: clock gating (7.4) and workarounds (7.5) as exact write
// sequences per group, the Ironlake wake write before every access (6), the 965G MI_MODE bit that does not stick, the readback failure
// elsewhere, the dead device and the render standby state (15.2).
#include <stdio.h>
#include <vector>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Setup.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kGm965 = 0x2A02, kG45 = 0x2E22, kGm45 = 0x2A42, kIlkM = 0x0046, kIlkD = 0x0042;

// The writes without the Ironlake wake writes (0 to 0x209C), and whether every other access was preceded by one.
std::vector<RegisterModel::Write> writes_without_wake(const RegisterModel& regs, bool* every_access_woken) {
  std::vector<RegisterModel::Write> out;
  bool woken = false, all = true;
  for (const RegisterModel::Access& a : regs.accesses()) {
    if (a.write && a.offset == 0x209C && a.value == 0) {
      woken = true;
      continue;
    }
    all &= woken;
    woken = false;
    if (a.write) out.push_back({a.offset, a.value});
  }
  if (every_access_woken) *every_access_woken = all;
  return out;
}

bool same(const std::vector<RegisterModel::Write>& a, const std::vector<RegisterModel::Write>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].offset != b[i].offset || a[i].value != b[i].value) return false;
  return true;
}

void test_clock_gating() {
  {
    IntelGen4Rig rig(kG965);
    CHECK(apply_clock_gating(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x6204, 0x70810000}, {0x6208, 0}, {0x20E4, 0x00040004}}));
    CHECK(rig.regs.violations().empty());
  }
  {
    IntelGen4Rig rig(kGm965);
    CHECK(apply_clock_gating(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x6204, 0x20000000}, {0x6208, 0}, {0x6210, 0}, {0x6214, 0}, {0x20E4, 0x00040004}}));
    // DEUC is a 16-bit register: written with a 16-bit access.
    bool sixteen = false;
    for (const auto& a : rig.regs.accesses()) sixteen |= a.write && a.offset == 0x6214 && a.bytes == 2;
    CHECK(sixteen);
  }
  for (uint16_t id : {kG45, kGm45}) {
    IntelGen4Rig rig(id);
    CHECK(apply_clock_gating(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x6204, 0}, {0x6208, 0x2C0}, {0x6210, 0}}));
  }
  for (uint16_t id : {kIlkM, kIlkD}) {
    IntelGen4Rig rig(id);
    CHECK(apply_clock_gating(rig.mmio, rig.row.group) == MemStatus::Ok);
    bool woken = false;
    CHECK(same(writes_without_wake(rig.regs, &woken), {{0x46020, 0x00040002}, {0x46024, 0x00000800}}));
    CHECK(woken);
  }
  {
    IntelGen4Rig rig(kG45);
    rig.regs.set_dead(true);
    CHECK(apply_clock_gating(rig.mmio, rig.row.group) == MemStatus::Dead);
  }
}

void test_workarounds() {
  {
    IntelGen4Rig rig(kG965);
    rig.mi_mode_bit6_sticks = false;   // 7.5: does not stick on the 965G; not read back there
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x2120, 0x00010000}, {0x209C, 0x00400040}, {0x21D0, 0x00100010}}));
    CHECK(rig.regs.read_count(0x209C) == 0);
  }
  {
    IntelGen4Rig rig(kGm965);
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x2120, 0x00010000}, {0x209C, 0x00400040}, {0x21D0, 0x00100010}}));
    CHECK(rig.regs.peek(0x209C) & (1u << 6));
  }
  {
    IntelGen4Rig rig(kGm965);
    rig.mi_mode_bit6_sticks = false;
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Invalid);
  }
  for (uint16_t id : {kG45, kGm45}) {
    IntelGen4Rig rig(id);
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{0x2120, 0x00010000}, {0x2120, 0x01000100}, {0x209C, 0x00400040}, {0x21D0, 0x00100010}}));
    CHECK(rig.regs.peek(0x2120) == 0x100);
  }
  {
    IntelGen4Rig rig(kIlkM);
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Ok);
    bool woken = false;
    CHECK(same(writes_without_wake(rig.regs, &woken), {{0x2120, 0x00010000}, {0x2120, 0x01000100}, {0x208C, 0x40004000}, {0x209C, 0x00400040}}));
    CHECK(woken);
  }
  {
    IntelGen4Rig rig(kG45);
    rig.regs.set_dead(true);
    CHECK(apply_workarounds(rig.mmio, rig.row.group) == MemStatus::Dead);
  }
}

void test_standby() {
  {
    IntelGen4Rig rig(kG45);
    RenderStandby s;
    CHECK(read_render_standby(rig.mmio, rig.row.group, &s) == MemStatus::Unsupported);
  }
  {
    IntelGen4Rig rig(kIlkM);
    rig.regs.poke(reg::kRstdbyctl, 4u << 20);
    RenderStandby s;
    CHECK(read_render_standby(rig.mmio, rig.row.group, &s) == MemStatus::Ok);
    CHECK(s.state == 4 && s.enabled);
    rig.regs.poke(reg::kRstdbyctl, (1u << 23) | (6u << 20));
    CHECK(read_render_standby(rig.mmio, rig.row.group, &s) == MemStatus::Ok);
    CHECK(s.state == 6 && !s.enabled);
    CHECK(render_standby_state_name(6)[0] == 'R');
    rig.regs.set_dead(true);
    CHECK(read_render_standby(rig.mmio, rig.row.group, &s) == MemStatus::Dead);
  }
}

}  // namespace

int main() {
  test_clock_gating();
  test_workarounds();
  test_standby();
  if (g_failed) {
    printf("IntelGen4SetupTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4SetupTest: all passed\n");
  return 0;
}
