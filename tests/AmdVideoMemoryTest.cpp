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

// Host test of the VCPU buffer layouts and address rules of the AMD video unit (AmdVideoMemory) against docs/Hardware/AMD/VideoCodecs.md
// section 7: window offsets and register values worked out by hand, and the refusals for addresses the engines cannot reach.
#include <stdio.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"

using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_page_align() {
  uint64_t v = 0;
  CHECK(page_align(0, &v) && v == 0);
  CHECK(page_align(1, &v) && v == 4096);
  CHECK(page_align(4096, &v) && v == 4096);
  CHECK(!page_align(UINT64_MAX, &v));
  CHECK(!page_align(UINT64_MAX - 4094, &v));
  CHECK(page_align(UINT64_MAX - 4095 - 4095, &v) && v == (UINT64_MAX & ~uint64_t{4095}));
}

void test_uvd() {
  UvdLayout l;
  // UVD 6: ucode 0x30000 bytes -> page_align(0x30008) = 0x31000; heap 256K; stack 200K + 40 x 50K.
  CHECK(uvd_layout(UvdModel::Uvd60, 0x30000, 40, 0x123400000ull, &l));
  CHECK_EQ(l.window[0].offset, 256);
  CHECK_EQ(l.window[0].bytes, 0x31000 - 256);
  CHECK_EQ(l.window[1].offset, 0x31000);
  CHECK_EQ(l.window[1].bytes, 0x40000);
  CHECK_EQ(l.window[2].offset, 0x71000);
  CHECK_EQ(l.window[2].bytes, 200 * 1024 + 40 * 50 * 1024);
  CHECK_EQ(l.buffer_bytes, 0x71000 + 200 * 1024 + 40 * 50 * 1024);
  CHECK_EQ(l.window[0].offset_register, 256 >> 3);    // relative, in 8-byte units
  CHECK_EQ(l.window[0].size_register, 0x31000 - 256); // bytes
  CHECK_EQ(l.window[1].offset_register, 0x31000 >> 3);
  // UVD 4.2: absolute address >> 3, sizes >> 3.
  CHECK(uvd_layout(UvdModel::Uvd42, 0x30000, 10, 0x80000000ull, &l));
  CHECK_EQ(l.window[0].offset_register, (0x80000000ull + 256) >> 3);
  CHECK_EQ(l.window[0].size_register, (0x31000 - 256) >> 3);
  CHECK_EQ(l.window[2].size_register, (200 * 1024 + 10 * 50 * 1024) >> 3);
  // Refusals.
  CHECK(!uvd_layout(UvdModel::Uvd42, 0x30000, 10, (uint64_t{1} << 40) - 4096, &l));   // buffer runs past 40 bits
  CHECK(!uvd_layout(UvdModel::Uvd31, 0x30000, 10, UINT64_MAX, &l));
  CHECK(!uvd_layout(UvdModel::Uvd60, 0x30000, 20, 0, &l));        // sessions 10 or 40
  CHECK(!uvd_layout(UvdModel::Uvd22, 0x30000, 10, 0, &l));
  CHECK(!uvd_layout(UvdModel::None, 0x30000, 10, 0, &l));
  CHECK(!uvd_layout(UvdModel::Uvd70, 0, 10, 0, &l) || l.window[0].bytes > 0);
  CHECK(!uvd_layout(UvdModel::Uvd70, UINT32_MAX, 40, 0, &l));   // the firmware window no longer fits the 32-bit size register
}

void test_vce() {
  VceLayout l;
  CHECK(vce_layout(VceModel::Vce30, 2, 0x100000000ull, &l));
  CHECK_EQ(l.pipes, 2);
  CHECK_EQ(l.bar, 0x1000000);
  CHECK_EQ(l.window[0][0].offset, 256);
  CHECK_EQ(l.window[0][0].bytes, 384 * 1024 - 256);
  CHECK_EQ(l.window[0][1].offset, 384 * 1024);
  CHECK_EQ(l.window[0][2].offset, 384 * 1024 + 64 * 1024);
  CHECK_EQ(l.window[0][2].bytes, 16 * 1024 * 16 + 52 * 1024);
  CHECK_EQ(l.window[1][1].offset, 384 * 1024 + 64 * 1024 + 16 * 1024 * 16 + 52 * 1024);
  CHECK_EQ(l.buffer_bytes, 384 * 1024 + 2 * (64 * 1024 + 16 * 1024 * 16 + 52 * 1024));
  CHECK_EQ(l.window[1][2].offset_register, (l.window[1][2].offset) & 0x0FFFFFFF);
  CHECK(vce_layout(VceModel::Vce20, 1, 0x10000, &l) && l.buffer_bytes == 256 * 1024 + 64 * 1024 + 24 * 1024 * 17);
  CHECK(!vce_layout(VceModel::Vce20, 2, 0x10000, &l));
  // VCE 1.0: data rounded to 32 KiB, absolute offsets, 32 KiB aligned under 4 GiB.
  CHECK_EQ(kVce1DataBytes, 0x28000);   // 7808 x 17 = 132736 -> 163840
  CHECK(vce_layout(VceModel::Vce10, 1, 0x40008000ull, &l));
  CHECK_EQ(l.window[0][0].offset_register, 0x40008000u + 256);
  CHECK_EQ(l.window[0][2].offset_register, 0x40008000u + 256 * 1024 + 64 * 1024);
  CHECK(!vce_layout(VceModel::Vce10, 1, 0x40004000ull, &l));         // not 32 KiB aligned
  CHECK(!vce_layout(VceModel::Vce10, 1, 0xFFFF8000ull, &l));         // runs past 4 GiB
  CHECK(!vce_layout(VceModel::Vce30, 1, uint64_t{1} << 40, &l));
  // VCE 4 (Sequences 2.2): firmware 384 KiB at 256, stack at 256 + 384 KiB, data after the stack; window numbers in bits 27:24; 48-bit BAR.
  CHECK(vce_layout(VceModel::Vce40, 1, 0x0000A01234567800ull, &l));
  CHECK_EQ(l.bar, 0x12345678);
  CHECK_EQ(l.bar_high, 0xA0);
  CHECK_EQ(l.window[0][0].offset_register, 256);
  CHECK_EQ(l.window[0][0].size_register, 384 * 1024);
  CHECK_EQ(l.window[0][1].offset_register, (256 + 384 * 1024) | (1u << 24));
  CHECK_EQ(l.window[0][1].size_register, 64 * 1024);
  CHECK_EQ(l.window[0][2].offset_register, (256 + 448 * 1024) | (2u << 24));
  CHECK_EQ(l.window[0][2].size_register, 16 * 1024 * 16 + 52 * 1024);
  CHECK_EQ(l.buffer_bytes, 256 + 448 * 1024 + 16 * 1024 * 16 + 52 * 1024);
  CHECK(!vce_layout(VceModel::Vce40, 2, 0, &l));                        // one pipe
  CHECK(!vce_layout(VceModel::Vce40, 1, uint64_t{1} << 48, &l));        // beyond the 48-bit BAR
  CHECK(!vce_layout(VceModel::Vce40, 1, (uint64_t{1} << 48) - 4096, &l));
  CHECK(!vce_layout(VceModel::None, 1, 0, &l));
  CHECK(!vce_layout(VceModel::Vce30, 0, 0, &l) && !vce_layout(VceModel::Vce30, 3, 0, &l));
}

