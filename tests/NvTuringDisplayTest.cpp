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

// NvTuringDisplay, the host-driven NVDisplay of TU104 (0x164) and GA104 (0x174), against DisplayEvo's register model
// (tests/FakeNvEvoDisplay.hpp, read only: ownership, channel control, PUT/GET with the methods decoded from the push buffers, the BAR1
// flush) used as BAR0, the board VBIOS of tests/FakeNvTuringDisplayVbios.hpp, and a VRAM model with a CPU view: identification against
// section 12, the one VRAM block (instance block, sync buffer, push buffers) and the RAMHT / ctxdmas written into it and flushed before
// INST, the engine bring-up, the core init methods, window 2h of each head, the interrupt routines on the PMC tree (Turing: bits 26 and
// 21) or the vector tree (GA10x: 154 and 149) and a walk reaching them, the scanout area (32 MiB, down to 8 MiB), the takeover of a head
// the VBIOS lit, hot-plug watches from the connector table, and every failure step with everything undone. Then NvTuringHostDisplayMemory
// over a running non-GSP host (tests/FakeNvTuringHost.hpp): VRAM-only blocks whose BAR1 pages walk back to them, and a display start that
// fails on a host without a display model, undone with the host's user slot given back.
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringDisplayVbios.hpp"
#include "FakeNvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplay.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using ES = ev::NvEvoStatus;
using Step = NvTuringDisplayStep;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

// VRAM with a CPU view: a bump allocator over one word-aligned buffer starting at VRAM address kBase.
class FakeMemory final : public INvTuringDisplayMemory {
 public:
  static constexpr uint64_t kBase = 0x1000000;
  explicit FakeMemory(uint64_t bytes) : words_(bytes / 4, 0xdeadbeef) {}
  Optional<NvTuringDisplayObject> allocate(uint64_t bytes, uint64_t align) override {
    ++allocations;
    if (fail_at != 0 && allocations == fail_at) return {};
    const uint64_t at = (next_ + align - 1) & ~(align - 1);
    if (at + bytes > words_.size() * 4) return {};
    next_ = at + bytes;
    NvTuringDisplayObject o;
    o.vram = kBase + at;
    o.bytes = bytes;
    o.bar1 = at;
    o.view = ByteView(reinterpret_cast<uint8_t*>(words_.data()) + at, bytes);
    o.handle = ++handles_;
    live_[o.handle] = bytes;
    return o;
  }
  void release(NvTuringDisplayObject& object) override {
    if (object.valid()) live_.erase(object.handle);
    object = NvTuringDisplayObject{};
    if (live_.empty()) next_ = 0;
  }
  bool flush() override {
    ++flushes;
    return !flush_fails;
  }
  uint32_t word(uint64_t vram) const { return words_[(vram - kBase) / 4]; }
  void set_word(uint64_t vram, uint32_t v) { words_[(vram - kBase) / 4] = v; }
  ArrayView<const uint32_t> ring(uint64_t vram) const { return ArrayView<const uint32_t>(words_.data() + (vram - kBase) / 4, 1024); }
  uint32_t live() const { return static_cast<uint32_t>(live_.size()); }

  uint32_t allocations = 0, fail_at = 0, flushes = 0;
  bool flush_fails = false;

 private:
  std::vector<uint32_t> words_;
  uint64_t next_ = 0, handles_ = 0;
  std::map<uint64_t, uint64_t> live_;
};

// No monitor answers.
struct NoEdid final : ev::INvEvoEdidSource {
  uint32_t read_edid(uint32_t, const ev::NvEvoDcbOutput&, ByteView) override { return 0; }
};

