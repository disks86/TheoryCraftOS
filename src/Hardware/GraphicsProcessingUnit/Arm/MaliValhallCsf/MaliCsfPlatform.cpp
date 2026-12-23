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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"

namespace hardware::mali_csf {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

const char* soc_name(Soc soc) {
  switch (soc) {
    case Soc::Generic: return "generic";
    case Soc::Rk3588: return "Rockchip RK3588";
    case Soc::Mt8196: return "MediaTek MT8196";
    case Soc::Imx95: return "NXP i.MX95";
  }
  return "unknown";
}

const char* platform_error_name(PlatformError error) {
  switch (error) {
    case PlatformError::None: return "none";
    case PlatformError::NotCompatible: return "not a Mali CSF node";
    case PlatformError::Disabled: return "disabled";
    case PlatformError::NoRegisters: return "no register window";
    case PlatformError::WindowTooSmall: return "register window without doorbells";
    case PlatformError::NoInterrupts: return "job, mmu or gpu interrupt missing";
    case PlatformError::NoCoreClock: return "no core clock";
    case PlatformError::UnnamedPowerDomain: return "an unnamed power domain among several";
    case PlatformError::ShaderPresentMissing: return "nvmem shader-present cell missing";
    case PlatformError::ShaderPresentUnreadable: return "nvmem shader-present cell unreadable";
    case PlatformError::BadShaderPresent: return "bad nvmem shader-present value";
  }
  return "unknown platform error";
}

bool string_list_contains(ConstByteView list, StringView wanted) {
  uint64_t start = 0;
  for (uint64_t i = 0; i < list.size(); ++i) {
    if (list[i] != 0) continue;
    const ConstByteView item = list.subview(start, i - start);
    if (item.size() == wanted.size()) {
      bool same = true;
      for (uint64_t k = 0; k < item.size(); ++k) same &= item[k] == static_cast<uint8_t>(wanted[k]);
      if (same) return true;
    }
    start = i + 1;
  }
  return false;   // (a last string without its NUL is malformed and not taken)
}

namespace {

Soc soc_of(const driver::PlatformDevice& device) {
  if (device.is_compatible(kCompatibleRk3588)) return Soc::Rk3588;
  if (device.is_compatible(kCompatibleMt8196)) return Soc::Mt8196;
  if (device.is_compatible(kCompatibleImx95)) return Soc::Imx95;
  return Soc::Generic;
}

bool any_compatible(const driver::PlatformDevice& device) {
  for (const StringView c : kCompatibles)
    if (device.is_compatible(c)) return true;
  return false;
}

bool bus_property(const driver::IPlatformBus* bus, const driver::PlatformDevice& device, StringView name, ConstByteView* out) {
  return bus && bus->property(device, name, out);
}

// The interrupts by name, or by the binding's order when none is named.
bool find_interrupts(const driver::PlatformDevice& device, PlatformDescription* out) {
  const driver::PlatformInterrupt* job = device.interrupt("job");
  const driver::PlatformInterrupt* mmu = device.interrupt("mmu");
  const driver::PlatformInterrupt* gpu = device.interrupt("gpu");
  if (job && mmu && gpu) {
    out->job = *job;
    out->mmu = *mmu;
    out->gpu = *gpu;
    return true;
  }
  if (device.interrupt_count < 3) return false;
  for (const driver::PlatformInterrupt& i : device.interrupt_view())
    if (!i.name.empty()) return false;   // (named, but not these names)
  out->job = device.interrupts[0];
  out->mmu = device.interrupts[1];
  out->gpu = device.interrupts[2];
  return true;
}

}  // namespace

PlatformError describe_platform(const driver::PlatformDevice& device, const driver::IPlatformBus* bus, ShaderPresentReader reader,
                                PlatformDescription* out) {
  *out = PlatformDescription{};
  if (!any_compatible(device)) [[unlikely]] return PlatformError::NotCompatible;
  if (!device.enabled) [[unlikely]] return PlatformError::Disabled;
  out->soc = soc_of(device);
  if (device.range_count == 0 || device.ranges[0].bytes == 0) [[unlikely]] return PlatformError::NoRegisters;
  out->mmio_base = device.ranges[0].base;
  out->mmio_bytes = device.ranges[0].bytes;
  out->doorbells = doorbell_count(out->mmio_bytes);
  if (out->doorbells == 0) [[unlikely]] return PlatformError::WindowTooSmall;
  if (!find_interrupts(device, out)) [[unlikely]] return PlatformError::NoInterrupts;

  // Clocks: `core` by name, or the node's only clock when it has no name.
  out->core_clock_named = device.reference(PlatformReferenceKind::Clock, "core") != nullptr;
  if (!out->core_clock_named) {
    const driver::PlatformReference* only = device.reference(PlatformReferenceKind::Clock, "");
    if (!only || !only->name.empty() || device.reference_count_of(PlatformReferenceKind::Clock) != 1) [[unlikely]] return PlatformError::NoCoreClock;
  }
  out->stacks_clock = device.reference(PlatformReferenceKind::Clock, "stacks") != nullptr;
  out->coregroup_clock = device.reference(PlatformReferenceKind::Clock, "coregroup") != nullptr;
  out->mali_supply = device.reference(PlatformReferenceKind::Supply, "mali") != nullptr;
  out->sram_supply = device.reference(PlatformReferenceKind::Supply, "sram") != nullptr;

  out->power_domains = device.reference_count_of(PlatformReferenceKind::PowerDomain);
  if (out->power_domains > 1)
    for (const driver::PlatformReference& r : device.reference_view())
      if (r.kind == PlatformReferenceKind::PowerDomain && r.name.empty()) [[unlikely]] return PlatformError::UnnamedPowerDomain;

  ConstByteView property;
  out->dma_coherent = bus_property(bus, device, "dma-coherent", &property);

  // The nvmem cell (4, 16): listed in nvmem-cell-names.
  out->shader_present_cell = bus_property(bus, device, "nvmem-cell-names", &property) && string_list_contains(property, "shader-present");
  if (!out->shader_present_cell) {
    if (out->soc == Soc::Mt8196) [[unlikely]] return PlatformError::ShaderPresentMissing;
    return PlatformError::None;
  }
  uint8_t storage[16] = {};
  uint32_t bytes = 0;
  if (!reader.read || !reader.read(reader.context, device, "shader-present", ByteView(storage, sizeof storage), &bytes)) [[unlikely]]
    return PlatformError::ShaderPresentUnreadable;
  if (bytes == 0 || bytes > 8) [[unlikely]] return PlatformError::BadShaderPresent;
  uint64_t mask = 0;
  for (uint32_t i = 0; i < bytes; ++i) mask |= uint64_t{storage[i]} << (8 * i);
  if (mask == 0) [[unlikely]] return PlatformError::BadShaderPresent;
  out->shader_present = mask;
  return PlatformError::None;
}

// --- Switching.

bool MaliCsfResources::take(ResourceStatus status, uint32_t assumed_bit, const char* step, bool* held) {
  *held = false;
  if (status == ResourceStatus::Ok) {
    *held = true;
    return true;
  }
  if (status == ResourceStatus::Unsupported) {
    assumed_ |= assumed_bit;   // (left as the firmware set it; never switched off by this unit)
    return true;
  }
  failed_step_ = step;
  resource_status_ = status;
  return false;
}

void MaliCsfResources::domains_off(uint32_t count) {
  // Reverse of the node's order; only the ones held.
  uint32_t index = 0;
  uint32_t order[driver::PlatformDevice::kMaxReferences] = {};
  for (uint32_t i = 0; i < device_.reference_count; ++i)
    if (device_.references[i].kind == PlatformReferenceKind::PowerDomain) order[index++] = i;
  for (uint32_t k = count < index ? count : index; k-- > 0;) {
    if ((domains_held_ & (1u << k)) == 0) continue;
    const StringView name = description_.power_domains == 1 ? StringView() : device_.references[order[k]].name.view();
    (void)control_->power_off(device_, name);
  }
  domains_held_ = 0;
}

void MaliCsfResources::supplies_off() {
  if (sram_held_) (void)control_->supply_disable(device_, "sram");
  if (mali_held_) (void)control_->supply_disable(device_, "mali");
  sram_held_ = mali_held_ = false;
}

Status MaliCsfResources::attach() {
  if (attached_) [[unlikely]] return Status::Busy;
  failed_step_ = "";
  resource_status_ = ResourceStatus::Ok;
  assumed_ &= ~(kAssumedPowerDomains | kAssumedMaliSupply | kAssumedSramSupply);
  if (!control_) {
    // (no platform resource control: the firmware left everything on, or the device does not answer and the GPU_ID read refuses it)
    assumed_ |= (description_.power_domains ? kAssumedPowerDomains : 0u) | (description_.mali_supply ? kAssumedMaliSupply : 0u) |
                (description_.sram_supply ? kAssumedSramSupply : 0u);
    attached_ = true;
    return Status::Ok;
  }
  uint32_t index = 0;
  for (const driver::PlatformReference& r : device_.reference_view()) {
    if (r.kind != PlatformReferenceKind::PowerDomain) continue;
    const StringView name = description_.power_domains == 1 ? StringView() : r.name.view();
    bool held = false;
    if (!take(control_->power_on(device_, name), kAssumedPowerDomains, "power domain", &held)) [[unlikely]] {
      domains_off(index);
      return Status::NoPower;
    }
    domains_held_ |= held ? 1u << index : 0u;
    ++index;
  }
  if (description_.mali_supply && !take(control_->supply_enable(device_, "mali"), kAssumedMaliSupply, "mali supply", &mali_held_)) [[unlikely]] {
    domains_off(index);
    return Status::NoPower;
  }
  if (description_.sram_supply && !take(control_->supply_enable(device_, "sram"), kAssumedSramSupply, "sram supply", &sram_held_)) [[unlikely]] {
    supplies_off();
    domains_off(index);
    return Status::NoPower;
  }
  attached_ = true;
  return Status::Ok;
}

void MaliCsfResources::detach() {
  if (!attached_) return;
  clocks_off();
  if (control_) {
    supplies_off();
    domains_off(description_.power_domains);
  }
  attached_ = false;
}

namespace {
struct ClockName {
  StringView name;
  uint32_t assumed_bit;
  const char* step;
};
constexpr ClockName kClocks[3] = {{"core", kAssumedCoreClock, "core clock"},
                                  {"stacks", kAssumedStacksClock, "stacks clock"},
                                  {"coregroup", kAssumedCoregroupClock, "coregroup clock"}};
}  // namespace

void MaliCsfResources::clocks_off_from(uint32_t count) {
  for (uint32_t i = count; i-- > 0;) {
    if (!clock_held_[i]) continue;
    const StringView name = i == 0 && !description_.core_clock_named ? StringView() : kClocks[i].name;
    (void)control_->clock_disable(device_, name);
    clock_held_[i] = false;
  }
}

Status MaliCsfResources::clocks_on() {
  if (!attached_) [[unlikely]] return Status::InvalidArgument;
  if (clocks_on_) return Status::Ok;
  const bool present[3] = {true, description_.stacks_clock, description_.coregroup_clock};
  if (!control_) {
    for (uint32_t i = 0; i < 3; ++i) assumed_ |= present[i] ? kClocks[i].assumed_bit : 0u;
    clocks_on_ = true;
    return Status::Ok;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    if (!present[i]) continue;
    const StringView name = i == 0 && !description_.core_clock_named ? StringView() : kClocks[i].name;
    if (!take(control_->clock_enable(device_, name), kClocks[i].assumed_bit, kClocks[i].step, &clock_held_[i])) [[unlikely]] {
      clocks_off_from(i);
      return Status::NoPower;
    }
  }
  clocks_on_ = true;
  return Status::Ok;
}

void MaliCsfResources::clocks_off() {
  if (!clocks_on_) return;
  if (control_) clocks_off_from(3);   // coregroup, stacks, core (15.2 step 7)
  clocks_on_ = false;
}

}  // namespace hardware::mali_csf
