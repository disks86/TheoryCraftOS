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

// NvFermiDisplayEngine (NVC0Fermi.md 12 and 7.1 step 8; DisplayEvo.md 6.3, 6.5, 7.2, 7.3, 7.5, 12.13.2) on both display styles of the
// family: a GF108 (GT215-style EVO1 display) and a GF119 (GF119-style EVO2 display). The display engine is DisplayEvo's register model
// (FakeNvEvoDisplay: the hand-over, channel control, PUT/GET and the push buffer decode), the VBIOS the synthetic GF108M display image of
// FakeNvFermiDisplayVbios.hpp through the real NvFermiVbios and NvFermiDisplayBios, the memory a small VRAM model here. On top, a model of
// the core channel written from DisplayEvo.md 7.5 steps 4 and 5 and 9.4: GET_CAPABILITIES fills DONE into the notifier the last
// SET_NOTIFIER_CONTROL named, and an UPDATE with NOTIFY writes the core notifier (and on EVO2 copies the assembly state to the armed one).
//
// What is checked, on both styles:
//   - the objects (64 KiB block 64 KiB aligned, sync and push buffer 4 KiB), the three ctxdmas against DisplayEvo's encoder and their
//     RAMHT entries found by the hash and probe walk of 6.5, the BAR flush before INST, INST = (block >> 8) | 9, the core channel started
//     on the push buffer address, SET_CONTEXT_DMA_NOTIFIER = 0xf0000000 in the core's methods, one GET_CAPABILITIES, the masks of
//     section 12, the boot state;
//   - the takeover: head 0 the VBIOS lit (SOR 1, TMDS, 1080p60) shown from the scanout area without blanking, the framebuffer cleared;
//   - hot plug: the DVI-I connector's HPD A pin (GPIO line 11) watched on both edges, the DP connector's HPD B (no GPIO line) not; an edge
//     on line 11 refreshes the connectors, one elsewhere does not;
//   - the PDISP pass: a vblank (EVO1) or awaken (EVO2) interrupt acknowledged and counted, an all-ones status counted as a lost device;
//   - stop(): channel stopped, edges disabled, everything given back; start again after stop;
//   - every failure (no memory at each allocation, a failed flush, the VBIOS never giving the display up, a core channel that never
//     starts, capabilities that never come, no scanout area at any size, a fused-off display, empty masks, a dead bus, bad configurations,
//     a second start) leaving no object and no mapping; the scanout fall-back to smaller areas; the status mapping.
#include <functional>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayEngine.hpp"

using namespace hardware::nv_fermi;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using drivertest::DmaArena;
using drivertest::FakeNvEvoDisplay;
using nvfermitest::FermiDisplayVbios;
using S = NvFermiStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kVram = 64 * kMiB;
constexpr uint64_t kInstanceBase = 40 * kMiB;   // where the test's instance memory starts
constexpr uint32_t kGpioEnable = 0x00e050;      // GPIO edge enables of lines 0-15 (rising 15:0, falling 31:16), G94 and GF119 forms
constexpr uint32_t kHpdLine = 11;               // the image's HPD A (GPIO function 0x07)

// A 1080p60 monitor: EDID 1.3 base block with one detailed timing (148.5 MHz, 1920+280 x 1080+45), from the EDID 1.4 layout.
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

