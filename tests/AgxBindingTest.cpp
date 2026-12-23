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

// The AGX device-tree binding (Agx.md 4.1, 4.2, 7.2 steps 1 and 3): the T8103 node of 4.2 with its mailbox, six reserved regions and
// firmware cells on a hand-built bus; every missing or malformed item; interrupts by name and by order; the firmware property fallback;
// regions found in a real devicetree blob (reserved-memory nodes without a compatible, enabled or not); the power domain through a
// resource control; and every truncation and single-bit flip of the raw properties the binding parses.
#include <stdio.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FdtBuilder.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxBinding.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxUat.hpp"
#include "DmaArena.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;
using driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> cells(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) FdtBuilder::put32(out, v);
  return out;
}
std::vector<uint8_t> strings(std::initializer_list<const char*> values) {
  std::vector<uint8_t> out;
  for (const char* v : values) {
    out.insert(out.end(), v, v + strlen(v));
    out.push_back(0);
  }
  return out;
}

constexpr uint32_t kMailboxPhandle = 5, kRegionPhandle0 = 10;
constexpr uint64_t kRegionBase[6] = {0x9fff00000ull, 0x9fff04000ull, 0x9fff10000ull, 0x9fff20000ull, 0x9fff30000ull, 0x9fff40000ull};
constexpr uint64_t kRegionBytes[6] = {0x4000, 0x8000, 0x4000, 0x4000, 0x8000, 0x4000};

// The T8103 GPU of 4.2 on a hand-built bus. Regions are bus devices here (AgxBusRegionResolver).
struct Board {
  FakePlatformBus bus;
  uint32_t gpu = 0, mailbox = 0;
  uint32_t regions[6] = {};
  std::map<std::string, std::vector<uint8_t>> gpu_properties;

  explicit Board(bool named_interrupts = true) {
    FakePlatformBus::Device box = FakePlatformBus::make("mbox@206408000", "apple,t8103-asc-mailbox");
    box.compatible[1].assign("apple,asc-mailbox-v4");
    box.compatible_count = 2;
    box.phandle = kMailboxPhandle;
    FakePlatformBus::add_range(box, "", 0x206408000ull, 0x4000);
    for (uint32_t i = 0; i < 4; ++i) FakePlatformBus::add_interrupt(box, named_interrupts ? kMailboxInterruptNames[i] : "", 575 + i);
    mailbox = bus.add(box);
    for (uint32_t r = 0; r < 6; ++r) {
      FakePlatformBus::Device region = FakePlatformBus::make(kRegionNames[r], "test,reserved");
      region.phandle = kRegionPhandle0 + r;
      FakePlatformBus::add_range(region, "", kRegionBase[r], kRegionBytes[r]);
      regions[r] = bus.add(region);
    }
    FakePlatformBus::Device node = FakePlatformBus::make("gpu@206400000", "apple,agx-t8103");
    node.compatible[1].assign("apple,agx-g13g");
    node.compatible_count = 2;
    FakePlatformBus::add_range(node, "asc", 0x206400000ull, 0x40000);
    FakePlatformBus::add_range(node, "sgx", 0x204000000ull, 0x1000000);
    FakePlatformBus::add_reference(node, PlatformReferenceKind::PowerDomain, "", 40, {});
    gpu = bus.add(node);
    gpu_properties["apple,firmware-compat"] = cells({12, 3, 0});
    gpu_properties["mboxes"] = cells({kMailboxPhandle});
    // In another order than kRegionNames: found by name.
    gpu_properties["memory-region"] = cells({kRegionPhandle0 + 5, kRegionPhandle0 + 0, kRegionPhandle0 + 1, kRegionPhandle0 + 2, kRegionPhandle0 + 3, kRegionPhandle0 + 4});
    gpu_properties["memory-region-names"] = strings({"globals", "ttbs", "pagetables", "handoff", "hw-cal-a", "hw-cal-b"});
    gpu_properties["debug,hw-cal-a-size"] = cells({0x3c20});
    apply();
  }
  void apply() {
    for (const auto& [name, value] : gpu_properties) bus.set_property(gpu, name, value);
  }
  void drop(const std::string& name) {
    gpu_properties.erase(name);
    // FakePlatformBus has no removal: rebuild the bus with the same devices.
    FakePlatformBus fresh;
    for (uint32_t i = 0; i < bus.device_count(); ++i) fresh.add(*bus.device(i));
    bus = fresh;
    apply();
  }
  Status read(AgxBinding* out, const char** failure) {
    AgxBusRegionResolver resolver(bus);
    return agx_read_binding(*bus.device(gpu), bus, resolver, out, failure);
  }
};

