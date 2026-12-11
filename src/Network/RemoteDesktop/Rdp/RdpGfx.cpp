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

// The graphics pipeline (MS-RDPEGFX). See Rdp/RdpGfx.hpp.

#include "Network/RemoteDesktop/Rdp/RdpGfx.hpp"
#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kHeaderSize = 8;   // RDPGFX_HEADER: cmdId, flags, pduLength

// The capability sets this end advertises (version, flags; version 10.1's set is 16 reserved bytes).
struct CapabilitySet {
  uint32_t version, flags;
};
constexpr CapabilitySet kAdvertised[] = {
    {GraphicsPipeline::kVersion107, GraphicsPipeline::kFlagSmallCache | GraphicsPipeline::kFlagScaledMapDisable},
    {GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache},
    {GraphicsPipeline::kVersion105, GraphicsPipeline::kFlagSmallCache},
    {GraphicsPipeline::kVersion104, GraphicsPipeline::kFlagSmallCache},
    {GraphicsPipeline::kVersion103, 0},
    {GraphicsPipeline::kVersion102, GraphicsPipeline::kFlagSmallCache},
    {GraphicsPipeline::kVersion101, 0},
    {GraphicsPipeline::kVersion10, GraphicsPipeline::kFlagSmallCache},
    {GraphicsPipeline::kVersion81, GraphicsPipeline::kFlagSmallCache | GraphicsPipeline::kFlagAvc420Enabled},
    {GraphicsPipeline::kVersion8, GraphicsPipeline::kFlagSmallCache},
};

// RDPGFX_RECT16: left, top, right, bottom (right and bottom exclusive).
gfx::Rect read_rect16(ByteReader& r) {
  gfx::Rect rect;
  rect.left = r.le16();
  rect.top = r.le16();
  rect.right = r.le16();
  rect.bottom = r.le16();
  return rect;
}

}  // namespace

struct GraphicsPipeline::Surface {
  explicit Surface(allocators::IAllocator& allocator) : pixels(allocator), contexts(allocator) {}
  struct Context {
    uint32_t id = 0;
    UniquePointer<gfx::ProgressiveDecoder> decoder;
  };
  uint16_t id = 0;
  uint8_t format = kFormatXrgb;
  uint32_t width = 0, height = 0;
  List<uint32_t> pixels;
  bool mapped = false;
  uint32_t origin_x = 0, origin_y = 0;
  // RemoteApp: mapped to a remote window instead (its mapped part, shown at the target size)
  bool to_window = false;
  uint64_t window = 0;
  uint32_t mapped_width = 0, mapped_height = 0, target_width = 0, target_height = 0;
  gfx::Rect dirty;   // changed since the last present (empty when left == right)
  UniquePointer<gfx::AvcDecoder> avc;
  List<UniquePointer<Context>> contexts;
  gfx::Target target() { return gfx::Target{pixels.view(), width, height}; }
};

struct GraphicsPipeline::CacheEntry {
  explicit CacheEntry(allocators::IAllocator& allocator) : pixels(allocator) {}
  uint32_t width = 0, height = 0;
  List<uint32_t> pixels;
};

GraphicsPipeline::GraphicsPipeline(allocators::IAllocator& allocator, IChannelHost& host, IGraphicsOutput& output)
    : allocator_(allocator), host_(host), output_(output), decompressor_(allocator), message_(allocator), surfaces_(allocator), cache_(allocator),
      clear_(allocator), rfx_(allocator), scratch_(allocator) {}

GraphicsPipeline::~GraphicsPipeline() = default;

bool GraphicsPipeline::fail(const char* why) { return host_.channel_fail(SessionError::Protocol, why); }

bool GraphicsPipeline::unsupported(const char* why) { return host_.channel_fail(SessionError::Unsupported, why); }

bool GraphicsPipeline::codec_failed(gfx::Status status, const char* why) {
  return status == gfx::Status::OutOfMemory ? host_.channel_fail(SessionError::OutOfMemory, StringView()) : fail(why);
}

ArrayView<const uint32_t> GraphicsPipeline::surface_pixels(uint16_t id, uint32_t* width, uint32_t* height) const {
  const Surface* s = find(id);
  *width = s ? s->width : 0;
  *height = s ? s->height : 0;
  return s ? s->pixels.view() : ArrayView<const uint32_t>();
}

