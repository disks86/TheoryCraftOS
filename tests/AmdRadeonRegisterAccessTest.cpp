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

// Radeon register access (RadeonKmsCore/AmdRadeonRegisterAccess) against register models: the direct and MM_INDEX paths of
// RadeonKmsCore.md 6.1, the PLL pair and its three errata (6.2), every index/data pair of 5.2 access by access, the golden tables
// (6.3), the ATOM host, and the per-pair locks under threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using A = RegisterModel::Access;

bool accesses_are(const RegisterModel& model, const std::vector<A>& wanted) {
  const std::vector<A> all = model.accesses();
  if (all.size() != wanted.size()) {
    for (const A& a : all) printf("  %s 0x%llx 0x%llx /%u\n", a.write ? "w" : "r", (unsigned long long)a.offset, (unsigned long long)a.value, a.bytes);
    return false;
  }
  for (size_t i = 0; i < all.size(); ++i) {
    if (all[i].offset != wanted[i].offset || all[i].write != wanted[i].write || all[i].bytes != wanted[i].bytes) return false;
    if (wanted[i].write && all[i].value != wanted[i].value) return false;
  }
  return true;
}

A w32(uint64_t offset, uint64_t value) { return {offset, value, 4, true}; }
A w8(uint64_t offset, uint64_t value) { return {offset, value, 1, true}; }
A r32(uint64_t offset) { return {offset, 0, 4, false}; }

AmdRadeonChip chip(Family family, uint32_t flags = flag::kPcie) { return AmdRadeonChip(family, flags, 0x1234); }

void direct_and_indexed() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  AmdRadeonRegisterAccess access(mmio, chip(Family::Tahiti), time);
  CHECK(access.valid());
  mmio.poke(0x6800, 0x55);
  CHECK(access.read(0x6800) == 0x55);
  access.write(0x6804, 0x1234);
  CHECK(mmio.peek(0x6804) == 0x1234);
  CHECK(accesses_are(mmio, {r32(0x6800), w32(0x6804, 0x1234)}));

  // The last dword of the aperture is direct; the first beyond it goes through MM_INDEX/MM_DATA.
  mmio.clear_log();
  access.write(0xfffc, 7);
  access.write(0x10000, 9);
  mmio.poke(0x0004, 0xabcd);
  CHECK(access.read(0x20004) == 0xabcd);
  CHECK(accesses_are(mmio, {w32(0xfffc, 7), w32(0x0000, 0x10000), w32(0x0004, 9), w32(0x0000, 0x20004), r32(0x0004)}));

  // The cursor show/hide path goes through MM_INDEX even inside the aperture.
  mmio.clear_log();
  access.write_through_index(0x6998, 0x301);
  (void)access.read_through_index(0x6998);
  CHECK(accesses_are(mmio, {w32(0x0000, 0x6998), w32(0x0004, 0x301), w32(0x0000, 0x6998), r32(0x0004)}));

  // update() is a read-modify-write of the bits of the mask.
  mmio.poke(0x6808, 0xff00ff00);
  CHECK(access.update(0x6808, 0x0000ffff, 0x12345678) == 0xff00ff00);
  CHECK(mmio.peek(0x6808) == 0xff005678);

  // A misaligned offset is never put on the bus.
  mmio.clear_log();
  CHECK(access.read(0x6802) == 0xffffffffu);
  access.write(0x10001, 1);
  CHECK(access.rejected() == 2);
  CHECK(mmio.accesses().empty());
  CHECK(mmio.violations().empty());

  // An aperture smaller than 0x10000 bytes is not valid (section 4).
  RegisterModel small("small", 0x8000);
  AmdRadeonRegisterAccess too_small(small, chip(Family::Tahiti), time);
  CHECK(!too_small.valid());
}

