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

// The DesignWare I2C/SMBus controller of Battlemage and Crescent Island and the add-in management controller (AMC) behind it
// (docs/Hardware/Intel/Xe2Xe3.md 15.9).
//
//   - The endpoint record at SOC_BASE + 0x164/0x168: cookie 0xDE, capabilities (bit 0: interrupt wired), three 16-bit client
//     addresses (index 1: the AMC).
//   - The controller's PCI-style config space, which the PCI layer does not know: D0 (and, after D3cold, memory and bus-master enable)
//     at probe and resume, D3hot at suspend; INTx and the bridge's interrupt enable (+0x200 bit 1).
//   - IntelXe2I2cRegisters: the controller's registers at SOC_BASE + 0xF7400 for the shared DesignWare master (Bus/I2c/DesignWareI2c),
//     with the two rules of 15.9: the controller is disabled around a write of its control, target-address or slave-address register
//     and enabled again after, and the SMBus alert interrupt is never masked.
//   - The interrupt (GFX_MSTR_IRQ bit 12): the SMBus interrupt status is read and written back to clear; an alert is handed to the AMC
//     handler, anything else re-enables INTx. Never in boot survivability (15.6).
//   - The AMC alert: the 15-byte "get alert reason" request, 20 ms, the 13-byte reply; reasons 1 to 5 wedge the device (recovery by a
//     rebind or a bus reset); INTx is re-enabled afterwards.
//
// Threading: handle_interrupt() runs in interrupt context and only reads, clears and records; process_alert() runs from a thread (it
// sleeps 20 ms). The read-modify-writes of the config command register that both may do only clear the INTx-disable bit, so two racing
// ones write the same value; probe, suspend, resume and the interrupt reset run while the interrupt is not installed.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/I2c/DesignWareI2c.hpp"
#include "Hardware/Bus/I2c/II2cMaster.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"

namespace hardware::intel_xe2 {

// --- the endpoint record

inline constexpr uint8_t kI2cEndpointCookie = 0xDE;
inline constexpr uint8_t kI2cCapInterrupt = 1u << 0;
inline constexpr uint32_t kI2cClients = 3;
inline constexpr uint32_t kI2cClientAmc = 1;

struct I2cEndpoint {
  uint8_t cookie = 0;
  uint8_t capabilities = 0;
  uint16_t address[kI2cClients] = {};

  bool present() const { return cookie == kI2cEndpointCookie; }
  bool interrupt_wired() const { return (capabilities & kI2cCapInterrupt) != 0; }
};
// Byte 0 cookie, byte 1 capabilities, then the three addresses as little-endian 16-bit values (bytes 2-3, 4-5, 6-7).
I2cEndpoint decode_i2c_endpoint(uint32_t prefix, uint32_t postfix);

// --- the PCI-style config space of the controller (standard PCI bits)

// (the command register bits kPciCommandMemory, kPciCommandMaster and kPciCommandIntxDisable are in IntelXe2Platform.hpp)
inline constexpr uint32_t kPciPmStateMask = 0x3, kPciPmD0 = 0, kPciPmD3hot = 3;

// --- the DesignWare registers 15.9 names beyond those of DesignWareI2c.hpp (offsets of the DesignWare databook)

namespace dw_smbus {
inline constexpr uint32_t kSar = 0x08;
inline constexpr uint32_t kSmbusIntrStat = 0xC8, kSmbusIntrMask = 0xCC, kClrSmbusIntr = 0xD4;
inline constexpr uint32_t kSmbusIntrAlert = 1u << 10;
inline constexpr uint32_t kEnableBit = 1u << 0;
}  // namespace dw_smbus

// The controller's registers (offsets from its register block) as the shared DesignWare master reads and writes them.
class IntelXe2I2cRegisters final : public II2cRegisters {
 public:
  static constexpr uint32_t kDisableTries = 100;
  static constexpr uint64_t kDisablePollUs = 25;

  IntelXe2I2cRegisters(IntelXe2Mmio& mmio, driver::ITimeSource& time) : mmio_(mmio), time_(time) {}

  uint32_t read32(uint32_t offset) override;
  void write32(uint32_t offset, uint32_t value) override;
  // Disables before CON/TAR/SAR writes that did not see the enable bit clear within the tries (the write goes ahead).
  uint32_t disable_timeouts() const { return __atomic_load_n(&disable_timeouts_, __ATOMIC_RELAXED); }

