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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2I2c.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

static_assert(reg::kI2cBridgeOffset == reg::kSocBase + 0xD9000 && reg::kI2cConfigSpaceOffset == reg::kSocBase + 0xF6000 &&
              reg::kI2cMemSpaceOffset == reg::kSocBase + 0xF7400 && reg::kRegSgRemapAddrPrefix == reg::kSocBase + 0x164 &&
              reg::kI2cBridgePcicfgctl == reg::kI2cBridgeOffset + 0x200 && reg::kI2cConfigPmcsr == reg::kI2cConfigSpaceOffset + 0x84);

namespace {

constexpr uint32_t kPciCommandOffset = 0x04;   // the standard PCI command register (15.9: "command register at +0x04")
constexpr uint32_t kMessageOffset = 7;         // the 4-byte message follows the 7-byte header
constexpr uint32_t kMessageBytes = 4;

}  // namespace

// --- endpoint

I2cEndpoint decode_i2c_endpoint(uint32_t prefix, uint32_t postfix) {
  I2cEndpoint ep;
  ep.cookie = static_cast<uint8_t>(prefix);
  ep.capabilities = static_cast<uint8_t>(prefix >> 8);
  ep.address[0] = static_cast<uint16_t>(prefix >> 16);
  ep.address[1] = static_cast<uint16_t>(postfix);
  ep.address[2] = static_cast<uint16_t>(postfix >> 16);
  return ep;
}

// --- registers

uint32_t IntelXe2I2cRegisters::read32(uint32_t offset) { return mmio_.read32(reg::kI2cMemSpaceOffset + offset); }

void IntelXe2I2cRegisters::disable() {
  const uint64_t enable = reg::kI2cMemSpaceOffset + dw_i2c::kEnable;
  mmio_.write32(enable, mmio_.read32(enable) & ~dw_smbus::kEnableBit);
  for (uint32_t i = 0; i < kDisableTries; ++i) {
    if ((mmio_.read32(reg::kI2cMemSpaceOffset + dw_i2c::kEnableStatus) & dw_smbus::kEnableBit) == 0) return;
    time_.delay_us(kDisablePollUs);
  }
  // A controller that did not stop: counted, and the write goes ahead (15.9 gives no time-out; see the status file).
  __atomic_fetch_add(&disable_timeouts_, 1, __ATOMIC_RELAXED);
}

void IntelXe2I2cRegisters::write32(uint32_t offset, uint32_t value) {
  const uint64_t at = reg::kI2cMemSpaceOffset + offset;
  switch (offset) {
    case dw_i2c::kCon:
    case dw_i2c::kTar:
    case dw_smbus::kSar: {
      // 15.9: disabled before the write, enabled again after.
      disable();
      mmio_.write32(at, value);
      const uint64_t enable = reg::kI2cMemSpaceOffset + dw_i2c::kEnable;
      mmio_.write32(enable, mmio_.read32(enable) | dw_smbus::kEnableBit);
      return;
    }
    case dw_smbus::kSmbusIntrMask:
      // 15.9: the SMBus alert interrupt must never be masked (a mask bit set means enabled in the DesignWare mask registers).
      mmio_.write32(at, value | dw_smbus::kSmbusIntrAlert);
      return;
    default:
      mmio_.write32(at, value);
      return;
  }
}

// --- AMC

const char* amc_alert_name(AmcAlert alert) {
  switch (alert) {
    case AmcAlert::Unknown: return "unknown";
    case AmcAlert::FirmwareDownload: return "firmware download";
    case AmcAlert::ThermalTrip: return "thermal trip";
    case AmcAlert::OutOfBandRequest: return "out-of-band request";
    case AmcAlert::OutOfBandReset: return "out-of-band reset";
    case AmcAlert::Catastrophic: return "catastrophic error";
  }
  return "?";
}

const char* amc_status_name(AmcStatus status) {
  switch (status) {
    case AmcStatus::Ok: return "ok";
    case AmcStatus::NoClient: return "no AMC client";
    case AmcStatus::SendFailed: return "request not sent";
    case AmcStatus::ReceiveFailed: return "reply not received";
    case AmcStatus::Truncated: return "reply truncated";
    case AmcStatus::EmptyResponse: return "empty reply";
    case AmcStatus::Mismatch: return "reply does not match the request";
    case AmcStatus::AmcError: return "AMC error";
  }
  return "?";
}

void amc_build_request(uint8_t (&out)[kAmcRequestBytes]) {
  out[0] = kAmcCommand;
  out[1] = static_cast<uint8_t>(kAmcRequestBytes - 2);   // 13: what follows the command and length bytes
  out[2] = kAmcGpuAddress;
  out[3] = kAmcVersion;
  out[4] = kAmcDestination;
  out[5] = kAmcSource;
  out[6] = kAmcFlags;
  out[7] = kAmcMessageType;
  out[8] = static_cast<uint8_t>(kAmcVendor >> 8);
  out[9] = static_cast<uint8_t>(kAmcVendor);
  out[10] = kAmcGetAlertReason;
  for (uint32_t i = 11; i < kAmcRequestBytes; ++i) out[i] = 0;
}

