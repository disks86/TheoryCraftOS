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

// Host test of the hang recovery of the AMD video rings (AmdVideoRingReset) against docs/Hardware/AMD/VideoCodecs.md section 15.5 and
// VideoCodecs.Sequences.md section 5.3: the reset method of every VCN and JPEG version, the SMU capability thresholds and message ids at
// their edges, when the 4.0.3 / 5.0.1 SMU reset is offered, the instance restart (rings stopped first, the hung job failed, every other
// job on every ring of the instance emitted again), the JPEG block restart and core reset, the SMU reset in its order with the JPEG
// rings drained and completed, every failing hook and ring test, a ring that is not the instance's, and two threads resetting at once.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoReset.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::FakeAmdVideoRingDevice;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr reg::Reg kDecRptr{0x100, 0, false}, kDecWptr{0x101, 0, false}, kEncRptr{0x110, 0, false}, kEncWptr{0x111, 0, false};
constexpr reg::Reg kJ0Rptr{0x120, 0, false}, kJ0Wptr{0x121, 0, false}, kJ1Rptr{0x130, 0, false}, kJ1Wptr{0x131, 0, false};
constexpr reg::Reg kScratch9{0x140, 0, false}, kPitch0{0x141, 0, false}, kPitch1{0x142, 0, false};

struct Bench;

struct Hooks final : AmdVideoResetHooks {
  Bench* bench = nullptr;
  std::vector<std::string> log;
  bool fail_stop = false, fail_start = false, fail_ungate = false, fail_message = false, fail_reinit = false, fail_doorbells = false;
  bool fail_jpeg = false, fail_core = false, gated = true, rings_attached_at_stop = false;
  uint32_t message = 0, argument = 0, core = 99;
  std::atomic<int> inside{0};
  std::atomic<int> overlap{0};
  void enter() {
    if (inside.fetch_add(1) != 0) ++overlap;
  }
  void leave() { inside.fetch_sub(1); }
  bool stop_instance() override;
  bool start_instance() override;
  bool jpeg_ungate(bool* was_gated) override {
    log.push_back("ungate");
    *was_gated = gated;
    return !fail_ungate;
  }
  bool send_smu_message(uint32_t m, uint32_t a) override {
    log.push_back("ResetVCN");
    message = m;
    argument = a;
    return !fail_message;
  }
  bool reinit_instance_dpg() override;
  void jpeg_restore_gate(bool was_gated) override { log.push_back(was_gated ? "gate restored on" : "gate restored off"); }
  bool jpeg_doorbells() override;
  bool stop_jpeg() override {
    log.push_back("stop jpeg");
    return !fail_jpeg;
  }
  bool start_jpeg() override;
  bool jpeg_core_reset(uint32_t ring) override;
};

