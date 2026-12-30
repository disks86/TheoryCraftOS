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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplayPlanes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplay.hpp"

namespace hardware::nv_kepler {

namespace ev = nv_evo;
using S = NvKeplerStatus;
using ES = ev::NvEvoStatus;

namespace {

// See NvKeplerDisplay.cpp: instance-heap objects are page aligned, whole pages long and mapped until released, so the word view is
// checked once here for size and alignment and every access after goes through the bounds-checked view.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// Bytes per pixel of the 9.1 scanout formats a plane may show; 0 for a code whose size the document does not give.
constexpr uint32_t format_bytes(uint8_t format) {
  switch (format) {
    case 0x1e: return 1;                                   // I8
    case 0xe8: case 0xe9: case 0x28: case 0x29: return 2;  // R5G6B5, A1R5G5B5, the packed 4:2:2 YUV codes
    case 0xcf: case 0xd5: case 0xd1: case 0xdf: return 4;  // A8R8G8B8, A8B8G8R8, A2B10G10R10, A2R10G10B10
    case 0xca: case 0xc6: return 8;                        // FP16, R16G16B16A16
    default: return 0;
  }
}

constexpr uint32_t kGobRows = 8;   // a Fermi/Kepler GOB is 64 bytes by 8 rows (9.1)
constexpr uint64_t kPollUs = 500;

constexpr uint32_t pack_exception(const NvKeplerDisplayException& e) {
  return uint32_t{static_cast<uint8_t>(e.channel)} | (e.head & 0xffu) << 8 | (e.chid & 0xffu) << 16 | uint32_t{static_cast<uint8_t>(e.type)} << 24;
}

}  // namespace

const char* nvk_display_channel_name(NvKeplerDisplayChannel channel) {
  switch (channel) {
    case NvKeplerDisplayChannel::Core: return "core";
    case NvKeplerDisplayChannel::Base: return "base";
    case NvKeplerDisplayChannel::Overlay: return "overlay";
    case NvKeplerDisplayChannel::OverlayImm: return "overlay-immediate";
    case NvKeplerDisplayChannel::Cursor: return "cursor";
    case NvKeplerDisplayChannel::Unknown: return "unknown";
  }
  return "unknown";
}

NvKeplerDisplayException nvk_display_exception(const ev::NvEvoException& e) {
  NvKeplerDisplayException out;
  out.chid = e.chid;
  out.method = e.method;
  out.type = e.type;
  out.data = e.data;
  out.code = e.code;
  // DisplayEvo.md 5.5, GF119 to GP100: core 0, base 1 + h, overlay 5 + h, overlay-imm 9 + h, cursor 13 + h.
  if (e.chid == 0) {
    out.channel = NvKeplerDisplayChannel::Core;
  } else if (e.chid <= 16) {
    static constexpr NvKeplerDisplayChannel kKinds[4] = {NvKeplerDisplayChannel::Base, NvKeplerDisplayChannel::Overlay,
                                                         NvKeplerDisplayChannel::OverlayImm, NvKeplerDisplayChannel::Cursor};
    out.channel = kKinds[(e.chid - 1) / 4];
    out.head = (e.chid - 1) % 4;
  }
  return out;
}

// --- Bring-up ----------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus NvKeplerDisplayPlanes::fail(NvKeplerPlanesStep step, NvKeplerStatus status) {
  teardown();
  step_ = step;
  return status;
}

