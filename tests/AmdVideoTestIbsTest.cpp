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

// Host test of the IB-test IBs and kernel decode messages (AmdVideoTestIbs, docs/Hardware/AMD/VideoCodecs.md 18.8, Legacy 1.7 and 2.3) and
// of the unified-queue decode package (AmdVideoDecodePackage, 10.7 and DecodeMessages `rvcn_decode_buffer_t`). Every expected dword was
// worked out by hand from the document's layouts and the generated register numbers.
#include <stdio.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

using namespace hardware;
using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

template <size_t N>
bool same(ArrayView<uint32_t> got, const uint32_t (&expected)[N]) {
  if (got.size() != N) {
    printf("  wrote %llu dwords, expected %zu\n", (unsigned long long)got.size(), N);
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < N; ++i) {
    if (got[i] != expected[i]) {
      printf("  dword %zu = 0x%08x, expected 0x%08x\n", i, got[i], expected[i]);
      ok = false;
    }
  }
  return ok;
}
template <size_t N>
bool same(const DwordWriter& w, const uint32_t (&expected)[N]) { return same(w.written(), expected); }

bool zero_from(ArrayView<uint32_t> words, size_t from) {
  for (size_t i = from; i < words.size(); ++i) {
    if (words[i] != 0) {
      printf("  dword %zu = 0x%08x, expected 0\n", i, words[i]);
      return false;
    }
  }
  return true;
}

void test_uvd_messages() {
  uint32_t msg[kTestMessageDwords];
  for (uint32_t& word : msg) word = 0xA5A5A5A5u;   // stale content must be cleared
  CHECK(uvd_test_message(msg, TestMessage::Create, 1));
  const uint32_t create[] = {0xDE4, 0, 1, 0, 0, 0, 0, 0x780, 0x440, 0, 0x01B37000};
  CHECK(same(ArrayView<uint32_t>(msg).first(11), create));
  CHECK(zero_from(msg, 11));
  CHECK(uvd_test_message(msg, TestMessage::Destroy, 0x1234));
  const uint32_t destroy[] = {0xDE4, 2, 0x1234};
  CHECK(same(ArrayView<uint32_t>(msg).first(3), destroy));
  CHECK(zero_from(msg, 3));
  // Refusals: handle 0, a view shorter than 1 KiB; nothing is written then.
  msg[0] = 0x77;
  CHECK(!uvd_test_message(msg, TestMessage::Create, 0));
  CHECK(!uvd_test_message(ArrayView<uint32_t>(msg).first(kTestMessageDwords - 1), TestMessage::Create, 1));
  CHECK_EQ(msg[0], 0x77);
}

void test_vcn_messages() {
  uint32_t msg[kTestMessageDwords + 4];
  for (uint32_t& word : msg) word = 0xFFFFFFFFu;
  CHECK(vcn_test_message(msg, TestMessage::Create, 1));
  // Header {40, 56, 1 buffer, create, handle, 0, index {CREATE 1, offset 40, size 16, 0}}, create body {H264_PERF, 0, 1920, 1088}.
  const uint32_t create[] = {0x28, 0x38, 1, 0, 1, 0, 1, 0x28, 0x10, 0, 7, 0, 0x780, 0x440};
  CHECK(same(ArrayView<uint32_t>(msg).first(14), create));
  CHECK(zero_from(ArrayView<uint32_t>(msg).first(kTestMessageDwords), 14));
  CHECK_EQ(msg[kTestMessageDwords], 0xFFFFFFFFu);   // nothing written past the 1 KiB message
  CHECK(vcn_test_message(msg, TestMessage::Destroy, 9));
  const uint32_t destroy[] = {0x28, 0x18, 0, 2, 9, 0};
  CHECK(same(ArrayView<uint32_t>(msg).first(6), destroy));
  CHECK(zero_from(ArrayView<uint32_t>(msg).first(kTestMessageDwords), 6));
  CHECK(!vcn_test_message(msg, TestMessage::Destroy, 0));
  CHECK(!vcn_test_message(ArrayView<uint32_t>(msg).first(10), TestMessage::Create, 1));
}

