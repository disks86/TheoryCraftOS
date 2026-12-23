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

// Host test of the copy-engine packet encoder (docs/Hardware/AMD/SouthernSeaIslands.md 9.3, 9.4, 10.5, 10.8, 10.9 and the SdmaPackets
// companion). Every packet is compared word by word with words written out by hand from the document (not from the generated field
// table); every refusal (alignment, address width, counts, registers, generation) leaves the buffer untouched; every sequence is tried
// at every buffer size below the one it needs; the splits of copies, fills, writes and page-table updates are checked at the limits.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSdmaPackets.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;

struct Buf {
  explicit Buf(Generation g, size_t words = 256) : data(words, 0xA5A5A5A5u), w(g, ArrayView<uint32_t>(data.data(), data.size())) {}
  Words out() const { return Words(data.begin(), data.begin() + w.position()); }
  std::vector<uint32_t> data;
  AmdSiDmaWriter w;
};

bool same(const Words& got, const Words& want) {
  if (got == want) return true;
  printf("  got %zu words:", got.size());
  for (uint32_t v : got) printf(" %08X", v);
  printf("\n  want %zu words:", want.size());
  for (uint32_t v : want) printf(" %08X", v);
  printf("\n");
  return false;
}

template <typename F>
void check_refused(Generation g, F&& emit) {
  Buf b(g);
  b.w.nop();
  emit(b.w);
  CHECK(!b.w.ok());
  CHECK_EQ(b.w.position(), 1);
  CHECK_EQ(b.data[1], 0xA5A5A5A5u);
  b.w.nop();   // a failed writer writes nothing more
  CHECK_EQ(b.w.position(), 1);
}

// The sequence needs `words`; every smaller buffer refuses it whole.
template <typename F>
void check_sizes(Generation g, uint32_t words, F&& emit) {
  for (uint32_t size = 0; size < words; ++size) {
    std::vector<uint32_t> data(size + 1, 0x5A5A5A5Au);
    AmdSiDmaWriter w(g, ArrayView<uint32_t>(data.data(), size));
    emit(w);
    CHECK(!w.ok());
    CHECK_EQ(w.position(), 0);
    for (uint32_t v : data) CHECK_EQ(v, 0x5A5A5A5Au);
  }
  std::vector<uint32_t> data(words);
  AmdSiDmaWriter w(g, ArrayView<uint32_t>(data.data(), words));
  emit(w);
  CHECK(w.ok());
  CHECK_EQ(w.position(), words);
}

constexpr Generation G6 = Generation::Gfx6;
constexpr Generation G7 = Generation::Gfx7;

// --- GFX6 (10.8, 9.3) ---------------------------------------------------------------------------------------------------------------

