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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFwsec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspFwsecStatus;

constexpr uint32_t kV2Bytes = 0x3c;          // fifteen u32
constexpr uint32_t kV3Bytes = 0x2c;
constexpr uint32_t kMapperVersion = 3;
constexpr uint32_t kMapperInitCmd = 0x2c;
constexpr uint32_t kMapperBytes = 0x30;      // through init_cmd
constexpr uint32_t kFrtsCommandBytes = 0x2c;
constexpr uint32_t kSbCommandBytes = 0x18;

// [offset, offset + size) lies inside `limit` (no wrap).
bool fits(uint64_t offset, uint64_t size, uint64_t limit) { return offset <= limit && size <= limit - offset; }

}  // namespace

const char* nv_gsp_fwsec_status_name(NvGspFwsecStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::NoTable: return "no falcon application table";
    case S::NoEntry: return "no FWSEC entry";
    case S::BadDescriptor: return "bad FWSEC descriptor";
    case S::Encrypted: return "FWSEC image encrypted";
    case S::NoSignature: return "no FWSEC signature for this fuse";
    case S::BadInterface: return "bad application interface table";
    case S::NoDmemMapper: return "no DMEM mapper";
    case S::BadMapper: return "bad DMEM mapper";
    case S::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

NvGspFwsecStatus nv_gsp_fwsec_find(ConstByteView section, uint64_t pcat_length, uint32_t table_pointer, NvGspFwsecDescriptor* out) {
  // The table (VideoBios.md 8, PMU lookup table step 1-2).
  if (table_pointer < pcat_length) [[unlikely]] return S::NoTable;
  const uint64_t table = table_pointer - pcat_length;
  if (!fits(table, 4, section.size())) [[unlikely]] return S::NoTable;
  const uint32_t header_length = get8(section, table + 1);
  const uint32_t entry_length = get8(section, table + 2);
  const uint32_t entry_count = get8(section, table + 3);
  if (header_length < 4 || entry_length < 6 || !fits(table, header_length + uint64_t{entry_length} * entry_count, section.size())) [[unlikely]] {
    return S::NoTable;
  }
  uint64_t descriptor_pointer = UINT64_MAX;
  for (uint32_t i = 0; i < entry_count; ++i) {
    const uint64_t entry = table + header_length + uint64_t{i} * entry_length;
    if (get8(section, entry) == kFwsecApplicationProduction) {
      descriptor_pointer = get32(section, entry + 2);
      break;
    }
  }
  if (descriptor_pointer == UINT64_MAX) [[unlikely]] return S::NoEntry;
  if (descriptor_pointer < pcat_length) [[unlikely]] return S::BadDescriptor;
  const uint64_t d = descriptor_pointer - pcat_length;
  if (!fits(d, 4, section.size())) [[unlikely]] return S::BadDescriptor;

  // The descriptor (8.2.1, 8.2.2).
  NvGspFwsecDescriptor desc;
  const uint32_t hdr = get32(section, d);
  desc.version = static_cast<uint8_t>(hdr >> 8);
  desc.descriptor_size = hdr >> 16;
  desc.descriptor_offset = static_cast<uint32_t>(d);
  if ((hdr & 1) == 0 || (desc.version != 2 && desc.version != 3)) [[unlikely]] return S::BadDescriptor;
  if ((hdr & 4) != 0) [[unlikely]] return S::Encrypted;
  const uint32_t fixed = desc.version == 2 ? kV2Bytes : kV3Bytes;
  if (desc.descriptor_size < fixed || !fits(d, desc.descriptor_size, section.size())) [[unlikely]] return S::BadDescriptor;
  desc.stored_size = get32(section, d + 0x04);
  if (desc.version == 2) {
    desc.interface_offset = get32(section, d + 0x10);
    desc.imem_phys_base = get32(section, d + 0x14);
    desc.imem_load_size = get32(section, d + 0x18);
    desc.imem_virt_base = get32(section, d + 0x1c);
    desc.imem_sec_base = get32(section, d + 0x20);
    desc.imem_sec_size = get32(section, d + 0x24);
    desc.dmem_offset = get32(section, d + 0x28);
    desc.dmem_phys_base = get32(section, d + 0x2c);
    desc.dmem_load_size = get32(section, d + 0x30);
    if (desc.imem_sec_size > desc.imem_load_size) [[unlikely]] return S::BadDescriptor;
  } else {
    desc.pkc_data_offset = get32(section, d + 0x08);
    desc.interface_offset = get32(section, d + 0x0c);
    desc.imem_phys_base = get32(section, d + 0x10);
    desc.imem_load_size = get32(section, d + 0x14);
    desc.imem_virt_base = get32(section, d + 0x18);
    desc.dmem_phys_base = get32(section, d + 0x1c);
    desc.dmem_load_size = get32(section, d + 0x20);
    desc.engine_id_mask = get16(section, d + 0x24);
    desc.ucode_id = get8(section, d + 0x26);
    desc.signature_count = get8(section, d + 0x27);
    desc.signature_versions = get16(section, d + 0x28);
    desc.dmem_offset = desc.imem_load_size;
    desc.signatures_offset = static_cast<uint32_t>(d + kV3Bytes);
    // The signatures sit between the fixed fields and the image, so the descriptor size must cover them.
    if (desc.ucode_id < 1 || desc.ucode_id > 16 || uint64_t{kV3Bytes} + uint64_t{desc.signature_count} * kFwsecSignatureBytes > desc.descriptor_size) [[unlikely]] {
      return S::BadDescriptor;
    }
  }
  const uint64_t image_bytes = uint64_t{desc.imem_load_size} + desc.dmem_load_size;
  const uint64_t image = d + desc.descriptor_size;
  if (image_bytes > UINT32_MAX || !fits(image, image_bytes, section.size()) || !fits(desc.dmem_offset, desc.dmem_load_size, image_bytes)) [[unlikely]] {
    return S::BadDescriptor;
  }
  desc.image_offset = static_cast<uint32_t>(image);
  desc.image_bytes = static_cast<uint32_t>(image_bytes);
  *out = desc;
  return S::Ok;
}

bool nv_gsp_fwsec_signature_index(uint16_t versions, uint8_t count, uint32_t fuse, uint32_t* index) {
  const uint32_t f = fuse ? 32u - static_cast<uint32_t>(__builtin_clz(fuse)) : 0u;
  if (f >= 16 || (versions & (1u << f)) == 0) [[unlikely]] return false;
  const uint32_t below = static_cast<uint32_t>(__builtin_popcount(versions & ((1u << f) - 1)));
  if (below >= count) [[unlikely]] return false;
  *index = below;
  return true;
}

NvGspFwsecStatus NvGspFwsecImage::prepare(ConstByteView section, const NvGspFwsecDescriptor& desc, uint32_t command, uint64_t frts_address,
                                          uint64_t frts_size, uint32_t gsp_fuse) {
  image_.clear();
  if ((command != kFwsecCommandFrts && command != kFwsecCommandSb) || !fits(desc.image_offset, desc.image_bytes, section.size()) ||
      !fits(desc.dmem_offset, desc.dmem_load_size, desc.image_bytes)) [[unlikely]] {
    return S::BadDescriptor;
  }
  if (command == kFwsecCommandFrts && (((frts_address | frts_size) & 0xfff) != 0 || (frts_address >> 12) > UINT32_MAX || (frts_size >> 12) > UINT32_MAX)) [[unlikely]] {
    return S::BadDescriptor;
  }
  // v3 loads ALIGN(DMEMLoadSize, 256) of DMEM: the padding is zero.
  const uint64_t dmem_padded = desc.version == 3 ? (uint64_t{desc.dmem_load_size} + 255) & ~uint64_t{255} : desc.dmem_load_size;
  const uint64_t total = desc.version == 3 ? uint64_t{desc.dmem_offset} + dmem_padded : desc.image_bytes;
  if (!image_.append(section.subview(desc.image_offset, desc.image_bytes)) || !image_.put_zeros(total - desc.image_bytes)) [[unlikely]] {
    image_.clear();
    return S::OutOfMemory;
  }
  const ByteView dmem = image_.writable_view().subview(desc.dmem_offset, desc.dmem_load_size);
  auto fail = [&](NvGspFwsecStatus status) {
    image_.clear();
    return status;
  };

  if (desc.version == 3) {
    uint32_t index = 0;
    if (!nv_gsp_fwsec_signature_index(desc.signature_versions, desc.signature_count, gsp_fuse, &index)) [[unlikely]] return fail(S::NoSignature);
    if (!fits(desc.pkc_data_offset, kFwsecSignatureBytes, dmem.size())) [[unlikely]] return fail(S::BadDescriptor);
    (void)dmem.subview(desc.pkc_data_offset, kFwsecSignatureBytes).copy_from(section.subview(desc.signatures_offset + uint64_t{index} * kFwsecSignatureBytes, kFwsecSignatureBytes));
    signature_index_ = index;
  }

  // The application-interface table (8.2.3).
  const uint64_t table = desc.interface_offset;
  if (!fits(table, 4, dmem.size()) || get8(dmem, table) != 1) [[unlikely]] return fail(S::BadInterface);
  const uint32_t header_size = get8(dmem, table + 1);
  const uint32_t entry_size = get8(dmem, table + 2);
  const uint32_t entry_count = get8(dmem, table + 3);
  if (header_size < 4 || entry_size < 8 || !fits(table, header_size + uint64_t{entry_size} * entry_count, dmem.size())) [[unlikely]] {
    return fail(S::BadInterface);
  }
  uint64_t mapper = UINT64_MAX;
  for (uint32_t i = 0; i < entry_count; ++i) {
    const uint64_t entry = table + header_size + uint64_t{i} * entry_size;
    if (get32(dmem, entry) == kFwsecAppIfDmemMapper) {
      mapper = get32(dmem, entry + 4);
      break;
    }
  }
  if (mapper == UINT64_MAX) [[unlikely]] return fail(S::NoDmemMapper);
  if (!fits(mapper, kMapperBytes, dmem.size()) || get16(dmem, mapper + 4) != kMapperVersion) [[unlikely]] return fail(S::BadMapper);
  const uint32_t in_offset = get32(dmem, mapper + 0x08);
  const uint32_t in_size = get32(dmem, mapper + 0x0c);
  const uint32_t needed = command == kFwsecCommandFrts ? kFrtsCommandBytes : kSbCommandBytes;
  if (in_size < needed || !fits(in_offset, needed, dmem.size())) [[unlikely]] return fail(S::BadMapper);

  put32(dmem, mapper + kMapperInitCmd, command);
  const ByteView cmd = dmem.subview(in_offset, needed);
  put32(cmd, 0x00, 1);    // read_vbios.ver
  put32(cmd, 0x04, 24);   // read_vbios.hdr
  put64(cmd, 0x08, 0);    // read_vbios.addr
  put32(cmd, 0x10, 0);    // read_vbios.size
  put32(cmd, 0x14, 2);    // read_vbios.flags
  if (command == kFwsecCommandFrts) {
    put32(cmd, 0x18, 1);    // frts_region.ver
    put32(cmd, 0x1c, 20);   // frts_region.hdr
    put32(cmd, 0x20, static_cast<uint32_t>(frts_address >> 12));
    put32(cmd, 0x24, static_cast<uint32_t>(frts_size >> 12));
    put32(cmd, 0x28, 2);    // FB
  }
  imem_bytes_ = desc.imem_load_size;
  dmem_offset_ = desc.dmem_offset;
  dmem_bytes_ = static_cast<uint32_t>(desc.version == 3 ? dmem_padded : desc.dmem_load_size);
  command_offset_ = in_offset;
  return S::Ok;
}

}  // namespace hardware::nv_gsp
