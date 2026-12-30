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

// Test of the VCN block of the GC 10.3 bring-up (docs/Hardware/AMD/Navi2x.md 13, 18 item 10, 15.3, 15.7; VideoCodecs.md 7.1, 9.2, 15.2
// to 15.5, 18 items 3 to 9 and 12) against a VCN 3.0 register model with a ring front end behind every ring (FakeAmdNavi2xVcn.hpp):
// both Navi 21 instances started statically and with DPG (the SRAM records through the PSP, or the LMA window on the Steam Deck
// firmware), every ring and IB test, the encode tests skipped for firmware without an encoder interface, Navi 24 (no encoder, no JPEG),
// a harvested instance 0 (no JPEG), the SMU power messages balanced, the idle power-down and the power-up on the next submission, the
// DPG pause around encode work, suspend and resume with the VCPU buffer saved and put back, interrupt routing, concurrent submissions
// racing the idle work, the Steam Deck quirk, and every failure path (configuration, memory at each allocation, the bus window, the
// SMU, the PSP's placement and SRAM load, a VCPU that never boots, a stalled ring, a JPEG IB that never writes), each leaving every
// engine stopped, every power-up given back and no memory held.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include "FakeAmdNavi2xVcn.hpp"

using namespace navi2xvcn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr IpVersion kVcn30{3, 0, 0};
constexpr IpVersion kVcn3033{3, 0, 33};
constexpr IpVersion kVcn302{3, 0, 2};

VcnBlockConfig config(bool dpg, bool indirect = true) {
  VcnBlockConfig c;
  c.cg_flags = kCgVcnMgcg | kCgJpegMgcg;
  c.pg_flags = kPgVcn | kPgJpeg | (dpg ? kPgVcnDpg : 0u);
  c.gb_addr_config = 0x00000242;
  c.indirect_sram = indirect;
  return c;
}

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }

