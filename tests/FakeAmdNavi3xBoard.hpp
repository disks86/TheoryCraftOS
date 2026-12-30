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

// Host tests only: a GC 11 card as the driver registry sees it (Navi3x.md sections 1, 4; AmdgpuCore.md 4.1, 5.2, 6.4, 7.2).
//
//   - PCI: AmdgpuCore's FakeAmdCorePci (BARs that size themselves, an optional Resizable BAR capability at 0x100).
//   - Registers (BAR 5): Navi3xGpuRegisters, a RegisterModel with MM_INDEX / MM_INDEX_HI / MM_DATA (fixed words 0, 6, 1) answered from
//     `vram`, a sparse map of the video memory words (where the IP discovery binary lies).
//   - Doorbells (BAR 2) and the VRAM window (BAR 0 or the APU's carve-out): RegisterModels.
//   - Navi3xSpaces lends the windows through IRegisterSpaceSource by base address and records every open().
//   - make_navi3x_discovery() builds an IP discovery binary with AmdgpuCore's DiscoveryBuilder (written from AmdgpuCore.IpBlocks.md).
//
// Assumptions of this model (from the documents, not from the driver):
//   - MP0_SMN_C2PMSG_33 (word 0x16061) and RCC_CONFIG_MEMSIZE (word 0xDE3) are where AmdgpuCore.md 5.2 puts them; the NBIO bases of
//     the made-up discovery table agree (NBIO segment 2 at 0xD20 holds RCC_CONFIG_MEMSIZE at 0xC3).
//   - MM_INDEX bit 31 selects VRAM, the low 31 bits and MM_INDEX_HI the byte offset (AmdgpuCore.md 6.4).
//   - The discovery binary sits 64 KiB below the end of VRAM (7.2, the default location).
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "FakeAmdCoreDiscovery.hpp"
#include "FakeAmdCorePci.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "RegisterModel.hpp"

namespace navi3xtest {

class Navi3xGpuRegisters final : public hardware::driver::IRegisterSpace {
 public:
  explicit Navi3xGpuRegisters(uint64_t length) : model("regs", length) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset == kMmData * 4 && bytes == 4) {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!(index_ & 0x80000000u)) return model.read(offset, bytes);
      const uint64_t at = (uint64_t{index_hi_} << 31) | (index_ & 0x7FFFFFFFu);
      auto it = vram.find(at);
      return it == vram.end() ? 0 : it->second;
    }
    return model.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (offset == kMmIndex * 4) index_ = static_cast<uint32_t>(value);
      if (offset == kMmIndexHi * 4) index_hi_ = static_cast<uint32_t>(value);
    }
    model.write(offset, bytes, value);
  }
  uint64_t length() const override { return model.length(); }

  // The binary as little-endian words at `offset`.
  void place(uint64_t offset, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (size_t i = 0; i < bytes.size(); i += 4) {
      uint32_t w = 0;
      for (size_t b = 0; b < 4 && i + b < bytes.size(); ++b) w |= uint32_t{bytes[i + b]} << (8 * b);
      vram[offset + i] = w;
    }
  }

  drivertest::RegisterModel model;
  std::map<uint64_t, uint32_t> vram;

 private:
  static constexpr uint64_t kMmIndex = 0, kMmData = 1, kMmIndexHi = 6;
  std::mutex mutex_;
  uint32_t index_ = 0, index_hi_ = 0;
};

class Navi3xSpaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  struct Window {
    uint64_t base = 0;
    hardware::driver::IRegisterSpace* space = nullptr;
  };
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    opens.push_back({physical, bytes});
    if (refuse_base != 0 && physical == refuse_base) return nullptr;
    for (const Window& w : windows) {
      if (w.base == physical) return w.space;
    }
    return nullptr;
  }
  std::vector<Window> windows;
  std::vector<std::pair<uint64_t, uint64_t>> opens;
  uint64_t refuse_base = 0;

 private:
  std::mutex mutex_;
};

// Made-up segment bases (dwords). GC uses the fixed bases of Navi3x.md section 5.
inline const std::vector<uint64_t> kGcBases = {0x1260, 0xA000};
inline const std::vector<uint64_t> kNbioBases = {0x0, 0x14, 0xD20, 0x10C00, 0x0241B000};
inline const std::vector<uint64_t> kMmhubBases = {0x1A000, 0x1C000};
inline const std::vector<uint64_t> kMp0Bases = {0x16000, 0x00DC0000};
inline const std::vector<uint64_t> kMp1Bases = {0x16000, 0x00DC0000};

struct DiscoveryVersions {
  uint8_t gc[3] = {11, 0, 0};
  uint8_t nbio[3] = {4, 3, 0};
  uint8_t mmhub[3] = {3, 0, 0};
  bool with_nbio = true;
  uint8_t dce[3] = {0, 0, 0};          // the DCE_HWIP entry's version; 0.0.0: no display engine listed
  std::vector<uint64_t> dce_bases;     // its segment bases (dwords)
};

inline std::vector<uint8_t> make_navi3x_discovery(const DiscoveryVersions& v = DiscoveryVersions()) {
  using hardware::amd_core::Ip;
  using hardware::amd_core::kIpHardwareId;
  const auto hw = [](Ip ip) { return kIpHardwareId[static_cast<uint32_t>(ip)]; };
  amdcoretest::DiscoveryBuilder b;
  amdcoretest::DiscoveryBuilder::Die die;
  die.id = 0;
  die.ips.push_back({hw(Ip::kGc), 0, v.gc[0], v.gc[1], v.gc[2], 0, kGcBases});
  if (v.with_nbio) die.ips.push_back({hw(Ip::kNbio), 0, v.nbio[0], v.nbio[1], v.nbio[2], 0, kNbioBases});
  die.ips.push_back({hw(Ip::kMmhub), 0, v.mmhub[0], v.mmhub[1], v.mmhub[2], 0, kMmhubBases});
  die.ips.push_back({hw(Ip::kMp0), 0, 13, 0, 0, 0, kMp0Bases});
  die.ips.push_back({hw(Ip::kMp1), 0, 13, 0, 0, 0, kMp1Bases});
  if (v.dce[0] != 0) die.ips.push_back({hw(Ip::kDce), 0, v.dce[0], v.dce[1], v.dce[2], 0, v.dce_bases});
  b.dies.push_back(die);
  return b.build();
}

}  // namespace navi3xtest
