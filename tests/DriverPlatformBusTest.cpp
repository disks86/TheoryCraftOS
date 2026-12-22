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

// Host test of the platform bus built from a device tree (src/Hardware/Driver/FdtPlatformBus.cpp), of finding the tree in the UEFI configuration table,
// and of the test doubles other driver tests use (tests/FakePlatformBus.hpp, tests/FakeResourceControl.hpp). Links tests/HostThreads.cpp: the built bus
// is read from several threads at once.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FdtRk3588Npu.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Kernel/Thread.hpp"

using namespace hardware::driver;
using drivertest::FdtBuilder;
using drivertest::Rk3588NpuTree;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  uint64_t live = 0;
  int64_t fail_after = -1;   // the allocation with this number (from 0) and all later ones fail; -1: none
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (!p) return;
    --live;
    free(p);
  }
};

ConstByteView view_of(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }

// Everything the RK3588 tree says about NPU core `core`.
void check_core(const IPlatformBus& bus, uint32_t core, bool enabled) {
  const PlatformDevice* d = bus.find_compatible("rockchip,rk3588-rknn-core", core);
  CHECK(d != nullptr);
  if (!d) return;
  const uint64_t base = Rk3588NpuTree::kCoreBase[core];
  char name[32];
  snprintf(name, sizeof name, "npu@%llx", static_cast<unsigned long long>(base));
  CHECK(str(d->name.view()) == name && d->compatible_count == 1 && d->is_compatible("rockchip,rk3588-rknn-core") && !d->is_compatible("rockchip"));
  CHECK(d->compatible_index == core && d->enabled == enabled && d->hid.empty() && d->uid == 0 && d->phandle == 0 && d->node != 0);
  CHECK(d->range_count == 3);
  const PlatformRange* pc = d->range("pc");
  const PlatformRange* cna = d->range("cna");
  const PlatformRange* mac = d->range("core");
  CHECK(pc && pc->base == base && pc->bytes == 0x1000 && cna && cna->base == base + 0x1000 && cna->bytes == 0x1000 && mac && mac->base == base + 0x3000 && mac->bytes == 0x1000);
  CHECK(pc == &d->ranges[0] && d->range("dpu") == nullptr);
  CHECK(d->interrupt_count == 1 && d->interrupts[0].number == Rk3588NpuTree::kSpi[core] + 32 && d->interrupts[0].level && d->interrupts[0].active_high &&
        d->interrupts[0].name.empty() && d->interrupt("irq") == nullptr);
  CHECK(d->reference_count == 10);
  CHECK(d->reference_count_of(PlatformReferenceKind::Clock) == 4 && d->reference_count_of(PlatformReferenceKind::Reset) == 2 &&
        d->reference_count_of(PlatformReferenceKind::PowerDomain) == 1 && d->reference_count_of(PlatformReferenceKind::Iommu) == 1 &&
        d->reference_count_of(PlatformReferenceKind::Supply) == 2 && d->reference_count_of(PlatformReferenceKind::Phy) == 0);
  const PlatformReference* aclk = d->reference(PlatformReferenceKind::Clock, "aclk");
  const PlatformReference* hclk = d->reference(PlatformReferenceKind::Clock, "hclk");
  const PlatformReference* npu = d->reference(PlatformReferenceKind::Clock, "npu");
  const PlatformReference* pclk = d->reference(PlatformReferenceKind::Clock, "pclk");
  CHECK(aclk && aclk->provider == Rk3588NpuTree::kCru && aclk->cell_count == 1 && aclk->cells[0] == Rk3588NpuTree::kClkAclk0 + 2 * core);
  CHECK(hclk && hclk->provider == Rk3588NpuTree::kCru && hclk->cells[0] == Rk3588NpuTree::kClkHclk0 + 2 * core);
  CHECK(npu && npu->provider == Rk3588NpuTree::kScmiClocks && npu->cells[0] == Rk3588NpuTree::kScmiClkNpu);
  CHECK(pclk && pclk->cells[0] == Rk3588NpuTree::kClkPclkRoot);
  CHECK(d->reference(PlatformReferenceKind::Clock, "") == aclk && d->reference(PlatformReferenceKind::Clock, "srst_a") == nullptr);
  const PlatformReference* srst_a = d->reference(PlatformReferenceKind::Reset, "srst_a");
  const PlatformReference* srst_h = d->reference(PlatformReferenceKind::Reset, "srst_h");
  CHECK(srst_a && srst_a->cells[0] == Rk3588NpuTree::kRstA0 + 2 * core && srst_h && srst_h->cells[0] == Rk3588NpuTree::kRstH0 + 2 * core);
  const PlatformReference* domain = d->reference(PlatformReferenceKind::PowerDomain, "");
  CHECK(domain && domain->provider == Rk3588NpuTree::kPower && domain->cell_count == 1 && domain->cells[0] == Rk3588NpuTree::kPdNpuTop + core && domain->name.empty());
  const PlatformReference* mmu = d->reference(PlatformReferenceKind::Iommu, "");
  CHECK(mmu && mmu->provider == Rk3588NpuTree::kMmu0 + core && mmu->cell_count == 0);
  const PlatformReference* supply = d->reference(PlatformReferenceKind::Supply, "npu");
  const PlatformReference* sram = d->reference(PlatformReferenceKind::Supply, "sram");
  CHECK(supply && supply->provider == Rk3588NpuTree::kVddNpu && supply->cell_count == 0 && sram && sram->provider == Rk3588NpuTree::kVddNpu);
  // The providers are devices of the bus too.
  const PlatformDevice* iommu = bus.by_phandle(mmu ? mmu->provider : 0);
  CHECK(iommu && iommu->is_compatible("rockchip,rk3568-iommu") && iommu->compatible_count == 2 && iommu->compatible_index == core &&
        iommu->range_count == (core == 0 ? 2u : 1u) && iommu->interrupts[0].number == d->interrupts[0].number && iommu->enabled == enabled);
  if (iommu && core == 0) CHECK(iommu->ranges[0].base == 0xFDAB9000 && iommu->ranges[1].base == 0xFDABA000 && iommu->ranges[1].bytes == 0x100 && iommu->ranges[0].name.empty());
  // A property the record does not carry.
  ConstByteView raw;
  CHECK(bus.property(*d, "reg-names", &raw) && raw.size() == 12 && !bus.property(*d, "no-such", &raw));
}

