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

// The unit through the registry (DriverArchitecture.md 3.14) against the board model (FakeNvKeplerBoard): the PCI patterns of the
// PciIds companion, the BAR walk of NVE0Kepler.md section 4, a DriverHost binding the function and starting it end to end (BAR0 lent,
// the PRAMIN window and the apertures mapped, the bring-up of 7), the probe, the shader backend offered while the device runs, the interrupt of 14.1 through a message line (fast routine,
// thread half pumped by service(), MSI re-arm) and through polling, device loss, suspend and resume, and the start failing at each PCI
// step and for every allocation with the command register, PMC and memory given back. Single-threaded (KernelStubs); the threaded case
// is NvKeplerInstanceThreadTest.
#include <string>
#include "FakeNvKeplerBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPciIds.hpp"

namespace hardware::nv_kepler {
void register_nv_kepler(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::nv_kepler;
using nvktest::FakeNvKeplerBoard;

namespace {

constexpr uint32_t kTimerBit = 0x00100000;   // table 5.1a
constexpr uint32_t kPciMirrorMsi = 0x088068;

bool same(const char* a, const char* b) { return std::string(a) == b; }

struct FakeMessages final : INvKeplerMessageTarget {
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
  d.address = {2, 0, 0};
  d.vendor_id = vendor;
  d.device_id = device;
  d.class_code = cls;
  return d;
}

void patterns() {
  driver::DriverRegistry registry;
  register_nv_kepler(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("nv-kepler");
  CHECK(d != nullptr && d->pci.size() == 5 && d->kind == driver::DriverKind::Gpu && d->priority == 1);
  for (const NvKeplerPciId& row : kNvKeplerPciIds) CHECK(registry.match_pci(info(0x10de, row.device, 0x03)));
  const uint16_t edges[] = {0x0fc0, 0x0fff, 0x1000, 0x103f, 0x1180, 0x11bf, 0x11c0, 0x11ff, 0x1280, 0x12bf};
  for (uint16_t id : edges) CHECK(registry.match_pci(info(0x10de, id, 0x03)));
  CHECK(!registry.match_pci(info(0x10de, 0x0fbf, 0x03)));   // below GK107
  CHECK(!registry.match_pci(info(0x10de, 0x1040, 0x03)));   // GF119
  CHECK(!registry.match_pci(info(0x10de, 0x06c0, 0x03)));   // GF100
  CHECK(!registry.match_pci(info(0x10de, 0x12c0, 0x03)));
  CHECK(!registry.match_pci(info(0x10de, 0x1380, 0x03)));   // GM107
  CHECK(!registry.match_pci(info(0x1002, 0x1180, 0x03)));
  for (uint16_t audio : kNvKeplerHdmiAudioIds) CHECK(!registry.match_pci(info(0x10de, audio, 0x04)));
  CHECK(!registry.match_pci(info(0x10de, 0x1180, 0x04)));   // the same ID on a multimedia function
}

void bar_walk() {
  FakeNvKeplerBoard b(0xe4, 0x1180);
  b.pci.set_command(0x0006);
  NvKeplerPciBars bars;
  CHECK(nvk_pci_find_bars(b.pci, b.pci.info().address, &bars) == NvKeplerPciStatus::Ok);
  CHECK(bars.bar0.index == 0 && !bars.bar0.wide && bars.bar0.base == nvktest::kBar0Physical && bars.bar0.bytes == 16 * nvktest::kBoardMiB);
  CHECK(bars.bar1.index == 1 && bars.bar1.wide && bars.bar1.prefetchable && bars.bar1.base == nvktest::kBar1Physical &&
        bars.bar1.bytes == nvktest::kBoardBar1Bytes);
  CHECK(bars.bar2.index == 3 && bars.bar2.wide && bars.bar2.base == nvktest::kBar2Physical && bars.bar2.bytes == nvktest::kBoardBar2Bytes);
  // Sizing happened with decoding off, and everything was put back.
  CHECK(b.pci.sizing_with_decode_on == 0 && b.pci.command() == 0x0006);
  CHECK(b.pci.read32({2, 0, 0}, 0x10) == static_cast<uint32_t>(nvktest::kBar0Physical));
  CHECK(b.pci.read32({2, 0, 0}, 0x14) == (static_cast<uint32_t>(nvktest::kBar1Physical) | 0xc) && b.pci.read32({2, 0, 0}, 0x18) == 0);
  NvKeplerPciBar io;
  CHECK(!nvk_pci_read_bar(b.pci, b.pci.info().address, 5, &io));   // I/O
  CHECK(!nvk_pci_read_bar(b.pci, b.pci.info().address, 6, &io));
  CHECK(!nvk_pci_read_bar(b.pci, b.pci.info().address, 0, nullptr));
  const NvKeplerPciSubsystemId s = nvk_pci_subsystem(b.pci, b.pci.info().address);
  CHECK(s.vendor == 0x1043 && s.device == 0x84f0);
  uint16_t previous = 0;
  b.pci.set_command(0x0400);
  CHECK(nvk_pci_enable(b.pci, b.pci.info().address, &previous) && previous == 0x0400 && b.pci.command() == 0x0406);
  nvk_pci_restore(b.pci, b.pci.info().address, previous);
  CHECK(b.pci.command() == 0x0400);
  uint64_t address = 0;
#if defined(__x86_64__)
  CHECK(nvk_msi_address(3, &address) && address == 0xfee03000ull);
#endif
  CHECK(!nvk_msi_address(256, &address));
  CHECK(!nvk_msi_address(~uint64_t{0}, &address));
}

void bound_through_host(uint16_t chipset, uint16_t device, const char* name) {
  FakeNvKeplerBoard b(chipset, device);
  b.pci.set_command(0);
  driver::DriverRegistry registry;
  register_nv_kepler(registry);
  driver::DriverHost host(registry, b.services());
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info());
  CHECK(instance != nullptr && host.count() == 1);
  if (instance == nullptr) return;
  CHECK(same(instance->status(), "running"));
  if (!same(instance->status(), "running")) printf("  status: %s\n", instance->status());
  CHECK(same(instance->name(), name));
  CHECK((b.pci.command() & 0x6) == 0x6);
  IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr && probe->vram_bytes() == 128 * nvktest::kBoardMiB && probe->temperature_millicelsius() == 47000);
  CHECK(probe != nullptr && probe->start() && probe->resume());
  CHECK(instance->display() == nullptr && instance->graphics_device() == nullptr && instance->video_codec() == nullptr);
  // The chip's shader compiler (NvKeplerShaders.hpp): SM 3.0 on Kepler A, SM 3.5 on Kepler B; vertex and fragment programs.
  hardware::gpu::IShaderBackend* backend = instance->shader_backend();
  CHECK(backend != nullptr && backend->supports(hardware::gpu::ShaderBackendStage::Vertex) &&
        backend->supports(hardware::gpu::ShaderBackendStage::Fragment));
  if (backend != nullptr) CHECK(std::string(backend->name()).find("Kepler") != std::string::npos);
  // A message line was asked for; the host tests have no message address for a core (KernelStubs), so the message cannot be
  // programmed: the line is detached again and the device polls. The MSI re-arm is never written.
  CHECK(b.lines.message_lines_left == 7 && b.lines.total_attached() == 0);
  CHECK(b.bar0.writes_to(kPciMirrorMsi).empty());
  CHECK(b.fecs.violations.empty());
  host.stop_all();
  CHECK(b.pci.command() == 0);
  CHECK(b.untouched());
  CHECK(b.bar0.violations().empty());
}

// The subsystem IDs pick the product name where a board vendor sells another product under the same device ID (PciIds companion).
void subsystem_name() {
  FakeNvKeplerBoard b(0xe4, 0x1185);
  b.pci.write32(b.pci.info().address, 0x2c, (0x106fu << 16) | 0x10de);
  driver::DriverRegistry registry;
  register_nv_kepler(registry);
  driver::DriverHost host(registry, b.services());
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info());
  CHECK(instance != nullptr && same(instance->name(), "NVIDIA GeForce GTX 760 (GK104, Kepler)"));
  host.stop_all();
  CHECK(b.untouched());
}

UniquePointer<driver::IDriverInstance> make(const driver::DriverServices& services, const PciDeviceInfo& pci) {
  driver::DriverRegistry registry;
  register_nv_kepler(registry);
  driver::DriverBindContext context;
  context.services = services;
  context.pci_device = pci;
  return registry.by_name("nv-kepler")->create(context);
}

void expect_refusal(FakeNvKeplerBoard& b, const char* status) {
  UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
  CHECK(instance);
  if (!instance) return;
  const uint16_t command = b.pci.command();
  CHECK(!instance->start());
  CHECK(same(instance->status(), status));
  if (!same(instance->status(), status)) printf("  status: %s (wanted %s)\n", instance->status(), status);
  CHECK(instance->probe() == nullptr && instance->display() == nullptr);
  CHECK(b.pci.command() == command);
  CHECK(b.untouched(1));
  CHECK(b.lines.total_attached() == 0);
}

void refusals() {
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.dead = true;
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::NoDevice));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.set_vendor(0x1002);
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::NotNvidia));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.shrink_bar0();
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::BadBar0));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.unassign_bar(0);
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::BadBar0));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.unassign_bar(1);
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::BadBar1));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.remove_bar(3);
    expect_refusal(b, nvk_pci_status_name(NvKeplerPciStatus::BadBar2));
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.pci.set_command(0x0400);
    b.pci.decode_stuck_off = true;
    expect_refusal(b, "pci: memory decoding or bus mastering stays off");
  }
  {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.refuse_bar0 = true;
    driver::DriverServices s = b.services();
    s.registers = nullptr;   // neither lent nor mappable
    UniquePointer<driver::IDriverInstance> instance = make(s, b.pci.info());
    CHECK(instance && !instance->start() && same(instance->status(), "pci: BAR0 not mapped"));
    CHECK(b.pci.command() == 0 && b.untouched(1));
  }
  {
    // Not posted and no VBIOS image to run: the device refuses it before touching anything; PCI put back.
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.bar0.poke(0x02240c, 0);
    expect_refusal(b, "devinit: no VBIOS image: no firmware");
    CHECK(b.bar0.writes_to(0x000200).empty());
  }
  {
    // The windows cannot be mapped: instance memory fails, all undone.
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.vram.refuse_pramin = true;
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    CHECK(instance && !instance->start() && std::string(instance->status()).rfind("instance memory: ", 0) == 0);
    CHECK(b.pci.command() == 0 && b.untouched(1));
  }
  {
    // The factory refuses without the services it needs.
    FakeNvKeplerBoard b(0xe4, 0x1180);
    driver::DriverServices s = b.services();
    s.pci = nullptr;
    CHECK(!make(s, b.pci.info()));
    s = b.services();
    s.time = nullptr;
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
    register_nv_kepler(registry);
    CHECK(!registry.by_name("nv-kepler")->create(context));
  }
}

