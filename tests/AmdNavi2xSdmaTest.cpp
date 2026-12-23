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

// Test of the SDMA 5.2 engines of GC 10.3 (docs/Hardware/AMD/Navi2x.md 10.3, 5.2, 4.1; Navi1x.md 10.8): every packet the writer makes,
// word by word against values worked out by hand from the 10.3 table and Navi2x.Packets.md 2.1 / 2.2 (not from the generated header),
// the cache-policy extension, the 5.2 copy and fill limits, the copy splitting, padding and ring wrap-around, and every refusal; the
// engine start on Navi 21 (four instances, instances 2 and 3 in GC segment 2) against a register model, the order of the ring steps,
// SDMA0_UTCL1_PAGE with LLC_NOALLOC, the virtual-function variant, the ring test and preemption through a model engine that executes the
// ring when its doorbell is written, the Van Gogh write-pointer workaround and GFXOFF hold, the per-instance reset with the frozen and
// the STATUS1 fallback, the SDMA MQD, and the failure paths (bad rings, dead device, a refused doorbell range, a full ring, time-outs).
// One case submits from four threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdma.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// ------------------------------------------------------------------------------------------------------------------------------------
// Writer
// ------------------------------------------------------------------------------------------------------------------------------------

std::vector<uint32_t> buffer(uint32_t words) { return std::vector<uint32_t>(words, 0xA5A5A5A5u); }
ArrayView<uint32_t> view(std::vector<uint32_t>& v) { return ArrayView<uint32_t>(v.data(), v.size()); }

void test_basic_packets() {
  std::vector<uint32_t> b = buffer(64);
  {
    AmdNavi2xSdmaWriter w(view(b));
    w.nop(3);
    CHECK(w.ok());
    CHECK_EQ(w.written(), 3);
    CHECK_EQ(b[0], 0x00020000u);   // count = 2 words after the header, in [29:16]
    CHECK_EQ(b[1], 0);
    CHECK_EQ(b[2], 0);
    w.nop(0);
    CHECK_EQ(w.written(), 3);
  }
  {
    // INDIRECT from position 0: (2 - 0) & 7 = 2 NOP words first, so that the 6-word packet ends on word 8.
    b = buffer(64);
    AmdNavi2xSdmaWriter w(view(b));
    w.indirect(0x0000001234567800ull, 0x40, 5, 0x0000000ABCDEF000ull, true);
    CHECK(w.ok());
    CHECK_EQ(w.written(), 8);
    CHECK_EQ(b[0], 0x00010000u);
    CHECK_EQ(b[2], 0x80050004u);   // opcode 4, vmid [19:16], priv bit 31
    CHECK_EQ(b[3], 0x34567800u);
    CHECK_EQ(b[4], 0x12u);
    CHECK_EQ(b[5], 0x40u);
    CHECK_EQ(b[6], 0xBCDEF000u);
    CHECK_EQ(b[7], 0x0Au);
  }
  {
    // From position 5: (2 - 5) & 7 = 5 NOP words; the packet then ends at 16.
    b = buffer(64);
    AmdNavi2xSdmaWriter w(view(b));
    w.nop(5);
    w.indirect(0x1000, 8, 0);
    CHECK(w.ok());
    CHECK_EQ(w.written(), 16);
    CHECK_EQ(b[5], 0x00040000u);
    CHECK_EQ(b[10], 0x00000004u);
  }
  {
    b = buffer(64);
    AmdNavi2xSdmaWriter w(view(b));
    w.fence32(0x0000000200001000ull, 0x55);
    CHECK_EQ(b[0], 0x00030005u);   // FENCE, MTYPE 3 in [18:16], no cache policy
    CHECK_EQ(b[1], 0x00001000u);
    CHECK_EQ(b[2], 0x2u);
    CHECK_EQ(b[3], 0x55u);
    w.fence(0x3000, 0x1122334455667788ull, true, true);
    CHECK(w.ok());
    CHECK_EQ(w.written(), 14);
    CHECK_EQ(b[5], 0x3000u);
    CHECK_EQ(b[7], 0x55667788u);
    CHECK_EQ(b[9], 0x3004u);
    CHECK_EQ(b[11], 0x11223344u);
    CHECK_EQ(b[12], 0x00000006u);   // TRAP
    CHECK_EQ(b[13], 0);
  }
  {
    b = buffer(64);
    AmdNavi2xSdmaWriter w(view(b));
    w.poll_register(0x1234, 0x10, 0x30, SdmaPollFunction::kEqual, 10, 0xFFF);
    CHECK_EQ(b[0], 0x30000008u);   // FUNC 3 in [30:28], register poll
    CHECK_EQ(b[1], 0x1234u << 2);
    CHECK_EQ(b[2], 0);
    CHECK_EQ(b[3], 0x10u);
    CHECK_EQ(b[4], 0x30u);
    CHECK_EQ(b[5], 0x0FFF000Au);
    w.pipeline_sync(0x8000, 7);
    CHECK_EQ(b[6], 0xB0000008u);   // MEM_POLL bit 31
    CHECK_EQ(b[7], 0x8000u);
    CHECK_EQ(b[9], 7u);
    CHECK_EQ(b[10], 0xFFFFFFFFu);
    CHECK_EQ(b[11], 0x0FFF0004u);
    w.register_write(0x1FC00, 0xDEAD);
    CHECK_EQ(b[12], 0xF000000Eu);   // SRBM_WRITE, byte enable 0xF in [31:28]
    CHECK_EQ(b[13], 0x1FC00u);
    CHECK_EQ(b[14], 0xDEADu);
    CHECK(w.ok());
  }
}

void test_hdp_gcr_vm() {
  std::vector<uint32_t> b = buffer(64);
  AmdNavi2xSdmaWriter w(view(b));
  // Instance 1: reference = mask = SDMA0 << 1 (SDMA0 is bit 10 of the NBIO flush registers).
  w.hdp_flush(1, 0x00DF, 0x00DE, 1u << 10, 0x1FC00);
  CHECK_EQ(b[0], 0x34000008u);   // HDP_FLUSH bit 26, FUNC 3
  CHECK_EQ(b[1], 0x00DFu << 2);
  CHECK_EQ(b[2], 0x00DEu << 2);
  CHECK_EQ(b[3], 0x800u);
  CHECK_EQ(b[4], 0x800u);
  CHECK_EQ(b[5], 0x0FFF000Au);
  // Instances 2 and 3: a register write of 0 to the remapped HDP flush register.
  w.hdp_flush(3, 0x00DF, 0x00DE, 1u << 10, 0x1FC00);
  CHECK_EQ(b[6], 0xF000000Eu);
  CHECK_EQ(b[7], 0x1FC00u);
  CHECK_EQ(b[8], 0u);
  CHECK(w.ok());
  // The kernel flush: GL2_INV 14 | GL2_WB 15 | GLM_INV 5 | GL1_INV 9 | GLV_INV 8 | GLK_INV 7 | GLI_INV = 1 -> 0xC3A1.
  CHECK_EQ(kSdmaKernelGcrControl, 0xC3A1u);
  w.cache_flush();
  CHECK_EQ(b[9], 0x00000011u);
  CHECK_EQ(b[10], 0u);
  CHECK_EQ(b[11], 0xC3A10000u);
  CHECK_EQ(b[12], 0u);
  CHECK_EQ(b[13], 0u);
  // A range with a control value above 16 bits (RANGE_IS_PA, bit 18) and a VMID.
  w.gcr(0x0000123456789A80ull, 0x0000ABCDEF012300ull, (1u << 18) | 0x8000, 9);
  CHECK_EQ(b[15], 0x56789A80u);
  CHECK_EQ(b[16], 0x80001234u);
  CHECK_EQ(b[17], 0xEF012304u);   // limit [31:7] and control [18:16] = 4 in [2:0]
  CHECK_EQ(b[18], 0x0900ABCDu);   // limit [47:32], VMID [27:24]
  CHECK(w.ok());
  // VM flush: the two base writes, then the invalidation through engine 17 for VMID 3.
  w.vm_flush(0x1A00, 0x1A01, 0x0000008000ABC001ull, 17, 0x00F80008, 3);
  CHECK_EQ(b[19], 0xF000000Eu);
  CHECK_EQ(b[20], 0x1A00u);
  CHECK_EQ(b[21], 0x00ABC001u);
  CHECK_EQ(b[24], 0x80u);
  CHECK_EQ(b[25], 0x1F110408u);   // POLL_REGMEM, sub-opcode 4, GFX engine 17 [20:16], MM engine 0x1F [28:24]
  CHECK_EQ(b[26], 0x00F80008u);
  CHECK_EQ(b[27], 0xFFFFFFFFu);
  CHECK_EQ(b[28], 0x001F0008u);   // ack 1 << 3, range high 0x1F
  CHECK(w.ok());
}

