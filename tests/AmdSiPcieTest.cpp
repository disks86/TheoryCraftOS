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

// Host test of PCIe link speed and ASPM (docs/Hardware/AMD/SouthernSeaIslands.md section 7.3) against FakeAmdSiGpu (the PCIE, PCIE port,
// PIF and SMC spaces, the clock registers) and a PCI configuration-space model with an upstream bridge and both PCI Express capabilities.
// Covered: the bridge search and its maximum speed; every skip rule; the 8 GT/s path with autonomous-width disable, width renegotiation, the
// ten equalisation rounds (with the link-control fields that the hardware disturbs restored), the "transactions pending" stop; the 5 GT/s
// path; the speed change and its time-out; both generations' register spaces; the ASPM steps with and without L1, PLL-off and CLKREQ, the
// Oland / Hainan differences, the GFX7 SMC-space clocks, the reverse-lane L0s rule, and "write only when the value changes".
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPcie.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCap = 0x80;   // where both functions keep their PCI Express capability

uint32_t key(PciAddress a) { return (uint32_t{a.bus} << 16) | (uint32_t{a.device} << 8) | a.function; }

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake amdsi pcie"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(order.size()); }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index >= order.size()) return false;
    *out = PciDeviceInfo{order[index], 0x1002, 0x6798, 3, 0, 0};
    return true;
  }
  uint32_t read32(PciAddress a, uint16_t offset) const override {
    auto f = config.find(key(a));
    if (f == config.end() || offset >= 4096) return 0xFFFFFFFFu;
    return f->second[offset / 4];
  }
  void write32(PciAddress a, uint16_t offset, uint32_t value) const override {
    writes.push_back({key(a), offset, value});
    auto f = config.find(key(a));
    if (f != config.end() && offset < 4096) {
      // The status halves of the two link-control dwords are write-one-to-clear in this model.
      uint32_t& word = f->second[offset / 4];
      if (offset == kCap + 0x10 || offset == kCap + 0x30) word = (value & 0xFFFF) | ((word & 0xFFFF0000u) & ~(value & 0xFFFF0000u));
      else word = value;
    }
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress a, uint8_t id) const override {
    if (id != kPciCapExpress) return 0;
    auto f = has_express.find(key(a));
    return f != has_express.end() && f->second ? kCap : 0;
  }

  void add(PciAddress a, bool bridge, uint8_t secondary = 0) {
    order.push_back(a);
    std::vector<uint32_t>& c = config[key(a)];
    c.assign(1024, 0);
    c[kPciHeaderTypeDword / 4] = (bridge ? 1u : 0u) << 16;
    if (bridge) c[kPciBusNumbers / 4] = uint32_t{secondary} << 8;
    has_express[key(a)] = true;
  }
  uint32_t& at(PciAddress a, uint16_t offset) { return config[key(a)][offset / 4]; }

  struct W {
    uint32_t function;
    uint16_t offset;
    uint32_t value;
  };
  std::vector<PciAddress> order;
  mutable std::map<uint32_t, std::vector<uint32_t>> config;
  std::map<uint32_t, bool> has_express;
  mutable std::vector<W> writes;
};

constexpr PciAddress kBridge{0, 1, 0};
constexpr PciAddress kGpu{1, 0, 0};

