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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"

namespace hardware::amd_navi2x {

using amd_fw::SmuStatus;
namespace sw = amd_fw::swsmu;

// ------------------------------------------------------------------------------------------------------------------------------------ device

amd_core::Ip discovery_ip(amd_fw::Ip ip) {
  switch (ip) {
    case amd_fw::Ip::Mp0: return amd_core::Ip::kMp0;
    case amd_fw::Ip::Mp1: return amd_core::Ip::kMp1;
    case amd_fw::Ip::Thm: return amd_core::Ip::kThm;
    case amd_fw::Ip::Smuio: return amd_core::Ip::kSmuio;
    case amd_fw::Ip::Gc: return amd_core::Ip::kGc;
    case amd_fw::Ip::Pwr: return amd_core::Ip::kPwr;
    case amd_fw::Ip::Nbio: case amd_fw::Ip::Count: break;
  }
  return amd_core::Ip::kNbio;
}

void AmdNavi2xFwDevice::set_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t dword_base) {
  const uint32_t i = static_cast<uint32_t>(ip);
  if (i >= kFwIps || instance >= kFwInstances || segment >= kFwSegments) [[unlikely]] return;
  bases_[i][instance][segment] = dword_base;
  present_[i][instance][segment] = true;
}

bool AmdNavi2xFwDevice::load_bases(const amd_core::DiscoveryTable& table) {
  for (uint32_t i = 0; i < kFwIps; ++i) {
    const amd_fw::Ip ip = static_cast<amd_fw::Ip>(i);
    for (uint8_t instance = 0; instance < kFwInstances; ++instance) {
      const amd_core::IpEntry* entry = table.find(discovery_ip(ip), instance);
      if (!entry) continue;
      for (uint8_t segment = 0; segment < entry->base_count && segment < kFwSegments; ++segment) {
        set_base(ip, instance, segment, entry->base[segment]);
      }
    }
  }
  return present_[static_cast<uint32_t>(amd_fw::Ip::Mp0)][0][0] && present_[static_cast<uint32_t>(amd_fw::Ip::Mp1)][0][0];
}

bool AmdNavi2xFwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  const uint32_t i = static_cast<uint32_t>(ip);
  if (i >= kFwIps || instance >= kFwInstances || segment >= kFwSegments) [[unlikely]] return false;
  if (!present_[i][instance][segment]) return false;
  *dword_base = bases_[i][instance][segment];
  return true;
}

uint32_t AmdNavi2xFwDevice::smn_read32(uint32_t address) {
  uint32_t value = 0;
  if (!mmio_.pcie_read(address, &value)) [[unlikely]] return 0xFFFFFFFFu;
  return value;
}

void AmdNavi2xFwDevice::smn_write32(uint32_t address, uint32_t value) { (void)mmio_.pcie_write(address, value); }

// ------------------------------------------------------------------------------------------------------------------------------------ setup

bool navi2x_smu_backend(IpVersion mp1, sw::Backend* out) {
  if (mp1.major == 11 && mp1.minor == 0) {
    switch (mp1.revision) {
      case 7: case 11: case 12: case 13: *out = sw::Backend::SiennaCichlid; return true;
      default: return false;
    }
  }
  if (mp1.major == 11 && mp1.minor == 5 && (mp1.revision == 0 || mp1.revision == 2)) {
    *out = sw::Backend::Vangogh;
    return true;
  }
  if (mp1.major == 13 && mp1.minor == 0) {
    switch (mp1.revision) {
      case 1: case 3: case 8: *out = sw::Backend::YellowCarp; return true;
      case 5: *out = sw::Backend::Smu13_0_5; return true;
      default: return false;
    }
  }
  return false;
}

const char* smu_setup_status_name(SmuSetupStatus status) {
  switch (status) {
    case SmuSetupStatus::kOk: return "ok";
    case SmuSetupStatus::kNotNavi2x: return "not a GC 10.3 MP1 version";
    case SmuSetupStatus::kUnknownMp1: return "MP1 version unknown to the firmware unit";
    case SmuSetupStatus::kNoMailbox: return "SMU mailbox not reachable";
  }
  return "unknown";
}

