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

// Host test of how driver units reach the system and of the kernel services they share: driver::DriverRegistry and DriverHost (Driver/DriverRegistry.hpp),
// FenceTimeline (Driver/Fence.hpp), SharedInterruptLine and DeferredWork (Driver/InterruptLines.hpp) with tests/FakeInterruptLines.hpp, and the firmware
// sources (Driver/FirmwareSource.hpp), with real threads where the code is meant for several.
//
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src tests/DriverRegistryTest.cpp tests/HostThreads.cpp src/Hardware/Driver/DriverRegistry.cpp
//       src/Hardware/WirelessInterface/WifiFirmwareSource.cpp src/FileSystem/Ram/*.cpp src/FileSystem/ChangeWatch.cpp src/FileSystem/FileSystemTypes.cpp -pthread
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"

using namespace hardware;
using namespace hardware::driver;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void sleep_ms(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
// Polls until `done` (at most two seconds: a failed expectation, not a hang).
template <class Done>
bool eventually(Done&& done) {
  for (uint32_t i = 0; i < 2000; ++i) {
    if (done()) return true;
    sleep_ms(1);
  }
  return done();
}

// --- Fake units. A factory is a plain function, so what each fake unit does is configured in a table indexed by its number.

struct UnitConfig {
  const char* name = "";
  bool create_null = false;
  bool start_fails = false;
  bool suspend_fails = false;
  bool resume_fails = false;
  bool offers_resources = false;
  INeuralProcessingUnit* npu = nullptr;
  IVideoCodecDevice* video = nullptr;
};
constexpr uint32_t kUnits = 12;
UnitConfig g_units[kUnits];
EventLog g_journal;
EventLog g_resource_log;
FakeResourceControl g_resources(g_resource_log);
std::atomic<uint32_t> g_created{0}, g_alive{0};

struct FakeInstance final : IDriverInstance {
  uint32_t unit;
  DriverBindContext context;
  std::string device;
  FakeInstance(uint32_t number, const DriverBindContext& bind) : unit(number), context(bind) {
    char pci[32];
    snprintf(pci, sizeof pci, "pci %04x:%04x", bind.pci_device.vendor_id, bind.pci_device.device_id);
    device = bind.platform_device ? std::string(bind.platform_device->name.view().data(), bind.platform_device->name.view().size()) : std::string(pci);
    g_alive.fetch_add(1);
    g_journal.add(std::string("create ") + g_units[unit].name + " " + device + " #" + std::to_string(bind.match_index) + (bind.services.resources ? " +resources" : ""));
  }
  ~FakeInstance() {
    g_alive.fetch_sub(1);
    g_journal.add(std::string("destroy ") + g_units[unit].name + " " + device);
  }
  const char* name() const override { return g_units[unit].name; }
  const char* status() const override { return "running"; }
  bool start() override {
    g_journal.add(std::string("start ") + g_units[unit].name + " " + device);
    return !g_units[unit].start_fails;
  }
  void stop() override { g_journal.add(std::string("stop ") + g_units[unit].name + " " + device); }
  bool suspend() override {
    g_journal.add(std::string("suspend ") + g_units[unit].name + " " + device);
    return !g_units[unit].suspend_fails;
  }
  bool resume() override {
    g_journal.add(std::string("resume ") + g_units[unit].name + " " + device);
    return !g_units[unit].resume_fails;
  }
  INeuralProcessingUnit* neural_processing_unit() override { return g_units[unit].npu; }
  IVideoCodecDevice* video_codec() override { return g_units[unit].video; }
  IResourceControl* resource_control() override { return g_units[unit].offers_resources ? &g_resources : nullptr; }
};

template <uint32_t N>
UniquePointer<IDriverInstance> create_unit(const DriverBindContext& context) {
  g_created.fetch_add(1);
  if (g_units[N].create_null || !context.services.allocator) {
    g_journal.add(std::string("refuse ") + g_units[N].name);
    return UniquePointer<IDriverInstance>();
  }
  return UniquePointer<IDriverInstance>::make_as<FakeInstance>(*context.services.allocator, N, context);
}
constexpr DriverFactory kFactories[kUnits] = {&create_unit<0>, &create_unit<1>, &create_unit<2>, &create_unit<3>, &create_unit<4>,  &create_unit<5>,
                                              &create_unit<6>, &create_unit<7>, &create_unit<8>, &create_unit<9>, &create_unit<10>, &create_unit<11>};

void reset_units() {
  for (UnitConfig& unit : g_units) unit = UnitConfig();
  g_journal.clear();
  g_created = 0;
}
INeuralProcessingUnit* fake_npu(uintptr_t n) { return reinterpret_cast<INeuralProcessingUnit*>(uintptr_t{0x10000} + n * 16); }   // (never dereferenced: an identity)
IVideoCodecDevice* fake_video(uintptr_t n) { return reinterpret_cast<IVideoCodecDevice*>(uintptr_t{0x20000} + n * 16); }

DriverDescription describe(uint32_t unit, const char* name, DriverKind kind, int8_t priority = 0) {
  g_units[unit].name = name;
  DriverDescription d;
  d.name = name;
  d.kind = kind;
  d.priority = priority;
  d.create = kFactories[unit];
  return d;
}
PciDeviceInfo pci_device(uint16_t vendor, uint16_t device, uint8_t class_code = 0x03, uint8_t subclass = 0x00) {
  PciDeviceInfo info = {};
  info.address = PciAddress{1, 0, 0};
  info.vendor_id = vendor;
  info.device_id = device;
  info.class_code = class_code;
  info.subclass = subclass;
  return info;
}

// --- The registry.

void test_registry_rules() {
  reset_units();
  static DriverRegistry registry;
  static constexpr StringView kNames[] = {"vendor,thing"};
  CHECK(registry.count() == 0 && registry.at(0) == nullptr && registry.by_name("x") == nullptr && !registry.match_pci(pci_device(1, 2)));
  // A description needs a factory and at least one pattern.
  DriverDescription d = describe(0, "thing", DriverKind::Gpu);
  CHECK(!registry.add(d));
  d.compatible = kNames;
  d.create = nullptr;
  CHECK(!registry.add(d) && registry.count() == 0);
  d.create = kFactories[0];
  CHECK(registry.add(d) && registry.count() == 1 && registry.at(0) != nullptr && registry.at(1) == nullptr);
  CHECK(registry.by_name("thing") == registry.at(0) && registry.by_name("thin") == nullptr && registry.by_name("things") == nullptr && registry.by_name("") == nullptr);
  CHECK(StringView(registry.at(0)->name).equals("thing") && registry.at(0)->kind == DriverKind::Gpu && registry.at(0)->create == kFactories[0]);
  // The table has room for kMaxDrivers and says so when it is full.
  static constexpr PciMatch kPci[] = {{0x1234, 0x0001}};
  DriverDescription filler = describe(1, "filler", DriverKind::Display);
  filler.pci = kPci;
  for (uint32_t i = 1; i < DriverRegistry::kMaxDrivers; ++i) CHECK(registry.add(filler));
  CHECK(registry.count() == DriverRegistry::kMaxDrivers && !registry.add(filler) && !registry.add(d) && registry.count() == DriverRegistry::kMaxDrivers);
  CHECK(registry.at(DriverRegistry::kMaxDrivers - 1) != nullptr && registry.at(DriverRegistry::kMaxDrivers) == nullptr && registry.at(~0u) == nullptr);
  // Every one of the equal entries is a candidate, in registration order.
  CHECK(registry.match_pci(pci_device(0x1234, 1), 0).description == registry.at(1) && registry.match_pci(pci_device(0x1234, 1), 7).description == registry.at(8));
  CHECK(registry.match_pci(pci_device(0x1234, 1), DriverRegistry::kMaxDrivers - 2).description == registry.at(DriverRegistry::kMaxDrivers - 1));
  CHECK(!registry.match_pci(pci_device(0x1234, 1), DriverRegistry::kMaxDrivers - 1));
}

void test_match_pci() {
  reset_units();
  DriverRegistry registry;
  // 0: a family by a masked id (0x73xx) or one exact id; 1: any display device of the vendor, as a fallback; 2: one exact id, preferred; 3: same priority as 0, later.
  static constexpr PciMatch kFamily[] = {{0x1002, 0x7300, 0xFF00}, {0x1002, 0x15BF}};
  static constexpr PciMatch kAnyDisplay[] = {{0x1002, 0, 0, 0x03}};
  static constexpr PciMatch kExact[] = {{0x1002, 0x73BF}};
  static constexpr PciMatch kLater[] = {{0x1002, 0x7300, 0xFF00, 0x03, 0x80}, {0x1002, 0x7300, 0xFF00, 0x03, 0x00}};
  DriverDescription family = describe(0, "family", DriverKind::Gpu, 1);
  family.pci = kFamily;
  DriverDescription any = describe(1, "any-display", DriverKind::Gpu, -1);
  any.pci = kAnyDisplay;
  DriverDescription exact = describe(2, "exact", DriverKind::Gpu, 5);
  exact.pci = kExact;
  DriverDescription later = describe(3, "later", DriverKind::Gpu, 1);
  later.pci = kLater;
  CHECK(registry.add(any) && registry.add(family) && registry.add(exact) && registry.add(later));

  // 0x73BF: exact (5), then family (1, registered before "later"), then later (1), then the fallback (-1), then nothing.
  const PciDeviceInfo navi = pci_device(0x1002, 0x73BF);
  DriverRegistry::Match m = registry.match_pci(navi);
  CHECK(m && StringView(m.description->name).equals("exact") && m.match_index == 0);
  m = registry.match_pci(navi, 1);
  CHECK(m && StringView(m.description->name).equals("family") && m.match_index == 0);
  m = registry.match_pci(navi, 2);
  CHECK(m && StringView(m.description->name).equals("later") && m.match_index == 1);   // (the second pattern: subclass 0)
  m = registry.match_pci(navi, 3);
  CHECK(m && StringView(m.description->name).equals("any-display"));
  CHECK(!registry.match_pci(navi, 4) && !registry.match_pci(navi, 1000));
  // The second pattern of a list, and its index.
  m = registry.match_pci(pci_device(0x1002, 0x15BF));
  CHECK(m && StringView(m.description->name).equals("family") && m.match_index == 1);
  // Class and subclass: 0xFF is "any"; otherwise they must be equal.
  m = registry.match_pci(pci_device(0x1002, 0x7340, 0x03, 0x80));
  CHECK(m && StringView(m.description->name).equals("family"));
  m = registry.match_pci(pci_device(0x1002, 0x7340, 0x03, 0x80), 1);
  CHECK(m && StringView(m.description->name).equals("later") && m.match_index == 0);
  m = registry.match_pci(pci_device(0x1002, 0x7340, 0x04, 0x00));                         // (not a display device: only the family pattern has no class)
  CHECK(m && StringView(m.description->name).equals("family") && !registry.match_pci(pci_device(0x1002, 0x7340, 0x04, 0x00), 1));
  m = registry.match_pci(pci_device(0x1002, 0x9999));
  CHECK(m && StringView(m.description->name).equals("any-display") && !registry.match_pci(pci_device(0x1002, 0x9999, 0x0C, 0x03)));
  // Another vendor, and a device one bit outside the mask.
  CHECK(!registry.match_pci(pci_device(0x10DE, 0x73BF, 0x02)) && !registry.match_pci(pci_device(0x1002, 0x7400, 0x02)));
  // A platform device matches no PCI pattern and the other way round.
  FakePlatformBus::Device device = FakePlatformBus::make("x@0", "vendor,x");
  CHECK(!registry.match_platform(device));
  static_assert(PciMatch{0x8086, 0x4600, 0xFF00}.matches(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x4680, 3, 0, 0}));
  static_assert(!PciMatch{0x8086, 0x4600, 0xFF00, 0x03, 0x00}.matches(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x4680, 3, 0x80, 0}));
}

