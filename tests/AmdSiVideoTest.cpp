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
// Host test of the UVD and VCE engines (docs/Hardware/AMD/SouthernSeaIslands.md 13.1, 14.2; VideoCodecs.md 7.2, 7.5, 9.1, 18) against
// FakeAmdSiGpu, the GART of AmdSiGart over FakeAmdSiVram, DmaArena memory and the engine model of FakeAmdSiVideo.hpp. Covered: UVD 3.1 + VCE
// 1.0 (Tahiti), UVD 4.2 + VCE 2.0 (Bonaire, Kaveri), chips without an engine (Oland, Hainan); the block placement and the firmware copies,
// the windows, the ring tests, the IB tests with their messages, packets and fences, the interrupts, a restart, and the failures: missing
// and bad firmware, a VCE 1.0 image without the chip's entry, the clocks, the boot, the key and signature checks, stalled rings, dropped
// fences, a GART above 4 GiB, allocation failures, a dead device and a VCE that stays busy at its stop.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdSiFirmware.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVideo.hpp"
#include "FakeAmdSiVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideo.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

using namespace hardware::amd_si;
namespace av = hardware::amd_video;
using amdsitest::FakeAmdSiGpu;
using amdsitest::FakeAmdSiVideo;
using amdsitest::FakeAmdSiVram;
using amdsitest::FirmwareBytes;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kUvdKey = 0x5A5A0001u;
constexpr uint32_t kVceKey = 0x00000077u;

class FakeClocks final : public IAmdSiVideoClockControl {
 public:
  VideoClockResult set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    uvd.push_back({vclk, dclk});
    VideoClockResult r;
    r.status = fail ? VideoClockStatus::StatusTimeout : VideoClockStatus::Done;
    return r;
  }
  VideoClockResult set_vce_clocks(uint32_t evclk, uint32_t ecclk) override {
    vce.push_back({evclk, ecclk});
    VideoClockResult r;
    r.status = fail ? VideoClockStatus::StatusTimeout : VideoClockStatus::Done;
    return r;
  }
  std::vector<std::pair<uint32_t, uint32_t>> uvd, vce;
  bool fail = false;
};

// UVD: an 8.2 container whose microcode carries the key-select length at 208 and the key after it (VideoCodecs.md 8.2, UVD 3.1).
FirmwareBytes uvd_file(uint32_t key) {
  FirmwareBytes b = amdsitest::firmware_container({}, 512, (1u << 24) | (0x40u << 8), 0x11000000);
  amdsitest::firmware_put32(b, 0x100 + 208, 16);
  amdsitest::firmware_put32(b, 0x100 + 208 + 16, key);
  return b;
}
// VCE 2.0: the image is everything from the array offset to the end.
FirmwareBytes vce2_file() { return amdsitest::firmware_container({}, 1024, (50u << 24) | (36u << 16), 0x22000000); }
// VCE 1.0: offset, length, number, the entries {chip id, keyselect, nonce, sigval}, the firmware at 332.
FirmwareBytes vce1_file(uint32_t chip_id) {
  std::vector<uint32_t> words(332 / 4 + 256, 0);
  words[1] = 64;   // length
  words[2] = 2;
  words[3] = 0x01000099u;   // another chip's entry first
  words[4] = 0x11;
  words[3 + 10] = chip_id;
  words[4 + 10] = kVceKey;
  for (uint32_t i = 0; i < 4; ++i) words[5 + 10 + i] = 0xA0A0A0A0u + i;   // nonce
  for (uint32_t i = 332 / 4; i < words.size(); ++i) words[i] = 0x33000000u + i;
  FirmwareBytes b = amdsitest::firmware_container({}, static_cast<uint32_t>(words.size()), (40u << 24) | (6u << 16), 0);
  for (uint32_t i = 0; i < words.size(); ++i) amdsitest::firmware_put32(b, 0x100 + 4ull * i, words[i]);
  return b;
}

