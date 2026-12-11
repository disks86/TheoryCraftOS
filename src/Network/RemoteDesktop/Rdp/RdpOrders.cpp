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

#include "Network/RemoteDesktop/Rdp/RdpOrders.hpp"
#include "Kernel/Sync.hpp"
#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"
#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSurfaceCommands.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

// Control flags (MS-RDPEGDI 2.2.2.2.1.1.2).
constexpr uint8_t kStandard = 0x01, kSecondary = 0x02, kBounds = 0x04, kTypeChange = 0x08, kDeltaCoordinates = 0x10, kZeroBoundsDeltas = 0x20,
                  kZeroFieldByteBit0 = 0x40, kZeroFieldByteBit1 = 0x80;

// Primary order types (2.2.2.2.1.1.2).
constexpr uint8_t kDstBlt = 0x00, kPatBlt = 0x01, kScrBlt = 0x02, kLineTo = 0x09, kOpaqueRect = 0x0A, kSaveBitmap = 0x0B, kMemBlt = 0x0D, kMem3Blt = 0x0E,
                  kMultiDstBlt = 0x0F, kMultiPatBlt = 0x10, kMultiScrBlt = 0x11, kMultiOpaqueRect = 0x12, kFastIndex = 0x13, kPolygonSc = 0x14,
                  kPolygonCb = 0x15, kPolyline = 0x16, kFastGlyph = 0x18, kEllipseSc = 0x19, kEllipseCb = 0x1A, kGlyphIndex = 0x1B,
                  kDrawNineGrid = 0x07, kMultiDrawNineGrid = 0x08;
// The field flag bytes of each order type (one bit per field: ceil((fields + 1) / 8)); 0 for the types that do not exist.
constexpr uint8_t kFieldBytes[32] = {1, 2, 1, 0, 0, 0, 0, 1, 1, 2, 1, 1, 0, 2, 3, 1, 2, 2, 2, 2, 1, 2, 1, 0, 2, 1, 2, 3, 0, 0, 0, 0};

// Secondary order types (2.2.2.2.1.2.1.1) and alternate secondary order types (2.2.2.2.1.3.1.1).
constexpr uint8_t kCacheBitmap = 0x00, kCacheColorTable = 0x01, kCacheBitmapCompressed = 0x02, kCacheGlyph = 0x03, kCacheBitmapRev2 = 0x04,
                  kCacheBitmapCompressedRev2 = 0x05, kCacheBrush = 0x07, kCacheBitmapRev3 = 0x08;
constexpr uint8_t kSwitchSurface = 0x00, kCreateOffscreenBitmap = 0x01, kStreamBitmapFirst = 0x02, kStreamBitmapNext = 0x03, kCreateNineGridBitmap = 0x04,
                  kWindowOrder = 0x0B, kFrameMarker = 0x0D;
// Stream bitmaps (2.2.2.2.1.3.5): BitmapFlags and BitmapType.
constexpr uint8_t kStreamEnd = 0x01, kStreamCompressed = 0x02, kStreamRev2 = 0x04;
constexpr uint16_t kStreamNineGrid = 0x0001;

// Glyph flAccel bits and the fragment entries (2.2.2.2.1.1.2.13).
constexpr uint8_t kSoVertical = 0x04, kSoReversed = 0x08, kSoCharIncEqualBmBase = 0x20;
constexpr uint8_t kFragmentUse = 0xFE, kFragmentAdd = 0xFF;

// Brush styles (2.2.2.2.1.1.2.?: TS_BRUSH) and the hatches of HS_HORIZONTAL ... HS_DIAGCROSS, top row first, a set bit the foreground.
constexpr uint8_t kBsSolid = 0x00, kBsNull = 0x01, kBsHatched = 0x02, kBsPattern = 0x03, kCachedBrush = 0x80;
constexpr uint8_t kHatches[6][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00},   // HS_HORIZONTAL
    {0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08},   // HS_VERTICAL
    {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01},   // HS_FDIAGONAL
    {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80},   // HS_BDIAGONAL
    {0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0xFF, 0x08},   // HS_CROSS
    {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81},   // HS_DIAGCROSS
};

constexpr uint16_t kWaitingListIndex = 0x7FFF;
constexpr uint32_t kMaxDeltaRects = 45;
constexpr int32_t kNoOpaque = -32768;

using Status = DrawingOrders::Status;

gdi::Rect rect_of(int32_t x, int32_t y, int32_t w, int32_t h) { return gdi::Rect{x, y, x + w, y + h}; }
gdi::Rect inclusive(int32_t l, int32_t t, int32_t r, int32_t b) { return gdi::Rect{l, t, r + 1, b + 1}; }

// The delta encodings of the DELTA_RECTS and DELTA_PTS lists (2.2.2.2.1.1.1.4): a 7-bit signed value, or with 0x80 set a 15-bit one.
bool read_delta(ByteReader& r, int32_t* value) {
  const uint8_t b = r.u8();
  int32_t v = (b & 0x40) ? static_cast<int32_t>(b & 0x3F) - 0x40 : static_cast<int32_t>(b & 0x3F);
  if (b & 0x80) v = v * 256 + r.u8();
  *value = v;
  return r.ok();
}
// TWO_BYTE_SIGNED_ENCODING, TWO_BYTE_UNSIGNED_ENCODING and FOUR_BYTE_UNSIGNED_ENCODING (2.2.2.2.1.2.1.2 - 2.2.2.2.1.2.1.4).
int32_t two_byte_signed(ByteReader& r) {
  const uint8_t b = r.u8();
  int32_t v = b & 0x3F;
  if (b & 0x80) v = (v << 8) | r.u8();
  return (b & 0x40) ? -v : v;
}
uint32_t two_byte_unsigned(ByteReader& r) {
  const uint8_t b = r.u8();
  uint32_t v = b & 0x7F;
  if (b & 0x80) v = (v << 8) | r.u8();
  return v;
}
uint32_t four_byte_unsigned(ByteReader& r) {
  const uint8_t b = r.u8();
  uint32_t v = b & 0x3F;
  for (uint32_t i = 0; i < uint32_t(b >> 6); ++i) v = (v << 8) | r.u8();
  return v;
}

// The bits per pixel of a CBR2_*/CBR23_* or BMF_* identifier (0: none).
// A Delta-Encoded Rectangles list (2.2.2.2.1.1.1.5) of `entries` rectangles into `out` (kMaxDeltaRects of them). False if it is not valid.
bool delta_rects(ConstByteView list, uint32_t entries, gdi::Rect* out) {
  if (entries > kMaxDeltaRects) [[unlikely]] return false;
  ByteReader r(list);
  const ConstByteView zero = r.take((entries + 1) / 2);
  if (!r.ok()) [[unlikely]] return false;
  int32_t l = 0, t = 0, w = 0, h = 0, v = 0;
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t flags = (i & 1) ? zero[i / 2] & 0x0F : zero[i / 2] >> 4;
    if (!(flags & 0x8)) {
      if (!read_delta(r, &v)) [[unlikely]] return false;
      l += v;
    }
    if (!(flags & 0x4)) {
      if (!read_delta(r, &v)) [[unlikely]] return false;
      t += v;
    }
    if (!(flags & 0x2) && !read_delta(r, &w)) [[unlikely]] return false;
    if (!(flags & 0x1) && !read_delta(r, &h)) [[unlikely]] return false;
    out[i] = rect_of(l, t, w, h);
  }
  return true;
}

uint32_t bpp_of_id(uint32_t id, uint32_t session_bpp) {
  switch (id) {
    case 3: return 8;
    case 4: return session_bpp == 15 ? 15 : 16;   // (a 15-bit session's bitmaps are 5-5-5 under the 16-bit identifier)
    case 5: return 24;
    case 6: return 32;
    default: return 0;
  }
}

}  // namespace

// --- the order state ------------------------------------------------------------------------------------------------------------------

// The last value of every field of every primary order (an order leaves out the fields that have not changed), the bounds and the type.
struct DrawingOrders::State {
  uint8_t type = kPatBlt;
  int32_t bounds[4] = {};   // left, top, right, bottom (inclusive)
  struct Rect4 {
    int32_t x = 0, y = 0, w = 0, h = 0;
  };
  struct {
    Rect4 r;
    uint8_t rop = 0;
  } dst_blt;
  struct {
    Rect4 r;
    uint8_t rop = 0;
    uint32_t back = 0, fore = 0;
    BrushFields brush;
  } pat_blt;
  struct {
    Rect4 r;
    uint8_t rop = 0;
    int32_t sx = 0, sy = 0;
  } scr_blt;
  struct {
    Rect4 r;
    uint8_t rop = 0, entries = 0;
    Bytes list;
  } multi_dst_blt;
  struct {
    Rect4 r;
    uint8_t rop = 0, entries = 0;
    uint32_t back = 0, fore = 0;
    BrushFields brush;
    Bytes list;
  } multi_pat_blt;
  struct {
    Rect4 r;
    uint8_t rop = 0, entries = 0;
    int32_t sx = 0, sy = 0;
    Bytes list;
  } multi_scr_blt;
  struct {
    Rect4 r;
    uint32_t color = 0;
  } opaque_rect;
  struct {
    Rect4 r;
    uint32_t color = 0;
    uint8_t entries = 0;
    Bytes list;
  } multi_opaque_rect;
  struct {
    uint16_t cache_id = 0, cache_index = 0;
    Rect4 r;
    uint8_t rop = 0;
    int32_t sx = 0, sy = 0;
  } mem_blt;
  struct {
    uint16_t cache_id = 0, cache_index = 0;
    Rect4 r;
    uint8_t rop = 0;
    int32_t sx = 0, sy = 0;
    uint32_t back = 0, fore = 0;
    BrushFields brush;
  } mem3_blt;
  struct {
    uint16_t back_mode = 0;
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t back = 0, pen_color = 0;
    uint8_t rop2 = 0, pen_style = 0, pen_width = 0;
  } line_to;
  struct {
    uint32_t position = 0;
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    uint8_t operation = 0;
  } save_bitmap;
  struct {
    int32_t x = 0, y = 0;
    uint8_t rop2 = 0, entries = 0;
    uint16_t brush_cache_entry = 0;
    uint32_t pen_color = 0;
    Bytes list;
  } polyline;
  struct {
    int32_t x = 0, y = 0;
    uint8_t rop2 = 0, fill_mode = 0, entries = 0;
    uint32_t color = 0;
    Bytes list;
  } polygon_sc;
  struct {
    int32_t x = 0, y = 0;
    uint8_t rop2 = 0, fill_mode = 0, entries = 0;
    uint32_t back = 0, fore = 0;
    BrushFields brush;
    Bytes list;
  } polygon_cb;
  struct {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    uint8_t rop2 = 0, fill_mode = 0;
    uint32_t color = 0;
  } ellipse_sc;
  struct {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    uint8_t rop2 = 0, fill_mode = 0;
    uint32_t back = 0, fore = 0;
    BrushFields brush;
  } ellipse_cb;
  struct {
    uint8_t cache_id = 0, accel = 0, char_inc = 0, op_redundant = 0;
    uint32_t back = 0, fore = 0;
    int32_t bk[4] = {}, op[4] = {};
    BrushFields brush;
    int32_t x = 0, y = 0;
    Bytes data;
  } glyph_index;
  struct Fast {
    uint8_t cache_id = 0;
    uint16_t drawing = 0;
    uint32_t back = 0, fore = 0;
    int32_t bk[4] = {}, op[4] = {};
    int32_t x = 0, y = 0;
    Bytes data;
  };
  Fast fast_index, fast_glyph;
  struct {
    int32_t src[4] = {};   // srcLeft, srcTop, srcRight, srcBottom
    uint16_t bitmap_id = 0;
  } draw_nine_grid;
  struct {
    int32_t src[4] = {};
    uint16_t bitmap_id = 0;
    uint8_t entries = 0;
    Bytes list;
  } multi_draw_nine_grid;
};

