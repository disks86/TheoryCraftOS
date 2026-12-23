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

// Host test of the A2xx chip catalogue and the generated tables (docs/Hardware/Qualcomm/AdrenoA2xx.md 1, 5, 7, 17 and the Registers and
// PerfCounters companions): the chip IDs of both numberings, the compatible-string and property parsers with malformed input, the per-SoC
// corrections of the register read, the CP_ME_INIT store word and RB_EDRAM_INFO per chip, the MSM parameters, and spot checks of the generated
// register and counter tables against the companions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_catalogue() {
  CHECK_EQ(all_chips().size(), 6);
  const ChipInfo& a200 = chip_info(Model::A200);
  CHECK_EQ(a200.gpu_id, 200);
  CHECK_EQ(a200.gmem_bytes, 256 * 1024);
  CHECK(StringView(a200.pm4_firmware) == "yamato_pm4.fw" && StringView(a200.pfp_firmware) == "yamato_pfp.fw");
  CHECK(a200.a20x && !a200.a225 && !a200.a22x());
  CHECK_EQ(chip_info(Model::A201).gmem_bytes, 128 * 1024);
  const ChipInfo& a220 = chip_info(Model::A220);
  CHECK_EQ(a220.gmem_bytes, 512 * 1024);
  CHECK(StringView(a220.pm4_firmware) == "leia_pm4_470.fw" && StringView(a220.pfp_firmware) == "leia_pfp_470.fw");
  CHECK(!a220.a20x && a220.a22x() && !a220.a225);
  const ChipInfo& a225 = chip_info(Model::A225);
  CHECK(StringView(a225.pm4_firmware) == "a225_pm4.fw" && StringView(a225.pfp_firmware) == "a225_pfp.fw");
  CHECK(a225.a225 && a225.a22x());
  CHECK_EQ(a225.istore_instructions, 1536);
  CHECK_EQ(a225.pixel_start, 768);
  for (const ChipInfo& chip : all_chips()) CHECK(&chip_info(chip.model) == &chip);
  // The store word of CP_ME_INIT dword 11 (7, step 28) and RB_EDRAM_INFO (step 20).
  CHECK_EQ(shader_bases_word(a200), 0x80000180u);
  CHECK_EQ(shader_bases_word(a220), 0x80000180u);
  CHECK_EQ(shader_bases_word(a225), 0x80000300u);
  CHECK_EQ(edram_info_value(chip_info(Model::A201)), 3);
  CHECK_EQ(edram_info_value(a200), 4);
  CHECK_EQ(edram_info_value(a220), 5);
  CHECK_EQ(edram_info_value(a225), 5);
}

void test_device_tree() {
  // Linux's four IDs.
  struct Case {
    const char* compatible;
    uint32_t chip_id;
    Model model;
  };
  static constexpr Case kCases[] = {
      {"amd,imageon-200.0", 0x02000000u, Model::A200}, {"amd,imageon-200.1", 0x02000001u, Model::A201},
      {"qcom,adreno-220.0", 0x02020000u, Model::A220}, {"qcom,adreno-225.6", 0x02020506u, Model::A225},
      {"qcom,adreno-205.0", 0x02000500u, Model::A205}, {"qcom,adreno-02020507", 0x02020507u, Model::A225},
      {"qcom,adreno-200.7", 0x02000007u, Model::A200}, {"qcom,adreno-220.3", 0x02020003u, Model::A220},
  };
  for (const Case& c : kCases) {
    const Optional<uint32_t> id = chip_id_from_compatible(c.compatible);
    CHECK(id.has_value());
    if (!id) continue;
    CHECK_EQ(*id, c.chip_id);
    const Optional<ChipIdentity> chip = identify_device_tree(*id);
    CHECK(chip.has_value() && chip->model == c.model && chip->scheme == IdScheme::DeviceTree && chip->chip_id == c.chip_id);
  }
  // A201 is only patch 1 of rev 200 exactly.
  CHECK(identify_device_tree(0x02000001u)->model == Model::A201);
  CHECK(identify_device_tree(0x02000002u)->model == Model::A200);
  // Not A2xx, or no device-tree ID (A203).
  CHECK(!identify_device_tree(0x03000500u));
  CHECK(!identify_device_tree(0x02000300u));
  CHECK(!identify_device_tree(0x02010000u));
  CHECK(!identify_device_tree(0));
  // Malformed strings: every one is refused, none crashes.
  static constexpr const char* kBad[] = {"qcom,adreno", "qcom,adreno-", "qcom,adreno-22.0", "qcom,adreno-2200.0", "qcom,adreno-220.",
                                         "qcom,adreno-220.256", "qcom,adreno-220.x", "qcom,adreno-0202050", "qcom,adreno-020205066",
                                         "qcom,adreno-0202050g", "amd,imageon", "amd,imageon-200", "amd,imageon-2x0.0", "qcom,adreno-.0",
                                         "qcom,adreno-220.99999999999", "QCOM,ADRENO-220.0", ""};
  for (const char* text : kBad) CHECK(!chip_id_from_compatible(text));
  CHECK_EQ(*chip_id_from_compatible("qcom,adreno-0A0B0C0D"), 0x0A0B0C0Du);
  // The legacy qcom,chipid cell (big-endian).
  const uint8_t cell[4] = {0x02, 0x02, 0x05, 0x06};
  CHECK_EQ(*chip_id_from_property(ConstByteView(cell, 4)), 0x02020506u);
  CHECK(!chip_id_from_property(ConstByteView(cell, 3)));
  CHECK(!chip_id_from_property(ConstByteView()));
  const uint8_t eight[8] = {};
  CHECK(!chip_id_from_property(ConstByteView(eight, 8)));
}

