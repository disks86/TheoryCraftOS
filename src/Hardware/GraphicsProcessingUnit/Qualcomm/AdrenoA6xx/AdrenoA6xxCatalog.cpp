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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"

namespace hardware::adreno_a6xx {

namespace {

using adreno_gmu::SpeedBinEntry;

constexpr uint32_t kKiB = 1024;

// Section 1.2 speed-bin tables (fuse value -> speed bin).
constexpr SpeedBinEntry kBinsA610[] = {{0, 0}, {206, 1}, {200, 2}, {157, 3}, {127, 4}};
constexpr SpeedBinEntry kBinsA615[] = {{0, 0}, {90, 0}, {105, 1}, {146, 2}, {163, 3}};
constexpr SpeedBinEntry kBinsA618Sm7150[] = {{0, 0}, {128, 1}, {146, 2}, {167, 3}, {172, 4}};
constexpr SpeedBinEntry kBinsA618[] = {{0, 0}, {169, 1}, {174, 2}};
constexpr SpeedBinEntry kBinsA619Sm4350[] = {{0, 0}, {138, 1}, {92, 2}};
constexpr SpeedBinEntry kBinsA619Sm6375[] = {{0, 0}, {190, 1}, {177, 2}};
constexpr SpeedBinEntry kBinsA619[] = {{0, 0}, {120, 4}, {138, 3}, {169, 2}, {180, 1}};
constexpr SpeedBinEntry kBinsA621[] = {{0, 0}, {137, 1}};
constexpr SpeedBinEntry kBinsA623[] = {{0, 0}, {185, 0}, {127, 1}};
constexpr SpeedBinEntry kBinsA640[] = {{0, 0}, {1, 1}};
constexpr SpeedBinEntry kBinsA650[] = {{0, 0}, {1, 1}, {2, 3}, {3, 2}};
constexpr SpeedBinEntry kBinsA663[] = {{0, 0}, {169, 0}, {113, 1}};
constexpr SpeedBinEntry kBinsA635[] = {{0, 0}, {117, 0}, {129, 4}, {172, 2}, {190, 1}};
constexpr SpeedBinEntry kBinsA702[] = {{0, 0}, {236, 1}, {178, 2}, {142, 3}};

constexpr uint32_t kCc4g = kQuirkCachedCoherent | kQuirk4GbVa;
constexpr uint32_t kCcApriv = kQuirkCachedCoherent | kQuirkHwApriv;

// The GMU side of the KGSL-only rows (AdrenoA6xx.Kgsl.md section 1), written like the AdrenoGmu rows of the Linux part each one shares its tables
// with: A616 the A615 (a615 HWCG, A630-style HFI), A620 the A621 (a620 HWCG; A630-style HFI as KGSL says, so LegacyGmu), A662 the A660 (a660
// HWCG). Firmware and zap names are KGSL's; the CGC mode is the one 7.6 step 21 gives (A615 family 0x222, A620/A621/A662 0x20200), with Linux's
// delay and hysteresis of the neighbouring part.
namespace gmu_tables = adreno_gmu::tables;
constexpr adreno_gmu::ChipInfo kGmuA616{.chip_id = 0x06010600, .chip = Chip::A615, .name = "A616", .family = adreno_gmu::Family::A6xxGen1,
                                        .power = adreno_gmu::PowerControl::LegacyGmu, .sqe_firmware = "a630_sqe.fw",
                                        .gmu_firmware = "a630_gmu.bin", .zap_firmware = "a615_zap.mdt", .cgc = {0x222, 0x111, 0x555},
                                        .clock_gating = &gmu_tables::kA615Hwcg, .fixed_bandwidth = &gmu_tables::kBandwidthDefault};
constexpr adreno_gmu::ChipInfo kGmuA620{.chip_id = 0x06020000, .chip = Chip::A621, .name = "A620", .family = adreno_gmu::Family::A6xxGen3,
                                        .power = adreno_gmu::PowerControl::LegacyGmu, .sqe_firmware = "a650_sqe.fw",
                                        .gmu_firmware = "a650_gmu.bin", .zap_firmware = "a620_zap.mdt", .cgc = {0x20200, 0x10111, 0x5555},
                                        .clock_gating = &gmu_tables::kA620Hwcg, .gbif = &gmu_tables::kA640Gbif, .fixed_bandwidth = &gmu_tables::kBandwidthDefault};
constexpr adreno_gmu::ChipInfo kGmuA662{.chip_id = 0x06060201, .chip = Chip::A660, .name = "A662", .family = adreno_gmu::Family::A6xxGen4,
                                        .power = adreno_gmu::PowerControl::Gmu, .sqe_firmware = "a660_sqe.fw", .gmu_firmware = "a662_gmu.bin",
                                        .zap_firmware = "a662_zap.mdt", .cgc = {0x20200, 0x10111, 0x5555}, .clock_gating = &gmu_tables::kA660Hwcg,
                                        .gbif = &gmu_tables::kA640Gbif, .fixed_bandwidth = &gmu_tables::kBandwidthA660};

// Section 1.2, the kernel's catalog in match order, then the KGSL-only rows (the A662 first: it matches any chip id on its compatible). The
// KGSL rows take the rules of the Linux part they share tables with (the `chip` value); the mainline driver follows Linux (section 1.2), so
// KGSL's own hang-detect, ROQ and CGC delay values (7.6) are not used, as for every other part.
constexpr ChipEntry kCatalog[] = {
    {{0x06060201, 0}, nullptr, Chip::A660, "A662", Family::Gen4, 0, "a660_sqe.fw", "a662_gmu.bin", "a662_zap.mdt", 1536 * kKiB, kCcApriv,
     0x00020200, 0x00300000, {}, 0, "qcom,adreno-gpu-a662", &kGmuA662},
    {{0x06010000, 0}, nullptr, Chip::A610, "A610", Family::Gen1, 610, "a630_sqe.fw", nullptr, "a610_zap.mdt", 128 * kKiB + 4 * kKiB, kQuirk4GbVa,
     0x00020202, 0x00080000, kBinsA610},
    {{0x06010200, 0}, nullptr, Chip::A612, "A612", Family::Gen1, 0, "a630_sqe.fw", "a612_rgmu.bin", nullptr, 128 * kKiB + 4 * kKiB, 0, 0x00000022,
     0x00080000, {}},
    {{0x06010500, 0}, nullptr, Chip::A615, "A615", Family::Gen1, 615, "a630_sqe.fw", "a630_gmu.bin", "a615_zap.mdt", 512 * kKiB, kQuirk4GbVa,
     0x00000222, 0x00018000, kBinsA615},
    {{0x06010800, 0}, "qcom,sm7150", Chip::A618, "A618", Family::Gen1, 0, "a630_sqe.fw", "a630_gmu.bin", "a615_zap.mbn", 512 * kKiB, kCc4g,
     0x00000222, 0x00180000, kBinsA618Sm7150},
    {{0x06010800, 0}, nullptr, Chip::A618, "A618", Family::Gen1, 618, "a630_sqe.fw", "a630_gmu.bin", nullptr, 512 * kKiB, kCc4g, 0x00000222,
     0x00180000, kBinsA618},
    {{0x06010900, 0}, "qcom,sm4350", Chip::A619, "A619", Family::Gen1, 619, "a630_sqe.fw", "a619_gmu.bin", "a615_zap.mdt", 512 * kKiB, kQuirk4GbVa,
     0x00000222, 0x00018000, kBinsA619Sm4350},
    {{0x06010901, 0}, "qcom,sm6375", Chip::A619, "A619", Family::Gen1, 619, "a630_sqe.fw", "a619_gmu.bin", "a615_zap.mdt", 512 * kKiB, kQuirk4GbVa,
     0x00000222, 0x00018000, kBinsA619Sm6375},
    {{0x06010900, 0}, nullptr, Chip::A619, "A619", Family::Gen1, 619, "a630_sqe.fw", "a619_gmu.bin", "a615_zap.mdt", 512 * kKiB, kCc4g, 0x00000222,
     0x00018000, kBinsA619},
    {{0x06020100, 0}, nullptr, Chip::A621, "A621", Family::Gen3, 0, "a650_sqe.fw", "a621_gmu.bin", "a620_zap.mbn", 512 * kKiB, kCcApriv, 0x00020200,
     0x00010000, kBinsA621},
    {{0x06020300, 0}, nullptr, Chip::A623, "A623", Family::Gen3, 0, "a650_sqe.fw", "a623_gmu.bin", nullptr, 512 * kKiB, kCcApriv, 0x00020200,
     0x00010000, kBinsA623},
    {{0x06030001, 0x06030002}, nullptr, Chip::A630, "A630", Family::Gen1, 630, "a630_sqe.fw", "a630_gmu.bin", "a630_zap.mdt", 1024 * kKiB, kCc4g,
     0x00020202, 0x00180000, {}},
    {{0x06040001, 0}, nullptr, Chip::A640, "A640", Family::Gen2, 640, "a630_sqe.fw", "a640_gmu.bin", "a640_zap.mdt", 1024 * kKiB, kCc4g, 0x00020202,
     0x00180000, kBinsA640},
    {{0x06050002, 0}, nullptr, Chip::A650, "A650", Family::Gen3, 650, "a650_sqe.fw", "a650_gmu.bin", "a650_zap.mdt", 1024 * kKiB + 128 * kKiB,
     kCcApriv, 0x00020202, 0x00300200, kBinsA650},
    {{0x06060001, 0}, nullptr, Chip::A660, "A660", Family::Gen4, 660, "a660_sqe.fw", "a660_gmu.bin", "a660_zap.mdt", 1536 * kKiB, kCcApriv,
     0x00020000, 0x00300200, {}},
    {{0x06060300, 0}, nullptr, Chip::A663, "A663", Family::Gen4, 0, "a660_sqe.fw", "a663_gmu.bin", nullptr, 1536 * kKiB, kCcApriv, 0x00020200,
     0x00300200, kBinsA663},
    {{0x06030500, 0}, nullptr, Chip::Adreno7c3, "A635", Family::Gen4, 0, "a660_sqe.fw", "a660_gmu.bin", "a660_zap.mbn", 512 * kKiB, kCcApriv,
     0x00020202, 0x00200200, kBinsA635},
    {{0x06080001, 0}, nullptr, Chip::A680, "A680", Family::Gen2, 680, "a630_sqe.fw", "a640_gmu.bin", "a640_zap.mdt", 2048 * kKiB, kCc4g, 0x00020202,
     0x00200200, {}},
    {{0x06090000, 0}, nullptr, Chip::A690, "A690", Family::Gen4, 0, "a660_sqe.fw", "a660_gmu.bin", "a690_zap.mdt", 4096 * kKiB, kCcApriv, 0x00020200,
     0x00800200, {}},
    {{0x07000200, 0x07000400}, nullptr, Chip::A702, "A702", Family::Gen1, 0, "a702_sqe.fw", nullptr, "a702_zap.mbn", 128 * kKiB, kQuirkHwApriv,
     0x00020202, 0x0000c000, kBinsA702},
    {{0x06010600, 0}, nullptr, Chip::A615, "A616", Family::Gen1, 616, "a630_sqe.fw", "a630_gmu.bin", "a615_zap.mdt", 512 * kKiB, kQuirk4GbVa,
     0x00000222, 0x00018000, {}, 0xffffff00u, nullptr, &kGmuA616},
    {{0x06020000, 0}, nullptr, Chip::A621, "A620", Family::Gen3, 620, "a650_sqe.fw", "a650_gmu.bin", "a620_zap.mdt", 512 * kKiB, kCcApriv,
     0x00020200, 0x00010000, {}, 0xffffff00u, nullptr, &kGmuA620},
};

bool machine_has(ArrayView<const StringView> machine, const char* soc) {
  for (const StringView& compatible : machine) {
    if (compatible.equals(soc)) return true;
  }
  return false;
}

// KGSL's chip-id match: the fields the mask keeps must agree (a mask of 0 takes any chip id; chip id 0 is never a chip).
bool chip_id_matches(const ChipEntry& entry, uint32_t chip_id) {
  const uint32_t mask = entry.match_mask;
  bool hit = false;
  for (const uint32_t id : entry.chip_ids) hit |= id != 0 && (id & mask) == (chip_id & mask);
  return hit;
}

// Mesa's GPU id of a chip id that has none (core * 100 + major * 10 + minor), used for the device-table match of a part without revn.
uint32_t gpu_id_from_chip_id(uint64_t chip_id) {
  const uint32_t core = (chip_id >> 24) & 0xff, major = (chip_id >> 16) & 0xff, minor = (chip_id >> 8) & 0xff;
  return core * 100 + major * 10 + minor;
}

bool matches(const tables::DeviceMatcher& m, uint16_t revn, uint64_t chip_id) {
  if (m.gpu_id != 0) return m.gpu_id == (revn != 0 ? revn : gpu_id_from_chip_id(chip_id));
  const uint64_t wanted = m.chip_id;
  if ((wanted >> 32) == 0xffff) return (wanted & 0xffffffffull) == (chip_id & 0xffffffffull);
  return wanted == chip_id;
}

template <class Row>
const Row* match_rows(ArrayView<const Row> rows, uint16_t revn, uint64_t chip_id) {
  for (const Row& row : rows) {
    for (const tables::DeviceMatcher& m : row.matchers) {
      if (matches(m, revn, chip_id)) return &row;
    }
  }
  return nullptr;
}

}  // namespace

const char* family_name(Family family) {
  switch (family) {
    case Family::Gen1: return "GEN1";
    case Family::Gen2: return "GEN2";
    case Family::Gen3: return "GEN3";
    case Family::Gen4: return "GEN4";
  }
  return "unknown";
}

ArrayView<const ChipEntry> catalog() { return kCatalog; }

const ChipEntry* find_entry(uint32_t chip_id, ArrayView<const StringView> machine, ArrayView<const StringView> gpu_compatibles) {
  if (chip_id == 0) return nullptr;
  for (const ChipEntry& entry : kCatalog) {
    if (!chip_id_matches(entry, chip_id)) continue;
    if (entry.gpu_compatible != nullptr && !machine_has(gpu_compatibles, entry.gpu_compatible)) continue;
    if (entry.soc == nullptr || machine_has(machine, entry.soc)) return &entry;
  }
  return nullptr;
}

bool find_chip(uint32_t chip_id, ArrayView<const StringView> machine, ChipInfo* out, ArrayView<const StringView> gpu_compatibles) {
  const ChipEntry* entry = find_entry(chip_id, machine, gpu_compatibles);
  if (!entry) return false;
  const adreno_gmu::ChipInfo* gmu = entry->gmu != nullptr ? entry->gmu : adreno_gmu::find_chip(chip_id, machine);
  // Both catalogs are the same Linux rows; a mismatch would be a bug in one of them (the catalog test checks every row).
  if (!gmu || gmu->chip != entry->chip) [[unlikely]] return false;
  *out = ChipInfo{entry, gmu, chip_id};
  return true;
}

bool is_a702(const ChipEntry& chip) { return chip.chip_ids[0] == 0x07000200; }
bool is_a610_family(const ChipEntry& chip) { return chip.chip == Chip::A610 || chip.chip == Chip::A612 || is_a702(chip); }
bool is_a640_family(const ChipEntry& chip) { return chip.family == Family::Gen2; }
bool is_a650_family(const ChipEntry& chip) { return chip.family == Family::Gen3 || chip.family == Family::Gen4; }
bool is_a660_family(const ChipEntry& chip) { return chip.family == Family::Gen4; }
bool has_gbif(const ChipEntry& chip) { return chip.chip != Chip::A630; }

adreno_gmu::CgcTriple cgc_triple(const ChipEntry& chip) {
  // Section 15.4 step 2, Linux's rule: by part for the A612, by revn for 618/619 (the SM7150 A618 has no revn and gets the default).
  if (chip.chip == Chip::A612) return {chip.gmu_cgc_mode, 0x11, 0x55};
  if (chip.revn == 618 || chip.revn == 619) return {chip.gmu_cgc_mode, 0x111, 0x555};
  return {chip.gmu_cgc_mode, 0x10111, 0x5555};
}

uint32_t clock_control_target(const ChipEntry& chip) {
  if (chip.chip == Chip::A630) return 0x8aa8aa02;
  if (chip.chip == Chip::A610 || chip.chip == Chip::A612) return 0xaaa8aa82;
  if (is_a702(chip)) return 0xaaaaaa82;
  return 0x8aa8aa82;
}

QosRegister qos_register(const ChipEntry& chip) {
  return is_a610_family(chip) || is_a640_family(chip) || is_a650_family(chip) ? QosRegister::Gbif : QosRegister::Vbif;
}

bool writes_uche_gmem_range(const ChipEntry& chip) { return !is_a650_family(chip) && !is_a702(chip); }

RoqThresholds roq_thresholds(const ChipEntry& chip) {
  if (is_a640_family(chip) || is_a650_family(chip)) return {0x02000140, 0x8040362c};
  if (is_a610_family(chip)) return {0x00800060, 0x40201b16};
  return {0x010000c0, 0x8040362c};
}

MemoryPool memory_pool(const ChipEntry& chip) {
  if (chip.chip == Chip::A610 || chip.chip == Chip::A612) return {48, true, 47};
  if (is_a702(chip)) return {64, true, 63};
  return {128, false, 0};
}

uint32_t hang_mask(const ChipEntry& chip) {
  if (chip.chip == Chip::A612) return 0xcfffff;
  if (chip.chip == Chip::A690) return 0x4fffff;
  if (chip.chip == Chip::A619) return 0x3fffff;
  if (chip.chip == Chip::A610 || is_a702(chip)) return 0x3ffff;
  return 0x1fffff;
}

OptionalValue cp_chicken_dbg(const ChipEntry& chip) {
  if (is_a660_family(chip)) return {true, chip.chip == Chip::A690 ? 0x00028801u : 0x1u};
  if (is_a702(chip)) return {true, 1u << 24};
  return {false, 0};
}

OptionalValue uche_cmdq_config(const ChipEntry& chip) {
  if (chip.chip == Chip::A690) return {true, 0x90};
  if (chip.chip == Chip::A660 || chip.chip == Chip::A663) return {true, 0x66906};
  return {false, 0};
}

const tables::ProtectTable& protect_table(const ChipEntry& chip) {
  // Tables.md section 2: a630 for the Gen1/Gen2 parts but A702, a650 for A621/A623/A650/A702, a660 for A660/A663/A635, a690 for A690.
  if (chip.chip == Chip::A690) return tables::kA690Protect;
  if (is_a660_family(chip)) return tables::kA660Protect;
  if (chip.family == Family::Gen3 || is_a702(chip)) return tables::kA650Protect;
  return tables::kA630Protect;
}

bool user_va_size(const ChipEntry& chip, uint32_t ias, uint64_t* size) {
  if (has_quirk(chip, kQuirk4GbVa) || ias == 0) {
    *size = kFourGiB;
    return true;
  }
  if (ias < 33 || ias > 64) [[unlikely]] return false;
  // 2^64 does not fit: 2^ias - 4 GiB computed as (2^(ias-1) - 2 GiB) * 2.
  *size = ((uint64_t{1} << (ias - 1)) - (kFourGiB >> 1)) << 1;
  return true;
}

bool allows_cached_coherent(const ChipEntry& chip) { return has_quirk(chip, kQuirkCachedCoherent); }
bool allows_idle_clamp(const ChipEntry& chip) { return chip.revn == 618 || chip.chip_ids[0] == 0x06030500; }
uint64_t gmem_base_parameter(const ChipEntry& chip) { return is_a650_family(chip) ? 0 : kGmemShaderBase; }
bool skips_software_reset(const ChipEntry& chip) { return chip.chip == Chip::A610; }

const tables::DeviceParams* device_params(uint16_t revn, uint64_t chip_id_with_bin) {
  return match_rows(ArrayView<const tables::DeviceParams>(tables::kDeviceTable), revn, chip_id_with_bin);
}

const tables::MagicSet* magic_registers(uint16_t revn, uint64_t chip_id_with_bin) {
  return match_rows(ArrayView<const tables::MagicSet>(tables::kMagicSets), revn, chip_id_with_bin);
}

const tables::DeviceProperties* device_properties(const tables::DeviceParams* params) {
  const ArrayView<const tables::DeviceParams> rows(tables::kDeviceTable);
  uint64_t index = 0;
  for (const tables::DeviceParams& row : rows) {
    if (&row == params) return &ArrayView<const tables::DeviceProperties>(tables::kDeviceProperties)[index];
    ++index;
  }
  return nullptr;
}

Optional<UserDevice> user_device(uint16_t revn, uint64_t chip_id_with_bin) {
  const tables::DeviceParams* params = device_params(revn, chip_id_with_bin);
  if (params == nullptr) return {};
  UserDevice device;
  device.params = params;
  device.properties = device_properties(params);
  return device;
}

}  // namespace hardware::adreno_a6xx
