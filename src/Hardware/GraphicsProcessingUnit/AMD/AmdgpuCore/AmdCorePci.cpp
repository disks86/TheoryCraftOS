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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"

namespace hardware::amd_core {

using namespace pcicfg;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kMaxTopologyDepth = 256;     // a bus number per level: a longer walk is a loop in a broken topology
constexpr uint16_t kAmdVendor = 0x1002;
constexpr uint16_t kDellVendor = 0x1028;
constexpr uint16_t kDellG5SeDevice = 0x731F;

uint8_t header_type(uint32_t header_dword) { return uint8_t((header_dword >> 16) & 0x7F); }

struct Window {
  bool valid = false;
  uint64_t base = 0;
  uint64_t limit = 0;   // last byte
};

bool contains(const Window& window, uint64_t first, uint64_t last) {
  return window.valid && first >= window.base && last <= window.limit;
}
bool intersects(const Window& window, uint64_t first, uint64_t last) {
  return window.valid && first <= window.limit && last >= window.base;
}

// A bridge's non-prefetchable window: 1 MiB granularity, 32 bits.
Window memory_window(uint32_t value) {
  Window w;
  w.base = uint64_t(value & 0xFFF0u) << 16;
  w.limit = (uint64_t(value >> 20) << 20) | 0xFFFFFu;
  w.valid = w.base <= w.limit;
  return w;
}
// A bridge's prefetchable window, with the upper halves when it is a 64-bit window.
Window prefetch_window(uint32_t value, uint32_t base_high, uint32_t limit_high) {
  Window w;
  bool wide = (value & 0xFu) == 1;
  w.base = (uint64_t(value & 0xFFF0u) << 16) | (wide ? uint64_t(base_high) << 32 : 0);
  w.limit = (uint64_t(value >> 20) << 20) | 0xFFFFFu | (wide ? uint64_t(limit_high) << 32 : 0);
  w.valid = w.base <= w.limit;
  return w;
}

}  // namespace

const char* pci_status_name(PciStatus status) {
  switch (status) {
    case PciStatus::kOk: return "ok";
    case PciStatus::kDeviceGone: return "device gone";
    case PciStatus::kVerifyFailed: return "verify failed";
    case PciStatus::kNotPcie: return "not PCI Express";
    case PciStatus::kNotEndpoint: return "not an endpoint";
    case PciStatus::kNoRootPort: return "no root port";
    case PciStatus::kNoRouting: return "no AtomicOp routing";
    case PciStatus::kEgressBlocked: return "AtomicOp egress blocked";
    case PciStatus::kNoCompleter: return "root port is no AtomicOp completer";
    case PciStatus::kNotAllowed: return "not allowed";
    case PciStatus::kNoRebar: return "no resizable BAR";
    case PciStatus::kNotNeeded: return "not needed";
    case PciStatus::kNoRoom: return "no room";
    case PciStatus::kNotSaved: return "not saved";
  }
  return "?";
}

Optional<uint32_t> rebar_size_index(uint64_t bytes) {
  if (bytes == 0 || bytes > (1ull << 63)) [[unlikely]] {
    return {};
  }
  uint64_t mib = (bytes >> 20) + ((bytes & 0xFFFFFu) != 0);
  uint32_t index = mib <= 1 ? 0 : uint32_t(64 - __builtin_clzll(mib - 1));
  if (index > kRebarMaxSizeIndex) [[unlikely]] {
    return {};
  }
  return index;
}

bool AmdCorePciFunction::present() const {
  uint32_t id = read(kVendor);
  uint16_t vendor = uint16_t(id);
  return id != kAllOnes && vendor != 0xFFFF && vendor != 0;
}

