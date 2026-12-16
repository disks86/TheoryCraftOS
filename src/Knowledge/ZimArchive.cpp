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

#include "Knowledge/ZimArchive.hpp"
#include "Knowledge/CompressedLength.hpp"
#include "Media/Xz.hpp"
#include "Media/Zstd.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace {

constexpr uint32_t kMagic = 0x44D495A;
constexpr uint16_t kRedirect = 0xFFFF, kFirstSpecialMime = 0xFFFD;      // (the other two: link targets and deleted entries, which have no content)
constexpr uint64_t kMaxMimeBytes = 65536, kMaxTitleListBytes = 256u << 20;
constexpr uint32_t kMaxRedirections = 16;

int compare_entry(char space, StringView path, const ZimEntry& entry) {
  const uint8_t a = static_cast<uint8_t>(space), b = static_cast<uint8_t>(entry.space);
  return a != b ? (a < b ? -1 : 1) : path.compare(entry.path);
}

// The text up to a zero byte. False if there is none.
bool take_text(ByteReader& in, StringView* out) {
  const StringView rest(in.rest());
  const uint64_t end = rest.find('\0');
  if (end == StringView::npos) return false;
  *out = rest.first(end);
  return in.skip(end + 1);
}

}  // namespace

bool ZimEntry::copy_from(const ZimEntry& o) {
  index = o.index, space = o.space, redirect = o.redirect, mime = o.mime, target = o.target, cluster = o.cluster, blob = o.blob;
  return path.assign(o.path) && title.assign(o.title);
}

bool parse_zim_header(ConstByteView bytes, ZimHeader* out) {
  ByteReader in(bytes);
  ZimHeader h;
  if (in.le32() != kMagic) return false;
  h.major = in.le16(), h.minor = in.le16();
  (void)in.read_into(h.uuid);
  h.entries = in.le32(), h.clusters = in.le32();
  h.paths = in.le64(), h.titles = in.le64(), h.cluster_pointers = in.le64(), h.mime_types = in.le64();
  h.main_page = in.le32(), h.layout_page = in.le32();
  h.checksum = in.le64();
  if (!in.ok() || h.major < 5 || h.major > 6) return false;
  *out = h;
  return true;
}

// ---- opening ----------------------------------------------------------------------------------------------------------------------------------------

bool ZimArchive::read32(uint64_t offset, uint32_t* out) {
  uint8_t bytes[4];
  if (!read_file(offset, bytes)) [[unlikely]] return false;
  *out = ByteReader(bytes).le32();
  return true;
}
bool ZimArchive::read64(uint64_t offset, uint64_t* out) {
  uint8_t bytes[8];
  if (!read_file(offset, bytes)) [[unlikely]] return false;
  *out = ByteReader(bytes).le64();
  return true;
}

ZimResult ZimArchive::open(UniquePointer<media::IByteSource> source) {
  source_ = util::move(source);
  if (!source_) [[unlikely]] return ZimResult::ReadError;
  uint8_t start[kZimHeaderBytes];
  const uint64_t got = source_->read(0, start);
  if (got < 4 || ByteReader(start).le32() != kMagic) return ZimResult::NotAnArchive;
  if (got < sizeof(start)) [[unlikely]] return ZimResult::Damaged;
  if (!parse_zim_header(start, &header_)) return ZimResult::Unsupported;
  const uint64_t size = source_->size();
  const auto table_fits = [size](uint64_t at, uint64_t count) { return at <= size && count * 8 <= size - at; };
  if (header_.entries == 0 || !table_fits(header_.paths, header_.entries) || !table_fits(header_.cluster_pointers, header_.clusters)) [[unlikely]] return ZimResult::Damaged;
  if (!known_.resize(kKnownEntries)) [[unlikely]] return ZimResult::OutOfMemory;
  const ZimResult types = read_mime_types();
  return types == ZimResult::Ok ? find_titles() : types;
}

ZimResult ZimArchive::read_mime_types() {
  const uint64_t size = source_->size();
  if (header_.mime_types < kZimHeaderBytes || header_.mime_types >= size) [[unlikely]] return ZimResult::Damaged;
  uint64_t length = size - header_.mime_types;
  if (length > kMaxMimeBytes) length = kMaxMimeBytes;
  if (!mime_.put_zeros(length)) [[unlikely]] return ZimResult::OutOfMemory;
  if (!read_file(header_.mime_types, mime_.writable_view())) [[unlikely]] return ZimResult::ReadError;
  ByteReader in(mime_.view());
  StringView name;
  for (;;) {
    const uint64_t at = in.position();
    if (!take_text(in, &name)) [[unlikely]] return ZimResult::Damaged;
    if (name.empty()) break;
    if (!mime_starts_.push_back(static_cast<uint32_t>(at))) [[unlikely]] return ZimResult::OutOfMemory;
  }
  mime_.truncate(in.position());
  return ZimResult::Ok;
}

