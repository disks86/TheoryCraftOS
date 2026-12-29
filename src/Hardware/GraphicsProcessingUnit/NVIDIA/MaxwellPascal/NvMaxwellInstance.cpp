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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellInstance.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::nv_maxwell {

namespace {

void copy_text(char* out, uint32_t size, const char* text) {
  uint32_t at = 0;
  if (text) {
    for (; text[at] != '\0' && at + 1 < size; ++at) out[at] = text[at];
  }
  out[at] = '\0';
}

}  // namespace

#if defined(__x86_64__)
NvMaxwellPciMsi::NvMaxwellPciMsi(const IPciBus& bus, PciAddress function) : msi_(bus), function_(function) {}

bool NvMaxwellPciMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (!nvmaxwell_msi_address(kernel::core_hardware_id(0), &address) || vector > 0xffff) [[unlikely]] return false;
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

void NvMaxwellPciMsi::clear_message() { msi_.disable(); }
#else
NvMaxwellPciMsi::NvMaxwellPciMsi(const IPciBus& bus, PciAddress function) {
  (void)bus;
  (void)function;
}

bool NvMaxwellPciMsi::program_message(uint32_t vector) {
  (void)vector;
  return false;   // no message interrupts on this image (DriverArchitecture.md 3.11)
}

void NvMaxwellPciMsi::clear_message() {}
#endif

NvMaxwellInstance::NvMaxwellInstance(const driver::DriverBindContext& context, const NvMaxwellInstanceOptions& options)
    : context_(context), options_(options) {}

void NvMaxwellInstance::set_status(const char* text) { copy_text(status_, sizeof(status_), text); }

bool NvMaxwellInstance::start() { return start_with(false); }

bool NvMaxwellInstance::start_with(bool resumed) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (device_ && device_->running()) return true;
    if (!bring_up_locked(resumed)) [[unlikely]] {
      release_locked();
      return false;
    }
  }
  attach_interrupts();
  return true;
}

bool NvMaxwellInstance::bring_up_locked(bool resumed) {
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time) [[unlikely]] {
    set_status("missing services");
    return false;
  }
  const IPciBus& bus = *services.pci;
  const PciAddress function = context_.pci_device.address;
  const NvMaxwellPciStatus found = nvmaxwell_pci_find_bars(bus, function, &bars_);
  if (found != NvMaxwellPciStatus::Ok) [[unlikely]] {
    set_status(nvmaxwell_pci_status_name(found));
    return false;
  }
  if (!nvmaxwell_pci_enable(bus, function, &command_)) [[unlikely]] {
    set_status("pci: memory decoding or bus mastering stays off");
    return false;
  }
  command_saved_ = true;
  bar0_ = driver::driver_register_space(services, bars_.bar0.base, kNvMaxwellBar0Bytes, bar0_storage_);
  if (!bar0_) [[unlikely]] {
    set_status("pci: BAR0 not mapped");
    return false;
  }
  const NvMaxwellPciSubsystem subsystem = nvmaxwell_pci_subsystem(bus, function);
  NvMaxwellDeviceConfig config;
  config.allocator = services.allocator;
  config.bar0 = bar0_;
  config.time = services.time;
  config.firmware = services.firmware;
  config.pci_device = context_.pci_device.device_id;
  config.subsystem_vendor = subsystem.vendor;
  config.subsystem_device = subsystem.device;
  config.resumed = resumed;
  config.bar1_bytes = bars_.bar1.bytes;
  config.bar2_bytes = bars_.has_bar2 ? bars_.bar2.bytes : 0;
  device_ = UniquePointer<NvMaxwellDevice>::make(*services.allocator, config);
  if (!device_) [[unlikely]] {
    set_status("out of memory");
    return false;
  }
  const NvMaxwellStatus started = device_->start();
  set_status(device_->status());
  if (started != NvMaxwellStatus::Ok) [[unlikely]] return false;
  copy_text(name_, sizeof(name_), device_->name());
  // The shader compiler of the chip's SM version (ShaderIsa section 6.4).
  nv_isa::Generation generation;
  if (nv_isa::generation_for_chipset(device_->chip().chipset, &generation)) {
    generation_.emplace(generation);
    backend_.emplace(*services.allocator, generation_.value());
  }
  __atomic_store_n(&lost_, false, __ATOMIC_RELEASE);
  return true;
}

