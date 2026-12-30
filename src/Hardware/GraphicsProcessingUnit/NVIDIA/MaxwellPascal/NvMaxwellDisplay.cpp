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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"

namespace hardware::nv_maxwell {

namespace ev = nv_evo;
using S = NvMaxwellStatus;
using ES = ev::NvEvoStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kObjectAlign = 0x10000;   // the instance block's 64 KiB alignment (DisplayEvo.md 6.5)

// The 32-bit word view of a display object's CPU view. The views come from BAR1 windows that start on a 2 MiB boundary of a mapped
// aperture (or from a test's word-aligned memory) and stay valid until release(): size and alignment are checked here, so that every other
// access goes through the bounds-checked view. Empty for a view that cannot be read as words.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

// Section 12's table. Every row shares the GK110 base and the GK104 overlay / overlay-immediate / cursor classes.
constexpr NvMaxwellDisplayClasses kClasses[] = {
    {NvMaxwellDisplay::Gm107, 0x9470, 0x947d, 0x927c, 0x917e, 0x917b, 0x917a, false},
    {NvMaxwellDisplay::Gm200, 0x9570, 0x957d, 0x927c, 0x917e, 0x917b, 0x917a, false},
    {NvMaxwellDisplay::Gp100, 0x9770, 0x977d, 0x927c, 0x917e, 0x917b, 0x917a, false},
    {NvMaxwellDisplay::Gp102, 0x9870, 0x987d, 0x927c, 0x917e, 0x917b, 0x917a, true},
};

}  // namespace

Optional<NvMaxwellDisplayClasses> nvmaxwell_display_classes(const NvMaxwellChip& chip) {
  if (chip.tegra) return {};
  for (const NvMaxwellDisplayClasses& row : kClasses) {
    if (row.display == chip.display) return row;
  }
  return {};
}

const char* nvmaxwell_display_step_name(NvMaxwellDisplayStep step) {
  switch (step) {
    case NvMaxwellDisplayStep::None: return "none";
    case NvMaxwellDisplayStep::Identify: return "display: identify";
    case NvMaxwellDisplayStep::Memory: return "display: memory";
    case NvMaxwellDisplayStep::Instance: return "display: instance block";
    case NvMaxwellDisplayStep::Engine: return "display: engine";
    case NvMaxwellDisplayStep::CoreChannel: return "display: core channel";
    case NvMaxwellDisplayStep::CoreInit: return "display: core init";
    case NvMaxwellDisplayStep::Capabilities: return "display: capabilities";
    case NvMaxwellDisplayStep::BootState: return "display: boot state";
    case NvMaxwellDisplayStep::Scanout: return "display: scanout";
    case NvMaxwellDisplayStep::Hotplug: return "display: hot plug";
  }
  return "display: ?";
}

NvMaxwellStatus nvmaxwell_display_status(ES status) {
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
    case ES::TrainingFailed: return S::FirmwareError;
  }
  return S::FirmwareError;
}

// --- BAR1 windows ------------------------------------------------------------------------------------------------------------------------

NvMaxwellBar1DisplayMemory::NvMaxwellBar1DisplayMemory(NvMaxwellMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                       INvMaxwellAperture& cpu, uint64_t top)
    : memory_(memory), bar0_(bar0), time_(time), cpu_(cpu), top_(top & ~(kNvMaxwellBar1WindowAlign - 1)), cursor_(top_) {}

NvMaxwellBar1DisplayMemory::~NvMaxwellBar1DisplayMemory() {
  // The owner releases every object first; anything left is put back here so that the linear view is whole again.
  for (Window& w : windows_) {
    if (!w.used) continue;
    restore_window(w.start, w.bytes, w.bytes);
    w = Window{};
  }
}

bool NvMaxwellBar1DisplayMemory::map_window(uint64_t window, uint64_t window_bytes, const NvMaxwellVramBlock& block) {
  NvMaxwellAddressSpace& bar1 = memory_.bar1();
  // The tables of the linear view already cover the window, so neither the unmap nor the map allocates.
  if (bar1.unmap(window, window_bytes) != S::Ok) [[unlikely]] return false;
  NvMaxwellMapRequest map;
  map.va = window;
  map.bytes = block.bytes;
  map.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  map.physical = block.address;
  map.kind = 0;   // pitch (DisplayEvo.md 9.1: the core surface is pitch linear)
  if (bar1.map(map) != S::Ok) [[unlikely]] {
    restore_window(window, window_bytes, 0);
    return false;
  }
  // BAR1 is bound (9.4): its TLB still holds the linear translations of the window.
  if (bar1.invalidate(bar0_, time_, true) != S::Ok) [[unlikely]] {
    restore_window(window, window_bytes, block.bytes);
    return false;
  }
  return true;
}

