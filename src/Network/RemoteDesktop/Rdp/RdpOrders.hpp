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

// The drawing orders of MS-RDPEGDI, client side: what the server sends in fast-path FASTPATH_UPDATETYPE_ORDERS and slow-path
// UPDATETYPE_ORDERS updates once the Order capability set offers them, decoded and drawn with Rdp/RdpGdi.hpp.
//  - The order encoding (2.2.2.2.1.1.1): the control flags (TS_STANDARD, TS_SECONDARY, TS_TYPE_CHANGE, TS_BOUNDS, TS_ZERO_BOUNDS_DELTAS,
//    TS_DELTA_COORDINATES, TS_ZERO_FIELD_BYTE_BIT0/1), the field flags, the bounds with their delta encoding, coordinate deltas, and the
//    last value of every field of every order type, which an order leaves out when it has not changed.
//  - Primary orders: DstBlt, MultiDstBlt, PatBlt, MultiPatBlt, ScrBlt, MultiScrBlt, MemBlt, Mem3Blt, LineTo, OpaqueRect, MultiOpaqueRect,
//    SaveBitmap, Polyline, PolygonSC, PolygonCB, EllipseSC, EllipseCB, GlyphIndex, FastIndex, FastGlyph (DELTA_RECTS and DELTA_PTS lists,
//    the glyph fragment cache's add and use entries), DrawNineGrid and MultiDrawNineGrid (a NineGrid bitmap drawn into the order's bounds,
//    MultiDrawNineGrid clipped to its DELTA_RECTS: gdi::Rasterizer::nine_grid()).
//  - Secondary orders: Cache Bitmap (revision 1 uncompressed and compressed, revision 2, revision 3 with TS_BITMAP_DATA_EX of codec 0,
//    NSCodec or RemoteFX), Cache Color Table, Cache Glyph (revision 1 or 2, by the glyph support level), Cache Brush (1, 8, 16, 24 and 32
//    bits per pixel, and the compressed brush encoding).
//  - Alternate secondary orders: Switch Surface, Create Offscreen Bitmap (with its delete list), Frame Marker, Stream Bitmap First and Next
//    (revision 2: the 4-byte BitmapSize; the blocks of a NineGrid bitmap, uncompressed or with the planar codec, gathered up to the size
//    the first block gave) and Create NineGrid Bitmap (the streamed bitmap into the NineGrid bitmap cache of kNineGridEntries entries and
//    kNineGridKilobytes, with its NINEGRID_BITMAP_INFO). The GDI+ orders (their EMF+ records are not rendered: TS_DRAW_GDIPLUS_CAPABILITYSET
//    is not sent, so servers draw with the other orders) and desktop composition orders are not offered and are refused; the windowing orders
//    of RemoteApp (MS-RDPERP's TS_ALTSEC_WINDOW) go to set_window_orders()' handler (Rdp/RdpRail.hpp), and are refused without one.
// The bitmap caches are revision 2 when the server's Bitmap Cache Host Support capability asks for it, revision 1 otherwise. With a
// persistent store (Rdp/RdpPersistentCache.hpp) the revision 2 caches are persistent: their cells say so, a Cache Bitmap (Revision 2) with
// a key keeps it with the picture, persistent_key_list() lists what earlier sessions kept (the k-th key of a cache is its entry k) and a
// MemBlt of such an entry reads the picture from disk the first time; persistent_items() hands what the caches hold to the store at the end.
//
// Colours in the orders are the session's: a palette index at 8 bits per pixel (COLORINDEXSUPPORT), 5-5-5 or 5-6-5 at 15 and 16, red,
// green, blue bytes at 24 and 32. At 8 bits per pixel cached bitmaps keep their palette indices and are translated when drawn, through the
// colour table the MemBlt names (Cache Color Table) or else the session's palette.
//
// Choices where the specification leaves room, as rdesktop and FreeRDP draw them: the 8x8 pattern brush (BS_PATTERN, and the cached
// brushes) is sent bottom row first and its set bits are the background colour (hatches: the set bits are the foreground); in GlyphIndex,
// FastIndex and FastGlyph the BackColor field is the text and ForeColor the opaque rectangle; GlyphIndex's background and opaque rectangles
// are inclusive (FastIndex's and FastGlyph's exclusive, with OpBottom -32768 taking sides of the background rectangle), an opaque rectangle
// left empty with fOpRedundant set is the background rectangle; the glyphs are clipped to the background rectangle; a glyph fragment's use entry carries a
// delta when the text has deltas, applied (as rdesktop does) when the fragment's own first delta is zero; SaveBitmap keeps rectangles row
// by row from the pixel offset SavedBitmapPosition in a desktop save area of desktopSaveSize pixels; PolygonCB's bRop2 bit 0x80 is the
// transparent background mode.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGdi.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGdiPlus.hpp"
#include "Network/RemoteDesktop/Rdp/RdpPersistentCache.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRfx.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

