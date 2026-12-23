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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

const char* rom_status_name(NvVbiosRomStatus status) {
  switch (status) {
    case NvVbiosRomStatus::Ok: return "ok";
    case NvVbiosRomStatus::Empty: return "empty image";
    case NvVbiosRomStatus::NoSignature: return "no ROM signature";
    case NvVbiosRomStatus::NoPcir: return "no PCI data structure";
    case NvVbiosRomStatus::ZeroLength: return "image of length 0";
  }
  return "unknown";
}

bool NvVbiosRom::raw16(uint64_t offset, uint16_t* out) const {
  ConstByteView b;
  if (!data_.try_subview(offset, 2, &b)) [[unlikely]] return false;
  *out = static_cast<uint16_t>(b[0] | b[1] << 8);
  return true;
}

bool NvVbiosRom::raw32(uint64_t offset, uint32_t* out) const {
  ConstByteView b;
  if (!data_.try_subview(offset, 4, &b)) [[unlikely]] return false;
  *out = uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
  return true;
}

bool NvVbiosRom::rds8(uint64_t address, int8_t* out) const {
  uint8_t value = 0;
  if (!rd8(address, &value)) [[unlikely]] return false;
  *out = static_cast<int8_t>(value);
  return true;
}

bool NvVbiosRom::rds16(uint64_t address, int16_t* out) const {
  uint16_t value = 0;
  if (!rd16(address, &value)) [[unlikely]] return false;
  *out = static_cast<int16_t>(value);
  return true;
}

bool NvVbiosRom::view(uint64_t address, uint64_t bytes, ConstByteView* out) const {
  return data_.try_subview(relocate(address), bytes, out);
}

NvVbiosRomStatus NvVbiosRom::parse_image(ConstByteView rom, uint32_t base, NvVbiosImageInfo* out) {
  NvVbiosRom reader;
  reader.data_ = rom;
  NvVbiosImageInfo info;
  info.base = base;
  if (!reader.raw16(base, &info.rom_signature)) [[unlikely]] return NvVbiosRomStatus::NoSignature;
  if (info.rom_signature != kRomSignature && info.rom_signature != kRomSignatureAlt && info.rom_signature != kRomSignatureNv) [[unlikely]]
    return NvVbiosRomStatus::NoSignature;
  uint16_t pcir_offset = 0;
  if (!reader.raw16(uint64_t{base} + 0x18, &pcir_offset)) [[unlikely]] return NvVbiosRomStatus::NoPcir;
  const uint64_t pcir = uint64_t{base} + pcir_offset;
  if (!reader.raw32(pcir, &info.pcir_signature)) [[unlikely]] return NvVbiosRomStatus::NoPcir;
  if (info.pcir_signature != kPcirSignature && info.pcir_signature != kRgisSignature && info.pcir_signature != kNpdsSignature) [[unlikely]]
    return NvVbiosRomStatus::NoPcir;
  // The PCIR fields (offsets from its start); the structure must be whole.
  ConstByteView p;
  if (!rom.try_subview(pcir, 0x18, &p)) [[unlikely]] return NvVbiosRomStatus::NoPcir;
  info.pcir = static_cast<uint32_t>(pcir);
  info.vendor_id = static_cast<uint16_t>(p[0x04] | p[0x05] << 8);
  info.device_id = static_cast<uint16_t>(p[0x06] | p[0x07] << 8);
  info.pcir_length = static_cast<uint16_t>(p[0x0a] | p[0x0b] << 8);
  info.pcir_revision = p[0x0c];
  info.class_code = uint32_t{p[0x0d]} | uint32_t{p[0x0e]} << 8 | uint32_t{p[0x0f]} << 16;
  uint32_t units = static_cast<uint32_t>(p[0x10] | p[0x11] << 8);
  info.code_revision = static_cast<uint16_t>(p[0x12] | p[0x13] << 8);
  info.type = p[0x14];
  info.last = (p[0x15] & 0x80) != 0;
  info.max_runtime_length = static_cast<uint16_t>(p[0x16] | p[0x17] << 8);
  // The NVIDIA extension, 16-byte aligned after the PCIR: its sub-image length and last flag override the PCIR's.
  const uint64_t npde = (pcir + info.pcir_length + 0x0f) & ~uint64_t{0x0f};
  uint32_t npde_signature = 0;
  ConstByteView n;
  if (reader.raw32(npde, &npde_signature) && npde_signature == kNpdeSignature && rom.try_subview(npde, 0x0b, &n)) {
    info.has_npde = true;
    info.npde_revision = static_cast<uint16_t>(n[0x04] | n[0x05] << 8);
    info.npde_length = static_cast<uint16_t>(n[0x06] | n[0x07] << 8);
    units = static_cast<uint32_t>(n[0x08] | n[0x09] << 8);
    info.last = (n[0x0a] & 0x80) != 0;
  }
  if (units == 0) [[unlikely]] return NvVbiosRomStatus::ZeroLength;
  info.size = units * kImageUnit;
  if (info.type == kImageTypeNbsi) info.last = true;   // always the last image, whatever the flags say
  info.complete = uint64_t{base} + info.size <= rom.size();
  *out = info;
  return NvVbiosRomStatus::Ok;
}

