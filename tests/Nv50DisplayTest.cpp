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

// Nv50Display (J1, docs/Hardware/Nvidia/NV50Tesla.md 12) on the EVO1 engine model of FakeNvEvoDisplay.hpp (G84 and GT215), this unit's
// instance memory over FakeNv50Vram and the synthetic VBIOS of FakeNv50DisplayVbios.hpp:
//   - the objects: the 64 KiB instance block (64 KiB aligned), the sync buffer and the push buffer, all in the instance heap;
//   - the ctxdmas of section 12 in the display's own block: SYNCBUF, VRAM, the pitch framebuffer (kind 0) and the tiled one (kind 0x7a),
//     each in the RAMHT for the core channel with the NV50 context word (object << 10 | user << 28 | user), and the form of
//     nv_evo_encode_ctxdma for the chip;
//   - the block flushed through the BAR write path before INST is written, INST = (block >> 8) | 9, the core channel on its VRAM push
//     buffer, SET_CONTEXT_DMA_NOTIFIER = SYNCBUF and GET_CAPABILITIES answered;
//   - the takeover of a head the VBIOS lit (SOR 0 armed for head 0 with a 1080p raster), the scanout mapped through BAR1 with kind 0 and
//     the picture drawn there, hot plug on the HPD line of the GPIO table (both edges enabled in 0xe050), an edge elsewhere ignored;
//   - the display interrupt (INTR_0 bit 26's work), a lost device;
//   - stop() and a second round leaving nothing behind;
//   - a board with nothing lit, the scanout area falling back to 16 and 8 MiB, and every failure (each object, a VBIOS that never lets go,
//     a core channel that never starts, capabilities that never come, BAR1 refusing every size, bad configurations, a non-EVO1 chip)
//     leaving no object, no mapping and the engine off.
#include <functional>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50DisplayVbios.hpp"
#include "FakeNv50Vram.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Display.hpp"

using namespace hardware::nv_nv50;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeNvEvoDisplay;
using nv50test::FakeNv50Vram;
using nv50test::Nv50DisplayVbios;
using S = Nv50DisplayStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kVram = 64 * kMiB;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 4 * kMiB;
constexpr uint64_t kBar1 = 256 * kMiB;
constexpr uint32_t kGpioEnable = 0x00e050;   // NV50 GPIO interrupt enables, lines 0-15 (rising 15:0, falling 31:16)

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

struct Links final : ev::INvEvoLinkProvider {
  hardware::IDpcdAux* dpcd(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
  hardware::II2cBus* ddc(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
};

// The display's memory over the real instance memory, with failures on demand.
struct Memory final : INv50DisplayMemory {
  Memory(Nv50Instmem& instmem, FakeNv50Vram& vram) : real(instmem, vram) {}
  Optional<Nv50Object> allocate(uint64_t bytes, uint64_t align) override {
    if (allocations_left == 0) return {};
    if (allocations_left > 0) --allocations_left;
    Optional<Nv50Object> o = real.allocate(bytes, align);
    if (o.has_value()) ++live;
    return o;
  }
  void release(const Nv50Object& object) override {
    --live;
    real.release(object);
  }
  Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) override {
    asks.push_back(bytes);
    if (bytes > largest_scanout) return {};
    return real.map_scanout(vram, bytes);
  }
  void unmap_scanout() override { real.unmap_scanout(); }
  bool flush() override {
    ++flushes;
    flush_writes_at = writes_now ? writes_now() : 0;
    return real.flush();
  }
  Nv50InstmemDisplayMemory real;
  int allocations_left = -1;
  uint64_t largest_scanout = ~uint64_t{0};
  std::vector<uint64_t> asks;
  int live = 0;
  uint32_t flushes = 0;
  size_t flush_writes_at = 0;
  std::function<size_t()> writes_now;
};

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip c;
  if (!mf::nvmf_describe_chip(chipset, &c)) ++nv50test::g_failed;
  return c;
}

