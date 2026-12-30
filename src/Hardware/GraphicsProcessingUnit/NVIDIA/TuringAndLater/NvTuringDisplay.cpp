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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"

namespace hardware::nv_turing {

namespace ev = nv_evo;
using ES = ev::NvEvoStatus;

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kBoot0 = 0x000000;

// The 32-bit word view of a display object's CPU view. The views come from BAR1 mappings that start on a page of a mapped aperture (or
// from a test's word-aligned memory) and stay valid until release(): size and alignment are checked here, so that every other access
// goes through the bounds-checked view. Empty for a view that cannot be read as words.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// Section 12's table for the chips the host drives.
constexpr NvTuringDisplayClasses kTu10x{0xc570, 0xc57d, 0xc57e, 0xc57b, 0xc57a, 0xc373};
constexpr NvTuringDisplayClasses kGa10x{0xc670, 0xc67d, 0xc67e, 0xc67b, 0xc67a, 0xc373};

bool same_classes(const NvTuringDisplayClasses& a, const NvTuringDisplayClasses& b) {
  return a.display == b.display && a.core == b.core && a.window == b.window && a.window_immediate == b.window_immediate &&
         a.cursor == b.cursor && a.caps == b.caps;
}

// The CPU address of a mapped window as bytes. MmioRegion::address() is the virtual address the mapper made for exactly `bytes` (checked by
// the caller against the region's length); it stays mapped for the kernel's life, so the view never dangles.
ByteView mapped_bytes(const MmioRegion& region, uint64_t bytes) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), bytes);
}

}  // namespace

void NvTuringBar1Aperture::set(IRegisterMapper* mapper, uint64_t base, uint64_t bytes) {
  if (mapper_ != mapper || base_ != base) {
    for (Mapping& m : mappings_) m = Mapping{};
  }
  mapper_ = mapper;
  base_ = base;
  bytes_ = bytes;
}

ByteView NvTuringBar1Aperture::map(uint64_t offset, uint64_t bytes) {
  if (mapper_ == nullptr || bytes == 0 || offset > bytes_ || bytes > bytes_ - offset) [[unlikely]] return ByteView();
  Mapping* free_slot = nullptr;
  for (Mapping& m : mappings_) {
    if (m.bytes != 0 && m.offset == offset && m.bytes >= bytes) return m.view.first(bytes);
    if (m.bytes == 0 && free_slot == nullptr) free_slot = &m;
  }
  if (free_slot == nullptr) [[unlikely]] return ByteView();
  MmioRegion region;
  if (!mapper_->map_registers(base_ + offset, bytes, &region) || region.length() < bytes) [[unlikely]] return ByteView();
  // A picture's memory: each uncombined write is slow. Staying uncombined only costs time.
  if (bytes >= kNvTuringMinScanoutBytes) (void)mapper_->combine_writes(base_ + offset, bytes);
  free_slot->offset = offset;
  free_slot->bytes = bytes;
  free_slot->view = mapped_bytes(region, bytes);
  return free_slot->view;
}

bool nv_turing_bar1_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (bar0.read32(kBoot0) == kAllOnes) [[unlikely]] return false;
  bar0.write32(kNvTuringBar1Flush, 1);
  return driver::IRegisterSpace::poll(time, kNvTuringBar1FlushTimeoutUs, 10, [&] {
    const uint32_t v = bar0.read32(kNvTuringBar1Flush);
    return v != kAllOnes && (v & 0x2u) == 0;
  });
}

Optional<NvTuringDisplayClasses> nv_turing_host_display_classes(const NvTuringChip& chip) {
  // The chips nouveau drives without GSP-RM and that have a display: TU10x, TU11x and GA102 to GA107 (GA100 has none, 12).
  if (!chip.display || chip.gsp_only()) return {};
  const NvTuringDisplayClasses& want = chip.turing() ? kTu10x : kGa10x;
  if (chip.family != NvTuringFamily::Tu10x && chip.family != NvTuringFamily::Tu11x && chip.family != NvTuringFamily::Ga10x) return {};
  // The chip table (A7) must say the same as this table.
  if (!same_classes(chip.display_classes, want)) [[unlikely]] return {};
  return want;
}