NvKeplerStatus NvKeplerDisplayPlanes::start() {
  if (running_) [[unlikely]] return S::BadState;
  step_ = NvKeplerPlanesStep::None;
  const NvKeplerDisplayPlanesConfig& c = config_;
  if (!c.chip || !c.bar0 || !c.time || !c.memory || !c.engine || !c.instance || !c.irq || !c.core || c.sync.size() != ev::sync::kBytes / 4 ||
      c.head_mask == 0 || (c.head_mask >> kNvKeplerDisplayHeads) != 0 || c.vram_bytes == 0 || c.chip->family != ev::NvEvoFamily::Evo2) [[unlikely]] {
    return fail(NvKeplerPlanesStep::Config, S::BadArgument);
  }
  // The channel IDs of every head (5.5) and the RAMHT entries of the two DMA channels (6.5).
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    if ((c.head_mask >> h & 1u) == 0) continue;
    Head& head = heads_[h];
    ES e = ev::nv_evo_channel(*c.chip, ev::NvEvoChannelKind::Base, h, head.base.id);
    if (e == ES::Ok) e = ev::nv_evo_channel(*c.chip, ev::NvEvoChannelKind::Overlay, h, head.overlay.id);
    if (e == ES::Ok) e = ev::nv_evo_channel(*c.chip, ev::NvEvoChannelKind::OverlayImm, h, head.overlay_imm);
    if (e == ES::Ok) e = ev::nv_evo_channel(*c.chip, ev::NvEvoChannelKind::Cursor, h, head.cursor);
    if (e != ES::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::Config, nvk_display_status(e));
    S status = bind_channel(head.base.id.user);
    if (status == S::Ok) status = bind_channel(head.overlay.id.user);
    if (status != S::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::Bind, status);
  }
  // The CPU wrote the RAMHT through BAR2: flushed before a channel can look a handle up.
  S status = c.memory->flush();
  if (status != S::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::Bind, status);
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    if ((c.head_mask >> h & 1u) == 0) continue;
    Head& head = heads_[h];
    status = start_plane(head.base, ev::NvEvoChannelKind::Base);
    if (status != S::Ok) [[unlikely]] return status;
    status = start_plane(head.overlay, ev::NvEvoChannelKind::Overlay);
    if (status != S::Ok) [[unlikely]] return status;
    ES e = c.engine->start_pio(head.overlay_imm);
    if (e != ES::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::OverlayImm, nvk_display_status(e));
    head.overlay_imm_started = true;
    e = c.engine->start_pio(head.cursor);
    if (e != ES::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::Cursor, nvk_display_status(e));
    head.cursor_started = true;
  }
  status = usage_bounds();
  if (status != S::Ok) [[unlikely]] return fail(NvKeplerPlanesStep::UsageBounds, status);
  running_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplayPlanes::bind_channel(uint32_t user) {
  ev::NvEvoInstance& block = *config_.instance;
  ES e = block.bind(ev::kNvEvoHandleSyncBuffer, user, config_.sync_ctxdma);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleVram, user, config_.vram_ctxdma);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(0x00), user, config_.framebuffer_ctxdma);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(0xfe), user, config_.framebuffer_bl_ctxdma);
  return nvk_display_status(e);
}

