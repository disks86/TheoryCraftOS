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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Instance.hpp"
#include <cpuid.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Interrupts.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

namespace dl = intel_display_legacy::reg;

constexpr uint64_t kPage = 4096;
constexpr uint32_t kPipeStride = 0x1000;          // PCH-split pipes (DisplayLegacy)
constexpr uint32_t kPlaneEnable = 1u << 31;       // DSPCNTR
constexpr uint32_t kPlaneTiled = 1u << 10;        // DSPCNTR: X tiling (gen 4 and later)
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

CpuFrequencySource g_cpu_frequency = &cpuid_max_mhz;   // atomic

const char* step_status(intel_mem::GtStep step) {
  switch (step) {
    case intel_mem::GtStep::Forcewake: return "start failed: forcewake";
    case intel_mem::GtStep::Memory: return "start failed: stolen memory";
    case intel_mem::GtStep::Ggtt: return "start failed: global GTT";
    case intel_mem::GtStep::AliasingPpgtt: return "start failed: aliasing PPGTT";
    case intel_mem::GtStep::Reset: return "start failed: GT reset";
    case intel_mem::GtStep::Engines: return "start failed: engines";
    case intel_mem::GtStep::Workarounds: return "start failed: workarounds, interrupts or RPS";
    case intel_mem::GtStep::GoldenContexts: return "start failed: default context";
    case intel_mem::GtStep::Rc6: return "start failed: RC6";
    default: return "start failed: GT bring-up";
  }
}

uint64_t page_round_up(uint64_t v) { return (v + kPage - 1) & ~(kPage - 1); }

}  // namespace

FirmwareScanout firmware_scanout(driver::IRegisterSpace& registers, uint64_t address_space) {
  FirmwareScanout out;
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint32_t at = pipe * kPipeStride;
    const uint32_t control = registers.read32(dl::kDspcntr.offset + at);
    if (control == kAllOnes || (control & kPlaneEnable) == 0) continue;
    const uint32_t stride = registers.read32(dl::kDspstride.offset + at) & 0x0003FFC0u;
    const uint32_t surface = registers.read32(dl::kDspsurf.offset + at) & 0xFFFFF000u;
    const uint32_t source = registers.read32(dl::kPipesrc.offset + at);
    const bool tiled = (control & kPlaneTiled) != 0;
    uint64_t rows = (source & 0xFFFu) + 1u;
    uint64_t start_bytes = 0;
    if (tiled) {
      const uint32_t tile_offset = registers.read32(dl::kDsptileoff.offset + at);
      rows += (tile_offset >> 16) & 0xFFFu;
      rows = (rows + 7u) & ~uint64_t{7};                 // whole X tiles
    } else {
      start_bytes = registers.read32(dl::kDspaddr.offset + at);   // DSPLINOFF on gen 4 and later
    }
    if (stride == 0) continue;
    const uint64_t bytes = page_round_up(start_bytes + rows * stride);
    if (bytes == 0 || surface >= address_space || bytes > address_space - surface) continue;
    out.found = true;
    out.ggtt = surface;
    out.bytes = bytes;
    out.tiled = tiled;
    return out;
  }
  return out;
}

