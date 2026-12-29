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

// The V3D unit through the driver registry and host, as the kernel reaches it: the four compatibles, the windows lent by the board, the three power
// paths (a lent IResourceControl; the unit's own PM block with the V3D clock through the VideoCore mailbox; nothing for the set-top-box parts), the
// firmware clock against a mailbox model, every start failure with nothing left on (allocation failure at every index included), and system
// suspend/resume. No thread can be started (tests/KernelStubs.cpp): the device works in poll().
#include <stdio.h>
#include <map>
#include <memory>
#include <string>
#include "FakeVc6V3dGpu.hpp"
#include "FakeVc6V3dMailbox.hpp"
#include "FakeVc6V3dPm.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dFirmwareClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::vc6_v3d {
void register_vc6_v3d(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::vc6_v3d;
using namespace drivertest;
using Kind = hardware::driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPmPhandle = 1, kClocksPhandle = 2;
constexpr uint64_t kHub = 0x7ec00000, kCore = 0x7ec08000, kSms = 0x7ec30800, kGca = 0x7ec04100, kBridge = 0x7ec04000;
constexpr uint64_t kPm = 0x7e100000, kAsb = 0x7e00a000, kRpividAsb = 0x7ec11000, kMailbox = 0x7e00b880;

// The PM window with a tap: V3D is powered while V3DRSTN (bit 6) is set in the register the version's sub-domain writes.
class PmTap final : public driver::IRegisterSpace {
 public:
  PmTap(RegisterModel& pm, FakeVc6V3dGpu& gpu, uint64_t grafx) : pm_(pm), gpu_(gpu), grafx_(grafx) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return pm_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    pm_.write(offset, bytes, value);
    if (offset == grafx_) gpu_.set_powered((pm_.peek(grafx_) & FakeVc6V3dPm::kRstn) != 0);
  }
  uint64_t length() const override { return pm_.length(); }

 private:
  RegisterModel& pm_;
  FakeVc6V3dGpu& gpu_;
  uint64_t grafx_;
};

struct Options {
  bool lend_resources = false;   // a Support unit's IResourceControl
  bool pm_node = true;
  bool mailbox_node = true;
  bool clock_node = true;
  bool resets = true;            // 3.3/4.1: a `resets` reference with no controller
  bool lend_windows = true;
  bool time = true;
};

