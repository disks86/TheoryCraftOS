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

// Host test of the GC 12.0 queue descriptors (docs/Hardware/AMD/Navi4x.md 10.3, Navi4x.Structures.md section 1). The expected dwords
// are worked out by hand from the tables of 10.3 and the field positions of the KernelRegisters companion, at the byte offsets of
// section 1 (not through the generated names), so a layout or value slip in either shows up. Every refusal leaves the output untouched.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqd.hpp"

using namespace hardware::amd_navi4x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPoison = 0xA5A5A5A5u;

std::vector<uint32_t> poisoned(uint32_t dwords) { return std::vector<uint32_t>(dwords, kPoison); }
ArrayView<uint32_t> view(std::vector<uint32_t>& v) { return ArrayView<uint32_t>(v.data(), v.size()); }
bool untouched(const std::vector<uint32_t>& v) {
  for (uint32_t x : v) if (x != kPoison) return false;
  return true;
}
uint32_t at_byte(const std::vector<uint32_t>& v, uint32_t byte) { return v[byte / 4]; }

ComputeQueueConfig kernel_compute() {
  ComputeQueueConfig c;
  c.kind = ComputeQueueKind::kKernel;
  c.mqd_address = 0x0000800012340000ull;
  c.ring_address = 0x0000800012350000ull;
  c.ring_bytes = 64 * 1024;
  c.eop_address = 0x0000800012360000ull;
  c.rptr_report_address = 0x0000800012370010ull;
  c.wptr_poll_address = 0x0000800012370020ull;
  c.doorbell = true;
  c.doorbell_index = 0x40;
  c.doorbell_control_default = 0x00000000;
  return c;
}

void test_generated_layout() {
  // Byte offsets of section 1, checked against a few generated names.
  CHECK(mqd_gfx::kDwords == 512 && mqd_sdma::kDwords == 128 && mqd_compute::kDwords == 512);
  CHECK(mqd_gfx::kCpMqdBaseAddr * 4 == 0x200 && mqd_gfx::kCpGfxHqdCntl * 4 == 0x244 && mqd_gfx::kCpGfxMqdControl * 4 == 0x288);
  CHECK(mqd_gfx::kFenceAddressLo == 510 && mqd_sdma::kSdmaxRlcxMcuDbg1 * 4 == 0x074 && mqd_sdma::kSdmaQueueId == 127);
  CHECK(mqd_compute::kCpHqdPqControl == 145 && mqd_compute::kCpHqdEopControl == 167 && mqd_compute::kCpHqdActive == 130);
  CHECK(mqd_compute::kFenceAddressLo == 446 && mqd_compute::kFenceAddressHi == 447 && mqd_compute::kComputeMiscReserved == 32);
}

