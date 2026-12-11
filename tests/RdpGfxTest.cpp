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

// The graphics pipeline (MS-RDPEGFX, src/Network/RemoteDesktop/Rdp/RdpGfx.*) against a server end written here from the specification: the
// capability exchange, surfaces, frames and their acknowledgements, the solid fill, surface and cache copies, Reset Graphics, checked on the
// framebuffer; and each codec through a reference encoder written from the specification: ClearCodec (residual, bands with the V-bar and
// short V-bar caches mirrored here, uncompressed, RLEX and NSCodec subcodecs, glyphs), RemoteFX Progressive (first passes with the progressive
// quantization, upgrades through the SRL and RAW streams, coefficient differences, both inverse transforms, the latter against a reference
// written here), AVC420 and AVC444 versions 1 and 2 (the pictures coded by the software H.264 encoder, the expected pictures reconstructed
// from its reconstructions as 3.3.8.3 says), alpha, planar, uncompressed and RemoteFX; then every PDU and every codec stream cut short and
// with bits flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "Hardware/VideoCodec/Software/H264Encoder.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGfx.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "RdpRfxReference.hpp"

using namespace network::remote;
using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;
using Pixels = std::vector<uint32_t>;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    const uint64_t align = alignment < 16 ? 16 : alignment;
    return aligned_alloc(align, (size + align - 1) / align * align);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void le64(Bytes& v, uint64_t x) { le32(v, uint32_t(x)), le32(v, uint32_t(x >> 32)); }
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }
uint32_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t get32(const uint8_t* p) { return get16(p) | (get16(p + 2) << 16); }
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
void bgr(Bytes& v, uint32_t p) { v.push_back(uint8_t(p)), v.push_back(uint8_t(p >> 8)), v.push_back(uint8_t(p >> 16)); }

struct Xorshift {
  uint64_t s;
  explicit Xorshift(uint64_t seed) : s(seed | 1) {}
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return uint32_t(s);
  }
};

template <class F>
void damage(const Bytes& m, uint32_t flips, uint64_t seed, F&& feed) {
  for (size_t n = 0; n < m.size(); ++n) feed(Bytes(m.begin(), m.begin() + long(n)), true);
  Xorshift r(seed);
  for (uint32_t i = 0; i < flips && !m.empty(); ++i) {
    Bytes copy = m;
    const uint32_t bit = r.next() % uint32_t(m.size() * 8);
    copy[bit / 8] ^= uint8_t(1u << (bit % 8));
    feed(copy, false);
  }
}

// --- the server end ------------------------------------------------------------------------------------------------------------------------------

struct FakeHost final : IChannelHost {
  explicit FakeHost(TestAllocator& a) : a(a) {}
  TestAllocator& a;
  std::vector<Bytes> sent;   // drdynvc PDUs
  SessionError error = SessionError::None;
  std::string failure;
  allocators::IAllocator& channel_allocator() override { return a; }
  bool send_channel(uint16_t, ConstByteView message) override {
    sent.emplace_back(message.data(), message.data() + message.size());
    return true;
  }
  uint64_t channel_now_ms() override { return 1000; }
  bool channel_fail(SessionError e, StringView detail) override {
    if (error == SessionError::None) error = e, failure.assign(detail.data(), detail.size());
    return false;
  }
};

struct Output final : IGraphicsOutput {
  explicit Output(TestAllocator& a) : fb(a) {}
  RemoteFramebuffer fb;
  int changes = 0;
  RemoteFramebuffer& graphics_framebuffer() override { return fb; }
  void graphics_changed() override { ++changes; }
  uint32_t at(uint32_t x, uint32_t y) const { return fb.span(x, y, 1)[0]; }
  // RemoteApp's windows (graphics_window_update(), as Rdp/RdpRail.hpp's model takes them): off unless a test turns them on.
  struct WindowUpdate {
    uint64_t window;
    uint32_t w, h, tw, th;
    std::array<int32_t, 4> dirty;
    uint32_t first;   // the first changed pixel
  };
  bool windows = false;
  std::vector<WindowUpdate> window_updates;
  std::vector<uint64_t> unmapped;
  bool graphics_windows() override { return windows; }
  bool graphics_window_update(uint64_t window, ArrayView<const uint32_t> pixels, uint32_t pitch, uint32_t w, uint32_t h, uint32_t tw, uint32_t th,
                              const gfx::Rect& d) override {
    window_updates.push_back({window, w, h, tw, th, {d.left, d.top, d.right, d.bottom}, pixels[uint64_t(d.top) * pitch + uint32_t(d.left)]});
    return true;
  }
  void graphics_window_unmapped(uint64_t window) override { unmapped.push_back(window); }
};

Bytes pdu(uint16_t command, const Bytes& body) {
  Bytes m;
  le16(m, command), le16(m, 0), le32(m, uint32_t(8 + body.size()));
  add(m, body);
  return m;
}
Bytes caps_confirm(uint32_t version, uint32_t flags) {
  Bytes b;
  le32(b, version), le32(b, 4), le32(b, flags);
  return pdu(GraphicsPipeline::kCapsConfirm, b);
}
Bytes reset_graphics(uint32_t w, uint32_t h, uint32_t monitors = 1) {
  Bytes b;
  le32(b, w), le32(b, h), le32(b, monitors);
  for (uint32_t i = 0; i < monitors; ++i) le32(b, 0), le32(b, 0), le32(b, w - 1), le32(b, h - 1), le32(b, i == 0);
  b.resize(340 - 8, 0);
  return pdu(GraphicsPipeline::kResetGraphics, b);
}
Bytes create_surface(uint16_t id, uint16_t w, uint16_t h, uint8_t format = GraphicsPipeline::kFormatXrgb) {
  Bytes b;
  le16(b, id), le16(b, w), le16(b, h), b.push_back(format);
  return pdu(GraphicsPipeline::kCreateSurface, b);
}
Bytes delete_surface(uint16_t id) {
  Bytes b;
  le16(b, id);
  return pdu(GraphicsPipeline::kDeleteSurface, b);
}
Bytes map_surface(uint16_t id, uint32_t x, uint32_t y) {
  Bytes b;
  le16(b, id), le16(b, 0), le32(b, x), le32(b, y);
  return pdu(GraphicsPipeline::kMapSurfaceToOutput, b);
}
Bytes start_frame(uint32_t id) {
  Bytes b;
  le32(b, 12345), le32(b, id);
  return pdu(GraphicsPipeline::kStartFrame, b);
}
Bytes end_frame(uint32_t id) {
  Bytes b;
  le32(b, id);
  return pdu(GraphicsPipeline::kEndFrame, b);
}
struct R16 {
  uint16_t l, t, r, b;
};
void rect16(Bytes& v, R16 r) { le16(v, r.l), le16(v, r.t), le16(v, r.r), le16(v, r.b); }
Bytes solid_fill(uint16_t id, uint32_t argb, std::vector<R16> rects) {
  Bytes b;
  le16(b, id), le32(b, argb), le16(b, uint32_t(rects.size()));
  for (R16 r : rects) rect16(b, r);
  return pdu(GraphicsPipeline::kSolidFill, b);
}
Bytes surface_to_surface(uint16_t from, uint16_t to, R16 src, std::vector<std::pair<uint16_t, uint16_t>> points) {
  Bytes b;
  le16(b, from), le16(b, to), rect16(b, src), le16(b, uint32_t(points.size()));
  for (auto p : points) le16(b, p.first), le16(b, p.second);
  return pdu(GraphicsPipeline::kSurfaceToSurface, b);
}
Bytes surface_to_cache(uint16_t id, uint16_t slot, R16 src) {
  Bytes b;
  le16(b, id), le64(b, 0x1122334455667788ull), le16(b, slot), rect16(b, src);
  return pdu(GraphicsPipeline::kSurfaceToCache, b);
}
Bytes cache_to_surface(uint16_t slot, uint16_t id, std::vector<std::pair<uint16_t, uint16_t>> points) {
  Bytes b;
  le16(b, slot), le16(b, id), le16(b, uint32_t(points.size()));
  for (auto p : points) le16(b, p.first), le16(b, p.second);
  return pdu(GraphicsPipeline::kCacheToSurface, b);
}
Bytes evict(uint16_t slot) {
  Bytes b;
  le16(b, slot);
  return pdu(GraphicsPipeline::kEvictCacheEntry, b);
}
Bytes wire1(uint16_t id, uint16_t codec, R16 r, const Bytes& data, uint8_t format = GraphicsPipeline::kFormatXrgb) {
  Bytes b;
  le16(b, id), le16(b, codec), b.push_back(format), rect16(b, r), le32(b, uint32_t(data.size()));
  add(b, data);
  return pdu(GraphicsPipeline::kWireToSurface1, b);
}
Bytes wire2(uint16_t id, uint32_t context, const Bytes& data) {
  Bytes b;
  le16(b, id), le16(b, GraphicsPipeline::kCodecProgressive), le32(b, context), b.push_back(GraphicsPipeline::kFormatXrgb), le32(b, uint32_t(data.size()));
  add(b, data);
  return pdu(GraphicsPipeline::kWireToSurface2, b);
}

// A dynamic channel end with the graphics pipeline on channel 7.
struct Rig {
  static constexpr uint32_t kId = 7;
  explicit Rig(TestAllocator& a, bool confirm = true) : host(a), out(a), gfx(a, host, out), dyn(a, host) {
    CHECK(dyn.initialize());
    CHECK(dyn.add_listener(GraphicsPipeline::kName, gfx));
    dyn.channel_joined(1004);
    const Bytes caps = {0x50, 0x00, 0x03, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(dyn.channel_message(view(caps)));
    Bytes create = {0x10, uint8_t(kId)};
    for (char c : std::string(GraphicsPipeline::kName)) create.push_back(uint8_t(c));
    create.push_back(0);
    CHECK(dyn.channel_message(view(create)));
    if (confirm) CHECK(send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache)));
  }
  FakeHost host;
  Output out;
  GraphicsPipeline gfx;   // (before the channels: they tell it of the channel closing when they go)
  DynamicChannels dyn;
  // PDUs in one RDP_SEGMENTED_DATA (one segment, not compressed) in one DVC Data PDU. True if the session goes on.
  bool send(const Bytes& pdus) {
    Bytes m = {0x30, uint8_t(kId), 0xE0, 0x04};
    add(m, pdus);
    return send_raw(m);
  }
  bool send_raw(const Bytes& m) { return dyn.channel_message(view(m)) && host.error == SessionError::None; }
  // The graphics PDUs this end sent (cmdId, body).
  std::vector<std::pair<uint16_t, Bytes>> sent() const {
    std::vector<std::pair<uint16_t, Bytes>> out;
    for (const Bytes& m : host.sent) {
      if (m.size() < 2 || (m[0] >> 4) != 3 || m[1] != kId) continue;
      for (size_t at = 2; at + 8 <= m.size();) {
        const uint32_t length = get32(&m[at + 4]);
        if (length < 8 || at + length > m.size()) break;
        out.emplace_back(uint16_t(get16(&m[at])), Bytes(m.begin() + long(at + 8), m.begin() + long(at + length)));
        at += length;
      }
    }
    return out;
  }
  uint32_t pixel(uint16_t surface, uint32_t x, uint32_t y) const {
    uint32_t w = 0, h = 0;
    ArrayView<const uint32_t> p = gfx.surface_pixels(surface, &w, &h);
    return x < w && y < h ? p[uint64_t(y) * w + x] : 0xDEADBEEF;
  }
  bool surface_is(uint16_t surface, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, const Pixels& expected, uint32_t mask = 0xFFFFFFFF) const {
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x)
        if ((pixel(surface, x0 + x, y0 + y) & mask) != (expected[size_t(y) * w + x] & mask)) {
          printf("  surface %u (%u, %u): %08x, expected %08x\n", surface, x0 + x, y0 + y, pixel(surface, x0 + x, y0 + y), expected[size_t(y) * w + x]);
          return false;
        }
    return true;
  }
};

