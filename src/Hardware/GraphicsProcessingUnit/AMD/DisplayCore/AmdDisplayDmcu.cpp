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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmcu.hpp"

namespace hardware::amd_display {

namespace {
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

constexpr uint64_t kReadyIntervalUs = 100;     // 8.3: every 100 us, up to 800 times
constexpr uint64_t kReadyTimeoutUs = 100 * 800;
constexpr uint64_t kIramPowerIntervalUs = 2;   // 2 us x 10
constexpr uint64_t kIramPowerTimeoutUs = 2 * 10;

// The bits of one value at [shift, shift + bits) if it fits; `ok` goes false otherwise.
uint32_t pack(uint32_t value, uint32_t shift, uint32_t bits, bool* ok) {
  const uint32_t limit = bits >= 32 ? ~0u : (1u << bits) - 1;
  *ok = *ok & (value <= limit);
  return (value & limit) << shift;
}
}  // namespace

bool amd_dmcu_psr_config_words(const AmdDmcuPsrConfig& c, uint32_t* reg1, uint32_t* reg2, uint32_t* reg3) {
  bool ok = true;
  const uint32_t r1 = pack(c.hysteresis_frames, 0, 8, &ok) | pack(c.hysteresis_lines, 8, 7, &ok) | uint32_t(c.rfb_update_auto_enable) << 15 |
                      pack(c.phy_number, 16, 3, &ok) | pack(c.dcp_select, 19, 3, &ok) | pack(c.phy_type, 22, 1, &ok) |
                      uint32_t(c.frame_capture_indication) << 23 | pack(c.aux_channel, 24, 3, &ok) | pack(c.aux_repeat, 27, 4, &ok) |
                      uint32_t(c.allow_smu_optimisations) << 31;
  const uint32_t r2 = pack(c.dig_front_end, 0, 3, &ok) | pack(c.dig_back_end, 3, 3, &ok) | uint32_t(c.skip_wait_for_pll_lock) << 6 |
                      pack(c.frame_delay, 16, 8, &ok) | pack(c.smu_phy_id, 24, 4, &ok) | pack(c.controllers, 28, 4, &ok);
  const uint32_t r3 = pack(c.psr_level, 0, 16, &ok) | pack(c.link_rate, 16, 4, &ok);
  if (!ok) [[unlikely]] return false;
  *reg1 = r1;
  *reg2 = r2;
  *reg3 = r3;
  return true;
}

AmdDisplayStatus AmdDisplayDmcu::check_supported() const {
  if (amd_display_microcontroller(identity_) != AmdDisplayMicrocontroller::Dmcu) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DcDmcuScratch) || !registers_.has(R::MasterCommCntlReg) || !registers_.has(R::MasterCommCmdReg) ||
      !registers_.has(R::MasterCommDataReg, 1) || !registers_.has(R::MasterCommDataReg, 3) || !registers_.has(R::DmcuRamAccessCtrl) ||
      !registers_.has(R::DmcuIramRdData) || !registers_.has(R::DmcuIramWrData)) [[unlikely]]
    return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDmcu::state(AmdDmcuState* out) {
  const S supported = check_supported();
  if (supported != S::Ok) [[unlikely]] return supported;
  uint32_t value = 0;
  if (!registers_.read(R::DcDmcuScratch, 0, &value)) [[unlikely]] return S::MissingRegister;
  *out = value <= 2 ? AmdDmcuState(value) : AmdDmcuState::Unknown;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDmcu::wait_ready() {
  return amd_poll(registers_, Fd::MasterCommCntlReg_MasterCommInterrupt, 0, 0, time_, kReadyTimeoutUs, kReadyIntervalUs);
}

AmdDisplayStatus AmdDisplayDmcu::send(AmdDmcuCommand command, uint8_t byte1, uint8_t byte2, ArrayView<const uint32_t> data, bool wait) {
  if (data.size() > 3) [[unlikely]] return S::BadArgument;
  const S supported = check_supported();
  if (supported != S::Ok) [[unlikely]] return supported;
  S status = wait_ready();
  if (status != S::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < data.size(); ++i) {   // (index: the register instance is i + 1)
    if (!registers_.write(R::MasterCommDataReg, i + 1, data[i])) [[unlikely]] return S::MissingRegister;
  }
  status = amd_update(registers_, R::MasterCommCmdReg, 0,
                      {{Fd::MasterCommCmdReg_MasterCommCmdRegByte0, uint32_t(command)},
                       {Fd::MasterCommCmdReg_MasterCommCmdRegByte1, byte1},
                       {Fd::MasterCommCmdReg_MasterCommCmdRegByte2, byte2}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::MasterCommCntlReg_MasterCommInterrupt, 0, 1);
  if (status != S::Ok || !wait) return status;
  return wait_ready();
}

AmdDisplayStatus AmdDisplayDmcu::init(uint32_t usb_c_uniphy_mask, bool fractional_pwm, AmdDmcuVersions* versions) {
  if (usb_c_uniphy_mask > 0x3F) [[unlikely]] return S::BadArgument;   // UNIPHY A..F
  running_ = false;
  AmdDmcuState current = AmdDmcuState::Unknown;
  S status = state(&current);
  if (status != S::Ok) [[unlikely]] return status;
  if (current == AmdDmcuState::LoadedNotInitialised) {
    const uint32_t data[3] = {0xFFFF, kAmdDmcuAbmGainStepSize, usb_c_uniphy_mask};
    status = send(AmdDmcuCommand::InitDmcu, 0, 0, ArrayView<const uint32_t>(data), true);
    if (status != S::Ok) [[unlikely]] return status;
    if ((status = state(&current)) != S::Ok) [[unlikely]] return status;
  }
  if (current != AmdDmcuState::Running) [[unlikely]] return S::Failed;   // not loaded, or the init did not bring it up
  running_ = true;
  if ((status = read_versions(&versions_)) != S::Ok) [[unlikely]] return status;
  if (versions != nullptr) *versions = versions_;
  return set_fractional_pwm(fractional_pwm);
}

AmdDisplayStatus AmdDisplayDmcu::require_running() const {
  const S supported = check_supported();
  if (supported != S::Ok) [[unlikely]] return supported;
  return running_ ? S::Ok : S::Failed;   // init() did not bring the firmware to state 2
}

AmdDisplayStatus AmdDisplayDmcu::iram_access(bool on, bool write) {
  const uint32_t enable = on ? 1 : 0;
  S status = write ? amd_update(registers_, R::DmcuRamAccessCtrl, 0,
                                {{Fd::DmcuRamAccessCtrl_IramHostAccessEn, enable}, {Fd::DmcuRamAccessCtrl_IramWrAddrAutoInc, enable}})
                   : amd_update(registers_, R::DmcuRamAccessCtrl, 0,
                                {{Fd::DmcuRamAccessCtrl_IramHostAccessEn, enable}, {Fd::DmcuRamAccessCtrl_IramRdAddrAutoInc, enable}});
  if (status != S::Ok || !on) return status;
  // The IRAM power state: DMU_MEM_PWR_CNTL on DCN, DCI_MEM_PWR_STATUS on DCE.
  const Fd power = dcn() ? Fd::DmuMemPwrCntl_DmcuIramMemPwrState : Fd::DciMemPwrStatus_DmcuIramMemPwrState;
  status = amd_poll(registers_, power, 0, 0, time_, kIramPowerTimeoutUs, kIramPowerIntervalUs);
  if (status != S::Ok) [[unlikely]] {
    (void)iram_access(false, write);   // hand the IRAM back to the DMCU either way
  }
  return status;
}

AmdDisplayStatus AmdDisplayDmcu::write_iram(uint32_t offset, ConstByteView bytes) {
  if (offset > kAmdDmcuIramBytes || bytes.size() > kAmdDmcuIramBytes - offset || bytes.size() == 0) [[unlikely]] return S::BadArgument;
  S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = iram_access(true, true)) != S::Ok) [[unlikely]] return status;
  status = registers_.write(R::DmcuIramWrCtrl, 0, offset) ? S::Ok : S::MissingRegister;
  for (const uint8_t byte : bytes) {
    if (status != S::Ok) [[unlikely]] break;
    status = registers_.write(R::DmcuIramWrData, 0, byte) ? S::Ok : S::MissingRegister;
  }
  const S closed = iram_access(false, true);
  if (status != S::Ok) [[unlikely]] return status;
  if (closed != S::Ok) [[unlikely]] return closed;
  return send(AmdDmcuCommand::InitIram, 0, 0, {}, true);
}

