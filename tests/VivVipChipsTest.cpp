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

// Host test of the VIP NPU chip database and the per-chip decisions (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips), against
// the values the documents state in prose (VipNpu.md 1.1, 1.3, 10.4, 11.11, 16.3; VipNpu.Chips.md), which the generated table must agree with.
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipChips.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

const VivVipChipEntry& row(const char* id) {
  for (const VivVipChipEntry& entry : kChipTable)
    if (strcmp(entry.id, id) == 0) return entry;
  printf("no row %s\n", id);
  ++g_failed;
  return kChipTable[0];
}

VivVipChip described(const char* id) {
  VivVipChip chip;
  const ChipStatus status = describe_entry(row(id), &chip);
  CHECK(status == ChipStatus::Npu);
  return chip;
}

void test_table_against_prose() {
  CHECK_EQ(kChipTableCount, 21);
  CHECK_EQ(kChipValueCount, 61);
  CHECK_EQ(kChipFeatureCount, 254);
  // 1.3: the two tested chips.
  const VivVipChipEntry& a311d = row("C7");
  CHECK_EQ(a311d.model, 0x8000);
  CHECK_EQ(a311d.revision, 0x7120);
  CHECK_EQ(a311d.product_id, 0x45080009);
  CHECK_EQ(a311d.customer_id, 0x88);
  CHECK_EQ(a311d.nn_cores, 8);
  CHECK_EQ(a311d.tp_cores, 4);
  CHECK_EQ(a311d.vip_sram_bytes, 512 * 1024);
  CHECK_EQ(a311d.zrl_bits, 5);
  CHECK_EQ(a311d.accum_buffer_depth, 64);
  CHECK_EQ(a311d.input_buffer_depth, 12);
  CHECK(!a311d.float_post_mult && !a311d.tp_bfloat16);
  CHECK_EQ(a311d.nn_version, 7);
  const VivVipChipEntry& imx = row("C10");
  CHECK_EQ(imx.revision, 0x8002);
  CHECK_EQ(imx.eco_id, 0x6000000);
  CHECK_EQ(imx.customer_id, 0x9F);
  CHECK_EQ(imx.nn_cores, 6);
  CHECK_EQ(imx.tp_cores, 3);
  CHECK_EQ(imx.vip_sram_bytes, 256 * 1024);
  CHECK_EQ(imx.zrl_bits, 8);
  CHECK_EQ(imx.accum_buffer_depth, 32);
  CHECK_EQ(imx.input_buffer_depth, 9);
  CHECK_EQ(imx.nn_version, 8);
  // 1.1: the A523 (C19): 6 NN cores, 2 TP cores, 512 KiB.
  const VivVipChipEntry& a523 = row("C19");
  CHECK_EQ(a523.model, 0x9000);
  CHECK_EQ(a523.revision, 0x9003);
  CHECK_EQ(a523.customer_id, 0x10000016);
  CHECK_EQ(a523.nn_cores, 6);
  CHECK_EQ(a523.tp_cores, 2);
  CHECK_EQ(a523.vip_sram_bytes, 512 * 1024);
  // Chips.md: C1 stores 512 bytes; C8 has 4348 KiB of AXI SRAM.
  CHECK_EQ(row("C1").vip_sram_bytes, 0x200);
  CHECK_EQ(row("C8").axi_sram_bytes, 4348 * 1024);
  // Every entry: the NN version agrees with the bits it is derived from, no entry is formal, every NPU has NN cores.
  for (const VivVipChipEntry& entry : kChipTable) {
    const uint32_t derived = entry.has(ChipFeature::NnXydp0) ? 8 : entry.has(ChipFeature::VipV7) ? 7 : 6;
    CHECK_EQ(entry.nn_version, derived);
    CHECK(!entry.formal_release);
    CHECK(entry.nn_cores > 0);
    CHECK(entry.value(ChipValue::DdrKernelBurstSize) == 64 || entry.value(ChipValue::DdrKernelBurstSize) == 256);
    CHECK(entry.value_known(ChipValue::DdrKernelBurstSize));
    CHECK_EQ(entry.value(ChipValue::TPEnginePwlLUTCount), 1024);
  }
  // "?" is absent, not 0: AIGM_MAX_SIZE is absent on C5 and present (0) on C1.
  CHECK(!row("C5").value_known(ChipValue::AigmMaxSize));
  CHECK(row("C1").value_known(ChipValue::AigmMaxSize));
  CHECK(!row("C5").feature_known(ChipFeature::DepthtospaceSameXyFix));
  CHECK(row("C1").feature_known(ChipFeature::DepthtospaceSameXyFix) && row("C1").has(ChipFeature::DepthtospaceSameXyFix));
  // A value above 32 rows uses the high mask: VIRTUAL_ADDRESS_BITS (the last row) is 32 everywhere.
  for (const VivVipChipEntry& entry : kChipTable) {
    CHECK(entry.value_known(ChipValue::VirtualAddressBits));
    CHECK_EQ(entry.value(ChipValue::VirtualAddressBits), 32);
  }
  // Names line up with the enums.
  CHECK(strcmp(kChipValueNames[static_cast<uint32_t>(ChipValue::NnKernelXSize)], "NN_KERNEL_X_SIZE") == 0);
  CHECK(strcmp(kChipFeatureNames[static_cast<uint32_t>(ChipFeature::NnXydp0)], "NN_XYDP0") == 0);
  CHECK(strcmp(kChipFeatureNames[kChipFeatureCount - 1], "ZRL_8BIT") == 0);
}

