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

// The PGRAPH bundle and method-default ports and the GR idle wait of the Maxwell/Pascal unit against sections 11.1 and 11.4 of
// docs/Hardware/Nvidia/MaxwellPascal.md: the exact port writes (data only when it changes, the GO_IDLE wait, the busy poll after every
// bundle, the bundle mode left also after a failure), the method-default address word, the generated GM107 lists sent whole, the idle
// conditions, and the failure paths.
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrPorts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;

namespace {

constexpr uint32_t kGrEngine = 0;

void gr_enabled(nvmaxtest::Bar0& bar0) {
  bar0.poke(reg::kPmcBoot0, nvmaxtest::boot0(0x124));
  bar0.poke(reg::kPmcEnable, 0xffffffff);
}

void test_wait_idle() {
  FakeDriverTime time;
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kPmcEnable, 0xffffefff);   // GR disabled: idle at once
    bar0.poke(reg::kGrBusy, 1);
    CHECK(nvmaxwell_gr_wait_idle(bar0, time, kGrEngine) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.read_count(reg::kGrBusy), 0u);
    const auto accesses = bar0.accesses();
    CHECK(!accesses.empty() && accesses[0].offset == reg::kGrStatus);   // 0x400700 first
  }
  {
    nvmaxtest::Bar0 bar0;
    gr_enabled(bar0);
    CHECK(nvmaxwell_gr_wait_idle(bar0, time, kGrEngine) == NvMaxwellStatus::Ok);   // both idle
    CHECK_EQ(bar0.read_count(reg::kGrStatus), 1u);
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime t;
    gr_enabled(bar0);
    bar0.poke(reg::kGrBusy, 1);
    bar0.poke(reg::kFifoEngineStatus + 8 * 3, reg::kFifoEngineStatusCtxswInProgress);
    t.at(1000, [&] { bar0.poke(reg::kGrBusy, 0); });
    t.at(3000, [&] { bar0.poke(reg::kFifoEngineStatus + 8 * 3, 0x80000000); });   // busy, but no context switch
    CHECK(nvmaxwell_gr_wait_idle(bar0, t, 3) == NvMaxwellStatus::Ok);
    CHECK(t.total_delay_us() >= 3000);
    CHECK(t.total_delay_us() < 4000);
    CHECK(bar0.writes().empty());   // the wait only reads
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime t;
    gr_enabled(bar0);
    bar0.poke(reg::kGrBusy, 1);
    CHECK(nvmaxwell_gr_wait_idle(bar0, t, kGrEngine) == NvMaxwellStatus::Timeout);
    CHECK(t.total_delay_us() >= 2'000'000);
  }
  {
    nvmaxtest::Bar0 bar0;
    gr_enabled(bar0);
    bar0.poke(reg::kGrBusy, 0xbadf3000);
    CHECK(nvmaxwell_gr_wait_idle(bar0, time, kGrEngine) == NvMaxwellStatus::PrivError);
    nvmaxtest::Bar0 dead;
    dead.set_dead(true);
    CHECK(nvmaxwell_gr_wait_idle(dead, time, kGrEngine) == NvMaxwellStatus::DeviceLost);
    CHECK(nvmaxwell_gr_wait_idle(bar0, time, 16) == NvMaxwellStatus::BadArgument);
  }
}

void test_bundles() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  gr_enabled(bar0);
  static constexpr NvMaxwellGrListEntry kList[] = {
      {0x001000, 0x00000004, 1, 0x1, 0},
      {0x000039, 0x00000000, 3, 0x1, 0},
      {0x0000a9, 0x00000000, 1, 0x1, 0},   // same data: not written again
      {0x01e100, 0x00000001, 1, 0x1, 0},   // GO_IDLE (low 16 bits 0xe100)
  };
  CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kGrBundleMode, 0x80000000},
                            {reg::kGrBundleData, 4},
                            {reg::kGrBundleAddress, 0x1000},
                            {reg::kGrBundleData, 0},
                            {reg::kGrBundleAddress, 0x39},
                            {reg::kGrBundleAddress, 0x3a},
                            {reg::kGrBundleAddress, 0x3b},
                            {reg::kGrBundleAddress, 0xa9},
                            {reg::kGrBundleData, 1},
                            {reg::kGrBundleAddress, 0x1e100},
                            {reg::kGrBundleMode, 0}}));
  CHECK_EQ(bar0.read_count(reg::kGrBusy), 1u);    // the idle wait ran once, after GO_IDLE
  CHECK_EQ(bar0.read_count(reg::kGrStatus), 6u + 1u);   // one busy poll per bundle, one refresh in the idle wait
  CHECK(bar0.writes_to(reg::kGrBundleDataHigh).empty());

  // The busy bit clears after a while: waited for, then the next bundle.
  nvmaxtest::Bar0 slow;
  FakeDriverTime t;
  gr_enabled(slow);
  slow.poke(reg::kGrStatus, reg::kGrStatusBundleBusy);
  t.at(500, [&] { slow.poke(reg::kGrStatus, 0); });
  static constexpr NvMaxwellGrListEntry kOne[] = {{0x10, 7, 2, 4, 0}};
  CHECK(nvmaxwell_gr_send_bundles(slow, t, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kOne)) == NvMaxwellStatus::Ok);
  CHECK(t.total_delay_us() >= 500);
  CHECK(slow.wrote_exactly({{reg::kGrBundleMode, 0x80000000}, {reg::kGrBundleData, 7}, {reg::kGrBundleAddress, 0x10},
                            {reg::kGrBundleAddress, 0x14}, {reg::kGrBundleMode, 0}}));
}

