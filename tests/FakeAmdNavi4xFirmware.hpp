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

// Host tests only: made-up Navi 4x firmware files built byte by byte from the layouts of docs/Hardware/AMD/Navi4x.md 8.1 and
// FirmwarePspSmu.md 8.2-8.5, 8.8 (RS64, MES, IMU, SDMA, RLC v2.x, SMC, the PSP `_sos` container v2.0, the 14.0.5 TOC file), and a
// firmware source that serves them by name.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Utility/ArrayView.hpp"

namespace drivertest {

struct Navi4xFileBuilder {
  std::vector<uint8_t> bytes;
  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void u16(uint16_t v) {
    bytes.push_back(static_cast<uint8_t>(v));
    bytes.push_back(static_cast<uint8_t>(v >> 8));
  }
  void set32(size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void common(uint16_t major, uint16_t minor, uint32_t ucode_version, uint32_t ucode_size, uint32_t ucode_offset) {
    u32(0);
    u32(0x100);
    u16(major);
    u16(minor);
    u16(12);
    u16(0);
    u32(ucode_version);
    u32(ucode_size);
    u32(ucode_offset);
    u32(0xC0FFEE);
  }
  void pad_to(size_t size) {
    while (bytes.size() < size) bytes.push_back(0);
  }
  void pattern(size_t at, size_t count, uint8_t seed) {
    pad_to(at + count);
    for (size_t i = 0; i < count; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  std::vector<uint8_t> finish() {
    set32(0, static_cast<uint32_t>(bytes.size()));
    return bytes;
  }
};

// Graphics v2.0: code 0x40 bytes at 0x100 (seed), data 0x20 bytes at 0x140 (seed + 0x80).
inline std::vector<uint8_t> navi4x_rs64_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(2, 0, 0x1234, 0x40, 0x100);
  for (uint32_t v : {77u, 0x40u, 0x100u, 0x20u, 0x140u, 0x3000u, 0x1u}) b.u32(v);
  b.pattern(0x100, 0x40, seed);
  b.pattern(0x140, 0x20, static_cast<uint8_t>(seed + 0x80));
  return b.finish();
}

// MES v1.0: code 0x40 at 0x100, data 0x30 at 0x140.
inline std::vector<uint8_t> navi4x_mes_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(1, 0, 0x55, 0x40, 0x100);
  for (uint32_t v : {0x8Du, 0x40u, 0x100u, 0x8Eu, 0x30u, 0x140u, 0x4000u, 0x2u, 0x8000u, 0x3u}) b.u32(v);
  b.pattern(0x100, 0x40, seed);
  b.pattern(0x140, 0x30, static_cast<uint8_t>(seed + 0x80));
  return b.finish();
}

// IMU v1.0: IRAM 0x40 at the common offset 0x100, DRAM 0x20 right after.
inline std::vector<uint8_t> navi4x_imu_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(1, 0, 0xABCD, 0x60, 0x100);
  for (uint32_t v : {0x40u, 0xDEADu, 0x20u, 0xBEEFu}) b.u32(v);
  b.pattern(0x100, 0x60, seed);
  return b.finish();
}

// SDMA v3.0: code 0x80 at 0x100.
inline std::vector<uint8_t> navi4x_sdma_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(3, 0, 0x7966358, 0x80, 0x100);
  for (uint32_t v : {9u, 0x100u, 0x80u}) b.u32(v);
  b.pattern(0x100, 0x80, seed);
  return b.finish();
}

// RLC v2.minor: payload 0x40 at 0x200; v2.1 cntl 0x10 at 0x260, gpm 0x8 at 0x270, srm absent; v2.2 IRAM 0x20 at 0x280, DRAM 0x10 at
// 0x2A0.
inline std::vector<uint8_t> navi4x_rlc_file(uint16_t minor, uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(2, minor, 0x99, 0x40, 0x200);
  for (uint32_t v : {11u, 0x10u, 0x8u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u, 0x80u, 0x10u, 0x240u, 0x8u, 0x250u, 0u, 0u, 0x4u, 0x258u}) {
    b.u32(v);
  }
  if (minor >= 1) {
    for (uint32_t v : {0x33u, 1u, 2u, 0x10u, 0x260u, 3u, 4u, 0x8u, 0x270u, 5u, 6u, 0u, 0u}) b.u32(v);
  }
  if (minor >= 2) {
    for (uint32_t v : {0x20u, 0x280u, 0x10u, 0x2A0u}) b.u32(v);
  }
  b.pattern(0x200, 0x40, seed);
  b.pattern(0x240, 0x80, static_cast<uint8_t>(seed + 0x40));
  return b.finish();
}

