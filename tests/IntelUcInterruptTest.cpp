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

// GuC-to-host interrupts (GuCHuC/IntelUcInterrupts, docs/Hardware/Intel/GuCHuC.md 14, 5.1, 8.10): the enable and mask writes for the primary
// and the media GT's GuC (offsets typed in from the document), disable, Gen9 (no writes: the owner polls), the vector decode and the
// SOFT_SCRATCH(15) event bits.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEnable = 0x190038, kMask = 0x1900E8, kScratch15 = 0xC180 + 4 * 15;

UcPlatform platform(uint16_t graphics, bool media_gt) {
  UcPlatform p;
  p.platform = graphics < 1100 ? UcPlatformId::Skylake : UcPlatformId::MeteorLake;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  return p;
}

void test_enable_disable() {
  {
    RegisterModel gt("gt", 0x400000);
    gt.define(kMask).reset_value(0xFFFFFFFF);
    UcGucInterrupts irq(gt, platform(1270, false));
    CHECK(irq.supported());
    CHECK(irq.enable());
    CHECK(gt.wrote_exactly({{kEnable, 0x80000000}, {kMask, 0x7FFFFFFF}}));
    CHECK(irq.enabled());
    irq.disable();
    CHECK(gt.peek(kEnable) == 0 && gt.peek(kMask) == 0xFFFFFFFF && !irq.enabled());
    CHECK(gt.violations().empty());
  }
  {
    // The media GT's GuC: its bit is in the lower half; the primary GT's cleared bit stays cleared.
    RegisterModel gt("gt", 0x400000);
    gt.define(kMask).reset_value(0x7FFFFFFF);
    UcGucInterrupts irq(gt, platform(1270, true));
    CHECK(irq.mask_bit() == 0x8000);
    CHECK(irq.enable());
    CHECK(gt.wrote_exactly({{kEnable, 0x80000000}, {kMask, 0x7FFF7FFF}}));
    // Disabling the media GuC masks only its own bit: the primary GuC's interrupt keeps working.
    irq.disable();
    CHECK(gt.peek(kEnable) == 0x80000000 && gt.peek(kMask) == 0x7FFFFFFF && !irq.enabled());
    CHECK(gt.violations().empty());
  }
  {
    // The primary GT of a platform with a media GT: the same, with the upper half.
    RegisterModel gt("gt", 0x400000);
    gt.define(kMask).reset_value(0xFFFFFFFF);
    UcPlatform primary = platform(1270, false);
    primary.media_ip = 1300;
    UcGucInterrupts irq(gt, primary);
    CHECK(irq.enable());
    CHECK(gt.peek(kMask) == 0x7FFFFFFF);
    gt.poke(kMask, 0x7FFF7FFF);   // the media GuC enabled its half meanwhile
    irq.disable();
    CHECK(gt.peek(kEnable) == 0x80000000 && gt.peek(kMask) == 0xFFFF7FFF && !irq.enabled());
  }
  {
    RegisterModel gt("gt", 0x400000);
    UcGucInterrupts irq(gt, platform(900, false));
    CHECK(!irq.supported());
    CHECK(!irq.enable());
    irq.disable();
    CHECK(gt.writes().empty() && !irq.enabled());
  }
}

void test_decode() {
  const UcGucInterrupt all = uc_decode_guc_interrupt(0xFFFF);
  CHECK(all.guc2host && all.exec_error && all.display_event && all.semaphore_signal && all.iommu && all.doorbell && all.dma_done);
  CHECK(all.fatal_error && all.notification_error && all.software == 0x7F && all.vf_migrated);
  const UcGucInterrupt g2h = uc_decode_guc_interrupt(0x8000);
  CHECK(g2h.guc2host && !g2h.exec_error && !g2h.fatal_error && g2h.software == 0 && !g2h.vf_migrated);
  const UcGucInterrupt fatal = uc_decode_guc_interrupt(0x0100);
  CHECK(fatal.fatal_error && !fatal.guc2host && !fatal.dma_done && !fatal.notification_error);
  const UcGucInterrupt migrated = uc_decode_guc_interrupt(0x0001);
  CHECK(migrated.vf_migrated && migrated.software == 1);
  for (uint32_t bit = 0; bit < 16; ++bit) {
    const UcGucInterrupt one = uc_decode_guc_interrupt(static_cast<uint16_t>(1u << bit));
    const int set = one.guc2host + one.exec_error + one.display_event + one.semaphore_signal + one.iommu + one.doorbell + one.dma_done +
                    one.fatal_error + one.notification_error + (one.software != 0);
    CHECK(set == 1);
  }
}

void test_scratch() {
  RegisterModel gt("gt", 0x400000);
  UcGucInterrupts irq(gt, platform(1270, false));
  gt.poke(kScratch15, 0);
  UcScratchEvents none = irq.take_scratch_events();
  CHECK(!none.crash_dump_posted && !none.exception && none.raw == 0);
  CHECK(gt.writes_to(kScratch15).empty());
  gt.poke(kScratch15, (1u << 30) | (1u << 1) | (1u << 5));
  const UcScratchEvents both = irq.take_scratch_events();
  CHECK(both.crash_dump_posted && both.exception && both.raw == ((1u << 30) | (1u << 1) | (1u << 5)));
  CHECK(gt.peek(kScratch15) == (1u << 5));   // only the bits handled are cleared
  gt.poke(kScratch15, 1u << 1);
  const UcScratchEvents crash = irq.take_scratch_events();
  CHECK(crash.crash_dump_posted && !crash.exception && gt.peek(kScratch15) == 0);
}

}  // namespace

int main() {
  test_enable_disable();
  test_decode();
  test_scratch();
  if (g_failed) {
    printf("IntelUcInterruptTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcInterruptTest: all passed\n");
  return 0;
}