GraphicsPipeline::Surface* GraphicsPipeline::find(uint16_t id) {
  for (UniquePointer<Surface>& s : surfaces_)
    if (s->id == id) return s.get();
  return nullptr;
}

const GraphicsPipeline::Surface* GraphicsPipeline::find(uint16_t id) const {
  for (const UniquePointer<Surface>& s : surfaces_)
    if (s->id == id) return s.get();
  return nullptr;
}

void GraphicsPipeline::forget() {
  for (UniquePointer<Surface>& s : surfaces_)
    if (s->to_window) output_.graphics_window_unmapped(s->window);
  surfaces_.clear();
  surface_pixels_ = 0;
  cache_.clear();
  cache_used_ = 0;
  cache_slots_ = 0;
  confirmed_version_ = confirmed_flags_ = 0;
  in_frame_ = false;
  clear_.reset();
  rfx_.reset();
}

// --- the channel ---------------------------------------------------------------------------------------------------------------------------------

bool GraphicsPipeline::dvc_opened(DynamicChannels& channels, uint32_t channel_id) {
  if (open_) return false;   // (one graphics channel at a time)
  if (!decompressor_.initialize()) [[unlikely]] return false;
  decompressor_.reset();
  forget();
  channels_ = &channels;
  channel_ = channel_id;
  open_ = true;
  return true;
}

bool GraphicsPipeline::dvc_created(DynamicChannels& channels, uint32_t channel_id) {
  (void)channels;
  if (!open_ || channel_id != channel_) return true;
  // RDPGFX_CAPS_ADVERTISE_PDU (2.2.2.18): capsSetCount, then the RDPGFX_CAPSETs (version, capsDataLength, the flags or 10.1's reserved bytes).
  ByteBuffer body(allocator_);
  bool ok = body.put16(sizeof kAdvertised / sizeof kAdvertised[0]);
  for (const CapabilitySet& set : kAdvertised) {
    ok = ok && body.put32(set.version);
    if (set.version == kVersion101) ok = ok && body.put32(16) && body.put_zeros(16);
    else ok = ok && body.put32(4) && body.put32(set.flags);
  }
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send_pdu(kCapsAdvertise, body.view());
}

void GraphicsPipeline::dvc_closed(DynamicChannels& channels, uint32_t channel_id) {
  (void)channels;
  if (!open_ || channel_id != channel_) return;
  open_ = false;
  channels_ = nullptr;
  forget();
}

bool GraphicsPipeline::send_pdu(uint16_t command, ConstByteView body) {
  if (!channels_) return true;
  ByteBuffer pdu(allocator_);
  if (!pdu.put16(command) || !pdu.put16(0) || !pdu.put32(static_cast<uint32_t>(kHeaderSize + body.size())) || !pdu.append(body)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return channels_->send(channel_, pdu.view());
}

bool GraphicsPipeline::dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) {
  (void)channels;
  if (!open_ || channel_id != channel_) return true;
  message_.clear();
  switch (decompressor_.decompress_segmented(message, &message_, kMaxMessage)) {
    case Rdp8Status::Ok:
      break;
    case Rdp8Status::OutOfMemory:
      return host_.channel_fail(SessionError::OutOfMemory, StringView());
    default:
      return fail("a graphics pipeline message that does not decompress");
  }
  // One message holds one or more PDUs, each an RDPGFX_HEADER and its body.
  ByteReader r(message_.view());
  while (!r.at_end()) {
    const uint16_t command = r.le16();
    (void)r.le16();   // flags (none are defined)
    const uint32_t length = r.le32();
    if (!r.ok() || length < kHeaderSize || length - kHeaderSize > r.remaining()) [[unlikely]] return fail("a graphics pipeline PDU of the wrong length");
    if (!handle(command, r.take(length - kHeaderSize))) return false;
  }
  if (!in_frame_) present();   // (drawing outside a frame shows at once)
  return true;
}

