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

// The clock-gating, GT-setup, engine and context register lists of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 7 and 16,
// applied to a register model; the expected writes are written out from the document.
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device 0x%04x\n", device);
  return v;
}

// Every masked register the lists touch, as masked registers of the model.
void define_masked(drivertest::FakeIntelGen7Gt& gt) {
  for (uint32_t r : {0xe4f4u, 0xf4f4u, 0x7010u, 0xe49cu, 0xe184u, 0x7000u, 0x2090u, 0xe100u, 0x229cu, 0x7008u, 0x209cu, 0x4030u,
                     0x20c0u, 0x7004u})
    gt.masked(r);
}

void test_clock_gating_ivy_bridge() {
  drivertest::FakeIntelGen7Gt gt;
  define_masked(gt);
  gt.plain(0x9030, 0x00000001);     // GEN7_SQ_CHICKEN_MBCUNIT_CONFIG: firmware bits kept
  gt.plain(0x900c, 0x00400005);     // GEN6_MBCUNIT_SNPCR: field 22:21 = 2, other bits kept
  IntelGen7RawMmio mmio(gt.regs);
  const RegisterOpList ops = clock_gating_ops(variant(0x0166));
  CHECK(ops.size() == 6);
  CHECK(apply(mmio, ops.view()) == MemStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0x4200c, 0x24}, {0xe4f4, 0x00010001}, {0xf4f4, 0x00010001}, {0x9404, 0x2000}, {0x9030, 0x801},
                               {0x900c, 0x00200005}}));
  CHECK(gt.regs.peek(0xe4f4) == 1 && gt.regs.peek(0xf4f4) == 1);
  uint32_t bad = 99;
  CHECK(verify(mmio, ops.view(), &bad) == MemStatus::Ok && bad == 0);

  // GT1 has no GEN7_ROW_CHICKEN2_GT2.
  drivertest::FakeIntelGen7Gt gt1;
  define_masked(gt1);
  IntelGen7RawMmio mmio1(gt1.regs);
  const RegisterOpList ops1 = clock_gating_ops(variant(0x0156));
  CHECK(ops1.size() == 5);
  CHECK(apply(mmio1, ops1.view()) == MemStatus::Ok);
  CHECK(gt1.regs.writes_to(0xf4f4).empty());
}

void test_clock_gating_bay_trail_and_haswell() {
  drivertest::FakeIntelGen7Gt gt;
  define_masked(gt);
  gt.plain(0x940c, 0x00000010);
  IntelGen7RawMmio mmio(gt.regs);
  CHECK(apply(mmio, clock_gating_ops(variant(0x0f31))) == MemStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0x4200c, 0x24}, {0xe4f4, 0x00010001}, {0x9030, 0x800}, {0x9404, 0x2000}, {0x940c, 0x02000010},
                               {0x182060, 0x100}}));

  drivertest::FakeIntelGen7Gt h;
  h.plain(0x4090, 0x00000018);
  IntelGen7RawMmio hm(h.regs);
  CHECK(apply(hm, clock_gating_ops(variant(0x0412))) == MemStatus::Ok);
  CHECK(h.regs.wrote_exactly({{0x9030, 0x800}, {0x4090, 0x58}}));
}

