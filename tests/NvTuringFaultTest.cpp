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

// MMU faults of docs/Hardware/Nvidia/TuringAndLater.md 9.7 through NvTuringFault: the engine IDs of the TU102, GA100 and GH100 tables
// (with NVIDIA's 8 PERF / 9 IFB), the recovery per source, buffer 0's setup (SET_DEFAULT sizing, the enable order, the vectors), and
// the interrupt-time drain: VALID entries classified and cleared, an IFB fault cleared by reading 0x001718, invalid entries skipped,
// wrap-around, overflow, a dead GPU, and the GSP-only refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFault.hpp"

using namespace hardware::nv_turing;
namespace mf = hardware::nv_memfifo;
using drivertest::RegisterModel;
using Src = NvTuringFaultSource;
using A = NvTuringFaultAction;
using S = NvTuringFaultStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

bool is(const NvTuringFaultEngine& e, Src source, uint8_t instance = 0) { return e.source == source && e.instance == instance; }

void engine_ids() {
  const NvTuringChip& tu = chip(0x164);   // TU104
  CHECK(is(nv_turing_fault_engine(tu, 0x08), Src::Perf));   // NVIDIA's values, not nouveau's swapped pair
  CHECK(is(nv_turing_fault_engine(tu, 0x09), Src::Ifb));
  CHECK(is(nv_turing_fault_engine(tu, 0x0a), Src::Nvdec, 0));
  CHECK(is(nv_turing_fault_engine(tu, 0x19), Src::Nvdec, 1));
  CHECK(is(nv_turing_fault_engine(tu, 0x1a), Src::Nvdec, 2));
  CHECK(is(nv_turing_fault_engine(tu, 0x18), Src::Nvjpg, 0));
  CHECK(is(nv_turing_fault_engine(tu, 0x0f), Src::CopyEngine, 0));
  CHECK(is(nv_turing_fault_engine(tu, 0x17), Src::CopyEngine, 8));
  CHECK(is(nv_turing_fault_engine(tu, 0x2e), Src::Host, 14));
  CHECK(is(nv_turing_fault_engine(tu, 0x2f), Src::Unknown));   // TU102 stops at HOST14
  CHECK(is(nv_turing_fault_engine(tu, 0x40), Src::Graphics));
  CHECK(is(nv_turing_fault_engine(tu, 0x82), Src::Bar1, 2));
  CHECK(is(nv_turing_fault_engine(tu, 0xbf), Src::Bar1, 63));   // TU102 dev_fault.h: BAR1_FN0-63 at 0x80-0xbf
  CHECK(is(nv_turing_fault_engine(tu, 0xc0), Src::Bar2));
  CHECK(is(nv_turing_fault_engine(tu, 0xff), Src::Bar2, 63));   // BAR2_FN0-63 at 0xc0-0xff
  CHECK(is(nv_turing_fault_engine(tu, 0x41), Src::Unknown));    // between GRAPHICS and BAR1
  CHECK(is(nv_turing_fault_engine(tu, 0x1f), Src::Physical));
  CHECK(is(nv_turing_fault_engine(tu, 0x04), Src::Unknown));   // FLA arrives with GA100
  CHECK(is(nv_turing_fault_engine(tu, 0x00), Src::Unknown));

  for (uint16_t c : {0x170, 0x172, 0x194}) {   // GA100, GA102, AD102: the GA100 table
    const NvTuringChip& ga = chip(c);
    CHECK(is(nv_turing_fault_engine(ga, 0x0a), Src::Ofa));
    CHECK(is(nv_turing_fault_engine(ga, 0x19), Src::Nvdec, 0));
    CHECK(is(nv_turing_fault_engine(ga, 0x1d), Src::Nvdec, 4));
    CHECK(is(nv_turing_fault_engine(ga, 0x1e), Src::Nvjpg));
    CHECK(is(nv_turing_fault_engine(ga, 0x04), Src::Fla));
    CHECK(is(nv_turing_fault_engine(ga, 0x18), Src::CopyEngine, 9));
    CHECK(is(nv_turing_fault_engine(ga, 0x3f), Src::Host, 31));
    CHECK(is(nv_turing_fault_engine(ga, 0xbf), Src::Bar1, 63));
    CHECK(is(nv_turing_fault_engine(ga, 0xff), Src::Bar2, 63));
  }
  const NvTuringChip& gh = chip(0x180);
  CHECK(is(nv_turing_fault_engine(gh, 0x180), Src::Graphics));
  CHECK(is(nv_turing_fault_engine(gh, 0x100), Src::Bar1));
  CHECK(is(nv_turing_fault_engine(gh, 0x140), Src::Bar2));
  CHECK(is(nv_turing_fault_engine(gh, 0x37), Src::Ifb));
  CHECK(is(nv_turing_fault_engine(gh, 0x38), Src::Physical));
  CHECK(is(nv_turing_fault_engine(gh, 0x06), Src::Sec));
  CHECK(is(nv_turing_fault_engine(gh, 0x0a), Src::Perf));
  CHECK(is(nv_turing_fault_engine(gh, 0x40), Src::Host));
  CHECK(is(nv_turing_fault_engine(gh, 0x6c), Src::Host, 44));
  CHECK(is(nv_turing_fault_engine(gh, 0x40 | 0x200), Src::Host));   // bits above 8:0 are not part of the ID
  CHECK(is(nv_turing_fault_engine(chip(0x1b2), 0x80), Src::Unknown));   // Blackwell: no table

  CHECK(nv_turing_fault_action({Src::Bar1, 3}) == A::RebindBar1);
  CHECK(nv_turing_fault_action({Src::Bar2, 0}) == A::RebindBar2);
  CHECK(nv_turing_fault_action({Src::Ifb, 0}) == A::ReadIfb);
  CHECK(nv_turing_fault_action({Src::Graphics, 0}) == A::RecoverChannel);
  CHECK(nv_turing_fault_action({Src::Unknown, 0}) == A::RecoverChannel);
  CHECK(strcmp(nv_turing_fault_source_name(Src::Ifb), "IFB") == 0);
}

