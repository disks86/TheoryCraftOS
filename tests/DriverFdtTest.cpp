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

// Host test of the flattened device tree reader (src/Hardware/Driver/Fdt.cpp): every accessor on trees built with tests/FdtBuilder.hpp, and damaged trees
// (cut short at every length, every single bit flipped), which must fail or stay inside the blob (the address sanitizer watches the exact-size copies).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FdtRk3588Npu.hpp"
#include "Hardware/Driver/Fdt.hpp"

using namespace hardware::driver;
using drivertest::FdtBuilder;
using drivertest::Rk3588NpuTree;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view_of(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }

// Touches everything a reader offers on every node. Returns a number that depends on all of it (so nothing is optimized away); loops are bounded by
// the node count the reader itself reports, so a walk that does not end fails the test instead of hanging it.
uint64_t exercise(const FdtReader& tree) {
  uint64_t sum = tree.total_bytes() + tree.version() + tree.boot_cpu();
  uint64_t address = 0, bytes = 0;
  for (uint32_t i = 0; i < 100000 && tree.reservation(i, &address, &bytes); ++i) sum += address ^ bytes;
  FdtNode node;
  uint32_t depth = 0, visited = 0;
  while (tree.next_node(&node, &depth)) {
    if (++visited > tree.node_count()) {
      printf("FAILED: the walk visits more nodes than the tree has\n");
      ++g_failed;
      break;
    }
    if (depth > FdtReader::kMaxDepth) {
      printf("FAILED: depth %u\n", depth);
      ++g_failed;
      break;
    }
    const StringView name = tree.name(node);
    for (const char c : name) sum += static_cast<uint8_t>(c);
    StringView property_name;
    ConstByteView value;
    for (uint32_t i = 0; tree.property_at(node, i, &property_name, &value); ++i) {
      for (const char c : property_name) sum += static_cast<uint8_t>(c);
      for (const uint8_t b : value) sum += b;
      StringView one;
      const uint32_t strings = FdtReader::string_count(value);
      for (uint32_t s = 0; s < strings; ++s)
        if (FdtReader::string_at(value, s, &one)) sum += one.size();
      uint32_t first = 0;
      if (FdtReader::cell(value, 0, &first)) sum += tree.by_phandle(first).offset;
      ConstByteView again;
      if (!tree.property(node, property_name, &again)) {
        printf("FAILED: a listed property is not found by name\n");
        ++g_failed;
      }
      uint32_t u32 = 0;
      uint64_t u64 = 0;
      sum += tree.read_u32(node, property_name, &u32) ? u32 : 1;
      sum += tree.read_u64(node, property_name, &u64) ? u64 : 2;
      sum += tree.read_string(node, property_name, &one) ? one.size() : 3;
    }
    sum += tree.phandle(node) + tree.address_cells(node) + tree.size_cells(node) + tree.enabled(node);
    sum += tree.parent(node).offset + tree.first_child(node).offset + tree.next_sibling(node).offset + tree.interrupt_parent(node).offset;
    sum += tree.is_compatible(node, "arm,gic-v3");
    const uint32_t regs = tree.reg_count(node);
    for (uint32_t i = 0; i < regs && i < 64; ++i) {
      if (tree.reg(node, i, &address, &bytes)) sum += address + bytes;
      if (tree.reg_raw(node, i, &address, &bytes)) sum += address + bytes;
    }
    if (tree.translate(node, 0x1000, &address)) sum += address;
    const uint32_t interrupts = tree.interrupt_count(node);
    FdtInterrupt irq;
    for (uint32_t i = 0; i < interrupts && i < 64; ++i)
      if (tree.interrupt(node, i, &irq)) sum += irq.number + irq.level + irq.active_high + irq.controller + irq.cell_count;
  }
  sum += tree.find_compatible("rockchip,rk3588-rknn-core").offset + tree.find_path("/soc/npu@fdab0000").offset + tree.find_path("/soc/npu").offset;
  return sum;
}