void test_gt_setup() {
  // Haswell GT3 with eDRAM and swizzling.
  drivertest::FakeIntelGen7Gt gt;
  define_masked(gt);
  gt.plain(0x9008, 0x00300000);     // HSW_IDICR: bits 21:20 set by the firmware are kept
  gt.plain(0x20a0, 0x0000ffff);     // GEN7_FF_THREAD_MODE
  gt.plain(0x45000, 0x1);
  gt.plain(0x101000, 0x0);
  IntelGen7RawMmio mmio(gt.regs);
  Gen7Variant crw = variant(0x0d22);
  crw.edram = true;
  GtSetupOptions swizzle;
  swizzle.bit6_swizzle = true;
  const RegisterOpList ops = gt_setup_ops(crw, swizzle);
  CHECK(apply(mmio, ops.view()) == MemStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0x9008, 0x003f0000}, {0x2214, 1}, {0xb038, 0x08000000}, {0xe49c, 0x00400040}, {0x20a0, 0x00007fff},
                               {0x45000, 0x2001}, {0x101000, 0x1}, {0x4030, 0x00200020}}));
  uint32_t bad = 99;
  CHECK(verify(mmio, ops.view(), &bad) == MemStatus::Ok && bad == 0);

  // Haswell GT1 without eDRAM: no IDICR, predicate 0, no swizzle.
  drivertest::FakeIntelGen7Gt g1;
  define_masked(g1);
  IntelGen7RawMmio m1(g1.regs);
  CHECK(apply(m1, gt_setup_ops(variant(0x0402), {})) == MemStatus::Ok);
  CHECK(g1.regs.writes_to(0x9008).empty() && g1.regs.writes_to(0x2214) == std::vector<uint64_t>{0});
  CHECK(g1.regs.writes_to(0x45000).empty() && g1.regs.writes_to(0x4030).empty());

  // Ivy Bridge.
  drivertest::FakeIntelGen7Gt iv;
  define_masked(iv);
  iv.plain(0xb034, 0x08000001);
  IntelGen7RawMmio mi(iv.regs);
  CHECK(apply(mi, gt_setup_ops(variant(0x0162), {})) == MemStatus::Ok);
  CHECK(iv.regs.wrote_exactly({{0x7010, 0x04000000}, {0xb01c, 0x3c47ff8c}, {0xb030, 0x20000000}, {0xb034, 0x00000001}}));

  // Bay Trail.
  drivertest::FakeIntelGen7Gt bt;
  bt.plain(0xb034, 0x08000000);
  IntelGen7RawMmio mb(bt.regs);
  CHECK(apply(mb, gt_setup_ops(variant(0x0f33), {})) == MemStatus::Ok);
  CHECK(bt.regs.wrote_exactly({{0xb034, 0}, {0xb010, 0x00d30000}}));
}

void test_engine_lists() {
  drivertest::FakeIntelGen7Gt h;
  define_masked(h);
  h.masked(0x7000, 0x0004);   // CACHE_MODE_0_GEN7 bit 2 set by the hardware default: the Haswell row clears it
  IntelGen7RawMmio hm(h.regs);
  CHECK(apply(hm, engine_workaround_ops(variant(0x0416))) == MemStatus::Ok);
  CHECK(h.regs.wrote_exactly({{0xe184, 0x02000200}, {0x7000, 0x00040000}, {0x229c, 0x28002800}, {0x7008, 0x02800200},
                              {0x209c, 0x40004000}}));
  CHECK(h.regs.peek(0x7000) == 0 && h.regs.peek(0x7008) == 0x200);

  drivertest::FakeIntelGen7Gt b;
  define_masked(b);
  b.plain(0x20a0, 0x00077070 | 0x8);
  IntelGen7RawMmio bm(b.regs);
  CHECK(apply(bm, engine_workaround_ops(variant(0x0f30))) == MemStatus::Ok);
  CHECK(b.regs.wrote_exactly({{0x2090, 0x04000400}, {0x20a0, 0x8}, {0xe100, 0x80088008}, {0x229c, 0x28002800}, {0x7008, 0x02800200},
                              {0x209c, 0x40004000}}));

  drivertest::FakeIntelGen7Gt i1;
  define_masked(i1);
  IntelGen7RawMmio im(i1.regs);
  CHECK(apply(im, engine_workaround_ops(variant(0x0152))) == MemStatus::Ok);
  CHECK(i1.regs.writes_to(0xe100) == std::vector<uint64_t>{0x00080008});
  drivertest::FakeIntelGen7Gt i2;
  define_masked(i2);
  IntelGen7RawMmio im2(i2.regs);
  CHECK(apply(im2, engine_workaround_ops(variant(0x0162))) == MemStatus::Ok);
  CHECK(i2.regs.writes_to(0xe100).empty());   // GT2: no PSD dual-dispatch row
}

void test_context_list() {
  uint32_t space[16] = {};
  hardware::intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_context_workarounds(w, variant(0x0166)) == MemStatus::Ok);
  const uint32_t want[] = {0x11000005, 0x20c0, 0x00800080, 0x7000, 0x00010000, 0x7004, 0x00400040};
  CHECK(w.count() == 7);
  for (uint32_t i = 0; i < 7; ++i) CHECK(space[i] == want[i]);

  uint32_t small[6] = {};
  hardware::intel_mem::IntelMemCommandWriter ws{ArrayView<uint32_t>(small)};
  CHECK(emit_context_workarounds(ws, variant(0x0402)) == MemStatus::NoSpace);
  for (uint32_t d : small) CHECK(d == 0);
}

