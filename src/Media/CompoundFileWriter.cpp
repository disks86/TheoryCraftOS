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

#include "Media/CompoundFileWriter.hpp"
#include "Utility/ByteStream.hpp"

namespace media {

namespace {

constexpr uint32_t kSectorBytes = 512, kMiniBytes = 64, kMiniCutoff = 4096, kEntryBytes = 128;
constexpr uint32_t kPerSector = kSectorBytes / 4;            // allocation table entries in a sector
constexpr uint32_t kHeaderDifat = 109;                       // FAT sector numbers the header holds
constexpr uint32_t kFreeSector = 0xFFFFFFFFu, kEndOfChain = 0xFFFFFFFEu, kFatSector = 0xFFFFFFFDu, kDifatSector = 0xFFFFFFFCu;
constexpr uint32_t kNoStream = 0xFFFFFFFFu;
constexpr uint8_t kTypeStream = 2, kTypeRoot = 5, kRed = 0, kBlack = 1;
constexpr uint8_t kSignature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};

constexpr uint64_t round_up(uint64_t value, uint64_t unit) { return (value + unit - 1) / unit; }

// The upper case of a UTF-16 code unit as the directory compares names: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic (the letters
// stream names are written in). Other code units compare as they are.
constexpr uint16_t upper(uint16_t unit) {
  if (static_cast<uint16_t>(unit - 'a') < 26) return static_cast<uint16_t>(unit - 32);
  if (unit >= 0xE0 && unit <= 0xFE && unit != 0xF7) return static_cast<uint16_t>(unit - 32);
  if (unit == 0xFF) return 0x178;
  if (unit >= 0x100 && unit <= 0x17F && unit != 0x130 && unit != 0x131 && unit != 0x138 && unit != 0x149 && unit != 0x17F) {
    // Pairs of capital and small letters: even capital, odd small, except 0x139..0x148 and 0x179..0x17E, where the capital is odd.
    const bool odd_capital = (unit >= 0x139 && unit <= 0x148) || (unit >= 0x179 && unit <= 0x17E);
    return static_cast<uint16_t>((unit & 1) != odd_capital ? unit - 1 : unit);
  }
  if (unit >= 0x3B1 && unit <= 0x3C9 && unit != 0x3C2) return static_cast<uint16_t>(unit - 32);
  if (unit >= 0x430 && unit <= 0x44F) return static_cast<uint16_t>(unit - 32);
  if (unit >= 0x450 && unit <= 0x45F) return static_cast<uint16_t>(unit - 80);
  return unit;
}

// [MS-CFB] 2.6.4: the shorter name comes first; names of one length compare by their upper-cased code units.
int32_t compare_names(ArrayView<const uint16_t> a, ArrayView<const uint16_t> b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const uint16_t x = upper(a[i]), y = upper(b[i]);
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

// The UTF-16 form of a UTF-8 name. False if it is not valid UTF-8 or longer than `units`.
bool to_utf16(StringView text, ArrayView<uint16_t> units, uint32_t* count) {
  uint32_t n = 0;
  for (uint64_t at = 0; at < text.size();) {
    const uint8_t c = static_cast<uint8_t>(text[at]);
    const uint32_t length = c < 0x80 ? 1 : c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 ? (c < 0xF0 ? 3 : 0) : c >= 0xC2 ? 2 : 0;
    if (length == 0 || length > text.size() - at) [[unlikely]] return false;
    uint32_t code_point = length == 1 ? c : c & (0xFFu >> (length + 1));
    for (uint32_t k = 1; k < length; ++k) {
      const uint8_t next = static_cast<uint8_t>(text[at + k]);
      if ((next & 0xC0) != 0x80) [[unlikely]] return false;
      code_point = (code_point << 6) | (next & 0x3F);
    }
    constexpr uint32_t minimum[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (code_point < minimum[length] || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) [[unlikely]] return false;
    at += length;
    if (code_point >= 0x10000) {
      if (units.size() - n < 2) [[unlikely]] return false;
      units[n++] = static_cast<uint16_t>(0xD800 + ((code_point - 0x10000) >> 10));
      units[n++] = static_cast<uint16_t>(0xDC00 + ((code_point - 0x10000) & 0x3FF));
    } else {
      if (n == units.size()) [[unlikely]] return false;
      units[n++] = static_cast<uint16_t>(code_point);
    }
  }
  *count = n;
  return true;
}

// The links of one directory entry.
struct Node {
  uint32_t left = kNoStream, right = kNoStream;
  uint32_t depth = 0;
};

// Makes the sorted entries [from, to) of `order` a balanced tree: the middle one is the root of the range. Returns the root's entry number.
// (The depth is at most log2(4096) + 1, so the recursion is shallow.)
uint32_t build_tree(ArrayView<const uint32_t> order, uint64_t from, uint64_t to, uint32_t depth, ArrayView<Node> nodes, uint32_t* deepest) {
  if (from >= to) return kNoStream;
  const uint64_t middle = from + (to - from) / 2;
  const uint32_t entry = order[middle];
  Node& node = nodes[entry];
  node.depth = depth;
  *deepest = depth > *deepest ? depth : *deepest;
  node.left = build_tree(order, from, middle, depth + 1, nodes, deepest);
  node.right = build_tree(order, middle + 1, to, depth + 1, nodes, deepest);
  return entry;
}

}  // namespace

CompoundWriteStatus CompoundFileWriter::add_stream(StringView name, ConstByteView data) {
  Stream stream;
  if (!to_utf16(name, ArrayView<uint16_t>(stream.name).first(31), &stream.name_units) || stream.name_units == 0) [[unlikely]] return CompoundWriteStatus::BadName;
  for (uint32_t i = 0; i < stream.name_units; ++i) {
    const uint16_t unit = stream.name[i];
    if (unit == '/' || unit == '\\' || unit == ':' || unit == '!') [[unlikely]] return CompoundWriteStatus::BadName;
  }
  const ArrayView<const uint16_t> units = ArrayView<const uint16_t>(stream.name).first(stream.name_units);
  for (const Stream& other : streams_.view())
    if (compare_names(ArrayView<const uint16_t>(other.name).first(other.name_units), units) == 0) [[unlikely]] return CompoundWriteStatus::Duplicate;
  if (streams_.count() >= kMaxStreams || data.size() > kMaxBytes - data_.size()) [[unlikely]] return CompoundWriteStatus::TooLarge;
  stream.offset = data_.size();
  stream.size = data.size();
  if (!streams_.reserve(streams_.count() + 1) || !data_.append(data)) [[unlikely]] {
    data_.truncate(stream.offset);
    return CompoundWriteStatus::OutOfMemory;
  }
  (void)streams_.push_back(stream);   // (room was reserved)
  return CompoundWriteStatus::Ok;
}

CompoundWriteStatus CompoundFileWriter::finish(ByteBuffer* out) const {
  out->clear();
  allocators::IAllocator& allocator = data_.allocator();
  const ArrayView<const Stream> streams = streams_.view();
  const uint32_t entries = static_cast<uint32_t>(streams.size()) + 1;   // the root first, then the streams in the order they came

  // What the sectors hold, in this order: the allocation table, the DIFAT, the directory, the mini allocation table, the mini stream, then
  // the large streams one after the other.
  uint64_t mini_sectors = 0, large_sectors = 0;
  for (const Stream& stream : streams) {
    if (stream.size < kMiniCutoff) mini_sectors += round_up(stream.size, kMiniBytes);
    else large_sectors += round_up(stream.size, kSectorBytes);
  }
  const uint64_t directory_sectors = round_up(entries, kSectorBytes / kEntryBytes);
  const uint64_t mini_fat_sectors = round_up(mini_sectors, kPerSector);
  const uint64_t mini_stream_sectors = round_up(mini_sectors * kMiniBytes, kSectorBytes);
  const uint64_t others = directory_sectors + mini_fat_sectors + mini_stream_sectors + large_sectors;
  uint64_t fat_sectors = 0, difat_sectors = 0;
  for (;;) {
    const uint64_t total = fat_sectors + difat_sectors + others;
    const uint64_t fat = round_up(total, kPerSector);
    const uint64_t difat = fat > kHeaderDifat ? round_up(fat - kHeaderDifat, kPerSector - 1) : 0;
    if (fat == fat_sectors && difat == difat_sectors) break;
    fat_sectors = fat;
    difat_sectors = difat;
  }
  const uint64_t total_sectors = fat_sectors + difat_sectors + others;
  if (total_sectors >= kDifatSector || total_sectors > (UINT64_MAX - kSectorBytes) / kSectorBytes) [[unlikely]] return CompoundWriteStatus::TooLarge;
  const uint32_t first_difat = static_cast<uint32_t>(fat_sectors);
  const uint32_t first_directory = static_cast<uint32_t>(first_difat + difat_sectors);
  const uint32_t first_mini_fat = static_cast<uint32_t>(first_directory + directory_sectors);
  const uint32_t first_mini_stream = static_cast<uint32_t>(first_mini_fat + mini_fat_sectors);
  uint32_t next_large = static_cast<uint32_t>(first_mini_stream + mini_stream_sectors);

  if (!out->put_zeros(kSectorBytes * (total_sectors + 1))) [[unlikely]] {
    out->clear();
    return CompoundWriteStatus::OutOfMemory;
  }
  const ByteView file = out->writable_view();
  auto sector = [&](uint64_t number) { return file.subview((number + 1) * kSectorBytes, kSectorBytes); };
  auto put32 = [](ByteView into, uint64_t at, uint32_t value) {
    ByteWriter writer(into.subview(at, 4));
    writer.le32(value);
  };
  // The allocation table, one entry per sector (those past the last sector are free).
  auto set_fat = [&](uint64_t number, uint32_t value) { put32(sector(number / kPerSector), (number % kPerSector) * 4, value); };
  for (uint64_t i = 0; i < fat_sectors * kPerSector; ++i) set_fat(i, kFreeSector);
  for (uint64_t i = 0; i < fat_sectors; ++i) set_fat(i, kFatSector);
  for (uint64_t i = 0; i < difat_sectors; ++i) set_fat(first_difat + i, kDifatSector);
  auto chain = [&](uint64_t first, uint64_t count) {
    for (uint64_t i = 0; i < count; ++i) set_fat(first + i, i + 1 == count ? kEndOfChain : static_cast<uint32_t>(first + i + 1));
  };
  chain(first_directory, directory_sectors);
  chain(first_mini_fat, mini_fat_sectors);
  chain(first_mini_stream, mini_stream_sectors);

  // The FAT sectors' numbers: the first 109 in the header, the rest in DIFAT sectors of 127 numbers and a link to the next.
  ByteWriter header(file.first(kSectorBytes));
  header.bytes(ConstByteView(kSignature));
  header.zeros(16);
  header.le16(0x003E);
  header.le16(3);
  header.le16(0xFFFE);
  header.le16(9);
  header.le16(6);
  header.zeros(6);
  header.le32(0);   // directory sectors: always 0 in version 3
  header.le32(static_cast<uint32_t>(fat_sectors));
  header.le32(first_directory);
  header.le32(0);
  header.le32(kMiniCutoff);
  header.le32(mini_fat_sectors ? first_mini_fat : kEndOfChain);
  header.le32(static_cast<uint32_t>(mini_fat_sectors));
  header.le32(difat_sectors ? first_difat : kEndOfChain);
  header.le32(static_cast<uint32_t>(difat_sectors));
  for (uint32_t i = 0; i < kHeaderDifat; ++i) header.le32(i < fat_sectors ? i : kFreeSector);
  for (uint64_t d = 0; d < difat_sectors; ++d) {
    const ByteView block = sector(first_difat + d);
    for (uint32_t k = 0; k < kPerSector - 1; ++k) {
      const uint64_t number = kHeaderDifat + d * (kPerSector - 1) + k;
      put32(block, uint64_t{k} * 4, number < fat_sectors ? static_cast<uint32_t>(number) : kFreeSector);
    }
    put32(block, kSectorBytes - 4, d + 1 == difat_sectors ? kEndOfChain : static_cast<uint32_t>(first_difat + d + 1));
  }

  // The streams' data and chains.
  List<uint32_t> starts(allocator);
  if (!starts.reserve(streams.size())) [[unlikely]] {
    out->clear();
    return CompoundWriteStatus::OutOfMemory;
  }
  const ByteView mini_fat = mini_fat_sectors ? file.subview((uint64_t{first_mini_fat} + 1) * kSectorBytes, mini_fat_sectors * kSectorBytes) : ByteView();
  const ByteView mini_stream = mini_stream_sectors ? file.subview((uint64_t{first_mini_stream} + 1) * kSectorBytes, mini_stream_sectors * kSectorBytes) : ByteView();
  for (uint64_t i = 0; i < mini_fat.size() / 4; ++i) put32(mini_fat, i * 4, kFreeSector);
  uint32_t next_mini = 0;
  for (const Stream& stream : streams) {
    const ConstByteView bytes = data_.view().subview(stream.offset, stream.size);
    if (stream.size == 0) {
      (void)starts.push_back(kEndOfChain);
    } else if (stream.size < kMiniCutoff) {
      const uint32_t count = static_cast<uint32_t>(round_up(stream.size, kMiniBytes));
      (void)starts.push_back(next_mini);
      mini_stream.subview(uint64_t{next_mini} * kMiniBytes, stream.size).copy_from(bytes);
      for (uint32_t k = 0; k < count; ++k) put32(mini_fat, (uint64_t{next_mini} + k) * 4, k + 1 == count ? kEndOfChain : next_mini + k + 1);
      next_mini += count;
    } else {
      const uint64_t count = round_up(stream.size, kSectorBytes);
      (void)starts.push_back(next_large);
      file.subview((uint64_t{next_large} + 1) * kSectorBytes, stream.size).copy_from(bytes);
      chain(next_large, count);
      next_large += static_cast<uint32_t>(count);
    }
  }

  // The directory: the root's children form a red-black tree in the order of compare_names.
  List<uint32_t> order(allocator);
  List<Node> nodes(allocator);
  if (!order.reserve(streams.size()) || !nodes.resize(entries)) [[unlikely]] {
    out->clear();
    return CompoundWriteStatus::OutOfMemory;
  }
  for (uint32_t i = 1; i < entries; ++i) {
    // (insertion sort: at most kMaxStreams names)
    const Stream& stream = streams[i - 1];
    const ArrayView<const uint16_t> name = ArrayView<const uint16_t>(stream.name).first(stream.name_units);
    uint64_t at = order.count();
    while (at > 0) {
      const Stream& before = streams[order[at - 1] - 1];
      if (compare_names(ArrayView<const uint16_t>(before.name).first(before.name_units), name) < 0) break;
      --at;
    }
    (void)order.insert(at, i);
  }
  uint32_t deepest = 0;
  const uint32_t top = build_tree(order.view(), 0, order.count(), 0, nodes.view(), &deepest);
  const ByteView directory = file.subview((uint64_t{first_directory} + 1) * kSectorBytes, directory_sectors * kSectorBytes);
  for (uint64_t i = 0; i < directory_sectors * (kSectorBytes / kEntryBytes); ++i) {
    ByteWriter entry(directory.subview(i * kEntryBytes, kEntryBytes));
    if (i >= entries) {
      // An unused entry: empty, with no links.
      entry.zeros(68);
      entry.le32(kNoStream);
      entry.le32(kNoStream);
      entry.le32(kNoStream);
      continue;
    }
    static constexpr uint16_t kRootName[] = {'R', 'o', 'o', 't', ' ', 'E', 'n', 't', 'r', 'y'};
    const ArrayView<const uint16_t> name = i == 0 ? ArrayView<const uint16_t>(kRootName) : ArrayView<const uint16_t>(streams[i - 1].name).first(streams[i - 1].name_units);
    for (uint32_t k = 0; k < 32; ++k) entry.le16(k < name.size() ? name[k] : 0);
    entry.le16(static_cast<uint16_t>((name.size() + 1) * 2));
    if (i == 0) {
      entry.u8(kTypeRoot);
      entry.u8(kBlack);
      entry.le32(kNoStream);
      entry.le32(kNoStream);
      entry.le32(top);
      entry.bytes(ConstByteView(root_class_));
      entry.zeros(4 + 8 + 8);
      entry.le32(mini_stream_sectors ? first_mini_stream : kEndOfChain);
      entry.le64(uint64_t{next_mini} * kMiniBytes);
    } else {
      const Node& node = nodes[i];
      // The deepest level is red: every path from the root then passes the same number of black entries (the tree is balanced, so its
      // leaves lie on the last two levels), and no red entry has a red child.
      entry.u8(kTypeStream);
      entry.u8(node.depth == deepest && deepest > 0 ? kRed : kBlack);
      entry.le32(node.left);
      entry.le32(node.right);
      entry.le32(kNoStream);
      entry.zeros(16 + 4 + 8 + 8);
      entry.le32(starts[i - 1]);
      entry.le64(streams[i - 1].size);
    }
  }
  return CompoundWriteStatus::Ok;
}

}  // namespace media
