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

// The whole bring-up of section 7 (Nv30Device) and the unit's registry entry (register_nv30) against the BAR0 and VRAM models, the
// VBIOS image builder and a fake PCI bus (docs/Hardware/Nvidia/NV30NV40.md sections 1, 4, 7, 15): a POSTed Rankine board without an
// image, a Curie PCIe board with one, a board that needs a POST and has no image, a chip that is not of the family, a dead board; that a
// refused board is left as found (VGA lock and owner, INTR_EN, no memory kept); suspend refused while PGRAPH is busy; suspend and resume
// re-POSTing; the registry patterns, the bind through a DriverHost, the probe, and the PCI command register given back at stop.
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Pci.hpp"
#include "FakeNv30Board.hpp"
#include "FakeNv30Pusher.hpp"
#include "FakeNv30Vbios.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Device.hpp"

namespace hardware::nv_nv30 {
void register_nv30(driver::DriverRegistry& registry);
}

using namespace hardware::nv_nv30;
using hardware::PciDeviceInfo;

namespace {

using nv30test::Board;
using nv30test::kVram;
constexpr uint32_t kPmcIntrEn = 0x000140;

void start_rankine_posted() {
  Board b(0x35);
  const uint64_t heap = b.arena.live_heap_allocations();
  {
    Nv30Device device(b.arena);
    CHECK(device.start(b.config(0x0330)) == Nv30Status::Ok);
    CHECK(device.running() && device.chip().chipset == 0x35 && device.identity().crystal_khz == 27000);
    CHECK(device.memory().vram_bytes == kVram);
    CHECK(!device.posted_by_driver() && !device.vbios().loaded());
    CHECK(device.fifo() && device.fifo()->ready() && device.objects() && device.instmem() && device.graph() && device.gart()->ready());
    // PMC_INTR_EN is the last thing written, with 1.
    const auto writes = b.bar0.registers.writes_to(kPmcIntrEn);
    CHECK(!writes.empty() && writes.back() == 1);
    CHECK(device.start(b.config(0x0330)) == Nv30Status::Busy);
    // No sensor on NV35.
    CHECK(!device.temperature_millicelsius().has_value());
    device.stop();
    CHECK(!device.running() && device.fifo() == nullptr);
    CHECK(b.bar0.registers.peek(kPmcIntrEn) == 0);
    // The VGA lock and the owner as they were.
    CHECK(b.bar0.cr(0, 0x1f) == 0x99 && b.bar0.cr(0, 0x44) == 0x03);
  }
  CHECK(b.arena.live_heap_allocations() == heap);
}

void start_curie_with_image() {
  Board b(0x43);
  nv30test::Nv30VbiosLayout layout;
  layout.chip = 0x43;
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Device device(b.arena);
  Nv30DeviceConfig config = b.config(0x0140);
  config.pcie = true;
  CHECK(device.start(config) == Nv30Status::Ok);
  CHECK(device.running() && device.chip().curie && device.vbios().loaded());
  // POSTed by the firmware: the init scripts did not run (script 0 would write 0x001580).
  CHECK(!device.posted_by_driver() && b.bar0.registers.writes_to(0x001580).empty());
  // The NV41 GART is the one in use.
  CHECK(!b.bar0.registers.writes_to(0x100800).empty() || !b.bar0.registers.writes_to(0x100818).empty());
  device.stop();
}

// The display (section 12) comes up on a board whose image has a DCB, and goes with stop(); without a DCB there is none.
void display_on_device() {
  Board b(0x43);
  nv30test::Nv30VbiosLayout layout;
  layout.chip = 0x43;
  layout.dcb_crt = true;
  b.put(nv30test::Nv30VbiosImage(layout).rom);
  Nv30Device device(b.arena);
  CHECK(device.start(b.config(0x0140)) == Nv30Status::Ok);
  Nv30Display* display = device.display();
  CHECK(display != nullptr && device.display_status() == Nv30Status::Ok);
  if (display != nullptr) {
    CHECK(display->outputs().connector_count() == 1 && display->outputs().connector(0)->type == hardware::ConnectorType::Vga);
    bool connected = true;
    uint32_t output = 9;
    CHECK(display->detect(0, &connected, &output) == Nv30Status::Ok && !connected);   // nothing loads the model's DAC
  }
  device.stop();
  CHECK(device.display() == nullptr);

  Board plain(0x43);
  nv30test::Nv30VbiosLayout no_dcb;
  no_dcb.chip = 0x43;
  plain.put(nv30test::Nv30VbiosImage(no_dcb).rom);
  Nv30Device bare(plain.arena);
  CHECK(bare.start(plain.config(0x0140)) == Nv30Status::Ok);
  CHECK(bare.display() == nullptr && bare.display_status() == Nv30Status::Unsupported);
}

void refused_boards() {
  // Needs a POST and has no image: refused at the POST step, the VGA state put back, nothing kept.
  {
    Board b(0x35, false);
    const uint64_t heap = b.arena.live_heap_allocations();
    {
      Nv30Device device(b.arena);
      CHECK(device.start(b.config(0x0330)) == Nv30Status::Unsupported);
      CHECK(device.failed_step() == Nv30Step::Post && !device.running());
      CHECK(b.bar0.cr(0, 0x1f) == 0x99 && b.bar0.cr(0, 0x44) == 0x03);
      CHECK(b.bar0.registers.writes_to(0x002500).empty());   // PFIFO never touched
    }
    CHECK(b.arena.live_heap_allocations() == heap);
  }
  // Needs a POST and has an image: the scripts run.
  {
    Board b(0x35, false);
    b.put(nv30test::Nv30VbiosImage().rom);
    Nv30Device device(b.arena);
    CHECK(device.start(b.config(0x0330)) == Nv30Status::Ok);
    CHECK(device.posted_by_driver() && b.bar0.registers.peek(0x001580) == 0x11);
  }
  // A chipset of another family (NV50) and a board that fell off the bus.
  {
    Board b(0x50);
    Nv30Device device(b.arena);
    CHECK(device.start(b.config(0x0191)) == Nv30Status::Unsupported && device.failed_step() == Nv30Step::Identify);
  }
  {
    Board b(0x35);
    b.bar0.set_dead(true);
    Nv30Device device(b.arena);
    CHECK(device.start(b.config(0x0330)) != Nv30Status::Ok && !device.running());
    CHECK(device.failed_step() == Nv30Step::Endian || device.failed_step() == Nv30Step::Identify);
  }
  // Missing services.
  {
    Board b(0x35);
    Nv30Device device(b.arena);
    Nv30DeviceConfig config = b.config(0x0330);
    config.time = nullptr;
    CHECK(device.start(config) == Nv30Status::BadArgument && device.failed_step() == Nv30Step::Services);
    CHECK(b.bar0.registers.write_count() == 0);
  }
}

void suspend_resume() {
  Board b(0x35);
  b.put(nv30test::Nv30VbiosImage().rom);
  Nv30Device device(b.arena);
  CHECK(device.start(b.config(0x0330)) == Nv30Status::Ok);
  CHECK(!device.posted_by_driver());
  // PGRAPH stays busy: the suspend is refused and the device keeps running.
  b.bar0.registers.define(0x400700).on_read([](uint64_t) { return uint64_t{1}; });
  CHECK(device.suspend() == Nv30Status::Busy && device.running() && !device.suspended());
  b.bar0.registers.define(0x400700).on_read([](uint64_t) { return uint64_t{0}; });
  CHECK(device.suspend() == Nv30Status::Ok && device.suspended() && !device.running() && device.fifo() == nullptr);
  CHECK(device.suspend() == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(kPmcIntrEn) == 0);
  // Resume POSTs again (forced), though the board still looks POSTed.
  b.bar0.registers.clear_log();
  CHECK(device.resume() == Nv30Status::Ok && device.running() && !device.suspended());
  CHECK(device.posted_by_driver() && b.bar0.registers.peek(0x001580) == 0x11);
  CHECK(device.resume() == Nv30Status::Ok);
  device.stop();
  CHECK(device.resume() == Nv30Status::BadArgument && device.suspend() == Nv30Status::BadArgument);
}

// The kernel channel (section 10) and the buffer manager the device owns (sections 9, 15, 17): the ring in GART pages that the pusher
// model executes, buffers in VRAM and GART, and suspend evicting every VRAM buffer with M2MF copies and resume bringing it back with
// its bytes; a GPU that does not finish keeps the device running.
std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> v(bytes);
  for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>(seed + i * 13 + (i >> 8));
  return v;
}

