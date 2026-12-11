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
#include "SmartCard/SmartCardService.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace smartcard {

namespace {
SmartCardManager* g_manager = nullptr;
}

SmartCardManager* system_smart_cards() { return __atomic_load_n(&g_manager, __ATOMIC_ACQUIRE); }
void set_system_smart_cards(SmartCardManager* manager) { __atomic_store_n(&g_manager, manager, __ATOMIC_RELEASE); }

SmartCardService::~SmartCardService() {
  stop_service();
  for (UniquePointer<CcidDevice>& device : devices_)
    for (uint32_t s = 0; s < device->slot_count(); ++s) manager_.remove_reader(device->slot(s));
}

bool SmartCardService::take_up(hardware::IUsbHostController& host, uint32_t port) {
  UniquePointer<CcidDevice> device = CcidDevice::open_device(host, port, allocator_);
  if (!device) return false;
  for (uint32_t s = 0; s < device->slot_count(); ++s)
    if (!manager_.add_reader(device->slot(s))) [[unlikely]] {
      for (uint32_t k = 0; k < s; ++k) manager_.remove_reader(device->slot(k));
      return false;
    }
  if (!devices_.push_back(util::move(device))) [[unlikely]] return false;
  return true;
}

uint32_t SmartCardService::initialize() {
  uint32_t n = 0;
  if (!usb_) return 0;
  for (uint32_t c = 0; c < usb_->controller_count(); ++c) {
    hardware::IUsbHostController* host = usb_->host_controller(c);
    for (uint32_t p = 0; host && p < host->port_count(); ++p) n += take_up(*host, p) ? 1 : 0;
  }
  watcher_.snapshot();
  (void)manager_.poll();
  return n;
}

uint32_t SmartCardService::scan() {
  uint32_t changes = 0;
  for (uint64_t i = 0; i < devices_.count();) {
    CcidDevice& device = *devices_[i];
    if (device.connected()) {
      ++i;
      continue;
    }
    for (uint32_t s = 0; s < device.slot_count(); ++s) manager_.remove_reader(device.slot(s));
    (void)devices_.remove_at(i);
    ++changes;
  }
  watcher_.scan([&](uint32_t, hardware::IUsbHostController& host, uint32_t port) { changes += take_up(host, port) ? 1 : 0; });
  return changes;
}

void SmartCardService::service_main(void* self) {
  auto* s = static_cast<SmartCardService*>(self);
  uint32_t since_scan = 0;
  while (!__atomic_load_n(&s->stop_, __ATOMIC_ACQUIRE)) {
    if (since_scan >= kScanMs) {
      s->scan();
      since_scan = 0;
    }
    (void)s->manager_.poll();
    kernel::sleep_ms(kPollMs);
    since_scan += kPollMs;
  }
}

bool SmartCardService::start_service() {
  if (service_) return true;
  if (!kernel::running()) return false;
  __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
  service_ = kernel::spawn(&SmartCardService::service_main, this, "smart-cards");
  return service_ != nullptr;
}

void SmartCardService::stop_service() {
  if (!service_) return;
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  kernel::join(service_);
  service_ = nullptr;
}

}  // namespace smartcard
