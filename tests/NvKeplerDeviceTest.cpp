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
// refusing, heap allocation failing at every index) leaving PMC_ENABLE as it was, both leaves disarmed and nothing allocated. Suspend and
// resume with the state kept (15.8): a GR channel with its context and a copy-engine channel survive a power loss that wipes the instance
// heap; the suspend's writes (PMU mask, PTHERM shutdown, both BARs unbound, ELCG to RUN, leaves disarmed) and the resume's order (devinit
// units, FB, LTC with every tag cleared, PRAMIN, BAR2, PFIFO, PGRAPH, FECS) with the golden image kept; busy engines and a failing copy
// abandoning the suspend with the device still running; another chip at resume stopping the device.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVbios.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerUapi.hpp"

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
    CHECK(dev.start() == NvKeplerStatus::NoFirmware && !dev.running());
    CHECK(std::string(dev.status()) == "devinit: no VBIOS image: no firmware");
    CHECK(b.bar0.writes_to(0x000200).empty() && b.bar0.writes_to(0x122318).empty());
    b.untouched(heap);
  }
  {
    // 7.2: bit 1 clear and the VGA CRTC registers 0x00 and 0x1a both zero: not posted either.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::NoFirmware && std::string(dev.status()) == "devinit: no VBIOS image: no firmware");
    // The CRTC 0x00 and 0x1a reads of the posted test, between the unlock and the lock of the extended registers.
    const std::vector<uint64_t> crtc = b.bar0.writes_to(0x6013d4);
    bool r00 = false, r1a = false;
    for (uint64_t i = 0; i < crtc.size(); ++i) {
      r00 |= crtc[i] == 0x00;
      r1a |= r00 && crtc[i] == 0x1a;
    }
    CHECK(r00 && r1a);
    CHECK(b.bar0.writes_to(0x000200).empty() && b.bar0.violations().empty());
  }
  {
    // A mode the x86 ROM set but the display engine fused off (0x022500 bit 0): the CRTC does not count, the board is refused.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    b.bar0.poke(0x022500, 0x1);
    b.bar0.poke(0x6013d5, 0x5f);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::NoFirmware && b.bar0.writes_to(0x000200).empty());
  }
  {
    // A dead board answers all ones in 0x02240c after identification: device lost, never "posted".
    Board b(0xe4);
    b.bar0.define(0x02240c).script({0xffffffffu});
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::DeviceLost && std::string(dev.status()) == "devinit: device lost");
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

