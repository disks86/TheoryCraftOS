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

// The unit through the registry (DriverArchitecture.md 3.14) against the board model (FakeNvMaxwellBoard): the PCI patterns of the PciIds
// companion, the BAR walk of MaxwellPascal.md section 4, a DriverHost binding the function and starting it end to end (BAR0 lent, the
// probe-stage bring-up of 7), the probe and the shader compiler, the interrupt of 14.1 through a message line (fast routine, thread half
// pumped by service(), MSI re-arm) and through polling, chips the unit refuses, device loss, suspend and resume (15), and the start
// failing at each PCI step and for every allocation with the command register, PMC and memory given back.
#include <stdio.h>
#include <string>
#include "FakeNvMaxwellBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPciIds.hpp"

namespace hardware::nv_maxwell {
void register_nv_maxwell(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;

namespace {

constexpr uint32_t kPciMirrorMsi = 0x088068;

bool same(const char* a, const char* b) { return std::string(a) == b; }
bool starts(const char* a, const char* prefix) { return std::string(a).rfind(prefix, 0) == 0; }

struct FakeMessages final : INvMaxwellMessageTarget {
  bool refuse = false;
  uint32_t vector = 0, programmed = 0, cleared = 0;
  bool program_message(uint32_t v) override {
    if (refuse) return false;
    vector = v;
    ++programmed;
    return true;
  }
  void clear_message() override { ++cleared; }
};

PciDeviceInfo info(uint16_t vendor, uint16_t device, uint8_t cls) {
  PciDeviceInfo d{};
  d.address = {3, 0, 0};
  d.vendor_id = vendor;
  d.device_id = device;
  d.class_code = cls;
  return d;
}

driver::DriverBindContext bind(FakeNvMaxwellBoard& b) {
  driver::DriverBindContext context;
  context.services = b.services();
  context.pci_device = b.pci.info();
  return context;
}

UniquePointer<driver::IDriverInstance> make(const driver::DriverServices& services, const PciDeviceInfo& device) {
  driver::DriverRegistry registry;
  register_nv_maxwell(registry);
  driver::DriverBindContext context;
  context.services = services;
  context.pci_device = device;
  return registry.by_name("nv-maxwell")->create(context);
}

void patterns() {
  driver::DriverRegistry registry;
  register_nv_maxwell(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("nv-maxwell");
  CHECK(d != nullptr && d->pci.size() == 6 && d->kind == driver::DriverKind::Gpu && d->priority == 1);
  for (const NvMaxwellPciName& row : kNvMaxwellNvidiaNames) CHECK(registry.match_pci(info(0x10de, row.device, 0x03)));
  for (const NvMaxwellPciName& row : kNvMaxwellNouveauNames) CHECK(registry.match_pci(info(0x10de, row.device, 0x03)));
  const uint16_t edges[] = {0x1340, 0x137f, 0x1380, 0x13ff, 0x1400, 0x17ff, 0x1800, 0x1bff, 0x1c00, 0x1cff, 0x1d00, 0x1d7f};
  for (uint16_t id : edges) CHECK(registry.match_pci(info(0x10de, id, 0x03)));
  CHECK(!registry.match_pci(info(0x10de, 0x133f, 0x03)));   // below GM108
  CHECK(!registry.match_pci(info(0x10de, 0x1180, 0x03)));   // GK104
  CHECK(!registry.match_pci(info(0x10de, 0x1d80, 0x03)));   // Volta
  CHECK(!registry.match_pci(info(0x10de, 0x1e04, 0x03)));   // Turing
  CHECK(!registry.match_pci(info(0x1002, 0x13c0, 0x03)));
  CHECK(!registry.match_pci(info(0x10de, 0x13c0, 0x04)));   // the HD audio function of the same board
}

void bar_walk() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  b.pci.set_command(0x0006);
  const PciAddress f = b.pci.info().address;
  NvMaxwellPciBars bars;
  CHECK(nvmaxwell_pci_find_bars(b.pci, f, &bars) == NvMaxwellPciStatus::Ok);
  CHECK(bars.bar0.index == 0 && !bars.bar0.wide && bars.bar0.base == nvmtest::kBar0Physical && bars.bar0.bytes == nvmtest::kBoardBar0Bytes);
  CHECK(bars.bar1.index == 1 && bars.bar1.wide && bars.bar1.prefetchable && bars.bar1.base == nvmtest::kBar1Physical &&
        bars.bar1.bytes == nvmtest::kBoardBar1Bytes);
  CHECK(bars.has_bar2 && bars.bar2.index == 3 && bars.bar2.wide && bars.bar2.base == nvmtest::kBar2Physical &&
        bars.bar2.bytes == nvmtest::kBoardBar2Bytes);
  CHECK(b.pci.sizing_with_decode_on == 0 && b.pci.command() == 0x0006);
  CHECK(b.pci.read32(f, 0x10) == static_cast<uint32_t>(nvmtest::kBar0Physical));
  CHECK(b.pci.read32(f, 0x14) == (static_cast<uint32_t>(nvmtest::kBar1Physical) | 0xc) && b.pci.read32(f, 0x18) == 0);
  NvMaxwellPciBar io;
  CHECK(!nvmaxwell_pci_read_bar(b.pci, f, 5, &io));   // I/O
  CHECK(!nvmaxwell_pci_read_bar(b.pci, f, 6, &io));
  CHECK(!nvmaxwell_pci_read_bar(b.pci, f, 0, nullptr));
  const NvMaxwellPciSubsystem s = nvmaxwell_pci_subsystem(b.pci, f);
  CHECK(s.vendor == 0x1043 && s.device == 0x8517);
  uint16_t previous = 0;
  b.pci.set_command(0x0400);
  CHECK(nvmaxwell_pci_enable(b.pci, f, &previous) && previous == 0x0400 && b.pci.command() == 0x0406);
  nvmaxwell_pci_restore(b.pci, f, previous);
  CHECK(b.pci.command() == 0x0400);
  b.pci.decode_stuck_off = true;
  CHECK(!nvmaxwell_pci_enable(b.pci, f, &previous) && b.pci.command() == 0x0400);
  uint64_t address = 0;
  CHECK(nvmaxwell_msi_address(3, &address) && address == 0xfee03000ull);
  CHECK(!nvmaxwell_msi_address(256, &address));
  CHECK(!nvmaxwell_msi_address(~uint64_t{0}, &address));
  // Each kind of BAR fault.
  FakeNvMaxwellBoard c(0x124, 0x13c0);
  c.pci.shrink_bar0();
  CHECK(nvmaxwell_pci_find_bars(c.pci, f, &bars) == NvMaxwellPciStatus::BadBar0);
  FakeNvMaxwellBoard e(0x124, 0x13c0);
  e.pci.remove_bar(3);
  CHECK(nvmaxwell_pci_find_bars(e.pci, f, &bars) == NvMaxwellPciStatus::BadBar2);
  FakeNvMaxwellBoard g(0x124, 0x13c0);
  g.pci.unassign_bar(1);
  CHECK(nvmaxwell_pci_find_bars(g.pci, f, &bars) != NvMaxwellPciStatus::Ok);
  FakeNvMaxwellBoard h(0x124, 0x13c0);
  h.pci.set_vendor(0x1002);
  CHECK(nvmaxwell_pci_find_bars(h.pci, f, &bars) == NvMaxwellPciStatus::NotNvidia);
  h.pci.dead = true;
  CHECK(nvmaxwell_pci_find_bars(h.pci, f, &bars) == NvMaxwellPciStatus::NoDevice);
}

void bound_through_host(uint16_t chipset, uint16_t device, const char* name) {
  FakeNvMaxwellBoard b(chipset, device);
  b.pci.set_command(0);
  driver::DriverRegistry registry;
  register_nv_maxwell(registry);
  driver::DriverHost host(registry, b.services());
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info());
  CHECK(instance != nullptr && host.count() == 1);
  if (instance == nullptr) return;
  CHECK(starts(instance->status(), "running"));
  if (!starts(instance->status(), "running")) printf("  %03x status: %s\n", chipset, instance->status());
  CHECK(same(instance->name(), name));
  if (!same(instance->name(), name)) printf("  %03x name: %s\n", chipset, instance->name());
  CHECK((b.pci.command() & 0x6) == 0x6);
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr && probe->vram_bytes() == b.vram_bytes() && probe->temperature_millicelsius() == b.millicelsius());
  if (probe) printf("  %03x vram %llu temp %d\n", chipset, static_cast<unsigned long long>(probe->vram_bytes()), probe->temperature_millicelsius());
  CHECK(probe != nullptr && probe->start());
  CHECK(instance->shader_backend() != nullptr);
  // No 3D device without PGRAPH (these boards have no GR firmware) and no display without VBIOS display tables; no video codec (N1-N3).
  CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr && instance->video_codec() == nullptr);
  // MC init: every unit on (7.1 step 1); the interrupt tree armed for PRIVRING, LTC, THERM, PFIFO and the copy engines only.
  CHECK(b.bar0.peek(0x000200) == 0xffffffffu);
  if (b.pascal()) {
    CHECK(b.bar0.writes_to(0x000160).size() >= 1 && b.bar0.writes_to(0x000160).back() == (nvmtest::kIntrAllowed | b.ce_interrupts()));
  } else {
    CHECK(b.bar0.peek(0x000640) == (nvmtest::kIntrAllowed | b.ce_interrupts()));
    CHECK(b.bar0.peek(0x000140) == 1 && b.bar0.peek(0x000144) == 1);
  }
  // The host tests have no message address for a core (KernelStubs): the line is given back and the device polls.
  CHECK(b.lines.message_lines_left == 7 && b.lines.total_attached() == 0);
  CHECK(b.bar0.writes_to(kPciMirrorMsi).empty());
  // The memory stage (7 step 4, 9.4): the flush page, BAR1 and BAR2 bound to instance blocks, in that order, once each.
  CHECK(b.bar0.writes_to(0x100c10).size() == 1 && b.bar0.peek(0x100c10) != 0);
  CHECK(b.bar0.writes_to(0x001704).size() == 1 && (b.bar0.peek(0x001704) & 0x80000000u) != 0);
  CHECK(b.bar0.writes_to(0x001714).size() == 1 && (b.bar0.peek(0x001714) & 0x80000000u) != 0);
  CHECK(b.arena.live_device_allocations() > 0);   // the flush page and the BAR page tables
  // PFIFO (7.7): the three PBDMAs enabled, USERD (2048 x 0x200, 4 KiB aligned, inside BAR1) bound once, the interrupts cleared and enabled
  // without the non-stall bit, after the BARs.
  CHECK(b.bar0.peek(0x000204) == 0x7);
  CHECK(b.bar0.writes_to(0x002254).size() == 1);
  const uint64_t userd = uint64_t{b.bar0.peek(0x002254) & 0x0fffffffu} << 12;
  CHECK((b.bar0.peek(0x002254) & 0x10000000u) != 0 && userd + nvmtest::kBoardChannels * 0x200ull <= nvmtest::kBoardBar1Bytes);
  CHECK(b.bar0.writes_to(0x002100).size() == 1 && b.bar0.writes_to(0x002100).back() == 0xffffffffu);
  CHECK(b.bar0.peek(0x002140) == 0x7fffffffu);
  for (uint32_t p = 0; p < 3; ++p) CHECK(b.bar0.peek(0x04012c + 0x2000 * p) == 0x000f4240);
  // 7.6: VPR is queried on GP102..GP108 only.
  CHECK(b.bar0.writes_to(0x100cd0).empty() == (chipset < 0x132));
  host.stop_all();
  // stop: both BARs unbound (9.4 step 3), PFIFO's interrupts off.
  CHECK(b.bar0.peek(0x001704) == 0 && b.bar0.peek(0x001714) == 0);
  CHECK(b.bar0.peek(0x002140) == 0);
  CHECK(b.pci.command() == 0);
  CHECK(b.untouched());
}

