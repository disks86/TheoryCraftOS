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

// Host test of the ring and IB words of the AMD video unit (AmdVideoPackets) against docs/Hardware/AMD/VideoCodecs.md sections 10 and 18:
// every expected dword below was worked out by hand from the document's packet formats and register numbers.
#include <stdio.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

using namespace hardware;
using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

template <size_t N>
bool same(const DwordWriter& w, const uint32_t (&expected)[N]) {
  if (w.position() != N) {
    printf("  wrote %llu dwords, expected %zu\n", (unsigned long long)w.position(), N);
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < N; ++i) {
    if (w.written()[i] != expected[i]) {
      printf("  dword %zu = 0x%08x, expected 0x%08x\n", i, w.written()[i], expected[i]);
      ok = false;
    }
  }
  return ok;
}

void test_packet0() {
  CHECK_EQ(packet0(0x3BC3), 0x00003BC3);
  CHECK_EQ(packet0(0x3BC3, 1), 0x00013BC3);
  CHECK_EQ(packet0(0x12345, 0x4001), 0x00012345);   // register and count are masked
  uint32_t v = 0;
  CHECK(gpcom_value(false, DecodeCommand::Fence, &v) && v == 0);
  CHECK(gpcom_value(false, DecodeCommand::Trap, &v) && v == 2);
  CHECK(gpcom_value(false, DecodeCommand::WriteReg, &v) && v == 8);
  CHECK(gpcom_value(false, DecodeCommand::RegWait, &v) && v == 0xC);
  CHECK(!gpcom_value(false, DecodeCommand::PacketStart, &v));
  CHECK(gpcom_value(true, DecodeCommand::Trap, &v) && v == 0x80000002u);
  CHECK(gpcom_value(true, DecodeCommand::WriteReg, &v) && v == 0x80000008u);
  CHECK(gpcom_value(true, DecodeCommand::RegWait, &v) && v == 0x8000000Cu);
  CHECK(gpcom_value(true, DecodeCommand::PacketStart, &v) && v == 0x80000014u);
  CHECK(gpcom_value(true, DecodeCommand::PacketEnd, &v) && v == 0x80000016u);
}

void test_uvd_decode() {
  DecodeRingRegs r;
  CHECK(!decode_ring_regs(UvdModel::Uvd22, 0, &r) && !decode_ring_regs(UvdModel::None, 0, &r));
  {
    // UVD 3.1/4.2: the IB is UVD_RBC_IB_BASE (0x3DA1) and UVD_RBC_IB_SIZE (0x3DA2); 64-byte aligned, below 4 GiB.
    const UvdModel old_models[] = {UvdModel::Uvd31, UvdModel::Uvd42};
    for (const UvdModel model : old_models) {
      CHECK(decode_ring_regs(model, 0, &r));
      uint32_t words[16] = {};
      DwordWriter old(words);
      CHECK(decode_ib(old, r, 0, 0x12345640, 0x20));
      const uint32_t expected[] = {0x3DA1, 0x12345640, 0x3DA2, 0x20};
      CHECK(same(old, expected));
      DwordWriter refused(words);
      CHECK(!decode_ib(refused, r, 0, 0x12345650, 0x20));            // not 64-byte aligned
      CHECK(!decode_ib(refused, r, 0, 0x100000000ull, 0x20));        // above 4 GiB
      CHECK(refused.position() == 0);
      // Fence and trap through the same mailbox registers as UVD 5/6; no register wait (no GP_SCRATCH8).
      DwordWriter f(words);
      CHECK(decode_fence(f, r, 0xAB12345678ull, 7));
      const uint32_t fence_words[] = {0x3DBD, 7, 0x3BC4, 0x12345678, 0x3BC5, 0xAB, 0x3BC3, 0, 0x3BC4, 0, 0x3BC5, 0, 0x3BC3, 2};
      CHECK(same(f, fence_words));
      DwordWriter wait(words);
      CHECK(!decode_reg_wait(wait, r, 0x1234, 1, 1));
    }
  }
  CHECK(decode_ring_regs(UvdModel::Uvd60, 0, &r));
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  // UVD 6 fence at 0x12_3456_7890 with sequence 5.
  CHECK(decode_fence(w, r, 0x1234567890ull, 5));
  const uint32_t fence[] = {0x3DBD, 5, 0x3BC4, 0x34567890, 0x3BC5, 0x12, 0x3BC3, 0, 0x3BC4, 0, 0x3BC5, 0, 0x3BC3, 2};
  CHECK(same(w, fence));
  CHECK(!decode_fence(w, r, uint64_t{1} << 40, 1) && !decode_fence(w, r, 0x1002, 1));
  // UVD 6 IB: VMID, 64-bit BAR low/high, size.
  DwordWriter ib(buffer);
  CHECK(decode_ib(ib, r, 3, 0x0000000400001000ull, 0x40));
  const uint32_t ib_words[] = {0x3DA1, 3, 0x3C67, 0x00001000, 0x3C66, 4, 0x3DA2, 0x40};
  CHECK(same(ib, ib_words));
  // UVD 5.0 writes no IB VMID and has no register wait.
  CHECK(decode_ring_regs(UvdModel::Uvd50, 0, &r));
  DwordWriter ib5(buffer);
  CHECK(decode_ib(ib5, r, 3, 0x1000, 0x40));
  const uint32_t ib5_words[] = {0x3C67, 0x1000, 0x3C66, 0, 0x3DA2, 0x40};
  CHECK(same(ib5, ib5_words));
  CHECK(!decode_reg_wait(ib5, r, 0x1234, 1, 1));
  // UVD 7, instance 0 segment-1 base 0x7800 (made up for the test): offsets added.
  CHECK(decode_ring_regs(UvdModel::Uvd70, 0x7800, &r));
  DwordWriter w7(buffer);
  decode_reg_write(w7, r, 0x1000, 0xAA);
  const uint32_t w7_words[] = {0x7800 + 0x03C4, 0x4000, 0x7800 + 0x03C5, 0xAA, 0x7800 + 0x03C3, 8};
  CHECK(same(w7, w7_words));
  // Begin and end do nothing on UVD.
  DwordWriter none(buffer);
  decode_begin(none, r);
  decode_end(none, r);
  CHECK(none.position() == 0);
}