NvKeplerStatus NvKeplerDisplayPlanes::start_plane(PlaneChannel& plane, ev::NvEvoChannelKind kind) {
  const NvKeplerDisplayPlanesConfig& c = config_;
  const NvKeplerPlanesStep step = kind == ev::NvEvoChannelKind::Base ? NvKeplerPlanesStep::Base : NvKeplerPlanesStep::Overlay;
  // 6.3: one 4 KiB page, 4 KiB aligned, here in VRAM (target 1).
  const Optional<NvKeplerObject> object = c.memory->allocate(ev::kNvEvoPushBytes, ev::kNvEvoPushBytes);
  if (!object.has_value()) [[unlikely]] return fail(NvKeplerPlanesStep::Memory, S::OutOfMemory);
  plane.push_object = object.value();
  plane.words = words_of(plane.push_object.view);
  if (plane.words.size() != ev::kNvEvoPushBytes / 4) [[unlikely]] return fail(NvKeplerPlanesStep::Memory, S::BadArgument);
  plane.push.emplace(*c.chip, *c.bar0, *c.time, ev::nv_evo_user_area(*c.chip, plane.id), plane.words, ev::NvEvoMemory::Vram);
  const ES e = c.engine->start_dma(plane.id, plane.push_object.address, ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail(step, nvk_display_status(e));
  plane.started = true;
  plane.push->restart(0);
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplayPlanes::usage_bounds() {
  // 10.4: the core announces the depth the base and overlay of each head may fetch. 32 bpp and no LUT: the display device programs no
  // head LUT, so a plane may not use one (SET_BASE_LUT_LO DISABLE, the overlay LUT off).
  ev::NvEvoPlaneUsage usage;
  usage.base_bpp = kNvKeplerPlaneBpp;
  usage.base_lut = 0;
  usage.output_lut = 0;
  usage.overlay_bpp = kNvKeplerPlaneBpp;
  usage.overlay_lut = 0;
  ev::NvEvoMethodList list;
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    if ((config_.head_mask >> h & 1u) == 0) continue;
    const ES e = ev::nv_evo_plane_usage_bounds(*config_.chip, h, usage, list);
    if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  }
  ES e = list.submit(*config_.core);
  if (e == ES::Ok) e = config_.core->kick();
  return nvk_display_status(e);
}

// --- Teardown ----------------------------------------------------------------------------------------------------------------------------

void NvKeplerDisplayPlanes::release(NvKeplerObject& object) {
  if (object.valid()) config_.memory->release(object);
  object = NvKeplerObject{};
}

void NvKeplerDisplayPlanes::stop() {
  if (!running_) return;
  kernel::ScopedMutex lock(mutex_);
  teardown();
  step_ = NvKeplerPlanesStep::None;
}

void NvKeplerDisplayPlanes::teardown() {
  const bool was_running = running_;
  running_ = false;
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    Head& head = heads_[h];
    if (was_running) {
      // What the planes show goes; the core's own surface (the display device's picture) stays, as at 7.4.
      if (head.base.enabled) (void)disable_locked(head.base, false);
      if (head.overlay.enabled) (void)disable_locked(head.overlay, true);
      if (head.cursor_shown) (void)cursor_core_locked(h, false);
      if (head.vblank_refs != 0) (void)ev::nv_evo_set_vblank(*config_.bar0, *config_.chip, config_.interrupts, h, false);
    }
    if (head.base.started) {
      uint32_t saved = 0;
      (void)config_.engine->stop_dma(head.base.id, saved);   // a channel that does not go idle is taken down by the engine fini after
    }
    if (head.overlay.started) {
      uint32_t saved = 0;
      (void)config_.engine->stop_dma(head.overlay.id, saved);
    }
    if (head.overlay_imm_started) (void)config_.engine->stop_pio(head.overlay_imm);
    if (head.cursor_started) (void)config_.engine->stop_pio(head.cursor);
    head.base.push.reset();
    head.overlay.push.reset();
    if (config_.memory) {
      release(head.base.push_object);
      release(head.overlay.push_object);
      release(head.cursor_buffers[0]);
      release(head.cursor_buffers[1]);
    }
    PlaneChannel* const planes[2] = {&head.base, &head.overlay};
    for (PlaneChannel* plane : planes) {
      plane->words = {};
      plane->started = plane->enabled = plane->flipped = false;
      plane->copy = 0;
    }
    head.overlay_imm_started = head.cursor_started = false;
    head.cursor_front = head.cursor_size = 0;
    head.cursor_shown = head.cursor_parked = false;
    head.vblank_refs = 0;
  }
  parked_heads_ = 0;
}

// --- Planes ------------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus NvKeplerDisplayPlanes::surface(const NvKeplerPlaneImage& image, ev::NvEvoPlaneSurface& out) const {
  const uint32_t bytes_per_pixel = format_bytes(image.format);
  if (bytes_per_pixel == 0 || bytes_per_pixel * 8 > kNvKeplerPlaneBpp || image.width == 0 || image.height == 0 ||
      uint64_t{image.width} * bytes_per_pixel > image.pitch || image.block_height > 5) [[unlikely]] {
    return S::BadArgument;
  }
  // The rows the engine fetches: block-linear surfaces are whole blocks of 8 << block_height rows.
  uint64_t rows = image.height;
  if (image.block_linear) {
    const uint64_t block_rows = uint64_t{kGobRows} << image.block_height;
    rows = (rows + block_rows - 1) & ~(block_rows - 1);
  }
  const uint64_t bytes = rows * image.pitch;   // at most 2^31 rows x 2^32 bytes: no wrap in 64 bits
  if (image.vram > config_.vram_bytes || bytes > config_.vram_bytes - image.vram) [[unlikely]] return S::BadArgument;
  out = ev::NvEvoPlaneSurface{};
  out.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(image.block_linear ? 0xfe : 0x00), image.vram, ev::surface_target::kVram};
  out.width = image.width;
  out.height = image.height;
  out.pitch = image.pitch;
  out.block_linear = image.block_linear;
  out.block_height = image.block_height;
  out.format = image.format;
  out.kind = 0;   // 917c/917e: the ctxdma carries the kind
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplayPlanes::commit_flip(PlaneChannel& plane, const ev::NvEvoMethodList& methods, uint32_t notifier, uint32_t copy,
                                                   bool wait) {
  // The notifier is reset before the flip is sent, whether or not it is waited for (9.4), so flip_state() reads this flip's progress.
  ES e = ev::nv_evo_flip_notifier_reset(*config_.chip, config_.sync, notifier);
  if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  ev::NvEvoCommitPlane p;
  p.push = &plane.push.value();
  p.methods = &methods;
  p.wait_begun = wait;
  p.notifier_offset = notifier;
  ev::NvEvoCommit commit;
  commit.core = nullptr;
  commit.wait_core = false;
  commit.planes = ArrayView<const ev::NvEvoCommitPlane>(&p, 1);
  plane.copy = copy;
  plane.flipped = true;
  e = ev::nv_evo_commit(*config_.chip, *config_.core, commit, config_.sync, *config_.time);
  // A flip that was sent is in the channel even when its wait ran out: the plane counts as enabled.
  if (e == ES::Ok || e == ES::Timeout) plane.enabled = true;
  return nvk_display_status(e);
}

