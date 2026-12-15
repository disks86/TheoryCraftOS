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

#include "Install/Fat32Format.hpp"
#include "Install/DiskLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace install {

namespace {

constexpr uint32_t kMinClusters = 65525;          // fewer is FAT16 by definition
constexpr uint32_t kMaxClusters = 0x0FFFFFF4;     // cluster numbers 2..0x0FFFFFF5; 0x0FFFFFF7 is "bad", above is end of chain
constexpr uint32_t kFatCount = 2;
constexpr uint32_t kRootCluster = 2;
constexpr uint32_t kFsInfoSector = 1, kBackupBootSector = 6;

// Default cluster sizes by volume size (Windows' format, which mkfs.fat follows closely).
uint32_t default_cluster_bytes(uint64_t volume_bytes) {
  constexpr uint64_t GiB = 1ull << 30;
  return volume_bytes < 8 * GiB ? 4096 : volume_bytes < 16 * GiB ? 8192 : volume_bytes < 32 * GiB ? 16384 : 32768;
}

// The geometry for one cluster size; false when the clusters do not make a FAT32 volume.
bool geometry_for(uint32_t bs, uint32_t total, uint32_t spc, Fat32Geometry* out) {
  uint32_t reserved = 32;
  uint32_t fat = 1;
  for (uint32_t round = 0; round < 64; ++round) {
    // The data area starts on a cluster boundary: the reserved area takes up the slack.
    const uint64_t unpadded = uint64_t{reserved} + uint64_t{kFatCount} * fat;
    const uint64_t padded = (unpadded + spc - 1) / spc * spc;
    const uint64_t data_start = padded;
    if (data_start >= total) [[unlikely]] return false;
    const uint64_t clusters = (total - data_start) / spc;
    const uint64_t need = ((clusters + 2) * 4 + bs - 1) / bs;
    if (need <= fat) {
      if (clusters < kMinClusters || clusters > kMaxClusters) return false;
      out->bytes_per_sector = bs;
      out->sectors_per_cluster = spc;
      out->reserved_sectors = uint32_t(reserved + (padded - unpadded));
      out->fat_sectors = fat;
      out->total_sectors = total;
      out->cluster_count = uint32_t(clusters);
      return true;
    }
    fat = uint32_t(need);
  }
  return false;   // (it converges in a few rounds; this is never reached for sizes that fit in 32 bits)
}

void put_label(ByteWriter& w, StringView label) {
  if (label.empty()) {
    w.bytes(text_bytes("NO NAME    "));
    return;
  }
  for (uint64_t i = 0; i < 11; ++i) {
    char c = i < label.size() ? label[i] : ' ';
    if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    // (what a short name may hold: letters, digits, space and these marks; anything else becomes '_')
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' ||
                    c == '\'' || c == '(' || c == ')' || c == '-' || c == '@' || c == '^' || c == '_' || c == '`' || c == '{' || c == '}' || c == '~';
    w.u8(uint8_t(ok ? c : '_'));
  }
}

}  // namespace

