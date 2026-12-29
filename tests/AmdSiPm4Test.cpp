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

// Host test of the GFX6 / GFX7 PM4 encoder (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.8, 7.11, 9.4, 10.1 to 10.7). The words are
// checked against encodings written here from the document's text (header bit positions, body word tables), and a small packet walker
// written from 10.1 checks that every stream splits into whole packets. Failure paths: a full buffer (nothing partial is written and the
// writer stays failed), registers outside a packet's range, unaligned or too wide addresses, generation-only packets on the other generation.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;

// 10.1, written from the table: type 3 = bits 31:30 3, 29:16 body - 1, 15:8 opcode, bit 1 shader type, bit 0 predicate.
uint32_t hdr(uint32_t opcode, uint32_t body, bool compute = false) { return 0xC0000000u | (body - 1) << 16 | opcode << 8 | (compute ? 2u : 0u); }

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

// The walker of 10.1: type 0 and 3 headers carry their length, type 2 is one word, the GFX7 header-only NOP (count 0x3FFF) is one word.
// Returns the opcodes of the type-3 packets in order, or false when a packet runs past the end or a header is type 1.
bool walk(const Words& w, std::vector<uint32_t>* opcodes) {
  uint64_t i = 0;
  while (i < w.size()) {
    const uint32_t h = w[i];
    const uint32_t type = h >> 30;
    if (type == 1) return false;
    if (type == 2) {
      ++i;
      continue;
    }
    const uint32_t count = ((h >> 16) & 0x3FFF) + 1;
    if (type == 3 && ((h >> 8) & 0xFF) == 0x10 && count == 0x4000) {
      ++i;
      continue;
    }
    if (type == 3 && opcodes) opcodes->push_back((h >> 8) & 0xFF);
    if (i + 1 + count > w.size()) return false;
    i += 1 + count;
  }
  return true;
}

void test_headers_and_padding() {
  CHECK_EQ(pm4_type3(0x10, 1), 0xC0001000u);
  CHECK_EQ(pm4_type3(0x46, 2, true, true), 0xC0014603u);
  CHECK_EQ(pm4_type0(0x8500, 3), 0x00022140u);
  CHECK_EQ(kPm4Gfx7Filler, 0xFFFF1000u);
  // GFX6 pads with type-2 words, GFX7 with header-only NOPs, to the alignment asked.
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Buffer b(64);
    AmdSiPm4Writer w(g, b.view());
    w.pfp_sync_me();
    w.pad(16);
    CHECK(w.ok());
    CHECK_EQ(w.position(), 16);
    for (uint32_t i = 2; i < 16; ++i) CHECK_EQ(b.words[i], g == Generation::Gfx6 ? 0x80000000u : 0xFFFF1000u);
    w.pad(16);   // already aligned: nothing
    CHECK_EQ(w.position(), 16);
    std::vector<uint32_t> ops;
    CHECK(walk(got(w), &ops));
    CHECK(ops.size() == 1 && ops[0] == 0x42);
    w.pad(3);   // not a power of two
    CHECK(!w.ok());
  }
  // NOP n skips n words.
  Buffer b(8);
  AmdSiPm4Writer w(Generation::Gfx7, b.view());
  w.nop(3);
  CHECK(same(got(w), {hdr(0x10, 3), 0, 0, 0}));
  w.nop(0);
  CHECK(!w.ok());
}

