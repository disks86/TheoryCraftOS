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

// The devicetree resources of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 1, 4, 7.1, 15.2, 16): describe_platform() on the RK3588 and
// MT8196 nodes of the document and on broken ones, and MaliCsfResources against FakeResourceControl: the exact order of attach, clocks on/off and
// detach, a failure at every step with everything undone, Unsupported as "left as the firmware set it", and no resource control at all.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPlatform.hpp"

using namespace hardware::mali_csf;
using hardware::driver::PlatformReferenceKind;
using RS = hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> strings(std::initializer_list<const char*> items) {
  std::vector<uint8_t> out;
  for (const char* s : items) {
    out.insert(out.end(), s, s + strlen(s));
    out.push_back(0);
  }
  return out;
}

// The RK3588 node of section 4: 2 MiB at 0xfb000000, SPI 92/93/94 (INTID +32), clocks core/coregroup/stacks, mali and sram supplies, one domain.
hardware::driver::PlatformDevice rk3588_node() {
  auto d = drivertest::FakePlatformBus::make("gpu@fb000000", "rockchip,rk3588-mali");
  d.compatible[1].assign("arm,mali-valhall-csf");
  d.compatible_count = 2;
  drivertest::FakePlatformBus::add_range(d, "", 0xfb000000, 0x200000);
  drivertest::FakePlatformBus::add_interrupt(d, "job", 92 + 32);
  drivertest::FakePlatformBus::add_interrupt(d, "mmu", 93 + 32);
  drivertest::FakePlatformBus::add_interrupt(d, "gpu", 94 + 32);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "core", 1, {10});
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "coregroup", 1, {11});
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "stacks", 1, {12});
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "mali", 2);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "sram", 3);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 4, {12});
  return d;
}

// The MT8196 example of section 1: 0x480000 bytes, SPI 606 (job), 605 (mmu), 604 (gpu), clocks core + stacks, no supplies, one domain, nvmem cell.
hardware::driver::PlatformDevice mt8196_node() {
  auto d = drivertest::FakePlatformBus::make("gpu@48000000", "mediatek,mt8196-mali");
  d.compatible[1].assign("arm,mali-valhall-csf");
  d.compatible_count = 2;
  drivertest::FakePlatformBus::add_range(d, "", 0x48000000, 0x480000);
  drivertest::FakePlatformBus::add_interrupt(d, "job", 606 + 32);
  drivertest::FakePlatformBus::add_interrupt(d, "mmu", 605 + 32);
  drivertest::FakePlatformBus::add_interrupt(d, "gpu", 604 + 32);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "core", 1);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "stacks", 1);
  drivertest::FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 4);
  return d;
}

struct CellReader {
  std::vector<uint8_t> value;
  bool fail = false;
  int reads = 0;
  static bool read(void* context, const hardware::driver::PlatformDevice&, StringView cell, ByteView out, uint32_t* bytes) {
    CellReader& self = *static_cast<CellReader*>(context);
    ++self.reads;
    if (self.fail || !cell.equals("shader-present") || self.value.size() > out.size()) return false;
    for (size_t i = 0; i < self.value.size(); ++i) out[i] = self.value[i];
    *bytes = static_cast<uint32_t>(self.value.size());
    return true;
  }
  ShaderPresentReader reader() { return {&CellReader::read, this}; }
};

void test_describe_rk3588() {
  drivertest::FakePlatformBus bus;
  const uint32_t index = bus.add(rk3588_node());
  bus.set_property(index, "dma-coherent", {});
  const auto& node = *bus.device(index);
  PlatformDescription d;
  CHECK(describe_platform(node, &bus, {}, &d) == PlatformError::None);
  CHECK(d.soc == Soc::Rk3588 && !d.asn_hash_required());
  CHECK(d.mmio_base == 0xfb000000 && d.mmio_bytes == 0x200000 && d.doorbells == 24);   // (2 MiB - 0x80000) / 0x10000
  CHECK(d.job.number == 124 && d.mmu.number == 125 && d.gpu.number == 126);
  CHECK(d.dma_coherent && d.core_clock_named && d.stacks_clock && d.coregroup_clock && d.mali_supply && d.sram_supply);
  CHECK(d.power_domains == 1 && !d.shader_present_cell && d.shader_present == 0);

  // Without the bus: no properties can be seen (no dma-coherent).
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && !d.dma_coherent);
}

