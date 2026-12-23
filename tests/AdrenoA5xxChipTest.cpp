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

// Host test of the A5xx chip catalogue (docs/Hardware/Qualcomm/AdrenoA5xx.md 1, 7, 9, 15, 16) and spot checks of the four generated tables
// against the companions: chip IDs and quirks, the compatible and property parsers with malformed input, speed bins and the fast rate, the highest
// bank bit, register offsets and fields, enums, packets and formats.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

void test_catalogue() {
  CHECK_EQ(kChipCount, 8);
  CHECK(find_chip(0x05030002) == &chip(ChipKind::A530));
  CHECK(find_chip(0x05030004) == &chip(ChipKind::A530));
  CHECK(find_chip(0x05030003) == nullptr);
  CHECK(find_chip(0x05040001) == &chip(ChipKind::A540));
  CHECK(find_chip(0x05000500) == &chip(ChipKind::A505));
  CHECK(find_chip(0x05010000) == &chip(ChipKind::A510));
  CHECK(find_chip(0) == nullptr);
  for (const ChipInfo& c : kChips) {
    for (uint8_t i = 0; i < c.chip_id_count; ++i) CHECK(find_chip(c.chip_ids[i]) == &c);
    CHECK(StringView(chip_name(c.kind)).size() == 4);
    // Only A530 and A540 have a GPMU (and so the GPMU-switched power domains).
    CHECK(c.has_gpmu() == (c.kind == ChipKind::A530 || c.kind == ChipKind::A540));
    CHECK_EQ(c.autosuspend_ms, c.kind == ChipKind::A505 ? 66 : 250);
    CHECK_EQ(c.rings, c.kind == ChipKind::A510 ? 1 : 4);
  }
  CHECK(StringView(chip_name(ChipKind::A512)) == "A512");
  CHECK(StringView(chip_name(static_cast<ChipKind>(99))) == "A5xx");
  // Quirks (16) and the chip conditions of section 7.
  CHECK(chip(ChipKind::A530).has(quirk::kFaultDetectMask) && chip(ChipKind::A530).has(quirk::kStatEvent));
  CHECK(!chip(ChipKind::A540).has(quirk::kFaultDetectMask));
  CHECK(chip(ChipKind::A510).has(quirk::kCcuContextDoneFix) && chip(ChipKind::A510).has(quirk::kVbifFifoReset));
  CHECK(chip(ChipKind::A530).has(quirk::kVbifFifoReset) && !chip(ChipKind::A540).has(quirk::kVbifFifoReset));
  for (ChipKind k : {ChipKind::A505, ChipKind::A506, ChipKind::A508, ChipKind::A509, ChipKind::A512, ChipKind::A540})
    CHECK(chip(k).has(quirk::kLmLoadKillDisable));
  CHECK(!chip(ChipKind::A510).has(quirk::kLmLoadKillDisable) && !chip(ChipKind::A530).has(quirk::kLmLoadKillDisable));
  for (ChipKind k : {ChipKind::A509, ChipKind::A512, ChipKind::A540}) CHECK(chip(k).has(quirk::kGateOffWrreq));
  CHECK(chip(ChipKind::A506).has(quirk::kCpzRetention));
  CHECK_EQ(chip(ChipKind::A505).gating_instances(), 1);
  CHECK_EQ(chip(ChipKind::A509).gating_instances(), 2);
  CHECK_EQ(chip(ChipKind::A540).gating_instances(), 4);
  CHECK_EQ(chip(ChipKind::A510).vbif_xin_mask, 0x7);
  CHECK_EQ(chip(ChipKind::A512).vbif_xin_mask, 0xF);
  CHECK_EQ(chip(ChipKind::A530).cp_queues.merciu_size, 0x40);
  CHECK_EQ(chip(ChipKind::A510).cp_queues.merciu_size, 0x20);
  CHECK_EQ(chip(ChipKind::A530).gmem_bytes, 1024 * 1024);
  CHECK(StringView(chip(ChipKind::A540).gpmu_firmware) == "a540_gpmu.fw2");
  CHECK(chip(ChipKind::A505).zap_image == nullptr && chip(ChipKind::A510).zap_image == nullptr);
}