void test_vcn_decode() {
  DecodeRingRegs r;
  CHECK(!decode_ring_regs(VcnModel::Vcn40, 0, &r));
  CHECK(decode_ring_regs(VcnModel::Vcn30, 0, &r));
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  decode_begin(w, r);
  CHECK(decode_reg_wait(w, r, 0x40, 0x1, 0xF));
  decode_end(w, r);
  // VCN 2.5/3.0 internal offsets: CMD 0xF, DATA0 0x10, DATA1 0x11, GP_SCRATCH8 0x66.
  const uint32_t words[] = {0x10, 0, 0x0F, 0x80000014u, 0x10, 0x100, 0x11, 1, 0x66, 0xF, 0x0F, 0x8000000Cu, 0x0F, 0x80000016u};
  CHECK(same(w, words));
  CHECK(decode_ring_regs(VcnModel::Vcn20, 0, &r));
  DwordWriter f(buffer);
  CHECK(decode_fence(f, r, 0x2000, 9));
  CHECK_EQ(f.written()[0], 0x1FD);   // CONTEXT_ID (VCN 2.0 internal)
  CHECK_EQ(f.written()[2], 0x504);
  CHECK_EQ(f.written()[7], 0x80000000u);
  CHECK_EQ(f.written()[13], 0x80000002u);
  DwordWriter ib(buffer);
  CHECK(decode_ib(ib, r, 1, 0x1000, 8));
  const uint32_t ib_words[] = {0x1E1, 1, 0x5A7, 0x1000, 0x5A6, 0, 0x1E2, 8};
  CHECK(same(ib, ib_words));
  uint32_t reg = 0;
  CHECK(decode_scratch9(VcnModel::Vcn30, 0, &reg) && reg == 0xC01D);
  CHECK(decode_scratch9(VcnModel::Vcn10, 0x7E00, &reg) && reg == 0x7E00 + 0xDD);
  CHECK(!decode_scratch9(VcnModel::Vcn50, 0, &reg));
  DwordWriter t(buffer);
  decode_ring_test(t, reg);
  const uint32_t test_words[] = {0x7E00 + 0xDD, 0xDEADBEEF};
  CHECK(same(t, test_words));
}