void test_register_packets() {
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  const uint32_t values[2] = {7, 8};
  w.set_registers(RegisterRange::Config, 0x8500, values);
  w.set_register(RegisterRange::Sh, 0xB01C, 0x11);
  w.set_register(RegisterRange::Context, 0x28350, 0x2A);
  w.scratch_write(0xDEADBEEF);
  CHECK(w.ok());
  CHECK(same(got(w), {hdr(0x68, 3), (0x8500 - 0x8000) / 4, 7, 8, hdr(0x76, 2), (0xB01C - 0xB000) / 4, 0x11, hdr(0x69, 2), 0xD4, 0x2A,
                      hdr(0x68, 2), 0x140, 0xDEADBEEF}));
  // Out of range, crossing the end, unaligned, uconfig on GFX6: refused, nothing written.
  const uint32_t pos = w.position();
  struct Bad {
    RegisterRange range;
    uint32_t offset;
  };
  for (const Bad bad : {Bad{RegisterRange::Config, 0x7FFC}, Bad{RegisterRange::Config, 0xB000}, Bad{RegisterRange::Context, 0x28351},
                        Bad{RegisterRange::Uconfig, 0x30100}, Bad{RegisterRange::Sh, 0xBFFC}}) {
    AmdSiPm4Writer v(Generation::Gfx6, b.view());
    const uint32_t two[2] = {1, 2};
    if (bad.offset == 0xBFFC) {
      v.set_registers(bad.range, bad.offset, two);   // one register past the end of the SH range
    } else {
      v.set_register(bad.range, bad.offset, 1);
    }
    CHECK(!v.ok());
    CHECK_EQ(v.position(), 0);
  }
  CHECK_EQ(w.position(), pos);
  // GFX7: the ring-test write goes through SET_UCONFIG_REG to 0x30100.
  Buffer c(8);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.scratch_write(0xDEADBEEF);
  CHECK(same(got(u), {hdr(0x79, 2), 0x40, 0xDEADBEEF}));
  CHECK_EQ(AmdSiPm4Writer::scratch_register(Generation::Gfx7), 0x30100);
}

void test_start_up_packets() {
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  // 7.8 GFX6 step 3.
  w.me_initialize(8);
  w.set_ce_partition_bases(0xC000, 0xE000);
  w.clear_state(true);
  w.preamble_begin_clear_state();
  w.context_control(0x80000000, 0x80000000);
  w.preamble_end_clear_state();
  w.switch_buffer();
  w.event_write(0x0F, 4);
  CHECK(w.ok());
  CHECK(same(got(w), {hdr(0x44, 6), 1, 0, 7, 1u << 16, 0, 0, hdr(0x11, 3), 3, 0xC000, 0xE000, hdr(0x12, 1, true), 0, hdr(0x4A, 1), 2u << 28,
                      hdr(0x28, 2), 0x80000000, 0x80000000, hdr(0x4A, 1), 3u << 28, hdr(0x8B, 1), 0, hdr(0x46, 1), 0x40F}));
  // ME_INITIALIZE is GFX6 only.
  Buffer c(16);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.me_initialize(8);
  CHECK(!u.ok());
  CHECK_EQ(u.position(), 0);
}

