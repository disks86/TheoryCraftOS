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

// Host test of the MMSCH (SR-IOV) init tables and hand-off of the AMD video unit (AmdVideoMmsch) against docs/Hardware/AMD/VideoCodecs.md
// section 7.10 and VideoCodecs.Sequences.md sections 1 and 2. The expected tables are written out entry by entry from the step lists with
// an encoder of the test's own (absolute register offsets worked out from the segment bases by hand), and compared dword for dword:
// UVD 7 (driver and PSP load, two instances, a harvested one), VCE 4 alone and after UVD 7, VCN 2.0, 2.5, 3.0, 4.0 with the JPEG 4.0 list
// appended, 4.0.3 and 5.0.1, the JPEG 4.0.3 / 5.0.1 ring tables. The hand-off of every version against a register model of the mailbox
// (register order, mailbox value, the poll budget and its delays, timeouts, a dead device, the v4 init_status rule, the v1.0 doorbell).
// Truncated tables, corrupted headers and unaddressable registers are refused.
#include <stdio.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMmsch.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The test's own encoder of the commands of Sequences 1.1.
struct Expect {
  std::vector<uint32_t> d;
  void w(uint32_t abs, uint32_t v) { d.push_back(abs), d.push_back(v); }
  void rmw(uint32_t abs, uint32_t mask, uint32_t data) { d.push_back(abs | 0x30000000u), d.push_back(data), d.push_back(mask); }
  void p(uint32_t abs, uint32_t mask, uint32_t value) { d.push_back(abs | 0x20000000u), d.push_back(mask), d.push_back(value); }
  void end() { d.push_back(0xF0000000u); }
  void w64(uint32_t lo, uint32_t hi, uint64_t v) { w(lo, static_cast<uint32_t>(v)), w(hi, static_cast<uint32_t>(v >> 32)); }
};

bool same_dwords(const std::vector<uint32_t>& table, uint32_t from, const std::vector<uint32_t>& want) {
  if (from + want.size() > table.size()) return false;
  for (size_t i = 0; i < want.size(); ++i) {
    if (table[from + i] != want[i]) {
      printf("  dword %zu: 0x%08x, expected 0x%08x\n", from + i, table[from + i], want[i]);
      return false;
    }
  }
  return true;
}

const uint32_t kUvd0[] = {0x7800, 0x7E00};
const uint32_t kUvd1[] = {0xA800, 0xAE00};
const uint32_t kVce[] = {0x8800, 0x8E00};
const uint32_t kVcn0[] = {0x7800, 0x7E00};
const uint32_t kVcn1[] = {0xA800, 0xAE00};

constexpr uint64_t kBuf0 = 0x0000008123400000ull, kBuf1 = 0x0000008223400000ull;

// --- commands

void test_commands() {
  CHECK_EQ(mmsch_header(0x7FAF, MmschCommand::DirectWrite), 0x00007FAF);
  CHECK_EQ(mmsch_header(0x7FAF, MmschCommand::ReadModifyWrite), 0x30007FAF);
  CHECK_EQ(mmsch_header(0x1234567, MmschCommand::Poll), 0x21234567);
  CHECK_EQ(mmsch_header(0, MmschCommand::End), 0xF0000000);
  CHECK_EQ(mmsch_indirect_header(0x12345, 0x67), 0x86712345);
  std::vector<uint32_t> t(16, 0);
  {
    MmschList l(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(kVcn0, 2), 3);
    l.write(reg::Reg{0x10, 1, false}, 0xAB);
    l.read_modify_write(reg::Reg{0x11, 0, false}, 0xFFF0, 5);
    l.poll(reg::Reg{0x12, 1, false}, 3, 1);
    l.indirect_write(0x100, 2, 9);
    l.end();
    CHECK(l.ok());
    CHECK_EQ(l.size(), 2 + 3 + 3 + 2 + 1);
    const std::vector<uint32_t> want = {0x7E10, 0xAB, 0x30007811, 5, 0xFFF0, 0x20007E12, 3, 1, 0x80200100, 9, 0xF0000000};
    CHECK(same_dwords(t, 3, want));
    CHECK_EQ(t[0], 0);   // nothing before the start
  }
  {
    // A segment without a base, an offset above 28 bits, an indirect register, a full table: the list stops and reports it.
    MmschList a(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(kVcn0, 2), 0);
    a.write(reg::Reg{0x10, 2, false}, 1);
    CHECK(!a.ok() && a.size() == 0);
    a.end();
    CHECK(a.size() == 0);
    const uint32_t huge[] = {0x0FFFFFF0};
    MmschList b(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(huge, 1), 0);
    b.write(reg::Reg{0x0F, 0, false}, 1);
    CHECK(b.ok());
    b.write(reg::Reg{0x10, 0, false}, 1);
    CHECK(!b.ok());
    MmschList c(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(kVcn0, 2), 0);
    c.write(reg::Reg{0x10, 0, true}, 1);
    CHECK(!c.ok());
    MmschList d(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(kVcn0, 2), 15);
    d.write(reg::Reg{0x10, 0, false}, 1);   // header fits, value does not
    CHECK(!d.ok());
    MmschList e(ArrayView<uint32_t>(t.data(), t.size()), ArrayView<const uint32_t>(kVcn0, 2), 0);
    e.indirect_write(0x100000, 0, 1);
    CHECK(!e.ok());
  }
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V1_0), 8);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V1_1), 8);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V2), 5);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V3), 8);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V4), 11);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V4_0_3), 29);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::V5), 35);
  CHECK_EQ(mmsch_header_dwords(MmschVersion::None), 0);
  CHECK_EQ(mmsch_version_word(MmschVersion::V4_0_3), 0x40000);
  CHECK_EQ(mmsch_version_word(MmschVersion::V1_1), 1);
  uint32_t dword = 0;
  CHECK(mmsch_init_status_dword(MmschVersion::V1_0, 1, &dword) && dword == 3);
  CHECK(mmsch_init_status_dword(MmschVersion::V4, 2, &dword) && dword == 8);           // jpegdec
  CHECK(mmsch_init_status_dword(MmschVersion::V4_0_3, 8, &dword) && dword == 26);      // mjpegdec1[3]
  CHECK(mmsch_init_status_dword(MmschVersion::V5, 10, &dword) && dword == 32);         // mjpegdec1[4]
  CHECK(!mmsch_init_status_dword(MmschVersion::V2, 1, &dword));
  CHECK(!mmsch_init_status_dword(MmschVersion::V5, 11, &dword));
  CHECK(!mmsch_init_status_dword(MmschVersion::None, 0, &dword));
}

