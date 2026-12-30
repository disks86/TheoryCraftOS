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

// Host test of the Navi 4x video bring-up (AmdNavi4xVideo): VCN 5.0.0 and JPEG 5.0.0 on the register model of FakeAmdNavi4xVcn.hpp, the
// doorbells and S2A routing of section 4, the firmware on the direct and PSP paths, the ring and IB tests, the interrupt routing, stop,
// suspend and resume, every failure step (with everything given back), and interrupts handled on several threads while jobs run.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xMmVram.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xEngines.hpp"
#include "FakeAmdNavi4xVcn.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideo.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

using namespace hardware;
using namespace hardware::amd_navi4x;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVcnInstance;
using drivertest::FakeNavi4xVideoDoorbells;
using drivertest::FakeNavi4xVideoHost;
using drivertest::FakeNavi4xVideoPsp;
using drivertest::FakeVcn50Regs;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kUcodeBytes = 4096, kUcodeOffset = 256, kUcodeVersion = 0x09118011;

// A vcn_5_0_0.bin: the common header (size, header size 32, header 1.0, IP 5.0, version, ucode size and offset) and a patterned ucode.
std::vector<uint8_t> vcn_file() {
  std::vector<uint8_t> f(kUcodeOffset + kUcodeBytes, 0);
  auto put32 = [&](size_t at, uint32_t v) { memcpy(&f[at], &v, 4); };
  auto put16 = [&](size_t at, uint16_t v) { memcpy(&f[at], &v, 2); };
  put32(0, static_cast<uint32_t>(f.size()));
  put32(4, 32);
  put16(8, 1);
  put16(10, 0);
  put16(12, 5);
  put16(14, 0);
  put32(16, kUcodeVersion);
  put32(20, kUcodeBytes);
  put32(24, kUcodeOffset);
  for (uint32_t i = 0; i < kUcodeBytes; ++i) f[kUcodeOffset + i] = static_cast<uint8_t>(i * 7 + 3);
  return f;
}

ConstByteView view_of(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

VideoInputs inputs_one() {
  VideoInputs in;
  in.vcn = amd_video::IpVersion{5, 0, 0};
  in.instance[0].present = true;
  in.instance[0].bases[0] = drivertest::kFakeVcnBase0[0];
  in.instance[0].bases[1] = drivertest::kFakeVcnBase0[1];
  in.instance[0].base_count = 2;
  in.instance[0].codec_disable = amd_video::kCodecDisableVp9;
  in.gb_addr_config = 0x00000545;
  in.agp_identity = true;
  in.agp_end = MemoryPlan::kAgpIdentityEnd;
  return in;
}

void add_second(VideoInputs& in) {
  in.instance[1].present = true;
  in.instance[1].bases[0] = drivertest::kFakeVcnBase1[0];
  in.instance[1].bases[1] = drivertest::kFakeVcnBase1[1];
  in.instance[1].base_count = 2;
}

amd_core::IvEntry iv(uint8_t client, uint8_t source) {
  amd_core::IvEntry e;
  e.client = client;
  e.source = source;
  return e;
}

struct Rig {
  FakeNavi4xGpu gpu;
  DmaArena arena;
  FakeNavi4xVcnInstance vcn0{gpu.regs, drivertest::kFakeVcnBase0[1]};
  FakeNavi4xVcnInstance vcn1{gpu.regs, drivertest::kFakeVcnBase1[1]};
  FakeNavi4xVideoHost host{arena};
  FakeNavi4xVideoDoorbells doorbells{gpu.regs};
  FakeNavi4xVideoPsp psp;
  AmdNavi4xVideo video{gpu.mmio, doorbells.bar, arena, host};
  std::vector<uint8_t> file = vcn_file();
  uint64_t baseline = 0;

  // The PSP runs (the PSP load path): the DPG starts record SRAM images and the PSP replays them into the engine models.
  void use_psp() {
    host.psp = &psp;
    psp.map = [this](uint64_t address) { return host.cpu_of(address); };
    // The VCN images replay into the instance models; the JPEG image (clock gating, address configuration, interrupt, no-op) is
    // checked by the tests themselves.
    psp.on_load = [this](const FakeNavi4xVideoPsp::Load& l) {
      if (!l.jpeg) (l.instance == 0 ? vcn0 : vcn1).replay(l.image);
    };
  }

  Rig() {
    doorbells.install(video);
    baseline = arena.live_device_allocations();
    CHECK(video.set_firmware(view_of(file)) == VideoStep::kNone);
  }
  uint64_t s1(uint32_t dword, uint32_t instance = 0) const {
    const uint32_t base = instance == 0 ? drivertest::kFakeVcnBase0[1] : drivertest::kFakeVcnBase1[1];
    return (uint64_t{base} + dword) * 4;
  }
  uint32_t s2a(S2aEntry e) { return static_cast<uint32_t>(gpu.regs.peek(gpu.at(s2a_register(e)))); }
  // Everything given back: the VCPU buffers, the rings, the fences and the test memory.
  bool clean() { return host.live == 0 && arena.live_device_allocations() == baseline; }
};

using amd_navi4x::VideoPower;

// --- the fixed facts ------------------------------------------------------------------------------------------------------------------------------

void test_doorbells_and_names() {
  // 4.2 with D = 0x188 << 1: JPEG D + 1, unified ring D + 2 + 8 x instance.
  CHECK(AmdNavi4xVideo::jpeg_doorbell() == 0x311);
  CHECK(AmdNavi4xVideo::unified_doorbell(0) == 0x312);
  CHECK(AmdNavi4xVideo::unified_doorbell(1) == 0x31A);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(VideoStep::kNotReady); ++s) {
    CHECK(strcmp(video_step_name(static_cast<VideoStep>(s)), "failed") != 0);
  }
}

void test_firmware() {
  Rig rig;
  CHECK(rig.video.has_firmware() && rig.video.firmware_version() == kUcodeVersion);
  CHECK(rig.video.psp_image().size() == kUcodeBytes && rig.video.psp_image()[0] == 3);
  // Truncated, a size that disagrees with the file, a ucode outside the file: refused, and no firmware afterwards.
  VideoReport r;
  std::vector<uint8_t> bad = vcn_file();
  bad.resize(16);
  CHECK(rig.video.set_firmware(view_of(bad), &r) == VideoStep::kBadFirmware && r.firmware == amd_video::FirmwareError::Truncated);
  CHECK(!rig.video.has_firmware() && rig.video.firmware_version() == 0);
  bad = vcn_file();
  bad.push_back(0);
  CHECK(rig.video.set_firmware(view_of(bad), &r) == VideoStep::kBadFirmware && r.firmware == amd_video::FirmwareError::SizeMismatch);
  bad = vcn_file();
  const uint32_t huge = 0x10000;
  memcpy(&bad[20], &huge, 4);
  CHECK(rig.video.set_firmware(view_of(bad), &r) == VideoStep::kBadFirmware && r.firmware == amd_video::FirmwareError::UcodeOutside);
  bad = vcn_file();
  const uint32_t empty = 0;
  memcpy(&bad[20], &empty, 4);
  CHECK(rig.video.set_firmware(view_of(bad), &r) == VideoStep::kBadFirmware);
  // Every single-bit flip of the header either parses or is refused, never crashes.
  for (uint32_t bit = 0; bit < 32 * 8; ++bit) {
    std::vector<uint8_t> flipped = vcn_file();
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const VideoStep step = rig.video.set_firmware(view_of(flipped));
    CHECK(step == VideoStep::kNone || step == VideoStep::kBadFirmware);
  }
  // Without firmware (an empty file is refused and clears it) the bring-up has nothing to start.
  CHECK(rig.video.set_firmware(ConstByteView()) == VideoStep::kBadFirmware && !rig.video.has_firmware());
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kAbsent);
  CHECK(rig.host.messages.empty() && rig.clean());
}

