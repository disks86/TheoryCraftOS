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

// Section 12.2 of docs/Hardware/AMD/R600R700.md: the DCE3 output bit-depth reduction (every depth, dither and truncate, both
// CRTCs, DCE2 and panels refused or left alone), and the page flip of the reused RadeonKmsCore AmdRadeonScanout on an R6xx and an
// R7xx chip: the exact register order (lock, flip control, pitch, the R7xx high address registers before the low ones, the pending
// wait, unlock), the immediate flip, and the wait running out when the update never becomes pending.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kFmt = 0x6710;
constexpr uint32_t kUpdate = 0x6144, kFlipControl = 0x6148, kPitch = 0x6120, kPrimary = 0x6110, kSecondary = 0x6118;
constexpr uint32_t kLock = 1u << 16, kPending = 1u << 2;

void test_depth_values() {
  uint32_t v = 0;
  CHECK(fmt_bit_depth_value(6, true, &v) && v == (1u << 8));
  CHECK(fmt_bit_depth_value(6, false, &v) && v == (1u << 0));
  CHECK(fmt_bit_depth_value(8, true, &v) && v == (1u << 8 | 1u << 12));
  CHECK(fmt_bit_depth_value(8, false, &v) && v == (1u << 0 | 1u << 4));
  CHECK(fmt_bit_depth_value(10, true, &v) && v == 0);
  CHECK(fmt_bit_depth_value(12, false, &v) && v == 0);
  CHECK(!fmt_bit_depth_value(7, true, &v));
  CHECK(!fmt_bit_depth_value(0, true, &v));
}

void test_program() {
  const AmdR600Chip rv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);   // DCE3.2
  RegisterModel bar("bar2", 0x10000);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, rv770, time);
  CHECK(program_output_depth(mmio, 0, 6, true, AmdR600OutputKind::External) == AmdR600DitherStatus::Ok);
  CHECK(program_output_depth(mmio, 1, 8, false, AmdR600OutputKind::External) == AmdR600DitherStatus::Ok);
  CHECK(program_output_depth(mmio, 1, 10, true, AmdR600OutputKind::External) == AmdR600DitherStatus::Ok);
  CHECK(bar.wrote_exactly({{kFmt, 1u << 8}, {kFmt + 0x800, 1u << 0 | 1u << 4}, {kFmt + 0x800, 0}}));
  const uint64_t before = bar.write_count();
  CHECK(program_output_depth(mmio, 0, 6, true, AmdR600OutputKind::Panel) == AmdR600DitherStatus::LeftToAtom);
  CHECK(program_output_depth(mmio, 2, 6, true, AmdR600OutputKind::External) == AmdR600DitherStatus::BadCrtc);
  CHECK(program_output_depth(mmio, 0, 5, true, AmdR600OutputKind::External) == AmdR600DitherStatus::BadDepth);
  CHECK(bar.write_count() == before);

  const AmdR600Chip rv635 = AmdR600Chip::for_tests(Family::RV635, 0x9598);   // DCE3
  RegisterModel bar3("bar2", 0x10000);
  AmdR600Mmio mmio3(bar3, rv635, time);
  CHECK(program_output_depth(mmio3, 0, 8, true, AmdR600OutputKind::External) == AmdR600DitherStatus::Ok);
  const AmdR600Chip rv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);   // DCE2
  RegisterModel bar2("bar2", 0x10000);
  AmdR600Mmio mmio2(bar2, rv670, time);
  CHECK(program_output_depth(mmio2, 0, 6, true, AmdR600OutputKind::External) == AmdR600DitherStatus::NoFmtBlock);
  CHECK(bar2.write_count() == 0);
  CHECK(dither_status_name(AmdR600DitherStatus::NoFmtBlock)[0] != '\0');
}

void test_flip(Family family, uint16_t device, uint32_t crtc, uint64_t address) {
  const AmdR600Chip chip = AmdR600Chip::for_tests(family, device);
  RegisterModel bar("bar2", 0x10000);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, chip, time);
  const uint32_t o = crtc * 0x800;
  // The update becomes pending once the primary address is written (the model of 12.2).
  bar.define(kPrimary + o).on_write([&bar, o](uint64_t) { bar.poke_bits(kUpdate + o, kPending); });
  amd_radeon::AmdRadeonScanoutShared shared;
  amd_radeon::AmdRadeonScanout scanout(mmio.radeon(), shared, crtc);
  CHECK(scanout.flip(address, 1920 * 4, 4, false));
  const uint32_t low = static_cast<uint32_t>(address), high = static_cast<uint32_t>(address >> 32);
  if (chip.r7xx()) {
    const uint32_t primary_high = crtc == 0 ? 0x6914 : 0x6114, secondary_high = crtc == 0 ? 0x691C : 0x611C;
    CHECK(bar.wrote_in_order({{kUpdate + o, kLock}, {kFlipControl + o, 0}, {kPitch + o, 1920}, {secondary_high, high},
                              {primary_high, high}, {kSecondary + o, low}, {kPrimary + o, low}, {kUpdate + o, kPending}}));
  } else {
    CHECK(bar.wrote_in_order({{kUpdate + o, kLock}, {kFlipControl + o, 0}, {kPitch + o, 1920}, {kSecondary + o, low},
                              {kPrimary + o, low}, {kUpdate + o, kPending}}));
  }
  CHECK(scanout.flip_pending());
  CHECK(scanout.flip_timeouts() == 0);
  CHECK(scanout.flip(address, 1920 * 4, 4, true));
  CHECK(bar.writes_to(kFlipControl + o).back() == 1);   // immediate (horizontal retrace) flip
  // An address the chip cannot scan out: R6xx 32 bits, R7xx 40 bits.
  CHECK(!scanout.flip(chip.r7xx() ? 1ull << 40 : 1ull << 32, 1920 * 4, 4, false));
}

void test_flip_timeout() {
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV730, 0x9480);
  RegisterModel bar("bar2", 0x10000);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, chip, time);
  amd_radeon::AmdRadeonScanoutShared shared;
  amd_radeon::AmdRadeonScanout scanout(mmio.radeon(), shared, 0);
  CHECK(scanout.flip(0x10000000, 1024 * 4, 4, false));
  CHECK(scanout.flip_timeouts() == 1);
  CHECK((bar.peek(kUpdate) & kLock) == 0);   // unlocked again
}

}  // namespace

int main() {
  test_depth_values();
  test_program();
  test_flip(Family::RV670, 0x9501, 0, 0x12345000ull);
  test_flip(Family::RV770, 0x9440, 0, 0x1A2345000ull);
  test_flip(Family::RV710, 0x9540, 1, 0x3B0000000ull);
  test_flip_timeout();
  if (g_failed) {
    printf("AmdR600DisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600DisplayTest: all passed\n");
  return 0;
}
