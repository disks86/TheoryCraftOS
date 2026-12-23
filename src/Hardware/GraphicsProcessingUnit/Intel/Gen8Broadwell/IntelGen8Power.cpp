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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Power.hpp"

namespace hardware::intel_gen8 {

intel_mem::RpsConfig gen8_rps_config(const Gen8DeviceInfo& device, uint32_t eu_count, intel_mem::IIntelMemSideband* sideband) {
  intel_mem::RpsConfig config;
  config.clock = gen8_timestamp_clock();
  config.up_percent = 95;
  config.down_percent = 85;
  config.idle_at_efficient = false;
  if (device.platform == Gen8Platform::Cherryview) {
    config.sideband = sideband;
    config.eu_count = eu_count;
  }
  return config;
}

}  // namespace hardware::intel_gen8
