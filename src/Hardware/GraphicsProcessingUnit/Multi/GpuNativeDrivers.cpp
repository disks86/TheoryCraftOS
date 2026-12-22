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

// The native display drivers a GpuPool can build for a GPU that is not the boot display. Apart from GpuPool.cpp so that what needs no driver code
// (the pool's bookkeeping) can be built and tested without every driver.
#include <new>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdSecondaryGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/GpuContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/IntelSecondaryGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuPool.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaSecondaryGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/QEMU/QemuStdVgaGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/SystemGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/VmwareSvgaGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu.hpp"

namespace hardware {

namespace {

template <class T>
void destroy_driver(GpuNode& node, allocators::IAllocator& allocator) {
  T* gpu = static_cast<T*>(node.gpu);
  gpu->shutdown();
  gpu->~T();
  allocator.deallocate(gpu);
  node.gpu = nullptr;
  node.virtio = nullptr;
  node.vmware = nullptr;
  node.panel = nullptr;
  node.destroy = nullptr;
}

// Builds a T on the adapter; on success `node` has it. Memory comes from the allocator, aligned for T.
template <class T>
T* build_driver(GpuNode& node, const GpuContext& context, allocators::IAllocator& allocator) {
  void* memory = allocator.allocate_aligned(sizeof(T), alignof(T) < 16 ? 16 : alignof(T));
  if (!memory) [[unlikely]] return nullptr;
  T* gpu = new (memory) T(context);
  if (!gpu->initialize()) [[unlikely]] {
    gpu->shutdown();
    gpu->~T();
    allocator.deallocate(memory);
    return nullptr;
  }
  node.gpu = gpu;
  node.destroy = &destroy_driver<T>;
  return gpu;
}

// One row per native driver: does it take this PCI function, and how is it built.
struct DriverRow {
  bool (*matches)(const PciDeviceInfo& device);
  bool (*build)(GpuNode& node, const GpuContext& context, allocators::IAllocator& allocator);
};

const DriverRow kDrivers[] = {
    {[](const PciDeviceInfo& d) { return QemuStdVgaGpu::supports(d.vendor_id, d.device_id); },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) { return build_driver<QemuStdVgaGpu>(n, c, a) != nullptr; }},
    {[](const PciDeviceInfo& d) { return d.vendor_id == VmwareSvgaGpu::kPciVendor && d.device_id == VmwareSvgaGpu::kPciDevice; },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) {
       n.vmware = build_driver<VmwareSvgaGpu>(n, c, a);
       return n.vmware != nullptr;
     }},
    {[](const PciDeviceInfo& d) { return d.vendor_id == VirtioGpu::kPciVendor && d.device_id == VirtioGpu::kPciDeviceId; },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) {
       n.virtio = build_driver<VirtioGpu>(n, c, a);
       return n.virtio != nullptr;
     }},
    // A non-boot NVIDIA GPU: mode setting from scratch (GF119..Pascal, only with TCOS_NVIDIA_NATIVE; otherwise it fails and the probe takes over).
    {[](const PciDeviceInfo& d) { return NvidiaSecondaryGpu::supports(d); },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) {
       NvidiaSecondaryGpu* gpu = build_driver<NvidiaSecondaryGpu>(n, c, a);
       if (gpu) n.panel = gpu->panel_output();   // (the built-in panel of a muxed laptop, for the display switch)
       return gpu != nullptr;
     }},
    // A non-boot AMD Polaris / Vega M GPU (DCE 11.2): POST, apertures and a mode set from scratch (only with TCOS_AMD_NATIVE; otherwise it fails and the probe takes over).
    {[](const PciDeviceInfo& d) { return AmdSecondaryGpu::supports(d); },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) { return build_driver<AmdSecondaryGpu>(n, c, a) != nullptr; }},
    // A non-boot discrete Intel GPU: Arc Alchemist (DG2) display from scratch (only with TCOS_INTEL_DGPU_NATIVE; DG1 and Battlemage are refused, and
    // without the flag it fails too, so the probe takes over).
    {[](const PciDeviceInfo& d) { return IntelSecondaryGpu::supports(d); },
     [](GpuNode& n, const GpuContext& c, allocators::IAllocator& a) { return build_driver<IntelSecondaryGpu>(n, c, a) != nullptr; }},
};
}  // namespace

uint32_t GpuPool::bind(efi::SystemTable* st, const IPciBus& pci, SystemGpu& boot, IRegisterMapper* registers) {
  const int32_t display = manager_.display_index();
  if (display >= 0 && boot.gpu()) adopt(static_cast<uint32_t>(display), boot.gpu(), boot.virtio_gpu(), boot.vmware_gpu());
  return bind_native_drivers(st, pci, registers);
}

uint32_t GpuPool::bind_native_drivers(efi::SystemTable* st, const IPciBus& pci, IRegisterMapper* registers) {
  for (uint32_t i = 0; i < manager_.count(); ++i) {
    GpuNode& n = nodes_[i];
    if (n.gpu || n.unit) continue;
    const GpuContext context{st, &pci, n.adapter.device, &allocator_, registers};
    for (const DriverRow& row : kDrivers) {
      if (!row.matches(n.adapter.device)) continue;
      // The device has to be awake while the driver sets it up, and stays so as long as the driver exists (a driver has no way yet to take
      // its device through a power cycle).
      if (!manager_.acquire(i)) break;
      if (row.build(n, context, allocator_))
        n.leased_for_driver = true;
      else
        manager_.release(i);
      break;
    }
    // No driver of the pool's own took it (none matched, or the one that did could not start): a driver unit may.
    if (!n.gpu && unit_drivers_) (void)bind_unit_driver(i);
  }
  return driver_count();
}

bool GpuPool::bind_unit_driver(uint32_t index) {
  GpuNode& n = nodes_[index];
  // Asked first without touching the GPU: most adapters have no unit, and one that sleeps is not woken for nothing.
  if (!unit_drivers_->registry().match_pci(n.adapter.device)) return false;
  if (!manager_.acquire(index)) return false;
  driver::IDriverInstance* instance = unit_drivers_->bind_pci(n.adapter.device);
  if (!instance) {
    manager_.release(index);
    return false;
  }
  {
    // A probe of the pool's own (bound while the unit could not start yet) gives way; the unit keeps state a power cut would lose.
    kernel::ScopedMutex g(probe_lock_);
    probes_[index] = UniquePointer<IGpuProbe>();
    n.probe = nullptr;
  }
  manager_.allow_cold(index, false);
  // The instance has started the device, with or without a display: the lease stays until the unit is dropped.
  n.unit = instance;
  n.leased_for_driver = true;
  n.gpu = instance->display();
  n.panel = instance->panel();
  if (!n.gpu) n.probe = instance->probe();   // (not in probes_: the pool neither frees nor replaces it)
  return true;
}

uint32_t GpuPool::bind_unit_drivers() {
  uint32_t bound = 0;
  if (!unit_drivers_) return 0;
  for (uint32_t i = 0; i < manager_.count(); ++i) {
    const GpuNode& n = nodes_[i];
    if (!n.gpu && !n.unit) bound += bind_unit_driver(i);
  }
  return bound;
}

void GpuPool::drop_unit_drivers() {
  for (uint32_t i = 0; i < manager_.count(); ++i) {
    GpuNode& n = nodes_[i];
    if (!n.unit) continue;
    n.unit = nullptr;
    n.gpu = nullptr;
    n.panel = nullptr;
    n.probe = nullptr;
    if (n.leased_for_driver) manager_.release(i);
    n.leased_for_driver = false;
  }
  unit_drivers_ = nullptr;
}

}  // namespace hardware
