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

// Host test of the run-time power of an AMD video instance (AmdVideoPowerManager) and of the VCPU buffer across a suspend
// (AmdVideoVcpuSave) against docs/Hardware/AMD/VideoCodecs.md sections 7.1 step 8, 10.10, 15.3 and 15.5: the idle power-down one second
// after the last submission and only with no fence in flight on any ring of the instance (JPEG included), the power-up before the ring
// is written, the DPG pause around encode work on VCN 1-3 and none on the unified queue, every failing power call, the save rules of
// UVD before and after Polaris, of VCN, after a RAS fatal error and during DPC, resume by restore and by reload, the drain at suspend, and
// submitting threads against a housekeeping thread.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdVideoRingDevice.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPower.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::FakeAmdVideoRingDevice;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Two rings of one instance: decode (VCN 2.0 PACKET0) and encode (command words), each with its own pointer pair.
constexpr reg::Reg kDecRptr{0x100, 0, false}, kDecWptr{0x101, 0, false}, kEncRptr{0x110, 0, false}, kEncWptr{0x111, 0, false};
constexpr reg::Reg kJpegRptr{0x120, 0, false}, kJpegWptr{0x121, 0, false};

struct Instance;

struct FakeControl final : AmdVideoPowerControl {
  Instance* instance = nullptr;
  std::vector<std::string>* log = nullptr;
  bool fail_up = false, fail_down = false, fail_pause = false;
  uint32_t ups = 0, downs = 0;
  std::vector<bool> pauses;
  bool power_up() override;
  bool power_down() override;
  bool set_dpg_pause(bool pause) override {
    if (fail_pause) return false;
    pauses.push_back(pause);
    log->push_back(pause ? "pause" : "unpause");
    return true;
  }
};

struct Instance {
  drivertest::DmaArena arena{8u << 20};
  RegisterModel mmio{"mmio", 0x1000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio};
  std::vector<std::string> log;
  AmdVideoRing decode, encode, jpeg;
  AmdVideoRegisterPort decode_port{regs, kDecRptr, kDecWptr}, encode_port{regs, kEncRptr, kEncWptr}, jpeg_port{regs, kJpegRptr, kJpegWptr};
  FakeAmdVideoRingDevice decode_device{mmio, kDecRptr, decode}, encode_device{mmio, kEncRptr, encode}, jpeg_device{mmio, kJpegRptr, jpeg};
  FakeControl control;
  AmdVideoPowerManager power;
  bool engine_on = true;

  explicit Instance(bool dpg) : power(time, control, AmdVideoPowerSetup{dpg, true, 1'000'000}) {
    control.instance = this;
    control.log = &log;
    DecodeRingRegs r;
    (void)decode_ring_regs(VcnModel::Vcn20, 0, &r);
    decode_device.decode_ = r;
    AmdVideoRingSetup ds;
    ds.flavor = RingFlavor::Decode;
    ds.kind = RingKind::Decode;
    ds.decode = r;
    AmdVideoRingSetup es;
    es.flavor = RingFlavor::VcnEncode;
    es.kind = RingKind::Encode;
    JpegRingRegs j;
    (void)jpeg_ring_regs(JpegModel::Jpeg20, &j);
    jpeg_device.jpeg_ = {j.gpcom_data0, j.mem_wr_low, j.mem_wr_high, j.gpcom_cmd, j.ib_size};
    AmdVideoRingSetup js;
    js.flavor = RingFlavor::Jpeg;
    js.kind = RingKind::Jpeg;
    js.jpeg = j;
    if (decode.init(arena, ds) != RingStatus::Ok || encode.init(arena, es) != RingStatus::Ok || jpeg.init(arena, js) != RingStatus::Ok)
      printf("init failed\n");
    hook(kDecWptr, decode_device, "decode wptr");
    hook(kEncWptr, encode_device, "encode wptr");
    hook(kJpegWptr, jpeg_device, "jpeg wptr");
    attach_all();
    if (!power.add_ring(decode) || !power.add_ring(encode) || !power.add_ring(jpeg)) printf("add_ring failed\n");
  }
  void hook(reg::Reg wptr, FakeAmdVideoRingDevice& device, const char* name) {
    mmio.define(wptr.dword * 4).on_write([this, &device, name](uint64_t v) {
      log.push_back(name);
      if (!engine_on) log.push_back("written while powered down");
      device.kick(static_cast<uint32_t>(v));
    });
  }
  void attach_all() {
    decode.attach(&decode_port, &power);
    encode.attach(&encode_port, &power);
    jpeg.attach(&jpeg_port, &power);
  }
  void detach_all() {
    decode.detach();
    encode.detach();
    jpeg.detach();
  }
  RingStatus submit(AmdVideoRing& ring, uint64_t* fence) {
    AmdVideoRingJob job;
    job.ib_address = 0x40000;
    job.ib_dwords = 0x10;
    return ring.submit(job, time.now_us(), fence);
  }
  void stall(bool stalled) {
    decode_device.stalled = encode_device.stalled = jpeg_device.stalled = stalled;
  }
  void clear_log() { log.clear(); }
};