// Where the windowing orders (MS-RDPERP 2.2.1.3) go: `body` is the order after its OrderSize. False: the order is not valid (the update fails).
class IWindowOrders {
 public:
  virtual bool window_order(ConstByteView body) = 0;

 protected:
  ~IWindowOrders() = default;
};

class DrawingOrders {
 public:
  explicit DrawingOrders(allocators::IAllocator& allocator);
  // The handler of the windowing orders (null: none, they are refused). Called while the framebuffer's mutex is held.
  void set_window_orders(IWindowOrders* handler) { window_orders_ = handler; }
  DrawingOrders(const DrawingOrders&) = delete;
  DrawingOrders& operator=(const DrawingOrders&) = delete;

  // --- the capability sets of the Confirm Active PDU (their bodies, after the type and length)
  static constexpr uint16_t kCapBitmapCacheHostSupport = 18, kCapBitmapCacheRev2 = 19, kCapDrawNineGridCache = 21;
  static constexpr uint16_t kColorTableCacheSize = 6;
  static constexpr uint8_t kGlyphSupportFull = 2, kGlyphSupportEncode = 3;
  static constexpr uint32_t kDesktopSaveSize = 480 * 480;
  [[nodiscard]] static bool write_order_capability(ByteBuffer* out);
  // Revision 1 (TS_BITMAPCACHE_CAPABILITYSET): the cells' maximum sizes are in bytes at `bpp` bits per pixel.
  [[nodiscard]] static bool write_bitmap_cache(ByteBuffer* out, uint32_t bpp);
  // Revision 2: with `persistent` the caches are persistent and keys are expected (the session has a persistent store).
  [[nodiscard]] static bool write_bitmap_cache_rev2(ByteBuffer* out, bool persistent = false);
  // TS_DRAW_NINEGRID_CAPABILITYSET (MS-RDPEGDI 2.2.1.2): DRAW_NINEGRID_SUPPORTED_REV2, the cache's kilobytes and entries.
  [[nodiscard]] static bool write_draw_nine_grid_cache(ByteBuffer* out);
  [[nodiscard]] static bool write_glyph_cache(ByteBuffer* out);
  [[nodiscard]] static bool write_brush(ByteBuffer* out);
  [[nodiscard]] static bool write_offscreen_cache(ByteBuffer* out);
  // The Persistent Key List PDUs (TS_BITMAPCACHE_PERSISTENT_LIST_PDU, pduType2 43, MS-RDPBCGR 2.2.1.17.1): the keys of the pictures the
  // store keeps for the session's colour depth, cache 0's first, at most kKeysPerPdu in a PDU and each cache's entries in all, the first
  // PDU marked PERSIST_PDU_FIRST and the last PERSIST_PDU_LAST (one PDU with both and no keys when there are none). prepare_persistent_keys()
  // works out the keys (after reset(), at the first activation of a connection: the entries listed are emptied, to be read from disk when
  // drawn); persistent_key_pdus() says how many PDUs, write_persistent_key_list() writes one. False if memory ran out.
  static constexpr uint8_t kPdu2PersistentKeyList = 43;
  static constexpr uint32_t kKeysPerPdu = 169;
  [[nodiscard]] bool prepare_persistent_keys();
  uint32_t persistent_key_pdus() const;
  [[nodiscard]] bool write_persistent_key_list(uint32_t pdu, ByteBuffer* out) const;
  // The persistent store (null: none, the caches are not persistent). Before reset().
  void set_persistent_store(PersistentBitmapStore* store) { store_ = store; }
  bool persistent() const { return store_ != nullptr; }
  // Adds the persistent pictures of the caches to `items` (valid until the next call). False if memory ran out.
  [[nodiscard]] bool persistent_items(List<PersistentBitmapStore::Item>* items) const;
  // The entries each cache may keep on disk (and the graphics pipeline's), for PersistentBitmapStore::save().
  static constexpr uint32_t kPersistentLimits[PersistentBitmapStore::kSpaces] = {600, 600, 1024, 5461};

