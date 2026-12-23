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

// Host test of the AMD video ring objects (AmdVideoRing) against docs/Hardware/AMD/VideoCodecs.md sections 10.1, 10.2, 10.5, 10.8, 15.5,
// 18.6 to 18.8 and AmdgpuCore.md 10.6 / 10.10: the setup checks and the out-of-memory paths, the exact dwords of a VCN 2.0 and a UVD
// decode submission with their padding, VCE, UVD-ENC and VCN encode submissions with and without a VM flush, JPEG 2.0 and JPEG 1.0
// submissions and the JPEG 1.0 patch area, write pointers through a register and through a doorbell, wrap-around, a full ring and a
// stalled engine, fences through a model of the engine (FakeAmdVideoRingDevice), every ring test passing and failing, the IB test, the
// job timeout, hang recovery with and without resubmission, abandoning, and four submitting threads against a completion thread.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::FakeAmdVideoRingDevice;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The pointer registers of the bench (absolute dword offsets of an SI-style space) and the ring-test register.
constexpr reg::Reg kRptr{0x100, 0, false}, kWptr{0x101, 0, false}, kScratch{0x102, 0, false};

struct FakeDoorbells final : AmdVideoDoorbells {
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  std::function<void(uint32_t)> hook;
  void write32(uint32_t index, uint32_t value) override {
    writes.emplace_back(index, value);
    if (hook) hook(value);
  }
};

struct Bench {
  drivertest::DmaArena arena{8u << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing ring;
  AmdVideoRegisterPort port{regs, kRptr, kWptr};
  FakeAmdVideoRingDevice device{mmio, kRptr, ring};

  explicit Bench() {
    mmio.define(kWptr.dword * 4).on_write([this](uint64_t v) { device.kick(static_cast<uint32_t>(v)); });
  }
  bool start(const AmdVideoRingSetup& setup) {
    if (ring.init(arena, setup) != RingStatus::Ok) return false;
    ring.attach(&port, nullptr);
    return true;
  }
};

DecodeRingRegs vcn20_regs() {
  DecodeRingRegs r;
  (void)decode_ring_regs(VcnModel::Vcn20, 0, &r);
  return r;
}

AmdVideoRingSetup decode_setup(const DecodeRingRegs& r, uint32_t bytes = 4096) {
  AmdVideoRingSetup s;
  s.flavor = RingFlavor::Decode;
  s.kind = RingKind::Decode;
  s.ring_bytes = bytes;
  s.decode = r;
  s.has_test_register = true;
  s.test_register = kScratch;
  s.test_packet_reg = 0xc01d;
  return s;
}

AmdVideoRingJob ib_job(uint64_t address, uint32_t dwords, uint32_t vmid = 0) {
  AmdVideoRingJob j;
  j.ib_address = address;
  j.ib_dwords = dwords;
  j.vmid = vmid;
  return j;
}

std::vector<uint32_t> ring_words(const AmdVideoRing& ring, uint32_t from, uint32_t count) {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < count; ++i) out.push_back(ring.contents()[(from + i) & (ring.dwords() - 1)]);
  return out;
}

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

void test_init() {
  {
    drivertest::DmaArena arena{1u << 20};
    AmdVideoRing ring;
    AmdVideoRingSetup s = decode_setup(vcn20_regs());
    for (uint32_t bytes : {0u, 100u, 128u, 4096u + 4, 16u << 20}) {
      s.ring_bytes = bytes;
      CHECK(ring.init(arena, s) == RingStatus::BadConfig);
    }
    CHECK_EQ(arena.live_device_allocations(), 0);
    s.ring_bytes = 4096;
    s.decode = DecodeRingRegs{};   // no registers
    CHECK(ring.init(arena, s) == RingStatus::BadConfig);
    AmdVideoRingSetup j;
    j.flavor = RingFlavor::Jpeg;
    CHECK(ring.init(arena, j) == RingStatus::BadConfig);   // no JPEG registers
    j.flavor = RingFlavor::Jpeg10;
    CHECK(ring.init(arena, j) == RingStatus::BadConfig);
    // Allocation failures: the ring, then the fence slot (the ring is given back).
    s.decode = vcn20_regs();
    arena.fail_after(0, true);
    CHECK(ring.init(arena, s) == RingStatus::NoMemory);
    arena.clear_failures();
    arena.fail_after(1, true);
    CHECK(ring.init(arena, s) == RingStatus::NoMemory);
    arena.clear_failures();
    CHECK_EQ(arena.live_device_allocations(), 0);
    CHECK(ring.init(arena, s) == RingStatus::Ok);
    CHECK(ring.init(arena, s) == RingStatus::BadConfig);   // only once
    CHECK(ring.bus() < (uint64_t{1} << 32) && ring.fence_bus() < (uint64_t{1} << 32));
    CHECK_EQ(ring.bus() & 0xFFF, 0);
    CHECK_EQ(ring.bytes(), 4096);
    // Not attached: nothing is written.
    uint64_t fence = 7;
    CHECK(ring.submit(ib_job(0x10000, 16), 0, &fence) == RingStatus::NotReady);
    CHECK_EQ(fence, 0);
    CHECK(!ring.attached());
  }
  {
    AmdVideoRing unused;
    uint64_t fence = 0;
    CHECK(unused.submit(ib_job(0x10000, 16), 0, &fence) == RingStatus::NotReady);
    CHECK_EQ(unused.process_fences(), 0);
  }
}

