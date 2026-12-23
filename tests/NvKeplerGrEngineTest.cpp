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

// The PGRAPH engine above the register bring-up against docs/Hardware/Nvidia/NVE0Kepler.md 7.5 step 24, 8.1, 8.2, 10.3, 11.2, 11.3 and
// 11.5, on the VRAM, PTOP and register models and an independent model of FECS/GPCCS with NVIDIA's firmware (FakeNvKeplerFecs):
//   - the firmware names (prefixed first, then unprefixed), a missing and a malformed image;
//   - the start on GK104, GK110 and GK208: the PIO uploads with MC_UNK260 around them where the chip has it, GPCCS before FECS, the
//     watchdog and the three size queries, the global buffers, and the golden image built on a temporary GR channel (BIND_POINTER with
//     the instance word, the header words, WFI_GOLDEN_SAVE found through the channel's GR pointer and VM, 0x409b00 bit 31 cleared, the
//     image copied out, the channel and its memory given back);
//   - a channel's context: the buffers mapped with the right privilege, the mmio list in the channel's VM with the channel's VAs, the
//     context buffer made from the golden image with the NVIDIA header words, the GR context pointer; destroy only after the channel;
//   - the failure paths: FECS never ready, BIND_POINTER and WFI_GOLDEN_SAVE refused, bad sizes, an image too large for IMEM, a dead
//     device, heap allocation failure at every index and instance memory running out at every point, each leaving nothing behind;
//   - a second start keeping the golden image while contexts live.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;

std::vector<uint8_t> image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 7 + seed);
  return out;
}
std::vector<uint32_t> words_of(const std::vector<uint8_t>& bytes) {
  std::vector<uint32_t> out;
  for (uint64_t i = 0; i + 4 <= bytes.size(); i += 4)
    out.push_back(bytes[i] | (uint32_t{bytes[i + 1]} << 8) | (uint32_t{bytes[i + 2]} << 16) | (uint32_t{bytes[i + 3]} << 24));
  return out;
}

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t heap_bytes = 12 * kMiB)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, kBar1), fecs(bar0, vram, chip.mc_unk260),
        instmem(arena, chip, bar0, time, vram), fifo(arena, instmem), firmware(arena),
        fecs_code(image(0x1100, 1)), fecs_data(image(0x300, 2)), gpccs_code(image(0x900, 3)), gpccs_data(image(0x104, 4)) {
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    // PGRAPH: GK110-like 2 PPCs, else 1; 0x404170's power switch completes at once.
    const bool two = chip.ppc_per_gpc == 2;
    const std::vector<uint32_t> tpcs = two ? std::vector<uint32_t>{3, 3, 2} : std::vector<uint32_t>{2, 2};
    bar0.poke(0x409604, (2u << 16) | static_cast<uint32_t>(tpcs.size()));
    for (uint32_t g = 0; g < tpcs.size(); ++g) {
      bar0.poke(0x500000 + g * 0x8000 + 0x2608, tpcs[g]);
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, two ? 0x3 : (1u << tpcs[g]) - 1);
      if (two) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, (1u << tpcs[g]) - 1 - 0x3);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    bar0.poke(0x17e91c, 0x11112222);
    bar0.poke(0x17e920, 0x33334444);
    CHECK(nvk_gr_topology(bar0, chip, &topology) == NvKeplerStatus::Ok);
    vram.bar2_bytes = heap_bytes;
    NvKeplerInstmemConfig c;
    c.heap_address = kHeap;
    c.heap_bytes = heap_bytes;
    c.bar1_bytes = kBar1;
    c.bar2_bytes = 16 * kMiB;
    CHECK(instmem.start(c) == NvKeplerStatus::Ok);
    CHECK(fifo.start() == NvKeplerStatus::Ok);
    CHECK(firmware.fecs_code.append(ConstByteView(fecs_code.data(), fecs_code.size())));
    CHECK(firmware.fecs_data.append(ConstByteView(fecs_data.data(), fecs_data.size())));
    CHECK(firmware.gpccs_code.append(ConstByteView(gpccs_code.data(), gpccs_code.size())));
    CHECK(firmware.gpccs_data.append(ConstByteView(gpccs_data.data(), gpccs_data.size())));
  }
  ~Rig() {
    fifo.stop();
    instmem.stop();
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  NvKeplerInstmem instmem;
  NvKeplerFifoManager fifo;
  NvKeplerGrTopology topology;
  NvKeplerGrFirmware firmware;
  std::vector<uint8_t> fecs_code, fecs_data, gpccs_code, gpccs_data;

  // Nothing of PGRAPH's left: no channel, the instance heap and the CPU heap as before.
  void nothing_left(uint32_t instmem_before, uint64_t heap_before) {
    CHECK(fifo.channels_in_use() == 0);
    CHECK(instmem.allocation_count() == instmem_before);
    CHECK(arena.live_heap_allocations() == heap_before);
  }
};

