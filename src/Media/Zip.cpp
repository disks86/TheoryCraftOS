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

#include "Media/Zip.hpp"
#include "Media/Zlib.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace media {

namespace {

constexpr uint32_t kEndSignature = 0x06054B50, kEnd64Signature = 0x06064B50, kLocator64Signature = 0x07064B50, kCentralSignature = 0x02014B50,
                   kLocalSignature = 0x04034B50;
constexpr uint64_t kEndSize = 22, kLocator64Size = 20, kEnd64Size = 56, kCentralSize = 46, kLocalSize = 30;
constexpr uint64_t kMaxComment = 65535;

struct CrcTable {
  uint32_t entry[256];
  constexpr CrcTable() : entry() {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      entry[i] = c;
    }
  }
};
constexpr CrcTable kCrcTable;

// Reads `count` bytes at `offset` of the source into `out` (replacing what it holds). False if the source does not have them.
bool read_at(IZipSource& source, uint64_t offset, uint64_t count, ByteBuffer* out) {
  out->clear();
  if (offset > source.size() || count > source.size() - offset) [[unlikely]] return false;
  return out->put_zeros(count) && source.read(offset, out->writable_view());
}

}  // namespace

uint32_t crc32(ConstByteView data, uint32_t crc) {
  uint32_t c = ~crc;
  for (const uint8_t byte : data) c = kCrcTable.entry[(c ^ byte) & 0xFF] ^ (c >> 8);
  return ~c;
}

bool ZipReader::open() {
  entries_.clear();
  const uint64_t size = source_.size();
  if (size < kEndSize) return false;

  // The end record: the last one in the file, before at most 64 KiB of comment.
  const uint64_t tail_size = size < kEndSize + kMaxComment ? size : kEndSize + kMaxComment;
  ByteBuffer tail(allocator_);
  if (!read_at(source_, size - tail_size, tail_size, &tail)) [[unlikely]] return false;
  const ConstByteView bytes = tail.view();
  uint64_t end_at = ~uint64_t{0};
  for (uint64_t at = tail_size - kEndSize + 1; at-- > 0;) {
    if (bytes[at] == 0x50 && bytes[at + 1] == 0x4B && bytes[at + 2] == 0x05 && bytes[at + 3] == 0x06) {
      end_at = at;
      break;
    }
  }
  if (end_at == ~uint64_t{0}) return false;
  ByteReader end(bytes.subview(end_at, kEndSize));
  end.skip(4);
  const uint16_t disk = end.le16(), directory_disk = end.le16();
  const uint16_t entries_here = end.le16(), entries_all = end.le16();
  uint64_t count = entries_all, directory_size = end.le32(), directory_offset = end.le32();
  if (!end.ok()) [[unlikely]] return false;
  bool multi_disk = (disk != 0 && disk != 0xFFFF) || (directory_disk != 0 && directory_disk != 0xFFFF) || entries_here != entries_all;

  // ZIP64: a locator just before the end record names the real end record.
  const uint64_t end_offset = size - tail_size + end_at;
  if (entries_all == 0xFFFF || directory_size == 0xFFFFFFFFu || directory_offset == 0xFFFFFFFFu || disk == 0xFFFF) {
    if (end_offset < kLocator64Size) return false;
    ByteBuffer block(allocator_);
    if (!read_at(source_, end_offset - kLocator64Size, kLocator64Size, &block)) [[unlikely]] return false;
    ByteReader locator(block.view());
    if (locator.le32() != kLocator64Signature) return false;
    locator.skip(4);
    const uint64_t end64_offset = locator.le64();
    if (!locator.ok() || !read_at(source_, end64_offset, kEnd64Size, &block)) [[unlikely]] return false;
    ByteReader end64(block.view());
    if (end64.le32() != kEnd64Signature) return false;
    end64.skip(8 + 2 + 2);      // the record's size, the versions
    const uint32_t disk64 = end64.le32(), directory_disk64 = end64.le32();
    const uint64_t here64 = end64.le64();
    count = end64.le64();
    directory_size = end64.le64();
    directory_offset = end64.le64();
    if (!end64.ok()) [[unlikely]] return false;
    multi_disk = disk64 != 0 || directory_disk64 != 0 || here64 != count;
  }
  if (multi_disk || count > kMaxEntries || directory_size > kMaxDirectoryBytes) return false;
  if (count > directory_size / kCentralSize) return false;      // (every member takes at least a fixed header: a count that lies is caught before memory is asked for)

  ByteBuffer directory(allocator_);
  if (!read_at(source_, directory_offset, directory_size, &directory) || !entries_.reserve(count)) [[unlikely]] return false;
  ByteReader in(directory.view());
  for (uint64_t i = 0; i < count; ++i) {
    if (in.le32() != kCentralSignature) return false;
    in.skip(2 + 2);      // the versions
    const uint16_t flags = in.le16();
    ZipEntry entry(allocator_);
    entry.method = in.le16();
    in.skip(2 + 2);      // time, date
    entry.crc = in.le32();
    entry.compressed_size = in.le32();
    entry.size = in.le32();
    const uint16_t name_size = in.le16(), extra_size = in.le16(), comment_size = in.le16();
    const uint16_t entry_disk = in.le16();
    in.skip(2 + 4);      // the attributes
    entry.header_offset = in.le32();
    const ConstByteView name = in.take(name_size);
    ByteReader extra(in.take(extra_size));
    in.skip(comment_size);
    if (!in.ok()) [[unlikely]] return false;
    entry.encrypted = (flags & 1) != 0;
    // The ZIP64 extra field carries the sizes and the offset that did not fit, in this order, each only if its 32 bit field is all ones.
    bool disk_in_extra = entry_disk == 0xFFFF;
    while (extra.remaining() >= 4) {
      const uint16_t id = extra.le16(), length = extra.le16();
      ByteReader field(extra.take(length));
      if (!extra.ok()) [[unlikely]] return false;
      if (id != 0x0001) continue;
      if (entry.size == 0xFFFFFFFFu) entry.size = field.le64();
      if (entry.compressed_size == 0xFFFFFFFFu) entry.compressed_size = field.le64();
      if (entry.header_offset == 0xFFFFFFFFu) entry.header_offset = field.le64();
      if (disk_in_extra) disk_in_extra = field.le32() != 0;
      if (!field.ok()) [[unlikely]] return false;
    }
    if (disk_in_extra || (entry_disk != 0 && entry_disk != 0xFFFF)) return false;
    if (name.empty() || !entry.name.assign(StringView(name)) || !entries_.push_back(util::move(entry))) return false;
  }
  return true;
}

