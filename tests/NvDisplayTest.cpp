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

// Host tests for the native NVIDIA display code (src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay*.cpp) against a model of the display
// engine: registers (ownership handshake, channel control, the user areas' PUT/GET, the readback of assembly and armed state, the supervisor)
// and memory (the model fetches the push buffers from the fake video memory and decodes methods and data as EVO does, looks context DMA
// handles up through the RAMHT in the instance memory and writes notifiers where the context DMA points). The register and method numbers
// below are typed in here separately from NvDisplayHw.hpp, read out of the nouveau module of Linux 7.2 (see NvDisplayModel.hpp for what that
// covers and what it does not).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayMode.hpp"
#include "NvDisplayModel.hpp"

using namespace hardware;
using namespace hardware::nv;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)


// ---------------------------------------------------------------------------------------------------------------------------------------
static void test_classes() {
  CHECK(display_class(chip_of(Family::Tesla, 0x50)) == DisplayClass::Nv50);
  CHECK(display_class(chip_of(Family::Fermi, 0xc0)) == DisplayClass::Nv50);
  CHECK(display_class(chip_of(Family::Fermi, 0xd9)) == DisplayClass::Gf119);
  CHECK(display_class(chip_of(Family::Kepler, 0xe4)) == DisplayClass::Gf119);
  CHECK(display_class(chip_of(Family::Pascal, 0x132)) == DisplayClass::Gf119);
  CHECK(display_class(chip_of(Family::Volta, 0x140)) == DisplayClass::Gv100);
  CHECK(display_class(chip_of(Family::Turing, 0x162)) == DisplayClass::Tu102);
  CHECK(display_class(chip_of(Family::Ampere, 0x172)) == DisplayClass::Ga102);   // GA102..GA107: nouveau's GSP-less ga102_disp
  CHECK(display_class(chip_of(Family::Ampere, 0x177)) == DisplayClass::Ga102);
  CHECK(display_class(chip_of(Family::Ampere, 0x170)) == DisplayClass::Gsp);     // GA100: no display
  CHECK(display_class(chip_of(Family::Ada, 0x192)) == DisplayClass::Gsp);        // AD10x: GSP only in nouveau
  CHECK(display_class(chip_of(Family::Nv40, 0x40)) == DisplayClass::None);

  // Ampere: the takeover refused before a register is touched (GA102 is set up from scratch only); Ada: the GSP's
  FakeMemory mem;
  Model model(DisplayClass::Ga102, mem);
  Firmware fw;
  NvNativeDisplay ampere(model, mem, chip_of(Family::Ampere, 0x172), kQuick);
  ByteView view;
  CHECK(!ampere.engage_display(fw.fb(mem), &view));
  CHECK(strstr(ampere.display_status(), "GSP") != nullptr);
  CHECK(model.writes.empty());
  NvNativeDisplay ada(model, mem, chip_of(Family::Ada, 0x192), kQuick);
  CHECK(!ada.engage_display(fw.fb(mem), &view) && strstr(ada.display_status(), "GSP") != nullptr && model.writes.empty());
  NvDisplayEngine ga102(model, mem, chip_of(Family::Ampere, 0x174, false), kQuick);   // (Chip::display_native is false on GA10x: probed anyway)
  CHECK(ga102.probe() == DisplayStatus::Ok && ga102.display_class() == DisplayClass::Ga102 && ga102.head_count() == 4 && model.writes.empty());
  // a chip whose display the chip table says is not native
  NvNativeDisplay off(model, mem, chip_of(Family::Kepler, 0xe4, false), kQuick);
  CHECK(!off.engage_display(fw.fb(mem), &view) && model.writes.empty());
  NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4, false), kQuick);
  CHECK(engine.probe() == DisplayStatus::NotNative);
}

static void test_gf119_takeover() {
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  model.firmware_surface(1, 0, 1024, 768, 4096);
  model.core.arm[0x414 + 0x300] = model.core.assy[0x414 + 0x300] = 806u << 16 | 1344;   // a raster the takeover must not touch
  Firmware fw;
  NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
  ByteView view;
  CHECK(display.engage_display(fw.fb(mem), &view));
  CHECK(display.display_engaged() && display.engaged_heads() == 0x2);
  CHECK(view.size() == 4096u * 768);
  CHECK(view.equals(ConstByteView(fw.pixels.data(), fw.pixels.size())));   // the picture came along
  const uint64_t fb = display.framebuffer_offset();
  CHECK(fb >= kFirstAllocation && (fb & 0xffff) == 0);
  CHECK(model.errors == 0);
  CHECK(model.scanout[1] == fb);
  // ownership: the VBIOS bit written back, then the handshake bit cleared and waited for
  CHECK(model.wrote(0x6100ac, 0x100));
  CHECK(model.write_index(0x6100ac) < model.write_index(0x6194e8));
  CHECK((model.regs[0x6194e8] & 3) == 0);
  // capabilities copied before the handshake; instance memory; interrupts off
  CHECK(model.write_index(0x6101b4) >= 0 && model.write_index(0x6101b4) < model.write_index(0x6100ac));
  const uint32_t inst = model.regs[0x610010];
  CHECK((inst & 0xf) == 9 && ((uint64_t{inst & ~0xfu} << 8) & 0xffff) == 0);
  CHECK(model.wrote(0x6100b0, 0) && model.wrote(0x610090, 0));
  // the core channel: push buffer in VRAM, then PUT enabled, PUT 0, started
  CHECK((model.regs[0x610494] & 3) == 1);
  CHECK(model.wrote(0x610498, 0x00010000) && model.wrote(0x61049c, 1));
  CHECK(model.regs[0x610490] == 0x01000013);
  // the method stream: notifier armed, the surface of head 1, UPDATE, notifier off
  const auto& m = model.core.methods;
  CHECK(Model::has_method(model.core, 0x0088, 0xf0000000));
  CHECK(Model::has_method(model.core, 0x0084, 0x80000000));
  CHECK(Model::has_method(model.core, 0x0460 + 0x300, static_cast<uint32_t>(fb >> 8)));
  CHECK(Model::has_method(model.core, 0x0468 + 0x300, 768u << 16 | 1024));
  CHECK(Model::has_method(model.core, 0x046c + 0x300, 1u << 24 | 4096));
  CHECK(Model::has_method(model.core, 0x0470 + 0x300, 0xcfu << 8));
  CHECK(Model::has_method(model.core, 0x0474 + 0x300, 0xf0000001));
  CHECK(m.size() >= 2 && m[m.size() - 2].first == 0x0080 && m.back().first == 0x0084 && m.back().second == 0);
  for (auto& x : m) CHECK(x.first < 0x0400 + 0x300 || x.first >= 0x0460 + 0x300);   // nothing of the raster or OR sent
  CHECK(model.core.arm[0x414 + 0x300] == (806u << 16 | 1344));
  CHECK(model.core.updates == 1);
  // what is drawn goes to the screen; release copies it back and restores the firmware's surface
  view[0] = 0xAB;
  view[4096 * 767 + 5] = 0xCD;
  display.disengage_display();
  CHECK(!display.display_engaged());
  CHECK(mem.vram[0] == 0xAB && mem.vram[4096 * 767 + 5] == 0xCD);
  CHECK(model.core.arm[0x460 + 0x300] == 0 && model.scanout[1] == 0);
  CHECK(model.core.arm[0x474 + 0x300] == 0xf0000001);
  CHECK(mem.released.size() == 1 && mem.released[0] == fb);
  CHECK(model.errors == 0);
  // engaging again works on the claimed engine
  CHECK(display.engage_display(fw.fb(mem), &view) && model.scanout[1] != 0);
}