// 6.1 step 5: the I/O BAR (256 ports here): below its size directly, beyond it through ports 0 and 4; the ATOM IIO accesses use it
// when present and the memory aperture otherwise.
void io_ports() {
  RegisterModel mmio("mmio", 0x10000);
  RegisterModel io("io", 0x100);
  FakeDriverTime time;
  AmdRadeonRegisterAccess access(mmio, chip(Family::RV100, flag::kPci), time);
  uint32_t value = 0;
  CHECK(!access.has_io() && !access.io_read(0x10, &value) && !access.io_write(0x10, 1));
  access.set_io_space(&io);
  CHECK(access.has_io());
  io.poke(0x10, 0x1111);
  CHECK(access.io_read(0x10, &value) && value == 0x1111);
  CHECK(access.io_write(0xfc, 0x22));
  io.poke(0x4, 0x3333);
  CHECK(access.io_read(0x0100, &value) && value == 0x3333);
  CHECK(access.io_write(0x6800, 0x44));
  CHECK(accesses_are(io, {r32(0x10), w32(0xfc, 0x22), w32(0x0, 0x100), r32(0x4), w32(0x0, 0x6800), w32(0x4, 0x44)}));
  CHECK(!access.io_read(0x12, &value) && !access.io_write(0x103, 1) && access.rejected() == 2);
  CHECK(mmio.accesses().empty());
  RegisterModel tiny("tiny", 4);   // not even the index/data pair
  AmdRadeonRegisterAccess broken(mmio, chip(Family::RV100, flag::kPci), time);
  broken.set_io_space(&tiny);
  CHECK(!broken.io_read(0x100, &value) && !broken.io_write(0x100, 1) && tiny.accesses().empty());

  // The ATOM host: dword indices, the I/O BAR when there is one.
  io.clear_log();
  AmdRadeonAtomHost host(access);
  io.poke(0x20, 0x5555);
  CHECK(host.read_io(0x8) == 0x5555);
  host.write_io(0x41, 0x66);
  CHECK(accesses_are(io, {r32(0x20), w32(0x0, 0x104), w32(0x4, 0x66)}));
  CHECK(mmio.accesses().empty());
  AmdRadeonRegisterAccess plain(mmio, chip(Family::RV100, flag::kPci), time);
  AmdRadeonAtomHost mm_host(plain);
  mmio.poke(0x20, 0x7777);
  CHECK(mm_host.read_io(0x8) == 0x7777);
  mm_host.write_io(0x9, 0x88);
  CHECK(accesses_are(mmio, {r32(0x20), w32(0x24, 0x88)}));
  AmdRadeonAtomHost broken_host(broken);   // a BAR too small for the pair: the aperture serves the access
  mmio.clear_log();
  CHECK(broken_host.read_io(0x8) == 0x7777 && accesses_are(mmio, {r32(0x20)}));
}

void pll_plain() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  AmdRadeonRegisterAccess access(mmio, chip(Family::R420), time);
  mmio.poke(0x000c, 0x1234);
  CHECK(access.pll_read(0x47) == 0x1234);   // 0x47 AND 0x3f = 0x07
  access.pll_write(0x02, 0xbeef);
  CHECK(accesses_are(mmio, {w8(0x0008, 0x07), r32(0x000c), w8(0x0008, 0x82), w32(0x000c, 0xbeef)}));
  CHECK(time.total_delay_us() == 0);
  mmio.clear_log();
  mmio.poke(0x000c, 0xf0f0);
  CHECK(access.pll_update(0x03, 0x00ff, 0x0012) == 0xf0f0);
  CHECK(accesses_are(mmio, {w8(0x0008, 0x03), r32(0x000c), w8(0x0008, 0x83), w32(0x000c, 0xf012)}));
}