void test_match_platform() {
  reset_units();
  DriverRegistry registry;
  static constexpr StringView kNpu[] = {"other,npu", "rockchip,rknn", "rockchip,rk3588-rknn-core"};
  static constexpr StringView kGeneric[] = {"rockchip,rknn"};
  static constexpr StringView kHids[] = {"ABCD0000", "RKCP0001", "PNP0D10"};
  static constexpr StringView kBoth[] = {"vendor,both"};
  static constexpr StringView kBothHid[] = {"BOTH0001"};
  DriverDescription npu = describe(0, "npu", DriverKind::NeuralProcessingUnit, 1);
  npu.compatible = kNpu;
  DriverDescription generic = describe(1, "generic", DriverKind::NeuralProcessingUnit);
  generic.compatible = kGeneric;
  DriverDescription acpi = describe(2, "acpi", DriverKind::Gpu);
  acpi.hid = kHids;
  DriverDescription both = describe(3, "both", DriverKind::Gpu);
  both.compatible = kBoth;
  both.hid = kBothHid;
  CHECK(registry.add(generic) && registry.add(npu) && registry.add(acpi) && registry.add(both));

  // A device tree node with two compatible strings: the description's first pattern that the device has decides the index.
  FakePlatformBus::Device core = FakePlatformBus::make("npu@fdab0000", "rockchip,rk3588-rknn-core");
  core.compatible[1].assign("rockchip,rknn");
  core.compatible_count = 2;
  DriverRegistry::Match m = registry.match_platform(core);
  CHECK(m && StringView(m.description->name).equals("npu") && m.match_index == 1);
  m = registry.match_platform(core, 1);
  CHECK(m && StringView(m.description->name).equals("generic") && m.match_index == 0 && !registry.match_platform(core, 2));
  core.compatible_count = 1;                                   // only the specific string now
  m = registry.match_platform(core);
  CHECK(m && StringView(m.description->name).equals("npu") && m.match_index == 2 && !registry.match_platform(core, 1));
  // Whole strings only.
  CHECK(!registry.match_platform(FakePlatformBus::make("a", "rockchip,rkn")) && !registry.match_platform(FakePlatformBus::make("a", "rockchip,rknn2")) &&
        !registry.match_platform(FakePlatformBus::make("a", "rockchip")));
  // A device tree node is never matched through the ACPI id list, even when a string is the same.
  CHECK(!registry.match_platform(FakePlatformBus::make("a", "RKCP0001")));
  FakePlatformBus::Device nameless;
  CHECK(!registry.match_platform(nameless));

  // ACPI: by _HID ...
  FakePlatformBus::Device by_hid;
  by_hid.name.assign("\\_SB.NPU0");
  by_hid.hid.assign("RKCP0001");
  by_hid.compatible[0].assign("RKCP0001");                     // (an ACPI bus lists the _HID, then the _CIDs)
  by_hid.compatible_count = 1;
  m = registry.match_platform(by_hid);
  CHECK(m && StringView(m.description->name).equals("acpi") && m.match_index == 1);
  // ... by a _CID ...
  FakePlatformBus::Device by_cid;
  by_cid.hid.assign("XXXX1234");
  by_cid.compatible[0].assign("XXXX1234");
  by_cid.compatible[1].assign("PNP0D10");
  by_cid.compatible_count = 2;
  m = registry.match_platform(by_cid);
  CHECK(m && StringView(m.description->name).equals("acpi") && m.match_index == 2);
  // ... by the _HID alone, when the bus did not repeat it in the list; and not at all for another id.
  FakePlatformBus::Device hid_only;
  hid_only.hid.assign("ABCD0000");
  m = registry.match_platform(hid_only);
  CHECK(m && StringView(m.description->name).equals("acpi") && m.match_index == 0);
  hid_only.hid.assign("ABCD0001");
  CHECK(!registry.match_platform(hid_only));
  // A description with both kinds of pattern: found by either.
  m = registry.match_platform(FakePlatformBus::make("b@0", "vendor,both"));
  CHECK(m && StringView(m.description->name).equals("both") && m.match_index == 0);
  FakePlatformBus::Device both_acpi;
  both_acpi.hid.assign("BOTH0001");
  m = registry.match_platform(both_acpi);
  CHECK(m && StringView(m.description->name).equals("both") && m.match_index == 0);
  CHECK(!registry.match_pci(pci_device(0x1002, 0x73BF)));
}