void test_vcn20_decode() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  uint64_t fence = 0;
  const uint64_t ib = 0x12345678C0ull;
  CHECK(b.ring.submit(ib_job(ib, 0x40, 3), b.time.now_us(), &fence) == RingStatus::Ok);
  CHECK_EQ(fence, 1);
  uint32_t start = 0, fcmd = 0, trap = 0, end = 0;
  CHECK(gpcom_value(true, DecodeCommand::PacketStart, &start) && gpcom_value(true, DecodeCommand::Fence, &fcmd) &&
        gpcom_value(true, DecodeCommand::Trap, &trap) && gpcom_value(true, DecodeCommand::PacketEnd, &end));
  const uint64_t f = b.ring.fence_bus();
  const std::vector<uint32_t> want = {
      packet0(r.data0), 0, packet0(r.cmd), start,                                            // packet start
      packet0(r.ib_vmid), 3, packet0(r.ib_low), lo(ib), packet0(r.ib_high), hi(ib), packet0(r.ib_size), 0x40,
      packet0(r.context_id), 1, packet0(r.data0), lo(f), packet0(r.data1), hi(f) & 0xFF, packet0(r.cmd), fcmd,
      packet0(r.data0), 0, packet0(r.data1), 0, packet0(r.cmd), trap,                        // trap
      packet0(r.cmd), end,                                                                   // packet end
      packet0(r.no_op), 0, packet0(r.no_op), 0};                                             // 28 + 4 = 32 dwords
  CHECK(ring_words(b.ring, 0, 32) == want);
  CHECK_EQ(b.ring.wptr(), 32);
  CHECK(b.mmio.writes_to(kWptr.dword * 4) == (std::vector<uint64_t>{32}));
  CHECK_EQ(b.device.unknown, 0);
  CHECK_EQ(b.device.ibs, 1);
  CHECK_EQ(b.device.last_ib, ib);
  CHECK_EQ(b.ring.outstanding(), 1);
  CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::TimedOut);
  CHECK_EQ(b.ring.process_fences(), 1);
  CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::Done);
  CHECK_EQ(b.ring.outstanding(), 0);
  CHECK_EQ(b.ring.process_fences(), 0);
  // A VMID above 15 and a zero-length IB are refused with nothing written and no fence taken.
  CHECK(b.ring.submit(ib_job(ib, 0x40, 16), 0, &fence) == RingStatus::BadConfig);
  CHECK(b.ring.submit(ib_job(ib, 0), 0, &fence) == RingStatus::BadConfig);
  CHECK_EQ(fence, 0);
  CHECK_EQ(b.ring.wptr(), 32);
  CHECK_EQ(b.ring.timeline().last_created(), 1);
  // The next job is fence 2, sequence 2.
  CHECK(b.ring.submit(ib_job(ib, 0x40), 0, &fence) == RingStatus::Ok);
  CHECK_EQ(fence, 2);
  CHECK(b.device.sequences == (std::vector<uint32_t>{1, 2}));
}