void test_rk3588() {
  TestAllocator allocator;
  const std::vector<uint8_t> blob = Rk3588NpuTree::build(0b101);
  {
    FdtPlatformBus bus(allocator);
    CHECK(bus.device_count() == 0 && bus.device(0) == nullptr);
    CHECK(bus.build(view_of(blob)));
    CHECK(bus.truncated() == 0);
    // Every node with a compatible: the root, the regulator, scmi, soc, the CRU, the PMU, its power controller, the GIC, three cores, three IOMMUs.
    CHECK(bus.device_count() == 14 && bus.device(14) == nullptr && bus.device(13) != nullptr);
    CHECK(bus.device(0) && bus.device(0)->name.empty() && bus.device(0)->is_compatible("rockchip,rk3588") && bus.device(0)->compatible_count == 2);
    check_core(bus, 0, true);
    check_core(bus, 1, false);
    check_core(bus, 2, true);
    CHECK(bus.find_compatible("rockchip,rk3588-rknn-core", 3) == nullptr && bus.find_compatible("nothing") == nullptr && bus.find_hid("RKCP0001") == nullptr);
    const PlatformDevice* cru = bus.by_phandle(Rk3588NpuTree::kCru);
    CHECK(cru && cru->is_compatible("rockchip,rk3588-cru") && cru->phandle == Rk3588NpuTree::kCru && cru->range_count == 1 && cru->ranges[0].base == 0xFD7C0000 &&
          cru->ranges[0].bytes == 0x5C000);
    CHECK(bus.by_phandle(0) == nullptr && bus.by_phandle(99) == nullptr);
    const PlatformDevice* pmu = bus.find_compatible("syscon");
    CHECK(pmu && pmu->compatible_count == 3 && pmu->ranges[0].base == 0xFD8D8000);
    const PlatformDevice* gic = bus.find_compatible("arm,gic-v3");
    CHECK(gic && gic->range_count == 2 && gic->ranges[1].base == 0xFE680000 && gic->ranges[1].bytes == 0x100000 && gic->interrupt_count == 0);
    PlatformDevice foreign;   // not of this bus
    ConstByteView raw;
    CHECK(!bus.property(foreign, "reg", &raw));
    // Building again replaces what was there.
    const std::vector<uint8_t> all_on = Rk3588NpuTree::build();
    CHECK(bus.build(view_of(all_on)) && bus.device_count() == 14);
    check_core(bus, 1, true);
    // A blob that is not a tree leaves the bus empty.
    std::vector<uint8_t> broken = blob;
    broken[0] ^= 1;
    CHECK(!bus.build(view_of(broken)) && bus.device_count() == 0 && !bus.tree().valid());
    CHECK(!bus.build(ConstByteView()) && bus.device_count() == 0);
  }
  CHECK(allocator.live == 0);

  // Memory running out at any point: build() says so, and nothing is leaked.
  for (int64_t n = 0; n < 8; ++n) {
    TestAllocator stingy;
    stingy.fail_after = n;
    {
      FdtPlatformBus bus(stingy);
      const bool built = bus.build(view_of(blob));
      CHECK(built || bus.device_count() == 0);
      if (built) CHECK(bus.device_count() == 14);
    }
    CHECK(stingy.live == 0);
  }
}

