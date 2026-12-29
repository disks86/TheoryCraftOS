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

// Made-up firmware files of one GC 10.3 chip for AmdNavi2xPsp (docs/Hardware/AMD/Navi2x.md 8): the common header, the PSP and TA v2.0
// containers, CP images with jump tables, RLC v2.x and DMCUB v1.0 files, a named-file source, and the PSP test hooks. Shared by
// AmdNavi2xPspTest and AmdNavi2xBringUpTest.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <utility>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPsp.hpp"

namespace navi2xpsp {

using hardware::amd_navi2x::IpVersion;
using hardware::amd_navi2x::PspFirmwareRequest;

using Bytes = std::vector<uint8_t>;
// RLC v2.1: the save/restore SRM list's offset word (common header 32 + v2.0's 18 words + the direct length + CNTL and GPM 4 words each + 3).
inline constexpr size_t kRlcSrmOffsetAt = 32 + 18 * 4 + 4 + 8 * 4 + 3 * 4;
inline constexpr uint32_t kLoadTa = 1, kLoadAsd = 4, kLoadIpFw = 6, kLoadToc = 0x20, kAutoload = 0x21;

inline void put32(Bytes& b, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
inline uint32_t le32(const Bytes& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
inline Bytes fill(size_t n, uint8_t value) { return Bytes(n, value); }

// A firmware file: the 32-byte common header, the extension words, the payload at 256, then `tail` (images the extension points at).
inline Bytes make_file(uint16_t major, uint16_t minor, uint32_t version, const std::vector<uint32_t>& ext, const Bytes& payload,
                       const Bytes& tail = {}) {
  Bytes f(256, 0);
  f.insert(f.end(), payload.begin(), payload.end());
  f.insert(f.end(), tail.begin(), tail.end());
  put32(f, 0, static_cast<uint32_t>(f.size()));
  put32(f, 4, 256);
  f[8] = static_cast<uint8_t>(major);
  f[10] = static_cast<uint8_t>(minor);
  put32(f, 16, version);
  put32(f, 20, static_cast<uint32_t>(payload.size()));
  put32(f, 24, 256);
  for (size_t i = 0; i < ext.size(); ++i) put32(f, 32 + 4 * i, ext[i]);
  return f;
}

// PSP / TA v2.0 containers: descriptors {type, version, offset, size} over images laid one after the other from the payload start.
inline Bytes make_container(uint32_t version, const std::vector<std::pair<uint32_t, Bytes>>& images) {
  std::vector<uint32_t> ext = {static_cast<uint32_t>(images.size())};
  Bytes payload;
  for (const auto& [type, bytes] : images) {
    ext.insert(ext.end(), {type, version + type, static_cast<uint32_t>(payload.size()), static_cast<uint32_t>(bytes.size())});
    payload.insert(payload.end(), bytes.begin(), bytes.end());
  }
  return make_file(2, 0, version, ext, payload);
}

// A CP image (gfx v1.0): `bytes` of code whose last `jt_dwords` dwords are the jump table.
inline Bytes make_cp(uint32_t version, uint32_t feature, uint8_t value, uint32_t bytes = 0x800, uint32_t jt_dwords = 0x10) {
  Bytes payload = fill(bytes, value);
  for (uint32_t i = bytes - jt_dwords * 4; i < bytes; ++i) payload[i] = static_cast<uint8_t>(value ^ 0xFF);
  return make_file(1, 0, version, {feature, (bytes - jt_dwords * 4) / 4, jt_dwords}, payload);
}

// The parts of an RLC v2.x file.
struct RlcParts {
  Bytes g = fill(0x400, 0x61), cntl = fill(0x100, 0x62), gpm = fill(0x80, 0x63), srm = fill(0x200, 0x64), iram = fill(0x40, 0x65),
        dram = fill(0x40, 0x66), rlcp = fill(0x20, 0x67), rlcv = fill(0x24, 0x68), tap[5] = {fill(8, 0x70), fill(8, 0x71), fill(8, 0x72),
                                                                                                 fill(8, 0x73), fill(8, 0x74)};
};
inline Bytes make_rlc(uint16_t minor, const RlcParts& p = RlcParts{}) {
  std::vector<uint32_t> ext(18, 0);
  ext[0] = 0x2A;   // feature version
  Bytes tail;
  uint32_t at = 256 + static_cast<uint32_t>(p.g.size());
  const auto place = [&](const Bytes& b) {
    const uint32_t offset = at;
    tail.insert(tail.end(), b.begin(), b.end());
    at += static_cast<uint32_t>(b.size());
    return offset;
  };
  if (minor >= 1) {
    ext.push_back(0);   // direct register-list length
    const Bytes* lists[3] = {&p.cntl, &p.gpm, &p.srm};
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t off = place(*lists[i]);
      ext.insert(ext.end(), {0x100 + i, 0x10 + i, static_cast<uint32_t>(lists[i]->size()), off});
    }
  }
  if (minor >= 2) {
    const uint32_t iram = place(p.iram), dram = place(p.dram);
    ext.insert(ext.end(), {static_cast<uint32_t>(p.iram.size()), iram, static_cast<uint32_t>(p.dram.size()), dram});
  }
  if (minor >= 3) {
    const uint32_t rp = place(p.rlcp);
    ext.insert(ext.end(), {0x300, 0x30, static_cast<uint32_t>(p.rlcp.size()), rp});
    const uint32_t rv = place(p.rlcv);
    ext.insert(ext.end(), {0x301, 0x31, static_cast<uint32_t>(p.rlcv.size()), rv});
  }
  if (minor >= 4) {
    for (const Bytes& t : p.tap) {
      const uint32_t off = place(t);
      ext.insert(ext.end(), {static_cast<uint32_t>(t.size()), off});
    }
  }
  return make_file(2, minor, 0x80, ext, p.g, tail);
}
inline Bytes make_dmcub(uint32_t inst_const = 0x300, uint32_t bss = 0x40) {
  Bytes payload = fill(inst_const, 0xD0);
  payload.resize(inst_const + bss, 0xB5);
  return make_file(1, 0, 0x01020300, {inst_const, bss}, payload);
}

// The files of one chip, by name.
struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> data;
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images;
  void add(const std::string& name, Bytes bytes) {
    names.push_back("amdgpu/" + name);
    data.push_back(std::move(bytes));
  }
  void remove(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i] == "amdgpu/" + name) {
        names.erase(names.begin() + i);
        data.erase(data.begin() + i);
        return;
      }
    }
  }
  Bytes* find(const std::string& name) {
    for (size_t i = 0; i < names.size(); ++i) {
      if (names[i] == "amdgpu/" + name) return &data[i];
    }
    return nullptr;
  }
  hardware::driver::MemoryFirmwareSource source() {
    images.clear();
    for (size_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    }
    return hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

inline const Bytes kSosImage = fill(0x300, 0x50), kSysImage = fill(0x200, 0x51), kKdbImage = fill(0x100, 0xD1), kAsdImage = fill(0x120, 0xA5),
                   kRasImage = fill(0x90, 0x33), kHdcpImage = fill(0x90, 0x44), kDtmImage = fill(0x90, 0x55), kRapImage = fill(0x90, 0x66),
                   kSmcPayload = fill(0x1000, 0x5C), kSdmaPayload = fill(0x600, 0x5D), kVcnPayload = fill(0x700, 0x7C),
                   kTocPayload = fill(0x40, 0x70), kCapPayload = fill(0x180, 0xCA);

inline void discrete_files(Files& f, const std::string& prefix, bool with_mec2 = true) {
  // PSP v2.0 descriptor types: 1 sOS, 2 system driver, 3 KDB; TA v2.0: 1 ASD, 3 RAS, 4 HDCP, 5 DTM, 6 RAP.
  f.add(prefix + "_sos.bin", make_container(0x00210000, {{3, kKdbImage}, {2, kSysImage}, {1, kSosImage}}));
  f.add(prefix + "_ta.bin", make_container(0x00300000, {{1, kAsdImage}, {3, kRasImage}, {4, kHdcpImage}, {5, kDtmImage}, {6, kRapImage}}));
  f.add(prefix + "_smc.bin", make_file(2, 0, 0x003A4900, {0, 0, 0}, kSmcPayload));
  f.add(prefix + "_pfp.bin", make_cp(0x62, 0x20, 0xA1));
  f.add(prefix + "_me.bin", make_cp(0x40, 0x21, 0xA2));
  f.add(prefix + "_ce.bin", make_cp(0x25, 0x22, 0xA3));
  f.add(prefix + "_mec.bin", make_cp(0x6B, 0x23, 0xA4));
  if (with_mec2) f.add(prefix + "_mec2.bin", make_cp(0x6B, 0x23, 0xA6));
  f.add(prefix + "_rlc.bin", make_rlc(2));
  f.add(prefix + "_sdma.bin", make_file(1, 0, 0x4C, {0x46, 0, 0, 0}, kSdmaPayload));
  f.add(prefix + "_vcn.bin", make_file(1, 0, 0x0110101B, {}, kVcnPayload));
  f.add(prefix + "_dmcub.bin", make_dmcub());
}

// The PSP's four MP0 segments on the firmware unit's fake (the Navi 21 layout).
inline void set_psp_segments(amd_fw_test::FakeAmdFwGpu& gpu) {
  gpu.set_segment(hardware::amd_fw::Ip::Mp0, 0, 0x16000);
  gpu.set_segment(hardware::amd_fw::Ip::Mp0, 1, 0x20000);
  gpu.set_segment(hardware::amd_fw::Ip::Mp0, 2, 0x30000);
  gpu.set_segment(hardware::amd_fw::Ip::Mp0, 3, 0x38000);
}

struct Hooks final : hardware::amd_fw::IPspLoadHooks {
  int trainings = 0;
  std::vector<hardware::amd_fw::TaImage> started;
  hardware::amd_fw::PspStatus train_memory() override {
    ++trainings;
    return hardware::amd_fw::PspStatus::Ok;
  }
  bool prepare_mp1_for_unload() override { return true; }
  bool ta_started(hardware::amd_fw::TaImage ta, uint32_t, const hardware::amd_fw::GpuBuffer&) override {
    started.push_back(ta);
    return true;
  }
};

inline PspFirmwareRequest navi21_request() {
  PspFirmwareRequest r;
  r.mp0 = IpVersion{11, 0, 7, 0, 0};
  r.gc = IpVersion{10, 3, 0, 0, 0};
  r.vcn = IpVersion{3, 0, 0, 0, 0};
  r.dcn = IpVersion{3, 0, 0, 0, 0};
  r.vcn_instances = 2;
  r.memory_training = true;
  return r;
}

}  // namespace navi2xpsp
