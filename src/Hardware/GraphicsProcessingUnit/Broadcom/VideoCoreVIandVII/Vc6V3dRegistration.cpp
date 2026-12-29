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

// The V3D unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md): the four compatibles of section 1, one instance per node.
//
// start() follows section 7.1: the windows the version needs (hub, core0; sms on 7.1; gca below 4.1; bridge on 3.3/4.1 without `resets`), the
// interrupts (one shared line on BCM2711), then power, clock and reset (section 4):
//   - services.resources lent (a Support unit for the PM block and the firmware clocks): used for the node's references as they are;
//   - otherwise, on BCM2711 and BCM2712, the unit's own Vc6V3dPmPower over the PM node the `power-domains` (or `resets`) reference names, with the
//     V3D clock through the VideoCore mailbox (Vc6V3dFirmwareClock) when the clock reference is `raspberrypi,firmware-clocks` clock 5 and a
//     `brcm,bcm2835-mbox` node is there; without the mailbox the clock is taken as the firmware left it;
//   - otherwise (the set-top-box parts, or no PM node) nothing is switched: the board powers the GPU, and a node with `resets` but no reset
//     controller cannot be reset (a hang then loses the device).
// Then Vc6V3dDevice::start (identification, MMU, invariant state, interrupts). Every failure leaves nothing on: the device undoes its own steps, and
// the instance drops the power object, the mailbox and the windows it took. suspend()/resume() are the device's system sleep (section 15.3).
// On a 4.2 or 7.1 core the instance also offers the 3D device (Vc6V3dGraphicsDevice) as graphics_device(). The 3D interface has float members the
// AArch64 kernel cannot compile, so the AArch64 image offers no graphics_device() (status file, integration request R4).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dFirmwareClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderCompiler.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::vc6_v3d {

namespace {

constexpr StringView kMailboxCompatible = "brcm,bcm2835-mbox";
constexpr StringView kFirmwareClocksCompatible = "raspberrypi,firmware-clocks";
constexpr uint64_t kMailboxWindowBytes = 0x40;   // MAIL0_RD 0x00 .. MAIL1_STA 0x38
constexpr uint64_t kPmMinBytes = 0x114;          // PM_GRAFX at 0x10c (BCM2711)
constexpr uint64_t kPm2712MinBytes = 0x308;      // PM_GRAFX_2712 at 0x304
constexpr uint64_t kAsbMinBytes = 0x24, kRpividAsbMinBytes = 0x10;

const driver::PlatformDevice* first_enabled(const driver::IPlatformBus& bus, StringView compatible) {
  for (uint32_t nth = 0;; ++nth) {
    const driver::PlatformDevice* d = bus.find_compatible(compatible, nth);
    if (!d || d->enabled) return d;
  }
}

const char* chip_name(Vc6V3dSoc soc) {
  switch (soc) {
    case Vc6V3dSoc::Bcm7268: return "Broadcom V3D 3.3 (BCM7268)";
    case Vc6V3dSoc::Bcm7278: return "Broadcom V3D 4.1 (BCM7278)";
    case Vc6V3dSoc::Bcm2711: return "Broadcom V3D 4.2 (BCM2711)";
    case Vc6V3dSoc::Bcm2712: return "Broadcom V3D 7.1 (BCM2712)";
  }
  return "Broadcom V3D";
}

// The mailbox to the VideoCore firmware and the V3D clock on it.
class FirmwareClockLink {
 public:
  // False (nothing kept) when the node names no firmware clock, there is no enabled mailbox node, its window cannot be had, or no message buffer
  // the firmware reaches could be allocated.
  [[nodiscard]] bool open(const driver::DriverServices& services, const driver::PlatformDevice& v3d, Vc6V3dSoc soc) {
    close();
    const driver::PlatformReference* clock = v3d.reference(driver::PlatformReferenceKind::Clock, StringView());
    const driver::PlatformDevice* provider = clock ? services.platform->by_phandle(clock->provider) : nullptr;
    if (!provider || !provider->is_compatible(kFirmwareClocksCompatible) || clock->cell_count < 1) return false;
    const driver::PlatformDevice* node = first_enabled(*services.platform, kMailboxCompatible);
    if (!node || node->range_count == 0 || node->ranges[0].bytes < kMailboxWindowBytes) return false;
    driver::IRegisterSpace* regs = driver::driver_register_space(services, node->ranges[0].base, node->ranges[0].bytes, storage_);
    if (!regs) [[unlikely]] return false;
    // The message buffer at the bus address the firmware sees (BCM2711: the 0xc0000000 alias of the low 1 GiB; BCM2712: unchanged).
    const vc4_display::ChipInfo& chip = vc4_display::chip_info(soc == Vc6V3dSoc::Bcm2712 ? vc4_display::Chip::Bcm2712C0 : vc4_display::Chip::Bcm2711);
    if (!memory_.allocate(*services.allocator, chip)) [[unlikely]] return false;
    port_ = UniquePointer<vc4_display::RegisterMailboxPort>::make(*services.allocator, *regs, *services.time);
    mailbox_ = port_ ? UniquePointer<VcMailbox>::make(*services.allocator, *port_, memory_) : UniquePointer<VcMailbox>();
    clock_ = mailbox_ ? UniquePointer<Vc6V3dFirmwareClock>::make(*services.allocator, *mailbox_, clock->cells[0]) : UniquePointer<Vc6V3dFirmwareClock>();
    if (!clock_) [[unlikely]] {
      close();
      return false;
    }
    return true;
  }
  void close() {
    clock_ = UniquePointer<Vc6V3dFirmwareClock>();
    mailbox_ = UniquePointer<VcMailbox>();
    port_ = UniquePointer<vc4_display::RegisterMailboxPort>();
    memory_.release();
  }
  Vc6V3dFirmwareClock* clock() { return clock_.get(); }

