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

// The display of a Gen9 GPU through the driver instance (docs/Hardware/Intel/Gen9Skylake.md 12, 14; status file K1): the DisplaySkylakeAndLater
// unit's device at display version 9 on a Skylake board (tests/FakeIntelSklDisplayBoard.hpp), the scan-out in the GGTT and the aperture,
// FBC's stolen memory, the shared master register through the GT's interrupt thread half, suspend/resume, a GT reset that leaves the
// display alone, the DMC file, and every way the display can fail to come up while the GT runs on.
#include <stdio.h>
#include <string.h>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklDmcImage.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "FakeIntelSklDisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

using namespace hardware;
using namespace hardware::intel_skl;
namespace dsk = hardware::intel_display_skl;
using drivertest::FakeIntelSklBar0;
using drivertest::FakeIntelSklDisplayBoard;
using drivertest::FakeIntelSklPci;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;

namespace {

constexpr uint16_t kHdmiType = 0x60D2;
constexpr uint8_t kDvoHdmiB = 1;
constexpr uint8_t kPinDpb = 5;   // GMBUS pin of port B on Sunrise Point

std::vector<uint8_t> hdmi_vbt() {
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(kPinDpb));
  return vbt.build();
}

// A Skylake GT2 adapter with the OpRegion, its VBT and an HDMI monitor on port B.
struct Adapter {
  FakeIntelSklDisplayBoard b;
  uint64_t heap = 0, device = 0;
  explicit Adapter(bool monitor = true, uint16_t id = 0x1916) : b(id) {
    b.opregion_with_vbt(hdmi_vbt());
    if (monitor) b.display.plug(kPinDpb, drivertest::monitor_edid(true));
    heap = b.board.arena().live_heap_allocations();
    device = b.board.arena().live_device_allocations();
  }
  bool leaked() {
    return b.board.arena().live_heap_allocations() != heap || b.board.arena().live_device_allocations() != device;
  }
  uint32_t surface() { return uint32_t(b.display.r.peek(dsk::IntelDisplaySklPlane::reg(dsk::IntelDisplaySklPlane::kSurf, 0, 0))); }
  uint32_t master() { return uint32_t(b.bar0.read(FakeIntelSklBar0::kMaster, 4)); }
};

void shorten(IntelSklInstance& skl) {
  skl.display_options().virtual_machine = 0;   // the host's CPUID must not decide the PCH
}

bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }

// The GT's interrupt thread half runs in its own thread in host tests: wait (up to two seconds) until `done` holds.
template <typename F>
bool settle(F done) {
  for (int i = 0; i < 2000; ++i) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return done();
}

}  // namespace

// The start: GT, then the display on the monitor; the scan-out and what the CPU draws.
static void test_start(bool message) {
  Adapter a;
  {
    IntelSklInstance skl(a.b.context(message));
    shorten(skl);
    if (message) skl.set_message_destination(0);
    CHECK(skl.start());
    CHECK(skl.gt() && skl.gt()->running());
    CHECK(skl.display_step() == SklDisplayStep::Running);
    CHECK(contains(skl.status(), "running") && !contains(skl.status(), "no display"));
    IntelSklDisplay* d = skl.display_unit();
    CHECK(d != nullptr);
    if (!d || !d->running()) {
      if (d) printf("  display error %u\n", unsigned(d->device_error()));
      return;
    }
    // Identification (version 9), the PCH from the ISA bridge, the OpRegion and its mailbox 4 VBT.
    CHECK(d->identify_status() == dsk::IdentifyStatus::Ok && d->info().version == 9);
    CHECK(d->pch() == dsk::PchType::Spt);
    CHECK(d->opregion_found() && d->vbt_source() == SklVbtSource::OpRegionMailbox4);
    CHECK(!d->dmc_loaded());   // no firmware source answers
    // The upper interfaces.
    IGraphicsProcessingUnit* gpu = skl.display();
    CHECK(gpu != nullptr && gpu->width() == 1920 && gpu->height() == 1080);
    CHECK(skl.panel() == nullptr);   // HDMI: no panel
    // The scan-out: 256 KiB aligned, inside the 256 MiB aperture, bound to the buffer, the plane on it.
    const uint64_t ggtt = d->scanout_ggtt();
    CHECK(ggtt != 0 && (ggtt & (kScanoutAlignment - 1)) == 0 && ggtt + d->scanout_bytes() <= FakeIntelSklPci::kBar2Bytes);
    CHECK(d->scanout_bytes() == kDefaultScanoutBytes);
    CHECK(a.surface() == uint32_t(ggtt));
    CHECK(a.b.translate(ggtt) == reinterpret_cast<uint8_t*>(d->scanout_bus()));
    CHECK(a.b.translate(ggtt + d->scanout_bytes() - 4096) == reinterpret_cast<uint8_t*>(d->scanout_bus() + d->scanout_bytes() - 4096));
    // 9.3: a GGTT entry carries no cache bits (accesses through the GGTT always use PAT entry 0): the entry is the page and the valid bit.
    const uint64_t entry = a.b.board.bar0().peek(0x800000 + (ggtt / 4096) * 8);
    CHECK(entry == (d->scanout_bus() | 1u));
    // The CPU's view is the aperture at that address, write-combined.
    CHECK(!a.b.mapped.empty() && a.b.mapped.back().first == FakeIntelSklPci::kBar2Base + ggtt &&
          a.b.mapped.back().second == d->scanout_bytes());
    CHECK(d->scanout_write_combined() && !a.b.combined.empty());
    // Drawing lands in the memory the plane scans.
    if (gpu) {
      gpu->fill_rect(0, 0, 2, 1, 0x00123456);
      gpu->present();
      const uint32_t* pixels = a.b.translate32(ggtt);
      CHECK(pixels && pixels[0] == 0x00123456 && pixels[1] == 0x00123456 && pixels[2] == 0);
    }
    if (message) CHECK(a.b.board.lines().total_attached() == 1);   // one line: the GT's, which also carries the display
  }
  CHECK(!a.leaked());
  CHECK(a.b.board.lines().total_attached() == 0);
}