void dump(const nv30test::Nv30PusherModel& pusher) {
  for (const std::string& e : pusher.errors) printf("  pusher: %s\n", e.c_str());
}

bool holds(Nv30BufferManager& m, Nv30Buffer* b, const std::vector<uint8_t>& expect) {
  std::vector<uint8_t> got(expect.size());
  return m.read(b, 0, ByteView(got.data(), got.size())) == Nv30Status::Ok && got == expect;
}

void buffers_over_suspend(uint8_t chipset, uint16_t device_id, bool pcie) {
  Board b(chipset);
  b.put(nv30test::Nv30VbiosImage().rom);
  const uint64_t device_memory = b.arena.live_device_allocations();
  {
    Nv30Device device(b.arena);
    Nv30DeviceConfig config = b.config(device_id);
    config.pcie = pcie;
    CHECK(device.start(config) == Nv30Status::Ok);
    Nv30KernelChannel* channel = device.channel();
    CHECK(channel != nullptr && channel->channel() == kNv30KernelChannelId && channel->push_in_gart() && channel->context() != 0);
    // The pusher ran the open: OBJECT on subchannels 1, 2 and 4 found their objects; nothing went wrong.
    dump(b.pusher);
    // The PFB step's 0x100800 = 1 comes before the GART enable, which stays on (NV41 table: table | 2).
    if (chipset == 0x43) {
      const auto writes = b.bar0.registers.writes_to(0x100800);
      CHECK(writes.size() >= 2 && writes.front() == 1 && (writes.back() & 3) == 2);
    }
    CHECK(b.pusher.errors.empty());
    Nv30BufferManager* buffers = device.buffers();
    CHECK(buffers != nullptr);
    if (buffers == nullptr || channel == nullptr) return;
    // A fence completes on the model.
    uint32_t sequence = 0;
    CHECK(channel->fence(&sequence) == Nv30Status::Ok && channel->wait(sequence) == Nv30Status::Ok && b.pusher.ref(0) == sequence);

    Nv30BufferDesc d;
    d.bytes = 3 * 4096;
    Nv30Buffer* v = nullptr;
    CHECK(buffers->create(d, &v) == Nv30Status::Ok && v != nullptr && v->domain() == kNv30DomainVram);
    CHECK(v->offset() >= kNv30FirmwareScanoutBytes && v->offset() + v->bytes() <= kVram - device.instmem()->bytes());
    d.preferred = kNv30DomainGart;
    Nv30Buffer* g = nullptr;
    CHECK(buffers->create(d, &g) == Nv30Status::Ok && g != nullptr && g->domain() == kNv30DomainGart);
    // A VRAM-only buffer, pinned (scanout-like): evicted at suspend all the same.
    d.domains = kNv30DomainVram;
    d.preferred = kNv30DomainVram;
    Nv30Buffer* pinned = nullptr;
    CHECK(buffers->create(d, &pinned) == Nv30Status::Ok);
    buffers->pin(pinned);
    const std::vector<uint8_t> pv = pattern(3 * 4096, 1), pg = pattern(3 * 4096, 2), pp = pattern(3 * 4096, 3);
    CHECK(buffers->write(v, 0, ConstByteView(pv.data(), pv.size())) == Nv30Status::Ok);
    CHECK(buffers->write(g, 0, ConstByteView(pg.data(), pg.size())) == Nv30Status::Ok);
    CHECK(buffers->write(pinned, 0, ConstByteView(pp.data(), pp.size())) == Nv30Status::Ok);
    // BAR1 is the CPU's view: the bytes are in the VRAM model.
    CHECK(b.pusher.vram8(v->offset() + 5) == pv[5]);

    // A GPU that does not run: the eviction's first fence never completes, the suspend is refused, the device keeps running.
    b.pusher.frozen = true;
    CHECK(device.suspend() == Nv30Status::Busy && device.running() && !device.suspended());
    b.pusher.frozen = false;
    b.pusher.run_all();
    dump(b.pusher);
    CHECK(b.pusher.errors.empty());

    const uint32_t copies = b.pusher.copies;
    CHECK(device.suspend() == Nv30Status::Ok && device.suspended() && device.buffers() == nullptr && device.channel() == nullptr);
    CHECK(b.pusher.copies > copies && b.pusher.errors.empty());
    CHECK(v->domain() == kNv30DomainSystem && pinned->domain() == kNv30DomainSystem && g->domain() == kNv30DomainSystem);
    // VRAM is lost over the suspend.
    for (uint64_t i = 0; i < 3 * 4096; i += 4) {
      b.vram.set_vram(v->offset() + i, 0xdeadbeef);
      b.vram.set_vram(pinned->offset() + i, 0xdeadbeef);
    }
    CHECK(device.resume() == Nv30Status::Ok && device.restore_status() == Nv30Status::Ok);
    buffers = device.buffers();
    CHECK(buffers != nullptr && device.channel() != nullptr && b.pusher.errors.empty());
    if (buffers == nullptr) return;
    CHECK(v->domain() == kNv30DomainVram && pinned->domain() == kNv30DomainVram && g->domain() == kNv30DomainGart);
    CHECK(holds(*buffers, v, pv) && holds(*buffers, g, pg) && holds(*buffers, pinned, pp));
    // The GPU sees the restored bytes: an M2MF copy from the VRAM buffer into the GART buffer.
    const Optional<Nv30Copy> c = nv30_page_copy(true, v->offset(), false, g->offset(), 3 * 4096);
    CHECK(c.has_value() && device.channel()->copy(c.value()) == Nv30Status::Ok);
    CHECK(device.channel()->fence(&sequence) == Nv30Status::Ok && device.channel()->wait(sequence) == Nv30Status::Ok);
    buffers->mark_used(g, sequence);
    CHECK(holds(*buffers, g, pv) && b.pusher.errors.empty());
    buffers->unpin(pinned);
    CHECK(buffers->destroy(pinned) == Nv30Status::Ok && buffers->count() == 2);
    device.stop();
    CHECK(device.buffers() == nullptr);
  }
  CHECK(b.arena.live_device_allocations() == device_memory);
}

