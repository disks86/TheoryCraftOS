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

// AGP of the R300 and R400 groups (AMD/R300/AmdR300Agp) against a fake bridge and a register model: docs/Hardware/AMD/R300.PowerAgp.md
// section 7 (the option, when AGP is used, the capability word with AGP_STATUS, default and requested rates, the mode word, the quirk
// table compared entry by entry with the companion, every failure releasing the bridge, the fall-back bus, resume).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Agp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
using amd_radeon::AgpStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Quirk {
  uint16_t hv, hd, gv, gd, sv, sd;
  uint8_t rate;
};
constexpr Quirk kCompanionQuirks[] = {
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300AgpQuirks.inc"
};

class FakeBridge final : public amd_radeon::IAmdRadeonAgpBridge {
 public:
  amd_radeon::AgpBridgeInfo info;
  bool acquire_ok = true, enable_ok = true;
  std::vector<std::string> log;
  std::vector<uint32_t> modes;
  int held = 0;
  bool acquire(amd_radeon::AgpBridgeInfo* out) override {
    log.push_back("acquire");
    if (!acquire_ok) return false;
    ++held;
    *out = info;
    return true;
  }
  bool enable(uint32_t mode) override {
    log.push_back("enable");
    modes.push_back(mode);
    return enable_ok;
  }
  void release() override {
    log.push_back("release");
    --held;
  }
};

