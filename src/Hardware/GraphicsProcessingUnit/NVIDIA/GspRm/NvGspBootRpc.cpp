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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBootRpc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

// Writes acpiMethodData. Its parts have the same layout in both versions and sit at the same offsets up to the mux data; 570.144's mux data
// adds a third table and is left empty (7.6), which moves the caps data: `caps_offset` is the version's.
namespace A5 = r535::ACPI_METHOD_DATA;
namespace A7 = r570::ACPI_METHOD_DATA;
namespace Dod = r535::DOD_METHOD_DATA;
namespace Jt = r535::JT_METHOD_DATA;
namespace Mux = r535::MUX_METHOD_DATA;
namespace MuxElement = r535::MUX_METHOD_DATA_ELEMENT;
namespace Caps = r535::CAPS_METHOD_DATA;
static_assert(A5::kBValid == A7::kBValid && A5::kDodMethodData == A7::kDodMethodData && A5::kJtMethodData == A7::kJtMethodData &&
              A5::kMuxMethodData == A7::kMuxMethodData);
static_assert(Dod::kBytes == r570::DOD_METHOD_DATA::kBytes && Jt::kBytes == r570::JT_METHOD_DATA::kBytes &&
              Caps::kBytes == r570::CAPS_METHOD_DATA::kBytes && MuxElement::kBytes == r570::MUX_METHOD_DATA_ELEMENT::kBytes);

void put_acpi(ByteView acpi, const NvGspAcpiData& data, bool with_mux, uint32_t caps_offset) {
  put8(acpi, A5::kBValid, 1);   // the host gathered the data (each method's own status says whether it exists)
  const ByteView dod = acpi.subview(A5::kDodMethodData, Dod::kBytes);
  put32(dod, Dod::kStatus, data.dod.status);
  put32(dod, Dod::kAcpiIdListLen, data.dod.count * 4);   // a length in bytes (RM divides it by 4)
  for (uint32_t i = 0; i < data.dod.count; ++i) put32(dod, Dod::kAcpiIdList + 4 * i, data.dod.ids[i]);
  const ByteView jt = acpi.subview(A5::kJtMethodData, Jt::kBytes);
  put32(jt, Jt::kStatus, data.jt.status);
  put32(jt, Jt::kJtCaps, data.jt.caps);
  put16(jt, Jt::kJtRevId, data.jt.revision);
  put8(jt, Jt::kBSBIOSCaps, data.jt.sbios_caps ? 1 : 0);
  if (with_mux) {
    const ByteView mux = acpi.subview(A5::kMuxMethodData, Mux::kBytes);
    put32(mux, Mux::kTableLen, data.mux.count);
    for (uint32_t i = 0; i < data.mux.count; ++i) {
      const NvGspAcpiData::MuxEntry& entry = data.mux.entries[i];
      const ByteView mode = mux.subview(Mux::kAcpiIdMuxModeTable + uint64_t{i} * MuxElement::kBytes, MuxElement::kBytes);
      put32(mode, MuxElement::kAcpiId, entry.acpi_id);
      put32(mode, MuxElement::kMode, entry.mode);
      put32(mode, MuxElement::kStatus, entry.mode_status);
      const ByteView part = mux.subview(Mux::kAcpiIdMuxPartTable + uint64_t{i} * MuxElement::kBytes, MuxElement::kBytes);
      put32(part, MuxElement::kAcpiId, entry.acpi_id);
      put32(part, MuxElement::kMode, entry.part);
      put32(part, MuxElement::kStatus, entry.part_status);
    }
  }
  const ByteView caps = acpi.subview(caps_offset, Caps::kBytes);
  put32(caps, Caps::kStatus, data.caps.status);
  put32(caps, Caps::kOptimusCaps, data.caps.optimus_caps);
}

bool valid_name(StringView name) {
  if (name.empty() || name.size() > NvGspRegistry::kMaxNameBytes) [[unlikely]] return false;
  for (const char c : name.chars()) {
    if (c == '\0' || c == '=' || c == ';') [[unlikely]] return false;
  }
  return true;
}

// Decimal or 0x-prefixed hexadecimal, no sign, fitting 32 bits.
bool parse_u32(StringView text, uint32_t* out) {
  uint64_t value = 0;
  uint32_t base = 10;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    base = 16;
    text = text.without_prefix(2);
  }
  if (text.empty()) [[unlikely]] return false;
  for (const char c : text.chars()) {
    uint32_t digit;
    if (uint32_t(c - '0') < 10) {
      digit = static_cast<uint32_t>(c - '0');
    } else if (base == 16 && uint32_t((c | 0x20) - 'a') < 6) {
      digit = static_cast<uint32_t>((c | 0x20) - 'a') + 10;
    } else [[unlikely]] {
      return false;
    }
    if (digit >= base) [[unlikely]] return false;
    value = value * base + digit;
    if (value > UINT32_MAX) [[unlikely]] return false;
  }
  *out = static_cast<uint32_t>(value);
  return true;
}

}  // namespace

