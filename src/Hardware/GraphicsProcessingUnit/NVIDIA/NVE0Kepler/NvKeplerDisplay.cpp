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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplay.hpp"

namespace hardware::nv_kepler {

namespace ev = nv_evo;
using S = NvKeplerStatus;
using ES = ev::NvEvoStatus;

namespace {

// The 32-bit word view of a display object's CPU view. Instance-heap objects start on a 4 KiB boundary of a page-aligned aperture and
// are a multiple of 4 KiB long, and they stay mapped until release(): the cast is checked for size and alignment here, so that every
// other access goes through the bounds-checked view. Empty for a view that cannot be read as words.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// The largest power of two not above `bytes`.
uint64_t power_of_two_floor(uint64_t bytes) { return bytes == 0 ? 0 : uint64_t{1} << (63 - __builtin_clzll(bytes)); }

constexpr uint64_t kMiB = 0x100000;

}  // namespace

const char* nvk_display_step_name(NvKeplerDisplayStep step) {
  switch (step) {
    case NvKeplerDisplayStep::None: return "none";
    case NvKeplerDisplayStep::Identify: return "display: identify";
    case NvKeplerDisplayStep::Memory: return "display: memory";
    case NvKeplerDisplayStep::Instance: return "display: instance block";
    case NvKeplerDisplayStep::Engine: return "display: engine";
    case NvKeplerDisplayStep::CoreChannel: return "display: core channel";
    case NvKeplerDisplayStep::CoreInit: return "display: core init";
    case NvKeplerDisplayStep::Capabilities: return "display: capabilities";
    case NvKeplerDisplayStep::Interrupt: return "display: interrupt";
    case NvKeplerDisplayStep::BootState: return "display: boot state";
    case NvKeplerDisplayStep::Planes: return "display: plane channels";
    case NvKeplerDisplayStep::Scanout: return "display: scanout";
    case NvKeplerDisplayStep::Hotplug: return "display: hot plug";
  }
  return "display: ?";
}

NvKeplerStatus nvk_display_status(ES status) {
  switch (status) {
    case ES::Ok: return S::Ok;
    case ES::Timeout: return S::Timeout;
    case ES::DeviceLost: return S::DeviceLost;
    case ES::NoSpace: return S::OutOfMemory;
    case ES::NotFound: return S::NoFirmware;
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

// --- Memory over the instance memory ----------------------------------------------------------------------------------------------------

Optional<ByteView> NvKeplerInstmemDisplayMemory::map_scanout(uint64_t vram, uint64_t bytes) {
  if (mapped_) [[unlikely]] return {};
  const Optional<uint64_t> offset = instmem_.bar1_map(vram, bytes, 0x00);
  if (!offset.has_value()) return {};   // BAR1 full: the caller tries a smaller area
  const Optional<ByteView> view = instmem_.bar1_view(offset.value(), bytes);
  if (!view.has_value()) [[unlikely]] {
    (void)instmem_.bar1_unmap(offset.value());
    return {};
  }
  bar1_offset_ = offset.value();
  mapped_ = true;
  return view;
}

void NvKeplerInstmemDisplayMemory::unmap_scanout() {
  if (!mapped_) return;
  (void)instmem_.bar1_unmap(bar1_offset_);
  mapped_ = false;
  bar1_offset_ = 0;
}

// --- Bring-up ----------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus NvKeplerDisplay::fail(NvKeplerDisplayStep step, NvKeplerStatus status) {
  teardown();
  step_ = step;
  return status;
}

NvKeplerStatus NvKeplerDisplay::fail_evo(NvKeplerDisplayStep step, ES status) {
  evo_status_ = status;
  return fail(step, nvk_display_status(status));
}

NvKeplerStatus NvKeplerDisplay::start() {
  if (running_) [[unlikely]] return S::BadState;
  step_ = NvKeplerDisplayStep::None;
  evo_status_ = ES::Ok;
  const NvKeplerDisplayConfig& c = config_;
  if (!c.allocator || !c.bar0 || !c.time || !c.memory || !c.bios || c.vram_bytes == 0) [[unlikely]] return fail(NvKeplerDisplayStep::Identify, S::BadArgument);
  const uint64_t aligned = (c.scanout_vram + kMiB - 1) & ~(kMiB - 1);
  if (c.scanout_vram > c.vram_bytes || aligned >= c.scanout_limit || c.scanout_limit > c.vram_bytes ||
      c.scanout_limit - aligned < kNvKeplerMinScanoutBytes) [[unlikely]] {
    return fail(NvKeplerDisplayStep::Scanout, S::BadArgument);
  }
  // NVE0Kepler.md 12: every Kepler display is GF119-style EVO (EVO2).
  const Optional<ev::NvEvoChip> chip = ev::nv_evo_identify_chipset(c.chipset);
  if (!chip.has_value() || chip.value().family != ev::NvEvoFamily::Evo2 || !chip.value().has_ctxdma) [[unlikely]] {
    return fail(NvKeplerDisplayStep::Identify, S::Unsupported);
  }
  chip_ = chip.value();
  S status = memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = instance();
  if (status != S::Ok) [[unlikely]] return status;
  // DisplayEvo.md 7.3.
  engine_.emplace(chip_, *c.bar0, *c.time);
  ev::NvEvoInitParams init;
  init.instance_address = instance_.address;
  init.instance_memory = ev::NvEvoMemory::Vram;
  ES e = engine_->init(init);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Engine, e);
  engine_up_ = true;
  resources_ = engine_->resources();
  if (resources_.head_mask == 0) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Engine, ES::Unsupported);
  status = channel();
  if (status != S::Ok) [[unlikely]] return status;
  // The supervisor's stage work and the interrupt (H6 of DisplayEvo: NvEvoSuperSink runs the stages, then hands the events on).
  outputs_.emplace(*c.bar0, *c.time, chip_);
  stage_.emplace(*c.bar0, chip_, resources_, *outputs_, *c.bios);
  ev::INvEvoEventSink* next = this;
  super_.emplace(*stage_, next);
  irq_.emplace(*c.bar0, chip_, ev::NvEvoInterruptContext{resources_.head_mask, false}, nullptr, nullptr, *super_);
  (void)irq_->start("nvkepler-display");   // false: no thread, the work runs from interrupt() and the commits' waits
  irq_started_ = true;
  // 7.5 step 7.
  boot_ = ev::NvEvoBootState{};
  e = ev::nv_evo_read_boot_state(*c.bar0, chip_, *stage_, resources_.head_mask, false, boot_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::BootState, e);
  // 4a: before the takeover, whose UPDATE applies the planes' usage bounds.
  status = start_planes();
  if (status != S::Ok) [[unlikely]] return status;
  status = scanout();
  if (status != S::Ok) [[unlikely]] return status;
  screen_.emplace(device_.value(), planes());
  status = hotplug();
  if (status != S::Ok) [[unlikely]] return status;
  running_ = true;
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::memory() {
  INvKeplerDisplayMemory& memory = *config_.memory;
  // DisplayEvo.md 6.5: the instance block is 64 KiB and 64 KiB aligned (INST takes the address >> 8 with the low byte of flags, 7.3 step
  // 5); 6.3 and 9.4: the push buffer and the sync buffer are 4 KiB, 4 KiB aligned.
  const Optional<NvKeplerObject> block = memory.allocate(ev::kNvEvoInstanceBytes, ev::kNvEvoInstanceBytes);
  if (!block.has_value()) [[unlikely]] return fail(NvKeplerDisplayStep::Memory, S::OutOfMemory);
  instance_ = block.value();
  const Optional<NvKeplerObject> sync = memory.allocate(ev::sync::kBytes, ev::sync::kBytes);
  if (!sync.has_value()) [[unlikely]] return fail(NvKeplerDisplayStep::Memory, S::OutOfMemory);
  sync_ = sync.value();
  const Optional<NvKeplerObject> push = memory.allocate(ev::kNvEvoPushBytes, ev::kNvEvoPushBytes);
  if (!push.has_value()) [[unlikely]] return fail(NvKeplerDisplayStep::Memory, S::OutOfMemory);
  push_ = push.value();
  sync_words_ = words_of(sync_.view);
  push_words_ = words_of(push_.view);
  if (words_of(instance_.view).size() != ev::kNvEvoInstanceBytes / 4 || sync_words_.size() != ev::sync::kBytes / 4 ||
      push_words_.size() != ev::kNvEvoPushBytes / 4) [[unlikely]] {
    return fail(NvKeplerDisplayStep::Memory, S::BadArgument);
  }
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::instance() {
  // 7.5 step 2: the core channel's ctxdmas in the RAMHT (the RAMHT channel is the channel's user index, 6.5).
  ES e = ev::nv_evo_channel(chip_, ev::NvEvoChannelKind::Core, 0, core_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Instance, e);
  ev::NvEvoInstance& block = block_.emplace(chip_, words_of(instance_.view));
  e = block.reset();
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Instance, e);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::Vram;
  sync.start = sync_.address;
  sync.limit = sync_.address + ev::sync::kBytes - 1;
  ev::NvEvoCtxDma vram;
  vram.memory = ev::NvEvoMemory::Vram;
  vram.start = 0;
  vram.limit = config_.vram_bytes - 1;
  const ev::NvEvoCtxDma framebuffer = ev::nv_evo_framebuffer_ctxdma(chip_, config_.vram_bytes, 0x00);
  e = block.create_ctxdma(sync, sync_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleSyncBuffer, core_.user, sync_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(vram, vram_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleVram, core_.user, vram_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(framebuffer, fb_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(0x00), core_.user, fb_ctxdma_);
  // The block-linear framebuffer ctxdma (kind 0xfe, 9.1: Fermi to Pascal), bound for the plane channels only (4a).
  if (e == ES::Ok) e = block.create_ctxdma(ev::nv_evo_framebuffer_ctxdma(chip_, config_.vram_bytes, 0xfe), fb_bl_ctxdma_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Instance, e);
  // The CPU wrote the block through BAR2: flushed before INST points the engine at it.
  const S status = config_.memory->flush();
  if (status != S::Ok) [[unlikely]] return fail(NvKeplerDisplayStep::Instance, status);
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::channel() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 6.3 and 7.5 step 3: the core channel on its VRAM push buffer (NVE0Kepler.md 12 keeps the push buffers in VRAM, which every Kepler
  // EVO accepts; the GP10x 40-bit address limit of 7.5 step 3 does not arise below 2^40 of VRAM).
  user_ = ev::nv_evo_user_area(chip_, core_);
  push_buffer_.emplace(chip_, bar0, *config_.time, user_, push_words_, ev::NvEvoMemory::Vram);
  ES e = engine_->start_dma(core_, push_.address, ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::CoreChannel, e);
  core_started_ = true;
  push_buffer_->restart(0);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF.
  e = ev::nv_evo_core_init(chip_, ev::NvEvoCoreInitParams{}, *push_buffer_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::CoreInit, e);
  // 7.5 step 5: GET_CAPABILITIES into the core notifier at the start of the sync buffer.
  caps_ = ev::NvEvoCaps{};
  e = ev::nv_evo_read_caps(chip_, *push_buffer_, sync_words_.first(ev::nv_evo_core_notifier_words(chip_)), *config_.time, caps_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Capabilities, e);
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::start_planes() {
  planes_status_ = S::Unsupported;
  planes_step_ = NvKeplerPlanesStep::None;
  if (!config_.planes) return S::Ok;
  NvKeplerDisplayPlanesConfig pc;
  pc.chip = &chip_;
  pc.bar0 = config_.bar0;
  pc.time = config_.time;
  pc.memory = config_.memory;
  pc.engine = &engine_.value();
  pc.instance = &block_.value();
  pc.irq = &irq_.value();
  pc.core = &push_buffer_.value();
  pc.sync = sync_words_;
  pc.interrupts = ev::NvEvoInterruptContext{resources_.head_mask, false};
  pc.head_mask = resources_.head_mask & ((1u << kNvKeplerDisplayHeads) - 1);
  pc.vram_bytes = config_.vram_bytes;
  pc.sync_ctxdma = sync_ctxdma_;
  pc.vram_ctxdma = vram_ctxdma_;
  pc.framebuffer_ctxdma = fb_ctxdma_;
  pc.framebuffer_bl_ctxdma = fb_bl_ctxdma_;
  NvKeplerDisplayPlanes& planes = planes_.emplace(pc);
  planes_status_ = planes.start();
  planes_step_ = planes.step();
  if (planes_status_ != S::Ok) [[unlikely]] {
    planes_.reset();
    // Only a lost device stops the display; otherwise it runs on the core alone.
    if (planes_status_ == S::DeviceLost) return fail(NvKeplerDisplayStep::Planes, S::DeviceLost);
    return S::Ok;
  }
  __atomic_store_n(&planes_live_, &planes, __ATOMIC_RELEASE);
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::scanout() {
  const NvKeplerDisplayConfig& c = config_;
  driver::IRegisterSpace& bar0 = *c.bar0;
  // The scanout area: 1 MiB aligned, the largest power of two up to kNvKeplerScanoutBytes that fits the range and that BAR1 can map.
  scanout_vram_ = (c.scanout_vram + kMiB - 1) & ~(kMiB - 1);
  uint64_t bytes = power_of_two_floor(c.scanout_limit - scanout_vram_);
  bytes = bytes < kNvKeplerScanoutBytes ? bytes : kNvKeplerScanoutBytes;
  Optional<ByteView> view;
  for (; bytes >= kNvKeplerMinScanoutBytes && !view.has_value(); bytes /= 2) view = c.memory->map_scanout(scanout_vram_, bytes);
  if (!view.has_value()) [[unlikely]] return fail(NvKeplerDisplayStep::Scanout, S::OutOfMemory);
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
  // 6.5: the framebuffer ctxdma covers all of VRAM, so the surface offset is the VRAM address.
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(0x00), scanout_vram_, ev::surface_target::kVram};
  device_.emplace(*c.time, chip_, output_list_.value(), *edid, push_buffer_.value(), ArrayView<ev::NvEvoPushBuffer* const>(), sync_words_, memory,
                  boot_, c.name, &output_engine_.value());
  // A board without a monitor and nothing lit is not a failure: hot plug lights it later.
  lit_ = device_->initialize();
  return S::Ok;
}

NvKeplerStatus NvKeplerDisplay::hotplug() {
  NvKeplerDisplayBios& bios = *config_.bios;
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
    if (e != ES::Ok) [[unlikely]] return fail_evo(NvKeplerDisplayStep::Hotplug, e);
    watched_ |= 1u << connector;
  }
  return S::Ok;
}

// --- Running -----------------------------------------------------------------------------------------------------------------------------

bool NvKeplerDisplay::interrupt() {
  if (!running_) [[unlikely]] return false;
  ++interrupts_;
  const bool ours = irq_->fast(ev::nv_evo_pmc_bits(chip_).display);
  (void)irq_->pump();
  return ours;
}

uint32_t NvKeplerDisplay::gpio_edges(const NvKeplerGpioIntr& edges) {
  if (!running_ || watched_ == 0 || (edges.rising | edges.falling) == 0) return 0;
  ev::NvEvoGpioEvents events;
  events.rising = edges.rising;
  events.falling = edges.falling;
  uint32_t changed = 0, present = 0;
  if (hotplug_->decode(events, changed, present) != ES::Ok) [[unlikely]] return 0;
  if (changed == 0) return 0;
  ++refreshes_;
  if (lit_) {
    (void)screen_->refresh_connectors();
  } else {
    lit_ = screen_->initialize();
  }
  return changed;
}

void NvKeplerDisplay::on_display_events(const ev::NvEvoEvents& events) {
  // The stage work already ran in NvEvoSuperSink. A lost device is counted: the next register sequence of the device finds it.
  lost_events_ += events.device_lost;
  // 4a: vblank and channel exceptions go to the planes (atomics only there: this may run on the interrupt's thread).
  if (NvKeplerDisplayPlanes* planes = __atomic_load_n(&planes_live_, __ATOMIC_ACQUIRE)) planes->on_events(events);
}

// --- Teardown ----------------------------------------------------------------------------------------------------------------------------

void NvKeplerDisplay::release(NvKeplerObject& object) {
  if (object.valid()) config_.memory->release(object);
  object = NvKeplerObject{};
}

void NvKeplerDisplay::stop() {
  if (!running_) return;
  teardown();
  step_ = NvKeplerDisplayStep::None;
}

void NvKeplerDisplay::teardown() {
  running_ = false;
  lit_ = false;
  screen_.reset();
  __atomic_store_n(&planes_live_, static_cast<NvKeplerDisplayPlanes*>(nullptr), __ATOMIC_RELEASE);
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
  // The planes after the interrupt work (nothing hands them events any more) and before the core channel (their teardown hides the
  // cursors through it).
  planes_.reset();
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
  block_.reset();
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
}

}  // namespace hardware::nv_kepler
