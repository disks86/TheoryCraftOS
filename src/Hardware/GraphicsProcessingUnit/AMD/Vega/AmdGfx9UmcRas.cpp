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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9UmcRas.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_gfx9 {

using namespace umc_reg;

namespace {

// PCIE_INDEX2 / PCIE_DATA2 of NBIO segment 0 (7.1 step 1).
constexpr uint32_t kPcieIndex2 = 0x00E;
constexpr uint32_t kPcieData2 = 0x00F;

// 9.8 channel index tables (row: UMC instance, column: channel). Short enough to keep here rather than generate.
constexpr uint8_t kChannelIndex61[8][4] = {
    {2, 18, 11, 27}, {4, 20, 13, 29}, {1, 17, 8, 24}, {7, 23, 14, 30},
    {10, 26, 3, 19}, {12, 28, 5, 21}, {9, 25, 0, 16}, {15, 31, 6, 22},
};
constexpr uint8_t kChannelIndex67[2][4][8] = {
    {
        {19, 11, 15, 7, 3, 27, 31, 23},
        {9, 1, 5, 29, 25, 17, 21, 13},
        {28, 20, 24, 16, 12, 4, 8, 0},
        {6, 30, 2, 26, 22, 14, 18, 10},
    },
    {
        {28, 20, 24, 16, 12, 4, 8, 0},
        {6, 30, 2, 26, 22, 14, 18, 10},
        {19, 11, 15, 7, 3, 27, 31, 23},
        {9, 1, 5, 29, 25, 17, 21, 13},
    },
};

constexpr uint32_t kUmc67RegisterChannels = 4;   // the 32 channels in register groups of 4

// 9.2 PCS status registers.
constexpr PcsLink kPcsVega20[] = {
    {0x11AF0210, 0, false, false}, {0x11BF0210, 0, false, false},
    {0x11CF0210, 0, false, true},  {0x11DF0210, 0, false, true},
};
constexpr PcsLink kPcsArcturus[] = {
    {0x11AF0210, 0, false, false}, {0x11BF0210, 0, false, false}, {0x11FF0210, 0, false, false},
    {0x120F0210, 0, false, false}, {0x121F0210, 0, false, false}, {0x122F0210, 0, false, false},
    {0x11CF0210, 0, false, true},  {0x11DF0210, 0, false, true},
};
constexpr PcsLink kPcsAldebaran[] = {
    {0x11A0020C, 0x11A00218, true, false}, {0x11B0020C, 0x11B00218, true, false}, {0x11C0020C, 0x11C00218, true, false},
    {0x11D0020C, 0x11D00218, true, false}, {0x11E0020C, 0x11E00218, true, false}, {0x11F0020C, 0x11F00218, true, false},
    {0x1200020C, 0x12000218, true, false}, {0x1210020C, 0x12100218, true, false},
    {0x12200210, 0x12200218, false, true}, {0x12300210, 0x12300218, false, true},
};
static_assert(sizeof(kPcsAldebaran) / sizeof(kPcsAldebaran[0]) == kPcsMaxLinks);

constexpr uint64_t smn_byte(uint32_t dword) { return uint64_t{dword} * 4; }

}  // namespace

Optional<UmcGeometry> umc_geometry(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return UmcGeometry{8, 4, 0x800, kEccErrCntSel61, kEccErrCnt61, false};
    case Chip::kArcturus: return UmcGeometry{8, 4, 0x400, kEccErrCntSel61, kEccErrCnt61, false};
    case Chip::kAldebaran: return UmcGeometry{4, 8, 0x400, kEccErrCntSel67, kEccErrCnt67, true};
    default: return Optional<UmcGeometry>();
  }
}

Optional<uint32_t> umc_channel_dword(Chip chip, uint32_t umc, uint32_t channel) {
  const Optional<UmcGeometry> g = umc_geometry(chip);
  if (!g || umc >= g->umcs || channel >= g->channels) [[unlikely]] return Optional<uint32_t>();
  uint32_t register_umc = umc, register_channel = channel;
  if (g->umc67) {
    const uint32_t index = umc * g->channels + channel;
    register_umc = index / kUmc67RegisterChannels;
    register_channel = index % kUmc67RegisterChannels;
  }
  return kSegmentBase + register_umc * kInstanceStride + register_channel * g->channel_offset;
}