// No sink has an AUX channel or a DDC bus (no DP output is lit, and HDMI scrambling is not needed below 340 MHz).
struct Links final : ev::INvEvoLinkProvider {
  hardware::IDpcdAux* dpcd(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
  hardware::II2cBus* ddc(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
};

// The display's memory: a VRAM buffer with a first-fit instance range from kInstanceBase and the scanout area at VRAM 0 (seen by the CPU
// "through BAR1" as the same bytes), with failures on demand.
struct Memory final : INvFermiDisplayMemory {
  Memory() : vram(kVram, 0) {}
  Optional<NvFermiInstanceBlock> allocate(uint64_t bytes, uint64_t align) override {
    if (allocations_left == 0) return {};
    if (allocations_left > 0) --allocations_left;
    uint64_t at = (next + align - 1) & ~(align - 1);
    if (at + bytes > kVram) return {};
    next = at + bytes;
    for (uint64_t i = 0; i < bytes; ++i) vram[at + i] = 0;
    ++live;
    NvFermiInstanceBlock b;
    b.vram = at;
    b.view = ByteView(vram.data() + at, bytes);
    return b;
  }
  void release(const NvFermiInstanceBlock&) override { --live; }
  Optional<NvFermiScanout> map_scanout(uint64_t bytes) override {
    asks.push_back(bytes);
    if (mapped || bytes > largest_scanout || bytes > kInstanceBase) return {};
    mapped = true;
    NvFermiScanout s;
    s.vram = 0;
    s.cpu = ByteView(vram.data(), bytes);
    return s;
  }
  void unmap_scanout() override { mapped = false; }
  NvFermiStatus flush() override {
    ++flushes;
    flush_writes_at = writes_now ? writes_now() : 0;
    return flush_status;
  }
  std::vector<uint8_t> vram;
  uint64_t next = kInstanceBase;
  int allocations_left = -1;
  uint64_t largest_scanout = ~uint64_t{0};
  std::vector<uint64_t> asks;
  int live = 0;
  bool mapped = false;
  uint32_t flushes = 0;
  size_t flush_writes_at = 0;
  NvFermiStatus flush_status = NvFermiStatus::Ok;
  std::function<size_t()> writes_now;
};

// The 1080p raster as the armed words hold it (vertical in 31:16, horizontal in 15:0).
constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u;

struct Rig {
  explicit Rig(uint16_t chipset, bool light = true)
      : chipset(chipset), evo(*ev::nv_evo_identify_chipset(chipset)), fake(evo), chip(nvfermitest::chip(chipset)) {
    evo2 = evo.family == ev::NvEvoFamily::Evo2;
    fake.bar.poke(kNvfFlatPanelStrap, 0x02400000);   // flat-panel strap 2, 27 MHz crystal
    fake.bar.define(0x6013d4).width(1);
    fake.bar.define(0x6013d5).width(1);
    if (evo2) {
      fake.bar.poke(0x612004, 0x3u | 0x1u << 4 | 0x7u << 8);   // section 12: heads 0-1, DAC 0, SORs 0-2
      fake.bar.poke(0x022448, 2);
    } else {
      fake.bar.poke(0x614004, 0x1u << 20 | 0x7u << 24);        // the capability source the EVO1 init copies to 0x610184
    }
    for (uint32_t i = 0; i < 4; ++i) {
      fake.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);   // SOR power apply
      fake.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);   // DAC power apply
    }
    NvFermiVbiosSources sources;
    sources.platform = image.view();
    sources.only = vb::NvVbiosShadowKind::Platform;
    vbios_ok = vbios.load(fake.bar, chip, 27000, sources) == S::Ok;
    bios.emplace(chip, fake.bar, fake.time, vbios);
    if (light) {
      if (evo2) {
        poke_both(0x220, 0x0101u);   // SOR 1 SET_CONTROL: owned by head 0, TMDS A
        poke_both(0x404, 5u << 6);   // head 0 output resource: 24 bpp
        poke_both(0x414, kTotal);
        poke_both(0x418, kSyncEnd);
        poke_both(0x41c, kBlankEnd);
        poke_both(0x420, kBlankStart);
        poke_both(0x450, 148500000);
      } else {
        // SOR 1 armed for head 0 with TMDS A at 24 bpp (G94-form EVO1: 0x610794 + SOR * 8, + 4 armed), head 0's armed raster and clock.
        fake.bar.poke(0x610794 + 1 * 8 + 4, 0x1u | 0x1u << 8 | 0x5u << 16);
        fake.bar.poke(0x610aec + 0x00, kBlankEnd);
        fake.bar.poke(0x610aec + 0x08, kBlankStart);
        fake.bar.poke(0x610aec + 0x10, kTotal);
        fake.bar.poke(0x610aec + 0x18, kSyncEnd);
        fake.bar.poke(0x610ad4, 148500);   // kHz
      }
    }
    edid.by_dcb[2] = edid_1080p();   // the TMDS output (DCB output 2 once the unused entry is left out)
    ev::NvEvoChannelId core;
    (void)ev::nv_evo_channel(evo, ev::NvEvoChannelKind::Core, 0, core);
    core_ctrl = core.ctrl;
    ctrl_reg = (evo2 ? 0x610490u : 0x610200u) + core.ctrl * 0x10u;
    user = ev::nv_evo_user_area(evo, core).offset;
    memory.writes_now = [this] { return fake.bar.writes().size(); };
    // The push buffer is handed to the engine model when its address is written (6.3), so every PUT after it is decoded.
    fake.bar.define(ctrl_reg + 4).on_write([this](uint64_t v) {
      push_word = static_cast<uint32_t>(v);
      if (display) fake.attach_ring(user, ArrayView<const uint32_t>(display->push_words().data(), display->push_words().size()));
    });
    fake.on_method = [this](uint32_t area, uint32_t method, uint32_t data) {
      if (area != user || display == nullptr) return;
      if (method == 0x84) {
        notify = (data >> 31) != 0;
        offset = data & 0xffcu;
      } else if (method == 0x8c) {
        ++caps_requests;
        if (notify && answer_caps) {
          fake.time.at(50, [this] { display->sync_words()[offset / 4 + ev::nv_evo_caps_done_word(evo)] |= 1u; });
        }
      } else if (method == 0x80) {
        ++updates;
        if (evo2) {
          for (const auto& kv : assembly) fake.bar.poke(0x640000 + kv.first, kv.second);
        }
        if (notify) fake.time.at(300, [this] { display->sync_words()[offset / 4] = 1u; });
      } else if (evo2) {
        assembly[method] = data;
        fake.bar.poke(0x660000 + method, data);
      }
    };
  }
  void poke_both(uint32_t m, uint32_t v) {
    fake.bar.poke(0x640000 + m, v);
    fake.bar.poke(0x660000 + m, v);
    assembly[m] = v;
  }
  NvFermiDisplayEngineConfig config() {
    NvFermiDisplayEngineConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.memory = &memory;
    c.bios = &bios.value();
    c.chip = chip;
    c.vram_bytes = kVram;
    c.name = "NVIDIA Fermi test display";
    c.edid = &edid;
    c.links = &links;
    return c;
  }
  bool channel_running() { return (fake.bar.peek(ctrl_reg) & 3u) == 3u; }
  bool edges_enabled() { return (fake.bar.peek(kGpioEnable) & (1u << kHpdLine | 1u << (kHpdLine + 16))) != 0; }

