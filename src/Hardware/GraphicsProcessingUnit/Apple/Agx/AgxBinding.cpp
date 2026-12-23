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

#include "AgxBinding.hpp"
#include "AgxUat.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::agx {

namespace {

// Big-endian cell `index` of a property; false when the property is shorter.
bool cell(ConstByteView value, uint64_t index, uint32_t* out) {
  if (index >= value.size() / 4) return false;
  const ConstByteView c = value.subview(index * 4, 4);
  *out = (uint32_t{c[0]} << 24) | (uint32_t{c[1]} << 16) | (uint32_t{c[2]} << 8) | uint32_t{c[3]};
  return true;
}

// m1n1's `debug,<name>-size`: one cell (two are taken as a 64-bit value).
uint64_t size_cells(ConstByteView value) {
  uint32_t high = 0, low = 0;
  if (value.size() == 4 && cell(value, 0, &low)) return low;
  if (value.size() == 8 && cell(value, 0, &high) && cell(value, 1, &low)) return (uint64_t{high} << 32) | low;
  return 0;
}

bool size_property_name(StringView region, FixedString<48>* out) {
  return out->assign("debug,") && out->append(region) && out->append("-size");
}

// The bytes each region must have at least (the structures the unit lays over them; the calibration and globals regions are only
// compared, so any size will do).
constexpr uint64_t kRegionMinBytes[kRegionCount] = {AgxTtbs::kBytes, uat::kPageBytes, AgxHandoff::kBytes, 0, 0, 0};

}  // namespace

Status AgxFdtRegionResolver::resolve(uint32_t phandle, StringView name, AgxMemoryRegion* out) const {
  *out = AgxMemoryRegion();
  const driver::FdtNode node = tree_.by_phandle(phandle);
  if (!node.valid()) [[unlikely]] return Status::NotFound;
  if (!tree_.enabled(node)) [[unlikely]] return Status::NoDevice;
  (void)name;
  if (!tree_.reg(node, 0, &out->base, &out->bytes)) [[unlikely]] return Status::NotFound;
  return Status::Ok;
}

Status AgxBusRegionResolver::resolve(uint32_t phandle, StringView name, AgxMemoryRegion* out) const {
  *out = AgxMemoryRegion();
  const driver::PlatformDevice* node = bus_.by_phandle(phandle);
  if (!node) [[unlikely]] return Status::NotFound;
  if (!node->enabled) [[unlikely]] return Status::NoDevice;
  if (node->range_count == 0) [[unlikely]] return Status::NotFound;
  (void)name;
  out->base = node->ranges[0].base;
  out->bytes = node->ranges[0].bytes;
  return Status::Ok;
}

