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

// NvKeplerDisplay (NVE0Kepler.md 12, DisplayEvo.md 6.3, 6.5, 7.3, 7.5, 12.13.2) on a GK104: the display engine is DisplayEvo's model
// (FakeNvEvoDisplay: hand-over, channel control, PUT/GET and the push buffer decode), the VRAM and BARs this unit's model
// (FakeNvKeplerVram) behind the real NvKeplerInstmem, the VBIOS the synthetic display image of FakeNvKeplerDisplayVbios.hpp. On top, a
// small model of the core channel written from 7.5 steps 4 and 5 and 9.4: GET_CAPABILITIES fills DONE into the notifier the last
// SET_NOTIFIER_CONTROL named, and an UPDATE with NOTIFY arms the assembly state and writes the core notifier (no supervisor: the tests
// commit nothing that changes the armed state).
//
// What is checked:
//   - the objects (64 KiB block 64 KiB aligned, sync and push buffer 4 KiB), the three ctxdmas against DisplayEvo's encoder and their
//     RAMHT entries found by the document's hash and probe walk, the BAR flush before INST, INST = (block >> 8) | 9, the supervisor
//     enables, the core channel started on the push buffer address, SET_CONTEXT_DMA_NOTIFIER = 0xf0000000 and GET_CAPABILITIES in the
//     core's methods, the parsed capabilities, the boot state;
//   - the takeover: head 0 the VBIOS lit (SOR 0, 1080p60) shown from the scanout area through BAR1 without a supervisor run, the
//     framebuffer cleared, the 32 MiB area and its fall-back to smaller areas when BAR1 refuses;
//   - hot plug: connector 0's HPD pin (line 3) watched on both edges, an edge on it refreshes the connectors, an edge elsewhere does not,
//     a display with nothing lit tries again on an edge;
//   - the PDISP path: an awaken interrupt acknowledged, an all-ones status counted as a lost device;
//   - every failure (no memory at each allocation, the VBIOS never giving the display up, a core channel that never starts, capabilities
//     that never come, BAR1 refusing every size, a non-EVO2 chip, bad configurations) leaving no object, no mapping and the engine off;
//   - stop(): channel stopped, engine fini, edges disabled, everything given back; and start again after stop;
//   - the device (NvKeplerDevice on FakeNvKeplerBoard with the display VBIOS and a model of the EVO2 core written from DisplayEvo.md 6.3,
//     6.5 and 9.4 that finds the sync buffer through INST, the RAMHT and the GF119 ctxdma's start word): the display up after the rest,
//     PDISP unmasked in INTR_MASK and dispatched to the display, the GPIO edge of the HPD line handed to hot plug, the display stopped
//     at suspend and back at resume, gone at stop with PDISP masked again; switched off, or without a VBIOS, the GPU runs without it.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerBoard.hpp"
#include "FakeNvKeplerDisplayVbios.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplay.hpp"

using namespace hardware::nv_kepler;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using drivertest::DmaArena;
using drivertest::FakeNvEvoDisplay;
using nvktest::FakeNvKeplerVram;
using nvktest::KeplerDisplayVbios;
using S = NvKeplerStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kVram = 64 * kMiB;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 4 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;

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

