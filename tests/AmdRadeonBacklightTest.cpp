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

// The backlight policy and the ATOM start-up level (RadeonKmsCore/AmdRadeonBacklight) against RadeonKmsCore.Platform.md section 4:
// the option and its default by generation and PowerPC Mac kernels, the Mac backlight type for COMBIOS, the GPU-controls flag for
// ATOM, the Amilo exclusion, the gmux boards and the iMac12 exception; the BIOS_2 level before and after R600 with 0 read as 255, and
// a level written by the encoder read back; four threads writing and reading levels.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void policy() {
  const AmdRadeonChip rv620(Family::RV620, flag::kPcie | flag::kMobility, 0x95c4);
  const AmdRadeonChip rv350(Family::RV350, flag::kMobility, 0x4e50);
  BacklightPolicyInput in;
  // Default: native from R600 on; earlier chips use ACPI video unless the kernel is for PowerPC Macs.
  in.atom = true, in.gpu_controls = true;
  CHECK(backlight_owner(rv620, in) == BacklightOwner::Atom);
  in.atom = false;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::AcpiVideo);
  in.ppc_mac_kernel = true, in.mac_type = MacBacklightType::Ati;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::Legacy);
  in.mac_type = MacBacklightType::Mnca;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::Legacy);
  // A Mac kernel on COMBIOS needs an ati or mnca type.
  in.mac_type = MacBacklightType::Other;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::AcpiVideo);
  in.mac_type = MacBacklightType::Unknown;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::AcpiVideo);
  // The option forces it either way.
  in = BacklightPolicyInput();
  in.option = 1;
  CHECK(backlight_owner(rv350, in) == BacklightOwner::Legacy);
  in.option = 0, in.atom = true, in.gpu_controls = true;
  CHECK(backlight_owner(rv620, in) == BacklightOwner::AcpiVideo);
  // ATOM needs the GPU to control the backlight.
  in.option = -1, in.gpu_controls = false;
  CHECK(backlight_owner(rv620, in) == BacklightOwner::AcpiVideo);
  // The Amilo Xi 2550 is excluded, whatever the option; another board with the same chip is not.
  in.gpu_controls = true, in.option = 1;
  const AmdRadeonChip amilo(Family::RV635, flag::kPcie | flag::kMobility, 0x9583, 0x1734, 0x1107);
  const AmdRadeonChip other(Family::RV635, flag::kPcie | flag::kMobility, 0x9583, 0x1734, 0x1108);
  CHECK(backlight_owner(amilo, in) == BacklightOwner::AcpiVideo && backlight_owner(other, in) == BacklightOwner::Atom);
  // Apple 0x6741: gmux, except on the iMac12 models; another Apple chip is native.
  const AmdRadeonChip gmux(Family::Turks, flag::kPcie | flag::kMobility, 0x6741, 0x106b, 0x00e6);
  const AmdRadeonChip apple_other(Family::Turks, flag::kPcie | flag::kMobility, 0x6740, 0x106b, 0x00e6);
  in.option = -1;
  CHECK(backlight_owner(gmux, in) == BacklightOwner::AppleGmux && backlight_owner(apple_other, in) == BacklightOwner::Atom);
  in.apple_imac12 = true;
  CHECK(backlight_owner(gmux, in) == BacklightOwner::Atom);
  in.apple_imac12 = false, in.option = 0;
  CHECK(backlight_owner(gmux, in) == BacklightOwner::AppleGmux);
}

struct Card {
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonChip chip;
  AmdRadeonRegisterAccess access;
  AmdRadeonBiosScratch scratch;
  Card(Family family, bool atom) : mmio("mmio", 0x20000), chip(family, flag::kPcie | flag::kMobility, 0x1234), access(mmio, chip, time), scratch(access, atom) {}
};

void start_level() {
  // R600 and later: BIOS_2 at 0x172c; 0 there is full brightness.
  Card a(Family::RV620, true);
  CHECK(AmdRadeonBios::scratch_register(a.chip, 2) == 0x172c);
  a.mmio.poke(0x172c, 0xffff00ff);
  CHECK(atom_backlight_start_level(a.scratch) == 255);
  a.mmio.poke(0x172c, 0x00004000);
  CHECK(atom_backlight_start_level(a.scratch) == 0x40);
  a.scratch.set_backlight_level(0x9c);
  CHECK(a.mmio.peek(0x172c) == 0x00009c00 && a.scratch.backlight_level() == 0x9c);
  // Before R600 (an R4xx ATOM board): BIOS_2 at 0x0018.
  Card r(Family::R420, true);
  CHECK(AmdRadeonBios::scratch_register(r.chip, 2) == 0x0018);
  r.mmio.poke(0x0018, 0x1200);
  CHECK(atom_backlight_start_level(r.scratch) == 0x12);
  // COMBIOS boards keep no level in the scratch; nothing is written either.
  Card c(Family::RV350, false);
  c.mmio.poke(0x0018, 0x3300);
  c.scratch.set_backlight_level(0x10);
  CHECK(c.scratch.backlight_level() == 0 && c.mmio.peek(0x0018) == 0x3300 && atom_backlight_start_level(c.scratch) == 255);
}

void threads() {
  // Four threads set levels on one card while the scratch's other bits change under the same lock: no write loses another's bits.
  Card a(Family::RV620, true);
  a.mmio.poke(0x172c, 0);
  std::vector<std::thread> t;
  for (uint32_t i = 0; i < 4; ++i)
    t.emplace_back([&, i] {
      for (uint32_t n = 0; n < 500; ++n) {
        a.scratch.set_backlight_level(static_cast<uint8_t>(i * 50 + 1));
        a.scratch.set_dpms(i < 2 ? 0x1u : 0x2u, (n & 1) != 0);
      }
    });
  for (auto& th : t) th.join();
  const uint8_t level = a.scratch.backlight_level();
  CHECK(level == 1 || level == 51 || level == 101 || level == 151);
  CHECK((a.mmio.peek(0x172c) & ~0xff00u) == 0);   // every thread ended with DPMS on: only the level is left
}

}  // namespace

int main() {
  policy();
  start_level();
  threads();
  if (g_failed) {
    printf("AmdRadeonBacklightTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonBacklightTest: all passed\n");
  return 0;
}