Nv50InstmemConfig instmem_config() {
  Nv50InstmemConfig c;
  c.heap_address = kHeap;
  c.heap_bytes = kHeapBytes;
  c.bar1_bytes = kBar1;
  c.bar3_bytes = 16 * kMiB;
  return c;
}

// The 1080p raster as the EVO1 armed words hold it (vertical in 31:16, horizontal in 15:0).
constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u;

struct Rig {
  explicit Rig(uint16_t chipset = 0x84, bool light = true)
      : chipset(chipset), evo(*ev::nv_evo_identify_chipset(chipset)), fake(evo), chip(nv50test::chip(chipset)),
        vram(fake.bar, kVram, false), instmem(arena, memfifo(chipset), fake.bar, fake.time, vram), memory(instmem, vram), vbios(arena) {
    fake.bar.poke(0x00154c, 1u << 2);
    fake.bar.poke(0x101000, 0x00400000u | 3u << 24);   // 27 MHz crystal, flat-panel strap 3
    fake.bar.define(0x6013d4).width(1);
    fake.bar.define(0x6013d5).width(1);
    fake.bar.define(0x100c80).self_clearing(1);         // the BAR TLB flush completes at once
    fake.bar.poke(0x614004, (0x7u << 20) | (0x3u << 24) | (0x1u << 28));   // three DACs, two SORs, a PIOR
    vram.bar3_bytes = kHeapBytes;
    instmem_ok = instmem.start(instmem_config()) == Nv50InstmemStatus::Ok;
    Nv50VbiosSources sources;
    sources.platform = image.view();
    sources.only = vb::NvVbiosShadowKind::Platform;
    Nv50Identity identity;
    identity.chipset = chipset;
    identity.crystal_khz = 27000;
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x0400;
    vbios_ok = vbios.load(fake.bar, chip, identity, sources, ids) == Nv50VbiosStatus::Ok;
    bios.emplace(chip, fake.bar, fake.time, vbios);
    if (light) {
      // SOR 0 armed for head 0 with TMDS A at 24 bpp (EVO1: the OR's state word holds the depth), head 0's armed raster and clock.
      const uint32_t sor = (ev::nv_evo_evo1_sors(evo) == 4 ? 0x610794u : 0x610b70u) + 4u;   // 5.4
      fake.bar.poke(sor, 0x1u | 0x1u << 8 | 0x5u << 16);
      fake.bar.poke(0x610aec + 0x00, kBlankEnd);
      fake.bar.poke(0x610aec + 0x08, kBlankStart);
      fake.bar.poke(0x610aec + 0x10, kTotal);
      fake.bar.poke(0x610aec + 0x18, kSyncEnd);
      fake.bar.poke(0x610ad4, 148500);   // kHz
    }
    edid.by_dcb[0] = edid_1080p();
    ev::NvEvoChannelId core;
    (void)ev::nv_evo_channel(evo, ev::NvEvoChannelKind::Core, 0, core);
    core_ctrl = core.ctrl;
    user = ev::nv_evo_user_area(evo, core).offset;
    memory.writes_now = [this] { return fake.bar.writes().size(); };
    // The push buffer is handed to the engine model when its address is written (6.3), so every PUT after it is decoded.
    fake.bar.define(0x610204 + core.ctrl * 0x10).on_write([this](uint64_t v) {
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
        if (notify) fake.time.at(300, [this] { display->sync_words()[offset / 4] = 1u; });
      }
    };
  }
  Nv50DisplayConfig config() {
    Nv50DisplayConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.memory = &memory;
    c.bios = &bios.value();
    c.chipset = chipset;
    c.vram_bytes = kVram;
    c.scanout_vram = 0;
    c.scanout_limit = kHeap;
    c.name = "NVIDIA G84";
    c.edid = &edid;
    c.links = &links;
    return c;
  }

