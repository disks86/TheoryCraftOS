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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"

#include <initializer_list>

namespace hardware::amd_fw {

using swsmu::Backend;
using swsmu::Message;

namespace {

bool mp1_11_new_baco(IpVersion mp1) {
  return mp1.major == 11 && mp1.minor == 0 && (mp1.revision == 7 || mp1.revision == 11 || mp1.revision == 12 || mp1.revision == 13);
}

bool one_of(IpVersion v, std::initializer_list<IpVersion> list) {
  for (const IpVersion& x : list) {
    if (v == x) return true;
  }
  return false;
}

}  // namespace

BacoEntryPlan baco_entry_plan(IpVersion mp1, bool bamaco, bool ras) {
  BacoEntryPlan plan;
  if (mp1.major == 11) {
    plan.poll_exit = true;
    if (mp1_11_new_baco(mp1)) {
      plan.supported = true;
      plan.argument = bamaco ? 2 : 0;
      return plan;
    }
    if (bamaco) return plan;   // no BAMACO before Sienna Cichlid
    plan.supported = true;
    plan.set_thm_bit31 = !ras;
    plan.argument = ras ? 1 : 0;
    return plan;
  }
  if (mp1.major >= 13) {
    // MP1 13 as the document states; MP1 14 and 15 use the same sequence (status file: taken from the reference driver).
    plan.supported = true;
    plan.argument = bamaco ? 2 : 0;
  }
  return plan;
}

SuspendPlan suspend_plan(const SuspendInputs& in) {
  SuspendPlan plan;
  const IpVersion mp1 = in.mp1;
  bool keep = one_of(mp1, {ip(13, 0, 0), ip(13, 0, 7), ip(13, 0, 10), ip(14, 0, 2), ip(14, 0, 3)});
  keep |= (in.backend == Backend::Navi10 || in.backend == Backend::SiennaCichlid) && in.uploading_custom_pptable;
  keep |= in.reason == SuspendReason::RuntimeBaco && one_of(mp1, {ip(11, 0, 0), ip(11, 0, 5), ip(11, 0, 7), ip(11, 0, 9), ip(13, 0, 7)});
  keep |= in.gc.major >= 11 && in.apu && (in.reason == SuspendReason::Reset || in.reason == SuspendReason::S0ix);
  keep |= in.backend == Backend::Vangogh && in.reason == SuspendReason::S0ix;
  if (keep) {
    plan.features = SuspendFeatures::Keep;
    return plan;
  }
  plan.features = in.baco_in_use ? SuspendFeatures::KeepBacoOnly : in.scpm ? SuspendFeatures::None : SuspendFeatures::DisableAll;
  plan.notify_rlc = in.backend == Backend::Vangogh;
  plan.stop_rlc = in.gc.packed() >= ip(9, 4, 2).packed() && !(in.apu && in.apu_has_imu) && !in.sriov_vf;
  return plan;
}

AmdFwSmuPower::AmdFwSmuPower(IAmdFwDevice& device, driver::ITimeSource& time, AmdFwSmuControl& control, const thm::ThmLayout* thm,
                             const ResolvedMailbox* debug, uint32_t bios_scratch0_dword)
    : device_(device), time_(time), control_(control), thm_(thm), debug_(debug), bios_scratch0_(bios_scratch0_dword) {}

bool AmdFwSmuPower::baco_cntl(uint64_t* offset) {
  uint32_t reg = thm::kNone;
  if (control_.backend() == Backend::Arcturus) {
    reg = kThmBacoCntlArcturus;
  } else if (thm_) {
    reg = thm_->thm_baco_cntl;
  }
  if (reg == thm::kNone) [[unlikely]] return false;
  return register_offset(device_, RegisterName{Ip::Thm, 0, reg}, offset);
}

bool AmdFwSmuPower::clear_bios_scratch() {
  driver::IRegisterSpace& r = device_.registers();
  const uint64_t first = (uint64_t{bios_scratch0_} + 6) * 4;
  if (first > r.length() || r.length() - first < 8) [[unlikely]] return false;
  r.write32(first, 0);       // BIOS_SCRATCH_6
  r.write32(first + 4, 0);   // BIOS_SCRATCH_7
  return true;
}

SmuStatus AmdFwSmuPower::enter_baco(bool bamaco, bool ras) {
  const BacoEntryPlan plan = baco_entry_plan(control_.mp1(), bamaco, ras);
  if (!plan.supported) [[unlikely]] return SmuStatus::NotSupported;
  if (plan.set_thm_bit31) {
    uint64_t at = 0;
    if (!baco_cntl(&at)) [[unlikely]] return SmuStatus::NotSupported;
    driver::IRegisterSpace& r = device_.registers();
    r.write32(at, r.read32(at) | kThmBacoCntlEntry);
  }
  const SmuStatus status = control_.mailbox().send(Message::EnterBaco, plan.argument);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  poll_exit_ = plan.poll_exit;
  time_.delay_us(kBacoEnterDelayUs);
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuPower::exit_baco() {
  const SmuStatus status = control_.mailbox().send(Message::ExitBaco, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  if (!clear_bios_scratch()) [[unlikely]] return SmuStatus::InvalidArgument;
  if (control_.mp1().major != 11) return SmuStatus::Ok;
  uint64_t at = 0;
  if (!baco_cntl(&at)) [[unlikely]] return SmuStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  for (uint32_t i = 0; i < kBacoExitPolls; ++i) {
    if (!(r.read32(at) & kThmBacoCntlExitInProgress)) return SmuStatus::Ok;
    time_.delay_us(kBacoExitPollUs);
  }
  if (!(r.read32(at) & kThmBacoCntlExitInProgress)) return SmuStatus::Ok;
  return SmuStatus::Timeout;
}

SmuStatus AmdFwSmuPower::arm_d3(BacoSequence sequence) {
  return control_.mailbox().send(Message::ArmD3, static_cast<uint32_t>(sequence));
}

SmuStatus AmdFwSmuPower::arm_d3_exit() {
  time_.delay_us(kBacoEnterDelayUs);
  return arm_d3(BacoSequence::Ulps);
}

SmuStatus AmdFwSmuPower::baco_reset(bool ras) {
  const SmuStatus status = enter_baco(false, ras);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  return exit_baco();
}

bool AmdFwSmuPower::mode1_by_debug_mailbox(IpVersion mp1) {
  return mp1 == ip(13, 0, 0) || mp1 == ip(13, 0, 10) || mp1 == ip(14, 0, 2) || mp1 == ip(14, 0, 3);
}

SmuStatus AmdFwSmuPower::mode1_reset(bool ras_fatal) {
  const IpVersion mp1 = control_.mp1();
  if (mode1_by_debug_mailbox(mp1)) {
    if (!debug_) [[unlikely]] return SmuStatus::NotSupported;
    const uint32_t version = control_.smu_version();
    const bool ras_bit = ras_fatal && ((mp1 == ip(13, 0, 0) && version >= 0x004E4D00) || (mp1 == ip(13, 0, 10) && version >= 0x00501C00));
    send_debug_message(device_.registers(), *debug_, kDebugMessageMode1Reset, ras_bit ? kDebugMode1RasFatal : 0);
    // MMIO is off-limits while the reset runs.
    time_.delay_us(mp1.major == 14 ? kMode1WaitSmu14Us : kMode1WaitUs);
    control_.mailbox().firmware_reloaded();
    return SmuStatus::Ok;
  }
  if (mp1.major != 11 && mp1.major != 13) [[unlikely]] return SmuStatus::NotSupported;
  const SmuStatus status = control_.mailbox().send(Message::Mode1Reset, 0);
  if (status != SmuStatus::Ok) [[unlikely]] return status;
  time_.delay_us(kMode1WaitUs);
  control_.mailbox().firmware_reloaded();
  return SmuStatus::Ok;
}

SmuStatus AmdFwSmuPower::mode2_reset(bool* restore_pci_config) {
  *restore_pci_config = false;
  const uint32_t argument = kMode2Argument;
  const Backend backend = control_.backend();
  if (backend == Backend::Smu13_0_6 || backend == Backend::Smu13_0_12) {
    SwsmuMailbox::Options options;
    options.async = true;
    const SmuStatus status = control_.mailbox().send(Message::GfxDeviceDriverReset, ArrayView<const uint32_t>(&argument, 1), options);
    if (status != SmuStatus::Ok) [[unlikely]] return status;
    time_.delay_us(kMode2AsyncWaitUs);
    *restore_pci_config = true;
    return SmuStatus::Ok;
  }
  return control_.mailbox().send(Message::GfxDeviceDriverReset, argument);
}

SmuStatus AmdFwSmuPower::reset_recovery() { return control_.mailbox().send(Message::GfxDriverResetRecovery, 0); }

SmuStatus AmdFwSmuPower::prepare_mp1(Mp1Notice notice) {
  const Message message = notice == Mp1Notice::Unload ? Message::PrepareMp1ForUnload
                          : notice == Mp1Notice::Shutdown ? Message::PrepareMp1ForShutdown
                                                          : Message::PrepareMp1ForReset;
  return control_.mailbox().send(message, 0);
}

SmuStatus AmdFwSmuPower::suspend(const SuspendPlan& plan) {
  switch (plan.features) {
    case SuspendFeatures::Keep: case SuspendFeatures::None: return SmuStatus::Ok;
    case SuspendFeatures::KeepBacoOnly: return control_.disable_all_features_but(swsmu::Feature::Baco);
    case SuspendFeatures::DisableAll: return control_.disable_all_features();
  }
  return SmuStatus::InvalidArgument;
}

}  // namespace hardware::amd_fw
