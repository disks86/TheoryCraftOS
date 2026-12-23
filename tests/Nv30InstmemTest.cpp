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

// Instance memory, RAMHT, objects and the GART of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 6 and 9) against the VRAM model
// of FakeNv30Vram.hpp: the reversal units, the zeroed fixed structures, the heap regions, PRAMIN / aperture / PEEPHOLE paths, the RAMHT
// context words of both families and their write order, the DMA and graphics object words, and the three GART tables with their flushes.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kVram = 128ull << 20;

struct Board {
  explicit Board(uint8_t chipset, uint64_t vram = kVram) : chip(nv30test::chip(chipset)), vram_model(vram, chip.ramin_reversal_unit) {
    bar0.hook = &vram_model;
  }
  Nv30Chip chip;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram_model;
  drivertest::FakeDriverTime time;
};

void reversal() {
  // Section 6: vram - ((a / u) + 1) * u + a % u.
  CHECK(nv30_instance_vram_address(kVram, 64, 0).value() == kVram - 64);
  CHECK(nv30_instance_vram_address(kVram, 64, 4).value() == kVram - 64 + 4);
  CHECK(nv30_instance_vram_address(kVram, 64, 64).value() == kVram - 128);
  CHECK(nv30_instance_vram_address(kVram, 16, 0x24).value() == kVram - 48 + 4);
  CHECK(nv30_instance_vram_address(kVram, 512 * 1024, 0x80004).value() == kVram - 1024 * 1024 + 4);
  CHECK(!nv30_instance_vram_address(64, 64, 64).has_value());     // past the start of VRAM
  CHECK(!nv30_instance_vram_address(kVram, 48, 0).has_value());   // not a power of two
}

void rankine_layout() {
  drivertest::DmaArena arena;
  Board b(0x34);
  b.vram_model.set_instance(0x10000, 0xdeadbeef);   // RAMHT left dirty by the BIOS
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  CHECK(instmem.bytes() == 0x80000);
  CHECK(instmem.shadow_bytes() == 0x80000);
  CHECK(instmem.layout().ramht_offset == 0x10000 && instmem.layout().ramht_bytes == 0x8000);
  CHECK(instmem.layout().ramfc_offset == 0x18000 && instmem.layout().ramro_offset == 0x18800);
  CHECK(instmem.layout().objects_offset == 0x18a00);
  // Step 9: RAMHT, RAMFC and RAMRO zeroed through PRAMIN, and read back.
  CHECK(b.vram_model.instance(0x10000) == 0);
  CHECK(b.vram_model.pramin_writes_to(0x10000).size() == 1);
  CHECK(b.vram_model.pramin_writes_to(0x187fc).size() == 1);
  CHECK(b.vram_model.pramin_writes_to(0x189fc).size() == 1);
  // NV34's reversal unit is 16 bytes: instance 0x10 lies 32 bytes below the end of VRAM.
  CHECK(instmem.vram_address(0x10).value() == kVram - 32);
  // One heap on Rankine; the Contexts region uses it too.
  const Optional<uint32_t> a = instmem.allocate(Nv30InstRegion::Objects, 20, 16);
  const Optional<uint32_t> c = instmem.allocate(Nv30InstRegion::Contexts, 0x46dc, 16);
  CHECK(a.has_value() && a.value() == 0x18a00);
  CHECK(c.has_value() && c.value() == 0x18a20);
  CHECK(!instmem.curie_gart_block().has_value());
  CHECK(!instmem.allocate(Nv30InstRegion::Objects, 0x80000, 16).has_value());   // full: an ordinary outcome
  CHECK(!instmem.allocate(Nv30InstRegion::Objects, 16, 8).has_value());          // alignment below 16
  CHECK(instmem.release(a.value()) && instmem.release(c.value()));
  CHECK(!instmem.release(a.value()));
  // Commit and refresh through the shadow.
  ByteView view = instmem.shadow(0x20000, 8);
  CHECK(view.size() == 8);
  view[0] = 0x11;
  view[4] = 0x22;
  CHECK(instmem.commit(0x20000, 8));
  CHECK(b.vram_model.instance(0x20000) == 0x11 && b.vram_model.instance(0x20004) == 0x22);
  b.vram_model.set_instance(0x20004, 0x33);
  CHECK(instmem.refresh(0x20004, 4));
  CHECK(view[4] == 0x33);
  CHECK(instmem.shadow(0x7fffc, 8).empty());
  CHECK(!instmem.commit(0x20002, 4));
  CHECK(!instmem.write32(0x80000, 1));
  CHECK(instmem.fill(0x20000, 0x100, 0x5a5a5a5a));
  CHECK(b.vram_model.instance(0x200fc) == 0x5a5a5a5a);
}