void test_header() {
  const std::vector<uint8_t> good = Rk3588NpuTree::build();
  FdtReader tree;
  CHECK(!tree.valid());
  CHECK(tree.open(view_of(good)));
  CHECK(tree.valid() && tree.version() == 17 && tree.total_bytes() == good.size() && tree.boot_cpu() == 0);
  uint32_t total = 0;
  CHECK(FdtReader::measure(view_of(good), &total) && total == good.size());
  CHECK(FdtReader::measure(view_of(good).first(40), &total) && total == good.size());
  CHECK(!FdtReader::measure(view_of(good).first(39), &total));
  CHECK(!FdtReader::measure(ConstByteView(), &total));

  // A blob longer than the tree is fine; the reader keeps to the tree's own size.
  std::vector<uint8_t> longer = good;
  longer.resize(good.size() + 100, 0xEE);
  CHECK(tree.open(view_of(longer)) && tree.total_bytes() == good.size());

  struct Patch { uint32_t offset, value; const char* what; };
  const uint32_t structure_at = 40 + 32, size32 = static_cast<uint32_t>(good.size());
  const Patch bad[] = {
      {0, 0xD00DFEEE, "magic"},
      {4, size32 + 1, "total size beyond the view"},
      {4, 39, "total size below the header"},
      {8, structure_at + 2, "structure block not aligned"},
      {8, size32 + 4, "structure block outside"},
      {8, 36, "structure block inside the header"},
      {12, size32 + 1, "strings block outside"},
      {16, 44, "reservation block not aligned"},
      {16, size32 + 8, "reservation block outside"},
      {20, 15, "version too old"},
      {24, 18, "needs a newer reader"},
      {24, 2, "last compatible version too old"},
      {32, size32, "strings size beyond the blob"},
      {36, size32, "structure size beyond the blob"},
      {36, 6, "structure size not a multiple of four"},
      {36, 8, "structure too small for a node"},
  };
  for (const Patch& p : bad) {
    std::vector<uint8_t> blob = good;
    FdtBuilder::patch32(blob, p.offset, p.value);
    FdtReader broken;
    if (broken.open(view_of(blob))) {
      printf("FAILED: accepted a header with %s\n", p.what);
      ++g_failed;
    }
    CHECK(!broken.valid() && !broken.root().valid() && broken.node_count() == 0);
  }

  // Version 16: the header has no structure size; the block ends where the strings begin.
  const std::vector<uint8_t> v16 = [] {
    FdtBuilder t;
    t.begin_node("").prop_u32("#address-cells", 1).begin_node("child").prop_string("compatible", "x,y").end_node().end_node();
    return t.finish(16);
  }();
  FdtReader old;
  CHECK(old.open(view_of(v16)) && old.version() == 16 && old.node_count() == 2);
  CHECK(str(old.name(old.first_child(old.root()))) == "child");
}