void interrupts_through_a_message_line() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  FakeMessages messages;
  NvMaxwellInstanceOptions options;
  options.messages = &messages;
  NvMaxwellInstance instance(bind(b), options);
  CHECK(instance.start() && instance.interrupt_attached());
  CHECK(messages.programmed == 1 && b.lines.attached(1000) == 1);
  // Nothing pending: not this device's interrupt (a shared line), nothing written.
  b.bar0.clear_log();
  CHECK(!b.lines.raise(1000));
  CHECK(b.bar0.writes().empty());
  // A bit nobody here allowed (PBUS) is not this device's either.
  b.bar0.poke(0x000100, 0x10000000);
  CHECK(!b.lines.raise(1000));
  b.bar0.poke(0x000100, 0);
  // A THERM alarm: the fast routine holds delivery off and signals; the thread half (pumped, no thread here) acknowledges 0x020100, re-arms
  // and writes the MSI re-arm.
  b.bar0.poke(0x020100, 0x4);
  b.pend(nvmtest::kIntrTherm);
  CHECK(b.lines.raise(1000));
  CHECK(b.bar0.peek(0x000140) == 0 && b.bar0.peek(0x000144) == 0);
  CHECK(instance.counters().services == 0);
  instance.service();
  b.bar0.poke(0x000100, 0);
  NvMaxwellDeviceCounters c = instance.counters();
  CHECK(c.services == 1 && c.therm_events == 1);
  CHECK(b.bar0.writes_to(0x020100).size() >= 1 && b.bar0.writes_to(0x020100).back() == 0x4);
  CHECK(b.bar0.peek(0x000140) == 1 && b.bar0.peek(0x000144) == 1);
  CHECK(b.bar0.writes_to(kPciMirrorMsi).size() == 1 && b.bar0.writes_to(kPciMirrorMsi).back() == 0xff);
  // Nothing signalled: service() dispatches nothing more.
  instance.service();
  CHECK(instance.counters().services == 1);
  // A PRIVRING error (5.4): the status word logged and acknowledged with command 2, which the ring master clears.
  b.bar0.define(0x12004c).self_clearing(0x3f);
  b.bar0.poke(0x120058, 0x100);
  b.pend(nvmtest::kIntrPrivring);
  CHECK(b.lines.raise(1000));
  instance.service();
  b.bar0.poke(0x000100, 0);
  c = instance.counters();
  CHECK(c.services == 2 && c.privring_errors == 1);
  CHECK(b.bar0.writes_to(0x12004c).size() >= 1 && b.bar0.writes_to(0x12004c).back() == 2);
  CHECK(b.bar0.violations().empty());
  // stop: delivery off, line detached, message cleared, all given back.
  instance.stop();
  CHECK(same(instance.status(), "stopped") && !instance.interrupt_attached());
  CHECK(b.lines.total_attached() == 0 && messages.cleared == 1);
  CHECK(b.untouched() && b.pci.command() == 0);
  // A second start programs a new line.
  CHECK(instance.start() && instance.interrupt_attached() && messages.programmed == 2 && b.lines.attached(1001) == 1);
  instance.stop();
  CHECK(b.untouched() && b.lines.total_attached() == 0 && messages.cleared == 2);
}

