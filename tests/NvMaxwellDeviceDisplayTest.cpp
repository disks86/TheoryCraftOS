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

// The display stage of the device (MaxwellPascal.md 7 step 7 "PFIFO, copy engines, display", 12) on the board model (FakeNvMaxwellBoard)
// with the synthetic display VBIOS (FakeNvMaxwellDisplayVbios.hpp) in the PROM window and a CPU view of BAR1 lent in host memory. Most
// cases run on the bare board, which has no display engine, and check the stage around it; `comes_up` gives the board its display
// engine (tests/FakeNvMaxwellBoardDisplay.hpp: DisplayEvo's engine model behind BAR0 0x610000.., with the core channel answering
// GET_CAPABILITIES and UPDATE) and checks that the display comes up inside the device:
//   - with the engine there (GM107, GM204, GP104, no head lit): the stage succeeds, display_device() is the running display, the core
//     channel runs on its push buffer in the VRAM block of the BAR1 window (push word and INST as 12 and DisplayEvo 6.3 / 7.3 give them,
//     the GP102 push register on GP104), SET_CONTEXT_DMA_NOTIFIER and GET_CAPABILITIES decoded from that buffer, the DISP and GPIO/I2C
//     bits in the stall tree; service() hands a core channel exception to the display, which acknowledges it in the scheme's word, and
//     a hot-plug edge; stop() takes the core channel down and turns the edges off; a second device start brings it up again;
//   - GM107 with the head the VBIOS lit (1080p60 on SOR 0) and a monitor on DCB output 0: the device takes the head over and shows it
//     from its 32 MiB scanout area, which has a BAR1 window of its own;
//   - a core channel that never starts on that engine: the GPU runs on without the display, everything of it given back;
//   - skipped, with display_missing() saying why, when switched off, without a CPU view of BAR1, or without a DCB; the GPU runs and the
//     display's PMC bits stay out of the stall tree;
//   - switched on with everything there: the display's objects carved as BAR1 windows (2 MiB aligned, below the USERD window, mapped onto
//     their VRAM block with the TLB invalidated) and seen by the CPU through the lent view; the engine's start runs against a board with
//     no display engine model, gets as far as GET_CAPABILITIES (which nothing answers), and the GPU runs on without it: the windows are
//     given back (BAR1 at those addresses is the linear view of VRAM again), no VRAM is kept, the PMC bits stay masked;
//   - NvMaxwellBar1DisplayMemory by itself on the running memory stage: allocate (window below `top`, the block mapped, the CPU view),
//     several windows stacked downward, a release in the middle and the cursor climbing back, refusals (bad sizes, no window left, no
//     view), and the linear view put back.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellBoardDisplay.hpp"
#include "FakeNvMaxwellDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;
using S = NvMaxwellStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kDisplayBits = 0x04000000u | 0x00200000u;

// The CPU's view of BAR1: each mapped range gets its own word-aligned host buffer; refusals on demand.
struct Aperture final : INvMaxwellAperture {
  ByteView map(uint64_t offset, uint64_t bytes) override {
    ++asks;
    if (refuse) return ByteView();
    buffers.push_back(std::make_unique<std::vector<uint32_t>>((bytes + 3) / 4, 0));
    offsets.push_back(offset);
    return ByteView(reinterpret_cast<uint8_t*>(buffers.back()->data()), bytes);
  }
  std::vector<std::unique_ptr<std::vector<uint32_t>>> buffers;
  std::vector<uint64_t> offsets;
  uint32_t asks = 0;
  bool refuse = false;
};

// GM107's PGRAPH init reads the VBIOS (7.9), so with an image there its PGRAPH model is needed (it then runs without firmware files).
void model(FakeNvMaxwellBoard& b) {
  if (b.chipset == 0x117) b.model_gr();
}

void install_display_vbios(FakeNvMaxwellBoard& b, const nvmtest::DisplayVbiosOptions& options = {}) {
  model(b);
  const std::vector<uint8_t> rom = nvmtest::display_vbios(static_cast<uint16_t>(b.pci.info().device_id), options);
  for (size_t at = 0; at < rom.size(); at += 4) {
    const uint32_t word = uint32_t{rom[at]} | uint32_t{rom[at + 1]} << 8 | uint32_t{rom[at + 2]} << 16 | uint32_t{rom[at + 3]} << 24;
    b.bar0.poke(0x300000 + at, word);
  }
}

