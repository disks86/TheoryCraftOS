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

// The Kepler video falcons (docs/Hardware/Nvidia/NVE0Kepler.md 8.4, 5.6, 10.3, 13.2, 14.6) against the falcon model of
// tests/FakeNvKeplerFalcon.hpp, the VRAM model and instance memory: the firmware names of 8.1 for each engine and chip, the separate
// code / data path (IMEM tags every 64 words, DMEM zeroed to its end), the self-bootstrapping image copied into VRAM 256-byte aligned
// with the DMA writes of step 4, the start writes of step 6 and the 5.6 init values in order, the boot-ROM wait of a secret falcon,
// a missing, ragged and oversized image, an engine left disabled, the interrupt with its routing and channel, shutdown, and the
// per-channel context mapped non-privileged at 0x270 / 0x250 / 0x260.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideo.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFalcon;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 12 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;

std::vector<uint8_t> image(uint32_t bytes, uint32_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed * 31 + i * 7 + (i >> 8));
  return out;
}
uint32_t word_of(const std::vector<uint8_t>& bytes, uint32_t i) {
  return uint32_t{bytes[4 * i]} | (uint32_t{bytes[4 * i + 1]} << 8) | (uint32_t{bytes[4 * i + 2]} << 16) | (uint32_t{bytes[4 * i + 3]} << 24);
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct Rig {
  explicit Rig(uint16_t chipset = 0x0e4)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, kBar1),
        instmem(arena, chip, bar0, time, vram), vm(arena, instmem, nullptr), fifo(arena, instmem) {
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    vram.bar2_bytes = kHeapBytes;
    NvKeplerInstmemConfig c;
    c.heap_address = kHeap;
    c.heap_bytes = kHeapBytes;
    c.bar1_bytes = kBar1;
    c.bar2_bytes = 16 * kMiB;
    started = instmem.start(c) == NvKeplerStatus::Ok && vm.initialize() == NvKeplerStatus::Ok;
    bar0.poke(0x000200, 0xffffffffu);
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
  NvKeplerVm vm;
  NvKeplerFifoManager fifo;
  bool started = false;
};

void facts() {
  CHECK(nvk_video_facts(NvKeplerVideoEngine::Msvld).base == 0x084000 && nvk_video_facts(NvKeplerVideoEngine::Msvld).object_class == 0x95b1);
  CHECK(nvk_video_facts(NvKeplerVideoEngine::Mspdec).base == 0x085000 && nvk_video_facts(NvKeplerVideoEngine::Mspdec).object_class == 0x95b2);
  CHECK(nvk_video_facts(NvKeplerVideoEngine::Msppp).base == 0x086000 && nvk_video_facts(NvKeplerVideoEngine::Msppp).object_class == 0x90b3);
  CHECK(nvk_video_facts(NvKeplerVideoEngine::Msvld).context_offset == 0x270 && nvk_video_facts(NvKeplerVideoEngine::Mspdec).context_offset == 0x250 &&
        nvk_video_facts(NvKeplerVideoEngine::Msppp).context_offset == 0x260);
}

void separate_images() {
  struct Case {
    uint16_t chipset;
    NvKeplerVideoEngine engine;
    const char* code;
    const char* data;
  };
  const Case cases[] = {
      {0x0e4, NvKeplerVideoEngine::Msvld, "nouveau/nve4_fuc084c", "nouveau/nve4_fuc084d"},
      {0x0f0, NvKeplerVideoEngine::Mspdec, "nouveau/nvf0_fuc085c", "nouveau/nvf0_fuc085d"},
      {0x108, NvKeplerVideoEngine::Msppp, "nouveau/nv108_fuc086c", "nouveau/nv108_fuc086d"},
  };
  for (const Case& k : cases) {
    Rig r(k.chipset);
    CHECK(r.started);
    const uint32_t base = nvk_video_facts(k.engine).base;
    FakeNvKeplerFalcon falcon(r.bar0, base, 0x4000, 0x1000, 4, 0, 0);
    const std::vector<uint8_t> code = image(0x500, 1), data = image(0x100, 2);
    const MemoryFirmwareSource::Image images[] = {{k.code, view(code)}, {k.data, view(data)}};
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 2));
    for (uint32_t& w : falcon.dmem) w = 0xdeadbeef;
    NvKeplerVideo video(r.arena, r.bar0, r.time, r.chip, k.engine);
    r.bar0.clear_log();
    const NvKeplerStatus st = video.start(&source, r.instmem, 0);
    if (st != NvKeplerStatus::Ok) printf("  start: %s (%s)\n", nv_kepler_status_name(st), video.missing());
    CHECK(st == NvKeplerStatus::Ok && video.started() && !video.self_bootstrapped());
    CHECK(std::string(video.missing()).empty());
    // Step 2, IMEM with its tags, DMEM, the rest of DMEM zeroed, steps 6 and 7.
    CHECK(r.bar0.wrote_in_order({{base + 0x014, 0xffffffffu},
                                 {base + 0x180, 0x01000000},
                                 {base + 0x1c0, 0x01000000},
                                 {base + 0x10c, 1},
                                 {base + 0x104, 0},
                                 {base + 0x100, 2},
                                 {base + 0x048, 3},
                                 {base + 0x010, kNvKeplerVideoInitValue},
                                 {base + 0x01c, kNvKeplerVideoInitValue}}));
    bool same = true;
    for (uint32_t i = 0; i < 0x500 / 4; ++i) same &= falcon.imem[i] == word_of(code, i);
    for (uint32_t i = 0; i < 0x100 / 4; ++i) same &= falcon.dmem[i] == word_of(data, i);
    for (uint32_t i = 0x100 / 4; i < falcon.dmem.size(); ++i) same &= falcon.dmem[i] == 0;
    CHECK(same);
    CHECK(falcon.tags == (std::vector<uint32_t>{0, 1, 2, 3, 4}));
    CHECK(falcon.starts == 1 && falcon.violations.empty());
    CHECK(r.bar0.writes_to(base + 0x618).empty());
    // Shutdown.
    r.bar0.clear_log();
    video.stop();
    CHECK(r.bar0.wrote_exactly({{base + 0x048, 0}, {base + 0x014, 0xffffffffu}}) && !video.started());
    video.stop();
    CHECK(r.bar0.writes().size() == 2);
  }
}