void test_gfx6_packets() {
  {
    Buf b(G6);
    b.w.nop();
    b.w.trap();
    CHECK(same(b.out(), {0xF0000000u, 0x70000000u}));
  }
  {
    Buf b(G6);
    const uint32_t data[2] = {0x11111111, 0x22222222};
    b.w.write(0x1234567890ull, data);
    CHECK(same(b.out(), {0x20000002u, 0x34567890u, 0x12u, 0x11111111u, 0x22222222u}));
  }
  {
    // Word aligned: count in words.
    Buf b(G6);
    b.w.copy_packet(0x1000001000ull, 0x2000002000ull, 0x100);
    CHECK(same(b.out(), {0x30000040u, 0x00001000u, 0x00002000u, 0x10u, 0x20u}));
  }
  {
    // Byte aligned (b = 1): count in bytes, addresses unmasked.
    Buf b(G6);
    b.w.copy_packet(0x1001, 0xAB00002002ull, 3);
    CHECK(same(b.out(), {0x34000003u, 0x1001u, 0x2002u, 0u, 0xABu}));
    b.w.reset();
    b.w.copy_packet(0x1000, 0x2000, 6);   // aligned addresses, size not a multiple of 4
    CHECK(same(b.out(), {0x34000006u, 0x1000u, 0x2000u, 0u, 0u}));
  }
  {
    Buf b(G6);
    b.w.fill_packet(0xAB00000100ull, 0x55, 16);
    CHECK(same(b.out(), {0xD0000004u, 0x100u, 0x55u, 0xAB0000u}));
  }
  {
    Buf b(G6);
    b.w.fence(0x12345678ACull, 0xCAFE);
    b.w.semaphore(0x5000, true);
    b.w.semaphore(0x5004, false);
    CHECK(same(b.out(), {0x60000000u, 0x345678ACu, 0x12u, 0xCAFEu, 0x50400000u, 0x5000u, 0u, 0x50000000u, 0x5004u, 0u}));
  }
  {
    Buf b(G6);
    b.w.srbm_write(0x5480, 1);
    b.w.srbm_write(0x3FFFC, 7);
    CHECK(same(b.out(), {0x90000000u, 0x000F1520u, 1u, 0x90000000u, 0x000FFFFFu, 7u}));
  }
  {
    // 10.8: INDIRECT_BUFFER ends on an 8-word boundary: from position 0 five NOPs, then header with VMID << 20, address & ~0x1F,
    // length << 12 | address high.
    Buf b(G6);
    b.w.indirect_buffer(0x1234567800ull, 16, 3);
    CHECK(same(b.out(), {0xF0000000u, 0xF0000000u, 0xF0000000u, 0xF0000000u, 0xF0000000u, 0x40300000u, 0x34567800u, 0x00010012u}));
    // Already at 5: no padding; at 6: seven NOPs.
    b.w.reset();
    for (int i = 0; i < 5; ++i) b.w.nop();
    b.w.indirect_buffer(0x20, 0xFFFFF, 15);
    CHECK_EQ(b.w.position(), 8);
    CHECK_EQ(b.data[5], 0x40F00000u);
    CHECK_EQ(b.data[7], 0xFFFFF000u);
    b.w.reset();
    for (int i = 0; i < 6; ++i) b.w.nop();
    b.w.indirect_buffer(0x40, 8, 0);
    CHECK_EQ(b.w.position(), 16);
    CHECK_EQ(b.data[13], 0x40000000u);
  }
  {
    // 9.3 page-table generate: (2 << 28) | (1 << 26) | (1 << 21) | 2 * count, destination, flags, value, increment.
    Buf b(G6);
    b.w.generate_ptes_packet(0x8800001000ull, 3, 0x10000000ull, 0x1000, 0x71);
    CHECK(same(b.out(), {0x24200006u, 0x00001000u, 0x88u, 0x71u, 0u, 0x10000000u, 0u, 0x1000u, 0u}));
  }
  {
    // 10.8 fence: FENCE, TRAP, SRBM_WRITE of 1 to HDP_MEM_COHERENCY_FLUSH_CNTL.
    Buf b(G6);
    b.w.fence_sequence(1, 0x2000, 9, true);
    CHECK(same(b.out(), {0x60000000u, 0x2000u, 0u, 9u, 0x70000000u, 0x90000000u, 0x000F1520u, 1u}));
    b.w.reset();
    b.w.fence_sequence(0, 0x2000, 9, false);
    CHECK(same(b.out(), {0x60000000u, 0x2000u, 0u, 9u, 0x90000000u, 0x000F1520u, 1u}));
  }
  {
    // 9.4 DMA form on GFX6: base register (VMID 5: 0x153C + 20 = 0x1550), HDP flush, invalidate. VMID 9: 0x1438 + 4.
    Buf b(G6);
    b.w.vm_flush(0, 5, 0x123456000ull);
    CHECK(same(b.out(), {0x90000000u, 0x000F0554u, 0x123456u, 0x90000000u, 0x000F1520u, 1u, 0x90000000u, 0x000F051Eu, 0x20u}));
    b.w.reset();
    b.w.vm_flush(1, 9, 0x1000, false);
    CHECK_EQ(b.data[1], 0x000F0000u | (0x143C >> 2));
    CHECK_EQ(b.data[8], 0x200u);
  }
  {
    Buf b(G6);
    b.w.nop();
    b.w.pad();
    CHECK_EQ(b.w.position(), 8);
    for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(b.data[i], 0xF0000000u);
    b.w.pad();
    CHECK_EQ(b.w.position(), 8);
  }
}