// A decode job on an instance's decode ring (an IB address only: the ring model does not read IBs), finished through the fences.
bool decode_job(AmdNavi2xVcnInstance& in, drivertest::FakeDriverTime& time) {
  av::AmdVideoRingJob job;
  job.ib_address = 0x0000008000F00000ull;
  job.ib_dwords = 16;
  uint64_t fence = 0;
  if (in.decode().submit(job, time.now_us(), &fence) != av::RingStatus::Ok) return false;
  return in.decode().poll_wait(fence, time, 100'000) == driver::FenceStatus::Done;
}

// ---- Navi 21, both instances, static start with power gating

void test_static_start() {
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(b.start());
  CHECK(b.block.running());
  CHECK(b.block.step() == VcnBlockStep::kNone);
  CHECK_EQ(b.block.instances(), 2);
  AmdNavi2xVcnInstance* in0 = b.block.instance(0);
  AmdNavi2xVcnInstance* in1 = b.block.instance(1);
  CHECK(in0 && in1 && in0->has_jpeg() && !in1->has_jpeg());
  CHECK(in0->encode_rings() == 2 && !in0->dpg());
  // 13: PowerUpVcn per instance, then PowerUpJpeg with instance 0's JPEG.
  const std::vector<FakePlatform::Power> want = {{0, true}, {-1, true}, {1, true}};
  const std::vector<FakePlatform::Power> got = b.platform.powered();
  CHECK_EQ(got.size(), want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK(got[i].instance == want[i].instance && got[i].on == want[i].on);
  // 9.2 with PSP loading: window 0 is the image the PSP placed; the VCPU buffer is in VRAM.
  for (uint32_t i = 0; i < 2; ++i) {
    AmdNavi2xVcnInstance* in = b.block.instance(i);
    CHECK(b.mmio.writes_to(Bench::S1(i, v30::kUvdLmiVcpuCache64bitBarLow.dword)).at(0) == lo(kTmrBase + i * 0x100000ull));
    CHECK(in->vcn_config().vcpu_buffer >= kVramBase && in->vcn_config().vcpu_buffer < kVramBase + kVramBytes);
    CHECK(in->vcn_config().mgcg && in->vcn_config().power_gating);
    CHECK(in->vcn_config().gb_addr_config == 0x242);
    // Every ring below the bus window, and each ring test seeded its register.
    CHECK(in->decode().bus() + in->decode().bytes() <= b.platform.window_end);
    CHECK(b.mmio.writes_to(Bench::S1(i, v30::kUvdScratch9.dword)).at(0) == av::kRingTestSeed);
    CHECK_EQ(b.decode[i]->unknown, 0);
    // 18 item 8: create and destroy decode messages; each encode ring's session create and close.
    CHECK_EQ(b.decode[i]->ibs, 2);
    CHECK_EQ(b.encode[i][0]->ibs, 2);
    CHECK_EQ(b.encode[i][1]->ibs, 2);
    CHECK(b.encode[i][0]->ends >= 1 && b.encode[i][1]->ends >= 1);   // the END of the encode ring tests
    CHECK(in->encode_tested());
  }
  CHECK_EQ(b.jpeg[0]->ibs, 1);
  CHECK_EQ(b.mmio.peek(Bench::S0(0, v30::kUvdJpegPitch.dword)), av::kJpegIbTestValue);
  CHECK(b.vram.flushes.load() != 0);
  CHECK(b.platform.sram_loads.empty());   // no DPG
  // A job after the bring-up runs and signals.
  CHECK(decode_job(*in0, b.time));
  CHECK(decode_job(*in1, b.time));
  // Hardware teardown: every engine stopped, every power-up given back; software teardown gives every buffer back.
  b.block.hw_fini();
  CHECK(!b.block.running());
  CHECK(b.all_down());
  b.block.sw_fini();
  CHECK_EQ(b.vram.live(), 0);
  CHECK_EQ(b.arena.live_device_allocations(), 0);
  CHECK_EQ(b.vram.bad_releases + b.vram.bad_requests, 0);
}

// ---- GB_ADDR_CONFIG from the register BAR at every start (the device's configuration): the GC block's golden registers (7.4) may
// rewrite it between the block's configuration and its hardware init, and the value goes to both the VCN and the JPEG start.

constexpr uint64_t kGbAddrConfigByte = 0x098F8;   // GC segment 0 (0x1260) + 0x13DE, in bytes

void test_gb_addr_config_from_register() {
  VcnBlockConfig c = config(false);
  c.gb_addr_config = 0x0BAD;   // ignored when read from the register
  c.gb_addr_config_from_register = true;
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), c);
  b.mmio.poke(kGbAddrConfigByte, 0x00000444);
  CHECK(b.start());
  for (uint32_t i = 0; i < 2; ++i) CHECK_EQ(b.block.instance(i)->vcn_config().gb_addr_config, 0x444);
  CHECK(b.mmio.writes_to(Bench::S0(0, v30::kJpegDecGfx10AddrConfig.dword)).at(0) == 0x444);
  // Suspended, the register changed (a golden write at resume), resumed: the new value is taken.
  CHECK(b.block.suspend());
  b.mmio.poke(kGbAddrConfigByte, 0x00000242);
  CHECK(b.block.resume());
  CHECK_EQ(b.block.instance(0)->vcn_config().gb_addr_config, 0x242);
  CHECK(b.mmio.writes_to(Bench::S0(0, v30::kJpegDecGfx10AddrConfig.dword)).back() == 0x242);
  b.block.hw_fini();
  b.block.sw_fini();
  CHECK_EQ(b.vram.live(), 0);
}

// ---- DPG: the SRAM records loaded by the PSP, the pause around the encode tests; the Steam Deck firmware through the LMA window