void test_vcn20_decode_flush() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  AmdVideoRingJob job = ib_job(0x40000, 0x20, 2);
  job.flush = true;
  job.hub = VmHubRegs{0x1000, 0x1001, 2, 0x2000, 0x2001, 0x2002, true, 0};
  job.page_directory = 0x0000001234567000ull;
  uint64_t fence = 0;
  CHECK(b.ring.submit(job, 0, &fence) == RingStatus::Ok);
  // The flush follows the packet start, in decode register writes (reg << 2 in DATA0).
  uint32_t wcmd = 0;
  CHECK(gpcom_value(true, DecodeCommand::WriteReg, &wcmd));
  const std::vector<uint32_t> after_start = ring_words(b.ring, 4, 8);   // the semaphore wait: DATA0 SEM<<2, DATA1 1, GP_SCRATCH8 1, CMD wait
  CHECK_EQ(after_start[0], packet0(r.data0));
  CHECK_EQ(after_start[1], 0x2002u << 2);
  CHECK_EQ(b.ring.wptr() & 0xF, 0);
  CHECK_EQ(b.device.unknown, 0);
  CHECK_EQ(b.device.ibs, 1);
  CHECK_EQ(b.ring.process_fences(), 1);
  // A decode ring without a register wait (UVD 5.0) cannot flush.
  Bench u;
  DecodeRingRegs r50;
  CHECK(decode_ring_regs(UvdModel::Uvd50, 0, &r50));
  AmdVideoRingSetup s = decode_setup(r50);
  CHECK(u.start(s));
  CHECK(u.ring.submit(job, 0, &fence) == RingStatus::BadConfig);
  CHECK_EQ(u.ring.wptr(), 0);
}

void test_uvd_decode() {
  Bench b;
  DecodeRingRegs r;
  CHECK(decode_ring_regs(UvdModel::Uvd60, 0, &r));
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  uint64_t fence = 0;
  CHECK(b.ring.submit(ib_job(0x80000, 0x10, 1), 0, &fence) == RingStatus::Ok);
  // No packet start/end on UVD: IB (8 dwords), fence + trap (14) = 22, padded to 32 with PACKET0(NO_OP) pairs.
  const std::vector<uint32_t> head = ring_words(b.ring, 0, 2);
  CHECK_EQ(head[0], packet0(r.ib_vmid));
  CHECK_EQ(b.ring.wptr(), 32);
  const std::vector<uint32_t> tail = ring_words(b.ring, 22, 10);
  for (uint32_t i = 0; i < 10; i += 2) {
    CHECK_EQ(tail[i], packet0(r.no_op));
    CHECK_EQ(tail[i + 1], 0);
  }
  CHECK_EQ(b.ring.process_fences(), 1);
  CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::Done);
  // UVD 3.1: an IB above 4 GiB or not 64-byte aligned cannot be fetched.
  Bench old;
  DecodeRingRegs r31;
  CHECK(decode_ring_regs(UvdModel::Uvd31, 0, &r31));
  CHECK(old.start(decode_setup(r31)));
  CHECK(old.ring.submit(ib_job(0x100000000ull, 0x10), 0, &fence) == RingStatus::BadConfig);
  CHECK(old.ring.submit(ib_job(0x10020, 0x10), 0, &fence) == RingStatus::BadConfig);
  CHECK(old.ring.submit(ib_job(0x10040, 0x10), 0, &fence) == RingStatus::Ok);
}

