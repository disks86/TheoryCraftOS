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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kPmcIntr0 = 0x000100, kPmcIntr1 = 0x000104;           // 5.1
constexpr uint32_t kPmcIntrMask0 = 0x000640, kPmcIntrMask1 = 0x000644;
constexpr uint32_t kPramin = 0x700000;                                   // section 4

// An MMIO window as bytes: the one place a mapped BAR becomes a pointer. Safe because the mapper keeps the range mapped (uncached) for
// the kernel's life, the view is no longer than the mapping, and the instance drops every view when it stops.
ByteView mapped_bytes(const MmioRegion& region, uint64_t bytes) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), bytes);
}

void copy_text(char* out, uint32_t size, const char* text) {
  uint32_t at = 0;
  if (text != nullptr) {
    for (; text[at] != '\0' && at + 1 < size; ++at) out[at] = text[at];
  }
  out[at] = '\0';
}

}  // namespace

#if defined(__x86_64__)
NvKeplerPciMsi::NvKeplerPciMsi(const IPciBus& bus, PciAddress function) : msi_(bus), function_(function) {}

bool NvKeplerPciMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (!nvk_msi_address(kernel::core_hardware_id(0), &address) || vector > 0xffff) [[unlikely]] return false;
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

void NvKeplerPciMsi::clear_message() { msi_.disable(); }
#else
NvKeplerPciMsi::NvKeplerPciMsi(const IPciBus& bus, PciAddress function) {
  (void)bus;
  (void)function;
}

bool NvKeplerPciMsi::program_message(uint32_t vector) {
  (void)vector;
  return false;   // no message interrupts on this image (DriverArchitecture.md 3.11)
}

void NvKeplerPciMsi::clear_message() {}
#endif

ByteView NvKeplerMappedWindows::map(uint64_t physical, uint64_t bytes, ByteView* cache) {
  if (!cache->empty()) return *cache;
  MmioRegion region;
  if (mapper_ == nullptr || bytes == 0 || !mapper_->map_registers(physical, bytes, &region) || region.length() < bytes) [[unlikely]] {
    return ByteView();
  }
  *cache = mapped_bytes(region, bytes);
  return *cache;
}

ByteView NvKeplerMappedWindows::pramin() { return map(bars_.bar0.base + kPramin, kNvKeplerPraminBytes, &pramin_); }

ByteView NvKeplerMappedWindows::bar2() {
  // The instance heap is at most kNvKeplerMaxInstanceHeap and BAR2 maps it from offset 0: only that much is mapped.
  const uint64_t bytes = bars_.bar2.bytes < kNvKeplerMaxInstanceHeap ? bars_.bar2.bytes : kNvKeplerMaxInstanceHeap;
  return map(bars_.bar2.base, bytes, &bar2_);
}

ByteView NvKeplerMappedWindows::bar1() {
  const uint64_t bytes = bars_.bar1.bytes < kNvKeplerMaxBar1Mapping ? bars_.bar1.bytes : kNvKeplerMaxBar1Mapping;
  return map(bars_.bar1.base, bytes, &bar1_);
}

NvKeplerInstance::NvKeplerInstance(const driver::DriverBindContext& context, const NvKeplerInstanceOptions& options)
    : context_(context), options_(options) {}

void NvKeplerInstance::set_status(const char* text) { copy_text(status_, sizeof(status_), text); }

bool NvKeplerInstance::start() { return start_with(false); }

bool NvKeplerInstance::start_with(bool resumed) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (device_ && device_->running()) return true;
    if (device_) release_locked();   // a device left suspended
    if (!bring_up_locked(resumed)) [[unlikely]] {
      release_locked();
      return false;
    }
  }
  attach_interrupts();
  return true;
}