  uint16_t chipset;
  ev::NvEvoChip evo;
  FakeNvEvoDisplay fake;
  DmaArena arena;
  NvFermiChip chip;
  Memory memory;
  FermiDisplayVbios image;
  NvFermiVbios vbios{arena};
  Optional<NvFermiDisplayBios> bios;
  Edid edid;
  Links links;
  NvFermiDisplayEngine* display = nullptr;
  std::map<uint32_t, uint32_t> assembly;
  bool evo2 = false, vbios_ok = false, notify = false, answer_caps = true;
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, ctrl_reg = 0, push_word = 0;
};

// The RAMHT entry of `handle` for channel `user`, walked as 6.5 describes: the hash folds the handle in 9-bit chunks (512 entries) and XORs
// user << 5; an entry is { handle, context }, the next entry is tried while the slot holds another handle; an empty context ends the walk.
// The context word names the channel's user in bits 31:28 on EVO1 and 30:27 on EVO2.
bool ramht_find(bool evo2, ArrayView<const uint32_t> block, uint32_t handle, uint32_t user, uint32_t& context) {
  constexpr uint32_t kBits = 9, kEntries = 512;
  uint32_t hash = 0;
  for (uint32_t rest = handle; rest != 0; rest >>= kBits) hash ^= rest & (kEntries - 1);
  hash = (hash ^ (user << (kBits - 4))) & (kEntries - 1);
  for (uint32_t i = 0; i < kEntries; ++i) {
    const uint32_t at = (hash + i) & (kEntries - 1);
    if (block[at * 2 + 1] == 0) return false;
    const uint32_t owner = evo2 ? (block[at * 2 + 1] >> 27 & 0xfu) : block[at * 2 + 1] >> 28;
    if (block[at * 2] == handle && owner == user) {
      context = block[at * 2 + 1];
      return true;
    }
  }
  return false;
}

