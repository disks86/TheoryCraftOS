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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMxm.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint8_t kSorMapG84[] = {0x00, 0x12, 0x22, 0x11, 0x32, 0x31, 0x11, 0x31};
constexpr uint8_t kSorMapG92[] = {0x00, 0x12, 0x22, 0x11, 0x32, 0x31, 0x11, 0x31, 0x11, 0x31};
constexpr uint8_t kSorMapG94[] = {0x00, 0x14, 0x24, 0x11, 0x34, 0x31, 0x11, 0x31, 0x11, 0x31, 0x12};
constexpr uint8_t kSorMapG98[] = {0x00, 0x14, 0x12, 0x11, 0x00, 0x31, 0x11, 0x31, 0x11, 0x31};

template <uint32_t N>
uint8_t builtin(const uint8_t (&map)[N], uint8_t connection) {
  return connection < N ? map[connection] : 0x00;
}

// A map of the 'x' token: version byte, header length +1, count +3, one byte per entry after the header. Ok with the entry (0 beyond the
// count), Absent with no pointer, UnknownVersion for a version not in `versions`.
[[nodiscard]] NvVbiosTableStatus read_map(const NvVbiosRom& rom, const NvVbiosField<uint16_t>& pointer, uint8_t version_a, uint8_t version_b,
                                          uint8_t index, uint8_t* out) {
  *out = 0;
  if (!pointer.present || pointer.value == 0) return NvVbiosTableStatus::Absent;
  uint8_t version = 0, header = 0, count = 0;
  if (!rom.rd8(pointer.value, &version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (version != version_a && version != version_b) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!rom.rd8(pointer.value + 1, &header) || !rom.rd8(pointer.value + 3, &count)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (header < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (index >= count) return NvVbiosTableStatus::Ok;
  if (!rom.rd8(uint64_t{pointer.value} + header + index, out)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  return NvVbiosTableStatus::Ok;
}

inline uint32_t le32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

}  // namespace

NvVbiosTableStatus mxm_sor_map(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t chip, uint8_t connection, uint8_t* out) {
  const NvVbiosTableStatus s = read_map(rom, mxm.sor_map, 0x10, 0x11, connection, out);
  if (s != NvVbiosTableStatus::Absent && s != NvVbiosTableStatus::UnknownVersion) return s;
  switch (chip) {
    case 0x84:
    case 0x86: *out = builtin(kSorMapG84, connection); return NvVbiosTableStatus::Ok;
    case 0x92: *out = builtin(kSorMapG92, connection); return NvVbiosTableStatus::Ok;
    case 0x94:
    case 0x96: *out = builtin(kSorMapG94, connection); return NvVbiosTableStatus::Ok;
    case 0x98: *out = builtin(kSorMapG98, connection); return NvVbiosTableStatus::Ok;
    default: break;
  }
  *out = 0;
  return s;
}

NvVbiosTableStatus mxm_ddc_map(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t port, uint8_t* out) {
  const NvVbiosTableStatus s = read_map(rom, mxm.ddc_map, 0x10, 0x10, port, out);
  if (s != NvVbiosTableStatus::Absent && s != NvVbiosTableStatus::UnknownVersion) return s;
  *out = static_cast<uint8_t>((port & 0x0f) << 4 | (port & 0x0f));
  return NvVbiosTableStatus::Ok;
}

// --- SIS ---------------------------------------------------------------------------------------------------------------------------------

NvVbiosSisStatus NvVbiosMxmSis::parse(ConstByteView sis) {
  version_ = 0;
  output_count_ = 0;
  descriptor_count_ = 0;
  overflowed_ = false;
  if (sis.size() < kMxmSisHeaderBytes) [[unlikely]] return NvVbiosSisStatus::Truncated;
  if (le32(sis, 0) != kMxmSisSignature) [[unlikely]] return NvVbiosSisStatus::BadSignature;
  const uint16_t version = static_cast<uint16_t>(sis[4] << 8 | sis[5]);
  if (version != 0x0200 && version != 0x0201 && version != 0x0300) [[unlikely]] return NvVbiosSisStatus::BadVersion;
  const uint32_t length = uint32_t{sis[6]} | uint32_t{sis[7]} << 8;
  if (length > sis.size() - kMxmSisHeaderBytes) [[unlikely]] return NvVbiosSisStatus::Truncated;
  const ConstByteView whole = sis.first(kMxmSisHeaderBytes + length);
  if (!NvVbiosRom::sum_is_zero(whole)) [[unlikely]] return NvVbiosSisStatus::BadChecksum;
  version_ = version;

  // Descriptors from +8 while the position is before the structure's last byte (a final single byte is padding for the checksum).
  uint64_t at = kMxmSisHeaderBytes;
  const uint64_t end = kMxmSisHeaderBytes + length;
  while (at + 1 < end) {
    const uint8_t b0 = whole[at];
    const uint8_t type = b0 & 0x0f;
    uint32_t header = 0, record = 0, entries = 0;
    switch (type) {
      case 0: header = version >= 0x0300 ? 8 : 6; break;
      case 1:   // cooling and thermal: 4 bytes (not in the document; see the status file)
      case 2:
      case 3: header = 4; break;
      case 4:
        header = 4;
        record = 2;
        if (at + 4 > end) [[unlikely]] return NvVbiosSisStatus::Truncated;
        entries = (le32(whole, at) >> 20) & 0x1f;
        break;
      case 5: header = 8; break;
      case 6:
        if (version >= 0x0300) {
          if (at + 2 > end) [[unlikely]] return NvVbiosSisStatus::Truncated;
          header = 4;
          record = 8;
          entries = whole[at + 1] >> 4;
        } else {
          header = 8;
        }
        break;
      case 7:
        if (at + 2 > end) [[unlikely]] return NvVbiosSisStatus::Truncated;
        header = 8;
        record = 4;
        entries = whole[at + 1] & 0x07;
        break;
      default: return NvVbiosSisStatus::UnknownDescriptor;
    }
    const uint64_t size = uint64_t{header} + uint64_t{record} * entries;
    if (size > end - at) [[unlikely]] return NvVbiosSisStatus::Truncated;
    if (type == 0) {
      const uint32_t d = uint32_t{whole[at]} | uint32_t{whole[at + 1]} << 8 | uint32_t{whole[at + 2]} << 16;
      if (output_count_ < kMaxOutputDevices) {
        NvVbiosMxmOutputDevice& o = outputs_[output_count_++];
        o.at = static_cast<uint32_t>(at);
        o.type = static_cast<uint8_t>((d >> 4) & 0x0f);
        o.ddc_port = static_cast<uint8_t>((d >> 8) & 0x0f);
        o.connector_type = static_cast<uint8_t>((d >> 12) & 0x1f);
        o.digital_connection = static_cast<uint8_t>((d >> 19) & 0x0f);
      } else {
        overflowed_ = true;
      }
    }
    ++descriptor_count_;
    at += size;
  }
  return NvVbiosSisStatus::Ok;
}

uint32_t mxm_dsm_revision(uint8_t version) { return uint32_t{version & 0xf0u} << 4 | (version & 0x0fu); }

NvVbiosSisSource fetch_mxm_sis(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, NvVbiosMxmPlatform& platform, ByteView buffer,
                               NvVbiosMxmSis* parsed, ConstByteView* sis) {
  *sis = ConstByteView();
  auto accept = [&](uint64_t length) {
    if (length > buffer.size()) [[unlikely]] return false;
    const ConstByteView candidate(buffer.data(), length);
    if (parsed->parse(candidate) != NvVbiosSisStatus::Ok) return false;
    *sis = candidate;
    return true;
  };

  uint8_t ddc = 0;
  if (mxm_ddc_map(rom, mxm, 1, &ddc) == NvVbiosTableStatus::Ok && (ddc & 0x0f) != 0x0f && buffer.size() >= kMxmSisHeaderBytes) {
    const uint8_t bus = ddc & 0x0f;
    constexpr uint8_t kAddresses[2] = {0x54, 0x56};
    for (uint8_t address : kAddresses) {
      // The header with the structure length (8 bytes), then header + structure.
      if (!platform.eeprom_read(bus, address, 0, buffer.first(kMxmSisHeaderBytes))) continue;
      if (le32(ConstByteView(buffer.data(), kMxmSisHeaderBytes), 0) != kMxmSisSignature) continue;
      const uint64_t total = kMxmSisHeaderBytes + (uint32_t{buffer[6]} | uint32_t{buffer[7]} << 8);
      if (total > buffer.size()) [[unlikely]] continue;
      if (!platform.eeprom_read(bus, address, 0, buffer.first(total))) continue;
      if (accept(total)) return NvVbiosSisSource::Eeprom;
    }
  }

  uint32_t length = 0;
  if (platform.acpi_dsm_mxms(mxm_dsm_revision(mxm.version), buffer, &length) && accept(length)) return NvVbiosSisSource::AcpiDsm;

  uint8_t wmi_version = 0;
  if (platform.wmi_mxmi(mxm.version, &wmi_version)) {
    length = 0;
    if (platform.wmi_mxms(wmi_version, buffer, &length) && accept(length)) return NvVbiosSisSource::Wmi;
  }
  static_cast<void>(parsed->parse(ConstByteView()));   // leaves it empty
  return NvVbiosSisSource::None;
}

// --- Sanitising --------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus sanitise_dcb_with_mxm(const NvVbiosRom& rom, const NvVbiosMxmInfo& mxm, uint8_t chip, const NvVbiosMxmSis& sis,
                                         NvVbiosDcb* dcb, NvVbiosMxmSanitiseResult* out) {
  *out = NvVbiosMxmSanitiseResult{};
  const uint8_t version = dcb->header().version;
  if (version != 0x40 && version != 0x41) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;

  // The type each SIS output device still offers; 0xf once a DCB output used it.
  uint8_t offered[NvVbiosMxmSis::kMaxOutputDevices] = {};
  const uint32_t devices = sis.output_device_count();
  for (uint32_t i = 0; i < devices; ++i) offered[i] = sis.output_device(i)->type;

  for (uint32_t index = 0; index < dcb->output_count(); ++index) {
    const NvVbiosDcbOutput o = *dcb->output(index);
    if (o.type == kDcbOutputUnused) continue;
    int32_t match = -1;
    uint8_t sor = 0;
    for (uint32_t d = 0; d < devices && match < 0; ++d) {
      const NvVbiosMxmOutputDevice& device = *sis.output_device(d);
      if (offered[d] != o.type) continue;
      if (offered[d] >= kDcbOutputTmds) {
        uint8_t map = 0;
        const NvVbiosTableStatus s = mxm_sor_map(rom, mxm, chip, device.digital_connection, &map);
        if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return s;
        const uint8_t map_link = (map >> 4) & 3;
        if (s != NvVbiosTableStatus::Ok || o.or_mask != (map & 0x0f) || (map_link & o.link) != map_link) continue;
        sor = map;
      }
      match = static_cast<int32_t>(d);
    }
    if (match < 0) {
      dcb->disable_output(index);
      ++out->disabled;
      continue;
    }
    const NvVbiosMxmOutputDevice& device = *sis.output_device(static_cast<uint32_t>(match));
    // A DP device with a DP connector also stands for the TMDS function of that connector when the SIS lists no TMDS device of the
    // same digital connection: it then stays on offer as TMDS.
    bool partner = false;
    if (offered[match] == kDcbOutputDp && device.connector_type == 6) {
      partner = true;
      for (uint32_t d = 0; d < devices; ++d) {
        const NvVbiosMxmOutputDevice& other = *sis.output_device(d);
        if (other.type == kDcbOutputTmds && other.digital_connection == device.digital_connection) partner = false;
      }
    }
    offered[match] = partner ? kDcbOutputTmds : 0x0f;
    ++out->matched;

    uint32_t conn = o.conn, conf = o.conf;
    uint8_t ddc = 0;
    const NvVbiosTableStatus ds = mxm_ddc_map(rom, mxm, device.ddc_port, &ddc);
    if (ds == NvVbiosTableStatus::Truncated) [[unlikely]] return ds;
    const uint8_t i2c = o.type == kDcbOutputDp ? ddc >> 4 : ddc & 0x0f;
    if (i2c != 0x0f) conn = (conn & ~0x000000f0u) | uint32_t{i2c} << 4;
    if (device.type != kDcbOutputAnalog && device.type != kDcbOutputTv) conf = (conf & ~0x00000030u) | (sor & 0x30u);
    uint8_t connector_type = 0;
    bool retype = true;
    switch (device.connector_type) {
      case 0x01: conf |= 0x00000004; retype = false; break;
      case 0x02: connector_type = kConnectorHdmiA; break;
      case 0x03: connector_type = kConnectorDviD; break;
      case 0x0e: conf |= 0x00010000 | 0x00000004; connector_type = kConnectorEdp; break;
      case 0x07: conf |= 0x00000004; connector_type = kConnectorEdp; break;
      default: retype = false; break;
    }
    if (retype && sis.version() >= 0x0300 && o.connector < 16) out->connectors[o.connector] = {true, connector_type};
    if (!dcb->set_output_words(index, conn, conf)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  }
  for (uint32_t d = 0; d < devices; ++d) out->unmatched_devices += offered[d] != 0x0f;
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
