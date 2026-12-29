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

// Host test of compute dispatch on GFX6 / GFX7 (docs/Hardware/AMD/SouthernSeaIslands.md section 11.5, the COMPUTE_* registers of the
// StateRegisters companion, GcnShaderIsa.md 11.7 and section 16):
//   - the encoder word by word against packets written here from the document (SET_SH_REG of 10.1, DISPATCH_DIRECT / DISPATCH_INDIRECT
//     of 11.5, SET_BASE of 11.4), every refusal, and every buffer size (nothing partial is written);
//   - AmdSiEngines::dispatch() on the board model (Hainan: CP rings 0 to 2; Bonaire: the graphics ring and both MEC queues): the board's CP
//     and MEC record the SH state and the dispatch each saw, the fence arrives through the IH (EOP on the CP, RELEASE_MEM on the MEC);
//     several threads dispatching on one ring; a stalled CP filling the ring (RingFull, nothing taken), then draining.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeAmdSiBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDispatch.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;

// 10.1 type-3 header, written from the table.
uint32_t hdr(uint32_t opcode, uint32_t body, bool compute = false) { return 0xC0000000u | (body - 1) << 16 | opcode << 8 | (compute ? 2u : 0u); }
// SET_SH_REG (0x76): index from 0xB000, then the values.
void sh(Words& w, uint32_t offset, std::initializer_list<uint32_t> values) {
  w.push_back(hdr(0x76, static_cast<uint32_t>(values.size()) + 1));
  w.push_back((offset - 0xB000) / 4);
  for (uint32_t v : values) w.push_back(v);
}

struct Buffer {
  std::vector<uint32_t> words;
  explicit Buffer(uint32_t n) : words(n, 0xDEADDEADu) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words.data(), words.size()); }
};
Words got(const AmdSiPm4Writer& w) { return Words(w.written().begin(), w.written().end()); }
bool same(const Words& a, const Words& b) {
  if (a == b) return true;
  printf("  got     :");
  for (uint32_t v : a) printf(" %08X", v);
  printf("\n  expected:");
  for (uint32_t v : b) printf(" %08X", v);
  printf("\n");
  return false;
}

ComputeProgram sample_program() {
  ComputeProgram p;
  p.code_address = 0x12'3456'7800ull;   // below 2^40: LO = 0x12345678, HI = 0
  p.rsrc1 = 0x002C0041;
  p.rsrc2 = 2u << 1 | 1u << 7;          // two user SGPRs, TGID_X
  p.user_data[0] = 0xAAAA0000;
  p.user_data[1] = 0xBBBB0001;
  p.user_data_count = 2;
  p.resource_limits = 0x00000010;
  p.tmpring_size = 0x00004005;
  return p;
}