ZimResult ZimArchive::find_titles() {
  title_count_ = 0;
  if (header_.one_namespace()) {
    static constexpr StringView kLists[] = {"listing/titleOrdered/v1", "listing/titleOrdered/v0"};      // articles only; everything
    ZimEntry list(allocator_);
    for (const StringView name : kLists) {
      uint64_t size = 0;
      ZimRange place;
      if (find('X', name, &list) != ZimResult::Ok || list.redirect || size_of(list, &size) != ZimResult::Ok || size < 4 || size % 4 != 0 || size / 4 > header_.entries) continue;
      const ZimResult found = place_of(list, &place);
      if (found == ZimResult::Ok) {
        titles_at_ = place.offset;
      } else {
        titles_.clear();
        if (read(list, kMaxTitleListBytes, &titles_) != ZimResult::Ok) continue;
      }
      title_count_ = static_cast<uint32_t>(size / 4);
      return ZimResult::Ok;
    }
  }
  // The list of the header has the entries of all namespaces, one namespace after the other.
  if (header_.titles > source_->size() || uint64_t{header_.entries} * 4 > source_->size() - header_.titles) return ZimResult::Ok;      // (none: no titles to look for)
  titles_at_ = header_.titles;
  title_count_ = header_.entries;
  ZimEntry at(allocator_);
  const auto first_from = [&](uint8_t space, uint32_t* out) {
    uint32_t low = 0, high = header_.entries;
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      const ZimResult r = by_title(middle, &at);
      if (r != ZimResult::Ok) [[unlikely]] return r;
      if (static_cast<uint8_t>(at.space) < space) low = middle + 1;
      else high = middle;
    }
    *out = low;
    return ZimResult::Ok;
  };
  uint32_t first = 0, end = 0;
  const uint8_t space = static_cast<uint8_t>(content_space());
  if (first_from(space, &first) != ZimResult::Ok || first_from(static_cast<uint8_t>(space + 1), &end) != ZimResult::Ok) {      // (a damaged list: the archive can still be read)
    title_count_ = 0;
    return ZimResult::Ok;
  }
  titles_at_ += uint64_t{first} * 4;
  title_count_ = end - first;
  return ZimResult::Ok;
}

// ---- entries ----------------------------------------------------------------------------------------------------------------------------------------

ZimResult ZimArchive::entry(uint32_t index, ZimEntry* out) {
  if (index >= header_.entries) [[unlikely]] return ZimResult::Missing;
  {
    kernel::ScopedMutex lock(mutex_);
    const ZimEntry* known = known_[index % kKnownEntries].get();
    if (known && known->index == index) return out->copy_from(*known) ? ZimResult::Ok : ZimResult::OutOfMemory;
  }
  const ZimResult result = read_entry(index, out);
  if (result != ZimResult::Ok) [[unlikely]] return result;
  // (without the memory for it the entry is read again the next time)
  UniquePointer<ZimEntry> keep = UniquePointer<ZimEntry>::make(allocator_, allocator_);
  if (keep && keep->copy_from(*out)) {
    kernel::ScopedMutex lock(mutex_);
    known_[index % kKnownEntries].swap(keep);
  }
  return ZimResult::Ok;
}

ZimResult ZimArchive::read_entry(uint32_t index, ZimEntry* out) {
  uint64_t at = 0;
  if (!read64(header_.paths + uint64_t{index} * 8, &at)) [[unlikely]] return ZimResult::ReadError;
  if (at < kZimHeaderBytes || at >= source_->size()) [[unlikely]] return ZimResult::Damaged;
  const uint64_t there = source_->size() - at;
  uint8_t few[256];
  ByteBuffer many(allocator_);
  ByteView bytes = ByteView(few).at_most(there);
  for (;;) {
    if (!read_file(at, bytes)) [[unlikely]] return ZimResult::ReadError;
    ByteReader in(bytes);
    out->index = index;
    out->mime = in.le16();
    (void)in.skip(1);      // the length of the extra parameters, which nothing uses
    out->space = static_cast<char>(in.u8());
    (void)in.skip(4);      // the revision
    out->redirect = out->mime == kRedirect;
    out->target = out->redirect ? in.le32() : kNoEntry;
    const bool content = out->mime < kFirstSpecialMime;
    out->cluster = content ? in.le32() : 0;
    out->blob = content ? in.le32() : 0;
    if (!in.ok()) [[unlikely]] return ZimResult::Damaged;
    StringView path, title;
    if (take_text(in, &path) && take_text(in, &title))
      return out->path.assign(path) && out->title.assign(title.empty() ? path : title) ? ZimResult::Ok : ZimResult::OutOfMemory;
    if (bytes.size() >= there || bytes.size() > kMaxPathBytes) [[unlikely]] return ZimResult::Damaged;
    many.clear();
    const uint64_t more = bytes.size() * 8;
    if (!many.append_unwritten(more < there ? more : there)) [[unlikely]] return ZimResult::OutOfMemory;
    bytes = many.writable_view();
  }
}

