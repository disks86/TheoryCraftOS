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

// Host test of the host1x engines (Tegra.md 4.3, 5.8, 6.5, 7.4, 7.5, 8.1, 8.3, 8.4, 13, 15.1, 16): the power sequences of gr2d, gr3d, VIC, NVDEC,
// NVJPG, NVENC and OFA as exact orders of resource calls, waits and register writes; the Falcon boot of 8.3 against the engine model of
// tests/FakeNvTegraEngine.hpp (what lands in IMEM and DMEM); VIC's FCE methods, stream IDs and context isolation rule; the Tegra264 VIC RISC-V start;
// the Tegra234 NVDEC boot ROM from carveout 1 with its reset pulse, power and clock gating; OFA's safety RAM; the activity monitor; every timeout;
// every resource failure undone; firmware missing, bad, and memory running out at every allocation; counted power, suspend and resume.
//
// Run: tests/run_host_tests.sh NvTegraEngineTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraEngine.hpp"
#include "FakeNvTegraFirmware.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngineRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Kind = NvTegraEngineKind;
using RefKind = driver::PlatformReferenceKind;

class FakeCarveouts final : public INvTegraCarveouts {
 public:
  bool carveout_base(uint32_t index, uint64_t* base) override {
    asked = index;
    if (!known) return false;
    *base = 0x8'4000'0000ull;
    return true;
  }
  bool known = true;
  uint32_t asked = 0;
};

const char* compatible_of(Kind kind, NvTegraSoc soc) {
  switch (kind) {
    case Kind::Gr2d: return soc == NvTegraSoc::Tegra30 ? "nvidia,tegra30-gr2d" : "nvidia,tegra20-gr2d";
    case Kind::Gr3d: return soc == NvTegraSoc::Tegra30 ? "nvidia,tegra30-gr3d" : "nvidia,tegra20-gr3d";
    case Kind::Vic: return "nvidia,tegra210-vic";
    case Kind::NvDec: return "nvidia,tegra210-nvdec";
    case Kind::NvJpg:
    case Kind::NvJpg1: return "nvidia,tegra210-nvjpg";
    case Kind::NvEnc: return "nvidia,tegra210-nvenc";
    case Kind::Ofa: return "nvidia,tegra234-ofa";
  }
  return "";
}

struct Rig {
  EventLog log;
  DmaArena arena;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeNvTegraEngine model{arena, &log};
  CountingFirmware firmware;
  FakeCarveouts carveouts;
  driver::PlatformDevice node;
  NvTegraEngine engine;
  NvTegraEngine::Config config;
  NvTegraSoc soc;
  Kind kind;

  Rig(NvTegraSoc s, Kind k, uint32_t stream_id = kStreamIdBypass) : soc(s), kind(k) {
    node = FakePlatformBus::make("engine@54340000", compatible_of(k, s));
    FakePlatformBus::add_range(node, "", 0x54340000, 0x40000);
    switch (k) {
      case Kind::Gr2d:
        FakePlatformBus::add_reference(node, RefKind::Clock, "", 1, {21});
        FakePlatformBus::add_reference(node, RefKind::Reset, "2d", 1, {21});
        FakePlatformBus::add_reference(node, RefKind::Reset, "mc", 2, {33});
        break;
      case Kind::Gr3d:
        if (s == NvTegraSoc::Tegra30) {
          FakePlatformBus::add_reference(node, RefKind::Clock, "3d", 1, {24});
          FakePlatformBus::add_reference(node, RefKind::Clock, "3d2", 1, {98});
          for (const char* r : {"3d", "3d2", "mc", "mc2"}) FakePlatformBus::add_reference(node, RefKind::Reset, r, 1, {1});
          FakePlatformBus::add_reference(node, RefKind::PowerDomain, "3d0", 3, {0});
          FakePlatformBus::add_reference(node, RefKind::PowerDomain, "3d1", 3, {1});
        } else {
          FakePlatformBus::add_reference(node, RefKind::Clock, "", 1, {24});
          for (const char* r : {"3d", "mc"}) FakePlatformBus::add_reference(node, RefKind::Reset, r, 1, {1});
        }
        break;
      case Kind::Vic:
        FakePlatformBus::add_reference(node, RefKind::Clock, "vic", 1, {178});
        FakePlatformBus::add_reference(node, RefKind::Reset, "vic", 1, {178});
        break;
      case Kind::NvDec:
        FakePlatformBus::add_reference(node, RefKind::Clock, "nvdec", 1, {83});
        if (s == NvTegraSoc::Tegra234) {
          FakePlatformBus::add_reference(node, RefKind::Clock, "fuse", 1, {40});
          FakePlatformBus::add_reference(node, RefKind::Clock, "tsec_pka", 1, {41});
        }
        FakePlatformBus::add_reference(node, RefKind::Reset, "nvdec", 1, {83});
        break;
      case Kind::NvJpg:
      case Kind::NvJpg1: FakePlatformBus::add_reference(node, RefKind::Clock, "nvjpg", 1, {195}); break;
      case Kind::NvEnc: FakePlatformBus::add_reference(node, RefKind::Clock, "nvenc", 1, {219}); break;
      case Kind::Ofa: FakePlatformBus::add_reference(node, RefKind::Clock, "ofa", 1, {220}); break;
    }
    // A clock going away or a reset asserted resets the core.
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (!strcmp(call, "clock_disable") || !strcmp(call, "reset_assert")) model.power_cycle();
    };
    config.device = &node;
    config.soc = soc_info(s);
    config.kind = k;
    config.registers = &model;
    config.resources = &resources;
    config.time = &time;
    config.allocator = &arena;
    config.firmware = &firmware;
    config.carveouts = &carveouts;
    config.stream_id = stream_id;
    config.boot_rom = NvTegraBootRomOffsets{0x1000, 0x2000, 0x3000, 0x10000, 0x20000, 0x40000};
    const char* name = engine_firmware(k, s);
    if (name) firmware.images[name] = make_falcon_image(vic_layout());
  }

  FalconImageLayout vic_layout() const {
    FalconImageLayout l;
    l.vic = kind == Kind::Vic;
    return l;
  }
  bool init() { return engine.initialize(config); }
  std::vector<std::string> writes() const {
    std::vector<std::string> w;
    for (const std::string& e : log.events) if (e.rfind("w ", 0) == 0) w.push_back(e);
    return w;
  }
  std::string res(const char* call, const char* name) const { return std::string(call) + " engine@54340000 " + name; }
};