void test_encode_flavors() {
  // VCE physical: IB lo hi len, FENCE lo hi seq, TRAP, END; 16-dword alignment.
  {
    Bench b;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::Vce;
    s.kind = RingKind::Encode;
    CHECK(b.start(s));
    uint64_t fence = 0;
    CHECK(b.ring.submit(ib_job(0x7000, 0x30), 0, &fence) == RingStatus::Ok);
    const uint64_t f = b.ring.fence_bus();
    CHECK(ring_words(b.ring, 0, 10) == (std::vector<uint32_t>{2, 0x7000, 0, 0x30, 3, lo(f), hi(f), 1, 4, 1}));
    CHECK_EQ(b.ring.wptr(), 16);
    CHECK(ring_words(b.ring, 10, 6) == std::vector<uint32_t>(6, 0));
    CHECK_EQ(b.device.unknown, 0);
    CHECK_EQ(b.ring.process_fences(), 1);
    AmdVideoRingJob vm = ib_job(0x7000, 0x30, 1);
    CHECK(b.ring.submit(vm, 0, &fence) == RingStatus::BadConfig);   // physical mode: no VMID
    vm.vmid = 0;
    vm.flush = true;
    CHECK(b.ring.submit(vm, 0, &fence) == RingStatus::BadConfig);   // and no VM flush
  }
  // VCE 3 VM mode: UPDATE_PTB / FLUSH_TLB, IB_VM; 32-dword alignment.
  {
    Bench b;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VceVm;
    s.kind = RingKind::Encode;
    CHECK(b.start(s));
    AmdVideoRingJob job = ib_job(0x123456789000ull, 0x40, 5);
    job.flush = true;
    job.page_directory = 0x0000004567890000ull;
    uint64_t fence = 0;
    CHECK(b.ring.submit(job, 0, &fence) == RingStatus::Ok);
    CHECK(ring_words(b.ring, 0, 10) ==
          (std::vector<uint32_t>{0x107, 5, static_cast<uint32_t>(0x0000004567890000ull >> 12), 0x108, 5, 0x102, 5, 0x56789000, 0x1234, 0x40}));
    CHECK_EQ(b.ring.wptr(), 32);
    CHECK_EQ(b.device.flush_writes, 2);
  }
  // VCE 4: register-write flush (0x109 / 0x10a), 64-dword alignment.
  {
    Bench b;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VceVm;
    s.kind = RingKind::Encode;
    s.vce4 = true;
    CHECK(b.start(s));
    AmdVideoRingJob job = ib_job(0x9000, 0x40, 1);
    job.flush = true;
    job.hub = VmHubRegs{0x1000, 0x1001, 2, 0x2000, 0x2001, 0, false, 0};
    uint64_t fence = 0;
    CHECK(b.ring.submit(job, 0, &fence) == RingStatus::Ok);
    CHECK_EQ(b.ring.contents()[0], 0x109u);
    CHECK_EQ(b.ring.wptr(), 64);
    CHECK_EQ(b.device.unknown, 0);
  }
  // VCN encode through a doorbell, UVD-ENC with UPDATE_PTB on UVD 6.
  {
    Bench b;
    FakeDoorbells doorbells;
    doorbells.hook = [&](uint32_t v) { b.device.kick(v); };
    AmdVideoDoorbellPort door(b.regs, kRptr, doorbells, 0x22);
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VcnEncode;
    s.kind = RingKind::Encode;
    CHECK(b.ring.init(b.arena, s) == RingStatus::Ok);
    b.ring.attach(&door, nullptr);
    uint64_t fence = 0;
    CHECK(b.ring.submit(ib_job(0xA000, 0x80, 4), 0, &fence) == RingStatus::Ok);
    const uint64_t f = b.ring.fence_bus();
    CHECK(ring_words(b.ring, 0, 10) == (std::vector<uint32_t>{2, 4, 0xA000, 0, 0x80, 3, lo(f), hi(f), 1, 4}));
    CHECK(doorbells.writes == (std::vector<std::pair<uint32_t, uint32_t>>{{0x22, 64}}));
    CHECK(b.mmio.writes_to(kWptr.dword * 4).empty());
    CHECK_EQ(b.ring.process_fences(), 1);
  }
  {
    Bench b;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::UvdEncode;
    s.kind = RingKind::Encode;
    s.uvd_encode_ptb = true;
    CHECK(b.start(s));
    AmdVideoRingJob job = ib_job(0xB000, 0x10, 2);
    job.flush = true;
    job.page_directory = 0x5000;
    uint64_t fence = 0;
    CHECK(b.ring.submit(job, 0, &fence) == RingStatus::Ok);
    CHECK(ring_words(b.ring, 0, 6) == (std::vector<uint32_t>{0x107, 2, 5, 0x108, 2, 0x102}));
    CHECK_EQ(b.ring.wptr(), 64);
  }
}