void self_bootstrap() {
  Rig r;
  CHECK(r.started);
  FakeNvKeplerFalcon falcon(r.bar0, 0x085000, 0x4000, 0x1000, 4, 0, 0);
  const std::vector<uint8_t> single = image(0x1234, 3), code = image(0x100, 4), data = image(0x100, 5);
  // The single image wins over the pair.
  const MemoryFirmwareSource::Image images[] = {
      {"nouveau/nve4_fuc085", view(single)}, {"nouveau/nve4_fuc085c", view(code)}, {"nouveau/nve4_fuc085d", view(data)}};
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 3));
  NvKeplerVideo video(r.arena, r.bar0, r.time, r.chip, NvKeplerVideoEngine::Mspdec);
  const uint32_t before = r.instmem.allocation_count();
  r.bar0.clear_log();
  CHECK(video.start(&source, r.instmem, 1u << 17) == NvKeplerStatus::Ok && video.self_bootstrapped());
  CHECK(r.instmem.allocation_count() == before + 1);
  // Step 4: 0x618, 0x11c, 0x110 (address >> 8), 0x114, 0x118, then step 6; no PIO upload.
  const std::vector<uint64_t> bases = r.bar0.writes_to(0x085110);
  CHECK(bases.size() == 1);
  const uint64_t address = bases.empty() ? 0 : bases[0] << 8;
  CHECK((address & 0xff) == 0 && address >= kHeap && address < kHeap + kHeapBytes);
  CHECK(r.bar0.wrote_in_order({{0x085618, 0x00000114},
                               {0x08511c, 0},
                               {0x085110, address >> 8},
                               {0x085114, 0},
                               {0x085118, 0x00006610},
                               {0x08510c, 1},
                               {0x085104, 0},
                               {0x085100, 2},
                               {0x085048, 3},
                               {0x085010, 0xfff2},
                               {0x08501c, 0xfff2}}));
  CHECK(r.bar0.writes_to(0x085184).empty() && r.bar0.writes_to(0x0851c4).empty());
  bool same = true;
  for (uint32_t i = 0; i + 4 <= single.size(); i += 4) same &= r.vram.read32(address + i) == word_of(single, i / 4);
  CHECK(same);
  CHECK(r.bar0.writes_to(0x070000).size() >= 1);   // the BAR flush before the falcon reads it
  // stop() gives the copy back.
  video.stop();
  CHECK(r.instmem.allocation_count() == before && !video.self_bootstrapped());
}