void test_describe_mt8196() {
  drivertest::FakePlatformBus bus;
  const uint32_t index = bus.add(mt8196_node());
  const auto& node = *bus.device(index);
  PlatformDescription d;
  CellReader cell;
  // The cell is required on MT8196.
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::ShaderPresentMissing && cell.reads == 0);
  bus.set_property(index, "nvmem-cell-names", strings({"speed-bin", "shader-present"}));
  // Listed but no reader (the OS has no nvmem service), or the read fails: refused.
  CHECK(describe_platform(node, &bus, {}, &d) == PlatformError::ShaderPresentUnreadable);
  cell.fail = true;
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::ShaderPresentUnreadable);
  cell.fail = false;
  cell.value = {0x7F, 0x00, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x00};
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::None);
  CHECK(d.soc == Soc::Mt8196 && d.asn_hash_required() && d.shader_present_cell && d.shader_present == 0x7F007Full);
  CHECK(d.doorbells == 64 && d.job.number == 638 && d.gpu.number == 636 && !d.mali_supply && !d.sram_supply && !d.coregroup_clock);
  cell.value = {0x0F, 0x01};   // a short cell, little-endian
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::None && d.shader_present == 0x010F);
  cell.value = {0, 0, 0, 0};
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::BadShaderPresent);
  cell.value = {};
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::BadShaderPresent);
  cell.value = std::vector<uint8_t>(9, 1);
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::BadShaderPresent);
  // Another name than "shader-present" in the list does not count; a last string without its NUL is not taken.
  bus.set_property(index, "nvmem-cell-names", strings({"shader-presentx"}));
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::ShaderPresentMissing);
  bus.set_property(index, "nvmem-cell-names", {'s', 'h', 'a', 'd', 'e', 'r', '-', 'p', 'r', 'e', 's', 'e', 'n', 't'});
  CHECK(describe_platform(node, &bus, cell.reader(), &d) == PlatformError::ShaderPresentMissing);
}

void test_describe_failures() {
  PlatformDescription d;
  auto node = rk3588_node();
  node.compatible[0].assign("arm,mali-bifrost");
  node.compatible_count = 1;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::NotCompatible);
  node = rk3588_node();
  node.compatible[0].assign("arm,mali-valhall-csf");   // the fallback alone (as panthor and tyr match it)
  node.compatible_count = 1;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && d.soc == Soc::Generic);
  node = rk3588_node();
  node.compatible[0].assign("nxp,imx95-mali");
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && d.soc == Soc::Imx95);
  node = rk3588_node();
  node.enabled = false;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::Disabled);
  node = rk3588_node();
  node.range_count = 0;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::NoRegisters);
  node = rk3588_node();
  node.ranges[0].bytes = 0x80000;   // no doorbell page
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::WindowTooSmall);
  node.ranges[0].bytes = 0x90000;   // one
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && d.doorbells == 1);
  node.ranges[0].bytes = 0x80000 + 65 * 0x10000;   // more than 64
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::WindowTooSmall);
  node = rk3588_node();
  node.interrupts[2].name.assign("event");
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::NoInterrupts);
  // Unnamed interrupts: the binding's order.
  for (uint32_t i = 0; i < 3; ++i) node.interrupts[i].name.assign("");
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && d.job.number == 124 && d.mmu.number == 125 && d.gpu.number == 126);
  node.interrupt_count = 2;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::NoInterrupts);
  // Clocks: no core; one unnamed clock is the core clock.
  node = rk3588_node();
  node.references[0].name.assign("bus");
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::NoCoreClock);
  auto single = mt8196_node();
  single.compatible[0].assign("arm,mali-valhall-csf");
  single.compatible_count = 1;
  single.references[0].name.assign("");
  single.references[1] = single.references[2];   // drop the stacks clock
  single.reference_count = 2;
  CHECK(describe_platform(single, nullptr, {}, &d) == PlatformError::None && !d.core_clock_named && !d.stacks_clock);
  // Several power domains must be named.
  node = rk3588_node();
  drivertest::FakePlatformBus::add_reference(node, PlatformReferenceKind::PowerDomain, "", 4, {13});
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::UnnamedPowerDomain);
  node.references[node.reference_count - 2].name.assign("core0");
  node.references[node.reference_count - 1].name.assign("core1");
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None && d.power_domains == 2);
}

void test_resource_order() {
  drivertest::EventLog log;
  drivertest::FakeResourceControl control(log);
  const auto node = rk3588_node();
  PlatformDescription d;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None);
  MaliCsfResources resources(&control, node, d);
  CHECK(resources.clocks_on() == Status::InvalidArgument);   // (before attach)
  CHECK(resources.attach() == Status::Ok && resources.attached() && resources.attach() == Status::Busy);
  CHECK(resources.clocks_on() == Status::Ok && resources.clocks_running() && resources.clocks_on() == Status::Ok);
  resources.clocks_off();
  CHECK(resources.clocks_on() == Status::Ok);
  resources.detach();
  CHECK(!resources.attached() && !resources.clocks_running() && resources.assumed() == 0);
  CHECK(control.all_off() && control.unbalanced == 0);
  CHECK(log.in_order({"power_on gpu@fb000000 ", "supply_enable gpu@fb000000 mali", "supply_enable gpu@fb000000 sram",
                      "clock_enable gpu@fb000000 core", "clock_enable gpu@fb000000 stacks", "clock_enable gpu@fb000000 coregroup",
                      "clock_disable gpu@fb000000 coregroup", "clock_disable gpu@fb000000 stacks", "clock_disable gpu@fb000000 core",
                      "clock_enable gpu@fb000000 core", "clock_enable gpu@fb000000 stacks", "clock_enable gpu@fb000000 coregroup",
                      "clock_disable gpu@fb000000 coregroup", "clock_disable gpu@fb000000 stacks", "clock_disable gpu@fb000000 core",
                      "supply_disable gpu@fb000000 sram", "supply_disable gpu@fb000000 mali", "power_off gpu@fb000000 "}));
  // Two named domains: both, in order, and off in reverse.
  auto two = rk3588_node();
  two.references[two.reference_count - 1].name.assign("core0");
  drivertest::FakePlatformBus::add_reference(two, PlatformReferenceKind::PowerDomain, "core1", 4, {13});
  CHECK(describe_platform(two, nullptr, {}, &d) == PlatformError::None);
  drivertest::EventLog log2;
  drivertest::FakeResourceControl control2(log2);
  MaliCsfResources r2(&control2, two, d);
  CHECK(r2.attach() == Status::Ok);
  r2.detach();
  CHECK(log2.in_order({"power_on gpu@fb000000 core0", "power_on gpu@fb000000 core1", "power_off gpu@fb000000 core1", "power_off gpu@fb000000 core0"}));
  CHECK(control2.all_off() && control2.unbalanced == 0);
}

