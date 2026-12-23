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

// The DPU interrupt block (DisplayMdpDpu.md 14.2) against a register model of the EN / STATUS / CLEAR sets: the three register layouts,
// reset, the enable and disable order, dispatch (clear all of STATUS, dispatch STATUS & EN), bad indexes and a block without power.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

// A model of the `mdp` region with every present register set: STATUS read-only, CLEAR write-one-to-clear into STATUS.
static void define_sets(RegisterModel& mdp, const DpuInterrupts& irqs) {
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if (!((irqs.present_mask() >> r) & 1)) continue;
    IrqRegisterSet set;
    if (!irq_register_set(irqs.layout(), r, &set)) continue;
    mdp.define(set.status).read_only();
    mdp.define(set.clear).write_one_to_clear().clears(set.status);
  }
}

static void test_layouts() {
  IrqRegisterSet s{};
  CHECK(irq_layout_for(6) == IrqLayout::Legacy && irq_layout_for(7) == IrqLayout::V7 && irq_layout_for(12) == IrqLayout::V7 && irq_layout_for(13) == IrqLayout::V13);
  CHECK(irq_register_set(IrqLayout::Legacy, 0, &s) && s.enable == 0x010 && s.status == 0x014 && s.clear == 0x018);
  CHECK(irq_register_set(IrqLayout::V13, 1, &s) && s.enable == 0x008 && s.status == 0x00c && s.clear == 0x02c);
  CHECK(irq_register_set(IrqLayout::V7, 2, &s) && s.enable == 0x01c && s.status == 0x020 && s.clear == 0x024);
  CHECK(irq_register_set(IrqLayout::Legacy, 4, &s) && s.enable == 0x6a9c0 && s.status == 0x6a9c4 && s.clear == 0x6a9c8);   // INTF1
  CHECK(irq_register_set(IrqLayout::Legacy, 8, &s) && s.enable == 0x6c9c0);                                               // INTF5
  CHECK(!irq_register_set(IrqLayout::Legacy, 9, &s));                                                                     // INTF6
  CHECK(irq_register_set(IrqLayout::V7, 11, &s) && s.enable == 0x3c1c0);                                                  // INTF8
  CHECK(irq_register_set(IrqLayout::V13, 3, &s) && s.enable == 0x18d1c0 && s.clear == 0x18d1c8);
  CHECK(irq_register_set(IrqLayout::Legacy, 12, &s) && s.enable == 0x6d800 && s.status == 0x6d804 && s.clear == 0x6d808);  // INTF1_TEAR
  CHECK(irq_register_set(IrqLayout::V7, 13, &s) && s.enable == 0x36800);                                                  // INTF2_TEAR
  CHECK(irq_register_set(IrqLayout::V13, 12, &s) && s.enable == 0x18e800);
  CHECK(irq_register_set(IrqLayout::Legacy, 15, &s) && s.enable == 0x7d41c && s.clear == 0x7d424);                         // AD4_1
  CHECK(!irq_register_set(IrqLayout::V7, 14, &s) && !irq_register_set(IrqLayout::V13, 15, &s));
  CHECK(!irq_register_set(IrqLayout::Legacy, 16, &s));
  CHECK(irq_index(IrqRegister::Top0, 0) == 1 && irq_index(IrqRegister::Intf1Tear, 2) == 1 + 32 * 12 + 2);
  CHECK(irq_register(irq_index(IrqRegister::Intf8, 31)) == 11 && irq_bit(irq_index(IrqRegister::Intf8, 31)) == 31);
}

static void test_reset_and_enable() {
  const Catalog& sm8550 = *find_catalog(9, 0);
  RegisterModel mdp("mdp", 0x200000);
  DpuInterrupts irqs(mdp, sm8550);
  define_sets(mdp, irqs);
  CHECK(irqs.layout() == IrqLayout::V7);
  // TOP, TOP2, HIST, INTF0..3 of the catalog, and the two tear registers.
  uint32_t want = 0x7 | (1u << 12) | (1u << 13);
  for (const IntfConfig& intf : sm8550.intf) want |= 1u << (3 + intf.id);
  CHECK(irqs.present_mask() == want);

  irqs.reset();
  std::vector<RegisterModel::Write> expected;
  for (uint32_t r = 0; r < kIrqRegisterCount; ++r) {
    if (!((want >> r) & 1)) continue;
    IrqRegisterSet set;
    CHECK(irq_register_set(IrqLayout::V7, r, &set));
    expected.push_back({set.clear, 0xffffffffu});
    expected.push_back({set.enable, 0});
  }
  CHECK(mdp.wrote_exactly(expected));
  mdp.clear_log();

  // Enable: CLEAR the bit, then EN read-modify-write.
  const IrqIndex vsync = sm8550.find_intf(1)->irq_vsync;   // TOP bit 27
  const IrqIndex tear = sm8550.find_intf(1)->irq_tear_rdptr;   // INTF1_TEAR bit 2
  mdp.poke(0x010, 1u << 3);
  CHECK(irqs.enable(vsync) == IrqStatus::Ok);
  CHECK(mdp.wrote_exactly({{0x018, 1u << 27}, {0x010, (1u << 3) | (1u << 27)}}));
  CHECK(irqs.enabled(vsync));
  mdp.clear_log();
  CHECK(irqs.enable(tear) == IrqStatus::Ok);
  CHECK(mdp.wrote_exactly({{0x35808, 1u << 2}, {0x35800, 1u << 2}}));
  mdp.clear_log();
  // Disable: EN first, then CLEAR.
  CHECK(irqs.disable(vsync) == IrqStatus::Ok);
  CHECK(mdp.wrote_exactly({{0x010, 1u << 3}, {0x018, 1u << 27}}));
  CHECK(!irqs.enabled(vsync));
  mdp.clear_log();

  // Failure paths: index 0, beyond the last register, a register this DPU does not have (INTF8, AD4).
  CHECK(irqs.enable(0) == IrqStatus::BadIndex);
  CHECK(irqs.enable(32 * kIrqRegisterCount + 1) == IrqStatus::BadIndex);
  CHECK(irqs.enable(irq_index(IrqRegister::Intf8, 0)) == IrqStatus::NotPresent);
  CHECK(irqs.disable(irq_index(IrqRegister::Ad4_0, 1)) == IrqStatus::NotPresent);
  CHECK(!irqs.enabled(0));
  CHECK(mdp.write_count() == 0);
  CHECK(mdp.violations().empty());
}