void test_decode_message_ib() {
  DecodeRingRegs r;
  uint32_t buffer[32] = {};
  // UVD 6: DATA0 0x3BC4, DATA1 0x3BC5, CMD 0x3BC3, NO_OP 0x3BFF.
  CHECK(decode_ring_regs(UvdModel::Uvd60, 0, &r));
  DwordWriter w(buffer);
  CHECK(decode_message_ib(w, r, 0x00000012345FF000ull));
  const uint32_t uvd6[] = {0x3BC4, 0x345FF000, 0x3BC5, 0x12, 0x3BC3, 0, 0x3BFF, 0, 0x3BFF, 0, 0x3BFF, 0, 0x3BFF, 0, 0x3BFF, 0};
  CHECK(same(w, uvd6));
  // VCN 2.0 internal offsets: CMD 0x503, DATA0 0x504, DATA1 0x505, NO_OP 0x53F; the IB carries command 0, not the KMD form.
  CHECK(decode_ring_regs(VcnModel::Vcn20, 0, &r));
  DwordWriter v(buffer);
  CHECK(decode_message_ib(v, r, 0x8000));
  const uint32_t vcn2[] = {0x504, 0x8000, 0x505, 0, 0x503, 0, 0x53F, 0, 0x53F, 0, 0x53F, 0, 0x53F, 0, 0x53F, 0};
  CHECK(same(v, vcn2));
  // VCN 3.0: 0xF / 0x10 / 0x11 / 0x29.
  CHECK(decode_ring_regs(VcnModel::Vcn30, 0, &r));
  DwordWriter v3(buffer);
  CHECK(decode_message_ib(v3, r, 0x100000000ull));
  CHECK_EQ(v3.position(), 16);
  CHECK_EQ(v3.written()[0], 0x10);
  CHECK_EQ(v3.written()[3], 1);
  CHECK_EQ(v3.written()[4], 0xF);
  CHECK_EQ(v3.written()[14], 0x29);
  // A short view fails.
  DwordWriter s(ArrayView<uint32_t>(buffer).first(15));
  CHECK(!decode_message_ib(s, r, 0x1000));
}

