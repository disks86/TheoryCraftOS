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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPlatform.hpp"

namespace hardware::mali_bifrost {

namespace {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

constexpr StringView kMediatek3[] = {"core0", "core1", "core2"};
constexpr StringView kMediatek2[] = {"core0", "core1"};
constexpr StringView kMediatek5[] = {"core0", "core1", "core2", "core3", "core4"};

// Section 1, in matching order: the SoC strings before the generic one.
constexpr SocQuirks kQuirks[] = {
    {"amlogic,meson-g12a-mali", nullptr, 0, false, false, false, false, true},
    {"amlogic,meson-gxm-mali", nullptr, 0, false, false, false, false, true},
    {"renesas,r9a08g046-mali", nullptr, 0, false, true, false, false, false},
    {"renesas,r9a09g047-mali", nullptr, 0, false, true, false, false, false},
    {"allwinner,sun50i-h616-mali", nullptr, 0, false, true, false, false, false},
    {"mediatek,mt8183-mali", kMediatek3, 3, true, false, false, false, false},
    {"mediatek,mt8183b-mali", kMediatek3, 3, false, false, true, false, false},
    {"mediatek,mt8186-mali", kMediatek2, 2, false, false, true, false, false},
    {"mediatek,mt8188-mali", kMediatek3, 3, false, false, true, true, false},
    {"mediatek,mt8192-mali", kMediatek5, 5, false, false, true, true, false},
    {"mediatek,mt8370-mali", kMediatek2, 2, false, false, true, true, false},
    {"arm,mali-bifrost", nullptr, 0, false, false, false, false, false},
};
constexpr uint32_t kQuirkCount = sizeof(kQuirks) / sizeof(kQuirks[0]);

constexpr StringView kCompatibles[kQuirkCount] = {
    kQuirks[0].compatible, kQuirks[1].compatible, kQuirks[2].compatible, kQuirks[3].compatible,  kQuirks[4].compatible,  kQuirks[5].compatible,
    kQuirks[6].compatible, kQuirks[7].compatible, kQuirks[8].compatible, kQuirks[9].compatible, kQuirks[10].compatible, kQuirks[11].compatible,
};

// A status the bring-up goes on after: the platform does not know the resource or cannot switch it (it stays as the firmware left it).
constexpr bool tolerated(ResourceStatus status) { return status == ResourceStatus::NotFound || status == ResourceStatus::Unsupported; }

}  // namespace

ArrayView<const StringView> compatibles() { return ArrayView<const StringView>(kCompatibles, kQuirkCount); }

const SocQuirks* soc_quirks(const driver::PlatformDevice& node) {
  // The node's own order says which string is most specific; the table's order breaks no tie (a node names one SoC).
  for (uint32_t i = 0; i < node.compatible_count; ++i) {
    for (const SocQuirks& q : kQuirks)
      if (node.compatible[i].equals(q.compatible)) return &q;
  }
  return nullptr;
}

bool MaliBifrostPlatform::enable(const Step& step, bool* taken) {
  *taken = false;
  if (!resources_) {
    ++left_to_firmware_;
    return true;
  }
  ResourceStatus status = ResourceStatus::Ok;
  switch (step.kind) {
    case Kind::Domain: status = resources_->power_on(node_, step.name); break;
    case Kind::Reset: status = resources_->reset_release(node_, step.name); break;
    case Kind::Clock: status = resources_->clock_enable(node_, step.name); break;
    case Kind::Supply: status = resources_->supply_enable(node_, step.name); break;
  }
  if (status == ResourceStatus::Ok) {
    *taken = true;
    return true;
  }
  if (tolerated(status)) {
    ++left_to_firmware_;
    return true;
  }
  static constexpr const char* kSteps[] = {"power domain", "reset", "clock", "supply"};
  failed_step_ = kSteps[static_cast<uint32_t>(step.kind)];
  failed_status_ = status;
  return false;
}

void MaliBifrostPlatform::disable(const Step& step) {
  if (!resources_) return;
  ResourceStatus status = ResourceStatus::Ok;
  switch (step.kind) {
    case Kind::Domain: status = resources_->power_off(node_, step.name); break;
    case Kind::Reset: status = resources_->reset_assert(node_, step.name); break;
    case Kind::Clock: status = resources_->clock_disable(node_, step.name); break;
    case Kind::Supply: status = resources_->supply_disable(node_, step.name); break;
  }
  (void)status;   // (nothing to do about a resource that does not switch off: the GPU's own domains are already off)
}

bool MaliBifrostPlatform::clocks_enable() {
  if (clocks_enabled_) return true;
  for (uint32_t i = 0; i < clock_count_; ++i) {
    if (!enable(Step{Kind::Clock, clocks_[i]}, &clock_taken_[i])) [[unlikely]] {
      while (i-- > 0)
        if (clock_taken_[i]) disable(Step{Kind::Clock, clocks_[i]});
      return false;
    }
  }
  clocks_enabled_ = true;
  return true;
}

void MaliBifrostPlatform::clocks_disable() {
  if (!clocks_enabled_) return;
  for (uint32_t i = clock_count_; i-- > 0;) {
    if (clock_taken_[i]) disable(Step{Kind::Clock, clocks_[i]});
    clock_taken_[i] = false;
  }
  clocks_enabled_ = false;
}

bool MaliBifrostPlatform::supplies_enable() {
  if (supplies_enabled_) return true;
  for (uint32_t i = 0; i < supply_count_; ++i) {
    if (!enable(Step{Kind::Supply, supplies_[i]}, &supply_taken_[i])) [[unlikely]] {
      while (i-- > 0)
        if (supply_taken_[i]) disable(Step{Kind::Supply, supplies_[i]});
      return false;
    }
  }
  supplies_enabled_ = true;
  return true;
}

void MaliBifrostPlatform::supplies_disable() {
  if (!supplies_enabled_) return;
  for (uint32_t i = supply_count_; i-- > 0;) {
    if (supply_taken_[i]) disable(Step{Kind::Supply, supplies_[i]});
    supply_taken_[i] = false;
  }
  supplies_enabled_ = false;
}

PlatformError MaliBifrostPlatform::bring_up() {
  if (up_) return PlatformError::None;
  failed_step_ = "";
  failed_status_ = ResourceStatus::Ok;
  left_to_firmware_ = 0;
  // What the node references.
  domain_count_ = 0;
  if (quirks_.power_domains) {
    // A named list: the tree's count must match exactly, and every name must be there.
    if (node_.reference_count_of(PlatformReferenceKind::PowerDomain) != quirks_.power_domain_count) [[unlikely]] return PlatformError::PowerDomains;
    for (uint32_t i = 0; i < quirks_.power_domain_count && i < kMaxPowerDomains; ++i) {
      if (!node_.reference(PlatformReferenceKind::PowerDomain, quirks_.power_domains[i])) [[unlikely]] return PlatformError::PowerDomains;
      domains_[domain_count_++] = quirks_.power_domains[i];
    }
  } else if (const driver::PlatformReference* domain = node_.reference(PlatformReferenceKind::PowerDomain, StringView())) {
    domains_[domain_count_++] = domain->name.view();
  }
  const driver::PlatformReference* reset = node_.reference(PlatformReferenceKind::Reset, StringView());
  has_reset_ = reset != nullptr;
  reset_ = has_reset_ ? reset->name.view() : StringView();
  // The core clock (named `core`, else the first), then the optional `bus` and `bus_ace`.
  clock_count_ = 0;
  const driver::PlatformReference* core = node_.reference(PlatformReferenceKind::Clock, "core");
  if (!core) core = node_.reference(PlatformReferenceKind::Clock, StringView());
  if (core) clocks_[clock_count_++] = core->name.view();
  static constexpr StringView kOptionalClocks[] = {"bus", "bus_ace"};
  for (StringView optional : kOptionalClocks)
    if (node_.reference(PlatformReferenceKind::Clock, optional) && (!core || !core->name.view().equals(optional))) clocks_[clock_count_++] = optional;
  supply_count_ = 0;
  supplies_[supply_count_++] = "mali";
  if (quirks_.sram_supply) supplies_[supply_count_++] = "sram";

  // Step 1: the power domains.
  for (uint32_t i = 0; i < domain_count_; ++i) {
    if (!enable(Step{Kind::Domain, domains_[i]}, &domain_taken_[i])) [[unlikely]] {
      while (i-- > 0)
        if (domain_taken_[i]) disable(Step{Kind::Domain, domains_[i]});
      return PlatformError::Failed;
    }
  }
  // Step 2: the reset released.
  reset_taken_ = false;
  bool ok = !has_reset_ || enable(Step{Kind::Reset, reset_}, &reset_taken_);
  // Step 3: the clocks; step 4: the supplies (DVFS is not set up: open gap P10).
  ok = ok && clocks_enable();
  ok = ok && supplies_enable();
  if (!ok) [[unlikely]] {
    clocks_disable();
    if (reset_taken_) disable(Step{Kind::Reset, reset_});
    reset_taken_ = false;
    for (uint32_t i = domain_count_; i-- > 0;)
      if (domain_taken_[i]) disable(Step{Kind::Domain, domains_[i]});
    return PlatformError::Failed;
  }
  up_ = true;
  return PlatformError::None;
}

void MaliBifrostPlatform::tear_down() {
  if (!up_) return;
  supplies_disable();
  clocks_disable();
  if (reset_taken_) disable(Step{Kind::Reset, reset_});
  reset_taken_ = false;
  for (uint32_t i = domain_count_; i-- > 0;) {
    if (domain_taken_[i]) disable(Step{Kind::Domain, domains_[i]});
    domain_taken_[i] = false;
  }
  up_ = false;
}

void MaliBifrostPlatform::runtime_suspend() {
  if (!up_ || !quirks_.runtime_clock_reset) return;
  clocks_disable();
  if (has_reset_ && resources_ && reset_taken_) {
    if (resources_->reset_assert(node_, reset_) == ResourceStatus::Ok) reset_taken_ = false;
  }
}

bool MaliBifrostPlatform::runtime_resume() {
  if (!up_ || !quirks_.runtime_clock_reset) return true;
  if (has_reset_ && resources_) {
    const ResourceStatus status = resources_->reset_release(node_, reset_);
    if (status != ResourceStatus::Ok && !tolerated(status)) [[unlikely]] {
      failed_step_ = "reset";
      failed_status_ = status;
      return false;
    }
    reset_taken_ = status == ResourceStatus::Ok;
  }
  return clocks_enable();
}

void MaliBifrostPlatform::system_suspend() {
  if (!up_ || !quirks_.system_clock_off) return;
  clocks_disable();
  supplies_disable();
}

bool MaliBifrostPlatform::system_resume() {
  if (!up_ || !quirks_.system_clock_off) return true;
  if (!supplies_enable()) [[unlikely]] return false;
  return clocks_enable();
}

bool read_u32_property(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, StringView name, uint32_t* out) {
  ConstByteView value;
  if (!bus.property(node, name, &value) || value.size() != 4) return false;
  *out = uint32_t{value[0]} << 24 | uint32_t{value[1]} << 16 | uint32_t{value[2]} << 8 | value[3];
  return true;
}

void read_node(const driver::IPlatformBus* bus, const driver::PlatformDevice& node, const SocQuirks& quirks, DeviceConfig* config) {
  // The lines by name; a node without interrupt-names has job, mmu and gpu in that order.
  static constexpr StringView kLines[3] = {"job", "mmu", "gpu"};
  LineSetup* lines[3] = {&config->job, &config->mmu, &config->gpu};
  bool any_named = false;
  for (const driver::PlatformInterrupt& line : node.interrupt_view()) any_named |= !line.name.empty();
  for (uint32_t i = 0; i < 3; ++i) {
    const driver::PlatformInterrupt* line = any_named ? node.interrupt(kLines[i]) : (i < node.interrupt_count ? &node.interrupts[i] : nullptr);
    *lines[i] = LineSetup();
    if (!line) continue;
    lines[i]->present = true;
    lines[i]->number = line->number;
    lines[i]->level = line->level;
    lines[i]->active_high = line->active_high;
  }
  config->force_aarch64 = quirks.force_aarch64;
  config->overrides.amlogic_power_override = quirks.amlogic_power_override;
  if (!bus) return;
  ConstByteView flag;
  config->dma_coherent = bus->property(node, "dma-coherent", &flag);
  ConfigOverrides& o = config->overrides;
  o.has_jm = read_u32_property(*bus, node, "quirks_gpu", &o.jm);
  o.has_shader = read_u32_property(*bus, node, "quirks-sc", &o.shader);
  o.has_tiler = read_u32_property(*bus, node, "quirks-tiler", &o.tiler);
  o.has_mmu = read_u32_property(*bus, node, "quirks-mmu", &o.mmu);
  o.has_idvs_group_size = read_u32_property(*bus, node, "idvs-group-size", &o.idvs_group_size);
  if (!o.has_idvs_group_size) o.idvs_group_size = 0xF;
}

}  // namespace hardware::mali_bifrost