// No sink has an AUX channel or a DDC bus (HDMI scrambling is not needed below 340 MHz, and no DP output is lit).
struct Links final : ev::INvEvoLinkProvider {
  hardware::IDpcdAux* dpcd(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
  hardware::II2cBus* ddc(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
};

// The display's memory over the real instance memory, with failures on demand.
struct Memory final : INvKeplerDisplayMemory {
  explicit Memory(NvKeplerInstmem& instmem) : real(instmem) {}
  Optional<NvKeplerObject> allocate(uint64_t bytes, uint64_t align) override {
    if (allocations_left == 0) return {};
    if (allocations_left > 0) --allocations_left;
    Optional<NvKeplerObject> o = real.allocate(bytes, align);
    if (o.has_value()) ++live;
    return o;
  }
  void release(const NvKeplerObject& object) override {
    --live;
    real.release(object);
  }
  Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) override {
    asks.push_back(bytes);
    if (bytes > largest_scanout) return {};
    return real.map_scanout(vram, bytes);
  }
  void unmap_scanout() override { real.unmap_scanout(); }
  NvKeplerStatus flush() override {
    ++flushes;
    flush_writes_at = writes_now ? writes_now() : 0;
    return real.flush();
  }
  NvKeplerInstmemDisplayMemory real;
  int allocations_left = -1;
  uint64_t largest_scanout = ~uint64_t{0};
  std::vector<uint64_t> asks;
  int live = 0;
  uint32_t flushes = 0;
  size_t flush_writes_at = 0;
  std::function<size_t()> writes_now;
};

NvKeplerInstmemConfig instmem_config() {
  NvKeplerInstmemConfig c;
  c.heap_address = kHeap;
  c.heap_bytes = kHeapBytes;
  c.bar1_bytes = kBar1;
  c.bar2_bytes = 16 * kMiB;
  return c;
}

constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u;

struct Rig {
  explicit Rig(bool light = true)
      : evo(*ev::nv_evo_identify_chipset(0xe4)), fake(evo), kchip(nvktest::chip(0xe4)), vram(fake.bar, kVram, kBar1, 17),
        instmem(arena, kchip, fake.bar, fake.time, vram), memory(instmem), vbios(arena) {
    fake.bar.poke(0x101000, 0x00400000u | 3u << 24);   // 27 MHz crystal, flat-panel strap 3
    fake.bar.define(0x6013d4).width(1);
    fake.bar.define(0x6013d5).width(1);
    fake.bar.poke(0x100c80, 0x00ff8000u);               // 9.5: a flush slot free, the queue empty
    fake.bar.poke(0x612004, 0xfu | 0x7u << 4 | 0xfu << 8);   // 1.3: four heads, three DACs, four SORs
    fake.bar.poke(0x022448, 4);
    for (uint32_t i = 0; i < 4; ++i) {
      fake.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);   // SOR power apply
      fake.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);   // DAC power apply
    }
    vram.bar2_bytes = kHeapBytes;
    instmem_ok = instmem.start(instmem_config()) == S::Ok;
    NvKeplerVbiosSources sources;
    sources.platform = image.view();
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x1180;
    vbios_ok = vbios.load(fake.bar, kchip, 27000, ids, sources) == S::Ok;
    bios.emplace(kchip, fake.bar, fake.time, vbios);
    if (light) {
      poke_both(0x200, 0x0101u);   // SOR 0 SET_CONTROL: owned by head 0, TMDS A
      poke_both(0x404, 5u << 6);   // head 0 output resource: 24 bpp
      poke_both(0x414, kTotal);
      poke_both(0x418, kSyncEnd);
      poke_both(0x41c, kBlankEnd);
      poke_both(0x420, kBlankStart);
      poke_both(0x450, 148500000);
    }
    edid.by_dcb[0] = edid_1080p();
    ev::NvEvoChannelId core;
    (void)ev::nv_evo_channel(evo, ev::NvEvoChannelKind::Core, 0, core);
    core_ctrl = core.ctrl;
    user = ev::nv_evo_user_area(evo, core).offset;
    memory.writes_now = [this] { return fake.bar.writes().size(); };
    // The push buffer is handed to the engine model when its address is written (6.3), so every PUT after it is decoded.
    fake.bar.define(0x610494 + core.ctrl * 0x10).on_write([this](uint64_t v) {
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
        if (notify && answer_caps) fake.time.at(50, [this] { display->sync_words()[offset / 4 + 4] |= 1u; });
      } else if (method == 0x80) {
        ++updates;
        for (const auto& kv : assembly) fake.bar.poke(0x640000 + kv.first, kv.second);
        if (notify) fake.time.at(300, [this] { display->sync_words()[offset / 4] = 1u; });
      } else {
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
  NvKeplerDisplayConfig config() {
    NvKeplerDisplayConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.memory = &memory;
    c.bios = &bios.value();
    c.chipset = 0xe4;
    c.vram_bytes = kVram;
    c.scanout_vram = 0;
    c.scanout_limit = kHeap;
    c.name = "NVIDIA GK104";
    c.edid = &edid;
    c.links = &links;
    return c;
  }

  ev::NvEvoChip evo;
  FakeNvEvoDisplay fake;
  DmaArena arena;
  NvKeplerChip kchip;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
  Memory memory;
  KeplerDisplayVbios image;
  NvKeplerVbios vbios;
  Optional<NvKeplerDisplayBios> bios;
  Edid edid;
  Links links;
  NvKeplerDisplay* display = nullptr;
  std::map<uint32_t, uint32_t> assembly;
  bool instmem_ok = false, vbios_ok = false, notify = false, answer_caps = true;
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, push_word = 0;
};

// The RAMHT entry of `handle` for channel `user`, walked as 6.5 describes: the hash folds the handle in 9-bit chunks (512 entries) and XORs
// user << 5; an entry is { handle, context }, the next entry is tried while the slot holds another handle; an empty context ends the walk.
bool ramht_find(ArrayView<const uint32_t> block, uint32_t handle, uint32_t user, uint32_t& context) {
  constexpr uint32_t kBits = 9, kEntries = 512;
  uint32_t hash = 0;
  for (uint32_t rest = handle; rest != 0; rest >>= kBits) hash ^= rest & (kEntries - 1);
  hash = (hash ^ (user << (kBits - 4))) & (kEntries - 1);
  for (uint32_t i = 0; i < kEntries; ++i) {
    const uint32_t at = (hash + i) & (kEntries - 1);
    if (block[at * 2 + 1] == 0) return false;
    if (block[at * 2] == handle && (block[at * 2 + 1] >> 27 & 0xfu) == user) {
      context = block[at * 2 + 1];
      return true;
    }
  }
  return false;
}

ArrayView<const uint32_t> words(const NvKeplerObject& o) {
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

void bring_up_and_takeover() {
  Rig r;
  CHECK(r.instmem_ok && r.vbios_ok);
  const uint32_t allocations = r.instmem.allocation_count();
  ByteView bar1 = r.vram.bar1();
  for (uint64_t i = 0; i < 32 * kMiB + 64 * 1024 && i < bar1.size(); ++i) bar1[i] = 0x5a;   // what the VBIOS console left
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok);
  CHECK(d.running() && d.step() == NvKeplerDisplayStep::None);
  // The objects.
  const NvKeplerObject& block = d.instance_block();
  CHECK(block.bytes == 0x10000 && (block.address & 0xffff) == 0 && d.sync_buffer().bytes == 0x1000 && d.core_push().bytes == 0x1000);
  CHECK((d.sync_buffer().address & 0xfff) == 0 && (d.core_push().address & 0xfff) == 0 && r.memory.live == 3);
  CHECK(r.instmem.allocation_count() >= allocations + 3);   // (+ the BAR1 page tables of the scanout mapping, kept by the instance memory)
  // The ctxdmas and their RAMHT entries (Evo2 context: object << 9 | user << 27 | 1).
  ArrayView<const uint32_t> b = words(block);
  ev::NvEvoCtxDma sync;
  sync.start = d.sync_buffer().address, sync.limit = d.sync_buffer().address + 0xfff;
  ev::NvEvoCtxDma all;
  all.start = 0, all.limit = kVram - 1;
  CHECK(ctxdma_matches(r, b, d.sync_ctxdma(), sync));
  CHECK(ctxdma_matches(r, b, d.vram_ctxdma(), all));
  CHECK(ctxdma_matches(r, b, d.framebuffer_ctxdma(), ev::nv_evo_framebuffer_ctxdma(r.evo, kVram, 0)));
  uint32_t context = 0;
  CHECK(ramht_find(b, 0xf0000000u, 0, context) && context == (d.sync_ctxdma() << 9 | 1u));
  CHECK(ramht_find(b, 0xf0000001u, 0, context) && context == (d.vram_ctxdma() << 9 | 1u));
  CHECK(ramht_find(b, 0xfb000000u, 0, context) && context == (d.framebuffer_ctxdma() << 9 | 1u));
  CHECK(!ramht_find(b, 0xf0000000u, 1, context));
  CHECK(d.sync_ctxdma() >= 512 * 8 && d.vram_ctxdma() > d.sync_ctxdma() && d.framebuffer_ctxdma() > d.vram_ctxdma());
  // 7.3: the block flushed before INST was written, INST, the supervisor enables.
  CHECK(r.memory.flushes >= 1);
  const auto writes = r.fake.bar.writes();
  size_t inst_at = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x610010 && inst_at == writes.size()) inst_at = i;
  }
  CHECK(inst_at < writes.size() && writes[inst_at].value == ((block.address >> 8) | 9u));
  CHECK(r.fake.bar.peek(0x6100b0) == 0x307);
  // 6.3: the core channel on its VRAM push buffer (target 1), running; 7.5 steps 4 and 5.
  CHECK(r.push_word == (1u | static_cast<uint32_t>(d.core_push().address >> 8)));
  CHECK((r.fake.bar.peek(0x610490 + r.core_ctrl * 0x10) & 3u) == 3u);
  bool found = false;
  CHECK(r.fake.method_value(r.user, 0x88, &found) == 0xf0000000u && found);
  CHECK(r.caps_requests == 1 && r.fake.decode_errors.empty());
  CHECK(d.resources().head_mask == 0xf && d.resources().sor_mask == 0xf && d.caps().sors == 8);
  // 7.5 step 7 and the takeover: head 0 kept, shown from the scanout area without a supervisor.
  CHECK(d.boot_state().count == 1 && d.boot_state().lit_heads == 1);
  CHECK(d.lit() && d.display() != nullptr);
  ev::NvEvoDisplayDevice& dev = *d.display();
  CHECK(dev.head_connector(0) == 0 && dev.width() == 1920 && dev.height() == 1080 && dev.taken_over());
  CHECK(r.updates == 1 && r.fake.bar.peek(0x6101d0) == 0);
  CHECK(d.scanout_vram() == 0 && d.scanout_bytes() == 32 * kMiB && r.memory.asks.size() == 1);
  // The surface the core shows is in the framebuffer ctxdma at the scanout area, and the picture is cleared.
  CHECK(r.memory.real.mapped());
  const uint64_t fb = r.memory.real.bar1_offset();
  CHECK(r.vram.bar1()[fb] == 0 && r.vram.bar1()[fb + 1920 * 4 * 1080 - 1] == 0);
  // 12.13.2: connector 0 (HDMI-A, hot-plug A = GPIO function 0x07 on line 3) watched on both edges; the others have no pin.
  CHECK(d.watched_connectors() == 0x1);
  CHECK((r.fake.bar.peek(0x00dc08) & (1u << 3 | 1u << 19)) == (1u << 3 | 1u << 19));
  // An edge elsewhere does nothing; one on line 3 refreshes the connectors.
  NvKeplerGpioIntr edges;
  edges.rising = 1u << 7;
  CHECK(d.gpio_edges(edges) == 0 && d.hotplug_refreshes() == 0);
  edges.rising = 0, edges.falling = 1u << 3;
  const uint32_t reads = r.edid.reads;
  CHECK(d.gpio_edges(edges) == 0x1 && d.hotplug_refreshes() == 1 && r.edid.reads > reads && d.lit());
  // PDISP: an awaken interrupt is the display's and is acknowledged; all-ones is a lost device.
  r.fake.bar.poke(0x610088, 0x1);
  r.fake.bar.poke(0x61008c, 0x1);
  CHECK(d.interrupt() && d.interrupts() == 1 && r.fake.bar.peek(0x61008c) == 0);
  r.fake.bar.poke(0x610088, 0);
  CHECK(!d.interrupt());
  r.fake.bar.poke(0x610088, 0xffffffffu);
  (void)d.interrupt();
  CHECK(d.device_lost_events() == 1);
  r.fake.bar.poke(0x610088, 0);

