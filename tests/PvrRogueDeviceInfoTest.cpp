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

// PowerVR Rogue identification (PowerVrRogue/PvrRogueDeviceInfo): BVNC packing and reading from the register bank (PBVNC and the older two-register
// form), the supported list, the firmware file name, the device-information block parser (valid blocks, value order, unknown bits, every truncated
// prefix and every bit flip), the derived features, the processor choice and the runtime information of section 17 worked out by hand.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePvrRogueFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_bvnc() {
  const Bvnc bxs{36, 53, 104, 796};
  CHECK(bxs.packed() == 0x0024'0035'0068'031Cull);
  CHECK(Bvnc::unpack(bxs.packed()) == bxs);
  CHECK(core_supported(bxs) && core_supported({33, 15, 11, 3}) && core_supported({36, 52, 104, 182}));
  CHECK(!core_supported({36, 56, 104, 183}) && !core_supported({4, 40, 2, 51}));
  FirmwareName name;
  CHECK(firmware_file_name(bxs, name) && name.equals("powervr/rogue_36.53.104.796_v1.fw"));
  CHECK(firmware_file_name({33, 15, 11, 3}, name) && name.equals("powervr/rogue_33.15.11.3_v1.fw"));
  CHECK(firmware_file_name({65535, 65535, 65535, 65535}, name) && name.equals("powervr/rogue_65535.65535.65535.65535_v1.fw"));

  // PBVNC core: one 64-bit read at 0x20.
  drivertest::RegisterModel regs("pvr", 0x80000);
  regs.define(reg::kCoreIdPbvnc).width(8).reset_value(bxs.packed());
  CHECK(read_bvnc(regs) == bxs);
  CHECK(regs.read_count(reg::kCoreId) == 0);
  CHECK(regs.violations().empty());

  // An older core: branch 0 at 0x20, so CORE_REVISION (MAJOR, MINOR) and CORE_ID (CONFIG = N << 8 | C).
  drivertest::RegisterModel old("pvr", 0x80000);
  old.poke(reg::kCoreRevision, 0x0004'2800);   // designer 0, major 4, minor 40, maintenance 0
  old.poke(reg::kCoreId, 0x1234'0233);          // ID 0x1234, CONFIG N 2, C 0x33 (51)
  CHECK(read_bvnc(old) == (Bvnc{4, 40, 2, 51}));
}

PvrRogueDeviceInfo parse_ok(const pvrtest::DeviceInfoBlock& block) {
  const std::vector<uint8_t> bytes = block.build(pvrtest::valued_features());
  PvrRogueDeviceInfo info;
  CHECK(parse_device_info(view(bytes), info) == DeviceInfoError::None);
  return info;
}

void test_parse() {
  pvrtest::DeviceInfoBlock block;
  block.brns = {1, 11};
  block.erns = {0, 7};
  block.features = {{28, 6}, {1, 3}, {27, 0}, {60, 40}, {70, 0}, {36, 36}, {63, 2}};
  const PvrRogueDeviceInfo info = parse_ok(block);
  CHECK(info.has(Quirk::Brn47217) && info.has(Quirk::Brn71242) && !info.has(Quirk::Brn44079));
  CHECK(info.has(Enhancement::Ern35421) && info.has(Enhancement::Ern57596) && !info.has(Enhancement::Ern38020));
  CHECK(info.has(Feature::Mips) && info.has(Feature::ZlsSubtile) && !info.has(Feature::Meta));
  CHECK(info.value(Feature::CdmControlStreamFormat) == 3 && info.value(Feature::NumClusters) == 6);
  CHECK(info.value(Feature::VirtualAddressSpaceBits) == 40 && info.value(Feature::PhysBusWidth) == 36 && info.value(Feature::XeArchitecture) == 2);
  CHECK(info.value(Feature::Meta, 99) == 99);
  CHECK(info.unknown_bits() == 0);
  CHECK(info.processor() == FirmwareProcessor::Mips);
  CHECK(info.cdm_user_mode_queue());
  CHECK(info.dusts() == 3 && info.phantoms() == 2);

  // Unknown bits beyond the known ones, in every mask and in extra words, are counted and ignored.
  pvrtest::DeviceInfoBlock extra;
  extra.brns = {12, 63, 64};
  extra.brn_words = 2;
  extra.erns = {8};
  extra.features = {{71, 0}, {100, 0}, {25, 3}, {130, 0}};
  extra.feature_words = 3;
  const PvrRogueDeviceInfo unknown = parse_ok(extra);
  CHECK(unknown.unknown_bits() == 7);
  CHECK(unknown.has(Feature::Meta) && unknown.value(Feature::Meta) == 3 && unknown.processor() == FirmwareProcessor::Meta);

  // Zero-length masks: nothing set.
  pvrtest::DeviceInfoBlock empty;
  empty.brn_words = empty.ern_words = empty.feature_words = 0;
  const PvrRogueDeviceInfo none = parse_ok(empty);
  CHECK(none.processor() == FirmwareProcessor::None && !none.has(Feature::AxiAcelite));

  // META beats MIPS beats RISC-V.
  PvrRogueDeviceInfo pick;
  pick.set(Feature::RiscvFwProcessor);
  CHECK(pick.processor() == FirmwareProcessor::RiscV);
  pick.set(Feature::Mips);
  CHECK(pick.processor() == FirmwareProcessor::Mips);
  pick.set(Feature::Meta, 1);
  CHECK(pick.processor() == FirmwareProcessor::Meta);
  pick.clear(Feature::Meta);
  CHECK(pick.processor() == FirmwareProcessor::Mips);

  // A value missing: rejected, and the output untouched.
  pvrtest::DeviceInfoBlock missing = block;
  missing.drop_values = 1;
  const std::vector<uint8_t> missing_bytes = missing.build(pvrtest::valued_features());
  PvrRogueDeviceInfo kept = info;
  CHECK(parse_device_info(view(missing_bytes), kept) == DeviceInfoError::MissingValue);
  CHECK(kept.value(Feature::NumClusters) == 6);

  // Counts whose byte size overflows, or that do not fit.
  std::vector<uint8_t> huge(32, 0);
  pvrtest::put64(huge, 0, 0x2000'0000'0000'0000ull);
  CHECK(parse_device_info(view(huge), kept) == DeviceInfoError::TooLarge);
  pvrtest::put64(huge, 0, 1);
  CHECK(parse_device_info(view(huge), kept) == DeviceInfoError::Truncated);
  pvrtest::put64(huge, 0, 0);
  pvrtest::put64(huge, 24, 0x1000'0000'0000'0000ull);   // 2^60 values: too many bytes for what is left
  CHECK(parse_device_info(view(huge), kept) == DeviceInfoError::Truncated);
  for (const char* name : {device_info_error_name(DeviceInfoError::None), device_info_error_name(DeviceInfoError::MissingValue)}) CHECK(name && name[0]);

  // Every truncated prefix fails; every bit flip parses or fails without reading outside (ASan watches).
  const std::vector<uint8_t> good = block.build(pvrtest::valued_features());
  for (size_t n = 0; n < good.size(); ++n) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + n);
    PvrRogueDeviceInfo out;
    CHECK(parse_device_info(view(cut), out) != DeviceInfoError::None);
  }
  uint32_t flipped_ok = 0;
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flip = good;
    flip[bit / 8] ^= uint8_t(1u << (bit % 8));
    PvrRogueDeviceInfo out;
    flipped_ok += parse_device_info(view(flip), out) == DeviceInfoError::None;
  }
  CHECK(flipped_ok > 0 && flipped_ok < good.size() * 8);
}

void test_derived() {
  PvrRogueDeviceInfo info;
  CHECK(!info.cdm_user_mode_queue() && !info.requires_fb_cdc_zls_setup());
  for (uint64_t format : {1, 2, 3, 4, 5}) {
    info.set(Feature::CdmControlStreamFormat, format);
    CHECK(info.cdm_user_mode_queue() == (format >= 2 && format <= 4));
  }
  info.set(Feature::FbcdcAlgorithm, 2);
  CHECK(info.requires_fb_cdc_zls_setup());
  info.set(Feature::FbcdcAlgorithm, 50);
  CHECK(!info.requires_fb_cdc_zls_setup());
  info.set(Feature::FbCdcV4);
  CHECK(info.requires_fb_cdc_zls_setup());
  CHECK(feature_has_value(Feature::Meta) && feature_has_value(Feature::XpuRegisterBroadcast) && !feature_has_value(Feature::Mips));
  CHECK(!feature_has_value(Feature::Count));
}

// A BXS-4-64-like core: 16x16 tiles, 16 partitions, 2 output registers, 21504 dwords, 6 tiles in flight, one cluster.
PvrRogueDeviceInfo bxs_like() {
  PvrRogueDeviceInfo info;
  info.set(Feature::TileSizeX, 16);
  info.set(Feature::TileSizeY, 16);
  info.set(Feature::MaxPartitions, 16);
  info.set(Feature::UscMinOutputRegistersPerPix, 2);
  info.set(Feature::CommonStoreSizeInDwords, 21504);
  info.set(Feature::IspMaxTilesInFlight, 6);
  info.set(Feature::NumClusters, 1);
  info.set(Feature::Roguexe);
  info.set(Feature::ComputeOverlap);
  return info;
}

void test_runtime_info() {
  PvrRogueDeviceInfo info = bxs_like();
  Optional<RuntimeInfo> runtime = info.runtime_info();
  CHECK(runtime.has_value());
  // partition 16*16*16*2 = 8192; alloc 21504 - 1024 - 8192 = 12288; reserved ceil(6/1)*1024 + 1024 + 2048 = 9216; max_coeffs 3072.
  CHECK(runtime->common_store_partition_space_size == 8192 && runtime->common_store_alloc_region_size == 12288);
  CHECK(runtime->max_coeffs == 3072 && runtime->cdm_max_local_mem_size_regs == 3072);
  CHECK(runtime->free_list_min_pages == 25 && runtime->free_list_max_pages == 524288);

  info.set(Quirk::Brn44079);   // alloc capped at 11264: max_coeffs 2048
  runtime = info.runtime_info();
  CHECK(runtime->common_store_alloc_region_size == 11264 && runtime->max_coeffs == 2048);

  info.set(Enhancement::Ern38748);   // no pending shared-register allocation: 2048 more
  info.set(Enhancement::Ern38020);   // compute shared registers: 2048 less
  runtime = info.runtime_info();
  CHECK(runtime->max_coeffs == 2048);

  info.set(Quirk::Brn66011);
  CHECK(info.runtime_info()->free_list_min_pages == 40);

  // 32x32 tiles: partition space = partitions * 1024; no compute overlap with BRN48492 adds 2048 and (ROGUEXE) takes 2048 from the local memory.
  PvrRogueDeviceInfo big;
  big.set(Feature::TileSizeX, 32);
  big.set(Feature::TileSizeY, 32);
  big.set(Feature::MaxPartitions, 8);
  big.set(Feature::CommonStoreSizeInDwords, 20480);
  big.set(Feature::IspMaxTilesInFlight, 4);
  big.set(Feature::NumClusters, 2);
  big.set(Feature::Roguexe);
  big.set(Quirk::Brn48492);
  // partition 8192; alloc 20480 - 1024 - 8192 = 11264; reserved 4*1024 + 1024 + 2048 = 7168; max 11264 + 2048 - 7168 = 6144; local min(6144 - 2048, 4096).
  runtime = big.runtime_info();
  CHECK(runtime->common_store_partition_space_size == 8192 && runtime->max_coeffs == 6144 && runtime->cdm_max_local_mem_size_regs == 4096);
  CHECK(runtime->free_list_min_pages == 25);
  big.clear(Feature::Roguexe);
  CHECK(big.runtime_info()->free_list_min_pages == 50);

  // The default common store (8192) with nothing else: alloc 7168, reserved 1024 + 2048 = 3072 (no tiles), max 4096.
  PvrRogueDeviceInfo defaults;
  defaults.set(Feature::NumClusters, 1);
  runtime = defaults.runtime_info();
  CHECK(runtime->common_store_alloc_region_size == 7168 && runtime->max_coeffs == 4096);
  // No clusters: no phantoms, refused; negative sizes refused.
  CHECK(!PvrRogueDeviceInfo().runtime_info().has_value());
  PvrRogueDeviceInfo negative = bxs_like();
  negative.set(Feature::CommonStoreSizeInDwords, 1024);
  CHECK(!negative.runtime_info().has_value());
}

void test_reported() {
  PvrRogueDeviceInfo info;
  info.set(Quirk::Brn51764);
  info.set(Quirk::Brn49927);
  info.set(Quirk::Brn48545);
  info.set(Quirk::Brn63553);   // not reported
  ReportedQuirks quirks = info.reported_quirks();
  CHECK(quirks.count == 3 && quirks.musthave_count == 1);
  CHECK(quirks.numbers[0] == 49927 && quirks.numbers[1] == 48545 && quirks.numbers[2] == 51764);
  info.set(Quirk::Brn47217);
  info.set(Quirk::Brn62269);
  quirks = info.reported_quirks();
  CHECK(quirks.count == 5 && quirks.musthave_count == 3);
  CHECK(quirks.numbers[0] == 47217 && quirks.numbers[1] == 49927 && quirks.numbers[2] == 62269);
  info.set(Enhancement::Ern42064);
  info.set(Enhancement::Ern38748);
  ReportedEnhancements enhancements = info.reported_enhancements();
  CHECK(enhancements.count == 1 && enhancements.numbers[0] == 42064);
  info.set(Enhancement::Ern35421);
  enhancements = info.reported_enhancements();
  CHECK(enhancements.count == 2 && enhancements.numbers[0] == 35421 && enhancements.numbers[1] == 42064);
}

}  // namespace

int main() {
  test_bvnc();
  test_parse();
  test_derived();
  test_runtime_info();
  test_reported();
  if (g_failed) {
    printf("PvrRogueDeviceInfoTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueDeviceInfoTest: all passed\n");
  return 0;
}