// The fields of one primary order: present or not by the field flags, coordinates absolute or as deltas.
class DrawingOrders::Fields {
 public:
  Fields(ByteReader& r, uint32_t flags, bool delta) : r_(r), flags_(flags), delta_(delta) {}
  // Field n (counted from 1, as the specification lists them) is present.
  bool has(uint32_t n) const { return ((flags_ >> (n - 1)) & 1u) != 0; }
  void coord(uint32_t n, int32_t& v) {
    if (has(n)) v = delta_ ? v + static_cast<int8_t>(r_.u8()) : static_cast<int16_t>(r_.le16());
  }
  void i16(uint32_t n, int32_t& v) {
    if (has(n)) v = static_cast<int16_t>(r_.le16());
  }
  void u8(uint32_t n, uint8_t& v) {
    if (has(n)) v = r_.u8();
  }
  void u16(uint32_t n, uint16_t& v) {
    if (has(n)) v = r_.le16();
  }
  void u32(uint32_t n, uint32_t& v) {
    if (has(n)) v = r_.le32();
  }
  // A generic colour: three bytes, the first the lowest.
  void color(uint32_t n, uint32_t& v) {
    if (!has(n)) return;
    const uint32_t lo = r_.le16();
    v = lo | (uint32_t{r_.u8()} << 16);
  }
  // One byte of a colour (OpaqueRect's RedOrPaletteIndex, Green and Blue fields).
  void color_byte(uint32_t n, uint32_t& v, uint32_t shift) {
    if (has(n)) v = (v & ~(0xFFu << shift)) | (uint32_t{r_.u8()} << shift);
  }
  // BrushOrgX, BrushOrgY, BrushStyle, BrushHatch and BrushExtra from field n on.
  void brush(uint32_t n, BrushFields& b) {
    if (has(n)) b.origin_x = static_cast<int8_t>(r_.u8());
    if (has(n + 1)) b.origin_y = static_cast<int8_t>(r_.u8());
    u8(n + 2, b.style);
    u8(n + 3, b.hatch);
    if (has(n + 4))
      for (uint8_t& e : b.extra) e = r_.u8();
  }
  // A variable-length field: its length in `length_bytes` (1 or 2) bytes, then the data. False if it is longer than this end keeps.
  [[nodiscard]] bool bytes(uint32_t n, uint32_t length_bytes, uint32_t max, Bytes& b) {
    if (!has(n)) return true;
    const uint32_t size = length_bytes == 1 ? r_.u8() : r_.le16();
    if (size > max) [[unlikely]] return false;
    const ConstByteView data = r_.take(size);
    if (!r_.ok()) [[unlikely]] return true;   // (the caller sees the reader failed)
    for (uint32_t i = 0; i < size; ++i) b.data[i] = data[i];
    b.size = size;
    return true;
  }

 private:
  ByteReader& r_;
  uint32_t flags_;
  bool delta_;
};

// What one update draws on.
struct DrawingOrders::Context {
  gdi::Target screen;
  gdi::Rect* damage = nullptr;
  gdi::Rect clip;          // the current order's bounds (or no limit)
  gdi::Rect offscreen;     // what drawing on an offscreen bitmap reports (unused)
};

// --- the capability sets ----------------------------------------------------------------------------------------------------------

bool DrawingOrders::write_order_capability(ByteBuffer* b) {
  // TS_ORDER_CAPABILITYSET (MS-RDPBCGR 2.2.7.1.3). orderSupport: the TS_NEG_*_INDEX entries of the orders drawn here. 0x0A (OpaqueRect),
  // 0x0D and 0x0E (MemBlt and Mem3Blt with the revision 2 bitmap caches) are set as mstsc and FreeRDP set them.
  uint8_t support[32] = {};
  // TS_NEG_DRAWNINEGRID_INDEX 0x07 and TS_NEG_MULTI_DRAWNINEGRID_INDEX 0x09 with the DrawNineGrid Cache capability set.
  static constexpr uint8_t kSupported[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x10,
                                           0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x18, 0x19, 0x1A, 0x1B};
  for (uint8_t index : kSupported) support[index] = 1;
  // orderFlags: NEGOTIATEORDERSUPPORT | ZEROBOUNDSDELTASSUPPORT | COLORINDEXSUPPORT | ORDERFLAGS_EXTRA_FLAGS (orderSupportExFlags is valid).
  // orderSupportExFlags: ORDERFLAGS_EX_CACHE_BITMAP_REV3_SUPPORT | ORDERFLAGS_EX_ALTSEC_FRAME_MARKER_SUPPORT.
  return b->put_zeros(16) && b->put32(0) && b->put16(1) /* desktopSaveXGranularity */ && b->put16(20) /* desktopSaveYGranularity */ && b->put16(0) &&
         b->put16(1) /* maximumOrderLevel */ && b->put16(0) /* numberFonts */ && b->put16(0x0002 | 0x0008 | 0x0020 | 0x0080) &&
         b->append(ConstByteView(support, sizeof support)) && b->put16(0) /* textFlags */ && b->put16(0x0002 | 0x0004) && b->put32(0) &&
         b->put32(kDesktopSaveSize) && b->put16(0) && b->put16(0) && b->put16(0) /* textANSICodePage */ && b->put16(0);
}

bool DrawingOrders::write_bitmap_cache(ByteBuffer* b, uint32_t bpp) {
  // TS_BITMAPCACHE_CAPABILITYSET: six pads, then each cache's entries and largest cell in bytes.
  const uint32_t bytes = bpp == 15 ? 2 : (bpp + 7) / 8;
  bool ok = b->put_zeros(24);
  for (uint32_t i = 0; i < kBitmapCaches; ++i) ok = ok && b->put16(kBitmapCacheEntries[i]) && b->put16(kBitmapCellPixels[i] * bytes);
  return ok;
}

bool DrawingOrders::write_bitmap_cache_rev2(ByteBuffer* b, bool persistent) {
  // TS_BITMAPCACHE_CAPABILITYSET_REV2 (MS-RDPBCGR 2.2.7.1.4.2): CacheFlags (PERSISTENT_KEYS_EXPECTED_FLAG 0x0001 with a persistent store; no
  // waiting list), Pad2, NumCellCaches, the TS_BITMAPCACHE_CELL_CACHE_INFOs (NumEntries, bit 31 k: persistent), Pad3.
  bool ok = b->put16(persistent ? 0x0001 : 0) && b->put8(0) && b->put8(kBitmapCaches);
  for (uint32_t i = 0; i < 5; ++i) ok = ok && b->put32(i < kBitmapCaches ? kBitmapCacheEntries[i] | (persistent ? 0x80000000u : 0) : 0);
  return ok && b->put_zeros(12);
}

bool DrawingOrders::write_draw_nine_grid_cache(ByteBuffer* b) {
  return b->put32(2) /* DRAW_NINEGRID_SUPPORTED_REV2 */ && b->put16(kNineGridKilobytes) && b->put16(kNineGridEntries);
}

bool DrawingOrders::write_glyph_cache(ByteBuffer* b) {
  // TS_GLYPHCACHE_CAPABILITYSET: ten caches, the fragment cache, GLYPH_SUPPORT_ENCODE.
  bool ok = true;
  for (uint32_t i = 0; i < kGlyphCaches; ++i) ok = ok && b->put16(kGlyphCacheEntries[i]) && b->put16(kGlyphCellBytes[i]);
  return ok && b->put16(kFragments) && b->put16(kFragmentBytes) && b->put16(kGlyphSupportEncode) && b->put16(0);
}

bool DrawingOrders::write_brush(ByteBuffer* b) { return b->put32(2); }   // BRUSH_COLOR_FULL

bool DrawingOrders::write_offscreen_cache(ByteBuffer* b) { return b->put32(1) && b->put16(kOffscreenKilobytes) && b->put16(kOffscreenEntries); }

bool DrawingOrders::prepare_persistent_keys() {
  for (uint32_t c = 0; c < kBitmapCaches; ++c) offered_[c].clear();
  if (!store_ || !rev2_ || !state_) return true;
  if (!store_->load()) [[unlikely]] return false;
  for (uint32_t c = 0; c < kBitmapCaches; ++c) {
    if (!store_->list(static_cast<uint8_t>(c), static_cast<uint8_t>(bpp_), &offered_[c])) [[unlikely]] return false;
    if (offered_[c].count() > kBitmapCacheEntries[c] && !offered_[c].resize(kBitmapCacheEntries[c])) [[unlikely]] return false;
    // (the entries the keys name are read from disk when first drawn: whatever an earlier connection left in them is not theirs)
    for (uint64_t i = 0; i < offered_[c].count(); ++i) bitmaps_[c].view()[i] = UniquePointer<Picture>();
  }
  return true;
}

uint32_t DrawingOrders::persistent_key_pdus() const {
  uint64_t total = 0;
  for (const List<uint32_t>& keys : offered_) total += keys.count();
  return total == 0 ? 1 : static_cast<uint32_t>((total + kKeysPerPdu - 1) / kKeysPerPdu);
}

bool DrawingOrders::write_persistent_key_list(uint32_t pdu, ByteBuffer* b) const {
  // numEntriesCache0-4 (this PDU's), totalEntriesCache0-4 (all PDUs'), bBitMask (PERSIST_PDU_FIRST 0x01, PERSIST_PDU_LAST 0x02), Pad2, Pad3,
  // then the TS_BITMAPCACHE_PERSISTENT_LIST_ENTRYs (Key1: the low 32 bits, Key2: the high ones), cache 0's first.
  const uint32_t pdus = persistent_key_pdus();
  const uint64_t first = uint64_t{pdu} * kKeysPerPdu, end = first + kKeysPerPdu;
  uint32_t here[5] = {}, total[5] = {};
  uint64_t at = 0;
  for (uint32_t c = 0; c < kBitmapCaches; ++c) {
    const uint64_t n = offered_[c].count();
    total[c] = static_cast<uint32_t>(n);
    const uint64_t lo = first > at ? first : at, hi = end < at + n ? end : at + n;
    here[c] = hi > lo ? static_cast<uint32_t>(hi - lo) : 0;
    at += n;
  }
  bool ok = pdu < pdus;
  for (uint32_t v : here) ok = ok && b->put16(v);
  for (uint32_t v : total) ok = ok && b->put16(v);
  ok = ok && b->put8(static_cast<uint8_t>((pdu == 0 ? 0x01 : 0) | (pdu + 1 == pdus ? 0x02 : 0))) && b->put8(0) && b->put16(0);
  at = 0;
  for (uint32_t c = 0; c < kBitmapCaches && ok; ++c) {
    for (uint32_t index : offered_[c]) {
      if (at >= first && at < end) {
        const uint64_t key = store_->entry(index).key;
        ok = ok && b->put32(static_cast<uint32_t>(key)) && b->put32(static_cast<uint32_t>(key >> 32));
      }
      ++at;
    }
  }
  return ok;
}

bool DrawingOrders::persistent_items(List<PersistentBitmapStore::Item>* items) const {
  for (uint32_t c = 0; c < kBitmapCaches; ++c) {
    for (uint32_t i = 0; i < kBitmapCacheEntries[c] && i < bitmaps_[c].count(); ++i) {
      const Picture* p = bitmaps_[c][i].get();
      if (!p || !p->persistent || p->width == 0 || p->height == 0) continue;
      PersistentBitmapStore::Item item;
      item.key = p->key, item.stamp = p->stamp, item.pixels = p->pixels.view(), item.width = p->width, item.height = p->height;
      item.space = static_cast<uint8_t>(c), item.bpp = static_cast<uint8_t>(bpp_);
      if (!items->push_back(item)) [[unlikely]] return false;
    }
  }
  return true;
}