void test_cache_policy_packets() {
  std::vector<uint32_t> b = buffer(96);
  AmdNavi2xSdmaWriter w(view(b), SdmaCachePolicy::kernel());
  CHECK_EQ(sdma_cache::kKernelRead, 6);
  CHECK_EQ(sdma_cache::kKernelWrite, 7);
  w.fence32(0x1000, 1);
  CHECK_EQ(b[0], 0x17030005u);   // CPV 28, CP 7 in [26:24]
  w.poll_memory(0x2000, 1, 1, SdmaPollFunction::kEqual, 4, 0xFFF);
  CHECK_EQ(b[4], 0xB1600008u);   // CPV 24, CP 6 in [22:20]
  const uint32_t data[3] = {1, 2, 3};
  w.write_linear(0x0000000500003000ull, ArrayView<const uint32_t>(data));
  CHECK_EQ(b[10], 0x10000002u);   // WRITE linear, CPV 28
  CHECK_EQ(b[11], 0x3000u);
  CHECK_EQ(b[12], 0x5u);
  CHECK_EQ(b[13], 0x1C000002u);   // count - 1 = 2, CP 7 in [28:26]
  CHECK_EQ(b[14], 1u);
  CHECK_EQ(b[16], 3u);
  w.fill(0x4000, 0xFEEDF00D, 1ull << 30);
  CHECK_EQ(b[17], 0x9700000Bu);   // fill size 2 [31:30], CPV 28, CP 7 [26:24]
  CHECK_EQ(b[18], 0x4000u);
  CHECK_EQ(b[20], 0xFEEDF00Du);
  CHECK_EQ(b[21], 0x3FFFFFFFu);   // 1 GiB - 1 in the 5.2 count
  w.copy(0x0000000100000000ull, 0x0000000200000040ull, kSdmaCopyMaxBytes);
  CHECK_EQ(b[22], 0x00080001u);   // COPY linear, CPV 19
  CHECK_EQ(b[23], 0x3FFFFEFFu);
  CHECK_EQ(b[24], 0x181C0000u);   // destination CP 7 [20:18], source CP 6 [28:26]
  CHECK_EQ(b[25], 0u);
  CHECK_EQ(b[26], 1u);
  CHECK_EQ(b[27], 0x40u);
  CHECK_EQ(b[28], 2u);
  w.timestamp(0x0000000300000008ull);
  CHECK_EQ(b[29], 0x1700020Du);   // TIMESTAMP, sub-opcode 2 (GET_GLOBAL), CPV 28, CP 7 [26:24]
  CHECK_EQ(b[30], 0x8u);
  CHECK_EQ(b[31], 0x3u);
  w.copy(0x10, 0x20, 4, true);
  CHECK_EQ(b[32], 0x000C0001u);   // TMZ bit 18 as well
  CHECK(w.ok());
  // Without a policy the CPV bits stay 0.
  std::vector<uint32_t> c = buffer(16);
  AmdNavi2xSdmaWriter plain(view(c));
  plain.copy(0x10, 0x20, 0x400000);
  CHECK_EQ(c[0], 0x00000001u);
  CHECK_EQ(c[1], 0x3FFFFFu);   // above the 22 bits of SDMA 5.0's limit minus one: needs the wider field
  CHECK_EQ(c[2], 0u);
  plain.ptepde_generate(0x0000000100002000ull, 0x0000000000000071ull, 0x0000008000000000ull, 0x1000, 512);
  CHECK_EQ(c[7], 0xA5A5A5A5u);   // refused before anything was written
  CHECK(plain.ok() == false);   // 7 + 10 words do not fit 16: refused, and nothing after it
  std::vector<uint32_t> d = buffer(16);
  AmdNavi2xSdmaWriter gen(view(d));
  gen.ptepde_generate(0x0000000100002000ull, 0x71, 0x0000008000000000ull, 0x1000, 512);
  CHECK(gen.ok());
  CHECK_EQ(d[0], 0x0000000Cu);
  CHECK_EQ(d[1], 0x00002000u);
  CHECK_EQ(d[2], 1u);
  CHECK_EQ(d[3], 0x71u);
  CHECK_EQ(d[6], 0x80u);
  CHECK_EQ(d[7], 0x1000u);
  CHECK_EQ(d[8], 0u);
  CHECK_EQ(d[9], 511u);
}