void test_compute_kernel() {
  auto out = poisoned(512);
  ComputeQueueConfig c = kernel_compute();
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK(out[0] == 0xC0310800u && out[11] == 1);
  CHECK(out[23] == 0xFFFFFFFFu && out[24] == 0xFFFFFFFFu && out[26] == 0xFFFFFFFFu && out[27] == 0xFFFFFFFFu);
  CHECK(out[32] == 7);
  CHECK(at_byte(out, 0x200) == 0x12340000u && at_byte(out, 0x204) == 0x8000);          // cp_mqd_base_addr_lo/hi
  CHECK(out[165] == 0x00123600u && out[166] == 0x80);                                     // EOP >> 8
  CHECK(out[167] == 8);                                                                // default 6 with EOP_SIZE = 8
  CHECK(out[162] == 0x100);                                                            // cp_mqd_control
  CHECK(out[136] == 0x00123500u && out[137] == 0x80);                                     // ring >> 8
  CHECK(out[139] == 0x12370010u && out[140] == 0x8000 && out[141] == 0x12370020u && out[142] == 0x8000);
  // PQ_CONTROL: 0x00308509 with QUEUE_SIZE = log2(65536/4) - 1 = 13 (bits 5:0), RPTR_BLOCK_SIZE 9 (13:8), UNORD_DISPATCH (28),
  // TUNNEL_DISPATCH 0 (29), PRIV_STATE (30), KMD_QUEUE (31), NO_UPDATE_RPTR (27) clear for a kernel queue.
  uint32_t pq = (0x00308509u & ~0x3Fu & ~(0x3Fu << 8)) | 13 | (9u << 8);
  pq = (pq | (1u << 28) | (1u << 30) | (1u << 31)) & ~(1u << 29) & ~(1u << 27);
  CHECK(out[145] == ((pq & ~reg::kCpHqdPqControl_Tmz.mask())));
  // Doorbell: DOORBELL_OFFSET at bits 27:2, DOORBELL_EN (30).
  CHECK(out[143] == ((0x40u << 2) | (1u << 30)));
  CHECK(out[133] == 0 && out[134] == 0 && out[152] == 0 && out[131] == 0 && out[130] == 1);
  CHECK(out[132] == ((0x0BE05501u & ~(0x3FFu << 8)) | (0x55u << 8)));                // PRELOAD_SIZE = 0x55
  CHECK(out[149] == 0x00300000u);                                                      // MIN_IB_AVAIL_SIZE = 3 (bits 21:20)
  CHECK(out[135] == (reg::kCpHqdQuantum_QuantumEn.place(1) | reg::kCpHqdQuantum_QuantumScale.place(1) |
                     reg::kCpHqdQuantum_QuantumDuration.place(1)));
  CHECK(out[138] == 0 && out[182] == 0 && out[183] == 0 && out[184] == 0 && out[446] == 0);
  // Every dword not named above is zero.
  const uint32_t named[] = {0, 11, 23, 24, 26, 27, 32, 128, 129, 130, 132, 135, 136, 137, 139, 140, 141, 142, 143, 145, 149, 162, 165, 166, 167};
  for (uint32_t i = 0; i < 512; ++i) {
    bool is_named = false;
    for (uint32_t n : named) is_named |= n == i;
    if (!is_named) CHECK(out[i] == 0);
  }
  uint32_t direct = 0;
  CHECK(compute_pq_control(c, &direct) == MqdStatus::kOk && direct == out[145]);
}

void test_compute_kinds() {
  auto out = poisoned(512);
  ComputeQueueConfig c = kernel_compute();
  c.kind = ComputeQueueKind::kMes;
  c.mes_quantum_default = 0x12345678;
  c.doorbell = false;
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK(out[135] == 0x12345678u && out[184] == (1u << 15) && out[143] == 0);
  CHECK((out[145] & (1u << 27)) != 0 && (out[145] & (3u << 30)) == (3u << 30));       // NO_UPDATE_RPTR, PRIV_STATE, KMD_QUEUE

  c.kind = ComputeQueueKind::kKiq;
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK((out[145] & (1u << 27)) != 0 && out[184] == 0 && out[135] != 0x12345678u);

  c.kind = ComputeQueueKind::kUser;
  c.tunnel = true;
  c.tmz = true;
  c.fence_address = 0x0000700000001000ull;
  c.pipe_priority = 2;
  c.queue_priority = 15;
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK((out[145] & ((1u << 27) | (1u << 30) | (1u << 31))) == 0);                    // no kernel or firmware bits
  CHECK((out[145] & (1u << 29)) != 0 && (out[145] & reg::kCpHqdPqControl_Tmz.mask()) != 0);
  CHECK(out[446] == 0x00001000u && out[447] == 0x7000 && out[133] == 2 && out[134] == 15);

  // Doorbell control keeps the register default's other bits and clears SOURCE and HIT.
  c = kernel_compute();
  c.doorbell_control_default = 0xFFFFFFFFu;
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk);
  const uint32_t keep = ~(reg::kCpHqdPqDoorbellControl_DoorbellOffset.mask() | reg::kCpHqdPqDoorbellControl_DoorbellSource.mask() |
                          reg::kCpHqdPqDoorbellControl_DoorbellHit.mask());
  CHECK(out[143] == ((0xFFFFFFFFu & keep) | (0x40u << 2)));
}