void test_dpg() {
  {
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(true));
    CHECK(b.start());
    CHECK(b.block.instance(0)->dpg());
    CHECK_EQ(b.platform.sram_loads.size(), 2);
    for (uint32_t i = 0; i < b.platform.sram_loads.size() && i < 2; ++i) {
      CHECK_EQ(b.platform.sram_loads[i].instance, i);
      CHECK_EQ(b.platform.sram_loads[i].bytes, 2 * 4 * av::vcn25_dpg_records({3, 0, 0}));
      CHECK(b.platform.sram_loads[i].address >= kVramBase && b.platform.sram_loads[i].address < kVramBase + kVramBytes);
      CHECK(b.pauses[i] >= 1);   // the encode IB tests ran paused
    }
    CHECK(b.mmio.writes_to(Bench::S1(0, v30::kUvdDpgLmaData.dword)).empty());
    CHECK(b.block.instance(0)->encode_tested());
    CHECK(decode_job(*b.block.instance(0), b.time));
    // The encode ring tests run inside the power manager's use (15.3): a DPG start leaves the encode rings unprogrammed, so each test
    // is preceded by the pause that programs them at 0. Without it the second resume found the hardware read pointer where the first
    // test left it and the ring "full".
    for (int cycle = 0; cycle < 3; ++cycle) {
      const uint32_t pauses = b.pauses[0];
      CHECK(b.block.suspend());
      CHECK(b.block.resume());
      CHECK(b.block.running());
      CHECK(b.pauses[0] > pauses);
      const std::vector<uint64_t> rptr = b.mmio.writes_to(Bench::S1(0, v30::kUvdRbRptr.dword));
      CHECK(!rptr.empty() && rptr.back() == 0);
    }
    CHECK(decode_job(*b.block.instance(0), b.time));
    b.block.hw_fini();
    CHECK(b.all_down());
    b.block.sw_fini();
    CHECK_EQ(b.vram.live(), 0);
  }
  {
    // 13: on F7A0113 / F7A0114 the records go through the LMA window; the PSP loads nothing.
    CHECK(!vcn_indirect_sram(Chip::kVanGogh, kVcn302, "F7A0113"));
    CHECK(!vcn_indirect_sram(Chip::kVanGogh, kVcn302, "F7A0114"));
    CHECK(vcn_indirect_sram(Chip::kVanGogh, kVcn302, "F7A0115"));
    CHECK(vcn_indirect_sram(Chip::kVanGogh, kVcn302, ""));
    CHECK(vcn_indirect_sram(Chip::kNavi21, kVcn30, "F7A0113"));
    Bench b(identity(Chip::kVanGogh, kVcn302, 0b1), config(true, vcn_indirect_sram(Chip::kVanGogh, kVcn302, "F7A0114")));
    CHECK(b.start());
    CHECK(b.platform.sram_loads.empty());
    CHECK(!b.mmio.writes_to(Bench::S1(0, v30::kUvdDpgLmaData.dword)).empty());
    b.block.hw_fini();
    CHECK(b.all_down());
  }
  {
    // A PSP that refuses the SRAM load fails the start; nothing stays powered.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(true));
    b.platform.refuse_sram = true;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kStart);
    CHECK(b.block.engine_status() == av::EngineStatus::LoadFailed);
    CHECK(b.all_down());
    b.block.sw_fini();
    CHECK_EQ(b.vram.live(), 0);
    CHECK_EQ(b.arena.live_device_allocations(), 0);
  }
}

// ---- Navi 24 (VCN 3.0.33: no encoder, no JPEG), a harvested instance 0, firmware without an encoder interface

void test_variants() {
  {
    Bench b(identity(Chip::kNavi24, kVcn3033, 0b1), config(false));
    CHECK(b.start());
    AmdNavi2xVcnInstance* in = b.block.instance(0);
    CHECK(in && in->encode_rings() == 0 && !in->has_jpeg() && !in->encode_tested());
    CHECK(b.encode[0][0] == nullptr && b.jpeg[0] == nullptr);
    CHECK(b.mmio.writes_to(Bench::S1(0, v30::kUvdRbWptr.dword)).empty());
    CHECK_EQ(b.platform.balance(-1), 0);
    CHECK(b.platform.powered().size() == 1);
    CHECK_EQ(b.decode[0]->ibs, 2);
    b.block.hw_fini();
    CHECK(b.all_down());
  }
  {
    // Instance 0 harvested: instance 1 alone, and no JPEG (it lives in instance 0's space).
    Bench b(identity(Chip::kNavi21, kVcn30, 0b10), config(false));
    CHECK(b.start());
    CHECK(b.block.instance(0) == nullptr);
    CHECK(b.block.instance(1) != nullptr && !b.block.instance(1)->has_jpeg());
    CHECK(b.mmio.writes_to(Bench::S1(0, v30::kUvdStatus.dword)).empty());
    CHECK_EQ(b.platform.balance(1), 1);
    b.block.hw_fini();
    CHECK(b.all_down());
  }
  {
    // Old-format firmware reports no encoder interface: the encode rings are tested, the session IBs are not sent.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b1), config(false));
    b.platform.firmware = kOldFirmware;
    CHECK(b.start());
    CHECK(!b.block.instance(0)->encode_tested());
    CHECK_EQ(b.encode[0][0]->ibs, 0);
    CHECK(b.encode[0][0]->ends >= 1);
    b.block.hw_fini();
  }
}

// ---- Idle power-down, power-up on submission; DPG pause with encode work