uint32_t cpuid_max_mhz() {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (__get_cpuid(0, &eax, &ebx, &ecx, &edx) && eax >= 0x16) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(0x16, 0, a, b, c, d);
    if ((b & 0xFFFFu) != 0) return b & 0xFFFFu;   // maximum frequency in MHz
  }
  // The brand string ("... CPU @ 3.40GHz").
  if (!__get_cpuid(0x80000000u, &eax, &ebx, &ecx, &edx) || eax < 0x80000004u) return 0;
  char brand[49] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    unsigned r[4] = {};
    __get_cpuid(0x80000002u + i, &r[0], &r[1], &r[2], &r[3]);
    for (uint32_t k = 0; k < 16; ++k) brand[16 * i + k] = static_cast<char>(r[k / 4] >> (8 * (k % 4)));
  }
  for (uint32_t i = 2; i + 2 < 48; ++i) {
    const bool ghz = brand[i] == 'G' && brand[i + 1] == 'H' && brand[i + 2] == 'z';
    const bool mhz = brand[i] == 'M' && brand[i + 1] == 'H' && brand[i + 2] == 'z';
    if (!ghz && !mhz) continue;
    // Digits with at most one decimal point before the unit.
    uint32_t start = i;
    while (start > 0 && ((brand[start - 1] >= '0' && brand[start - 1] <= '9') || brand[start - 1] == '.')) --start;
    uint64_t whole = 0, fraction = 0, scale = 1;
    bool point = false, digits = false;
    for (uint32_t k = start; k < i; ++k) {
      if (brand[k] == '.') {
        if (point) return 0;
        point = true;
        continue;
      }
      digits = true;
      const uint32_t digit = static_cast<uint32_t>(brand[k] - '0');
      if (point) {
        if (scale < 1000) {
          fraction = fraction * 10 + digit;
          scale *= 10;
        }
      } else if (whole < 100000) {
        whole = whole * 10 + digit;
      }
    }
    if (!digits) return 0;
    const uint64_t mhz_value = ghz ? whole * 1000 + fraction * 1000 / scale : whole;
    return mhz_value <= 0xFFFFFFFFu ? static_cast<uint32_t>(mhz_value) : 0;
  }
  return 0;
}

void IntelGen6Instance::set_cpu_frequency_source(CpuFrequencySource source) {
  __atomic_store_n(&g_cpu_frequency, source ? source : &cpuid_max_mhz, __ATOMIC_RELEASE);
}

IntelGen6Instance::IntelGen6Instance(const driver::DriverBindContext& context) : context_(context) {}

uint64_t IntelGen6Instance::Probe::vram_bytes() const {
  if (!owner_.running_ || !owner_.gt_) return 0;
  const intel_mem::StolenLayout& stolen = owner_.gt_->stolen();
  return stolen.stolen_usable ? stolen.stolen_bytes : 0;
}

bool IntelGen6Instance::fail(const char* status) {
  status_ = status;
  stop();
  status_ = status;
  return false;
}

bool IntelGen6Instance::map_bars() {
  PciBar bar0, bar2;
  if (!pci_bar_size(config_, kPciBar0, &bar0) || bar0.base == 0 || bar0.bytes < kBar0Bytes) [[unlikely]] return false;
  if (!pci_bar_size(config_, kPciBar2, &bar2) || bar2.base == 0) [[unlikely]] return false;
  aperture_bytes_ = bar2.bytes;   // checked against the address space by decode_probe_sizes (18 item 1)
  registers_ = driver::driver_register_space(context_.services, bar0.base, kRegisterBytes, registers_storage_);
  gtt_ = driver::driver_register_space(context_.services, bar0.base + kGttEntriesOffset, kBar0Bytes - kGttEntriesOffset, gtt_storage_);
  return registers_ != nullptr && gtt_ != nullptr;
}

bool IntelGen6Instance::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  uint64_t address = 0;
  if (!msi_address(destination, &address)) return false;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value() || message.value().vector > 0xFF) return false;
  msi_.emplace(*context_.services.pci);
  if (!msi_.value().enable(config_.function(), address, static_cast<uint16_t>(message.value().vector))) {
    msi_.reset();
    return false;
  }
  // A message is an edge: one per message the device sends.
  if (!lines->attach(message.value().number, false, true, &on_interrupt, this, "intel-gen6")) {
    msi_.reset();
    return false;
  }
  line_ = message.value().number;
  line_attached_ = true;
  return true;
}

void IntelGen6Instance::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &on_interrupt, this);
  line_attached_ = false;
  msi_.reset();   // MSI off (the legacy pin stays disabled in the command register)
}

bool IntelGen6Instance::on_interrupt(void* context) {
  IntelGen6Instance* self = static_cast<IntelGen6Instance*>(context);
  IntelGen6Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE);
  if (!gt) return false;
  InterruptSnapshot snapshot;
  if (!gt->interrupts().fast_routine(&snapshot)) return false;
  if (snapshot.dead) return true;
  __atomic_fetch_or(&self->pending_gt_, snapshot.gt, __ATOMIC_ACQ_REL);
  __atomic_fetch_or(&self->pending_pm_, snapshot.pm, __ATOMIC_ACQ_REL);
  self->work_.signal();   // the display's flag was set by its handler (IntelGen6Display::display_interrupt)
  return true;
}

