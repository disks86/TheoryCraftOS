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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"

namespace hardware::vc4_v3d {

namespace {

using driver::PlatformDevice;
using driver::PlatformReferenceKind;

constexpr StringView kCompatible[] = {kCompatibleBcm2835, kCompatibleCygnus};
// The SoCs whose V3D is a 2.x, as the root node names them (section 1).
constexpr StringView kSocCompatible[] = {"brcm,bcm2835", "brcm,bcm2836", "brcm,bcm2837"};

const PlatformDevice* first_enabled(const driver::IPlatformBus& bus, StringView compatible) {
  for (uint32_t nth = 0;; ++nth) {
    const PlatformDevice* node = bus.find_compatible(compatible, nth);
    if (!node) return nullptr;
    if (node->enabled) return node;
  }
}

// A window of a provider node by its name, else by its position (a node without reg-names).
const driver::PlatformRange* range_of(const PlatformDevice& node, StringView name, uint32_t index) {
  if (const driver::PlatformRange* named = node.range(name)) return named;
  if (index < node.range_count && node.ranges[index].name.empty()) return &node.ranges[index];
  return nullptr;
}

StringView reference_name(const PlatformDevice& node, PlatformReferenceKind kind) {
  const driver::PlatformReference* reference = node.reference(kind, StringView());
  return reference ? reference->name.view() : StringView();
}

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]]
    return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<Vc4V3dInstance>(*services.allocator, context);
}

}  // namespace

void register_vc4_v3d(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "vc4-v3d";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, 2);
  description.create = &create;
  (void)registry.add(description);
}

Vc4V3dInstance::Vc4V3dInstance(const driver::DriverBindContext& context) : services_(context.services), node_(context.platform_device) {
  (void)status_.assign("not started");
}

bool Vc4V3dInstance::start() {
  if (started_) return true;
  if (!bring_up()) [[unlikely]] {
    release_power();
    path_ = PowerPath::None;
    return false;
  }
  started_ = true;
#if defined(VC4_V3D_GRAPHICS_DEVICE)
  graphics_ = UniquePointer<Vc4V3dGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
  if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<Vc4V3dGraphicsDevice>();
#endif
  return true;
}

void Vc4V3dInstance::stop() {
  if (!started_) return;
  started_ = false;
#if defined(VC4_V3D_GRAPHICS_DEVICE)
  graphics_ = UniquePointer<Vc4V3dGraphicsDevice>();   // (its images and shader buffers go back to the device first)
#endif
  device_.stop();
  release_power();
  path_ = PowerPath::None;
  (void)status_.assign("stopped");
}

bool Vc4V3dInstance::suspend() {
  if (!started_) return true;
  const bool quiet = device_.suspend();
  (void)status_.assign(quiet ? "suspended" : "running: the jobs did not drain for suspend");
  return quiet;
}

bool Vc4V3dInstance::resume() {
  if (!started_) return true;
  device_.resume();
  (void)status_.assign("running: resumed");
  return true;
}

bool Vc4V3dInstance::fail(const char* why, const char* detail) {
  status_.clear();
  (void)status_.append(why);
  if (detail) {
    (void)status_.append(": ");
    (void)status_.append(detail);
  }
  return false;
}

void Vc4V3dInstance::release_power() {
  power_.reset();
  pm_.reset();
  firmware_.reset();
  mailbox_.reset();
  port_.reset();
  message_.release();
}

void Vc4V3dInstance::open_mailbox(vc4_display::Chip chip) {
  const PlatformDevice* node = first_enabled(*services_.platform, kMailboxCompatible);
  if (!node || node->range_count == 0 || node->ranges[0].bytes < kMailboxWindowBytes) return;
  driver::IRegisterSpace* regs = driver::driver_register_space(services_, node->ranges[0].base, node->ranges[0].bytes, mailbox_storage_);
  if (!regs) [[unlikely]] return;
  // The property buffer at the bus address the firmware sees it at (section 4, the SoC's DMA window).
  if (!message_.allocate(*services_.allocator, vc4_display::chip_info(chip))) [[unlikely]] return;
  allocators::IAllocator& allocator = *services_.allocator;
  port_ = UniquePointer<vc4_display::RegisterMailboxPort>::make(allocator, *regs, *services_.time);
  if (port_) mailbox_ = UniquePointer<VcMailbox>::make(allocator, *port_, message_);
  if (mailbox_) firmware_ = UniquePointer<Vc4V3dFirmware>::make(allocator, *mailbox_);
  if (!firmware_) [[unlikely]] {
    mailbox_.reset();
    port_.reset();
    message_.release();
  }
}