struct Rig {
  Rig(uint32_t version, Options options = {})
      : version(version), board(version), pm(&board.log, version == 42), mailbox(&board.log),
        tap(pm.pm, board.gpu, version >= 71 ? FakeVc6V3dPm::kGrafx2712 : FakeVc6V3dPm::kGrafx), spaces(*this), options(options) {
    const char* compatible = version == 33 ? "brcm,7268-v3d" : version == 41 ? "brcm,7278-v3d" : version == 42 ? "brcm,2711-v3d" : "brcm,2712-v3d";
    FakePlatformBus::Device v3d = FakePlatformBus::make("gpu@7ec00000", compatible);
    lend(v3d, "hub", kHub, 0x4000, &board.gpu.hw.hub);
    lend(v3d, "core0", kCore, version >= 71 ? 0x6000 : 0x4000, &board.gpu.hw.core);
    if (version >= 71) lend(v3d, "sms", kSms, 0x700, &board.gpu.hw.sms);
    if (version < 41) lend(v3d, "gca", kGca, 0x100, &board.gpu.hw.gca);
    if (version < 42) lend(v3d, "bridge", kBridge, 0x100, &board.gpu.hw.bridge);
    for (uint32_t i = 0; i < board.device.interrupt_count; ++i) v3d.interrupts[v3d.interrupt_count++] = board.device.interrupts[i];
    if (version >= 42) {
      FakePlatformBus::add_reference(v3d, Kind::PowerDomain, "", kPmPhandle, {1});
      FakePlatformBus::add_reference(v3d, Kind::Reset, "", kPmPhandle, {0});
    } else if (options.resets) {
      FakePlatformBus::add_reference(v3d, Kind::Reset, "", 7, {0});   // a reset controller the platform does not describe
    }
    FakePlatformBus::add_reference(v3d, Kind::Clock, "", kClocksPhandle, {5});
    v3d_index = bus.add(v3d);
    if (options.pm_node && version >= 42) {
      FakePlatformBus::Device node = FakePlatformBus::make("watchdog@7e100000", version >= 71 ? "brcm,bcm2712-pm" : "brcm,bcm2711-pm");
      node.phandle = kPmPhandle;
      lend(node, "pm", kPm, version >= 71 ? 0x604 : 0x114, &tap);
      if (version == 42) {
        lend(node, "asb", kAsb, 0x24, &pm.asb);
        lend(node, "rpivid_asb", kRpividAsb, 0x20, &pm.rpivid_asb);
      }
      bus.add(node);
    }
    if (options.clock_node) {
      FakePlatformBus::Device node = FakePlatformBus::make("clocks", "raspberrypi,firmware-clocks");
      node.phandle = kClocksPhandle;
      bus.add(node);
    }
    if (options.mailbox_node) {
      FakePlatformBus::Device node = FakePlatformBus::make("mailbox@7e00b880", "brcm,bcm2835-mbox");
      lend(node, "", kMailbox, 0x40, &mailbox.regs);
      bus.add(node);
    }
  }

  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.register_spaces = options.lend_windows ? &spaces : nullptr;
    s.time = options.time ? &board.time : nullptr;
    s.interrupts = &board.lines;
    s.platform = &bus;
    s.resources = options.lend_resources ? &board.resources : nullptr;
    return s;
  }

  bool clean(const char* where) {
    const std::vector<std::string> v = board.gpu.violations();
    for (const std::string& line : v) printf("  %s: %s\n", where, line.c_str());
    if (pm.password_violations) printf("  %s: PM password violations %d\n", where, pm.password_violations);
    if (mailbox.bad_messages) printf("  %s: bad mailbox messages %u\n", where, mailbox.bad_messages);
    return v.empty() && pm.password_violations == 0 && mailbox.bad_messages == 0;
  }

  uint32_t version;
  FakeVc6V3dBoard board;
  FakeVc6V3dPm pm;
  FakeVc6V3dMailbox mailbox;
  PmTap tap;
  FakePlatformBus bus;
  uint32_t v3d_index = 0;

 private:
  class Spaces final : public driver::IRegisterSpaceSource {
   public:
    explicit Spaces(Rig& rig) : rig_(rig) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      const auto found = rig_.windows_.find(physical);
      return found == rig_.windows_.end() ? nullptr : found->second;
    }

   private:
    Rig& rig_;
  };
  void lend(FakePlatformBus::Device& d, const char* name, uint64_t base, uint64_t bytes, driver::IRegisterSpace* space) {
    FakePlatformBus::add_range(d, name, base, bytes);
    windows_[base] = space;
  }
  Spaces spaces;
  Options options;
  std::map<uint64_t, driver::IRegisterSpace*> windows_;
};

bool starts_with(const char* text, const char* prefix) { return std::string(text).rfind(prefix, 0) == 0; }
bool contains(const char* text, const char* part) { return std::string(text).find(part) != std::string::npos; }
bool logged(const EventLog& log, const char* prefix) {
  for (const std::string& e : log.events)
    if (e.rfind(prefix, 0) == 0) return true;
  return false;
}

