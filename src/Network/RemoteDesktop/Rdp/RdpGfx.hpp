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

// The graphics pipeline (MS-RDPEGFX), client side, on the dynamic channel "Microsoft::Windows::RDS::Graphics".
//
// The client says it has it in the Client Core Data (RNS_UD_CS_SUPPORT_DYNVC_GFX_PROTOCOL, with a 32-bit session); a server that uses it
// opens the channel and from then on sends its pictures here instead of as bitmap updates, surface commands or drawing orders. Once the
// channel is open this end advertises its capability sets (versions 8.0, 8.1, 10.0 to 10.7: the small cache where the version has the flag,
// AVC420 and AVC444 enabled, scaled mapping taken); the server confirms one, then sends:
//  - ResetGraphics (the desktop's size and monitors: the session's framebuffer, the "output", takes the size);
//  - CreateSurface / DeleteSurface (surfaces of XRGB_8888 or ARGB_8888 pixels, kept here), MapSurfaceToOutput (where a surface shows) and
//    MapSurfaceToScaledOutput (where, and at what size: the surface is scaled onto the output by desktop::RemoteScreenScaler, averaging the
//    pixels it covers when it is made smaller, bilinear when larger, and only the part that changed is scaled again);
//  - StartFrame / EndFrame around the drawing: at EndFrame the surfaces' changed parts are copied to the output, the window is told, and a
//    Frame Acknowledge goes back (the total of frames decoded, the queue depth unknown: frames are decoded as they come);
//  - WireToSurface1 (Uncompressed, RemoteFX, ClearCodec, Planar, AVC420, AVC444, AVC444v2, Alpha) and WireToSurface2 (RemoteFX Progressive
//    with its encoding contexts, and DeleteEncodingContext): Rdp/RdpGfxCodecs.hpp;
//  - SolidFill, SurfaceToSurface, SurfaceToCache, CacheToSurface, EvictCacheEntry: the bitmap cache (4,096 slots in 100 MB, or 1,024 in
//    16 MB with the small cache), each entry tagged with the server's cacheKey;
//  - CacheImportReply: with a persistent store (Rdp/RdpPersistentCache.hpp) the Cache Import Offer sent after the Caps Confirm lists the
//    entries kept from earlier sessions (most recently used first, fewer than 5,462, within the cache's slots and bytes); the reply's slots get
//    those pictures, read back from disk. Without a store the offer is empty. At the end of the session (persistent_items()) what the cache
//    holds goes to the store.
// The server's PDUs come in RDP_SEGMENTED_DATA (RDP 8.0 bulk compression: Rdp/Rdp8Bulk.hpp, one history for the channel); this end's are
// sent as they are. MapSurfaceToWindow and MapSurfaceToScaledWindow (RemoteApp) go to the IGraphicsWindows set with set_windows(); without
// one they end the session as unsupported. Anything else that is not valid ends it as a protocol error.
//
// Everything runs on the session's thread; the framebuffer's mutex is taken only while the output is written.
#pragma once
#include "Network/RemoteDesktop/Rdp/Rdp8Bulk.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGfxCodecs.hpp"
#include "Network/RemoteDesktop/Rdp/RdpPersistentCache.hpp"

namespace network::remote::rdp {

// Where the graphics pipeline's pictures go: the session's framebuffer, and the window told that it changed.
class IGraphicsOutput {
 public:
  virtual RemoteFramebuffer& graphics_framebuffer() = 0;
  virtual void graphics_changed() = 0;

 protected:
  ~IGraphicsOutput() = default;
};

// Where RemoteApp's windows take their pictures from (MS-RDPEGFX 2.2.2.20 and 2.2.2.23, for MS-RDPERP's windows): the RemoteApp layer
// implements it. A surface mapped to a window is not drawn on the output; the window is given the mapped part of the surface after each
// frame that changed it. Called on the session's thread.
class IGraphicsWindows {
 public:
  // MapSurfaceToWindow (target 0 x 0) or MapSurfaceToScaledWindow: the top left `mapped_width` x `mapped_height` of the surface is the
  // window's picture, shown at `target_width` x `target_height` (the scaling is the window's to do). False refuses it (an unknown window):
  // the session then ends as a protocol error.
  virtual bool gfx_window_mapped(uint64_t window_id, uint16_t surface_id, uint32_t mapped_width, uint32_t mapped_height, uint32_t target_width,
                                 uint32_t target_height) = 0;
  // The mapped part changed: `pixels` is the whole surface (`pitch` pixels to a row, 0xAARRGGBB), left/top/right/bottom (right and bottom
  // exclusive) the part that changed, within the mapped part.
  // `pixels` is valid only during the call.
  virtual void gfx_window_updated(uint64_t window_id, ArrayView<const uint32_t> pixels, uint32_t pitch, uint32_t mapped_width, uint32_t mapped_height,
                                  int32_t left, int32_t top, int32_t right, int32_t bottom) = 0;
  // The surface went (deleted, remapped, the channel closed): the window has no picture from it any longer.
  virtual void gfx_window_unmapped(uint64_t window_id) = 0;