std::string w(uint32_t offset, uint64_t value) { return "w " + hex(offset) + " " + hex(value); }

// The Falcon part of 8.3 for the test image (payload at 0x100: code 0x180 bytes in 2 chunks, data 0x300 bytes in 3).
std::vector<std::string> falcon_boot_writes(uint64_t iova) {
  std::vector<std::string> v = {w(0x110c, 0), w(0x1110, (iova + 0x100) >> 8)};
  for (uint32_t at = 0; at < 0x300; at += 0x100) {
    v.push_back(w(0x1114, at));
    v.push_back(w(0x111c, 0x200 + at));
    v.push_back(w(0x1118, 0x1600));
  }
  for (uint32_t at = 0; at < 0x180; at += 0x100) {
    v.push_back(w(0x1114, at));
    v.push_back(w(0x111c, at));
    v.push_back(w(0x1118, 0x1610));
  }
  v.push_back(w(0x1010, 0xfff2));
  v.push_back(w(0x101c, 0xfff0));
  v.push_back(w(0x1048, 3));
  v.push_back(w(0x1104, 0));
  v.push_back(w(0x1100, 2));
  return v;
}

bool memory_holds(const std::vector<uint8_t>& memory, uint32_t image_offset, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i)
    if (memory[i] != image_pattern(image_offset + i)) return false;
  return true;
}

void test_matching() {
  driver::PlatformDevice d = FakePlatformBus::make("vic@54340000", "nvidia,tegra124-vic");
  CHECK(engine_for_device(d) && engine_for_device(d)->kind == Kind::Vic);
  d = FakePlatformBus::make("x", "nvidia,tegra210-dc");
  CHECK(!engine_for_device(d));
  CHECK(engine_kind_for_class(Kind::NvJpg, 0).value_or(Kind::Gr2d) == Kind::NvJpg);
  CHECK(engine_kind_for_class(Kind::NvJpg, 0x07).value_or(Kind::Gr2d) == Kind::NvJpg1);
  CHECK(!engine_kind_for_class(Kind::NvJpg, 0x5d).has_value());
  CHECK(engine_kind_for_class(Kind::Vic, 0x5d).value_or(Kind::Gr2d) == Kind::Vic);
  CHECK(std::string(engine_firmware(Kind::Vic, NvTegraSoc::Tegra210)) == "nvidia/tegra210/vic04_ucode.bin");
  CHECK(std::string(engine_firmware(Kind::Vic, NvTegraSoc::Tegra132)) == "nvidia/tegra124/vic03_ucode.bin");
  CHECK(std::string(engine_firmware(Kind::Vic, NvTegraSoc::Tegra194)) == "nvidia/tegra194/vic.bin");
  CHECK(std::string(engine_firmware(Kind::NvJpg1, NvTegraSoc::Tegra234)) == "nvidia/tegra234/nvjpg.bin");
  CHECK(!engine_firmware(Kind::NvDec, NvTegraSoc::Tegra234));   // boot ROM from the carveout (8.1)
  CHECK(!engine_firmware(Kind::Gr2d, NvTegraSoc::Tegra20));
  // An engine the SoC does not have is refused (VIC on Tegra30, gr2d on Tegra210).
  Rig a(NvTegraSoc::Tegra30, Kind::Vic);
  CHECK(!a.init());
  Rig b(NvTegraSoc::Tegra210, Kind::Gr2d);
  CHECK(!b.init());
  // A Falcon engine needs its aperture.
  Rig c(NvTegraSoc::Tegra210, Kind::Vic);
  c.config.registers = nullptr;
  CHECK(!c.init());
}