uint64_t nv_gsp_domain_bus_device(uint16_t domain, uint8_t bus, uint8_t device) {
  return (uint64_t{domain} << 32) | (uint64_t{bus} << 8) | device;
}

bool nv_gsp_system_info_valid(const NvGspSystemInfoInput& input) {
  return input.pci_device <= 31 && input.pci_function <= 7 && input.acpi.dod.count <= NvGspAcpiData::kMaxEntries &&
         input.acpi.mux.count <= NvGspAcpiData::kMaxEntries;
}

bool nv_gsp_build_system_info(NvGspVersion version, const NvGspSystemInfoInput& input, ByteBuffer& out) {
  const NvGspAcpiData& acpi = input.acpi;
  if (!nv_gsp_system_info_valid(input)) [[unlikely]] return false;
  const uint64_t bdf = nv_gsp_domain_bus_device(input.pci_domain, input.pci_bus, input.pci_device);
  out.clear();
  if (version == NvGspVersion::R535) {
    namespace G = r535::GspSystemInfo;
    if (!out.put_zeros(G::kBytes)) [[unlikely]] return false;
    const ByteView info = out.writable_view();
    put64(info, G::kGpuPhysAddr, input.bar0);
    put64(info, G::kGpuPhysFbAddr, input.bar1);
    put64(info, G::kGpuPhysInstAddr, input.instance_bar);
    put64(info, G::kNvDomainBusDeviceFunc, bdf);
    put64(info, G::kSimAccessBufPhysAddr, 0);
    put64(info, G::kPcieAtomicsOpMask, input.pcie_atomics_op_mask);
    put64(info, G::kMaxUserVa, input.max_user_va);
    put32(info, G::kPciConfigMirrorBase, reg::kPciConfigMirrorBase);
    put32(info, G::kPciConfigMirrorSize, reg::kPciConfigMirrorSize);
    put_acpi(info.subview(G::kAcpiMethodData, A5::kBytes), acpi, true, A5::kCapsMethodData);
    return true;
  }
  namespace G = r570::GspSystemInfo;
  if (!out.put_zeros(G::kBytes)) [[unlikely]] return false;
  const ByteView info = out.writable_view();
  put64(info, G::kGpuPhysAddr, input.bar0);
  put64(info, G::kGpuPhysFbAddr, input.bar1);
  put64(info, G::kGpuPhysInstAddr, input.instance_bar);
  put64(info, G::kNvDomainBusDeviceFunc, bdf);
  put64(info, G::kSimAccessBufPhysAddr, 0);
  put64(info, G::kPcieAtomicsOpMask, input.pcie_atomics_op_mask);
  put32(info, G::kPcieAtomicsCplDeviceCapMask, input.pcie_atomics_completer_mask);
  put64(info, G::kMaxUserVa, input.max_user_va);
  put32(info, G::kPciConfigMirrorBase, reg::kPciConfigMirrorBase);
  put32(info, G::kPciConfigMirrorSize, reg::kPciConfigMirrorSize);
  put32(info, G::kPCIDeviceID, (uint32_t{input.device_id} << 16) | input.vendor_id);
  put32(info, G::kPCISubDeviceID, (uint32_t{input.subsystem_id} << 16) | input.subsystem_vendor_id);
  put32(info, G::kPCIRevisionID, input.revision);
  put8(info, G::kBIsPrimary, input.primary ? 1 : 0);
  put8(info, G::kBPreserveVideoMemoryAllocations, 0);
  put_acpi(info.subview(G::kAcpiMethodData, A7::kBytes), acpi, false, A7::kCapsMethodData);
  return true;
}

// --- registry

NvGspRegistry::Key* NvGspRegistry::find(StringView name) {
  for (uint32_t i = 0; i < count_; ++i) {
    Key& key = keys_[i];
    if (StringView(names_.view().subview(key.name_offset, key.name_bytes)).equals(name)) return &key;
  }
  return nullptr;
}

bool NvGspRegistry::set(StringView name, uint8_t type, uint32_t dword, ConstByteView value, bool terminate) {
  if (!valid_name(name) || value.size() + (terminate ? 1 : 0) > kMaxValueBytes) [[unlikely]] return false;
  Key* key = find(name);
  const uint64_t names_before = names_.size(), values_before = values_.size();
  if (!key) {
    if (count_ == kMaxKeys) [[unlikely]] return false;
    if (!names_.append(name.bytes()) || !names_.put8(0)) [[unlikely]] {
      names_.truncate(names_before);
      return false;
    }
  }
  uint32_t value_offset = 0, value_bytes = 0;
  if (type != kTypeDword) {
    value_offset = static_cast<uint32_t>(values_before);
    if (!values_.append(value) || (terminate && !values_.put8(0))) [[unlikely]] {
      values_.truncate(values_before);
      names_.truncate(names_before);
      return false;
    }
    value_bytes = static_cast<uint32_t>(values_.size() - values_before);
  }
  if (!key) {
    key = &keys_[count_++];
    key->name_offset = static_cast<uint32_t>(names_before);
    key->name_bytes = static_cast<uint32_t>(name.size());
  }
  key->type = type;
  key->dword = dword;
  key->value_offset = value_offset;
  key->value_bytes = value_bytes;
  return true;
}