void curie_regions() {
  drivertest::DmaArena arena;
  Board b(0x43);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  config.pbus_units = 0x0700;   // three vertex units
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  CHECK(instmem.bytes() == nv30_instance_bytes(b.chip, 0x0700));
  CHECK(instmem.shadow_bytes() == 0x100000);
  CHECK(instmem.layout().ramfc_offset == 0x20000 && instmem.layout().ramro_offset == 0x18000);
  CHECK(instmem.curie_gart_block().value() == 0x80000);
  const Optional<uint32_t> object = instmem.allocate(Nv30InstRegion::Objects, 16, 16);
  CHECK(object.value() == 0x40000);
  const Optional<uint32_t> context = instmem.allocate(Nv30InstRegion::Contexts, 0x106a8, 16);
  CHECK(context.value() == 0x100000);
  // Above the window without an aperture: PEEPHOLE at the reversed VRAM address (512 KiB units on Curie).
  b.vram_model.clear_log();
  CHECK(instmem.write32(0x100004, 0xcafe0001));
  CHECK(b.vram_model.vram(kVram - 3 * 512 * 1024 + 4) == 0xcafe0001);
  CHECK(b.vram_model.count('e', true) == 1 && b.vram_model.count('p', true) == 0);
  uint32_t value = 0;
  CHECK(instmem.read32(0x100004, &value) && value == 0xcafe0001);
  // The object heap ends at 0x80000: objects never leave the shadowed window.
  CHECK(!instmem.allocate(Nv30InstRegion::Objects, 0x40000, 16).has_value());
}

void curie_aperture() {
  drivertest::DmaArena arena;
  Board b(0x47);
  nv30test::Nv30VramModel::Aperture aperture(b.vram_model, 16ull << 20);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  config.pbus_units = 0xff00;
  config.aperture = &aperture;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  b.vram_model.clear_log();
  const uint32_t words[3] = {1, 2, 3};
  CHECK(instmem.write_words(0x100000, ArrayView<const uint32_t>(words)));
  CHECK(b.vram_model.count('a', true) == 3 && b.vram_model.count('e', true) == 0);
  CHECK(b.vram_model.instance(0x100008) == 3);
  // An aperture shorter than the area is refused.
  nv30test::Nv30VramModel::Aperture small(b.vram_model, 1 << 20);
  config.aperture = &small;
  Nv30Instmem other(arena);
  CHECK(other.initialize(b.chip, b.bar0, config) == Nv30Status::BadArgument);
}

void initialize_failures() {
  drivertest::DmaArena arena;
  Board b(0x30);
  Nv30InstmemConfig config;
  config.vram_bytes = 256 * 1024;   // smaller than the 512 KiB area
  Nv30Instmem instmem(arena);
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::BadArgument);
  CHECK(!instmem.ready());
  config.vram_bytes = kVram;
  const uint64_t heap = arena.live_heap_allocations();
  arena.fail_after(0);
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::OutOfMemory);
  arena.clear_failures();
  CHECK(arena.live_heap_allocations() == heap);
  CHECK(!instmem.ready());
  CHECK(!instmem.allocate(Nv30InstRegion::Objects, 16, 16).has_value());
  CHECK(instmem.shadow(0, 4).empty());
  Nv30Chip unknown{};
  CHECK(instmem.initialize(unknown, b.bar0, config) == Nv30Status::Unsupported);
}

