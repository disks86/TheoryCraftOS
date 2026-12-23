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

// The Ethos-U unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14; docs/Hardware/Arm/EthosU.md 1.2, 4, 7.1).
//
// The binding (1.2): `reg` (one MMIO region: 0x1000 bytes, 0x1400 on the U85 whose PMU lies at +0x1000), `interrupts` (one), `clocks` `core` and
// `apb`, optional `power-domains` (one), optional `sram` (a phandle to an `mmio-sram` node). The generic compatibles `arm,ethos-u65` and
// `arm,ethos-u85` are bound; the SoC ones (`fsl,imx93-npu`, `arm,corstone1000-ethos-u85`) are listed too but carry no behaviour of their own. The
// product is decided from the registers (ID, CONFIG: 1.3), never from the compatible; the compatible only sizes the window before the NPU can be
// read. There is no U55 compatible (1.2): a U55 is found only if a tree names it as one of the others.
//
// Each node is its own device, with its own instance. The clocks and the domain go through DriverServices::resources (a Support unit's); without
// one they are as the firmware left them (EthosUDevice::clocks_assumed()).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUNpu.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::ethos_u {

namespace {

constexpr StringView kCompatible[] = {"arm,ethos-u65", "arm,ethos-u85", "fsl,imx93-npu", "arm,corstone1000-ethos-u85"};

// The window the compatible asks for (4): what can be checked before the NPU answers.
uint64_t window_bytes_for(const driver::PlatformDevice& node) {
  const bool u85 = node.is_compatible("arm,ethos-u85") || node.is_compatible("arm,corstone1000-ethos-u85");
  return register_block_bytes(u85 ? Product::U85 : Product::U65);
}

class EthosUDriver final : public driver::IDriverInstance {
 public:
  explicit EthosUDriver(const driver::DriverBindContext& context)
      : services_(context.services), node_(*context.platform_device), npu_(device_, *context.services.allocator) {}
  ~EthosUDriver() { stop(); }

  const char* name() const override { return "Arm Ethos-U NPU"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
      sram_.release();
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
    sram_.release();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: the NPU did not go quiet for suspend");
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
  bool fail(const char* why, const char* detail = nullptr) {
    status_.clear();
    (void)status_.append(why);
    if (detail) {
      (void)status_.append(": ");
      (void)status_.append(detail);
    }
    return false;
  }

  // The SoC SRAM the `sram` property names (M2, 7.1 step 6). Linux goes on without it when the pool cannot be had; so does this unit, saying why.
  void bind_sram(Product product, const char** why) {
    *why = nullptr;
    driver::PlatformRange pool;
    const MemoryError found = find_sram_pool(*services_.platform, node_, &pool);
    if (found == MemoryError::NoProperty) return;
    if (found != MemoryError::None) [[unlikely]] {
      *why = memory_error_name(found);
      return;
    }
    driver::IRegisterSpace* window = driver::driver_register_space(services_, pool.base, pool.bytes, sram_storage_);
    if (!window) [[unlikely]] {
      *why = "its window could not be mapped";
      return;
    }
    const MemoryError bound = sram_.bind(product, pool.base, pool.bytes, window);
    if (bound != MemoryError::None) [[unlikely]] *why = memory_error_name(bound);
  }

  [[nodiscard]] bool bring_up() {
    // `reg`: the binding has one region (1.2).
    if (node_.range_count == 0) [[unlikely]] return fail("no registers: the node has no reg");
    const driver::PlatformRange& range = node_.ranges[0];
    const uint64_t wanted = window_bytes_for(node_);
    if (range.bytes < wanted) [[unlikely]] return fail("no registers: reg is shorter than the register block");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range.base, range.bytes, register_storage_);
    if (!registers) [[unlikely]] return fail("no registers: the window could not be mapped");

    // (Both generic compatibles are 40-bit masters: the product only decides the reach check of the pool, which is the same for U65 and U85.)
    const char* sram_problem = nullptr;
    bind_sram(window_bytes_for(node_) == register_block_bytes(Product::U85) ? Product::U85 : Product::U65, &sram_problem);

    EthosUDevice::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.registers = registers;
    config.resources = services_.resources;
    config.device = &node_;
    config.interrupts = services_.interrupts;
    config.has_interrupt = node_.interrupt_count != 0;
    if (config.has_interrupt) {
      config.interrupt = node_.interrupts[0].number;
      config.level = node_.interrupts[0].level;
      config.active_high = node_.interrupts[0].active_high;
    }
    config.sram = sram_.present() ? &sram_ : nullptr;
    const EthosUDevice::StartError error = device_.start(config);
    if (error != EthosUDevice::StartError::None) [[unlikely]] {
      switch (error) {
        case EthosUDevice::StartError::NoPower: {
          status_.clear();
          (void)status_.append("no power: ");
          (void)status_.append(device_.failed_step());
          (void)status_.append(": ");
          (void)status_.append(driver::resource_status_name(device_.resource_status()));
          return false;
        }
        case EthosUDevice::StartError::NoDevice: return fail("no device", core_error_name(device_.core_error()));
        case EthosUDevice::StartError::OutOfMemory: return fail("out of memory");
        default: return fail("bad description of the device");
      }
    }
    // The probe line of 1.3, then how it is driven.
    FixedString<128> line;
    describe(device_.identity(), device_.sram_bytes(), device_.pmu_counters(), line);
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(line.c_str());
    (void)status_.append(device_.interrupt_driven() ? ", interrupts" : ", polled");
    if (device_.clocks_assumed()) (void)status_.append(", clocks left to the firmware");
    if (sram_problem) {
      (void)status_.append(", no sram: ");
      (void)status_.append(sram_problem);
    }
    return true;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace register_storage_;
  driver::MmioRegisterSpace sram_storage_;
  EthosUSram sram_;          // (declared before the device, which zeroes it until it has stopped)
  EthosUDevice device_;
  EthosUNpu npu_;
  FixedString<256> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  if (!services.registers && !services.register_spaces) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<EthosUDriver>(*services.allocator, context);
}

}  // namespace

void register_ethos_u(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "ethos-u";
  description.kind = driver::DriverKind::NeuralProcessingUnit;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::ethos_u
