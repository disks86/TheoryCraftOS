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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"

namespace hardware::amd_fw {

using swsmu::Message;

const char* swsmu_start_step_name(SwsmuStartStep step) {
  switch (step) {
    case SwsmuStartStep::None: return "none";
    case SwsmuStartStep::Pmfw: return "PMFW running";
    case SwsmuStartStep::Version: return "versions";
    case SwsmuStartStep::ApuPowerUp: return "APU power-up";
    case SwsmuStartStep::Addresses: return "table addresses";
    case SwsmuStartStep::Pptable: return "power-play table";
    case SwsmuStartStep::Btc: return "BTC";
    case SwsmuStartStep::AllowedFeatures: return "allowed features";
    case SwsmuStartStep::Pcie: return "PCIe parameters";
    case SwsmuStartStep::EnableFeatures: return "enable features";
    case SwsmuStartStep::ReadFeatures: return "read features";
    case SwsmuStartStep::DpmTables: return "DPM tables";
    case SwsmuStartStep::Thermal: return "thermal";
    case SwsmuStartStep::Interrupts: return "interrupts";
    case SwsmuStartStep::Display: return "display";
  }
  return "?";
}

namespace {
SmuStatus thermal_to_smu(ThermalStatus status) {
  switch (status) {
    case ThermalStatus::Ok: return SmuStatus::Ok;
    case ThermalStatus::BadArgument: return SmuStatus::InvalidArgument;
    case ThermalStatus::NotSupported:
    case ThermalStatus::NoRegister:
    case ThermalStatus::NoDuty100: return SmuStatus::NotSupported;
  }
  return SmuStatus::Failed;
}
}  // namespace

bool AmdFwSwsmuStart::has(Message message) const {
  const uint16_t number = control_.mailbox().map().messages[static_cast<uint32_t>(message)].number;
  return number != swsmu::kAbsent && number != swsmu::kUnknown;
}

bool AmdFwSwsmuStart::quick_resume(IpVersion mp1) {
  return mp1.is(11, 0, 7) || mp1.is(11, 0, 11) || mp1.is(11, 0, 12) || mp1.is(11, 5, 0) || mp1.is(11, 5, 2);
}

SmuStatus AmdFwSwsmuStart::start(const SwsmuStartConfig& config, SwsmuStartReport* report) {
  *report = SwsmuStartReport{};
  SwsmuMailbox& mailbox = control_.mailbox();
  SmuStatus status = SmuStatus::Ok;
  const auto fail = [report](SwsmuStartStep step, SmuStatus s) {
    report->failed_step = step;
    return s;
  };

  // 2. The PMFW runs.
  if (traits_.firmware_flags == 0) [[unlikely]] return fail(SwsmuStartStep::Pmfw, SmuStatus::NotSupported);
  if (!pmfw_running(device_, traits_)) [[unlikely]] return fail(SwsmuStartStep::Pmfw, SmuStatus::Failed);

  // 3. Interface version and firmware version.
  status = mailbox.send(Message::GetDriverIfVersion, 0, &report->if_version);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Version, status);
  report->if_check = check_driver_if_version(control_.backend(), report->if_version);
  if (report->if_check == IfVersionCheck::Mismatch) [[unlikely]] return fail(SwsmuStartStep::Version, SmuStatus::NotSupported);
  status = mailbox.send(Message::GetSmuVersion, 0, &report->smu_version);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Version, status);
  control_.set_smu_version(report->smu_version);
  control_.set_scpm(config.scpm);

  // 4. APUs: the GFX IMU, then the chip's power-up of VCN, JPEG, MALL and graphics power gating.
  if (config.apu) {
    if (has(Message::EnableGfxImu)) {
      const uint32_t argument = config.gfxoff ? 1u : 0u;
      SwsmuMailbox::Options options;
      options.async = !config.psp_loaded;
      status = mailbox.send(Message::EnableGfxImu, ArrayView<const uint32_t>(&argument, 1), options);
      if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::ApuPowerUp, status);
    }
    status = hooks_.apu_power_up(control_);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::ApuPowerUp, status);
  }

  // 5. Display count 0, the driver table, the tool table, the memory pool.
  if (has(Message::NumOfDisplays)) {
    status = mailbox.send(Message::NumOfDisplays, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Addresses, status);
  }
  if (!config.driver_table.valid()) [[unlikely]] return fail(SwsmuStartStep::Addresses, SmuStatus::InvalidArgument);
  status = mailbox.set_driver_table(config.driver_table.gpu_address);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Addresses, status);
  if (config.tool_table_address != 0) {
    status = mailbox.set_tool_table(config.tool_table_address);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Addresses, status);
  }
  if (config.dram_log_bytes != 0) {
    const uint32_t values[3] = {static_cast<uint32_t>(config.dram_log_address >> 32), static_cast<uint32_t>(config.dram_log_address),
                                config.dram_log_bytes};
    const Message messages[3] = {Message::DramLogSetDramAddrHigh, Message::DramLogSetDramAddrLow, Message::DramLogSetDramSize};
    for (uint32_t i = 0; i < 3; ++i) {
      status = mailbox.send(messages[i], values[i]);
      if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Addresses, status);
    }
  }

  // 6. The power-play table, unless the PSP delivered it (SCPM) or the back end has no such table (the APUs: their firmware owns it).
  const uint16_t pptable_number = mailbox.map().tables[static_cast<uint32_t>(swsmu::Table::Pptable)].number;
  if (!config.scpm && pptable_number != swsmu::kAbsent) {
    if (config.pptable.empty()) [[unlikely]] return fail(SwsmuStartStep::Pptable, SmuStatus::InvalidArgument);
    status = check_table_transfer(control_.backend(), swsmu::Table::Pptable, config.pptable.size(), config.driver_table.cpu.size());
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Pptable, status);
    status = mailbox.table_to_smu(device_, config.driver_table.cpu, swsmu::Table::Pptable, 0, config.pptable);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Pptable, status);
  }

  // 7. BTC where the back end has it; the UCLK shadow with WBRF.
  if (has(Message::RunBtc)) {
    status = mailbox.send(Message::RunBtc, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Btc, status);
  }
  if (config.wbrf && has(Message::EnableUCLKShadow)) {
    status = mailbox.send(Message::EnableUCLKShadow, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Btc, status);
  }

  // 8. The allowed features (not with SCPM; not on a back end without the messages: the APU firmware chooses its own).
  if (!config.scpm && has(Message::SetAllowedFeaturesMaskHigh)) {
    status = control_.set_allowed_features(config.allowed_features);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::AllowedFeatures, status);
  }

  // 9. PCIe parameters.
  if (!config.pcie_levels.empty() && has(Message::OverridePcieParameters)) {
    status = control_.override_pcie(config.pcie_levels, config.pcie_cap, config.pcie_dpm);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Pcie, status);
  }

  // 10. Every feature on (not with SCPM: the firmware enabled them; not on a back end without the message).
  if (!config.scpm && has(Message::EnableAllSmuFeatures)) {
    status = control_.enable_all_features();
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::EnableFeatures, status);
  }

  // 11. The enabled mask.
  status = control_.enabled_features(&report->enabled_features);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::ReadFeatures, status);

  // 12. DPM tables, thermal range and interrupts, DALNotPresent, the deep-sleep DCEFCLK minimum.
  status = hooks_.build_dpm_tables(control_, report->enabled_features);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::DpmTables, status);
  status = thermal_and_interrupts(config, report);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!config.display_driver && has(Message::DALNotPresent)) {
    status = mailbox.send(Message::DALNotPresent, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Display, status);
  }
  if (config.boot_dcefclk_10khz != 0 && has(Message::SetMinDeepSleepDcefclk)) {
    status = mailbox.send(Message::SetMinDeepSleepDcefclk, config.boot_dcefclk_10khz / 100);
    if (status != SmuStatus::Ok) [[unlikely]] return fail(SwsmuStartStep::Display, status);
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwSwsmuStart::thermal_and_interrupts(const SwsmuStartConfig& config, SwsmuStartReport* report) {
  if (thermal_) {
    int32_t minimum = 0, shutdown = 0;
    if (!hooks_.thermal_range(&minimum, &shutdown)) [[unlikely]] {
      report->failed_step = SwsmuStartStep::Thermal;
      return SmuStatus::NotSupported;
    }
    const SmuStatus status = thermal_to_smu(thermal_->enable_interrupts(minimum, shutdown));
    if (status != SmuStatus::Ok) [[unlikely]] {
      report->failed_step = SwsmuStartStep::Thermal;
      return status;
    }
    report->thermal_minimum_c = minimum;
    report->shutdown_c = shutdown;
    report->thermal_interrupts = true;
    shutdown_c_ = shutdown;
  }
  if (mp1_interrupt_) {
    const SmuStatus status = thermal_to_smu(mp1_interrupt_->enable());
    if (status != SmuStatus::Ok) [[unlikely]] {
      report->failed_step = SwsmuStartStep::Interrupts;
      return status;
    }
    report->mp1_interrupt = true;
  }
  // 14.2 step 3: MP1 13, 14 and 15 with the AC/DC change signalled by GPIO and the AC/DC feature enabled.
  const uint8_t major = control_.mp1().major;
  if (config.acdc_gpio && major >= 13 && major <= 15) {
    bool acdc = false;
    SmuStatus status = control_.feature_enabled(swsmu::Feature::Acdc, &acdc);
    if (status == SmuStatus::Ok && acdc) {
      status = control_.mailbox().send(Message::AllowIHHostInterrupt, 0);
      if (status != SmuStatus::Ok) [[unlikely]] {
        report->failed_step = SwsmuStartStep::Interrupts;
        return status;
      }
      report->ih_host_interrupt_allowed = true;
    }
  }
  return SmuStatus::Ok;
}

SmuStatus AmdFwSwsmuStart::resume(const SwsmuStartConfig& config, bool dpm_running, SwsmuStartReport* report) {
  if (!(dpm_running && quick_resume(control_.mp1()))) return start(config, report);
  *report = SwsmuStartReport{};
  report->resumed_quickly = true;
  control_.set_scpm(config.scpm);
  if (!config.scpm && has(Message::EnableAllSmuFeatures)) {
    const SmuStatus status = control_.enable_all_features();
    if (status != SmuStatus::Ok) [[unlikely]] {
      report->failed_step = SwsmuStartStep::EnableFeatures;
      return status;
    }
  }
  return thermal_and_interrupts(config, report);
}

SmuStatus AmdFwSwsmuStart::handle_mp1_event(const Mp1Event& event, int32_t fan_abnormal_offset_c) {
  switch (event.action) {
    case Mp1Action::None: return SmuStatus::Ok;
    case Mp1Action::ReenableAcDc: return control_.mailbox().send(Message::ReenableAcDcInterrupt, 0);
    case Mp1Action::LowerThreshold:
    case Mp1Action::RestoreThreshold: {
      if (!thermal_) [[unlikely]] return SmuStatus::NotSupported;
      int32_t threshold = shutdown_c_;
      if (event.action == Mp1Action::LowerThreshold) {
        if (__builtin_add_overflow(shutdown_c_, fan_abnormal_offset_c, &threshold)) [[unlikely]] return SmuStatus::InvalidArgument;
        threshold = threshold > 255 ? 255 : threshold;
      }
      return thermal_to_smu(thermal_->set_high_threshold(threshold));
    }
  }
  return SmuStatus::InvalidArgument;
}

}  // namespace hardware::amd_fw