Optional<uint32_t> umc_channel_index(Chip chip, uint32_t die, uint32_t umc, uint32_t channel) {
  const Optional<UmcGeometry> g = umc_geometry(chip);
  if (!g || umc >= g->umcs || channel >= g->channels) [[unlikely]] return Optional<uint32_t>();
  if (g->umc67) return uint32_t{kChannelIndex67[die & 1u][umc][channel]};
  return uint32_t{kChannelIndex61[umc][channel]};
}

uint64_t umc61_physical_address(uint64_t err, uint32_t channel_index) {
  return ((err & ~uint64_t{0xFF}) << 5) | (uint64_t{channel_index} << 8) | (err & 0xFF);
}

uint64_t umc67_physical_address(uint64_t err, uint32_t channel_index, const UmcDfHash& hash) {
  const uint64_t pa = umc61_physical_address(err, channel_index);
  // Each hash term is masked by its enable, so the bit is computed without branches.
  const uint64_t bit = ((channel_index >> 4) & 1u) ^ (((pa >> 20) & 1u) & uint64_t{hash.hash_64k}) ^
                       (((pa >> 25) & 1u) & uint64_t{hash.hash_2m}) ^ (((pa >> 34) & 1u) & uint64_t{hash.hash_1g});
  return (pa & ~(uint64_t{1} << 12)) | (bit << 12);
}

UmcDfHash df_hash_from_global_ctrl(uint32_t df_global_ctrl) {
  UmcDfHash hash;
  hash.hash_64k = reg::df::kDfCsUmcAon0DfGlobalCtrl_GlbHashIntlvCtl64K.take(df_global_ctrl) != 0;
  hash.hash_2m = reg::df::kDfCsUmcAon0DfGlobalCtrl_GlbHashIntlvCtl2M.take(df_global_ctrl) != 0;
  hash.hash_1g = reg::df::kDfCsUmcAon0DfGlobalCtrl_GlbHashIntlvCtl1G.take(df_global_ctrl) != 0;
  return hash;
}

Optional<UmcDfHash> read_df_hash(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases) {
  const uint32_t df = chip_info(chip).ip.df;
  if ((df >> 16) != 0x0306u) return Optional<UmcDfHash>();   // DF 3.6 only (Vega.KernelRegisters.md)
  if (bases.df == 0) [[unlikely]] return Optional<UmcDfHash>();
  const uint32_t value = mmio.read(bases.df + reg::df::kDfCsUmcAon0DfGlobalCtrl.offset);
  if (value == 0xFFFFFFFFu) [[unlikely]] return Optional<UmcDfHash>();   // a lost device
  return df_hash_from_global_ctrl(value);
}

void umc67_retired_addresses(uint64_t physical_address, uint64_t (&out)[kUmc67RetiredPages]) {
  constexpr uint32_t kColumnShift = 17;   // C2-C4 at bits 19:17
  constexpr uint64_t kRow14 = uint64_t{1} << 34;
  const uint64_t base = physical_address & ~(uint64_t{7} << kColumnShift);
  for (uint32_t column = 0; column < 8; ++column) {
    const uint64_t page = base | (uint64_t{column} << kColumnShift);
    out[2 * column] = page;
    out[2 * column + 1] = page ^ kRow14;
  }
}

bool umc_status_uncorrectable(uint64_t status) {
  return (status & kStatusVal) != 0 && (status & kStatusUncorrectable) != 0;
}

bool umc_status_correctable(uint64_t status, bool umc67) {
  const bool valid_cecc = (status & kStatusVal) != 0 && (status & kStatusCecc) != 0;
  const bool sram = ((status >> kStatusErrorCodeExtShift) & kStatusErrorCodeExtMask) == kStatusSramCorrectableExt;
  return valid_cecc && (umc67 || sram);
}

