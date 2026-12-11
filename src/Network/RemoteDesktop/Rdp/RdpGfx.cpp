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
#include "Desktop/RemoteScreenScaler.hpp"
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
    {GraphicsPipeline::kVersion107, GraphicsPipeline::kFlagSmallCache},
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
  enum class Mapping : uint8_t { None, Output, ScaledOutput, Window };
  Mapping mapping = Mapping::None;
  uint32_t origin_x = 0, origin_y = 0;
  // MapSurfaceToScaledOutput: the size on the output, the scaler and the scaled picture (target_width x target_height).
  uint32_t target_width = 0, target_height = 0;
  UniquePointer<desktop::RemoteScreenScaler> scaler;
  UniquePointer<List<uint32_t>> scaled;
  // MapSurfaceToWindow and MapSurfaceToScaledWindow: the window, its part of the surface (mapped_*) and its size on the desktop (target_*).
  uint64_t window_id = 0;
  uint32_t mapped_width = 0, mapped_height = 0;
  bool on_output() const { return mapping == Mapping::Output || mapping == Mapping::ScaledOutput; }
  gfx::Rect dirty;   // changed since the last present (empty when left == right)
  UniquePointer<gfx::AvcDecoder> avc;
  List<UniquePointer<Context>> contexts;
  gfx::Target target() { return gfx::Target{pixels.view(), width, height}; }
};

struct GraphicsPipeline::CacheEntry {
  explicit CacheEntry(allocators::IAllocator& allocator) : pixels(allocator) {}
  uint32_t width = 0, height = 0;
  List<uint32_t> pixels;
  uint64_t key = 0, stamp = 0;   // the server's cacheKey; the last use (for the persistent store)
};

GraphicsPipeline::GraphicsPipeline(allocators::IAllocator& allocator, IChannelHost& host, IGraphicsOutput& output)
    : allocator_(allocator), host_(host), output_(output), offered_(allocator), decompressor_(allocator), message_(allocator), surfaces_(allocator), cache_(allocator),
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
  for (UniquePointer<Surface>& s : surfaces_) unmap(*s);
  surfaces_.clear();
  offered_.clear();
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
    case kMapSurfaceToScaledOutput:
      ok = map_scaled_output(r);
      break;
    case kMapSurfaceToWindow:
    case kMapSurfaceToScaledWindow:
      if (!output_.graphics_windows()) [[unlikely]]
        return unsupported("the server mapped a graphics surface to a RemoteApp window, which this client does not offer");
      ok = map_window(r, command == kMapSurfaceToScaledWindow);
      break;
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
  return send_import_offer();
}

// RDPGFX_CACHE_IMPORT_OFFER_PDU (2.2.2.16): cacheEntriesCount, then an RDPGFX_CACHE_ENTRY_METADATA (cacheKey, bitmapLength) for each entry of
// the persistent store (3.3.5.16), the most recently used first: fewer than 5,462 of them, no more than the cache has slots, and no more bytes
// than it holds.
bool GraphicsPipeline::send_import_offer() {
  offered_.clear();
  List<uint32_t> kept(allocator_);
  if (store_ && (!store_->load() || !store_->list(PersistentBitmapStore::kGraphicsSpace, 32, &kept))) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  ByteBuffer body(allocator_);
  uint64_t bytes = 0;
  const uint32_t most = cache_slots_ < kMaxImportEntries ? cache_slots_ : kMaxImportEntries;
  bool ok = body.put16(0);
  for (uint32_t index : kept) {
    if (offered_.count() >= most) break;
    const PersistentBitmapStore::Entry& e = store_->entry(index);
    const uint64_t size = uint64_t{e.width} * e.height * 4;
    if (e.width > kMaxSide || e.height > kMaxSide || size > cache_limit_ - bytes) continue;
    bytes += size;
    ok = ok && body.put32(static_cast<uint32_t>(e.key)) && body.put32(static_cast<uint32_t>(e.key >> 32)) && body.put32(static_cast<uint32_t>(size)) &&
         offered_.push_back(index);
  }
  const uint32_t count = static_cast<uint32_t>(offered_.count());
  if (!ok || !body.patch8(0, static_cast<uint8_t>(count)) || !body.patch8(1, static_cast<uint8_t>(count >> 8))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send_pdu(kCacheImportOffer, body.view());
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
    if (s->on_output()) touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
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
    unmap(*surfaces_[i]);
    surface_pixels_ -= uint64_t{surfaces_[i]->width} * surfaces_[i]->height;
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
  unmap(*s);
  s->mapping = Surface::Mapping::Output;
  s->origin_x = x, s->origin_y = y;
  touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
  return true;
}

// RDPGFX_MAP_SURFACE_TO_SCALED_OUTPUT_PDU (2.2.2.22): surfaceId, reserved, outputOriginX, outputOriginY, targetWidth, targetHeight. The whole
// surface shows at the origin, scaled to the target size (3.3.5.22). The scaled picture counts against the surfaces' memory.
bool GraphicsPipeline::map_scaled_output(ByteReader& r) {
  const uint16_t id = r.le16();
  (void)r.le16();
  const uint32_t x = r.le32(), y = r.le32(), w = r.le32(), h = r.le32();
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || x > kMaxSide || y > kMaxSide || w == 0 || h == 0 || w > kMaxSide || h > kMaxSide) [[unlikely]]
    return fail("a graphics Map Surface To Scaled Output that is not valid");
  unmap(*s);
  const uint64_t pixels = uint64_t{w} * h;
  if (pixels > kMaxSurfacePixels - surface_pixels_) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, "the graphics surfaces are too large");
  s->scaler = UniquePointer<desktop::RemoteScreenScaler>::make(allocator_, allocator_);
  s->scaled = UniquePointer<List<uint32_t>>::make(allocator_, allocator_);
  if (!s->scaler || !s->scaled || !s->scaler->configure(s->width, s->height, w, h) || !s->scaled->resize(pixels)) [[unlikely]] {
    s->scaler = UniquePointer<desktop::RemoteScreenScaler>();
    s->scaled = UniquePointer<List<uint32_t>>();
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  }
  surface_pixels_ += pixels;
  s->mapping = Surface::Mapping::ScaledOutput;
  s->origin_x = x, s->origin_y = y, s->target_width = w, s->target_height = h;
  touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(s->width), static_cast<int32_t>(s->height)});
  return true;
}

