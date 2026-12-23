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

// Host tests only: builds IP discovery binaries byte by byte from the structure tables of docs/Hardware/AMD/AmdgpuCore.IpBlocks.md, written
// from the document and not from the parser (AmdCoreDiscovery.cpp), so that a test compares two readings of the document.
//
// Assumptions of this builder (each one a reading of the document, not of a real binary):
//   - Tables are placed one after the other, each 8-byte aligned, after the binary header; die headers follow the IP discovery header,
//     and ip_discovery_header.size covers the header and every die.
//   - binary_size is the length of the whole binary; binary_checksum is the byte sum from byte 10 to the end.
//   - Each table's table_info.checksum is the byte sum over the size its own header states (136 bytes for the harvest table).
//   - A version 2 header has num_tables at 0x0C and its list at 0x10; a version 1 header has 7 list entries at 0x0C.
#pragma once
#include <stdint.h>
#include <vector>

namespace amdcoretest {

class DiscoveryBuilder {
 public:
  struct Ip {
    uint16_t hw_id = 0;
    uint8_t instance = 0;
    uint8_t major = 0, minor = 0, revision = 0;
    uint8_t last = 0;   // harvest nibble (header version <= 2) or variant << 4 | sub-revision
    std::vector<uint64_t> bases;
  };
  struct Die {
    uint16_t id = 0;
    std::vector<Ip> ips;
  };

  uint16_t version_major = 1, version_minor = 0;
  uint16_t ip_header_version = 3;
  bool base_addr_64 = false;   // with ip_header_version 4
  std::vector<Die> dies;
  std::vector<uint8_t> gc;        // whole GC table (header included) or empty
  bool harvest = false;
  std::vector<std::pair<uint16_t, uint8_t>> harvest_list;
  std::vector<uint8_t> vcn, mall, nps, reserved;

  static void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    if (b.size() < at + 2) b.resize(at + 2);
    b[at] = static_cast<uint8_t>(v), b[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  static void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    put16(b, at, static_cast<uint16_t>(v));
    put16(b, at + 2, static_cast<uint16_t>(v >> 16));
  }
  static void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) {
    put32(b, at, static_cast<uint32_t>(v));
    put32(b, at + 4, static_cast<uint32_t>(v >> 32));
  }
  static uint16_t sum(const std::vector<uint8_t>& b, size_t at, size_t n) {
    uint32_t s = 0;
    for (size_t i = 0; i < n; ++i) s += b[at + i];
    return static_cast<uint16_t>(s);
  }

  // A GC table of version major.minor with `fields` written at their offsets (table_id, version and size filled in).
  static std::vector<uint8_t> gc_table(uint16_t major, uint16_t minor, uint32_t size, std::vector<std::pair<uint32_t, uint32_t>> fields) {
    std::vector<uint8_t> t(size, 0);
    put32(t, 0, 0x4347);
    put16(t, 4, major);
    put16(t, 6, minor);
    put32(t, 8, size);
    for (auto& [offset, value] : fields) put32(t, offset, value);
    return t;
  }
  static std::vector<uint8_t> vcn_table(std::vector<std::pair<uint32_t, uint32_t>> instances) {
    std::vector<uint8_t> t(96, 0);
    put32(t, 0, 0x004E4356);
    put16(t, 4, 1);
    put32(t, 8, 96);
    put32(t, 0x0C, static_cast<uint32_t>(instances.size()));
    for (size_t i = 0; i < instances.size(); ++i) put32(t, 0x10 + 16 * i, instances[i].first), put32(t, 0x14 + 16 * i, instances[i].second);
    return t;
  }

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> b;
    const size_t header = version_major == 2 ? 16 + 8 * 7 : 68;
    b.resize(header, 0);
    size_t at = (header + 7) & ~size_t{7};
    struct Placed {
      size_t offset = 0, size = 0;
    } placed[7];
    // IP discovery table.
    {
      const size_t start = at;
      b.resize(start + 80, 0);
      put32(b, start, 0x53445049);
      put16(b, start + 4, ip_header_version);
      put32(b, start + 8, 0);
      put16(b, start + 0x0C, static_cast<uint16_t>(dies.size()));
      b[start + 0x4E] = base_addr_64 ? 1 : 0;
      size_t cursor = start + 80;
      for (size_t d = 0; d < dies.size(); ++d) {
        put16(b, start + 0x0E + 4 * d, dies[d].id);
        put16(b, start + 0x0E + 4 * d + 2, static_cast<uint16_t>(cursor));
        put16(b, cursor, dies[d].id);
        put16(b, cursor + 2, static_cast<uint16_t>(dies[d].ips.size()));
        cursor += 4;
        for (const Ip& ip : dies[d].ips) {
          put16(b, cursor, ip.hw_id);
          b.resize(cursor + 8, 0);
          b[cursor + 2] = ip.instance;
          b[cursor + 3] = static_cast<uint8_t>(ip.bases.size());
          b[cursor + 4] = ip.major, b[cursor + 5] = ip.minor, b[cursor + 6] = ip.revision, b[cursor + 7] = ip.last;
          cursor += 8;
          for (uint64_t base : ip.bases) {
            if (base_addr_64) put64(b, cursor, base), cursor += 8;
            else put32(b, cursor, static_cast<uint32_t>(base)), cursor += 4;
          }
        }
      }
      put16(b, start + 6, static_cast<uint16_t>(cursor - start));
      placed[0] = {start, cursor - start};
      at = (cursor + 7) & ~size_t{7};
    }
    auto place = [&](int index, const std::vector<uint8_t>& table) {
      if (table.empty()) return;
      b.resize(at + table.size(), 0);
      for (size_t i = 0; i < table.size(); ++i) b[at + i] = table[i];
      placed[index] = {at, table.size()};
      at = (at + table.size() + 7) & ~size_t{7};
    };
    place(1, gc);
    if (harvest) {
      std::vector<uint8_t> h(136, 0);
      put32(h, 0, 0x56524148);
      put32(h, 4, 1);
      for (size_t i = 0; i < harvest_list.size() && i < 32; ++i) put16(h, 8 + 4 * i, harvest_list[i].first), h[10 + 4 * i] = harvest_list[i].second;
      place(2, h);
    }
    place(3, vcn);
    place(4, mall);
    place(5, nps);
    place(6, reserved);
    b.resize(at, 0);
    put32(b, 0, 0x28211407);
    put16(b, 4, version_major);
    put16(b, 6, version_minor);
    put16(b, 10, static_cast<uint16_t>(b.size()));
    const size_t list = version_major == 2 ? 0x10 : 0x0C;
    if (version_major == 2) put16(b, 0x0C, 7);
    for (int t = 0; t < 7; ++t) {
      if (placed[t].size == 0) continue;
      put16(b, list + 8 * t, static_cast<uint16_t>(placed[t].offset));
      put16(b, list + 8 * t + 2, sum(b, placed[t].offset, placed[t].size));
      put16(b, list + 8 * t + 4, static_cast<uint16_t>(placed[t].size));
    }
    put16(b, 8, sum(b, 10, b.size() - 10));
    return b;
  }
};

}  // namespace amdcoretest