struct Rig {
  explicit Rig(Chip chip, uint64_t gart_start = 0x40000000ull)
      : chip(chip),
        info(chip_info(chip)),
        gpu(is_gfx7(info) ? Gen::Gfx7 : Gen::Gfx6),
        access(gpu.bar, info.generation, time),
        vm(access, chip),
        window(0, 4 << 20),
        vram(window, 0, 1ull << 30),
        gart(vram, vm),
        gating(access, chip, gating_features(chip, GatingDriver::Amdgpu)),
        model(gpu, window, is_gfx7(info)) {
    if (!vram.reset(0x10000) || !gart.create(gart_start, 64 << 20)) abort();
    gpu.bar.poke(0x153C, gart.table() >> 12);
    gpu.bar.poke(0x155C, gart_start >> 12);
    const std::string prefix = std::string("amdgpu/") + info.firmware;
    if (has_uvd(info)) files.add(prefix + "_uvd.bin", uvd_file(kUvdKey));
    if (has_vce(info)) {
      if (is_gfx7(info)) files.add(prefix + "_vce.bin", vce2_file());
      else files.add("amdgpu/vce_1_0_0.bin", vce1_file(chip == Chip::Tahiti ? 0x01000014u : chip == Chip::CapeVerde ? 0x01000015u : 0x01000016u));
    }
    source = files.source();
  }
  std::unique_ptr<AmdSiVideo> make(bool with_firmware = true) {
    VideoSetup s;
    s.access = &access;
    s.info = &info;
    s.chip = chip;
    s.allocator = &arena;
    s.gart = &gart;
    s.firmware = with_firmware ? &source : nullptr;
    s.clocks = &clocks;
    s.gating = &gating;
    s.gb_addr_config = 0x12011003;
    auto video = std::make_unique<AmdSiVideo>(s);
    AmdSiVideo* raw = video.get();
    model.on_interrupt = [raw](uint32_t source, uint32_t data) { raw->video_interrupt(source == 124 ? IhSource::Uvd : IhSource::Vce, data); };
    return video;
  }
  // Rebuilds the source after the files changed.
  void refresh() { source = files.source(); }
  bool mapped(uint64_t gpu_address) {
    uint64_t entry = 0;
    return gart.entry(gpu_address, &entry) && entry != 0;
  }

  Chip chip;
  const ChipInfo& info;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiVm vm;
  FakeAmdSiVram window;
  AmdSiVram vram;
  AmdSiGart gart;
  AmdSiGating gating;
  FakeAmdSiVideo model;
  FakeClocks clocks;
  drivertest::DmaArena arena;
  amdsitest::FirmwareFiles files;
  hardware::driver::MemoryFirmwareSource source = files.source();
};

uint32_t device_word(Rig& rig, uint64_t gpu_address) {
  uint8_t* p = rig.model.translate(gpu_address);
  if (!p) return 0xBAD0BAD0u;
  uint32_t w = 0;
  memcpy(&w, p, 4);
  return w;
}

// --- bring-up --------------------------------------------------------------------------------------------------------------------------

