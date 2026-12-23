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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGmu.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"

namespace hardware::adreno_a7xx {

using adreno_gmu::PowerControl;

namespace {

// The PERF_TABLE message of an HFI v2 GMU holds 16 GX and 4 CX levels (AdrenoGmu.md section 10.3, message 4); tables are built no larger.
constexpr uint32_t kPerfTableGpuLevels = 16;
constexpr uint32_t kPerfTableGmuLevels = 4;

uint32_t read_le32(ConstByteView bytes, uint32_t offset) {
  return uint32_t{bytes[offset]} | (uint32_t{bytes[offset + 1]} << 8) | (uint32_t{bytes[offset + 2]} << 16) | (uint32_t{bytes[offset + 3]} << 24);
}

bool any_acd(const adreno_gmu::FrequencyTable& table) {
  bool any = false;
  for (uint32_t i = 0; i < table.count; ++i) any |= table.entry[i].acd_level != 0;
  return any;
}

}  // namespace

const char* gmu_probe_error_name(GmuProbeError error) {
  static constexpr const char* kNames[] = {"none", "incomplete input", "no interconnect path", "no RPMh command database", "no GPU operating point",
                                           "no GMU operating point", "RPMh votes", "bandwidth table", "A722 needs more than one bandwidth level",
                                           "GMU buffers", "no GMU firmware", "bad GMU firmware", "GMU firmware memory", "HFI queues",
                                           "RSCC/PDC programming"};
  const auto index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* gmu_power_error_name(GmuPowerError error) {
  static constexpr const char* kNames[] = {"none", "not probed", "already on", "GMU resume", "GMU wrapper power-up"};
  const auto index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

uint32_t image_hfi_version(const adreno_gmu::AdrenoGmuImage& image, const adreno_gmu::GmuLayout& layout) {
  const adreno_gmu::GmuVersions& versions = image.versions();
  if (versions.present & (1u << adreno_gmu::GmuVersions::kHfi)) return versions.value[adreno_gmu::GmuVersions::kHfi];
  uint32_t found = 0;
  // The last block that writes the word wins, as the load writes them in file order.
  (void)image.for_each_block(layout, [&found](const adreno_gmu::GmuBlock& block) {
    if (block.target != adreno_gmu::GmuBlock::Target::Dtcm) return true;
    if (block.offset > kDtcmHfiVersionOffset || kDtcmHfiVersionOffset - block.offset > block.payload.size() ||
        block.payload.size() - (kDtcmHfiVersionOffset - block.offset) < 4)
      return true;
    found = read_le32(block.payload, kDtcmHfiVersionOffset - block.offset);
    return true;
  });
  return found;
}

AdrenoA7xxGmu::AdrenoA7xxGmu(allocators::IAllocator& allocator) : file_(allocator) {}

void AdrenoA7xxGmu::reset_probe() {
  buffers_.release();
  file_.clear();
  image_ = adreno_gmu::AdrenoGmuImage{};
  gpu_table_ = {};
  gmu_table_ = {};
  levels_ = {};
  bandwidth_ = {};
  hfi_version_ = 0;
  probed_ = false;
}

bool AdrenoA7xxGmu::unprobe() {
  if (powered_) [[unlikely]] return false;
  reset_probe();
  return true;
}

uint32_t AdrenoA7xxGmu::current_peak_kbps() const {
  for (uint32_t i = 0; i < gpu_table_.count; ++i)
    if (gpu_table_.entry[i].hz == current_hz_) return gpu_table_.entry[i].peak_kbps;
  return gpu_table_.count ? gpu_table_.entry[gpu_table_.count - 1].peak_kbps : 0;
}

GmuProbeReport AdrenoA7xxGmu::probe(const GmuProbeInput& input) {
  GmuProbeReport report;
  if (probed_ || !input.chip || !input.gmu_chip || !input.board || !input.map || !input.time || !input.resources || !input.gpu_device ||
      !input.board->gmu_node || input.gmu_chip->chip_id != input.chip->chip_id) [[unlikely]] {
    report.error = GmuProbeError::Input;
    return report;
  }
  const bool wrapper_chip = !has_gmu(*input.chip);
  if (wrapper_chip != (input.gmu_chip->power == PowerControl::Wrapper) || wrapper_chip != input.board->wrapper) [[unlikely]] {
    report.error = GmuProbeError::Input;
    return report;
  }
  chip_ = input.chip;
  gmu_chip_ = input.gmu_chip;
  power_ = input.gmu_chip->power;
  idle_ = adreno_gmu::default_idle_level(*gmu_chip_);
  map_ = input.map;
  time_ = input.time;
  resources_ = input.resources;
  gpu_device_ = input.gpu_device;
  secure_ = input.secure;

  // 7.1 step 5: the GPU table (entry 0 off, then the allowed points in ascending order); the performance level starts at the top.
  const uint32_t gpu_capacity = wrapper_chip ? adreno_gmu::kMaxGpuLevels : kPerfTableGpuLevels;
  if (!adreno_gmu::build_frequency_table(input.board->gpu_opps.view(), input.supported_hw, gpu_capacity, &gpu_table_) || gpu_table_.count < 2)
      [[unlikely]] {
    report.error = GmuProbeError::GpuTable;
    reset_probe();
    return report;
  }
  current_hz_ = gpu_table_.max_hz();

  const adreno_gmu::GmuPlatform platform{input.resources, input.board->gmu_node, input.gpu_device, kInterconnectName, input.domains};
  use_llc_ = input.llcc != nullptr;
  llc_.bind(input.llcc, *gmu_chip_, power_, true);
  if (wrapper_chip) {
    wrapper_.bind(*map_, *gmu_chip_, *time_, platform);
    report.error = GmuProbeError::None;
    probed_ = true;
    return report;
  }
  report.error = probe_gmu(input, report);
  if (report.error != GmuProbeError::None) [[unlikely]] {
    reset_probe();
    return report;
  }
  const adreno_gmu::GmuControl control{map_, gmu_chip_, power_, idle_, time_, &channel_, &queues_, &oob_, &rpmh_, &interrupts_, &lines_};
  cycle_.bind(control, platform);
  // The remembered level (top) is sent at every resume (7.2 step 9); while powered down set_frequency only records it.
  (void)dcvs_.set_frequency(current_hz_, true);
  probed_ = true;
  return report;
}

GmuProbeError AdrenoA7xxGmu::probe_gmu(const GmuProbeInput& input, GmuProbeReport& report) {
  if (!input.board->has_interconnect) [[unlikely]] return GmuProbeError::NoInterconnect;
  if (!input.command_db) [[unlikely]] return GmuProbeError::NoCommandDb;
  if (!input.firmware || !input.gmu_memory) [[unlikely]] return GmuProbeError::Input;
  adreno_gmu::IAdrenoGmuCommandDb& db = *input.command_db;

  // The GMU's own levels (7.1 step 5).
  if (!adreno_gmu::build_frequency_table(input.board->gmu_opps.view(), 0, kPerfTableGmuLevels, &gmu_table_) || gmu_table_.count < 2) [[unlikely]]
    return GmuProbeError::GmuTable;

  // ACD (15.4): the table goes to the GMU only once the AOSS took the "ACD on" message.
  if (any_acd(gpu_table_)) {
    report.acd = adreno_gmu::notify_aoss_acd(input.aoss, gpu_table_);
    report.acd_enabled = report.acd == adreno_gmu::AossAcdStatus::Ok;
    if (!report.acd_enabled) {
      report.acd_dropped = true;
      for (uint32_t i = 0; i < gpu_table_.count; ++i) gpu_table_.entry[i].acd_level = 0;
    }
  }

  // ARC votes (15.4 performance table).
  report.votes = adreno_gmu::build_gx_votes(db, gpu_table_, ArrayView<uint32_t>(gx_votes_, gpu_table_.count));
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuProbeError::Votes;
  report.votes = adreno_gmu::build_cx_votes(db, gmu_table_, ArrayView<uint32_t>(cx_votes_, gmu_table_.count));
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuProbeError::Votes;

  // The bandwidth table (15.4): generated with BCMs and more than one level, else the chip's fixed table.
  adreno_gmu::build_bandwidth_levels(gpu_table_, &levels_);
  gmu_scales_bandwidth_ = adreno_gmu::gmu_scales_bandwidth(*gmu_chip_, levels_);
  report.generated_bandwidth = gmu_scales_bandwidth_;
  if (gmu_scales_bandwidth_) {
    report.votes = adreno_gmu::build_generated_bandwidth_table(db, *gmu_chip_, levels_, &bandwidth_);
  } else {
    if (chip_->chip == Chip::A722) [[unlikely]] return GmuProbeError::A722Bandwidth;
    if (!gmu_chip_->fixed_bandwidth) [[unlikely]] return GmuProbeError::BandwidthTable;
    report.votes = adreno_gmu::build_fixed_bandwidth_table(db, *gmu_chip_->fixed_bandwidth, &bandwidth_);
  }
  if (report.votes != adreno_gmu::VoteStatus::Ok) [[unlikely]] return GmuProbeError::BandwidthTable;

  // GMU memory (7.1 step 4, 9.3) and the image (8.2).
  report.buffers = buffers_.allocate(*gmu_chip_, power_, *input.gmu_memory, kGmuLogBytes);
  if (report.buffers != adreno_gmu::AdrenoGmuBuffers::Status::Ok) [[unlikely]] return GmuProbeError::Buffers;
  const GmuProbeError image = load_image(input, report);
  if (image != GmuProbeError::None) [[unlikely]] return image;

  const adreno_gmu::IAdrenoGmuMemory::Mapping& hfi = buffers_.buffer(adreno_gmu::AdrenoGmuBuffers::kHfi);
  if (!queues_.init(hfi.host, hfi.gmu_address, adreno_gmu::HfiVersion::V2)) [[unlikely]] return GmuProbeError::HfiQueues;
  channel_.bind(*map_, queues_, *time_);
  channel_.set_firmware_hfi_version(hfi_version_);
  oob_.bind(*map_, *time_, power_);
  interrupts_.bind(*map_);
  interrupts_.mask_all();
  dcvs_.bind({gmu_chip_, power_, &gpu_table_, &levels_, map_, &channel_, &oob_, input.resources, input.gpu_device, kInterconnectName});

  // 15.11: the RSCC and PDC, once per boot.
  report.rpmh = rpmh_.init(*map_, *gmu_chip_, &db);
  if (report.rpmh != adreno_gmu::RpmhStatus::Ok && report.rpmh != adreno_gmu::RpmhStatus::Skipped) [[unlikely]] return GmuProbeError::Rpmh;
  return GmuProbeError::None;
}

GmuProbeError AdrenoA7xxGmu::load_image(const GmuProbeInput& input, GmuProbeReport& report) {
  if (!gmu_chip_->gmu_firmware) [[unlikely]] return GmuProbeError::Input;
  if (!adreno_gmu::read_firmware(*input.firmware, StringView(gmu_chip_->gmu_firmware), file_)) [[unlikely]] return GmuProbeError::NoFirmware;
  report.image = image_.parse_blocks(file_.view(), buffers_.layout());
  if (report.image != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] return GmuProbeError::BadFirmware;
  if (!image_.requests().empty()) {
    report.buffers = buffers_.back_requests(image_.requests());
    if (report.buffers != adreno_gmu::AdrenoGmuBuffers::Status::Ok) [[unlikely]] return GmuProbeError::FirmwareMemory;
    report.image = image_.revalidate(buffers_.layout());
    if (report.image != adreno_gmu::GmuImageStatus::Ok) [[unlikely]] return GmuProbeError::BadFirmware;
  }
  hfi_version_ = image_hfi_version(image_, buffers_.layout());
  return GmuProbeError::None;
}

GmuPowerUpReport AdrenoA7xxGmu::power_up() {
  GmuPowerUpReport report;
  if (!probed_) [[unlikely]] return report;
  if (powered_) [[unlikely]] {
    report.error = GmuPowerError::AlreadyOn;
    return report;
  }
  if (power_ == PowerControl::Wrapper) {
    report.wrapper = wrapper_.power_up(gpu_table_, current_hz_, use_llc_ ? &llc_ : nullptr);
    if (!report.wrapper.ok()) [[unlikely]] {
      report.error = GmuPowerError::Wrapper;
      return report;
    }
    report.error = GmuPowerError::None;
    powered_ = true;
    return report;
  }
  adreno_gmu::ResumeInput input;
  input.start.chip = gmu_chip_;
  input.start.boot = adreno_gmu::GmuBootKind::Cold;
  input.start.power = power_;
  input.start.idle = idle_;
  input.start.image = &image_;
  input.start.buffers = &buffers_;
  input.hfi.perf = {&gpu_table_, &gmu_table_, ArrayView<const uint32_t>(gx_votes_, gpu_table_.count),
                    ArrayView<const uint32_t>(cx_votes_, gmu_table_.count), {}};
  input.hfi.bandwidth = &bandwidth_;
  input.hfi.ifpc = idle_ == adreno_gmu::IdleLevel::Ifpc;
  input.dcvs = &dcvs_;
  input.llc = use_llc_ ? &llc_ : nullptr;
  input.secure = secure_;
  input.bandwidth_kbytes = current_peak_kbps();
  input.gmu_scales_bandwidth = gmu_scales_bandwidth_;
  report.resume = cycle_.resume(input);
  if (!report.resume.ok()) [[unlikely]] {
    report.error = GmuPowerError::Resume;
    return report;
  }
  raytracing_ = report.resume.secure.ray_tracing;
  fuse_value_ = report.resume.secure.fuse_value;
  gmu_hung_ = false;
  (void)interrupts_.take_faults();   // anything from before this boot belongs to the GMU that was stopped
  report.error = GmuPowerError::None;
  powered_ = true;
  return report;
}

GmuPowerDownReport AdrenoA7xxGmu::power_down(bool gpu_initialized, bool gpu_hung) {
  GmuPowerDownReport report;
  if (!powered_) return report;
  report.was_on = true;
  if (gx_held_) release_gx();
  if (power_ == PowerControl::Wrapper) {
    report.wrapper = wrapper_.power_down(use_llc_ ? &llc_ : nullptr);
  } else {
    (void)take_faults();
    adreno_gmu::SlumberInput input;
    input.gpu_initialized = gpu_initialized;
    input.gmu_hung = gmu_hung_;
    input.gpu_hung = gpu_hung;
    report.slumber = cycle_.suspend(input, use_llc_ ? &llc_ : nullptr);
  }
  powered_ = false;
  gmu_hung_ = false;   // the GMU was stopped (orderly or forced off): the next boot starts it again
  return report;
}

GmuRecoveryReport AdrenoA7xxGmu::recover() {
  GmuRecoveryReport report;
  report.was_on = powered_;
  if (gx_held_) release_gx();
  if (power_ == PowerControl::Wrapper) {
    if (powered_) {
      report.wrapper_reset = wrapper_.reset();
      report.wrapper = wrapper_.power_down(use_llc_ ? &llc_ : nullptr);
    }
    powered_ = false;
    return report;
  }
  if (!probed_) [[unlikely]] return report;
  (void)take_faults();
  report.gmu_hung = gmu_hung_;
  if (powered_) report.gmu = cycle_.recover(gmu_hung_, use_llc_ ? &llc_ : nullptr);
  powered_ = false;
  gmu_hung_ = false;
  return report;
}

adreno_gmu::DcvsStatus AdrenoA7xxGmu::set_frequency(uint64_t hz) {
  if (!probed_) [[unlikely]] return adreno_gmu::DcvsStatus::NotReady;
  if (power_ == PowerControl::Wrapper) {
    // 15.12: the host sets the OPP itself. As on the GMU path, a frequency the table does not have selects the top level.
    uint64_t chosen = gpu_table_.max_hz();
    for (uint32_t i = 1; i < gpu_table_.count; ++i) chosen = gpu_table_.entry[i].hz == hz ? hz : chosen;
    if (chosen == current_hz_ && powered_) return adreno_gmu::DcvsStatus::Unchanged;
    current_hz_ = chosen;
    if (!powered_) return adreno_gmu::DcvsStatus::Deferred;
    if (resources_->set_operating_point(*gpu_device_, chosen, 0) != driver::ResourceStatus::Ok) [[unlikely]]
      return adreno_gmu::DcvsStatus::BandwidthFailed;
    return adreno_gmu::DcvsStatus::Ok;
  }
  const adreno_gmu::DcvsStatus status = dcvs_.set_frequency(hz, !powered_);
  if (status == adreno_gmu::DcvsStatus::HfiFailed) [[unlikely]] gmu_hung_ = true;
  if (status != adreno_gmu::DcvsStatus::NotReady) current_hz_ = dcvs_.current_hz();
  return status;
}

GxAccess AdrenoA7xxGmu::hold_gx() {
  if (!powered_) return GxAccess::NotPowered;
  if (power_ == PowerControl::Wrapper) {
    gx_held_ = true;   // the host holds GX itself while powered (15.1): no request exists
    return GxAccess::Held;
  }
  if (oob_.set(adreno_gmu::OobRequest::Gpu) != adreno_gmu::OobStatus::Ok) [[unlikely]] {
    gmu_hung_ = true;
    return GxAccess::Timeout;
  }
  gx_held_ = true;
  return GxAccess::Held;
}

void AdrenoA7xxGmu::release_gx() {
  if (!gx_held_) return;
  gx_held_ = false;
  if (power_ == PowerControl::Wrapper || !powered_) return;
  (void)oob_.clear(adreno_gmu::OobRequest::Gpu);
}

adreno_gmu::OobStatus AdrenoA7xxGmu::acquire_perf_counter() {
  if (power_ == PowerControl::Wrapper) return adreno_gmu::OobStatus::NotAvailable;
  if (!powered_) [[unlikely]] return adreno_gmu::OobStatus::Timeout;
  const adreno_gmu::OobStatus status = oob_.acquire_perf_counter();
  if (status == adreno_gmu::OobStatus::Timeout) [[unlikely]] gmu_hung_ = true;
  return status;
}

adreno_gmu::OobStatus AdrenoA7xxGmu::release_perf_counter() {
  if (power_ == PowerControl::Wrapper) return adreno_gmu::OobStatus::NotAvailable;
  if (!powered_) return adreno_gmu::OobStatus::Ok;   // the stop forgot the holders
  return oob_.release_perf_counter();
}

bool AdrenoA7xxGmu::on_gmu_line() {
  if (power_ == PowerControl::Wrapper || !lines_.enabled(adreno_gmu::GmuLine::Gmu)) return false;
  return interrupts_.on_gmu_line();
}

bool AdrenoA7xxGmu::on_hfi_line() {
  if (power_ == PowerControl::Wrapper || !lines_.enabled(adreno_gmu::GmuLine::Hfi)) return false;
  return interrupts_.on_hfi_line();
}

bool AdrenoA7xxGmu::take_faults() {
  const uint32_t faults = interrupts_.take_faults();
  if (faults & (adreno_gmu::kFaultWatchdog | adreno_gmu::kFaultCm3)) gmu_hung_ = true;
  return gmu_hung_;
}

adreno_gmu::GpuInterruptGuard AdrenoA7xxGmu::begin_gpu_interrupt() {
  if (power_ == PowerControl::Wrapper) return adreno_gmu::GpuInterruptGuard{};
  return adreno_gmu::begin_gpu_interrupt(*map_, *gmu_chip_, power_, *time_);
}

void AdrenoA7xxGmu::end_gpu_interrupt(adreno_gmu::GpuInterruptGuard& guard, bool hard_fault) {
  if (power_ == PowerControl::Wrapper) return;
  adreno_gmu::end_gpu_interrupt(*map_, guard, hard_fault);
}

}  // namespace hardware::adreno_a7xx