void test_registry() {
  driver::DriverRegistry registry;
  register_vc6_v3d(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("vc6-v3d");
  CHECK(d && d->kind == driver::DriverKind::Gpu && d->compatible.size() == 4 && d->create);
  for (const char* c : {"brcm,2711-v3d", "brcm,2712-v3d", "brcm,7268-v3d", "brcm,7278-v3d"}) {
    FakePlatformBus::Device node = FakePlatformBus::make("gpu", c);
    CHECK(registry.match_platform(node, 0).description == d);
  }
  FakePlatformBus::Device other = FakePlatformBus::make("gpu", "brcm,bcm2835-v3d");
  CHECK(!registry.match_platform(other, 0));
}

// BCM2712 with the unit's own PM block and the V3D clock through the mailbox.
void test_2712_own_power() {
  Rig rig(71);
  driver::DriverRegistry registry;
  register_vc6_v3d(registry);
  const uint64_t heap = rig.board.arena.live_heap_allocations(), device = rig.board.arena.live_device_allocations();
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && std::string(instance->name()) == "Broadcom V3D 7.1 (BCM2712)");
    CHECK(instance && starts_with(instance->status(), "running: V3D 7.1.6, 8 QPUs, interrupts"));
    if (instance) printf("  status: %s\n", instance->status());
    CHECK(instance && !contains(instance->status(), "left to"));
    // The QPU compiler of the identified core is offered with the started instance.
    CHECK(instance && instance->shader_backend() && std::string(instance->shader_backend()->name()) == "V3D 7.1 QPU");
    // ... and the 3D device over it (graphics::IGraphicsDevice).
    CHECK(instance && instance->graphics_device() && std::string(instance->graphics_device()->info().name) == "Broadcom V3D 7.1");
    // The clock went through the firmware (section 15.1: on before the sub-domain comes up).
    CHECK(logged(rig.board.log, "firmware clock 5 on"));
    if (!logged(rig.board.log, "firmware clock 5 on")) rig.board.log.dump();
    CHECK(rig.mailbox.on.count(5) == 1);
    CHECK((rig.pm.grafx_2712() & FakeVc6V3dPm::kRstn) != 0 && rig.board.gpu.powered());
    CHECK(rig.board.lines.attached(250) && rig.board.lines.attached(249));
    // System sleep powers it down (clock off, reset held); resume takes jobs again, the power comes with the next job.
    CHECK(host.suspend_all() == 1);
    CHECK(logged(rig.board.log, "firmware clock 5 off"));
    CHECK(rig.mailbox.on.count(5) == 0 && (rig.pm.grafx_2712() & FakeVc6V3dPm::kRstn) == 0 && !rig.board.gpu.powered());
    CHECK(instance && std::string(instance->status()) == "suspended");
    CHECK(host.resume_all() == 1);
    CHECK(instance && std::string(instance->status()) == "running: resumed");
    host.stop_all();
    CHECK(rig.mailbox.on.count(5) == 0 && !rig.board.gpu.powered());
    CHECK(!rig.board.lines.attached(250) && !rig.board.lines.attached(249));
  }
  CHECK(rig.clean("2712"));
  CHECK(rig.board.arena.live_heap_allocations() == heap && rig.board.arena.live_device_allocations() == device);
}

// The mailbox fails: silent (timeout), refusing, the clock unknown. The power-on stops at the clock and undoes itself.
void test_2712_firmware_failures() {
  for (int mode = 0; mode < 3; ++mode) {
    Rig rig(71);
    if (mode == 0) rig.mailbox.silent = true;
    if (mode == 1) rig.mailbox.refuse = true;
    if (mode == 2) rig.mailbox.clocks.clear();
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    const uint64_t heap = rig.board.arena.live_heap_allocations(), device = rig.board.arena.live_device_allocations();
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
      CHECK(started.matched == 1 && started.started == 0 && host.count() == 0);
    }
    CHECK(rig.mailbox.messages >= 1 && rig.mailbox.on.empty());
    CHECK((rig.pm.grafx_2712() & FakeVc6V3dPm::kRstn) == 0 && !rig.board.gpu.powered());
    CHECK(!rig.board.lines.attached(250) && !rig.board.lines.attached(249));
    CHECK(rig.clean("2712 firmware failure"));
    CHECK(rig.board.arena.live_heap_allocations() == heap && rig.board.arena.live_device_allocations() == device);
    if (mode == 0) CHECK(rig.board.time.total_delay_us() >= 1'000'000);   // the mailbox's 1 s
  }
}

// Without a mailbox (or a firmware clock provider) the clock is the firmware's.
void test_2712_no_mailbox() {
  for (int mode = 0; mode < 2; ++mode) {
    Options options;
    if (mode == 0) options.mailbox_node = false;
    if (mode == 1) options.clock_node = false;
    Rig rig(71, options);
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && contains(instance->status(), "clock left to the firmware"));
    CHECK(rig.mailbox.messages == 0 && rig.board.gpu.powered());
    host.stop_all();
    CHECK(rig.clean("2712 no mailbox"));
  }
}