Pixels pattern(uint32_t w, uint32_t h, uint32_t seed) {
  Pixels p(size_t(w) * h);
  Xorshift r(seed);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) p[size_t(y) * w + x] = 0xFF000000u | (((x * 7 + seed) & 0xFF) << 16) | (((y * 5) & 0xFF) << 8) | (r.next() & 0x3F);
  return p;
}

// --- the PDU flow ----------------------------------------------------------------------------------------------------------------------------------

void test_flow() {
  TestAllocator a;
  {
    Rig rig(a, false);
    // The capabilities advertised as soon as the channel opened: ten sets, newest first, with the flags this end means.
    auto sent = rig.sent();
    CHECK(sent.size() == 1 && sent[0].first == GraphicsPipeline::kCapsAdvertise);
    if (!sent.empty()) {
      const Bytes& b = sent[0].second;
      CHECK(get16(&b[0]) == 10);
      std::map<uint32_t, uint32_t> sets;
      for (size_t at = 2; at + 8 <= b.size();) {
        const uint32_t version = get32(&b[at]), length = get32(&b[at + 4]);
        sets[version] = length == 4 ? get32(&b[at + 8]) : 0xFFFFFFFF;
        CHECK(length == (version == GraphicsPipeline::kVersion101 ? 16u : 4u));
        at += 8 + length;
      }
      CHECK(sets.size() == 10);
      CHECK(sets[GraphicsPipeline::kVersion8] == GraphicsPipeline::kFlagSmallCache);
      CHECK(sets[GraphicsPipeline::kVersion81] == (GraphicsPipeline::kFlagSmallCache | GraphicsPipeline::kFlagAvc420Enabled));
      CHECK(sets[GraphicsPipeline::kVersion107] == GraphicsPipeline::kFlagSmallCache);   // (scaled mapping is offered: no SCALEDMAP_DISABLE)
      for (auto& [version, flags] : sets) CHECK(flags == 0xFFFFFFFF || !(flags & GraphicsPipeline::kFlagAvcDisabled));
    }
    // A PDU before the confirmation, then a confirmation of a version not offered, end it.
    CHECK(!rig.send(create_surface(1, 8, 8)));
    CHECK(rig.host.error == SessionError::Protocol);
  }
  {
    Rig rig(a, false);
    CHECK(!rig.send(caps_confirm(0x000A0601, 0)));
  }
  {
    Rig rig(a);
    CHECK(rig.gfx.active() && rig.gfx.confirmed_version() == GraphicsPipeline::kVersion106 && rig.gfx.cache_slots() == 1024);
    auto sent = rig.sent();
    CHECK(sent.size() == 2 && sent[1].first == GraphicsPipeline::kCacheImportOffer && sent[1].second == Bytes({0, 0}));
    Bytes reply;
    le16(reply, 0);
    CHECK(rig.send(pdu(GraphicsPipeline::kCacheImportReply, reply)));
    // Reset Graphics sizes the output; a surface mapped at (16, 8); a frame with a fill.
    CHECK(rig.send(reset_graphics(320, 200)));
    CHECK(rig.out.fb.width() == 320 && rig.out.fb.height() == 200 && rig.gfx.output_width() == 320 && rig.gfx.monitor_count() == 1);
    CHECK(rig.send(create_surface(1, 100, 60)));
    Bytes msg = map_surface(1, 16, 8);
    add(msg, start_frame(41));
    add(msg, solid_fill(1, 0x00112233, {{0, 0, 100, 60}}));
    add(msg, solid_fill(1, 0x00FF0000, {{10, 10, 20, 15}, {90, 50, 200, 200}}));   // (the second clipped to the surface)
    CHECK(rig.send(msg));
    CHECK(rig.out.at(16, 8) == 0xFF000000u);   // (nothing shown before the frame ends)
    CHECK(rig.send(end_frame(41)));
    CHECK(rig.out.at(16, 8) == 0xFF112233u && rig.out.at(16 + 10, 8 + 10) == 0xFFFF0000u && rig.out.at(16 + 99, 8 + 59) == 0xFFFF0000u);
    CHECK(rig.out.at(15, 8) == 0xFF000000u && rig.out.at(16 + 100, 8) == 0xFF000000u);
    sent = rig.sent();
    CHECK(sent.back().first == GraphicsPipeline::kFrameAcknowledge && sent.back().second.size() == 12);
    if (sent.back().second.size() == 12) {
      const Bytes& ack = sent.back().second;
      CHECK(get32(&ack[0]) == GraphicsPipeline::kQueueDepthUnavailable && get32(&ack[4]) == 41 && get32(&ack[8]) == 1);
    }
    // Surface to surface, overlapping within one surface: the source as it was before the copy.
    Pixels before(100 * 60);
    for (uint32_t y = 0; y < 60; ++y)
      for (uint32_t x = 0; x < 100; ++x) before[y * 100 + x] = rig.pixel(1, x, y);
    msg = start_frame(42);
    add(msg, surface_to_surface(1, 1, {5, 5, 25, 20}, {{8, 9}, {70, 40}}));
    add(msg, end_frame(42));
    CHECK(rig.send(msg));
    bool same = true;
    for (uint32_t y = 0; y < 15; ++y)
      for (uint32_t x = 0; x < 20; ++x)
        same &= rig.pixel(1, 8 + x, 9 + y) == before[(5 + y) * 100 + 5 + x] && rig.pixel(1, 70 + x, 40 + y) == before[(5 + y) * 100 + 5 + x];
    CHECK(same);
    CHECK(rig.out.at(16 + 8 + 5, 8 + 9 + 3) == (before[8 * 100 + 10] | 0xFF000000u));
    // A second surface; the cache: one stored, drawn twice into the other, evicted, then drawn again (an error).
    CHECK(rig.send(create_surface(2, 40, 30, GraphicsPipeline::kFormatArgb)));
    msg = start_frame(43);
    add(msg, surface_to_cache(1, 3, {0, 0, 30, 20}));
    add(msg, cache_to_surface(3, 2, {{0, 0}, {10, 10}}));
    add(msg, end_frame(43));
    CHECK(rig.send(msg));
    CHECK(rig.gfx.cache_bytes_used() == 30 * 20 * 4);
    same = true;
    for (uint32_t y = 0; y < 20; ++y)
      for (uint32_t x = 0; x < 30; ++x) same &= rig.pixel(2, 10 + x, 10 + y) == rig.pixel(1, x, y);
    CHECK(same && rig.pixel(2, 0, 0) == rig.pixel(1, 0, 0));
    CHECK(rig.send(evict(3)) && rig.gfx.cache_bytes_used() == 0);
    CHECK(!rig.send(cache_to_surface(3, 2, {{0, 0}})));
  }
  {
    // A cache slot beyond the small cache's, a copy outside its surface, an unmapped surface, deletes, a resize.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(5, 32, 32)));
    CHECK(!rig.send(surface_to_cache(5, 1025, {0, 0, 4, 4})));
  }
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(5, 32, 32)));
    CHECK(!rig.send(cache_to_surface(0, 5, {})));
  }
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(5, 32, 32)));
    CHECK(!rig.send(surface_to_surface(5, 5, {0, 0, 8, 8}, {{30, 0}})));
  }
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(5, 32, 32)));
    CHECK(!rig.send(create_surface(5, 8, 8)));   // (the id is taken)
  }
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(5, 32, 32)));
    CHECK(rig.send(solid_fill(5, 0x00FFFFFF, {{0, 0, 32, 32}})));   // (outside a frame: shown at once, but not mapped)
    CHECK(rig.out.at(0, 0) == 0xFF000000u);
    CHECK(rig.send(map_surface(5, 0, 0)) && rig.out.at(31, 31) == 0xFFFFFFFFu);
    CHECK(rig.send(delete_surface(5)) && rig.gfx.surface_count() == 0 && rig.out.at(31, 31) == 0xFFFFFFFFu);
    CHECK(rig.send(reset_graphics(800, 600, 2)) && rig.out.fb.width() == 800 && rig.gfx.monitor_count() == 2);
    CHECK(!rig.send(delete_surface(5)));
  }
  {
    // Frames: an End Frame of another id; the unsupported mappings.
    Rig rig(a);
    CHECK(rig.send(start_frame(1)));
    CHECK(!rig.send(end_frame(2)));
  }
  {
    // A surface mapped to a window with no RemoteApp windows to put it in.
    Rig rig(a);
    Bytes b;
    le16(b, 1), le64(b, 42), le32(b, 8), le32(b, 8);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 8, 8)));
    CHECK(!rig.send(pdu(GraphicsPipeline::kMapSurfaceToWindow, b)) && rig.host.error == SessionError::Unsupported);
  }
  {
    Rig rig(a);
    CHECK(!rig.send(pdu(GraphicsPipeline::kFrameAcknowledge, Bytes(12, 0))));   // (a client PDU)
  }
  {
    // Many frames: the total in the acknowledgement counts them; the session's channel closing forgets the surfaces.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 8, 8)));
    for (uint32_t i = 0; i < 5; ++i) CHECK(rig.send(start_frame(100 + i)) && rig.send(end_frame(100 + i)));
    CHECK(rig.gfx.frames_decoded() == 5 && get32(&rig.sent().back().second[8]) == 5);
    const Bytes close = {0x40, uint8_t(Rig::kId)};
    CHECK(rig.send_raw(close) && !rig.gfx.active() && rig.gfx.surface_count() == 0);
  }
  CHECK(a.live == 0);
}

// --- uncompressed, planar, alpha, RemoteFX ---------------------------------------------------------------------------------------------------------

Bytes raw_pixels(const Pixels& p) {
  Bytes b;
  for (uint32_t v : p) le32(b, v);
  return b;
}

// Planar (MS-RDPEGDI 2.2.2.5.1), raw planes with an alpha plane, the graphics pipeline's top-down order.
Bytes planar_raw(const Pixels& p) {
  Bytes b = {0x00};
  for (int shift : {24, 16, 8, 0})
    for (uint32_t v : p) b.push_back(uint8_t(v >> shift));
  b.push_back(0);   // (the pad byte after raw planes)
  return b;
}