// --- The host.

struct World {
  DmaArena arena;
  DriverRegistry registry;
  DriverServices services;
  World() { services.allocator = &arena; }
};

void test_host_platform() {
  reset_units();
  g_resource_log.clear();
  static constexpr StringView kNpu[] = {"t,npu"}, kCru[] = {"t,cru"}, kCodec[] = {"t,codec"}, kDual[] = {"t,dual"}, kBad[] = {"t,bad"}, kPmu[] = {"t,pmu"};
  World world;
  DriverDescription npu = describe(0, "npu", DriverKind::NeuralProcessingUnit);
  npu.compatible = kNpu;
  DriverDescription cru = describe(1, "cru", DriverKind::Support);
  cru.compatible = kCru;
  DriverDescription codec = describe(2, "codec", DriverKind::VideoCodec);
  codec.compatible = kCodec;
  DriverDescription dual_a = describe(3, "dual-a", DriverKind::Gpu, 2);      // refuses the device (no instance)
  dual_a.compatible = kDual;
  DriverDescription dual_b = describe(4, "dual-b", DriverKind::Gpu, 1);      // builds an instance whose start() fails
  dual_b.compatible = kDual;
  DriverDescription dual_c = describe(5, "dual-c", DriverKind::Gpu, 0);      // works
  dual_c.compatible = kDual;
  DriverDescription bad = describe(6, "bad", DriverKind::Display);          // the only unit for its device, and it fails
  bad.compatible = kBad;
  DriverDescription pmu = describe(7, "pmu", DriverKind::Support);          // a support unit that offers no resource control
  pmu.compatible = kPmu;
  g_units[0].npu = fake_npu(1);
  g_units[1].offers_resources = true;
  g_units[2].video = fake_video(1);
  g_units[3].create_null = true;
  g_units[4].start_fails = true;
  g_units[6].start_fails = true;
  for (const DriverDescription* d : {&npu, &cru, &codec, &dual_c, &dual_b, &dual_a, &bad, &pmu}) CHECK(world.registry.add(*d));

  FakePlatformBus bus;
  bus.add(FakePlatformBus::make("npu@0", "t,npu"));
  bus.add(FakePlatformBus::make("dual@0", "t,dual"));
  FakePlatformBus::Device disabled = FakePlatformBus::make("npu@1", "t,npu");
  disabled.enabled = false;
  bus.add(disabled);
  bus.add(FakePlatformBus::make("codec@0", "t,codec"));
  bus.add(FakePlatformBus::make("unknown@0", "t,none"));
  bus.add(FakePlatformBus::make("bad@0", "t,bad"));
  bus.add(FakePlatformBus::make("pmu@0", "t,pmu"));
  bus.add(FakePlatformBus::make("cru@0", "t,cru"));
  bus.add(FakePlatformBus::make("npu@2", "t,npu"));

  {
    DriverHost host(world.registry, world.services);
    CHECK(host.count() == 0 && host.instance(0) == nullptr && host.neural_processing_unit() == nullptr && host.video_codec() == nullptr && &host.registry() == &world.registry);
    CHECK(host.services().resources == nullptr && host.services().platform == nullptr && host.suspend_all() == 0 && host.resume_all() == 0);
    const DriverHost::Started started = host.start_platform_devices(bus);
    // Seven enabled devices have a unit (not the disabled core, not the unknown node); bad@0 could not be started.
    CHECK(started.matched == 7 && started.started == 6 && host.count() == 6 && g_alive.load() == 6);
    CHECK(host.services().platform == &bus && host.services().resources == &g_resources);
    // Support units first, in bus order; then the rest in bus order. The units started after the clock controller were lent its resource control; the
    // support units themselves were not (there was none yet).
    CHECK(g_journal.events == std::vector<std::string>({
        "create pmu pmu@0 #0", "start pmu pmu@0",
        "create cru cru@0 #0", "start cru cru@0",
        "create npu npu@0 #0 +resources", "start npu npu@0",
        "refuse dual-a",
        "create dual-b dual@0 #0 +resources", "start dual-b dual@0", "destroy dual-b dual@0",
        "create dual-c dual@0 #0 +resources", "start dual-c dual@0",
        "create codec codec@0 #0 +resources", "start codec codec@0",
        "create bad bad@0 #0 +resources", "start bad bad@0", "destroy bad bad@0",
        "create npu npu@2 #0 +resources", "start npu npu@2"}));
    if (g_journal.events.size() != 19) g_journal.dump();
    // The instances, in the order they started, and what they offer.
    const char* const wanted[] = {"pmu", "cru", "npu", "dual-c", "codec", "npu"};
    for (uint32_t i = 0; i < 6; ++i) CHECK(host.instance(i) != nullptr && StringView(host.instance(i)->name()).equals(wanted[i]));
    CHECK(host.instance(6) == nullptr && host.instance(~0u) == nullptr);
    CHECK(host.neural_processing_unit() == fake_npu(1) && host.neural_processing_unit(1) == fake_npu(1) && host.neural_processing_unit(2) == nullptr);
    CHECK(host.video_codec() == fake_video(1) && host.video_codec(1) == nullptr);
    CHECK(host.instance(1)->resource_control() == &g_resources && host.instance(0)->resource_control() == nullptr && host.instance(2)->display() == nullptr &&
          host.instance(2)->probe() == nullptr && host.instance(2)->graphics_device() == nullptr && host.instance(2)->shader_backend() == nullptr && host.instance(2)->panel() == nullptr);
    // What a factory was handed.
    const FakeInstance* first_npu = static_cast<FakeInstance*>(host.instance(2));
    CHECK(first_npu->context.platform_device == bus.device(0) && !first_npu->context.is_pci() && first_npu->context.pci_device.vendor_id == 0 &&
          first_npu->context.services.allocator == &world.arena && first_npu->context.services.platform == &bus && first_npu->context.services.resources == &g_resources);

    // Sleep: last started first. A unit that says no is still asked, the others too; the count is of those that said yes.
    g_journal.clear();
    g_units[5].suspend_fails = true;
    CHECK(host.suspend_all() == 5);
    CHECK(g_journal.events == std::vector<std::string>({"suspend npu npu@2", "suspend codec codec@0", "suspend dual-c dual@0", "suspend npu npu@0", "suspend cru cru@0", "suspend pmu pmu@0"}));
    // Wake: in start order. The codec does not come back: it is stopped and dropped, its slot stays empty, the others keep their numbers.
    g_journal.clear();
    g_units[2].resume_fails = true;
    CHECK(host.resume_all() == 5 && host.count() == 6 && g_alive.load() == 5);
    CHECK(g_journal.events == std::vector<std::string>({"resume pmu pmu@0", "resume cru cru@0", "resume npu npu@0", "resume dual-c dual@0", "resume codec codec@0", "stop codec codec@0",
                                                         "destroy codec codec@0", "resume npu npu@2"}));
    CHECK(host.instance(4) == nullptr && host.instance(5) != nullptr && StringView(host.instance(5)->name()).equals("npu") && host.video_codec() == nullptr &&
          host.neural_processing_unit(1) == fake_npu(1) && host.services().resources == &g_resources);
    // The next sleep and wake pass over the empty slot. This time the clock controller is lost: its resource control is no longer lent.
    g_journal.clear();
    CHECK(host.suspend_all() == 4);
    g_units[1].resume_fails = true;
    CHECK(host.resume_all() == 4 && host.services().resources == nullptr && host.instance(1) == nullptr && g_alive.load() == 4);
    CHECK(g_journal.contains("stop cru cru@0") && g_journal.in_order({"resume pmu pmu@0", "resume cru cru@0", "stop cru cru@0", "resume npu npu@0", "resume npu npu@2"}));

    // stop_all: the rest in reverse, each stopped once and destroyed; the host is empty and can be used again.
    g_journal.clear();
    host.stop_all();
    CHECK(g_journal.events == std::vector<std::string>({"stop npu npu@2", "destroy npu npu@2", "stop dual-c dual@0", "destroy dual-c dual@0", "stop npu npu@0", "destroy npu npu@0",
                                                         "stop pmu pmu@0", "destroy pmu pmu@0"}));
    CHECK(host.count() == 0 && host.instance(0) == nullptr && host.neural_processing_unit() == nullptr && g_alive.load() == 0);
    host.stop_all();
    g_units[1].resume_fails = g_units[2].resume_fails = false;
    const DriverHost::Started again = host.start_platform_devices(bus);
    CHECK(again.matched == 7 && again.started == 6 && host.count() == 6 && host.services().resources == &g_resources);
    g_journal.clear();
  }
  // The destructor stopped what was running.
  CHECK(g_alive.load() == 0 && g_journal.in_order({"stop npu npu@2", "stop codec codec@0", "stop dual-c dual@0", "stop npu npu@0", "stop cru cru@0", "stop pmu pmu@0"}));
  CHECK(world.arena.live_heap_allocations() == 0);

  // A device whose best unit is a support unit is handled once, with the support units, even if an ordinary unit matches it too (and the other way round).
  {
    reset_units();
    World mixed;
    static constexpr StringView kMixed[] = {"t,mixed"}, kOther[] = {"t,other"};
    DriverDescription support = describe(0, "mixed-support", DriverKind::Support, 1);
    support.compatible = kMixed;
    DriverDescription plain = describe(1, "mixed-plain", DriverKind::Gpu, 0);
    plain.compatible = kMixed;
    DriverDescription other_plain = describe(2, "other-plain", DriverKind::Gpu, 1);
    other_plain.compatible = kOther;
    DriverDescription other_support = describe(3, "other-support", DriverKind::Support, 0);
    other_support.compatible = kOther;
    for (const DriverDescription* d : {&support, &plain, &other_plain, &other_support}) CHECK(mixed.registry.add(*d));
    FakePlatformBus two;
    two.add(FakePlatformBus::make("other@0", "t,other"));
    two.add(FakePlatformBus::make("mixed@0", "t,mixed"));
    DriverHost host(mixed.registry, mixed.services);
    DriverHost::Started started = host.start_platform_devices(two);
    CHECK(started.matched == 2 && started.started == 2 && host.count() == 2);
    CHECK(g_journal.events == std::vector<std::string>({"create mixed-support mixed@0 #0", "start mixed-support mixed@0", "create other-plain other@0 #0", "start other-plain other@0"}));
    // When the preferred unit fails, the device falls back to its next candidate in the same pass, whatever that one's kind.
    host.stop_all();
    g_journal.clear();
    g_units[0].start_fails = true;
    g_units[2].create_null = true;
    started = host.start_platform_devices(two);
    CHECK(started.matched == 2 && started.started == 2);
    CHECK(g_journal.events == std::vector<std::string>({"create mixed-support mixed@0 #0", "start mixed-support mixed@0", "destroy mixed-support mixed@0", "create mixed-plain mixed@0 #0",
                                                         "start mixed-plain mixed@0", "refuse other-plain", "create other-support other@0 #0", "start other-support other@0"}));
  }
  CHECK(g_alive.load() == 0);

  // An empty bus, and a registry without units.
  {
    World empty;
    FakePlatformBus none;
    DriverHost host(empty.registry, empty.services);
    DriverHost::Started started = host.start_platform_devices(none);
    CHECK(started.matched == 0 && started.started == 0 && host.count() == 0);
    started = host.start_platform_devices(bus);
    CHECK(started.matched == 0 && started.started == 0 && host.bind_pci(pci_device(1, 2)) == nullptr);
  }
}