bool AmdCorePciFunction::set_command_bits(uint32_t bits, bool enabled) {
  uint32_t value = read(kCommand);
  if (value == kAllOnes) [[unlikely]] {
    return false;
  }
  uint32_t command = value & 0xFFFFu;
  uint32_t wanted = enabled ? (command | bits) : (command & ~bits);
  // The status half is written as zero: its error bits are write-one-to-clear and stay as they are.
  if (wanted != command) {
    write(kCommand, wanted);
  }
  uint32_t check = read(kCommand);
  return check != kAllOnes && (check & bits) == (enabled ? bits : 0);
}

PciStatus AmdCorePciFunction::enable_device() {
  if (!present()) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  if (!set_command_bits(kCommandMemory | kCommandMaster, true)) [[unlikely]] {
    return present() ? PciStatus::kVerifyFailed : PciStatus::kDeviceGone;
  }
  return PciStatus::kOk;
}

PciStatus AmdCorePciFunction::set_memory_decode(bool enabled) {
  if (!present()) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  return set_command_bits(kCommandMemory, enabled) ? PciStatus::kOk : PciStatus::kVerifyFailed;
}

PciStatus AmdCorePciFunction::set_bus_master(bool enabled) {
  if (!present()) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  return set_command_bits(kCommandMaster, enabled) ? PciStatus::kOk : PciStatus::kVerifyFailed;
}

bool AmdCorePciFunction::bus_master() const {
  uint32_t value = read(kCommand);
  return value != kAllOnes && (value & kCommandMaster) != 0;
}

uint16_t AmdCorePciFunction::pcie_capability() const { return bus_.find_capability(address_, kCapPcie); }

Optional<PortType> AmdCorePciFunction::port_type() const {
  uint16_t cap = pcie_capability();
  if (cap == 0) [[unlikely]] {
    return {};
  }
  return PortType((read(cap + kPcieFlags) >> 20) & 0xFu);
}

uint16_t AmdCorePciFunction::extended_capability(uint16_t id) const {
  uint16_t offset = kExtCapStart;
  // At most one capability per dword of the extended space: a longer chain loops.
  for (uint32_t steps = 0; steps < (kConfigBytes - kExtCapStart) / 4; ++steps) {
    uint32_t header = read(offset);
    if (header == 0 || header == kAllOnes) {
      return 0;
    }
    if ((header & 0xFFFFu) == id) {
      return offset;
    }
    uint16_t next = uint16_t((header >> 20) & 0xFFCu);
    if (next < kExtCapStart) {
      return 0;
    }
    offset = next;
  }
  return 0;
}

AtomicsCompleter AmdCorePciFunction::completers() const {
  AtomicsCompleter out;
  uint16_t cap = pcie_capability();
  if (cap == 0) [[unlikely]] {
    return out;
  }
  uint32_t flags = read(cap + kPcieFlags);
  if (flags == kAllOnes || ((flags >> 16) & 0xFu) < 2) [[unlikely]] {
    return out;
  }
  uint32_t devcap2 = read(cap + kPcieDevCap2);
  out.completer32 = (devcap2 & kDevCap2Completer32) != 0;
  out.completer64 = (devcap2 & kDevCap2Completer64) != 0;
  return out;
}

Optional<PciAddress> AmdCorePciFunction::parent_bridge(PciAddress child) const {
  uint32_t count = bus_.device_count();
  for (uint32_t i = 0; i < count; ++i) {
    PciDeviceInfo info{};
    if (!bus_.pci_device(i, &info)) {
      break;
    }
    PciAddress at = info.address;
    if (at.bus == child.bus && at.device == child.device && at.function == child.function) {
      continue;
    }
    uint32_t header = read_at(at, kHeaderDword);
    if (header == kAllOnes || header_type(header) != 1) {
      continue;
    }
    uint32_t buses = read_at(at, kBridgeBuses);
    uint8_t secondary = uint8_t(buses >> 8);
    // A bridge's secondary bus is above its own: one equal to it is a broken topology and is not followed.
    if (secondary == child.bus && secondary > at.bus) {
      return at;
    }
  }
  return {};
}