void test_identification() {
  CHECK(chip_id_from_compatible("qcom,adreno-530.2").value_or(0) == 0x05030002);
  CHECK(chip_id_from_compatible("qcom,adreno-540.1").value_or(0) == 0x05040001);
  CHECK(chip_id_from_compatible("qcom,adreno-510.255").value_or(0) == 0x050100ff);
  CHECK(chip_id_from_compatible("qcom,adreno-05030004").value_or(0) == 0x05030004);
  CHECK(chip_id_from_compatible("qcom,adreno-0503000A").value_or(0) == 0x0503000a);
  // Malformed.
  CHECK(!chip_id_from_compatible("qcom,adreno").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-530").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-530.").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-530.256").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-530.2x").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-5a0.2").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-0503000g").has_value());
  CHECK(!chip_id_from_compatible("qcom,adreno-0503000").has_value());
  CHECK(!chip_id_from_compatible("amd,adreno-530.2").has_value());
  const uint8_t prop[] = {0x05, 0x03, 0x00, 0x02};
  CHECK(chip_id_from_property(ConstByteView(prop, 4)).value_or(0) == 0x05030002);
  CHECK(!chip_id_from_property(ConstByteView(prop, 3)).has_value());
  CHECK(!chip_id_from_property(ConstByteView()).has_value());
  CHECK_EQ(chip_patch_level(0x05040001), 1);
  // Every truncated prefix of a valid compatible is refused; every single-bit flip either is refused or still names a well-formed ID (a flipped
  // digit is another valid number), and never reads past the string.
  for (const char* valid : {"qcom,adreno-530.2", "qcom,adreno-05030004"}) {
    char copy[32] = {};
    const size_t length = StringView(valid).size();
    for (size_t i = 0; i < length; ++i) copy[i] = valid[i];
    for (size_t n = 0; n < length; ++n) CHECK(!chip_id_from_compatible(StringView(copy, n)).has_value());
    for (size_t i = 0; i < length; ++i) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        copy[i] = static_cast<char>(copy[i] ^ (1u << bit));
        const Optional<uint32_t> id = chip_id_from_compatible(StringView(copy, length));
        if (i < 12) CHECK(!id.has_value());   // the "qcom,adreno-" prefix must match exactly
        copy[i] = static_cast<char>(copy[i] ^ (1u << bit));
      }
    }
  }
  // The property: every bit pattern of the right length is a chip ID; every other length is refused.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    uint8_t flipped[4] = {0x05, 0x03, 0x00, 0x02};
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (0x80u >> (bit % 8)));
    CHECK(chip_id_from_property(ConstByteView(flipped, 4)).value_or(0) == (0x05030002u ^ (0x80000000u >> bit)));
  }
}

void test_operating_points() {
  CHECK_EQ(speed_bin_mask(false, 3), 0x80);
  CHECK_EQ(speed_bin_mask(true, 0), 1);
  CHECK_EQ(speed_bin_mask(true, 3), 8);
  CHECK_EQ(speed_bin_mask(true, 40), 0);
  const OperatingPoint opps[] = {
      {624000000, 900000, 0, 0, 0x1, true},
      {560000000, 850000, 0, 0, 0x3, true},
      {510000000, 800000, 0, 0, 0, false},
      {670000000, 950000, 0, 0, 0x4, true},
  };
  const ArrayView<const OperatingPoint> view(opps, 4);
  CHECK(fast_rate(view, speed_bin_mask(true, 0)).value_or(OperatingPoint{}).hz == 624000000);
  CHECK(fast_rate(view, speed_bin_mask(true, 1)).value_or(OperatingPoint{}).hz == 560000000);
  CHECK(fast_rate(view, speed_bin_mask(true, 2)).value_or(OperatingPoint{}).hz == 670000000);
  CHECK(fast_rate(view, speed_bin_mask(false, 0)).value_or(OperatingPoint{}).hz == 510000000);
  CHECK(!fast_rate(ArrayView<const OperatingPoint>(), 1).has_value());
  const OperatingPoint only_binned[] = {{624000000, 900000, 0, 0, 0x1, true}};
  CHECK(!fast_rate(ArrayView<const OperatingPoint>(only_binned, 1), 0x80).has_value());
  CHECK_EQ(millivolts_at(view, 1, 624000000), 900);
  CHECK_EQ(millivolts_at(view, 2, 624000000), 0);   // not enabled for bin 1
  CHECK_EQ(millivolts_at(view, 1, 600000000), 0);
}