constexpr uint32_t kCoreUser = 0x680000;
constexpr uint64_t kVram = 256ull << 20;

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t memory_bytes = 48ull << 20)
      : tu(chip(chipset)), evo(*ev::nv_evo_identify_chipset(chipset)), fake(evo), memory(memory_bytes), irq(fake.bar),
        bios(arena, tu, fake.bar, fake.time) {
    // The engine's resources (DisplayEvo.md 7.4): heads 0-3 and SORs 0-1, windows 0-7.
    fake.bar.poke(0x610060, 0x0000030fu);
    fake.bar.poke(0x610064, 0x000000ffu);
    fake.bar.poke(0x610074, (4u << 20) | (2u << 8) | 2u);
    fake.set_vbios_owned();
    VbiosOptions opt;
    opt.ga10x_script0 = chipset >= 0x170;
    image = turing_vbios(opt);
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x1e84;
    CHECK(bios.load(ConstByteView(image.data(), image.size()), ids) == NvTuringVbiosStatus::Ok);
    (void)irq.start(nullptr, nullptr, "nv-turing-display-test");
    // The core and window push buffers sit at fixed offsets of the first block (VRAM kBase).
    fake.attach_ring(kCoreUser, memory.ring(FakeMemory::kBase + kNvTuringDisplayCorePushOffset));
    for (uint32_t w = 0; w < kNvTuringDisplayWindows; ++w) {
      ev::NvEvoChannelId id;
      if (ev::nv_evo_channel(evo, ev::NvEvoChannelKind::Window, w, id) != ES::Ok) continue;
      window_user[w] = ev::nv_evo_user_area(evo, id).offset;
      fake.attach_ring(window_user[w], memory.ring(FakeMemory::kBase + kNvTuringDisplayWindowPushOffset + w * 0x1000));
    }
    // A core UPDATE with NOTIFY on marks the core notifier (sync buffer word 0) done 300 us later.
    fake.on_method = [this](uint32_t user, uint32_t method, uint32_t data) {
      if (user != kCoreUser) return;
      if (method == 0x20c) notify = (data >> 12 & 1u) != 0;
      if (method == 0x200) {
        ++updates;
        if (notify) fake.time.at(300, [this] { memory.set_word(FakeMemory::kBase + kNvTuringDisplaySyncOffset, 2u << 30); });
      }
    };
  }
  NvTuringDisplayConfig config() {
    NvTuringDisplayConfig c;
    c.allocator = &arena;
    c.bar0 = &fake.bar;
    c.time = &fake.time;
    c.memory = &memory;
    c.irq = &irq;
    c.bios = &bios;
    c.chip = &tu;
    c.vram_bytes = kVram;
    c.edid = &edid;
    return c;
  }
  // VBIOS lit head `head` on SOR 0 TMDS A at 1920x1080 (the armed state DisplayEvo.md 7.5 step 7 reads).
  void light(uint32_t head) {
    fake.bar.poke(0x680300 + 0x8000, (1u << head) | 0x0100u);
    const uint32_t b = 0x682000 + head * 0x400 + 0x8000;
    fake.bar.poke(b + 0x004, 4u << 4);
    fake.bar.poke(b + 0x00c, 148500000);
    fake.bar.poke(b + 0x064, 1125u << 16 | 2200u);
    fake.bar.poke(b + 0x068, 4u << 16 | 43u);
    fake.bar.poke(b + 0x06c, 40u << 16 | 191u);
    fake.bar.poke(b + 0x070, 1120u << 16 | 2111u);
    fake.bar.poke(0x612308, 0x1);
  }
  bool routines(bool want) const {
    if (tu.turing()) return irq.pmc_registered(kNvTuringPmcDisplayBit) == want && irq.pmc_registered(kNvTuringPmcGpioBit) == want;
    return irq.registered(kNvTuringDisplayVector) == want && irq.registered(kNvTuringGpioVector) == want;
  }

  NvTuringChip tu;
  ev::NvEvoChip evo;
  drivertest::DmaArena arena{4ull << 20};
  drivertest::FakeNvEvoDisplay fake;
  FakeMemory memory;
  NvTuringIrq irq;
  NvTuringDisplayBios bios;
  NoEdid edid;
  std::vector<uint8_t> image;
  uint32_t window_user[kNvTuringDisplayWindows] = {};
  bool notify = false;
  uint32_t updates = 0;
};

void classes() {
  CHECK(nv_turing_host_display_classes(chip(0x164)).has_value() && nv_turing_host_display_classes(chip(0x164)).value().core == 0xc57d);
  CHECK(nv_turing_host_display_classes(chip(0x168)).has_value() && nv_turing_host_display_classes(chip(0x168)).value().window == 0xc57e);
  CHECK(nv_turing_host_display_classes(chip(0x174)).has_value() && nv_turing_host_display_classes(chip(0x174)).value().display == 0xc670);
  CHECK(nv_turing_host_display_classes(chip(0x174)).value().caps == 0xc373);
  CHECK(!nv_turing_host_display_classes(chip(0x170)).has_value());   // GA100: no display
  CHECK(!nv_turing_host_display_classes(chip(0x192)).has_value());   // AD102: GSP-RM only
  for (uint32_t s = 0; s <= static_cast<uint32_t>(Step::Hotplug); ++s) {
    CHECK(strcmp(nv_turing_display_step_name(static_cast<Step>(s)), "?") != 0);
  }
}