PciStatus AmdCorePciFunction::enable_atomics_to_root() {
  if (!present()) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  uint16_t cap = pcie_capability();
  if (cap == 0) [[unlikely]] {
    return PciStatus::kNotPcie;
  }
  uint32_t flags = read(cap + kPcieFlags);
  if (((flags >> 16) & 0xFu) < 2) [[unlikely]] {
    return PciStatus::kNotPcie;   // version 1: no DEVCAP2/DEVCTL2
  }
  PortType type = PortType((flags >> 20) & 0xFu);
  if (type != PortType::kEndpoint && type != PortType::kLegacyEndpoint && type != PortType::kRootComplexEndpoint) [[unlikely]] {
    return PciStatus::kNotEndpoint;
  }
  // Every port between the GPU and its root port: a switch downstream port must route AtomicOps, a switch upstream port must not block
  // their egress, and the root port must complete both 32-bit and 64-bit AtomicOps.
  bool reached_root = false;
  PciAddress cursor = address_;
  for (uint32_t depth = 0; depth < kMaxTopologyDepth && !reached_root; ++depth) {
    Optional<PciAddress> parent = parent_bridge(cursor);
    if (!parent) {
      break;
    }
    PciAddress at = parent.value();
    uint16_t pcap = bus_.find_capability(at, kCapPcie);
    if (pcap == 0) [[unlikely]] {
      return PciStatus::kNoRouting;   // a conventional PCI bridge carries no AtomicOps
    }
    uint32_t pflags = read_at(at, pcap + kPcieFlags);
    bool v2 = ((pflags >> 16) & 0xFu) >= 2;
    uint32_t devcap2 = v2 ? read_at(at, pcap + kPcieDevCap2) : 0;
    switch (PortType((pflags >> 20) & 0xFu)) {
      case PortType::kSwitchDownstream:
        if ((devcap2 & kDevCap2AtomicRouting) == 0) [[unlikely]] {
          return PciStatus::kNoRouting;
        }
        break;
      case PortType::kSwitchUpstream: {
        uint32_t devctl2 = v2 ? read_at(at, pcap + kPcieDevCtl2) : 0;
        if ((devctl2 & kDevCtl2AtomicEgressBlocking) != 0) [[unlikely]] {
          return PciStatus::kEgressBlocked;
        }
        break;
      }
      case PortType::kRootPort:
        if ((devcap2 & (kDevCap2Completer32 | kDevCap2Completer64)) != (kDevCap2Completer32 | kDevCap2Completer64)) [[unlikely]] {
          return PciStatus::kNoCompleter;
        }
        reached_root = true;
        break;
      default:
        return PciStatus::kNoRouting;   // PCI/PCI-X bridges and other functions do not pass AtomicOps on
    }
    cursor = at;
  }
  // A root-complex integrated endpoint sits on the root bus with no port above it; any other endpoint must reach a root port.
  if (!reached_root && type != PortType::kRootComplexEndpoint) [[unlikely]] {
    return PciStatus::kNoRootPort;
  }
  uint32_t devctl2 = read(cap + kPcieDevCtl2) & 0xFFFFu;
  write(cap + kPcieDevCtl2, devctl2 | kDevCtl2AtomicRequester);
  if (!atomics_requester_enabled()) [[unlikely]] {
    return present() ? PciStatus::kVerifyFailed : PciStatus::kDeviceGone;
  }
  return PciStatus::kOk;
}

bool AmdCorePciFunction::atomics_requester_enabled() const {
  uint16_t cap = pcie_capability();
  if (cap == 0) [[unlikely]] {
    return false;
  }
  uint32_t value = read(cap + kPcieDevCtl2);
  return value != kAllOnes && (value & kDevCtl2AtomicRequester) != 0;
}

uint16_t AmdCorePciFunction::rebar_control_offset(uint32_t bar) const {
  uint16_t cap = extended_capability(kExtCapRebar);
  if (cap == 0) {
    return 0;
  }
  uint32_t count = (read(cap + 8) >> 5) & 7u;
  if (count == 0 || count > kRebarMaxEntries) [[unlikely]] {
    return 0;
  }
  for (uint32_t k = 0; k < count; ++k) {
    uint16_t control = uint16_t(cap + 8 + 8 * k);
    if ((read(control) & 7u) == bar) {
      return control;
    }
  }
  return 0;
}