void test_reset_loses_and_verify_counts() {
  drivertest::FakeIntelGen7Gt gt;
  define_masked(gt);
  gt.plain(0xb034, 0x08000000);
  IntelGen7RawMmio mmio(gt.regs);
  const RegisterOpList ops = gt_setup_ops(variant(0x0166), {});
  CHECK(apply(mmio, ops.view()) == MemStatus::Ok);
  gt.reset_gt();
  uint32_t bad = 0, first = 0;
  CHECK(verify(mmio, ops.view(), &bad, &first) == MemStatus::Ok);
  // After reset: COMMON_SLICE_CHICKEN1 bit 10 is 0 again (that is the wanted state), L3CNTLREG1, the chicken mode register and
  // L3SQCREG4 bit 27 are lost.
  CHECK(bad == 3 && first == 0xb01c);
  CHECK(apply(mmio, ops.view()) == MemStatus::Ok);
  CHECK(verify(mmio, ops.view(), &bad) == MemStatus::Ok && bad == 0);
}

void test_failures() {
  // A device that reads all-ones: the first read-modify-write stops the list with Dead, nothing after it is written.
  drivertest::FakeIntelGen7Gt gt;
  gt.regs.set_dead(true);
  IntelGen7RawMmio mmio(gt.regs);
  CHECK(apply(mmio, clock_gating_ops(variant(0x0412))) == MemStatus::Dead);
  CHECK(gt.regs.write_count() == 0);
  uint32_t bad = 0;
  CHECK(verify(mmio, clock_gating_ops(variant(0x0412)), &bad) == MemStatus::Dead);
  bool trusted = true;
  CHECK(check_sskpd(mmio, variant(0x0166), &trusted) == MemStatus::Dead);

  // An access that fails part way: NoWake, and the list stops there.
  drivertest::FakeIntelGen7Gt g2;
  define_masked(g2);
  drivertest::FailingGen7Mmio failing(g2.regs, 3);
  CHECK(apply(failing, clock_gating_ops(variant(0x0166))) == MemStatus::NoWake);
  CHECK(g2.regs.write_count() == 3);
  drivertest::FailingGen7Mmio none(g2.regs, 0);
  CHECK(verify(none, clock_gating_ops(variant(0x0166)), &bad) == MemStatus::NoWake);
  CHECK(check_sskpd(none, variant(0x0166), &trusted) == MemStatus::NoWake);
}

void test_sskpd() {
  drivertest::FakeIntelGen7Gt gt;
  gt.plain(0x145d10, 0x0000400c);
  IntelGen7RawMmio mmio(gt.regs);
  bool trusted = false;
  uint32_t wm0 = 0;
  CHECK(check_sskpd(mmio, variant(0x0166), &trusted, &wm0) == MemStatus::Ok && trusted && wm0 == 12);
  gt.regs.poke(0x145d10, 0x0000000a);
  CHECK(check_sskpd(mmio, variant(0x0166), &trusted, &wm0) == MemStatus::Ok && !trusted && wm0 == 10);
  CHECK(check_sskpd(mmio, variant(0x0f31), &trusted) == MemStatus::Unsupported);
  CHECK(check_sskpd(mmio, variant(0x0412), &trusted) == MemStatus::Unsupported);
}

void test_list_capacity() {
  // Every list of every chip fits (an overflowing list would come back empty).
  for (const hardware::intel_gen7::doc::PciId& id : doc::kPciIds) {
    Gen7Variant v = variant(id.device);
    v.edram = true;
    GtSetupOptions all;
    all.bit6_swizzle = true;
    CHECK(clock_gating_ops(v).size() >= 2);
    CHECK(gt_setup_ops(v, all).size() >= 4);
    CHECK(engine_workaround_ops(v).size() >= 3);
    CHECK(context_workaround_ops(v).size() == 3);
    const RegisterOpList context = context_workaround_ops(v);
    for (const RegisterOp& op : context.view()) CHECK(op.kind == OpKind::Masked);
  }
}

}  // namespace

int main() {
  test_clock_gating_ivy_bridge();
  test_clock_gating_bay_trail_and_haswell();
  test_gt_setup();
  test_engine_lists();
  test_context_list();
  test_reset_loses_and_verify_counts();
  test_failures();
  test_sskpd();
  test_list_capacity();
  if (g_failed) {
    printf("IntelGen7WorkaroundsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7WorkaroundsTest: all passed\n");
  return 0;
}
