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

#include "Hardware/Driver/FdtPlatformBus.hpp"

namespace hardware::driver {

namespace {
constexpr efi::Guid kDeviceTreeGuid = {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};

bool same_guid(const efi::Guid& a, const efi::Guid& b) {
  bool same = a.a == b.a && a.b == b.b && a.c == b.c;
  for (uint32_t i = 0; i < 8; ++i) same = same && a.d[i] == b.d[i];
  return same;
}

// The one place a firmware pointer becomes a view: the configuration table entry points at a device tree blob in memory the firmware keeps (ACPI
// reclaim or runtime data), byte aligned, at least a header long if it is one at all. The length is not known before the header is read, so the
// first view is exactly the header; the caller widens it to the size the checked header gives.
ConstByteView firmware_bytes(const void* address, uint64_t bytes) { return ConstByteView(static_cast<const uint8_t*>(address), bytes); }

// Copies as much of `text` as fits; true if all of it did.
template <class Text>
bool keep(Text& out, StringView text) {
  if (out.assign(text)) return true;
  out.assign(text.first(out.capacity()));
  return false;
}
}  // namespace

ConstByteView uefi_device_tree(const efi::SystemTable* system_table) {
  if (!system_table || !system_table->configuration_table) return ConstByteView();
  const ArrayView<const efi::ConfigurationTable> tables(system_table->configuration_table, system_table->number_of_table_entries);
  for (const efi::ConfigurationTable& entry : tables) {
    if (!same_guid(entry.vendor_guid, kDeviceTreeGuid) || !entry.vendor_table) continue;
    uint32_t total = 0;
    if (!FdtReader::measure(firmware_bytes(entry.vendor_table, FdtReader::kHeaderBytes), &total)) [[unlikely]] return ConstByteView();
    return firmware_bytes(entry.vendor_table, total);
  }
  return ConstByteView();
}

bool FdtPlatformBus::build(ConstByteView blob) {
  devices_.clear();
  truncated_ = 0;
  if (!tree_.open(blob)) [[unlikely]] return false;
  FdtNode node;
  uint32_t depth = 0;
  while (tree_.next_node(&node, &depth)) {
    if (!tree_.has_property(node, "compatible")) continue;
    PlatformDevice* device = devices_.emplace_back();
    if (!device) [[unlikely]] {
      devices_.clear();
      tree_ = FdtReader();
      return false;
    }
    describe(node, *device);
  }
  // Position among the nodes with the same first compatible, in tree order.
  const ArrayView<PlatformDevice> all = devices_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    uint32_t before = 0;
    for (uint64_t j = 0; j < i; ++j) before += all[j].compatible_count != 0 && all[i].compatible_count != 0 && all[j].compatible[0].equals(all[i].compatible[0]);
    all[i].compatible_index = before;
  }
  return true;
}

void FdtPlatformBus::describe(FdtNode node, PlatformDevice& device) {
  truncated_ += !keep(device.name, tree_.name(node));
  device.node = node.offset;
  device.phandle = tree_.phandle(node);
  device.enabled = tree_.enabled(node);

  ConstByteView value;
  StringView text;
  if (tree_.property(node, "compatible", &value)) {
    for (uint32_t i = 0; FdtReader::string_at(value, i, &text); ++i) {
      if (device.compatible_count == PlatformDevice::kMaxCompatibles) {
        ++truncated_;
        break;
      }
      truncated_ += !keep(device.compatible[device.compatible_count++], text);
    }
  }

  ConstByteView names;
  const bool has_reg_names = tree_.property(node, "reg-names", &names);
  for (uint32_t i = 0, count = tree_.reg_count(node); i < count; ++i) {
    PlatformRange range;
    if (!tree_.reg(node, i, &range.base, &range.bytes)) {
      ++truncated_;   // (a device on a bus that is not memory mapped: an I2C address, a CPU number)
      continue;
    }
    if (device.range_count == PlatformDevice::kMaxRanges) {
      ++truncated_;
      break;
    }
    if (has_reg_names && FdtReader::string_at(names, i, &text)) truncated_ += !keep(range.name, text);
    device.ranges[device.range_count++] = range;
  }

  const bool has_interrupt_names = tree_.property(node, "interrupt-names", &names);
  const bool has_interrupts = tree_.has_property(node, "interrupts") || tree_.has_property(node, "interrupts-extended");
  for (uint32_t i = 0; has_interrupts; ++i) {
    FdtInterrupt decoded;
    if (!tree_.interrupt(node, i, &decoded)) {
      truncated_ += i == 0;   // the property is there and its first entry could not be read
      break;
    }
    if (device.interrupt_count == PlatformDevice::kMaxInterrupts) {
      ++truncated_;
      break;
    }
    PlatformInterrupt& line = device.interrupts[device.interrupt_count++];
    line.number = decoded.number;
    line.level = decoded.level;
    line.active_high = decoded.active_high;
    if (has_interrupt_names && FdtReader::string_at(names, i, &text)) truncated_ += !keep(line.name, text);
  }

  add_references(node, device, PlatformReferenceKind::Clock, "clocks", "clock-names", "#clock-cells");
  add_references(node, device, PlatformReferenceKind::Reset, "resets", "reset-names", "#reset-cells");
  add_references(node, device, PlatformReferenceKind::PowerDomain, "power-domains", "power-domain-names", "#power-domain-cells");
  add_references(node, device, PlatformReferenceKind::Iommu, "iommus", "iommu-names", "#iommu-cells");
  add_references(node, device, PlatformReferenceKind::Interconnect, "interconnects", "interconnect-names", "#interconnect-cells");
  add_references(node, device, PlatformReferenceKind::Phy, "phys", "phy-names", "#phy-cells");
  add_supplies(node, device);
}

