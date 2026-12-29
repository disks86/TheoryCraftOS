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

// The Adreno A6xx catalog and per-chip rules (AdrenoA6xxCatalog; docs/Hardware/Qualcomm/AdrenoA6xx.md 1.2, 1.3, 7.2, 7.3, 9.1, 9.3, 15.4, 16, 17)
// and the generated tables (AdrenoA6xxRegisters.hpp, AdrenoA6xxTables.hpp from the Registers and Tables companions): matching with machine
// compatibles, agreement with the AdrenoGmu catalog row by row (power, firmware, HWCG and GBIF lists by digest), every value rule per chip, the
// CP protect encoding of every row, the Mesa device-table lookup and the user address range.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const char* a, const char* b) { return (a == nullptr && b == nullptr) || (a && b && strcmp(a, b) == 0); }

uint64_t fnv1a(const adreno_gmu::tables::ValueList& list) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (const adreno_gmu::tables::RegisterValue& e : list.entries) {
    for (const uint32_t word : {e.offset, e.value}) {
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        h ^= (word >> shift) & 0xff;
        h *= 0x100000001b3ull;
      }
    }
  }
  return h;
}

const tables::ListDigest* digest(const char* name) {
  for (const tables::ListDigest& d : tables::kHwcgDigests)
    if (strcmp(d.name, name) == 0) return &d;
  return nullptr;
}

const ChipEntry& entry(uint32_t chip_id, const char* soc = nullptr) {
  StringView machine[1] = {StringView(soc ? soc : "none,none")};
  const ChipEntry* e = find_entry(chip_id, ArrayView<const StringView>(machine, 1));
  if (!e) {
    printf("no entry for %08x\n", chip_id);
    static ChipEntry none{};
    return none;
  }
  return *e;
}

void test_generated_registers() {
  using namespace reg::gpu;
  CHECK(kRegisterRows == 952);   // AdrenoA6xx.md section 5: 952 registers valid on A6XX
  CHECK(kRbbmInt0Mask == 0x38 && kRbbmIntClearCmd == 0x37 && kRbbmInt0Status == 0x201 && kRbbmStatus == 0x210);
  CHECK(kCpRbBase == 0x800 && kCpRbCntl == 0x802 && kCpRbRptrAddr == 0x804 && kCpRbRptr == 0x806 && kCpRbWptr == 0x807 && kCpSqeCntl == 0x808);
  CHECK(kCpProtectCntl == 0x84f && kCpProtect == 0x850 && kCpProtectCount == 32 && kCpProtectStride == 1);
  CHECK(kCpScratch == 0x883 && kCpScratchCount == 8);
  CHECK(kRbbmPerfctrCp == 0x400 && kRbbmPerfctrCpCount == 14 && kRbbmPerfctrCpStride == 2);
  CHECK(kTpl1BicubicWeightsTable == 0xb608 && kTpl1BicubicWeightsTableCount == 5);
  CHECK(kGbifHalt == 0x3c45 && kGbifHaltAck == 0x3c46 && kRbbmSecvidTrustCntl == 0xf400);
  CHECK(kCpProtect_BaseAddr.shift == 0 && kCpProtect_BaseAddr.bits == 18 && kCpProtect_MaskLen.shift == 18 && kCpProtect_MaskLen.bits == 13 &&
        kCpProtect_Read.shift == 31);
  CHECK(kRbbmStatus_CpAhbBusyCxMaster.shift == 0 && kRbbmStatus_CpAhbBusyCxMaster.bits == 1);
  CHECK(reg::cx_misc::kSystemCacheCntl0 == 1 && reg::cx_misc::kSystemCacheCntl1 == 2);
}