static void test_gf119_clone() {
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  model.firmware_surface(0, 0x100000, 1024, 768, 4096);
  model.firmware_surface(2, 0x100000, 1024, 768, 4096);
  Firmware fw;
  NvNativeDisplay display(model, mem, chip_of(Family::Maxwell, 0x117), kQuick);
  ByteView view;
  CHECK(display.engage_display(fw.fb(mem, 0x100000), &view));
  CHECK(display.engaged_heads() == 0x5);
  CHECK(model.scanout[0] == display.framebuffer_offset() && model.scanout[2] == display.framebuffer_offset());
  CHECK(model.core.updates == 1);      // both heads in one UPDATE
  display.disengage_display();
  CHECK(model.scanout[0] == 0x100000 && model.scanout[2] == 0x100000);
  // a firmware mode no head shows
  NvFirmwareFramebuffer other = fw.fb(mem, 0x100000);
  other.height = 600;
  CHECK(!display.engage_display(other, &view));
  CHECK(strstr(display.display_status(), "no head") != nullptr);
  // another picture on a third head: its surface is named through the VBIOS's context DMAs, an UPDATE could blank it, so nothing is sent
  FakeMemory mem3;
  Model three(DisplayClass::Gf119, mem3);
  three.firmware_surface(0, 0x100000, 1024, 768, 4096);
  three.firmware_surface(3, 0x600000, 800, 600, 3328);
  NvNativeDisplay refused(three, mem3, chip_of(Family::Maxwell, 0x117), kQuick);
  CHECK(!refused.engage_display(fw.fb(mem3, 0x100000), &view));
  CHECK(strstr(refused.display_status(), "another head") != nullptr);
  CHECK(three.core.updates == 0 && three.core.methods.empty() && fw.intact(mem3, 0x100000));
}

static void test_nv50_takeover() {
  FakeMemory mem;
  Model model(DisplayClass::Nv50, mem);
  model.firmware_surface(0, 0, 1024, 768, 4096);
  model.core.arm[0x08c0] = model.core.assy[0x08c0] = 5u << 16 | 7;      // a panned picture stays panned (0x610b28)
  Firmware fw;
  NvNativeDisplay display(model, mem, chip_of(Family::Tesla, 0x84), kQuick);
  ByteView view;
  CHECK(display.engage_display(fw.fb(mem), &view));
  CHECK(model.errors == 0);
  CHECK(model.scanout[0] == display.framebuffer_offset());
  CHECK(model.wrote(0x610024, 0x100));
  CHECK(model.regs[0x610200] == 0x01000013);
  CHECK(model.wrote(0x610208, 0x00010000) && model.wrote(0x61020c, 0));
  CHECK(Model::has_method(model.core, 0x0860, static_cast<uint32_t>(display.framebuffer_offset() >> 8)));
  CHECK(Model::has_method(model.core, 0x086c, 1u << 20 | 4096));
  CHECK(Model::has_method(model.core, 0x08c0, 5u << 16 | 7));
  CHECK(Model::has_method(model.core, 0x0874, 0xf0000001));
  CHECK(model.regs[0x61002c] == 0 && model.regs[0x610028] == 0);
  display.disengage_display();
  CHECK(model.scanout[0] == 0);
}

static void test_volta_turing(DisplayClass cls, Family family, uint32_t chipset) {
  FakeMemory mem;
  Model model(cls, mem);
  model.unown_windows(2);
  model.firmware_surface(1, 0, 1024, 768, 4096, 2);
  Firmware fw;
  NvNativeDisplay display(model, mem, chip_of(family, chipset), kQuick);
  ByteView view;
  CHECK(display.engage_display(fw.fb(mem), &view));
  CHECK(model.errors == 0);
  const uint64_t fb = display.framebuffer_offset();
  CHECK(model.window_scanout[2] == fb);
  // ownership and instance memory
  CHECK((model.regs[0x6254e8] & 2) == 0);
  CHECK(model.regs[0x610010] == 0x9 && (uint64_t{model.regs[0x610014]} << 16) >= kFirstAllocation);
  CHECK(model.write_index(0x6254e8) < model.write_index(0x640008));       // after the handshake, unlike before Volta
  CHECK(model.regs[0x640008] == (cls == DisplayClass::Tu102 ? 0x21u : 0x1234u));
  // the core channel and window 2's channel (control slot 3)
  CHECK(model.wrote(0x610b28, 1) && model.wrote(0x610b2c, 0x40));
  CHECK(model.regs[0x6104e0] == 0x13 && model.regs[0x6104e0 + 3 * 4] == 0x13);
  CHECK(model.regs[0x611cf0] == 0x187 && model.regs[0x611cec] == (0xfu << 16 | 1) && model.regs[0x611ce8] == 0xff && model.regs[0x611ce4] == 0xff);
  CHECK(model.regs[0x611cc0 + 3 * 4] == 4 && model.wrote(0x611db0, 0) && model.wrote(0x611da4, 0));
  CHECK((model.regs[0x610b24 + 3 * 0x10] & 3) == 1);
  // the window's methods: notifier, surface, UPDATE
  const Model::Chan& w = model.win[2];
  CHECK(Model::has_method(w, 0x021c, 0xf0000000));
  CHECK(Model::has_method(w, 0x0260, static_cast<uint32_t>(fb >> 8)));
  CHECK(Model::has_method(w, 0x0240, 0xf0000001));
  CHECK(Model::has_method(w, 0x0230, 4096 / 64));
  CHECK(Model::has_method(w, 0x0224, 768u << 16 | 1024));
  CHECK(Model::has_method(w, 0x0370, 0) && Model::has_method(w, 0x0374, 0));
  CHECK(model.ctxdma_word0 == 0x05);
  CHECK(w.methods.back().first == 0x0200 && w.methods.back().second == 1);
  CHECK(model.core.methods.empty());     // the core channel had nothing to say
  display.disengage_display();
  CHECK(model.window_scanout[2] == 0);
  CHECK(mem.released.size() == 1);
}

static void test_gp102_takeover() {
  for (const uint32_t chipset : {0x130u, 0x132u, 0x134u, 0x138u}) {
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.pascal_gp102 = chipset != 0x130;       // (GP100 is gf119_disp_core's)
    model.firmware_surface(0, 0, 1024, 768, 4096);
    Firmware fw;
    NvNativeDisplay display(model, mem, chip_of(Family::Pascal, chipset), kQuick);
    ByteView view;
    CHECK(display.engage_display(fw.fb(mem), &view));
    CHECK(model.scanout[0] == display.framebuffer_offset() && model.errors == 0 && model.ctxdma_word0 == 0x09);
    const uint32_t push = chipset == 0x130 ? 0x610494 : 0x611494;
    CHECK((model.regs[push] & 3) == 1 && model.regs[push + 4] == 0x00010000 && model.regs[push + 8] == 1);
    CHECK(model.write_index(chipset == 0x130 ? 0x611494 : 0x610494) < 0 && model.regs[0x610490] == 0x01000013);
  }
}