void test_tahiti() {
  Rig rig(Chip::Tahiti);
  auto video = rig.make();
  CHECK(video->start());
  CHECK(video->uvd_running());
  CHECK(video->vce_running());
  CHECK(video->uvd_model() == av::UvdModel::Uvd31);
  CHECK(video->vce_model() == av::VceModel::Vce10);
  // I2a's boot clocks: UVD 3.1 53300 / 40000; VCE 53300 / 40000.
  CHECK(rig.clocks.uvd.size() == 1 && rig.clocks.uvd[0].first == 53300 && rig.clocks.uvd[0].second == 40000);
  CHECK(rig.clocks.vce.size() == 1 && rig.clocks.vce[0].first == 53300 && rig.clocks.vce[0].second == 40000);
  // UVD block: GART-mapped, aligned to its power-of-two size (inside one 256 MiB segment), below 4 GiB.
  const VideoEngineReport& u = video->uvd();
  CHECK(u.block_gpu >= 0x40000000ull && u.block_gpu + u.block_bytes <= 0x44000000ull);
  uint64_t pow2 = 4096;
  while (pow2 < u.block_bytes) pow2 <<= 1;
  CHECK_EQ(u.block_gpu & (pow2 - 1), 0);
  CHECK(rig.mapped(u.block_gpu));
  // The microcode copied to offset 0 of the VCPU buffer; window 0 at 256 (absolute, >> 3); the key select validated once.
  CHECK_EQ(device_word(rig, u.block_gpu), 0x11000000u);
  CHECK_EQ(device_word(rig, u.block_gpu + 208 + 16), kUvdKey);
  CHECK_EQ(rig.gpu.bar.peek(0x3D82 * 4), (u.block_gpu + 256) >> 3);
  CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdFwStart).size(), 1);
  CHECK_EQ(rig.gpu.bar.peek(FakeAmdSiVideo::kUvdFwStart), kUvdKey);
  CHECK_EQ(rig.gpu.bar.peek(0x3BD3 * 4), 0x12011003u);   // UVD_UDEC_ADDR_CONFIG
  // Ring test: UVD_CONTEXT_ID seeded, then 0xDEADBEEF from the ring; the IB test's create and destroy messages with handle 1.
  CHECK_EQ(u.ring_test_value, av::kDecodeRingTestValue);
  CHECK(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdContextId).size() >= 1);
  CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdContextId)[0], av::kRingTestSeed);
  const auto messages = rig.model.uvd_messages();
  CHECK_EQ(messages.size(), 2);
  if (messages.size() == 2) {
    CHECK_EQ(messages[0].type, 0);
    CHECK_EQ(messages[1].type, 2);
    CHECK_EQ(messages[0].handle, 1);
    CHECK_EQ(messages[0].size, 0xDE4);
  }
  CHECK_EQ(u.fences, 2);
  CHECK_EQ(rig.model.uvd_fences.load(), 2);
  CHECK_EQ(rig.model.uvd_faults.load(), 0);
  CHECK_EQ(video->uvd_interrupts(), 2);   // source 124 after each fence
  // The semaphore set-up through the ring (7.2).
  CHECK_EQ(rig.gpu.bar.peek(0x3D00 * 4), 3);   // UVD_SEMA_CNTL
  // VCE 1.0: 32 KiB (here power-of-two) aligned below 4 GiB, the signature entry's key select, both rings tested, the session packets.
  const VideoEngineReport& v = video->vce();
  CHECK_EQ(v.block_gpu & 0x7FFF, 0);
  CHECK(v.block_gpu + v.block_bytes <= (1ull << 32));
  CHECK_EQ(rig.gpu.bar.peek(FakeAmdSiVideo::kVceKeysel), kVceKey);
  CHECK_EQ(device_word(rig, v.block_gpu + 256), 0x33000000u + 332 / 4);   // the firmware after the table, at 256
  CHECK_EQ(rig.model.vce_ends.load(), 2 + 2);                              // two ring tests, two fences with END
  const auto packets = rig.model.vce_packets();
  bool create = false, destroy = false, session = false;
  for (const auto& p : packets) {
    create |= p.id == av::kVceCreate;
    destroy |= p.id == av::kVceDestroy;
    session |= p.id == av::kVceSession && p.handle == 1;
    CHECK_EQ(p.ring, 0);
  }
  CHECK(create && destroy && session);
  CHECK_EQ(v.fences, 2);
  CHECK_EQ(rig.model.vce_faults.load(), 0);
  CHECK_EQ(video->vce_interrupts(0), 0);   // GFX6 has no source 167
  const uint64_t uvd_block = u.block_gpu, vce_block = v.block_gpu;
  video->stop();
  CHECK(!video->uvd_running() && !video->vce_running());
  CHECK(!rig.mapped(uvd_block));
  CHECK(!rig.mapped(vce_block));
  // 7.2 stop: the VCPU in reset, its clock off.
  CHECK((rig.gpu.bar.peek(FakeAmdSiVideo::kUvdSoftReset) & 0x8) != 0);
  CHECK((rig.gpu.bar.peek(FakeAmdSiVideo::kUvdVcpuCntl) & (1u << 9)) == 0);
  CHECK((rig.gpu.bar.peek(FakeAmdSiVideo::kVceVcpuCntl) & 1) == 0);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  // A second start (resume): the validated key is not checked again (quirk 1), the engines run again.
  CHECK(video->start());
  CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdFwStart).size(), 1);
  CHECK(video->uvd_running() && video->vce_running());
  video.reset();
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK_EQ(rig.arena.live_heap_allocations(), 0);
}