  // stop(): everything undone.
  d.stop();
  CHECK(!d.running() && d.display() == nullptr && !d.lit());
  CHECK((r.fake.bar.peek(0x610490 + r.core_ctrl * 0x10) & 3u) == 0);
  CHECK(r.fake.bar.peek(0x6100b0) == 0);
  CHECK((r.fake.bar.peek(0x00dc08) & (1u << 3 | 1u << 19)) == 0);
  CHECK(r.memory.live == 0 && !r.memory.real.mapped());
  const uint32_t after_stop = r.instmem.allocation_count();   // only the BAR1 page tables stay
  CHECK(after_stop >= allocations && after_stop < allocations + 3);
  CHECK(!d.interrupt() && d.gpio_edges(edges) == 0);
  // And again: nothing more is kept after the second round.
  r.fake.restart_at(r.user, 0);
  CHECK(d.start() == S::Ok && d.lit() && r.memory.live == 3);
  d.stop();
  CHECK(r.memory.live == 0 && r.instmem.allocation_count() == after_stop);
}

void nothing_lit() {
  Rig r(false);
  r.edid.by_dcb.clear();
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.running() && !d.lit() && d.display() != nullptr);
  CHECK(d.boot_state().count == 0 && d.display()->last_error() == ev::NvEvoDisplayError::NoLitHead);
  // A hot-plug edge makes it try again (still no monitor: still dark, still running).
  NvKeplerGpioIntr edges;
  edges.rising = 1u << 3;
  CHECK(d.gpio_edges(edges) == 0x1 && d.hotplug_refreshes() == 1 && !d.lit() && d.running());
}