static void test_fermi_tesla_takeover() {
  FakeMemory mem;
  Model model(DisplayClass::Nv50, mem);
  model.fermi = true;
  model.firmware_surface(0, 0, 1024, 768, 4096);
  model.regs[0x61e000 + 2 * 0x800] = 0x77;
  Firmware fw;
  NvNativeDisplay display(model, mem, chip_of(Family::Fermi, 0xc0), kQuick);
  ByteView view;
  CHECK(display.engage_display(fw.fb(mem), &view));
  CHECK(model.scanout[0] == display.framebuffer_offset() && model.errors == 0);
  CHECK(model.ctxdma_word0 == 0x0009003d);
  CHECK(model.regs[0x6101f0 + 2 * 4] == 0x77);
}

// The takeover is refused, and the firmware's picture and surface are as they were, when an assumption it rests on does not hold.
static void test_takeover_safeguards() {
  const Firmware fw;
  ByteView view;
  {   // BAR1 does not show VRAM where it is thought to: found before anything but the PRAMIN window and the flush was written
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.bar1_shift = 0x200000;
    model.regs[0x001700] = 0x1230;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "window on video memory") != nullptr);
    for (auto& w : model.writes) CHECK(w.first == 0x001700 || w.first == 0x070000);
    CHECK(model.regs[0x001700] == 0x1230 && fw.intact(mem) && mem.allocations == mem.releases);
  }
  {   // the same when the firmware's picture is not given: the new framebuffer is looked at by itself
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.bar1_shift = 0x200000;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    NvFirmwareFramebuffer blind = fw.fb(mem);
    blind.pixels = ByteView();
    CHECK(!display.engage_display(blind, &view) && strstr(display.display_status(), "window on video memory") != nullptr);
    CHECK(model.core.methods.empty() && mem.allocations == mem.releases);
  }
  {   // the firmware's surface is not where its framebuffer is (an offset relative to some context DMA)
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0x100000, 1024, 768, 4096);
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    for (auto& w : model.writes) CHECK(w.first == 0x001700 || w.first == 0x070000);
    CHECK(fw.intact(mem));
  }
  for (const DisplayClass cls : {DisplayClass::Nv50, DisplayClass::Gf119, DisplayClass::Tu102}) {
    const Chip chip = cls == DisplayClass::Nv50 ? chip_of(Family::Tesla, 0x92) : cls == DisplayClass::Gf119 ? chip_of(Family::Kepler, 0xe4) : chip_of(Family::Turing, 0x162);
    {   // a head that does not run
      FakeMemory mem;
      Model model(cls, mem);
      if (!model.pre()) model.unown_windows(0);
      model.firmware_surface(0, 0, 1024, 768, 4096);
      model.raster_stopped = true;
      NvNativeDisplay display(model, mem, chip, kQuick);
      CHECK(!display.engage_display(fw.fb(mem), &view) && strstr(display.display_status(), "scan out") != nullptr);
      CHECK(mem.allocations == mem.releases && fw.intact(mem));
    }
    {   // bringing the channel up reset its state: an UPDATE would arm that
      FakeMemory mem;
      Model model(cls, mem);
      if (!model.pre()) model.unown_windows(0);
      model.firmware_surface(0, 0, 1024, 768, 4096);
      if (model.pre()) model.core.arm[cls == DisplayClass::Nv50 ? 0x814 : 0x414] = model.core.assy[cls == DisplayClass::Nv50 ? 0x814 : 0x414] = 806u << 16 | 1344;
      else model.win[0].arm[0x2ec] = model.win[0].assy[0x2ec] = 0x10;
      model.assembly_lost = true;
      NvNativeDisplay display(model, mem, chip, kQuick);
      CHECK(!display.engage_display(fw.fb(mem), &view) && strstr(display.display_status(), "any more") != nullptr);
      CHECK(model.core.updates == 0 && model.win[0].updates == 0 && fw.intact(mem));
    }
    {   // a colour table or a cursor of the firmware's
      FakeMemory mem;
      Model model(cls, mem);
      if (!model.pre()) model.unown_windows(0);
      model.firmware_surface(0, 0, 1024, 768, 4096);
      const uint32_t lut = cls == DisplayClass::Nv50 ? 0x840 : cls == DisplayClass::Gf119 ? 0x448 : 0x444;
      Model::Chan& c = model.pre() ? model.core : model.win[0];
      c.arm[lut] = c.assy[lut] = model.pre() ? 0x80000000u : 0x3u;
      NvNativeDisplay display(model, mem, chip, kQuick);
      CHECK(!display.engage_display(fw.fb(mem), &view) && strstr(display.display_status(), "colour table") != nullptr);
      CHECK(model.core.updates == 0 && model.win[0].updates == 0);
    }
    {   // the head stops with the new surface: the firmware's is sent again
      FakeMemory mem;
      Model model(cls, mem);
      if (!model.pre()) model.unown_windows(0);
      model.firmware_surface(0, 0, 1024, 768, 4096);
      model.raster_stops_after_update = true;
      NvNativeDisplay display(model, mem, chip, kQuick);
      CHECK(!display.engage_display(fw.fb(mem), &view) && strstr(display.display_status(), "scan out") != nullptr);
      CHECK((model.pre() ? model.scanout[0] : model.window_scanout[0]) == 0 && fw.intact(mem) && model.errors == 0);
    }
  }
}

static void test_timeouts() {
  Firmware fw;
  ByteView view;
  {
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.vbios_never_releases = true;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "VBIOS") != nullptr);
    CHECK(mem.allocations == mem.releases);      // the framebuffer went back
  }
  {
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.never_start = true;
    NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(engine.probe() == DisplayStatus::Ok);
    CHECK(engine.claim() == DisplayStatus::ChannelTimeout);
  }
  {
    FakeMemory mem;
    Model model(DisplayClass::Gv100, mem);
    model.unown_windows(0);
    model.firmware_surface(0, 0, 1024, 768, 4096, 0);
    model.never_start = true;
    NvDisplayEngine engine(model, mem, chip_of(Family::Volta, 0x140), kQuick);
    CHECK(engine.probe() == DisplayStatus::Ok);
    CHECK(engine.claim(0) == DisplayStatus::ChannelTimeout);
  }
  {   // the engine never fetches: PUT moves, GET does not
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.never_fetch = true;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "push buffer") != nullptr);
    CHECK(model.scanout[0] == ~0ull && model.core.arm[0x460] == 0);
  }
  {   // fetched and armed, but the notifier never comes: the old surface is sent back
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.never_notify = true;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "complete") != nullptr);
    CHECK(model.core.arm[0x460] == 0 && model.scanout[0] == 0);
    CHECK(mem.released.size() == 1);
  }
  {   // the engine takes the methods and notifies, but the armed state does not change
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.never_latch = true;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "take") != nullptr);
  }
}