void test_rk3588() {
  const std::vector<uint8_t> blob = Rk3588NpuTree::build(0b011);
  FdtReader tree;
  CHECK(tree.open(view_of(blob)));
  const FdtNode root = tree.root();
  CHECK(root.valid() && tree.name(root).empty() && !tree.parent(root).valid() && !tree.next_sibling(root).valid());
  CHECK(tree.address_cells(root) == 2 && tree.size_cells(root) == 2);
  StringView text;
  CHECK(tree.read_string(root, "model", &text) && str(text) == "Test RK3588 board");
  CHECK(tree.is_compatible(root, "rockchip,rk3588") && tree.is_compatible(root, "test,rk3588-board") && !tree.is_compatible(root, "rockchip"));

  uint64_t address = 0, bytes = 0;
  CHECK(tree.reservation(0, &address, &bytes) && address == 0x200000 && bytes == 0x100000);
  CHECK(!tree.reservation(1, &address, &bytes));

  // The walk sees every node once, parents before children.
  FdtNode node;
  uint32_t depth = 0, count = 0, deepest = 0;
  while (tree.next_node(&node, &depth)) {
    ++count;
    deepest = depth > deepest ? depth : deepest;
    CHECK(depth == 0 || tree.parent(node).valid());
  }
  CHECK(count == tree.node_count() && count == 15 && deepest == 3);

  const FdtNode soc = tree.find_path("/soc");
  CHECK(soc.valid() && str(tree.name(soc)) == "soc" && tree.parent(soc) == root);
  CHECK(tree.find_path("/") == root);
  CHECK(!tree.find_path("/nothing").valid() && !tree.find_path("soc").valid() && !tree.find_path("/soc/npu@0").valid());
  const FdtNode npu0 = tree.find_path("/soc/npu@fdab0000");
  CHECK(npu0.valid() && tree.find_path("/soc/npu") == npu0 && tree.parent(npu0) == soc);
  CHECK(tree.find_path("/soc/power-management/power-controller").valid());

  // Children and siblings of the soc bus, in the order written.
  const char* const expected[] = {"clock-controller@fd7c0000", "power-management@fd8d8000", "interrupt-controller@fe600000", "npu@fdab0000", "iommu@fdab9000",
                                  "npu@fdac0000",              "iommu@fdaca000",            "npu@fdad0000",                  "iommu@fdada000"};
  uint32_t index = 0;
  for (FdtNode child = tree.first_child(soc); child.valid(); child = tree.next_sibling(child), ++index)
    CHECK(index < 9 && str(tree.name(child)) == expected[index < 9 ? index : 0]);
  CHECK(index == 9);
  CHECK(!tree.first_child(npu0).valid());

  // Compatible search in tree order, and status.
  FdtNode core = tree.find_compatible("rockchip,rk3588-rknn-core");
  CHECK(core == npu0 && tree.enabled(core));
  core = tree.find_compatible("rockchip,rk3588-rknn-core", core);
  CHECK(str(tree.name(core)) == "npu@fdac0000" && tree.enabled(core));
  core = tree.find_compatible("rockchip,rk3588-rknn-core", core);
  CHECK(str(tree.name(core)) == "npu@fdad0000" && !tree.enabled(core));
  CHECK(!tree.find_compatible("rockchip,rk3588-rknn-core", core).valid());
  CHECK(tree.find_compatible("rockchip,rk3568-iommu").valid() && !tree.find_compatible("rockchip,rk3568").valid());

  // reg with names: three windows, translated through the soc bus's empty ranges (identity).
  CHECK(tree.reg_count(npu0) == 3);
  const uint64_t offsets[3] = {0, 0x1000, 0x3000};
  ConstByteView names;
  CHECK(tree.property(npu0, "reg-names", &names) && FdtReader::string_count(names) == 3);
  const char* const reg_names[3] = {"pc", "cna", "core"};
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(tree.reg(npu0, i, &address, &bytes) && address == 0xFDAB0000 + offsets[i] && bytes == 0x1000);
    CHECK(tree.reg_raw(npu0, i, &address, &bytes) && address == 0xFDAB0000 + offsets[i]);
    CHECK(FdtReader::string_at(names, i, &text) && str(text) == reg_names[i]);
  }
  CHECK(!tree.reg(npu0, 3, &address, &bytes) && !FdtReader::string_at(names, 3, &text));
  const FdtNode mmu0 = tree.find_path("/soc/iommu@fdab9000");
  CHECK(tree.reg_count(mmu0) == 2 && tree.reg(mmu0, 1, &address, &bytes) && address == 0xFDABA000 && bytes == 0x100);
  CHECK(tree.reg_count(root) == 0 && tree.reg_count(soc) == 0);

  // Interrupts: GIC SPI 110..112, level high, through the root's interrupt-parent.
  const FdtNode gic = tree.find_path("/soc/interrupt-controller@fe600000");
  CHECK(tree.phandle(gic) == Rk3588NpuTree::kGic && tree.by_phandle(Rk3588NpuTree::kGic) == gic);
  CHECK(tree.interrupt_parent(npu0) == gic);
  FdtInterrupt irq;
  FdtNode walk = tree.find_compatible("rockchip,rk3588-rknn-core");
  for (uint32_t i = 0; i < 3; ++i, walk = tree.find_compatible("rockchip,rk3588-rknn-core", walk)) {
    CHECK(tree.interrupt_count(walk) == 1);
    CHECK(tree.interrupt(walk, 0, &irq) && irq.number == 110 + i + 32 && irq.level && irq.active_high && irq.controller == Rk3588NpuTree::kGic && irq.cell_count == 4);
    CHECK(!tree.interrupt(walk, 1, &irq));
  }
  CHECK(tree.interrupt_count(soc) == 0 && !tree.interrupt(soc, 0, &irq));

  // The references, read as cells.
  ConstByteView clocks;
  CHECK(tree.property(npu0, "clocks", &clocks) && clocks.size() == 32);
  uint32_t value = 0;
  CHECK(FdtReader::cell(clocks, 0, &value) && value == Rk3588NpuTree::kCru);
  CHECK(FdtReader::cell(clocks, 5, &value) && value == Rk3588NpuTree::kScmiClkNpu);
  CHECK(!FdtReader::cell(clocks, 8, &value));
  uint64_t wide = 0;
  CHECK(FdtReader::cells(clocks, 0, 2, &wide) && wide == ((uint64_t{Rk3588NpuTree::kCru} << 32) | Rk3588NpuTree::kClkAclk0));
  CHECK(FdtReader::cells(clocks, 3, 0, &wide) && wide == 0);
  CHECK(!FdtReader::cells(clocks, 7, 2, &wide) && !FdtReader::cells(clocks, 0, 3, &wide) && !FdtReader::cells(clocks, ~uint64_t{0}, 1, &wide));
  CHECK(tree.read_u32(tree.by_phandle(Rk3588NpuTree::kCru), "#clock-cells", &value) && value == 1);
  CHECK(str(tree.name(tree.by_phandle(Rk3588NpuTree::kScmiClocks))) == "scmi" && str(tree.name(tree.by_phandle(Rk3588NpuTree::kPower))) == "power-controller");
  CHECK(tree.read_u32(npu0, "npu-supply", &value) && value == Rk3588NpuTree::kVddNpu);
  CHECK(!tree.by_phandle(0).valid() && !tree.by_phandle(99).valid() && !tree.by_phandle(0xFFFFFFFF).valid());
  CHECK(tree.phandle(npu0) == 0);

  // Properties in order, and the typed readers' refusals.
  StringView name;
  ConstByteView raw;
  CHECK(tree.property_at(npu0, 0, &name, &raw) && str(name) == "compatible");
  CHECK(tree.property_at(npu0, 1, &name, &raw) && str(name) == "reg" && raw.size() == 48);
  uint32_t properties = 0;
  while (tree.property_at(npu0, properties, &name, &raw)) ++properties;
  CHECK(properties == 13);
  CHECK(!tree.property(npu0, "no-such", &raw) && !tree.has_property(npu0, "") && tree.has_property(gic, "interrupt-controller"));
  CHECK(!tree.read_u32(npu0, "reg", &value) && !tree.read_u64(npu0, "reg", &wide) && !tree.read_string(npu0, "reg-names", &text) && !tree.read_string(npu0, "reg", &text));
  CHECK(tree.read_u64(npu0, "npu-supply", &wide) && wide == Rk3588NpuTree::kVddNpu);

  // An accessor handed something that is not a node of this tree says no.
  CHECK(tree.name(FdtNode{}).empty() && !tree.first_child(FdtNode{}).valid() && !tree.next_sibling(FdtNode{}).valid() && !tree.parent(FdtNode{npu0.offset + 4}).valid());
  CHECK(!tree.property(FdtNode{2}, "reg", &raw) && !tree.property(FdtNode{0xFFFFFFFC}, "reg", &raw) && tree.reg_count(FdtNode{8}) == 0);
}

