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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPowerTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

namespace hardware::amd_navi1x {

namespace pp = smu::pptable;
namespace ppt = smu::powerplay;
namespace feat = smu::feature;

const char* power_table_error_name(PowerTableError error) {
  switch (error) {
    case PowerTableError::kNone: return "ok";
    case PowerTableError::kNoPowerPlay: return "no power-play table";
    case PowerTableError::kPowerPlayRevision: return "power-play table revision";
    case PowerTableError::kPowerPlayTruncated: return "power-play table truncated";
    case PowerTableError::kNoDpmInfo: return "no smc_dpm_info table";
    case PowerTableError::kDpmInfoRevision: return "smc_dpm_info revision";
    case PowerTableError::kDpmInfoTruncated: return "smc_dpm_info truncated";
    case PowerTableError::kBadArgument: return "bad argument";
  }
  return "?";
}

namespace {

// Little-endian loads from a view the caller has already checked to hold the field.
uint32_t load_le(ConstByteView bytes, uint32_t offset, uint32_t width) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= uint32_t{bytes[offset + i]} << (8 * i);
  return value;
}
void store_le32(ByteView bytes, uint32_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

[[nodiscard]] bool table_view(const amd_atom::AmdAtomImage& image, uint32_t index, ConstByteView* view, uint8_t* frev, uint8_t* crev) {
  const amd_atom::AtomTable table = image.data_table(index);
  if (!table.present()) [[unlikely]] return false;
  ConstByteView out;
  if (!image.bytes().try_subview(table.offset, table.size, &out)) [[unlikely]] return false;
  *view = out;
  *frev = table.frev;
  *crev = table.crev;
  return true;
}

static_assert(smu::smc_dpm_info_v4_5::kBoardEnd - smu::smc_dpm_info_v4_5::kBoardStart == pp::kBoardReserved.end() - pp::kI2cControllers.offset,
              "the v4_5 board section must cover I2cControllers..BoardReserved of PPTable_t");
static_assert(smu::smc_dpm_info_v4_7::kBoardEnd - smu::smc_dpm_info_v4_7::kBoardStart == pp::kBoardReserved.end() - pp::kI2cControllers.offset,
              "the v4_7 board section must cover I2cControllers..BoardReserved of PPTable_t");
static_assert(ppt::kSmcPptable.bytes == pp::kBytes && ppt::kSmcPptable.end() == ppt::kBytes);

}  // namespace

PowerTableError find_power_tables(const amd_atom::AmdAtomImage& image, VbiosPowerTables* out) {
  VbiosPowerTables tables;
  if (!image.is_open()) [[unlikely]] return PowerTableError::kBadArgument;
  if (!table_view(image, amd_atom::data::kpowerplayinfo, &tables.powerplay, &tables.powerplay_frev, &tables.powerplay_crev)) [[unlikely]]
    return PowerTableError::kNoPowerPlay;
  if (!table_view(image, amd_atom::data::ksmc_dpm_info, &tables.dpm_info, &tables.dpm_info_frev, &tables.dpm_info_crev)) [[unlikely]]
    return PowerTableError::kNoDpmInfo;
  *out = tables;
  return PowerTableError::kNone;
}

uint8_t dpm_info_content_revision(Chip chip) {
  switch (chip) {
    case Chip::kNavi10:
    case Chip::kNavi14: return 5;
    case Chip::kNavi12: return 7;
    case Chip::kCyanSkillfish: return 0;
  }
  return 0;
}

PowerTableError build_pptable(Chip chip, const VbiosPowerTables& tables, bool gfxoff_allowed, ByteView pptable, PowerTableInfo* info) {
  const uint8_t content = dpm_info_content_revision(chip);
  if (content == 0 || pptable.size() != pp::kBytes) [[unlikely]] return PowerTableError::kBadArgument;
  // The power-play table.
  if (tables.powerplay.empty()) [[unlikely]] return PowerTableError::kNoPowerPlay;
  if (tables.powerplay_frev != ppt::kTableFormatRevision) [[unlikely]] return PowerTableError::kPowerPlayRevision;
  if (tables.powerplay.size() < ppt::kBytes) [[unlikely]] return PowerTableError::kPowerPlayTruncated;
  // smc_dpm_info: format 4, the chip's content revision, the whole structure. Both revisions have the same size and board section.
  if (tables.dpm_info.empty()) [[unlikely]] return PowerTableError::kNoDpmInfo;
  if (tables.dpm_info_frev != 4 || tables.dpm_info_crev != content) [[unlikely]] return PowerTableError::kDpmInfoRevision;
  static_assert(smu::smc_dpm_info_v4_5::kBytes == smu::smc_dpm_info_v4_7::kBytes &&
                smu::smc_dpm_info_v4_5::kBoardStart == smu::smc_dpm_info_v4_7::kBoardStart);
  if (tables.dpm_info.size() < smu::smc_dpm_info_v4_5::kBytes) [[unlikely]] return PowerTableError::kDpmInfoTruncated;

  // Everything is in range: copy, overlay, patch.
  const ConstByteView embedded = tables.powerplay.subview(ppt::kSmcPptable.offset, pp::kBytes);
  const ConstByteView board =
      tables.dpm_info.subview(smu::smc_dpm_info_v4_5::kBoardStart, smu::smc_dpm_info_v4_5::kBoardEnd - smu::smc_dpm_info_v4_5::kBoardStart);
  (void)pptable.copy_from(embedded);
  (void)pptable.subview(pp::kI2cControllers.offset, board.size()).copy_from(board);
  PowerTableInfo result;
  if (gfxoff_allowed) {
    const uint32_t overrides = load_le(pptable, pp::kDebugOverrides.offset, 4) | smu::debug_override::kDisableDfllPllShutdown;
    store_le32(pptable, pp::kDebugOverrides.offset, overrides);
    result.debug_override_added = true;
  }
  result.platform_caps = load_le(tables.powerplay, ppt::kPlatformCaps.offset, 4);
  result.software_shutdown_temp_c = static_cast<uint16_t>(load_le(tables.powerplay, ppt::kSoftwareShutdownTemp.offset, 2));
  result.edge_limit_c = static_cast<uint16_t>(load_le(pptable, pp::kTedgeLimit.offset, 2));
  result.hotspot_limit_c = static_cast<uint16_t>(load_le(pptable, pp::kThotspotLimit.offset, 2));
  result.memory_limit_c = static_cast<uint16_t>(load_le(pptable, pp::kTmemLimit.offset, 2));
  static_assert(pp::kPcieGenSpeed.elements == smu::constant::kNumLinkLevels && pp::kPcieLaneCount.elements == smu::constant::kNumLinkLevels);
  for (uint32_t i = 0; i < smu::constant::kNumLinkLevels; ++i) {
    result.pcie[i].generation = pptable[pp::kPcieGenSpeed.offset + i];
    result.pcie[i].width = pptable[pp::kPcieLaneCount.offset + i];
  }
  *info = result;
  return PowerTableError::kNone;
}

uint64_t allowed_features(const AllowedFeatureInputs& in) {
  const auto bit = [](uint8_t b) { return uint64_t{1} << b; };
  // 1. Always.
  uint64_t mask = bit(feat::kDpmPrefetcher) | bit(feat::kDpmMp0clk) | bit(feat::kRsmuSmnCg) | bit(feat::kDsSocclk) | bit(feat::kPpt) |
                  bit(feat::kTdc) | bit(feat::kGfxEdc) | bit(feat::kApccPlus) | bit(feat::kVr0hot) | bit(feat::kFanControl) |
                  bit(feat::kThermal) | bit(feat::kLedDisplay) | bit(feat::kDsLclk) | bit(feat::kDsDcefclk) | bit(feat::kFwDstate) |
                  bit(feat::kBaco) | bit(feat::kGfxSs) | bit(feat::kApccDfll) | bit(feat::kFwCtf) | bit(feat::kOutOfBandMonitor) |
                  bit(feat::kTempDependentVmin);
  // 2. The user's power-feature mask (GFXOFF also needs the chip's permission of section 16).
  namespace ppf = amd_fw::ppfeature;
  mask |= in.user.has(ppf::kSclkDpm) ? bit(feat::kDpmGfxclk) : 0;
  mask |= in.user.has(ppf::kPcieDpm) ? bit(feat::kDpmLink) : 0;
  mask |= in.user.has(ppf::kDcefclkDpm) ? bit(feat::kDpmDcefclk) : 0;
  mask |= in.user.has(ppf::kUlv) ? bit(feat::kGfxUlv) : 0;
  mask |= in.user.has(ppf::kSclkDeepSleep) ? bit(feat::kDsGfxclk) : 0;
  mask |= (in.user.has(ppf::kGfxoff) && in.gfxoff_allowed) ? bit(feat::kGfxoff) : 0;
  mask |= in.user.has(ppf::kSocclkDpm) ? bit(feat::kDpmSocclk) : 0;
  // 3. The power-gating flags of 15.3.
  const uint32_t pg_flags = in.chip ? in.chip->pg_flags : 0;
  mask |= (pg_flags & pg::kAthub) ? bit(feat::kAthubPg) : 0;
  mask |= (pg_flags & pg::kVcn) ? bit(feat::kVcnPg) : 0;
  mask |= (pg_flags & pg::kJpeg) ? bit(feat::kJpegPg) : 0;
  mask |= (pg_flags & pg::kMmhub) ? bit(feat::kMmhubPg) : 0;
  // 4. Memory-clock DPM, except on a secure Navi 10 of revision 0, which also loses DS_SOCCLK.
  const bool secure_navi10_rev0 = in.chip && in.chip->chip == Chip::kNavi10 && in.secure && in.revision == 0;
  if (secure_navi10_rev0) {
    mask &= ~bit(feat::kDsSocclk);
  } else if (in.uclk_dpm && in.user.has(ppf::kMclkDpm)) {
    mask |= bit(feat::kDpmUclk) | bit(feat::kMemVddciScaling) | bit(feat::kMemMvddScaling);
  }
  // 5. AC/DC switching by GPIO.
  mask |= in.acdc_gpio ? bit(feat::kAcdc) : 0;
  return mask;
}

}  // namespace hardware::amd_navi1x
