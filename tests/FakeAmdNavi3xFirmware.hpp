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

// Made-up GC 11 firmware files for the host tests of AmdNavi3xFirmwareSet and the bring-up, in the layouts of FirmwarePspSmu.md 8.2 to
// 8.5 and Navi3x.md 8 (the common header, gfx v2 for the RS64 CP, rlc v2.4, imu v1, mes v1, sdma v2, a v1.0 PSP container with the
// system driver and the sOS, a `_toc` that is only a common header and its payload, smc v2), and a firmware folder that answers by the
// end of the file name and records every name asked for.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"

namespace navi3xtest {

inline void put32(std::vector<uint8_t>& b, size_t at, uint32_t value) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
inline void put16(std::vector<uint8_t>& b, size_t at, uint16_t value) {
  if (b.size() < at + 2) b.resize(at + 2);
  b[at] = static_cast<uint8_t>(value);
  b[at + 1] = static_cast<uint8_t>(value >> 8);
}

// A file of `total` bytes with the common header (header version, payload [payload, payload + ucode_bytes)), the payload filled with `fill`.
inline std::vector<uint8_t> fw_common(uint32_t total, uint16_t major, uint16_t minor, uint32_t payload, uint32_t ucode_bytes,
                                      uint8_t fill = 0x5A) {
  std::vector<uint8_t> b(total, 0);
  put32(b, 0x00, total);
  put32(b, 0x04, 0x40);
  put16(b, 0x08, major);
  put16(b, 0x0A, minor);
  put16(b, 0x0C, 11);
  put32(b, 0x10, 0x123);
  put32(b, 0x14, ucode_bytes);
  put32(b, 0x18, payload);
  for (uint32_t i = payload; i < payload + ucode_bytes && i < total; ++i) b[i] = fill;
  return b;
}

// gfx v2 (RS64 PFP / ME / MEC): code at 0x100, data after it.
inline std::vector<uint8_t> fw_gfx_v2(uint8_t fill) {
  std::vector<uint8_t> b = fw_common(0x400, 2, 0, 0x100, 0x200, fill);
  put32(b, 0x20, 0x31);     // feature version
  put32(b, 0x24, 0x200);    // ucode size
  put32(b, 0x28, 0x100);    // ucode offset
  put32(b, 0x2C, 0x100);    // data size
  put32(b, 0x30, 0x300);    // data offset
  put32(b, 0x34, 0x1000);   // start address low
  put32(b, 0x38, 0);
  for (uint32_t i = 0x300; i < 0x400; ++i) b[i] = static_cast<uint8_t>(fill + 1);
  return b;
}

// mes v1: code at 0x100, data after it.
inline std::vector<uint8_t> fw_mes_v1(uint8_t fill) {
  std::vector<uint8_t> b = fw_common(0x400, 1, 0, 0x100, 0x200, fill);
  put32(b, 0x20, 0x70);     // ucode version
  put32(b, 0x24, 0x200);
  put32(b, 0x28, 0x100);
  put32(b, 0x2C, 0x71);     // data version
  put32(b, 0x30, 0x100);
  put32(b, 0x34, 0x300);
  put32(b, 0x38, 0x2000);
  put32(b, 0x3C, 0);
  for (uint32_t i = 0x300; i < 0x400; ++i) b[i] = static_cast<uint8_t>(fill + 1);
  return b;
}

// rlc v2.4: every part placed after the header, each word at 0x20 + 4 x its position in the header.
inline std::vector<uint8_t> fw_rlc_v2_4() {
  std::vector<uint8_t> b = fw_common(0x1C0, 2, 4, 0x100, 0x40, 0x51);
  auto word = [&b](uint32_t index, uint32_t value) { put32(b, 0x20 + 4 * index, value); };
  word(0, 0x11);
  word(1, 0x2), word(2, 0x3);
  word(6, 95), word(7, 96), word(8, 182), word(9, 203);
  word(10, 8), word(11, 0x1B0);
  word(18, 0x77);
  word(19, 1), word(20, 2), word(21, 6), word(22, 0x188);
  word(23, 3), word(24, 4), word(25, 4), word(26, 0x190);
  word(27, 5), word(28, 6), word(29, 4), word(30, 0x194);
  word(31, 0x20), word(32, 0x140), word(33, 0x10), word(34, 0x160);
  word(35, 7), word(36, 8), word(37, 0x10), word(38, 0x170);
  word(39, 9), word(40, 10), word(41, 8), word(42, 0x180);
  word(43, 4), word(44, 0x198);
  for (uint32_t se = 0; se < 4; ++se) word(45 + 2 * se, 4), word(46 + 2 * se, 0x19C + 4 * se);
  return b;
}

inline std::vector<uint8_t> fw_imu_v1() {
  std::vector<uint8_t> b = fw_common(0x100 + 0x40 + 0x20, 1, 0, 0x100, 0x60, 0x61);
  put32(b, 0x20, 0x40);
  put32(b, 0x24, 0x100);
  put32(b, 0x28, 0x20);
  put32(b, 0x2C, 0x140);
  return b;
}

inline std::vector<uint8_t> fw_sdma_v2() {
  std::vector<uint8_t> b = fw_common(0x300, 2, 0, 0x100, 0x100, 0x71);
  put32(b, 0x20, 0x5);
  put32(b, 0x24, 0x80);
  put32(b, 0x28, 0x70);
  put32(b, 0x2C, 0x10);
  put32(b, 0x30, 0x200);
  put32(b, 0x34, 0x60);
  put32(b, 0x38, 0x50);
  put32(b, 0x3C, 0x10);
  for (uint32_t i = 0x200; i < 0x260; ++i) b[i] = 0x72;
  return b;
}

// A v1.0 PSP container: the payload at 0x100 is the system driver (0x200 bytes) and then the sOS (0x300 bytes).
inline std::vector<uint8_t> fw_psp_sos_v1() {
  std::vector<uint8_t> b = fw_common(0x600, 1, 0, 0x100, 0x500, 0x81);
  put32(b, 0x20, 0x9);       // feature version
  put32(b, 0x24, 0x230017);  // sOS version
  put32(b, 0x28, 0x200);     // sOS offset in the payload (the system driver's size)
  put32(b, 0x2C, 0x300);     // sOS size
  for (uint32_t i = 0x300; i < 0x600; ++i) b[i] = 0x82;
  return b;
}

// An APU `_toc` file: a common header whose payload is the table of contents.
inline std::vector<uint8_t> fw_toc() { return fw_common(0x200, 1, 0, 0x100, 0x100, 0x91); }

// smc v2.0: the PMFW image as the payload, the start address after the common header.
inline std::vector<uint8_t> fw_smc_v2() {
  std::vector<uint8_t> b = fw_common(0x1200, 2, 0, 0x100, 0x1100, 0xA5);
  put32(b, 0x20, 0x00400000);
  return b;
}

// A firmware folder: a file is found when its name ends with one of the keys (the longest key wins), and every name asked is recorded.
class FakeNavi3xFirmwareFolder final : public hardware::driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    std::lock_guard<std::mutex> guard(mutex_);
    const std::string n(name.data(), name.size());
    asked.push_back(n);
    const std::vector<uint8_t>* best = nullptr;
    size_t best_length = 0;
    for (const auto& [key, bytes] : files) {
      if (key.size() <= n.size() && n.compare(n.size() - key.size(), key.size(), key) == 0 && key.size() > best_length) {
        best = &bytes;
        best_length = key.size();
      }
    }
    if (!best || best->empty()) return false;
    out.clear();
    return out.append(ConstByteView(best->data(), best->size()));
  }
  bool was_asked(const std::string& name) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const std::string& a : asked) {
      if (a == name) return true;
    }
    return false;
  }
  // Every file of a GC 11 part loaded by the PSP: `discrete` adds the `_sos` container and the SMU image, else the APU `_toc`.
  void fill_gc11(bool discrete) {
    files["_pfp.bin"] = fw_gfx_v2(0x11);
    files["_me.bin"] = fw_gfx_v2(0x21);
    files["_mec.bin"] = fw_gfx_v2(0x31);
    files["_rlc.bin"] = fw_rlc_v2_4();
    files["_imu.bin"] = fw_imu_v1();
    files["_mes_2.bin"] = fw_mes_v1(0x41);
    files["_mes1.bin"] = fw_mes_v1(0x43);
    for (const char* sdma : {"sdma_6_0_0.bin", "sdma_6_0_1.bin", "sdma_6_0_2.bin", "sdma_6_0_3.bin", "sdma_6_1_0.bin", "sdma_6_1_1.bin",
                             "sdma_6_1_2.bin", "sdma_6_1_3.bin"}) {
      files[sdma] = fw_sdma_v2();
    }
    if (discrete) {
      files["_sos.bin"] = fw_psp_sos_v1();
      for (const char* smu : {"smu_13_0_0.bin", "smu_13_0_7.bin", "smu_13_0_10.bin"}) files[smu] = fw_smc_v2();
    } else {
      files["_toc.bin"] = fw_toc();
    }
  }

  std::map<std::string, std::vector<uint8_t>> files;
  std::vector<std::string> asked;

 private:
  std::mutex mutex_;
};

}  // namespace navi3xtest