void test_host_pci_and_limits() {
  reset_units();
  World world;
  static constexpr PciMatch kGpu[] = {{0x10DE, 0x2000, 0xF000}, {0x10DE, 0x1F00, 0xFF00}};
  static constexpr PciMatch kFallback[] = {{0x10DE, 0, 0, 0x03}};
  static constexpr StringView kMany[] = {"t,many"};
  DriverDescription gpu = describe(0, "gpu", DriverKind::Gpu, 1);
  gpu.pci = kGpu;
  DriverDescription fallback = describe(1, "fallback", DriverKind::Gpu);
  fallback.pci = kFallback;
  DriverDescription many = describe(2, "many", DriverKind::Display);
  many.compatible = kMany;
  CHECK(world.registry.add(gpu) && world.registry.add(fallback) && world.registry.add(many));
  {
    DriverHost host(world.registry, world.services);
    // No unit for the function: nothing happens.
    CHECK(host.bind_pci(pci_device(0x8086, 0x1234)) == nullptr && g_created.load() == 0 && host.count() == 0);
    // A match: the factory sees the function and which pattern matched.
    IDriverInstance* a = host.bind_pci(pci_device(0x10DE, 0x1F82));
    CHECK(a != nullptr && host.count() == 1 && host.instance(0) == a && StringView(a->name()).equals("gpu"));
    if (a) {
      const FakeInstance* fake = static_cast<FakeInstance*>(a);
      CHECK(fake->context.is_pci() && fake->context.platform_device == nullptr && fake->context.pci_device.vendor_id == 0x10DE && fake->context.pci_device.device_id == 0x1F82 &&
            fake->context.pci_device.address.bus == 1 && fake->context.match_index == 1 && fake->context.services.allocator == &world.arena);
    }
    // The preferred unit fails to start: the next one gets the device. Both fail: no instance, nothing kept.
    g_units[0].start_fails = true;
    g_journal.clear();
    IDriverInstance* b = host.bind_pci(pci_device(0x10DE, 0x2204));
    CHECK(b != nullptr && StringView(b->name()).equals("fallback") && host.count() == 2);
    CHECK(g_journal.events == std::vector<std::string>({"create gpu pci 10de:2204 #0", "start gpu pci 10de:2204", "destroy gpu pci 10de:2204", "create fallback pci 10de:2204 #0",
                                                         "start fallback pci 10de:2204"}));
    g_units[1].create_null = true;
    CHECK(host.bind_pci(pci_device(0x10DE, 0x2204)) == nullptr && host.count() == 2 && g_alive.load() == 2);
    g_units[0].start_fails = g_units[1].create_null = false;

    // The table holds kMaxInstances: the devices beyond that are matched but not started, and their factories are not even called.
    FakePlatformBus bus;
    for (uint32_t i = 0; i < DriverHost::kMaxInstances + 6; ++i) {
      char name[24];
      snprintf(name, sizeof name, "many@%u", i);
      bus.add(FakePlatformBus::make(name, "t,many"));
    }
    g_created = 0;
    const DriverHost::Started started = host.start_platform_devices(bus);
    CHECK(started.matched == DriverHost::kMaxInstances + 6 && started.started == DriverHost::kMaxInstances - 2 && host.count() == DriverHost::kMaxInstances);
    CHECK(g_created.load() == DriverHost::kMaxInstances - 2 && g_alive.load() == DriverHost::kMaxInstances);
    CHECK(host.bind_pci(pci_device(0x10DE, 0x1F82)) == nullptr && g_created.load() == DriverHost::kMaxInstances - 2 && host.instance(DriverHost::kMaxInstances) == nullptr);
    CHECK(host.instance(DriverHost::kMaxInstances - 1) != nullptr && host.suspend_all() == DriverHost::kMaxInstances && host.resume_all() == DriverHost::kMaxInstances);
  }
  CHECK(g_alive.load() == 0 && world.arena.live_heap_allocations() == 0);

  // A factory that finds no allocator among the services gives no instance; the host carries on.
  {
    DriverServices bare;
    DriverHost host(world.registry, bare);
    CHECK(host.bind_pci(pci_device(0x10DE, 0x1F82)) == nullptr && host.count() == 0);
  }
  // No memory for the instance.
  {
    DriverHost host(world.registry, world.services);
    world.arena.fail_after(0);
    CHECK(host.bind_pci(pci_device(0x10DE, 0x1F82)) == nullptr && host.count() == 0);
    world.arena.clear_failures();
    CHECK(host.bind_pci(pci_device(0x10DE, 0x1F82)) != nullptr && host.count() == 1);
  }
  CHECK(g_alive.load() == 0 && world.arena.live_heap_allocations() == 0);
}

