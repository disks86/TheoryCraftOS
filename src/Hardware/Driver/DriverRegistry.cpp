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

#include "Hardware/Driver/DriverRegistry.hpp"

namespace hardware::driver {

bool DriverRegistry::add(const DriverDescription& description) {
  if (!description.create || (description.pci.empty() && description.compatible.empty() && description.hid.empty())) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t at = count_;
  if (at >= kMaxDrivers) [[unlikely]] return false;
  entries_[at] = description;
  __atomic_store_n(&count_, at + 1, __ATOMIC_RELEASE);   // readers see the entry only once it is whole
  return true;
}

const DriverDescription* DriverRegistry::by_name(StringView name) const {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i)
    if (StringView(entries_[i].name).equals(name)) return &entries_[i];
  return nullptr;
}

// The (skip+1)-th best entry `fits` accepts: by priority, then by registration order. The table is small and this runs once per device, so the
// candidates are simply ranked by counting how many better ones each has.
template <class Fits>
DriverRegistry::Match DriverRegistry::best(Fits&& fits, uint32_t skip) const {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t index = 0;
    if (!fits(entries_[i], &index)) continue;
    uint32_t better = 0;
    for (uint32_t j = 0; j < n; ++j) {
      uint32_t ignored = 0;
      if (j == i || !fits(entries_[j], &ignored)) continue;
      better += (entries_[j].priority > entries_[i].priority) | ((entries_[j].priority == entries_[i].priority) & (j < i));
    }
    if (better == skip) return Match{&entries_[i], index};
  }
  return Match{};
}

DriverRegistry::Match DriverRegistry::match_pci(const PciDeviceInfo& info, uint32_t skip) const {
  return best(
      [&info](const DriverDescription& d, uint32_t* index) {
        for (uint32_t i = 0; i < d.pci.size(); ++i) {
          if (d.pci[i].matches(info)) {
            *index = i;
            return true;
          }
        }
        return false;
      },
      skip);
}

DriverRegistry::Match DriverRegistry::match_platform(const PlatformDevice& device, uint32_t skip) const {
  return best(
      [&device](const DriverDescription& d, uint32_t* index) {
        for (uint32_t i = 0; i < d.compatible.size(); ++i) {
          if (device.is_compatible(d.compatible[i])) {
            *index = i;
            return true;
          }
        }
        if (device.hid.empty()) return false;
        for (uint32_t i = 0; i < d.hid.size(); ++i) {
          if (device.hid.view().equals(d.hid[i]) || device.is_compatible(d.hid[i])) {
            *index = i;
            return true;
          }
        }
        return false;
      },
      skip);
}

IDriverInstance* DriverHost::start_one(const DriverRegistry::Match& match, DriverBindContext& context) {
  context.services = services_;
  context.match_index = match.match_index;
  {
    kernel::ScopedMutex guard(mutex_);
    if (count_ >= kMaxInstances) [[unlikely]] return nullptr;
  }
  UniquePointer<IDriverInstance> made = match.description->create(context);
  if (!made) return nullptr;
  if (!made->start()) return nullptr;   // (the instance is destroyed here: a unit undoes in start() what it did before failing)
  kernel::ScopedMutex guard(mutex_);
  if (count_ >= kMaxInstances) [[unlikely]] {
    made->stop();
    return nullptr;
  }
  IDriverInstance* instance = made.get();
  instances_[count_] = util::move(made);
  __atomic_store_n(&count_, count_ + 1, __ATOMIC_RELEASE);
  return instance;
}

DriverHost::Started DriverHost::start_platform_devices(IPlatformBus& bus) {
  Started result;
  services_.platform = &bus;
  const uint32_t devices = bus.device_count();
  // Two passes: what the others depend on comes first.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < devices; ++i) {
      const PlatformDevice* device = bus.device(i);
      if (!device || !device->enabled) continue;
      // The device's best unit decides in which pass it is handled, so that a device is offered once, to its candidates in order of preference.
      const DriverRegistry::Match best = registry_.match_platform(*device, 0);
      if (!best || (best.description->kind == DriverKind::Support) != (pass == 0)) continue;
      ++result.matched;
      for (uint32_t skip = 0;; ++skip) {
        const DriverRegistry::Match match = skip == 0 ? best : registry_.match_platform(*device, skip);
        if (!match) break;
        DriverBindContext context;
        context.platform_device = device;
        IDriverInstance* instance = start_one(match, context);
        if (!instance) continue;
        ++result.started;
        if (IResourceControl* resources = instance->resource_control()) services_.resources = resources;
        break;
      }
    }
  }
  return result;
}

IDriverInstance* DriverHost::bind_pci(const PciDeviceInfo& info) {
  for (uint32_t skip = 0;; ++skip) {
    const DriverRegistry::Match match = registry_.match_pci(info, skip);
    if (!match) return nullptr;   // (most PCI functions have no unit: not an error)
    DriverBindContext context;
    context.pci_device = info;
    if (IDriverInstance* instance = start_one(match, context)) return instance;
  }
}

uint32_t DriverHost::count() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE); }

IDriverInstance* DriverHost::instance(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  return index < count_ ? instances_[index].get() : nullptr;
}

INeuralProcessingUnit* DriverHost::neural_processing_unit(uint32_t nth) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    INeuralProcessingUnit* npu = instances_[i] ? instances_[i]->neural_processing_unit() : nullptr;
    if (npu && nth-- == 0) return npu;
  }
  return nullptr;
}

IVideoCodecDevice* DriverHost::video_codec(uint32_t nth) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    IVideoCodecDevice* codec = instances_[i] ? instances_[i]->video_codec() : nullptr;
    if (codec && nth-- == 0) return codec;
  }
  return nullptr;
}

uint32_t DriverHost::suspend_all() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t ok = 0;
  for (uint32_t i = count_; i-- > 0;) ok += instances_[i] && instances_[i]->suspend();
  return ok;
}

uint32_t DriverHost::resume_all() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t ok = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    if (!instances_[i]) continue;
    if (instances_[i]->resume()) {
      ++ok;
      continue;
    }
    // Lost: its slot stays (indices handed out earlier keep their meaning) but is empty from now on.
    if (services_.resources == instances_[i]->resource_control()) services_.resources = nullptr;
    instances_[i]->stop();
    instances_[i] = UniquePointer<IDriverInstance>();
  }
  return ok;
}

void DriverHost::stop_all() {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = count_; i-- > 0;) {
    if (!instances_[i]) continue;
    instances_[i]->stop();
    instances_[i] = UniquePointer<IDriverInstance>();
  }
  __atomic_store_n(&count_, 0u, __ATOMIC_RELEASE);
}

}  // namespace hardware::driver
