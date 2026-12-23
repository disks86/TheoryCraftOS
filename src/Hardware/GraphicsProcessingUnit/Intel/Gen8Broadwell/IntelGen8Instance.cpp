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

// The fast routine: registers and atomics only (IntelGen8Interrupts::handle); the rest goes to the deferred work.
bool IntelGen8Instance::on_interrupt(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  IntelGen8Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE);
  if (!gt) return false;
  if (!gt->fast_interrupt()) return false;
  self->work_.signal();
  return true;
}

void IntelGen8Instance::on_work(void* context) {
  IntelGen8Instance* self = static_cast<IntelGen8Instance*>(context);
  if (IntelGen8Gt* gt = __atomic_load_n(&self->live_gt_, __ATOMIC_ACQUIRE)) (void)gt->service(!self->line_attached_);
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

  Gen8GtPlatform platform;
  platform.registers = registers_;
  platform.gtt = gtt_;
  platform.config = &config_;
  platform.time = services.time;
  platform.allocator = services.allocator;
  platform.aperture_bytes = aperture_bytes_;
  gt_ = IntelGen8Gt::create(*device_, revision_, platform, options_);
  if (!gt_) [[unlikely]] return fail("start failed: out of memory");
  if (gt_->initialize() != MemStatus::Ok) [[unlikely]] return fail(failure_status(*gt_));
  __atomic_store_n(&live_gt_, gt_.get(), __ATOMIC_RELEASE);

  const bool attached = attach_interrupt();
  (void)work_.start("intel-gen8", &on_work, this);   // false: the waits poll
  __atomic_store_n(&heartbeat_stop_, false, __ATOMIC_RELEASE);
  heartbeat_ = heartbeat_period_us_ != 0 ? kernel::spawn(&heartbeat_main, this, "intel-gen8-heartbeat") : nullptr;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  status_ = attached ? "running" : "running (polling)";
  return true;
}

void IntelGen8Instance::stop() {
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  stop_heartbeat();
  detach_interrupt();
  work_.stop();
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

// 15.3: the GT idles and switches to its kernel contexts, RPS and RC6 off, interrupts reset; the MSI capability does not survive a
// power cut and is set up again on resume.
bool IntelGen8Instance::suspend() {
  if (!running() || !gt_) [[unlikely]] return false;
  if (gt_->suspend() != MemStatus::Ok) [[unlikely]] {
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
    status_ = "resume failed";
    return false;
  }
  status_ = attach_interrupt() ? "running" : "running (polling)";
  return true;
}

}  // namespace hardware::intel_gen8