void test_decode_package() {
  // Flags follow the non-zero addresses.
  DecodeBuffers b;
  b.message = 0x1000;
  b.bitstream = 0x2000;
  b.target = 0x3000;
  b.feedback = 0x4000;
  b.it_scaling = 0x5000;
  b.extra_flags = dec_flag::kRefBuffer;
  CHECK_EQ(decode_buffer_flags(b), 0x1u | 0x4u | 0x8u | 0x10u | 0x200u | 0x200000u);
  // Every slot lands at its DecodeMessages offset: put a distinct address in each and look at dword (offset / 4).
  DecodeBuffers all;
  uint64_t DecodeBuffers::*const fields[] = {&DecodeBuffers::message,       &DecodeBuffers::dpb,          &DecodeBuffers::target,
                                             &DecodeBuffers::session_context, &DecodeBuffers::bitstream,  &DecodeBuffers::context,
                                             &DecodeBuffers::feedback,      &DecodeBuffers::luma_hist,    &DecodeBuffers::prob_table,
                                             &DecodeBuffers::sclr_coeff,    &DecodeBuffers::it_scaling,   &DecodeBuffers::sclr_target,
                                             &DecodeBuffers::subsample,     &DecodeBuffers::mpeg2_pic_param, &DecodeBuffers::mpeg2_mb_control,
                                             &DecodeBuffers::mpeg2_idct_coeff};
  uint32_t i = 0;
  for (uint64_t DecodeBuffers::*field : fields) {
    all.*field = (uint64_t{0x100 + i} << 32) | (0x1000u * (i + 1));
    ++i;
  }
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  CHECK(write_decode_buffer(w, all));
  CHECK_EQ(w.position(), 33);
  CHECK_EQ(buffer[0], 0x3FFFFFu & ~(0x100u | 0x2000u | 0x4000u | 0x10000u | 0x20000u | 0x200000u));   // every flag with an address slot
  CHECK_EQ(buffer[0x04 / 4], 0x100);       // msg hi
  CHECK_EQ(buffer[0x08 / 4], 0x1000);      // msg lo
  CHECK_EQ(buffer[0x1C / 4], 0x103);       // session context hi
  CHECK_EQ(buffer[0x24 / 4], 0x104);       // bitstream hi
  CHECK_EQ(buffer[0x48 / 4], 0x9000);      // prob table lo
  CHECK_EQ(buffer[0x64 / 4], 0x10C);       // subsample hi
  CHECK_EQ(buffer[0x80 / 4], 0x10000);     // mpeg2 idct coeff lo
  // Refusals: no message, a flag without a slot, a non-canonical address. Nothing is written.
  DwordWriter r(buffer);
  DecodeBuffers bad = b;
  bad.message = 0;
  CHECK(!write_decode_buffer(r, bad));
  bad = b;
  bad.extra_flags = dec_flag::kQuery;
  CHECK(!write_decode_buffer(r, bad));
  bad = b;
  bad.dpb = 0x0001000000000000ull;   // bit 48 set, bits 63:49 clear
  CHECK(!write_decode_buffer(r, bad));
  CHECK_EQ(r.position(), 0);
  // The sign-extended high half is accepted.
  DecodeBuffers high;
  high.message = 0xFFFF800000001000ull;
  DwordWriter h(buffer);
  CHECK(write_decode_buffer(h, high));
  CHECK_EQ(buffer[1], 0xFFFF8000u);
  CHECK_EQ(buffer[0], 1);
}

void test_unified_message_ib() {
  uint32_t buffer[64] = {};
  DwordWriter w(buffer);
  CHECK(unified_message_ib(w, 0x0000001234567000ull, false));
  // Engine info {0x10, ENGINE_INFO, decode 3, 39 dwords x 4 = 0x9C}, package {140, DECODE_BUFFER 1}, flags MSG, msg hi, msg lo, 30 zeros.
  CHECK_EQ(w.position(), 39);
  const uint32_t head[] = {0x10, 0x30000001, 3, 0x9C, 0x8C, 1, 1, 0x12, 0x34567000};
  CHECK(same(w.written().first(9), head));
  CHECK(zero_from(w.written(), 9));
  DwordWriter s(buffer);
  CHECK(unified_message_ib(s, 0x0000001234567000ull, true));
  // Signature {0x10, SIGNATURE, sum, 39}; the sum of the 39 dwords after it is 0x64567150 (worked by hand).
  CHECK_EQ(s.position(), 43);
  const uint32_t signed_head[] = {0x10, 0x30000002, 0x64567150, 39, 0x10, 0x30000001, 3, 0x9C};
  CHECK(same(s.written().first(8), signed_head));
  // Too short a view fails.
  DwordWriter t(ArrayView<uint32_t>(buffer).first(38));
  CHECK(!unified_message_ib(t, 0x1000, false));
}