SmuSetupStatus prepare_smu(amd_fw::IAmdFwDevice& device, IpVersion gc, IpVersion mp1, IpVersion thm, bool apu, bool virtual_function,
                           uint32_t bios_scratch0_dword, SmuSetup* out) {
  sw::Backend expected = sw::Backend::Count;
  if (!navi2x_smu_backend(mp1, &expected)) [[unlikely]] return SmuSetupStatus::kNotNavi2x;
  SmuSetup setup;
  setup.gc = fw_version(gc);
  setup.mp1 = fw_version(mp1);
  setup.thm = fw_version(thm);
  setup.apu = apu;
  setup.virtual_function = virtual_function;
  setup.bios_scratch0_dword = bios_scratch0_dword;
  if (!amd_fw::smu_traits(amd_fw::Chip::Other, setup.mp1, apu, &setup.traits)) [[unlikely]] return SmuSetupStatus::kUnknownMp1;
  if (setup.traits.family != amd_fw::SmuFamily::Swsmu || setup.traits.backend != expected) [[unlikely]] return SmuSetupStatus::kUnknownMp1;
  if (!amd_fw::resolve_mailbox(device, setup.traits.mailbox, &setup.mailbox)) [[unlikely]] return SmuSetupStatus::kNoMailbox;
  setup.has_debug = setup.traits.has_debug_mailbox && amd_fw::resolve_mailbox(device, setup.traits.debug, &setup.debug);
  *out = setup;
  return SmuSetupStatus::kOk;
}

sw::Feature dpm_feature_of(sw::Clock clock, bool apu) {
  switch (clock) {
    case sw::Clock::Gfxclk: return sw::Feature::DpmGfxclk;
    case sw::Clock::Socclk: return sw::Feature::DpmSocclk;
    case sw::Clock::Uclk: return sw::Feature::DpmUclk;
    case sw::Clock::Fclk: return sw::Feature::DpmFclk;
    case sw::Clock::Dcefclk: return sw::Feature::DpmDcefclk;
    case sw::Clock::Vclk: case sw::Clock::Dclk: return apu ? sw::Feature::VcnDpm : sw::Feature::MmDpmPg;
    default: break;
  }
  return sw::Feature::Count;
}

// ------------------------------------------------------------------------------------------------------------------------------------ SMU

AmdNavi2xSmu::AmdNavi2xSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, allocators::IAllocator& allocator, const SmuSetup& setup)
    : device_(device),
      setup_(setup),
      mailbox_(device.registers(), time, setup_.mailbox, sw::kBackends[static_cast<uint32_t>(setup_.traits.backend)]),
      control_(mailbox_, setup_.mp1, setup_.traits.backend),
      power_(device, time, control_, amd_fw::thm_layout(setup_.thm), setup_.has_debug ? &setup_.debug : nullptr, setup_.bios_scratch0_dword),
      hooks_(*this),
      metrics_cache_(time),
      metrics_copy_(allocator) {
  mailbox_.set_virtual_function(setup_.virtual_function);
  if (const amd_fw::thm::ThmLayout* layout = amd_fw::thm_layout(setup_.thm)) thermal_.emplace(device, *layout);
}

AmdNavi2xSmu::~AmdNavi2xSmu() { device_.release(driver_table_); }

bool AmdNavi2xSmu::has_message(sw::Message message) const {
  return mailbox_.map().messages[static_cast<uint32_t>(message)].number != sw::kAbsent;
}

bool AmdNavi2xSmu::pmfw_running() { return amd_fw::pmfw_running(device_, setup_.traits); }

SmuStatus AmdNavi2xSmu::read_versions() {
  uint32_t version = 0, if_version = 0;
  SmuStatus status = mailbox_.send(sw::Message::GetSmuVersion, 0, &version);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  status = mailbox_.send(sw::Message::GetDriverIfVersion, 0, &if_version);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  control_.set_smu_version(version);
  if_version_ = if_version;
  amd_fw::MetricsSource source;
  source.backend = setup_.traits.backend;
  source.mp1 = setup_.mp1;
  source.firmware_version = version;
  source.driver_if_version = if_version;
  kernel::ScopedMutex guard(metrics_lock_);
  // A layout the firmware unit does not know leaves the reader not ready: read_sensor() then answers NotSupported.
  (void)metrics_.init(source);
  metrics_cache_.invalidate();
  versions_read_ = true;
  return SmuStatus::Ok;
}

SmuStatus AmdNavi2xSmu::setup_driver_table(uint64_t runtime_bytes) {
  amd_fw::DriverTablePlan plan;
  if (!amd_fw::driver_table_plan(setup_.traits.backend, false, runtime_bytes, &plan)) [[unlikely]] return SmuStatus::InvalidArgument;
  device_.release(driver_table_);
  if (!device_.allocate(plan.bytes, amd_fw::kDriverTableAlignment, plan.placement, &driver_table_)) [[unlikely]] {
    return SmuStatus::InvalidArgument;
  }
  kernel::ScopedMutex guard(metrics_lock_);
  metrics_copy_.clear();
  metrics_cache_.invalidate();
  const uint64_t bytes = metrics_.ready() ? metrics_.bytes() : 0;
  if (bytes > driver_table_.cpu.size()) [[unlikely]] return SmuStatus::InvalidArgument;
  if (bytes && !metrics_copy_.put_zeros(bytes)) [[unlikely]] return SmuStatus::InvalidArgument;
  return SmuStatus::Ok;
}