// More of everything than a record holds, names longer than their fields, providers that are missing: cut to the capacity and counted, never an error.
void test_overflow() {
  FdtBuilder t;
  t.begin_node("").prop_u32("#address-cells", 1).prop_u32("#size-cells", 1).prop_phandle("interrupt-parent", 1);
  t.begin_node("plic").prop_string("compatible", "riscv,plic0").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 1).prop_u32("phandle", 1).end_node();
  t.begin_node("clk").prop_string("compatible", "fixed-clock").prop_u32("#clock-cells", 0).prop_u32("phandle", 2).end_node();
  t.begin_node("wideclk").prop_string("compatible", "x,wide-clock").prop_u32("#clock-cells", 6).prop_u32("phandle", 3).end_node();
  t.begin_node("icc").prop_string("compatible", "x,interconnect").prop_u32("#interconnect-cells", 2).prop_u32("phandle", 4).end_node();
  t.begin_node("phy").prop_string("compatible", "x,phy").prop_u32("#phy-cells", 1).prop_u32("phandle", 5).end_node();

  const std::string long_name(100, 'n');
  t.begin_node(long_name);                                                                                       // 1: name cut
  t.prop_strings("compatible", {"x,many", "b", "c", "d", "e", "f"});                                             // 1: more than four
  std::vector<uint32_t> reg, interrupts, clocks;
  std::vector<std::string> reg_names;
  for (uint32_t i = 0; i < 10; ++i) reg.push_back(0x1000 * i), reg.push_back(0x100), reg_names.push_back("window" + std::to_string(i));
  for (uint32_t i = 0; i < 10; ++i) interrupts.push_back(100 + i);
  for (uint32_t i = 0; i < 30; ++i) clocks.push_back(2);
  t.prop_cells("reg", reg).prop_strings("reg-names", reg_names);                                                // 1: more than eight
  t.prop_cells("interrupts", interrupts).prop_strings("interrupt-names", {"first", std::string(40, 'i')});       // 1 name cut + 1: more than eight
  t.prop_cells("clocks", clocks);                                                                                // 1: more than 24 references
  t.prop_phandle("late-supply", 2);                                                                              // 1: no room left
  t.end_node();

  t.begin_node("refs").prop_string("compatible", "x,refs");
  t.prop_cells("clocks", {2, 3, 1, 2, 3, 4, 5, 6, 2}).prop_strings("clock-names", {"plain", "wide", "last"});     // 1: six cells kept as four
  t.prop_cells("interconnects", {4, 10, 11, 4, 20, 21, 4, 30, 31, 4, 40, 41}).prop_strings("interconnect-names", {"mem", "cfg"});
  t.prop_cells("phys", {5, 7}).prop_string("phy-names", "usb");
  t.prop_phandle("vdd-supply", 2).prop_cells("bogus-supply", {2, 2}).prop_phandle("-supply", 2);                  // (the last two are not supplies)
  t.prop_cells("resets", {99, 1});                                                                               // 1: no such provider
  t.prop_cells("power-domains", {2, 1});                                                                         // 1: the provider has no #power-domain-cells
  t.prop_cells("iommus", {3});                                                                                   // 1: no #iommu-cells
  t.end_node();

  t.begin_node("cut").prop_string("compatible", "x,cut").prop_cells("clocks", {2, 3, 1, 2});                       // 1: the six-cell entry is cut off
  t.prop_cells("interrupts-extended", {77, 1});                                                                  // 1: the controller is missing
  t.end_node();
  t.begin_node("i2c@0").prop_string("compatible", "x,i2c").prop_u32("#address-cells", 1).prop_u32("#size-cells", 0).prop_cells("reg", {0, 0x100});
  t.begin_node("sensor@42").prop_string("compatible", "x,sensor").prop_cells("reg", {0x42}).end_node();            // 1: not a CPU address
  t.end_node();
  t.begin_node("plain").prop_u32("no-compatible", 1).end_node();
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();

  TestAllocator allocator;
  FdtPlatformBus bus(allocator);
  CHECK(bus.build(view_of(blob)));
  CHECK(bus.device_count() == 10);   // the root has no compatible, nor has "plain"

  const PlatformDevice* many = bus.find_compatible("x,many");
  CHECK(many != nullptr);
  if (many) {
    CHECK(many->name.size() == 63 && many->name.full() && str(many->name.view()) == long_name.substr(0, 63));
    CHECK(many->compatible_count == 4 && many->is_compatible("d") && !many->is_compatible("e"));
    CHECK(many->range_count == 8 && many->ranges[7].base == 0x7000 && str(many->ranges[7].name.view()) == "window7");
    CHECK(many->interrupt_count == 8 && many->interrupts[7].number == 107 && str(many->interrupts[0].name.view()) == "first" && many->interrupts[1].name.size() == 23 &&
          many->interrupts[2].name.empty());
    CHECK(many->reference_count == 24 && many->reference_count_of(PlatformReferenceKind::Clock) == 24 && many->reference(PlatformReferenceKind::Supply, "late") == nullptr);
  }
  const PlatformDevice* refs = bus.find_compatible("x,refs");
  CHECK(refs != nullptr);
  if (refs) {
    const PlatformReference* plain = refs->reference(PlatformReferenceKind::Clock, "plain");
    const PlatformReference* wide = refs->reference(PlatformReferenceKind::Clock, "wide");
    const PlatformReference* last = refs->reference(PlatformReferenceKind::Clock, "last");
    CHECK(plain && plain->provider == 2 && plain->cell_count == 0);
    CHECK(wide && wide->provider == 3 && wide->cell_count == 4 && wide->cells[0] == 1 && wide->cells[3] == 4);
    CHECK(last && last->provider == 2);
    // An interconnect path is two entries (source, destination) under one name.
    CHECK(refs->reference_count_of(PlatformReferenceKind::Interconnect) == 4);
    uint32_t mem = 0, cfg = 0;
    for (const PlatformReference& r : refs->reference_view()) {
      if (r.kind != PlatformReferenceKind::Interconnect) continue;
      CHECK(r.provider == 4 && r.cell_count == 2);
      mem += r.name.equals("mem");
      cfg += r.name.equals("cfg");
    }
    CHECK(mem == 2 && cfg == 2);
    const PlatformReference* cfg_path = refs->reference(PlatformReferenceKind::Interconnect, "cfg");
    CHECK(cfg_path && cfg_path->cells[0] == 30 && cfg_path->cells[1] == 31);
    const PlatformReference* phy = refs->reference(PlatformReferenceKind::Phy, "usb");
    CHECK(phy && phy->provider == 5 && phy->cell_count == 1 && phy->cells[0] == 7);
    CHECK(refs->reference_count_of(PlatformReferenceKind::Supply) == 1 && refs->reference(PlatformReferenceKind::Supply, "vdd") != nullptr);
    CHECK(refs->reference_count_of(PlatformReferenceKind::Reset) == 0 && refs->reference_count_of(PlatformReferenceKind::PowerDomain) == 0 &&
          refs->reference_count_of(PlatformReferenceKind::Iommu) == 0);
    CHECK(refs->reference_count == 3 + 4 + 1 + 1);
  }
  const PlatformDevice* cut = bus.find_compatible("x,cut");
  CHECK(cut && cut->reference_count == 1 && cut->interrupt_count == 0);
  const PlatformDevice* sensor = bus.find_compatible("x,sensor");
  CHECK(sensor && sensor->range_count == 0 && str(sensor->name.view()) == "sensor@42");
  const PlatformDevice* i2c = bus.find_compatible("x,i2c");
  CHECK(i2c && i2c->range_count == 1 && i2c->ranges[0].bytes == 0x100);
  CHECK(bus.truncated() == 14);
}