ZimResult ZimArchive::find(char space, StringView path, ZimEntry* out) {
  uint32_t low = 0, high = header_.entries;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const ZimResult result = entry(middle, out);
    if (result != ZimResult::Ok) [[unlikely]] return result;
    const int order = compare_entry(space, path, *out);
    if (order == 0) return ZimResult::Ok;
    if (order < 0) high = middle;
    else low = middle + 1;
  }
  return ZimResult::Missing;
}

ZimResult ZimArchive::resolve(ZimEntry* at) {
  for (uint32_t i = 0; i < kMaxRedirections; ++i) {
    if (!at->redirect) return ZimResult::Ok;
    const uint32_t target = at->target;
    if (target >= header_.entries) [[unlikely]] return ZimResult::Damaged;
    const ZimResult result = entry(target, at);
    if (result != ZimResult::Ok) [[unlikely]] return result;
  }
  return ZimResult::Damaged;
}

ZimResult ZimArchive::main_page(ZimEntry* out) {
  ZimResult result = header_.main_page < header_.entries ? entry(header_.main_page, out) : ZimResult::Missing;
  if (result != ZimResult::Ok) result = find('W', "mainPage", out);
  if (result == ZimResult::Ok) result = resolve(out);
  if (result == ZimResult::Ok || title_count_ == 0) return result;
  result = by_title(0, out);      // an archive without one: the first page there is
  return result == ZimResult::Ok ? resolve(out) : result;
}

StringView ZimArchive::mime_type(const ZimEntry& entry) const {
  const uint32_t* start = mime_starts_.get(entry.mime);
  if (!start) return {};
  const StringView rest = StringView(mime_.view()).without_prefix(*start);
  const uint64_t end = rest.find('\0');
  return end == StringView::npos ? StringView() : rest.first(end);
}

// ---- contents ---------------------------------------------------------------------------------------------------------------------------------------

ZimResult ZimArchive::cluster_place(uint32_t number, ClusterPlace* out) {
  if (number >= header_.clusters) [[unlikely]] return ZimResult::Damaged;
  uint64_t start = 0;
  if (!read64(header_.cluster_pointers + uint64_t{number} * 8, &start)) [[unlikely]] return ZimResult::ReadError;
  if (start < kZimHeaderBytes || start >= source_->size()) [[unlikely]] return ZimResult::Damaged;
  uint8_t info = 0;
  if (!read_file(start, ByteView(&info, 1))) [[unlikely]] return ZimResult::ReadError;
  out->offset = start + 1;
  out->limit = source_->size() - out->offset;
  out->compression = info & 15;
  out->width = (info & 0x10) ? 8 : 4;
  return ZimResult::Ok;
}

ZimResult ZimArchive::blob_in_file(const ClusterPlace& place, uint32_t blob, ZimRange* out) {
  // The first offset says how long the table of offsets is.
  uint8_t bytes[16];
  const ByteView two = ByteView(bytes).first(uint64_t{place.width} * 2), one = two.first(place.width);
  const auto number = [&place](ByteReader& in) { return place.width == 8 ? in.le64() : in.le32(); };
  if (place.limit < one.size() || !read_file(place.offset, one)) [[unlikely]] return ZimResult::Damaged;
  ByteReader first(one);
  const uint64_t table = number(first);
  if (table < place.width || table % place.width != 0 || table > place.limit || uint64_t{blob} + 1 >= table / place.width) [[unlikely]] return ZimResult::Damaged;
  if (!read_file(place.offset + uint64_t{blob} * place.width, two)) [[unlikely]] return ZimResult::ReadError;
  ByteReader in(two);
  const uint64_t start = number(in), end = number(in);
  if (start < table || end < start || end > place.limit) [[unlikely]] return ZimResult::Damaged;
  *out = {place.offset + start, end - start};
  return ZimResult::Ok;
}