// --- 2.1 UVD 7

MmschUvd7Config uvd7_config(bool psp) {
  MmschUvd7Config c;
  c.psp_load = psp;
  c.firmware_bytes = 0x41234;
  c.max_handles = 40;
  c.decode_ring_bytes = 4096;
  c.instances = 2;
  c.inst[0] = {ArrayView<const uint32_t>(kUvd0, 2), kBuf0, 0x7F00100000ull, {0x8200010000ull, 0x2000}};
  c.inst[1] = {ArrayView<const uint32_t>(kUvd1, 2), kBuf1, 0x7F00200000ull, {0x8200020000ull, 0x1000}};
  return c;
}

void uvd7_expect(Expect& e, uint32_t s, const MmschUvd7Config& c, const MmschUvd7Instance& in) {
  const uint32_t cache = 0x42000;   // page_align(0x41234 + 4)
  e.rmw(s + 0x5AF, 0xFFFFFFFF, 4);
  e.w64(s + 0x45F, s + 0x45E, c.psp_load ? in.psp_tmr : in.buffer);
  e.w(s + 0x582, c.psp_load ? 0 : 32);
  e.w(s + 0x583, cache);
  const uint64_t heap = in.buffer + (c.psp_load ? 0 : cache);
  e.w64(s + 0x3EC, s + 0x3ED, heap);
  e.w(s + 0x584, 1u << 21);
  e.w(s + 0x585, 256 * 1024);
  e.w64(s + 0x3F0, s + 0x3F1, heap + 256 * 1024);
  e.w(s + 0x586, 2u << 21);
  e.w(s + 0x587, 200 * 1024 + 50 * 1024 * 40);
  e.w(s + 0x538, 40);
  e.rmw(s + 0x52C, ~1u, 0);
  e.rmw(s + 0x540, ~2u, 0);
  e.rmw(s + 0x53D, ~0x100u, 0x100);
  e.w(s + 0x5A0, 0x20EF);
  e.w(s + 0x566, 0x302340);
  e.w(s + 0x5A0, 8);
  e.w(s + 0x598, 0x200);
  e.rmw(s + 0x540, ~6u, 6);
  e.rmw(s + 0x5AF, ~4u, 0);
  e.w(s + 0x5A9, 12 | 0x10000);
  e.w64(s + 0x426, s + 0x427, in.encode0.address);
  e.w(s + 0x428, in.encode0.bytes / 4);
  e.w(s + 0x5A0, 0);
  e.rmw(s + 0x53D, ~0x100u, 0);
  e.p(s + 0x5AF, 2, 2);
}

void test_uvd7() {
  for (bool psp : {false, true}) {
    std::vector<uint32_t> t(512, 0);
    const MmschUvd7Config c = uvd7_config(psp);
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(t.data(), t.size()), c) == EngineStatus::Ok);
    Expect e;
    uvd7_expect(e, 0x7E00, c, c.inst[0]);
    uvd7_expect(e, 0xAE00, c, c.inst[1]);
    e.end();
    CHECK(same_dwords(t, 8, e.d));
    const std::vector<uint32_t> header = {1, 8, 0, 0, 0, 0, 8, static_cast<uint32_t>(e.d.size())};
    CHECK(same_dwords(t, 0, header));
    uint32_t total = 0;
    CHECK(mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V1_0, &total));
    CHECK_EQ(total, 8 + e.d.size());
  }
  {
    // Instance 0 harvested: only instance 1's list; refusals.
    std::vector<uint32_t> t(512, 0);
    MmschUvd7Config c = uvd7_config(false);
    c.harvest = 1;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(t.data(), t.size()), c) == EngineStatus::Ok);
    Expect e;
    uvd7_expect(e, 0xAE00, c, c.inst[1]);
    e.end();
    CHECK(same_dwords(t, 8, e.d));
    MmschUvd7Config bad = c;
    bad.harvest = 3;   // nothing left
    std::vector<uint32_t> z(512, 0);
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(z.data(), z.size()), bad) == EngineStatus::BadConfig);
    bad = c, bad.max_handles = 16;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(z.data(), z.size()), bad) == EngineStatus::BadConfig);
    bad = c, bad.decode_ring_bytes = 5000;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(z.data(), z.size()), bad) == EngineStatus::BadConfig);
    bad = uvd7_config(true), bad.inst[1].psp_tmr = 0;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(z.data(), z.size()), bad) == EngineStatus::BadConfig);
    bad = c, bad.instances = 3;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(z.data(), z.size()), bad) == EngineStatus::BadConfig);
    for (uint32_t v : z) CHECK(v == 0);
    // A table too short for the list: refused (the header is not left claiming a list).
    std::vector<uint32_t> small(40, 0);
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(small.data(), small.size()), c) == EngineStatus::BadConfig);
    CHECK_EQ(small[7], 0);
  }
}