// Many nodes with the same first compatible, some disabled, others between them: compatible_index counts them all in tree order.
void test_compatible_index() {
  FdtBuilder t;
  t.begin_node("");
  for (uint32_t i = 0; i < 40; ++i) {
    t.begin_node("a@" + std::to_string(i)).prop_strings("compatible", {"x,a", "x,generic"}).prop_string("status", i % 3 == 0 ? "disabled" : "okay").end_node();
    t.begin_node("b@" + std::to_string(i)).prop_strings("compatible", {"x,b", "x,a"}).end_node();   // compatible with x,a, but another kind first
  }
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();
  TestAllocator allocator;
  FdtPlatformBus bus(allocator);
  CHECK(bus.build(view_of(blob)) && bus.device_count() == 80 && bus.truncated() == 0);
  for (uint32_t i = 0; i < 80; ++i) {
    const PlatformDevice* d = bus.device(i);
    CHECK(d && d->compatible_index == i / 2 && d->enabled == (i % 2 == 1 || (i / 2) % 3 != 0));
  }
  // find_compatible counts every device that lists the string, first or not, disabled or not.
  const PlatformDevice* fifth = bus.find_compatible("x,a", 5);
  CHECK(fifth && str(fifth->name.view()) == "b@2");
  CHECK(bus.find_compatible("x,generic", 39) && !bus.find_compatible("x,generic", 40));
}