NvMaxwellDeviceConfig config_for(FakeNvMaxwellBoard& b, uint16_t device) {
  NvMaxwellDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.firmware = &b.firmware;
  c.pci_device = device;
  c.subsystem_vendor = 0x1043;
  c.subsystem_device = 0x8517;
  c.bar1_bytes = nvmtest::kBoardBar1Bytes;
  c.bar2_bytes = nvmtest::kBoardBar2Bytes;
  return c;
}

bool starts(const char* text, const char* prefix) { return strncmp(text, prefix, strlen(prefix)) == 0; }

// BAR1 at `offset` is the linear view: VRAM at the same address.
bool linear(const NvMaxwellDevice& d, uint64_t offset) {
  const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = d.memory_stage().bar1().translate(offset);
  return t.has_value() && t->physical == offset;
}

void skipped(uint16_t chipset, uint16_t device) {
  {  // switched off
    FakeNvMaxwellBoard b(chipset, device);
    install_display_vbios(b);
    Aperture a;
    NvMaxwellDeviceConfig c = config_for(b, device);
    c.bar1_cpu = &a;
    c.display = false;
    NvMaxwellDevice d(c);
    CHECK(d.start() == S::Ok && d.running());
    CHECK(strcmp(d.display_missing(), "display switched off") == 0 && d.display_device() == nullptr && d.display_interrupts() == 0);
    CHECK(a.asks == 0 && (b.bar0.peek(0x000640) & kDisplayBits) == 0);
  }
  {  // no CPU view of BAR1
    FakeNvMaxwellBoard b(chipset, device);
    install_display_vbios(b);
    NvMaxwellDevice d(config_for(b, device));
    CHECK(d.start() == S::Ok && d.running());
    CHECK(strcmp(d.display_missing(), "no CPU view of BAR1") == 0 && d.display_engine() == nullptr);
  }
  {  // a VBIOS without a DCB
    FakeNvMaxwellBoard b(chipset, device);
    nvmtest::DisplayVbiosOptions o;
    o.dcb = false;
    install_display_vbios(b, o);
    Aperture a;
    NvMaxwellDeviceConfig c = config_for(b, device);
    c.bar1_cpu = &a;
    NvMaxwellDevice d(c);
    CHECK(d.start() == S::Ok && d.running());
    CHECK(strcmp(d.display_missing(), "no VBIOS display tables (DCB)") == 0 && a.asks == 0);
  }
}

// Everything there, on a board without a display engine: the GPU runs on without it and nothing of the display stays.
void attempted(uint16_t chipset, uint16_t device) {
  uint32_t baseline = 0;
  {
    FakeNvMaxwellBoard b(chipset, device);
    install_display_vbios(b);
    NvMaxwellDeviceConfig c = config_for(b, device);
    c.display = false;
    NvMaxwellDevice d(c);
    CHECK(d.start() == S::Ok);
    baseline = d.memory_stage().vram_allocations();
  }
  FakeNvMaxwellBoard b(chipset, device);
  install_display_vbios(b);
  // The display's resources (four heads, four SORs: DisplayEvo 7.3), so that the engine's start goes on to the core channel, which the
  // board has no model of.
  b.bar0.poke(0x612004, 0xfu | 0xfu << 8);
  b.bar0.poke(0x022448, 4);
  Aperture a;
  NvMaxwellDeviceConfig c = config_for(b, device);
  c.bar1_cpu = &a;
  NvMaxwellDevice d(c);
  CHECK(d.start() == S::Ok && d.running());
  if (!d.running()) printf("  %03x: %s\n", chipset, d.status());
  const NvMaxwellDisplayEngine* engine = d.display_engine();
  // The board answers no GET_CAPABILITIES (it has no core channel model): the engine got that far, through the engine init, the core
  // channel's start on its push buffer and SET_CONTEXT_DMA_NOTIFIER.
  CHECK(strcmp(d.display_missing(), "display: capabilities: timeout") == 0);
  if (strcmp(d.display_missing(), "display: capabilities: timeout") != 0) printf("  %03x display: %s\n", chipset, d.display_missing());
  if (d.display_device() == nullptr) {
    // The start stopped at a step and said which; the stage was given back.
    CHECK(starts(d.display_missing(), "display: "));
    CHECK(engine == nullptr && d.display_interrupts() == 0 && (b.bar0.peek(0x000640) & kDisplayBits) == 0);
    CHECK(d.memory_stage().vram_allocations() == baseline);
  }
  // The object block was carved: its window 2 MiB aligned below USERD, and the linear view is back there.
  CHECK(!a.offsets.empty());
  if (!a.offsets.empty()) {
    const uint64_t window = a.offsets[0];
    CHECK((window & (kNvMaxwellBar1WindowAlign - 1)) == 0 && window + kNvMaxwellBar1WindowAlign <= d.userd_bar1());
    if (d.display_device() == nullptr) CHECK(linear(d, window) && linear(d, window + 0x10000));
  }
  d.stop();
}