void scanout_fallback() {
  Rig r;
  r.memory.largest_scanout = 8 * kMiB;
  NvKeplerDisplay d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.scanout_bytes() == 8 * kMiB);
  CHECK(r.memory.asks.size() == 3 && r.memory.asks[0] == 32 * kMiB && r.memory.asks[1] == 16 * kMiB && r.memory.asks[2] == 8 * kMiB);
  d.stop();
  // A range that is not a power of two: the largest power of two inside it, starting on the next MiB.
  Rig q;
  NvKeplerDisplayConfig c = q.config();
  c.scanout_vram = 0x80000;
  c.scanout_limit = 1 * kMiB + 20 * kMiB;
  NvKeplerDisplay e(c);
  q.display = &e;
  CHECK(e.start() == S::Ok && e.scanout_vram() == kMiB && e.scanout_bytes() == 16 * kMiB);
}

// Each failure leaves nothing behind: no object, no mapping, the engine's interrupts off, the core channel down.
void expect_clean(Rig& r, NvKeplerDisplay& d, uint32_t allocations) {
  CHECK(!d.running() && d.display() == nullptr);
  CHECK(r.memory.live == 0 && r.instmem.allocation_count() == allocations && !r.memory.real.mapped());
  CHECK((r.fake.bar.peek(0x610490 + r.core_ctrl * 0x10) & 3u) == 0);
  CHECK(r.fake.bar.peek(0x6100b0) == 0);
  CHECK((r.fake.bar.peek(0x00dc08) & (1u << 3 | 1u << 19)) == 0);
}