const char* nv_turing_display_step_name(NvTuringDisplayStep step) {
  switch (step) {
    case NvTuringDisplayStep::None: return "none";
    case NvTuringDisplayStep::Identify: return "identify";
    case NvTuringDisplayStep::Memory: return "memory";
    case NvTuringDisplayStep::Instance: return "instance block";
    case NvTuringDisplayStep::Engine: return "engine";
    case NvTuringDisplayStep::CoreChannel: return "core channel";
    case NvTuringDisplayStep::CoreInit: return "core init";
    case NvTuringDisplayStep::Capabilities: return "capabilities";
    case NvTuringDisplayStep::Windows: return "window channels";
    case NvTuringDisplayStep::Interrupt: return "interrupt";
    case NvTuringDisplayStep::BootState: return "boot state";
    case NvTuringDisplayStep::Scanout: return "scanout";
    case NvTuringDisplayStep::Hotplug: return "hot plug";
  }
  return "?";
}

// --- Memory over the host ------------------------------------------------------------------------------------------------------------------

Optional<NvTuringDisplayObject> NvTuringHostDisplayMemory::allocate(uint64_t bytes, uint64_t align) {
  if (!host_.running() || bytes == 0 || (bytes & (kPage - 1)) != 0 || align < kPage || (align & (align - 1)) != 0) [[unlikely]] return {};
  Slot* slot = nullptr;
  uint32_t index = 0;
  for (uint32_t i = 0; i < kMaxObjects; ++i) {
    if (!slots_[i].vram.valid()) {
      slot = &slots_[i];
      index = i;
      break;
    }
  }
  if (slot == nullptr) [[unlikely]] return {};
  // VRAM only: the CPU reaches it through BAR1, not through a shadow.
  const Optional<NvTuringVramObject> vram = host_.instmem().allocate(bytes, align, false);
  if (!vram.has_value()) return {};   // no room: the caller may ask for less
  const Optional<uint64_t> bar1 = host_.bar1_map(vram.value().address, vram.value().bytes, kinds::kPitch);
  if (!bar1.has_value()) [[unlikely]] {
    (void)host_.instmem().release(vram.value());
    return {};
  }
  const ByteView view = bar1_.map(bar1.value(), bytes);
  if (view.size() < bytes) [[unlikely]] {
    host_.bar1_unmap(bar1.value(), vram.value().bytes);
    (void)host_.instmem().release(vram.value());
    return {};
  }
  slot->vram = vram.value();
  slot->bar1 = bar1.value();
  slot->mapped = vram.value().bytes;
  ++live_;
  NvTuringDisplayObject object;
  object.vram = vram.value().address;
  object.bytes = bytes;
  object.bar1 = bar1.value();
  object.view = view.first(bytes);
  object.handle = index + 1;
  return object;
}

void NvTuringHostDisplayMemory::release(NvTuringDisplayObject& object) {
  if (!object.valid() || object.handle > kMaxObjects) [[unlikely]] {
    object = NvTuringDisplayObject{};
    return;
  }
  Slot& slot = slots_[object.handle - 1];
  if (slot.vram.valid() && slot.vram.address == object.vram) {
    host_.bar1_unmap(slot.bar1, slot.mapped);   // nothing to unmap once the host has stopped (its BAR1 space is gone)
    (void)host_.instmem().release(slot.vram);
    slot = Slot{};
    --live_;
  }
  object = NvTuringDisplayObject{};
}

void NvTuringHostDisplayMemory::release_all() {
  for (uint32_t i = 0; i < kMaxObjects; ++i) {
    if (!slots_[i].vram.valid()) continue;
    NvTuringDisplayObject o;
    o.vram = slots_[i].vram.address;
    o.handle = i + 1;
    release(o);
  }
}