ArrayView<const uint32_t> words(const NvFermiInstanceBlock& o) {
  return ArrayView<const uint32_t>(reinterpret_cast<const uint32_t*>(o.view.data()), o.view.size() / 4);
}

bool ctxdma_matches(const Rig& r, ArrayView<const uint32_t> block, uint32_t object, const ev::NvEvoCtxDma& dma) {
  uint32_t expect[6] = {};
  for (uint32_t i = 0; i < 6; ++i) expect[i] = block[object / 4 + i];   // words the form leaves alone stay as they are
  if (ev::nv_evo_encode_ctxdma(r.evo, dma, ArrayView<uint32_t>(expect, 6)) != ev::NvEvoStatus::Ok) return false;
  for (uint32_t i = 0; i < 6; ++i) {
    if (block[object / 4 + i] != expect[i]) return false;
  }
  return true;
}

void expect_clean(Rig& r, NvFermiDisplayEngine& d) {
  CHECK(!d.running() && d.display() == nullptr && !d.lit());
  CHECK(r.memory.live == 0 && !r.memory.mapped);
  CHECK(!r.channel_running());
  CHECK(!r.edges_enabled());
  CHECK(d.instance_block().view.empty() && d.sync_words().empty() && d.push_words().empty() && d.scanout_bytes() == 0);
}