void interrupts_polled() {
  {
    // Pascal, the message refused: the line is given back, service() runs the dispatch itself; no MSI re-arm.
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    FakeMessages messages;
    messages.refuse = true;
    NvMaxwellInstanceOptions options;
    options.messages = &messages;
    NvMaxwellInstance instance(bind(b), options);
    CHECK(instance.start() && !instance.interrupt_attached() && b.lines.total_attached() == 0);
    if (!starts(instance.status(), "running")) printf("  polled status: %s\n", instance.status());
    b.bar0.poke(0x020100, 0x1);
    b.pend(nvmtest::kIntrTherm);
    instance.service();
    b.bar0.poke(0x000100, 0);
    CHECK(instance.counters().therm_events == 1);
    // Pascal holds delivery off with EN_CLEAR and re-arms with EN_SET (7.1).
    CHECK(b.bar0.writes_to(0x000180).size() >= 1 && b.bar0.writes_to(0x000180).back() == 0xffffffffu);
    CHECK(!b.bar0.writes_to(0x000160).empty() && b.bar0.writes_to(0x000160).back() == (nvmtest::kIntrAllowed | b.ce_interrupts()));
    // The probe's temperature read services a polled device too.
    b.pend(nvmtest::kIntrTherm);
    CHECK(instance.temperature_millicelsius() == 61000);
    b.bar0.poke(0x000100, 0);
    CHECK(instance.counters().therm_events == 2);
    instance.stop();
    CHECK(messages.cleared == 0 && b.untouched());
  }
  {
    // The platform delivers no line.
    FakeNvMaxwellBoard b(0x126, 0x1401);
    b.lines.refuse_attach = true;
    FakeMessages messages;
    NvMaxwellInstanceOptions options;
    options.messages = &messages;
    NvMaxwellInstance instance(bind(b), options);
    CHECK(instance.start() && !instance.interrupt_attached() && messages.programmed == 0);
    instance.stop();
    CHECK(b.untouched());
  }
  {
    // No message lines left, and no interrupt service at all.
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.lines.message_lines_left = 0;
    NvMaxwellInstance instance(bind(b));
    CHECK(instance.start() && !instance.interrupt_attached());
    instance.stop();
    driver::DriverBindContext context = bind(b);
    context.services.interrupts = nullptr;
    NvMaxwellInstance bare(context);
    CHECK(bare.start() && !bare.interrupt_attached());
    bare.stop();
    CHECK(b.untouched());
  }
}

