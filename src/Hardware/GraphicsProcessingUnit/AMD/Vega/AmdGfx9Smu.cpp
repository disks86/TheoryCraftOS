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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Smu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9FwDevice.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr bool raven_family(Chip chip) { return chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2; }
constexpr bool renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }

}  // namespace

amd_fw::Chip fw_chip(Chip chip) {
  switch (chip) {
    case Chip::kVega10: return amd_fw::Chip::Vega10;
    case Chip::kVega12: return amd_fw::Chip::Vega12;
    case Chip::kVega20: return amd_fw::Chip::Vega20;
    case Chip::kRaven: return amd_fw::Chip::Raven;
    case Chip::kPicasso: return amd_fw::Chip::Picasso;
    case Chip::kRaven2: return amd_fw::Chip::Raven2;
    case Chip::kRenoir: return amd_fw::Chip::Renoir;
    case Chip::kGreenSardine: return amd_fw::Chip::GreenSardine;
    case Chip::kArcturus: return amd_fw::Chip::Arcturus;
    case Chip::kAldebaran: break;   // chosen by its IP versions (MP1 13.0.2), not by name
  }
  return amd_fw::Chip::Other;
}

const char* apu_smu_status_name(ApuSmuStatus status) {
  switch (status) {
    case ApuSmuStatus::kOk: return "ok";
    case ApuSmuStatus::kNotApu: return "not an APU";
    case ApuSmuStatus::kNotSupported: return "not supported on this chip";
    case ApuSmuStatus::kNoMailbox: return "no SMU mailbox";
    case ApuSmuStatus::kSmuFailed: return "SMU failed";
    case ApuSmuStatus::kGfxoffNotLeft: return "GFXOFF not left";
    case ApuSmuStatus::kUnbalanced: return "GFXOFF allow without disallow";
  }
  return "unknown";
}

AmdGfx9ApuSmu::AmdGfx9ApuSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, AmdGfx9Gc& gc, const Identity& identity,
                             uint64_t polls)
    : device_(device), time_(time), gc_(gc), identity_(identity), polls_(polls), gfxoff_permitted_(gfxoff_permitted_on(identity)) {}

bool AmdGfx9ApuSmu::supported(Chip chip) { return raven_family(chip) || renoir_family(chip); }

bool AmdGfx9ApuSmu::gfxoff_permitted_on(const Identity& identity) {
  return gfxoff_used(identity.chip) && !gfxoff_board_quirk(identity);
}

ApuSmuStatus AmdGfx9ApuSmu::init() {
  const Chip chip = identity_.chip;
  if (!supported(chip)) [[unlikely]] return ApuSmuStatus::kNotApu;
  if (ready()) return ApuSmuStatus::kOk;
  amd_fw::SmuTraits traits;
  if (!amd_fw::smu_traits(fw_chip(chip), fw_version(chip_info(chip).ip.mp1), true, &traits)) [[unlikely]] return ApuSmuStatus::kNoMailbox;
  const bool powerplay = traits.family == amd_fw::SmuFamily::Powerplay10;
  const bool swsmu = traits.family == amd_fw::SmuFamily::Swsmu && traits.backend == amd_fw::swsmu::Backend::Renoir;
  // The family FirmwarePspSmu gives must be the one 7.4 / 15.5 name for the chip (SMU 10 on Raven, SMU 12 on Renoir).
  if ((raven_family(chip) && !powerplay) || (renoir_family(chip) && !swsmu)) [[unlikely]] return ApuSmuStatus::kNoMailbox;
  amd_fw::ResolvedMailbox mailbox;
  if (!amd_fw::resolve_mailbox(device_, traits.mailbox, &mailbox) || mailbox.argument_count == 0) [[unlikely]] {
    return ApuSmuStatus::kNoMailbox;
  }
  if (powerplay) {
    legacy_.emplace(device_.registers(), time_, mailbox, amd_fw::LegacyKind::Powerplay, polls_);
  } else {
    swsmu_.emplace(device_.registers(), time_, mailbox, amd_fw::swsmu::kBackends[static_cast<uint32_t>(traits.backend)], polls_);
  }
  return ApuSmuStatus::kOk;
}

ApuSmuStatus AmdGfx9ApuSmu::record(ApuSmuStatus status) {
  if (status != ApuSmuStatus::kOk) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    last_error_ = status;
    ++failures_;
  }
  return status;
}

