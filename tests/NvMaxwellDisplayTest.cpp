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

// NvMaxwellDisplayEngine (MaxwellPascal.md 12, DisplayEvo.md 6.3, 6.5, 7.3, 7.5, 12.13.2) on GM107, GM204 and GP104: the display engine
// is DisplayEvo's model (tests/FakeNvEvoDisplay.hpp, read only: hand-over, channel control, PUT/GET and the push buffer decode), the
// VBIOS the synthetic display image of FakeNvMaxwellDisplayVbios.hpp read by the real NvMaxwellVbios and NvMaxwellDisplayBios, the VRAM
// a host-memory double of INvMaxwellDisplayMemory with failures on demand. On top, a small model of the core channel written from 7.5
// steps 4 and 5 and 9.4: GET_CAPABILITIES fills DONE into the notifier the last SET_NOTIFIER_CONTROL named, and an UPDATE with NOTIFY
// arms the assembly state and writes the core notifier.
//
// What is checked:
//   - section 12's class table against DisplayEvo's identification for every display chip, GM108 and GM108's GM107_DISP, the Tegra parts refused;
//   - the objects (one 128 KiB VRAM block: instance at +0, sync at +64 KiB, push at +68 KiB), the BAR flush before INST, INST =
//     (block >> 8) | 9, the core channel's push word written to 0x610494 (GM107, GM204) or to the GP102 register 0x611494 (GP104) with
//     the VRAM target, SET_CONTEXT_DMA_NOTIFIER = 0xf0000000 and GET_CAPABILITIES;
//   - on GM107 the takeover of the head the VBIOS lit (SOR 0, 1080p60), the 32 MiB scanout area and its fall-back to 16 and 8 MiB;
//   - hot plug: the DCB's connectors 0 and 1 watched on lines 3 and 4 (both edges, 0x00dc08), an edge on line 3 handed to the display
//     through the PMC GPIO/I2C bit refreshes the connectors, an edge on another line does not;
//   - the PMC bits (DISP 0x04000000, GPIO/I2C 0x00200000), interrupt() ignoring other bits; a core channel exception acknowledged in the
//     GF119 word (0x6101f0, GM204) or the GP102 word (0x6111f0, GP104);
//   - every failure (no memory for the objects, no scanout area, the VBIOS never giving the display up, a core channel that never starts,
//     capabilities that never come, missing services, a chip without a display) leaving nothing allocated, the core channel down and the
//     edges off; stop() undoing everything, and a second start after stop.
#include <functional>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "FakeNvMaxwellDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVbios.hpp"

using namespace hardware::nv_maxwell;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using drivertest::DmaArena;
using drivertest::FakeNvEvoDisplay;
using nvmaxtest::g_failed;
using S = NvMaxwellStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kVram = 2048 * kMiB;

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

