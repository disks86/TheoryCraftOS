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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"

namespace hardware::nv_fermi {

namespace ev = nv_evo;
using S = NvFermiStatus;
using ES = ev::NvEvoStatus;

namespace {

// The 32-bit word view of a display object's CPU view. Instance-memory objects start on a 4 KiB boundary of the page-aligned BAR2
// aperture (or a test's buffer), are a multiple of 4 KiB long and stay mapped until release(): the cast is checked for size and alignment
// here, so that every other access goes through the bounds-checked view. Empty for a view that cannot be read as words.
ArrayView<uint32_t> words_of(ByteView bytes) {
  const uintptr_t at = reinterpret_cast<uintptr_t>(bytes.data());
  if (bytes.empty() || (bytes.size() & 3u) != 0 || (at & (alignof(uint32_t) - 1)) != 0) [[unlikely]] return {};
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

constexpr uint64_t kMiB = 0x100000;

}  // namespace

const char* nvf_display_step_name(NvFermiDisplayStep step) {
  switch (step) {
    case NvFermiDisplayStep::None: return "none";
    case NvFermiDisplayStep::Identify: return "display: identify";
    case NvFermiDisplayStep::Memory: return "display: memory";
    case NvFermiDisplayStep::Instance: return "display: instance block";
    case NvFermiDisplayStep::Engine: return "display: engine";
    case NvFermiDisplayStep::Resources: return "display: resources";
    case NvFermiDisplayStep::CoreChannel: return "display: core channel";
    case NvFermiDisplayStep::CoreInit: return "display: core init";
    case NvFermiDisplayStep::Capabilities: return "display: capabilities";
    case NvFermiDisplayStep::BootState: return "display: boot state";
    case NvFermiDisplayStep::Scanout: return "display: scanout";
    case NvFermiDisplayStep::Hotplug: return "display: hot plug";
  }
  return "display: ?";
}

NvFermiStatus nvf_display_status(ES status) {
  switch (status) {
    case ES::Ok: return S::Ok;
    case ES::Timeout: return S::Timeout;
    case ES::DeviceLost: return S::NoDevice;
    case ES::NoSpace: return S::NoSpace;
    case ES::NotFound: return S::NoFirmware;
    case ES::GspOwned:
    case ES::Unsupported: return S::Unsupported;
    case ES::BadArgument:
    case ES::Truncated:
    case ES::BadCommand: return S::BadArgument;
    case ES::NoDevice:
    case ES::Nack:
    case ES::BusError:
    case ES::TrainingFailed: return S::DeviceError;
  }
  return S::DeviceError;
}

// --- Memory over NvFermiMemory ---------------------------------------------------------------------------------------------------------

Optional<NvFermiInstanceBlock> NvFermiMemoryDisplayMemory::allocate(uint64_t bytes, uint64_t align) {
  return memory_.instance().allocate(bytes, align, true);
}

void NvFermiMemoryDisplayMemory::release(const NvFermiInstanceBlock& block) { (void)memory_.instance().release(block.vram); }

Optional<NvFermiScanout> NvFermiMemoryDisplayMemory::map_scanout(uint64_t bytes) {
  if (mapped_ || bytes == 0 || (bytes & 0xfffu) != 0) [[unlikely]] return {};
  // The CPU reaches the area through the kernel's BAR1 mapping from bar1_offset_; BAR1 itself is mapped there below.
  if (bytes > bar1_view_.size()) return {};   // BAR1 too small for this size: the caller asks for less
  nv_memfifo::NvMemFifoVramRequest request;
  request.bytes = bytes;
  request.page_bytes = kMiB;
  request.scanout = true;
  const Optional<nv_memfifo::NvMemFifoVramBlock> block = memory_.allocate_vram(request);
  if (!block.has_value()) return {};   // VRAM cannot give that much: the caller asks for less
  NvFermiMapping mapping;
  mapping.va = bar1_offset_;
  mapping.bytes = bytes;
  mapping.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  mapping.physical = block.value().address;
  mapping.page_shift = 12;
  mapping.kind = 0x00;   // pitch (DisplayEvo.md 9.1)
  if (memory_.map(memory_.bar1(), mapping, &scanout_mapped_) != S::Ok) [[unlikely]] {
    (void)memory_.release_vram(block.value().address);
    return {};
  }
  scanout_vram_ = block.value().address;
  scanout_bytes_ = bytes;
  allocated_ = mapped_ = true;
  NvFermiScanout out;
  out.vram = scanout_vram_;
  out.cpu = bar1_view_.first(bytes);
  return out;
}

void NvFermiMemoryDisplayMemory::unmap_scanout() {
  if (mapped_) (void)memory_.unmap(memory_.bar1(), bar1_offset_, scanout_bytes_, scanout_mapped_);
  if (allocated_) (void)memory_.release_vram(scanout_vram_);
  mapped_ = allocated_ = false;
  scanout_vram_ = scanout_bytes_ = 0;
}

NvFermiStatus NvFermiMemoryDisplayMemory::flush() { return nvf_bar_write_flush(bar0_, time_); }

// --- Bring-up ----------------------------------------------------------------------------------------------------------------------------

NvFermiStatus NvFermiDisplayEngine::fail(NvFermiDisplayStep step, NvFermiStatus status) {
  teardown();
  step_ = step;
  return status;
}

NvFermiStatus NvFermiDisplayEngine::fail_evo(NvFermiDisplayStep step, ES status) {
  evo_status_ = status;
  return fail(step, nvf_display_status(status));
}

NvFermiStatus NvFermiDisplayEngine::start() {
  if (running_) [[unlikely]] return S::BadArgument;
  step_ = NvFermiDisplayStep::None;
  evo_status_ = ES::Ok;
  const NvFermiDisplayEngineConfig& c = config_;
  if (!c.allocator || !c.bar0 || !c.time || !c.memory || !c.bios || c.vram_bytes == 0) [[unlikely]] {
    return fail(NvFermiDisplayStep::Identify, S::BadArgument);
  }
  // Step 1 (section 12, 7.2).
  S status = nvf_display_identify(c.chip, *c.bar0, &identity_);
  if (status != S::Ok) [[unlikely]] return fail(NvFermiDisplayStep::Identify, status == S::DeviceError ? S::Unsupported : status);
  if (!identity_.present || !identity_.evo.has_ctxdma) [[unlikely]] return fail(NvFermiDisplayStep::Identify, S::Unsupported);
  // Step 2.
  status = memory();
  if (status != S::Ok) [[unlikely]] return status;
  status = instance();
  if (status != S::Ok) [[unlikely]] return status;
  // Step 3: DisplayEvo.md 7.2 (EVO1) or 7.3 (EVO2).
  engine_.emplace(identity_.evo, *c.bar0, *c.time);
  ev::NvEvoInitParams init;
  init.instance_address = instance_.vram;
  init.instance_memory = ev::NvEvoMemory::Vram;
  ES e = engine_->init(init);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Engine, e);
  engine_up_ = true;
  status = nvf_display_read_resources(*c.bar0, &identity_);
  if (status != S::Ok) [[unlikely]] return fail(NvFermiDisplayStep::Resources, status == S::DeviceError ? S::Unsupported : status);
  if (!identity_.present) [[unlikely]] return fail(NvFermiDisplayStep::Resources, S::Unsupported);   // no head, or no output resource
  // Step 4.
  status = channel();
  if (status != S::Ok) [[unlikely]] return status;
  // Step 5: the supervisor's stage work and the interrupt (NvEvoSuperSink runs the stages, then hands the events on).
  const ev::NvEvoChip& chip = identity_.evo;
  const ev::NvEvoResources& resources = identity_.resources;
  outputs_.emplace(*c.bar0, *c.time, chip);
  stage_.emplace(*c.bar0, chip, resources, *outputs_, *c.bios);
  ev::INvEvoEventSink* next = this;
  super_.emplace(*stage_, next);
  irq_.emplace(*c.bar0, chip, ev::NvEvoInterruptContext{resources.head_mask, false}, nullptr, nullptr, *super_);
  (void)irq_->start("nv-fermi-display");   // false: no thread, the work runs from interrupt() and the commits' waits
  irq_started_ = true;
  // 7.5 step 7: what the VBIOS lit.
  boot_ = ev::NvEvoBootState{};
  e = ev::nv_evo_read_boot_state(*c.bar0, chip, *stage_, resources.head_mask, false, boot_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::BootState, e);
  status = scanout();
  if (status != S::Ok) [[unlikely]] return status;
  // Step 6.
  status = hotplug();
  if (status != S::Ok) [[unlikely]] return status;
  running_ = true;
  return S::Ok;
}

NvFermiStatus NvFermiDisplayEngine::memory() {
  INvFermiDisplayMemory& memory = *config_.memory;
  // DisplayEvo.md 6.5: the instance block is 64 KiB and 64 KiB aligned (INST takes the address >> 8 with the low byte of flags); 6.3 and
  // 9.4: the push buffer and the sync buffer are 4 KiB, 4 KiB aligned.
  const Optional<NvFermiInstanceBlock> block = memory.allocate(ev::kNvEvoInstanceBytes, ev::kNvEvoInstanceBytes);
  if (!block.has_value()) [[unlikely]] return fail(NvFermiDisplayStep::Memory, S::NoSpace);
  instance_ = block.value();
  const Optional<NvFermiInstanceBlock> sync = memory.allocate(ev::sync::kBytes, ev::sync::kBytes);
  if (!sync.has_value()) [[unlikely]] return fail(NvFermiDisplayStep::Memory, S::NoSpace);
  sync_ = sync.value();
  const Optional<NvFermiInstanceBlock> push = memory.allocate(ev::kNvEvoPushBytes, ev::kNvEvoPushBytes);
  if (!push.has_value()) [[unlikely]] return fail(NvFermiDisplayStep::Memory, S::NoSpace);
  push_ = push.value();
  sync_words_ = words_of(sync_.view);
  push_words_ = words_of(push_.view);
  if ((instance_.vram & (ev::kNvEvoInstanceBytes - 1)) != 0 || words_of(instance_.view).size() != ev::kNvEvoInstanceBytes / 4 ||
      sync_words_.size() != ev::sync::kBytes / 4 || push_words_.size() != ev::kNvEvoPushBytes / 4) [[unlikely]] {
    return fail(NvFermiDisplayStep::Memory, S::BadArgument);
  }
  return S::Ok;
}

NvFermiStatus NvFermiDisplayEngine::instance() {
  const ev::NvEvoChip& chip = identity_.evo;
  // 7.5 step 2: the core channel's ctxdmas in the RAMHT (the RAMHT channel is the channel's user index, 6.5).
  ES e = ev::nv_evo_channel(chip, ev::NvEvoChannelKind::Core, 0, core_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Instance, e);
  ev::NvEvoInstance block(chip, words_of(instance_.view));
  e = block.reset();
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Instance, e);
  ev::NvEvoCtxDma sync;
  sync.memory = ev::NvEvoMemory::Vram;
  sync.start = sync_.vram;
  sync.limit = sync_.vram + ev::sync::kBytes - 1;
  ev::NvEvoCtxDma vram;
  vram.memory = ev::NvEvoMemory::Vram;
  vram.start = 0;
  vram.limit = config_.vram_bytes - 1;
  // The scanout surface is pitch linear (DisplayEvo.md 9.1): one framebuffer ctxdma of kind 0x00 over all of VRAM.
  const ev::NvEvoCtxDma framebuffer = ev::nv_evo_framebuffer_ctxdma(chip, config_.vram_bytes, 0x00);
  e = block.create_ctxdma(sync, sync_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleSyncBuffer, core_.user, sync_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(vram, vram_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::kNvEvoHandleVram, core_.user, vram_ctxdma_);
  if (e == ES::Ok) e = block.create_ctxdma(framebuffer, fb_ctxdma_);
  if (e == ES::Ok) e = block.bind(ev::nv_evo_handle_framebuffer(0x00), core_.user, fb_ctxdma_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Instance, e);
  // The CPU wrote the block through BAR2: flushed (9.5) before INST points the engine at it.
  const S status = config_.memory->flush();
  if (status != S::Ok) [[unlikely]] return fail(NvFermiDisplayStep::Instance, status);
  return S::Ok;
}

NvFermiStatus NvFermiDisplayEngine::channel() {
  const ev::NvEvoChip& chip = identity_.evo;
  driver::IRegisterSpace& bar0 = *config_.bar0;
  // 6.3 and 7.5 step 3: the core channel on its VRAM push buffer.
  user_ = ev::nv_evo_user_area(chip, core_);
  push_buffer_.emplace(chip, bar0, *config_.time, user_, push_words_, ev::NvEvoMemory::Vram);
  ES e = engine_->start_dma(core_, push_.vram, ev::NvEvoMemory::Vram, 0);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::CoreChannel, e);
  core_started_ = true;
  push_buffer_->restart(0);
  // 7.5 step 4: SET_CONTEXT_DMA_NOTIFIER = SYNCBUF.
  e = ev::nv_evo_core_init(chip, ev::NvEvoCoreInitParams{}, *push_buffer_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::CoreInit, e);
  // 7.5 step 5: GET_CAPABILITIES into the core notifier at the start of the sync buffer.
  caps_ = ev::NvEvoCaps{};
  e = ev::nv_evo_read_caps(chip, *push_buffer_, sync_words_.first(ev::nv_evo_core_notifier_words(chip)), *config_.time, caps_);
  if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Capabilities, e);
  return S::Ok;
}