void NvMaxwellBar1DisplayMemory::restore_window(uint64_t window, uint64_t window_bytes, uint64_t mapped_bytes) {
  NvMaxwellAddressSpace& bar1 = memory_.bar1();
  if (mapped_bytes != 0) (void)bar1.unmap(window, mapped_bytes);
  NvMaxwellMapRequest map;
  map.va = window;
  map.bytes = window_bytes;
  map.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  map.physical = window;   // the linear view: BAR1 offset = VRAM address
  map.kind = 0;
  // A failure leaves the window unmapped until the memory stage takes BAR1 down; a dead GPU is not invalidated.
  if (bar1.map(map) == S::Ok && !nvmaxwell_is_dead(bar0_.read32(0x000000))) (void)bar1.invalidate(bar0_, time_, true);
}

Optional<NvMaxwellDisplayObject> NvMaxwellBar1DisplayMemory::allocate(uint64_t bytes, uint64_t align, bool scanout) {
  if (bytes == 0 || (bytes & (kObjectAlign - 1)) != 0 || align == 0 || (align & (align - 1)) != 0 || bytes > top_) [[unlikely]] return {};
  Window* slot = nullptr;
  for (Window& w : windows_) {
    if (!w.used) {
      slot = &w;
      break;
    }
  }
  if (slot == nullptr) [[unlikely]] return {};
  const uint64_t window_bytes = round_up(bytes, kNvMaxwellBar1WindowAlign);
  if (cursor_ < window_bytes) return {};   // BAR1's linear view has no room left below USERD: the caller may ask for less
  const uint64_t window = cursor_ - window_bytes;
  Optional<NvMaxwellVramBlock> block = memory_.allocate_vram(bytes, align < kObjectAlign ? kObjectAlign : align, false, scanout);
  if (!block.has_value()) return {};
  if (!map_window(window, window_bytes, block.value())) [[unlikely]] {
    memory_.release_vram(block.value());
    return {};
  }
  const ByteView view = cpu_.map(window, bytes);
  if (view.size() < bytes) [[unlikely]] {
    restore_window(window, window_bytes, block.value().bytes);
    memory_.release_vram(block.value());
    return {};
  }
  *slot = Window{window, window_bytes, true};
  cursor_ = window;
  ++live_;
  NvMaxwellDisplayObject object;
  object.vram = block.value();
  object.window = window;
  object.window_bytes = window_bytes;
  object.view = view.first(bytes);
  return object;
}

void NvMaxwellBar1DisplayMemory::release(NvMaxwellDisplayObject& object) {
  if (!object.valid()) return;
  for (Window& w : windows_) {
    if (!w.used || w.start != object.window) continue;
    restore_window(w.start, w.bytes, object.vram.bytes);
    w.used = false;
    --live_;
    break;
  }
  memory_.release_vram(object.vram);
  object = NvMaxwellDisplayObject{};
  // The cursor climbs back over every free window at the bottom of the carved range.
  bool moved = true;
  while (moved) {
    moved = false;
    for (Window& w : windows_) {
      if (!w.used && w.bytes != 0 && w.start == cursor_) {
        cursor_ += w.bytes;
        w = Window{};
        moved = true;
      }
    }
  }
}

NvMaxwellStatus NvMaxwellBar1DisplayMemory::flush() { return nvmaxwell_host_flush(bar0_, time_); }

// --- Bring-up ----------------------------------------------------------------------------------------------------------------------------

NvMaxwellStatus NvMaxwellDisplayEngine::fail(NvMaxwellDisplayStep step, NvMaxwellStatus status) {
  teardown();
  step_ = step;
  return status;
}

NvMaxwellStatus NvMaxwellDisplayEngine::fail_evo(NvMaxwellDisplayStep step, ES status) {
  evo_status_ = status;
  return fail(step, nvmaxwell_display_status(status));
}