driver::DriverBindContext bind(FakeNvKeplerBoard& b) {
  driver::DriverBindContext context;
  context.services = b.services();
  context.pci_device = b.pci.info();
  return context;
}

void interrupts_through_a_message_line() {
  FakeNvKeplerBoard b(0xe4, 0x1180);
  FakeMessages messages;
  NvKeplerInstanceOptions options;
  options.messages = &messages;
  NvKeplerInstance instance(bind(b), options);
  CHECK(instance.start() && instance.interrupt_attached());
  CHECK(messages.programmed == 1 && messages.vector == 0x40 && b.lines.attached(1000) == 1);
  // Nothing pending: not this device's interrupt (a shared line), nothing touched.
  b.bar0.clear_log();
  CHECK(!b.lines.raise(1000));
  CHECK(b.bar0.writes().empty());
  // A PTIMER alarm: the fast routine disarms both leaves and signals; the thread half (pumped, no thread here) dispatches, re-arms
  // both leaves and the MSI.
  b.bar0.poke(0x000100, kTimerBit);
  b.bar0.poke(0x009100, 1);
  b.bar0.poke(0x009140, 1);
  CHECK(b.lines.raise(1000));
  CHECK(b.bar0.peek(0x000140) == 0 && b.bar0.peek(0x000144) == 0);
  CHECK(instance.counters().passes == 0);
  instance.service();
  b.bar0.poke(0x000100, 0);   // (the model does not clear INTR on the acknowledge: done by hand after the handler ran)
  const NvKeplerDeviceCounters c = instance.counters();
  CHECK(c.passes == 1 && c.by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] == 1);
  CHECK(b.bar0.peek(0x000140) == 1 && b.bar0.peek(0x000144) == 1);
  CHECK(b.bar0.writes_to(kPciMirrorMsi).size() == 1 && b.bar0.writes_to(kPciMirrorMsi).back() == 0xff);
  // Serviced: service() with nothing signalled does nothing more.
  instance.service();
  CHECK(instance.counters().passes == 1);
  // A source masked off in INTR_MASK is not this device's.
  b.bar0.poke(0x000100, 0x80000000u);
  CHECK(!b.lines.raise(1000));
  b.bar0.poke(0x000100, 0);
  CHECK(b.bar0.violations().empty());
  // stop: leaves disarmed, line detached, message cleared, all given back.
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
    // The message cannot be programmed: the line is given back, service() runs the dispatch itself; no MSI re-arm.
    FakeNvKeplerBoard b(0xf0, 0x1024);
    FakeMessages messages;
    messages.refuse = true;
    NvKeplerInstanceOptions options;
    options.messages = &messages;
    NvKeplerInstance instance(bind(b), options);
    CHECK(instance.start() && !instance.interrupt_attached() && b.lines.total_attached() == 0);
    b.bar0.poke(0x000100, kTimerBit);
    b.bar0.poke(0x009100, 1);
    b.bar0.poke(0x009140, 1);
    instance.service();
    b.bar0.poke(0x000100, 0);
    CHECK(instance.counters().by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] == 1);
    CHECK(b.bar0.writes_to(kPciMirrorMsi).empty());
    // The probe's temperature read services a polled device too.
    b.bar0.poke(0x000100, kTimerBit);
    CHECK(instance.temperature_millicelsius() == 47000);
    b.bar0.poke(0x000100, 0);
    CHECK(instance.counters().by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] == 2);
    instance.stop();
    CHECK(messages.cleared == 0 && b.untouched());
  }
  {
    // The platform delivers no line.
    FakeNvKeplerBoard b(0x108, 0x1282);
    b.lines.refuse_attach = true;
    FakeMessages messages;
    NvKeplerInstanceOptions options;
    options.messages = &messages;
    NvKeplerInstance instance(bind(b), options);
    CHECK(instance.start() && !instance.interrupt_attached() && messages.programmed == 0);
    instance.stop();
    CHECK(b.untouched());
  }
  {
    // No message lines left, and no interrupt service at all.
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.lines.message_lines_left = 0;
    NvKeplerInstance instance(bind(b));
    CHECK(instance.start() && !instance.interrupt_attached());
    instance.stop();
    driver::DriverBindContext context = bind(b);
    context.services.interrupts = nullptr;
    NvKeplerInstance bare(context);
    CHECK(bare.start() && !bare.interrupt_attached());
    bare.stop();
    CHECK(b.untouched());
  }
}