// A hot-plug interrupt (SDEIIR through the master's PCH bit) reaches the display through the GT's thread half; the GT bits the display's
// routine read on the way are handed back to the GT and serviced there; the master is enabled again by the display's routine.
static void test_interrupts() {
  Adapter a;
  IntelSklInstance skl(a.b.context());
  shorten(skl);
  CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
  IntelSklDisplay* d = skl.display_unit();
  IntelSklInterrupts* irq = skl.gt() ? skl.gt()->interrupts() : nullptr;
  if (!d || !d->running() || !irq) return;
  CHECK(irq->display_linked());
  const uint64_t services = irq->display_services(), routines = irq->display_interrupts();
  // A south display event and a render engine user interrupt at once.
  a.b.display.r.poke_bits(FakeIntelSklBar0::kHotplug, 0x0200u);   // port B's long pulse
  a.b.display.r.poke(FakeIntelSklBar0::kSdeIir, 1u << 21);
  a.b.board.gt().raise_gt(0, 1u << 0);
  CHECK((a.master() & ((1u << 23) | 1u)) == ((1u << 23) | 1u));
  skl.gt()->poll();
  CHECK(settle([&] { return irq->display_services() > services && a.b.board.bar0().peek(0x44308) == 0; }));
  CHECK(irq->display_interrupts() == routines + 1);
  CHECK(a.b.display.r.peek(FakeIntelSklBar0::kSdeIir) == 0);        // read and cleared by the display
  CHECK(a.b.board.bar0().peek(0x44308) == 0);                       // the GT's bank 0 cleared by the GT
  CHECK((a.master() & (1u << 31)) != 0);                            // the master enable is back on
  CHECK(irq->not_ours() == 0);
  // The GT bits the display's routine saw (the user interrupt still pending when it read the master) went back to the GT.
  a.b.board.gt().raise_gt(0, 1u << 0);
  a.b.display.r.poke(FakeIntelSklBar0::kMiscIir, 1u << 0);
  skl.gt()->poll();
  CHECK(settle([&] { return a.b.display.r.peek(FakeIntelSklBar0::kMiscIir) == 0 && a.b.board.bar0().peek(0x44308) == 0; }));
  CHECK(a.b.board.bar0().peek(0x44308) == 0);
  // The monitor is still reported.
  ConnectorInfo info;
  CHECK(d->device()->connector_info(0, &info) && info.connected);
  // A service request by itself (the display asked for one) runs the display's thread half without touching the master.
  const uint64_t requested = irq->display_services();
  const size_t master_writes = a.b.board.bar0().writes_to(FakeIntelSklBar0::kMaster).size();
  skl.gt()->request_display_service();   // (the thread half runs it: no poll, which would read the master itself)
  CHECK(irq->threaded());
  CHECK(settle([&] { return irq->display_services() == requested + 1; }));
  CHECK(a.b.board.bar0().writes_to(FakeIntelSklBar0::kMaster).size() == master_writes);
  // Nothing pending: not ours, the master on again.
  const uint64_t not_ours = irq->not_ours();
  skl.gt()->poll();
  CHECK(irq->not_ours() == not_ours + 1 && (a.master() & (1u << 31)) != 0);
  // A display group bit while the display is not linked is not taken (nothing enabled it): the master goes on again at once.
  irq->set_display(nullptr);
  a.b.display.r.poke(FakeIntelSklBar0::kSdeIir, 1u << 21);
  const uint64_t taken = irq->interrupts();
  skl.gt()->poll();
  CHECK(irq->interrupts() == taken && irq->not_ours() == not_ours + 2 && (a.master() & (1u << 31)) != 0);
  CHECK(a.b.display.r.peek(FakeIntelSklBar0::kSdeIir) == (1u << 21));
}

