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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"

namespace hardware {
namespace nv_vbios {

namespace {
constexpr uint8_t kBitSignature[5] = {0xff, 0xb8, 'B', 'I', 'T'};
constexpr uint8_t kBmpSignature[5] = {0xff, 0x7f, 'N', 'V', 0x00};
}  // namespace

const char* bit_status_name(NvVbiosBitStatus status) {
  switch (status) {
    case NvVbiosBitStatus::Ok: return "ok";
    case NvVbiosBitStatus::NotFound: return "no BIT";
    case NvVbiosBitStatus::Truncated: return "BIT runs past the image";
    case NvVbiosBitStatus::BadHeader: return "bad BIT header";
    case NvVbiosBitStatus::BadChecksum: return "BIT checksum failed";
  }
  return "unknown";
}

const char* bmp_status_name(NvVbiosBmpStatus status) {
  switch (status) {
    case NvVbiosBmpStatus::Ok: return "ok";
    case NvVbiosBmpStatus::NotFound: return "no BMP";
    case NvVbiosBmpStatus::Truncated: return "BMP runs past the image";
    case NvVbiosBmpStatus::BadChecksum: return "BMP checksum failed";
    case NvVbiosBmpStatus::BadVersion: return "invalid BMP version";
    case NvVbiosBmpStatus::NoData: return "BMP version 0 carries no data";
  }
  return "unknown";
}

// --- BIT ---------------------------------------------------------------------------------------------------------------------------------

NvVbiosBitStatus NvVbiosBit::parse_at(uint32_t at) {
  ConstByteView header;
  if (!rom_->data().try_subview(at, kMinHeaderSize, &header)) [[unlikely]] return NvVbiosBitStatus::Truncated;
  if (header[5] != 0) [[unlikely]] return NvVbiosBitStatus::BadHeader;   // "BIT\0"
  const uint8_t header_size = header[8], token_size = header[9];
  if (header_size < kMinHeaderSize || (token_size != 6 && token_size != 8)) [[unlikely]] return NvVbiosBitStatus::BadHeader;
  ConstByteView whole;
  if (!rom_->data().try_subview(at, header_size, &whole)) [[unlikely]] return NvVbiosBitStatus::Truncated;
  if (!NvVbiosRom::sum_is_zero(whole)) [[unlikely]] return NvVbiosBitStatus::BadChecksum;
  const uint64_t tokens_end = uint64_t{at} + header_size + uint64_t{header[10]} * token_size;
  if (tokens_end > rom_->data().size()) [[unlikely]] return NvVbiosBitStatus::Truncated;
  offset_ = at;
  version_ = static_cast<uint16_t>(header[6] | header[7] << 8);
  header_size_ = header_size;
  token_size_ = token_size;
  token_count_ = header[10];
  return NvVbiosBitStatus::Ok;
}

NvVbiosBitStatus NvVbiosBit::open(const NvVbiosRom& rom) {
  rom_ = &rom;
  token_count_ = 0;
  offset_ = 0;
  NvVbiosBitStatus first = NvVbiosBitStatus::NotFound;
  uint64_t from = 0;
  uint32_t at = 0;
  while (rom.find(ConstByteView(kBitSignature, sizeof(kBitSignature)), from, &at)) {
    const NvVbiosBitStatus status = parse_at(at);
    if (status == NvVbiosBitStatus::Ok) return status;
    if (first == NvVbiosBitStatus::NotFound) first = status;
    from = uint64_t{at} + 1;
  }
  return first;
}

bool NvVbiosBit::token(uint32_t index, NvVbiosBitToken* out) const {
  if (!rom_ || index >= token_count_) [[unlikely]] return false;
  const uint64_t at = uint64_t{offset_} + header_size_ + uint64_t{index} * token_size_;
  ConstByteView t;
  if (!rom_->data().try_subview(at, token_size_, &t)) [[unlikely]] return false;
  NvVbiosBitToken token;
  token.id = t[0];
  token.version = t[1];
  token.length = static_cast<uint16_t>(t[2] | t[3] << 8);
  token.offset = token_size_ == 8 ? uint32_t{t[4]} | uint32_t{t[5]} << 8 | uint32_t{t[6]} << 16 | uint32_t{t[7]} << 24
                                  : uint32_t{t[4]} | uint32_t{t[5]} << 8;
  token.at = static_cast<uint32_t>(at);
  *out = token;
  return true;
}

bool NvVbiosBit::find(uint8_t id, NvVbiosBitToken* out) const {
  for (uint32_t i = 0; i < token_count_; ++i) {
    NvVbiosBitToken t;
    if (!token(i, &t)) [[unlikely]] return false;
    if (t.id == id && !t.nop()) {
      *out = t;
      return true;
    }
  }
  return false;
}

bool NvVbiosBit::find(uint8_t id, uint8_t version, NvVbiosBitToken* out) const {
  for (uint32_t i = 0; i < token_count_; ++i) {
    NvVbiosBitToken t;
    if (!token(i, &t)) [[unlikely]] return false;
    if (t.id == id && t.version == version && !t.nop()) {
      *out = t;
      return true;
    }
  }
  return false;
}

bool NvVbiosBit::read8(const NvVbiosBitToken& token, uint32_t field, uint8_t* out) const {
  if (!rom_ || uint64_t{field} + 1 > token.length) return false;
  return rom_->rd8(uint64_t{token.offset} + field, out);
}

bool NvVbiosBit::read16(const NvVbiosBitToken& token, uint32_t field, uint16_t* out) const {
  if (!rom_ || uint64_t{field} + 2 > token.length) return false;
  return rom_->rd16(uint64_t{token.offset} + field, out);
}

bool NvVbiosBit::read32(const NvVbiosBitToken& token, uint32_t field, uint32_t* out) const {
  if (!rom_ || uint64_t{field} + 4 > token.length) return false;
  return rom_->rd32(uint64_t{token.offset} + field, out);
}

// --- BMP ---------------------------------------------------------------------------------------------------------------------------------

uint32_t NvVbiosBmp::usable_length(uint8_t major, uint8_t minor) {
  switch (major) {
    case 1: return 44;
    case 2: return 48;
    case 3: return 54;
    case 4: return 62;
    case 5: break;
    default: return 0;
  }
  if (minor == 0x00) return 62;
  if (minor <= 0x05) return 67;
  if (minor <= 0x0f) return 75;
  if (minor == 0x10) return 89;
  if (minor <= 0x13) return 118;
  if (minor <= 0x23) return 123;
  if (minor <= 0x26) return 144;
  return 158;
}

namespace {

// A field at `field` of `bytes` width is there when it lies within the usable length and inside the image.
template <class T>
NvVbiosBmpField<T> bmp_field(const NvVbiosRom& rom, uint32_t bmp, uint32_t length, uint32_t field) {
  NvVbiosBmpField<T> f;
  if (field + sizeof(T) > length) return f;
  const uint64_t at = uint64_t{bmp} + field;
  if constexpr (sizeof(T) == 1) {
    uint8_t v = 0;
    f.present = rom.raw8(at, &v);
    f.value = v;
  } else if constexpr (sizeof(T) == 2) {
    uint16_t v = 0;
    f.present = rom.raw16(at, &v);
    f.value = v;
  } else {
    uint32_t v = 0;
    f.present = rom.raw32(at, &v);
    f.value = v;
  }
  return f;
}

NvVbiosBmpField<uint8_t> absolute8(const NvVbiosRom& rom, uint32_t offset) {
  NvVbiosBmpField<uint8_t> f;
  f.present = rom.raw8(offset, &f.value);
  return f;
}

}  // namespace

NvVbiosBmpStatus NvVbiosBmp::open(const NvVbiosRom& rom) {
  info_ = NvVbiosBmpInfo{};
  uint32_t at = 0;
  if (!rom.find(ConstByteView(kBmpSignature, sizeof(kBmpSignature)), 0, &at)) return NvVbiosBmpStatus::NotFound;
  ConstByteView checked;
  if (!rom.data().try_subview(at, 8, &checked)) [[unlikely]] return NvVbiosBmpStatus::Truncated;
  if (!NvVbiosRom::sum_is_zero(checked)) [[unlikely]] return NvVbiosBmpStatus::BadChecksum;
  NvVbiosBmpInfo& b = info_;
  b.major = checked[5];
  b.minor = checked[6];
  if (b.major > 5 || (b.major < 5 && b.minor != 1)) [[unlikely]] return NvVbiosBmpStatus::BadVersion;
  if (b.major == 0) [[unlikely]] return NvVbiosBmpStatus::NoData;
  offset_ = at;
  b.length = usable_length(b.major, b.minor);
  const uint32_t len = b.length;
  b.old_style_init = b.major < 5 || b.minor < 0x10;
  b.dcb_pointer_valid = b.major >= 5;
  const NvVbiosBmpField<uint8_t> feature = bmp_field<uint8_t>(rom, at, len, 9);
  b.feature = feature.value;
  for (uint32_t i = 0; i < 4; ++i) b.bcd_version[i] = bmp_field<uint8_t>(rom, at, len, 10 + i).value;
  if (b.major < 2) {
    b.init_script[0] = bmp_field<uint16_t>(rom, at, len, 14);
    b.init_script[1] = bmp_field<uint16_t>(rom, at, len, 16);
  } else if (b.old_style_init) {
    b.init_script[0] = bmp_field<uint16_t>(rom, at, len, 18);
    b.init_script[1] = bmp_field<uint16_t>(rom, at, len, 20);
  }
  if (b.major >= 3) {
    b.memory_init_table = bmp_field<uint16_t>(rom, at, len, 24);
    b.sdr_sequence_table = bmp_field<uint16_t>(rom, at, len, 26);
    b.ddr_sequence_table = bmp_field<uint16_t>(rom, at, len, 28);
  }
  if (b.major >= 4) {
    b.i2c_crt = bmp_field<uint8_t>(rom, at, len, 54);
    b.i2c_tv = bmp_field<uint8_t>(rom, at, len, 55);
    b.i2c_panel = bmp_field<uint8_t>(rom, at, len, 56);
    for (uint32_t i = 0; i < 2; ++i) {
      b.i2c_pair_write[i] = bmp_field<uint8_t>(rom, at, len, 58 + 2 * i);
      b.i2c_pair_read[i] = bmp_field<uint8_t>(rom, at, len, 59 + 2 * i);
    }
  } else {
    if (b.major >= 2) {
      b.i2c_crt = absolute8(rom, 0x48);
      b.i2c_tv = absolute8(rom, 0x49);
      b.i2c_panel = absolute8(rom, 0x4a);
    }
    for (uint32_t i = 0; i < 2; ++i) {
      b.i2c_pair_write[i] = absolute8(rom, 0x4c + 2 * i);
      b.i2c_pair_read[i] = absolute8(rom, 0x4d + 2 * i);
    }
  }
  const NvVbiosBmpField<uint32_t> max_vco = bmp_field<uint32_t>(rom, at, len, 67), min_vco = bmp_field<uint32_t>(rom, at, len, 71);
  if (max_vco.present && min_vco.present) {
    b.max_vco_khz = max_vco.value;
    b.min_vco_khz = min_vco.value;
    b.vco_from_table = true;
  }
  if (!b.old_style_init && 75 + 14 <= len) {
    ConstByteView table;
    if (rom.data().try_subview(uint64_t{at} + 75, 14, &table)) {
      b.init_table.present = true;
      b.init_table.value = at + 75;
    }
  }
  b.tmds_script_table[0] = bmp_field<uint16_t>(rom, at, len, 89);
  b.tmds_script_table[1] = bmp_field<uint16_t>(rom, at, len, 91);
  b.lvds_single_link_a = bmp_field<uint16_t>(rom, at, len, 95);
  b.fp_mode_table = bmp_field<uint16_t>(rom, at, len, 105);
  b.fp_strap_table = bmp_field<uint16_t>(rom, at, len, 107);
  b.lvds_manufacturer_table = bmp_field<uint16_t>(rom, at, len, 117);
  b.lvds_strap_table = bmp_field<uint16_t>(rom, at, len, 119);
  b.pll_limits_table = bmp_field<uint16_t>(rom, at, len, 142);
  if (b.minor >= 0x25) {
    // (The perf pointer is named by the minor version, not by the usable length: 5.25 and 5.26 have it although their length is 144.)
    b.perf_table.present = rom.raw16(uint64_t{at} + 0x94, &b.perf_table.value);
  }
  const NvVbiosBmpField<uint16_t> dual_link = bmp_field<uint16_t>(rom, at, len, 156);
  if (dual_link.present) {
    b.dual_link_khz = uint32_t{dual_link.value} * 10;
    b.dual_link_from_table = true;
  }
  return NvVbiosBmpStatus::Ok;
}

// --- Version -----------------------------------------------------------------------------------------------------------------------------

bool read_version(const NvVbiosRom& rom, const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosVersion* out) {
  (void)rom;
  NvVbiosBitToken info;
  if (bit && bit->find('i', &info) && info.length >= 4) {
    uint8_t b[4] = {};
    for (uint32_t i = 0; i < 4; ++i)
      if (!bit->read8(info, i, &b[i])) [[unlikely]] return false;
    NvVbiosVersion v;
    v.micro = b[0];
    v.minor = b[1];
    v.chip = b[2];
    v.major = b[3];
    v.has_patch = bit->read8(info, 4, &v.patch);
    v.source = NvVbiosVersion::Source::Bit;
    *out = v;
    return true;
  }
  if (bmp && bmp->offset() != 0) {
    const NvVbiosBmpInfo& b = bmp->info();
    if (b.length < 14) [[unlikely]] return false;
    NvVbiosVersion v;
    v.micro = b.bcd_version[0];
    v.minor = b.bcd_version[1];
    v.chip = b.bcd_version[2];
    v.major = b.bcd_version[3];
    v.source = NvVbiosVersion::Source::Bmp;
    *out = v;
    return true;
  }
  return false;
}

}  // namespace nv_vbios
}  // namespace hardware