  uint16_t chipset;
  ev::NvEvoChip evo;
  FakeNvEvoDisplay fake;
  DmaArena arena;
  Nv50Chip chip;
  FakeNv50Vram vram;
  Nv50Instmem instmem;
  Memory memory;
  Nv50DisplayVbios image;
  Nv50Vbios vbios;
  Optional<Nv50DisplayBios> bios;
  Edid edid;
  Links links;
  Nv50Display* display = nullptr;
  bool instmem_ok = false, vbios_ok = false, notify = false, answer_caps = true;
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, push_word = 0;
};

// The RAMHT entry of `handle` for channel `user` as DisplayEvo.md 6.5 describes it: the hash folds the handle in 9-bit chunks (512
// entries) and XORs user << 5; an entry is { handle, context }, the next entry is tried while the slot holds another handle; an empty
// context ends the walk. The NV50 context word: object offset >> 4 in bits 27:10... read back as context >> 28 = the channel's user.
bool ramht_find(ArrayView<const uint32_t> block, uint32_t handle, uint32_t user, uint32_t& context) {
  constexpr uint32_t kBits = 9, kEntries = 512;
  uint32_t hash = 0;
  for (uint32_t rest = handle; rest != 0; rest >>= kBits) hash ^= rest & (kEntries - 1);
  hash = (hash ^ (user << (kBits - 4))) & (kEntries - 1);
  for (uint32_t i = 0; i < kEntries; ++i) {
    const uint32_t at = (hash + i) & (kEntries - 1);
    if (block[at * 2 + 1] == 0) return false;
    if (block[at * 2] == handle && (block[at * 2 + 1] >> 28) == user) {
      context = block[at * 2 + 1];
      return true;
    }
  }
  return false;
}