void test_limits_and_refusals() {
  struct Case {
    const char* name;
    void (*emit)(AmdNavi2xSdmaWriter&);
  };
  static const Case cases[] = {
      {"indirect misaligned", [](AmdNavi2xSdmaWriter& w) { w.indirect(0x1010, 4, 0); }},
      {"indirect size 0", [](AmdNavi2xSdmaWriter& w) { w.indirect(0x1000, 0, 0); }},
      {"indirect size 2^20", [](AmdNavi2xSdmaWriter& w) { w.indirect(0x1000, 1u << 20, 0); }},
      {"indirect vmid 16", [](AmdNavi2xSdmaWriter& w) { w.indirect(0x1000, 4, 16); }},
      {"gcr base misaligned", [](AmdNavi2xSdmaWriter& w) { w.gcr(0x40, 0, 0, 0); }},
      {"gcr limit 2^48", [](AmdNavi2xSdmaWriter& w) { w.gcr(0, 1ull << 48, 0, 0); }},
      {"gcr control 2^19", [](AmdNavi2xSdmaWriter& w) { w.gcr(0, 0, 1u << 19, 0); }},
      {"gcr vmid 16", [](AmdNavi2xSdmaWriter& w) { w.gcr(0, 0, 0, 16); }},
      {"hdp instance 4", [](AmdNavi2xSdmaWriter& w) { w.hdp_flush(4, 1, 2, 1u << 10, 3); }},
      {"hdp no bit", [](AmdNavi2xSdmaWriter& w) { w.hdp_flush(0, 1, 2, 0, 3); }},
      {"hdp remap 2^18", [](AmdNavi2xSdmaWriter& w) { w.hdp_flush(2, 1, 2, 1u << 10, 1u << 18); }},
      {"fence misaligned", [](AmdNavi2xSdmaWriter& w) { w.fence32(0x1002, 0); }},
      {"fence 64 on 4", [](AmdNavi2xSdmaWriter& w) { w.fence(0x1004, 1, true, false); }},
      {"fence 32 too big", [](AmdNavi2xSdmaWriter& w) { w.fence(0x1000, 1ull << 32, false, false); }},
      {"trap context", [](AmdNavi2xSdmaWriter& w) { w.trap(1u << 28); }},
      {"poll misaligned", [](AmdNavi2xSdmaWriter& w) { w.poll_memory(0x1001, 0, 0, SdmaPollFunction::kEqual, 1, 1); }},
      {"poll retry", [](AmdNavi2xSdmaWriter& w) { w.poll_memory(0x1000, 0, 0, SdmaPollFunction::kEqual, 1, 0x1000); }},
      {"poll interval", [](AmdNavi2xSdmaWriter& w) { w.poll_register(1, 0, 0, SdmaPollFunction::kEqual, 0x10000, 1); }},
      {"poll register 2^30", [](AmdNavi2xSdmaWriter& w) { w.poll_register(1u << 30, 0, 0, SdmaPollFunction::kEqual, 1, 1); }},
      {"srbm 2^18", [](AmdNavi2xSdmaWriter& w) { w.register_write(1u << 18, 0); }},
      {"vm vmid 16", [](AmdNavi2xSdmaWriter& w) { w.vm_invalidation(17, 0, 16); }},
      {"vm engine 32", [](AmdNavi2xSdmaWriter& w) { w.vm_invalidation(32, 0, 1); }},
      {"vm flush engine 32", [](AmdNavi2xSdmaWriter& w) { w.vm_flush(1, 2, 0, 32, 0, 1); }},
      {"write empty", [](AmdNavi2xSdmaWriter& w) { w.write_linear(0x1000, ArrayView<const uint32_t>()); }},
      {"fill 0", [](AmdNavi2xSdmaWriter& w) { w.fill(0x1000, 0, 0); }},
      {"fill not dwords", [](AmdNavi2xSdmaWriter& w) { w.fill(0x1000, 0, 6); }},
      {"fill misaligned", [](AmdNavi2xSdmaWriter& w) { w.fill(0x1002, 0, 4); }},
      {"fill above 1 GiB", [](AmdNavi2xSdmaWriter& w) { w.fill(0x1000, 0, (1ull << 30) + 4); }},
      {"fill legacy limit", [](AmdNavi2xSdmaWriter& w) { w.fill(0x1000, 0, 0x400000, SdmaFillLimit::kLegacy); }},
      {"copy 0", [](AmdNavi2xSdmaWriter& w) { w.copy(0, 0, 0); }},
      {"copy above limit", [](AmdNavi2xSdmaWriter& w) { w.copy(0, 0, kSdmaCopyMaxBytes + 1); }},
      {"copy range wraps", [](AmdNavi2xSdmaWriter& w) { w.copy_range(~uint64_t{0} - 4, 0, 16); }},
      {"timestamp misaligned", [](AmdNavi2xSdmaWriter& w) { w.timestamp(0x1004); }},
      {"ptepde 0", [](AmdNavi2xSdmaWriter& w) { w.ptepde_generate(0x1000, 0, 0, 0, 0); }},
      {"ptepde 2^19 + 1", [](AmdNavi2xSdmaWriter& w) { w.ptepde_generate(0x1000, 0, 0, 0, (1u << 19) + 1); }},
      {"ptepde misaligned", [](AmdNavi2xSdmaWriter& w) { w.ptepde_generate(0x1004, 0, 0, 0, 1); }},
      {"nop too long", [](AmdNavi2xSdmaWriter& w) { w.nop((1u << 14) + 1); }},
  };
  for (const Case& c : cases) {
    std::vector<uint32_t> b(1u << 15, 0xA5A5A5A5u);
    AmdNavi2xSdmaWriter w(view(b));
    w.nop(1);
    c.emit(w);
    if (w.ok()) printf("case %s: accepted\n", c.name);
    CHECK(!w.ok());
    // A failed writer writes nothing more.
    const uint32_t written = w.written();
    w.nop(1);
    w.fence32(0x1000, 1);
    CHECK_EQ(w.written(), written);
  }
  // The legacy fill limit itself is accepted; so is the last word of a write_linear count.
  std::vector<uint32_t> b(1u << 21, 0);
  AmdNavi2xSdmaWriter w(view(b));
  w.fill(0x1000, 0, kSdmaFillMaxBytesLegacy, SdmaFillLimit::kLegacy);
  CHECK(w.ok());
  CHECK_EQ(b[4], 0x3FFFFBu);
  std::vector<uint32_t> many(1u << 20, 9);
  w.write_linear(0x1000, ArrayView<const uint32_t>(many.data(), many.size()));
  CHECK(w.ok());
  CHECK_EQ(b[5 + 3], 0x000FFFFFu);
  std::vector<uint32_t> too_many((1u << 20) + 1, 9);
  w.write_linear(0x1000, ArrayView<const uint32_t>(too_many.data(), too_many.size()));
  CHECK(!w.ok());
  // Room: a packet that does not fit is refused and leaves the words before it alone.
  std::vector<uint32_t> small(6, 0xA5A5A5A5u);
  AmdNavi2xSdmaWriter s(view(small));
  s.fence32(0x1000, 1);
  s.fence32(0x1000, 2);
  CHECK(!s.ok());
  CHECK_EQ(s.written(), 4);
  CHECK_EQ(small[4], 0xA5A5A5A5u);
  // A ring that is not a power of two, or whose room exceeds it.
  std::vector<uint32_t> odd(24, 0);
  AmdNavi2xSdmaWriter r1(view(odd), 0, 8);
  CHECK(!r1.ok());
  std::vector<uint32_t> ring(16, 0);
  AmdNavi2xSdmaWriter r2(view(ring), 0, 17);
  CHECK(!r2.ok());
}