void test_matching() {
  // Every row is found again by its chip ids on its machine and agrees with the AdrenoGmu catalog.
  for (const ChipEntry& e : catalog()) {
    for (const uint32_t id : e.chip_ids) {
      if (id == 0) continue;
      StringView machine[1] = {StringView(e.soc ? e.soc : "vendor,board")};
      StringView node[2] = {StringView(e.gpu_compatible ? e.gpu_compatible : "qcom,adreno-x"), StringView("qcom,adreno")};
      ChipInfo info;
      CHECK(find_chip(id, ArrayView<const StringView>(machine, 1), &info, ArrayView<const StringView>(node, 2)));
      CHECK(info.entry == &e && info.chip_id == id && info.gmu != nullptr);
      if (!info.gmu) continue;
      CHECK(info.gmu->chip == e.chip);
      CHECK(same(info.gmu->sqe_firmware, e.sqe_firmware));
      CHECK(same(info.gmu->gmu_firmware, e.gmu_firmware));
      CHECK(same(info.gmu->zap_firmware, e.zap_firmware));
      CHECK((info.gmu->power == adreno_gmu::PowerControl::Wrapper) == (e.chip == Chip::A610 || is_a702(e)));
      CHECK(info.gmu->cgc.mode == e.gmu_cgc_mode);
      // Tables.md section 1: the HWCG list the AdrenoGmu catalog programs is this companion's, entry for entry.
      if (info.gmu->clock_gating) {
        const tables::ListDigest* d = digest(info.gmu->clock_gating->name);
        CHECK(d != nullptr);
        if (d) CHECK(d->length == info.gmu->clock_gating->entries.size() && d->fnv1a == fnv1a(*info.gmu->clock_gating));
      }
      if (info.gmu->gbif) {
        const tables::ListDigest* d = digest(info.gmu->gbif->name);
        CHECK(d != nullptr && d->length == 4);
        if (d) CHECK(d->fnv1a == fnv1a(*info.gmu->gbif));
      }
    }
  }
  // Which HWCG list each chip gets (Tables.md section 1).
  const struct {
    uint32_t chip_id;
    const char* soc;
    const char* list;
  } lists[] = {
      {0x06010000, nullptr, "a612_hwcg"}, {0x06010200, nullptr, "a612_hwcg"}, {0x06010500, nullptr, "a615_hwcg"},
      {0x06010800, "qcom,sm7150", "a615_hwcg"}, {0x06010800, nullptr, nullptr}, {0x06010900, nullptr, "a615_hwcg"},
      {0x06010901, "qcom,sm6375", "a615_hwcg"}, {0x06020100, nullptr, "a620_hwcg"}, {0x06020300, nullptr, "a690_hwcg"},
      {0x06030001, nullptr, "a630_hwcg"}, {0x06040001, nullptr, "a640_hwcg"}, {0x06080001, nullptr, "a640_hwcg"},
      {0x06050002, nullptr, "a650_hwcg"}, {0x06060001, nullptr, "a660_hwcg"}, {0x06030500, nullptr, "a660_hwcg"},
      {0x06060300, nullptr, "a690_hwcg"}, {0x06090000, nullptr, "a690_hwcg"}, {0x07000200, nullptr, "a702_hwcg"},
      {0x07000400, nullptr, "a702_hwcg"},
  };
  for (const auto& l : lists) {
    StringView machine[1] = {StringView(l.soc ? l.soc : "vendor,board")};
    ChipInfo info;
    CHECK(find_chip(l.chip_id, ArrayView<const StringView>(machine, 1), &info));
    if (!info.gmu) continue;
    CHECK(same(info.gmu->clock_gating ? info.gmu->clock_gating->name : nullptr, l.list));
  }
  // Machine matching: the SoC entry first, then the generic one.
  CHECK(entry(0x06010800, "qcom,sm7150").soc != nullptr && entry(0x06010800, "qcom,sm7150").revn == 0);
  CHECK(entry(0x06010800).soc == nullptr && entry(0x06010800).revn == 618);
  CHECK(entry(0x06010900, "qcom,sm4350").speed_bins.size() == 3 && entry(0x06010900).speed_bins.size() == 5);
  CHECK(entry(0x06010901, "qcom,sm6375").soc != nullptr);
  CHECK(find_entry(0x06010901, {}) == nullptr);   // 0x06010901 exists only on SM6375
  // A704 takes the A702 entry, and with it every A702 rule.
  const ChipEntry& a704 = entry(0x07000400);
  CHECK(&a704 == &entry(0x07000200) && is_a702(a704) && is_a610_family(a704));
  // Not in the catalog.
  CHECK(find_entry(0, {}) == nullptr && find_entry(0x06010700, {}) == nullptr && find_entry(0x07030001, {}) == nullptr);
  ChipInfo info;
  CHECK(!find_chip(0x43050a01, {}, &info));
  CHECK(catalog().size() == 22);
}