void test_bundle_failures() {
  static constexpr NvMaxwellGrListEntry kList[] = {{0x20, 1, 1, 1, 0}, {0x21, 2, 1, 1, 0}};
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    gr_enabled(bar0);
    bar0.poke(reg::kGrStatus, reg::kGrStatusBundleBusy);   // never clears
    CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::Timeout);
    CHECK(time.total_delay_us() >= 2'000'000);
    CHECK(bar0.wrote_exactly({{reg::kGrBundleMode, 0x80000000}, {reg::kGrBundleData, 1}, {reg::kGrBundleAddress, 0x20},
                              {reg::kGrBundleMode, 0}}));   // stopped at the first bundle, bundle mode left
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    gr_enabled(bar0);
    bar0.poke(reg::kGrBusy, 1);   // GO_IDLE never reaches idle
    static constexpr NvMaxwellGrListEntry kIdle[] = {{0xe100, 0, 1, 1, 0}, {0x30, 0, 1, 1, 0}};
    CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kIdle)) == NvMaxwellStatus::Timeout);
    CHECK(bar0.writes_to(reg::kGrBundleAddress).size() == 1);
    CHECK_EQ(bar0.writes().back().offset, reg::kGrBundleMode);
    CHECK_EQ(bar0.writes().back().value, 0u);
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    static constexpr NvMaxwellGrListEntry kZero[] = {{0x20, 1, 0, 1, 0}};
    static constexpr NvMaxwellGrListEntry kWrap[] = {{0xffffffff, 1, 2, 1, 0}};
    CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kZero)) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kWrap)) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_send_bundles(bar0, time, 16, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {
    nvmaxtest::Bar0 dead;
    FakeDriverTime time;
    dead.set_dead(true);
    CHECK(nvmaxwell_gr_send_bundles(dead, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::DeviceLost);
  }
}

void test_gm107_lists() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  gr_enabled(bar0);
  CHECK(nvmaxwell_gr_send_bundles(bar0, time, kGrEngine, ArrayView<const NvMaxwellGrListEntry>(kNvMaxwellGm107Bundles)) ==
        NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.writes_to(reg::kGrBundleAddress).size(), uint64_t{kNvMaxwellGm107BundlesWrites});
  uint64_t changes = 0;
  bool first = true;
  uint32_t previous = 0;
  for (const NvMaxwellGrListEntry& e : kNvMaxwellGm107Bundles) {
    for (uint32_t i = 0; i < e.count; ++i) {
      changes += first || e.value != previous;
      first = false;
      previous = e.value;
    }
  }
  CHECK_EQ(bar0.writes_to(reg::kGrBundleData).size(), changes);

  nvmaxtest::Bar0 methods;
  CHECK(nvmaxwell_gr_send_method_defaults(methods, ArrayView<const NvMaxwellGrListEntry>(kNvMaxwellGm107Methods)) == NvMaxwellStatus::Ok);
  CHECK_EQ(methods.writes_to(reg::kGrMethodDefaultAddress).size(), uint64_t{kNvMaxwellGm107MethodsWrites});
  const auto words = methods.writes_to(reg::kGrMethodDefaultAddress);
  CHECK_EQ(words.front(), 0x80000000u | 0xb097u | (0x800u << 14));   // the list's first row: B097 method 0x800
}

void test_method_defaults() {
  nvmaxtest::Bar0 bar0;
  static constexpr NvMaxwellGrListEntry kList[] = {
      {0x0800, 0x10, 2, 0x40, 0xb197},
      {0x0f10, 0x10, 1, 0x4, 0xb197},
      {0x0218, 0x01, 1, 0x4, 0xb1c0},
  };
  CHECK(nvmaxwell_gr_send_method_defaults(bar0, ArrayView<const NvMaxwellGrListEntry>(kList)) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kGrMethodDefaultData, 0x10},
                            {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | 0x0800u << 14},
                            {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | 0x0840u << 14},
                            {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb197 | 0x0f10u << 14},
                            {reg::kGrMethodDefaultData, 0x01},
                            {reg::kGrMethodDefaultAddress, 0x80000000u | 0xb1c0 | 0x0218u << 14}}));
  CHECK_EQ((0x0f10u << 14 >> 16) & 0xfff, 0x0f10u / 4);   // bits 27:16 hold the method index

  static constexpr NvMaxwellGrListEntry kNoClass[] = {{0x800, 0, 1, 4, 0}};
  static constexpr NvMaxwellGrListEntry kOdd[] = {{0x802, 0, 1, 4, 0xb197}};
  static constexpr NvMaxwellGrListEntry kTooFar[] = {{0x3ffc, 0, 2, 4, 0xb197}};
  static constexpr NvMaxwellGrListEntry kOddStride[] = {{0x800, 0, 2, 2, 0xb197}};
  nvmaxtest::Bar0 bad;
  CHECK(nvmaxwell_gr_send_method_defaults(bad, ArrayView<const NvMaxwellGrListEntry>(kNoClass)) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_send_method_defaults(bad, ArrayView<const NvMaxwellGrListEntry>(kOdd)) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_send_method_defaults(bad, ArrayView<const NvMaxwellGrListEntry>(kTooFar)) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_gr_send_method_defaults(bad, ArrayView<const NvMaxwellGrListEntry>(kOddStride)) == NvMaxwellStatus::BadArgument);
  CHECK(bad.writes().empty());
}

}  // namespace

int main() {
  test_wait_idle();
  test_bundles();
  test_bundle_failures();
  test_gm107_lists();
  test_method_defaults();
  return nvmaxtest::report("NvMaxwellGrPortsTest");
}