void failures() {
  for (int n = 0; n < 3; ++n) {
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.memory.allocations_left = n;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == NvKeplerDisplayStep::Memory);
    expect_clean(r, d, allocations);
  }
  {
    // The VBIOS never gives the display up: 2 s, Timeout, the block given back, INST never written.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.fake.set_vbios_owned();
    r.fake.vbios_stuck = true;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    const uint64_t before = r.fake.time.now_us();
    CHECK(d.start() == S::Timeout && d.step() == NvKeplerDisplayStep::Engine && d.evo_status() == ev::NvEvoStatus::Timeout);
    CHECK(r.fake.time.now_us() - before >= 2'000'000);
    CHECK(r.fake.bar.writes_to(0x610010).empty());
    expect_clean(r, d, allocations);
  }
  {
    // The core channel never starts.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.fake.stick_channel(r.core_ctrl);
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvKeplerDisplayStep::CoreChannel);
    CHECK(r.memory.live == 0 && r.instmem.allocation_count() == allocations && r.fake.bar.peek(0x6100b0) == 0);
  }
  {
    // GET_CAPABILITIES is never answered: the channel is stopped again and the engine shut down.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.answer_caps = false;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvKeplerDisplayStep::Capabilities && r.caps_requests == 1);
    expect_clean(r, d, allocations);
  }
  {
    // BAR1 refuses every scanout size down to 8 MiB.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.memory.largest_scanout = 4 * kMiB;
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == NvKeplerDisplayStep::Scanout);
    CHECK(r.memory.asks.size() == 3 && r.memory.asks.back() == 8 * kMiB);
    expect_clean(r, d, allocations);
  }
  {
    // Configurations refused before anything is touched.
    Rig r;
    const size_t writes = r.fake.bar.writes().size();
    NvKeplerDisplayConfig c = r.config();
    c.memory = nullptr;
    NvKeplerDisplay a(c);
    CHECK(a.start() == S::BadArgument);
    c = r.config();
    c.scanout_limit = c.scanout_vram + 4 * kMiB;
    NvKeplerDisplay small(c);
    CHECK(small.start() == S::BadArgument && small.step() == NvKeplerDisplayStep::Scanout);
    c = r.config();
    c.scanout_vram = kVram, c.scanout_limit = kVram;
    NvKeplerDisplay past(c);
    CHECK(past.start() == S::BadArgument);
    c = r.config();
    c.scanout_limit = kVram + kMiB;
    NvKeplerDisplay beyond(c);
    CHECK(beyond.start() == S::BadArgument);
    c = r.config();
    c.chipset = 0x50;   // NV50: EVO1
    NvKeplerDisplay nv50(c);
    CHECK(nv50.start() == S::Unsupported && nv50.step() == NvKeplerDisplayStep::Identify);
    c.chipset = 0x1ff;  // nothing
    NvKeplerDisplay none(c);
    CHECK(none.start() == S::Unsupported);
    CHECK(r.fake.bar.writes().size() == writes && r.memory.live == 0);
    // start() twice.
    NvKeplerDisplay d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.start() == S::BadState && d.running());
  }
}

