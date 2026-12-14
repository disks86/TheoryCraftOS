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

// The battery charge limit of Lenovo and ASUS laptops: the firmware stops charging before the battery is full, which keeps it healthier on
// a machine that lives on mains power. As Linux's thinkpad_acpi.c, ideapad-laptop.c and asus-wmi.c do it.
//
// - ThinkPad (HKEY): BCSG(battery) reads the stop threshold (bits 0-7, 0 meaning 100; bit 8 "supported"; bit 31 an error) and
//   BCSS(battery << 8 | percent, 0 for 100) sets it; BCTG / BCCS are the start threshold, which must stay below the stop one. Battery 1 is the
//   primary, 2 the secondary (only when BCTG's bit 9 says the batteries are addressed one by one). A set is read back and, as Linux's
//   tpacpi_battery_set_validate(), read again after 500 ms if it did not take yet.
// - IdeaPad, Yoga, Legion (VPC2004): GBMD bit 5 says "conservation mode" is on, SBMC(3) turns it on and SBMC(5) off. The firmware picks the
//   level (60 to 80 % depending on the model): the limit is on or off, not a percentage. Rapid charge (GBMD bit 17 supported, bit 2 on) is
//   turned off first when conservation goes on, as the two cannot be on together.
// - ASUS: the management method DEVS (0x53564544) on device 0x00120057 (RSOC) sets the percentage and answers 1; it is there when DSTS
//   (DCTS where the WMI device's _UID is "ASUSWMI") of it has the presence bit (0x00010000). The firmware cannot be asked for the value, so
//   the last one set is the one reported (Linux sets 100 when it starts; here the saved setting is given at start instead).
//
// The limit is the system's setting: the caller keeps it (IChargeLimitStore, "power" / "battery_charge_limit", the same as the Framework
// laptop's) and gives it to the firmware again at every start, since some firmware forgets it on a power cycle.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AmlInterpreter.hpp"
#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Utility/Optional.hpp"

namespace hardware {

struct ChargeLimitState {
  bool limited = false;            // charging stops before full
  Optional<uint8_t> stop_percent;  // where, when the firmware says (not for IdeaPad's conservation mode)
};

class ILaptopChargeLimit {
 public:
  static constexpr uint8_t kMinPercent = 20;   // (the system's floor, as for the Framework EC: below it a laptop on mains would sit nearly empty)

  virtual const char* name() const = 0;
  // True when the firmware takes a percentage; false when it only has an on / off mode with a level of its own (IdeaPad).
  virtual bool takes_percent() const = 0;
  [[nodiscard]] virtual Optional<ChargeLimitState> state() = 0;
  // Stops charging at `max_percent` (kMinPercent..100; 100 removes the limit). A firmware without percentages turns its mode on for any
  // value below 100. False outside the range or when the firmware refused.
  [[nodiscard]] virtual bool set_limit(uint8_t max_percent) = 0;

 protected:
  constexpr ILaptopChargeLimit() = default;
  ~ILaptopChargeLimit() = default;
};

class ThinkPadChargeLimit final : public ILaptopChargeLimit {
 public:
  static constexpr uint32_t kPrimary = 1, kSecondary = 2;
  static constexpr uint32_t kMethodError = 1u << 31, kSupported = 1u << 8, kIndividual = 1u << 9;
  using Delay = void (*)(uint32_t milliseconds);

  ThinkPadChargeLimit(acpi::AmlInterpreter& vm, Delay delay) : vm_(vm), delay_(delay) {}
  // Finds HKEY with BCSG / BCSS and probes the batteries. False when the stop threshold is not supported.
  [[nodiscard]] bool initialize();
  const char* name() const override { return "ThinkPad"; }
  bool takes_percent() const override { return true; }
  Optional<ChargeLimitState> state() override;   // (the primary battery's)
  bool set_limit(uint8_t max_percent) override;  // (every battery that supports it)
  uint32_t battery_count() const { return secondary_ ? 2 : 1; }
  // tpacpi_battery_get(): the stop threshold (1-100) and start threshold (0-99) of a battery.
  [[nodiscard]] Optional<uint8_t> stop_threshold(uint32_t battery);
  [[nodiscard]] Optional<uint8_t> start_threshold(uint32_t battery);

 private:
  [[nodiscard]] bool call(const char* method, uint32_t argument, uint32_t* result);
  [[nodiscard]] bool probe(uint32_t battery, bool* individual);
  [[nodiscard]] bool set_validate(const char* set, uint32_t battery, uint8_t value, bool stop);

  acpi::AmlInterpreter& vm_;
  Delay delay_;
  acpi::Node* device_ = nullptr;
  bool start_support_ = false, secondary_ = false;
};

class IdeaPadChargeLimit final : public ILaptopChargeLimit {
 public:
  static constexpr uint32_t kConservationState = 5, kRapidState = 2, kRapidSupported = 17;
  static constexpr uint64_t kConservationOn = 3, kConservationOff = 5, kRapidOn = 7, kRapidOff = 8;

  explicit IdeaPadChargeLimit(acpi::AmlInterpreter& vm) : vm_(vm) {}
  // Finds VPC2004 with GBMD and SBMC, and GBMD answers. False otherwise.
  [[nodiscard]] bool initialize();
  const char* name() const override { return "Lenovo conservation mode"; }
  bool takes_percent() const override { return false; }
  Optional<ChargeLimitState> state() override;
  bool set_limit(uint8_t max_percent) override;
  bool rapid_charge_supported() const { return rapid_; }

 private:
  acpi::AmlInterpreter& vm_;
  acpi::Node* device_ = nullptr;
  bool rapid_ = false;
};

class AsusChargeLimit final : public ILaptopChargeLimit {
 public:
  static constexpr uint32_t kMethodDsts = 0x53545344, kMethodDcts = 0x53544344, kMethodDevs = 0x53564544;
  static constexpr uint32_t kDeviceRsoc = 0x00120057, kPresence = 0x00010000;

  // `wmi` has been scanned.
  explicit AsusChargeLimit(AcpiWmi& wmi) : wmi_(wmi) {}
  // Finds the management block and checks that the firmware has RSOC. False otherwise.
  [[nodiscard]] bool initialize();
  const char* name() const override { return "ASUS"; }
  bool takes_percent() const override { return true; }
  Optional<ChargeLimitState> state() override;   // (empty until a limit was set: the firmware cannot be asked)
  bool set_limit(uint8_t max_percent) override;
  uint32_t status_method() const { return dsts_; }

 private:
  AcpiWmi& wmi_;
  const WmiBlock* management_ = nullptr;
  uint32_t dsts_ = kMethodDsts;
  Optional<uint8_t> last_;
};

// Whichever of them the machine has (the first found: ThinkPad, IdeaPad, ASUS).
class LaptopChargeLimit {
 public:
  LaptopChargeLimit(acpi::AmlInterpreter& vm, ThinkPadChargeLimit::Delay delay) : wmi_(vm), thinkpad_(vm, delay), ideapad_(vm), asus_(wmi_) {}
  // Looks for each in turn. The control found, or nullptr.
  ILaptopChargeLimit* initialize();
  ILaptopChargeLimit* control() { return control_; }

 private:
  AcpiWmi wmi_;
  ThinkPadChargeLimit thinkpad_;
  IdeaPadChargeLimit ideapad_;
  AsusChargeLimit asus_;
  ILaptopChargeLimit* control_ = nullptr;
};

}  // namespace hardware
