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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint8_t kSmcDpmInfoFrev = 4, kSmcDpmInfoCrev = 9;
constexpr int32_t kNoLowerLimitC = -273;   // the reference's thermal policy minimum (-273.15 C): no lower alert

// The reads of the fixed container fields: ByteReader at an absolute position, failing past the end.
bool u8_at(ConstByteView bytes, uint32_t offset, uint8_t* out) {
  ByteReader r(bytes);
  if (!r.seek(offset)) [[unlikely]] return false;
  *out = r.u8();
  return r.ok();
}
bool le16_at(ConstByteView bytes, uint32_t offset, uint16_t* out) {
  ByteReader r(bytes);
  if (!r.seek(offset)) [[unlikely]] return false;
  *out = r.le16();
  return r.ok();
}
bool le32_at(ConstByteView bytes, uint32_t offset, uint32_t* out) {
  ByteReader r(bytes);
  if (!r.seek(offset)) [[unlikely]] return false;
  *out = r.le32();
  return r.ok();
}

// The bytes of a VBIOS data table: its declared size from its start, inside the image.
bool data_table_bytes(const amd_atom::AmdAtomImage& image, uint8_t index, amd_atom::AtomTable* table, ConstByteView* out) {
  *table = image.data_table(index);
  if (!table->present()) return false;
  return image.bytes().try_subview(table->offset, table->size, out);
}

}  // namespace

const char* power_play_error_name(PowerPlayError error) {
  switch (error) {
    case PowerPlayError::kNone: return "ok";
    case PowerPlayError::kNotDiscrete: return "no power-play table of this MP1 version";
    case PowerPlayError::kNoTable: return "no power-play table";
    case PowerPlayError::kTruncated: return "power-play table truncated";
    case PowerPlayError::kBadRevision: return "power-play table of another format revision";
    case PowerPlayError::kBadLayout: return "power-play table offsets inconsistent";
    case PowerPlayError::kBadThermal: return "power-play table without a shutdown temperature";
    case PowerPlayError::kNoDpmInfo: return "no smc_dpm_info table";
    case PowerPlayError::kBadDpmInfo: return "smc_dpm_info of another revision or truncated";
    case PowerPlayError::kOutOfMemory: return "out of memory";
  }
  return "unknown";
}

const pplayout::PpTableLayout* pptable_layout(IpVersion mp1) {
  if (mp1.major != 11 || mp1.minor != 0) return nullptr;
  switch (mp1.revision) {
    case 7: case 11: case 12: return &pplayout::kSiennaCichlid;
    case 13: return &pplayout::kBeigeGoby;
    default: return nullptr;
  }
}

void AmdNavi2xPowerPlay::clear() {
  table_.clear();
  facts_ = PowerPlayFacts();
  source_ = PowerPlaySource::kNone;
}