void test_compute_refusals() {
  const auto refused = [](ComputeQueueConfig c, MqdStatus want, uint32_t dwords = 512) {
    auto out = poisoned(dwords);
    const MqdStatus got = build_compute_mqd(c, view(out));
    CHECK(got == want);
    CHECK(untouched(out));
  };
  refused(kernel_compute(), MqdStatus::kShort, 511);
  ComputeQueueConfig c = kernel_compute();
  c.ring_address += 0x80;   refused(c, MqdStatus::kBadAlignment);
  c = kernel_compute(); c.eop_address += 4; refused(c, MqdStatus::kBadAlignment);
  c = kernel_compute(); c.mqd_address += 2; refused(c, MqdStatus::kBadAlignment);
  c = kernel_compute(); c.rptr_report_address += 1; refused(c, MqdStatus::kBadAlignment);
  c = kernel_compute(); c.wptr_poll_address = 1ull << 48; refused(c, MqdStatus::kBadAddress);
  c = kernel_compute(); c.ring_bytes = 3000; refused(c, MqdStatus::kBadSize);
  c = kernel_compute(); c.ring_bytes = 4; refused(c, MqdStatus::kBadSize);
  c = kernel_compute(); c.ring_bytes = 0; refused(c, MqdStatus::kBadSize);
  c = kernel_compute(); c.doorbell_index = 1u << 26; refused(c, MqdStatus::kBadValue);
  c = kernel_compute(); c.pipe_priority = 4; refused(c, MqdStatus::kBadValue);
  c = kernel_compute(); c.queue_priority = 16; refused(c, MqdStatus::kBadValue);
  c = kernel_compute(); c.kind = ComputeQueueKind::kUser; c.fence_address = 6; refused(c, MqdStatus::kBadAlignment);
  // A doorbell index that does not fit is fine when there is no doorbell.
  c = kernel_compute(); c.doorbell = false; c.doorbell_index = 1u << 26;
  auto out = poisoned(512);
  CHECK(build_compute_mqd(c, view(out)) == MqdStatus::kOk && out[143] == 0);
  // The smallest ring: 8 bytes gives QUEUE_SIZE 0.
  c.ring_bytes = 8;
  uint32_t pq = 0;
  CHECK(compute_pq_control(c, &pq) == MqdStatus::kOk && (pq & 0x3F) == 0);
}

GfxQueueConfig kernel_gfx() {
  GfxQueueConfig c;
  c.mqd_address = 0x0000800020000000ull;
  c.ring_address = 0x0000800020010000ull;
  c.ring_bytes = 256 * 1024;
  c.rptr_report_address = 0x0000800020020000ull;
  c.wptr_poll_address = 0x0000800020020008ull;
  c.doorbell_index = 0x20;
  return c;
}

