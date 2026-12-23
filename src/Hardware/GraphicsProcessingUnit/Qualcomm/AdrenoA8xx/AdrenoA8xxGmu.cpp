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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGmu.hpp"

namespace hardware::adreno_a8xx {

using namespace adreno_gmu;

const char* gmu_prepare_status_name(GmuPrepareStatus status) {
  switch (status) {
    case GmuPrepareStatus::Ok: return "ok";
    case GmuPrepareStatus::Input: return "incomplete GMU input";
    case GmuPrepareStatus::Buffers: return "GMU buffers could not be mapped";
    case GmuPrepareStatus::Image: return "GMU image refused";
    case GmuPrepareStatus::ImageMemory: return "GMU image memory could not be mapped";
    case GmuPrepareStatus::Queues: return "HFI queues could not be laid out";
    case GmuPrepareStatus::FrequencyTable: return "no usable operating point";
    case GmuPrepareStatus::Votes: return "ARC votes could not be built from cmd-db";
    case GmuPrepareStatus::Bandwidth: return "bandwidth table could not be built";
  }
  return "?";
}

namespace {
constexpr uint32_t line_bit(GmuLine line) { return line == GmuLine::Gmu ? 1u : 2u; }
}  // namespace

AdrenoA8xxGmu::AdrenoA8xxGmu(const ChipInfo& chip, AdrenoGmuRegisterMap& map, AdrenoA8xxAperture& aperture, driver::ITimeSource& time)
    : chip_(chip), gmu_chip_(gmu_chip(chip)), map_(map), aperture_(aperture), time_(time) {}

void AdrenoA8xxGmu::set_enabled(GmuLine line, bool enabled) {
  if (enabled) {
    __atomic_or_fetch(&lines_, line_bit(line), __ATOMIC_ACQ_REL);
  } else {
    __atomic_and_fetch(&lines_, ~line_bit(line), __ATOMIC_ACQ_REL);
  }
}

bool AdrenoA8xxGmu::line_enabled(GmuLine line) const { return (__atomic_load_n(&lines_, __ATOMIC_ACQUIRE) & line_bit(line)) != 0; }

bool AdrenoA8xxGmu::on_gmu_line() { return line_enabled(GmuLine::Gmu) && interrupts_.on_gmu_line(); }

bool AdrenoA8xxGmu::on_hfi_line() { return line_enabled(GmuLine::Hfi) && interrupts_.on_hfi_line(); }

GmuPrepareStatus AdrenoA8xxGmu::build_tables(const GmuSoc& soc, GmuPrepareReport* report) {
  // Section 15 "Frequency scaling": the OPP tables, filtered by the speed bin (section 1).
  if (!build_frequency_table(soc.gpu_points, soc.supported_hw, kMaxGpuLevels, &gpu_table_) ||
      !build_frequency_table(soc.gmu_points, 0, kMaxGmuLevels, &gmu_table_)) [[unlikely]] {
    return GmuPrepareStatus::FrequencyTable;
  }
  if (gpu_table_.count < 2 || gmu_table_.count < 2) [[unlikely]] return GmuPrepareStatus::FrequencyTable;
  // "HFI on A8xx" step 1: GX levels (GX ARC vote, dependent ARC vote, kHz) and CX levels (CX ARC vote, kHz).
  VoteStatus votes = build_gx_votes(*soc.command_db, gpu_table_, ArrayView<uint32_t>(gx_votes_, gpu_table_.count));
  if (votes == VoteStatus::Ok) votes = build_dependency_votes(*soc.command_db, gpu_table_, ArrayView<uint32_t>(dependency_votes_, gpu_table_.count));
  if (votes == VoteStatus::Ok) votes = build_cx_votes(*soc.command_db, gmu_table_, ArrayView<uint32_t>(cx_votes_, gmu_table_.count));
  if (votes != VoteStatus::Ok) [[unlikely]] {
    report->votes = votes;
    return GmuPrepareStatus::Votes;
  }
  // Step 2: the bandwidth table, generated when the GMU scales bandwidth itself, else the chip's fixed table.
  build_bandwidth_levels(gpu_table_, &levels_);
  report->generated_bandwidth = gmu_scales_bandwidth(*gmu_chip_, levels_);
  if (report->generated_bandwidth) {
    votes = build_generated_bandwidth_table(*soc.command_db, *gmu_chip_, levels_, &bandwidth_);
  } else if (gmu_chip_->fixed_bandwidth) {
    votes = build_fixed_bandwidth_table(*soc.command_db, *gmu_chip_->fixed_bandwidth, &bandwidth_);
  } else {
    votes = VoteStatus::NoResource;
  }
  if (votes != VoteStatus::Ok) [[unlikely]] {
    report->votes = votes;
    return GmuPrepareStatus::Bandwidth;
  }
  return GmuPrepareStatus::Ok;
}

GmuPrepareReport AdrenoA8xxGmu::prepare(const GmuSoc& soc, ConstByteView gmu_file) {
  GmuPrepareReport report;
  if (!gmu_chip_ || !soc.memory || !soc.command_db || !soc.resources || !soc.gmu_node || !soc.gpu_node || prepared_) [[unlikely]] {
    report.status = GmuPrepareStatus::Input;
    return report;
  }
  const PowerControl power = gmu_chip_->power;
  // Section 8 "GMU memory".
  report.buffers = buffers_.allocate(*gmu_chip_, power, *soc.memory);
  if (report.buffers != AdrenoGmuBuffers::Status::Ok) [[unlikely]] {
    report.status = GmuPrepareStatus::Buffers;
    return report;
  }
  // The image: every block in a TCM or a buffer; the memory it asks for backed at its address.
  report.image = image_.parse_blocks(gmu_file, buffers_.layout());
  if (report.image == GmuImageStatus::Ok && image_.requests().size() != 0) {
    if (buffers_.back_requests(image_.requests()) != AdrenoGmuBuffers::Status::Ok) [[unlikely]] {
      buffers_.release();
      report.status = GmuPrepareStatus::ImageMemory;
      return report;
    }
    report.image = image_.revalidate(buffers_.layout());
  }
  if (report.image != GmuImageStatus::Ok) [[unlikely]] {
    buffers_.release();
    report.status = GmuPrepareStatus::Image;
    return report;
  }
  const IAdrenoGmuMemory::Mapping& hfi = buffers_.buffer(AdrenoGmuBuffers::kHfi);
  if (!queues_.init(hfi.host, hfi.gmu_address, HfiVersion::V2)) [[unlikely]] {
    buffers_.release();
    report.status = GmuPrepareStatus::Queues;
    return report;
  }
  report.status = build_tables(soc, &report);
  if (report.status != GmuPrepareStatus::Ok) [[unlikely]] {
    buffers_.release();
    return report;
  }
  // A8xx needs no RPMh/PDC programming by the host (section 8 step 2 only wakes the RSC); init answers Skipped.
  (void)rpmh_.init(map_, *gmu_chip_, soc.command_db);

  soc_ = soc;
  channel_.bind(map_, queues_, time_);
  oob_.bind(map_, time_, power);
  interrupts_.bind(map_);
  dcvs_.bind({gmu_chip_, power, &gpu_table_, &levels_, &map_, &channel_, &oob_, soc.resources, soc.gpu_node, soc.interconnect});
  llc_.bind(soc.llcc, *gmu_chip_, power, soc.mmu500);
  const IdleLevel idle = default_idle_level(*gmu_chip_);
  const GmuControl control{&map_, gmu_chip_, power, idle, &time_, &channel_, &queues_, &oob_, &rpmh_, &interrupts_, this};
  cycle_.bind(control, {soc.resources, soc.gmu_node, soc.gpu_node, soc.interconnect, soc.domains});

  input_ = ResumeInput{};
  input_.start.chip = gmu_chip_;
  input_.start.boot = GmuBootKind::Cold;
  input_.start.power = power;
  input_.start.idle = idle;
  input_.start.image = &image_;
  input_.start.buffers = &buffers_;
  input_.hfi.perf = {&gpu_table_, &gmu_table_, ArrayView<const uint32_t>(gx_votes_, gpu_table_.count),
                     ArrayView<const uint32_t>(cx_votes_, gmu_table_.count), ArrayView<const uint32_t>(dependency_votes_, gpu_table_.count)};
  input_.hfi.bandwidth = &bandwidth_;
  input_.hfi.ifpc = has_ifpc(chip_);
  input_.dcvs = &dcvs_;
  input_.llc = soc.llcc ? &llc_ : nullptr;
  input_.secure = soc.secure;
  // Section 7 step 4: the boot vote is the peak bandwidth of the highest GPU level (the level the GMU boots towards; decision in the status).
  input_.bandwidth_kbytes = levels_.max_kbps();
  input_.gmu_scales_bandwidth = report.generated_bandwidth;
  // Step 6: always a cold boot (the safe choice; the warm path was never tried on hardware).
  input_.allow_warm_boot = false;
  prepared_ = true;
  return report;
}

void AdrenoA8xxGmu::release() {
  if (!prepared_) return;
  buffers_.release();
  prepared_ = false;
}

GmuResumeReport AdrenoA8xxGmu::resume() {
  GmuResumeReport report;
  if (!prepared_) [[unlikely]] {
    report.gmu.failed = ResumeStep::Input;
    return report;
  }
  // GX comes up from reset: the aperture register is at its reset value, the global view.
  aperture_.power_lost();
  report.gmu = cycle_.resume(input_);
  if (!report.gmu.ok()) [[unlikely]] return report;
  // Section 1 / 7 step 3: the slices (GEN1 always every slice) and section 7 step 2: ray tracing.
  report.slice_mask = enabled_slices(chip_, report.gmu.slice_mask);
  report.slices_valid = enabled_slices_valid(report.slice_mask) && aperture_.set_slice_mask(report.slice_mask);
  report.ray_tracing = report.gmu.secure.ray_tracing;
  if (!report.slices_valid) [[unlikely]] {
    // The GPU cannot be used with no slice: stop the GMU again (forced off) so that nothing stays on.
    SlumberInput stop;
    stop.gmu_hung = true;
    (void)cycle_.suspend(stop, input_.llc);
    aperture_.power_lost();
    return report;
  }
  slice_mask_ = report.slice_mask;
  ray_tracing_ = report.ray_tracing;
  return report;
}

SlumberReport AdrenoA8xxGmu::suspend(bool gpu_initialized, bool gpu_hung, bool gmu_hung) {
  SlumberInput input;
  input.gpu_initialized = gpu_initialized;
  input.gpu_hung = gpu_hung;
  input.gmu_hung = gmu_hung;
  const SlumberReport report = cycle_.suspend(input, input_.llc);
  aperture_.power_lost();
  return report;
}

AdrenoGmuPowerCycle::RecoveryReport AdrenoA8xxGmu::recover(bool gmu_hung) {
  const AdrenoGmuPowerCycle::RecoveryReport report = cycle_.recover(gmu_hung, input_.llc);
  aperture_.power_lost();
  return report;
}

DcvsStatus AdrenoA8xxGmu::set_frequency(uint64_t hz) {
  if (!prepared_) [[unlikely]] return DcvsStatus::NotReady;
  return dcvs_.set_frequency(hz, !running());
}

}  // namespace hardware::adreno_a8xx
