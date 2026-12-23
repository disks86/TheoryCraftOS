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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"

#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

const char* header_error_name(HeaderError error) {
  switch (error) {
    case HeaderError::None: return "ok";
    case HeaderError::Truncated: return "truncated";
    case HeaderError::SizeMismatch: return "size does not match the file";
    case HeaderError::BadVersion: return "unknown header version";
    case HeaderError::BadOffset: return "offset outside the file";
    case HeaderError::TooManyDescriptors: return "too many descriptors";
    case HeaderError::NotFound: return "not found";
  }
  return "?";
}

namespace {

// A view of [offset, offset + bytes) of `base`, or false. No wrap-around for any pair (try_subview checks offset <= size and bytes <= size - offset).
[[nodiscard]] bool slice(ConstByteView base, uint64_t offset, uint64_t bytes, ConstByteView* out) { return base.try_subview(offset, bytes, out); }

// The descriptor {fw_version, offset_bytes, size_bytes} of the v1 layouts.
struct LegacyDescriptor {
  uint32_t version = 0, offset = 0, size = 0;
};
LegacyDescriptor read_legacy(ByteReader& reader) {
  LegacyDescriptor d;
  d.version = reader.le32();
  d.offset = reader.le32();
  d.size = reader.le32();
  return d;
}

// An image described by a v1 descriptor relative to `base`; a size of 0 is "not present".
[[nodiscard]] bool legacy_image(ConstByteView base, const LegacyDescriptor& d, FirmwareImage* out) {
  if (d.size == 0) {
    *out = FirmwareImage{};
    return true;
  }
  ConstByteView bytes;
  if (!slice(base, d.offset, d.size, &bytes)) [[unlikely]] return false;
  *out = FirmwareImage{bytes, d.version};
  return true;
}

// ByteReader positioned after the common header.
ByteReader after_common(ConstByteView file) {
  ByteReader reader(file);
  (void)reader.skip(kCommonHeaderBytes);
  return reader;
}

}  // namespace

HeaderError parse_common(ConstByteView file, CommonHeader* out, ConstByteView* payload) {
  ByteReader reader(file);
  CommonHeader h;
  h.size_bytes = reader.le32();
  h.header_size_bytes = reader.le32();
  h.header_major = reader.le16();
  h.header_minor = reader.le16();
  h.ip_major = reader.le16();
  h.ip_minor = reader.le16();
  h.ucode_version = reader.le32();
  h.ucode_size_bytes = reader.le32();
  h.ucode_array_offset_bytes = reader.le32();
  h.crc32 = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (h.size_bytes != file.size()) [[unlikely]] return HeaderError::SizeMismatch;
  ConstByteView body;
  if (!slice(file, h.ucode_array_offset_bytes, h.ucode_size_bytes, &body)) [[unlikely]] return HeaderError::BadOffset;
  *out = h;
  if (payload) *payload = body;
  return HeaderError::None;
}