void test_jpeg() {
  Bench b;
  JpegRingRegs r;
  CHECK(jpeg_ring_regs(JpegModel::Jpeg20, &r));
  b.device.jpeg_ = {r.gpcom_data0, r.mem_wr_low, r.mem_wr_high, r.gpcom_cmd, r.ib_size};
  b.device.test_packet_reg = r.jpeg_pitch;
  b.device.test_mmio_offset = kScratch.dword * 4;
  AmdVideoRingSetup s;
  s.flavor = RingFlavor::Jpeg;
  s.kind = RingKind::Jpeg;
  s.jpeg = r;
  s.has_test_register = true;
  s.test_register = kScratch;
  CHECK(b.start(s));
  CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::Ok);
  CHECK_EQ(b.mmio.writes_to(kScratch.dword * 4)[0], kRingTestSeed);
  CHECK_EQ(b.ring.wptr() & 0xF, 0);
  uint64_t fence = 0;
  const uint32_t before = b.ring.wptr();
  CHECK(b.ring.submit(ib_job(0xC000, 0x10), 0, &fence) == RingStatus::Ok);
  // Submission start (EXTERNAL_REG = 0x68e04, then 0x80010000 through the write port) comes first, the end marker last before padding.
  CHECK(ring_words(b.ring, before, 4) == (std::vector<uint32_t>{packetj(r.external_reg, 0, 0, pj::kType0), 0x68e04,
                                                                packetj(r.external_write, 0, 0, pj::kType0), 0x80010000}));
  CHECK_EQ(b.ring.wptr() & 0xF, 0);
  CHECK_EQ(b.device.ibs, 1);
  CHECK_EQ(b.ring.process_fences(), 1);
  CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::Done);
  // Only VMID 0 (the CS checker's copy) is accepted on a JPEG ring.
  CHECK(b.ring.submit(ib_job(0xC000, 0x10, 1), 0, &fence) == RingStatus::BadConfig);
  // A ring test whose register never changes fails after 100 000 reads 1 us apart.
  b.device.test_packet_reg = 0;
  const uint64_t t0 = b.time.now_us();
  CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::TestFailed);
  CHECK_EQ(b.time.now_us() - t0, AmdVideoRing::kTestReads);
}

void test_jpeg10() {
  Bench b;
  const uint32_t bases[2] = {0x7800, 0x7E00};
  RegisterModel raven{"raven", 0x40000};
  AmdVideoRegisters rr{raven, ArrayView<const uint32_t>(bases, 2)};
  Jpeg10RingRegs r;
  CHECK(jpeg10_ring_regs(rr, &r));
  b.device.jpeg_ = {r.gpcom_data0, r.mem_wr_low, r.mem_wr_high, r.gpcom_cmd, r.ib_size};
  AmdVideoRingSetup s;
  s.flavor = RingFlavor::Jpeg10;
  s.kind = RingKind::Jpeg;
  s.jpeg10 = r;
  s.ring_bytes = 4096;
  s.jpeg10_patch_at = 1025;   // past the ring's 1024 dwords
  CHECK(b.ring.init(b.arena, s) == RingStatus::BadConfig);
  s.jpeg10_patch_at = 1024;
  CHECK(b.ring.init(b.arena, s) == RingStatus::Ok);
  b.ring.attach(&b.port, nullptr);
  // The patch area sits in the 256 extra bytes, as jpeg10_patch writes it.
  uint32_t patch[kJpeg10PatchDwords] = {};
  DwordWriter pw{ArrayView<uint32_t>(patch, kJpeg10PatchDwords)};
  jpeg10_patch(pw, r, b.ring.bus());
  const uint32_t* stored = b.ring.contents().data() + 1024;
  bool same = true;
  for (uint32_t i = 0; i < kJpeg10PatchDwords; ++i) same &= stored[i] == patch[i];
  CHECK(same);
  uint64_t fence = 0;
  CHECK(b.ring.submit(ib_job(0xD000, 0x20), 0, &fence) == RingStatus::Ok);
  CHECK_EQ(b.ring.wptr() & 0xF, 0);
  CHECK_EQ(b.ring.process_fences(), 1);
  CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::Done);
  // A VM flush in the JPEG 1.0 register forms.
  AmdVideoRingJob job = ib_job(0xD000, 0x20);
  job.flush = true;
  job.hub = VmHubRegs{0x1000, 0x1001, 2, 0x2000, 0x2001, 0, false, 0};
  CHECK(b.ring.submit(job, 0, &fence) == RingStatus::Ok);
  CHECK_EQ(b.ring.process_fences(), 1);
}