void test_kgsl() {
  // The register read (1): core = PERIPHID1[3:0], major = PERIPHID2[7:4], minor = PATCH_RELEASE[7:0], patch = PATCH_RELEASE[23:16].
  IdRegisters regs;
  regs.periphid1 = 0xFFFFFFF2u;   // other bits ignored
  regs.periphid2 = 0xFFFFFF1Fu;
  regs.patch_release = 0xFF03FF00u;
  CHECK_EQ(kgsl_chip_id(regs, Soc::Unknown), make_chip_id(2, 1, 0, 3));
  // MSM8x60 reads core 0.
  regs = IdRegisters{0x0, 0x10, 0x0};
  CHECK_EQ(kgsl_chip_id(regs, Soc::Msm8x60), make_chip_id(2, 1, 0, 0));
  // QSD8x50 reads patch 0.
  regs = IdRegisters{0x0, 0x20, 0x0};
  CHECK_EQ(kgsl_chip_id(regs, Soc::Qsd8x50), make_chip_id(0, 2, 0, 1));
  // MSM8625 reads minor 0.
  regs = IdRegisters{0x0, 0x10, 0x0};
  CHECK_EQ(kgsl_chip_id(regs, Soc::Msm8625), make_chip_id(0, 1, 1, 0));
  CHECK(identify_kgsl(kgsl_chip_id(regs, Soc::Msm8625))->model == Model::A203);
  // MSM8960 v3 is 2.2.0.6 whatever it reads.
  regs = IdRegisters{0xF, 0xF0, 0xFFFFFFFF};
  CHECK_EQ(kgsl_chip_id(regs, Soc::Msm8960v3), 0x02020006u);
  // The KGSL numbering.
  CHECK(identify_kgsl(make_chip_id(0, 2, 0, 0))->model == Model::A200);
  CHECK(identify_kgsl(make_chip_id(0, 2, 7, 1))->model == Model::A200);
  CHECK(identify_kgsl(make_chip_id(0, 1, 1, 0))->model == Model::A203);
  CHECK(identify_kgsl(make_chip_id(0, 1, 0, 0))->model == Model::A205);
  CHECK(identify_kgsl(make_chip_id(2, 1, 0, 0))->model == Model::A220);
  const Optional<ChipIdentity> a225 = identify_kgsl(make_chip_id(2, 2, 0, 6));
  CHECK(a225 && a225->model == Model::A225 && a225->scheme == IdScheme::Kgsl && !a225->a225_patch5);
  CHECK(StringView(a225->pm4_firmware()) == "a225_pm4.fw");
  const Optional<ChipIdentity> patch5 = identify_kgsl(make_chip_id(2, 2, 0, 5));
  CHECK(patch5 && patch5->a225_patch5 && StringView(patch5->pm4_firmware()) == kA225Patch5Pm4);
  CHECK(StringView(patch5->info().pfp_firmware) == "a225_pfp.fw");
  CHECK(!identify_kgsl(make_chip_id(0, 1, 2, 0)));
  CHECK(!identify_kgsl(make_chip_id(0, 0, 0, 0)));
  CHECK(!identify_kgsl(make_chip_id(3, 0, 0, 0)));
  CHECK(!identify_kgsl(make_chip_id(2, 3, 0, 0)));
}

void test_parameters() {
  const ChipIdentity chip = *identify_device_tree(0x02020506u);
  CHECK_EQ(parameter(chip, Parameter::GpuId), 225);
  CHECK_EQ(parameter(chip, Parameter::ChipId), 0x02020506u);
  CHECK_EQ(parameter(chip, Parameter::GmemSize), 512 * 1024);
  CHECK_EQ(parameter(chip, Parameter::GmemBase), 0x100000);
  CHECK_EQ(parameter(chip, Parameter::MaxFrequency), 200'000'000);
  CHECK_EQ(parameter(chip, Parameter::MaxFrequency, 400'000'000), 400'000'000);
  CHECK_EQ(parameter(*identify_device_tree(0x02000001u), Parameter::GpuId), 201);
}