void test_highest_bank_bit() {
  CHECK_EQ(soc_highest_bank_bit("qcom,msm8996"), 15);
  CHECK_EQ(soc_highest_bank_bit("qcom,sdm660"), 14);
  CHECK_EQ(soc_highest_bank_bit("qcom,msm8976"), 0);
  CHECK_EQ(soc_highest_bank_bit("qcom,msm8996x"), 0);
  CHECK(highest_bank_bit("qcom,msm8998", 0).value_or(0) == 15);
  CHECK(highest_bank_bit("qcom,msm8998", 14).value_or(0) == 14);   // SMEM wins
  CHECK(highest_bank_bit("qcom,msm8998", 17).value_or(0) == 15);   // out of range: the table
  CHECK(highest_bank_bit("qcom,msm8976", 16).value_or(0) == 16);
  CHECK(!highest_bank_bit("qcom,msm8976", 0).has_value());         // A510 without SMEM: refused
  CHECK(!highest_bank_bit("vendor,unknown", 12).has_value());
}

void test_tables() {
  // Registers (offsets from AdrenoA5xx.Registers.md and the main document).
  CHECK_EQ(reg::kCpRbBase, 0x0800);
  CHECK_EQ(reg::kCpRbCntl, 0x0802);
  CHECK_EQ(reg::kCpPfpMeCntl, 0x0832);
  CHECK_EQ(reg::kCpInterruptStatus, 0x0b18);
  CHECK_EQ(reg::kRbbmInt0Status, 0x04e1);
  CHECK_EQ(reg::kRbbmInt0Mask, 0x0038);
  CHECK_EQ(reg::kRbbmIntClearCmd, 0x0037);
  CHECK_EQ(reg::kRbbmSecvidTrustCntl, 0xf400);
  CHECK_EQ(reg::kGpmuGeneral0, 0xa8e0);
  CHECK_EQ(reg::kVbifXinHaltCtrl1, 0x3081);
  CHECK_EQ(reg::kTpl1ModeCntl, 0x0f02);
  CHECK_EQ(reg::kRbModeCntl, 0x0cc6);
  CHECK_EQ(reg::kUcheDbgEcoCntl2, 0x0e8f);
  CHECK_EQ(reg::kCpProtectReg, 0x0880);
  CHECK_EQ(reg::byte(reg::kRbbmStatus), 0x04f5 * 4);
  CHECK(reg::kUcheTrapBase64 && reg::kUcheTrapLog64);
  CHECK_EQ(reg::kVfdFetchArrayStride, 4);
  CHECK_EQ(reg::kVfdFetchArrayCount, 32);
  CHECK_EQ(reg::at(reg::kCpScratchReg, 1, 4), 0x0b7c);
  CHECK_EQ(reg::kRbModeCntl_Highestbankbit.shift, 1);
  CHECK_EQ(reg::kRbModeCntl_Highestbankbit.bits, 2);
  CHECK_EQ(reg::kTpl1ModeCntl_Highestbankbit.shift, 7);
  CHECK_EQ(reg::kHlsqDbgEcoCntl_Lmloadkilldis.shift, 18);
  CHECK_EQ(reg::kRegisterCount > 1000, 1);
  CHECK_EQ(reg::a5xx_tex_const::kDwords, 12);
  // Enums and counter groups.
  CHECK_EQ(enums::a5xx_sp_perfcounter_select::kPerfSpAluWorkingCycles, 1);
  CHECK_EQ(enums::a5xx_cp_perfcounter_select::kPerfCpAlwaysCount, 0);
  CHECK_EQ(kPerfCounterGroupCount, 15);
  // Packets.
  CHECK_EQ(op::kCpMeInit, 0x48);
  CHECK_EQ(op::kCpSetProtectedMode, 0x5f);
  CHECK_EQ(op::kCpSetSecureMode, 0x66);
  CHECK_EQ(op::kCpIndirectBufferPfe, 0x3f);
  CHECK_EQ(op::kCpContextSwitchYield, 0x6b);
  CHECK_EQ(op::kCpPreemptEnableGlobal, 0x69);
  CHECK_EQ(op::kCpYieldEnable, 0x1c);
  CHECK_EQ(packet::cp_cond_reg_exec::kPayloadDwords, 3);
  CHECK_EQ(packet::cp_cond_reg_exec::kDword1_Dwords.bits, 24);
  // Formats.
  CHECK(kFormatCount > 100);
  uint32_t named = 0;
  for (uint32_t i = 0; i < kFormatCount; ++i) named += kFormats[i].name != nullptr && kFormats[i].name[0] != 0;
  CHECK_EQ(named, kFormatCount);
}

}  // namespace

int main() {
  test_catalogue();
  test_identification();
  test_operating_points();
  test_highest_bank_bit();
  test_tables();
  if (g_failed) {
    printf("AdrenoA5xxChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxChipTest: all passed\n");
  return 0;
}