void pll_errata() {
  {  // RV200: dummy reads of CLOCK_CNTL_DATA and CRTC_GEN_CNTL after the index.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::RV200), time);
    (void)access.pll_read(0x0a);
    access.pll_write(0x0a, 5);
    CHECK(accesses_are(mmio, {w8(0x0008, 0x0a), r32(0x000c), r32(0x0050), r32(0x000c), w8(0x0008, 0x8a), r32(0x000c), r32(0x0050), w32(0x000c, 5)}));
    CHECK(time.total_delay_us() == 0);
  }
  {  // RS200: dummy reads and the 5 ms delay.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::RS200), time);
    (void)access.pll_read(0x0a);
    CHECK(accesses_are(mmio, {w8(0x0008, 0x0a), r32(0x000c), r32(0x0050), r32(0x000c)}));
    CHECK(time.total_delay_us() == 5000);
  }
  {  // RV100: 5 ms after every data access.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::RV100), time);
    (void)access.pll_read(0x0a);
    access.pll_write(0x0a, 1);
    CHECK(time.total_delay_us() == 10000 && time.delay_count() == 2);
    CHECK(accesses_are(mmio, {w8(0x0008, 0x0a), r32(0x000c), w8(0x0008, 0x8a), w32(0x000c, 1)}));
  }
  {  // R300 A11: save the index, clear bits 5:0 and 7, read the data, restore. CONFIG_CNTL is read once.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    mmio.poke(0x00e0, 0x00000000);   // revision field 0: A11
    AmdRadeonRegisterAccess access(mmio, chip(Family::R300), time);
    CHECK(access.r300_a11());
    mmio.clear_log();
    mmio.define(0x0008).on_write([&](uint64_t v) { if (v & 0xff) mmio.poke(0x0008, 0x300 | v); });   // the divider select stays in bits 9:8
    (void)access.pll_read(0x0d);
    CHECK(accesses_are(mmio, {w8(0x0008, 0x0d), r32(0x000c), r32(0x0008), w32(0x0008, 0x300), r32(0x000c), w32(0x0008, 0x30d)}));
    access.pll_write(0x0d, 3);
    CHECK(mmio.read_count(0x00e0) == 0);
  }
  {  // R300 of another revision, and an R350 at revision 0: no erratum.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    mmio.poke(0x00e0, 0x00010000);   // A12
    AmdRadeonRegisterAccess access(mmio, chip(Family::R300), time);
    (void)access.pll_read(0x0d);
    CHECK(accesses_are(mmio, {r32(0x00e0), w8(0x0008, 0x0d), r32(0x000c)}));
    RegisterModel other("other", 0x10000);
    AmdRadeonRegisterAccess r350(other, chip(Family::R350), time);
    CHECK(!r350.r300_a11());
    CHECK(other.accesses().empty());
  }
}

