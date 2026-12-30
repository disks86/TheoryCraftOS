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
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdNavi2xPspFiles.hpp"

namespace navi2xengines {

void navi21_firmware(std::map<std::string, std::vector<uint8_t>>& out) {
  navi2xpsp::Files files;
  navi2xpsp::discrete_files(files, "sienna_cichlid");
  for (size_t i = 0; i < files.names.size(); ++i) out[files.names[i]] = files.data[i];
  // The DMCUB file as DisplayCore's parser reads it too (the display block lays out its windows from it): DisplayCore's test file with
  // the common header's major version 1 the PSP's parser asks for.
  std::vector<uint8_t> dmcub = drivertest::fake_dmub_file(drivertest::FakeDmubFileSpec{});
  dmcub[8] = 1;
  out["amdgpu/sienna_cichlid_dmcub.bin"] = dmcub;
}

// inst_const of 256 bytes: the PSP loads it, DisplayCore needs room for the 256-byte PSP header and a footer (BadLayout).
std::vector<uint8_t> psp_only_dmcub() { return navi2xpsp::make_dmcub(0x100, 0x40); }

}  // namespace navi2xengines