void test_simple_codecs() {
  TestAllocator a;
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(128, 128)) && rig.send(create_surface(1, 64, 64)) && rig.send(create_surface(2, 64, 64, GraphicsPipeline::kFormatArgb)));
    CHECK(rig.send(map_surface(1, 0, 0)));
    const Pixels p = pattern(20, 10, 3);
    Pixels with_alpha = p;
    for (size_t i = 0; i < p.size(); ++i) with_alpha[i] = (p[i] & 0x00FFFFFF) | uint32_t((i * 13) & 0xFF) << 24;
    // Uncompressed: XRGB is opaque whatever the fourth byte, ARGB keeps it.
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecUncompressed, {3, 4, 23, 14}, raw_pixels(with_alpha))));
    CHECK(rig.surface_is(1, 3, 4, 20, 10, p));
    CHECK(rig.out.at(3, 4) == p[0] && rig.out.at(22, 13) == p.back());
    CHECK(rig.send(wire1(2, GraphicsPipeline::kCodecUncompressed, {0, 0, 20, 10}, raw_pixels(with_alpha), GraphicsPipeline::kFormatArgb)));
    CHECK(rig.surface_is(2, 0, 0, 20, 10, with_alpha));
    // Planar, top-down.
    CHECK(rig.send(wire1(2, GraphicsPipeline::kCodecPlanar, {30, 40, 50, 50}, planar_raw(with_alpha), GraphicsPipeline::kFormatArgb)));
    CHECK(rig.surface_is(2, 30, 40, 20, 10, with_alpha));
    // Alpha: raw, then run-length coded over a 10 x 4 rectangle.
    Bytes alpha = {0x4C, 0x41, 0x00, 0x00};
    for (uint32_t i = 0; i < 200; ++i) alpha.push_back(uint8_t(255 - i));
    CHECK(rig.send(wire1(2, GraphicsPipeline::kCodecAlpha, {0, 0, 20, 10}, alpha, GraphicsPipeline::kFormatArgb)));
    Pixels expected = with_alpha;
    for (size_t i = 0; i < expected.size(); ++i) expected[i] = (expected[i] & 0x00FFFFFF) | uint32_t(255 - i) << 24;
    CHECK(rig.surface_is(2, 0, 0, 20, 10, expected));
    Bytes rle = {0x4C, 0x41, 0x01, 0x00};
    rle.push_back(0x10), rle.push_back(5);                                        // 5 of 0x10
    rle.push_back(0x20), rle.push_back(0xFF), le16(rle, 300);                     // (too many: refused below)
    {
      Bytes good = {0x4C, 0x41, 0x01, 0x00, 0x10, 5, 0x20, 0xFF};
      le16(good, 35);   // 5 + 35 = 40 = 10 x 4
      CHECK(rig.send(wire1(2, GraphicsPipeline::kCodecAlpha, {40, 0, 50, 4}, good, GraphicsPipeline::kFormatArgb)));
      CHECK((rig.pixel(2, 44, 0) >> 24) == 0x10 && (rig.pixel(2, 45, 0) >> 24) == 0x20 && (rig.pixel(2, 49, 3) >> 24) == 0x20);
    }
    CHECK(!rig.send(wire1(2, GraphicsPipeline::kCodecAlpha, {40, 0, 50, 4}, rle, GraphicsPipeline::kFormatArgb)));
  }
  {
    // A picture beyond its surface, a codec not offered, progressive in Wire To Surface 1.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(128, 128)) && rig.send(create_surface(1, 64, 64)));
    CHECK(!rig.send(wire1(1, GraphicsPipeline::kCodecUncompressed, {60, 0, 70, 1}, Bytes(40, 0))));
  }
  {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(128, 128)) && rig.send(create_surface(1, 64, 64)));
    CHECK(!rig.send(wire1(1, GraphicsPipeline::kCodecProgressive, {0, 0, 1, 1}, Bytes(4, 0))));
  }
  {
    // RemoteFX: placed at the destination's top left, as a decoder of its own draws it.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(256, 256)) && rig.send(create_surface(1, 200, 150)));
    Pixels pic(128 * 64);
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 128; ++x) pic[y * 128 + x] = 0xFF000000u | (x * 2) << 16 | (y * 4) << 8 | ((x + y) & 0xFF);
    const Bytes stream = rfxref::encode_picture(pic, 128, 64, {{0, 0, 100, 50}}, false, true);
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecRemoteFx, {40, 30, 168, 94}, stream)));
    RfxDecoder reference(a);
    std::vector<uint32_t> mine(128 * 64, 0);
    RfxDecoder::Target t{ArrayView<uint32_t>(mine.data(), mine.size()), 128, 64};
    RfxDecoder::Rect drawn;
    CHECK(reference.decode(view(stream), t, 0, 0, RfxDecoder::Rect{0, 0, 128, 64}, &drawn) == RfxDecoder::Status::Ok);
    bool same = true;
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 128; ++x) same &= rig.pixel(1, 40 + x, 30 + y) == (x < 100 && y < 50 ? mine[y * 128 + x] : 0u);
    CHECK(same);
  }
  CHECK(a.live == 0);
}

// --- ClearCodec reference encoder (MS-RDPEGFX 2.2.4.1) ----------------------------------------------------------------------------------------

struct ClearEncoder {
  // The decoder's caches as 2.2.4.1.1.2 fills them, mirrored: content to slot, and slot to content.
  std::vector<Pixels> vbars = std::vector<Pixels>(32768), shorts = std::vector<Pixels>(16384);
  std::vector<bool> short_set = std::vector<bool>(16384);
  std::map<Pixels, uint32_t> vbar_slot, short_slot;
  uint32_t vcur = 0, scur = 0;
  uint8_t sequence = 0;
  uint32_t hits = 0, short_hits = 0, misses = 0;

  struct Band {
    uint16_t x0, x1, y0, y1;   // inclusive
  };
  struct Sub {
    uint16_t x, y, w, h;
    uint8_t id;
  };

  static void run(Bytes& v, uint32_t n) {
    if (n < 0xFF) {
      v.push_back(uint8_t(n));
    } else {
      v.push_back(0xFF);
      if (n < 0xFFFF) le16(v, n);
      else le16(v, 0xFFFF), le32(v, n);
    }
  }
  static Bytes residual(const Pixels& p) {
    Bytes v;
    for (size_t i = 0; i < p.size();) {
      size_t n = 1;
      while (i + n < p.size() && p[i + n] == p[i]) ++n;
      bgr(v, p[i]);
      run(v, uint32_t(n));
      i += n;
    }
    return v;
  }
  void put_vbar(const Pixels& bar) {
    if (vbar_slot.count(vbars[vcur]) && vbar_slot[vbars[vcur]] == vcur) vbar_slot.erase(vbars[vcur]);
    vbars[vcur] = bar;
    vbar_slot[bar] = vcur;
    vcur = (vcur + 1) % 32768;
  }
  Bytes bands(const Pixels& p, uint32_t w, const std::vector<Band>& list) {
    Bytes v;
    for (const Band& b : list) {
      const uint32_t bkg = p[size_t(b.y0) * w + b.x0];
      le16(v, b.x0), le16(v, b.x1), le16(v, b.y0), le16(v, b.y1), bgr(v, bkg);
      for (uint32_t x = b.x0; x <= b.x1; ++x) {
        Pixels bar;
        for (uint32_t y = b.y0; y <= b.y1; ++y) bar.push_back(p[size_t(y) * w + x]);
        if (auto it = vbar_slot.find(bar); it != vbar_slot.end()) {
          le16(v, 0x8000 | it->second);
          ++hits;
          continue;
        }
        uint32_t first = 0, last = 0;
        bool any = false;
        for (uint32_t i = 0; i < bar.size(); ++i)
          if (bar[i] != bkg) last = i, first = any ? first : i, any = true;
        const uint32_t on = any ? first : 0, off = any ? last + 1 : 0;
        Pixels s(bar.begin() + on, bar.begin() + off);
        if (auto it = short_slot.find(s); it != short_slot.end()) {
          le16(v, 0x4000 | it->second), v.push_back(uint8_t(on));
          ++short_hits;
        } else {
          le16(v, on | off << 8);
          for (uint32_t c : s) bgr(v, c);
          if (short_set[scur] && short_slot.count(shorts[scur]) && short_slot[shorts[scur]] == scur) short_slot.erase(shorts[scur]);
          shorts[scur] = s, short_set[scur] = true, short_slot[s] = scur;
          scur = (scur + 1) % 16384;
          ++misses;
        }
        put_vbar(bar);
      }
    }
    return v;
  }
  static Bytes rlex(const Pixels& p) {
    Pixels palette;
    for (uint32_t c : p)
      if (std::find(palette.begin(), palette.end(), c) == palette.end()) palette.push_back(c);
    Bytes v = {uint8_t(palette.size())};
    for (uint32_t c : palette) bgr(v, c);
    uint32_t bits = 1;
    while ((1u << bits) < palette.size()) ++bits;
    const uint32_t max_depth = (1u << (8 - bits)) - 1;
    auto index = [&](uint32_t c) { return uint32_t(std::find(palette.begin(), palette.end(), c) - palette.begin()); };
    for (size_t at = 0; at < p.size();) {
      size_t n = 1;
      while (at + n < p.size() && p[at + n] == p[at]) ++n;
      const uint32_t start = index(p[at]);
      uint32_t depth = 0;
      while (depth < max_depth && start + depth + 1 < palette.size() && at + n + depth < p.size() && p[at + n + depth] == palette[start + depth + 1]) ++depth;
      v.push_back(uint8_t((start + depth) | depth << bits));
      run(v, uint32_t(n - 1));
      at += n + depth;
    }
    return v;
  }
  // The stream; `expected` gets the picture the decoder must make of `base` (what the surface held) and `p`.
  Bytes encode(const Pixels& p, uint32_t w, uint32_t h, bool with_residual, const std::vector<Band>& band_list, const std::vector<Sub>& subs,
               int glyph, bool reset, Pixels* expected, TestAllocator& a) {
    Bytes v = {uint8_t((glyph >= 0 ? 1 : 0) | (reset ? 4 : 0)), sequence++};
    if (reset) vcur = scur = 0;
    if (glyph >= 0) le16(v, uint32_t(glyph));
    // The residual is the picture with the bands' and subcodecs' areas spoiled: they must be drawn over it.
    Pixels r = p;
    for (const Band& b : band_list)
      for (uint32_t y = b.y0; y <= b.y1; ++y)
        for (uint32_t x = b.x0; x <= b.x1; ++x) r[size_t(y) * w + x] = 0xFF123456;
    for (const Sub& s : subs)
      for (uint32_t y = s.y; y < s.y + s.h; ++y)
        for (uint32_t x = s.x; x < s.x + s.w; ++x) r[size_t(y) * w + x] = 0xFF654321;
    const Bytes res = with_residual ? residual(r) : Bytes();
    const Bytes bnd = bands(p, w, band_list);
    Bytes sub;
    for (const Sub& s : subs) {
      Pixels part;
      for (uint32_t y = s.y; y < s.y + s.h; ++y)
        for (uint32_t x = s.x; x < s.x + s.w; ++x) part.push_back(p[size_t(y) * w + x]);
      Bytes data;
      if (s.id == 0) {
        for (uint32_t c : part) bgr(data, c);
      } else if (s.id == 1) {
        data = rfxref::nsc_encode(part, s.w, s.h, 1, false);
        // (NSCodec is lossy with colour loss: what it decodes to is the picture expected there)
        List<uint8_t> scratch(a);
        Pixels decoded(part.size());
        CHECK(nsc_decode(view(data), s.w, s.h, scratch, ArrayView<uint32_t>(decoded.data(), decoded.size())) == NscStatus::Ok);
        for (uint32_t y = 0; y < s.h; ++y)
          for (uint32_t x = 0; x < s.w; ++x) (*expected)[size_t(s.y + y) * w + s.x + x] = decoded[size_t(y) * s.w + x];
      } else {
        data = rlex(part);
      }
      le16(sub, s.x), le16(sub, s.y), le16(sub, s.w), le16(sub, s.h), le32(sub, uint32_t(data.size())), sub.push_back(s.id);
      add(sub, data);
    }
    le32(v, uint32_t(res.size())), le32(v, uint32_t(bnd.size())), le32(v, uint32_t(sub.size()));
    add(v, res), add(v, bnd), add(v, sub);
    (void)h;
    return v;
  }
};

void test_clear_with(TestAllocator& a);

void test_clear() {
  TestAllocator a;
  test_clear_with(a);
  CHECK(a.live == 0);
}

