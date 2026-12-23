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

// Host tests only: the GSP-RM firmware files as linux-firmware ships them, built from the layouts of docs/Hardware/Nvidia/GspRm.md 8.1,
// 8.3, 8.4.1 and 8.7.1 (it includes nothing of the unit). The bytes are made up; only the containers matter. Each heavy-secure image
// carries a four-byte tag at the start of its DMEM image ('BLLD' booter_load, 'BLUL' booter_unload, 'SCRB' scrubber), which is how the
// SEC2 model of tests/FakeNvGspFirmware.hpp knows which ucode it was given.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace drivertest {

class NvGspFiles {
 public:
  using Bytes = std::vector<uint8_t>;

  static constexpr uint32_t kTagBooterLoad = 0x444c4c42;     // "BLLD"
  static constexpr uint32_t kTagBooterUnload = 0x4c554c42;   // "BLUL"
  static constexpr uint32_t kTagScrubber = 0x42524353;       // "SCRB"
  static constexpr uint32_t kBootloaderAppVersion = 0x00c0ffee;

  static Bytes fill(uint64_t n, uint8_t seed) {
    Bytes v(n);
    for (uint64_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 13);
    return v;
  }
  static void p16(Bytes& b, uint64_t at, uint16_t v) { grow(b, at + 2); memcpy(b.data() + at, &v, 2); }
  static void p32(Bytes& b, uint64_t at, uint32_t v) { grow(b, at + 4); memcpy(b.data() + at, &v, 4); }
  static void p64(Bytes& b, uint64_t at, uint64_t v) { grow(b, at + 8); memcpy(b.data() + at, &v, 8); }
  static void put(Bytes& b, uint64_t at, const Bytes& v) { grow(b, at + v.size()); if (!v.empty()) memcpy(b.data() + at, v.data(), v.size()); }

  // nvfw_bin_hdr (8.1) with the payload at `data_offset`.
  static Bytes bin(uint32_t header_offset, uint32_t data_offset, const Bytes& data, uint64_t total) {
    Bytes f(total, 0);
    p32(f, 0, 0x10de);
    p32(f, 4, 1);
    p32(f, 8, static_cast<uint32_t>(total));
    p32(f, 12, header_offset);
    p32(f, 16, data_offset);
    p32(f, 20, static_cast<uint32_t>(data.size()));
    put(f, data_offset, data);
    return f;
  }

  // gsp-<ver>.bin (8.4.1): ELF64, relocatable, RISC-V, with .fwimage, .fwversion and a 4 KiB signature section for every family.
  static Bytes rm_file(const char* version, const Bytes& image) {
    struct Section {
      std::string name;
      Bytes bytes;
    };
    std::vector<Section> sections;
    sections.push_back({".fwimage", image});
    Bytes text(version, version + strlen(version));
    text.push_back(0);
    sections.push_back({".fwversion", text});
    const char* families[] = {"tu10x", "tu11x", "ga100", "ga10x", "ad10x", "gh100", "gb10x", "gb20x"};
    uint8_t seed = 0x40;
    for (const char* family : families) sections.push_back({std::string(".fwsignature_") + family, fill(4096, seed++)});
    Bytes f(64, 0);
    const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    memcpy(f.data(), ident, 16);
    p16(f, 16, 1);     // ET_REL
    p16(f, 18, 243);   // EM_RISCV
    p32(f, 20, 1);
    Bytes strings(1, 0);
    std::vector<uint32_t> names, offsets;
    for (const Section& s : sections) {
      names.push_back(static_cast<uint32_t>(strings.size()));
      strings.insert(strings.end(), s.name.begin(), s.name.end());
      strings.push_back(0);
      offsets.push_back(static_cast<uint32_t>(f.size()));
      f.insert(f.end(), s.bytes.begin(), s.bytes.end());
    }
    const uint32_t shstr_name = static_cast<uint32_t>(strings.size());
    const std::string shstrtab = ".shstrtab";
    strings.insert(strings.end(), shstrtab.begin(), shstrtab.end());
    strings.push_back(0);
    const uint64_t strings_offset = f.size();
    f.insert(f.end(), strings.begin(), strings.end());
    while (f.size() % 8) f.push_back(0);
    const uint64_t shoff = f.size();
    const uint16_t shnum = static_cast<uint16_t>(sections.size() + 2);
    p64(f, 40, shoff);
    p16(f, 52, 64);
    p16(f, 58, 64);
    p16(f, 60, shnum);
    p16(f, 62, static_cast<uint16_t>(shnum - 1));
    f.resize(shoff + uint64_t{shnum} * 64, 0);
    for (uint32_t i = 0; i < sections.size(); ++i) {
      const uint64_t e = shoff + (i + 1) * 64;
      p32(f, e, names[i]);
      p32(f, e + 4, 1);   // PROGBITS
      p64(f, e + 24, offsets[i]);
      p64(f, e + 32, sections[i].bytes.size());
    }
    const uint64_t e = shoff + (uint64_t{shnum} - 1) * 64;
    p32(f, e, shstr_name);
    p32(f, e + 4, 3);
    p64(f, e + 24, strings_offset);
    p64(f, e + 32, strings.size());
    return f;
  }
  // The signature of a family as rm_file() writes it.
  static Bytes rm_signature(const char* family) {
    const char* families[] = {"tu10x", "tu11x", "ga100", "ga10x", "ad10x", "gh100", "gb10x", "gb20x"};
    for (uint8_t i = 0; i < 8; ++i) {
      if (strcmp(families[i], family) == 0) return fill(4096, static_cast<uint8_t>(0x40 + i));
    }
    return {};
  }