void bring_up(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.vbios_ok);
  for (uint64_t i = 0; i < 32 * kMiB; ++i) r.memory.vram[i] = 0x5a;   // what the VBIOS console left
  NvFermiDisplayEngine d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok);
  CHECK(d.running() && d.step() == NvFermiDisplayStep::None);
  CHECK(d.identity().style == (r.evo2 ? NvFermiDisplayStyle::Gf119 : NvFermiDisplayStyle::Gt215) && d.evo_chip().family == r.evo.family);
  // The objects.
  const NvFermiInstanceBlock& block = d.instance_block();
  CHECK(block.view.size() == 0x10000 && (block.vram & 0xffff) == 0);
  CHECK(d.sync_buffer().view.size() == 0x1000 && d.core_push().view.size() == 0x1000);
  CHECK((d.sync_buffer().vram & 0xfff) == 0 && (d.core_push().vram & 0xfff) == 0 && r.memory.live == 3);
  const ArrayView<const uint32_t> b = words(block);
  ev::NvEvoCtxDma sync;
  sync.start = d.sync_buffer().vram;
  sync.limit = d.sync_buffer().vram + 0xfff;
  ev::NvEvoCtxDma all;
  all.start = 0;
  all.limit = kVram - 1;
  CHECK(ctxdma_matches(r, b, d.sync_ctxdma(), sync));
  CHECK(ctxdma_matches(r, b, d.vram_ctxdma(), all));
  CHECK(ctxdma_matches(r, b, d.framebuffer_ctxdma(), ev::nv_evo_framebuffer_ctxdma(r.evo, kVram, 0)));
  uint32_t context = 0;
  // The context word of channel 0: EVO2 object << 9 | 1 (6.5), EVO1 object << 10 with the user (0) in bits 31:28.
  const auto expected = [&r](uint32_t object) { return r.evo2 ? (object << 9 | 1u) : object << 10; };
  CHECK(ramht_find(r.evo2, b, 0xf0000000u, 0, context) && context == expected(d.sync_ctxdma()));
  CHECK(ramht_find(r.evo2, b, 0xf0000001u, 0, context) && context == expected(d.vram_ctxdma()));
  CHECK(ramht_find(r.evo2, b, 0xfb000000u, 0, context) && context == expected(d.framebuffer_ctxdma()));
  CHECK(!ramht_find(r.evo2, b, 0xf0000000u, 1, context));
  // The flush comes before INST points the engine at the block.
  CHECK(r.memory.flushes >= 1);
  const auto& writes = r.fake.bar.writes();
  size_t inst_at = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x610010) {
      inst_at = i;
      break;
    }
  }
  CHECK(inst_at < writes.size() && inst_at >= r.memory.flush_writes_at && writes[inst_at].value == ((block.vram >> 8) | 9u));
  // The core channel on its push buffer, its notifier ctxdma, the capabilities.
  CHECK(r.push_word == (1u | static_cast<uint32_t>(d.core_push().vram >> 8)));
  CHECK(r.channel_running());
  bool found = false;
  CHECK(r.fake.method_value(r.user, 0x88, &found) == 0xf0000000u && found);
  CHECK(r.caps_requests == 1 && r.fake.decode_errors.empty());
  // Section 12: the masks.
  if (r.evo2) {
    CHECK(d.resources().head_mask == 0x3 && d.resources().dac_mask == 0x1 && d.resources().sor_mask == 0x7);
  } else {
    CHECK(r.fake.bar.peek(0x610184) == r.fake.bar.peek(0x614004));
    CHECK(d.resources().head_mask == 0x3 && d.resources().dac_mask == 0x1 && d.resources().sor_mask == 0x7);
  }
  // The takeover of what the VBIOS lit: head 0 on SOR 1 (TMDS, the DVI-I connector), no blank, the framebuffer cleared.
  CHECK(d.boot_state().count == 1 && d.boot_state().lit_heads == 1);
  CHECK(d.lit() && d.display() != nullptr);
  ev::NvEvoDisplayDevice& dev = *d.display();
  CHECK(dev.head_connector(0) != ~0u && dev.width() == 1920 && dev.height() == 1080 && dev.taken_over());
  CHECK(r.updates >= 1);
  CHECK(d.scanout_vram() == 0 && d.scanout_bytes() == 32 * kMiB && r.memory.asks.size() == 1 && r.memory.mapped);
  CHECK(r.memory.vram[0] == 0 && r.memory.vram[1920 * 4 * 1080 - 1] == 0);
  // 12.13.2: the DVI-I connector (1, hot-plug A = GPIO function 0x07 on line 11) watched on both edges; the DP connector's hot-plug B has
  // no GPIO line in the table, the LVDS connector no pin.
  CHECK(d.watched_connectors() == 0x2);
  CHECK((r.fake.bar.peek(kGpioEnable) & (1u << kHpdLine | 1u << (kHpdLine + 16))) == (1u << kHpdLine | 1u << (kHpdLine + 16)));
  // An edge elsewhere does nothing; one on line 11 refreshes the connectors.
  CHECK(d.gpio_edges(1u << 7, 0) == 0 && d.hotplug_refreshes() == 0);
  CHECK(d.gpio_edges(0, 0) == 0);
  const uint32_t reads = r.edid.reads;
  CHECK(d.gpio_edges(0, 1u << kHpdLine) == 0x2 && d.hotplug_refreshes() == 1 && r.edid.reads > reads && d.lit());
  // PDISP.
  if (r.evo2) {
    r.fake.bar.poke(0x610088, 0x1);
    r.fake.bar.poke(0x61008c, 0x1);
    CHECK(d.interrupt() && d.interrupts() == 1 && r.fake.bar.peek(0x61008c) == 0);
    r.fake.bar.poke(0x610088, 0);
    CHECK(!d.interrupt());
    r.fake.bar.poke(0x610088, 0xffffffffu);
    (void)d.interrupt();
    CHECK(d.device_lost_events() == 1);
    r.fake.bar.poke(0x610088, 0);
  } else {
    r.fake.bar.poke(0x610024, 0x4);   // vblank of head 0
    CHECK(d.interrupt() && d.interrupts() == 1 && r.fake.bar.peek(0x610024) == 0 && d.vblank_events() == 1);
    CHECK(!d.interrupt());
    r.fake.bar.poke(0x610020, 0xffffffffu);
    (void)d.interrupt();
    CHECK(d.device_lost_events() == 1);
    r.fake.bar.poke(0x610020, 0);
  }

  // stop(): everything undone, the picture left on screen.
  d.stop();
  expect_clean(r, d);
  CHECK(!d.interrupt() && d.gpio_edges(0, 1u << kHpdLine) == 0);
  d.stop();   // twice is harmless
  // And up again.
  r.memory.next = kInstanceBase;
  CHECK(d.start() == S::Ok && d.lit() && r.memory.live == 3);
  d.stop();
  CHECK(r.memory.live == 0);
}