void test_clear_with(TestAllocator& a) {
  Rig rig(a);
  CHECK(rig.send(reset_graphics(256, 256)) && rig.send(create_surface(1, 200, 120)));
  ClearEncoder enc;
  // A picture of stripes and text-like bars: residual, three bands (repeated columns hit the V-bar cache, columns of the same marks hit the
  // short V-bar cache), and the three subcodecs.
  const uint32_t w = 96, h = 64;
  Pixels p(w * h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t c = 0xFF000000u | ((y / 8) * 0x202020u);
      if (y >= 10 && y < 40 && x >= 4 && x < 60) c = ((x / 3) % 4 == 0 && y > 14 + (x % 5) && y < 30) ? 0xFF0000FF : 0xFFF0F0F0;
      if (y >= 44 && y < 60 && x >= 64 && x < 90) c = 0xFF000000u | (((x - 64) * 9) << 16) | ((y * 3) & 0xFF);
      p[y * w + x] = c;
    }
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 30; ++x) p[(50 + y) * w + 2 + x] = 0xFF000000u | uint32_t((x / 2) * 0x11) << 8;   // (a gradient for RLEX suites)
  Pixels expected = p;
  const std::vector<ClearEncoder::Band> bands = {{4, 59, 10, 39}, {4, 59, 10, 39}, {4, 59, 10, 30}, {60, 70, 0, 51}};
  const std::vector<ClearEncoder::Sub> subs = {{64, 44, 26, 16, 0}, {2, 50, 30, 8, 2}, {70, 2, 16, 8, 1}};
  Bytes stream = enc.encode(p, w, h, true, bands, subs, -1, false, &expected, a);
  CHECK(enc.hits > 0 && enc.short_hits > 0 && enc.misses > 0);
  CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecClear, {10, 20, 10 + w, 20 + h}, stream)));
  CHECK(rig.surface_is(1, 10, 20, w, h, expected));
  // Truncations of the stream fail; flips never read outside (each through a decoder of its own).
  {
    uint32_t ok = 0;
    damage(stream, 300, 7, [&](const Bytes& m, bool truncated) {
      gfx::ClearDecoder d(a);
      Pixels target(200 * 120);
      gfx::Target t{ArrayView<uint32_t>(target.data(), target.size()), 200, 120};
      const gfx::Status s = d.decode(view(m), w, h, t, 10, 20);
      if (truncated) CHECK(s != gfx::Status::Ok);
      ok += s == gfx::Status::Ok;
    });
    (void)ok;
  }
  // Without a residual: what the surface held stays where no layer draws. Then the same columns from the caches alone.
  CHECK(rig.send(solid_fill(1, 0x00ABCDEF, {{0, 0, 200, 120}})));
  Pixels base(w * h, 0xFFABCDEF);
  Pixels expected2 = base;
  for (uint32_t y = 10; y <= 39; ++y)
    for (uint32_t x = 4; x <= 59; ++x) expected2[y * w + x] = p[y * w + x];
  const uint32_t hits_before = enc.hits;
  stream = enc.encode(p, w, h, false, {{4, 59, 10, 39}}, {}, -1, false, &expected2, a);
  CHECK(enc.hits - hits_before == 56);   // (every column was cached)
  CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecClear, {0, 0, w, h}, stream)));
  CHECK(rig.surface_is(1, 0, 0, w, h, expected2));
  // A glyph: stored under index 17, drawn again by a hit at another place; a hit of an empty index fails.
  Pixels g(24 * 16);
  for (uint32_t i = 0; i < g.size(); ++i) g[i] = (i % 7) < 3 ? 0xFF102030 : 0xFFE0E0E0;
  Pixels ge = g;
  stream = enc.encode(g, 24, 16, true, {}, {}, 17, false, &ge, a);
  CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecClear, {100, 100, 124, 116}, stream)));
  Bytes hit = {0x03, enc.sequence++};
  le16(hit, 17);
  CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecClear, {150, 2, 174, 18}, hit)));
  CHECK(rig.surface_is(1, 150, 2, 24, 16, g) && rig.surface_is(1, 100, 100, 24, 16, g));
  // A cache reset puts the cursors back: the next misses reuse the first slots.
  stream = enc.encode(p, w, h, true, {{60, 70, 0, 51}}, {}, -1, true, &expected, a);
  CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecClear, {10, 20, 10 + w, 20 + h}, stream)));
  CHECK(rig.surface_is(1, 10, 20, w, h, expected));
  // A sequence number out of order, a glyph too large, a glyph hit of an index never stored.
  Bytes wrong = {0x00, uint8_t(enc.sequence + 1), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(!rig.send(wire1(1, GraphicsPipeline::kCodecClear, {0, 0, 1, 1}, wrong)));
  {
    Rig r2(a);
    CHECK(r2.send(reset_graphics(256, 256)) && r2.send(create_surface(1, 200, 120)));
    Bytes big = {0x01, 0x00, 0x05, 0x00};
    add(big, Bytes(12, 0));
    CHECK(!r2.send(wire1(1, GraphicsPipeline::kCodecClear, {0, 0, 40, 40}, big)));
  }
  {
    Rig r2(a);
    CHECK(r2.send(reset_graphics(256, 256)) && r2.send(create_surface(1, 200, 120)));
    Bytes miss = {0x03, 0x00, 0x09, 0x00};
    CHECK(!r2.send(wire1(1, GraphicsPipeline::kCodecClear, {0, 0, 4, 4}, miss)));
  }
}

// --- RemoteFX Progressive reference encoder (MS-RDPEGFX 2.2.4.2, 3.3.8.2) ---------------------------------------------------------------------

constexpr uint16_t kOff[2][10] = {{0, 1024, 2048, 3072, 3328, 3584, 3840, 3904, 3968, 4032}, {0, 1023, 2046, 3007, 3279, 3551, 3807, 3879, 3951, 4015}};
constexpr uint16_t kLen[2][10] = {{1024, 1024, 1024, 256, 256, 256, 64, 64, 64, 64}, {1023, 1023, 961, 272, 272, 256, 72, 72, 64, 81}};
using BandArray = std::array<uint8_t, 10>;   // HL1, LH1, HH1, HL2, LH2, HH2, HL3, LH3, HH3, LL3

// RFX_COMPONENT_CODEC_QUANT as 2.2.4.2.1.5 packs it: LL3, HL3, LH3, HH3, HL2, LH2, HH2, HL1, LH1, HH1, low nibble first.
Bytes band_bytes(const BandArray& q) {
  return {uint8_t(q[9] | q[6] << 4), uint8_t(q[7] | q[8] << 4), uint8_t(q[3] | q[4] << 4), uint8_t(q[5] | q[0] << 4), uint8_t(q[1] | q[2] << 4)};
}

struct BitOut {
  Bytes bytes;
  uint32_t bits = 0;
  void put(uint32_t v, uint32_t n) {
    for (uint32_t i = n; i-- > 0;) {
      if (bits % 8 == 0) bytes.push_back(0);
      if ((v >> i) & 1) bytes.back() |= uint8_t(0x80 >> (bits % 8));
      ++bits;
    }
  }
};

// The SRL coder of 3.3.8.2 (the decoder's adaptive zero runs, then sign and unary magnitude), for (value, bits) in order.
Bytes srl_encode(const std::vector<std::pair<int, uint32_t>>& values) {
  BitOut out;
  uint32_t kp = 8;
  size_t i = 0;
  while (i < values.size()) {
    uint32_t zeros = 0;
    while (i + zeros < values.size() && values[i + zeros].first == 0) ++zeros;
    if (i + zeros == values.size()) {   // (zeros to the end: whole runs, the last one longer than needed)
      while (zeros) {
        const uint32_t k = kp / 8;
        out.put(0, 1);
        zeros -= zeros < (1u << k) ? zeros : (1u << k);
        kp = kp + 4 > 80 ? 80 : kp + 4;
      }
      break;
    }
    i += zeros;   // (the zeros, in whole runs and then the shorter one)
    for (uint32_t k = kp / 8; zeros >= (1u << k); k = kp / 8) {
      out.put(0, 1);
      zeros -= 1u << k;
      kp = kp + 4 > 80 ? 80 : kp + 4;
    }
    const uint32_t k = kp / 8;
    out.put(1, 1);
    out.put(zeros, k);
    const int v = values[i].first;
    const uint32_t bits = values[i].second, magnitude = uint32_t(v < 0 ? -v : v), max = (1u << bits) - 1;
    out.put(v < 0, 1);
    kp = kp < 6 ? 0 : kp - 6;
    if (bits > 1) {
      out.put(0, magnitude - 1);
      if (magnitude < max) out.put(1, 1);
    }
    ++i;
  }
  return out.bytes;
}

// One tile's coefficients as the server holds them (full quality, quantized) and as the decoder must have them after each pass.
struct ProgTile {
  std::vector<int> v[3];       // the quantized coefficients
  std::vector<int16_t> sign[3];
  BandArray position[3];       // the bit position reached (progressive quantization)
};

int shifted(int v, uint32_t pq, bool ll) { return ll ? (v >> pq) : (v < 0 ? -((-v) >> pq) : (v >> pq)); }

// A first (or simple) tile at progressive quantization `pq`; `diff_from`: send the difference from these coefficients.
Bytes first_tile(ProgTile& t, uint16_t xi, uint16_t yi, bool extrapolate, const BandArray& pq, int quality, const std::vector<int>* diff_from) {
  const uint32_t layout = extrapolate;
  Bytes data[3];
  for (int c = 0; c < 3; ++c) {
    std::vector<int16_t> coded(4096, 0);
    for (int band = 0; band < 10; ++band)
      for (uint32_t i = kOff[layout][band]; i < uint32_t(kOff[layout][band] + kLen[layout][band]); ++i) {
        int value = shifted(t.v[c][i], pq[band], band == 9);
        if (diff_from) value -= diff_from[c][i];
        coded[i] = int16_t(value);
      }
    t.sign[c] = coded;
    const uint32_t ll = kOff[layout][9];
    for (uint32_t i = ll + kLen[layout][9] - 1; i > ll; --i) coded[i] = int16_t(coded[i] - coded[i - 1]);
    data[c] = rfxref::rlgr_encode(false, coded);
    t.position[c] = pq;
  }
  Bytes b;
  le16(b, quality < 0 ? 0xCCC5 : 0xCCC6);
  const uint32_t header = quality < 0 ? 22 : 23;
  le32(b, uint32_t(header + data[0].size() + data[1].size() + data[2].size()));
  b.push_back(0), b.push_back(0), b.push_back(0);
  le16(b, xi), le16(b, yi), b.push_back(diff_from ? 1 : 0);
  if (quality >= 0) b.push_back(uint8_t(quality));
  le16(b, uint32_t(data[0].size())), le16(b, uint32_t(data[1].size())), le16(b, uint32_t(data[2].size())), le16(b, 0);
  for (auto& d : data) add(b, d);
  return b;
}

