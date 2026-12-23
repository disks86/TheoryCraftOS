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

// The UVD and VCE clocks of docs/Hardware/AMD/EvergreenNorthernIslands.md 13.1 and 13.2 against register models: the discrete UPLL
// sequence (every write to CG_UPLL_FUNC_CNTL in order, the dividers checked against a search written here from the document, the
// waits, sleep, a handshake that never acknowledges, no reference, no dividers), the IGP clocks through a made-up ATOM table (both
// argument forms, the status polls, CG_SCRATCH1 after success and after each failure), and Aruba's ECCLK.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenUvdClocks.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeAmdRadeonAtom;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kCayman = 0x6718, kSumo = 0x9640, kPalm = 0x9802, kAruba = 0x9900;
constexpr uint32_t kFunc = 0x718, kFunc2 = 0x71C, kFunc3 = 0x720, kFunc4 = 0x854, kSpread = 0x79C;
constexpr uint32_t kAcks = 0xC0000000u, kCtlReq = 0x8;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The PLL acknowledges a control request while it is set (or never, with `acknowledge` false).
void upll_model(FakeAmdEvergreenGpu& gpu, bool* acknowledge) {
  gpu.mmio.define(kFunc).on_write([&gpu, acknowledge](uint64_t v) {
    const uint32_t value = static_cast<uint32_t>(v);
    gpu.mmio.poke(kFunc, (value & kCtlReq) && *acknowledge ? (value | kAcks) : (value & ~kAcks));
  });
}

// 13.1's search, from the document's words.
struct Expected {
  bool found = false;
  uint32_t fb = 0, pd_v = 0, pd_d = 0;
};
uint32_t post(uint32_t vco, uint32_t target) {
  uint32_t pd = vco / target;
  if (vco / pd > target) ++pd;
  if (pd > 5 && (pd & 1)) ++pd;
  return pd;
}
Expected search(uint32_t vclk, uint32_t dclk, uint32_t ref) {
  Expected best;
  uint64_t best_score = ~uint64_t{0};
  uint32_t start = 125000;
  if (vclk > start) start = vclk;
  if (dclk > start) start = dclk;
  for (uint32_t vco = start; vco <= 250000; vco += 100) {
    const uint64_t fb = uint64_t{vco} * 16384 / ref;
    if (fb > 0x03FFFFFF) break;
    const uint32_t pv = post(vco, vclk), pd = post(vco, dclk);
    if (pv > 128 || pd > 128) break;
    const uint64_t score = uint64_t{vclk - vco / pv} + (dclk - vco / pd);
    if (score < best_score) {
      best_score = score;
      best = {true, static_cast<uint32_t>(fb), pv, pd};
      if (score == 0) break;
    }
  }
  return best;
}

