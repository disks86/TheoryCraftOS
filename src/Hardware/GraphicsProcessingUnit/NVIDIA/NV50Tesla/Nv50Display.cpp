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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Display.hpp"

namespace hardware::nv_nv50 {

namespace ev = nv_evo;
using S = Nv50DisplayStatus;
using ES = ev::NvEvoStatus;

namespace {

// The 32-bit word view of a display object's CPU view. Instance-heap objects start on at least a 4 KiB boundary of a page-aligned
// aperture (BAR3 or PRAMIN) and are a multiple of 4 KiB long, and they stay mapped until release(): the cast is checked for size and
// alignment here, so that every other access goes through the bounds-checked view. Empty for a view that cannot be read as words.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// The largest power of two not above `bytes`.
uint64_t power_of_two_floor(uint64_t bytes) { return bytes == 0 ? 0 : uint64_t{1} << (63 - __builtin_clzll(bytes)); }

constexpr uint64_t kMiB = 0x100000;
constexpr uint8_t kBar1PageShift = 16;   // 64 KiB pages: the area is 1 MiB aligned and a power of two of at least 8 MiB

}  // namespace

const char* nv50_display_step_name(Nv50DisplayStep step) {
  switch (step) {
    case Nv50DisplayStep::None: return "none";
    case Nv50DisplayStep::Identify: return "display: identify";
    case Nv50DisplayStep::Memory: return "display: memory";
    case Nv50DisplayStep::Instance: return "display: instance block";
    case Nv50DisplayStep::Engine: return "display: engine";
    case Nv50DisplayStep::CoreChannel: return "display: core channel";
    case Nv50DisplayStep::CoreInit: return "display: core init";
    case Nv50DisplayStep::Capabilities: return "display: capabilities";
    case Nv50DisplayStep::BootState: return "display: boot state";
    case Nv50DisplayStep::Scanout: return "display: scanout";
    case Nv50DisplayStep::Hotplug: return "display: hot plug";
  }
  return "display: ?";
}

const char* nv50_display_status_name(Nv50DisplayStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::BadArgument: return "bad argument";
    case S::Unsupported: return "unsupported";
    case S::OutOfMemory: return "out of memory";
    case S::Timeout: return "timeout";
    case S::DeviceLost: return "device lost";
    case S::NotFound: return "not in the VBIOS";
    case S::BadState: return "bad state";
  }
  return "?";
}

Nv50DisplayStatus nv50_display_status(ES status) {
  switch (status) {
    case ES::Ok: return S::Ok;
    case ES::Timeout: return S::Timeout;
    case ES::DeviceLost: return S::DeviceLost;
    case ES::NoSpace: return S::OutOfMemory;
    case ES::NotFound: return S::NotFound;
    case ES::GspOwned:
    case ES::Unsupported: return S::Unsupported;
    case ES::BadArgument:
    case ES::Truncated:
    case ES::BadCommand: return S::BadArgument;
    case ES::NoDevice:
    case ES::Nack:
    case ES::BusError:
    case ES::TrainingFailed: return S::BadState;
  }
  return S::BadState;
}

// --- Memory over the instance memory ---------------------------------------------------------------------------------------------------

Optional<ByteView> Nv50InstmemDisplayMemory::map_scanout(uint64_t vram, uint64_t bytes) {
  if (mapped_) [[unlikely]] return {};
  const Optional<uint64_t> offset = instmem_.bar1_map(vram, bytes, kNv50ScanoutKindPitch, kBar1PageShift);
  if (!offset.has_value()) return {};   // BAR1 full: the caller tries a smaller area
  // The owner's BAR1 window from its first byte: the mapping's part of it.
  const ByteView bar1 = windows_.bar1();
  ByteView view;
  if (!bar1.try_subview(offset.value(), bytes, &view)) [[unlikely]] {
    (void)instmem_.bar1_unmap(offset.value());
    return {};
  }
  bar1_offset_ = offset.value();
  mapped_ = true;
  return view;
}

void Nv50InstmemDisplayMemory::unmap_scanout() {
  if (!mapped_) return;
  (void)instmem_.bar1_unmap(bar1_offset_);
  mapped_ = false;
  bar1_offset_ = 0;
}

// --- Bring-up --------------------------------------------------------------------------------------------------------------------------

Nv50DisplayStatus Nv50Display::fail(Nv50DisplayStep step, Nv50DisplayStatus status) {
  teardown();
  step_ = step;
  return status;
}