void test_bonaire() {
  Rig rig(Chip::Bonaire);
  auto video = rig.make();
  CHECK(video->start());
  CHECK(video->uvd_model() == av::UvdModel::Uvd42);
  CHECK(video->vce_model() == av::VceModel::Vce20);
  CHECK(rig.clocks.uvd.size() == 1 && rig.clocks.uvd[0].first == 10000 && rig.clocks.uvd[0].second == 10000);
  // UVD 4.2 reports ungated (CURRENT_PG_STATUS bit 2 clear): no PGFSM request at the start.
  CHECK(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).empty());
  CHECK_EQ(video->uvd().fences, 2);
  CHECK_EQ(video->uvd_interrupts(), 2);
  // VCE 2.0: the image at offset 0, the 40-bit BAR, both rings, the trap of each fence on source 167 ring 0.
  const VideoEngineReport& v = video->vce();
  CHECK_EQ(device_word(rig, v.block_gpu), 0x22000000u);
  CHECK_EQ(rig.gpu.bar.peek(0x8517 * 4), v.block_gpu >> 8);
  CHECK_EQ(v.fences, 2);
  CHECK_EQ(video->vce_interrupts(0), 2);
  CHECK_EQ(video->vce_interrupts(1), 0);
  CHECK_EQ(video->stray_interrupts(), 0);
  rig.gpu.bar.clear_log();
  video->stop();
  // VCE ungated before its stop (VCE_CGTT_CLK_OVERRIDE), UVD power-gated after (PGFSM power-down request).
  CHECK(!rig.gpu.bar.writes_to(0x81E8 * 4).empty());
  CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).size(), 1);
  if (!rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).empty()) CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm)[0], av::kUvdPgfsmGate);
  // Start again with the SMC reporting the gate: the ungate request first.
  rig.gpu.smc_poke(kCurrentPgStatus, kCurrentPgStatusUvd);
  rig.gpu.bar.clear_log();
  CHECK(video->start());
  CHECK(!rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).empty());
  if (!rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).empty()) CHECK_EQ(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm)[0], av::kUvdPgfsmUngate);
}

void test_kaveri_apu_status() {
  Rig rig(Chip::Kaveri);
  rig.gpu.smc_poke(kCurrentPgStatusApu, kCurrentPgStatusUvd);   // the APU's CURRENT_PG_STATUS
  auto video = rig.make();
  CHECK(video->start());
  CHECK(!rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdPgfsm).empty());
  CHECK(video->uvd_running() && video->vce_running());
}

void test_chips_without_engines() {
  {
    Rig rig(Chip::Hainan);
    auto video = rig.make();
    CHECK(video->start());
    CHECK(video->uvd().status == VideoStatus::NoEngine);
    CHECK(video->vce().status == VideoStatus::NoEngine);
    CHECK(rig.clocks.uvd.empty() && rig.clocks.vce.empty());
  }
  {
    Rig rig(Chip::Oland);
    auto video = rig.make();
    CHECK(video->start());
    CHECK(video->uvd_running());
    CHECK(video->vce().status == VideoStatus::NoEngine);
  }
  CHECK(si_uvd_model(chip_info(Chip::Pitcairn)) == av::UvdModel::Uvd31);
  CHECK(si_vce_model(chip_info(Chip::Hawaii)) == av::VceModel::Vce20);
  CHECK(video_chip(Chip::CapeVerde) == av::Chip::Verde);
  CHECK(video_chip(Chip::Count) == av::Chip::Count);
  CHECK(strcmp(video_status_name(VideoStatus::IbTestFailed), "IB test failed") == 0);
}

// --- failures --------------------------------------------------------------------------------------------------------------------------