void IntelGen6Instance::on_work(void* context) {
  IntelGen6Instance* self = static_cast<IntelGen6Instance*>(context);
  const uint32_t gt_bits = __atomic_exchange_n(&self->pending_gt_, 0u, __ATOMIC_ACQ_REL);
  const uint32_t pm_bits = __atomic_exchange_n(&self->pending_pm_, 0u, __ATOMIC_ACQ_REL);
  IntelGen6Requests* requests = __atomic_load_n(&self->live_requests_, __ATOMIC_ACQUIRE);
  if (gt_bits && requests) requests->on_interrupt(split_gt_events(gt_bits));
  IntelGen6Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE);
  if (pm_bits && gt) (void)gt->rps().on_events(pm_bits);
  IntelGen6Display* display = __atomic_load_n(&self->live_display_, __ATOMIC_ACQUIRE);
  if (display && display->take_service_request()) (void)display->service();
}

void IntelGen6Instance::start_display() {
  display_error_ = Gen6DisplayError::None;
  if (!display_wanted_) return;
  const driver::DriverServices& services = context_.services;
  display_link_ = UniquePointer<IntelGen6DisplayGtLink>::make(*services.allocator, *gt_);
  Gen6DisplayConfig dc;
  dc.allocator = services.allocator;
  dc.registers = registers_;
  dc.time = services.time;
  dc.pci = services.pci;
  dc.device = config_.function();
  dc.device_id = identity_.device_id;
  dc.gt = display_link_.get();
  dc.mapper = services.registers;
  dc.vtd = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE) != nullptr;   // an IOMMU translates the display's reads
  display_max_width_ = dc.max_width;
  display_max_height_ = dc.max_height;
  if (!display_link_ || !(display_ = UniquePointer<IntelGen6Display>::make(*services.allocator, dc))) [[unlikely]] {
    display_error_ = Gen6DisplayError::OutOfMemory;
    return;
  }
  display_error_ = display_->start();
  if (display_error_ == Gen6DisplayError::None) {
    __atomic_store_n(&live_display_, display_.get(), __ATOMIC_RELEASE);
  }
}

// The video engine of Video section 1 on the started GT and request path; the codec device made once.
void IntelGen6Instance::start_video() {
  video_ready_ = false;
  const driver::DriverServices& services = context_.services;
  if (!gt_ || !requests_ || !gt_->engine_in_use(Engine::Video) || services.allocator == nullptr) return;
  if (!video_engine_) video_engine_ = UniquePointer<IntelGen6VideoEngine>::make(*services.allocator, *services.allocator);
  if (!video_engine_) [[unlikely]] return;
  if (!video_codec_) {
    video_codec_ = UniquePointer<IntelGen6VideoCodec>::make(*services.allocator, *services.allocator, *video_engine_, config_.function());
  }
  if (!video_codec_) [[unlikely]] return;
  video_engine_->attach(*gt_, *requests_);
  video_ready_ = true;
}

IVideoCodecDevice* IntelGen6Instance::video_codec() { return running_ && video_ready_ ? video_codec_.get() : nullptr; }

// Section 11: the render engine on the started GT and request path (its own render context, 10.5), then a new 3D device over it.
void IntelGen6Instance::start_graphics() {
  graphics_status_ = MemStatus::NotReady;
  render_attached_ = false;
  present_ = GdPresentSurface{};
  const driver::DriverServices& services = context_.services;
  if (!gt_ || !requests_ || !gt_->engine_in_use(Engine::Render) || services.allocator == nullptr) [[unlikely]] return;
  if (!render_engine_) {
    render_engine_ = UniquePointer<IntelGen6RenderEngine>::make(*services.allocator, *services.allocator, render_timeout_us_);
  }
  if (!render_engine_) [[unlikely]] {
    graphics_status_ = MemStatus::OutOfMemory;
    return;
  }
  MemStatus st = render_engine_->attach(*gt_, *requests_);
  if (st != MemStatus::Ok) [[unlikely]] {
    graphics_status_ = st;
    return;
  }
  render_attached_ = true;
  graphics_ = UniquePointer<IntelGen6GraphicsDevice>::make(*services.allocator, *services.allocator, *render_engine_, graphics_limits_);
  if (!graphics_) [[unlikely]] {
    graphics_status_ = MemStatus::OutOfMemory;
    return;
  }
  st = graphics_->initialize();
  if (st != MemStatus::Ok) [[unlikely]] {
    graphics_ = UniquePointer<IntelGen6GraphicsDevice>();
    graphics_status_ = st;
    return;
  }
  graphics_status_ = MemStatus::Ok;
}

