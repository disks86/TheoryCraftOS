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

// The BIOS scratch bits (RadeonKmsCore/AmdRadeonScratch) against docs/Hardware/AMD/RadeonKmsCore.md 12.5, the Combios companion
// section 7 and the ATOM_S* bits of AtomBios.Constants.md, on a register model: start-up values for both BIOS kinds and both register
// locations, the output lock, connected/active/CRTC/DPMS bits for every device, bits of other devices left alone, DCE4 rules, and
// several threads updating different devices without losing bits.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_radeon;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kLegacy = 0x10, kR600 = 0x1724;

void atom() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  const AmdRadeonChip rv770(Family::RV770, flag::kPcie, 0x9440);
  AmdRadeonRegisterAccess access(mmio, rv770, time);
  AmdRadeonBiosScratch scratch(access, true);
  mmio.poke(kR600 + 8, 0x20010005);   // S2: VRI_BRIGHT_ENABLE, DPMS state, other bits
  mmio.poke(kR600 + 24, 0x00000011);  // S6: ACC_MODE and DEVICE_CHANGE
  scratch.initialize();
  CHECK(mmio.peek(kR600 + 8) == 0x00010005);              // the BIOS keeps the backlight; DPMS state stays before DCE4
  CHECK(mmio.peek(kR600 + 24) == 0x20000011);             // ACC_BLOCK_DISPLAY_SWITCH
  scratch.output_lock(true);
  CHECK(mmio.peek(kR600 + 24) == 0x20000101);             // CRITICAL_STATE set, ACC_MODE cleared
  scratch.output_lock(false);
  CHECK(mmio.peek(kR600 + 24) == 0x20000011);

  // Connected: S0 type bits, S3 active bits, S6 accelerator requests.
  scratch.set_connected(device::kCrt1 | device::kDfp1 | device::kLcd1, true);
  CHECK(mmio.peek(kR600 + 0) == (0x2 | 0x10000 | 0x40000));
  CHECK(mmio.peek(kR600 + 12) == (0x1 | 0x8 | 0x2));
  CHECK(mmio.peek(kR600 + 24) == (0x20000011 | ((0x1 | 0x8 | 0x2) << 16)));
  scratch.set_connected(device::kDfp2 | device::kDfp3 | device::kDfp4 | device::kDfp5 | device::kDfp6 | device::kCrt2 | device::kLcd2, true);
  CHECK(mmio.peek(kR600 + 0) == (0x2 | 0x10000 | 0x40000 | 0x20000 | 0x200000 | 0x400000 | 0x800000 | 0x100000 | 0x200 | 0x80000));
  // TV and CV: the type bits are not set on connection (detection sets them), cleared on disconnection.
  mmio.poke(kR600 + 0, mmio.peek(kR600 + 0) | 0x0800 | 0x1000);   // S-video and CV types as the detection left them
  scratch.set_connected(device::kTv1 | device::kCv, true);
  CHECK((mmio.peek(kR600 + 0) & 0x4c00) == 0x0800 && (mmio.peek(kR600 + 12) & 0x104) == 0x104 && (mmio.peek(kR600 + 24) & 0x1040000) == 0x1040000);
  scratch.set_connected(device::kTv1 | device::kCv, false);
  CHECK((mmio.peek(kR600 + 0) & (0x4c00 | 0x3000)) == 0 && (mmio.peek(kR600 + 12) & 0x104) == 0 && (mmio.peek(kR600 + 24) & 0x1040000) == 0);
  scratch.set_connected(device::kCrt1, false);
  CHECK((mmio.peek(kR600 + 0) & 0x3) == 0 && (mmio.peek(kR600 + 0) & 0x10000) != 0 && (mmio.peek(kR600 + 12) & 1) == 0);

  // CRTC bits (before DCE4): set for CRTC 1, cleared for CRTC 0; other devices untouched.
  scratch.set_crtc(device::kDfp1 | device::kTv1, 1);
  CHECK((mmio.peek(kR600 + 12) & 0x0fff0000) == ((0x8 | 0x4) << 16));
  scratch.set_crtc(device::kTv1, 0);
  CHECK((mmio.peek(kR600 + 12) & 0x0fff0000) == (0x8 << 16));
  // DPMS (before DCE4): the S2 state bit set when off.
  scratch.set_dpms(device::kDfp1, false);
  CHECK((mmio.peek(kR600 + 8) & 0x10000) != 0);
  scratch.set_dpms(device::kDfp1, true);
  CHECK((mmio.peek(kR600 + 8) & 0x10000) == 0);
  scratch.set_dpms(0, false);
  CHECK((mmio.peek(kR600 + 8) & 0x10000) == 0);   // no device: nothing
  CHECK(mmio.violations().empty());

  // DCE4: initialisation clears the DPMS state; CRTC and DPMS bits are not kept.
  RegisterModel dce4("dce4", 0x10000);
  const AmdRadeonChip cedar(Family::Cedar, flag::kPcie, 0x68e0);
  AmdRadeonRegisterAccess access4(dce4, cedar, time);
  AmdRadeonBiosScratch scratch4(access4, true);
  dce4.poke(kR600 + 8, 0x30010000);
  scratch4.initialize();
  CHECK(dce4.peek(kR600 + 8) == 0x10000000);
  const size_t writes = dce4.writes().size();
  scratch4.set_crtc(device::kDfp1, 1);
  scratch4.set_dpms(device::kDfp1, false);
  CHECK(dce4.writes().size() == writes);

  // An ATOM BIOS on an R500 chip: the legacy register location.
  RegisterModel r520("r520", 0x10000);
  const AmdRadeonChip r520_chip(Family::R520, flag::kPcie, 0x7100);
  AmdRadeonRegisterAccess access5(r520, r520_chip, time);
  AmdRadeonBiosScratch scratch5(access5, true);
  scratch5.output_lock(true);
  CHECK(r520.peek(kLegacy + 24) == 0x100);
}