void test_gfx6_refusals() {
  const uint32_t one[1] = {1};
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.write(0x1002, one); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.write(1ull << 40, one); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.copy_packet(0, 0, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.copy_packet(0, 0, 0xFFFF9); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.copy_packet((1ull << 40) - 2, 0, 4); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.fill_packet(0x1000, 0, 6); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.fill_packet(0x1002, 0, 8); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.fill_packet(0x1000, 0, 0xFFFFC); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1010, 8, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1000, 0, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1000, 0x100000, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1000, 8, 16); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.fence(0x1001, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.semaphore(0x1000, true, true); });   // O and M are GFX7's
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.srbm_write(0x40000, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.srbm_write(0x5482, 0); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(SdmaPollRegMem{}); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.cond_exec(0x1000, 4); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.timestamp(SdmaTimestamp::GetLocal, 0x1000); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1004, 1, 0, 0x1000, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1000, 0, 0, 0x1000, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1000, kDmaGfx6PteMaxEntries + 1, 0, 0x1000, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1000, 1, 0, 1ull << 32, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes(0x1000, 1, 0x1001, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.generate_ptes(0x1000, 2, (1ull << 40) - 0x1000, 1); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.vm_flush(0, 0, 0x1000); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.vm_flush(0, 16, 0x1000); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.vm_flush(2, 1, 0x1000); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.vm_flush(0, 1, 0x1800); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.hdp_flush(2); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.pad(3); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.copy(0, 1ull << 40, 4); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.fill(0, 0, 6); });
  check_refused(G6, [&](AmdSiDmaWriter& w) { w.copy_ptes(0x1000, 0x1004, 1); });
  // A write that runs past the 40-bit space.
  {
    Buf b(G6);
    const uint32_t two[2] = {1, 2};
    b.w.write((1ull << 40) - 4, two);
    CHECK(!b.w.ok());
    CHECK_EQ(b.w.position(), 0);
  }
  // Nothing at all for empty sequences.
  Buf b(G6);
  b.w.copy(0, 0, 0);
  b.w.fill(0, 0, 0);
  b.w.write_words(0, ArrayView<const uint32_t>());
  b.w.write_ptes(0, ArrayView<const uint64_t>());
  b.w.generate_ptes(0, 0, 0, 0);
  b.w.copy_ptes(0, 0, 0);
  CHECK(b.w.ok());
  CHECK_EQ(b.w.position(), 0);
}

// --- GFX7 (10.9, SdmaPackets companion, 9.3) ----------------------------------------------------------------------------------------