bool FakeControl::power_up() {
  if (fail_up) return false;
  ++ups;
  log->push_back("up");
  // The engine starts again with every ring at its write pointer.
  for (auto [ring, rptr] : {std::pair{&instance->decode, kDecRptr}, std::pair{&instance->encode, kEncRptr}, std::pair{&instance->jpeg, kJpegRptr}})
    instance->mmio.poke(rptr.dword * 4, ring->wptr());
  instance->engine_on = true;
  instance->attach_all();
  return true;
}

bool FakeControl::power_down() {
  if (fail_down) return false;
  ++downs;
  log->push_back("down");
  instance->detach_all();
  instance->engine_on = false;
  return true;
}

void test_idle_power_down() {
  Instance in(false);
  uint64_t fence = 0;
  CHECK(in.power.powered());
  CHECK_EQ(in.power.deadline_us(), 0);
  CHECK(in.power.poll() == PowerEvent::None);   // not armed
  in.stall(true);
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  const uint64_t submitted = in.time.now_us();
  CHECK_EQ(in.power.deadline_us(), submitted + 1'000'000);
  CHECK_EQ(in.control.ups, 0);   // already powered
  in.time.advance(999'999);
  CHECK(in.power.poll() == PowerEvent::None);
  in.time.advance(1);
  // A second later the job is still in flight: the idle work waits another second.
  CHECK(in.power.poll() == PowerEvent::Rearmed);
  CHECK_EQ(in.power.deadline_us(), in.time.now_us() + 1'000'000);
  CHECK_EQ(in.control.downs, 0);
  // The job finishes; one second later the engine goes down.
  in.stall(false);
  in.mmio.poke(kDecRptr.dword * 4, 0);
  in.decode_device.kick(in.decode.wptr());
  CHECK_EQ(in.decode.process_fences(), 1);
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::PoweredDown);
  CHECK(!in.power.powered());
  CHECK_EQ(in.control.downs, 1);
  CHECK(!in.decode.attached());
  CHECK(in.power.poll() == PowerEvent::None);
  // The next submission powers up first, then writes the ring.
  in.clear_log();
  CHECK(in.submit(in.encode, &fence) == RingStatus::Ok);
  CHECK(in.log == (std::vector<std::string>{"up", "encode wptr"}));
  CHECK(in.power.powered());
  CHECK_EQ(in.encode.process_fences(), 1);
  // Work on the JPEG ring keeps the instance up as well (10.10: the rings share the power state).
  in.stall(true);
  CHECK(in.submit(in.jpeg, &fence) == RingStatus::Ok);
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Rearmed);
  CHECK_EQ(in.control.downs, 1);
  CHECK(in.jpeg.abandon_all() == 1);
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::PoweredDown);
}

void test_power_failures() {
  Instance in(false);
  uint64_t fence = 0;
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK_EQ(in.decode.process_fences(), 1);
  // The power-down fails: the engine stays up and the idle work waits another second.
  in.control.fail_down = true;
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Failed);
  CHECK(in.power.powered());
  CHECK(in.power.deadline_us() != 0);
  in.control.fail_down = false;
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::PoweredDown);
  // The power-up fails: nothing is written, no fence is taken, and the use is balanced (the instance can still go idle).
  in.control.fail_up = true;
  in.clear_log();
  CHECK(in.submit(in.decode, &fence) == RingStatus::PowerFailed);
  CHECK_EQ(fence, 0);
  CHECK(in.log.empty());
  CHECK_EQ(in.decode.timeline().last_created(), 1);
  in.control.fail_up = false;
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK_EQ(fence, 2);
  CHECK_EQ(in.decode.process_fences(), 1);
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::PoweredDown);
  // add_ring beyond the limit.
  Instance full(false);
  AmdVideoRing extra[AmdVideoPowerManager::kMaxRings];
  uint32_t added = 0;
  for (AmdVideoRing& ring : extra) added += full.power.add_ring(ring);
  CHECK_EQ(added, AmdVideoPowerManager::kMaxRings - 3);
}

