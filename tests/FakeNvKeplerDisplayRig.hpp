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

// Host tests only: the rig of the Kepler display tests (NvKeplerDisplayTest, NvKeplerDisplayPlanesTest): a GK104 whose display engine is
// DisplayEvo's model (FakeNvEvoDisplay), whose VRAM and BARs are this unit's model (FakeNvKeplerVram) behind the real NvKeplerInstmem, and
// whose VBIOS is the synthetic display image of FakeNvKeplerDisplayVbios.hpp, with a small model of the core channel written from
// DisplayEvo.md 7.5 steps 4 and 5 and 9.4 (GET_CAPABILITIES fills DONE into the notifier the last SET_NOTIFIER_CONTROL named; an UPDATE
// arms the assembly state and, with NOTIFY, writes the core notifier). Also the RAMHT walk of 6.5 and the ctxdma comparison.
#pragma once
#include <functional>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerDisplayVbios.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplay.hpp"

namespace nvkdisplaytest {

using namespace hardware::nv_kepler;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using drivertest::DmaArena;
using drivertest::FakeNvEvoDisplay;
using nvktest::FakeNvKeplerVram;
using nvktest::KeplerDisplayVbios;
using S = NvKeplerStatus;

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kVram = 64 * kMiB;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 4 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;

// A 1080p60 monitor: EDID 1.3 base block with one detailed timing (148.5 MHz, 1920+280 x 1080+45), from the EDID 1.4 layout.
inline std::vector<uint8_t> edid_1080p() {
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

inline NvKeplerInstmemConfig instmem_config() {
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
    c.planes = planes;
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
  bool planes = false;   // NvKeplerDisplayConfig::planes (the plane tests turn it on)
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, push_word = 0;
};

// The RAMHT entry of `handle` for channel `user`, walked as 6.5 describes: the hash folds the handle in 9-bit chunks (512 entries) and XORs
// user << 5; an entry is { handle, context }, the next entry is tried while the slot holds another handle; an empty context ends the walk.
inline bool ramht_find(ArrayView<const uint32_t> block, uint32_t handle, uint32_t user, uint32_t& context) {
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

inline ArrayView<const uint32_t> words(const NvKeplerObject& o) {
  return ArrayView<const uint32_t>(reinterpret_cast<const uint32_t*>(o.view.data()), o.view.size() / 4);
}

inline bool ctxdma_matches(const Rig& r, ArrayView<const uint32_t> block, uint32_t object, const ev::NvEvoCtxDma& dma) {
  uint32_t expect[6] = {};
  for (uint32_t i = 0; i < 6; ++i) expect[i] = block[object / 4 + i];   // words the form leaves alone stay as they are
  if (ev::nv_evo_encode_ctxdma(r.evo, dma, ArrayView<uint32_t>(expect, 6)) != ev::NvEvoStatus::Ok) return false;
  for (uint32_t i = 0; i < 6; ++i) {
    if (block[object / 4 + i] != expect[i]) return false;
  }
  return true;
}

}  // namespace nvkdisplaytest
