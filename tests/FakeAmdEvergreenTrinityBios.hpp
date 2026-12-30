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

// Host tests only: a made-up Trinity BIOS (IntegratedSystemInfo crev 7 and a Sumo-layout PowerPlay table) and a Trinity SMU (the SMC
// index/data window as a store, the mailbox answering every message, the SMU mutex granted), for the Trinity DPM tests
// (AmdEvergreenTrinityPmTest, AmdEvergreenDeviceTest).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "RegisterModel.hpp"

namespace drivertest::evergreen_trinity {

namespace pp = drivertest::evergreen_powerplay;

// The made-up board: four available engine clocks with VIDs at voltage indices 0 .. 3, the UVD DENTIST divider ids, a VCO of 3.6 GHz.
constexpr uint32_t kAvailSclk[5] = {20000, 30000, 30000, 50000, 80000};   // the third does not rise: not a valid clock
constexpr uint16_t kAvailIndex[5] = {0, 1, 1, 2, 3};
constexpr uint16_t kAvailVid[5] = {0x50, 0x48, 0x48, 0x40, 0x30};
constexpr uint8_t kVclkDid[4] = {0x60, 0x50, 0x40, 0x20};
constexpr uint8_t kDclkDid[4] = {0x61, 0x51, 0x41, 0x21};
constexpr uint32_t kDentistVco = 360000;

struct InfoOptions {
  uint32_t boot_sclk = 20000;
  uint16_t boot_nb_voltage = 1;
  uint32_t min_sclk = 10000;
  uint8_t htc = 0, hysteresis = 0;
  bool nb_dpm = false;
  uint8_t uma_channels = 2;
};

// ATOM_INTEGRATED_SYSTEM_INFO_V1_7 (512 bytes; the body after the 4-byte header).
inline std::vector<uint8_t> system_info(const InfoOptions& o) {
  std::vector<uint8_t> t(512, 0);
  auto u8 = [&](uint32_t at, uint32_t v) { t[at] = static_cast<uint8_t>(v); };
  auto u16 = [&](uint32_t at, uint32_t v) { u8(at, v & 0xFF), u8(at + 1, v >> 8); };
  auto u32 = [&](uint32_t at, uint32_t v) { u16(at, v & 0xFFFF), u16(at + 2, v >> 16); };
  u32(0x04, o.boot_sclk);
  u32(0x08, kDentistVco);
  u8(0x42, o.htc);
  u8(0x43, o.hysteresis);
  u32(0x44, o.min_sclk);
  u16(0x54, o.boot_nb_voltage);
  u8(0x5B, o.uma_channels);
  for (uint32_t i = 0; i < 5; ++i) {
    u32(0xD4 + i * 8, kAvailSclk[i]);
    u16(0xD4 + i * 8 + 4, kAvailIndex[i]);
    u16(0xD4 + i * 8 + 6, kAvailVid[i]);
  }
  u8(0x168, o.nb_dpm ? 1 : 0);
  for (uint32_t i = 0; i < 4; ++i) {
    u8(0x16C + i * 2, kVclkDid[i]);
    u8(0x16D + i * 2, kDclkDid[i]);
  }
  return std::vector<uint8_t>(t.begin() + 4, t.end());
}

inline std::vector<uint8_t> trinity_bios(const InfoOptions& o = InfoOptions(), bool info = true, uint8_t crev = 7) {
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder ib;
  if (info) (void)ib.data(data::kIntegratedSystemInfo, system_info(o), 1, crev);
  (void)ib.data(data::kPowerPlayInfo, pp::pplib(pp::kStates, pp::kClocks, pp::kNonClocks, true), 4, 1);
  return ib.build();
}

// The same BIOS with another PowerPlay table body (frev `frev`, crev 1).
inline std::vector<uint8_t> trinity_bios_powerplay(const std::vector<uint8_t>& powerplay, uint8_t frev, const InfoOptions& o = InfoOptions()) {
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder ib;
  (void)ib.data(data::kIntegratedSystemInfo, system_info(o), 1, 7);
  (void)ib.data(data::kPowerPlayInfo, powerplay, frev, 1);
  return ib.build();
}

// A Trinity PowerPlay table (version 4 header, Sumo layout) with an extended header and a VCE table: the standard states over the
// standard clocks (voltage index 2), a sixth clock 60000 at index 3 for the VCE state; VCE clocks {0, 0} and {53300, 40000}, limits
// index 1 at {0, 0} and 3 at {53300, 40000}; one VCE state (clock 1, clock info 5 with P-state bits 0xC0 set).
inline pp::V4Extras trinity_vce_extras() {
  pp::V4Extras x;
  x.sumo = true;
  x.vce = true;
  x.vce_clocks = {{0, 0}, {53300, 40000}};
  x.vce_limits = {{1, 0}, {3, 1}};
  x.vce_states = {{1, 0xC5}};
  return x;
}
inline std::vector<uint8_t> trinity_vce_powerplay(const pp::V4Extras& x = trinity_vce_extras()) {
  const std::vector<pp::Clock> clocks = {{15700, 0, 2, 0}, {50000, 0, 2, 0}, {72500, 0, 2, 0}, {0, 0, 2, 0}, {40000, 0, 2, 0},
                                         {60000, 0, 3, 0}};
  return pp::pplib_v4(pp::kStates, clocks, pp::kNonClocks, x);
}

// The Trinity SMU on a register model: SMC_IND_INDEX_0 / SMC_IND_DATA_0 as a store (PM_TP preset so the intervals exist), the
// mailbox (SMC_MESSAGE_0 answered in SMC_RESP_0 with `response`, or the per-message value; every message recorded with SMU_SCRATCH0
// at the time), the SMU mutex (SMC_INT_REQ granted unless `grant` is false). DYNAMIC_PM_EN reads set in SCLK_PWRMGT_CNTL.
class TrinitySmu {
 public:
  static constexpr uint32_t kIndex = 0x200, kData = 0x204, kIntReq = 0x220, kMessage = 0x22C, kResp = 0x230;
  static constexpr uint32_t kScratch0 = 0xE0003040, kPmTp = 0x1F468, kSclkPwrmgtCntl = 0x678;
  struct Message {
    uint32_t id, scratch;
  };

