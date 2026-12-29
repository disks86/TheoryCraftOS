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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"

namespace hardware::amd_navi3x {

using amd_fw::SmuStatus;

namespace {

// The mode-1 steps of amd_core::mode1_reset, with the message going to the SMU first and to the PSP when the SMU cannot.
class Mode1Platform final : public amd_core::IMode1Platform {
 public:
  Mode1Platform(IResetHost& host, amd_fw::AmdFwSmuPower* smu, amd_fw::AmdFwPsp* psp, bool ras_fatal, ResetReport& report)
      : host_(host), smu_(smu), psp_(psp), ras_fatal_(ras_fatal), report_(report) {}
  void set_engine_hung_flag(bool hung) override { host_.set_engine_hung_flag(hung); }
  bool save_pci_config() override { return host_.save_pci_config(); }
  bool restore_pci_config() override { return host_.restore_pci_config(); }
  void set_bus_master(bool enabled) override { host_.set_bus_master(enabled); }
  bool wait_psp_bootloader() override { return host_.wait_psp_bootloader(); }
  bool send_mode1() override {
    if (smu_ != nullptr) {
      report_.smu = smu_->mode1_reset(ras_fatal_);
      if (report_.smu == SmuStatus::Ok) return true;
      // Only a chip whose SMU has no mode-1 path falls back; an SMU that refused or hung reports the failure.
      if (report_.smu != SmuStatus::NotSupported) [[unlikely]] return false;
    }
    if (psp_ == nullptr) [[unlikely]] {
      report_.psp = PspResetResult::kNotSupported;
      return false;
    }
    report_.through_psp = true;
    report_.psp = psp_mode1_reset(*psp_);
    return report_.psp == PspResetResult::kOk;
  }

 private:
  IResetHost& host_;
  amd_fw::AmdFwSmuPower* smu_;
  amd_fw::AmdFwPsp* psp_;
  bool ras_fatal_;
  ResetReport& report_;
};

ResetStatus from_smu(SmuStatus status) {
  if (status == SmuStatus::Ok) return ResetStatus::kOk;
  return status == SmuStatus::NotSupported ? ResetStatus::kNotSupported : ResetStatus::kSmuFailed;
}

bool is_mode2_apu(IpVersion mp1) { return default_reset_method(mp1, false) == ResetMethod::kMode2; }

}  // namespace

amd_core::ResetMethod core_reset_method(ResetMethod method) {
  switch (method) {
    case ResetMethod::kMode1: return amd_core::ResetMethod::kMode1;
    case ResetMethod::kMode2: return amd_core::ResetMethod::kMode2;
    case ResetMethod::kBaco: return amd_core::ResetMethod::kBaco;
  }
  return amd_core::ResetMethod::kMode1;
}

ResetMethod choose_reset_method(IpVersion mp1, bool baco_supported, Optional<amd_core::ResetMethod> forced) {
  if (forced.has_value()) {
    switch (*forced) {
      case amd_core::ResetMethod::kMode1: return ResetMethod::kMode1;
      case amd_core::ResetMethod::kMode2:
        if (is_mode2_apu(mp1)) return ResetMethod::kMode2;
        break;
      case amd_core::ResetMethod::kBaco:
        if (baco_supported) return ResetMethod::kBaco;
        break;
      default: break;
    }
  }
  return default_reset_method(mp1, baco_supported);
}

const char* reset_status_name(ResetStatus status) {
  switch (status) {
    case ResetStatus::kOk: return "ok";
    case ResetStatus::kNotSupported: return "not supported";
    case ResetStatus::kSmuFailed: return "SMU failed";
    case ResetStatus::kPspFailed: return "PSP failed";
    case ResetStatus::kPciFailed: return "PCI configuration space";
    case ResetStatus::kTimeout: return "timeout";
  }
  return "?";
}

ResetStatus AmdNavi3xReset::prepare(ResetReport* report) {
  ResetReport local;
  ResetReport& r = report ? *report : local;
  r = ResetReport();
  if (smu_ == nullptr) [[unlikely]] return ResetStatus::kNotSupported;
  kernel::ScopedMutex guard(mutex_);
  r.smu = smu_->prepare_mp1(amd_fw::Mp1Notice::Reset);
  return from_smu(r.smu);
}

ResetStatus AmdNavi3xReset::mode1(bool ras_fatal, ResetReport* report) {
  ResetReport local;
  ResetReport& r = report ? *report : local;
  r = ResetReport();
  kernel::ScopedMutex guard(mutex_);
  return mode1_locked(ras_fatal, r);
}

ResetStatus AmdNavi3xReset::mode1_locked(bool ras_fatal, ResetReport& r) {
  Mode1Platform platform(host_, smu_, psp_, ras_fatal, r);
  r.mode1 = amd_core::mode1_reset(mmio_, platform, memsize_word_, usec_timeout_);
  switch (r.mode1) {
    case amd_core::Mode1Status::kOk: return ResetStatus::kOk;
    case amd_core::Mode1Status::kSaveFailed: case amd_core::Mode1Status::kRestoreFailed: return ResetStatus::kPciFailed;
    case amd_core::Mode1Status::kBootloaderTimeout: case amd_core::Mode1Status::kMemsizeTimeout: return ResetStatus::kTimeout;
    case amd_core::Mode1Status::kResetFailed: break;
  }
  if (r.through_psp) return r.psp == PspResetResult::kNotSupported ? ResetStatus::kNotSupported : ResetStatus::kPspFailed;
  if (r.psp == PspResetResult::kNotSupported) return ResetStatus::kNotSupported;   // the SMU had no path and there is no PSP
  return from_smu(r.smu);
}

ResetStatus AmdNavi3xReset::mode2(ResetReport* report) {
  ResetReport local;
  ResetReport& r = report ? *report : local;
  r = ResetReport();
  if (smu_ == nullptr) [[unlikely]] return ResetStatus::kNotSupported;
  kernel::ScopedMutex guard(mutex_);
  bool restore = false;
  r.smu = smu_->mode2_reset(&restore);
  if (r.smu != SmuStatus::Ok) [[unlikely]] return from_smu(r.smu);
  if (restore) {
    r.restored_pci = true;
    if (!host_.restore_pci_config()) [[unlikely]] return ResetStatus::kPciFailed;
  }
  // GfxDriverResetRecovery waits for the PMFW where the back end has the message; one without it has nothing to wait for.
  r.smu = smu_->reset_recovery();
  if (r.smu == SmuStatus::NotSupported) return ResetStatus::kOk;
  return from_smu(r.smu);
}

ResetStatus AmdNavi3xReset::baco(bool ras, ResetReport* report) {
  ResetReport local;
  ResetReport& r = report ? *report : local;
  r = ResetReport();
  if (smu_ == nullptr) [[unlikely]] return ResetStatus::kNotSupported;
  kernel::ScopedMutex guard(mutex_);
  r.smu = smu_->baco_reset(ras);
  return from_smu(r.smu);
}

ResetStatus AmdNavi3xReset::reset(amd_core::ResetMethod method, bool ras, ResetReport* report) {
  switch (method) {
    case amd_core::ResetMethod::kMode1: return mode1(ras, report);
    case amd_core::ResetMethod::kMode2: return mode2(report);
    case amd_core::ResetMethod::kBaco: return baco(ras, report);
    default: break;
  }
  if (report) *report = ResetReport();
  return ResetStatus::kNotSupported;
}

}  // namespace hardware::amd_navi3x