Nv50DisplayStatus Nv50Display::fail_evo(Nv50DisplayStep step, ES status) {
  evo_status_ = status;
  return fail(step, nv50_display_status(status));
}

Nv50DisplayStatus Nv50Display::start() {
  if (running_) [[unlikely]] return S::BadState;
  step_ = Nv50DisplayStep::None;
  evo_status_ = ES::Ok;
  const Nv50DisplayConfig& c = config_;
  if (!c.allocator || !c.bar0 || !c.time || !c.memory || !c.bios || c.vram_bytes == 0) [[unlikely]] {
    return fail(Nv50DisplayStep::Identify, S::BadArgument);
  }
  const uint64_t aligned = (c.scanout_vram + kMiB - 1) & ~(kMiB - 1);
  if (c.scanout_vram > c.vram_bytes || aligned >= c.scanout_limit || c.scanout_limit > c.vram_bytes ||
      c.scanout_limit - aligned < kNv50MinScanoutBytes) [[unlikely]] {
    return fail(Nv50DisplayStep::Scanout, S::BadArgument);
  }
  // Section 12: every chip of the family has the EVO engine with ctxdmas (EVO1 of DisplayEvo.md 1.1).
  const Optional<ev::NvEvoChip> chip = ev::nv_evo_identify_chipset(c.chipset);
  if (!chip.has_value() || chip.value().family != ev::NvEvoFamily::Evo1 || !chip.value().has_ctxdma) [[unlikely]] {
    return fail(Nv50DisplayStep::Identify, S::Unsupported);
  }
  chip_ = chip.value();
  S status = memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = instance();
  if (status != S::Ok) [[unlikely]] return status;
  // DisplayEvo.md 7.2.
  engine_.emplace(chip_, *c.bar0, *c.time);
  ev::NvEvoInitParams init;
  init.instance_address = instance_.address;
  init.instance_memory = ev::NvEvoMemory::Vram;
  ES e = engine_->init(init);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Engine, e);
  engine_up_ = true;
  resources_ = engine_->resources();
  if (resources_.head_mask == 0) [[unlikely]] return fail_evo(Nv50DisplayStep::Engine, ES::Unsupported);
  status = channel();
  if (status != S::Ok) [[unlikely]] return status;
  // The supervisor's stage work and the interrupt (NvEvoSuperSink runs the stages, then hands the events on).
  outputs_.emplace(*c.bar0, *c.time, chip_);
  stage_.emplace(*c.bar0, chip_, resources_, *outputs_, *c.bios);
  ev::INvEvoEventSink* next = this;
  super_.emplace(*stage_, next);
  irq_.emplace(*c.bar0, chip_, ev::NvEvoInterruptContext{resources_.head_mask, false}, nullptr, nullptr, *super_);
  (void)irq_->start("nv50-display");   // false: no thread, the work runs from interrupt() and the commits' waits
  irq_started_ = true;
  // 7.5 step 7.
  boot_ = ev::NvEvoBootState{};
  e = ev::nv_evo_read_boot_state(*c.bar0, chip_, *stage_, resources_.head_mask, false, boot_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::BootState, e);
  status = scanout();
  if (status != S::Ok) [[unlikely]] return status;
  status = hotplug();
  if (status != S::Ok) [[unlikely]] return status;
  running_ = true;
  return S::Ok;
}

Nv50DisplayStatus Nv50Display::memory() {
  INv50DisplayMemory& memory = *config_.memory;
  // DisplayEvo.md 6.5: the instance block is 64 KiB and 64 KiB aligned (INST takes the address >> 8 with flags in the low byte, 7.2 step
  // 3); 6.3 and 9.4: the push buffer and the sync buffer are 4 KiB, 4 KiB aligned.
  const Optional<Nv50Object> block = memory.allocate(ev::kNvEvoInstanceBytes, ev::kNvEvoInstanceBytes);
  if (!block.has_value()) [[unlikely]] return fail(Nv50DisplayStep::Memory, S::OutOfMemory);
  instance_ = block.value();
  const Optional<Nv50Object> sync = memory.allocate(ev::sync::kBytes, ev::sync::kBytes);
  if (!sync.has_value()) [[unlikely]] return fail(Nv50DisplayStep::Memory, S::OutOfMemory);
  sync_ = sync.value();
  const Optional<Nv50Object> push = memory.allocate(ev::kNvEvoPushBytes, ev::kNvEvoPushBytes);
  if (!push.has_value()) [[unlikely]] return fail(Nv50DisplayStep::Memory, S::OutOfMemory);
  push_ = push.value();
  sync_words_ = words_of(sync_.view);
  push_words_ = words_of(push_.view);
  if (words_of(instance_.view).size() != ev::kNvEvoInstanceBytes / 4 || sync_words_.size() != ev::sync::kBytes / 4 ||
      push_words_.size() != ev::kNvEvoPushBytes / 4) [[unlikely]] {
    return fail(Nv50DisplayStep::Memory, S::BadArgument);
  }
  return S::Ok;
}