void test_gr2d() {
  Rig r(NvTegraSoc::Tegra20, Kind::Gr2d);
  CHECK(r.init());
  const NvTegraEngineClient client = r.engine.client();
  CHECK(client.host1x_class == 0x51 && client.classes[0] == 0x51 && client.classes[1] == 0x52 && client.classes[2] == 0);
  CHECK(client.version == 0x20 && client.syncpoint_base && client.engine == &r.engine);
  CHECK(r.engine.get() == 0);
  CHECK(r.log.in_order({r.res("clock_enable", ""), r.res("reset_release", "mc"), r.res("reset_release", "2d")}));
  CHECK(r.writes().empty());   // the CPU never touches the gr2d registers
  CHECK(r.engine.powered() && std::string(r.engine.status()) == "running" && r.engine.boots() == 0);
  r.log.clear();
  r.engine.put();
  // 16: only "mc" is asserted again.
  CHECK(r.log.in_order({r.res("reset_assert", "mc"), r.res("clock_disable", "")}));
  CHECK(!r.log.contains(r.res("reset_assert", "2d")));
  CHECK(!r.engine.powered() && r.resources.all_off() && std::string(r.engine.status()) == "off");
  // The 2D reset failing to come out: the clock goes off again, "mc" is held again.
  r.log.clear();
  r.resources.fail("reset_release", "2d", driver::ResourceStatus::Timeout);
  CHECK(r.engine.get() == E::kEtimedout);
  CHECK(r.log.in_order({r.res("reset_release", "2d"), r.res("reset_assert", "mc"), r.res("clock_disable", "")}));
  CHECK(r.resources.all_off() && !r.engine.powered() && r.engine.users() == 0);
  CHECK(std::string(r.engine.status()) == "gr2d: reset 2d: timed out");
}

void test_gr3d() {
  Rig r(NvTegraSoc::Tegra30, Kind::Gr3d);
  CHECK(r.init());
  CHECK(r.engine.client().host1x_class == 0x60 && r.engine.client().classes[1] == 0 && r.engine.client().version == 0x30);
  CHECK(r.engine.get() == 0);
  CHECK(r.log.in_order({r.res("power_on", "3d0"), r.res("power_on", "3d1"), r.res("clock_enable", "3d"), r.res("clock_enable", "3d2"),
                        r.res("reset_release", "mc"), r.res("reset_release", "3d"), r.res("reset_release", "mc2"), r.res("reset_release", "3d2")}));
  CHECK(r.engine.get() == 0 && r.engine.users() == 2);
  r.engine.put();
  CHECK(r.engine.powered());   // one user left
  r.log.clear();
  r.engine.put();
  CHECK(r.log.in_order({r.res("reset_assert", "3d2"), r.res("reset_assert", "mc2"), r.res("reset_assert", "3d"), r.res("reset_assert", "mc"),
                        "delay 10", r.res("clock_disable", "3d2"), r.res("clock_disable", "3d"), r.res("power_off", "3d1"), r.res("power_off", "3d0")}));
  CHECK(r.resources.all_off() && !r.engine.powered());
  // A power domain that does not come up: nothing else is touched.
  r.log.clear();
  r.resources.fail("power_on", "3d1", driver::ResourceStatus::Failed);
  CHECK(r.engine.get() == E::kEio);
  CHECK(r.log.in_order({r.res("power_on", "3d1"), r.res("power_off", "3d0")}) && !r.log.contains(r.res("clock_enable", "3d")));
  CHECK(r.resources.all_off());
  // Tegra20: one clock, two resets, no domains.
  Rig t(NvTegraSoc::Tegra20, Kind::Gr3d);
  CHECK(t.init() && t.engine.get() == 0);
  CHECK(t.log.in_order({t.res("clock_enable", ""), t.res("reset_release", "mc"), t.res("reset_release", "3d")}));
  CHECK(!t.log.contains(t.res("reset_release", "mc2")));
  t.engine.put();
  CHECK(t.resources.all_off());
}

void test_vic_falcon() {
  Rig r(NvTegraSoc::Tegra210, Kind::Vic);
  CHECK(r.init());
  CHECK(r.engine.client().host1x_class == 0x5d && r.engine.client().version == 0x21 && !r.engine.client().syncpoint_base);
  CHECK(r.engine.client().stream_id_offset == 0x30 && r.engine.client().fallback_stream_id == kStreamIdBypass);
  CHECK(r.engine.get() == 0);
  const uint64_t iova = r.engine.image_iova();
  CHECK(iova != 0 && r.arena.device_range_ok(iova, 0x800));
  // 7.5 step 1, then 3 (no stream IDs on Tegra210), then 8.3 and the FCE methods.
  CHECK(r.log.in_order({r.res("clock_enable", "vic"), "delay 10", r.res("reset_release", "vic"), "delay 10", w(0x16d0, 0x40044)}));
  std::vector<std::string> expected = {w(0x16d0, 0x40044)};
  for (const std::string& s : falcon_boot_writes(iova)) expected.push_back(s);
  for (const std::string& s : {w(0x40, 0x71c >> 2), w(0x44, 0x40), w(0x40, 0x72c >> 2), w(0x44, (iova + 0x700) >> 8)}) expected.push_back(s);
  CHECK(r.writes() == expected);
  CHECK(r.model.violations.empty());
  CHECK(r.model.dmem_chunks == 3 && r.model.imem_chunks == 2);
  CHECK(memory_holds(r.model.imem, 0x100, 0x180) && memory_holds(r.model.dmem, 0x300, 0x300));
  CHECK(r.model.methods.size() == 2 && r.model.methods[0].first == 0x1c7 && r.model.methods[1].first == 0x1cb);
  CHECK(!r.engine.context_isolation());   // no stream IDs on Tegra210
  CHECK(r.engine.boots() == 1 && r.firmware.reads["nvidia/tegra210/vic04_ucode.bin"] == 1);
  // Power down: reset, 2 ms, clock (7.5, 15.1). A second power-up boots again, from the image read once.
  r.log.clear();
  r.engine.put();
  CHECK(r.log.in_order({r.res("reset_assert", "vic"), "delay 2000", r.res("clock_disable", "vic")}));
  CHECK(r.resources.all_off());
  CHECK(r.engine.get() == 0);
  CHECK(r.engine.boots() == 2 && r.firmware.reads["nvidia/tegra210/vic04_ucode.bin"] == 1 && r.model.violations.empty());
  r.engine.put();
  const uint64_t live = r.arena.live_device_allocations();
  CHECK(live == 1);   // the image stays for the engine's lifetime
}