void test_power() {
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(b.start());
  // Power gating is off until late init: the idle work does nothing.
  b.time.advance(5'000'000);
  CHECK_EQ(b.block.poll(), 0);
  b.block.set_power_gating(true);
  CHECK(b.block.power_gating());
  CHECK_EQ(b.block.poll(), 2);
  CHECK(b.all_down());   // both engines stopped, PowerDownVcn x2, PowerDownJpeg
  CHECK_EQ(b.block.poll(), 0);
  // The next submission powers instance 0 up (VCN, then JPEG) and runs.
  CHECK(decode_job(*b.block.instance(0), b.time));
  CHECK_EQ(b.platform.balance(0), 1);
  CHECK_EQ(b.platform.balance(-1), 1);
  CHECK_EQ(b.platform.balance(1), 0);
  // The JPEG ring of the powered-up instance still works.
  {
    av::AmdVideoRingJob job;
    job.ib_address = 0x0000008000F00000ull;
    job.ib_dwords = 16;
    uint64_t fence = 0;
    CHECK(b.block.instance(0)->jpeg().submit(job, b.time.now_us(), &fence) == av::RingStatus::Ok);
    CHECK(b.block.instance(0)->jpeg().poll_wait(fence, b.time, 100'000) == driver::FenceStatus::Done);
  }
  b.time.advance(2'000'000);
  CHECK_EQ(b.block.poll(), 1);
  CHECK(b.all_down());
  b.block.set_power_gating(false);
  b.block.hw_fini();
  CHECK(b.all_down());
  b.block.sw_fini();
  CHECK_EQ(b.vram.live(), 0);

  // DPG: an encode submission pauses, the idle work unpauses once only decode work remains.
  Bench d(identity(Chip::kNavi21, kVcn30, 0b1), config(true));
  CHECK(d.start());
  const uint32_t before = d.pauses[0];
  av::AmdVideoRingJob job;
  job.ib_address = 0x0000008000F00000ull;
  job.ib_dwords = 16;
  uint64_t fence = 0;
  CHECK(d.block.instance(0)->encode(0).submit(job, d.time.now_us(), &fence) == av::RingStatus::Ok);
  CHECK(d.block.instance(0)->encode(0).poll_wait(fence, d.time, 100'000) == driver::FenceStatus::Done);
  CHECK_EQ(d.pauses[0], before + 1);
  CHECK(d.block.instance(0)->power()->dpg_paused());
  // The idle work, once due, unpauses (only decode work could remain) and, with nothing in flight, powers the engine down.
  d.block.set_power_gating(true);
  const uint32_t writes = d.pause_writes[0];
  d.time.advance(2'000'000);
  CHECK_EQ(d.block.poll(), 1);
  CHECK(!d.block.instance(0)->power()->dpg_paused());
  CHECK(d.pause_writes[0] > writes);
  CHECK(d.all_down());
  d.block.hw_fini();
  CHECK(d.all_down());
}

// ---- Suspend and resume

void test_suspend_resume() {
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(b.start());
  AmdNavi2xVcnInstance* in0 = b.block.instance(0);
  ByteView vcpu = in0->vcpu_buffer().cpu;
  const uint64_t marker = in0->vcn_config().layout.context.offset + 64;
  vcpu[marker] = 0x5A;
  CHECK(b.block.suspend());
  CHECK(!b.block.running());
  CHECK(b.all_down());
  // VRAM lost over S3: the saved copy is put back.
  vcpu.fill(0);
  const size_t seeds = b.mmio.writes_to(Bench::S1(0, v30::kUvdScratch9.dword)).size();
  CHECK(b.block.resume());
  CHECK(b.block.running());
  CHECK_EQ(vcpu[marker], 0x5A);
  CHECK_EQ(b.platform.balance(0), 1);
  CHECK_EQ(b.platform.balance(1), 1);
  CHECK_EQ(b.platform.balance(-1), 1);
  CHECK_EQ(b.mmio.writes_to(Bench::S1(0, v30::kUvdScratch9.dword)).size(), seeds + 1);   // the ring tested again
  CHECK(decode_job(*in0, b.time));
  // A suspend after the idle work powered everything down saves too and powers nothing.
  b.block.set_power_gating(true);
  b.time.advance(2'000'000);
  CHECK_EQ(b.block.poll(), 2);
  const size_t messages = b.platform.powered().size();
  CHECK(b.block.suspend());
  CHECK_EQ(b.platform.powered().size(), messages);
  CHECK(b.block.resume());
  CHECK(!b.block.power_gating());   // the sequencer turns gating on again after resume
  // A resume that cannot power the engine up fails with everything down.
  CHECK(b.block.suspend());
  b.platform.refuse_vcn_power = true;
  CHECK(!b.block.resume());
  CHECK(b.block.step() == VcnBlockStep::kPower);   // the first failure is the one reported
  b.platform.refuse_vcn_power = false;
  CHECK(b.all_down());
  b.block.hw_fini();
  b.block.sw_fini();
  CHECK_EQ(b.vram.live(), 0);
  CHECK_EQ(b.arena.live_device_allocations(), 0);
  // A suspend whose engine will not stop leaves the block running.
  Bench s(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(s.start());
  s.mmio.define(Bench::S1(1, v30::kUvdLmiStatus.dword)).on_read([](uint64_t) { return uint64_t{0}; });
  CHECK(!s.block.suspend());
  CHECK(s.block.step() == VcnBlockStep::kSuspend);
  CHECK_EQ(s.block.failed_instance(), 1);
  CHECK(s.block.running());
  CHECK_EQ(s.platform.balance(0), 1);   // instance 0 came back
  CHECK(decode_job(*s.block.instance(0), s.time));
}

// ---- Forced halt on the teardown paths: an engine whose stop refuses (VideoCodecs' stop answers Busy) is halted by force before its
// memory goes (VideoCodecs.md 15.4 steps 3 to 6 without the waits).

void expect_clean(Bench& b, const char* what);

bool vcpu_halted(Bench& b, uint32_t i) {
  const uint64_t cntl = b.mmio.peek(Bench::S1(i, v30::kUvdVcpuCntl.dword));
  const uint64_t soft = b.mmio.peek(Bench::S1(i, v30::kUvdSoftReset.dword));
  const uint64_t arb = b.mmio.peek(Bench::S1(i, v30::kUvdRbArbCtrl.dword));
  const uint64_t lmi2 = b.mmio.peek(Bench::S1(i, v30::kUvdLmiCtrl2.dword));
  return (cntl & v30::kUvdVcpuCntl_BlkRst.mask()) != 0 && (cntl & v30::kUvdVcpuCntl_ClkEn.mask()) == 0 &&
         (soft & v30::kUvdSoftReset_VcpuSoftReset.mask()) != 0 && (soft & v30::kUvdSoftReset_LmiSoftReset.mask()) != 0 &&
         (soft & v30::kUvdSoftReset_LmiUmcSoftReset.mask()) != 0 && (arb & v30::kUvdRbArbCtrl_VcpuDis.mask()) != 0 &&
         (lmi2 & v30::kUvdLmiCtrl2_StallArbUmc.mask()) != 0;
}

void test_forced_halt() {
  {
    // Static start: instance 1's LMI never reports clean, so its stop refuses. The teardown halts it and the memory goes.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(b.start());
    b.mmio.define(Bench::S1(1, v30::kUvdLmiStatus.dword)).on_read([](uint64_t) { return uint64_t{0}; });
    const size_t status_writes = b.mmio.writes_to(Bench::S1(1, v30::kUvdStatus.dword)).size();
    b.block.hw_fini();
    CHECK(!b.block.running());
    CHECK_EQ(b.block.forced_halts(), 1);   // instance 0 stopped normally
    CHECK(vcpu_halted(b, 1));
    CHECK((b.mmio.peek(Bench::S1(0, v30::kUvdSoftReset.dword)) & v30::kUvdSoftReset_VcpuSoftReset.mask()) == 0);
    const std::vector<uint64_t> status = b.mmio.writes_to(Bench::S1(1, v30::kUvdStatus.dword));
    CHECK(status.size() > status_writes && status.back() == 0);
    CHECK(b.all_down());   // every engine held, PowerDownVcn x2 and PowerDownJpeg sent
    expect_clean(b, "forced halt at teardown");
  }
  {
    // DPG: the firmware never gates the engine (UVD_POWER_STATUS stays "on"), so the DPG stop refuses with Busy; the halt takes the
    // dynamic mode back first.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b1), config(true));
    CHECK(b.start());
    const uint64_t power = Bench::S1(0, v30::kUvdPowerStatus.dword);
    CHECK((b.mmio.peek(power) & v30::kUvdPowerStatus_UvdPgMode.mask()) != 0);
    b.mmio.define(power).on_read([](uint64_t v) { return (v & ~uint64_t{3}) | 2; });
    b.block.hw_fini();
    CHECK_EQ(b.block.forced_halts(), 1);
    CHECK((b.mmio.peek(power) & v30::kUvdPowerStatus_UvdPgMode.mask()) == 0);
    CHECK((b.mmio.peek(Bench::S1(0, v30::kUvdDpgPause.dword)) & v30::kUvdDpgPause_NjPauseDpgReq.mask()) == 0);
    CHECK(vcpu_halted(b, 0));
    CHECK(b.all_down());
    expect_clean(b, "forced DPG halt");
  }
  {
    // A failed hardware init whose rollback stop refuses: the failing instance's ring test stalls and its LMI never reports clean.
    // The instance is halted; a later hardware init takes the VCPU soft reset back before the start and runs.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b1), config(false));
    CHECK(b.block.sw_init());
    b.attach_devices();
    b.decode[0]->stalled = true;
    b.mmio.define(Bench::S1(0, v30::kUvdLmiStatus.dword)).on_read([](uint64_t) { return uint64_t{0}; });
    CHECK(!b.block.hw_init());
    CHECK(b.block.step() == VcnBlockStep::kRingTest);   // the first failure is the one reported
    CHECK_EQ(b.block.forced_halts(), 1);
    CHECK(vcpu_halted(b, 0));
    CHECK(b.all_down());
    // The engine and the ring model fixed: the instance starts again from its halted state.
    b.mmio.define(Bench::S1(0, v30::kUvdLmiStatus.dword)).on_read([](uint64_t) { return uint64_t{0x24F}; });
    b.attach_devices();
    CHECK(b.block.hw_init());
    CHECK((b.mmio.peek(Bench::S1(0, v30::kUvdSoftReset.dword)) & v30::kUvdSoftReset_VcpuSoftReset.mask()) == 0);
    CHECK(decode_job(*b.block.instance(0), b.time));
    b.block.hw_fini();
    CHECK_EQ(b.block.forced_halts(), 1);
    CHECK(b.all_down());
    expect_clean(b, "restart after a forced halt");
  }
  {
    // The JPEG tile never gates: the JPEG stop refuses (PowerTimeout) before the VCN is touched. The halt keeps the decoder in its JMI
    // soft reset and stops the VCN too.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b1), config(false));
    CHECK(b.start());
    b.mmio.define(Bench::S1(0, v30::kUvdPgfsmStatus.dword)).on_read([](uint64_t v) { return v & ~(uint64_t{3} << 22); });
    b.block.hw_fini();
    CHECK_EQ(b.block.forced_halts(), 1);
    CHECK((b.mmio.peek(Bench::S0(0, v30::kUvdJmiCntl.dword)) & v30::kUvdJmiCntl_SoftReset.mask()) != 0);
    CHECK(vcpu_halted(b, 0));
    CHECK(b.all_down());
    expect_clean(b, "forced halt after a JPEG stop refusal");
  }
  {
    // A resume whose ring test fails and whose stop then refuses: halted, nothing held after the teardown.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(b.start());
    CHECK(b.block.suspend());
    b.decode[1]->stalled = true;
    b.mmio.define(Bench::S1(1, v30::kUvdLmiStatus.dword)).on_read([](uint64_t) { return uint64_t{0}; });
    CHECK(!b.block.resume());
    CHECK(b.block.step() == VcnBlockStep::kRingTest);
    CHECK_EQ(b.block.forced_halts(), 1);
    CHECK(vcpu_halted(b, 1));
    CHECK(b.all_down());
    b.block.hw_fini();
    expect_clean(b, "forced halt after a failed resume");
  }
}

// ---- Interrupts

void test_interrupts() {
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(b.start());
  struct Case {
    av::RingKind kind;
    uint32_t instance, ring;
  } cases[] = {{av::RingKind::Decode, 0, 0}, {av::RingKind::Decode, 1, 0}, {av::RingKind::Encode, 0, 1}, {av::RingKind::Encode, 1, 0},
               {av::RingKind::Jpeg, 0, 0}};
  for (const Case& c : cases) {
    const Optional<av::IhSource> source = av::ring_interrupt(av::EngineKind::Vcn, {3, 0, 0}, c.kind, c.instance, c.ring);
    CHECK(source.has_value());
    if (!source.has_value()) continue;
    av::IhEntry entry;
    entry.client = source.value().client;
    entry.source = source.value().source;
    CHECK(b.block.handle_interrupt(entry));
  }
  av::IhEntry bogus;
  bogus.client = av::IhClient::Vcn;
  bogus.source = 999;
  CHECK(!b.block.handle_interrupt(bogus));
  b.block.hw_fini();
}

// ---- Concurrent submissions on both instances while a housekeeping thread runs the idle work with the clock racing ahead

void test_threads() {
  Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
  CHECK(b.start());
  b.block.set_power_gating(true);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> failures{0}, done{0};
  std::thread poller([&] {
    while (!stop.load()) {
      b.time.advance(700'000);
      (void)b.block.poll();
      std::this_thread::yield();
    }
  });
  std::thread workers[2];
  for (uint32_t w = 0; w < 2; ++w) {
    workers[w] = std::thread([&, w] {
      for (int i = 0; i < 150; ++i) {
        if (decode_job(*b.block.instance(w), b.time)) ++done;
        else ++failures;
      }
    });
  }
  for (std::thread& t : workers) t.join();
  stop = true;
  poller.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(done.load(), 300);
  for (int i = 0; i < 2; ++i) CHECK(b.platform.balance(i) == 0 || b.platform.balance(i) == 1);
  b.block.hw_fini();
  CHECK(b.all_down());
}

// ---- Failures

void expect_clean(Bench& b, const char* what) {
  b.block.sw_fini();
  if (b.vram.live() != 0 || b.arena.live_device_allocations() != 0 || !b.all_down()) {
    printf("FAILED: %s left vram %zu, dma %llu, down %d\n", what, b.vram.live(), (unsigned long long)b.arena.live_device_allocations(),
           b.all_down());
    ++g_failed;
  }
}

void test_failures() {
  {
    // Configurations the block refuses: a VF (MMSCH), a version that is not VCN 3.x, no instance, no image, no bus window.
    VcnBlockConfig vf = config(false);
    vf.virtual_function = true;
    Bench a(identity(Chip::kNavi21, kVcn30, 0b11), vf);
    CHECK(!a.block.sw_init() && a.block.step() == VcnBlockStep::kConfig);
    Bench c(identity(Chip::kNavi21, {4, 0, 0}, 0b11), config(false));
    CHECK(!c.block.sw_init() && c.block.step() == VcnBlockStep::kConfig);
    Bench d(identity(Chip::kNavi21, kVcn30, 0), config(false));
    CHECK(!d.block.sw_init() && d.block.step() == VcnBlockStep::kConfig);
    Bench e(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    e.platform.have_image = false;
    CHECK(!e.block.sw_init() && e.block.step() == VcnBlockStep::kFirmware);
    Bench f(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    f.platform.window_end = 0;
    CHECK(!f.block.sw_init() && f.block.step() == VcnBlockStep::kConfig);
    // Rings outside the bus window: refused with everything given back.
    Bench g(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    g.platform.window_end = 0x1000;
    CHECK(!g.block.sw_init() && g.block.step() == VcnBlockStep::kBusWindow);
    CHECK_EQ(g.vram.live(), 0);
    CHECK_EQ(g.arena.live_device_allocations(), 0);
    // Out of order.
    Bench h(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(!h.block.hw_init() && h.block.step() == VcnBlockStep::kNotReady);
    CHECK(h.block.sw_init());
    CHECK(!h.block.sw_init() && h.block.step() == VcnBlockStep::kNotReady);
    expect_clean(h, "double software init");
  }
  // Every VRAM allocation and every host or DMA allocation failing in turn (DPG: the SRAM page too).
  for (bool dpg : {false, true}) {
    for (uint32_t n = 1;; ++n) {
      Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(dpg));
      b.vram.fail_at = n;
      if (b.block.sw_init()) {
        CHECK(n > 4);
        break;
      }
      CHECK(b.block.step() == VcnBlockStep::kMemory);
      CHECK_EQ(b.vram.live(), 0);
      CHECK_EQ(b.arena.live_device_allocations(), 0);
    }
    for (uint32_t n = 0;; ++n) {
      Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(dpg));
      b.arena.fail_after(n);
      const bool ok = b.block.sw_init();
      b.arena.clear_failures();
      if (ok) {
        CHECK(n > 8);
        break;
      }
      CHECK(b.block.step() == VcnBlockStep::kMemory);
      CHECK_EQ(b.vram.live(), 0);
      CHECK_EQ(b.arena.live_device_allocations(), 0);
    }
  }
  {
    // The SMU refuses PowerUpVcn: nothing starts.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    b.platform.refuse_vcn_power = true;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kPower);
    CHECK(b.mmio.writes_to(Bench::S1(0, v30::kUvdStatus.dword)).empty());
    expect_clean(b, "SMU refusal");
  }
  {
    // The SMU refuses PowerUpJpeg: instance 0's VCN is stopped and powered down again.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    b.platform.refuse_jpeg_power = true;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kPower);
    CHECK_EQ(b.block.failed_ring(), 3);
    expect_clean(b, "JPEG power refusal");
  }
  {
    // The PSP has not placed the image.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    b.platform.placed = false;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kFirmware);
    expect_clean(b, "no TMR address");
  }
  {
    // GB_ADDR_CONFIG read from the BAR (the device's configuration) on a device that fell off the bus: refused before the VCN start.
    VcnBlockConfig c = config(false);
    c.gb_addr_config_from_register = true;
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), c);
    b.mmio.poke(kGbAddrConfigByte, 0xFFFFFFFFu);
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kStart);
    CHECK_EQ(b.block.failed_instance(), 0);
    CHECK(b.block.engine_status() == av::EngineStatus::RegisterFault);
    CHECK(b.mmio.writes_to(Bench::S1(0, v30::kUvdVcpuCntl.dword)).empty());   // nothing of the start was written
    expect_clean(b, "GB_ADDR_CONFIG lost");
  }
  {
    // Instance 1's VCPU never boots: instance 0 (already up) and 1 are stopped and powered down.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    b.never_boots[1] = true;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kStart);
    CHECK_EQ(b.block.failed_instance(), 1);
    CHECK(b.block.engine_status() == av::EngineStatus::BootTimeout);
    expect_clean(b, "boot timeout");
  }
  {
    // The JPEG tile never powers up.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b1), config(false));
    b.mmio.define(Bench::S1(0, v30::kUvdPgfsmStatus.dword)).on_read([](uint64_t v) { return v | (uint64_t{3} << 22); });
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kJpegStart);
    CHECK(b.block.engine_status() == av::EngineStatus::PowerTimeout);
  }
  {
    // A decode ring that never reads: the ring test fails, everything comes down.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(b.block.sw_init());
    b.attach_devices();
    b.decode[1]->stalled = true;
    CHECK(!b.block.hw_init());
    CHECK(b.block.step() == VcnBlockStep::kRingTest);
    CHECK_EQ(b.block.failed_instance(), 1);
    CHECK_EQ(b.block.failed_ring(), 0);
    CHECK(b.block.ring_status() == av::RingStatus::TestFailed);
    expect_clean(b, "stalled decode ring");
  }
  {
    // An encode ring that never reads.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(b.block.sw_init());
    b.attach_devices();
    b.encode[0][1]->stalled = true;
    CHECK(!b.block.hw_init());
    CHECK(b.block.step() == VcnBlockStep::kRingTest);
    CHECK_EQ(b.block.failed_ring(), 2);
    expect_clean(b, "stalled encode ring");
  }
  {
    // A JPEG IB that never writes JPEG_PITCH.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    b.jpeg_ib_silent = true;
    CHECK(!b.start());
    CHECK(b.block.step() == VcnBlockStep::kIbTest);
    CHECK_EQ(b.block.failed_ring(), 3);
    expect_clean(b, "silent JPEG IB");
  }
  {
    // A dead device.
    Bench b(identity(Chip::kNavi21, kVcn30, 0b11), config(false));
    CHECK(b.block.sw_init());
    b.attach_devices();
    b.mmio.set_dead(true);
    CHECK(!b.block.hw_init());
    CHECK(!b.block.running());
    b.mmio.set_dead(false);
    b.block.sw_fini();
    CHECK_EQ(b.vram.live(), 0);
  }
  CHECK_EQ(std::string(vcn_block_step_name(VcnBlockStep::kBusWindow)).empty(), false);
}

}  // namespace

int main() {
  test_static_start();
  test_gb_addr_config_from_register();
  test_dpg();
  test_variants();
  test_power();
  test_suspend_resume();
  test_interrupts();
  test_threads();
  test_failures();
  test_forced_halt();
  if (g_failed == 0) printf("AmdNavi2xVcnBlockTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
