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

// The display in a driving NvFermiDevice (NVC0Fermi.md 7.1 step 8 and section 12, 14.1, 14.7; DisplayEvo.md 12.13.2) on the board of
// FakeNvFermiGpu.hpp with the display model of FakeNvFermiDisplay.hpp, single-threaded, on a GF119 (GF119-style EVO2) and a GF104
// (GT215-style EVO1):
//  - bring-up after the other engines: the VBIOS's display tables loaded, the display's objects in instance memory, the scanout area
//    allocated in VRAM and mapped into BAR1 right after the USERD array (the BAR1 page tables translate that address to the area), the
//    picture cleared through the BAR1 view, the head the VBIOS lit taken over, PDISP (PMC bit 26) armed;
//  - the PDISP pass from the device's deferred work (the display's status acknowledged) and the GPIO pass handing the hot-plug edge on to
//    the display (the connectors looked at again);
//  - stop(): the display gone, BAR1 unmapped, nothing left allocated; and a new start (what resume does) bringing it back;
//  - the cases that run without a display: switched off, no BAR1 view, a fused-off display, no VBIOS, a bring-up that fails (the
//    capabilities never come); each with display_status()/display_step(), PDISP not armed and nothing left in BAR1.
#include <map>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiDisplay.hpp"
#include "FakeNvFermiDisplayVbios.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using nvfermitest::FakeFermiBoard;
using nvfermitest::FakeFermiDisplay;
using nvfermitest::FermiDisplayVbios;
using S = NvFermiStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kHpdLine = 11;   // the image's HPD A (DVI-I connector 1)
constexpr uint32_t kPdisp = 1u << 26;

std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac, e[18] = 1, e[19] = 3, e[20] = 0x80;
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  uint8_t* d = &e[0x36];
  d[0] = 14850 & 0xff, d[1] = 14850 >> 8;
  d[2] = 1920 & 0xff, d[3] = 280 & 0xff, d[4] = (1920 >> 8) << 4 | (280 >> 8);
  d[5] = 1080 & 0xff, d[6] = 45, d[7] = (1080 >> 8) << 4;
  d[8] = 88, d[9] = 44, d[10] = 4 << 4 | 5, d[11] = 0, d[17] = 0x1e;
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

struct Edid final : ev::INvEvoEdidSource {
  std::map<uint32_t, std::vector<uint8_t>> by_dcb;
  uint32_t reads = 0;
  uint32_t read_edid(uint32_t dcb_index, const ev::NvEvoDcbOutput&, ByteView out) override {
    ++reads;
    const auto it = by_dcb.find(dcb_index);
    if (it == by_dcb.end()) return 0;
    const size_t n = it->second.size() < out.size() ? it->second.size() : out.size();
    out.first(n).copy_from(ConstByteView(it->second.data(), n));
    return static_cast<uint32_t>(n);
  }
};