struct ReaderJob {
  const FdtPlatformBus* bus;
  uint32_t rounds;
};
void reader_thread(void* argument) {
  const ReaderJob* job = static_cast<const ReaderJob*>(argument);
  for (uint32_t round = 0; round < job->rounds; ++round) {
    for (uint32_t core = 0; core < 3; ++core) check_core(*job->bus, core, true);
    uint64_t ranges = 0;
    for (uint32_t i = 0; i < job->bus->device_count(); ++i) ranges += job->bus->device(i)->range_count;
    CHECK(ranges == 9 + 4 + 1 + 1 + 2);
  }
}

// The built bus is read-only: several threads read it at once (run under the sanitizers; with -fsanitize=thread it must stay silent too).
void test_threads() {
  TestAllocator allocator;
  const std::vector<uint8_t> blob = Rk3588NpuTree::build();
  FdtPlatformBus bus(allocator);
  CHECK(bus.build(view_of(blob)));
  ReaderJob job{&bus, 200};
  kernel::Thread* threads[6];
  for (kernel::Thread*& thread : threads) thread = kernel::spawn(reader_thread, &job, "reader");
  for (kernel::Thread* thread : threads) CHECK(thread && kernel::join(thread, 0));
}

void test_uefi_table() {
  const std::vector<uint8_t> blob = Rk3588NpuTree::build();
  std::vector<uint8_t> not_a_tree(64, 0x11);
  efi::ConfigurationTable entries[3] = {};
  entries[0].vendor_guid = efi::kAcpi20TableGuid;
  entries[0].vendor_table = not_a_tree.data();
  entries[1].vendor_guid = {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe1}};   // one byte off
  entries[1].vendor_table = not_a_tree.data();
  entries[2].vendor_guid = {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};
  entries[2].vendor_table = const_cast<uint8_t*>(blob.data());
  efi::SystemTable st = {};
  st.configuration_table = entries;
  st.number_of_table_entries = 3;
  const ConstByteView found = uefi_device_tree(&st);
  CHECK(found.data() == blob.data() && found.size() == blob.size());
  TestAllocator allocator;
  FdtPlatformBus bus(allocator);
  CHECK(bus.build(found) && bus.device_count() == 14);

  st.number_of_table_entries = 2;                       // an ACPI machine: no device tree entry
  CHECK(uefi_device_tree(&st).empty());
  st.number_of_table_entries = 3;
  entries[2].vendor_table = not_a_tree.data();          // the entry points at something else
  CHECK(uefi_device_tree(&st).empty());
  entries[2].vendor_table = nullptr;
  CHECK(uefi_device_tree(&st).empty());
  st.configuration_table = nullptr;
  CHECK(uefi_device_tree(&st).empty() && uefi_device_tree(nullptr).empty());
}

