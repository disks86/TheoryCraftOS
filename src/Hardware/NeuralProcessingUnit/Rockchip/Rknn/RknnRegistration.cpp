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

// The RKNN unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md).
//
// The devicetree has one node per NPU core ("rockchip,rk3588-rknn-core", up to three); the unit runs them as one device, since jobs are spread over the
// cores and all cores share one address space. The scheme: the node that is first among the enabled ones on the bus is given the instance that is the
// device, and that instance claims every enabled node with the compatible (it looks them up on DriverServices::platform). Each later node is given a
// light instance, "RKNN NPU core N", which touches nothing, offers nothing, and starts only while the device instance of its bus runs.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/KernelTimeSource.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/Rk3588Power.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnNpu.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::rknn {

namespace {

constexpr StringView kCompatible[] = {"rockchip,rk3588-rknn-core"};
constexpr uint32_t kPowerRanges = 2 + rk3588::kQosBlocks;   // cru, pmu and the QoS blocks: Rk3588NpuPower::ranges()

// The bus whose device instance runs or is starting (one RKNN device per machine: the device instance of a second bus does not start while this one
// runs); what the light instances of the other nodes look at.
const driver::IPlatformBus* g_running_bus = nullptr;

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

class RknnDriver final : public driver::IDriverInstance {
 public:
  explicit RknnDriver(const driver::DriverBindContext& context) : services_(context.services), npu_(device_, *context.services.allocator) {}

  ~RknnDriver() { stop(); }   // (an instance dropped while it runs must not stay the machine's device)