void test_kgsl_rows() {
  // AdrenoA6xx.Kgsl.md section 1: A616 "6.1.6.*", A620 "6.2.0.*", A662 "*.*.*.*" with the GPU compatible qcom,adreno-gpu-a662.
  ChipInfo info;
  for (const uint32_t id : {0x06010600u, 0x06010601u, 0x060106ffu}) {
    CHECK(find_chip(id, {}, &info) && same(info.entry->name, "A616") && info.chip_id == id && same(info.gmu->name, "A616"));
  }
  const ChipEntry& a616 = *info.entry;
  CHECK(is_kgsl_only(a616) && a616.revn == 616 && a616.family == Family::Gen1 && a616.gmem_bytes == 512 * 1024 &&
        a616.prim_fifo_threshold == 0x00018000 && same(a616.zap_firmware, "a615_zap.mdt") && same(a616.gmu_firmware, "a630_gmu.bin"));
  CHECK(info.gmu->power == adreno_gmu::PowerControl::LegacyGmu && same(info.gmu->clock_gating->name, "a615_hwcg"));
  CHECK(&protect_table(a616) == &tables::kA630Protect && hang_mask(a616) == 0x1fffff && !allows_cached_coherent(a616));
  CHECK(user_device(a616.revn, 0x06010600)->params == device_params(615, 0));   // Mesa's "GPU 616" row is the A615 row

  CHECK(find_chip(0x06020000, {}, &info) && same(info.entry->name, "A620") && find_chip(0x06020001, {}, &info));
  const ChipEntry& a620 = *info.entry;
  CHECK(a620.revn == 620 && a620.family == Family::Gen3 && same(a620.sqe_firmware, "a650_sqe.fw") && same(a620.gmu_firmware, "a650_gmu.bin") &&
        same(a620.zap_firmware, "a620_zap.mdt") && a620.prim_fifo_threshold == 0x00010000 && has_quirk(a620, kQuirkHwApriv));
  CHECK(info.gmu->power == adreno_gmu::PowerControl::LegacyGmu && same(info.gmu->clock_gating->name, "a620_hwcg"));
  CHECK(&protect_table(a620) == &tables::kA650Protect && !writes_uche_gmem_range(a620));   // KGSL a620_protected = Linux a650_protect
  const tables::DeviceParams* p620 = device_params(620, 0x06020000);
  CHECK(p620 != nullptr && p620->gmem_bytes == 512 * 1024 && p620 != device_params(0, 0xffff06020100ull));
  CHECK(!find_chip(0x06020100, {}, &info) || same(info.entry->name, "A621"));   // 6.2.1 stays the Linux A621

  // The A662 needs its compatible; then any chip id matches, and it precedes the A660 row.
  StringView a662_node[2] = {StringView("qcom,adreno-gpu-a662"), StringView("qcom,adreno")};
  CHECK(!find_chip(0x06060201, {}, &info));   // 6.6.2.1 is no Linux part
  CHECK(find_chip(0x06060201, {}, &info, ArrayView<const StringView>(a662_node, 2)) && same(info.entry->name, "A662"));
  const ChipEntry& a662 = *info.entry;
  CHECK(a662.family == Family::Gen4 && a662.revn == 0 && a662.gmem_bytes == 1536 * 1024 && same(a662.gmu_firmware, "a662_gmu.bin") &&
        same(a662.zap_firmware, "a662_zap.mdt") && a662.gmu_cgc_mode == 0x20200 && a662.prim_fifo_threshold == 0x00300000);
  CHECK(info.gmu->power == adreno_gmu::PowerControl::Gmu && same(info.gmu->clock_gating->name, "a660_hwcg"));
  CHECK(&protect_table(a662) == &tables::kA660Protect && cp_chicken_dbg(a662).write && cp_chicken_dbg(a662).value == 1);
  CHECK(find_chip(0x12345678, {}, &info, ArrayView<const StringView>(a662_node, 2)) && info.entry == &a662);
  CHECK(!find_chip(0, {}, &info, ArrayView<const StringView>(a662_node, 2)));
  // Mesa's "FD644" row is the A662 (Tables.md section 3).
  const Optional<UserDevice> fd644 = user_device(0, 0x06060201);
  CHECK(fd644 && fd644->params->gmem_bytes == 1536 * 1024 && fd644->params->highest_bank_bit == 15);
}