Bytes upgrade_tile(ProgTile& t, uint16_t xi, uint16_t yi, bool extrapolate, const BandArray& pq, int quality) {
  const uint32_t layout = extrapolate;
  Bytes srl[3], raw[3];
  for (int c = 0; c < 3; ++c) {
    std::vector<std::pair<int, uint32_t>> values;
    BitOut r;
    for (int band = 0; band < 10; ++band) {
      const uint32_t bits = t.position[c][band] - pq[band];
      if (!bits) continue;
      const uint32_t mask = (1u << bits) - 1;
      for (uint32_t i = kOff[layout][band]; i < uint32_t(kOff[layout][band] + kLen[layout][band]); ++i) {
        const int v = t.v[c][i];
        if (band == 9) {
          r.put(uint32_t(v >> pq[band]) & mask, bits);
        } else if (t.sign[c][i] != 0) {
          r.put(uint32_t((v < 0 ? -v : v) >> pq[band]) & mask, bits);
        } else {
          const int s = shifted(v, pq[band], false);
          values.emplace_back(s, bits);
          t.sign[c][i] = int16_t(s);
        }
      }
    }
    srl[c] = srl_encode(values);
    raw[c] = r.bytes;
    t.position[c] = pq;
  }
  Bytes b;
  le16(b, 0xCCC7);
  size_t total = 26;
  for (int c = 0; c < 3; ++c) total += srl[c].size() + raw[c].size();
  le32(b, uint32_t(total));
  b.push_back(0), b.push_back(0), b.push_back(0);
  le16(b, xi), le16(b, yi), b.push_back(uint8_t(quality));
  for (int c = 0; c < 3; ++c) le16(b, uint32_t(srl[c].size())), le16(b, uint32_t(raw[c].size()));
  for (int c = 0; c < 3; ++c) add(b, srl[c]), add(b, raw[c]);
  return b;
}

Bytes prog_block(uint16_t type, const Bytes& body) {
  Bytes b;
  le16(b, type), le32(b, uint32_t(6 + body.size()));
  add(b, body);
  return b;
}
Bytes prog_header() {
  Bytes sync, context;
  le32(sync, 0xCACCACCA), le16(sync, 0x0100);
  context.push_back(0), le16(context, 64), context.push_back(0);
  Bytes b = prog_block(0xCCC0, sync);
  add(b, prog_block(0xCCC3, context));
  return b;
}
Bytes prog_frame(const std::vector<R16>& rects, const BandArray& quant, const std::vector<BandArray>& progressive, bool extrapolate, const std::vector<Bytes>& tiles) {
  Bytes region = {64};
  le16(region, uint32_t(rects.size()));
  region.push_back(1), region.push_back(uint8_t(progressive.size())), region.push_back(extrapolate ? 1 : 0);
  le16(region, uint32_t(tiles.size()));
  size_t tile_bytes = 0;
  for (const Bytes& t : tiles) tile_bytes += t.size();
  le32(region, uint32_t(tile_bytes));
  for (R16 r : rects) le16(region, r.l), le16(region, r.t), le16(region, r.r), le16(region, r.b);   // (x, y, width, height)
  for (int c = 0; c < 3; ++c) add(region, band_bytes(quant));
  for (const BandArray& pq : progressive) {
    region.push_back(50);
    for (int c = 0; c < 3; ++c) add(region, band_bytes(pq));
  }
  for (const Bytes& t : tiles) add(region, t);
  Bytes begin;
  le32(begin, 1), le16(begin, 1);
  Bytes b = prog_block(0xCCC1, begin);
  add(b, prog_block(0xCCC4, region));
  add(b, prog_block(0xCCC2, {}));
  return b;
}

// The reduce-extrapolate inverse transform written from 3.3.8.2's lifting: even samples X[2n] = L[n] - (H[n-1] + H[n]) / 2 (H[-1] = H[0];
// past the last H, H[N] = H[N-1] when there is one more L than H, else 0 and one more sample (X[2N] + L[N+1]) / 2), odd samples
// X[2n+1] = (X[2n] + X[2n+2]) / 2 + 2 H[n]; each value kept to 16 bits.
std::vector<int16_t> ref_line(const std::vector<int16_t>& L, const std::vector<int16_t>& H) {
  const size_t nl = L.size(), nh = H.size();
  std::vector<int16_t> X(nl + nh);
  auto h = [&](long n) -> int { return n < 0 ? H[0] : n < long(nh) ? H[size_t(n)] : (nl == nh + 1 ? H[nh - 1] : 0); };
  for (size_t n = 0; n <= nh; ++n) X[2 * n] = int16_t(L[n] - (h(long(n) - 1) + h(long(n))) / 2);
  for (size_t n = 0; n < nh; ++n) X[2 * n + 1] = int16_t((X[2 * n] + X[2 * n + 2]) / 2 + 2 * H[n]);
  if (nl == nh + 2) X[2 * nh + 1] = int16_t((X[2 * nh] + L[nh + 1]) / 2);
  return X;
}
void ref_extrapolate(std::vector<int16_t>& c) {
  for (int level = 3; level >= 1; --level) {
    const uint32_t nl = (64u >> level) + 1, nh = level == 1 ? 31 : (64u + (1u << (level - 1))) >> level, n = nl + nh;
    const uint32_t base = level == 3 ? 3807 : level == 2 ? 3007 : 0;
    const uint32_t hl = base, lh = hl + nh * nl, hh = lh + nl * nh, ll = hh + nh * nh;
    std::vector<std::vector<int16_t>> rows(n);   // L rows then H rows, n wide
    for (uint32_t r = 0; r < nl; ++r) rows[r] = ref_line(std::vector<int16_t>(&c[ll + r * nl], &c[ll + r * nl] + nl), std::vector<int16_t>(&c[hl + r * nh], &c[hl + r * nh] + nh));
    for (uint32_t r = 0; r < nh; ++r) rows[nl + r] = ref_line(std::vector<int16_t>(&c[lh + r * nl], &c[lh + r * nl] + nl), std::vector<int16_t>(&c[hh + r * nh], &c[hh + r * nh] + nh));
    for (uint32_t col = 0; col < n; ++col) {
      std::vector<int16_t> lo(nl), hi(nh);
      for (uint32_t r = 0; r < nl; ++r) lo[r] = rows[r][col];
      for (uint32_t r = 0; r < nh; ++r) hi[r] = rows[nl + r][col];
      const std::vector<int16_t> x = ref_line(lo, hi);
      for (uint32_t r = 0; r < n; ++r) c[base + r * n + col] = x[r];
    }
  }
}

// What the decoder must show for a tile whose coefficients reached `position` (quantization 6 for every band).
Pixels expected_tile(const ProgTile& t, bool extrapolate) {
  std::vector<int16_t> comp[3];
  for (int c = 0; c < 3; ++c) {
    comp[c].assign(4096, 0);
    for (int band = 0; band < 10; ++band) {
      const uint32_t pq = t.position[c][band], shift = 6 + pq - 1;
      for (uint32_t i = kOff[extrapolate][band]; i < uint32_t(kOff[extrapolate][band] + kLen[extrapolate][band]); ++i) {
        const int v = shifted(t.v[c][i], pq, band == 9);
        comp[c][i] = int16_t(v * (1 << shift));
      }
    }
    if (extrapolate) {
      ref_extrapolate(comp[c]);
    } else {
      std::vector<int16_t> temp(4096);
      rfx::idwt_2d(ArrayView<int16_t>(comp[c].data(), 4096), ArrayView<int16_t>(temp.data(), 4096));
    }
  }
  Pixels out(4096);
  rfx::ycbcr_to_rgb(ArrayView<const int16_t>(comp[0].data(), 4096), ArrayView<const int16_t>(comp[1].data(), 4096), ArrayView<const int16_t>(comp[2].data(), 4096),
                    ArrayView<uint32_t>(out.data(), 4096));
  return out;
}

ProgTile random_tile(uint32_t seed) {
  ProgTile t;
  Xorshift r(seed);
  for (auto& comp : t.v) {
    comp.assign(4096, 0);
    for (int& v : comp)
      if (r.next() % 5 < 2) v = int(r.next() % 160) - 80;
  }
  return t;
}

bool tile_shown(const Rig& rig, uint16_t surface, uint32_t x0, uint32_t y0, const Pixels& tile, R16 clip) {
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 64; ++x) {
      const uint32_t sx = x0 + x, sy = y0 + y;
      if (sx < clip.l || sy < clip.t || sx >= clip.r || sy >= clip.b) continue;
      if (rig.pixel(surface, sx, sy) != tile[y * 64 + x]) {
        printf("  tile pixel (%u, %u): %08x, expected %08x\n", sx, sy, rig.pixel(surface, sx, sy), tile[y * 64 + x]);
        return false;
      }
    }
  return true;
}

void test_progressive() {
  TestAllocator a;
  for (bool extrapolate : {false, true}) {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(256, 256)) && rig.send(create_surface(1, 120, 100)));
    BandArray quant;
    quant.fill(6);
    const BandArray coarse = {4, 4, 4, 3, 3, 3, 2, 2, 2, 3}, middle = {2, 2, 3, 1, 1, 2, 1, 1, 1, 1}, full = {};
    ProgTile tiles[4] = {random_tile(1), random_tile(2), random_tile(3), random_tile(4)};
    const R16 all = {0, 0, 120, 100};
    // The first pass of four tiles (two simple at full quality, two at the coarse quality), then two upgrades of the coarse ones.
    std::vector<Bytes> list = {first_tile(tiles[0], 0, 0, extrapolate, full, -1, nullptr), first_tile(tiles[1], 1, 0, extrapolate, coarse, 0, nullptr),
                               first_tile(tiles[2], 0, 1, extrapolate, coarse, 0, nullptr), first_tile(tiles[3], 1, 1, extrapolate, full, -1, nullptr)};
    Bytes stream = prog_header();
    add(stream, prog_frame({{0, 0, 120, 100}}, quant, {coarse, middle}, extrapolate, list));
    CHECK(rig.send(wire2(1, 9, stream)));
    CHECK(tile_shown(rig, 1, 0, 0, expected_tile(tiles[0], extrapolate), all) && tile_shown(rig, 1, 64, 0, expected_tile(tiles[1], extrapolate), all));
    CHECK(tile_shown(rig, 1, 0, 64, expected_tile(tiles[2], extrapolate), all) && tile_shown(rig, 1, 64, 64, expected_tile(tiles[3], extrapolate), all));
    stream = prog_frame({{0, 0, 120, 100}}, quant, {coarse, middle}, extrapolate,
                        {upgrade_tile(tiles[1], 1, 0, extrapolate, middle, 1), upgrade_tile(tiles[2], 0, 1, extrapolate, middle, 1)});
    CHECK(rig.send(wire2(1, 9, stream)));
    CHECK(tile_shown(rig, 1, 64, 0, expected_tile(tiles[1], extrapolate), all) && tile_shown(rig, 1, 0, 64, expected_tile(tiles[2], extrapolate), all));
    // The last upgrade to full quality: the picture of the coefficients themselves.
    Bytes last = prog_frame({{0, 0, 120, 100}}, quant, {coarse, middle}, extrapolate,
                            {upgrade_tile(tiles[1], 1, 0, extrapolate, full, 0xFF), upgrade_tile(tiles[2], 0, 1, extrapolate, full, 0xFF)});
    CHECK(rig.send(wire2(1, 9, last)));
    CHECK(tile_shown(rig, 1, 64, 0, expected_tile(tiles[1], extrapolate), all) && tile_shown(rig, 1, 0, 64, expected_tile(tiles[2], extrapolate), all));
    // A tile sent as the difference from what it held, drawn only inside a region of two rectangles.
    ProgTile next = random_tile(9);
    std::vector<int> previous[3];
    for (int c = 0; c < 3; ++c) previous[c] = tiles[0].v[c];
    Bytes diff_tile = first_tile(next, 0, 0, extrapolate, full, -1, previous);
    const Pixels before = [&] {
      Pixels p(120 * 100);
      for (uint32_t y = 0; y < 100; ++y)
        for (uint32_t x = 0; x < 120; ++x) p[y * 120 + x] = rig.pixel(1, x, y);
      return p;
    }();
    CHECK(rig.send(wire2(1, 9, prog_frame({{5, 6, 20, 10}, {40, 30, 30, 50}}, quant, {}, extrapolate, {diff_tile}))));
    const Pixels nt = expected_tile(next, extrapolate);
    bool ok = true;
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 64; ++x) {
        const bool inside = (x >= 5 && x < 25 && y >= 6 && y < 16) || (x >= 40 && x < 70 && y >= 30 && y < 80);
        ok &= rig.pixel(1, x, y) == (inside ? nt[y * 64 + x] : before[y * 120 + x]);
      }
    CHECK(ok);
    // An upgrade of a tile never sent, an encoding context deleted and made again.
    Bytes context;
    le16(context, 1), le32(context, 9);
    CHECK(rig.send(pdu(GraphicsPipeline::kDeleteEncodingContext, context)));
    ProgTile lone = random_tile(5);
    (void)first_tile(lone, 0, 0, extrapolate, coarse, 0, nullptr);
    Bytes bad = prog_header();
    add(bad, prog_frame({all}, quant, {coarse}, extrapolate, {upgrade_tile(lone, 0, 0, extrapolate, full, 0xFF)}));
    CHECK(!rig.send(wire2(1, 9, bad)));
    // Damaged streams through decoders of their own: nothing outside the buffers is touched.
    damage(stream, 400, 11 + extrapolate, [&](const Bytes& m, bool) {
      gfx::ProgressiveDecoder d(a);
      Pixels target(120 * 100);
      gfx::Target t{ArrayView<uint32_t>(target.data(), target.size()), 120, 100};
      gfx::Rect drawn;
      Bytes whole = prog_header();
      add(whole, prog_frame({all}, quant, {coarse, middle}, extrapolate, {first_tile(tiles[1], 1, 0, extrapolate, coarse, 0, nullptr)}));
      (void)d.decode(view(whole), t, &drawn);
      (void)d.decode(view(m), t, &drawn);
    });
  }
  CHECK(a.live == 0);
}

