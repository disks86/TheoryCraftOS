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

// Host test of the amdgpu core's PM4 and SDMA encoders (AmdgpuCore.md 10.3 to 10.8, 10.11) and the generated packet tables they use:
// every kernel packet as exact words worked out by hand from the document, the ring form with wrap-around, the COND_EXEC patch, and the
// failure paths (bad alignment, out-of-range registers and fields, no room left, a field the SDMA version lacks), which must leave the
// writer failed without writing past its room.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool words_are(const std::vector<uint32_t>& got, uint32_t from, std::initializer_list<uint32_t> want) {
  uint32_t i = from;
  for (uint32_t w : want) {
    if (i >= got.size() || got[i] != w) {
      printf("  word %u: 0x%08X, wanted 0x%08X\n", i, i < got.size() ? got[i] : 0, w);
      return false;
    }
    ++i;
  }
  return true;
}

IpVersion v(uint8_t major, uint8_t minor, uint8_t rev = 0) { return IpVersion{major, minor, rev, 0, 0}; }

void test_tables() {
  CHECK(packet::pm4_gfx10::nop::kOpcode == 0x10 && packet::pm4_gfx10::release_mem::kOpcode == 0x49);
  CHECK(packet::pm4_gfx10::map_queues::kOpcode == 0xA2 && packet::pm4_gfx10::map_queues::kEngineSelShift == 26);
  CHECK(packet::pm4_gfx10::set_uconfig_reg::kStart == 0xC000 && packet::pm4_gfx10::set_uconfig_reg::kEnd == 0xC400);
  CHECK(packet::pm4_gfx10::indirect_buffer::kVmid.shift == 24 && packet::pm4_gfx10::indirect_buffer::kVmid.bits == 4);
  CHECK(packet::pm4_gfx9::release_mem::kEopTcActionEn.shift == 17 && packet::pm4_gfx9::release_mem::kEopExec.shift == 28);
  CHECK(packet::sdma_6::kOpGcrReq == 17 && packet::sdma_6::kSubVmInvalidation == 4);
  CHECK(packet::sdma_6::fence::kMtype.dword == 0 && packet::sdma_6::fence::kMtype.shift == 16 && packet::sdma_6::fence::kMtype.bits == 3);
  CHECK(packet::sdma_2_4::write_untiled::kCount.bits == 22 && packet::sdma_6::write_untiled::kCount.bits == 20);
  CHECK(packet::sdma_6::kGcrGl2Wb.shift == 15 && packet::sdma_6::kGcrSeq.bits == 2);
  CHECK(!packet::sdma_4::kLayout.vm_inv_req.present() && packet::sdma_5::kLayout.vm_inv_req.present());
  CHECK(packet::sdma_4::kLayout.op_gpuvm_inv == 0xFF && packet::sdma_6::kLayout.op_gpuvm_inv == 16);
  CHECK(packet::kSdmaFieldCount > 3000);
  CHECK(pm4_opcode_name(CpGeneration::kGfx11, 0x95) != nullptr && pm4_opcode_name(CpGeneration::kGfx9, 0x95) == nullptr);
  CHECK(cp_generation(v(11, 5)).value() == CpGeneration::kGfx11 && !cp_generation(v(8, 0)).has_value());
  CHECK(sdma_version(v(6, 1)).value() == SdmaVersion::k6 && sdma_version(v(7, 0)).value() == SdmaVersion::k6);
  CHECK(sdma_version(v(7, 1)).value() == SdmaVersion::k7_1 && sdma_version(v(2, 4)).value() == SdmaVersion::k2_4);
  CHECK(!sdma_version(v(2, 0)).has_value() && !sdma_version(v(7, 2)).has_value() && !sdma_version(v(8, 0)).has_value());
}

void test_headers() {
  CHECK(pm4::kPaddingNop == 0xFFFF1000u);
  CHECK(pm4::type3_header(0x49, 6) == 0xC0064900u && pm4::type3_header(0x76, 1, true) == 0xC0017602u);
  CHECK(pm4::type0_header(0x2040, 1) == 0x00002040u && pm4::type0_header(0x2040, 3) == 0x00022040u);
  pm4::Header h = pm4::decode_header(0xC0064900u);
  CHECK(h.type == 3 && h.count == 6 && h.opcode == 0x49 && h.words() == 8);
  CHECK(pm4::decode_header(pm4::kPaddingNop).words() == 1 && pm4::decode_header(pm4::kType2Filler).words() == 1);
  CHECK(pm4::decode_header(0x00022040u).words() == 4 && pm4::decode_header(0x00022040u).first_register == 0x2040);
  CHECK(pm4::decode_header(0x40000000u).words() == 0);   // type 1
  CHECK(pm4::register_range(pm4::RegisterSpace::kSh).start == 0x2C00 && pm4::register_range(pm4::RegisterSpace::kContext).opcode == 0x69);
}