void test_dpg_pause() {
  Instance in(true);
  uint64_t fence = 0;
  // Decode only: unpaused (already the state after start: nothing to do).
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK(in.control.pauses.empty());
  CHECK_EQ(in.decode.process_fences(), 1);
  // An encode submission pauses before its ring is written.
  in.stall(true);
  in.clear_log();
  CHECK(in.submit(in.encode, &fence) == RingStatus::Ok);
  CHECK(in.log == (std::vector<std::string>{"pause", "encode wptr"}));
  CHECK(in.power.dpg_paused());
  // Decode while the encode fence is in flight stays paused.
  in.clear_log();
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK(in.log == (std::vector<std::string>{"decode wptr"}));
  CHECK(in.power.dpg_paused());
  // The idle work keeps the pause while encode work is in flight.
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Rearmed);
  CHECK(in.power.dpg_paused());
  // Encode finished, decode still in flight: the idle work unpauses and keeps the engine up.
  CHECK_EQ(in.encode.abandon_all(), 1);
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Rearmed);
  CHECK(!in.power.dpg_paused());
  CHECK(in.control.pauses == (std::vector<bool>{true, false}));
  // A decode submission with no encode work does not pause.
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK(!in.power.dpg_paused());
  // A failing pause refuses the encode submission without writing it.
  in.control.fail_pause = true;
  in.clear_log();
  CHECK(in.submit(in.encode, &fence) == RingStatus::PowerFailed);
  CHECK(in.log.empty());
  in.control.fail_pause = false;
  // The idle work after a failing unpause reports it.
  CHECK(in.submit(in.encode, &fence) == RingStatus::Ok);
  CHECK(in.power.dpg_paused());
  CHECK_EQ(in.encode.abandon_all(), 1);
  CHECK(in.decode.abandon_all() >= 1);
  in.control.fail_pause = true;
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::PoweredDown);   // the power-down itself still happens; the pause is reset with it
  CHECK(!in.power.dpg_paused());
  // The engine comes back unpaused.
  in.control.fail_pause = false;
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK(!in.power.dpg_paused());
  // No DPG pause handling (VCN 4+ unified queue, UVD, VCE): encode work never pauses.
  Instance unified(false);
  CHECK(unified.submit(unified.encode, &fence) == RingStatus::Ok);
  CHECK(unified.control.pauses.empty());
}

void test_failed_unpause_in_idle() {
  Instance in(true);
  uint64_t fence = 0;
  in.stall(true);
  CHECK(in.submit(in.encode, &fence) == RingStatus::Ok);
  CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
  CHECK_EQ(in.encode.abandon_all(), 1);
  in.control.fail_pause = true;
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Failed);   // the unpause failed, decode keeps the engine up
  CHECK(in.power.dpg_paused());
  in.control.fail_pause = false;
  in.time.advance(1'000'000);
  CHECK(in.power.poll() == PowerEvent::Rearmed);
  CHECK(!in.power.dpg_paused());
}