bool NvTuringHostDisplayMemory::flush() {
  if (!host_.running() || host_.bar0() == nullptr || host_.time() == nullptr) [[unlikely]] return false;
  return nv_turing_bar1_flush(*host_.bar0(), *host_.time());
}

// --- Bring-up ------------------------------------------------------------------------------------------------------------------------------

ES NvTuringDisplay::fail(NvTuringDisplayStep step, ES status) {
  teardown();
  step_ = step;
  return status;
}

ES NvTuringDisplay::identify() {
  const Optional<NvTuringDisplayClasses> classes = nv_turing_host_display_classes(*config_.chip);
  if (!classes.has_value()) [[unlikely]] return fail(NvTuringDisplayStep::Identify, ES::Unsupported);
  classes_ = classes.value();
  const Optional<ev::NvEvoChip> chip = ev::nv_evo_identify_chipset(config_.chip->chipset);
  if (!chip.has_value()) [[unlikely]] return fail(NvTuringDisplayStep::Identify, ES::Unsupported);
  const ev::NvEvoChip& c = chip.value();
  // Both documents must agree: an NVDisplay engine with ctxdmas (DisplayEvo 1.1, 6.5) that the host may drive, with section 12's channel
  // classes. The capability class is left out: section 12 names GV100_DISP_CAPS 0xc373 for every chip (the class nouveau binds), DisplayEvo
  // 1.2 the chip's own (0xc573, 0xc673); both map the same capability area (0x640000, DisplayEvo.md 5.10), which is all the host reads.
  const bool same = c.family == ev::NvEvoFamily::NvDisplay && c.has_ctxdma && c.gsp != ev::NvEvoGsp::Required &&
                    c.classes.root == classes_.display && c.classes.core == classes_.core && c.classes.base == 0 &&
                    c.classes.overlay == classes_.window && c.classes.overlay_imm == classes_.window_immediate &&
                    c.classes.cursor == classes_.cursor;
  if (!same) [[unlikely]] return fail(NvTuringDisplayStep::Identify, ES::Unsupported);
  evo_ = c;
  pmc_bits_ = ev::nv_evo_pmc_bits(evo_);
  return ES::Ok;
}

ES NvTuringDisplay::start() {
  if (running_) [[unlikely]] return ES::BadArgument;
  step_ = NvTuringDisplayStep::None;
  const NvTuringDisplayConfig& c = config_;
  if (!c.allocator || !c.bar0 || !c.time || !c.memory || !c.irq || !c.bios || !c.chip || c.vram_bytes == 0 || !c.bios->loaded()) [[unlikely]] {
    step_ = NvTuringDisplayStep::Identify;
    return ES::BadArgument;
  }
  if (c.bar0->read32(kBoot0) == kAllOnes) [[unlikely]] {
    step_ = NvTuringDisplayStep::Identify;
    return ES::DeviceLost;
  }
  ES status = identify();
  if (status != ES::Ok) [[unlikely]] return status;
  if (status = memory(); status != ES::Ok) [[unlikely]] return status;
  // The channels exist only once the engine says which heads and windows there are; their RAMHT entries are written before INST names the
  // block (7.4 step 8), so the window channels of every head the static mapping can have are planned here and the engine's masks narrow
  // the ones started.
  if (status = instance(); status != ES::Ok) [[unlikely]] return status;
  // DisplayEvo.md 7.4.
  engine_.emplace(evo_, *c.bar0, *c.time);
  ev::NvEvoInitParams init;
  init.instance_address = instance_address();
  init.instance_memory = ev::NvEvoMemory::Vram;
  ES e = engine_->init(init);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Engine, e);
  engine_up_ = true;
  resources_ = engine_->resources();
  if (resources_.head_mask == 0) [[unlikely]] return fail(NvTuringDisplayStep::Engine, ES::Unsupported);
  if (status = core(); status != ES::Ok) [[unlikely]] return status;
  if (status = windows(); status != ES::Ok) [[unlikely]] return status;
  if (status = interrupt(); status != ES::Ok) [[unlikely]] return status;
  // 7.5 step 7.
  boot_ = ev::NvEvoBootState{};
  e = ev::nv_evo_read_boot_state(*c.bar0, evo_, *stage_, resources_.head_mask, false, boot_);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::BootState, e);
  if (status = scanout_area(); status != ES::Ok) [[unlikely]] return status;
  if (status = hotplug(); status != ES::Ok) [[unlikely]] return status;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return ES::Ok;
}