Nv50DisplayStatus Nv50Display::instance() {
  // 7.5 step 2 and section 12: the core channel's ctxdmas, created in the display's own instance block and bound in its RAMHT (the RAMHT
  // channel is the channel's user index, 6.5).
  ES e = ev::nv_evo_channel(chip_, ev::NvEvoChannelKind::Core, 0, core_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Instance, e);
  ev::NvEvoInstance block(chip_, words_of(instance_.view));
  e = block.reset();
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Instance, e);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::Vram;
  sync.start = sync_.address;
  sync.limit = sync_.address + ev::sync::kBytes - 1;
  ev::NvEvoCtxDma vram;
  vram.memory = ev::NvEvoMemory::Vram;
  vram.start = 0;
  vram.limit = config_.vram_bytes - 1;
  const ev::NvEvoCtxDma pitch = ev::nv_evo_framebuffer_ctxdma(chip_, config_.vram_bytes, kNv50ScanoutKindPitch);
  const ev::NvEvoCtxDma tiled = ev::nv_evo_framebuffer_ctxdma(chip_, config_.vram_bytes, kNv50ScanoutKindTiled);
  e = block.create_ctxdma(sync, sync_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleSyncBuffer, core_.user, sync_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(vram, vram_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleVram, core_.user, vram_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(pitch, fb_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(kNv50ScanoutKindPitch), core_.user, fb_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(tiled, tiled_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(kNv50ScanoutKindTiled), core_.user, tiled_ctxdma_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Instance, e);
  // The CPU wrote the block through BAR3 (or PRAMIN): flushed before INST points the engine at it.
  if (!config_.memory->flush()) [[unlikely]] return fail(Nv50DisplayStep::Instance, S::Timeout);
  return S::Ok;
}

Nv50DisplayStatus Nv50Display::channel() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 6.3 and 7.5 step 3: the core channel on its VRAM push buffer.
  user_ = ev::nv_evo_user_area(chip_, core_);
  push_buffer_.emplace(chip_, bar0, *config_.time, user_, push_words_, ev::NvEvoMemory::Vram);
  ES e = engine_->start_dma(core_, push_.address, ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::CoreChannel, e);
  core_started_ = true;
  push_buffer_->restart(0);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF.
  e = ev::nv_evo_core_init(chip_, ev::NvEvoCoreInitParams{}, *push_buffer_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::CoreInit, e);
  // 7.5 step 5: GET_CAPABILITIES into the core notifier at the start of the sync buffer.
  caps_ = ev::NvEvoCaps{};
  e = ev::nv_evo_read_caps(chip_, *push_buffer_, sync_words_.first(ev::nv_evo_core_notifier_words(chip_)), *config_.time, caps_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Capabilities, e);
  return S::Ok;
}

Nv50DisplayStatus Nv50Display::scanout() {
  const Nv50DisplayConfig& c = config_;
  driver::IRegisterSpace& bar0 = *c.bar0;
  // The scanout area: 1 MiB aligned, the largest power of two up to kNv50ScanoutBytes that fits the range and that BAR1 can map.
  scanout_vram_ = (c.scanout_vram + kMiB - 1) & ~(kMiB - 1);
  uint64_t bytes = power_of_two_floor(c.scanout_limit - scanout_vram_);
  bytes = bytes < kNv50ScanoutBytes ? bytes : kNv50ScanoutBytes;
  Optional<ByteView> view;
  for (; bytes >= kNv50MinScanoutBytes && !view.has_value(); bytes /= 2) view = c.memory->map_scanout(scanout_vram_, bytes);
  if (!view.has_value()) [[unlikely]] return fail(Nv50DisplayStep::Scanout, S::OutOfMemory);
  scanout_bytes_ = view.value().size();
  scanout_mapped_ = true;
  // The output engine over the board's links and its GPIO (PANEL_POWER), polling the interrupt from its waits (parts.irq).
  gpio_.emplace(bar0, chip_);
  ev::INvEvoLinkProvider* links = c.links;
  if (links == nullptr) links = &links_.emplace(bar0, *c.time, chip_, *c.bios);
  ev::INvEvoEdidSource* edid = c.edid;
  if (edid == nullptr) edid = &edid_.emplace(*c.allocator, bar0, *c.time, chip_, *c.bios);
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
  output_engine_.emplace(chip_, parts);
  ev::NvEvoScanoutMemory memory;
  memory.cpu = view.value();
  // 6.5: the framebuffer ctxdma covers all of VRAM, so the surface offset is the VRAM address. The picture is pitch linear (kind 0).
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(kNv50ScanoutKindPitch), scanout_vram_, ev::surface_target::kVram};
  device_.emplace(*c.time, chip_, output_list_.value(), *edid, push_buffer_.value(), ArrayView<ev::NvEvoPushBuffer* const>(), sync_words_,
                  memory, boot_, c.name, &output_engine_.value());
  // A board without a monitor and with nothing lit is not a failure: hot plug lights it later.
  lit_ = device_->initialize();
  return S::Ok;
}

