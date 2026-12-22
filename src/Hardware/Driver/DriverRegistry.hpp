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

// How driver units reach the system without editing shared files.
//
// A unit describes what it drives (PCI ids, devicetree "compatible" strings, ACPI hardware ids) and gives a factory, in its own <Unit>Registration.cpp:
//
//   namespace hardware::rknn {
//   void register_rknn(driver::DriverRegistry& registry) {
//     static constexpr StringView kCompatible[] = {"rockchip,rk3588-rknn-core"};
//     driver::DriverDescription description;
//     description.name = "rknn";
//     description.kind = driver::DriverKind::NeuralProcessingUnit;
//     description.compatible = kCompatible;
//     description.create = &create_rknn;
//     (void)registry.add(description);
//   }
//   }
//
// The unit's manifest (Driver.unit) names that function; the build generates the one function that calls every listed unit's
// (register_all_units(), from src/Hardware/Driver/Units.list), so no unit edits a shared source file to be known.
//
// A DriverHost then matches devices to descriptions, builds the instances and keeps them: start_platform_devices() for the devices of a platform bus
// (devicetree, ACPI), bind_pci() for a PCI function (GpuPool calls it for the adapters its own table has no driver for). What an instance offers to the
// layers above is asked through IDriverInstance: a display driver, a probe, a 3D device, a shader backend, a video codec device, an NPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/FirmwareCall.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace graphics {
class IGraphicsDevice;
}
namespace efi {
struct SystemTable;
}

namespace hardware {
class IGraphicsProcessingUnit;
class IGpuProbe;
class INeuralProcessingUnit;
class IVideoCodecDevice;
class IPanelOutput;
namespace gpu {
class IShaderBackend;
}
}  // namespace hardware

namespace hardware::driver {

enum class DriverKind : uint8_t {
  Gpu,                     // display and/or rendering
  NeuralProcessingUnit,
  VideoCodec,
  Display,                 // a display controller on its own (a SoC's display engine without the GPU)
  Support,                 // something other units need (a SoC's clock controller, a power controller): started before the rest
};

// One PCI id pattern: a device matches when (device_id & device_mask) == device, and the class fields match or are 0xFF.
struct PciMatch {
  uint16_t vendor = 0;
  uint16_t device = 0;
  uint16_t device_mask = 0xFFFF;
  uint8_t class_code = 0xFF;
  uint8_t subclass = 0xFF;
  constexpr bool matches(const PciDeviceInfo& info) const {
    return info.vendor_id == vendor && (info.device_id & device_mask) == device && (class_code == 0xFF || info.class_code == class_code) &&
           (subclass == 0xFF || info.subclass == subclass);
  }
};

// Register windows by physical address, already usable. The kernel lends none (a unit maps a range with DriverServices::registers and wraps it in an
// MmioRegisterSpace); a host test lends its device models through this, so that a unit can be driven through the registry as on the machine.
// driver_register_space() below is the one call a unit makes for either case.
class IRegisterSpaceSource {
 public:
  // The window at [physical, physical + bytes), or nullptr if there is none. It lives as long as the source.
  virtual IRegisterSpace* open(uint64_t physical, uint64_t bytes) = 0;