void upll_sequence() {
  for (const uint16_t device : {kCypress, kBarts, kCayman}) {
    FakeAmdEvergreenGpu gpu(chip(device));
    bool ack = true;
    upll_model(gpu, &ack);
    gpu.mmio.poke(kFunc, 0x1);                 // in reset
    gpu.mmio.poke(kFunc2, 0x7F7F);             // old dividers, sources 0
    gpu.mmio.poke(kFunc3, 0x1FFFFFF);
    gpu.mmio.poke(kFunc4, 0x20000 | 0x5);
    gpu.mmio.poke(kSpread, 0x3);
    AmdEvergreenUpll upll(gpu.hw, 2700);
    CHECK(upll.set_uvd_clocks(53300, 40000));
    CHECK(upll.last_result() == UpllResult::Ok);
    CHECK(gpu.mmio.writes_to(kFunc) == (std::vector<uint64_t>{0x5, 0x205, 0x207, 0x205, 0x204, 0x204, 0x20C, 0xC0000204, 0x205, 0x205,
                                                               0x204, 0x200, 0x200, 0x208, 0xC0000200}));
    const Expected e = search(53300, 40000, 2700);
    CHECK(e.found && upll.last_dividers().feedback == e.fb && upll.last_dividers().vclk_divider == e.pd_v &&
          upll.last_dividers().dclk_divider == e.pd_d);
    // Sources: bypass first (with the old dividers kept), then the new dividers, then the PLL.
    CHECK(gpu.mmio.writes_to(kFunc2) ==
          (std::vector<uint64_t>{0x7F7F | (1u << 20) | (1u << 25), e.pd_v | (e.pd_d << 8) | (1u << 20) | (1u << 25),
                                 e.pd_v | (e.pd_d << 8) | (2u << 20) | (2u << 25)}));
    CHECK(gpu.mmio.peek(kFunc3) == e.fb);
    CHECK(gpu.mmio.peek(kFunc4) == ((e.fb >= 307200 ? 0x20000u : 0u) | 0x5));
    CHECK(gpu.mmio.peek(kSpread) == 0x2);
    // 1 ms, two handshakes of 10 ms, 15 + 15 ms, 100 ms.
    CHECK(gpu.time.total_delay_us() == 1000 + 10000 + 15000 + 15000 + 10000 + 100000);
  }
  {
    // A large feedback divider sets ISPARE9: a 100 MHz-class reference ratio.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    bool ack = true;
    upll_model(gpu, &ack);
    AmdEvergreenUpll upll(gpu.hw, 1000);
    CHECK(upll.set_uvd_clocks(53300, 40000));
    const Expected e = search(53300, 40000, 1000);
    CHECK(e.fb >= 307200 && gpu.mmio.peek(kFunc3) == e.fb && (gpu.mmio.peek(kFunc4) & 0x20000) != 0);
  }
}

void upll_failures() {
  {
    // A clock of 0: bypass, then asleep; nothing else.
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    bool ack = true;
    upll_model(gpu, &ack);
    gpu.mmio.poke(kFunc, 0x1);
    AmdEvergreenUpll upll(gpu.hw, 2700);
    CHECK(upll.set_uvd_clocks(0, 0));
    CHECK(upll.last_result() == UpllResult::Asleep);
    CHECK(gpu.mmio.writes_to(kFunc) == (std::vector<uint64_t>{0x5, 0x7}));
    CHECK(gpu.mmio.peek(kFunc2) == ((1u << 20) | (1u << 25)) && gpu.mmio.writes_to(kFunc3).empty());
    CHECK(upll.set_uvd_clocks(53300, 0) && upll.last_result() == UpllResult::Asleep);
  }
  {
    // The handshake never acknowledges: an error after the 100 polls, with the request cleared.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    bool ack = false;
    upll_model(gpu, &ack);
    AmdEvergreenUpll upll(gpu.hw, 2700);
    CHECK(!upll.set_uvd_clocks(53300, 40000));
    CHECK(upll.last_result() == UpllResult::NoAcknowledge);
    CHECK((gpu.mmio.peek(kFunc) & kCtlReq) == 0);
    CHECK(gpu.mmio.writes_to(kFunc3).empty());     // stopped before step 5
    CHECK(gpu.time.total_delay_us() >= 1000 + 10000 + 100 * 10000);
  }
  {
    // No reference, no dividers: errors, the PLL left in bypass and awake.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    bool ack = true;
    upll_model(gpu, &ack);
    AmdEvergreenUpll none(gpu.hw, 0);
    CHECK(!none.set_uvd_clocks(53300, 40000) && none.last_result() == UpllResult::NoReference);
    AmdEvergreenUpll upll(gpu.hw, 2700);
    CHECK(!upll.set_uvd_clocks(1, 40000) && upll.last_result() == UpllResult::NoDividers);
    CHECK(search(1, 40000, 2700).found == false);
    CHECK((gpu.mmio.peek(kFunc) & 0x6) == 0x4 && gpu.mmio.writes_to(kFunc3).empty());
  }
}

