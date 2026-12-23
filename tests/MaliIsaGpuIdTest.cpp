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

// Host test of GPU_ID decoding and the shader quirk table (src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.*), against the chip
// table and quirk table of docs/Hardware/Arm/MaliShaderIsa.md (sections 1 and 16). The ID values are built from the documented field layouts.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"

using namespace hardware::mali_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t id32(uint32_t major, uint32_t minor, uint32_t rev, uint32_t product, uint32_t vmajor, uint32_t vminor, uint32_t status) {
  return major << 28 | minor << 24 | rev << 20 | product << 16 | vmajor << 12 | vminor << 4 | status;
}
uint64_t id64(uint64_t major, uint64_t minor, uint64_t rev, uint64_t product, uint64_t vmajor, uint64_t vminor, uint64_t status) {
  return major << 56 | minor << 48 | rev << 40 | product << 32 | 0xF0000000ULL | vmajor << 16 | vminor << 8 | status;
}
bool named(const GpuId& id, const char* name) { return strcmp(id.product, name) == 0; }

void test_midgard() {
  // T860 r2p0: product 0x0860, version major 2, minor 0, status 0.
  GpuId id = decode_gpu_id(0x08602000);
  CHECK(id.known_form && id.known_product && id.family == Family::Midgard && id.isa == Isa::Midgard);
  CHECK(id.arch_major == 5 && id.midgard_product == 0x0860 && id.version_major == 2 && id.version_minor == 0 && named(id, "Mali-T860"));
  CHECK(id.product_key == 0x0860 && id.table_arch == 0x50 && id.warp_width == 1 && id.quirks == 0);
  // T760 is product 0x0750 and v5.
  id = decode_gpu_id(0x07500031);
  CHECK(id.arch_major == 5 && named(id, "Mali-T760") && id.version_minor == 3 && id.version_status == 1);
  CHECK(id.quirks == quirk::kNoUpperAlu);
  id = decode_gpu_id(0x06000000);
  CHECK(id.arch_major == 4 && (id.quirks & quirk::kBrokenBlendLoads) && (id.quirks & quirk::kNoUpperAlu) && (id.quirks & quirk::kNoLdTilebuffer));
  id = decode_gpu_id(0x07200000);
  CHECK(id.arch_major == 4 && (id.quirks & quirk::kInterpipeRegAliasing) && (id.quirks & quirk::kNoUpperAlu) && !(id.quirks & quirk::kBrokenBlendLoads));
  id = decode_gpu_id(0x08300000);
  CHECK(id.quirks == quirk::kInterpipeRegAliasing);
  // Not a Midgard product: not a known form.
  id = decode_gpu_id(0x09990000);
  CHECK(!id.known_form && id.family == Family::Unknown);
  id = decode_gpu_id(0);
  CHECK(!id.known_form);
}