// NvMaxwellBar1DisplayMemory on the running memory stage of a device that left the display out.
void bar1_memory(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  model(b);
  NvMaxwellDeviceConfig c = config_for(b, device);
  c.display = false;
  NvMaxwellDevice d(c);
  CHECK(d.start() == S::Ok);
  NvMaxwellMemory& memory = d.memory_stage();
  const uint64_t top = d.userd_bar1();
  const uint32_t before = memory.vram_allocations();
  Aperture a;
  {
    NvMaxwellBar1DisplayMemory m(memory, b.bar0, b.time, a, top);
    // Refusals: not a 64 KiB multiple, zero, an alignment that is not a power of two.
    CHECK(!m.allocate(0x1000, 0x10000, false).has_value());
    CHECK(!m.allocate(0, 0x10000, false).has_value());
    CHECK(!m.allocate(0x20000, 0x3000, false).has_value());
    CHECK(a.asks == 0 && memory.vram_allocations() == before);
    // The first window: 2 MiB right below `top`, mapped onto its block, the CPU view of its size.
    b.bar0.clear_log();
    Optional<NvMaxwellDisplayObject> o1 = m.allocate(kNvMaxwellDisplayObjectBytes, 0x10000, false);
    CHECK(o1.has_value());
    if (!o1.has_value()) return;
    CHECK(o1->window == top - kNvMaxwellBar1WindowAlign && o1->window_bytes == kNvMaxwellBar1WindowAlign);
    CHECK(o1->view.size() == kNvMaxwellDisplayObjectBytes && (o1->vram.address & 0xffff) == 0);
    const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = memory.bar1().translate(o1->window + 0x1000);
    CHECK(t.has_value() && t->physical == o1->vram.address + 0x1000);
    CHECK(!b.bar0.writes_to(0x100cbc).empty());   // the BAR1 TLB invalidated (9.4)
    // A 5 MiB scanout area takes a 6 MiB window below it; a third below that.
    Optional<NvMaxwellDisplayObject> o2 = m.allocate(5 * kMiB, kMiB, true);
    CHECK(o2.has_value() && o2->window == o1->window - 6 * kMiB && o2->window_bytes == 6 * kMiB);
    Optional<NvMaxwellDisplayObject> o3 = m.allocate(0x10000, 0x10000, false);
    CHECK(o3.has_value() && o3->window == o2->window - kNvMaxwellBar1WindowAlign && m.live() == 3);
    Optional<NvMaxwellDisplayObject> o4 = m.allocate(0x10000, 0x10000, false);
    CHECK(o4.has_value() && m.live() == 4);
    // No slot left.
    CHECK(!m.allocate(0x10000, 0x10000, false).has_value());
    // The view refused: nothing kept, BAR1 linear again.
    m.release(o4.value());
    const uint64_t low = m.lowest_window();
    a.refuse = true;
    const uint32_t allocated = memory.vram_allocations();
    CHECK(!m.allocate(0x10000, 0x10000, false).has_value() && memory.vram_allocations() == allocated && m.lowest_window() == low);
    CHECK(linear(d, low - kNvMaxwellBar1WindowAlign));
    a.refuse = false;
    // A release in the middle keeps the cursor; releasing the bottom one lets it climb over both.
    const uint64_t w2 = o2->window;
    m.release(o2.value());
    CHECK(!o2->valid() && m.lowest_window() == o3->window && linear(d, w2) && linear(d, w2 + 5 * kMiB));
    m.release(o3.value());
    CHECK(m.lowest_window() == o1->window && m.live() == 1);
    // Back on the linear view after the last release.
    const uint64_t w1 = o1->window;
    m.release(o1.value());
    CHECK(m.live() == 0 && m.lowest_window() == top && linear(d, w1) && memory.vram_allocations() == before);
    // A window larger than what is left below `top` is refused without touching VRAM.
    NvMaxwellBar1DisplayMemory small(memory, b.bar0, b.time, a, 4 * kMiB);
    CHECK(!small.allocate(6 * kMiB, kMiB, true).has_value() && memory.vram_allocations() == before);
  }
  d.stop();
}


