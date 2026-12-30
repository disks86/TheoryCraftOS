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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Memory.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kRegisterBytes = kGgttWindowOffset;   // the low half of BAR 0 (4.2)
constexpr PciAddress kGraphicsFunction{0, 2, 0};

const char* step_status(intel_mem::GtStep step) {
  switch (step) {
    case intel_mem::GtStep::Forcewake: return "start failed: forcewake";
    case intel_mem::GtStep::Memory: return "start failed: stolen memory";
    case intel_mem::GtStep::Ggtt: return "start failed: global GTT";
    case intel_mem::GtStep::Reset: return "start failed: GT reset";
    case intel_mem::GtStep::Engines: return "start failed: engines";
    case intel_mem::GtStep::Workarounds: return "start failed: engine error at enable";
    case intel_mem::GtStep::GoldenContexts: return "start failed: default context";
    default: return "start failed: GT bring-up";
  }
}

const char* failure_status(const IntelGen8Gt& gt) {
  switch (gt.failure()) {
    case Gen8GtFailure::OutOfMemory: return "start failed: out of memory";
    case Gen8GtFailure::FrequencyLimits: return "start failed: frequency limits";
    case Gen8GtFailure::Rc6: return "start failed: RC6";
    case Gen8GtFailure::Rps: return "start failed: RPS";
    case Gen8GtFailure::BringUp: return step_status(gt.mem_step());
    default: return "start failed: GT bring-up";
  }
}

}  // namespace

IntelGen8Instance::IntelGen8Instance(const driver::DriverBindContext& context) : context_(context) {}

const char* IntelGen8Instance::name() const {
  return device_ != nullptr && device_->name != nullptr ? device_->name : "Intel Gen8 graphics";
}

uint64_t IntelGen8Instance::Probe::vram_bytes() const {
  if (!owner_.running() || !owner_.gt_) return 0;
  const intel_mem::StolenLayout& stolen = owner_.gt_->stolen();
  return stolen.stolen_usable ? stolen.stolen_bytes : 0;
}

bool IntelGen8Instance::fail(const char* status) {
  stop();
  status_ = status;
  return false;
}

// 4.2: BAR 0 is 16 MiB (registers below 8 MiB, GGTT entries above); BAR 2 is the aperture.
bool IntelGen8Instance::map_bars() {
  Gen8Bar bar0, bar2;
  if (!gen8_probe_bar(config_, kBarRegisters, &bar0) || bar0.base == 0 || bar0.bytes < kBar0Bytes) [[unlikely]] return false;
  if (!gen8_probe_bar(config_, kBarAperture, &bar2) || bar2.base == 0 || bar2.bytes == 0) [[unlikely]] return false;
  aperture_bytes_ = bar2.bytes;
  registers_ = driver::driver_register_space(context_.services, bar0.base, kRegisterBytes, registers_storage_);
  gtt_ = driver::driver_register_space(context_.services, bar0.base + kGgttWindowOffset, kBar0Bytes - kGgttWindowOffset, gtt_storage_);
  return registers_ != nullptr && gtt_ != nullptr;
}

bool IntelGen8Instance::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value()) return false;
  msi_.emplace(*context_.services.pci, context_.pci_device.address);
  if (!msi_.value().enable(message.value().vector, destination)) {
    msi_.reset();
    return false;
  }
  // A message is an edge (14.4: the master register is re-enabled at the end of the routine so that a new event sends a new message).
  if (!lines->attach(message.value().number, false, true, &on_interrupt, this, "intel-gen8")) {
    msi_.value().disable();
    msi_.reset();
    return false;
  }
  line_ = message.value().number;
  line_attached_ = true;
  return true;
}

void IntelGen8Instance::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &on_interrupt, this);
  line_attached_ = false;
  if (msi_.has_value()) msi_.value().disable();
  msi_.reset();
}