ApuSmuStatus AmdGfx9ApuSmu::send(Request request, uint32_t* result, uint32_t argument) {
  if (!ready()) [[unlikely]] return supported(identity_.chip) ? ApuSmuStatus::kNoMailbox : ApuSmuStatus::kNotApu;
  amd_fw::SmuStatus status = amd_fw::SmuStatus::NotSupported;
  if (legacy_.has_value()) {
    uint16_t message = 0;
    switch (request) {
      case Request::kEnableGfxoff: message = kRvMsgEnableGfxOff; break;
      case Request::kDisableGfxoff: message = kRvMsgDisableGfxOff; break;
      case Request::kPowerUpSdma: message = kRvMsgPowerUpSdma; break;
      case Request::kPowerDownSdma: message = kRvMsgPowerDownSdma; break;
      case Request::kPowerGateMmhub: message = kRvMsgPowerGateMmHub; break;
      case Request::kGetSmuVersion: message = kRvMsgGetSmuVersion; break;
      case Request::kMode2Reset: message = kRvMsgDeviceDriverReset; break;
      case Request::kPowerUpVcn: message = kRvMsgPowerUpVcn; break;
      case Request::kPowerDownVcn: message = kRvMsgPowerDownVcn; break;
      case Request::kPowerUpJpeg:
      case Request::kPowerDownJpeg: return ApuSmuStatus::kNotSupported;   // JPEG 1.0 is part of VCN 1.0 (13.2)
    }
    // The powerplay mailbox always writes the argument register (6.7); the messages without one get 0. The answer of
    // GetSmuVersion is read back from the argument register.
    status = legacy_.get()->send(message, argument, true, result);
  } else {
    amd_fw::swsmu::Message message = amd_fw::swsmu::Message::TestMessage;
    switch (request) {
      case Request::kEnableGfxoff: message = amd_fw::swsmu::Message::AllowGfxOff; break;
      case Request::kDisableGfxoff: message = amd_fw::swsmu::Message::DisallowGfxOff; break;
      case Request::kPowerUpSdma: message = amd_fw::swsmu::Message::PowerUpSdma; break;
      case Request::kPowerDownSdma: message = amd_fw::swsmu::Message::PowerDownSdma; break;
      case Request::kPowerGateMmhub: return ApuSmuStatus::kNotSupported;   // 7.2 step 5.3 is the Raven family's only
      case Request::kGetSmuVersion: message = amd_fw::swsmu::Message::GetSmuVersion; break;
      case Request::kMode2Reset: message = amd_fw::swsmu::Message::GfxDeviceDriverReset; break;
      case Request::kPowerUpVcn: message = amd_fw::swsmu::Message::PowerUpVcn; break;
      case Request::kPowerDownVcn: message = amd_fw::swsmu::Message::PowerDownVcn; break;
      case Request::kPowerUpJpeg: message = amd_fw::swsmu::Message::PowerUpJpeg; break;
      case Request::kPowerDownJpeg: message = amd_fw::swsmu::Message::PowerDownJpeg; break;
    }
    status = swsmu_.get()->send(message, argument, result);
  }
  {
    kernel::ScopedMutex guard(mutex_);
    smu_status_ = status;
  }
  if (status != amd_fw::SmuStatus::Ok) [[unlikely]] return ApuSmuStatus::kSmuFailed;
  return ApuSmuStatus::kOk;
}

ApuSmuStatus AmdGfx9ApuSmu::power_gate_mmhub() {
  if (!supported(identity_.chip)) [[unlikely]] return record(ApuSmuStatus::kNotApu);
  if (!mmhub_power_gating(identity_.chip)) [[unlikely]] return record(ApuSmuStatus::kNotSupported);
  return record(send(Request::kPowerGateMmhub));
}

ApuSmuStatus AmdGfx9ApuSmu::read_smu_version(uint32_t* raw) {
  uint32_t value = 0;
  const ApuSmuStatus status = record(send(Request::kGetSmuVersion, &value));
  if (status == ApuSmuStatus::kOk) *raw = value;
  return status;
}

ApuSmuStatus AmdGfx9ApuSmu::sdma_power(bool up) {
  return record(send(up ? Request::kPowerUpSdma : Request::kPowerDownSdma));
}

ApuSmuStatus AmdGfx9ApuSmu::vcn_power(bool up) {
  return record(send(up ? Request::kPowerUpVcn : Request::kPowerDownVcn));
}

ApuSmuStatus AmdGfx9ApuSmu::jpeg_power(bool up) {
  return record(send(up ? Request::kPowerUpJpeg : Request::kPowerDownJpeg));
}

ApuSmuStatus AmdGfx9ApuSmu::mode2_reset() {
  return record(send(Request::kMode2Reset, nullptr, kSmuResetMode2));
}

void AmdGfx9ApuSmu::set_gfxoff_permitted(bool permitted) {
  kernel::ScopedMutex guard(gfxoff_mutex_);
  gfxoff_permitted_ = permitted && gfxoff_permitted_on(identity_);
}

bool AmdGfx9ApuSmu::gfxoff_allowed() {
  kernel::ScopedMutex guard(gfxoff_mutex_);
  return gfxoff_allowed_;
}

uint32_t AmdGfx9ApuSmu::gfxoff_disallow_count() {
  kernel::ScopedMutex guard(gfxoff_mutex_);
  return disallow_count_;
}