void test_copy_range_and_padding() {
  // Dword-aligned addresses with a 3-byte tail: two full packets, one for the rest of the dwords, one for the tail.
  const uint64_t bytes = 2 * kSdmaCopyMaxBytes + 0x100 + 3;
  CHECK_EQ(AmdNavi2xSdmaWriter::copy_range_packets(0x1000, 0x2000, bytes), 4);
  std::vector<uint32_t> b = buffer(64);
  AmdNavi2xSdmaWriter w(view(b));
  w.copy_range(0x1000, 0x0000000100002000ull, bytes);
  CHECK(w.ok());
  CHECK_EQ(w.written(), 28);
  CHECK_EQ(b[1], kSdmaCopyMaxBytes - 1);
  CHECK_EQ(b[3], 0x1000u);
  CHECK_EQ(b[8], kSdmaCopyMaxBytes - 1);
  CHECK_EQ(b[10], static_cast<uint32_t>(0x1000 + kSdmaCopyMaxBytes));
  CHECK_EQ(b[15], 0x100 - 1u);
  CHECK_EQ(b[22], 2u);   // the 3-byte tail
  CHECK_EQ(b[24], static_cast<uint32_t>(0x1000 + 2 * kSdmaCopyMaxBytes + 0x100));
  CHECK_EQ(b[26], static_cast<uint32_t>(0x2000 + 2 * kSdmaCopyMaxBytes + 0x100));
  CHECK_EQ(b[27], 1u);
  // Unaligned: no tail rule, the bytes in one packet.
  CHECK_EQ(AmdNavi2xSdmaWriter::copy_range_packets(0x1001, 0x2000, 0x107), 1);
  CHECK_EQ(AmdNavi2xSdmaWriter::copy_range_packets(0x1000, 0x2000, 0x108), 1);
  CHECK_EQ(AmdNavi2xSdmaWriter::copy_range_packets(0x1000, 0x2000, 0), 0);
  // IB padding to 8 with one burst NOP; ring padding to 16 with single NOPs.
  std::vector<uint32_t> ib = buffer(32);
  AmdNavi2xSdmaWriter i(view(ib));
  i.trap();
  i.pad_ib();
  CHECK_EQ(i.written(), 8);
  CHECK_EQ(ib[2], 0x00050000u);
  i.pad_ib();
  CHECK_EQ(i.written(), 8);
  std::vector<uint32_t> ring(64, 0xA5A5A5A5u);
  AmdNavi2xSdmaWriter r(view(ring), 60, 20);
  r.copy(0x1000, 0x2000, 16);   // 7 words from 60: 60-63, then 0-2
  CHECK(r.ok());
  CHECK_EQ(ring[60], 0x00000001u);
  CHECK_EQ(ring[61], 15u);
  CHECK_EQ(ring[63], 0x1000u);
  CHECK_EQ(ring[1], 0x2000u);
  CHECK_EQ(r.position(), 3);
  r.pad_ring();
  CHECK(r.ok());
  CHECK_EQ(r.position(), 16);
  CHECK_EQ(ring[3], 0u);
  CHECK_EQ(ring[15], 0u);
  CHECK_EQ(r.written(), 20);
  r.nop(1);
  CHECK(!r.ok());   // room used up
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Engine
// ------------------------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kBarBytes = 0x80000;
constexpr uint64_t kGpuBase = 0x0000001200000000ull;
constexpr uint32_t kMemWords = 0x10000;
constexpr uint32_t kRingWords = 256;
constexpr uint64_t kGrbmSoftReset = 0x08020;

// The byte offset of an SDMA register (instance-0 dword index) for an instance (5.2).
uint64_t sdma_offset(uint32_t instance, uint32_t index) {
  const uint32_t word = instance < 2 ? 0x1260 + index + instance * 0x600 : 0x1C000 + index + (instance - 2) * 0x400;
  return uint64_t{word} * 4;
}
namespace sr {
constexpr uint32_t kCntl = 0x1C, kSemWait = 0x21, kStatus1 = 0x26, kF32Cntl = 0x2A, kFreeze = 0x2B, kPhase0 = 0x2C, kPhase1 = 0x2D;
constexpr uint32_t kUtcl1Cntl = 0x3C, kUtcl1Page = 0x48, kPhase2 = 0x4F, kRbCntl = 0x80, kRbBase = 0x81, kRbBaseHi = 0x82;
constexpr uint32_t kRbRptr = 0x83, kRbRptrHi = 0x84, kRbWptr = 0x85, kRbWptrHi = 0x86, kWptrPollCntl = 0x87, kRptrAddrHi = 0x88;
constexpr uint32_t kRptrAddrLo = 0x89, kIbCntl = 0x8A, kDoorbell = 0x92, kDoorbellOffset = 0xAB, kPreempt = 0xB0;
constexpr uint32_t kWptrPollHi = 0xB2, kWptrPollLo = 0xB3, kMinorPtr = 0xB5;
}  // namespace sr

class Platform final : public ISdmaPlatform {
 public:
  bool set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) override {
    std::lock_guard<std::mutex> g(lock);
    ranges.push_back({instance, slot, size});
    return !refuse && instance != refuse_instance;
  }
  void set_gfxoff_allowed(bool allow) override {
    std::lock_guard<std::mutex> g(lock);
    votes.push_back(allow);
  }
  struct Range {
    uint32_t instance, slot, size;
  };
  std::mutex lock;
  std::vector<Range> ranges;
  std::vector<bool> votes;
  bool refuse = false;
  uint32_t refuse_instance = 0xFFFFFFFFu;   // refuse the range of this instance only
};

// GPU memory and a model of the engines' F32: a doorbell write runs the instance's ring from its read pointer to the new write pointer,
// executing NOP, WRITE, FENCE and TRAP, then writes the read pointer back.
struct Gpu {
  Gpu() : memory(kMemWords, 0), doorbells("doorbells", 0x1000) {
    for (uint32_t i = 0; i < kSdmaMaxInstances; ++i) {
      const uint64_t offset = uint64_t{sdma_doorbell_slot(i)} * 4;
      doorbells.define(offset).width(8).on_write([this, i](uint64_t v) { run(i, v); });
    }
  }
  ArrayView<uint32_t> at(uint32_t word, uint32_t count) { return ArrayView<uint32_t>(memory.data() + word, count); }
  static uint64_t gpu(uint32_t word) { return kGpuBase + uint64_t{word} * 4; }
  uint32_t* host(uint64_t gpu_address) {
    if (gpu_address < kGpuBase || (gpu_address - kGpuBase) / 4 >= kMemWords) return nullptr;
    return memory.data() + (gpu_address - kGpuBase) / 4;
  }
  // Instance i: ring at word i * 0x1000, read pointer slot at 0x8000 + i * 32, write pointer slot + 4, test slot + 8, fence slot + 12.
  SdmaRingMemory ring(uint32_t i) {
    SdmaRingMemory m;
    m.ring = at(i * 0x1000, kRingWords);
    m.ring_gpu = gpu(i * 0x1000);
    m.rptr_slot = at(0x8000 + i * 32, 2);
    m.rptr_gpu = gpu(0x8000 + i * 32);
    m.wptr_slot = at(0x8000 + i * 32 + 4, 2);
    m.wptr_gpu = gpu(0x8000 + i * 32 + 4);
    return m;
  }
  ArrayView<uint32_t> slot(uint32_t i, uint32_t which) { return at(0x8000 + i * 32 + 8 + which * 4, 1); }
  uint64_t slot_gpu(uint32_t i, uint32_t which) { return gpu(0x8000 + i * 32 + 8 + which * 4); }