constexpr uint32_t kEdges = 1u << nvmtest::kHotplugLineA | 1u << (nvmtest::kHotplugLineA + 16) | 1u << nvmtest::kHotplugLineB |
                            1u << (nvmtest::kHotplugLineB + 16);

void no_violations(const nvmtest::FakeNvMaxwellBoardDisplay& disp) {
  CHECK(disp.violations.empty() && disp.evo.decode_errors.empty());
  for (const std::string& v : disp.violations) printf("  violation: %s\n", v.c_str());
  for (const std::string& v : disp.evo.decode_errors) printf("  decode: %s\n", v.c_str());
}

// The board with its display engine: the display comes up inside the device.
void comes_up(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  install_display_vbios(b);
  nvmtest::FakeNvMaxwellBoardDisplay disp(b);
  NvMaxwellDeviceConfig c = config_for(b, device);
  c.bar0 = &disp;
  c.bar1_cpu = &disp.aperture;
  const bool gp102 = chipset >= 0x132;
  for (int round = 0; round < 2; ++round) {
    NvMaxwellDevice d(c);
    disp.translate = [&d](uint64_t offset) { return d.memory_stage().bar1().translate(offset); };
    const uint32_t caps_before = disp.caps_requests;
    CHECK(d.start() == S::Ok && d.running());
    if (d.display_device() == nullptr) {
      printf("  %03x display: %s (%s), caps %u, notify %d, offset 0x%x, push 0x%x, inst 0x%llx\n", chipset, d.display_missing(),
             d.status(), disp.caps_requests, disp.notify, disp.offset, disp.push_word, static_cast<unsigned long long>(disp.inst));
      no_violations(disp);
    }
    CHECK(d.display_missing()[0] == '\0' && d.display_device() != nullptr);
    const NvMaxwellDisplayEngine* engine = d.display_engine();
    CHECK(engine != nullptr);
    if (engine == nullptr || d.display_device() == nullptr) return;
    CHECK(engine->running() && !engine->lit() && engine->classes().gp102_scheme == gp102);
    no_violations(disp);
    // 12 / DisplayEvo 7.3: INST names the object block, which sits in a BAR1 window the CPU sees (not the linear view).
    CHECK(disp.inst == engine->instance_address() && (disp.inst & 0xffff) == 0);
    CHECK(!disp.aperture.offsets.empty());
    uint64_t window = ~uint64_t{0};
    for (uint64_t offset : disp.aperture.offsets) {
      const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = d.memory_stage().bar1().translate(offset);
      if (t.has_value() && t->physical == engine->instance_address()) window = offset;
    }
    CHECK(window != ~uint64_t{0});
    CHECK((window & (kNvMaxwellBar1WindowAlign - 1)) == 0 && window + kNvMaxwellBar1WindowAlign <= d.userd_bar1());
    // DisplayEvo 6.3: the core channel on its VRAM push buffer (target 1), through the GP102 register on GP104, running.
    CHECK(disp.push_reg == (gp102 ? 0x611494u : 0x610494u) + disp.core_ctrl * 0x10);
    CHECK(disp.push_word == (1u | static_cast<uint32_t>(engine->push_address() >> 8)));
    CHECK((disp.evo.bar.peek(0x610490 + disp.core_ctrl * 0x10) & 3u) == 3u);
    bool found = false;
    CHECK(disp.evo.method_value(disp.user, 0x88, &found) == 0xf0000000u && found);
    CHECK(disp.caps_requests == caps_before + 1);
    // The stall tree has the display's bits (12: DISP, GPIO/I2C).
    CHECK(d.display_interrupts() == kDisplayBits);
    // A core channel exception through the device's service(): PDISP bit 1, channel 0 in 0x61009c, the scheme's error word.
    const uint32_t stat = gp102 ? 0x6111f0u : 0x6101f0u;
    disp.evo.bar.poke(0x610088, 0x2);
    disp.evo.bar.poke(0x61009c, 0x1);
    disp.evo.bar.poke(stat, 0x80000000u | 0x0084u);
    disp.evo.bar.clear_log();
    const uint32_t events = d.counters().display_events;
    b.pend(0x04000000u);
    CHECK(d.service() == S::Ok);
    b.bar0.poke(0x000100, 0);
    disp.evo.bar.poke(0x610088, 0);
    CHECK(engine->exceptions() == 1 && d.counters().display_events == events + 1);
    CHECK(!disp.evo.bar.writes_to(stat).empty() && disp.evo.bar.writes_to(stat).back() == 0x90000000u);
    CHECK(disp.evo.bar.writes_to(gp102 ? 0x6101f0u : 0x6111f0u).empty());
    // A hot-plug edge on a DCB connector's line (GPIO/I2C bit): the display looks again (still no monitor: still dark).
    CHECK((b.bar0.peek(0x00dc08) & kEdges) == kEdges);
    b.bar0.define(0x00dc00).write_one_to_clear();
    b.bar0.poke(0x00dc00, 1u << nvmtest::kHotplugLineB);
    b.pend(0x00200000u);
    CHECK(d.service() == S::Ok);
    b.bar0.poke(0x000100, 0);
    CHECK(engine->hotplug_refreshes() == 1 && !engine->lit() && d.display_device() != nullptr);
    no_violations(disp);
    d.stop();
    CHECK(d.display_device() == nullptr);
    CHECK((disp.evo.bar.peek(0x610490 + disp.core_ctrl * 0x10) & 3u) == 0);
    CHECK((b.bar0.peek(0x00dc08) & kEdges) == 0);
  }
  CHECK(b.untouched());
}

