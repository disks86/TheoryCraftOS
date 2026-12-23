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

// The early bring-up of docs/Hardware/Nvidia/NVE0Kepler.md against a BAR0 register model: 7.1 (endianness, identification, crystal),
// 7.3 (PRIV ring timing, PCIe speed, extended tags, MC), 14.1 (leaf disarm and re-arm, MSI), 15.2 (fuses, speedo), 15.6 (unit reset)
// and 14.2 (PRIV ring interrupt), each as the exact write sequence the document gives, with the failure paths.
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

void identify() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000000, 0x0e4000a1);
    bar0.poke(0x101000, 0x00400000);
    NvKeplerIdentity id;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::Ok);
    CHECK(id.chip.chipset == 0x0e4 && id.chip.revision == 0xa1 && id.crystal_khz == 27000 && !id.swapped_endian);
    CHECK(bar0.writes().empty());   // a little-endian interface is left alone
    CHECK(bar0.violations().empty());
  }
  {
    // Big-endian: BOOT_1 reads 0x01000001; writing it swaps, after which it reads 0.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000004, 0x01000001);
    bar0.define(0x000004).on_write([&](uint64_t v) {
      if (v == 0x01000001) bar0.poke(0x000004, 0);
    });
    bar0.poke(0x000000, 0x0f0000a1);
    bar0.poke(0x101000, 0x00400040);
    NvKeplerIdentity id;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::Ok);
    CHECK(id.swapped_endian && id.chip.die == NvKeplerDie::Gk110 && id.crystal_khz == 25000);
    CHECK(bar0.wrote_exactly({{0x000004, 0x01000001}}));
  }
  {
    // The switch does not take.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x000004).read_only().reset_value(0x01000001);
    bar0.poke(0x000000, 0x0e4000a1);
    NvKeplerIdentity id;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::DeviceLost);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.set_dead(true);
    NvKeplerIdentity id;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::DeviceLost);
    CHECK(bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000000, 0x0ea000a1);   // GK20A: refused
    NvKeplerIdentity id;
    id.crystal_khz = 7;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::UnknownChip && id.crystal_khz == 7);
    bar0.poke(0x000000, 0x117000a1);   // Maxwell
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::UnknownChip);
    CHECK(nvk_identify(bar0, nullptr) == NvKeplerStatus::BadArgument);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000000, 0x108000a1);
    bar0.poke(0x101000, 0xffffffff);   // the strap alone reads all-ones
    NvKeplerIdentity id;
    CHECK(nvk_identify(bar0, &id) == NvKeplerStatus::DeviceLost);
  }
}

void privring() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  // Bits above 17 are preserved by every step.
  for (uint32_t r : {0x122318u, 0x12231cu, 0x122310u, 0x122348u, 0x1223b0u, 0x122358u}) bar0.poke(r, 0xfffc0000u | 0x1234u);
  nvk_privring_init(bar0);
  CHECK(bar0.wrote_exactly({{0x122318, 0xfffc1000}, {0x12231c, 0xfffc0200}, {0x122310, 0xfffc0800}, {0x122348, 0xfffc0100},
                            {0x1223b0, 0xfffc0fff}, {0x122348, 0xfffc0200}, {0x122358, 0xfffc2880}}));
}