AmdR300Chip make(uint16_t id, bool agp_requested, uint16_t sv = 0, uint16_t sd = 0) {
  BusFacts bus;
  bus.agp_capability = true;
  bus.agp_requested = agp_requested;
  bus.subsystem_vendor = sv;
  bus.subsystem_device = sd;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

struct Rig {
  explicit Rig(const AmdR300Chip& c) : chip(c), model("mmio", 0x10000), access(model, chip, time) {}
  AmdR300Chip chip;
  RegisterModel model;
  FakeDriverTime time;
  AmdR300Access access;
};

void test_option() {
  CHECK(agp_mode_option(-1) == -1 && agp_mode_option(0) == 0 && agp_mode_option(8) == 8 && agp_mode_option(4) == 4);
  CHECK(agp_mode_option(3) == 0 && agp_mode_option(16) == 0 && agp_mode_option(-2) == 0);
  CHECK(!agp_option_requests_agp(kAgpModeDefault) && agp_option_requests_agp(0) && agp_option_requests_agp(7));
  // Off by default: an AGP card then runs with its PCI GART (R300) or PCIE GART (R423 behind its bridge chip).
  CHECK(make(0x4E44, false).gart_kind() == GartKind::Pci && make(0x5548, false).gart_kind() == GartKind::Pcie);
  CHECK(make(0x4E44, true).gart_kind() == GartKind::Agp);
  BusFacts bus = make(0x4E44, true).bus_facts();
  AmdR300Chip fallback;
  CHECK(AmdR300Chip::identify(0x4E44, agp_fallback_bus(bus), &fallback) && fallback.gart_kind() == GartKind::Pci);
  // IGPs never use AGP.
  CHECK(make(0x5A41, true).bus_type() != BusType::Agp);
}

void test_quirk_table() {
  ArrayView<const amd_radeon::AgpQuirk> list = amd_radeon::agp_quirks();
  CHECK(list.size() == sizeof(kCompanionQuirks) / sizeof(kCompanionQuirks[0]) && list.size() == 27);
  for (uint32_t i = 0; i < list.size() && i < 27; ++i) {
    const Quirk& q = kCompanionQuirks[i];
    const amd_radeon::AgpQuirk& r = list[i];
    CHECK(r.host_vendor == q.hv && r.host_device == q.hd && r.gpu_vendor == q.gv && r.gpu_device == q.gd && r.subsystem_vendor == q.sv &&
          r.subsystem_device == q.sd && r.rate == q.rate);
  }
}

void test_refusals() {
  {
    Rig rig(make(0x4E44, false));
    FakeBridge bridge;
    AmdR300Agp agp(rig.access, &bridge);
    MemoryInputs in;
    CHECK(agp.start(0, &in) == AgpStatus::NotAgp && bridge.log.empty() && !agp.enabled() && agp.mode() == 0);
  }
  {
    Rig rig(make(0x4E44, true));
    FakeBridge bridge;
    AmdR300Agp agp(rig.access, &bridge);
    MemoryInputs in;
    CHECK(agp.start(-1, &in) == AgpStatus::Disabled && bridge.log.empty());
    AmdR300Agp none(rig.access, nullptr);
    CHECK(none.start(0, &in) == AgpStatus::NoBridge && none.resume() == AgpStatus::NotEnabled);
    bridge.acquire_ok = false;
    CHECK(agp.start(0, &in) == AgpStatus::NoBridge && bridge.held == 0);
    bridge.acquire_ok = true;
    bridge.info.aperture_bytes = 16u << 20;
    CHECK(agp.start(0, &in) == AgpStatus::SmallAperture && bridge.held == 0 && in.agp_size == 0);
    bridge.info.aperture_bytes = 64u << 20;
    bridge.info.mode = 0x7;
    bridge.enable_ok = false;
    CHECK(agp.start(0, &in) == AgpStatus::EnableFailed && bridge.held == 0 && !agp.enabled());
    CHECK(agp.resume() == AgpStatus::NotEnabled);
  }
}

void test_negotiation() {
  {
    // R300, AGP 3.0 bridge with 8x: the chip's AGP_STATUS takes part (OR 0x08, AND with the bridge).
    Rig rig(make(0x4E44, true));
    rig.model.poke(0x0F5C, 0x7);
    FakeBridge bridge;
    // Only the rate bits: RadeonKmsCore builds the mode word from the capability word, the companion (7.2 step 6) from the bridge's
    // word; they differ only in the other bits (integration request R1 in the status file).
    bridge.info.mode = 0x0000000B;
    bridge.info.aperture_base = 0xE0000000;
    bridge.info.aperture_bytes = 256u << 20;
    AmdR300Agp agp(rig.access, &bridge);
    MemoryInputs in;
    CHECK(agp.start(0, &in) == AgpStatus::Ok && agp.enabled() && agp.mode() == 8);
    CHECK(in.agp_base == 0xE0000000 && in.agp_size == (256u << 20));
    CHECK(bridge.modes.size() == 1 && bridge.modes[0] == 0x0000000Au);   // (0x7 | 8) & bridge = 0xB: v3, 8x; fast writes off
    CHECK(rig.model.read_count(0x0F5C) == 1 && bridge.held == 1);
    // Requested 4x on AGP 3.0.
    agp.stop();
    CHECK(bridge.held == 0 && !agp.enabled());
    CHECK(agp.start(4, &in) == AgpStatus::Ok && agp.mode() == 4 && agp.setup().forced && bridge.modes.back() == 0x9u);
    // Resume: negotiated again, same aperture.
    CHECK(agp.resume() == AgpStatus::Ok && bridge.modes.back() == 0x9u && bridge.held == 1);
    // An aperture that moved is refused and the bridge released.
    bridge.info.aperture_base = 0xD0000000;
    CHECK(agp.resume() == AgpStatus::NoBridge && !agp.enabled() && bridge.held == 0);
    agp.stop();
  }
  {
    // R350 on an AGP 2.0 bridge: 2x by default; 8x requested is invalid and the default is kept.
    Rig rig(make(0x4E48, true));
    rig.model.poke(0x0F5C, 0x3);
    FakeBridge bridge;
    bridge.info.mode = 0x17;
    bridge.info.aperture_bytes = 64u << 20;
    AmdR300Agp agp(rig.access, &bridge);
    MemoryInputs in;
    CHECK(agp.start(8, &in) == AgpStatus::Ok && agp.mode() == 2 && agp.setup().forced_invalid && bridge.modes.back() == 0x2u);
    agp.stop();
  }
  {
    // R420 group: the bridge's mode word alone (no AGP_STATUS read), and a quirk entry (Intel 2570, 1002:4A4E, 1028:5106 -> 4x).
    Rig rig(make(0x4A4E, true, 0x1028, 0x5106));
    rig.model.poke(0x0F5C, 0);
    FakeBridge bridge;
    bridge.info.mode = 0x0000000B;
    bridge.info.aperture_bytes = 128u << 20;
    bridge.info.host_vendor = 0x8086;
    bridge.info.host_device = 0x2570;
    AmdR300Agp agp(rig.access, &bridge);
    MemoryInputs in;
    CHECK(agp.start(0, &in) == AgpStatus::Ok && agp.mode() == 4 && agp.setup().quirk);
    CHECK(rig.model.read_count(0x0F5C) == 0);
    agp.stop();
    // Another card: no quirk, 8x.
    Rig other(make(0x4A4E, true, 0x1028, 0x0001));
    AmdR300Agp agp2(other.access, &bridge);
    CHECK(agp2.start(0, &in) == AgpStatus::Ok && agp2.mode() == 8 && !agp2.setup().quirk);
    agp2.stop();
    CHECK(bridge.held == 0);
  }
}

}  // namespace

int main() {
  test_option();
  test_quirk_table();
  test_refusals();
  test_negotiation();
  if (g_failed != 0) {
    printf("AmdR300AgpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300AgpTest: all passed\n");
  return 0;
}