  void run(uint32_t instance, uint64_t wptr_bytes) {
    std::lock_guard<std::mutex> g(lock);
    ++doorbell_writes[instance];
    if (!executing) return;
    uint32_t* rptr_slot = host(gpu(0x8000 + instance * 32));
    // The F32 reads the write pointer from its poll slot too: it must match the doorbell value.
    if (*host(gpu(0x8000 + instance * 32 + 4)) != static_cast<uint32_t>(wptr_bytes)) ++mismatches;
    uint32_t* ring = memory.data() + instance * 0x1000;
    uint32_t r = (*rptr_slot >> 2) & (kRingWords - 1);
    const uint32_t end = static_cast<uint32_t>(wptr_bytes >> 2) & (kRingWords - 1);
    while (r != end) {
      const uint32_t header = ring[r];
      const uint32_t op = header & 0xFF;
      auto word = [&](uint32_t k) { return ring[(r + k) & (kRingWords - 1)]; };
      uint32_t len = 1;
      if (op == 0) {
        len = ((header >> 16) & 0x3FFF) + 1;
      } else if (op == 2) {
        const uint64_t address = word(1) | uint64_t{word(2)} << 32;
        const uint32_t count = (word(3) & 0xFFFFF) + 1;
        for (uint32_t k = 0; k < count; ++k)
          if (uint32_t* p = host(address + 4ull * k)) *p = word(4 + k);
        len = 4 + count;
      } else if (op == 5) {
        if (uint32_t* p = host(word(1) | uint64_t{word(2)} << 32)) *p = word(3);
        len = 4;
      } else if (op == 6) {
        ++traps[instance];
        len = 2;
      } else {
        ++unknown;
        break;
      }
      r = (r + len) & (kRingWords - 1);
    }
    __atomic_store_n(rptr_slot, static_cast<uint32_t>(wptr_bytes), __ATOMIC_RELEASE);
  }

  std::mutex lock;
  std::vector<uint32_t> memory;
  RegisterModel doorbells;
  bool executing = true;
  uint32_t doorbell_writes[kSdmaMaxInstances] = {};
  uint32_t traps[kSdmaMaxInstances] = {};
  uint32_t unknown = 0, mismatches = 0;
};

Navi2xIdentity identity(Chip chip, uint32_t instances, IpVersion sdma) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.sdma = sdma;
  id.sdma_instances = instances;
  return id;
}

struct Rig {
  explicit Rig(Navi2xIdentity identity_value)
      : id(identity_value), bar("bar", kBarBytes), mmio(bar, time), gfx(mmio, *id.info), sdma(gfx, id, platform, &gpu.doorbells) {}
  std::vector<SdmaRingMemory> rings() {
    std::vector<SdmaRingMemory> out;
    for (uint32_t i = 0; i < id.sdma_instances; ++i) out.push_back(gpu.ring(i));
    return out;
  }
  SdmaStatus start(SdmaStartConfig config = {}) {
    std::vector<SdmaRingMemory> r = rings();
    return sdma.start(ArrayView<const SdmaRingMemory>(r.data(), r.size()), config);
  }
  Navi2xIdentity id;
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
  Platform platform;
  Gpu gpu;
  AmdNavi2xSdma sdma;
};

uint64_t index_of_write(const RegisterModel& m, uint64_t offset, uint64_t value, uint64_t from = 0) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~uint64_t{0};
}

void test_start_navi21() {
  Rig rig(identity(Chip::kNavi21, 4, IpVersion{5, 2, 0}));
  for (uint32_t i = 0; i < 4; ++i) rig.bar.poke(sdma_offset(i, sr::kUtcl1Page), 0xFFFFFFFFu);
  CHECK(rig.start() == SdmaStatus::kOk);
  // 1. One pulse per instance, bits 23-26.
  const std::vector<uint64_t> resets = rig.bar.writes_to(kGrbmSoftReset);
  CHECK_EQ(resets.size(), 8);
  for (uint32_t i = 0; i < 4 && resets.size() == 8; ++i) {
    CHECK_EQ(resets[2 * i], 1u << (23 + i));
    CHECK_EQ(resets[2 * i + 1], 0);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(rig.sdma.running(i));
    // 2, 3.
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kF32Cntl)) & 1, 0);
    CHECK((rig.bar.peek(sdma_offset(i, sr::kCntl)) & (1u << 18)) != 0);   // AUTO_CTXSW_ENABLE
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kPhase0)), 0x2000u);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kPhase1)), 0x2000u);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kPhase2)), 0x2000u);
    // 4. The ring.
    CHECK(!rig.bar.writes_to(sdma_offset(i, sr::kSemWait)).empty());
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kSemWait)), 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbCntl)), (8u << 1) | (1u << 12) | 1u);   // RB_SIZE log2(256), RPTR_WRITEBACK, RB_ENABLE
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbBase)), static_cast<uint32_t>(Gpu::gpu(i * 0x1000) >> 8));
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbBaseHi)), 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRptrAddrHi)), 0x12u);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRptrAddrLo)), static_cast<uint32_t>(Gpu::gpu(0x8000 + i * 32)));
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kWptrPollLo)), static_cast<uint32_t>(Gpu::gpu(0x8000 + i * 32 + 4)));
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kWptrPollHi)), 0x12u);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kWptrPollCntl)) & 4u, 4u);   // F32_POLL_ENABLE
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbRptr)), 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbWptrHi)), 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kDoorbell)), 1u << 28);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kDoorbellOffset)), sdma_doorbell_slot(i) << 2);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kMinorPtr)), 0);
    // 8. UTC_L1_ENABLE (bit 1) and MIDCMD_PREEMPT_ENABLE (bit 5).
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kCntl)) & 0x22u, 0x22u);
    // 9. RESP_MODE 3 in [11:9], REDO_DELAY 9 in [5:1].
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kUtcl1Cntl)), (3u << 9) | (9u << 1));
    // 10. (0xFFFFFFFF & 0x00FF0FFF) | read policy 2 << 12 | write policy 3 << 14 | LLC_NOALLOC bit 24.
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kUtcl1Page)), 0x01FFEFFFu);
    // 11.
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kIbCntl)) & 1u, 1u);
    // Step 7 in order: MINOR_PTR_UPDATE 1, WPTR, doorbell enable and offset, MINOR_PTR_UPDATE 0; RB_ENABLE last.
    const uint64_t a = index_of_write(rig.bar, sdma_offset(i, sr::kMinorPtr), 1);
    const uint64_t b = index_of_write(rig.bar, sdma_offset(i, sr::kRbWptr), 0, a);
    const uint64_t c = index_of_write(rig.bar, sdma_offset(i, sr::kDoorbell), 1u << 28, b);
    const uint64_t d = index_of_write(rig.bar, sdma_offset(i, sr::kMinorPtr), 0, c);
    const uint64_t e = index_of_write(rig.bar, sdma_offset(i, sr::kRbCntl), (8u << 1) | (1u << 12) | 1u, d);
    CHECK(a != ~uint64_t{0} && b != ~uint64_t{0} && c != ~uint64_t{0} && d != ~uint64_t{0} && e != ~uint64_t{0});
    // The un-halt of every instance comes after every soft-reset pulse.
    CHECK(index_of_write(rig.bar, sdma_offset(i, sr::kF32Cntl), 0) > index_of_write(rig.bar, kGrbmSoftReset, 0, 6));
  }
  // Instance 2 and 3 really are in GC segment 2.
  CHECK_EQ(sdma_offset(2, sr::kRbCntl), 0x70200u);
  CHECK_EQ(sdma_offset(3, sr::kRbCntl), 0x71200u);
  CHECK_EQ(sdma_offset(1, sr::kRbCntl), 0x06380u);
  // The NBIO ranges: slot = doorbell number x 2, SIZE 20.
  CHECK_EQ(rig.platform.ranges.size(), 4);
  for (uint32_t i = 0; i < rig.platform.ranges.size(); ++i) {
    CHECK_EQ(rig.platform.ranges[i].instance, i);
    CHECK_EQ(rig.platform.ranges[i].slot, kSdmaDoorbellNumbers[i] * 2);
    CHECK_EQ(rig.platform.ranges[i].size, 20);
  }
  CHECK_EQ(sdma_doorbell_slot(3), 0x23Cu);
  CHECK(rig.platform.votes.empty());   // no GFXOFF hold on Navi 21
  // Ring test on every instance through the model engine.
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(rig.sdma.ring_test(i, rig.gpu.slot(i, 0), rig.gpu.slot_gpu(i, 0)) == SdmaStatus::kOk);
    CHECK_EQ(rig.gpu.slot(i, 0)[0], kSdmaRingTestNew);
    CHECK_EQ(rig.sdma.write_pointer(i), 64);   // the 5-word WRITE padded to 16 words
    CHECK_EQ(rig.gpu.doorbells.peek(uint64_t{sdma_doorbell_slot(i)} * 4), 64);
    CHECK_EQ(rig.sdma.read_pointer(i), 64);
    const uint32_t* ring = rig.gpu.memory.data() + i * 0x1000;
    CHECK_EQ(ring[0], 0x10000002u);   // WRITE with the kernel cache policy
    CHECK_EQ(ring[5], 0x00000000u);   // single NOPs after it
  }
  CHECK_EQ(rig.gpu.unknown, 0);
  CHECK_EQ(rig.gpu.mismatches, 0);
  CHECK(rig.bar.violations().empty());
  rig.sdma.stop();
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(!rig.sdma.running(i));
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbCntl)) & 1u, 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kIbCntl)) & 1u, 0);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kF32Cntl)) & 1u, 1u);
    CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kCntl)) & (1u << 18), 0);
  }
  CHECK(rig.sdma.ring_test(0, rig.gpu.slot(0, 0), rig.gpu.slot_gpu(0, 0)) == SdmaStatus::kNotRunning);
}