void status_mapping() {
  CHECK(nvk_display_status(ev::NvEvoStatus::Ok) == S::Ok);
  CHECK(nvk_display_status(ev::NvEvoStatus::Timeout) == S::Timeout);
  CHECK(nvk_display_status(ev::NvEvoStatus::DeviceLost) == S::DeviceLost);
  CHECK(nvk_display_status(ev::NvEvoStatus::NoSpace) == S::OutOfMemory);
  CHECK(nvk_display_status(ev::NvEvoStatus::NotFound) == S::NoFirmware);
  CHECK(nvk_display_status(ev::NvEvoStatus::GspOwned) == S::Unsupported);
  CHECK(nvk_display_status(ev::NvEvoStatus::BadCommand) == S::BadArgument);
  CHECK(nvk_display_status(ev::NvEvoStatus::TrainingFailed) == S::BadState);
  CHECK(nvk_display_step_name(NvKeplerDisplayStep::Capabilities)[0] == 'd');
}

// --- The device ----------------------------------------------------------------------------------------------------------------------------

// The EVO2 core channel on the board: CHAN_CTRL (A2 of FakeNvEvoDisplay: started at once), the push word, PUT followed by GET at once,
// the push buffer decoded from VRAM, and the core notifier: GET_CAPABILITIES sets DONE in CAPABILITIES_4, an UPDATE with NOTIFY sets the
// notifier's DONE bit and arms the methods. The sync buffer is found the way the engine finds it: INST (0x610010) gives the instance
// block, the RAMHT entry of 0xf0000000 for user 0 the ctxdma, word 1 of the GF119 ctxdma its start >> 8 (DisplayEvo.md 6.5).
struct BoardEngine {
  explicit BoardEngine(nvktest::FakeNvKeplerBoard& board) : b(board), evo(*ev::nv_evo_identify_chipset(0xe4)) {
    b.bar0.poke(0x612004, 0xfu | 0x7u << 4 | 0xfu << 8);
    b.bar0.poke(0x022448, 4);
    ev::NvEvoChannelId core;
    (void)ev::nv_evo_channel(evo, ev::NvEvoChannelKind::Core, 0, core);
    ctrl = 0x610490 + core.ctrl * 0x10;
    user = ev::nv_evo_user_area(evo, core).offset;
    b.bar0.define(ctrl).on_write([this](uint64_t written) {
      uint32_t v = static_cast<uint32_t>(written);
      v = (v & 3u) == 3u ? ((v & ~0x80000000u & ~0x001f0000u) | 0x00020000u) : (v & ~0x001f0000u);
      if ((v & 3u) == 0) last_put = 0;
      b.bar0.poke(ctrl, v);
    });
    b.bar0.define(ctrl + 4).on_write([this](uint64_t v) { push = (uint64_t{static_cast<uint32_t>(v)} & ~uint64_t{0xf}) << 8; });   // target in bits 1:0
    b.bar0.define(user).on_write([this](uint64_t put) {
      const ArrayView<const uint32_t> ring(reinterpret_cast<const uint32_t*>(b.vram.data() + push), 1024);
      (void)ev::nv_evo_decode_push(evo.push_format, ring, last_put, static_cast<uint32_t>(put), [this](uint32_t m, uint32_t d) { method(m, d); });
      last_put = static_cast<uint32_t>(put);
      b.bar0.poke(user + 4, put);
    });
    for (uint32_t i = 0; i < 4; ++i) {
      b.bar0.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);
      b.bar0.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);
    }
  }
  uint64_t sync_buffer() const {
    const uint64_t block = (b.bar0.peek(0x610010) & ~uint64_t{0xff}) << 8;
    uint32_t context = 0;
    std::vector<uint32_t> ramht(1024);
    for (uint32_t i = 0; i < 1024; ++i) ramht[i] = b.vram.read32(block + i * 4);
    if (!ramht_find(ArrayView<const uint32_t>(ramht.data(), ramht.size()), 0xf0000000u, 0, context)) return ~uint64_t{0};
    const uint32_t object = context >> 9 & 0x3fffu;
    return uint64_t{b.vram.read32(block + object + 4)} << 8;
  }
  void method(uint32_t m, uint32_t d) {
    if (m == 0x84) {
      notify = (d >> 31) != 0;
      offset = d & 0xffcu;
      return;
    }
    if (m == 0x8c || m == 0x80) {
      const uint64_t sync = sync_buffer();
      if (sync == ~uint64_t{0}) return;
      m == 0x8c ? ++caps : ++updates;
      if (!notify) return;
      const uint64_t word = sync + offset + (m == 0x8c ? 16u : 0u);
      b.vram.write32(word, b.vram.read32(word) | 1u);
      if (m == 0x80) {
        for (const auto& kv : assembly) b.bar0.poke(0x640000 + kv.first, kv.second);
      }
      return;
    }
    assembly[m] = d;
    b.bar0.poke(0x660000 + m, d);
  }
  void light_head0() {
    const std::pair<uint32_t, uint32_t> armed[] = {{0x200, 0x0101u}, {0x404, 5u << 6}, {0x414, kTotal},     {0x418, kSyncEnd},
                                                   {0x41c, kBlankEnd}, {0x420, kBlankStart}, {0x450, 148500000}};
    for (const auto& a : armed) {
      b.bar0.poke(0x640000 + a.first, a.second);
      b.bar0.poke(0x660000 + a.first, a.second);
      assembly[a.first] = a.second;
    }
  }
  nvktest::FakeNvKeplerBoard& b;
  ev::NvEvoChip evo;
  uint32_t ctrl = 0, user = 0, last_put = 0, offset = 0, caps = 0, updates = 0;
  uint64_t push = 0;
  bool notify = false;
  std::map<uint32_t, uint32_t> assembly;
};