void test_indirect_buffers() {
  // GFX6 with radeon images: 0x32; with amdgpu images 0x3F; CE always 0x31. GFX7: 0x3F and 0x33, VALID on compute.
  struct Case {
    Generation g;
    uint8_t opcode, expected;
  };
  for (const Case c : {Case{Generation::Gfx6, 0, 0x32}, Case{Generation::Gfx6, 0x3F, 0x3F}, Case{Generation::Gfx7, 0, 0x3F}}) {
    Buffer b(16);
    AmdSiPm4Writer w(c.g, b.view(), c.opcode);
    w.indirect_buffer(IbEngine::Draw, 0x123456789ABCull, 64, 3);
    w.indirect_buffer(IbEngine::Constant, 0x1000, 8, 0);
    CHECK(w.ok());
    CHECK(same(got(w), {hdr(c.expected, 3), 0x56789ABC, 0x1234, 64 | 3u << 24, hdr(c.g == Generation::Gfx6 ? 0x31 : 0x33, 3), 0x1000, 0, 8}));
  }
  Buffer b(16);
  AmdSiPm4Writer w(Generation::Gfx7, b.view());
  w.indirect_buffer(IbEngine::Draw, 0x2000, 16, 15, true);
  CHECK(same(got(w), {hdr(0x3F, 3), 0x2000, 0, 16 | 15u << 24 | 1u << 23}));
  // Refused: unaligned, too long, not a multiple of 8, VMID 16, beyond 48 bits, VALID on GFX6, an opcode the GFX6 images do not take.
  struct Bad {
    Generation g;
    uint64_t address;
    uint32_t words, vmid;
    bool valid;
  };
  for (const Bad bad : {Bad{Generation::Gfx7, 0x1002, 8, 0, false}, Bad{Generation::Gfx7, 0x1000, 0x100000, 0, false},
                        Bad{Generation::Gfx7, 0x1000, 12, 0, false}, Bad{Generation::Gfx7, 0x1000, 8, 16, false},
                        Bad{Generation::Gfx7, uint64_t{1} << 48, 8, 0, false}, Bad{Generation::Gfx6, 0x1000, 8, 0, true}}) {
    Buffer d(8);
    AmdSiPm4Writer v(bad.g, d.view());
    v.indirect_buffer(IbEngine::Draw, bad.address, bad.words, bad.vmid, bad.valid);
    CHECK(!v.ok());
    CHECK_EQ(v.position(), 0);
  }
  Buffer d(8);
  AmdSiPm4Writer bad_opcode(Generation::Gfx6, d.view(), 0x33);
  CHECK(!bad_opcode.ok());
  AmdSiPm4Writer bad_gfx7(Generation::Gfx7, d.view(), 0x32);
  CHECK(!bad_gfx7.ok());
}

void test_cache_flushes() {
  constexpr uint32_t kActions = 1u << 22 | 1u << 23 | 1u << 27 | 1u << 29;
  Buffer b(32);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  w.flush_shader_caches(RingKind::Graphics, 5);
  CHECK(same(got(w), {hdr(0x68, 2), (0x85E8 - 0x8000) / 4, 5, hdr(0x43, 4), kActions, 0xFFFFFFFF, 0, 10}));
  Buffer c(32);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.flush_shader_caches(RingKind::Graphics, 0);
  u.flush_shader_caches(RingKind::Compute, 0);
  CHECK(same(got(u), {hdr(0x43, 4), kActions, 0xFFFFFFFF, 0, 0xA, hdr(0x58, 6), kActions, 0xFFFFFFFF, 0xFF, 0, 0, 0xA}));
  AmdSiPm4Writer v(Generation::Gfx6, c.view());
  v.acquire_mem(kActions);
  CHECK(!v.ok());
}