  // A new activation: `bpp` is the session's colour depth (8, 15, 16, 24 or 32), `rev2` whether the bitmap caches are revision 2 (and 3),
  // `glyph_support` the glyph support level offered (which revision of Cache Glyph comes). Every cache and the order state start empty.
  // False if memory ran out.
  [[nodiscard]] bool reset(uint32_t bpp, bool rev2, uint8_t glyph_support = kGlyphSupportEncode);

  enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
  // The `count` orders of one update (the orderData after numberOrders), drawn into `framebuffer` (its mutex is taken) with `palette` (256
  // entries of 0xFFRRGGBB, the session's). What the screen got is added to the framebuffer's damage.
  [[nodiscard]] Status handle(ConstByteView orders, uint32_t count, RemoteFramebuffer& framebuffer, const uint32_t* palette);
  // The same with the screen as a plain target; `*damage` grows by what changed on it.
  [[nodiscard]] Status handle(ConstByteView orders, uint32_t count, gdi::Target screen, const uint32_t* palette, gdi::Rect* damage);

  // GDI+ remoting (the Draw GDI+ orders, RdpGdiPlus.hpp): true once after a GDI+ order failed, when the GDI+ Error PDU is to be sent.
  bool take_gdiplus_error() { return gdiplus_ && gdiplus_->take_error(); }
  const GdiPlusOrders* gdiplus() const { return gdiplus_.get(); }

  // What the last failure was about (a static text), for the status bar and the tests.
  const char* failure() const { return failure_; }
  // For the tests.
  int32_t current_surface() const { return surface_; }   // -1: the screen
  uint32_t frames_begun() const { return frames_begun_; }
  uint32_t frames_ended() const { return frames_ended_; }
  bool has_offscreen(uint32_t id) const;
  bool has_bitmap(uint32_t cache, uint32_t index) const;
  bool has_glyph(uint32_t cache, uint32_t index, uint16_t* unicode = nullptr) const;
  bool has_nine_grid(uint32_t id) const;
  uint32_t persistent_keys(uint32_t cache) const { return cache < kBitmapCaches ? static_cast<uint32_t>(offered_[cache].count()) : 0; }

  // The cache dimensions offered.
  static constexpr uint32_t kBitmapCaches = 3;
  static constexpr uint32_t kBitmapCacheEntries[kBitmapCaches] = {600, 600, 1024};
  static constexpr uint32_t kBitmapCellPixels[kBitmapCaches] = {256, 1024, 4096};
  static constexpr uint32_t kGlyphCaches = 10;
  static constexpr uint32_t kGlyphCacheEntries[kGlyphCaches] = {254, 254, 254, 254, 254, 254, 254, 254, 254, 64};
  static constexpr uint32_t kGlyphCellBytes[kGlyphCaches] = {4, 4, 8, 8, 16, 32, 64, 128, 256, 2048};
  static constexpr uint32_t kFragments = 256, kFragmentBytes = 256;
  static constexpr uint32_t kOffscreenEntries = 500, kOffscreenKilobytes = 7680;
  static constexpr uint32_t kBrushEntries = 256;
  static constexpr uint32_t kNineGridEntries = 256, kNineGridKilobytes = 2560;

