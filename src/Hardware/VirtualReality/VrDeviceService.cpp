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
#include "Hardware/VirtualReality/VrDeviceService.hpp"
#include "Hardware/VirtualReality/Valve/UsbLighthouse.hpp"
#include "Kernel/Thread.hpp"

namespace hardware {

VrDeviceService::VrDeviceService(IUsbBus* usb, allocators::IAllocator& allocator) : usb_(usb), allocator_(allocator) { watcher_.attach(usb); }

VrDeviceService::~VrDeviceService() { stop(); }

bool VrDeviceService::is_vr_device(IUsbHostController& host, uint32_t port) {
  UsbDeviceDescriptor d;
  if (!host.device_descriptor(port, &d)) return false;
  const uint16_t vendor = d.vendor_id, product = d.product_id;   // (copies: the descriptor is packed)
  return lighthouse_usb_device(vendor, product) != LighthouseUsbDevice::None;
}

void VrDeviceService::notify(const char* name, const char* what) {
  if (!notifier_) return;
  char text[96];
  uint32_t n = 0;
  auto put = [&](const char* s) {
    for (; s && *s && n + 1 < sizeof(text); ++s) text[n++] = *s;
  };
  put(name);
  put(": ");
  put(what);
  text[n] = 0;
  notifier_(notifier_context_, StringView(text, n));
}

int32_t VrDeviceService::place(UniquePointer<IVrDevice> device) {
  if (!device) [[unlikely]] return -1;
  for (uint32_t i = 0; i < kMaxDevices; ++i) {
    if (devices_[i]) continue;
    notify(device->name(), device->connected() ? "connected" : "waiting for its device");
    was_connected_[i] = device->connected();
    devices_[i] = util::move(device);
    return static_cast<int32_t>(i);
  }
  device->shutdown();
  return -1;
}

void VrDeviceService::take_up(IUsbHostController& host, uint32_t port) {
  if (!is_vr_device(host, port)) return;
  (void)place(probe_lighthouse_device(allocator_, host, port));
}

void VrDeviceService::scan_all() {
  if (!usb_) return;
  for (uint32_t c = 0; c < usb_->controller_count(); ++c) {
    IUsbHostController* host = usb_->host_controller(c);
    for (uint32_t p = 0; host && p < host->port_count(); ++p) take_up(*host, p);
  }
}

void VrDeviceService::drop_gone() {
  for (UniquePointer<IVrDevice>& d : devices_) {
    if (!d || d->present()) continue;
    notify(d->name(), "removed");
    d->shutdown();
    d = UniquePointer<IVrDevice>();
  }
}

bool VrDeviceService::start() {
  if (started_) return true;
  started_ = true;
  {
    kernel::ScopedMutex lock(mutex_);
    scan_all();
  }
  watcher_.snapshot();
  if (kernel::running()) {
    __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
    thread_ = kernel::spawn(&VrDeviceService::thread_main, this, "vr-devices");
    return thread_ != nullptr;
  }
  return true;
}

void VrDeviceService::stop() {
  if (thread_) {
    __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
    kernel::join(thread_);
    thread_ = nullptr;
  }
  kernel::ScopedMutex lock(mutex_);
  for (UniquePointer<IVrDevice>& d : devices_) {
    if (d) d->shutdown();
    d = UniquePointer<IVrDevice>();
  }
  started_ = false;
}

void VrDeviceService::thread_main(void* self) {
  auto* s = static_cast<VrDeviceService*>(self);
  uint32_t round = 0;
  while (!__atomic_load_n(&s->stop_, __ATOMIC_ACQUIRE)) {
    s->step(++round % kRoundsPerScan == 0);
    kernel::sleep_us(2000);
  }
}

void VrDeviceService::step(bool scan) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < kMaxDevices; ++i) {
    IVrDevice* d = devices_[i].get();
    if (!d) continue;
    (void)d->poll();
    const bool connected = d->connected();
    if (connected != was_connected_[i]) {
      was_connected_[i] = connected;
      notify(d->name(), connected ? "connected" : "disconnected");
    }
  }
  if (scan) {
    drop_gone();
    watcher_.scan([&](uint32_t, IUsbHostController& host, uint32_t port) { take_up(host, port); });
  }
}

int32_t VrDeviceService::add(UniquePointer<IVrDevice> device) {
  kernel::ScopedMutex lock(mutex_);
  return place(util::move(device));
}

IVrDevice* VrDeviceService::at(uint32_t index) const {
  uint32_t n = 0;
  for (const UniquePointer<IVrDevice>& d : devices_) {
    if (!d) continue;
    if (n++ == index) return d.get();
  }
  return nullptr;
}

uint32_t VrDeviceService::count() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const UniquePointer<IVrDevice>& d : devices_) n += d ? 1 : 0;
  return n;
}

bool VrDeviceService::info(uint32_t index, VrDeviceInfo* out) const {
  kernel::ScopedMutex lock(mutex_);
  const IVrDevice* d = at(index);
  if (!d) return false;
  VrDeviceInfo info;
  info.kind = d->kind();
  info.hand = d->hand();
  info.connected = d->connected();
  auto copy = [](const char* from, ArrayView<char> to) {
    uint64_t n = 0;
    for (; from && from[n] && n + 1 < to.size(); ++n) to[n] = from[n];
    to[n] = 0;
  };
  copy(d->name(), ArrayView<char>(info.name));
  copy(d->serial(), ArrayView<char>(info.serial));
  *out = info;
  return true;
}

bool VrDeviceService::imu(uint32_t index, vr::ImuReading* latest, uint64_t* samples) const {
  kernel::ScopedMutex lock(mutex_);
  const IVrDevice* d = at(index);
  return d && d->imu(latest, samples);
}

bool VrDeviceService::controller(uint32_t index, vr::ControllerState* out) const {
  kernel::ScopedMutex lock(mutex_);
  const IVrDevice* d = at(index);
  return d && d->controller_state(out);
}

bool VrDeviceService::haptic(uint32_t index, uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms) {
  kernel::ScopedMutex lock(mutex_);
  IVrDevice* d = at(index);
  return d && d->haptic(frequency_hz, amplitude, duration_ms);
}

uint64_t VrDeviceService::pulses(uint32_t index) const {
  kernel::ScopedMutex lock(mutex_);
  const IVrDevice* d = at(index);
  return d ? d->pulses() : 0;
}

}  // namespace hardware