// A failure at every step: NoPower, the step named, and everything that was on is off again.
void test_resource_failures() {
  const auto node = rk3588_node();
  PlatformDescription d;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None);
  struct Step { const char* call; const char* resource; const char* step; bool clocks; };
  const Step steps[] = {{"power_on", "", "power domain", false},      {"supply_enable", "mali", "mali supply", false},
                        {"supply_enable", "sram", "sram supply", false}, {"clock_enable", "core", "core clock", true},
                        {"clock_enable", "stacks", "stacks clock", true}, {"clock_enable", "coregroup", "coregroup clock", true}};
  for (const RS failure : {RS::Failed, RS::Timeout, RS::NotFound}) {
    for (const Step& s : steps) {
      drivertest::EventLog log;
      drivertest::FakeResourceControl control(log);
      control.fail(s.call, s.resource, failure);
      MaliCsfResources resources(&control, node, d);
      Status st = resources.attach();
      if (s.clocks) {
        CHECK(st == Status::Ok);
        st = resources.clocks_on();
        CHECK(!resources.clocks_running() && resources.attached());
        resources.detach();
      } else {
        CHECK(!resources.attached());
      }
      CHECK(st == Status::NoPower);
      CHECK(strcmp(resources.failed_step(), s.step) == 0 && resources.resource_status() == failure);
      CHECK(control.all_off() && control.unbalanced == 0);
    }
  }
}

// Unsupported: left as the firmware set it, never switched off; and no resource control at all.
void test_resource_unsupported() {
  const auto node = rk3588_node();
  PlatformDescription d;
  CHECK(describe_platform(node, nullptr, {}, &d) == PlatformError::None);
  drivertest::EventLog log;
  drivertest::FakeResourceControl control(log);
  control.fail("clock_enable", "core", RS::Unsupported, false);
  control.fail("supply_enable", "sram", RS::Unsupported, false);
  MaliCsfResources resources(&control, node, d);
  CHECK(resources.attach() == Status::Ok && resources.clocks_on() == Status::Ok);
  CHECK(resources.assumed() == (kAssumedCoreClock | kAssumedSramSupply));
  resources.clocks_off();
  resources.detach();
  CHECK(!log.contains("clock_disable gpu@fb000000 core") && !log.contains("supply_disable gpu@fb000000 sram"));
  CHECK(log.contains("clock_disable gpu@fb000000 stacks") && control.all_off() && control.unbalanced == 0);

  MaliCsfResources none(nullptr, node, d);
  CHECK(none.attach() == Status::Ok && none.clocks_on() == Status::Ok);
  CHECK(none.assumed() == (kAssumedPowerDomains | kAssumedMaliSupply | kAssumedSramSupply | kAssumedCoreClock | kAssumedStacksClock |
                           kAssumedCoregroupClock));
  none.detach();
  CHECK(!none.attached());

  // An unnamed single clock is switched by the empty name.
  auto single = mt8196_node();
  single.references[0].name.assign("");
  single.references[1] = single.references[2];
  single.reference_count = 2;
  drivertest::FakePlatformBus bus;
  const uint32_t index = bus.add(single);
  bus.set_property(index, "nvmem-cell-names", strings({"shader-present"}));
  CellReader cell;
  cell.value = {0xFF};
  CHECK(describe_platform(*bus.device(index), &bus, cell.reader(), &d) == PlatformError::None);
  drivertest::EventLog log3;
  drivertest::FakeResourceControl control3(log3);
  MaliCsfResources r3(&control3, *bus.device(index), d);
  CHECK(r3.attach() == Status::Ok && r3.clocks_on() == Status::Ok);
  r3.detach();
  CHECK(log3.in_order({"power_on gpu@48000000 ", "clock_enable gpu@48000000 ", "clock_disable gpu@48000000 ", "power_off gpu@48000000 "}));
  CHECK(control3.all_off() && control3.unbalanced == 0);
}

}  // namespace

int main() {
  test_describe_rk3588();
  test_describe_mt8196();
  test_describe_failures();
  test_resource_order();
  test_resource_failures();
  test_resource_unsupported();
  if (g_failed) {
    printf("MaliCsfPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfPlatformTest: all passed\n");
  return 0;
}