void test_trap_enable() {
  // Navi1x.md 14.4: SDMA0_CNTL.TRAP_ENABLE [0] by read-modify-write; the other enables kept.
  Rig rig(identity(Chip::kNavi21, 4, IpVersion{5, 2, 0}));
  for (uint32_t i = 0; i < 4; ++i) rig.bar.poke(sdma_offset(i, sr::kCntl), 0x00040002u);
  for (uint32_t i = 0; i < 4; ++i) CHECK(rig.sdma.set_trap_interrupt(i, true));
  for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kCntl)), 0x00040003u);
  CHECK(rig.sdma.set_trap_interrupt(2, false));
  CHECK_EQ(rig.bar.peek(sdma_offset(2, sr::kCntl)), 0x00040002u);
  CHECK(!rig.sdma.set_trap_interrupt(4, true));
  Rig two(identity(Chip::kNavi23, 2, IpVersion{5, 2, 2}));
  CHECK(!two.sdma.set_trap_interrupt(2, true));
}

void test_quantum_vf_and_failures() {
  CHECK_EQ(sdma_phase_quantum_value(32), 0x2000u);
  CHECK_EQ(sdma_phase_quantum_value(0x30000), 0x00C00002u);   // halved twice: VALUE 0xC000, UNIT 2
  CHECK_EQ(sdma_phase_quantum_value(0xFFFFFFFFu), 0x00FFFF0Fu);   // beyond UNIT 15: the largest pair
  {
    // Virtual function: no soft reset, no phase quanta; halt and context switching off first, on at the end.
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    SdmaStartConfig config;
    config.virtual_function = true;
    CHECK(rig.start(config) == SdmaStatus::kOk);
    CHECK(rig.bar.writes_to(kGrbmSoftReset).empty());
    CHECK(rig.bar.writes_to(sdma_offset(0, sr::kPhase0)).empty());
    const uint64_t halt = index_of_write(rig.bar, sdma_offset(0, sr::kF32Cntl), 1);
    const uint64_t ring = index_of_write(rig.bar, sdma_offset(0, sr::kSemWait), 0);
    const uint64_t unhalt = index_of_write(rig.bar, sdma_offset(0, sr::kF32Cntl), 0, ring);
    CHECK(halt < ring && ring < unhalt && unhalt != ~uint64_t{0});
    CHECK((rig.bar.peek(sdma_offset(1, sr::kCntl)) & (1u << 18)) != 0);
  }
  {
    // Phase quantum 0 leaves the phase registers alone.
    Rig rig(identity(Chip::kNavi22, 2, IpVersion{5, 2, 2}));
    SdmaStartConfig config;
    config.phase_quantum = 0;
    CHECK(rig.start(config) == SdmaStatus::kOk);
    CHECK(rig.bar.writes_to(sdma_offset(1, sr::kPhase2)).empty());
  }
  {
    // Bad rings: nothing is written.
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    std::vector<SdmaRingMemory> r = rig.rings();
    std::vector<SdmaRingMemory> bad = r;
    bad[1].ring = rig.gpu.at(0x1000, 200);   // not a power of two
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(bad.data(), bad.size()), {}) == SdmaStatus::kBadArgument);
    bad = r;
    bad[0].ring_gpu += 0x40;
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(bad.data(), bad.size()), {}) == SdmaStatus::kBadArgument);
    bad = r;
    bad[0].rptr_slot = rig.gpu.at(0x8000, 1);
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(bad.data(), bad.size()), {}) == SdmaStatus::kBadArgument);
    bad = r;
    bad[1].wptr_gpu += 2;
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(bad.data(), bad.size()), {}) == SdmaStatus::kBadArgument);
    bad = r;
    bad[0].ring = rig.gpu.at(0, 32);
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(bad.data(), bad.size()), {}) == SdmaStatus::kBadArgument);
    CHECK(rig.sdma.start(ArrayView<const SdmaRingMemory>(r.data(), 1), {}) == SdmaStatus::kBadArgument);
    CHECK(rig.bar.writes().empty());
  }
  {
    Rig rig(identity(Chip::kNavi21, 0, IpVersion{5, 2, 0}));
    CHECK(rig.start() == SdmaStatus::kNoInstance);
  }
  {
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    rig.bar.set_dead(true);
    CHECK(rig.start() == SdmaStatus::kDeviceLost);
    CHECK(!rig.sdma.running(0));
  }
  {
    // A refused doorbell range: MINOR_PTR_UPDATE still goes back to 0, the instance is not running.
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    rig.platform.refuse = true;
    CHECK(rig.start() == SdmaStatus::kPlatform);
    CHECK_EQ(rig.bar.peek(sdma_offset(0, sr::kMinorPtr)), 0);
    CHECK(!rig.sdma.running(0));
    CHECK_EQ(rig.bar.peek(sdma_offset(0, sr::kRbCntl)) & 1u, 0);
  }
  {
    // The second instance's range is refused: the first, already started, is stopped again (ring and IB off, F32 halted).
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    rig.platform.refuse_instance = 1;
    CHECK(rig.start() == SdmaStatus::kPlatform);
    for (uint32_t i = 0; i < 2; ++i) {
      CHECK(!rig.sdma.running(i));
      CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kRbCntl)) & 1u, 0);
      CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kIbCntl)) & 1u, 0);
      CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kF32Cntl)) & 1u, 1);
      CHECK_EQ(rig.bar.peek(sdma_offset(i, sr::kMinorPtr)), 0);
    }
  }
  {
    // Ring test time-out (the engine does not run), full ring, refused packet, and instance numbers.
    Rig rig(identity(Chip::kNavi21, 2, IpVersion{5, 2, 0}));
    CHECK(rig.start() == SdmaStatus::kOk);
    rig.gpu.executing = false;
    CHECK(rig.sdma.ring_test(0, rig.gpu.slot(0, 0), rig.gpu.slot_gpu(0, 0)) == SdmaStatus::kTimeout);
    CHECK_EQ(rig.gpu.slot(0, 0)[0], kSdmaRingTestOld);
    CHECK(rig.sdma.ring_test(0, rig.gpu.slot(0, 0), rig.gpu.slot_gpu(0, 0) + 2) == SdmaStatus::kBadArgument);
    CHECK(rig.sdma.ring_test(2, rig.gpu.slot(0, 0), rig.gpu.slot_gpu(0, 0)) == SdmaStatus::kNotRunning);
    CHECK(rig.sdma.ring_test(7, rig.gpu.slot(0, 0), rig.gpu.slot_gpu(0, 0)) == SdmaStatus::kNotRunning);
    // The ring holds 16 committed words not yet read; 256 - 16 - 1 = 239 words are free.
    const uint32_t doorbells = rig.gpu.doorbell_writes[0];
    std::vector<uint32_t> big(236, 1);
    CHECK(rig.sdma.submit(0, [&](AmdNavi2xSdmaWriter& w) { w.write_linear(0x1000, ArrayView<const uint32_t>(big.data(), big.size())); }) ==
          SdmaStatus::kWriterFailed);   // 240 words
    CHECK_EQ(rig.gpu.doorbell_writes[0], doorbells);
    CHECK_EQ(rig.sdma.write_pointer(0), 64);
    CHECK(rig.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.fence32(0x1001, 0); }) == SdmaStatus::kWriterFailed);
    CHECK_EQ(rig.gpu.doorbell_writes[0], doorbells);
    // After the engine caught up, the ring wraps: the next submission starts at word 16 and the ring is reused.
    rig.gpu.executing = true;
    for (int k = 0; k < 40; ++k) {
      CHECK(rig.sdma.ring_test(1, rig.gpu.slot(1, 0), rig.gpu.slot_gpu(1, 0)) == SdmaStatus::kOk);
    }
    CHECK_EQ(rig.sdma.write_pointer(1), (40 * 64) % (kRingWords * 4));
    CHECK_EQ(rig.gpu.unknown, 0);
  }
}

