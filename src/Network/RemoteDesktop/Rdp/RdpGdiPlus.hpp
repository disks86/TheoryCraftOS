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

// GDI+ 1.1 remoting (MS-RDPEGDI 2.2.1.3, 2.2.2.2.1.3.6, 2.2.2.3.4): the Draw GDI+ capability set, the six alternate secondary orders
// (Draw GDI+ First/Next/End, Draw GDI+ Cache First/Next/End), the five GDI+ caches, and the GDI+ Error PDU.
//  - Draw GDI+ orders carry a run of EMF+ records in pieces; at the End the run is complete (cbTotalSize), the records that refer to a cache
//    entry (the most significant bit of their Size set, a 16-bit cache index as their data) are replaced by the entry's records, the size
//    of the result is checked against cbTotalEmfSize, and the records are played by the EMF+ player onto the current drawing surface
//    (the screen or an offscreen bitmap).
//  - Cache orders carry the records of one cache entry (graphics state: an EmfPlusSetTSGraphics; brush, pen, image and image attributes:
//    EmfPlusObject records), stored in the entry CacheIndex of the cache CacheType once complete, after the entry is removed if the
//    order says GDIP_REMOVE_CACHEENTRY. The caches have the entries and the chunk sizes the capability set offers.
//  - The records may come with the 12-byte header of MS-EMFPLUS (Type, Flags, Size, DataSize) or the 8-byte form servers send (Type,
//    Flags, Size: the data follows); a run is read with the form of its first record.
//  - What is wrong with an order's contents (records that do not play, a cache entry that does not exist or is too large, sizes that do
//    not add up) is not a protocol failure: the order is dropped, the GDI+ Error PDU is to be sent (once: error_pending()), and GDI+ orders
//    are no longer drawn (the server goes over to bitmaps, 3.2.5.2.4). An order cut short is a protocol failure (the order stream cannot
//    be read past it).
#pragma once
#include <stdint.h>
#include "Graphics/Metafile/EmfPlusPlayer.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGdi.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/UniquePointer.hpp"

namespace font {
class FontSet;
}

namespace network::remote::rdp {

class GdiPlusOrders {
 public:
  explicit GdiPlusOrders(allocators::IAllocator& allocator);
  ~GdiPlusOrders();
  GdiPlusOrders(const GdiPlusOrders&) = delete;
  GdiPlusOrders& operator=(const GdiPlusOrders&) = delete;

  // --- the capability set (TS_DRAW_GDIPLUS_CAPABILITYSET, CAPSTYPE_DRAWGDIPLUS)
  static constexpr uint16_t kCapDrawGdiPlus = 0x0016;
  static constexpr uint32_t kSupported = 1, kCacheLevelOne = 1;
  static constexpr uint32_t kGdipVersion = 0x00010001;   // GDI+ 1.1 (the build of the client's GDI+: this player's version)
  // The body after capabilitySetType and lengthCapability (36 bytes).
  [[nodiscard]] static bool write_capability(ByteBuffer* out);

  // --- the caches (DRAW_GDIPLUS_CACHE_TYPE 1..5: graphics, brush, pen, image, image attributes)
  static constexpr uint32_t kCacheTypes = 5;
  static constexpr uint16_t kCacheEntries[kCacheTypes] = {10, 5, 5, 10, 2};   // the maxima of 2.2.1.3.1
  static constexpr uint32_t kChunkBytes[kCacheTypes] = {512, 2048, 1024, 4096, 64};   // graphics, brush, pen, (image chunk), attributes
  static constexpr uint32_t kImageCacheChunks = 256, kImageMaxChunks = 128;
  bool has_cache_entry(uint32_t type, uint32_t index) const;

  // --- the orders
  static constexpr uint8_t kFirst = 0x05, kNext = 0x06, kEnd = 0x07, kCacheFirst = 0x08, kCacheNext = 0x09, kCacheEnd = 0x0A;
  enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
  // One order of alternate secondary type `type` (5..10), `r` after its header byte. Drawing goes to `target`; what it changed is added to
  // `*damage`. Corrupt: the order is cut short (the rest of the update cannot be read).
  [[nodiscard]] Status order(uint8_t type, ByteReader& r, gdi::Target target, gdi::Rect* damage);
  // A new connection: the caches, the objects and any order in pieces are dropped, drawing is enabled again.
  void reset();

  // --- the GDI+ Error PDU (PDUTYPE2_DRAWGDIPLUS_ERROR_PDU, after the share data header: flags)
  static constexpr uint8_t kPdu2DrawGdiPlusError = 49;
  static constexpr uint32_t kErrFlushAndDisable = 0x00000001;
  [[nodiscard]] static bool write_error_pdu(ByteBuffer* out) { return out->put32(kErrFlushAndDisable); }
  // An order failed and the Error PDU has not been sent yet: true once (the caller sends it).
  bool take_error() {
    const bool pending = error_pending_;
    error_pending_ = false;
    return pending;
  }
  bool error_pending() const { return error_pending_; }
  bool disabled() const { return disabled_; }
  const char* failure() const { return failure_; }
  // For the tests.
  uint32_t drawings() const { return drawings_; }

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : records(allocator) {}
    ByteBuffer records;      // the entry's records, with 12-byte headers
    uint32_t wire_size = 0;  // their size as sent (what a reference to them adds to cbTotalEmfSize)
    bool valid = false;
  };
  // A run of records with 12-byte headers made of `wire` (in either header form) into `*out`; cache references are expanded when
  // `expand` (the size with them in `*emf_size`), else they make the run invalid.
  bool normalize(ConstByteView wire, bool expand, ByteBuffer* out, uint64_t* emf_size);
  bool cache_type_of(uint16_t type, uint16_t flags, uint32_t* cache) const;
  Status reject(const char* why);   // an order whose contents are wrong: dropped, the error to be reported
  Status draw(gdi::Target target, gdi::Rect* damage);
  Status store();   // the completed cache order into its entry

  allocators::IAllocator& allocator_;
  UniquePointer<font::FontSet> fonts_;
  bool fonts_loaded_ = false;
  graphics::metafile::Canvas canvas_;
  graphics::metafile::TextEngine text_;
  graphics::metafile::EmfPlusPlayer player_;
  uint32_t target_width_ = 0, target_height_ = 0;
  const uint32_t* target_pixels_ = nullptr;
  UniquePointer<Entry> entries_[kCacheTypes][10];
  uint32_t image_chunks_ = 0;   // in use in the image cache

  // The order in pieces.
  ByteBuffer draw_;
  bool drawing_ = false;
  uint32_t draw_total_ = 0, draw_emf_total_ = 0;
  ByteBuffer cache_;
  bool caching_ = false;
  uint16_t cache_type_ = 0, cache_index_ = 0;
  uint32_t cache_total_ = 0;
  ByteBuffer expanded_;

  bool error_pending_ = false, disabled_ = false;
  uint32_t drawings_ = 0;
  const char* failure_ = "";
};

}  // namespace network::remote::rdp