const ZipEntry* ZipReader::find(StringView name) const {
  for (const ZipEntry& entry : entries_.view())
    if (entry.name.view().equals(name)) return &entry;
  return nullptr;
}

bool ZipReader::data_offset(const ZipEntry& entry, uint64_t* offset) {
  // The local header says where the data starts (its name and extra field need not be as long as the directory's).
  ByteBuffer block(allocator_);
  if (!read_at(source_, entry.header_offset, kLocalSize, &block)) [[unlikely]] return false;
  ByteReader local(block.view());
  if (local.le32() != kLocalSignature) return false;
  local.skip(22);
  const uint64_t name_size = local.le16(), extra_size = local.le16();
  if (!local.ok()) [[unlikely]] return false;
  *offset = entry.header_offset + kLocalSize + name_size + extra_size;      // (three 16 bit sizes on a checked offset: cannot wrap)
  return true;
}

bool ZipReader::extract(const ZipEntry& entry, uint64_t max_size, ByteBuffer* out) {
  if (entry.encrypted || (entry.method != 0 && entry.method != 8) || entry.size > max_size) return false;
  if (entry.method == 0 && entry.compressed_size != entry.size) return false;
  ByteBuffer block(allocator_);
  uint64_t data_at = 0;
  if (!data_offset(entry, &data_at)) return false;
  const uint64_t start = out->size();
  bool ok;
  if (entry.method == 0) {
    ok = data_at <= source_.size() && entry.size <= source_.size() - data_at && out->put_zeros(entry.size) &&
         source_.read(data_at, out->writable_view().subview(start));
  } else {
    ok = read_at(source_, data_at, entry.compressed_size, &block) && inflate(block.view(), out, entry.size, true) && out->size() - start == entry.size;
  }
  ok = ok && crc32(out->view().subview(start)) == entry.crc;
  if (!ok) out->truncate(start);
  return ok;
}

namespace {

// A member's data on the way to a sink: counted, and its checksum taken.
class MemberStream final : public InflateStream {
 public:
  MemberStream(IZipSource& source, uint64_t offset, uint64_t packed, uint64_t size, ZipReader::ISink& sink) : source_(source), sink_(sink), offset_(offset), packed_(packed), size_(size) {}
  uint64_t read(ByteView out) override {
    const ByteView piece = out.at_most(packed_);
    if (piece.empty() || !source_.read(offset_, piece)) return 0;
    offset_ += piece.size(), packed_ -= piece.size();
    return piece.size();
  }
  bool write(ConstByteView bytes) override {
    if (bytes.size() > size_) [[unlikely]] return false;
    size_ -= bytes.size();
    crc_ = crc32(bytes, crc_);
    return bytes.empty() || sink_.take(bytes);
  }
  bool ended_with(uint32_t crc) const { return size_ == 0 && crc_ == crc; }

 private:
  IZipSource& source_;
  ZipReader::ISink& sink_;
  uint64_t offset_, packed_;      // what is still to be read
  uint64_t size_;                 // and to come out
  uint32_t crc_ = 0;
};

}  // namespace