 private:
  driver::MmioRegisterSpace storage_;
  UniquePointer<vc4_display::RegisterMailboxPort> port_;
  vc4_display::DmaMessageMemory memory_;
  UniquePointer<VcMailbox> mailbox_;
  UniquePointer<Vc6V3dFirmwareClock> clock_;
};

class Vc6V3dInstance final : public driver::IDriverInstance {
 public:
  Vc6V3dInstance(const driver::DriverBindContext& context, const Vc6V3dChipInfo& chip)
      : services_(context.services), node_(*context.platform_device), chip_(chip) {
    (void)status_.assign("not started");
  }
  ~Vc6V3dInstance() { stop(); }

  const char* name() const override { return chip_name(chip_.soc); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
      release();
      return false;
    }
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(VC6_V3D_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<Vc6V3dGraphicsDevice>();   // (its buffers go back while the device still runs)
#endif
    device_.stop();
    release();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: jobs did not finish for suspend");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    device_.resume();
    if (device_.lost()) [[unlikely]] {
      (void)status_.assign("lost: a reset did not bring the GPU back");
      return false;
    }
    (void)status_.assign("running: resumed");
    return true;
  }

  // The QPU compiler of the identified core (4.2 or 7.1); none for 3.3 and 4.1, whose encodings the document lacks (status file, item 42).
  gpu::IShaderBackend* shader_backend() override { return started_ ? backend_.get() : nullptr; }
#if defined(VC6_V3D_GRAPHICS_DEVICE)
  // The 3D device over the core (4.2 and 7.1, with the shader compiler); none when it could not be made (no memory).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
  Vc6V3dGraphicsDevice* graphics() { return graphics_.get(); }
#endif

  // For the tests and the integrator's upper layers (the in-kernel API of section 17 sits on it).
  Vc6V3dDevice& device() { return device_; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }
  void release() {
#if defined(VC6_V3D_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<Vc6V3dGraphicsDevice>();
#endif
    backend_ = UniquePointer<Vc6V3dShaderBackend>();
    power_ = UniquePointer<Vc6V3dPmPower>();
    clock_.close();
  }

