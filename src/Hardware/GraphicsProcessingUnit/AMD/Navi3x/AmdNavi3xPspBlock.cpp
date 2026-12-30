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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspBlock.hpp"

namespace hardware::amd_navi3x {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint64_t page_round(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
}  // namespace

const char* psp_block_status_name(PspBlockStatus status) {
  switch (status) {
    case PspBlockStatus::kOk: return "ok";
    case PspBlockStatus::kNoFirmware: return "firmware not loaded";
    case PspBlockStatus::kPlan: return "image plan";
    case PspBlockStatus::kPsp: return "PSP";
    case PspBlockStatus::kNoMemory: return "firmware buffer";
    case PspBlockStatus::kNotReady: return "out of order";
  }
  return "unknown";
}

bool AmdNavi3xPspBlock::fail(PspBlockStatus status) {
  status_ = status;
  return false;
}

amd_fw::PspStatus AmdNavi3xPspBlock::train_memory() {
  // Never asked: psp_load_options() leaves memory_training off (the training data reservation is not in Navi3x.md; status file).
  return amd_fw::PspStatus::NotSupported;
}

bool AmdNavi3xPspBlock::prepare_mp1_for_unload() {
  // Asked only on MP0 11.0.2 / 11.0.4 in a reset with RAS (FirmwarePspSmu.md 7.2 step 10); GC 11 parts have MP0 13 or 14.
  return false;
}

bool AmdNavi3xPspBlock::ta_started(amd_fw::TaImage ta, uint32_t, const amd_fw::GpuBuffer&) {
  // No TA of step 14 is requested (see the header): a TA that starts anyway has no initialisation here and is unloaded by the loader.
  (void)ta;
  return false;
}

bool AmdNavi3xPspBlock::sw_init() {
  status_ = PspBlockStatus::kOk;
  if (!config_.chip || !images_.gc) [[unlikely]] return fail(PspBlockStatus::kNoFirmware);
  plan_error_ = plan_psp_images(*images_.gc, *config_.chip, &plan_);
  if (plan_error_ != PspPlanError::kNone) [[unlikely]] return fail(PspBlockStatus::kPlan);
  // The SMU image follows the GC plan, page aligned (8.6.1: every image 4 KiB aligned). The APUs have none.
  const ConstByteView smu = images_.smu;
  smu_offset_ = plan_.buffer_bytes;
  buffer_bytes_ = plan_.buffer_bytes;
  if (!smu.empty()) {
    if (smu.size() > UINT32_MAX - kPage || uint64_t{plan_.buffer_bytes} > UINT32_MAX - page_round(smu.size())) [[unlikely]] {
      return fail(PspBlockStatus::kPlan);
    }
    buffer_bytes_ = plan_.buffer_bytes + page_round(smu.size());
  }
  amd_fw::AmdFwPsp& psp = psp_.emplace(device_, time_);
  psp_status_ = psp.init(fw_version(config_.mp0), config_.sriov);
  if (psp_status_ != amd_fw::PspStatus::Ok) [[unlikely]] {
    psp_.reset();   // gives back whatever init() allocated
    return fail(PspBlockStatus::kPsp);
  }
  loader_.emplace(device_, psp, static_cast<amd_fw::IPspLoadHooks&>(*this));
  return true;
}

bool AmdNavi3xPspBlock::allocate_buffer() {
  if (!psp_.has_value()) [[unlikely]] return fail(PspBlockStatus::kNotReady);
  if (buffer_.valid()) return true;
  if (buffer_bytes_ == 0) [[unlikely]] return fail(PspBlockStatus::kPlan);
  if (!device_.allocate(buffer_bytes_, kPage, amd_fw::Placement::Gtt, &buffer_)) [[unlikely]] return fail(PspBlockStatus::kNoMemory);
  return true;
}

void AmdNavi3xPspBlock::release_buffer() { device_.release(buffer_); }

bool AmdNavi3xPspBlock::fill() {
  if (!buffer_.valid() || buffer_.cpu.size() < buffer_bytes_) [[unlikely]] return fail(PspBlockStatus::kNotReady);
  plan_error_ = fill_psp_buffer(plan_, buffer_.cpu.first(plan_.buffer_bytes), buffer_.gpu_address,
                                ArrayView<amd_fw::PspUcode>(ucodes_, kMaxPspImages));
  if (plan_error_ != PspPlanError::kNone) [[unlikely]] return fail(PspBlockStatus::kPlan);
  ucode_count_ = plan_.count;
  const ConstByteView smu = images_.smu;
  if (!smu.empty()) {
    ByteView place = buffer_.cpu.subview(smu_offset_, buffer_bytes_ - smu_offset_);
    place.first(smu.size()).copy_from(smu);
    place.subview(smu.size(), place.size() - smu.size()).fill(0);
    if (buffer_.gpu_address > UINT64_MAX - smu_offset_) [[unlikely]] return fail(PspBlockStatus::kPlan);
    ucodes_[ucode_count_++] = amd_fw::PspUcode{UcodeId::Smc, buffer_.gpu_address + smu_offset_, static_cast<uint32_t>(smu.size())};
  }
  // The PSP reads the buffer through the HDP: the copies must have landed.
  device_.hdp_flush();
  return true;
}

bool AmdNavi3xPspBlock::load(bool resume) {
  if (!loader_.has_value()) [[unlikely]] return fail(PspBlockStatus::kNotReady);
  if (!fill()) [[unlikely]] return false;
  PspLoadContext context;
  context.resume = resume;
  context.display_hardware = config_.display_hardware;
  context.has_imu = images_.gc->has_imu;
  amd_fw::PspLoadOptions options = psp_load_options(*config_.chip, context);
  options.tas = 0;   // see the header: no TA of step 14 yet
  amd_fw::PspLoadInputs inputs;
  inputs.sos = images_.sos;
  inputs.ta = images_.ta;
  inputs.asd = images_.asd;
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(ucodes_, ucode_count_);
  report_ = amd_fw::PspLoadReport{};
  psp_status_ = loader_->load(fw_version(config_.mp0), config_.sriov, inputs, options, &report_);
  if (psp_status_ != amd_fw::PspStatus::Ok) [[unlikely]] return fail(PspBlockStatus::kPsp);
  loaded_ = true;
  status_ = PspBlockStatus::kOk;
  return true;
}

bool AmdNavi3xPspBlock::hw_init() { return load(false); }

bool AmdNavi3xPspBlock::resume() { return load(true); }

bool AmdNavi3xPspBlock::suspend() {
  if (!loaded_) return true;
  loaded_ = false;
  psp_status_ = loader_->suspend();
  if (psp_status_ != amd_fw::PspStatus::Ok) [[unlikely]] return fail(PspBlockStatus::kPsp);
  return true;
}

void AmdNavi3xPspBlock::hw_fini() {
  if (!loaded_) return;
  loaded_ = false;
  // The suspend sequence takes the TAs, the TMR and the ring down; a PSP that does not answer any more is left as it is (the GPU is being
  // given up, and the next init starts from the bootloader).
  psp_status_ = loader_->suspend();
}

void AmdNavi3xPspBlock::sw_fini() {
  loaded_ = false;
  loader_.reset();   // gives back the TMR and the TA buffers
  release_buffer();
  psp_.reset();      // gives back the private, ring, fence and command buffers
  ucode_count_ = 0;
  buffer_bytes_ = 0;
}

}  // namespace hardware::amd_navi3x