// The fast routine: registers and atomics only. With a display the display's handler owns the master register and calls the GT's half
// (14.4); without one, IntelGen8Interrupts::handle. The rest goes to the deferred work.
bool IntelGen8Instance::on_interrupt(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  IntelGen8Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE);
  if (!gt) return false;
  IIntelGen8DisplayPart* display = __atomic_load_n(&self->live_display_, __ATOMIC_ACQUIRE);
  const bool ours = display != nullptr ? display->handle_interrupt() : gt->fast_interrupt();
  if (!ours) return false;
  self->work_.signal();
  return true;
}

void IntelGen8Instance::on_work(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  if (IntelGen8Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE)) (void)gt->service(!self->line_attached_);
  IIntelGen8DisplayPart* display = __atomic_load_n(&self->live_display_, __ATOMIC_ACQUIRE);
  if (display && display->take_service_request()) (void)display->service();
}

IGraphicsProcessingUnit* IntelGen8Instance::display() {
  IIntelGen8DisplayPart* part = running() ? display_part() : nullptr;
  return part ? part->device() : nullptr;
}

// After the GT and the interrupt line: the display takes the master register over from here (its install sets the enable).
void IntelGen8Instance::start_display() {
  if (!display_) return;
  if (!display_->start(*gt_)) [[unlikely]] {
    display_error_ = display_->error();
    display_ = UniquePointer<IIntelGen8DisplayPart>();
    (void)gt_->set_standalone_interrupts(true);   // the part gave the master register back; made sure of here (a no-op then)
    return;
  }
  display_error_ = "";
  __atomic_store_n(&live_display_, display_.get(), __ATOMIC_RELEASE);
}

// The display is given up (a failed suspend or resume): the fast routine stops calling it first, then it is shut down (the master
// register back to the GT, standalone) and freed (its scan-out unbound) while the GT still runs.
void IntelGen8Instance::drop_display(const char* why) {
  __atomic_store_n(&live_display_, static_cast<IIntelGen8DisplayPart*>(nullptr), __ATOMIC_RELEASE);
  if (!display_) return;
  display_error_ = why;
  display_->stop();
  display_ = UniquePointer<IIntelGen8DisplayPart>();
  if (gt_ && gt_->running()) (void)gt_->set_standalone_interrupts(true);   // in case the display could not hand it back
}

void IntelGen8Instance::heartbeat_main(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  driver::ITimeSource& time = *self->context_.services.time;
  uint64_t waited = 0;
  while (!__atomic_load_n(&self->heartbeat_stop_, __ATOMIC_ACQUIRE)) {
    time.delay_us(kHeartbeatSliceUs);
    waited += kHeartbeatSliceUs;
    if (waited < self->heartbeat_period_us_) continue;
    waited = 0;
    if (IntelGen8Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE)) {
      Gen8EngineMask hung = 0;
      (void)gt->heartbeat(&hung);   // NotReady while suspended
      __atomic_add_fetch(&self->heartbeats_, uint64_t{1}, __ATOMIC_ACQ_REL);
    }
  }
}

void IntelGen8Instance::stop_heartbeat() {
  if (!heartbeat_) return;
  __atomic_store_n(&heartbeat_stop_, true, __ATOMIC_RELEASE);
  (void)kernel::join(heartbeat_, 0);
  heartbeat_ = nullptr;
}