// SMC v2.0 (8.8): payload 0x100 at 0x100, ucode_start_addr, and a power-play table of 0x20 bytes at 0x200.
inline std::vector<uint8_t> navi4x_smc_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(2, 0, 0x00685000, 0x100, 0x100);
  for (uint32_t v : {0x10000u, 0x200u, 0x20u}) b.u32(v);
  b.pattern(0x100, 0x100, seed);
  b.pattern(0x200, 0x20, static_cast<uint8_t>(seed + 0x40));
  return b.finish();
}

// A PSP `_sos` container v2.0 (8.4) with the descriptor types and sizes given (each image filled with its type number).
struct Navi4xPspImage {
  uint32_t type;   // 1 sOS, 2 system driver, 3 KDB, 4 TOC, 5 SPL, 6 RL, 7 SoC driver, ...
  uint32_t bytes;
  uint32_t version;
};
inline std::vector<uint8_t> navi4x_sos_file(const std::vector<Navi4xPspImage>& images) {
  Navi4xFileBuilder b;
  uint32_t total = 0;
  for (const Navi4xPspImage& i : images) total += (i.bytes + 15) & ~15u;
  const uint32_t payload = 0x100;
  b.common(2, 0, 0x003A0E20, total, payload);
  b.u32(static_cast<uint32_t>(images.size()));
  uint32_t offset = 0;
  for (const Navi4xPspImage& i : images) {
    b.u32(i.type);
    b.u32(i.version);
    b.u32(offset);
    b.u32(i.bytes);
    offset += (i.bytes + 15) & ~15u;
  }
  offset = 0;
  for (const Navi4xPspImage& i : images) {
    b.pad_to(payload + offset + i.bytes);
    for (uint32_t k = 0; k < i.bytes; ++k) b.bytes[payload + offset + k] = static_cast<uint8_t>(i.type);
    offset += (i.bytes + 15) & ~15u;
  }
  b.pad_to(payload + total);
  return b.finish();
}

// The 14.0.5 TOC file: a PSP firmware header v1.0 whose payload (0x40 bytes at 0x100) is the TOC.
inline std::vector<uint8_t> navi4x_psp_toc_file(uint8_t seed) {
  Navi4xFileBuilder b;
  b.common(1, 0, 0x00140005, 0x40, 0x100);
  b.pattern(0x100, 0x40, seed);
  return b.finish();
}

// The RLC autoload TOC file of 8.4 (gc_<gc>_toc.bin): a common header v1.0 and two dwords per entry (id << 25 | offset in 32-byte units;
// size in dwords << 14 | the x16 bit 12 | 2 << 3), ended by a zero pair. The entries of the backdoor tests: RLC_G, the TOC, the RLC v2.1
// lists, the LX6 images, SDMA, PFP with its two stacks, MEC with the pipe 3 stack, MES pipe 0 and its stack.
inline std::vector<uint8_t> navi4x_autoload_toc_file() {
  struct Entry {
    uint32_t id, offset_units, size_units;
    bool x16;
  };
  const Entry entries[] = {{1, 0x0000, 0x400, false}, {2, 0x0100, 0x40, false},  {3, 0x0200, 0x40, false},  {4, 0x0300, 0x40, false},
                           {7, 0x0400, 0x40, false},  {9, 0x0500, 0x40, false},  {11, 0x0600, 0x10, false}, {18, 0x0800, 0x1, true},
                           {23, 0x1000, 0x40, false}, {24, 0x1100, 0x40, false}, {20, 0x1200, 0x100, false}, {30, 0x1300, 0x40, false},
                           {16, 0x1400, 0x100, false}, {21, 0x1500, 0x40, false}};
  Navi4xFileBuilder b;
  const uint32_t count = static_cast<uint32_t>(sizeof(entries) / sizeof(entries[0]));
  const uint32_t payload = (count + 1) * 8;
  for (const uint32_t word : {32 + payload, 32u, 1u, 0u, 0x77u, payload, 32u, 0u}) b.u32(word);   // header v1.0 of 32 bytes
  for (const Entry& e : entries) {
    b.u32((e.id << 25) | (e.offset_units & 0x1FFFFFF));
    b.u32((e.size_units << 14) | (e.x16 ? 1u << 12 : 0u) | (2u << 3));
  }
  b.u32(0);
  b.u32(0);
  return b.finish();
}

class FakeNavi4xFirmwareSource final : public hardware::driver::IFirmwareSource {
 public:
  std::map<std::string, std::vector<uint8_t>> files;
  std::vector<std::string> asked;
  bool read(StringView name, ByteBuffer& out) override {
    const std::string key(name.data(), name.size());
    asked.push_back(key);
    auto found = files.find(key);
    if (found == files.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
};

}  // namespace drivertest
