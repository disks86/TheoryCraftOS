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

// The persistent bitmap cache's file. See Rdp/RdpPersistentCache.hpp.

#include "Network/RemoteDesktop/Rdp/RdpPersistentCache.hpp"
#include "FileSystem/Ext/ExtChecksum.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint8_t kMagic[8] = {0x54, 0x43, 0x52, 0x44, 0x50, 0x42, 0x4D, 0x50};   // "TCRDPBMP"
constexpr uint32_t kVersion = 1;
constexpr uint64_t kChunkBytes = 64 * 1024;   // (a multiple of 4: whole pixels)
constexpr uint32_t kSeed = 0xFFFFFFFFu;
constexpr uint32_t kMaxServerName = 96;

uint32_t crc(ConstByteView bytes, uint32_t seed = kSeed) { return filesystem::ext::crc32c(seed, bytes); }

// Sorts `items` by stamp, largest first (heap sort: no recursion, no allocation).
template <typename T>
void sort_by_stamp_descending(ArrayView<T> items) {
  const uint64_t n = items.size();
  auto sift = [&](uint64_t root, uint64_t end) {
    for (;;) {
      uint64_t child = 2 * root + 1;
      if (child >= end) return;
      // (a min-heap on the stamp: popping the smallest to the end leaves the largest first)
      if (child + 1 < end && items[child + 1].stamp < items[child].stamp) ++child;
      if (!(items[child].stamp < items[root].stamp)) return;
      const T t = items[root];
      items[root] = items[child];
      items[child] = t;
      root = child;
    }
  };
  for (uint64_t i = n / 2; i-- > 0;) sift(i, n);
  for (uint64_t end = n; end > 1; --end) {
    const T t = items[0];
    items[0] = items[end - 1];
    items[end - 1] = t;
    sift(0, end - 1);
  }
}

}  // namespace

PersistentBitmapStore::PersistentBitmapStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, StringView server, uint16_t port)
    : allocator_(allocator), files_(files), path_(allocator), fresh_path_(allocator), entries_(allocator), chunk_(allocator) {
  // The file's name: the server's name in lower case, characters other than letters, digits, '.' and '-' as '_' (an IPv6 address's ':'),
  // then its port.
  bool ok = path_.assign(StringView(filesystem::layout::kRemoteDesktopBitmapCache)) && path_.push_back('/');
  uint32_t used = 0;
  for (char c : server) {
    if (used++ == kMaxServerName) break;
    const char lower = static_cast<char>(uint32_t(c - 'A') < 26 ? c + ('a' - 'A') : c);
    const bool plain = uint32_t(lower - 'a') < 26 || uint32_t(lower - '0') < 10 || lower == '.' || lower == '-';
    ok = ok && path_.push_back(plain ? lower : '_');
  }
  ok = ok && path_.push_back('_') && path_.append_uint(port) && path_.append(StringView(".cache"));
  ok = ok && fresh_path_.assign(path_.view()) && fresh_path_.append(StringView(".new"));
  if (!ok) [[unlikely]] {
    path_.clear();
    fresh_path_.clear();
  }
}

bool PersistentBitmapStore::load() {
  if (loaded_) return true;
  loaded_ = true;
  if (path_.empty()) [[unlikely]] return false;
  if (!chunk_.put_zeros(kChunkBytes)) [[unlikely]] return false;
  if (!parse()) [[unlikely]] {
    entries_.clear();
    return false;
  }
  return true;
}

