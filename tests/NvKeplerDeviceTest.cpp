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

// The whole device bring-up of NvKeplerDevice (docs/Hardware/Nvidia/NVE0Kepler.md 7, 18) on one board model: BAR0 as a register model
// with the identification, PTOP, PBDMA, FB, LTC, PGRAPH, fuse and sensor registers a GK104/GK110/GK208 board shows, VRAM with its
// PRAMIN/BAR1/BAR2 windows (FakeNvKeplerVram) and FECS/GPCCS with NVIDIA's firmware (FakeNvKeplerFecs). Checked: the order of the big
// steps, the VRAM layout (instance heap at the top, tag RAM below it), the name and the temperature, PGRAPH with and without the
// context firmware, a PMC interrupt serviced by poll(), stop() and every failure (not posted, dead device, BAR2 too small, FECS
// refusing, heap allocation failing at every index) leaving PMC_ENABLE as it was, both leaves disarmed and nothing allocated.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kPmcBefore = 0x0000110f;   // what the firmware left in PMC_ENABLE

std::vector<uint8_t> image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 5 + seed);
  return out;
}

struct Board {
  explicit Board(uint16_t chipset, uint32_t boot0_low = 0xa1)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB), fecs(bar0, vram, chip.mc_unk260),
        code(image(0x800, 1)), data(image(0x200, 2)) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | boot0_low);
    bar0.poke(0x101000, 0x00400000);                     // 27 MHz crystal
    bar0.poke(0x02240c, 0x2);                            // posted
    bar0.define(0x6013d4).width(1);                      // VGA CRTC index and data (the posted test's fall-back, 7.2)
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x000200, kPmcBefore);
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    // 128 MiB: two FBPs of one FBPA each, 64 MiB apiece; two LTCs of two slices.
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0);
    bar0.poke(0x11020c, 64);
    bar0.poke(0x11120c, 64);
    bar0.poke(0x17e8dc, 0x20000000);
    // PGRAPH: two GPCs of two TPCs (GK110: two PPCs).
    const bool two = chip.ppc_per_gpc == 2;
    bar0.poke(0x409604, (2u << 16) | 2u);
    for (uint32_t g = 0; g < 2; ++g) {
      bar0.poke(0x500000 + g * 0x8000 + 0x2608, 2);
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, two ? 0x1 : 0x3);
      if (two) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, 0x2);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    // The sensor: calibrated (fuse 0x1a8 = 1 through the window at 0x021100), 47 degrees.
    bar0.poke(0x021100 + 0x1a8, 1);
    bar0.poke(0x020400, 47);
    vram.bar2_bytes = 16 * kMiB;
    prefixed = std::string("nouveau/") + chip.firmware_prefix + "_fuc409c";
    images[0] = {::StringView(prefixed.c_str()), ConstByteView(code.data(), code.size())};
    images[1] = {"nouveau/fuc409d", ConstByteView(data.data(), data.size())};
    images[2] = {"nouveau/fuc41ac", ConstByteView(code.data(), code.size())};
    images[3] = {"nouveau/fuc41ad", ConstByteView(data.data(), data.size())};
  }
  NvKeplerDeviceConfig config(hardware::driver::IFirmwareSource* source) {
    NvKeplerDeviceConfig c;
    c.allocator = &arena;
    c.bar0 = &bar0;
    c.time = &time;
    c.windows = &vram;
    c.firmware = source;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    c.pci_device = 0x1180;
    return c;
  }
  // Nothing of the device left: PMC as the firmware left it, both leaves disarmed, no memory.
  void untouched(uint64_t heap_before) {
    CHECK(bar0.peek(0x000200) == kPmcBefore);
    CHECK(bar0.peek(0x000140) == 0 && bar0.peek(0x000144) == 0);
    CHECK(arena.live_heap_allocations() == heap_before);
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  std::vector<uint8_t> code, data;
  std::string prefixed;
  MemoryFirmwareSource::Image images[4];
};