 protected:
  ~IGraphicsWindows() = default;
};

class GraphicsPipeline final : public IDynamicChannelListener {
 public:
  static constexpr const char* kName = "Microsoft::Windows::RDS::Graphics";

  // Capability versions (2.2.3) and flags.
  static constexpr uint32_t kVersion8 = 0x00080004, kVersion81 = 0x00080105, kVersion10 = 0x000A0002, kVersion101 = 0x000A0100, kVersion102 = 0x000A0200,
                            kVersion103 = 0x000A0301, kVersion104 = 0x000A0400, kVersion105 = 0x000A0502, kVersion106 = 0x000A0600, kVersion107 = 0x000A0701;
  static constexpr uint32_t kFlagThinClient = 0x01, kFlagSmallCache = 0x02, kFlagAvc420Enabled = 0x10, kFlagAvcDisabled = 0x20, kFlagAvcThinClient = 0x40,
                            kFlagScaledMapDisable = 0x80;
  // RDPGFX_CMDID_* (2.2.1.5).
  enum Command : uint16_t {
    kWireToSurface1 = 0x0001, kWireToSurface2 = 0x0002, kDeleteEncodingContext = 0x0003, kSolidFill = 0x0004, kSurfaceToSurface = 0x0005,
    kSurfaceToCache = 0x0006, kCacheToSurface = 0x0007, kEvictCacheEntry = 0x0008, kCreateSurface = 0x0009, kDeleteSurface = 0x000A,
    kStartFrame = 0x000B, kEndFrame = 0x000C, kFrameAcknowledge = 0x000D, kResetGraphics = 0x000E, kMapSurfaceToOutput = 0x000F,
    kCacheImportOffer = 0x0010, kCacheImportReply = 0x0011, kCapsAdvertise = 0x0012, kCapsConfirm = 0x0013, kMapSurfaceToWindow = 0x0015,
    kQoeFrameAcknowledge = 0x0016, kMapSurfaceToScaledOutput = 0x0017, kMapSurfaceToScaledWindow = 0x0018,
  };
  // RDPGFX_CODECID_* (2.2.1.4).
  enum Codec : uint16_t {
    kCodecUncompressed = 0x0000, kCodecRemoteFx = 0x0003, kCodecClear = 0x0008, kCodecProgressive = 0x0009, kCodecPlanar = 0x000A, kCodecAvc420 = 0x000B,
    kCodecAlpha = 0x000C, kCodecAvc444 = 0x000E, kCodecAvc444v2 = 0x000F,
  };
  static constexpr uint8_t kFormatXrgb = 0x20, kFormatArgb = 0x21;
  static constexpr uint32_t kQueueDepthUnavailable = 0;
  static constexpr uint32_t kMaxSide = 16384;                    // a surface's or the output's width or height
  static constexpr uint64_t kMaxSurfacePixels = 64ull << 20;     // all surfaces together (256 MB)
  static constexpr uint64_t kMaxMessage = 64ull << 20;           // a message, decompressed
  static constexpr uint32_t kMaxMonitors = 16;
  static constexpr uint32_t kCacheSlots = 4096, kSmallCacheSlots = 1024;
  static constexpr uint64_t kCacheBytes = 100ull << 20, kSmallCacheBytes = 16ull << 20;
  static constexpr uint32_t kMaxImportEntries = 5461;            // a Cache Import Offer's entries (fewer than 5,462)

  GraphicsPipeline(allocators::IAllocator& allocator, IChannelHost& host, IGraphicsOutput& output);
  ~GraphicsPipeline();
  GraphicsPipeline(const GraphicsPipeline&) = delete;
  GraphicsPipeline& operator=(const GraphicsPipeline&) = delete;