void pairs() {
  struct Case {
    IndexSpace space;
    uint32_t reg;
    std::vector<A> read;    // with the data register holding 0x77
    std::vector<A> write;   // writing 0x99
  };
  const std::vector<Case> cases = {
      {IndexSpace::Pcie, 0x1234, {w32(0x30, 0x34), r32(0x34)}, {w32(0x30, 0x34), w32(0x34, 0x99)}},   // mask 0xff set below
      {IndexSpace::McRs400, 0x1ab, {w32(0x168, 0xab), r32(0x16c), w32(0x168, 0xff)}, {w32(0x168, 0x1ab), w32(0x16c, 0x99), w32(0x168, 0xff)}},
      {IndexSpace::McRs600, 0x12345, {w32(0x70, 0x202345), r32(0x74)}, {w32(0x70, 0xa02345), w32(0x74, 0x99)}},
      {IndexSpace::McRs690, 0x3ff, {w32(0x78, 0x1ff), r32(0x7c), w32(0x78, 0x1ff)}, {w32(0x78, 0x3ff), w32(0x7c, 0x99), w32(0x78, 0x7f)}},
      {IndexSpace::McRv515, 0x10123, {w32(0x70, 0x7f0123), r32(0x74), w32(0x70, 0)}, {w32(0x70, 0xff0123), w32(0x74, 0x99), w32(0x70, 0)}},
      {IndexSpace::McRs780, 0x100, {w32(0x28f8, 0x100), r32(0x28fc), w32(0x28f8, 0x1ff)}, {w32(0x28f8, 0x300), w32(0x28fc, 0x99), w32(0x28f8, 0x7f)}},
      {IndexSpace::PciePort, 0xa0, {w32(0x38, 0xa0), r32(0x38), r32(0x3c)}, {w32(0x38, 0xa0), r32(0x38), w32(0x3c, 0x99)}},
      {IndexSpace::Rcu, 0x12345, {w32(0x100, 0x0345), r32(0x104)}, {w32(0x100, 0x0345), w32(0x104, 0x99)}},
      {IndexSpace::UvdContext, 0x4c1, {w32(0xf4a0, 0xc1), r32(0xf4a4)}, {w32(0xf4a0, 0xc1), w32(0xf4a4, 0x99)}},
      {IndexSpace::Smc, 0xc0030400, {w32(0x200, 0xc0030400), r32(0x204)}, {w32(0x200, 0xc0030400), w32(0x204, 0x99)}},
      {IndexSpace::Cg, 0x1234567, {w32(0x8f8, 0x4567), r32(0x8fc)}, {w32(0x8f8, 0x4567), w32(0x8fc, 0x99)}},
      {IndexSpace::PifPhy0, 0x10012, {w32(0x08, 0x0012), r32(0x0c)}, {w32(0x08, 0x0012), w32(0x0c, 0x99)}},
      {IndexSpace::PifPhy1, 0x10012, {w32(0x10, 0x0012), r32(0x14)}, {w32(0x10, 0x0012), w32(0x14, 0x99)}},
      {IndexSpace::CikPcie, 0x1400004, {w32(0x38, 0x1400004), r32(0x38), r32(0x3c)}, {w32(0x38, 0x1400004), r32(0x38), w32(0x3c, 0x99), r32(0x3c)}},
      {IndexSpace::Didt, 0x20, {w32(0xca00, 0x20), r32(0xca04)}, {w32(0xca00, 0x20), w32(0xca04, 0x99)}},
  };
  for (const Case& c : cases) {
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::Bonaire), time);
    access.set_pcie_index_mask(0xff);
    // The data register is the last read of the read sequence.
    uint64_t data = 0;
    for (const A& a : c.read) if (!a.write) data = a.offset;
    mmio.poke(data, 0x77);
    const uint32_t value = access.indexed_read(c.space, c.reg);
    if (!(value == 0x77 && accesses_are(mmio, c.read))) printf("  pair %s read\n", index_space_name(c.space));
    CHECK(value == 0x77);
    CHECK(accesses_are(mmio, c.read));
    mmio.clear_log();
    access.indexed_write(c.space, c.reg, 0x99);
    if (!accesses_are(mmio, c.write)) printf("  pair %s write\n", index_space_name(c.space));
    CHECK(accesses_are(mmio, c.write));
    // update(): the read sequence, then the write sequence with the merged value, under one lock.
    mmio.clear_log();
    mmio.poke(data, 0xf0);
    CHECK(access.indexed_update(c.space, c.reg, 0x0f, 0x05) == 0xf0);
    const std::vector<RegisterModel::Write> writes = mmio.writes();
    bool wrote_merged = false;
    for (const RegisterModel::Write& w : writes) wrote_merged |= w.value == 0xf5;
    CHECK(wrote_merged);
    CHECK(mmio.violations().empty());
  }
  CHECK(index_space_name(IndexSpace::Didt)[0] == 'D');
}

void memory_controller_choice() {
  IndexSpace space;
  CHECK(memory_controller_space(chip(Family::RS400), &space) && space == IndexSpace::McRs400);
  CHECK(memory_controller_space(chip(Family::RS480), &space) && space == IndexSpace::McRs400);
  CHECK(memory_controller_space(chip(Family::RS600), &space) && space == IndexSpace::McRs600);
  CHECK(memory_controller_space(chip(Family::RS740), &space) && space == IndexSpace::McRs690);
  CHECK(memory_controller_space(chip(Family::R580), &space) && space == IndexSpace::McRv515);
  CHECK(memory_controller_space(chip(Family::RV515), &space) && space == IndexSpace::McRv515);
  CHECK(memory_controller_space(chip(Family::RS880), &space) && space == IndexSpace::McRs780);
  CHECK(!memory_controller_space(chip(Family::R600), &space));
  CHECK(!memory_controller_space(chip(Family::R420), &space));
}

void golden() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  AmdRadeonRegisterAccess access(mmio, chip(Family::Tahiti), time);
  mmio.poke(0x9a10, 0xffff0000);
  mmio.poke(0x9a14, 0x12345678);
  const GoldenRegister table[] = {
      {0x9a10, 0x0000ff00, 0x0000ab00},   // read, clear, OR
      {0x9a14, 0xffffffff, 0x00000001},   // written as is, not read
      {0x9a18, 0x000000ff, 0x00001234},   // the OR value is limited to the mask
  };
  access.program_golden(table);
  CHECK(accesses_are(mmio, {r32(0x9a10), w32(0x9a10, 0xffffab00), w32(0x9a14, 1), r32(0x9a18), w32(0x9a18, 0x34)}));
}

