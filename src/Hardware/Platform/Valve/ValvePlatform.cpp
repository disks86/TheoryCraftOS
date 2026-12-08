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
#include "Hardware/Platform/Valve/ValvePlatform.hpp"

namespace hardware {
namespace valve {

namespace {
constexpr uint32_t kDeck = kBuiltInController | kPlatformDevice | kTrackpads | kFanControl;
constexpr ModelInfo kModels[] = {
    {Model::Unknown, "Valve computer", "", 0, 0, PanelOrientation::Normal, 0, 0},
    {Model::SteamDeckLcd, "Steam Deck (LCD)", "AMD Custom APU 0405 (Aerith)", 800, 1280, PanelOrientation::RightUp, 1, kDeck},
    {Model::SteamDeckOled, "Steam Deck OLED", "AMD Custom APU 0932 (Sephiroth)", 800, 1280, PanelOrientation::RightUp, 1, kDeck | kOledPanel},
};

// Case-insensitive "does `text` contain `word`".
bool has(const char* text, const char* word) {
  auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  for (const char* t = text; *t; ++t) {
    const char* a = t;
    const char* b = word;
    while (*a && *b && lower(*a) == lower(*b)) { ++a; ++b; }
    if (!*b) return true;
  }
  return false;
}

constexpr Part kParts[] = {
    // Controllers and their receivers (GameController/Valve).
    {0x1102, PartKind::GameController, "Steam Controller"},
    {0x1142, PartKind::Receiver, "Steam Controller Wireless Receiver"},
    {0x1105, PartKind::GameController, "Steam Controller (Bluetooth)"},
    {0x1106, PartKind::GameController, "Steam Controller (Bluetooth)"},
    {0x1205, PartKind::GameController, "Steam Deck Controller"},
    {0x1302, PartKind::GameController, "Steam Controller (2026)"},
    {0x1303, PartKind::GameController, "Steam Controller (2026, Bluetooth)"},
    {0x1304, PartKind::Receiver, "Steam Controller Puck"},
    {0x1305, PartKind::Receiver, "Steam Machine Controller Receiver"},
    // SteamVR: the headsets' Lighthouse receivers and IMUs, the Watchman radios, the controllers and trackers on their cables.
    {0x2000, PartKind::HeadMounted, "Lighthouse FPGA RX (headset sensors)"},
    {0x2012, PartKind::VrController, "Valve Index Controller (USB)"},                  // (unverified)
    {0x2022, PartKind::Tracker, "VIVE Tracker (USB)"},                                 // (unverified)
    {0x2101, PartKind::VrDongle, "Watchman Dongle"},
    {0x2102, PartKind::VrDongle, "Watchman Dongle (gen 2)"},
    {0x2300, PartKind::HeadMounted, "Valve Index HMD (Lighthouse receiver)"},          // (unverified)
};
}  // namespace

const ModelInfo& model_info(Model model) {
  for (const ModelInfo& m : kModels)
    if (m.model == model) return m;
  return kModels[0];
}

const ModelInfo* identify(const SmbiosInfo& s) {
  if (!has(s.manufacturer, "Valve")) return nullptr;
  if (has(s.product, "Galileo")) return &model_info(Model::SteamDeckOled);
  if (has(s.product, "Jupiter")) return &model_info(Model::SteamDeckLcd);
  return &model_info(Model::Unknown);
}

const Part* find_part(uint16_t vendor_id, uint16_t product_id) {
  if (vendor_id != kVendorValve) return nullptr;
  for (const Part& p : kParts)
    if (p.product_id == product_id) return &p;
  return nullptr;
}

uint32_t part_count() { return sizeof(kParts) / sizeof(kParts[0]); }
const Part& part_at(uint32_t index) { return kParts[index < part_count() ? index : 0]; }

}  // namespace valve
}  // namespace hardware