void test_encode() {
  uint32_t buffer[32] = {};
  DwordWriter w(buffer);
  enc_fence(w, 0x0000000112345678ull, 7, true);
  const uint32_t vce_fence[] = {3, 0x12345678, 1, 7, 4, 1};
  CHECK(same(w, vce_fence));
  DwordWriter v(buffer);
  enc_fence(v, 0x1000, 7, false);
  CHECK(v.position() == 5);
  DwordWriter ib(buffer);
  vce_ib(ib, 0x200000000ull, 16);
  vce_ib_vm(ib, 2, 0x3000, 32);
  vcn_enc_ib(ib, 4, 0x4000, 48);
  const uint32_t ib_words[] = {2, 0, 2, 16, 0x102, 2, 0x3000, 0, 32, 2, 4, 0x4000, 0, 48};
  CHECK(same(ib, ib_words));
  DwordWriter regs(buffer);
  enc_reg_write(regs, true, 0x100, 5);
  enc_reg_write(regs, false, 0x100, 5);
  enc_reg_wait(regs, true, 0x100, 0xFF, 1);
  enc_reg_wait(regs, false, 0x100, 0xFF, 1);
  enc_update_ptb(regs, 3, 0x123456000ull);
  enc_flush_tlb(regs, 3);
  const uint32_t reg_words[] = {0x109, 0x400, 5, 0xB, 0x400, 5, 0x10A, 0x400, 0xFF, 1, 0xC, 0x400, 0xFF, 1, 0x107, 3, 0x123456, 0x108, 3};
  CHECK(same(regs, reg_words));
  DwordWriter t(buffer);
  encode_ring_test(t);
  const uint32_t end[] = {1};
  CHECK(same(t, end));
}

void test_jpeg() {
  CHECK_EQ(packetj(0x4029, 0, 0, pj::kType0), 0x00004029);
  CHECK_EQ(packetj(0x4089, 0, 3, pj::kType3), 0x33004089u);
  CHECK_EQ(packetj(0, 0, 0, pj::kType6), pj::kNop);
  CHECK_EQ(packetj(0x7FFFF, 0, 0, 0), 0x3FFFFu);                // fields are masked
  CHECK_EQ(packetj(0, 0x7F, 0x1F, 0), 0x0FFC0000u);
  JpegRingRegs r;
  CHECK(!jpeg_ring_regs(JpegModel::Jpeg10, &r) && !jpeg_ring_regs(JpegModel::None, &r));
  CHECK(jpeg_ring_regs(JpegModel::Jpeg20, &r));
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  jpeg_fence(w, r, 0x0000000500001000ull, 0x77);
  const uint32_t fence[] = {0x402A, 0x77, 0x402B, 0x77, 0x40EA, 0x1000, 0x40EB, 5, 0x4029, 0x8, 0x40004029u, 0,
                            0x1BFFF, 0x3FBC, 0x18000, 1, 0x70000000u, 0};
  CHECK(same(w, fence));
  DwordWriter ib(buffer);
  CHECK(jpeg_ib(ib, r, 0, 0x2000, 0x10, 0x9000));
  const uint32_t ib_words[] = {0x4149, 0, 0x40CF, 0, 0x40D1, 0, 0x40E8, 0x2000, 0x40E9, 0, 0x4082, 0x10, 0x40EC, 0x9000, 0x40ED, 0,
                               0x20000000u, 0, 0x4085, 0x01400200, 0x4084, 2, 0x33004089u, 2};
  CHECK(same(ib, ib_words));
  DwordWriter refused(buffer);
  CHECK(!jpeg_ib(refused, r, 2, 0x2000, 0x10, 0x9000) && refused.position() == 0);
  DwordWriter regs(buffer);
  jpeg_reg_write(regs, r, 0x4000, 1);       // byte 0x10000: direct
  jpeg_reg_write(regs, r, 0x4180, 2);       // byte 0x10600: outside the JPEG block
  const uint32_t reg_words[] = {0x4000, 1, 0x1BFFF, 0x10600, 0x18000, 2};
  CHECK(same(regs, reg_words));
  DwordWriter t(buffer);
  jpeg_ring_test(t, r);
  const uint32_t test_words[] = {0x401F, 0xABADCAFE};
  CHECK(same(t, test_words));
  DwordWriter se(buffer);
  jpeg_submission_start(se, r);
  jpeg_submission_end(se, r);
  const uint32_t se_words[] = {0x1BFFF, 0x68E04, 0x18000, 0x80010000u, 0x1BFFF, 0x68E04, 0x18000, 0x00010000};
  CHECK(same(se, se_words));
  // JPEG 4.0.3 form: two NOP pairs in place of the external write; own offsets.
  CHECK(jpeg_ring_regs(JpegModel::Jpeg403, &r) && !r.fence_external_write);
  DwordWriter f4(buffer);
  jpeg_fence(f4, r, 0, 1);
  CHECK(f4.position() == 18);
  CHECK_EQ(f4.written()[8], 0x404D);
  CHECK_EQ(f4.written()[12], pj::kNop);
  CHECK_EQ(f4.written()[14], pj::kNop);
}

