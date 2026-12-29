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

// Made-up Navi 1x firmware files for the host tests (Navi1x.md section 8, FirmwarePspSmu.md 8.2 to 8.5): the common header with its
// extensions, CP v1, RLC v2.1 with the Navi 10 list layout of Navi1x.RlcAutoload.md 5 and v2.0, a PSP v1.1 container, a TA container,
// the full set of a discrete chip under its linux-firmware names, and a memory firmware source over them.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"

namespace navi1x_fw_test {

using namespace hardware::amd_navi1x;
using hardware::driver::MemoryFirmwareSource;

using Bytes = std::vector<uint8_t>;

inline void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
inline void put16(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 2) b.resize(at + 2, 0);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A file: the 32-byte common header, `ext` dwords after it, the payload at 256, then `tail`.
inline Bytes make_file(uint16_t major, uint16_t minor, uint32_t version, const std::vector<uint32_t>& ext, size_t payload_bytes, uint8_t fill,
                const Bytes& tail = {}) {
  Bytes b(256 + payload_bytes, fill);
  for (size_t i = 0; i < 256; ++i) b[i] = 0;
  put32(b, 4, static_cast<uint32_t>(32 + 4 * ext.size()));
  put16(b, 8, major);
  put16(b, 10, minor);
  put16(b, 12, 10);
  put16(b, 14, 1);
  put32(b, 16, version);
  put32(b, 20, static_cast<uint32_t>(payload_bytes));
  put32(b, 24, 256);
  for (size_t i = 0; i < ext.size(); ++i) put32(b, 32 + 4 * i, ext[i]);
  b.insert(b.end(), tail.begin(), tail.end());
  put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

// CP v1: feature version, jt_offset, jt_size (dwords inside the payload).
inline Bytes cp_file(uint32_t version, uint32_t feature, uint32_t payload_bytes, uint32_t jt_offset, uint32_t jt_size, uint8_t fill) {
  return make_file(1, 0, version, {feature, jt_offset, jt_size}, payload_bytes, fill);
}

// RLC v2.1 with the Navi 10 layout of Navi1x.RlcAutoload.md 5.
inline Bytes rlc_file_v21(uint32_t srm_bytes = 16480) {
  Bytes tail(592 + 1536 + srm_bytes);
  for (size_t i = 0; i < tail.size(); ++i) tail[i] = static_cast<uint8_t>(i < 592 ? 0xC1 : i < 592 + 1536 ? 0xC2 : 0xC3);
  std::vector<uint32_t> ext(31, 0);
  ext[0] = 7;                    // feature version
  ext[6] = 95; ext[7] = 96; ext[8] = 182; ext[9] = 203;   // restore-list size, format start, separate start, starting offsets
  ext[19] = 0x11; ext[20] = 0x12; ext[21] = 592; ext[22] = 25344;     // CNTL
  ext[23] = 0x21; ext[24] = 0x22; ext[25] = 1536; ext[26] = 25936;    // GPM
  ext[27] = 0x31; ext[28] = 0x32; ext[29] = srm_bytes; ext[30] = 27472;   // SRM
  return make_file(2, 1, 0x80, ext, 25088, 0xAA, tail);
}

inline Bytes rlc_file_v20() {
  std::vector<uint32_t> ext(18, 0);
  ext[0] = 3;
  return make_file(2, 0, 0xD, ext, 4096, 0xAB);
}

inline Bytes common_file(uint32_t version, size_t bytes, uint8_t fill) { return make_file(1, 0, version, {0, 0, 0, 0}, bytes, fill); }

// A PSP v1.1 container: sOS at payload offset 0x100 (system driver before it), TOC, KDB.
inline Bytes sos_file() {
  return make_file(1, 1, 0x00210000, {5, 0x00210017, 0x100, 0x200, 1, 0x300, 0x100, 2, 0x400, 0x40}, 0x500, 0x5A);
}

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> bytes;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const std::string& name, Bytes b) {
    names.push_back(name);
    bytes.push_back(std::move(b));
  }
  void erase(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i] == name) {
        names.erase(names.begin() + i);
        bytes.erase(bytes.begin() + i);
        return;
      }
    }
  }
  Bytes* find(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) if (names[i] == name) return &bytes[i];
    return nullptr;
  }
  MemoryFirmwareSource source() {
    images.clear();
    for (size_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(bytes[i].data(), bytes[i].size())});
    }
    return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

// Every image of a discrete chip, named with `prefix` and `cp_suffix` ("" or "_wks").
inline Files discrete_files(const std::string& prefix, const std::string& cp_suffix) {
  Files f;
  const std::string p = "amdgpu/" + prefix;
  f.add(p + "_sos.bin", sos_file());
  f.add(p + "_asd.bin", common_file(0x21000088, 0x800, 0xA5));
  f.add(p + "_smc.bin", make_file(2, 0, 0x002A3B00, {0x20000, 0, 0}, 0x3000, 0x5C));
  f.add(p + "_pfp" + cp_suffix + ".bin", cp_file(0x8A, 33, 0x2000, 0x700, 0x40, 0x11));
  f.add(p + "_me" + cp_suffix + ".bin", cp_file(0x5C, 32, 0x2000, 0x700, 0x40, 0x22));
  f.add(p + "_ce" + cp_suffix + ".bin", cp_file(0x25, 30, 0x1000, 0x300, 0x40, 0x33));
  f.add(p + "_mec" + cp_suffix + ".bin", cp_file(0x91, 34, 0x3000, 0xB00, 0x100, 0x44));   // jump table: the last 1 KiB
  f.add(p + "_mec2" + cp_suffix + ".bin", cp_file(0x91, 34, 0x3000, 0xB00, 0x100, 0x45));
  f.add(p + "_rlc.bin", rlc_file_v21());
  f.add(p + "_sdma.bin", common_file(0x23, 0x1800, 0x66));
  f.add(p + "_sdma1.bin", common_file(0x24, 0x1800, 0x67));
  f.add(p + "_vcn.bin", common_file(0x0210E000, 0x4000, 0x77));
  f.add(p + "_ta.bin", make_file(1, 0, 0, {1, 0, 0x10, 2, 0x10, 0x10, 3, 0, 0x10, 4, 0x10, 0x10, 5, 0x20, 0x10}, 0x40, 0x7A));
  return f;
}

inline FirmwareRequest request(Chip chip, uint16_t device, uint8_t revision = 0xC1, bool vf = false) {
  FirmwareRequest r;
  r.chip = &chip_info(chip);
  r.device = device;
  r.pci_revision = revision;
  r.virtual_function = vf;
  return r;
}

}  // namespace navi1x_fw_test