void test_gfx7_packets() {
  {
    Buf b(G7);
    b.w.nop();
    b.w.trap();
    CHECK(same(b.out(), {0u, 6u}));
  }
  {
    Buf b(G7);
    const uint32_t data[3] = {7, 8, 9};
    b.w.write(0xABCD12345678ull, data);
    CHECK(same(b.out(), {2u, 0x12345678u, 0xABCDu, 3u, 7u, 8u, 9u}));
  }
  {
    // COPY linear: header, byte count, 0, source low, high, destination low, high.
    Buf b(G7);
    b.w.copy_packet(0x500000001ull, 0x600000003ull, 5);
    CHECK(same(b.out(), {1u, 5u, 0u, 3u, 6u, 1u, 5u}));
  }
  {
    // CONSTANT_FILL with dword fill size (2 << 30), byte count.
    Buf b(G7);
    b.w.fill_packet(0x100000040ull, 0xDEAD, 64);
    CHECK(same(b.out(), {0x8000000Bu, 0x40u, 1u, 0xDEADu, 64u}));
  }
  {
    // INDIRECT_BUFFER: NOPs (0) until position & 7 == 4, header 4 | VMID << 16, address & ~0x1F, high, length.
    Buf b(G7);
    b.w.nop();
    b.w.indirect_buffer(0x7700001000ull, 0x40, 9);
    CHECK(same(b.out(), {0u, 0u, 0u, 0u, 0x00090004u, 0x1000u, 0x77u, 0x40u}));
    b.w.reset();
    for (int i = 0; i < 5; ++i) b.w.nop();
    b.w.indirect_buffer(0x20, 8, 0);
    CHECK_EQ(b.w.position(), 16);
    CHECK_EQ(b.data[12], 4u);
  }
  {
    Buf b(G7);
    b.w.fence(0x900000010ull, 0x77);
    CHECK(same(b.out(), {5u, 0x10u, 9u, 0x77u}));
  }
  {
    // SEMAPHORE extra bits: O bit 13 (header 29), S bit 14 (30), M bit 15 (31); address & ~7.
    Buf b(G7);
    b.w.semaphore(0x100000008ull, true);
    b.w.semaphore(0x10, false, true, true);
    CHECK(same(b.out(), {0x40000007u, 8u, 1u, 0xA0000007u, 0x10u, 0u}));
  }
  {
    // SRBM_WRITE: extra bits 0xF000 (byte enables), register >> 2, value.
    Buf b(G7);
    b.w.srbm_write(0x1478, 0x10);
    CHECK(same(b.out(), {0xF000000Eu, 0x51Eu, 0x10u}));
  }
  {
    // 10.5 SDMA HDP flush: POLL_REG_MEM operation 1 << 10, function 3 << 12 (extra bits), GPU_HDP_FLUSH_DONE >> 2, _REQ >> 2,
    // reference = mask = 1 << (10 + engine), (0xFFF << 16) | 10.
    Buf b(G7);
    b.w.hdp_flush(0);
    b.w.hdp_flush(1);
    CHECK(same(b.out(), {0x34000008u, 0x54E0u >> 2, 0x54DCu >> 2, 0x400u, 0x400u, 0x0FFF000Au,
                         0x34000008u, 0x54E0u >> 2, 0x54DCu >> 2, 0x800u, 0x800u, 0x0FFF000Au}));
  }
  {
    // A memory poll (bit 15 of the extra bits = header bit 31), function >=.
    Buf b(G7);
    SdmaPollRegMem p;
    p.memory = true;
    p.function = DmaPollFunction::GreaterEqual;
    p.address = 0x300000100ull;
    p.reference = 5;
    p.mask = 0xFF;
    p.retry_count = 3;
    p.interval = 0x20;
    b.w.poll_reg_mem(p);
    CHECK(same(b.out(), {0xD0000008u, 0x100u, 3u, 5u, 0xFFu, 0x00030020u}));
  }
  {
    Buf b(G7);
    b.w.cond_exec(0x200000040ull, 0x3FFF);
    b.w.timestamp(SdmaTimestamp::GetGlobal, 0x400000108ull);
    b.w.timestamp(SdmaTimestamp::GetLocal, 0x8);
    b.w.timestamp(SdmaTimestamp::SetLocal, 0x1122334455667788ull);
    CHECK(same(b.out(), {9u, 0x40u, 2u, 0x3FFFu, 0x20Du, 0x108u, 4u, 0x10Du, 8u, 0u, 0x0Du, 0x55667788u, 0x11223344u}));
  }
  {
    // 9.3 GENERATE_PTE_PDE: header 12, destination, flags, value, increment, count.
    Buf b(G7);
    b.w.generate_ptes_packet(0x100002000ull, 0x7FFFF, 0x4000000000ull, 0x1000, 0x61);
    CHECK(same(b.out(), {12u, 0x2000u, 1u, 0x61u, 0u, 0u, 0x40u, 0x1000u, 0u, 0x7FFFFu}));
  }
  {
    // 10.9 fence: FENCE, TRAP, HDP flush with the engine's bit.
    Buf b(G7);
    b.w.fence_sequence(1, 0x3000, 2, true);
    CHECK(same(b.out(), {5u, 0x3000u, 0u, 2u, 6u, 0x34000008u, 0x1538u, 0x1537u, 0x800u, 0x800u, 0x0FFF000Au}));
  }
  {
    // 9.4 DMA form on GFX7 (radeon): base, SRBM_GFX_CNTL VMID select, SH_MEM_BASES 0, SH_MEM_CONFIG 0, APE1 base 1, APE1 limit 0,
    // SRBM_GFX_CNTL 0, HDP flush, invalidate, POLL_REG_MEM on VM_INVALIDATE_REQUEST (always, 0, 0, (0xFFF << 16) | 10).
    Buf b(G7);
    b.w.vm_flush(0, 3, 0x40000000ull);
    const Words want = {0xF000000Eu, 0x1548u >> 2, 0x40000u,
                        0xF000000Eu, 0xE44u >> 2, 3u << 4,
                        0xF000000Eu, 0x8C28u >> 2, 0u,
                        0xF000000Eu, 0x8C34u >> 2, 0u,
                        0xF000000Eu, 0x8C2Cu >> 2, 1u,
                        0xF000000Eu, 0x8C30u >> 2, 0u,
                        0xF000000Eu, 0xE44u >> 2, 0u,
                        0x34000008u, 0x1538u, 0x1537u, 0x400u, 0x400u, 0x0FFF000Au,
                        0xF000000Eu, 0x51Eu, 8u,
                        8u, 0x51Eu, 0u, 0u, 0u, 0x0FFF000Au};
    CHECK(same(b.out(), want));
    b.w.reset();
    b.w.vm_flush(1, 15, 0x1000, false);
    CHECK_EQ(b.w.position(), 3 + 6 + 3 + 6);
    CHECK_EQ(b.data[1], (0x1438u + 4 * 7) >> 2);
  }
}