void pcie() {
  {
    // PCIe 1.x: nothing touched.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::Ok && !r.version2);
    CHECK(bar0.writes().empty());
  }
  {
    // Gen-3 capable, advertising 2.5 GT/s, target 2.5: both raised to 8.0, bit 7 set.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x02241c, 0x00000001);
    bar0.poke(0x08c1c0, (0u << 20) | (1u << 16) | (1u << 2) | 0x00000001);
    bar0.poke(0x0880a8, 0x00000041);
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::Ok);
    CHECK(r.version2 && r.speed_controls && r.cap_before == NvKeplerPcieSpeed::Gen1 && r.max == NvKeplerPcieSpeed::Gen3);
    CHECK(r.cap_after == NvKeplerPcieSpeed::Gen3 && r.target_after == NvKeplerPcieSpeed::Gen3);
    CHECK(bar0.wrote_exactly({{0x08c1c0, (3u << 16) | (1u << 2) | 1u}, {0x02241c, 0x00000081}, {0x0880a8, 0x00000043}}));
  }
  {
    // Maximum 2.5 GT/s, cap already 2.5 but the target... at 2.5: nothing to raise.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x02241c, 0x00000081);
    bar0.poke(0x08c1c0, (2u << 20) | (1u << 16) | (1u << 2));
    bar0.poke(0x0880a8, 0x00000001);
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::Ok && r.max == NvKeplerPcieSpeed::Gen1);
    CHECK(bar0.writes().empty());
  }
  {
    // Maximum 5.0, cap 2.5: raised, bit 7 set; a target above the maximum is not lowered.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x02241c, 0x00000001);
    bar0.poke(0x08c1c0, (1u << 20) | (1u << 16) | (1u << 2));
    bar0.poke(0x0880a8, 0x00000003);
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::Ok);
    CHECK(r.cap_after == NvKeplerPcieSpeed::Gen2 && r.target_after == NvKeplerPcieSpeed::Gen3);
    CHECK(bar0.wrote_exactly({{0x08c1c0, (1u << 20) | (2u << 16) | (1u << 2)}, {0x02241c, 0x00000081}}));
  }
  {
    // No speed controls (bit 2 clear): left alone.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x02241c, 0x00000001);
    bar0.poke(0x08c1c0, (0u << 20) | (1u << 16));
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::Ok && !r.speed_controls);
    CHECK(bar0.writes().empty());
  }
  {
    // Encodings outside the tables: BadState, nothing written.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x02241c, 0x00000001);
    bar0.poke(0x08c1c0, (3u << 20) | (1u << 16) | (1u << 2));
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::BadState);
    bar0.poke(0x08c1c0, (0u << 20) | (0u << 16) | (1u << 2));
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::BadState);
    bar0.poke(0x08c1c0, (0u << 20) | (1u << 16) | (1u << 2));
    bar0.poke(0x0880a8, 0);
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::BadState);
    CHECK(bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.set_dead(true);
    NvKeplerPcieInit r;
    CHECK(nvk_pcie_init(bar0, &r) == NvKeplerStatus::DeviceLost);
    CHECK(nvk_pcie_init(bar0, nullptr) == NvKeplerStatus::BadArgument);
  }
  CHECK(nvk_pcie_max_speed(0) == NvKeplerPcieSpeed::Gen3 && nvk_pcie_max_speed(1u << 20) == NvKeplerPcieSpeed::Gen2 &&
        nvk_pcie_max_speed(2u << 20) == NvKeplerPcieSpeed::Gen1 && nvk_pcie_max_speed(3u << 20) == NvKeplerPcieSpeed::Unknown);
  CHECK(nvk_pcie_target_speed(2) == NvKeplerPcieSpeed::Gen2);
}

void pci_tags() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x08807c, 1u << 5);
    bar0.poke(0x088080, 0x00002010);
    CHECK(nvk_pci_init(bar0));
    CHECK(bar0.wrote_exactly({{0x088080, 0x00002110}}));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x08841c, 0x0000ffff);
    CHECK(!nvk_pci_init(bar0));
    CHECK(bar0.wrote_exactly({{0x08841c, 0x0000ff9f}}));
  }
}

void mc() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000000, 0x0e4000a1);
    CHECK(nvk_mc_init(bar0, 0x47343100, 0x00000100) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x000200, 0xffffffff}, {0x000640, 0}, {0x000644, 0}, {0x000640, 0x47343100}, {0x000644, 0x00000100},
                              {0x000140, 1}, {0x000144, 1}}));
    CHECK(bar0.read_count(0x000200) == 1);   // read back after the write (6, "Posting")
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.set_dead(true);
    CHECK(nvk_mc_init(bar0, 1, 1) == NvKeplerStatus::DeviceLost);
    CHECK(bar0.writes_to(0x000140).empty() && bar0.writes_to(0x000144).empty());   // nothing armed
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    nvk_mc_disarm(bar0);
    CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}}));
    CHECK(bar0.read_count(0x000140) == 1);
    const uint64_t at = bar0.write_count();
    nvk_mc_rearm(bar0);
    CHECK(bar0.wrote_exactly({{0x000140, 1}, {0x000144, 1}}, at));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x000200, 0xffffffff);
    CHECK(nvk_mc_reset(bar0, 0x00002000) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x000200, 0xffffdfff}, {0x000200, 0xffffffff}}));
    CHECK(bar0.read_count(0x000200) == 4);   // two read-modify-writes, each followed by a read back
    CHECK(nvk_mc_reset(bar0, 0) == NvKeplerStatus::BadArgument);
    const uint64_t at = bar0.write_count();
    nvk_mc_enable(bar0, 0x00001000, false);
    nvk_mc_enable(bar0, 0x00001000, true);
    CHECK(bar0.wrote_exactly({{0x000200, 0xffffefff}, {0x000200, 0xffffffff}}, at));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x088068).width(1);
    nvk_msi_rearm(bar0);
    CHECK(bar0.wrote_exactly({{0x088068, 0xff}}));
    CHECK(bar0.violations().empty());
  }
}