// --- the bring-up ---------------------------------------------------------------------------------------------------------------------------------

void test_bring_up_direct() {
  Rig rig;
  VideoReport r;
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
  CHECK(r.step == VideoStep::kNone && rig.video.running() && rig.video.instances_running() == 1);
  // The SMU: the VCN tile, then JPEG.
  CHECK(rig.host.messages.size() == 2);
  CHECK(rig.host.messages[0].which == VideoPower::kVcnUp && rig.host.messages[0].instance == 0);
  CHECK(rig.host.messages[1].which == VideoPower::kJpegUp);
  // The VCPU buffer: the firmware at offset 0 (direct path), cleared after it.
  CHECK(rig.host.live == 1 && rig.host.buffers.size() == 1);
  const ByteView vcpu = rig.host.buffers[0];
  CHECK(memcmp(vcpu.data(), rig.video.psp_image().data(), kUcodeBytes) == 0);
  CHECK(vcpu[kUcodeBytes] == 0);
  // Window 0 at the VCPU buffer's GART address (UVD_LMI_VCPU_CACHE_64BIT_BAR at 0x26 / 0x27 of segment 1 on VCN 5.0 is the
  // sequences' business; here the address the engine was given is checked through the ring base and the doorbell).
  amd_video::AmdVideoRing* ring = rig.video.unified_ring(0);
  CHECK(ring != nullptr && rig.video.unified_ring(1) == nullptr && rig.video.jpeg_ring() != nullptr);
  CHECK(rig.gpu.regs.peek(rig.s1(0x12A)) == (ring->bus() & 0xFFFFFFFF) && rig.gpu.regs.peek(rig.s1(0x12B)) == (ring->bus() >> 32));
  CHECK(ring->bus() + ring->bytes() <= MemoryPlan::kAgpIdentityBytes);
  CHECK(rig.gpu.regs.peek(rig.s1(0x72)) == ((AmdNavi4xVideo::unified_doorbell(0) << 2) | (1u << 30)));   // OFFSET (bits 27:2), EN
  CHECK(rig.gpu.regs.peek(rig.s1(0x68)) != 0);   // VCN_JPEG_DB_CTRL
  // Section 4: entry 4 routes instance 0's pair (dword 0x310, 8 dwords, AWID 4, AWADDR 4); entry 5 untouched.
  CHECK(rig.s2a(S2aEntry::kVcn0) == s2a_value(0, 0x4, 0x310, 8, 0x4));
  CHECK(rig.s2a(S2aEntry::kVcn1OrVpe) == 0);
  // The tests ran through the doorbells: the unified ring test (END) and two IBs (create, destroy); the JPEG ring test and IB.
  CHECK(rig.doorbells.unified(0) != nullptr && rig.doorbells.unified(0)->ibs == 2 && rig.doorbells.unified(0)->ends >= 1);
  CHECK(rig.doorbells.unified(0)->unknown == 0 && rig.doorbells.unified(0)->fences_written >= 2);
  CHECK(rig.doorbells.jpeg() != nullptr && rig.doorbells.jpeg()->ibs == 1 && rig.doorbells.jpeg()->unknown == 0);
  CHECK(rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPitch)) == amd_video::kJpegIbTestValue);
  CHECK(rig.vcn0.vcpu_running());
  CHECK(rig.video.codec_disable(0) == amd_video::kCodecDisableVp9 && rig.video.codec_disable(5) == 0);
  // GB_ADDR_CONFIG reached both engines.
  CHECK(!rig.gpu.regs.writes_to(rig.s1(0x60A)).empty() && rig.gpu.regs.writes_to(rig.s1(0x60A)).back() == 0x545);

  // 4.3: interrupts.
  CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnUnified)));
  CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnJpeg)));
  CHECK(rig.video.fence_interrupts() == 2);
  CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnUvdTrap)) && rig.video.fence_interrupts() == 2);
  CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnPoison)) && rig.video.poison_interrupts() == 1);
  CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnPoisonJpegDecode)) && rig.video.poison_interrupts() == 2);
  CHECK(!rig.video.handle_interrupt(iv(ih_client::kVcn1, ih_source::kVcnUnified)));   // no instance 1
  CHECK(!rig.video.handle_interrupt(iv(ih_client::kGrbmCp, ih_source::kCpEndOfPipe)));
  CHECK(!rig.video.handle_interrupt(iv(ih_client::kVcn, 77)));
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNotReady);

  // Stop: JPEG down, then the tile; the doorbell range closed; the VCPU in reset; interrupts no longer handled.
  rig.video.stop();
  CHECK(!rig.video.running() && rig.video.instances_running() == 0);
  CHECK(rig.host.messages.size() == 4 && rig.host.messages[2].which == VideoPower::kJpegDown &&
        rig.host.messages[3].which == VideoPower::kVcnDown);
  CHECK(((rig.s2a(S2aEntry::kVcn0) >> 17) & 0xFF) == 0);
  CHECK(!rig.vcn0.vcpu_running());
  CHECK(!rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnUnified)));
  CHECK(rig.host.live == 1);   // kept until release()
  rig.video.release();
  CHECK(rig.clean());
  rig.video.stop();            // twice: nothing more sent
  CHECK(rig.host.messages.size() == 4);
  // Started again from the same firmware.
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone && rig.video.running());
}

void test_psp_path() {
  Rig rig;
  VideoInputs in = inputs_one();
  in.psp_load = true;
  // The PSP path without an address from the PSP: refused before anything is touched.
  VideoReport r;
  CHECK(rig.video.start(in, &r) == VideoStep::kConfig && rig.host.messages.empty() && rig.clean());
  in.psp_tmr = 0x0000008000ABC000ull;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone);
  // No firmware in the VCPU buffer: stack, context and fw_shared only (smaller than on the direct path).
  CHECK(rig.host.buffers.size() == 1 && rig.host.buffers[0][0] == 0);
  const uint64_t psp_bytes = rig.host.last_bytes;
  // Window 0 at the PSP's address: some register of segment 1 received its low and high halves.
  bool low = false, high = false;
  for (uint32_t d = 0; d < 0x400; ++d) {
    for (uint64_t v : rig.gpu.regs.writes_to(rig.s1(d))) {
      low |= v == 0x00ABC000;
      high |= v == 0x80;
    }
  }
  CHECK(low && high);
  rig.video.stop();
  rig.video.release();
  CHECK(rig.clean());
  in.psp_load = false;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone && rig.host.last_bytes > psp_bytes);
}

