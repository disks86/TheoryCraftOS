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

// Host test of the chip tables and decoders of the GFX6 / GFX7 unit (docs/Hardware/AMD/SouthernSeaIslands.md sections 1 to 4, 7.6, 9.7)
// and of the generated tables (PCI IDs, product names, register constants).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_identify() {
  Identity id;
  CHECK(identify(0x1002, 0x6798, 0, &id));   // Tahiti XT
  CHECK(id.chip == Chip::Tahiti);
  CHECK(identify(0x1002, 0x6810, 0x81, &id));
  CHECK(id.chip == Chip::Pitcairn);
  CHECK_EQ(id.revision, 0x81);
  CHECK(identify(0x1002, 0x6820, 0, &id));
  CHECK(id.chip == Chip::CapeVerde);
  CHECK(id.mobile);
  CHECK(identify(0x1002, 0x6600, 0, &id));
  CHECK(id.chip == Chip::Oland);
  CHECK(identify(0x1002, 0x6660, 0, &id));
  CHECK(id.chip == Chip::Hainan);
  CHECK(identify(0x1002, 0x665C, 0, &id));
  CHECK(id.chip == Chip::Bonaire);
  CHECK(identify(0x1002, 0x67B0, 0, &id));
  CHECK(id.chip == Chip::Hawaii);
  CHECK(identify(0x1002, 0x1304, 0, &id));
  CHECK(id.chip == Chip::Kaveri);
  CHECK(identify(0x1002, 0x9830, 0, &id));
  CHECK(id.chip == Chip::Kabini);
  CHECK(identify(0x1002, 0x9850, 0, &id));
  CHECK(id.chip == Chip::Mullins);
  // Failure paths: another vendor, an unknown device, the IDs on either side of the table.
  CHECK(!identify(0x10DE, 0x6798, 0, &id));
  CHECK(!identify(0x1002, 0x0000, 0, &id));
  CHECK(!identify(0x1002, 0xFFFF, 0, &id));
  CHECK(!identify(0x1002, 0x7300, 0, &id));   // Fiji is not ours
  // Every generated ID identifies as itself.
  for (const PciId& entry : kPciIds) {
    Identity e;
    CHECK(identify(0x1002, entry.device, 0, &e));
    CHECK(e.chip == entry.chip);
    CHECK_EQ(e.device, entry.device);
  }
  CHECK_EQ(kPciIdCount, 151);
}

void test_chip_info() {
  const ChipInfo& tahiti = chip_info(Chip::Tahiti);
  CHECK(tahiti.generation == Generation::Gfx6);
  CHECK(strcmp(tahiti.firmware, "tahiti") == 0);
  CHECK(strcmp(chip_info(Chip::CapeVerde).firmware, "verde") == 0);
  CHECK(strcmp(chip_info(Chip::CapeVerde).legacy_firmware, "VERDE") == 0);
  CHECK_EQ(tahiti.geometry.tile_pipes, 12);
  CHECK_EQ(tahiti.geometry.gb_addr_config, 0x12011003);
  CHECK(!has_display(chip_info(Chip::Hainan)));
  CHECK(!has_uvd(chip_info(Chip::Hainan)));
  CHECK(!has_vce(chip_info(Chip::Oland)));
  CHECK(has_uvd(chip_info(Chip::Oland)));
  CHECK_EQ(chip_info(Chip::Oland).crtcs, 2);
  CHECK_EQ(chip_info(Chip::Kaveri).mec_count, 2);
  CHECK_EQ(chip_info(Chip::Bonaire).mec_count, 1);
  CHECK_EQ(chip_info(Chip::Pitcairn).mec_count, 0);
  CHECK(chip_info(Chip::Kabini).apu);
  CHECK(!chip_info(Chip::Hawaii).apu);
  CHECK_EQ(chip_info(Chip::Hawaii).geometry.shader_engines, 4);
  CHECK_EQ(chip_info(Chip::Hawaii).geometry.cus_per_sh, 11);
  CHECK_EQ(chip_info(Chip::Hainan).geometry.gb_addr_config, 0x02010001);
  CHECK_EQ(chip_info(Chip::CapeVerde).geometry.sc_back_end_fifo, 0x40);
  CHECK_EQ(chip_info(Chip::Tahiti).geometry.sc_back_end_fifo, 0x100);
  CHECK_EQ(chip_info(Chip::Kaveri).geometry.gs_vertex_table_depth, 16);
  CHECK_EQ(chip_info(Chip::Bonaire).geometry.gs_vertex_table_depth, 32);
  CHECK_EQ(rb_bits_per_sh(chip_info(Chip::Tahiti)), 2);
  CHECK_EQ(rb_bits_per_sh(chip_info(Chip::Hawaii)), 4);
  CHECK_EQ(rb_bits_per_sh(chip_info(Chip::Kabini)), 1);
  CHECK_EQ(rb_slot_width(chip_info(Chip::Hawaii)), 4);
  CHECK_EQ(rb_slot_width(chip_info(Chip::Bonaire)), 2);
  // An out-of-range chip falls back to a valid row instead of reading past the table.
  CHECK(chip_info(Chip::Count).chip == Chip::Tahiti);
  CHECK(chip_info(static_cast<Chip>(200)).chip == Chip::Tahiti);
  CHECK_EQ(register_bar(Generation::Gfx6), 2);
  CHECK_EQ(register_bar(Generation::Gfx7), 5);
  CHECK_EQ(doorbell_bar(Generation::Gfx7), 2);
  CHECK(doorbell_bar(Generation::Gfx6) < 0);
}

