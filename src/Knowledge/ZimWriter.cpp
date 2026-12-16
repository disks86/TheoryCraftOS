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

#include "Knowledge/ZimWriter.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/ByteStream.hpp"

namespace knowledge {

using filesystem::Status;

namespace {

constexpr uint32_t kMagic = 0x44D495A, kNone = 0xFFFFFFFFu;
constexpr uint16_t kMajor = 6, kMinor = 3;
constexpr uint8_t kPlain = 1, kZstd = 5, kWide = 0x10;      // what a cluster's first byte says
constexpr uint64_t kMaxText = 2000, kPiece = 1u << 20;

// (cut between characters)
StringView shortened(StringView text, uint64_t most) {
  if (text.size() <= most) return text;
  while (most > 0 && (static_cast<uint8_t>(text[most]) & 0xC0) == 0x80) --most;
  return text.first(most);
}
bool put64(uint64_t v, ByteBuffer* out) { return out->put32(static_cast<uint32_t>(v)) && out->put32(static_cast<uint32_t>(v >> 32)); }

}  // namespace

int ZimWriter::order(char a_space, StringView a, char b_space, StringView b) {
  if (a_space != b_space) return static_cast<uint8_t>(a_space) < static_cast<uint8_t>(b_space) ? -1 : 1;
  return a.compare(b);
}

Status ZimWriter::put(ConstByteView bytes) {
  at_ += bytes.size();
  return out_.append(bytes);
}

Status ZimWriter::begin(ArrayView<const StringView> types) {
  ByteBuffer start(allocator_);
  if (!start.put_zeros(kHeaderBytes)) [[unlikely]] return Status::OutOfMemory;
  for (const StringView type : types)
    if (!start.append(type.bytes()) || !start.put8(0)) [[unlikely]] return Status::OutOfMemory;
  if (!start.put8(0)) [[unlikely]] return Status::OutOfMemory;
  return put(start.view());
}

Status ZimWriter::enter(Entry entry, StringView path, StringView title, StringView target) {
  if (path.empty() || path.size() > kMaxText || target.size() > kMaxText || entries_.count() >= kNone - 1) [[unlikely]] return Status::InvalidArgument;
  if (path.find('\0') != StringView::npos || title.find('\0') != StringView::npos) [[unlikely]] return Status::InvalidArgument;
  title = shortened(title, kMaxText);
  if (title == path) title = {};
  entry.text = texts_.size();
  entry.path = static_cast<uint16_t>(path.size()), entry.title = static_cast<uint16_t>(title.size()), entry.target = static_cast<uint16_t>(target.size());
  return texts_.append(path.bytes()) && texts_.append(title.bytes()) && texts_.append(target.bytes()) && entries_.push_back(entry) ? Status::Ok : Status::OutOfMemory;
}

Status ZimWriter::add(char space, StringView path, StringView title, uint16_t type, ConstByteView content, Listed listed) {
  if (content.size() > kClusterBytes * 16) [[unlikely]] return Status::InvalidArgument;
  if (blobs_.count() > 0 && cluster_.size() + content.size() > kClusterBytes)
    if (const Status s = close_cluster(); s != Status::Ok) [[unlikely]] return s;
  Entry e;
  e.cluster = static_cast<uint32_t>(clusters_.count()), e.blob = static_cast<uint32_t>(blobs_.count());
  e.type = type, e.space = space, e.listed = listed == Listed::Yes;
  if (const Status s = enter(e, path, title, {}); s != Status::Ok) [[unlikely]] return s;
  return cluster_.append(content) && blobs_.push_back(static_cast<uint32_t>(cluster_.size())) ? Status::Ok : Status::OutOfMemory;
}

Status ZimWriter::add_redirect(char space, StringView path, StringView title, char target_space, StringView target) {
  Entry e;
  e.type = kRedirect, e.space = space, e.target_space = target_space;
  return enter(e, path, title, target);
}

Status ZimWriter::close_cluster() {
  if (blobs_.count() == 0) return Status::Ok;
  ByteBuffer plain(allocator_);
  const uint32_t table = static_cast<uint32_t>((blobs_.count() + 1) * 4);
  if (!plain.reserve_more(table + cluster_.size()) || !plain.put32(table)) [[unlikely]] return Status::OutOfMemory;
  for (const uint32_t end : blobs_)
    if (!plain.put32(table + end)) [[unlikely]] return Status::OutOfMemory;
  packed_.clear();
  if (!plain.append(cluster_.view()) || !packed_.put8(kZstd) || !compressor_.compress(plain.view(), &packed_, 8) || !clusters_.push_back(at_)) [[unlikely]] return Status::OutOfMemory;
  cluster_.clear();
  blobs_.clear();
  return put(packed_.view());
}

Status ZimWriter::add_whole(char space, StringView path, uint16_t type, ConstByteView start, media::IByteSource& content) {
  if (const Status s = close_cluster(); s != Status::Ok) [[unlikely]] return s;
  const uint64_t size = content.size();
  if (start.size() > size) [[unlikely]] return Status::InvalidArgument;
  Entry e;
  e.cluster = static_cast<uint32_t>(clusters_.count()), e.type = type, e.space = space;
  if (const Status s = enter(e, path, {}, {}); s != Status::Ok) [[unlikely]] return s;
  ByteBuffer buffer(allocator_);
  constexpr uint64_t kTable = 16;      // (two wide numbers)
  if (!clusters_.push_back(at_) || !buffer.put8(kPlain | kWide) || !put64(kTable, &buffer) || !put64(kTable + size, &buffer) || !buffer.append(start)) [[unlikely]] return Status::OutOfMemory;
  Status s = put(buffer.view());
  buffer.clear();
  if (!buffer.append_unwritten(kPiece)) [[unlikely]] return Status::OutOfMemory;
  for (uint64_t at = start.size(); at < size && s == Status::Ok;) {
    const ByteView piece = buffer.writable_view().at_most(size - at);
    s = media::read_exact(content, at, piece) ? put(piece) : Status::IoError;
    at += piece.size();
  }
  return s;
}

bool ZimWriter::index_of(char space, StringView path, uint32_t* index) const {
  uint64_t low = 0, high = entries_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    const int way = order(space, path, entries_[middle].space, path_of(entries_[middle]));
    if (way == 0) return *index = static_cast<uint32_t>(middle), true;
    if (way < 0) high = middle;
    else low = middle + 1;
  }
  return false;
}