// A picture of an earlier session the server named by its key (entry `index` of the cache), read from the store into the cache.
const DrawingOrders::Picture* DrawingOrders::load_persistent(uint32_t cache, uint32_t index) {
  if (!store_ || cache >= kBitmapCaches || index >= offered_[cache].count()) return nullptr;
  const uint32_t entry = offered_[cache][index];
  const PersistentBitmapStore::Entry& e = store_->entry(entry);
  if (uint64_t{e.width} * e.height > kBitmapCellPixels[cache]) [[unlikely]] return nullptr;
  UniquePointer<Picture> picture = UniquePointer<Picture>::make(allocator_, allocator_);
  if (!picture || !picture->pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return nullptr;
  if (!store_->read(entry, picture->pixels.view())) [[unlikely]] return nullptr;
  picture->width = e.width, picture->height = e.height, picture->indexed = bpp_ == 8;
  picture->persistent = true, picture->key = e.key, picture->stamp = store_->next_stamp();
  UniquePointer<Picture>* slot = bitmaps_[cache].get(index);
  *slot = static_cast<UniquePointer<Picture>&&>(picture);
  return slot->get();
}

// --- set-up -------------------------------------------------------------------------------------------------------------------------

DrawingOrders::DrawingOrders(allocators::IAllocator& allocator)
    : allocator_(allocator), gdi_(allocator), rfx_(allocator), bitmaps_{List<UniquePointer<Picture>>(allocator), List<UniquePointer<Picture>>(allocator),
                                                                         List<UniquePointer<Picture>>(allocator)},
      offscreen_(allocator), fragments_(allocator), mono_brushes_(allocator), color_brushes_(allocator), color_tables_(allocator), save_(allocator),
      scratch_(allocator), scratch_bytes_(allocator), points_(allocator),
      offered_{List<uint32_t>(allocator), List<uint32_t>(allocator), List<uint32_t>(allocator)}, nine_grids_(allocator), stream_(allocator) {
  for (uint32_t i = 0; i < 256; ++i) identity_[i] = i;
}

bool DrawingOrders::reset(uint32_t bpp, bool rev2, uint8_t glyph_support) {
  // The order state starts over with every activation; the caches only when what they hold would mean something else (a new colour depth
  // or cache revision), as the server keeps its view of them across a reactivation.
  const bool keep = state_ && bpp == bpp_ && rev2 == rev2_ && glyph_support == glyph_support_;
  state_ = UniquePointer<State>::make(allocator_);
  if (!state_) [[unlikely]] return false;
  if (!gdiplus_) gdiplus_ = UniquePointer<GdiPlusOrders>::make(allocator_, allocator_);
  if (!gdiplus_) [[unlikely]] return false;
  if (!keep) gdiplus_->reset();
  surface_ = -1;
  rfx_.reset();
  bpp_ = bpp;
  rev2_ = rev2;
  glyph_support_ = glyph_support;
  stream_.clear();
  streaming_ = stream_complete_ = false;
  if (keep) return true;
  for (List<uint32_t>& keys : offered_) keys.clear();
  nine_grids_.clear();
  nine_grid_pixels_ = 0;
  if (!nine_grids_.resize(kNineGridEntries)) [[unlikely]] return false;
  for (uint32_t i = 0; i < kBitmapCaches; ++i) {
    bitmaps_[i].clear();
    if (!bitmaps_[i].resize(uint64_t{kBitmapCacheEntries[i]} + 1)) [[unlikely]] return false;
  }
  offscreen_.clear();
  offscreen_pixels_ = 0;
  if (!offscreen_.resize(kOffscreenEntries)) [[unlikely]] return false;
  for (uint32_t i = 0; i < kGlyphCaches; ++i) {
    if (!glyphs_[i]) glyphs_[i] = UniquePointer<GlyphCache>::make(allocator_, allocator_);
    if (!glyphs_[i]) [[unlikely]] return false;
    glyphs_[i]->glyphs.clear();
    glyphs_[i]->bits.clear();
    if (!glyphs_[i]->glyphs.resize(kGlyphCacheEntries[i]) || !glyphs_[i]->bits.resize(uint64_t{kGlyphCacheEntries[i]} * kGlyphCellBytes[i])) [[unlikely]]
      return false;
  }
  fragments_.clear();
  mono_brushes_.clear();
  color_brushes_.clear();
  color_tables_.clear();
  if (!fragments_.resize(uint64_t{kFragments} * kFragmentBytes) || !mono_brushes_.resize(kBrushEntries) || !color_brushes_.resize(kBrushEntries) ||
      !color_tables_.resize(uint64_t{kColorTableCacheSize} * 256)) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < kFragments; ++i) fragment_valid_[i] = false;
  for (bool& v : color_table_valid_) v = false;
  return true;
}

bool DrawingOrders::has_offscreen(uint32_t id) const { return id < offscreen_.count() && bool(offscreen_[id]); }
bool DrawingOrders::has_bitmap(uint32_t cache, uint32_t index) const {
  if (cache >= kBitmapCaches) return false;
  const uint64_t slot = index == kWaitingListIndex ? kBitmapCacheEntries[cache] : index;
  return slot < bitmaps_[cache].count() && bool(bitmaps_[cache][slot]);
}
bool DrawingOrders::has_nine_grid(uint32_t id) const { return id < nine_grids_.count() && bool(nine_grids_[id]); }
bool DrawingOrders::has_glyph(uint32_t cache, uint32_t index, uint16_t* unicode) const {
  if (cache >= kGlyphCaches || !glyphs_[cache] || index >= glyphs_[cache]->glyphs.count() || !glyphs_[cache]->glyphs[index].valid) return false;
  if (unicode) *unicode = glyphs_[cache]->glyphs[index].unicode;
  return true;
}

UniquePointer<DrawingOrders::Picture>* DrawingOrders::bitmap_slot(uint32_t cache, uint32_t index) {
  if (cache >= kBitmapCaches) [[unlikely]] return nullptr;
  if (index == kWaitingListIndex && rev2_) return bitmaps_[cache].get(kBitmapCacheEntries[cache]);
  if (index >= kBitmapCacheEntries[cache]) [[unlikely]] return nullptr;
  return bitmaps_[cache].get(index);
}

// --- the update ---------------------------------------------------------------------------------------------------------------------

Status DrawingOrders::handle(ConstByteView orders, uint32_t count, RemoteFramebuffer& framebuffer, const uint32_t* palette) {
  kernel::ScopedMutex lock(framebuffer.mutex());
  const graphics::Surface surface = framebuffer.surface();
  gdi::Target screen;
  if (surface.pitch == surface.width) screen = gdi::Target{surface.pixels, surface.width, surface.height};
  gdi::Rect damage;
  const Status status = handle(orders, count, screen, palette, &damage);
  if (!damage.empty())
    framebuffer.damage(damage.left, damage.top, static_cast<uint32_t>(damage.right - damage.left), static_cast<uint32_t>(damage.bottom - damage.top));
  return status;
}

Status DrawingOrders::handle(ConstByteView orders, uint32_t count, gdi::Target screen, const uint32_t* palette, gdi::Rect* damage) {
  if (!state_ || !palette) [[unlikely]] return fail(Status::Corrupt, "drawing orders before the capability exchange");
  palette_ = palette;
  Context c;
  c.screen = screen;
  c.damage = damage;
  ByteReader r(orders);
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t control = r.u8();
    if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "fewer drawing orders than the update said");
    Status s;
    if (!(control & kStandard)) {
      if ((control & 0x03) != kSecondary) [[unlikely]] return fail(Status::Corrupt, "a drawing order of no class");
      s = alternate(r, static_cast<uint8_t>(control >> 2), c);
    } else if (control & kSecondary) {
      s = secondary(r, c);
    } else {
      s = primary(r, control, c);
    }
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

bool DrawingOrders::target(Context& c, gdi::Target* out, gdi::Rect** drawn) {
  if (surface_ < 0) {
    *out = c.screen;
    *drawn = c.damage;
    return true;
  }
  UniquePointer<Picture>* slot = offscreen_.get(static_cast<uint64_t>(surface_));
  if (!slot || !*slot) [[unlikely]] return false;
  Picture& p = **slot;
  *out = gdi::Target{p.pixels.view(), p.width, p.height};
  *drawn = &c.offscreen;
  return true;
}

uint32_t DrawingOrders::color(uint32_t v) const {
  auto x5 = [](uint32_t c) { return (c << 3) | (c >> 2); };
  auto x6 = [](uint32_t c) { return (c << 2) | (c >> 4); };
  switch (bpp_) {
    case 8: return palette_[v & 0xFF] | gdi::kOpaque;
    case 15: return gdi::kOpaque | x5((v >> 10) & 31) << 16 | x5((v >> 5) & 31) << 8 | x5(v & 31);
    case 16: return gdi::kOpaque | x5((v >> 11) & 31) << 16 | x6((v >> 5) & 63) << 8 | x5(v & 31);
    default: return gdi::kOpaque | (v & 0xFF) << 16 | (v & 0xFF00) | ((v >> 16) & 0xFF);   // (red, green, blue bytes)
  }
}

Status DrawingOrders::make_brush(const BrushFields& f, uint32_t back_wire, uint32_t fore_wire, gdi::Brush* out, bool* null) const {
  *null = false;
  const uint32_t back = color(back_wire), fore = color(fore_wire);
  out->origin_x = f.origin_x;
  out->origin_y = f.origin_y;
  // Two colours from a 1-bit pattern (top row first): `set_is_back` says which colour the set bits take.
  auto two_colors = [&](const uint8_t (&rows)[8], bool set_is_back) {
    for (uint32_t y = 0; y < 8; ++y) {
      out->background[y] = set_is_back ? rows[y] : static_cast<uint8_t>(~rows[y]);
      for (uint32_t x = 0; x < 8; ++x) {
        const bool set = (rows[y] >> (7 - x)) & 1;
        out->pixels[y * 8 + x] = set == set_is_back ? back : fore;
      }
    }
  };
  if (f.style & kCachedBrush) {
    const uint32_t id = f.style & 0x07;
    if (id == 1) {
      const MonoBrush* m = mono_brushes_.get(f.hatch);
      if (!m || !m->valid) [[unlikely]] return Status::Corrupt;
      two_colors(m->rows, true);
      return Status::Ok;
    }
    const ColorBrush* cb = color_brushes_.get(f.hatch);
    if (bpp_of_id(id, bpp_) == 0 || !cb || !cb->valid) [[unlikely]] return Status::Corrupt;
    for (uint32_t i = 0; i < 64; ++i) out->pixels[i] = cb->indexed ? (palette_[cb->pixels[i] & 0xFF] | gdi::kOpaque) : cb->pixels[i];
    for (uint8_t& b : out->background) b = 0;
    return Status::Ok;
  }
  switch (f.style) {
    case kBsSolid: *out = gdi::Brush::solid(fore); return Status::Ok;
    case kBsNull: *null = true; return Status::Ok;
    case kBsHatched:
      if (f.hatch >= 6) [[unlikely]] return Status::Corrupt;
      two_colors(kHatches[f.hatch], false);
      return Status::Ok;
    case kBsPattern: {
      uint8_t rows[8];   // (sent bottom row first: BrushHatch, then BrushExtra)
      rows[7] = f.hatch;
      for (uint32_t k = 0; k < 7; ++k) rows[6 - k] = f.extra[k];
      two_colors(rows, true);
      return Status::Ok;
    }
    default: return Status::Corrupt;
  }
}