void test_gfx() {
  auto out = poisoned(512);
  GfxQueueConfig c = kernel_gfx();
  CHECK(build_gfx_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK(at_byte(out, 0x200) == 0x20000000u && at_byte(out, 0x204) == 0x8000);
  CHECK(at_byte(out, 0x288) == (0x100u | reg::kCpGfxMqdControl_PrivState.mask()));
  CHECK(at_byte(out, 0x20c) == 0 && at_byte(out, 0x218) == 0 && at_byte(out, 0x21c) == 0x00000A01u);
  CHECK(at_byte(out, 0x220) == 0x00200100u && at_byte(out, 0x224) == 0x80);
  CHECK(at_byte(out, 0x22c) == 0x20020000u && at_byte(out, 0x230) == 0x8000);
  CHECK(at_byte(out, 0x234) == 0x20020008u && at_byte(out, 0x238) == 0x8000);
  // RB_BUFSZ = log2(262144 / 4) - 1 = 15 (5:0), RB_BLKSZ = 13 (13:8), KMD_QUEUE for a kernel queue, on the 0x00F00000 default.
  CHECK(at_byte(out, 0x244) == (0x00F00000u | 15 | (13u << 8) | reg::kCpGfxHqdCntl_KmdQueue.mask()));
  CHECK(at_byte(out, 0x23c) == ((0x20u << 2) | reg::kCpRbDoorbellControl_DoorbellEn.mask()));
  CHECK(at_byte(out, 0x208) == 1 && at_byte(out, 0x228) == 0 && at_byte(out, 0x254) == 0 && at_byte(out, 0x258) == 0);
  CHECK(out[0] == 0 && out[1] == 0 && out[4] == 0 && out[510] == 0 && out[511] == 0);

  // A protected user queue on a big-endian host.
  c.user = true;
  c.tmz = true;
  c.big_endian_host = true;
  c.shadow_address = 0x0000700000100000ull;
  c.fw_work_area_address = 0x0000700000200100ull;
  c.fence_address = 0x0000700000300004ull;
  CHECK(build_gfx_mqd(c, view(out)) == MqdStatus::kOk);
  CHECK(at_byte(out, 0x244) == (0x00F00000u | 15 | (13u << 8) | reg::kCpGfxHqdCntl_TmzMatch.mask() |
                                reg::kCpGfxHqdCntl_RbNonPriv.mask() | reg::kCpGfxHqdCntl_BufSwap.place(1)));
  CHECK(out[0] == 0x00100000u && out[1] == 0x7000 && out[4] == 0x00200100u && out[5] == 0x7000);
  CHECK(out[510] == 0x00300004u && out[511] == 0x7000);

  const auto refused = [](GfxQueueConfig g, MqdStatus want, uint32_t dwords = 512) {
    auto o = poisoned(dwords);
    CHECK(build_gfx_mqd(g, view(o)) == want);
    CHECK(untouched(o));
  };
  refused(kernel_gfx(), MqdStatus::kShort, 100);
  GfxQueueConfig g = kernel_gfx(); g.ring_address += 0x10; refused(g, MqdStatus::kBadAlignment);
  g = kernel_gfx(); g.ring_bytes = 16; refused(g, MqdStatus::kBadSize);   // RB_BLKSZ would be negative
  g = kernel_gfx(); g.ring_bytes = 0x30000; refused(g, MqdStatus::kBadSize);
  g = kernel_gfx(); g.doorbell_index = 1u << 26; refused(g, MqdStatus::kBadValue);
  g = kernel_gfx(); g.mqd_address = 1ull << 50; refused(g, MqdStatus::kBadAddress);
  g = kernel_gfx(); g.user = true; g.shadow_address = 0x80; refused(g, MqdStatus::kBadAlignment);
  g = kernel_gfx(); g.user = true; g.fw_work_area_address = 0x1080; refused(g, MqdStatus::kBadAlignment);
  // A kernel queue ignores the user buffers.
  g = kernel_gfx(); g.shadow_address = 0x80;
  auto o = poisoned(512);
  CHECK(build_gfx_mqd(g, view(o)) == MqdStatus::kOk && o[0] == 0);
  g.ring_bytes = 32;   // the smallest ring: RB_BUFSZ 2, RB_BLKSZ 0
  CHECK(build_gfx_mqd(g, view(o)) == MqdStatus::kOk && (o[145] & 0x3F3F) == 2);
}

void test_sdma() {
  SdmaQueueConfig c;
  c.ring_address = 0x0000800030000000ull;
  c.ring_bytes = 4096;
  c.rptr_report_address = 0x0000800030001000ull;
  c.wptr_poll_address = 0x0000800030001008ull;
  c.ib_cntl = 0x00000101;
  c.doorbell_index = 0x1E0;
  c.csa_address = 0x0000800030002000ull;
  c.fence_address = 0x0000800030003000ull;
  auto out = poisoned(128);
  CHECK(build_sdma_mqd(c, view(out)) == MqdStatus::kOk);
  // RB_SIZE = log2(1024 dwords) = 10 at bits 5:1, RPTR_WRITEBACK_ENABLE (12), RPTR_WRITEBACK_TIMER 4 at 20:16, MCU_WPTR_POLL_ENABLE.
  CHECK(out[0] == ((10u << 1) | reg::kSdma0Queue0RbCntl_RptrWritebackEnable.mask() | (4u << 16) |
                   reg::kSdma0Queue0RbCntl_McuWptrPollEnable.mask()));
  CHECK(at_byte(out, 0x004) == 0x00300000u && at_byte(out, 0x008) == 0x80);
  CHECK(at_byte(out, 0x01c) == 0x30001000u && at_byte(out, 0x020) == 0x8000);
  CHECK(at_byte(out, 0x060) == 0x30001008u && at_byte(out, 0x064) == 0x8000);
  CHECK(at_byte(out, 0x024) == 0x101 && at_byte(out, 0x044) == (0x1E0u << 2));
  CHECK(at_byte(out, 0x03c) == reg::kSdma0Queue0Doorbell_Enable.mask() && at_byte(out, 0x040) == 0);
  CHECK(at_byte(out, 0x068) == 0x4000 && at_byte(out, 0x05c) == 0xF);
  CHECK(at_byte(out, 0x048) == 0x30002000u && at_byte(out, 0x04c) == 0x8000);
  CHECK(at_byte(out, 0x070) == 0x30003000u && at_byte(out, 0x074) == 0x8000);
  CHECK(out[126] == 0 && out[127] == 0 && out[3] == 0 && out[5] == 0);

  const auto refused = [](SdmaQueueConfig s, MqdStatus want, uint32_t dwords = 128) {
    auto o = poisoned(dwords);
    CHECK(build_sdma_mqd(s, view(o)) == want);
    CHECK(untouched(o));
  };
  refused(c, MqdStatus::kShort, 127);
  SdmaQueueConfig s = c; s.ring_bytes = 2; refused(s, MqdStatus::kBadSize);
  s = c; s.ring_bytes = 5000; refused(s, MqdStatus::kBadSize);
  s = c; s.csa_address += 2; refused(s, MqdStatus::kBadAlignment);
  s = c; s.fence_address = 1ull << 49; refused(s, MqdStatus::kBadAddress);
  s = c; s.doorbell_index = 1u << 26; refused(s, MqdStatus::kBadValue);
  s = c; s.ring_address += 4; refused(s, MqdStatus::kBadAlignment);
  // The largest ring a 32-bit size holds (2^29 dwords) fits the five-bit RB_SIZE.
  s = c; s.ring_bytes = 0x80000000u;
  auto big = poisoned(128);
  CHECK(build_sdma_mqd(s, view(big)) == MqdStatus::kOk && reg::kSdma0Queue0RbCntl_RbSize.take(big[0]) == 29);
  s = c; s.ring_bytes = 4; auto o = poisoned(128);
  CHECK(build_sdma_mqd(s, view(o)) == MqdStatus::kOk && reg::kSdma0Queue0RbCntl_RbSize.take(o[0]) == 0);
}

void test_status_names() {
  CHECK(mqd_status_name(MqdStatus::kOk)[0] == 'o');
  for (MqdStatus s : {MqdStatus::kShort, MqdStatus::kBadAlignment, MqdStatus::kBadAddress, MqdStatus::kBadSize, MqdStatus::kBadValue}) {
    CHECK(mqd_status_name(s)[0] != '?');
  }
}

}  // namespace

int main() {
  test_generated_layout();
  test_compute_kernel();
  test_compute_kinds();
  test_compute_refusals();
  test_gfx();
  test_sdma();
  test_status_names();
  if (g_failed) {
    printf("AmdNavi4xMqdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xMqdTest: all passed\n");
  return 0;
}