void test_registry_threads() {
  reset_units();
  // Writers register while readers match: a reader sees whole entries only, and every entry is found once its add() has returned.
  static DriverRegistry registry;
  constexpr uint32_t kWriters = 4, kPerWriter = 30, kReaders = 4;
  static PciMatch patterns[kWriters * kPerWriter];
  for (uint32_t i = 0; i < kWriters * kPerWriter; ++i) patterns[i] = PciMatch{0x1AF4, static_cast<uint16_t>(0x1000 + i)};
  g_units[0].name = "threaded";
  std::atomic<bool> done{false};
  std::atomic<uint32_t> bad{0}, added{0};
  std::vector<std::thread> threads;
  for (uint32_t r = 0; r < kReaders; ++r) {
    threads.emplace_back([&] {
      while (!done.load()) {
        for (uint32_t i = 0; i < kWriters * kPerWriter; ++i) {
          const DriverRegistry::Match m = registry.match_pci(pci_device(0x1AF4, static_cast<uint16_t>(0x1000 + i), 0x02));
          if (m && (m.description->create != kFactories[0] || m.description->pci.size() != 1 || m.description->pci[0].device != 0x1000 + i || m.match_index != 0)) bad.fetch_add(1);
        }
        if (registry.count() > kWriters * kPerWriter || (registry.count() && !registry.at(registry.count() - 1))) bad.fetch_add(1);
        (void)registry.by_name("threaded");
      }
    });
  }
  for (uint32_t w = 0; w < kWriters; ++w) {
    threads.emplace_back([&, w] {
      for (uint32_t i = 0; i < kPerWriter; ++i) {
        DriverDescription d;
        d.name = "threaded";
        d.create = kFactories[0];
        d.pci = ArrayView<const PciMatch>(&patterns[w * kPerWriter + i], 1);
        if (!registry.add(d)) bad.fetch_add(1);
        // Published: a lookup right after add() finds it.
        const DriverRegistry::Match m = registry.match_pci(pci_device(0x1AF4, static_cast<uint16_t>(0x1000 + w * kPerWriter + i), 0x02));
        if (!m || m.description->pci.data() != &patterns[w * kPerWriter + i]) bad.fetch_add(1);
        added.fetch_add(1);
        if ((i & 7) == 0) std::this_thread::yield();
      }
    });
  }
  CHECK(eventually([&] { return added.load() == kWriters * kPerWriter; }));
  done = true;
  for (std::thread& thread : threads) thread.join();
  CHECK(bad.load() == 0 && registry.count() == kWriters * kPerWriter);
  for (uint32_t i = 0; i < kWriters * kPerWriter; ++i) CHECK(registry.match_pci(pci_device(0x1AF4, static_cast<uint16_t>(0x1000 + i))));

  // Threads binding PCI functions through one host (hot-plug): every bind gets its own instance and its own slot.
  {
    World world;
    static constexpr PciMatch kAny[] = {{0x1AF4, 0, 0}};
    DriverDescription any = describe(1, "hotplug", DriverKind::Gpu);
    any.pci = kAny;
    CHECK(world.registry.add(any));
    DriverHost host(world.registry, world.services);
    constexpr uint32_t kBinders = 8, kEach = 6;
    static IDriverInstance* bound[kBinders * kEach];
    std::vector<std::thread> binders;
    std::atomic<bool> stop{false};
    std::thread reader([&] {
      while (!stop.load()) {
        const uint32_t count = host.count();
        if (count && !host.instance(count - 1)) bad.fetch_add(1);
        (void)host.neural_processing_unit();
      }
    });
    for (uint32_t t = 0; t < kBinders; ++t) {
      binders.emplace_back([&, t] {
        for (uint32_t i = 0; i < kEach; ++i) bound[t * kEach + i] = host.bind_pci(pci_device(0x1AF4, static_cast<uint16_t>(t * 100 + i)));
      });
    }
    for (std::thread& thread : binders) thread.join();
    stop = true;
    reader.join();
    CHECK(host.count() == kBinders * kEach && g_alive.load() == kBinders * kEach && bad.load() == 0);
    for (uint32_t i = 0; i < kBinders * kEach; ++i) {
      CHECK(bound[i] != nullptr);
      uint32_t slots = 0;
      for (uint32_t s = 0; s < host.count(); ++s) slots += host.instance(s) == bound[i];
      CHECK(slots == 1);
    }
  }
  CHECK(g_alive.load() == 0);
}

// --- Fences.

