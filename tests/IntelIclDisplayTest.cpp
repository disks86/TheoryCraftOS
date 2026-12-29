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

// The Gen11 display wiring (docs/Hardware/Intel/Gen11IceLake.md 7.1 step 14, 12, 14.1; the display unit's DisplaySkylakeAndLater.md
// 7, 8, 9.5, 14.1) on a whole adapter (FakeIntelIclDisplayBoard.hpp): the instance starts the GT and then the display, which finds the
// PCH's ISA bridge, the OpRegion at ASLS and the VBT in its mailbox 4, lights the HDMI monitor with its plane on a 256 KiB aligned
// mappable GGTT range drawn through the aperture, and gives FBC its stolen memory; display interrupts reach the display through the
// GT's thread half; suspend and resume in order; DMC firmware; and the failures (no monitor, a headless part, no aperture mapping,
// switched off, out of memory at every allocation), each leaving the GT running and nothing allocated after the stop.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelDisplaySklDmcImage.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "FakeIntelIclDisplayBoard.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInstance.hpp"

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
namespace dsk = hardware::intel_display_skl;
using drivertest::FakeIntelIclBar0;
using drivertest::FakeIntelIclDisplayBoard;
using drivertest::FakeIntelIclPci;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;

namespace {

constexpr uint16_t kHdmiType = 0x60D2;
constexpr uint8_t kDvoHdmiB = 1, kPinB = 2;

std::vector<uint8_t> hdmi_vbt() {
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  return vbt.build();
}

// An Ice Lake adapter with the OpRegion, its VBT and an HDMI monitor on port B.
struct Adapter {
  FakeIntelIclDisplayBoard b;
  driver::DriverServices services;
  driver::DriverBindContext context;
  uint64_t heap = 0, device = 0;
  explicit Adapter(bool monitor = true, uint16_t id = 0x8A52) : b(id) {
    b.opregion_with_vbt(hdmi_vbt());
    if (monitor) b.display.plug(kPinB, drivertest::monitor_edid(true));
    heap = b.board.arena.live_heap_allocations();
    device = b.board.arena.live_device_allocations();
  }
  driver::DriverBindContext bind(drivertest::FakeInterruptLines* lines = nullptr) {
    services = b.services();
    services.interrupts = lines;
    context.services = services;
    context.pci_device = b.board.pci.info();
    return context;
  }
  bool leaked() const { return b.board.arena.live_heap_allocations() != heap || b.board.arena.live_device_allocations() != device; }
  uint64_t aperture() const { return b.board.pci.memory_bar(FakeIntelIclPci::kFunction, 2); }
  uint32_t surface() { return uint32_t(b.display.r.peek(dsk::IntelDisplaySklPlane::reg(dsk::IntelDisplaySklPlane::kSurf, 0, 0))); }
};

bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }

}  // namespace

// The start: GT, then the display on the monitor; the scan-out and what the CPU draws.
static void test_start(bool message) {
  Adapter a;
  drivertest::FakeInterruptLines lines;
  {
    IntelIclInstance icl(a.bind(message ? &lines : nullptr));
    if (message) icl.set_message_destination(0);
    CHECK(icl.start());
    CHECK(icl.gt() && icl.gt()->running());
    CHECK(icl.display_step() == IclDisplayStep::Running);
    CHECK(contains(icl.status(), "running") && !contains(icl.status(), "no display"));
    IntelIclDisplay* d = icl.display_unit();
    CHECK(d != nullptr);
    if (!d || !d->running()) return;
    // Identification, the PCH from the ISA bridge, the OpRegion and its mailbox 4 VBT.
    CHECK(d->identify_status() == dsk::IdentifyStatus::Ok && d->info().version == 11);
    CHECK(d->pch() == dsk::PchType::Icp);
    CHECK(d->opregion_found() && d->vbt_source() == IclVbtSource::OpRegionMailbox4);
    CHECK(!d->dmc_loaded());   // no firmware source answers
    // The upper interfaces.
    IGraphicsProcessingUnit* gpu = icl.display();
    CHECK(gpu != nullptr && gpu->width() == 1920 && gpu->height() == 1080);
    CHECK(icl.panel() == nullptr);   // HDMI: no panel
    // The scan-out: 256 KiB aligned, in the mappable range, bound to the buffer, the plane on it.
    const uint64_t ggtt = d->scanout_ggtt();
    CHECK(ggtt != 0 && (ggtt & (kScanoutAlignment - 1)) == 0 && ggtt + d->scanout_bytes() <= 256ull << 20);
    CHECK(d->scanout_bytes() == kDefaultScanoutBytes);
    CHECK(a.surface() == uint32_t(ggtt));
    CHECK(a.b.board.translate(ggtt) == reinterpret_cast<uint8_t*>(d->scanout_bus()));
    CHECK(a.b.board.translate(ggtt + d->scanout_bytes() - 4096) == reinterpret_cast<uint8_t*>(d->scanout_bus() + d->scanout_bytes() - 4096));
    // The CPU's view is the aperture at that address, write-combined.
    CHECK(!a.b.mapped.empty() && a.b.mapped.back().first == a.aperture() + ggtt && a.b.mapped.back().second == d->scanout_bytes());
    CHECK(d->scanout_write_combined() && !a.b.combined.empty());
    // Drawing lands in the memory the plane scans.
    if (gpu) {
      gpu->fill_rect(0, 0, 2, 1, 0x00123456);
      gpu->present();
      const uint32_t* pixels = a.b.board.translate32(ggtt);
      CHECK(pixels && pixels[0] == 0x00123456 && pixels[1] == 0x00123456 && pixels[2] == 0);
    }
    // FBC's compressed buffer from stolen memory (9.5 of the display document).
    CHECK(d->stolen_blocks() >= 1);
    if (message) CHECK(lines.total_attached() == 1);   // one line: the GT's, which also carries the display
  }
  CHECK(!a.leaked());
  CHECK(lines.total_attached() == 0);
}