bool GraphicsPipeline::handle(uint16_t command, ConstByteView body) {
  ByteReader r(body);
  if (confirmed_version_ == 0 && command != kCapsConfirm) [[unlikely]] return fail("a graphics pipeline PDU before the capabilities were confirmed");
  bool ok;
  switch (command) {
    case kCapsConfirm:
      ok = caps_confirm(r);
      break;
    case kResetGraphics:
      ok = reset_graphics(r);
      break;
    case kCreateSurface:
      ok = create_surface(r);
      break;
    case kDeleteSurface:
      ok = delete_surface(r);
      break;
    case kMapSurfaceToOutput:
      ok = map_surface(r);
      break;
    case kStartFrame: {   // RDPGFX_START_FRAME_PDU: timestamp, frameId
      (void)r.le32();
      const uint32_t id = r.le32();
      if (!r.ok() || in_frame_) [[unlikely]] return fail("a graphics frame that is not valid");
      in_frame_ = true;
      frame_id_ = id;
      ok = true;
      break;
    }
    case kEndFrame:
      ok = end_frame(r);
      break;
    case kWireToSurface1:
      ok = wire_to_surface1(r);
      break;
    case kWireToSurface2:
      ok = wire_to_surface2(r);
      break;
    case kDeleteEncodingContext:
      ok = delete_encoding_context(r);
      break;
    case kSolidFill:
      ok = solid_fill(r);
      break;
    case kSurfaceToSurface:
      ok = surface_to_surface(r);
      break;
    case kSurfaceToCache:
      ok = surface_to_cache(r);
      break;
    case kCacheToSurface:
      ok = cache_to_surface(r);
      break;
    case kEvictCacheEntry:
      ok = evict_cache_entry(r);
      break;
    case kCacheImportReply:
      ok = cache_import_reply(r);
      break;
    case kMapSurfaceToWindow:
    case kMapSurfaceToScaledWindow:
      if (!output_.graphics_windows()) [[unlikely]]
        return unsupported("the server mapped a graphics surface to a RemoteApp window, which this client does not offer");
      ok = map_surface_to_window(r, command == kMapSurfaceToScaledWindow);
      break;
    case kMapSurfaceToScaledOutput:
      return unsupported("the server mapped a graphics surface with scaling, which this client said it does not take");
    default:
      return fail("a graphics pipeline PDU of an unknown or client-only kind");
  }
  return ok;
}