uint32_t pte_flags_ok(FakeNvKeplerVram& vram, uint64_t pd, uint64_t va, uint64_t bytes, bool privileged, uint64_t physical) {
  uint32_t bad = 0;
  for (uint64_t off = 0; off < bytes; off += 0x1000) {
    const std::optional<nvktest::KeplerPte> pte = vram.translate(pd, va + off);
    if (!pte || pte->privileged != privileged || pte->aperture != 0 || pte->physical != physical + off) ++bad;
  }
  return bad;
}

void firmware_names() {
  DmaArena arena;
  const NvKeplerChip chip = nvktest::chip(0xf0);
  const std::vector<uint8_t> a = image(0x40, 1), b = image(0x20, 2), c = image(0x80, 3), d = image(0x10, 4), odd = image(0x13, 5);
  {
    // Two prefixed, two unprefixed; the prefixed name wins when both exist.
    const MemoryFirmwareSource::Image images[] = {
        {"nouveau/nvf0_fuc409c", ConstByteView(a.data(), a.size())}, {"nouveau/fuc409c", ConstByteView(d.data(), d.size())},
        {"nouveau/fuc409d", ConstByteView(b.data(), b.size())},      {"nouveau/nvf0_fuc41ac", ConstByteView(c.data(), c.size())},
        {"nouveau/fuc41ad", ConstByteView(d.data(), d.size())},
    };
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 5));
    NvKeplerGrFirmware fw(arena);
    CHECK(nvk_gr_read_firmware(source, chip, &fw) == NvKeplerStatus::Ok);
    CHECK(fw.fecs_code.size() == 0x40 && fw.fecs_code.view()[1] == a[1]);
    CHECK(fw.fecs_data.size() == 0x20 && fw.gpccs_code.size() == 0x80 && fw.gpccs_data.size() == 0x10 && fw.missing[0] == '\0');
  }
  {
    const MemoryFirmwareSource::Image images[] = {
        {"nouveau/fuc409c", ConstByteView(a.data(), a.size())}, {"nouveau/fuc409d", ConstByteView(b.data(), b.size())},
        {"nouveau/fuc41ac", ConstByteView(c.data(), c.size())}};
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 3));
    NvKeplerGrFirmware fw(arena);
    CHECK(nvk_gr_read_firmware(source, chip, &fw) == NvKeplerStatus::NoFirmware);
    CHECK(std::string(fw.missing) == "nouveau/fuc41ad" && fw.gpccs_data.size() == 0);
    CHECK(nvk_gr_read_firmware(source, chip, nullptr) == NvKeplerStatus::BadArgument);
  }
  {
    const MemoryFirmwareSource::Image images[] = {{"nouveau/nvf0_fuc409c", ConstByteView(odd.data(), odd.size())}};
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(images, 1));
    NvKeplerGrFirmware fw(arena);
    CHECK(nvk_gr_read_firmware(source, chip, &fw) == NvKeplerStatus::BadFirmware);
    CHECK(std::string(fw.missing) == "nouveau/fuc409c");
  }
  CHECK(nvk_fecs_instance_word(0x1234000).has_value() && nvk_fecs_instance_word(0x1234000).value() == 0x80001234u);
  CHECK(!nvk_fecs_instance_word(0x1234010).has_value() && !nvk_fecs_instance_word(uint64_t{1} << 40).has_value());
}

