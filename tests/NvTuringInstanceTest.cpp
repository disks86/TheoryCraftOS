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

// The unit through the registry (register_nv_turing, DriverHost::bind_pci) on FakeNvTuringBoard: one chip of every family, the probe it
// offers, the chips it must leave alone (older, unknown, dead) with the function as it was, every refusal of start() with nothing left
// enabled, the WPR2 case with the function level reset and the second GFW wait (15, GspRm.md 7.2), suspend and resume (and a resume
// that finds another chip), stop, the interrupt path of the started instance, and memory running out in the factory.
#include <string.h>
#include <chrono>
#include <thread>
#include "FakeNvTuringBoard.hpp"
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRegistration.hpp"

using namespace hardware;
using namespace hardware::nv_turing;
using nvturingtest::FakeNvTuringBoard;

namespace {

struct Bound {
  driver::DriverRegistry registry;
  driver::DriverHost host;
  explicit Bound(FakeNvTuringBoard& board) : host(registry, board.services()) { register_nv_turing(registry); }
};

NvTuringInstance* bind(FakeNvTuringBoard& board, Bound& bound) {
  driver::IDriverInstance* instance = bound.host.bind_pci(board.pci.info_);
  return static_cast<NvTuringInstance*>(instance);   // the only unit in this registry
}

bool wrote(drivertest::RegisterModel& bar0, uint64_t offset, uint64_t value) {
  for (const auto& w : bar0.writes())
    if (w.offset == offset && w.value == value) return true;
  return false;
}

void registration() {
  driver::DriverRegistry registry;
  register_nv_turing(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* d = registry.by_name("nv-turing");
  CHECK(d != nullptr && d->kind == driver::DriverKind::Gpu && d->pci.size() == 1);
  PciDeviceInfo info{{1, 0, 0}, 0x10de, 0x2684, 0x03, 0x00, 0x00};
  CHECK(static_cast<bool>(registry.match_pci(info)));
  info.subclass = 0x02;   // a 3D controller (GA100, GH100 boards)
  CHECK(static_cast<bool>(registry.match_pci(info)));
  info.class_code = 0x04;
  CHECK(!registry.match_pci(info));
  info.class_code = 0x03;
  info.vendor_id = 0x1002;
  CHECK(!registry.match_pci(info));
  // The factory refuses missing services.
  driver::DriverBindContext context;
  context.pci_device = info;
  CHECK(d->create(context).get() == nullptr);
}

struct ChipCase {
  uint16_t chipset;
  const char* name;
  uint64_t vram;
};

void every_family() {
  const ChipCase cases[] = {
      {0x162, "NVIDIA TU102 (TU10x)", uint64_t{8} << 30},   {0x168, "NVIDIA TU116 (TU11x)", uint64_t{8} << 30},
      {0x170, "NVIDIA GA100 (GA100)", uint64_t{8} << 30},   {0x172, "NVIDIA GA102 (GA10x)", uint64_t{8} << 30},
      {0x194, "NVIDIA AD104 (AD10x)", uint64_t{8} << 30},   {0x180, "NVIDIA GH100 (GH100)", uint64_t{8} << 30},
      {0x1a0, "NVIDIA GB100 (GB10x)", uint64_t{8} << 30},   {0x1b2, "NVIDIA GB202 (GB20x)", uint64_t{8} << 30},
  };
  for (const ChipCase& c : cases) {
    FakeNvTuringBoard board(c.chipset);
    if (c.chipset == 0x170 || c.chipset == 0x180) board.pci.info_.subclass = 0x02;
    Bound bound(board);
    NvTuringInstance* instance = bind(board, bound);
    CHECK(instance != nullptr);
    if (!instance) {
      NvTuringInstance probe_again(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
      (void)probe_again.start();
      printf("  chipset %#x refused: %s\n", c.chipset, probe_again.status());
      continue;
    }
    CHECK(instance->running() && strcmp(instance->status(), "identified") == 0);
    if (strcmp(instance->name(), c.name) != 0) printf("  name %s, wanted %s\n", instance->name(), c.name);
    CHECK(strcmp(instance->name(), c.name) == 0);
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr && probe->vram_bytes() == c.vram && probe->temperature_millicelsius() == -1);
    CHECK(probe->start() && probe->resume());   // already running: both answer true
    CHECK(instance->identity().decoded42.chipset == c.chipset);
    // The ShaderIsa unit's SM 7.x compiler for the chip (DriverArchitecture.md 4.4), by the family of the chipset.
    gpu::IShaderBackend* backend = instance->shader_backend();
    CHECK(backend != nullptr);
    if (backend != nullptr) {
      const char* wanted = c.chipset < 0x170 ? "NVIDIA SM 7.5 (Turing)" : c.chipset < 0x180 ? "NVIDIA SM 8.x (Ampere)"
                           : c.chipset < 0x190 ? "NVIDIA SM 9.0 (Hopper)" : c.chipset < 0x1a0 ? "NVIDIA SM 8.9 (Ada)"
                           : c.chipset < 0x1b0 ? "NVIDIA SM 10.x (Blackwell A)" : "NVIDIA SM 12.x (Blackwell B)";
      CHECK(strcmp(backend->name(), wanted) == 0);
      CHECK(backend->supports(gpu::ShaderBackendStage::Vertex) && backend->supports(gpu::ShaderBackendStage::Fragment));
    }
    const bool fsp = board.hopper_or_later();
    CHECK(instance->dma_bits() == (fsp ? 52 : 47));
    CHECK(instance->bars().bar0.bytes == 0x1000000 && instance->bars().bar1.bytes == 0x10000000 && instance->bars().bar2.bytes == 0x2000000);
    // MemoryAndFifo reads the device information table up to Ada; on Hopper and Blackwell the engines come from GSP-RM.
    CHECK(instance->engines_listed() == !fsp);
    CHECK(instance->engines().graphics == (fsp ? 0 : 1));
    CHECK(!instance->display_fused_off() || !instance->identity().chip->display);
    CHECK(instance->function_resets() == 0);
    CHECK((board.pci.command() & 0x6) == 0x6);                // decoding and bus mastering
    CHECK(wrote(board.bar0, 0xb81608, 0xf));                  // the tree armed
    // core_hardware_id() has no message address on the host: MSI is not programmed and the tree is polled.
    CHECK(instance->interrupts() != nullptr && instance->interrupts()->delivery() == NvTuringDelivery::Polled);
    CHECK(board.lines.total_attached() == 0 && !board.pci.msi_enabled());
    CHECK(board.bar0.violations().empty() && board.pci.violations().empty());
    // The GPU's own boot was waited for through the right register (7.1).
    if (fsp) {
      CHECK(board.bar0.read_count(c.chipset >= 0x1b0 ? 0xad00bc : 0x0200bc) >= 1 && board.bar0.read_count(0x118234) == 0);
      CHECK(board.bar0.read_count(0x1fa828) == 0);           // FSP chips: no booter WPR2 check
    } else {
      CHECK(board.bar0.read_count(0x118234) >= 1 && board.bar0.read_count(0x1fa828) >= 1);
    }
    bound.host.stop_all();
    CHECK((board.pci.command() & 0x6) == 0);                  // put back as the firmware left it
    CHECK(wrote(board.bar0, 0xb81610, 0xf));                  // disarmed
  }
}

// Chips that are not this unit's: refused with the function left as it was.
void not_ours() {
  struct Case {
    uint32_t boot0, boot42;
    const char* status;
  };
  const Case cases[] = {
      {nvturingtest::boot0_of(0x134), nvturingtest::boot42_of(0x134), "not a Turing-or-later chip"},   // GP104
      {nvturingtest::boot0_of(0x1c0), nvturingtest::boot42_of(0x1c0), "not a Turing-or-later chip"},
      {nvturingtest::boot0_of(0x165), nvturingtest::boot42_of(0x165), "unknown Turing-or-later chip"},
      {nvturingtest::boot0_of(0x164), nvturingtest::boot42_of(0x166), "BOOT_0 and BOOT_42 disagree"},
      {0xffffffffu, 0xffffffffu, "GPU does not answer (all-ones)"},
  };
  for (const Case& c : cases) {
    FakeNvTuringBoard board(0x164);
    board.bar0.poke(0x000000, c.boot0);
    board.bar0.poke(0x000a00, c.boot42);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), c.status) == 0);
    CHECK(instance.probe() == nullptr && instance.vram_bytes() == 0);
    CHECK(board.pci.command() == 0);
    CHECK(board.bar0.writes().empty());
    // Through the host: no instance is kept.
    Bound bound(board);
    CHECK(bind(board, bound) == nullptr && bound.host.count() == 0);
  }
}

