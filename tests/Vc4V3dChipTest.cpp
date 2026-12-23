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

// Vc4V3dChip: the compatible strings, the DMA windows of section 4 with their bounds, and identification from IDENT0..2 (a register model with a
// real BCM2837's identity, a wrong magic, a V3D 3.x, a dead block that reads all-ones).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// IDENT1 of a BCM2835/7 (section 5): VPM 12 KiB (0 encodes 16; the field is 12 here), 16 semaphores, 2 TMUs and 4 QPUs per slice, 3 slices, rev 1.
constexpr uint32_t kIdent1Pi = (0xcu << 28) | (16u << 16) | (2u << 12) | (4u << 8) | (3u << 4) | 1u;

void compatibles() {
  CHECK(variant_from_compatible("brcm,bcm2835-v3d").value_or(Variant::Cygnus) == Variant::Bcm283x);
  CHECK(variant_from_compatible("brcm,cygnus-v3d").value_or(Variant::Bcm283x) == Variant::Cygnus);
  CHECK(!variant_from_compatible("brcm,2711-v3d"));
  CHECK(!variant_from_compatible("brcm,bcm2835-v3"));
  CHECK(!variant_from_compatible(""));
  CHECK(expected_version(Variant::Bcm283x) == 21 && expected_version(Variant::Cygnus) == 26);
}

void windows() {
  const Optional<DmaWindow> pi1 = dma_window(vc4_display::Chip::Bcm2835);
  CHECK(pi1 && pi1->bus_offset == 0x40000000 && pi1->bytes == 0x20000000);
  const Optional<DmaWindow> pi3 = dma_window(vc4_display::Chip::Bcm2837);
  CHECK(pi3 && pi3->bus_offset == 0xC0000000 && pi3->bytes == 0x3f000000);
  CHECK(dma_window(vc4_display::Chip::Cygnus).has_value());
  CHECK(!dma_window(vc4_display::Chip::Bcm2711));
  CHECK(!dma_window(vc4_display::Chip::Bcm2712C0));

  // Translation, and its edges: the last byte of the window, one past it, empty ranges, the 32-bit limit.
  CHECK(bus_address(*pi3, 0x1000, 4096).value_or(0) == 0xC0001000);
  CHECK(bus_address(*pi3, 0x3f000000 - 16, 16).value_or(0) == 0xC0000000 + 0x3f000000 - 16);
  CHECK(!bus_address(*pi3, 0x3f000000 - 16, 17));
  CHECK(!bus_address(*pi3, 0x3f000000, 1));
  CHECK(!bus_address(*pi3, 0, 0));
  CHECK(!bus_address(*pi3, ~uint64_t{0}, 2));
  CHECK(physical_address(*pi3, 0xC0001000, 64).value_or(1) == 0x1000);
  CHECK(!physical_address(*pi3, 0xBFFFFFFF, 1));
  CHECK(!physical_address(*pi3, 0xFF000000, 1));   // past the 1008 MiB window
  CHECK(physical_address(*pi1, 0x40000000, 0x20000000).value_or(1) == 0);
  CHECK(!physical_address(*pi1, 0x40000000, 0x20000001));
  // A window that reaches the top of the 32-bit space: an address must still fit 32 bits.
  const DmaWindow top{0x80000000, 0x80000000};
  CHECK(bus_address(top, 0x7fffffff, 1).value_or(0) == 0xffffffff);
  CHECK(!bus_address(top, 0x7fffffff, 2));
  const DmaWindow wide{0x80000000, uint64_t{1} << 32};
  CHECK(!bus_address(wide, 0x80000000, 1));   // inside the window, beyond what 32 bits address
}

void identity() {
  IdentifyError error = IdentifyError::WrongVersion;
  Optional<Identity> id = decode_identity(reg::kIdent0Value, kIdent1Pi, 0x1234, &error);
  CHECK(id && error == IdentifyError::None);
  if (id) {
    CHECK(id->technology == 2 && id->revision == 1 && id->version == 21);
    CHECK(id->slices == 3 && id->qpus_per_slice == 4 && id->tmus_per_slice == 2 && id->semaphores == 16 && id->vpm_kib == 12);
    CHECK(id->ident2 == 0x1234);
  }
  // V3D 2.6 (Cygnus).
  id = decode_identity(reg::kIdent0Value, (kIdent1Pi & ~0xfu) | 6, 0, &error);
  CHECK(id && id->version == 26);
  // Not V3D.
  CHECK(!decode_identity(0x02443357, kIdent1Pi, 0, &error) && error == IdentifyError::WrongIdent0);
  // A 2.x that is neither 2.1 nor 2.6.
  CHECK(!decode_identity(reg::kIdent0Value, (kIdent1Pi & ~0xfu) | 2, 0, &error) && error == IdentifyError::WrongVersion);
  // V3D 3.x keeps "V3D" in IDENT0 but not this technology version: the magic check rejects it.
  CHECK(!decode_identity(0x03443356, kIdent1Pi, 0, &error) && error == IdentifyError::WrongIdent0);
  CHECK(!decode_identity(0, 0, 0, nullptr));
  CHECK(identify_error_name(IdentifyError::None)[0] != '?' && identify_error_name(IdentifyError::WrongIdent0)[0] != '?');

  RegisterModel v3d("v3d", 0x1000);
  v3d.define(reg::kIdent0).reset_value(reg::kIdent0Value).read_only();
  v3d.define(reg::kIdent1).reset_value(kIdent1Pi).read_only();
  v3d.define(reg::kIdent2).reset_value(0x00000111).read_only();
  id = read_identity(v3d, &error);
  CHECK(id && id->version == 21 && id->ident2 == 0x111);
  CHECK(v3d.read_count(reg::kIdent0) == 1 && v3d.write_count() == 0);
  // Powered off: all-ones.
  v3d.set_dead(true);
  CHECK(!read_identity(v3d, &error) && error == IdentifyError::WrongIdent0);
  CHECK(v3d.violations().empty());
}

}  // namespace

int main() {
  compatibles();
  windows();
  identity();
  if (g_failed) return 1;
  printf("Vc4V3dChipTest: all passed\n");
  return 0;
}