void refused_chips() {
  // 1.2: the chip comes from PMC_BOOT_0. A Kepler die behind a Maxwell ID, a Volta die, a Tegra part and a dead GPU fail before any write.
  const uint32_t boot0[] = {0x0e4000a1, 0x140000a1, 0x12b000a1, 0x13b000a1, 0xffffffffu};
  for (uint32_t value : boot0) {
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.bar0.poke(0x000000, value);
    b.pci.set_command(0);
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance != nullptr);
    if (!instance) continue;
    b.bar0.clear_log();
    CHECK(!instance->start());
    CHECK(b.bar0.writes().empty());
    if (!b.bar0.writes().empty()) printf("  boot0 %08x: %u writes, status %s\n", value, static_cast<unsigned>(b.bar0.writes().size()), instance->status());
    CHECK(b.untouched(1) && b.pci.command() == 0 && instance->probe() == nullptr && instance->shader_backend() == nullptr);
  }
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  b.bar0.poke(0x000000, 0x12b000a1);
  UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
  CHECK(instance && !instance->start() && starts(instance->status(), "Tegra part"));
}

void pci_failures() {
  {
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.pci.shrink_bar0();
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start() && b.untouched(1) && b.pci.command() == 0);
  }
  {
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.pci.decode_stuck_off = true;
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start() && b.untouched(1) && b.pci.command() == 0);
  }
  {
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.refuse_bar0 = true;
    b.pci.set_command(0x0400);
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start() && same(instance->status(), "pci: BAR0 not mapped"));
    CHECK(b.untouched(1) && b.pci.command() == 0x0400);
  }
  {
    // A board that needs posting with no VBIOS image anywhere.
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.bar0.poke(0x02240c, 0);
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start() && starts(instance->status(), "not posted and no VBIOS image"));
    if (instance) printf("  unposted: %s\n", instance->status());
    CHECK(b.untouched(1) && b.pci.command() == 0);
  }
  {
    // The factory refuses what it cannot drive.
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    driver::DriverServices s = b.services();
    s.allocator = nullptr;
    CHECK(!make(s, b.pci.info()));
    s = b.services();
    s.pci = nullptr;
    CHECK(!make(s, b.pci.info()));
    s = b.services();
    s.registers = nullptr;
    s.register_spaces = nullptr;
    CHECK(!make(s, b.pci.info()));
    driver::DriverBindContext context;
    context.services = b.services();
    static const driver::PlatformDevice platform{};
    context.platform_device = &platform;
    driver::DriverRegistry registry;
    register_nv_maxwell(registry);
    CHECK(!registry.by_name("nv-maxwell")->create(context));
  }
}

