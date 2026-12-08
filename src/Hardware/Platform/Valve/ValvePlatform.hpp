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

// Valve's machines and parts: which machine this is (from SMBIOS) and what Valve's USB devices are, so the rest of the system can say
// "Steam Deck OLED" and name a "Valve Index Controller" instead of a bare USB id. The drivers live elsewhere: the controllers in
// GameController/Valve, the Deck's platform device in SteamDeckAcpi.hpp, the headset parts in VirtualReality/Valve.
//
// The Steam Deck's firmware says "Valve" as the system manufacturer and its board's code name as the product: "Jupiter" for the LCD model
// (AMD "Aerith" APU, 7 nm) and "Galileo" for the OLED one ("Sephiroth", 6 nm). Both panels are 800x1280 portrait panels mounted on their
// side ("right side up": the panel's top is the case's right edge), which the firmware's framebuffer already turns to 1280x800; a driver
// that sets its own mode must rotate. See docs/ValveHardware.md for the sources and what is not known (the Steam Machine's and the Steam
// Frame's SMBIOS names have not been published by Valve: such a machine is the Unknown model until they are).
#pragma once
#include <stdint.h>
#include "Hardware/Firmware/Smbios.hpp"

namespace hardware {
namespace valve {

constexpr uint16_t kVendorValve = 0x28DE;

enum class Model : uint8_t {
  Unknown,       // a Valve machine this table does not know (the Steam Machine, a newer Deck)
  SteamDeckLcd,  // "Jupiter"
  SteamDeckOled, // "Galileo"
};

// How the panel is mounted, as Linux's DRM names it: RightUp is a panel whose top is at the right edge of the device (turn the picture
// 90 degrees clockwise to show it upright on the panel's native scan-out).
enum class PanelOrientation : uint8_t { Normal, RightUp, LeftUp, BottomUp };

enum Feature : uint32_t {
  kBuiltInController = 1,  // the Deck's controller on its internal USB (28DE:1205)
  kPlatformDevice = 2,     // the VLV0100 ACPI device (fan, charge limit, power LED: SteamDeckAcpi)
  kOledPanel = 4,
  kTrackpads = 8,
  kFanControl = 16,
};

struct ModelInfo {
  Model model;
  const char* name;
  const char* apu;
  uint16_t panel_width, panel_height;   // the panel's native (scan-out) size; 0 when it has none or it is not known
  PanelOrientation orientation;
  uint8_t min_backlight;                // the lowest backlight level the panel shows (0 turns some panels off; Linux keeps 1 on the Deck)
  uint32_t features;
};

// The model of a machine whose SMBIOS says it is Valve's; null when it is not one.
const ModelInfo* identify(const SmbiosInfo& smbios);
const ModelInfo& model_info(Model model);

// Valve's USB (and Bluetooth) devices.
enum class PartKind : uint8_t {
  GameController,   // a controller (GameController/Valve drives it)
  Receiver,         // a wireless receiver for controllers
  HeadMounted,      // a headset's own device (its sensors, its Lighthouse receiver)
  VrController,     // a VR controller on its cable
  VrDongle,         // a Watchman radio dongle that carries VR controllers and trackers
  Tracker,          // a tracker on its cable
};
struct Part {
  uint16_t product_id;
  PartKind kind;
  const char* name;
};
// The part with this id (vendor kVendorValve), or null.
const Part* find_part(uint16_t vendor_id, uint16_t product_id);
uint32_t part_count();
const Part& part_at(uint32_t index);

}  // namespace valve
}  // namespace hardware