void test_fences() {
  constexpr uint32_t kActions = 1u << 22 | 1u << 23 | 1u << 27 | 1u << 29;
  // GFX6 (10.4): COHER_CNTL2 = 0, SURFACE_SYNC, EVENT_WRITE_EOP (event 0x14 index 5; bits 39:32 | DATA_SEL 1 | INT_SEL 2).
  Buffer b(32);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  w.fence(RingKind::Graphics, 0xAB12345670ull, 42, true);
  CHECK(same(got(w), {hdr(0x68, 2), 0x17A, 0, hdr(0x43, 4), kActions, 0xFFFFFFFF, 0, 10, hdr(0x47, 5), 0x0514, 0x12345670,
                      0xAB | 1u << 29 | 2u << 24, 42, 0}));
  // No interrupt: INT_SEL 0.
  w.reset();
  w.fence(RingKind::Compute, 0x1000, 1, false);
  CHECK_EQ(b.words[11], 1u << 29);
  // GFX6 refuses 64-bit data, unaligned and 41-bit addresses.
  for (const uint64_t address : {uint64_t{0x1002}, uint64_t{1} << 40}) {
    w.reset();
    w.fence(RingKind::Graphics, address, 1, true);
    CHECK(!w.ok());
    CHECK_EQ(w.position(), 0);
  }
  w.reset();
  w.fence(RingKind::Graphics, 0x1000, 1, true, true);
  CHECK(!w.ok());
  // GFX7 graphics: two EOPs, sequence - 1 without interrupt then sequence with it; actions TCL1 16, TC 17.
  constexpr uint32_t kEop = 1u << 16 | 1u << 17 | 0x14 | 5u << 8;
  Buffer c(32);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.fence(RingKind::Graphics, 0x123400001000ull, 100, true);
  CHECK(same(got(u), {hdr(0x47, 5), kEop, 0x1000, 0x1234 | 1u << 29, 99, 0, hdr(0x47, 5), kEop, 0x1000, 0x1234 | 1u << 29 | 2u << 24, 100, 0}));
  // 64-bit data (DATA_SEL 2) needs an 8-byte aligned address.
  u.reset();
  u.fence(RingKind::Graphics, 0x2000, 0x100000000ull, true, true);
  CHECK(same(got(u), {hdr(0x47, 5), kEop, 0x2000, 2u << 29, 0xFFFFFFFF, 0, hdr(0x47, 5), kEop, 0x2000, 2u << 29 | 2u << 24, 0, 1}));
  u.reset();
  u.fence(RingKind::Graphics, 0x2004, 1, true, true);
  CHECK(!u.ok());
  // A 32-bit fence cannot carry a sequence above 32 bits.
  u.reset();
  u.fence(RingKind::Graphics, 0x2000, 0x100000000ull, true);
  CHECK(!u.ok());
  // GFX7 compute: RELEASE_MEM, word 2 DATA_SEL | INT_SEL, then the address.
  u.reset();
  u.fence(RingKind::Compute, 0x5600001000ull, 7, true);
  CHECK(same(got(u), {hdr(0x49, 6), kEop, 1u << 29 | 2u << 24, 0x1000, 0x56, 7, 0}));
}

void test_waits_and_semaphores() {
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx7, b.view());
  w.pipeline_sync(RingKind::Graphics, 0x10000, 9);
  w.pipeline_sync(RingKind::Compute, 0x10000, 9);
  // 10.4: function 3, memory bit 4, engine bit 8 (PFP on graphics), interval 4.
  CHECK(same(got(w), {hdr(0x3C, 6), 3 | 1u << 4 | 1u << 8, 0x10000, 0, 9, 0xFFFFFFFF, 4, hdr(0x3C, 6), 3 | 1u << 4, 0x10000, 0, 9, 0xFFFFFFFF, 4}));
  w.reset();
  w.mem_semaphore(0x12345678F8ull, true);
  w.mem_semaphore(0x1000, false, SemaphoreClient::Db, true);
  CHECK(same(got(w), {hdr(0x39, 2), 0x345678F8, 0x12 | 6u << 29, hdr(0x39, 2), 0x1000, 1u << 16 | 2u << 24 | 7u << 29}));
  w.reset();
  w.mem_semaphore(0x1004, true);   // 8-byte alignment
  CHECK(!w.ok());
  w.reset();
  w.cond_exec(0x123400002000ull, 12);
  CHECK(same(got(w), {hdr(0x22, 4), 0x2000, 0x1234, 0, 12}));
  AmdSiPm4Writer v(Generation::Gfx6, b.view());
  v.cond_exec(0x2000, 1);
  CHECK(!v.ok());
  // WAIT_REG_MEM write-wait-write is GFX7 and registers only; the CE cannot wait.
  Pm4WaitRegMem wait;
  wait.write_wait_write = true;
  AmdSiPm4Writer x(Generation::Gfx6, b.view());
  x.wait_reg_mem(wait);
  CHECK(!x.ok());
  AmdSiPm4Writer y(Generation::Gfx7, b.view());
  wait.memory = true;
  y.wait_reg_mem(wait);
  CHECK(!y.ok());
  AmdSiPm4Writer z(Generation::Gfx7, b.view());
  Pm4WaitRegMem ce;
  ce.engine = Pm4Engine::Ce;
  z.wait_reg_mem(ce);
  CHECK(!z.ok());
}