void secret_boot_rom() {
  Rig r;
  FakeNvKeplerFalcon falcon(r.bar0, 0x084000, 0x4000, 0x1000, 3, 1, 0);
  // The boot ROM keeps IMEMC bit 31 set for a while.
  uint32_t busy_reads = 5;
  r.bar0.define(0x084180).on_read([&busy_reads](uint64_t v) -> uint64_t {
    if (busy_reads > 0) {
      --busy_reads;
      return v | 0x80000000u;
    }
    return v & 0x7fffffffu;
  });
  const std::vector<uint8_t> code = image(0x100, 1), data = image(0x40, 2);
  const MemoryFirmwareSource::Image images[] = {{"nouveau/nve4_fuc084c", view(code)}, {"nouveau/nve4_fuc084d", view(data)}};
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 2));
  NvKeplerVideo video(r.arena, r.bar0, r.time, r.chip, NvKeplerVideoEngine::Msvld);
  r.bar0.clear_log();
  CHECK(video.start(&source, r.instmem, 0) == NvKeplerStatus::Ok);
  CHECK(busy_reads == 0 && r.bar0.wrote_in_order({{0x084004, 0x10}, {0x084014, 0xffffffffu}, {0x084100, 2}}));
  video.stop();
  // A boot ROM that never halts: Timeout after 2 s, nothing loaded.
  busy_reads = 1u << 30;
  r.bar0.clear_log();
  const uint64_t t0 = r.time.now_us();
  CHECK(video.start(&source, r.instmem, 0) == NvKeplerStatus::Timeout && !video.started());
  CHECK(r.time.now_us() - t0 >= 2'000'000 && r.bar0.writes_to(0x084184).empty() && r.bar0.writes_to(0x084100).empty());
}

void failures() {
  Rig r;
  FakeNvKeplerFalcon falcon(r.bar0, 0x084000, 0x400, 0x100, 4, 0, 0);
  NvKeplerVideo video(r.arena, r.bar0, r.time, r.chip, NvKeplerVideoEngine::Msvld);
  {
    // No firmware at all, and no source: the falcon is not touched.
    r.bar0.clear_log();
    CHECK(video.start(nullptr, r.instmem, 0) == NvKeplerStatus::NoFirmware);
    CHECK(std::string(video.missing()) == "nouveau/nve4_fuc084");
    const std::vector<uint8_t> data = image(0x40, 1);
    const MemoryFirmwareSource::Image images[] = {{"nouveau/nve4_fuc084d", view(data)}};
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 1));
    CHECK(video.start(&source, r.instmem, 0) == NvKeplerStatus::NoFirmware);
    CHECK(std::string(video.missing()) == "nouveau/nve4_fuc084c");
    CHECK(r.bar0.writes().empty() && !video.started());
  }
  {
    // Ragged and oversized images.
    const std::vector<uint8_t> ragged = image(0x41, 1), big = image(0x800, 2), data = image(0x40, 3);
    const MemoryFirmwareSource::Image a[] = {{"nouveau/nve4_fuc084c", view(ragged)}, {"nouveau/nve4_fuc084d", view(data)}};
    MemoryFirmwareSource sa(ArrayView<const MemoryFirmwareSource::Image>(a, 2));
    CHECK(video.start(&sa, r.instmem, 0) == NvKeplerStatus::BadFirmware);
    const MemoryFirmwareSource::Image b[] = {{"nouveau/nve4_fuc084c", view(big)}, {"nouveau/nve4_fuc084d", view(data)}};
    MemoryFirmwareSource sb(ArrayView<const MemoryFirmwareSource::Image>(b, 2));
    r.bar0.clear_log();
    CHECK(video.start(&sb, r.instmem, 0) == NvKeplerStatus::BadFirmware && !video.started());
    CHECK(r.bar0.writes_to(0x084100).empty() && r.bar0.writes_to(0x084014).back() == 0xffffffffu);
  }
  {
    // The engine is not enabled in PMC_ENABLE (PTOP's bit 15 clear).
    const std::vector<uint8_t> code = image(0x40, 1), data = image(0x40, 2);
    const MemoryFirmwareSource::Image images[] = {{"nouveau/nve4_fuc084c", view(code)}, {"nouveau/nve4_fuc084d", view(data)}};
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 2));
    r.bar0.poke(0x000200, 0xffffffffu & ~(1u << 15));
    r.bar0.clear_log();
    CHECK(video.start(&source, r.instmem, 1u << 15) == NvKeplerStatus::BadState && r.bar0.writes().empty());
    r.bar0.poke(0x000200, 0xffffffffu);
    r.bar0.set_dead(true);
    CHECK(video.start(&source, r.instmem, 0) == NvKeplerStatus::DeviceLost);
    r.bar0.set_dead(false);
  }
  {
    // A chip the table does not know.
    NvKeplerChip none;
    NvKeplerVideo bad(r.arena, r.bar0, r.time, none, NvKeplerVideoEngine::Msppp);
    CHECK(bad.start(nullptr, r.instmem, 0) == NvKeplerStatus::UnknownChip);
    NvKeplerVideoIntr intr;
    CHECK(bad.intr(&intr) == NvKeplerStatus::BadState && bad.intr(nullptr) == NvKeplerStatus::BadArgument);
  }
}