ES NvTuringDisplay::memory() {
  const Optional<NvTuringDisplayObject> objects = config_.memory->allocate(kNvTuringDisplayObjectBytes, kNvTuringDisplayObjectAlign);
  if (!objects.has_value()) [[unlikely]] return fail(NvTuringDisplayStep::Memory, ES::NoSpace);
  objects_ = objects.value();
  const ByteView view = objects_.view;
  if (view.size() < kNvTuringDisplayObjectBytes || (objects_.vram & (kNvTuringDisplayObjectAlign - 1)) != 0) [[unlikely]] {
    return fail(NvTuringDisplayStep::Memory, ES::BadArgument);
  }
  instance_words_ = words_of(view.subview(0, ev::kNvEvoInstanceBytes));
  sync_words_ = words_of(view.subview(kNvTuringDisplaySyncOffset, ev::sync::kBytes));
  core_words_ = words_of(view.subview(kNvTuringDisplayCorePushOffset, ev::kNvEvoPushBytes));
  bool ok = instance_words_.size() == ev::kNvEvoInstanceBytes / 4 && sync_words_.size() == ev::sync::kBytes / 4 &&
            core_words_.size() == ev::kNvEvoPushBytes / 4;
  for (uint32_t n = 0; n < kNvTuringDisplayWindows; ++n) {
    window_words_[n] = words_of(view.subview(kNvTuringDisplayWindowPushOffset + n * ev::kNvEvoPushBytes, ev::kNvEvoPushBytes));
    ok &= window_words_[n].size() == ev::kNvEvoPushBytes / 4;
  }
  if (!ok) [[unlikely]] return fail(NvTuringDisplayStep::Memory, ES::BadArgument);
  // VRAM handed out may hold an earlier user's data: the sync buffer and the push buffers start clean (the instance block is reset below).
  sync_words_.fill(0);
  core_words_.fill(0);
  for (ArrayView<uint32_t>& w : window_words_) w.fill(0);
  return ES::Ok;
}

ES NvTuringDisplay::instance() {
  // 7.5 step 2: the ctxdmas in the RAMHT for the core and for window 2h of each of the four heads (the RAMHT channel is the channel's user
  // index, 6.5).
  ES e = ev::nv_evo_channel(evo_, ev::NvEvoChannelKind::Core, 0, core_);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Instance, e);
  planned_windows_ = 0;
  for (uint32_t head = 0; head < kNvTuringDisplayHeads; ++head) {
    const uint32_t window = head * 2u;
    if (ev::nv_evo_channel(evo_, ev::NvEvoChannelKind::Window, window, window_ids_[window]) != ES::Ok) continue;
    planned_windows_ |= 1u << window;
  }
  ev::NvEvoInstance block(evo_, instance_words_);
  e = block.reset();
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Instance, e);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::Vram;
  sync.start = objects_.vram + kNvTuringDisplaySyncOffset;
  sync.limit = sync.start + ev::sync::kBytes - 1;
  ev::NvEvoCtxDma vram;
  vram.memory = ev::NvEvoMemory::Vram;
  vram.start = 0;
  vram.limit = config_.vram_bytes - 1;
  const ev::NvEvoCtxDma framebuffer = ev::nv_evo_framebuffer_ctxdma(evo_, config_.vram_bytes, 0x00);
  e = block.create_ctxdma(sync, sync_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(vram, vram_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(framebuffer, fb_ctxdma_);
  const auto bind_all = [&](uint32_t user) {
    ES s = block.bind(ev::kNvEvoHandleSyncBuffer, user, sync_ctxdma_);
    if (s == ES::Ok) s = block.bind(ev::kNvEvoHandleVram, user, vram_ctxdma_);
    if (s == ES::Ok) s = block.bind(ev::nv_evo_handle_framebuffer(0x00), user, fb_ctxdma_);
    return s;
  };
  if (e == ES::Ok) e = bind_all(core_.user);
  for (uint32_t window = 0; window < kNvTuringDisplayWindows && e == ES::Ok; ++window) {
    if ((planned_windows_ >> window & 1u) != 0) e = bind_all(window_ids_[window].user);
  }
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Instance, e);
  // The CPU wrote the block through BAR1: flushed before INST points the engine at it.
  if (!config_.memory->flush()) [[unlikely]] return fail(NvTuringDisplayStep::Instance, ES::Timeout);
  return ES::Ok;
}