PowerPlayError AmdNavi2xPowerPlay::build(ConstByteView container, ConstByteView dpm_info, IpVersion mp1, PowerPlaySource source) {
  clear();
  const pplayout::PpTableLayout* layout = pptable_layout(mp1);
  if (!layout) [[unlikely]] return PowerPlayError::kNotDiscrete;

  // The container (atom_common_table_header: u16 size, u8 format revision, u8 content revision).
  uint16_t declared = 0, table_size = 0, shutdown = 0;
  uint8_t frev = 0, controller = 0;
  uint32_t caps = 0;
  if (container.size() < ppcontainer::kFixedBytes || !le16_at(container, 0, &declared) || !u8_at(container, 2, &frev) ||
      !le16_at(container, ppcontainer::kTableSizeOffset, &table_size) || !le32_at(container, ppcontainer::kPlatformCapsOffset, &caps) ||
      !u8_at(container, ppcontainer::kThermalControllerOffset, &controller) ||
      !le16_at(container, ppcontainer::kShutdownTempOffset, &shutdown)) [[unlikely]] {
    return PowerPlayError::kTruncated;
  }
  if (frev != ppcontainer::kFormatRevision) [[unlikely]] return PowerPlayError::kBadRevision;
  if (table_size < ppcontainer::kFixedBytes) [[unlikely]] return PowerPlayError::kBadLayout;
  // The table's own size bounds what is read (a VBIOS table view may be the declared size already; a firmware entry is its size).
  const uint64_t limit = declared < container.size() ? declared : container.size();
  if (uint64_t{layout->bytes} > limit || table_size > limit - layout->bytes) [[unlikely]] return PowerPlayError::kTruncated;
  if (shutdown == 0) [[unlikely]] return PowerPlayError::kBadThermal;
  ConstByteView embedded;
  if (!container.try_subview(table_size, layout->bytes, &embedded)) [[unlikely]] return PowerPlayError::kTruncated;

  // smc_dpm_info 4.9: its board section replaces the PPTable's.
  uint16_t dpm_declared = 0;
  uint8_t dpm_frev = 0, dpm_crev = 0;
  if (dpm_info.empty()) [[unlikely]] return PowerPlayError::kNoDpmInfo;
  if (!le16_at(dpm_info, 0, &dpm_declared) || !u8_at(dpm_info, 2, &dpm_frev) || !u8_at(dpm_info, 3, &dpm_crev)) [[unlikely]] {
    return PowerPlayError::kBadDpmInfo;
  }
  if (dpm_frev != kSmcDpmInfoFrev || dpm_crev != kSmcDpmInfoCrev || dpm_declared < pplayout::kSmcDpmInfoV49Bytes ||
      dpm_info.size() < pplayout::kSmcDpmInfoV49Bytes) [[unlikely]] {
    return PowerPlayError::kBadDpmInfo;
  }
  ConstByteView board;
  if (!dpm_info.try_subview(pplayout::kSmcDpmInfoV49BoardBegin, pplayout::kSmcDpmInfoV49BoardEnd - pplayout::kSmcDpmInfoV49BoardBegin,
                            &board)) [[unlikely]] {
    return PowerPlayError::kBadDpmInfo;
  }

  if (!table_.append(embedded)) [[unlikely]] return PowerPlayError::kOutOfMemory;
  ByteView target;
  if (!table_.writable_view().try_subview(layout->board_begin, layout->board_end - layout->board_begin, &target) ||
      !target.copy_from(board)) [[unlikely]] {
    table_.clear();
    return PowerPlayError::kBadLayout;   // the generated layout's static_assert makes the sections equal: not reached
  }
  for (uint32_t i = 0; i < layout->temperature_count && i < pplayout::kSiennaCichlid.temperature_count; ++i) {
    uint16_t value = 0;
    if (!le16_at(table_.view(), layout->temperature_limit + 2 * i, &value)) [[unlikely]] {
      table_.clear();
      return PowerPlayError::kTruncated;
    }
    facts_.temperature_limit[i] = value;
  }
  facts_.platform_caps = caps;
  facts_.thermal_controller_type = controller;
  facts_.software_shutdown_c = shutdown;
  source_ = source;
  return PowerPlayError::kNone;
}

PowerPlayError AmdNavi2xPowerPlay::build_from(const amd_atom::AmdAtomImage& vbios, uint32_t pptable_id, ConstByteView smc_file,
                                              bool virtual_function, IpVersion mp1) {
  clear();
  if (!pptable_layout(mp1)) [[unlikely]] return PowerPlayError::kNotDiscrete;
  if (!vbios.is_open()) [[unlikely]] return PowerPlayError::kNoTable;
  amd_atom::AtomTable dpm_table;
  ConstByteView dpm_info;
  if (!data_table_bytes(vbios, amd_atom::data::ksmc_dpm_info, &dpm_table, &dpm_info)) [[unlikely]] return PowerPlayError::kNoDpmInfo;
  // 8.8: a non-zero pptable ID selects the SMU file's table (not on a virtual function, whose host owns the power-play table choice).
  if (pptable_id != 0 && !virtual_function) {
    ConstByteView container;
    if (amd_fw::smc_pptable(smc_file, pptable_id, &container) != amd_fw::HeaderError::None) [[unlikely]] return PowerPlayError::kNoTable;
    return build(container, dpm_info, mp1, PowerPlaySource::kSmuFirmware);
  }
  amd_atom::AtomTable pp_table;
  ConstByteView container;
  if (!data_table_bytes(vbios, amd_atom::data::kpowerplayinfo, &pp_table, &container)) [[unlikely]] return PowerPlayError::kNoTable;
  return build(container, dpm_info, mp1, PowerPlaySource::kVbios);
}

SmuStartInputs AmdNavi2xPowerPlay::smu_inputs() const {
  SmuStartInputs inputs;
  if (!ready()) return inputs;
  inputs.config.pptable = table_.view();
  inputs.config.acdc_gpio = facts_.acdc_gpio();
  inputs.thermal_known = true;
  inputs.thermal_minimum_c = kNoLowerLimitC;
  inputs.shutdown_c = facts_.software_shutdown_c;
  return inputs;
}

}  // namespace hardware::amd_navi2x