// Memory running out at every device allocation of start(): refused at the step that needed it, nothing kept.
void start_out_of_memory() {
  for (bool device_only : {true, false}) {
    for (uint32_t n = 0;; ++n) {
      Board b(0x35);
      b.put(nv30test::Nv30VbiosImage().rom);
      const uint64_t device_memory = b.arena.live_device_allocations();
      const uint64_t heap = b.arena.live_heap_allocations();
      bool started = false;
      {
        Nv30Device device(b.arena);
        b.arena.fail_after(n, device_only);
        started = device.start(b.config(0x0330)) == Nv30Status::Ok;
        b.arena.clear_failures();
        if (!started) CHECK(!device.running() && b.bar0.registers.peek(kPmcIntrEn) == 0 && device.failed_step() != Nv30Step::None);
      }
      CHECK(b.arena.live_device_allocations() == device_memory && b.arena.live_heap_allocations() == heap);
      if (started) break;
      if (n > 4096) {
        CHECK(!"start never succeeds");
        break;
      }
    }
  }
}

// ---- The registry entry ----

// Lends BAR0 at its physical address.
class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  Spaces(uint64_t base, hardware::driver::IRegisterSpace& bar0) : base_(base), bar0_(bar0) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    return physical == base_ && bytes <= bar0_.length() ? &bar0_ : nullptr;
  }

 private:
  uint64_t base_;
  hardware::driver::IRegisterSpace& bar0_;
};