void test_complete() {
  Board board;
  AgxBinding binding;
  const char* failure = nullptr;
  CHECK(board.read(&binding, &failure) == Status::Ok);
  CHECK(binding.soc == Soc::T8103 && binding.dma_mask == (uint64_t{1} << 40) - 1);
  CHECK(binding.layout.gpu == GpuLayout::G13 && binding.layout.version == FirmwareVersion::V12_3);
  CHECK(binding.firmware_compat[0] == 12 && binding.firmware_compat[1] == 3 && binding.firmware_compat[2] == 0);
  CHECK(binding.asc.base == 0x206400000ull && binding.asc.bytes == 0x40000);
  CHECK(binding.sgx.base == 0x204000000ull && binding.sgx.bytes == 0x1000000);
  CHECK(binding.mailbox.base == 0x206408000ull && binding.mailbox_device == board.bus.device(board.mailbox));
  for (uint32_t i = 0; i < 4; ++i) {
    const driver::PlatformInterrupt* line = binding.interrupt(static_cast<AgxMailboxInterrupt>(i));
    CHECK(line && line->number == 575 + i);
  }
  for (uint32_t r = 0; r < 6; ++r) CHECK(binding.regions[r].base == kRegionBase[r] && binding.regions[r].bytes == kRegionBytes[r]);
  CHECK(binding.region(AgxRegion::HwCalA).used_bytes == 0x3c20 && binding.region(AgxRegion::HwCalB).used_bytes == 0);
  CHECK(binding.has_power_domain);

  // Interrupts without names: the binding's order. Named but one missing: that one is absent (the unit then polls).
  Board unnamed(false);
  CHECK(unnamed.read(&binding, &failure) == Status::Ok);
  CHECK(binding.interrupt(AgxMailboxInterrupt::RecvNotEmpty)->number == 578 && binding.interrupt(AgxMailboxInterrupt::SendEmpty)->number == 575);
  Board partial;
  partial.bus.at(partial.mailbox).interrupts[3].name.assign("other");
  CHECK(partial.read(&binding, &failure) == Status::Ok);
  CHECK(binding.interrupt(AgxMailboxInterrupt::RecvNotEmpty) == nullptr && binding.interrupt(AgxMailboxInterrupt::RecvEmpty) != nullptr);
  Board none;
  none.bus.at(none.mailbox).interrupt_count = 0;
  CHECK(none.read(&binding, &failure) == Status::Ok && binding.interrupt(AgxMailboxInterrupt::RecvNotEmpty) == nullptr);

  // apple,firmware-abi when there is no apple,firmware-compat; 13.6.1 is read as 13.5.0.
  Board abi;
  abi.drop("apple,firmware-compat");
  abi.gpu_properties["apple,firmware-abi"] = cells({13, 6, 1, 99});
  abi.apply();
  CHECK(abi.read(&binding, &failure) == Status::Ok && binding.layout.version == FirmwareVersion::V13_5);
  // T602x: 42-bit DMA mask and the G14X layout.
  Board max;
  max.bus.at(max.gpu).compatible[0].assign("apple,agx-t6020");
  max.gpu_properties["apple,firmware-compat"] = cells({13, 5, 0});
  max.apply();
  CHECK(max.read(&binding, &failure) == Status::Ok && binding.soc == Soc::T6020 && binding.layout.gpu == GpuLayout::G14X);
  CHECK(binding.dma_mask == (uint64_t{1} << 42) - 1);
}