void device_lost() {
  FakeNvKeplerBoard b(0xe4, 0x1180);
  FakeMessages messages;
  NvKeplerInstanceOptions options;
  options.messages = &messages;
  NvKeplerInstance instance(bind(b), options);
  CHECK(instance.start());
  b.bar0.set_dead(true);
  CHECK(b.lines.raise(1000));   // all-ones: taken, reported by the thread half
  instance.service();
  CHECK(instance.device_lost() && same(instance.status(), "device lost"));
  CHECK(instance.temperature_millicelsius() == -1);
  instance.service();   // nothing more is dispatched
  b.bar0.set_dead(false);
  instance.stop();
  CHECK(b.lines.total_attached() == 0 && b.arena.live_heap_allocations() == 0 && b.arena.live_device_allocations() == 0);
}

void suspend_and_resume() {
  FakeNvKeplerBoard b(0xe4, 0x1180);
  UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
  CHECK(instance && instance->start());
  if (!instance) return;
  const uint64_t heap = b.arena.live_heap_allocations();
  const uint32_t starts = b.fecs.starts, saves = b.fecs.saves;
  // 15.8 with the state kept: the line detached, the device's objects kept, the PCI command register put back.
  CHECK(instance->shader_backend() != nullptr);
  // The board model runs no channel, so the 3D device's initial state never reaches its fence: the driver runs without it
  // (NvKeplerGraphicsDeviceTest runs it with a GPU model).
  CHECK(instance->graphics_device() == nullptr && same(instance->status(), "running"));
  CHECK(instance->suspend() && same(instance->status(), "suspended") && instance->probe() == nullptr);
  CHECK(instance->shader_backend() == nullptr);   // offered only while the device runs
  CHECK(b.lines.total_attached() == 0 && b.pci.command() == 0 && b.bar0.peek(0x000140) == 0 && b.bar0.peek(0x000144) == 0);
  CHECK(b.arena.live_heap_allocations() > heap);   // the saved copy of the instance heap
  CHECK((b.bar0.peek(0x001714) & 0x80000000u) == 0);
  CHECK(instance->resume() && same(instance->status(), "running") && instance->probe() != nullptr);
  CHECK(instance->shader_backend() != nullptr);
  CHECK(b.fecs.violations.empty() && b.fecs.starts == starts + 1 && b.fecs.saves == saves);   // the same golden image
  CHECK(b.arena.live_heap_allocations() == heap && b.pci.command() != 0);
  // A second sleep works the same way.
  CHECK(instance->suspend() && instance->resume() && same(instance->status(), "running") && b.fecs.saves == saves);
  // An engine that stays busy: the state-keeping suspend is refused, so the device is stopped as a whole (the sleep still goes ahead)
  // and the resume starts it from scratch (a new golden image).
  b.bar0.poke(0x002640, 0x80000000u);
  CHECK(instance->suspend() && same(instance->status(), "suspended, state lost: suspend abandoned: engines busy: timeout"));
  CHECK(b.untouched(1) && b.pci.command() == 0 && b.lines.total_attached() == 0);
  b.bar0.poke(0x002640, 0);
  CHECK(instance->resume() && same(instance->status(), "running") && b.fecs.saves == saves + 1);
  // A sleep that cut the power: the board comes back unposted (0x02240c bit 1 = 0, the CRTC registers cleared) and, with no VBIOS image
  // to run, is refused.
  CHECK(instance->suspend());
  b.bar0.poke(0x02240c, 0);
  b.bar0.poke(0x6013d5, 0);
  // (The model's CRTC data register is not indexed: keep it reading 0 whatever the unlock sequence writes, as a powered-off VGA would.)
  b.bar0.define(0x6013d5).width(1).on_write([&](uint64_t) { b.bar0.poke(0x6013d5, 0); });
  // The kept state is tried first (its devinit refuses the board), then a start from scratch, refused the same way.
  const bool refused = !instance->resume();
  CHECK(refused && same(instance->status(), "devinit: no VBIOS image: no firmware"));
  CHECK(instance->probe() == nullptr && b.untouched(1) && b.pci.command() == 0);
  instance->stop();
}

void allocation_failures() {
  bool done = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; !done && n < 400; ++n) {
    FakeNvKeplerBoard b(0xe4, 0x1180);
    b.arena.fail_after(n);
    UniquePointer<driver::IDriverInstance> instance = make(b.services(), b.pci.info());
    const bool started = instance && instance->start();
    b.arena.clear_failures();
    if (started && same(instance->status(), "running")) {
      done = true;
    } else {
      ++failures;
    }
    if (instance) instance->stop();
    instance.reset();
    CHECK(b.untouched() && b.pci.command() == 0);
  }
  CHECK(done && failures > 5);
}

}  // namespace

int main() {
  patterns();
  bar_walk();
  bound_through_host(0xe4, 0x1180, "NVIDIA GeForce GTX 680 (GK104, Kepler)");
  bound_through_host(0xf0, 0x1024, "NVIDIA Tesla K40c (GK110, Kepler)");
  bound_through_host(0x108, 0x1282, "NVIDIA GeForce GT 640 (GK208, Kepler)");
  subsystem_name();
  refusals();
  interrupts_through_a_message_line();
  interrupts_polled();
  device_lost();
  suspend_and_resume();
  allocation_failures();
  return nvktest::report("NvKeplerRegistrationTest");
}