struct Bench {
  drivertest::DmaArena arena{8u << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  AmdVideoRing decode, encode, jpeg0, jpeg1;
  AmdVideoRegisterPort decode_port{regs, kDecRptr, kDecWptr}, encode_port{regs, kEncRptr, kEncWptr};
  AmdVideoRegisterPort jpeg0_port{regs, kJ0Rptr, kJ0Wptr}, jpeg1_port{regs, kJ1Rptr, kJ1Wptr};
  FakeAmdVideoRingDevice decode_device{mmio, kDecRptr, decode}, encode_device{mmio, kEncRptr, encode};
  FakeAmdVideoRingDevice jpeg0_device{mmio, kJ0Rptr, jpeg0}, jpeg1_device{mmio, kJ1Rptr, jpeg1};
  Hooks hooks;
  AmdVideoRing* const vcn_rings[2] = {&decode, &encode};
  AmdVideoRing* const jpeg_rings[2] = {&jpeg0, &jpeg1};
  SmuResetInfo smu{IpVersion{13, 0, 6}, 0x00558200, IpVersion{13, 0, 6}, 0x0036015F, false};

  Bench() {
    hooks.bench = this;
    DecodeRingRegs r;
    (void)decode_ring_regs(VcnModel::Vcn20, 0, &r);
    decode_device.decode_ = r;
    decode_device.test_packet_reg = 0xc01d;
    decode_device.test_mmio_offset = kScratch9.dword * 4;
    AmdVideoRingSetup ds;
    ds.flavor = RingFlavor::Decode;
    ds.kind = RingKind::Decode;
    ds.decode = r;
    ds.has_test_register = true;
    ds.test_register = kScratch9;
    ds.test_packet_reg = 0xc01d;
    AmdVideoRingSetup es;
    es.flavor = RingFlavor::VcnEncode;
    es.kind = RingKind::Encode;
    JpegRingRegs j;
    (void)jpeg_ring_regs(JpegModel::Jpeg403, &j);
    AmdVideoRingSetup js;
    js.flavor = RingFlavor::Jpeg;
    js.kind = RingKind::Jpeg;
    js.jpeg = j;
    js.has_test_register = true;
    for (auto* d : {&jpeg0_device, &jpeg1_device}) {
      d->jpeg_ = {j.gpcom_data0, j.mem_wr_low, j.mem_wr_high, j.gpcom_cmd, j.ib_size};
      d->test_packet_reg = j.jpeg_pitch;
    }
    jpeg0_device.test_mmio_offset = kPitch0.dword * 4;
    jpeg1_device.test_mmio_offset = kPitch1.dword * 4;
    bool ok = decode.init(arena, ds) == RingStatus::Ok && encode.init(arena, es) == RingStatus::Ok;
    js.test_register = kPitch0;
    ok &= jpeg0.init(arena, js) == RingStatus::Ok;
    js.test_register = kPitch1;
    ok &= jpeg1.init(arena, js) == RingStatus::Ok;
    if (!ok) printf("init failed\n");
    hook(kDecWptr, decode_device);
    hook(kEncWptr, encode_device);
    hook(kJ0Wptr, jpeg0_device);
    hook(kJ1Wptr, jpeg1_device);
    attach_vcn();
    attach_jpeg();
  }
  void hook(reg::Reg wptr, FakeAmdVideoRingDevice& device) {
    mmio.define(wptr.dword * 4).on_write([&device](uint64_t v) { device.kick(static_cast<uint32_t>(v)); });
  }
  // A restarted engine: its pointers at the ring's write pointer, the port attached.
  void restart(AmdVideoRing& ring, reg::Reg rptr, AmdVideoRingPort& port) {
    mmio.poke(rptr.dword * 4, ring.wptr());
    ring.attach(&port, nullptr);
  }
  void attach_vcn() {
    restart(decode, kDecRptr, decode_port);
    restart(encode, kEncRptr, encode_port);
  }
  void attach_jpeg() {
    restart(jpeg0, kJ0Rptr, jpeg0_port);
    restart(jpeg1, kJ1Rptr, jpeg1_port);
  }
  void stall(bool s) { decode_device.stalled = encode_device.stalled = jpeg0_device.stalled = jpeg1_device.stalled = s; }
  uint64_t submit(AmdVideoRing& ring) {
    AmdVideoRingJob job;
    job.ib_address = 0x40000;
    job.ib_dwords = 0x10;
    uint64_t fence = 0;
    if (ring.submit(job, time.now_us(), &fence) != RingStatus::Ok) printf("submit failed\n");
    return fence;
  }
  AmdVideoRingReset::Instance instance(VcnModel vcn, JpegModel jpeg, const SmuResetInfo* info) const {
    AmdVideoRingReset::Instance i;
    i.vcn = vcn;
    i.jpeg = jpeg;
    i.physical_instance = 2;
    i.smu = info;
    i.vcn_rings = ArrayView<AmdVideoRing* const>(vcn_rings, 2);
    i.jpeg_rings = ArrayView<AmdVideoRing* const>(jpeg_rings, 2);
    return i;
  }
};

bool Hooks::stop_instance() {
  enter();
  log.push_back("stop");
  rings_attached_at_stop = bench->decode.attached() || bench->encode.attached();
  leave();
  return !fail_stop;
}
bool Hooks::start_instance() {
  log.push_back("start");
  if (fail_start) return false;
  bench->stall(false);
  bench->attach_vcn();
  return true;
}
bool Hooks::reinit_instance_dpg() {
  log.push_back("reinit");
  if (fail_reinit) return false;
  bench->stall(false);
  bench->attach_vcn();
  return true;
}
bool Hooks::jpeg_doorbells() {
  log.push_back("jpeg doorbells");
  if (fail_doorbells) return false;
  bench->attach_jpeg();
  return true;
}
bool Hooks::start_jpeg() {
  log.push_back("start jpeg");
  if (fail_jpeg) return false;
  bench->stall(false);
  bench->attach_jpeg();
  return true;
}
bool Hooks::jpeg_core_reset(uint32_t ring) {
  log.push_back("core reset");
  core = ring;
  if (fail_core) return false;
  bench->stall(false);
  if (ring == 0) bench->restart(bench->jpeg0, kJ0Rptr, bench->jpeg0_port);
  else bench->restart(bench->jpeg1, kJ1Rptr, bench->jpeg1_port);
  return true;
}

void test_methods() {
  const SmuResetInfo capable{IpVersion{13, 0, 6}, 0x00558200, IpVersion{13, 0, 6}, 0x0036015F, false};
  for (VcnModel m : {VcnModel::Vcn20, VcnModel::Vcn25, VcnModel::Vcn30, VcnModel::Vcn40, VcnModel::Vcn405, VcnModel::Vcn50}) {
    CHECK(ring_reset_method(m, JpegModel::None, RingKind::Decode, nullptr) == RingReset::InstanceRestart);
    CHECK(ring_reset_method(m, JpegModel::None, RingKind::Unified, nullptr) == RingReset::InstanceRestart);
    CHECK(ring_reset_method(m, JpegModel::None, RingKind::Encode, nullptr) == RingReset::InstanceRestart);
  }
  for (VcnModel m : {VcnModel::None, VcnModel::Vcn10, VcnModel::Vcn502})
    CHECK(ring_reset_method(m, JpegModel::None, RingKind::Decode, &capable) == RingReset::FullGpuReset);
  CHECK(ring_reset_method(VcnModel::Vcn403, JpegModel::None, RingKind::Unified, nullptr) == RingReset::FullGpuReset);
  CHECK(ring_reset_method(VcnModel::Vcn403, JpegModel::None, RingKind::Unified, &capable) == RingReset::SmuInstanceReset);
  for (JpegModel j : {JpegModel::Jpeg20, JpegModel::Jpeg25, JpegModel::Jpeg30, JpegModel::Jpeg40, JpegModel::Jpeg405, JpegModel::Jpeg50,
                      JpegModel::Jpeg53})
    CHECK(ring_reset_method(VcnModel::Vcn20, j, RingKind::Jpeg, nullptr) == RingReset::JpegBlockRestart);
  CHECK(ring_reset_method(VcnModel::Vcn403, JpegModel::Jpeg403, RingKind::Jpeg, nullptr) == RingReset::JpegCoreReset);
  CHECK(ring_reset_method(VcnModel::Vcn501, JpegModel::Jpeg501, RingKind::Jpeg, nullptr) == RingReset::JpegCoreReset);
  CHECK(ring_reset_method(VcnModel::Vcn10, JpegModel::Jpeg10, RingKind::Jpeg, nullptr) == RingReset::FullGpuReset);
  CHECK(ring_reset_method(VcnModel::None, JpegModel::None, RingKind::Jpeg, nullptr) == RingReset::FullGpuReset);

  // SMU capability at the edges.
  const IpVersion s6{13, 0, 6}, s12{13, 0, 12}, s14{13, 0, 14}, s15{15, 0, 8};
  CHECK(smu_vcn_reset_capable(s6, 0x00558200) && !smu_vcn_reset_capable(s6, 0x005581FF));
  CHECK(smu_vcn_reset_capable(s6, 0x04557100) && !smu_vcn_reset_capable(s6, 0x045570FF));
  CHECK(smu_vcn_reset_capable(s6, 0x07551400) && !smu_vcn_reset_capable(s6, 0x075513FF));
  CHECK(!smu_vcn_reset_capable(s6, 0x01FFFFFF) && !smu_vcn_reset_capable(s6, 0x05FFFFFF));   // other programs
  CHECK(smu_vcn_reset_capable(s12, 0x04560901) && !smu_vcn_reset_capable(s12, 0x04560900));
  CHECK(smu_vcn_reset_capable(s14, 0x05551800) && !smu_vcn_reset_capable(s14, 0x055517FF));
  CHECK(!smu_vcn_reset_capable(s15, 0xFFFFFFFF) && !smu_vcn_reset_capable(IpVersion{13, 0, 7}, 0xFFFFFFFF));
  CHECK_EQ(*smu_reset_vcn_message(s6), 0x5B);
  CHECK_EQ(*smu_reset_vcn_message(s14), 0x5B);
  CHECK_EQ(*smu_reset_vcn_message(s12), 0x5E);
  CHECK_EQ(*smu_reset_vcn_message(s15), 0x2E);
  CHECK(!smu_reset_vcn_message(IpVersion{14, 0, 2}).has_value());

  // Offered on 4.0.3: SOS program byte 1 needs 0x0036015F; another program byte has no SOS minimum; never on a VF.
  SmuResetInfo i = capable;
  i.psp_sos_version = 0x0036015F;
  CHECK(smu_ring_reset_offered(VcnModel::Vcn403, i));
  i.psp_sos_version = 0x0036015E;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn403, i));
  i.psp_sos_version = 0x00010200;   // program byte 2
  CHECK(smu_ring_reset_offered(VcnModel::Vcn403, i));
  i.virtual_function = true;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn403, i));
  i = capable;
  i.smu_firmware = 0x005581FF;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn403, i));
  // 5.0.1: MP0 13.0.12 and SOS 0x00450025.
  SmuResetInfo f{s12, 0x04560901, s12, 0x00450025, false};
  CHECK(smu_ring_reset_offered(VcnModel::Vcn501, f));
  f.psp_sos_version = 0x00450024;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn501, f));
  f.psp_sos_version = 0x00450025;
  f.mp0 = s6;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn501, f));
  f.mp0 = s12;
  f.virtual_function = true;
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn501, f));
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn502, capable));
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn40, capable));
  CHECK(!smu_ring_reset_offered(VcnModel::Vcn403, SmuResetInfo{s15, 0xFFFFFFFF, s6, 0x00400000, false}));
}