// A list of (provider phandle, as many cells as the provider's `cells_property` says). An interconnect path is two such entries (source, destination)
// under one name; both get it.
void FdtPlatformBus::add_references(FdtNode node, PlatformDevice& device, PlatformReferenceKind kind, StringView list, StringView names_property,
                                    StringView cells_property) {
  ConstByteView value, names;
  if (!tree_.property(node, list, &value)) return;
  const bool has_names = tree_.property(node, names_property, &names);
  const uint32_t entries_per_name = kind == PlatformReferenceKind::Interconnect ? 2 : 1;
  uint64_t at = 0;
  for (uint32_t i = 0; at < value.size() / 4; ++i) {
    uint32_t handle = 0, count = 0;
    if (!FdtReader::cell(value, at, &handle)) [[unlikely]] break;
    const FdtNode provider = tree_.by_phandle(handle);
    // Without the provider's cell count the rest of the list cannot be told apart.
    if (!provider.valid() || !tree_.read_u32(provider, cells_property, &count) || count > 16 || count > value.size() / 4 - at - 1) [[unlikely]] {
      ++truncated_;
      break;
    }
    if (device.reference_count == PlatformDevice::kMaxReferences) {
      ++truncated_;
      break;
    }
    PlatformReference& reference = device.references[device.reference_count++];
    reference.kind = kind;
    reference.provider = handle;
    const uint32_t kept = count < 4 ? count : 4;
    truncated_ += kept != count;
    for (uint32_t c = 0; c < kept; ++c)
      if (!FdtReader::cell(value, at + 1 + c, &reference.cells[c])) [[unlikely]] break;
    reference.cell_count = static_cast<uint8_t>(kept);
    StringView text;
    if (has_names && FdtReader::string_at(names, i / entries_per_name, &text)) truncated_ += !keep(reference.name, text);
    at += 1 + uint64_t{count};
  }
}

// Every "<name>-supply" property: one phandle, no cells.
void FdtPlatformBus::add_supplies(FdtNode node, PlatformDevice& device) {
  constexpr StringView kSuffix = "-supply";
  StringView name;
  ConstByteView value;
  for (uint32_t i = 0; tree_.property_at(node, i, &name, &value); ++i) {
    uint32_t handle = 0;
    if (!name.ends_with(kSuffix) || name.size() == kSuffix.size() || value.size() != 4 || !FdtReader::cell(value, 0, &handle)) continue;
    if (device.reference_count == PlatformDevice::kMaxReferences) {
      ++truncated_;
      break;
    }
    PlatformReference& reference = device.references[device.reference_count++];
    reference.kind = PlatformReferenceKind::Supply;
    reference.provider = handle;
    truncated_ += !keep(reference.name, name.without_suffix(kSuffix.size()));
  }
}

const PlatformDevice* FdtPlatformBus::by_phandle(uint32_t phandle) const {
  if (phandle == 0) return nullptr;
  for (const PlatformDevice& device : devices_.view())
    if (device.phandle == phandle) return &device;
  return nullptr;
}

bool FdtPlatformBus::property(const PlatformDevice& device, StringView name, ConstByteView* out) const {
  return device.node != 0 && tree_.property(FdtNode{device.node}, name, out);
}

}  // namespace hardware::driver