// --- 2.2 VCE 4

void vce4_expect(Expect& e, uint32_t s0, bool psp, uint64_t tmr, uint64_t bo, uint64_t ring, uint32_t ring_bytes) {
  e.w(s0 + 0xA60, static_cast<uint32_t>(ring));
  e.w(s0 + 0xA61, static_cast<uint32_t>(ring >> 32));
  e.w(s0 + 0xA62, ring_bytes / 4);
  e.w(s0 + 0xFD6, 0x398000);
  e.rmw(s0 + 0xFEC, ~1u, 0);
  e.w(s0 + 0xFDD, 0);
  e.w(s0 + 0xFDE, 0);
  e.w(s0 + 0xFD8, 0);
  const uint64_t fw = psp ? tmr : bo;
  e.w(s0 + 0x1096, static_cast<uint32_t>(fw >> 8));
  e.w(s0 + 0x1086, static_cast<uint32_t>((fw >> 40) & 0xFF));
  e.w(s0 + 0xA09, psp ? 0 : 256);
  e.w(s0 + 0x1097, static_cast<uint32_t>(bo >> 8));
  e.w(s0 + 0x1087, static_cast<uint32_t>((bo >> 40) & 0xFF));
  e.w(s0 + 0x1098, static_cast<uint32_t>(bo >> 8));
  e.w(s0 + 0x1088, static_cast<uint32_t>((bo >> 40) & 0xFF));
  e.w(s0 + 0xA0A, 384 * 1024);
  const uint32_t o1 = psp ? 0 : 256 + 384 * 1024;
  e.w(s0 + 0xA0B, o1 | (1u << 24));
  e.w(s0 + 0xA0C, 64 * 1024);
  e.w(s0 + 0xA0D, (o1 + 64 * 1024) | (2u << 24));
  e.w(s0 + 0xA0E, 16 * 1024 * 16 + 52 * 1024);
  e.rmw(s0 + 0xFCF, ~0x100u, 0);
  e.rmw(s0 + 0xB00, 8, 8);
  e.rmw(s0 + 0xA01, 1, ~1u);
  e.rmw(s0 + 0xA05, ~0x200001u, 1);
  e.rmw(s0 + 0xA48, ~1u, 0);
  e.p(s0 + 0xA01, 2, 2);
  e.rmw(s0 + 0xA01, ~1u, 0);
  e.end();
}

void test_vce4() {
  MmschVce4Config v;
  v.bases = ArrayView<const uint32_t>(kVce, 2);
  v.buffer = 0x00000A0123456700ull;
  v.psp_tmr = 0x00000B0000100000ull;
  v.ring0 = {0x0000008300000000ull, 0x1000};
  for (bool psp : {false, true}) {
    std::vector<uint32_t> t(256, 0);
    v.psp_load = psp;
    CHECK(mmsch_add_vce4(ArrayView<uint32_t>(t.data(), t.size()), v) == EngineStatus::Ok);
    Expect e;
    vce4_expect(e, 0x8800, psp, v.psp_tmr, v.buffer, v.ring0.address, v.ring0.bytes);
    CHECK(same_dwords(t, 8, e.d));
    CHECK(same_dwords(t, 0, {1, 8, 0, 0, 8, static_cast<uint32_t>(e.d.size()), 0, 0}));
  }
  {
    // UVD 7 first, then VCE 4 right after the UVD list; the hand-off size covers both; adding UVD again keeps its place.
    std::vector<uint32_t> t(1024, 0);
    const MmschUvd7Config u = uvd7_config(false);
    v.psp_load = false;
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(t.data(), t.size()), u) == EngineStatus::Ok);
    const uint32_t uvd_size = t[7];
    CHECK(mmsch_add_vce4(ArrayView<uint32_t>(t.data(), t.size()), v) == EngineStatus::Ok);
    CHECK_EQ(t[4], 8 + uvd_size);
    Expect e;
    vce4_expect(e, 0x8800, false, 0, v.buffer, v.ring0.address, v.ring0.bytes);
    CHECK(same_dwords(t, 8 + uvd_size, e.d));
    uint32_t total = 0;
    CHECK(mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V1_0, &total));
    CHECK_EQ(total, 8 + uvd_size + e.d.size());
    CHECK(mmsch_add_uvd7(ArrayView<uint32_t>(t.data(), t.size()), u) == EngineStatus::Ok);
    CHECK_EQ(t[6], 8);
    CHECK(same_dwords(t, 8 + uvd_size, e.d));   // VCE's list untouched
  }
  {
    std::vector<uint32_t> t(256, 0);
    MmschVce4Config bad = v;
    bad.psp_load = true, bad.psp_tmr = 0;
    CHECK(mmsch_add_vce4(ArrayView<uint32_t>(t.data(), t.size()), bad) == EngineStatus::BadConfig);
    bad = v, bad.ring0.bytes = 6;
    CHECK(mmsch_add_vce4(ArrayView<uint32_t>(t.data(), t.size()), bad) == EngineStatus::BadConfig);
    t[0] = 3;   // a table that holds another header version
    t[4] = 8;
    CHECK(mmsch_add_vce4(ArrayView<uint32_t>(t.data(), t.size()), v) == EngineStatus::BadConfig);
  }
}