void AmdNavi2xSmu::release_driver_table() {
  device_.release(driver_table_);
  started_ = false;
  kernel::ScopedMutex guard(metrics_lock_);
  metrics_copy_.clear();
  metrics_cache_.invalidate();
}

SmuStatus AmdNavi2xSmu::run_start(const SmuStartInputs& inputs, bool resume, bool dpm_running, amd_fw::SwsmuStartReport* report) {
  if (!versions_read_ || !driver_table_.valid()) [[unlikely]] return SmuStatus::InvalidArgument;
  amd_fw::SwsmuStartConfig config = inputs.config;
  config.apu = setup_.apu;
  config.driver_table = driver_table_;
  hooks_.inputs = &inputs;
  amd_fw::AmdFwSwsmuStart start(device_, setup_.traits, control_, hooks_, thermal_.has_value() ? &thermal_.value() : nullptr, nullptr);
  const SmuStatus status = resume ? start.resume(config, dpm_running, report) : start.start(config, report);
  hooks_.inputs = nullptr;
  started_ = status == SmuStatus::Ok;
  {
    kernel::ScopedMutex guard(gfxoff_lock_);
    gfxoff_known_ = false;   // the next vote is sent whatever it is
    gfxoff_told_ = false;
  }
  {
    kernel::ScopedMutex guard(metrics_lock_);
    metrics_cache_.invalidate();
  }
  return status;
}

SmuStatus AmdNavi2xSmu::start(const SmuStartInputs& inputs, amd_fw::SwsmuStartReport* report) { return run_start(inputs, false, false, report); }

SmuStatus AmdNavi2xSmu::resume(const SmuStartInputs& inputs, bool dpm_running, amd_fw::SwsmuStartReport* report) {
  return run_start(inputs, true, dpm_running, report);
}

const DpmClockTable& AmdNavi2xSmu::dpm_table(sw::Clock clock) const {
  for (uint32_t i = 0; i < kDpmClockCount; ++i)
    if (kDpmClocks[i] == clock) return dpm_[i];
  static const DpmClockTable kEmpty;
  return kEmpty;
}

// --- hooks