// Two bus levels with real ranges, 64-bit numbers, interrupts-extended, the 1- and 2-cell forms, an inherited interrupt-parent, a nexus.
void test_buses_and_interrupts() {
  FdtBuilder t;
  t.begin_node("").prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  t.begin_node("plic@c000000").prop_string("compatible", "riscv,plic0").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 1).prop_u32("phandle", 10).end_node();
  t.begin_node("aplic@d000000").prop_string("compatible", "riscv,aplic").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 2).prop_u32("linux,phandle", 11).end_node();
  t.begin_node("gic@8000000").prop_string("compatible", "arm,gic-v3").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 3).prop_u32("phandle", 12).end_node();
  t.begin_node("nexus").prop_u32("#interrupt-cells", 1).prop_cells("interrupt-map", {0, 12, 0, 5, 4}).prop_u32("phandle", 13).end_node();
  t.begin_node("wide").prop_u32("#interrupt-cells", 5).prop_empty("interrupt-controller").prop_u32("phandle", 14).end_node();
  // bus@10000000: children 1 address cell, 1 size cell; two ranges into the 2-cell root space, the second above 4 GiB.
  t.begin_node("bus@10000000").prop_string("compatible", "simple-bus").prop_u32("#address-cells", 1).prop_u32("#size-cells", 1);
  t.prop_cells("ranges", {0x0, 0x0, 0x10000000, 0x01000000, 0x40000000, 0x8, 0x00000000, 0x10000000}).prop_phandle("interrupt-parent", 10);
  t.begin_node("sub@200000").prop_u32("#address-cells", 1).prop_u32("#size-cells", 1).prop_cells("ranges", {0x0, 0x200000, 0x10000, 0x80000000, 0x40001000, 0x1000});
  t.begin_node("dev@100").prop_cells("reg", {0x100, 0x10, 0x80000010, 0x20, 0x20000, 0x4}).prop_cells("interrupts", {7, 9}).end_node();
  t.begin_node("ext").prop_cells("interrupts-extended", {11, 33, 1, 12, 1, 9, 8, 10, 5, 11, 4, 2, 12, 0, 40, 4}).prop_cells("interrupts", {99}).end_node();
  t.begin_node("gicdev").prop_phandle("interrupt-parent", 12).prop_cells("interrupts", {0, 5, 1, 1, 11, 0xF08, 0, 6, 2, 0, 7, 3}).end_node();
  t.begin_node("badtype").prop_phandle("interrupt-parent", 12).prop_cells("interrupts", {0, 5, 5}).end_node();
  t.begin_node("badkind").prop_phandle("interrupt-parent", 12).prop_cells("interrupts", {2, 5, 4}).end_node();
  t.begin_node("short").prop_phandle("interrupt-parent", 12).prop_cells("interrupts", {0, 5, 4, 0, 6}).end_node();
  t.begin_node("vianexus").prop_phandle("interrupt-parent", 13).prop_cells("interrupts", {3}).end_node();
  t.begin_node("viawide").prop_phandle("interrupt-parent", 14).prop_cells("interrupts", {1, 2, 3, 4, 5}).end_node();
  t.begin_node("dangling").prop_phandle("interrupt-parent", 77).prop_cells("interrupts", {3}).end_node();
  t.end_node();   // sub
  t.begin_node("i2c@300000").prop_u32("#address-cells", 1).prop_u32("#size-cells", 0).prop_cells("reg", {0x300000, 0x100});
  t.begin_node("sensor@42").prop_cells("reg", {0x42}).end_node();
  t.end_node();
  t.end_node();   // bus
  t.begin_node("pci@30000000").prop_u32("#address-cells", 3).prop_u32("#size-cells", 2).prop_empty("ranges");
  t.begin_node("card@0").prop_cells("reg", {0, 0, 0, 0, 0}).end_node();
  t.end_node();
  t.begin_node("noparentirq").prop_cells("interrupts", {1}).end_node();
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();
  FdtReader tree;
  CHECK(tree.open(view_of(blob)));

  uint64_t address = 0, bytes = 0;
  const FdtNode dev = tree.find_path("/bus/sub/dev");
  CHECK(dev.valid() && tree.reg_count(dev) == 3);
  CHECK(tree.reg(dev, 0, &address, &bytes) && address == 0x10200100 && bytes == 0x10);        // sub's first range, then bus's first
  CHECK(tree.reg(dev, 1, &address, &bytes) && address == 0x800001010 && bytes == 0x20);       // sub's second range lands in bus's second (above 4 GiB)
  CHECK(!tree.reg(dev, 2, &address, &bytes));                                                 // 0x20000 is in none of sub's ranges
  CHECK(tree.reg_raw(dev, 2, &address, &bytes) && address == 0x20000 && bytes == 4);
  CHECK(tree.translate(dev, 0xFFFF, &address) && address == 0x1020FFFF && !tree.translate(dev, 0x10000, &address));
  const FdtNode sub = tree.find_path("/bus/sub");
  CHECK(tree.translate(sub, 0x40000000, &address) && address == 0x800000000 && tree.translate(sub, 0x4FFFFFFF, &address) && address == 0x80FFFFFFF);
  CHECK(!tree.translate(sub, 0x50000000, &address) && !tree.translate(sub, 0x01000000, &address));
  CHECK(!tree.translate(tree.root(), 0, &address));
  const FdtNode bus = tree.find_path("/bus");
  CHECK(tree.translate(bus, 0x1234, &address) && address == 0x1234);                          // the root's space is the CPU's
  // An I2C device: its bus has no ranges (and no size cells), so its address is not a CPU address.
  const FdtNode sensor = tree.find_path("/bus/i2c/sensor");
  CHECK(tree.reg_count(sensor) == 1 && tree.reg_raw(sensor, 0, &address, &bytes) && address == 0x42 && bytes == 0 && !tree.reg(sensor, 0, &address, &bytes));
  // Three address cells (PCI): not handled, said so.
  const FdtNode card = tree.find_path("/pci/card");
  CHECK(tree.reg_count(card) == 1 && !tree.reg_raw(card, 0, &address, &bytes) && !tree.reg(card, 0, &address, &bytes));

  FdtInterrupt irq;
  // interrupt-parent inherited from the bus two levels up: the PLIC, one cell per interrupt.
  CHECK(tree.interrupt_parent(dev) == tree.by_phandle(10) && tree.interrupt_count(dev) == 2);
  CHECK(tree.interrupt(dev, 0, &irq) && irq.number == 7 && irq.level && irq.active_high && irq.controller == 10 && irq.cell_count == 1);
  CHECK(tree.interrupt(dev, 1, &irq) && irq.number == 9 && !tree.interrupt(dev, 2, &irq));
  // interrupts-extended wins over interrupts, and mixes controllers.
  const FdtNode ext = tree.find_path("/bus/sub/ext");
  CHECK(tree.interrupt_count(ext) == 5);
  CHECK(tree.interrupt(ext, 0, &irq) && irq.number == 33 && !irq.level && irq.active_high && irq.controller == 11);          // APLIC, rising edge
  CHECK(tree.interrupt(ext, 1, &irq) && irq.number == 25 && irq.level && !irq.active_high && irq.controller == 12);          // GIC PPI 9, level low
  CHECK(tree.interrupt(ext, 2, &irq) && irq.number == 5 && irq.controller == 10);
  CHECK(tree.interrupt(ext, 3, &irq) && irq.number == 4 && !irq.level && !irq.active_high);                                  // falling edge
  CHECK(tree.interrupt(ext, 4, &irq) && irq.number == 72 && irq.level && irq.active_high);                                   // GIC SPI 40
  // GIC three-cell forms: edge rising, PPI with a CPU mask in the flags, falling, both edges.
  const FdtNode gicdev = tree.find_path("/bus/sub/gicdev");
  CHECK(tree.interrupt_count(gicdev) == 4);
  CHECK(tree.interrupt(gicdev, 0, &irq) && irq.number == 37 && !irq.level && irq.active_high && irq.cells[2] == 1);
  CHECK(tree.interrupt(gicdev, 1, &irq) && irq.number == 27 && irq.level && !irq.active_high);
  CHECK(tree.interrupt(gicdev, 2, &irq) && irq.number == 38 && !irq.level && !irq.active_high);
  CHECK(tree.interrupt(gicdev, 3, &irq) && irq.number == 39 && !irq.level && irq.active_high);
  // What cannot be decoded is refused.
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/badtype")) == 0);
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/badkind")) == 0);
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/short")) == 1);       // the second specifier is cut off
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/vianexus")) == 0);
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/viawide")) == 0);
  CHECK(tree.interrupt_count(tree.find_path("/bus/sub/dangling")) == 0 && !tree.interrupt_parent(tree.find_path("/bus/sub/dangling")).valid());
  // No interrupt-parent anywhere: the tree parent (the root), which has no #interrupt-cells.
  const FdtNode orphan = tree.find_path("/noparentirq");
  CHECK(tree.interrupt_parent(orphan) == tree.root() && tree.interrupt_count(orphan) == 0);
  CHECK(tree.phandle(tree.find_path("/aplic")) == 11);
}

