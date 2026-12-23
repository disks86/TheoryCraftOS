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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"

namespace hardware::adreno_gmu {
namespace {

using namespace tables;

// Clock-gating triples (section 15.4). A6xx from Linux's catalog; A7xx and A8xx from KGSL's per-chip lists, as the document advises (the X285
// and A850 families, which KGSL does not list, take the gen8_2_x triple).
constexpr CgcTriple kCgcA612{0x22, 0x11, 0x55};
constexpr CgcTriple kCgcA615{0x222, 0x111, 0x555};
constexpr CgcTriple kCgc20202{0x20202, 0x10111, 0x5555};
constexpr CgcTriple kCgc20200{0x20200, 0x10111, 0x5555};
constexpr CgcTriple kCgc20000{0x20000, 0x10111, 0x5555};
constexpr CgcTriple kCgc20222{0x20222, 0x10111, 0x5555};
constexpr CgcTriple kCgcGen8_2{0x02220000, 0x110111, 0x55555};

// BCM sets (section 15.2): SH0, MC0 and the fixed ACV with its performance-mode flag.
constexpr BcmSet bcms(uint32_t sh0_width, uint32_t perfmode, uint32_t threshold) {
  return BcmSet{{{"SH0", sh0_width, false, 0}, {"MC0", 4, false, 0}, {"ACV", 0, true, perfmode}}, 3, threshold};
}

// CLX and limits tables (section 10.9). data = migration time | rating << 16 | phases << 22 | path << 28 | extra << 29.
constexpr uint32_t clx_data(uint32_t rating, uint32_t phases, uint32_t path, uint32_t extra) {
  return (rating << 16) | (phases << 22) | (path << 28) | (extra << 29);
}
constexpr ClxTable kClxX285{
    {{clx_data(60, 11, 0, 1), 0, 0, 1, 0, 100}, {clx_data(60, 3, 1, 1), 0, 0, 1, 0, 100}},
    {{0, 0, 1, 12, 5, 18000}, {0, 1, 1, 18, 2000, 6000}, {1, 0, 1, 6, 3, 66000}, {1, 1, 0, 6, 3, 18000}},
    4};
constexpr ClxTable kClxA840{
    {{clx_data(60, 5, 1, 1), 0, 0, 1, 0, 100}, {clx_data(60, 1, 1, 1), 0, 0, 1, 0, 50}},
    {{0, 0, 1, 12, 5, 6000}, {0, 1, 1, 9, 2000, 6000}, {1, 0, 1, 7, 3, 30000}, {1, 1, 0, 7, 3, 6000}},
    4};
static_assert(clx_data(60, 11, 0, 1) == 0x22fc0000 && clx_data(60, 3, 1, 1) == 0x30fc0000);
static_assert(clx_data(60, 5, 1, 1) == 0x317c0000 && clx_data(60, 1, 1, 1) == 0x307c0000);

constexpr uint32_t kA8xxSecure = kFlagSecureInit;

// Section 1.1, in match order: the SoC-limited entries of a chip id precede its generic entry.
constexpr ChipInfo kCatalog[] = {
    {.chip_id = 0x06010000, .chip = Chip::A610, .name = "A610", .family = Family::A6xxGen1, .power = PowerControl::Wrapper, .sqe_firmware = "a630_sqe.fw",
     .zap_firmware = "a610_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA612Hwcg, .gbif = &kA640Gbif, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06010200, .chip = Chip::A612, .name = "A612", .family = Family::A6xxGen1, .power = PowerControl::Rgmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a612_rgmu.bin", .cgc = kCgcA612, .clock_gating = &kA612Hwcg, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06010500, .chip = Chip::A615, .name = "A615", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a630_gmu.bin", .zap_firmware = "a615_zap.mdt", .cgc = kCgcA615, .clock_gating = &kA615Hwcg, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06010800, .soc = "qcom,sm7150", .chip = Chip::A618, .name = "A618", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu,
     .sqe_firmware = "a630_sqe.fw", .gmu_firmware = "a630_gmu.bin", .zap_firmware = "a615_zap.mbn", .cgc = kCgcA615, .clock_gating = &kA615Hwcg,
     .fixed_bandwidth = &kBandwidthA618},
    {.chip_id = 0x06010800, .chip = Chip::A618, .name = "A618", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a630_gmu.bin", .cgc = kCgcA615, .fixed_bandwidth = &kBandwidthA618},
    {.chip_id = 0x06010900, .soc = "qcom,sm4350", .chip = Chip::A619, .name = "A619", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu,
     .sqe_firmware = "a630_sqe.fw", .gmu_firmware = "a619_gmu.bin", .zap_firmware = "a615_zap.mdt", .cgc = kCgcA615, .clock_gating = &kA615Hwcg,
     .fixed_bandwidth = &kBandwidthA619},
    {.chip_id = 0x06010901, .soc = "qcom,sm6375", .chip = Chip::A619, .name = "A619", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu,
     .sqe_firmware = "a630_sqe.fw", .gmu_firmware = "a619_gmu.bin", .zap_firmware = "a615_zap.mdt", .cgc = kCgcA615, .clock_gating = &kA615Hwcg,
     .fixed_bandwidth = &kBandwidthA619},
    {.chip_id = 0x06010900, .chip = Chip::A619, .name = "A619", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a619_gmu.bin", .zap_firmware = "a615_zap.mdt", .cgc = kCgcA615, .clock_gating = &kA615Hwcg, .fixed_bandwidth = &kBandwidthA619},
    {.chip_id = 0x06020100, .chip = Chip::A621, .name = "A621", .family = Family::A6xxGen3, .power = PowerControl::Gmu, .sqe_firmware = "a650_sqe.fw",
     .gmu_firmware = "a621_gmu.bin", .zap_firmware = "a620_zap.mbn", .cgc = kCgc20200, .clock_gating = &kA620Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06020300, .chip = Chip::A623, .name = "A623", .family = Family::A6xxGen3, .power = PowerControl::Gmu, .sqe_firmware = "a650_sqe.fw",
     .gmu_firmware = "a623_gmu.bin", .cgc = kCgc20200, .bcms = bcms(16, 1u << 3, 0), .clock_gating = &kA690Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06030001, .chip = Chip::A630, .name = "A630", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a630_gmu.bin", .zap_firmware = "a630_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA630Hwcg, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06030002, .chip = Chip::A630, .name = "A630", .family = Family::A6xxGen1, .power = PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a630_gmu.bin", .zap_firmware = "a630_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA630Hwcg, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x06030500, .chip = Chip::Adreno7c3, .name = "Adreno 7c3", .family = Family::A6xxGen4, .power = PowerControl::Gmu, .sqe_firmware = "a660_sqe.fw",
     .gmu_firmware = "a660_gmu.bin", .zap_firmware = "a660_zap.mbn", .cgc = kCgc20202, .clock_gating = &kA660Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidth7c3},
    {.chip_id = 0x06040001, .chip = Chip::A640, .name = "A640", .family = Family::A6xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a640_gmu.bin", .zap_firmware = "a640_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA640Hwcg, .fixed_bandwidth = &kBandwidthA640},
    {.chip_id = 0x06050002, .chip = Chip::A650, .name = "A650", .family = Family::A6xxGen3, .power = PowerControl::Gmu, .sqe_firmware = "a650_sqe.fw",
     .gmu_firmware = "a650_gmu.bin", .zap_firmware = "a650_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA650Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidthA650},
    {.chip_id = 0x06060001, .chip = Chip::A660, .name = "A660", .family = Family::A6xxGen4, .power = PowerControl::Gmu, .sqe_firmware = "a660_sqe.fw",
     .gmu_firmware = "a660_gmu.bin", .zap_firmware = "a660_zap.mdt", .cgc = kCgc20000, .clock_gating = &kA660Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidthA660},
    {.chip_id = 0x06060300, .chip = Chip::A663, .name = "A663", .family = Family::A6xxGen4, .power = PowerControl::Gmu, .sqe_firmware = "a660_sqe.fw",
     .gmu_firmware = "a663_gmu.bin", .cgc = kCgc20200, .clock_gating = &kA690Hwcg, .gbif = &kA640Gbif, .fixed_bandwidth = &kBandwidthA663},
    {.chip_id = 0x06080001, .chip = Chip::A680, .name = "A680", .family = Family::A6xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "a630_sqe.fw",
     .gmu_firmware = "a640_gmu.bin", .zap_firmware = "a640_zap.mdt", .cgc = kCgc20202, .clock_gating = &kA640Hwcg, .fixed_bandwidth = &kBandwidthA640},
    {.chip_id = 0x06090000, .chip = Chip::A690, .name = "A690", .family = Family::A6xxGen4, .power = PowerControl::Gmu, .sqe_firmware = "a660_sqe.fw",
     .gmu_firmware = "a660_gmu.bin", .zap_firmware = "a690_zap.mdt", .cgc = kCgc20200, .clock_gating = &kA690Hwcg, .gbif = &kA640Gbif,
     .fixed_bandwidth = &kBandwidthA690},
    {.chip_id = 0x07000200, .chip = Chip::A702, .name = "A702", .family = Family::A6xxGen1, .power = PowerControl::Wrapper, .sqe_firmware = "a702_sqe.fw",
     .zap_firmware = "a702_zap.mbn", .cgc = kCgc20202, .clock_gating = &kA702Hwcg, .gbif = &kA640Gbif, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x07000400, .chip = Chip::A702, .name = "A702", .family = Family::A6xxGen1, .power = PowerControl::Wrapper, .sqe_firmware = "a702_sqe.fw",
     .zap_firmware = "a702_zap.mbn", .cgc = kCgc20202, .clock_gating = &kA702Hwcg, .gbif = &kA640Gbif, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x07030001, .chip = Chip::A730, .name = "A730", .family = Family::A7xxGen1, .power = PowerControl::Gmu, .sqe_firmware = "a730_sqe.fw",
     .gmu_firmware = "gmu_gen70000.bin", .zap_firmware = "a730_zap.mdt", .cgc = kCgc20000, .clock_gating = &kA730Hwcg, .gbif = &kA640Gbif,
     .power_up = &kA7xxPwrupReglist, .dynamic = &kA7xxDynPwrupReglist, .fixed_bandwidth = &kBandwidthA730},
    {.chip_id = 0x43020100, .chip = Chip::A722, .name = "A722", .family = Family::A7xxGen1, .power = PowerControl::Gmu,
     .sqe_firmware = "qcom/gen71700_sqe.fw", .gmu_firmware = "qcom/gen71700_gmu.bin", .gmu_chip_id = 0x07110000, .cgc = kCgc20000,
     .bcms = bcms(16, 1u << 3, 16500000), .clock_gating = &kA730Hwcg, .gbif = &kA640Gbif, .power_up = &kA7xxPwrupReglist,
     .dynamic = &kA7xxDynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x43030c00, .chip = Chip::Gen71500, .name = "gen71500", .family = Family::A7xxGen2, .power = PowerControl::Gmu,
     .sqe_firmware = "gen71500_sqe.fw", .gmu_firmware = "gen71500_gmu.bin", .gmu_chip_id = 0x070f0000, .cgc = kCgc20222,
     .bcms = bcms(16, 1u << 3, 16500000), .clock_gating = &kA740Hwcg, .gbif = &kA640Gbif, .power_up = &kA7xxPwrupReglist,
     .dynamic = &kA7xxDynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x43050a01, .chip = Chip::A740, .name = "A740", .family = Family::A7xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "a740_sqe.fw",
     .gmu_firmware = "gmu_gen70200.bin", .zap_firmware = "a740_zap.mdt", .gmu_chip_id = 0x07020100, .flags = kFlagRayTracingAlways, .cgc = kCgc20202,
     .bcms = bcms(16, 1u << 3, 16500000), .clock_gating = &kA740Hwcg, .gbif = &kA640Gbif, .power_up = &kA7xxPwrupReglist,
     .dynamic = &kA7xxDynPwrupReglist, .fixed_bandwidth = &kBandwidthA740},
    {.chip_id = 0x43050c01, .chip = Chip::X185, .name = "X185", .family = Family::A7xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "gen70500_sqe.fw",
     .gmu_firmware = "gen70500_gmu.bin", .gmu_chip_id = 0x07050001, .flags = kFlagIfpc, .cgc = kCgc20202, .bcms = bcms(16, 1u << 3, 16500000),
     .clock_gating = &kA740Hwcg, .gbif = &kA640Gbif, .power_up = &kA7xxPwrupReglist, .ifpc = &kA750IfpcReglist, .dynamic = &kA7xxDynPwrupReglist,
     .fixed_bandwidth = &kBandwidthA740},
    {.chip_id = 0x43051401, .chip = Chip::A750, .name = "A750", .family = Family::A7xxGen3, .power = PowerControl::Gmu, .sqe_firmware = "gen70900_sqe.fw",
     .gmu_firmware = "gmu_gen70900.bin", .zap_firmware = "gen70900_zap.mbn", .gmu_chip_id = 0x07090100,
     .flags = kFlagIfpc | kFlagSecureInit | kFlagWfiConfig, .cgc = kCgc20222, .bcms = bcms(16, 1u << 2, 10687500), .gbif = &kA640Gbif,
     .power_up = &kA7xxPwrupReglist, .ifpc = &kA750IfpcReglist, .dynamic = &kA7xxDynPwrupReglist, .fixed_bandwidth = &kBandwidthA740},
    {.chip_id = 0x44010000, .chip = Chip::A810, .name = "A810", .family = Family::A8xxGen1, .power = PowerControl::Gmu, .sqe_firmware = "gen80300_sqe.fw",
     .gmu_firmware = "gen80300_gmu.bin", .zap_firmware = "gen80300_zap.mbn", .gmu_chip_id = 0x08030000, .max_slices = 1,
     .flags = kFlagIfpc | kA8xxSecure, .cgc = kCgc20000, .bcms = bcms(16, 1u << 2, 10687500), .gbif = &kA840Gbif, .power_up = &kA810PwrupReglist,
     .ifpc = &kA810IfpcReglist, .dynamic = &kA810DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44050001, .chip = Chip::A830, .name = "A830", .family = Family::A8xxGen1, .power = PowerControl::Gmu, .sqe_firmware = "gen80000_sqe.fw",
     .gmu_firmware = "gen80000_gmu.bin", .aqe_firmware = "gen80000_aqe.fw", .gmu_chip_id = 0x08000100, .max_slices = 3,
     .flags = kFlagIfpc | kA8xxSecure, .cgc = kCgc20000, .bcms = bcms(16, 1u << 2, 10687500), .gbif = &kA840Gbif, .power_up = &kA830PwrupReglist,
     .ifpc = &kA830IfpcReglist, .dynamic = &kA830DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44060000, .chip = Chip::X285Family, .name = "X285 family", .family = Family::A8xxGen2, .power = PowerControl::Gmu,
     .sqe_firmware = "gen80100_sqe.fw", .gmu_firmware = "gen80100_gmu.bin", .aqe_firmware = "gen80100_aqe.fw", .gmu_chip_id = 0x080a0000, .max_slices = 3,
     .flags = kFlagSoftFuse | kA8xxSecure, .cgc = kCgcGen8_2, .bcms = bcms(16, 1u << 2, 16500000), .gbif = &kA840Gbif, .power_up = &kA840PwrupReglist,
     .ifpc = &kA840IfpcReglist, .dynamic = &kX285DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44070001, .chip = Chip::X285, .name = "X285", .family = Family::A8xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "gen80100_sqe.fw",
     .gmu_firmware = "gen80100_gmu.bin", .aqe_firmware = "gen80100_aqe.fw", .gmu_chip_id = 0x08010100, .max_slices = 4,
     .flags = kFlagSoftFuse | kA8xxSecure, .cgc = kCgcGen8_2, .bcms = bcms(16, 1u << 2, 16500000), .clx = &kClxX285, .gbif = &kA840Gbif,
     .power_up = &kA840PwrupReglist, .ifpc = &kA840IfpcReglist, .dynamic = &kX285DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44050a01, .chip = Chip::A840, .name = "A840", .family = Family::A8xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "gen80200_sqe.fw",
     .gmu_firmware = "gen80200_gmu.bin", .aqe_firmware = "gen80200_aqe.fw", .gmu_chip_id = 0x08020100, .max_slices = 3,
     .flags = kFlagIfpc | kA8xxSecure, .cgc = kCgcGen8_2, .bcms = bcms(16, 1u << 2, 10687500), .clx = &kClxA840, .gbif = &kA840Gbif,
     .power_up = &kA840PwrupReglist, .ifpc = &kA840IfpcReglist, .dynamic = &kA840DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44041400, .chip = Chip::A845, .name = "A845", .family = Family::A8xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "gen81100_sqe.fw",
     .gmu_firmware = "gen81400_gmu.bin", .aqe_firmware = "gen81100_aqe.fw", .gmu_chip_id = 0x080e0000, .max_slices = 3, .thin_memory_config = 14,
     .flags = kFlagIfpc | kA8xxSecure, .cgc = kCgcGen8_2, .bcms = bcms(32, 1u << 2, 16500000), .gbif = &kA850Gbif, .power_up = &kA850PwrupReglist,
     .ifpc = &kA850IfpcReglist, .dynamic = &kA850DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
    {.chip_id = 0x44051401, .chip = Chip::A850, .name = "A850", .family = Family::A8xxGen2, .power = PowerControl::Gmu, .sqe_firmware = "gen81100_sqe.fw",
     .gmu_firmware = "gen81100_gmu.bin", .aqe_firmware = "gen81100_aqe.fw", .gmu_chip_id = 0x080b0100, .max_slices = 3, .thin_memory_config = 14,
     .flags = kFlagIfpc | kA8xxSecure, .cgc = kCgcGen8_2, .bcms = bcms(32, 1u << 2, 16500000), .gbif = &kA850Gbif, .power_up = &kA850PwrupReglist,
     .ifpc = &kA850IfpcReglist, .dynamic = &kA850DynPwrupReglist, .fixed_bandwidth = &kBandwidthDefault},
};

// Lower-case hex digit value, or 16.
constexpr uint32_t hex_digit(char c) {
  const uint32_t d = static_cast<uint32_t>(c - '0');
  const uint32_t l = static_cast<uint32_t>((c | 0x20) - 'a');
  return d < 10 ? d : (l < 6 ? l + 10 : 16);
}

constexpr StringView kAdrenoPrefix = "qcom,adreno-";

// "NNN.N" or "xNNN.N" with decimal digits (the version pattern of the GMU binding).
bool gmu_version(StringView text) {
  uint64_t at = text.starts_with('x') ? 1 : 0;
  if (text.size() != at + 5) return false;
  const auto digit = [&](uint64_t i) { return static_cast<uint32_t>(static_cast<uint32_t>(text[i] - '0') < 10); };
  const bool ok = (static_cast<uint32_t>(text[at + 3] == '.') & digit(at) & digit(at + 1) & digit(at + 2) & digit(at + 4)) != 0;
  return ok && (at == 1 || static_cast<uint32_t>(text[0] - '6') < 3);   // [6-8]NN.N or xNNN.N
}

}  // namespace

ArrayView<const ChipInfo> chip_catalog() { return kCatalog; }

const ChipInfo* find_chip(uint32_t chip_id, ArrayView<const StringView> machine) {
  for (const ChipInfo& entry : kCatalog) {
    if (entry.chip_id != chip_id) continue;
    if (!entry.soc) return &entry;
    for (const StringView& compatible : machine) {
      if (compatible.equals(entry.soc)) return &entry;
    }
  }
  return nullptr;   // (an unknown chip is an ordinary answer for a probe)
}

bool chip_id_from_compatible(StringView compatible, uint32_t* chip_id) {
  if (!compatible.starts_with(kAdrenoPrefix)) return false;
  const StringView rest = compatible.without_prefix(kAdrenoPrefix.size());
  if (rest.size() == 8) {   // qcom,adreno-%08x
    uint32_t value = 0;
    for (char c : rest) {
      const uint32_t d = hex_digit(c);
      if (d >= 16) return false;
      value = (value << 4) | d;
    }
    *chip_id = value;
    return true;
  }
  // qcom,adreno-XYZ.W: three decimal digits, a dot, then the patch level (one or two decimal digits).
  if (rest.size() < 5 || rest.size() > 6 || rest[3] != '.') return false;
  uint32_t digits[3];
  for (uint32_t i = 0; i < 3; ++i) {
    digits[i] = static_cast<uint32_t>(rest[i] - '0');
    if (digits[i] >= 10) return false;
  }
  uint64_t patch = 0;
  if (!rest.without_prefix(4).parse_uint(&patch) || patch > 0xff) return false;
  *chip_id = (digits[0] << 24) | (digits[1] << 16) | (digits[2] << 8) | static_cast<uint32_t>(patch);
  return true;
}

bool chip_id_from_property(ConstByteView property, uint32_t* chip_id) {
  if (property.size() != 4) [[unlikely]] return false;
  *chip_id = (uint32_t{property[0]} << 24) | (uint32_t{property[1]} << 16) | (uint32_t{property[2]} << 8) | property[3];
  return true;
}

GmuNodeKind gmu_node_kind(StringView compatible) {
  if (compatible.equals("qcom,adreno-gmu-wrapper")) return GmuNodeKind::Wrapper;
  if (compatible.equals("qcom,adreno-gmu")) return GmuNodeKind::Gmu;
  if (compatible.equals("qcom,adreno-rgmu") || compatible.equals("qcom,gpu-rgmu")) return GmuNodeKind::Rgmu;
  if (compatible.starts_with("qcom,adreno-rgmu-")) return gmu_version(compatible.without_prefix(17)) ? GmuNodeKind::Rgmu : GmuNodeKind::None;
  if (compatible.starts_with("qcom,adreno-gmu-")) return gmu_version(compatible.without_prefix(16)) ? GmuNodeKind::Gmu : GmuNodeKind::None;
  return GmuNodeKind::None;
}

PowerControl power_control(const ChipInfo& chip, GmuNodeKind node) { return node == GmuNodeKind::Wrapper ? PowerControl::Wrapper : chip.power; }

uint32_t gmu_chip_id(const ChipInfo& chip) { return chip.gmu_chip_id ? chip.gmu_chip_id : derive_gmu_chip_id(chip.chip_id); }

Generation generation(const ChipInfo& chip) {
  constexpr Generation kByFamily[] = {Generation::A6xx, Generation::A6xx, Generation::A6xx, Generation::A6xx, Generation::A7xx,
                                      Generation::A7xx, Generation::A7xx, Generation::A8xx, Generation::A8xx};
  return kByFamily[static_cast<uint32_t>(chip.family)];
}

bool is_a610_family(const ChipInfo& chip) { return chip.chip == Chip::A610 || chip.chip == Chip::A612 || chip.chip == Chip::A702; }
bool is_a615_family(const ChipInfo& chip) { return chip.chip == Chip::A618 || chip.chip == Chip::A619; }
bool is_a630_family(const ChipInfo& chip) { return chip.power == PowerControl::LegacyGmu; }
bool is_a640_family(const ChipInfo& chip) { return chip.family == Family::A6xxGen2; }
bool is_a650_family(const ChipInfo& chip) { return chip.family == Family::A6xxGen3 || chip.family == Family::A6xxGen4; }
bool is_a660_family(const ChipInfo& chip) { return chip.family == Family::A6xxGen4; }
bool is_a740_family(const ChipInfo& chip) { return chip.family == Family::A7xxGen2 || chip.family == Family::A7xxGen3; }
bool is_a750_family(const ChipInfo& chip) { return chip.family == Family::A7xxGen3; }
bool is_a850_family(const ChipInfo& chip) { return chip.chip == Chip::A845 || chip.chip == Chip::A850; }

bool has_extended_rscc_tcs(const ChipInfo& chip) {
  return is_a740_family(chip) || chip.chip == Chip::A722 || generation(chip) == Generation::A8xx;
}
bool has_a740_rscc_sequencer(const ChipInfo& chip) { return is_a740_family(chip) || chip.chip == Chip::A722; }
uint32_t hub_clock_hz(const ChipInfo& chip) { return is_a740_family(chip) ? 200'000'000u : 150'000'000u; }
uint32_t rsc_stop_status_bit(const ChipInfo& chip) { return chip.chip == Chip::A840 || is_a850_family(chip) ? 30u : 16u; }

bool host_programs_pdc(const ChipInfo& chip) {
  const bool gmu = chip.power == PowerControl::LegacyGmu || chip.power == PowerControl::Gmu;
  return gmu && generation(chip) == Generation::A6xx && !is_a650_family(chip);
}

RsccLocation rscc_location(const ChipInfo& chip) {
  if (generation(chip) == Generation::A8xx) return RsccLocation::GpuBlock;
  if (is_a650_family(chip) || generation(chip) == Generation::A7xx) return RsccLocation::Resource;
  return RsccLocation::GmuWindow;
}

uint32_t dtcm_gmu_address(const ChipInfo& chip) {
  return generation(chip) == Generation::A6xx && !is_a650_family(chip) ? 0x40000u : 0x10004000u;
}

bool needs_gemnoc_workaround(const ChipInfo& chip) {
  return generation(chip) == Generation::A7xx || chip.chip == Chip::A621 || chip.chip == Chip::Adreno7c3;
}
bool needs_fal10_veto(const ChipInfo& chip) { return is_a650_family(chip) || generation(chip) != Generation::A6xx; }
bool has_software_reset(const ChipInfo& chip) { return chip.chip != Chip::A610 && generation(chip) != Generation::A8xx; }
bool has_gbif(const ChipInfo& chip) { return chip.chip != Chip::A630; }

uint32_t clock_control_target(const ChipInfo& chip) {
  if (chip.chip == Chip::A630) return 0x8aa8aa02;
  if (chip.chip == Chip::A610 || chip.chip == Chip::A612) return 0xaaa8aa82;
  if (chip.chip == Chip::A702) return 0xaaaaaa82;
  return 0x8aa8aa82;
}

}  // namespace hardware::adreno_gmu