NvKeplerStatus NvKeplerDisplayPlanes::flip_base(uint32_t head, const NvKeplerBaseFlip& flip) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  ev::NvEvoBaseFlip f;
  S status = surface(flip.image, f.surface);
  if (status != S::Ok) [[unlikely]] return status;
  PlaneChannel& plane = heads_[head].base;
  const uint32_t copy = plane.flipped ? plane.copy ^ 1u : 0u;
  const uint32_t slot = ev::nv_evo_sync_slot(*config_.chip, ev::NvEvoChannelKind::Base, head);
  f.enable = true;
  f.vsync = flip.vsync;
  f.use_core_lut = false;
  f.sync.notifier = true;
  f.sync.notifier_offset = ev::nv_evo_sync_notifier_offset(slot, copy);
  ev::NvEvoMethodList list;
  ES e = ev::nv_evo_base_flip(*config_.chip, f, list);
  if (e == ES::Ok) e = ev::nv_evo_base_update(*config_.chip, false, list);
  if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  return commit_flip(plane, list, f.sync.notifier_offset, copy, flip.wait);
}

NvKeplerStatus NvKeplerDisplayPlanes::flip_overlay(uint32_t head, const NvKeplerOverlayFlip& flip) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head) || flip.color_space > 2) [[unlikely]] return S::BadArgument;
  ev::NvEvoOverlayFlip f;
  S status = surface(flip.image, f.surface);
  if (status != S::Ok) [[unlikely]] return status;
  if (flip.src_x >= flip.image.width || flip.src_y >= flip.image.height) [[unlikely]] return S::BadArgument;
  f.surface.color_space = flip.color_space;
  PlaneChannel& plane = heads_[head].overlay;
  const uint32_t copy = plane.flipped ? plane.copy ^ 1u : 0u;
  const uint32_t slot = ev::nv_evo_sync_slot(*config_.chip, ev::NvEvoChannelKind::Overlay, head);
  f.enable = true;
  f.vsync = flip.vsync;
  f.src_x = flip.src_x;
  f.src_y = flip.src_y;
  f.out_width = flip.out_width;
  f.composition = flip.composition;
  f.key_color = flip.key_color;
  f.key_mask = flip.key_mask;
  f.sync.notifier = true;
  f.sync.notifier_offset = ev::nv_evo_sync_notifier_offset(slot, copy);
  ev::NvEvoMethodList list;
  ES e = ev::nv_evo_overlay_flip(*config_.chip, f, list);
  if (e == ES::Ok) e = ev::nv_evo_overlay_update(*config_.chip, false, list);
  if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  return commit_flip(plane, list, f.sync.notifier_offset, copy, flip.wait);
}