ArrayView<const uint32_t> words(const Nv50Object& o) {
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

void bring_up_and_takeover(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.instmem_ok && r.vbios_ok);
  const uint32_t allocations = r.instmem.allocation_count();
  Nv50Display d(r.config());
  r.display = &d;
  const S started = d.start();
  CHECK(started == S::Ok);
  if (started != S::Ok) {
    printf("  start: %s at %s (evo %s)\n", nv50_display_status_name(started), nv50_display_step_name(d.step()),
           ev::nv_evo_status_name(d.evo_status()));
    return;
  }
  CHECK(d.running() && d.step() == Nv50DisplayStep::None);
  // The objects, all in the instance heap (VRAM: EVO1's INST has no target).
  const Nv50Object& block = d.instance_block();
  CHECK(block.bytes == 0x10000 && (block.address & 0xffff) == 0 && d.sync_buffer().bytes == 0x1000 && d.core_push().bytes == 0x1000);
  CHECK((d.sync_buffer().address & 0xfff) == 0 && (d.core_push().address & 0xfff) == 0 && r.memory.live == 3);
  CHECK(block.address >= kHeap && block.address < kHeap + kHeapBytes && d.core_push().address >= kHeap);
  CHECK(r.instmem.allocation_count() >= allocations + 3);
  // The ctxdmas of section 12, in the display's own block, and their RAMHT entries.
  ArrayView<const uint32_t> b = words(block);
  ev::NvEvoCtxDma sync;
  sync.start = d.sync_buffer().address, sync.limit = d.sync_buffer().address + 0xfff;
  ev::NvEvoCtxDma all;
  all.start = 0, all.limit = kVram - 1;
  CHECK(ctxdma_matches(r, b, d.sync_ctxdma(), sync));
  CHECK(ctxdma_matches(r, b, d.vram_ctxdma(), all));
  CHECK(ctxdma_matches(r, b, d.framebuffer_ctxdma(), ev::nv_evo_framebuffer_ctxdma(r.evo, kVram, kNv50ScanoutKindPitch)));
  CHECK(ctxdma_matches(r, b, d.tiled_framebuffer_ctxdma(), ev::nv_evo_framebuffer_ctxdma(r.evo, kVram, kNv50ScanoutKindTiled)));
  CHECK(d.tiled_framebuffer_ctxdma() != d.framebuffer_ctxdma());
  uint32_t context = 0;
  const auto nv50_context = [](uint32_t object) { return object << 10 | 0u << 28 | 0u; };   // (obj << 10) | (user << 28) | user, user 0
  CHECK(ramht_find(b, 0xf0000000u, 0, context) && context == nv50_context(d.sync_ctxdma()));
  CHECK(ramht_find(b, 0xf0000001u, 0, context) && context == nv50_context(d.vram_ctxdma()));
  CHECK(ramht_find(b, 0xfb000000u, 0, context) && context == nv50_context(d.framebuffer_ctxdma()));
  CHECK(ramht_find(b, 0xfb00007au, 0, context) && context == nv50_context(d.tiled_framebuffer_ctxdma()));
  // 7.2: the block flushed through the BAR write path (0x070000) before INST was written; INST; the interrupt enables.
  CHECK(r.memory.flushes >= 1);
  const auto writes = r.fake.bar.writes();
  size_t inst_at = writes.size(), flush_at = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x610010 && inst_at == writes.size()) inst_at = i;
    if (writes[i].offset == 0x070000 && (writes[i].value & 1) && i < inst_at) flush_at = i;
  }
  CHECK(inst_at < writes.size() && writes[inst_at].value == ((block.address >> 8) | 9u));
  CHECK(flush_at < inst_at);
  CHECK(r.fake.bar.peek(0x61002c) == 0x370);
  // 6.3: the core channel on its VRAM push buffer, running; 7.5 steps 4 and 5.
  CHECK(r.push_word == (1u | static_cast<uint32_t>(d.core_push().address >> 8)));
  CHECK((r.fake.bar.peek(0x610200 + r.core_ctrl * 0x10) & 3u) == 3u);
  bool found = false;
  CHECK(r.fake.method_value(r.user, 0x88, &found) == 0xf0000000u && found);
  CHECK(r.caps_requests == 1 && r.fake.decode_errors.empty());
  CHECK(d.resources().head_mask == 0x3 && d.resources().sor_mask == 0x3 && d.resources().dac_mask == 0x7);
  // 7.5 step 7 and the takeover: head 0 kept, shown from the scanout area.
  CHECK(d.boot_state().count == 1 && d.boot_state().lit_heads == 1);
  CHECK(d.lit() && d.display() != nullptr);
  ev::NvEvoDisplayDevice& dev = *d.display();
  CHECK(dev.head_connector(0) == 0 && dev.width() == 1920 && dev.height() == 1080 && dev.taken_over());
  CHECK(r.updates >= 1);
  CHECK(d.scanout_vram() == 0 && d.scanout_bytes() == 32 * kMiB && r.memory.asks.size() == 1);
  // The scanout through BAR1 with kind 0 (9.5: pitch), the picture cleared there.
  CHECK(r.memory.real.mapped());
  const uint64_t fb = r.memory.real.bar1_offset();
  const uint64_t pte = r.vram.pte(r.instmem.bar_block().address, fb);
  CHECK((pte & 1) && ((pte >> 40) & 0x7f) == kNv50ScanoutKindPitch);
  CHECK(r.vram.translate(r.instmem.bar_block().address, fb) == std::optional<uint64_t>(0));
  CHECK(r.vram.data()[0] == 0 && r.vram.data()[1920 * 4 * 1080 - 1] == 0);
  // 12.13.2: connector 0 (HDMI-A, hot-plug A = GPIO function 0x07 on line 3) watched on both edges; the others have no pin.
  CHECK(d.watched_connectors() == 0x1);
  CHECK((r.fake.bar.peek(kGpioEnable) & (1u << 3 | 1u << 19)) == (1u << 3 | 1u << 19));
  // An edge elsewhere does nothing; one on line 3 refreshes the connectors.
  Nv50GpioEvents edges;
  edges.rising = 1u << 7;
  CHECK(d.gpio_edges(edges) == 0 && d.hotplug_refreshes() == 0);
  edges.rising = 0, edges.falling = 1u << 3;
  const uint32_t reads = r.edid.reads;
  CHECK(d.gpio_edges(edges) == 0x1 && d.hotplug_refreshes() == 1 && r.edid.reads > reads && d.lit());
  // The display interrupt (INTR_0 bit 26): nothing pending in the display's status registers is not ours; all-ones is a lost device.
  CHECK(!d.interrupt() && d.interrupts() == 1);
  r.fake.bar.poke(0x610020, 0xffffffffu);
  r.fake.bar.poke(0x610024, 0xffffffffu);
  (void)d.interrupt();
  CHECK(d.interrupts() == 2);
  r.fake.bar.poke(0x610020, 0);
  r.fake.bar.poke(0x610024, 0);

  // stop(): everything undone.
  d.stop();
  CHECK(!d.running() && d.display() == nullptr && !d.lit());
  CHECK((r.fake.bar.peek(0x610200 + r.core_ctrl * 0x10) & 3u) == 0);
  CHECK((r.fake.bar.peek(kGpioEnable) & (1u << 3 | 1u << 19)) == 0);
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
  Rig r(0x84, false);
  r.edid.by_dcb.clear();
  Nv50Display d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.running() && !d.lit() && d.display() != nullptr);
  CHECK(d.boot_state().count == 0 && d.display()->last_error() == ev::NvEvoDisplayError::NoLitHead);
  // A hot-plug edge makes it try again (still no monitor: still dark, still running).
  Nv50GpioEvents edges;
  edges.rising = 1u << 3;
  CHECK(d.gpio_edges(edges) == 0x1 && d.hotplug_refreshes() == 1 && !d.lit() && d.running());
}