struct Rig {
  explicit Rig(Chip chip_)
      : chip(chip_), gpu(chip_info(chip_).generation == Generation::Gfx6 ? Gen::Gfx6 : Gen::Gfx7),
        access(gpu.bar, chip_info(chip_).generation, time), pcie(access, chip_info(chip_), pci, kGpu) {
    pci.add(kBridge, true, 1);
    pci.add(kGpu, false);
    pci.add({0, 2, 0}, true, 2);   // another bridge, not upstream of the GPU
  }
  bool gfx6() const { return chip_info(chip).generation == Generation::Gfx6; }
  FakeAmdSiGpu::Space& lc_space() { return gfx6() ? gpu.pcie_port : gpu.pcie; }
  uint32_t lc_index(uint32_t gfx6_index) const { return gfx6() ? gfx6_index : 0x10010000u | gfx6_index; }
  uint32_t pcie_index(uint32_t gfx6_index) const { return gfx6() ? gfx6_index : (gfx6_index == 0x1C ? 0x1001001Cu : 0x1400000u | gfx6_index); }
  // Bridge speeds: the supported-speeds vector of link capabilities 2 (bit n = speed code n).
  void bridge_speeds(uint32_t vector, uint32_t max_speed = 0) {
    pci.at(kBridge, kCap + kPcieLinkCapabilities2) = vector;
    pci.at(kBridge, kCap + kPcieLinkCapabilities) = (pci.at(kBridge, kCap + kPcieLinkCapabilities) & ~0xFu) | max_speed;
  }
  // LC_INITIATE_LINK_SPEED_CHANGE clears itself when written.
  void self_clearing_speed_change() {
    const uint32_t speed = lc_index(0xA4);
    lc_space().store = [speed](uint32_t index, uint32_t value) { return index == speed ? value & ~(1u << 9) : value; };
  }

  Chip chip;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  FakePci pci;
  AmdSiPcie pcie;
};

uint32_t space_value(FakeAmdSiGpu& gpu, FakeAmdSiGpu::Space& space, uint32_t index) { return gpu.space_peek(space, index); }

uint32_t count_writes(FakeAmdSiGpu& gpu, FakeAmdSiGpu::Space& space, uint32_t index) {
  uint32_t n = 0;
  for (const auto& w : gpu.space_writes(space)) n += w.first == index;
  return n;
}

void test_bridge_search() {
  Rig rig(Chip::Tahiti);
  Optional<PciAddress> bridge = rig.pcie.upstream_bridge();
  CHECK(bridge.has_value() && bridge->bus == 0 && bridge->device == 1);
  // Maximum speed: the highest bit of the vector; without a vector, link capabilities.
  rig.bridge_speeds(0x0E);
  CHECK_EQ(rig.pcie.max_link_speed(kBridge), 3);
  rig.bridge_speeds(0x3E);
  CHECK_EQ(rig.pcie.max_link_speed(kBridge), 5);
  rig.bridge_speeds(0, 2);
  CHECK_EQ(rig.pcie.max_link_speed(kBridge), 2);
  rig.pci.has_express[key(kBridge)] = false;
  CHECK_EQ(rig.pcie.max_link_speed(kBridge), 0);
  // A GPU on the root bus has no upstream bridge.
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  FakePci pci;
  pci.add({0, 3, 0}, false);
  pci.add({0, 4, 0}, true, 5);
  AmdSiPcie root(access, chip_info(Chip::Tahiti), pci, {0, 3, 0});
  CHECK(!root.upstream_bridge());
  PcieOptions options;
  CHECK(root.raise_link_speed(options).status == PcieSpeedStatus::SkippedRootBus);
}