NvFermiStatus NvFermiDisplayEngine::scanout() {
  const NvFermiDisplayEngineConfig& c = config_;
  const ev::NvEvoChip& chip = identity_.evo;
  driver::IRegisterSpace& bar0 = *c.bar0;
  // The scanout area: the largest power of two from kNvfScanoutBytes down to kNvfMinScanoutBytes that VRAM and BAR1 can give.
  Optional<NvFermiScanout> area;
  for (uint64_t bytes = kNvfScanoutBytes; bytes >= kNvfMinScanoutBytes && !area.has_value(); bytes /= 2) area = c.memory->map_scanout(bytes);
  if (!area.has_value()) [[unlikely]] return fail(NvFermiDisplayStep::Scanout, S::NoSpace);
  scanout_ = area.value();
  scanout_mapped_ = true;
  // The output engine over the board's links and its GPIO (PANEL_POWER), polling the interrupt from its waits (parts.irq).
  gpio_.emplace(bar0, chip);
  ev::INvEvoLinkProvider* links = c.links;
  if (links == nullptr) links = &links_.emplace(bar0, *c.time, chip, *c.bios);
  ev::INvEvoEdidSource* edid = c.edid;
  if (edid == nullptr) edid = &edid_.emplace(*c.allocator, bar0, *c.time, chip, *c.bios);
  output_list_.emplace(*c.bios);
  ev::NvEvoOutputEngineParts parts;
  parts.bar0 = &bar0;
  parts.time = c.time;
  parts.resources = identity_.resources;
  parts.bios = c.bios;
  parts.outputs = &outputs_.value();
  parts.stage = &stage_.value();
  parts.links = links;
  parts.gpio = &gpio_.value();
  parts.irq = &irq_.value();
  output_engine_.emplace(chip, parts);
  ev::NvEvoScanoutMemory memory;
  memory.cpu = scanout_.cpu;
  // 6.5: the framebuffer ctxdma covers all of VRAM, so the surface offset is the VRAM address.
  memory.image = ev::NvEvoSurfaceRef{ev::nv_evo_handle_framebuffer(0x00), scanout_.vram, ev::surface_target::kVram};
  device_.emplace(*c.time, chip, output_list_.value(), *edid, push_buffer_.value(), ArrayView<ev::NvEvoPushBuffer* const>(), sync_words_,
                  memory, boot_, c.name, &output_engine_.value());
  // A board without a monitor and nothing lit is not a failure: hot plug lights it later.
  lit_ = device_->initialize();
  return S::Ok;
}