void test_rows() {
  // Section 1.2, spot checks of every column.
  const ChipEntry& a610 = entry(0x06010000);
  CHECK(a610.revn == 610 && a610.family == Family::Gen1 && a610.gmem_bytes == 135168 && a610.quirks == kQuirk4GbVa && a610.gmu_firmware == nullptr &&
        a610.prim_fifo_threshold == 0x00080000 && a610.speed_bins.size() == 5 && a610.speed_bins[1].fuse == 206 && a610.speed_bins[1].speed_bin == 1);
  const ChipEntry& a612 = entry(0x06010200);
  CHECK(a612.revn == 0 && a612.zap_firmware == nullptr && a612.quirks == 0 && a612.gmu_cgc_mode == 0x22 && a612.speed_bins.empty());
  const ChipEntry& a630 = entry(0x06030002);
  CHECK(&a630 == &entry(0x06030001) && a630.gmem_bytes == 1048576 && a630.quirks == (kQuirkCachedCoherent | kQuirk4GbVa) && a630.speed_bins.empty());
  const ChipEntry& a650 = entry(0x06050002);
  CHECK(a650.gmem_bytes == 1179648 && a650.family == Family::Gen3 && a650.prim_fifo_threshold == 0x00300200 && a650.speed_bins.size() == 4 &&
        a650.speed_bins[2].fuse == 2 && a650.speed_bins[2].speed_bin == 3);
  const ChipEntry& a635 = entry(0x06030500);
  CHECK(a635.family == Family::Gen4 && a635.revn == 0 && a635.gmem_bytes == 524288 && a635.prim_fifo_threshold == 0x00200200);
  const ChipEntry& a690 = entry(0x06090000);
  CHECK(a690.gmem_bytes == 4194304 && a690.quirks == (kQuirkCachedCoherent | kQuirkHwApriv) && a690.gmu_cgc_mode == 0x20200);
  const ChipEntry& a702 = entry(0x07000200);
  CHECK(a702.gmem_bytes == 131072 && a702.quirks == kQuirkHwApriv && a702.prim_fifo_threshold == 0xc000);
  CHECK(strcmp(family_name(Family::Gen4), "GEN4") == 0);
}

