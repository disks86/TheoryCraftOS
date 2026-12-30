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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"

namespace hardware::amd_navi1x {

using amd_fw::SmuStatus;
using amd_fw::swsmu::Clock;
using amd_fw::swsmu::Message;
namespace feat = smu::feature;

const char* power_event_name(PowerEvent event) {
  switch (event) {
    case PowerEvent::kNone: return "none";
    case PowerEvent::kOverTemperature: return "over temperature";
    case PowerEvent::kUnderTemperature: return "under temperature";
    case PowerEvent::kCriticalTemperature: return "critical temperature";
    case PowerEvent::kAcPower: return "AC power";
    case PowerEvent::kDcPower: return "DC power";
    case PowerEvent::kThrottling: return "thermal throttling";
    case PowerEvent::kSmuOther: return "SMU message";
  }
  return "?";
}

const char* power_step_name(PowerStep step) {
  switch (step) {
    case PowerStep::kNone: return "none";
    case PowerStep::kSetup: return "setup";
    case PowerStep::kPowerTable: return "power-play table";
    case PowerStep::kMemory: return "SMU tables";
    case PowerStep::kSmu: return "SMU bring-up";
    case PowerStep::kMp1Interrupt: return "MP1 interrupt";
    case PowerStep::kUmcWorkaround: return "UMC workaround";
    case PowerStep::kMetrics: return "metrics";
  }
  return "?";
}

PowerEvent classify_power_interrupt(const amd_core::IvEntry& iv) {
  switch (iv.client) {
    case ih_client::kThm:
      if (iv.source == kThmSourceHigh) return PowerEvent::kOverTemperature;
      if (iv.source == kThmSourceLow) return PowerEvent::kUnderTemperature;
      return PowerEvent::kNone;
    case ih_client::kRomSmuio: return iv.source == kSmuioSourceCtf ? PowerEvent::kCriticalTemperature : PowerEvent::kNone;
    case ih_client::kMp1:
      if (iv.source != kMp1SourceMessage) return PowerEvent::kNone;
      switch (iv.data[0]) {
        case kMp1ContextAc: return PowerEvent::kAcPower;
        case kMp1ContextDc: return PowerEvent::kDcPower;
        case kMp1ContextThrottling: return PowerEvent::kThrottling;
        default: return PowerEvent::kSmuOther;
      }
    default: return PowerEvent::kNone;
  }
}

AmdNavi1xPower::AmdNavi1xPower(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, AmdNavi1xSmu& smu, const SmuSetup& setup,
                               const ChipInfo& chip)
    : device_(device), smu_(smu), setup_(setup), chip_(chip), metrics_cache_(time) {
  if (setup.thm != nullptr) thermal_.emplace(device, *setup.thm);
}

SmuStatus AmdNavi1xPower::fail(PowerReport* report, PowerStep step, SmuStatus status) {
  report->failed_step = step;
  report->status = status;
  stop();
  return status;
}

// ------------------------------------------------------------------------------------------------------------------------------- tables

bool AmdNavi1xPower::allocate_tables() {
  amd_fw::DriverTablePlan plan;
  if (!amd_fw::driver_table_plan(setup_.traits.backend, false, smu::pptable::kBytes, &plan)) [[unlikely]] return false;
  if (!device_.allocate(plan.bytes, amd_fw::kDriverTableAlignment, plan.placement, &driver_table_)) [[unlikely]] return false;
  if (plan.has_tool_table &&
      !device_.allocate(plan.tool_bytes, amd_fw::kDriverTableAlignment, amd_fw::Placement::Vram, &tool_table_)) [[unlikely]] {
    device_.release(driver_table_);
    return false;
  }
  return true;
}

void AmdNavi1xPower::release_tables() {
  if (umc_buffer_.valid()) device_.release(umc_buffer_);
  if (tool_table_.valid()) device_.release(tool_table_);
  if (driver_table_.valid()) device_.release(driver_table_);
  metrics_cache_.invalidate();
}

// ------------------------------------------------------------------------------------------------------------------------------- hooks

SmuStatus AmdNavi1xPower::apu_power_up(amd_fw::AmdFwSmuControl&) { return SmuStatus::Ok; }   // discrete chips only

SmuStatus AmdNavi1xPower::build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled) {
  struct Source {
    DpmClock clock;
    Clock smu_clock;
    uint8_t feature;
    uint32_t boot_10khz;
  };
  const Source sources[kDpmClockCount] = {
      {DpmClock::kGfx, Clock::Gfxclk, feat::kDpmGfxclk, boot_.gfx_10khz},  {DpmClock::kSoc, Clock::Socclk, feat::kDpmSocclk, boot_.soc_10khz},
      {DpmClock::kMem, Clock::Uclk, feat::kDpmUclk, boot_.mem_10khz},      {DpmClock::kVclk, Clock::Vclk, feat::kVcnPg, boot_.vclk_10khz},
      {DpmClock::kDclk, Clock::Dclk, feat::kVcnPg, boot_.dclk_10khz},      {DpmClock::kDcef, Clock::Dcefclk, feat::kDpmDcefclk, boot_.dcef_10khz},
  };
  for (const Source& s : sources) {
    DpmTable table;
    if (((enabled >> s.feature) & 1) == 0) {
      table.levels = 1;
      table.mhz[0] = table.max_mhz = s.boot_10khz / 100;
    } else {
      uint32_t count = 0;
      SmuStatus status = control.dpm_level_count(s.smu_clock, &count, &table.fine_grained);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      if (count == 0 || count > kMaxDpmLevels) [[unlikely]] return SmuStatus::Failed;   // more levels than PPTable_t can hold
      for (uint32_t level = 0; level < count; ++level) {
        status = control.dpm_frequency(s.smu_clock, level, &table.mhz[level]);
        if (status != SmuStatus::Ok) [[unlikely]] return status;
      }
      status = control.dpm_max(s.smu_clock, false, &table.max_mhz);
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      table.levels = count;
      table.from_firmware = true;
    }
    dpm_[static_cast<uint32_t>(s.clock)] = table;
  }
  return SmuStatus::Ok;
}