void test_generated_tables() {
  // Section 5 offsets.
  CHECK_EQ(reg::kRbbmPatchRelease, 0x0001);
  CHECK_EQ(reg::kRbbmCntl, 0x003b);
  CHECK_EQ(reg::kRbbmSoftReset, 0x003c);
  CHECK_EQ(reg::kMhMmuConfig, 0x0040);
  CHECK_EQ(reg::kMhMmuInvalidate, 0x0045);
  CHECK_EQ(reg::kMhMmuMpuEnd, 0x0047);
  CHECK_EQ(reg::kCpPfpUcodeData, 0x00c1);
  CHECK_EQ(reg::kCpRbBase, 0x01c0);
  CHECK_EQ(reg::kCpRbWptr, 0x01c5);
  CHECK_EQ(reg::kCpQueueThresholds, 0x01d5);
  CHECK_EQ(reg::kCpIntAck, 0x01f4);
  CHECK_EQ(reg::kCpMeRamData, 0x01fa);
  CHECK_EQ(reg::kCpDebug, 0x01fc);
  CHECK_EQ(reg::kRbbmReadError, 0x03b3);
  CHECK_EQ(reg::kMasterIntSignal, 0x03b7);
  CHECK_EQ(reg::kRbbmPeriphid1, 0x03f9);
  CHECK_EQ(reg::kRbbmPeriphid2, 0x03fa);
  CHECK_EQ(reg::kCpIb1Base, 0x0458);
  CHECK_EQ(reg::kCpScratchReg2, 0x057a);
  CHECK_EQ(reg::kRbbmStatus, 0x05d0);
  CHECK_EQ(reg::kMhArbiterConfig, 0x0a40);
  CHECK_EQ(reg::kMhClntIntfCtrlConfig1, 0x0a54);
  CHECK_EQ(reg::kSqFlowControl, 0x0d01);
  CHECK_EQ(reg::kRbEdramInfo, 0x0f02);
  CHECK_EQ(reg::kSqPsProgram, 0x21f6);
  CHECK_EQ(reg::kSqVsProgram, 0x21f7);
  CHECK_EQ(reg::byte(reg::kRbbmStatus), 0x1740);
  // Fields.
  CHECK_EQ(reg::kCpRbCntl_NoUpdate.mask(), 1u << 27);
  CHECK_EQ(reg::kCpRbCntl_Bufsz.place(12) | reg::kCpRbCntl_Blksz.place(2) | reg::kCpRbCntl_NoUpdate.place(1), 0x0800020Cu);
  CHECK_EQ(reg::kMasterIntSignal_MhIntStat.mask(), 1u << 5);
  CHECK_EQ(reg::kMasterIntSignal_RbbmIntStat.mask(), 1u << 31);
  CHECK_EQ(reg::vsc_pipe_config(7), 0x0c06 + 21);
  CHECK_EQ(reg::kVscPipeConfigCount, 8);
  CHECK_EQ(reg::e::a2xx_rb_edram_mode::kColorDepth, 4);
  // Names ascend (two offsets carry two names each: GRAS_DEBUG_CNTL/PA_SU_DEBUG_CNTL, GRAS_DEBUG_DATA/PA_SU_DEBUG_DATA).
  CHECK_EQ(reg::kRegisterNameCount, 371);
  for (uint32_t i = 1; i < reg::kRegisterNameCount; ++i) CHECK(reg::kRegisterNames[i - 1].offset <= reg::kRegisterNames[i].offset);
  // Dump ranges are well formed and ascend.
  for (const reg::Range& r : reg::kDumpA225) CHECK(r.first <= r.last);
  // Perf counter groups.
  CHECK_EQ(perf::kGroupCount, 13);
  CHECK(StringView(perf::kGroups[0].name) == "CP");
  const perf::Group& rbbm = perf::kGroups[11];
  CHECK(StringView(rbbm.name) == "RBBM" && rbbm.counter_count == 2);
  CHECK_EQ(rbbm.counters[0].select, reg::kRbbmPerfcounter0Select);
  CHECK_EQ(rbbm.counters[1].lo, reg::kRbbmPerfcounter1Lo);
  for (const perf::Group& group : perf::kGroups) {
    CHECK(group.counter_count > 0 && group.countable_count > 0);
    for (uint32_t i = 1; i < group.countable_count; ++i) CHECK(group.countables[i - 1].value < group.countables[i].value);
  }
}

}  // namespace

int main() {
  test_catalogue();
  test_device_tree();
  test_kgsl();
  test_parameters();
  test_generated_tables();
  if (g_failed) {
    printf("AdrenoA2xxChipTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxChipTest: all passed\n");
  return 0;
}