void test_pm4_kernel_packets() {
  std::vector<uint32_t> buf(256, 0x55555555u);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  w.set_register(pm4::RegisterSpace::kUconfig, 0xC040, 0xDEADBEEF);                 // 0..2
  w.release_mem(0x123456780ull, 0x1111222233334444ull, kFenceFlag64Bit | kFenceFlagInterrupt);   // 3..10
  w.wait_memory(0x1000, 7, 0xFFFFFFFF, WaitFunction::kEqual, 4, CpEngine::kPfp);       // 11..17
  w.write_then_wait(0x16AB, 0x16BD, 1u << 3, 1u << 3);                                   // 18..24
  w.write_register(0x1234, 0xABCD, CpEngine::kPfp);                                     // 25..29
  w.copy_register_to_memory(0x2040, 0x2000);                                            // 30..35
  w.context_control(true);                                                              // 36..38
  w.frame_control(true, true);                                                          // 39..40
  IbOptions gfx;
  gfx.vmid = 3;
  gfx.preemptible = true;
  w.indirect_buffer(0x400000, 0x100, gfx);                                              // 41..44
  CHECK(w.ok() && w.written() == 45);
  CHECK(words_are(buf, 0, {0xC0017900, 0x40, 0xDEADBEEF}));
  CHECK(words_are(buf, 3, {0xC0064900, 0x06603514, 0x42000000, 0x23456780, 0x1, 0x33334444, 0x11112222, 0}));
  CHECK(words_are(buf, 11, {0xC0053C00, 0x113, 0x1000, 0, 7, 0xFFFFFFFF, 4}));
  CHECK(words_are(buf, 18, {0xC0053C00, 0x43, 0x16AB, 0x16BD, 8, 8, 0x20}));
  CHECK(words_are(buf, 25, {0xC0033700, 0x40100000, 0x1234, 0, 0xABCD}));
  CHECK(words_are(buf, 30, {0xC0044000, 0x100500, 0x2040, 0, 0x2000, 0}));
  CHECK(words_are(buf, 36, {0xC0012800, 0x81018003, 0}));
  CHECK(words_are(buf, 39, {0xC0009000, 0x10000001}));
  CHECK(words_are(buf, 41, {0xC0023F00, 0x400000, 0, 0x03200100}));
  CHECK(buf[45] == 0x55555555u);

  // The fence word per generation (10.5).
  CHECK(release_mem_event_word(CpGeneration::kGfx11, 0) == 0x06603514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx10, 0) == 0x06603514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx12, 0) == 0x06600514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx9, 0) == 0x00038514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx9, kFenceFlagWritebackOnly) == 0x00088514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx9, kFenceFlagExec) == 0x10038514u);
  CHECK(release_mem_event_word(CpGeneration::kGfx11, kFenceFlagExec) == 0x16603514u);

  // IB control words.
  IbOptions compute;
  compute.compute = true;
  compute.vmid = 3;
  CHECK(w.ib_control(0x100, compute).value() == 0x03800100u);
  compute.inherit_vmid = true;
  CHECK(w.ib_control(0x100, compute).value() == 0x43800100u);
  IbOptions g2;
  g2.inherit_vmid = true;
  g2.pre_resume = true;
  g2.privileged = true;
  g2.cache_policy = 2;
  CHECK(w.ib_control(4, g2).value() == (4u | 1u << 22 | 1u << 30 | 1u << 31 | 2u << 28));
  compute.preemptible = true;
  CHECK(!w.ib_control(4, compute).has_value());                    // no PRE_ENA on the MEC
  CHECK(!w.ib_control(1u << 20, gfx).has_value());
  IbOptions badvmid;
  badvmid.vmid = 16;
  CHECK(!w.ib_control(4, badvmid).has_value());
  std::vector<uint32_t> b9(16);
  AmdCorePm4Writer w9(ArrayView<uint32_t>(b9.data(), b9.size()), CpGeneration::kGfx10);
  CHECK(!w9.ib_control(4, g2).has_value());                          // CACHE_POLICY is GC 11 and 12 only
  w9.release_mem(0x1000, 5, 0);
  CHECK(w9.ok() && words_are(b9, 0, {0xC0064900, 0x06603514, 0x20000000, 0x1000, 0, 5, 0, 0}));
}