void test_absent() {
  Rig rig;
  VideoReport r;
  VideoInputs in = inputs_one();
  in.vcn = amd_video::IpVersion{4, 0, 0};
  CHECK(rig.video.start(in, &r) == VideoStep::kAbsent);
  in = inputs_one();
  in.instance[0].present = false;
  CHECK(rig.video.start(in, &r) == VideoStep::kAbsent);
  CHECK(rig.host.messages.empty() && rig.clean() && !rig.video.running());
  CHECK(rig.gpu.regs.writes_to(rig.s1(FakeVcn50Regs::kVcpuCntl)).empty());
}

// --- failures -------------------------------------------------------------------------------------------------------------------------------------

void expect_failure(Rig& rig, const VideoInputs& in, VideoStep step, const char* what) {
  VideoReport r;
  const VideoStep got = rig.video.start(in, &r);
  if (got != step) printf("  %s: got %s, wanted %s\n", what, video_step_name(got), video_step_name(step));
  CHECK(got == step && r.step == step);
  CHECK(!rig.video.running() && rig.video.instances_running() == 0 && rig.video.unified_ring(0) == nullptr);
  CHECK(rig.clean());
  // Every tile powered up was powered down again.
  CHECK(rig.host.count(VideoPower::kVcnUp) - (step == VideoStep::kNoSmu || step == VideoStep::kPower ? 1 : 0) <=
        rig.host.count(VideoPower::kVcnDown) + (step == VideoStep::kPower ? 1 : 0));
  CHECK(rig.host.count(VideoPower::kJpegDown) <= rig.host.count(VideoPower::kJpegUp));
}

void test_failures() {
  {
    Rig rig;
    VideoInputs in = inputs_one();
    in.agp_identity = false;
    expect_failure(rig, in, VideoStep::kAperture, "no window");
    CHECK(rig.host.messages.empty());
    in = inputs_one();
    in.agp_end = 0xFFFF;   // the arena lies above 64 KiB
    expect_failure(rig, in, VideoStep::kAperture, "small window");
    in = inputs_one();
    in.instance[0].base_count = 1;
    expect_failure(rig, in, VideoStep::kConfig, "one segment");
    CHECK(rig.host.messages.empty());
  }
  {
    Rig rig;
    rig.host.answer = amd_fw::SmuStatus::NotSupported;
    expect_failure(rig, inputs_one(), VideoStep::kNoSmu, "no SMU");
    CHECK(rig.host.messages.size() == 1);   // nothing to power down
    rig.host.messages.clear();
    rig.host.answer = amd_fw::SmuStatus::Failed;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kPower && r.smu == amd_fw::SmuStatus::Failed && r.instance == 0);
    CHECK(rig.host.messages.size() == 1 && rig.clean());
  }
  {
    // JPEG refused after the VCN instance ran its tests: the instance is stopped and powered down.
    Rig rig;
    rig.host.answer = amd_fw::SmuStatus::Failed;
    rig.host.refuse_at = 1;
    expect_failure(rig, inputs_one(), VideoStep::kPower, "JPEG power");
    CHECK(rig.host.messages.size() == 3 && rig.host.messages[2].which == VideoPower::kVcnDown);
    CHECK(!rig.vcn0.vcpu_running());
  }
  {
    Rig rig;
    rig.host.no_memory = true;
    expect_failure(rig, inputs_one(), VideoStep::kOutOfMemory, "VCPU buffer");
    CHECK(rig.host.count(VideoPower::kVcnDown) == 1);
  }
  {
    // Device memory refused at each allocation of the bring-up (test memory, ring, fence, JPEG ring, ...).
    for (uint32_t n = 0; n < 8; ++n) {
      Rig rig;
      rig.arena.fail_after(n, true);
      VideoReport r;
      const VideoStep step = rig.video.start(inputs_one(), &r);
      rig.arena.clear_failures();
      CHECK(step == VideoStep::kOutOfMemory || step == VideoStep::kNone);
      if (step != VideoStep::kNone) CHECK(rig.clean() && !rig.video.running());
    }
  }
  {
    Rig rig;
    rig.vcn0.never_boots = true;   // the VCPU boot poll belongs to the start without DPG
    VideoReport r;
    VideoInputs in = inputs_one();
    in.vcn_dpg = false;
    CHECK(rig.video.start(in, &r) == VideoStep::kVcnStart && r.engine == amd_video::EngineStatus::BootTimeout);
    CHECK(rig.clean() && rig.host.count(VideoPower::kVcnDown) == 1);
    CHECK(((rig.s2a(S2aEntry::kVcn0) >> 17) & 0xFF) == 0);
  }
  {
    Rig rig;
    rig.doorbells.stall_unified = true;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kRingTest && r.ring == amd_video::RingStatus::TestFailed);
    CHECK(rig.clean() && rig.host.count(VideoPower::kVcnDown) == 1);
  }
  {
    Rig rig;
    rig.doorbells.stall_unified_after = 1;   // the ring test passes, the first IB never completes
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kIbTest && r.ring != amd_video::RingStatus::Ok);
    CHECK(rig.clean() && rig.host.count(VideoPower::kVcnDown) == 1);
  }
  {
    Rig rig;
    rig.doorbells.stall_jpeg = true;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kJpegRingTest && r.ring == amd_video::RingStatus::TestFailed);
    CHECK(rig.clean() && rig.host.count(VideoPower::kJpegDown) == 1 && rig.host.count(VideoPower::kVcnDown) == 1);
  }
  {
    Rig rig;
    rig.doorbells.jpeg_ib_writes = false;   // the IB's fence comes, JPEG_PITCH keeps the ring test's value
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kJpegIbTest && r.ring == amd_video::RingStatus::TestFailed);
    CHECK(rig.clean());
  }
  {
    // Resume without suspend, suspend when stopped.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.resume(&r) == VideoStep::kNotReady);
    rig.video.suspend();
    CHECK(!rig.video.suspended());
  }
}

// --- dynamic power gating (13.1, VideoCodecs 7.7, Sequences 4.2 and 6.5) ------------------------------------------------------------------------------

constexpr uint32_t kPgMode = 1u << 2, kPgEn = 1u << 8;

// The last DPG write the engine received for the VCPU control has BLK_RST released and the clock on; the master interrupt names the VCPU.
bool dpg_booted(FakeNavi4xVcnInstance& vcn) {
  uint32_t cntl = 0, mastint = 0;
  return vcn.dpg_value(FakeVcn50Regs::kVcpuCntl, &cntl) && (cntl & FakeVcn50Regs::kBlkRst) == 0 &&
         (cntl & FakeVcn50Regs::kClkEn) != 0 && vcn.dpg_value(FakeVcn50Regs::kMastint, &mastint) && mastint != 0;
}

