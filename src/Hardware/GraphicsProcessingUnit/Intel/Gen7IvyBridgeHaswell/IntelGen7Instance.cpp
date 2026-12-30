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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"
#if defined(__x86_64__)
#include <cpuid.h>
#endif
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPciIds = 0x00, kPciClassRevision = 0x08, kPciSubsystem = 0x2c;
constexpr uint64_t kMsiBase = 0xFEE00000ull;
constexpr uint64_t kMaxApicId = 0xFF;   // the MSI address carries an 8-bit destination

CpuFrequencySource g_cpu_frequency = &cpuid_max_mhz;

// Appends `text` to `out` (always terminated; cut when full).
void append(char (&out)[96], uint32_t* used, const char* text) {
  if (!text) return;
  for (uint32_t i = 0; text[i] != '\0' && *used + 1 < sizeof(out); ++i) out[(*used)++] = text[i];
  out[*used] = '\0';
}

}  // namespace

// ---------------------------------------------------------------- CPU facts

uint32_t brand_string_mhz(ArrayView<const char> brand) {
  // The number just before "GHz" or "MHz" (digits with at most one decimal point).
  const uint32_t n = static_cast<uint32_t>(brand.size());
  for (uint32_t i = 0; i + 3 <= n; ++i) {
    const bool ghz = brand[i] == 'G' && brand[i + 1] == 'H' && brand[i + 2] == 'z';
    const bool mhz = brand[i] == 'M' && brand[i + 1] == 'H' && brand[i + 2] == 'z';
    if (!ghz && !mhz) continue;
    uint32_t start = i;
    while (start > 0 && (uint32_t(brand[start - 1] - '0') < 10 || brand[start - 1] == '.')) --start;
    if (start == i) continue;
    uint64_t whole = 0, fraction = 0, scale = 1;
    bool point = false;
    for (uint32_t k = start; k < i; ++k) {
      const char c = brand[k];
      if (c == '.') {
        if (point) return 0;
        point = true;
        continue;
      }
      if (point) {
        if (scale < 1000) {
          fraction = fraction * 10 + uint32_t(c - '0');
          scale *= 10;
        }
      } else {
        whole = whole * 10 + uint32_t(c - '0');
        if (whole > 100'000) return 0;
      }
    }
    const uint64_t mhz_value = ghz ? whole * 1000 + fraction * 1000 / scale : whole;
    return mhz_value <= UINT32_MAX ? static_cast<uint32_t>(mhz_value) : 0;
  }
  return 0;
}

uint32_t cpuid_max_mhz() {
#if defined(__x86_64__)
  unsigned int a = 0, b = 0, c = 0, d = 0;
  if (__get_cpuid(0, &a, &b, &c, &d) && a >= 0x16) {
    __cpuid(0x16, a, b, c, d);
    if ((b & 0xFFFFu) != 0) return b & 0xFFFFu;   // EBX: the maximum frequency in MHz
    if ((a & 0xFFFFu) != 0) return a & 0xFFFFu;   // EAX: the base frequency
  }
  if (__get_cpuid(0x80000000u, &a, &b, &c, &d) && a >= 0x80000004u) {
    char brand[48] = {};
    uint32_t at = 0;
    for (unsigned int leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
      __cpuid(leaf, a, b, c, d);
      const unsigned int regs[4] = {a, b, c, d};
      for (unsigned int r : regs)
        for (uint32_t byte = 0; byte < 4; ++byte) brand[at++] = static_cast<char>((r >> (8 * byte)) & 0xFFu);
    }
    return brand_string_mhz(ArrayView<const char>(brand, sizeof(brand)));
  }
#endif
  return 0;
}

bool cpuid_hypervisor() {
#if defined(__x86_64__)
  unsigned int a = 0, b = 0, c = 0, d = 0;
  if (__get_cpuid(1, &a, &b, &c, &d)) return (c & (1u << 31)) != 0;
#endif
  return false;
}

void IntelGen7Instance::set_cpu_frequency_source(CpuFrequencySource source) {
  __atomic_store_n(&g_cpu_frequency, source ? source : &cpuid_max_mhz, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- instance

IntelGen7Instance::IntelGen7Instance(const driver::DriverBindContext& context) : context_(context) {}

const char* IntelGen7Instance::name() const {
  if (variant_.chip == Chip::Count) return "Intel Gen7 graphics";
  if (variant_.byt()) return "Intel Bay Trail graphics";
  return variant_.hsw() ? "Intel Haswell graphics" : "Intel Ivy Bridge graphics";
}

uint64_t IntelGen7Instance::Probe::vram_bytes() const {
  if (!owner_.running() || !owner_.device_) return 0;
  const intel_mem::StolenLayout* stolen = owner_.device_->stolen();
  return stolen && stolen->stolen_usable ? stolen->allocatable_bytes() : 0;
}

bool IntelGen7Instance::fail(const char* status) {
  stop();
  status_ = status;
  return false;
}

// "start failed: <step>: <inner GT step>: <status>"
void IntelGen7Instance::fail_device(const char* prefix) {
  uint32_t used = 0;
  status_text_[0] = '\0';
  append(status_text_, &used, prefix);
  if (device_) {
    append(status_text_, &used, gen7_device_step_name(device_->failed_step()));
    if (device_->failed_step() == Gen7DeviceStep::Gt) {
      append(status_text_, &used, ": ");
      append(status_text_, &used, intel_mem::gt_step_name(device_->gt_step()));
    }
    append(status_text_, &used, ": ");
    append(status_text_, &used, intel_mem::mem_status_name(device_->failed_status()));
  }
}

// Section 4: BAR 0 is the 4 MiB register and GGTT BAR, BAR 2 the aperture; both sized with decoding off (size_bar restores them).
bool IntelGen7Instance::map_bars() {
  BarInfo bar0, bar2;
  if (size_bar(config_.value(), kBar0, &bar0) != MemStatus::Ok || !bar0.memory || bar0.bytes != kRegisterBarBytes || bar0.base == 0)
      [[unlikely]]
    return false;
  if (size_bar(config_.value(), kBar2, &bar2) != MemStatus::Ok || !bar2.memory || bar2.bytes < kApertureMinBytes ||
      bar2.bytes > kApertureMaxBytes) [[unlikely]]
    return false;
  aperture_bytes_ = bar2.bytes;
  registers_ = driver::driver_register_space(context_.services, bar0.base, kGttWindowOffset, registers_storage_);
  gtt_ = driver::driver_register_space(context_.services, bar0.base + kGttWindowOffset, kGttWindowBytes, gtt_storage_);
  return registers_ != nullptr && gtt_ != nullptr;
}

bool IntelGen7Instance::enable_function() {
  const uint16_t command = static_cast<uint16_t>(config_.value().read16(kPciCommand));
  if (!command_changed_) saved_command_ = command;
  const uint16_t wanted = static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandMaster | kCommandIntxDisable);
  config_.value().write16(kPciCommand, wanted);
  command_changed_ = true;
  const uint16_t now = static_cast<uint16_t>(config_.value().read16(kPciCommand));
  return (now & (kPciCommandMemory | kPciCommandMaster)) == (kPciCommandMemory | kPciCommandMaster);
}

bool IntelGen7Instance::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  if (destination > kMaxApicId) [[unlikely]] return false;
  // Message lines cannot be given back, so the first one is kept for every later attach (resume, a restart of this instance).
  if (!message_.has_value()) message_ = lines->allocate_message_line();
  const Optional<driver::IInterruptLines::MessageLine>& message = message_;
  if (!message.has_value() || message.value().vector > 0xFF) return false;
  msi_.emplace(*context_.services.pci);
  if (!msi_.value().enable(context_.pci_device.address, kMsiBase | (destination << 12), static_cast<uint16_t>(message.value().vector))) {
    msi_.reset();
    return false;
  }
  // A message is an edge, and the vector is the device's own (section 14: the master enable is set again at the end of the handler,
  // so a new event sends a new message).
  if (!lines->attach(message.value().number, false, true, &on_interrupt, this, "intel-gen7")) {
    msi_.reset();
    return false;
  }
  line_ = message.value().number;
  line_attached_ = true;
  return true;
}

void IntelGen7Instance::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &on_interrupt, this);
  line_attached_ = false;
  msi_.reset();   // MSI off (INTx stays disabled in the command register)
}