void test_vic_stream_ids() {
  // Tegra186 with a stream ID: TRANSCFG and both THI registers before the boot; new firmware: context isolation.
  Rig r(NvTegraSoc::Tegra186, Kind::Vic, 0x14);
  r.firmware.images["nvidia/tegra186/vic04_ucode.bin"] = [] {
    FalconImageLayout l;
    l.fce_data = 0xa5a5a5a5u;
    return make_falcon_image(l);
  }();
  CHECK(r.init());
  CHECK(r.engine.client().fallback_stream_id == 0x14 && r.engine.client().version == 0x18);
  CHECK(!r.engine.context_isolation());   // unknown until the image was read
  CHECK(r.engine.get() == 0);
  const std::vector<std::string> writes = r.writes();
  CHECK(writes.size() > 4 && writes[0] == w(0x2044, 0x20) && writes[1] == w(0x30, 0x14) && writes[2] == w(0x34, 0x14) && writes[3] == w(0x16d0, 0x40044));
  CHECK(r.model.methods.empty());   // no FCE
  CHECK(r.engine.context_isolation());
  r.engine.put();
  // Old firmware with a FCE: no context isolation (7.5). No stream ID: no TRANSCFG or THI writes.
  Rig o(NvTegraSoc::Tegra186, Kind::Vic);
  o.firmware.images["nvidia/tegra186/vic04_ucode.bin"] = make_falcon_image();
  CHECK(o.init() && o.engine.get() == 0);
  CHECK(!o.engine.context_isolation() && o.model.methods.size() == 2);
  CHECK(o.writes()[0] == w(0x16d0, 0x40044));
  o.engine.put();
  // Tegra234: the activity monitor after the boot (nv-oot).
  Rig t(NvTegraSoc::Tegra234, Kind::Vic, 0x34);
  CHECK(t.init() && t.engine.get() == 0);
  const std::vector<std::string> tw = t.writes();
  CHECK(tw.size() >= 2 && tw[tw.size() - 2] == w(0x204c, 7) && tw[tw.size() - 1] == w(0x2050, 0x80));
  t.engine.put();
}

void test_vic_riscv() {
  Rig r(NvTegraSoc::Tegra264, Kind::Vic, 0x9);
  r.firmware.images["nvidia/tegra264/vic.bin"] = make_riscv_image(0x1800);
  r.firmware.images["nvidia/tegra264/vic.bin.desc"] = make_riscv_descriptor(0x1000, 0x300, 0x0, 0x200);
  CHECK(r.init());
  CHECK(r.engine.client().version == 0x264 && r.engine.context_isolation());
  CHECK(r.engine.get() == 0);
  const uint64_t iova = r.engine.image_iova();
  std::vector<std::string> expected = {w(0x2244, 0x20), w(0x30, 9), w(0x34, 9), w(0x16d0, 0x40044), w(0x1094, 0xabcd1234), w(0x110c, 0),
                                       w(0x1110, iova >> 8)};
  for (uint32_t at = 0; at < 0x300; at += 0x100) {
    expected.push_back(w(0x1114, at));
    expected.push_back(w(0x111c, 0x1000 + at));
    expected.push_back(w(0x1118, 0x1600));
  }
  for (uint32_t at = 0; at < 0x200; at += 0x100) {
    expected.push_back(w(0x1114, at));
    expected.push_back(w(0x111c, at));
    expected.push_back(w(0x1118, 0x1610));
  }
  for (const std::string& s : {w(0x1010, 0xfff2), w(0x101c, 0xfff0), w(0x1048, 3), w(0x1a68, 0x10), w(0x1784, 0), w(0x1780, 0x100000), w(0x1788, 1)})
    expected.push_back(s);
  CHECK(r.writes() == expected);
  CHECK(r.model.violations.empty() && r.model.riscv_started && !r.model.falcon_started);
  CHECK(memory_holds(r.model.imem, 0, 0x200) && memory_holds(r.model.dmem, 0x1000, 0x300));
  r.engine.put();
  // The firmware never clears DEBUGINFO: 2 s, then the engine is off again.
  Rig n(NvTegraSoc::Tegra264, Kind::Vic);
  n.firmware.images["nvidia/tegra264/vic.bin"] = make_riscv_image(0x1800);
  n.firmware.images["nvidia/tegra264/vic.bin.desc"] = make_riscv_descriptor(0x1000, 0x300, 0x0, 0x200);
  n.model.riscv_ready = false;
  CHECK(n.init());
  const uint64_t before = n.time.now_us();
  CHECK(n.engine.get() == E::kEtimedout);
  CHECK(n.time.now_us() - before >= 2'000'000 && n.resources.all_off());
  CHECK(std::string(n.engine.status()) == "vic: boot firmware did not report ready");
  // ACTIVE_STAT never set: the idle wait (100 ms).
  n.model.riscv_ready = true;
  n.model.riscv_inactive = true;
  CHECK(n.engine.get() == E::kEtimedout && std::string(n.engine.status()) == "vic: boot did not become idle");
  // The descriptor missing.
  Rig m(NvTegraSoc::Tegra264, Kind::Vic);
  m.firmware.images["nvidia/tegra264/vic.bin"] = make_riscv_image(0x1800);
  CHECK(m.init() && m.engine.get() == E::kEnoent);
  CHECK(std::string(m.engine.status()) == "vic: no firmware nvidia/tegra264/vic.bin.desc" && m.resources.all_off());
}