void test_encoder() {
  // The program and grid registers (GFX6, CP ring 0).
  {
    Buffer b(128);
    AmdSiPm4Writer w(Generation::Gfx6, b.view());
    ComputeProgram p = sample_program();
    ComputeGrid g;
    g.groups[0] = 10, g.groups[1] = 2, g.groups[2] = 1;
    g.start[0] = 1;
    g.block[0] = 64, g.block[1] = 2;
    CHECK(write_compute_state(w, Chip::Tahiti, p, g, DispatchRing::CpRing, false) == DispatchStatus::Ok);
    CHECK(write_dispatch_direct(w, g) == DispatchStatus::Ok);
    Words want;
    sh(want, 0xB830, {0x12345678, 0x00});
    sh(want, 0xB848, {0x002C0041, 2u << 1 | 1u << 7});
    sh(want, 0xB854, {0x10});
    sh(want, 0xB860, {0x4005});
    sh(want, 0xB900, {0xAAAA0000, 0xBBBB0001});
    sh(want, 0xB810, {1, 0, 0, 64 | 64u << 16, 2 | 2u << 16, 1 | 1u << 16});
    want.insert(want.end(), {hdr(0x15, 4, true), 10, 2, 1, 1});
    CHECK(same(got(w), want));
  }
  // GFX7: 48-bit code address, partial groups, caller initiator bits, no user data.
  {
    Buffer b(128);
    AmdSiPm4Writer w(Generation::Gfx7, b.view());
    ComputeProgram p = sample_program();
    p.code_address = 0xAB00'0001'0000ull;   // HI 0xAB, LO 0x100
    p.rsrc2 = 0;
    p.user_data_count = 0;
    ComputeGrid g;
    g.groups[0] = 3;
    g.block[0] = 256;
    g.last_block[0] = 17;
    g.initiator = kDispatchForceStartAt000 | kDispatchOrderMode;
    CHECK(write_compute_state(w, Chip::Hawaii, p, g, DispatchRing::ComputeQueue, true) == DispatchStatus::Ok);
    CHECK(write_dispatch_direct(w, g) == DispatchStatus::Ok);
    Words want;
    sh(want, 0xB830, {0x00000100, 0xAB});
    sh(want, 0xB848, {0x002C0041, 0});
    sh(want, 0xB854, {0x10});
    sh(want, 0xB860, {0x4005});
    sh(want, 0xB810, {0, 0, 0, 256 | 17u << 16, 1 | 1u << 16, 1 | 1u << 16});
    want.insert(want.end(), {hdr(0x15, 4, true), 3, 1, 1, 1 | 2 | 4 | 64});
    CHECK(same(got(w), want));
  }
  // Indirect: SET_BASE 1 then (offset, initiator) on a CP ring; (low, high, initiator) on a GFX7 queue.
  {
    Buffer b(32);
    AmdSiPm4Writer w(Generation::Gfx6, b.view());
    ComputeGrid g;
    CHECK(write_dispatch_indirect(w, g, DispatchRing::CpRing, 0x80'1234'5674ull) == DispatchStatus::Ok);
    CHECK(same(got(w), Words{hdr(0x11, 3), 1, 0x12345674, 0x80, hdr(0x16, 2, true), 0, 1}));
    AmdSiPm4Writer w7(Generation::Gfx7, b.view());
    CHECK(write_dispatch_indirect(w7, g, DispatchRing::ComputeQueue, 0x1'0000'0020ull) == DispatchStatus::Ok);
    CHECK(same(got(w7), Words{hdr(0x16, 3, true), 0x20, 1, 1}));
  }
  // The preamble: CU masks per SE (SH0 low half, SH1 high half; 0 for engines the chip lacks) and the border-colour base.
  {
    GfxConfig c;
    c.active_cus[0][0] = 0xFF, c.active_cus[0][1] = 0x7F;
    c.active_cus[1][0] = 0x3F, c.active_cus[1][1] = 0xFF;
    c.active_cus[2][0] = 0xFFF;   // Tahiti has two engines: ignored
    CHECK_EQ(static_thread_mgmt(c, 0), 0x007F00FF);
    CHECK_EQ(static_thread_mgmt(c, 4), 0);
    Buffer b(32);
    AmdSiPm4Writer w(Generation::Gfx6, b.view());
    CHECK(write_compute_preamble(w, Chip::Tahiti, c, 0x55'0000'1200ull) == DispatchStatus::Ok);
    Words want;
    sh(want, 0xB858, {0x007F00FF, 0x00FF003F});
    want.insert(want.end(), {hdr(0x68, 2), (0x950C - 0x8000) / 4, 0x55000012});
    CHECK(same(got(w), want));
    AmdSiPm4Writer w7(Generation::Gfx7, b.view());
    c.active_cus[2][1] = 0x1;
    CHECK(write_compute_preamble(w7, Chip::Hawaii, c, 0x1234'0000'0100ull) == DispatchStatus::Ok);
    want.clear();
    sh(want, 0xB858, {0x007F00FF, 0x00FF003F});
    sh(want, 0xB864, {0x00010FFF, 0});
    want.insert(want.end(), {hdr(0x79, 3), (0x30E00 - 0x30000) / 4, 0x34000001, 0x12});
    CHECK(same(got(w7), want));
    // Kabini has one engine: SE1 to SE3 are 0.
    AmdSiPm4Writer wb(Generation::Gfx7, b.view());
    CHECK(write_compute_preamble(wb, Chip::Kabini, c, 0) == DispatchStatus::Ok);
    CHECK_EQ(got(wb)[3], 0u);
    CHECK_EQ(got(wb)[6], 0u);
    CHECK_EQ(got(wb)[7], 0u);
    // Refused: unaligned or too wide base, a chip of the other generation.
    CHECK(write_compute_preamble(w, Chip::Tahiti, c, 0x80) == DispatchStatus::BadProgram);
    CHECK(write_compute_preamble(w, Chip::Tahiti, c, 1ull << 40) == DispatchStatus::BadProgram);
    CHECK(write_compute_preamble(w, Chip::Bonaire, c, 0) == DispatchStatus::BadProgram);
  }
}