void test_write_data_and_hdp() {
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  const uint32_t data[2] = {0x11, 0x22};
  w.write_data(WriteDestination::Memory, Pm4Engine::Me, 0xAB00001000ull, data);
  w.write_register(Pm4Engine::Pfp, 0x1478, 4);
  // 10.4 word 1: DST_SEL 11:8, write confirm 20, engine 31:30; register addresses in dwords with word 3 = 0.
  CHECK(same(got(w), {hdr(0x37, 5), 1u << 8 | 1u << 20, 0x1000, 0xAB, 0x11, 0x22, hdr(0x37, 4), 1u << 20 | 1u << 30, 0x1478 / 4, 0, 4}));
  // 10.5 GFX6: WRITE_DATA of 1 to HDP_MEM_COHERENCY_FLUSH_CNTL.
  w.reset();
  w.hdp_flush(RingKind::Graphics);
  CHECK(same(got(w), {hdr(0x37, 4), 1u << 20 | 1u << 30, 0x5480 / 4, 0, 1}));
  // GFX6 has no GDS / TC L2 destinations.
  w.reset();
  w.write_data(WriteDestination::Gds, Pm4Engine::Me, 0, data);
  CHECK(!w.ok());
  // GFX7 10.5: write-wait-write on GPU_HDP_FLUSH_REQ / _DONE, equal, engine PFP on graphics, interval 0x20.
  Buffer c(32);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.hdp_flush(RingKind::Graphics, 0);
  u.hdp_flush(RingKind::Compute, hdp_flush_requester_bit(RingKind::Compute, 2, 1));
  CHECK(same(got(u), {hdr(0x3C, 6), 3 | 1u << 6 | 1u << 8, 0x54DC / 4, 0x54E0 / 4, 1, 1, 0x20, hdr(0x3C, 6), 3 | 1u << 6, 0x54DC / 4, 0x54E0 / 4,
                      1u << 7, 1u << 7, 0x20}));
  // Requester bits of 10.5.
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Graphics, 0, 0), 0);
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Compute, 1, 0), 2);
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Compute, 1, 3), 5);
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Compute, 2, 3), 9);
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Compute, 3, 0), 0xFF);
  CHECK_EQ(hdp_flush_requester_bit(RingKind::Compute, 1, 4), 0xFF);
  CHECK_EQ(hdp_flush_sdma_bit(0), 10);
  CHECK_EQ(hdp_flush_sdma_bit(1), 11);
  CHECK_EQ(hdp_flush_sdma_bit(2), 0xFF);
  u.reset();
  u.hdp_flush(RingKind::Compute, 0xFF);
  CHECK(!u.ok());
}