void test_gfx7_refusals() {
  const uint32_t one[1] = {1};
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.write(0x1001, one); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.write(1ull << 48, one); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.copy_packet(0, 0, 0x1FFFF9); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.copy_packet(0, (1ull << 48) - 1, 2); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.fill_packet(0, 0, 0x200000); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1008, 8, 0); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.semaphore(0x1004, true); });   // 8-aligned on GFX7
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.srbm_write(0x40000, 0); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.cond_exec(0x1000, 0); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.cond_exec(0x1000, 0x4000); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.cond_exec(0x1002, 1); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.timestamp(SdmaTimestamp::GetLocal, 0x1004); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.timestamp(static_cast<SdmaTimestamp>(3), 0x1000); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1000, kSdmaPteMaxEntries + 1, 0, 0x1000, 1); });
  check_refused(G7, [&](AmdSiDmaWriter& w) { w.generate_ptes_packet(0x1000, 1, 0, 0x1000, 1ull << 32); });
  {
    SdmaPollRegMem p;
    p.address = 0x40000;
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.address = 0x1000;
    p.second_register = 0x2000;   // a second register without write-wait-write
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.second_register = 0;
    p.retry_count = 0x1000;
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.retry_count = 1;
    p.interval = 0x10000;
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.interval = 1;
    p.memory = true;
    p.write_wait_write = true;
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.write_wait_write = false;
    p.address = 0x1002;
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
    p.address = 0x1000;
    p.function = static_cast<DmaPollFunction>(7);
    check_refused(G7, [&](AmdSiDmaWriter& w) { w.poll_reg_mem(p); });
  }
}

// --- Splits at the limits -----------------------------------------------------------------------------------------------------------