// The device first (its buffers are unbound through the still attached engine), then the engine: no new batch reaches the request
// path, the ones under way are waited for (a hung one is recovered within its timeout), and the render context is destroyed.
void IntelGen6Instance::stop_graphics() {
  graphics_ = UniquePointer<IntelGen6GraphicsDevice>();
  if (render_attached_ && render_engine_ && context_.services.time) {
    (void)render_engine_->detach(*context_.services.time, render_timeout_us_ * 2u);
  }
  render_attached_ = false;
  graphics_status_ = MemStatus::NotReady;
  present_ = GdPresentSurface{};
}

// The visible part of the display's scan-out buffer (linear XRGB8888, section 12) as the target of present(); none without one.
void IntelGen6Instance::update_present_surface() {
  GdPresentSurface surface;
  IntelGen6Display* part = display_part();
  const IGraphicsProcessingUnit* screen = part ? part->device() : nullptr;
  if (screen && part->scanout_ggtt() != 0 && display_max_width_ != 0 && display_max_height_ != 0) {
    const uint64_t pitch = scanout_pitch(display_max_width_);
    const uint32_t width = screen->width() < display_max_width_ ? screen->width() : display_max_width_;
    const uint32_t height = screen->height() < display_max_height_ ? screen->height() : display_max_height_;
    // The buffer holds max_height rows of that pitch; the GGTT is below 4 GiB.
    if (pitch <= 0xFFFFFFFFu && pitch * height <= part->scanout_bytes() && part->scanout_ggtt() <= 0xFFFFFFFFu) {
      surface.address = static_cast<uint32_t>(part->scanout_ggtt());
      surface.pitch = static_cast<uint32_t>(pitch);
      surface.width = width;
      surface.height = height;
    }
  }
  if (surface.address == present_.address && surface.pitch == present_.pitch && surface.width == present_.width &&
      surface.height == present_.height)
    return;
  present_ = surface;
  if (surface.address == 0 || surface.width == 0 || surface.height == 0 || graphics_->set_present_surface(surface) != MemStatus::Ok) {
    graphics_->clear_present_surface();
  }
}

graphics::IGraphicsDevice* IntelGen6Instance::graphics_device() {
  IntelGen6GraphicsDevice* device = graphics_part();
  if (device) update_present_surface();
  return device;
}

IGraphicsProcessingUnit* IntelGen6Instance::display() {
  IntelGen6Display* part = running_ ? display_part() : nullptr;
  return part ? part->device() : nullptr;
}

void IntelGen6Instance::poll() {
  if (!line_attached_) (void)on_interrupt(this);
  (void)work_.pump();
}

void IntelGen6Instance::heartbeat_main(void* context) {
  IntelGen6Instance* self = static_cast<IntelGen6Instance*>(context);
  driver::ITimeSource& time = *self->context_.services.time;
  const uint64_t period = self->requests_config_.heartbeat_us;
  uint64_t waited = 0;
  while (!__atomic_load_n(&self->heartbeat_stop_, __ATOMIC_ACQUIRE)) {
    time.delay_us(kHeartbeatSliceUs);
    waited += kHeartbeatSliceUs;
    if (waited < period) continue;
    waited = 0;
    if (IntelGen6Requests* requests = __atomic_load_n(&self->live_requests_, __ATOMIC_ACQUIRE)) {
      HeartbeatReport report;
      (void)requests->heartbeat(&report);
    }
  }
}