void atom_host() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  AmdRadeonRegisterAccess rs690(mmio, chip(Family::RS690, flag::kIgp), time);
  AmdRadeonAtomHost host(rs690);
  mmio.poke(0x6080, 3);
  CHECK(host.read_register(0x6080 / 4) == 3);
  host.write_register(0x20000 / 4, 4);   // beyond the aperture: MM_INDEX
  CHECK(mmio.wrote_in_order({{0x0000, 0x20000}, {0x0004, 4}}));
  mmio.clear_log();
  (void)host.read_mc(0x100);
  host.write_mc(0x100, 1);
  CHECK(mmio.wrote_in_order({{0x78, 0x100}, {0x78, 0x1ff}, {0x78, 0x300}, {0x7c, 1}, {0x78, 0x7f}}));
  mmio.clear_log();
  (void)host.read_pll(0x0a);                                   // RS690 still has the PLL pair (before R600)
  CHECK(mmio.wrote_in_order({{0x08, 0x0a}}) && host.unserved() == 0);
  RegisterModel r600_mmio("r600", 0x10000);
  AmdRadeonRegisterAccess r600(r600_mmio, chip(Family::R600), time);
  AmdRadeonAtomHost r600_host(r600);
  CHECK(r600_host.read_pll(0x0a) == 0 && r600_host.unserved() == 1);
  r600_host.write_pll(0x0a, 1);
  CHECK(r600_host.unserved() == 2 && r600_mmio.accesses().empty());
  const uint64_t before = time.now_us();
  host.delay_us(30);
  host.delay_ms(2);
  CHECK(host.now_us() - before == 2030);

  RegisterModel legacy_mmio("legacy", 0x10000);
  AmdRadeonRegisterAccess r420(legacy_mmio, chip(Family::R420), time);
  AmdRadeonAtomHost legacy(r420);
  legacy.write_pll(0x02, 0x10);
  CHECK(legacy_mmio.wrote_in_order({{0x08, 0x82}, {0x0c, 0x10}}));
  CHECK(legacy.read_mc(4) == 0 && legacy.unserved() == 1);
  legacy.write_mc(4, 4);
  CHECK(legacy.unserved() == 2);
}

// Threads using the MM path, the PLL pair and two other pairs at once: each data read must see its own index. The models answer a data
// read with a value made from the index register at that moment, so an unlocked interleaving shows as a wrong value.
void threads() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  AmdRadeonRegisterAccess access(mmio, chip(Family::R420), time);
  mmio.define(0x0004).on_read([&](uint64_t) { return mmio.peek(0x0000) ^ 0x5a5a0000u; });
  mmio.define(0x000c).on_read([&](uint64_t) { return (mmio.peek(0x0008) & 0x3f) | 0x1000u; });
  mmio.define(0x0104).on_read([&](uint64_t) { return mmio.peek(0x0100) | 0x20000u; });
  mmio.define(0x0204).on_read([&](uint64_t) { return mmio.peek(0x0200) | 0x40000u; });
  std::atomic<int> wrong{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (uint32_t i = 0; i < 2000; ++i) {
        const uint32_t reg = 0x10000 + ((i * 4 + t * 0x400) & 0xfffc);
        if (access.read(reg) != (reg ^ 0x5a5a0000u)) ++wrong;
        const uint32_t pll = (i + t) & 0x3f;
        if (access.pll_read(pll) != (pll | 0x1000u)) ++wrong;
        const uint32_t rcu = (i * 4 + t) & 0x1fff;
        if (access.indexed_read(IndexSpace::Rcu, rcu) != (rcu | 0x20000u)) ++wrong;
        const uint32_t smc = i * 8 + t;
        if (access.indexed_read(IndexSpace::Smc, smc) != (smc | 0x40000u)) ++wrong;
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(wrong.load() == 0);
}

}  // namespace

int main() {
  direct_and_indexed();
  io_ports();
  pll_plain();
  pll_errata();
  pairs();
  memory_controller_choice();
  golden();
  atom_host();
  threads();
  if (g_failed) {
    printf("AmdRadeonRegisterAccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonRegisterAccessTest: all passed\n");
  return 0;
}
