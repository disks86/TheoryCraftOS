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

#include "AgxInstance.hpp"
#include "AgxRegisters.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"

namespace hardware::agx {

namespace {

// A bootloader-placed region as memory. The kernel's address space maps RAM one to one (the convention of DmaMemory.hpp), so the region's
// physical address is its address; the binding checked base and size against overflow.
ByteView region_memory(const AgxMemoryRegion& region) { return ByteView(driver::dma_pointer(region.base), region.bytes); }

// A calibration blob: the bytes m1n1 wrote (`debug,<name>-size`). Without that property only the rounded-up region is known, whose padding
// would compare unequal to anything, so nothing is compared.
ConstByteView calibration_blob(const AgxMemoryRegion& region) {
  if (region.used_bytes == 0 || region.used_bytes > region.bytes) return ConstByteView();
  return ConstByteView(driver::dma_pointer(region.base), region.used_bytes);
}

}  // namespace

AgxInstance::AgxInstance(const driver::DriverBindContext& context, const AgxCpu& cpu)
    : services_(context.services), device_node_(context.platform_device), cpu_(cpu), gpu_(*context.services.allocator, *context.services.time, *cpu.tlb) {
  (void)status_.assign("not started");
}

const char* AgxInstance::status() const {
  if (started_ && gpu_.has_crashed()) return "crashed: the GPU firmware stopped (Agx.md 14.3); every submit fails with ENODEV";
  return status_.c_str();
}

bool AgxInstance::fail(const char* what, const char* detail) {
  take_down();
  status_.clear();
  (void)status_.append(what);
  if (detail != nullptr) {
    (void)status_.append(": ");
    (void)status_.append(detail);
  }
  return false;
}

bool AgxInstance::start() {
  if (started_) return true;
  if (!bring_up()) [[unlikely]] return false;
  started_ = true;
  status_.clear();
  (void)status_.append("running: ");
  (void)status_.append(product_.view());
  (void)status_.append(", ");
  (void)status_.append(chip_info(binding_.soc).soc_name);
  (void)status_.append(", firmware ");
  for (uint32_t i = 0; i < 3; ++i) {
    if (i != 0) (void)status_.push_back('.');
    (void)status_.append_uint(binding_.firmware_compat[i]);
  }
  (void)status_.append(binding_.interrupt(AgxMailboxInterrupt::RecvNotEmpty) != nullptr && services_.interrupts != nullptr ? ", interrupts" : ", polled");
  if (gpu_.calibration_mismatch(0) != AgxGpu::kNoMismatch || gpu_.calibration_mismatch(1) != AgxGpu::kNoMismatch) (void)status_.append(", calibration differs from m1n1's");
  return true;
}

bool AgxInstance::bring_up() {
  if (device_node_ == nullptr || services_.platform == nullptr) [[unlikely]] return fail("no platform device");
  // 1. The devicetree, and this device's node in it.
  const ConstByteView blob = driver::uefi_device_tree(services_.system_table);
  if (blob.empty() || !tree_.open(blob)) [[unlikely]] return fail("no devicetree", "the reserved-memory regions and power properties are read from it");
  driver::FdtNode node{};
  if (!find_node(&node)) [[unlikely]] return fail("bad node", "the firmware's devicetree is not the bus's");

  // 2. The binding and the power configuration.
  const char* failure = nullptr;
  const AgxFdtRegionResolver regions(tree_);
  const Status bound = agx_read_binding(*device_node_, *services_.platform, regions, &binding_, &failure);
  if (bound != Status::Ok) [[unlikely]] return fail(bound == Status::NoDevice ? "not prepared by the bootloader" : "bad binding", failure);
  const ChipConfig& chip = chip_config(binding_.soc);
  failure = nullptr;
  if (agx_read_power_config(tree_, node, chip, &power_, &failure) != Status::Ok) [[unlikely]] return fail("bad power properties", failure);

  // 3. The power domain.
  const Status powered = domain_.on(services_.resources, *device_node_, binding_.has_power_domain);
  if (powered != Status::Ok) [[unlikely]] return fail("power domain ps_gfx", status_name(powered));
  domain_on_ = true;

  // 4. The register windows.
  if (!map_windows()) [[unlikely]] return false;

  // 5 and 6. The regions, then the firmware bring-up and the render node.
  AgxGpuResources resources;
  resources.soc = binding_.soc;
  resources.layout = binding_.layout;
  resources.asc = asc_;
  resources.sgx = sgx_;
  resources.handoff = region_memory(binding_.region(AgxRegion::Handoff));
  resources.ttbs = region_memory(binding_.region(AgxRegion::Ttbs));
  resources.ttbs_bus = binding_.region(AgxRegion::Ttbs).base;
  resources.pagetables = region_memory(binding_.region(AgxRegion::PageTables));
  resources.pagetables_bus = binding_.region(AgxRegion::PageTables).base;
  resources.hw_cal_a = calibration_blob(binding_.region(AgxRegion::HwCalA));
  resources.hw_cal_b = calibration_blob(binding_.region(AgxRegion::HwCalB));
  resources.power = &power_;
  resources.lines = services_.interrupts;
  resources.recv_not_empty = services_.interrupts != nullptr ? binding_.interrupt(AgxMailboxInterrupt::RecvNotEmpty) : nullptr;
  device_.emplace(*services_.allocator, gpu_, *cpu_.counter);
  resources.listener = &*device_;
  failure = nullptr;
  const Status started = gpu_.start(resources, &failure);
  if (started != Status::Ok) [[unlikely]] {
    FixedString<96> detail;
    (void)detail.append(failure != nullptr ? failure : "?");
    (void)detail.append(" (");
    (void)detail.append(status_name(started));
    (void)detail.append(")");
    return fail("firmware bring-up failed", detail.c_str());
  }
  if (device_->attach(power_) != Status::Ok) [[unlikely]] return fail("render node", "the event handler could not be set up");
  const GpuIdentity& identity = gpu_.identity();
  if (!product_name(identity.generation, identity.variant, identity.revision_code, &product_)) [[unlikely]] return fail("identity", "no product name");
  return true;
}

bool AgxInstance::find_node(driver::FdtNode* out) const {
  // The one node with the bus device's name (unit address included) and first compatible. Found by search: PlatformDevice does not say
  // where in the blob it came from.
  if (device_node_->compatible_count == 0) [[unlikely]] return false;
  uint32_t matches = 0;
  driver::FdtNode at{};
  uint32_t depth = 0;
  while (tree_.next_node(&at, &depth)) {
    if (tree_.name(at).equals(device_node_->name.view()) && tree_.is_compatible(at, device_node_->compatible[0].view())) {
      *out = at;
      ++matches;
    }
  }
  return matches == 1;
}

bool AgxInstance::map_windows() {
  // 4.2: the mailbox sits at asc + 0x8000, and AgxGpu drives both through the one `asc` window. A board whose mailbox lies elsewhere is
  // not one the document describes.
  const driver::PlatformRange& asc = binding_.asc;
  const driver::PlatformRange& mailbox = binding_.mailbox;
  if (asc.base > UINT64_MAX - reg::kMailboxBase || mailbox.base != asc.base + reg::kMailboxBase) [[unlikely]] return fail("bad binding", "the mailbox is not at asc + 0x8000");
  const uint64_t needed = reg::kMailboxBase + reg::kMailboxBytes;
  const uint64_t asc_bytes = asc.bytes > needed ? asc.bytes : needed;
  asc_ = driver::driver_register_space(services_, asc.base, asc_bytes, asc_storage_);
  if (asc_ == nullptr) [[unlikely]] return fail("asc window", "could not be mapped");
  sgx_ = driver::driver_register_space(services_, binding_.sgx.base, binding_.sgx.bytes, sgx_storage_);
  if (sgx_ == nullptr) [[unlikely]] return fail("sgx window", "could not be mapped");
  return true;
}

void AgxInstance::take_down() {
  if (device_.has_value()) device_->detach();
  (void)gpu_.stop();
  device_.reset();
  asc_ = nullptr;
  sgx_ = nullptr;
  if (domain_on_) domain_.off();
  domain_on_ = false;
  product_.clear();
}

void AgxInstance::stop() {
  if (!started_) return;
  started_ = false;
  take_down();
  (void)status_.assign("stopped");
}

bool AgxInstance::suspend() {
  if (!started_) return true;
  // 15.3: the stop sequence exists, a restart does not; the GPU stays powered and running (Open gaps).
  (void)status_.assign("running: suspend refused (no restart of the GPU firmware is known, Agx.md 15.3)");
  return false;
}

bool AgxInstance::resume() {
  // Nothing was suspended (suspend() refuses): the GPU is as it was, unless its firmware crashed meanwhile.
  return !started_ || !gpu_.has_crashed();
}

}  // namespace hardware::agx