void test_instance_restart() {
  Bench b;
  AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn25, JpegModel::Jpeg25, nullptr));
  b.stall(true);
  const uint64_t d1 = b.submit(b.decode), d2 = b.submit(b.decode), e1 = b.submit(b.encode), j1 = b.submit(b.jpeg0);
  uint32_t failed = 0;
  CHECK(reset.reset(b.decode, &failed) == ResetStatus::Ok);
  CHECK_EQ(failed, 1);
  CHECK(b.hooks.log == (std::vector<std::string>{"stop", "start"}));
  CHECK(!b.hooks.rings_attached_at_stop);
  CHECK(b.decode.wait(d1, 0) == driver::FenceStatus::Failed);
  // The ring test ran on the restarted ring, then the other jobs: the decode one and the encode ring's.
  CHECK_EQ(b.mmio.writes_to(kScratch9.dword * 4).back(), kRingTestSeed);
  CHECK_EQ(b.mmio.peek(kScratch9.dword * 4), kDecodeRingTestValue);
  CHECK_EQ(b.decode.process_fences(), 1);
  CHECK_EQ(b.encode.process_fences(), 1);
  CHECK(b.decode.wait(d2, 0) == driver::FenceStatus::Done);
  CHECK(b.encode.wait(e1, 0) == driver::FenceStatus::Done);
  CHECK(b.decode.attached() && b.encode.attached());
  // The JPEG ring of the instance was not touched (still stalled, its job still in flight).
  CHECK(b.jpeg0.wait(j1, 0) == driver::FenceStatus::TimedOut);
  CHECK(b.jpeg0.attached());
  // A hang on the encode ring fails the encode job and re-emits the decode ring's.
  b.hooks.log.clear();
  b.stall(true);
  const uint64_t d3 = b.submit(b.decode), e2 = b.submit(b.encode);
  CHECK(reset.reset(b.encode, &failed) == ResetStatus::Ok);
  CHECK_EQ(failed, 1);
  CHECK(b.encode.wait(e2, 0) == driver::FenceStatus::Failed);
  CHECK_EQ(b.decode.process_fences(), 1);
  CHECK(b.decode.wait(d3, 0) == driver::FenceStatus::Done);
}