// A 1080p60 monitor: EDID 1.3 base block with one detailed timing (148.5 MHz, 1920+280 x 1080+45), from the EDID 1.4 layout.
std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac, e[18] = 1, e[19] = 3, e[20] = 0x80;
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  uint8_t* t = &e[0x36];
  t[0] = 14850 & 0xff, t[1] = 14850 >> 8;
  t[2] = 1920 & 0xff, t[3] = 280 & 0xff, t[4] = (1920 >> 8) << 4 | (280 >> 8);
  t[5] = 1080 & 0xff, t[6] = 45, t[7] = (1080 >> 8) << 4;
  t[8] = 88, t[9] = 44, t[10] = 4 << 4 | 5, t[11] = 0, t[17] = 0x1e;
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

// The monitor on DCB output 0 (the TMDS output head 0 drives).
struct Monitor final : hardware::nv_evo::INvEvoEdidSource {
  uint32_t read_edid(uint32_t dcb_index, const hardware::nv_evo::NvEvoDcbOutput&, ByteView out) override {
    ++reads;
    if (dcb_index != 0) return 0;
    const std::vector<uint8_t> e = edid_1080p();
    const size_t n = e.size() < out.size() ? e.size() : out.size();
    out.first(n).copy_from(ConstByteView(e.data(), n));
    return static_cast<uint32_t>(n);
  }
  uint32_t reads = 0;
};

