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

// Host tests only: builds PowerVR Rogue firmware files the way docs/Hardware/Imagination/PowerVrRogue.md section 8 describes them, written from the
// document and independent of the driver's parser: a processor image (an ELF32 file or a META LDR stream, both built here), the device-information
// block (four 64-bit counts, the BRN / ERN / feature masks, the values) and the last 4 KiB block (the 48-byte information header and the layout table).
//
// Assumptions of this builder (the document leaves them open; the real images were never available here):
// - The device-information block's size is exactly what its counts need (32 + 8 x words).
// - A META LDR level-2 block's length counts its 4-byte header and a 2-byte trailer: length - 6 data bytes.
// - ELF program headers are 32 bytes and follow the 52-byte ELF header.
#pragma once
#include <stdint.h>
#include <array>
#include <string.h>
#include <vector>

namespace pvrtest {

inline void put16(std::vector<uint8_t>& out, size_t at, uint16_t v) {
  if (out.size() < at + 2) out.resize(at + 2);
  out[at] = uint8_t(v), out[at + 1] = uint8_t(v >> 8);
}
inline void put32(std::vector<uint8_t>& out, size_t at, uint32_t v) {
  if (out.size() < at + 4) out.resize(at + 4);
  for (int i = 0; i < 4; ++i) out[at + i] = uint8_t(v >> (8 * i));
}
inline void put64(std::vector<uint8_t>& out, size_t at, uint64_t v) {
  if (out.size() < at + 8) out.resize(at + 8);
  for (int i = 0; i < 8; ++i) out[at + i] = uint8_t(v >> (8 * i));
}
inline uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline uint64_t get64(const uint8_t* p) { return uint64_t(get32(p)) | uint64_t(get32(p + 4)) << 32; }

struct Layout {
  uint32_t id, type, base, max_size, alloc_size, alloc_offset;
};

// The device-information block: bits by index, values for the set valued features in increasing bit order.
struct DeviceInfoBlock {
  std::vector<uint32_t> brns, erns;
  std::vector<std::pair<uint32_t, uint64_t>> features;   // (bit, value); value ignored for unvalued features
  uint32_t brn_words = 1, ern_words = 1, feature_words = 2;
  int32_t drop_values = 0;                                // write this many fewer values than needed

  std::vector<uint8_t> build(const bool* valued) const {
    std::vector<uint64_t> brn(brn_words), ern(ern_words), feat(feature_words);
    for (uint32_t b : brns) brn[b / 64] |= uint64_t(1) << (b % 64);
    for (uint32_t e : erns) ern[e / 64] |= uint64_t(1) << (e % 64);
    std::vector<std::pair<uint32_t, uint64_t>> sorted = features;
    for (size_t i = 0; i < sorted.size(); ++i)
      for (size_t j = i + 1; j < sorted.size(); ++j)
        if (sorted[j].first < sorted[i].first) std::swap(sorted[i], sorted[j]);
    std::vector<uint64_t> values;
    for (auto& [bit, value] : sorted) {
      feat[bit / 64] |= uint64_t(1) << (bit % 64);
      if (bit < 71 && valued[bit]) values.push_back(value);
    }
    for (int32_t i = 0; i < drop_values && !values.empty(); ++i) values.pop_back();
    std::vector<uint8_t> out;
    put64(out, 0, brn.size());
    put64(out, 8, ern.size());
    put64(out, 16, feat.size());
    put64(out, 24, values.size());
    size_t at = 32;
    for (auto* list : {&brn, &ern, &feat, &values})
      for (uint64_t w : *list) put64(out, at, w), at += 8;
    return out;
  }
};

// The features of section 8 that carry a value, by bit (the builder's own copy of the list).
inline const bool* valued_features() {
  static bool table[71] = {};
  static const int kValued[] = {1, 3, 9, 10, 11, 12, 13, 14, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31, 36, 42, 43, 44, 46, 51, 52, 57, 60, 63, 66, 67, 68};
  for (int b : kValued) table[b] = true;
  return table;
}

struct FirmwareFile {
  std::vector<uint8_t> processor_image;
  std::vector<uint8_t> device_info;
  std::vector<Layout> layout;
  uint64_t bvnc = 0;
  uint32_t info_version = 3, header_len = 48, entry_size = 24, flags = 1;
  uint16_t major = 1, minor = 1;
  uint32_t build = 6976702;
  int64_t layout_count_override = -1;