bool IntelGen7Instance::on_interrupt(void* context) {
  IntelGen7Instance* self = static_cast<IntelGen7Instance*>(context);
  IntelGen7Device* device = __atomic_load_n(&self->live_, __ATOMIC_ACQUIRE);
  if (!device) return false;
  if (device->interrupt()) self->work_.signal();
  return true;   // (the message vector is ours alone)
}

void IntelGen7Instance::on_work(void* context) {
  IntelGen7Instance* self = static_cast<IntelGen7Instance*>(context);
  if (IntelGen7Device* device = __atomic_load_n(&self->live_, __ATOMIC_ACQUIRE)) device->service();   // (the display's handler too)
  self->service_display();
}

// The display's thread half after its handler saw an event (hotplug re-detection, DisplayPort short pulses).
void IntelGen7Instance::service_display() {
  IntelGen7Display* display = __atomic_load_n(&live_display_, __ATOMIC_ACQUIRE);
  if (display && display->take_service_request()) (void)display->service();
}

void IntelGen7Instance::tick_once() {
  IntelGen7Device* device = __atomic_load_n(&live_, __ATOMIC_ACQUIRE);
  if (!device) return;
  if (!line_attached_ && device->interrupt()) {   // polling: the interrupt registers read here
    device->service();
    service_display();
  }
  (void)work_.pump();   // a deferred pass without its thread
  device->tick();
  // A full GT reset (section 15) leaves the display running; DisplayLegacy 14.1 checks it afterwards.
  if (const IntelGen7Hang* hang = device->hang()) {
    const uint32_t full = hang->counters().full_resets;
    if (full != seen_full_resets_) {
      seen_full_resets_ = full;
      if (IntelGen7Display* display = __atomic_load_n(&live_display_, __ATOMIC_ACQUIRE)) (void)display->after_gt_reset();
    }
  }
  __atomic_add_fetch(&ticks_, uint64_t{1}, __ATOMIC_ACQ_REL);
}