 private:
  void disable();
  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  uint32_t disable_timeouts_ = 0;
};

// --- the AMC alert

inline constexpr uint32_t kAmcRequestBytes = 15, kAmcResponseBytes = 13;
inline constexpr uint64_t kAmcResponseDelayUs = 20'000;
inline constexpr uint8_t kAmcCommand = 0x0F, kAmcGpuAddress = 0x8F, kAmcVersion = 1, kAmcDestination = 12, kAmcSource = 8,
                         kAmcFlags = 0xC8, kAmcMessageType = 0x7E, kAmcGetAlertReason = 1;
inline constexpr uint16_t kAmcVendor = 0x8086;   // sent big-endian

enum class AmcAlert : uint8_t { Unknown = 0, FirmwareDownload = 1, ThermalTrip = 2, OutOfBandRequest = 3, OutOfBandReset = 4, Catastrophic = 5 };
const char* amc_alert_name(AmcAlert alert);

// The request: the 7-byte header (command 0x0F, length 13, address 0x8F, version 1, destination 12, source 8, flags 0xC8), the 4-byte
// message (type 0x7E, vendor 0x8086 big-endian, command 1) and 4 reserved bytes of 0.
void amc_build_request(uint8_t (&out)[kAmcRequestBytes]);

enum class AmcStatus : uint8_t {
  Ok,              // the reply named a reason (alert); Unknown when the value is none of 1 to 5
  NoClient,        // the endpoint names no AMC address
  SendFailed,
  ReceiveFailed,
  Truncated,       // fewer than 13 bytes
  EmptyResponse,   // header length 0
  Mismatch,        // the reply's message is not the request's
  AmcError,        // the error byte is not 0
};
const char* amc_status_name(AmcStatus status);

struct AmcResult {
  AmcStatus status = AmcStatus::Ok;
  AmcAlert alert = AmcAlert::Unknown;
  uint8_t raw_reason = 0;
  uint8_t error = 0;
  bool wedged = false;   // one of the five reasons: the device was declared wedged
};
// Checks a reply: at least 13 bytes, a non-zero header length, the request's message bytes, error 0; then the reason byte.
AmcResult amc_parse_response(ConstByteView response);

// --- the controller

enum class I2cIrqResult : uint8_t {
  NotOurs,        // bit 12 clear, or no usable interrupt
  Spurious,       // the SMBus status read 0: nothing cleared, INTx re-enabled
  Cleared,        // a status other than an AMC alert: cleared, INTx re-enabled
  AlertPending,   // an alert for the AMC: cleared, process_alert() to run
};

class IntelXe2I2c {
 public:
  // `survivability` (may be null) says whether the device is in boot survivability (no interrupt then).
  IntelXe2I2c(IntelXe2Mmio& mmio, Xe2Platform platform, const IntelXe2Survivability* survivability)
      : mmio_(mmio), platform_has_i2c_(platform_properties(platform).i2c), survivability_(survivability) {}
  IntelXe2I2c(const IntelXe2I2c&) = delete;
  IntelXe2I2c& operator=(const IntelXe2I2c&) = delete;

  // Reads the endpoint record; when the cookie is right, powers the controller up as after D3cold (memory and bus master, D0). False:
  // no controller (platform without one, or a wrong cookie: Linux and the document then ignore it).
  [[nodiscard]] bool probe();
  bool present() const { return present_; }
  const I2cEndpoint& endpoint() const { return endpoint_; }
  // The interrupt is wired (capability bit 0) and the device is not in boot survivability.
  bool interrupt_usable() const;

  // Resume (and probe): memory and bus-master enable when coming back from D3cold, then D0.
  void resume(bool from_d3cold);
  // Suspend: D3hot.
  void suspend();

  // Interrupt reset (before the handler is installed, and at removal): INTx disabled, the bridge's interrupt enable cleared.
  void irq_reset();
  // After the handler is installed: the bridge's interrupt enable, then INTx enabled.
  void irq_postinstall();
  // Interrupt context: `master` is the GFX_MSTR_IRQ value of this interrupt.
  I2cIrqResult handle_interrupt(uint32_t master);
  bool alert_pending() const { return __atomic_load_n(&alert_pending_, __ATOMIC_ACQUIRE) != 0; }

  // Thread context: asks the AMC for the alert reason over `bus` (the DesignWare master on IntelXe2I2cRegisters), declares the device
  // wedged for reasons 1 to 5, then re-enables INTx. Returns NoClient without a bus transfer when the endpoint names no AMC; does
  // nothing (Ok, Unknown) when no alert is pending.
  AmcResult process_alert(II2cMaster& bus, driver::ITimeSource& time, IXe2WedgeSink& wedge);

 private:
  void config_update(uint64_t offset, uint32_t clear, uint32_t set);
  void reenable_intx() { config_update(reg_config_cmd(), kPciCommandIntxDisable, 0); }
  static uint64_t reg_config_cmd();

  IntelXe2Mmio& mmio_;
  const bool platform_has_i2c_;
  const IntelXe2Survivability* survivability_;
  I2cEndpoint endpoint_;
  bool present_ = false;
  uint8_t alert_pending_ = 0;
};

}  // namespace hardware::intel_xe2
