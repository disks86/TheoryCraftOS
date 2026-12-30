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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPcieLink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"

namespace hardware::amd_navi2x {

namespace cfg = amd_core::pcicfg;

namespace {

constexpr uint16_t kLnkCap = 0x0C, kLnkCap2 = 0x2C;   // in the PCI Express capability
constexpr uint32_t kLnkCapSpeed = 0xFu, kLnkCapWidthShift = 4, kLnkCapWidthMask = 0x3Fu;
constexpr uint32_t kLnkCap2Speeds = 0xFEu;            // supported link speeds vector, bit n = generation n
constexpr uint32_t kHeaderTypeShift = 16, kHeaderTypeMask = 0x7Fu, kHeaderBridge = 1;
constexpr uint8_t kMaxGen = 5;

struct Function {
  PciAddress address{};
  uint16_t vendor = 0xFFFF;
  uint8_t port_type = 0xFF;   // PCI Express device / port type (cfg::PortType), 0xFF without the capability
  PcieLinkCap cap;
};

bool same(PciAddress a, PciAddress b) { return a.bus == b.bus && a.device == b.device && a.function == b.function; }

Function read_function(const IPciBus& bus, PciAddress at) {
  Function f;
  f.address = at;
  const uint32_t id = bus.read32(at, cfg::kVendor);
  if (id == 0xFFFFFFFFu) [[unlikely]] return f;   // gone: no capability
  f.vendor = static_cast<uint16_t>(id);
  const uint16_t pcie = bus.find_capability(at, cfg::kCapPcie);
  if (pcie == 0) return f;
  const uint32_t flags = bus.read32(at, static_cast<uint16_t>(pcie + cfg::kPcieFlags));
  const uint32_t lnkcap = bus.read32(at, static_cast<uint16_t>(pcie + kLnkCap));
  if (flags == 0xFFFFFFFFu || lnkcap == 0xFFFFFFFFu) [[unlikely]] return f;
  f.port_type = static_cast<uint8_t>((flags >> 20) & 0xFu);
  // LNKCAP2 exists from capability version 2 on.
  const uint32_t lnkcap2 = ((flags >> 16) & 0xFu) >= 2 ? bus.read32(at, static_cast<uint16_t>(pcie + kLnkCap2)) : 0;
  f.cap = pcie_link_cap(lnkcap, lnkcap2 == 0xFFFFFFFFu ? 0 : lnkcap2);
  return f;
}

// The bridge whose secondary bus is the child's (the port directly above it), if the bus lists one.
Optional<PciAddress> parent_of(const IPciBus& bus, PciAddress child) {
  const uint32_t n = bus.device_count();
  for (uint32_t i = 0; i < n; ++i) {
    PciDeviceInfo info;
    if (!bus.pci_device(i, &info) || same(info.address, child)) continue;
    const uint32_t header = bus.read32(info.address, cfg::kHeaderDword);
    if (header == 0xFFFFFFFFu || ((header >> kHeaderTypeShift) & kHeaderTypeMask) != kHeaderBridge) continue;
    const uint32_t buses = bus.read32(info.address, cfg::kBridgeBuses);
    if (((buses >> 8) & 0xFFu) == child.bus) return info.address;
  }
  return {};
}

}  // namespace

PcieLinkCap pcie_link_cap(uint32_t lnkcap, uint32_t lnkcap2) {
  PcieLinkCap cap;
  const uint32_t speeds = lnkcap2 & kLnkCap2Speeds;
  const uint32_t gen = speeds != 0 ? 31u - static_cast<uint32_t>(__builtin_clz(speeds)) : (lnkcap & kLnkCapSpeed);
  cap.gen = static_cast<uint8_t>(gen < kMaxGen ? gen : kMaxGen);
  cap.width = static_cast<uint8_t>((lnkcap >> kLnkCapWidthShift) & kLnkCapWidthMask);
  return cap;
}

uint32_t cail_gen_bits(PcieLinkCap cap, bool platform) {
  if (cap.gen == 0) return platform ? 0x3u : 0x7u;
  return (1u << cap.gen) - 1;
}

uint32_t cail_width_bits(PcieLinkCap cap) {
  switch (cap.width) {
    case 0xFF: return kCailDefaultWidths;
    case 32: return 0x7Fu;
    case 16: return 0x3Fu;
    case 12: return 0x1Fu;
    case 8: return 0x0Fu;
    case 4: return 0x07u;
    case 2: return 0x03u;
    case 1: return 0x01u;
    default: return 0;   // a reserved width: no width is claimed
  }
}

PcieMasks pcie_masks(const IPciBus& bus, PciAddress gpu) {
  PcieMasks m;
  const Optional<PciAddress> above = parent_of(bus, gpu);
  if (!above.has_value()) {
    m.gen_mask = kCailDefaultGenMask;
    m.mlw_mask = kCailDefaultWidths << kCailPlatformShift;
    return m;
  }
  PciAddress link = gpu;
  Optional<PciAddress> partner = above;
  // The board's own switch: an ATI downstream port above the GPU, under an ATI or AMD upstream port. The link to the platform is the
  // upstream port's.
  const Function downstream = read_function(bus, above.value());
  if (downstream.vendor == kPciVendorAti && downstream.port_type == static_cast<uint8_t>(cfg::PortType::kSwitchDownstream)) {
    const Optional<PciAddress> up = parent_of(bus, above.value());
    if (up.has_value()) {
      const Function upstream = read_function(bus, up.value());
      if ((upstream.vendor == kPciVendorAti || upstream.vendor == kPciVendorAmd) &&
          upstream.port_type == static_cast<uint8_t>(cfg::PortType::kSwitchUpstream)) {
        link = up.value();
        partner = parent_of(bus, link);
      }
    }
  }
  const PcieLinkCap asic = read_function(bus, link).cap;
  const PcieLinkCap platform = partner.has_value() ? read_function(bus, partner.value()).cap : PcieLinkCap{};
  m.gen_mask = cail_gen_bits(asic, false) | (cail_gen_bits(platform, true) << kCailPlatformShift);
  m.mlw_mask = cail_width_bits(asic) | (cail_width_bits(platform) << kCailPlatformShift);
  return m;
}

}  // namespace hardware::amd_navi2x