bool IntelGen8Instance::start() {
  if (running()) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time || (!services.registers && !services.register_spaces))
      [[unlikely]]
    return fail("start failed: missing services");
  const PciAddress at = context_.pci_device.address;
  // 4.1: the integrated GPU is function 0 of device 2 on bus 0 (GMCH control and BDSM are read there).
  if (at.bus != kGraphicsFunction.bus || at.device != kGraphicsFunction.device || at.function != kGraphicsFunction.function) [[unlikely]]
    return fail("start failed: not at 00:02.0");
  config_ = IntelGen8PciConfig(*services.pci, at);
  const uint32_t ids = config_.read32(kPciVendorDevice);
  if (ids == kAllOnes) [[unlikely]] return fail("start failed: the function does not answer");
  const uint32_t class_revision = config_.read32(kPciRevisionClass);
  device_ = (ids & 0xFFFFu) == kIntelVendor ? gen8_find_device(static_cast<uint16_t>(ids >> 16)) : nullptr;
  if (device_ == nullptr || (class_revision >> 24) != kDisplayClass) [[unlikely]] return fail("start failed: not a Gen8 graphics function");
  revision_ = static_cast<uint8_t>(class_revision);

  // 7 step 1: memory decoding and bus mastering, INTx off (MSI or polling); the BARs are sized with decoding still off.
  if (!map_bars()) [[unlikely]] return fail("start failed: BARs missing or not mappable");
  if (!gen8_enable_function(config_, &saved_command_)) [[unlikely]] return fail("start failed: the command register does not take");
  command_changed_ = true;
  claim_device_dma(at);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;
  vga_decoding_ = !gen8_vga_disabled(static_cast<uint16_t>(config_.read16(kGmchControl)));

  // Section 12 and 7 step 3: the display part (if the unit was given one) reads the firmware's planes before the GGTT is rewritten.
  Gen8GtOptions options = options_;
  firmware_scanout_ = Gen8FirmwareScanout{};
  display_error_ = "";
  if (display_factory_ != nullptr) {
    Gen8DisplayContext dc;
    dc.allocator = services.allocator;
    dc.registers = registers_;
    dc.time = services.time;
    dc.pci = services.pci;
    dc.device = at;
    dc.device_id = device_->device_id;
    dc.mapper = services.registers;
    dc.vtd = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE) != nullptr;   // an IOMMU translates the display's reads
    display_ = display_factory_(dc);
    if (!display_) [[unlikely]] {
      display_error_ = "out of memory";
    } else {
      firmware_scanout_ = display_->firmware_scanout();
      if (firmware_scanout_.found && options.preserve_bytes == 0) {
        options.preserve_start = firmware_scanout_.ggtt;
        options.preserve_bytes = firmware_scanout_.bytes;
      }
      options.standalone_interrupts = false;   // 14.4: the display's handler will own the master register
    }
  }

  Gen8GtPlatform platform;
  platform.registers = registers_;
  platform.gtt = gtt_;
  platform.config = &config_;
  platform.time = services.time;
  platform.allocator = services.allocator;
  platform.aperture_bytes = aperture_bytes_;
  gt_ = IntelGen8Gt::create(*device_, revision_, platform, options);
  if (!gt_) [[unlikely]] return fail("start failed: out of memory");
  if (gt_->initialize() != MemStatus::Ok) [[unlikely]] return fail(failure_status(*gt_));
  __atomic_store_n(&live_gt_, gt_.get(), __ATOMIC_RELEASE);
  // Section 13: the video engines as an IVideoCodecDevice. A GT without one (or no memory for it) runs without video.
  if (video_factory_ != nullptr) {
    video_ = video_factory_(*services.allocator, *gt_);
    if (video_ && !video_->initialize()) [[unlikely]] video_ = UniquePointer<IIntelGen8VideoPart>();
  }
  // Section 11: the render engine as a graphics::IGraphicsDevice, presenting through the display part (asked at each present).
  if (graphics_factory_ != nullptr) {
    graphics_ = graphics_factory_(*services.allocator, *gt_);
    if (graphics_) graphics_->set_display_source(&present_target, this);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<IIntelGen8GraphicsPart>();
  }

  const bool attached = attach_interrupt();
  (void)work_.start("intel-gen8", &on_work, this);   // false: the waits poll
  start_display();
  if (!display_ && !gt_->standalone_interrupts()) (void)gt_->set_standalone_interrupts(true);   // no display part was made
  __atomic_store_n(&heartbeat_stop_, false, __ATOMIC_RELEASE);
  heartbeat_ = heartbeat_period_us_ != 0 ? kernel::spawn(&heartbeat_main, this, "intel-gen8-heartbeat") : nullptr;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  const bool shown = display_factory_ == nullptr || display_part() != nullptr;
  status_ = attached ? (shown ? "running" : "running (no display)") : (shown ? "running (polling)" : "running (polling, no display)");
  return true;
}