void device_lost() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  FakeMessages messages;
  NvMaxwellInstanceOptions options;
  options.messages = &messages;
  NvMaxwellInstance instance(bind(b), options);
  CHECK(instance.start());
  b.bar0.set_dead(true);
  CHECK(b.lines.raise(1000));   // all-ones: taken, reported by the thread half
  instance.service();
  CHECK(instance.device_lost() && same(instance.status(), "device lost"));
  CHECK(instance.temperature_millicelsius() == -1);
  instance.service();
  b.bar0.set_dead(false);
  instance.stop();
  CHECK(b.lines.total_attached() == 0 && b.arena.live_heap_allocations() == 0 && b.arena.live_device_allocations() == 0);
}

void suspend_and_resume() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
  CHECK(instance && instance->start());
  if (!instance) return;
  CHECK(instance->suspend() && same(instance->status(), "suspended") && instance->probe() == nullptr);
  CHECK(b.untouched(1) && b.pci.command() == 0);
  // 15: the resume forces the devinit, so a board whose VBIOS image cannot be read is refused even if 0x02240c still says posted.
  CHECK(!instance->resume() && starts(instance->status(), "not posted and no VBIOS image"));
  CHECK(instance->probe() == nullptr && b.untouched(1) && b.pci.command() == 0);
  // A cold start after that (the boot path) still works.
  CHECK(instance->start() && starts(instance->status(), "running"));
  instance->stop();
  CHECK(b.untouched(1));
}