void test_dpg_lma() {
  // No PSP (the direct and backdoor load paths): the DPG writes go through the LMA window.
  Rig rig;
  VideoReport r;
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
  CHECK(rig.video.vcn_dpg(0) && rig.video.vcn_dpg_sram_bytes(0) == 0 && !rig.video.vcn_dpg(1));
  for (uint32_t o : rig.vcn0.unknown_offsets) printf("  unknown internal offset 0x%x\n", o);
  CHECK(rig.vcn0.lma_writes > 0 && rig.vcn0.unknown_internal == 0 && dpg_booted(rig.vcn0) && rig.vcn0.vcpu_running());
  CHECK(rig.psp.loads.empty() && rig.host.live == 1);   // no SRAM image without a PSP
  const uint64_t power = rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kPower));
  CHECK((power & (kPgMode | kPgEn)) == (kPgMode | kPgEn) && (power & 3) == 1);
  // The VCPU-side writes did not go to the registers directly (they went through the window).
  CHECK(rig.gpu.regs.writes_to(rig.s1(FakeVcn50Regs::kVcpuCntl)).empty());
  // Window 0: the VCPU buffer's GART address reached the engine as a DPG write.
  bool window = false;
  for (const auto& w : rig.vcn0.dpg_writes) window |= w.second == static_cast<uint32_t>(rig.host.gpu_addresses[0]);
  CHECK(window);
  // JPEG on Navi 44 (jpeg_dpg false): static.
  CHECK(!rig.video.jpeg_dpg() && rig.video.jpeg_dpg_sram_bytes() == 0);
  // The tests ran through the doorbells as without DPG.
  CHECK(rig.doorbells.unified(0) != nullptr && rig.doorbells.unified(0)->ibs == 2);
  // The DPG stop: dynamic mode off after the ring drained, the tile powered down.
  rig.video.stop();
  CHECK(!rig.video.vcn_dpg(0) && (rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kPower)) & kPgMode) == 0 && !rig.vcn0.vcpu_running());
  CHECK(rig.host.count(VideoPower::kVcnDown) == 1 && rig.host.count(VideoPower::kJpegDown) == 1);
  rig.video.release();
  CHECK(rig.clean());
}

void test_dpg_psp() {
  Rig rig;
  rig.use_psp();
  VideoInputs in = inputs_one();
  in.psp_load = true;
  in.psp_tmr = 0x0000008000ABC000ull;
  in.jpeg_dpg = true;   // Navi 48
  VideoReport r;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone);
  // VCN 0's image, then JPEG's, each from its own GTT buffer: no LMA writes at all.
  CHECK(rig.psp.loads.size() == 2 && rig.vcn0.lma_writes == 0);
  CHECK(rig.host.live == 3 && rig.host.buffers.size() == 3);
  if (rig.psp.loads.size() == 2) {
    const FakeNavi4xVideoPsp::Load& v = rig.psp.loads[0];
    const FakeNavi4xVideoPsp::Load& j = rig.psp.loads[1];
    CHECK(!v.jpeg && v.instance == 0 && v.address == rig.host.gpu_addresses[1] && v.bytes != 0 && v.bytes % 8 == 0);
    CHECK(v.bytes <= amd_video::kVcn4DpgRecords * 8 && rig.video.vcn_dpg_sram_bytes(0) == v.bytes && v.image.size() == v.bytes / 4);
    CHECK(j.jpeg && j.instance == 0 && j.address == rig.host.gpu_addresses[2] && j.bytes == amd_video::kJpegDpgRecords * 8);
    CHECK(rig.video.jpeg_dpg() && rig.video.jpeg_dpg_sram_bytes() == j.bytes);
    // The five JPEG records (Sequences 6.5): GB_ADDR_CONFIG among the values, the dummy no-op last with value 0.
    bool addr = false;
    for (size_t i = 1; i < j.image.size(); i += 2) addr |= j.image[i] == 0x545;
    CHECK(addr && j.image.size() == 10 && j.image[9] == 0);
    // Every VCN record names a register of instance 0 (checked by the replay below: unknown_internal stays 0).
    CHECK(v.image.size() / 2 <= amd_video::kVcn4DpgRecords);
  }
  CHECK(rig.vcn0.unknown_internal == 0 && dpg_booted(rig.vcn0) && rig.vcn0.vcpu_running());
  // JPEG in DPG: JPEG_PG_MODE set (UVD_JPEG_POWER_STATUS bit 4), the anti-hang bit on.
  CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPower)) & (FakeVcn50Regs::kJpegPgMode | 1)) == (FakeVcn50Regs::kJpegPgMode | 1));
  CHECK(rig.doorbells.jpeg() != nullptr && rig.doorbells.jpeg()->ibs == 1);
  // Suspend and resume: both images recorded and loaded again from the new buffers.
  rig.video.suspend();
  CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPower)) & FakeVcn50Regs::kJpegPgMode) == 0);
  CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kPower)) & kPgMode) == 0);
  CHECK(rig.video.resume(&r) == VideoStep::kNone && rig.psp.loads.size() == 4 && rig.host.live == 3);
  CHECK(rig.psp.loads.size() == 4 && rig.psp.loads[2].bytes == rig.psp.loads[0].bytes && rig.psp.loads[2].image == rig.psp.loads[0].image);
  rig.video.stop();
  rig.video.release();
  CHECK(rig.clean());
}

void test_dpg_jpeg_lma() {
  // Navi 48 without a PSP: JPEG's records through the LMA window (the dummy no-op record only exists in the image).
  Rig rig;
  VideoInputs in = inputs_one();
  in.jpeg_dpg = true;
  VideoReport r;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone);
  CHECK(rig.video.jpeg_dpg() && rig.video.jpeg_dpg_sram_bytes() == 0 && rig.psp.loads.empty() && rig.host.live == 1);
  CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPower)) & FakeVcn50Regs::kJpegPgMode) != 0);
  rig.video.stop();
  CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPower)) & FakeVcn50Regs::kJpegPgMode) == 0);
}

void test_dpg_failures() {
  VideoInputs psp_in = inputs_one();
  psp_in.psp_load = true;
  psp_in.psp_tmr = 0x0000008000ABC000ull;
  psp_in.jpeg_dpg = true;
  {
    // The PSP refuses VCN 0's image: LoadFailed, dynamic mode left again, the tile powered down, everything given back.
    Rig rig;
    rig.use_psp();
    rig.psp.refuse_at = 0;
    VideoReport r;
    CHECK(rig.video.start(psp_in, &r) == VideoStep::kVcnStart && r.engine == amd_video::EngineStatus::LoadFailed && r.instance == 0);
    CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kPower)) & kPgMode) == 0 && !rig.vcn0.vcpu_running());
    CHECK(rig.clean() && rig.host.count(VideoPower::kVcnDown) == 1 && ((rig.s2a(S2aEntry::kVcn0) >> 17) & 0xFF) == 0);
    CHECK(!rig.video.running());
  }
  {
    // The PSP refuses JPEG's image: kJpegStart, JPEG back in static mode, both tiles down.
    Rig rig;
    rig.use_psp();
    rig.psp.refuse_at = 1;
    VideoReport r;
    CHECK(rig.video.start(psp_in, &r) == VideoStep::kJpegStart && r.engine == amd_video::EngineStatus::LoadFailed);
    CHECK((rig.gpu.regs.peek(rig.s1(FakeVcn50Regs::kJpegPower)) & FakeVcn50Regs::kJpegPgMode) == 0);
    CHECK(rig.clean() && rig.host.count(VideoPower::kJpegDown) == 1 && rig.host.count(VideoPower::kVcnDown) == 1);
  }
  for (int at = 0; at < 3; ++at) {
    // No memory for the VCPU buffer (0), VCN's SRAM image (1) or JPEG's (2).
    Rig rig;
    rig.use_psp();
    rig.host.fail_alloc_at = at;
    VideoReport r;
    CHECK(rig.video.start(psp_in, &r) == VideoStep::kOutOfMemory && rig.clean() && !rig.video.running());
    CHECK(rig.psp.loads.size() == static_cast<size_t>(at == 2 ? 1 : 0));
  }
  {
    // The DPG stop waits for the ring to drain: a job the engine never takes makes the stop refuse, the tile is powered down anyway.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
    rig.doorbells.stall_unified = true;
    amd_video::AmdVideoRing* ring = rig.video.unified_ring(0);
    amd_video::AmdVideoRingJob job;
    job.ib_address = ring->bus();
    job.ib_dwords = 16;
    uint64_t fence = 0;
    CHECK(ring->submit(job, 0, &fence) == amd_video::RingStatus::Ok);
    rig.video.stop();
    CHECK(ring->wait(fence, 0) == driver::FenceStatus::Failed);
    CHECK(rig.host.count(VideoPower::kVcnDown) == 1 && !rig.video.running());
    rig.video.release();
    CHECK(rig.clean());
  }
}