AmcResult amc_parse_response(ConstByteView response) {
  AmcResult r;
  if (response.size() < kAmcResponseBytes) [[unlikely]] {
    r.status = AmcStatus::Truncated;
    return r;
  }
  if (response[1] == 0) [[unlikely]] {
    r.status = AmcStatus::EmptyResponse;
    return r;
  }
  uint8_t request[kAmcRequestBytes];
  amc_build_request(request);
  for (uint32_t i = 0; i < kMessageBytes; ++i) {
    if (response[kMessageOffset + i] != request[kMessageOffset + i]) [[unlikely]] {
      r.status = AmcStatus::Mismatch;
      return r;
    }
  }
  r.error = response[11];
  if (r.error != 0) [[unlikely]] {
    r.status = AmcStatus::AmcError;
    return r;
  }
  r.raw_reason = response[12];
  r.alert = (r.raw_reason >= 1 && r.raw_reason <= 5) ? static_cast<AmcAlert>(r.raw_reason) : AmcAlert::Unknown;
  return r;
}

// --- controller

uint64_t IntelXe2I2c::reg_config_cmd() { return reg::kI2cConfigSpaceOffset + kPciCommandOffset; }

void IntelXe2I2c::config_update(uint64_t offset, uint32_t clear, uint32_t set) {
  const uint32_t old = mmio_.read32(offset);
  const uint32_t value = (old & ~clear) | set;
  mmio_.write32(offset, value);
}

bool IntelXe2I2c::probe() {
  present_ = false;
  if (!platform_has_i2c_) return false;
  endpoint_ = decode_i2c_endpoint(mmio_.read32(reg::kRegSgRemapAddrPrefix), mmio_.read32(reg::kRegSgRemapAddrPostfix));
  if (!endpoint_.present()) return false;   // no controller (an all-ones device reads cookie 0xFF and lands here too)
  present_ = true;
  // The PCI layer does not know this function: bring it up as after D3cold.
  resume(true);
  return true;
}

bool IntelXe2I2c::interrupt_usable() const {
  const bool boot_mode = survivability_ != nullptr && survivability_->state() == SurvivabilityState::Boot;
  return present_ && endpoint_.interrupt_wired() && !boot_mode;
}

void IntelXe2I2c::resume(bool from_d3cold) {
  if (!present_) return;
  if (from_d3cold) config_update(reg_config_cmd(), 0, kPciCommandMemory | kPciCommandMaster);
  config_update(reg::kI2cConfigPmcsr, kPciPmStateMask, kPciPmD0);
}

void IntelXe2I2c::suspend() {
  if (!present_) return;
  config_update(reg::kI2cConfigPmcsr, kPciPmStateMask, kPciPmD3hot);
}

void IntelXe2I2c::irq_reset() {
  if (!interrupt_usable()) return;
  config_update(reg_config_cmd(), 0, kPciCommandIntxDisable);
  config_update(reg::kI2cBridgePcicfgctl, reg::kAcpiIntrEn, 0);
}

void IntelXe2I2c::irq_postinstall() {
  if (!interrupt_usable()) return;
  config_update(reg::kI2cBridgePcicfgctl, 0, reg::kAcpiIntrEn);
  config_update(reg_config_cmd(), kPciCommandIntxDisable, 0);
}

I2cIrqResult IntelXe2I2c::handle_interrupt(uint32_t master) {
  if ((master & reg::kI2cIrq) == 0 || !interrupt_usable()) return I2cIrqResult::NotOurs;
  const uint64_t base = reg::kI2cMemSpaceOffset;
  const uint32_t status = mmio_.read32(base + dw_smbus::kSmbusIntrStat);
  if (status == 0) {
    // 15.9: anything but an alert re-enables INTx, a status of 0 included.
    reenable_intx();
    return I2cIrqResult::Spurious;
  }
  mmio_.write32(base + dw_smbus::kClrSmbusIntr, status);
  if ((status & dw_smbus::kSmbusIntrAlert) != 0 && endpoint_.address[kI2cClientAmc] != 0) {
    __atomic_store_n(&alert_pending_, 1, __ATOMIC_RELEASE);
    return I2cIrqResult::AlertPending;
  }
  reenable_intx();
  return I2cIrqResult::Cleared;
}

AmcResult IntelXe2I2c::process_alert(II2cMaster& bus, driver::ITimeSource& time, IXe2WedgeSink& wedge) {
  AmcResult r;
  if (__atomic_exchange_n(&alert_pending_, 0, __ATOMIC_ACQ_REL) == 0) return r;
  const uint16_t address = endpoint_.address[kI2cClientAmc];
  if (address == 0) [[unlikely]] {
    r.status = AmcStatus::NoClient;
  } else {
    uint8_t request[kAmcRequestBytes];
    amc_build_request(request);
    if (!bus.transfer(address, ConstByteView(request, kAmcRequestBytes), ByteView())) [[unlikely]] {
      r.status = AmcStatus::SendFailed;
    } else {
      time.delay_us(kAmcResponseDelayUs);   // the AMC needs 20 ms to produce the reply
      uint8_t reply[kAmcResponseBytes] = {};
      if (!bus.transfer(address, ConstByteView(), ByteView(reply, kAmcResponseBytes))) [[unlikely]] {
        r.status = AmcStatus::ReceiveFailed;
      } else {
        r = amc_parse_response(ConstByteView(reply, kAmcResponseBytes));
      }
    }
  }
  if (r.status == AmcStatus::Ok && r.alert != AmcAlert::Unknown) {
    wedge.declare_wedged(WedgeRecovery::RebindOrBusReset);
    r.wedged = true;
  }
  reenable_intx();
  return r;
}

}  // namespace hardware::intel_xe2