void test_instance_restart_failures() {
  {
    Bench b;
    AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn40, JpegModel::Jpeg40, nullptr));
    b.stall(true);
    const uint64_t d1 = b.submit(b.decode), e1 = b.submit(b.encode);
    b.hooks.fail_stop = true;
    uint32_t failed = 0;
    CHECK(reset.reset(b.decode, &failed) == ResetStatus::HookFailed);
    CHECK_EQ(failed, 2);
    CHECK(b.decode.wait(d1, 0) == driver::FenceStatus::Failed && b.encode.wait(e1, 0) == driver::FenceStatus::Failed);
    CHECK(!b.decode.attached());
    b.hooks.fail_stop = false;
    b.hooks.fail_start = true;
    b.attach_vcn();
    (void)b.submit(b.encode);
    CHECK(reset.reset(b.encode, &failed) == ResetStatus::HookFailed);
    CHECK_EQ(failed, 1);
  }
  {
    // The encode ring's test fails after the restart: that ring is detached with its job failed, the decode ring runs.
    Bench b;
    AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn30, JpegModel::Jpeg30, nullptr));
    b.stall(true);
    const uint64_t d1 = b.submit(b.decode), d2 = b.submit(b.decode), e1 = b.submit(b.encode);
    struct StallEncode final : AmdVideoResetHooks {
      Hooks& inner;
      explicit StallEncode(Hooks& h) : inner(h) {}
      bool stop_instance() override { return inner.stop_instance(); }
      bool start_instance() override {
        const bool ok = inner.start_instance();
        inner.bench->encode_device.stalled = true;
        return ok;
      }
      bool jpeg_ungate(bool* g) override { return inner.jpeg_ungate(g); }
      bool send_smu_message(uint32_t m, uint32_t a) override { return inner.send_smu_message(m, a); }
      bool reinit_instance_dpg() override { return inner.reinit_instance_dpg(); }
      void jpeg_restore_gate(bool g) override { inner.jpeg_restore_gate(g); }
      bool jpeg_doorbells() override { return inner.jpeg_doorbells(); }
      bool stop_jpeg() override { return inner.stop_jpeg(); }
      bool start_jpeg() override { return inner.start_jpeg(); }
      bool jpeg_core_reset(uint32_t r) override { return inner.jpeg_core_reset(r); }
    } stall_encode(b.hooks);
    AmdVideoRingReset r2(stall_encode, b.regs, b.time, b.instance(VcnModel::Vcn30, JpegModel::Jpeg30, nullptr));
    uint32_t failed = 0;
    CHECK(r2.reset(b.decode, &failed) == ResetStatus::TestFailed);
    CHECK_EQ(failed, 2);   // the hung decode job and the encode job
    CHECK(b.decode.wait(d1, 0) == driver::FenceStatus::Failed);
    CHECK(b.encode.wait(e1, 0) == driver::FenceStatus::Failed);
    CHECK(!b.encode.attached() && b.decode.attached());
    CHECK_EQ(b.decode.process_fences(), 1);
    CHECK(b.decode.wait(d2, 0) == driver::FenceStatus::Done);
    (void)reset;
  }
}