uint32_t umc_ecc_table_version(Chip chip, uint32_t smu_version) {
  if (chip != Chip::kAldebaran) return 0;
  if (smu_version >= kSmuEccTableV2) return 2;
  return smu_version >= kSmuEccTableV1 ? 1u : 0u;
}

UmcStatus parse_ecc_entry(ConstByteView table, uint32_t version, uint32_t index, UmcEccEntry* out) {
  if ((version != 1 && version != 2) || index >= kEccTableEntries) [[unlikely]] return UmcStatus::kBadArgument;
  const uint64_t entry_bytes = version == 2 ? kEccTableEntryBytesV2 : kEccTableEntryBytesV1;
  const uint64_t start = entry_bytes * index;
  if (table.size() < start || table.size() - start < entry_bytes) [[unlikely]] return UmcStatus::kBadTable;
  ByteReader reader(table.subview(start, entry_bytes));
  UmcEccEntry entry;
  entry.status = reader.le64();
  entry.address = reader.le64();
  entry.ce_count_lo_chip = reader.le16();
  entry.ce_count_hi_chip = reader.le16();
  (void)reader.le32();   // padding
  if (version == 2) entry.ce_address = reader.le64();
  if (!reader.ok()) [[unlikely]] return UmcStatus::kBadTable;
  *out = entry;
  return UmcStatus::kOk;
}

// --- AmdGfx9UmcRas ---

AmdGfx9UmcRas::AmdGfx9UmcRas(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, const UmcRasParams& params)
    : mmio_(mmio), chip_(chip), geometry_(umc_geometry(chip)), params_(params) {
  mmio_.set_pcie_pair(bases.nbio[0] + kPcieIndex2, bases.nbio[0] + kPcieData2, 0);
}

bool AmdGfx9UmcRas::supported(Chip chip) { return umc_geometry(chip).has_value(); }

UmcStatus AmdGfx9UmcRas::usable(bool needs_platform) const {
  if (!geometry_ || (geometry_->umc67 && params_.cpu_attached_xgmi)) [[unlikely]] return UmcStatus::kAbsent;
  // 9.8: only the query is bracketed by the Arcturus DF C-state message; the counter initialisation runs before the SMU is up (7.2
  // step 5.7 comes before the PSP load of 7.4) and needs none.
  if (needs_platform && chip_ == Chip::kArcturus && params_.platform == nullptr) [[unlikely]] return UmcStatus::kBadArgument;
  return UmcStatus::kOk;
}

bool AmdGfx9UmcRas::rsmu_enter(IndexMode* mode) {
  mode->was_enabled = false;
  if (chip_ != Chip::kVega20 && chip_ != Chip::kArcturus) return true;
  uint32_t value = 0;
  if (!mmio_.pcie_read(smn_byte(kRsmuUmcIndexDword), &value)) [[unlikely]] return false;
  if ((value & kRsmuUmcIndexModeEn) == 0) return true;
  mode->was_enabled = true;
  return mmio_.pcie_write(smn_byte(kRsmuUmcIndexDword), value & ~kRsmuUmcIndexModeEn);
}

bool AmdGfx9UmcRas::rsmu_leave(const IndexMode& mode) {
  if (!mode.was_enabled) return true;
  uint32_t value = 0;
  if (!mmio_.pcie_read(smn_byte(kRsmuUmcIndexDword), &value)) [[unlikely]] return false;
  return mmio_.pcie_write(smn_byte(kRsmuUmcIndexDword), value | kRsmuUmcIndexModeEn);
}

bool AmdGfx9UmcRas::select_chip(uint32_t dword, uint32_t chip_select) {
  const uint64_t address = smn_byte(dword + geometry_->ecc_cnt_sel);
  uint32_t value = 0;
  if (!mmio_.pcie_read(address, &value)) [[unlikely]] return false;
  value = (value & ~kCntSelCsMask) | (chip_select & kCntSelCsMask);
  if (!geometry_->umc67) value = (value & ~kCntSelIntMask) | (1u << kCntSelIntShift);
  return mmio_.pcie_write(address, value);
}