void Vc4V3dInstance::open_pm_block(const PlatformDevice& node) {
  // The PM block is the provider of the V3D reset (`<&pm BCM2835_RESET_V3D>`), and of the power domain on trees without the firmware power driver.
  const driver::PlatformReference* reference = node.reference(PlatformReferenceKind::Reset, StringView());
  if (!reference) reference = node.reference(PlatformReferenceKind::PowerDomain, StringView());
  const PlatformDevice* pm_node = reference ? services_.platform->by_phandle(reference->provider) : nullptr;
  if (!pm_node || !pm_node->enabled) return;
  const driver::PlatformRange* pm_range = range_of(*pm_node, "pm", 0);
  const driver::PlatformRange* asb_range = range_of(*pm_node, "asb", 1);
  if (!pm_range || !asb_range || pm_range->bytes < Vc4V3dPmBlock::kPmWindowBytes || asb_range->bytes < Vc4V3dPmBlock::kAsbWindowBytes) return;
  driver::IRegisterSpace* pm = driver::driver_register_space(services_, pm_range->base, pm_range->bytes, pm_storage_);
  driver::IRegisterSpace* asb = pm ? driver::driver_register_space(services_, asb_range->base, asb_range->bytes, asb_storage_) : nullptr;
  if (!asb) [[unlikely]] return;
  pm_ = UniquePointer<Vc4V3dPmBlock>::make(*services_.allocator, *pm, *asb, *services_.time);
  // BRDG_ID says the bridges are where the tree says (section 15); a provider that is something else is not touched further.
  if (pm_ && !pm_->bridge_present()) pm_.reset();
}