void test_refusals() {
  const ComputeProgram good = sample_program();
  auto state = [](Generation gen, Chip chip, const ComputeProgram& p, const ComputeGrid& g, DispatchRing ring, bool async) {
    Buffer b(128);
    AmdSiPm4Writer w(gen, b.view());
    const DispatchStatus s = write_compute_state(w, chip, p, g, ring, async);
    if (s != DispatchStatus::Ok) CHECK_EQ(w.position(), 0);   // nothing written
    CHECK(w.ok());
    return s;
  };
  ComputeGrid g;
  CHECK(state(Generation::Gfx6, Chip::Tahiti, good, g, DispatchRing::CpRing, false) == DispatchStatus::Ok);
  ComputeProgram p = good;
  p.code_address += 0x80;
  CHECK(state(Generation::Gfx6, Chip::Tahiti, p, g, DispatchRing::CpRing, false) == DispatchStatus::BadProgram);
  p = good;
  p.code_address = 1ull << 40;
  CHECK(state(Generation::Gfx6, Chip::Tahiti, p, g, DispatchRing::CpRing, false) == DispatchStatus::BadProgram);
  CHECK(state(Generation::Gfx7, Chip::Bonaire, p, g, DispatchRing::CpRing, false) == DispatchStatus::Ok);
  p.code_address = 1ull << 48;
  CHECK(state(Generation::Gfx7, Chip::Bonaire, p, g, DispatchRing::CpRing, false) == DispatchStatus::BadProgram);
  p = good;
  p.user_data_count = 1;   // USER_SGPR is 2
  CHECK(state(Generation::Gfx6, Chip::Tahiti, p, g, DispatchRing::CpRing, false) == DispatchStatus::BadProgram);
  p.user_data_count = 17;
  CHECK(state(Generation::Gfx6, Chip::Tahiti, p, g, DispatchRing::CpRing, false) == DispatchStatus::BadProgram);
  // Wrong generation or ring.
  CHECK(state(Generation::Gfx6, Chip::Tahiti, good, g, DispatchRing::ComputeQueue, true) == DispatchStatus::WrongRing);
  CHECK(state(Generation::Gfx6, Chip::Bonaire, good, g, DispatchRing::CpRing, false) == DispatchStatus::WrongRing);
  // Grids.
  for (int d = 0; d < 3; ++d) {
    ComputeGrid bad;
    bad.groups[d] = 0;
    CHECK(check_grid(Chip::Tahiti, bad, false) == DispatchStatus::BadGrid);
    bad = ComputeGrid{};
    bad.block[d] = 0;
    CHECK(check_grid(Chip::Tahiti, bad, false) == DispatchStatus::BadGrid);
    bad.block[d] = 0x10000;
    CHECK(check_grid(Chip::Tahiti, bad, false) == DispatchStatus::BadGrid);
    bad.block[d] = 1024;
    CHECK(check_grid(Chip::Tahiti, bad, false) == DispatchStatus::Ok);
    bad.last_block[d] = 1025;
    CHECK(check_grid(Chip::Tahiti, bad, false) == DispatchStatus::BadGrid);
  }
  ComputeGrid big;
  big.block[0] = 32, big.block[1] = 33;   // 1056 threads
  CHECK(check_grid(Chip::Hawaii, big, false) == DispatchStatus::BadGrid);
  big.initiator = 1u << 12;               // DATA_ATC is not the caller's
  big.block[1] = 1;
  CHECK(check_grid(Chip::Hawaii, big, false) == DispatchStatus::BadGrid);
  // Section 16: above 256 threads on asynchronous compute on GFX6, Bonaire, Kabini (and Mullins); not on ring 0, not on Hawaii or Kaveri.
  ComputeGrid wide;
  wide.block[0] = 512;
  for (const Chip c : {Chip::Tahiti, Chip::Pitcairn, Chip::CapeVerde, Chip::Oland, Chip::Hainan, Chip::Bonaire, Chip::Kabini, Chip::Mullins}) {
    CHECK(has_regalloc_hang(c));
    CHECK(check_grid(c, wide, true) == DispatchStatus::RegallocLimit);
    CHECK(check_grid(c, wide, false) == DispatchStatus::Ok);
  }
  for (const Chip c : {Chip::Hawaii, Chip::Kaveri}) {
    CHECK(!has_regalloc_hang(c));
    CHECK(check_grid(c, wide, true) == DispatchStatus::Ok);
  }
  wide.block[0] = 256;
  CHECK(check_grid(Chip::Tahiti, wide, true) == DispatchStatus::Ok);
  // Indirect arguments.
  Buffer b(32);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  CHECK(write_dispatch_indirect(w, ComputeGrid{}, DispatchRing::CpRing, 0x1002) == DispatchStatus::BadIndirect);
  CHECK(write_dispatch_indirect(w, ComputeGrid{}, DispatchRing::CpRing, 0) == DispatchStatus::BadIndirect);
  CHECK(write_dispatch_indirect(w, ComputeGrid{}, DispatchRing::CpRing, (1ull << 40) - 8) == DispatchStatus::BadIndirect);
  CHECK(write_dispatch_indirect(w, ComputeGrid{}, DispatchRing::ComputeQueue, 0x1000) == DispatchStatus::WrongRing);
  AmdSiPm4Writer w7(Generation::Gfx7, b.view());
  CHECK(write_dispatch_indirect(w7, ComputeGrid{}, DispatchRing::ComputeQueue, 0x1010) == DispatchStatus::BadIndirect);
  CHECK(write_dispatch_indirect(w7, ComputeGrid{}, DispatchRing::CpRing, 0x1010) == DispatchStatus::Ok);
  CHECK_EQ(w.position(), 0);
  ComputeGrid zero;
  zero.groups[2] = 0;
  CHECK(write_dispatch_direct(w, zero) == DispatchStatus::BadGrid);
  CHECK_EQ(w.position(), 0);
}