// Answers ComputeMemoryEnginePLL with divider = clock / 1000 + 1 in the revision's output byte.
void divider_answer(FakeAmdRadeonAtom& atom, uint32_t byte) {
  atom.answer = [byte](uint32_t, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
    const uint32_t clock = args.get32(0) & 0xFFFFFF;
    args.put8(byte, clock / 1000 + 1);
  };
}

void atom_engine_pll() {
  {
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    divider_answer(atom, 3);
    AmdEvergreenAtomEnginePll pll(atom);
    uint32_t divider = 0;
    CHECK(pll.engine_post_divider(53300, &divider) && divider == 54);
    CHECK(atom.runs.size() == 1 && atom.runs[0].args == (std::vector<uint8_t>{0x34, 0xD0, 0x00, 0x00}));   // 53300, V4
  }
  for (const uint8_t crev : {uint8_t{2}, uint8_t{3}, uint8_t{5}}) {
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, crev);
    divider_answer(atom, 5);
    AmdEvergreenAtomEnginePll pll(atom);
    uint32_t divider = 0;
    CHECK(pll.engine_post_divider(40000, &divider) && divider == 41);
    CHECK(atom.runs.size() == 1 && atom.runs[0].args == (std::vector<uint8_t>{0x40, 0x9C, 0x00, 0x02, 0, 0, 0, 0}));   // V3
  }
  {
    // No table, an unknown revision, a failed run, a clock wider than 24 bits.
    FakeAmdRadeonAtom atom;
    AmdEvergreenAtomEnginePll pll(atom);
    uint32_t divider = 7;
    CHECK(!pll.engine_post_divider(100, &divider) && pll.last_call() == hardware::amd_radeon::AtomCall::NoTable);
    atom.table(60, 1, 1);
    CHECK(!pll.engine_post_divider(100, &divider) && pll.last_call() == hardware::amd_radeon::AtomCall::UnknownRevision);
    atom.table(60, 1, 4);
    atom.fail_run = 0;
    CHECK(!pll.engine_post_divider(100, &divider) && pll.last_call() == hardware::amd_radeon::AtomCall::Failed);
    CHECK(!pll.engine_post_divider(0x1000000, &divider) && pll.last_call() == hardware::amd_radeon::AtomCall::BadArgument);
    CHECK(divider == 7 && atom.runs.size() == 1);
  }
}

void igp_clocks() {
  for (const uint16_t device : {kPalm, kSumo, kAruba}) {
    FakeAmdEvergreenGpu gpu(chip(device));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    divider_answer(atom, 3);
    AmdEvergreenAtomEnginePll pll(atom);
    gpu.mmio.poke(0x618, 0x1FF);   // VCLK: direct control on, old divider
    gpu.mmio.poke(0x610, 0x3FF);   // DCLK
    gpu.mmio.poke(0x61C, 1);
    gpu.mmio.poke(0x614, 1);
    gpu.mmio.poke(0x820, 0x12345678);
    AmdEvergreenIgpUvdClocks clocks(gpu.hw, pll);
    CHECK(clocks.set_uvd_clocks(53300, 40000));
    CHECK(gpu.mmio.peek(0x618) == (0x80u | 54));          // bit 8 cleared, divider in 6:0, other bits kept
    CHECK(gpu.mmio.peek(0x610) == (0x280u | 41));
    CHECK(gpu.mmio.peek(0x820) == ((400u << 16) | 533u));
    // VCLK is set before DCLK.
    CHECK(gpu.mmio.wrote_in_order({{0x618, 0x80u | 54}, {0x610, 0x280u | 41}, {0x820, (400u << 16) | 533u}}));
  }
  {
    // DCLK's status never comes up: 100 polls 10 ms apart, false, and CG_SCRATCH1 records VCLK only.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    divider_answer(atom, 3);
    AmdEvergreenAtomEnginePll pll(atom);
    gpu.mmio.poke(0x61C, 1);
    gpu.mmio.poke(0x820, 0x12345678);
    AmdEvergreenIgpUvdClocks clocks(gpu.hw, pll);
    CHECK(!clocks.set_uvd_clocks(53300, 40000));
    CHECK(gpu.mmio.read_count(0x614) == 100 && gpu.time.total_delay_us() == 100 * 10000);
    CHECK(gpu.mmio.peek(0x820) == 0x12340215);
  }
  {
    // No divider for VCLK: nothing set, CG_SCRATCH1 written back unchanged.
    FakeAmdEvergreenGpu gpu(chip(kPalm));
    FakeAmdRadeonAtom atom;
    AmdEvergreenAtomEnginePll pll(atom);
    gpu.mmio.poke(0x820, 0xABCD1234);
    AmdEvergreenIgpUvdClocks clocks(gpu.hw, pll);
    CHECK(!clocks.set_uvd_clocks(53300, 40000));
    CHECK(gpu.mmio.writes_to(0x618).empty() && gpu.mmio.writes_to(0x610).empty());
    CHECK(gpu.mmio.writes_to(0x820) == (std::vector<uint64_t>{0xABCD1234}));
  }
}