void test_ring_tests() {
  {
    Bench b;
    const DecodeRingRegs r = vcn20_regs();
    b.device.decode_ = r;
    b.device.test_packet_reg = 0xc01d;
    b.device.test_mmio_offset = kScratch.dword * 4;
    CHECK(b.start(decode_setup(r)));
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::Ok);
    // Seed, then the packet: PACKET0(scratch9), 0xDEADBEEF, padded to 16.
    CHECK_EQ(b.mmio.writes_to(kScratch.dword * 4)[0], kRingTestSeed);
    CHECK(ring_words(b.ring, 0, 2) == (std::vector<uint32_t>{packet0(0xc01d), kDecodeRingTestValue}));
    CHECK_EQ(b.ring.wptr(), 16);
    CHECK_EQ(b.ring.timeline().last_created(), 0);   // a ring test takes no fence
    b.device.stalled = true;
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::TestFailed);
    // A ring without a test register cannot run the test.
    Bench n;
    AmdVideoRingSetup s = decode_setup(r);
    s.has_test_register = false;
    CHECK(n.start(s));
    CHECK(n.ring.ring_test(n.regs, n.time) == RingStatus::BadConfig);
  }
  {
    Bench b;
    AmdVideoRingSetup s;
    s.flavor = RingFlavor::VcnEncode;
    s.kind = RingKind::Unified;
    CHECK(b.start(s));
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::Ok);
    CHECK_EQ(b.ring.contents()[0], enc::kEnd);
    CHECK_EQ(b.device.ends, 1);
    b.device.stalled = true;
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::TestFailed);
    // An unreadable read pointer.
    b.mmio.set_dead(true);
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::RegisterFault);
  }
  {
    // A detached ring.
    Bench b;
    CHECK(b.ring.init(b.arena, decode_setup(vcn20_regs())) == RingStatus::Ok);
    CHECK(b.ring.ring_test(b.regs, b.time) == RingStatus::NotReady);
  }
}

void test_ib_test() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  CHECK(b.ring.ib_test(ib_job(0x40000, 0x10), b.time, false) == RingStatus::Ok);
  b.device.stalled = true;
  const uint64_t t0 = b.time.now_us();
  CHECK(b.ring.ib_test(ib_job(0x40000, 0x10), b.time, false) == RingStatus::TestFailed);
  CHECK(b.time.now_us() - t0 >= AmdVideoRing::kIbTestTimeoutUs);
  CHECK(b.time.now_us() - t0 < AmdVideoRing::kIbTestTimeoutVfUs);
  const uint64_t t1 = b.time.now_us();
  CHECK(b.ring.ib_test(ib_job(0x40000, 0x10), b.time, true) == RingStatus::TestFailed);
  CHECK(b.time.now_us() - t1 >= AmdVideoRing::kIbTestTimeoutVfUs);
  CHECK_EQ(b.ring.abandon_all(), 2);
}

void test_wrap_and_full() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r, 256)));   // 64 dwords: two 32-dword submissions fill it but for the one kept empty
  uint64_t fence = 0;
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Ok);
  CHECK_EQ(b.ring.wptr(), 32);
  // The engine stalls: the next job is written (the read pointer stays at 32), the one after it would reach the read pointer.
  b.device.stalled = true;
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Ok);
  CHECK_EQ(b.ring.wptr(), 0);
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Full);
  CHECK_EQ(b.ring.wptr(), 0);
  CHECK_EQ(b.ring.timeline().last_created(), 2);
  CHECK_EQ(b.ring.process_fences(), 1);   // the first job only
  // The engine runs again and reads the job written while it stalled.
  b.device.stalled = false;
  b.device.kick(b.ring.wptr());
  CHECK_EQ(b.ring.process_fences(), 1);
  // Many submissions: the write pointer wraps every second one, and the model reads every one across the wrap.
  uint32_t processed = 0;
  for (uint32_t i = 0; i < 40; ++i) {
    CHECK(b.ring.submit(ib_job(0x10000 + i * 0x100, 0x10), 0, &fence) == RingStatus::Ok);
    processed += b.ring.process_fences();
  }
  CHECK_EQ(processed, 40);
  CHECK_EQ(b.device.ibs, 42);
  CHECK_EQ(b.device.unknown, 0);
  CHECK_EQ(b.ring.timeline().last_signalled(), 42);
  // A submission that starts near the end of the ring wraps inside itself.
  Bench w;
  w.device.decode_ = r;
  CHECK(w.start(decode_setup(r, 512)));   // 128 dwords
  w.ring.set_wptr(112);
  w.mmio.poke(kRptr.dword * 4, 112);
  CHECK(w.ring.submit(ib_job(0x20000, 0x10), 0, &fence) == RingStatus::Ok);
  CHECK_EQ(w.ring.wptr(), 16);
  CHECK_EQ(w.ring.contents()[112], packet0(r.data0));
  CHECK_EQ(w.ring.contents()[0], packet0(r.data1));   // dword 16 of the submission: the fence's DATA1
  CHECK_EQ(w.device.ibs, 1);
  CHECK_EQ(w.ring.process_fences(), 1);
  // In-flight limit.
  Bench m;
  m.device.decode_ = r;
  CHECK(m.start(decode_setup(r, 65536)));
  for (uint32_t i = 0; i < AmdVideoRing::kMaxInFlight; ++i) CHECK(m.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Ok);
  CHECK(m.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Full);
  CHECK_EQ(m.ring.process_fences(), AmdVideoRing::kMaxInFlight);
  CHECK(m.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::Ok);
}