// Every buffer size: either all of a part is written or nothing, and the writer is not left failed by a refusal for room.
void test_buffer_sizes() {
  const ComputeProgram p = sample_program();
  ComputeGrid g;
  GfxConfig c;
  for (const Generation gen : {Generation::Gfx6, Generation::Gfx7}) {
    const Chip chip = gen == Generation::Gfx6 ? Chip::Tahiti : Chip::Hawaii;
    Buffer full(256);
    AmdSiPm4Writer whole(gen, full.view());
    CHECK(write_compute_preamble(whole, chip, c, 0) == DispatchStatus::Ok);
    CHECK(write_compute_state(whole, chip, p, g, DispatchRing::CpRing, false) == DispatchStatus::Ok);
    CHECK(write_dispatch_indirect(whole, g, DispatchRing::CpRing, 0x1000) == DispatchStatus::Ok);
    const Words all = got(whole);
    for (uint32_t size = 0; size < all.size(); ++size) {
      Buffer b(size);
      AmdSiPm4Writer w(gen, b.view());
      DispatchStatus s = write_compute_preamble(w, chip, c, 0);
      if (s == DispatchStatus::Ok) s = write_compute_state(w, chip, p, g, DispatchRing::CpRing, false);
      if (s == DispatchStatus::Ok) s = write_dispatch_indirect(w, g, DispatchRing::CpRing, 0x1000);
      CHECK(s == DispatchStatus::NoRoom);
      CHECK(w.ok());
      const Words part = got(w);
      CHECK(part.size() < all.size());
      CHECK(std::equal(part.begin(), part.end(), all.begin()));
      // The part written ends on a part boundary.
      const uint32_t pre = gen == Generation::Gfx7 ? 12 : 7;
      CHECK(part.size() == 0 || part.size() == pre || part.size() == all.size() - 7);
    }
  }
}