void test_speed_8gt(Chip chip) {
  Rig rig(chip);
  rig.bridge_speeds(0x0E);  // 2.5, 5 and 8 GT/s
  rig.self_clearing_speed_change();
  // Current rate 5 GT/s; link width control with renegotiation support and upconfigure disabled, width x4.
  rig.lc_space().values[rig.lc_index(0xA4)] = (1u << 13) | (1u << 6);
  rig.lc_space().values[rig.lc_index(0xA2)] = 3 | (1u << 9) | (1u << 13);
  // Operating width x4 (3), detected x16 (6).
  FakeAmdSiGpu::Space& pcie_space = rig.gpu.pcie;
  pcie_space.values[rig.pcie_index(0x28)] = (3u << 2) | (6u << 5);
  // Link control 2 of both ends: compliance off, transmit margin 2; the link status halves have write-one-to-clear bits set.
  rig.pci.at(kBridge, kCap + 0x30) = (2u << 7) | (1u << 21);
  rig.pci.at(kGpu, kCap + 0x30) = (2u << 7) | 2u;
  rig.pci.at(kBridge, kCap + 0x10) = (1u << 30);
  // Every redo-equalisation request disturbs Enter Compliance and the transmit margin on both ends (what 2.3 restores).
  const uint32_t cntl4 = rig.lc_index(0xB6);
  const uint32_t speed = rig.lc_index(0xA4);
  FakePci* pci = &rig.pci;
  int redo = 0;
  rig.lc_space().store = [cntl4, speed, pci, &redo](uint32_t index, uint32_t value) {
    if (index == speed) return value & ~(1u << 9);
    if (index == cntl4 && (value & (1u << 5))) {
      ++redo;
      pci->at(kBridge, kCap + 0x30) |= (1u << 4) | (7u << 7);
      pci->at(kGpu, kCap + 0x30) |= (1u << 4) | (7u << 7);
      return value & ~(1u << 5);   // the model runs the equalisation at once and clears the request
    }
    return value;
  };
  PcieOptions options;
  const uint64_t before = rig.time.total_delay_us();
  PcieSpeedResult r = rig.pcie.raise_link_speed(options);
  CHECK(r.status == PcieSpeedStatus::Raised);
  CHECK_EQ(r.previous_rate, 1);
  CHECK_EQ(r.target_rate, 2);
  CHECK(r.width_renegotiated);
  CHECK_EQ(r.equalisation_rounds, 10);
  CHECK(!r.stopped_on_pending);
  CHECK_EQ(redo, 10);
  CHECK(rig.time.total_delay_us() - before >= 10 * kPcieEqualisationWaitUs);
  // 2.2: width = detected, upconfigure support, renegotiate, reconfigure now; upconfigure disable cleared.
  CHECK_EQ(space_value(rig.gpu, rig.lc_space(), rig.lc_index(0xA2)), 6u | (1u << 9) | (1u << 12) | (1u << 10) | (1u << 8));
  // 2.1: autonomous width disable on both ends (the rounds restore the value saved after it was set).
  CHECK((rig.pci.at(kBridge, kCap + 0x10) & kPcieLinkControlHawd) != 0);
  CHECK((rig.pci.at(kGpu, kCap + 0x10) & kPcieLinkControlHawd) != 0);
  // The bridge's write-one-to-clear link status bit survived every link-control write (status half written 0).
  CHECK((rig.pci.at(kBridge, kCap + 0x10) & (1u << 30)) != 0);
  CHECK((rig.pci.at(kBridge, kCap + 0x30) & (1u << 21)) != 0);
  for (const FakePci::W& w : rig.pci.writes) CHECK_EQ(w.value >> 16, 0);
  // 2.3: Enter Compliance and the transmit margin restored on both ends after every round.
  CHECK_EQ(rig.pci.at(kBridge, kCap + 0x30) & 0x3F0, 2u << 7);
  // Step 4: target link speed 3 (8 GT/s) in the GPU's link control 2; the margin restored.
  CHECK_EQ(rig.pci.at(kGpu, kCap + 0x30) & 0x3FF, (2u << 7) | 3u);
  // LC_CNTL4: quiesce set, redo requested, quiesce cleared in each round.
  CHECK_EQ(space_value(rig.gpu, rig.lc_space(), cntl4) & (1u << 13), 0);
  CHECK_EQ(count_writes(rig.gpu, rig.lc_space(), cntl4), 30);
  // Step 3 and 5: software change forced on, hardware off, software-disable cleared; the initiate bit was written and cleared.
  const uint32_t sc = space_value(rig.gpu, rig.lc_space(), speed);
  CHECK((sc & (1u << 5)) && (sc & (1u << 8)) && !(sc & (1u << 6)) && !(sc & (1u << 9)));
  bool initiated = false;
  for (const auto& w : rig.gpu.space_writes(rig.lc_space())) initiated |= w.first == speed && (w.second & (1u << 9));
  CHECK(initiated);
}