// 7.2 on a GM107 the firmware did not post (0x02240c bit 1 clear, VGA CR00 / CR1A zero): the host devinit runs the VBIOS init scripts of
// BIT 'I' (the board's script sets the posted bit with INIT_ZM_REG) before the memory controller is touched, and the device runs. A
// resume runs them again (7.2 step 3). Without an init table the board cannot be posted and the start is refused with nothing kept.
void unposted_board() {
  {
    FakeNvMaxwellBoard b(0x117, 0x1380);
    b.unpost();
    b.install_vbios(true);
    b.model_gr();   // the GR topology: with a VBIOS image PGRAPH reads it (and is then skipped: no GR files)
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && instance->start());
    if (!instance) return;
    if (!starts(instance->status(), "running")) printf("  unposted: %s\n", instance->status());
    CHECK(starts(instance->status(), "running"));
    // The script's write, once, before the first FB register (the MMU set-up's flush page 0x100c10).
    const auto w = b.bar0.writes();
    size_t posted = SIZE_MAX, fb = SIZE_MAX;
    for (size_t i = 0; i < w.size(); ++i) {
      if (w[i].offset == 0x02240c && w[i].value == 2 && posted == SIZE_MAX) posted = i;
      if (w[i].offset == 0x100c10 && fb == SIZE_MAX) fb = i;
    }
    CHECK(posted != SIZE_MAX && fb != SIZE_MAX && posted < fb);
    CHECK_EQ(b.bar0.writes_to(0x02240c).size(), 1u);
    CHECK(b.bar0.peek(0x02240c) == 2);
    // Resume: the scripts run again although the bit says posted.
    CHECK(instance->suspend());
    CHECK(instance->resume() && starts(instance->status(), "running"));
    CHECK_EQ(b.bar0.writes_to(0x02240c).size(), 2u);
    instance->stop();
    CHECK(b.untouched(1));
  }
  {
    FakeNvMaxwellBoard b(0x117, 0x1380);
    b.unpost();
    b.install_vbios(false);   // a BIT image without 'I'
    b.model_gr();
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start());
    if (instance) CHECK(starts(instance->status(), "not posted and no init table in the VBIOS: "));
    CHECK(b.bar0.writes_to(0x02240c).empty() && b.bar0.writes_to(0x100c10).empty());
    CHECK(b.untouched(1));
  }
  {
    FakeNvMaxwellBoard b(0x117, 0x1380);
    b.unpost();   // no VBIOS image at all
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start());
    if (instance) CHECK(starts(instance->status(), "not posted and no VBIOS image"));
    CHECK(b.untouched(1));
  }
}

