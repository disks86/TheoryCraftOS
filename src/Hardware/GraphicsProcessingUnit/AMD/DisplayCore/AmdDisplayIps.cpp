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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayIps.hpp"

namespace hardware::amd_display {

namespace {

using St = AmdDisplayIpsStatus;
using P = AmdDisplayIpsPolicy;

constexpr uint8_t kNotifyIdlePayload = 60;   // dmub_rb_cmd_idle_opt_dcn_notify_idle: 64 bytes
constexpr uint8_t kDcPowerStatePayload = 4;  // dmub_rb_cmd_idle_opt_set_dc_power_state: 8 bytes

void put_le32(ByteView out, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[offset + i] = uint8_t(value >> (8 * i));
}

// The one place a shared-state word becomes a pointer: bind() checked that the view is 4-byte aligned and the word lies inside it, and
// the memory is the DMUB buffer that lives as long as the DMUB the class is bound to. Both sides change the words while the other may
// read them, so every access is an atomic 32-bit load or store (the CPU mapping of that memory is uncached or write-combined).
uint32_t* shared_word(ByteView view, uint64_t offset) { return reinterpret_cast<uint32_t*>(view.subview(offset, 4).data()); }
uint32_t load_word(const uint32_t* word) { return __atomic_load_n(word, __ATOMIC_ACQUIRE); }
void store_word(uint32_t* word, uint32_t value) { __atomic_store_n(word, value, __ATOMIC_RELEASE); }

}  // namespace

AmdDisplayIpsPolicy amd_display_ips_default_policy(AmdDisplayVersion version) {
  switch (version) {
    case AmdDisplayVersion::Dcn35: case AmdDisplayVersion::Dcn351: case AmdDisplayVersion::Dcn36:
      return P::RcgInActiveIps2InOff;
    default:
      return P::Disabled;
  }
}

uint32_t amd_display_ips_driver_signals(const AmdDisplayIpsConfig& config, bool stream_active) {
  constexpr uint32_t kFull = kIpsAllowPg | kIpsAllowIps1 | kIpsAllowIps2 | kIpsAllowZ10 | kIpsAllowIps1Z8;
  uint32_t signals = kIpsAllowIdle;
  switch (config.policy) {
    case P::Disabled: return 0;
    case P::Enabled: case P::DynamicDisabled: signals |= kFull; break;
    case P::Ips1Disabled: signals |= kIpsAllowIps1; break;
    case P::Ips2Disabled: signals |= kIpsAllowPg | kIpsAllowIps1; break;
    case P::Ips2Z10Disabled: signals |= kIpsAllowPg | kIpsAllowIps1 | kIpsAllowIps2; break;
    case P::RcgInActiveIps2InOff: signals |= stream_active ? kIpsAllowIps1 : kFull; break;
    case P::Z8RetentionDisabled: signals |= kIpsAllowPg | kIpsAllowIps1 | kIpsAllowIps2 | kIpsAllowZ10; break;
  }
  switch (config.rcg) {
    case AmdDisplayIpsRcg::None: break;
    case AmdDisplayIpsRcg::Both: signals |= kIpsAllowIps0Rcg | kIpsAllowIps1Rcg; break;
    case AmdDisplayIpsRcg::Ips1Only: signals |= kIpsAllowIps1Rcg; break;
    case AmdDisplayIpsRcg::Ips0Only: signals |= kIpsAllowIps0Rcg; break;
  }
  if (config.in_vpb) signals |= kIpsAllowDynamicIps1 | (config.in_vpb_z8 ? kIpsAllowDynamicIps1Z8 : 0);
  return signals;
}

void amd_display_build_notify_idle(bool driver_idle, bool skip_otg_disable, ByteView command64) {
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdIdleOpt, kIdleOptNotifyIdle, kNotifyIdlePayload));
  command64[4] = driver_idle ? 1 : 0;
  command64[5] = skip_otg_disable ? 1 : 0;
}

void amd_display_build_dc_power_state(uint8_t power_state, ByteView command64) {
  command64.fill(0);
  put_le32(command64, 0, dmub_command_header(kDmubCmdIdleOpt, kIdleOptSetDcPowerState, kDcPowerStatePayload));
  command64[4] = power_state;
}

AmdDisplayIpsStatus AmdDisplayIps::bind(ByteView shared_state) {
  fw_signals_ = driver_signals_ = nullptr;
  const ByteView view = shared_state.size() != 0 ? shared_state : dmub_.shared_state();
  if ((reinterpret_cast<uintptr_t>(view.data()) & 3) != 0) [[unlikely]] return St::BadArgument;
  for (uint64_t at = 0; view.size() >= kSharedStateBlockBytes && at <= view.size() - kSharedStateBlockBytes; at += kSharedStateBlockBytes) {
    const uint16_t id = uint16_t(view[at] | view[at + 1] << 8);
    if (id == kSharedStateIpsFw && !fw_signals_) fw_signals_ = shared_word(view, at + kSharedStateHeaderBytes);
    if (id == kSharedStateIpsDriver && !driver_signals_) driver_signals_ = shared_word(view, at + kSharedStateHeaderBytes);
  }
  if (!fw_signals_ || !driver_signals_) [[unlikely]] {
    fw_signals_ = driver_signals_ = nullptr;
    return St::NotSupported;
  }
  return St::Ok;
}

