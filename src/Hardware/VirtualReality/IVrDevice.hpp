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

// A tracked VR device the OS drives: a headset's sensors, a controller or a tracker (through its radio dongle). The driver reads the device's
// inertial samples (calibrated, in SI units) and, for a controller, its inputs; it counts the Lighthouse pulses for the tracking solver.
// Not thread-safe by itself: VrDeviceService serializes the calls.
#pragma once
#include "Hardware/IHardware.hpp"
#include "Hardware/VirtualReality/VrTypes.hpp"

namespace hardware {

class IVrDevice : public IHardware {
 public:
  virtual vr::DeviceKind kind() const = 0;
  virtual vr::Hand hand() const { return vr::Hand::None; }
  virtual const char* serial() const = 0;
  // Whether its USB device is still plugged in (a dongle stays present while its controller is off: connected() says that).
  virtual bool present() const = 0;
  virtual bool connected() const { return present(); }
  // Reads what the device sent since the last poll; true when something new arrived.
  virtual bool poll() = 0;
  // The newest inertial sample and how many have arrived so far; false when it has sent none.
  [[nodiscard]] virtual bool imu(vr::ImuReading* latest, uint64_t* samples) const = 0;
  // The photodiode pulses seen so far (headsets and trackers with a receiver).
  virtual uint64_t pulses() const { return 0; }
  // A controller's inputs; false for a device without any.
  [[nodiscard]] virtual bool controller_state(vr::ControllerState* out) const { (void)out; return false; }
  // A haptic pulse train; false for a device without an actuator or when the device refused it.
  [[nodiscard]] virtual bool haptic(uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms) {
    (void)frequency_hz; (void)amplitude; (void)duration_ms;
    return false;
  }

 protected:
  IVrDevice() = default;
  ~IVrDevice() = default;
};

}  // namespace hardware
