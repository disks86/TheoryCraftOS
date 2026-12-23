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

// Host test of the CP rings (docs/Hardware/AMD/SouthernSeaIslands.md 7.8 ring set-up, 7.11, 10.2, 10.3) against FakeAmdSiGpu, FakeAmdSiVram
// and DmaArena memory. The CP side is a small model written from the document: it finds each ring through CP_RBn_BASE and the GART table of
// context 0, runs the packets between its read pointer and the committed write pointer only while CP_ME_CNTL has the engines un-halted,
// executes the config / uconfig register writes, INDIRECT_BUFFER and EVENT_WRITE_EOP, and reports its read pointer at CP_RBn_RPTR_ADDR unless
// RB_NO_UPDATE is set. Covered: the register set-up of both generations, the GFX6 halted first packets, padding and wrap-around, a full ring,
// the ring and IB tests with their failures, the start-up frames, several submitting threads, and every allocation failing.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVram;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0;
constexpr uint64_t kGartStart = 0x100000000ull;

struct Rig {
  Rig(Gen gen, Chip chip) : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), vm(access, chip),
                            window(kVramMc, 4 << 20), vram(window, kVramMc, 1ull << 30), gart(vram, vm), chip(chip) {
    if (!vram.reset(0x10000) || !gart.create(kGartStart, 64 << 20)) abort();
    gpu.bar.poke(0x153C, gart.table() >> 12);
    gpu.bar.poke(0x155C, kGartStart >> 12);
    gpu.bar.poke(0x86D8, 0x15000000);   // the CP comes out of the microcode load halted
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  Chip chip;
  drivertest::DmaArena arena;
};

struct Executed {
  uint32_t ring;
  uint32_t opcode;
  std::vector<uint32_t> body;
  bool from_ib;
};

// --- The CP model -------------------------------------------------------------------------------------------------------------------
struct CpModel {
  struct RingRegs { uint32_t cntl, base, rptr_addr, rptr_addr_hi, wptr, rptr; };
  static constexpr RingRegs kRegs[3] = {{0xC104, 0xC100, 0xC10C, 0xC110, 0xC114, 0x8700},
                                        {0xC184, 0xC180, 0xC188, 0xC18C, 0xC190, 0x86FC},
                                        {0xC198, 0xC194, 0xC19C, 0xC1A0, 0xC1A4, 0x86F8}};