  explicit TrinitySmu(RegisterModel& mmio) : mmio_(mmio) {
    store_[kPmTp] = 200;
    mmio.poke(kSclkPwrmgtCntl, 1u << 21);
    mmio.define(kIndex).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      index_ = static_cast<uint32_t>(v);
    });
    mmio.define(kData)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(mutex_);
          store_[index_] = static_cast<uint32_t>(v);
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(mutex_);
          return store_[index_];
        });
    mmio.define(kMessage).on_write([this](uint64_t v) {
      uint32_t resp;
      {
        std::lock_guard<std::mutex> g(mutex_);
        messages_.push_back({static_cast<uint32_t>(v), store_[kScratch0]});
        const auto it = responses_.find(static_cast<uint32_t>(v));
        resp = it == responses_.end() ? response_ : it->second;
      }
      mmio_.poke(kResp, resp);
    });
    mmio.define(kIntReq).on_write([this](uint64_t v) {
      bool grant;
      {
        std::lock_guard<std::mutex> g(mutex_);
        grant = grant_;
      }
      mmio_.poke(kIntReq, grant ? v : 0);
    });
  }
  uint32_t get(uint32_t reg) {
    std::lock_guard<std::mutex> g(mutex_);
    return store_[reg];
  }
  void set(uint32_t reg, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    store_[reg] = value;
  }
  std::vector<Message> messages() {
    std::lock_guard<std::mutex> g(mutex_);
    return messages_;
  }
  size_t count(uint32_t id) {
    std::lock_guard<std::mutex> g(mutex_);
    size_t n = 0;
    for (const Message& m : messages_) n += m.id == id;
    return n;
  }
  void clear() {
    std::lock_guard<std::mutex> g(mutex_);
    messages_.clear();
  }
  void respond(uint32_t id, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    responses_[id] = value;
  }
  void set_grant(bool grant) {
    std::lock_guard<std::mutex> g(mutex_);
    grant_ = grant;
  }

 private:
  RegisterModel& mmio_;
  std::mutex mutex_;
  uint32_t index_ = 0;
  std::map<uint32_t, uint32_t> store_;
  std::map<uint32_t, uint32_t> responses_;
  std::vector<Message> messages_;
  uint32_t response_ = 1;
  bool grant_ = true;
};

}  // namespace drivertest::evergreen_trinity