NvVbiosRomStatus NvVbiosRom::open(ConstByteView rom) {
  data_ = rom;
  image_count_ = 0;
  image0_size_ = 0;
  fwsec_address_ = 0;
  if (rom.empty()) [[unlikely]] return NvVbiosRomStatus::Empty;
  uint64_t base = 0;
  while (image_count_ < kMaxImages && base < kScanLimit) {
    NvVbiosImageInfo info;
    const NvVbiosRomStatus status = parse_image(rom, static_cast<uint32_t>(base), &info);
    if (status != NvVbiosRomStatus::Ok) {
      if (image_count_ == 0) [[unlikely]] return status;
      break;   // the chain ends at the first position that is not an image
    }
    images_[image_count_] = info;
    if (image_count_ == 0) image0_size_ = info.size;
    else if (info.type == kImageTypeFwsec && fwsec_address_ == 0) fwsec_address_ = info.base;
    ++image_count_;
    if (info.last || !info.complete) break;
    base = (base + info.size + (kImageUnit - 1)) & ~uint64_t{kImageUnit - 1};
  }
  return NvVbiosRomStatus::Ok;
}

const NvVbiosImageInfo* NvVbiosRom::find_image(uint8_t type) const {
  for (uint32_t i = 0; i < image_count_; ++i)
    if (images_[i].type == type) return &images_[i];
  return nullptr;
}

uint64_t NvVbiosRom::fwsec_section_size() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < image_count_; ++i)
    if (images_[i].type == kImageTypeFwsec) total += images_[i].size;
  return total;
}

bool NvVbiosRom::fwsec8(uint64_t offset, uint8_t* out) const {
  for (uint32_t i = 0; i < image_count_; ++i) {
    if (images_[i].type != kImageTypeFwsec) continue;
    if (offset < images_[i].size) return raw8(images_[i].base + offset, out);
    offset -= images_[i].size;
  }
  return false;
}

bool NvVbiosRom::fwsec32(uint64_t offset, uint32_t* out) const {
  uint32_t value = 0;
  for (uint32_t byte = 0; byte < 4; ++byte) {
    uint8_t b = 0;
    if (!fwsec8(offset + byte, &b)) [[unlikely]] return false;
    value |= uint32_t{b} << (8 * byte);
  }
  *out = value;
  return true;
}

bool NvVbiosRom::find(ConstByteView pattern, uint64_t from, uint32_t* offset) const {
  if (pattern.empty() || pattern.size() > data_.size()) return false;
  const uint64_t end = data_.size() - pattern.size();
  for (uint64_t at = from; at <= end; ++at) {
    if (data_[at] != pattern[0]) continue;
    if (data_.subview(at, pattern.size()).equals(pattern)) {
      *offset = static_cast<uint32_t>(at);
      return true;
    }
  }
  return false;
}

bool NvVbiosRom::sum_is_zero(ConstByteView bytes) {
  uint8_t sum = 0;
  for (const uint8_t b : bytes) sum = static_cast<uint8_t>(sum + b);
  return sum == 0;
}

bool NvVbiosRom::image_checksum_ok(uint32_t index) const {
  const NvVbiosImageInfo* info = image(index);
  ConstByteView bytes;
  if (!info || !data_.try_subview(info->base, info->size, &bytes)) [[unlikely]] return false;
  return sum_is_zero(bytes);
}

bool NvVbiosRom::locate_expansion_rom(ConstByteView file, uint32_t* offset) {
  for (uint64_t at = 0; at + 2 <= file.size() && at <= UINT32_MAX; at += kImageUnit) {
    if (file[at] != 0x55 || file[at + 1] != 0xAA) continue;
    NvVbiosImageInfo info;
    if (parse_image(file, static_cast<uint32_t>(at), &info) == NvVbiosRomStatus::Ok) {
      *offset = static_cast<uint32_t>(at);
      return true;
    }
  }
  return false;
}

}  // namespace nv_vbios
}  // namespace hardware