  const char* name() const override { return "Rockchip RKNN NPU"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    // The one device of the machine: taken before anything is touched, given back if the device does not come up.
    const driver::IPlatformBus* nobody = nullptr;
    if (!__atomic_compare_exchange_n(&g_running_bus, &nobody, static_cast<const driver::IPlatformBus*>(services_.platform), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) [[unlikely]] {
      (void)status_.assign("another RKNN device is running");
      return false;
    }
    if (!bring_up()) [[unlikely]] {
      __atomic_store_n(&g_running_bus, static_cast<const driver::IPlatformBus*>(nullptr), __ATOMIC_RELEASE);
      return false;
    }
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
    npu_.shutdown();
    device_.stop();
    power_ = UniquePointer<Rk3588NpuPower>();
    (void)status_.assign("stopped");
    // (Last: a light instance, or the device of another bus, that starts meanwhile finds this one still there.)
    __atomic_store_n(&g_running_bus, static_cast<const driver::IPlatformBus*>(nullptr), __ATOMIC_RELEASE);
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: a core did not go quiet for suspend");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    device_.resume();
    (void)status_.assign("running: resumed");
    return true;
  }

  INeuralProcessingUnit* neural_processing_unit() override { return started_ ? &npu_ : nullptr; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    power_ = UniquePointer<Rk3588NpuPower>();
    return false;
  }

  // Everything start() does once the device is this bus's: the power, the cores from the tree, the device. False: status_ says why, nothing is left on.
  [[nodiscard]] bool bring_up() {
    const driver::IPlatformBus& bus = *services_.platform;
    RknnDevice::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    // The platform's clocks, resets and power domains: a Support unit's, or this unit's own for the RK3588 (docs/Hardware/Rockchip/RknnNpu.md 15).
    config.resources = services_.resources;
    if (!config.resources) {
      driver::IRegisterSpace* power_spaces[kPowerRanges] = {};
      const ArrayView<const Rk3588NpuPower::Range> ranges = Rk3588NpuPower::ranges();
      for (uint32_t i = 0; i < kPowerRanges && i < ranges.size(); ++i) power_spaces[i] = driver::driver_register_space(services_, ranges[i].base, ranges[i].bytes, power_storage_[i]);
      if (!power_spaces[0] || !power_spaces[1]) [[unlikely]] return fail("no power: the clock and power controller registers could not be mapped");
      const Rk3588NpuPower::Registers registers{*power_spaces[0], *power_spaces[1], {power_spaces[2], power_spaces[3], power_spaces[4], power_spaces[5], power_spaces[6]}};
      power_ = UniquePointer<Rk3588NpuPower>::make(*services_.allocator, registers, *services_.time, services_.firmware_call, nullptr);
      if (!power_) [[unlikely]] return fail("out of memory");
      config.resources = power_.get();
    }
    uint32_t skipped = 0;
    for (uint32_t nth = 0; config.core_count < kMaxCores; ++nth) {
      const driver::PlatformDevice* node = bus.find_compatible(kCompatible[0], nth);
      if (!node) break;
      if (!node->enabled) continue;
      RknnDevice::CoreSetup& setup = config.cores[config.core_count];
      if (!describe_core(bus, *node, config.core_count, &setup)) {
        ++skipped;
        continue;
      }
      ++config.core_count;
    }
    if (config.core_count == 0) [[unlikely]] return fail(skipped ? "no core: the registers of a core or of its IOMMU are not described or could not be mapped" : "no core enabled");
    const RknnDevice::StartError error = device_.start(config);
    if (error != RknnDevice::StartError::None) [[unlikely]] {
      if (error == RknnDevice::StartError::NoCore) {
        // Why the first core did not come up stands for the others.
        status_.clear();
        (void)status_.append("no core answers: ");
        (void)status_.append(core_error_name(device_.core_error(0)));
        if (device_.core_error(0) == CoreError::NoPower) {
          (void)status_.append(" (");
          (void)status_.append(device_.core_failed_step(0));
          (void)status_.append(": ");
          (void)status_.append(driver::resource_status_name(device_.core_resource_status(0)));
          (void)status_.append(")");
        }
      } else {
        (void)status_.assign(error == RknnDevice::StartError::OutOfMemory ? "out of memory" : "bad description of the cores");
      }
      power_ = UniquePointer<Rk3588NpuPower>();
      return false;
    }
    uint32_t polled = 0;
    for (uint32_t i = 0; i < device_.core_count(); ++i) polled += device_.core_error(i) == CoreError::None && !device_.interrupt_driven(i);
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append_uint(device_.working_cores());
    (void)status_.append(" of ");
    (void)status_.append_uint(device_.core_count() + skipped);
    (void)status_.append(" cores, version ");
    for (uint32_t i = 0; i < device_.core_count(); ++i) {
      if (device_.core_error(i) != CoreError::None) continue;
      append_hex(status_, device_.version(i));
      break;
    }
    (void)status_.append(polled == 0 ? ", interrupts" : polled == device_.working_cores() ? ", polled" : ", some cores polled");
    if (device_.npu_clock_assumed()) (void)status_.append(", npu clock left to the firmware");
    return true;
  }

  // One core's windows, its IOMMU's and its interrupt. `slot` picks the storage for mapped windows.
  [[nodiscard]] bool describe_core(const driver::IPlatformBus& bus, const driver::PlatformDevice& node, uint32_t slot, RknnDevice::CoreSetup* setup) {
    static constexpr StringView kWindows[3] = {"pc", "cna", "core"};
    driver::IRegisterSpace* windows[3] = {};
    for (uint32_t i = 0; i < 3; ++i) {
      // By name; a tree without reg-names has them in this order.
      const driver::PlatformRange* range = node.range(kWindows[i]);
      if (!range && node.range_count >= 3 && node.ranges[i].name.empty()) range = &node.ranges[i];
      if (!range || range->bytes < 0x1000) [[unlikely]] return false;
      windows[i] = driver::driver_register_space(services_, range->base, range->bytes, core_storage_[slot][i]);
      if (!windows[i]) [[unlikely]] return false;
    }
    setup->core.pc = windows[0];
    setup->core.cna = windows[1];
    setup->core.core = windows[2];
    // The IOMMU is a node of its own, which the core's `iommus` names; core 0's has two register ranges (docs 4.1).
    const driver::PlatformReference* reference = node.reference(driver::PlatformReferenceKind::Iommu, StringView());
    const driver::PlatformDevice* iommu = reference ? bus.by_phandle(reference->provider) : nullptr;
    if (!iommu || !iommu->enabled || iommu->range_count == 0 || iommu->range_count > RknnIommu::kMaxInstances) [[unlikely]] return false;
    for (uint32_t i = 0; i < iommu->range_count; ++i) {
      setup->core.iommu[i] = driver::driver_register_space(services_, iommu->ranges[i].base, iommu->ranges[i].bytes, iommu_storage_[slot][i]);
      if (!setup->core.iommu[i]) [[unlikely]] return false;
    }
    setup->core.iommu_count = iommu->range_count;
    setup->core.device = &node;
    setup->core.index = node.compatible_index;
    if (setup->core.index >= kMaxCores) [[unlikely]] return false;
    setup->has_interrupt = node.interrupt_count != 0;
    if (setup->has_interrupt) {
      setup->interrupt = node.interrupts[0].number;
      setup->level = node.interrupts[0].level;
      setup->active_high = node.interrupts[0].active_high;
    }
    return true;
  }

  driver::DriverServices services_;
  driver::MmioRegisterSpace core_storage_[kMaxCores][3];
  driver::MmioRegisterSpace iommu_storage_[kMaxCores][RknnIommu::kMaxInstances];
  driver::MmioRegisterSpace power_storage_[kPowerRanges];
  UniquePointer<Rk3588NpuPower> power_;   // (declared before the device, which uses it until it has stopped)
  RknnDevice device_;
  RknnNpu npu_;
  FixedString<160> status_;
  bool started_ = false;
};

// A core node other than the first: part of the device above.
class RknnCoreNode final : public driver::IDriverInstance {
 public:
  explicit RknnCoreNode(const driver::DriverBindContext& context) : bus_(context.services.platform) {
    (void)name_.append("RKNN NPU core ");
    (void)name_.append_uint(context.platform_device->compatible_index);
    (void)status_.append("core ");
    (void)status_.append_uint(context.platform_device->compatible_index);
    (void)status_.append(" of rknn");
  }
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  // (False when the device did not start: then this node is not in use either.)
  bool start() override { return __atomic_load_n(&g_running_bus, __ATOMIC_ACQUIRE) == bus_; }
  void stop() override {}

 private:
  const driver::IPlatformBus* bus_;
  FixedString<32> name_;
  FixedString<32> status_;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  // The first enabled core node of the bus is the device.
  const driver::PlatformDevice* first = nullptr;
  for (uint32_t nth = 0; !first; ++nth) {
    const driver::PlatformDevice* node = services.platform->find_compatible(kCompatible[0], nth);
    if (!node) break;
    if (node->enabled) first = node;
  }
  if (first == context.platform_device) return UniquePointer<driver::IDriverInstance>::make_as<RknnDriver>(*services.allocator, context);
  return UniquePointer<driver::IDriverInstance>::make_as<RknnCoreNode>(*services.allocator, context);
}

}  // namespace

void register_rknn(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "rknn";
  description.kind = driver::DriverKind::NeuralProcessingUnit;
  description.compatible = ArrayView<const StringView>(kCompatible, 1);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::rknn