static void test_suspend_resume() {
  Adapter a;
  {
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
    const uint32_t surface = a.surface();
    CHECK(skl.suspend());
    CHECK(contains(skl.status(), "suspended") && !contains(skl.status(), "did not answer"));
    a.b.display.r.poke(dsk::IntelDisplaySklPlane::reg(dsk::IntelDisplaySklPlane::kSurf, 0, 0), 0);   // the power went
    CHECK(skl.resume());
    CHECK(skl.display_step() == SklDisplayStep::Running && skl.display() != nullptr);
    CHECK(a.surface() == surface);   // the plane back on the same scan-out
    CHECK(contains(skl.status(), "running") && !contains(skl.status(), "no display"));
    CHECK(skl.gt()->interrupts()->display_linked());   // the link survived the interrupts' uninstall and install
  }
  CHECK(!a.leaked());
}

// 12: "A GT reset does not disturb the display on Gen9": the plane stays on its surface, nothing of the display is written by the
// reset, and the display's interrupts still arrive afterwards.
static void test_gt_reset() {
  Adapter a;
  IntelSklInstance skl(a.b.context());
  shorten(skl);
  CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
  if (!skl.display_unit() || !skl.gt()) return;
  const uint32_t surface = a.surface();
  a.b.display.r.clear_log();
  CHECK(skl.gt()->reset_gt() == intel_mem::MemStatus::Ok);
  // (The PCODE mailbox at 0x138124 is the display model's by then, assumption 1 of the board: the ring frequency table goes there.)
  size_t display_writes = 0;
  for (const auto& w : a.b.display.r.writes()) display_writes += w.offset < 0x138000;
  CHECK(display_writes == 0);
  CHECK(a.surface() == surface && skl.display() != nullptr);
  const uint64_t services = skl.gt()->interrupts()->display_services();
  a.b.display.r.poke(FakeIntelSklBar0::kSdeIir, 1u << 21);
  skl.gt()->poll();
  CHECK(settle([&] { return skl.gt()->interrupts()->display_services() > services; }));
  CHECK(settle([&] { return a.b.display.r.peek(FakeIntelSklBar0::kSdeIir) == 0; }));
}

// The DMC file the display unit names for the platform, through the firmware source.
static void test_dmc() {
  dsk::DmcFile file;
  {
    Adapter probe;
    IntelSklInstance skl(probe.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_unit());
    if (!skl.display_unit()) return;
    file = dsk::dmc_file(skl.display_unit()->info());
  }
  CHECK(!file.name.empty());
  std::string name(file.name.data(), file.name.size());
  Adapter a;
  drivertest::FakeDmcPackage pkg;
  drivertest::FakeDmcProgram program;
  program.start = 0x80000;
  program.mmio_address = {0x8F074};
  program.mmio_data = {0x1};
  pkg.programs.push_back(program);
  pkg.entries = {{0, '*', '*', 0}};
  a.b.dmc_image(name.c_str(), pkg.build());
  {
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
    CHECK(skl.display_unit() && skl.display_unit()->dmc_loaded());
  }
  CHECK(!a.leaked());
}