// --- on the board ---------------------------------------------------------------------------------------------------------------------

DeviceOptions options_for(FakeAmdSiBoard& board) {
  DeviceOptions o;
  o.msi_destination = Optional<uint64_t>(0);
  if (has_display(board.info)) o.display = &board.display;
  o.engine.ih_ring_bytes = 16 * 1024;
  o.engine.gfx_ring_bytes = 16 * 1024;
  o.engine.aux_ring_bytes = 16 * 1024;
  o.engine.dma_ring_bytes = 16 * 1024;
  o.engine.compute_ring_bytes = 16 * 1024;
  o.engine.gart_bytes = 64ull << 20;
  o.engine.reserved_vram_bytes = 4ull << 20;
  return o;
}

ComputeDispatch request(uint32_t tag) {
  ComputeDispatch d;
  d.program = sample_program();
  d.program.user_data[1] = tag;
  d.grid.groups[0] = tag + 1;
  d.grid.block[0] = 64;
  d.border_color_base = 0x40000;
  return d;
}

void run_rings(Chip chip, uint16_t device_id, std::initializer_list<FenceRing> rings) {
  FakeAmdSiBoard board(chip, device_id);
  board.use_firmware(true);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  CHECK(engines != nullptr);
  if (!engines) {
    printf("  %s\n", device.status());
    return;
  }
  const uint32_t before = static_cast<uint32_t>(board.dispatches().size());
  uint32_t tag = 0;
  for (const FenceRing ring : rings) {
    // Direct.
    uint64_t fence = 0;
    ComputeDispatch d = request(++tag);
    CHECK(engines->dispatch(ring, d, &fence) == DispatchStatus::Ok);
    CHECK(fence != 0);
    CHECK(engines->wait_fence(ring, fence, 1000000));
    // Indirect.
    ComputeDispatch i = request(++tag);
    i.indirect = true;
    i.indirect_arguments = 0x100000;
    CHECK(engines->dispatch(ring, i, &fence) == DispatchStatus::Ok);
    CHECK(engines->wait_fence(ring, fence, 1000000));
    // A refusal takes no fence.
    const uint64_t last = engines->fences().last_created(ring);
    ComputeDispatch bad = request(++tag);
    bad.grid.groups[1] = 0;
    CHECK(engines->dispatch(ring, bad, &fence) == DispatchStatus::BadGrid);
    CHECK_EQ(fence, 0);
    CHECK_EQ(engines->fences().last_created(ring), last);
    // Section 16 on the asynchronous rings of the chips with the hang.
    ComputeDispatch wide = request(++tag);
    wide.grid.block[0] = 512;
    const DispatchStatus s = engines->dispatch(ring, wide, &fence);
    if (ring != FenceRing::Cp0 && has_regalloc_hang(chip)) {
      CHECK(s == DispatchStatus::RegallocLimit);
    } else {
      CHECK(s == DispatchStatus::Ok);
      CHECK(engines->wait_fence(ring, fence, 1000000));
    }
  }
  // What the CP / MEC saw.
  const std::vector<FakeAmdSiBoard::Dispatch> seen = board.dispatches();
  CHECK(seen.size() > before);
  uint32_t direct = 0, indirect = 0;
  for (size_t k = before; k < seen.size(); ++k) {
    const FakeAmdSiBoard::Dispatch& d = seen[k];
    CHECK(d.compute_bit);
    CHECK(d.initiator & kDispatchComputeShaderEn);
    CHECK_EQ(d.sh.at(0xB830), 0x12345678);
    CHECK_EQ(d.sh.at(0xB84C), 2u << 1 | 1u << 7);
    CHECK_EQ(d.sh.at(0xB900), 0xAAAA0000);
    CHECK(d.sh.at(0xB81C) == (64 | 64u << 16) || d.sh.at(0xB81C) == (512 | 512u << 16));
    CHECK(d.sh.count(0xB858) == 1);
    if (d.indirect) {
      ++indirect;
      CHECK_EQ(d.arguments, 0x100000);
    } else {
      ++direct;
      CHECK_EQ(d.groups[0], d.sh.at(0xB904) + 1);   // the tag went into user data 1 and the group count
    }
  }
  CHECK(indirect == rings.size());
  CHECK(direct >= rings.size());
  // The border colour base reached the right register (GFX6 config, GFX7 uconfig).
  CHECK_EQ(board.config_value(board.gfx7 ? 0x30E00 : 0x950C), 0x400);
  // Not on a ring the generation lacks.
  uint64_t fence = 0;
  CHECK(engines->dispatch(board.gfx7 ? FenceRing::Cp1 : FenceRing::Compute0, request(1), &fence) == DispatchStatus::WrongRing);
  CHECK(engines->dispatch(FenceRing::Dma0, request(1), &fence) == DispatchStatus::WrongRing);
  device.stop();
  CHECK(device.engines() == nullptr);   // and the engines' own refusal when stopped:
  if (AmdSiEngines* e = device.engines()) CHECK(e->dispatch(FenceRing::Cp0, request(1), &fence) == DispatchStatus::NotRunning);
}