void test_padding() {
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  CHECK(pad_ring(w, RingFormat::Decode, ring_align_mask(RingFormat::Decode), 13, 0x3BFF));
  const uint32_t pad[] = {kPacket2, 0x3BFF, 0};
  CHECK(same(w, pad));
  DwordWriter e(buffer);
  CHECK(pad_ring(e, RingFormat::EncodeVcn, ring_align_mask(RingFormat::EncodeVcn), 60, 0) && e.position() == 4);
  DwordWriter aligned(buffer);
  CHECK(pad_ring(aligned, RingFormat::EncodeVce, ring_align_mask(RingFormat::EncodeVce), 32, 0) && aligned.position() == 0);
  DwordWriter j(buffer);
  CHECK(!pad_ring(j, RingFormat::Jpeg, 0xF, 3, 0));
  CHECK(pad_ring(j, RingFormat::Jpeg, 0xF, 12, 0) && j.position() == 4 && j.written()[0] == pj::kNop);
  CHECK(ring_align_mask(RingFormat::EncodeVceVm) == 0x1F && ring_align_mask(RingFormat::EncodeVceVm, true) == 0x3F);
  CHECK(ring_align_mask(RingFormat::EncodeVce, true) == 0x3F);
  uint32_t small[2] = {};
  DwordWriter s(small);
  CHECK(!pad_ring(s, RingFormat::EncodeVcn, 0x3F, 1, 0));   // 63 NO_OPs do not fit
  CHECK(!s.ok() && s.position() == 2);
}

void test_unified_ib() {
  uint32_t buffer[32] = {};
  DwordWriter w(buffer);
  const UnifiedIb ib = begin_unified_ib(w, UnifiedEngine::Decode, true);
  w.put(0xAAAA0000u);
  w.put(0x0000BBBBu);
  CHECK(finish_unified_ib(w, ib));
  // n = 6 dwords from engine info; sum = 0x10 + 0x30000001 + 3 + 24 + 0xAAAA0000 + 0xBBBB.
  const uint32_t sum = 0x10u + 0x30000001u + 3u + 24u + 0xAAAA0000u + 0x0000BBBBu;
  const uint32_t words[] = {0x10, 0x30000002u, sum, 6, 0x10, 0x30000001u, 3, 24, 0xAAAA0000u, 0x0000BBBBu};
  CHECK(same(w, words));
  DwordWriter plain(buffer);
  const UnifiedIb nosig = begin_unified_ib(plain, UnifiedEngine::Encode, false);
  plain.put(1);
  CHECK(finish_unified_ib(plain, nosig));
  const uint32_t plain_words[] = {0x10, 0x30000001u, 2, 20, 1};
  CHECK(same(plain, plain_words));
  uint32_t tiny[5] = {};
  DwordWriter t(tiny);
  const UnifiedIb cut = begin_unified_ib(t, UnifiedEngine::Decode, true);
  CHECK(!t.ok() && !finish_unified_ib(t, cut));
}

void test_writer() {
  uint32_t buffer[3] = {9, 9, 9};
  DwordWriter w(buffer);
  w.put(1);
  w.put(2);
  w.put(3);
  CHECK(w.ok());
  w.put(4);
  CHECK(!w.ok() && w.position() == 3 && buffer[2] == 3);
  w.put(5);
  CHECK(w.position() == 3);
  CHECK(w.patch(0, 7) && buffer[0] == 7 && !w.patch(3, 1));
  // A failed writer stays failed even if room would remain for a later short write.
  uint32_t one[1] = {};
  DwordWriter o(one);
  DecodeRingRegs r;
  CHECK(decode_ring_regs(VcnModel::Vcn30, 0, &r));
  CHECK(decode_fence(o, r, 0x1000, 1));   // the fence is legal; the writer reports the overflow
  CHECK(!o.ok() && o.position() == 1);
}