SmuStatus AmdNavi2xSmu::Hooks::apu_power_up(amd_fw::AmdFwSmuControl& control) {
  if (!smu_.setup_.apu) return SmuStatus::Ok;
  // FirmwarePspSmu.md 7.3 step 4: VCN and JPEG powered up (argument 0) where the back end has the messages.
  if (smu_.has_message(sw::Message::PowerUpVcn)) {
    const SmuStatus status = control.mailbox().send(sw::Message::PowerUpVcn, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  if (smu_.has_message(sw::Message::PowerUpJpeg)) {
    const SmuStatus status = control.mailbox().send(sw::Message::PowerUpJpeg, 0);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
  }
  return SmuStatus::Ok;
}

SmuStatus AmdNavi2xSmu::Hooks::build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) {
  for (uint32_t i = 0; i < kDpmClockCount; ++i) {
    DpmClockTable& table = smu_.dpm_[i];
    table = DpmClockTable{};
    const sw::Clock clock = kDpmClocks[i];
    uint8_t bit = 0;
    uint32_t id = 0;
    const sw::Feature feature = dpm_feature_of(clock, smu_.setup_.apu);
    if (feature == sw::Feature::Count || !control.feature_bit(feature, &bit) || bit >= 64) continue;   // no such feature here
    if (((enabled_features >> bit) & 1) == 0) continue;                                                // DPM off: no levels
    if (control.clock_id(clock, &id) != SmuStatus::Ok) continue;                                      // the back end has no such clock
    uint32_t count = 0;
    bool fine = false;
    SmuStatus status = control.dpm_level_count(clock, &count, &fine);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    if (count == 0 || (!fine && count > kMaxDpmLevels)) [[unlikely]] return SmuStatus::InvalidArgument;
    if (fine) {
      // A fine-grained clock: its range is the first and the last level.
      if ((status = control.dpm_frequency(clock, 0, &table.mhz[0])) != SmuStatus::Ok) [[unlikely]] return status;
      if ((status = control.dpm_frequency(clock, count - 1, &table.mhz[1])) != SmuStatus::Ok) [[unlikely]] return status;
      table.count = 2;
    } else {
      for (uint32_t level = 0; level < count; ++level) {
        if ((status = control.dpm_frequency(clock, level, &table.mhz[level])) != SmuStatus::Ok) [[unlikely]] return status;
      }
      table.count = count;
    }
    table.fine_grained = fine;
    table.valid = true;
  }
  return SmuStatus::Ok;
}

bool AmdNavi2xSmu::Hooks::thermal_range(int32_t* minimum_c, int32_t* shutdown_c) {
  if (!inputs || !inputs->thermal_known) return false;
  *minimum_c = inputs->thermal_minimum_c;
  *shutdown_c = inputs->shutdown_c;
  return true;
}

// --- sensors

SmuStatus AmdNavi2xSmu::read_sensor(amd_fw::MetricsSensor sensor, uint32_t* value, bool force) {
  kernel::ScopedMutex guard(metrics_lock_);
  if (!started_ || !driver_table_.valid()) [[unlikely]] return SmuStatus::InvalidArgument;
  if (!metrics_.ready() || metrics_copy_.size() < metrics_.bytes()) [[unlikely]] return SmuStatus::NotSupported;
  if (!metrics_.reports(sensor)) return SmuStatus::NotSupported;
  bool refreshed = false;
  const SmuStatus status = metrics_cache_.read(mailbox_, device_, driver_table_.cpu, metrics_copy_.writable_view(), force, &refreshed);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return metrics_.read(metrics_copy_.view(), sensor, value);
}

int32_t AmdNavi2xSmu::temperature_millicelsius() {
  uint32_t value = 0;
  if (read_sensor(amd_fw::MetricsSensor::EdgeTemperature, &value) != SmuStatus::Ok) return -1;
  return value > 0x7FFFFFFFu ? -1 : static_cast<int32_t>(value);
}

// --- GFXOFF

bool AmdNavi2xSmu::apply_gfxoff_locked() {
  const bool want = gfxoff_vote_ && gfxoff_holds_ == 0;
  if (gfxoff_known_ && want == gfxoff_told_) return true;
  if (control_.set_gfxoff(want) != SmuStatus::Ok) [[unlikely]] return false;
  gfxoff_told_ = want;
  gfxoff_known_ = true;
  return true;
}

bool AmdNavi2xSmu::set_gfxoff_allowed(bool allow) {
  kernel::ScopedMutex guard(gfxoff_lock_);
  const bool previous = gfxoff_vote_;
  gfxoff_vote_ = allow;
  if (!apply_gfxoff_locked()) [[unlikely]] {
    gfxoff_vote_ = previous;
    return false;
  }
  return true;
}

bool AmdNavi2xSmu::hold_gfxoff() {
  kernel::ScopedMutex guard(gfxoff_lock_);
  if (gfxoff_holds_ == UINT32_MAX) [[unlikely]] return false;
  ++gfxoff_holds_;
  if (!apply_gfxoff_locked()) [[unlikely]] {
    --gfxoff_holds_;
    return false;
  }
  return true;
}

bool AmdNavi2xSmu::release_gfxoff() {
  kernel::ScopedMutex guard(gfxoff_lock_);
  if (gfxoff_holds_ == 0) [[unlikely]] return false;
  --gfxoff_holds_;
  if (!apply_gfxoff_locked()) [[unlikely]] {
    ++gfxoff_holds_;   // the SMU was not told: the hold stays in force
    return false;
  }
  return true;
}

bool AmdNavi2xSmu::gfxoff_allowed() const {
  kernel::ScopedMutex guard(gfxoff_lock_);
  return gfxoff_known_ && gfxoff_told_;
}

uint32_t AmdNavi2xSmu::gfxoff_holds() const {
  kernel::ScopedMutex guard(gfxoff_lock_);
  return gfxoff_holds_;
}

// --- resets and suspend

SmuStatus AmdNavi2xSmu::mode1_reset() {
  const SmuStatus status = power_.mode1_reset(false);
  if (status == SmuStatus::Ok) started_ = false;
  return status;
}

SmuStatus AmdNavi2xSmu::mode2_reset() {
  bool restore_pci = false;   // only the 13.0.6 class asks for it; no GC 10.3 back end does
  return power_.mode2_reset(&restore_pci);
}

SmuStatus AmdNavi2xSmu::prepare_mp1(amd_fw::Mp1Notice notice) { return power_.prepare_mp1(notice); }

amd_fw::SuspendPlan AmdNavi2xSmu::suspend_plan(amd_fw::SuspendReason reason, bool uploading_custom_pptable, bool baco_in_use) const {
  amd_fw::SuspendInputs in;
  in.mp1 = setup_.mp1;
  in.gc = setup_.gc;
  in.backend = setup_.traits.backend;
  in.reason = reason;
  in.apu = setup_.apu;
  in.apu_has_imu = false;   // no GC 10.3 APU has an IMU
  in.uploading_custom_pptable = uploading_custom_pptable;
  in.baco_in_use = baco_in_use;
  in.sriov_vf = setup_.virtual_function;
  return amd_fw::suspend_plan(in);
}

SmuStatus AmdNavi2xSmu::suspend(amd_fw::SuspendReason reason, bool uploading_custom_pptable, bool baco_in_use) {
  return power_.suspend(suspend_plan(reason, uploading_custom_pptable, baco_in_use));
}

}  // namespace hardware::amd_navi2x