void test_strings() {
  const uint8_t list[] = {'a', 'b', 0, 0, 'c', 0};
  const ConstByteView value(list, sizeof list);
  StringView one;
  CHECK(FdtReader::string_count(value) == 3);
  CHECK(FdtReader::string_at(value, 0, &one) && str(one) == "ab");
  CHECK(FdtReader::string_at(value, 1, &one) && one.empty());
  CHECK(FdtReader::string_at(value, 2, &one) && str(one) == "c" && !FdtReader::string_at(value, 3, &one));
  // Not terminated: no strings at all, rather than one that runs to the end.
  CHECK(FdtReader::string_count(value.first(5)) == 0 && !FdtReader::string_at(value.first(5), 0, &one));
  CHECK(FdtReader::string_count(ConstByteView()) == 0 && !FdtReader::string_at(ConstByteView(), 0, &one));
  uint32_t cell = 0;
  CHECK(!FdtReader::cell(value.first(3), 0, &cell) && FdtReader::cell(value, 0, &cell) && cell == 0x61620000);

  // A status that is not a terminated string, and the spellings of "on".
  FdtBuilder t;
  t.begin_node("");
  t.begin_node("a").prop_raw("status", {'o', 'k', 'a', 'y'}).end_node();
  t.begin_node("b").prop_string("status", "ok").end_node();
  t.begin_node("c").prop_string("status", "fail-sss").end_node();
  t.begin_node("d").prop_empty("status").end_node();
  t.begin_node("e").end_node();
  t.end_node();
  const std::vector<uint8_t> blob = t.finish();
  FdtReader tree;
  CHECK(tree.open(view_of(blob)));
  CHECK(!tree.enabled(tree.find_path("/a")) && tree.enabled(tree.find_path("/b")) && !tree.enabled(tree.find_path("/c")) && !tree.enabled(tree.find_path("/d")) &&
        tree.enabled(tree.find_path("/e")));
}