// Several threads on one ring: every dispatch submitted, every fence arrives, numbers in ring order.
void test_threads() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  board.use_firmware(true);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  const uint32_t before = static_cast<uint32_t>(board.dispatches().size());
  std::atomic<int> failures{0}, done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 25; ++i) {
        uint64_t fence = 0;
        DispatchStatus s;
        do {
          s = engines->dispatch(FenceRing::Cp1, request(static_cast<uint32_t>(t * 100 + i)), &fence);
          if (s == DispatchStatus::RingFull) std::this_thread::sleep_for(std::chrono::microseconds(50));
        } while (s == DispatchStatus::RingFull);
        if (s != DispatchStatus::Ok || !engines->wait_fence(FenceRing::Cp1, fence, 2000000)) ++failures;
        ++done;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(done.load(), 100);
  CHECK_EQ(board.dispatches().size() - before, 100);
  CHECK_EQ(engines->fences().last_signalled(FenceRing::Cp1), engines->fences().last_created(FenceRing::Cp1));
}

// A CP that stops reading: the ring fills, RingFull takes no fence; once it runs again every fence arrives.
void test_ring_full() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  board.use_firmware(true);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  board.cp_stalled = true;
  std::vector<uint64_t> fences;
  DispatchStatus s = DispatchStatus::Ok;
  for (int i = 0; i < 10000 && s == DispatchStatus::Ok; ++i) {
    uint64_t fence = 0;
    s = engines->dispatch(FenceRing::Cp2, request(1), &fence);
    if (s == DispatchStatus::Ok) fences.push_back(fence);
  }
  CHECK(s == DispatchStatus::RingFull);
  CHECK(fences.size() > 10);
  CHECK_EQ(engines->fences().last_created(FenceRing::Cp2), fences.back());
  board.cp_stalled = false;
  board.gpu.bar.write(0x86D8, 4, board.gpu.bar.peek(0x86D8));   // the CP looks at its rings again
  CHECK(engines->wait_fence(FenceRing::Cp2, fences.back(), 2000000));
  uint64_t fence = 0;
  CHECK(engines->dispatch(FenceRing::Cp2, request(2), &fence) == DispatchStatus::Ok);
  CHECK(engines->wait_fence(FenceRing::Cp2, fence, 2000000));
}

}  // namespace

int main() {
  test_encoder();
  test_refusals();
  test_buffer_sizes();
  run_rings(Chip::Hainan, 0x6660, {FenceRing::Cp0, FenceRing::Cp1, FenceRing::Cp2});
  run_rings(Chip::Bonaire, 0x6650, {FenceRing::Cp0, FenceRing::Compute0, FenceRing::Compute1});
  test_threads();
  test_ring_full();
  if (g_failed) {
    printf("AmdSiDispatchTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdSiDispatchTest: passed\n");
  return 0;
}
