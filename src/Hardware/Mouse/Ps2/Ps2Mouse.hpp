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

#pragma once
#include "Hardware/Bus/Ps2/I8042Controller.hpp"
#include "Hardware/Mouse/MouseBase.hpp"
#include "Hardware/Mouse/Ps2/Ps2Packet.hpp"

namespace hardware {

// A PS/2 mouse on the i8042's second port, with the IntelliMouse extension
// (scroll wheel) and the IntelliMouse Explorer one (a wheel that tilts) when the mouse supports them.
class Ps2Mouse final : public MouseBase {
 public:
  explicit constexpr Ps2Mouse(I8042Controller& controller) : controller_(controller) {}

  const char* name() const override { return "PS/2 mouse"; }
  bool initialize() override;  // false if no mouse answers
  void shutdown() override {}

  bool is_absolute() const override { return false; }
  uint32_t max_x() const override { return 0; }
  uint32_t max_y() const override { return 0; }

 private:
  void fetch() override;
  // Sets three sample rates one after another: how a mouse is asked for its extensions. Then it is asked what it is.
  [[nodiscard]] bool knock(uint8_t first, uint8_t second, uint8_t third);
  [[nodiscard]] bool identify(uint8_t* id);

  I8042Controller& controller_;
  uint8_t packet_[4] = {};
  Ps2MouseKind kind_ = Ps2MouseKind::Plain;
  uint32_t filled_ = 0;
};

}  // namespace hardware