// 14.3 at this stage: no channel exists, so a PFIFO interrupt reports. An MMU fault on BAR2 (fault unit 5) is read out, acknowledged and
// recovered with the 0x001718 rewrite; a PFIFO bit nobody knows is masked off in 0x002140.
void pfifo_interrupts() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  NvMaxwellInstance instance(bind(b));
  CHECK(instance.start());
  b.bar0.define(0x00259c).write_one_to_clear();
  b.bar0.poke(0x00259c, 1u << 5);
  b.bar0.poke(0x002800 + 0x50, 0x12345);
  b.bar0.poke(0x002804 + 0x50, 0x00401000);
  b.bar0.poke(0x002808 + 0x50, 0x1);
  b.bar0.poke(0x00280c + 0x50, (1u << 6) | 2);   // hub client, PTE
  b.bar0.poke(0x001718, 0x2);
  b.bar0.define(0x002100).write_one_to_clear();
  b.bar0.poke(0x002100, (1u << 28) | (1u << 2));   // MMU_FAULT, and bit 2, which 5.8 does not name
  b.pend(nvmtest::kIntrPfifo);
  instance.service();
  b.bar0.poke(0x000100, 0);
  const NvMaxwellDeviceCounters c = instance.counters();
  CHECK(c.fifo_events == 1 && c.mmu_faults == 1 && c.bar_faults == 1 && c.fifo_masked == 1);
  CHECK(b.bar0.peek(0x00259c) == 0 && b.bar0.peek(0x002100) == 0);
  CHECK(b.bar0.writes_to(0x001718).size() == 1 && b.bar0.writes_to(0x001718).back() == 0x2);
  CHECK((b.bar0.peek(0x002140) & (1u << 2)) == 0 && (b.bar0.peek(0x002140) & (1u << 28)) != 0);
  instance.stop();
  CHECK(b.untouched());
}

// The PFIFO and VPR stages fail cleanly: everything undone, the step named.
void fifo_and_vpr_failures() {
  {
    // PTOP without GR (5.3): BadTopology.
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.bar0.poke(0x022708, 3 | (0x01u << 2));   // GR's type word now says CE0
    NvMaxwellInstance instance(bind(b));
    CHECK(!instance.start() && starts(instance.status(), "PFIFO: "));
    CHECK(b.untouched() && b.bar0.peek(0x002140) == 0 && b.pci.command() == 0);
  }
  {
    // A channel count past 4096 (5.8).
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    b.bar0.poke(0x002008, 8192);
    NvMaxwellInstance instance(bind(b));
    CHECK(!instance.start() && starts(instance.status(), "PFIFO channels: "));
    CHECK(b.untouched() && b.pci.command() == 0);
  }
  {
    // GP104 with VPR still locked and no scrubber.bin (7.6 step 2).
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    b.lock_vpr();
    NvMaxwellInstance instance(bind(b));
    CHECK(!instance.start() && starts(instance.status(), "VPR still locked: "));
    CHECK(b.untouched() && b.bar0.peek(0x002140) == 0 && b.pci.command() == 0);
  }
  {
    // GM204 has no VPR scrub: a locked-looking register is never read.
    FakeNvMaxwellBoard b(0x124, 0x13c0);
    b.lock_vpr();
    NvMaxwellInstance instance(bind(b));
    CHECK(instance.start() && b.bar0.read_count(0x100cd0) == 0);
    instance.stop();
  }
}

void allocation_failures() {
  bool done = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; !done && n < 400; ++n) {
    FakeNvMaxwellBoard b(0x134, 0x1b80);
    b.arena.fail_after(n);
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    const bool started = instance && instance->start();
    b.arena.clear_failures();
    if (started && starts(instance->status(), "running")) {
      done = true;
    } else {
      ++failures;
      CHECK(b.untouched(instance ? 1 : 0) && b.pci.command() == 0);
    }
    if (instance) instance->stop();
    CHECK(b.untouched(instance ? 1 : 0));
  }
  CHECK(done && failures >= 1);
}

}  // namespace

int main() {
  patterns();
  bar_walk();
  bound_through_host(0x124, 0x13c0, "NVIDIA GeForce GTX 980");
  bound_through_host(0x117, 0x1380, "NVIDIA GeForce GTX 750 Ti");
  bound_through_host(0x134, 0x1b80, "NVIDIA GeForce GTX 1080");
  bound_through_host(0x132, 0x1b06, "NVIDIA GeForce GTX 1080 Ti");
  interrupts_through_a_message_line();
  interrupts_polled();
  refused_chips();
  pci_failures();
  device_lost();
  suspend_and_resume();
  unposted_board();
  pfifo_interrupts();
  fifo_and_vpr_failures();
  allocation_failures();
  return nvmaxtest::report("NvMaxwellRegistrationTest");
}