void scanout_fallback() {
  Rig r;
  r.memory.largest_scanout = 8 * kMiB;
  Nv50Display d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.scanout_bytes() == 8 * kMiB);
  CHECK(r.memory.asks.size() == 3 && r.memory.asks[0] == 32 * kMiB && r.memory.asks[1] == 16 * kMiB && r.memory.asks[2] == 8 * kMiB);
  d.stop();
  // A range that is not a power of two: the largest power of two inside it, starting on the next MiB.
  Rig q;
  Nv50DisplayConfig c = q.config();
  c.scanout_vram = 0x80000;
  c.scanout_limit = 1 * kMiB + 20 * kMiB;
  Nv50Display e(c);
  q.display = &e;
  CHECK(e.start() == S::Ok && e.scanout_vram() == kMiB && e.scanout_bytes() == 16 * kMiB);
}

// Each failure leaves nothing behind: no object, no mapping, the engine's interrupts off, the core channel down.
void expect_clean(Rig& r, Nv50Display& d, uint32_t allocations) {
  CHECK(!d.running() && d.display() == nullptr);
  CHECK(r.memory.live == 0 && r.instmem.allocation_count() == allocations && !r.memory.real.mapped());
  CHECK((r.fake.bar.peek(0x610200 + r.core_ctrl * 0x10) & 3u) == 0);
  CHECK((r.fake.bar.peek(kGpioEnable) & (1u << 3 | 1u << 19)) == 0);
}