void test_speed_paths() {
  // Transactions pending: the rounds stop at once.
  {
    Rig rig(Chip::Pitcairn);
    rig.bridge_speeds(0x0E);
    rig.self_clearing_speed_change();
    rig.pci.at(kGpu, kCap + kPcieDeviceControl) = kPcieDeviceStatusTransactionsPending;
    PcieSpeedResult r = rig.pcie.raise_link_speed(PcieOptions{});
    CHECK(r.status == PcieSpeedStatus::Raised);
    CHECK(r.stopped_on_pending);
    CHECK_EQ(r.equalisation_rounds, 0);
    CHECK_EQ(count_writes(rig.gpu, rig.lc_space(), 0xB6), 0);
    CHECK(!r.width_renegotiated);  // operating width not below the detected one
  }
  // A 5 GT/s bridge (no vector, link capabilities 2): no equalisation, target 2 in link control 2.
  {
    Rig rig(Chip::CapeVerde);
    rig.bridge_speeds(0, 2);
    rig.self_clearing_speed_change();
    PcieSpeedResult r = rig.pcie.raise_link_speed(PcieOptions{});
    CHECK(r.status == PcieSpeedStatus::Raised);
    CHECK_EQ(r.target_rate, 1);
    CHECK_EQ(r.equalisation_rounds, 0);
    CHECK_EQ(count_writes(rig.gpu, rig.lc_space(), 0xB6), 0);
    CHECK_EQ(rig.pci.at(kGpu, kCap + 0x30) & 0xF, 2);
    CHECK((rig.pci.at(kGpu, kCap + 0x10) & kPcieLinkControlHawd) == 0);
  }
  // Already at the bridge's rate: nothing written.
  {
    Rig rig(Chip::CapeVerde);
    rig.bridge_speeds(0x06);
    rig.lc_space().values[0xA4] = 1u << 13;
    PcieSpeedResult r = rig.pcie.raise_link_speed(PcieOptions{});
    CHECK(r.status == PcieSpeedStatus::AlreadyAtTarget);
    CHECK_EQ(count_writes(rig.gpu, rig.lc_space(), 0xA4), 0);
    CHECK(rig.pci.writes.empty());
  }
  // The skips.
  {
    Rig rig(Chip::Oland);
    rig.bridge_speeds(0x02);  // 2.5 GT/s only
    CHECK(rig.pcie.raise_link_speed(PcieOptions{}).status == PcieSpeedStatus::SkippedBridgeSpeed);
    rig.bridge_speeds(0x1E);  // 16 GT/s: neither 5 nor 8
    CHECK(rig.pcie.raise_link_speed(PcieOptions{}).status == PcieSpeedStatus::SkippedBridgeSpeed);
    rig.bridge_speeds(0x0E);
    PcieOptions off;
    off.raise_speed = false;
    CHECK(rig.pcie.raise_link_speed(off).status == PcieSpeedStatus::SkippedOption);
    rig.pci.has_express[key(kGpu)] = false;
    CHECK(rig.pcie.raise_link_speed(PcieOptions{}).status == PcieSpeedStatus::SkippedNotPcie);
    rig.pci.has_express[key(kGpu)] = true;
    rig.pci.has_express[key(kBridge)] = false;
    CHECK(rig.pcie.raise_link_speed(PcieOptions{}).status == PcieSpeedStatus::SkippedNotPcie);
    CHECK(rig.gpu.space_writes(rig.lc_space()).empty());
    CHECK(rig.pci.writes.empty());
  }
  {
    Rig rig(Chip::Kaveri);
    rig.bridge_speeds(0x0E);
    CHECK(rig.pcie.raise_link_speed(PcieOptions{}).status == PcieSpeedStatus::SkippedApu);
    CHECK(!rig.pcie.program_aspm(PcieOptions{}).done);
    CHECK(rig.gpu.space_writes(rig.gpu.pcie).empty());
  }
  // The initiate bit never clears: time-out after the register time-out.
  {
    Rig rig(Chip::Hainan);
    rig.bridge_speeds(0x06);
    const uint64_t before = rig.time.now_us();
    PcieSpeedResult r = rig.pcie.raise_link_speed(PcieOptions{});
    CHECK(r.status == PcieSpeedStatus::Timeout);
    CHECK(rig.time.now_us() - before >= kRegisterTimeoutPolls);
    CHECK(pcie_speed_status_name(r.status) != nullptr);
  }
}

