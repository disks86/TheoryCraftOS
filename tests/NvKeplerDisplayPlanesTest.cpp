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

// NvKeplerDisplayPlanes and NvKeplerScreen (NVE0Kepler.md 12; DisplayEvo.md 5.5, 5.6, 5.8, 6.3 to 6.5, 9.1 to 9.4, 10.2 to 10.4, 14) on the
// GK104 rig of FakeNvKeplerDisplayRig.hpp, with the display started with its planes. On top of the rig's core model, a model of the base
// and overlay channels written from 9.4 and 10.2: an UPDATE of a channel whose SET_CONTEXT_DMA_NOTIFIER is set writes BEGUN (status 1 in
// bits 31:30) with the next presentation count into the notifier the last SET_NOTIFIER_CONTROL named; the display interrupt's top-level
// status 0x610088 is derived from HEAD_INTR (bit 24 + h) and INTR_EXC (bit 1) as 5.6 describes, HEAD_INTR being write-one-to-clear.
//
// What is checked:
//   - bring-up: per head the base and overlay push buffers (4 KiB, 4 KiB aligned, VRAM target in CHAN_PUSH), the channels running, the
//     overlay-immediate and cursor PIO channels running (state 0x10000), the four handles bound in the RAMHT for user 1 + h and 5 + h with
//     the GF119 context word of the right objects, the block-linear ctxdma's words, the usage bounds sent to the core before the takeover's
//     UPDATE and armed by it;
//   - base flips (pitch and block-linear, vsync and immediate, the notifier copies alternating, BEGUN and the present count, the timeout
//     when the engine never answers) and disable; overlay flips, their position through the overlay-immediate channel; every refusal
//     sending nothing;
//   - the cursor: the image in the back buffer, the core's CONTROL_CURSOR / OFFSETS / CONTEXT_DMAS, the swap on the next image, hide, the
//     position through the cursor channel, the refusals;
//   - vblank: HEAD_INTR_EN reference counted, wait_vblank() through the polled interrupt, the timeout, the listener;
//   - exceptions: EXC_STAT decoded into the channel and head, counted, kept and handed to the listener, acknowledged; the control-index
//     mapping of 5.5 for every channel;
//   - the screen: a mode change parks the planes (base disabled before the core commit, the cursor hidden and shown again after it with its
//     offset), the listener told;
//   - failures: no memory for a push buffer, a base channel and a cursor channel that never start: the display runs without planes and
//     everything of the planes is given back; stop() takes the channels down and gives the memory back;
//   - threads: the exception record read while the interrupt side writes it (the sequence count gives whole records only).
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvKeplerDisplayRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"

using namespace nvkdisplaytest;
namespace me = hardware::nv_evo::evo;

namespace {

constexpr uint32_t kBegun = 0x40000000u;

struct Listener final : INvKeplerDisplayListener {
  std::vector<std::pair<uint32_t, uint64_t>> vblanks;
  std::vector<NvKeplerDisplayException> exceptions;
  std::vector<uint32_t> parked;
  void on_vblank(uint32_t head, uint64_t count) override { vblanks.push_back({head, count}); }
  void on_exception(const NvKeplerDisplayException& e) override { exceptions.push_back(e); }
  void on_planes_parked(uint32_t heads) override { parked.push_back(heads); }
};

// The plane-channel side of the engine model.
struct Planes {
  explicit Planes(Rig& r) : r(r) {
    r.planes = true;
    // 6.3: the push word names the plane channel's buffer; the model decodes it from VRAM (BAR2 views are VRAM itself).
    for (uint32_t ctrl = 1; ctrl <= 8; ++ctrl) {
      const uint32_t area = 0x640000 + ctrl * 0x1000;   // EVO2: user = ctrl for base and overlay
      r.fake.bar.define(0x610494 + ctrl * 0x10).on_write([this, area, ctrl](uint64_t v) {
        push_words[ctrl] = static_cast<uint32_t>(v);
        const uint64_t vram = (v & ~uint64_t{0xf}) << 8;   // target | address >> 8
        this->r.fake.attach_ring(area, ArrayView<const uint32_t>(reinterpret_cast<const uint32_t*>(this->r.vram.data() + vram), 1024));
      });
    }
    // 5.6: HEAD_INTR write-one-to-clear; the top-level status derived from what is pending.
    for (uint32_t h = 0; h < 4; ++h) r.fake.bar.define(0x6100bc + h * 0x800).write_one_to_clear();
    r.fake.bar.define(0x610088).on_read([this](uint64_t) {
      uint64_t v = this->r.fake.bar.peek(0x61009c) != 0 ? 0x2u : 0u;
      for (uint32_t h = 0; h < 4; ++h) v |= (this->r.fake.bar.peek(0x6100bc + h * 0x800) & 1u) << (24 + h);
      return v;
    });
    core_model = r.fake.on_method;
    r.fake.on_method = [this](uint32_t area, uint32_t method, uint32_t data) {
      if (area == this->r.user) {
        core_model(area, method, data);
        return;
      }
      Channel& c = channels[area];
      if (method == me::c917c::SetNotifierControl::offset()) c.notifier = (data >> 2 & 0x3ffu) * 4;
      if (method == me::c917c::SetContextDmaNotifier::offset()) c.notifier_ctxdma = data;
      if (method == 0x80) {
        ++c.updates;
        if (c.notifier_ctxdma != 0 && answer && this->r.display) {
          ++c.presents;
          this->r.display->sync_words()[c.notifier / 4] = kBegun | (c.presents & 0xffffu);
        }
      }
    };
  }
  void vblank(uint32_t head) { r.fake.bar.poke(0x6100bc + head * 0x800, 1); }
  uint32_t value(uint32_t area, uint32_t method, bool* found = nullptr) { return r.fake.method_value(area, method, found); }