void test_vcn_encode_ib() {
  uint32_t buffer[64] = {};
  EncodeTestIb ib;
  ib.interface_version = (1u << 16) | 9;
  ib.session_buffer = 0x0000000A00002000ull;
  ib.task_id = 1;
  ib.allowed_max_num_feedbacks = 0;
  // VCN 1.0 create: engine type 1 in the session info; task size = task info 20 + op 8 = 28.
  DwordWriter w(buffer);
  CHECK(vcn_encode_test_ib(w, VcnModel::Vcn10, TestMessage::Create, ib, false));
  const uint32_t vcn1[] = {0x18, 1, 0x10009, 0xA, 0x2000, 1, 0x14, 2, 0x1C, 1, 0, 0x08, 0x01000001};
  CHECK(same(w, vcn1));
  // VCN 3.0 destroy: engine type 0.
  ib.interface_version = (1u << 16) | 30;
  ib.task_id = 2;
  ib.allowed_max_num_feedbacks = 1;
  DwordWriter d(buffer);
  CHECK(vcn_encode_test_ib(d, VcnModel::Vcn30, TestMessage::Destroy, ib, false));
  const uint32_t vcn3[] = {0x18, 1, 0x1001E, 0xA, 0x2000, 0, 0x14, 2, 0x1C, 2, 1, 0x08, 0x01000002};
  CHECK(same(d, vcn3));
  // VCN 2.5 keeps the 1.x/2.x engine type.
  DwordWriter v25(buffer);
  CHECK(vcn_encode_test_ib(v25, VcnModel::Vcn25, TestMessage::Create, ib, false));
  CHECK_EQ(v25.written()[5], 1);
  // VCN 4.0: wrapped in an encode engine-info packet of 4 + 13 = 17 dwords (0x44 bytes).
  ib.interface_version = (1u << 16) | 15;
  DwordWriter u(buffer);
  CHECK(vcn_encode_test_ib(u, VcnModel::Vcn40, TestMessage::Create, ib, false));
  const uint32_t vcn4[] = {0x10, 0x30000001, 2, 0x44, 0x18, 1, 0x1000F, 0xA, 0x2000, 0, 0x14, 2, 0x1C, 2, 1, 0x08, 0x01000001};
  CHECK(same(u, vcn4));
  // With the signature: n = 17 dwords; the sum of the 17 dwords above.
  uint32_t sum = 0;
  for (const uint32_t word : vcn4) sum += word;
  DwordWriter us(buffer);
  CHECK(vcn_encode_test_ib(us, VcnModel::Vcn50, TestMessage::Create, ib, true));
  CHECK_EQ(us.position(), 21);
  CHECK_EQ(buffer[2], sum);
  CHECK_EQ(buffer[3], 17);
  // Refusals.
  DwordWriter r(buffer);
  CHECK(!vcn_encode_test_ib(r, VcnModel::None, TestMessage::Create, ib, false));
  EncodeTestIb no_buffer = ib;
  no_buffer.session_buffer = 0;
  CHECK(!vcn_encode_test_ib(r, VcnModel::Vcn20, TestMessage::Create, no_buffer, false));
  CHECK_EQ(r.position(), 0);
  DwordWriter s(ArrayView<uint32_t>(buffer).first(12));
  CHECK(!vcn_encode_test_ib(s, VcnModel::Vcn20, TestMessage::Create, ib, false));
  DwordWriter s4(ArrayView<uint32_t>(buffer).first(16));
  CHECK(!vcn_encode_test_ib(s4, VcnModel::Vcn40, TestMessage::Create, ib, false));
}

void test_uvd_encode_ib() {
  uint32_t buffer[32] = {};
  EncodeTestIb ib;
  ib.interface_version = enc_op::kUvdEncInterfaceVersion;
  ib.session_buffer = 0x0000000100400000ull;
  DwordWriter w(buffer);
  CHECK(uvd_encode_test_ib(w, TestMessage::Create, ib));
  const uint32_t create[] = {0x18, 1, 0, 0x10001, 1, 0x00400000, 0x14, 2, 0x1C, 0, 0, 0x08, 0x08000001};
  CHECK(same(w, create));
  DwordWriter d(buffer);
  CHECK(uvd_encode_test_ib(d, TestMessage::Destroy, ib));
  CHECK_EQ(d.written()[12], 0x08000002);
  ib.session_buffer = 0;
  DwordWriter r(buffer);
  CHECK(!uvd_encode_test_ib(r, TestMessage::Create, ib) && r.position() == 0);
}