  // RemoteApp's windows (null: mappings to windows are refused). The persistent store of the cache (null: none, the import offer is empty).
  void set_windows(IGraphicsWindows* windows) { windows_ = windows; }
  void set_persistent_store(PersistentBitmapStore* store) { store_ = store; }
  // Adds the cache's entries to `items`, for the store at the end of the session (their pixels are valid until the next call into the
  // pipeline). False if memory ran out.
  [[nodiscard]] bool persistent_items(List<PersistentBitmapStore::Item>* items) const;
  // For the tests: the entries offered in the last Cache Import Offer.
  uint32_t offered_entries() const { return static_cast<uint32_t>(offered_.count()); }

  // The server confirmed a capability set: the pictures come here.
  bool active() const { return open_ && confirmed_version_ != 0; }
  uint32_t confirmed_version() const { return confirmed_version_; }
  uint32_t confirmed_flags() const { return confirmed_flags_; }
  // The output's size (ResetGraphics).
  uint32_t output_width() const { return output_width_; }
  uint32_t output_height() const { return output_height_; }
  uint32_t monitor_count() const { return monitor_count_; }
  // For the tests.
  uint32_t frames_decoded() const { return frames_decoded_; }
  uint32_t surface_count() const { return static_cast<uint32_t>(surfaces_.count()); }
  uint32_t cache_slots() const { return cache_slots_; }
  uint64_t cache_bytes_used() const { return cache_used_; }
  // The pixels of a surface (empty if there is none with that id).
  ArrayView<const uint32_t> surface_pixels(uint16_t id, uint32_t* width, uint32_t* height) const;

  // IDynamicChannelListener
  bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_created(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) override;
  void dvc_closed(DynamicChannels& channels, uint32_t channel_id) override;

 private:
  struct Surface;
  struct CacheEntry;
  bool fail(const char* why);
  bool unsupported(const char* why);
  bool codec_failed(gfx::Status status, const char* why);
  bool handle(uint16_t command, ConstByteView body);
  bool caps_confirm(ByteReader& r);
  bool reset_graphics(ByteReader& r);
  bool create_surface(ByteReader& r);
  bool delete_surface(ByteReader& r);
  bool map_surface(ByteReader& r);
  bool map_scaled_output(ByteReader& r);
  bool map_window(ByteReader& r, bool scaled);
  void unmap(Surface& surface);
  bool present_scaled(Surface& surface, RemoteFramebuffer& fb, const gfx::Rect& dirty);
  bool end_frame(ByteReader& r);
  bool wire_to_surface1(ByteReader& r);
  bool wire_to_surface2(ByteReader& r);
  bool delete_encoding_context(ByteReader& r);
  bool solid_fill(ByteReader& r);
  bool surface_to_surface(ByteReader& r);
  bool surface_to_cache(ByteReader& r);
  bool cache_to_surface(ByteReader& r);
  bool evict_cache_entry(ByteReader& r);
  bool cache_import_reply(ByteReader& r);
  bool send_pdu(uint16_t command, ConstByteView body);
  bool send_import_offer();
  Surface* find(uint16_t id);
  const Surface* find(uint16_t id) const;
  void touch(Surface& surface, const gfx::Rect& rect);   // marks a rectangle of the surface changed
  void present();                                         // the changed parts of the mapped surfaces to the output
  void forget();                                          // everything of the channel (it closed)

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  IGraphicsOutput& output_;
  IGraphicsWindows* windows_ = nullptr;
  PersistentBitmapStore* store_ = nullptr;
  List<uint32_t> offered_;   // the store's indices of the entries in the last Cache Import Offer
  DynamicChannels* channels_ = nullptr;
  uint32_t channel_ = 0;
  bool open_ = false;
  Rdp8Decompressor decompressor_;
  ByteBuffer message_;
  List<UniquePointer<Surface>> surfaces_;
  uint64_t surface_pixels_ = 0;
  List<UniquePointer<CacheEntry>> cache_;
  uint32_t cache_slots_ = 0;
  uint64_t cache_limit_ = 0, cache_used_ = 0;
  gfx::ClearDecoder clear_;
  RfxDecoder rfx_;
  List<uint32_t> scratch_;
  uint32_t confirmed_version_ = 0, confirmed_flags_ = 0;
  uint32_t output_width_ = 0, output_height_ = 0, monitor_count_ = 0;
  bool in_frame_ = false;
  uint32_t frame_id_ = 0, frames_decoded_ = 0;
};

}  // namespace network::remote::rdp
