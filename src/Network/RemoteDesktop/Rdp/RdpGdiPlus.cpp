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

#include "Network/RemoteDesktop/Rdp/RdpGdiPlus.hpp"
#include "Font/FontSet.hpp"

namespace network::remote::rdp {

namespace {

using graphics::metafile::Matrix;
using graphics::metafile::PlayStatus;
using graphics::metafile::Surface;

constexpr uint32_t kSizeCached = 0x80000000u;
constexpr uint8_t kRemoveEntry = 0x01;
constexpr uint16_t kRecordObject = 0x4008, kRecordSetTSGraphics = 0x4039;
constexpr uint16_t kRecordFirst = 0x4001, kRecordLast = 0x403A;

uint32_t read32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

// Whether a run uses the 12-byte header: its first record's DataSize field (the four bytes after Size) holds Size - 12.
bool twelve_byte_headers(ConstByteView wire) {
  if (wire.size() < 12) return false;
  const uint32_t size = read32(wire, 4) & ~kSizeCached;
  return size >= 12 && read32(wire, 8) == size - 12;
}

}  // namespace

GdiPlusOrders::GdiPlusOrders(allocators::IAllocator& allocator)
    : allocator_(allocator), canvas_(allocator), text_(allocator, nullptr), player_(allocator, canvas_, &text_), draw_(allocator), cache_(allocator),
      expanded_(allocator) {
  reset();
}

GdiPlusOrders::~GdiPlusOrders() = default;

bool GdiPlusOrders::write_capability(ByteBuffer* out) {
  // drawGDIPlusSupportLevel, GdipVersion, drawGdiplusCacheLevel; GdipCacheEntries (graphics, brush, pen, image, image attributes);
  // GdipCacheChunkSize (graphics, brush, pen, image attributes); GdipImageCacheProperties (chunk size, total chunks, chunks per image).
  return out->put32(kSupported) && out->put32(kGdipVersion) && out->put32(kCacheLevelOne) && out->put16(kCacheEntries[0]) &&
         out->put16(kCacheEntries[1]) && out->put16(kCacheEntries[2]) && out->put16(kCacheEntries[3]) && out->put16(kCacheEntries[4]) &&
         out->put16(kChunkBytes[0]) && out->put16(kChunkBytes[1]) && out->put16(kChunkBytes[2]) && out->put16(kChunkBytes[4]) &&
         out->put16(kChunkBytes[3]) && out->put16(kImageCacheChunks) && out->put16(kImageMaxChunks);
}

void GdiPlusOrders::reset() {
  for (auto& cache : entries_)
    for (UniquePointer<Entry>& e : cache) e.reset();
  image_chunks_ = 0;
  draw_.clear(), cache_.clear();
  drawing_ = caching_ = false;
  error_pending_ = disabled_ = false;
  failure_ = "";
  target_width_ = target_height_ = 0;
  target_pixels_ = nullptr;
  player_.begin(Matrix{}, 96, 96);
}

bool GdiPlusOrders::has_cache_entry(uint32_t type, uint32_t index) const {
  return type >= 1 && type <= kCacheTypes && index < kCacheEntries[type - 1] && entries_[type - 1][index] && entries_[type - 1][index]->valid;
}

GdiPlusOrders::Status GdiPlusOrders::reject(const char* why) {
  failure_ = why;
  drawing_ = caching_ = false;
  draw_.clear(), cache_.clear();
  if (!disabled_) {   // (3.2.5.2.4: further errors are ignored)
    disabled_ = true;
    error_pending_ = true;
  }
  return Status::Ok;
}

bool GdiPlusOrders::cache_type_of(uint16_t type, uint16_t flags, uint32_t* cache) const {
  if (type == kRecordSetTSGraphics) {
    *cache = 1;
    return true;
  }
  if (type != kRecordObject) return false;
  switch ((flags >> 8) & 0x7F) {   // ObjectType
    case 1: *cache = 2; return true;   // brush
    case 2: *cache = 3; return true;   // pen
    case 5: *cache = 4; return true;   // image
    case 8: *cache = 5; return true;   // image attributes
    default: return false;
  }
}

bool GdiPlusOrders::normalize(ConstByteView wire, bool expand, ByteBuffer* out, uint64_t* emf_size) {
  const bool twelve = twelve_byte_headers(wire);
  const uint32_t header = twelve ? 12 : 8;
  ByteReader r(wire);
  uint64_t total = 0;
  while (r.remaining() != 0) {
    const uint16_t type = r.le16(), flags = r.le16();
    const uint32_t raw = r.le32();
    const uint32_t size = raw & ~kSizeCached;
    if (!r.ok() || size < header || size - 8 > r.remaining() || type < kRecordFirst || type > kRecordLast) [[unlikely]] return false;
    uint32_t data_size = size - header;
    if (twelve) {
      data_size = r.le32();
      if (data_size > size - 12) [[unlikely]] return false;
    }
    const ConstByteView body = r.take(size - header);
    if (!r.ok()) [[unlikely]] return false;
    if (raw & kSizeCached) {   // a reference: the cache index, then the entry's records in its place
      uint32_t cache = 0;
      if (!expand || data_size < 2 || !cache_type_of(type, flags, &cache)) [[unlikely]] return false;
      const uint32_t index = uint32_t{body[0]} | uint32_t{body[1]} << 8;
      if (!has_cache_entry(cache, index)) [[unlikely]] return false;
      const Entry& e = *entries_[cache - 1][index];
      if (!out->append(e.records.view())) [[unlikely]] return false;
      total += e.wire_size;
      continue;
    }
    if (!out->put16(type) || !out->put16(flags) || !out->put32(data_size + 12) || !out->put32(data_size) || !out->append(body.first(data_size)))
      [[unlikely]]
      return false;
    total += size;
  }
  if (emf_size) *emf_size = total;
  return true;
}

GdiPlusOrders::Status GdiPlusOrders::draw(gdi::Target target, gdi::Rect* damage) {
  expanded_.clear();
  uint64_t emf_size = 0;
  if (!normalize(draw_.view(), true, &expanded_, &emf_size)) [[unlikely]] return reject("Draw GDI+ records that are not valid, or a cache entry that does not exist");
  if (emf_size != draw_emf_total_) [[unlikely]] return reject("Draw GDI+ records whose size with the cached ones is not cbTotalEmfSize");
  if (!target.valid() || target.width == 0 || target.height == 0) return Status::Ok;
  if (!fonts_loaded_) {   // (the bundled fonts are read when the first drawing comes: most sessions draw no GDI+ text)
    fonts_loaded_ = true;
    fonts_ = UniquePointer<font::FontSet>::make(allocator_, allocator_);
    if (fonts_ && fonts_->add_bundled_fonts()) text_.set_fonts(fonts_.get());
  }
  if (target.width != target_width_ || target.height != target_height_ || target.pixels.data() != target_pixels_) {
    target_width_ = target.width, target_height_ = target.height, target_pixels_ = target.pixels.data();
    canvas_.set_target(Surface{target.pixels, target.width, target.height});
    player_.retarget();
  }
  canvas_.reset_damage();
  const PlayStatus status = player_.records(expanded_.view());
  const graphics::metafile::IRect d = canvas_.damage();
  if (d.right > d.left && d.bottom > d.top) gdi::unite(damage, gdi::Rect{d.left, d.top, d.right, d.bottom});
  ++drawings_;
  switch (status) {
    case PlayStatus::Ok: return Status::Ok;
    case PlayStatus::OutOfMemory: return Status::OutOfMemory;
    default: return reject("Draw GDI+ records that could not be played");
  }
}

GdiPlusOrders::Status GdiPlusOrders::store() {
  const uint32_t type = cache_type_, index = cache_index_;
  expanded_.clear();
  if (!normalize(cache_.view(), false, &expanded_, nullptr)) [[unlikely]] return reject("Draw GDI+ Cache records that are not valid");
  // Every record must be of the cache's kind (an image may come as several continued EmfPlusObject records).
  ByteReader r(expanded_.view());
  while (r.remaining() != 0) {
    const uint16_t t = r.le16(), f = r.le16();
    const uint32_t size = r.le32();
    r.skip(size - 8);
    uint32_t kind = 0;
    if (!cache_type_of(t, f, &kind) || kind != type) [[unlikely]] return reject("a Draw GDI+ Cache order whose records are not of its cache type");
  }
  const uint64_t bytes = cache_.size();
  uint32_t chunks = 0;
  if (type == 4) {   // the image cache counts chunks
    chunks = static_cast<uint32_t>((bytes + kChunkBytes[3] - 1) / kChunkBytes[3]);
    if (chunks > kImageMaxChunks) [[unlikely]] return reject("a GDI+ image cache entry larger than the image cache allows");
  } else if (bytes > kChunkBytes[type - 1]) [[unlikely]] {
    return reject("a GDI+ cache entry larger than its chunk size");
  }
  UniquePointer<Entry>& slot = entries_[type - 1][index];
  uint32_t freed = 0;
  if (slot && slot->valid && type == 4) freed = static_cast<uint32_t>((slot->wire_size + kChunkBytes[3] - 1) / kChunkBytes[3]);
  if (type == 4 && chunks > kImageCacheChunks - (image_chunks_ - freed)) [[unlikely]] return reject("GDI+ images larger than the image cache");
  if (!slot) {
    slot = UniquePointer<Entry>::make(allocator_, allocator_);
    if (!slot) [[unlikely]] return Status::OutOfMemory;
  }
  slot->records.clear();
  if (!slot->records.append(expanded_.view())) [[unlikely]] {
    slot->valid = false;
    image_chunks_ -= freed;
    return Status::OutOfMemory;
  }
  image_chunks_ = image_chunks_ - freed + chunks;
  slot->wire_size = static_cast<uint32_t>(bytes);
  slot->valid = true;
  return Status::Ok;
}

GdiPlusOrders::Status GdiPlusOrders::order(uint8_t type, ByteReader& r, gdi::Target target, gdi::Rect* damage) {
  if (type == kFirst || type == kNext || type == kEnd) {
    (void)r.u8();   // pad1Octet
    const uint16_t size = r.le16();
    uint32_t total = 0, emf_total = 0;
    if (type != kNext) total = r.le32(), emf_total = r.le32();
    const ConstByteView records = r.take(size);
    if (!r.ok()) [[unlikely]] {
      failure_ = "a Draw GDI+ order cut short";
      return Status::Corrupt;
    }
    if (disabled_) return Status::Ok;   // (the server was told to stop: what still comes is not drawn)
    if (type == kFirst || (type == kEnd && !drawing_)) {
      if (type == kFirst && drawing_) return reject("a Draw GDI+ First order before the last drawing ended");
      draw_.clear();
      drawing_ = true;
      draw_total_ = total, draw_emf_total_ = emf_total;
    } else if (!drawing_) [[unlikely]] {
      return reject("a Draw GDI+ Next order without a First");
    }
    if (records.size() > draw_total_ - draw_.size()) [[unlikely]] return reject("Draw GDI+ orders longer than their cbTotalSize");
    if (!draw_.append(records)) [[unlikely]] return Status::OutOfMemory;
    if (type != kEnd) return Status::Ok;
    drawing_ = false;
    if (total != draw_total_ || emf_total != draw_emf_total_ || draw_.size() != draw_total_) [[unlikely]]
      return reject("a Draw GDI+ End order whose sizes do not agree with its First");
    const Status s = draw(target, damage);
    draw_.clear();
    return s;
  }
  // The cache orders.
  const uint8_t flags = r.u8();
  const uint16_t cache_type = r.le16(), index = r.le16(), size = r.le16();
  uint32_t total = 0;
  if (type != kCacheNext) total = r.le32();
  const ConstByteView records = r.take(size);
  if (!r.ok()) [[unlikely]] {
    failure_ = "a Draw GDI+ Cache order cut short";
    return Status::Corrupt;
  }
  if (disabled_) return Status::Ok;
  if (cache_type < 1 || cache_type > kCacheTypes || index >= kCacheEntries[cache_type - 1]) [[unlikely]]
    return reject("a Draw GDI+ Cache order for a cache entry that was not offered");
  if (flags & kRemoveEntry) {
    UniquePointer<Entry>& slot = entries_[cache_type - 1][index];
    if (slot && slot->valid && cache_type == 4) image_chunks_ -= static_cast<uint32_t>((slot->wire_size + kChunkBytes[3] - 1) / kChunkBytes[3]);
    slot.reset();
  }
  if (type == kCacheFirst || (type == kCacheEnd && !caching_)) {
    if (type == kCacheFirst && caching_) return reject("a Draw GDI+ Cache First order before the last one ended");
    cache_.clear();
    caching_ = true;
    cache_type_ = cache_type, cache_index_ = index, cache_total_ = total;
  } else if (!caching_ || cache_type != cache_type_ || index != cache_index_) [[unlikely]] {
    return reject("a Draw GDI+ Cache order that does not continue the one before");
  }
  if (records.size() > cache_total_ - cache_.size()) [[unlikely]] return reject("Draw GDI+ Cache orders longer than their cbTotalSize");
  if (!cache_.append(records)) [[unlikely]] return Status::OutOfMemory;
  if (type != kCacheEnd) return Status::Ok;
  caching_ = false;
  if (total != cache_total_ || cache_.size() != cache_total_) [[unlikely]]
    return reject("a Draw GDI+ Cache End order whose size does not agree with its First");
  const Status s = store();
  cache_.clear();
  return s;
}

}  // namespace network::remote::rdp