// A hot-plug interrupt (the south IIR through DISPLAY_INT_CTL and the master's display bit) reaches the display through the GT's
// thread half; the GT bits the display's routine read on the way are handed back to the GT.
static void test_interrupts() {
  Adapter a;
  IntelIclInstance icl(a.bind());
  CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
  IntelIclDisplay* d = icl.display_unit();
  if (!d || !d->running()) return;
  const uint32_t before = icl.gt()->display_services();
  a.b.display.r.poke_bits(FakeIntelIclBar0::kShotplugDdi, 0x10u);   // port B's long pulse
  a.b.display.r.poke(FakeIntelIclBar0::kSdeIir, 1u << 17);
  icl.poll();
  CHECK(icl.gt()->display_services() > before);
  CHECK(a.b.display.r.peek(FakeIntelIclBar0::kSdeIir) == 0);   // read and cleared by the display
  CHECK(d->deferred_gt_interrupts() >= 1);                    // the master level went back to the GT
  CHECK((a.b.board.gt.regs().peek(0x190010) & (1u << 31)) != 0);   // the master enable is back on
  // The monitor is still reported (it stayed plugged).
  ConnectorInfo info;
  CHECK(d->device()->connector_info(0, &info) && info.connected);
  // A service request by itself (the display asked for one: hot-plug work, polling) also runs the display's thread half.
  const uint32_t requested = icl.gt()->display_services();
  icl.gt()->request_display_service();
  icl.poll();
  CHECK(icl.gt()->display_services() == requested + 1);
}

static void test_suspend_resume() {
  Adapter a;
  {
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
    const uint32_t surface = a.surface();
    CHECK(icl.suspend());
    CHECK(contains(icl.status(), "suspended") && !contains(icl.status(), "did not answer"));
    a.b.display.r.poke(dsk::IntelDisplaySklPlane::reg(dsk::IntelDisplaySklPlane::kSurf, 0, 0), 0);   // the power went
    CHECK(icl.resume());
    CHECK(icl.display_step() == IclDisplayStep::Running && icl.display() != nullptr);
    CHECK(a.surface() == surface);   // the plane back on the same scan-out
    CHECK(contains(icl.status(), "running") && !contains(icl.status(), "no display"));
  }
  CHECK(!a.leaked());
}

// DMC firmware through the firmware source (8 of the display document; the file name of the Gen11 parts).
static void test_dmc() {
  Adapter a;
  drivertest::FakeDmcPackage pkg;
  drivertest::FakeDmcProgram program;
  program.start = 0x80000;
  program.mmio_address = {0x8F074};
  program.mmio_data = {0x1};
  pkg.programs.push_back(program);
  pkg.entries = {{0, '*', '*', 0}};
  a.b.dmc_image(pkg.build());
  {
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
    CHECK(icl.display_unit() && icl.display_unit()->dmc_loaded());
  }
  CHECK(!a.leaked());
}