// Buffer 0 of a TU102+ GPU: SIZE answers SET_DEFAULT with a count of 4.
constexpr uint32_t kLo = 0xb83000, kHi = 0xb83004, kGet = 0xb83008, kPut = 0xb8300c, kSize = 0xb83010;

void model(RegisterModel& bar0, uint32_t chipset) {
  bar0.define(0).reset_value(uint64_t{chipset} << 20).read_only();
  bar0.define(kSize).on_write([&bar0](uint64_t v) {
    if (v & 0x40000000u) bar0.poke(kSize, (v & 0x80000000u) | 4);
  });
  bar0.define(0x100ee0).reset_value(0x0000012a);
  bar0.define(0x100ee4).reset_value(0x01290000);
  bar0.define(0x100ee8).reset_value(0x01280000);
}

struct Collect final : INvTuringFaultSink {
  std::vector<NvTuringFault> faults;
  void fault(const NvTuringFault& f) override { faults.push_back(f); }
};

void put_entry(std::vector<uint8_t>& memory, uint32_t index, uint32_t engine, uint64_t instance, uint64_t address, bool valid) {
  uint8_t* e = memory.data() + 32u * index;
  auto put = [e](uint32_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) e[at + i] = static_cast<uint8_t>(v >> (8 * i));
  };
  put(0x00, static_cast<uint32_t>(instance) & 0xfffff000u);
  put(0x04, static_cast<uint32_t>(instance >> 32));
  put(0x08, static_cast<uint32_t>(address) & 0xfffff000u);
  put(0x0c, static_cast<uint32_t>(address >> 32));
  put(0x18, engine);
  put(0x1c, (valid ? 0x80000000u : 0) | (1u << 20) | (1u << 16) | 0x6);   // HUB, virtual write, RO_VIOLATION
}

uint32_t valid_bit(const std::vector<uint8_t>& memory, uint32_t index) { return memory[32u * index + 0x1f] >> 7; }