NvFermiStatus NvFermiDisplayEngine::hotplug() {
  NvFermiDisplayBios& bios = *config_.bios;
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
    if (e != ES::Ok) [[unlikely]] return fail_evo(NvFermiDisplayStep::Hotplug, e);
    watched_ |= 1u << connector;
  }
  return S::Ok;
}

// --- Running -----------------------------------------------------------------------------------------------------------------------------

bool NvFermiDisplayEngine::interrupt() {
  if (!running_) [[unlikely]] return false;
  ++interrupts_;
  const bool ours = irq_->fast(ev::nv_evo_pmc_bits(identity_.evo).display);
  (void)irq_->pump();
  return ours;
}

uint32_t NvFermiDisplayEngine::gpio_edges(uint32_t rising, uint32_t falling) {
  if (!running_ || watched_ == 0 || (rising | falling) == 0) return 0;
  ev::NvEvoGpioEvents events;
  events.rising = rising;
  events.falling = falling;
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

void NvFermiDisplayEngine::on_display_events(const ev::NvEvoEvents& events) {
  // The stage work already ran in NvEvoSuperSink. Vblank (the software class's vblank semaphore of 10.9 waits on it; that class is not
  // offered yet) and lost-device reports are counted: the next register sequence of the device finds a lost GPU itself.
  if (events.device_lost) __atomic_fetch_add(&lost_events_, 1u, __ATOMIC_RELAXED);
  if (events.vblank_heads != 0) __atomic_fetch_add(&vblank_events_, 1u, __ATOMIC_RELAXED);
}

// --- Teardown ----------------------------------------------------------------------------------------------------------------------------

void NvFermiDisplayEngine::release(NvFermiInstanceBlock& block) {
  if (!block.view.empty()) config_.memory->release(block);
  block = NvFermiInstanceBlock{};
}

void NvFermiDisplayEngine::stop() {
  if (!running_) return;
  teardown();
  step_ = NvFermiDisplayStep::None;
}

void NvFermiDisplayEngine::teardown() {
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
  scanout_ = NvFermiScanout{};
  sync_words_ = {};
  push_words_ = {};
  if (config_.memory) {
    release(push_);
    release(sync_);
    release(instance_);
  }
}

}  // namespace hardware::nv_fermi