  [[nodiscard]] driver::IRegisterSpace* window(const driver::PlatformRange* range, driver::MmioRegisterSpace& storage) {
    return range ? driver::driver_register_space(services_, range->base, range->bytes, storage) : nullptr;
  }

  // The unit's own PM power (section 15.1) for the node's power domain and reset. False: status_ says why.
  [[nodiscard]] bool own_power(Vc6V3dDevice::Config& config, const Vc6V3dNodeResources& resources) {
    const driver::PlatformReference* reference = node_.reference(driver::PlatformReferenceKind::PowerDomain, StringView());
    if (!reference) reference = node_.reference(driver::PlatformReferenceKind::Reset, StringView());
    const driver::PlatformDevice* pm = reference ? services_.platform->by_phandle(reference->provider) : nullptr;
    if (!pm || !pm->enabled) [[unlikely]] return fail("no power: the PM block the node refers to is not described");
    const bool bcm2712 = chip_.soc == Vc6V3dSoc::Bcm2712;
    const driver::PlatformRange* pm_range = pm->range("pm");
    if (!pm_range && pm->range_count > 0 && pm->ranges[0].name.empty()) pm_range = &pm->ranges[0];
    if (!pm_range || pm_range->bytes < (bcm2712 ? kPm2712MinBytes : kPmMinBytes)) [[unlikely]] return fail("no power: the PM block's registers are not described");
    Vc6V3dPmPower::Registers registers;
    registers.bcm2712 = bcm2712;
    registers.pm = window(pm_range, pm_storage_);
    if (!registers.pm) [[unlikely]] return fail("no power: the PM block's registers could not be mapped");
    if (!bcm2712) {
      // BCM2711: the ASB block (its identity) and the V3D bridges; both optional in the binding, both needed for the bridge steps.
      const driver::PlatformRange* asb = pm->range("asb");
      const driver::PlatformRange* rpivid = pm->range("rpivid_asb");
      if (asb && asb->bytes >= kAsbMinBytes) registers.asb = window(asb, asb_storage_);
      if (rpivid && rpivid->bytes >= kRpividAsbMinBytes) registers.rpivid_asb = window(rpivid, rpivid_storage_);
      if (rpivid && !registers.rpivid_asb) [[unlikely]] return fail("no power: the V3D bridge registers could not be mapped");
    }
    IVc6V3dClock* clock = nullptr;
    if (resources.has_clock && clock_.open(services_, node_, chip_.soc)) clock = clock_.clock();
    power_ = UniquePointer<Vc6V3dPmPower>::make(*services_.allocator, registers, *services_.time, clock);
    if (!power_) [[unlikely]] return fail("out of memory");
    config.resources = power_.get();
    return true;
  }