NvKeplerStatus NvKeplerDisplayPlanes::disable_locked(PlaneChannel& plane, bool overlay) {
  // 10.3 step 1: non-tearing, ISO, notifier and semaphore handles 0, then the plane's UPDATE (no core interlock).
  ev::NvEvoMethodList list;
  ES e;
  if (overlay) {
    ev::NvEvoOverlayFlip f;
    f.enable = false;
    e = ev::nv_evo_overlay_flip(*config_.chip, f, list);
    if (e == ES::Ok) e = ev::nv_evo_overlay_update(*config_.chip, false, list);
  } else {
    ev::NvEvoBaseFlip f;
    f.enable = false;
    e = ev::nv_evo_base_flip(*config_.chip, f, list);
    if (e == ES::Ok) e = ev::nv_evo_base_update(*config_.chip, false, list);
  }
  if (e == ES::Ok) e = list.submit(plane.push.value());
  if (e == ES::Ok) e = plane.push->kick();
  if (e == ES::Ok) plane.enabled = false;
  return nvk_display_status(e);
}

NvKeplerStatus NvKeplerDisplayPlanes::disable_base(uint32_t head) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  return disable_locked(heads_[head].base, false);
}

NvKeplerStatus NvKeplerDisplayPlanes::disable_overlay(uint32_t head) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  return disable_locked(heads_[head].overlay, true);
}

NvKeplerStatus NvKeplerDisplayPlanes::move_overlay(uint32_t head, int32_t x, int32_t y) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  return nvk_display_status(ev::nv_evo_overlay_move(*config_.engine, *config_.chip, head, x, y));
}

bool NvKeplerDisplayPlanes::enabled(NvKeplerPlane plane, uint32_t head) const {
  kernel::ScopedMutex lock(mutex_);
  return valid_head(head) && plane_of(plane, head).enabled;
}

uint32_t NvKeplerDisplayPlanes::notifier_offset(NvKeplerPlane plane, uint32_t head) const {
  if (head >= kNvKeplerDisplayHeads) [[unlikely]] return 0;
  const ev::NvEvoChannelKind kind = plane == NvKeplerPlane::Base ? ev::NvEvoChannelKind::Base : ev::NvEvoChannelKind::Overlay;
  return ev::nv_evo_sync_notifier_offset(ev::nv_evo_sync_slot(*config_.chip, kind, head), plane_of(plane, head).copy);
}

ev::NvEvoNotifierState NvKeplerDisplayPlanes::flip_state(NvKeplerPlane plane, uint32_t head) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid_head(head) || !plane_of(plane, head).flipped) return ev::NvEvoNotifierState::NotBegun;
  return ev::nv_evo_flip_notifier_state(*config_.chip, config_.sync, notifier_offset(plane, head));
}

uint32_t NvKeplerDisplayPlanes::present_count(NvKeplerPlane plane, uint32_t head) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid_head(head) || !plane_of(plane, head).flipped) return 0;
  return ev::nv_evo_flip_notifier_count(*config_.chip, config_.sync, notifier_offset(plane, head));
}

// --- Cursor ------------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus NvKeplerDisplayPlanes::cursor_core_locked(uint32_t head, bool enable) {
  // 9.2 and 12.2.2: CONTROL_CURSOR (A8R8G8B8, the size, hot spot 0, alpha blend), CONTEXT_DMA_CURSOR = the VRAM ctxdma and
  // OFFSET_CURSOR; a cursor-only change: the core UPDATE without NOTIFY, not waited for (10.3 step 9).
  Head& h = heads_[head];
  ev::NvEvoCursor cursor;
  cursor.enable = enable;
  cursor.size = h.cursor_size != 0 ? h.cursor_size : 32;
  cursor.image = ev::NvEvoSurfaceRef{ev::kNvEvoVramCtxDma, h.cursor_buffers[h.cursor_front].address, ev::surface_target::kVram};
  ev::NvEvoMethodList list;
  ES e = ev::nv_evo_head_cursor(*config_.chip, head, cursor, list);
  if (e == ES::Ok) e = ev::nv_evo_core_update(*config_.chip, ev::NvEvoCoreInterlock{}, false, ev::kNvEvoCoreNotifierOffset, list);
  if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  ev::NvEvoCommit commit;
  commit.core = &list;
  commit.wait_core = false;
  e = ev::nv_evo_commit(*config_.chip, *config_.core, commit, config_.sync, *config_.time);
  return nvk_display_status(e);
}