// The golden image the model saves, with the header words the driver wrote in step 6.
bool golden_matches(ConstByteView golden, uint32_t size) {
  if (golden.size() != size) return false;
  for (uint32_t i = 0; i < size; i += 4) {
    uint32_t got = golden[i] | (uint32_t{golden[i + 1]} << 8) | (uint32_t{golden[i + 2]} << 16) | (uint32_t{golden[i + 3]} << 24);
    uint32_t want = 0;
    if (i == 0x1c) want = 1;
    else if (i >= 0x20 && i < 0x30) want = 0;
    else if (i == 0xfc) want = 0x600dc0de;
    else for (int k = 0; k < 4; ++k) want |= uint32_t{FakeNvKeplerFecs::pattern(i + k)} << (8 * k);
    if (got != want) return false;
  }
  return true;
}

void start_and_context(uint16_t chipset) {
  Rig rig(chipset);
  const uint32_t instmem_before = rig.instmem.allocation_count();
  const uint64_t heap_before = rig.arena.live_heap_allocations();
  NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
  const uint64_t from = rig.bar0.writes().size();
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok);
  CHECK(gr.ready() && gr.context_bytes() == rig.fecs.context_size && gr.sizes().zcull == 0x400 && gr.sizes().pm == 0x1200);
  // The uploads: the images word for word, IMEM tagged every 256 bytes, MC_UNK260 0 then 1 where the chip has it.
  CHECK(rig.fecs.fecs_code() == words_of(rig.fecs_code) && rig.fecs.fecs_data() == words_of(rig.fecs_data));
  CHECK(rig.fecs.gpccs_code() == words_of(rig.gpccs_code) && rig.fecs.gpccs_data() == words_of(rig.gpccs_data));
  CHECK(rig.fecs.fecs_tags().size() == 0x1100 / 0x100 && rig.fecs.fecs_tags()[3] == 3);
  if (rig.chip.mc_unk260) {
    const std::vector<uint64_t> unk = rig.bar0.writes_to(0x000260);
    CHECK(unk.size() >= 2 && unk[0] == 0 && unk[1] == 1);
  } else {
    CHECK(rig.bar0.writes_to(0x000260).empty());
  }
  // The methods: watchdog, the three sizes, then the golden image's bind and save.
  CHECK(rig.fecs.methods == (std::vector<uint32_t>{0x21, 0x10, 0x16, 0x25, 0x03, 0x09}));
  CHECK(rig.fecs.watchdog == 0x7fffffff && rig.fecs.saves == 1);
  CHECK((rig.fecs.bound & 0xf0000000u) == 0x80000000u && rig.fecs.arguments[5] == rig.fecs.bound);
  CHECK((rig.bar0.peek(0x409b00) & 0x80000000u) == 0 && (rig.bar0.peek(0x409b00) & 0x0fffffff) == (rig.fecs.bound & 0x0fffffff));
  // 11.5 steps 1-4 ran before the bind, step 7 between bind and save (the page pool address register written then).
  CHECK(!rig.bar0.writes_to(0x40802c).empty() && !rig.bar0.writes_to(0x40800c).empty());
  CHECK(golden_matches(gr.golden(), rig.fecs.context_size));
  // The golden channel and its buffer are gone; the three global buffers stay.
  CHECK(rig.fifo.channels_in_use() == 0 && rig.instmem.allocation_count() == instmem_before + 3);
  CHECK(gr.pagepool().bytes == 0x8000 && gr.bundle().bytes == 0x3000);
  CHECK(gr.attrib().bytes == ((0x20ull * (0x324 + 0x7ff) * rig.topology.tpc_total + 0xfff) & ~0xfffull));
  CHECK(rig.fecs.violations.empty());
  for (const std::string& v : rig.fecs.violations) printf("  fecs: %s\n", v.c_str());
  (void)from;

  // A channel's context.
  NvKeplerVm vm(rig.arena, rig.instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerChannel ch(rig.fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = rig.fifo.engine_runlist(NvKeplerEngineKind::Gr).value();
  CHECK(ch.create(cc) == NvKeplerStatus::Ok);
  NvKeplerGrContext ctx(gr, ch, vm);
  CHECK(ctx.create() == NvKeplerStatus::Ok && ctx.live() && gr.contexts() == 1);
  CHECK(ctx.create() == NvKeplerStatus::BadState);
  const uint64_t pd = rig.vram.directory_of_block(ch.instance().address);
  const NvKeplerGrMappings& m = ctx.buffers();
  CHECK(pte_flags_ok(rig.vram, pd, m.pagepool.va, 0x8000, true, gr.pagepool().address) == 0);
  CHECK(pte_flags_ok(rig.vram, pd, m.bundle.va, 0x3000, true, gr.bundle().address) == 0);
  CHECK(pte_flags_ok(rig.vram, pd, m.attrib.va, gr.attrib().bytes, false, gr.attrib().address) == 0);
  CHECK(pte_flags_ok(rig.vram, pd, ctx.mmio_va(), 0x1000, true, ctx.mmio().address) == 0);
  CHECK(pte_flags_ok(rig.vram, pd, ctx.context_va(), gr.context_bytes(), true, ctx.context().address) == 0);
  // 10.3: the GR pointer = VA | 4 and the high bits.
  CHECK(rig.vram.read32(ch.instance().address + 0x210) == (static_cast<uint32_t>(ctx.context_va()) | 4));
  CHECK(rig.vram.read32(ch.instance().address + 0x214) == static_cast<uint32_t>(ctx.context_va() >> 32));
  // The mmio list, read through the channel's VM as FECS would: the channel's VAs in the 11.2 registers, the LTC values of 11.3.
  const uint64_t list = rig.vram.translate(pd, ctx.mmio_va())->physical;
  auto value_of = [&](uint32_t reg) {
    for (uint32_t i = 0; i < ctx.mmio_pairs(); ++i)
      if (rig.vram.read32(list + i * 8) == reg) return rig.vram.read32(list + i * 8 + 4);
    return 0xdeadbeefu;
  };
  CHECK(ctx.mmio_pairs() > 10 && ctx.mmio_pairs() <= 512);
  CHECK(value_of(0x40800c) == static_cast<uint32_t>(m.pagepool.va >> 8) && value_of(0x408010) == 0x80000000u);
  CHECK(value_of(0x408004) == static_cast<uint32_t>(m.bundle.va >> 8) && value_of(0x408008) == (0x80000000u | 0x30));
  CHECK(value_of(0x418810) == (0x80000000u | static_cast<uint32_t>(m.attrib.va >> 12)));
  CHECK(value_of(0x419848) == (0x10000000u | static_cast<uint32_t>(m.attrib.va >> 12)));
  CHECK(value_of(0x405830) == ((0x218u << 16) | 0x648u) && value_of(0x17e91c) == 0x11112222u && value_of(0x17e920) == 0x33334444u);
  // The context image: the golden image with the NVIDIA header words of 11.5.
  const uint64_t image0 = rig.vram.translate(pd, ctx.context_va())->physical;
  CHECK(rig.vram.read32(image0 + 0x10) == ctx.mmio_pairs());
  CHECK(rig.vram.read32(image0 + 0x14) == static_cast<uint32_t>(ctx.mmio_va()) && rig.vram.read32(image0 + 0x18) == static_cast<uint32_t>(ctx.mmio_va() >> 32));
  CHECK(rig.vram.read32(image0 + 0x1c) == 1 && rig.vram.read32(image0 + 0x20) == 0 && rig.vram.read32(image0 + 0x28) == 0 && rig.vram.read32(image0 + 0x2c) == 0);
  CHECK(rig.vram.read32(image0 + 0xf4) == 0 && rig.vram.read32(image0 + 0xf8) == 0 && rig.vram.read32(image0 + 0xfc) == 0x600dc0de);
  uint32_t differ = 0;
  for (uint32_t i = 0x100; i < gr.context_bytes(); ++i) {
    const uint64_t va = ctx.context_va() + i;
    const uint64_t phys = rig.vram.translate(pd, va & ~0xfffull)->physical + (va & 0xfff);
    differ += rig.vram.data()[phys] != FakeNvKeplerFecs::pattern(i);
  }
  CHECK(differ == 0);

  // Destroy only after the channel; PGRAPH stops only after every context.
  CHECK(gr.stop() == NvKeplerStatus::BadState);
  CHECK(ctx.destroy() == NvKeplerStatus::BadState && ctx.live());
  CHECK(ch.destroy() == NvKeplerStatus::Ok);
  CHECK(ctx.destroy() == NvKeplerStatus::Ok && !ctx.live() && gr.contexts() == 0);
  CHECK(ctx.destroy() == NvKeplerStatus::Ok);
  vm.shutdown();
  CHECK(gr.stop() == NvKeplerStatus::Ok && !gr.ready());
  rig.nothing_left(instmem_before, heap_before);
}

void context_refusals() {
  Rig rig(0xe4);
  NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
  NvKeplerVm vm(rig.arena, rig.instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerChannel ce(rig.fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = rig.fifo.engine_runlist(NvKeplerEngineKind::Ce0).value();
  CHECK(ce.create(cc) == NvKeplerStatus::Ok);
  NvKeplerGrContext early(gr, ce, vm);
  CHECK(early.create() == NvKeplerStatus::BadState);   // PGRAPH not started
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok);
  const uint32_t before = rig.instmem.allocation_count();
  NvKeplerGrContext wrong(gr, ce, vm);
  CHECK(wrong.create() == NvKeplerStatus::BadState);   // a copy-engine channel
  NvKeplerChannel dead(rig.fifo, vm);
  NvKeplerGrContext none(gr, dead, vm);
  CHECK(none.create() == NvKeplerStatus::BadState);    // a channel that was never created
  CHECK(rig.instmem.allocation_count() == before);
  CHECK(ce.destroy() == NvKeplerStatus::Ok);
  // Instance memory running out at every point of a context's creation: nothing stays.
  NvKeplerChannel ch(rig.fifo, vm);
  cc.runlist = rig.fifo.engine_runlist(NvKeplerEngineKind::Gr).value();
  CHECK(ch.create(cc) == NvKeplerStatus::Ok);
  std::vector<NvKeplerObject> filler;
  while (true) {
    const Optional<NvKeplerObject> o = rig.instmem.allocate(0x1000, 0x1000);
    if (!o.has_value()) break;
    filler.push_back(o.value());
  }
  bool made = false;
  for (uint32_t freed = 0; !made && !filler.empty(); ++freed) {
    const uint32_t count = rig.instmem.allocation_count();
    NvKeplerGrContext c(gr, ch, vm);
    const NvKeplerStatus s = c.create();
    if (s == NvKeplerStatus::Ok) {
      made = true;
      CHECK(ch.destroy() == NvKeplerStatus::Ok && c.destroy() == NvKeplerStatus::Ok);
      break;
    }
    CHECK(s == NvKeplerStatus::OutOfMemory && rig.instmem.allocation_count() == count && gr.contexts() == 0);
    CHECK(rig.instmem.release(filler.back()));
    filler.pop_back();
  }
  CHECK(made);
  for (const NvKeplerObject& o : filler) CHECK(rig.instmem.release(o));
  vm.shutdown();
  CHECK(gr.stop() == NvKeplerStatus::Ok);
}

void start_failures() {
  {
    // FECS never reports ready: Timeout after 2 s, nothing allocated.
    Rig rig(0xe4);
    rig.fecs.never_starts = true;
    const uint32_t before = rig.instmem.allocation_count();
    const uint64_t heap = rig.arena.live_heap_allocations();
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    CHECK(gr.start(rig.firmware) == NvKeplerStatus::Timeout && !gr.ready());
    CHECK(rig.time.total_delay_us() >= 2'000'000);
    rig.nothing_left(before, heap);
  }
  for (int which = 0; which < 2; ++which) {
    // BIND_POINTER or WFI_GOLDEN_SAVE refused: BadFirmware, the golden channel and every buffer given back.
    Rig rig(0xf0);
    (which == 0 ? rig.fecs.refuse_bind : rig.fecs.refuse_save) = true;
    const uint32_t before = rig.instmem.allocation_count();
    const uint64_t heap = rig.arena.live_heap_allocations();
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    CHECK(gr.start(rig.firmware) == NvKeplerStatus::BadFirmware && !gr.ready() && gr.golden().size() == 0);
    rig.nothing_left(before, heap);
    // A later start that succeeds.
    (which == 0 ? rig.fecs.refuse_bind : rig.fecs.refuse_save) = false;
    CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok);
    CHECK(gr.stop() == NvKeplerStatus::Ok);
    rig.nothing_left(before, heap);
  }
  for (uint32_t size : {0u, 0x400004u, 0x2c002u}) {
    // A size of 0 is no answer at all (the query waits for a non-zero 0x409800); the others are refused.
    Rig rig(0x108);
    rig.fecs.context_size = size;
    const uint32_t before = rig.instmem.allocation_count();
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    CHECK(gr.start(rig.firmware) == (size == 0 ? NvKeplerStatus::Timeout : NvKeplerStatus::BadFirmware));
    CHECK(rig.instmem.allocation_count() == before && rig.fecs.saves == 0);
  }
  {
    // An image larger than FECS's IMEM: refused before anything starts.
    Rig rig(0xe4);
    rig.fecs.imem_blocks = 0x10;
    rig.bar0.poke(0x409108, 0x10 | (0x40 << 9));
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    const NvKeplerStatus big = gr.start(rig.firmware);
    if (big != NvKeplerStatus::BadFirmware) printf("  big image: %s\n", nv_kepler_status_name(big));
    CHECK(big == NvKeplerStatus::BadFirmware && !rig.fecs.fecs_started);
    // Missing images.
    NvKeplerGrFirmware empty(rig.arena);
    CHECK(gr.start(empty) == NvKeplerStatus::NoFirmware);
  }
  {
    // A device that has fallen off the bus.
    Rig rig(0xe4);
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    const uint32_t before = rig.instmem.allocation_count();
    rig.bar0.set_dead(true);
    CHECK(gr.start(rig.firmware) == NvKeplerStatus::DeviceLost);
    rig.bar0.set_dead(false);
    CHECK(rig.instmem.allocation_count() == before);
  }
  {
    // Not ready to start: FIFO stopped, no TPC.
    Rig rig(0xe4);
    NvKeplerGrTopology none;
    NvKeplerGrEngine empty(rig.arena, rig.fifo, none);
    CHECK(empty.start(rig.firmware) == NvKeplerStatus::BadState);
    rig.fifo.stop();
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    CHECK(gr.start(rig.firmware) == NvKeplerStatus::BadState && rig.fecs.methods.empty());
  }
}

void heap_failures() {
  // The CPU heap failing at every allocation of start(): nothing stays, until the start succeeds.
  bool done = false;
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    Rig rig(0xe4);
    const uint32_t before = rig.instmem.allocation_count();
    const uint64_t heap = rig.arena.live_heap_allocations();
    NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
    rig.arena.fail_after(n);
    const NvKeplerStatus s = gr.start(rig.firmware);
    rig.arena.clear_failures();
    if (s == NvKeplerStatus::Ok) {
      done = true;
      CHECK(gr.stop() == NvKeplerStatus::Ok);
    } else {
      CHECK(s == NvKeplerStatus::OutOfMemory);
    }
    rig.nothing_left(before, heap);
  }
  CHECK(done);
}