const char* format_status_name(FormatStatus status) {
  switch (status) {
    case FormatStatus::Ok: return "ok";
    case FormatStatus::BadBlockSize: return "unsupported sector size";
    case FormatStatus::TooSmall: return "too small for FAT32";
    case FormatStatus::TooLarge: return "too large for FAT32";
    case FormatStatus::OutOfRange: return "outside the disk";
    case FormatStatus::IoError: return "the disk could not be written";
    case FormatStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

FormatStatus plan_fat32(uint32_t block_size, uint64_t block_count, Fat32Geometry* out) {
  if (block_size < 512 || block_size > 4096 || (block_size & (block_size - 1)) != 0) [[unlikely]] return FormatStatus::BadBlockSize;
  if (block_count > fat32_max_blocks(block_size)) [[unlikely]] return FormatStatus::TooLarge;
  const uint32_t total = uint32_t(block_count);
  uint32_t cluster_bytes = default_cluster_bytes(block_count * block_size);
  if (cluster_bytes < block_size) cluster_bytes = block_size;
  // From the default down to one sector a cluster, the first size that gives enough clusters (a smaller volume needs smaller clusters).
  for (; cluster_bytes >= block_size; cluster_bytes /= 2)
    if (geometry_for(block_size, total, cluster_bytes / block_size, out)) return FormatStatus::Ok;
  // (or up, for a volume so large that the default makes too many: only past what fat32_max_blocks allows, so not reached)
  return FormatStatus::TooSmall;
}

FormatStatus format_fat32(allocators::IAllocator& allocator, hardware::IStorageDevice& device, uint64_t first_block, uint64_t block_count,
                          StringView label, uint32_t volume_id) {
  const hardware::StorageInfo info = device.info();
  Fat32Geometry g;
  const FormatStatus planned = plan_fat32(info.block_size, block_count, &g);
  if (planned != FormatStatus::Ok) [[unlikely]] return planned;
  if (first_block > info.block_count || block_count > info.block_count - first_block) [[unlikely]] return FormatStatus::OutOfRange;
  const uint32_t bs = g.bytes_per_sector;

  // Everything the volume's structures live in starts as zeros: the reserved area, both FATs and the root directory's cluster.
  const uint64_t root_sector = uint64_t{g.reserved_sectors} + uint64_t{kFatCount} * g.fat_sectors;
  if (!zero_blocks(allocator, device, first_block, root_sector + g.sectors_per_cluster)) [[unlikely]] return FormatStatus::IoError;

  ByteBuffer sector(allocator);
  if (!sector.put_zeros(bs)) [[unlikely]] return FormatStatus::OutOfMemory;
  const ByteView s = sector.writable_view();

  // The boot sector (BPB of FAT32), written at 0 and as its backup at 6.
  {
    ByteWriter w(s);
    w.u8(0xEB); w.u8(0x58); w.u8(0x90);               // jmp short to the boot code at 0x5A
    w.bytes(text_bytes("MSWIN4.1"));                  // (the OEM name the specification recommends for compatibility)
    w.le16(uint16_t(bs));
    w.u8(uint8_t(g.sectors_per_cluster));
    w.le16(uint16_t(g.reserved_sectors));
    w.u8(kFatCount);
    w.le16(0);                                        // root entries: none, FAT32's root is a cluster chain
    w.le16(0);                                        // 16-bit sector count: unused
    w.u8(0xF8);                                       // media: fixed disk
    w.le16(0);                                        // 16-bit FAT size: unused
    w.le16(63);                                       // sectors per track and heads, for software that still reads them
    w.le16(255);
    w.le32(first_block < 0xFFFFFFFFull ? uint32_t(first_block) : 0xFFFFFFFFu);   // hidden sectors: where the partition starts
    w.le32(g.total_sectors);
    w.le32(g.fat_sectors);
    w.le16(0);                                        // extended flags: the FATs are mirrored
    w.le16(0);                                        // version 0.0
    w.le32(kRootCluster);
    w.le16(kFsInfoSector);
    w.le16(kBackupBootSector);
    w.zeros(12);
    w.u8(0x80);                                       // drive number
    w.u8(0);
    w.u8(0x29);                                       // extended boot signature: the next three fields are there
    w.le32(volume_id);
    put_label(w, label);
    w.bytes(text_bytes("FAT32   "));
    // Boot code for a machine that starts this volume as a BIOS would: stop. (The OS starts from UEFI; nothing boots from here.)
    w.u8(0xFA); w.u8(0xF4); w.u8(0xEB); w.u8(0xFD);   // cli; hlt; jmp to the hlt
    if (!w.ok()) [[unlikely]] return FormatStatus::OutOfMemory;
    s[510] = 0x55;
    s[511] = 0xAA;
  }
  if (!device.write(first_block, sector.view()) || !device.write(first_block + kBackupBootSector, sector.view())) [[unlikely]] return FormatStatus::IoError;

  // FSInfo at 1 and its backup at 7: the free cluster count (all but the root's) and where to look for the next free one.
  s.fill(0);
  {
    ByteWriter w(s);
    w.le32(0x41615252);
    w.zeros(480);
    w.le32(0x61417272);
    w.le32(g.cluster_count - 1);
    w.le32(kRootCluster + 1);
    w.zeros(12);
    w.le32(0xAA550000);
    if (!w.ok()) [[unlikely]] return FormatStatus::OutOfMemory;
  }
  if (!device.write(first_block + kFsInfoSector, sector.view()) || !device.write(first_block + kBackupBootSector + 1, sector.view())) [[unlikely]]
    return FormatStatus::IoError;

  // The first sector of each FAT: the media descriptor in entry 0, entry 1 with the clean-shutdown and no-errors bits set, and the root
  // directory's cluster as a chain of one.
  s.fill(0);
  {
    ByteWriter w(s);
    w.le32(0x0FFFFFF8);
    w.le32(0x0FFFFFFF);
    w.le32(0x0FFFFFFF);
    if (!w.ok()) [[unlikely]] return FormatStatus::OutOfMemory;
  }
  for (uint32_t f = 0; f < kFatCount; ++f)
    if (!device.write(first_block + g.reserved_sectors + uint64_t{f} * g.fat_sectors, sector.view())) [[unlikely]] return FormatStatus::IoError;

  // The root directory: the volume label as its first entry (where Windows and Linux read it from).
  s.fill(0);
  if (!label.empty()) {
    ByteWriter w(s);
    put_label(w, label);
    w.u8(0x08);                                       // ATTR_VOLUME_ID
    if (!w.ok()) [[unlikely]] return FormatStatus::OutOfMemory;
  }
  if (!device.write(first_block + root_sector, sector.view())) [[unlikely]] return FormatStatus::IoError;
  return device.flush() ? FormatStatus::Ok : FormatStatus::IoError;
}

}  // namespace install