// --- AVC420 / AVC444 ---------------------------------------------------------------------------------------------------------------------------------

uint32_t ref_rgb(int y, int u, int v) {
  // BT.709 full range (MS-RDPEGFX 3.3.8.3: what a stream without a colour description means), in 16.16 fixed point: R = Y + 1.5748 Cr,
  // G = Y - 0.18733 Cb - 0.46812 Cr, B = Y + 1.8556 Cb.
  auto clip = [](long long x) { return uint32_t(x < 0 ? 0 : x > 255 ? 255 : x); };
  const long long c = 65536ll * y, d = u - 128, e = v - 128;
  return 0xFF000000u | clip((c + 103206 * e + 32768) >> 16) << 16 | clip((c - ((12277 * d * 65536 + 30679 * e * 65536) >> 16) + 32768) >> 16) << 8 |
         clip((c + 121609 * d + 32768) >> 16);
}

// Each matrix of ITU-T H.264 Table E-5 and both ranges against the floating-point definition (Rec. ITU-T H.273 8.3): within one step.
void test_color_matrices() {
  struct M {
    uint8_t code;
    double kr, kb;
  };
  const M ms[] = {{1, 0.2126, 0.0722}, {2, 0.2126, 0.0722}, {4, 0.30, 0.11}, {5, 0.299, 0.114}, {6, 0.299, 0.114}, {7, 0.212, 0.087},
                  {9, 0.2627, 0.0593}, {10, 0.2627, 0.0593}, {0, 0, 0}, {8, 0, 0}};
  Xorshift r(77);
  for (const M& m : ms) {
    for (int full = 0; full < 2; ++full) {
      const gfx::AvcDecoder::ColorMatrix cm = gfx::AvcDecoder::color_matrix(true, m.code, full != 0);
      int worst = 0;
      for (int i = 0; i < 4000; ++i) {
        const int y = int(r.next() & 0xFF), u = int(r.next() & 0xFF), v = int(r.next() & 0xFF);
        double R, G, B;
        const double ys = full ? 1.0 : 255.0 / 219.0, cs = full ? 1.0 : (m.code == 0 ? 255.0 / 219.0 : 255.0 / 224.0), yo = full ? 0 : 16;
        const double Y = (y - yo) * ys;
        if (m.code == 0) {
          G = Y, B = (u - yo) * cs, R = (v - yo) * cs;
        } else if (m.code == 8) {
          const double cg = (u - 128) * cs, co = (v - 128) * cs, t = Y - cg;
          G = Y + cg, B = t - co, R = t + co;
        } else {
          const double cb = (u - 128) * cs, cr = (v - 128) * cs, kg = 1 - m.kr - m.kb;
          R = Y + 2 * (1 - m.kr) * cr;
          B = Y + 2 * (1 - m.kb) * cb;
          G = Y - (2 * m.kb * (1 - m.kb) * cb + 2 * m.kr * (1 - m.kr) * cr) / kg;
        }
        auto q = [](double x) { return x < 0 ? 0 : x > 255 ? 255 : int(x + 0.5); };
        const uint32_t got = gfx::AvcDecoder::yuv_to_rgb(cm, y, u, v);
        const int dr = abs(int((got >> 16) & 0xFF) - q(R)), dg = abs(int((got >> 8) & 0xFF) - q(G)), db = abs(int(got & 0xFF) - q(B));
        worst = std::max(worst, std::max(dr, std::max(dg, db)));
      }
      if (worst > 1) printf("  matrix %u %s range: off by %d\n", m.code, full ? "full" : "limited", worst);
      CHECK(worst <= 1);
    }
  }
  // No colour description: BT.709, full range, whatever the range flag says.
  const gfx::AvcDecoder::ColorMatrix none = gfx::AvcDecoder::color_matrix(false, 5, false);
  CHECK(gfx::AvcDecoder::yuv_to_rgb(none, 16, 128, 128) == 0xFF101010u && gfx::AvcDecoder::yuv_to_rgb(none, 100, 90, 200) == ref_rgb(100, 90, 200));
  for (int i = 0; i < 1000; ++i) {
    const int y = int(r.next() & 0xFF), u = int(r.next() & 0xFF), v = int(r.next() & 0xFF);
    CHECK(gfx::AvcDecoder::yuv_to_rgb(none, y, u, v) == ref_rgb(y, u, v));
  }
}

struct Yuv {
  uint32_t w, h;
  Bytes y, u, v;   // u and v w/2 x h/2 (4:2:0) or w x h (4:4:4)
};

struct Coder {
  explicit Coder(TestAllocator& a, uint32_t w, uint32_t h) : enc(a), w(w), h(h) { CHECK(enc.configure(w, h, 30, 1, 95, 100)); }
  hardware::H264Encoder enc;
  uint32_t w, h;
  // Codes a 4:2:0 picture; *recon gets what any decoder shows of it.
  Bytes code(const Yuv& p, Yuv* recon, TestAllocator& a) {
    hardware::VideoFrame f;
    f.format.width = w, f.format.height = h, f.format.pixel_format = hardware::PixelFormat::I420;
    f.plane[0] = p.y.data(), f.plane[1] = p.u.data(), f.plane[2] = p.v.data();
    f.stride[0] = w, f.stride[1] = f.stride[2] = w / 2;
    ByteBuffer out(a);
    bool key = false;
    CHECK(enc.encode(f, false, &out, &key));
    hardware::VideoFrame r;
    CHECK(enc.reconstruction(&r));
    recon->w = w, recon->h = h;
    recon->y.resize(w * h), recon->u.resize(w * h / 4), recon->v.resize(w * h / 4);
    for (uint32_t y = 0; y < h; ++y) memcpy(&recon->y[y * w], r.plane[0] + y * r.stride[0], w);
    for (uint32_t y = 0; y < h / 2; ++y) memcpy(&recon->u[y * w / 2], r.plane[1] + y * r.stride[1], w / 2), memcpy(&recon->v[y * w / 2], r.plane[2] + y * r.stride[2], w / 2);
    return Bytes(out.view().data(), out.view().data() + out.view().size());
  }
};

Bytes metablock(const std::vector<R16>& rects, const Bytes& h264) {
  Bytes b;
  le32(b, uint32_t(rects.size()));
  for (R16 r : rects) rect16(b, r);
  for (size_t i = 0; i < rects.size(); ++i) b.push_back(22), b.push_back(90);
  add(b, h264);
  return b;
}

Yuv picture444(uint32_t w, uint32_t h, uint32_t seed) {
  Yuv p{w, h, Bytes(w * h), Bytes(w * h), Bytes(w * h)};
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      p.y[y * w + x] = uint8_t(40 + (x * 3 + y * 2 + seed) % 170);
      p.u[y * w + x] = uint8_t(128 + int((x % 4) * 12) - int((y % 2) * 20) + int(seed % 7));   // (chroma detail 4:2:0 loses)
      p.v[y * w + x] = uint8_t(100 + ((x + y) % 3) * 25);
    }
  return p;
}

// The two 4:2:0 pictures of AVC444 (3.3.8.3.1, version 1; 3.3.8.3.2, version 2) for a 4:4:4 picture.
void split444(const Yuv& p, bool v2, Yuv* main, Yuv* aux) {
  const uint32_t w = p.w, h = p.h;
  *main = Yuv{w, h, p.y, Bytes(w * h / 4), Bytes(w * h / 4)};
  for (uint32_t y = 0; y < h / 2; ++y)
    for (uint32_t x = 0; x < w / 2; ++x) {
      auto avg = [&](const Bytes& c) {
        return uint8_t((c[2 * y * w + 2 * x] + c[2 * y * w + 2 * x + 1] + c[(2 * y + 1) * w + 2 * x] + c[(2 * y + 1) * w + 2 * x + 1] + 2) / 4);
      };
      main->u[y * w / 2 + x] = avg(p.u), main->v[y * w / 2 + x] = avg(p.v);
    }
  *aux = Yuv{w, h, Bytes(w * h), Bytes(w * h / 4), Bytes(w * h / 4)};
  if (!v2) {
    for (uint32_t r = 0; r < h; ++r) {
      const uint32_t block = r / 16, in = r % 16, k = block * 8 + (in % 8);
      const Bytes& src = in < 8 ? p.u : p.v;
      if (2 * k + 1 < h) memcpy(&aux->y[r * w], &src[(2 * k + 1) * w], w);
    }
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 2; ++x) aux->u[y * w / 2 + x] = p.u[2 * y * w + 2 * x + 1], aux->v[y * w / 2 + x] = p.v[2 * y * w + 2 * x + 1];
  } else {
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w / 2; ++x) aux->y[y * w + x] = p.u[y * w + 2 * x + 1], aux->y[y * w + w / 2 + x] = p.v[y * w + 2 * x + 1];
    for (uint32_t y = 0; y < h / 2; ++y)
      for (uint32_t x = 0; x < w / 4; ++x) {
        aux->u[y * w / 2 + x] = p.u[(2 * y + 1) * w + 4 * x], aux->u[y * w / 2 + w / 4 + x] = p.v[(2 * y + 1) * w + 4 * x];
        aux->v[y * w / 2 + x] = p.u[(2 * y + 1) * w + 4 * x + 2], aux->v[y * w / 2 + w / 4 + x] = p.v[(2 * y + 1) * w + 4 * x + 2];
      }
  }
}