void test_aspm_gfx6(Chip chip) {
  Rig rig(chip);
  const bool oland_hainan = chip == Chip::Oland || chip == Chip::Hainan;
  // Starting values with the fields to change set to something else.
  rig.gpu.pcie_port.values[0xA3] = 0x12345611u & ~0x1FFu;   // N_FTS field 0x12 (not all ones)
  rig.gpu.pcie_port.values[0xA0] = (3u << 8) | (5u << 12) | 1u;
  rig.gpu.pif0.values[0x12] = 7u << 24;
  rig.gpu.pif1.values[0x13] = 5u << 24;
  rig.gpu.pif0.values[0x17] = 7u << 24;
  rig.gpu.pif1.values[0x18] = 7u << 24;
  rig.gpu.pif0.values[0x10] = 7u << 17;
  rig.gpu.pif1.values[0x10] = 1u << 17;
  rig.gpu.bar.poke(0x66C, 0x00FF00FF);
  rig.gpu.bar.poke(0x670, 0x0000FFFF);
  rig.gpu.bar.poke(0x660, 0x6);
  rig.gpu.bar.poke(0x664, 0x108);
  rig.gpu.bar.poke(0x65C, 0x12345);
  rig.gpu.bar.poke(0x618, 3u << 26 | 1u);
  rig.pci.at(kBridge, kCap + kPcieLinkCapabilities) = kPcieLinkCapClockPm;
  PcieAspmResult r = rig.pcie.program_aspm(PcieOptions{});
  CHECK(r.done && r.l0s && r.l1 && r.pll_off && r.clkreq && !r.l0s_reverted);
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA3) & 0x1FF, 0x124);
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA3) & 0xFFFFFE00u, 0x12345611u & ~0x1FFu & 0xFFFFFE00u);
  CHECK(space_value(rig.gpu, rig.gpu.pcie_port, 0xB5) & (1u << 30));
  CHECK(space_value(rig.gpu, rig.gpu.pcie, 0x40) & (1u << 6));
  // LC_CNTL: L0s and L1 inactivity 7, PMI_TO_L1_DIS clear, other bits kept.
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA0), (7u << 8) | (7u << 12) | 1u);
  // Step 5: both PHYs, registers 0x12 and 0x13: TXS2 and OFF = 7; ramp-up times cleared except on Oland and Hainan.
  FakeAmdSiGpu::Space* phys[2] = {&rig.gpu.pif0, &rig.gpu.pif1};
  for (FakeAmdSiGpu::Space* phy : phys) {
    for (uint32_t reg : {0x12u, 0x13u}) {
      const uint32_t v = space_value(rig.gpu, *phy, reg);
      CHECK_EQ(v & 0x1F80, 0x1F80);
      if (!oland_hainan) CHECK_EQ(v & (7u << 24), 0);
    }
    for (uint32_t reg : {0x17u, 0x18u}) {
      const uint32_t v = space_value(rig.gpu, *phy, reg);
      if (!oland_hainan) CHECK_EQ(v & (7u << 24), 0);
    }
    // Step 6: LS2_EXIT_TIME 0, or 5 on Oland and Hainan.
    CHECK_EQ((space_value(rig.gpu, *phy, 0x10) >> 17) & 7, oland_hainan ? 5u : 0u);
  }
  if (oland_hainan) {
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pif0, 0x12) & (7u << 24), 7u << 24);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pif1, 0x18) & (7u << 24), 7u << 24);
  }
  CHECK_EQ((space_value(rig.gpu, rig.gpu.pcie_port, 0xA2) >> 21) & 3, 3);
  // Step 7: CLKREQ.
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xB1) & (3u << 17), 3u << 17);
  CHECK_EQ(rig.gpu.bar.peek(0x66C), 0x00FF0101u);
  CHECK_EQ(rig.gpu.bar.peek(0x670), 0x00000101u);
  CHECK_EQ(rig.gpu.bar.peek(0x660), 0x2u);
  CHECK_EQ(rig.gpu.bar.peek(0x664), 0x100u);
  CHECK_EQ(rig.gpu.bar.peek(0x65C), 0x10445u);
  CHECK_EQ(rig.gpu.bar.peek(0x618), 1u);
  // Step 8.
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x1C) & 0xD0000, 0xD0000);
  // Again: everything already holds its value, so nothing is written.
  const size_t port = rig.gpu.space_writes(rig.gpu.pcie_port).size();
  const size_t pcie = rig.gpu.space_writes(rig.gpu.pcie).size();
  const size_t p0 = rig.gpu.space_writes(rig.gpu.pif0).size();
  const size_t p1 = rig.gpu.space_writes(rig.gpu.pif1).size();
  const uint64_t mmio = rig.gpu.bar.writes_to(0x66C).size() + rig.gpu.bar.writes_to(0x618).size();
  r = rig.pcie.program_aspm(PcieOptions{});
  CHECK(r.done);
  CHECK_EQ(rig.gpu.space_writes(rig.gpu.pcie_port).size(), port);
  CHECK_EQ(rig.gpu.space_writes(rig.gpu.pcie).size(), pcie);
  CHECK_EQ(rig.gpu.space_writes(rig.gpu.pif0).size(), p0);
  CHECK_EQ(rig.gpu.space_writes(rig.gpu.pif1).size(), p1);
  CHECK_EQ(rig.gpu.bar.writes_to(0x66C).size() + rig.gpu.bar.writes_to(0x618).size(), mmio);
}