void IntelGen7Instance::start_display() {
  display_error_ = Gen7DisplayError::None;
  if (!display_wanted_) return;
  const driver::DriverServices& services = context_.services;
  Gen7DisplayConfig dc = display_options_;
  dc.allocator = services.allocator;
  dc.registers = &device_->bar();   // section 16: the display's accesses are serialized with the GT's
  dc.time = services.time;
  dc.pci = services.pci;
  dc.device = context_.pci_device.address;
  dc.variant = device_->variant();
  dc.mapper = services.registers;
  dc.vtd = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE) != nullptr;   // an IOMMU translates the display's reads
  display_link_ = UniquePointer<IntelGen7DisplayGtLink>::make(*services.allocator, *device_);
  if (!display_link_) [[unlikely]] {
    display_error_ = Gen7DisplayError::OutOfMemory;
    return;
  }
  dc.gt = display_link_.get();
  display_ = UniquePointer<IntelGen7Display>::make(*services.allocator, dc);
  if (!display_) [[unlikely]] {
    display_error_ = Gen7DisplayError::OutOfMemory;
    return;
  }
  display_error_ = display_->start();
  if (display_error_ == Gen7DisplayError::None) __atomic_store_n(&live_display_, display_.get(), __ATOMIC_RELEASE);
}

// Before the GT goes: detached from the interrupt tree, the scan-out buffer given back while the GT can still unbind it.
void IntelGen7Instance::stop_display() {
  __atomic_store_n(&live_display_, static_cast<IntelGen7Display*>(nullptr), __ATOMIC_RELEASE);
  if (display_) display_->stop();
  display_ = UniquePointer<IntelGen7Display>();
  display_link_ = UniquePointer<IntelGen7DisplayGtLink>();
}

IGraphicsProcessingUnit* IntelGen7Instance::display() {
  IntelGen7Display* part = display_part();
  return part ? part->device() : nullptr;
}

graphics::IGraphicsDevice* IntelGen7Instance::graphics_device() { return running() && graphics_ && graphics_->ready() ? graphics_.get() : nullptr; }

IGraphicsProcessingUnit* IntelGen7Instance::display_of(void* context) { return static_cast<IntelGen7Instance*>(context)->display(); }

// The 3D device after the GT (and the display it presents to). A failure leaves the GT and the display running.
void IntelGen7Instance::start_graphics() {
  graphics_error_ = Gen7GdFailure::None;
  if (!graphics_wanted_ || !device_) return;
  graphics_ = UniquePointer<IntelGen7GraphicsDevice>::make(*context_.services.allocator, *context_.services.allocator, *device_);
  if (!graphics_) [[unlikely]] {
    graphics_error_ = Gen7GdFailure::OutOfMemory;
    return;
  }
  if (!graphics_->initialize()) [[unlikely]] {
    graphics_error_ = graphics_->failure();
    graphics_ = UniquePointer<IntelGen7GraphicsDevice>();
    return;
  }
  graphics_->set_display_source(&display_of, this);
}

void IntelGen7Instance::stop_graphics() {
  if (graphics_) graphics_->shutdown();
  graphics_ = UniquePointer<IntelGen7GraphicsDevice>();
}