// RDPGFX_CAPS_CONFIRM_PDU (2.2.2.19): one RDPGFX_CAPSET, which must be one of those advertised.
bool GraphicsPipeline::caps_confirm(ByteReader& r) {
  const uint32_t version = r.le32(), length = r.le32();
  const ConstByteView data = r.take(length);
  if (!r.ok() || !r.at_end()) [[unlikely]] return fail("a graphics Caps Confirm that is not valid");
  const CapabilitySet* set = nullptr;
  for (const CapabilitySet& s : kAdvertised)
    if (s.version == version) set = &s;
  if (!set || (version == kVersion101 ? length != 16 : length != 4)) [[unlikely]] return fail("the server confirmed graphics capabilities that were not offered");
  confirmed_version_ = version;
  confirmed_flags_ = version == kVersion101 ? 0 : (uint32_t{data[0]} | uint32_t{data[1]} << 8 | uint32_t{data[2]} << 16 | uint32_t{data[3]} << 24);
  const bool small = (confirmed_flags_ & kFlagSmallCache) != 0 && version != kVersion101 && version != kVersion103;
  cache_slots_ = small ? kSmallCacheSlots : kCacheSlots;
  cache_limit_ = small ? kSmallCacheBytes : kCacheBytes;
  cache_.clear();
  cache_used_ = 0;
  if (!cache_.resize(cache_slots_)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  // RDPGFX_CACHE_IMPORT_OFFER_PDU (2.2.2.16) with no entries: there is no persistent cache to offer.
  const uint8_t none[2] = {0, 0};
  return send_pdu(kCacheImportOffer, ConstByteView(none, 2));
}

// RDPGFX_RESET_GRAPHICS_PDU (2.2.2.14): width, height, monitorCount, the monitors (left, top, right, bottom, flags), padded to 340 bytes.
bool GraphicsPipeline::reset_graphics(ByteReader& r) {
  const uint32_t width = r.le32(), height = r.le32(), monitors = r.le32();
  if (!r.ok() || width == 0 || height == 0 || width > kMaxSide || height > kMaxSide || monitors > kMaxMonitors) [[unlikely]]
    return fail("a graphics Reset Graphics that is not valid");
  for (uint32_t i = 0; i < monitors; ++i) {
    const int32_t left = static_cast<int32_t>(r.le32()), top = static_cast<int32_t>(r.le32());
    const int32_t right = static_cast<int32_t>(r.le32()), bottom = static_cast<int32_t>(r.le32());
    (void)r.le32();   // flags (MONITOR_PRIMARY)
    if (right < left || bottom < top) [[unlikely]] return fail("a graphics Reset Graphics with a monitor that is not valid");
  }
  if (!r.ok() || r.position() + kHeaderSize > 340) [[unlikely]] return fail("a graphics Reset Graphics that is not valid");
  output_width_ = width, output_height_ = height, monitor_count_ = monitors;
  {
    RemoteFramebuffer& fb = output_.graphics_framebuffer();
    kernel::ScopedMutex lock(fb.mutex());
    if ((fb.width() != width || fb.height() != height) && !fb.resize(width, height)) [[unlikely]]
      return host_.channel_fail(SessionError::OutOfMemory, StringView());
  }
  // (the output is new: what the mapped surfaces hold goes on it again)
  for (UniquePointer<Surface>& s : surfaces_)
    if (s->mapped) touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
  clear_.reset();
  output_.graphics_changed();
  return true;
}

// RDPGFX_CREATE_SURFACE_PDU (2.2.2.9): surfaceId, width, height, pixelFormat.
bool GraphicsPipeline::create_surface(ByteReader& r) {
  const uint16_t id = r.le16(), width = r.le16(), height = r.le16();
  const uint8_t format = r.u8();
  if (!r.ok() || width == 0 || height == 0 || width > kMaxSide || height > kMaxSide || (format != kFormatXrgb && format != kFormatArgb) || find(id))
      [[unlikely]]
    return fail("a graphics Create Surface that is not valid");
  const uint64_t count = uint64_t{width} * height;
  if (count > kMaxSurfacePixels - surface_pixels_) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, "the graphics surfaces are too large");
  UniquePointer<Surface> s = UniquePointer<Surface>::make(allocator_, allocator_);
  if (!s || !s->pixels.resize(count)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  s->pixels.view().fill(0);
  s->id = id, s->width = width, s->height = height, s->format = format;
  if (!surfaces_.push_back(util::move(s))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  surface_pixels_ += count;
  return true;
}

// RDPGFX_DELETE_SURFACE_PDU (2.2.2.10): surfaceId. What it showed stays on the output.
bool GraphicsPipeline::delete_surface(ByteReader& r) {
  const uint16_t id = r.le16();
  if (!r.ok()) [[unlikely]] return fail("a graphics Delete Surface that is not valid");
  for (uint64_t i = 0; i < surfaces_.count(); ++i) {
    if (surfaces_[i]->id != id) continue;
    surface_pixels_ -= uint64_t{surfaces_[i]->width} * surfaces_[i]->height;
    if (surfaces_[i]->to_window) output_.graphics_window_unmapped(surfaces_[i]->window);
    (void)surfaces_.remove_at(i);
    return true;
  }
  return fail("a graphics Delete Surface of a surface that does not exist");
}

// RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU (2.2.2.15): surfaceId, reserved, outputOriginX, outputOriginY.
bool GraphicsPipeline::map_surface(ByteReader& r) {
  const uint16_t id = r.le16();
  (void)r.le16();
  const uint32_t x = r.le32(), y = r.le32();
  Surface* s = find(id);
  if (!r.ok() || !s || x > kMaxSide || y > kMaxSide) [[unlikely]] return fail("a graphics Map Surface To Output that is not valid");
  if (s->to_window) output_.graphics_window_unmapped(s->window);
  s->to_window = false;
  s->mapped = true;
  s->origin_x = x, s->origin_y = y;
  touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
  return true;
}

// RDPGFX_MAP_SURFACE_TO_WINDOW_PDU (2.2.2.20): surfaceId, windowId (64 bits), mappedWidth, mappedHeight; RDPGFX_MAP_SURFACE_TO_SCALED_WINDOW_PDU
// (2.2.2.23) adds targetWidth and targetHeight. The surface's top left mappedWidth x mappedHeight is the window's picture.
bool GraphicsPipeline::map_surface_to_window(ByteReader& r, bool scaled) {
  const uint16_t id = r.le16();
  const uint64_t window = r.le64();
  const uint32_t width = r.le32(), height = r.le32();
  const uint32_t target_width = scaled ? r.le32() : width, target_height = scaled ? r.le32() : height;
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || width == 0 || height == 0 || width > s->width || height > s->height || target_width == 0 || target_height == 0 ||
      target_width > kMaxSide || target_height > kMaxSide) [[unlikely]]
    return fail("a graphics Map Surface To Window that is not valid");
  if (s->to_window && s->window != window) output_.graphics_window_unmapped(s->window);
  s->mapped = false;
  s->to_window = true;
  s->window = window;
  s->mapped_width = width, s->mapped_height = height, s->target_width = target_width, s->target_height = target_height;
  touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
  return true;
}

// RDPGFX_END_FRAME_PDU (2.2.2.12): frameId. The frame is shown and acknowledged (RDPGFX_FRAME_ACKNOWLEDGE_PDU, 2.2.2.13: queueDepth,
// frameId, totalFramesDecoded).
bool GraphicsPipeline::end_frame(ByteReader& r) {
  const uint32_t id = r.le32();
  if (!r.ok() || !in_frame_ || id != frame_id_) [[unlikely]] return fail("a graphics End Frame without its Start Frame");
  in_frame_ = false;
  ++frames_decoded_;
  present();
  uint8_t body[12];
  ByteWriter w{ByteView(body, sizeof body)};
  w.le32(kQueueDepthUnavailable);
  w.le32(id);
  w.le32(frames_decoded_);
  return send_pdu(kFrameAcknowledge, w.written());
}

void GraphicsPipeline::touch(Surface& surface, const gfx::Rect& rect) {
  if (rect.left >= rect.right || rect.top >= rect.bottom) return;
  gfx::Rect& d = surface.dirty;
  if (d.left == d.right) {
    d = rect;
    return;
  }
  d.left = d.left < rect.left ? d.left : rect.left;
  d.top = d.top < rect.top ? d.top : rect.top;
  d.right = d.right > rect.right ? d.right : rect.right;
  d.bottom = d.bottom > rect.bottom ? d.bottom : rect.bottom;
}

void GraphicsPipeline::present() {
  bool any = false;
  // The surfaces of RemoteApp windows: their changed parts to the windows.
  for (UniquePointer<Surface>& sp : surfaces_) {
    Surface& s = *sp;
    if (!s.to_window || s.dirty.left >= s.dirty.right) continue;
    const gfx::Rect d = s.dirty;
    s.dirty = gfx::Rect();
    if (!output_.graphics_window_update(s.window, s.pixels.view(), s.width, s.mapped_width, s.mapped_height, s.target_width, s.target_height, d)) [[unlikely]] {
      (void)host_.channel_fail(SessionError::OutOfMemory, StringView());
      return;
    }
    any = true;
  }
  RemoteFramebuffer& fb = output_.graphics_framebuffer();
  {
    kernel::ScopedMutex lock(fb.mutex());
    for (UniquePointer<Surface>& sp : surfaces_) {
      Surface& s = *sp;
      const gfx::Rect d = s.dirty;
      s.dirty = gfx::Rect();
      if (!s.mapped || d.left >= d.right) continue;
      // The changed part, clipped to the output; the output is opaque.
      const int64_t left = int64_t{s.origin_x} + d.left, top = int64_t{s.origin_y} + d.top;
      const int64_t right = (int64_t{s.origin_x} + d.right) < int64_t{fb.width()} ? int64_t{s.origin_x} + d.right : int64_t{fb.width()};
      const int64_t bottom = (int64_t{s.origin_y} + d.bottom) < int64_t{fb.height()} ? int64_t{s.origin_y} + d.bottom : int64_t{fb.height()};
      if (left >= right || top >= bottom) continue;
      const uint32_t n = static_cast<uint32_t>(right - left);
      ArrayView<const uint32_t> pixels = s.pixels.view();
      for (int64_t y = top; y < bottom; ++y) {
        ArrayView<uint32_t> out = fb.span(static_cast<uint32_t>(left), static_cast<uint32_t>(y), n);
        ArrayView<const uint32_t> in = pixels.subview(static_cast<uint64_t>(y - s.origin_y) * s.width + static_cast<uint64_t>(left - s.origin_x), n);
        for (uint32_t i = 0; i < n; ++i) out[i] = in[i] | 0xFF000000u;
      }
      fb.damage(static_cast<int32_t>(left), static_cast<int32_t>(top), n, static_cast<uint32_t>(bottom - top));
      any = true;
    }
  }
  if (any) output_.graphics_changed();
}

// --- pictures ------------------------------------------------------------------------------------------------------------------------------------

// RDPGFX_WIRE_TO_SURFACE_PDU_1 (2.2.2.1): surfaceId, codecId, pixelFormat, destRect, bitmapDataLength, bitmapData.
bool GraphicsPipeline::wire_to_surface1(ByteReader& r) {
  const uint16_t id = r.le16(), codec = r.le16();
  const uint8_t format = r.u8();
  const gfx::Rect rect = read_rect16(r);
  const uint32_t length = r.le32();
  const ConstByteView data = r.take(length);
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || (format != kFormatXrgb && format != kFormatArgb)) [[unlikely]]
    return fail("a graphics Wire To Surface PDU that is not valid");
  if (!gfx::rect_inside(rect, s->width, s->height)) [[unlikely]] return fail("a graphics picture outside its surface");
  const uint32_t w = static_cast<uint32_t>(rect.right - rect.left), h = static_cast<uint32_t>(rect.bottom - rect.top);
  gfx::Target target = s->target();
  gfx::Rect drawn = rect;
  gfx::Status status = gfx::Status::Ok;
  switch (codec) {
    case kCodecUncompressed:
      status = gfx::decode_gfx_uncompressed(data, target, rect, format == kFormatArgb);
      break;
    case kCodecRemoteFx: {
      const RfxDecoder::Rect clip{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)};
      switch (rfx_.decode(data, target, rect.left, rect.top, clip, &drawn)) {
        case RfxDecoder::Status::Ok:
          break;
        case RfxDecoder::Status::OutOfMemory:
          status = gfx::Status::OutOfMemory;
          break;
        default:
          status = gfx::Status::Corrupt;
          break;
      }
      break;
    }
    case kCodecClear:
      if (w == 0 || h == 0) [[unlikely]] return fail("a ClearCodec picture of no size");
      status = clear_.decode(data, w, h, target, rect.left, rect.top);
      break;
    case kCodecPlanar: {
      if (w == 0 || h == 0) [[unlikely]] return fail("a planar picture of no size");
      scratch_.clear();
      if (!scratch_.resize(uint64_t{w} * h)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
      if (!decode_planar(data, w, h, scratch_.view(), allocator_, true)) {
        status = gfx::Status::Corrupt;
        break;
      }
      (void)gfx::put_pixels(target, rect.left, rect.top, w, h, scratch_.view(), w);
      break;
    }
    case kCodecAvc420:
    case kCodecAvc444:
    case kCodecAvc444v2:
      if (!s->avc) {
        s->avc = UniquePointer<gfx::AvcDecoder>::make(allocator_, allocator_);
        if (!s->avc) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
      }
      status = codec == kCodecAvc420 ? s->avc->decode_420(data, target, &drawn) : s->avc->decode_444(data, codec == kCodecAvc444v2, target, &drawn);
      break;
    case kCodecAlpha:
      status = gfx::decode_alpha(data, target, rect);
      break;
    default:
      return fail("a graphics picture in a codec this client did not offer");
  }
  if (status != gfx::Status::Ok) [[unlikely]] return codec_failed(status, "a graphics picture that does not decode");
  touch(*s, rect);
  touch(*s, drawn);
  return true;
}