void IntelGen8Instance::stop() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  // The video sessions' contexts and buffers go while the GT, its heartbeat and its deferred work still run.
  if (video_) video_->shutdown();
  video_ = UniquePointer<IIntelGen8VideoPart>();
  // The 3D device's memory and context the same way.
  if (graphics_) graphics_->shutdown();
  graphics_ = UniquePointer<IIntelGen8GraphicsPart>();
  stop_heartbeat();
  detach_interrupt();
  work_.stop();
  // The display before the GT: its shutdown gives the master register back, its scan-out is unbound from the GT's GGTT.
  __atomic_store_n(&live_display_, static_cast<IIntelGen8DisplayPart*>(nullptr), __ATOMIC_RELEASE);
  if (display_) display_->stop();
  display_ = UniquePointer<IIntelGen8DisplayPart>();
  __atomic_store_n(&live_gt_, static_cast<IntelGen8Gt*>(nullptr), __ATOMIC_RELEASE);
  if (gt_ && gt_->running()) (void)gt_->stop();
  gt_ = UniquePointer<IntelGen8Gt>();
  if (command_changed_ && config_.valid()) gen8_restore_function(config_, saved_command_);
  command_changed_ = false;
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  registers_ = gtt_ = nullptr;
  status_ = "stopped";
}

// Where the 3D device presents: the display part's device while it runs.
IGraphicsProcessingUnit* IntelGen8Instance::present_target(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  IIntelGen8DisplayPart* part = self->display_part();
  return part != nullptr ? part->device() : nullptr;
}

// 15.3: the GT idles and switches to its kernel contexts, RPS and RC6 off, interrupts reset; the MSI capability does not survive a
// power cut and is set up again on resume.
bool IntelGen8Instance::suspend() {
  if (!running() || !gt_) [[unlikely]] return false;
  if (video_) video_->suspend();   // a picture in progress ends; new ones are refused until resume
  if (graphics_) graphics_->suspend();   // a frame in progress ends; new submissions are refused until resume
  // DisplayLegacy 15.7 before the GT's 15.3 (its uninstall leaves the master register 0; the GT stays display-owned).
  if (IIntelGen8DisplayPart* part = display_part(); part && !part->suspend()) [[unlikely]] drop_display("suspend failed");
  if (gt_->suspend() != MemStatus::Ok) [[unlikely]] {
    // The GT stays up: the display comes back as it was.
    if (IIntelGen8DisplayPart* part = display_part(); part && !part->resume()) [[unlikely]] drop_display("resume failed");
    if (video_) video_->resume();
    if (graphics_) graphics_->resume();
    status_ = "suspend failed";
    return false;
  }
  detach_interrupt();
  status_ = "suspended";
  return true;
}

bool IntelGen8Instance::resume() {
  if (!running() || !gt_) [[unlikely]] return false;
  // The configuration space may have been reset by the power cut: decoding and bus mastering again.
  uint16_t ignored = 0;
  if (!gen8_enable_function(config_, &ignored)) [[unlikely]] {
    status_ = "resume failed: the function does not answer";
    return false;
  }
  if (gt_->resume() != MemStatus::Ok) [[unlikely]] {
    // The GT took itself down; nothing more runs on this instance until it is stopped and started again.
    __atomic_store_n(&live_gt_, static_cast<IntelGen8Gt*>(nullptr), __ATOMIC_RELEASE);
    if (video_) video_->shutdown();   // the sessions find the engine gone (their memory is given back to the GT object)
    if (graphics_) graphics_->shutdown();
    status_ = "resume failed";
    return false;
  }
  // The display after the GT (whose 14.3 setup left the master register 0 for the display's install).
  if (IIntelGen8DisplayPart* part = display_part(); part && !part->resume()) [[unlikely]] drop_display("resume failed");
  if (video_) video_->resume();
  if (graphics_) graphics_->resume();
  const bool attached = attach_interrupt();
  const bool shown = display_factory_ == nullptr || display_part() != nullptr;
  status_ = attached ? (shown ? "running" : "running (no display)") : (shown ? "running (polling)" : "running (polling, no display)");
  return true;
}

}  // namespace hardware::intel_gen8