void ramht_rankine() {
  drivertest::DmaArena arena;
  Board b(0x35);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  Nv30Objects objects;
  CHECK(objects.initialize(b.chip, instmem) == Nv30Status::Ok);
  // Section 9: 0x03000000 | (bits - 9) << 16 | RAMHT >> 8 with 4096 entries at 0x10000.
  CHECK(objects.ramht_config().value() == 0x03030100u);
  const Optional<uint32_t> object = objects.create_graphics(0x0497, false);
  CHECK(object.has_value());
  b.vram_model.clear_log();
  CHECK(objects.bind(3, 0xbeef0201, Nv30Engine::Graphics, object) == mf::NvMemFifoRamhtStatus::Ok);
  const uint32_t slot = objects.ramht().hash(3, 0xbeef0201);
  const uint32_t at = 0x10000 + slot * 8;
  // Rankine context word: valid | channel << 24 | engine << 16 | instance >> 4.
  CHECK(b.vram_model.instance(at) == 0xbeef0201);
  CHECK(b.vram_model.instance(at + 4) == (0x80000000u | (3u << 24) | (1u << 16) | (object.value() >> 4)));
  // The context word reaches the hardware before the handle.
  CHECK(b.vram_model.last_write_index(at + 4) < b.vram_model.last_write_index(at));
  CHECK(objects.lookup(3, 0xbeef0201).value() == b.vram_model.instance(at + 4));
  CHECK(objects.bind(3, 0xbeef0201, Nv30Engine::Graphics, object) == mf::NvMemFifoRamhtStatus::Exists);
  // A software object gets the dummy instance 0x40.
  CHECK(objects.bind(3, 0x6e, Nv30Engine::Software, {}) == mf::NvMemFifoRamhtStatus::Ok);
  CHECK(objects.lookup(3, 0x6e).value() == (0x80000000u | (3u << 24) | (0x40u >> 4)));
  // Removal: the handle is cleared before the context.
  b.vram_model.clear_log();
  CHECK(objects.unbind(3, 0xbeef0201));
  CHECK(b.vram_model.instance(at) == 0 && b.vram_model.instance(at + 4) == 0);
  CHECK(b.vram_model.last_write_index(at) < b.vram_model.last_write_index(at + 4));
  CHECK(!objects.unbind(3, 0xbeef0201));
  CHECK(objects.unbind_channel(3) == 1);
  CHECK(!objects.lookup(3, 0x6e).has_value());
  // Sixteen handles on one hash slot fill the search window; the seventeenth is refused, not placed out of reach of the hardware.
  Nv30Objects crowded;
  Board c(0x35);
  Nv30Instmem instmem2(arena);
  CHECK(instmem2.initialize(c.chip, c.bar0, config) == Nv30Status::Ok);
  CHECK(crowded.initialize(c.chip, instmem2) == Nv30Status::Ok);
  uint32_t ok = 0;
  for (uint32_t k = 1; k <= 17; ++k) {
    const uint32_t handle = k | (k << 12);   // k ^ k = 0: every one of them hashes to slot 0 on channel 0
    if (crowded.bind(0, handle, Nv30Engine::Software, {}) == mf::NvMemFifoRamhtStatus::Ok) ++ok;
  }
  CHECK(ok == 16);
  CHECK(crowded.bind(0, 18 | (18 << 12), Nv30Engine::Software, {}) == mf::NvMemFifoRamhtStatus::Full);
}

void ramht_curie() {
  drivertest::DmaArena arena;
  Board b(0x44);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  config.pbus_units = 0x0300;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  Nv30Objects objects;
  CHECK(objects.initialize(b.chip, instmem) == Nv30Status::Ok);
  const Optional<uint32_t> object = objects.create_graphics(0x4497, true);
  CHECK(object.value() == 0x40000);
  // Curie PGRAPH object: 20 bytes, word 2 bit 24 on a big-endian host.
  CHECK(b.vram_model.instance(0x40000) == 0x4497 && b.vram_model.instance(0x40008) == 0x01000000);
  CHECK(objects.bind(30, 0x1234, Nv30Engine::Graphics, object) == mf::NvMemFifoRamhtStatus::Ok);
  // Curie context word: channel << 23 | engine << 20 | instance >> 4.
  CHECK(objects.lookup(30, 0x1234).value() == ((30u << 23) | (1u << 20) | (0x40000u >> 4)));
  const Optional<uint32_t> mpeg = objects.create_mpeg();
  CHECK(mpeg.has_value() && b.vram_model.instance(mpeg.value()) == kNv30MpegClass);
  CHECK(objects.destroy(object.value(), kNv30CurieObjectBytes));
  CHECK(b.vram_model.instance(0x40000) == 0);
  CHECK(!objects.destroy(object.value(), kNv30CurieObjectBytes));
}