void full_start(uint16_t chipset, uint16_t device, const char* name) {
  Board b(chipset);
  const uint64_t heap = b.arena.live_heap_allocations();
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 4));
  NvKeplerDeviceConfig c = b.config(&source);
  c.pci_device = device;
  NvKeplerDevice dev(c);
  CHECK(std::string(dev.status()) == "not started" && std::string(dev.name()) == "NVIDIA Kepler GPU");
  const NvKeplerStatus s = dev.start();
  if (s != NvKeplerStatus::Ok) printf("  start: %s (%s)\n", nv_kepler_status_name(s), dev.status());
  CHECK(s == NvKeplerStatus::Ok && dev.running() && dev.graphics_contexts());
  CHECK(std::string(dev.status()) == "running");
  if (std::string(dev.status()) != "running") {
    printf("  status: %s\n", dev.status());
    for (const std::string& v : b.fecs.violations) printf("  fecs: %s\n", v.c_str());
  }
  CHECK(std::string(dev.name()) == name);
  CHECK(dev.chip().chipset == chipset && dev.vram_bytes() == 128 * kMiB);
  CHECK(dev.temperature_millicelsius() == 47000);
  // The layout: the 16 MiB instance heap at the top of the first heap (1 MiB aligned), the tag RAM right below it.
  CHECK(dev.instance_heap() == ((dev.vram().heaps[0].end() - 16 * kMiB) & ~(kMiB - 1)));
  CHECK(dev.tag_ram() < dev.instance_heap() && dev.instance_heap() - dev.tag_ram() < 0x30000);
  CHECK(b.bar0.peek(0x001700) == (dev.instance_heap() >> 16));
  // The big steps in order: endianness/identity, PRIV ring, MC enable, PTIMER, FB flush page, LTC, BAR2, PFIFO, PGRAPH, FECS start.
  const auto all = b.bar0.writes();
  auto first = [&](uint64_t offset) {
    for (uint64_t i = 0; i < all.size(); ++i)
      if (all[i].offset == offset) return i;
    return all.size();
  };
  const uint64_t order[] = {first(0x122318), first(0x000200), first(0x009200), first(0x100c10), first(0x17e8d8), first(0x001714),
                            first(0x002254), first(0x400500), first(0x409100), first(0x020008)};
  for (uint64_t i = 1; i < sizeof(order) / sizeof(order[0]); ++i) {
    if (!(order[i - 1] < order[i])) printf("  order: step %llu (%llu) not before step %llu (%llu)\n", (unsigned long long)i - 1,
                                         (unsigned long long)order[i - 1], (unsigned long long)i, (unsigned long long)order[i]);
    CHECK(order[i - 1] < order[i]);
  }
  CHECK(b.fecs.saves == 1 && b.fecs.violations.empty());
  // 15.5 steps 2-4: ELCG on every engine PTOP lists (GR 0x00, CE0 0x10, CE1 0x14, CE2 0x1c), after PGRAPH; idle filters 0x1000.
  for (const uint32_t offset : {0x020200u, 0x020210u, 0x020214u, 0x02021cu}) CHECK((b.bar0.peek(offset) & 0xffff) == 0x4545);
  CHECK(b.bar0.writes_to(0x020288) == (std::vector<uint64_t>{0x1000}) && b.bar0.writes_to(0x02028c) == (std::vector<uint64_t>{0x1000}));
  CHECK(first(0x400500) < first(0x020288));

  // A PTIMER alarm through the PMC dispatch.
  const uint32_t timer_bit = nvk_pmc_sources(dev.engines(), nvk_pmc_unit_bit(NvKeplerPmcUnit::Ptimer));
  CHECK(timer_bit != 0 && (b.bar0.peek(0x000640) & timer_bit) == timer_bit);
  b.bar0.poke(0x000100, timer_bit);
  b.bar0.poke(0x009100, 1);
  b.bar0.poke(0x009140, 1);
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  CHECK(dev.counters().passes == 1 && dev.counters().by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] == 1);
  CHECK(!b.bar0.writes_to(0x009100).empty() && b.bar0.writes_to(0x009100).back() == 1);
  CHECK(b.bar0.peek(0x000140) == 1);   // re-armed
  b.bar0.poke(0x000100, 0);
  CHECK(dev.start() == NvKeplerStatus::BadState);

  dev.stop();
  CHECK(!dev.running() && std::string(dev.status()) == "stopped" && dev.temperature_millicelsius() == -1);
  // 15.8 step 5: ELCG back to RUN (bits 7:0 = 0x54) before the leaves are disarmed.
  for (const uint32_t offset : {0x020200u, 0x020210u, 0x020214u, 0x02021cu}) CHECK((b.bar0.peek(offset) & 0xffff) == 0x4554);
  {
    const auto after = b.bar0.writes();
    uint64_t last_elcg = 0, last_disarm = 0;
    for (uint64_t i = 0; i < after.size(); ++i) {
      if (after[i].offset == 0x020200) last_elcg = i;
      if (after[i].offset == 0x000140 && after[i].value == 0) last_disarm = i;
    }
    CHECK(last_elcg < last_disarm);
  }
  CHECK(dev.poll() == NvKeplerStatus::BadState);
  b.untouched(heap);
  // And again from the start.
  CHECK(dev.start() == NvKeplerStatus::Ok && dev.graphics_contexts());
  dev.stop();
  b.untouched(heap);
}

