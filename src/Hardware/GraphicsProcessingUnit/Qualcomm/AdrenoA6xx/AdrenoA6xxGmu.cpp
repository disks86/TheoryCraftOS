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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmu.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"

namespace hardware::adreno_a6xx {

using adreno_gmu::PowerControl;
using driver::ResourceStatus;

namespace {

bool any_acd(const adreno_gmu::FrequencyTable& table) {
  bool any = false;
  for (uint32_t i = 0; i < table.count; ++i) any |= table.entry[i].acd_level != 0;
  return any;
}

PowerControl gmu_power(const GmuPowerConfig& config) {
  return config.chip.gmu ? config.chip.gmu->power : PowerControl::Wrapper;
}

}  // namespace

const char* gmu_prepare_error_name(GmuPrepareError error) {
  static constexpr const char* kNames[] = {"none",          "incomplete configuration", "no GPU operating point", "no GMU operating point",
                                           "RPMh votes",    "bandwidth table",          "GMU buffers",            "no GMU firmware",
                                           "bad GMU firmware", "GMU firmware memory",   "HFI queues",             "RSCC/PDC programming"};
  const auto index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* gmu_power_failure_name(GmuPowerFailure failure) {
  static constexpr const char* kNames[] = {"none", "not prepared", "GMU resume"};
  const auto index = static_cast<uint8_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

AdrenoA6xxGmuPower::AdrenoA6xxGmuPower(const GmuPowerConfig& config)
    : config_(config), power_(gmu_power(config)), file_(*config.allocator) {}

AdrenoA6xxGmuPower::~AdrenoA6xxGmuPower() {
  // The routines must not outlive this object.
  set_enabled(adreno_gmu::GmuLine::Hfi, false);
  set_enabled(adreno_gmu::GmuLine::Gmu, false);
}

void AdrenoA6xxGmuPower::reset_prepare() {
  buffers_.release();
  file_.clear();
  image_ = adreno_gmu::AdrenoGmuImage{};
  gpu_table_ = {};
  gmu_table_ = {};
  levels_ = {};
  bandwidth_ = {};
  gmu_scales_bandwidth_ = false;
  prepared_ = false;
}

bool AdrenoA6xxGmuPower::unprepare() {
  if (powered_) [[unlikely]] return false;
  reset_prepare();
  return true;
}

uint32_t AdrenoA6xxGmuPower::current_peak_kbps() const {
  const uint64_t hz = dcvs_.current_hz();
  for (uint32_t i = 1; i < gpu_table_.count; ++i)
    if (gpu_table_.entry[i].hz == hz) return gpu_table_.entry[i].peak_kbps;
  return gpu_table_.count ? gpu_table_.entry[gpu_table_.count - 1].peak_kbps : 0;
}

GmuPrepareReport AdrenoA6xxGmuPower::prepare() {
  GmuPrepareReport report;
  if (prepared_ || !config_.complete() || !config_.chip.gmu->gmu_firmware) [[unlikely]] {
    report.error = GmuPrepareError::Config;
    return report;
  }
  idle_ = adreno_gmu::default_idle_level(*config_.chip.gmu);
  report.error = prepare_tables(report);
  if (report.error == GmuPrepareError::None) report.error = prepare_memory(report);
  if (report.error != GmuPrepareError::None) [[unlikely]] {
    reset_prepare();
    return report;
  }
  const adreno_gmu::GmuControl control{config_.map, config_.chip.gmu, power_, idle_, config_.time, &channel_, &queues_, &oob_, &rpmh_,
                                       &interrupts_, this};
  cycle_.bind(control, config_.platform);
  // The remembered level (the top one) is sent at every power-up (AdrenoGmu.md 7.2 step 11); powered down, set_frequency only records it.
  (void)dcvs_.set_frequency(gpu_table_.max_hz(), true);
  prepared_ = true;
  return report;
}

GmuPrepareError AdrenoA6xxGmuPower::prepare_tables(GmuPrepareReport& report) {
  const adreno_gmu::ChipInfo& chip = *config_.chip.gmu;
  adreno_gmu::IAdrenoGmuCommandDb& db = *config_.command_db;
  // 7.1 step 3: the GPU table (entry 0 off, then the allowed points ascending) and the GMU's own levels, sized for PERF_TABLE.
  if (!adreno_gmu::build_frequency_table(config_.gpu_points, config_.supported_hw, kGmuPerfGpuLevels, &gpu_table_) || gpu_table_.count < 2)
      [[unlikely]]
    return GmuPrepareError::GpuTable;
  if (!adreno_gmu::build_frequency_table(config_.gmu_points, 0, kGmuPerfGmuLevels, &gmu_table_) || gmu_table_.count < 2) [[unlikely]]
    return GmuPrepareError::GmuTable;

  // ACD goes to the GMU only once the AOSS took the "ACD on" message.
  if (any_acd(gpu_table_)) {
    report.acd = adreno_gmu::notify_aoss_acd(config_.aoss, gpu_table_);
    report.acd_enabled = report.acd == adreno_gmu::AossAcdStatus::Ok;
    if (!report.acd_enabled) {
      report.acd_dropped = true;
      for (uint32_t i = 0; i < gpu_table_.count; ++i) gpu_table_.entry[i].acd_level = 0;
    }
  }

  // The ARC votes of the performance table.
  report.votes = adreno_gmu::build_gx_votes(db, gpu_table_, ArrayView<uint32_t>(gx_votes_, gpu_table_.count));
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuPrepareError::Votes;
  report.votes = adreno_gmu::build_cx_votes(db, gmu_table_, ArrayView<uint32_t>(cx_votes_, gmu_table_.count));
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuPrepareError::Votes;

  // The bandwidth table: generated where the chip lists BCMs and there is more than one level, else the chip's fixed table.
  adreno_gmu::build_bandwidth_levels(gpu_table_, &levels_);
  gmu_scales_bandwidth_ = adreno_gmu::gmu_scales_bandwidth(chip, levels_);
  report.generated_bandwidth = gmu_scales_bandwidth_;
  if (gmu_scales_bandwidth_) {
    report.votes = adreno_gmu::build_generated_bandwidth_table(db, chip, levels_, &bandwidth_);
  } else {
    if (!chip.fixed_bandwidth) [[unlikely]] return GmuPrepareError::BandwidthTable;
    report.votes = adreno_gmu::build_fixed_bandwidth_table(db, *chip.fixed_bandwidth, &bandwidth_);
  }
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuPrepareError::BandwidthTable;
  return GmuPrepareError::None;
}

GmuPrepareError AdrenoA6xxGmuPower::prepare_memory(GmuPrepareReport& report) {
  const adreno_gmu::ChipInfo& chip = *config_.chip.gmu;
  // 7.1 step 4: the GMU buffers of AdrenoGmu.md 9.1 (the A630 family's debug buffer included).
  report.buffers = buffers_.allocate(chip, power_, *config_.gmu_memory);
  if (report.buffers != adreno_gmu::AdrenoGmuBuffers::Status::Ok) [[unlikely]] return GmuPrepareError::Buffers;

  // 8.2: the image. The A630 family's is raw ITCM contents; every later part's is a block image whose memory requests are backed here.
  if (!adreno_gmu::read_firmware(*config_.firmware, StringView(chip.gmu_firmware), file_)) [[unlikely]] return GmuPrepareError::NoFirmware;
  if (legacy()) {
    report.image = image_.parse_raw(file_.view());
    if (report.image != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] return GmuPrepareError::BadFirmware;
  } else {
    report.image = image_.parse_blocks(file_.view(), buffers_.layout());
    if (report.image != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] return GmuPrepareError::BadFirmware;
    if (!image_.requests().empty()) {
      report.buffers = buffers_.back_requests(image_.requests());
      if (report.buffers != adreno_gmu::AdrenoGmuBuffers::Status::Ok) [[unlikely]] return GmuPrepareError::FirmwareMemory;
      report.image = image_.revalidate(buffers_.layout());
      if (report.image != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] return GmuPrepareError::BadFirmware;
    }
  }

  // The HFI queue table in the chip's version (v1 on the A630 family), the channel, the OOB, the interrupts masked until the boot.
  const adreno_gmu::IAdrenoGmuMemory::Mapping& hfi = buffers_.buffer(adreno_gmu::AdrenoGmuBuffers::kHfi);
  const adreno_gmu::HfiVersion version = legacy() ? adreno_gmu::HfiVersion::V1 : adreno_gmu::HfiVersion::V2;
  if (!queues_.init(hfi.host, hfi.gmu_address, version)) [[unlikely]] return GmuPrepareError::HfiQueues;
  channel_.bind(*config_.map, queues_, *config_.time);
  oob_.bind(*config_.map, *config_.time, power_);
  interrupts_.bind(*config_.map);
  interrupts_.mask_all();
  dcvs_.bind({config_.chip.gmu, power_, &gpu_table_, &levels_, config_.map, &channel_, &oob_,
              config_.platform.resources, config_.platform.gpu, config_.platform.interconnect});
  // 9.6: the system cache slices, only where the SoC's LLCC offers them.
  llc_.bind(config_.llcc, chip, power_, config_.mmu500);

  // AdrenoGmu.md 15.11: the RSCC and PDC, once per boot.
  report.rpmh = rpmh_.init(*config_.map, chip, config_.command_db);
  if (report.rpmh != adreno_gmu::RpmhStatus::Ok && report.rpmh != adreno_gmu::RpmhStatus::Skipped) [[unlikely]] return GmuPrepareError::Rpmh;
  return GmuPrepareError::None;
}

// --------------------------------------------------------------------------------------------------------------------------- the lines

const driver::PlatformInterrupt* AdrenoA6xxGmuPower::line_named(StringView name) const {
  const driver::PlatformDevice& node = *config_.platform.gmu;
  for (uint32_t i = 0; i < node.interrupt_count; ++i) {
    if (node.interrupts[i].name.view().equals(name)) return &node.interrupts[i];
  }
  return nullptr;
}

void AdrenoA6xxGmuPower::set_enabled(adreno_gmu::GmuLine line, bool enabled) {
  const bool hfi = line == adreno_gmu::GmuLine::Hfi;
  bool& attached = hfi ? hfi_attached_ : ao_attached_;
  if (!config_.interrupts || !config_.platform.gmu || attached == enabled) return;
  const driver::PlatformInterrupt* irq = line_named(hfi ? kGmuHfiLine : kGmuAoLine);
  if (!irq) return;   // the node names no such line: polled
  const driver::InterruptRoutine routine = hfi ? &AdrenoA6xxGmuPower::hfi_routine : &AdrenoA6xxGmuPower::ao_routine;
  if (enabled) {
    attached = config_.interrupts->attach(irq->number, irq->level, irq->active_high, routine, this, hfi ? "adreno-a6xx-gmu-hfi" : "adreno-a6xx-gmu");
  } else {
    config_.interrupts->detach(irq->number, routine, this);
    attached = false;
  }
}

bool AdrenoA6xxGmuPower::hfi_routine(void* context) {
  AdrenoA6xxGmuPower& power = *static_cast<AdrenoA6xxGmuPower*>(context);
  if (!power.interrupts_.on_hfi_line()) return false;
  if (power.notify_) power.notify_(power.notify_context_);
  return true;
}

bool AdrenoA6xxGmuPower::ao_routine(void* context) {
  AdrenoA6xxGmuPower& power = *static_cast<AdrenoA6xxGmuPower*>(context);
  if (!power.interrupts_.on_gmu_line()) return false;
  if (power.notify_) power.notify_(power.notify_context_);
  return true;
}

void AdrenoA6xxGmuPower::take_line_faults() {
  // Lines that are not attached are read here (the routines would have done it).
  if (!hfi_attached_) (void)interrupts_.on_hfi_line();
  if (!ao_attached_) (void)interrupts_.on_gmu_line();
  const uint32_t faults = interrupts_.take_faults();
  if ((faults & (adreno_gmu::kFaultWatchdog | adreno_gmu::kFaultCm3)) != 0) gmu_hung_ = true;
}

// --------------------------------------------------------------------------------------------------------------------------- power

bool AdrenoA6xxGmuPower::power_up() {
  if (!prepared_) [[unlikely]] {
    failure_ = GmuPowerFailure::NotPrepared;
    return false;
  }
  if (powered_) return true;
  failure_ = GmuPowerFailure::None;
  adreno_gmu::ResumeInput input;
  input.start.chip = config_.chip.gmu;
  input.start.boot = adreno_gmu::GmuBootKind::Cold;
  input.start.power = power_;
  input.start.idle = idle_;
  input.start.image = &image_;
  input.start.buffers = &buffers_;
  input.start.top_gx_vote = gx_votes_[gpu_table_.count - 1];   // legacy GX rail on (AdrenoGmu.md 15.5)
  input.hfi.perf = {&gpu_table_, &gmu_table_, ArrayView<const uint32_t>(gx_votes_, gpu_table_.count),
                    ArrayView<const uint32_t>(cx_votes_, gmu_table_.count), {}};
  input.hfi.bandwidth = &bandwidth_;
  input.hfi.ifpc = idle_ == adreno_gmu::IdleLevel::Ifpc;
  input.hfi.boot_state = adreno_gmu::BootState::Cold;
  if (buffers_.has(adreno_gmu::AdrenoGmuBuffers::kDebug)) {
    const adreno_gmu::IAdrenoGmuMemory::Mapping& debug = buffers_.buffer(adreno_gmu::AdrenoGmuBuffers::kDebug);
    input.hfi.debug_address = debug.gmu_address;
    input.hfi.debug_bytes = debug.bytes;
  }
  input.dcvs = &dcvs_;
  input.llc = config_.llcc ? &llc_ : nullptr;
  input.secure = config_.secure;
  input.bandwidth_kbytes = current_peak_kbps();
  input.gmu_scales_bandwidth = gmu_scales_bandwidth_;
  resume_ = cycle_.resume(input);
  if (!resume_.ok()) [[unlikely]] {
    failure_ = GmuPowerFailure::Resume;
    return false;
  }
  boot_slumber_held_ = resume_.start.boot_slumber_held;
  initialized_ = false;
  gmu_hung_ = false;
  hung_reported_ = false;
  (void)interrupts_.take_faults();   // anything from before this boot belongs to the GMU that was stopped
  powered_ = true;
  ++ups_;
  return true;
}

void AdrenoA6xxGmuPower::gpu_initialized() {
  initialized_ = true;
  boot_slumber_held_ = false;   // step 38 cleared it
}

void AdrenoA6xxGmuPower::power_down() {
  if (!powered_) return;
  take_line_faults();
  // A630 family: hw_init did not reach step 38 in this power cycle, so the BOOT_SLUMBER request of the firmware start is still set. Release it
  // as step 38 would (Linux clears it on hw_init's every exit); an unanswered release means the GMU is hung.
  if (boot_slumber_held_ && !gmu_hung_) {
    if (oob_.clear(adreno_gmu::OobRequest::BootSlumber) != adreno_gmu::OobStatus::Ok) [[unlikely]] gmu_hung_ = true;
    boot_slumber_held_ = false;
  }
  adreno_gmu::SlumberInput input;
  input.gpu_initialized = initialized_;
  input.gmu_hung = gmu_hung_;
  input.gpu_hung = false;
  slumber_ = cycle_.suspend(input, config_.llcc ? &llc_ : nullptr);
  powered_ = false;
  gmu_hung_ = false;   // the GMU was stopped (orderly or forced off): the next power-up boots it again
  hung_reported_ = false;
  boot_slumber_held_ = false;
  initialized_ = false;
}

void AdrenoA6xxGmuPower::force_off() {
  if (!prepared_) [[unlikely]] {
    collapse_ = ResourceStatus::Failed;
    return;
  }
  if (powered_) {
    take_line_faults();
    recovery_ = cycle_.recover(gmu_hung_, config_.llcc ? &llc_ : nullptr);
    collapse_ = recovery_.cx_off;
  } else {
    // Already down (a failed hw_init powered it off): only the collapse remains.
    recovery_ = {};
    collapse_ = config_.platform.domains ? config_.platform.domains->force_off_and_wait(*config_.platform.gmu, kCxDomain,
                                                                                       adreno_gmu::kCxForceOffTimeoutUs)
                                         : ResourceStatus::Unsupported;
    recovery_.cx_off = collapse_;
  }
  powered_ = false;
  gmu_hung_ = false;
  hung_reported_ = false;
  boot_slumber_held_ = false;
  initialized_ = false;
}

bool AdrenoA6xxGmuPower::poll_fault() {
  if (!powered_) return false;
  take_line_faults();
  if (!gmu_hung_ || hung_reported_) return false;
  hung_reported_ = true;   // once per hang: the recovery that follows stops the GMU
  ++faults_;
  return true;
}

adreno_gmu::DcvsStatus AdrenoA6xxGmuPower::set_frequency(uint64_t hz) {
  if (!prepared_) [[unlikely]] return adreno_gmu::DcvsStatus::NotReady;
  const adreno_gmu::DcvsStatus status = dcvs_.set_frequency(hz, !powered_);
  if (status == adreno_gmu::DcvsStatus::HfiFailed || status == adreno_gmu::DcvsStatus::OobFailed) [[unlikely]] gmu_hung_ = true;
  return status;
}

}  // namespace hardware::adreno_a6xx
