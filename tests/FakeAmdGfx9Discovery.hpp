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

// Host tests only: builds an IP discovery binary (AmdgpuCore.md 7.2; the layout parse_discovery reads) for the Renoir / Green Sardine
// checks of Vega.md 18 step 1: a version-1 binary header with its table list, one IP_DISCOVERY table (header version 3) with one die,
// and the 16-bit byte-sum checksums of both, from a list of entries. renoir_entries() gives the entries 4.2 and 1.3 expect.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Discovery.hpp"

namespace amdgfx9test {

struct DiscoveryEntry {
  uint16_t hw_id = 0;
  uint8_t instance = 0;
  uint8_t major = 0, minor = 0, revision = 0;
  std::vector<uint32_t> bases;
};

inline void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = uint8_t(v);
  b[at + 1] = uint8_t(v >> 8);
}
inline void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i));
}
inline uint16_t byte_sum(const std::vector<uint8_t>& b, size_t from, size_t count) {
  uint16_t s = 0;
  for (size_t i = 0; i < count; ++i) s = uint16_t(s + b[from + i]);
  return s;
}

// The whole binary. `ip_table_at` is where the IP_DISCOVERY table starts.
inline std::vector<uint8_t> build_discovery(const std::vector<DiscoveryEntry>& entries) {
  constexpr size_t kIpTable = 0x50, kIpHeader = 80;
  std::vector<uint8_t> b(kIpTable + kIpHeader + 4, 0);
  for (const DiscoveryEntry& e : entries) b.resize(b.size() + 8 + 4 * e.bases.size(), 0);
  const size_t die = kIpTable + kIpHeader;
  put32(b, 0, hardware::amd_core::kDiscoveryBinarySignature);
  put16(b, 4, 1);   // version 1.0
  put16(b, 6, 0);
  put16(b, 10, uint16_t(b.size()));
  // IP table header.
  put32(b, kIpTable, hardware::amd_core::kDiscoveryTableSignature);
  put16(b, kIpTable + 4, 3);
  put16(b, kIpTable + 6, uint16_t(b.size() - kIpTable));
  put16(b, kIpTable + 0x0C, 1);   // one die
  put16(b, kIpTable + 0x0E, 0);   // die 0
  put16(b, kIpTable + 0x10, uint16_t(die));
  put16(b, die, 0);
  put16(b, die + 2, uint16_t(entries.size()));
  size_t at = die + 4;
  for (const DiscoveryEntry& e : entries) {
    put16(b, at, e.hw_id);
    b[at + 2] = e.instance;
    b[at + 3] = uint8_t(e.bases.size());
    b[at + 4] = e.major;
    b[at + 5] = e.minor;
    b[at + 6] = e.revision;
    at += 8;
    for (uint32_t base : e.bases) {
      put32(b, at, base);
      at += 4;
    }
  }
  // Table list entry 0: the IP table.
  put16(b, 0x0C, uint16_t(kIpTable));
  put16(b, 0x0E, byte_sum(b, kIpTable, b.size() - kIpTable));
  put16(b, 0x10, uint16_t(b.size() - kIpTable));
  put16(b, 8, byte_sum(b, 10, b.size() - 10));
  return b;
}

// Recomputes both checksums after a test changed the bytes on purpose (so that the check, not the parser, sees the change).
inline void reseal(std::vector<uint8_t>& b) {
  put16(b, 0x0E, byte_sum(b, 0x50, b.size() - 0x50));
  put16(b, 8, byte_sum(b, 10, b.size() - 10));
}

inline uint16_t hw_id_of(hardware::amd_core::Ip ip) { return hardware::amd_core::kIpHardwareId[static_cast<uint32_t>(ip)]; }

// The entries a Renoir (or Green Sardine) table has according to Vega.md 4.2 (bases) and 1.3 (versions).
inline std::vector<DiscoveryEntry> renoir_entries(hardware::amd_gfx9::Chip chip) {
  using hardware::amd_core::Ip;
  const hardware::amd_gfx9::IpVersions& v = hardware::amd_gfx9::chip_info(chip).ip;
  auto version_of = [&](Ip ip) -> uint32_t {
    switch (ip) {
      case Ip::kGc: return v.gc;
      case Ip::kSdma0: return v.sdma;
      case Ip::kMmhub: return v.mmhub;
      case Ip::kAthub: return v.athub;
      case Ip::kOsssys: return v.osssys;
      case Ip::kHdp: return v.hdp;
      case Ip::kNbio: return v.nbio;
      case Ip::kMp0: return v.mp0;
      case Ip::kMp1: return v.mp1;
      default: return 0x01000000;
    }
  };
  std::vector<DiscoveryEntry> out;
  for (const hardware::amd_gfx9::ExpectedBlock& block : hardware::amd_gfx9::renoir_expected_blocks()) {
    DiscoveryEntry e;
    e.hw_id = hw_id_of(block.ip);
    e.instance = block.instance;
    const uint32_t ver = version_of(block.ip);
    e.major = uint8_t(ver >> 24);
    e.minor = uint8_t(ver >> 16);
    e.revision = uint8_t(ver >> 8);
    e.bases.assign(block.segment, block.segment + block.segment_count);
    out.push_back(e);
  }
  return out;
}

}  // namespace amdgfx9test