void fuses() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x022400, 0x00000001);
    bar0.poke(0x021000, 0x00000000);
    bar0.poke(0x021100 + 0x1a8, 0x00000001);
    const Optional<uint32_t> fuse = nvk_fuse_read(bar0, 0x1a8);
    CHECK(fuse.has_value() && fuse.value() == 1);
    CHECK(bar0.wrote_exactly({{0x022400, 0x00000801}, {0x021000, 0x00000001}, {0x021000, 0x00000000}, {0x022400, 0x00000001}}));
  }
  {
    // Both enables already set: nothing to set or restore.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x022400, 0x00000800);
    bar0.poke(0x021000, 0x00000001);
    bar0.poke(0x021100 + 0x31c, 0x00000005);
    CHECK(nvk_fuse_read(bar0, 0x31c).value() == 5);
    CHECK(bar0.writes().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    CHECK(!nvk_fuse_read(bar0, 0x1a9).has_value());
    CHECK(!nvk_fuse_read(bar0, 0x1000).has_value());
    CHECK(bar0.writes().empty());
    bar0.set_dead(true);
    CHECK(!nvk_fuse_read(bar0, 0x1a8).has_value());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x022400, 0x00000800);
    bar0.poke(0x021000, 0x00000001);
    bar0.poke(0x021100 + 0x3a8, 0x00001234);
    CHECK(nvk_speedo(bar0).value() == 0x1234);
    CHECK(bar0.wrote_exactly({{0x122634, 0}, {0x122634, 0x41}}));
  }
}

void privring_interrupt() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x120058, (1u << 9) | (1u << 17) | (1u << 31));   // hub 1, ROP 1, ROP 15 (outside the station count)
    bar0.poke(0x12005c, (1u << 2));                              // GPC 2
    bar0.poke(0x120070, 8);
    bar0.poke(0x120074, 4);
    bar0.poke(0x120078, 4);
    bar0.poke(0x122120 + 0x800, 0x00400100);
    bar0.poke(0x122124 + 0x800, 0xdeadbeef);
    bar0.poke(0x122128 + 0x800, 0xbad00100);
    bar0.poke(0x124120 + 0x800, 0x00410000);
    bar0.poke(0x128120 + 2 * 0x800, 0x00502000);
    bar0.poke(0x12812c - 4 + 2 * 0x800, 0x00000007);
    bar0.define(0x12004c).self_clearing(0x3f, 1);
    NvKeplerPrivRingIntr r;
    CHECK(nvk_privring_intr(bar0, time, &r) == NvKeplerStatus::Ok);
    CHECK(r.count == 3 && !r.truncated);
    CHECK(r.faults[0].station == NvKeplerPrivStation::Hub && r.faults[0].index == 1 && r.faults[0].address == 0x00400100 &&
          r.faults[0].data == 0xdeadbeef && r.faults[0].status == 0xbad00100);
    CHECK(r.faults[1].station == NvKeplerPrivStation::Rop && r.faults[1].index == 1 && r.faults[1].address == 0x00410000);
    CHECK(r.faults[2].station == NvKeplerPrivStation::Gpc && r.faults[2].index == 2 && r.faults[2].address == 0x00502000 &&
          r.faults[2].status == 7);
    CHECK(bar0.wrote_exactly({{0x12004c, 0x2}}));
  }
  {
    // The acknowledge never completes: Timeout after 2 s.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.define(0x12004c).read_only(0x3f).reset_value(0x2);
    NvKeplerPrivRingIntr r;
    CHECK(nvk_privring_intr(bar0, time, &r) == NvKeplerStatus::Timeout);
    CHECK(time.now_us() - 1'000'000 >= 2'000'000);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.set_dead(true);
    NvKeplerPrivRingIntr r;
    CHECK(nvk_privring_intr(bar0, time, &r) == NvKeplerStatus::DeviceLost);
    CHECK(bar0.writes().empty());
    CHECK(nvk_privring_intr(bar0, time, nullptr) == NvKeplerStatus::BadArgument);
  }
  {
    // Every station reporting: the records stop at the limit and say so.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x120058, 0xffffff00);
    bar0.poke(0x12005c, 0xffffffff);
    bar0.poke(0x120070, 8);
    bar0.poke(0x120074, 16);
    bar0.poke(0x120078, 32);
    NvKeplerPrivRingIntr r;
    bar0.define(0x12004c).self_clearing(0x3f, 0);
    CHECK(nvk_privring_intr(bar0, time, &r) == NvKeplerStatus::Ok);
    CHECK(r.count == kNvKeplerMaxPrivFaults && r.truncated);
  }
}