bool NvKeplerInstance::bring_up_locked(bool resumed) {
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || services.pci == nullptr || services.allocator == nullptr || services.time == nullptr) [[unlikely]] {
    set_status("missing services");
    return false;
  }
  const IPciBus& bus = *services.pci;
  const PciAddress function = context_.pci_device.address;
  const NvKeplerPciStatus found = nvk_pci_find_bars(bus, function, &bars_);
  if (found != NvKeplerPciStatus::Ok) [[unlikely]] {
    set_status(nvk_pci_status_name(found));
    return false;
  }
  if (!nvk_pci_enable(bus, function, &command_)) [[unlikely]] {
    set_status("pci: memory decoding or bus mastering stays off");
    return false;
  }
  command_saved_ = true;
  bar0_ = driver::driver_register_space(services, bars_.bar0.base, kNvKeplerBar0Bytes, bar0_storage_);
  if (bar0_ == nullptr) [[unlikely]] {
    set_status("pci: BAR0 not mapped");
    return false;
  }
  windows_.emplace(services.registers, bars_);
  const NvKeplerPciSubsystemId subsystem = nvk_pci_subsystem(bus, function);
  NvKeplerDeviceConfig config;
  config.allocator = services.allocator;
  config.bar0 = bar0_;
  config.time = services.time;
  config.windows = &windows_.value();
  config.firmware = services.firmware;
  config.bar1_bytes = bars_.bar1.bytes;
  config.bar2_bytes = bars_.bar2.bytes;
  config.pci_device = context_.pci_device.device_id;
  config.subsystem_vendor = subsystem.vendor;
  config.subsystem_device = subsystem.device;
  config.clock_gating = options_.clock_gating;
  config.display = options_.display;
  config.msi = false;
  config.resumed = resumed;
  device_ = UniquePointer<NvKeplerDevice>::make(*services.allocator, config);
  if (!device_) [[unlikely]] {
    set_status("out of memory");
    return false;
  }
  const NvKeplerStatus started = device_->start();
  set_status(device_->status());
  if (started != NvKeplerStatus::Ok) [[unlikely]] return false;
  copy_text(name_, sizeof(name_), device_->name());
  __atomic_store_n(&lost_, false, __ATOMIC_RELEASE);
  return true;
}

// 14.1: one PCI interrupt, MSI supported. The thread half is started first, then the line attached, then the message programmed, so
// that nothing the device sends after the message is on is lost.
void NvKeplerInstance::attach_interrupts() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (lines == nullptr) return;
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value()) return;
  (void)work_.start("nvkepler", &NvKeplerInstance::on_work, this);   // false: the routine runs from service()
  if (!lines->attach(line.value().number, false, true, &NvKeplerInstance::on_interrupt, this, "nvkepler")) {
    work_.stop();
    return;
  }
  line_ = line.value().number;
  attached_ = true;
  bool programmed = false;
  {
    // Under the lock, so that a dispatch the first message starts already ends with the MSI re-arm.
    kernel::ScopedMutex lock(mutex_);
    INvKeplerMessageTarget* target = options_.messages;
    if (target == nullptr) target = &msi_.emplace(*context_.services.pci, context_.pci_device.address);
    programmed = device_ && target->program_message(line.value().vector);
    if (programmed) {
      messages_ = target;
      device_->set_msi(true);
    } else {
      msi_.reset();
    }
  }
  if (!programmed) {
    lines->detach(line_, &NvKeplerInstance::on_interrupt, this);
    attached_ = false;
    work_.stop();   // (without the lock: its routine takes it)
  }
}

bool NvKeplerInstance::on_interrupt(void* context) {
  NvKeplerInstance* self = static_cast<NvKeplerInstance*>(context);
  driver::IRegisterSpace* bar0 = self->bar0_;
  if (bar0 == nullptr) [[unlikely]] return false;
  const uint32_t intr0 = bar0->read32(kPmcIntr0);
  if (intr0 == 0xffffffffu) [[unlikely]] {
    // Fallen off the bus: the thread half reports it (the dispatch reads the same all-ones and leaves the leaves alone).
    self->work_.signal();
    return true;
  }
  const uint32_t pending = (intr0 & bar0->read32(kPmcIntrMask0)) | (bar0->read32(kPmcIntr1) & bar0->read32(kPmcIntrMask1));
  if (pending == 0) return false;   // not this device's (a shared line), or already serviced
  nvk_mc_disarm(*bar0);
  self->work_.signal();
  return true;
}

void NvKeplerInstance::on_work(void* context) {
  NvKeplerInstance* self = static_cast<NvKeplerInstance*>(context);
  kernel::ScopedMutex lock(self->mutex_);
  self->poll_locked();
}

void NvKeplerInstance::poll_locked() {
  if (!device_ || !device_->running() || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) return;
  if (device_->poll() == NvKeplerStatus::DeviceLost) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    set_status("device lost");
  }
}

void NvKeplerInstance::service() {
  if (attached_) {
    (void)work_.pump();
    return;
  }
  kernel::ScopedMutex lock(mutex_);
  poll_locked();
}