// GM107 with the head the VBIOS lit: the device takes it over and shows it from its scanout area in a BAR1 window.
void comes_up_lit() {
  FakeNvMaxwellBoard b(0x117, 0x1380);
  install_display_vbios(b);
  nvmtest::FakeNvMaxwellBoardDisplay disp(b);
  disp.light();
  Monitor monitor;
  NvMaxwellDeviceConfig c = config_for(b, 0x1380);
  c.bar0 = &disp;
  c.bar1_cpu = &disp.aperture;
  c.display_edid = &monitor;
  {
    NvMaxwellDevice d(c);
    disp.translate = [&d](uint64_t offset) { return d.memory_stage().bar1().translate(offset); };
    CHECK(d.start() == S::Ok && d.running());
    if (d.display_device() == nullptr) printf("  lit: %s\n", d.display_missing());
    const NvMaxwellDisplayEngine* engine = d.display_engine();
    CHECK(engine != nullptr && d.display_device() != nullptr);
    if (engine == nullptr || d.display_device() == nullptr) return;
    no_violations(disp);
    CHECK(engine->lit() && engine->boot_state().count == 1 && engine->boot_state().lit_heads == 1);
    hardware::nv_evo::NvEvoDisplayDevice& dev = *d.display_device();
    CHECK(dev.head_connector(0) == 0 && dev.width() == 1920 && dev.height() == 1080 && dev.taken_over());
    CHECK(monitor.reads >= 1);
    // The 32 MiB scanout area: VRAM 1 MiB aligned, seen through a BAR1 window of its own below the object block's.
    const NvMaxwellDisplayObject& scanout = engine->scanout();
    CHECK(scanout.vram.bytes == 32 * kMiB && (scanout.vram.address & (kMiB - 1)) == 0);
    bool seen = false;
    for (uint64_t offset : disp.aperture.offsets) {
      const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = d.memory_stage().bar1().translate(offset);
      seen |= t.has_value() && t->physical == scanout.vram.address && offset < d.userd_bar1();
    }
    CHECK(seen);
    d.stop();
    CHECK((disp.evo.bar.peek(0x610490 + disp.core_ctrl * 0x10) & 3u) == 0);
  }
  CHECK(b.untouched());
}

// The engine there, but its core channel never starts: the GPU runs on without the display and keeps nothing of it.
void core_never_starts(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  install_display_vbios(b);
  nvmtest::FakeNvMaxwellBoardDisplay disp(b);
  disp.evo.stick_channel(disp.core_ctrl);
  NvMaxwellDeviceConfig c = config_for(b, device);
  c.bar0 = &disp;
  c.bar1_cpu = &disp.aperture;
  NvMaxwellDevice d(c);
  disp.translate = [&d](uint64_t offset) { return d.memory_stage().bar1().translate(offset); };
  CHECK(d.start() == S::Ok && d.running());
  CHECK(starts(d.display_missing(), "display: ") && d.display_device() == nullptr && d.display_engine() == nullptr);
  if (!starts(d.display_missing(), "display: ")) printf("  %03x: %s\n", chipset, d.display_missing());
  CHECK(d.display_interrupts() == 0 && disp.caps_requests == 0);
  CHECK((b.bar0.peek(0x00dc08) & kEdges) == 0);
  CHECK(!disp.aperture.offsets.empty());
  if (!disp.aperture.offsets.empty()) CHECK(linear(d, disp.aperture.offsets[0]));
  d.stop();
  CHECK(b.untouched());
}

}  // namespace

int main() {
  skipped(0x117, 0x1380);
  skipped(0x134, 0x1b80);
  attempted(0x117, 0x1380);
  attempted(0x124, 0x13c0);
  attempted(0x134, 0x1b80);
  comes_up(0x117, 0x1380);
  comes_up(0x124, 0x13c0);
  comes_up(0x134, 0x1b80);
  comes_up_lit();
  core_never_starts(0x124, 0x13c0);
  bar1_memory(0x117, 0x1380);
  bar1_memory(0x134, 0x1b80);
  return nvmaxtest::report("NvMaxwellDeviceDisplayTest");
}