IVideoCodecDevice* IntelGen7Instance::video_codec() { return running() && video_ && video_->ready() ? video_.get() : nullptr; }

// The video device after the GT. A failure leaves everything else running.
void IntelGen7Instance::start_video() {
  video_error_ = Gen7VideoFailure::None;
  if (!video_wanted_ || !device_) return;
  video_ = UniquePointer<IntelGen7VideoDevice>::make(*context_.services.allocator, *context_.services.allocator, *device_, gt_options_.bit6_swizzle);
  if (!video_) [[unlikely]] {
    video_error_ = Gen7VideoFailure::OutOfMemory;
    return;
  }
  if (!video_->initialize()) [[unlikely]] {
    video_error_ = video_->failure();
    video_ = UniquePointer<IntelGen7VideoDevice>();
  }
}

void IntelGen7Instance::stop_video() {
  if (video_) video_->shutdown();
  video_ = UniquePointer<IntelGen7VideoDevice>();
}

void IntelGen7Instance::ticker_main(void* context) {
  IntelGen7Instance* self = static_cast<IntelGen7Instance*>(context);
  driver::ITimeSource& time = *self->context_.services.time;
  uint64_t waited = 0;
  while (!__atomic_load_n(&self->ticker_stop_, __ATOMIC_ACQUIRE)) {
    time.delay_us(kSliceUs);
    waited += kSliceUs;
    if (waited < kTickUs) continue;
    waited = 0;
    self->tick_once();
  }
}

void IntelGen7Instance::stop_ticker() {
  if (!ticker_) return;
  __atomic_store_n(&ticker_stop_, true, __ATOMIC_RELEASE);
  (void)kernel::join(ticker_, 0);
  ticker_ = nullptr;
}

bool IntelGen7Instance::start() {
  if (running()) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time || (!services.registers && !services.register_spaces))
      [[unlikely]]
    return fail("start failed: missing services");
  const PciAddress at = context_.pci_device.address;
  config_.emplace(*services.pci, at);
  IntelGen7PciConfig& config = config_.value();
  const uint32_t ids = config.read32(kPciIds);
  if (ids == kAllOnes) [[unlikely]] return fail("start failed: the function does not answer");
  const uint32_t class_revision = config.read32(kPciClassRevision);
  const uint32_t subsystem = config.read32(kPciSubsystem);
  PciIdentity identity;
  identity.vendor = static_cast<uint16_t>(ids);
  identity.device = static_cast<uint16_t>(ids >> 16);
  identity.subsystem_vendor = static_cast<uint16_t>(subsystem);
  identity.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  identity.revision = static_cast<uint8_t>(class_revision);
  identity.class_code = static_cast<uint8_t>(class_revision >> 24);
  identity.subclass = static_cast<uint8_t>(class_revision >> 16);
  identity.bus = at.bus;
  identity.slot = at.device;
  identity.function = at.function;
  Gen7Variant variant;
  const IdentifyResult identified = identify(identity, &variant);
  if (identified != IdentifyResult::Ok) [[unlikely]] return fail("start failed: not a Gen7 graphics function");
  variant_ = variant;

  // Section 7 step 1.
  if (!map_bars()) [[unlikely]] return fail("start failed: BARs missing or not mappable");
  if (!enable_function()) [[unlikely]] return fail("start failed: the command register does not take");
  claim_device_dma(at);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  Gen7DevicePlatform platform;
  platform.registers = registers_;
  platform.gtt = gtt_;
  platform.config = &config;
  platform.time = services.time;
  platform.allocator = services.allocator;
  platform.virtualized = cpuid_hypervisor();
  platform.cpu_max_mhz = __atomic_load_n(&g_cpu_frequency, __ATOMIC_ACQUIRE)();
  platform.gt_options = gt_options_;
  device_ = UniquePointer<IntelGen7Device>::make(*services.allocator, variant_, platform);
  if (!device_) [[unlikely]] return fail("start failed: out of memory");
  if (device_->initialize() != MemStatus::Ok) [[unlikely]] {
    fail_device("start failed: ");
    stop();
    status_ = status_text_;
    return false;
  }
  __atomic_store_n(&live_, device_.get(), __ATOMIC_RELEASE);

  const bool attached = attach_interrupt();
  (void)work_.start("intel-gen7", &on_work, this);   // false: tick_once() pumps it
  seen_full_resets_ = 0;
  start_display();
  start_graphics();
  start_video();
  __atomic_store_n(&ticker_stop_, false, __ATOMIC_RELEASE);
  ticker_ = ticker_wanted_ ? kernel::spawn(&ticker_main, this, "intel-gen7-tick") : nullptr;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  const bool shown = !display_wanted_ || display_error_ == Gen7DisplayError::None;
  status_ = attached ? (shown ? "running" : "running (no display)") : (shown ? "running (polling)" : "running (polling, no display)");
  return true;
}