void test_missing_and_bad_firmware() {
  {
    Rig rig(Chip::Tahiti);
    auto video = rig.make(false);
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::NoFirmware);
    CHECK(video->vce().status == VideoStatus::NoFirmware);
    CHECK(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdVcpuCntl).empty());
    CHECK(rig.clocks.uvd.empty());
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {
    Rig rig(Chip::Tahiti);
    rig.files = amdsitest::FirmwareFiles{};
    FirmwareBytes bad = uvd_file(kUvdKey);
    bad.resize(40);   // the header claims more than the file holds
    rig.files.add("amdgpu/tahiti_uvd.bin", bad);
    rig.files.add("amdgpu/vce_1_0_0.bin", vce1_file(0x01000099u));   // no entry for Tahiti
    rig.refresh();
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::BadFirmware);
    CHECK(video->uvd().firmware != av::FirmwareError::None);
    CHECK(video->vce().status == VideoStatus::BadFirmware);
    CHECK(video->vce().firmware == av::FirmwareError::NoChipEntry);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {
    // UVD 3.1 microcode too short to carry the key select.
    Rig rig(Chip::Pitcairn);
    rig.files = amdsitest::FirmwareFiles{};
    rig.files.add("amdgpu/pitcairn_uvd.bin", amdsitest::firmware_container({}, 16, 1u << 24, 0x100));
    rig.refresh();
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::BadFirmware);
    CHECK(video->vce().status == VideoStatus::NoFirmware);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
}

void test_clock_failure() {
  Rig rig(Chip::Bonaire);
  rig.clocks.fail = true;
  auto video = rig.make();
  CHECK(!video->start());
  CHECK(video->uvd().status == VideoStatus::ClockFailed);
  CHECK(video->uvd().clocks == VideoClockStatus::StatusTimeout);
  CHECK(video->vce().status == VideoStatus::ClockFailed);
  CHECK(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdVcpuCntl).empty());
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_boot_and_key_failures() {
  {
    Rig rig(Chip::Tahiti);
    rig.model.uvd_no_boot = true;
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::EngineFailed);
    CHECK(video->uvd().engine == av::EngineStatus::BootTimeout);
    CHECK_EQ(rig.arena.live_device_allocations(), 1);   // only the VCE block: the UVD one was given back
    CHECK(video->vce_running());   // the other engine is not affected
  }
  {
    Rig rig(Chip::Tahiti);
    rig.model.uvd_key_reject = true;
    rig.model.vce_signature_reject = true;
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().engine == av::EngineStatus::FirmwareRejected);
    CHECK(video->vce().engine == av::EngineStatus::FirmwareRejected);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {
    Rig rig(Chip::Hawaii);
    rig.model.vce_no_boot = true;
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd_running());
    CHECK(video->vce().status == VideoStatus::EngineFailed);
    CHECK(video->vce().engine == av::EngineStatus::BootTimeout);
    CHECK(!rig.mapped(video->vce().block_gpu));
  }
}

void test_ring_and_ib_failures() {
  {
    Rig rig(Chip::Tahiti);
    rig.model.uvd_stalled = true;
    rig.model.vce_stalled = true;
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::RingTestFailed);
    CHECK_EQ(video->uvd().ring_test_value, av::kRingTestSeed);
    CHECK(video->vce().status == VideoStatus::RingTestFailed);
    CHECK_EQ(video->vce().failed_ring, 0);
    // Stopped again and given back.
    CHECK((rig.gpu.bar.peek(FakeAmdSiVideo::kUvdSoftReset) & 0x8) != 0);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {
    Rig rig(Chip::Bonaire);
    rig.model.uvd_drop_fence = true;
    rig.model.vce_drop_fence = true;
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::IbTestFailed);
    CHECK(video->vce().status == VideoStatus::IbTestFailed);
    CHECK_EQ(video->uvd().fences, 0);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    // The fault cleared, a new start works.
    rig.model.uvd_drop_fence = false;
    rig.model.vce_drop_fence = false;
    CHECK(video->start());
  }
}