void test_van_gogh() {
  Rig rig(identity(Chip::kVanGogh, 1, IpVersion{5, 2, 1}));
  CHECK(rig.sdma.van_gogh_workaround());
  CHECK(rig.start() == SdmaStatus::kOk);
  rig.gpu.executing = false;
  CHECK(rig.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.trap(); }) == SdmaStatus::kOk);
  // The GFXOFF hold first, then the slot and the doorbell, then the direct write-pointer write.
  CHECK_EQ(rig.platform.votes.size(), 1);
  CHECK(!rig.platform.votes[0]);
  CHECK(rig.sdma.gfxoff_held(0));
  CHECK_EQ(rig.bar.writes_to(sdma_offset(0, sr::kRbWptr)).back(), 64);
  CHECK_EQ(rig.bar.writes_to(sdma_offset(0, sr::kRbWptrHi)).back(), 0);
  CHECK(rig.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.trap(); }) == SdmaStatus::kOk);
  CHECK_EQ(rig.platform.votes.size(), 1);   // still held: one vote
  CHECK_EQ(rig.bar.writes_to(sdma_offset(0, sr::kRbWptr)).back(), 128);
  // A trap while the ring is busy keeps the hold; once the engine has read everything it is given back.
  rig.sdma.on_trap(0);
  CHECK(rig.sdma.gfxoff_held(0));
  rig.gpu.executing = true;
  CHECK(rig.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.trap(); }) == SdmaStatus::kOk);
  rig.sdma.on_trap(0);
  CHECK(!rig.sdma.gfxoff_held(0));
  CHECK_EQ(rig.platform.votes.size(), 2);
  CHECK(rig.platform.votes[1]);
  rig.sdma.on_trap(0);
  CHECK_EQ(rig.platform.votes.size(), 2);
  // Navi 21 writes no write-pointer register on commit.
  Rig other(identity(Chip::kNavi21, 1, IpVersion{5, 2, 0}));
  CHECK(other.start() == SdmaStatus::kOk);
  const uint64_t before = other.bar.writes_to(sdma_offset(0, sr::kRbWptr)).size();
  CHECK(other.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.trap(); }) == SdmaStatus::kOk);
  CHECK_EQ(other.bar.writes_to(sdma_offset(0, sr::kRbWptr)).size(), before);
  // stop() gives a held vote back.
  rig.gpu.executing = false;
  CHECK(rig.sdma.submit(0, [](AmdNavi2xSdmaWriter& w) { w.trap(); }) == SdmaStatus::kOk);
  CHECK(rig.sdma.gfxoff_held(0));
  rig.sdma.stop();
  CHECK(!rig.sdma.gfxoff_held(0));
  CHECK(rig.platform.votes.back());
}