Optional<uint64_t> AmdCorePciFunction::rebar_size() const {
  uint16_t control = rebar_control_offset(0);
  if (control == 0) {
    return {};
  }
  uint32_t index = (read(control) >> 8) & 0x3Fu;
  if (index > kRebarMaxSizeIndex) [[unlikely]] {
    return {};   // a reserved encoding
  }
  return rebar_size_bytes(index);
}

bool AmdCorePciFunction::fits_in_place(uint64_t base, uint64_t old_bytes, uint64_t new_bytes) const {
  if ((base & (new_bytes - 1)) != 0 || new_bytes - 1 > ~0ull - base) [[unlikely]] {
    return false;
  }
  uint64_t last = base + new_bytes - 1;
  uint64_t grown = base + old_bytes;   // the first byte the BAR does not cover yet
  bool prefetchable = (read(kBar0) & 0x8u) != 0;

  // Every bridge above the GPU must forward the whole range. Without one, the range is decided by the host bridge, whose windows are not
  // in configuration space.
  PciAddress ancestors[kMaxTopologyDepth];
  uint32_t ancestor_count = 0;
  PciAddress cursor = address_;
  while (ancestor_count < kMaxTopologyDepth) {
    Optional<PciAddress> parent = parent_bridge(cursor);
    if (!parent) {
      break;
    }
    PciAddress at = parent.value();
    Window window = prefetchable ? prefetch_window(read_at(at, kBridgePrefetch), read_at(at, kBridgePrefetchBaseHigh),
                                                   read_at(at, kBridgePrefetchLimitHigh))
                                 : memory_window(read_at(at, kBridgeMemory));
    if (!contains(window, base, last)) {
      return false;
    }
    ancestors[ancestor_count++] = at;
    cursor = at;
  }
  if (ancestor_count == 0) {
    return false;
  }

  // Nothing else may start inside the part the BAR grows into: no memory BAR of another function (or of the GPU's other BARs) and no
  // window of a bridge that is not above the GPU.
  uint32_t count = bus_.device_count();
  for (uint32_t i = 0; i < count; ++i) {
    PciDeviceInfo info{};
    if (!bus_.pci_device(i, &info)) {
      break;
    }
    PciAddress at = info.address;
    bool self = at.bus == address_.bus && at.device == address_.device && at.function == address_.function;
    bool ancestor = false;
    for (uint32_t a = 0; a < ancestor_count; ++a) {
      ancestor |= ancestors[a].bus == at.bus && ancestors[a].device == at.device && ancestors[a].function == at.function;
    }
    uint32_t header = read_at(at, kHeaderDword);
    if (header == kAllOnes) {
      continue;
    }
    uint8_t type = header_type(header);
    uint32_t bars = type == 0 ? 6 : (type == 1 ? 2 : 0);
    for (uint32_t b = self ? 1 : 0; b < bars; ++b) {
      uint32_t low = read_at(at, uint16_t(kBar0 + 4 * b));
      if ((low & 1u) != 0) {
        continue;   // I/O
      }
      bool wide = ((low >> 1) & 3u) == 2;
      uint64_t start = low & ~0xFull;
      if (wide && b + 1 < bars) {
        start |= uint64_t(read_at(at, uint16_t(kBar0 + 4 * (b + 1)))) << 32;
        ++b;
      }
      if (start != 0 && start >= grown && start <= last) {
        return false;
      }
    }
    if (type == 1 && !ancestor) {
      Window mem = memory_window(read_at(at, kBridgeMemory));
      Window pref = prefetch_window(read_at(at, kBridgePrefetch), read_at(at, kBridgePrefetchBaseHigh),
                                    read_at(at, kBridgePrefetchLimitHigh));
      if (intersects(mem, grown, last) || intersects(pref, grown, last)) {
        return false;
      }
    }
  }
  return true;
}