void test_pm4_kiq_packets() {
  std::vector<uint32_t> buf(64);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  w.set_resources(0xFFFFFFFFFFFFFFFFull, 0x12345600);                 // 0..7
  MapQueue q;
  q.queue = 2;
  q.pipe = 1;
  q.me = 1;
  q.doorbell_slot = 0x10;
  q.mqd_address = 0xABCD0000;
  q.wptr_address = 0x1000000008ull;
  w.map_queues(q);                                                    // 8..14
  UnmapQueue u;
  u.action = UnmapAction::kPreemptNoUnmap;
  u.engine = KiqEngine::kGfx;
  u.doorbell_slot = 0x20;
  u.fence_address = 0x3000;
  u.fence_value = 9;
  w.unmap_queues(u);                                                  // 15..20
  w.query_status(0x10, KiqEngine::kCompute, 0x4000, 0x55);            // 21..27
  w.kiq_fence(0x5000, 77, true, 0x1E1B);                              // 28..31, 32..36
  w.invalidate_tlbs(0x1234, 2, true);                                 // 37..38
  CHECK(w.ok());
  CHECK(words_are(buf, 0, {0xC006A000, 0x000A0000, 0xFFFFFFFF, 0xFFFFFFFF, 0x00123456, 0, 0, 0}));
  CHECK(words_are(buf, 8, {0xC005A200, 0x20054000, 0x40, 0xABCD0000, 0, 8, 0x10}));
  CHECK(words_are(buf, 15, {0xC004A300, 0x30000003, 0x80, 0x3000, 0, 9}));
  CHECK(words_are(buf, 21, {0xC005A400, 0x80000000, 0x40, 0x4000, 0, 0x55, 0}));
  CHECK(words_are(buf, 28, {0xC0033700, 0x00100500, 0x5000, 0, 77}));
  CHECK(words_are(buf, 33, {0xC0033700, 0x00100000, 0x1E1B, 0, 0x20000000}));
  CHECK(words_are(buf, 38, {0xC0009800, 1u | 1u << 4 | 0x1234u << 5 | 2u << 29}));
  CHECK(kiq_queue_bit(1, 2, 3) == 32 + 16 + 3);

  // Refused: an MQD misaligned, a VMID too large, an unaligned cleaner shader, a fence value over 32 bits for action 3.
  std::vector<uint32_t> b2(64, 0x77777777u);
  AmdCorePm4Writer f(ArrayView<uint32_t>(b2.data(), b2.size()), CpGeneration::kGfx11);
  q.vmid = 16;
  f.map_queues(q);
  CHECK(!f.ok() && b2[0] == 0x77777777u);
  AmdCorePm4Writer f2(ArrayView<uint32_t>(b2.data(), b2.size()), CpGeneration::kGfx11);
  f2.set_resources(0, 0x100001);
  CHECK(!f2.ok());
  AmdCorePm4Writer f3(ArrayView<uint32_t>(b2.data(), b2.size()), CpGeneration::kGfx11);
  u.fence_value = 0x100000000ull;
  f3.unmap_queues(u);
  CHECK(!f3.ok() && b2[0] == 0x77777777u);
}

void test_pm4_user_packets() {
  std::vector<uint32_t> buf(32);
  AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  const uint64_t addresses[] = {0x10000, 0x20008};
  const uint64_t values[] = {5, 0x100000002ull};
  w.fence_wait_multi(addresses, values, true, false);
  w.hdp_flush_packet();
  w.protected_fence_signal();
  CHECK(w.ok() && w.written() == 10 + 2 + 2);
  CHECK(words_are(buf, 0, {0xC008D100, 0x00040001, 0x10000, 0, 5, 0, 0x20008, 0, 2, 1}));
  CHECK(words_are(buf, 10, {0xC0009500, 0, 0xC000D000, 0}));
  // GC 10 has no user queues.
  std::vector<uint32_t> b10(8);
  AmdCorePm4Writer w10(ArrayView<uint32_t>(b10.data(), b10.size()), CpGeneration::kGfx10);
  w10.protected_fence_signal();
  CHECK(!w10.ok());
  AmdCorePm4Writer w11(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11);
  const uint64_t odd[] = {0x10004};
  const uint64_t one[] = {1};
  w11.fence_wait_multi(odd, one, false, false);
  CHECK(!w11.ok());
}