void test_register_faults() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  b.mmio.set_dead(true);
  uint64_t fence = 0;
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::RegisterFault);
  CHECK_EQ(b.ring.wptr(), 0);
  CHECK_EQ(b.ring.timeline().last_created(), 0);
  b.mmio.set_dead(false);
  // A write pointer register outside the space.
  AmdVideoRegisterPort bad(b.regs, kRptr, reg::Reg{0x10000, 0, false});
  b.ring.attach(&bad, nullptr);
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::RegisterFault);
  CHECK_EQ(b.ring.wptr(), 0);
  b.ring.detach();
  CHECK(b.ring.submit(ib_job(0x10000, 0x10), 0, &fence) == RingStatus::NotReady);
}

void test_timeout_and_recovery() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r)));
  b.device.stalled = true;   // the engine hangs on the first job
  uint64_t f[3] = {};
  for (uint64_t& fence : f) CHECK(b.ring.submit(ib_job(0x10000, 0x10), b.time.now_us(), &fence) == RingStatus::Ok);
  CHECK(!b.ring.timed_out(b.time.now_us()));
  b.time.advance(AmdVideoRing::kJobTimeoutUs - 1);
  CHECK(!b.ring.timed_out(b.time.now_us()));
  b.time.advance(1);
  CHECK(b.ring.timed_out(b.time.now_us()));
  // Recovery: the instance is stopped and started again at the ring's write pointer; the hung job fails, the other two run again.
  b.ring.detach();
  uint32_t failed = 0;
  CHECK(b.ring.recover(true, b.time.now_us(), &failed) == RingStatus::NotReady);
  CHECK_EQ(failed, 0);
  b.mmio.poke(kRptr.dword * 4, b.ring.wptr());
  b.device.stalled = false;
  b.ring.attach(&b.port, nullptr);
  const uint32_t restart = b.ring.wptr();
  CHECK(b.ring.recover(true, b.time.now_us(), &failed) == RingStatus::Ok);
  CHECK_EQ(failed, 1);
  CHECK(!b.ring.timed_out(b.time.now_us()));   // the jobs emitted again start their timeout anew
  CHECK(b.ring.timed_out(b.time.now_us() + AmdVideoRing::kJobTimeoutUs));
  CHECK(b.ring.wait(f[0], 0) == driver::FenceStatus::Failed);
  CHECK(b.ring.wait(f[1], 0) == driver::FenceStatus::TimedOut);
  CHECK_EQ(b.ring.wptr(), restart + 64);
  CHECK(b.device.sequences == (std::vector<uint32_t>{2, 3}));
  CHECK_EQ(b.ring.process_fences(), 2);
  CHECK(b.ring.wait(f[1], 0) == driver::FenceStatus::Done);
  CHECK(b.ring.wait(f[2], 0) == driver::FenceStatus::Done);
  CHECK(!b.ring.timed_out(b.time.now_us()));
  // Without resubmission every job in flight fails.
  b.device.stalled = true;
  uint64_t g[2] = {};
  for (uint64_t& fence : g) CHECK(b.ring.submit(ib_job(0x10000, 0x10), b.time.now_us(), &fence) == RingStatus::Ok);
  CHECK(b.ring.recover(false, b.time.now_us(), &failed) == RingStatus::Ok);
  CHECK_EQ(failed, 2);
  CHECK(b.ring.wait(g[0], 0) == driver::FenceStatus::Failed);
  CHECK(b.ring.wait(g[1], 0) == driver::FenceStatus::Failed);
  CHECK_EQ(b.ring.outstanding(), 0);
  CHECK(b.ring.recover(true, b.time.now_us(), &failed) == RingStatus::Ok);   // nothing in flight
  CHECK_EQ(failed, 0);
  // A resubmission that cannot be written (the engine still stalled: no room) fails everything still in flight, in order.
  Bench s;
  s.device.decode_ = r;
  CHECK(s.start(decode_setup(r, 256)));
  uint64_t h[2] = {};
  s.device.stalled = true;
  CHECK(s.ring.submit(ib_job(0x10000, 0x10), 0, &h[0]) == RingStatus::Ok);
  s.mmio.poke(kRptr.dword * 4, 0);
  s.device.stalled = false;
  CHECK(s.ring.process_fences() == 0);
  s.device.stalled = true;
  // Make room for a second job by pretending the engine read the first, then submit it.
  s.mmio.poke(kRptr.dword * 4, 32);
  CHECK(s.ring.submit(ib_job(0x10000, 0x10), 0, &h[1]) == RingStatus::Ok);
  s.mmio.poke(kRptr.dword * 4, 1);   // the restarted engine reads from 1: no room for the 32 dwords
  CHECK(s.ring.recover(true, s.time.now_us(), &failed) == RingStatus::Full);
  CHECK_EQ(failed, 2);
  CHECK(s.ring.wait(h[0], 0) == driver::FenceStatus::Failed);
  CHECK(s.ring.wait(h[1], 0) == driver::FenceStatus::Failed);
  // Abandon.
  uint64_t k = 0;
  s.mmio.poke(kRptr.dword * 4, s.ring.wptr());
  CHECK(s.ring.submit(ib_job(0x10000, 0x10), 0, &k) == RingStatus::Ok);
  CHECK_EQ(s.ring.abandon_all(), 1);
  CHECK(s.ring.wait(k, 0) == driver::FenceStatus::Failed);
  CHECK_EQ(s.ring.abandon_all(), 0);
}