void test_lookup() {
  // Exact five-tuple (rule 2 with an equal revision).
  CHECK(find_chip_entry(0x8000, 0x7120, 0x45080009, 0x0, 0x88) == &row("C7"));
  CHECK(find_chip_entry(0x8000, 0x8002, 0x5080009, 0x6000000, 0x9F) == &row("C10"));
  CHECK(find_chip_entry(0x8000, 0x8002, 0x5080009, 0x6000000, 0xA0) == &row("C11"));
  // C2 and C3 differ in the ECO id only.
  CHECK(find_chip_entry(0x8000, 0x6205, 0x80003, 0x0, 0x15) == &row("C2"));
  CHECK(find_chip_entry(0x8000, 0x6205, 0x80003, 0x1, 0x15) == &row("C3"));
  // Rule 2: the revision masked with 0xFFF0.
  CHECK(find_chip_entry(0x8000, 0x712F, 0x45080009, 0x0, 0x88) == &row("C7"));
  CHECK(find_chip_entry(0x8000, 0x7130, 0x45080009, 0x0, 0x88) == nullptr);
  // Any other field different: no entry.
  CHECK(find_chip_entry(0x8000, 0x7120, 0x45080008, 0x0, 0x88) == nullptr);
  CHECK(find_chip_entry(0x8000, 0x7120, 0x45080009, 0x1, 0x88) == nullptr);
  CHECK(find_chip_entry(0x8000, 0x7120, 0x45080009, 0x0, 0x89) == nullptr);
  CHECK(find_chip_entry(0x9000, 0x7120, 0x45080009, 0x0, 0x88) == nullptr);
  // describe_chip: model 0, unknown, an NPU.
  VivVipChip chip;
  CHECK(describe_chip(0, 0x7120, 0x45080009, 0, 0x88, &chip) == ChipStatus::NoCore);
  CHECK(describe_chip(0x2000, 0x5108, 0, 0, 0, &chip) == ChipStatus::NotInDatabase);
  CHECK(describe_chip(0x8000, 0x7120, 0x45080009, 0, 0x88, &chip) == ChipStatus::Npu);
  CHECK(chip.entry == &row("C7"));
  // An entry without NN cores, and an NN v6 entry (none in the table: made here).
  VivVipChipEntry gpu = row("C7");
  gpu.nn_cores = 0;
  CHECK(describe_entry(gpu, &chip) == ChipStatus::NotAnNpu);
  VivVipChipEntry v6 = row("C7");
  v6.nn_version = 6;
  CHECK(describe_entry(v6, &chip) == ChipStatus::NnV6);
  CHECK(strcmp(chip_status_name(ChipStatus::NnV6), "NN v6 not supported") == 0);
}