UmcStatus AmdGfx9UmcRas::init_locked() {
  for (uint32_t umc = 0; umc < geometry_->umcs; ++umc) {
    for (uint32_t channel = 0; channel < geometry_->channels; ++channel) {
      const uint32_t dword = *umc_channel_dword(chip_, umc, channel);
      for (uint32_t chip_select = 0; chip_select < 2; ++chip_select) {
        if (!select_chip(dword, chip_select)) [[unlikely]] return UmcStatus::kSmnFailed;
        if (!mmio_.pcie_write(smn_byte(dword + geometry_->ecc_cnt), kCounterInitial)) [[unlikely]] return UmcStatus::kSmnFailed;
      }
    }
  }
  return UmcStatus::kOk;
}

UmcStatus AmdGfx9UmcRas::init() {
  kernel::ScopedMutex guard(mutex_);
  const UmcStatus status = usable(false);
  if (status != UmcStatus::kOk) [[unlikely]] return status;
  IndexMode mode;
  if (!rsmu_enter(&mode)) [[unlikely]] return UmcStatus::kSmnFailed;
  const UmcStatus result = init_locked();
  if (!rsmu_leave(mode)) [[unlikely]] return UmcStatus::kSmnFailed;
  return result;
}

UmcStatus AmdGfx9UmcRas::count_channel(uint32_t dword, UmcQuery* out) {
  for (uint32_t chip_select = 0; chip_select < 2; ++chip_select) {
    if (!select_chip(dword, chip_select)) [[unlikely]] return UmcStatus::kSmnFailed;
    uint32_t count = 0;
    if (!mmio_.pcie_read(smn_byte(dword + geometry_->ecc_cnt), &count)) [[unlikely]] return UmcStatus::kSmnFailed;
    // The counter starts at kCounterInitial, which is 0 (9.8), so the field is the count itself.
    static_assert(kCounterInitial == 0);
    out->correctable += count & kCntMask;
  }
  uint64_t status = 0;
  if (!mmio_.pcie_read64(smn_byte(dword + kStatusT0), &status)) [[unlikely]] return UmcStatus::kSmnFailed;
  if (status == ~uint64_t{0}) [[unlikely]] return UmcStatus::kDeviceLost;
  out->correctable += umc_status_correctable(status, geometry_->umc67);
  out->uncorrectable += umc_status_uncorrectable(status);
  return UmcStatus::kOk;
}

void AmdGfx9UmcRas::add_record(const UmcErrorRecord& record, UmcQuery* out, ArrayView<UmcErrorRecord> records) const {
  if (out->records < records.size()) records[out->records] = record;
  ++out->records;
}

void AmdGfx9UmcRas::add_uncorrectable_address(uint64_t err, uint32_t umc, uint32_t channel, UmcQuery* out,
                                              ArrayView<UmcErrorRecord> records) const {
  const uint32_t index = *umc_channel_index(chip_, params_.die_id, umc, channel);
  UmcErrorRecord record;
  record.umc = static_cast<uint8_t>(umc);
  record.channel = static_cast<uint8_t>(channel);
  record.channel_index = static_cast<uint8_t>(index);
  record.uncorrectable = true;
  if (!geometry_->umc67) {
    record.address = umc61_physical_address(err, index);
    add_record(record, out, records);
    return;
  }
  uint64_t pages[kUmc67RetiredPages];
  umc67_retired_addresses(umc67_physical_address(err, index, params_.hash), pages);
  for (const uint64_t page : pages) {
    record.address = page;
    add_record(record, out, records);
  }
}