void test_cp_dma() {
  // GFX6 CP_DMA, 0x1FFFFF bytes per packet, CP_SYNC (bit 31) on the last only.
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  const uint64_t bytes = 2 * 0x1FFFFFull + 16;
  w.cp_dma_copy(0x20000000ull, 0x10000000ull, bytes);
  CHECK(w.ok());
  CHECK_EQ(AmdSiPm4Writer::cp_dma_packets(bytes), 3);
  CHECK(same(got(w), {hdr(0x41, 5), 0x10000000, 0, 0x20000000, 0, 0x1FFFFF, hdr(0x41, 5), 0x101FFFFF, 0, 0x201FFFFF, 0, 0x1FFFFF, hdr(0x41, 5),
                      0x103FFFFE, 1u << 31, 0x203FFFFE, 0, 16}));
  // Fill: source select 2 (data) in bits 30:29.
  w.reset();
  w.cp_dma_fill(0x12300000000ull & 0xFFFFFFFFFFull, 0xA5A5A5A5, 64, Pm4Engine::Pfp);
  CHECK(same(got(w), {hdr(0x41, 5), 0xA5A5A5A5, 1u << 31 | 2u << 29 | 1u << 27, 0x00000000, 0x23, 64}));
  // Zero bytes write nothing; a copy running past the 40-bit space is refused.
  w.reset();
  w.cp_dma_copy(0x1000, 0x2000, 0);
  CHECK(w.ok());
  CHECK_EQ(w.position(), 0);
  w.cp_dma_copy((uint64_t{1} << 40) - 8, 0x2000, 16);
  CHECK(!w.ok());
  // GFX7 DMA_DATA, 6 words: control (engine bit 0, CP_SYNC 31), source, destination, byte count.
  Buffer c(32);
  AmdSiPm4Writer u(Generation::Gfx7, c.view());
  u.cp_dma_copy(0x123400000000ull, 0x567800000010ull, 32);
  u.cp_dma_fill(0x3000, 7, 8, Pm4Engine::Pfp);
  CHECK(same(got(u), {hdr(0x50, 6), 1u << 31, 0x10, 0x5678, 0, 0x1234, 32, hdr(0x50, 6), 1u << 31 | 2u << 29 | 1, 7, 0, 0x3000, 0, 8}));
  // Not enough room for all packets: none is written.
  Buffer d(12);
  AmdSiPm4Writer x(Generation::Gfx7, d.view());
  x.cp_dma_copy(0x1000, 0x2000, 0x1FFFFF + 1);
  CHECK(!x.ok());
  CHECK_EQ(x.position(), 0);
}

void test_vm_flush() {
  // 9.4 on the GFX7 graphics ring with the radeon SH_MEM reset.
  Buffer b(128);
  AmdSiPm4Writer w(Generation::Gfx7, b.view());
  w.vm_flush(RingKind::Graphics, 9, 0x40000000ull);
  CHECK(w.ok());
  const uint32_t wr = 1u << 20 | 1u << 30;   // register, confirm, PFP
  Words expected = {hdr(0x37, 4), wr, (0x1438 + 4) / 4, 0, 0x40000};
  const uint32_t sh[6][2] = {{0xE44, 9u << 4}, {0x8C28, 0}, {0x8C34, 0}, {0x8C2C, 1}, {0x8C30, 0}, {0xE44, 0}};
  for (const auto& r : sh) expected.insert(expected.end(), {hdr(0x37, 4), wr, r[0] / 4, 0, r[1]});
  expected.insert(expected.end(), {hdr(0x3C, 6), 3 | 1u << 6 | 1u << 8, 0x54DC / 4, 0x54E0 / 4, 1, 1, 0x20});
  expected.insert(expected.end(), {hdr(0x37, 4), wr, 0x1478 / 4, 0, 1u << 9});
  expected.insert(expected.end(), {hdr(0x3C, 6), 0, 0x1478 / 4, 0, 0, 0, 0x20});
  expected.insert(expected.end(), {hdr(0x42, 1), 0});
  CHECK(same(got(w), expected));
  std::vector<uint32_t> ops;
  CHECK(walk(got(w), &ops));
  CHECK_EQ(ops.size(), 11);
  // GFX6 compute ring: context 2 (VM_CONTEXT0 + 8), the WRITE_DATA HDP flush, no PFP_SYNC_ME, engine ME.
  Buffer c(64);
  AmdSiPm4Writer u(Generation::Gfx6, c.view());
  u.vm_flush(RingKind::Compute, 2, 0x1000);
  CHECK(same(got(u), {hdr(0x37, 4), 1u << 20, (0x153C + 8) / 4, 0, 1, hdr(0x37, 4), 1u << 20, 0x5480 / 4, 0, 1, hdr(0x37, 4), 1u << 20, 0x1478 / 4,
                      0, 1u << 2, hdr(0x3C, 6), 0, 0x1478 / 4, 0, 0, 0, 0x20}));
  // VMID 0 (the kernel's GART context), 16, an unaligned directory: refused.
  for (const uint32_t vmid : {0u, 16u}) {
    u.reset();
    u.vm_flush(RingKind::Compute, vmid, 0x1000);
    CHECK(!u.ok());
  }
  u.reset();
  u.vm_flush(RingKind::Compute, 1, 0x1800);
  CHECK(!u.ok());
}