void instmem_failures() {
  // Instance memory running out at every point of start(): a small heap filled with 64 KiB objects, given back one at a time.
  Rig rig(0xe4);
  NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
  std::vector<NvKeplerObject> filler;
  while (true) {
    const Optional<NvKeplerObject> o = rig.instmem.allocate(0x10000, 0x10000);
    if (!o.has_value()) break;
    filler.push_back(o.value());
  }
  bool done = false;
  uint32_t failures = 0;
  while (!done && !filler.empty()) {
    const uint32_t count = rig.instmem.allocation_count();
    const NvKeplerStatus s = gr.start(rig.firmware);
    if (s == NvKeplerStatus::Ok) {
      done = true;
      break;
    }
    ++failures;
    if (s != NvKeplerStatus::OutOfMemory) printf("  instmem: %s after %u\n", nv_kepler_status_name(s), failures);
    CHECK(s == NvKeplerStatus::OutOfMemory && rig.instmem.allocation_count() == count && rig.fifo.channels_in_use() == 0);
    CHECK(rig.instmem.release(filler.back()));
    filler.pop_back();
  }
  if (!done || failures <= 2) printf("  instmem: done %d failures %u filler %zu\n", done, failures, filler.size());
  CHECK(done && failures > 2);
  CHECK(gr.stop() == NvKeplerStatus::Ok);
  for (const NvKeplerObject& o : filler) CHECK(rig.instmem.release(o));
}