void dma_objects() {
  drivertest::DmaArena arena;
  Board b(0x31);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  Nv30Objects objects;
  CHECK(objects.initialize(b.chip, instmem) == Nv30Status::Ok);
  // VRAM, read-write: class | 0x3000, adjust in 31:20, limit, frame | 2 twice.
  const Optional<uint32_t> vram = objects.create_dma(0x3d, mf::NvMemFifoDmaTarget::Vram, mf::NvMemFifoDmaAccess::ReadWrite, 0x1234, 0xffff);
  CHECK(vram.has_value());
  const uint32_t v = vram.value();
  CHECK(b.vram_model.instance(v) == (0x3du | 0x3000u | (0x234u << 20)));
  CHECK(b.vram_model.instance(v + 4) == 0xffff);
  CHECK(b.vram_model.instance(v + 8) == (0x1000u | 2u) && b.vram_model.instance(v + 12) == (0x1000u | 2u));
  // PCI, read-only: class | 0x23000 | 0x4000, no writable bit.
  const Optional<uint32_t> pci = objects.create_dma(0x02, mf::NvMemFifoDmaTarget::Pci, mf::NvMemFifoDmaAccess::ReadOnly, 0x200000, 0xfff);
  CHECK(b.vram_model.instance(pci.value()) == (0x02u | 0x23000u | 0x4000u));
  CHECK(b.vram_model.instance(pci.value() + 8) == 0x200000u);
  // AGP / non-snooped PCI: class | 0x33000.
  const Optional<uint32_t> agp = objects.create_dma(0x03, mf::NvMemFifoDmaTarget::PciNonSnooped, mf::NvMemFifoDmaAccess::WriteOnly, 0, 0xfff);
  CHECK(b.vram_model.instance(agp.value()) == (0x03u | 0x33000u | 0x8000u));
  CHECK(!objects.create_dma(0x39, mf::NvMemFifoDmaTarget::Vram, mf::NvMemFifoDmaAccess::ReadWrite, 0, 1).has_value());
  CHECK(!objects.create_dma(0x3d, mf::NvMemFifoDmaTarget::Vram, mf::NvMemFifoDmaAccess::ReadWrite, 0xfffff000, 0x2000).has_value());
  // Rankine PGRAPH object: bit 19 on a big-endian host.
  const Optional<uint32_t> g = objects.create_graphics(0x0039, true);
  CHECK(b.vram_model.instance(g.value()) == (0x39u | (1u << 19)));
  CHECK(!objects.create_mpeg().has_value() == !b.chip.has_mpeg);
}