// RDPGFX_WIRE_TO_SURFACE_PDU_2 (2.2.2.2): surfaceId, codecId (RemoteFX Progressive), codecContextId, pixelFormat, bitmapDataLength, bitmapData.
bool GraphicsPipeline::wire_to_surface2(ByteReader& r) {
  const uint16_t id = r.le16(), codec = r.le16();
  const uint32_t context_id = r.le32();
  const uint8_t format = r.u8();
  const uint32_t length = r.le32();
  const ConstByteView data = r.take(length);
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || codec != kCodecProgressive || (format != kFormatXrgb && format != kFormatArgb)) [[unlikely]]
    return fail("a graphics Wire To Surface 2 PDU that is not valid");
  Surface::Context* context = nullptr;
  for (UniquePointer<Surface::Context>& c : s->contexts)
    if (c->id == context_id) context = c.get();
  if (!context) {
    UniquePointer<Surface::Context> c = UniquePointer<Surface::Context>::make(allocator_);
    if (!c) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    c->id = context_id;
    c->decoder = UniquePointer<gfx::ProgressiveDecoder>::make(allocator_, allocator_);
    context = c.get();
    if (!c->decoder || !s->contexts.push_back(util::move(c))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  }
  gfx::Target target = s->target();
  gfx::Rect drawn;
  const gfx::Status status = context->decoder->decode(data, target, &drawn);
  if (status != gfx::Status::Ok) [[unlikely]] return codec_failed(status, "a RemoteFX Progressive picture that does not decode");
  touch(*s, drawn);
  return true;
}