// 10.3: the flush in the encode format, worked out by hand, and the same sequence in the decode and JPEG formats.
void test_vm_flush() {
  VmHubRegs hub;
  hub.ptb_lo32 = 0x100, hub.ptb_hi32 = 0x101, hub.ctx_distance = 2, hub.req = 0x200, hub.ack = 0x210, hub.sem = 0x220;
  hub.semaphore = true;
  CHECK_EQ(vm_invalidate_request(3, 0), 0x007C0008u);
  CHECK_EQ(vm_invalidate_request(15, 2), 0x007E8000u);
  uint32_t buffer[64] = {};
  {
    DwordWriter w(buffer);
    CHECK(vm_flush_encode(w, false, hub, 3, 0x1234567001ull));
    const uint32_t expected[] = {0xC, 0x880, 1, 1,                     // wait SEM == 1
                                 0xB, 0x418, 0x34567001,               // context 3 PTB low (0x100 + 2 x 3)
                                 0xB, 0x41C, 0x12,                     // PTB high
                                 0xB, 0x800, 0x007C0008,               // REQ
                                 0xC, 0x840, 8, 8,                     // wait ACK bit 3
                                 0xB, 0x880, 0,                        // release SEM
                                 0xC, 0x418, 0xFFFFFFFF, 0x34567001};  // PTB low reads back
    CHECK(same(w, expected));
  }
  {
    // No semaphore, VCE 4 command codes.
    hub.semaphore = false;
    DwordWriter w(buffer);
    CHECK(vm_flush_encode(w, true, hub, 0, 0x5000));
    const uint32_t expected[] = {0x109, 0x400, 0x5000, 0x109, 0x404, 0, 0x109, 0x800, 0x007C0001, 0x10A, 0x840, 1, 1,
                                 0x10A, 0x400, 0xFFFFFFFF, 0x5000};
    CHECK(same(w, expected));
    hub.semaphore = true;
  }
  {
    DwordWriter w(buffer);
    CHECK(vm_flush_ptb(w, 3, 0x1234567001ull));
    const uint32_t expected[] = {0x107, 3, 0x01234567, 0x108, 3};
    CHECK(same(w, expected));
    CHECK(!vm_flush_ptb(w, 16, 0));
  }
  {
    DecodeRingRegs r;
    CHECK(decode_ring_regs(VcnModel::Vcn30, 0, &r));
    DwordWriter w(buffer);
    CHECK(vm_flush_decode(w, r, hub, 3, 0x1234567001ull));
    // 3 waits of 8 dwords and 4 writes of 6 dwords.
    CHECK_EQ(w.position(), 3 * 8 + 4 * 6);
    // The first is the semaphore wait: DATA0 = SEM << 2, DATA1 = 1, GP_SCRATCH8 = 1, CMD = KMD | (6 << 1).
    const uint32_t first[] = {packet0(r.data0), 0x880, packet0(r.data1), 1, packet0(r.gp_scratch8), 1, packet0(r.cmd), 0x8000000C};
    for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(buffer[i], first[i]);
    CHECK(!vm_flush_decode(w, r, hub, 16, 0));
    DecodeRingRegs uvd5;
    CHECK(decode_ring_regs(UvdModel::Uvd50, 0, &uvd5));
    DwordWriter w5(buffer);
    CHECK(!vm_flush_decode(w5, uvd5, hub, 1, 0));   // no register wait on UVD 5.0
  }
  {
    JpegRingRegs r;
    CHECK(jpeg_ring_regs(JpegModel::Jpeg30, &r));
    DwordWriter w(buffer);
    CHECK(vm_flush_jpeg(w, r, hub, 3, 0x1234567001ull));
    // Hub registers lie outside the JPEG block: every write is EXTERNAL_REG + the external write port (4 dwords), every wait
    // COND_RD_TIMER + REF_DATA + EXTERNAL_REG + the TYPE3 packet (8 dwords).
    CHECK_EQ(w.position(), 4 * 4 + 3 * 8);
    JpegRingRegs none;
    CHECK(!vm_flush_jpeg(w, none, hub, 3, 0));
  }
  {
    // A short buffer: the flush reports it.
    uint32_t two[2] = {};
    DwordWriter w(two);
    CHECK(!vm_flush_encode(w, false, hub, 1, 0));
  }
}

}  // namespace

int main() {
  test_packet0();
  test_uvd_decode();
  test_vcn_decode();
  test_encode();
  test_jpeg();
  test_padding();
  test_unified_ib();
  test_writer();
  test_vm_flush();
  if (g_failed == 0) printf("AmdVideoPacketsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