Status DrawingOrders::blit(Context& c, const gdi::Rect& rect, uint8_t rop, const gdi::Source* source, const gdi::Brush& brush) {
  gdi::Target t;
  gdi::Rect* drawn;
  if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
  if (!gdi_.blit(t, rect, c.clip, rop, source, brush, false, drawn)) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

// --- primary orders -------------------------------------------------------------------------------------------------------------

Status DrawingOrders::primary(ByteReader& r, uint8_t control, Context& c) {
  State& s = *state_;
  if (control & kTypeChange) s.type = r.u8();
  if (s.type >= 32 || kFieldBytes[s.type] == 0) [[unlikely]] return fail(Status::Corrupt, "a primary drawing order of a type that was not offered");
  uint32_t field_bytes = kFieldBytes[s.type];
  const uint32_t zero = ((control & kZeroFieldByteBit0) ? 1u : 0u) + ((control & kZeroFieldByteBit1) ? 2u : 0u);
  field_bytes = zero >= field_bytes ? 0 : field_bytes - zero;
  uint32_t flags = 0;
  for (uint32_t i = 0; i < field_bytes; ++i) flags |= uint32_t{r.u8()} << (8 * i);
  c.clip = gdi::Rect{INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX};
  if (control & kBounds) {
    if (!(control & kZeroBoundsDeltas)) {
      const uint8_t f = r.u8();
      for (uint32_t i = 0; i < 4; ++i) {
        if (f & (0x01 << i)) s.bounds[i] = static_cast<int16_t>(r.le16());
        else if (f & (0x10 << i)) s.bounds[i] += static_cast<int8_t>(r.u8());
      }
    }
    c.clip = inclusive(s.bounds[0], s.bounds[1], s.bounds[2], s.bounds[3]);
  }
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a primary drawing order cut short");
  Fields f(r, flags, (control & kDeltaCoordinates) != 0);
  const gdi::Brush black = gdi::Brush::solid(0);
  auto rect4 = [&](State::Rect4& q, uint32_t first) {
    f.coord(first, q.x);
    f.coord(first + 1, q.y);
    f.coord(first + 2, q.w);
    f.coord(first + 3, q.h);
  };
  auto short_order = [&]() { return fail(Status::Corrupt, "a primary drawing order cut short"); };
  gdi::Brush brush;
  bool null = false;
  switch (s.type) {
    case kDstBlt: {
      auto& o = s.dst_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      if (!r.ok()) [[unlikely]] return short_order();
      return blit(c, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), o.rop, nullptr, black);
    }
    case kPatBlt: {
      auto& o = s.pat_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      f.color(6, o.back);
      f.color(7, o.fore);
      f.brush(8, o.brush);
      if (!r.ok()) [[unlikely]] return short_order();
      if (make_brush(o.brush, o.back, o.fore, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "a PatBlt with a brush that is not valid");
      return null ? Status::Ok : blit(c, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), o.rop, nullptr, brush);
    }
    case kScrBlt: {
      auto& o = s.scr_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      f.coord(6, o.sx);
      f.coord(7, o.sy);
      if (!r.ok()) [[unlikely]] return short_order();
      gdi::Target t;
      gdi::Rect* drawn;
      if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      const gdi::Source src{t.pixels, t.width, t.height, o.sx, o.sy};
      return blit(c, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), o.rop, &src, black);
    }
    case kMultiDstBlt: {
      auto& o = s.multi_dst_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      f.u8(6, o.entries);
      if (!f.bytes(7, 2, kMaxDeltaBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      return multi(c, o.list, o.entries, o.rop, black, false, 0, 0, 0, 0);
    }
    case kMultiPatBlt: {
      auto& o = s.multi_pat_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      f.color(6, o.back);
      f.color(7, o.fore);
      f.brush(8, o.brush);
      f.u8(13, o.entries);
      if (!f.bytes(14, 2, kMaxDeltaBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      if (make_brush(o.brush, o.back, o.fore, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "a MultiPatBlt with a brush that is not valid");
      return null ? Status::Ok : multi(c, o.list, o.entries, o.rop, brush, false, 0, 0, 0, 0);
    }
    case kMultiScrBlt: {
      auto& o = s.multi_scr_blt;
      rect4(o.r, 1);
      f.u8(5, o.rop);
      f.coord(6, o.sx);
      f.coord(7, o.sy);
      f.u8(8, o.entries);
      if (!f.bytes(9, 2, kMaxDeltaBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      return multi(c, o.list, o.entries, o.rop, black, true, o.r.x, o.r.y, o.sx, o.sy);
    }
    case kOpaqueRect: {
      auto& o = s.opaque_rect;
      rect4(o.r, 1);
      f.color_byte(5, o.color, 0);
      f.color_byte(6, o.color, 8);
      f.color_byte(7, o.color, 16);
      if (!r.ok()) [[unlikely]] return short_order();
      return blit(c, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), 0xF0, nullptr, gdi::Brush::solid(color(o.color)));
    }
    case kMultiOpaqueRect: {
      auto& o = s.multi_opaque_rect;
      rect4(o.r, 1);
      f.color_byte(5, o.color, 0);
      f.color_byte(6, o.color, 8);
      f.color_byte(7, o.color, 16);
      f.u8(8, o.entries);
      if (!f.bytes(9, 2, kMaxDeltaBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      return multi(c, o.list, o.entries, 0xF0, gdi::Brush::solid(color(o.color)), false, 0, 0, 0, 0);
    }
    case kMemBlt: {
      auto& o = s.mem_blt;
      f.u16(1, o.cache_id);
      rect4(o.r, 2);
      f.u8(6, o.rop);
      f.coord(7, o.sx);
      f.coord(8, o.sy);
      f.u16(9, o.cache_index);
      if (!r.ok()) [[unlikely]] return short_order();
      return mem_blt(c, o.cache_id, o.cache_index, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), o.sx, o.sy, o.rop, black);
    }
    case kMem3Blt: {
      auto& o = s.mem3_blt;
      f.u16(1, o.cache_id);
      rect4(o.r, 2);
      f.u8(6, o.rop);
      f.coord(7, o.sx);
      f.coord(8, o.sy);
      f.color(9, o.back);
      f.color(10, o.fore);
      f.brush(11, o.brush);
      f.u16(16, o.cache_index);
      if (!r.ok()) [[unlikely]] return short_order();
      if (make_brush(o.brush, o.back, o.fore, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "a Mem3Blt with a brush that is not valid");
      if (null) return Status::Ok;
      return mem_blt(c, o.cache_id, o.cache_index, rect_of(o.r.x, o.r.y, o.r.w, o.r.h), o.sx, o.sy, o.rop, brush);
    }
    case kLineTo: {
      auto& o = s.line_to;
      f.u16(1, o.back_mode);
      f.coord(2, o.x0);
      f.coord(3, o.y0);
      f.coord(4, o.x1);
      f.coord(5, o.y1);
      f.color(6, o.back);
      f.u8(7, o.rop2);
      f.u8(8, o.pen_style);
      f.u8(9, o.pen_width);
      f.color(10, o.pen_color);
      if (!r.ok()) [[unlikely]] return short_order();
      // PS_SOLID 0 and PS_NULL 5 are the pens of the order; the pen is one pixel wide (PenWidth "MUST be 1").
      if ((o.pen_style != 0 && o.pen_style != 5) || o.pen_width > 1 || o.rop2 < 1 || o.rop2 > 16) [[unlikely]]
        return fail(Status::Corrupt, "a LineTo with a pen that is not valid");
      if (o.pen_style == 5) return Status::Ok;
      gdi::Target t;
      gdi::Rect* drawn;
      if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      gdi_.line(t, gdi::Point{o.x0, o.y0}, gdi::Point{o.x1, o.y1}, o.rop2, color(o.pen_color), c.clip, drawn);
      return Status::Ok;
    }
    case kSaveBitmap: {
      auto& o = s.save_bitmap;
      f.u32(1, o.position);
      f.coord(2, o.left);
      f.coord(3, o.top);
      f.coord(4, o.right);
      f.coord(5, o.bottom);
      f.u8(6, o.operation);
      if (!r.ok()) [[unlikely]] return short_order();
      return save_bitmap(c, o.position, inclusive(o.left, o.top, o.right, o.bottom), o.operation);
    }
    case kPolyline: {
      auto& o = s.polyline;
      f.coord(1, o.x);
      f.coord(2, o.y);
      f.u8(3, o.rop2);
      f.u16(4, o.brush_cache_entry);
      f.color(5, o.pen_color);
      f.u8(6, o.entries);
      if (!f.bytes(7, 1, kMaxVariableBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      if (o.rop2 < 1 || o.rop2 > 16) [[unlikely]] return fail(Status::Corrupt, "a Polyline with a raster operation that is not valid");
      const Status st = poly(o.x, o.y, o.list, o.entries);
      if (st != Status::Ok) [[unlikely]] return st;
      gdi::Target t;
      gdi::Rect* drawn;
      if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      const uint32_t pen = color(o.pen_color);
      for (uint64_t i = 1; i < points_.count(); ++i) gdi_.line(t, points_[i - 1], points_[i], o.rop2, pen, c.clip, drawn);
      return Status::Ok;
    }
    case kPolygonSc:
    case kPolygonCb: {
      bool transparent = false;
      int32_t x, y;
      uint8_t rop2, fill, entries;
      const Bytes* list;
      if (s.type == kPolygonSc) {
        auto& o = s.polygon_sc;
        f.coord(1, o.x);
        f.coord(2, o.y);
        f.u8(3, o.rop2);
        f.u8(4, o.fill_mode);
        f.color(5, o.color);
        f.u8(6, o.entries);
        if (!f.bytes(7, 1, kMaxVariableBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
        if (!r.ok()) [[unlikely]] return short_order();
        brush = gdi::Brush::solid(color(o.color));
        x = o.x, y = o.y, rop2 = o.rop2, fill = o.fill_mode, entries = o.entries, list = &o.list;
      } else {
        auto& o = s.polygon_cb;
        f.coord(1, o.x);
        f.coord(2, o.y);
        f.u8(3, o.rop2);
        f.u8(4, o.fill_mode);
        f.color(5, o.back);
        f.color(6, o.fore);
        f.brush(7, o.brush);
        f.u8(12, o.entries);
        if (!f.bytes(13, 1, kMaxVariableBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
        if (!r.ok()) [[unlikely]] return short_order();
        if (make_brush(o.brush, o.back, o.fore, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "a PolygonCB with a brush that is not valid");
        transparent = (o.rop2 & 0x80) != 0;   // (bit 7: the background mode is TRANSPARENT)
        x = o.x, y = o.y, rop2 = static_cast<uint8_t>(o.rop2 & 0x1F), fill = o.fill_mode, entries = o.entries, list = &o.list;
      }
      if (rop2 < 1 || rop2 > 16 || (fill != 1 && fill != 2)) [[unlikely]] return fail(Status::Corrupt, "a polygon with a raster operation or fill mode that is not valid");
      const Status st = poly(x, y, *list, entries);
      if (st != Status::Ok) [[unlikely]] return st;
      if (null) return Status::Ok;
      gdi::Target t;
      gdi::Rect* drawn;
      if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      if (!gdi_.polygon(t, points_.view(), fill == 2, rop2, brush, transparent, c.clip, drawn)) [[unlikely]] return Status::OutOfMemory;
      return Status::Ok;
    }
    case kEllipseSc:
    case kEllipseCb: {
      gdi::Rect box;
      uint8_t rop2, fill;
      if (s.type == kEllipseSc) {
        auto& o = s.ellipse_sc;
        f.coord(1, o.left);
        f.coord(2, o.top);
        f.coord(3, o.right);
        f.coord(4, o.bottom);
        f.u8(5, o.rop2);
        f.u8(6, o.fill_mode);
        f.color(7, o.color);
        if (!r.ok()) [[unlikely]] return short_order();
        brush = gdi::Brush::solid(color(o.color));
        box = gdi::Rect{o.left, o.top, o.right, o.bottom}, rop2 = o.rop2, fill = o.fill_mode;
      } else {
        auto& o = s.ellipse_cb;
        f.coord(1, o.left);
        f.coord(2, o.top);
        f.coord(3, o.right);
        f.coord(4, o.bottom);
        f.u8(5, o.rop2);
        f.u8(6, o.fill_mode);
        f.color(7, o.back);
        f.color(8, o.fore);
        f.brush(9, o.brush);
        if (!r.ok()) [[unlikely]] return short_order();
        if (make_brush(o.brush, o.back, o.fore, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "an EllipseCB with a brush that is not valid");
        box = gdi::Rect{o.left, o.top, o.right, o.bottom}, rop2 = o.rop2, fill = o.fill_mode;
      }
      // FillMode 0 draws the outline, ALTERNATE 1 and WINDING 2 fill it (one convex shape: both the same).
      if (rop2 < 1 || rop2 > 16 || fill > 2) [[unlikely]] return fail(Status::Corrupt, "an ellipse with a raster operation or fill mode that is not valid");
      if (null) return Status::Ok;
      gdi::Target t;
      gdi::Rect* drawn;
      if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      gdi_.ellipse(t, box, fill != 0, rop2, brush, false, c.clip, drawn);
      return Status::Ok;
    }
    case kGlyphIndex: {
      auto& o = s.glyph_index;
      f.u8(1, o.cache_id);
      f.u8(2, o.accel);
      f.u8(3, o.char_inc);
      f.u8(4, o.op_redundant);
      f.color(5, o.back);
      f.color(6, o.fore);
      for (uint32_t i = 0; i < 4; ++i) f.i16(7 + i, o.bk[i]);
      for (uint32_t i = 0; i < 4; ++i) f.i16(11 + i, o.op[i]);
      f.brush(15, o.brush);
      f.i16(20, o.x);
      f.i16(21, o.y);
      if (!f.bytes(22, 1, kMaxVariableBytes, o.data)) [[unlikely]] return fail(Status::Corrupt, "glyph data that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      // The text takes the brush with BackColor as its colour (a solid brush is BackColor); the opaque rectangle is ForeColor.
      if (make_brush(o.brush, o.fore, o.back, &brush, &null) != Status::Ok) [[unlikely]] return fail(Status::Corrupt, "a GlyphIndex with a brush that is not valid");
      const gdi::Rect bk = o.bk[2] > o.bk[0] ? inclusive(o.bk[0], o.bk[1], o.bk[2], o.bk[3]) : gdi::Rect{};
      gdi::Rect op = o.op[2] > o.op[0] ? inclusive(o.op[0], o.op[1], o.op[2], o.op[3]) : gdi::Rect{};
      if (op.empty() && o.op_redundant) op = bk;
      return text(c, o.cache_id, o.accel, o.char_inc, brush, null, color(o.fore), bk, op, o.x, o.y, o.data.view());
    }
    case kFastIndex:
    case kFastGlyph: {
      auto& o = s.type == kFastIndex ? s.fast_index : s.fast_glyph;
      f.u8(1, o.cache_id);
      f.u16(2, o.drawing);
      f.color(3, o.back);
      f.color(4, o.fore);
      for (uint32_t i = 0; i < 4; ++i) f.coord(5 + i, o.bk[i]);
      for (uint32_t i = 0; i < 4; ++i) f.coord(9 + i, o.op[i]);
      f.coord(13, o.x);
      f.coord(14, o.y);
      if (!f.bytes(15, 1, kMaxVariableBytes, o.data)) [[unlikely]] return fail(Status::Corrupt, "glyph data that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      // The opaque rectangle: OpBottom -32768 says which of its sides are the background rectangle's (OpTop's bits 0-3: bottom, right, top,
      // left); a left or right of 0 is the background's. Both rectangles are right and bottom exclusive here.
      int32_t op[4] = {o.op[0], o.op[1], o.op[2], o.op[3]};
      if (op[3] == kNoOpaque) {
        const uint32_t which = static_cast<uint32_t>(op[1]) & 0x0F;
        if (which & 0x01) op[3] = o.bk[3];
        if (which & 0x02) op[2] = o.bk[2];
        if (which & 0x04) op[1] = o.bk[1];
        if (which & 0x08) op[0] = o.bk[0];
      }
      if (op[0] == 0) op[0] = o.bk[0];
      if (op[2] == 0) op[2] = o.bk[2];
      const int32_t x = o.x == kNoOpaque ? o.bk[0] : o.x, y = o.y == kNoOpaque ? o.bk[1] : o.y;
      const gdi::Rect bk{o.bk[0], o.bk[1], o.bk[2], o.bk[3]}, opaque{op[0], op[1], op[2], op[3]};
      brush = gdi::Brush::solid(color(o.back));
      const uint8_t accel = static_cast<uint8_t>(o.drawing & 0xFF), char_inc = static_cast<uint8_t>(o.drawing >> 8);
      if (s.type == kFastIndex) return text(c, o.cache_id, accel, char_inc, brush, false, color(o.fore), bk, opaque, x, y, o.data.view());
      return fast_glyph(c, o.cache_id, brush, color(o.fore), bk, opaque, x, y, o.data.view());
    }
    case kDrawNineGrid: {
      auto& o = s.draw_nine_grid;
      for (uint32_t i = 0; i < 4; ++i) f.coord(1 + i, o.src[i]);
      f.u16(5, o.bitmap_id);
      if (!r.ok()) [[unlikely]] return short_order();
      return draw_nine_grid(c, o.bitmap_id, o.src[0], o.src[1], o.src[2], o.src[3], gdi::Rect{INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX});
    }
    case kMultiDrawNineGrid: {
      auto& o = s.multi_draw_nine_grid;
      for (uint32_t i = 0; i < 4; ++i) f.coord(1 + i, o.src[i]);
      f.u16(5, o.bitmap_id);
      f.u8(6, o.entries);
      if (!f.bytes(7, 2, kMaxDeltaBytes, o.list)) [[unlikely]] return fail(Status::Corrupt, "a delta list that is too long");
      if (!r.ok()) [[unlikely]] return short_order();
      gdi::Rect clips[kMaxDeltaRects];
      if (!delta_rects(o.list.view(), o.entries, clips)) [[unlikely]] return fail(Status::Corrupt, "a MultiDrawNineGrid with a delta list that is not valid");
      for (uint32_t i = 0; i < o.entries; ++i) {
        const Status st = draw_nine_grid(c, o.bitmap_id, o.src[0], o.src[1], o.src[2], o.src[3], clips[i]);
        if (st != Status::Ok) [[unlikely]] return st;
      }
      return Status::Ok;
    }
    default:
      return fail(Status::Corrupt, "a primary drawing order of a type that was not offered");
  }
}

// DrawNineGrid and MultiDrawNineGrid: the NineGrid bitmap's part from (srcLeft, srcTop) to (srcRight, srcBottom) (right and bottom
// exclusive, as GDI's RECTL) into the order's bounds (inclusive; the destination rectangle of DrvNineGrid), clipped to `clip`.
Status DrawingOrders::draw_nine_grid(Context& c, uint16_t id, int32_t src_left, int32_t src_top, int32_t src_right, int32_t src_bottom, const gdi::Rect& clip) {
  const NineGrid* grid = id < nine_grids_.count() ? nine_grids_[id].get() : nullptr;
  if (!grid) [[unlikely]] return fail(Status::Corrupt, "a DrawNineGrid of a NineGrid bitmap that is not cached");
  gdi::Target t;
  gdi::Rect* drawn;
  if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
  const State& s = *state_;
  const gdi::Rect dest = inclusive(s.bounds[0], s.bounds[1], s.bounds[2], s.bounds[3]);
  if (!gdi_.nine_grid(t, grid->pixels.view(), grid->width, grid->height, gdi::Rect{src_left, src_top, src_right, src_bottom}, dest, grid->info, clip, drawn))
      [[unlikely]]
    return Status::OutOfMemory;
  return Status::Ok;
}

Status DrawingOrders::multi(Context& c, const Bytes& list, uint32_t entries, uint8_t rop, const gdi::Brush& brush, bool screen_source, int32_t left, int32_t top,
                            int32_t sx, int32_t sy) {
  // DELTA_RECTS: a nibble of "zero" flags per rectangle (left, top, width, height: the field is left out), then the deltas. Left and top
  // are relative to the previous rectangle's, width and height are taken as they are (or repeat the previous one's).
  if (entries > kMaxDeltaRects) [[unlikely]] return fail(Status::Corrupt, "a multiple-rectangle order with too many rectangles");
  ByteReader r(list.view());
  const ConstByteView zero = r.take((entries + 1) / 2);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
  int32_t l = 0, t = 0, w = 0, h = 0;
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t flags = (i & 1) ? zero[i / 2] & 0x0F : zero[i / 2] >> 4;
    int32_t v = 0;
    if (!(flags & 0x8)) {
      if (!read_delta(r, &v)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
      l += v;
    }
    if (!(flags & 0x4)) {
      if (!read_delta(r, &v)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
      t += v;
    }
    if (!(flags & 0x2) && !read_delta(r, &w)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
    if (!(flags & 0x1) && !read_delta(r, &h)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
    Status s;
    if (screen_source) {
      gdi::Target tg;
      gdi::Rect* drawn;
      if (!target(c, &tg, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
      const gdi::Source src{tg.pixels, tg.width, tg.height, sx + (l - left), sy + (t - top)};
      s = blit(c, rect_of(l, t, w, h), rop, &src, brush);
    } else {
      s = blit(c, rect_of(l, t, w, h), rop, nullptr, brush);
    }
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

Status DrawingOrders::poly(int32_t x, int32_t y, const Bytes& list, uint32_t entries) {
  // DELTA_PTS: two "zero" bits per point (x, y), then each point's deltas from the one before.
  points_.clear();
  if (!points_.push_back(gdi::Point{x, y})) [[unlikely]] return Status::OutOfMemory;
  ByteReader r(list.view());
  const ConstByteView zero = r.take((entries + 3) / 4);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t bits = zero[i / 4] << (2 * (i % 4));
    int32_t dx = 0, dy = 0;
    if (!(bits & 0x80) && !read_delta(r, &dx)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
    if (!(bits & 0x40) && !read_delta(r, &dy)) [[unlikely]] return fail(Status::Corrupt, "a delta list cut short");
    x += dx;
    y += dy;
    if (!points_.push_back(gdi::Point{x, y})) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status DrawingOrders::mem_blt(Context& c, uint16_t cache_id, uint16_t cache_index, const gdi::Rect& rect, int32_t sx, int32_t sy, uint8_t rop,
                              const gdi::Brush& brush) {
  // cacheId: the bitmap cache in the low byte (0xFF: the offscreen bitmap cacheIndex), the colour table in the high byte.
  const uint32_t cache = cache_id & 0xFF, table = cache_id >> 8;
  const Picture* picture = nullptr;
  if (cache == 0xFF) {
    const UniquePointer<Picture>* slot = offscreen_.get(cache_index);
    if (slot) picture = slot->get();
  } else {
    UniquePointer<Picture>* slot = bitmap_slot(cache, cache_index);
    if (slot) picture = slot->get();
  }
  if (!picture && cache < kBitmapCaches) picture = load_persistent(cache, cache_index);   // (kept from an earlier session: read once)
  if (!picture) [[unlikely]] return fail(Status::Corrupt, "a MemBlt of a bitmap that is not cached");
  if (picture->persistent && store_) {
    UniquePointer<Picture>* slot = bitmap_slot(cache, cache_index);
    if (slot && *slot) (*slot)->stamp = store_->next_stamp();
  }
  ArrayView<const uint32_t> pixels = picture->pixels.view();
  if (picture->indexed) {
    const uint32_t* colors = table < kColorTableCacheSize && color_table_valid_[table] ? &color_tables_[uint64_t{table} * 256] : palette_;
    scratch_.clear();
    if (!scratch_.resize(pixels.size())) [[unlikely]] return Status::OutOfMemory;
    const ArrayView<uint32_t> out = scratch_.view();
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = colors[pixels[i] & 0xFF] | gdi::kOpaque;
    pixels = out;
  }
  const gdi::Source src{pixels, picture->width, picture->height, sx, sy};
  return blit(c, rect, rop, &src, brush);
}

Status DrawingOrders::save_bitmap(Context& c, uint32_t position, const gdi::Rect& rect, uint8_t operation) {
  if (rect.empty()) return Status::Ok;
  const uint64_t w = static_cast<uint64_t>(int64_t{rect.right} - rect.left), h = static_cast<uint64_t>(int64_t{rect.bottom} - rect.top);
  if (operation > 1) [[unlikely]] return fail(Status::Corrupt, "a SaveBitmap of an operation that is not valid");
  if (position > kDesktopSaveSize || w * h > kDesktopSaveSize - position) [[unlikely]] return fail(Status::Corrupt, "a SaveBitmap outside the desktop save area");
  if (save_.count() == 0 && !save_.resize(kDesktopSaveSize)) [[unlikely]] return Status::OutOfMemory;
  const ArrayView<uint32_t> area = save_.view().subview(position, w * h);
  const gdi::Brush black = gdi::Brush::solid(0);
  if (operation == 0) {   // SV_SAVEBITS: the screen's rectangle into the save area, row by row (what is off the screen stays as it was)
    gdi::Target into{area, static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    const gdi::Source src{c.screen.pixels, c.screen.width, c.screen.height, rect.left, rect.top};
    gdi::Rect unused;
    if (!gdi_.blit(into, gdi::Rect{0, 0, int32_t(w), int32_t(h)}, into.bounds(), 0xCC, c.screen.valid() ? &src : nullptr, black, false, &unused)) [[unlikely]]
      return Status::OutOfMemory;
    return Status::Ok;
  }
  // SV_RESTOREBITS: back onto the screen, within the order's bounds.
  const gdi::Source src{area, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 0, 0};
  if (!gdi_.blit(c.screen, rect, c.clip, 0xCC, &src, black, false, c.damage)) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

// --- text ---------------------------------------------------------------------------------------------------------------------------

Status DrawingOrders::text(Context& c, uint8_t cache_id, uint8_t accel, uint8_t char_inc, const gdi::Brush& brush, bool null_brush, uint32_t opaque,
                           const gdi::Rect& bk, const gdi::Rect& op, int32_t x, int32_t y, ConstByteView data) {
  if (cache_id >= kGlyphCaches) [[unlikely]] return fail(Status::Corrupt, "text from a glyph cache that does not exist");
  if (!op.empty()) {
    const Status s = blit(c, op, 0xF0, nullptr, gdi::Brush::solid(opaque));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  // The glyphs are clipped to the background rectangle (when there is one) and the order's bounds.
  const gdi::Rect clip = bk.empty() ? c.clip : gdi::intersect(c.clip, bk);
  return glyph_run(c, cache_id, accel, char_inc, data, true, brush, null_brush, clip, &x, &y);
}

Status DrawingOrders::glyph_run(Context& c, uint8_t cache_id, uint8_t accel, uint8_t char_inc, ConstByteView data, bool fragments, const gdi::Brush& brush,
                                bool null_brush, const gdi::Rect& clip, int32_t* x, int32_t* y) {
  // Each entry is a glyph's cache index and, when the text is not of a fixed pitch and does not advance by the glyphs' widths, its offset
  // from the glyph before (one byte, or 0x80 and two bytes); 0xFF adds the bytes before it (since the last fragment entry) to the fragment
  // cache, 0xFE draws a cached fragment.
  const bool deltas = char_inc == 0 && !(accel & kSoCharIncEqualBmBase);
  const bool vertical = (accel & kSoVertical) != 0;
  const int32_t sign = (accel & kSoReversed) ? -1 : 1;
  auto move = [&](int32_t by) {
    int32_t& v = vertical ? *y : *x;
    v += sign * by;
  };
  uint64_t i = 0, segment = 0;
  const uint64_t size = data.size();
  while (i < size) {
    const uint8_t entry = data[i];
    if (entry == kFragmentAdd || entry == kFragmentUse) {
      if (!fragments) [[unlikely]] return fail(Status::Corrupt, "a glyph fragment inside a fragment");
      if (entry == kFragmentAdd) {
        if (i + 2 >= size) [[unlikely]] return fail(Status::Corrupt, "a glyph fragment entry cut short");
        const uint8_t id = data[i + 1], length = data[i + 2];
        if (length > i - segment) [[unlikely]] return fail(Status::Corrupt, "a glyph fragment longer than the glyphs before it");
        (void)fragments_.view().subview(uint64_t{id} * kFragmentBytes, length).copy_from(data.subview(i - length, length));
        fragment_sizes_[id] = length;
        fragment_valid_[id] = true;
        i += 3;
        segment = i;
        continue;
      }
      if (i + 1 >= size) [[unlikely]] return fail(Status::Corrupt, "a glyph fragment entry cut short");
      const uint8_t id = data[i + 1];
      if (!fragment_valid_[id]) [[unlikely]] return fail(Status::Corrupt, "text with a glyph fragment that is not cached");
      i += 2;
      // (Copied: drawing it cannot change the cache, but the copy keeps the view independent of it.)
      uint8_t fragment[kFragmentBytes];
      const uint32_t length = fragment_sizes_[id];
      (void)ByteView(fragment, length).copy_from(fragments_.view().subview(uint64_t{id} * kFragmentBytes, length));
      if (deltas && i < size) {
        const uint8_t offset = data[i++];
        if (length >= 2 && fragment[1] == 0) move(offset);   // (the fragment's own first offset, when it has one, places it)
      }
      const Status s = glyph_run(c, cache_id, accel, char_inc, ConstByteView(fragment, length), false, brush, null_brush, clip, x, y);
      if (s != Status::Ok) [[unlikely]] return s;
      segment = i;
      continue;
    }
    ++i;
    if (deltas) {
      if (i >= size) [[unlikely]] return fail(Status::Corrupt, "a glyph without its offset");
      int32_t offset = data[i++];
      if (offset & 0x80) {
        if (i + 1 >= size) [[unlikely]] return fail(Status::Corrupt, "a glyph without its offset");
        offset = data[i] | (data[i + 1] << 8);
        i += 2;
      }
      move(offset);
    }
    uint32_t advance = 0;
    const Status s = draw_glyph(c, cache_id, entry, brush, null_brush, clip, *x, *y, &advance);
    if (s != Status::Ok) [[unlikely]] return s;
    if (accel & kSoCharIncEqualBmBase) move(static_cast<int32_t>(advance));
    else move(char_inc);
  }
  return Status::Ok;
}

Status DrawingOrders::draw_glyph(Context& c, uint8_t cache_id, uint8_t index, const gdi::Brush& brush, bool null_brush, const gdi::Rect& clip, int32_t x,
                                 int32_t y, uint32_t* advance) {
  const GlyphCache& cache = *glyphs_[cache_id];
  const Glyph* g = cache.glyphs.get(index);
  if (!g || !g->valid) [[unlikely]] return fail(Status::Corrupt, "text with a glyph that is not cached");
  *advance = g->cx;
  if (null_brush) return Status::Ok;
  gdi::Target t;
  gdi::Rect* drawn;
  if (!target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "drawing on an offscreen bitmap that is gone");
  const uint32_t cell = kGlyphCellBytes[cache_id];
  gdi_.glyph(t, x + g->x, y + g->y, g->cx, g->cy, cache.bits.view().subview(uint64_t{index} * cell, cell), brush, clip, drawn);
  return Status::Ok;
}

Status DrawingOrders::fast_glyph(Context& c, uint8_t cache_id, const gdi::Brush& brush, uint32_t opaque, const gdi::Rect& bk, const gdi::Rect& op, int32_t x,
                                 int32_t y, ConstByteView data) {
  // VariableBytes: the glyph's cache index, and, if more follows, the glyph itself (its offsets and size in the two-byte encodings, its bits,
  // and optionally its character) to cache before it is drawn.
  if (cache_id >= kGlyphCaches) [[unlikely]] return fail(Status::Corrupt, "a FastGlyph for a glyph cache that does not exist");
  ByteReader r(data);
  const uint8_t index = r.u8();
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a FastGlyph without its glyph");
  if (!r.at_end()) {
    const int32_t gx = two_byte_signed(r), gy = two_byte_signed(r);
    const uint32_t cx = two_byte_unsigned(r), cy = two_byte_unsigned(r);
    const uint64_t bytes = (uint64_t{(cx + 7) / 8} * cy + 3) & ~uint64_t{3};
    const ConstByteView bits = r.take(bytes);
    uint16_t unicode = 0;
    if (r.remaining() >= 2) unicode = r.le16();
    if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a FastGlyph cut short");
    const Status s = store_glyph(cache_id, index, gx, gy, cx, cy, bits, unicode);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (!op.empty()) {
    const Status s = blit(c, op, 0xF0, nullptr, gdi::Brush::solid(opaque));
    if (s != Status::Ok) [[unlikely]] return s;
  }
  const gdi::Rect clip = bk.empty() ? c.clip : gdi::intersect(c.clip, bk);
  uint32_t advance;
  return draw_glyph(c, cache_id, index, brush, false, clip, x, y, &advance);
}

// --- secondary orders -----------------------------------------------------------------------------------------------------------

Status DrawingOrders::secondary(ByteReader& r, Context&) {
  // orderLength is the order's length less 13 (the 6 bytes of the header and 7 more): the body after orderType is orderLength + 7 bytes.
  const int32_t length = static_cast<int16_t>(r.le16());
  const uint16_t extra = r.le16();
  const uint8_t type = r.u8();
  if (!r.ok() || length + 7 < 0) [[unlikely]] return fail(Status::Corrupt, "a secondary drawing order cut short");
  const ConstByteView body = r.take(static_cast<uint64_t>(length + 7));
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a secondary drawing order cut short");
  switch (type) {
    case kCacheBitmap: return cache_bitmap_v1(body, extra, false);
    case kCacheBitmapCompressed: return cache_bitmap_v1(body, extra, true);
    case kCacheBitmapRev2: return cache_bitmap_v2(body, extra, false);
    case kCacheBitmapCompressedRev2: return cache_bitmap_v2(body, extra, true);
    case kCacheBitmapRev3: return cache_bitmap_v3(body, extra);
    case kCacheColorTable: return cache_color_table(body);
    case kCacheGlyph: return cache_glyph(body, extra);
    case kCacheBrush: return cache_brush(body);
    default: return fail(Status::Corrupt, "a secondary drawing order of a type that was not offered");
  }
}

Status DrawingOrders::decode_bitmap(ConstByteView data, uint32_t width, uint32_t height, uint32_t bpp, bool compressed, Picture& out) {
  out.pixels.clear();
  out.width = width;
  out.height = height;
  out.indexed = bpp == 8;   // (decoded through the identity palette: the pixels are the indices, translated when drawn)
  if (!out.pixels.resize(uint64_t{width} * height)) [[unlikely]] return Status::OutOfMemory;
  if (width == 0 || height == 0) return Status::Ok;
  const uint32_t* palette = identity_;
  bool ok;
  if (!compressed) {
    // Rows bottom-up; padded to 4 bytes as in bitmap updates, or (a picture sent with its rows unpadded) repacked to that first.
    const uint32_t bytes = bpp == 15 ? 2 : bpp / 8;
    if (bytes == 0 || bpp > 32) [[unlikely]] return fail(Status::Corrupt, "a cached bitmap of a colour depth that is not valid");
    const uint64_t row = uint64_t{width} * bytes, padded = (row + 3) & ~uint64_t{3};
    if (data.size() < padded * height && data.size() >= row * height && row != padded) {
      scratch_bytes_.clear();
      if (!scratch_bytes_.resize(padded * height)) [[unlikely]] return Status::OutOfMemory;
      for (uint32_t y = 0; y < height; ++y) (void)scratch_bytes_.view().subview(y * padded, row).copy_from(data.subview(y * row, row));
      data = scratch_bytes_.view();
    }
    ok = decode_uncompressed(data, width, height, bpp, palette, out.pixels.view());
  } else if (bpp == 32) {
    ok = decode_planar(data, width, height, out.pixels.view(), allocator_);
  } else {
    ok = decode_interleaved(data, width, height, bpp, palette, out.pixels.view(), allocator_);
  }
  if (!ok) [[unlikely]] return fail(Status::Corrupt, "a cached bitmap that could not be decoded");
  return Status::Ok;
}

Status DrawingOrders::cache_bitmap_v1(ConstByteView body, uint16_t extra, bool compressed) {
  ByteReader r(body);
  const uint8_t cache = r.u8();
  r.u8();   // pad1Octet
  const uint8_t width = r.u8(), height = r.u8(), bpp = r.u8();
  const uint16_t length = r.le16(), index = r.le16();
  ConstByteView data = r.take(length);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap order cut short");
  if (compressed && !(extra & 0x0400)) {   // (no NO_BITMAP_COMPRESSION_HDR: the 8-byte TS_CD_HEADER comes first)
    if (data.size() < 8) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap order cut short");
    data = data.subview(8);
  }
  if (index == kWaitingListIndex) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap order for a slot that does not exist");
  UniquePointer<Picture>* slot = bitmap_slot(cache, index);
  if (!slot || uint32_t{width} * height > kBitmapCellPixels[cache]) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap order for a slot that does not exist");
  UniquePointer<Picture> picture = UniquePointer<Picture>::make(allocator_, allocator_);
  if (!picture) [[unlikely]] return Status::OutOfMemory;
  const Status s = decode_bitmap(data, width, height, bpp, compressed, *picture);
  if (s != Status::Ok) [[unlikely]] return s;
  *slot = static_cast<UniquePointer<Picture>&&>(picture);
  return Status::Ok;
}

Status DrawingOrders::cache_bitmap_v2(ConstByteView body, uint16_t extra, bool compressed) {
  // extraFlags: cacheId (bits 0-2), bitsPerPixelId (bits 3-6), flags (bits 7-15: CBR2_HEIGHT_SAME_AS_WIDTH 0x01, CBR2_PERSISTENT_KEY_PRESENT
  // 0x02, CBR2_NO_BITMAP_COMPRESSION_HDR 0x08, CBR2_DO_NOT_CACHE 0x10).
  const uint32_t cache = extra & 0x07, bpp = bpp_of_id((extra >> 3) & 0x0F, bpp_), flags = extra >> 7;
  ByteReader r(body);
  uint64_t key = 0;
  if (flags & 0x02) {   // key1 (the low 32 bits), key2: the picture is to be kept on disk
    const uint32_t key1 = r.le32(), key2 = r.le32();
    key = uint64_t{key2} << 32 | key1;
  }
  const uint32_t width = two_byte_unsigned(r);
  const uint32_t height = (flags & 0x01) ? width : two_byte_unsigned(r);
  const uint32_t length = four_byte_unsigned(r);
  uint32_t index = two_byte_unsigned(r);
  ConstByteView data = r.take(length);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap revision 2 order cut short");
  if (bpp == 0) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap revision 2 order of a colour depth that is not valid");
  if (compressed && !(flags & 0x08)) {
    if (data.size() < 8) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap revision 2 order cut short");
    data = data.subview(8);
  }
  if (flags & 0x10) index = kWaitingListIndex;   // CBR2_DO_NOT_CACHE: it goes to the waiting-list slot, for the MemBlt that follows
  UniquePointer<Picture>* slot = rev2_ ? bitmap_slot(cache, index) : nullptr;
  if (!slot || uint64_t{width} * height > kBitmapCellPixels[cache]) [[unlikely]]
    return fail(Status::Corrupt, "a Cache Bitmap revision 2 order for a slot that does not exist");
  UniquePointer<Picture> picture = UniquePointer<Picture>::make(allocator_, allocator_);
  if (!picture) [[unlikely]] return Status::OutOfMemory;
  const Status s = decode_bitmap(data, width, height, bpp, compressed, *picture);
  if (s != Status::Ok) [[unlikely]] return s;
  if ((flags & 0x02) && store_ && index != kWaitingListIndex) {
    picture->persistent = true;
    picture->key = key;
    picture->stamp = store_->next_stamp();
  }
  *slot = static_cast<UniquePointer<Picture>&&>(picture);
  return Status::Ok;
}

Status DrawingOrders::cache_bitmap_v3(ConstByteView body, uint16_t extra) {
  // extraFlags: cacheId (bits 0-1), bitsPerPixelId (bits 3-6), flags (bits 7-15: CBR3_IGNORABLE_FLAG 0x08, CBR3_DO_NOT_CACHE 0x10); then
  // cacheIndex, the persistent key, and a TS_BITMAP_DATA_EX.
  const uint32_t cache = extra & 0x03, bpp = bpp_of_id((extra >> 3) & 0x0F, bpp_), flags = extra >> 7;
  ByteReader r(body);
  uint32_t index = r.le16();
  r.le32();   // key1
  r.le32();   // key2
  const uint8_t data_bpp = r.u8();
  r.u8();
  r.u8();
  const uint8_t codec = r.u8();
  const uint16_t width = r.le16(), height = r.le16();
  const uint32_t length = r.le32();
  const ConstByteView data = r.take(length);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Bitmap revision 3 order cut short");
  if (bpp == 0 || (data_bpp != bpp && !(bpp == 15 && data_bpp == 16))) [[unlikely]]
    return fail(Status::Corrupt, "a Cache Bitmap revision 3 order of a colour depth that is not valid");
  if (flags & 0x10) index = kWaitingListIndex;
  UniquePointer<Picture>* slot = rev2_ ? bitmap_slot(cache, index) : nullptr;
  if (!slot || uint64_t{width} * height > kBitmapCellPixels[cache]) [[unlikely]]
    return fail(Status::Corrupt, "a Cache Bitmap revision 3 order for a slot that does not exist");
  UniquePointer<Picture> picture = UniquePointer<Picture>::make(allocator_, allocator_);
  if (!picture) [[unlikely]] return Status::OutOfMemory;
  Picture& p = *picture;
  if (codec == SurfaceCommands::kCodecNone) {
    // An uncompressed picture, bottom-up as the surface commands' are.
    const Status s = decode_bitmap(data, width, height, bpp, false, p);
    if (s != Status::Ok) [[unlikely]] return s;
  } else {
    p.width = width;
    p.height = height;
    if (!p.pixels.resize(uint64_t{width} * height)) [[unlikely]] return Status::OutOfMemory;
    if (codec == SurfaceCommands::kCodecNsc) {
      if (bpp != 24 && bpp != 32) [[unlikely]] return fail(Status::Corrupt, "an NSCodec bitmap of a colour depth that is not valid");
      if (!scratch_.resize(uint64_t{width} * height)) [[unlikely]] return Status::OutOfMemory;
      switch (nsc_decode(data, width, height, scratch_bytes_, scratch_.view().first(uint64_t{width} * height))) {
        case NscStatus::Ok: break;
        case NscStatus::OutOfMemory: return Status::OutOfMemory;
        default: return fail(Status::Corrupt, "an NSCodec bitmap that could not be decoded");
      }
      for (uint32_t y = 0; y < height; ++y)   // (bottom-up, as the surface commands' NSCodec pictures)
        (void)p.pixels.view().subview(uint64_t{y} * width, width).copy_from(scratch_.view().subview(uint64_t{height - 1u - y} * width, width));
    } else if (codec == SurfaceCommands::kCodecRfx) {
      p.pixels.view().fill(gdi::kOpaque);
      RfxDecoder::Target t{p.pixels.view(), width, height};
      RfxDecoder::Rect drawn;
      switch (rfx_.decode(data, t, 0, 0, RfxDecoder::Rect{0, 0, int32_t{width}, int32_t{height}}, &drawn)) {
        case RfxDecoder::Status::Ok: break;
        case RfxDecoder::Status::OutOfMemory: return Status::OutOfMemory;
        default: return fail(Status::Corrupt, "a RemoteFX bitmap that could not be decoded");
      }
    } else {
      return fail(Status::Corrupt, "a Cache Bitmap revision 3 order of a codec that was not offered");
    }
  }
  *slot = static_cast<UniquePointer<Picture>&&>(picture);
  return Status::Ok;
}

Status DrawingOrders::cache_color_table(ConstByteView body) {
  ByteReader r(body);
  const uint8_t index = r.u8();
  const uint16_t colors = r.le16();
  const ConstByteView table = r.take(uint64_t{colors} * 4);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Color Table order cut short");
  if (index >= kColorTableCacheSize || colors != 256) [[unlikely]] return fail(Status::Corrupt, "a Cache Color Table order that is not valid");
  const ArrayView<uint32_t> out = color_tables_.view().subview(uint64_t{index} * 256, 256);
  for (uint32_t i = 0; i < 256; ++i)   // TS_COLOR_QUAD: blue, green, red, pad
    out[i] = gdi::kOpaque | uint32_t{table[i * 4 + 2]} << 16 | uint32_t{table[i * 4 + 1]} << 8 | table[i * 4];
  color_table_valid_[index] = true;
  return Status::Ok;
}

Status DrawingOrders::store_glyph(uint32_t cache, uint32_t index, int32_t x, int32_t y, uint32_t cx, uint32_t cy, ConstByteView bits, uint16_t unicode) {
  const uint64_t bytes = uint64_t{(cx + 7) / 8} * cy;
  GlyphCache& g = *glyphs_[cache];
  Glyph* slot = g.glyphs.get(index);
  if (!slot || bytes > kGlyphCellBytes[cache] || bytes > bits.size()) [[unlikely]] return fail(Status::Corrupt, "a glyph that does not fit its cache");
  const ArrayView<uint8_t> cell = g.bits.view().subview(uint64_t{index} * kGlyphCellBytes[cache], kGlyphCellBytes[cache]);
  cell.fill(0);
  (void)cell.copy_from(bits.first(bytes));
  *slot = Glyph{x, y, cx, cy, unicode, true};
  return Status::Ok;
}

Status DrawingOrders::cache_glyph(ConstByteView body, uint16_t extra) {
  ByteReader r(body);
  uint32_t cache, count;
  bool unicode;
  const bool rev2 = glyph_support_ == kGlyphSupportEncode;   // (the level offered says which revision the server sends)
  if (rev2) {   // extraFlags: cacheId (bits 0-3), flags (bits 4-7: CG_GLYPH_UNICODE_PRESENT 1), cGlyphs (bits 8-15)
    cache = extra & 0x0F;
    unicode = (extra >> 4) & 0x01;
    count = extra >> 8;
  } else {
    cache = r.u8();
    count = r.u8();
    unicode = (extra & 0x0010) != 0;   // CG_GLYPH_UNICODE_PRESENT
  }
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Glyph order cut short");
  if (cache >= kGlyphCaches) [[unlikely]] return fail(Status::Corrupt, "a Cache Glyph order for a cache that does not exist");
  uint16_t indices[256];
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t index, cx, cy;
    int32_t x, y;
    if (rev2) {
      index = r.u8();
      x = two_byte_signed(r);
      y = two_byte_signed(r);
      cx = two_byte_unsigned(r);
      cy = two_byte_unsigned(r);
    } else {
      index = r.le16();
      x = static_cast<int16_t>(r.le16());
      y = static_cast<int16_t>(r.le16());
      cx = r.le16();
      cy = r.le16();
    }
    const uint64_t bytes = (uint64_t{(cx + 7) / 8} * cy + 3) & ~uint64_t{3};   // (padded to 4 bytes)
    const ConstByteView bits = r.take(bytes);
    if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Glyph order cut short");
    const Status s = store_glyph(cache, index, x, y, cx, cy, bits, 0);
    if (s != Status::Ok) [[unlikely]] return s;
    indices[i] = static_cast<uint16_t>(index);
  }
  if (unicode) {
    for (uint32_t i = 0; i < count; ++i) {
      const uint16_t ch = r.le16();
      if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Glyph order cut short");
      glyphs_[cache]->glyphs[indices[i]].unicode = ch;
    }
  }
  return Status::Ok;
}

Status DrawingOrders::cache_brush(ConstByteView body) {
  ByteReader r(body);
  const uint8_t index = r.u8(), format = r.u8(), cx = r.u8(), cy = r.u8();
  r.u8();   // style
  const uint8_t length = r.u8();
  const ConstByteView data = r.take(length);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Cache Brush order cut short");
  if (cx != 8 || cy != 8) [[unlikely]] return fail(Status::Corrupt, "a Cache Brush order of a size that is not valid");
  if (format == 1) {   // BMF_1BPP: eight rows, bottom-up
    if (length != 8) [[unlikely]] return fail(Status::Corrupt, "a Cache Brush order of a length that is not valid");
    MonoBrush& m = mono_brushes_[index];
    for (uint32_t k = 0; k < 8; ++k) m.rows[7 - k] = data[k];
    m.valid = true;
    return Status::Ok;
  }
  const uint32_t bpp = bpp_of_id(format, bpp_);
  if (bpp == 0) [[unlikely]] return fail(Status::Corrupt, "a Cache Brush order of a colour depth that is not valid");
  const uint32_t bytes = bpp == 15 ? 2 : bpp / 8;
  ColorBrush& b = color_brushes_[index];
  auto value = [&](ConstByteView p) -> uint32_t {   // one pixel of the brush's format
    switch (bpp) {
      case 8: return p[0];
      case 15:
      case 16: return color_from_bitmap(uint32_t{p[0]} | uint32_t{p[1]} << 8, bpp);
      default: return gdi::kOpaque | uint32_t{p[2]} << 16 | uint32_t{p[1]} << 8 | p[0];   // (B, G, R[, x])
    }
  };
  if (length == 16 + 4 * bytes) {
    // The compressed brush (2.2.2.2.1.2.7.1): 2-bit indices for the 8 rows, bottom-up, then four colours.
    const ConstByteView colors = data.subview(16);
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 8; ++x) {
        const uint32_t i = (data[y * 2 + x / 4] >> (6 - 2 * (x % 4))) & 0x03;
        b.pixels[(7 - y) * 8 + x] = value(colors.subview(i * bytes, bytes));
      }
  } else if (length == 64 * bytes) {
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 8; ++x) b.pixels[(7 - y) * 8 + x] = value(data.subview((y * 8 + x) * bytes, bytes));
  } else {
    return fail(Status::Corrupt, "a Cache Brush order of a length that is not valid");
  }
  b.indexed = bpp == 8;
  b.valid = true;
  return Status::Ok;
}

uint32_t DrawingOrders::color_from_bitmap(uint32_t v, uint32_t bpp) {
  auto x5 = [](uint32_t c) { return (c << 3) | (c >> 2); };
  auto x6 = [](uint32_t c) { return (c << 2) | (c >> 4); };
  if (bpp == 15) return gdi::kOpaque | x5((v >> 10) & 31) << 16 | x5((v >> 5) & 31) << 8 | x5(v & 31);
  return gdi::kOpaque | x5((v >> 11) & 31) << 16 | x6((v >> 5) & 63) << 8 | x5(v & 31);
}

// --- alternate secondary orders ---------------------------------------------------------------------------------------------------

Status DrawingOrders::alternate(ByteReader& r, uint8_t type, Context& c) {
  switch (type) {
    case GdiPlusOrders::kFirst:
    case GdiPlusOrders::kNext:
    case GdiPlusOrders::kEnd:
    case GdiPlusOrders::kCacheFirst:
    case GdiPlusOrders::kCacheNext:
    case GdiPlusOrders::kCacheEnd: {   // GDI+ 1.1 remoting: drawn onto the current surface
      gdi::Target t;
      gdi::Rect* drawn = nullptr;
      if (!gdiplus_ || !target(c, &t, &drawn)) [[unlikely]] return fail(Status::Corrupt, "a Draw GDI+ order with no surface to draw on");
      switch (gdiplus_->order(type, r, t, drawn)) {
        case GdiPlusOrders::Status::Ok: return Status::Ok;
        case GdiPlusOrders::Status::OutOfMemory: return Status::OutOfMemory;
        default: return fail(Status::Corrupt, gdiplus_->failure());
      }
    }
    case kSwitchSurface: {
      const uint16_t id = r.le16();
      if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Switch Surface order cut short");
      if (id == 0xFFFF) {
        surface_ = -1;
        return Status::Ok;
      }
      if (!has_offscreen(id)) [[unlikely]] return fail(Status::Corrupt, "a Switch Surface to an offscreen bitmap that does not exist");
      surface_ = id;
      return Status::Ok;
    }
    case kCreateOffscreenBitmap: {
      const uint16_t flags = r.le16(), cx = r.le16(), cy = r.le16();
      const uint32_t id = flags & 0x7FFF;
      if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Create Offscreen Bitmap order cut short");
      if (flags & 0x8000) {   // the delete list: bitmaps the server no longer uses
        const uint16_t count = r.le16();
        for (uint32_t i = 0; i < count; ++i) {
          const uint16_t gone = r.le16();
          if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Create Offscreen Bitmap order cut short");
          UniquePointer<Picture>* slot = offscreen_.get(gone);
          if (!slot) [[unlikely]] return fail(Status::Corrupt, "a delete list with an offscreen bitmap that does not exist");
          if (*slot) offscreen_pixels_ -= uint64_t{(*slot)->width} * (*slot)->height;
          *slot = UniquePointer<Picture>();
          if (surface_ == int32_t{gone}) surface_ = -1;
        }
        if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Create Offscreen Bitmap order cut short");
      }
      UniquePointer<Picture>* slot = offscreen_.get(id);
      if (!slot) [[unlikely]] return fail(Status::Corrupt, "a Create Offscreen Bitmap order for an offscreen bitmap that does not exist");
      if (*slot) offscreen_pixels_ -= uint64_t{(*slot)->width} * (*slot)->height;
      *slot = UniquePointer<Picture>();
      // The server counts the offscreen cache's kilobytes at its colour depth.
      const uint64_t bytes = bpp_ == 15 ? 2 : (bpp_ + 7) / 8, budget = uint64_t{kOffscreenKilobytes} * 1024 / bytes;
      const uint64_t pixels = uint64_t{cx} * cy;
      if (pixels > budget - offscreen_pixels_) [[unlikely]] return fail(Status::Corrupt, "offscreen bitmaps larger than the offscreen cache");
      UniquePointer<Picture> picture = UniquePointer<Picture>::make(allocator_, allocator_);
      if (!picture || !picture->pixels.resize(pixels)) [[unlikely]] return Status::OutOfMemory;
      picture->pixels.view().fill(gdi::kOpaque);
      picture->width = cx;
      picture->height = cy;
      *slot = static_cast<UniquePointer<Picture>&&>(picture);
      offscreen_pixels_ += pixels;
      return Status::Ok;
    }
    case kStreamBitmapFirst:
    case kStreamBitmapNext:
      return stream_bitmap(r, type == kStreamBitmapFirst);
    case kCreateNineGridBitmap:
      return create_nine_grid(r);
    case kFrameMarker: {
      const uint32_t action = r.le32();
      if (!r.ok() || action > 1) [[unlikely]] return fail(Status::Corrupt, "a Frame Marker order that is not valid");
      ++(action == 0 ? frames_begun_ : frames_ended_);   // (TS_FRAME_START 0, TS_FRAME_END 1)
      return Status::Ok;
    }
    case kWindowOrder: {   // TS_ALTSEC_WINDOW (MS-RDPERP 2.2.1.3): OrderSize counts the control byte too; the order is RemoteApp's
      const uint16_t size = r.le16();
      if (!r.ok() || size < 7) [[unlikely]] return fail(Status::Corrupt, "a windowing order cut short");
      const ConstByteView body = r.take(size - 3u);
      if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a windowing order cut short");
      if (!window_orders_) [[unlikely]] return fail(Status::Corrupt, "a windowing order, which was not offered");
      if (!window_orders_->window_order(body)) [[unlikely]] return fail(Status::Corrupt, "a windowing order that is not valid");
      return Status::Ok;
    }
    default:
      return fail(Status::Corrupt, "an alternate secondary drawing order of a type that was not offered");
  }
}

// STREAM_BITMAP_FIRST_ORDER (2.2.2.2.1.3.5.1): BitmapFlags, BitmapBpp, BitmapType, BitmapWidth, BitmapHeight, BitmapSize (4 bytes with
// STREAM_BITMAP_REV2, else 2), BitmapBlockSize, BitmapBlock; STREAM_BITMAP_NEXT_ORDER (2.2.2.2.1.3.5.2): BitmapFlags, BitmapType,
// BitmapBlockSize, BitmapBlock. The blocks make up BitmapSize bytes, the last one marked STREAM_BITMAP_END; a Create NineGrid Bitmap order
// takes the bitmap (the only type there is: TS_DRAW_NINEGRID_BITMAP_CACHE, 32 bits per pixel).
Status DrawingOrders::stream_bitmap(ByteReader& r, bool first) {
  const bool continued = streaming_;
  streaming_ = stream_complete_ = false;   // (until this block is taken: a damaged stream is not continued)
  const uint8_t flags = r.u8();
  if (first) {
    const uint8_t bpp = r.u8();
    const uint16_t type = r.le16(), width = r.le16(), height = r.le16();
    const uint32_t size = (flags & kStreamRev2) ? r.le32() : r.le16();
    if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Stream Bitmap First order cut short");
    // (a planar picture may be larger than the raw one: its header, and RLE control bytes that did not pay off: at most twice, bounded)
    const uint64_t raw = uint64_t{width} * height * 4;
    if (type != kStreamNineGrid || bpp != 32 || width == 0 || height == 0 || raw > uint64_t{kNineGridKilobytes} * 1024 ||
        size > 2 * raw + 64 || ((flags & kStreamCompressed) == 0 && size != raw)) [[unlikely]]
      return fail(Status::Corrupt, "a Stream Bitmap First order that is not valid");
    stream_.clear();
    stream_size_ = size, stream_width_ = width, stream_height_ = height, stream_bpp_ = bpp;
    stream_compressed_ = (flags & kStreamCompressed) != 0;
  } else {
    const uint16_t type = r.le16();
    if (!r.ok() || type != kStreamNineGrid || !continued || ((flags & kStreamCompressed) != 0) != stream_compressed_) [[unlikely]]
      return fail(Status::Corrupt, "a Stream Bitmap Next order that is not valid");
  }
  const uint16_t block_size = r.le16();
  const ConstByteView block = r.take(block_size);
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Stream Bitmap order cut short");
  if (block_size > stream_size_ - stream_.size()) [[unlikely]] return fail(Status::Corrupt, "a streamed bitmap longer than its size");
  if (!stream_.append(block)) [[unlikely]] return Status::OutOfMemory;
  if (flags & kStreamEnd) {
    if (stream_.size() != stream_size_) [[unlikely]] return fail(Status::Corrupt, "a streamed bitmap shorter than its size");
    stream_complete_ = true;
  } else {
    streaming_ = true;
  }
  return Status::Ok;
}

// CREATE_NINEGRID_BITMAP_ORDER (2.2.2.2.1.3.4): BitmapBpp (32), BitmapId, cx, cy, NINEGRID_BITMAP_INFO (flFlags, ulLeftWidth, ulRightWidth,
// ulTopHeight, ulBottomHeight, crTransparent as red, green, blue, pad). The bitmap is the one just streamed, of the same size: rows bottom
// up, B, G, R, A bytes (premultiplied), or the planar codec.
Status DrawingOrders::create_nine_grid(ByteReader& r) {
  const uint8_t bpp = r.u8();
  const uint16_t id = r.le16(), cx = r.le16(), cy = r.le16();
  gdi::NineGridInfo info;
  info.flags = r.le32();
  info.left_width = r.le16();
  info.right_width = r.le16();
  info.top_height = r.le16();
  info.bottom_height = r.le16();
  const uint8_t red = r.u8(), green = r.u8(), blue = r.u8();
  (void)r.u8();
  info.transparent = uint32_t{red} << 16 | uint32_t{green} << 8 | blue;
  if (!r.ok()) [[unlikely]] return fail(Status::Corrupt, "a Create NineGrid Bitmap order cut short");
  if (bpp != 32 || id >= kNineGridEntries || !stream_complete_ || cx != stream_width_ || cy != stream_height_ || stream_bpp_ != 32) [[unlikely]]
    return fail(Status::Corrupt, "a Create NineGrid Bitmap order without its streamed bitmap");
  stream_complete_ = false;
  UniquePointer<NineGrid>& slot = nine_grids_.view()[id];
  const uint64_t pixels = uint64_t{cx} * cy, freed = slot ? uint64_t{slot->width} * slot->height : 0;
  if (pixels > uint64_t{kNineGridKilobytes} * 256 - (nine_grid_pixels_ - freed)) [[unlikely]]
    return fail(Status::Corrupt, "NineGrid bitmaps larger than the NineGrid bitmap cache");
  UniquePointer<NineGrid> grid = UniquePointer<NineGrid>::make(allocator_, allocator_);
  if (!grid || !grid->pixels.resize(pixels)) [[unlikely]] return Status::OutOfMemory;
  grid->width = cx, grid->height = cy, grid->info = info;
  const ConstByteView data = stream_.view();
  if (stream_compressed_) {
    if (!decode_planar(data, cx, cy, grid->pixels.view(), allocator_)) [[unlikely]] return fail(Status::Corrupt, "a NineGrid bitmap that could not be decoded");
  } else {
    ArrayView<uint32_t> out = grid->pixels.view();
    for (uint32_t y = 0; y < cy; ++y) {
      ByteReader row(data.subview(uint64_t(cy - 1 - y) * cx * 4, uint64_t{cx} * 4));
      for (uint32_t& p : out.subview(uint64_t{y} * cx, cx)) p = row.le32();   // (B, G, R, A read little-endian: 0xAARRGGBB)
    }
  }
  stream_.clear();
  nine_grid_pixels_ = nine_grid_pixels_ - freed + pixels;
  slot = static_cast<UniquePointer<NineGrid>&&>(grid);
  return Status::Ok;
}

}  // namespace network::remote::rdp