void test_pm4_ring_and_patch() {
  // A 16-word ring written from position 12: the packet wraps around.
  std::vector<uint32_t> ring(16, 0);
  AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 12, 12, CpGeneration::kGfx11);
  const Optional<uint32_t> at = w.cond_exec(0x8000);
  CHECK(at.has_value() && at.value() == 0);                      // header at 12, address 13, 14, 0 at 15, count word at 0
  w.pad(3);                                                      // 1..3
  w.patch_cond_exec(at.value());
  CHECK(w.ok() && w.written() == 8 && w.position() == 4);
  CHECK(ring[12] == 0xC0032200u && ring[13] == 0x8000 && ring[14] == 0 && ring[15] == 0 && ring[0] == 3);
  CHECK(ring[1] == pm4::kPaddingNop && ring[3] == pm4::kPaddingNop && ring[4] == 0);
  // Out of room: the packet is not written at all.
  w.nop(5);
  CHECK(!w.ok() && ring[4] == 0 && w.written() == 8);
  // A ring that is not a power of two is refused.
  std::vector<uint32_t> bad(12);
  AmdCorePm4Writer wb(ArrayView<uint32_t>(bad.data(), bad.size()), 0, 4, CpGeneration::kGfx11);
  CHECK(!wb.ok());
  // Userq overrule bit kept through the patch.
  std::vector<uint32_t> lin(16);
  AmdCorePm4Writer u(ArrayView<uint32_t>(lin.data(), lin.size()), CpGeneration::kGfx11);
  const Optional<uint32_t> c = u.cond_exec(0, true);
  u.nop(4);
  u.patch_cond_exec(c.value());
  CHECK(u.ok() && lin[4] == 0x80000004u && lin[5] == 0xC0021000u);
}

void test_pm4_failures() {
  std::vector<uint32_t> buf(16, 0x99999999u);
  auto fresh = [&]() { return AmdCorePm4Writer(ArrayView<uint32_t>(buf.data(), buf.size()), CpGeneration::kGfx11); };
  {
    AmdCorePm4Writer w = fresh();
    w.set_register(pm4::RegisterSpace::kUconfig, 0xBFFF, 1);   // below the range
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    const uint32_t two[] = {1, 2};
    w.set_registers(pm4::RegisterSpace::kSh, 0x2FFF, two);      // runs past the end
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.release_mem(0x1004, 1, kFenceFlag64Bit);                  // 64-bit fence needs 8-byte alignment
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.release_mem(0x1000, 0x100000000ull, 0);                   // 32-bit fence with a 33-bit value
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.wait_memory(0x1002, 0, 0, WaitFunction::kEqual, 4);
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.write_register(1u << 18, 0);
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.indirect_buffer(0x1001, 4, IbOptions{});
    CHECK(!w.ok());
  }
  {
    AmdCorePm4Writer w = fresh();
    w.nop(16);
    CHECK(w.ok() && w.room() == 0);
    w.word(1);                                                  // full
    CHECK(!w.ok());
    w.pad(1);
    CHECK(!w.ok() && w.written() == 16);
  }
  CHECK(buf[0] != 0x99999999u);   // only the full nop wrote
}