struct Links final : ev::INvEvoLinkProvider {
  hardware::IDpcdAux* dpcd(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
  hardware::II2cBus* ddc(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
};

struct Rig {
  Rig(uint16_t chipset, uint16_t device_id, bool light = true)
      : board(chipset, device_id), display(board.bar0, board.time, chipset), bar1(kNvfScanoutBytes, 0x5a) {
    board.host.device = &device;
    board.bar0.regs.poke(kNvfFlatPanelStrap, 0x02400000);   // 27 MHz crystal, flat-panel strap 2
    if (light) display.light();
    display.push_words = [this] {
      NvFermiDisplayEngine* d = device.display_under_lock();
      return d ? d->push_words() : ArrayView<uint32_t>();
    };
    display.sync_words = [this] {
      NvFermiDisplayEngine* d = device.display_under_lock();
      return d ? d->sync_words() : ArrayView<uint32_t>();
    };
    edid.by_dcb[2] = edid_1080p();   // the TMDS output on SOR 1
    config = board.device_config();
    config.vbios.platform = image.view();
    config.vbios.only = vb::NvVbiosShadowKind::Platform;
    config.bar1_scanout = ByteView(bar1.data(), bar1.size());
    config.display_edid = &edid;
    config.display_links = &links;
  }
  // Where BAR1 address `va` lands in VRAM (empty when nothing is mapped there).
  Optional<uint64_t> bar1_translate(uint64_t va) {
    NvFermiMemory* memory = device.memory_under_lock();
    if (memory == nullptr) return {};
    const Optional<nv_memfifo::NvMemFifoTranslation> t = memory->bar1().space.translate(va);
    if (!t.has_value()) return {};
    return t.value().physical;
  }
  FakeFermiBoard board;
  FakeFermiDisplay display;
  NvFermiDevice device{board.arena, display, board.time};
  FermiDisplayVbios image;
  std::vector<uint8_t> bar1;
  Edid edid;
  Links links;
  NvFermiDeviceConfig config;
};

void bring_up(uint16_t chipset, uint16_t device_id) {
  Rig r(chipset, device_id);
  const S started = r.device.start(r.config);
  if (started != S::Ok) printf("start of 0x%x: %s (%s)\n", chipset, r.device.status(), nvf_start_step_name(r.device.failed_step()));
  CHECK(started == S::Ok);
  CHECK(r.device.tier() == NvFermiTier::Driving);
  CHECK(r.device.display_status() == S::Ok && r.device.display_step() == NvFermiDisplayStep::None);
  CHECK(r.device.display_lit() && r.device.display_device() != nullptr);
  ev::NvEvoDisplayDevice* dev = r.device.display_device();
  if (dev == nullptr) return;
  CHECK(dev->width() == 1920 && dev->height() == 1080 && dev->taken_over());
  NvFermiDisplayEngine* d = r.device.display_under_lock();
  CHECK(d != nullptr && d->evo_chip().family == r.display.evo.family);
  if (d == nullptr) return;
  // The objects in instance memory, the core channel running on the board.
  const uint64_t base = r.device.memory_under_lock()->instance().base();
  CHECK(d->instance_block().vram >= base && (d->instance_block().vram & 0xffff) == 0 && d->core_push().vram >= base);
  CHECK(r.display.channel_running() && r.display.caps_requests == 1 && r.display.engine.decode_errors.empty());
  CHECK(r.display.push_word == (1u | static_cast<uint32_t>(d->core_push().vram >> 8)));
  // The scanout area: VRAM, mapped into BAR1 at kNvfBar1Window (9.5), cleared through the BAR1 view, counted in VRAM_USED.
  CHECK(d->scanout_bytes() == kNvfScanoutBytes || d->scanout_bytes() == kNvfScanoutBytes / 2);
  const Optional<uint64_t> at = r.bar1_translate(kNvfBar1Window);
  CHECK(at.has_value() && at.value() == d->scanout_vram());
  const Optional<uint64_t> last = r.bar1_translate(kNvfBar1Window + d->scanout_bytes() - 0x1000);
  CHECK(last.has_value() && last.value() == d->scanout_vram() + d->scanout_bytes() - 0x1000);
  CHECK(r.bar1[0] == 0 && r.bar1[1920 * 4 * 1080 - 1] == 0);
  CHECK(r.device.vram_in_use() >= d->scanout_bytes());
  // PDISP armed with the rest (14.1).
  CHECK((r.device.armed_units() & kPdisp) != 0 && (r.board.bar0.regs.peek(0x000640) & kPdisp) != 0);
  CHECK(StringView(r.device.status()).starts_with("running: PFIFO and channels (polled)"));

  // The PDISP pass from the deferred work: the display's status acknowledged.
  if (r.display.evo2) {
    r.display.engine.bar.poke(0x610088, 0x1);
    r.display.engine.bar.poke(0x61008c, 0x1);
  } else {
    r.display.engine.bar.poke(0x610024, 0x4);   // vblank of head 0
  }
  r.device.poll();
  NvFermiInterruptStats stats = r.device.interrupt_stats();
  CHECK(stats.display == 1 && d->interrupts() == 1);
  if (r.display.evo2) {
    CHECK(r.display.engine.bar.peek(0x61008c) == 0);
    r.display.engine.bar.poke(0x610088, 0);
  } else {
    CHECK(r.display.engine.bar.peek(0x610024) == 0 && d->vblank_events() == 1);
  }
  // The hot-plug edge on line 11: the GPIO pass acknowledges it and hands it to the display, which looks at the connectors again.
  const uint32_t reads = r.edid.reads;
  CHECK((r.board.bar0.regs.peek(FakeFermiDisplay::kGpioEnable) & (1u << kHpdLine)) != 0);
  r.board.bar0.regs.poke(FakeFermiDisplay::kGpioStatus, 1u << kHpdLine);
  r.device.poll();
  stats = r.device.interrupt_stats();
  CHECK(stats.gpio == 1 && stats.hotplug_changes == 1 && d->hotplug_refreshes() == 1 && r.edid.reads > reads);
  CHECK(r.board.bar0.regs.peek(FakeFermiDisplay::kGpioStatus) == 0);
  // An edge on a line nobody watches is acknowledged and changes nothing.
  r.board.bar0.regs.poke(FakeFermiDisplay::kGpioEnable, r.board.bar0.regs.peek(FakeFermiDisplay::kGpioEnable) | 1u << 7);
  r.board.bar0.regs.poke(FakeFermiDisplay::kGpioStatus, 1u << 7);
  r.device.poll();
  CHECK(r.device.interrupt_stats().hotplug_changes == 1 && d->hotplug_refreshes() == 1);

  // stop(): the display goes first; nothing stays mapped or allocated.
  r.device.stop();
  CHECK(r.device.display_device() == nullptr && !r.device.display_lit() && r.device.display_under_lock() == nullptr);
  CHECK(!r.display.channel_running());
  CHECK((r.board.bar0.regs.peek(FakeFermiDisplay::kGpioEnable) & (1u << kHpdLine)) == 0);
  CHECK(r.board.arena.live_heap_allocations() == 0 && r.board.arena.live_device_allocations() == 0);

  // A new start (what resume does after the re-POST) brings the display back over what the VBIOS lit.
  for (uint8_t& b : r.bar1) b = 0x5a;
  CHECK(r.device.start(r.config) == S::Ok && r.device.display_status() == S::Ok && r.device.display_lit());
  CHECK(r.bar1[0] == 0 && r.bar1_translate(kNvfBar1Window).has_value());
  r.device.stop();
  CHECK(r.board.arena.live_heap_allocations() == 0 && r.board.arena.live_device_allocations() == 0);
}

// The device drives without its display, and says why.
void expect_without(Rig& r, S status, NvFermiDisplayStep step) {
  CHECK(r.device.tier() == NvFermiTier::Driving);
  CHECK(r.device.display_status() == status && r.device.display_step() == step);
  CHECK(r.device.display_device() == nullptr && r.device.display_under_lock() == nullptr && !r.device.display_lit());
  CHECK((r.device.armed_units() & kPdisp) == 0 && (r.board.bar0.regs.peek(0x000640) & kPdisp) == 0);
  CHECK(!r.bar1_translate(kNvfBar1Window).has_value());
  CHECK(!r.display.channel_running());
}

void without_display(uint16_t chipset, uint16_t device_id) {
  {
    Rig r(chipset, device_id);
    r.config.display = false;
    CHECK(r.device.start(r.config) == S::Ok);
    expect_without(r, S::Unsupported, NvFermiDisplayStep::None);
  }
  {
    Rig r(chipset, device_id);
    r.config.bar1_scanout = ByteView();
    CHECK(r.device.start(r.config) == S::Ok);
    expect_without(r, S::Unsupported, NvFermiDisplayStep::None);
  }
  {
    // Section 12 / 7.2: the display fuse.
    Rig r(chipset, device_id);
    r.board.bar0.regs.poke(0x022500, 1);
    CHECK(r.device.start(r.config) == S::Ok);
    expect_without(r, S::Unsupported, NvFermiDisplayStep::Identify);
  }
  {
    // No VBIOS image anywhere: the display tables cannot be read.
    Rig r(chipset, device_id);
    r.config.vbios.platform = ConstByteView();
    CHECK(r.device.start(r.config) == S::Ok);
    expect_without(r, S::NoFirmware, NvFermiDisplayStep::Identify);
  }
  {
    // The capabilities never come: the display's bring-up undoes itself after 2 s, the device runs on.
    Rig r(chipset, device_id);
    r.display.answer_caps = false;
    CHECK(r.device.start(r.config) == S::Ok);
    expect_without(r, S::Timeout, NvFermiDisplayStep::Capabilities);
    r.device.stop();
    CHECK(r.board.arena.live_heap_allocations() == 0 && r.board.arena.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  bring_up(0xd9, 0x1040);   // GF119
  bring_up(0xc4, 0x0e22);   // GF104
  without_display(0xd9, 0x1040);
  without_display(0xc4, 0x0e22);
  return nvfermitest::report("NvFermiDeviceDisplayTest");
}