void test_bifrost_valhall() {
  GpuId id = decode_gpu_id(id32(6, 0, 0, 0, 0, 1, 0));   // G71 r0p1
  CHECK(id.known_product && named(id, "Mali-G71") && id.family == Family::Bifrost && id.isa == Isa::Bifrost && id.warp_width == 4);
  CHECK(id.table_arch == 0x61);   // Arm's description starts Bifrost at 6.1
  CHECK((id.quirks & quirk::kNoFp32Transcendentals) && (id.quirks & quirk::kLimitedClper) && (id.quirks & quirk::kNoRegisterAllocationField));
  CHECK(!(id.quirks & quirk::kTemporarySwizzleLimits));
  id = decode_gpu_id(id32(6, 2, 2, 1, 0, 0, 0));        // G72
  CHECK(named(id, "Mali-G72") && id.table_arch == 0x62 && !(id.quirks & quirk::kNoFp32Transcendentals) && (id.quirks & quirk::kTemporarySwizzleLimits));
  CHECK((id.quirks & quirk::kLimitedClper));
  id = decode_gpu_id(id32(7, 0, 0, 3, 0, 0, 0));        // G31
  CHECK(named(id, "Mali-G31") && id.warp_width == 8 && (id.quirks & quirk::kLimitedClper) && id.table_arch == 0x70);
  id = decode_gpu_id(id32(7, 2, 0, 2, 1, 0, 0));        // G52 r1p0
  CHECK(named(id, "Mali-G52") && !(id.quirks & quirk::kLimitedClper) && id.version_major == 1 && id.product_key == 0x070202);
  id = decode_gpu_id(id32(7, 4, 0, 2, 0, 0, 0));
  CHECK(named(id, "Mali-G52 r1") && id.table_arch == 0x74);
  id = decode_gpu_id(id32(10, 8, 7, 7, 0, 0, 0));       // G610
  CHECK(named(id, "Mali-G610") && id.family == Family::Valhall && id.isa == Isa::Valhall && id.warp_width == 16 && id.table_arch == 0xA8);
  CHECK((id.quirks & quirk::kLdPkaByteLaneBug) && (id.quirks & quirk::kZeroConstantUsesFau));
  id = decode_gpu_id(id32(10, 12, 4, 4, 0, 0, 0));
  CHECK(named(id, "Mali-G310") && id.table_arch == 0xAC);
  id = decode_gpu_id(id32(12, 8, 0, 0, 0, 0, 0));
  CHECK(named(id, "Mali-G720") && id.family == Family::FifthGeneration && !(id.quirks & quirk::kZeroConstantUsesFau));
  id = decode_gpu_id(id32(14, 8, 1, 1, 0, 0, 0));
  CHECK(named(id, "Mali-G1-Premium") && id.isa == Isa::Valhall);
  // A Valhall-era ID of a product not in the table: the family and instruction set are still known.
  id = decode_gpu_id(id32(11, 9, 0, 9, 0, 0, 0));
  CHECK(id.known_form && !id.known_product && id.family == Family::Valhall && id.table_arch == 0xB9);
  // Architecture 8 does not exist.
  id = decode_gpu_id(id32(8, 0, 0, 0, 0, 0, 0));
  CHECK(!id.known_form);
}

void test_v15() {
  GpuId id = decode_gpu_id(id64(15, 8, 0, 0, 1, 2, 3));
  CHECK(id.known_form && id.known_product && named(id, "Mali-G2-Ultra") && id.family == Family::MaliG2 && id.isa == Isa::V15);
  CHECK(id.arch_minor == 8 && id.version_major == 1 && id.version_minor == 2 && id.version_status == 3 && id.table_arch == 0xF8);
  CHECK(id.product_key == (15u << 16 | 8u << 8 | 0));
  id = decode_gpu_id(id64(15, 14, 0, 3, 0, 0, 0));
  CHECK(named(id, "Mali-G2-Pro") && id.table_arch == 0xFE && (id.quirks & quirk::kLdPkaByteLaneBug));
  id = decode_gpu_id(id64(15, 14, 0, 2, 0, 0, 0));
  CHECK(id.known_form && !id.known_product);
  // A 64-bit form of an architecture this table does not know.
  id = decode_gpu_id(id64(16, 0, 0, 0, 0, 0, 0));
  CHECK(!id.known_form);
}

void test_helpers() {
  CHECK(table_architecture(6, 0) == 0x61 && table_architecture(6, 2) == 0x62 && table_architecture(7, 0) == 0x70);
  CHECK(table_architecture(15, 200) == 0xFF && table_architecture(9, 0) == 0x90);
  CHECK(strcmp(family_name(Family::Bifrost), "Bifrost") == 0 && strcmp(family_name(static_cast<Family>(99)), "unknown") == 0);
}

}  // namespace

int main() {
  test_midgard();
  test_bifrost_valhall();
  test_v15();
  test_helpers();
  if (g_failed) {
    printf("MaliIsaGpuIdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliIsaGpuIdTest: all passed\n");
  return 0;
}
