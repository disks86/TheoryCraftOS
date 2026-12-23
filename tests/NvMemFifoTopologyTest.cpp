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

// PTOP device information (docs/Hardware/Nvidia/MemoryAndFifo.md 5.10): GK104-TU10x DATA / ENUM / TYPE chains and GA100+ positional
// records built by hand from the field tables, every prefix (truncation) and every single-bit flip of those tables, the engine limit,
// and reading the tables from a register model (an all-ones GA100 count is refused).
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"

using namespace hardware::nv_memfifo;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;
constexpr uint32_t C = 0x80000000u;

ArrayView<const uint32_t> view(const std::vector<uint32_t>& w) { return ArrayView<const uint32_t>(w.data(), w.size()); }

// GR: DATA (fault 0x10, MMIO 0x400000), ENUM (engine 0, runlist 0, interrupt 12, reset 12), TYPE 0. An invalid word alone. CE0: DATA
// (fault 0x15, MMIO 0x104000), ENUM (engine 1, runlist 1 only), TYPE 1. NVENC1: DATA without fault id (instance 1), TYPE 0xf. A record of
// an unknown type 0x30.
const std::vector<uint32_t> kGk104 = {
    C | 0x00400085u, C | 0x0006183eu, 0x00000003u,
    0x00000000u,
    C | 0x001040adu, C | 0x04200032u, 0x00000007u,
    C | 0x041c2001u, 0x0000003fu,
    0x000000c3u,
};

void gk104() {
  const NvMemFifoChip chip = nvmftest::chip(0xe4);
  NvMemFifoTopology t;
  CHECK(nvmf_ptop_decode(chip, view(kGk104), &t));
  CHECK(t.count == 4 && !t.truncated);
  const NvMemFifoEngine& gr = t.engines[0];
  CHECK(gr.has_type && gr.type == kNvmfEngineGr && gr.recognized && gr.instance == 0);
  CHECK(gr.has_fault_id && gr.fault_id == 0x10 && gr.mmio_base == 0x400000);
  CHECK(gr.has_engine_id && gr.engine_id == 0 && gr.has_runlist && gr.runlist == 0);
  CHECK(gr.has_interrupt && gr.interrupt == 12 && gr.has_reset && gr.reset == 12);
  const NvMemFifoEngine& ce = t.engines[1];
  CHECK(ce.type == kNvmfEngineCe0 && ce.fault_id == 0x15 && ce.mmio_base == 0x104000 && ce.engine_id == 1 && ce.runlist == 1);
  CHECK(!ce.has_interrupt && !ce.has_reset);
  const NvMemFifoEngine& enc = t.engines[2];
  CHECK(enc.type == kNvmfEngineNvenc1 && enc.instance == 1 && !enc.has_fault_id && enc.mmio_base == 0x1c2000 && !enc.has_runlist);
  CHECK(t.engines[3].has_type && t.engines[3].type == 0x30 && !t.engines[3].recognized);
  CHECK(nvmf_ptop_find(t, kNvmfEngineCe0, 0) == &t.engines[1]);
  CHECK(nvmf_ptop_find(t, kNvmfEngineNvenc1, 0) == nullptr);
  CHECK(nvmf_ptop_find(t, kNvmfEngineNvenc1, 1) == &t.engines[2]);

  // Names per generation: GA100's list is the ten nouveau types only.
  CHECK(nvmf_engine_type_name(chip, kNvmfEngineMsenc) != nullptr);
  CHECK(nvmf_engine_type_name(chip, kNvmfEngineOfa) == nullptr);
  CHECK(nvmf_engine_type_name(nvmftest::chip(0x172), kNvmfEngineMsenc) == nullptr);
  CHECK(nvmf_engine_type_name(nvmftest::chip(0x172), kNvmfEngineFla) != nullptr);
  CHECK(nvmf_engine_type_name(nvmftest::chip(0xc0), kNvmfEngineGr) == nullptr);   // no PTOP on Fermi
}

// GR (fault 0x40, MMIO 0x400000, reset 3, runlist block 0x02c000 engine 0); a zero word; CE instance 2 (fault 0xf, MMIO 0x104000, reset 8,
// block 0x02c400 engine 1) with a fourth word that is ignored; an MSENC record (not a GA100 type).
const std::vector<uint32_t> kGa100 = {
    C | 0x00000040u, C | 0x00400003u, 0x0002c000u,
    0x00000000u,
    C | 0x1302000fu, C | 0x00104008u, C | 0x0002c401u, 0x12345678u,
    C | 0x0b000001u, C | 0x00000000u, 0x00000000u,
};