 private:
  struct Picture {
    explicit Picture(allocators::IAllocator& allocator) : pixels(allocator) {}
    List<uint32_t> pixels;
    uint32_t width = 0, height = 0;
    bool indexed = false;   // palette indices (an 8-bit bitmap of an 8-bit session)
    bool persistent = false;            // a revision 2 picture with a key (kept on disk at the end)
    uint64_t key = 0, stamp = 0;        // its key, its last use
  };
  struct NineGrid {
    explicit NineGrid(allocators::IAllocator& allocator) : pixels(allocator) {}
    List<uint32_t> pixels;   // premultiplied 0xAARRGGBB, top row first
    uint32_t width = 0, height = 0;
    gdi::NineGridInfo info;
  };
  struct Glyph {
    int32_t x = 0, y = 0;
    uint32_t cx = 0, cy = 0;
    uint16_t unicode = 0;
    bool valid = false;
  };
  struct GlyphCache {
    explicit GlyphCache(allocators::IAllocator& allocator) : glyphs(allocator), bits(allocator) {}
    List<Glyph> glyphs;
    List<uint8_t> bits;   // a cell of kGlyphCellBytes per entry
  };
  struct MonoBrush {
    uint8_t rows[8] = {};   // top row first
    bool valid = false;
  };
  struct ColorBrush {
    uint32_t pixels[64] = {};   // top row first: 0xFFRRGGBB, or a palette index at 8 bits per pixel
    bool valid = false, indexed = false;
  };
  struct Context;
  struct BrushFields {
    int32_t origin_x = 0, origin_y = 0;
    uint8_t style = 0, hatch = 0;
    uint8_t extra[7] = {};
  };
  static constexpr uint32_t kMaxDeltaBytes = 1024, kMaxVariableBytes = 255;
  struct Bytes {
    uint32_t size = 0;
    uint8_t data[kMaxDeltaBytes] = {};
    ConstByteView view() const { return ConstByteView(data, size); }
  };
  struct State;
  class Fields;

  Status run(ByteReader& r, uint32_t count, Context& c);
  Status primary(ByteReader& r, uint8_t control, Context& c);
  Status secondary(ByteReader& r, Context& c);
  Status alternate(ByteReader& r, uint8_t type, Context& c);
  Status stream_bitmap(ByteReader& r, bool first);
  Status create_nine_grid(ByteReader& r);
  Status draw_nine_grid(Context& c, uint16_t id, int32_t src_left, int32_t src_top, int32_t src_right, int32_t src_bottom, const gdi::Rect& clip);
  const Picture* load_persistent(uint32_t cache, uint32_t index);
  Status fail(Status status, const char* why) {
    failure_ = why;
    return status;
  }

  // --- drawing
  bool target(Context& c, gdi::Target* out, gdi::Rect** drawn);
  uint32_t color(uint32_t value) const;
  Status make_brush(const BrushFields& fields, uint32_t back, uint32_t fore, gdi::Brush* out, bool* null) const;
  Status blit(Context& c, const gdi::Rect& rect, uint8_t rop, const gdi::Source* source, const gdi::Brush& brush);
  Status mem_blt(Context& c, uint16_t cache_id, uint16_t cache_index, const gdi::Rect& rect, int32_t sx, int32_t sy, uint8_t rop, const gdi::Brush& brush);
  Status multi(Context& c, const Bytes& list, uint32_t entries, uint8_t rop, const gdi::Brush& brush, bool screen_source, int32_t left, int32_t top,
               int32_t sx, int32_t sy);
  Status save_bitmap(Context& c, uint32_t position, const gdi::Rect& rect, uint8_t operation);
  Status poly(int32_t x, int32_t y, const Bytes& list, uint32_t entries);   // into points_
  Status text(Context& c, uint8_t cache_id, uint8_t accel, uint8_t char_inc, const gdi::Brush& brush, bool null_brush, uint32_t opaque, const gdi::Rect& bk,
              const gdi::Rect& op, int32_t x, int32_t y, ConstByteView data);
  Status glyph_run(Context& c, uint8_t cache_id, uint8_t accel, uint8_t char_inc, ConstByteView data, bool fragments, const gdi::Brush& brush, bool null_brush,
                   const gdi::Rect& clip, int32_t* x, int32_t* y);
  Status draw_glyph(Context& c, uint8_t cache_id, uint8_t index, const gdi::Brush& brush, bool null_brush, const gdi::Rect& clip, int32_t x, int32_t y,
                    uint32_t* advance);
  Status fast_glyph(Context& c, uint8_t cache_id, const gdi::Brush& brush, uint32_t opaque, const gdi::Rect& bk, const gdi::Rect& op, int32_t x, int32_t y,
                    ConstByteView data);
  static uint32_t color_from_bitmap(uint32_t value, uint32_t bpp);   // a 15- or 16-bit pixel