AmdDisplayStatus AmdDisplayDmcu::read_iram(uint32_t offset, ByteView out) {
  if (offset > kAmdDmcuIramBytes || out.size() > kAmdDmcuIramBytes - offset || out.size() == 0) [[unlikely]] return S::BadArgument;
  S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = iram_access(true, false)) != S::Ok) [[unlikely]] return status;
  status = registers_.write(R::DmcuIramRdCtrl, 0, offset) ? S::Ok : S::MissingRegister;
  for (uint8_t& byte : out) {
    if (status != S::Ok) [[unlikely]] break;
    uint32_t value = 0;
    status = registers_.read_field(Fd::DmcuIramRdData_IramRdData, 0, &value) ? S::Ok : S::MissingRegister;
    byte = uint8_t(value);
  }
  const S closed = iram_access(false, false);
  if (status != S::Ok) [[unlikely]] return status;
  return closed;
}

AmdDisplayStatus AmdDisplayDmcu::read_versions(AmdDmcuVersions* out) {
  uint8_t block[5] = {};
  const S status = read_iram(kAmdDmcuIramVersionBlock, ByteView(block));
  if (status != S::Ok) [[unlikely]] return status;
  out->interface_version = block[0];
  out->abm_version = block[1];
  out->psr_version = block[2];
  out->build = uint16_t(uint32_t(block[3]) << 8 | block[4]);   // high byte first
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDmcu::psr_state(uint8_t* out) {
  return read_iram(kAmdDmcuIramPsrState, ByteView(out, 1));
}

AmdDisplayStatus AmdDisplayDmcu::psr_set(const AmdDmcuPsrConfig& config) {
  uint32_t data[3] = {};
  if (!amd_dmcu_psr_config_words(config, &data[0], &data[1], &data[2])) [[unlikely]] return S::BadArgument;
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  return send(AmdDmcuCommand::PsrSet, 0, 0, ArrayView<const uint32_t>(data), true);
}

AmdDisplayStatus AmdDisplayDmcu::psr_enable(bool enable, bool wait) {
  S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  status = send(enable ? AmdDmcuCommand::PsrEnable : AmdDmcuCommand::PsrExit, 0, 0, {}, false);
  if (status != S::Ok || !wait) return status;
  // DCN 1.0/2.0: 500 us x 1000 (leaving PSR powers the panel path up, 1-2 frames); DCE: 10 us x 100.
  const uint64_t interval = dcn() ? 500 : 10;
  const uint32_t tries = dcn() ? 1000 : 100;
  for (uint32_t i = 0; i < tries; ++i) {
    uint8_t psr = 0;
    if ((status = psr_state(&psr)) != S::Ok) [[unlikely]] return status;
    if ((psr != 0) == enable) return S::Ok;
    time_.delay_us(interval);
  }
  return S::Timeout;
}

AmdDisplayStatus AmdDisplayDmcu::psr_set_wait_loop(uint32_t wait_loop) {
  if (wait_loop > 0xFFFF) [[unlikely]] return S::BadArgument;   // MASTER_COMM_DATA_REG1 [15:0]
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {wait_loop};
  return send(AmdDmcuCommand::PsrSetWaitLoop, 0, 0, ArrayView<const uint32_t>(data), false);
}

AmdDisplayStatus AmdDisplayDmcu::abm_set_level(uint8_t level) {
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  return send(AmdDmcuCommand::AbmLevelSet, 0, level, {}, true);
}

AmdDisplayStatus AmdDisplayDmcu::abm_set_pipe(uint32_t otg_instance) {
  if (otg_instance >= kAmdDmcuAbmDisableImmediately - 1) [[unlikely]] return S::BadArgument;
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {0xFFFF};   // ramping boundary
  return send(AmdDmcuCommand::AbmPipeSet, uint8_t(otg_instance + 1), 0, ArrayView<const uint32_t>(data), true);
}

AmdDisplayStatus AmdDisplayDmcu::abm_disable_immediately() {
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {0xFFFF};
  return send(AmdDmcuCommand::AbmPipeSet, kAmdDmcuAbmDisableImmediately, 0, ArrayView<const uint32_t>(data), true);
}

AmdDisplayStatus AmdDisplayDmcu::backlight_set(uint32_t frame_ramp) {
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {frame_ramp};
  return send(AmdDmcuCommand::BacklightSet, 0, 0, ArrayView<const uint32_t>(data), true);
}

AmdDisplayStatus AmdDisplayDmcu::set_fractional_pwm(bool enable) {
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {enable ? 1u : 0u};
  return send(AmdDmcuCommand::SetFractionalPwm, 0, 0, ArrayView<const uint32_t>(data), true);
}

AmdDisplayStatus AmdDisplayDmcu::phy_sync_lock(bool lock) {
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  return send(lock ? AmdDmcuCommand::SyncPhyLock : AmdDmcuCommand::SyncPhyUnlock, 0, 0, {}, true);
}

AmdDisplayStatus AmdDisplayDmcu::crc_window_notify(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t otg_output,
                                                   uint32_t phy_output) {
  // Each coordinate and each end is a 16-bit half.
  if (x > 0xFFFF || y > 0xFFFF || width > 0xFFFF - x || height > 0xFFFF - y || otg_output > 0xFFFF || phy_output > 0xFFFF) [[unlikely]]
    return S::BadArgument;
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[3] = {x << 16 | y, (x + width) << 16 | (y + height), otg_output << 16 | phy_output};
  return send(AmdDmcuCommand::CrcWindowNotify, 0, 0, ArrayView<const uint32_t>(data), false);
}

AmdDisplayStatus AmdDisplayDmcu::crc_stop_update(uint32_t otg_output, uint32_t phy_output) {
  if (otg_output > 0xFFFF || phy_output > 0xFFFF) [[unlikely]] return S::BadArgument;
  const S status = require_running();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t data[1] = {otg_output << 16 | phy_output};
  return send(AmdDmcuCommand::CrcStopUpdate, 0, 0, ArrayView<const uint32_t>(data), false);
}

}  // namespace hardware::amd_display
