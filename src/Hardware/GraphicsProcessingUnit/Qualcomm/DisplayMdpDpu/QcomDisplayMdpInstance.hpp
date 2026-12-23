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

// The driver instance of the MDP5 and MDP4 bindings (DisplayMdpDpu.md 1.1, 4.1, 4.2, 7.3, 7.4, 7.8). See QcomDisplayMdpInstance.cpp.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

// The device-tree compatibles of the nodes this instance binds to: the MDSS wrapper of an MDP5 SoC and the MDP4 block.
inline constexpr StringView kMdpBindingCompatibles[] = {"qcom,mdss", "qcom,mdp4"};

UniquePointer<driver::IDriverInstance> create_mdp_instance(const driver::DriverBindContext& context);

// The MDP4 core clock limit of the board's SoC (4.3: APQ8064 266.667 MHz; MSM8960, MSM8930 and MSM8x60 200 MHz), found by the SoC
// name in any node's compatible ("qcom,apq8064-pinctrl", ...); 0 when no node names one (the core clock is then left at its rate).
uint64_t mdp4_board_core_clock(const driver::IPlatformBus& bus);

}  // namespace hardware::qcom_display
