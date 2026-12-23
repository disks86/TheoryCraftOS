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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {

const char* secure_status_name(SecureStatus status) {
  static constexpr const char* kNames[] = {"ok", "not ready", "not supported", "too large", "no image", "failed"};
  const auto index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

GpuInitBeginReport begin_gpu_init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, AdrenoGmuOob* oob,
                                  driver::ITimeSource& time) {
  using namespace reg::gpu;
  GpuInitBeginReport report;
  // 1. Keep GX up while the host sets it up.
  if (power != PowerControl::Wrapper) {
    if (!oob) [[unlikely]] {
      report.oob = OobStatus::NotAvailable;
      return report;
    }
    report.oob = oob->set(OobRequest::Gpu);
    if (report.oob != OobStatus::Ok) [[unlikely]] return report;
  }
  // 2. A halt left by a reset in which GX did not collapse; each write is read back so it lands before the next.
  const bool holi = chip.chip == Chip::A619 && power == PowerControl::Wrapper;
  if (holi) {
    map.gpu_write(kGbifHalt, 0);
    (void)map.gpu_read(kGbifHalt);
    map.gpu_write(kRbbmGpr0Cntl, 0);
    (void)map.gpu_read(kRbbmGpr0Cntl);
  } else if (has_gbif(chip)) {
    map.gpu_write(kGbifHalt, 0);
    (void)map.gpu_read(kGbifHalt);
    map.gpu_write(map.set().rbbm_gbif_halt, 0);
    (void)map.gpu_read(map.set().rbbm_gbif_halt);
  }
  // 3. No trusted memory range (secure rendering is not offered).
  map.gpu_write(kRbbmSecvidTsbCntl, 0);
  if (holi) {
    report.sptprac_enabled = true;
    report.sptprac_failed = !sptprac_enable(map, time);
  }
  map.gpu_write64(kRbbmSecvidTsbTrustedBase, 0);
  map.gpu_write(kRbbmSecvidTsbTrustedSize, 0);
  return report;
}

void setup_busy_counter(AdrenoGmuRegisterMap& map, const ChipInfo& chip) {
  const AdrenoGmuRegisterSet& set = map.set();
  map.gmu_write(reg::gmu::kGpuGmuAoGpuCxBusyMask, kCxBusyMask);
  (void)map.gmu_update(set.power_counter_select_0, 0xff, kBusyCountable);
  if (generation(chip) != Generation::A6xx) (void)map.gmu_update(set.power_counter_select_1, 0xff, kIfpcCountable);
  map.gmu_write(set.power_counter_enable, 1);
}

// ------------------------------------------------------------------------------------------------------------------------------ SQE

bool AdrenoGmuSqe::upload(IAdrenoGmuGpuMemory& memory, ConstByteView bytes, GpuBuffer* out) {
  GpuBuffer buffer;
  if (!memory.allocate_read_only(bytes.size(), &buffer)) [[unlikely]] return false;
  if (buffer.host.size() < bytes.size() || !buffer.host.first(bytes.size()).copy_from(bytes)) [[unlikely]] {
    memory.release(buffer);
    return false;
  }
  *out = buffer;
  return true;
}

AdrenoGmuSqe::Status AdrenoGmuSqe::load(IAdrenoGmuGpuMemory& memory, const ChipInfo& chip, ConstByteView sqe, ConstByteView aqe) {
  release(memory);
  SqeImage image;
  if (parse_sqe(sqe, &image) != SqeStatus::Ok) [[unlikely]] return Status::BadImage;
  if (check_sqe_version(chip, image) != SqeStatus::Ok) [[unlikely]] return Status::TooOld;
  SqeImage aqe_image;
  const bool with_aqe = !aqe.empty() && generation(chip) == Generation::A8xx;
  if (with_aqe && parse_sqe(aqe, &aqe_image) != SqeStatus::Ok) [[unlikely]] return Status::BadImage;
  if (!upload(memory, image.upload, &sqe_)) [[unlikely]] return Status::NoMemory;
  if (with_aqe && !upload(memory, aqe_image.upload, &aqe_)) [[unlikely]] {
    memory.release(sqe_);
    sqe_ = GpuBuffer{};
    return Status::NoMemory;
  }
  chip_ = &chip;
  image_ = image;
  // Only the A630 image needs the check; every other accepted image supports CP_WHERE_AM_I.
  where_am_i_ = StringView(chip.sqe_firmware).equals("a630_sqe.fw") ? sqe_supports_where_am_i(image) : true;
  loaded_ = true;
  return Status::Ok;
}

AdrenoGmuSqe::Status AdrenoGmuSqe::start(AdrenoGmuRegisterMap& map, uint32_t rings) {
  if (!loaded_) [[unlikely]] return Status::NotLoaded;
  const AdrenoGmuRegisterSet& set = map.set();
  map.gpu_write64(set.cp_sqe_instr_base, sqe_.gpu_address);
  if (aqe_in_use(rings) && set.cp_aqe_instr_base_0 != 0) map.gpu_write64(set.cp_aqe_instr_base_0, aqe_.gpu_address);
  map.gpu_write(set.cp_sqe_cntl, kSqeStart);
  return Status::Ok;
}

void AdrenoGmuSqe::release(IAdrenoGmuGpuMemory& memory) {
  if (sqe_.gpu_address) memory.release(sqe_);
  if (aqe_.gpu_address) memory.release(aqe_);
  sqe_ = GpuBuffer{};
  aqe_ = GpuBuffer{};
  loaded_ = false;
}

// ------------------------------------------------------------------------------------------------------------------------------ zap

AdrenoGmuZap::Result AdrenoGmuZap::prepare(IAdrenoGmuSecureWorld* secure, const ChipInfo& chip, const ZapNode& node) {
  if (state_ == State::Loaded || state_ == State::None) return Result::Ready;
  if (state_ == State::Failed) [[unlikely]] return Result::Fatal;
  // 1. No child, or no secure world to run it: no zap shader.
  if (!node.has_child || !secure || !secure->present()) {
    state_ = State::None;
    return Result::Ready;
  }
  // 2. The PAS service must be up.
  last_ = secure->pas_ready();
  if (last_ == SecureStatus::NotReady) return Result::Defer;
  if (last_ == SecureStatus::NotSupported) {
    state_ = State::None;
    return Result::Ready;
  }
  if (last_ != SecureStatus::Ok) [[unlikely]] {
    state_ = State::Failed;
    return Result::Fatal;
  }
  // 3. Without a reserved region there is nowhere to load it: the "no zap" path at once.
  if (!node.has_memory_region) {
    state_ = State::None;
    return Result::Ready;
  }
  // 4. The image name: the child's own (requested directly), else the catalog's through the loader. No name is an error.
  const bool direct = !node.firmware_name.empty();
  const StringView name = direct ? node.firmware_name : StringView(chip.zap_firmware ? chip.zap_firmware : "");
  if (name.empty()) [[unlikely]] {
    last_ = SecureStatus::NoImage;
    state_ = State::Failed;
    return Result::Fatal;
  }
  // 5-6. Load and start PAS 13. "Not supported" means the platform has no zap shader.
  last_ = secure->load_and_start(kGpuPasId, name, direct);
  switch (last_) {
    case SecureStatus::Ok: state_ = State::Loaded; return Result::Ready;
    case SecureStatus::NotSupported: state_ = State::None; return Result::Ready;
    case SecureStatus::NotReady: return Result::Defer;
    default: state_ = State::Failed; return Result::Fatal;
  }
}

AdrenoGmuZap::Action AdrenoGmuZap::secure_mode(AdrenoGmuRegisterMap& map, IAdrenoGmuSecureWorld* secure) {
  // Every chip of this unit is of the 6XX_GEN1 family or later: ask for the context-bank-0 aperture where the secure world is there.
  if (secure && secure->present() && secure->set_gpu_aperture(0) != SecureStatus::Ok) ++aperture_failures_;
  switch (state_) {
    case State::Loaded: return Action::EmitSecureMode;
    case State::None: map.gpu_write(reg::gpu::kRbbmSecvidTrustCntl, 0); return Action::Done;
    default: return Action::Abort;
  }
}

void build_cp_set_secure_mode(CpPayload* out) {
  *out = CpPayload{};
  out->word[0] = 0;
  out->count = 1;
}

// ------------------------------------------------------------------------------------------------------------------------------ step 10

GpuInitEndReport end_gpu_init(PowerControl power, AdrenoGmuOob& oob, const GpuInitEndInput& input) {
  GpuInitEndReport report;
  if (power == PowerControl::Wrapper) return report;
  report.gpu = oob.clear(OobRequest::Gpu);
  if (power == PowerControl::LegacyGmu && input.boot_slumber_held) report.boot_slumber = oob.clear(OobRequest::BootSlumber);
  if (input.system_profiling && oob.perf_counter_holders() == 0) report.perf_counter = oob.acquire_perf_counter();
  return report;
}

}  // namespace hardware::adreno_gmu