  struct Channel {
    uint32_t notifier = 0, notifier_ctxdma = 0, updates = 0, presents = 0;
  };
  Rig& r;
  std::function<void(uint32_t, uint32_t, uint32_t)> core_model;
  std::map<uint32_t, Channel> channels;
  std::map<uint32_t, uint32_t> push_words;
  bool answer = true;
};

constexpr uint32_t kBase0 = 0x641000, kOverlay0 = 0x645000, kOverlayImm0 = 0x649000, kCursor0 = 0x64d000;

NvKeplerPlaneImage image_1080p(uint64_t vram) {
  NvKeplerPlaneImage i;
  i.vram = vram;
  i.width = 1920;
  i.height = 1080;
  i.pitch = 7680;
  return i;
}

void bring_up() {
  Rig r;
  Planes p(r);
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.planes_status() == S::Ok);
  NvKeplerDisplayPlanes* planes = d.planes();
  CHECK(planes != nullptr && planes->head_mask() == 0xf && d.screen() != nullptr);
  if (planes == nullptr) return;
  CHECK(r.memory.live == 3 + 8);
  ArrayView<const uint32_t> b = words(d.instance_block());
  for (uint32_t h = 0; h < 4; ++h) {
    const NvKeplerObject& base = planes->push(NvKeplerPlane::Base, h);
    const NvKeplerObject& overlay = planes->push(NvKeplerPlane::Overlay, h);
    CHECK(base.bytes == 0x1000 && (base.address & 0xfff) == 0 && overlay.bytes == 0x1000 && (overlay.address & 0xfff) == 0);
    CHECK(p.push_words[1 + h] == (1u | static_cast<uint32_t>(base.address >> 8)));
    CHECK(p.push_words[5 + h] == (1u | static_cast<uint32_t>(overlay.address >> 8)));
    CHECK((r.fake.bar.peek(0x610490 + (1 + h) * 0x10) & 3u) == 3u && (r.fake.bar.peek(0x610490 + (5 + h) * 0x10) & 3u) == 3u);
    CHECK((r.fake.bar.peek(0x610490 + (9 + h) * 0x10) & 0x30001u) == 0x10001u);
    CHECK((r.fake.bar.peek(0x610490 + (13 + h) * 0x10) & 0x30001u) == 0x10001u);
    // 6.5 GF119 context: object << 9 | user << 27 | 1.
    const uint32_t users[2] = {1 + h, 5 + h};
    for (const uint32_t user : users) {
      uint32_t context = 0;
      CHECK(ramht_find(b, 0xf0000000u, user, context) && context == (d.sync_ctxdma() << 9 | user << 27 | 1u));
      CHECK(ramht_find(b, 0xf0000001u, user, context) && context == (d.vram_ctxdma() << 9 | user << 27 | 1u));
      CHECK(ramht_find(b, 0xfb000000u, user, context) && context == (d.framebuffer_ctxdma() << 9 | user << 27 | 1u));
      CHECK(ramht_find(b, 0xfb0000feu, user, context) && context == (d.framebuffer_bl_ctxdma() << 9 | user << 27 | 1u));
    }
    // 10.4: the usage bounds in the core, applied by the takeover's UPDATE.
    ev::NvEvoMethodList expect;
    ev::NvEvoPlaneUsage usage;
    usage.base_bpp = 32, usage.base_lut = 0, usage.overlay_bpp = 32;
    CHECK(ev::nv_evo_plane_usage_bounds(r.evo, h, usage, expect) == ev::NvEvoStatus::Ok);
    for (uint32_t i = 0; i < expect.size(); ++i) {
      bool found = false;
      CHECK(r.fake.method_value(r.user, expect.offsets()[i], &found) == expect.data()[i] && found);
      CHECK(r.fake.bar.peek(0x640000 + expect.offsets()[i]) == expect.data()[i]);
    }
  }
  CHECK(r.fake.method_value(r.user, me::c917d::HeadSetBaseChannelUsageBounds::offset(0)) == 0x301u);   // USABLE, PIXEL_DEPTH BPP_32 (3 in bits 11:8), no LUT
  CHECK(ctxdma_matches(r, b, d.framebuffer_bl_ctxdma(), ev::nv_evo_framebuffer_ctxdma(r.evo, kVram, 0xfe)));
  CHECK(r.fake.decode_errors.empty());
  d.stop();
  CHECK(r.memory.live == 0);
  for (uint32_t ctrl = 1; ctrl <= 16; ++ctrl) CHECK((r.fake.bar.peek(0x610490 + ctrl * 0x10) & 3u) == 0);
}