void test_jpeg_resets() {
  Bench b;
  {
    AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn40, JpegModel::Jpeg40, nullptr));
    b.stall(true);
    const uint64_t j1 = b.submit(b.jpeg1), j2 = b.submit(b.jpeg1), d1 = b.submit(b.decode);
    uint32_t failed = 0;
    CHECK(reset.reset(b.jpeg1, &failed) == ResetStatus::Ok);
    CHECK_EQ(failed, 1);
    CHECK(b.hooks.log == (std::vector<std::string>{"stop jpeg", "start jpeg"}));
    CHECK(b.jpeg1.wait(j1, 0) == driver::FenceStatus::Failed);
    CHECK_EQ(b.mmio.peek(kPitch1.dword * 4), kJpegRingTestValue);
    CHECK_EQ(b.jpeg1.process_fences(), 1);
    CHECK(b.jpeg1.wait(j2, 0) == driver::FenceStatus::Done);
    // The VCN rings were not touched by a JPEG reset: the decode job was not emitted again (still in flight).
    CHECK(b.decode.wait(d1, 0) == driver::FenceStatus::TimedOut);
    CHECK_EQ(b.decode.abandon_all(), 1);
    b.hooks.fail_jpeg = true;
    b.stall(true);
    (void)b.submit(b.jpeg0);
    CHECK(reset.reset(b.jpeg0, &failed) == ResetStatus::HookFailed);
    CHECK_EQ(failed, 1);
    b.hooks.fail_jpeg = false;
  }
  {
    AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn403, JpegModel::Jpeg403, nullptr));
    b.hooks.log.clear();
    b.attach_jpeg();
    b.stall(true);
    const uint64_t j0 = b.submit(b.jpeg0), k1 = b.submit(b.jpeg1);
    uint32_t failed = 0;
    CHECK(reset.reset(b.jpeg1, &failed) == ResetStatus::Ok);
    CHECK_EQ(b.hooks.core, 1);
    CHECK(b.hooks.log == (std::vector<std::string>{"core reset"}));
    CHECK(b.jpeg1.wait(k1, 0) == driver::FenceStatus::Failed);
    CHECK(b.jpeg0.wait(j0, 0) == driver::FenceStatus::TimedOut);   // the other core untouched
    CHECK(b.jpeg0.attached());
    b.hooks.fail_core = true;
    (void)b.submit(b.jpeg0);
    CHECK(reset.reset(b.jpeg0, &failed) == ResetStatus::HookFailed);
    CHECK_EQ(b.hooks.core, 0);
    CHECK_EQ(failed, 2);
  }
}