NvMaxwellStatus NvMaxwellDisplayEngine::identify() {
  const Optional<NvMaxwellDisplayClasses> classes = nvmaxwell_display_classes(config_.chip);
  if (!classes.has_value()) [[unlikely]] return fail(NvMaxwellDisplayStep::Identify, S::Unsupported);
  classes_ = classes.value();
  const Optional<ev::NvEvoChip> chip = ev::nv_evo_identify_chipset(config_.chip.chipset);
  if (!chip.has_value()) [[unlikely]] return fail(NvMaxwellDisplayStep::Identify, S::Unsupported);
  const ev::NvEvoChip& c = chip.value();
  // Both documents must agree on the classes and the channel-control scheme of section 12 (and on EVO2 with ctxdmas, DisplayEvo 1.1).
  const bool same = c.family == ev::NvEvoFamily::Evo2 && c.has_ctxdma && c.classes.root == classes_.root &&
                    c.classes.core == classes_.core && c.classes.base == classes_.base && c.classes.overlay == classes_.overlay &&
                    c.classes.overlay_imm == classes_.overlay_imm && c.classes.cursor == classes_.cursor &&
                    c.gp102_push_registers == classes_.gp102_scheme;
  if (!same) [[unlikely]] return fail(NvMaxwellDisplayStep::Identify, S::Unsupported);
  chip_ = c;
  pmc_ = ev::nv_evo_pmc_bits(chip_);
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::start() {
  if (running_) [[unlikely]] return S::BadArgument;
  step_ = NvMaxwellDisplayStep::None;
  evo_status_ = ES::Ok;
  const NvMaxwellDisplayConfig& c = config_;
  if (!c.allocator || !c.bar0 || !c.time || !c.memory || !c.bios || c.vram_bytes == 0) [[unlikely]] {
    return fail(NvMaxwellDisplayStep::Identify, S::BadArgument);
  }
  S status = identify();
  if (status != S::Ok) [[unlikely]] return status;
  if (status = memory(); status != S::Ok) [[unlikely]] return status;
  if (status = instance(); status != S::Ok) [[unlikely]] return status;
  // DisplayEvo.md 7.3.
  engine_.emplace(chip_, *c.bar0, *c.time);
  ev::NvEvoInitParams init;
  init.instance_address = instance_address();
  init.instance_memory = ev::NvEvoMemory::Vram;
  ES e = engine_->init(init);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Engine, e);
  engine_up_ = true;
  resources_ = engine_->resources();
  if (resources_.head_mask == 0) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Engine, ES::Unsupported);
  if (status = channel(); status != S::Ok) [[unlikely]] return status;
  // The supervisor's stage work and the interrupt with the GPIO block (hot-plug edges, PMC bit 21).
  outputs_.emplace(*c.bar0, *c.time, chip_);
  stage_.emplace(*c.bar0, chip_, resources_, *outputs_, *c.bios);
  ev::INvEvoEventSink* next = this;
  super_.emplace(*stage_, next);
  gpio_.emplace(*c.bar0, chip_);
  irq_.emplace(*c.bar0, chip_, ev::NvEvoInterruptContext{resources_.head_mask, false}, &gpio_.value(), nullptr, *super_);
  (void)irq_->start("nvmaxwell-display");   // false: no thread, the work runs from interrupt() and the commits' waits
  irq_started_ = true;
  // 7.5 step 7.
  boot_ = ev::NvEvoBootState{};
  e = ev::nv_evo_read_boot_state(*c.bar0, chip_, *stage_, resources_.head_mask, false, boot_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::BootState, e);
  if (status = scanout_area(); status != S::Ok) [[unlikely]] return status;
  if (status = hotplug(); status != S::Ok) [[unlikely]] return status;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::memory() {
  const Optional<NvMaxwellDisplayObject> objects = config_.memory->allocate(kNvMaxwellDisplayObjectBytes, kObjectAlign, false);
  if (!objects.has_value()) [[unlikely]] return fail(NvMaxwellDisplayStep::Memory, S::OutOfMemory);
  objects_ = objects.value();
  const ByteView view = objects_.view;
  if (view.size() < kNvMaxwellDisplayObjectBytes) [[unlikely]] return fail(NvMaxwellDisplayStep::Memory, S::BadArgument);
  instance_words_ = words_of(view.subview(0, ev::kNvEvoInstanceBytes));
  sync_words_ = words_of(view.subview(kNvMaxwellDisplaySyncOffset, ev::sync::kBytes));
  push_words_ = words_of(view.subview(kNvMaxwellDisplayPushOffset, ev::kNvEvoPushBytes));
  if (instance_words_.size() != ev::kNvEvoInstanceBytes / 4 || sync_words_.size() != ev::sync::kBytes / 4 ||
      push_words_.size() != ev::kNvEvoPushBytes / 4) [[unlikely]] {
    return fail(NvMaxwellDisplayStep::Memory, S::BadArgument);
  }
  // VRAM handed out may hold an earlier user's data: the sync buffer and the push buffer start clean (the block is reset below).
  sync_words_.fill(0);
  push_words_.fill(0);
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::instance() {
  // 7.5 step 2: the core channel's ctxdmas in the RAMHT (the RAMHT channel is the channel's user index, 6.5).
  ES e = ev::nv_evo_channel(chip_, ev::NvEvoChannelKind::Core, 0, core_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Instance, e);
  ev::NvEvoInstance block(chip_, instance_words_);
  e = block.reset();
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Instance, e);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::Vram;
  sync.start = sync_address();
  sync.limit = sync_address() + ev::sync::kBytes - 1;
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
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Instance, e);
  // The CPU wrote the block through BAR1: flushed before INST points the engine at it.
  const S status = config_.memory->flush();
  if (status != S::Ok) [[unlikely]] return fail(NvMaxwellDisplayStep::Instance, status);
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::channel() {
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 6.3 and 7.5 step 3 (12: the GP102 start-up of the push registers at 0x611494 on GP102..GP108, which NvEvoEngine picks by the chip).
  user_ = ev::nv_evo_user_area(chip_, core_);
  push_buffer_.emplace(chip_, bar0, *config_.time, user_, push_words_, ev::NvEvoMemory::Vram);
  ES e = engine_->start_dma(core_, push_address(), ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::CoreChannel, e);
  core_started_ = true;
  push_buffer_->restart(0);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF.
  e = ev::nv_evo_core_init(chip_, ev::NvEvoCoreInitParams{}, *push_buffer_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::CoreInit, e);
  // 7.5 step 5: GET_CAPABILITIES into the core notifier at the start of the sync buffer.
  caps_ = ev::NvEvoCaps{};
  e = ev::nv_evo_read_caps(chip_, *push_buffer_, sync_words_.first(ev::nv_evo_core_notifier_words(chip_)), *config_.time, caps_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Capabilities, e);
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::scanout_area() {
  const NvMaxwellDisplayConfig& c = config_;
  driver::IRegisterSpace& bar0 = *c.bar0;
  // The largest power of two from 32 MiB down to 8 MiB that VRAM (a displayable heap) and BAR1 can give, 1 MiB aligned.
  for (uint64_t bytes = kNvMaxwellScanoutBytes; bytes >= kNvMaxwellMinScanoutBytes && !scanout_.valid(); bytes /= 2) {
    const Optional<NvMaxwellDisplayObject> area = c.memory->allocate(bytes, kMiB, true);
    if (area.has_value()) scanout_ = area.value();
  }
  if (!scanout_.valid()) [[unlikely]] return fail(NvMaxwellDisplayStep::Scanout, S::OutOfMemory);
  // The output engine over the board's links and its GPIO (PANEL_POWER), polling the interrupt from its waits.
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
  memory.cpu = scanout_.view;
  // 6.5: the framebuffer ctxdma covers all of VRAM, so the surface offset is the VRAM address.
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(0x00), scanout_.vram.address, ev::surface_target::kVram};
  device_.emplace(*c.time, chip_, output_list_.value(), *edid, push_buffer_.value(), ArrayView<ev::NvEvoPushBuffer* const>(), sync_words_,
                  memory, boot_, c.name, &output_engine_.value());
  // A board without a monitor and nothing lit is not a failure: hot plug lights it later.
  lit_ = device_->initialize();
  return S::Ok;
}