ES NvTuringDisplay::core() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 6.3 and 7.5 step 3.
  core_push_.emplace(evo_, bar0, *config_.time, ev::nv_evo_user_area(evo_, core_), core_words_, ev::NvEvoMemory::Vram);
  ES e = engine_->start_dma(core_, objects_.vram + kNvTuringDisplayCorePushOffset, ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::CoreChannel, e);
  core_started_ = true;
  core_push_->restart(0);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF and the usage bounds of every window the engine has.
  ev::NvEvoCoreInitParams params;
  params.window_mask = resources_.window_mask;
  params.head_mask = resources_.head_mask;
  e = ev::nv_evo_core_init(evo_, params, *core_push_);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::CoreInit, e);
  // 7.5 step 5 on NVDisplay: the capability area the engine init filled (5.10).
  caps_ = ev::NvEvoCaps{};
  e = ev::nv_evo_read_caps_nvd(evo_, bar0, caps_);
  if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Capabilities, e);
  return ES::Ok;
}

ES NvTuringDisplay::windows() {
  // 7.5 step 6: window 2h of each head that exists, the one the display device shows head h's picture on.
  window_mask_ = 0;
  for (uint32_t window = 0; window < kNvTuringDisplayWindows; ++window) {
    const uint32_t head = window / 2u;
    const bool wanted = (planned_windows_ >> window & 1u) != 0 && (resources_.head_mask >> head & 1u) != 0 &&
                        (resources_.window_mask >> window & 1u) != 0;
    if (!wanted) continue;
    const ev::NvEvoChannelId& id = window_ids_[window];
    window_push_[window].emplace(evo_, *config_.bar0, *config_.time, ev::nv_evo_user_area(evo_, id), window_words_[window], ev::NvEvoMemory::Vram);
    const uint64_t push = objects_.vram + kNvTuringDisplayWindowPushOffset + window * ev::kNvEvoPushBytes;
    const ES e = engine_->start_dma(id, push, ev::NvEvoMemory::Vram, 0);
    if (e != ES::Ok) [[unlikely]] {
      window_push_[window].reset();
      return fail(NvTuringDisplayStep::Windows, e);
    }
    window_push_[window]->restart(0);
    window_list_[window] = &window_push_[window].value();
    window_mask_ |= 1u << window;
  }
  if (window_mask_ == 0) [[unlikely]] return fail(NvTuringDisplayStep::Windows, ES::Unsupported);
  return ES::Ok;
}

