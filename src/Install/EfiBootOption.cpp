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

#include "Install/EfiBootOption.hpp"
#include "Utility/ByteStream.hpp"

namespace install {

namespace {

constexpr uint8_t kMediaType = 0x04, kHardDriveSubtype = 0x01, kFilePathSubtype = 0x04;
constexpr uint8_t kEndType = 0x7F, kEndEntireSubtype = 0xFF;
constexpr uint16_t kHardDriveLength = 42;
constexpr uint8_t kGptFormat = 0x02, kGuidSignature = 0x02;

// Reads the Hard Drive node's body (after its 4-byte header). False for an MBR partition.
bool read_hard_drive(ConstByteView node, HardDriveNode* out) {
  if (node.size() != kHardDriveLength) [[unlikely]] return false;
  ByteReader r(node.subview(4));
  HardDriveNode hd;
  hd.partition_number = r.le32();
  hd.start_block = r.le64();
  hd.block_count = r.le64();
  if (!r.read_into(ByteView(hd.partition_guid.bytes))) [[unlikely]] return false;
  const uint8_t format = r.u8(), signature = r.u8();
  if (!r.ok() || format != kGptFormat || signature != kGuidSignature) return false;
  *out = hd;
  return true;
}

// Walks the nodes of one device path instance: `visit(type, subtype, node)` for each node before End. False when the path is malformed.
template <class F>
bool walk(ConstByteView path, F&& visit) {
  uint64_t at = 0;
  for (;;) {
    ConstByteView header;
    if (!path.try_subview(at, 4, &header)) [[unlikely]] return false;
    const uint8_t type = header[0], subtype = header[1];
    const uint16_t length = uint16_t(header[2] | header[3] << 8);
    ConstByteView node;
    if (length < 4 || !path.try_subview(at, length, &node)) [[unlikely]] return false;
    if (type == kEndType) return true;   // (End of this instance or of the whole path: either ends what this looks at)
    if (!visit(type, subtype, node)) return true;
    at += length;
  }
}

}  // namespace

bool find_hard_drive_node(ConstByteView device_path, HardDriveNode* out) {
  bool found = false;
  const bool well_formed = walk(device_path, [&](uint8_t type, uint8_t subtype, ConstByteView node) {
    if (type == kMediaType && subtype == kHardDriveSubtype && read_hard_drive(node, out)) {
      found = true;
      return false;
    }
    return true;
  });
  return well_formed && found;
}

bool build_load_option(StringView description, const HardDriveNode& partition, StringView file_path, ByteBuffer* out) {
  out->clear();
  const uint64_t file_node = 4 + (file_path.size() + 1) * 2;
  const uint64_t path_length = kHardDriveLength + file_node + 4;
  if (file_node > 0xFFFF || path_length > 0xFFFF) [[unlikely]] return false;
  const uint64_t total = 4 + 2 + (description.size() + 1) * 2 + path_length;
  if (!out->put_zeros(total)) [[unlikely]] return false;
  ByteWriter w(out->writable_view());
  w.le32(kLoadOptionActive);
  w.le16(uint16_t(path_length));
  for (char c : description) w.le16(uint8_t(c));
  w.le16(0);
  // HD(number, GPT, GUID, start, size)
  w.u8(kMediaType);
  w.u8(kHardDriveSubtype);
  w.le16(kHardDriveLength);
  w.le32(partition.partition_number);
  w.le64(partition.start_block);
  w.le64(partition.block_count);
  w.bytes(ConstByteView(partition.partition_guid.bytes));
  w.u8(kGptFormat);
  w.u8(kGuidSignature);
  // File(path)
  w.u8(kMediaType);
  w.u8(kFilePathSubtype);
  w.le16(uint16_t(file_node));
  for (char c : file_path) w.le16(uint8_t(c));
  w.le16(0);
  // End
  w.u8(kEndType);
  w.u8(kEndEntireSubtype);
  w.le16(4);
  return w.ok() && w.position() == total;
}

bool parse_load_option(ConstByteView option, LoadOptionInfo* out) {
  ByteReader r(option);
  LoadOptionInfo info;
  info.attributes = r.le32();
  const uint16_t path_length = r.le16();
  if (!r.ok()) [[unlikely]] return false;
  // The description: UCS-2 up to its NUL.
  for (;;) {
    const uint16_t c = r.le16();
    if (!r.ok()) [[unlikely]] return false;
    if (c == 0) break;
    if (info.description.size() < info.description.capacity()) info.description.push_back(c < 0x80 ? char(c) : '?');
  }
  ConstByteView path;
  if (!option.try_subview(r.position(), path_length, &path)) [[unlikely]] return false;
  bool well_formed = walk(path, [&](uint8_t type, uint8_t subtype, ConstByteView node) {
    if (type == kMediaType && subtype == kHardDriveSubtype && read_hard_drive(node, &info.partition)) {
      info.has_partition = true;
      return false;
    }
    return true;
  });
  if (!well_formed) [[unlikely]] return false;
  *out = info;
  return true;
}

bool boot_order_with_first(ConstByteView order, uint16_t number, ByteBuffer* out) {
  out->clear();
  const uint8_t first[2] = {uint8_t(number), uint8_t(number >> 8)};
  if (!out->append(ConstByteView(first))) [[unlikely]] return false;
  if (order.size() % 2 != 0) return true;
  for (uint64_t at = 0; at + 1 < order.size(); at += 2) {
    const uint16_t entry = uint16_t(order[at] | order[at + 1] << 8);
    if (entry == number) continue;
    if (!out->append(order.subview(at, 2))) [[unlikely]] return false;
  }
  return true;
}

void boot_variable_name(uint16_t number, uint16_t (&name)[9]) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  name[0] = 'B';
  name[1] = 'o';
  name[2] = 'o';
  name[3] = 't';
  for (uint32_t i = 0; i < 4; ++i) name[4 + i] = uint16_t(kHex[(number >> (12 - 4 * i)) & 0xF]);
  name[8] = 0;
}

void format_guid(const hardware::Guid& guid, FixedString<37>* out) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  static constexpr uint8_t kOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  out->clear();
  for (uint32_t i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out->push_back('-');
    const uint8_t b = guid.bytes[kOrder[i]];
    out->push_back(kHex[b >> 4]);
    out->push_back(kHex[b & 0xF]);
  }
}

StringView default_boot_program() {
#if defined(__x86_64__)
  return "\\EFI\\BOOT\\BOOTX64.EFI";
#elif defined(__aarch64__)
  return "\\EFI\\BOOT\\BOOTAA64.EFI";
#elif defined(__riscv) && __riscv_xlen == 64
  return "\\EFI\\BOOT\\BOOTRISCV64.EFI";
#elif defined(__loongarch64)
  return "\\EFI\\BOOT\\BOOTLOONGARCH64.EFI";
#else
#error "no removable-media boot program name for this architecture"
#endif
}

}  // namespace install