void base_and_overlay() {
  Rig r;
  Planes p(r);
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.planes() != nullptr);
  if (d.planes() == nullptr) return;
  NvKeplerDisplayPlanes& planes = *d.planes();
  constexpr uint64_t kImage = 40 * kMiB;
  NvKeplerBaseFlip flip;
  flip.image = image_1080p(kImage);
  flip.wait = true;
  CHECK(planes.flip_base(0, flip) == S::Ok);
  CHECK(planes.enabled(NvKeplerPlane::Base, 0) && planes.flip_state(NvKeplerPlane::Base, 0) == ev::NvEvoNotifierState::Begun);
  CHECK(planes.present_count(NvKeplerPlane::Base, 0) == 1 && planes.notifier_offset(NvKeplerPlane::Base, 0) == 0x60);
  CHECK(p.value(kBase0, me::c917c::SetContextDmasIso::offset(0)) == 0xfb000000u);
  CHECK(p.value(kBase0, me::c917c::SurfaceSetOffset::offset(0, 0)) == static_cast<uint32_t>(kImage >> 8));
  CHECK(p.value(kBase0, me::c917c::SetContextDmaNotifier::offset()) == 0xf0000000u);
  CHECK(p.value(kBase0, me::c917c::SetBaseLutLo::offset()) == 0);   // LUT disabled: the usage bounds announce none
  const uint32_t vsync_present = p.value(kBase0, me::c917c::SetPresentControl::offset());
  // The next flip uses the other notifier copy; immediate (BEGIN_MODE differs), block-linear through the kind 0xfe ctxdma.
  flip.vsync = false;
  flip.image.block_linear = true;
  flip.image.block_height = 4;
  flip.image.pitch = 7680;
  CHECK(planes.flip_base(0, flip) == S::Ok && planes.notifier_offset(NvKeplerPlane::Base, 0) == 0x70);
  CHECK(p.value(kBase0, me::c917c::SetContextDmasIso::offset(0)) == 0xfb0000feu);
  CHECK(p.value(kBase0, me::c917c::SetPresentControl::offset()) != vsync_present);
  CHECK(planes.present_count(NvKeplerPlane::Base, 0) == 2);
  // Refusals send nothing.
  const size_t sent = r.fake.methods(kBase0).size();
  NvKeplerBaseFlip bad = flip;
  bad.image.format = 0xca;   // 64 bpp: above the usage bounds
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  bad = flip, bad.image.format = 0x22;   // a 907c code whose size the document does not give
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  bad = flip, bad.image.block_linear = false, bad.image.pitch = 4096;   // a row is 7680 bytes
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  bad = flip, bad.image.vram = kVram - 4 * kMiB;   // runs past VRAM
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  bad = flip, bad.image.vram = kImage + 0x80;   // not 256-byte aligned
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  bad = flip, bad.image.block_height = 6;
  CHECK(planes.flip_base(0, bad) == S::BadArgument);
  CHECK(planes.flip_base(4, flip) == S::BadArgument && planes.disable_base(7) == S::BadArgument);
  CHECK(r.fake.methods(kBase0).size() == sent);
  // A flip the engine never begins: sent, the wait runs out.
  p.answer = false;
  flip.wait = true;
  CHECK(planes.flip_base(1, flip) == S::Timeout && planes.enabled(NvKeplerPlane::Base, 1));
  CHECK(planes.flip_state(NvKeplerPlane::Base, 1) == ev::NvEvoNotifierState::NotBegun);
  p.answer = true;
  // Disable: ISO, notifier and semaphore handles 0.
  CHECK(planes.disable_base(0) == S::Ok && !planes.enabled(NvKeplerPlane::Base, 0));
  CHECK(p.value(kBase0, me::c917c::SetContextDmasIso::offset(0)) == 0 && p.value(kBase0, me::c917c::SetContextDmaNotifier::offset()) == 0);
  // The overlay: its flip, its position (overlay-immediate SET_POINTS_OUT(0) then UPDATE), disable.
  NvKeplerOverlayFlip o;
  o.image = image_1080p(kImage);
  o.image.width = 640, o.image.height = 480, o.image.pitch = 2560;
  o.src_x = 16, o.src_y = 8;
  o.wait = true;
  CHECK(planes.flip_overlay(2, o) == S::Ok && planes.enabled(NvKeplerPlane::Overlay, 2));
  CHECK(planes.notifier_offset(NvKeplerPlane::Overlay, 2) == 0x40 * (1 + 4 + 2) + 0x20);
  CHECK(p.value(kOverlay0 + 0x2000, me::c917e::SetContextDmasIso::offset(0)) == 0xfb000000u);
  CHECK(p.value(kOverlay0 + 0x2000, me::c917e::SetPointIn::offset()) == (8u << 16 | 16u));
  CHECK(planes.flip_state(NvKeplerPlane::Overlay, 2) == ev::NvEvoNotifierState::Begun);
  CHECK(planes.move_overlay(2, -10, 300) == S::Ok);
  CHECK(r.fake.bar.peek(kOverlayImm0 + 0x2000 + 0x84) == (300u << 16 | 0xfff6u));
  CHECK(!r.fake.bar.writes_to(kOverlayImm0 + 0x2000 + 0x80).empty());
  CHECK(planes.move_overlay(2, 40000, 0) == S::BadArgument);
  o.src_x = 640;   // outside the image
  CHECK(planes.flip_overlay(2, o) == S::BadArgument);
  o.src_x = 0, o.color_space = 3;
  CHECK(planes.flip_overlay(2, o) == S::BadArgument);
  CHECK(planes.disable_overlay(2) == S::Ok && !planes.enabled(NvKeplerPlane::Overlay, 2));
  CHECK(r.fake.decode_errors.empty());
}