void vce_clocks() {
  {
    FakeAmdEvergreenGpu gpu(chip(kAruba));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    divider_answer(atom, 3);
    AmdEvergreenAtomEnginePll pll(atom);
    gpu.mmio.poke(0x620, 0x17F);
    gpu.mmio.poke(0x624, 1);
    CHECK(set_vce_clocks(gpu.hw, pll, 12345, 80000));
    CHECK(gpu.mmio.peek(0x620) == 81u);
    CHECK(atom.runs.size() == 1);                           // only ECCLK
    CHECK(gpu.mmio.read_count(0x624) == 2);                 // before and after
  }
  {
    // The status never comes up: refused before the divider is written.
    FakeAmdEvergreenGpu gpu(chip(kAruba));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    AmdEvergreenAtomEnginePll pll(atom);
    CHECK(!set_vce_clocks(gpu.hw, pll, 0, 80000));
    CHECK(gpu.mmio.writes_to(0x620).empty() && gpu.mmio.read_count(0x624) == 100);
  }
  {
    // The status drops after the divider is written: false after the second poll.
    FakeAmdEvergreenGpu gpu(chip(kAruba));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    AmdEvergreenAtomEnginePll pll(atom);
    gpu.mmio.poke(0x624, 1);
    gpu.mmio.define(0x620).on_write([&gpu](uint64_t) { gpu.mmio.poke(0x624, 0); });
    CHECK(!set_vce_clocks(gpu.hw, pll, 0, 80000));
    CHECK(gpu.mmio.writes_to(0x620).size() == 1 && gpu.mmio.read_count(0x624) == 101);
  }
  {
    // No VCE before Aruba.
    FakeAmdEvergreenGpu gpu(chip(kCayman));
    FakeAmdRadeonAtom atom;
    atom.table(60, 1, 4);
    AmdEvergreenAtomEnginePll pll(atom);
    CHECK(!set_vce_clocks(gpu.hw, pll, 0, 80000) && atom.runs.empty() && gpu.mmio.write_count() == 0);
  }
}

// A ring whose pointers are plain variables.
class Pointers final : public hardware::amd_radeon::IAmdRadeonRingHardware {
 public:
  uint32_t rptr = 0, wptr = 0;
  uint32_t read_rptr() override { return rptr; }
  void write_wptr(uint32_t value) override { wptr = value; }
};