void test_splits() {
  {
    // GFX6 copy: 0xFFFF8-byte packets, word form, addresses advanced (crossing 4 GiB in the source).
    const uint64_t bytes = 2 * 0xFFFF8ull + 12;
    CHECK_EQ(AmdSiDmaWriter::copy_packets(G6, bytes), 3);
    Buf b(G6);
    b.w.copy(0x10000000ull, 0xFFFFF000ull, bytes);
    CHECK(b.w.ok());
    CHECK_EQ(b.w.position(), 15);
    CHECK(same(Words(b.data.begin(), b.data.begin() + 15),
               {0x3003FFFEu, 0x10000000u, 0xFFFFF000u, 0u, 0u,
                0x3003FFFEu, 0x100FFFF8u, 0x000FEFF8u, 0u, 1u,
                0x30000003u, 0x101FFFF0u, 0x001FEFF0u, 0u, 1u}));
  }
  {
    // GFX7 copy: 0x1FFFF8-byte packets.
    Buf b(G7);
    b.w.copy(0x1000, 0x2000, 0x1FFFF8ull + 1);
    CHECK(same(b.out(), {1u, 0x1FFFF8u, 0u, 0x2000u, 0u, 0x1000u, 0u, 1u, 1u, 0u, 0x201FF8u, 0u, 0x201FF8u - 0x1000u, 0u}));
  }
  {
    // Fills.
    Buf b(G6);
    b.w.fill(0x100, 0xFF, 0xFFFF8ull + 4);
    CHECK(same(b.out(), {0xD003FFFEu, 0x100u, 0xFFu, 0u, 0xD0000001u, 0x100u + 0xFFFF8u, 0xFFu, 0u}));
    Buf c(G7);
    c.w.fill(0x100, 0xFF, 0x1FFFF8ull * 2);
    CHECK_EQ(c.w.position(), 10);
    CHECK_EQ(c.data[6], 0x100u + 0x1FFFF8u);
    CHECK_EQ(c.data[9], 0x1FFFF8u);
  }
  {
    // GFX6 writes split at 0xFFFFE words; whole entries for PTE writes.
    std::vector<uint32_t> data(0xFFFFEu + 1, 0x33);
    std::vector<uint32_t> out(0xFFFFEu + 1 + 6 + 8);
    AmdSiDmaWriter w(G6, ArrayView<uint32_t>(out.data(), out.size()));
    w.write_words(0x1000, ArrayView<const uint32_t>(data.data(), data.size()));
    CHECK(w.ok());
    CHECK_EQ(w.position(), 0xFFFFEu + 1 + 6);
    CHECK_EQ(out[0], 0x200FFFFEu);
    CHECK_EQ(out[3 + 0xFFFFE], 0x20000001u);
    CHECK_EQ(out[4 + 0xFFFFE], 0x1000u + 4 * 0xFFFFEu);
  }
  {
    std::vector<uint64_t> entries(0x7FFFF + 2);
    for (uint64_t i = 0; i < entries.size(); ++i) entries[i] = 0x100000000ull * i + i;
    std::vector<uint32_t> out(entries.size() * 2 + 8);
    AmdSiDmaWriter w(G6, ArrayView<uint32_t>(out.data(), out.size()));
    w.write_ptes(0x8000, ArrayView<const uint64_t>(entries.data(), entries.size()));
    CHECK(w.ok());
    CHECK_EQ(w.position(), entries.size() * 2 + 6);
    CHECK_EQ(out[0], 0x200FFFFEu);       // 0x7FFFF entries, 0xFFFFE words
    CHECK_EQ(out[3], 0u);
    CHECK_EQ(out[5], 1u);                 // entry 1 low
    CHECK_EQ(out[6], 1u);                 // entry 1 high
    const uint32_t second = 3 + 0xFFFFE;
    CHECK_EQ(out[second], 0x20000004u);  // the last 2 entries
    CHECK_EQ(out[second + 1], 0x8000u + 8 * 0x7FFFFu);
    CHECK_EQ(out[second + 3], 0x7FFFFu);
    CHECK_EQ(out[second + 4], 0x7FFFFu);
  }
  {
    // GFX7 PTE writes: one WRITE for a few entries, low word first.
    Buf b(G7);
    const uint64_t e[2] = {0x1122334455667788ull, 0x99AABBCC00000001ull};
    b.w.write_ptes(0x100000000ull, e);
    CHECK(same(b.out(), {2u, 0u, 1u, 4u, 0x55667788u, 0x11223344u, 0x00000001u, 0x99AABBCCu}));
  }
  {
    // Generated entries split at the limit, the value advanced by count pages.
    Buf b(G6);
    b.w.generate_ptes(0x10000, kDmaGfx6PteMaxEntries + 5, 0x200000000ull, 0x73);
    CHECK_EQ(b.w.position(), 18);
    CHECK_EQ(b.data[0], 0x24200000u | 0xFFFFEu);
    CHECK_EQ(b.data[9], 0x24200000u | 10u);
    CHECK_EQ(b.data[10], 0x10000u + 8 * kDmaGfx6PteMaxEntries);
    const uint64_t v = 0x200000000ull + uint64_t{kDmaGfx6PteMaxEntries} * 4096;
    CHECK_EQ(b.data[14], static_cast<uint32_t>(v));
    CHECK_EQ(b.data[15], static_cast<uint32_t>(v >> 32));
    CHECK_EQ(b.data[12], 0x73u);
    Buf c(G7);
    c.w.generate_ptes(0x10000, 1, 0x5000, 0x61);
    CHECK(same(c.out(), {12u, 0x10000u, 0u, 0x61u, 0u, 0x5000u, 0u, 0x1000u, 0u, 1u}));
  }
  {
    // Copied entries are a COPY of 8 bytes each.
    Buf b(G7);
    b.w.copy_ptes(0x1000, 0x2000, 4);
    CHECK(same(b.out(), {1u, 32u, 0u, 0x2000u, 0u, 0x1000u, 0u}));
  }
}