// Trees whose structure block is wrong in ways a consistent header does not show.
void test_structure() {
  // Nesting: kMaxDepth levels below the root are read, one more is refused.
  for (const uint32_t levels : {FdtReader::kMaxDepth, FdtReader::kMaxDepth + 1}) {
    FdtBuilder t;
    t.begin_node("");
    for (uint32_t i = 0; i < levels; ++i) t.begin_node("n");
    for (uint32_t i = 0; i < levels; ++i) t.end_node();
    t.end_node();
    const std::vector<uint8_t> blob = t.finish();
    FdtReader tree;
    const bool ok = tree.open(view_of(blob));
    CHECK(ok == (levels == FdtReader::kMaxDepth));
    if (ok) {
      FdtNode node, last;
      uint32_t depth = 0, deepest = 0;
      while (tree.next_node(&node, &depth)) {
        deepest = depth;
        last = node;
      }
      CHECK(deepest == FdtReader::kMaxDepth && tree.node_count() == levels + 1);
      uint64_t address = 0;
      CHECK(!tree.translate(last, 0, &address));   // (no ranges anywhere; the walk up the whole chain must end)
      FdtNode up = last;
      uint32_t steps = 0;
      while (up.valid() && steps < 100) up = tree.parent(up), ++steps;
      CHECK(steps == levels + 1);
    }
  }
  FdtReader tree;
  // NOPs anywhere between tokens are skipped.
  {
    FdtBuilder t;
    t.nop().begin_node("").nop().prop_u32("a", 1).nop().prop_u32("b", 2).nop().begin_node("x").nop().end_node().nop().begin_node("y").end_node().nop().end_node().nop();
    const std::vector<uint8_t> blob = t.finish();
    CHECK(tree.open(view_of(blob)) && tree.node_count() == 3);
    uint32_t value = 0;
    CHECK(tree.read_u32(tree.root(), "b", &value) && value == 2);
    const FdtNode x = tree.first_child(tree.root());
    CHECK(str(tree.name(x)) == "x" && str(tree.name(tree.next_sibling(x))) == "y" && !tree.next_sibling(tree.next_sibling(x)).valid());
    StringView name;
    ConstByteView raw;
    CHECK(tree.property_at(tree.root(), 1, &name, &raw) && str(name) == "b" && !tree.property_at(tree.root(), 2, &name, &raw));
  }
  // A property after a child node, an unbalanced end, two roots, no root, no end token, an unknown token.
  {
    FdtBuilder t;
    t.begin_node("").begin_node("x").end_node().prop_u32("late", 1).end_node();
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.begin_node("").end_node().end_node();
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.begin_node("").end_node().begin_node("second").end_node();
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.nop();
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.begin_node("");   // never closed
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.prop_u32("outside", 1).begin_node("").end_node();
    CHECK(!tree.open(view_of(t.finish())));
  }
  {
    FdtBuilder t;
    t.begin_node("").prop_u32("a", 1).end_node();
    std::vector<uint8_t> blob = t.finish();
    const uint32_t structure_at = 40 + 16;
    std::vector<uint8_t> unknown = blob;
    FdtBuilder::patch32(unknown, structure_at + 8, 7);                 // the property token becomes an unknown one
    CHECK(!tree.open(view_of(unknown)));
    std::vector<uint8_t> long_value = blob;
    FdtBuilder::patch32(long_value, structure_at + 12, 0x7FFFFFF0);    // a property longer than the block
    CHECK(!tree.open(view_of(long_value)));
    std::vector<uint8_t> wrapping = blob;
    FdtBuilder::patch32(wrapping, structure_at + 12, 0xFFFFFFFF);
    CHECK(!tree.open(view_of(wrapping)));
    std::vector<uint8_t> bad_name = blob;
    FdtBuilder::patch32(bad_name, structure_at + 16, 2);               // the name offset is at the strings block's end ("a\0" is 2 bytes)
    CHECK(!tree.open(view_of(bad_name)));
    std::vector<uint8_t> unterminated = blob;
    unterminated.back() = 'x';                                         // the only string loses its terminator
    CHECK(!tree.open(view_of(unterminated)));
    std::vector<uint8_t> no_end = blob;
    FdtBuilder::patch32(no_end, 36, static_cast<uint32_t>(blob.size()) - structure_at - 2 - 4);   // the structure block stops before its end token
    CHECK(!tree.open(view_of(no_end)));
    CHECK(tree.open(view_of(blob)));
  }
  // The reservation block must have its terminating entry inside the blob.
  {
    FdtBuilder t;
    t.begin_node("").end_node();
    std::vector<uint8_t> blob = t.finish();
    FdtBuilder::patch32(blob, 40 + 12, 1);                             // the terminator becomes an entry; what follows is the structure block, not zeros
    FdtBuilder::patch32(blob, 16, 40);
    FdtReader r;
    const bool opened = r.open(view_of(blob));
    uint64_t a = 0, b = 0;
    uint32_t entries = 0;
    while (entries < 1000 && r.reservation(entries, &a, &b)) ++entries;
    CHECK(!opened || entries < 1000);
  }
}