UmcStatus AmdGfx9UmcRas::address_channel(uint32_t dword, uint32_t umc, uint32_t channel, UmcQuery* out,
                                         ArrayView<UmcErrorRecord> records) {
  const uint64_t status_address = smn_byte(dword + kStatusT0);
  uint64_t status = 0;
  if (!mmio_.pcie_read64(status_address, &status)) [[unlikely]] return UmcStatus::kSmnFailed;
  if (status == 0) return UmcStatus::kOk;
  if (status == ~uint64_t{0}) [[unlikely]] return UmcStatus::kDeviceLost;
  if ((status & kStatusVal) != 0 && (status & kStatusUecc) != 0) {
    uint64_t raw = 0;
    if (!mmio_.pcie_read64(smn_byte(dword + kAddrT0), &raw)) [[unlikely]] return UmcStatus::kSmnFailed;
    uint64_t err = raw & kAddrErrorAddrMask;
    if (!geometry_->umc67) {
      const uint32_t lsb = static_cast<uint32_t>((raw >> kAddrLsbShift) & kAddrLsbMask);   // at most 63
      err &= ~((uint64_t{1} << lsb) - 1);
    }
    add_uncorrectable_address(err, umc, channel, out, records);
  }
  if (!mmio_.pcie_write64(status_address, 0)) [[unlikely]] return UmcStatus::kSmnFailed;
  return UmcStatus::kOk;
}

UmcStatus AmdGfx9UmcRas::query(UmcQuery* out, ArrayView<UmcErrorRecord> records) {
  *out = UmcQuery();
  kernel::ScopedMutex guard(mutex_);
  const UmcStatus status = usable(true);
  if (status != UmcStatus::kOk) [[unlikely]] return status;
  const bool arcturus = chip_ == Chip::kArcturus;
  if (arcturus && !params_.platform->set_df_cstate_allowed(false)) out->df_cstate_failed = true;
  IndexMode mode;
  UmcStatus result = rsmu_enter(&mode) ? UmcStatus::kOk : UmcStatus::kSmnFailed;
  // 1-2: counts of every channel.
  for (uint32_t umc = 0; umc < geometry_->umcs && result == UmcStatus::kOk; ++umc) {
    for (uint32_t channel = 0; channel < geometry_->channels && result == UmcStatus::kOk; ++channel) {
      result = count_channel(*umc_channel_dword(chip_, umc, channel), out);
    }
  }
  // 3: the counters reset as in the initialisation.
  if (result == UmcStatus::kOk) result = init_locked();
  // 4: error addresses and the STATUST0 clear.
  for (uint32_t umc = 0; umc < geometry_->umcs && result == UmcStatus::kOk; ++umc) {
    for (uint32_t channel = 0; channel < geometry_->channels && result == UmcStatus::kOk; ++channel) {
      result = address_channel(*umc_channel_dword(chip_, umc, channel), umc, channel, out, records);
    }
  }
  if (!rsmu_leave(mode) && result == UmcStatus::kOk) [[unlikely]] result = UmcStatus::kSmnFailed;
  if (arcturus && !params_.platform->set_df_cstate_allowed(true)) out->df_cstate_failed = true;
  return result;
}

UmcStatus AmdGfx9UmcRas::query_ecc_table(ConstByteView table, uint32_t version, UmcQuery* out,
                                         ArrayView<UmcErrorRecord> records) const {
  *out = UmcQuery();
  const UmcStatus status = usable(false);
  if (status != UmcStatus::kOk) [[unlikely]] return status;
  if (!geometry_->umc67 || (version != 1 && version != 2)) [[unlikely]] return UmcStatus::kBadArgument;
  const uint64_t entry_bytes = version == 2 ? kEccTableEntryBytesV2 : kEccTableEntryBytesV1;
  if (table.size() < entry_bytes * kEccTableEntries) [[unlikely]] return UmcStatus::kBadTable;   // nothing counted from half a table
  for (uint32_t umc = 0; umc < geometry_->umcs; ++umc) {
    for (uint32_t channel = 0; channel < geometry_->channels; ++channel) {
      UmcEccEntry entry;
      const UmcStatus parsed = parse_ecc_entry(table, version, umc * geometry_->channels + channel, &entry);
      if (parsed != UmcStatus::kOk) [[unlikely]] return parsed;
      out->correctable += uint64_t{entry.ce_count_lo_chip} + entry.ce_count_hi_chip;
      out->correctable += umc_status_correctable(entry.status, true);
      out->uncorrectable += umc_status_uncorrectable(entry.status);
      const bool valid = (entry.status & kStatusVal) != 0;
      if (valid && (entry.status & kStatusUecc) != 0) {
        add_uncorrectable_address(entry.address & kAddrErrorAddrMask, umc, channel, out, records);
      }
      if (version == 2 && valid && (entry.status & kStatusCecc) != 0) {
        const uint32_t index = *umc_channel_index(chip_, params_.die_id, umc, channel);
        UmcErrorRecord record;
        record.address = umc67_physical_address(entry.ce_address & kAddrErrorAddrMask, index, params_.hash);
        record.umc = static_cast<uint8_t>(umc);
        record.channel = static_cast<uint8_t>(channel);
        record.channel_index = static_cast<uint8_t>(index);
        record.uncorrectable = false;
        add_record(record, out, records);
      }
    }
  }
  return UmcStatus::kOk;
}