void test_overflow_is_sticky() {
  // A packet that does not fit is not written, and nothing after it is either.
  Buffer b(5);
  AmdSiPm4Writer w(Generation::Gfx6, b.view());
  w.pfp_sync_me();
  w.surface_sync(1, 2, 3, 4);   // 5 words, 3 left
  CHECK(!w.ok());
  CHECK_EQ(w.position(), 2);
  CHECK_EQ(b.words[2], 0xDEADDEADu);
  w.pfp_sync_me();   // would fit, but the writer has failed
  CHECK_EQ(w.position(), 2);
  w.reset();
  CHECK(w.ok());
  CHECK_EQ(w.position(), 0);
  // Every prefix size of a long stream: either the packet fits whole or the writer fails with the earlier packets intact.
  for (uint32_t size = 0; size < 40; ++size) {
    Buffer c(size);
    AmdSiPm4Writer v(Generation::Gfx7, c.view());
    v.fence(RingKind::Graphics, 0x1000, 5, true);
    v.vm_flush(RingKind::Compute, 3, 0x2000, false, 2);
    v.pad(8);
    CHECK(walk(got(v), nullptr));
    CHECK(v.position() <= size);
    if (v.ok()) CHECK_EQ(v.position() % 8, 0);
  }
  // A body longer than a header can describe.
  Buffer big(0x4100);
  AmdSiPm4Writer x(Generation::Gfx7, big.view());
  std::vector<uint32_t> many(0x4001, 0);
  x.type3(0x10, ArrayView<const uint32_t>(many.data(), many.size()));
  CHECK(!x.ok());
  x.reset();
  x.type0(0x3FFFC, ArrayView<const uint32_t>(many.data(), 2));   // runs past the dword index range
  CHECK(!x.ok());
  x.reset();
  x.type0(0x8500, ArrayView<const uint32_t>(many.data(), 2));
  CHECK(same(got(x), {0x00012140, 0, 0}));
}

void test_constant_engine() {
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Buffer b(64);
    AmdSiPm4Writer w(g, b.view());
    w.increment_ce_counter();
    w.wait_on_ce_counter(true, false);
    w.wait_on_de_counter_diff(3);
    w.increment_de_counter();
    CHECK(w.ok());
    CHECK(same(got(w), {hdr(0x84, 1), 1, hdr(0x86, 1), 1, hdr(0x88, 1), 3, hdr(0x85, 1), 0}));
    w.reset();
    w.wait_on_ce_counter(false, true);
    CHECK(same(got(w), {hdr(0x86, 1), 2}));
    // WRITE_CONST_RAM: byte offset, then the data.
    w.reset();
    const uint32_t data[3] = {7, 8, 9};
    w.write_const_ram(0x100, ArrayView<const uint32_t>(data, 3));
    CHECK(same(got(w), {hdr(0x81, 4), 0x100, 7, 8, 9}));
    w.reset();
    w.write_const_ram(0x8000 - 8, ArrayView<const uint32_t>(data, 3));   // runs past the RAM
    CHECK(!w.ok());
    w.reset();
    w.write_const_ram(2, ArrayView<const uint32_t>(data, 1));
    CHECK(!w.ok());
    // LOAD_CONST_RAM: address low, high, dwords, offset.
    w.reset();
    w.load_const_ram(0x12345600, 16, 0x40);
    CHECK(same(got(w), {hdr(0x80, 4), 0x12345600, 0, 16, 0x40}));
    w.reset();
    w.load_const_ram(0x12345610, 16, 0x40);   // address not 32-byte aligned
    CHECK(!w.ok());
    w.reset();
    w.load_const_ram(0x12345600, 12, 0x40);   // not a multiple of 8 dwords
    CHECK(!w.ok());
    w.reset();
    w.load_const_ram(0x12345600, 8, 0x44);   // offset not 32-byte aligned
    CHECK(!w.ok());
    w.reset();
    w.load_const_ram(0x12345600, 8, 0x8000 - 16);   // beyond the RAM
    CHECK(!w.ok());
    // DUMP_CONST_RAM: offset, dwords, address low, high.
    w.reset();
    w.dump_const_ram(0x20, 5, 0x1'0000'1004ull);
    CHECK(same(got(w), {hdr(0x83, 4), 0x20, 5, 0x00001004, 1}));
    w.reset();
    w.dump_const_ram(0x20, 0, 0x1000);
    CHECK(!w.ok());
    w.reset();
    w.dump_const_ram(0x20, 1, 0x1002);
    CHECK(!w.ok());
    w.reset();
    w.dump_const_ram(0x7FFC, 2, 0x1000);
    CHECK(!w.ok());
  }
}