// --- 2.3 to 2.7 VCN

MmschVcnInstance vcn_instance(const uint32_t* bases, uint64_t buffer) {
  MmschVcnInstance in;
  in.bases = ArrayView<const uint32_t>(bases, 2);
  in.buffer = buffer;
  in.psp_tmr = buffer + 0x7000000000ull;
  in.fw_shared = buffer + 0xA0000;
  in.decode = {buffer + 0x100000, 0x4000};
  in.encode_rings = 2;
  in.encode[0] = {buffer + 0x200000, 0x2000};
  in.encode[1] = {buffer + 0x300000, 0x1000};
  return in;
}

struct VcnOffsets {
  uint32_t status, bar_lo, bar_hi, off0, size0, b1lo, b1hi, off1, size1, b2lo, b2hi, off2, size2, rb_lo, rb_hi, rb_size, rbc_lo, rbc_hi,
      rbc_cntl, nc_lo, nc_hi, nc_size;
};
// From the register companion (segment 1 offsets).
constexpr VcnOffsets kOff20{0x26F, 0x61F, 0x61E, 0x242, 0x243, 0x5AC, 0x5AD, 0x244, 0x245, 0x5B0, 0x5B1, 0x246, 0x247,
                            0x5E6, 0x5E7, 0x5E8, 0x629, 0x628, 0x269, 0, 0, 0};
constexpr VcnOffsets kOff25{0x080, 0x43C, 0x43D, 0x140, 0x141, 0x468, 0x469, 0x142, 0x143, 0x46C, 0x46D, 0x144, 0x145,
                            0x0AA, 0x0AB, 0x0AC, 0x432, 0x433, 0x2DE, 0, 0, 0};
constexpr VcnOffsets kOff40{0x143, 0x244, 0x245, 0x180, 0x181, 0x270, 0x271, 0x182, 0x183, 0x274, 0x275, 0x184, 0x185,
                            0, 0, 0, 0, 0, 0, 0x240, 0x241, 0x193};
constexpr VcnOffsets kOff50{0x183, 0x2CF, 0x2D0, 0x1C0, 0x1C1, 0x2FB, 0x2FC, 0x1C2, 0x1C3, 0x2FF, 0x300, 0x1C4, 0x1C5,
                            0, 0, 0, 0, 0, 0, 0x2CB, 0x2CC, 0x1D3};

void vcn_expect(Expect& e, uint32_t s, const VcnOffsets& o, VcnModel model, bool psp, const MmschVcnInstance& in, uint32_t encode_rings) {
  const uint32_t cache = 0x52000;   // page_align(0x51000 + 4)
  if (model == VcnModel::Vcn20) {
    e.rmw(s + o.status, 0xFFFFFFFF, 4);
  } else {
    e.rmw(s + o.status, ~4u, 4);
  }
  e.w64(s + o.bar_lo, s + o.bar_hi, psp ? in.psp_tmr : in.buffer);
  e.w(s + o.off0, psp || model == VcnModel::Vcn20 ? 0 : 32);
  e.w(s + o.size0, cache);
  const uint64_t stack = in.buffer + (psp ? 0 : cache);
  e.w64(s + o.b1lo, s + o.b1hi, stack);
  e.w(s + o.off1, 0);
  e.w(s + o.size1, 128 * 1024);
  e.w64(s + o.b2lo, s + o.b2hi, stack + 128 * 1024);
  e.w(s + o.off2, 0);
  e.w(s + o.size2, 512 * 1024);
  if (o.rbc_cntl != 0) {
    for (uint32_t i = 0; i < encode_rings; ++i) {
      e.w64(s + o.rb_lo, s + o.rb_hi, in.encode[i].address);
      e.w(s + o.rb_size, in.encode[i].bytes / 4);
    }
    e.w64(s + o.rbc_lo, s + o.rbc_hi, in.decode.address);
    e.w(s + o.rbc_cntl, 14 | 0x11010100u);   // 0x4000 bytes: RB_BUFSZ 14
  } else {
    e.w64(s + o.nc_lo, s + o.nc_hi, in.fw_shared);
    e.w(s + o.nc_size, 4096);   // page_align(148)
  }
  e.end();
}

void test_vcn20() {
  for (bool psp : {false, true}) {
    std::vector<uint32_t> t(256, 0);
    MmschVcnConfig c;
    c.model = VcnModel::Vcn20;
    c.psp_load = psp;
    c.firmware_bytes = 0x51000;
    c.inst[0] = vcn_instance(kVcn0, kBuf0);
    uint32_t total = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::Ok);
    Expect e;
    vcn_expect(e, 0x7E00, kOff20, VcnModel::Vcn20, psp, c.inst[0], 2);
    CHECK(same_dwords(t, 5, e.d));
    CHECK(same_dwords(t, 0, {0x20000, 5, 0, 5, static_cast<uint32_t>(e.d.size())}));
    CHECK_EQ(total, 5 + e.d.size());
    c.instances = 2;   // VCN 2.0 has one instance
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
  }
}