NvKeplerStatus NvKeplerDisplayPlanes::set_cursor(uint32_t head, ArrayView<const uint32_t> argb, uint32_t size) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  const uint32_t largest = ev::nv_evo_cursor_max_size(*config_.chip);
  const uint32_t limit = largest < kNvKeplerCursorMax ? largest : kNvKeplerCursorMax;
  if (!valid_head(head) || (size != 32 && size != 64 && size != 128) || size > limit || argb.size() != size_t{size} * size) [[unlikely]] {
    return S::BadArgument;
  }
  Head& h = heads_[head];
  // Two buffers per head, each large enough for the largest image, page aligned (9.2: Kepler cursor images stay within 4 KiB pages).
  for (NvKeplerObject& buffer : h.cursor_buffers) {
    if (buffer.valid()) continue;
    const Optional<NvKeplerObject> object = config_.memory->allocate(kNvKeplerCursorBytes, 0x1000);
    if (!object.has_value()) [[unlikely]] return S::OutOfMemory;
    buffer = object.value();
    if (buffer.view.size() < kNvKeplerCursorBytes) [[unlikely]] {
      release(buffer);
      return S::BadArgument;
    }
  }
  // The image goes into the buffer that is not on screen (the shown one stays whole until the core switches).
  const uint32_t back = h.cursor_shown ? h.cursor_front ^ 1u : h.cursor_front;
  ByteView view = h.cursor_buffers[back].view;
  size_t at = 0;
  for (const uint32_t pixel : argb) {   // packed rows, pitch = size * 4 (9.2), little-endian A8R8G8B8
    view[at + 0] = static_cast<uint8_t>(pixel);
    view[at + 1] = static_cast<uint8_t>(pixel >> 8);
    view[at + 2] = static_cast<uint8_t>(pixel >> 16);
    view[at + 3] = static_cast<uint8_t>(pixel >> 24);
    at += 4;
  }
  S status = config_.memory->flush();
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t old_front = h.cursor_front, old_size = h.cursor_size;
  h.cursor_front = back;
  h.cursor_size = size;
  status = cursor_core_locked(head, true);
  if (status != S::Ok) [[unlikely]] {
    h.cursor_front = old_front;
    h.cursor_size = old_size;
    return status;
  }
  h.cursor_shown = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplayPlanes::hide_cursor(uint32_t head) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  Head& h = heads_[head];
  if (!h.cursor_shown) return S::Ok;
  const S status = cursor_core_locked(head, false);
  if (status == S::Ok) h.cursor_shown = false;
  return status;
}

NvKeplerStatus NvKeplerDisplayPlanes::move_cursor(uint32_t head, int32_t x, int32_t y) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  return nvk_display_status(ev::nv_evo_cursor_move(*config_.engine, *config_.chip, head, x, y));
}

bool NvKeplerDisplayPlanes::cursor_shown(uint32_t head) const {
  kernel::ScopedMutex lock(mutex_);
  return valid_head(head) && heads_[head].cursor_shown;
}

uint64_t NvKeplerDisplayPlanes::cursor_image(uint32_t head) const {
  kernel::ScopedMutex lock(mutex_);
  if (!valid_head(head) || !heads_[head].cursor_shown) return 0;
  return heads_[head].cursor_buffers[heads_[head].cursor_front].address;
}

// --- Vblank ------------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus NvKeplerDisplayPlanes::vblank_get_locked(uint32_t head) {
  Head& h = heads_[head];
  if (h.vblank_refs == 0) {
    const ES e = ev::nv_evo_set_vblank(*config_.bar0, *config_.chip, config_.interrupts, head, true);
    if (e != ES::Ok) [[unlikely]] return nvk_display_status(e);
  }
  ++h.vblank_refs;
  return S::Ok;
}

void NvKeplerDisplayPlanes::vblank_put_locked(uint32_t head) {
  Head& h = heads_[head];
  if (h.vblank_refs == 0) [[unlikely]] return;
  if (--h.vblank_refs == 0) (void)ev::nv_evo_set_vblank(*config_.bar0, *config_.chip, config_.interrupts, head, false);
}

NvKeplerStatus NvKeplerDisplayPlanes::vblank_get(uint32_t head) {
  kernel::ScopedMutex lock(mutex_);
  if (!running_) [[unlikely]] return S::BadState;
  if (!valid_head(head)) [[unlikely]] return S::BadArgument;
  return vblank_get_locked(head);
}