struct Seen {
  std::vector<IrqIndex> irqs;
};
static void record(void* context, IrqIndex irq) { static_cast<Seen*>(context)->irqs.push_back(irq); }

static void test_dispatch() {
  const Catalog& sdm845 = *find_catalog(4, 0);
  RegisterModel mdp("mdp", 0x200000);
  DpuInterrupts irqs(mdp, sdm845);
  define_sets(mdp, irqs);
  CHECK(irqs.layout() == IrqLayout::Legacy);
  irqs.reset();
  const IrqIndex pp0_done = sdm845.find_pingpong(0)->irq_done;    // TOP bit 8
  const IrqIndex ctl1_start = sdm845.find_ctl(1)->irq_start;      // TOP2 bit 10
  CHECK(irqs.enable(pp0_done) == IrqStatus::Ok && irqs.enable(ctl1_start) == IrqStatus::Ok);
  mdp.clear_log();

  Seen seen;
  CHECK(irqs.dispatch(record, &seen) == 0 && seen.irqs.empty());
  CHECK(mdp.write_count() == 0);   // nothing pending: no CLEAR writes

  // TOP: bit 8 (enabled) and bit 9 (not enabled); TOP2: bit 10 (enabled).
  mdp.poke(0x014, (1u << 8) | (1u << 9));
  mdp.poke(0x00c, 1u << 10);
  CHECK(irqs.dispatch(record, &seen) == 2);
  CHECK(seen.irqs.size() == 2 && seen.irqs[0] == pp0_done && seen.irqs[1] == ctl1_start);
  // CLEAR got the whole STATUS, the disabled bit 9 included, and STATUS is now 0.
  CHECK(mdp.wrote_exactly({{0x018, (1u << 8) | (1u << 9)}, {0x02c, 1u << 10}}));
  CHECK(mdp.peek(0x014) == 0 && mdp.peek(0x00c) == 0);
  CHECK(!irqs.device_gone());

  // Only a disabled source pending: cleared, nothing dispatched.
  mdp.clear_log();
  seen.irqs.clear();
  mdp.poke(0x014, 1u << 20);
  CHECK(irqs.dispatch(record, &seen) == 0 && seen.irqs.empty());
  CHECK(mdp.wrote_exactly({{0x018, 1u << 20}}));

  // A block without power reads all ones: no storm of handler calls.
  mdp.clear_log();
  mdp.set_dead(true);
  CHECK(irqs.dispatch(record, &seen) == 0 && seen.irqs.empty());
  CHECK(irqs.device_gone());
}

static void test_v13() {
  const Catalog& kaanapali = *find_catalog(13, 0);
  RegisterModel mdp("mdp", 0x200000);
  DpuInterrupts irqs(mdp, kaanapali);
  define_sets(mdp, irqs);
  CHECK(irqs.layout() == IrqLayout::V13);
  const IrqIndex tear2 = kaanapali.find_intf(2)->irq_tear_rdptr;
  CHECK(irqs.enable(tear2) == IrqStatus::Ok);
  CHECK(mdp.wrote_exactly({{0x18f808, 1u << 2}, {0x18f800, 1u << 2}}));
  Seen seen;
  mdp.poke(0x18f804, 1u << 2);
  CHECK(irqs.dispatch(record, &seen) == 1 && seen.irqs.size() == 1 && seen.irqs[0] == tear2);
}

int main() {
  test_layouts();
  test_reset_and_enable();
  test_dispatch();
  test_v13();
  if (g_failed) {
    printf("QcomDisplayInterruptsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("QcomDisplayInterruptsTest: all passed\n");
  return 0;
}