// BCM2711 with the platform's resource control lent (a Support unit): the unit only asks it.
void test_2711_lent_resources() {
  Options options;
  options.lend_resources = true;
  Rig rig(42, options);
  driver::DriverRegistry registry;
  register_vc6_v3d(registry);
  driver::DriverHost host(registry, rig.services());
  CHECK(host.start_platform_devices(rig.bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  CHECK(instance && starts_with(instance->status(), "running: V3D 4.2.14, 8 QPUs, interrupts"));
  CHECK(instance && instance->shader_backend() && std::string(instance->shader_backend()->name()) == "V3D 4.2 QPU");
  CHECK(instance && instance->graphics_device() && instance->graphics_device()->info().accelerated);
  CHECK(logged(rig.board.log, "power_on") && logged(rig.board.log, "clock_enable"));
  CHECK(rig.pm.pm.writes().empty() && rig.mailbox.messages == 0);   // its own PM path is not used
  CHECK(rig.board.lines.attached(74));
  host.stop_all();
  CHECK(rig.board.resources.all_off());
  CHECK(rig.clean("2711 lent"));
}

// BCM2711 with its own PM block (the firmware owns the GRAFX switch; the ASB bridges are released) and no mailbox model reachable from the test's
// memory (the BCM2711 message buffer must lie in the low 1 GiB): the clock is the firmware's either way.
void test_2711_own_power() {
  Options options;
  options.mailbox_node = false;
  Rig rig(42, options);
  driver::DriverRegistry registry;
  register_vc6_v3d(registry);
  driver::DriverHost host(registry, rig.services());
  CHECK(host.start_platform_devices(rig.bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  CHECK(instance && contains(instance->status(), "clock left to the firmware"));
  CHECK((rig.pm.grafx() & FakeVc6V3dPm::kRstn) != 0 && rig.board.gpu.powered());
  CHECK((rig.pm.bridge(FakeVc6V3dPm::kAsbMaster) & 1) == 0 && (rig.pm.bridge(FakeVc6V3dPm::kAsbSlave) & 1) == 0);
  CHECK(host.suspend_all() == 1 && !rig.board.gpu.powered() && (rig.pm.bridge(FakeVc6V3dPm::kAsbSlave) & 1) == 1);
  CHECK(host.resume_all() == 1);
  host.stop_all();
  CHECK(rig.clean("2711 own"));
}

// The set-top-box parts: nothing to switch (the board powers them); 3.3 with GCA and bridge, 4.1 with a `resets` the platform cannot serve.
void test_set_top_box() {
  {
    Options options;
    options.resets = false;
    Rig rig(33, options);
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && std::string(instance->name()) == "Broadcom V3D 3.3 (BCM7268)");
    CHECK(instance && starts_with(instance->status(), "running: V3D 3.3") && contains(instance->status(), "power left to the board"));
    CHECK(instance && !contains(instance->status(), "no reset controller"));
    CHECK(instance && !instance->shader_backend());   // no 3.3 QPU encoding in the document (item 42)
    CHECK(instance && !instance->graphics_device());   // (nor a 3D device without it)
    host.stop_all();
    CHECK(rig.clean("3.3"));
  }
  {
    Rig rig(41);
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && contains(instance->status(), "no reset controller"));
    host.stop_all();
    CHECK(rig.clean("4.1"));
  }
}

// Start failures: each leaves nothing on, and the status names the step.
void test_start_failures() {
  struct Case {
    const char* what;
    uint32_t version;
    Options options;
    const char* status;
  };
  Options no_pm;
  no_pm.pm_node = false;
  Options no_windows;
  no_windows.lend_windows = false;
  Options no_time;
  no_time.time = false;
  const Case cases[] = {
      {"no PM node", 71, no_pm, "no power: the PM block the node refers to is not described"},
      {"no PM node 4.2", 42, no_pm, "no power: the PM block the node refers to is not described"},
      {"windows not lent and no mapper", 71, no_windows, nullptr},
      {"no time source", 71, no_time, nullptr},
  };
  for (const Case& c : cases) {
    Rig rig(c.version, c.options);
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    CHECK(started.started == 0 && host.count() == 0);
    CHECK(!rig.board.gpu.powered() && rig.mailbox.on.empty());
    CHECK(rig.clean(c.what));
  }
  // A node without its core window.
  {
    Rig rig(71);
    FakePlatformBus::Device& node = rig.bus.at(rig.v3d_index);
    node.ranges[1].name.assign("core1");
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0);
    CHECK(!rig.board.gpu.powered() && rig.mailbox.messages == 0);
  }
  // The wrong silicon behind the compatible: identification refuses it, and the power goes again.
  {
    Rig rig(71);
    rig.board.gpu.hw.hub.poke(FakeVc6V3dHardware::kHubIdent1, 4 | (2u << 4) | (1u << 8) | (1u << 17));
    driver::DriverRegistry registry;
    register_vc6_v3d(registry);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0);
    CHECK(!rig.board.gpu.powered() && rig.mailbox.on.empty() && (rig.pm.grafx_2712() & FakeVc6V3dPm::kRstn) == 0);
  }
}