void cursor() {
  Rig r;
  Planes p(r);
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.planes() != nullptr);
  if (d.planes() == nullptr) return;
  NvKeplerDisplayPlanes& planes = *d.planes();
  std::vector<uint32_t> argb(64 * 64);
  for (uint32_t i = 0; i < argb.size(); ++i) argb[i] = 0x80000000u | i;
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(argb.data(), argb.size()), 64) == S::Ok && planes.cursor_shown(0));
  const uint64_t first = planes.cursor_image(0);
  CHECK(first != 0 && (first & 0xfff) == 0 && r.memory.live == 3 + 8 + 2);
  CHECK(r.vram.read32(first) == argb[0] && r.vram.read32(first + 4 * 4095) == argb[4095]);
  // The core: CONTROL_CURSOR enabled with 64x64, CONTEXT_DMAS_CURSOR the VRAM ctxdma, OFFSETS_CURSOR the image >> 8, an UPDATE.
  using C = me::c917d::HeadSetControlCursor;
  const uint32_t control = p.value(r.user, C::offset(0));
  CHECK(C::kEnable.take(control) == C::kEnableEnable && C::kSize.take(control) == C::kSizeW64H64);
  CHECK(p.value(r.user, me::c917d::HeadSetContextDmasCursor::offset(0, 0)) == 0xf0000001u);
  CHECK(p.value(r.user, me::c917d::HeadSetOffsetsCursor::offset(0, 0)) == static_cast<uint32_t>(first >> 8));
  CHECK(r.fake.bar.peek(0x640000 + C::offset(0)) == control);   // armed by the UPDATE
  // The next image goes into the other buffer; 128x128 is Kepler's largest.
  std::vector<uint32_t> big(128 * 128, 0xff00ff00u);
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(big.data(), big.size()), 128) == S::Ok);
  const uint64_t second = planes.cursor_image(0);
  CHECK(second != first && r.vram.read32(second) == 0xff00ff00u && r.vram.read32(first) == argb[0]);
  CHECK(C::kSize.take(p.value(r.user, C::offset(0))) == C::kSizeW128H128);
  // Refusals.
  std::vector<uint32_t> huge(256 * 256);
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(huge.data(), huge.size()), 256) == S::BadArgument);
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(argb.data(), 100), 64) == S::BadArgument);
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(argb.data(), argb.size()), 48) == S::BadArgument);
  // Position: SET_CURSOR_HOT_SPOT_POINTS_OUT(0), then UPDATE.
  CHECK(planes.move_cursor(0, 100, -5) == S::Ok && r.fake.bar.peek(kCursor0 + 0x84) == (0xfffbu << 16 | 100u));
  CHECK(!r.fake.bar.writes_to(kCursor0 + 0x80).empty() && planes.move_cursor(0, 0, 70000) == S::BadArgument);
  CHECK(planes.hide_cursor(0) == S::Ok && !planes.cursor_shown(0) && C::kEnable.take(p.value(r.user, C::offset(0))) == 0);
  // No memory for the buffers of another head.
  r.memory.allocations_left = 0;
  CHECK(planes.set_cursor(1, ArrayView<const uint32_t>(argb.data(), argb.size()), 64) == S::OutOfMemory && !planes.cursor_shown(1));
  r.memory.allocations_left = -1;
  d.stop();
  CHECK(r.memory.live == 0);
}