void test_sdma_packets() {
  std::vector<uint32_t> buf(64, 0xEEEEEEEEu);
  AmdCoreSdmaWriter w(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  w.indirect(0x100000, 0x40, 3, 0x2000, false);   // 2 NOP words, then 6 words: 0..7
  w.fence(0x3000, 0x0000000500000004ull, true, true);   // 8..11, 12..15, 16..17
  w.hdp_flush(0x0107 + 0x40, 0x0106 + 0x40, 1u << 10);  // 18..23
  w.vm_invalidation(5, 0x00F80001, 1);                   // 24..27
  const uint32_t one[] = {0xDEADBEEF};
  w.write_linear(0x4000, one);                           // 28..32
  w.register_write(0x1234, 0x77);                        // 33..35
  w.pipeline_sync(0x3000, 9);                            // 36..41
  CHECK(w.ok() && w.written() == 42);
  CHECK(words_are(buf, 0, {0x00010000, 0, 0x00030004, 0x100000, 0, 0x40, 0x2000, 0}));
  CHECK(words_are(buf, 8, {0x00030005, 0x3000, 0, 4, 0x00030005, 0x3004, 0, 5, 6, 0}));
  CHECK(words_are(buf, 18, {0x34000008, 0x0147 << 2, 0x0146 << 2, 0x400, 0x400, 0x0FFF000A}));
  CHECK(words_are(buf, 24, {0x1F050408, 0x00F80001, 0xFFFFFFFF, 0x001F0002}));
  CHECK(words_are(buf, 28, {0x00000002, 0x4000, 0, 0, 0xDEADBEEF}));
  CHECK(words_are(buf, 33, {0xF000000E, 0x1234, 0x77}));
  CHECK(words_are(buf, 36, {0xB0000008, 0x3000, 0, 9, 0xFFFFFFFF, 0x0FFF0004}));
  CHECK(buf[42] == 0xEEEEEEEEu);

  // SDMA 4: no MTYPE in FENCE, no invalidation packet, counts are units - 1; SDMA 3.0: counts are units.
  std::vector<uint32_t> b4(32);
  AmdCoreSdmaWriter w4(ArrayView<uint32_t>(b4.data(), b4.size()), SdmaVersion::k4);
  w4.fence32(0x3000, 7);
  w4.copy(0x1000, 0x2000, 0x100);
  CHECK(w4.ok() && words_are(b4, 0, {0x00000005, 0x3000, 0, 7, 0x00000001, 0xFF, 0, 0x1000, 0, 0x2000, 0}));
  w4.vm_invalidation(5, 1, 0);
  CHECK(!w4.ok());
  std::vector<uint32_t> b3(32);
  AmdCoreSdmaWriter w3(ArrayView<uint32_t>(b3.data(), b3.size()), SdmaVersion::k3_0);
  w3.write_linear(0x4000, one);
  w3.fill(0x8000, 0xA5A5A5A5, 64);
  w3.timestamp(0x9000);
  CHECK(w3.ok() && words_are(b3, 0, {0x2, 0x4000, 0, 1, 0xDEADBEEF, 0x8000000B, 0x8000, 0, 0xA5A5A5A5, 64, 0x20D, 0x9000, 0}));
  // SDMA 6 fill: count is bytes - 1, fill size dword.
  std::vector<uint32_t> b6(8);
  AmdCoreSdmaWriter w6(ArrayView<uint32_t>(b6.data(), b6.size()), SdmaVersion::k6);
  w6.fill(0x8000, 1, 4096);
  CHECK(w6.ok() && words_are(b6, 0, {0x8000000B, 0x8000, 0, 1, 4095}));
}

void test_sdma_ring_and_failures() {
  // INDIRECT in a ring at position 13: (2 - 13) & 7 = 5 NOP words, then the 6-word packet ends at 24 (an 8-word boundary), wrapping.
  std::vector<uint32_t> ring(16, 0x11111111u);
  AmdCoreSdmaWriter w(ArrayView<uint32_t>(ring.data(), ring.size()), 13, 16, SdmaVersion::k5);
  w.indirect(0x200000, 8, 1, 0, true);
  CHECK(w.ok() && w.written() == 11 && w.position() == 8);
  CHECK(ring[13] == 0x00040000u && ring[14] == 0 && ring[15] == 0 && ring[0] == 0 && ring[1] == 0);
  CHECK(ring[2] == (0x4u | 1u << 16 | 1u << 31) && ring[3] == 0x200000 && ring[5] == 8);
  // Failures.
  std::vector<uint32_t> buf(8, 0x22222222u);
  AmdCoreSdmaWriter a(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  a.indirect(0x100010, 4, 0);                 // not 32-byte aligned
  CHECK(!a.ok() && buf[0] == 0x22222222u);
  AmdCoreSdmaWriter b(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k4);
  b.indirect(0x100000, 4, 0, 0, true);        // no PRIV bit before SDMA 5
  CHECK(!b.ok());
  AmdCoreSdmaWriter c(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  c.indirect(0x100000, 4, 16);                // VMID too large: the packet is begun, then refused
  CHECK(!c.ok());
  AmdCoreSdmaWriter d(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  const uint32_t many[8] = {};
  d.write_linear(0x1000, many);               // 12 words do not fit in 8
  CHECK(!d.ok() && d.written() == 0);
  AmdCoreSdmaWriter e(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  e.fill(0x1000, 0, 6);                       // not a multiple of 4
  CHECK(!e.ok());
  AmdCoreSdmaWriter f(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  f.fence(0x1004, 0x100000000ull, true, false);   // 64-bit fence needs 8-byte alignment
  CHECK(!f.ok());
  AmdCoreSdmaWriter g(ArrayView<uint32_t>(buf.data(), buf.size()), SdmaVersion::k6);
  g.copy(0, 0, 1ull << 31);                   // count field is 30 bits on SDMA 6
  CHECK(!g.ok());
}

}  // namespace

int main() {
  test_tables();
  test_headers();
  test_pm4_kernel_packets();
  test_pm4_kiq_packets();
  test_pm4_user_packets();
  test_pm4_ring_and_patch();
  test_pm4_failures();
  test_sdma_packets();
  test_sdma_ring_and_failures();
  if (g_failed) {
    printf("AmdCorePacketTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCorePacketTest: all passed\n");
  return 0;
}