void test_smu_reset() {
  Bench b;
  AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn403, JpegModel::Jpeg403, &b.smu));
  // A JPEG job that finishes during the drain and one that never does (its ring stalled).
  b.stall(true);
  const uint64_t u1 = b.submit(b.decode), u2 = b.submit(b.decode);
  b.jpeg0_device.stalled = false;
  const uint64_t j0 = b.submit(b.jpeg0);
  const uint64_t j1 = b.submit(b.jpeg1);
  uint32_t failed = 0;
  const uint64_t t0 = b.time.now_us();
  CHECK(reset.reset(b.decode, &failed) == ResetStatus::Ok);
  CHECK(b.time.now_us() - t0 >= AmdVideoRing::kJobTimeoutUs);   // the stalled JPEG ring was waited for
  CHECK(b.hooks.log == (std::vector<std::string>{"ungate", "ResetVCN", "reinit", "gate restored on", "jpeg doorbells"}));
  CHECK_EQ(b.hooks.message, 0x5B);
  CHECK_EQ(b.hooks.argument, 1u << 2);
  CHECK(b.jpeg0.wait(j0, 0) == driver::FenceStatus::Done);
  CHECK(b.jpeg1.wait(j1, 0) == driver::FenceStatus::Failed);   // completed by the reset
  CHECK(b.decode.wait(u1, 0) == driver::FenceStatus::Failed);
  CHECK_EQ(b.decode.process_fences(), 1);
  CHECK(b.decode.wait(u2, 0) == driver::FenceStatus::Done);
  CHECK(b.jpeg0.attached() && b.jpeg1.attached());
  CHECK_EQ(b.mmio.peek(kPitch0.dword * 4), kJpegRingTestValue);
  CHECK_EQ(b.mmio.peek(kPitch1.dword * 4), kJpegRingTestValue);
  CHECK_EQ(failed, 2);
  // A failing ResetVCN: the gate restored, every job of the instance failed.
  b.hooks.log.clear();
  b.hooks.fail_message = true;
  b.hooks.gated = false;
  b.stall(true);
  (void)b.submit(b.decode);
  (void)b.submit(b.encode);
  CHECK(reset.reset(b.encode, &failed) == ResetStatus::HookFailed);
  CHECK(b.hooks.log.back() == "gate restored off");
  CHECK_EQ(failed, 2);
  CHECK(!b.decode.attached() && !b.jpeg0.attached());
  b.hooks.fail_message = false;
  // A failing re-initialisation, the same.
  b.hooks.fail_reinit = true;
  b.attach_vcn();
  b.attach_jpeg();
  (void)b.submit(b.decode);
  CHECK(reset.reset(b.decode, &failed) == ResetStatus::HookFailed);
  CHECK_EQ(failed, 1);
  b.hooks.fail_reinit = false;
  // A failing ungate: nothing done.
  b.hooks.fail_ungate = true;
  b.attach_vcn();
  b.attach_jpeg();
  const uint64_t kept = b.submit(b.decode);
  CHECK(reset.reset(b.decode, &failed) == ResetStatus::HookFailed);
  CHECK_EQ(failed, 0);
  CHECK(b.decode.wait(kept, 0) == driver::FenceStatus::TimedOut);
  b.hooks.fail_ungate = false;
  // Failing JPEG doorbells: the JPEG rings stay detached.
  b.hooks.fail_doorbells = true;
  CHECK(reset.reset(b.decode, &failed) == ResetStatus::HookFailed);
  CHECK(!b.jpeg0.attached() && b.decode.attached());
  CHECK(b.decode.wait(kept, 0) == driver::FenceStatus::Failed);
}