void test_vcpu_save() {
  drivertest::DmaArena arena{1u << 20};
  driver::DmaBuffer vcpu;
  CHECK(vcpu.allocate(arena, 8192, 4096, driver::DmaZone::Below4G));
  for (uint64_t i = 0; i < vcpu.size(); ++i) vcpu.view()[i] = static_cast<uint8_t>(i * 7 + 1);
  const uint8_t firmware[100] = {0xAA, 0xBB, 0xCC};
  SuspendSave what;
  ResumeResult result;
  // VCN: always copied, restored on resume.
  {
    AmdVideoVcpuSave save(arena);
    AmdVideoSuspendInfo info{VcpuEngine::Vcn, IpVersion{2, 0, 0}};
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Copied);
    CHECK_EQ(save.saved_bytes(), 8192);
    vcpu.view().fill(0x55);
    CHECK(save.resume(vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Vcn, &result) == SuspendStatus::Ok);
    CHECK(result.load == ResumeLoad::Restored && !result.fail_fences);
    CHECK_EQ(vcpu.view()[0], 1);
    CHECK_EQ(vcpu.view()[8191], static_cast<uint8_t>(8191 * 7 + 1));
    CHECK(!save.saved());
    // A second resume without a suspend reloads.
    CHECK(save.resume(vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Vcn, &result) == SuspendStatus::Ok);
    CHECK(result.load == ResumeLoad::Reloaded && !result.fail_fences);
    CHECK_EQ(vcpu.view()[0], 0xAA);
    CHECK_EQ(vcpu.view()[2], 0xCC);
    CHECK_EQ(vcpu.view()[99], 0);
    CHECK_EQ(vcpu.view()[100], 0);
    CHECK_EQ(vcpu.view()[8191], 0);
    // RAS fatal and DPC: nothing saved.
    info.ras_fatal = true;
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Skipped && !save.saved());
    info.ras_fatal = false;
    info.dpc_recovery = true;
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Skipped && !save.saved());
    // PSP-loaded firmware: the whole buffer zeroed.
    vcpu.view().fill(0x77);
    CHECK(save.resume(vcpu.view(), ConstByteView(), VcpuEngine::Vcn, &result) == SuspendStatus::Ok);
    CHECK_EQ(vcpu.view()[0], 0);
    // Firmware larger than the buffer; a saved copy of another size; empty buffers.
    uint8_t big[16] = {};
    CHECK(save.resume(vcpu.view().first(8), ConstByteView(big, 16), VcpuEngine::Vcn, &result) == SuspendStatus::BadConfig);
    info.dpc_recovery = false;
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(save.resume(vcpu.view().first(4096), ConstByteView(), VcpuEngine::Vcn, &result) == SuspendStatus::BadConfig);
    CHECK(save.saved());   // kept for a correct resume
    CHECK(save.suspend(ConstByteView(), info, &what) == SuspendStatus::BadConfig);
    CHECK(save.resume(ByteView(), ConstByteView(), VcpuEngine::Vcn, &result) == SuspendStatus::BadConfig);
    // Out of memory: nothing saved.
    arena.fail_after(0);
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::NoMemory);
    CHECK(!save.saved());
    arena.clear_failures();
  }
  // UVD before Polaris (6.2, Stoney): only with an open session; without one the resume reloads and the fences fail.
  {
    AmdVideoVcpuSave save(arena);
    AmdVideoSuspendInfo info{VcpuEngine::Uvd, IpVersion{6, 2, 0}};
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Skipped);
    CHECK(save.resume(vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Uvd, &result) == SuspendStatus::Ok);
    CHECK(result.load == ResumeLoad::Reloaded && result.fail_fences);
    info.session_open = true;
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Copied);
    CHECK(save.resume(vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Uvd, &result) == SuspendStatus::Ok);
    CHECK(result.load == ResumeLoad::Restored && !result.fail_fences);
  }
  // UVD 6.3 (Polaris) and 7.0: always; a RAS fatal error stores zeros, which the resume writes back.
  {
    CHECK(!uvd_saves_always(IpVersion{6, 2, 0}) && !uvd_saves_always(IpVersion{5, 0, 0}) && !uvd_saves_always(IpVersion{4, 2, 0}));
    CHECK(uvd_saves_always(IpVersion{6, 3, 0}) && uvd_saves_always(IpVersion{7, 0, 0}) && uvd_saves_always(IpVersion{7, 2, 0}));
    AmdVideoVcpuSave save(arena);
    AmdVideoSuspendInfo info{VcpuEngine::Uvd, IpVersion{6, 3, 0}};
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);
    CHECK(what == SuspendSave::Copied);
    info.ras_fatal = true;
    vcpu.view().fill(0x33);
    CHECK(save.suspend(vcpu.view(), info, &what) == SuspendStatus::Ok);   // replaces the earlier copy
    CHECK(what == SuspendSave::Zeros);
    CHECK(save.resume(vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Uvd, &result) == SuspendStatus::Ok);
    CHECK(result.load == ResumeLoad::Restored);
    CHECK_EQ(vcpu.view()[0], 0);
    CHECK_EQ(vcpu.view()[4000], 0);
  }
  vcpu.release();
  CHECK_EQ(arena.live_heap_allocations(), 0);
}