void bring_up(uint16_t chipset) {
  Rig r(chipset);
  NvTuringDisplay d(r.config());
  const ES s = d.start();
  CHECK(s == ES::Ok);
  if (s != ES::Ok) {
    printf("  %s: %s\n", nv_turing_display_step_name(d.step()), ev::nv_evo_status_name(s));
    return;
  }
  CHECK(d.running() && d.display() != nullptr && !d.lit() && d.step() == Step::None);
  CHECK(d.classes().core == (r.tu.turing() ? 0xc57d : 0xc67d) && d.evo_chip().family == ev::NvEvoFamily::NvDisplay);
  // Memory: the block at VRAM kBase (64 KiB aligned), the scanout area 32 MiB, 1 MiB aligned.
  CHECK(d.instance_address() == FakeMemory::kBase && d.objects().bytes == kNvTuringDisplayObjectBytes);
  CHECK(d.scanout().bytes == kNvTuringScanoutBytes && (d.scanout().vram & (kNvTuringScanoutAlign - 1)) == 0 && r.memory.live() == 2);
  // The ctxdmas exist and the block was flushed before INST (7.4: INST = the block's address >> 16).
  CHECK(d.sync_ctxdma() != 0 && d.vram_ctxdma() != 0 && d.framebuffer_ctxdma() != 0 && r.memory.flushes >= 1);
  CHECK(r.fake.bar.peek(0x610014) == (FakeMemory::kBase >> 16));
  // The sync buffer ctxdma covers the sync buffer, the VRAM one all of VRAM (an RAMHT lookup of each handle for the core finds them).
  ev::NvEvoChannelId core;
  CHECK(ev::nv_evo_channel(r.evo, ev::NvEvoChannelKind::Core, 0, core) == ES::Ok && d.core_channel().user == core.user);
  // The engine took the display from the VBIOS.
  CHECK((r.fake.bar.peek(0x6254e8) & 3) == 0);
  // Core init methods went to the core (7.5 step 4) and the windows of the four heads run: 0, 2, 4, 6.
  CHECK(!r.fake.methods(kCoreUser).empty() && r.fake.decode_errors.empty());
  CHECK(d.window_channels() == 0x55);
  CHECK(d.resources().head_mask == 0xf && (d.resources().window_mask & 0x55) == 0x55);
  // The interrupt routines.
  CHECK(r.routines(true) && d.uses_pmc() == r.tu.turing());
  if (r.tu.turing()) {
    CHECK(r.irq.pmc_used());
    r.fake.bar.poke(0x000100, 1u << kNvTuringPmcDisplayBit);
    r.irq.poll();
    r.fake.bar.poke(0x000100, 0);
  } else {
    r.fake.bar.define(0xb81010).write_one_to_clear();
    r.fake.bar.poke(0xb81010, 1u << (kNvTuringDisplayVector % 32));
    r.fake.bar.poke(0xb81600, 1u << 2);
    r.irq.poll();
    r.fake.bar.poke(0xb81600, 0);
  }
  CHECK(d.interrupts() >= 1 && r.routines(true));   // our source: never disabled
  // Hot plug: connectors 0 and 1 have pins (A, B); connector 2 has none.
  CHECK(d.watched_connectors() == 0x3);
  // A second start while running is refused.
  CHECK(d.start() == ES::BadArgument && d.running());
  d.stop();
  CHECK(!d.running() && d.display() == nullptr && r.memory.live() == 0 && r.routines(false) && d.window_channels() == 0);
  CHECK(r.fake.bar.peek(0x6104e0) == 0 || (r.fake.bar.peek(0x6104e0) & 0x3) != 0x3);   // core channel released
  // Restart after a stop.
  CHECK(d.start() == ES::Ok && d.running() && r.memory.live() == 2 && r.routines(true));
  d.stop();
  CHECK(r.memory.live() == 0 && r.routines(false));
}

void takeover(uint16_t chipset) {
  Rig r(chipset);
  r.light(1);
  NvTuringDisplay d(r.config());
  CHECK(d.start() == ES::Ok);
  CHECK(d.boot_state().count == 1 && d.boot_state().lit_heads == 2);
  CHECK(d.lit() && r.updates >= 1);
  // The commit went to the core, the picture to window 2 (head 1's).
  CHECK(!r.fake.methods(r.window_user[2]).empty());
  d.stop();
  CHECK(r.memory.live() == 0);
}

