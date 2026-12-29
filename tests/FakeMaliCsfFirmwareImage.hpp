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

// A Mali CSF firmware image for host tests, written from docs/Hardware/Arm/MaliValhallCsf.md 8.2 (the container, the IFACE, CONFIG,
// TRACE_BUFFER and CORE_DUMP bodies): the section layout of the shipped v0.3 images with smaller sections, file data with a known pattern,
// a PROT section, the SHARED interface section, two CONFIG entries ("Log verbosity" with UPDATE, "WA_CFG0" without), the "fwlog" trace buffer and a
// core-dump entry. The constants below say where everything is, for the tests and for tests/FakeMaliCsfMcu.hpp.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>

namespace drivertest::mali_csf_image {

inline constexpr uint32_t kMagic = 0xC3F13A6E;
// Sections (VA start, bytes, flags), as in the table of 8.2.
inline constexpr uint32_t kDataVa = 0x0040'0000, kDataBytes = 0x1000;          // RD, cached
inline constexpr uint32_t kVarsVa = 0x0041'0000, kVarsBytes = 0x1000;          // RD, cached: the CONFIG and TRACE_BUFFER variables
inline constexpr uint32_t kAliasVa = 0x0000'0000, kAliasBytes = 0x1000;        // RD, cached: the 0x00400000 data again
inline constexpr uint32_t kCodeVa = 0x0080'0000, kCodeBytes = 0x2000;          // RD, EX, cached
inline constexpr uint32_t kBssVa = 0x0200'0000, kBssBytes = 0x4000;            // RD, WR, cached, ZERO
inline constexpr uint32_t kRoAliasVa = 0x0100'0000, kRoAliasBytes = 0x4000;    // RD, cached, ZERO
inline constexpr uint32_t kProtVa = 0x0300'0000, kProtBytes = 0x4000;          // RD, WR, cached, PROT: no data
inline constexpr uint32_t kSharedVa = 0x0400'0000;                             // RD, WR, cached coherent, SHARED, ZERO
inline constexpr uint32_t kDataFile = 0x1000;                                   // where the section data starts in the file
inline constexpr uint32_t kBssData = 0x400;                                     // bytes of file data of the bss sections
// The variables.
inline constexpr uint32_t kVerbosityVa = kVarsVa + 0x00, kWaCfgVa = kVarsVa + 0x04;
inline constexpr uint32_t kVerbosityInitial = 1, kWaCfgInitial = 0x55;
inline constexpr uint32_t kFwlogSizeVa = kVarsVa + 0x10, kFwlogInsertVa = kVarsVa + 0x14, kFwlogExtractVa = kVarsVa + 0x18;
inline constexpr uint32_t kFwlogDataVa = kVarsVa + 0x1C, kFwlogEnableVa = kVarsVa + 0x20, kFwlogEnableBits = 40;   // two enable words
inline constexpr uint32_t kCoreDumpVa = kBssVa + 0x3000;                         // inside the RD/WR bss section

// The byte the image holds at offset `i` of a section's data (a pattern that differs per section).
inline uint8_t pattern(uint32_t section_va, uint32_t i) { return static_cast<uint8_t>((section_va >> 16) * 31 + i * 7 + 3); }

struct ImageBuilder {
  std::vector<uint8_t> bytes;
  uint8_t major = 0, minor = 3;
  uint32_t shared_bytes = 0x10000;
  uint32_t core_dump_version = 0x0001;
  bool with_prot = true, with_core_dump = true;
  uint32_t fwlog_data_va = kFwlogDataVa;   // where the trace entry says the data pointer lives (outside every section: set_override fails)

  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void put32(uint64_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void entry(uint32_t type, std::vector<uint8_t> body, uint32_t extra = 0) {
    while (body.size() % 4) body.push_back(0);
    u32(type | static_cast<uint32_t>(body.size() + 4) << 8 | extra);
    bytes.insert(bytes.end(), body.begin(), body.end());
  }
  static std::vector<uint8_t> words(std::initializer_list<uint32_t> list) {
    std::vector<uint8_t> out;
    for (uint32_t v : list)
      for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return out;
  }
  static std::vector<uint8_t> named(std::vector<uint8_t> body, const char* name) {
    for (const char* c = name; *c; ++c) body.push_back(static_cast<uint8_t>(*c));
    body.push_back(0);
    return body;
  }
  void iface(uint32_t flags, uint32_t va_start, uint32_t bytes_, uint32_t data_start, uint32_t data_bytes) {
    std::vector<uint8_t> body = words({flags, va_start, va_start + bytes_, data_start, data_start + data_bytes});
    body.push_back(0);   // empty name, then the execution address (kbase's reading), unaligned
    for (int i = 0; i < 4; ++i) body.push_back(static_cast<uint8_t>(va_start >> (8 * i)));
    entry(0, body);
  }

  std::vector<uint8_t> build() {
    bytes.clear();
    u32(kMagic);
    bytes.push_back(minor);
    bytes.push_back(major);
    bytes.push_back(0);
    bytes.push_back(0);
    u32(0x01050000);
    u32(0);
    u32(0);   // size, below
    const uint32_t d = kDataFile;
    // File ranges: data 0x000..0x1000, vars 0x1000..0x1100, code 0x2000..0x4000, bss 0x4000..0x4400, shared 0x5000..0x5100 (zeros).
    iface(0x9, kDataVa, kDataBytes, d, kDataBytes);
    iface(0x9, kVarsVa, kVarsBytes, d + 0x1000, 0x100);
    iface(0x9, kAliasVa, kAliasBytes, d, kAliasBytes);
    iface(0xD, kCodeVa, kCodeBytes, d + 0x2000, kCodeBytes);
    iface(0x8000'000B, kBssVa, kBssBytes, d + 0x4000, kBssData);
    iface(0x8000'0009, kRoAliasVa, kRoAliasBytes, d + 0x4000, kBssData);
    if (with_prot) iface(0x2B, kProtVa, kProtBytes, d + 0x4400, 0);
    iface(0xC000'001B, kSharedVa, shared_bytes, d + 0x5000, 0x100);
    entry(1, named(words({kVerbosityVa, 0, 3}), "Log verbosity"), 1u << 30);
    entry(1, named(words({kWaCfgVa, 0, 0xFFFF'FFFF}), "WA_CFG0"));
    entry(3, named(words({1, kFwlogSizeVa, kFwlogInsertVa, kFwlogExtractVa, fwlog_data_va, kFwlogEnableVa, kFwlogEnableBits}), "fwlog"), 1u << 30);
    if (with_core_dump) entry(9, words({core_dump_version, kCoreDumpVa}));
    entry(6, words({d + 0x5200, 50}), 1u << 31);
    put32(0x10, static_cast<uint32_t>(bytes.size()));
    bytes.resize(d + 0x5300, 0);
    for (uint32_t i = 0; i < kDataBytes; ++i) bytes[d + i] = pattern(kDataVa, i);
    for (uint32_t i = 0; i < 0x100; ++i) bytes[d + 0x1000 + i] = 0;
    put32(d + 0x1000 + (kVerbosityVa - kVarsVa), kVerbosityInitial);
    put32(d + 0x1000 + (kWaCfgVa - kVarsVa), kWaCfgInitial);
    for (uint32_t i = 0; i < kCodeBytes; ++i) bytes[d + 0x2000 + i] = pattern(kCodeVa, i);
    for (uint32_t i = 0; i < kBssData; ++i) bytes[d + 0x4000 + i] = pattern(kBssVa, i);
    const char* info = "git_sha: 0123456789abcdef0123456789abcdef01234567";
    memcpy(&bytes[d + 0x5200], info, strlen(info) + 1);
    return bytes;
  }
};

inline std::vector<uint8_t> image() {
  ImageBuilder b;
  return b.build();
}

}  // namespace drivertest::mali_csf_image