UmcStatus AmdGfx9UmcRas::poison_mode(bool* enabled) {
  *enabled = false;
  kernel::ScopedMutex guard(mutex_);
  const UmcStatus status = usable(false);
  if (status != UmcStatus::kOk) [[unlikely]] return status;
  if (!geometry_->umc67) return UmcStatus::kAbsent;
  uint32_t value = 0;
  if (!mmio_.pcie_read(smn_byte(*umc_channel_dword(chip_, 0, 0) + kEccCtrl67), &value)) [[unlikely]] return UmcStatus::kSmnFailed;
  *enabled = (value & kEccCtrlUcFatalEn) == 0;
  return UmcStatus::kOk;
}

// --- PCS ---

ArrayView<const PcsLink> pcs_links(Chip chip) {
  switch (chip) {
    case Chip::kVega20: return ArrayView<const PcsLink>(kPcsVega20, sizeof(kPcsVega20) / sizeof(kPcsVega20[0]));
    case Chip::kArcturus: return ArrayView<const PcsLink>(kPcsArcturus, sizeof(kPcsArcturus) / sizeof(kPcsArcturus[0]));
    case Chip::kAldebaran: return ArrayView<const PcsLink>(kPcsAldebaran, sizeof(kPcsAldebaran) / sizeof(kPcsAldebaran[0]));
    default: return ArrayView<const PcsLink>();
  }
}

AmdGfx9PcsRas::AmdGfx9PcsRas(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases) : mmio_(mmio), links_(pcs_links(chip)) {
  mmio_.set_pcie_pair(bases.nbio[0] + kPcieIndex2, bases.nbio[0] + kPcieData2, 0);
}

UmcStatus AmdGfx9PcsRas::query(PcsQuery* out) {
  *out = PcsQuery();
  if (links_.size() == 0) [[unlikely]] return UmcStatus::kAbsent;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < links_.size(); ++i) {
    const PcsLink& link = links_[i];
    uint32_t status = 0;
    if (!mmio_.pcie_read(link.status, &status)) [[unlikely]] return UmcStatus::kSmnFailed;
    if (status == 0) continue;
    if (link.mask != 0) {
      uint32_t mask = 0;
      if (!mmio_.pcie_read(link.mask, &mask)) [[unlikely]] return UmcStatus::kSmnFailed;
      status &= ~mask;
    }
    const uint32_t counted = status & (link.xgmi3x16 ? kPcsXgmi3x16ErrorBits : kPcsGopx16ErrorBits);
    out->uncorrectable += static_cast<uint32_t>(__builtin_popcount(counted));
    out->links_in_error |= uint32_t{counted != 0} << i;
  }
  return UmcStatus::kOk;
}

UmcStatus AmdGfx9PcsRas::reset() {
  if (links_.size() == 0) [[unlikely]] return UmcStatus::kAbsent;
  kernel::ScopedMutex guard(mutex_);
  for (const PcsLink& link : links_) {
    if (!mmio_.pcie_write(link.status, 0xFFFFFFFFu) || !mmio_.pcie_write(link.status, 0)) [[unlikely]] return UmcStatus::kSmnFailed;
  }
  return UmcStatus::kOk;
}

}  // namespace hardware::amd_gfx9