static void test_refusals() {
  Firmware fw;
  ByteView view;
  {
    FakeMemory mem;
    mem.fail = true;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view));
    CHECK(strstr(display.display_status(), "video memory") != nullptr);
    NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(engine.probe() == DisplayStatus::Ok && engine.claim() == DisplayStatus::NoMemory);
  }
  {   // a block-linear firmware surface is not taken over
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    model.core.arm[0x46c] = 4096;
    NvNativeDisplay display(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(!display.engage_display(fw.fb(mem), &view) && model.writes.empty());
  }
  {   // a GPU that reads all ones
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.regs[0x022448] = 0xffffffff;
    NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    CHECK(engine.probe() == DisplayStatus::NoHeads);
  }
  {   // bad surfaces and operations before claim
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.firmware_surface(0, 0, 1024, 768, 4096);
    NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
    ScanoutSurface s;
    CHECK(engine.probe() == DisplayStatus::Ok && engine.armed_surface(0, &s));
    CHECK(engine.set_surface(0, s) == DisplayStatus::NotClaimed);
    CHECK(engine.claim() == DisplayStatus::Ok);
    ScanoutSurface bad = s;
    bad.offset = 0x123;
    CHECK(engine.set_surface(0, bad) == DisplayStatus::UnsupportedSurface);
    bad = s;
    bad.pitch_bytes = 4000;
    CHECK(engine.set_surface(0, bad) == DisplayStatus::UnsupportedSurface);
    CHECK(engine.set_surface(7, s) == DisplayStatus::BadArgument);
    // the push buffer wraps around many times
    s.context_dma = NvDisplayEngine::vram_handle();
    for (uint32_t i = 0; i < 200; ++i) {
      s.offset = (i & 1) ? 0x400000 : 0x800000;
      CHECK(engine.set_surface(0, s) == DisplayStatus::Ok);
    }
    CHECK(model.core.jumps >= 2 && model.scanout[0] == 0x400000 && model.errors == 0);
    // batches of every size, so that they end at every distance from the end of the push buffer (its last 12 words are never used)
    for (uint32_t i = 0; i < 400; ++i) {
      MethodList list;
      for (uint32_t j = 0; j < 1 + i % 23; ++j) CHECK(list.add(0x0e00 + j * 8, i));
      CHECK(engine.core_update(list) == DisplayStatus::Ok);
    }
    CHECK(model.core.jumps >= 10 && model.errors == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Milestone B
// ---------------------------------------------------------------------------------------------------------------------------------------
static DisplayTiming mode_1080p() {
  DisplayTiming t;
  t.clock_khz = 148500;
  t.hdisplay = 1920; t.hsync_start = 2008; t.hsync_end = 2052; t.htotal = 2200;
  t.vdisplay = 1080; t.vsync_start = 1084; t.vsync_end = 1089; t.vtotal = 1125;
  return t;
}

static void test_timings() {
  HeadRaster r;
  DisplayTiming fast = mode_1080p();
  fast.clock_khz = 4000000;                              // past what the 32-bit clock methods hold
  CHECK(!compute_head_raster(fast, &r));
  CHECK(compute_head_raster(mode_1080p(), &r));
  CHECK(r.h_total == 2200 && r.h_sync_end == 43 && r.h_blank_end == 191 && r.h_blank_start == 2111);
  CHECK(r.v_total == 1125 && r.v_sync_end == 4 && r.v_blank_end == 40 && r.v_blank_start == 1120);
  CHECK(r.v_blank2_start == 1 && r.v_blank2_end == 0 && r.blank_us == 637);
  CHECK(r.raster_size() == (1125u << 16 | 2200) && r.blank_start() == (1120u << 16 | 2111));

  DisplayTiming t;
  t.clock_khz = 74250;
  t.hdisplay = 1280; t.hsync_start = 1390; t.hsync_end = 1430; t.htotal = 1650;
  t.vdisplay = 720; t.vsync_start = 725; t.vsync_end = 730; t.vtotal = 750;
  CHECK(compute_head_raster(t, &r));
  CHECK(r.h_sync_end == 39 && r.h_blank_end == 259 && r.h_blank_start == 1539);
  CHECK(r.v_sync_end == 4 && r.v_blank_end == 24 && r.v_blank_start == 744 && r.blank_us == 622);

  DisplayTiming i = mode_1080p();      // 1080i
  i.clock_khz = 74250;
  i.vsync_end = 1094;
  i.interlaced = true;
  CHECK(compute_head_raster(i, &r));
  CHECK(r.v_sync_end == 4 && r.v_blank_end == 19 && r.v_blank_start == 559 && r.blank_us == 592);
  CHECK(r.v_blank2_end == 581 && r.v_blank2_start == 1121 && r.v_total == 1125 && r.interlaced);

  DisplayTiming bad = mode_1080p();
  bad.hsync_end = bad.hsync_start;
  CHECK(!compute_head_raster(bad, &r));
  bad = mode_1080p();
  bad.clock_khz = 0;
  CHECK(!compute_head_raster(bad, &r));
  bad = mode_1080p();
  bad.vtotal = 1000;
  CHECK(!compute_head_raster(bad, &r));
}

static void test_routes() {
  DcbOutput tmds;
  tmds.type = DcbOutputType::Tmds;
  tmds.heads = 0x3;
  tmds.or_mask = 0x4;
  tmds.sorconf_link = 3;
  OutputRoute r;
  CHECK(route_output(tmds, 0xf, 0xf, 1, 297000, &r) && r.sor == 2 && r.head == 1 && r.protocol == 0x5 && r.link == 3);
  CHECK(route_output(tmds, 0xf, 0xf, 3, 108000, &r) && r.head == 0 && r.protocol == 0x1 && r.link == 1);
  DcbOutput dp;
  dp.type = DcbOutputType::Dp;
  dp.heads = 0xf;
  dp.or_mask = 0x2;
  dp.sorconf_link = 2;
  CHECK(route_output(dp, 0xf, 0xf, 2, 148500, &r) && r.sor == 1 && r.head == 2 && r.protocol == 0x9 && r.link == 2 && r.dp);
  CHECK(!route_output(dp, 0x1, 0xf, 0, 148500, &r));     // its SOR is not there
  dp.heads = 0x10;
  CHECK(!route_output(dp, 0xf, 0xf, 0, 148500, &r));     // nor a head it may use
  DcbOutput analog;
  analog.type = DcbOutputType::Analog;
  analog.heads = 1;
  analog.or_mask = 1;
  CHECK(!route_output(analog, 0xf, 0xf, 0, 148500, &r));
}


static void test_modeset_tmds() {
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe4), kQuick);
  CHECK(engine.probe() == DisplayStatus::Ok);
  Clock clock;
  OutputBios bios;
  NvModeSetter setter(engine, &clock, nullptr, nullptr, &bios);
  NvModeSetter::Request req;
  req.output.type = DcbOutputType::Tmds;
  req.output.heads = 0x3;
  req.output.or_mask = 0x2;
  req.output.sorconf_link = 1;
  req.head = 1;
  req.timing = mode_1080p();
  req.surface.offset = 0x1000000;
  req.surface.width = 1920;
  req.surface.height = 1080;
  req.surface.pitch_bytes = 7680;
  req.surface.format = 0xcf;
  req.surface.pitch_linear = true;
  CHECK(setter.set_mode(req) == DisplayStatus::Ok);
  CHECK(model.errors == 0);
  CHECK(setter.supervisor_stages() == 7 && model.super_acks == 3);
  CHECK(clock.calls.size() == 1 && clock.calls[0].first == 1 && clock.calls[0].second == 148500);
  const uint32_t h = 0x300;
  CHECK(model.core.arm[0x0200 + 0x20] == (0x2u | 0x1u << 8));             // SOR 1 owned by head 1, single TMDS A
  CHECK(model.core.arm[0x0404 + h] == 0);                                 // nv50_sor_atomic_enable: no depth for TMDS
  CHECK(model.core.arm[0x0498 + h] == 0x40000 && model.core.arm[0x0490 + h] == 0 && model.core.arm[0x0448 + h] == 0);   // procamp, dither, LUT
  CHECK(model.core.arm.count(0x045c + h) && model.core.arm.count(0x042c + h) && !model.core.arm.count(0x0430 + h));
  // the SOR powered before the mode (nv50_sor_power); no off script (nothing was lit), then the on scripts of 2.2 and 3.0
  CHECK(model.wrote(0x61c004 + 0x800, 0x80000001) && model.write_index(0x61c004 + 0x800) < model.write_index(0x6101d0));
  CHECK(bios.order() == "34" && bios.calls[0].head == 1 && bios.calls[0].sor == 1 && bios.calls[0].link == 1 && bios.calls[0].code_or_protocol == 1 &&
        bios.calls[0].flags == 0 && bios.calls[0].khz == 148500);
  CHECK(model.write_index(0x612308) < 0 && model.write_index(0x612408) < 0);   // no crossbar on Kepler
  CHECK(model.core.arm[0x0408 + h] == (0x31ec6000u | 1u << 25));
  CHECK(model.core.arm[0x0414 + h] == (1125u << 16 | 2200) && model.core.arm[0x0418 + h] == (4u << 16 | 43));
  CHECK(model.core.arm[0x041c + h] == (40u << 16 | 191) && model.core.arm[0x0420 + h] == (1120u << 16 | 2111) && model.core.arm[0x0424 + h] == 1);
  CHECK(model.core.arm[0x0450 + h] == 148500000u && model.core.arm[0x0454 + h] == 0x00200000 && model.core.arm[0x0458 + h] == 148500000u);
  CHECK(model.core.arm[0x04b8 + h] == (1080u << 16 | 1920) && model.core.arm[0x04c8 + h] == (1080u << 16 | 1920));
  CHECK(model.scanout[1] == 0x1000000);
  CHECK((model.regs[0x612300 + 0x800] & 0x007c0707) == 0x0au << 18);
  CHECK(model.regs[0x6101d4 + 0x800] == 0 && (model.regs[0x6100ac] & 7) == 0);
  // another mode on the lit output: its off scripts in 1.0 and 2.0 first
  bios.calls.clear();
  req.timing.clock_khz = 148352;
  CHECK(setter.set_mode(req) == DisplayStatus::Ok && bios.order() == "1234" && bios.calls[0].head == 1 && bios.calls[0].sor == 1 && bios.calls[3].khz == 148352);
  // a SOR whose power change never finishes: nothing is sent
  const uint32_t updates = model.core.updates;
  model.sor_power_stuck = true;
  CHECK(setter.set_mode(req) == DisplayStatus::NotLatched && model.core.updates == updates);
  model.sor_power_stuck = false;
  // an unsupported depth, a surface of the wrong size
  req.depth_bpp = 16;
  CHECK(setter.set_mode(req) == DisplayStatus::BadArgument);
  req.depth_bpp = 24;
  req.surface.width = 1280;
  CHECK(setter.set_mode(req) == DisplayStatus::UnsupportedSurface);
  // NV50 mode setting is not done
  FakeMemory nv50_mem;
  Model nv50(DisplayClass::Nv50, nv50_mem);
  NvDisplayEngine ne(nv50, nv50_mem, chip_of(Family::Tesla, 0x50), kQuick);
  CHECK(ne.probe() == DisplayStatus::Ok);
  NvModeSetter ns(ne, &clock, nullptr, nullptr);
  CHECK(ns.set_mode(req) == DisplayStatus::NotImplemented && nv50.writes.empty());
}

// Volta, Turing and GA102 from scratch: the core methods at the c37d offsets (head 1 at 0x2400), the windows' owners and usage bounds, the
// supervisor at 0x611c30 / 0x6107a8, then the image on window 2 (head 1's first) and its immediate channel; disable takes it all off again.
static void test_modeset_window_classes(DisplayClass cls, Family family, uint32_t chipset) {
  FakeMemory mem;
  Model model(cls, mem);
  NvDisplayEngine engine(model, mem, chip_of(family, chipset, family != Family::Ampere), kQuick);
  CHECK(engine.probe() == DisplayStatus::Ok && engine.display_class() == cls);
  Clock clock;
  NvModeSetter setter(engine, &clock, nullptr, nullptr);
  NvModeSetter::Request req;
  req.output.type = DcbOutputType::Tmds;
  req.output.heads = 0x3;
  req.output.or_mask = 0x2;
  req.output.sorconf_link = 1;
  req.head = 1;
  req.timing = mode_1080p();
  req.timing.hsync_negative = true;
  req.surface.offset = 0x1000000;
  req.surface.width = 1920;
  req.surface.height = 1080;
  req.surface.pitch_bytes = 7680;
  req.surface.format = 0xe6;
  req.surface.pitch_linear = true;
  CHECK(setter.set_mode(req) == DisplayStatus::Ok);
  CHECK(model.errors == 0);
  CHECK(engine.claimed_window() == 2 && model.regs[0x6104e0 + 3 * 4] == 0x13);   // window 2's channel (ctrl slot 3)
  CHECK(model.regs[0x6104e0 + (33 + 2) * 4] == 0x13 && (model.regs[0x610b24 + 35 * 0x10] & 3) == 1);   // its immediate channel
  CHECK(setter.supervisor_stages() == 7 && model.super_acks == 3 && (model.regs[0x611c30] & 7) == 0 && model.regs[0x6107ac + 4] == 0);
  CHECK(clock.calls.size() == 1 && clock.calls[0].first == 1 && clock.calls[0].second == 148500);
  const bool c37d = cls == DisplayClass::Gv100;
  const uint32_t h = 0x400;
  CHECK(model.core.arm[0x0300 + 0x20] == (0x2u | 0x1u << 8));                 // SOR 1: head 1, TMDS A
  CHECK(model.core.arm[0x2004 + h] == ((c37d ? 0u : 0xfc000000u) | 1u << 2 | 4u << 4));   // no CRC, negative hsync, 24 bpp
  CHECK(model.core.arm[0x2000 + h] == (c37d ? 0x80004000u : 0u));              // procamp: c37d's saturation, c57d+ none
  CHECK(model.core.arm[0x2064 + h] == (1125u << 16 | 2200) && model.core.arm[0x2068 + h] == (4u << 16 | 43));
  CHECK(model.core.arm[0x206c + h] == (40u << 16 | 191) && model.core.arm[0x2070 + h] == (1120u << 16 | 2111) && model.core.arm[0x2074 + h] == 1);
  CHECK(model.core.arm[0x200c + h] == 148500000u && model.core.arm[0x2028 + h] == 148500000u);
  CHECK(model.core.arm[0x2030 + h] == (c37d ? 0x124u : 0x1114u));
  CHECK(model.core.arm[0x204c + h] == (1080u << 16 | 1920) && model.core.arm[0x2058 + h] == (1080u << 16 | 1920));
  CHECK(!model.core.arm.count(0x205c + h) && !model.core.arm.count(0x2060 + h));   // headc37d_view sends the two above only
  CHECK(model.core.arm.count(0x2018 + h) && model.core.arm.count((c37d ? 0x20ac : 0x2288) + h) && model.core.arm[0x2018 + h] == 0);
  for (uint32_t w = 0; w < 8; ++w) {
    CHECK(model.core.arm[0x1000 + w * 0x80] == w / 2);
    CHECK(model.core.arm[0x1004 + w * 0x80] == (c37d ? 0x1fu : 0x0fu) && model.core.arm[0x1010 + w * 0x80] == (c37d ? 0x00127fffu : 0x00117fffu));
  }
  // the window: present control, composition, the image; armed after the core's UPDATE
  const Model::Chan& w = model.win[2];
  CHECK(w.arm.at(0x0308) == 1 && w.arm.at(0x02ec) == 0xff0u && w.arm.at(0x02f0) == 0xffu && w.arm.at(0x02f4) == 0x4422u);
  for (const uint32_t key : {0x02f8, 0x02fc, 0x0300, 0x0304}) CHECK(w.arm.at(key) == 0xffff0000u);
  if (c37d) CHECK(w.arm.at(0x02b8) == 0 && !w.arm.count(0x0400));
  else {
    const uint32_t identity[12] = {0x10000, 0, 0, 0, 0, 0x10000, 0, 0, 0, 0, 0x10000, 0};
    for (uint32_t i = 0; i < 12; ++i) CHECK(w.arm.at(0x0400 + i * 4) == identity[i]);
    CHECK(w.arm.at(0x0444) == 0);
  }
  CHECK(w.arm.at(0x0224) == (1080u << 16 | 1920) && w.arm.at(0x0228) == (cls == DisplayClass::Ga102 ? 0u : 1u << 4) && w.arm.at(0x022c) == 0xe6u && w.arm.at(0x0230) == 7680u / 64);
  CHECK(w.arm.at(0x0240) == 0xf0000001u && w.arm.at(0x0260) == 0x1000000u >> 8 && w.arm.at(0x0298) == (1080u << 16 | 1920));
  CHECK(model.window_scanout[2] == 0x1000000);
  CHECK(model.win[Model::kWimm + 2].updates == 1 && Model::has_method(model.win[Model::kWimm + 2], 0x0208, 0));
  int core_update = -1, window_update = -1;
  for (size_t i = 0; i < model.writes.size(); ++i) {
    if (model.writes[i].first == 0x680000 && core_update < 0) core_update = static_cast<int>(i);
    if (model.writes[i].first == 0x690000 + 2 * 0x1000) window_update = static_cast<int>(i);
  }
  CHECK(core_update >= 0 && window_update > core_update);                     // the window after the core
  // the SOR's clock in supervisor 2.2: gf119_sor_clock before GA102, ga102_sor_clock (0x00ec00) on it
  if (cls == DisplayClass::Ga102) CHECK(model.wrote(0x00ec04 + 0x10, 0) && model.wrote(0x00ec08 + 0x10, 0) && (model.regs[0x612300 + 0x800] & 0x007c0000) == 0);
  else CHECK((model.regs[0x612300 + 0x800] & 0x007c0707) == 0x0au << 18);
  // the RAMHT is 8 KiB: the window's context DMAs come after it
  CHECK(engine.vram_handle() == 0xf0000001u);

  // disable: the window's image off, the SOR let go through the supervisor
  CHECK(setter.disable(1, 1) == DisplayStatus::Ok);
  CHECK(model.win[2].arm.at(0x0240) == 0 && model.window_scanout[2] == 0 && model.core.arm[0x0300 + 0x20] == 0 && model.super_acks == 6);
  CHECK(model.errors == 0);
  // another head while window 2 is the one claimed: refused (one window channel)
  req.head = 0;
  req.output.heads = 0x1;
  CHECK(setter.set_mode(req) == DisplayStatus::NotImplemented);
  engine.shutdown();
  CHECK((model.regs[0x610b00 + 35 * 0x10] & 3) == 0 && (model.regs[0x610b00 + 3 * 0x10] & 3) == 0);   // both window channels stopped
}

// The per-class SOR DP registers: lane order, TX_PU width, Turing's link enables, GA102's rate index.
static void test_sor_variants() {
  Sink sink;
  Dpcd::Capabilities caps;
  CHECK(Dpcd::read_capabilities(sink, false, &caps));
  DcbOutput dp;
  dp.type = DcbOutputType::Dp;
  const struct { DisplayClass cls; uint32_t chipset; SorVariant want; } chips[] = {
      {DisplayClass::Gf119, 0xd7, SorVariant::Gf119},  {DisplayClass::Gf119, 0xd9, SorVariant::Gf119},  {DisplayClass::Gf119, 0x108, SorVariant::Gf119},
      {DisplayClass::Gf119, 0x117, SorVariant::Gm107}, {DisplayClass::Gf119, 0x118, SorVariant::Gm107}, {DisplayClass::Gf119, 0x120, SorVariant::Gm200},
      {DisplayClass::Gf119, 0x138, SorVariant::Gm200}, {DisplayClass::Gv100, 0x140, SorVariant::Gm200}, {DisplayClass::Tu102, 0x164, SorVariant::Tu102},
      {DisplayClass::Ga102, 0x172, SorVariant::Ga102}};
  for (const auto& c : chips) CHECK(sor_variant(c.cls, c.chipset) && *sor_variant(c.cls, c.chipset) == c.want);
  CHECK(!sor_variant(DisplayClass::Gf119, 0) && !sor_variant(DisplayClass::Gf119, 0x1ff) && !sor_variant(DisplayClass::Nv50, 0x50));
  const DpDriveTable drive = test_drive_table();
  CHECK(ga102_link_rate_index(0x06) && *ga102_link_rate_index(0x06) == 0 && *ga102_link_rate_index(0x14) == 2 && *ga102_link_rate_index(0x1e) == 3);
  CHECK(*ga102_link_rate_index(0x0c) == 6 && !ga102_link_rate_index(0x0b));
  for (const SorVariant v : {SorVariant::Gf119, SorVariant::Gm107, SorVariant::Gm200, SorVariant::Tu102, SorVariant::Ga102}) {
    FakeMemory mem;
    Model model(v < SorVariant::Tu102 ? DisplayClass::Gf119 : DisplayClass::Tu102, mem);
    NvSorDp sor(model, 1, 1, drive, kQuick, v);
    const DpTrainResult r = train_dp_link(sink, sor, caps, dp, 148500ull * 3);
    CHECK(r.trained && r.bandwidth_code == 0x14 && r.lanes == 4);
    const uint32_t clk = model.regs[0x612300 + 0x800];
    CHECK(((clk >> 18) & 0x1f) == (v == SorVariant::Ga102 ? 2u : 0x14u));          // GA102: HBR2 is index 2
    const bool tu = v == SorVariant::Tu102 || v == SorVariant::Ga102;
    CHECK(((clk & 0x30000) == 0x10000) == tu && ((model.regs[0x61c10c + 0x800] & 3) == 1) == tu);
    CHECK((model.regs[0x61c10c + 0x800] & 0x001f0000) == 0x000f0000);
    // lane 0's drive: byte 2 on GF119 (lanes 2,1,0,3), byte 0 from GM200 on; TX_PU 8 bits / 4 bits
    const uint32_t current = model.regs[0x61c118 + 0x800], enable = model.regs[0x61c130 + 0x800];
    CHECK(current != 0);
    CHECK((enable & 0xf) == 0xf);                                                   // all four lanes powered
    CHECK((enable & 0xff00) == (v == SorVariant::Gf119 || v == SorVariant::Gm107 ? 0x5200u : 0x0200u));
    // one lane's drive alone: byte 2 for lane 0 on GF119 and Kepler, byte 0 from GM107 on (gf119/gm107_sor_dp.lanes)
    const uint32_t byte = v == SorVariant::Gf119 ? 16 : 0;
    CHECK(sor.set_link(0x0a, 1, true));
    sor.set_drive(0x01 | 1 << 3);                                                   // swing 1, pre-emphasis 1
    CHECK(((model.regs[0x61c118 + 0x800] >> byte) & 0xff) == 0x12 && ((model.regs[0x61c120 + 0x800] >> byte) & 0xff) == 0x91);
    sor.set_drive(0x03 | 3 << 3);                                                   // more than level 3 of both: the swing gives way
    CHECK(((model.regs[0x61c118 + 0x800] >> byte) & 0xff) == 0x04);
    // link B's pattern: its own register from GM107 on, link A's before; the other link registers are + 0x80
    NvSorDp link_b(model, 1, 2, drive, kQuick, v);
    model.regs[0x61c110 + 0x800] = model.regs[0x61c12c + 0x800] = 0;
    CHECK(link_b.set_link(0x0a, 2, false) && link_b.set_pattern(1));
    CHECK(model.regs[0x61c110 + 0x800] == (v == SorVariant::Gf119 ? 0x01010101u : 0u) && model.regs[0x61c12c + 0x800] == (v == SorVariant::Gf119 ? 0u : 0x01010101u));
    CHECK((model.regs[0x61c18c + 0x800] & 0x001f0000) == 0x00030000);
  }
  // GA102 refuses a rate it has no index for (the trainer then goes on to the next)
  FakeMemory mem;
  Model model(DisplayClass::Ga102, mem);
  NvSorDp sor(model, 0, 1, drive, kQuick, SorVariant::Ga102);
  CHECK(!sor.set_link(0x0b, 4, false) && sor.set_link(0x0a, 2, true) && sor.bandwidth_code() == 0x0a);
  CHECK(((model.regs[0x612300] >> 18) & 0x1f) == 1);
}

static void test_dp_training_fallback() {
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  NvDisplayEngine engine(model, mem, chip_of(Family::Pascal, 0x134), kQuick);
  CHECK(engine.probe() == DisplayStatus::Ok);
  Sink sink;
  sink.broken[0x14] = 0xf;      // HBR2 never trains
  sink.broken[0x0a] = 0xc;      // HBR: lanes 2 and 3 are bad
  sink.broken[0x06] = 0xc;
  const Dpcd::Capabilities caps = [&] {
    Dpcd::Capabilities c;
    CHECK(Dpcd::read_capabilities(sink, false, &c));
    return c;
  }();
  CHECK(caps.valid && caps.max_lanes == 4 && caps.max_link_rate_code == 0x14);
  DcbOutput dp;
  dp.type = DcbOutputType::Dp;
  const DpDriveTable drive = test_drive_table();
  NvSorDp sor(model, 0, 1, drive, kQuick, SorVariant::Gf119);
  OutputBios bios;
  // 1080p60 at 24 bpp: 445 500 kB/s
  const DpTrainResult r = train_dp_link(sink, sor, caps, dp, 148500ull * 3, &bios);
  CHECK(r.trained && r.bandwidth_code == 0x0a && r.lanes == 2);
  // nouveau_dp_train: the lanes outside, the rates inside (4 x RBR is 648 000 kB/s and is tried before 2 x HBR2)
  CHECK(r.attempts == 5);
  const uint8_t want_bw[] = {0x14, 0x0a, 0x06, 0x14, 0x0a}, want_lanes[] = {4, 4, 4, 2, 2};
  // around each: spread (the sink's DPCD 3 bit 0 is set), before, rate, after
  CHECK(bios.order() == "SbraSbraSbraSbraSbra" && bios.calls[2].code_or_protocol == 0x14 && bios.calls[6].code_or_protocol == 0x0a && bios.calls[2].link == 1);
  for (uint32_t i = 0; i < 5; ++i) CHECK(r.tried_bandwidth[i] == want_bw[i] && r.tried_lanes[i] == want_lanes[i]);
  CHECK((model.regs[0x61c10c] & 0x001f4000) == (0x3u << 16 | 0x4000));
  CHECK(((model.regs[0x612300] >> 18) & 0x1f) == 0x0a);
  CHECK((model.regs[0x61c130] & 0xf) == (1u << 2 | 1u << 1));     // lanes 0 and 1 are bytes 2 and 1
  CHECK(model.regs[0x61c110] == 0x10101010);                       // pattern off at the end
  CHECK(sink.dpcd[0x100] == 0x0a && (sink.dpcd[0x101] & 0x1f) == 2);
  // the DCB entry caps the rate: HBR at most, so HBR2 is never tried
  dp.dp_max_link_rate = 0x0a;
  const DpTrainResult capped = train_dp_link(sink, sor, caps, dp, 148500ull * 3);
  CHECK(capped.trained && capped.tried_bandwidth[0] == 0x0a && capped.attempts == 3);
  // nothing carries 4K60 at 24 bpp once HBR2 is broken
  dp.dp_max_link_rate = 0;
  const DpTrainResult big = train_dp_link(sink, sor, caps, dp, 594000ull * 3);
  CHECK(!big.trained && big.attempts == 1);
  sink.broken.clear();
  sink.broken[0x14] = 0xf;
  sink.broken[0x0a] = 0xf;
  sink.broken[0x06] = 0xf;
  const DpTrainResult none = train_dp_link(sink, sor, caps, dp, 148500ull * 3);
  CHECK(!none.trained && none.last == DpLinkTrainer::Result::ClockRecoveryTries);
}

// GM200 and later: the output's OR bit is a macro, and 0x612308 + macro * 0x100 (link B + 0x80) holds the SOR + 1 and the sublink << 4.
static void test_sor_crossbar() {
  NvModeSetter::Request req;
  req.output.type = DcbOutputType::Tmds;
  req.output.heads = 0x1;
  req.output.or_mask = 0x2;
  req.output.sorconf_link = 1;
  req.timing = mode_1080p();
  req.surface.offset = 0x1000000;
  req.surface.width = 1920;
  req.surface.height = 1080;
  req.surface.pitch_bytes = 7680;
  req.surface.format = 0xe6;
  req.surface.pitch_linear = true;
  struct Case { uint32_t macro0, macro1_a, macro1_b, armed; uint8_t link; uint32_t khz, sor, want_a, want_b; DisplayStatus status; };
  const Case cases[] = {
      {0, 0, 0, ~0u, 1, 148500, 1, 0x02, 0, DisplayStatus::Ok},            // unrouted: the SOR of its own number
      {0, 0x04, 0, ~0u, 1, 148500, 3, 0x04, 0, DisplayStatus::Ok},         // routed by the firmware already: kept
      {0x02, 0, 0, ~0u, 1, 148500, 0, 0x01, 0, DisplayStatus::Ok},         // SOR 1 belongs to another macro: the first free one
      {0x02, 0, 0, 0, 1, 148500, 2, 0x03, 0, DisplayStatus::Ok},           // and SOR 0 is lit
      {0, 0, 0, ~0u, 2, 148500, 1, 0, 0x12, DisplayStatus::Ok},            // link B: the second sublink
      {0, 0, 0, ~0u, 3, 297000, 1, 0x02, 0x12, DisplayStatus::Ok},         // both
      {0, 0x03, 0x14, ~0u, 3, 297000, 1, 0x02, 0x12, DisplayStatus::Ok},   // both, routed apart: routed again
  };
  for (const Case& c : cases) {
    FakeMemory mem;
    Model model(DisplayClass::Gf119, mem);
    model.regs[0x000000] = 0x124000a1;                                      // GM204
    model.regs[0x612308] = c.macro0;
    model.regs[0x612408] = c.macro1_a;
    model.regs[0x612488] = c.macro1_b;
    if (c.armed != ~0u) model.core.arm[0x200 + c.armed * 0x20] = 0x102;
    NvDisplayEngine engine(model, mem, chip_of(Family::Maxwell, 0x124), kQuick);
    CHECK(engine.probe() == DisplayStatus::Ok);
    Clock clock;
    NvModeSetter setter(engine, &clock, nullptr, nullptr);
    req.output.sorconf_link = c.link;
    req.timing.clock_khz = c.khz;
    CHECK(setter.set_mode(req) == c.status && setter.route().sor == c.sor);
    CHECK(model.regs[0x612408] == c.want_a && model.regs[0x612488] == c.want_b && model.regs[0x612308] == c.macro0);
    CHECK((model.core.arm[0x200 + c.sor * 0x20] & 0xf) == 1);
  }
  // every SOR taken
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  model.regs[0x000000] = 0x134000a1;
  for (uint32_t s = 0; s < 4; ++s) model.core.arm[0x200 + s * 0x20] = 0x102;
  NvDisplayEngine engine(model, mem, chip_of(Family::Pascal, 0x134), kQuick);
  CHECK(engine.probe() == DisplayStatus::Ok);
  NvModeSetter setter(engine, nullptr, nullptr, nullptr);
  CHECK(setter.set_mode(req) == DisplayStatus::NoOutput && model.write_index(0x612408) < 0);
}

static void test_modeset_edp() {
  FakeMemory mem;
  Model model(DisplayClass::Gf119, mem);
  NvDisplayEngine engine(model, mem, chip_of(Family::Kepler, 0xe7), kQuick);
  CHECK(engine.probe() == DisplayStatus::Ok);
  Clock clock;
  Gpio gpio;
  Sink sink;
  sink.broken[0x14] = sink.broken[0x0a] = sink.broken[0x06] = 0xc;      // nothing trains with four lanes, HBR2 x2 does
  OutputBios bios;
  NvModeSetter setter(engine, &clock, &gpio, &sink, &bios);
  NvModeSetter::Request req;
  req.output.type = DcbOutputType::Dp;
  req.output.heads = 0x1;
  req.output.or_mask = 0x1;
  req.output.sorconf_link = 1;
  req.edp = true;
  req.timing = mode_1080p();
  req.surface.offset = 0x1000000;
  req.surface.width = 1920;
  req.surface.height = 1080;
  req.surface.pitch_bytes = 7680;
  req.surface.format = 0xe6;
  req.surface.pitch_linear = true;
  CHECK(setter.set_mode(req) == DisplayStatus::Ok);
  CHECK(gpio.calls.size() == 1 && gpio.calls[0].first == 0x01 && gpio.calls[0].second);
  CHECK(setter.dp_result().trained && setter.dp_result().bandwidth_code == 0x14 && setter.dp_result().lanes == 2);
  const DpTransferUnit& tu = setter.transfer_unit();
  // nv50_disp_super_2_2 by hand: ratio = 148500 * 24 / 8 / 2 lanes * 100000 / 540000 = 41250; (100000 - ratio) * ratio * 64 / 10^10 + 6 = 21
  CHECK(tu.valid && tu.watermark == 21 && tu.hblank_symbols > 0);
  CHECK(model.core.arm[0x0404] == 5u << 6);                        // DisplayPort has its depth sent
  CHECK(model.regs[0x616620] == tu.hblank_symbols && model.regs[0x616624] == tu.vblank_symbols);
  CHECK(bios.order().substr(bios.order().size() - 6) == "Sbra34" && bios.calls.back().code_or_protocol == 8);
  CHECK((model.regs[0x616610] & 0x0800003f) == (0x08000000 | (tu.watermark & 0x3f)));
  CHECK((model.regs[0x61c10c] & 0x1fc) == 0 && model.write_index(0x61c128) < 0);   // no transfer unit to program from GF119 on
  CHECK(model.delayed_us >= 300000);                               // nvkm_dp_enable
  CHECK(model.core.arm[0x0200] == (0x1u | 0x8u << 8));             // SOR 0, head 0, DP link A
  CHECK(model.errors == 0);
  // without the GPIO the panel cannot be powered
  NvModeSetter no_gpio(engine, &clock, nullptr, &sink, &bios);
  CHECK(no_gpio.set_mode(req) == DisplayStatus::NoOutput);
  // the line already on: left alone, the wait made all the same
  gpio.calls.clear();
  model.delayed_us = 0;
  CHECK(setter.set_mode(req) == DisplayStatus::Ok && gpio.calls.empty() && model.delayed_us >= 300000);
  // a board without drive levels, or no video BIOS at all: refused, and nothing is written
  const size_t before = model.writes.size();
  bios.has_levels = false;
  CHECK(setter.set_mode(req) == DisplayStatus::NoOutput);
  NvModeSetter no_bios(engine, &clock, &gpio, &sink);
  CHECK(no_bios.set_mode(req) == DisplayStatus::NoOutput && model.writes.size() == before);
  bios.has_levels = true;
  // switched off: the off scripts of the lit head, then the link's disable script
  bios.calls.clear();
  CHECK(setter.disable(0, 0, &req.output) == DisplayStatus::Ok && bios.order() == "12d" && model.core.arm[0x0200] == 0);
  // a sink that trains nowhere
  sink.broken[0x14] = sink.broken[0x0a] = sink.broken[0x06] = 0xf;
  CHECK(setter.set_mode(req) == DisplayStatus::LinkTraining && bios.calls.back().dp && bios.calls.back().script == 5);
  // the transfer unit of a mode the link cannot carry
  HeadRaster r;
  CHECK(compute_head_raster(mode_1080p(), &r));
  CHECK(!compute_dp_transfer_unit(r, 0x06, 1, true, 24).valid);
  CHECK(compute_dp_transfer_unit(r, 0x14, 4, true, 24).valid);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_classes();
  test_gf119_takeover();
  test_gf119_clone();
  test_nv50_takeover();
  test_volta_turing(DisplayClass::Gv100, Family::Volta, 0x140);
  test_volta_turing(DisplayClass::Tu102, Family::Turing, 0x164);
  test_modeset_window_classes(DisplayClass::Gv100, Family::Volta, 0x140);
  test_modeset_window_classes(DisplayClass::Tu102, Family::Turing, 0x164);
  test_modeset_window_classes(DisplayClass::Ga102, Family::Ampere, 0x172);
  test_sor_variants();
  test_gp102_takeover();
  test_fermi_tesla_takeover();
  test_takeover_safeguards();
  test_timeouts();
  test_refusals();
  test_timings();
  test_routes();
  test_modeset_tmds();
  test_dp_training_fallback();
  test_sor_crossbar();
  test_modeset_edp();
  if (g_failed) {
    printf("NvDisplayTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvDisplayTest: all passed\n");
  return 0;
}