  // --- caches
  Status cache_bitmap_v1(ConstByteView body, uint16_t extra, bool compressed);
  Status cache_bitmap_v2(ConstByteView body, uint16_t extra, bool compressed);
  Status cache_bitmap_v3(ConstByteView body, uint16_t extra);
  Status cache_color_table(ConstByteView body);
  Status cache_glyph(ConstByteView body, uint16_t extra);
  Status cache_brush(ConstByteView body);
  Status decode_bitmap(ConstByteView data, uint32_t width, uint32_t height, uint32_t bpp, bool compressed, Picture& out);
  Status store_glyph(uint32_t cache, uint32_t index, int32_t x, int32_t y, uint32_t cx, uint32_t cy, ConstByteView bits, uint16_t unicode);
  UniquePointer<Picture>* bitmap_slot(uint32_t cache, uint32_t index);

  allocators::IAllocator& allocator_;
  gdi::Rasterizer gdi_;
  RfxDecoder rfx_;
  UniquePointer<State> state_;
  List<UniquePointer<Picture>> bitmaps_[kBitmapCaches];   // (each with the waiting-list slot, index 0x7FFF, at its end)
  List<UniquePointer<Picture>> offscreen_;
  UniquePointer<GlyphCache> glyphs_[kGlyphCaches];
  List<uint8_t> fragments_;                     // kFragments cells of kFragmentBytes
  uint16_t fragment_sizes_[kFragments] = {};
  bool fragment_valid_[kFragments] = {};
  List<MonoBrush> mono_brushes_;                // kBrushEntries
  List<ColorBrush> color_brushes_;              // kBrushEntries
  List<uint32_t> color_tables_;                 // kColorTableCacheSize tables of 256
  bool color_table_valid_[kColorTableCacheSize] = {};
  List<uint32_t> save_;                         // the desktop save area (kDesktopSaveSize pixels, made when first used)
  List<uint32_t> scratch_;                      // a translated or repacked picture
  List<uint8_t> scratch_bytes_;
  List<gdi::Point> points_;
  const uint32_t* palette_ = nullptr;           // the session's, during handle()
  uint32_t identity_[256] = {};                 // index -> index: the "palette" that keeps an 8-bit bitmap's indices
  uint64_t offscreen_pixels_ = 0;
  uint32_t bpp_ = 32;
  int32_t surface_ = -1;
  uint32_t frames_begun_ = 0, frames_ended_ = 0;
  bool rev2_ = false;
  PersistentBitmapStore* store_ = nullptr;
  List<uint32_t> offered_[kBitmapCaches];          // the store's indices of the keys offered, by cache entry
  List<UniquePointer<NineGrid>> nine_grids_;       // kNineGridEntries
  uint64_t nine_grid_pixels_ = 0;
  // The bitmap being streamed (Stream Bitmap First and Next).
  ByteBuffer stream_;
  uint32_t stream_size_ = 0, stream_width_ = 0, stream_height_ = 0;
  uint8_t stream_bpp_ = 0;
  bool stream_compressed_ = false, stream_complete_ = false, streaming_ = false;
  uint8_t glyph_support_ = kGlyphSupportEncode;
  const char* failure_ = "";
  IWindowOrders* window_orders_ = nullptr;
  UniquePointer<GdiPlusOrders> gdiplus_;
};

}  // namespace network::remote::rdp