void test_vce_ib() {
  static uint32_t ib[kVceTestIbDwords + 1];
  for (uint32_t& word : ib) word = 0xCCCCCCCCu;
  const uint64_t feedback = 0x0000000200100400ull;
  CHECK(vce_test_ib(ib, TestMessage::Create, 1, false, feedback));
  const uint32_t create[] = {0x0C, 1, 1, 0x30, 0x01000001, 0, 0x42, 0x0A, 1, 0x80, 0x60, 0x100, 0x100, 0x0C, 0,
                             0x14, 0x05000005, 2, 0x00100400, 1};
  CHECK(same(ArrayView<uint32_t>(ib).first(20), create));
  CHECK(zero_from(ArrayView<uint32_t>(ib).first(kVceTestIbDwords), 20));
  CHECK_EQ(ib[kVceTestIbDwords], 0xCCCCCCCCu);
  // Firmware major >= 52: 0x40 bytes with four zero pre-encode dwords.
  CHECK(vce_test_ib(ib, TestMessage::Create, 1, true, feedback));
  const uint32_t create52[] = {0x0C, 1, 1, 0x40, 0x01000001, 0, 0x42, 0x0A, 1, 0x80, 0x60, 0x100, 0x100, 0x0C, 0, 0, 0, 0, 0,
                               0x14, 0x05000005, 2, 0x00100400, 1};
  CHECK(same(ArrayView<uint32_t>(ib).first(24), create52));
  CHECK(zero_from(ArrayView<uint32_t>(ib).first(kVceTestIbDwords), 24));
  CHECK(vce_test_ib(ib, TestMessage::Destroy, 1, true, feedback));
  const uint32_t destroy[] = {0x0C, 1, 1, 0x14, 0x05000005, 2, 0x00100400, 1, 0x08, 0x02000001};
  CHECK(same(ArrayView<uint32_t>(ib).first(10), destroy));
  CHECK(zero_from(ArrayView<uint32_t>(ib).first(kVceTestIbDwords), 10));
  ib[0] = 0x55;
  CHECK(!vce_test_ib(ib, TestMessage::Create, 0, false, feedback));
  CHECK(!vce_test_ib(ib, TestMessage::Create, 1, false, 0));
  CHECK(!vce_test_ib(ArrayView<uint32_t>(ib).first(kVceTestIbDwords - 1), TestMessage::Create, 1, false, feedback));
  CHECK_EQ(ib[0], 0x55);
}

void test_jpeg_ib() {
  JpegRingRegs r;
  CHECK(jpeg_ring_regs(JpegModel::Jpeg20, &r));
  uint32_t buffer[32] = {};
  DwordWriter w(buffer);
  CHECK(jpeg_test_ib(w, r));
  // PACKETJ(JPEG_PITCH 0x401F), 0xDEADBEEF, seven NOP pairs.
  const uint32_t words[] = {0x401F, 0xDEADBEEF, 0x60000000u, 0, 0x60000000u, 0, 0x60000000u, 0, 0x60000000u, 0, 0x60000000u, 0,
                            0x60000000u, 0, 0x60000000u, 0};
  CHECK(same(w, words));
  CHECK(jpeg_ring_regs(JpegModel::Jpeg403, &r));
  DwordWriter v(buffer);
  CHECK(jpeg_test_ib(v, r));
  CHECK_EQ(v.written()[0], r.jpeg_pitch);
  CHECK_EQ(v.position(), 16);
  JpegRingRegs none;
  DwordWriter n(buffer);
  CHECK(!jpeg_test_ib(n, none) && n.position() == 0);
  DwordWriter s(ArrayView<uint32_t>(buffer).first(15));
  CHECK(!jpeg_test_ib(s, r));
}

}  // namespace

int main() {
  test_uvd_messages();
  test_vcn_messages();
  test_decode_message_ib();
  test_decode_package();
  test_unified_message_ib();
  test_vcn_encode_ib();
  test_uvd_encode_ib();
  test_vce_ib();
  test_jpeg_ib();
  if (g_failed != 0) {
    printf("AmdVideoTestIbsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoTestIbsTest: all passed\n");
  return 0;
}
