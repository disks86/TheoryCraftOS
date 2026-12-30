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

// Host tests only: synthetic GFX9 firmware files (docs/Hardware/AMD/Vega.md 8.1; FirmwarePspSmu.md 8.2-8.5) and a firmware source
// that serves them by the names of 8.1:
//   - the common header of 8.2 with the gfx v1.0 (CE / PFP / ME / MEC with their jump tables), RLC v2.1 (with the three restore-list
//     images at bytes 108-155, decision D38), SDMA v1.0 and SMC v1.0 extensions of 8.3;
//   - the PSP container v1.0 of 8.4 (the system driver, then the sOS at its offset) and the TA container v2.0 of 8.5 (descriptors
//     {type, version, offset, size}; types of FirmwarePspSmu.Enums.md section 14: ASD 1, RAS 3, HDCP 4, DTM 5);
//   - every payload byte is (index ^ tag), so a test can recognise which part of which file reached the PSP.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"

namespace amdgfx9test {

struct FwFile {
  std::vector<uint8_t> b;
  void put32(size_t at, uint32_t v) {
    if (b.size() < at + 4) b.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void put16(size_t at, uint16_t v) {
    if (b.size() < at + 2) b.resize(at + 2, 0);
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  void common(uint32_t header_bytes, uint16_t major, uint16_t minor, uint32_t version, uint32_t ucode_bytes, uint32_t ucode_offset) {
    put32(4, header_bytes);
    put16(8, major);
    put16(10, minor);
    put32(16, version);
    put32(20, ucode_bytes);
    put32(24, ucode_offset);
  }
  void payload(uint32_t offset, uint32_t bytes, uint8_t tag) {
    if (b.size() < offset + bytes) b.resize(offset + bytes, 0);
    for (uint32_t i = 0; i < bytes; ++i) b[offset + i] = static_cast<uint8_t>(i ^ tag);
  }
  void finish() { put32(0, static_cast<uint32_t>(b.size())); }
};

inline constexpr uint32_t kFwPayloadOffset = 256;

// gfx v1.0: `words` payload dwords with a jump table of jt_size dwords at jt_offset.
inline FwFile fw_gfx(uint32_t words, uint32_t jt_offset, uint32_t jt_size, uint8_t tag, uint32_t version, uint32_t feature = 46) {
  FwFile f;
  f.common(44, 1, 0, version, words * 4, kFwPayloadOffset);
  f.put32(32, feature);
  f.put32(36, jt_offset);
  f.put32(40, jt_size);
  f.payload(kFwPayloadOffset, words * 4, tag);
  f.finish();
  return f;
}

// RLC v2.1 with the three restore-list images.
inline FwFile fw_rlc(uint32_t version = 531) {
  FwFile f;
  f.common(156, 2, 1, version, 0x2000, 0x400);
  f.put32(32, 1);        // feature
  f.put32(56, 0x40);     // reg_restore_list_size
  f.put32(60, 0x41);     // reg_list_format_start
  f.put32(68, 0x42);     // starting_offsets_start
  f.put32(72, 8);        // format bytes
  f.put32(76, 0x300);    // format offset
  f.put32(80, 8);        // list bytes
  f.put32(84, 0x340);    // list offset
  f.put32(104, 0);       // direct register-list length
  const uint32_t sizes[3] = {0x80, 0x180, 0x100}, offsets[3] = {0x2400, 0x2480, 0x2600};
  for (uint32_t k = 0; k < 3; ++k) {
    f.put32(108 + 16 * k, 0x10 + k);
    f.put32(112 + 16 * k, 1);
    f.put32(116 + 16 * k, sizes[k]);
    f.put32(120 + 16 * k, offsets[k]);
    f.payload(offsets[k], sizes[k], static_cast<uint8_t>(0xA0 + k));
  }
  f.payload(0x300, 8, 0x55);
  f.payload(0x340, 8, 0x56);
  f.payload(0x400, 0x2000, 0x61);
  f.finish();
  return f;
}

inline FwFile fw_plain(uint16_t major, uint32_t header, uint32_t bytes, uint8_t tag, uint32_t version) {
  FwFile f;
  f.common(header, major, 0, version, bytes, kFwPayloadOffset);
  f.payload(kFwPayloadOffset, bytes, tag);
  f.finish();
  return f;
}

// PSP container v1.0: a system driver of `sys_bytes`, then the sOS of `sos_bytes` (8.4, the legacy layout).
inline FwFile fw_sos(uint32_t sys_bytes, uint32_t sos_bytes, uint32_t sos_version) {
  FwFile f;
  f.common(48, 1, 0, 0x00160001, sys_bytes + sos_bytes, kFwPayloadOffset);
  f.put32(32, 7);                // ucode_feature_version
  f.put32(36, sos_version);      // sOS descriptor: version, offset (from the payload), size
  f.put32(40, sys_bytes);
  f.put32(44, sos_bytes);
  f.payload(kFwPayloadOffset, sys_bytes, 0xC1);
  f.payload(kFwPayloadOffset + sys_bytes, sos_bytes, 0xC2);
  f.finish();
  return f;
}

// TA container v2.0 with the given {type, bytes} images, each tagged 0xD0 + type.
struct TaSpec {
  uint32_t type;
  uint32_t bytes;
};
inline FwFile fw_ta(const std::vector<TaSpec>& tas) {
  FwFile f;
  const uint32_t header = 36 + 16 * static_cast<uint32_t>(tas.size());
  uint32_t total = 0;
  for (const TaSpec& t : tas) total += (t.bytes + 255) & ~255u;
  f.common(header, 2, 0, 0x27000001, total, 1024);
  f.put32(32, static_cast<uint32_t>(tas.size()));
  uint32_t at = 0;
  for (size_t i = 0; i < tas.size(); ++i) {
    f.put32(36 + 16 * i, tas[i].type);
    f.put32(40 + 16 * i, 0x10000 + tas[i].type);
    f.put32(44 + 16 * i, at);
    f.put32(48 + 16 * i, tas[i].bytes);
    f.payload(1024 + at, tas[i].bytes, static_cast<uint8_t>(0xD0 + tas[i].type));
    at += (tas[i].bytes + 255) & ~255u;
  }
  if (f.b.size() < 1024 + at) f.b.resize(1024 + at, 0);
  f.finish();
  return f;
}

// The files of 8.1 for one chip, by the names hardware::amd_gfx9::firmware_name gives.
class FakeAmdGfx9Firmware final : public hardware::driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    const std::string key(name.data(), name.size());
    asked.push_back(key);
    const auto found = files.find(key);
    if (found == files.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  // Every image of `identity` (CP, RLC, SDMA, SMC, sOS, TA with the given TAs).
  void install_all(const hardware::amd_gfx9::Identity& identity, const std::vector<TaSpec>& tas) {
    using hardware::amd_gfx9::Firmware;
    put(identity, Firmware::kPfp, fw_gfx(0x800, 0x7C0, 0x40, 0x11, 0xB7, 52));
    put(identity, Firmware::kMe, fw_gfx(0x900, 0x8C0, 0x40, 0x21, 0x9C, 52));
    put(identity, Firmware::kCe, fw_gfx(0x600, 0x5C0, 0x40, 0x31, 0x50, 52));
    put(identity, Firmware::kMec, fw_gfx(0x4000, 0x3E00, 0x200, 0x41, 0x1B0, 52));
    put(identity, Firmware::kMec2, fw_gfx(0x3000, 0x2F00, 0x100, 0x51, 0x1B0, 52));
    put(identity, Firmware::kRlc, fw_rlc());
    put(identity, Firmware::kSdma0, fw_plain(1, 48, 0x3000, 0x71, 430));
    put(identity, Firmware::kSdma1, fw_plain(1, 48, 0x2800, 0x72, 431));
    put(identity, Firmware::kSmc, fw_plain(1, 36, 0x30000, 0x81, 0x2B3200));
    put(identity, Firmware::kSos, fw_sos(0x2000, 0x6000, 0x00230017));
    if (!tas.empty()) put(identity, Firmware::kTa, fw_ta(tas));
  }
  void put(const hardware::amd_gfx9::Identity& identity, hardware::amd_gfx9::Firmware which, const FwFile& file) {
    const auto name = hardware::amd_gfx9::firmware_name(identity, which, hardware::amd_gfx9::FirmwareOptions());
    if (name) files[std::string(name->c_str())] = file.b;
  }
  void remove(const hardware::amd_gfx9::Identity& identity, hardware::amd_gfx9::Firmware which) {
    const auto name = hardware::amd_gfx9::firmware_name(identity, which, hardware::amd_gfx9::FirmwareOptions());
    if (name) files.erase(std::string(name->c_str()));
  }
  std::map<std::string, std::vector<uint8_t>> files;
  std::vector<std::string> asked;
};

}  // namespace amdgfx9test