ES NvTuringDisplay::interrupt() {
  const NvTuringDisplayConfig& c = config_;
  // The supervisor's stage work and the interrupt with the GPIO block (hot-plug edges).
  outputs_.emplace(*c.bar0, *c.time, evo_);
  stage_.emplace(*c.bar0, evo_, resources_, *outputs_, *c.bios);
  ev::INvEvoEventSink* next = this;
  super_.emplace(*stage_, next);
  gpio_.emplace(*c.bar0, evo_);
  irq_.emplace(*c.bar0, evo_, ev::NvEvoInterruptContext{resources_.head_mask, false}, &gpio_.value(), nullptr, *super_);
  (void)irq_->start("nv-turing-display");   // false: no thread, the work runs from the interrupt path's work and the commits' waits
  irq_started_ = true;
  // 14.1: the PMC stall tree on TU10x / TU11x, leaf 4 of the vector tree on GA10x.
  NvTuringIrq& irq = *c.irq;
  pmc_ = c.chip->turing();
  if (pmc_) {
    if (!irq.use_pmc(*c.chip)) [[unlikely]] return fail(NvTuringDisplayStep::Interrupt, ES::BadArgument);
    if (!irq.add_pmc(kNvTuringPmcDisplayBit, &NvTuringDisplay::fast_routine, &NvTuringDisplay::work_routine, this)) [[unlikely]] {
      return fail(NvTuringDisplayStep::Interrupt, ES::BadArgument);
    }
    routines_ |= 1u;
    if (!irq.add_pmc(kNvTuringPmcGpioBit, &NvTuringDisplay::fast_routine, &NvTuringDisplay::work_routine, this)) [[unlikely]] {
      return fail(NvTuringDisplayStep::Interrupt, ES::BadArgument);
    }
    routines_ |= 2u;
  } else {
    if (!irq.add(kNvTuringDisplayVector, &NvTuringDisplay::fast_routine, &NvTuringDisplay::work_routine, this)) [[unlikely]] {
      return fail(NvTuringDisplayStep::Interrupt, ES::BadArgument);
    }
    routines_ |= 1u;
    if (!irq.add(kNvTuringGpioVector, &NvTuringDisplay::fast_routine, &NvTuringDisplay::work_routine, this)) [[unlikely]] {
      return fail(NvTuringDisplayStep::Interrupt, ES::BadArgument);
    }
    routines_ |= 2u;
  }
  return ES::Ok;
}

ES NvTuringDisplay::scanout_area() {
  const NvTuringDisplayConfig& c = config_;
  driver::IRegisterSpace& bar0 = *c.bar0;
  // The largest power of two from 32 MiB down to 8 MiB that VRAM and BAR1 can give, 1 MiB aligned.
  for (uint64_t bytes = kNvTuringScanoutBytes; bytes >= kNvTuringMinScanoutBytes && !scanout_.valid(); bytes /= 2) {
    const Optional<NvTuringDisplayObject> area = c.memory->allocate(bytes, kNvTuringScanoutAlign);
    if (area.has_value()) scanout_ = area.value();
  }
  if (!scanout_.valid()) [[unlikely]] return fail(NvTuringDisplayStep::Scanout, ES::NoSpace);
  // The output engine over the board's links and its GPIO (PANEL_POWER), polling the interrupt from its waits.
  ev::INvEvoLinkProvider* links = c.links;
  if (links == nullptr) links = &links_.emplace(bar0, *c.time, evo_, *c.bios);
  ev::INvEvoEdidSource* edid = c.edid;
  if (edid == nullptr) edid = &edid_.emplace(*c.allocator, bar0, *c.time, evo_, *c.bios);
  output_list_.emplace(*c.bios);
  ev::NvEvoOutputEngineParts parts;
  parts.bar0 = &bar0;
  parts.time = c.time;
  parts.resources = resources_;
  parts.bios = c.bios;
  parts.outputs = &outputs_.value();
  parts.stage = &stage_.value();
  parts.links = links;
  parts.gpio = &gpio_.value();
  parts.irq = &irq_.value();
  output_engine_.emplace(evo_, parts);
  ev::NvEvoScanoutMemory memory;
  memory.cpu = scanout_.view;
  // 6.5: the framebuffer ctxdma covers all of VRAM, so the surface offset is the VRAM address.
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(0x00), scanout_.vram, ev::surface_target::kVram};
  device_.emplace(*c.time, evo_, output_list_.value(), *edid, core_push_.value(),
                  ArrayView<ev::NvEvoPushBuffer* const>(window_list_, kNvTuringDisplayWindows), sync_words_, memory, boot_, c.name,
                  &output_engine_.value());
  // A board without a monitor and nothing lit is not a failure: hot plug lights it later.
  __atomic_store_n(&lit_, device_->initialize(), __ATOMIC_RELAXED);
  return ES::Ok;
}