  explicit CpModel(Rig& r) : rig(r), gfx7(r.access.generation() == Generation::Gfx7) {
    for (uint32_t i = 0; i < 3; ++i) {
      rig.gpu.bar.define(kRegs[i].wptr).on_write([this, i](uint64_t) { run(); (void)i; });
      rig.gpu.bar.define(kRegs[i].cntl).on_write([this, i](uint64_t) { rptr[i] = 0; });
    }
    rig.gpu.bar.define(0x86D8).on_write([this](uint64_t) { run(); });
  }
  uint8_t* translate(uint64_t gpu) {
    const uint64_t table = rig.gpu.bar.peek(0x153C) << 12;
    const uint64_t start = rig.gpu.bar.peek(0x155C) << 12;
    if (gpu < start) return nullptr;
    const uint64_t entry = rig.window.peek64(table + ((gpu - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu & 0xFFF));
  }
  bool word(uint64_t gpu, uint32_t* out) {
    uint8_t* p = translate(gpu);
    if (!p) return false;
    memcpy(out, p, 4);
    return true;
  }
  void store(uint64_t gpu, uint32_t value) {
    uint8_t* p = translate(gpu);
    if (p) memcpy(p, &value, 4); else ++faults;
  }
  void run() {
    if (stalled || (rig.gpu.bar.peek(0x86D8) & 0x15000000) != 0) return;
    const uint32_t rings = gfx7 ? 1 : 3;
    for (uint32_t i = 0; i < rings; ++i) {
      const RingRegs& r = kRegs[i];
      const uint32_t cntl = static_cast<uint32_t>(rig.gpu.bar.peek(r.cntl));
      const uint32_t words = (8u << (cntl & 0x3F)) / 4;
      uint64_t base = rig.gpu.bar.peek(r.base) << 8;
      if (gfx7 && i == 0) base |= rig.gpu.bar.peek(0xC2C4) << 40;
      const uint32_t wptr = static_cast<uint32_t>(rig.gpu.bar.peek(r.wptr)) & (words - 1);
      std::vector<uint32_t> stream;
      for (uint32_t at = rptr[i]; at != wptr; at = (at + 1) & (words - 1)) {
        uint32_t w = 0;
        if (!word(base + 4ull * at, &w)) { ++faults; break; }
        stream.push_back(w);
      }
      execute(i, stream, false);
      rptr[i] = wptr;
      rig.gpu.bar.poke(r.rptr, wptr);
      if ((cntl & (1u << 27)) == 0) {
        const uint64_t report = rig.gpu.bar.peek(r.rptr_addr) | (rig.gpu.bar.peek(r.rptr_addr_hi) << 32);
        store(report, wptr);
      }
    }
  }
  void execute(uint32_t ring, const std::vector<uint32_t>& s, bool from_ib) {
    size_t k = 0;
    while (k < s.size()) {
      const uint32_t h = s[k];
      if (h == 0x80000000u || h == 0xFFFF1000u) { ++fillers; ++k; continue; }   // GFX6 type-2 / GFX7 filler (10.1): one word each
      if ((h >> 30) != 3) { ++bad_packets; return; }
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      const uint32_t op = (h >> 8) & 0xFF;
      if (k + 1 + n > s.size()) { ++bad_packets; return; }
      std::vector<uint32_t> body(s.begin() + k + 1, s.begin() + k + 1 + n);
      k += 1 + n;
      executed.push_back({ring, op, body, from_ib});
      if (op == 0x68 && !gfx7 && !drop_scratch) rig.gpu.bar.poke(0x8000 + 4 * body[0], body[1]);
      if (op == 0x79 && gfx7 && !drop_scratch) rig.gpu.bar.poke(0x30000 + 4 * body[0], body[1]);
      if (op == ib_opcode && !from_ib) {
        const uint64_t at = (body[0] & ~3u) | (uint64_t{body[1] & 0xFFFF} << 32);
        const uint32_t len = body[2] & 0xFFFFF;
        std::vector<uint32_t> ib;
        for (uint32_t i = 0; i < len; ++i) {
          uint32_t w = 0;
          if (!word(at + 4ull * i, &w)) { ++faults; return; }
          ib.push_back(w);
        }
        execute(ring, ib, true);
      }
      if (op == 0x47 && !drop_fence) {
        const uint64_t at = body[1] | (uint64_t{body[2] & 0xFFFF} << 32);
        if ((body[2] >> 29) == 1) store(at, body[3]);
        if ((body[2] >> 24) & 3) ++interrupts;
      }
    }
  }
  Rig& rig;
  bool gfx7;
  uint32_t rptr[3] = {};
  uint32_t ib_opcode = 0;
  bool stalled = false, drop_scratch = false, drop_fence = false;
  int faults = 0, bad_packets = 0, fillers = 0, interrupts = 0;
  std::vector<Executed> executed;
};

ArrayView<const uint32_t> view(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

uint64_t last(const FakeAmdSiGpu& gpu, uint32_t reg) {
  const std::vector<uint64_t> w = gpu.bar.writes_to(reg);
  return w.empty() ? 0xBAD0BAD0BADull : w.back();
}

std::vector<uint32_t> opcodes(const CpModel& m, uint32_t ring) {
  std::vector<uint32_t> out;
  for (const Executed& e : m.executed) if (e.ring == ring && !e.from_ib) out.push_back(e.opcode);
  return out;
}

void test_setup_gfx6() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  CpModel model(rig);
  model.ib_opcode = 0x32;
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiCpRing r0(rig.access, 0), r1(rig.access, 1), r2(rig.access, 2);
  CHECK(r0.create(rig.arena, rig.gart, AmdSiCpRing::kDefaultBytes));
  CHECK(r1.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  CHECK(r2.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  AmdSiCpRing* const rings[3] = {&r0, &r1, &r2};
  const CpStartResult result = start_cp_rings(rig.access, Chip::Tahiti, rings, wb, StartStateStyle::Amdgpu, rig.arena);
  CHECK(result.ok);
  for (const RingTestStatus s : result.ring_test) CHECK(s == RingTestStatus::Passed);
  // Step 1.
  CHECK(rig.gpu.bar.wrote_in_order({{0x85BC, 0}, {0x85C8, 0}, {0x8704, 0}, {0xC1FC, 0}, {0x8544, static_cast<uint32_t>(wb.gpu() >> 8)}}));
  // Step 2, ring 0: 1 MiB = 2^17 * 8, block 9, RPTR_WR_ENA first, then without it after 1 ms; SCRATCH_UMSK 0xFF with write-back.
  const uint32_t cntl0 = 17u | 9u << 8;
  CHECK(rig.gpu.bar.wrote_in_order({{0xC104, cntl0 | 0x80000000u}, {0xC114, 0}, {0xC10C, static_cast<uint32_t>(wb.rptr_gpu(0))},
                                    {0xC110, static_cast<uint32_t>(wb.rptr_gpu(0) >> 32)}, {0x8540, 0xFF}, {0xC104, cntl0},
                                    {0xC100, static_cast<uint32_t>(r0.gpu() >> 8)}}));
  const uint32_t cntl1 = 9u | 9u << 8;
  CHECK(rig.gpu.bar.wrote_in_order({{0xC184, cntl1 | 0x80000000u}, {0xC190, 0}, {0xC188, static_cast<uint32_t>(wb.rptr_gpu(1))}, {0xC184, cntl1},
                                    {0xC180, static_cast<uint32_t>(r1.gpu() >> 8)}}));
  CHECK_EQ(last(rig.gpu, 0xC19C), static_cast<uint32_t>(wb.rptr_gpu(2)));
  CHECK(rig.gpu.bar.writes_to(0xC2C4).empty());   // no BASE_HI on GFX6
  // Step 3: ME_INITIALIZE and SET_BASE committed while halted, run after CP_ME_CNTL = 0, then the clear state frame.
  const std::vector<uint32_t> ops0 = opcodes(model, 0);
  CHECK(ops0.size() >= 4);
  if (ops0.size() >= 4) {
    CHECK_EQ(ops0[0], 0x44);   // ME_INITIALIZE
    CHECK_EQ(ops0[1], 0x11);   // SET_BASE
    CHECK_EQ(ops0[2], 0x4A);   // PREAMBLE_CNTL
    CHECK_EQ(ops0[3], 0x28);   // CONTEXT_CONTROL
  }
  for (const Executed& e : model.executed) {
    if (e.ring == 0 && e.opcode == 0x44) CHECK(e.body == (std::vector<uint32_t>{1, 0, 7, 1u << 16, 0, 0}));
    if (e.ring == 0 && e.opcode == 0x11) CHECK(e.body == (std::vector<uint32_t>{3, 0xC000, 0xE000}));
  }
  // Step 4: compute rings get CLEAR_STATE with the compute bit, then the ring test's SET_CONFIG_REG.
  for (uint32_t ring = 1; ring < 3; ++ring) {
    const std::vector<uint32_t> ops = opcodes(model, ring);
    CHECK(ops == (std::vector<uint32_t>{0x12, 0x68}));
  }
  // Ring 0 ends with the 0x316 pair and the ring test.
  CHECK(ops0.size() >= 2 && ops0[ops0.size() - 1] == 0x68 && ops0[ops0.size() - 2] == 0x69);
  CHECK_EQ(rig.gpu.bar.peek(0x8500), 0xDEADBEEF);
  CHECK_EQ(model.bad_packets, 0);
  CHECK_EQ(model.faults, 0);
  CHECK(model.fillers > 0);
  // Each submission was padded to 16 words, so the reported pointers are multiples of 16.
  CHECK_EQ(wb.rptr(0) % 16, 0);
  CHECK_EQ(wb.rptr(0), r0.write_pointer());
  CHECK_EQ(wb.rptr(1), r1.write_pointer());
  CHECK_EQ(last(rig.gpu, 0x86D8), 0);
}

void test_setup_gfx7(Chip chip, StartStateStyle style) {
  Rig rig(Gen::Gfx7, chip);
  CpModel model(rig);
  model.ib_opcode = 0x3F;
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiCpRing r0(rig.access, 0), r1(rig.access, 1);
  CHECK(!r1.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));   // GFX7 has one CP ring
  CHECK(r0.create(rig.arena, rig.gart, 64 * 1024));
  AmdSiCpRing* const rings[3] = {&r0, nullptr, nullptr};
  const CpStartResult result = start_cp_rings(rig.access, chip, rings, wb, style, rig.arena);
  CHECK(result.ok);
  CHECK_EQ(rig.gpu.bar.writes_to(0x301C8).size(), chip == Chip::Hawaii ? 0u : 1u);
  CHECK(rig.gpu.bar.wrote_in_order({{0x301BC, 0}, {0x8704, 0}, {0xC144, 0}, {0x30144, static_cast<uint32_t>(wb.gpu() >> 8)}}));
  CHECK_EQ(last(rig.gpu, 0xC2C4), (r0.gpu() >> 8) >> 32);
  CHECK_EQ(last(rig.gpu, 0x30140), 0xFF);
  CHECK(rig.gpu.bar.wrote_in_order({{0xC2B8, 7}, {0xC140, 0}, {0xC12C, 1}, {0x86D8, 0}}));
  CHECK(rig.gpu.bar.writes_to(0xC1FC).empty());
  const std::vector<uint32_t> ops = opcodes(model, 0);
  CHECK(ops.size() > 4);
  if (ops.size() > 4) {
    CHECK_EQ(ops[0], 0x11);
    CHECK_EQ(ops[1], 0x4A);
    CHECK_EQ(ops[2], 0x28);   // CONTEXT_CONTROL in both styles on GFX7
  }
  for (const Executed& e : model.executed) if (e.opcode == 0x11) CHECK(e.body == (std::vector<uint32_t>{3, 0x8000, 0x8000}));
  CHECK(model.executed.back().opcode == 0x79);
  CHECK_EQ(rig.gpu.bar.peek(0x30100), 0xDEADBEEF);
  CHECK_EQ(model.bad_packets, 0);
  CHECK_EQ(model.faults, 0);
}

void test_no_writeback() {
  Rig rig(Gen::Gfx6, Chip::Oland);
  CpModel model(rig);
  AmdSiCpRing r0(rig.access, 0);
  CHECK(r0.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  rig.gpu.bar.poke(0x86D8, 0);
  r0.program(nullptr);
  // RB_NO_UPDATE, SCRATCH_UMSK 0, the read pointer read by MMIO.
  CHECK_EQ(last(rig.gpu, 0xC104), 9u | 9u << 8 | 1u << 27);
  CHECK_EQ(last(rig.gpu, 0x8540), 0);
  CHECK_EQ(ring_test(rig.access, r0) == RingTestStatus::Passed, true);
  CHECK_EQ(r0.read_pointer(), 16);
  CHECK_EQ(r0.free_words(), 1023);
}

void test_submit_wrap_and_full() {
  Rig rig(Gen::Gfx7, Chip::Bonaire);
  CpModel model(rig);
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiCpRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));   // 1024 words
  ring.program(&wb);
  CHECK_EQ(ring.free_words(), 1023);
  // Stalled CP: fill until it refuses. 40 words pad to 48 each time; 21 fit (1008), the 22nd does not.
  model.stalled = true;
  rig.gpu.bar.poke(0x86D8, 0);
  std::vector<uint32_t> packet(40, 0);
  packet[0] = 0xC0261000u;   // NOP, 39 body words
  int accepted = 0;
  while (ring.submit(view(packet))) ++accepted;
  CHECK_EQ(accepted, 21);
  CHECK_EQ(ring.write_pointer(), 1008);
  CHECK_EQ(ring.free_words(), 15);
  // The 16-word padding with the GFX7 filler.
  uint32_t w = 0;
  memcpy(&w, ring.memory().data() + 4 * 40, 4);
  CHECK_EQ(w, 0xFFFF1000u);
  // The CP catches up; the next submission wraps.
  model.stalled = false;
  model.run();
  CHECK_EQ(ring.free_words(), 1023);
  CHECK(ring.submit(view(packet)));
  CHECK_EQ(ring.write_pointer(), (1008 + 48) & 1023);
  memcpy(&w, ring.memory().data() + 4 * 1008, 4);
  CHECK_EQ(w, 0xC0261000u);
  memcpy(&w, ring.memory().data() + 4 * 15, 4);   // the packet runs on past the end to word 23: word 15 is its word 31
  CHECK_EQ(w, 0);
  // Empty and oversized submissions.
  CHECK(!ring.submit(ArrayView<const uint32_t>()));
  std::vector<uint32_t> huge(1024, 0);
  CHECK(!ring.submit(view(huge)));
  CHECK_EQ(rig.gpu.bar.peek(0xC114), ring.write_pointer());
}

void test_ring_test_failures() {
  Rig rig(Gen::Gfx6, Chip::CapeVerde);
  CpModel model(rig);
  model.ib_opcode = 0x32;
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiCpRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  ring.program(&wb);
  rig.gpu.bar.poke(0x86D8, 0);
  // The IB test passes: IB with the scratch write, then the fence with its interrupt.
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, 3, 77, 0x32) == RingTestStatus::Passed);
  CHECK_EQ(wb.fence(3), 77);
  CHECK_EQ(model.interrupts, 1);
  bool ib_seen = false;
  for (const Executed& e : model.executed) ib_seen |= e.from_ib && e.opcode == 0x68;
  CHECK(ib_seen);
  CHECK_EQ(rig.arena.live_device_allocations(), 2);   // the IB page was given back (the write-back page and the ring remain)
  // The CP never runs: the ring test times out after its 100000 polls, the IB test after 1 s.
  model.stalled = true;
  const uint64_t before = rig.time.total_delay_us();
  CHECK(ring_test(rig.access, ring) == RingTestStatus::Timeout);
  CHECK(rig.time.total_delay_us() - before >= kRegisterTimeoutPolls);
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, 4, 5, 0x32) == RingTestStatus::Timeout);
  CHECK_EQ(rig.arena.live_device_allocations(), 2);
  model.stalled = false;
  model.run();
  // Fence written, scratch not: WrongValue.
  model.drop_scratch = true;
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, 5, 9, 0x32) == RingTestStatus::WrongValue);
  model.drop_scratch = false;
  // Fence dropped: Timeout.
  model.drop_fence = true;
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, 6, 9, 0x32) == RingTestStatus::Timeout);
  model.drop_fence = false;
  // Bad slot, no memory.
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, AmdSiWriteback::kFenceSlots, 1, 0x32) == RingTestStatus::SubmitFailed);
  rig.arena.fail_after(0, true);
  CHECK(ib_test(rig.access, ring, rig.arena, rig.gart, wb, 1, 1, 0x32) == RingTestStatus::NoMemory);
  rig.arena.clear_failures();
  CHECK_EQ(rig.arena.live_device_allocations(), 2);
  // A ring that cannot take the packet: SubmitFailed.
  model.stalled = true;
  std::vector<uint32_t> nop(1000, 0);
  nop[0] = 0xC3E61000u;   // NOP with 999 body words
  CHECK(ring.submit(view(nop)));
  CHECK(ring_test(rig.access, ring) == RingTestStatus::SubmitFailed);
  CHECK(strcmp(ring_test_status_name(RingTestStatus::WrongValue), "wrong value") == 0);
}

