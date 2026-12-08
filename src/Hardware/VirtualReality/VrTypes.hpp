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

// The types the virtual-reality drivers share: what a tracked device is, its inertial samples in SI units, and a VR controller's inputs.
// Positions are not here: tracking from the Lighthouse pulses (or cameras) is a solver's job above the drivers, which hand it the raw
// pulses and IMU samples.
#pragma once
#include <stdint.h>

namespace hardware {
namespace vr {

enum class DeviceKind : uint8_t {
  Unknown,
  HeadMounted,      // a headset
  Controller,       // a hand controller
  Tracker,          // a puck worn or fixed to something
  BaseStation,      // a Lighthouse base station
};

enum class Hand : uint8_t { None, Left, Right };

struct Vec3 {
  float x = 0, y = 0, z = 0;
};

// One inertial sample: acceleration in m/s^2 and angular rate in rad/s, in the device's own axes as the IMU gives them, calibrated with the
// device's factory biases and scales. `ticks` is the device's 48 MHz clock (wraps every 89 s).
struct ImuReading {
  Vec3 accel, gyro;
  uint32_t ticks = 0;
};

// A hand controller's inputs. Buttons are kButton* bits; the analog values are 0..255 (curl: 0 open, 255 closed), the stick and the
// trackpad -32767..32767 with +y up.
constexpr uint32_t kButtonTrigger = 1u << 0;     // the trigger clicked
constexpr uint32_t kButtonSystem = 1u << 1;      // the system (Steam) button
constexpr uint32_t kButtonMenu = 1u << 2;        // the wand's menu button
constexpr uint32_t kButtonGrip = 1u << 3;        // the wand's grip buttons
constexpr uint32_t kButtonA = 1u << 4;           // Index A
constexpr uint32_t kButtonB = 1u << 5;           // Index B
constexpr uint32_t kButtonTrackpad = 1u << 6;    // the trackpad clicked (the wand)
constexpr uint32_t kButtonStick = 1u << 7;       // the thumbstick clicked (Index)
constexpr uint32_t kTouchTrackpad = 1u << 0;
constexpr uint32_t kTouchSystem = 1u << 1;
constexpr uint32_t kTouchA = 1u << 2;
constexpr uint32_t kTouchB = 1u << 3;
constexpr uint32_t kTouchStick = 1u << 4;
struct ControllerState {
  uint32_t buttons = 0, touches = 0;
  uint8_t trigger = 0;                          // the trigger's travel
  int16_t trackpad_x = 0, trackpad_y = 0;       // where the thumb is on the trackpad (while kTouchTrackpad)
  int16_t stick_x = 0, stick_y = 0;             // Index thumbstick
  uint8_t curl_index = 0, curl_middle = 0, curl_ring = 0, curl_pinky = 0;   // Index finger tracking
  uint8_t squeeze = 0, trackpad_force = 0;      // Index force sensors
  uint8_t battery_percent = 0;
  bool battery_known = false, charging = false;
};

}  // namespace vr
}  // namespace hardware