bool PersistentBitmapStore::parse() {
  UniquePointer<filesystem::IFile> file;
  if (files_.open_file(path_.view(), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return true;   // (none yet)
  const uint64_t size = file->size();
  ByteView chunk = chunk_.writable_view();
  uint64_t got = 0;
  if (size < kHeaderBytes || file->read(0, chunk.first(kHeaderBytes), &got) != filesystem::Status::Ok || got != kHeaderBytes) [[unlikely]] return true;
  ByteReader h(chunk.first(kHeaderBytes));
  const ConstByteView magic = h.take(8);
  const uint32_t version = h.le32(), count = h.le32();
  const uint64_t next = h.le64();
  (void)h.le32();
  const uint32_t header_crc = h.le32();
  bool magic_ok = true;
  for (uint32_t i = 0; i < 8; ++i) magic_ok &= magic[i] == kMagic[i];
  if (!magic_ok || version != kVersion || header_crc != crc(chunk.first(kHeaderBytes - 4)) || count > kMaxEntries) [[unlikely]] return true;
  stamp_ = next;
  if (!entries_.reserve(count)) [[unlikely]] return false;
  uint64_t offset = kHeaderBytes, pixel_bytes = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (size - offset < kEntryHeaderBytes) [[unlikely]] break;
    if (file->read(offset, chunk.first(kEntryHeaderBytes), &got) != filesystem::Status::Ok || got != kEntryHeaderBytes) [[unlikely]] break;
    ByteReader r(chunk.first(kEntryHeaderBytes));
    Entry e;
    e.key = r.le64();
    e.stamp = r.le64();
    e.width = r.le32();
    e.height = r.le32();
    e.space = r.u8();
    e.bpp = r.u8();
    const uint16_t reserved = r.le16();
    e.crc = r.le32();
    const uint32_t entry_crc = r.le32();
    // An entry header that does not check out: where the next one starts is not known either.
    if (entry_crc != crc(chunk.first(kEntryHeaderBytes - 4)) || reserved != 0 || e.space >= kSpaces || e.width == 0 || e.height == 0) [[unlikely]] break;
    const uint64_t pixels = uint64_t{e.width} * e.height, bytes = pixels * 4;
    offset += kEntryHeaderBytes;
    if (pixels > kMaxEntryPixels || bytes > size - offset || bytes > kMaxPixelBytes - pixel_bytes) [[unlikely]] break;
    e.offset = offset;
    offset += bytes;
    pixel_bytes += bytes;
    if (e.stamp > stamp_) stamp_ = e.stamp;
    // The pixels: a damaged picture is left out (its header was sound, so the next entry is still found).
    uint32_t sum = kSeed;
    bool read_ok = true;
    for (uint64_t at = 0; at < bytes && read_ok;) {
      const uint64_t n = bytes - at < kChunkBytes ? bytes - at : kChunkBytes;
      read_ok = file->read(e.offset + at, chunk.first(n), &got) == filesystem::Status::Ok && got == n;
      if (read_ok) sum = crc(chunk.first(n), sum);
      at += n;
    }
    if (!read_ok) [[unlikely]] break;
    if (sum != e.crc) [[unlikely]] continue;
    bool duplicate = false;
    for (const Entry& other : entries_) duplicate |= other.key == e.key && other.space == e.space && other.bpp == e.bpp;
    if (duplicate) [[unlikely]] continue;
    if (!entries_.push_back(e)) [[unlikely]] return false;
  }
  return true;
}

bool PersistentBitmapStore::list(uint8_t space, uint8_t bpp, List<uint32_t>* indices) const {
  indices->clear();
  // (the file holds them most recently used first already)
  for (uint32_t i = 0; i < entries_.count(); ++i)
    if (entries_[i].space == space && entries_[i].bpp == bpp && !indices->push_back(i)) [[unlikely]] return false;
  return true;
}

bool PersistentBitmapStore::read(uint32_t index, ArrayView<uint32_t> pixels) {
  if (index >= entries_.count() || chunk_.size() < kChunkBytes) [[unlikely]] return false;
  const Entry& e = entries_[index];
  const uint64_t count = uint64_t{e.width} * e.height;
  if (pixels.size() < count) [[unlikely]] return false;
  UniquePointer<filesystem::IFile> file;
  if (files_.open_file(path_.view(), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) [[unlikely]] return false;
  ByteView chunk = chunk_.writable_view();
  uint32_t sum = kSeed;
  uint64_t done = 0;
  while (done < count) {
    const uint64_t n = count - done < kChunkBytes / 4 ? count - done : kChunkBytes / 4;
    uint64_t got = 0;
    if (file->read(e.offset + done * 4, chunk.first(n * 4), &got) != filesystem::Status::Ok || got != n * 4) [[unlikely]] return false;
    sum = crc(chunk.first(n * 4), sum);
    ByteReader r(chunk.first(n * 4));
    for (uint32_t& p : pixels.subview(done, n)) p = r.le32();
    done += n;
  }
  return sum == e.crc;
}

bool PersistentBitmapStore::save(ArrayView<const Item> fresh, const uint32_t (&limits)[kSpaces]) {
  if (path_.empty() || fresh.size() > kMaxEntries * 4ull) [[unlikely]] return false;
  if (chunk_.size() < kChunkBytes && !chunk_.put_zeros(kChunkBytes - chunk_.size())) [[unlikely]] return false;
  // Every candidate: the fresh items and the old entries none of them replaces.
  List<Candidate> all(allocator_);
  if (!all.reserve(fresh.size() + entries_.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < fresh.size(); ++i) {
    const Item& item = fresh[i];
    const uint64_t pixels = uint64_t{item.width} * item.height;
    if (item.space >= kSpaces || pixels == 0 || pixels > kMaxEntryPixels || item.pixels.size() < pixels) [[unlikely]] continue;
    (void)all.push_back(Candidate{item.stamp, i});
  }
  for (uint32_t i = 0; i < entries_.count(); ++i) {
    bool replaced = false;
    for (const Item& item : fresh) replaced |= item.key == entries_[i].key && item.space == entries_[i].space && item.bpp == entries_[i].bpp;
    if (!replaced) (void)all.push_back(Candidate{entries_[i].stamp, i | kOld});
  }
  sort_by_stamp_descending(all.view());
  // The most recently used, within the limits.
  List<Candidate> chosen(allocator_);
  if (!chosen.reserve(all.count())) [[unlikely]] return false;
  uint32_t per_space[kSpaces] = {};
  uint64_t bytes = 0;
  for (const Candidate& c : all) {
    const bool old = (c.index & kOld) != 0;
    const uint32_t i = c.index & ~kOld;
    const uint8_t space = old ? entries_[i].space : fresh[i].space;
    const uint64_t size = old ? uint64_t{entries_[i].width} * entries_[i].height * 4 : uint64_t{fresh[i].width} * fresh[i].height * 4;
    if (per_space[space] >= limits[space] || size > kMaxPixelBytes - bytes || chosen.count() >= kMaxEntries) continue;
    ++per_space[space];
    bytes += size;
    (void)chosen.push_back(c);
  }

  // The new file beside the old one.
  const char* const folders[] = {filesystem::layout::kAppStore, filesystem::layout::kRemoteDesktopFolder, filesystem::layout::kRemoteDesktopBitmapCache};
  for (const char* folder : folders) {
    const filesystem::Status s = files_.create_directory(StringView(folder));
    if (s != filesystem::Status::Ok && s != filesystem::Status::AlreadyExists) [[unlikely]] return false;
  }
  UniquePointer<filesystem::IFile> old_file;
  if (files_.open_file(path_.view(), filesystem::OpenMode::Read, &old_file) != filesystem::Status::Ok) old_file = UniquePointer<filesystem::IFile>();
  bool ok;
  uint64_t entries_written = 0;
  {
    UniquePointer<filesystem::IFile> out;
    if (files_.open_file(fresh_path_.view(), filesystem::OpenMode::CreateTruncate, &out) != filesystem::Status::Ok || !out) [[unlikely]] return false;
    ByteView chunk = chunk_.writable_view();
    uint64_t at = kHeaderBytes, put = 0, got = 0;
    ok = true;
    for (const Candidate& c : chosen) {
      if (!ok) break;
      const bool old = (c.index & kOld) != 0;
      const uint32_t i = c.index & ~kOld;
      Entry e;
      if (old) {
        e = entries_[i];
        if (!old_file) continue;   // (the old file went away: its pictures with it)
      } else {
        e.key = fresh[i].key, e.stamp = fresh[i].stamp, e.width = fresh[i].width, e.height = fresh[i].height, e.space = fresh[i].space, e.bpp = fresh[i].bpp;
      }
      const uint64_t pixels = uint64_t{e.width} * e.height;
      // The pixels first (their checksum goes in the entry's header), then the header before them.
      const uint64_t start = at + kEntryHeaderBytes;
      uint32_t sum = kSeed;
      bool source_ok = true;
      for (uint64_t done = 0; done < pixels && ok && source_ok;) {
        const uint64_t n = pixels - done < kChunkBytes / 4 ? pixels - done : kChunkBytes / 4;
        if (old) {
          source_ok = old_file->read(e.offset + done * 4, chunk.first(n * 4), &got) == filesystem::Status::Ok && got == n * 4;
        } else {
          ByteWriter w(chunk.first(n * 4));
          for (uint32_t p : fresh[i].pixels.subview(done, n)) w.le32(p);
        }
        if (!source_ok) break;
        sum = crc(chunk.first(n * 4), sum);
        ok = out->write(start + done * 4, chunk.first(n * 4), &put) == filesystem::Status::Ok && put == n * 4;
        done += n;
      }
      if (!ok) break;
      if (!source_ok || (old && sum != e.crc)) continue;   // (an old picture that no longer reads back is left out: the next one goes in its place)
      uint8_t header[kEntryHeaderBytes];
      ByteWriter w{ByteView(header, sizeof header)};
      w.le64(e.key);
      w.le64(e.stamp);
      w.le32(e.width);
      w.le32(e.height);
      w.u8(e.space);
      w.u8(e.bpp);
      w.le16(0);
      w.le32(sum);
      w.le32(crc(ConstByteView(header, kEntryHeaderBytes - 4)));
      ok = out->write(at, ConstByteView(header, sizeof header), &put) == filesystem::Status::Ok && put == sizeof header;
      at = start + pixels * 4;
      ++entries_written;
    }
    if (ok) {
      uint8_t header[kHeaderBytes];
      ByteWriter w{ByteView(header, sizeof header)};
      w.bytes(ConstByteView(kMagic, sizeof kMagic));
      w.le32(kVersion);
      w.le32(static_cast<uint32_t>(entries_written));
      w.le64(stamp_);
      w.le32(0);
      w.le32(crc(ConstByteView(header, kHeaderBytes - 4)));
      ok = out->write(0, ConstByteView(header, sizeof header), &put) == filesystem::Status::Ok && put == sizeof header && out->resize(at) == filesystem::Status::Ok &&
           out->flush() == filesystem::Status::Ok;
    }
  }
  old_file = UniquePointer<filesystem::IFile>();
  if (!ok) [[unlikely]] {
    (void)files_.remove(fresh_path_.view());
    return false;
  }
  // (rename() does not replace: the old file goes first. A save cut short between the two leaves only the new one, which load() does not
  // look for: that costs the pictures, never a wrong one.)
  const filesystem::Status removed = files_.remove(path_.view());
  if (removed != filesystem::Status::Ok && removed != filesystem::Status::NotFound) [[unlikely]] return false;
  if (files_.rename(fresh_path_.view(), path_.view()) != filesystem::Status::Ok) [[unlikely]] return false;
  // What is on disk now (the indices handed out before stay valid only until the next load()).
  entries_.clear();
  loaded_ = false;
  return files_.flush() == filesystem::Status::Ok;
}

}  // namespace network::remote::rdp
