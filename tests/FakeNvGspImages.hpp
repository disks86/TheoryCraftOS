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

// Host tests only: firmware images the boot and teardown steps load, built from docs/Hardware/Nvidia/GspRm.md 8.2.1 to 8.2.3 (a VBIOS FWSEC
// section with a v2 or v3 descriptor, its application interface table, the DMEM mapper and the FRTS/SB command input), 8.2.4 (the generic
// bootloader) and 8.3 (a heavy-secure image with one application and three signatures). The bytes are made up; only the layouts matter.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFwsec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFirmware.hpp"

namespace drivertest {

class NvGspImages {
 public:
  using Bytes = std::vector<uint8_t>;

  static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
  static Bytes fill(size_t n, uint8_t seed) {
    Bytes v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 7);
    return v;
  }

  // A FWSEC section of descriptor `version` (2 Turing, 3 GA10x/AD10x), found with nv_gsp_fwsec_find. The v3 descriptor's ucode ID is 3 and
  // its signatures are for GSP fuse versions 1, 2 and 4.
  struct Fwsec {
    static constexpr uint32_t kPcat = 0x9800, kTable = 0x40, kDesc = 0x100;
    static constexpr uint32_t kImem = 0x600, kDmem = 0x300;
    static constexpr uint32_t kIfTable = 0x20, kMapper = 0x60, kCmdIn = 0x100, kPkc = 0x160;
    static constexpr uint32_t kSecBase = 0x800;
    static constexpr uint32_t kFuseRegister = 0x8241c4;   // NV_FUSE_..._GSP_UCODE3_VERSION, the v3 descriptor's ucode ID 3

    Bytes section;
    hardware::nv_gsp::NvGspFwsecDescriptor descriptor;
    bool found = false;

    explicit Fwsec(int version) {
      const uint32_t desc_size = version == 2 ? 0x3c : 0x2c + 3 * 384u;
      const uint32_t image = kDesc + desc_size;
      Bytes& s = section;
      s.assign(image + kImem + kDmem, 0);
      w8(s, kTable, 2); w8(s, kTable + 1, 4); w8(s, kTable + 2, 6); w8(s, kTable + 3, 1);
      w8(s, kTable + 4, 0x85); w32(s, kTable + 6, kPcat + kDesc);
      const uint32_t d = kDesc;
      w32(s, d, 1u | (uint32_t(version) << 8) | (desc_size << 16));
      w32(s, d + 4, kImem + kDmem);
      if (version == 2) {
        w32(s, d + 0x10, kIfTable);
        w32(s, d + 0x14, 0);
        w32(s, d + 0x18, kImem);
        w32(s, d + 0x20, kSecBase);
        w32(s, d + 0x24, 0x200);
        w32(s, d + 0x28, kImem);
        w32(s, d + 0x30, kDmem);
      } else {
        w32(s, d + 0x08, kPkc);
        w32(s, d + 0x0c, kIfTable);
        w32(s, d + 0x10, 0x200);
        w32(s, d + 0x14, kImem);
        w32(s, d + 0x18, 0);
        w32(s, d + 0x1c, 0x100);
        w32(s, d + 0x20, kDmem - 0x10);
        w16(s, d + 0x24, 0x400);
        w8(s, d + 0x26, 2);
        w8(s, d + 0x27, 3);
        w16(s, d + 0x28, 0x16);
        for (uint32_t i = 0; i < 3; ++i) for (uint32_t b = 0; b < 384; ++b) w8(s, d + 0x2c + i * 384 + b, uint8_t(0x10 * (i + 1) + (b & 0xf)));
      }
      for (uint32_t i = 0; i < kImem; ++i) w8(s, image + i, uint8_t(i * 7 + 3));
      const uint32_t dm = image + kImem;
      w8(s, dm + kIfTable, 1); w8(s, dm + kIfTable + 1, 4); w8(s, dm + kIfTable + 2, 8); w8(s, dm + kIfTable + 3, 1);
      w32(s, dm + kIfTable + 4, 4); w32(s, dm + kIfTable + 8, kMapper);
      w16(s, dm + kMapper + 4, 3);
      w32(s, dm + kMapper + 8, kCmdIn);
      w32(s, dm + kMapper + 0xc, 0x40);
      found = hardware::nv_gsp::nv_gsp_fwsec_find(view(s), kPcat, kPcat + kTable, &descriptor) == hardware::nv_gsp::NvGspFwsecStatus::Ok;
    }
  };

  struct Bootloader {
    Bytes code = fill(0x1c0, 0x5a);
    hardware::nv_gsp::NvGspGenericBootloader bl;
    Bootloader() {
      bl.start_tag = 0xfd;
      bl.code = view(code);
    }
  };

  // A heavy-secure image (booter_load, booter_unload): `meta` gives it the GA10x+ metadata (ucode ID 0x0d, engine mask 1).
  struct Hs {
    Bytes image = fill(0x400, 0x21);
    Bytes sigs;
    hardware::nv_gsp::NvGspHsImage hs;
    explicit Hs(bool meta, uint32_t count = 3) {
      sigs.resize(count * 16);
      for (uint32_t i = 0; i < count; ++i) for (uint32_t b = 0; b < 16; ++b) sigs[i * 16 + b] = uint8_t(0x80 + i * 0x10 + b);
      hs.image = view(image);
      hs.patch_location = 0x240;
      hs.signatures = view(sigs);
      hs.signature_count = count;
      hs.signature_bytes = 16;
      hs.os_code_offset = 0;
      hs.os_code_size = 0x100;
      hs.os_data_offset = 0x200;
      hs.os_data_size = 0x100;
      hs.app_count = 1;
      hs.app0_offset = 0x100;
      hs.app0_size = 0x100;
      hs.app0_data_offset = 0x200;
      hs.app0_data_size = 0x100;
      hs.has_metadata = meta;
      hs.fuse_version = 3;
      hs.engine_mask = 1;
      hs.ucode_id = 0x0d;
    }
  };

 private:
  static void w8(Bytes& b, size_t at, uint8_t v) { b.at(at) = v; }
  static void w16(Bytes& b, size_t at, uint16_t v) { for (int i = 0; i < 2; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
  static void w32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
};

}  // namespace drivertest