// RDPGFX_DELETE_ENCODING_CONTEXT_PDU (2.2.2.3): surfaceId, codecContextId.
bool GraphicsPipeline::delete_encoding_context(ByteReader& r) {
  const uint16_t id = r.le16();
  const uint32_t context_id = r.le32();
  Surface* s = find(id);
  if (!r.ok() || !s) [[unlikely]] return fail("a graphics Delete Encoding Context that is not valid");
  for (uint64_t i = 0; i < s->contexts.count(); ++i)
    if (s->contexts[i]->id == context_id) {
      (void)s->contexts.remove_at(i);
      break;
    }
  return true;
}

// RDPGFX_SOLIDFILL_PDU (2.2.2.4): surfaceId, fillPixel (B, G, R, XA), fillRectCount, the RDPGFX_RECT16s (clipped to the surface).
bool GraphicsPipeline::solid_fill(ByteReader& r) {
  const uint16_t id = r.le16();
  const uint8_t b = r.u8(), g = r.u8(), red = r.u8(), a = r.u8();
  const uint16_t count = r.le16();
  Surface* s = find(id);
  if (!r.ok() || !s || r.remaining() != uint64_t{count} * 8) [[unlikely]] return fail("a graphics Solid Fill that is not valid");
  const uint32_t alpha = s->format == kFormatArgb ? a : 0xFFu;
  const uint32_t color = alpha << 24 | uint32_t{red} << 16 | uint32_t{g} << 8 | b;
  ArrayView<uint32_t> pixels = s->pixels.view();
  for (uint32_t i = 0; i < count; ++i) {
    gfx::Rect rect = read_rect16(r);
    rect.right = rect.right < int32_t(s->width) ? rect.right : int32_t(s->width);
    rect.bottom = rect.bottom < int32_t(s->height) ? rect.bottom : int32_t(s->height);
    if (rect.left >= rect.right || rect.top >= rect.bottom) continue;
    const uint32_t n = static_cast<uint32_t>(rect.right - rect.left);
    for (int32_t y = rect.top; y < rect.bottom; ++y) pixels.subview(uint64_t(y) * s->width + uint32_t(rect.left), n).fill(color);
    touch(*s, rect);
  }
  return true;
}