void AmdGfx9ApuSmu::disallow_gfxoff() {
  ApuSmuStatus result = ApuSmuStatus::kOk;
  {
    kernel::ScopedMutex guard(gfxoff_mutex_);
    if (disallow_count_ == UINT32_MAX) [[unlikely]] {
      result = ApuSmuStatus::kUnbalanced;
    } else if (disallow_count_++ == 0 && gfxoff_allowed_) {
      // 15.5: the message, then the status poll, under the GFXOFF lock so that every disallow returns with GFXOFF left. The count is
      // raised in any case, so that the caller's allow still pairs with this call.
      result = send(Request::kDisableGfxoff);
      if (result == ApuSmuStatus::kOk && gc_.wait_gfxoff_exit() != GcStatus::kOk) [[unlikely]] result = ApuSmuStatus::kGfxoffNotLeft;
      // The SMU took the request: GFXOFF is no longer allowed (even if the poll timed out). A refused message leaves it allowed.
      if (result != ApuSmuStatus::kSmuFailed) gfxoff_allowed_ = false;
    }
  }
  (void)record(result);
}

void AmdGfx9ApuSmu::allow_gfxoff() {
  ApuSmuStatus result = ApuSmuStatus::kOk;
  {
    kernel::ScopedMutex guard(gfxoff_mutex_);
    if (disallow_count_ == 0) [[unlikely]] {
      result = ApuSmuStatus::kUnbalanced;
    } else if (--disallow_count_ == 0 && gfxoff_permitted_ && !gfxoff_allowed_) {
      result = send(Request::kEnableGfxoff);
      if (result == ApuSmuStatus::kOk) gfxoff_allowed_ = true;
    }
  }
  (void)record(result);
}

ApuSmuStatus AmdGfx9ApuSmu::last_error() {
  kernel::ScopedMutex guard(mutex_);
  return last_error_;
}

amd_fw::SmuStatus AmdGfx9ApuSmu::smu_status() {
  kernel::ScopedMutex guard(mutex_);
  return smu_status_;
}

uint32_t AmdGfx9ApuSmu::failures() {
  kernel::ScopedMutex guard(mutex_);
  return failures_;
}

AmdGfx9DgpuSmu::AmdGfx9DgpuSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, Chip chip, uint64_t polls)
    : device_(device), time_(time), chip_(chip), polls_(polls) {}

ApuSmuStatus AmdGfx9DgpuSmu::init() {
  if (!supported(chip_)) [[unlikely]] return ApuSmuStatus::kNotSupported;
  if (ready()) return ApuSmuStatus::kOk;
  amd_fw::SmuTraits traits;
  if (!amd_fw::smu_traits(fw_chip(chip_), fw_version(chip_info(chip_).ip.mp1), false, &traits)) [[unlikely]] {
    return ApuSmuStatus::kNoMailbox;
  }
  const bool powerplay = traits.family == amd_fw::SmuFamily::Powerplay11;
  const bool swsmu = traits.family == amd_fw::SmuFamily::Swsmu && traits.backend == amd_fw::swsmu::Backend::Arcturus;
  // The family must be the one named above for the chip (vega20_smumgr on Vega 20, arcturus_ppt on Arcturus).
  if ((chip_ == Chip::kVega20 && !powerplay) || (chip_ == Chip::kArcturus && !swsmu)) [[unlikely]] return ApuSmuStatus::kNoMailbox;
  amd_fw::ResolvedMailbox mailbox;
  if (!amd_fw::resolve_mailbox(device_, traits.mailbox, &mailbox) || mailbox.argument_count == 0) [[unlikely]] {
    return ApuSmuStatus::kNoMailbox;
  }
  if (powerplay) {
    legacy_.emplace(device_.registers(), time_, mailbox, amd_fw::LegacyKind::Powerplay, polls_ != 0 ? polls_ : amd_fw::kPowerplayPolls);
  } else {
    swsmu_.emplace(device_.registers(), time_, mailbox, amd_fw::swsmu::kBackends[static_cast<uint32_t>(traits.backend)],
                   polls_ != 0 ? polls_ : amd_fw::kSwsmuPolls);
  }
  return ApuSmuStatus::kOk;
}

ApuSmuStatus AmdGfx9DgpuSmu::prepare_mp1_for_unload() {
  if (!supported(chip_)) [[unlikely]] return ApuSmuStatus::kNotSupported;
  if (!ready()) [[unlikely]] return ApuSmuStatus::kNoMailbox;
  // vega20_set_mp1_state / the swsmu set_mp1_state: the message without an argument (the powerplay mailbox writes 0 there, 6.7).
  smu_status_ = legacy_.has_value() ? legacy_.get()->send(kVega20MsgPrepareMp1ForUnload)
                                    : swsmu_.get()->send(amd_fw::swsmu::Message::PrepareMp1ForUnload);
  if (smu_status_ != amd_fw::SmuStatus::Ok) [[unlikely]] return ApuSmuStatus::kSmuFailed;
  return ApuSmuStatus::kOk;
}

}  // namespace hardware::amd_gfx9