void test_failures() {
  AgxBinding binding;
  const char* failure = nullptr;
  struct Case {
    const char* what;
    std::function<void(Board&)> change;
    Status status;
    const char* failure;
  };
  const std::vector<Case> cases = {
      {"compatible", [](Board& b) { b.bus.at(b.gpu).compatible[0].assign("apple,agx-t9999"); b.bus.at(b.gpu).compatible_count = 1; }, Status::NoDevice, "not an AGX compatible"},
      {"asc", [](Board& b) { b.bus.at(b.gpu).ranges[0].name.assign("x"); }, Status::Invalid, "no asc window"},
      {"asc size", [](Board& b) { b.bus.at(b.gpu).ranges[0].bytes = 0x1000; }, Status::Invalid, "no asc window"},
      {"sgx", [](Board& b) { b.bus.at(b.gpu).ranges[1].bytes = 0x100000; }, Status::Invalid, "no sgx window"},
      {"firmware", [](Board& b) { b.drop("apple,firmware-compat"); }, Status::Invalid, "no apple,firmware-abi"},
      {"firmware short", [](Board& b) { b.gpu_properties["apple,firmware-compat"] = cells({12, 3}); b.apply(); }, Status::Invalid, "short apple,firmware-abi"},
      {"firmware 13.4", [](Board& b) { b.gpu_properties["apple,firmware-compat"] = cells({13, 4, 0}); b.apply(); }, Status::NoDevice, "unsupported firmware"},
      {"firmware 12.4 on G13", [](Board& b) { b.gpu_properties["apple,firmware-compat"] = cells({12, 4, 0}); b.apply(); }, Status::NoDevice, "unsupported firmware"},
      {"mboxes", [](Board& b) { b.drop("mboxes"); }, Status::Invalid, "no mboxes"},
      {"mboxes zero", [](Board& b) { b.gpu_properties["mboxes"] = cells({0}); b.apply(); }, Status::Invalid, "no mboxes"},
      {"mailbox missing", [](Board& b) { b.gpu_properties["mboxes"] = cells({77}); b.apply(); }, Status::NotFound, "no mailbox node"},
      {"mailbox disabled", [](Board& b) { b.bus.at(b.mailbox).enabled = false; }, Status::NoDevice, "mailbox disabled"},
      {"mailbox window", [](Board& b) { b.bus.at(b.mailbox).ranges[0].bytes = 0x800; }, Status::Invalid, "no mailbox window"},
      {"memory-region", [](Board& b) { b.drop("memory-region"); }, Status::Invalid, "no memory-region"},
      {"memory-region odd", [](Board& b) { b.gpu_properties["memory-region"].pop_back(); b.apply(); }, Status::Invalid, "no memory-region"},
      {"names", [](Board& b) { b.drop("memory-region-names"); }, Status::Invalid, "no memory-region-names"},
      {"names short", [](Board& b) { b.gpu_properties["memory-region-names"] = strings({"globals", "ttbs"}); b.apply(); }, Status::Invalid, "memory-region-names too short"},
      {"region missing", [](Board& b) { b.gpu_properties["memory-region-names"] = strings({"globals", "ttbs", "pagetables", "handoff", "hw-cal-a", "other"}); b.apply(); }, Status::Invalid, "hw-cal-b"},
      {"region disabled", [](Board& b) { b.bus.at(b.regions[2]).enabled = false; }, Status::NoDevice, "handoff"},
      {"region unknown", [](Board& b) { b.gpu_properties["memory-region"] = cells({10 + 5, 99, 11, 12, 13, 14}); b.apply(); }, Status::NotFound, "ttbs"},
      {"ttbs small", [](Board& b) { b.bus.at(b.regions[0]).ranges[0].bytes = 0x200; }, Status::Invalid, "ttbs"},
      {"handoff small", [](Board& b) { b.bus.at(b.regions[2]).ranges[0].bytes = 0x600; }, Status::Invalid, "handoff"},
      {"pagetables small", [](Board& b) { b.bus.at(b.regions[1]).ranges[0].bytes = 0x2000; }, Status::Invalid, "pagetables"},
      {"pagetables unaligned", [](Board& b) { b.bus.at(b.regions[1]).ranges[0].base += 0x1000; }, Status::Invalid, "pagetables"},
  };
  for (const Case& c : cases) {
    Board board;
    c.change(board);
    const Status status = board.read(&binding, &failure);
    if (status != c.status || strcmp(failure, c.failure) != 0) printf("case %s: %s / %s\n", c.what, status_name(status), failure);
    CHECK(status == c.status && strcmp(failure, c.failure) == 0);
  }
}

