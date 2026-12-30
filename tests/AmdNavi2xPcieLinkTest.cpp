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

// The DEV_INFO PCI Express masks (AmdNavi2xPcieLink): LNKCAP / LNKCAP2 decoding, the cumulative CAIL halves, the walk over the board's
// own switch to the platform's port, and the defaults (root bus, unknown sides, gone or capability-less functions), on a PCI bus model
// whose functions are configuration spaces with a PCI Express capability at 0x70. The masks are read back through AmdgpuCore's
// info_pcie_gen / info_pcie_lanes as DEV_INFO reports them.
#include <stdio.h>
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPcieLink.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCap = 0x70;
constexpr uint8_t kEndpoint = 0, kRootPort = 4, kUpstream = 5, kDownstream = 6;

struct Function {
  PciAddress address;
  uint32_t space[64] = {};
  bool pcie = false;
  bool gone = false;
};

class Bus final : public IPciBus {
 public:
  const char* name() const override { return "navi2x pcie link bus"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    const Function& f = functions[index];
    *out = PciDeviceInfo{f.address, static_cast<uint16_t>(f.space[0]), static_cast<uint16_t>(f.space[0] >> 16), 0x06, 0x04, 0};
    return true;
  }
  uint32_t read32(PciAddress at, uint16_t offset) const override {
    const Function* f = find(at);
    if (f == nullptr || f->gone || offset / 4 >= 64) return 0xFFFFFFFFu;
    return f->space[offset / 4];
  }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress at, uint8_t id) const override {
    const Function* f = find(at);
    return f != nullptr && !f->gone && f->pcie && id == 0x10 ? kCap : 0;
  }

  // A function; `bridge_secondary` >= 0 makes it a type 1 header with that secondary bus.
  Function& add(PciAddress at, uint16_t vendor, int bridge_secondary) {
    functions.push_back(Function{});
    Function& f = functions.back();
    f.address = at;
    f.space[0] = vendor | (0x1234u << 16);
    if (bridge_secondary >= 0) {
      f.space[0x0C / 4] = 1u << 16;
      f.space[0x18 / 4] = at.bus | (static_cast<uint32_t>(bridge_secondary) << 8) | (static_cast<uint32_t>(bridge_secondary) << 16);
    }
    return f;
  }
  // The PCI Express capability: version 2 (LNKCAP2 present) unless `version` says otherwise.
  static void link(Function& f, uint8_t type, uint32_t speed, uint32_t width, uint32_t speeds_vector, uint32_t version = 2) {
    f.pcie = true;
    f.space[kCap / 4] = 0x10u | (version << 16) | (uint32_t{type} << 20);
    f.space[(kCap + 0x0C) / 4] = speed | (width << 4);
    f.space[(kCap + 0x2C) / 4] = speeds_vector;
  }

  std::vector<Function> functions;

 private:
  const Function* find(PciAddress at) const {
    for (const Function& f : functions)
      if (f.address.bus == at.bus && f.address.device == at.device && f.address.function == at.function) return &f;
    return nullptr;
  }
};

constexpr PciAddress kRoot{0, 1, 1}, kUsp{1, 0, 0}, kDsp{2, 0, 0}, kGpu{3, 0, 0};
constexpr uint32_t kGen4Vector = 0x1E, kGen3Vector = 0x0E;