void test_dpg_two_instances() {
  Rig rig;
  rig.use_psp();
  VideoInputs in = inputs_one();
  add_second(in);
  in.psp_load = true;
  in.psp_tmr = 0x0000008000ABC000ull;
  VideoReport r;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone && rig.video.instances_running() == 2);
  CHECK(rig.psp.loads.size() == 2 && rig.psp.loads[0].instance == 0 && rig.psp.loads[1].instance == 1 && !rig.psp.loads[1].jpeg);
  CHECK(rig.video.vcn_dpg(0) && rig.video.vcn_dpg(1) && dpg_booted(rig.vcn1) && rig.vcn1.unknown_internal == 0);
  CHECK(rig.vcn0.dpg_writes.size() == rig.vcn1.dpg_writes.size());
  rig.video.stop();
  CHECK(!rig.vcn0.vcpu_running() && !rig.vcn1.vcpu_running() && rig.host.count(VideoPower::kVcnDown) == 2);
}

void test_static_start() {
  // vcn_dpg = false: the start of 7.8 (DLDO islands, BLK_RST boot), no DPG writes.
  Rig rig;
  VideoInputs in = inputs_one();
  in.vcn_dpg = false;
  VideoReport r;
  CHECK(rig.video.start(in, &r) == VideoStep::kNone && !rig.video.vcn_dpg(0) && rig.vcn0.lma_writes == 0);
  CHECK(!rig.gpu.regs.writes_to(rig.s1(FakeVcn50Regs::kVcpuCntl)).empty() && rig.vcn0.vcpu_running());
  rig.video.stop();
  CHECK(!rig.vcn0.vcpu_running());
}

// --- hang recovery (VideoCodecs 15.5) ------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kTimeout = amd_video::AmdVideoRing::kJobTimeoutUs;

void test_recovery() {
  {
    // A unified ring stalls with three jobs in flight: nothing before the job timeout; then the instance is stopped, powered down and up,
    // started again (DPG through the LMA window), ring-tested; the job it hung on fails, the other two run again and finish.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
    amd_video::AmdVideoRing* ring = rig.video.unified_ring(0);
    rig.doorbells.stall_unified = true;
    amd_video::AmdVideoRingJob job;
    job.ib_address = ring->bus();
    job.ib_dwords = 16;
    uint64_t fences[3] = {};
    for (uint64_t& f : fences) CHECK(ring->submit(job, 0, &f) == amd_video::RingStatus::Ok);
    CHECK(rig.video.check_hangs(kTimeout - 1, &r) == 0 && rig.video.resets() == 0);
    rig.doorbells.stall_unified = false;
    const uint32_t lma_before = rig.vcn0.lma_writes;
    CHECK(rig.video.check_hangs(kTimeout, &r) == 1 && r.step == VideoStep::kNone && rig.video.resets() == 1);
    CHECK(rig.host.count(VideoPower::kVcnDown) == 1 && rig.host.count(VideoPower::kVcnUp) == 2);
    CHECK(rig.vcn0.lma_writes > lma_before && rig.video.vcn_dpg(0) && rig.vcn0.vcpu_running() && rig.video.running());
    CHECK(ring->wait(fences[0], 0) == driver::FenceStatus::Failed);
    CHECK(ring->poll_wait(fences[1], rig.gpu.time, 1'000'000) == driver::FenceStatus::Done);
    CHECK(ring->poll_wait(fences[2], rig.gpu.time, 1'000'000) == driver::FenceStatus::Done && ring->outstanding() == 0);
    // The ring keeps working; JPEG was not touched.
    uint64_t next = 0;
    CHECK(ring->submit(job, kTimeout, &next) == amd_video::RingStatus::Ok);
    CHECK(ring->poll_wait(next, rig.gpu.time, 1'000'000) == driver::FenceStatus::Done);
    CHECK(rig.host.count(VideoPower::kJpegDown) == 0);
    // Explicit resets: of a running instance, not of an absent one.
    uint32_t failed = 7;
    CHECK(rig.video.reset_vcn(0, kTimeout, &r, &failed) == VideoStep::kNone && failed == 0 && rig.video.resets() == 2);
    CHECK(rig.video.reset_vcn(1, kTimeout, &r) == VideoStep::kNotReady && rig.video.reset_vcn(7, kTimeout) == VideoStep::kNotReady);
  }
  {
    // The JPEG ring: the whole block stopped and started again.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
    amd_video::AmdVideoRing* ring = rig.video.jpeg_ring();
    rig.doorbells.stall_jpeg = true;
    amd_video::AmdVideoRingJob job;
    job.ib_address = ring->bus();
    job.ib_dwords = 16;
    uint64_t fences[2] = {};
    for (uint64_t& f : fences) CHECK(ring->submit(job, 0, &f) == amd_video::RingStatus::Ok);
    rig.doorbells.stall_jpeg = false;
    CHECK(rig.video.check_hangs(kTimeout, &r) == 1 && r.step == VideoStep::kNone);
    CHECK(rig.host.count(VideoPower::kJpegDown) == 1 && rig.host.count(VideoPower::kJpegUp) == 2 && rig.host.count(VideoPower::kVcnDown) == 0);
    CHECK(ring->wait(fences[0], 0) == driver::FenceStatus::Failed);
    CHECK(ring->poll_wait(fences[1], rig.gpu.time, 1'000'000) == driver::FenceStatus::Done);
  }
  {
    // The PSP path with JPEG in DPG: both images are loaded again by the restarts.
    Rig rig;
    rig.use_psp();
    VideoInputs in = inputs_one();
    in.psp_load = true;
    in.psp_tmr = 0x0000008000ABC000ull;
    in.jpeg_dpg = true;
    VideoReport r;
    CHECK(rig.video.start(in, &r) == VideoStep::kNone && rig.psp.loads.size() == 2);
    CHECK(rig.video.reset_vcn(0, 0, &r) == VideoStep::kNone && rig.psp.loads.size() == 3 && !rig.psp.loads[2].jpeg);
    CHECK(rig.video.reset_jpeg(0, &r) == VideoStep::kNone && rig.psp.loads.size() == 4 && rig.psp.loads[3].jpeg);
    CHECK(rig.psp.loads[3].bytes == amd_video::kJpegDpgRecords * 8 && rig.video.jpeg_dpg());
    // The PSP refuses the image on the next restart: video stops, the buffers stay until release().
    rig.psp.refuse_at = 4;
    CHECK(rig.video.reset_vcn(0, 0, &r) == VideoStep::kVcnStart && r.engine == amd_video::EngineStatus::LoadFailed);
    CHECK(!rig.video.running() && rig.host.live == 3 && rig.video.reset_jpeg(0, &r) == VideoStep::kNotReady);
    rig.video.release();
    CHECK(rig.clean());
  }
  {
    // The SMU refuses the power-up of the restart: video stops (both tiles down), the step names it.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
    rig.host.refuse_at = static_cast<int>(rig.host.messages.size()) + 1;   // the restart's PowerUpVcn
    rig.host.answer = amd_fw::SmuStatus::Failed;
    CHECK(rig.video.reset_vcn(0, 0, &r) == VideoStep::kPower && r.smu == amd_fw::SmuStatus::Failed && !rig.video.running());
    CHECK(rig.video.unified_ring(0) == nullptr && rig.host.count(VideoPower::kJpegDown) == 1);
    CHECK(rig.video.check_hangs(kTimeout) == 0);
    rig.video.release();
    CHECK(rig.clean());
  }
  {
    // Not running: nothing to recover.
    Rig rig;
    VideoReport r;
    CHECK(rig.video.reset_vcn(0, 0, &r) == VideoStep::kNotReady && rig.video.reset_jpeg(0) == VideoStep::kNotReady);
    CHECK(rig.video.check_hangs(kTimeout) == 0 && rig.host.messages.empty());
  }
}