// Four threads submit while a fifth processes fences, as the interrupt's thread half would; the engine model runs in the write-pointer
// hook (under the ring's lock).
void test_threads() {
  Bench b;
  const DecodeRingRegs r = vcn20_regs();
  b.device.decode_ = r;
  CHECK(b.start(decode_setup(r, 65536)));
  constexpr uint32_t kThreads = 4, kJobs = 300;
  std::atomic<uint32_t> done_threads{0}, bad{0};
  std::vector<std::vector<uint64_t>> fences(kThreads);
  std::thread completion([&] {
    while (done_threads.load() != kThreads) (void)b.ring.process_fences();
    (void)b.ring.process_fences();
  });
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&, t] {
      for (uint32_t i = 0; i < kJobs; ++i) {
        uint64_t fence = 0;
        RingStatus st;
        while ((st = b.ring.submit(ib_job(0x10000 + t * 0x1000 + i * 0x10, 0x10), 0, &fence)) == RingStatus::Full) std::this_thread::yield();
        if (st != RingStatus::Ok) ++bad;
        else fences[t].push_back(fence);
      }
      ++done_threads;
    });
  }
  for (auto& thread : submitters) thread.join();
  completion.join();
  CHECK_EQ(bad.load(), 0);
  uint64_t total = 0;
  for (auto& list : fences) {
    for (uint64_t fence : list) CHECK(b.ring.wait(fence, 0) == driver::FenceStatus::Done);
    for (size_t i = 1; i < list.size(); ++i) CHECK(list[i] > list[i - 1]);
    total += list.size();
  }
  CHECK_EQ(total, kThreads * kJobs);
  CHECK_EQ(b.ring.timeline().last_signalled(), kThreads * kJobs);
  CHECK_EQ(b.device.unknown, 0);
  CHECK_EQ(b.device.ibs, kThreads * kJobs);
}

}  // namespace

int main() {
  test_init();
  test_vcn20_decode();
  test_vcn20_decode_flush();
  test_uvd_decode();
  test_encode_flavors();
  test_jpeg();
  test_jpeg10();
  test_ring_tests();
  test_ib_test();
  test_wrap_and_full();
  test_register_faults();
  test_timeout_and_recovery();
  test_threads();
  if (g_failed != 0) {
    printf("AmdVideoRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoRingTest: all passed\n");
  return 0;
}