// Starts where the display does not come up: the GT runs on, status() says so, nothing of the display is left.
static void test_failures() {
  {   // No monitor.
    Adapter a(false);
    {
      IntelSklInstance skl(a.b.context());
      shorten(skl);
      CHECK(skl.start() && skl.gt()->running());
      CHECK(skl.display_step() == SklDisplayStep::Initialize && skl.display() == nullptr && skl.panel() == nullptr);
      CHECK(skl.display_unit() && skl.display_unit()->device_error() == dsk::SklDisplayError::NoDisplay);
      CHECK(skl.display_unit()->scanout_ggtt() == 0 && skl.display_unit()->stolen_blocks() == 0);   // nothing kept
      CHECK(contains(skl.status(), "no display"));
      CHECK(!skl.gt()->interrupts()->display_linked());
      CHECK(skl.probe() != nullptr);          // the GT is still offered
    }
    CHECK(!a.leaked());
  }
  {   // A headless SKU (OpRegion 2.3, PCON bit 13): the display is not touched.
    Adapter a;
    a.b.opregion.set_version(2, 3);
    a.b.opregion.memory.put32(0x60, 1u << 13);   // header PCON
    {
      IntelSklInstance skl(a.b.context());
      shorten(skl);
      CHECK(skl.start() && skl.gt()->running());
      CHECK(skl.display_step() == SklDisplayStep::Headless && skl.display() == nullptr);
      CHECK(!a.b.bar0.display_touched());   // nothing of the display engine was written or read
    }
    CHECK(!a.leaked());
  }
  {   // The aperture cannot be mapped: no scan-out, the GGTT range given back.
    Adapter a;
    a.b.refuse_map = true;
    {
      IntelSklInstance skl(a.b.context());
      shorten(skl);
      CHECK(skl.start() && skl.gt()->running());
      CHECK(skl.display_step() == SklDisplayStep::Initialize);
      CHECK(skl.display_unit() && skl.display_unit()->device_error() == dsk::SklDisplayError::NoScanout);
      CHECK(skl.display_unit()->scanout_ggtt() == 0);
    }
    CHECK(!a.leaked());
  }
  {   // No register mapper at all.
    Adapter a;
    a.b.map_aperture = false;
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Initialize);
  }
  {   // A scan-out larger than the aperture.
    Adapter a;
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    skl.display_options().scanout_bytes = FakeIntelSklPci::kBar2Bytes + 4096;
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Initialize);
  }
  {   // Write-combining refused: the uncached view is used.
    Adapter a;
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    a.b.combine_ok = false;
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
    CHECK(skl.display_unit() && !skl.display_unit()->scanout_write_combined());
  }
  {   // Switched off.
    Adapter a;
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    skl.display_options().enabled = false;
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Disabled);
    CHECK(contains(skl.status(), "no display"));
    CHECK(!a.b.bar0.display_touched());
  }
  {   // No OpRegion: the VBT defaults (8.6.6 of the display document) still find the monitor on port B.
    Adapter a;
    a.b.board.pci().set32(0xFC, 0);
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
    CHECK(skl.display_unit() && !skl.display_unit()->opregion_found() && skl.display_unit()->vbt_source() == SklVbtSource::None);
  }
  {   // A broken VBT in mailbox 4: not handed on.
    Adapter a;
    a.b.opregion_with_vbt(std::vector<uint8_t>(64, 0x55));
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.display_step() == SklDisplayStep::Running);
    CHECK(skl.display_unit() && skl.display_unit()->opregion_found() && skl.display_unit()->vbt_source() == SklVbtSource::None);
  }
}

// Every allocation of the start failing in turn: the start of the GT or of the display fails cleanly and nothing is left.
static void test_out_of_memory() {
  uint32_t display_failures = 0;
  bool done = false;
  for (uint32_t n = 0; n < 2000 && !done; ++n) {
    Adapter a;
    {
      IntelSklInstance skl(a.b.context());
      shorten(skl);
      a.b.board.arena().fail_after(n);
      const bool started = skl.start();
      a.b.board.arena().clear_failures();
      if (started) {
        CHECK(skl.gt()->running());
        display_failures += skl.display_step() != SklDisplayStep::Running;
        done = skl.display_step() == SklDisplayStep::Running;
        CHECK(skl.display_step() == SklDisplayStep::Running || skl.display() == nullptr);
      }
    }
    CHECK(!a.leaked());
  }
  CHECK(done);
  CHECK(display_failures >= 1);   // some of them hit the display alone
}

// The LP parts: Broxton is display version 9, Gemini Lake 10 (DisplaySkylakeAndLater 1.2); both pass the version check of the unit (this
// board models a Skylake-class display, not the Broxton PHYs, so whether a picture comes up is not asked here). A part whose version is
// not its platform's would be refused (step Identify): the check is display_version_of().
static void test_lp_parts() {
  struct Part {
    uint16_t id;
    uint8_t version;
  };
  for (const Part part : {Part{0x5A84, 9}, Part{0x3185, 10}}) {
    Adapter a(true, part.id);
    IntelSklInstance skl(a.b.context());
    shorten(skl);
    CHECK(skl.start() && skl.gt()->running());
    CHECK(skl.display_step() != SklDisplayStep::Identify && skl.display_unit() != nullptr);
    if (!skl.display_unit()) continue;
    CHECK(skl.display_unit()->identify_status() == dsk::IdentifyStatus::Ok && skl.display_unit()->info().version == part.version);
    CHECK(display_version_of(skl.gt()->identity()) == part.version);
    CHECK(skl.display_unit()->pch() == dsk::PchType::None);   // no south display on Broxton and Gemini Lake
  }
}

int main() {
  test_start(false);
  test_start(true);
  test_interrupts();
  test_suspend_resume();
  test_gt_reset();
  test_dmc();
  test_lp_parts();
  test_failures();
  test_out_of_memory();
  if (g_failed) {
    printf("IntelSklDisplayTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelSklDisplayTest: all passed\n");
  return 0;
}