// --- two instances, harvesting ----------------------------------------------------------------------------------------------------------------------

void test_two_instances() {
  {
    Rig rig;
    VideoInputs in = inputs_one();
    add_second(in);
    VideoReport r;
    CHECK(rig.video.start(in, &r) == VideoStep::kNone && rig.video.instances_running() == 2);
    CHECK(rig.host.messages.size() == 3 && rig.host.messages[1].which == VideoPower::kVcnUp && rig.host.messages[1].instance == 1);
    CHECK(rig.s2a(S2aEntry::kVcn1OrVpe) == s2a_value(0, 0x7, 0x318, 8, 0x7));
    CHECK(((rig.gpu.regs.peek(rig.s1(0x72, 1)) >> 2) & 0x3FFFFFF) == AmdNavi4xVideo::unified_doorbell(1));
    CHECK(rig.doorbells.unified(1) != nullptr && rig.doorbells.unified(1)->ibs == 2);
    CHECK(rig.vcn1.vcpu_running() && rig.host.live == 2);
    CHECK(rig.video.handle_interrupt(iv(ih_client::kVcn1, ih_source::kVcnUnified)) && rig.video.fence_interrupts() == 1);
    rig.video.stop();
    CHECK(rig.host.count(VideoPower::kVcnDown) == 2 && !rig.vcn1.vcpu_running());
    CHECK(((rig.s2a(S2aEntry::kVcn1OrVpe) >> 17) & 0xFF) == 0);
    rig.video.release();
    CHECK(rig.clean());
  }
  {
    // Instance 0 harvested: instance 1 alone, and no JPEG (its block is on instance 0's bases).
    Rig rig;
    VideoInputs in = inputs_one();
    add_second(in);
    in.instance[0].present = false;
    VideoReport r;
    CHECK(rig.video.start(in, &r) == VideoStep::kNone && rig.video.instances_running() == 1);
    CHECK(rig.host.messages.size() == 1 && rig.host.messages[0].instance == 1);
    CHECK(rig.video.jpeg_ring() == nullptr && rig.video.unified_ring(1) != nullptr);
    CHECK(!rig.video.handle_interrupt(iv(ih_client::kVcn, ih_source::kVcnJpeg)));
  }
  {
    // Instance 1 fails its boot: instance 0 (already up) is stopped too.
    Rig rig;
    rig.vcn1.never_boots = true;
    VideoInputs in = inputs_one();
    in.vcn_dpg = false;
    add_second(in);
    VideoReport r;
    CHECK(rig.video.start(in, &r) == VideoStep::kVcnStart && r.instance == 1);
    CHECK(rig.clean() && rig.host.count(VideoPower::kVcnDown) == 2 && !rig.vcn0.vcpu_running());
  }
}

// --- suspend and resume -------------------------------------------------------------------------------------------------------------------------------

void test_suspend_resume() {
  Rig rig;
  VideoReport r;
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
  // A job in flight when the suspend comes is failed.
  amd_video::AmdVideoRing* ring = rig.video.unified_ring(0);
  rig.doorbells.stall_unified = true;
  amd_video::AmdVideoRingJob job;
  job.ib_address = ring->bus();
  job.ib_dwords = 16;
  uint64_t fence = 0;
  CHECK(ring->submit(job, 0, &fence) == amd_video::RingStatus::Ok && ring->outstanding() == 1);
  rig.video.suspend();
  CHECK(rig.video.suspended() && !rig.video.running());
  CHECK(ring->wait(fence, 0) == driver::FenceStatus::Failed && ring->outstanding() == 0);
  CHECK(rig.host.count(VideoPower::kVcnDown) == 1 && rig.host.count(VideoPower::kJpegDown) == 1);
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNotReady);
  rig.doorbells.stall_unified = false;
  CHECK(rig.video.resume(&r) == VideoStep::kNone);
  CHECK(rig.video.running() && !rig.video.suspended() && rig.host.live == 1);
  CHECK(rig.host.count(VideoPower::kVcnUp) == 2 && rig.host.count(VideoPower::kJpegUp) == 2);
  CHECK(rig.vcn0.vcpu_running());
  // A resume that fails leaves video off with everything given back.
  rig.video.suspend();
  rig.vcn0.never_boots = true;
  VideoInputs fixed = inputs_one();
  fixed.vcn_dpg = false;   // the resume takes the static start, whose boot never ends
  CHECK(rig.video.resume(&r, &fixed) == VideoStep::kVcnStart && !rig.video.running() && rig.clean());
}

// --- threads ----------------------------------------------------------------------------------------------------------------------------------------------

void test_threads() {
  Rig rig;
  VideoReport r;
  CHECK(rig.video.start(inputs_one(), &r) == VideoStep::kNone);
  amd_video::AmdVideoRing* ring = rig.video.unified_ring(0);
  std::atomic<bool> go{false};
  std::atomic<uint32_t> handled{0};
  std::vector<std::thread> threads;
  constexpr uint32_t kThreads = 4, kEntries = 2000, kJobs = 40;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      while (!go.load()) {
      }
      for (uint32_t i = 0; i < kEntries; ++i) {
        const uint8_t source = (i + t) % 2 == 0 ? ih_source::kVcnUnified : ih_source::kVcnJpeg;
        handled += rig.video.handle_interrupt(iv(ih_client::kVcn, source)) ? 1 : 0;
      }
    });
  }
  go = true;
  amd_video::AmdVideoRingJob job;
  job.ib_address = ring->bus();
  job.ib_dwords = 16;
  uint32_t done = 0;
  for (uint32_t j = 0; j < kJobs; ++j) {
    uint64_t fence = 0;
    if (ring->submit(job, 0, &fence) != amd_video::RingStatus::Ok) continue;
    if (ring->poll_wait(fence, rig.gpu.time, 1'000'000) == driver::FenceStatus::Done) ++done;
  }
  for (std::thread& t : threads) t.join();
  CHECK(done == kJobs);
  CHECK(handled.load() == kThreads * kEntries && rig.video.fence_interrupts() == kThreads * kEntries);
  CHECK(ring->outstanding() == 0);
}