void test_vcn25_30() {
  {
    // 2.5: both instances whatever the harvest mask; encode ring 0 only.
    std::vector<uint32_t> t(512, 0);
    MmschVcnConfig c;
    c.model = VcnModel::Vcn25;
    c.firmware_bytes = 0x51000;
    c.instances = 2;
    c.harvest = 2;
    c.inst[0] = vcn_instance(kVcn0, kBuf0);
    c.inst[1] = vcn_instance(kVcn1, kBuf1);
    uint32_t total = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::Ok);
    Expect e0, e1;
    vcn_expect(e0, 0x7E00, kOff25, VcnModel::Vcn25, false, c.inst[0], 1);
    vcn_expect(e1, 0xAE00, kOff25, VcnModel::Vcn25, false, c.inst[1], 1);
    const uint32_t n = static_cast<uint32_t>(e0.d.size());
    CHECK(same_dwords(t, 0, {1, 8 + 2 * n, 0, 8, n, 0, 8 + n, n}));
    CHECK(same_dwords(t, 8, e0.d));
    CHECK(same_dwords(t, 8 + n, e1.d));
    CHECK_EQ(total, 8 + 2 * n);
  }
  {
    // 3.0: the harvested instance 0 is skipped (its entry stays 0), every encode ring written.
    std::vector<uint32_t> t(512, 0);
    MmschVcnConfig c;
    c.model = VcnModel::Vcn30;
    c.psp_load = true;
    c.firmware_bytes = 0x51000;
    c.instances = 2;
    c.harvest = 1;
    c.inst[1] = vcn_instance(kVcn1, kBuf1);
    c.inst[1].encode_rings = 2;
    uint32_t total = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::Ok);
    Expect e;
    vcn_expect(e, 0xAE00, kOff25, VcnModel::Vcn30, true, c.inst[1], 2);   // 3.0 shares the 2.5 offsets
    const uint32_t n = static_cast<uint32_t>(e.d.size());
    CHECK(same_dwords(t, 0, {0x30000, 8 + n, 0, 0, 0, 0, 8, n}));
    CHECK(same_dwords(t, 8, e.d));
    c.harvest = 3;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
    c.harvest = 1, c.inst[1].decode.bytes = 0x3000;   // not a power of two
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
    c.inst[1].decode.bytes = 0x4000, c.inst[1].encode_rings = 4;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
  }
}

void test_vcn40_jpeg40() {
  std::vector<uint32_t> t(512, 0);
  MmschVcnConfig c;
  c.model = VcnModel::Vcn40;
  c.firmware_bytes = 0x51000;
  c.instances = 2;
  c.inst[0] = vcn_instance(kVcn0, kBuf0);
  c.inst[1] = vcn_instance(kVcn1, kBuf1);
  uint32_t total = 0;
  CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::Ok);
  Expect e0, e1;
  vcn_expect(e0, 0x7E00, kOff40, VcnModel::Vcn40, false, c.inst[0], 0);
  vcn_expect(e1, 0xAE00, kOff40, VcnModel::Vcn40, false, c.inst[1], 0);
  const uint32_t n = static_cast<uint32_t>(e0.d.size());
  CHECK(same_dwords(t, 0, {0x40000, 11 + 2 * n, 0, 11, n, 0, 11 + n, n, 0, 0, 0}));
  CHECK(same_dwords(t, 11, e0.d));
  CHECK(same_dwords(t, 11 + n, e1.d));
  CHECK_EQ(total, 11 + 2 * n);
  // JPEG 4.0 appended where MMSCH_VF_CTX_SIZE (read back from VCN instance 0) says the table ends.
  RegisterModel mmio("mmio", 0x100000);
  mmio.poke(uint64_t{0x7E00 + 0x54E} * 4, total);
  AmdVideoRegisters vcn0(mmio, ArrayView<const uint32_t>(kVcn0, 2));
  uint32_t jpeg_total = 0;
  CHECK(mmsch_append_jpeg40(ArrayView<uint32_t>(t.data(), t.size()), vcn0, ArrayView<const uint32_t>(kVcn0, 2), {0x8800000000ull, 0x4000},
                            &jpeg_total) == EngineStatus::Ok);
  Expect j;
  j.w(0x7E00 + 0x6A6, 0);
  j.w(0x7E00 + 0x6A7, 0x88);
  j.w(0x7E00 + 0x653, 0x1000);
  j.end();
  CHECK(same_dwords(t, total, j.d));
  CHECK(same_dwords(t, 8, {0, total, static_cast<uint32_t>(j.d.size())}));
  CHECK_EQ(jpeg_total, total + j.d.size());
  CHECK_EQ(t[1], jpeg_total);
  CHECK(same_dwords(t, 2, {0, 11, n, 0, 11 + n, n}));   // the VCN entries kept
  // A read-back size that does not describe a table in this memory is refused.
  mmio.poke(uint64_t{0x7E00 + 0x54E} * 4, 5);
  CHECK(mmsch_append_jpeg40(ArrayView<uint32_t>(t.data(), t.size()), vcn0, ArrayView<const uint32_t>(kVcn0, 2), {0x8800000000ull, 0x4000},
                            &jpeg_total) == EngineStatus::BadConfig);
  mmio.poke(uint64_t{0x7E00 + 0x54E} * 4, 600);
  CHECK(mmsch_append_jpeg40(ArrayView<uint32_t>(t.data(), t.size()), vcn0, ArrayView<const uint32_t>(kVcn0, 2), {0x8800000000ull, 0x4000},
                            &jpeg_total) == EngineStatus::BadConfig);
}