  [[nodiscard]] bool bring_up() {
    Vc6V3dNodeResources resources;
    const NodeError node_error = parse_node(node_, chip_, &resources);
    if (node_error != NodeError::None) [[unlikely]] {
      (void)status_.assign("bad node: ");
      (void)status_.append(node_error_name(node_error));
      return false;
    }
    Vc6V3dDevice::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.chip = &chip_;
    config.device = &node_;
    config.hub = window(resources.hub, hub_storage_);
    config.core = window(resources.core, core_storage_);
    config.sms = window(resources.sms, sms_storage_);
    config.gca = window(resources.gca, gca_storage_);
    config.bridge = window(resources.bridge, bridge_storage_);
    if (!config.hub || !config.core || (resources.sms && !config.sms) || (resources.gca && !config.gca) || (resources.bridge && !config.bridge))
        [[unlikely]] {
      return fail("registers could not be mapped");
    }
    // Power, clock and reset (section 4).
    bool switched = false;
    if (services_.resources) {
      config.resources = services_.resources;
      switched = true;
    } else if ((chip_.soc == Vc6V3dSoc::Bcm2711 || chip_.soc == Vc6V3dSoc::Bcm2712) && (resources.has_power_domain || resources.has_reset)) {
      if (!services_.platform) [[unlikely]] return fail("no power: no platform bus to find the PM block on");
      if (!own_power(config, resources)) [[unlikely]] return false;
      switched = true;
    }
    if (switched) {
      config.has_power_domain = resources.has_power_domain;
      config.has_clock = resources.has_clock;
      config.has_reset = resources.has_reset;
    }
    config.interrupts = services_.interrupts;
    if (resources.hub_interrupt) {
      config.has_hub_line = true;
      config.hub_line = resources.hub_interrupt->number;
    }
    if (resources.core_interrupt) {
      config.has_core_line = true;
      config.core_line = resources.core_interrupt->number;
    }
    const Vc6V3dDevice::StartError error = device_.start(config);
    if (error != Vc6V3dDevice::StartError::None) [[unlikely]] {
      (void)status_.assign(Vc6V3dDevice::start_error_name(error));
      if (device_.failed_step()[0]) {
        (void)status_.append(": ");
        (void)status_.append(device_.failed_step());
      }
      if (error == Vc6V3dDevice::StartError::Identity) {
        (void)status_.append(" (");
        (void)status_.append(identity_error_name(device_.identity_error()));
        (void)status_.append(")");
      } else if (error == Vc6V3dDevice::StartError::PowerFailed) {
        (void)status_.append(" (");
        (void)status_.append(driver::resource_status_name(device_.resource_status()));
        if (power_ && power_->failed_step() != Vc6V3dPmPower::Step::None) {
          (void)status_.append(", ");
          (void)status_.append(Vc6V3dPmPower::step_name(power_->failed_step()));
        }
        (void)status_.append(")");
      }
      return false;
    }
    const Vc6V3dIdentity& id = device_.identity();
    const uint32_t qpu_version = id.core_version();
    if (qpu_version == 42 || qpu_version == 71) {
      backend_ = UniquePointer<Vc6V3dShaderBackend>::make(*services_.allocator, *services_.allocator, qpu_version);
      if (!backend_) [[unlikely]] {
        device_.stop();
        return fail("out of memory");
      }
#if defined(VC6_V3D_GRAPHICS_DEVICE)
      // The 3D device; a GPU where it cannot be made (no memory) still runs jobs for the other users.
      graphics_ = UniquePointer<Vc6V3dGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_, *backend_);
      if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<Vc6V3dGraphicsDevice>();
#endif
    }
    status_.clear();
    (void)status_.append("running: V3D ");
    (void)status_.append_uint(id.tver);
    (void)status_.append(".");
    (void)status_.append_uint(id.rev);
    (void)status_.append(".");
    (void)status_.append_uint(id.ip_revision);
    (void)status_.append(", ");
    (void)status_.append_uint(id.qpus());
    (void)status_.append(" QPUs");
    (void)status_.append(device_.interrupt_driven() ? ", interrupts" : ", polled");
    if (!switched) (void)status_.append(", power left to the board");
    else if (device_.clock_assumed()) (void)status_.append(", clock left to the firmware");
    if (resources.has_reset && !switched) (void)status_.append(", no reset controller");
    return true;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  const Vc6V3dChipInfo& chip_;
  driver::MmioRegisterSpace hub_storage_, core_storage_, sms_storage_, gca_storage_, bridge_storage_;
  driver::MmioRegisterSpace pm_storage_, asb_storage_, rpivid_storage_;
  FirmwareClockLink clock_;               // (declared before the power object and the device, which use it until they are gone)
  UniquePointer<Vc6V3dPmPower> power_;
  Vc6V3dDevice device_;
  UniquePointer<Vc6V3dShaderBackend> backend_;
#if defined(VC6_V3D_GRAPHICS_DEVICE)
  UniquePointer<Vc6V3dGraphicsDevice> graphics_;   // (declared after the device and the compiler it uses)
#endif
  FixedString<160> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  if (!services.registers && !services.register_spaces) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  const Vc6V3dChipInfo* chip = chip_for(*context.platform_device);
  if (!chip) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<Vc6V3dInstance>(*services.allocator, context, *chip);
}

}  // namespace

void register_vc6_v3d(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "vc6-v3d";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatibles, sizeof(kCompatibles) / sizeof(kCompatibles[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::vc6_v3d
