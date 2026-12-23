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

// The QcomDisplay unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14). See QcomDisplayRegistration.cpp.
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

void register_qcom_display(driver::DriverRegistry& registry);

// The SoC part of an MDSS compatible ("sc7280" of "qcom,sc7280-mdss"); empty when the text is not of that form.
StringView soc_of_mdss_compatible(StringView compatible);

}  // namespace hardware::qcom_display