  std::vector<uint8_t> build_file() const {
    std::vector<uint8_t> out = processor_image;
    // Room so that device info + last block land on a 4 KiB boundary: pad the processor image.
    const size_t used = out.size() + device_info.size();
    const size_t padded = (used + 4095) / 4096 * 4096;
    out.resize(padded - device_info.size(), 0);
    out.insert(out.end(), device_info.begin(), device_info.end());
    const size_t last = out.size();
    out.resize(last + 4096, 0);
    put32(out, last + 0x00, info_version);
    put32(out, last + 0x04, header_len);
    put32(out, last + 0x08, layout_count_override >= 0 ? uint32_t(layout_count_override) : uint32_t(layout.size()));
    put32(out, last + 0x0C, entry_size);
    put64(out, last + 0x10, bvnc);
    put32(out, last + 0x18, 4096);
    put32(out, last + 0x1C, flags);
    put16(out, last + 0x20, major);
    put16(out, last + 0x22, minor);
    put32(out, last + 0x24, build);
    put32(out, last + 0x28, uint32_t(device_info.size()));
    size_t at = last + header_len;
    for (const Layout& e : layout) {
      put32(out, at, e.id), put32(out, at + 4, e.type), put32(out, at + 8, e.base), put32(out, at + 12, e.max_size);
      put32(out, at + 16, e.alloc_size), put32(out, at + 20, e.alloc_offset);
      at += 24;
    }
    return out;
  }
};

// An ELF32 little-endian image with the given PT_LOAD segments (and optionally other segment types).
struct ElfSegment {
  uint32_t type, vaddr, memsz;
  std::vector<uint8_t> bytes;
};
inline std::vector<uint8_t> build_elf(const std::vector<ElfSegment>& segments) {
  std::vector<uint8_t> out(52, 0);
  out[0] = 0x7F, out[1] = 'E', out[2] = 'L', out[3] = 'F', out[4] = 1, out[5] = 1, out[6] = 1;
  put16(out, 16, 2);        // ET_EXEC
  put16(out, 18, 243);      // EM_RISCV (the loader does not look)
  put32(out, 20, 1);
  put32(out, 28, 52);       // e_phoff
  put16(out, 40, 52);
  put16(out, 42, 32);       // e_phentsize
  put16(out, 44, uint16_t(segments.size()));
  size_t data = 52 + 32 * segments.size();
  out.resize(data, 0);
  for (size_t i = 0; i < segments.size(); ++i) {
    const ElfSegment& s = segments[i];
    const size_t ph = 52 + 32 * i;
    put32(out, ph + 0, s.type);
    put32(out, ph + 4, uint32_t(out.size()));
    put32(out, ph + 8, s.vaddr);
    put32(out, ph + 12, s.vaddr);
    put32(out, ph + 16, uint32_t(s.bytes.size()));
    put32(out, ph + 20, s.memsz);
    out.insert(out.end(), s.bytes.begin(), s.bytes.end());
  }
  return out;
}

// A META LDR stream: a 16-byte block header, then level-1 blocks chained by `next`, level-2 blocks after them.
struct LdrBuilder {
  struct Block {
    uint16_t cmd;
    uint32_t data[4];
    std::vector<uint8_t> level2;   // for LOADMEM / CONFIG: the level-2 data (the builder adds tag, length and trailer)
  };
  std::vector<Block> blocks;
  bool loop = false;   // make the last block point back to the first

  void load_mem(uint32_t address, std::vector<uint8_t> bytes) { blocks.push_back({0, {address, 0, 0, 0}, std::move(bytes)}); }
  void zero_mem(uint32_t address, uint32_t bytes) { blocks.push_back({4, {address, bytes, 0, 0}, {}}); }
  void config(const std::vector<std::array<uint32_t, 3>>& entries) {
    std::vector<uint8_t> list;
    for (auto& e : entries)
      for (uint32_t w : e) put32(list, list.size(), w);
    blocks.push_back({5, {0, 0, 0, 0}, list});
  }
  void command(uint16_t cmd) { blocks.push_back({cmd, {0, 0, 0, 0}, {}}); }

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> out(16, 0);
    const size_t first = 16;
    put32(out, 8, uint32_t(first));   // sl_data
    // Level-1 blocks first, level-2 blocks after all of them.
    size_t level2_at = first + 24 * blocks.size();
    std::vector<uint8_t> tail;
    for (size_t i = 0; i < blocks.size(); ++i) {
      const Block& b = blocks[i];
      const size_t at = first + 24 * i;
      put16(out, at, b.cmd);
      put16(out, at + 2, 24);
      const uint32_t next = i + 1 < blocks.size() ? uint32_t(first + 24 * (i + 1)) : (loop ? uint32_t(first) : 0xFFFFFFFFu);
      put32(out, at + 4, next);
      uint32_t data[4] = {b.data[0], b.data[1], b.data[2], b.data[3]};
      if ((b.cmd & 0xF) == 0 || (b.cmd & 0xF) == 5) {
        const uint32_t l2 = uint32_t(level2_at + tail.size());
        if ((b.cmd & 0xF) == 0) data[1] = l2;
        else data[0] = l2;
        const size_t base = tail.size();
        put16(tail, base, 0x1234);
        put16(tail, base + 2, uint16_t(b.level2.size() + 6));
        tail.insert(tail.end(), b.level2.begin(), b.level2.end());
        tail.push_back(0), tail.push_back(0);   // trailer (CRC)
      }
      for (int w = 0; w < 4; ++w) put32(out, at + 8 + 4 * w, data[w]);
    }
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  }
};

}  // namespace pvrtest