void test_vcn403_501() {
  for (VcnModel model : {VcnModel::Vcn403, VcnModel::Vcn501, VcnModel::Vcn502}) {
    std::vector<uint32_t> t(256, 0);
    MmschVcnConfig c;
    c.model = model;
    c.psp_load = true;
    c.firmware_bytes = 0x51000;
    c.inst[0] = vcn_instance(kVcn0, kBuf0);
    uint32_t total = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::Ok);
    const uint32_t header = model == VcnModel::Vcn403 ? 29 : 35;
    Expect e;
    vcn_expect(e, 0x7E00, model == VcnModel::Vcn403 ? kOff40 : kOff50, model, true, c.inst[0], 0);
    const uint32_t n = static_cast<uint32_t>(e.d.size());
    CHECK(same_dwords(t, 0, {model == VcnModel::Vcn403 ? 0x40000u : 0x50000u, header + n, 0, header, n}));
    for (uint32_t i = 5; i < header; ++i) CHECK(t[i] == 0);
    CHECK(same_dwords(t, header, e.d));
    CHECK_EQ(total, header + n);
    c.instances = 2;   // one table per instance
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
    c.instances = 1, c.inst[0].fw_shared = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
  }
  {
    std::vector<uint32_t> t(256, 0);
    MmschVcnConfig c;
    c.model = VcnModel::Vcn10;   // no MMSCH
    c.firmware_bytes = 0x51000;
    c.inst[0] = vcn_instance(kVcn0, kBuf0);
    uint32_t total = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
    c.model = VcnModel::Vcn40, c.firmware_bytes = 0;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(t.data(), t.size()), c, &total) == EngineStatus::BadConfig);
    std::vector<uint32_t> small(30, 0);   // room for the header, not the list
    c.firmware_bytes = 0x51000;
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(small.data(), small.size()), c, &total) == EngineStatus::BadConfig);
    std::vector<uint32_t> tiny(4, 0);
    CHECK(mmsch_build_vcn(ArrayView<uint32_t>(tiny.data(), tiny.size()), c, &total) == EngineStatus::BadConfig);
  }
}

void test_jpeg_rings() {
  for (JpegModel model : {JpegModel::Jpeg403, JpegModel::Jpeg501}) {
    const bool v5 = model == JpegModel::Jpeg501;
    const uint32_t count = v5 ? 10 : 8, header = v5 ? 35 : 29;
    std::vector<MmschRing> rings;
    for (uint32_t i = 0; i < count; ++i) rings.push_back({0x0000009000000000ull + i * 0x10000, 0x1000 * (i + 1)});
    std::vector<uint32_t> t(256, 0xDEADBEEF);
    uint32_t total = 0;
    CHECK(mmsch_build_jpeg_rings(ArrayView<uint32_t>(t.data(), t.size()), model, ArrayView<const uint32_t>(kVcn0, 2),
                                 ArrayView<const MmschRing>(rings.data(), rings.size()), &total) == EngineStatus::Ok);
    CHECK_EQ(t[0], v5 ? 0x50000u : 0x40000u);
    CHECK_EQ(total, header + 6 * count);
    CHECK_EQ(t[1], total);
    CHECK(same_dwords(t, 2, {0, 0, 0}));   // vcn0 unused in a JPEG table
    for (uint32_t i = 0; i < count; ++i) {
      // Ring i's entry: mjpegdec0[i], or mjpegdec1[i - n] right after mjpegdec0.
      CHECK(same_dwords(t, 5 + 3 * i, {0, header + 6 * i, 6}));
      Expect e;
      e.w(0x7E00 + 0x669, static_cast<uint32_t>(rings[i].address));
      e.w(0x7E00 + 0x66A, static_cast<uint32_t>(rings[i].address >> 32));
      e.w(0x7E00 + 0x653, rings[i].bytes / 4);
      CHECK(same_dwords(t, header + 6 * i, e.d));
    }
    CHECK_EQ(t[header + 6 * count], 0xF0000000u);   // one END after the last ring, not counted
    rings.push_back({0x9100000000ull, 0x1000});
    CHECK(mmsch_build_jpeg_rings(ArrayView<uint32_t>(t.data(), t.size()), model, ArrayView<const uint32_t>(kVcn0, 2),
                                 ArrayView<const MmschRing>(rings.data(), rings.size()), &total) == EngineStatus::BadConfig);
    // No room for the closing END.
    std::vector<uint32_t> exact(header + 6 * 2, 0);
    CHECK(mmsch_build_jpeg_rings(ArrayView<uint32_t>(exact.data(), exact.size()), model, ArrayView<const uint32_t>(kVcn0, 2),
                                 ArrayView<const MmschRing>(rings.data(), 2), &total) == EngineStatus::BadConfig);
  }
  std::vector<uint32_t> t(64, 0);
  const MmschRing one[] = {{0x9000000000ull, 0x1000}};
  uint32_t total = 0;
  CHECK(mmsch_build_jpeg_rings(ArrayView<uint32_t>(t.data(), t.size()), JpegModel::Jpeg40, ArrayView<const uint32_t>(kVcn0, 2),
                               ArrayView<const MmschRing>(one), &total) == EngineStatus::BadConfig);
  CHECK(mmsch_build_jpeg_rings(ArrayView<uint32_t>(t.data(), t.size()), JpegModel::Jpeg403, ArrayView<const uint32_t>(kVcn0, 2),
                               ArrayView<const MmschRing>(), &total) == EngineStatus::BadConfig);
}