HeaderError parse_psp_container(ConstByteView file, const PspContainerOptions& options, PspContainer* out) {
  PspContainer c;
  ConstByteView payload;
  HeaderError error = parse_common(file, &c.header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  ByteReader reader = after_common(file);
  if (c.header.header_major == 1) {
    if (c.header.header_minor > 3) [[unlikely]] return HeaderError::BadVersion;
    c.feature_version = reader.le32();
    const LegacyDescriptor sos = read_legacy(reader);
    LegacyDescriptor toc, kdb, spl, rl, sys_aux, sos_aux;
    if (c.header.header_minor == 1 || c.header.header_minor == 3) {
      toc = read_legacy(reader);
      kdb = read_legacy(reader);
    } else if (c.header.header_minor == 2) {
      (void)read_legacy(reader);   // reserved
      kdb = read_legacy(reader);
    }
    if (c.header.header_minor == 3) {
      spl = read_legacy(reader);
      rl = read_legacy(reader);
      sys_aux = read_legacy(reader);
      sos_aux = read_legacy(reader);
    }
    if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
    // The legacy layout: the payload starts with the system driver, whose size is the sOS offset; the other images are relative to the payload
    // start (which is the system driver's start in v1.1 / v1.2).
    FirmwareImage* images = c.images;
    LegacyDescriptor sys{c.header.ucode_version, 0, sos.offset};
    bool ok = legacy_image(payload, sys, &images[static_cast<uint32_t>(PspImage::SysDrv)]) &&
              legacy_image(payload, sos, &images[static_cast<uint32_t>(PspImage::Sos)]) &&
              legacy_image(payload, toc, &images[static_cast<uint32_t>(PspImage::Toc)]) &&
              legacy_image(payload, kdb, &images[static_cast<uint32_t>(PspImage::Kdb)]) &&
              legacy_image(payload, spl, &images[static_cast<uint32_t>(PspImage::Spl)]) &&
              legacy_image(payload, rl, &images[static_cast<uint32_t>(PspImage::Rl)]) &&
              legacy_image(payload, sys_aux, &images[static_cast<uint32_t>(PspImage::SysDrvAux)]) &&
              legacy_image(payload, sos_aux, &images[static_cast<uint32_t>(PspImage::SosAux)]);
    if (!ok) [[unlikely]] return HeaderError::BadOffset;
    if (options.use_aux_v1 && c.header.header_minor == 3) {
      images[static_cast<uint32_t>(PspImage::SysDrv)] = images[static_cast<uint32_t>(PspImage::SysDrvAux)];
      images[static_cast<uint32_t>(PspImage::Sos)] = images[static_cast<uint32_t>(PspImage::SosAux)];
    }
    *out = c;
    return HeaderError::None;
  }
  if (c.header.header_major != 2 || c.header.header_minor > 1) [[unlikely]] return HeaderError::BadVersion;
  const uint32_t count = reader.le32();
  const uint32_t aux_index = c.header.header_minor == 1 ? reader.le32() : 0;
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (count >= kPspMaxDescriptors || aux_index > count) [[unlikely]] return HeaderError::TooManyDescriptors;
  // v2.1: the auxiliary set is taken to be the second half of the array (8.4).
  uint32_t first = 0, end = count;
  if (c.header.header_minor == 1) {
    if (options.aux_required_v2) {
      first = aux_index;
    } else {
      end = count - aux_index;
    }
  }
  ConstByteView images_base;
  if (!slice(file, c.header.ucode_array_offset_bytes, file.size() - c.header.ucode_array_offset_bytes, &images_base)) [[unlikely]]
    return HeaderError::BadOffset;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t type = reader.le32(), version = reader.le32(), offset = reader.le32(), size = reader.le32();
    if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
    if (i < first || i >= end) continue;
    // Types 1 .. 12 of Enums section 13; another type is not one this driver loads and is skipped.
    if (type == 0 || type > static_cast<uint32_t>(PspImage::SpdmDrv) + 1) continue;
    ConstByteView bytes;
    if (!slice(images_base, offset, size, &bytes)) [[unlikely]] return HeaderError::BadOffset;
    c.images[type - 1] = FirmwareImage{bytes, version};
  }
  *out = c;
  return HeaderError::None;
}