void combios() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  const AmdRadeonChip rv280(Family::RV280, flag::kAgp, 0x5960);
  AmdRadeonRegisterAccess access(mmio, rv280, time);
  AmdRadeonBiosScratch scratch(access, false);
  mmio.poke(kLegacy + 0, 0x4000001);
  scratch.initialize();
  CHECK(mmio.peek(kLegacy + 0) == 0x1 && mmio.peek(kLegacy + 24) == 0x40000004 && mmio.peek(kLegacy + 28) == 0x1000);
  CHECK(mmio.wrote_in_order({{kLegacy + 0, 0x1}, {kLegacy + 24, 0x40000004}, {kLegacy + 28, 0x1000}}));
  scratch.output_lock(true);
  CHECK(mmio.peek(kLegacy + 24) == 0x48000004);
  scratch.output_lock(false);
  CHECK(mmio.peek(kLegacy + 24) == 0x40000004);

  // BIOS_4 attached bits.
  scratch.set_connected(device::kCrt1 | device::kLcd1 | device::kDfp1 | device::kCrt2 | device::kDfp2, true);
  CHECK(mmio.peek(kLegacy + 16) == (0x2 | 0x4 | 0x8 | 0x200 | 0x800));
  scratch.set_connected(device::kTv1, true, TvKind::Composite);
  CHECK((mmio.peek(kLegacy + 16) & 0x30) == 0x10);
  scratch.set_connected(device::kTv1, true, TvKind::SVideo);
  CHECK((mmio.peek(kLegacy + 16) & 0x30) == 0x20);
  scratch.set_connected(device::kTv1 | device::kCrt1, false);
  CHECK(mmio.peek(kLegacy + 16) == (0x4 | 0x8 | 0x200 | 0x800));
  scratch.set_connected(device::kCv | device::kDfp3, true);   // not recorded by COMBIOS
  CHECK(mmio.peek(kLegacy + 16) == (0x4 | 0x8 | 0x200 | 0x800));

  // BIOS_5 active bits and BIOS_6 DPMS-on requests; CRTC 2 bits 14:8.
  scratch.set_dpms(device::kLcd1 | device::kCrt1 | device::kTv1 | device::kDfp1 | device::kCrt2 | device::kCv | device::kDfp2, true);
  CHECK((mmio.peek(kLegacy + 20) & 0xff) == (0x1 | 0x2 | 0x4 | 0x8 | 0x20 | 0x40 | 0x80));
  CHECK((mmio.peek(kLegacy + 24) & 0xf00000) == 0xf00000);
  scratch.set_dpms(device::kLcd1, false);
  CHECK((mmio.peek(kLegacy + 20) & 0x1) == 0 && (mmio.peek(kLegacy + 24) & 0x100000) == 0 && (mmio.peek(kLegacy + 24) & 0x200000) != 0);
  scratch.set_crtc(device::kLcd1 | device::kCrt1 | device::kTv1 | device::kDfp1 | device::kCrt2 | device::kCv | device::kDfp2, 1);
  CHECK((mmio.peek(kLegacy + 20) & 0x7f00) == 0x7f00);
  scratch.set_crtc(device::kCrt2, 0);
  CHECK((mmio.peek(kLegacy + 20) & 0x7f00) == (0x7f00 & ~0x1000u));
  CHECK(AmdRadeonBiosScratch::combios_active_bit(device::kDfp3) == 0 && AmdRadeonBiosScratch::combios_active_bit(device::kCv) == 0x40);
  CHECK(mmio.violations().empty());
}

void threads() {
  // Two encoders update their bits at once: every read-modify-write is whole, so no bit is lost.
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  const AmdRadeonChip tahiti(Family::Tahiti, flag::kPcie, 0x6798);
  AmdRadeonRegisterAccess access(mmio, tahiti, time);
  AmdRadeonBiosScratch scratch(access, true);
  std::vector<std::thread> workers;
  const uint32_t devices[] = {device::kDfp1, device::kDfp2, device::kDfp3, device::kDfp4};
  for (uint32_t d : devices) {
    workers.emplace_back([&, d]() {
      for (int i = 0; i < 500; ++i) scratch.set_connected(d, (i & 1) == 0);
      scratch.set_connected(d, true);
    });
  }
  for (std::thread& worker : workers) worker.join();
  CHECK(mmio.peek(kR600 + 12) == (0x8 | 0x80 | 0x200 | 0x400));
  CHECK(mmio.peek(kR600 + 0) == (0x10000 | 0x20000 | 0x200000 | 0x400000));
}

}  // namespace

int main() {
  atom();
  combios();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonScratchTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonScratchTest: all passed\n");
  return 0;
}