void gart_nv04() {
  drivertest::DmaArena arena;
  Board b(0x36);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  Nv30Objects objects;
  CHECK(objects.initialize(b.chip, instmem) == Nv30Status::Ok);
  Nv30Gart gart(arena);
  CHECK(gart.initialize(b.chip, instmem, b.bar0, b.time, true) == Nv30Status::Ok);   // a Rankine chip always takes the NV04 table
  CHECK(gart.kind() == Nv30GartKind::Nv04);
  CHECK(gart.aperture_bytes() == 128ull << 20);
  const uint32_t table = gart.table_instance();
  CHECK(b.vram_model.instance(table) == 0x0002103du && b.vram_model.instance(table + 4) == (128u << 20) - 1);
  const uint64_t pages[3] = {0x10000000, 0x10001000, 0x10002000};
  const Optional<uint64_t> at = gart.map(ArrayView<const uint64_t>(pages));
  CHECK(at.has_value() && at.value() == 0x1000);   // offset 0 is never handed out
  CHECK(b.vram_model.instance(table + 8 + 4) == (0x10000000u | 3u));
  CHECK(b.vram_model.instance(table + 8 + 12) == (0x10002000u | 3u));
  CHECK(gart.translate(at.value() + 0x1010).value() == 0x10001010u);
  const Optional<uint32_t> dma = gart.create_dma_object(objects, 0x3d, mf::NvMemFifoDmaAccess::ReadWrite, at.value(), 0x3000);
  CHECK(dma.has_value());
  CHECK(b.vram_model.instance(dma.value()) == (0x3du | 0x23000u));
  CHECK(b.vram_model.instance(dma.value() + 8) == (0x10000000u | 2u));
  // A window over pages that are not contiguous is refused (the object holds one frame).
  const uint64_t scattered[2] = {0x20000000, 0x30000000};
  const Optional<uint64_t> s = gart.map(ArrayView<const uint64_t>(scattered));
  CHECK(s.has_value());
  CHECK(!gart.create_dma_object(objects, 0x3d, mf::NvMemFifoDmaAccess::ReadWrite, s.value(), 0x2000).has_value());
  CHECK(gart.create_dma_object(objects, 0x3d, mf::NvMemFifoDmaAccess::ReadWrite, s.value(), 0x1000).has_value());
  CHECK(gart.unmap(at.value()) == Nv30Status::Ok);
  CHECK(b.vram_model.instance(table + 8 + 4) == 0);
  CHECK(!gart.translate(at.value()).has_value());
  CHECK(gart.unmap(at.value()) == Nv30Status::BadArgument);
  const uint64_t bad[1] = {0x10000800};
  CHECK(!gart.map(ArrayView<const uint64_t>(bad)).has_value());
  const uint64_t high[1] = {0x100000000ull};
  CHECK(!gart.map(ArrayView<const uint64_t>(high)).has_value());   // the NV04 table holds 32-bit addresses
  gart.shutdown();
}

void gart_nv41() {
  drivertest::DmaArena arena;
  Board b(0x43);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = kVram;
  config.pbus_units = 0x0700;
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  Nv30Objects objects;
  CHECK(objects.initialize(b.chip, instmem) == Nv30Status::Ok);
  Nv30Gart gart(arena);
  CHECK(gart.initialize(b.chip, instmem, b.bar0, b.time, true) == Nv30Status::Ok);
  CHECK(gart.kind() == Nv30GartKind::Nv41 && gart.table_instance() == 0x80000);
  // Enable: 0x100800 = table | 2, 0x10008c bit 8, 0x100820 = 0; flush 0x100810 = 0x22 ... 0.
  CHECK(b.bar0.registers.wrote_in_order({{0x100800, 0x80002}, {0x100820, 0}, {0x100810, 0x22}, {0x100810, 0}}));
  CHECK((b.bar0.registers.peek(0x10008c) & 0x100) != 0);
  const uint64_t pages[2] = {0x123456000ull, 0x7000};
  const Optional<uint64_t> at = gart.map(ArrayView<const uint64_t>(pages));
  CHECK(at.has_value());
  const uint32_t index = static_cast<uint32_t>(at.value() >> 12);
  CHECK(b.vram_model.instance(0x80000 + 4 * index) == ((0x123456000ull >> 7) | 1));
  CHECK(gart.translate(at.value() + 4).value() == 0x123456004ull);
  // NV41/NV44: a PCI-target object with the aperture offset, no PTE lookup.
  const Optional<uint32_t> dma = gart.create_dma_object(objects, 0x3d, mf::NvMemFifoDmaAccess::ReadWrite, at.value(), 0x2000);
  CHECK(b.vram_model.instance(dma.value()) == (0x3du | 0x23000u));
  CHECK(b.vram_model.instance(dma.value() + 8) == (static_cast<uint32_t>(at.value()) | 2u));
  // A flush that never completes: the map is undone and reported as failed.
  b.bar0.registers.define(0x100810).on_read([](uint64_t) { return uint64_t{0}; });
  const uint64_t more[1] = {0x9000};
  CHECK(!gart.map(ArrayView<const uint64_t>(more)).has_value());
  CHECK(b.time.total_delay_us() >= 2'000'000);
  CHECK(gart.unmap(at.value()) == Nv30Status::Timeout);
  CHECK(b.vram_model.instance(0x80000 + 4 * index) == 0);
  // Behind AGP or PCI the same chip takes the NV04 table.
  Nv30Gart agp(arena);
  CHECK(agp.initialize(b.chip, instmem, b.bar0, b.time, false) == Nv30Status::Ok);
  CHECK(agp.kind() == Nv30GartKind::Nv04);
  agp.shutdown();
}

