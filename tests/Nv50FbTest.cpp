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

// PFB start-up against docs/Hardware/Nvidia/NV50Tesla.md 7.2 and 9.1: the trap enable value per chip, the flush page, the discrete VRAM
// decode (size, type, partitions, ranks, row block, the predicted size and the warning when it differs), the IGP stolen range with the
// three NISO pollers, and every refusal: a mismatched chip description, a misaligned or too high flush page, a dead device, registers
// that describe no memory, a stolen range too small for the reservations.
#include <vector>
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fb.hpp"

using namespace hardware::nv_nv50;
namespace mf = hardware::nv_memfifo;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kMiB = 0x100000, kKiB = 0x400;

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip c;
  if (!mf::nvmf_describe_chip(chipset, &c)) ++nv50test::g_failed;
  return c;
}

void discrete_board(RegisterModel& bar0) {
  bar0.poke(0x10020c, 0x20000000);   // 512 MiB
  bar0.poke(0x100714, 2);            // GDDR3
  bar0.poke(0x001540, 0x00030000);   // two partitions
  bar0.poke(0x100200, 0);            // one rank
  // 9 column bits, row bits 8 + 4, 4 banks
  bar0.poke(0x100204, (0u << 24) | (4u << 20) | (4u << 16) | (9u << 12));
  bar0.poke(0x100250, 1);
}

uint32_t trap_value(uint16_t chipset) {
  if (chipset == 0x50) return 0x000707ff;
  if (chipset == 0xaf) return 0x089d1fff;
  if (chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8) return 0x000d0fff;
  return 0x001d07ff;
}

void every_chip() {
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip chip = nv50test::chip(chipset);
    RegisterModel bar0("bar0", 0x1000000);
    if (chip.integrated) {
      bar0.poke(0x100e10, 0x80000);   // 0x8000_0000
      bar0.poke(0x100e14, 0x10000);   // 256 MiB
    } else {
      discrete_board(bar0);
    }
    Nv50FbState state;
    CHECK(nv50_fb_init(chip, memfifo(chipset), bar0, 0x1234500, &state) == Nv50FbStatus::Ok);
    const std::vector<RegisterModel::Write> w = bar0.writes();
    CHECK(w.size() >= 2 && w[0].offset == 0x100c90 && w[0].value == trap_value(chipset));
    CHECK(w.size() >= 2 && w[1].offset == 0x100c08 && w[1].value == 0x12345);
    if (chip.integrated) {
      CHECK(state.vram.stolen_base == 0x80000000ull && state.vram.size == 256 * kMiB);
      CHECK(state.vram.poller_base == 256 * kMiB - kMiB - 4 * kKiB);
      CHECK(bar0.wrote_exactly({{0x100c90, trap_value(chipset)},
                                {0x100c08, 0x12345},
                                {0x100c18, 0x807f},
                                {0x100c14, 0x1},
                                {0x100c1c, 0x807e},
                                {0x100c14, 0x3},
                                {0x100c24, 0x807d},
                                {0x100c14, 0x10003}}));
      CHECK(!state.geometry_mismatch);
    } else {
      CHECK(w.size() == 2);
      CHECK(state.vram.size == 512 * kMiB && state.vram.partitions == 2 && state.vram.ranks == 1);
      const uint64_t rowsize = 2 * 4 * 512 * 8;   // partitions x banks x 2^colbits x 8
      CHECK(state.vram.rblock == rowsize * 3);
      CHECK(state.vram.predicted_size == rowsize << 12);
      CHECK(state.geometry_mismatch == (state.vram.predicted_size != 512 * kMiB));
      CHECK(state.vram.heap_count == 1 && state.vram.heaps[0].start == 256 * kKiB && state.vram.heaps[0].end() == 512 * kMiB - kMiB);
    }
    CHECK(bar0.violations().empty());
  }
}

void geometry() {
  // Two ranks of 13-bit rows over two partitions, eight banks, ten column bits: 2 x 8 x 1024 x 8 x 2^13 x 2 = 2 GiB predicted.
  RegisterModel bar0("bar0", 0x1000000);
  discrete_board(bar0);
  bar0.poke(0x100200, 4);
  bar0.poke(0x100204, (1u << 24) | (5u << 20) | (5u << 16) | (10u << 12));
  bar0.poke(0x10020c, 0x80000000);   // 2 GiB reported
  Nv50FbState state;
  CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1000, &state) == Nv50FbStatus::Ok);
  CHECK(state.vram.ranks == 2 && state.vram.predicted_size == 2048 * kMiB && !state.geometry_mismatch);
  bar0.poke(0x10020c, 0x40000000);   // 1 GiB reported: nvkm only warns
  CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1000, &state) == Nv50FbStatus::Ok);
  CHECK(state.geometry_mismatch && state.vram.size == 1024 * kMiB);
  bar0.poke(0x10020c, 0x80000002);   // bits 7:0 are address bits 39:32
  CHECK(nv50_fb_init(nv50test::chip(0xa3), memfifo(0xa3), bar0, 0x1000, &state) == Nv50FbStatus::Ok);
  CHECK(state.vram.size == 0x280000000ull);
}

void refusals() {
  Nv50FbState state;
  {   // Chip and description disagree, or a chip outside the family: nothing is written.
    RegisterModel bar0("bar0", 0x1000000);
    discrete_board(bar0);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x84), bar0, 0x1000, &state) == Nv50FbStatus::BadArgument);
    CHECK(nv50_fb_init(Nv50Chip{}, memfifo(0x84), bar0, 0x1000, &state) == Nv50FbStatus::BadArgument);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0xc0), bar0, 0x1000, &state) == Nv50FbStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {   // The flush page must be 256-byte aligned and below 2^40.
    RegisterModel bar0("bar0", 0x1000000);
    discrete_board(bar0);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1080, &state) == Nv50FbStatus::BadArgument);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, uint64_t{1} << 40, &state) == Nv50FbStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {   // A dead device.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1000, &state) == Nv50FbStatus::NoDevice);
  }
  {   // No partition, or less memory than the two reservations.
    RegisterModel bar0("bar0", 0x1000000);
    discrete_board(bar0);
    bar0.poke(0x001540, 0);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1000, &state) == Nv50FbStatus::BadVram);
    bar0.poke(0x001540, 0x10000);
    bar0.poke(0x10020c, 0x00100000);
    CHECK(nv50_fb_init(nv50test::chip(0x94), memfifo(0x94), bar0, 0x1000, &state) == Nv50FbStatus::BadVram);
  }
  {   // An IGP whose stolen range is too small: no poller is written.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.poke(0x100e10, 0x80000);
    bar0.poke(0x100e14, 0x100);   // 1 MiB
    CHECK(nv50_fb_init(nv50test::chip(0xaa), memfifo(0xaa), bar0, 0x1000, &state) == Nv50FbStatus::BadVram);
    CHECK(bar0.writes_to(0x100c14).empty());
  }
  CHECK(nv50_fb_status_name(Nv50FbStatus::NoPollers)[0] != 0);
}

}  // namespace

int main() {
  every_chip();
  geometry();
  refusals();
  return nv50test::report("Nv50FbTest");
}
