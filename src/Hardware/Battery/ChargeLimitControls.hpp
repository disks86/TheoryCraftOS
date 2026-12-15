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

// The charge limits that are not laptop vendor ACPI devices, behind the same ILaptopChargeLimit as LaptopChargeLimit's: the Framework laptop's
// (the Chrome EC's charge limit command, docs/FrameworkLaptop.md) and the Steam Deck's (VLV0100 FCBL / SFBL, docs/ValveHardware.md). Both
// stop charging at a percentage; 100 removes the limit.
#pragma once
#include "Hardware/EmbeddedController/ChromeEc/ChromeEcStack.hpp"
#include "Hardware/Platform/Laptop/LaptopChargeLimit.hpp"
#include "Hardware/Platform/Valve/SteamDeckAcpi.hpp"

namespace hardware {

class FrameworkChargeLimitControl final : public ILaptopChargeLimit {
 public:
  // `stack` has a Framework EC (stack.framework()), and outlives this.
  explicit FrameworkChargeLimitControl(ChromeEcStack& stack) : stack_(stack) {}
  const char* name() const override { return "Framework"; }
  bool takes_percent() const override { return true; }
  Optional<ChargeLimitState> state() override;
  bool set_limit(uint8_t max_percent) override;

 private:
  ChromeEcStack& stack_;
};

class SteamDeckChargeLimitControl final : public ILaptopChargeLimit {
 public:
  explicit SteamDeckChargeLimitControl(SteamDeckAcpi& deck) : deck_(deck) {}
  const char* name() const override { return "Steam Deck"; }
  bool takes_percent() const override { return true; }
  Optional<ChargeLimitState> state() override;
  bool set_limit(uint8_t max_percent) override;

 private:
  SteamDeckAcpi& deck_;
};

}  // namespace hardware
