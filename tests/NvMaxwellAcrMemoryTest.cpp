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

// NvMaxwellAcrMemory against docs/Hardware/Nvidia/MaxwellPascal.md 8.5 and 8.6 step 2, over a running memory stage on the BAR0 model of
// NvMaxwellMemoryTest: the WPR area in VRAM with the 0x40000 alignment of 8.5 (once; system memory refused), the image written through
// the PRAMIN window (read back from the write log, 0x001700 = base >> 16 of the 1 MiB window at 0x700000) with unaligned head and tail bytes
// merged into the words around them, the ACR address space (the chip's format and big page size), the HS copies in coherent system memory
// mapped at 4 KiB pages from 1 MiB with a guard page after each and a TLB invalidate (0x100cbc) per map, the instance block in VRAM with the
// root words of 9.1 and nothing else, release() giving every block and table back; and the failure paths: no memory stage, bad arguments,
// the VA running out, a dead window, and memory running out at every allocation.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAcrMemory.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using A = hardware::nv_memfifo::NvMemFifoAperture;
using hardware::nv_falcon::NvFalconInstanceTarget;
using nvmaxtest::chip;

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB, GiB = 1024 * MiB;
constexpr uint64_t kBar1 = 256 * MiB, kBar2 = 32 * MiB;

// VRAM as the CPU wrote it through the PRAMIN window (bits 23:0 of 0x001700: base >> 16; bits 25:24: target, 0 = VRAM).
std::map<uint64_t, uint32_t> vram_from_log(const drivertest::RegisterModel& bar0) {
  std::map<uint64_t, uint32_t> vram;
  uint64_t window = 0;
  uint32_t target = 0;
  for (const drivertest::RegisterModel::Write& w : bar0.writes()) {
    if (w.offset == 0x001700) {
      window = (w.value & 0xffffff) << 16;
      target = (w.value >> 24) & 3;
    } else if (w.offset >= 0x700000 && w.offset < 0x800000 && target == 0) {
      vram[window + (w.offset - 0x700000)] = static_cast<uint32_t>(w.value);
    }
  }
  return vram;
}

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t vram_bytes = 4 * GiB) : c(chip(chipset)), memory(arena, bar0, time), acr(arena, memory, bar0, time) {
    fb.has_vram = true;
    fb.vram.size = vram_bytes;
    fb.vram.lower = vram_bytes;
    fb.vram.heap_count = 1;
    fb.vram.heaps[0].start = 256 * KiB;
    fb.vram.heaps[0].bytes = vram_bytes - 256 * KiB;
    ltc.ltc_count = 4;
    ltc.slices_per_ltc = 2;
    ltc.comptags_per_line = 0x20;
    ltc.cache_line_bytes = 512;
    if (c.is_pascal()) ltc.gobs_per_line_per_slice = 0x10;
    bar0.poke(0x100c80, 0x00ff8000);   // MMU_CTRL of an idle MMU: invalidate slots free (5.5)
  }
  bool start() { return memory.start(c, fb, ltc, kBar1, kBar2) == NvMaxwellStatus::Ok; }
  bool nothing_left() const {
    const bool ok = arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0;
    if (!ok) printf("  left: %llu device, %llu heap\n", (unsigned long long)arena.live_device_allocations(), (unsigned long long)arena.live_heap_allocations());
    return ok;
  }

  NvMaxwellChip c;
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  drivertest::DmaArena arena{96 * MiB};
  NvMaxwellFbInfo fb;
  NvMaxwellLtcInfo ltc;
  NvMaxwellMemory memory;
  NvMaxwellAcrMemory acr;
};

void check_instance(const std::map<uint64_t, uint32_t>& vram, const NvMaxwellChip& c, uint64_t block, const NvMaxwellAddressSpace& space) {
  hardware::nv_memfifo::NvMemFifoPdb root;
  CHECK(space.root(false, &root) == NvMaxwellStatus::Ok);
  uint32_t word = 0;
  CHECK(nvmaxwell_pdb_word(c, root, false, &word) == NvMaxwellStatus::Ok);
  auto at = [&](uint64_t offset) -> uint32_t {
    const auto it = vram.find(block + offset);
    return it == vram.end() ? 0xdeadbeefu : it->second;
  };
  CHECK_EQ(at(0x200), word);
  CHECK_EQ(at(0x204), static_cast<uint32_t>(root.address >> 32));
  // 9.1: the limit words give the space's last byte (1 GiB - 1).
  CHECK_EQ(at(0x208), static_cast<uint32_t>(kNvMaxwellAcrSpaceBytes - 1));
  CHECK_EQ(at(0x20c), 0u);
  CHECK((word & 3) == 2 && (word & 4) != 0);                    // coherent system-memory tables, volatile
  CHECK(((word >> 10) & 1) == (c.is_pascal() ? 1u : 0u));       // Pascal: VER2
  uint32_t written = 0, nonzero = 0;
  for (uint64_t o = 0; o < 0x1000; o += 4) {
    const auto it = vram.find(block + o);
    if (it == vram.end()) continue;
    ++written;
    if (o < 0x200 || o >= 0x210) nonzero += it->second != 0;
  }
  CHECK(written == 0x400 && nonzero == 0);
}