void test_refusals() {
  Bench b;
  AmdVideoRing stranger;
  uint32_t failed = 7;
  AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn20, JpegModel::Jpeg20, nullptr));
  CHECK(reset.reset(stranger, &failed) == ResetStatus::BadConfig);
  CHECK_EQ(failed, 0);
  AmdVideoRingReset uvd(b.hooks, b.regs, b.time, b.instance(VcnModel::None, JpegModel::None, nullptr));
  CHECK(uvd.reset(b.decode, &failed) == ResetStatus::FullGpuReset);
  CHECK(uvd.reset(b.jpeg0, &failed) == ResetStatus::FullGpuReset);
  AmdVideoRingReset vcn1(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn10, JpegModel::Jpeg10, nullptr));
  CHECK(vcn1.reset(b.encode, &failed) == ResetStatus::FullGpuReset);
  AmdVideoRingReset vcn502(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn502, JpegModel::Jpeg501, &b.smu));
  CHECK(vcn502.reset(b.decode, &failed) == ResetStatus::FullGpuReset);
  CHECK(b.hooks.log.empty());
  AmdVideoRing* many[AmdVideoRingReset::kMaxRings + 1] = {};
  for (AmdVideoRing*& r : many) r = &b.decode;
  AmdVideoRingReset::Instance big = b.instance(VcnModel::Vcn20, JpegModel::Jpeg20, nullptr);
  big.vcn_rings = ArrayView<AmdVideoRing* const>(many, AmdVideoRingReset::kMaxRings + 1);
  AmdVideoRingReset too_many(b.hooks, b.regs, b.time, big);
  CHECK(too_many.reset(b.decode, &failed) == ResetStatus::BadConfig);
}

// Two threads reset rings of one instance at once: the hooks never overlap (the per-instance reset lock).
void test_threads() {
  Bench b;
  AmdVideoRingReset reset(b.hooks, b.regs, b.time, b.instance(VcnModel::Vcn20, JpegModel::Jpeg20, nullptr));
  std::atomic<int> errors{0};
  auto worker = [&](AmdVideoRing* ring) {
    for (int i = 0; i < 50; ++i) {
      uint32_t failed = 0;
      if (reset.reset(*ring, &failed) != ResetStatus::Ok) ++errors;
    }
  };
  std::thread a(worker, &b.decode), c(worker, &b.encode);
  a.join();
  c.join();
  CHECK_EQ(errors.load(), 0);
  CHECK_EQ(b.hooks.overlap.load(), 0);
}

}  // namespace

int main() {
  test_methods();
  test_instance_restart();
  test_instance_restart_failures();
  test_jpeg_resets();
  test_smu_reset();
  test_refusals();
  test_threads();
  if (g_failed != 0) {
    printf("AmdVideoResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoResetTest: all passed\n");
  return 0;
}