NvKeplerDeviceConfig board_config(nvktest::FakeNvKeplerBoard& b, ConstByteView vbios) {
  NvKeplerDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.windows = &b.vram;
  c.firmware = &b.firmware;
  c.bar1_bytes = nvktest::kBoardBar1Bytes;
  c.bar2_bytes = nvktest::kBoardBar2Bytes;
  c.pci_device = 0x1180;
  c.vbios.platform = vbios;
  c.display = true;
  return c;
}

void device_level() {
  constexpr uint32_t kPdisp = 0x04000000u, kGpio = 0x00200000u;
  {
    nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
    BoardEngine engine(b);
    engine.light_head0();
    KeplerDisplayVbios image(true);
    const uint64_t heap = b.arena.live_heap_allocations();
    NvKeplerDevice dev(board_config(b, image.view()));
    const NvKeplerStatus s = dev.start();
    if (s != S::Ok) printf("  start: %s\n", dev.status());
    CHECK(s == S::Ok && dev.running() && dev.vbios_loaded());
    if (dev.display_status() != S::Ok) printf("  display: %s %s\n", nvk_display_step_name(dev.display_step()), nv_kepler_status_name(dev.display_status()));
    CHECK(dev.display_status() == S::Ok && dev.display() != nullptr && dev.display_device() != nullptr);
    CHECK(engine.caps == 1 && engine.updates >= 1);
    // The display came after the rest (PGRAPH's last init write before INST), its objects in the instance heap, its scanout below the
    // tag RAM, PDISP handled.
    if (dev.display() == nullptr) {
      fflush(stdout);
      return;
    }
    NvKeplerDisplay& d = *dev.display();
    CHECK(d.instance_block().address >= dev.instance_heap() && d.instance_block().address < dev.instance_heap() + dev.instance_heap_bytes());
    CHECK(b.bar0.peek(0x610010) == ((d.instance_block().address >> 8) | 9u));
    CHECK(d.scanout_vram() + d.scanout_bytes() <= dev.tag_ram() && d.scanout_bytes() == 32 * kMiB);
    CHECK((b.bar0.peek(0x000640) & kPdisp) == kPdisp);
    CHECK(d.lit() && dev.display_device()->head_connector(0) == 0 && dev.display_device()->width() == 1920);
    // PDISP through the PMC dispatch: an awaken interrupt acknowledged by the display.
    b.bar0.poke(0x610088, 0x1);
    b.bar0.poke(0x61008c, 0x1);
    b.bar0.define(0x61008c).write_one_to_clear();
    b.bar0.poke(0x000100, kPdisp);
    CHECK(dev.poll() == S::Ok && dev.counters().display_interrupts == 1 && b.bar0.peek(0x61008c) == 0);
    b.bar0.poke(0x610088, 0);
    // The HPD line (3) went low: acknowledged by the GPIO handler, handed to hot plug, the connectors looked at again.
    CHECK((b.bar0.peek(0x00dc08) & (1u << 3 | 1u << 19)) == (1u << 3 | 1u << 19));
    b.bar0.define(0x00dc00).write_one_to_clear();
    b.bar0.poke(0x00dc00, 1u << 19);
    b.bar0.poke(0x000100, kGpio);
    CHECK(dev.poll() == S::Ok && d.hotplug_refreshes() == 1 && b.bar0.peek(0x00dc00) == 0);
    b.bar0.poke(0x000100, 0);
    // Suspend: the display stopped (PDISP masked, the engine's interrupts off); resume: back, taken over again.
    CHECK(dev.suspend() == S::Ok && dev.display() == nullptr && dev.display_device() == nullptr);
    CHECK((b.bar0.peek(0x000640) & kPdisp) == 0 && b.bar0.peek(0x6100b0) == 0);
    const NvKeplerStatus r = dev.resume();
    if (r != S::Ok) printf("  resume: %s gpio %d\n", dev.status(), static_cast<int>(dev.devinit().gpio));
    CHECK(r == S::Ok && dev.display_status() == S::Ok && dev.display() != nullptr && dev.display()->lit());
    CHECK((b.bar0.peek(0x000640) & kPdisp) == kPdisp && engine.caps == 2);
    dev.stop();
    CHECK(dev.display() == nullptr && (b.bar0.peek(0x6100b0)) == 0 && (b.bar0.peek(engine.ctrl) & 3u) == 0);
    CHECK(b.untouched(heap));
  }
  {
    // Switched off: the GPU runs, the display is left alone and PDISP stays masked.
    nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
    BoardEngine engine(b);
    KeplerDisplayVbios image(true);
    NvKeplerDeviceConfig c = board_config(b, image.view());
    c.display = false;
    NvKeplerDevice dev(c);
    CHECK(dev.start() == S::Ok && dev.display() == nullptr && dev.display_status() == S::Unsupported);
    CHECK((b.bar0.peek(0x000640) & kPdisp) == 0 && b.bar0.writes_to(0x610010).empty());
  }
  {
    // No VBIOS image (a posted board): no outputs to drive.
    nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
    NvKeplerDevice dev(board_config(b, ConstByteView()));
    CHECK(dev.start() == S::Ok && dev.display() == nullptr && dev.display_status() == S::NoFirmware);
    CHECK((b.bar0.peek(0x000640) & kPdisp) == 0);
  }
  {
    // The display engine does not answer (no model: GET_CAPABILITIES never completes): the GPU still runs, the display's objects are given
    // back and PDISP stays masked.
    nvktest::FakeNvKeplerBoard b(0xe4, 0x1180);
    b.bar0.poke(0x612004, 0xfu | 0x7u << 4 | 0xfu << 8);
    b.bar0.poke(0x022448, 4);
    KeplerDisplayVbios image(true);
    NvKeplerDevice dev(board_config(b, image.view()));
    CHECK(dev.start() == S::Ok && dev.running() && dev.display() == nullptr);
    CHECK(dev.display_status() == S::Timeout && dev.display_step() == NvKeplerDisplayStep::Capabilities);
    CHECK((b.bar0.peek(0x000640) & kPdisp) == 0 && b.bar0.peek(0x6100b0) == 0);
  }
}

}  // namespace

int main() {
  bring_up_and_takeover();
  nothing_lit();
  scanout_fallback();
  failures();
  status_mapping();
  device_level();
  return nvktest::report("NvKeplerDisplayTest");
}