void test_gds_switch() {
  Buffer b(64);
  AmdSiPm4Writer w(Generation::Gfx7, b.view());
  w.gds_switch(3, 0x100, 0x200, 4, 2, 2, 3);
  CHECK(w.ok());
  // WRITE_DATA to a register: header, control (register, confirm, ME), dword index, 0, value.
  const uint32_t control = 0u << 8 | 1u << 20;
  CHECK(same(got(w), {hdr(0x37, 4), control, (0xCC00 + 24) >> 2, 0, 0x100,
                      hdr(0x37, 4), control, (0xCC04 + 24) >> 2, 0, 0x200,
                      hdr(0x37, 4), control, (0xCC80 + 12) >> 2, 0, (2u << 16) | 4,
                      hdr(0x37, 4), control, (0xCCC0 + 12) >> 2, 0, 0x1C}));
  w.reset();
  w.gds_switch(15, 0, 0, 0, 0, 0, 16);
  CHECK(w.ok());
  CHECK_EQ(got(w).back(), 0xFFFF);
  w.reset();
  w.gds_switch(16, 0, 0, 0, 0, 0, 0);
  CHECK(!w.ok());
  w.reset();
  w.gds_switch(1, 0, 0, 0x10000, 0, 0, 0);
  CHECK(!w.ok());
  w.reset();
  w.gds_switch(1, 0, 0, 0, 0, 10, 7);
  CHECK(!w.ok());
  w.reset();
  w.gds_compute_max_wave_id(0x7FF);
  CHECK(same(got(w), {hdr(0x37, 4), control, 0xCD20 >> 2, 0, 0x7FF}));
  // GFX6 has neither.
  AmdSiPm4Writer x(Generation::Gfx6, b.view());
  x.gds_switch(1, 0, 0, 0, 0, 0, 0);
  CHECK(!x.ok());
  x.reset();
  x.gds_compute_max_wave_id(1);
  CHECK(!x.ok());
  // Not room for all four writes: nothing is written.
  Buffer small(12);
  AmdSiPm4Writer y(Generation::Gfx7, small.view());
  y.gds_switch(1, 1, 1, 1, 1, 1, 1);
  CHECK(!y.ok());
  CHECK_EQ(y.position(), 0);
}

}  // namespace

int main() {
  test_headers_and_padding();
  test_register_packets();
  test_start_up_packets();
  test_indirect_buffers();
  test_cache_flushes();
  test_fences();
  test_waits_and_semaphores();
  test_write_data_and_hdp();
  test_cp_dma();
  test_vm_flush();
  test_overflow_is_sticky();
  test_constant_engine();
  test_gds_switch();
  if (g_failed != 0) {
    printf("AmdSiPm4Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiPm4Test: all passed\n");
  return 0;
}