ES NvTuringDisplay::hotplug() {
  NvTuringDisplayBios& bios = *config_.bios;
  hotplug_.emplace(gpio_.value(), bios);
  watched_ = 0;
  for (uint32_t i = 0; i < bios.dcb_output_count(); ++i) {
    ev::NvEvoDcbOutput output;
    if (!bios.dcb_output(i, output)) continue;
    const uint32_t connector = output.connector;
    if (connector >= ev::NvEvoHotplug::kMaxConnectors || (watched_ >> connector & 1u) != 0) continue;
    const Optional<uint32_t> index = bios.hotplug_index(output.connector);
    if (!index.has_value()) continue;   // no hot-plug pin: the connector is looked at on refresh only
    const ES e = hotplug_->watch(connector, index.value());
    if (e == ES::NotFound) continue;     // the GPIO table has no line for that pin
    if (e != ES::Ok) [[unlikely]] return fail(NvTuringDisplayStep::Hotplug, e);
    watched_ |= 1u << connector;
  }
  return ES::Ok;
}

// --- Running -------------------------------------------------------------------------------------------------------------------------------

bool NvTuringDisplay::fast_routine(void* self, uint32_t vector) {
  NvTuringDisplay& d = *static_cast<NvTuringDisplay*>(self);
  // Interrupt context: NvEvoIrq's fast routine reads and acknowledges the display's (or the GPIO block's) own status with registers and
  // atomics only. The source is ours whether or not it had anything left (a level-triggered line seen twice): answering true keeps the
  // interrupt path from disabling it. The leaf bit is cleared by the walk after this returns (14.1 step 3).
  const bool display = vector == kNvTuringPmcDisplayBit || vector == kNvTuringDisplayVector;
  __atomic_fetch_add(&d.interrupts_, 1u, __ATOMIC_RELAXED);
  if (d.irq_started_) (void)d.irq_->fast(display ? d.pmc_bits_.display : d.pmc_bits_.gpio_aux);
  return true;
}

void NvTuringDisplay::work_routine(void* self, uint32_t) {
  NvTuringDisplay& d = *static_cast<NvTuringDisplay*>(self);
  // The deferred half: NvEvoIrq's routine (stage work, hot plug) when its own thread does not run it.
  if (d.irq_started_) (void)d.irq_->pump();
}

void NvTuringDisplay::on_display_events(const ev::NvEvoEvents& events) {
  // The stage work already ran in NvEvoSuperSink. A lost device is counted (the device's next register read finds it); channel exceptions
  // are counted (NvEvoInterrupt acknowledged them).
  if (events.device_lost) __atomic_fetch_add(&lost_events_, 1u, __ATOMIC_RELAXED);
  if (events.exception_count != 0) __atomic_fetch_add(&exceptions_, events.exception_count, __ATOMIC_RELAXED);
  if (!__atomic_load_n(&running_, __ATOMIC_ACQUIRE) || watched_ == 0 || !events.gpio.any()) return;
  uint32_t changed = 0, present = 0;
  if (hotplug_->decode(events.gpio, changed, present) != ES::Ok) [[unlikely]] return;
  if (changed == 0) return;
  __atomic_fetch_add(&refreshes_, 1u, __ATOMIC_RELAXED);
  if (__atomic_load_n(&lit_, __ATOMIC_RELAXED)) (void)device_->refresh_connectors();
  else __atomic_store_n(&lit_, device_->initialize(), __ATOMIC_RELAXED);
}

// --- Teardown ------------------------------------------------------------------------------------------------------------------------------