void flow(uint16_t chipset) {
  Rig r(chipset, chipset >= 0x130 ? 8 * GiB : 4 * GiB);
  CHECK(r.start());
  const uint32_t blocks_before = r.memory.vram_allocations();
  const uint64_t tables_before = r.memory.system_tables().count();

  // 8.5: the WPR area, 0x40000 aligned, in VRAM; a second one is refused, and so is a system-memory WPR (Tegra).
  uint64_t wpr = 0;
  CHECK(r.acr.allocate_wpr(0x80000, 0x40000, true, &wpr) == NvMaxwellStatus::Ok);
  CHECK(wpr != 0 && (wpr & 0x3ffff) == 0 && r.acr.report().wpr.valid && r.acr.report().wpr.bytes >= 0x80000);
  uint64_t other = 0;
  CHECK(r.acr.allocate_wpr(0x40000, 0x40000, true, &other) == NvMaxwellStatus::InUse);
  CHECK(r.acr.allocate_wpr(0x40000, 0x40000, false, &other) == NvMaxwellStatus::Unsupported);

  // The image at offset 0: 1001 bytes (the last word partial), then a single byte inside the first word.
  std::vector<uint8_t> image(1001);
  for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 7 + 3);
  r.bar0.clear_log();
  CHECK(r.acr.write_wpr(0, ConstByteView(image.data(), image.size())) == NvMaxwellStatus::Ok);
  CHECK(!r.bar0.writes_to(0x070000).empty());   // flushed
  std::map<uint64_t, uint32_t> vram = vram_from_log(r.bar0);
  bool same = true;
  for (size_t i = 0; i + 4 <= 1000; i += 4) {
    const uint32_t want = uint32_t{image[i]} | uint32_t{image[i + 1]} << 8 | uint32_t{image[i + 2]} << 16 | uint32_t{image[i + 3]} << 24;
    same &= vram.count(wpr + i) == 1 && vram[wpr + i] == want;
  }
  CHECK(same);
  // The tail word 1000: byte 1000 merged into what the word held (the model holds 0 there), bytes 1001..1003 kept.
  CHECK(vram.count(wpr + 1000) == 1 && vram[wpr + 1000] == image[1000]);
  r.bar0.clear_log();
  const uint8_t one[1] = {0xaa};
  CHECK(r.acr.write_wpr(1, ConstByteView(one, 1)) == NvMaxwellStatus::Ok);
  vram = vram_from_log(r.bar0);
  const uint32_t first = uint32_t{image[0]} | 0xaa00u | uint32_t{image[2]} << 16 | uint32_t{image[3]} << 24;
  CHECK(vram.count(wpr) == 1 && vram[wpr] == first);
  // A write across three words starting unaligned: head (3 bytes), one word, tail (2 bytes).
  r.bar0.clear_log();
  const uint8_t span[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  CHECK(r.acr.write_wpr(0x101, ConstByteView(span, sizeof(span))) == NvMaxwellStatus::Ok);
  vram = vram_from_log(r.bar0);
  const uint32_t old100 = uint32_t{image[0x100]};
  CHECK(vram[wpr + 0x100] == (old100 | 0x01u << 8 | 0x02u << 16 | 0x03u << 24));
  CHECK(vram[wpr + 0x104] == 0x07060504u);
  CHECK((vram[wpr + 0x108] & 0xffffu) == 0x0908u);
  // Writes outside the area: refused, nothing written.
  r.bar0.clear_log();
  const uint64_t size = r.acr.report().wpr.bytes;
  CHECK(r.acr.write_wpr(size, ConstByteView(one, 1)) == NvMaxwellStatus::BadArgument);
  CHECK(r.acr.write_wpr(size + 4, ConstByteView()) == NvMaxwellStatus::BadArgument);
  CHECK(r.acr.write_wpr(UINT64_MAX, ConstByteView(one, 1)) == NvMaxwellStatus::BadArgument);
  CHECK(r.acr.write_wpr(size, ConstByteView()) == NvMaxwellStatus::Ok);
  CHECK(r.bar0.writes().empty());

  // 8.6 step 2: two HS copies, mapped from 1 MiB with a guard page each, invalidated after each map.
  r.bar0.clear_log();
  ByteView cpu1, cpu2;
  uint64_t va1 = 0, va2 = 0;
  CHECK(r.acr.allocate_hs(0x5432, &cpu1, &va1) == NvMaxwellStatus::Ok);
  CHECK(r.acr.allocate_hs(0x1000, &cpu2, &va2) == NvMaxwellStatus::Ok);
  CHECK_EQ(va1, kNvMaxwellAcrFirstVa);
  CHECK_EQ(va2, kNvMaxwellAcrFirstVa + 0x6000 + 0x1000);
  CHECK(cpu1.size() == 0x5432 && cpu2.size() == 0x1000 && cpu1.data() != cpu2.data());
  CHECK(r.bar0.writes_to(0x100cbc).size() == 2);
  CHECK(r.acr.report().hs_images == 2 && r.acr.space().ready());
  const auto t1 = r.acr.space().translate(va1 + 0x5000);
  CHECK(t1.has_value() && t1.value().pte.aperture == A::SystemCoherent);
  CHECK(!r.acr.space().translate(va1 + 0x6000).has_value());   // the guard page
  CHECK(!r.acr.space().translate(0).has_value());              // VA 0 stays unmapped
  const auto t2 = r.acr.space().translate(va2);
  CHECK(t2.has_value() && t2.value().physical != t1.value().physical);
  // The copies are the host's to write (the Falcon unit patches them before the run).
  cpu1.fill(0x5a);
  CHECK(cpu1[0x5431] == 0x5a);

  // The instance block: VRAM, 4 KiB aligned, the space's root and nothing else; asked again, the same block without writes.
  r.bar0.clear_log();
  NvFalconInstanceTarget target = NvFalconInstanceTarget::CoherentSystem;
  uint64_t instance = 0;
  CHECK(r.acr.acr_instance(&target, &instance) == NvMaxwellStatus::Ok);
  CHECK(target == NvFalconInstanceTarget::Vram && instance != 0 && (instance & 0xfff) == 0);
  check_instance(vram_from_log(r.bar0), r.c, instance, r.acr.space());
  CHECK(!r.bar0.writes_to(0x070000).empty());
  r.bar0.clear_log();
  uint64_t again = 0;
  CHECK(r.acr.acr_instance(&target, &again) == NvMaxwellStatus::Ok && again == instance && r.bar0.writes().empty());
  CHECK(r.memory.vram_allocations() == blocks_before + 2);

  // release(): unmapped, one invalidate, every block and table back; twice is harmless; the provider can be used again.
  r.bar0.clear_log();
  r.acr.release();
  CHECK(r.bar0.writes_to(0x100cbc).size() == 1);
  CHECK(r.memory.vram_allocations() == blocks_before && r.memory.system_tables().count() == tables_before);
  CHECK(!r.acr.report().wpr.valid && !r.acr.report().instance.valid && !r.acr.space().ready());
  r.acr.release();
  CHECK(r.acr.allocate_wpr(0x40000, 0x40000, true, &wpr) == NvMaxwellStatus::Ok);
  CHECK(r.acr.allocate_hs(0x100, &cpu1, &va1) == NvMaxwellStatus::Ok && va1 == kNvMaxwellAcrFirstVa);
  r.acr.release();
  r.memory.stop();
  CHECK(r.nothing_left());
}

