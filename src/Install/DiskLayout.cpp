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

#include "Install/DiskLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Crc32.hpp"

namespace install {

namespace {

constexpr uint32_t kEntryCount = 128;
constexpr uint32_t kEntryBytes = 128;
constexpr uint32_t kArrayBytes = kEntryCount * kEntryBytes;
constexpr uint32_t kHeaderBytes = 92;
constexpr uint32_t kNameChars = 36;

bool valid_block_size(uint32_t block_size) { return block_size >= 512 && block_size <= 4096 && (block_size & (block_size - 1)) == 0; }

uint64_t array_blocks(uint32_t block_size) { return (kArrayBytes + block_size - 1) / block_size; }

// One GPT header in a block of its own: at `self`, pointing at the other copy and at its entry array.
bool header_block(ByteView block, uint64_t self, uint64_t alternate, uint64_t first_usable, uint64_t last_usable, const hardware::Guid& disk,
                  uint64_t entries_lba, uint32_t array_crc) {
  block.fill(0);
  ByteWriter w(block);
  w.bytes(text_bytes("EFI PART"));
  w.le32(0x00010000);         // revision 1.0
  w.le32(kHeaderBytes);
  w.le32(0);                  // the header's CRC, filled in below
  w.le32(0);                  // reserved
  w.le64(self);
  w.le64(alternate);
  w.le64(first_usable);
  w.le64(last_usable);
  w.bytes(ConstByteView(disk.bytes));
  w.le64(entries_lba);
  w.le32(kEntryCount);
  w.le32(kEntryBytes);
  w.le32(array_crc);
  if (!w.ok() || w.position() != kHeaderBytes) [[unlikely]] return false;
  const uint32_t crc = crc32(block.first(kHeaderBytes));
  const uint8_t bytes[4] = {uint8_t(crc), uint8_t(crc >> 8), uint8_t(crc >> 16), uint8_t(crc >> 24)};
  block.subview(16, 4).copy_from(ConstByteView(bytes));
  return true;
}

}  // namespace

bool zero_blocks(allocators::IAllocator& allocator, hardware::IStorageDevice& device, uint64_t lba, uint64_t count) {
  const hardware::StorageInfo info = device.info();
  if (info.write_zeroes && device.write_zeroes(lba, count)) return true;
  constexpr uint64_t kChunkBytes = 256 * 1024;
  const uint64_t chunk_blocks = kChunkBytes / info.block_size;
  ByteBuffer zeros(allocator);
  if (!zeros.put_zeros((count < chunk_blocks ? count : chunk_blocks) * info.block_size)) [[unlikely]] return false;
  while (count > 0) {
    const uint64_t now = count < chunk_blocks ? count : chunk_blocks;
    if (!device.write(lba, zeros.view().first(now * info.block_size))) [[unlikely]] return false;
    lba += now;
    count -= now;
  }
  return true;
}

hardware::Guid random_guid(const uint8_t (&random)[16]) {
  hardware::Guid guid;
  for (uint32_t i = 0; i < 16; ++i) guid.bytes[i] = random[i];
  guid.bytes[7] = uint8_t((guid.bytes[7] & 0x0F) | 0x40);   // version 4 (the high byte of the little-endian third field)
  guid.bytes[8] = uint8_t((guid.bytes[8] & 0x3F) | 0x80);   // variant 10
  return guid;
}

uint64_t fat32_max_blocks(uint32_t block_size) {
  if (!valid_block_size(block_size)) [[unlikely]] return 0;
  const uint64_t by_clusters = 0x0FFFFFF4ull * (32ull * 1024) / block_size;   // (every cluster of the largest size, 32 KiB)
  return by_clusters < 0xFFFFFFFFull ? by_clusters : 0xFFFFFFFFull;
}

LayoutStatus plan_install_layout(uint32_t block_size, uint64_t block_count, InstallLayout* out) {
  if (!valid_block_size(block_size)) [[unlikely]] return LayoutStatus::BadBlockSize;
  if (block_count > UINT64_MAX / block_size || block_count * block_size < kMinimumDiskBytes) [[unlikely]] return LayoutStatus::TooSmall;
  const uint64_t align = kAlignmentBytes / block_size;
  const uint64_t array = array_blocks(block_size);
  const uint64_t last_usable = block_count - 2 - array;   // (the backup header in the last block, its array before it)
  InstallLayout layout;
  layout.block_size = block_size;
  layout.block_count = block_count;
  layout.esp_first = align;                                // (past the protective MBR, the primary header and its array)
  layout.esp_blocks = kEspBytes / block_size;
  layout.root_first = layout.esp_first + layout.esp_blocks;
  const uint64_t root_end = (last_usable + 1) / align * align;
  if (root_end <= layout.root_first) [[unlikely]] return LayoutStatus::TooSmall;
  const uint64_t largest = fat32_max_blocks(block_size) / align * align;
  layout.root_blocks = root_end - layout.root_first < largest ? root_end - layout.root_first : largest;
  layout.unused_blocks = last_usable + 1 - (layout.root_first + layout.root_blocks);
  *out = layout;
  return LayoutStatus::Ok;
}

bool erase_partition_tables(allocators::IAllocator& allocator, hardware::IStorageDevice& device) {
  const hardware::StorageInfo info = device.info();
  if (!valid_block_size(info.block_size)) [[unlikely]] return false;
  const uint64_t head = 2 + array_blocks(info.block_size), tail = 1 + array_blocks(info.block_size);
  if (info.block_count < head + tail) [[unlikely]] return false;
  return zero_blocks(allocator, device, 0, head) && zero_blocks(allocator, device, info.block_count - tail, tail);
}

bool write_gpt(allocators::IAllocator& allocator, hardware::IStorageDevice& device, const hardware::Guid& disk_guid, ArrayView<const GptPartition> partitions) {
  const hardware::StorageInfo info = device.info();
  const uint32_t bs = info.block_size;
  if (!valid_block_size(bs) || partitions.size() > kEntryCount) [[unlikely]] return false;
  const uint64_t array = array_blocks(bs);
  if (info.block_count < 2 * (array + 1) + 2) [[unlikely]] return false;
  const uint64_t last = info.block_count - 1;
  const uint64_t first_usable = 2 + array, last_usable = last - 1 - array;

  for (uint64_t i = 0; i < partitions.size(); ++i) {
    const GptPartition& p = partitions[i];
    if (p.first_block < first_usable || p.last_block > last_usable || p.first_block > p.last_block || p.name.size() > kNameChars) [[unlikely]]
      return false;
    for (uint64_t j = 0; j < i; ++j)
      if (p.first_block <= partitions[j].last_block && partitions[j].first_block <= p.last_block) [[unlikely]] return false;
  }

  // The entry array, padded to whole blocks.
  ByteBuffer entries(allocator);
  if (!entries.put_zeros(array * bs)) [[unlikely]] return false;
  ByteWriter w(entries.writable_view());
  for (const GptPartition& p : partitions) {
    w.bytes(ConstByteView(p.type.bytes));
    w.bytes(ConstByteView(p.unique.bytes));
    w.le64(p.first_block);
    w.le64(p.last_block);
    w.le64(p.attributes);
    for (uint32_t c = 0; c < kNameChars; ++c) w.le16(c < p.name.size() ? uint8_t(p.name[c]) : 0);
  }
  if (!w.ok()) [[unlikely]] return false;
  const uint32_t array_crc = crc32(entries.view().first(kArrayBytes));

  ByteBuffer block(allocator);
  if (!block.put_zeros(bs)) [[unlikely]] return false;
  const ByteView b = block.writable_view();
  // The backup first, then the primary, then the protective MBR: a disk is only seen as GPT once its MBR says so.
  if (!device.write(last - array, entries.view())) [[unlikely]] return false;
  if (!header_block(b, last, 1, first_usable, last_usable, disk_guid, last - array, array_crc) || !device.write(last, block.view())) [[unlikely]] return false;
  if (!device.write(2, entries.view())) [[unlikely]] return false;
  if (!header_block(b, 1, last, first_usable, last_usable, disk_guid, 2, array_crc) || !device.write(1, block.view())) [[unlikely]] return false;

  // The protective MBR: one partition of type 0xEE over the whole disk (or as much of it as 32 bits count), CHS fields at their maximum.
  b.fill(0);
  ByteWriter mbr(b.subview(446, 16));
  mbr.u8(0x00);                       // not active
  mbr.u8(0x00); mbr.u8(0x02); mbr.u8(0x00);   // CHS of LBA 1
  mbr.u8(0xEE);
  mbr.u8(0xFF); mbr.u8(0xFF); mbr.u8(0xFF);
  mbr.le32(1);
  mbr.le32(last < 0xFFFFFFFFull ? uint32_t(last) : 0xFFFFFFFFu);
  if (!mbr.ok()) [[unlikely]] return false;
  b[510] = 0x55;
  b[511] = 0xAA;
  if (!device.write(0, block.view())) [[unlikely]] return false;
  return device.flush();
}

}  // namespace install