// --- through the engines (18 step 15) -------------------------------------------------------------------------------------------------------------------

struct BusMaster final : IIhBusMaster {
  bool enable_bus_mastering() override { return true; }
};

// The whole-card rig of AmdNavi4xEnginesTest with a VCN 5.0.0 instance in the discovery table and its model behind the doorbells.
struct CardRig {
  FakeNavi4xGpu gpu;
  drivertest::FakeNavi4xVram vram{64ull << 20};
  DmaArena arena{192ull << 20};
  drivertest::RegisterModel doorbell_bar{"doorbells", 0x1000};
  amd_core::AmdCoreMmio core{gpu.regs, gpu.time};
  BusMaster bus;
  drivertest::FakeNavi4xFirmwareSource firmware;
  FakeNavi4xVcnInstance vcn0{gpu.regs, drivertest::kFakeVcnBase0[1]};
  FakeNavi4xVideoDoorbells video_doorbells{gpu.regs, doorbell_bar};
  amd_core::DiscoveryTable table;
  AmdNavi4xEngines engines;
  drivertest::FakeNavi4xMachine machine;

  CardRig() : engines(gpu.mmio, core, doorbell_bar, vram, arena, bus), machine(gpu, doorbell_bar, [this] { return &engines; }, true) {
    drivertest::arm_navi4x_bringup(gpu);
    drivertest::put_navi4x_firmware(firmware, true);
    machine.attach_smu(vram);
    video_doorbells.install([this] { return engines.video_block(); });
    // The security OS replays the DPG SRAM images (LOAD_IP_FW of VCN0_RAM 0x31 and JPEG_RAM 0x80) into the engine.
    machine.psp->on_command = [this](const drivertest::FakeNavi4xPsp::Command& c, uint32_t*) {
      if (c.id != 6 || c.body.size() < 4 || (c.body[3] != 0x31 && c.body[3] != 0x80)) return;
      ++sram_loads;
      if (c.body[3] != 0x31) return;   // JPEG's records are not modelled
      const uint64_t address = uint64_t{c.body[0]} | uint64_t{c.body[1]} << 32;
      std::vector<std::string> errors;
      const uint32_t* words = machine.gart.map(address, c.body[2], errors);
      if (words != nullptr) vcn0.replay(std::vector<uint32_t>(words, words + c.body[2] / 4));
    };
    table.valid = true;
    table.entry_count = 1;
    amd_core::IpEntry& e = table.entries[0];
    e.hw_id = amd_core::hwid::kUvd;
    e.version = IpVersion{5, 0, 0};
    e.base_count = 2;
    e.base[0] = drivertest::kFakeVcnBase0[0];
    e.base[1] = drivertest::kFakeVcnBase0[1];
    table.vcn.present = true;
    table.vcn.instances = 1;
    table.vcn.instance[0].fuse = amd_core::kVcnFuseAv1Disabled;
  }
  ~CardRig() { engines.stop(); }
  EngineInputs inputs() {
    EngineInputs in;
    in.firmware.chip = Chip::kNavi48;
    in.firmware.sdma = IpVersion{7, 0, 1};
    in.firmware.mp0 = IpVersion{14, 0, 3};
    in.firmware.mp1 = IpVersion{14, 0, 3};
    in.firmware.vcn = IpVersion{5, 0, 0};
    in.firmware.dcn = IpVersion{4, 0, 1};
    in.firmware.device = 0x7550;
    in.firmware.pci_revision = 0xC0;
    in.gc = IpVersion{12, 0, 1};
    in.mp0 = IpVersion{14, 0, 3};
    in.pci_revision = 0xC0;
    in.silicon_revision = 1;
    in.vram_bytes = 16384ull << 20;
    in.doorbell_bus = 0xE0000000ull;
    in.doorbell_bar_bytes = 2ull << 20;
    in.gc_info.present = true;
    in.gc_info.num_se = 4;
    in.gc_info.num_sa_per_se = 2;
    in.gc_info.max_cu_per_sa = 8;
    in.gc_info.num_rb_per_se = 4;
    in.table = &table;
    return in;
  }
  void add_vcn_file() {
    FirmwareName name;
    CHECK(firmware_name(inputs().firmware, Image::kVcn, &name));
    firmware.files[std::string(name.view().data(), name.view().size())] = vcn_file();
  }
  int smu_count(amd_fw::swsmu::Message m) { return machine.smu->count(m); }
  uint32_t sram_loads = 0;
};

void test_engines() {
  using amd_fw::swsmu::Message;
  {
    // No file: the GPU runs without video, and says why.
    CardRig rig;
    EngineReport report;
    CHECK(rig.engines.start(rig.inputs(), rig.firmware, EngineConfig(), &report) == EngineStep::kNone);
    CHECK(rig.engines.video() == nullptr && rig.engines.video_report().step == VideoStep::kAbsent);
    CHECK(rig.smu_count(Message::PowerUpVcn) == 0);
  }
  {
    // The PSP path with the file: the VCN image goes to the PSP, the engines start after the graphics engines.
    CardRig rig;
    rig.add_vcn_file();
    EngineReport report;
    CHECK(rig.engines.start(rig.inputs(), rig.firmware, EngineConfig(), &report) == EngineStep::kNone);
    const VideoReport& v = rig.engines.video_report();
    if (v.step != VideoStep::kNone)
      printf("  video: %s (engine %u ring %u smu %u)\n", video_step_name(v.step), static_cast<unsigned>(v.engine),
             static_cast<unsigned>(v.ring), static_cast<unsigned>(v.smu));
    CHECK(v.step == VideoStep::kNone);
    if (v.step == VideoStep::kNone) {
      CHECK(rig.engines.video() != nullptr && rig.engines.video()->instances_running() == 1);
      CHECK(rig.engines.video()->codec_disable(0) == amd_video::kCodecDisableAv1);
      CHECK(rig.smu_count(Message::PowerUpVcn) == 1 && rig.smu_count(Message::PowerUpJpeg) == 1);
      CHECK(rig.vcn0.vcpu_running());
      // 13.1: VCN in DPG with its SRAM image replayed by the security OS, JPEG too on Navi 48 (GC 12.0.1).
      CHECK(rig.sram_loads == 2 && rig.engines.video()->vcn_dpg(0) && rig.engines.video()->vcn_dpg_sram_bytes(0) != 0);
      CHECK(rig.engines.video()->jpeg_dpg() && rig.engines.video()->jpeg_dpg_sram_bytes() == amd_video::kJpegDpgRecords * 8);
    }
    rig.engines.stop();
    CHECK(rig.engines.video() == nullptr && !rig.vcn0.vcpu_running());
    if (v.step == VideoStep::kNone) CHECK(rig.smu_count(Message::PowerDownVcn) == 1 && rig.smu_count(Message::PowerDownJpeg) == 1);
  }
  {
    // The direct path with the SMU running (dpm): the firmware goes into the VCPU buffer.
    CardRig rig;
    rig.add_vcn_file();
    EngineConfig config;
    config.load = FirmwareLoad::kDirect;
    config.dpm = true;
    EngineReport report;
    const EngineStep step = rig.engines.start(rig.inputs(), rig.firmware, config, &report);
    CHECK(step == EngineStep::kNone);
    const VideoReport& v = rig.engines.video_report();
    if (v.step != VideoStep::kNone) printf("  direct video: %s\n", video_step_name(v.step));
    CHECK(v.step == VideoStep::kNone);
    // No PSP on the direct path: DPG through the LMA window.
    if (v.step == VideoStep::kNone) {
      CHECK(rig.engines.video()->vcn_dpg(0) && rig.engines.video()->vcn_dpg_sram_bytes(0) == 0 && rig.sram_loads == 0);
      CHECK(rig.vcn0.lma_writes > 0 && rig.vcn0.vcpu_running());
    }
    // A suspend stops video with the GPU and a resume brings it back.
    if (step == EngineStep::kNone && v.step == VideoStep::kNone) {
      CHECK(rig.engines.suspend(&report) == EngineStep::kNone && rig.engines.video() == nullptr);
      CHECK(rig.smu_count(Message::PowerDownVcn) == 1);
    }
  }
  {
    // Navi 44 (GC 12.0.0): VCN in DPG, JPEG started statically.
    CardRig rig;
    rig.add_vcn_file();
    EngineInputs in = rig.inputs();
    in.gc = IpVersion{12, 0, 0};
    EngineReport report;
    CHECK(rig.engines.start(in, rig.firmware, EngineConfig(), &report) == EngineStep::kNone);
    CHECK(rig.engines.video() != nullptr);
    if (rig.engines.video() != nullptr) {
      CHECK(rig.engines.video()->vcn_dpg(0) && !rig.engines.video()->jpeg_dpg() && rig.sram_loads == 1);
    }
  }
  {
    // A bad file: video stays off, the GPU runs.
    CardRig rig;
    FirmwareName name;
    CHECK(firmware_name(rig.inputs().firmware, Image::kVcn, &name));
    rig.firmware.files[std::string(name.view().data(), name.view().size())] = std::vector<uint8_t>(8, 0);
    EngineReport report;
    CHECK(rig.engines.start(rig.inputs(), rig.firmware, EngineConfig(), &report) == EngineStep::kNone);
    CHECK(rig.engines.video() == nullptr && rig.engines.video_report().step == VideoStep::kBadFirmware);
  }
}