// Every prefix and every single-bit flip of the properties the binding parses: never a crash or a read out of bounds; a result that is
// Ok still has everything inside the views it was given.
void test_truncation_and_flips() {
  const char* kProperties[] = {"apple,firmware-compat", "mboxes", "memory-region", "memory-region-names", "debug,hw-cal-a-size"};
  for (const char* name : kProperties) {
    Board original;
    const std::vector<uint8_t> value = original.gpu_properties[name];
    for (size_t length = 0; length < value.size(); ++length) {
      Board board;
      board.gpu_properties[name] = std::vector<uint8_t>(value.begin(), value.begin() + length);
      board.apply();
      AgxBinding binding;
      const char* failure = nullptr;
      const Status status = board.read(&binding, &failure);
      // Only the optional size and a names list cut inside its last name (still six names) may pass.
      if (status == Status::Ok) CHECK(strcmp(name, "debug,hw-cal-a-size") == 0 || strcmp(name, "memory-region-names") == 0);
    }
    for (size_t bit = 0; bit < value.size() * 8; ++bit) {
      Board board;
      board.gpu_properties[name][bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      board.apply();
      AgxBinding binding;
      const char* failure = nullptr;
      const Status status = board.read(&binding, &failure);
      if (status == Status::Ok && strcmp(name, "memory-region") == 0) {
        // A flipped phandle is accepted only when it names another real node (here the mailbox, phandle 5): never a region twice.
        for (uint32_t r = 0; r < 6; ++r) CHECK(binding.regions[r].base == kRegionBase[r] || binding.regions[r].base == 0x206408000ull);
      }
      if (status == Status::Ok && strcmp(name, "apple,firmware-compat") == 0) CHECK(binding.layout.version == FirmwareVersion::V12_3 || binding.layout.version == FirmwareVersion::V13_5);
    }
  }
}

// The regions in a real devicetree blob: reserved-memory nodes without a compatible are not bus devices; AgxFdtRegionResolver finds them.
void test_fdt_regions() {
  FdtBuilder t;
  t.begin_node("");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  t.begin_node("reserved-memory");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");
  const char* nodes[6] = {"uat-ttbs", "uat-pagetables", "uat-handoff", "hw-cal-a", "hw-cal-b", "globals"};
  for (uint32_t r = 0; r < 6; ++r) {
    t.begin_node(std::string(nodes[r]) + "@0");
    t.prop_u32("phandle", kRegionPhandle0 + r);
    t.prop_cells("reg", {uint32_t(kRegionBase[r] >> 32), uint32_t(kRegionBase[r]), 0, uint32_t(kRegionBytes[r])});
    t.prop_string("status", r == 4 ? "disabled" : "okay");
    t.end_node();
  }
  t.begin_node("nothing@0");
  t.prop_u32("phandle", 30);
  t.prop_string("status", "okay");
  t.end_node();
  t.end_node();
  t.begin_node("soc");
  t.prop_string("compatible", "simple-bus").prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");
  t.begin_node("mbox@206408000");
  t.prop_strings("compatible", {"apple,t8103-asc-mailbox", "apple,asc-mailbox-v4"}).prop_u32("phandle", kMailboxPhandle);
  t.prop_cells("reg", {0x2, 0x06408000, 0, 0x4000});
  t.end_node();
  t.begin_node("gpu@206400000");
  t.prop_strings("compatible", {"apple,agx-t8103", "apple,agx-g13g"});
  t.prop_cells("reg", {0x2, 0x06400000, 0, 0x40000, 0x2, 0x04000000, 0, 0x1000000}).prop_strings("reg-names", {"asc", "sgx"});
  t.prop_cells("mboxes", {kMailboxPhandle});
  t.prop_cells("memory-region", {10, 11, 12, 13, 14, 15}).prop_strings("memory-region-names", {"ttbs", "pagetables", "handoff", "hw-cal-a", "hw-cal-b", "globals"});
  t.prop_cells("apple,firmware-compat", {13, 5, 0});
  t.prop_u32("debug,globals-size", 0x1234);
  t.end_node();
  t.end_node();
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();
  DmaArena arena;
  driver::FdtPlatformBus bus(arena);
  CHECK(bus.build(ConstByteView(blob.data(), blob.size())));
  const driver::PlatformDevice* gpu = bus.find_compatible("apple,agx-t8103");
  CHECK(gpu != nullptr);
  if (!gpu) return;
  AgxFdtRegionResolver resolver(bus.tree());
  AgxMemoryRegion region;
  CHECK(resolver.resolve(12, "handoff", &region) == Status::Ok && region.base == kRegionBase[2] && region.bytes == kRegionBytes[2]);
  CHECK(resolver.resolve(14, "hw-cal-b", &region) == Status::NoDevice);   // the bootloader did not enable it
  CHECK(resolver.resolve(30, "x", &region) == Status::NotFound);          // no reg
  CHECK(resolver.resolve(99, "x", &region) == Status::NotFound);
  AgxBusRegionResolver on_bus(bus);
  CHECK(on_bus.resolve(12, "handoff", &region) == Status::NotFound);      // not a bus device: why the devicetree resolver exists
  AgxBinding binding;
  const char* failure = nullptr;
  CHECK(agx_read_binding(*gpu, bus, resolver, &binding, &failure) == Status::NoDevice && strcmp(failure, "hw-cal-b") == 0);
}

void test_fdt_complete() {
  FdtBuilder t;
  t.begin_node("");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  t.begin_node("reserved-memory");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");
  for (uint32_t r = 0; r < 6; ++r) {
    t.begin_node(std::string(kRegionNames[r]) + "@0");
    t.prop_u32("phandle", kRegionPhandle0 + r);
    t.prop_cells("reg", {uint32_t(kRegionBase[r] >> 32), uint32_t(kRegionBase[r]), 0, uint32_t(kRegionBytes[r])});
    t.end_node();
  }
  t.end_node();
  t.begin_node("mbox@206408000");
  t.prop_strings("compatible", {"apple,t8103-asc-mailbox", "apple,asc-mailbox-v4"}).prop_u32("phandle", kMailboxPhandle);
  t.prop_cells("reg", {0x2, 0x06408000, 0, 0x4000});
  t.end_node();
  t.begin_node("gpu@206400000");
  t.prop_strings("compatible", {"apple,agx-t8103", "apple,agx-g13g"});
  t.prop_cells("reg", {0x2, 0x06400000, 0, 0x40000, 0x2, 0x04000000, 0, 0x1000000}).prop_strings("reg-names", {"asc", "sgx"});
  t.prop_cells("mboxes", {kMailboxPhandle});
  t.prop_cells("memory-region", {10, 11, 12, 13, 14, 15}).prop_strings("memory-region-names", {"ttbs", "pagetables", "handoff", "hw-cal-a", "hw-cal-b", "globals"});
  t.prop_cells("apple,firmware-abi", {13, 5, 0});
  t.prop_u32("debug,globals-size", 0x1234);
  t.end_node();
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();
  DmaArena arena;
  driver::FdtPlatformBus bus(arena);
  CHECK(bus.build(ConstByteView(blob.data(), blob.size())));
  const driver::PlatformDevice* gpu = bus.find_compatible("apple,agx-g13g");
  CHECK(gpu != nullptr);
  if (!gpu) return;
  AgxFdtRegionResolver resolver(bus.tree());
  AgxBinding binding;
  const char* failure = nullptr;
  CHECK(agx_read_binding(*gpu, bus, resolver, &binding, &failure) == Status::Ok);
  CHECK(binding.layout.version == FirmwareVersion::V13_5 && binding.region(AgxRegion::Globals).used_bytes == 0x1234);
  CHECK(binding.region(AgxRegion::PageTables).base == kRegionBase[1] && binding.mailbox.base == 0x206408000ull);
  CHECK(!binding.has_power_domain && binding.interrupt(AgxMailboxInterrupt::RecvNotEmpty) == nullptr);
}

void test_power() {
  Board board;
  EventLog log;
  FakeResourceControl resources(log);
  const driver::PlatformDevice& gpu = *board.bus.device(board.gpu);
  AgxPowerDomain power;
  CHECK(power.on(&resources, gpu, true) == Status::Ok && power.switched());
  CHECK(log.contains("power_on gpu@206400000 "));
  power.off();
  CHECK(log.contains("power_off gpu@206400000 ") && !power.switched());
  // No resource control, or a platform that cannot switch it: as the bootloader left it, nothing to undo.
  CHECK(power.on(nullptr, gpu, true) == Status::Ok && !power.switched());
  resources.fail("power_on", "", driver::ResourceStatus::Unsupported);
  CHECK(power.on(&resources, gpu, true) == Status::Ok && !power.switched());
  resources.fail("power_on", "", driver::ResourceStatus::Timeout);
  CHECK(power.on(&resources, gpu, true) == Status::TimedOut && !power.switched());
  resources.fail("power_on", "", driver::ResourceStatus::Failed);
  CHECK(power.on(&resources, gpu, true) == Status::Io);
  CHECK(power.on(&resources, gpu, false) == Status::Ok && !power.switched());   // no power-domains link
  CHECK(resources.all_off());
}

}  // namespace

int main() {
  test_complete();
  test_failures();
  test_truncation_and_flips();
  test_fdt_regions();
  test_fdt_complete();
  test_power();
  if (g_failed) {
    printf("AgxBindingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxBindingTest: all passed\n");
  return 0;
}