void test_rules() {
  const ChipEntry& a610 = entry(0x06010000);
  const ChipEntry& a612 = entry(0x06010200);
  const ChipEntry& a615 = entry(0x06010500);
  const ChipEntry& a618 = entry(0x06010800);
  const ChipEntry& a618s = entry(0x06010800, "qcom,sm7150");
  const ChipEntry& a619 = entry(0x06010900);
  const ChipEntry& a621 = entry(0x06020100);
  const ChipEntry& a630 = entry(0x06030001);
  const ChipEntry& a640 = entry(0x06040001);
  const ChipEntry& a650 = entry(0x06050002);
  const ChipEntry& a660 = entry(0x06060001);
  const ChipEntry& a663 = entry(0x06060300);
  const ChipEntry& a635 = entry(0x06030500);
  const ChipEntry& a690 = entry(0x06090000);
  const ChipEntry& a702 = entry(0x07000200);

  // Families.
  CHECK(is_a610_family(a610) && is_a610_family(a612) && is_a610_family(a702) && !is_a610_family(a615));
  CHECK(is_a640_family(a640) && is_a640_family(entry(0x06080001)) && !is_a640_family(a650));
  CHECK(is_a650_family(a621) && is_a650_family(a650) && is_a650_family(a690) && !is_a650_family(a640) && !is_a650_family(a702));
  CHECK(is_a660_family(a660) && is_a660_family(a635) && is_a660_family(a663) && !is_a660_family(a650));
  CHECK(!has_gbif(a630) && has_gbif(a615) && has_gbif(a702));

  // 15.4: Linux's CGC triple.
  auto cgc = [](const ChipEntry& c, uint32_t m, uint32_t d, uint32_t h) {
    const adreno_gmu::CgcTriple t = cgc_triple(c);
    return t.mode == m && t.delay == d && t.hyst == h;
  };
  CHECK(cgc(a612, 0x22, 0x11, 0x55));
  CHECK(cgc(a618, 0x222, 0x111, 0x555) && cgc(a619, 0x222, 0x111, 0x555));
  CHECK(cgc(a615, 0x222, 0x10111, 0x5555) && cgc(a618s, 0x222, 0x10111, 0x5555));   // revn 615 and no revn: the default
  CHECK(cgc(a630, 0x20202, 0x10111, 0x5555) && cgc(a660, 0x20000, 0x10111, 0x5555) && cgc(a690, 0x20200, 0x10111, 0x5555));
  CHECK(clock_control_target(a630) == 0x8aa8aa02 && clock_control_target(a610) == 0xaaa8aa82 && clock_control_target(a612) == 0xaaa8aa82 &&
        clock_control_target(a702) == 0xaaaaaa82 && clock_control_target(entry(0x07000400)) == 0xaaaaaa82 && clock_control_target(a650) == 0x8aa8aa82);

  // 7.2 / 7.3.
  CHECK(qos_register(a610) == QosRegister::Gbif && qos_register(a702) == QosRegister::Gbif && qos_register(a640) == QosRegister::Gbif &&
        qos_register(a650) == QosRegister::Gbif && qos_register(a615) == QosRegister::Vbif && qos_register(a619) == QosRegister::Vbif &&
        qos_register(a630) == QosRegister::Vbif);
  CHECK(writes_uche_gmem_range(a610) && writes_uche_gmem_range(a615) && writes_uche_gmem_range(a630) && writes_uche_gmem_range(a640) &&
        !writes_uche_gmem_range(a702) && !writes_uche_gmem_range(a621) && !writes_uche_gmem_range(a660));
  auto roq = [](const ChipEntry& c, uint32_t two, uint32_t one) {
    const RoqThresholds r = roq_thresholds(c);
    return r.thresholds_2 == two && r.thresholds_1 == one;
  };
  CHECK(roq(a610, 0x00800060, 0x40201b16) && roq(a702, 0x00800060, 0x40201b16) && roq(a615, 0x010000c0, 0x8040362c) &&
        roq(a630, 0x010000c0, 0x8040362c) && roq(a640, 0x02000140, 0x8040362c) && roq(a650, 0x02000140, 0x8040362c) &&
        roq(a690, 0x02000140, 0x8040362c));
  auto pool = [](const ChipEntry& c, uint32_t size, bool dbg, uint32_t address) {
    const MemoryPool p = memory_pool(c);
    return p.size == size && p.has_debug_address == dbg && (!dbg || p.debug_address == address);
  };
  CHECK(pool(a610, 48, true, 47) && pool(a612, 48, true, 47) && pool(a702, 64, true, 63) && pool(a630, 128, false, 0) && pool(a690, 128, false, 0));
  CHECK(hang_mask(a612) == 0xcfffff && hang_mask(a690) == 0x4fffff && hang_mask(a619) == 0x3fffff &&
        hang_mask(entry(0x06010900, "qcom,sm4350")) == 0x3fffff && hang_mask(a610) == 0x3ffff && hang_mask(a702) == 0x3ffff &&
        hang_mask(a630) == 0x1fffff && hang_mask(a660) == 0x1fffff);
  auto chicken = [](const ChipEntry& c) { return cp_chicken_dbg(c); };
  CHECK(chicken(a690).write && chicken(a690).value == 0x28801 && chicken(a660).write && chicken(a660).value == 1 && chicken(a635).value == 1 &&
        chicken(a702).write && chicken(a702).value == (1u << 24) && !chicken(a650).write && !chicken(a630).write);
  CHECK(uche_cmdq_config(a690).write && uche_cmdq_config(a690).value == 0x90 && uche_cmdq_config(a660).value == 0x66906 &&
        uche_cmdq_config(a663).value == 0x66906 && !uche_cmdq_config(a635).write && !uche_cmdq_config(a650).write);
  CHECK(kAprivValue == 0x6e);

  // 7.4: the table per chip (Tables.md section 2).
  CHECK(protect_table(a610).slots == 32 && strcmp(protect_table(a640).name, "a630_protect") == 0 && strcmp(protect_table(a619).name, "a630_protect") == 0);
  CHECK(strcmp(protect_table(a621).name, "a650_protect") == 0 && strcmp(protect_table(a650).name, "a650_protect") == 0 &&
        strcmp(protect_table(a702).name, "a650_protect") == 0);
  CHECK(strcmp(protect_table(a660).name, "a660_protect") == 0 && strcmp(protect_table(a663).name, "a660_protect") == 0 &&
        strcmp(protect_table(a635).name, "a660_protect") == 0 && strcmp(protect_table(a690).name, "a690_protect") == 0);

  // 9.1.
  uint64_t size = 0;
  CHECK(user_va_size(a630, 48, &size) && size == kFourGiB);
  CHECK(user_va_size(a650, 48, &size) && size == (uint64_t{1} << 48) - kFourGiB);
  CHECK(user_va_size(a650, 0, &size) && size == kFourGiB);
  CHECK(user_va_size(a650, 64, &size) && size == ~uint64_t{0} - kFourGiB + 1);
  CHECK(user_va_size(a650, 33, &size) && size == kFourGiB);
  CHECK(!user_va_size(a650, 32, &size) && !user_va_size(a650, 65, &size));
  // 9.3, 16, 17.
  CHECK(!allows_cached_coherent(a610) && !allows_cached_coherent(a612) && !allows_cached_coherent(a615) &&
        !allows_cached_coherent(entry(0x06010900, "qcom,sm4350")) && !allows_cached_coherent(a702) && allows_cached_coherent(a619) &&
        allows_cached_coherent(a630) && allows_cached_coherent(a690));
  CHECK(allows_idle_clamp(a618) && allows_idle_clamp(a635) && !allows_idle_clamp(a618s) && !allows_idle_clamp(a630));
  CHECK(gmem_base_parameter(a630) == 0x100000 && gmem_base_parameter(a640) == 0x100000 && gmem_base_parameter(a702) == 0x100000 &&
        gmem_base_parameter(a650) == 0 && gmem_base_parameter(a690) == 0);
  CHECK(skips_software_reset(a610) && !skips_software_reset(a702));
  CHECK(kUcheTrapAddress == 0x0001fffffffff000ull);
}