void test_sizes() {
  const uint32_t data[3] = {1, 2, 3};
  for (Generation g : {G6, G7}) {
    const bool six = g == G6;
    check_sizes(g, six ? 6 : 7, [&](AmdSiDmaWriter& w) { w.write(0x1000, data); });
    check_sizes(g, six ? 5 : 7, [&](AmdSiDmaWriter& w) { w.copy_packet(0x1000, 0x2000, 64); });
    check_sizes(g, six ? 10 : 14, [&](AmdSiDmaWriter& w) { w.copy(0x1000, 0x2000, (six ? 0xFFFF8 : 0x1FFFF8) + 4); });
    check_sizes(g, six ? 8 : 10, [&](AmdSiDmaWriter& w) { w.fill(0x1000, 0, (six ? 0xFFFF8 : 0x1FFFF8) + 4); });
    check_sizes(g, 8, [&](AmdSiDmaWriter& w) { w.indirect_buffer(0x1000, 8, 1); });
    check_sizes(g, six ? 8 : 11, [&](AmdSiDmaWriter& w) { w.fence_sequence(0, 0x1000, 1, true); });
    check_sizes(g, six ? 9 : 36, [&](AmdSiDmaWriter& w) { w.vm_flush(0, 1, 0x1000); });
    check_sizes(g, 3, [&](AmdSiDmaWriter& w) { w.srbm_write(0x1000, 1); });
    check_sizes(g, six ? 9 : 10, [&](AmdSiDmaWriter& w) { w.generate_ptes(0x1000, 2, 0, 1); });
    check_sizes(g, six ? 7 : 8, [&](AmdSiDmaWriter& w) { const uint64_t e[2] = {1, 2}; w.write_ptes(0x1000, e); });
  }
  check_sizes(G7, 6, [&](AmdSiDmaWriter& w) { w.hdp_flush(1); });
  check_sizes(G7, 4, [&](AmdSiDmaWriter& w) { w.cond_exec(0x1000, 2); });
  check_sizes(G7, 3, [&](AmdSiDmaWriter& w) { w.timestamp(SdmaTimestamp::GetLocal, 0x1000); });
}

// The generated field table agrees with the layouts the encoder is checked against above (a regeneration that moved a field fails here).
void test_generated_fields() {
  CHECK_EQ(sdma::copy_linear::kCount.shift, 0);
  CHECK_EQ(sdma::copy_linear::kCount.width, 22);
  CHECK_EQ(sdma::constant_fill::kFillsize.shift, 30);
  CHECK_EQ(sdma::semaphore::kSignal.shift, 30);
  CHECK_EQ(sdma::poll_regmem::kFunc.shift, 28);
  CHECK_EQ(sdma::poll_regmem::kRetryCount.width, 12);
  CHECK_EQ(sdma::indirect::kVmid.shift, 16);
  CHECK_EQ(sdma::indirect::kWords, 4);           // SDMA 2.0: no CSA words
  CHECK_EQ(sdma::trap::kWords, 1);               // SDMA 2.0: header only
  CHECK_EQ(sdma::cond_exe::kExecCount.word, 3);  // SDMA 2.0: no REFERENCE word
  CHECK_EQ(sdma::copy_t2t::kSrcZ.width, 12);     // SDMA 2.0: 12-bit z
  CHECK_EQ(sdma::copy_t2t::kDstElementSize.word, 12);
  CHECK_EQ(sdma::copy_tiled_subwin::kRectZ.width, 12);
  CHECK_EQ(sdma::timestamp_get::kWriteAddr313.shift, 3);
  CHECK(sdma::copy_linear::kSrcAddr310.fits(0xFFFFFFFFu));
  CHECK(!sdma::copy_linear::kCount.fits(1u << 22));
}

}  // namespace

int main() {
  test_gfx6_packets();
  test_gfx6_refusals();
  test_gfx7_packets();
  test_gfx7_refusals();
  test_splits();
  test_sizes();
  test_generated_fields();
  if (g_failed != 0) {
    printf("AmdSiDmaPacketsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDmaPacketsTest: all passed\n");
  return 0;
}