Status agx_read_binding(const driver::PlatformDevice& device, const driver::IPlatformBus& bus, const IAgxRegionResolver& regions, AgxBinding* out,
                        const char** failure) {
  *out = AgxBinding();
  *failure = "";
  auto fail = [&](Status status, const char* what) {
    *failure = what;
    return status;
  };

  // The chip, from the compatible list (most specific first).
  StringView compatibles[driver::PlatformDevice::kMaxCompatibles];
  for (uint32_t i = 0; i < device.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) compatibles[i] = device.compatible[i].view();
  if (!chip_for_compatibles(compatibles, device.compatible_count, &out->soc)) [[unlikely]] return fail(Status::NoDevice, "not an AGX compatible");
  out->dma_mask = (uint64_t{1} << chip_config(out->soc).uat_oas) - 1;

  // Register windows.
  const driver::PlatformRange* asc = device.range("asc");
  const driver::PlatformRange* sgx = device.range("sgx");
  if (!asc || asc->bytes < kAscMinBytes) [[unlikely]] return fail(Status::Invalid, "no asc window");
  if (!sgx || sgx->bytes < kSgxMinBytes) [[unlikely]] return fail(Status::Invalid, "no sgx window");
  out->asc = *asc;
  out->sgx = *sgx;

  // The firmware release: apple,firmware-compat (Asahi trees), else apple,firmware-abi (mainline binding), three cells.
  ConstByteView version;
  if (!bus.property(device, "apple,firmware-compat", &version) && !bus.property(device, "apple,firmware-abi", &version)) [[unlikely]]
    return fail(Status::Invalid, "no apple,firmware-abi");
  for (uint32_t i = 0; i < 3; ++i)
    if (!cell(version, i, &out->firmware_compat[i])) [[unlikely]] return fail(Status::Invalid, "short apple,firmware-abi");
  if (select_firmware_layout(out->soc, out->firmware_compat[0], out->firmware_compat[1], out->firmware_compat[2], &out->layout) != Status::Ok) [[unlikely]]
    return fail(Status::NoDevice, "unsupported firmware");

  // The mailbox: the first phandle of mboxes (the v4 mailbox takes no cells).
  ConstByteView mboxes;
  uint32_t mailbox_phandle = 0;
  if (!bus.property(device, "mboxes", &mboxes) || !cell(mboxes, 0, &mailbox_phandle) || mailbox_phandle == 0) [[unlikely]]
    return fail(Status::Invalid, "no mboxes");
  const driver::PlatformDevice* mailbox = bus.by_phandle(mailbox_phandle);
  if (!mailbox) [[unlikely]] return fail(Status::NotFound, "no mailbox node");
  if (!mailbox->enabled) [[unlikely]] return fail(Status::NoDevice, "mailbox disabled");
  if (mailbox->range_count == 0 || mailbox->ranges[0].bytes < kMailboxMinBytes) [[unlikely]] return fail(Status::Invalid, "no mailbox window");
  out->mailbox_device = mailbox;
  out->mailbox = mailbox->ranges[0];
  bool named = false;
  for (const driver::PlatformInterrupt& line : mailbox->interrupt_view()) named |= !line.name.empty();
  for (uint32_t i = 0; i < kMailboxInterruptCount; ++i) {
    const driver::PlatformInterrupt* line = named ? mailbox->interrupt(kMailboxInterruptNames[i]) : (i < mailbox->interrupt_count ? &mailbox->interrupts[i] : nullptr);
    if (line) {
      out->interrupts[i] = *line;
      out->has_interrupt[i] = true;
    }
  }

  // The reserved regions, by name.
  ConstByteView handles, names;
  if (!bus.property(device, "memory-region", &handles) || handles.empty() || handles.size() % 4 != 0) [[unlikely]]
    return fail(Status::Invalid, "no memory-region");
  if (!bus.property(device, "memory-region-names", &names)) [[unlikely]] return fail(Status::Invalid, "no memory-region-names");
  bool found[kRegionCount] = {};
  uint32_t phandles[kRegionCount] = {};
  for (uint32_t index = 0; index < handles.size() / 4; ++index) {
    StringView name;
    if (!driver::FdtReader::string_at(names, index, &name)) [[unlikely]] return fail(Status::Invalid, "memory-region-names too short");
    for (uint32_t r = 0; r < kRegionCount; ++r) {
      if (!name.equals(kRegionNames[r])) continue;
      uint32_t phandle = 0;
      (void)cell(handles, index, &phandle);   // index < the cell count
      // Each region once, each a node of its own.
      if (found[r]) [[unlikely]] return fail(Status::Invalid, "memory-region named twice");
      for (uint32_t other = 0; other < kRegionCount; ++other)
        if (found[other] && phandles[other] == phandle) [[unlikely]] return fail(Status::Invalid, "memory-region listed twice");
      phandles[r] = phandle;
      const Status resolved = regions.resolve(phandle, name, &out->regions[r]);
      if (resolved != Status::Ok) [[unlikely]] return fail(resolved, kRegionNames[r]);
      if (out->regions[r].bytes < kRegionMinBytes[r]) [[unlikely]] return fail(Status::Invalid, kRegionNames[r]);
      // m1n1 writes the exact size of the blob it put there as `debug,<name>-size` on the GPU node.
      FixedString<48> property;
      ConstByteView value;
      if (size_property_name(name, &property) && bus.property(device, property.view(), &value)) out->regions[r].used_bytes = size_cells(value);
      found[r] = true;
    }
  }
  for (uint32_t r = 0; r < kRegionCount; ++r)
    if (!found[r]) [[unlikely]] return fail(Status::Invalid, kRegionNames[r]);
  if ((out->region(AgxRegion::PageTables).base & (uat::kPageBytes - 1)) != 0) [[unlikely]] return fail(Status::Invalid, "pagetables");

  out->has_power_domain = device.reference(driver::PlatformReferenceKind::PowerDomain, "") != nullptr;
  return Status::Ok;
}

Status AgxPowerDomain::on(driver::IResourceControl* resources, const driver::PlatformDevice& device, bool has_domain) {
  resources_ = nullptr;
  device_ = nullptr;
  if (!has_domain || !resources) return Status::Ok;   // left as the bootloader set it
  const driver::ResourceStatus status = resources->power_on(device, "");
  if (status == driver::ResourceStatus::Unsupported) return Status::Ok;   // the same: the platform cannot switch it
  if (status == driver::ResourceStatus::Timeout) [[unlikely]] return Status::TimedOut;
  if (status != driver::ResourceStatus::Ok) [[unlikely]] return Status::Io;
  resources_ = resources;
  device_ = &device;
  return Status::Ok;
}

void AgxPowerDomain::off() {
  if (resources_ && device_) (void)resources_->power_off(*device_, "");
  resources_ = nullptr;
  device_ = nullptr;
}

}  // namespace hardware::agx