void refusals() {
  {
    FakeNvTuringBoard board(0x172);
    board.set_gfw_done(false);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    const uint64_t start = board.time.now_us();
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "the GFW boot did not finish within 4 s (7.1)") == 0);
    CHECK(board.time.now_us() - start >= 4'000'000);
    CHECK(board.pci.command() == 0 && board.bar0.writes().empty());
  }
  {
    FakeNvTuringBoard board(0x180);
    board.set_gfw_done(false);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "the FSP did not finish the secure boot (7.1)") == 0);
  }
  {
    FakeNvTuringBoard board(0x164);
    board.bar0.poke(0x100ce0, 0);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "the VRAM size registers read nothing usable (5.5)") == 0);
    CHECK(board.pci.command() == 0);
  }
  {
    FakeNvTuringBoard board(0x164);
    // 4.4: an NVDEC (type 0x10) instance 7 is beyond TU10x's slots.
    board.bar0.poke(0x022700, 0x80000000u | (0x10u << 2) | 3u);
    board.bar0.poke(0x022704, (7u << 26) | 1u);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "the device information table names engines the chip cannot have (4.4)") == 0);
  }
  {
    FakeNvTuringBoard board(0x172);
    board.pci.bars_[3] = nvturingtest::FakeBar{};
    board.pci.reload_bars();
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: no BAR2") == 0);
  }
  {
    FakeNvTuringBoard board(0x172);
    board.pci.command_sticks_off = true;
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: memory decoding or bus mastering stays off") == 0);
  }
  {
    // BAR0 neither lent nor mappable.
    FakeNvTuringBoard board(0x172);
    driver::DriverServices services = board.services();
    services.register_spaces = nullptr;
    NvTuringInstance instance(driver::DriverBindContext{services, nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: BAR0 not mapped") == 0);
    CHECK(board.pci.command() == 0);
  }
  {
    FakeNvTuringBoard board(0x172);
    driver::DriverServices services = board.services();
    services.pci = nullptr;
    NvTuringInstance instance(driver::DriverBindContext{services, nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: no PCI bus") == 0);
  }
}

// GspRm.md 7.2 step 1 and 15: WPR2 left set by a previous driver on a booter chip.
void wpr2() {
  {
    FakeNvTuringBoard board(0x172);
    board.set_wpr2(0x12345);
    board.gfw_after_flr_us = 300'000;   // still booting when the 100 ms after the reset are over
    Bound bound(board);
    NvTuringInstance* instance = bind(board, bound);
    CHECK(instance != nullptr && instance->running());
    CHECK(instance && instance->function_resets() == 1);
    CHECK(board.pci.flr_count() == 1);
    CHECK(board.bar0.peek(0x1fa828) == 0);
    // The header came back: decoding on, BAR0 where it was.
    CHECK((board.pci.command() & 0x6) == 0x6 && board.pci.memory_bar(board.pci.info_.address, 0) == 0xf0000000u);
    // The GFW wait ran again after the reset: the progress register was read while it still said 0.
    bool saw_zero = false;
    for (const auto& a : board.bar0.accesses())
      if (!a.write && a.offset == 0x118234 && a.value == 0) saw_zero = true;
    CHECK(saw_zero);
    CHECK(board.pci.violations().empty());
  }
  {
    FakeNvTuringBoard board(0x164);
    board.set_wpr2(0x1);
    board.wpr2_survives_flr = true;
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "WPR2 is still set after the function level reset") == 0);
    CHECK(board.pci.flr_count() == 1 && (board.pci.command() & 0x6) == 0);
  }
  {
    FakeNvTuringBoard board(0x194);
    board.set_wpr2(0x1);
    board.pci.flr_capable = false;
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: no function level reset") == 0);
  }
  {
    FakeNvTuringBoard board(0x194);
    board.set_wpr2(0x1);
    board.gfw_after_flr_us = 5'000'000;   // the GFW boot does not finish after the reset
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "the GFW boot did not finish within 4 s (7.1)") == 0);
    CHECK(instance.function_resets() == 1);
  }
  {
    FakeNvTuringBoard board(0x194);
    board.set_wpr2(0x1);
    board.pci.flr_never_ready = true;
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!instance.start());
    CHECK(strcmp(instance.status(), "pci: the function did not come back from its reset") == 0);
  }
  {
    // Hopper boots through the FSP: WPR2 is not the booter's concern there.
    FakeNvTuringBoard board(0x180);
    board.set_wpr2(0x1);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(instance.start());
    CHECK(board.pci.flr_count() == 0);
  }
}