void NvKeplerDisplayPlanes::vblank_put(uint32_t head) {
  kernel::ScopedMutex lock(mutex_);
  if (!valid_head(head)) [[unlikely]] return;
  vblank_put_locked(head);
}

uint64_t NvKeplerDisplayPlanes::vblank_count(uint32_t head) const {
  if (head >= kNvKeplerDisplayHeads) [[unlikely]] return 0;
  return __atomic_load_n(&vblanks_[head], __ATOMIC_ACQUIRE);
}

NvKeplerStatus NvKeplerDisplayPlanes::wait_vblank_after(uint32_t head, uint64_t count, uint64_t timeout_us) {
  // The display interrupt is polled while waiting (NvEvoIrq::poll services it as if PMC had raised it and runs the deferred routine),
  // so the wait works whether or not the PCI interrupt is delivered.
  const uint64_t start = config_.time->now_us();
  for (;;) {
    if (vblank_count(head) > count) return S::Ok;
    config_.irq->poll();
    if (vblank_count(head) > count) return S::Ok;
    if (config_.time->now_us() - start >= timeout_us) return S::Timeout;
    config_.time->delay_us(kPollUs);
  }
}

NvKeplerStatus NvKeplerDisplayPlanes::wait_vblank(uint32_t head, uint64_t timeout_us) {
  uint64_t count = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!running_) [[unlikely]] return S::BadState;
    if (!valid_head(head)) [[unlikely]] return S::BadArgument;
    const S status = vblank_get_locked(head);
    if (status != S::Ok) [[unlikely]] return status;
    count = vblank_count(head);
  }
  const S status = wait_vblank_after(head, count, timeout_us);
  kernel::ScopedMutex lock(mutex_);
  if (running_) vblank_put_locked(head);
  return status;
}

// --- Interrupt events --------------------------------------------------------------------------------------------------------------------

void NvKeplerDisplayPlanes::on_events(const ev::NvEvoEvents& events) {
  INvKeplerDisplayListener* listener = __atomic_load_n(&listener_, __ATOMIC_ACQUIRE);
  for (uint32_t mask = events.vblank_heads & ((1u << kNvKeplerDisplayHeads) - 1); mask != 0; mask &= mask - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(mask));
    const uint64_t count = __atomic_add_fetch(&vblanks_[h], 1u, __ATOMIC_ACQ_REL);
    if (listener) listener->on_vblank(h, count);
  }
  const uint32_t n = events.exception_count < ev::NvEvoEvents::kMaxExceptions ? events.exception_count : ev::NvEvoEvents::kMaxExceptions;
  for (uint32_t i = 0; i < n; ++i) {
    const NvKeplerDisplayException e = nvk_display_exception(events.exceptions[i]);
    __atomic_add_fetch(&exceptions_[static_cast<uint8_t>(e.channel)], 1u, __ATOMIC_RELAXED);
    // One writer (the deferred routine is serialized): odd sequence while the words change.
    __atomic_add_fetch(&last_seq_, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&last_words_[0], pack_exception(e), __ATOMIC_RELAXED);
    __atomic_store_n(&last_words_[1], e.method, __ATOMIC_RELAXED);
    __atomic_store_n(&last_words_[2], e.data, __ATOMIC_RELAXED);
    __atomic_store_n(&last_words_[3], e.code, __ATOMIC_RELAXED);
    __atomic_add_fetch(&last_seq_, 1u, __ATOMIC_RELEASE);
    if (listener) listener->on_exception(e);
  }
}

uint32_t NvKeplerDisplayPlanes::exception_count(NvKeplerDisplayChannel channel) const {
  const uint32_t i = static_cast<uint8_t>(channel);
  if (i >= kNvKeplerDisplayChannelKinds) [[unlikely]] return 0;
  return __atomic_load_n(&exceptions_[i], __ATOMIC_RELAXED);
}