// 7.2 with an image: an unposted board runs its boot scripts before the PRIV ring set-up, then the RAM init of 7.4 step 3.1 before the
// FB flush page; a resume forces the scripts on a board that still reads posted; a failing boot script refuses the board.
void with_vbios() {
  using nvktest::KeplerVbios;
  {
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    b.bar0.poke(0x10f65c, 0x10);
    KeplerVbios image;
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    const NvKeplerStatus s = dev.start();
    if (s != NvKeplerStatus::Ok) printf("  start: %s\n", dev.status());
    CHECK(s == NvKeplerStatus::Ok && dev.running() && dev.vbios_loaded());
    CHECK(dev.vbios_source() == hardware::nv_vbios::NvVbiosShadowKind::Platform && dev.memory_type() == NvKeplerMemoryType::Gddr5);
    CHECK(dev.devinit().step == NvKeplerDevinitStep::Done && !dev.devinit().forced);
    CHECK(dev.ram_init().scripts && dev.ram_init().training == NvKeplerTraining::Uploaded);
    const auto all = b.bar0.writes();
    auto first = [&](uint64_t offset) {
      for (uint64_t i = 0; i < all.size(); ++i)
        if (all[i].offset == offset) return i;
      return all.size();
    };
    CHECK(first(KeplerVbios::kBootScratch0) < first(0x122318) && first(0x122318) < first(KeplerVbios::kRammapScratch));
    CHECK(first(KeplerVbios::kRammapScratch) < first(0x10f968) && first(0x10f968) < first(0x100c10));
    dev.stop();
    b.untouched(heap);
  }
  {
    // A resume after suspend: posted in 0x02240c, still the boot scripts run.
    Board b(0xe4);
    KeplerVbios image;
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    c.resumed = true;
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.devinit().forced && dev.devinit().step == NvKeplerDevinitStep::Done);
    CHECK(b.bar0.writes_to(KeplerVbios::kBootScratch1) == (std::vector<uint64_t>{0x22222222}));
    dev.stop();
    // A plain start of the same posted board leaves the scripts alone.
    c.resumed = false;
    NvKeplerDevice again(c);
    CHECK(again.start() == NvKeplerStatus::Ok && again.devinit().step == NvKeplerDevinitStep::Posted);
    CHECK(b.bar0.writes_to(KeplerVbios::kBootScratch1).size() == 1);
  }
  {
    // A performance level (15.1): level 0 puts hubk07 on 100 MHz, rop on 108 MHz and pmu on 27 MHz (no voltage id, no PCIe speed);
    // level 1 is unused. The memory clock is kept (K3).
    Board b(0xe4);
    KeplerVbios image;
    image.perf_v40(2, {{0, 100, 108, 0, 0, 0, 0, 27}, {0, 0, 0, 0, 0, 0, 0, 0}}, 0, 1);
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    NvKeplerLevelChange change;
    CHECK(dev.set_performance_level(0, &change) == NvKeplerStatus::BadState);
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.voltage_mode() == NvKeplerVoltMode::None);
    b.bar0.clear_log();
    CHECK(dev.set_performance_level(0, &change) == NvKeplerStatus::Ok);
    CHECK(change.pstate == 0x0f && !change.voltage && change.memory_kept && !change.pcie);
    CHECK(change.khz[2] == 100000 && change.khz[1] == 108000 && change.khz[0xc] == 27000 && change.khz[0] == 0);
    CHECK(b.bar0.writes_to(0x137168) == (std::vector<uint64_t>{2}) && b.bar0.writes_to(0x137164) == (std::vector<uint64_t>{0x00030000}));
    CHECK(b.bar0.writes_to(0x137160).empty() && !b.bar0.writes_to(0x137280).empty());
    uint32_t khz = 0;
    CHECK(dev.clock_khz(NvKeplerClockDomain::Hubk07, &khz) == NvKeplerStatus::Ok && khz == 100000);
    CHECK(dev.clock_khz(NvKeplerClockDomain::Rop, &khz) == NvKeplerStatus::Ok && khz == 108000);
    CHECK(dev.set_performance_level(1, &change) == NvKeplerStatus::BadArgument);
    CHECK(dev.set_performance_level(7, &change) == NvKeplerStatus::BadArgument);
    uint32_t uv = 0;
    CHECK(dev.voltage_uv(&uv) == NvKeplerStatus::Unsupported);
    dev.stop();
    CHECK(dev.clock_khz(NvKeplerClockDomain::Rop, &khz) == NvKeplerStatus::BadState);
  }
  {
    // A level that names a voltage on a board without a regulator this unit can set: refused, no clock register written.
    Board b(0xe4);
    KeplerVbios image;
    image.perf_v40(3, {{0, 100, 108, 0, 0, 0, 0, 27}}, 5);
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::Ok);
    b.bar0.clear_log();
    NvKeplerLevelChange change;
    CHECK(dev.set_performance_level(0, &change) == NvKeplerStatus::Unsupported && change.voltage);
    CHECK(b.bar0.writes_to(0x137168).empty() && b.bar0.writes_to(0x137100).empty());
  }
  {
    // No performance table (the default image): NoFirmware; no image at all: NoFirmware too.
    Board b(0xe4);
    KeplerVbios image;
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.set_performance_level(0) == NvKeplerStatus::NoFirmware);
    dev.stop();
    NvKeplerDevice bare(b.config(nullptr));
    CHECK(bare.start() == NvKeplerStatus::Ok && !bare.vbios_loaded() && bare.set_performance_level(0) == NvKeplerStatus::NoFirmware);
  }
  {
    // A boot script that fails: refused, nothing left behind, PMC_ENABLE never written.
    Board b(0xe4);
    b.bar0.poke(0x02240c, 0);
    KeplerVbios image;
    image.b.u8(KeplerVbios::kBootScript0, 0x00);
    image.seal();
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::BadFirmware && std::string(dev.status()) == "devinit: boot scripts: bad firmware");
    CHECK(b.bar0.writes_to(0x000200).empty());
    b.untouched(heap);
  }
  {
    // A RAM init that fails (training slot missing on GDDR5): refused at "RAM init", everything undone.
    Board b(0xe4);
    KeplerVbios image;
    image.b.u8(KeplerVbios::kM0205 + 6 + 6 * 2, 0x03);
    image.seal();
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDeviceConfig c = b.config(nullptr);
    c.vbios.platform = image.view();
    NvKeplerDevice dev(c);
    CHECK(dev.start() == NvKeplerStatus::BadFirmware && std::string(dev.status()) == "RAM init: bad firmware");
    b.untouched(heap);
  }
}