void test_aspm_options() {
  // Without L1: L0s 7, PMI_TO_L1_DIS set, L1 inactivity 0; no PIF or CLKREQ step; step 8 still.
  {
    Rig rig(Chip::Tahiti);
    rig.gpu.pcie_port.values[0xA0] = 9u << 12;
    rig.pci.at(kBridge, kCap + kPcieLinkCapabilities) = kPcieLinkCapClockPm;
    PcieOptions o;
    o.l1 = false;
    PcieAspmResult r = rig.pcie.program_aspm(o);
    CHECK(r.done && !r.pll_off && !r.clkreq);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA0), (7u << 8) | (1u << 16));
    CHECK(rig.gpu.space_writes(rig.gpu.pif0).empty());
    CHECK(rig.gpu.space_writes(rig.gpu.pif1).empty());
    CHECK_EQ(count_writes(rig.gpu, rig.gpu.pcie_port, 0xB1), 0);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x1C) & 0xD0000, 0xD0000);
  }
  // Without L0s: L0s inactivity 0, L1 7.
  {
    Rig rig(Chip::Tahiti);
    PcieOptions o;
    o.l0s = false;
    rig.pcie.program_aspm(o);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA0), 7u << 12);
  }
  // L1 without PLL-off: no PIF writes.
  {
    Rig rig(Chip::Tahiti);
    PcieOptions o;
    o.pll_off_in_l1 = false;
    PcieAspmResult r = rig.pcie.program_aspm(o);
    CHECK(r.l1 && !r.pll_off);
    CHECK(rig.gpu.space_writes(rig.gpu.pif0).empty());
  }
  // The bridge without clock power management, CLKREQ off, or the GPU on the root bus: no CLKREQ step.
  {
    Rig rig(Chip::Tahiti);
    PcieAspmResult r = rig.pcie.program_aspm(PcieOptions{});
    CHECK(r.pll_off && !r.clkreq);
    CHECK_EQ(count_writes(rig.gpu, rig.gpu.pcie_port, 0xB1), 0);
    CHECK(rig.gpu.bar.writes_to(0x66C).empty());
    rig.pci.at(kBridge, kCap + kPcieLinkCapabilities) = kPcieLinkCapClockPm;
    PcieOptions o;
    o.clkreq = false;
    CHECK(!rig.pcie.program_aspm(o).clkreq);
  }
  // ASPM disabled, or not PCI Express: nothing.
  {
    Rig rig(Chip::Tahiti);
    PcieOptions o;
    o.aspm = false;
    CHECK(!rig.pcie.program_aspm(o).done);
    rig.pci.has_express[key(kGpu)] = false;
    CHECK(!rig.pcie.program_aspm(PcieOptions{}).done);
    CHECK(rig.gpu.space_writes(rig.gpu.pcie_port).empty());
  }
  // Step 9: N_FTS all ones and both reverse bits: L0s inactivity cleared again.
  {
    Rig rig(Chip::Pitcairn);
    rig.gpu.pcie_port.values[0xA3] = 0xFFu << 24;
    rig.gpu.pcie.values[0x28] = 3;
    PcieAspmResult r = rig.pcie.program_aspm(PcieOptions{});
    CHECK(r.l0s_reverted);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA0) & (0xFu << 8), 0);
    CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie_port, 0xA0) & (0xFu << 12), 7u << 12);
    // Only one reverse bit: kept.
    Rig other(Chip::Pitcairn);
    other.gpu.pcie_port.values[0xA3] = 0xFFu << 24;
    other.gpu.pcie.values[0x28] = 1;
    CHECK(!other.pcie.program_aspm(PcieOptions{}).l0s_reverted);
  }
}

