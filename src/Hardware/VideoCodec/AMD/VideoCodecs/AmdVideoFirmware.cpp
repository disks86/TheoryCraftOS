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
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_video {

const char* firmware_error_name(FirmwareError error) {
  switch (error) {
    case FirmwareError::None: return "ok";
    case FirmwareError::NoSource: return "no firmware source";
    case FirmwareError::NotFound: return "firmware not found";
    case FirmwareError::Truncated: return "firmware truncated";
    case FirmwareError::SizeMismatch: return "firmware size field does not match the file";
    case FirmwareError::HeaderSize: return "firmware header size out of range";
    case FirmwareError::UcodeOutside: return "firmware microcode outside the file";
    case FirmwareError::NoChipEntry: return "no signature entry for this chip";
    case FirmwareError::TooLarge: return "firmware too large";
    case FirmwareError::BadTable: return "bad signature table";
  }
  return "unknown";
}

FirmwareError parse_firmware_header(ConstByteView file, FirmwareHeader* out) {
  ByteReader reader(file);
  FirmwareHeader h;
  h.size_bytes = reader.le32();
  h.header_size_bytes = reader.le32();
  h.header_version_major = reader.le16();
  h.header_version_minor = reader.le16();
  h.ip_version_major = reader.le16();
  h.ip_version_minor = reader.le16();
  h.ucode_version = reader.le32();
  h.ucode_size_bytes = reader.le32();
  h.ucode_array_offset_bytes = reader.le32();
  h.crc32 = reader.le32();
  if (!reader.ok()) [[unlikely]] return FirmwareError::Truncated;
  if (h.size_bytes != file.size()) [[unlikely]] return FirmwareError::SizeMismatch;
  if (h.header_size_bytes < kFirmwareHeaderBytes || h.header_size_bytes > file.size()) [[unlikely]] return FirmwareError::HeaderSize;
  if (h.ucode_array_offset_bytes > file.size() || h.ucode_size_bytes > file.size() - h.ucode_array_offset_bytes) [[unlikely]] {
    return FirmwareError::UcodeOutside;
  }
  *out = h;
  return FirmwareError::None;
}

bool firmware_image(ConstByteView file, const FirmwareHeader& header, EngineKind engine, ConstByteView* out) {
  if (header.ucode_array_offset_bytes > file.size()) [[unlikely]] return false;
  if (engine == EngineKind::Vce) {
    *out = file.subview(header.ucode_array_offset_bytes);
    return true;
  }
  return driver::firmware_slice(file, header.ucode_array_offset_bytes, header.ucode_size_bytes, out);
}

FirmwareError load_firmware(driver::IFirmwareSource* source, ArrayView<const StringView> names, ByteBuffer& out, FirmwareHeader* header,
                            uint32_t* used) {
  if (source == nullptr) [[unlikely]] return FirmwareError::NoSource;
  if (!source->read_first(names, out, used)) return FirmwareError::NotFound;   // ordinary on a machine without the file
  const FirmwareError error = parse_firmware_header(out.view(), header);
  if (error != FirmwareError::None) [[unlikely]] out.clear();
  return error;
}

UvdFirmwareVersion decode_uvd_version(uint32_t word, bool split_format) {
  UvdFirmwareVersion v;
  v.split_format = split_format;
  if (split_format) {
    v.dec_minor = static_cast<uint8_t>((word >> 8) & 0xFF);
    v.enc_minor = static_cast<uint8_t>((word >> 24) & 0x3F);
    v.enc_major = static_cast<uint8_t>((word >> 30) & 0x3);
    v.stored = word;
    v.max_sessions = 40;
    return v;
  }
  v.family = static_cast<uint8_t>(word & 0xFF);
  v.minor = static_cast<uint8_t>((word >> 8) & 0xFF);
  v.major = static_cast<uint8_t>((word >> 24) & 0xFF);
  v.stored = uvd_stored(v.major, v.minor, v.family);
  v.max_sessions = v.major > 1 || v.minor >= 0x50 ? 40 : 10;
  return v;
}

UvdFirmwareFeatures uvd_features(Chip chip, const UvdFirmwareVersion& version) {
  UvdFirmwareFeatures f;
  f.max_sessions = version.max_sessions;
  const uint32_t s = version.stored;
  switch (chip) {
    case Chip::Polaris10:
    case Chip::Polaris11:
      f.too_old = s < uvd_stored(1, 66, 16);
      [[fallthrough]];
    case Chip::Polaris12:
    case Chip::VegaM:
      f.context_buffer = true;
      f.encode = s >= uvd_stored(1, 130, 16);   // 8.3: firmware 1.130.16 or newer
      return f;
    case Chip::Tonga: f.context_buffer = s >= uvd_stored(1, 65, 10); return f;
    case Chip::Carrizo: f.context_buffer = s >= uvd_stored(1, 87, 11); return f;
    case Chip::Fiji: f.context_buffer = s >= uvd_stored(1, 87, 12); return f;
    case Chip::Stoney: f.context_buffer = s >= uvd_stored(1, 37, 15); return f;
    case Chip::Vega10:
    case Chip::Vega12:
    case Chip::Vega20:
      f.context_buffer = true;
      f.encode = true;
      return f;
    default: return f;
  }
}

VceFirmwareVersion decode_vce_version(uint32_t word) {
  VceFirmwareVersion v;
  v.major = static_cast<uint16_t>(word >> 20);
  v.minor = static_cast<uint16_t>((word >> 8) & 0xFFF);
  v.binary_id = static_cast<uint8_t>(word & 0xFF);
  // The stored form keeps 8 bits of each, as the driver does.
  v.stored = vce_stored(v.major & 0xFFu, v.minor & 0xFFu, v.binary_id);
  return v;
}

VceFirmwareFeatures vce_features(Chip chip, const VceFirmwareVersion& version) {
  VceFirmwareFeatures f;
  f.create_preencode = version.major >= 52;
  f.create_bytes = f.create_preencode ? 0x40 : 0x30;
  const VceModel model = vce_model(chip_video(chip).vce);
  if (model == VceModel::Vce30) {
    f.rings = version.stored >= vce_stored(52, 8, 3) ? 3 : 2;
  } else if (model == VceModel::Vce40) {
    f.rings = 3;
  } else if (model != VceModel::None) {
    f.rings = 2;
  }
  f.vm_40bit = version.stored < vce_stored(53, 45, 0);
  f.vm_mode = chip == Chip::Stoney || chip == Chip::Polaris10 || chip == Chip::Polaris11 || chip == Chip::Polaris12 || chip == Chip::VegaM ||
              model == VceModel::Vce40;
  return f;
}

VcnFirmwareVersion decode_vcn_version(uint32_t word) {
  VcnFirmwareVersion v;
  v.new_format = ((word >> 20) & 0xF) != 0;
  if (!v.new_format) {
    v.old = decode_uvd_version(word, false);
    return v;
  }
  v.revision = static_cast<uint16_t>(word & 0xFFF);
  v.enc_minor = static_cast<uint8_t>((word >> 12) & 0xFF);
  v.enc_major = static_cast<uint8_t>((word >> 20) & 0xF);
  v.dec = static_cast<uint8_t>((word >> 24) & 0xF);
  v.vep = static_cast<uint8_t>((word >> 28) & 0xF);
  return v;
}

Optional<uint32_t> encoder_interface_version(IpVersion vcn, const VcnFirmwareVersion& firmware) {
  uint32_t own = 0;
  const VcnTraits traits = vcn_traits(vcn);
  switch (traits.model) {
    case VcnModel::Vcn10: own = 9; break;
    case VcnModel::Vcn20:
    case VcnModel::Vcn25: own = 20; break;
    case VcnModel::Vcn30: own = 30; break;
    case VcnModel::Vcn40:
    case VcnModel::Vcn405: own = 15; break;
    case VcnModel::Vcn50: own = 10; break;
    case VcnModel::Vcn403:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:
    case VcnModel::None: return {};   // no encoder (section 1.3: empty encode tables)
  }
  if (traits.encode_rings == 0 && !traits.unified_queue) return {};   // 3.0.33
  if (!firmware.new_format) return {};
  const uint32_t minor = firmware.enc_minor < own ? firmware.enc_minor : own;
  return (1u << 16) | minor;
}

bool uvd31_key_select(ConstByteView image, uint32_t* key_select) {
  constexpr uint64_t kLengthAt = 192 + 16;
  ByteReader reader(image);
  if (!reader.seek(kLengthAt)) [[unlikely]] return false;
  const uint32_t length = reader.le32();
  if (!reader.ok() || !reader.seek(kLengthAt) || !reader.skip(length)) [[unlikely]] return false;
  const uint32_t key = reader.le32();
  if (!reader.ok()) [[unlikely]] return false;
  *key_select = key;
  return true;
}

Optional<uint32_t> vce1_chip_id(Chip chip) {
  switch (chip) {
    case Chip::Tahiti: return 0x01000014u;
    case Chip::Verde: return 0x01000015u;
    case Chip::Pitcairn: return 0x01000016u;
    case Chip::Aruba: return 0x01000017u;
    default: return {};
  }
}

FirmwareError parse_vce1_image(ConstByteView image, uint32_t chip_id, Vce1Image* out) {
  ByteReader reader(image);
  (void)reader.le32();   // offset: not used by the load
  const uint32_t length = reader.le32();
  const uint32_t number = reader.le32();
  if (!reader.ok() || image.size() < kVceSignatureTableBytes) [[unlikely]] return FirmwareError::Truncated;
  if (number > kVceSignatureEntries) [[unlikely]] return FirmwareError::BadTable;   // also rejects a negative int32
  for (uint32_t i = 0; i < number; ++i) {
    VceSignatureEntry entry;
    entry.chip_id = reader.le32();
    entry.keyselect = reader.le32();
    const ConstByteView nonce = reader.take(16);
    const ConstByteView sigval = reader.take(16);
    if (!reader.ok()) [[unlikely]] return FirmwareError::Truncated;
    if (entry.chip_id != chip_id) continue;
    (void)ByteView(entry.nonce, 16).copy_from(nonce);
    (void)ByteView(entry.sigval, 16).copy_from(sigval);
    out->entry = entry;
    out->length = length;
    out->firmware = image.subview(kVceSignatureTableBytes);
    if (out->firmware.size() > kVce1FirmwareMax) [[unlikely]] return FirmwareError::TooLarge;
    return FirmwareError::None;
  }
  return FirmwareError::NoChipEntry;
}

bool write_vce1_buffer(const Vce1Image& image, ByteView buffer) {
  constexpr uint64_t kNonceAt = 192, kLengthAt = 208, kZeroBytes = 44;
  if (image.firmware.size() > kVce1FirmwareMax) [[unlikely]] return false;
  if (buffer.size() < kFirmwareOffset + image.firmware.size()) [[unlikely]] return false;
  const uint64_t sigval_at = kNonceAt + uint64_t{image.length} + 64;
  if (sigval_at > buffer.size() || buffer.size() - sigval_at < 16) [[unlikely]] return false;
  buffer.fill(0);   // 8.2 step 2: the whole VCPU buffer is cleared, so nothing a previous load left there reaches the firmware
  ByteWriter header(buffer.subview(kNonceAt, kFirmwareOffset - kNonceAt));
  header.bytes(ConstByteView(image.entry.nonce, 16));
  header.le32(image.length + 64);
  header.zeros(kZeroBytes);
  if (!header.ok() || header.position() != kLengthAt - kNonceAt + 4 + kZeroBytes) [[unlikely]] return false;
  if (!buffer.subview(kFirmwareOffset, image.firmware.size()).copy_from(image.firmware)) [[unlikely]] return false;
  return buffer.subview(sigval_at, 16).copy_from(ConstByteView(image.entry.sigval, 16));
}

}  // namespace hardware::amd_video