// Starts where the display does not come up: the GT runs on, status() says why, nothing of the display is left.
static void test_failures() {
  {   // No monitor.
    Adapter a(false);
    {
      IntelIclInstance icl(a.bind());
      CHECK(icl.start() && icl.gt()->running());
      CHECK(icl.display_step() == IclDisplayStep::Initialize && icl.display() == nullptr && icl.panel() == nullptr);
      CHECK(icl.display_unit() && icl.display_unit()->device_error() == dsk::SklDisplayError::NoDisplay);
      CHECK(contains(icl.status(), "running") && contains(icl.status(), "; no display: nothing shown"));
      CHECK(icl.display_unit()->scanout_ggtt() == 0 && icl.display_unit()->stolen_blocks() == 0);
    }
    CHECK(!a.leaked());
  }
  {   // A headless SKU (OpRegion 2.3, PCON bit 13): the display is not touched.
    Adapter a;
    a.b.opregion.set_version(2, 3);
    a.b.opregion.memory.put32(0x60, 1u << 13);   // header PCON
    {
      IntelIclInstance icl(a.bind());
      CHECK(icl.start() && icl.gt()->running());
      CHECK(icl.display_step() == IclDisplayStep::Headless && contains(icl.status(), "headless"));
      CHECK(!a.b.bar0.display_phase());   // nothing of the display engine was written or read
    }
    CHECK(!a.leaked());
  }
  {   // The aperture cannot be mapped: no scan-out, the GGTT range given back.
    Adapter a;
    a.b.refuse_map = true;
    {
      IntelIclInstance icl(a.bind());
      CHECK(icl.start() && icl.gt()->running());
      CHECK(icl.display_step() == IclDisplayStep::Initialize);
      CHECK(icl.display_unit() && icl.display_unit()->device_error() == dsk::SklDisplayError::NoScanout);
    }
    CHECK(!a.leaked());
  }
  {   // No register mapper at all.
    Adapter a;
    a.b.map_aperture = false;
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Initialize);
  }
  {   // Write-combining refused: the uncached view is used.
    Adapter a;
    a.b.combine_ok = false;
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
    CHECK(icl.display_unit() && !icl.display_unit()->scanout_write_combined());
  }
  {   // Switched off.
    Adapter a;
    IntelIclInstance icl(a.bind());
    icl.display_options().enabled = false;
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Disabled);
    CHECK(contains(icl.status(), "running") && !contains(icl.status(), "no display"));
    CHECK(!a.b.bar0.display_phase());
  }
  {   // No OpRegion: the VBT defaults (8.6.6) still find the monitor on port B.
    Adapter a;
    a.b.board.pci.set(0xFC, 0);
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
    CHECK(icl.display_unit() && !icl.display_unit()->opregion_found() && icl.display_unit()->vbt_source() == IclVbtSource::None);
  }
  {   // A broken VBT in mailbox 4: not handed on.
    Adapter a;
    a.b.opregion_with_vbt(std::vector<uint8_t>(64, 0x55));
    IntelIclInstance icl(a.bind());
    CHECK(icl.start() && icl.display_step() == IclDisplayStep::Running);
    CHECK(icl.display_unit() && icl.display_unit()->opregion_found() && icl.display_unit()->vbt_source() == IclVbtSource::None);
  }
}

// Every allocation of the start failing in turn: the start of the GT or of the display fails cleanly and nothing is left.
static void test_out_of_memory() {
  uint32_t display_failures = 0;
  for (uint32_t n = 0; n < 400; ++n) {
    Adapter a;
    bool done = false;
    {
      IntelIclInstance icl(a.bind());
      a.b.board.arena.fail_after(n);
      const bool started = icl.start();
      a.b.board.arena.clear_failures();
      if (started) {
        CHECK(icl.gt()->running());
        display_failures += icl.display_step() != IclDisplayStep::Running;
        done = icl.display_step() == IclDisplayStep::Running;
      }
    }
    CHECK(!a.leaked());
    if (done) break;
  }
  CHECK(display_failures >= 1);   // some of them hit the display alone
}

int main() {
  test_start(false);
  test_start(true);
  test_interrupts();
  test_suspend_resume();
  test_dmc();
  test_failures();
  test_out_of_memory();
  if (g_failed) {
    printf("IntelIclDisplayTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelIclDisplayTest: all passed\n");
  return 0;
}