void test_suspend_resume() {
  drivertest::DmaArena arena{1u << 20};
  driver::DmaBuffer vcpu;
  CHECK(vcpu.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
  vcpu.view().fill(0x42);
  const uint8_t firmware[16] = {1, 2, 3};
  {
    // VCN with a job that finishes during the drain.
    Instance in(false);
    uint64_t fence = 0;
    CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
    AmdVideoVcpuSave save(arena);
    SuspendSave what;
    CHECK(in.power.suspend(save, vcpu.view(), AmdVideoSuspendInfo{VcpuEngine::Vcn, IpVersion{2, 0, 0}}, 100'000, &what) == PowerStatus::Ok);
    CHECK(what == SuspendSave::Copied);
    CHECK(in.decode.wait(fence, 0) == driver::FenceStatus::Done);
    CHECK(!in.power.powered());
    CHECK_EQ(in.control.downs, 1);
    CHECK_EQ(in.power.deadline_us(), 0);
    vcpu.view().fill(0);
    ResumeResult result;
    in.clear_log();
    CHECK(in.power.resume(save, vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Vcn, &result) == PowerStatus::Ok);
    CHECK(result.load == ResumeLoad::Restored);
    CHECK_EQ(vcpu.view()[0], 0x42);
    CHECK(in.log == (std::vector<std::string>{"up"}));
    CHECK(in.power.powered());
    CHECK_EQ(in.power.deadline_us(), in.time.now_us() + 1'000'000);
    CHECK(in.submit(in.decode, &fence) == RingStatus::Ok);
    // Resume while powered is refused.
    CHECK(in.power.resume(save, vcpu.view(), ConstByteView(), VcpuEngine::Vcn, &result) == PowerStatus::BadConfig);
  }
  {
    // UVD before Polaris with a hung job: the drain times out and fails it; the resume reloads and fails the job submitted since... none.
    Instance in(false);
    uint64_t fence = 0;
    in.stall(true);
    CHECK(in.submit(in.encode, &fence) == RingStatus::Ok);
    AmdVideoVcpuSave save(arena);
    SuspendSave what;
    const uint64_t t0 = in.time.now_us();
    CHECK(in.power.suspend(save, vcpu.view(), AmdVideoSuspendInfo{VcpuEngine::Uvd, IpVersion{6, 0, 0}}, 50'000, &what) == PowerStatus::Ok);
    CHECK(in.time.now_us() - t0 >= 50'000);
    CHECK(what == SuspendSave::Skipped);
    CHECK(in.encode.wait(fence, 0) == driver::FenceStatus::Failed);
    ResumeResult result;
    CHECK(in.power.resume(save, vcpu.view(), ConstByteView(firmware, sizeof(firmware)), VcpuEngine::Uvd, &result) == PowerStatus::Ok);
    CHECK(result.load == ResumeLoad::Reloaded && result.fail_fences);
    CHECK_EQ(vcpu.view()[0], 1);
    CHECK_EQ(vcpu.view()[16], 0);
  }
  {
    // The stop fails: still powered, nothing saved. The start fails on resume.
    Instance in(false);
    in.control.fail_down = true;
    AmdVideoVcpuSave save(arena);
    SuspendSave what;
    CHECK(in.power.suspend(save, vcpu.view(), AmdVideoSuspendInfo{VcpuEngine::Vcn, IpVersion{3, 0, 0}}, 1000, &what) ==
          PowerStatus::PowerFailed);
    CHECK(in.power.powered() && !save.saved());
    in.control.fail_down = false;
    CHECK(in.power.suspend(save, vcpu.view(), AmdVideoSuspendInfo{VcpuEngine::Vcn, IpVersion{3, 0, 0}}, 1000, &what) == PowerStatus::Ok);
    in.control.fail_up = true;
    ResumeResult result;
    CHECK(in.power.resume(save, vcpu.view(), ConstByteView(), VcpuEngine::Vcn, &result) == PowerStatus::PowerFailed);
    CHECK(!in.power.powered());
    // Out of memory for the copy: the engine is down, the caller is told.
    CHECK(!save.saved());   // put back into the buffer already
    in.control.fail_up = false;
    vcpu.view()[0] = 0x99;   // (a retry must not reload over the restored buffer)
    CHECK(in.power.resume(save, vcpu.view(), ConstByteView(), VcpuEngine::Vcn, &result) == PowerStatus::Ok);
    CHECK(result.load == ResumeLoad::Restored);
    CHECK_EQ(vcpu.view()[0], 0x99);
    arena.fail_after(0);
    CHECK(in.power.suspend(save, vcpu.view(), AmdVideoSuspendInfo{VcpuEngine::Vcn, IpVersion{3, 0, 0}}, 1000, &what) == PowerStatus::NoMemory);
    arena.clear_failures();
    CHECK(in.power.suspend(save, ConstByteView(), AmdVideoSuspendInfo{VcpuEngine::Vcn, IpVersion{3, 0, 0}}, 1000, &what) ==
          PowerStatus::BadConfig);
  }
}

// A thread-safe clock for the threaded test (the fake one is driven by a single test thread).
struct HostClock final : driver::ITimeSource {
  std::atomic<uint64_t> now{1'000'000};
  uint64_t now_us() const override { return now.load(); }
  void delay_us(uint64_t us) override { now += us; }
};

struct ThreadControl final : AmdVideoPowerControl {
  std::atomic<uint32_t> ups{0}, downs{0}, bad{0};
  AmdVideoRing* ring = nullptr;
  AmdVideoRingPort* port = nullptr;
  AmdVideoPowerManager* power = nullptr;
  std::atomic<bool> on{true};
  bool power_up() override {
    if (on.exchange(true)) ++bad;
    ++ups;
    ring->attach(port, power);
    return true;
  }
  bool power_down() override {
    if (!on.exchange(false)) ++bad;
    ++downs;
    ring->detach();
    return true;
  }
  bool set_dpg_pause(bool) override { return true; }
};

// Two submitting threads and a housekeeping thread that runs the idle work with the clock racing ahead: the engine is never powered down
// under a submission (every ring write happens powered), and every job finishes.
void test_threads() {
  drivertest::DmaArena arena{4u << 20};
  RegisterModel mmio{"mmio", 0x1000};
  AmdVideoRegisters regs{mmio};
  HostClock clock;
  ThreadControl control;
  AmdVideoPowerManager power(clock, control, AmdVideoPowerSetup{false, true, 1000});
  AmdVideoRing ring;
  AmdVideoRegisterPort port(regs, kEncRptr, kEncWptr);
  FakeAmdVideoRingDevice device(mmio, kEncRptr, ring);
  std::atomic<uint32_t> written_off{0};
  mmio.define(kEncWptr.dword * 4).on_write([&](uint64_t v) {
    if (!control.on.load()) ++written_off;
    device.kick(static_cast<uint32_t>(v));
  });
  AmdVideoRingSetup s;
  s.flavor = RingFlavor::VcnEncode;
  s.kind = RingKind::Unified;
  s.ring_bytes = 65536;
  CHECK(ring.init(arena, s) == RingStatus::Ok);
  control.ring = &ring;
  control.port = &port;
  control.power = &power;
  ring.attach(&port, &power);
  CHECK(power.add_ring(ring));
  std::atomic<bool> stop{false};
  std::thread housekeeping([&] {
    while (!stop.load()) {
      clock.now += 700;
      (void)ring.process_fences();
      (void)power.poll();
    }
  });
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> submitters;
  for (int t = 0; t < 2; ++t) {
    submitters.emplace_back([&] {
      for (int i = 0; i < 400; ++i) {
        AmdVideoRingJob job;
        job.ib_address = 0x40000;
        job.ib_dwords = 0x10;
        uint64_t fence = 0;
        RingStatus st;
        while ((st = ring.submit(job, clock.now_us(), &fence)) == RingStatus::Full) std::this_thread::yield();
        if (st != RingStatus::Ok) ++failures;
      }
    });
  }
  for (auto& thread : submitters) thread.join();
  while (ring.outstanding() != 0) (void)ring.process_fences();
  stop = true;
  housekeeping.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(written_off.load(), 0);
  CHECK_EQ(control.bad.load(), 0);
  CHECK_EQ(ring.timeline().last_signalled(), 800);
  CHECK(control.ups.load() + 1 >= control.downs.load());
}

}  // namespace

int main() {
  test_idle_power_down();
  test_power_failures();
  test_dpg_pause();
  test_failed_unpause_in_idle();
  test_vcpu_save();
  test_suspend_resume();
  test_threads();
  if (g_failed != 0) {
    printf("AmdVideoPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoPowerTest: all passed\n");
  return 0;
}