void interrupts() {
  Rig r;
  FakeNvKeplerFalcon falcon(r.bar0, 0x086000, 0x4000, 0x1000, 4, 0, 0);
  const std::vector<uint8_t> code = image(0x100, 1), data = image(0x40, 2);
  const MemoryFirmwareSource::Image images[] = {{"nouveau/nve4_fuc086c", view(code)}, {"nouveau/nve4_fuc086d", view(data)}};
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 2));
  NvKeplerVideo video(r.arena, r.bar0, r.time, r.chip, NvKeplerVideoEngine::Msppp);
  CHECK(video.start(&source, r.instmem, 0) == NvKeplerStatus::Ok);
  NvKeplerVideoIntr intr;
  // Routing 0xfff2: bit 0 is not the host's.
  falcon.raise(0x01);
  r.bar0.clear_log();
  CHECK(video.intr(&intr) == NvKeplerStatus::Ok && intr.pending == 0 && r.bar0.writes().empty());
  r.bar0.poke(0x086008, 0);
  // Bits 4 and 6 and an unnamed one, with the channel.
  r.bar0.poke(0x086050, 0xc0012345u);
  falcon.raise(0x10 | 0x40 | 0x100);
  CHECK(video.intr(&intr) == NvKeplerStatus::Ok && intr.pending == 0x150 && intr.halted && intr.engine && intr.other == 0x100);
  CHECK(intr.instance == 0x12345000ull);
  CHECK(r.bar0.writes_to(0x086004).back() == 0x150 && (r.bar0.peek(0x086008) & 0x150) == 0);
  r.bar0.set_dead(true);
  CHECK(video.intr(&intr) == NvKeplerStatus::DeviceLost);
  r.bar0.set_dead(false);
}

void contexts() {
  Rig r(0x0f0);
  CHECK(r.started && r.fifo.start() == NvKeplerStatus::Ok);
  NvKeplerChannel channel(r.fifo, r.vm);
  NvKeplerChannelConfig cc;
  cc.runlist = 0;
  CHECK(channel.create(cc) == NvKeplerStatus::Ok);
  const uint32_t before = r.instmem.allocation_count();
  for (const NvKeplerVideoEngine engine : {NvKeplerVideoEngine::Msvld, NvKeplerVideoEngine::Mspdec, NvKeplerVideoEngine::Msppp}) {
    NvKeplerVideoContext context;
    CHECK(context.bind(engine, r.instmem, r.vm, channel) == NvKeplerStatus::Ok && context.bound());
    const uint32_t at = nvk_video_facts(engine).context_offset;
    const uint64_t va = context.va();
    CHECK(va != 0 && (va & 0xfff) == 0);
    CHECK(r.vram.read32(channel.instance().address + at) == ((static_cast<uint32_t>(va) & 0xfffff000u) | 4));
    CHECK(r.vram.read32(channel.instance().address + at + 4) == static_cast<uint32_t>(va >> 32));
    // Mapped non-privileged in the channel's VM, to the zeroed object.
    const std::optional<nvktest::KeplerPte> pte = r.vram.translate(r.vram.directory_of_block(channel.instance().address), va);
    CHECK(pte.has_value() && !pte->privileged && pte->physical == context.object().address);
    bool zero = true;
    for (uint32_t i = 0; i < kNvKeplerVideoContextBytes; i += 4) zero &= r.vram.read32(context.object().address + i) == 0;
    CHECK(zero);
    NvKeplerVideoContext second;
    CHECK(context.bind(engine, r.instmem, r.vm, channel) == NvKeplerStatus::BadState);
    CHECK(context.unbind() == NvKeplerStatus::Ok && !context.bound());
    CHECK(r.vram.read32(channel.instance().address + at) == 0 && r.vram.read32(channel.instance().address + at + 4) == 0);
    CHECK(context.unbind() == NvKeplerStatus::BadState);
  }
  CHECK(r.instmem.allocation_count() == before);
  {
    // The destructor gives everything back; a channel that is not live is refused.
    NvKeplerVideoContext context;
    CHECK(context.bind(NvKeplerVideoEngine::Msvld, r.instmem, r.vm, channel) == NvKeplerStatus::Ok);
  }
  CHECK(r.instmem.allocation_count() == before);
  CHECK(channel.destroy() == NvKeplerStatus::Ok);
  NvKeplerVideoContext context;
  CHECK(context.bind(NvKeplerVideoEngine::Msvld, r.instmem, r.vm, channel) == NvKeplerStatus::BadState);
}

}  // namespace

int main() {
  facts();
  separate_images();
  self_bootstrap();
  secret_boot_rom();
  failures();
  interrupts();
  contexts();
  return nvktest::report("NvKeplerVideoTest");
}