// 17: the GETPARAM values through MemoryAndFifo's uAPI.
void uapi() {
  namespace mf = hardware::nv_memfifo;
  Board b(0xf0);
  NvKeplerDeviceConfig c = b.config(nullptr);
  c.pci_device = 0x1024;
  NvKeplerDevice dev(c);
  NvKeplerUapiDevice api(dev);
  uint64_t v = 0;
  CHECK(api.getparam(3, &v) == mf::NvMemFifoErrno::Enodev);
  CHECK(dev.start() == NvKeplerStatus::Ok);
  CHECK(api.getparam(3, &v) == mf::NvMemFifoErrno::Ok && v == 0x10de);
  CHECK(api.getparam(4, &v) == mf::NvMemFifoErrno::Ok && v == 0x1024);
  CHECK(api.getparam(5, &v) == mf::NvMemFifoErrno::Ok && v == 2);
  CHECK(api.getparam(8, &v) == mf::NvMemFifoErrno::Ok && v == 128 * kMiB);
  CHECK(api.getparam(9, &v) == mf::NvMemFifoErrno::Ok && v == 0);
  CHECK(api.getparam(11, &v) == mf::NvMemFifoErrno::Ok && v == 0xf0);
  CHECK(api.getparam(12, &v) == mf::NvMemFifoErrno::Ok && v == 0);
  // Two GPCs of two TPCs, ROP count from 0x409604 bits 20:16 (2).
  CHECK(api.getparam(13, &v) == mf::NvMemFifoErrno::Ok && v == (2u | (4u << 8) | (uint64_t{2} << 32)));
  b.bar0.poke(0x009410, 0x12);
  b.bar0.poke(0x009400, 0x345660);   // (the low 5 bits do not count, 7.4 step 1)
  CHECK(api.getparam(14, &v) == mf::NvMemFifoErrno::Ok && v == ((uint64_t{0x12} << 32) | 0x345660));
  CHECK(api.getparam(15, &v) == mf::NvMemFifoErrno::Ok && v == 1);
  CHECK(api.getparam(16, &v) == mf::NvMemFifoErrno::Ok && v == 1);
  CHECK(api.getparam(17, &v) == mf::NvMemFifoErrno::Ok && v == 510);
  CHECK(api.getparam(18, &v) == mf::NvMemFifoErrno::Ok && v == 64 * kMiB);
  CHECK(api.getparam(19, &v) == mf::NvMemFifoErrno::Ok && v == dev.instance_heap() + dev.instance_heap_bytes() - dev.tag_ram());
  CHECK(v >= 16 * kMiB && v < 17 * kMiB);
  CHECK(api.getparam(20, &v) == mf::NvMemFifoErrno::Ok && v == 1);
  CHECK(api.getparam(99, &v) == mf::NvMemFifoErrno::Einval);
  // A PTIMER that reads all ones: the device is gone.
  b.bar0.poke(0x009410, 0xffffffffu);
  b.bar0.poke(0x009400, 0xffffffffu);
  CHECK(api.getparam(14, &v) == mf::NvMemFifoErrno::Enodev);
  dev.stop();
  CHECK(api.getparam(8, &v) == mf::NvMemFifoErrno::Enodev && dev.vram_in_use() == 0);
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

void wipe_heap(Board& b, const NvKeplerDevice& dev) {
  for (uint64_t a = dev.instance_heap(); a < dev.instance_heap() + dev.instance_heap_bytes(); a += 4) b.vram.write32(a, 0x5a5a5a5a);
}

void suspend_and_resume(uint16_t chipset) {
  Board b(chipset);
  const uint64_t heap = b.arena.live_heap_allocations();
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 4));
  NvKeplerDevice dev(b.config(&source));
  CHECK(dev.suspend() == NvKeplerStatus::BadState && dev.resume() == NvKeplerStatus::BadState);
  CHECK(dev.start() == NvKeplerStatus::Ok && dev.graphics_contexts());
  {
    // A GR channel with its context, and a copy-engine channel, in one VM.
    NvKeplerVm vm(b.arena, *dev.instmem(), &dev.tags());
    CHECK(vm.initialize() == NvKeplerStatus::Ok);
    NvKeplerChannel gr_channel(*dev.fifo(), vm), ce_channel(*dev.fifo(), vm);
    NvKeplerChannelConfig cc;
    cc.runlist = dev.fifo()->engine_runlist(NvKeplerEngineKind::Gr).value();
    CHECK(gr_channel.create(cc) == NvKeplerStatus::Ok);
    cc.runlist = dev.fifo()->engine_runlist(NvKeplerEngineKind::Ce0).value();
    CHECK(ce_channel.create(cc) == NvKeplerStatus::Ok);
    NvKeplerGrContext ctx(*dev.gr(), gr_channel, vm);
    CHECK(ctx.create() == NvKeplerStatus::Ok);
    const uint64_t inst = gr_channel.instance().address;
    const uint32_t gr_pointer = b.vram.read32(inst + 0x210), userd_word = b.vram.read32(inst + 0x08);
    const uint32_t context_word = b.vram.read32(ctx.context().address + 0x100);
    const uint32_t binding2 = static_cast<uint32_t>(b.bar0.peek(0x001714));
    const uint32_t starts = b.fecs.starts;

    b.bar0.clear_log();
    NvKeplerSuspendReport report;
    CHECK(dev.suspend(&report) == NvKeplerStatus::Ok);
    CHECK(!dev.running() && dev.suspended() && std::string(dev.status()) == "suspended");
    CHECK(report.fifo.channels == 2 && report.fifo.preempts == 2 && report.discarded == 3);
    const uint64_t lost = dev.gr()->pagepool().bytes + dev.gr()->bundle().bytes + dev.gr()->attrib().bytes;
    CHECK(report.saved_bytes == dev.instance_heap_bytes() - lost);
    // 15.8 steps 1-5.
    CHECK(b.bar0.writes_to(0x10a014) == (std::vector<uint64_t>{0x60}));
    CHECK(!b.bar0.writes_to(0x409614).empty());                                      // the falcons released
    CHECK((b.bar0.peek(0x001714) & 0x80000000u) == 0 && (b.bar0.peek(0x001704) & 0x80000000u) == 0);
    CHECK(b.bar0.peek(0x800000 + gr_channel.id() * 8) == 0 && b.bar0.peek(0x800000 + ce_channel.id() * 8) == 0);
    for (const uint32_t offset : {0x020200u, 0x020210u}) CHECK((b.bar0.peek(offset) & 0xff) == 0x54);
    CHECK(b.bar0.peek(0x000140) == 0 && b.bar0.peek(0x000144) == 0);
    CHECK(b.bar0.wrote_in_order({{0x002634, gr_channel.id()}, {0x10a014, 0x60}, {0x001714, binding2 & 0x7fffffffu}}));
    // Nothing runs while suspended.
    const uint32_t words[] = {0x20010000, 0};
    CHECK(dev.poll() == NvKeplerStatus::BadState && dev.start() == NvKeplerStatus::BadState && dev.suspend() == NvKeplerStatus::BadState);
    CHECK(ce_channel.submit(ArrayView<const uint32_t>(words, 2)) == NvKeplerStatus::BadState);
    CHECK(dev.temperature_millicelsius() == -1);

    // The power goes: the heap is wiped. Then the resume.
    wipe_heap(b, dev);
    b.bar0.clear_log();
    const NvKeplerStatus resumed = dev.resume();
    if (resumed != NvKeplerStatus::Ok) printf("  resume: %s\n", dev.status());
    CHECK(resumed == NvKeplerStatus::Ok && dev.running() && !dev.suspended() && dev.graphics_contexts());
    CHECK(std::string(dev.status()) == "running" && dev.temperature_millicelsius() == 47000);
    CHECK(b.fecs.saves == 1 && b.fecs.starts == starts + 1 && b.fecs.violations.empty());   // the golden image kept
    // The objects are back where they were.
    CHECK(b.vram.read32(inst + 0x210) == gr_pointer && b.vram.read32(inst + 0x08) == userd_word);
    CHECK(b.vram.read32(ctx.context().address + 0x100) == context_word);
    CHECK(b.bar0.peek(0x001714) == binding2);
    CHECK(b.bar0.peek(0x800000 + gr_channel.id() * 8) == (0x80000000u | static_cast<uint32_t>(inst >> 12)));
    // The order of the resume: PRIV ring, FB flush page, LTC (with the whole tag range cleared), PRAMIN, BAR2, PFIFO, PGRAPH, FECS.
    const auto all = b.bar0.writes();
    auto first = [&](uint64_t offset) {
      for (uint64_t i = 0; i < all.size(); ++i)
        if (all[i].offset == offset) return i;
      return all.size();
    };
    const uint64_t order[] = {first(0x122318), first(0x100c10), first(0x17e8d8), first(0x17e8cc), first(0x001700),
                              first(0x001714), first(0x002254), first(0x400500), first(0x409100)};
    for (uint64_t i = 1; i < sizeof(order) / sizeof(order[0]); ++i) CHECK(order[i - 1] < order[i]);
    CHECK(b.bar0.writes_to(0x17e8cc) == (std::vector<uint64_t>{0}));
    CHECK(b.bar0.writes_to(0x17e8d0) == (std::vector<uint64_t>{dev.tags().tags() - 1u}));
    // Work continues.
    CHECK(ce_channel.submit(ArrayView<const uint32_t>(words, 2)) == NvKeplerStatus::Ok);
    CHECK(ce_channel.destroy() == NvKeplerStatus::Ok && gr_channel.destroy() == NvKeplerStatus::Ok && ctx.destroy() == NvKeplerStatus::Ok);
  }
  dev.stop();
  b.untouched(heap);
}