void scanout_sizes() {
  // 16 MiB + the block: the scanout area falls back to 16 MiB.
  Rig r(0x164, (16ull << 20) + (2ull << 20));
  NvTuringDisplay d(r.config());
  CHECK(d.start() == ES::Ok && d.scanout().bytes == (16ull << 20));
  d.stop();
  // Less than 8 MiB left: Scanout fails, everything undone.
  Rig small(0x174, (6ull << 20));
  NvTuringDisplay e(small.config());
  CHECK(e.start() == ES::NoSpace && e.step() == Step::Scanout && !e.running() && small.memory.live() == 0 && small.routines(false));
}

void failures() {
  // Every step that can fail, with everything undone.
  {
    Rig r(0x164);
    r.memory.fail_at = 1;
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::NoSpace && d.step() == Step::Memory && r.memory.live() == 0);
  }
  {
    Rig r(0x164);
    r.memory.flush_fails = true;
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::Timeout && d.step() == Step::Instance && r.memory.live() == 0);
  }
  {
    Rig r(0x174);
    r.fake.vbios_stuck = true;
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::Timeout && d.step() == Step::Engine && r.memory.live() == 0 && r.routines(false));
  }
  {
    Rig r(0x164);
    r.fake.stick_channel(0);
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::Timeout && d.step() == Step::CoreChannel && r.memory.live() == 0);
  }
  {
    // Window 2's channel never becomes ready: the core is stopped again too.
    Rig r(0x174);
    ev::NvEvoChannelId id;
    CHECK(ev::nv_evo_channel(r.evo, ev::NvEvoChannelKind::Window, 2, id) == ES::Ok);
    r.fake.stick_channel(id.ctrl);
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::Timeout && d.step() == Step::Windows && r.memory.live() == 0 && r.routines(false));
  }
  {
    // The interrupt path has the routine's slot taken by someone else.
    Rig r(0x174);
    auto fast = [](void*, uint32_t) { return true; };
    CHECK(r.irq.add(kNvTuringGpioVector, fast, nullptr, &r));
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::BadArgument && d.step() == Step::Interrupt && r.memory.live() == 0);
    CHECK(!r.irq.registered(kNvTuringDisplayVector) && r.irq.registered(kNvTuringGpioVector));
    r.irq.remove(kNvTuringGpioVector);
  }
  {
    // A lost GPU, chips this display does not drive, a configuration without its parts, an unloaded BIOS.
    Rig r(0x164);
    r.fake.bar.set_dead(true);
    NvTuringDisplay d(r.config());
    CHECK(d.start() == ES::DeviceLost && d.step() == Step::Identify);
    r.fake.bar.set_dead(false);
    NvTuringDisplayConfig c = r.config();
    c.memory = nullptr;
    NvTuringDisplay e(c);
    CHECK(e.start() == ES::BadArgument);
    c = r.config();
    const NvTuringChip ga100 = chip(0x170);
    c.chip = &ga100;
    NvTuringDisplay f(c);
    CHECK(f.start() == ES::Unsupported && f.step() == Step::Identify && r.memory.allocations == 0);
    c = r.config();
    const NvTuringChip ad102 = chip(0x192);
    c.chip = &ad102;
    NvTuringDisplay g(c);
    CHECK(g.start() == ES::Unsupported);
    r.bios.clear();
    NvTuringDisplay h(r.config());
    CHECK(h.start() == ES::BadArgument && r.memory.allocations == 0);
  }
}

// ---- On the host ----

struct FakeAperture final : INvTuringAperture {
  ByteView map(uint64_t offset, uint64_t bytes) override {
    if (refuse) return {};
    std::vector<uint32_t>& v = pages[offset];
    v.assign(bytes / 4, 0);
    return ByteView(reinterpret_cast<uint8_t*>(v.data()), bytes);
  }
  bool refuse = false;
  std::map<uint64_t, std::vector<uint32_t>> pages;
};

struct HostBoard {
  explicit HostBoard(uint16_t chipset) : gpu(chipset), irq(gpu.bar0), tu(chip(chipset)) {
    CHECK(nv_turing_read_engines(tu, gpu.bar0, &engines) == NvTuringBringUpStatus::Ok);
    (void)irq.start(nullptr, nullptr, "nv-turing-test");
  }
  NvTuringHostSetup setup() {
    NvTuringHostSetup s;
    s.chip = &tu;
    s.bar0 = &gpu.bar0;
    s.bar2 = &gpu.bar2;
    s.bar1_bytes = FakeNvTuringHost::kBar1Bytes;
    s.bar2_bytes = FakeNvTuringHost::kBar2Bytes;
    s.time = &gpu.time;
    s.allocator = &gpu.arena;
    s.irq = &irq;
    s.engines = &engines;
    return s;
  }
  FakeNvTuringHost gpu;
  NvTuringIrq irq;
  const NvTuringChip& tu;
  NvTuringEngines engines;
};