NvKeplerDisplayException NvKeplerDisplayPlanes::last_exception() const {
  uint32_t words[4] = {};
  for (;;) {
    const uint32_t before = __atomic_load_n(&last_seq_, __ATOMIC_ACQUIRE);
    if ((before & 1u) != 0) continue;
    // Acquire loads (not a fence, which ThreadSanitizer cannot model) keep the second sequence read after the words.
    for (uint32_t i = 0; i < 4; ++i) words[i] = __atomic_load_n(&last_words_[i], __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&last_seq_, __ATOMIC_RELAXED) == before) break;
  }
  NvKeplerDisplayException e;
  const uint8_t channel = static_cast<uint8_t>(words[0]);
  e.channel = channel < kNvKeplerDisplayChannelKinds ? static_cast<NvKeplerDisplayChannel>(channel) : NvKeplerDisplayChannel::Unknown;
  e.head = words[0] >> 8 & 0xffu;
  e.chid = words[0] >> 16 & 0xffu;
  e.type = static_cast<ev::NvEvoErrorType>(words[0] >> 24 & 0x7u);
  e.method = words[1];
  e.data = words[2];
  e.code = words[3];
  return e;
}

// --- Mode changes ------------------------------------------------------------------------------------------------------------------------

void NvKeplerDisplayPlanes::park_locked() {
  if (!running_) return;
  uint32_t parked = 0;
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    if (!valid_head(h)) continue;
    Head& head = heads_[h];
    bool off = false;
    if (head.base.enabled) off |= disable_locked(head.base, false) == S::Ok;
    if (head.overlay.enabled) off |= disable_locked(head.overlay, true) == S::Ok;
    if (off) parked |= 1u << h;
    if (head.cursor_shown && cursor_core_locked(h, false) == S::Ok) {
      head.cursor_shown = false;
      head.cursor_parked = true;
    }
  }
  // The disables latch at the next vblank of their heads (non-tearing): wait for it, so the display device's commit finds the planes off
  // (10.3 step 1). A head that is not scanning has no vblank and nothing to latch: its wait runs out and the change goes on.
  for (uint32_t mask = parked; mask != 0; mask &= mask - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(mask));
    if (vblank_get_locked(h) != S::Ok) [[unlikely]] continue;
    (void)wait_vblank_after(h, vblank_count(h), kNvKeplerParkVblankUs);
    vblank_put_locked(h);
  }
  parked_heads_ = parked;
  ++parks_;
  INvKeplerDisplayListener* listener = __atomic_load_n(&listener_, __ATOMIC_ACQUIRE);
  if (parked != 0 && listener) listener->on_planes_parked(parked);
}

void NvKeplerDisplayPlanes::unpark_locked() {
  if (!running_) return;
  // 10.3: the cursor offset is sent again after the head's ISO ctxdma changed: the cursor comes back with its whole state.
  for (uint32_t h = 0; h < kNvKeplerDisplayHeads; ++h) {
    if (!valid_head(h)) continue;
    Head& head = heads_[h];
    if (!head.cursor_parked) continue;
    head.cursor_parked = false;
    if (cursor_core_locked(h, true) == S::Ok) head.cursor_shown = true;
  }
  parked_heads_ = 0;
}

// --- For the tests -----------------------------------------------------------------------------------------------------------------------

const NvKeplerObject& NvKeplerDisplayPlanes::push(NvKeplerPlane plane, uint32_t head) const {
  static const NvKeplerObject kNone{};
  if (head >= kNvKeplerDisplayHeads) [[unlikely]] return kNone;
  return plane_of(plane, head).push_object;
}

ArrayView<uint32_t> NvKeplerDisplayPlanes::push_words(NvKeplerPlane plane, uint32_t head) {
  if (head >= kNvKeplerDisplayHeads) [[unlikely]] return {};
  return plane == NvKeplerPlane::Base ? heads_[head].base.words : heads_[head].overlay.words;
}

ev::NvEvoChannelId NvKeplerDisplayPlanes::channel(NvKeplerDisplayChannel kind, uint32_t head) const {
  if (head >= kNvKeplerDisplayHeads) [[unlikely]] return {};
  const Head& h = heads_[head];
  switch (kind) {
    case NvKeplerDisplayChannel::Base: return h.base.id;
    case NvKeplerDisplayChannel::Overlay: return h.overlay.id;
    case NvKeplerDisplayChannel::OverlayImm: return h.overlay_imm;
    case NvKeplerDisplayChannel::Cursor: return h.cursor;
    default: return {};
  }
}

}  // namespace hardware::nv_kepler