void restart() {
  // A second start (after resume): the falcons are loaded and started again; the golden image is kept, so a live context stays valid.
  Rig rig(0xf0);
  NvKeplerGrEngine gr(rig.arena, rig.fifo, rig.topology);
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok);
  NvKeplerVm vm(rig.arena, rig.instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerChannel ch(rig.fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = rig.fifo.engine_runlist(NvKeplerEngineKind::Gr).value();
  CHECK(ch.create(cc) == NvKeplerStatus::Ok);
  NvKeplerGrContext ctx(gr, ch, vm);
  CHECK(ctx.create() == NvKeplerStatus::Ok);
  const uint32_t count = rig.instmem.allocation_count();
  rig.fecs.methods.clear();
  rig.fecs.forget_uploads();
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok);
  CHECK(rig.fecs.methods == (std::vector<uint32_t>{0x21, 0x10, 0x16, 0x25}) && rig.fecs.saves == 1);
  CHECK(rig.fecs.fecs_code() == words_of(rig.fecs_code) && rig.instmem.allocation_count() == count);
  // A firmware whose image changed size cannot carry the live context over.
  rig.fecs.context_size = 0x30000;
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::BadFirmware && !gr.ready());
  CHECK(ch.destroy() == NvKeplerStatus::Ok && ctx.destroy() == NvKeplerStatus::Ok);
  CHECK(gr.start(rig.firmware) == NvKeplerStatus::Ok && rig.fecs.saves == 2 && gr.golden().size() == 0x30000);
  vm.shutdown();
  CHECK(gr.stop() == NvKeplerStatus::Ok);
}

}  // namespace

int main() {
  firmware_names();
  start_and_context(0xe4);
  start_and_context(0xf0);
  start_and_context(0x108);
  context_refusals();
  start_failures();
  heap_failures();
  instmem_failures();
  restart();
  return nvktest::report("NvKeplerGrEngineTest");
}