bool AmdNavi1xPower::thermal_range(int32_t* minimum_c, int32_t* shutdown_c) {
  // The range minimum is clamped to 0 by the alert (15.6); the software shutdown temperature is the power-play table's.
  *minimum_c = 0;
  *shutdown_c = info_.software_shutdown_temp_c;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------- start

SmuStatus AmdNavi1xPower::start(const PowerSetup& setup, PowerReport* report) {
  *report = PowerReport{};
  if (running_) [[unlikely]] return fail(report, PowerStep::kSetup, SmuStatus::InvalidArgument);
  if (chip_.chip == Chip::kCyanSkillfish) return start_cyan_skillfish(report);
  if (setup_.traits.backend != amd_fw::swsmu::Backend::Navi10 || !thermal_.has_value()) [[unlikely]]
    return fail(report, PowerStep::kSetup, SmuStatus::NotSupported);
  return start_discrete(setup, report);
}

SmuStatus AmdNavi1xPower::start_cyan_skillfish(PowerReport* report) {
  // SMU 11.8: no power-play table, no feature negotiation, no BACO; the versions only.
  uint32_t if_version = 0;
  SmuStatus status = smu_.mailbox().send(Message::GetDriverIfVersion, 0, &if_version);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(report, PowerStep::kSmu, status);
  status = smu_.mailbox().send(Message::GetSmuVersion, 0, &smu_version_);
  if (status != SmuStatus::Ok) [[unlikely]] return fail(report, PowerStep::kSmu, status);
  smu_.control().set_smu_version(smu_version_);
  report->smu.if_version = if_version;
  report->smu.smu_version = smu_version_;
  report->if_version_expected = if_version == smu::cyan_skillfish::kDriverIfVersion;
  running_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi1xPower::start_discrete(const PowerSetup& setup, PowerReport* report) {
  // The power-play table with the board overlay (and the GFXOFF debug override).
  const bool gfxoff = amd_navi1x::gfxoff_allowed(chip_, setup.pci_revision) && setup.user.has(amd_fw::ppfeature::kGfxoff);
  report->table_error = build_pptable(chip_.chip, setup.tables, gfxoff, ByteView(pptable_), &info_);
  if (report->table_error != PowerTableError::kNone) [[unlikely]] return fail(report, PowerStep::kPowerTable, SmuStatus::InvalidArgument);
  boot_ = setup.boot;

  // 15.6 item 4: "secure" from MP0_FW_INTF.
  const uint32_t fw_intf = device_.smn_read32(kMp0FwIntfAddress);
  report->secure = fw_intf != 0xFFFFFFFFu && (fw_intf & kMp0FwIntfSecure) != 0;
  AllowedFeatureInputs in;
  in.chip = &chip_;
  in.user = setup.user;
  in.gfxoff_allowed = gfxoff;
  in.uclk_dpm = setup.uclk_dpm;
  in.secure = report->secure;
  in.revision = setup.strap_revision;
  in.acdc_gpio = info_.acdc_gpio();
  report->allowed_features = allowed_features(in);

  if (!allocate_tables()) [[unlikely]] return fail(report, PowerStep::kMemory, SmuStatus::Failed);

  // The PCIe levels of PPTable_t, clamped to the platform by the control layer (OverridePcieParameters i << 16 | gen << 8 | lanes). The
  // levels are sent whatever the user's link DPM bit: the firmware's own levels stand unless the platform cap changes them.
  amd_fw::PcieLevel levels[smu::constant::kNumLinkLevels];
  for (uint32_t i = 0; i < smu::constant::kNumLinkLevels; ++i) levels[i] = info_.pcie[i];
  bool levels_valid = true;
  for (const amd_fw::PcieLevel& level : levels) {
    levels_valid &= level.generation <= amd_fw::kPcieMaxGeneration && level.width != 0 && level.width <= amd_fw::kPcieMaxWidth;
  }
  if (!levels_valid) [[unlikely]] return fail(report, PowerStep::kPowerTable, SmuStatus::InvalidArgument);

  amd_fw::SwsmuStartConfig config;
  config.driver_table = driver_table_;
  config.tool_table_address = tool_table_.valid() ? tool_table_.gpu_address : 0;
  config.pptable = ConstByteView(pptable_);
  config.allowed_features = report->allowed_features;
  config.pcie_levels = ArrayView<const amd_fw::PcieLevel>(levels);
  config.pcie_cap = setup.pcie_cap;
  config.pcie_dpm = true;
  config.display_driver = setup.display_driver;
  config.acdc_gpio = info_.acdc_gpio();
  config.boot_dcefclk_10khz = setup.boot.dcef_10khz;
  config.gfxoff = gfxoff;
  amd_fw::AmdFwSwsmuStart start(device_, setup_.traits, smu_.control(), *this, &thermal_.value(), nullptr);
  const SmuStatus status = start.start(config, &report->smu);
  if (report->smu.thermal_interrupts) thermal_on_ = true;
  if (status != SmuStatus::Ok) [[unlikely]] return fail(report, PowerStep::kSmu, status);
  smu_version_ = report->smu.smu_version;
  enabled_features_ = report->smu.enabled_features;
  report->if_version_expected = report->smu.if_version == expected_driver_if_version(chip_);

  // The SMU-to-host interrupt (15.6 "Thermal").
  mp1_interrupt(true);

  // The UMC hybrid-CDR workaround (Navi 10 and 14 with memory-clock DPM enabled).
  const SmuStatus umc = umc_workaround(report);
  if (umc != SmuStatus::Ok) [[unlikely]] return fail(report, PowerStep::kUmcWorkaround, umc);

  // The metrics layout follows the firmware version.
  amd_fw::MetricsSource source;
  source.backend = setup_.traits.backend;
  source.mp1 = setup_.mp1;
  source.firmware_version = smu_version_;
  source.driver_if_version = report->smu.if_version;
  if (!metrics_reader_.init(source) || metrics_reader_.bytes() > sizeof(metrics_copy_)) [[unlikely]]
    return fail(report, PowerStep::kMetrics, SmuStatus::NotSupported);
  metrics_cache_.invalidate();

  // 15.6: BACO is usable with the BACO or MACO capability and the PX strap.
  baco_ = platform_baco(info_.platform_caps, device_.registers().read32(kRccBifStrap0));
  report->baco = baco_;
  running_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi1xPower::umc_workaround(PowerReport* report) {
  if (chip_.chip != Chip::kNavi10 && chip_.chip != Chip::kNavi14) return SmuStatus::Ok;
  if (!feature_enabled(feat::kDpmUclk)) return SmuStatus::Ok;
  amd_fw::AmdFwSmuControl& control = smu_.control();
  const uint32_t minimum = chip_.chip == Chip::kNavi10 ? kUmcWaNavi10Firmware : kUmcWaNavi14Firmware;
  if (smu_version_ >= minimum) {
    // 1. Ask the firmware.
    SmuStatus status = smu_.mailbox().send(Message::GetUmcFwWa, 0, &report->umc_reply);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if ((report->umc_reply & kUmcWaNewMcFirmware) != 0) return SmuStatus::Ok;   // the MC firmware is newer than 136
    if ((report->umc_reply & kUmcWaHybridCdrDisabled) == 0) {
      // 2. The dummy-read buffer: alternating 4 KiB blocks of the no-DBI and DBI patterns (little-endian dwords).
      if (!device_.allocate(kUmcDummyBytes, kUmcPatternBytes, amd_fw::Placement::Vram, &umc_buffer_)) [[unlikely]] return SmuStatus::Failed;
      const ArrayView<uint32_t> words = words_of(umc_buffer_.cpu);
      if (words.size() < kUmcDummyBytes / 4) [[unlikely]] return SmuStatus::Failed;
      const ArrayView<const uint32_t> no_dbi(smu::kNoDbiPrbs7), dbi(smu::kDbiPrbs7);
      for (uint64_t block = 0; block < kUmcDummyBytes / kUmcPatternBytes; ++block) {
        (void)words.subview(block * smu::kPrbs7Dwords, smu::kPrbs7Dwords).copy_from((block & 1) == 0 ? no_dbi : dbi);
      }
      device_.hdp_flush();
      status = smu_.mailbox().send(Message::SetDriverDummyTableDramAddrHigh, static_cast<uint32_t>(umc_buffer_.gpu_address >> 32));
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      status = smu_.mailbox().send(Message::SetDriverDummyTableDramAddrLow, static_cast<uint32_t>(umc_buffer_.gpu_address));
      if (status != SmuStatus::Ok) [[unlikely]] return status;
      report->umc_dummy_table = true;
      return SmuStatus::Ok;
    }
    // Bit 1 set (hybrid CDR disabled): step 3.
  }
  // 3. Navi 10 only, with the top memory clock at most 750 MHz: out of the top level once, then the dummy p-state back on.
  if (chip_.chip != Chip::kNavi10) return SmuStatus::Ok;
  const DpmTable& mem = dpm(DpmClock::kMem);
  if (mem.levels == 0 || mem.highest() > kUmcDummyPstateMaxMhz) return SmuStatus::Ok;
  SmuStatus status = control.set_hard_range(Clock::Uclk, 0, mem.lowest());
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = control.set_hard_range(Clock::Uclk, 0, mem.highest());
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = smu_.mailbox().send(Message::DalEnableDummyPstateChange, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  report->umc_dummy_pstate = true;
  return SmuStatus::Ok;
}

void AmdNavi1xPower::stop() {
  if (running_ || gfxoff_on_) {
    kernel::ScopedMutex guard(lock_);
    if (gfxoff_on_ && gfx_access_ == 0) (void)smu_.control().set_gfxoff(false);
    gfxoff_on_ = false;
    gfx_access_ = 0;
  }
  if (mp1_on_) mp1_interrupt(false);
  if (thermal_on_ && thermal_.has_value()) (void)thermal_.value().disable_interrupts();
  thermal_on_ = false;
  release_tables();
  running_ = false;
  baco_ = false;
  enabled_features_ = 0;
}

// ------------------------------------------------------------------------------------------------------------------------------- MP1

void AmdNavi1xPower::mp1_interrupt(bool enable) {
  namespace mp = reg::mp;
  driver::IRegisterSpace& r = device_.registers();
  if (enable) {
    uint32_t sw_int = r.read32(mp::kMp1SmnIhSwInt);
    sw_int = (sw_int & ~(mp::kMp1SmnIhSwInt_Id.mask() | mp::kMp1SmnIhSwInt_Valid.mask())) | mp::kMp1SmnIhSwInt_Id.place(kMp1SourceMessage);
    r.write32(mp::kMp1SmnIhSwInt, sw_int);
    r.write32(mp::kMp1SmnIhSwIntCtrl, r.read32(mp::kMp1SmnIhSwIntCtrl) & ~mp::kMp1SmnIhSwIntCtrl_IntMask.mask());
  } else {
    r.write32(mp::kMp1SmnIhSwIntCtrl, r.read32(mp::kMp1SmnIhSwIntCtrl) | mp::kMp1SmnIhSwIntCtrl_IntMask.mask());
  }
  mp1_on_ = enable;
}

void AmdNavi1xPower::mp1_acknowledge() {
  namespace mp = reg::mp;
  driver::IRegisterSpace& r = device_.registers();
  r.write32(mp::kMp1SmnIhSwIntCtrl, r.read32(mp::kMp1SmnIhSwIntCtrl) | mp::kMp1SmnIhSwIntCtrl_IntAck.mask());
}

PowerEvent AmdNavi1xPower::handle_interrupt(const amd_core::IvEntry& iv) {
  const PowerEvent event = classify_power_interrupt(iv);
  if (event == PowerEvent::kNone) return event;
  if (iv.client == ih_client::kMp1) {
    mp1_acknowledge();
    if ((event == PowerEvent::kAcPower || event == PowerEvent::kDcPower) && running_) {
      (void)smu_.mailbox().send(Message::ReenableAcDcInterrupt, 0);
    }
  }
  (void)__atomic_add_fetch(&events_[static_cast<uint32_t>(event)], 1, __ATOMIC_RELAXED);
  return event;
}

uint64_t AmdNavi1xPower::event_count(PowerEvent event) const {
  const uint32_t index = static_cast<uint32_t>(event);
  return index < 8 ? __atomic_load_n(&events_[index], __ATOMIC_RELAXED) : 0;
}

// ------------------------------------------------------------------------------------------------------------------------------- GFXOFF

SmuStatus AmdNavi1xPower::allow_gfxoff() {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || !feature_enabled(feat::kGfxoff)) [[unlikely]] return SmuStatus::NotSupported;
  if (gfxoff_on_) return SmuStatus::Ok;
  if (gfx_access_ == 0) {
    const SmuStatus status = smu_.control().set_gfxoff(true);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  gfxoff_on_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi1xPower::video_power(VideoBlock block, bool up) {
  kernel::ScopedMutex guard(lock_);
  if (!running_) [[unlikely]] return SmuStatus::NotSupported;
  const bool vcn = block == VideoBlock::kVcn;
  // Without the power-gating feature the SMU never gates the block: it is powered, and there is nothing to send.
  if (!feature_enabled(vcn ? feat::kVcnPg : feat::kJpegPg)) return SmuStatus::Ok;
  using M = amd_fw::swsmu::Message;
  const M message = vcn ? (up ? M::PowerUpVcn : M::PowerDownVcn) : (up ? M::PowerUpJpeg : M::PowerDownJpeg);
  if (!smu_.has(message)) [[unlikely]] return SmuStatus::NotSupported;
  return smu_.mailbox().send(message, vcn && up ? kVcnPowerUpArgument : 0);
}

SmuStatus AmdNavi1xPower::disallow_gfxoff() {
  kernel::ScopedMutex guard(lock_);
  if (!gfxoff_on_) return SmuStatus::Ok;
  if (gfx_access_ == 0) {
    const SmuStatus status = smu_.control().set_gfxoff(false);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  gfxoff_on_ = false;
  return SmuStatus::Ok;
}

bool AmdNavi1xPower::gfxoff_allowed() const {
  kernel::ScopedMutex guard(lock_);
  return gfxoff_on_;
}

SmuStatus AmdNavi1xPower::begin_gfx_access() {
  kernel::ScopedMutex guard(lock_);
  if (gfx_access_ == UINT32_MAX) [[unlikely]] return SmuStatus::InvalidArgument;
  if (gfx_access_ == 0 && gfxoff_on_) {
    const SmuStatus status = smu_.control().set_gfxoff(false);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  ++gfx_access_;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi1xPower::end_gfx_access() {
  kernel::ScopedMutex guard(lock_);
  if (gfx_access_ == 0) [[unlikely]] return SmuStatus::InvalidArgument;
  if (gfx_access_ == 1 && gfxoff_on_) {
    const SmuStatus status = smu_.control().set_gfxoff(true);
    if (status != SmuStatus::Ok) [[unlikely]] return status;   // the count stays: GFXOFF is still held off
  }
  --gfx_access_;
  return SmuStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------- telemetry

SmuStatus AmdNavi1xPower::read_sensor(amd_fw::MetricsSensor sensor, uint32_t* value) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || !metrics_reader_.ready()) [[unlikely]] return SmuStatus::NotSupported;
  const ByteView copy = ByteView(metrics_copy_).first(metrics_reader_.bytes());
  bool refreshed = false;
  const SmuStatus status = metrics_cache_.read(smu_.mailbox(), device_, driver_table_.cpu, copy, false, &refreshed);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return metrics_reader_.read(copy, sensor, value);
}

int32_t AmdNavi1xPower::temperature_millicelsius() {
  uint32_t value = 0;
  if (read_sensor(amd_fw::MetricsSensor::EdgeTemperature, &value) != SmuStatus::Ok) return -1;
  return value > static_cast<uint32_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(value);
}

// ------------------------------------------------------------------------------------------------------------------------------- display

namespace {

constexpr uint32_t kUnlimitedMhz = 0xFFFFFFFFu;

uint32_t mhz_to_khz(uint32_t mhz) {
  const uint64_t khz = uint64_t{mhz} * 1000;
  return khz > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(khz);
}

}  // namespace

SmuStatus AmdNavi1xPower::display_clocks(DisplaySmuClocks* out) {
  *out = DisplaySmuClocks{};
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip == Chip::kCyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  const DpmTable& mem = dpm_[static_cast<uint32_t>(DpmClock::kMem)];
  if (mem.levels == 0 || mem.levels > kDisplayMaxMemoryLevels) [[unlikely]] return SmuStatus::Failed;
  DisplaySmuClocks c;
  c.memory_levels = mem.levels;
  for (uint32_t i = 0; i < mem.levels; ++i) c.memory_level_khz[i] = mhz_to_khz(mem.mhz[i]);

  uint32_t uclk = boot_.mem_10khz / 100, socclk = boot_.soc_10khz / 100, dcefclk = boot_.dcef_10khz / 100;
  uint32_t dispclk = kUnlimitedMhz, phyclk = kUnlimitedMhz, pixclk = kUnlimitedMhz;
  amd_fw::AmdFwSmuControl& control = smu_.control();
  // GetDcModeMaxDpmFreq, then GetMaxDpmFreq when the first answers 0.
  const auto sustainable = [&control](Clock clock, uint32_t* mhz) {
    uint32_t value = 0;
    SmuStatus status = control.dpm_max(clock, true, &value);
    if (status == SmuStatus::Ok && value == 0) status = control.dpm_max(clock, false, &value);
    if (status == SmuStatus::Ok) *mhz = value;
    return status;
  };
  SmuStatus status = SmuStatus::Ok;
  if (feature_enabled(feat::kDpmUclk)) status = sustainable(Clock::Uclk, &uclk);
  if (status == SmuStatus::Ok && feature_enabled(feat::kDpmSocclk)) status = sustainable(Clock::Socclk, &socclk);
  if (status == SmuStatus::Ok && feature_enabled(feat::kDpmDcefclk)) {
    status = sustainable(Clock::Dcefclk, &dcefclk);
    if (status == SmuStatus::Ok) status = sustainable(Clock::Dispclk, &dispclk);
    if (status == SmuStatus::Ok) status = sustainable(Clock::Phyclk, &phyclk);
    if (status == SmuStatus::Ok) status = sustainable(Clock::Pixclk, &pixclk);
  }
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  uclk = uclk > socclk ? socclk : uclk;
  (void)pixclk;   // asked as the sequence does; the bounding box has no pixel-clock limit
  c.have_maxima = true;
  c.max_dcfclk_khz = mhz_to_khz(dcefclk);
  c.max_socclk_khz = mhz_to_khz(socclk);
  c.max_dispclk_khz = mhz_to_khz(dispclk);
  c.max_phyclk_khz = mhz_to_khz(phyclk);
  c.max_memclk_khz = mhz_to_khz(uclk);
  *out = c;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi1xPower::write_watermarks(ConstByteView table) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip == Chip::kCyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  if (table.size() != smu::watermarks::kBytes || driver_table_.cpu.size() < table.size()) [[unlikely]] return SmuStatus::InvalidArgument;
  return smu_.mailbox().table_to_smu(device_, driver_table_.cpu, amd_fw::swsmu::Table::Watermarks, 0, table);
}

SmuStatus AmdNavi1xPower::display_hard_min(DisplaySmuClock clock, uint32_t mhz) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip == Chip::kCyanSkillfish || !feature_enabled(feat::kDpmDcefclk)) [[unlikely]] return SmuStatus::NotSupported;
  Clock id = Clock::Dcefclk;
  switch (clock) {
    case DisplaySmuClock::kDcefclk: id = Clock::Dcefclk; break;
    case DisplaySmuClock::kDispclk: id = Clock::Dispclk; break;
    case DisplaySmuClock::kPixclk: id = Clock::Pixclk; break;
    case DisplaySmuClock::kPhyclk: id = Clock::Phyclk; break;
  }
  return smu_.control().set_hard_min(id, mhz);
}

SmuStatus AmdNavi1xPower::display_count(uint32_t displays) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip == Chip::kCyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  return smu_.mailbox().send(Message::NumOfDisplays, displays);
}

// ------------------------------------------------------------------------------------------------------------------------------- Cyan Skillfish

SmuStatus AmdNavi1xPower::request_gfxclk(uint32_t mhz) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip != Chip::kCyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  return smu_.control().request_gfxclk(mhz);
}

SmuStatus AmdNavi1xPower::set_gfx_voltage(uint32_t millivolts) {
  kernel::ScopedMutex guard(lock_);
  if (!running_ || chip_.chip != Chip::kCyanSkillfish) [[unlikely]] return SmuStatus::NotSupported;
  return smu_.control().set_gfx_voltage(millivolts);
}

}  // namespace hardware::amd_navi1x