// The doubles other tests build on.
void test_fakes() {
  using drivertest::FakePlatformBus;
  FakePlatformBus bus;
  PlatformDevice core = FakePlatformBus::make("npu@fdab0000", "rockchip,rk3588-rknn-core");
  FakePlatformBus::add_range(core, "pc", 0xFDAB0000, 0x1000);
  FakePlatformBus::add_interrupt(core, "", 142);
  FakePlatformBus::add_reference(core, PlatformReferenceKind::Clock, "aclk", 2, {100});
  FakePlatformBus::add_reference(core, PlatformReferenceKind::Clock, "npu", 3, {6});
  FakePlatformBus::add_reference(core, PlatformReferenceKind::Reset, "srst_a", 2, {200});
  FakePlatformBus::add_reference(core, PlatformReferenceKind::PowerDomain, "", 4, {9});
  FakePlatformBus::add_reference(core, PlatformReferenceKind::Supply, "npu", 8);
  FakePlatformBus::add_reference(core, PlatformReferenceKind::Interconnect, "mem", 9);
  const uint32_t first = bus.add(core);
  core.name.assign("npu@fdac0000");
  const uint32_t second = bus.add(core);
  PlatformDevice acpi_device;
  acpi_device.name.assign("\\_SB.NPU0");
  acpi_device.hid.assign("RKCP0001");
  acpi_device.phandle = 44;
  bus.add(acpi_device);
  bus.set_property(first, "rockchip,pmu", {0, 0, 0, 7});
  CHECK(bus.device_count() == 3 && bus.device(3) == nullptr && bus.device(second)->compatible_index == 1 && bus.device(first)->compatible_index == 0);
  CHECK(bus.find_compatible("rockchip,rk3588-rknn-core", 1) == bus.device(second) && bus.find_hid("RKCP0001") == bus.device(2) && bus.find_hid("RKCP0001", 1) == nullptr);
  CHECK(bus.by_phandle(44) == bus.device(2) && bus.by_phandle(0) == nullptr);
  ConstByteView raw;
  CHECK(bus.property(*bus.device(first), "rockchip,pmu", &raw) && raw.size() == 4 && raw[3] == 7 && !bus.property(*bus.device(second), "rockchip,pmu", &raw));

  using Status = ResourceStatus;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources(log);
  const PlatformDevice& d = *bus.device(first);
  const PlatformDevice& other = *bus.device(second);
  CHECK(resources.all_off());
  CHECK(resources.power_on(d, "") == Status::Ok && resources.powered(d) && !resources.powered(other));
  CHECK(resources.supply_enable(d, "npu") == Status::Ok && resources.supply_set_voltage(d, "npu", 550000, 950000) == Status::Ok && resources.microvolts(d, "npu") == 550000);
  CHECK(resources.supply_set_voltage(d, "npu", 950000, 550000) == Status::Failed);
  CHECK(resources.clock_enable(d, "aclk") == Status::Ok && resources.clock_enable(d, "aclk") == Status::Ok && resources.enable_count(d, "aclk") == 2);
  CHECK(resources.clock_rate(d, "npu") == 0 && resources.clock_set_rate(d, "npu", 200000000) == Status::Ok && resources.clock_rate(d, "npu") == 200000000);
  CHECK(resources.reset_assert(d, "srst_a") == Status::Ok && resources.in_reset(d, "srst_a") && resources.reset_release(d, "srst_a") == Status::Ok && !resources.in_reset(d, "srst_a"));
  CHECK(resources.set_bandwidth(d, "mem", 1000, 2000) == Status::Ok && resources.set_operating_point(d, 200000000, 800000) == Status::Ok);
  // What the device does not have is not found; with strict off anything goes.
  CHECK(resources.clock_enable(d, "hclk") == Status::NotFound && resources.reset_assert(d, "srst_h") == Status::NotFound && resources.enable_count(d, "hclk") == 0);
  CHECK(resources.power_on(*bus.device(2), "") == Status::NotFound);
  resources.strict = false;
  CHECK(resources.clock_enable(d, "hclk") == Status::Ok && resources.clock_disable(d, "hclk") == Status::Ok);
  resources.strict = true;
  // Planned failures: once, then always, by call and by resource.
  resources.fail("clock_enable", "npu", Status::Timeout);
  CHECK(resources.clock_enable(d, "aclk") == Status::Ok && resources.clock_enable(d, "npu") == Status::Timeout && resources.enable_count(d, "npu") == 0);
  CHECK(resources.clock_enable(d, "npu") == Status::Ok);
  resources.fail("power_off", "", Status::Failed, false);
  CHECK(resources.power_off(d, "") == Status::Failed && resources.power_off(d, "") == Status::Failed && resources.powered(d));
  resources.fail("set_operating_point", "", Status::Unsupported);
  CHECK(resources.set_operating_point(d, 1, 1) == Status::Unsupported);
  resources.clear_failures();
  // Counts: the last disable turns it off; one too many is noticed.
  CHECK(resources.clock_disable(d, "aclk") == Status::Ok && resources.clock_disable(d, "aclk") == Status::Ok && resources.clock_disable(d, "aclk") == Status::Ok);
  CHECK(resources.enable_count(d, "aclk") == 0 && resources.unbalanced == 0 && resources.clock_disable(d, "aclk") == Status::Ok && resources.unbalanced == 1);
  CHECK(resources.clock_disable(d, "npu") == Status::Ok && resources.supply_disable(d, "npu") == Status::Ok && resources.power_off(d, "") == Status::Ok && resources.all_off());
  // The record: every call in order, with its arguments.
  CHECK(log.events.front() == "power_on npu@fdab0000 ");
  CHECK(log.in_order({"power_on npu@fdab0000 ", "supply_enable npu@fdab0000 npu", "supply_set_voltage npu@fdab0000 npu 550000 950000", "clock_enable npu@fdab0000 aclk",
                      "clock_set_rate npu@fdab0000 npu 200000000", "reset_assert npu@fdab0000 srst_a", "reset_release npu@fdab0000 srst_a",
                      "set_bandwidth npu@fdab0000 mem 1000 2000", "set_operating_point npu@fdab0000 200000000 800000", "clock_enable npu@fdab0000 hclk",
                      "power_off npu@fdab0000 "}));
  CHECK(!log.in_order({"reset_release npu@fdab0000 srst_a", "reset_assert npu@fdab0000 srst_a"}) && log.contains("clock_enable npu@fdab0000 npu") &&
        !log.contains("clock_enable npu@fdac0000 aclk"));
  CHECK(std::string(resource_status_name(Status::Timeout)) == "timed out");
}

}  // namespace

int main() {
  test_rk3588();
  test_overflow();
  test_compatible_index();
  test_threads();
  test_uefi_table();
  test_fakes();
  if (g_failed) {
    printf("DriverPlatformBusTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("DriverPlatformBusTest: all passed\n");
  return 0;
}