void IntelGen7Instance::stop() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  stop_ticker();
  stop_video();      // while the GT still runs
  stop_graphics();
  stop_display();   // while the deferred work and the line still run the GT's half
  detach_interrupt();
  work_.stop();
  __atomic_store_n(&live_, static_cast<IntelGen7Device*>(nullptr), __ATOMIC_RELEASE);
  if (device_) device_->shutdown();
  device_ = UniquePointer<IntelGen7Device>();
  if (command_changed_ && config_.has_value()) config_.value().write16(kPciCommand, saved_command_);
  command_changed_ = false;
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  registers_ = gtt_ = nullptr;
  status_ = "stopped";
}

bool IntelGen7Instance::suspend() {
  if (!running() || !device_) [[unlikely]] return false;
  stop_ticker();
  if (graphics_) graphics_->suspend();   // a submit in progress finishes first; later ones are refused until resume
  if (video_) video_->suspend();         // the same for a picture in progress
  // DisplayLegacy 15.7 before the GT's (the display's interrupts go first; the GT then owns the tree).
  if (IntelGen7Display* part = display_part()) {
    const Gen7DisplayError e = part->suspend();
    if (e != Gen7DisplayError::None) [[unlikely]] {
      uint32_t used = 0;
      append(status_text_, &used, "suspend failed: display: ");
      append(status_text_, &used, gen7_display_error_name(e));
      status_ = status_text_;
      if (graphics_) graphics_->resume();
      if (video_) video_->resume();
      __atomic_store_n(&ticker_stop_, false, __ATOMIC_RELEASE);
      ticker_ = ticker_wanted_ ? kernel::spawn(&ticker_main, this, "intel-gen7-tick") : nullptr;
      return false;
    }
  }
  const MemStatus st = device_->suspend();
  if (st != MemStatus::Ok) [[unlikely]] {
    uint32_t used = 0;
    append(status_text_, &used, "suspend failed: ");
    append(status_text_, &used, intel_mem::mem_status_name(st));
    status_ = status_text_;
    if (IntelGen7Display* part = display_part()) (void)part->resume();   // the GT stays up: the display comes back as it was
    if (graphics_) graphics_->resume();
    if (video_) video_->resume();
    __atomic_store_n(&ticker_stop_, false, __ATOMIC_RELEASE);
    ticker_ = ticker_wanted_ ? kernel::spawn(&ticker_main, this, "intel-gen7-tick") : nullptr;
    return false;
  }
  detach_interrupt();
  status_ = "suspended";
  return true;
}

bool IntelGen7Instance::resume() {
  if (!running() || !device_) [[unlikely]] return false;
  // The configuration space may have been reset by the power cut: decoding and bus mastering again.
  if (!enable_function()) [[unlikely]] {
    status_ = "resume failed: the function does not answer";
    return false;
  }
  const MemStatus st = device_->resume();
  if (st != MemStatus::Ok) [[unlikely]] {
    // The device is lost; nothing more runs on this instance until it is stopped and started again.
    __atomic_store_n(&live_, static_cast<IntelGen7Device*>(nullptr), __ATOMIC_RELEASE);
    uint32_t used = 0;
    append(status_text_, &used, "resume failed: ");
    append(status_text_, &used, intel_mem::mem_status_name(st));
    status_ = status_text_;
    return false;
  }
  const bool attached = attach_interrupt();
  // The display after the GT (whose section 14 reset cleared the display sets as well).
  bool shown = true;
  if (IntelGen7Display* part = display_part()) shown = part->resume() == Gen7DisplayError::None;
  if (graphics_) graphics_->resume();
  if (video_) video_->resume();
  __atomic_store_n(&ticker_stop_, false, __ATOMIC_RELEASE);
  ticker_ = ticker_wanted_ ? kernel::spawn(&ticker_main, this, "intel-gen7-tick") : nullptr;
  status_ = attached ? (shown ? "running" : "running (display resume failed)")
                     : (shown ? "running (polling)" : "running (polling, display resume failed)");
  return true;
}

}  // namespace hardware::intel_gen7