// RDPGFX_SURFACE_TO_SURFACE_PDU (2.2.2.5): surfaceIdSrc, surfaceIdDest, rectSrc, destPtsCount, the RDPGFX_POINT16s. Source and destination
// may be the same surface and overlap: the source is copied out first.
bool GraphicsPipeline::surface_to_surface(ByteReader& r) {
  const uint16_t from_id = r.le16(), to_id = r.le16();
  const gfx::Rect source = read_rect16(r);
  const uint16_t count = r.le16();
  Surface* from = find(from_id);
  Surface* to = find(to_id);
  if (!r.ok() || !from || !to || r.remaining() != uint64_t{count} * 4 || !gfx::rect_inside(source, from->width, from->height)) [[unlikely]]
    return fail("a graphics Surface To Surface that is not valid");
  const uint32_t w = static_cast<uint32_t>(source.right - source.left), h = static_cast<uint32_t>(source.bottom - source.top);
  scratch_.clear();
  if (!scratch_.resize(uint64_t{w} * h)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  (void)gfx::get_pixels(from->target(), source.left, source.top, w, h, scratch_.view());
  gfx::Target target = to->target();
  for (uint32_t i = 0; i < count; ++i) {
    const int32_t x = r.le16(), y = r.le16();
    const gfx::Rect rect{x, y, x + static_cast<int32_t>(w), y + static_cast<int32_t>(h)};
    if (!gfx::rect_inside(rect, to->width, to->height)) [[unlikely]] return fail("a graphics Surface To Surface outside its surface");
    (void)gfx::put_pixels(target, x, y, w, h, scratch_.view(), w);
    touch(*to, rect);
  }
  return true;
}

// RDPGFX_SURFACE_TO_CACHE_PDU (2.2.2.6): surfaceId, cacheKey, cacheSlot (1 to the slots), rectSrc.
bool GraphicsPipeline::surface_to_cache(ByteReader& r) {
  const uint16_t id = r.le16();
  (void)r.le64();   // cacheKey (for a persistent cache, which there is not)
  const uint16_t slot = r.le16();
  const gfx::Rect source = read_rect16(r);
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || slot == 0 || slot > cache_slots_ || !gfx::rect_inside(source, s->width, s->height)) [[unlikely]]
    return fail("a graphics Surface To Cache that is not valid");
  const uint32_t w = static_cast<uint32_t>(source.right - source.left), h = static_cast<uint32_t>(source.bottom - source.top);
  const uint64_t bytes = uint64_t{w} * h * 4;
  UniquePointer<CacheEntry>& entry = cache_.view()[slot - 1u];
  const uint64_t freed = entry ? uint64_t{entry->width} * entry->height * 4 : 0;
  if (bytes > cache_limit_ - (cache_used_ - freed)) [[unlikely]] return fail("the server put more into the graphics cache than it holds");
  UniquePointer<CacheEntry> fresh = UniquePointer<CacheEntry>::make(allocator_, allocator_);
  if (!fresh || !fresh->pixels.resize(uint64_t{w} * h)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  fresh->width = w, fresh->height = h;
  (void)gfx::get_pixels(s->target(), source.left, source.top, w, h, fresh->pixels.view());
  entry = util::move(fresh);
  cache_used_ = cache_used_ - freed + bytes;
  return true;
}

// RDPGFX_CACHE_TO_SURFACE_PDU (2.2.2.7): cacheSlot, surfaceId, destPtsCount, the RDPGFX_POINT16s.
bool GraphicsPipeline::cache_to_surface(ByteReader& r) {
  const uint16_t slot = r.le16(), id = r.le16(), count = r.le16();
  Surface* s = find(id);
  if (!r.ok() || !s || slot == 0 || slot > cache_slots_ || r.remaining() != uint64_t{count} * 4) [[unlikely]]
    return fail("a graphics Cache To Surface that is not valid");
  const CacheEntry* entry = cache_.view()[slot - 1u].get();
  if (!entry) [[unlikely]] return fail("a graphics Cache To Surface of an empty cache slot");
  gfx::Target target = s->target();
  for (uint32_t i = 0; i < count; ++i) {
    const int32_t x = r.le16(), y = r.le16();
    const gfx::Rect rect{x, y, x + static_cast<int32_t>(entry->width), y + static_cast<int32_t>(entry->height)};
    if (!gfx::rect_inside(rect, s->width, s->height)) [[unlikely]] return fail("a graphics Cache To Surface outside its surface");
    (void)gfx::put_pixels(target, x, y, entry->width, entry->height, entry->pixels.view(), entry->width);
    touch(*s, rect);
  }
  return true;
}

// RDPGFX_EVICT_CACHE_ENTRY_PDU (2.2.2.8): cacheSlot.
bool GraphicsPipeline::evict_cache_entry(ByteReader& r) {
  const uint16_t slot = r.le16();
  if (!r.ok() || !r.at_end() || slot == 0 || slot > cache_slots_) [[unlikely]] return fail("a graphics Evict Cache Entry that is not valid");
  UniquePointer<CacheEntry>& entry = cache_.view()[slot - 1u];
  if (entry) cache_used_ -= uint64_t{entry->width} * entry->height * 4;
  entry = UniquePointer<CacheEntry>();
  return true;
}

// RDPGFX_CACHE_IMPORT_REPLY_PDU (2.2.2.17): importedEntriesCount and a slot for each entry offered. The offer was empty, so is the reply.
bool GraphicsPipeline::cache_import_reply(ByteReader& r) {
  const uint16_t count = r.le16();
  if (!r.ok() || count != 0 || !r.at_end()) [[unlikely]] return fail("a graphics Cache Import Reply for entries that were not offered");
  return true;
}

}  // namespace network::remote::rdp
