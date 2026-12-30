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

// Host tests only: a made-up Sumo BIOS (IntegratedSystemInfo crev 6 and a Sumo-layout PowerPlay table) and the Sumo SMU's service
// request handshake, for the Sumo DPM tests (AmdEvergreenSumoPmTest, AmdEvergreenDeviceTest).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "RegisterModel.hpp"

namespace drivertest::evergreen_sumo {

namespace pp = drivertest::evergreen_powerplay;

// IntegratedSystemInfo crev 6 (ATOM_INTEGRATED_SYSTEM_INFO_V6, 512 bytes; the body after the 4-byte header).
struct InfoOptions {
  uint32_t boot_sclk = 20000;
  uint16_t boot_nb_voltage = 1;
  uint32_t min_sclk = 10000;
  uint8_t htc = 0, hysteresis = 0;
  bool boost = false;
};
inline std::vector<uint8_t> system_info(const InfoOptions& o) {
  std::vector<uint8_t> t(512, 0);
  auto u8 = [&](uint32_t at, uint32_t v) { t[at] = static_cast<uint8_t>(v); };
  auto u16 = [&](uint32_t at, uint32_t v) { u8(at, v & 0xFF), u8(at + 1, v >> 8); };
  auto u32 = [&](uint32_t at, uint32_t v) { u16(at, v & 0xFFFF), u16(at + 2, v >> 16); };
  u32(0x04, o.boot_sclk);
  u8(0x42, o.htc);
  u8(0x43, o.hysteresis);
  u32(0x44, o.min_sclk);
  u16(0x54, o.boot_nb_voltage);
  const uint32_t avail[5] = {8000, 12000, 40000, 30000, 60000};   // the fourth does not rise: dropped
  for (uint32_t i = 0; i < 5; ++i) {
    u32(0xD4 + i * 8, avail[i]);
    u16(0xD4 + i * 8 + 4, i & 3);
  }
  u32(0x120, 11);       // SclkDpmBoostMargin
  u32(0x124, 22);       // SclkDpmThrottleMargin
  u16(0x128, 0x456);    // SclkDpmTdpLimitPG
  u16(0x12A, 0x123);    // SclkDpmTdpLimitBoost
  u32(0x12C, 70000);    // ulBoostEngineCLock
  u8(0x130, 3);         // ulBoostVid_2bit
  u8(0x131, o.boost ? 1 : 0);
  u16(0x132, 0x789);    // GnbTdpLimit
  return std::vector<uint8_t>(t.begin() + 4, t.end());
}

inline std::vector<uint8_t> sumo_bios(const InfoOptions& o = InfoOptions(), bool info = true, uint8_t crev = 6) {
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder ib;
  if (info) (void)ib.data(data::kIntegratedSystemInfo, system_info(o), 1, crev);
  (void)ib.data(data::kPowerPlayInfo, pp::pplib(pp::kStates, pp::kClocks, pp::kNonClocks, true), 4, 1);
  return ib.build();
}

// GFX_INT_REQ / GFX_INT_STATUS: every request completes.
inline void answer_smu(RegisterModel& mmio, std::vector<uint32_t>* requests) {
  constexpr uint32_t kGfxIntReq = 0x120, kGfxIntStatus = 0x124;
  mmio.poke(kGfxIntStatus, 0x2);
  mmio.define(kGfxIntReq).on_write([&mmio, requests](uint64_t v) {
    if (v & 1) {
      requests->push_back(static_cast<uint32_t>((v >> 1) & 0xFF));
      mmio.poke(kGfxIntStatus, 0x3);
    }
  });
}

}  // namespace drivertest::evergreen_sumo