 protected:
  constexpr IRegisterSpaceSource() = default;
  ~IRegisterSpaceSource() = default;
};

// What the system lends every unit. Any pointer may be null where the platform has nothing of the kind: a unit checks what it needs in its factory and
// returns no instance when it is missing.
struct DriverServices {
  allocators::IAllocator* allocator = nullptr;
  IRegisterMapper* registers = nullptr;        // maps MMIO ranges (wrap the pointer in MmioRegisterSpace)
  IRegisterSpaceSource* register_spaces = nullptr;   // windows that need no mapping (host tests); asked before `registers`
  ITimeSource* time = nullptr;
  IInterruptLines* interrupts = nullptr;
  IResourceControl* resources = nullptr;       // clocks, resets, supplies, power domains of the platform (a Support unit may provide it: see DriverHost)
  IFirmwareSource* firmware = nullptr;
  IFirmwareCall* firmware_call = nullptr;      // the conduit into the platform firmware (Arm SMCCC), where there is one
  IPlatformBus* platform = nullptr;            // for looking up the nodes a device refers to (its IOMMU, its power controller)
  const IPciBus* pci = nullptr;
  efi::SystemTable* system_table = nullptr;
};

// The registers at [physical, physical + bytes) for a unit: the lent window if the services have one for the range, else the range mapped through
// DriverServices::registers into `storage` (which the unit keeps for as long as it uses the window). nullptr if neither works.
inline IRegisterSpace* driver_register_space(const DriverServices& services, uint64_t physical, uint64_t bytes, MmioRegisterSpace& storage) {
  if (services.register_spaces) {
    if (IRegisterSpace* lent = services.register_spaces->open(physical, bytes)) return lent;
  }
  MmioRegion region;
  if (!services.registers || !services.registers->map_registers(physical, bytes, &region)) [[unlikely]] return nullptr;
  storage = MmioRegisterSpace(region);
  return &storage;
}

// One device handed to a factory.
struct DriverBindContext {
  DriverServices services;
  const PlatformDevice* platform_device = nullptr;   // set for a platform device (lives as long as the bus does)
  PciDeviceInfo pci_device = {};                     // set for a PCI function (vendor_id 0 otherwise)
  uint32_t match_index = 0;                          // which of the description's patterns matched (index into pci, compatible or hid)
  bool is_pci() const { return platform_device == nullptr; }
};

// A driver for one device, built by a unit's factory. Everything a unit keeps for the device lives in the object.
class IDriverInstance {
 public:
  // The unit's name for the device ("RKNN NPU core 0").
  virtual const char* name() const = 0;
  // What state it is in, for the boot log and the status tools ("running", "no firmware: rockchip/x.bin").
  virtual const char* status() const = 0;
  // First contact and bring-up. False: the device stays untouched (powered down again) and the instance is destroyed.
  [[nodiscard]] virtual bool start() = 0;
  // Quiesces the device and gives back interrupts, power and clocks. Called once before destruction of a started instance.
  virtual void stop() = 0;
  // System sleep and wake. A unit without state to save still stops its device from interrupting. False from resume(): the device is lost.
  [[nodiscard]] virtual bool suspend() { return true; }
  [[nodiscard]] virtual bool resume() { return true; }

  // What the instance offers upward; null for what it is not. Valid from a successful start() until stop().
  virtual IGraphicsProcessingUnit* display() { return nullptr; }          // modes, scanout, cursor (Multi/GpuPool takes it as the adapter's driver)
  virtual IPanelOutput* panel() { return nullptr; }                       // a built-in panel output, for the display mux switch
  virtual IGpuProbe* probe() { return nullptr; }                          // identification and sensors only
  virtual graphics::IGraphicsDevice* graphics_device() { return nullptr; }   // 3D and compute (Graphics/Graphics3D/IGraphicsDevice.hpp)
  virtual gpu::IShaderBackend* shader_backend() { return nullptr; }       // the unit's shader compiler (GraphicsProcessingUnit/Common/ShaderBackend.hpp)
  virtual IVideoCodecDevice* video_codec() { return nullptr; }            // hardware decode / encode (VideoCodec/IVideoCodecDevice.hpp)
  virtual INeuralProcessingUnit* neural_processing_unit() { return nullptr; }
  // For a Support unit: the platform's clocks, resets and power domains, which the host then lends to the units started after it.
  virtual IResourceControl* resource_control() { return nullptr; }