// Cut short at every length: with the header left alone nothing may open (the header says more than there is); with the header's size made to
// agree the reader may open what is left only if it is whole, and whatever opens must be readable end to end without leaving the copy.
void test_truncation() {
  const std::vector<uint8_t> whole = Rk3588NpuTree::build();
  uint32_t opened = 0;
  for (uint64_t length = 0; length < whole.size(); ++length) {
    {
      const std::vector<uint8_t> cut(whole.begin(), whole.begin() + static_cast<long>(length));   // exact size: an overread is the sanitizer's
      FdtReader tree;
      if (tree.open(view_of(cut))) {
        printf("FAILED: opened a tree cut to %llu of %llu bytes\n", static_cast<unsigned long long>(length), static_cast<unsigned long long>(whole.size()));
        ++g_failed;
      }
      uint32_t total = 0;
      CHECK(FdtReader::measure(view_of(cut), &total) == (length >= 40));
    }
    if (length >= 8) {
      std::vector<uint8_t> cut(whole.begin(), whole.begin() + static_cast<long>(length));
      FdtBuilder::patch32(cut, 4, static_cast<uint32_t>(length));
      FdtReader tree;
      if (tree.open(view_of(cut))) {
        ++opened;
        exercise(tree);
      }
    }
  }
  // Only cuts inside the strings block's tail can leave a consistent tree, and none does here: the header's strings size no longer fits.
  CHECK(opened == 0);
  // The same with the block sizes adjusted too, so that cuts in the strings block do open: properties whose names are gone make open() fail, others read.
  uint32_t strings_at = 0;
  for (int i = 0; i < 4; ++i) strings_at = (strings_at << 8) | whole[12 + i];
  uint32_t opened_adjusted = 0;
  for (uint64_t length = strings_at; length < whole.size(); ++length) {
    std::vector<uint8_t> cut(whole.begin(), whole.begin() + static_cast<long>(length));
    FdtBuilder::patch32(cut, 4, static_cast<uint32_t>(length));
    FdtBuilder::patch32(cut, 32, static_cast<uint32_t>(length) - strings_at);
    FdtReader tree;
    if (tree.open(view_of(cut))) {
      ++opened_adjusted;
      exercise(tree);
    }
  }
  CHECK(opened_adjusted == 0);   // (every string of this tree is used, the last one included: any cut takes a name or its terminator away)
}