void test_total_dwords_corrupt() {
  std::vector<uint32_t> t(64, 0);
  t[0] = 0x40000, t[1] = 40;
  uint32_t total = 0;
  CHECK(mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V4, &total) && total == 40);
  // Bit flips: another version word, a size beyond the memory, a size below the header.
  t[0] ^= 0x10000;
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V4, &total));
  t[0] = 0x40000, t[1] = 0x80000028;
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V4, &total));
  t[1] = 4;
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V4, &total));
  // v1.0 sums three fields, none of which may push past the memory (or wrap).
  t.assign(64, 0);
  t[0] = 1, t[1] = 8, t[5] = 20, t[7] = 0xFFFFFFF0;
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V1_0, &total));
  t[7] = 30;
  CHECK(mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), t.size()), MmschVersion::V1_0, &total) && total == 58);
  // Truncated views.
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(t.data(), 7), MmschVersion::V1_0, &total));
  CHECK(!mmsch_total_dwords(ArrayView<const uint32_t>(), MmschVersion::V2, &total));
}

// --- 1.3 Hand-off

struct Mailbox {
  RegisterModel mmio{"mmio", 0x100000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs;
  uint64_t vmid, lo, hi, size, host, resp;
  Mailbox(const uint32_t* bases, uint32_t seg, uint32_t first) : regs(mmio, ArrayView<const uint32_t>(bases, 2)) {
    const uint64_t b = bases[seg];
    vmid = (b + first) * 4, lo = (b + first + 1) * 4, hi = (b + first + 2) * 4, size = (b + first + 3) * 4, host = (b + first + 7) * 4,
    resp = (b + first + 8) * 4;
    mmio.poke(vmid, 0x1F3F);   // VF_CTX_VMID left non-zero, VF_GPCOM_VMID set
  }
};

void test_handoff_versions() {
  std::vector<uint32_t> t(128, 0);
  const MmschHandoff h{ArrayView<uint32_t>(t.data(), t.size()), 0x0000008000001000ull, 100, 0};
  {
    // VCN 4.0: CTX_ADDR, VMID (VF_CTX_VMID bits 4:0 cleared), size, RESP = 0, HOST = 1; answered OK on the third read.
    Mailbox m(kVcn0, 1, 0x54B);
    m.mmio.define(m.resp).script({0, 0, kMmschRespOk});
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, h, &r) == EngineStatus::Ok);
    CHECK(m.mmio.wrote_exactly({{m.lo, 0x1000}, {m.hi, 0x80}, {m.vmid, 0x1F20}, {m.size, 100}, {m.resp, 0}, {m.host, 1}}));
    CHECK(r.accepted && r.response == kMmschRespOk);
    CHECK_EQ(m.time.total_delay_us(), 20);
  }
  {
    // FAILED with init_status PASS (filled by the MMSCH): accepted. FAILED without: reported, not accepted, still Ok (the driver goes on).
    Mailbox m(kVcn0, 1, 0x54B);
    m.mmio.define(m.resp).reset_value(kMmschRespFailed).on_write([&](uint64_t) { m.mmio.poke(m.resp, kMmschRespFailed); });
    MmschResult r;
    t[2] = kMmschPass;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, h, &r) == EngineStatus::Ok);
    CHECK(r.accepted && r.response == kMmschRespFailed);
    t[2] = 0;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, h, &r) == EngineStatus::Ok);
    CHECK(!r.accepted && r.response == kMmschRespFailed);
    MmschHandoff jpeg = h;
    jpeg.status_slot = 2;   // jpegdec
    t[8] = kMmschPass;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, jpeg, &r) == EngineStatus::Ok && r.accepted);
    t[8] = 0;
    jpeg.status_slot = 3;   // no such slot
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, jpeg, &r) == EngineStatus::BadConfig);
  }
  {
    // No answer: 100 reads 10 us apart (1000 us budget), then a timeout; all-ones is no answer either.
    Mailbox m(kVcn0, 1, 0x54B);
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V5, m.regs, m.time, h, &r) == EngineStatus::FirmwareTimeout);
    CHECK_EQ(m.mmio.read_count(m.resp), 100);
    CHECK_EQ(m.time.total_delay_us(), 990);
    Mailbox d(kVcn0, 1, 0x54B);
    d.mmio.set_dead(true);
    CHECK(mmsch_handoff(MmschVersion::V4_0_3, d.regs, d.time, h, &r) == EngineStatus::FirmwareTimeout);
    CHECK_EQ(r.response, 0xFFFFFFFFu);
  }
  {
    // VCN 3.0: HOST 0x10000001, the exact answer 0x10000002 (a pattern match is not enough), 100 reads 10 us apart.
    Mailbox m(kVcn0, 0, 0x00B);
    m.mmio.define(m.resp).script({0x10000003, 0x10000002});
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V3, m.regs, m.time, h, &r) == EngineStatus::Ok);
    CHECK(r.accepted && r.response == 0x10000002);
    CHECK(m.mmio.wrote_in_order({{m.size, 100}, {m.resp, 0}, {m.host, 0x10000001}}));
    CHECK_EQ(m.mmio.read_count(m.resp), 2);
  }
  {
    // VCN 2.5: the pattern (resp & 0x10000002) == 0x10000002, 10 reads 100 us apart.
    Mailbox m(kVcn0, 0, 0x00B);
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V1_1, m.regs, m.time, h, &r) == EngineStatus::FirmwareTimeout);
    CHECK_EQ(m.mmio.read_count(m.resp), 10);
    CHECK_EQ(m.time.total_delay_us(), 900);
    Mailbox ok(kVcn0, 0, 0x00B);
    ok.mmio.define(ok.resp).script({0, 0x10000006});
    CHECK(mmsch_handoff(MmschVersion::V1_1, ok.regs, ok.time, h, &r) == EngineStatus::Ok && r.accepted);
  }
  {
    // VCN 2.0: the mmsch_v2_0.h offsets (segment 0, as 2.5), 1000 reads 10 us apart.
    Mailbox m(kVcn0, 0, 0x00B);
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V2, m.regs, m.time, h, &r) == EngineStatus::FirmwareTimeout);
    CHECK_EQ(m.mmio.read_count(m.resp), 1000);
    CHECK_EQ(m.time.total_delay_us(), 9990);
    CHECK(m.mmio.wrote_in_order({{m.lo, 0x1000}, {m.host, 0x10000001}}));
  }
  {
    // Refused before anything is written: a misaligned or zero address, a zero size, a size beyond the table, V1_0 / None here.
    Mailbox m(kVcn0, 1, 0x54B);
    MmschResult r;
    MmschHandoff bad = h;
    bad.address = 0x0000008000001020ull;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, bad, &r) == EngineStatus::BadConfig);
    bad = h, bad.address = 0;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, bad, &r) == EngineStatus::BadConfig);
    bad = h, bad.total_dwords = 0;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, bad, &r) == EngineStatus::BadConfig);
    bad = h, bad.total_dwords = 129;
    CHECK(mmsch_handoff(MmschVersion::V4, m.regs, m.time, bad, &r) == EngineStatus::BadConfig);
    CHECK(mmsch_handoff(MmschVersion::V1_0, m.regs, m.time, h, &r) == EngineStatus::BadConfig);
    CHECK(mmsch_handoff(MmschVersion::None, m.regs, m.time, h, &r) == EngineStatus::BadConfig);
    CHECK(m.mmio.writes().empty());
  }
  {
    // A space that does not reach the mailbox: a register fault, the mailbox never written.
    RegisterModel small("small", 0x1000);
    drivertest::FakeDriverTime time;
    AmdVideoRegisters regs(small, ArrayView<const uint32_t>(kVcn0, 2));
    MmschResult r;
    CHECK(mmsch_handoff(MmschVersion::V4, regs, time, h, &r) == EngineStatus::RegisterFault);
  }
}

