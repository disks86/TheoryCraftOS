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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {
namespace {

constexpr const char* kStatusNames[] = {"ok", "truncated", "total size differs from the file size", "region outside the file"};

// The extension words after the common header, per kind.
constexpr uint32_t kExtensionWords[] = {0, 2, 1, 3, 5, 4};

bool region_inside(uint64_t file_bytes, uint64_t offset, uint64_t bytes) { return offset <= file_bytes && bytes <= file_bytes - offset; }

// Text search in a binary image: the first position of `marker` at or after `from`, or false.
bool find_marker(ConstByteView image, const char* marker, uint32_t marker_bytes, uint64_t* at) {
  if (image.size() < marker_bytes) return false;
  const uint64_t last = image.size() - marker_bytes;
  for (uint64_t i = 0; i <= last; ++i) {
    uint32_t matched = 0;
    while (matched < marker_bytes && image[i + matched] == static_cast<uint8_t>(marker[matched])) ++matched;
    if (matched == marker_bytes) {
      *at = i;
      return true;
    }
  }
  return false;
}

// Up to `max_digits` decimal digits at `*at` (at least one); advances. False if there is no digit.
bool read_decimal(ConstByteView image, uint64_t* at, uint32_t max_digits, uint32_t* value) {
  uint32_t result = 0, digits = 0;
  uint8_t c = 0;
  while (digits < max_digits && image.try_get(*at, &c) && static_cast<uint32_t>(c - '0') < 10) {
    result = result * 10 + (c - '0');
    ++*at;
    ++digits;
  }
  *value = result;
  return digits != 0;
}

bool expect(ConstByteView image, uint64_t* at, char wanted) {
  uint8_t c = 0;
  if (!image.try_get(*at, &c) || c != static_cast<uint8_t>(wanted)) return false;
  ++*at;
  return true;
}

constexpr uint32_t kAcceptedVce[] = {(40u << 24) | (2u << 16) | (2u << 8), (50u << 24) | (0u << 16) | (1u << 8), (50u << 24) | (1u << 16) | (2u << 8)};

enum class Generation : uint8_t { None, R600, R700, Evergreen, Btc, Cayman, Si, Cik };

Generation generation_of(Family family) {
  if (family < Family::R600) return Generation::None;
  if (family < Family::RV770) return Generation::R600;
  if (family < Family::Cedar) return Generation::R700;
  if (family < Family::Barts) return Generation::Evergreen;
  if (family < Family::Cayman) return Generation::Btc;
  if (family < Family::Tahiti) return Generation::Cayman;   // Cayman and Aruba
  if (family < Family::Bonaire) return Generation::Si;
  return Generation::Cik;
}

MicrocodeSizes words(uint32_t first, uint32_t second = 0) {
  MicrocodeSizes sizes;
  sizes.bytes[0] = first * 4;
  sizes.bytes[1] = second * 4;
  return sizes;
}

// The SMC sizes of 8.4 are the image lengths; the files are padded to a whole number of dwords (see the status file), so both are accepted.
MicrocodeSizes smc(uint32_t bytes, uint32_t start) {
  MicrocodeSizes sizes;
  sizes.bytes[0] = bytes;
  sizes.bytes[1] = (bytes + 3) & ~3u;
  sizes.start = start;
  return sizes;
}

}  // namespace

const char* firmware_status_name(FirmwareStatus status) {
  const uint32_t index = static_cast<uint32_t>(status);
  return index < sizeof(kStatusNames) / sizeof(kStatusNames[0]) ? kStatusNames[index] : "unknown";
}

FirmwareStatus parse_firmware_header(ConstByteView file, FirmwareKind kind, FirmwareHeader* header) {
  ByteReader in(file);
  FirmwareHeader h;
  h.total_bytes = in.le32();
  h.header_bytes = in.le32();
  h.header_major = in.le16();
  h.header_minor = in.le16();
  h.ip_major = in.le16();
  h.ip_minor = in.le16();
  h.microcode_version = in.le32();
  h.microcode_bytes = in.le32();
  h.microcode_offset = in.le32();
  h.crc32 = in.le32();
  switch (kind) {
    case FirmwareKind::Common: break;
    case FirmwareKind::Mc:
      h.io_debug_bytes = in.le32();
      h.io_debug_offset = in.le32();
      break;
    case FirmwareKind::Smc: h.start_address = in.le32(); break;
    case FirmwareKind::Gfx:
      h.feature_version = in.le32();
      h.jump_table_offset = in.le32();
      h.jump_table_size = in.le32();
      break;
    case FirmwareKind::Rlc:
      h.feature_version = in.le32();
      h.save_restore_offset = in.le32();
      h.clear_state_offset = in.le32();
      h.scratch_locations = in.le32();
      h.master_packet_offset = in.le32();
      break;
    case FirmwareKind::Sdma:
      h.feature_version = in.le32();
      h.change_version = in.le32();
      h.jump_table_offset = in.le32();
      h.jump_table_size = in.le32();
      break;
  }
  static_assert(sizeof(kExtensionWords) / sizeof(kExtensionWords[0]) == 6);
  if (!in.ok()) [[unlikely]] return FirmwareStatus::Truncated;
  if (h.total_bytes != file.size()) [[unlikely]] return FirmwareStatus::SizeMismatch;
  if (!region_inside(file.size(), h.microcode_offset, h.microcode_bytes)) [[unlikely]] return FirmwareStatus::OutsideFile;
  if (kind == FirmwareKind::Mc && !region_inside(file.size(), h.io_debug_offset, h.io_debug_bytes)) [[unlikely]] return FirmwareStatus::OutsideFile;
  *header = h;
  return FirmwareStatus::Ok;
}

bool firmware_microcode(ConstByteView file, const FirmwareHeader& header, ConstByteView* microcode) {
  return file.try_subview(header.microcode_offset, header.microcode_bytes, microcode);
}

uint32_t firmware_io_debug_count(const FirmwareHeader& header) { return header.io_debug_bytes / 8; }

bool firmware_io_debug_pair(ConstByteView file, const FirmwareHeader& header, uint32_t index, uint32_t* reg, uint32_t* value) {
  if (index >= firmware_io_debug_count(header)) [[unlikely]] return false;
  ConstByteView pair;
  if (!file.try_subview(uint64_t{header.io_debug_offset} + uint64_t{index} * 8, 8, &pair)) [[unlikely]] return false;
  ByteReader in(pair);
  *reg = in.le32();
  *value = in.le32();
  return in.ok();
}

UvdFirmwareFiles uvd_firmware_files(Family family) {
  switch (family) {
    case Family::RV610:
    case Family::RV630:
    case Family::RV670:
    case Family::RV620:
    case Family::RV635: return {nullptr, "radeon/R600_uvd.bin"};
    case Family::RS780:
    case Family::RS880: return {nullptr, "radeon/RS780_uvd.bin"};
    case Family::RV770: return {nullptr, "radeon/RV770_uvd.bin"};
    case Family::RV710:
    case Family::RV730:
    case Family::RV740: return {nullptr, "radeon/RV710_uvd.bin"};
    case Family::Cedar:
    case Family::Redwood:
    case Family::Juniper:
    case Family::Cypress:
    case Family::Hemlock: return {nullptr, "radeon/CYPRESS_uvd.bin"};
    case Family::Palm:
    case Family::Sumo:
    case Family::Sumo2:
    case Family::Barts:
    case Family::Turks:
    case Family::Caicos:
    case Family::Cayman: return {nullptr, "radeon/SUMO_uvd.bin"};
    case Family::Aruba:
    case Family::Tahiti:
    case Family::Pitcairn:
    case Family::Verde:
    case Family::Oland: return {nullptr, "radeon/TAHITI_uvd.bin"};
    case Family::Bonaire:
    case Family::Kaveri:
    case Family::Kabini:
    case Family::Hawaii:
    case Family::Mullins: return {"radeon/bonaire_uvd.bin", "radeon/BONAIRE_uvd.bin"};
    default: return {};
  }
}

bool select_uvd_firmware(Family family, ConstByteView new_file, ConstByteView legacy_file, UvdFirmware* out) {
  const UvdFirmwareFiles files = uvd_firmware_files(family);
  if (!files.legacy) [[unlikely]] return false;
  UvdFirmware result;
  FirmwareHeader header;
  if (files.new_format && !new_file.empty() && parse_firmware_header(new_file, FirmwareKind::Common, &header) == FirmwareStatus::Ok) {
    result.new_format = true;
    result.image = new_file;
    result.version = header.microcode_version;
    result.version_major = static_cast<uint8_t>(header.microcode_version >> 24);
    result.version_minor = static_cast<uint8_t>(header.microcode_version >> 8);
    result.family_id = static_cast<uint8_t>(header.microcode_version);
    result.max_sessions = result.version_major >= 1 && result.version_minor >= 0x37 ? 30 : 10;
  } else {
    if (legacy_file.empty()) [[unlikely]] return false;
    result.image = legacy_file;
  }
  // The cache window starts 0x200 bytes in; an image that does not reach it cannot be the firmware.
  if (result.image.size() <= kUvdCacheStart) [[unlikely]] return false;
  *out = result;
  return true;
}

const char* vce_firmware_file(Family family) {
  switch (family) {
    case Family::Tahiti:
    case Family::Pitcairn:
    case Family::Verde:
    case Family::Aruba: return "radeon/TAHITI_vce.bin";
    case Family::Bonaire:
    case Family::Kaveri:
    case Family::Kabini:
    case Family::Hawaii:
    case Family::Mullins: return "radeon/BONAIRE_vce.bin";
    default: return nullptr;
  }
}

VceStatus parse_vce_version(ConstByteView image, VceVersion* version) {
  static constexpr char kVersionMarker[] = "[ATI LIB=VCEFW,";
  static constexpr char kFeedbackMarker[] = "[ATI LIB=VCEFWSTATS,";
  uint64_t at = 0;
  if (!find_marker(image, kVersionMarker, sizeof(kVersionMarker) - 1, &at)) [[unlikely]] return VceStatus::NoVersionMarker;
  at += sizeof(kVersionMarker) - 1;
  uint32_t major = 0, minor = 0, revision = 0;
  if (!read_decimal(image, &at, 2, &major) || !expect(image, &at, '.') || !read_decimal(image, &at, 2, &minor) || !expect(image, &at, '.') ||
      !read_decimal(image, &at, 2, &revision) || !expect(image, &at, ']')) [[unlikely]] {
    return VceStatus::Malformed;
  }
  uint64_t feedback_at = 0;
  if (!find_marker(image, kFeedbackMarker, sizeof(kFeedbackMarker) - 1, &feedback_at)) [[unlikely]] return VceStatus::NoFeedbackMarker;
  feedback_at += sizeof(kFeedbackMarker) - 1;
  uint32_t feedback = 0;
  if (!read_decimal(image, &feedback_at, 9, &feedback) || !expect(image, &feedback_at, ']')) [[unlikely]] return VceStatus::Malformed;
  VceVersion result;
  result.firmware = (major << 24) | (minor << 16) | (revision << 8);
  result.feedback = feedback;
  *version = result;
  for (uint32_t accepted : kAcceptedVce) {
    if (accepted == result.firmware) return VceStatus::Ok;
  }
  return VceStatus::Unsupported;
}

MicrocodeSizes legacy_microcode_sizes(Family family, MicrocodeKind kind) {
  const Generation gen = generation_of(family);
  switch (kind) {
    case MicrocodeKind::Pfp:
      switch (gen) {
        case Generation::R600: return words(576);
        case Generation::R700: return words(848);
        case Generation::Evergreen:
        case Generation::Btc: return words(1120);
        case Generation::Cayman: return words(2176);
        case Generation::Si:
        case Generation::Cik: return words(2144);
        default: return {};
      }
    case MicrocodeKind::Me:
      switch (gen) {
        case Generation::R600: return words(1792);
        case Generation::R700: return words(1360);
        case Generation::Evergreen:
        case Generation::Btc: return words(1376);
        case Generation::Cayman: return words(2176);
        case Generation::Si:
        case Generation::Cik: return words(2144);
        default: return {};
      }
    case MicrocodeKind::Ce: return gen == Generation::Si || gen == Generation::Cik ? words(2144) : MicrocodeSizes{};
    case MicrocodeKind::Mec: return gen == Generation::Cik ? words(4192) : MicrocodeSizes{};
    case MicrocodeKind::Sdma: return gen == Generation::Cik ? words(1050) : MicrocodeSizes{};
    case MicrocodeKind::Rlc:
      switch (gen) {
        case Generation::R600: return words(768);
        case Generation::R700: return words(1024);
        case Generation::Evergreen:
        case Generation::Btc: return words(768);
        case Generation::Cayman: return family == Family::Aruba ? words(1536) : words(1024);
        case Generation::Si: return words(2048);
        case Generation::Cik:
          return family == Family::Kabini || family == Family::Kaveri || family == Family::Mullins ? words(2560) : words(2048);
        default: return {};
      }
    case MicrocodeKind::Mc:
      switch (family) {
        case Family::Barts:
        case Family::Turks:
        case Family::Caicos: return words(6024);
        case Family::Cayman: return words(6037);
        case Family::Tahiti: return words(7769, 7808);
        case Family::Pitcairn: return words(7769, 7775);
        case Family::Verde: return words(7769, 7875);
        case Family::Oland:
        case Family::Hainan: return words(7863);
        case Family::Bonaire: return words(7866, 7948);
        case Family::Hawaii: return words(7933, 8091);
        default: return {};
      }
    case MicrocodeKind::Smc:
      switch (family) {
        case Family::RV770: return smc(0x410d, 0x0100);
        case Family::RV730: return smc(0x412c, 0x0100);
        case Family::RV710: return smc(0x3f1f, 0x0100);
        case Family::RV740: return smc(0x41c5, 0x0100);
        case Family::Cedar: return smc(0x5d50, 0x0100);
        case Family::Redwood: return smc(0x5f0a, 0x0100);
        case Family::Juniper: return smc(0x5f1f, 0x0100);
        case Family::Cypress:
        case Family::Hemlock: return smc(0x61f7, 0x0100);
        case Family::Barts: return smc(0x6107, 0x0100);
        case Family::Turks: return smc(0x605b, 0x0100);
        case Family::Caicos: return smc(0x5fbd, 0x0100);
        case Family::Cayman: return smc(0x79ec, 0x0100);
        case Family::Tahiti: return smc(0xf458, 0x10000);
        case Family::Pitcairn: return smc(0xe9f4, 0x10000);
        case Family::Verde: return smc(0xebe4, 0x10000);
        case Family::Oland: return smc(0xe7b4, 0x10000);
        case Family::Hainan: return smc(0xe67c, 0x10000);
        case Family::Bonaire:
        case Family::Hawaii: return smc(0x1fdec, 0x20000);
        default: return {};
      }
  }
  return {};
}

}  // namespace hardware::amd_radeon