// Every single bit flipped, in a tree with all the features: it must not open, or be readable end to end inside the copy.
void test_bit_flips() {
  FdtBuilder t;
  t.reserve(0x1000, 0x2000);
  t.begin_node("").prop_u32("#address-cells", 1).prop_u32("#size-cells", 1).prop_phandle("interrupt-parent", 1);
  t.begin_node("gic@100").prop_string("compatible", "arm,gic-v3").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 3).prop_u32("phandle", 1).end_node();
  t.begin_node("soc").prop_u32("#address-cells", 1).prop_u32("#size-cells", 1).prop_cells("ranges", {0, 0x40000000, 0x10000});
  t.begin_node("npu@1000").prop_strings("compatible", {"rockchip,rk3588-rknn-core", "x"}).prop_cells("reg", {0x1000, 0x100, 0x2000, 0x100});
  t.prop_strings("reg-names", {"pc", "cna"}).prop_cells("interrupts", {0, 110, 4}).prop_cells("interrupts-extended", {1, 0, 111, 4});
  t.prop_cells("clocks", {1, 2}).prop_string("status", "okay").end_node();
  t.end_node().end_node();
  const std::vector<uint8_t> whole = t.finish();
  FdtReader reference;
  CHECK(reference.open(view_of(whole)));
  const uint64_t expected = exercise(reference);
  uint32_t opened = 0, same = 0;
  for (uint64_t bit = 0; bit < whole.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = whole;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    FdtReader tree;
    if (!tree.open(view_of(flipped))) continue;
    ++opened;
    same += exercise(tree) == expected;
  }
  printf("bit flips: %llu, of which %u still open (%u read the same)\n", static_cast<unsigned long long>(whole.size() * 8), opened, same);
  CHECK(opened > 0);              // (flips in names and values leave a well formed tree)
  CHECK(opened < whole.size() * 8);

  // And the larger tree, every bit of its header and every 31st bit of the rest (the whole of it takes long under the sanitizers).
  const std::vector<uint8_t> big = Rk3588NpuTree::build();
  for (uint64_t bit = 0; bit < big.size() * 8; bit += bit < 40 * 8 ? 1 : 31) {
    std::vector<uint8_t> flipped = big;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    FdtReader tree;
    if (tree.open(view_of(flipped))) exercise(tree);
  }
}

}  // namespace

int main() {
  test_header();
  test_rk3588();
  test_buses_and_interrupts();
  test_strings();
  test_structure();
  test_truncation();
  test_bit_flips();
  if (g_failed) {
    printf("DriverFdtTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("DriverFdtTest: all passed\n");
  return 0;
}