struct Doorbells final : AmdVideoDoorbells {
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  void write32(uint32_t index, uint32_t value) override { writes.push_back({index, value}); }
};

void test_handoff_v1() {
  std::vector<uint32_t> t(128, 0);
  const MmschHandoff h{ArrayView<uint32_t>(t.data(), t.size()), 0x0000008000002000ull, 64, 0};
  Mailbox m(kVce, 0, 0x10CB);
  Doorbells bells;
  uint32_t shadow = 0x1234;
  // The doorbell and the shadow are cleared before HOST is written.
  m.mmio.define(m.host).on_write([&](uint64_t) {
    CHECK(bells.writes.size() == 1 && shadow == 0);
    m.mmio.poke(m.resp, 0x10000002);
  });
  MmschResult r;
  CHECK(mmsch_handoff_v1(m.regs, m.time, bells, 0x14 * 2, ArrayView<uint32_t>(&shadow, 1), h, &r) == EngineStatus::Ok);
  CHECK(r.accepted && r.response == 0x10000002);
  CHECK(m.mmio.wrote_exactly({{m.lo, 0x2000}, {m.hi, 0x80}, {m.vmid, 0x1F30}, {m.size, 64}, {m.resp, 0}, {m.host, 0x10000001}}));
  CHECK(bells.writes.size() == 1 && bells.writes[0].first == 0x28 && bells.writes[0].second == 0);
  // No answer: 1000 reads 10 us apart.
  Mailbox n(kVce, 0, 0x10CB);
  CHECK(mmsch_handoff_v1(n.regs, n.time, bells, 0x28, ArrayView<uint32_t>(), h, &r) == EngineStatus::FirmwareTimeout);
  CHECK_EQ(n.mmio.read_count(n.resp), 1000);
  CHECK_EQ(n.time.total_delay_us(), 9990);
  uint32_t two[2] = {};
  CHECK(mmsch_handoff_v1(n.regs, n.time, bells, 0x28, ArrayView<uint32_t>(two), h, &r) == EngineStatus::BadConfig);
}

}  // namespace

int main() {
  test_commands();
  test_uvd7();
  test_vce4();
  test_vcn20();
  test_vcn25_30();
  test_vcn40_jpeg40();
  test_vcn403_501();
  test_jpeg_rings();
  test_total_dwords_corrupt();
  test_handoff_versions();
  test_handoff_v1();
  if (g_failed != 0) {
    printf("AmdVideoMmschTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoMmschTest: all passed\n");
  return 0;
}
