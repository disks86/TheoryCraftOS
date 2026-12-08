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

// The Steam Deck's platform device (ACPI _HID "VLV0100", both the LCD "Jupiter" and the OLED "Galileo"): Valve's firmware puts the fan, the
// battery's temperature, the USB-C power delivery controller, the charge limit, the charge rate and the power LED behind AML methods of this
// one device, and notifies it (0x80) when the USB-C port's state changes. The methods run in the AML interpreter, so the firmware's own way
// of reaching the embedded controller stays its business. The names are those Linux's steamdeck driver calls:
//
//   FANR  fan speed (rpm)                     FSSR  the fan's target speed (rpm)       FANS(rpm)  set the target (0 .. 7300)
//   FANC  1 while the fan works (else fault)  BATT  battery temperature (degrees C)    PDVL / PDAM  USB-C PD voltage (mV) / current (mA)
//   FCBL / SFBL(%)  battery charge limit      GCHR / CHGR(%)  charge rate              CHBV(%)  power LED brightness
//   GLDM / SLDM(n)  LED brightness multiplier PDCS  USB-C status (bit 0 attached, bit 3 data role host)
//   PDFW  PD controller firmware version      BOID  board id                           SCBP(on)  controller board power
//
// A method the firmware does not have (older BIOSes lack the LED multiplier and the charge rate) reads as an empty Optional and a write to it
// fails; nothing is ever made up. Not thread-safe by itself beyond the interpreter's own lock: SystemHardwareMonitor serializes the monitor
// readers.
#pragma once
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Acpi/AmlInterpreter.hpp"
#include "Hardware/HardwareMonitor/IHardwareMonitor.hpp"
#include "Utility/Optional.hpp"

namespace hardware {

struct SteamDeckUsbC {
  bool attached = false;   // something is plugged into the USB-C port
  bool host = false;       // the Deck is the data host (DFP): a dock or a device on it; false: it is the device (UFP) or nothing is attached
};

class SteamDeckAcpi final : public IHardwareMonitor, public IAcpiNotifyListener {
 public:
  static constexpr const char* kHardwareId = "VLV0100";
  static constexpr uint32_t kMaxFanRpm = 7300;     // (what the firmware accepts as a target)
  static constexpr uint32_t kNotifyStatus = 0x80;  // the USB-C port changed

  SteamDeckAcpi(acpi::AmlInterpreter& vm, acpi::Node* device) : vm_(vm), device_(device) {}
  // The VLV0100 device of the namespace, or null.
  static acpi::Node* find_device(acpi::AmlInterpreter& vm);

  // IHardware. initialize() fails when the device has none of the methods above (not Valve's firmware after all).
  const char* name() const override { return "Steam Deck platform (VLV0100)"; }
  bool initialize() override;
  void shutdown() override {}

  // IHardwareMonitor: the battery temperature, the fan and the USB-C PD voltage. The fan is the firmware's to drive (its own curve):
  // there is no PWM output, only the target speed below.
  uint32_t channel_count(MonitorChannel kind) const override;
  const char* label(MonitorChannel kind, uint32_t channel) const override;
  SensorRole role(MonitorChannel kind, uint32_t channel) const override;
  [[nodiscard]] Optional<int32_t> temperature_millicelsius(uint32_t channel) override;
  [[nodiscard]] Optional<uint32_t> fan_rpm(uint32_t channel) override;
  [[nodiscard]] Optional<int32_t> voltage_millivolts(uint32_t channel) override;
  [[nodiscard]] Optional<PwmState> pwm(uint32_t channel) override { (void)channel; return Optional<PwmState>(); }
  [[nodiscard]] bool set_pwm_duty(uint32_t channel, uint8_t duty) override { (void)channel; (void)duty; return false; }
  [[nodiscard]] bool set_pwm_mode(uint32_t channel, PwmMode mode) override { (void)channel; (void)mode; return false; }

  // The fan.
  [[nodiscard]] Optional<uint32_t> fan_target_rpm();
  [[nodiscard]] bool set_fan_target_rpm(uint32_t rpm);   // false above kMaxFanRpm or when the firmware refuses
  [[nodiscard]] Optional<bool> fan_fault();
  // USB-C power delivery.
  [[nodiscard]] Optional<uint32_t> usb_c_current_milliamps();
  [[nodiscard]] Optional<SteamDeckUsbC> usb_c_status();
  // The battery: the level charging stops at and the rate it charges with, both in percent.
  [[nodiscard]] Optional<uint32_t> charge_limit_percent();
  [[nodiscard]] bool set_charge_limit_percent(uint32_t percent);
  [[nodiscard]] Optional<uint32_t> charge_rate_percent();
  [[nodiscard]] bool set_charge_rate_percent(uint32_t percent);
  // The power LED: its brightness (write only: the firmware has no reading of it) and the multiplier the firmware applies to it.
  [[nodiscard]] bool set_led_brightness_percent(uint32_t percent);
  [[nodiscard]] Optional<uint32_t> led_multiplier();
  [[nodiscard]] bool set_led_multiplier(uint32_t multiplier);
  // Identification, and the controller board's power (off: the built-in controller leaves USB, as when Linux suspends it).
  [[nodiscard]] Optional<uint64_t> pd_firmware_version();
  [[nodiscard]] Optional<uint64_t> board_id();
  [[nodiscard]] bool set_controller_power(bool on);

  // IAcpiNotifyListener: the USB-C port's notifications are counted, so a poller sees that it changed.
  void on_notify(acpi::Node* device, uint32_t value) override;
  uint32_t usb_c_changes() const { return __atomic_load_n(&usb_c_changes_, __ATOMIC_ACQUIRE); }

 private:
  [[nodiscard]] Optional<uint64_t> read(const char* method);
  [[nodiscard]] bool write(const char* method, uint64_t argument);
  bool has(const char* method) const;

  acpi::AmlInterpreter& vm_;
  acpi::Node* device_;
  bool has_battery_ = false, has_fan_ = false, has_pd_voltage_ = false;
  uint32_t usb_c_changes_ = 0;
};

}  // namespace hardware