bool NvGspRegistry::set_dword(StringView name, uint32_t value) { return set(name, kTypeDword, value, ConstByteView(), false); }
bool NvGspRegistry::set_binary(StringView name, ConstByteView value) { return set(name, kTypeBinary, 0, value, false); }
bool NvGspRegistry::set_string(StringView name, StringView value) {
  if (value.contains('\0')) [[unlikely]] return false;
  return set(name, kTypeString, 0, value.bytes(), true);
}

bool NvGspRegistry::add_defaults() {
  return set_dword("RMSecBusResetEnable", 1) && set_dword("RMForcePcieConfigSave", 1) && set_dword("RMDevidCheckIgnore", 1);
}

bool NvGspRegistry::set_user_dwords(StringView text) {
  struct Item {
    StringView name;
    uint32_t value;
  };
  Item items[kMaxKeys];
  uint32_t item_count = 0;
  StringView rest = text;
  while (!rest.empty()) {
    StringView item, after;
    if (!rest.split_once(';', &item, &after)) {
      item = rest;
      after = StringView();
    }
    rest = after;
    item = item.trimmed();
    if (item.empty()) continue;
    StringView name, value;
    if (!item.split_once('=', &name, &value)) [[unlikely]] return false;
    name = name.trimmed();
    value = value.trimmed();
    uint32_t number = 0;
    if (!valid_name(name) || !parse_u32(value, &number) || item_count == kMaxKeys) [[unlikely]] return false;
    items[item_count++] = Item{name, number};
  }
  // All or nothing: count the keys that would be new before changing any.
  uint32_t fresh = 0;
  for (uint32_t i = 0; i < item_count; ++i) {
    bool seen = find(items[i].name) != nullptr;
    for (uint32_t j = 0; j < i && !seen; ++j) seen = items[j].name.equals(items[i].name);
    fresh += seen ? 0 : 1;
  }
  if (fresh > kMaxKeys - count_) [[unlikely]] return false;
  for (uint32_t i = 0; i < item_count; ++i) {
    if (!set_dword(items[i].name, items[i].value)) [[unlikely]] return false;   // only memory can fail here
  }
  return true;
}

bool NvGspRegistry::build(ByteBuffer& out) const {
  namespace T = r535::PACKED_REGISTRY_TABLE;   // the same in 570.144
  namespace E = r535::PACKED_REGISTRY_ENTRY;
  uint64_t names = 0, values = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    names += uint64_t{keys_[i].name_bytes} + 1;
    values += keys_[i].value_bytes;
  }
  const uint64_t entries_end = T::kEntries + uint64_t{count_} * E::kBytes;
  const uint64_t total = entries_end + names + values;   // bounded: 64 keys of 65 + 4096 bytes
  out.clear();
  if (!out.put_zeros(total)) [[unlikely]] return false;
  const ByteView table = out.writable_view();
  put32(table, T::kSize, static_cast<uint32_t>(total));
  put32(table, T::kNumEntries, count_);
  uint64_t name_at = entries_end, value_at = entries_end + names;
  for (uint32_t i = 0; i < count_; ++i) {
    const Key& key = keys_[i];
    const ByteView entry = table.subview(T::kEntries + uint64_t{i} * E::kBytes, E::kBytes);
    put32(entry, E::kNameOffset, static_cast<uint32_t>(name_at));
    put8(entry, E::kType, key.type);
    (void)table.subview(name_at, key.name_bytes).copy_from(names_.view().subview(key.name_offset, key.name_bytes));
    name_at += uint64_t{key.name_bytes} + 1;   // the terminator is already zero
    if (key.type == kTypeDword) {
      put32(entry, E::kData, key.dword);
      put32(entry, E::kLength, 4);
    } else {
      put32(entry, E::kData, static_cast<uint32_t>(value_at));
      put32(entry, E::kLength, key.value_bytes);
      (void)table.subview(value_at, key.value_bytes).copy_from(values_.view().subview(key.value_offset, key.value_bytes));
      value_at += key.value_bytes;
    }
  }
  return true;
}

NvGspRpcStatus nv_gsp_send_boot_rpcs(NvGspRpc& rpc, const NvGspSystemInfoInput& system, const NvGspRegistry& registry) {
  if (!nv_gsp_system_info_valid(system)) [[unlikely]] return NvGspRpcStatus::InvalidArgument;
  ByteBuffer payload(rpc.allocator());
  if (!nv_gsp_build_system_info(rpc.version(), system, payload)) [[unlikely]] return NvGspRpcStatus::OutOfMemory;
  NvGspRpcStatus status = rpc.call(Rpc::GspSetSystemInfo, payload.view(), NvGspWait::NoSequence, nullptr);
  if (status != NvGspRpcStatus::Ok) [[unlikely]] return status;
  if (!registry.build(payload)) [[unlikely]] return NvGspRpcStatus::OutOfMemory;
  return rpc.call(Rpc::SetRegistry, payload.view(), NvGspWait::NoSequence, nullptr);
}

}  // namespace hardware::nv_gsp