ZimResult ZimArchive::blob_in_memory(const Cluster& cluster, uint32_t blob, ZimRange* out) {
  if (blob >= cluster.blobs) [[unlikely]] return ZimResult::Damaged;
  ByteReader in(cluster.bytes.view());
  (void)in.seek(uint64_t{blob} * cluster.width);
  const uint64_t start = cluster.width == 8 ? in.le64() : in.le32(), end = cluster.width == 8 ? in.le64() : in.le32();
  if (!in.ok() || start < (uint64_t{cluster.blobs} + 1) * cluster.width || end < start || end > cluster.bytes.size()) [[unlikely]] return ZimResult::Damaged;
  *out = {start, end - start};
  return ZimResult::Ok;
}

ZimResult ZimArchive::load(uint32_t number, const ClusterPlace& place, SharedPointer<Cluster>* out) {
  {
    kernel::ScopedMutex lock(mutex_);
    for (Kept& kept : clusters_)
      if (kept.cluster->number == number) {
        kept.used = ++uses_;
        *out = kept.cluster;
        return ZimResult::Ok;
      }
  }
  constexpr uint8_t kXz = 4, kZstd = 5;
  if (place.compression != kXz && place.compression != kZstd) return ZimResult::Unsupported;
  uint64_t length = 0;
  const uint64_t limit = place.limit < kMaxClusterBytes ? place.limit : kMaxClusterBytes;
  if (!(place.compression == kXz ? xz_stream_length : zstd_frame_length)(*source_, place.offset, limit, &length)) [[unlikely]] return ZimResult::Damaged;
  SharedPointer<Cluster> cluster = SharedPointer<Cluster>::make(allocator_, allocator_);
  ByteBuffer packed(allocator_);
  if (!cluster || !packed.append_unwritten(length)) [[unlikely]] return ZimResult::OutOfMemory;
  if (!read_file(place.offset, packed.writable_view())) [[unlikely]] return ZimResult::ReadError;
  if (!(place.compression == kXz ? media::xz_decompress : media::zstd_decompress)(packed.view(), &cluster->bytes, kMaxClusterBytes)) [[unlikely]] return ZimResult::Damaged;
  ByteReader in(cluster->bytes.view());
  const uint64_t table = place.width == 8 ? in.le64() : in.le32();
  if (!in.ok() || table < place.width || table % place.width != 0 || table > cluster->bytes.size() || table / place.width > UINT32_MAX) [[unlikely]] return ZimResult::Damaged;
  cluster->number = number;
  cluster->width = place.width;
  cluster->blobs = static_cast<uint32_t>(table / place.width - 1);

  kernel::ScopedMutex lock(mutex_);
  // Make room: the ones that were not used for the longest time go.
  uint64_t bytes = cluster->bytes.size();
  for (const Kept& kept : clusters_) bytes += kept.cluster->bytes.size();
  while (clusters_.count() > 0 && (clusters_.count() >= kKeptClusters || bytes > kKeptClusterBytes)) {
    uint64_t oldest = 0;
    for (uint64_t i = 1; i < clusters_.count(); ++i) oldest = clusters_[i].used < clusters_[oldest].used ? i : oldest;
    bytes -= clusters_[oldest].cluster->bytes.size();
    (void)clusters_.remove_at(oldest);
  }
  (void)clusters_.push_back(Kept{cluster, ++uses_});      // (not kept without memory for it: it is loaded again the next time)
  *out = util::move(cluster);
  return ZimResult::Ok;
}

ZimResult ZimArchive::place_of(const ZimEntry& entry, ZimRange* out) {
  if (entry.mime >= kFirstSpecialMime) [[unlikely]] return ZimResult::Missing;
  ClusterPlace place;
  const ZimResult result = cluster_place(entry.cluster, &place);
  if (result != ZimResult::Ok) [[unlikely]] return result;
  return place.compression > 1 ? ZimResult::Unsupported : blob_in_file(place, entry.blob, out);
}

ZimResult ZimArchive::size_of(const ZimEntry& entry, uint64_t* size) {
  ZimRange range;
  ZimResult result = place_of(entry, &range);
  if (result == ZimResult::Unsupported) {
    ClusterPlace place;
    SharedPointer<Cluster> cluster;
    result = cluster_place(entry.cluster, &place);
    if (result == ZimResult::Ok) result = load(entry.cluster, place, &cluster);
    if (result == ZimResult::Ok) result = blob_in_memory(*cluster, entry.blob, &range);
  }
  *size = range.length;
  return result;
}