void test_revisions() {
  CHECK_EQ(internal_revision(0x20000000), 2);
  CHECK_EQ(internal_revision(0xF0000000), 15);
  CHECK_EQ(external_revision(Chip::Tahiti, 0x6798, 0), 1);
  CHECK_EQ(external_revision(Chip::Tahiti, 0x6798, 1), 5);
  CHECK_EQ(external_revision(Chip::Tahiti, 0x6798, 2), 6);
  CHECK_EQ(external_revision(Chip::Pitcairn, 0x6810, 1), 21);
  CHECK_EQ(external_revision(Chip::CapeVerde, 0x6820, 0), 40);
  CHECK_EQ(external_revision(Chip::Oland, 0x6600, 3), 60);
  CHECK_EQ(external_revision(Chip::Hainan, 0x6660, 3), 70);
  CHECK_EQ(external_revision(Chip::Bonaire, 0x6649, 1), 0x15);
  CHECK_EQ(external_revision(Chip::Hawaii, 0x67B0, 4), 0x28);
  CHECK_EQ(external_revision(Chip::Kaveri, 0x1312, 0), 0x41);
  CHECK_EQ(external_revision(Chip::Kaveri, 0x1304, 0), 0x1);
  CHECK_EQ(external_revision(Chip::Kabini, 0x9830, 0), 0x81);
  CHECK_EQ(external_revision(Chip::Kabini, 0x9830, 1), 0x82);
  CHECK_EQ(external_revision(Chip::Kabini, 0x9830, 2), 0x85);
  CHECK_EQ(external_revision(Chip::Kabini, 0x9830, 7), 0);
  CHECK_EQ(external_revision(Chip::Mullins, 0x9850, 1), 0xA2);
  CHECK_EQ(external_revision(Chip::Count, 0, 0), 0);
  // Product names: every generated entry resolves to itself; an unknown pair has none.
  for (const ProductName& entry : kProductNames) CHECK(product_name(entry.device, entry.revision) != nullptr);
  CHECK(product_name(0x0001, 0x00) == nullptr);
}

void test_memory() {
  MemoryInfo m = decode_mc_seq_misc0(0x50000300 | (0x2u << 12));
  CHECK(m.type == MemoryType::Gddr5);
  CHECK_EQ(m.vendor, 3);
  CHECK_EQ(m.revision, 2);
  CHECK(!m.si58);
  CHECK(decode_mc_seq_misc0(0xB0000000).type == MemoryType::Ddr3);
  CHECK(decode_mc_seq_misc0(0x10000000).type == MemoryType::Unknown);
  CHECK(decode_mc_seq_misc0(0x58000000).si58);
  CHECK(decode_mc_seq_misc0(0x58000000).type == MemoryType::Gddr5);
  CHECK_EQ(vram_bytes(Generation::Gfx6, 3072), 3072ull << 20);
  CHECK_EQ(vram_bytes(Generation::Gfx6, 0x0C000C00), 0xC00ull << 20);   // both halves: low half
  CHECK_EQ(vram_bytes(Generation::Gfx6, 0x10000), 0x10000ull << 20);    // high half only: as read
  CHECK_EQ(vram_bytes(Generation::Gfx7, 0x0C000C00), 0x0C000C00ull << 20);
  const FbRange fb = decode_fb_location(0x00FF0000);
  CHECK_EQ(fb.start, 0);
  CHECK_EQ(fb.end, (0xFFull << 24) | 0xFFFFFF);
  CHECK_EQ(apu_vram_physical(0x100), 0x100ull << 22);
  CHECK_EQ(channel_count(0x0000), 1);
  CHECK_EQ(channel_count(0x3000), 8);
  CHECK_EQ(channel_count(0x4000), 3);
  CHECK_EQ(channel_count(0x7000), 12);
  CHECK_EQ(channel_count(0x8000), 16);
  CHECK_EQ(channel_count(0x9000), 0);
  CHECK_EQ(channel_count(0xF000), 0);
  CHECK_EQ(channel_bits(Generation::Gfx6, 1u << 8), 64);
  CHECK_EQ(channel_bits(Generation::Gfx6, 0), 32);
  CHECK_EQ(channel_bits(Generation::Gfx6, (1u << 11) | (1u << 8)), 16);
  CHECK_EQ(channel_bits(Generation::Gfx7, (1u << 11) | (1u << 8)), 64);
  CHECK_EQ(row_size_kib(0 << 6), 1);
  CHECK_EQ(row_size_kib(1 << 6), 2);
  CHECK_EQ(row_size_kib(2 << 6), 4);
  CHECK_EQ(row_size_kib(3 << 6), 4);   // capped
  CHECK_EQ(row_size_code(0), 0);
  CHECK_EQ(row_size_code(1 << 6), 1);
  CHECK_EQ(row_size_code(3 << 6), 2);
  CHECK_EQ(gb_addr_config(chip_info(Chip::Tahiti), 0), 0x02011003);
  CHECK_EQ(gb_addr_config(chip_info(Chip::Tahiti), 2 << 6), 0x22011003);
  CHECK_EQ(gb_addr_config(chip_info(Chip::Hainan), 1 << 6), 0x12010001);
}

void test_generated_registers() {
  CHECK_EQ(reg::gfx6::kGrbmStatus, 0x8010);
  CHECK_EQ(reg::gfx7::kGrbmStatus, 0x8010);
  CHECK_EQ(reg::gfx6::kConfigMemsize, 0x5428);
  CHECK_EQ(reg::gfx6::kMcSeqMisc0, 0x2A00);
  CHECK_EQ(reg::gfx6::kSmcIndIndex0, 0x200);
}

}  // namespace

int main() {
  test_identify();
  test_chip_info();
  test_revisions();
  test_memory();
  test_generated_registers();
  if (g_failed) {
    printf("AmdSiChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiChipTest: all passed\n");
  return 0;
}