void NvKeplerInstance::release_locked() {
  if (device_) {
    device_->set_msi(false);
    device_->stop();
  }
  if (messages_ != nullptr) messages_->clear_message();
  messages_ = nullptr;
  msi_.reset();
  device_.reset();
  windows_.reset();
  bar0_ = nullptr;
  if (command_saved_) nvk_pci_restore(*context_.services.pci, context_.pci_device.address, command_);
  command_saved_ = false;
}

void NvKeplerInstance::tear_down() {
  detach_interrupts();
  kernel::ScopedMutex lock(mutex_);
  release_locked();
}

void NvKeplerInstance::stop() {
  const bool was_running = device_ && device_->running();
  tear_down();
  if (was_running) set_status("stopped");
}

void NvKeplerInstance::detach_interrupts() {
  {
    // 14.1: both leaves disarmed first, so the device stops asking while the line goes away.
    kernel::ScopedMutex lock(mutex_);
    if (device_ && device_->running() && bar0_ != nullptr) nvk_mc_disarm(*bar0_);
  }
  if (attached_) {
    context_.services.interrupts->detach(line_, &NvKeplerInstance::on_interrupt, this);
    attached_ = false;
  }
  work_.stop();   // (without the lock: its routine takes it)
}

bool NvKeplerInstance::suspend() {
  detach_interrupts();
  kernel::ScopedMutex lock(mutex_);
  if (!device_ || !device_->running()) {
    release_locked();
    set_status("suspended");
    return true;
  }
  // 15.8 with the state kept: channels, contexts and instance memory survive, and resume() brings them back.
  device_->set_msi(false);
  if (messages_ != nullptr) messages_->clear_message();
  messages_ = nullptr;
  msi_.reset();
  const NvKeplerStatus kept = device_->suspend();
  if (kept != NvKeplerStatus::Ok) [[unlikely]] {
    // The device refused (busy engines, a preempt that never finished, no memory for the copy): it is stopped as a whole instead, so the
    // system can still sleep; resume() starts it from scratch.
    char text[96] = "suspended, state lost: ";
    uint32_t at = 23;
    for (const char* p = device_->status(); *p != '\0' && at + 1 < sizeof(text); ++p) text[at++] = *p;
    text[at] = '\0';
    release_locked();
    set_status(text);
    return true;
  }
  if (command_saved_) nvk_pci_restore(*context_.services.pci, context_.pci_device.address, command_);
  set_status("suspended");
  return true;
}

bool NvKeplerInstance::resume() {
  bool kept = false;
  {
    kernel::ScopedMutex lock(mutex_);
    if (device_ && device_->suspended()) {
      // The same BARs (the platform restores the function's configuration), decoding and bus mastering back on, then the device's resume.
      const IPciBus& bus = *context_.services.pci;
      const PciAddress function = context_.pci_device.address;
      NvKeplerPciBars bars;
      uint16_t command = 0;
      const bool same = nvk_pci_find_bars(bus, function, &bars) == NvKeplerPciStatus::Ok && bars.bar0.base == bars_.bar0.base &&
                        bars.bar1.base == bars_.bar1.base && bars.bar2.base == bars_.bar2.base && nvk_pci_enable(bus, function, &command);
      kept = same && device_->resume() == NvKeplerStatus::Ok;
      set_status(device_->status());
      if (!kept) release_locked();
    }
  }
  if (kept) {
    attach_interrupts();
    return true;
  }
  // 15.8 and VideoBios section 15: after a suspend the devinit state is gone, so the device runs the boot scripts again.
  return start_with(true);
}

IGraphicsProcessingUnit* NvKeplerInstance::display() {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() ? device_->display_device() : nullptr;
}

IGpuProbe* NvKeplerInstance::probe() {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() ? this : nullptr;
}

uint64_t NvKeplerInstance::vram_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return device_ && device_->running() ? device_->vram_bytes() : 0;
}

int32_t NvKeplerInstance::temperature_millicelsius() {
  service();
  kernel::ScopedMutex lock(mutex_);
  if (!device_ || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) return -1;
  return device_->temperature_millicelsius();
}

NvKeplerDeviceCounters NvKeplerInstance::counters() const {
  kernel::ScopedMutex lock(mutex_);
  return device_ ? device_->counters() : NvKeplerDeviceCounters();
}

}  // namespace hardware::nv_kepler