void test_protect_tables() {
  const tables::ProtectTable* all[] = {&tables::kA630Protect, &tables::kA650Protect, &tables::kA660Protect, &tables::kA690Protect};
  const uint32_t entries[] = {32, 39, 41, 35};
  const uint32_t slots[] = {32, 48, 48, 48};
  for (uint32_t t = 0; t < 4; ++t) {
    const tables::ProtectTable& table = *all[t];
    CHECK(table.rows.size() == entries[t] && table.slots == slots[t]);
    for (uint32_t i = 0; i < table.rows.size(); ++i) {
      const tables::ProtectRow& row = table.rows[i];
      const bool last = i + 1 == table.rows.size();
      // 7.4 encoding: base [17:0], (count - 1) [30:18] (count - 1 = last - first), bit 31 blocks reads too; the last entry spans to the end.
      CHECK(last == (row.last == 0xffffffffu));
      const uint32_t span = last ? 0 : row.last - row.first;
      CHECK(span < (1u << 13) && row.first < (1u << 18));
      CHECK(row.value == (row.first | (span << 18) | (row.block_reads ? 1u << 31 : 0)));
    }
  }
}

void test_device_table() {
  // GPU ids.
  const tables::DeviceParams* p630 = device_params(630, 0x06030002);
  CHECK(p630 && p630->gmem_bytes == 1048576 && p630->num_ccu == 2 && p630->highest_bank_bit == 15 && p630->macrotile_mode == 0);
  const tables::DeviceParams* p610 = device_params(610, 0x06010000);
  CHECK(p610 && p610->gmem_bytes == 135168 && p610->ubwc_swizzle == 0x7 && p610->highest_bank_bit == 13 && p610->vsc_pipes == 16);
  // A612 has no revn: matched by the GPU id its chip id gives (612).
  const tables::DeviceParams* p612 = device_params(0, 0x06010200);
  CHECK(p612 && p612->gmem_bytes == 135168 && p612 == &tables::kDeviceTable[1]);
  // Chip ids: an exact speed bin, and the 0xffff wildcard.
  const tables::DeviceParams* p635 = device_params(0, 0x00be06030500ull);
  CHECK(p635 && p635 == &tables::kDeviceTable[9] && p635->gmem_bytes == 524288 && p635->highest_bank_bit == 14);
  CHECK(device_params(0, 0x123406030500ull) == p635);
  const tables::DeviceParams* p704 = device_params(0, 0xffff07000400ull);
  CHECK(p704 && p704->gmem_bytes == 131072 && p704->vsc_pipes == 16 && device_params(0, 0x000007000400ull) == p704);
  CHECK(device_params(0, 0x06060300) == &tables::kDeviceTable[11]);
  CHECK(device_params(0, 0x06090000) == &tables::kDeviceTable[12] && tables::kDeviceTable[12].num_ccu == 8);
  CHECK(device_params(0, 0x06070000) == nullptr && device_params(999, 0) == nullptr);
  // Magic registers: GPU 630 has its 12 values; the A702 set has TPL1_DBG_ECO_CNTL 0x8000.
  const tables::MagicSet* m630 = magic_registers(630, 0x06030001);
  CHECK(m630 && m630->registers.size() == 12);
  const tables::MagicSet* m702 = magic_registers(0, 0xffff07000200ull);
  CHECK(m702 && m702->registers.size() == 12);
  bool found = false;
  if (m702) {
    for (const tables::MagicRegister& r : m702->registers) found |= r.offset == reg::gpu::kTpl1DbgEcoCntl && r.value == 0x8000;
  }
  CHECK(found);
  CHECK(sizeof(tables::kMagicSets) / sizeof(tables::kMagicSets[0]) == 14 && sizeof(tables::kDeviceTable) / sizeof(tables::kDeviceTable[0]) == 14);
}

}  // namespace

int main() {
  test_generated_registers();
  test_matching();
  test_kgsl_rows();
  test_rows();
  test_rules();
  test_protect_tables();
  test_device_table();
  if (g_failed) {
    printf("AdrenoA6xxCatalogTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxCatalogTest: all passed\n");
  return 0;
}