// 14.1: one PCI interrupt, MSI supported. The thread half first, then the line, then the message, so nothing the device sends after the
// message is on is lost.
void NvMaxwellInstance::attach_interrupts() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines) return;
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value()) return;
  {
    kernel::ScopedMutex lock(mutex_);
    __atomic_store_n(&fast_device_, device_.get(), __ATOMIC_RELEASE);
  }
  (void)work_.start("nvmaxwell", &NvMaxwellInstance::on_work, this);   // false: the routine runs from service()
  if (!lines->attach(line.value().number, false, true, &NvMaxwellInstance::on_interrupt, this, "nvmaxwell")) {
    work_.stop();
    kernel::ScopedMutex lock(mutex_);
    __atomic_store_n(&fast_device_, static_cast<NvMaxwellDevice*>(nullptr), __ATOMIC_RELEASE);
    return;
  }
  line_ = line.value().number;
  attached_ = true;
  bool programmed = false;
  {
    kernel::ScopedMutex lock(mutex_);
    INvMaxwellMessageTarget* target = options_.messages;
    if (!target) target = &msi_.emplace(*context_.services.pci, context_.pci_device.address);
    programmed = device_ && target->program_message(line.value().vector);
    if (programmed) {
      messages_ = target;
      device_->set_msi(true);
    }
    else msi_.reset();
  }
  if (!programmed) {
    lines->detach(line_, &NvMaxwellInstance::on_interrupt, this);
    attached_ = false;
    work_.stop();   // without the lock: its routine takes it
    kernel::ScopedMutex lock(mutex_);
    __atomic_store_n(&fast_device_, static_cast<NvMaxwellDevice*>(nullptr), __ATOMIC_RELEASE);
  }
}

bool NvMaxwellInstance::on_interrupt(void* context) {
  NvMaxwellInstance* self = static_cast<NvMaxwellInstance*>(context);
  NvMaxwellDevice* device = __atomic_load_n(&self->fast_device_, __ATOMIC_ACQUIRE);
  if (!device) [[unlikely]] return false;
  if (!device->claim_interrupt()) return false;
  self->work_.signal();
  return true;
}

void NvMaxwellInstance::on_work(void* context) {
  NvMaxwellInstance* self = static_cast<NvMaxwellInstance*>(context);
  kernel::ScopedMutex lock(self->mutex_);
  self->poll_locked();
}

void NvMaxwellInstance::poll_locked() {
  if (!device_ || !device_->running() || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) return;
  if (device_->service() == NvMaxwellStatus::DeviceLost) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    set_status("device lost");
  }
}

void NvMaxwellInstance::service() {
  if (attached_) {
    (void)work_.pump();
    return;
  }
  kernel::ScopedMutex lock(mutex_);
  poll_locked();
}

void NvMaxwellInstance::release_locked() {
  backend_.reset();
  generation_.reset();
  if (device_) device_->stop();
  if (messages_) messages_->clear_message();
  messages_ = nullptr;
  msi_.reset();
  device_.reset();
  bar0_ = nullptr;
  if (command_saved_) nvmaxwell_pci_restore(*context_.services.pci, context_.pci_device.address, command_);
  command_saved_ = false;
}

void NvMaxwellInstance::tear_down() {
  if (attached_) {
    context_.services.interrupts->detach(line_, &NvMaxwellInstance::on_interrupt, this);
    attached_ = false;
  }
  work_.stop();   // without the lock: its routine takes it
  kernel::ScopedMutex lock(mutex_);
  __atomic_store_n(&fast_device_, static_cast<NvMaxwellDevice*>(nullptr), __ATOMIC_RELEASE);
  release_locked();
}

void NvMaxwellInstance::stop() {
  bool was_running = false;
  {
    kernel::ScopedMutex lock(mutex_);
    was_running = device_ && device_->running();
  }
  tear_down();
  if (was_running) set_status("stopped");
}

bool NvMaxwellInstance::suspend() {
  tear_down();
  set_status("suspended");
  return true;
}

bool NvMaxwellInstance::resume() { return start_with(true); }

IGpuProbe* NvMaxwellInstance::probe() {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() ? this : nullptr;
}

gpu::IShaderBackend* NvMaxwellInstance::shader_backend() {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() && backend_.has_value() ? &backend_.value() : nullptr;
}

uint64_t NvMaxwellInstance::vram_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() ? device_->vram_bytes() : 0;
}

int32_t NvMaxwellInstance::temperature_millicelsius() {
  service();
  kernel::ScopedMutex lock(mutex_);
  if (!device_ || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) return -1;
  return device_->temperature_millicelsius();
}

NvMaxwellDeviceCounters NvMaxwellInstance::counters() const {
  kernel::ScopedMutex lock(mutex_);
  return device_ ? device_->counters() : NvMaxwellDeviceCounters();
}

NvMaxwellStage NvMaxwellInstance::stage() const {
  kernel::ScopedMutex lock(mutex_);
  return device_ ? device_->stage() : NvMaxwellStage::None;
}

}  // namespace hardware::nv_maxwell