BarResizeResult AmdCorePciFunction::resize_frame_buffer_bar(const BarResizeRequest& request) {
  BarResizeResult result;
  if (!present()) [[unlikely]] {
    result.status = PciStatus::kDeviceGone;
    return result;
  }
  uint32_t low = read(kBar0);
  bool wide = ((low >> 1) & 3u) == 2;
  uint32_t high = wide ? read(kBar0 + 4) : 0;
  uint64_t base = (low & ~0xFull) | (uint64_t(high) << 32);
  result.base = base;
  uint16_t control_offset = rebar_control_offset(0);
  if ((low & 1u) != 0 || control_offset == 0) [[unlikely]] {
    result.status = PciStatus::kNoRebar;
    return result;
  }
  uint32_t control = read(control_offset);
  uint32_t capability = read(control_offset - 4);
  if (((control >> 8) & 0x3Fu) > kRebarMaxSizeIndex) [[unlikely]] {
    result.status = PciStatus::kNoRebar;   // a reserved size encoding
    return result;
  }
  uint64_t old_bytes = rebar_size_bytes((control >> 8) & 0x3Fu);
  result.old_bytes = result.new_bytes = old_bytes;

  uint32_t ids = read(kVendor);
  uint16_t subsystem_vendor = uint16_t(read(kSubsystem));
  bool dell_g5_se = request.runtime_pm && uint16_t(ids) == kAmdVendor && uint16_t(ids >> 16) == kDellG5SeDevice &&
                    subsystem_vendor == kDellVendor;
  if (!request.enabled || request.virtual_function || request.xgmi_cpu_attached || dell_g5_se) {
    result.status = PciStatus::kNotAllowed;
    return result;
  }
  Optional<uint32_t> wanted = rebar_size_index(request.vram_bytes);
  if (!wanted || old_bytes >= request.vram_bytes) {
    result.status = PciStatus::kNotNeeded;
    return result;
  }
  // Sizes 1 MiB to 128 TiB in the capability register, 256 TiB up in the control register.
  uint64_t sizes = uint64_t(capability >> 4) | (uint64_t(control >> 16) << 28);
  if (sizes == 0) [[unlikely]] {
    result.status = PciStatus::kNoRebar;
    return result;
  }
  uint32_t largest = uint32_t(63 - __builtin_clzll(sizes));
  uint64_t at_least = sizes & ~((1ull << wanted.value()) - 1);
  uint32_t index = at_least != 0 ? uint32_t(__builtin_ctzll(at_least)) : largest;
  uint64_t new_bytes = rebar_size_bytes(index);
  if (new_bytes <= old_bytes) {
    result.status = PciStatus::kNotNeeded;
    return result;
  }
  bool fits32 = wide || (new_bytes <= (1ull << 32) && base + new_bytes <= (1ull << 32));
  if (base == 0 || !fits32 || !fits_in_place(base, old_bytes, new_bytes)) {
    result.status = PciStatus::kNoRoom;
    return result;
  }

  // Memory (and I/O) decoding off while the BAR changes size, then the base written back and decoding restored.
  uint32_t command = read(kCommand) & 0xFFFFu;
  auto program = [&](uint32_t size_index) {
    write(kCommand, command & ~(kCommandMemory | kCommandIo));
    write(control_offset, (control & ~(0x3Fu << 8)) | (size_index << 8));
    write(kBar0, uint32_t(base) | (low & 0xFu));
    if (wide) {
      write(kBar0 + 4, uint32_t(base >> 32));
    }
    write(kCommand, command);
  };
  program(index);
  uint32_t check_low = read(kBar0);
  uint64_t check_base = (check_low & ~0xFull) | (wide ? uint64_t(read(kBar0 + 4)) << 32 : 0);
  Optional<uint64_t> check_size = rebar_size();
  if (!check_size || check_size.value() != new_bytes || check_base != base) [[unlikely]] {
    program((control >> 8) & 0x3Fu);
    result.status = present() ? PciStatus::kVerifyFailed : PciStatus::kDeviceGone;
    return result;
  }
  result.new_bytes = new_bytes;
  result.status = PciStatus::kOk;
  return result;
}