// RDPGFX_MAP_SURFACE_TO_WINDOW_PDU (2.2.2.20): surfaceId, windowId (u64), mappedWidth, mappedHeight; RDPGFX_MAP_SURFACE_TO_SCALED_WINDOW_PDU
// (2.2.2.23) adds targetWidth and targetHeight. The mapped part lies within the surface.
bool GraphicsPipeline::map_window(ByteReader& r, bool scaled) {
  const uint16_t id = r.le16();
  const uint64_t window = r.le64();
  const uint32_t w = r.le32(), h = r.le32();
  const uint32_t tw = scaled ? r.le32() : w, th = scaled ? r.le32() : h;   // (unscaled: shown at the mapped size)
  Surface* s = find(id);
  if (!r.ok() || !r.at_end() || !s || w == 0 || h == 0 || w > s->width || h > s->height || tw == 0 || th == 0 || tw > kMaxSide || th > kMaxSide)
      [[unlikely]]
    return fail("a graphics Map Surface To Window that is not valid");
  unmap(*s);
  s->mapping = Surface::Mapping::Window;
  s->window_id = window, s->mapped_width = w, s->mapped_height = h, s->target_width = tw, s->target_height = th;
  touch(*s, gfx::Rect{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)});
  return true;
}

// The surface shows nowhere any longer (what it showed on the output stays there).
void GraphicsPipeline::unmap(Surface& s) {
  if (s.mapping == Surface::Mapping::Window) output_.graphics_window_unmapped(s.window_id);
  if (s.scaled) surface_pixels_ -= s.scaled->count();
  s.scaler = UniquePointer<desktop::RemoteScreenScaler>();
  s.scaled = UniquePointer<List<uint32_t>>();
  s.mapping = Surface::Mapping::None;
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
  // The surfaces of RemoteApp windows: their changed parts (within the mapped part) to the windows, before the output's lock is taken.
  for (UniquePointer<Surface>& sp : surfaces_) {
    Surface& s = *sp;
    if (s.mapping != Surface::Mapping::Window || s.dirty.left >= s.dirty.right) continue;
    gfx::Rect d = s.dirty;
    s.dirty = gfx::Rect();
    d.right = d.right < int32_t(s.mapped_width) ? d.right : int32_t(s.mapped_width);
    d.bottom = d.bottom < int32_t(s.mapped_height) ? d.bottom : int32_t(s.mapped_height);
    if (d.left >= d.right || d.top >= d.bottom) continue;
    if (!output_.graphics_window_update(s.window_id, s.pixels.view(), s.width, s.mapped_width, s.mapped_height, s.target_width, s.target_height, d)) [[unlikely]] {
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
      if (s.mapping == Surface::Mapping::None || s.mapping == Surface::Mapping::Window || d.left >= d.right) continue;
      if (s.mapping == Surface::Mapping::ScaledOutput) {
        any |= present_scaled(s, fb, d);
        continue;
      }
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

// The shown pixels a changed part of a scaled surface reaches, scaled again and put on the output (clipped to it, opaque).
bool GraphicsPipeline::present_scaled(Surface& s, RemoteFramebuffer& fb, const gfx::Rect& d) {
  const graphics::Rect2D area = s.scaler->affected(graphics::Rect2D{d.left, d.top, uint32_t(d.right - d.left), uint32_t(d.bottom - d.top)});
  if (area.width == 0 || area.height == 0) return false;
  ArrayView<uint32_t> scaled = s.scaled->view();
  if (!s.scaler->scale(s.pixels.view(), s.width, scaled, area)) [[unlikely]] return false;
  const int64_t left = int64_t{s.origin_x} + area.x, top = int64_t{s.origin_y} + area.y;
  const int64_t right_end = left + area.width, bottom_end = top + area.height;
  const int64_t right = right_end < int64_t{fb.width()} ? right_end : int64_t{fb.width()};
  const int64_t bottom = bottom_end < int64_t{fb.height()} ? bottom_end : int64_t{fb.height()};
  if (left >= right || top >= bottom) return false;
  const uint32_t n = static_cast<uint32_t>(right - left);
  for (int64_t y = top; y < bottom; ++y) {
    ArrayView<uint32_t> out = fb.span(static_cast<uint32_t>(left), static_cast<uint32_t>(y), n);
    ArrayView<const uint32_t> in = scaled.subview(static_cast<uint64_t>(y - s.origin_y) * s.target_width + uint32_t(area.x), n);
    for (uint32_t i = 0; i < n; ++i) out[i] = in[i] | 0xFF000000u;
  }
  fb.damage(static_cast<int32_t>(left), static_cast<int32_t>(top), n, static_cast<uint32_t>(bottom - top));
  return true;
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
  const uint64_t key = r.le64();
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
  fresh->key = key;
  fresh->stamp = store_ ? store_->next_stamp() : 0;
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
  CacheEntry* entry = cache_.view()[slot - 1u].get();
  if (!entry) [[unlikely]] return fail("a graphics Cache To Surface of an empty cache slot");
  if (store_) entry->stamp = store_->next_stamp();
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

// RDPGFX_CACHE_IMPORT_REPLY_PDU (2.2.2.17): importedEntriesCount (N: the first N entries offered were imported) and their cacheSlots. The
// pictures go from the store into those slots (3.3.5.17). A picture that no longer reads back from disk (the file changed since it was
// checked) leaves its slot empty: a Cache To Surface of it then ends the session rather than draw something else.
bool GraphicsPipeline::cache_import_reply(ByteReader& r) {
  const uint16_t count = r.le16();
  if (!r.ok() || count > offered_.count() || r.remaining() != uint64_t{count} * 2) [[unlikely]]
    return fail("a graphics Cache Import Reply for entries that were not offered");
  for (uint32_t i = 0; i < count; ++i) {
    const uint16_t slot = r.le16();
    if (slot == 0 || slot > cache_slots_) [[unlikely]] return fail("a graphics Cache Import Reply with a cache slot that is not valid");
    const PersistentBitmapStore::Entry& e = store_->entry(offered_[i]);
    const uint64_t bytes = uint64_t{e.width} * e.height * 4;
    UniquePointer<CacheEntry>& entry = cache_.view()[slot - 1u];
    const uint64_t freed = entry ? uint64_t{entry->width} * entry->height * 4 : 0;
    if (bytes > cache_limit_ - (cache_used_ - freed)) [[unlikely]] return fail("the server put more into the graphics cache than it holds");
    UniquePointer<CacheEntry> fresh = UniquePointer<CacheEntry>::make(allocator_, allocator_);
    if (!fresh || !fresh->pixels.resize(uint64_t{e.width} * e.height)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    fresh->width = e.width, fresh->height = e.height, fresh->key = e.key, fresh->stamp = e.stamp;
    cache_used_ -= freed;
    entry = UniquePointer<CacheEntry>();
    if (!store_->read(offered_[i], fresh->pixels.view())) [[unlikely]] continue;
    entry = util::move(fresh);
    cache_used_ += bytes;
  }
  offered_.clear();
  return true;
}

bool GraphicsPipeline::persistent_items(List<PersistentBitmapStore::Item>* items) const {
  for (const UniquePointer<CacheEntry>& e : cache_) {
    if (!e || e->width == 0 || e->height == 0) continue;
    PersistentBitmapStore::Item item;
    item.key = e->key, item.stamp = e->stamp, item.pixels = e->pixels.view(), item.width = e->width, item.height = e->height;
    item.space = PersistentBitmapStore::kGraphicsSpace, item.bpp = 32;
    if (!items->push_back(item)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::remote::rdp