ZimResult ZimArchive::read(const ZimEntry& entry, uint64_t limit, ByteBuffer* out) {
  uint64_t size = 0;
  const ZimResult result = size_of(entry, &size);
  if (result != ZimResult::Ok) [[unlikely]] return result;
  if (size > limit) return ZimResult::TooLarge;
  const uint64_t before = out->size();
  if (!out->append_unwritten(size)) [[unlikely]] return ZimResult::OutOfMemory;
  const ZimResult done = read_part(entry, 0, out->writable_view().dropped(before));
  if (done != ZimResult::Ok) [[unlikely]] out->truncate(before);
  return done;
}

ZimResult ZimArchive::read_part(const ZimEntry& entry, uint64_t offset, ByteView out) {
  ZimRange range;
  ZimResult result = place_of(entry, &range);
  const auto inside = [&] { return offset <= range.length && out.size() <= range.length - offset; };
  if (result == ZimResult::Ok) {
    if (!inside()) [[unlikely]] return ZimResult::TooLarge;
    return out.empty() || read_file(range.offset + offset, out) ? ZimResult::Ok : ZimResult::ReadError;
  }
  if (result != ZimResult::Unsupported) [[unlikely]] return result;
  ClusterPlace place;
  SharedPointer<Cluster> cluster;
  result = cluster_place(entry.cluster, &place);
  if (result == ZimResult::Ok) result = load(entry.cluster, place, &cluster);
  if (result == ZimResult::Ok) result = blob_in_memory(*cluster, entry.blob, &range);
  if (result != ZimResult::Ok) [[unlikely]] return result;
  if (!inside()) [[unlikely]] return ZimResult::TooLarge;
  if (!out.empty()) out.copy_from(cluster->bytes.view().subview(range.offset + offset, out.size()));
  return ZimResult::Ok;
}

ZimResult ZimArchive::metadata(StringView name, String* out) {
  ZimEntry entry(allocator_);
  ZimResult result = find('M', name, &entry);
  if (result == ZimResult::Ok) result = resolve(&entry);
  if (result != ZimResult::Ok) return result;
  ByteBuffer text(allocator_);
  result = read(entry, 1u << 20, &text);
  if (result != ZimResult::Ok) return result;
  return out->assign(StringView(text.view())) ? ZimResult::Ok : ZimResult::OutOfMemory;
}

// ---- titles -----------------------------------------------------------------------------------------------------------------------------------------

ZimResult ZimArchive::title_index(uint32_t place, uint32_t* index) {
  if (place >= title_count_) [[unlikely]] return ZimResult::Missing;
  const uint64_t at = uint64_t{place} * 4;
  if (titles_.size() == 0) return read32(titles_at_ + at, index) ? ZimResult::Ok : ZimResult::ReadError;
  ByteReader in(titles_.view());
  (void)in.seek(at);
  *index = in.le32();
  return in.ok() ? ZimResult::Ok : ZimResult::Damaged;
}

ZimResult ZimArchive::by_title(uint32_t place, ZimEntry* out) {
  uint32_t index = 0;
  const ZimResult result = title_index(place, &index);
  if (result != ZimResult::Ok) [[unlikely]] return result;
  return index < header_.entries ? entry(index, out) : ZimResult::Damaged;
}

ZimResult ZimArchive::title_place(StringView title, uint32_t* place) {
  ZimEntry at(allocator_);
  uint32_t low = 0, high = title_count_;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const ZimResult result = by_title(middle, &at);
    if (result != ZimResult::Ok) [[unlikely]] return result;
    if (at.title.view().compare(title) < 0) low = middle + 1;
    else high = middle;
  }
  *place = low;
  return ZimResult::Ok;
}

// ---- archives in parts ------------------------------------------------------------------------------------------------------------------------------

bool PartedByteSource::add(UniquePointer<media::IByteSource> part) {
  const uint64_t start = size_, bytes = part->size();
  if (bytes > UINT64_MAX - start || !parts_.push_back(Part{util::move(part), start})) [[unlikely]] return false;
  size_ += bytes;
  return true;
}

uint64_t PartedByteSource::read(uint64_t offset, ByteView out) {
  uint64_t low = 0, high = parts_.count(), done = 0;      // the last part that starts at or before the offset is before `high`
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (parts_[middle].start <= offset) low = middle + 1;
    else high = middle;
  }
  for (uint64_t i = low ? low - 1 : 0; i < parts_.count() && done < out.size(); ++i) {
    const uint64_t inside = offset + done - parts_[i].start, there = parts_[i].source->size();
    if (inside >= there) continue;
    const uint64_t left = out.size() - done, wanted = left < there - inside ? left : there - inside;
    const uint64_t got = parts_[i].source->read(inside, out.subview(done, wanted));
    done += got;
    if (got != wanted) [[unlikely]] break;
  }
  return done;
}

}  // namespace knowledge