bool Vc4V3dInstance::bring_up() {
  const PlatformDevice& node = *node_;
  const driver::IPlatformBus& bus = *services_.platform;
  allocators::IAllocator& allocator = *services_.allocator;

  // Section 1: the variant from the node.
  Optional<Variant> variant;
  for (uint32_t i = 0; i < node.compatible_count && !variant; ++i) variant = variant_from_compatible(node.compatible[i].view());
  if (!variant) [[unlikely]] return fail("not a V3D 2.x node");

  // Step 1: the register block.
  const driver::PlatformRange* range = node.range_count ? &node.ranges[0] : nullptr;
  if (!range || range->bytes < kRegisterWindowBytes) [[unlikely]] return fail("no register block in the node");
  driver::IRegisterSpace* v3d = driver::driver_register_space(services_, range->base, kRegisterWindowBytes, v3d_storage_);
  if (!v3d) [[unlikely]] return fail("the register block could not be mapped");

  // Step 2: the SoC's DMA window (section 4).
  vc4_display::Chip chip = vc4_display::Chip::Cygnus;
  if (*variant == Variant::Bcm283x) {
    chip = vc4_display::Chip::Bcm2837;
    for (const StringView& soc : kSocCompatible) {
      if (!bus.find_compatible(soc)) continue;
      const Optional<vc4_display::Chip> found = vc4_display::chip_from_soc_compatible(soc);
      if (found) chip = *found;
      break;
    }
  }
  const Optional<DmaWindow> window = dma_window(chip);
  if (!window) [[unlikely]] return fail("no DMA window for this SoC");
  window_ = *window;

  // Step 3: power, clock and reset.
  Vc4V3dDevice::Config config;
  config.allocator = &allocator;
  config.time = services_.time;
  config.registers = v3d;
  config.window = window_;
  config.device = &node;
  config.expected_version = expected_version(*variant);
  const bool tree_domain = node.reference(PlatformReferenceKind::PowerDomain, StringView()) != nullptr;
  const bool tree_clock = node.reference(PlatformReferenceKind::Clock, StringView()) != nullptr;
  const bool tree_reset = node.reference(PlatformReferenceKind::Reset, StringView()) != nullptr;
  if (services_.resources) {
    path_ = PowerPath::Platform;
    config.resources = services_.resources;
    config.has_power_domain = tree_domain;
    config.has_clock = tree_clock;
    config.has_reset = tree_reset;
    config.power_domain = reference_name(node, PlatformReferenceKind::PowerDomain);
    config.clock = reference_name(node, PlatformReferenceKind::Clock);
    config.reset = reference_name(node, PlatformReferenceKind::Reset);
  } else if (*variant == Variant::Bcm283x) {
    open_mailbox(chip);
    open_pm_block(node);
    if (firmware_ || pm_) {
      Vc4V3dPower::Parts parts;
      parts.firmware = firmware_.get();
      parts.pm = pm_.get();
      power_ = UniquePointer<Vc4V3dPower>::make(allocator, parts);
      if (!power_) [[unlikely]] return fail("out of memory");
      path_ = PowerPath::Unit;
      config.resources = power_.get();
      // The unit's resource control knows one of each, by the empty name. The PM sequences pulse the firmware clock, so the reset needs both.
      config.has_power_domain = tree_domain;
      config.has_clock = tree_clock && firmware_;
      config.has_reset = tree_reset && pm_ && firmware_;
    } else {
      path_ = PowerPath::Untouched;
    }
  } else {
    path_ = PowerPath::Untouched;   // Cygnus: its clock (mipipll channel 2) is the platform's
  }

  // The interrupt (section 4): the first of the node; without it, or if it cannot be attached, the device polls.
  config.interrupts = services_.interrupts;
  config.has_interrupt = node.interrupt_count != 0 && services_.interrupts != nullptr;
  if (config.has_interrupt) {
    config.interrupt = node.interrupts[0].number;
    config.level = node.interrupts[0].level;
    config.active_high = node.interrupts[0].active_high;
  }

  // Step 4.
  const Vc4V3dDevice::StartError error = device_.start(config);
  if (error != Vc4V3dDevice::StartError::None) [[unlikely]] {
    if (error == Vc4V3dDevice::StartError::WrongIdent)
      return fail(config.expected_version == 26 ? "the block does not identify as V3D 2.6" : "the block does not identify as V3D 2.1");
    if (error == Vc4V3dDevice::StartError::NoPower) {
      if (path_ == PowerPath::Unit)
        return fail("no power", firmware_ ? "the firmware or the PM block did not switch the V3D domain or clock on" : "the PM block needs the firmware's V3D clock");
      return fail("no power", "the platform did not switch the power domain or the clock on");
    }
    return fail("start failed", Vc4V3dDevice::start_error_name(error));
  }

  const Identity& id = device_.identity();
  status_.clear();
  (void)status_.append("running: V3D ");
  (void)status_.append_uint(id.technology);
  (void)status_.append(".");
  (void)status_.append_uint(id.revision);
  (void)status_.append(", ");
  (void)status_.append_uint(id.slices);
  (void)status_.append(" slices of ");
  (void)status_.append_uint(id.qpus_per_slice);
  (void)status_.append(" QPUs, ");
  (void)status_.append(device_.interrupt_driven() ? "interrupts" : "polled");
  switch (path_) {
    case PowerPath::Platform: (void)status_.append(", power by the platform"); break;
    case PowerPath::Unit:
      (void)status_.append(power_->domain_path() == Vc4V3dPower::DomainPath::Firmware ? ", power by the firmware"
                           : power_->domain_path() == Vc4V3dPower::DomainPath::PmBlock ? ", power by the PM block"
                                                                                        : ", power domain left on");
      break;
    default: (void)status_.append(", power left as the firmware set it"); break;
  }
  if (device_.clock_assumed()) (void)status_.append(", clock left to the firmware");
  if (!config.has_reset) (void)status_.append(", no reset line (a hang is not reset)");
  return true;
}

}  // namespace hardware::vc4_v3d
