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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPowerplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"

namespace hardware::amd_fw {

using swsmu::Table;

bool powerplay_chip(Chip chip, PowerplayChip* out) {
  switch (chip) {
    case Chip::Vega10: *out = PowerplayChip::Vega10; return true;
    case Chip::Vega12: *out = PowerplayChip::Vega12; return true;
    case Chip::Vega20: *out = PowerplayChip::Vega20; return true;
    case Chip::Raven: case Chip::Raven2: case Chip::Picasso: *out = PowerplayChip::Raven; return true;
    default: return false;
  }
}

namespace {

// The message sets, in the order of PowerplayMessages, from the generated ppsmc namespaces.
constexpr PowerplayMessages vega10_messages() {
  namespace m = ppsmc::vega10_ppsmc;
  PowerplayMessages p = {};
  p.get_smu_version = m::PPSMC_MSG_GetSmuVersion;
  p.get_driver_if_version = m::PPSMC_MSG_GetDriverIfVersion;
  p.set_driver_dram_high = m::PPSMC_MSG_SetDriverDramAddrHigh;
  p.set_driver_dram_low = m::PPSMC_MSG_SetDriverDramAddrLow;
  p.set_tools_dram_high = m::PPSMC_MSG_SetToolsDramAddrHigh;
  p.set_tools_dram_low = m::PPSMC_MSG_SetToolsDramAddrLow;
  p.smu2dram = m::PPSMC_MSG_TransferTableSmu2Dram;
  p.dram2smu = m::PPSMC_MSG_TransferTableDram2Smu;
  p.num_displays = m::PPSMC_MSG_NumOfDisplays;
  p.enable_features = m::PPSMC_MSG_EnableSmuFeatures;
  p.disable_features = m::PPSMC_MSG_DisableSmuFeatures;
  p.min_deep_sleep_dcefclk = m::PPSMC_MSG_SetMinDeepSleepDcefclk;
  p.run_btc = m::PPSMC_MSG_RunBtc;
  p.run_acg_btc = m::PPSMC_MSG_RunAcgBtc;
  p.overdrive_percentage = m::PPSMC_MSG_OverDriveSetPercentage;
  p.uclk_fast_switch = m::PPSMC_MSG_SetUclkFastSwitch;
  p.configure_telemetry = m::PPSMC_MSG_ConfigureTelemetry;
  p.set_floor_soc_voltage = m::PPSMC_MSG_SetFloorSocVoltage;
  return p;
}

constexpr PowerplayMessages vega12_messages() {
  namespace m = ppsmc::vega12_ppsmc;
  PowerplayMessages p = {};
  p.get_smu_version = m::PPSMC_MSG_GetSmuVersion;
  p.get_driver_if_version = m::PPSMC_MSG_GetDriverIfVersion;
  p.set_driver_dram_high = m::PPSMC_MSG_SetDriverDramAddrHigh;
  p.set_driver_dram_low = m::PPSMC_MSG_SetDriverDramAddrLow;
  p.set_tools_dram_high = m::PPSMC_MSG_SetToolsDramAddrHigh;
  p.set_tools_dram_low = m::PPSMC_MSG_SetToolsDramAddrLow;
  p.smu2dram = m::PPSMC_MSG_TransferTableSmu2Dram;
  p.dram2smu = m::PPSMC_MSG_TransferTableDram2Smu;
  p.num_displays = m::PPSMC_MSG_NumOfDisplays;
  p.set_allowed_high = m::PPSMC_MSG_SetAllowedFeaturesMaskHigh;
  p.set_allowed_low = m::PPSMC_MSG_SetAllowedFeaturesMaskLow;
  p.enable_all = m::PPSMC_MSG_EnableAllSmuFeatures;
  p.get_enabled_high = m::PPSMC_MSG_GetEnabledSmuFeaturesHigh;
  p.get_enabled_low = m::PPSMC_MSG_GetEnabledSmuFeaturesLow;
  p.enable_features = m::PPSMC_MSG_EnableSmuFeaturesLow;
  p.disable_features = m::PPSMC_MSG_DisableSmuFeaturesLow;
  p.min_deep_sleep_dcefclk = m::PPSMC_MSG_SetMinDeepSleepDcefclk;
  p.run_btc = m::PPSMC_MSG_RunBtc;
  p.run_acg_btc = m::PPSMC_MSG_RunAcgBtc;
  p.override_pcie = m::PPSMC_MSG_OverridePcieParameters;
  p.overdrive_percentage = m::PPSMC_MSG_OverDriveSetPercentage;
  p.uclk_fast_switch = m::PPSMC_MSG_SetUclkFastSwitch;
  p.get_min_dpm = m::PPSMC_MSG_GetMinDpmFreq;
  p.get_max_dpm = m::PPSMC_MSG_GetMaxDpmFreq;
  p.get_dc_mode_max_dpm = m::PPSMC_MSG_GetDcModeMaxDpmFreq;
  p.get_ppt_limit = m::PPSMC_MSG_GetPptLimit;
  p.set_floor_soc_voltage = m::PPSMC_MSG_SetFloorSocVoltage;
  return p;
}

constexpr PowerplayMessages vega20_messages() {
  namespace m = ppsmc::vega20_ppsmc;
  PowerplayMessages p = {};
  p.get_smu_version = m::PPSMC_MSG_GetSmuVersion;
  p.get_driver_if_version = m::PPSMC_MSG_GetDriverIfVersion;
  p.set_driver_dram_high = m::PPSMC_MSG_SetDriverDramAddrHigh;
  p.set_driver_dram_low = m::PPSMC_MSG_SetDriverDramAddrLow;
  p.set_tools_dram_high = m::PPSMC_MSG_SetToolsDramAddrHigh;
  p.set_tools_dram_low = m::PPSMC_MSG_SetToolsDramAddrLow;
  p.smu2dram = m::PPSMC_MSG_TransferTableSmu2Dram;
  p.dram2smu = m::PPSMC_MSG_TransferTableDram2Smu;
  p.num_displays = m::PPSMC_MSG_NumOfDisplays;
  p.set_allowed_high = m::PPSMC_MSG_SetAllowedFeaturesMaskHigh;
  p.set_allowed_low = m::PPSMC_MSG_SetAllowedFeaturesMaskLow;
  p.enable_all = m::PPSMC_MSG_EnableAllSmuFeatures;
  p.get_enabled_high = m::PPSMC_MSG_GetEnabledSmuFeaturesHigh;
  p.get_enabled_low = m::PPSMC_MSG_GetEnabledSmuFeaturesLow;
  p.enable_features = m::PPSMC_MSG_EnableSmuFeaturesLow;
  p.disable_features = m::PPSMC_MSG_DisableSmuFeaturesLow;
  p.min_deep_sleep_dcefclk = m::PPSMC_MSG_SetMinDeepSleepDcefclk;
  p.run_btc = m::PPSMC_MSG_RunBtc;
  p.run_afll_btc = m::PPSMC_MSG_RunAfllBtc;
  p.override_pcie = m::PPSMC_MSG_OverridePcieParameters;
  p.overdrive_percentage = m::PPSMC_MSG_OverDriveSetPercentage;
  p.uclk_fast_switch = m::PPSMC_MSG_SetUclkFastSwitch;
  p.fclk_gfxclk_ratio = m::PPSMC_MSG_SetFclkGfxClkRatio;
  p.get_min_dpm = m::PPSMC_MSG_GetMinDpmFreq;
  p.get_max_dpm = m::PPSMC_MSG_GetMaxDpmFreq;
  p.get_dc_mode_max_dpm = m::PPSMC_MSG_GetDcModeMaxDpmFreq;
  p.get_ppt_limit = m::PPSMC_MSG_GetPptLimit;
  p.set_floor_soc_voltage = m::PPSMC_MSG_SetFloorSocVoltage;
  return p;
}

constexpr PowerplayMessages raven_messages() {
  namespace m = ppsmc::rv_ppsmc;
  PowerplayMessages p = {};
  p.get_smu_version = m::PPSMC_MSG_GetSmuVersion;
  p.get_driver_if_version = m::PPSMC_MSG_GetDriverIfVersion;
  p.set_driver_dram_high = m::PPSMC_MSG_SetDriverDramAddrHigh;
  p.set_driver_dram_low = m::PPSMC_MSG_SetDriverDramAddrLow;
  p.smu2dram = m::PPSMC_MSG_TransferTableSmu2Dram;
  p.dram2smu = m::PPSMC_MSG_TransferTableDram2Smu;
  p.num_displays = m::PPSMC_MSG_SetDisplayCount;
  p.min_deep_sleep_dcefclk = m::PPSMC_MSG_SetMinDeepSleepDcefclk;
  p.enable_gfxoff = m::PPSMC_MSG_EnableGfxOff;
  p.disable_gfxoff = m::PPSMC_MSG_DisableGfxOff;
  p.active_process_notify = m::PPSMC_MSG_ActiveProcessNotify;
  p.get_min_gfxclk = m::PPSMC_MSG_GetMinGfxclkFrequency;
  p.get_max_gfxclk = m::PPSMC_MSG_GetMaxGfxclkFrequency;
  p.set_gfx_cgpg = m::PPSMC_MSG_SetGfxCGPG;
  p.set_hard_min_gfxclk = m::PPSMC_MSG_SetHardMinGfxClk;
  p.set_soft_max_gfxclk = m::PPSMC_MSG_SetSoftMaxGfxClk;
  p.power_up_vcn = m::PPSMC_MSG_PowerUpVcn;
  p.power_down_vcn = m::PPSMC_MSG_PowerDownVcn;
  p.power_up_sdma = m::PPSMC_MSG_PowerUpSdma;
  p.power_down_sdma = m::PPSMC_MSG_PowerDownSdma;
  p.power_gate_mmhub = m::PPSMC_MSG_PowerGateMmHub;
  return p;
}

constexpr PowerplayMessages kMessages[kPowerplayChipCount] = {vega10_messages(), vega12_messages(), vega20_messages(), raven_messages()};

constexpr uint64_t kPage = 4096;
// The powerplay PCIe levels (7.6 Vega 20 step 6): generation 0..3 = Gen1..Gen4, width 1..6 = x1..x16.
constexpr uint8_t kPpPcieMaxGeneration = 3, kPpPcieMaxWidth = 6;

constexpr uint32_t mhz_from_10khz(uint32_t value) { return value / 100; }

}  // namespace

const PowerplayMessages& powerplay_messages(PowerplayChip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kMessages[index < kPowerplayChipCount ? index : 0];
}

AmdFwPowerplay::AmdFwPowerplay(IAmdFwDevice& device, driver::ITimeSource& time, LegacyMailbox& mailbox, Chip chip, DeviceId id,
                               uint64_t gfxoff_polls)
    : device_(device), time_(time), mailbox_(mailbox), chip_(chip), id_(id), gfxoff_polls_(gfxoff_polls) {
  valid_ = powerplay_chip(chip, &pp_) && smu_traits(chip, IpVersion{}, false, &traits_) && powerplay_table_count(pp_) <= kMaxTables;
}

AmdFwPowerplay::~AmdFwPowerplay() { release_tables(); }

int32_t AmdFwPowerplay::slot(Table table) const {
  const uint32_t count = powerplay_table_count(pp_);
  for (uint32_t i = 0; i < count; ++i) {
    PowerplayTableInfo info;
    if (powerplay_table_at(pp_, i, &info) && info.table == table) return static_cast<int32_t>(i);
  }
  return -1;
}

SmuStatus AmdFwPowerplay::allocate_tables() {
  if (!valid_) [[unlikely]] return SmuStatus::NotSupported;
  release_tables();
  const uint32_t count = powerplay_table_count(pp_);
  for (uint32_t i = 0; i < count; ++i) {
    PowerplayTableInfo info;
    if (!powerplay_table_at(pp_, i, &info)) [[unlikely]] {
      release_tables();
      return SmuStatus::InvalidArgument;
    }
    const uint64_t bytes = (uint64_t{info.bytes} + kPage - 1) & ~(kPage - 1);
    const Placement placement = info.vram_only ? Placement::Vram : Placement::VramOrGtt;
    if (!device_.allocate(bytes, kPage, placement, &buffers_[i])) [[unlikely]] {
      release_tables();
      return SmuStatus::Failed;
    }
  }
  return SmuStatus::Ok;
}

void AmdFwPowerplay::release_tables() {
  for (GpuBuffer& b : buffers_) {
    if (b.valid()) device_.release(b);
  }
}

const GpuBuffer* AmdFwPowerplay::buffer(Table table) const {
  const int32_t s = slot(table);
  if (s < 0 || !buffers_[s].valid()) return nullptr;
  return &buffers_[s];
}

SmuStatus AmdFwPowerplay::send(uint16_t message, uint32_t argument, uint32_t* result) {
  if (message == 0) [[unlikely]] return SmuStatus::NotSupported;
  return mailbox_.send(message, argument, true, result);
}

SmuStatus AmdFwPowerplay::set_address(uint16_t high, uint16_t low, uint64_t address) {
  SmuStatus status = send(high, static_cast<uint32_t>(address >> 32));
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(low, static_cast<uint32_t>(address));
}

SmuStatus AmdFwPowerplay::check_flags() {
  // Step 1: Vega 10/12/20 need MP1 FIRMWARE_FLAGS.INTERRUPTS_ENABLED; Raven does not check.
  if (pp_ == PowerplayChip::Raven) return SmuStatus::Ok;
  return pmfw_running(device_, traits_) ? SmuStatus::Ok : SmuStatus::NotSupported;
}

SmuStatus AmdFwPowerplay::start(PowerplayStartReport* report) {
  *report = PowerplayStartReport{};
  if (!valid_) [[unlikely]] return SmuStatus::NotSupported;
  const PowerplayMessages& m = messages();
  SmuStatus status = check_flags();
  if (status != SmuStatus::Ok) [[unlikely]] return status;

  if (pp_ == PowerplayChip::Raven) {
    // Step 4 comes before the step 2 check on Raven.
    status = send(m.get_smu_version, 0, &report->smu_version);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    report->firmware_version = report->smu_version >> 8;
    report->gfxoff_allowed = !(chip_ == Chip::Raven && report->firmware_version < 0x1E45);
    gfxoff_allowed_ = report->gfxoff_allowed;
    status = send(m.get_driver_if_version, 0, &report->if_version);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    report->if_checked = true;
    if (report->if_version != 0x6 && report->if_version != 0x7) [[unlikely]] return SmuStatus::NotSupported;
    return SmuStatus::Ok;
  }

  if (pp_ == PowerplayChip::Vega10) {
    // Step 2: SMU9_DRIVER_IF_VERSION, except on 0x687F revisions 0xC0, 0xC1 and 0xC3.
    const bool exempt = id_.device == 0x687F && (id_.revision == 0xC0 || id_.revision == 0xC1 || id_.revision == 0xC3);
    if (!exempt) {
      uint32_t expected = 0;
      if (!powerplay_driver_if_version(pp_, &expected)) [[unlikely]] return SmuStatus::NotSupported;
      status = send(m.get_driver_if_version, 0, &report->if_version);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      report->if_checked = true;
      if (report->if_version != expected) [[unlikely]] return SmuStatus::NotSupported;
    }
  }

  // Step 3: the tool-table address, once.
  const GpuBuffer* tool = buffer(Table::Pmstatuslog);
  if (tool == nullptr) [[unlikely]] return SmuStatus::InvalidArgument;
  status = set_address(m.set_tools_dram_high, m.set_tools_dram_low, tool->gpu_address);
  if (status != SmuStatus::Ok) [[unlikely]] return status;

  if (pp_ == PowerplayChip::Vega20) {
    // Step 5: the raw version gates.
    status = send(m.get_smu_version, 0, &report->smu_version);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    report->firmware_version = report->smu_version;
    report->ecc_allowed = report->smu_version >= 0x282100;
    report->df_cstate_control = report->smu_version >= 0x283200;
    report->metrics_socket_power = report->smu_version == 0x282E00;
  }
  return SmuStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 6.8

SmuStatus AmdFwPowerplay::table_to_smu(Table table, uint16_t sub, ConstByteView data) {
  PowerplayTableInfo info;
  if (!valid_ || !powerplay_table(pp_, table, &info) || info.tool) [[unlikely]] return SmuStatus::NotSupported;
  const int32_t s = slot(table);
  if (s < 0 || !buffers_[s].valid()) [[unlikely]] return SmuStatus::InvalidArgument;
  if (data.size() != info.bytes || buffers_[s].cpu.size() < info.bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  ByteView target;
  if (!buffers_[s].cpu.try_subview(0, info.bytes, &target) || !target.copy_from(data)) [[unlikely]] return SmuStatus::InvalidArgument;
  device_.hdp_flush();
  const PowerplayMessages& m = messages();
  SmuStatus status = set_address(m.set_driver_dram_high, m.set_driver_dram_low, buffers_[s].gpu_address);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(m.dram2smu, (uint32_t{sub} << 16) | info.number);
}

SmuStatus AmdFwPowerplay::table_from_smu(Table table, uint16_t sub, ByteView data) {
  PowerplayTableInfo info;
  if (!valid_ || !powerplay_table(pp_, table, &info) || info.tool) [[unlikely]] return SmuStatus::NotSupported;
  const int32_t s = slot(table);
  if (s < 0 || !buffers_[s].valid()) [[unlikely]] return SmuStatus::InvalidArgument;
  if (data.size() != info.bytes || buffers_[s].cpu.size() < info.bytes) [[unlikely]] return SmuStatus::InvalidArgument;
  const PowerplayMessages& m = messages();
  SmuStatus status = set_address(m.set_driver_dram_high, m.set_driver_dram_low, buffers_[s].gpu_address);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = send(m.smu2dram, (uint32_t{sub} << 16) | info.number);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  device_.hdp_invalidate();
  ConstByteView source;
  if (!ConstByteView(buffers_[s].cpu).try_subview(0, info.bytes, &source) || !data.copy_from(source)) [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::upload(Table table, ConstByteView data) { return table_to_smu(table, 0, data); }

// ------------------------------------------------------------------------------------------------------------------------------------------ enable

SmuStatus AmdFwPowerplay::enable_vega10(const Vega10EnableConfig& config) {
  if (!valid_ || pp_ != PowerplayChip::Vega10) [[unlikely]] return SmuStatus::NotSupported;
  const PowerplayMessages& m = messages();
  // The SMC table init: telemetry, the SoC voltage floor while the boot state locks it, the deep-sleep DCEF clock, the tables.
  SmuStatus status = send(m.configure_telemetry, config.telemetry);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (config.lock_soc_voltage) {
    status = send(m.set_floor_soc_voltage, config.floor_soc_voltage);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  status = send(m.min_deep_sleep_dcefclk, config.min_deep_sleep_dcefclk);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = upload(Table::Pptable, config.pptable);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!config.avfs_fuse_override.empty()) {
    status = upload(Table::AvfsFuseOverride, config.avfs_fuse_override);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  // Start DPM: every supported feature, then release the SoC voltage lock, then link DPM off without PCIe DPM.
  status = send(m.enable_features, config.features);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (config.lock_soc_voltage) {
    status = send(m.set_floor_soc_voltage, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (!config.pcie_dpm && (config.features & (uint32_t{1} << kPpFeatureDpmLink)) != 0) {
    status = send(m.disable_features, uint32_t{1} << kPpFeatureDpmLink);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::allowed_mask(uint64_t mask) {
  const PowerplayMessages& m = messages();
  const SmuStatus status = send(m.set_allowed_high, static_cast<uint32_t>(mask >> 32));
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(m.set_allowed_low, static_cast<uint32_t>(mask));
}

SmuStatus AmdFwPowerplay::enable_all(uint64_t* enabled) {
  const PowerplayMessages& m = messages();
  SmuStatus status = send(m.enable_all, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  uint32_t high = 0, low = 0;
  status = send(m.get_enabled_high, 0, &high);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = send(m.get_enabled_low, 0, &low);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *enabled = (uint64_t{high} << 32) | low;
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::disable_feature_low(uint8_t bit) { return send(messages().disable_features, uint32_t{1} << bit); }

SmuStatus AmdFwPowerplay::override_pcie(ArrayView<const PcieLevel> levels, PcieLevel cap, bool pcie_dpm) {
  if (levels.empty()) return SmuStatus::Ok;   // no table: nothing to override
  if (levels.size() > 0xFF || cap.generation > kPpPcieMaxGeneration || cap.width == 0 || cap.width > kPpPcieMaxWidth) [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  for (const PcieLevel& level : levels) {
    if (level.generation > kPpPcieMaxGeneration || level.width == 0 || level.width > kPpPcieMaxWidth) [[unlikely]] {
      return SmuStatus::InvalidArgument;
    }
  }
  // With PCIe DPM only the levels the cap lowered are sent; without it every level gets the (capped) maximum.
  const PcieLevel top = levels[levels.size() - 1];
  for (uint32_t i = 0; i < levels.size(); ++i) {
    const PcieLevel from = pcie_dpm ? levels[i] : top;
    const uint8_t generation = from.generation < cap.generation ? from.generation : cap.generation;
    const uint8_t width = from.width < cap.width ? from.width : cap.width;
    if (pcie_dpm && generation == levels[i].generation && width == levels[i].width) continue;
    const SmuStatus status = send(messages().override_pcie, (i << 16) | (uint32_t{generation} << 8) | width);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::enable_vega12(const Vega12EnableConfig& config, PowerplayEnableReport* report) {
  *report = PowerplayEnableReport{};
  if (!valid_ || pp_ != PowerplayChip::Vega12) [[unlikely]] return SmuStatus::NotSupported;
  const PowerplayMessages& m = messages();
  SmuStatus status = send(m.num_displays, 0);                                               // 1
  if (status == SmuStatus::Ok) status = allowed_mask(config.allowed_features);              // 2
  if (status == SmuStatus::Ok) status = send(m.min_deep_sleep_dcefclk, mhz_from_10khz(config.boot_dcefclk_10khz));   // 3
  if (status == SmuStatus::Ok) status = upload(Table::Pptable, config.pptable);
  if (status == SmuStatus::Ok) status = send(m.run_acg_btc, 0);                             // 4
  if (status == SmuStatus::Ok) status = enable_all(&report->enabled_features);              // 5
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = override_pcie(config.pcie_levels, config.pcie_cap, config.pcie_dpm);             // 6
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!config.pcie_dpm && (report->enabled_features >> kPpFeatureDpmLink) & 1) {
    status = disable_feature_low(kPpFeatureDpmLink);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    report->enabled_features &= ~(uint64_t{1} << kPpFeatureDpmLink);
  }
  if (config.power_containment) {                                                           // 7
    status = send(m.overdrive_percentage, config.tdp_adjustment);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  for (uint8_t clock = 0; clock < ppclk::kCountVega12; ++clock) {                           // 8
    status = send(m.get_max_dpm, uint32_t{clock} << 16, &report->ranges[clock].max_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    status = send(m.get_min_dpm, uint32_t{clock} << 16, &report->ranges[clock].min_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  report->boot_gfxclk_mhz = mhz_from_10khz(config.boot_gfxclk_10khz);                       // 9
  report->boot_uclk_mhz = mhz_from_10khz(config.boot_uclk_10khz);
  report->boot_socclk_mhz = mhz_from_10khz(config.boot_socclk_10khz);
  report->boot_dcefclk_mhz = mhz_from_10khz(config.boot_dcefclk_10khz);
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::max_sustainable(uint8_t clock, uint32_t* out) {
  const PowerplayMessages& m = messages();
  uint32_t mhz = 0;
  SmuStatus status = send(m.get_dc_mode_max_dpm, uint32_t{clock} << 16, &mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (mhz == 0) {
    status = send(m.get_max_dpm, uint32_t{clock} << 16, &mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  *out = mhz;
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::vega20_overdrive(ArrayView<const OdLimit> limits, uint32_t* clamped) {
  *clamped = 0;
  PowerplayTableInfo info;
  if (!powerplay_table(pp_, Table::Overdrive, &info)) [[unlikely]] return SmuStatus::NotSupported;
  constexpr uint32_t kMaxOd = 64;
  uint8_t table[kMaxOd] = {};
  if (info.bytes > kMaxOd || limits.size() > 32) [[unlikely]] return SmuStatus::InvalidArgument;
  const ByteView local(table, info.bytes);
  SmuStatus status = table_from_smu(Table::Overdrive, 0, local);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < limits.size(); ++i) {
    const OdLimit& limit = limits[i];
    SmuField f;
    if (limit.field == nullptr || limit.min > limit.max || !powerplay_table_field(pp_, Table::Overdrive, StringView(limit.field), &f)) [[unlikely]] {
      return SmuStatus::InvalidArgument;
    }
    int64_t value = 0;
    if (!read_field(local, f, &value)) [[unlikely]] return SmuStatus::InvalidArgument;
    const int64_t low = limit.min, high = limit.max;
    const int64_t fixed = value < low ? low : (value > high ? high : value);
    if (fixed != value) {
      if (!write_field(local, f, fixed)) [[unlikely]] return SmuStatus::InvalidArgument;
      *clamped |= uint32_t{1} << i;
    }
  }
  return table_to_smu(Table::Overdrive, 0, local);
}

SmuStatus AmdFwPowerplay::enable_vega20(const Vega20EnableConfig& config, PowerplayEnableReport* report) {
  *report = PowerplayEnableReport{};
  if (!valid_ || pp_ != PowerplayChip::Vega20) [[unlikely]] return SmuStatus::NotSupported;
  const PowerplayMessages& m = messages();
  SmuStatus status = send(m.num_displays, 0);                                               // 1
  if (status == SmuStatus::Ok) status = allowed_mask(config.allowed_features);              // 2
  if (status == SmuStatus::Ok) status = send(m.min_deep_sleep_dcefclk, mhz_from_10khz(config.boot_dcefclk_10khz));   // 3
  if (status == SmuStatus::Ok) status = upload(Table::Pptable, config.pptable);
  if (status == SmuStatus::Ok) status = send(m.run_btc, 0);                                 // 4
  if (status == SmuStatus::Ok) status = send(m.run_afll_btc, 0);
  if (status == SmuStatus::Ok) status = enable_all(&report->enabled_features);              // 5
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = override_pcie(config.pcie_levels, config.pcie_cap, config.pcie_dpm);             // 6
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!config.pcie_dpm && (report->enabled_features >> kPpFeatureDpmLink) & 1) {
    status = disable_feature_low(kPpFeatureDpmLink);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    report->enabled_features &= ~(uint64_t{1} << kPpFeatureDpmLink);
  }
  const auto enabled = [&](uint8_t bit) { return ((report->enabled_features >> bit) & 1) != 0; };
  if (enabled(kPpFeatureDpmUclk)) {                                                         // 7
    status = send(m.uclk_fast_switch, 1);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  status = send(m.fclk_gfxclk_ratio, config.fclk_gfxclk_ratio);                             // 8
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  report->uvd_gated = true;                                                                 // 9
  report->vce_gated = true;
  report->boot_gfxclk_mhz = mhz_from_10khz(config.boot_gfxclk_10khz);                       // 10
  report->boot_uclk_mhz = mhz_from_10khz(config.boot_uclk_10khz);
  report->boot_socclk_mhz = mhz_from_10khz(config.boot_socclk_10khz);
  report->boot_dcefclk_mhz = mhz_from_10khz(config.boot_dcefclk_10khz);

  // 11: the maximum sustainable clocks, from the boot values; DISPCLK, PHYCLK and PIXCLK start from the boot DCEF clock.
  report->sustainable_uclk_mhz = report->boot_uclk_mhz;
  report->sustainable_socclk_mhz = report->boot_socclk_mhz;
  report->sustainable_dcefclk_mhz = report->boot_dcefclk_mhz;
  report->sustainable_dispclk_mhz = report->boot_dcefclk_mhz;
  report->sustainable_phyclk_mhz = report->boot_dcefclk_mhz;
  report->sustainable_pixclk_mhz = report->boot_dcefclk_mhz;
  if (enabled(kPpFeatureDpmUclk)) {
    status = max_sustainable(ppclk::kUclk, &report->sustainable_uclk_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (enabled(kPpFeatureDpmSocclk)) {
    status = max_sustainable(ppclk::kSocclk, &report->sustainable_socclk_mhz);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (enabled(kPpFeatureDpmDcefclk)) {
    struct Pair {
      uint8_t clock;
      uint32_t* out;
    };
    const Pair pairs[] = {{ppclk::kDcefclk, &report->sustainable_dcefclk_mhz}, {ppclk::kDispclk, &report->sustainable_dispclk_mhz},
                          {ppclk::kPhyclk, &report->sustainable_phyclk_mhz}, {ppclk::kPixclk, &report->sustainable_pixclk_mhz}};
    for (const Pair& p : pairs) {
      status = max_sustainable(p.clock, p.out);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
    }
  }
  if (report->sustainable_uclk_mhz > report->sustainable_socclk_mhz) report->sustainable_uclk_mhz = report->sustainable_socclk_mhz;

  if (config.power_containment) {                                                           // 12
    status = send(m.overdrive_percentage, config.tdp_adjustment);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  status = vega20_overdrive(config.od8, &report->od_clamped);                                // 13
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(m.get_ppt_limit, kPpPowerSourceAc << 16, &report->ppt_limit);                 // 14
}

// ------------------------------------------------------------------------------------------------------------------------------------------ Raven

SmuStatus AmdFwPowerplay::raven_init(ByteView dpm_clocks, RavenClocks* clocks) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  SmuStatus status = table_from_smu(Table::Dpmclocks, 0, dpm_clocks);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  const PowerplayMessages& m = messages();
  RavenClocks c;
  status = send(m.get_min_gfxclk, 0, &c.min_gfxclk_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = send(m.get_max_gfxclk, 0, &c.max_gfxclk_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  *clocks = c;
  return SmuStatus::Ok;
}

SmuStatus AmdFwPowerplay::raven_setup(bool gfx_power_gating) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  if (!gfx_power_gating) return SmuStatus::Ok;
  return send(messages().set_gfx_cgpg, 1);
}

SmuStatus AmdFwPowerplay::raven_dpm_enable(bool resume, uint32_t hard_min_gfxclk_mhz, uint32_t soft_max_gfxclk_mhz) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  if (!resume) return SmuStatus::Ok;
  const SmuStatus status = send(messages().set_hard_min_gfxclk, hard_min_gfxclk_mhz);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return send(messages().set_soft_max_gfxclk, soft_max_gfxclk_mhz);
}

SmuStatus AmdFwPowerplay::raven_set_gfxoff(bool enable) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  const PowerplayMessages& m = messages();
  if (enable) {
    if (!gfxoff_allowed_) [[unlikely]] return SmuStatus::NotSupported;
    const SmuStatus status = send(m.enable_gfxoff, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    gfxoff_enabled_ = true;
    return SmuStatus::Ok;
  }
  const SmuStatus status = send(m.disable_gfxoff, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  gfxoff_enabled_ = false;
  uint32_t base = 0;
  if (!device_.segment_base(Ip::Pwr, 0, 0, &base)) [[unlikely]] return SmuStatus::InvalidArgument;
  const uint64_t offset = 4 * (uint64_t{base} + kPwrMiscCntlStatus);
  driver::IRegisterSpace& regs = device_.registers();
  const bool off = regs.poll(time_, gfxoff_polls_, 1, [&] {
    return ((regs.read32(offset) >> kGfxoffStatusShift) & kGfxoffStatusMask) == kGfxoffStatusOff;
  });
  return off ? SmuStatus::Ok : SmuStatus::Timeout;
}

SmuStatus AmdFwPowerplay::raven_set_workload(uint8_t workload) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  if (workload >= 32) [[unlikely]] return SmuStatus::InvalidArgument;
  const bool hold = workload != 0 && gfxoff_enabled_;
  if (hold) {
    const SmuStatus status = raven_set_gfxoff(false);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  const SmuStatus status = send(messages().active_process_notify, uint32_t{1} << workload);
  if (hold) {
    const SmuStatus restored = raven_set_gfxoff(true);
    if (status == SmuStatus::Ok && restored != SmuStatus::Ok) [[unlikely]] return restored;
  }
  return status;
}

SmuStatus AmdFwPowerplay::raven_power_vcn(bool up) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  return send(up ? messages().power_up_vcn : messages().power_down_vcn, 0);
}

SmuStatus AmdFwPowerplay::raven_power_sdma(bool up) {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  return send(up ? messages().power_up_sdma : messages().power_down_sdma, 0);
}

SmuStatus AmdFwPowerplay::raven_power_gate_mmhub() {
  if (!valid_ || pp_ != PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  return send(messages().power_gate_mmhub, 0);
}

SmuStatus AmdFwPowerplay::set_display_count(uint32_t displays) {
  if (!valid_) [[unlikely]] return SmuStatus::NotSupported;
  return send(messages().num_displays, displays);
}

SmuStatus AmdFwPowerplay::set_min_deep_sleep_dcefclk(uint32_t mhz) {
  if (!valid_) [[unlikely]] return SmuStatus::NotSupported;
  return send(messages().min_deep_sleep_dcefclk, mhz);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.7

SmuStatus powerplay_thermal_limits(PowerplayChip chip, ConstByteView pptable, PptableThermalLimits* out) {
  if (chip == PowerplayChip::Raven) [[unlikely]] return SmuStatus::NotSupported;
  const char* const names[3] = {"TedgeLimit", "ThotspotLimit", "ThbmLimit"};
  int64_t values[3] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    SmuField f;
    if (!powerplay_table_field(chip, Table::Pptable, StringView(names[i]), &f)) [[unlikely]] return SmuStatus::NotSupported;
    if (!read_field(pptable, f, &values[i])) [[unlikely]] return SmuStatus::InvalidArgument;
  }
  out->edge_c = static_cast<int32_t>(values[0]);
  out->hotspot_c = static_cast<int32_t>(values[1]);
  out->memory_c = static_cast<int32_t>(values[2]);
  return SmuStatus::Ok;
}

}  // namespace hardware::amd_fw