Nv50DisplayStatus Nv50Display::hotplug() {
  Nv50DisplayBios& bios = *config_.bios;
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
    if (e != ES::Ok) [[unlikely]] return fail_evo(Nv50DisplayStep::Hotplug, e);
    watched_ |= 1u << connector;
  }
  return S::Ok;
}

// --- Running ---------------------------------------------------------------------------------------------------------------------------

bool Nv50Display::interrupt() {
  if (!running_) [[unlikely]] return false;
  ++interrupts_;
  const bool ours = irq_->fast(kNv50IntrDisplay);
  (void)irq_->pump();
  return ours;
}

uint32_t Nv50Display::gpio_edges(const Nv50GpioEvents& edges) {
  if (!running_ || watched_ == 0 || (edges.rising | edges.falling) == 0) return 0;
  ev::NvEvoGpioEvents events;
  events.rising = edges.rising;
  events.falling = edges.falling;
  uint32_t changed = 0, present = 0;
  if (hotplug_->decode(events, changed, present) != ES::Ok) [[unlikely]] return 0;
  if (changed == 0) return 0;
  ++refreshes_;
  if (lit_) {
    (void)device_->refresh_connectors();
  } else {
    lit_ = device_->initialize();
  }
  return changed;
}

void Nv50Display::on_display_events(const ev::NvEvoEvents& events) {
  // The stage work already ran in NvEvoSuperSink; vblank, awaken and exception reports have no consumer in this unit beyond the counts. A
  // lost device is counted: the next register sequence finds it.
  lost_events_ += events.device_lost;
}

// --- Teardown --------------------------------------------------------------------------------------------------------------------------

void Nv50Display::release(Nv50Object& object) {
  if (object.valid()) config_.memory->release(object);
  object = Nv50Object{};
}

void Nv50Display::stop() {
  if (!running_) return;
  teardown();
  step_ = Nv50DisplayStep::None;
}

void Nv50Display::teardown() {
  running_ = false;
  lit_ = false;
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
  gpio_.reset();
  if (irq_started_) irq_->stop();
  irq_started_ = false;
  irq_.reset();
  super_.reset();
  stage_.reset();
  outputs_.reset();
  if (core_started_) {
    uint32_t saved = 0;
    (void)engine_->stop_dma(core_, saved);   // a channel that does not go idle is still taken down by the fini below
  }
  core_started_ = false;
  push_buffer_.reset();
  if (engine_up_) engine_->fini();
  engine_up_ = false;
  engine_.reset();
  if (scanout_mapped_ && config_.memory) config_.memory->unmap_scanout();
  scanout_mapped_ = false;
  scanout_bytes_ = 0;
  sync_words_ = {};
  push_words_ = {};
  if (config_.memory) {
    release(push_);
    release(sync_);
    release(instance_);
  }
  sync_ctxdma_ = vram_ctxdma_ = fb_ctxdma_ = tiled_ctxdma_ = 0;
}

}  // namespace hardware::nv_nv50