void suspend_failures() {
  {   // A busy engine: the suspend is abandoned before anything is stopped (Timeout after 2 s).
    Board b(0xe4);
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Ok);
    b.bar0.poke(0x002640, 0x80000000u);   // ENGINE_STATUS of engine 0 (GR): busy
    b.bar0.clear_log();
    CHECK(dev.suspend() == NvKeplerStatus::Timeout && dev.running() && !dev.suspended());
    CHECK(std::string(dev.status()) == "suspend abandoned: engines busy: timeout");
    CHECK(b.bar0.writes_to(0x001714).empty() && b.bar0.writes_to(0x10a014).empty());
    b.bar0.poke(0x002640, 0);
    CHECK(dev.suspend() == NvKeplerStatus::Ok && dev.resume() == NvKeplerStatus::Ok && dev.running());
    dev.stop();
  }
  {   // No memory for the copy of the instance heap: the units stopped so far are started again, the device keeps running.
    Board b(0xe4);
    const uint64_t heap = b.arena.live_heap_allocations();
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images, 4));
    NvKeplerDevice dev(b.config(&source));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.graphics_contexts());
    const uint32_t starts = b.fecs.starts;
    b.arena.fail_after(0);
    const NvKeplerStatus s = dev.suspend();
    b.arena.clear_failures();
    CHECK(s == NvKeplerStatus::OutOfMemory && dev.running() && !dev.suspended() && dev.graphics_contexts());
    CHECK(std::string(dev.status()) == "suspend abandoned: instance memory: out of memory");
    CHECK(b.fecs.starts == starts + 1 && (b.bar0.peek(0x001714) & 0x80000000u) != 0 && b.bar0.peek(0x000140) == 1);
    CHECK(dev.temperature_millicelsius() == 47000);
    dev.stop();
    b.untouched(heap);
  }
  {   // Another chip answers at resume: the device is stopped as a whole.
    Board b(0xe4);
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.suspend() == NvKeplerStatus::Ok);
    b.bar0.poke(0x000000, (uint32_t{0xf0} << 20) | 0xa1);
    CHECK(dev.resume() == NvKeplerStatus::BadState && !dev.running() && !dev.suspended());
    CHECK(std::string(dev.status()) == "resume: identify: bad hardware state");
    b.untouched(heap);
    CHECK(dev.resume() == NvKeplerStatus::BadState);
  }
  {   // A dead device at resume.
    Board b(0xe4);
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(b.config(nullptr));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.suspend() == NvKeplerStatus::Ok);
    b.bar0.set_dead(true);
    CHECK(dev.resume() != NvKeplerStatus::Ok && !dev.running() && !dev.suspended());
    b.bar0.set_dead(false);
    CHECK(b.arena.live_heap_allocations() == heap);
  }
}

}  // namespace

int main() {
  full_start(0xe4, 0x1180, "NVIDIA GeForce GTX 680 (GK104, Kepler)");
  full_start(0xf0, 0x1024, "NVIDIA Tesla K40c (GK110, Kepler)");
  full_start(0x108, 0x1282, "NVIDIA GeForce GT 640 (GK208, Kepler)");
  without_contexts();
  refusals();
  with_vbios();
  uapi();
  heap_failures();
  suspend_and_resume(0xe4);
  suspend_and_resume(0xf0);
  suspend_failures();
  return nvktest::report("NvKeplerDeviceTest");
}