// No sink has an AUX channel or a DDC bus (no DP output is lit, and 148.5 MHz needs no scrambling).
struct Links final : ev::INvEvoLinkProvider {
  hardware::IDpcdAux* dpcd(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
  hardware::II2cBus* ddc(uint32_t, const ev::NvEvoDcbOutput&) override { return nullptr; }
};

// The display's VRAM in host memory: addresses handed out upward from 16 MiB at the requested alignment, each with its own word-aligned
// buffer as the CPU view; failures on demand.
struct Memory final : INvMaxwellDisplayMemory {
  struct Block {
    uint64_t address, bytes;
    std::vector<uint32_t> words;
    bool live;
  };
  Optional<NvMaxwellDisplayObject> allocate(uint64_t bytes, uint64_t align, bool scanout) override {
    asks.push_back(bytes);
    if (allocations_left == 0) return {};
    if (scanout && bytes > largest_scanout) return {};
    if (allocations_left > 0) --allocations_left;
    next = (next + align - 1) & ~(align - 1);
    blocks.push_back(Block{next, bytes, std::vector<uint32_t>(bytes / 4, 0xa5a5a5a5u), true});
    Block& b = blocks.back();
    NvMaxwellDisplayObject o;
    o.vram.valid = true;
    o.vram.address = next;
    o.vram.bytes = bytes;
    o.window = next;
    o.window_bytes = bytes;
    o.view = ByteView(reinterpret_cast<uint8_t*>(b.words.data()), bytes);
    next += bytes;
    ++live;
    if (scanout) ++scanouts;
    return o;
  }
  void release(NvMaxwellDisplayObject& object) override {
    if (!object.valid()) return;
    for (Block& b : blocks) {
      if (b.live && b.address == object.vram.address) {
        b.live = false;
        --live;
      }
    }
    object = NvMaxwellDisplayObject{};
  }
  NvMaxwellStatus flush() override {
    ++flushes;
    flush_writes_at = writes_now ? writes_now() : 0;
    return flush_status;
  }
  std::vector<Block> blocks;   // (reserved below so that views stay put)
  uint64_t next = 16 * kMiB;
  int allocations_left = -1;
  uint64_t largest_scanout = ~uint64_t{0};
  std::vector<uint64_t> asks;
  int live = 0, scanouts = 0;
  uint32_t flushes = 0;
  size_t flush_writes_at = 0;
  NvMaxwellStatus flush_status = S::Ok;
  std::function<size_t()> writes_now;
};

constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u;

uint16_t device_of(uint16_t chipset) {
  switch (chipset) {
    case 0x117: return 0x1381;   // GM107
    case 0x124: return 0x13c2;   // GM204
    default: return 0x1b80;      // GP104
  }
}

struct Rig {
  explicit Rig(uint16_t chipset, bool light = true, nvmtest::DisplayVbiosOptions options = {})
      : evo(*ev::nv_evo_identify_chipset(chipset)), fake(evo), mchip(nvmaxtest::chip(chipset)), vbios(arena) {
    memory.blocks.reserve(64);
    fake.bar.define(0x6013d4).width(1);
    fake.bar.define(0x6013d5).width(1);
    fake.bar.poke(0x612004, 0xfu | 0xfu << 8);   // four heads, four SORs
    fake.bar.poke(0x022448, 4);
    for (uint32_t i = 0; i < 4; ++i) {
      fake.bar.define(0x61c004 + i * 0x800).self_clearing(0x80000000u);   // SOR power apply
      fake.bar.define(0x61a004 + i * 0x800).self_clearing(0x80000000u);   // DAC power apply
    }
    image = nvmtest::display_vbios(device_of(chipset), options);
    NvMaxwellVbiosSources sources;
    sources.platform = ConstByteView(image.data(), image.size());
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = device_of(chipset);
    vbios_ok = vbios.load(fake.bar, mchip, 27000, ids, sources) == S::Ok;
    bios.emplace(mchip, fake.bar, fake.time, vbios);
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
    // 6.3: the push buffer is handed to the engine model when its address is written (at 0x611494 on GP102..GP108, 12), so every PUT
    // after it is decoded.
    push_reg = (evo.gp102_push_registers ? 0x611494u : 0x610494u) + core.ctrl * 0x10;
    fake.bar.define(push_reg).on_write([this](uint64_t v) {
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
  NvMaxwellDisplayConfig config() {
    NvMaxwellDisplayConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.memory = &memory;
    c.bios = &bios.value();
    c.chip = mchip;
    c.vram_bytes = kVram;
    c.name = "NVIDIA test display";
    c.edid = &edid;
    c.links = &links;
    return c;
  }

  ev::NvEvoChip evo;
  FakeNvEvoDisplay fake;
  DmaArena arena;
  NvMaxwellChip mchip;
  Memory memory;
  std::vector<uint8_t> image;
  NvMaxwellVbios vbios;
  Optional<NvMaxwellDisplayBios> bios;
  Edid edid;
  Links links;
  NvMaxwellDisplayEngine* display = nullptr;
  std::map<uint32_t, uint32_t> assembly;
  bool vbios_ok = false, notify = false, answer_caps = true;
  uint32_t offset = 0, caps_requests = 0, updates = 0, user = 0, core_ctrl = 0, push_word = 0, push_reg = 0;
};

constexpr uint32_t kEdges = 1u << nvmtest::kHotplugLineA | 1u << (nvmtest::kHotplugLineA + 16) | 1u << nvmtest::kHotplugLineB |
                            1u << (nvmtest::kHotplugLineB + 16);

void expect_clean(Rig& r, NvMaxwellDisplayEngine& d) {
  CHECK(!d.running() && d.display() == nullptr && d.interrupt_bits() == 0);
  CHECK(r.memory.live == 0);
  CHECK((r.fake.bar.peek(0x610490 + r.core_ctrl * 0x10) & 3u) == 0);
  CHECK(r.fake.bar.peek(0x6100b0) == 0);
  CHECK((r.fake.bar.peek(0x00dc08) & kEdges) == 0);
}

// --- Section 12's table --------------------------------------------------------------------------------------------------------------------

void class_table() {
  struct Row {
    uint16_t chipset;
    uint32_t root, core;
    bool gp102;
  };
  const Row rows[] = {{0x117, 0x9470, 0x947d, false}, {0x120, 0x9570, 0x957d, false}, {0x124, 0x9570, 0x957d, false},
                      {0x126, 0x9570, 0x957d, false}, {0x130, 0x9770, 0x977d, false}, {0x132, 0x9870, 0x987d, true},
                      {0x134, 0x9870, 0x987d, true},  {0x136, 0x9870, 0x987d, true},  {0x137, 0x9870, 0x987d, true},
                      {0x138, 0x9870, 0x987d, true}};
  for (const Row& row : rows) {
    const Optional<NvMaxwellDisplayClasses> c = nvmaxwell_display_classes(nvmaxtest::chip(row.chipset));
    CHECK(c.has_value());
    if (!c.has_value()) continue;
    CHECK(c->root == row.root && c->core == row.core && c->gp102_scheme == row.gp102);
    CHECK(c->base == 0x927c && c->overlay == 0x917e && c->overlay_imm == 0x917b && c->cursor == 0x917a);
    // DisplayEvo agrees (both documents describe the same hardware).
    const Optional<ev::NvEvoChip> e = ev::nv_evo_identify_chipset(row.chipset);
    CHECK(e.has_value() && e->classes.root == row.root && e->classes.core == row.core && e->gp102_push_registers == row.gp102);
  }
  // GM108 has GM107_DISP (1.3's class table; most boards use no output of it); the Tegra parts' display is not this one.
  CHECK(nvmaxwell_display_classes(nvmaxtest::chip(0x118)).has_value() && nvmaxwell_display_classes(nvmaxtest::chip(0x118))->root == 0x9470);
  CHECK(!nvmaxwell_display_classes(nvmaxtest::chip(0x12b)).has_value());
  CHECK(!nvmaxwell_display_classes(nvmaxtest::chip(0x13b)).has_value());
}

// --- Bring-up ------------------------------------------------------------------------------------------------------------------------------

void bring_up_gm107() {
  Rig r(0x117);
  CHECK(r.vbios_ok && r.bios->dcb_output_count() == 2);
  NvMaxwellDisplayEngine d(r.config());
  r.display = &d;
  const S s = d.start();
  if (s != S::Ok) printf("  start: %s at %s (evo %s)\n", nvmaxwell_status_name(s), nvmaxwell_display_step_name(d.step()),
                         ev::nv_evo_status_name(d.evo_status()));
  CHECK(s == S::Ok && d.running() && d.step() == NvMaxwellDisplayStep::None);
  CHECK(d.classes().root == 0x9470 && d.classes().core == 0x947d && !d.classes().gp102_scheme);
  // The objects: one 128 KiB block, 64 KiB aligned; sync and push 4 KiB inside it.
  CHECK(d.objects().vram.bytes == kNvMaxwellDisplayObjectBytes && (d.instance_address() & 0xffff) == 0);
  CHECK(d.sync_address() == d.instance_address() + 0x10000 && d.push_address() == d.instance_address() + 0x11000);
  CHECK(r.memory.live == 2 && r.memory.scanouts == 1);
  // 7.3: the block flushed before INST was written, INST = (block >> 8) | 9.
  CHECK(r.memory.flushes >= 1);
  const auto writes = r.fake.bar.writes();
  size_t inst_at = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == 0x610010 && inst_at == writes.size()) inst_at = i;
  }
  CHECK(inst_at < writes.size() && writes[inst_at].value == ((d.instance_address() >> 8) | 9u));
  CHECK(r.memory.flush_writes_at <= inst_at);
  // 6.3: the core channel on its VRAM push buffer (target 1) through the GF119 register, running; 7.5 steps 4 and 5.
  CHECK(r.push_reg == 0x610494u + r.core_ctrl * 0x10 && r.push_word == (1u | static_cast<uint32_t>(d.push_address() >> 8)));
  CHECK((r.fake.bar.peek(0x610490 + r.core_ctrl * 0x10) & 3u) == 3u);
  bool found = false;
  CHECK(r.fake.method_value(r.user, 0x88, &found) == 0xf0000000u && found);
  CHECK(r.caps_requests == 1 && r.fake.decode_errors.empty());
  CHECK(d.resources().head_mask == 0xf);
  // The takeover: head 0 kept, shown from the 32 MiB scanout area.
  CHECK(d.boot_state().count == 1 && d.boot_state().lit_heads == 1);
  CHECK(d.lit() && d.display() != nullptr);
  if (d.display() != nullptr) {
    ev::NvEvoDisplayDevice& dev = *d.display();
    CHECK(dev.head_connector(0) == 0 && dev.width() == 1920 && dev.height() == 1080 && dev.taken_over());
  }
  CHECK(d.scanout().vram.bytes == 32 * kMiB && (d.scanout().vram.address & (kMiB - 1)) == 0);
  // 12.13.2: connector 0 (hot plug A, line 3) and connector 1 (hot plug B, line 4) watched on both edges.
  CHECK(d.watched_connectors() == 0x3);
  CHECK((r.fake.bar.peek(0x00dc08) & kEdges) == kEdges);
  // 5.1: the display's PMC bits.
  CHECK(d.interrupt_bits() == (0x04000000u | 0x00200000u));
  CHECK(!d.interrupt(0x00000100u) && d.interrupts() == 0);
  // An edge on line 7 does nothing; one on line 3 through the GPIO/I2C bit refreshes the connectors.
  r.fake.bar.define(0x00dc00).write_one_to_clear();
  r.fake.bar.poke(0x00dc00, 1u << 7);
  r.fake.bar.poke(0x00dc08, r.fake.bar.peek(0x00dc08) | 1u << 7);
  (void)d.interrupt(0x00200000u);
  CHECK(d.hotplug_refreshes() == 0);
  const uint32_t reads = r.edid.reads;
  r.fake.bar.poke(0x00dc00, 1u << (nvmtest::kHotplugLineA + 16));
  CHECK(d.interrupt(0x00200000u));
  CHECK(d.hotplug_refreshes() == 1 && r.edid.reads > reads && d.lit());
  CHECK(r.fake.bar.peek(0x00dc00) == 0);

  // stop(): everything undone; and again.
  d.stop();
  expect_clean(r, d);
  CHECK(!d.interrupt(0x04000000u));
  r.fake.restart_at(r.user, 0);
  CHECK(d.start() == S::Ok && d.lit() && r.memory.live == 2);
  d.stop();
  expect_clean(r, d);
}

// GM204 (GM200_DISP) and GP104 (GP102_DISP, the push registers at 0x611494): no head lit, no monitor; running and dark.
void bring_up_dark(uint16_t chipset, uint32_t root, bool gp102) {
  Rig r(chipset, false);
  r.edid.by_dcb.clear();
  NvMaxwellDisplayEngine d(r.config());
  r.display = &d;
  const S s = d.start();
  if (s != S::Ok) printf("  0x%x start: %s at %s (evo %s)\n", chipset, nvmaxwell_status_name(s), nvmaxwell_display_step_name(d.step()),
                         ev::nv_evo_status_name(d.evo_status()));
  CHECK(s == S::Ok && d.running() && !d.lit() && d.display() != nullptr);
  CHECK(d.classes().root == root && d.classes().gp102_scheme == gp102);
  CHECK(r.push_reg == (gp102 ? 0x611494u : 0x610494u) + r.core_ctrl * 0x10);
  CHECK(r.push_word == (1u | static_cast<uint32_t>(d.push_address() >> 8)));
  CHECK(d.boot_state().count == 0);
  // A hot-plug edge makes it try again (still no monitor: still dark, still running).
  r.fake.bar.define(0x00dc00).write_one_to_clear();
  r.fake.bar.poke(0x00dc00, 1u << nvmtest::kHotplugLineB);
  CHECK(d.interrupt(0x00200000u));
  CHECK(d.hotplug_refreshes() == 1 && !d.lit() && d.running());
  // A core channel exception (12: the GP102 error words at 0x6111f0 on GP102..GP108, 0x6101f0 before): PDISP bit 1, channel 0 pending
  // in 0x61009c; acknowledged with RESTART | skip (0x90000000) in the scheme's word, and counted.
  const uint32_t stat = gp102 ? 0x6111f0u : 0x6101f0u;
  r.fake.bar.poke(0x610088, 0x2);
  r.fake.bar.poke(0x61009c, 0x1);
  r.fake.bar.poke(stat, 0x80000000u | 0x0084u);
  r.fake.bar.clear_log();
  CHECK(d.interrupt(0x04000000u));
  CHECK(d.exceptions() == 1 && r.fake.bar.peek(0x61009c) == 0);
  CHECK(!r.fake.bar.writes_to(stat).empty() && r.fake.bar.writes_to(stat).back() == 0x90000000u);
  CHECK(r.fake.bar.writes_to(gp102 ? 0x6101f0u : 0x6111f0u).empty());
  r.fake.bar.poke(0x610088, 0);
  d.stop();
  expect_clean(r, d);
}

void scanout_fallback() {
  Rig r(0x117);
  r.memory.largest_scanout = 8 * kMiB;
  NvMaxwellDisplayEngine d(r.config());
  r.display = &d;
  CHECK(d.start() == S::Ok && d.scanout().vram.bytes == 8 * kMiB);
  CHECK(r.memory.asks.size() == 4 && r.memory.asks[1] == 32 * kMiB && r.memory.asks[2] == 16 * kMiB && r.memory.asks[3] == 8 * kMiB);
  d.stop();
  // Not even 8 MiB: the start fails at the scanout step and gives everything back.
  Rig q(0x117);
  q.memory.largest_scanout = 4 * kMiB;
  NvMaxwellDisplayEngine e(q.config());
  q.display = &e;
  CHECK(e.start() == S::OutOfMemory && e.step() == NvMaxwellDisplayStep::Scanout);
  expect_clean(q, e);
}

// --- Failures ------------------------------------------------------------------------------------------------------------------------------

void failures() {
  {  // no memory for the objects
    Rig r(0x117);
    r.memory.allocations_left = 0;
    NvMaxwellDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::OutOfMemory && d.step() == NvMaxwellDisplayStep::Memory);
    expect_clean(r, d);
  }
  {  // the flush before INST fails
    Rig r(0x117);
    r.memory.flush_status = S::Timeout;
    NvMaxwellDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvMaxwellDisplayStep::Instance);
    expect_clean(r, d);
  }
  {  // the VBIOS never gives the display up
    Rig r(0x117);
    r.fake.set_vbios_owned();
    r.fake.vbios_stuck = true;
    NvMaxwellDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvMaxwellDisplayStep::Engine);
    expect_clean(r, d);
  }
  {  // the core channel never starts
    Rig r(0x117);
    r.fake.stuck_channels.insert(r.core_ctrl);
    NvMaxwellDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvMaxwellDisplayStep::CoreChannel);
    r.fake.stuck_channels.clear();
    r.fake.bar.poke(0x610490 + r.core_ctrl * 0x10, 0);
    CHECK(!d.running() && r.memory.live == 0 && r.fake.bar.peek(0x6100b0) == 0);
  }
  {  // capabilities never come
    Rig r(0x124, false);
    r.answer_caps = false;
    NvMaxwellDisplayEngine d(r.config());
    r.display = &d;
    CHECK(d.start() == S::Timeout && d.step() == NvMaxwellDisplayStep::Capabilities);
    expect_clean(r, d);
  }
  {  // a configuration without its services
    Rig r(0x117);
    NvMaxwellDisplayConfig c = r.config();
    c.memory = nullptr;
    NvMaxwellDisplayEngine d(c);
    CHECK(d.start() == S::BadArgument && r.memory.asks.empty());
    NvMaxwellDisplayConfig v = r.config();
    v.vram_bytes = 0;
    NvMaxwellDisplayEngine e(v);
    CHECK(e.start() == S::BadArgument);
  }
  {  // a chip without this display (GM20B), and a start while running
    Rig r(0x117);
    NvMaxwellDisplayConfig c = r.config();
    c.chip = nvmaxtest::chip(0x12b);
    NvMaxwellDisplayEngine d(c);
    CHECK(d.start() == S::Unsupported && d.step() == NvMaxwellDisplayStep::Identify && r.memory.asks.empty());
    NvMaxwellDisplayEngine e(r.config());
    r.display = &e;
    CHECK(e.start() == S::Ok && e.start() == S::BadArgument && e.running());
  }
}

void status_mapping() {
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::Ok) == S::Ok);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::Timeout) == S::Timeout);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::DeviceLost) == S::DeviceLost);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::NoSpace) == S::OutOfMemory);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::NotFound) == S::NoFirmware);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::GspOwned) == S::Unsupported);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::Truncated) == S::BadArgument);
  CHECK(nvmaxwell_display_status(ev::NvEvoStatus::TrainingFailed) == S::FirmwareError);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(NvMaxwellDisplayStep::Hotplug); ++i) {
    CHECK(nvmaxwell_display_step_name(static_cast<NvMaxwellDisplayStep>(i))[0] != '\0');
  }
}

}  // namespace

int main() {
  class_table();
  bring_up_gm107();
  bring_up_dark(0x124, 0x9570, false);
  bring_up_dark(0x134, 0x9870, true);
  scanout_fallback();
  failures();
  status_mapping();
  return nvmaxtest::report("NvMaxwellDisplayTest");
}