 protected:
  IDriverInstance() = default;
  // Not virtual, like the kernel's other interfaces: the kernel has no operator delete, and UniquePointer destroys the object as the class it was
  // made as (a factory returns UniquePointer<IDriverInstance>::make_as<TheUnitsClass>(allocator, ...)).
  ~IDriverInstance() = default;
};

// Builds the instance for a matched device, or returns null (out of memory, a service it needs is missing, a variant it does not drive).
using DriverFactory = UniquePointer<IDriverInstance> (*)(const DriverBindContext& context);

struct DriverDescription {
  const char* name = "";                       // lower case, the unit's ("rknn", "amd-navi3x")
  DriverKind kind = DriverKind::Gpu;
  ArrayView<const PciMatch> pci;               // static storage: the registry keeps the views
  ArrayView<const StringView> compatible;      // devicetree
  ArrayView<const StringView> hid;             // ACPI _HID / _CID
  DriverFactory create = nullptr;
  // Higher wins when two descriptions match one device (a family driver over a generic probe). Equal: the first registered.
  int8_t priority = 0;
};

// The descriptions of every unit in the image. Filled once at boot by register_all_units(); lookups may come from any thread afterwards (hot-plug), and
// take no lock: an entry is published by the count after it is complete, and entries are never removed.
class DriverRegistry {
 public:
  static constexpr uint32_t kMaxDrivers = 160;

  // False for a description without a factory or patterns, or when the table is full.
  [[nodiscard]] bool add(const DriverDescription& description);
  uint32_t count() const { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE); }
  const DriverDescription* at(uint32_t index) const { return index < count() ? &entries_[index] : nullptr; }
  const DriverDescription* by_name(StringView name) const;

  struct Match {
    const DriverDescription* description = nullptr;
    uint32_t match_index = 0;
    explicit operator bool() const { return description != nullptr; }
  };
  // The best description for the device, skipping the first `skip` candidates in order of preference (so that a caller can fall back to the next one
  // when a factory or start() fails).
  Match match_pci(const PciDeviceInfo& info, uint32_t skip = 0) const;
  Match match_platform(const PlatformDevice& device, uint32_t skip = 0) const;

 private:
  template <class Fits>
  Match best(Fits&& fits, uint32_t skip) const;
  DriverDescription entries_[kMaxDrivers];
  uint32_t count_ = 0;
  kernel::Mutex mutex_;   // writers only
};

// Calls the registration function of every unit built into this image. Generated by the build from src/Hardware/Driver/Units.list and the units'
// manifests (cmake/driver-units.cmake); tests that want particular units call their registration functions directly.
void register_all_units(DriverRegistry& registry);

// Matches devices to units, owns the instances.
class DriverHost {
 public:
  static constexpr uint32_t kMaxInstances = 64;

  DriverHost(const DriverRegistry& registry, const DriverServices& services) : registry_(registry), services_(services) {}
  ~DriverHost() { stop_all(); }
  DriverHost(const DriverHost&) = delete;
  DriverHost& operator=(const DriverHost&) = delete;

  struct Started {
    uint32_t matched = 0;   // devices some unit claims
    uint32_t started = 0;   // of those, the ones whose instance started
  };
  // Starts a unit for every enabled device of the bus that has one: Support units first (the last one that offers a resource_control() becomes
  // services().resources for the others), then the rest in bus order. A device whose best unit fails is offered to the next match.
  Started start_platform_devices(IPlatformBus& bus);
  // Builds and starts the unit for a PCI function. Null when no unit claims it or none could start it.
  IDriverInstance* bind_pci(const PciDeviceInfo& info);

  uint32_t count() const;
  IDriverInstance* instance(uint32_t index);
  // The first started instance that offers an NPU / the n-th video codec device: for the system objects that take them (SystemNeuralProcessingUnit,
  // SystemVideoCodecs).
  INeuralProcessingUnit* neural_processing_unit(uint32_t nth = 0);
  IVideoCodecDevice* video_codec(uint32_t nth = 0);

  // Devices are suspended in reverse order of their start, and resumed in order. resume_all() stops and drops the instances that do not come back;
  // both return how many answered true.
  uint32_t suspend_all();
  uint32_t resume_all();
  void stop_all();

  DriverServices& services() { return services_; }
  const DriverRegistry& registry() const { return registry_; }

 private:
  IDriverInstance* start_one(const DriverRegistry::Match& match, DriverBindContext& context);
  const DriverRegistry& registry_;
  DriverServices services_;
  UniquePointer<IDriverInstance> instances_[kMaxInstances];
  uint32_t count_ = 0;
  mutable kernel::Mutex mutex_;   // the instance table (bind_pci may come from a hot-plug thread)
};

}  // namespace hardware::driver