void test_aspm_gfx7() {
  Rig rig(Chip::Bonaire);
  rig.pci.at(kBridge, kCap + kPcieLinkCapabilities) = kPcieLinkCapClockPm;
  rig.gpu.pcie.values[0x1100012] = 7u << 24;
  rig.gpu.smc_poke(0xC05001A8, 0xFFFF);
  rig.gpu.smc_poke(0xC05001AC, 0xFFFF);
  rig.gpu.smc_poke(0xC05001A0, 0x4);
  rig.gpu.smc_poke(0xC05001A4, 0x8);
  rig.gpu.smc_poke(0xC050019C, 0xFF00);
  PcieAspmResult r = rig.pcie.program_aspm(PcieOptions{});
  CHECK(r.done && r.pll_off && r.clkreq);
  // Everything in the one PCIE space with the GFX7 indices.
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x100100A3) & 0x1FF, 0x124);
  CHECK(space_value(rig.gpu, rig.gpu.pcie, 0x100100B5) & (1u << 30));
  CHECK(space_value(rig.gpu, rig.gpu.pcie, 0x1400040) & (1u << 6));
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x100100A0), (7u << 8) | (7u << 12));
  // PIF power states in the PCIE space, the ramp-up time not touched.
  for (uint32_t reg : {0x1100012u, 0x1100013u, 0x2100012u, 0x2100013u}) CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, reg) & 0x1F80, 0x1F80);
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x1100012) & (7u << 24), 7u << 24);
  CHECK_EQ((space_value(rig.gpu, rig.gpu.pcie, 0x100100A2) >> 21) & 3, 3);
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x100100B1) & (3u << 17), 3u << 17);
  CHECK_EQ(space_value(rig.gpu, rig.gpu.pcie, 0x1001001C) & 0xD0000, 0xD0000);
  // The clocks of step 7 in the SMC space; SPLL_CNTL_MODE not touched.
  CHECK_EQ(rig.gpu.smc_peek(0xC05001A8), 0x0101u);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001AC), 0x0101u);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001A0), 0u);
  CHECK_EQ(rig.gpu.smc_peek(0xC05001A4), 0u);
  CHECK_EQ(rig.gpu.smc_peek(0xC050019C), 0x0400u);
  CHECK(rig.gpu.bar.writes_to(0x618).empty());
  // No GFX6 PHY space exists on GFX7: nothing went there.
  CHECK(rig.gpu.space_writes(rig.gpu.pif0).empty());
  CHECK(rig.gpu.space_writes(rig.gpu.pcie_port).empty());
}

}  // namespace

int main() {
  test_bridge_search();
  test_speed_8gt(Chip::Tahiti);
  test_speed_8gt(Chip::Bonaire);
  test_speed_8gt(Chip::Hawaii);
  test_speed_paths();
  test_aspm_gfx6(Chip::Tahiti);
  test_aspm_gfx6(Chip::CapeVerde);
  test_aspm_gfx6(Chip::Oland);
  test_aspm_gfx6(Chip::Hainan);
  test_aspm_options();
  test_aspm_gfx7();
  if (g_failed != 0) {
    printf("AmdSiPcieTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiPcieTest: all passed\n");
  return 0;
}