void test_gart_above_4g() {
  Rig rig(Chip::Bonaire, 0x100000000ull);
  auto video = rig.make();
  CHECK(!video->start());
  CHECK(video->uvd().status == VideoStatus::AddressRange);
  CHECK(video->vce().status == VideoStatus::AddressRange);
  CHECK(rig.gpu.bar.writes_to(FakeAmdSiVideo::kUvdVcpuCntl).empty());
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_allocation_failures() {
  for (uint32_t n = 0; n < 6; ++n) {
    Rig rig(Chip::Tahiti);
    auto video = rig.make();
    rig.arena.fail_after(n);
    const bool ok = video->start();
    rig.arena.clear_failures();
    CHECK(video->uvd().status != VideoStatus::Off);
    if (!ok) {
      CHECK(video->uvd().status == VideoStatus::NoMemory || video->vce().status == VideoStatus::NoMemory ||
            video->uvd().status == VideoStatus::NoFirmware || video->vce().status == VideoStatus::NoFirmware);
    }
    video->stop();
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    CHECK(video->start());
  }
  // A GART range that is full.
  Rig rig(Chip::Bonaire);
  std::vector<uint64_t> taken;
  for (;;) {
    const Optional<uint64_t> g = rig.gart.map_buffer(0x1000, 4 << 20, true);
    if (!g.has_value()) break;
    taken.push_back(g.value());
  }
  auto video = rig.make();
  CHECK(!video->start());
  CHECK(video->uvd().status == VideoStatus::NoMemory);
  CHECK(video->vce().status == VideoStatus::NoMemory);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_dead_device() {
  {
    Rig rig(Chip::Bonaire);
    rig.gpu.bar.set_dead(true);
    auto video = rig.make();
    CHECK(!video->start());
    CHECK(video->uvd().status == VideoStatus::EngineFailed);
    CHECK(video->vce().status == VideoStatus::EngineFailed);
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
  {
    // Gone after the start: the stop polls end (VCE reports busy and keeps its block until the object goes).
    Rig rig(Chip::Bonaire);
    auto video = rig.make();
    CHECK(video->start());
    rig.gpu.bar.set_dead(true);
    video->stop();
    CHECK(!video->uvd_running() && !video->vce_running());
    CHECK(video->vce_retained());
    CHECK(video->vce().engine == av::EngineStatus::Busy);
    CHECK(video->start() == false);
    video.reset();
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
  }
}

void test_vce_busy_at_stop() {
  Rig rig(Chip::Tahiti);
  auto video = rig.make();
  CHECK(video->start());
  rig.gpu.bar.poke(0xEC4, kSrbmStatus2VceBusy);   // SRBM_STATUS2.VCE_BUSY stays set
  const uint64_t block = video->vce().block_gpu;
  video->stop();
  CHECK(video->vce_retained());
  CHECK(rig.mapped(block));
  CHECK(!rig.mapped(video->uvd().block_gpu) || video->uvd().block_gpu == 0);
  CHECK(!video->start());
  CHECK(video->vce().status == VideoStatus::EngineFailed);
  CHECK(video->uvd_running());
  video.reset();
  CHECK(!rig.mapped(block));
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_interrupt_counters() {
  Rig rig(Chip::Bonaire);
  auto video = rig.make(false);
  video->video_interrupt(IhSource::Uvd, 0);
  video->video_interrupt(IhSource::Vce, 1);
  video->video_interrupt(IhSource::Vce, 7);
  video->video_interrupt(IhSource::ThermalLowToHigh, 0);
  CHECK_EQ(video->uvd_interrupts(), 1);
  CHECK_EQ(video->vce_interrupts(1), 1);
  CHECK_EQ(video->vce_interrupts(2), 0);
  CHECK_EQ(video->stray_interrupts(), 2);
  // From several threads at once.
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 1000; ++i) video->video_interrupt(IhSource::Vce, 0);
    });
  for (auto& t : threads) t.join();
  CHECK_EQ(video->vce_interrupts(0), 4000);
}

}  // namespace

int main() {
  test_tahiti();
  test_bonaire();
  test_kaveri_apu_status();
  test_chips_without_engines();
  test_missing_and_bad_firmware();
  test_clock_failure();
  test_boot_and_key_failures();
  test_ring_and_ib_failures();
  test_gart_above_4g();
  test_allocation_failures();
  test_dead_device();
  test_vce_busy_at_stop();
  test_interrupt_counters();
  if (g_failed) {
    printf("AmdSiVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiVideoTest: all passed\n");
  return 0;
}