void test_decisions() {
  // 10.4: the vendor generator's GL_NN_CONFIG for the three chips the document works out.
  CHECK_EQ(described("C7").nn_config, 0x10);
  CHECK_EQ(described("C10").nn_config, 0x50);
  CHECK_EQ(described("C19").nn_config, 0x40);
  // The 0x7120 customer 0x80/0x92 exception: never SMALL_BATCH.
  VivVipChipEntry excepted = row("C7");
  excepted.customer_id = 0x80;
  CHECK_EQ(vendor_nn_config(excepted), 0x00);
  excepted.customer_id = 0x92;
  CHECK_EQ(vendor_nn_config(excepted), 0x00);
  // C5 and C6 lack NN_ZDP3 (and ZDP6): DISABLE_ZDPN.
  CHECK_EQ(described("C5").nn_config & kNnConfigDisableZdpn, kNnConfigDisableZdpn);
  // Coefficient formats and descriptor sizes (11.11): 192 bytes on C4, C15, C17 to C21.
  for (const VivVipChipEntry& entry : kChipTable) {
    VivVipChip chip;
    CHECK(describe_entry(entry, &chip) == ChipStatus::Npu);
    const char* ext[] = {"C4", "C15", "C17", "C18", "C19", "C20", "C21"};
    bool expect_ext = false;
    for (const char* id : ext) expect_ext |= strcmp(entry.id, id) == 0;
    CHECK_EQ(chip.nn_descriptor_bytes, expect_ext ? 192 : 128);
    CHECK(chip.coefficients == (entry.nn_version == 8 ? CoefficientFormat::VariableLength : CoefficientFormat::ZeroRunLength));
    // 16.3: every model 0x7000 and 0x8000 entry (C1 to C11) gets the vendor flop resets; the 0x9000 entries do not.
    CHECK_EQ(chip.vendor_flop_reset, entry.model != 0x9000);
    // Stored NN and TP jobs only for the i.MX 8M Plus (C10, C11).
    CHECK_EQ(chip.vendor_nn_tp_flop_reset, strcmp(entry.id, "C10") == 0 || strcmp(entry.id, "C11") == 0);
    // The v8 header holds 9 cores: C16, C18, C20 have 12.
    const bool twelve = strcmp(entry.id, "C16") == 0 || strcmp(entry.id, "C18") == 0 || strcmp(entry.id, "C20") == 0;
    CHECK_EQ(chip.coefficient_header_fits, !twelve);
    if (twelve) CHECK_EQ(chip.nn_cores, 12);
    // 7.3: register 0x090 bit 6 is set without platform AXI SRAM on every NPU; with it only on C6 (no HI_REORDER_FIX).
    CHECK(chip.reorder_fix_bit_without_axi_sram);
    CHECK_EQ(chip.reorder_fix_bit_with_axi_sram, strcmp(entry.id, "C6") == 0);
    // C1 to C4 are also GPUs (COMPUTE_ONLY = 0).
    const bool gpu = strcmp(entry.id, "C1") == 0 || strcmp(entry.id, "C2") == 0 || strcmp(entry.id, "C3") == 0 || strcmp(entry.id, "C4") == 0;
    CHECK_EQ(chip.also_gpu, gpu);
    // No entry has customer 0x85.
    CHECK(!chip.shifted_instruction_address);
    CHECK(chip.kernel_max == 11 || chip.kernel_max == 15);
  }
  // 11.2: the A311D has 4-bit input offsets, the i.MX 8M Plus 5-bit ones; C5 and C6 have 3.
  CHECK_EQ(described("C7").offset_bits, 4);
  CHECK_EQ(described("C10").offset_bits, 5);
  CHECK_EQ(described("C5").offset_bits, 3);
  // 11.1: NN_KERNEL_X_SIZE 11 on the A311D, 15 on the i.MX 8M Plus.
  CHECK_EQ(described("C7").kernel_max, 11);
  CHECK_EQ(described("C10").kernel_max, 15);
  // Flop-reset customer list (16.3).
  CHECK(on_flop_reset_customer_list(0x9F) && on_flop_reset_customer_list(0x15) && on_flop_reset_customer_list(0xB5));
  CHECK(!on_flop_reset_customer_list(0x13) && !on_flop_reset_customer_list(0x10000016));
}

}  // namespace

int main() {
  test_table_against_prose();
  test_lookup();
  test_decisions();
  if (g_failed) {
    printf("VivVipChipsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipChipsTest: all passed\n");
  return 0;
}