void failures() {
  for (int n = 0; n < 3; ++n) {
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.memory.allocations_left = n;
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == Nv50DisplayStep::Memory);
    expect_clean(r, d, allocations);
  }
  {
    // The VBIOS never gives the display up: Timeout, the block given back, INST never written.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.fake.set_vbios_owned();
    r.fake.vbios_stuck = true;
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == Nv50DisplayStep::Engine && d.evo_status() == ev::NvEvoStatus::Timeout);
    CHECK(r.fake.bar.writes_to(0x610010).empty());
    expect_clean(r, d, allocations);
  }
  {
    // The core channel never starts.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.fake.stick_channel(r.core_ctrl);
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == Nv50DisplayStep::CoreChannel);
    CHECK(r.memory.live == 0 && r.instmem.allocation_count() == allocations);
  }
  {
    // GET_CAPABILITIES is never answered: the channel is stopped again and the engine shut down.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.answer_caps = false;
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == Nv50DisplayStep::Capabilities && r.caps_requests == 1);
    expect_clean(r, d, allocations);
  }
  {
    // BAR1 refuses every scanout size down to 8 MiB.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.memory.largest_scanout = 4 * kMiB;
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == Nv50DisplayStep::Scanout);
    CHECK(r.memory.asks.size() == 3 && r.memory.asks.back() == 8 * kMiB);
    expect_clean(r, d, allocations);
  }
  {
    // The owner has no BAR1 window: the mapping is given back and the step fails.
    Rig r;
    const uint32_t allocations = r.instmem.allocation_count();
    r.vram.refuse_bar1 = true;
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == Nv50DisplayStep::Scanout);
    // The BAR1 page tables the mapping needed stay with the instance memory (as after stop()); every display object is given back.
    CHECK(!d.running() && r.memory.live == 0 && !r.memory.real.mapped());
    CHECK(r.instmem.allocation_count() >= allocations && r.instmem.allocation_count() < allocations + 3);
    CHECK((r.fake.bar.peek(0x610200 + r.core_ctrl * 0x10) & 3u) == 0);
    // The BAR1 space is free again: the same range maps once more.
    const Optional<uint64_t> again = r.instmem.bar1_map(0, 8 * kMiB, 0, 16);
    CHECK(again.has_value() && again.value() == 0 && r.instmem.bar1_unmap(again.value()));
  }
  {
    // Configurations refused before anything is touched.
    Rig r;
    const size_t writes = r.fake.bar.writes().size();
    Nv50DisplayConfig c = r.config();
    c.memory = nullptr;
    Nv50Display a(c);
    CHECK(a.start() == S::BadArgument);
    c = r.config();
    c.bios = nullptr;
    Nv50Display nobios(c);
    CHECK(nobios.start() == S::BadArgument);
    c = r.config();
    c.scanout_limit = c.scanout_vram + 4 * kMiB;
    Nv50Display small(c);
    CHECK(small.start() == S::BadArgument && small.step() == Nv50DisplayStep::Scanout);
    c = r.config();
    c.scanout_vram = kVram, c.scanout_limit = kVram;
    Nv50Display past(c);
    CHECK(past.start() == S::BadArgument);
    c = r.config();
    c.scanout_limit = kVram + kMiB;
    Nv50Display beyond(c);
    CHECK(beyond.start() == S::BadArgument);
    c = r.config();
    c.chipset = 0xe4;   // GK104: EVO2, not this family's display
    Nv50Display kepler(c);
    CHECK(kepler.start() == S::Unsupported && kepler.step() == Nv50DisplayStep::Identify);
    c.chipset = 0x1ff;  // nothing
    Nv50Display none(c);
    CHECK(none.start() == S::Unsupported);
    CHECK(r.fake.bar.writes().size() == writes && r.memory.live == 0);
    // start() twice.
    Nv50Display d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Ok && d.start() == S::BadState && d.running());
  }
}

void status_mapping() {
  CHECK(nv50_display_status(ev::NvEvoStatus::Ok) == S::Ok);
  CHECK(nv50_display_status(ev::NvEvoStatus::Timeout) == S::Timeout);
  CHECK(nv50_display_status(ev::NvEvoStatus::DeviceLost) == S::DeviceLost);
  CHECK(nv50_display_status(ev::NvEvoStatus::NoSpace) == S::OutOfMemory);
  CHECK(nv50_display_status(ev::NvEvoStatus::NotFound) == S::NotFound);
  CHECK(nv50_display_status(ev::NvEvoStatus::GspOwned) == S::Unsupported);
  CHECK(nv50_display_status(ev::NvEvoStatus::BadCommand) == S::BadArgument);
  CHECK(nv50_display_status(ev::NvEvoStatus::TrainingFailed) == S::BadState);
  CHECK(nv50_display_step_name(Nv50DisplayStep::Capabilities)[0] == 'd');
  CHECK(nv50_display_status_name(S::NotFound)[0] != '?');
}

}  // namespace

int main() {
  bring_up_and_takeover(0x84);
  bring_up_and_takeover(0xa3);
  nothing_lit();
  scanout_fallback();
  failures();
  status_mapping();
  return nv50test::report("Nv50DisplayTest");
}