void host_memory(uint16_t chipset) {
  HostBoard b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  FakeAperture aperture;
  NvTuringHostDisplayMemory memory(host, aperture);
  Optional<NvTuringDisplayObject> o = memory.allocate(kNvTuringDisplayObjectBytes, kNvTuringDisplayObjectAlign);
  CHECK(o.has_value() && memory.live() == 1);
  if (!o.has_value()) return;
  NvTuringDisplayObject block = o.value();
  CHECK((block.vram & (kNvTuringDisplayObjectAlign - 1)) == 0 && block.bytes == kNvTuringDisplayObjectBytes && block.view.size() == block.bytes);
  // Each BAR1 page walks back to the block (BAR1's page directory is in its instance block at +0x200).
  const uint32_t lo = b.gpu.vram32(host.bar1_block() + 0x200), hi = b.gpu.vram32(host.bar1_block() + 0x204);
  for (uint64_t page = 0; page < block.bytes; page += 0x1000) {
    FakeNvTuringHost::Physical p;
    CHECK(b.gpu.translate(lo, hi, block.bar1 + page, &p) && !p.system && p.address == block.vram + page);
  }
  // The BAR1 flush.
  CHECK(memory.flush());
  // Refusals: a size or alignment that is not a page multiple / power of two, an aperture that cannot be mapped (undone).
  CHECK(!memory.allocate(0x800, 0x1000).has_value() && !memory.allocate(0x1000, 0x1800).has_value() && !memory.allocate(0, 0x1000).has_value());
  aperture.refuse = true;
  CHECK(!memory.allocate(0x1000, 0x1000).has_value() && memory.live() == 1);
  aperture.refuse = false;
  // Four slots.
  Optional<NvTuringDisplayObject> more[3];
  for (Optional<NvTuringDisplayObject>& m : more) {
    m = memory.allocate(0x1000, 0x1000);
    CHECK(m.has_value());
  }
  CHECK(memory.live() == 4 && !memory.allocate(0x1000, 0x1000).has_value());
  memory.release(block);
  CHECK(!block.valid() && memory.live() == 3);
  FakeNvTuringHost::Physical p;
  CHECK(!b.gpu.translate(lo, hi, o.value().bar1, &p));   // unmapped
  memory.release_all();
  CHECK(memory.live() == 0);
  host.stop();
}

void host_display_fails(uint16_t chipset) {
  // The host has no display model: the engine never gives up VBIOS ownership or reads its resources. The start is undone, the user slot
  // and the memory given back.
  HostBoard b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  FakeAperture aperture;
  NvTuringHostDisplay display(host, aperture);
  NvTuringDisplayBios bios(b.gpu.arena, b.tu, b.gpu.bar0, b.gpu.time);
  const std::vector<uint8_t> image = turing_vbios();
  vb::NvVbiosPciIds ids;
  ids.vendor = 0x10de;
  CHECK(bios.load(ConstByteView(image.data(), image.size()), ids) == NvTuringVbiosStatus::Ok);
  NvTuringDisplayConfig c;
  c.allocator = &b.gpu.arena;
  c.bar0 = &b.gpu.bar0;
  c.time = &b.gpu.time;
  c.irq = &b.irq;
  c.bios = &bios;
  c.chip = &b.tu;
  c.vram_bytes = host.vram().size;
  NoEdid edid;
  c.edid = &edid;
  const ES s = display.start(c);
  CHECK(s != ES::Ok && !display.running() && display.step() != Step::None && display.memory().live() == 0);
  CHECK(!b.irq.registered(kNvTuringDisplayVector) && !b.irq.pmc_registered(kNvTuringPmcDisplayBit));
  // A stopped host: refused.
  host.stop();
  CHECK(display.start(c) == ES::BadArgument && display.step() == Step::Memory);
}

}  // namespace

int main() {
  classes();
  bring_up(0x164);
  bring_up(0x174);
  takeover(0x164);
  takeover(0x174);
  scanout_sizes();
  failures();
  host_memory(0x164);
  host_memory(0x174);
  host_display_fails(0x164);
  host_display_fails(0x174);
  return nvturingtest::report("NvTuringDisplayTest");
}