void nothing_lit(uint16_t chipset) {
  // No head lit and no monitor: running, nothing shown; an edge is looked at again.
  Rig r(chipset, false);
  r.edid.by_dcb.clear();
  NvFermiDisplayEngine d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.running() && !d.lit() && d.display() != nullptr);
  CHECK(d.boot_state().count == 0 && d.display()->last_error() == ev::NvEvoDisplayError::NoLitHead);
  CHECK(d.gpio_edges(1u << kHpdLine, 0) == 0x2 && d.hotplug_refreshes() == 1 && !d.lit() && d.running());
}

void scanout_sizes(uint16_t chipset) {
  {
    // VRAM or BAR1 gives only 8 MiB: the area is asked for at 32, 16, then 8 MiB.
    Rig r(chipset);
    r.memory.largest_scanout = 8 * kMiB;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.scanout_bytes() == 8 * kMiB);
    CHECK(r.memory.asks.size() == 3 && r.memory.asks[0] == 32 * kMiB && r.memory.asks[1] == 16 * kMiB && r.memory.asks[2] == 8 * kMiB);
  }
  {
    // Nothing down to 8 MiB: NoSpace at the scanout step, everything given back, the engine down.
    Rig r(chipset);
    r.memory.largest_scanout = 4 * kMiB;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::NoSpace && d.step() == NvFermiDisplayStep::Scanout);
    CHECK(r.memory.asks.size() == 3 && r.memory.asks.back() == 8 * kMiB);
    expect_clean(r, d);
  }
}