// 13.1: the UVD ring's packets through the unit's ring packets: the 2.2 semaphore on Evergreen, Fusion and BTC, the 3.1 form on Cayman
// and Aruba; the 2.2 fence; IB calls; VM flushes refused; nothing on the UVD ring before UVD is up.
void uvd_ring_packets() {
  using hardware::amd_radeon::RingIndex;
  namespace amd_radeon = hardware::amd_radeon;
  struct Case {
    uint16_t device;
    bool form31;
  };
  for (const Case c : {Case{kCypress, false}, Case{kSumo, false}, Case{kBarts, false}, Case{kCayman, true}, Case{kAruba, true}}) {
    const AmdEvergreenChip ch = chip(c.device);
    CHECK((uvd_packet_form(ch) == amd_radeon::UvdVersion::V3_1) == c.form31);
    std::vector<uint32_t> memory(1024, 0);
    Pointers pointers;
    amd_radeon::AmdRadeonRing ring(pointers);
    CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), amd_radeon::uvd_packet::kNop, 2));
    RingPacketConfig config;
    config.writeback_address = 0x100000;
    AmdEvergreenRingPackets packets(ch, config);
    // Not up yet: refused, nothing written.
    CHECK(!packets.emit_semaphore(ring, RingIndex::Uvd, 0x12345678, true));
    packets.emit_fence(ring, RingIndex::Uvd, 7);
    CHECK(packets.refused() == 1 && ring.wptr() == 0);
    const uint64_t fence = 0x12'3456'7008ull;
    amd_radeon::AmdRadeonUvdPackets uvd(uvd_packet_form(ch), fence);
    packets.set_uvd_packets(&uvd);
    CHECK(packets.fence_words(RingIndex::Uvd) == amd_radeon::uvd_packet::kFenceWords && packets.ib_words(RingIndex::Uvd) == 4);
    CHECK(ring.try_allocate(64) == amd_radeon::RingStatus::Ok);
    CHECK(packets.emit_semaphore(ring, RingIndex::Uvd, 0x0000'00AB'CDEF'0008ull, true));
    const uint32_t cmd = c.form31 ? 0x81u : 0x01u;
    CHECK(memory[0] == (0xEF00u >> 2) && memory[1] == ((0xABCDEF0008ull >> 3) & 0xFFFFF) && memory[2] == (0xEF04u >> 2) &&
          memory[3] == ((0xABCDEF0008ull >> 23) & 0xFFFFF) && memory[4] == (0xEF08u >> 2) && memory[5] == cmd);
    // The 2.2 fence: CONTEXT_ID = sequence, DATA0/DATA1 = the address, CMD 0, then the trap.
    packets.emit_fence(ring, RingIndex::Uvd, 0x1'0000'0042ull);
    const std::vector<uint32_t> want = {0xF6F4u >> 2, 0x42, 0xEF10u >> 2, 0x34567008, 0xEF14u >> 2, 0x12, 0xEF0Cu >> 2, 0,
                                        0xEF10u >> 2, 0, 0xEF14u >> 2, 0, 0xEF0Cu >> 2, 2};
    CHECK(std::vector<uint32_t>(memory.begin() + 6, memory.begin() + 20) == want);
    amd_radeon::IbCall call;
    call.address = 0x40001000;
    call.words = 16;
    packets.emit_ib(ring, RingIndex::Uvd, call);
    CHECK(memory[20] == (0xF684u >> 2) && memory[21] == 0x40001000 && memory[22] == (0xF688u >> 2) && memory[23] == 16);
    // No VM on UVD: an IB with a VM id and a VM flush are refused.
    const uint32_t refused = packets.refused();
    call.vm_id = 1;
    packets.emit_ib(ring, RingIndex::Uvd, call);
    packets.emit_vm_flush(ring, RingIndex::Uvd, 1, 0x100000);
    CHECK(packets.refused() == refused + 2 && ring.wptr() == 24);
  }
}

}  // namespace

int main() {
  upll_sequence();
  upll_failures();
  atom_engine_pll();
  igp_clocks();
  vce_clocks();
  uvd_ring_packets();
  if (g_failed) {
    printf("AmdEvergreenUvdClocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenUvdClocksTest: all passed\n");
  return 0;
}