void test_reset_and_preempt() {
  Rig rig(identity(Chip::kNavi21, 4, IpVersion{5, 2, 0}));
  // FREEZE (bit 4) answers with FROZEN (bit 5).
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t off = sdma_offset(i, sr::kFreeze);
    RegisterModel* bar = &rig.bar;
    rig.bar.define(off).on_write([bar, off](uint64_t v) { bar->poke(off, (v & 0x10) ? (v | 0x20) : (v & ~0x20ull)); });
  }
  CHECK(rig.start() == SdmaStatus::kOk);
  CHECK(rig.sdma.ring_test(2, rig.gpu.slot(2, 0), rig.gpu.slot_gpu(2, 0)) == SdmaStatus::kOk);
  const uint64_t mark = rig.bar.writes().size();
  CHECK(rig.sdma.reset_instance(2, {}) == SdmaStatus::kOk);
  const uint64_t ring_off = index_of_write(rig.bar, sdma_offset(2, sr::kRbCntl), (8u << 1) | (1u << 12), mark);
  const uint64_t freeze = index_of_write(rig.bar, sdma_offset(2, sr::kFreeze), 0x10, mark);
  const uint64_t halt = index_of_write(rig.bar, sdma_offset(2, sr::kF32Cntl), 1, mark);
  const uint64_t pulse = index_of_write(rig.bar, kGrbmSoftReset, 1u << 25, mark);
  const uint64_t thaw = index_of_write(rig.bar, sdma_offset(2, sr::kFreeze), 0x20, mark);   // FREEZE cleared (FROZEN read back)
  const uint64_t again = index_of_write(rig.bar, sdma_offset(2, sr::kSemWait), 0, mark);
  CHECK(ring_off < freeze && freeze < halt && halt < pulse && pulse < thaw && thaw < again && again != ~uint64_t{0});
  CHECK_EQ(rig.bar.peek(sdma_offset(2, sr::kCntl)) & 0x2u, 0x2u);   // UTC L1 on again after the restart
  CHECK(index_of_write(rig.bar, sdma_offset(2, sr::kCntl), rig.bar.peek(sdma_offset(2, sr::kCntl)) & ~0x2ull, mark) < pulse);
  // Restarted with both pointers at the write pointer (64 bytes): the ring resumes empty.
  CHECK_EQ(rig.bar.peek(sdma_offset(2, sr::kRbRptr)), 64);
  CHECK_EQ(rig.bar.peek(sdma_offset(2, sr::kRbWptr)), 64);
  CHECK_EQ(rig.sdma.read_pointer(2), 64);
  CHECK(rig.sdma.ring_test(2, rig.gpu.slot(2, 0), rig.gpu.slot_gpu(2, 0)) == SdmaStatus::kOk);
  CHECK_EQ(rig.sdma.write_pointer(2), 128);
  // Without FROZEN, the STATUS1 fallback (0x3FF idle bits) lets the reset go on; with neither it times out and the instance stops.
  rig.bar.define(sdma_offset(3, sr::kFreeze)).on_write(std::function<void(uint64_t)>());   // no FROZEN any more
  rig.bar.poke(sdma_offset(3, sr::kStatus1), 0x3FF);
  CHECK(rig.sdma.reset_instance(3, {}) == SdmaStatus::kOk);
  rig.bar.poke(sdma_offset(3, sr::kStatus1), 0x1FF);
  CHECK(rig.sdma.reset_instance(3, {}) == SdmaStatus::kTimeout);
  CHECK(!rig.sdma.running(3));
  CHECK_EQ(rig.bar.peek(sdma_offset(3, sr::kFreeze)) & 0x10u, 0);
  CHECK(rig.sdma.reset_instance(3, {}) == SdmaStatus::kNotRunning);
  CHECK(rig.sdma.reset_instance(4, {}) == SdmaStatus::kNoInstance);
  // Preemption: the fence is written, PREEMPT 1 then 0.
  CHECK(rig.sdma.preempt(1, rig.gpu.slot(1, 1), rig.gpu.slot_gpu(1, 1), 0x77) == SdmaStatus::kOk);
  CHECK_EQ(rig.gpu.slot(1, 1)[0], 0x77u);
  const std::vector<uint64_t> p = rig.bar.writes_to(sdma_offset(1, sr::kPreempt));
  CHECK(p.size() == 2 && p[0] == 1 && p[1] == 0);
  rig.gpu.executing = false;
  CHECK(rig.sdma.preempt(1, rig.gpu.slot(1, 1), rig.gpu.slot_gpu(1, 1), 0x78) == SdmaStatus::kTimeout);
  CHECK_EQ(rig.bar.peek(sdma_offset(1, sr::kPreempt)), 0);
  CHECK(rig.sdma.preempt(1, rig.gpu.slot(1, 1), rig.gpu.slot_gpu(1, 1) + 1, 0x78) == SdmaStatus::kBadArgument);
  // A dead device during a reset.
  rig.gpu.executing = true;
  rig.bar.set_dead(true);
  CHECK(rig.sdma.reset_instance(0, {}) == SdmaStatus::kDeviceLost);
}

void test_mqd() {
  std::vector<uint32_t> mqd(130, 0xFFFFFFFFu);
  SdmaMqdInput in;
  in.ring_gpu = 0x0000008000123400ull;
  in.ring_bytes = 4096;
  in.rptr_gpu = 0x0000008000200010ull;
  in.wptr_poll_gpu = 0x0000008000200018ull;
  in.doorbell_slot = 0x214;
  in.engine = 1;
  in.queue = 3;
  CHECK(build_sdma_mqd(in, view(mqd)));
  // RB_SIZE log2(1024) = 10 [5:1], RPTR_WRITEBACK_ENABLE 12, RPTR_WRITEBACK_TIMER 6 [20:16], RB_PRIV 23.
  CHECK_EQ(mqd[0], (10u << 1) | (1u << 12) | (6u << 16) | (1u << 23));
  CHECK_EQ(mqd[1], 0x80001234u);
  CHECK_EQ(mqd[2], 0u);
  CHECK_EQ(mqd[8], 0x80u);
  CHECK_EQ(mqd[9], 0x00200010u);
  CHECK_EQ(mqd[18], 1u << 28);
  CHECK_EQ(mqd[22], 0x214u << 2);
  CHECK_EQ(mqd[28], 0x80u);
  CHECK_EQ(mqd[29], 0x00200018u);
  CHECK_EQ(mqd[128], 1u);
  CHECK_EQ(mqd[129], 3u);
  for (uint32_t w : {3u, 5u, 7u, 10u, 41u, 100u, 127u}) CHECK_EQ(mqd[w], 0);
  SdmaMqdInput bad = in;
  bad.ring_bytes = 3000;
  CHECK(!build_sdma_mqd(bad, view(mqd)));
  bad = in;
  bad.ring_gpu += 4;
  CHECK(!build_sdma_mqd(bad, view(mqd)));
  bad = in;
  bad.engine = 4;
  CHECK(!build_sdma_mqd(bad, view(mqd)));
  bad = in;
  bad.doorbell_slot = 1u << 26;
  CHECK(!build_sdma_mqd(bad, view(mqd)));
  std::vector<uint32_t> small(129, 0);
  CHECK(!build_sdma_mqd(in, view(small)));
}

void test_threads() {
  Rig rig(identity(Chip::kNavi21, 4, IpVersion{5, 2, 0}));
  CHECK(rig.start() == SdmaStatus::kOk);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  // Two threads on instance 0, one each on 1 and 2: each submission writes its own fence value.
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &failures, t] {
      const uint32_t instance = t < 2 ? 0 : static_cast<uint32_t>(t - 1);
      for (uint32_t k = 1; k <= 200; ++k) {
        const uint64_t slot = rig.gpu.slot_gpu(instance, 2 + (t & 1));
        SdmaStatus s = rig.sdma.submit(instance, [&](AmdNavi2xSdmaWriter& w) { w.fence32(slot & ~3ull, k); });
        while (s == SdmaStatus::kWriterFailed) s = rig.sdma.submit(instance, [&](AmdNavi2xSdmaWriter& w) { w.fence32(slot & ~3ull, k); });
        if (s != SdmaStatus::kOk) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.gpu.unknown, 0);
  CHECK_EQ(rig.gpu.mismatches, 0);
  CHECK_EQ(rig.gpu.doorbell_writes[0], 400);
  CHECK_EQ(rig.gpu.doorbell_writes[1], 200);
  CHECK_EQ(rig.gpu.doorbell_writes[2], 200);
  CHECK_EQ(rig.sdma.read_pointer(0), rig.sdma.write_pointer(0));
}

}  // namespace

int main() {
  test_basic_packets();
  test_hdp_gcr_vm();
  test_cache_policy_packets();
  test_limits_and_refusals();
  test_copy_range_and_padding();
  test_start_navi21();
  test_trap_enable();
  test_quantum_vf_and_failures();
  test_van_gogh();
  test_reset_and_preempt();
  test_mqd();
  test_threads();
  if (g_failed) {
    printf("AmdNavi2xSdmaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xSdmaTest: all passed\n");
  return 0;
}