void test_vcn() {
  VcnLayout l;
  // VCN 3: ucode 0x100000 -> page_align(+4) = 0x101000.
  CHECK(vcn_layout(VcnModel::Vcn30, 0x100000, false, 0, &l));
  CHECK_EQ(l.firmware.offset, 256);
  CHECK_EQ(l.firmware.bytes, 0x101000);
  CHECK_EQ(l.firmware_part, 0x101000);
  CHECK_EQ(l.stack.offset, 0x101000);
  CHECK_EQ(l.context.offset, 0x101000 + 128 * 1024);
  CHECK_EQ(l.shared.offset, 0x101000 + 128 * 1024 + 512 * 1024);
  CHECK_EQ(l.shared.bytes, 4096);
  CHECK_EQ(l.buffer_bytes, l.shared.offset + 4096);
  // PSP load: no firmware part.
  CHECK(vcn_layout(VcnModel::Vcn40, 0xFFFF8, true, 0x10000, &l));
  CHECK_EQ(l.firmware_part, 0);
  CHECK_EQ(l.firmware.bytes, 0x100000);   // 0xFFFF8 + 8
  CHECK_EQ(l.stack.offset, 0);
  CHECK_EQ(l.shared.bytes, 0x11000);      // 148 + 64K
  CHECK_EQ(l.log_offset, 0x1000);         // the log starts at the page after the structure
  CHECK(vcn_layout(VcnModel::Vcn50, 0, true, 0, &l) && l.shared.bytes == 4096 && l.log_offset == 0);
  CHECK(vcn_layout(VcnModel::Vcn50, 0, true, 4096, &l) && l.shared.bytes == 8192 && l.log_offset == 4096);
  CHECK(vcn_layout(VcnModel::Vcn50, 0, true, 4097, &l) && l.shared.bytes == 12288);
  CHECK(!vcn_layout(VcnModel::None, 0x1000, false, 0, &l));
  CHECK(!vcn_layout(VcnModel::Vcn30, 0x1000, false, uint64_t{1} << 33, &l));
}

void test_address_rules() {
  CHECK(uvd_segment_ok(0x10000000, 0x10000000));
  CHECK(!uvd_segment_ok(0x10000000, 0x10000001));
  CHECK(!uvd_segment_ok(0x0FFFFFFF, 2));
  CHECK(!uvd_segment_ok(0x1000, 0));
  CHECK(!uvd_segment_ok(uint64_t{1} << 40, 1));
  CHECK(!uvd_segment_ok((uint64_t{1} << 40) - 1, 2));
  CHECK(!uvd_segment_ok(0, UINT64_MAX));
  CHECK(uvd_same_segment(0x23000000, 0x2F000000, 0x1000) && !uvd_same_segment(0x23000000, 0x33000000, 0x1000));
  CHECK_EQ(uvd_addr_ext_nibble(0x30000000ull), 0x3);
  CHECK_EQ(uvd_addr_ext_nibble(0xF710000000ull), 0x1);
  CHECK_EQ(uvd_ext40(0xAB12345678ull, kExt40IndexRing), 0x800700ABu);
  CHECK_EQ(uvd_ext40(0x0100000000ull, kExt40IndexVcpu), 0x80090001u);
  CHECK(vce_low4g_ok(0xFFFFF000, 0x1000) && !vce_low4g_ok(0xFFFFF000, 0x1001) && !vce_low4g_ok(0, 0));
  CHECK(!vce_low4g_ok(UINT64_MAX, 1));
  CHECK(fence40_ok(0xFFFFFFFFFCull) && !fence40_ok(uint64_t{1} << 40) && !fence40_ok(0x1002));
}

}  // namespace

int main() {
  test_page_align();
  test_uvd();
  test_vce();
  test_vcn();
  test_address_rules();
  if (g_failed == 0) printf("AmdVideoMemoryTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