// 14.2 PBUS, the Fermi layout (NVC0Fermi.md 14.9): init values, the fault record, unknown bits disabled.
void pbus() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    nvk_pbus_init(bar0);
    CHECK(bar0.wrote_exactly({{0x001100, 0xffffffff}, {0x001140, 0x0000000e}}));
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x001100).reset_value(0x00010004).write_one_to_clear();
    bar0.poke(0x001140, 0x0001000e);
    bar0.poke(0x009084, 0x00123456 | 0x2);
    bar0.poke(0x009088, 0xcafe);
    NvKeplerPbusIntr r;
    CHECK(nvk_pbus_intr(bar0, &r) == NvKeplerStatus::Ok);
    CHECK(r.pending == 0x00010004 && r.faults == kPbusFaultPrivRing && r.address == 0x00123454 && r.write && r.data == 0xcafe);
    CHECK(r.disabled == 0x00010000);
    CHECK(bar0.wrote_exactly({{0x009084, 0}, {0x001100, 0x4}, {0x001140, 0x0000000e}}));
    CHECK(bar0.peek(0x001100) == 0x00010000);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x001100, 0x8);
    bar0.poke(0x001140, 0x0);   // not enabled: nothing pending, nothing written
    NvKeplerPbusIntr r;
    CHECK(nvk_pbus_intr(bar0, &r) == NvKeplerStatus::Ok && r.pending == 0);
    CHECK(bar0.writes().empty());
    bar0.set_dead(true);
    CHECK(nvk_pbus_intr(bar0, &r) == NvKeplerStatus::DeviceLost);
    CHECK(nvk_pbus_intr(bar0, nullptr) == NvKeplerStatus::BadArgument);
  }
}

}  // namespace

// 15.1a: a link model where writing LTSSM_DIRECTIVE = change speed moves the link to the target of 0x08c040 bits 19:18 (when `follows`)
// and returns the directive to normal.
struct PcieLink {
  RegisterModel bar0{"bar0", nvktest::kBar0Bytes};
  FakeDriverTime time;
  bool follows = true;
  uint32_t changes = 0;
  PcieLink(uint32_t cap, uint32_t target, uint32_t speed, uint32_t lanes) {
    bar0.poke(0x08c1c0, (cap << 16) | (1u << 2));
    bar0.poke(0x0880a8, 0x00000040 | target);
    bar0.poke(0x088088, (lanes << 20) | (speed << 16));
    bar0.poke(0x08c040, 0x00000000);
    bar0.define(0x08c040).on_write([this](uint64_t value) {
      if ((value & 0xf) != 1) return;
      ++changes;
      const uint32_t code = static_cast<uint32_t>(value >> 18) & 3u;   // 0 = 8.0, 1 = 5.0, 2 = 2.5
      const uint32_t speed = code == 0 ? 3u : code == 1 ? 2u : 1u;
      if (follows) bar0.poke(0x088088, (bar0.peek(0x088088) & ~(0xfull << 16)) | (uint64_t{speed} << 16));
      bar0.poke(0x08c040, value & ~uint64_t{0xf});
    });
  }
};