void vblank_and_exceptions() {
  Rig r;
  Planes p(r);
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.planes() != nullptr);
  if (d.planes() == nullptr) return;
  NvKeplerDisplayPlanes& planes = *d.planes();
  Listener listener;
  planes.set_listener(&listener);
  // HEAD_INTR_EN bit 0, reference counted.
  CHECK(planes.vblank_get(1) == S::Ok && (r.fake.bar.peek(0x6100c0 + 0x800) & 1u) == 1u);
  CHECK(planes.vblank_get(1) == S::Ok);
  planes.vblank_put(1);
  CHECK((r.fake.bar.peek(0x6100c0 + 0x800) & 1u) == 1u);
  planes.vblank_put(1);
  CHECK((r.fake.bar.peek(0x6100c0 + 0x800) & 1u) == 0u);
  // A vblank 5 ms on: found by the wait's polling, counted, handed on, acknowledged.
  r.fake.time.at(5000, [&] { p.vblank(1); });
  CHECK(planes.wait_vblank(1, 100'000) == S::Ok && planes.vblank_count(1) == 1);
  CHECK(listener.vblanks.size() == 1 && listener.vblanks[0].first == 1 && listener.vblanks[0].second == 1);
  CHECK(r.fake.bar.peek(0x6100bc + 0x800) == 0 && (r.fake.bar.peek(0x6100c0 + 0x800) & 1u) == 0u);
  CHECK(planes.wait_vblank(1, 20'000) == S::Timeout && planes.vblank_count(1) == 1);
  CHECK(planes.wait_vblank(5, 1000) == S::BadArgument);
  // Through the PDISP handler: a vblank on head 2 and an INVALID_STATE exception of the base channel of head 2 (ctrl 3) at method 0xc0.
  p.vblank(2);
  r.fake.bar.poke(0x6101f0 + 3 * 12, 5u << 12 | 0xc0u);
  r.fake.bar.poke(0x6101f4 + 3 * 12, 0x1234);
  r.fake.bar.poke(0x61009c, 1u << 3);
  CHECK(d.interrupt());
  CHECK(planes.vblank_count(2) == 1 && planes.exception_count(NvKeplerDisplayChannel::Base) == 1);
  const NvKeplerDisplayException e = planes.last_exception();
  CHECK(e.channel == NvKeplerDisplayChannel::Base && e.head == 2 && e.chid == 3 && e.method == 0xc0 && e.data == 0x1234);
  CHECK(e.type == ev::NvEvoErrorType::InvalidState);
  CHECK(listener.exceptions.size() == 1 && listener.exceptions[0].channel == NvKeplerDisplayChannel::Base);
  CHECK(r.fake.bar.peek(0x61009c) == 0 && r.fake.bar.peek(0x6101f0 + 3 * 12) == 0x90000000u);
  // 5.5: the control index of every channel.
  const struct {
    uint32_t chid;
    NvKeplerDisplayChannel channel;
    uint32_t head;
  } map[] = {{0, NvKeplerDisplayChannel::Core, 0},       {1, NvKeplerDisplayChannel::Base, 0},        {4, NvKeplerDisplayChannel::Base, 3},
             {5, NvKeplerDisplayChannel::Overlay, 0},    {8, NvKeplerDisplayChannel::Overlay, 3},     {9, NvKeplerDisplayChannel::OverlayImm, 0},
             {12, NvKeplerDisplayChannel::OverlayImm, 3}, {13, NvKeplerDisplayChannel::Cursor, 0},    {16, NvKeplerDisplayChannel::Cursor, 3},
             {17, NvKeplerDisplayChannel::Unknown, 0}};
  for (const auto& m : map) {
    ev::NvEvoException x;
    x.chid = m.chid;
    const NvKeplerDisplayException y = nvk_display_exception(x);
    CHECK(y.channel == m.channel && y.head == m.head);
  }
  planes.set_listener(nullptr);
}

void screen_parks() {
  Rig r;
  Planes p(r);
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.planes() != nullptr && d.lit());
  if (d.planes() == nullptr) return;
  NvKeplerDisplayPlanes& planes = *d.planes();
  NvKeplerScreen& screen = *d.screen();
  Listener listener;
  planes.set_listener(&listener);
  CHECK(screen.width() == 1920 && screen.monitor_source() == static_cast<hardware::IMonitorSource*>(&screen));
  NvKeplerBaseFlip flip;
  flip.image = image_1080p(40 * kMiB);
  CHECK(planes.flip_base(0, flip) == S::Ok);
  std::vector<uint32_t> argb(32 * 32, 0xffffffffu);
  CHECK(planes.set_cursor(0, ArrayView<const uint32_t>(argb.data(), argb.size()), 32) == S::Ok);
  const uint64_t cursor = planes.cursor_image(0);
  // The vblank the park waits for, 1 ms after the disable.
  r.fake.time.at(1000, [&] { p.vblank(0); });
  const size_t core_before = r.fake.methods(r.user).size();
  (void)screen.set_mode(screen.current_mode());
  CHECK(planes.parks() == 1 && !planes.enabled(NvKeplerPlane::Base, 0) && planes.cursor_shown(0) && planes.cursor_image(0) == cursor);
  CHECK(listener.parked.size() == 1 && listener.parked[0] == 1u);
  CHECK(p.value(kBase0, me::c917c::SetContextDmasIso::offset(0)) == 0);
  // In the core: the cursor disabled first, then (after the display device's methods) enabled again with its offset.
  const auto& core = r.fake.methods(r.user);
  using C = me::c917d::HeadSetControlCursor;
  size_t disabled_at = core.size(), enabled_at = core.size();
  for (size_t i = core_before; i < core.size(); ++i) {
    if (core[i].method != C::offset(0)) continue;
    if (C::kEnable.take(core[i].data) == 0 && disabled_at == core.size()) disabled_at = i;
    if (C::kEnable.take(core[i].data) == 1) enabled_at = i;
  }
  CHECK(disabled_at < enabled_at && enabled_at < core.size());
  CHECK(p.value(r.user, me::c917d::HeadSetOffsetsCursor::offset(0, 0)) == static_cast<uint32_t>(cursor >> 8));
  // Nothing enabled: a park changes nothing in the planes.
  CHECK(planes.hide_cursor(0) == S::Ok);
  const size_t base_before = r.fake.methods(kBase0).size();
  (void)screen.refresh_connectors();
  CHECK(planes.parks() == 2 && r.fake.methods(kBase0).size() == base_before && listener.parked.size() == 1 && !planes.cursor_shown(0));
  planes.set_listener(nullptr);
}

void failures() {
  {
    // No memory for the first plane push buffer: the display runs without planes, the planes' objects given back.
    Rig r;
    Planes p(r);
    r.memory.allocations_left = 3;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.planes() == nullptr && d.planes_status() == S::OutOfMemory && d.planes_step() == NvKeplerPlanesStep::Memory);
    CHECK(d.lit() && d.screen() != nullptr && r.memory.live == 3 && d.screen()->planes() == nullptr);
    d.stop();
    CHECK(r.memory.live == 0);
  }
  {
    // The base channel of head 1 never starts (CTRL bit 31 stays set): the others it started are stopped again.
    Rig r;
    Planes p(r);
    r.fake.stick_channel(2);
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.planes() == nullptr && d.planes_status() == S::Timeout && d.planes_step() == NvKeplerPlanesStep::Base);
    CHECK(r.memory.live == 3 && (r.fake.bar.peek(0x610490 + 1 * 0x10) & 3u) == 0 && (r.fake.bar.peek(0x610490 + 5 * 0x10) & 3u) == 0);
  }
  {
    // The cursor channel of head 0 never reaches its running state.
    Rig r;
    Planes p(r);
    r.fake.stick_channel(13);
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.planes() == nullptr && d.planes_status() == S::Timeout && d.planes_step() == NvKeplerPlanesStep::Cursor);
    CHECK(r.memory.live == 3 && d.lit());
  }
  {
    // Switched off: no plane channel touched, the RAMHT holds the core's entries only.
    Rig r;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.planes() == nullptr && d.planes_status() == S::Unsupported && r.memory.live == 3);
    CHECK(r.fake.bar.writes_to(0x610490 + 0x10).empty());
    uint32_t context = 0;
    CHECK(!ramht_find(words(d.instance_block()), 0xf0000000u, 1, context));
  }
  {
    // Bad configurations of the planes themselves.
    NvKeplerDisplayPlanes planes(NvKeplerDisplayPlanesConfig{});
    CHECK(planes.start() == S::BadArgument && planes.step() == NvKeplerPlanesStep::Config && !planes.running());
    NvKeplerBaseFlip flip;
    CHECK(planes.flip_base(0, flip) == S::BadState && planes.vblank_get(0) == S::BadState && planes.move_cursor(0, 0, 0) == S::BadState);
  }
}