void failures() {
  {
    // No memory stage: nothing can be had.
    Rig r(0x124);
    uint64_t a = 0;
    ByteView cpu;
    NvFalconInstanceTarget t;
    CHECK(r.acr.allocate_wpr(0x40000, 0x40000, true, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_hs(0x1000, &cpu, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.acr_instance(&t, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.write_wpr(0, ConstByteView()) == NvMaxwellStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
    r.acr.release();
    CHECK(r.nothing_left());
  }
  {
    // Bad arguments and the VA running out.
    Rig r(0x124);
    CHECK(r.start());
    uint64_t a = 0;
    ByteView cpu;
    CHECK(r.acr.allocate_wpr(0, 0x40000, true, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_wpr(0x40000, 0x30000, true, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_wpr(0x40000, 0x40000, true, nullptr) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_hs(0, &cpu, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_hs(0x1000, nullptr, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.acr_instance(nullptr, &a) == NvMaxwellStatus::BadArgument);
    CHECK(r.acr.allocate_hs(kNvMaxwellAcrSpaceBytes, &cpu, &a) == NvMaxwellStatus::OutOfMemory);
    CHECK(r.acr.allocate_hs(kNvMaxwellAcrSpaceBytes - kNvMaxwellAcrFirstVa, &cpu, &a) == NvMaxwellStatus::OutOfMemory);   // no room for the guard
    // More VRAM than there is.
    CHECK(r.acr.allocate_wpr(64 * GiB, 0x40000, true, &a) == NvMaxwellStatus::OutOfMemory && !r.acr.report().wpr.valid);
    r.acr.release();
    r.memory.stop();
    CHECK(r.nothing_left());
  }
  {
    // The window register reads as a PRI error, then the GPU is gone: the write and the instance fail; release() writes nothing.
    Rig r(0x124);
    CHECK(r.start());
    uint64_t wpr = 0, a = 0;
    ByteView cpu;
    CHECK(r.acr.allocate_wpr(0x40000, 0x40000, true, &wpr) == NvMaxwellStatus::Ok);
    CHECK(r.acr.allocate_hs(0x1000, &cpu, &a) == NvMaxwellStatus::Ok);
    r.bar0.poke(0x001700, 0xbadf1100);
    const uint8_t bytes[8] = {};
    CHECK(r.acr.write_wpr(0, ConstByteView(bytes, 8)) == NvMaxwellStatus::PrivError);
    CHECK(r.acr.write_wpr(1, ConstByteView(bytes, 1)) == NvMaxwellStatus::PrivError);
    NvFalconInstanceTarget t;
    const uint32_t blocks = r.memory.vram_allocations();
    CHECK(r.acr.acr_instance(&t, &a) == NvMaxwellStatus::PrivError && r.memory.vram_allocations() == blocks && !r.acr.report().instance.valid);
    r.bar0.poke(0x001700, 0);
    r.bar0.set_dead(true);
    r.bar0.clear_log();
    r.acr.release();
    CHECK(r.bar0.writes().empty());
    r.memory.stop();
    CHECK(r.nothing_left());
  }
  {
    // A TLB invalidate that never ends (0x100c80 shows no free slot): the copy is not kept.
    Rig r(0x124);
    CHECK(r.start());
    r.bar0.define(0x100c80).read_only().reset_value(0x00000000);
    uint64_t a = 0;
    ByteView cpu;
    CHECK(r.acr.allocate_hs(0x1000, &cpu, &a) == NvMaxwellStatus::Timeout);
    CHECK(r.acr.report().hs_images == 0 && r.acr.report().next_va == kNvMaxwellAcrFirstVa);
    CHECK(!r.acr.space().translate(kNvMaxwellAcrFirstVa).has_value());
    r.acr.release();
    r.memory.stop();
    CHECK(r.nothing_left());
  }
}

void allocation_failures(uint16_t chipset) {
  bool done = false;
  uint32_t failed = 0;
  for (uint32_t n = 0; !done && n < 400; ++n) {
    Rig r(chipset, chipset >= 0x130 ? 8 * GiB : 4 * GiB);
    CHECK(r.start());
    const uint32_t blocks = r.memory.vram_allocations();
    r.arena.fail_after(n);
    uint64_t wpr = 0, va = 0, instance = 0;
    ByteView cpu;
    NvFalconInstanceTarget t;
    NvMaxwellStatus s = r.acr.allocate_wpr(0x40000, 0x40000, true, &wpr);
    if (s == NvMaxwellStatus::Ok) s = r.acr.allocate_hs(0x3000, &cpu, &va);
    if (s == NvMaxwellStatus::Ok) s = r.acr.allocate_hs(0x2000, &cpu, &va);
    if (s == NvMaxwellStatus::Ok) s = r.acr.acr_instance(&t, &instance);
    r.arena.clear_failures();
    if (s == NvMaxwellStatus::Ok) {
      done = true;
    } else {
      ++failed;
      CHECK(s == NvMaxwellStatus::OutOfMemory);
      if (s != NvMaxwellStatus::OutOfMemory) printf("  %03x allocation %u: %s\n", chipset, n, nvmaxwell_status_name(s));
    }
    r.acr.release();
    CHECK(r.memory.vram_allocations() == blocks);
    r.memory.stop();
    CHECK(r.nothing_left());
  }
  CHECK(done && failed >= 3);
}

}  // namespace

int main() {
  flow(0x124);   // GM204: v1 tables, 128 KiB big pages
  flow(0x117);   // GM107: global big page mode
  flow(0x130);   // GP100
  flow(0x134);   // GP104 (SEC2 RTOS chips: twice the WPR, same provider)
  failures();
  allocation_failures(0x124);
  allocation_failures(0x134);
  return nvmaxtest::report("NvMaxwellAcrMemoryTest");
}