// The decoder's 4:4:4 picture, kept as 3.3.8.3 updates it: a luma picture sets Y and all four chroma samples of each block; a chroma picture
// sets the three others and reconstructs the first from the block's average.
struct Ref444 {
  uint32_t w, h;
  Bytes y, u, v;
  void luma(const Yuv& m) {
    y = m.y;
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t c = 0; c < w; ++c) u[r * w + c] = m.u[(r / 2) * w / 2 + c / 2], v[r * w + c] = m.v[(r / 2) * w / 2 + c / 2];
  }
  void chroma(const Yuv& x, bool v2) {
    Yuv full{w, h, Bytes(w * h), Bytes(w * h), Bytes(w * h)};
    // (the inverse of split444's placement)
    for (uint32_t r = 0; r < h; ++r)
      for (uint32_t c = 0; c < w; ++c) {
        const bool odd_r = r & 1, odd_c = c & 1;
        if (!odd_r && !odd_c) continue;
        uint8_t uu, vv;
        if (!v2) {
          if (odd_r) {
            const uint32_t k = r / 2;
            uu = x.y[((k / 8) * 16 + k % 8) * w + c], vv = x.y[((k / 8) * 16 + 8 + k % 8) * w + c];
          } else {
            uu = x.u[(r / 2) * w / 2 + c / 2], vv = x.v[(r / 2) * w / 2 + c / 2];
          }
        } else {
          if (odd_c) {
            uu = x.y[r * w + c / 2], vv = x.y[r * w + w / 2 + c / 2];
          } else {
            const Bytes& plane = (c % 4 == 0) ? x.u : x.v;
            uu = plane[(r / 2) * w / 2 + c / 4], vv = plane[(r / 2) * w / 2 + w / 4 + c / 4];
          }
        }
        u[r * w + c] = uu, v[r * w + c] = vv;
      }
    for (uint32_t r = 0; r < h; r += 2)
      for (uint32_t c = 0; c < w; c += 2)
        for (Bytes* plane : {&u, &v}) {
          Bytes& p = *plane;
          const int avg = p[r * w + c], value = 4 * avg - p[r * w + c + 1] - p[(r + 1) * w + c] - p[(r + 1) * w + c + 1];
          if (abs(value - avg) > 30) p[r * w + c] = uint8_t(value < 0 ? 0 : value > 255 ? 255 : value);
        }
  }
  Pixels rgb() const {
    Pixels out(w * h);
    for (uint32_t i = 0; i < w * h; ++i) out[i] = ref_rgb(y[i], u[i], v[i]);
    return out;
  }
};

void test_avc() {
  TestAllocator a;
  const uint32_t w = 64, h = 48;
  {
    // AVC420: two pictures (an IDR, then a P picture), the second redrawing only part of the surface.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(256, 256)) && rig.send(create_surface(1, 64, 48)));
    Coder coder(a, w, h);
    Yuv p{w, h, Bytes(w * h), Bytes(w * h / 4), Bytes(w * h / 4)}, recon;
    for (uint32_t i = 0; i < w * h; ++i) p.y[i] = uint8_t(16 + (i * 7) % 200);
    for (uint32_t i = 0; i < w * h / 4; ++i) p.u[i] = uint8_t(90 + i % 50), p.v[i] = uint8_t(160 - i % 60);
    Bytes au = coder.code(p, &recon, a);
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecAvc420, {0, 0, 64, 48}, metablock({{0, 0, 64, 48}}, au))));
    Pixels expected(w * h);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) expected[y * w + x] = ref_rgb(recon.y[y * w + x], recon.u[(y / 2) * w / 2 + x / 2], recon.v[(y / 2) * w / 2 + x / 2]);
    CHECK(rig.surface_is(1, 0, 0, w, h, expected));
    for (uint32_t i = 0; i < w * h; ++i) p.y[i] = uint8_t(p.y[i] + 30);
    Yuv recon2;
    au = coder.code(p, &recon2, a);
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecAvc420, {0, 0, 64, 48}, metablock({{8, 8, 24, 20}, {40, 30, 64, 48}}, au))));
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x)
        if ((x >= 8 && x < 24 && y >= 8 && y < 20) || (x >= 40 && y >= 30))
          expected[y * w + x] = ref_rgb(recon2.y[y * w + x], recon2.u[(y / 2) * w / 2 + x / 2], recon2.v[(y / 2) * w / 2 + x / 2]);
    CHECK(rig.surface_is(1, 0, 0, w, h, expected));
    // A metablock that is not valid (QP 60).
    Bytes bad = metablock({{0, 0, 4, 4}}, au);
    bad[12] = 60;
    CHECK(!rig.send(wire1(1, GraphicsPipeline::kCodecAvc420, {0, 0, 64, 48}, bad)));
    damage(metablock({{0, 0, 64, 48}}, au), 60, 21, [&](const Bytes& m, bool) {
      gfx::AvcDecoder d(a);
      Pixels target(w * h);
      gfx::Target t{ArrayView<uint32_t>(target.data(), target.size()), w, h};
      gfx::Rect drawn;
      (void)d.decode_420(view(m), t, &drawn);
    });
  }
  for (bool v2 : {false, true}) {
    Rig rig(a);
    CHECK(rig.send(reset_graphics(256, 256)) && rig.send(create_surface(1, 64, 48)));
    Coder coder(a, w, h);
    Ref444 ref{w, h, Bytes(w * h), Bytes(w * h, 128), Bytes(w * h, 128)};
    const uint16_t codec = v2 ? GraphicsPipeline::kCodecAvc444v2 : GraphicsPipeline::kCodecAvc444;
    auto stream = [&](uint32_t lc, const Bytes& first, const Bytes& second) {
      Bytes b;
      le32(b, uint32_t(first.size()) | lc << 30);
      add(b, first), add(b, second);
      return b;
    };
    // LC 0: both pictures.
    Yuv main, aux, rm, rx;
    split444(picture444(w, h, 1), v2, &main, &aux);
    const Bytes m1 = metablock({{0, 0, 64, 48}}, coder.code(main, &rm, a));
    const Bytes x1 = metablock({{0, 0, 64, 48}}, coder.code(aux, &rx, a));
    CHECK(rig.send(wire1(1, codec, {0, 0, 64, 48}, stream(0, m1, x1))));
    ref.luma(rm), ref.chroma(rx, v2);
    CHECK(rig.surface_is(1, 0, 0, w, h, ref.rgb()));
    // LC 1: a luma picture alone; LC 2: a chroma picture alone.
    split444(picture444(w, h, 50), v2, &main, &aux);
    CHECK(rig.send(wire1(1, codec, {0, 0, 64, 48}, stream(1, metablock({{0, 0, 64, 48}}, coder.code(main, &rm, a)), {}))));
    ref.luma(rm);
    CHECK(rig.surface_is(1, 0, 0, w, h, ref.rgb()));
    CHECK(rig.send(wire1(1, codec, {0, 0, 64, 48}, stream(2, metablock({{0, 0, 64, 48}}, coder.code(aux, &rx, a)), {}))));
    ref.chroma(rx, v2);
    CHECK(rig.surface_is(1, 0, 0, w, h, ref.rgb()));
    // LC 3 is not valid; a second stream with LC 1 neither.
    CHECK(!rig.send(wire1(1, codec, {0, 0, 64, 48}, stream(3, m1, {}))));
    damage(stream(0, m1, x1), 40, 31 + v2, [&](const Bytes& m, bool) {
      gfx::AvcDecoder d(a);
      Pixels target(w * h);
      gfx::Target t{ArrayView<uint32_t>(target.data(), target.size()), w, h};
      gfx::Rect drawn;
      (void)d.decode_444(view(m), v2, t, &drawn);
    });
  }
  CHECK(a.live == 0);
}

// --- every PDU cut short and damaged ------------------------------------------------------------------------------------------------------------------

void test_damage() {
  TestAllocator a;
  // A session with an output, two surfaces (one mapped) and a cache entry, before each damaged message.
  auto setup = [&](Rig& rig) {
    Bytes m = reset_graphics(128, 128);
    add(m, create_surface(1, 64, 64)), add(m, create_surface(2, 32, 32, GraphicsPipeline::kFormatArgb)), add(m, map_surface(1, 0, 0));
    add(m, surface_to_cache(1, 1, {0, 0, 8, 8}));
    CHECK(rig.send(m));
  };
  ClearEncoder enc;
  Pixels small = pattern(16, 8, 5), unused = small;
  std::vector<Bytes> messages = {
      reset_graphics(100, 80), create_surface(3, 10, 10), delete_surface(2), map_surface(2, 5, 5), start_frame(1), end_frame(0),
      solid_fill(1, 0x11223344, {{0, 0, 10, 10}, {5, 5, 70, 70}}), surface_to_surface(1, 2, {0, 0, 8, 8}, {{1, 1}, {20, 20}}),
      surface_to_cache(1, 2, {4, 4, 20, 20}), cache_to_surface(1, 2, {{0, 0}, {8, 8}}), evict(1),
      wire1(1, GraphicsPipeline::kCodecUncompressed, {0, 0, 4, 4}, Bytes(64, 0x5A)),
      wire1(2, GraphicsPipeline::kCodecPlanar, {0, 0, 16, 8}, planar_raw(small), GraphicsPipeline::kFormatArgb),
      wire1(1, GraphicsPipeline::kCodecClear, {0, 0, 16, 8}, enc.encode(small, 16, 8, true, {{2, 6, 1, 6}}, {{8, 0, 8, 4, 2}}, 3, false, &unused, a)),
      wire1(2, GraphicsPipeline::kCodecAlpha, {0, 0, 4, 2}, Bytes({0x4C, 0x41, 1, 0, 9, 3, 7, 5})),
      caps_confirm(GraphicsPipeline::kVersion8, 0),
  };
  {
    ProgTile t = random_tile(77);
    BandArray quant;
    quant.fill(6);
    Bytes s = prog_header();
    add(s, prog_frame({{0, 0, 64, 64}}, quant, {}, true, {first_tile(t, 0, 0, true, BandArray{}, -1, nullptr)}));
    messages.push_back(wire2(1, 3, s));
  }
  uint64_t seed = 100;
  for (const Bytes& message : messages) {
    damage(message, 200, seed++, [&](const Bytes& m, bool truncated) {
      Rig rig(a);
      setup(rig);
      const bool ok = rig.send(m);
      if (truncated && !m.empty()) CHECK(!ok);
    });
  }
  // The segmented wrapper and the drdynvc message itself.
  damage(Bytes({0x30, uint8_t(Rig::kId), 0xE0, 0x04, 0x0B, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 1, 2, 3, 4, 5, 6, 7, 8}), 100, 900,
         [&](const Bytes& m, bool) {
           Rig rig(a);
           (void)rig.send_raw(m);
         });
  CHECK(a.live == 0);
}

}  // namespace

// --- scaled output, windows, the persistent cache ---------------------------------------------------------------------------------------------

Bytes scaled_output(uint16_t id, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  Bytes b;
  le16(b, id), le16(b, 0), le32(b, x), le32(b, y), le32(b, w), le32(b, h);
  return pdu(GraphicsPipeline::kMapSurfaceToScaledOutput, b);
}
Bytes join(Bytes a, const Bytes& b) {
  add(a, b);
  return a;
}
Bytes frame(const Bytes& body, uint32_t id = 1) {
  Bytes m = start_frame(id);
  add(m, body);
  add(m, end_frame(id));
  return m;
}