constexpr uint64_t kBar0Base = 0xd0000000;

struct PciBoard {
  PciBoard(uint8_t chipset, uint16_t device_id) : board(chipset), spaces(kBar0Base, board.bar0) {
    pci.add(0, 0x10de, 0x00e1, 0x06, 0x00);   // host bridge
    pci.add(1, 0x10de, device_id, 0x03, 0x00);
    nv30test::FakePci::Function& gpu = pci.functions.back();
    pci.set_bar(gpu, 0, kBar0Base, 16ull << 20, 0);
    pci.set_bar(gpu, 1, 0xc0000000, 256ull << 20, 0x8);
    gpu.config[0x04] = 0x0000;
    gpu.config[0x2c] = 0x12345678;
    info = gpu.info;
  }
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &board.arena;
    s.register_spaces = &spaces;
    s.time = &board.time;
    s.pci = &pci;
    return s;
  }
  Board board;
  Spaces spaces;
  nv30test::FakePci pci;
  PciDeviceInfo info{};
};

void registration() {
  using hardware::driver::DriverHost;
  using hardware::driver::DriverRegistry;
  DriverRegistry registry;
  register_nv30(registry);
  CHECK(registry.count() == 1);
  const auto* description = registry.by_name("nv30-nv40");
  CHECK(description && description->pci.size() == kNv30PciIdCount && description->priority == 1);
  // Every id of the table matches; a neighbour outside the family and a non-display function do not.
  for (uint32_t i = 0; i < kNv30PciIdCount; ++i) {
    PciDeviceInfo info{{1, 0, 0}, 0x10de, kNv30PciIds[i].device, 0x03, 0x00, 0};
    CHECK(registry.match_pci(info));
  }
  CHECK(!registry.match_pci(PciDeviceInfo{{1, 0, 0}, 0x10de, 0x0191, 0x03, 0x00, 0}));
  CHECK(!registry.match_pci(PciDeviceInfo{{1, 0, 0}, 0x10de, 0x0330, 0x04, 0x00, 0}));
  CHECK(!registry.match_pci(PciDeviceInfo{{1, 0, 0}, 0x1002, 0x0330, 0x03, 0x00, 0}));

  // Bound through a host: the probe, then suspend and resume, then stop with the command register given back.
  {
    PciBoard p(0x35, 0x0330);
    p.board.put(nv30test::Nv30VbiosImage().rom);
    DriverHost host(registry, p.services());
    hardware::driver::IDriverInstance* instance = host.bind_pci(p.info);
    CHECK(instance != nullptr && host.count() == 1);
    if (instance) {
      CHECK(strcmp(instance->name(), "NVIDIA NV35 (Rankine)") == 0);
      CHECK(strncmp(instance->status(), "identified: 64 MiB", 18) == 0);
      hardware::IGpuProbe* probe = instance->probe();
      CHECK(probe != nullptr);
      if (probe) {
        CHECK(probe->vram_bytes() == kVram && probe->temperature_millicelsius() == -1);
      }
      // The shader compiler of section 11, in the encoding of the chip (NV35: Rankine).
      CHECK(instance->display() == nullptr);   // BAR1 is lent by the rig: no CPU view of the scanout VRAM
      hardware::gpu::IShaderBackend* shaders = instance->shader_backend();
      CHECK(shaders != nullptr);
      if (shaders) {
        CHECK(strstr(shaders->name(), "Rankine") != nullptr && shaders->supports(hardware::gpu::ShaderBackendStage::Fragment));
        hardware::gpu::ShaderBinary binary(p.board.arena);
        hardware::gpu::ShaderSource source;
        source.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n");
        CHECK(shaders->compile(source, {}, binary) == hardware::gpu::ShaderError::None && binary.code.size() == 16);
      }
      // Memory decoding and bus mastering are on while it runs.
      const nv30test::FakePci::Function* gpu = p.pci.find(p.info.address);
      CHECK(gpu && (gpu->config.at(0x04) & 0x6) == 0x6);
      CHECK(host.suspend_all() == 1 && strcmp(instance->status(), "suspended") == 0 && instance->probe() == nullptr);
      CHECK(instance->shader_backend() == nullptr);
      CHECK((gpu->config.at(0x04) & 0x6) == 0);
      CHECK(host.resume_all() == 1 && instance->probe() != nullptr && instance->shader_backend() != nullptr);
      CHECK(p.board.bar0.registers.peek(0x001580) == 0x11);   // re-POSTed at resume
      // The device is lost while asleep: resume fails and the host drops it.
      CHECK(host.suspend_all() == 1);
      p.board.bar0.set_dead(true);
      CHECK(host.resume_all() == 0 && host.instance(0) == nullptr);
      CHECK((gpu->config.at(0x04) & 0x6) == 0);
    }
  }
  // A board whose BOOT0 names a chip of another family: not bound, nothing kept.
  {
    PciBoard p(0x50, 0x0330);
    const uint64_t heap = p.board.arena.live_heap_allocations();
    {
      DriverHost host(registry, p.services());
      CHECK(host.bind_pci(p.info) == nullptr && host.count() == 0);
    }
    CHECK(p.board.arena.live_heap_allocations() == heap);
    const nv30test::FakePci::Function* gpu = p.pci.find(p.info.address);
    CHECK(gpu && (gpu->config.at(0x04) & 0x6) == 0);
  }
  // No PCI bus in the services: no instance.
  {
    PciBoard p(0x35, 0x0330);
    hardware::driver::DriverServices services = p.services();
    services.pci = nullptr;
    DriverHost host(registry, services);
    CHECK(host.bind_pci(p.info) == nullptr);
  }
}

}  // namespace

int main() {
  start_rankine_posted();
  start_curie_with_image();
  display_on_device();
  refused_boards();
  suspend_resume();
  buffers_over_suspend(0x35, 0x0330, false);
  buffers_over_suspend(0x43, 0x0140, true);
  start_out_of_memory();
  registration();
  return nv30test::report("Nv30DeviceTest");
}