void test_falcon_timeouts() {
  struct Case {
    const char* what;
    void (*set)(FakeNvTegraEngine&);
    int error;
    const char* status;
    uint64_t at_least_us;
  };
  const Case cases[] = {
      {"scrub", [](FakeNvTegraEngine& m) { m.scrub_stuck = true; }, E::kEtimedout, "vic: boot memory scrubbing timed out", 10'000},
      {"full", [](FakeNvTegraEngine& m) { m.full_stuck = true; }, E::kEtimedout, "vic: boot firmware DMA timed out", 100'000},
      {"idle", [](FakeNvTegraEngine& m) { m.idle_never = true; }, E::kEtimedout, "vic: boot firmware DMA timed out", 100'000},
      {"busy", [](FakeNvTegraEngine& m) { m.core_busy = true; }, E::kEtimedout, "vic: boot did not become idle", 100'000},
      {"dead", [](FakeNvTegraEngine& m) { m.dead = true; }, E::kEio, "vic: boot registers read all-ones", 10'000},
  };
  for (const Case& c : cases) {
    Rig r(NvTegraSoc::Tegra210, Kind::Vic);
    c.set(r.model);
    CHECK(r.init());
    const uint64_t before = r.time.now_us();
    const int e = r.engine.get();
    CHECK(e == c.error);
    if (e != c.error) printf("  case %s: %d\n", c.what, e);
    CHECK(std::string(r.engine.status()) == c.status);
    CHECK(r.time.now_us() - before >= c.at_least_us);
    CHECK(r.resources.all_off() && !r.engine.powered() && r.engine.users() == 0);
    CHECK(r.log.in_order({r.res("reset_assert", "vic"), "delay 2000", r.res("clock_disable", "vic")}));
  }
  // The FCE methods are followed by an idle wait: a core that is busy after them.
  Rig f(NvTegraSoc::Tegra210, Kind::Vic);
  CHECK(f.init());
  // (the core goes busy once both FCE methods are in)
  struct Busy final : driver::IRegisterSpace {
    FakeNvTegraEngine& m;
    explicit Busy(FakeNvTegraEngine& model) : m(model) {}
    uint64_t length() const override { return m.length(); }
    uint64_t read(uint64_t o, uint8_t b) override { return m.read(o, b); }
    void write(uint64_t o, uint8_t b, uint64_t v) override {
      m.write(o, b, v);
      if (o == 0x44 && m.methods.size() == 2) m.core_busy = true;
    }
  } busy(f.model);
  f.config.registers = &busy;
  NvTegraEngine engine;
  CHECK(engine.initialize(f.config));
  CHECK(engine.get() == E::kEtimedout && std::string(engine.status()) == "vic: FCE did not become idle");
  CHECK(f.resources.all_off());
}

void test_firmware_failures() {
  // No firmware source; no image; a bad image.
  Rig a(NvTegraSoc::Tegra210, Kind::Vic);
  a.config.firmware = nullptr;
  CHECK(a.init() && a.engine.get() == E::kEnoent);
  CHECK(std::string(a.engine.status()) == "vic: no firmware nvidia/tegra210/vic04_ucode.bin" && a.resources.all_off());
  Rig b(NvTegraSoc::Tegra210, Kind::NvJpg);
  b.firmware.images.clear();
  CHECK(b.init() && b.engine.get() == E::kEnoent && b.resources.all_off());
  CHECK(b.firmware.reads["nvidia/tegra210/nvjpg.bin"] == 1);
  CHECK(b.engine.get() == E::kEnoent && b.firmware.reads["nvidia/tegra210/nvjpg.bin"] == 2);   // tried again on the next open
  Rig c(NvTegraSoc::Tegra210, Kind::Vic);
  std::vector<uint8_t> bad = make_falcon_image();
  bad[0] ^= 1;
  c.firmware.images["nvidia/tegra210/vic04_ucode.bin"] = bad;
  CHECK(c.init() && c.engine.get() == E::kEinval && std::string(c.engine.status()) == "vic: bad firmware bad magic");
  CHECK(c.resources.all_off() && c.arena.live_device_allocations() == 0);
  // Memory running out at each allocation of the first power-up; the count is back each time, and the next try works.
  for (uint32_t n = 0;; ++n) {
    Rig r(NvTegraSoc::Tegra210, Kind::Vic);
    CHECK(r.init());
    const uint64_t heap = r.arena.live_heap_allocations();
    r.arena.fail_after(n);
    const int e = r.engine.get();
    r.arena.clear_failures();
    if (e == 0) {
      r.engine.put();
      CHECK(n >= 2);   // the read buffer and the device copy
      break;
    }
    CHECK(e == E::kEnomem || e == E::kEnoent);
    CHECK(r.arena.live_device_allocations() == 0 && r.arena.live_heap_allocations() == heap && r.resources.all_off());
    CHECK(r.engine.get() == 0);
    r.engine.put();
    if (n > 8) break;
  }
}

void test_resource_failures() {
  // VIC: every resource step failing in turn; whatever was done is undone.
  struct Step {
    const char* call;
    const char* name;
  };
  for (const Step& s : {Step{"clock_enable", "vic"}, Step{"reset_release", "vic"}}) {
    Rig r(NvTegraSoc::Tegra210, Kind::Vic);
    CHECK(r.init());
    r.resources.fail(s.call, s.name, driver::ResourceStatus::Failed);
    CHECK(r.engine.get() == E::kEio);
    CHECK(r.resources.all_off() && r.writes().empty() && !r.engine.powered());
    CHECK(r.engine.get() == 0);   // the next try works
    r.engine.put();
    CHECK(r.resources.all_off());
  }
  // A clock the node does not describe (strict platform): NotFound.
  Rig n(NvTegraSoc::Tegra210, Kind::NvDec);
  n.node.reference_count = 0;
  CHECK(n.init() && n.engine.get() == E::kEio && std::string(n.engine.status()) == "nvdec: clock nvdec: not found");
  // A node without any clock (VIC enables the node's clocks).
  Rig v(NvTegraSoc::Tegra210, Kind::Vic);
  v.node.reference_count = 0;
  CHECK(v.init() && v.engine.get() == E::kEnodev && std::string(v.engine.status()) == "vic: clock not described");
  // Unsupported answers are taken as "left as the firmware set it".
  Rig u(NvTegraSoc::Tegra210, Kind::Vic);
  u.resources.fail("clock_enable", "vic", driver::ResourceStatus::Unsupported);
  CHECK(u.init() && u.engine.get() == 0 && std::string(u.engine.status()) == "running, power left to the firmware");
  u.engine.put();
  // No resource control at all: the waits and the boot only.
  Rig z(NvTegraSoc::Tegra210, Kind::NvJpg);
  z.config.resources = nullptr;
  CHECK(z.init() && z.engine.get() == 0 && std::string(z.engine.status()) == "running, power left to the firmware");
  CHECK(z.log.events.size() > 0 && z.log.events[0] == "delay 20");
  z.engine.put();
  // A power-down step failing is reported.
  Rig p(NvTegraSoc::Tegra210, Kind::Vic);
  CHECK(p.init() && p.engine.get() == 0);
  p.resources.fail("clock_disable", "vic", driver::ResourceStatus::Failed);
  p.engine.put();
  CHECK(!p.engine.powered() && std::string(p.engine.status()) == "vic: power-down vic: failed");
}

void test_nvdec_nvjpg_nvenc_ofa() {
  // NVDEC Tegra210 (Falcon): its clock, 10 us, no reset touched, the Falcon boot.
  Rig d(NvTegraSoc::Tegra210, Kind::NvDec);
  CHECK(d.init() && d.engine.get() == 0);
  CHECK(d.log.in_order({d.res("clock_enable", "nvdec"), "delay 10", w(0x110c, 0)}));
  CHECK(!d.log.contains(d.res("reset_release", "nvdec")) && d.model.falcon_started && d.model.violations.empty());
  CHECK(d.writes() == falcon_boot_writes(d.engine.image_iova()));
  d.log.clear();
  d.engine.put();
  CHECK(d.log.in_order({d.res("clock_disable", "nvdec")}) && !d.log.contains(d.res("reset_assert", "nvdec")) && d.resources.all_off());
  // NVDEC Tegra194 with a stream ID: TRANSCFG at 0x2c44 and both THI registers.
  Rig s(NvTegraSoc::Tegra194, Kind::NvDec, 0x29);
  CHECK(s.init() && s.engine.get() == 0);
  CHECK(s.writes()[0] == w(0x2c44, 0x20) && s.writes()[1] == w(0x30, 0x29) && s.writes()[2] == w(0x34, 0x29));
  s.engine.put();
  // NVJPG Tegra210: clock, 20 us, boot; off: the clock only.
  Rig j(NvTegraSoc::Tegra210, Kind::NvJpg);
  CHECK(j.init() && j.engine.client().host1x_class == 0xc0 && j.engine.get() == 0);
  CHECK(j.log.in_order({j.res("clock_enable", "nvjpg"), "delay 20", w(0x110c, 0)}) && j.model.violations.empty());
  j.engine.put();
  CHECK(j.resources.all_off());
  // NVJPG1 (the second NVJPG of Tegra234, class 0x07): STREAMID0 only (nv-oot), then the activity monitor at 0x144c.
  Rig j1(NvTegraSoc::Tegra234, Kind::NvJpg1, 0x6a);
  CHECK(j1.init() && j1.engine.client().host1x_class == 0x07 && j1.engine.client().version == 0x23 && j1.engine.get() == 0);
  CHECK(j1.writes()[0] == w(0x1444, 0x20) && j1.writes()[1] == w(0x30, 0x6a) && j1.writes()[2] == w(0x110c, 0));
  CHECK(j1.writes().back() == w(0x1450, 0x80));
  j1.engine.put();
  // NVENC Tegra234: TRANSCFG 0x1844, STREAMID0, the boot, ACTMON at 0x184c/0x1850.
  Rig e(NvTegraSoc::Tegra234, Kind::NvEnc, 0x1d);
  CHECK(e.init() && e.engine.client().host1x_class == 0x21 && e.engine.get() == 0);
  std::vector<std::string> expected = {w(0x1844, 0x20), w(0x30, 0x1d)};
  for (const std::string& x : falcon_boot_writes(e.engine.image_iova())) expected.push_back(x);
  expected.push_back(w(0x184c, 7));
  expected.push_back(w(0x1850, 0x80));
  CHECK(e.writes() == expected && e.model.violations.empty());
  e.engine.put();
  // NVENC Tegra210: no stream IDs, no activity monitor.
  Rig e2(NvTegraSoc::Tegra210, Kind::NvEnc, 0x1d);
  CHECK(e2.init() && e2.engine.get() == 0 && e2.writes() == falcon_boot_writes(e2.engine.image_iova()));
  e2.engine.put();
  // OFA Tegra234: the safety RAM before the boot.
  Rig o(NvTegraSoc::Tegra234, Kind::Ofa, 0x50);
  CHECK(o.init() && o.engine.client().host1x_class == 0xf8 && o.engine.get() == 0);
  CHECK(o.writes()[0] == w(0x1444, 0x20) && o.writes()[1] == w(0x30, 0x50) && o.writes()[2] == w(0x3320, 1) && o.writes()[3] == w(0x110c, 0));
  o.engine.put();
  Rig os(NvTegraSoc::Tegra234, Kind::Ofa);
  os.model.safety_ram_stuck = true;
  CHECK(os.init() && os.engine.get() == E::kEtimedout && std::string(os.engine.status()) == "ofa: safety RAM did not become idle");
  CHECK(os.resources.all_off() && !os.model.falcon_started);
}

void test_nvdec_boot_rom() {
  Rig r(NvTegraSoc::Tegra234, Kind::NvDec, 0x29);
  CHECK(r.init() && r.engine.client().version == 0x23);
  CHECK(r.engine.get() == 0);
  CHECK(r.carveouts.asked == 1 && r.firmware.reads.empty());
  CHECK(r.log.in_order({r.res("clock_enable", "nvdec"), r.res("clock_enable", "fuse"), r.res("clock_enable", "tsec_pka"), "delay 10",
                        w(0x1094, 0xabcd1234), w(0x4388, 1), r.res("reset_assert", "nvdec"), r.res("reset_release", "nvdec"), w(0x1094, 0xabcd1234),
                        w(0x4388, 1)}));
  const uint64_t base = 0x8'4000'0000ull;
  CHECK(r.model.stages.size() == 2);
  if (r.model.stages.size() == 2) {
    CHECK(r.model.stages[0].manifest == base + 0x1000 && r.model.stages[0].code == base + 0x2000 && r.model.stages[0].data == base + 0x3000);
    CHECK(r.model.stages[1].manifest == base + 0x10000 && r.model.stages[1].code == base + 0x20000 && r.model.stages[1].data == base + 0x40000);
  }
  // The stage registers in the order of 8.4 (one stage).
  std::vector<std::string> stage = {w(0x1094, 0xabcd1234), w(0x4668, 0x10), w(0x4670, (base + 0x1000) >> 8), w(0x4674, 0),
                                    w(0x4678, (base + 0x2000) >> 8), w(0x467c, 0), w(0x4680, (base + 0x3000) >> 8), w(0x4684, 0),
                                    w(0x4694, 0x10000), w(0x466c, 0x80000000u), w(0x4388, 1)};
  const std::vector<std::string> writes = r.writes();
  CHECK(writes.size() >= stage.size() && std::vector<std::string>(writes.begin(), writes.begin() + stage.size()) == stage);
  // After the OS stage: PG1, PG, the CG list, SLCG_CTRL with IDLE_SLCG_DIS cleared, RISCV_CG, then the activity monitor as methods.
  std::vector<std::string> tail = {w(0x2318, 0xff00a725), w(0x2314, 0x10940000u)};
  const uint32_t cg[][2] = {{0x2328, 0}, {0x232c, 0xfc800000}, {0x2950, 0xffffffc0}, {0x2954, 0x40}, {0x2958, 0x04004000}, {0x295c, 0xfc000000},
                            {0x2960, 0}, {0x2964, 0x80000000}, {0x2968, 0xfffffb00}, {0x296c, 0xfff80000}, {0x2970, 0xffffff80}};
  for (const auto& entry : cg) tail.push_back(w(entry[0], entry[1]));
  for (const std::string& x : {w(0x297c, 0), w(0x4398, 3), w(0x40, 0xca), w(0x44, 7), w(0x40, 0xcb), w(0x44, 0x80)}) tail.push_back(x);
  CHECK(writes.size() >= tail.size() && std::vector<std::string>(writes.end() - tail.size(), writes.end()) == tail);
  CHECK(r.model.violations.empty() && !r.log.contains(w(0x2c44, 0x20)));   // the RISC-V path sets no stream ID (as the reference)
  r.engine.put();
  CHECK(r.resources.all_off());
  // PG value: DEEP_ELPG_EN | 9 << 20 | 2 << 27.
  CHECK(engine_reg::kNvdecPgValue == ((1u << 18) | (9u << 20) | (2u << 27)));

  // Failures: the carveout unknown; no offsets; the boot ROM never passing; the OS never clearing DEBUGINFO; the reset pulse failing.
  Rig a(NvTegraSoc::Tegra234, Kind::NvDec);
  a.carveouts.known = false;
  CHECK(a.init() && a.engine.get() == E::kEnodev && std::string(a.engine.status()) == "nvdec: carveout 1 unknown (memory controller)");
  CHECK(a.resources.all_off() && a.writes().empty());
  Rig b(NvTegraSoc::Tegra234, Kind::NvDec);
  b.config.boot_rom = NvTegraBootRomOffsets{};
  CHECK(b.init() && b.engine.get() == E::kEinval && b.resources.all_off());
  Rig c(NvTegraSoc::Tegra234, Kind::NvDec);
  c.model.boot_rom_pass = false;
  CHECK(c.init() && c.engine.get() == E::kEtimedout && std::string(c.engine.status()) == "nvdec: boot loader boot ROM did not pass");
  CHECK(c.resources.all_off() && c.model.stages.size() == 1);
  Rig d(NvTegraSoc::Tegra234, Kind::NvDec);
  d.resources.fail("reset_assert", "nvdec", driver::ResourceStatus::Failed);
  CHECK(d.init() && d.engine.get() == E::kEio && d.model.stages.size() == 1 && d.resources.all_off());
  Rig f(NvTegraSoc::Tegra234, Kind::NvDec);
  f.config.boot_rom.bl_code = 0x2010;   // not 256-byte aligned: refused, not truncated
  CHECK(f.init() && f.engine.get() == E::kEinval && f.model.stages.empty());
  Rig g(NvTegraSoc::Tegra234, Kind::NvDec);
  g.config.boot_rom.os_data = UINT64_MAX;
  CHECK(g.init() && g.engine.get() == E::kEinval && std::string(g.engine.status()) == "nvdec: boot-ROM offsets overflow");
}

void test_suspend_resume() {
  Rig r(NvTegraSoc::Tegra210, Kind::Vic);
  CHECK(r.init() && r.engine.get() == 0 && r.engine.get() == 0);
  r.engine.suspend();
  CHECK(!r.engine.powered() && r.engine.users() == 2 && r.resources.all_off());
  CHECK(r.engine.get() == E::kEbusy);   // while the system sleeps
  CHECK(r.engine.resume());
  CHECK(r.engine.powered() && r.engine.boots() == 2 && r.model.violations.empty());
  r.engine.put();
  r.engine.put();
  CHECK(!r.engine.powered() && r.resources.all_off());
  // Unused: suspend and resume touch nothing.
  r.log.clear();
  r.engine.suspend();
  CHECK(r.engine.resume() && r.log.events.empty());
  // The boot failing on resume: false, off; the next get() tries again.
  CHECK(r.engine.get() == 0);
  r.engine.suspend();
  r.model.core_busy = true;
  CHECK(!r.engine.resume() && !r.engine.powered() && r.resources.all_off());
  r.model.core_busy = false;
  CHECK(r.engine.get() == 0 && r.engine.powered() && r.engine.users() == 2);
  r.engine.put();
  r.engine.put();
  CHECK(r.resources.all_off());
  // put() without a get(): ignored.
  r.engine.put();
  CHECK(r.engine.users() == 0);
}

}  // namespace

int main() {
  test_matching();
  test_gr2d();
  test_gr3d();
  test_vic_falcon();
  test_vic_stream_ids();
  test_vic_riscv();
  test_falcon_timeouts();
  test_firmware_failures();
  test_resource_failures();
  test_nvdec_nvjpg_nvenc_ofa();
  test_nvdec_boot_rom();
  test_suspend_resume();
  if (g_failed) {
    printf("NvTegraEngineTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvTegraEngineTest: all passed\n");
  return 0;
}