// Memory running out at every allocation of the start (registry entry, instance, mailbox buffer, the device's tables): nothing left behind.
void test_allocation_failures() {
  for (uint32_t version : {71u, 42u}) {
    bool started = false;
    for (uint32_t n = 0; n < 200 && !started; ++n) {
      Rig rig(version);
      driver::DriverRegistry registry;
      register_vc6_v3d(registry);
      const uint64_t heap = rig.board.arena.live_heap_allocations(), device = rig.board.arena.live_device_allocations();
      {
        driver::DriverHost host(registry, rig.services());
        rig.board.arena.fail_after(n);
        started = host.start_platform_devices(rig.bus).started == 1;
        rig.board.arena.fail_after(~0u);
        if (!started) {
          CHECK(!rig.board.gpu.powered() && rig.mailbox.on.empty());
        }
      }
      CHECK(rig.board.arena.live_heap_allocations() == heap && rig.board.arena.live_device_allocations() == device);
      CHECK(!rig.board.gpu.powered());
      CHECK(rig.clean("allocation failure"));
    }
    CHECK(started);
  }
}

// The firmware clock by itself: the tags, the answer checks, the rate.
void test_firmware_clock() {
  EventLog log;
  FakeDriverTime time(&log);
  DmaArena arena(1ull << 20);
  FakeVc6V3dMailbox model(&log);
  {
    hardware::vc4_display::RegisterMailboxPort port(model.regs, time);
    hardware::vc4_display::DmaMessageMemory memory;
    CHECK(memory.allocate(arena, hardware::vc4_display::chip_info(hardware::vc4_display::Chip::Bcm2712C0)));
    VcMailbox mailbox(port, memory);
    Vc6V3dFirmwareClock clock(mailbox);
    CHECK(clock.clock_id() == 5);
    CHECK(clock.set_enabled(true) == driver::ResourceStatus::Ok && model.on.count(5) == 1);
    CHECK(clock.rate() == 500'000'000);
    CHECK(clock.set_rate(600'000'000) == driver::ResourceStatus::Ok && clock.rate() == 600'000'000);
    CHECK(clock.set_rate(0) == driver::ResourceStatus::Unsupported && clock.set_rate(1ull << 32) == driver::ResourceStatus::Unsupported);
    model.refuse_off = true;   // the firmware answers that the clock stayed on
    CHECK(clock.set_enabled(false) == driver::ResourceStatus::Failed && model.on.count(5) == 1);
    model.refuse_off = false;
    CHECK(clock.set_enabled(false) == driver::ResourceStatus::Ok && model.on.empty());
    model.refuse = true;
    CHECK(clock.set_enabled(true) == driver::ResourceStatus::Failed && clock.rate() == 0);
    model.refuse = false;
    Vc6V3dFirmwareClock missing(mailbox, 77);   // a clock the firmware does not have: bit 1 in the answer
    CHECK(missing.set_enabled(true) == driver::ResourceStatus::Failed);
    model.silent = true;
    CHECK(clock.set_enabled(true) == driver::ResourceStatus::Failed && time.total_delay_us() >= 1'000'000);
    CHECK(clock.failures() == 4);
    memory.release();
  }
  CHECK(model.bad_messages == 0);
}

}  // namespace

int main() {
  test_registry();
  test_firmware_clock();
  test_2712_own_power();
  test_2712_firmware_failures();
  test_2712_no_mailbox();
  test_2711_lent_resources();
  test_2711_own_power();
  test_set_top_box();
  test_start_failures();
  test_allocation_failures();
  if (g_failed) {
    printf("Vc6V3dRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dRegistrationTest: all passed\n");
  return 0;
}