void ga100() {
  const NvMemFifoChip chip = nvmftest::chip(0x172);
  NvMemFifoTopology t;
  CHECK(nvmf_ptop_decode(chip, view(kGa100), &t));
  CHECK(t.count == 3);
  const NvMemFifoEngine& gr = t.engines[0];
  CHECK(gr.type == kNvmfEngineGr && gr.recognized && gr.fault_id == 0x40 && gr.mmio_base == 0x400000 && gr.reset == 3);
  CHECK(gr.runlist_block == 0x2c000 && gr.engine_id == 0 && !gr.has_runlist && !gr.has_interrupt);
  const NvMemFifoEngine& ce = t.engines[1];
  CHECK(ce.type == kNvmfEngineCe && ce.instance == 2 && ce.fault_id == 0xf && ce.mmio_base == 0x104000 && ce.reset == 8);
  CHECK(ce.runlist_block == 0x2c400 && ce.engine_id == 1);
  CHECK(t.engines[2].type == kNvmfEngineMsenc && !t.engines[2].recognized && t.engines[2].runlist_block == 0);
}

void truncation_and_flips() {
  for (const uint16_t c : {0xe4, 0x172}) {
    const NvMemFifoChip chip = nvmftest::chip(c);
    const std::vector<uint32_t>& table = c == 0xe4 ? kGk104 : kGa100;
    for (uint64_t n = 0; n <= table.size(); ++n) {
      std::vector<uint32_t> prefix(table.begin(), table.begin() + static_cast<long>(n));
      NvMemFifoTopology t;
      const bool ok = nvmf_ptop_decode(chip, view(prefix), &t);
      const bool open = n > 0 && (prefix[n - 1] & C);
      CHECK(ok == !open && t.truncated == open && t.count <= 4);
    }
    for (uint64_t i = 0; i < table.size(); ++i) {
      for (uint32_t bit = 0; bit < 32; ++bit) {
        std::vector<uint32_t> flipped = table;
        flipped[i] ^= 1u << bit;
        NvMemFifoTopology t;
        const bool ok = nvmf_ptop_decode(chip, view(flipped), &t);
        CHECK(t.count <= table.size());
        CHECK(ok == !t.truncated);
        for (uint32_t e = 0; e < t.count; ++e) CHECK((t.engines[e].mmio_base & 0xff000fffu) == 0 && (t.engines[e].runlist_block & 0x3ffu) == 0);
      }
    }
  }
  // More records than the list holds.
  std::vector<uint32_t> many(kNvmfPtopMaxEngines + 1, 0x00000003u);
  NvMemFifoTopology t;
  CHECK(!nvmf_ptop_decode(nvmftest::chip(0xe4), view(many), &t));
  CHECK(t.count == kNvmfPtopMaxEngines && !t.truncated);
  // Chips without PTOP.
  CHECK(!nvmf_ptop_decode(nvmftest::chip(0xc0), view(kGk104), &t) && t.count == 0);
  CHECK(!nvmf_ptop_decode(nvmftest::chip(0x180), view(kGa100), &t) && t.count == 0);
}

void read() {
  {
    RegisterModel bar0("bar0", kBar0);
    for (uint64_t i = 0; i < kGk104.size(); ++i) bar0.poke(0x022700 + 4 * i, kGk104[i]);
    NvMemFifoTopology t;
    CHECK(nvmf_ptop_read(nvmftest::chip(0x164), bar0, &t) && t.count == 4);
    CHECK(bar0.read_count(0x022700 + 4 * 63) == 1 && bar0.read_count(0x022800) == 0 && bar0.write_count() == 0);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x0224fc, static_cast<uint32_t>(kGa100.size()) << 20 | 0xfffff);
    for (uint64_t i = 0; i < kGa100.size(); ++i) bar0.poke(0x022800 + 4 * i, kGa100[i]);
    bar0.poke(0x022800 + 4 * kGa100.size(), 0x00000040u);   // beyond the count: not read
    NvMemFifoTopology t;
    CHECK(nvmf_ptop_read(nvmftest::chip(0x194), bar0, &t) && t.count == 3);
    CHECK(bar0.read_count(0x022800 + 4 * kGa100.size()) == 0);
  }
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  NvMemFifoTopology t;
  CHECK(!nvmf_ptop_read(nvmftest::chip(0x172), dead, &t) && t.count == 0);
}

}  // namespace

int main() {
  gk104();
  ga100();
  truncation_and_flips();
  read();
  return nvmftest::report("NvMemFifoTopologyTest");
}