HeaderError parse_ta_container(ConstByteView file, TaContainer* out) {
  TaContainer c;
  ConstByteView payload;
  HeaderError error = parse_common(file, &c.header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  ByteReader reader = after_common(file);
  if (c.header.header_major == 1) {
    const LegacyDescriptor xgmi = read_legacy(reader), ras = read_legacy(reader), hdcp = read_legacy(reader), dtm = read_legacy(reader),
                           secure = read_legacy(reader);
    if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
    // v1.0 quirks (8.5): XGMI and HDCP start at the payload start (their own offsets are not added); RAS is relative to the XGMI start, DTM and
    // secure display to the HDCP start. The images are only bounded by the file, not by the payload size.
    ConstByteView from_payload;
    if (!slice(file, c.header.ucode_array_offset_bytes, file.size() - c.header.ucode_array_offset_bytes, &from_payload)) [[unlikely]]
      return HeaderError::BadOffset;
    const bool ok = legacy_image(from_payload, LegacyDescriptor{xgmi.version, 0, xgmi.size}, &c.images[static_cast<uint32_t>(TaImage::Xgmi)]) &&
                    legacy_image(from_payload, ras, &c.images[static_cast<uint32_t>(TaImage::Ras)]) &&
                    legacy_image(from_payload, LegacyDescriptor{hdcp.version, 0, hdcp.size}, &c.images[static_cast<uint32_t>(TaImage::Hdcp)]) &&
                    legacy_image(from_payload, dtm, &c.images[static_cast<uint32_t>(TaImage::Dtm)]) &&
                    legacy_image(from_payload, secure, &c.images[static_cast<uint32_t>(TaImage::SecureDisplay)]);
    if (!ok) [[unlikely]] return HeaderError::BadOffset;
    *out = c;
    return HeaderError::None;
  }
  if (c.header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  const uint32_t count = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  ConstByteView images_base;
  if (!slice(file, c.header.ucode_array_offset_bytes, file.size() - c.header.ucode_array_offset_bytes, &images_base)) [[unlikely]]
    return HeaderError::BadOffset;
  // Each descriptor is 16 bytes: a count the file cannot hold is truncation, found before the loop walks it.
  if (count > reader.remaining() / 16) [[unlikely]] return HeaderError::Truncated;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t type = reader.le32(), version = reader.le32(), offset = reader.le32(), size = reader.le32();
    if (type == 0 || type > kTaImageCount) continue;   // not a TA this driver knows
    ConstByteView bytes;
    if (!slice(images_base, offset, size, &bytes)) [[unlikely]] return HeaderError::BadOffset;
    c.images[type - 1] = FirmwareImage{bytes, version};
  }
  *out = c;
  return HeaderError::None;
}

HeaderError parse_smc(ConstByteView file, SmcHeader* out) {
  SmcHeader s;
  HeaderError error = parse_common(file, &s.header, &s.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (s.header.header_major != 1 && s.header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  s.ucode_start_addr = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  *out = s;
  return HeaderError::None;
}

HeaderError smc_pptable(ConstByteView file, uint32_t pptable_id, ConstByteView* out) {
  SmcHeader s;
  HeaderError error = parse_smc(file, &s);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (s.header.header_major != 2 || s.header.header_minor > 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  (void)reader.le32();   // ucode_start_addr
  ConstByteView table;
  if (s.header.header_minor == 0) {
    const uint32_t offset = reader.le32(), size = reader.le32();
    if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
    if (!slice(file, offset, size, &table)) [[unlikely]] return HeaderError::BadOffset;
    *out = table;
    return HeaderError::None;
  }
  const uint32_t count = reader.le32(), entries = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  ByteReader walk(file);
  if (!walk.seek(entries)) [[unlikely]] return HeaderError::BadOffset;
  if (count > walk.remaining() / 12) [[unlikely]] return HeaderError::BadOffset;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t id = walk.le32(), offset = walk.le32(), size = walk.le32();
    if (id != pptable_id) continue;
    if (!slice(file, offset, size, &table)) [[unlikely]] return HeaderError::BadOffset;
    *out = table;
    return HeaderError::None;
  }
  return HeaderError::NotFound;
}

HeaderError parse_gfx_v1(ConstByteView file, GfxV1* out) {
  GfxV1 g;
  HeaderError error = parse_common(file, &g.header, &g.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (g.header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  g.feature_version = reader.le32();
  g.jt_offset = reader.le32();
  g.jt_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (g.jt_size != 0 && !slice(g.payload, uint64_t{g.jt_offset} * 4, uint64_t{g.jt_size} * 4, &g.jump_table)) [[unlikely]] return HeaderError::BadOffset;
  *out = g;
  return HeaderError::None;
}

HeaderError parse_gfx_v2(ConstByteView file, GfxV2* out) {
  GfxV2 g;
  ConstByteView payload;
  HeaderError error = parse_common(file, &g.header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (g.header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  g.feature_version = reader.le32();
  const uint32_t ucode_size = reader.le32(), ucode_offset = reader.le32(), data_size = reader.le32(), data_offset = reader.le32();
  const uint32_t start_lo = reader.le32(), start_hi = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (!slice(file, ucode_offset, ucode_size, &g.ucode) || !slice(file, data_offset, data_size, &g.data)) [[unlikely]] return HeaderError::BadOffset;
  g.start_address = (uint64_t{start_hi} << 32) | start_lo;
  *out = g;
  return HeaderError::None;
}

HeaderError parse_mes_v1(ConstByteView file, MesV1* out) {
  MesV1 m;
  ConstByteView payload;
  HeaderError error = parse_common(file, &m.header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (m.header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  m.ucode_version = reader.le32();
  const uint32_t ucode_size = reader.le32(), ucode_offset = reader.le32();
  m.data_version = reader.le32();
  const uint32_t data_size = reader.le32(), data_offset = reader.le32();
  const uint32_t start_lo = reader.le32(), start_hi = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if (!slice(file, ucode_offset, ucode_size, &m.ucode) || !slice(file, data_offset, data_size, &m.data)) [[unlikely]] return HeaderError::BadOffset;
  m.start_address = (uint64_t{start_hi} << 32) | start_lo;
  *out = m;
  return HeaderError::None;
}

HeaderError parse_rlc_v1(ConstByteView file, RlcV1* out) {
  RlcV1 r;
  HeaderError error = parse_common(file, &r.header, &r.payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (r.header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader = after_common(file);
  r.feature_version = reader.le32();
  r.save_and_restore_offset = reader.le32();
  r.clear_state_descriptor_offset = reader.le32();
  r.avail_scratch_ram_locations = reader.le32();
  r.master_pkt_description_offset = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  *out = r;
  return HeaderError::None;
}

}  // namespace hardware::amd_fw