void test_start_failures() {
  {
    // A missing ring.
    Rig rig(Gen::Gfx6, Chip::Pitcairn);
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiCpRing r0(rig.access, 0), r1(rig.access, 1);
    CHECK(r0.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
    CHECK(r1.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
    AmdSiCpRing* const rings[3] = {&r0, &r1, nullptr};
    CHECK(!start_cp_rings(rig.access, Chip::Pitcairn, rings, wb, StartStateStyle::Radeon, rig.arena).ok);
    CHECK(rig.gpu.bar.writes_to(0x85BC).empty());
    // Rings in the wrong slots.
    AmdSiCpRing* const swapped[3] = {&r1, &r0, &r1};
    CHECK(!start_cp_rings(rig.access, Chip::Pitcairn, swapped, wb, StartStateStyle::Radeon, rig.arena).ok);
  }
  {
    // No memory for the frame: the GFX7 path stops before any packet.
    Rig rig(Gen::Gfx7, Chip::Kaveri);
    CpModel model(rig);
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiCpRing r0(rig.access, 0);
    CHECK(r0.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
    AmdSiCpRing* const rings[3] = {&r0, nullptr, nullptr};
    rig.arena.fail_after(0, true);
    CHECK(!start_cp_rings(rig.access, Chip::Kaveri, rings, wb, StartStateStyle::Amdgpu, rig.arena).ok);
    rig.arena.clear_failures();
    CHECK_EQ(r0.write_pointer(), 0);
    // Again with memory: the amdgpu frame (about 920 words) and the ring test fit a 1024-word ring.
    rig.gpu.bar.poke(0x86D8, 0x15000000);
    const CpStartResult ok = start_cp_rings(rig.access, Chip::Kaveri, rings, wb, StartStateStyle::Amdgpu, rig.arena);
    CHECK(ok.ok);
    CHECK_EQ(rig.arena.live_device_allocations(), 2);
  }
  {
    // A CP that never runs fails every ring test, and each is reported.
    Rig rig(Gen::Gfx6, Chip::Hainan);
    CpModel model(rig);
    model.stalled = true;
    AmdSiWriteback wb;
    CHECK(wb.create(rig.arena, rig.gart));
    AmdSiCpRing r0(rig.access, 0), r1(rig.access, 1), r2(rig.access, 2);
    CHECK(r0.create(rig.arena, rig.gart, 64 * 1024) && r1.create(rig.arena, rig.gart, 8192) && r2.create(rig.arena, rig.gart, 8192));
    AmdSiCpRing* const rings[3] = {&r0, &r1, &r2};
    const CpStartResult res = start_cp_rings(rig.access, Chip::Hainan, rings, wb, StartStateStyle::Radeon, rig.arena);
    CHECK(!res.ok);
    for (const RingTestStatus s : res.ring_test) CHECK(s == RingTestStatus::Timeout);
  }
}

void test_create_failures() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  AmdSiCpRing ring(rig.access, 0), bad(rig.access, 3);
  CHECK(!bad.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  CHECK(!ring.create(rig.arena, rig.gart, 3000));
  CHECK(!ring.create(rig.arena, rig.gart, 2048));
  CHECK(!ring.create(rig.arena, rig.gart, 16u << 20));
  rig.arena.fail_after(0, true);
  CHECK(!ring.create(rig.arena, rig.gart, AmdSiCpRing::kMinBytes));
  AmdSiWriteback wb;
  CHECK(!wb.create(rig.arena, rig.gart));
  rig.arena.clear_failures();
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK_EQ(wb.read32(0), 0);
  const uint32_t filler[1] = {0x80000000u};
  CHECK(!ring.submit(filler));
  CHECK_EQ(ring.free_words(), 0);
  // A GART too small for the ring: the memory goes back.
  AmdSiGart small(rig.vram, rig.vm);
  CHECK(small.create(kGartStart + (64ull << 20), 4096));
  CHECK(!ring.create(rig.arena, small, 8192));
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK(wb.create(rig.arena, small));
  CHECK(ring.create(rig.arena, rig.gart, 8192));
  ring.destroy();
  wb.destroy();
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  // Write-back bounds.
  CHECK(wb.create(rig.arena, rig.gart));
  wb.write32(4093, 1);
  CHECK_EQ(wb.read32(4093), 0);
  wb.write32(4092, 0x1234);
  CHECK_EQ(wb.read32(4092), 0x1234);
  CHECK_EQ(wb.read32(4096), 0);
}

void test_threads() {
  Rig rig(Gen::Gfx7, Chip::Hawaii);
  CpModel model(rig);
  AmdSiWriteback wb;
  CHECK(wb.create(rig.arena, rig.gart));
  AmdSiCpRing ring(rig.access, 0);
  CHECK(ring.create(rig.arena, rig.gart, 64 * 1024));
  ring.program(&wb);
  rig.gpu.bar.poke(0x86D8, 0);
  // Each thread submits marked 3-word SET_UCONFIG_REG packets to its own scratch register; the CP model executes whatever was committed.
  constexpr int kThreads = 4, kEach = 300;
  std::vector<std::thread> threads;
  std::atomic<int> submitted{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const uint32_t packet[3] = {0xC0017900u, 0x100u + static_cast<uint32_t>(t), static_cast<uint32_t>(i)};
        while (!ring.submit(packet)) std::this_thread::yield();
        submitted.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(submitted.load(), kThreads * kEach);
  CHECK_EQ(model.bad_packets, 0);
  std::vector<int> next(kThreads, 0);
  int seen = 0;
  for (const Executed& e : model.executed) {
    if (e.opcode != 0x79) continue;
    const uint32_t t = e.body[0] - 0x100;
    CHECK(t < kThreads);
    if (t >= kThreads) continue;
    CHECK_EQ(e.body[1], static_cast<uint32_t>(next[t]));   // each thread's packets in its order, none torn
    ++next[t];
    ++seen;
  }
  CHECK_EQ(seen, kThreads * kEach);
}

}  // namespace

int main() {
  test_setup_gfx6();
  test_setup_gfx7(Chip::Bonaire, StartStateStyle::Amdgpu);
  test_setup_gfx7(Chip::Hawaii, StartStateStyle::Radeon);
  test_no_writeback();
  test_submit_wrap_and_full();
  test_ring_test_failures();
  test_start_failures();
  test_create_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiRingTest: all passed\n");
  return 0;
}