// H6b: the engines tell the upper interface when video is up and before it goes down, and hand it CPU-visible video memory.
struct FakeClient final : IAmdNavi4xVideoClient {
  int ups = 0, downs = 0, refused = 0;
  uint64_t bytes = 4ull << 20;
  VideoWorkMemory memory;
  IAmdNavi4xVideoWork* work = nullptr;
  uint32_t instance = kMaxVcnInstances;
  bool up = false, expect_memory = true, got_memory = false;
  void video_up(AmdNavi4xVideo& video, IAmdNavi4xVideoWork& w) override {
    ++ups;
    up = true;
    work = &w;
    instance = video.codec_instance();
    CHECK(video.unified_ring(instance) != nullptr);
    // Too large, not a multiple of the alignment, zero: refused with nothing taken.
    VideoWorkMemory none;
    refused += !w.allocate_video_work(1ull << 40, &none) && !none.valid();
    refused += !w.allocate_video_work(kVideoWorkAlignment + 4096, &none) && !none.valid();
    refused += !w.allocate_video_work(0, &none) && !none.valid();
    got_memory = w.allocate_video_work(bytes, &memory);
    CHECK(got_memory == expect_memory);
  }
  void video_down() override {
    if (!up) return;
    ++downs;
    up = false;
    if (work) work->release_video_work(memory);
  }
  IVideoCodecDevice* codec_device() override { return nullptr; }
};

void test_engines_client() {
  FakeClient client;
  CardRig rig;
  rig.add_vcn_file();
  rig.engines.set_video_client(&client);
  struct NoMapper final : IRegisterMapper {
    bool map_registers(uint64_t, uint64_t, MmioRegion*) override { return false; }
  } mapper;   // never called by the engines: only handed to the client
  EngineInputs in = rig.inputs();
  in.video_mapper = &mapper;
  in.aperture_physical = 0xC000'0000ull;
  EngineReport report;
  CHECK(rig.engines.start(in, rig.firmware, EngineConfig(), &report) == EngineStep::kNone);
  CHECK(rig.engines.video_report().step == VideoStep::kNone);
  CHECK(client.ups == 1 && client.downs == 0 && client.instance == 0 && client.refused == 3);
  const MemoryPlan& plan = rig.engines.memory().plan();
  CHECK(client.memory.valid() && client.memory.bytes == client.bytes && client.memory.mapper == in.video_mapper);
  CHECK(client.memory.vram_offset % kVideoWorkAlignment == 0);
  CHECK(client.memory.vram_offset >= EngineConfig().reserved_vram);   // above the pre-OS frame buffer
  CHECK(client.memory.vram_offset + client.memory.bytes <= plan.visible_bytes);
  CHECK(client.memory.gpu == plan.mc.vram_start + client.memory.vram_offset);
  CHECK(client.memory.physical == in.aperture_physical + client.memory.vram_offset);
  CHECK(rig.engines.video_work_bytes() == client.bytes);
  // Suspend: down before the engines stop, the memory back; resume: up again with fresh memory.
  CHECK(rig.engines.suspend(&report) == EngineStep::kNone);
  CHECK(client.downs == 1 && rig.engines.video_work_bytes() == 0);
  rig.machine.restart_mes();   // the MES model forgets its pipes across the sleep, as the hardware does
  CHECK(rig.engines.resume(&report) == EngineStep::kNone);
  CHECK(client.ups == 2 && client.memory.valid() && rig.engines.video_work_bytes() == client.bytes);
  // A VCN reset of the interface's instance: down, then up.
  AmdNavi4xVideo* video = rig.engines.video();
  CHECK(video != nullptr);
  if (video != nullptr) {
    CHECK(video->reset_vcn(0, rig.gpu.time.now_us()) == VideoStep::kNone);
    CHECK(client.downs == 2 && client.ups == 3 && rig.engines.video_work_bytes() == client.bytes);
  }
  rig.engines.stop();
  CHECK(client.downs == 3 && rig.engines.video_work_bytes() == 0);
  {
    // Without a mapper the engines hand out no work memory.
    FakeClient c2;
    c2.expect_memory = false;
    CardRig r2;
    r2.add_vcn_file();
    r2.engines.set_video_client(&c2);
    CHECK(r2.engines.start(r2.inputs(), r2.firmware, EngineConfig(), &report) == EngineStep::kNone);
    CHECK(c2.ups == 1 && !c2.got_memory && !c2.memory.valid());
    r2.engines.stop();
  }
}

}  // namespace

int main() {
  test_doorbells_and_names();
  test_firmware();
  test_bring_up_direct();
  test_psp_path();
  test_absent();
  test_failures();
  test_two_instances();
  test_dpg_lma();
  test_dpg_psp();
  test_dpg_jpeg_lma();
  test_dpg_failures();
  test_dpg_two_instances();
  test_static_start();
  test_recovery();
  test_suspend_resume();
  test_threads();
  test_engines_client();
  test_engines();
  if (g_failed) {
    printf("AmdNavi4xVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xVideoTest: all passed\n");
  return 0;
}