bool ZipReader::extract_to(const ZipEntry& entry, ISink& sink) {
  if (entry.encrypted || (entry.method != 0 && entry.method != 8) || (entry.method == 0 && entry.compressed_size != entry.size)) return false;
  uint64_t data_at = 0;
  if (!data_offset(entry, &data_at) || data_at > source_.size() || entry.compressed_size > source_.size() - data_at) return false;
  MemberStream stream(source_, data_at, entry.compressed_size, entry.size, sink);
  if (entry.method == 8) return inflate_stream(stream, allocator_) && stream.ended_with(entry.crc);
  constexpr uint64_t kPiece = 256u << 10;
  ByteBuffer piece(allocator_);
  if (!piece.append_unwritten(kPiece)) [[unlikely]] return false;
  for (uint64_t got = 0; (got = stream.read(piece.writable_view())) != 0;)
    if (!stream.write(piece.view().first(got))) return false;
  return stream.ended_with(entry.crc);
}

// --- ZipWriter ---------------------------------------------------------------------------------------------------------------------------

namespace {
constexpr uint16_t kVersionNeeded = 20;         // 2.0: deflate
constexpr uint16_t kFlagUtf8 = 1 << 11;         // the name is UTF-8 (set only for a name that is not plain ASCII)
constexpr uint16_t kDosTime = 0, kDosDate = (0 << 9) | (1 << 5) | 1;   // 1980-01-01 00:00: no clock is read
}  // namespace

ZipWriter::ZipWriter(allocators::IAllocator& allocator, ByteBuffer* out, uint32_t level)
    : allocator_(allocator), out_(*out), members_(allocator), names_(allocator), level_(level) {
  out_.clear();
}

bool ZipWriter::put_header(const Member& member, StringView name, bool central) {
  bool ok = out_.put32(central ? kCentralSignature : kLocalSignature);
  if (central) ok = ok && out_.put16(kVersionNeeded);      // made by: 2.0, MS-DOS attributes
  ok = ok && out_.put16(kVersionNeeded) && out_.put16(member.flags) && out_.put16(member.method) && out_.put16(kDosTime) && out_.put16(kDosDate) &&
       out_.put32(member.crc) && out_.put32(member.compressed_size) && out_.put32(member.size) && out_.put16(member.name_size) && out_.put16(0);
  if (central) ok = ok && out_.put16(0) && out_.put16(0) && out_.put16(0) && out_.put32(0) && out_.put32(member.header_offset);   // comment, disk, attributes
  return ok && out_.append(name.bytes());
}

bool ZipWriter::add(StringView name, ConstByteView data, bool store) {
  if (finished_ || name.empty() || name.size() > kMaxNameBytes || name[0] == '/') [[unlikely]] return false;
  bool ascii = true;
  for (const char c : name) {
    if (c == '\0' || c == '\\') [[unlikely]] return false;
    ascii &= static_cast<uint8_t>(c) < 0x80;
  }
  const uint64_t start = out_.size();
  // (the directory repeats every header and name: its room is counted when it is written)
  if (members_.count() >= kMaxEntries || data.size() > kMaxBytes || start > kMaxBytes - data.size() ||
      kLocalSize + name.size() > kMaxBytes - data.size() - start) [[unlikely]]
    return false;

  Member member;
  member.name_offset = names_.size();
  member.name_size = static_cast<uint32_t>(name.size());
  member.crc = crc32(data);
  member.size = static_cast<uint32_t>(data.size());
  member.header_offset = static_cast<uint32_t>(start);
  member.flags = ascii ? 0 : kFlagUtf8;
  ByteBuffer packed(allocator_);
  if (level_ != 0 && !store && !data.empty()) {
    if (!deflate(data, &packed, level_, allocator_, true)) [[unlikely]] return false;
    if (packed.size() < data.size()) member.method = 8;
  }
  const ConstByteView body = member.method == 8 ? packed.view() : data;
  member.compressed_size = static_cast<uint32_t>(body.size());
  if (!members_.reserve(members_.count() + 1) || !names_.reserve(names_.size() + name.size()) || !put_header(member, name, false) ||
      !out_.append(body)) [[unlikely]] {
    out_.truncate(start);
    return false;
  }
  (void)names_.append(name);          // (reserved)
  (void)members_.push_back(member);   // (reserved)
  return true;
}

bool ZipWriter::finish() {
  const uint64_t start = out_.size();
  if (finished_ || start > kMaxBytes) [[unlikely]] return false;
  bool ok = true;
  for (const Member& member : members_.view()) {
    ok = ok && put_header(member, names_.view().substr(member.name_offset, member.name_size), true);
    if (!ok) [[unlikely]] break;
  }
  const uint64_t directory_size = out_.size() - start;
  ok = ok && directory_size <= kMaxBytes - start;
  const uint16_t count = static_cast<uint16_t>(members_.count());
  ok = ok && out_.put32(kEndSignature) && out_.put16(0) && out_.put16(0) && out_.put16(count) && out_.put16(count) &&
       out_.put32(static_cast<uint32_t>(directory_size)) && out_.put32(static_cast<uint32_t>(start)) && out_.put16(0);
  if (!ok) [[unlikely]] {
    out_.truncate(start);
    return false;
  }
  finished_ = true;
  return true;
}

}  // namespace media