void suspend_resume() {
  {
    FakeNvTuringBoard board(0x172);
    Bound bound(board);
    NvTuringInstance* instance = bind(board, bound);
    CHECK(instance != nullptr);
    if (!instance) return;
    CHECK(bound.host.suspend_all() == 1);
    CHECK(!instance->running() && strcmp(instance->status(), "suspended") == 0 && instance->probe() == nullptr);
    CHECK(instance->shader_backend() == nullptr);   // the compiler is offered only while the instance runs
    CHECK((board.pci.command() & 0x6) == 0);
    CHECK(instance->suspend());   // twice: nothing
    CHECK(bound.host.resume_all() == 1);
    CHECK(instance->running() && instance->probe() != nullptr && instance->vram_bytes() == (uint64_t{8} << 30));
    CHECK(instance->shader_backend() != nullptr && strcmp(instance->shader_backend()->name(), "NVIDIA SM 8.x (Ampere)") == 0);
    CHECK(instance->resume());    // running: nothing
    // Suspend and resume do not use up message lines: the line of the first start is kept (the platform cannot take one back).
    const uint32_t lines_left = board.lines.message_lines_left;
    for (int round = 0; round < 5; ++round) {
      CHECK(bound.host.suspend_all() == 1);
      CHECK(bound.host.resume_all() == 1);
    }
    CHECK(board.lines.message_lines_left == lines_left);
    CHECK(board.lines.total_attached() == 0);
    // Another chip answers after a resume: refused and dropped by the host.
    CHECK(bound.host.suspend_all() == 1);
    board.bar0.poke(0x000000, nvturingtest::boot0_of(0x174));
    board.bar0.poke(0x000a00, nvturingtest::boot42_of(0x174));
    CHECK(bound.host.resume_all() == 0);
    CHECK(bound.host.instance(0) == nullptr);
  }
  {
    FakeNvTuringBoard board(0x162);
    NvTuringInstance instance(driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(instance.suspend());    // not started: nothing to do
    CHECK(instance.start());
    CHECK(instance.start());      // started: true without a second bring-up
    instance.stop();
    CHECK(strcmp(instance.status(), "stopped") == 0 && !instance.running() && instance.interrupts() == nullptr);
    CHECK(board.pci.command() == 0);
  }
}

struct Counter {
  int fast = 0, work = 0;
};
bool counter_fast(void* context, uint32_t) {
  ++static_cast<Counter*>(context)->fast;
  return true;
}
void counter_work(void* context, uint32_t) { ++static_cast<Counter*>(context)->work; }

void interrupt_path() {
  FakeNvTuringBoard board(0x172);
  Bound bound(board);
  NvTuringInstance* instance = bind(board, bound);
  CHECK(instance != nullptr);
  if (!instance) return;
  Counter counter;
  CHECK(instance->interrupts()->add(64, &counter_fast, &counter_work, &counter));
  board.raise_vector(64);
  for (int i = 0; i < 1000 && counter.work == 0; ++i) {
    instance->poll();
    if (counter.work == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(counter.fast == 1 && counter.work == 1);
  CHECK(board.bar0.peek(0xb81008) == 0);
  bound.host.stop_all();
  CHECK(board.enabled(2) == 0);   // stop disabled the registered vector
}

void out_of_memory() {
  FakeNvTuringBoard board(0x172);
  const uint64_t heap = board.arena.live_heap_allocations();
  board.arena.fail_after(0);
  {
    Bound bound(board);
    CHECK(bind(board, bound) == nullptr);
  }
  CHECK(board.arena.live_heap_allocations() == heap && board.pci.command() == 0);
  board.arena.fail_after(1000000);
  {
    Bound bound(board);
    CHECK(bind(board, bound) != nullptr);
  }
  CHECK(board.arena.live_heap_allocations() == heap);
}

}  // namespace

// Step 8 (7.4) with a firmware source that has no files: the GSP-RM boot is tried and refused, and the instance stays a probe whose
// status says why, with every buffer the attempt took given back. Booter chips first need FWSEC from the VBIOS, which this board's PROM
// window does not hold; the FSP chips (no VBIOS needed) get as far as the firmware files.
struct EmptyFirmware final : driver::IFirmwareSource {
  int reads = 0;
  bool read(StringView, ByteBuffer&) override {
    ++reads;
    return false;
  }
};

void gsp_refused() {
  struct Case {
    uint16_t chipset;
    const char* status;
    bool reads_files;
  };
  const Case cases[] = {
      {0x172, "identified; GSP-RM: no VBIOS image", false},
      {0x164, "identified; GSP-RM: no VBIOS image", false},
      {0x180, "identified; GSP-RM: no firmware", true},
  };
  for (const Case& c : cases) {
    FakeNvTuringBoard board(c.chipset);
    EmptyFirmware firmware;
    driver::DriverServices services = board.services();
    services.firmware = &firmware;
    {
      NvTuringInstance instance(driver::DriverBindContext{services, nullptr, board.pci.info_, 0});
      CHECK(instance.start());
      if (strcmp(instance.status(), c.status) != 0) printf("  chipset %#x: %s\n", c.chipset, instance.status());
      CHECK(instance.running() && strcmp(instance.status(), c.status) == 0 && instance.probe() != nullptr);
      CHECK(instance.gsp() == nullptr && !instance.gsp_running() && instance.function_resets() == 0);
      CHECK(instance.video_codec() == nullptr);   // NVDEC runs only through GSP-RM (13.1)
      CHECK((firmware.reads != 0) == c.reads_files);
      CHECK(board.arena.live_device_allocations() == 0);
      // Suspend and resume try the boot again (nothing was kept), and stop leaves nothing behind.
      CHECK(instance.suspend() && instance.resume() && strcmp(instance.status(), c.status) == 0);
      instance.stop();
    }
    CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0);
  }
}

int main() {
  registration();
  every_family();
  not_ours();
  refusals();
  wpr2();
  suspend_resume();
  interrupt_path();
  out_of_memory();
  gsp_refused();
  return nvturingtest::report("NvTuringInstanceTest");
}
