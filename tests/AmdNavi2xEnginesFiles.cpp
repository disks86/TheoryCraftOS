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

// The made-up firmware files of a Navi 21 (tests/FakeAmdNavi2xPspFiles.hpp) for AmdNavi2xEnginesTest. In a file of its own because the
// PSP's headers and the SMU's cannot be included together (status file, R2): the engines test includes the SMU's through the device.
#include <map>
#include <string>
#include <vector>
#include "FakeAmdNavi2xPspFiles.hpp"

namespace navi2xengines {

void navi21_firmware(std::map<std::string, std::vector<uint8_t>>& out) {
  navi2xpsp::Files files;
  navi2xpsp::discrete_files(files, "sienna_cichlid");
  for (size_t i = 0; i < files.names.size(); ++i) out[files.names[i]] = files.data[i];
}

}  // namespace navi2xengines