void test_fences() {
  static_assert(alignof(FenceTimeline) >= kCacheLineBytes);
  {
    FenceTimeline timeline;
    CHECK(timeline.last_created() == 0 && timeline.last_signalled() == 0 && timeline.finished(0));
    const uint64_t a = timeline.create(), b = timeline.create(), c = timeline.create();
    CHECK(a == 1 && b == 2 && c == 3 && timeline.last_created() == 3 && !timeline.finished(a));
    // Not finished: a zero timeout only looks, a real one waits that long.
    CHECK(timeline.wait(a, 0) == FenceStatus::TimedOut);
    const auto before = std::chrono::steady_clock::now();
    CHECK(timeline.wait(a, 20000) == FenceStatus::TimedOut);
    CHECK(std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(20));
    timeline.signal(a);
    CHECK(timeline.finished(a) && !timeline.finished(b) && timeline.last_signalled() == 1 && timeline.wait(a, 0) == FenceStatus::Done && timeline.wait(a, 1000) == FenceStatus::Done);
    // A failed fence; the earlier one keeps its answer.
    timeline.signal(b, true);
    CHECK(timeline.wait(b, 0) == FenceStatus::Failed && timeline.wait(b, 1000) == FenceStatus::Failed && timeline.wait(a, 0) == FenceStatus::Done && timeline.wait(c, 0) == FenceStatus::TimedOut);
    // Signalling again, or an older number, changes nothing: not the position, not the answers.
    timeline.signal(b);
    timeline.signal(a, true);
    timeline.signal(0, true);
    CHECK(timeline.last_signalled() == 2 && timeline.wait(b, 0) == FenceStatus::Failed && timeline.wait(a, 0) == FenceStatus::Done);
    // Skipping ahead finishes the ones passed over, as done.
    const uint64_t d = timeline.create(), e = timeline.create();
    timeline.signal(e);
    CHECK(timeline.wait(c, 0) == FenceStatus::Done && timeline.wait(d, 0) == FenceStatus::Done && timeline.wait(e, 0) == FenceStatus::Done && timeline.last_signalled() == 5);
    timeline.signal(d, true);                                    // (too late: ignored)
    CHECK(timeline.wait(d, 0) == FenceStatus::Done);
    // A number that was never handed out is simply not finished yet.
    CHECK(timeline.wait(e + 1, 0) == FenceStatus::TimedOut && timeline.wait(e + 1, 3000) == FenceStatus::TimedOut && timeline.wait(~uint64_t{0}, 0) == FenceStatus::TimedOut);
  }
  // The last kRememberedFailures failures are remembered; older failed fences answer Done.
  {
    FenceTimeline timeline;
    const uint32_t count = FenceTimeline::kRememberedFailures + 8;
    for (uint32_t i = 0; i < count; ++i) timeline.signal(timeline.create(), true);
    uint32_t failed = 0, done = 0;
    for (uint32_t i = 1; i <= count; ++i) {
      const FenceStatus status = timeline.wait(i, 0);
      failed += status == FenceStatus::Failed;
      done += status == FenceStatus::Done;
      CHECK((status == FenceStatus::Failed) == (i > 8));
    }
    CHECK(failed == FenceTimeline::kRememberedFailures && done == 8);
    // Good ones between failures do not use the memory up.
    for (uint32_t i = 0; i < 100; ++i) timeline.signal(timeline.create());
    CHECK(timeline.wait(count, 0) == FenceStatus::Failed && timeline.wait(count + 50, 0) == FenceStatus::Done);
  }
  // Many waiters, one signaller: every waiter gets the answer of its own fence, whichever fence it waits for and however the wake-ups fall.
  {
    FenceTimeline timeline;
    constexpr uint32_t kWaiters = 8, kFences = 200;
    std::atomic<uint32_t> bad{0}, finished{0};
    std::vector<std::thread> waiters;
    for (uint32_t w = 0; w < kWaiters; ++w) {
      waiters.emplace_back([&, w] {
        for (uint64_t fence = 1 + w % 3; fence <= kFences; fence += 1 + w) {
          const FenceStatus status = timeline.wait(fence, 5000000);
          const FenceStatus wanted = fence % 7 == 0 ? FenceStatus::Failed : FenceStatus::Done;
          if (status != wanted || !timeline.finished(fence)) bad.fetch_add(1);
        }
        finished.fetch_add(1);
      });
    }
    std::thread signaller([&] {
      for (uint32_t i = 1; i <= kFences; ++i) {
        const uint64_t fence = timeline.create();
        if ((i & 15) == 0) sleep_ms(1);
        timeline.signal(fence, fence % 7 == 0);
      }
    });
    signaller.join();
    for (std::thread& thread : waiters) thread.join();
    // (the failures this test asks about are all within the last kRememberedFailures failed fences only for the late ones: 200/7 = 28 failures in all)
    CHECK(bad.load() == 0 && finished.load() == kWaiters && timeline.last_signalled() == kFences && timeline.last_created() == kFences);
  }
  // Several threads creating: every number is handed out once.
  {
    FenceTimeline timeline;
    constexpr uint32_t kThreads = 6, kEach = 5000;
    static uint8_t seen[kThreads * kEach + 1];
    memset(seen, 0, sizeof seen);
    std::atomic<uint32_t> bad{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < kThreads; ++t) {
      threads.emplace_back([&] {
        for (uint32_t i = 0; i < kEach; ++i) {
          const uint64_t fence = timeline.create();
          if (fence == 0 || fence > kThreads * kEach || __atomic_exchange_n(&seen[fence], uint8_t{1}, __ATOMIC_ACQ_REL)) bad.fetch_add(1);
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
    CHECK(bad.load() == 0 && timeline.last_created() == kThreads * kEach);
  }
  // A waiter that is already waiting when its fence is abandoned.
  {
    FenceTimeline timeline;
    const uint64_t fence = timeline.create();
    std::atomic<int> answer{-1};
    std::thread waiter([&] { answer = static_cast<int>(timeline.wait(fence, 5000000)); });
    sleep_ms(10);
    CHECK(answer.load() == -1);
    timeline.signal(fence, true);
    waiter.join();
    CHECK(answer.load() == static_cast<int>(FenceStatus::Failed));
  }
}

// --- Interrupt lines.

struct Counter {
  std::atomic<uint32_t> calls{0};
  bool mine = true;
};
bool count_routine(void* context) {
  Counter* counter = static_cast<Counter*>(context);
  counter->calls.fetch_add(1);
  return counter->mine;
}
struct Gate {
  std::atomic<bool> entered{false}, release{false};
};
bool gate_routine(void* context) {
  Gate* gate = static_cast<Gate*>(context);
  gate->entered = true;
  while (!gate->release.load()) std::this_thread::yield();
  return true;
}
struct Guarded {
  std::atomic<bool> alive{false};
  std::atomic<uint32_t> calls{0}, after_removal{0};
};
bool guarded_routine(void* context) {
  Guarded* guarded = static_cast<Guarded*>(context);
  guarded->calls.fetch_add(1);
  if (!guarded->alive.load()) guarded->after_removal.fetch_add(1);
  return true;
}

void test_shared_line() {
  SharedInterruptLine line;
  Counter a, b, c, d, e;
  CHECK(line.empty() && !line.dispatch());
  CHECK(line.add(&count_routine, &a) && !line.empty() && line.dispatch() && a.calls.load() == 1);
  // Every sharer is called, and the answer is whether any of them took the interrupt.
  b.mine = false;
  CHECK(line.add(&count_routine, &b) && line.dispatch() && a.calls.load() == 2 && b.calls.load() == 1);
  a.mine = false;
  CHECK(!line.dispatch() && a.calls.load() == 3 && b.calls.load() == 2);
  // The table holds kMaxSharers.
  CHECK(line.add(&count_routine, &c) && line.add(&count_routine, &d) && !line.add(&count_routine, &e));
  static_assert(SharedInterruptLine::kMaxSharers == 4);
  CHECK(line.dispatch() && c.calls.load() == 1 && d.calls.load() == 1 && e.calls.load() == 0);
  // Removing: only the pair that was added; the slot is free for another afterwards.
  CHECK(!line.remove(&count_routine, &e, [] {}) && !line.remove(&gate_routine, &a, [] {}));
  CHECK(line.remove(&count_routine, &b, [] {}) && !line.remove(&count_routine, &b, [] {}));
  CHECK(line.dispatch() && b.calls.load() == 3 && a.calls.load() == 5);
  CHECK(line.add(&count_routine, &e) && line.dispatch() && e.calls.load() == 1);
  for (Counter* counter : {&a, &c, &d, &e}) CHECK(line.remove(&count_routine, counter, [] {}));
  CHECK(line.empty() && !line.dispatch());

  // remove() returns only when no dispatch is inside the routine any more.
  {
    Gate gate;
    CHECK(line.add(&gate_routine, &gate));
    std::thread interrupt([&] { (void)line.dispatch(); });
    CHECK(eventually([&] { return gate.entered.load(); }));
    std::atomic<bool> removed{false};
    std::atomic<uint32_t> relaxed{0};
    std::thread remover([&] {
      (void)line.remove(&gate_routine, &gate, [&] { relaxed.fetch_add(1); std::this_thread::yield(); });
      removed = true;
    });
    sleep_ms(30);
    CHECK(!removed.load() && relaxed.load() > 0);       // (still waiting, and it called `relax` while it did)
    gate.release = true;
    remover.join();
    interrupt.join();
    CHECK(removed.load() && line.empty());
  }
  // The same under load: interrupts arrive all the time while a routine is attached and detached again and again; never is it called after its remove()
  // returned (its context could be gone by then).
  {
    Guarded guarded;
    std::atomic<bool> stop{false};
    std::vector<std::thread> interrupts;
    for (uint32_t i = 0; i < 3; ++i) {
      interrupts.emplace_back([&] {
        while (!stop.load()) (void)line.dispatch();
      });
    }
    for (uint32_t round = 0; round < 30000; ++round) {
      guarded.alive = true;
      if (!line.add(&guarded_routine, &guarded)) ++g_failed;
      if ((round & 255) == 0) std::this_thread::yield();
      if (!line.remove(&guarded_routine, &guarded, [] { std::this_thread::yield(); })) ++g_failed;
      guarded.alive = false;
    }
    stop = true;
    for (std::thread& thread : interrupts) thread.join();
    CHECK(guarded.after_removal.load() == 0 && line.empty());
  }
}

void test_fake_lines() {
  EventLog log;
  FakeInterruptLines lines(&log);
  Counter npu, iommu, other;
  CHECK(lines.attached(110) == 0 && lines.total_attached() == 0 && !lines.raise(110) && lines.raised(110) == 0);
  // Two devices on one line (as the RK3588 NPU core and its IOMMU), a third on another.
  CHECK(lines.attach(110, true, true, &count_routine, &npu, "rknn") && lines.attach(110, true, true, &count_routine, &iommu, "rknn-iommu") &&
        lines.attach(111, false, false, &count_routine, &other, "other"));
  CHECK(lines.attached(110) == 2 && lines.attached(111) == 1 && lines.total_attached() == 3);
  CHECK(log.events == std::vector<std::string>({"irq attach 110 rknn", "irq attach 110 rknn-iommu", "irq attach 111 other"}));
  iommu.mine = false;
  CHECK(lines.raise(110) && npu.calls.load() == 1 && iommu.calls.load() == 1 && other.calls.load() == 0 && lines.raised(110) == 1 && lines.unhandled(110) == 0);
  npu.mine = false;                                              // nobody's: counted as unhandled
  CHECK(!lines.raise(110) && lines.raised(110) == 2 && lines.unhandled(110) == 1);
  CHECK(lines.raise(111) && other.calls.load() == 1 && lines.raised(111) == 1);
  // No routine, a full line, and a platform that cannot deliver the line.
  Counter extra[3];
  CHECK(!lines.attach(110, true, true, nullptr, &npu, "none"));
  CHECK(lines.attach(110, true, true, &count_routine, &extra[0], "x") && lines.attach(110, true, true, &count_routine, &extra[1], "y") &&
        !lines.attach(110, true, true, &count_routine, &extra[2], "z") && lines.attached(110) == 4);
  lines.refuse_attach = true;
  CHECK(!lines.attach(112, true, true, &count_routine, &extra[2], "refused") && lines.attached(112) == 0);
  lines.refuse_attach = false;
  // Detach: the routine is no longer called; unknown pairs and lines are ignored.
  lines.detach(110, &count_routine, &npu);
  lines.detach(110, &count_routine, &npu);
  lines.detach(110, &count_routine, &other);
  lines.detach(999, &count_routine, &npu);
  CHECK(lines.attached(110) == 3 && log.find("irq detach 110") >= 0 && log.find("irq detach 110", static_cast<uint64_t>(log.find("irq detach 110")) + 1) < 0);
  const uint32_t before = npu.calls.load();
  (void)lines.raise(110);
  CHECK(npu.calls.load() == before && iommu.calls.load() == 3 && extra[0].calls.load() == 1);
  lines.detach(110, &count_routine, &iommu);
  lines.detach(110, &count_routine, &extra[0]);
  lines.detach(110, &count_routine, &extra[1]);
  lines.detach(111, &count_routine, &other);
  CHECK(lines.total_attached() == 0 && !lines.raise(110) && !lines.raise(111));

  // Message lines: numbered from 1000, each with a vector, until there are none left.
  Optional<IInterruptLines::MessageLine> first = lines.allocate_message_line(), second = lines.allocate_message_line();
  CHECK(first.has_value() && second.has_value() && first->number == 1000 && second->number == 1001 && first->vector != second->vector && first->vector != 0);
  CHECK(lines.attach(first->number, false, true, &count_routine, &other, "msi") && lines.raise(1000) && !lines.raise(1001));
  lines.detach(first->number, &count_routine, &other);
  lines.message_lines_left = 1;
  CHECK(lines.allocate_message_line().has_value() && !lines.allocate_message_line().has_value() && !lines.allocate_message_line().has_value());

  // Raised from several threads while a unit attaches and detaches.
  {
    FakeInterruptLines busy;
    Guarded guarded;
    std::atomic<bool> stop{false};
    std::vector<std::thread> raisers;
    for (uint32_t i = 0; i < 3; ++i) {
      raisers.emplace_back([&] {
        while (!stop.load()) (void)busy.raise(7);
      });
    }
    for (uint32_t round = 0; round < 5000; ++round) {
      guarded.alive = true;
      if (!busy.attach(7, true, true, &guarded_routine, &guarded, "g")) ++g_failed;
      busy.detach(7, &guarded_routine, &guarded);
      guarded.alive = false;
    }
    stop = true;
    for (std::thread& thread : raisers) thread.join();
    CHECK(guarded.after_removal.load() == 0 && busy.attached(7) == 0);
  }
}

struct Work {
  std::atomic<uint32_t> runs{0}, requested{0}, seen{0};
  std::atomic<bool> hold{false}, inside{false};
};
void work_routine(void* context) {
  Work* work = static_cast<Work*>(context);
  work->inside = true;
  const uint32_t requested = work->requested.load();
  while (work->hold.load()) std::this_thread::yield();
  work->seen = requested;
  work->runs.fetch_add(1);
  work->inside = false;
}

void test_deferred_work() {
  // Never started: nothing to run, and stopping or destroying it is harmless.
  {
    DeferredWork idle;
    CHECK(!idle.threaded() && !idle.pump());
    idle.signal();
    CHECK(!idle.pump());
    idle.stop();
  }
  Work work;
  {
    DeferredWork deferred;
    CHECK(deferred.start("test-work", &work_routine, &work) && deferred.threaded());
    sleep_ms(5);
    CHECK(work.runs.load() == 0);                               // (nothing runs before the first signal)
    // One signal, one run.
    work.requested = 1;
    deferred.signal();
    CHECK(eventually([&] { return work.runs.load() == 1; }) && work.seen.load() == 1);
    sleep_ms(5);
    CHECK(work.runs.load() == 1);
    // Signals that come while the routine runs are folded into one more run, which sees the latest state.
    work.hold = true;
    work.requested = 2;
    deferred.signal();
    CHECK(eventually([&] { return work.inside.load(); }));
    for (uint32_t i = 3; i <= 12; ++i) {
      work.requested = i;
      deferred.signal();
    }
    work.hold = false;
    CHECK(eventually([&] { return work.seen.load() == 12; }));
    sleep_ms(5);
    CHECK(work.runs.load() == 3 && work.seen.load() == 12);
    // A burst from several threads (interrupt handlers on several cores): no signal is lost, the last state is always seen.
    std::vector<std::thread> signallers;
    std::atomic<uint32_t> next{12};
    for (uint32_t t = 0; t < 4; ++t) {
      signallers.emplace_back([&] {
        for (uint32_t i = 0; i < 2000; ++i) {
          work.requested = next.fetch_add(1) + 1;
          deferred.signal();
        }
      });
    }
    for (std::thread& thread : signallers) thread.join();
    work.requested = 100000;
    deferred.signal();
    CHECK(eventually([&] { return work.seen.load() == 100000; }));
    CHECK(work.runs.load() >= 4 && work.runs.load() <= 3 + 8001);
    // stop() ends the thread; later signals run nothing.
    deferred.stop();
    CHECK(!deferred.threaded());
    const uint32_t runs = work.runs.load();
    deferred.signal();
    sleep_ms(5);
    CHECK(work.runs.load() == runs && !deferred.pump());        // (no routine any more)
    deferred.stop();
    // It can be started again.
    CHECK(deferred.start("test-work-2", &work_routine, &work));
    work.requested = 100001;
    deferred.signal();
    CHECK(eventually([&] { return work.seen.load() == 100001; }));
    // stop() waits for the run in progress.
    work.hold = true;
    work.requested = 100002;
    deferred.signal();
    CHECK(eventually([&] { return work.inside.load(); }));
    std::atomic<bool> stopped{false};
    std::thread stopper([&] {
      deferred.stop();
      stopped = true;
    });
    sleep_ms(20);
    CHECK(!stopped.load());
    work.hold = false;
    stopper.join();
    CHECK(stopped.load() && work.seen.load() == 100002 && !work.inside.load());
    // Destroyed while its thread waits: the destructor stops it.
    CHECK(deferred.start("test-work-3", &work_routine, &work));
  }
  const uint32_t runs = work.runs.load();
  sleep_ms(5);
  CHECK(work.runs.load() == runs);
}

// --- Firmware.

void test_firmware() {
  DmaArena arena;
  {
    static const uint8_t kA[] = {1, 2, 3, 4, 5}, kB[] = {9, 8};
    static const MemoryFirmwareSource::Image kImages[] = {
        {"vendor/a.bin", ConstByteView(kA, sizeof kA)}, {"vendor/b.bin", ConstByteView(kB, sizeof kB)}, {"vendor/empty.bin", ConstByteView()}};
    MemoryFirmwareSource memory{ArrayView<const MemoryFirmwareSource::Image>(kImages, 3)};
    IFirmwareSource& source = memory;
    ByteBuffer out(arena);
    CHECK(source.read("vendor/a.bin", out) && out.view().equals(ConstByteView(kA, sizeof kA)));
    CHECK(source.read("vendor/b.bin", out) && out.size() == 2 && out.view()[0] == 9);        // (replaced, not appended)
    // Missing, a prefix of a name, an empty image: false.
    CHECK(!source.read("vendor/c.bin", out) && !source.read("vendor/a", out) && !source.read("", out) && !source.read("vendor/empty.bin", out));
    // The first name of a list that is there, and which one it was.
    static constexpr StringView kNames[] = {"vendor/new.bin", "vendor/empty.bin", "vendor/b.bin", "vendor/a.bin"};
    uint32_t used = 99;
    CHECK(source.read_first(kNames, out, &used) && used == 2 && out.size() == 2);
    CHECK(source.read_first(ArrayView<const StringView>(kNames).subview(3), out) && out.size() == 5);
    used = 99;
    CHECK(!source.read_first(ArrayView<const StringView>(kNames).first(2), out, &used) && used == 99 && !source.read_first(ArrayView<const StringView>(), out));
    // No memory for the copy.
    arena.fail_after(0);
    ByteBuffer small(arena);
    CHECK(!source.read("vendor/a.bin", small));
    arena.clear_failures();
    MemoryFirmwareSource none{ArrayView<const MemoryFirmwareSource::Image>()};
    CHECK(!none.read("vendor/a.bin", out));
  }
  // Slices of an image as its headers describe them: inside or refused, for any pair of values.
  {
    static const uint8_t kImage[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    const ConstByteView image(kImage, sizeof kImage);
    ConstByteView part;
    CHECK(firmware_slice(image, 4, 8, &part) && part.size() == 8 && part[0] == 4 && part[7] == 11);
    CHECK(firmware_slice(image, 0, 16, &part) && part.size() == 16 && firmware_slice(image, 16, 0, &part) && part.empty() && firmware_slice(image, 15, 1, &part) && part[0] == 15);
    CHECK(!firmware_slice(image, 0, 17, &part) && !firmware_slice(image, 16, 1, &part) && !firmware_slice(image, 17, 0, &part) && !firmware_slice(image, 9, 8, &part));
    CHECK(!firmware_slice(image, ~uint64_t{0}, 2, &part) && !firmware_slice(image, 2, ~uint64_t{0}, &part) && !firmware_slice(image, ~uint64_t{0} - 3, 8, &part) &&
          !firmware_slice(image, 1ull << 63, 1ull << 63, &part) && !firmware_slice(ConstByteView(), 0, 1, &part));
    CHECK(firmware_slice(ConstByteView(), 0, 0, &part));
  }
  // The system's firmware folder: the user's file first, else the one on the boot volume; names that leave the folder are refused.
  {
    filesystem::RamFileSystem files(arena);
    using filesystem::Status;
    const auto put = [&](const char* path, const std::vector<uint8_t>& bytes) {
      UniquePointer<filesystem::IFile> file;
      uint64_t done = 0;
      bool ok = files.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == Status::Ok && file;
      if (ok && !bytes.empty()) ok = file->write(0, ConstByteView(bytes.data(), bytes.size()), &done) == Status::Ok && done == bytes.size();
      CHECK(ok);
    };
    for (const char* folder : {"/firmware", "/firmware/vendor", "/EFI", "/EFI/firmware", "/EFI/firmware/vendor", "/secret"}) CHECK(files.create_directory(folder) == Status::Ok);
    put("/firmware/vendor/a.bin", {1, 2, 3});
    put("/EFI/firmware/vendor/a.bin", {7, 7, 7, 7});
    put("/EFI/firmware/vendor/b.bin", {4, 5});
    put("/firmware/vendor/empty.bin", {});
    put("/secret/key.bin", {6});
    SystemFirmwareSource system(files, arena);
    IFirmwareSource& source = system;
    ByteBuffer out(arena);
    CHECK(source.read("vendor/a.bin", out) && out.size() == 3 && out.view()[0] == 1);
    CHECK(source.read("vendor/b.bin", out) && out.size() == 2 && out.view()[1] == 5);
    CHECK(!source.read("vendor/c.bin", out) && !source.read("vendor/empty.bin", out) && !source.read("vendor", out));
    CHECK(!source.read("../secret/key.bin", out) && !source.read("vendor/../../secret/key.bin", out) && !source.read("/secret/key.bin", out) && !source.read("", out) &&
          !source.read("vendor//a.bin", out) && !source.read("vendor/./a.bin", out) && !source.read("vendor\\a.bin", out) && !source.read("vendor/a.bin ", out));
    const std::string too_long = "vendor/" + std::string(200, 'x');
    CHECK(!source.read(StringView(too_long.data(), too_long.size()), out));
    // A name that is a view into a longer string (not terminated where it ends).
    const char* longer = "vendor/b.bin.sig";
    CHECK(source.read(StringView(longer, 12), out) && out.size() == 2);
    static constexpr StringView kNames[] = {"vendor/z.bin", "vendor/b.bin", "vendor/a.bin"};
    uint32_t used = 9;
    CHECK(source.read_first(kNames, out, &used) && used == 1 && out.size() == 2);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_registry_rules();
  test_match_pci();
  test_match_platform();
  test_host_platform();
  test_host_pci_and_limits();
  test_registry_threads();
  test_fences();
  test_shared_line();
  test_fake_lines();
  test_deferred_work();
  test_firmware();
  if (g_failed) {
    printf("DriverRegistryTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("DriverRegistryTest: all passed\n");
  return 0;
}
