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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPlatform.hpp"

namespace hardware::mali_valhall_jm {

namespace {

// Section 1, "Device-tree compatibles" (the v9 rows).
constexpr PlatformVariant kVariants[] = {
    {kGenericCompatible, {}, 0, false, false, "mali"},
    {"mediatek,mt8188-mali", {"core0", "core1", "core2"}, 3, true, true, "mali"},
    {"mediatek,mt8192-mali", {"core0", "core1", "core2", "core3", "core4"}, 5, true, true, "mali"},
    {"mediatek,mt8370-mali", {"core0", "core1"}, 2, true, true, "mali"},
};

constexpr const char* kStepNames[] = {"none", "power domain", "reset", "core clock", "bus clock", "bus_ace clock", "supply"};

// A devicetree cell: one big-endian 32-bit value. Empty when the property is not exactly four bytes.
Optional<uint32_t> cell(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name) {
  ConstByteView bytes;
  if (!bus || !bus->property(device, name, &bytes) || bytes.size() != 4) return Optional<uint32_t>();
  return Optional<uint32_t>(uint32_t{bytes[0]} << 24 | uint32_t{bytes[1]} << 16 | uint32_t{bytes[2]} << 8 | uint32_t{bytes[3]});
}

bool present(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name) {
  ConstByteView bytes;
  return bus && bus->property(device, name, &bytes);
}

GpuLine line_of(const driver::PlatformInterrupt& interrupt) {
  GpuLine line;
  line.number = interrupt.number;
  line.level = interrupt.level;
  line.active_high = interrupt.active_high;
  return line;
}

}  // namespace

ArrayView<const PlatformVariant> platform_variants() { return ArrayView<const PlatformVariant>(kVariants, sizeof(kVariants) / sizeof(kVariants[0])); }

const PlatformVariant* variant_for(const driver::PlatformDevice& device) {
  // Most specific first: the SoC entry wins over the generic fallback that follows it in the tree.
  for (uint32_t i = 0; i < device.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) {
    for (const PlatformVariant& variant : platform_variants()) {
      if (device.compatible[i].equals(variant.compatible)) return &variant;
    }
  }
  return nullptr;
}

const driver::PlatformRange* register_window(const driver::PlatformDevice& device) {
  if (device.range_count == 0) [[unlikely]] return nullptr;
  const driver::PlatformRange* window = &device.ranges[0];
  if (window->bytes < kMinWindowBytes) [[unlikely]] return nullptr;
  return window;
}

bool find_lines(const driver::PlatformDevice& device, GpuLines* lines) {
  const driver::PlatformInterrupt* job = device.interrupt("job");
  const driver::PlatformInterrupt* mmu = device.interrupt("mmu");
  const driver::PlatformInterrupt* gpu = device.interrupt("gpu");
  if (!job && !mmu && !gpu && device.interrupt_count == 3) {
    bool unnamed = true;
    for (const driver::PlatformInterrupt& interrupt : device.interrupt_view()) unnamed &= interrupt.name.empty();
    if (unnamed) {
      job = &device.interrupts[0];
      mmu = &device.interrupts[1];
      gpu = &device.interrupts[2];
    }
  }
  if (!job || !mmu || !gpu) [[unlikely]] return false;
  lines->job = line_of(*job);
  lines->mmu = line_of(*mmu);
  lines->gpu = line_of(*gpu);
  return true;
}

DeviceTreeOptions read_options(const driver::IPlatformBus* bus, const driver::PlatformDevice& device) {
  DeviceTreeOptions options;
  options.dma_coherent = present(bus, device, "dma-coherent");
  options.system_coherency = cell(bus, device, "system-coherency");
  options.idvs_group_size = cell(bus, device, "idvs-group-size");
  options.quirks_gpu = cell(bus, device, "quirks-gpu");
  options.quirks_sc = cell(bus, device, "quirks-sc");
  options.quirks_tiler = cell(bus, device, "quirks-tiler");
  options.quirks_mmu = cell(bus, device, "quirks-mmu");
  options.has_opp_table = present(bus, device, "operating-points-v2");
  return options;
}

const char* platform_step_name(PlatformStep step) {
  const uint32_t index = static_cast<uint32_t>(step);
  return index < sizeof(kStepNames) / sizeof(kStepNames[0]) ? kStepNames[index] : "unknown";
}

MaliValhallJmPlatformPower::MaliValhallJmPlatformPower(driver::IResourceControl* resources, const driver::PlatformDevice& device,
                                                       const PlatformVariant& variant)
    : resources_(resources), device_(device), variant_(variant) {}

driver::ResourceStatus MaliValhallJmPlatformPower::call_on(Kind kind, StringView name) {
  switch (kind) {
    case Kind::Domain: return resources_->power_on(device_, name);
    case Kind::Reset: return resources_->reset_release(device_, name);
    case Kind::Clock: return resources_->clock_enable(device_, name);
    case Kind::Supply: return resources_->supply_enable(device_, name);
  }
  return driver::ResourceStatus::Failed;
}

void MaliValhallJmPlatformPower::call_off(Kind kind, StringView name) {
  // (A failure to switch something off is not reported: the device is going away either way, and the enables are counted by the platform.)
  switch (kind) {
    case Kind::Domain: (void)resources_->power_off(device_, name); break;
    case Kind::Reset: (void)resources_->reset_assert(device_, name); break;
    case Kind::Clock: (void)resources_->clock_disable(device_, name); break;
    case Kind::Supply: (void)resources_->supply_disable(device_, name); break;
  }
}

bool MaliValhallJmPlatformPower::enable(Kind kind, StringView name, PlatformStep step) {
  if (!resources_) {
    firmware_owned_ |= platform_step_bit(step);
    return true;
  }
  if (switched_count_ >= kMaxSwitched) [[unlikely]] {
    failed_step_ = step;
    failed_status_ = driver::ResourceStatus::Failed;
    return false;
  }
  const driver::ResourceStatus status = call_on(kind, name);
  if (status == driver::ResourceStatus::Unsupported) {
    firmware_owned_ |= platform_step_bit(step);   // left as the firmware set it (nothing to undo)
    return true;
  }
  if (status != driver::ResourceStatus::Ok) [[unlikely]] {
    failed_step_ = step;
    failed_status_ = status;
    return false;
  }
  Switched& entry = switched_[switched_count_++];
  entry.kind = kind;
  entry.name = name;
  entry.step = step;
  return true;
}

void MaliValhallJmPlatformPower::undo_from(uint32_t count) {
  while (switched_count_ > count) {
    const Switched& entry = switched_[--switched_count_];
    call_off(entry.kind, entry.name);
  }
}

driver::ResourceStatus MaliValhallJmPlatformPower::power_up() {
  if (powered_) return driver::ResourceStatus::Ok;
  failed_step_ = PlatformStep::None;
  failed_status_ = driver::ResourceStatus::Ok;
  firmware_owned_ = 0;
  bool ok = true;
  // 1. Power domains: by name when the variant has several, else the device's only (unnamed) domain if it has one.
  if (variant_.power_domain_count > 1) {
    for (uint32_t i = 0; ok && i < variant_.power_domain_count && i < kMaxNamedPowerDomains; ++i) {
      ok = enable(Kind::Domain, variant_.power_domains[i], PlatformStep::PowerDomain);
    }
  } else if (device_.reference_count_of(driver::PlatformReferenceKind::PowerDomain) != 0) {
    ok = enable(Kind::Domain, StringView(), PlatformStep::PowerDomain);
  }
  // 2. The resets (deasserted before the clocks), then the core clock (the first clock) and the optional bus clocks. Unnamed resets can be told apart
  // only by name, so an unnamed one is released once (the first).
  bool unnamed_reset = false;
  for (const driver::PlatformReference& reference : device_.reference_view()) {
    if (!ok) break;
    if (reference.kind != driver::PlatformReferenceKind::Reset) continue;
    if (reference.name.empty()) {
      if (unnamed_reset) continue;
      unnamed_reset = true;
    }
    ok = enable(Kind::Reset, reference.name.view(), PlatformStep::Reset);
  }
  const driver::PlatformReference* core = device_.reference(driver::PlatformReferenceKind::Clock, StringView());
  if (ok && core) ok = enable(Kind::Clock, core->name.view(), PlatformStep::CoreClock);
  const driver::PlatformReference* bus = device_.reference(driver::PlatformReferenceKind::Clock, "bus");
  if (ok && bus && bus != core) ok = enable(Kind::Clock, bus->name.view(), PlatformStep::BusClock);
  const driver::PlatformReference* bus_ace = device_.reference(driver::PlatformReferenceKind::Clock, "bus_ace");
  if (ok && bus_ace && bus_ace != core) ok = enable(Kind::Clock, bus_ace->name.view(), PlatformStep::BusAceClock);
  // 3. The regulator. The document skips it when an OPP table supplies the voltage; this unit does not read OPP tables (status file), so the supply is
  // enabled directly in both cases.
  const driver::PlatformReference* supply = device_.reference(driver::PlatformReferenceKind::Supply, variant_.supply);
  if (ok && supply && !variant_.supply.empty()) ok = enable(Kind::Supply, supply->name.view(), PlatformStep::Supply);
  if (!ok) [[unlikely]] {
    undo_from(0);
    return failed_status_;
  }
  powered_ = true;
  suspended_ = false;
  return driver::ResourceStatus::Ok;
}

void MaliValhallJmPlatformPower::power_down() {
  if (!powered_) return;
  if (resources_) {
    if (suspended_) {
      // The clocks and the supply are off already: take them out of the list without switching them off twice.
      uint32_t kept = 0;
      for (uint32_t i = 0; i < switched_count_; ++i) {
        if (switched_[i].kind == Kind::Clock || switched_[i].kind == Kind::Supply) continue;
        switched_[kept++] = switched_[i];
      }
      switched_count_ = kept;
    }
    undo_from(0);
  }
  switched_count_ = 0;
  powered_ = false;
  suspended_ = false;
}

driver::ResourceStatus MaliValhallJmPlatformPower::suspend() {
  if (!powered_ || suspended_ || !variant_.system_suspend_clocks_off || !resources_) return driver::ResourceStatus::Ok;
  // Reverse order: the supply went on last.
  for (uint32_t i = switched_count_; i-- > 0;) {
    const Switched& entry = switched_[i];
    if (entry.kind == Kind::Supply || entry.kind == Kind::Clock) call_off(entry.kind, entry.name);
  }
  suspended_ = true;
  return driver::ResourceStatus::Ok;
}

driver::ResourceStatus MaliValhallJmPlatformPower::resume() {
  if (!powered_ || !suspended_ || !resources_) return driver::ResourceStatus::Ok;
  // The supply first, then the clocks in their order.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const Kind kind = pass == 0 ? Kind::Supply : Kind::Clock;
    for (uint32_t i = 0; i < switched_count_; ++i) {
      const Switched& entry = switched_[i];
      if (entry.kind != kind) continue;
      const driver::ResourceStatus status = call_on(entry.kind, entry.name);
      if (status != driver::ResourceStatus::Ok) [[unlikely]] {
        failed_step_ = entry.step;
        failed_status_ = status;
        // What came back on goes off again; the device stays suspended, and power_down() takes the rest.
        for (uint32_t j = 0; j < (pass == 0 ? i : switched_count_); ++j) {
          if (switched_[j].kind == Kind::Supply) call_off(Kind::Supply, switched_[j].name);
        }
        for (uint32_t j = 0; pass == 1 && j < i; ++j) {
          if (switched_[j].kind == Kind::Clock) call_off(Kind::Clock, switched_[j].name);
        }
        return status;
      }
    }
  }
  suspended_ = false;
  return driver::ResourceStatus::Ok;
}

}  // namespace hardware::mali_valhall_jm