// The exception record under the sequence count: a writer thread hands records whose four words agree (method, data and code all equal
// the record's number), reader threads must never see a mixed record.
void exception_record_threads() {
  NvKeplerDisplayPlanes planes(NvKeplerDisplayPlanesConfig{});
  std::atomic<bool> done{false};
  std::atomic<uint32_t> torn{0}, reads{0};
  std::thread writer([&] {
    for (uint32_t i = 1; i <= 200000; ++i) {
      ev::NvEvoEvents events;
      events.exception_count = 1;
      events.exceptions[0].chid = 1 + (i & 3);
      events.exceptions[0].method = (i & 0x3ff) << 2;
      events.exceptions[0].data = (i & 0x3ff) << 2;
      events.exceptions[0].code = (i & 0x3ff) << 2;
      events.exceptions[0].type = ev::NvEvoErrorType::InvalidArgument;
      planes.on_events(events);
    }
    done = true;
  });
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&] {
      while (!done) {
        const NvKeplerDisplayException e = planes.last_exception();
        reads.fetch_add(1, std::memory_order_relaxed);
        if (e.chid == 0) continue;   // nothing written yet
        if (e.method != e.data || e.data != e.code || e.head != e.chid - 1 || e.type != ev::NvEvoErrorType::InvalidArgument) torn.fetch_add(1);
      }
    });
  }
  writer.join();
  for (std::thread& t : readers) t.join();
  CHECK(torn == 0 && reads > 0 && planes.exception_count(NvKeplerDisplayChannel::Base) == 200000);
}

}  // namespace

int main() {
  bring_up();
  base_and_overlay();
  cursor();
  vblank_and_exceptions();
  screen_parks();
  failures();
  exception_record_threads();
  return nvktest::report("NvKeplerDisplayPlanesTest");
}