  // bootloader-<ver>.bin (8.1): nvfw_bin_hdr, RM_RISCV_UCODE_DESC at 24, the image after it.
  static Bytes bootloader_file(const Bytes& image) {
    Bytes f = bin(24, 24 + 0x58, image, 24 + 0x58 + image.size());
    const uint32_t d = 24;
    p32(f, d + 0x1c, kBootloaderAppVersion);
    p32(f, d + 0x20, 0x2000);   // manifest
    p32(f, d + 0x24, 0x400);
    p32(f, d + 0x28, 0x1100);   // monitor data
    p32(f, d + 0x2c, 0x800);
    p32(f, d + 0x30, 0x100);    // monitor code
    p32(f, d + 0x34, 0x1000);
    return f;
  }

  // booter_load / booter_unload / scrubber (8.3): hs_header_v2 at 24, three 16-byte signatures, the GA10x metadata {fuse version 3,
  // engine mask 1 (SEC2), ucode ID 0x0d}, one application; the tag at the start of the DMEM image (image offset 0x200).
  static Bytes hs_file(uint32_t tag) {
    Bytes image = fill(0x400, 0x21);
    p32(image, 0x200, tag);
    Bytes f = bin(24, 256, image, 256 + image.size());
    p32(f, 24, 128);      // sig_prod_offset
    p32(f, 28, 3 * 16);   // sig_prod_size
    p32(f, 32, 60);       // patch_loc -> u32 at 60
    p32(f, 36, 64);       // patch_sig -> u32 at 64
    p32(f, 40, 72);       // meta_data_offset
    p32(f, 44, 12);
    p32(f, 48, 68);       // num_sig -> u32 at 68
    p32(f, 52, 84);       // hs_load_header_v2
    p32(f, 56, 36);
    p32(f, 60, 0x240);    // *patch_loc: DMEM 0x40
    p32(f, 64, 0);
    p32(f, 68, 3);
    p32(f, 72, 3);
    p32(f, 76, 1);
    p32(f, 80, 0x0d);
    p32(f, 84, 0);        // os code offset
    p32(f, 88, 0x100);
    p32(f, 92, 0x200);    // os data offset
    p32(f, 96, 0x100);
    p32(f, 100, 1);
    p32(f, 104, 0x100);   // app 0
    p32(f, 108, 0x100);
    p32(f, 112, 0x200);
    p32(f, 116, 0x100);
    for (uint32_t i = 0; i < 3; ++i) put(f, 128 + i * 16, fill(16, static_cast<uint8_t>(0x80 + i)));
    return f;
  }

  // gen_bootloader-570.144.bin / acr/bl.bin (8.1): nvfw_bin_hdr + nvfw_bl_desc, start_tag 0xfd, code 0x200 bytes, data 0x100.
  static Bytes generic_bootloader_file() {
    Bytes f = bin(24, 48, fill(0x300, 0x33), 48 + 0x300);
    p32(f, 24, 0xfd);
    p32(f, 28, 0x80);
    p32(f, 32, 0);
    p32(f, 36, 0x200);
    p32(f, 40, 0x200);
    p32(f, 44, 0x100);
    return f;
  }

  // fmc-<ver>.bin (8.7.1): ELF32 with hash, signature, publickey and image, each with its CRC-32 in sh_entsize. COT version 1 (GH100)
  // takes RSA-3072 sizes, version 2 (GB10x, GB20x) the P-384 ones.
  static Bytes fmc_hash() { return fill(48, 0x62); }
  static Bytes fmc_image() { return fill(0x2400, 0x61); }
  static Bytes fmc_file(int cot_version) {
    Bytes key = cot_version == 1 ? fill(384, 1) : fill(97, 0x51);
    if (cot_version != 1) key[0] = 0x04;
    const Bytes signature = cot_version == 1 ? fill(384, 2) : fill(96, 0x63);
    struct Section {
      std::string name;
      Bytes bytes;
    };
    const std::vector<Section> data = {{"hash", fmc_hash()}, {"signature", signature}, {"publickey", key}, {"image", fmc_image()}};
    Bytes f(52 + 6 * 40, 0);
    const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 1, 1, 1};
    memcpy(f.data(), ident, 16);
    p32(f, 20, 1);
    p32(f, 32, 52);
    p16(f, 40, 52);
    p16(f, 46, 40);
    p16(f, 48, 6);
    p16(f, 50, 1);
    Bytes strings(1, 0);
    std::vector<uint32_t> names;
    for (const Section& s : data) {
      names.push_back(static_cast<uint32_t>(strings.size()));
      strings.insert(strings.end(), s.name.begin(), s.name.end());
      strings.push_back(0);
    }
    auto section = [&](uint32_t index, uint32_t name, uint32_t type, uint32_t flags, const Bytes& bytes) {
      const uint64_t e = 52 + uint64_t{index} * 40;
      const uint32_t offset = static_cast<uint32_t>(f.size());
      f.insert(f.end(), bytes.begin(), bytes.end());
      p32(f, e, name);
      p32(f, e + 4, type);
      p32(f, e + 8, flags);
      p32(f, e + 16, offset);
      p32(f, e + 20, static_cast<uint32_t>(bytes.size()));
      p32(f, e + 28, crc(bytes));
    };
    section(1, 0, 3, 0x20, strings);
    for (uint32_t i = 0; i < data.size(); ++i) section(2 + i, names[i], 1, 0xfff00102, data[i].bytes);
    return f;
  }

  // Standard CRC-32 (IEEE, reflected).
  static uint32_t crc(const Bytes& data) {
    uint32_t c = 0xffffffffu;
    for (uint8_t byte : data) {
      c ^= byte;
      for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
  }

 private:
  static void grow(Bytes& b, uint64_t size) {
    if (b.size() < size) b.resize(size);
  }
};

}  // namespace drivertest