// The board of a discrete Navi 2x: the platform's root port above the GPU's own switch (ATI upstream and downstream ports).
void board(Bus& bus, uint32_t root_speed, uint32_t root_width, uint32_t root_vector) {
  Bus::link(bus.add(kRoot, kPciVendorAmd, 1), kRootPort, root_speed, root_width, root_vector);
  Bus::link(bus.add(kUsp, kPciVendorAti, 2), kUpstream, 4, 16, kGen4Vector);
  // The switch's downstream port and the endpoint report the internal link (faster than the slot on a gen 3 board).
  Bus::link(bus.add(kDsp, kPciVendorAti, 3), kDownstream, 4, 16, kGen4Vector);
  Bus::link(bus.add(kGpu, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
}

void test_link_cap() {
  PcieLinkCap c = pcie_link_cap(4 | (16 << 4), kGen4Vector);
  CHECK_EQ(c.gen, 4);
  CHECK_EQ(c.width, 16);
  // No LNKCAP2 vector: LNKCAP's maximum speed.
  c = pcie_link_cap(3 | (8 << 4), 0);
  CHECK_EQ(c.gen, 3);
  CHECK_EQ(c.width, 8);
  // The vector wins over LNKCAP; bit 0 of LNKCAP2 is reserved.
  c = pcie_link_cap(1 | (4 << 4), 0x07);
  CHECK_EQ(c.gen, 2);
  // 64 GT/s (bit 6) counts as gen 5, the fastest the masks name.
  c = pcie_link_cap(6 | (16 << 4), 0x7E);
  CHECK_EQ(c.gen, 5);
  CHECK_EQ(cail_gen_bits(c, false), 0x1F);
  // Cumulative generations, and the unknown defaults per side.
  CHECK_EQ(cail_gen_bits(PcieLinkCap{1, 1}, true), 0x1);
  CHECK_EQ(cail_gen_bits(PcieLinkCap{3, 1}, false), 0x7);
  CHECK_EQ(cail_gen_bits(PcieLinkCap{}, false), 0x7);
  CHECK_EQ(cail_gen_bits(PcieLinkCap{}, true), 0x3);
  // Widths: every width up to the cap; a reserved width claims none; unknown x1/x2/x4/x8/x16.
  const struct { uint8_t width; uint32_t bits; } widths[] = {{32, 0x7F}, {16, 0x3F}, {12, 0x1F}, {8, 0x0F}, {4, 0x07}, {2, 0x03},
                                                             {1, 0x01}, {0, 0}, {3, 0}, {63, 0}, {0xFF, 0x2F}};
  for (const auto& w : widths) CHECK_EQ(cail_width_bits(PcieLinkCap{4, w.width}), w.bits);
}

void test_board_switch() {
  {
    // A gen 4 x16 slot: the switch's upstream port is the ASIC's side, the root port the platform's.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x000F000F);
    CHECK_EQ(m.mlw_mask, 0x003F003F);
    CHECK_EQ(core::info_pcie_gen(m.gen_mask), 4);
    CHECK_EQ(core::info_pcie_lanes(m.mlw_mask), 16);
  }
  {
    // A gen 3 x8 slot: the platform half limits both answers.
    Bus bus;
    board(bus, 3, 8, kGen3Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x0007000F);
    CHECK_EQ(m.mlw_mask, 0x000F003F);
    CHECK_EQ(core::info_pcie_gen(m.gen_mask), 3);
    CHECK_EQ(core::info_pcie_lanes(m.mlw_mask), 8);
  }
  {
    // The ASIC side is the upstream port's, not the endpoint's: an upstream port trained for x8 gives x8 whatever the endpoint says.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    Bus::link(bus.functions[1], kUpstream, 4, 8, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.mlw_mask & 0xFFFF, 0x0F);
  }
}

void test_other_topologies() {
  {
    // The GPU directly under the root port (no switch of its own): its own link and the root port.
    Bus bus;
    Bus::link(bus.add(PciAddress{0, 3, 1}, kPciVendorAmd, 5), kRootPort, 3, 16, kGen3Vector);
    Bus::link(bus.add(PciAddress{5, 0, 0}, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, PciAddress{5, 0, 0});
    CHECK_EQ(m.gen_mask, 0x0007000F);
    CHECK_EQ(m.mlw_mask, 0x003F003F);
  }
  {
    // Another vendor's switch (downstream port not ATI): it is the link partner, the GPU's own link the ASIC side.
    Bus bus;
    Bus::link(bus.add(kRoot, kPciVendorAmd, 1), kRootPort, 4, 16, kGen4Vector);
    Bus::link(bus.add(kUsp, 0x10B5, 2), kUpstream, 3, 16, kGen3Vector);
    Bus::link(bus.add(kDsp, 0x10B5, 3), kDownstream, 3, 4, kGen3Vector);
    Bus::link(bus.add(kGpu, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x0007000F);
    CHECK_EQ(m.mlw_mask, 0x0007003F);
    CHECK_EQ(core::info_pcie_lanes(m.mlw_mask), 4);
  }
  {
    // An ATI downstream port whose parent is not an upstream port: the downstream port is the partner.
    Bus bus;
    Bus::link(bus.add(kUsp, kPciVendorAmd, 2), kRootPort, 4, 16, kGen4Vector);
    Bus::link(bus.add(kDsp, kPciVendorAti, 3), kDownstream, 2, 8, 0x06);
    Bus::link(bus.add(kGpu, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x0003000F);
    CHECK_EQ(m.mlw_mask, 0x000F003F);
  }
  {
    // An APU on the root bus: the defaults (platform gen 1-2, ASIC gen 1-3; platform x1/x2/x4/x8/x16, no ASIC width), so DEV_INFO
    // reports gen 2 and one lane.
    Bus bus;
    Bus::link(bus.add(PciAddress{0, 8, 1}, kPciVendorAmd, 4), kRootPort, 4, 16, kGen4Vector);
    Bus::link(bus.add(PciAddress{4, 0, 0}, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, PciAddress{0, 0, 0});
    CHECK_EQ(m.gen_mask, kCailDefaultGenMask);
    CHECK_EQ(m.mlw_mask, 0x002F0000);
    CHECK_EQ(core::info_pcie_gen(m.gen_mask), 2);
    CHECK_EQ(core::info_pcie_lanes(m.mlw_mask), 1);
  }
  {
    // The switch's upstream port on bus 1 has no bridge above it listed: the platform side is unknown (gen 1-2, x1-x16 defaults).
    Bus bus;
    Bus::link(bus.add(kUsp, kPciVendorAti, 2), kUpstream, 4, 16, kGen4Vector);
    Bus::link(bus.add(kDsp, kPciVendorAti, 3), kDownstream, 4, 16, kGen4Vector);
    Bus::link(bus.add(kGpu, kPciVendorAti, -1), kEndpoint, 4, 16, kGen4Vector);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x0003000F);
    CHECK_EQ(m.mlw_mask, 0x002F003F);
  }
}

void test_unreadable() {
  {
    // A root port without a PCI Express capability: the platform side is unknown.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    bus.functions[0].pcie = false;
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x0003000F);
    CHECK_EQ(m.mlw_mask, 0x002F003F);
  }
  {
    // A root port that answers all ones (gone) is no bridge any more: the platform side is unknown.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    const PcieMasks before = pcie_masks(bus, kGpu);
    bus.functions[0].gone = true;
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(before.gen_mask, 0x000F000F);
    CHECK_EQ(m.gen_mask, 0x0003000F);
  }
  {
    // A gone switch upstream port: the downstream port's parent cannot be read as an upstream port, so the downstream port is the
    // partner and the GPU's own link the ASIC side.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    bus.functions[1].gone = true;
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x000F000F);
    CHECK_EQ(m.mlw_mask, 0x003F003F);
  }
  {
    // A version 1 capability (no LNKCAP2): LNKCAP's speed field; the register at 0x2C is not read.
    Bus bus;
    board(bus, 4, 16, kGen4Vector);
    Bus::link(bus.functions[0], kRootPort, 2, 16, 0xFF, 1);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask >> 16, 0x3);
  }
  {
    // A GPU without the capability on its own link, behind no switch: the ASIC side is unknown (gen 1-3, x1-x16).
    Bus bus;
    Bus::link(bus.add(kRoot, kPciVendorAmd, 3), kRootPort, 4, 16, kGen4Vector);
    bus.add(kGpu, kPciVendorAti, -1);
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, 0x000F0007);
    CHECK_EQ(m.mlw_mask, 0x003F002F);
  }
  {
    // A bus with no functions at all: the device reads as on the root bus.
    Bus bus;
    const PcieMasks m = pcie_masks(bus, kGpu);
    CHECK_EQ(m.gen_mask, kCailDefaultGenMask);
  }
}

}  // namespace

int main() {
  test_link_cap();
  test_board_switch();
  test_other_topologies();
  test_unreadable();
  if (g_failed == 0) printf("AmdNavi2xPcieLinkTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