Status ZimWriter::finish(StringView main_path, uint16_t listing_type, ConstByteView uuid) {
  if (uuid.size() != 16) [[unlikely]] return Status::InvalidArgument;
  // The list of the titles is an entry itself.
  Status s = add_redirect('W', "mainPage", {}, 'C', main_path);
  if (s == Status::Ok) s = close_cluster();
  Entry listing;
  listing.cluster = static_cast<uint32_t>(clusters_.count()), listing.type = listing_type, listing.space = 'X';
  if (s == Status::Ok) s = enter(listing, "listing/titleOrdered/v1", {}, {});
  if (s != Status::Ok) [[unlikely]] return s;

  const auto before = [this](const Entry& a, const Entry& b) {
    const int way = order(a.space, path_of(a), b.space, path_of(b));
    return way != 0 ? way < 0 : a.text < b.text;
  };
  proofing::sort_in_place(entries_.view(), before);
  // One of each path, and no redirections to nowhere.
  const auto keep = [this](auto&& wanted) {
    uint64_t kept = 0;
    for (uint64_t i = 0; i < entries_.count(); ++i)
      if (wanted(i, kept)) {
        const Entry e = entries_[i];
        entries_[kept++] = e;
      }
    const bool changed = kept != entries_.count();
    (void)entries_.resize(kept);      // (fewer: needs no memory)
    return changed;
  };
  (void)keep([this](uint64_t i, uint64_t kept) { return kept == 0 || order(entries_[i].space, path_of(entries_[i]), entries_[kept - 1].space, path_of(entries_[kept - 1])) != 0; });
  List<bool> sound(allocator_);
  do {
    sound.clear();
    for (const Entry& e : entries_) {
      uint32_t target = 0;
      if (!sound.push_back(e.type != kRedirect || index_of(e.target_space, target_of(e), &target))) [[unlikely]] return Status::OutOfMemory;
    }
  } while (keep([&sound](uint64_t i, uint64_t) { return sound[i]; }));

  List<uint32_t> titles(allocator_);
  for (uint32_t i = 0; i < entries_.count(); ++i)
    if (entries_[i].listed && !titles.push_back(i)) [[unlikely]] return Status::OutOfMemory;
  proofing::sort_in_place(titles.view(), [this](uint32_t a, uint32_t b) {
    const int way = title_of(entries_[a]).compare(title_of(entries_[b]));
    return way != 0 ? way < 0 : a < b;
  });
  ByteBuffer bytes(allocator_);
  if (!clusters_.push_back(at_) || !bytes.put8(kPlain) || !bytes.put32(8) || !bytes.put32(static_cast<uint32_t>(8 + titles.count() * 4))) [[unlikely]] return Status::OutOfMemory;
  for (const uint32_t i : titles)
    if (!bytes.put32(i)) [[unlikely]] return Status::OutOfMemory;
  if (s = put(bytes.view()); s != Status::Ok) [[unlikely]] return s;

  // The entries, then where they and the clusters are.
  List<uint64_t> places(allocator_);
  bytes.clear();
  for (const Entry& e : entries_) {
    uint32_t target = 0;
    if (!places.push_back(at_ + bytes.size()) || !bytes.put16(e.type) || !bytes.put8(0) || !bytes.put8(static_cast<uint8_t>(e.space)) || !bytes.put32(0)) [[unlikely]] return Status::OutOfMemory;
    const bool redirect = e.type == kRedirect;
    if (redirect && !index_of(e.target_space, target_of(e), &target)) [[unlikely]] return Status::Corrupt;
    if (!(redirect ? bytes.put32(target) : bytes.put32(e.cluster) && bytes.put32(e.blob))) [[unlikely]] return Status::OutOfMemory;
    const StringView title = e.title ? title_of(e) : StringView();
    if (!bytes.append(path_of(e).bytes()) || !bytes.put8(0) || !bytes.append(title.bytes()) || !bytes.put8(0)) [[unlikely]] return Status::OutOfMemory;
    if (bytes.size() < kPiece) continue;
    if (s = put(bytes.view()); s != Status::Ok) [[unlikely]] return s;
    bytes.clear();
  }
  // (on places that are multiples of eight)
  if (!bytes.put_zeros((8 - (at_ + bytes.size()) % 8) % 8)) [[unlikely]] return Status::OutOfMemory;
  const uint64_t paths_at = at_ + bytes.size(), clusters_at = paths_at + places.count() * 8;
  for (const uint64_t place : places)
    if (!put64(place, &bytes)) [[unlikely]] return Status::OutOfMemory;
  for (const uint64_t place : clusters_)
    if (!put64(place, &bytes)) [[unlikely]] return Status::OutOfMemory;
  if (s = put(bytes.view()); s != Status::Ok) [[unlikely]] return s;

  uint32_t main_page = kNone;
  (void)index_of('W', "mainPage", &main_page);
  ByteWriter h{ByteView(header_)};
  h.le32(kMagic), h.le16(kMajor), h.le16(kMinor), h.bytes(uuid);
  h.le32(static_cast<uint32_t>(entries_.count())), h.le32(static_cast<uint32_t>(clusters_.count()));
  h.le64(paths_at), h.le64(UINT64_MAX), h.le64(clusters_at), h.le64(kHeaderBytes);
  h.le32(main_page), h.le32(kNone), h.le64(at_);
  return h.ok() && h.position() == kHeaderBytes ? Status::Ok : Status::Corrupt;
}

}  // namespace knowledge