void pcie_speed_change() {
  {
    // 2.5 -> 8.0 GT/s on an x16 link: one attempt, speed code 0 and width code 0 (x16), then the directive.
    PcieLink l(3, 3, 1, 16);
    l.bar0.poke(0x08c040, (2u << 18) | (7u << 20));
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Ok);
    CHECK(r.limited == NvKeplerPcieSpeed::Gen3 && r.before == NvKeplerPcieSpeed::Gen1 && r.after == NvKeplerPcieSpeed::Gen3);
    CHECK(r.attempts == 1 && l.changes == 1);
    CHECK(l.bar0.wrote_exactly({{0x08c040, 0x00000000}, {0x08c040, 0x00000001}}));
    CHECK(((l.bar0.peek(0x088088) >> 16) & 0xf) == 3);
  }
  {
    // Limited by the advertised cap (5.0) although 8.0 was asked; an x8 link keeps width code 4.
    PcieLink l(2, 3, 1, 8);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Ok && r.limited == NvKeplerPcieSpeed::Gen2);
    CHECK(l.bar0.wrote_in_order({{0x08c040, (1u << 18) | (4u << 20)}, {0x08c040, (1u << 18) | (4u << 20) | 1u}}));
  }
  {
    // Limited by the link-control target (2.5) while the link runs at 2.5 already: nothing written.
    PcieLink l(3, 1, 1, 16);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Ok && r.limited == NvKeplerPcieSpeed::Gen1);
    CHECK(l.bar0.writes().empty() && r.attempts == 0);
  }
  {
    // Lowering works the same way (8.0 -> 2.5, code 2).
    PcieLink l(3, 3, 3, 4);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen1, &r) == NvKeplerStatus::Ok && r.after == NvKeplerPcieSpeed::Gen1);
    CHECK(l.bar0.wrote_in_order({{0x08c040, (2u << 18) | (5u << 20)}}));
  }
  {
    // The link never trains to the new speed: ten attempts, then the current speed (2.5, code 2) written back and Timeout.
    PcieLink l(3, 3, 1, 16);
    l.follows = false;
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Timeout);
    CHECK(r.attempts == 10 && l.changes == 10 && r.after == NvKeplerPcieSpeed::Gen1);
    CHECK(((l.bar0.peek(0x08c040) >> 18) & 3u) == 2);
  }
  {
    // LTSSM stays active: every attempt waits its 500 ms and gives up, nothing but the final write-back is written.
    PcieLink l(3, 3, 1, 16);
    l.bar0.poke(0x08c040, 1u << 4);
    l.bar0.define(0x08c040).read_only(1u << 4);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Timeout && r.attempts == 10);
    CHECK(l.changes == 0 && l.time.now_us() >= 10ull * 500'000);
    CHECK(l.bar0.writes_to(0x08c040).size() == 1);
  }
  {
    // No speed controls (0x08c1c0 bit 2 clear): Unsupported, nothing written. Unknown speed: BadArgument. A dead device: DeviceLost.
    PcieLink l(3, 3, 1, 16);
    l.bar0.poke(0x08c1c0, 3u << 16);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::Unsupported && l.bar0.writes().empty());
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Unknown, &r) == NvKeplerStatus::BadArgument);
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, nullptr) == NvKeplerStatus::BadArgument);
    l.bar0.set_dead(true);
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::DeviceLost);
  }
  {
    // A link status speed outside the table (0): BadState, nothing written.
    PcieLink l(3, 3, 0, 16);
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::BadState && l.bar0.writes().empty());
  }
  {
    // The device falls off the bus during the change: DeviceLost, not Timeout.
    PcieLink l(3, 3, 1, 16);
    l.bar0.define(0x08c040).on_write([&l](uint64_t value) {
      if ((value & 0xf) == 1) l.bar0.set_dead(true);
    });
    NvKeplerPcieSpeedChange r;
    CHECK(nvk_pcie_set_speed(l.bar0, l.time, NvKeplerPcieSpeed::Gen3, &r) == NvKeplerStatus::DeviceLost && r.attempts == 1);
  }
}

int main() {
  pbus();
  identify();
  privring();
  pcie();
  pcie_speed_change();
  pci_tags();
  mc();
  fuses();
  privring_interrupt();
  return nvktest::report("NvKeplerBootTest");
}