void test_mappings() {
  TestAllocator a;
  {
    // Scaled to its own size: the surface as it is.
    Rig rig(a);
    const Pixels p = pattern(8, 6, 3);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 8, 6)) && rig.send(scaled_output(1, 10, 20, 8, 6)));
    CHECK(rig.send(frame(wire1(1, GraphicsPipeline::kCodecUncompressed, {0, 0, 8, 6}, raw_pixels(p)))));
    bool same = true;
    for (uint32_t y = 0; y < 6; ++y)
      for (uint32_t x = 0; x < 8; ++x) same = same && rig.out.at(10 + x, 20 + y) == (p[y * 8 + x] | 0xFF000000u);
    CHECK(same);
    CHECK(rig.out.at(9, 20) == rig.out.at(0, 0) && rig.out.at(18, 20) == rig.out.at(0, 0));
  }
  {
    // Scaled up and down: a solid surface stays solid over the whole target, and nothing beyond it changes; a later change to a part shows.
    Rig rig(a);
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 8, 8)) && rig.send(create_surface(2, 16, 16)));
    CHECK(rig.send(scaled_output(1, 4, 4, 20, 12)) && rig.send(scaled_output(2, 40, 40, 5, 7)));
    CHECK(rig.send(frame(join(solid_fill(1, 0xFF336699, {{0, 0, 8, 8}}), solid_fill(2, 0xFFAA5500, {{0, 0, 16, 16}})))));
    bool solid = true;
    for (uint32_t y = 4; y < 16; ++y)
      for (uint32_t x = 4; x < 24; ++x) solid = solid && rig.out.at(x, y) == 0xFF336699u;
    for (uint32_t y = 40; y < 47; ++y)
      for (uint32_t x = 40; x < 45; ++x) solid = solid && rig.out.at(x, y) == 0xFFAA5500u;
    CHECK(solid);
    CHECK(rig.out.at(24, 4) != 0xFF336699u && rig.out.at(4, 16) != 0xFF336699u && rig.out.at(45, 40) != 0xFFAA5500u);
    CHECK(rig.send(frame(solid_fill(1, 0xFF00FF00, {{0, 0, 8, 8}}), 2)));
    CHECK(rig.out.at(4, 4) == 0xFF00FF00u && rig.out.at(23, 15) == 0xFF00FF00u);
    // Mapped again unscaled; deleted.
    CHECK(rig.send(map_surface(1, 0, 0)) && rig.send(frame(solid_fill(1, 0xFF0000FF, {{0, 0, 8, 8}}), 3)));
    CHECK(rig.out.at(0, 0) == 0xFF0000FFu && rig.out.at(23, 15) == 0xFF00FF00u);
    CHECK(rig.send(delete_surface(1)) && rig.send(delete_surface(2)));
  }
  {
    // Not valid: no surface, a zero target, too large, cut short or too long.
    TestAllocator b;
    for (int k = 0; k < 5; ++k) {
      Rig rig(b);
      CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 8, 8)));
      Bytes m = k == 0 ? scaled_output(2, 0, 0, 8, 8) : k == 1 ? scaled_output(1, 0, 0, 0, 8) : k == 2 ? scaled_output(1, 0, 0, 100000, 8) : scaled_output(1, 0, 0, 8, 8);
      if (k == 3) m.pop_back(), m[4] = uint8_t(m.size());
      if (k == 4) m.push_back(0), m[4] = uint8_t(m.size());
      CHECK(!rig.send(m) && rig.host.error == SessionError::Protocol);
    }
  }
  {
    // RemoteApp's windows: what changes inside the mapped part goes to the window (not to the output), and the end of the mapping is told.
    Rig rig(a);
    rig.out.windows = true;
    std::vector<Output::WindowUpdate>& u = rig.out.window_updates;
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 16, 16)));
    Bytes b;
    le16(b, 1), le64(b, 0x123456789Aull), le32(b, 10), le32(b, 12);
    CHECK(rig.send(pdu(GraphicsPipeline::kMapSurfaceToWindow, b)));
    CHECK(rig.send(frame(Bytes())) && u.size() == 1 && u[0].window == 0x123456789Aull && u[0].w == 10 && u[0].h == 12 && u[0].tw == 10 && u[0].th == 12 &&
          u[0].dirty == (std::array<int32_t, 4>{0, 0, 10, 12}));   // (all of it at first; unscaled: shown at the mapped size)
    const int changes = rig.out.changes;
    CHECK(rig.send(frame(solid_fill(1, 0xFF112233, {{4, 4, 16, 16}}), 2)));
    if (u.size() != 2) printf("  %zu window updates\n", u.size());
    CHECK(u.size() == 2 && u[1].dirty == (std::array<int32_t, 4>{4, 4, 10, 12}) && (u[1].first | 0xFF000000u) == 0xFF112233u);
    CHECK(rig.out.at(4, 4) != 0xFF112233u);   // (not drawn on the output)
    CHECK(rig.send(frame(solid_fill(1, 0xFF112233, {{12, 0, 16, 16}}), 3)) && u.size() == 2);   // (outside the mapped part)
    CHECK(rig.out.changes >= changes);
    Bytes sb;
    le16(sb, 1), le64(sb, 7), le32(sb, 16), le32(sb, 16), le32(sb, 32), le32(sb, 32);
    CHECK(rig.send(pdu(GraphicsPipeline::kMapSurfaceToScaledWindow, sb)));
    CHECK(rig.out.unmapped.size() == 1 && rig.out.unmapped[0] == 0x123456789Aull);
    CHECK(rig.send(frame(Bytes(), 4)) && u.size() == 3 && u[2].window == 7 && u[2].tw == 32 && u[2].th == 32);
    CHECK(rig.send(delete_surface(1)) && rig.out.unmapped.size() == 2 && rig.out.unmapped[1] == 7);
    // A mapped part larger than the surface; a scaled window of no size.
    CHECK(rig.send(create_surface(2, 8, 8)));
    Bytes d;
    le16(d, 2), le64(d, 9), le32(d, 9), le32(d, 8);
    CHECK(!rig.send(pdu(GraphicsPipeline::kMapSurfaceToWindow, d)) && rig.host.error == SessionError::Protocol);
    Rig rig2(a);
    rig2.out.windows = true;
    CHECK(rig2.send(create_surface(2, 8, 8)));
    Bytes z;
    le16(z, 2), le64(z, 9), le32(z, 8), le32(z, 8), le32(z, 0), le32(z, 8);
    CHECK(!rig2.send(pdu(GraphicsPipeline::kMapSurfaceToScaledWindow, z)) && rig2.host.error == SessionError::Protocol);
    // Without RemoteApp a mapping to a window is not taken.
    Rig rig3(a);
    CHECK(rig3.send(create_surface(2, 8, 8)));
    Bytes c;
    le16(c, 2), le64(c, 9), le32(c, 8), le32(c, 8);
    CHECK(!rig3.send(pdu(GraphicsPipeline::kMapSurfaceToWindow, c)) && rig3.host.error == SessionError::Unsupported);
  }
}

Bytes import_reply(const std::vector<uint16_t>& slots) {
  Bytes b;
  le16(b, uint32_t(slots.size()));
  for (uint16_t s : slots) le16(b, s);
  return pdu(GraphicsPipeline::kCacheImportReply, b);
}

void test_persistent() {
  TestAllocator a;
  filesystem::RamFileSystem fs(a);
  const Pixels p1 = pattern(4, 4, 11), p2 = pattern(6, 2, 12);
  {
    // A session that caches two pictures; they are kept at its end.
    PersistentBitmapStore store(a, fs, "Server.Example", 3389);
    CHECK(store.load() && store.entry_count() == 0);
    Rig rig(a, false);
    rig.gfx.set_persistent_store(&store);
    CHECK(rig.send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache)));
    const auto sent = rig.sent();
    CHECK(!sent.empty() && sent.back().first == GraphicsPipeline::kCacheImportOffer && sent.back().second == Bytes({0, 0}));   // (nothing kept yet)
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 16, 16)));
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecUncompressed, {0, 0, 4, 4}, raw_pixels(p1))));
    CHECK(rig.send(wire1(1, GraphicsPipeline::kCodecUncompressed, {4, 0, 10, 2}, raw_pixels(p2))));
    Bytes b;
    le16(b, 1), le64(b, 0xAAAA0000BBBB1111ull), le16(b, 3), rect16(b, {0, 0, 4, 4});
    CHECK(rig.send(pdu(GraphicsPipeline::kSurfaceToCache, b)));
    b.clear();
    le16(b, 1), le64(b, 0xCCCC0000DDDD2222ull), le16(b, 9), rect16(b, {4, 0, 10, 2});
    CHECK(rig.send(pdu(GraphicsPipeline::kSurfaceToCache, b)));
    CHECK(rig.send(cache_to_surface(3, 1, {{8, 8}})));   // (slot 3 used last)
    List<PersistentBitmapStore::Item> items(a);
    CHECK(rig.gfx.persistent_items(&items) && items.count() == 2);
    const uint32_t limits[PersistentBitmapStore::kSpaces] = {600, 600, 1024, 5461};
    CHECK(store.save(items.view(), limits));
  }
  {
    // The next session offers both, most recently used first; the server imports the first into slot 5 and draws with it.
    PersistentBitmapStore store(a, fs, "server.example", 3389);
    CHECK(store.load() && store.entry_count() == 2);
    Rig rig(a, false);
    rig.gfx.set_persistent_store(&store);
    CHECK(rig.send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache)));
    const auto sent = rig.sent();
    Bytes offer;
    le16(offer, 2), le64(offer, 0xAAAA0000BBBB1111ull), le32(offer, 64), le64(offer, 0xCCCC0000DDDD2222ull), le32(offer, 48);
    CHECK(!sent.empty() && sent.back().first == GraphicsPipeline::kCacheImportOffer && sent.back().second == offer);
    CHECK(rig.gfx.offered_entries() == 2);
    CHECK(rig.send(import_reply({5})));
    CHECK(rig.send(reset_graphics(64, 64)) && rig.send(create_surface(1, 16, 16)) && rig.send(cache_to_surface(5, 1, {{2, 3}})));
    CHECK(rig.surface_is(1, 2, 3, 4, 4, p1));
    CHECK(!rig.send(cache_to_surface(6, 1, {{0, 0}})));   // (the second was not imported)
  }
  {
    // Replies that do not fit the offer.
    PersistentBitmapStore store(a, fs, "server.example", 3389);
    const std::vector<std::vector<uint16_t>> bad = {{1, 2, 3}, {0}, {5000}};
    for (const auto& slots : bad) {
      Rig rig(a, false);
      rig.gfx.set_persistent_store(&store);
      CHECK(rig.send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache)));
      CHECK(!rig.send(import_reply(slots)) && rig.host.error == SessionError::Protocol);
    }
    Rig rig(a, false);
    rig.gfx.set_persistent_store(&store);
    CHECK(rig.send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache)));
    const Bytes good = import_reply({1, 2});
    damage(good, 64, 99, [&](const Bytes& m, bool) {
      Rig r2(a, false);
      r2.gfx.set_persistent_store(&store);
      (void)r2.send(caps_confirm(GraphicsPipeline::kVersion106, GraphicsPipeline::kFlagSmallCache));
      (void)r2.send(m);
      (void)r2.send(cache_to_surface(1, 1, {{0, 0}}));
    });
    CHECK(rig.send(good));
  }
  {
    // Without a store nothing is offered, and a reply is refused.
    Rig rig(a);
    CHECK(rig.gfx.offered_entries() == 0 && !rig.send(import_reply({1})));
  }
}

int main() {
  printf("flow\n");
  test_flow();
  printf("uncompressed, planar, alpha, RemoteFX\n");
  test_simple_codecs();
  printf("ClearCodec\n");
  test_clear();
  printf("RemoteFX Progressive\n");
  test_progressive();
  printf("AVC420, AVC444\n");
  test_avc();
  printf("colour matrices\n");
  test_color_matrices();
  printf("scaled output and windows\n");
  test_mappings();
  printf("persistent cache\n");
  test_persistent();
  printf("damage\n");
  test_damage();
  if (g_failed) {
    printf("%d FAILED\n", g_failed);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