void buffer() {
  RegisterModel bar0("bar0", 0x1000000);
  model(bar0, 0x164);
  NvTuringFaultBuffer fb;
  uint32_t entries = 0;
  uint64_t bytes = 0;
  CHECK(fb.size(chip(0x164), bar0, &entries, &bytes) == S::Ok && entries == 4 && bytes == 128);
  std::vector<uint8_t> memory(bytes, 0);
  bar0.clear_log();
  CHECK(fb.enable(chip(0x164), bar0, ByteView(memory.data(), memory.size()), entries, 0x0000001234567000ull) == S::Ok);
  // Steps 2-4: SIZE to SET_DEFAULT with ENABLE clear, HI, LO, SIZE with ENABLE.
  CHECK(bar0.wrote_in_order({{kSize, 0x40000004u}, {kHi, 0x12}, {kLo, 0x34567000u}, {kSize, 0x80000004u}}));
  CHECK(fb.enabled() && fb.vector() == 0x129 && fb.info_vector() == 0x12a);   // step 5

  // Three entries: a graphics fault, an IFB fault, an entry not yet VALID; then wrap-around.
  put_entry(memory, 0, 0x40, 0x0000000080001000ull, 0x0000004000123000ull, true);
  put_entry(memory, 1, 0x09, 0x2000, 0x5000, true);
  put_entry(memory, 2, 0x80, 0x3000, 0x6000, false);
  bar0.poke(kGet, 0);
  bar0.poke(kPut, 3);
  Collect sink;
  mf::NvMemFifoFaultBufferReport report;
  CHECK(fb.process(bar0, sink, &report) == S::Ok);
  CHECK(report.processed == 2 && report.skipped == 1 && !report.overflow);
  CHECK(sink.faults.size() == 2);
  if (sink.faults.size() == 2) {
    const NvTuringFault& g = sink.faults[0];
    CHECK(is(g.engine, Src::Graphics) && g.action == A::RecoverChannel && g.entry.instance == 0x80001000ull &&
          g.entry.address == 0x4000123000ull && g.entry.reason == 6 && g.entry.hub);
    CHECK(is(sink.faults[1].engine, Src::Ifb) && sink.faults[1].action == A::ReadIfb);
  }
  CHECK(bar0.read_count(kNvTuringIfbFaultClear) == 1);
  CHECK(valid_bit(memory, 0) == 0 && valid_bit(memory, 1) == 0);   // consumed entries no longer look ready
  CHECK(bar0.peek(kGet) == 3);

  // GET 3 to PUT 1 wraps; the BAR1 fault asks for a rebind; overflow is cleared after the entries.
  put_entry(memory, 3, 0x80, 0x4000, 0x7000, true);
  put_entry(memory, 0, 0xc0, 0x5000, 0x8000, true);
  bar0.poke(kPut, 0x80000001u);
  sink.faults.clear();
  bar0.clear_log();
  CHECK(fb.process(bar0, sink, &report) == S::Ok && report.processed == 2 && report.overflow);
  CHECK(sink.faults.size() == 2 && sink.faults[0].action == A::RebindBar1 && sink.faults[1].action == A::RebindBar2);
  CHECK(bar0.wrote_in_order({{kGet, 0}, {kGet, 1}, {kGet, 0x80000001u}}));
  CHECK(bar0.read_count(kNvTuringIfbFaultClear) == 0);   // no IFB fault in this pass (the log was cleared)

  // A dead GPU.
  bar0.set_dead(true);
  CHECK(fb.process(bar0, sink, nullptr) == S::Dead);
  bar0.set_dead(false);
  CHECK(fb.disable(bar0) == S::Ok && (bar0.peek(kSize) & 0x80000000u) == 0 && !fb.enabled());
  CHECK(fb.disable(bar0) == S::BadArgument);
  CHECK(fb.process(bar0, sink, nullptr) == S::BadArgument);

  // Refusals: a short view, a misaligned address, a GSP-only chip, a dead GPU while sizing.
  NvTuringFaultBuffer other;
  CHECK(other.enable(chip(0x164), bar0, ByteView(memory.data(), 64), 4, 0x1000) == S::BadArgument);
  CHECK(other.enable(chip(0x164), bar0, ByteView(memory.data(), memory.size()), 4, 0x1800) == S::BadArgument);
  CHECK(other.enable(chip(0x194), bar0, ByteView(memory.data(), memory.size()), 4, 0x1000) == S::Unsupported);
  CHECK(other.size(chip(0x170), bar0, &entries, &bytes) == S::Unsupported && entries == 0 && bytes == 0);
  bar0.set_dead(true);
  CHECK(other.size(chip(0x164), bar0, &entries, &bytes) == S::Dead);
  bar0.set_dead(false);
}

void ga102() {
  // The GA102 table decodes NVDEC0 at 0x19 through the same path.
  RegisterModel bar0("bar0", 0x1000000);
  model(bar0, 0x172);
  NvTuringFaultBuffer fb;
  uint32_t entries = 0;
  uint64_t bytes = 0;
  CHECK(fb.size(chip(0x172), bar0, &entries, &bytes) == S::Ok);
  std::vector<uint8_t> memory(bytes, 0);
  CHECK(fb.enable(chip(0x172), bar0, ByteView(memory.data(), memory.size()), entries, 0x10000) == S::Ok);
  put_entry(memory, 0, 0x19, 0x1000, 0x2000, true);
  put_entry(memory, 1, 0x0a, 0x1000, 0x2000, true);
  bar0.poke(kPut, 2);
  Collect sink;
  CHECK(fb.process(bar0, sink, nullptr) == S::Ok && sink.faults.size() == 2);
  if (sink.faults.size() == 2) {
    CHECK(is(sink.faults[0].engine, Src::Nvdec, 0) && is(sink.faults[1].engine, Src::Ofa, 0));
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  engine_ids();
  buffer();
  ga102();
  return nvturingtest::report("NvTuringFaultTest");
}