NvMaxwellStatus NvMaxwellDisplayEngine::hotplug() {
  NvMaxwellDisplayBios& bios = *config_.bios;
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
    if (e != ES::Ok) [[unlikely]] return fail_evo(NvMaxwellDisplayStep::Hotplug, e);
    watched_ |= 1u << connector;
  }
  return S::Ok;
}

// --- Running -----------------------------------------------------------------------------------------------------------------------------

bool NvMaxwellDisplayEngine::interrupt(uint32_t pmc_leaf0) {
  if (!running_) [[unlikely]] return false;
  const uint32_t ours = pmc_leaf0 & (pmc_.display | pmc_.gpio_aux);
  if (ours == 0) return false;
  ++interrupts_;
  const bool claimed = irq_->fast(ours);
  (void)irq_->pump();
  return claimed;
}

void NvMaxwellDisplayEngine::on_display_events(const ev::NvEvoEvents& events) {
  // The stage work already ran in NvEvoSuperSink. A lost device is counted (the device's next register read finds it); channel exceptions
  // are counted (NvEvoInterrupt acknowledged them, with the GP102 error words of 12 on GP102..GP108).
  // With a thread this runs there, so the counters the owner reads are updated atomically.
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

// --- Teardown ----------------------------------------------------------------------------------------------------------------------------

void NvMaxwellDisplayEngine::stop() {
  if (!running_) return;
  teardown();
  step_ = NvMaxwellDisplayStep::None;
}

void NvMaxwellDisplayEngine::teardown() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // The deferred routine first: with a thread it may be refreshing the connectors, and it must be over before anything it uses goes.
  if (irq_started_) irq_->stop();
  irq_started_ = false;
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
  irq_.reset();
  gpio_.reset();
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
  instance_words_ = {};
  sync_words_ = {};
  push_words_ = {};
  if (config_.memory) {
    config_.memory->release(scanout_);
    config_.memory->release(objects_);
  }
  scanout_ = NvMaxwellDisplayObject{};
  objects_ = NvMaxwellDisplayObject{};
}

}  // namespace hardware::nv_maxwell