void failures(uint16_t chipset) {
  for (int n = 0; n < 3; ++n) {
    // No memory at the n-th object.
    Rig r(chipset);
    r.memory.allocations_left = n;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::NoSpace && d.step() == NvFermiDisplayStep::Memory);
    expect_clean(r, d);
  }
  {
    // The BAR flush fails: INST is never written.
    Rig r(chipset);
    r.memory.flush_status = S::Timeout;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvFermiDisplayStep::Instance);
    CHECK(r.fake.bar.writes_to(0x610010).empty());
    expect_clean(r, d);
  }
  {
    // The VBIOS never gives the display up: 2 s, Timeout, INST never written.
    Rig r(chipset);
    r.fake.set_vbios_owned();
    r.fake.vbios_stuck = true;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    const uint64_t before = r.fake.time.now_us();
    CHECK(d.start() == S::Timeout && d.step() == NvFermiDisplayStep::Engine && d.evo_status() == ev::NvEvoStatus::Timeout);
    CHECK(r.fake.time.now_us() - before >= 2'000'000);
    CHECK(r.fake.bar.writes_to(0x610010).empty());
    expect_clean(r, d);
  }
  {
    // The core channel never starts.
    Rig r(chipset);
    r.fake.stick_channel(r.core_ctrl);
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvFermiDisplayStep::CoreChannel);
    CHECK(r.memory.live == 0 && !r.memory.mapped && !d.running());
  }
  {
    // GET_CAPABILITIES is never answered: the channel is stopped again and the engine shut down.
    Rig r(chipset);
    r.answer_caps = false;
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvFermiDisplayStep::Capabilities && r.caps_requests == 1);
    expect_clean(r, d);
  }
  {
    // Section 12: the display fuse removes the engine; nothing is allocated or written to the display.
    Rig r(chipset);
    r.fake.bar.poke(0x022500, 1);
    const size_t writes = r.fake.bar.writes().size();
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Unsupported && d.step() == NvFermiDisplayStep::Identify);
    CHECK(r.fake.bar.writes().size() == writes && r.memory.live == 0 && !d.identity().present && d.identity().fused_off);
  }
  {
    // Empty masks: no head and no output resource, Unsupported after the engine init, which is undone.
    Rig r(chipset);
    if (r.evo2) {
      r.fake.bar.poke(0x612004, 0);
    } else {
      r.fake.bar.poke(0x614004, 0);
    }
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Unsupported && d.step() == NvFermiDisplayStep::Resources);
    expect_clean(r, d);
  }
  {
    // A dead bus: the fuse reads all-ones.
    Rig r(chipset);
    r.fake.bar.poke(0x022500, 0xffffffffu);
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::NoDevice && d.step() == NvFermiDisplayStep::Identify && r.memory.live == 0);
  }
  {
    // Configurations without their services.
    Rig r(chipset);
    NvFermiDisplayEngineConfig c = r.config();
    c.memory = nullptr;
    NvFermiDisplayEngine a(c);
    CHECK(a.start() == S::BadArgument && a.step() == NvFermiDisplayStep::Identify);
    c = r.config();
    c.bios = nullptr;
    NvFermiDisplayEngine b(c);
    CHECK(b.start() == S::BadArgument);
    c = r.config();
    c.vram_bytes = 0;
    NvFermiDisplayEngine z(c);
    CHECK(z.start() == S::BadArgument && r.memory.live == 0);
  }
  {
    // A second start while running.
    Rig r(chipset);
    NvFermiDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.start() == S::BadArgument && d.running());
  }
}

void status_mapping() {
  CHECK(nvf_display_status(ev::NvEvoStatus::Ok) == S::Ok);
  CHECK(nvf_display_status(ev::NvEvoStatus::Timeout) == S::Timeout);
  CHECK(nvf_display_status(ev::NvEvoStatus::DeviceLost) == S::NoDevice);
  CHECK(nvf_display_status(ev::NvEvoStatus::NoSpace) == S::NoSpace);
  CHECK(nvf_display_status(ev::NvEvoStatus::NotFound) == S::NoFirmware);
  CHECK(nvf_display_status(ev::NvEvoStatus::GspOwned) == S::Unsupported);
  CHECK(nvf_display_status(ev::NvEvoStatus::Unsupported) == S::Unsupported);
  CHECK(nvf_display_status(ev::NvEvoStatus::BadCommand) == S::BadArgument);
  CHECK(nvf_display_status(ev::NvEvoStatus::Truncated) == S::BadArgument);
  CHECK(nvf_display_status(ev::NvEvoStatus::Nack) == S::DeviceError);
  CHECK(nvf_display_status(ev::NvEvoStatus::TrainingFailed) == S::DeviceError);
  CHECK(nvf_display_step_name(NvFermiDisplayStep::Scanout)[0] == 'd');
}

void hotplug_index() {
  // NvFermiDisplayBios::hotplug_index from the connector table: LVDS none, DVI-I HPD A, DP HPD B, past the table none.
  Rig r(0xc1);
  CHECK(!r.bios->hotplug_index(0).has_value());
  CHECK(r.bios->hotplug_index(1).has_value() && r.bios->hotplug_index(1).value() == 0);
  CHECK(r.bios->hotplug_index(2).has_value() && r.bios->hotplug_index(2).value() == 1);
  CHECK(!r.bios->hotplug_index(3).has_value());
}

}  // namespace

int main() {
  for (uint16_t chipset : {uint16_t{0xc1}, uint16_t{0xd9}}) {
    bring_up(chipset);
    nothing_lit(chipset);
    scanout_sizes(chipset);
    failures(chipset);
  }
  status_mapping();
  hotplug_index();
  return nvfermitest::report("NvFermiDisplayEngineTest");
}