void without_contexts() {
  {
    // Clock gating off: neither BLCG nor ELCG is written.
    Board b(0xe4);
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.clock_gating = false;
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::Ok);
    CHECK(b.bar0.writes_to(0x020200).empty() && b.bar0.writes_to(0x020288).empty());
    dev.stop();
    CHECK(b.bar0.writes_to(0x020200).empty());
  }
  {
    Board b(0xe4);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Ok && !dev.graphics_contexts());
    CHECK(std::string(dev.status()) == "running, PGRAPH without contexts: no firmware source");
    CHECK(b.fecs.starts == 0);
  }
  {
    // 7.2: a VBIOS that forgot 0x02240c bit 1 but set a VGA mode (CRTC 0x00 / 0x1a non-zero) leaves a posted board.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    b.bar0.poke(0x6013d5, 0x5f);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.running());
    CHECK(b.bar0.violations().empty());
    dev.stop();
  }
  {
    Board b(0xe4);
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 3));   // fuc41ad missing
    NvKeplerDevice dev(b.config(&source));
    CHECK(dev.start() == NvKeplerStatus::Ok && !dev.graphics_contexts());
    CHECK(std::string(dev.status()) == "running, PGRAPH without contexts: no firmware nouveau/fuc41ad");
  }
  {
    // FECS refuses the golden save: PGRAPH stays without contexts, everything of the golden context given back.
    Board b(0xf0);
    b.fecs.refuse_save = true;
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 4));
    NvKeplerDevice dev(b.config(&source));
    CHECK(dev.start() == NvKeplerStatus::Ok && !dev.graphics_contexts());
    CHECK(std::string(dev.status()) == "running, PGRAPH without contexts: FECS bad firmware");
    CHECK(dev.fifo() && dev.fifo()->channels_in_use() == 0);
  }
}

void refusals() {
  {
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Unsupported && !dev.running());
    CHECK(std::string(dev.status()) == "not posted: devinit needs the VBIOS init scripts");
    CHECK(b.bar0.writes_to(0x000200).empty() && b.bar0.writes_to(0x122318).empty());
    b.untouched(heap);
  }
  {
    // 7.2: bit 1 clear and the VGA CRTC registers 0x00 and 0x1a both zero: not posted either.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Unsupported && std::string(dev.status()) == "not posted: devinit needs the VBIOS init scripts");
    CHECK(b.bar0.read_count(0x6013d5) == 2 && b.bar0.writes_to(0x6013d4) == (std::vector<uint64_t>{0x00, 0x1a}));
    CHECK(b.bar0.writes_to(0x000200).empty() && b.bar0.violations().empty());
  }
  {
    // A mode the x86 ROM set but the display engine fused off (0x022500 bit 0): the CRTC does not count, the board is refused.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    b.bar0.poke(0x022500, 0x1);
    b.bar0.poke(0x6013d5, 0x5f);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Unsupported && b.bar0.writes_to(0x000200).empty());
  }
  {
    // A dead board answers all ones in 0x02240c after identification: device lost, never "posted".
    Board b(0xe4);
    b.bar0.define(0x02240c).script({0xffffffffu});
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::DeviceLost && std::string(dev.status()) == "posted test: device lost");
  }
  {
    Board b(0xe4);
    b.bar0.set_dead(true);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::DeviceLost && std::string(dev.status()) == "identify: device lost");
  }
  {
    // GK20A belongs to the Tegra unit.
    Board b(0xe4);
    b.bar0.poke(0x000000, 0x0ea000a1);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::UnknownChip);
  }
  {
    Board b(0xe4);
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.bar2_bytes = 2 * kMiB;
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::Unsupported && std::string(dev.status()) == "instance heap: unsupported");
    b.untouched(heap);
  }
  {
    Board b(0xe4);
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.windows = nullptr;
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::BadArgument && std::string(dev.status()) == "missing services");
  }
  {
    // BAR2 does not come up (its window is refused): undone after instance memory had started.
    Board b(0xe4);
    b.vram.refuse_bar2 = true;
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(b.config(nullptr));
    const NvKeplerStatus s = dev.start();
    CHECK(s != NvKeplerStatus::Ok && std::string(dev.status()).rfind("instance memory: ", 0) == 0);
    b.untouched(heap);
  }
}

void heap_failures() {
  bool done = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 200 && !done; ++n) {
    Board b(0xe4);
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 4));
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(b.config(&source));
    b.arena.fail_after(n);
    const NvKeplerStatus s = dev.start();
    b.arena.clear_failures();
    if (s == NvKeplerStatus::Ok && dev.graphics_contexts()) {
      done = true;
      dev.stop();
    } else if (s == NvKeplerStatus::Ok) {
      ++failures;   // an allocation of the PGRAPH firmware path failed: the device runs without contexts
      dev.stop();
    } else {
      ++failures;
      CHECK(s == NvKeplerStatus::OutOfMemory && !dev.running());
    }
    b.untouched(heap);
  }
  CHECK(done && failures > 5);
}

}  // namespace

int main() {
  full_start(0xe4, 0x1180, "NVIDIA GeForce GTX 680 (GK104, Kepler)");
  full_start(0xf0, 0x1024, "NVIDIA Tesla K40c (GK110, Kepler)");
  full_start(0x108, 0x1282, "NVIDIA GeForce GT 640 (GK208, Kepler)");
  without_contexts();
  refusals();
  heap_failures();
  return nvktest::report("NvKeplerDeviceTest");
}