void NvTuringDisplay::stop() {
  if (!running_) return;
  teardown();
  step_ = NvTuringDisplayStep::None;
}

void NvTuringDisplay::teardown() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // The interrupt path's routines first (remove waits until none runs), then the deferred routine: with a thread it may be refreshing the
  // connectors, and it must be over before anything it uses goes.
  if (config_.irq != nullptr) {
    if ((routines_ & 1u) != 0) {
      if (pmc_) config_.irq->remove_pmc(kNvTuringPmcDisplayBit);
      else config_.irq->remove(kNvTuringDisplayVector);
    }
    if ((routines_ & 2u) != 0) {
      if (pmc_) config_.irq->remove_pmc(kNvTuringPmcGpioBit);
      else config_.irq->remove(kNvTuringGpioVector);
    }
  }
  routines_ = 0;
  if (irq_started_) irq_->stop();
  irq_started_ = false;
  __atomic_store_n(&lit_, false, __ATOMIC_RELAXED);
  device_.reset();
  output_engine_.reset();
  output_list_.reset();
  edid_.reset();
  links_.reset();
  if (hotplug_.has_value()) {
    for (uint32_t connector = 0; connector < ev::NvEvoHotplug::kMaxConnectors; ++connector) {
      if ((watched_ >> connector & 1u) != 0) (void)hotplug_->unwatch(connector);
    }
  }
  watched_ = 0;
  hotplug_.reset();
  irq_.reset();
  gpio_.reset();
  super_.reset();
  stage_.reset();
  outputs_.reset();
  // Windows before the core (6.3 teardown); a channel that does not go idle is still taken down by the fini below.
  for (uint32_t window = 0; window < kNvTuringDisplayWindows; ++window) {
    if ((window_mask_ >> window & 1u) != 0) {
      uint32_t saved = 0;
      (void)engine_->stop_dma(window_ids_[window], saved);
    }
    window_list_[window] = nullptr;
    window_push_[window].reset();
  }
  window_mask_ = 0;
  if (core_started_) {
    uint32_t saved = 0;
    (void)engine_->stop_dma(core_, saved);
  }
  core_started_ = false;
  core_push_.reset();
  if (engine_up_) engine_->fini();
  engine_up_ = false;
  engine_.reset();
  instance_words_ = {};
  sync_words_ = {};
  core_words_ = {};
  for (ArrayView<uint32_t>& w : window_words_) w = {};
  planned_windows_ = 0;
  if (config_.memory) {
    config_.memory->release(scanout_);
    config_.memory->release(objects_);
  }
  scanout_ = NvTuringDisplayObject{};
  objects_ = NvTuringDisplayObject{};
}

// --- On the host -------------------------------------------------------------------------------------------------------------------------

ES NvTuringHostDisplay::start(const NvTuringDisplayConfig& config) {
  stop();
  step_ = NvTuringDisplayStep::None;
  if (!host_.running()) [[unlikely]] {
    step_ = NvTuringDisplayStep::Memory;
    return ES::BadArgument;
  }
  if (!host_.add_user(this)) [[unlikely]] {
    step_ = NvTuringDisplayStep::Memory;
    return ES::BadArgument;
  }
  user_ = true;
  NvTuringDisplayConfig c = config;
  c.memory = &memory_;
  display_.emplace(c);
  const ES e = display_->start();
  if (e != ES::Ok) [[unlikely]] {
    step_ = display_->step();
    stop();
    return e;
  }
  return ES::Ok;
}

void NvTuringHostDisplay::stop() {
  display_.reset();
  memory_.release_all();
  if (user_) host_.remove_user(this);
  user_ = false;
}

void NvTuringHostDisplay::host_stopping() {
  // Called by the host with its user table locked, before its memory goes: the display and its memory go now. The registration stays
  // (remove_user would take the same lock); stop() or the next start() drops it.
  display_.reset();
  memory_.release_all();
}

}  // namespace hardware::nv_turing