void IntelGen6Instance::stop_heartbeat() {
  if (!heartbeat_) return;
  __atomic_store_n(&heartbeat_stop_, true, __ATOMIC_RELEASE);
  (void)kernel::join(heartbeat_, 0);
  heartbeat_ = nullptr;
}

bool IntelGen6Instance::start() {
  if (running_) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time || (!services.registers && !services.register_spaces))
      [[unlikely]]
    return fail("start failed: missing services");
  const PciAddress at = context_.pci_device.address;
  if (!expected_location(at.bus, at.device, at.function)) [[unlikely]] return fail("start failed: not at 00:02.0");
  config_ = IntelGen6PciConfig(*services.pci, at);
  // Section 1: the configuration space is the authority (the bind context's copy could be stale).
  const uint32_t ids = config_.read32(kPciVendorDevice);
  if (ids == kAllOnes) [[unlikely]] return fail("start failed: the function does not answer");
  const uint32_t class_revision = config_.read32(kPciRevisionClass);
  const Optional<Identity> identity = identify(static_cast<uint16_t>(ids), static_cast<uint16_t>(ids >> 16), static_cast<uint8_t>(class_revision >> 24),
                                               static_cast<uint8_t>(class_revision >> 16), static_cast<uint8_t>(class_revision));
  if (!identity.has_value()) [[unlikely]] return fail("start failed: not a Sandy Bridge graphics function");
  identity_ = identity.value();

  // 7.1 step 1: memory decoding and bus mastering; INTx off (MSI or polling).
  saved_command_ = config_.read16(kPciCommand);
  if (!map_bars()) [[unlikely]] return fail("start failed: BARs missing or not mappable");
  config_.write16(kPciCommand, static_cast<uint16_t>(saved_command_ | kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  command_changed_ = true;
  claim_device_dma(at);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  // 7.2 step 2 and 9.6: a lit firmware plane keeps its GGTT range and the firmware's swizzle setting.
  uint16_t gmch = config_.read16(kConfigGmchControl);
  const uint64_t address_space = ((gmch >> 8) & 3u) * (1ull << 20) / 4 * kPage;
  scanout_ = firmware_scanout(*registers_, address_space);
  GtOptions options = options_;
  if (scanout_.found) {
    options.preserve_start = scanout_.ggtt;
    options.preserve_bytes = scanout_.bytes;
    options.keep_firmware_swizzle = true;
  }
  if (options.cpu_max_mhz == 0) options.cpu_max_mhz = __atomic_load_n(&g_cpu_frequency, __ATOMIC_ACQUIRE)();
  if (options.cpu_max_mhz == 0) [[unlikely]] return fail("start failed: CPU frequency unknown (ring frequency table)");

  GtPlatform platform;
  platform.registers = registers_;
  platform.gtt = gtt_;
  platform.config = &config_;
  platform.time = services.time;
  platform.allocator = services.allocator;
  platform.aperture_bytes = aperture_bytes_;
  gt_ = IntelGen6Gt::create(identity_, platform, options);
  if (!gt_) [[unlikely]] return fail("start failed: out of memory");
  if (gt_->initialize() != MemStatus::Ok) [[unlikely]] return fail(step_status(gt_->failed_step()));
  __atomic_store_n(&live_gt_, gt_.get(), __ATOMIC_RELEASE);

  const bool attached = attach_interrupt();
  (void)work_.start("intel-gen6", &on_work, this);   // false: pumped from the wait loops
  RequestsConfig config = requests_config_;
  config.interrupts = attached;
  config.poll = this;
  requests_ = IntelGen6Requests::create(*gt_, *services.allocator, *services.time, config);
  if (!requests_) [[unlikely]] return fail("start failed: out of memory");
  __atomic_store_n(&live_requests_, requests_.get(), __ATOMIC_RELEASE);
  if (requests_->start() != MemStatus::Ok) [[unlikely]] return fail("start failed: golden context");
  __atomic_store_n(&heartbeat_stop_, false, __ATOMIC_RELEASE);
  // heartbeat_us 0: no heartbeat thread (the owner calls requests()->heartbeat()); a null thread: no hang detection between waits.
  heartbeat_ = config.heartbeat_us != 0 ? kernel::spawn(&heartbeat_main, this, "intel-gen6-heartbeat") : nullptr;
  start_display();
  start_video();
  start_graphics();
  running_ = true;
  const bool shown = !display_wanted_ || display_error_ == Gen6DisplayError::None;
  status_ = attached ? (shown ? "running" : "running (no display)") : (shown ? "running (polling)" : "running (polling, no display)");
  return true;
}

void IntelGen6Instance::stop() {
  running_ = false;
  stop_graphics();
  // The video sessions first: no new batch reaches the request path, the ones under way are waited for (a hung one is recovered by
  // the engine path within its timeout).
  if (video_ready_ && video_engine_ && context_.services.time) {
    (void)video_engine_->detach(*context_.services.time, IntelGen6VideoEngine::kDefaultTimeoutUs * 2u);
  }
  video_ready_ = false;
  __atomic_store_n(&live_display_, static_cast<IntelGen6Display*>(nullptr), __ATOMIC_RELEASE);
  if (display_) display_->stop();   // detached from the interrupt before the line goes
  stop_heartbeat();
  if (requests_) requests_->stop();
  detach_interrupt();
  work_.stop();
  __atomic_store_n(&live_requests_, static_cast<IntelGen6Requests*>(nullptr), __ATOMIC_RELEASE);
  requests_ = UniquePointer<IntelGen6Requests>();
  __atomic_store_n(&live_gt_, static_cast<IntelGen6Gt*>(nullptr), __ATOMIC_RELEASE);
  if (gt_) (void)gt_->stop();
  display_ = UniquePointer<IntelGen6Display>();   // its scan-out buffer is unbound before the GT goes
  display_link_ = UniquePointer<IntelGen6DisplayGtLink>();
  gt_ = UniquePointer<IntelGen6Gt>();
  if (command_changed_ && config_.valid()) config_.write16(kPciCommand, saved_command_);
  command_changed_ = false;
  if (dma_claimed_) release_device_dma(config_.function());
  dma_claimed_ = false;
  registers_ = gtt_ = nullptr;
  status_ = "stopped";
}

bool IntelGen6Instance::suspend() {
  if (!running_ || !requests_) [[unlikely]] return false;
  // DisplayLegacy 15.7 before the GT's 15.7 (the display's interrupts go first).
  if (IntelGen6Display* part = display_part(); part && part->suspend() != Gen6DisplayError::None) [[unlikely]] return false;
  if (requests_->suspend() != MemStatus::Ok) [[unlikely]] return false;
  detach_interrupt();   // the MSI capability does not survive a power cut; attached again on resume
  return true;
}

bool IntelGen6Instance::resume() {
  if (!running_ || !requests_) [[unlikely]] return false;
  // The configuration space may have been reset by the power cut: decoding and bus mastering again.
  const uint16_t command = config_.read16(kPciCommand);
  config_.write16(kPciCommand, static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  if (requests_->resume() != MemStatus::Ok) [[unlikely]] {
    status_ = "resume failed";
    return false;
  }
  // The display after the GT (whose 14.3 reset cleared the display bank as well).
  if (IntelGen6Display* part = display_part(); part && part->resume() != Gen6DisplayError::None) [[unlikely]] {
    status_ = "resume failed: display";
    return false;
  }
  (void)attach_interrupt();   // polling otherwise: the waits keep working
  return true;
}

MemStatus IntelGen6Instance::i915(intel_mem::I915DeviceFacts* out, uint64_t system_memory_bytes, uint64_t system_memory_free) {
  if (!running_ || !gt_) [[unlikely]] return MemStatus::NotReady;
  I915Inputs in;
  in.engine_mask = gt_->engine_mask();
  in.default_context = gt_->default_context_ready();
  in.aliasing_ppgtt = options_.per_process_gtt;
  in.fences_pinned = 0;   // scan-out uses the plane's own tiling bit, not a fence (section 12)
  in.system_memory_bytes = system_memory_bytes;
  in.system_memory_free = system_memory_free;
  const intel_mem::StolenLayout& stolen = gt_->stolen();
  in.stolen_bytes = stolen.stolen_usable ? stolen.stolen_bytes : 0;
  return i915_facts(identity_, in, out);
}

}  // namespace hardware::intel_gen6