uint32_t AmdDisplayIps::firmware_signals() const { return fw_signals_ ? load_word(fw_signals_) : 0; }
uint32_t AmdDisplayIps::driver_signals() const { return driver_signals_ ? load_word(driver_signals_) : 0; }
bool AmdDisplayIps::detection_required() const { return (firmware_signals() & kIpsFwDetectionRequired) != 0; }

AmdDisplayIpsStatus AmdDisplayIps::dmub_result(DmubStatus status) {
  dmub_status_ = status;
  return status == DmubStatus::Ok ? St::Ok : St::DmubFailed;
}

bool AmdDisplayIps::wait_clear(uint32_t fw_bit) {
  return driver::IRegisterSpace::poll(time_, kCommitTimeoutUs, kCommitPollUs, [&] { return (load_word(fw_signals_) & fw_bit) == 0; });
}

AmdDisplayIpsStatus AmdDisplayIps::allow_idle(bool stream_active) {
  if (config_.policy == P::Disabled || !driver_signals_) [[unlikely]] return St::NotSupported;
  // 1: the ring drained.
  if (dmub_result(dmub_.wait_idle(kRingDrainUs)) != St::Ok) [[unlikely]] return St::DmubFailed;
  // 2: the signals.
  store_word(driver_signals_, amd_display_ips_driver_signals(config_, stream_active));
  // 3: DCN_NOTIFY_IDLE, not waited for.
  uint8_t command[kDmubCommandBytes];
  amd_display_build_notify_idle(true, config_.skip_otg_disable, ByteView(command, kDmubCommandBytes));
  if (dmub_result(dmub_.post(ConstByteView(command, kDmubCommandBytes))) != St::Ok) [[unlikely]] return St::DmubFailed;
  idle_ = true;
  return St::Ok;
}

AmdDisplayIpsStatus AmdDisplayIps::exit_idle() {
  if (config_.policy == P::Disabled) return St::Ok;   // the firmware never enters IPS (ips_disable boot option)
  if (!driver_signals_) [[unlikely]] return St::NotSupported;
  // 1: the signals cleared; remember what was allowed.
  const uint32_t previous = load_word(driver_signals_);
  store_word(driver_signals_, 0);
  idle_ = false;
  const bool unknown = previous == 0;
  // 2: the IPS2 exit through the SMU (without IPS v2).
  if (!config_.ips_v2 && ((previous & kIpsAllowIps2) || unknown)) {
    time_.delay_us(kIps2EvaluationUs);
    if (smu_.send(config_.ips2_exit_message, 0) != ClockStatus::Ok) [[unlikely]] return St::SmuFailed;
    if (load_word(fw_signals_) & kIpsFwIps2Commit) {
      time_.delay_us(kIps2EntryUs);
      if (smu_.send(config_.ips2_exit_message, 0) != ClockStatus::Ok) [[unlikely]] return St::SmuFailed;
      if (!wait_clear(kIpsFwIps2Commit)) [[unlikely]] return St::Timeout;
      if (dmub_result(dmub_.wait_powered(kPowerUpTimeoutUs)) != St::Ok) [[unlikely]] return St::DmubFailed;
      if (dmub_result(dmub_.resync_inbox()) != St::Ok) [[unlikely]] return St::DmubFailed;
    }
  }
  // 3: DCN_NOTIFY_IDLE {driver idle 0}, waited for.
  uint8_t command[kDmubCommandBytes];
  amd_display_build_notify_idle(false, config_.skip_otg_disable, ByteView(command, kDmubCommandBytes));
  if (dmub_result(dmub_.execute(ConstByteView(command, kDmubCommandBytes))) != St::Ok) [[unlikely]] return St::DmubFailed;
  // 4: the IPS1 exit.
  if (((previous & kIpsAllowIps1) || unknown) && !wait_clear(kIpsFwIps1Commit)) [[unlikely]] return St::Timeout;
  // 5: the DMUB powered.
  if (dmub_result(dmub_.wait_powered(kPowerUpTimeoutUs)) != St::Ok) [[unlikely]] return St::DmubFailed;
  return St::Ok;
}

AmdDisplayIpsStatus AmdDisplayIps::set_power_state(bool d3) {
  uint8_t command[kDmubCommandBytes];
  amd_display_build_dc_power_state(d3 ? kDcPowerStateD3 : kDcPowerStateD0, ByteView(command, kDmubCommandBytes));
  return dmub_result(dmub_.execute(ConstByteView(command, kDmubCommandBytes)));
}

}  // namespace hardware::amd_display