void gart_nv44() {
  drivertest::DmaArena arena;
  Board b(0x4e, 64ull << 20);
  Nv30Instmem instmem(arena);
  Nv30InstmemConfig config;
  config.vram_bytes = 64ull << 20;
  config.pbus_units = 0x0100;
  b.bar0.registers.poke(0x10020c, 64u << 20);
  CHECK(instmem.initialize(b.chip, b.bar0, config) == Nv30Status::Ok);
  // The flush trigger: the done bit 0 sets once 0x20 is written (section 9).
  b.bar0.registers.define(0x100808).on_write([&](uint64_t v) {
    if (v == 0x20) b.bar0.registers.poke(0x100808, 0x21);
  });
  Nv30Gart gart(arena);
  const uint64_t device = arena.live_device_allocations();
  CHECK(gart.initialize(b.chip, instmem, b.bar0, b.time, true) == Nv30Status::Ok);
  CHECK(gart.kind() == Nv30GartKind::Nv44);
  CHECK(arena.live_device_allocations() == device + 1);   // the dummy page
  // addr = vram - ((0x80000 >> 19) + 1) << 19 = vram - 1 MiB; 0x100804 = aperture size; 0x100800 = addr | 0x10.
  const uint32_t addr = (64u << 20) - (1u << 20);
  CHECK(b.bar0.registers.wrote_in_order({{0x100850, 0x80000000u}, {0x100818, static_cast<uint32_t>(gart.dummy_bus())}, {0x100804, 512u << 20},
                                         {0x100850, 0x00008000u}, {0x100820, 0}, {0x10082c, 1}, {0x100800, addr | 0x10}}));
  CHECK(b.bar0.registers.wrote_in_order({{0x100814, (512u << 20) - 4096}, {0x100808, 0x20}, {0x100808, 0}}));
  CHECK((b.bar0.registers.peek(0x10008c) & 0x200) != 0);
  // Every page starts at the dummy page; group valid bit 30 in word 3.
  CHECK(!gart.translate(0x5000).has_value());
  CHECK((b.vram_model.instance(0x80000 + 12) & 0x40000000u) != 0);
  const uint64_t pages[5] = {0x1000, 0x2000, 0x3000, 0x4000, 0x5000};
  const Optional<uint64_t> at = gart.map(ArrayView<const uint64_t>(pages));
  CHECK(at.has_value());
  for (uint32_t i = 0; i < 5; ++i) CHECK(gart.translate(at.value() + 4096u * i).value() == pages[i]);
  CHECK(gart.unmap(at.value()) == Nv30Status::Ok);
  CHECK(!gart.translate(at.value()).has_value());
  gart.shutdown();
  CHECK(arena.live_device_allocations() == device);
  // The dummy page cannot be allocated: nothing is left behind.
  Nv30Gart failing(arena);
  arena.fail_after(0, true);
  CHECK(failing.initialize(b.chip, instmem, b.bar0, b.time, true) == Nv30Status::OutOfMemory);
  arena.clear_failures();
  CHECK(arena.live_device_allocations() == device);
}

}  // namespace

int main() {
  reversal();
  rankine_layout();
  curie_regions();
  curie_aperture();
  initialize_failures();
  ramht_rankine();
  ramht_curie();
  dma_objects();
  gart_nv04();
  gart_nv41();
  gart_nv44();
  return nv30test::report("Nv30InstmemTest");
}