bool AmdCorePciFunction::save_config() {
  if (!present()) [[unlikely]] {
    return false;
  }
  for (uint32_t i = 0; i < 64; ++i) {
    saved_space_[i] = read(uint16_t(4 * i));
  }
  saved_rebar_count_ = 0;
  uint16_t cap = extended_capability(kExtCapRebar);
  if (cap != 0) {
    uint32_t count = (read(cap + 8) >> 5) & 7u;
    count = count > kRebarMaxEntries ? kRebarMaxEntries : count;
    for (uint32_t k = 0; k < count; ++k) {
      saved_rebar_offset_[k] = uint16_t(cap + 8 + 8 * k);
      saved_rebar_[k] = read(saved_rebar_offset_[k]);
    }
    saved_rebar_count_ = count;
  }
  saved_ = true;
  return true;
}

void AmdCorePciFunction::restore_dword(uint16_t offset, uint32_t saved, uint32_t keep_mask) {
  uint32_t value = saved & keep_mask;
  if ((read(offset) & keep_mask) != value) {
    write(offset, value);
  }
}

PciStatus AmdCorePciFunction::restore_config() {
  if (!saved_) [[unlikely]] {
    return PciStatus::kNotSaved;
  }
  if (!present()) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  // The BAR sizes first: the BARs written below only keep their bases at the saved sizes.
  for (uint32_t k = 0; k < saved_rebar_count_; ++k) {
    restore_dword(saved_rebar_offset_[k], saved_rebar_[k], 0xFFFFFFFFu);
  }

  // Which dwords of the capability area hold write-one-to-clear status halves (written as zero) or only status (left alone).
  uint32_t keep[64];
  for (uint32_t& k : keep) {
    k = 0xFFFFFFFFu;
  }
  uint16_t pcie = pcie_capability();
  if (pcie >= 0x40 && pcie <= 0xFC - kPcieV2Bytes) {
    static constexpr uint16_t kControlStatus[] = {kPcieDevCtl, kPcieLnkCtl, kPcieSltCtl, kPcieDevCtl2, kPcieLnkCtl2};
    for (uint16_t reg : kControlStatus) {
      keep[(pcie + reg) / 4] = 0x0000FFFFu;
    }
    keep[(pcie + kPcieRtSta) / 4] = 0;
  }
  uint16_t pm = bus_.find_capability(address_, kCapPm);
  if (pm >= 0x40 && pm <= 0xF8) {
    keep[(pm + 4) / 4] = ~kPmcsrPmeStatus;
  }
  for (uint32_t i = 63; i >= 16; --i) {
    if (keep[i] != 0) {
      restore_dword(uint16_t(4 * i), saved_space_[i], keep[i]);
    }
  }
  // The header from the top down (BARs before the command register that turns decoding on); IDs and class are read-only, BIST is never
  // started, and the command register goes last with a zero status half.
  for (uint32_t i = 15; i >= 3; --i) {
    restore_dword(uint16_t(4 * i), saved_space_[i], i == 3 ? ~kBistStart : 0xFFFFFFFFu);
  }
  write(kCommand, saved_space_[1] & 0xFFFFu);
  uint32_t command = read(kCommand);
  if (command == kAllOnes) [[unlikely]] {
    return PciStatus::kDeviceGone;
  }
  uint32_t decode = kCommandMemory | kCommandMaster | kCommandIo;
  if ((command & decode) != (saved_space_[1] & decode)) [[unlikely]] {
    return PciStatus::kVerifyFailed;
  }
  return PciStatus::kOk;
}

}  // namespace hardware::amd_core
