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

// Host test of the UVD 7 bring-up of Vega 10, Vega 12 (UVD 7.0) and Vega 20 (UVD 7.2, two instances), docs/Hardware/AMD/Vega.md 13.2 and
// 18 step 9, VideoCodecs.md 4.2, 4.3, 7.1, 7.4, 8.3, 9.2, 18.6 and VideoCodecs.Sequences.md 3, against the UVD model of
// tests/FakeAmdGfx9Uvd.hpp, through AmdGfx9Video as the device runs it: the windows with the PSP-loaded image of each instance, the
// rings, every ring test, the order of Sequences 3 across two instances, a harvested instance, the stop, the kept buffers of a suspend,
// the IH routing of both clients; and every failure: no image, a bad image, old firmware, a second instance the PSP did not load, both
// instances harvested, a fuse that reads all-ones, each allocation, a VCPU that never boots (on either instance), each ring that never
// runs, a second start.
#include <stdio.h>
#include "FakeAmdGfx9Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Video.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Uvd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kTmr[2] = {0x0000F40000200000ull, 0x0000F40000300000ull};   // where the "PSP" placed UVD and UVD1
constexpr uint32_t kUcode = 0x3F000;
constexpr uint32_t kGbAddrConfig = 0x2A114042;
constexpr uint32_t kVersion180 = (1u << 24) | (0x50u << 8) | 0x01;   // 8.3: major 1, minor 0x50 (1.80), family 1
constexpr uint32_t kVersion179 = (1u << 24) | (0x4Fu << 8) | 0x01;   // 1.79: 10 sessions

VideoInputs inputs_for(Chip chip) {
  VideoInputs in;
  in.chip = chip;
  in.gb_addr_config = kGbAddrConfig;
  in.psp_uvd_address[0] = kTmr[0];
  if (chip == Chip::kVega20) in.psp_uvd_address[1] = kTmr[1];
  in.uvd_ucode_bytes = kUcode;
  in.uvd_version = kVersion180;
  return in;
}

uint64_t pair(const FakeAmdGfx9Uvd& m, uint32_t i, uint32_t low, uint32_t high) {
  return m.peek(i, low) | (uint64_t{m.peek(i, high)} << 32);
}

// The index of the first write to `offset` in the model's write log (or ~0).
uint64_t first_write(const FakeAmdGfx9Uvd& m, uint64_t offset) {
  const std::vector<drivertest::RegisterModel::Write> all = m.bar.writes();
  for (uint64_t k = 0; k < all.size(); ++k) {
    if (all[k].offset == offset) return k;
  }
  return ~uint64_t{0};
}

void test_chips_and_routes() {
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    const bool vega = chip == Chip::kVega10 || chip == Chip::kVega12 || chip == Chip::kVega20;
    CHECK(uvd7_chip(chip) == vega);
    CHECK_EQ(uvd7_instance_count(chip), vega ? (chip == Chip::kVega20 ? 2 : 1) : 0);
  }
  CHECK(uvd7_version(Chip::kVega10) == (amd_video::IpVersion{7, 0, 0}));
  CHECK(uvd7_version(Chip::kVega12) == (amd_video::IpVersion{7, 0, 0}));
  CHECK(uvd7_version(Chip::kVega20) == (amd_video::IpVersion{7, 2, 0}));
  CHECK(!uvd7_version(Chip::kRaven).present());
  // 4.3: client UVD (0x10) is instance 0, UVD1 (0x0E) instance 1; 124 decode, 119 + i encode ring i.
  amd_core::IvEntry iv;
  iv.client = kIhClientUvd;
  iv.source = 124;
  Optional<UvdRoute> route = route_uvd_interrupt(Chip::kVega10, iv);
  CHECK(route.has_value() && route->instance == 0 && route->ring == VideoRing::kDecode);
  iv.source = 119;
  route = route_uvd_interrupt(Chip::kVega10, iv);
  CHECK(route.has_value() && route->instance == 0 && route->ring == VideoRing::kEncode0);
  iv.source = 120;
  route = route_uvd_interrupt(Chip::kVega12, iv);
  CHECK(route.has_value() && route->instance == 0 && route->ring == VideoRing::kEncode1);
  iv.source = 126;   // the JPEG 1.0 source of VCN 1.0: not UVD
  CHECK(!route_uvd_interrupt(Chip::kVega10, iv).has_value());
  iv.source = 121;   // no third encode ring
  CHECK(!route_uvd_interrupt(Chip::kVega10, iv).has_value());
  iv.client = kIhClientUvd1;
  iv.source = 124;
  CHECK(!route_uvd_interrupt(Chip::kVega10, iv).has_value());   // Vega 10 has one instance
  route = route_uvd_interrupt(Chip::kVega20, iv);
  CHECK(route.has_value() && route->instance == 1 && route->ring == VideoRing::kDecode);
  iv.source = 120;
  route = route_uvd_interrupt(Chip::kVega20, iv);
  CHECK(route.has_value() && route->instance == 1 && route->ring == VideoRing::kEncode1);
  iv.client = kIhClientUvd;
  iv.source = 124;
  CHECK(!route_uvd_interrupt(Chip::kRaven, iv).has_value());   // VCN 1.0 is routed by route_video_interrupt
  iv.client = 0x0A;
  CHECK(!route_uvd_interrupt(Chip::kVega20, iv).has_value());
  for (uint32_t s = 0; s <= static_cast<uint32_t>(VideoStep::kUvdStart); ++s) CHECK(video_step_name(static_cast<VideoStep>(s))[0] != '?');
}

// The registers one started instance holds (VideoCodecs.md 9.2 for UVD 7, Sequences 3).
void check_instance(FakeAmdGfx9Uvd& m, const AmdGfx9Video& video, uint32_t i) {
  const amd_video::AmdVideoUvd7Config& c = video.uvd().config(i);
  // Window 0 at the PSP's TMR address of this instance's ID, offset 0; the firmware window size page_align(ucode + 8) - 256.
  CHECK_EQ(pair(m, i, 0x45F, 0x45E), kTmr[i]);
  CHECK_EQ(m.peek(i, 0x582), 0);
  CHECK_EQ(m.peek(i, 0x583), ((kUcode + 8 + 4095) & ~4095u) - 256);
  // The heap at the start of the VCPU buffer (no firmware part with the PSP), then the stack with 40 sessions.
  CHECK(c.vcpu_buffer != 0);
  CHECK_EQ(pair(m, i, 0x3EC, 0x3ED), c.vcpu_buffer);
  CHECK_EQ(m.peek(i, 0x584), 1u << 21);
  CHECK_EQ(m.peek(i, 0x585), 256 * 1024);
  CHECK_EQ(pair(m, i, 0x3F0, 0x3F1), c.vcpu_buffer + 256 * 1024);
  CHECK_EQ(m.peek(i, 0x586), 2u << 21);
  CHECK_EQ(m.peek(i, 0x587), 200 * 1024 + 50 * 1024 * 40);
  CHECK_EQ(m.peek(i, 0x538), 40);   // UVD_GP_SCRATCH4: the session count
  // GB_ADDR_CONFIG in the three UDEC address registers.
  CHECK_EQ(m.peek(i, 0x3D3), kGbAddrConfig);
  CHECK_EQ(m.peek(i, 0x3D4), kGbAddrConfig);
  CHECK_EQ(m.peek(i, 0x3D5), kGbAddrConfig);
  CHECK_EQ(m.peek(i, 0x566), amd_video::kUvd7LmiCtrl);
  CHECK_EQ(m.peek(i, 0xC4) & 4, 0);   // UVD_POWER_STATUS.UVD_PG_MODE = 0: DPG off
  // The decode ring: its BAR, RB_BUFSZ = log2(2048) = 11, fetching (RB_NO_FETCH cleared).
  CHECK_EQ(pair(m, i, 0x469, 0x468), c.ring);
  CHECK_EQ(m.peek(i, 0x5A9) & 0x1F, 11);
  CHECK_EQ(m.peek(i, 0x5A9) & (1u << 16), 0);
  // Both encode rings: base and size in dwords.
  CHECK_EQ(pair(m, i, 0x426, 0x427), c.encode[0].address);
  CHECK_EQ(pair(m, i, 0x421, 0x422), c.encode[1].address);
  CHECK_EQ(m.peek(i, 0x428), kVideoRingBytes / 4);
  CHECK_EQ(m.peek(i, 0x423), kVideoRingBytes / 4);
  // The VCPU runs: clock on, out of reset, interrupts enabled (UVD_MASTINT_EN VCPU_EN | SYS_EN).
  CHECK((m.peek(i, 0x598) & (1u << 9)) != 0);
  CHECK_EQ(m.peek(i, 0x5A0), 0);
  CHECK_EQ(m.peek(i, 0x540) & 6, 6);
  // The ring tests ran: UVD_CONTEXT_ID holds the test value, both encode read pointers moved, one submission on each ring.
  CHECK_EQ(m.peek(i, 0x5BD), 0xDEADBEEF);
  CHECK(m.peek(i, 0x429) != 0 && m.peek(i, 0x424) != 0);
  CHECK_EQ(m.decode_kicks[i], 1);
  CHECK_EQ(m.encode_kicks[i][0], 1);
  CHECK_EQ(m.encode_kicks[i][1], 1);
  // The decode test submission: PACKET0(this instance's UVD_CONTEXT_ID), 0xDEADBEEF, padded to 16 dwords with PACKET0(UVD_NO_OP), 0.
  std::vector<uint32_t>* words = m.platform.words(c.ring);
  CHECK(words != nullptr);
  if (words != nullptr) {
    CHECK_EQ((*words)[0], amdgfx9test::kUvdSeg1[i] + 0x5BD);
    CHECK_EQ((*words)[1], 0xDEADBEEF);
    CHECK_EQ((*words)[2], amdgfx9test::kUvdSeg1[i] + 0x3FF);
    CHECK_EQ((*words)[14], amdgfx9test::kUvdSeg1[i] + 0x3FF);
    CHECK_EQ(m.peek(i, 0x5A5), 16);
  }
}

void test_start_vega10_12() {
  for (Chip chip : {Chip::kVega10, Chip::kVega12}) {
    FakeAmdGfx9Uvd m;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(chip), &report) == VideoStep::kNone);
    CHECK(report.step == VideoStep::kNone && report.engine == amd_video::EngineStatus::Ok);
    CHECK(video.running() && video.uvd().running());
    CHECK(!video.powered());                // no SMU request on the discrete parts (15.2)
    CHECK_EQ(m.platform.power_ups, 0);
    CHECK_EQ(m.platform.live(), 4);         // the VCPU buffer and three rings
    CHECK(video.uvd().instance_used(0) && !video.uvd().instance_used(1));
    CHECK_EQ(video.uvd().harvest_mask(), 0);
    check_instance(m, video, 0);
    // No register of a second instance was touched.
    for (const drivertest::RegisterModel::Write& w : m.bar.writes()) CHECK(w.offset < FakeAmdGfx9Uvd::reg(1, 0));
    // A second start while running.
    CHECK(video.start(inputs_for(chip)) == VideoStep::kNotReady);
    // The stop (Sequences 3): the RBC forced idle, the VCPU in reset with its clock off, the UMC arbiter released; everything given back.
    video.stop(false);
    CHECK(!video.running());
    CHECK_EQ(m.peek(0, 0x5A9), 0x11010101);
    CHECK_EQ(m.peek(0, 0x5A0), 1u << 3);
    CHECK_EQ(m.peek(0, 0x598), 0);
    CHECK_EQ(m.peek(0, 0x53D) & (1u << 8), 0);
    CHECK_EQ(m.platform.live(), 0);
    const uint64_t writes = m.bar.write_count();
    video.stop(false);   // again: nothing more is written
    CHECK_EQ(m.bar.write_count(), writes);
  }
}

void test_start_vega20() {
  FakeAmdGfx9Uvd m;
  AmdGfx9Video video(m.bar, m.time, m.platform);
  CHECK(video.start(inputs_for(Chip::kVega20)) == VideoStep::kNone);
  CHECK(video.uvd().instance_used(0) && video.uvd().instance_used(1));
  CHECK_EQ(m.platform.live(), 8);
  check_instance(m, video, 0);
  check_instance(m, video, 1);
  CHECK(video.uvd().config(0).vcpu_buffer != video.uvd().config(1).vcpu_buffer);
  // Sequences 3: the windows of both instances before the first boot (the VCPU clock of instance 0).
  const uint64_t window1 = first_write(m, FakeAmdGfx9Uvd::reg(1, 0x45F));
  const uint64_t boot0 = first_write(m, FakeAmdGfx9Uvd::reg(0, 0x598));
  const uint64_t boot1 = first_write(m, FakeAmdGfx9Uvd::reg(1, 0x598));
  CHECK(window1 != ~uint64_t{0} && boot0 != ~uint64_t{0} && boot1 != ~uint64_t{0});
  CHECK(window1 < boot0 && boot0 < boot1);
  video.stop(false);
  CHECK_EQ(m.peek(0, 0x598), 0);
  CHECK_EQ(m.peek(1, 0x598), 0);
  CHECK_EQ(m.platform.live(), 0);
}

void test_harvest() {
  // Vega 20 with instance 0 fused off: only instance 1 runs; instance 0 gets no write and no buffer.
  {
    FakeAmdGfx9Uvd m;
    m.set_harvested(0, true);
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kVega20)) == VideoStep::kNone);
    CHECK_EQ(video.uvd().harvest_mask(), 1);
    CHECK(!video.uvd().instance_used(0) && video.uvd().instance_used(1));
    CHECK_EQ(m.platform.live(), 4);
    for (const drivertest::RegisterModel::Write& w : m.bar.writes()) CHECK(w.offset >= FakeAmdGfx9Uvd::reg(1, 0));
    check_instance(m, video, 1);
    // A harvested second instance needs no UVD1 image.
    video.stop(false);
  }
  {
    FakeAmdGfx9Uvd m;
    m.set_harvested(1, true);
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoInputs in = inputs_for(Chip::kVega20);
    in.psp_uvd_address[1] = 0;
    CHECK(video.start(in) == VideoStep::kNone);
    CHECK_EQ(video.uvd().harvest_mask(), 2);
    CHECK_EQ(m.platform.live(), 4);
  }
  // Both fused off, and Vega 10 fused off: nothing allocated or written.
  {
    FakeAmdGfx9Uvd m;
    m.set_harvested(0, true);
    m.set_harvested(1, true);
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kVega20)) == VideoStep::kHarvested);
    CHECK(video.start(inputs_for(Chip::kVega10)) == VideoStep::kHarvested);
    CHECK_EQ(m.bar.write_count(), 0);
    CHECK_EQ(m.platform.allocations, 0);
  }
  // A fuse that reads all-ones: the device is gone.
  {
    FakeAmdGfx9Uvd m;
    m.bar.set_dead(true);
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(Chip::kVega10), &report) == VideoStep::kDeviceLost);
    CHECK_EQ(report.instance, 0);
    CHECK_EQ(m.platform.allocations, 0);
  }
}

void test_suspend_keeps_buffers() {
  FakeAmdGfx9Uvd m;
  AmdGfx9Video video(m.bar, m.time, m.platform);
  CHECK(video.start(inputs_for(Chip::kVega20)) == VideoStep::kNone);
  const uint64_t ring = video.uvd().config(1).ring;
  const uint32_t allocations = m.platform.allocations;
  video.stop(true);
  CHECK(!video.running() && video.buffers_held());
  CHECK_EQ(m.platform.live(), 8);
  CHECK(video.start(inputs_for(Chip::kVega20)) == VideoStep::kNone);
  CHECK_EQ(m.platform.allocations, allocations);   // nothing allocated again
  CHECK_EQ(video.uvd().config(1).ring, ring);
  CHECK_EQ(m.decode_kicks[0], 2);
  CHECK_EQ(m.decode_kicks[1], 2);
  // A larger image after the resume: the buffers are laid out again.
  video.stop(true);
  VideoInputs in = inputs_for(Chip::kVega20);
  in.uvd_ucode_bytes = kUcode + 0x10000;
  CHECK(video.start(in) == VideoStep::kNone);
  CHECK(m.platform.allocations > allocations);
  CHECK_EQ(m.platform.live(), 8);
  video.stop(false);
  CHECK(!video.buffers_held());
  CHECK_EQ(m.platform.live(), 0);
}

void test_refusals() {
  FakeAmdGfx9Uvd m;
  AmdGfx9Video video(m.bar, m.time, m.platform);
  VideoInputs in = inputs_for(Chip::kVega10);
  in.uvd_bad = true;
  CHECK(video.start(in) == VideoStep::kBadFirmware);
  in = inputs_for(Chip::kVega10);
  in.psp_uvd_address[0] = 0;
  CHECK(video.start(in) == VideoStep::kNoFirmware);
  in = inputs_for(Chip::kVega12);
  in.uvd_ucode_bytes = 0;
  CHECK(video.start(in) == VideoStep::kNoFirmware);
  // 8.3: before Vega 20, firmware older than 1.80 allows 10 sessions only.
  in = inputs_for(Chip::kVega10);
  in.uvd_version = kVersion179;
  CHECK(video.start(in) == VideoStep::kOldFirmware);
  // The second instance of Vega 20 was not loaded by the PSP.
  in = inputs_for(Chip::kVega20);
  in.psp_uvd_address[1] = 0;
  VideoReport report;
  CHECK(video.start(in, &report) == VideoStep::kNoFirmware);
  CHECK_EQ(report.instance, 1);
  // An image so large that its VCPU buffer cannot be had.
  in = inputs_for(Chip::kVega10);
  in.uvd_ucode_bytes = 0xFFFFFFF8u;
  CHECK(video.start(in) == VideoStep::kOutOfMemory);
  CHECK_EQ(m.bar.write_count(), 0);
  CHECK_EQ(m.platform.live(), 0);
  // A chip with another engine: the VCN chips go to VCN 1.0, the rest have none this unit builds.
  for (Chip chip : {Chip::kRenoir, Chip::kGreenSardine, Chip::kArcturus, Chip::kAldebaran}) {
    CHECK(video.start(inputs_for(chip)) == VideoStep::kAbsent);
  }
  // The Vega 20 split format always allows 40 sessions, whatever the word reads as in the old format.
  {
    FakeAmdGfx9Uvd v20;
    AmdGfx9Video video20(v20.bar, v20.time, v20.platform);
    VideoInputs old = inputs_for(Chip::kVega20);
    old.uvd_version = kVersion179;
    CHECK(video20.start(old) == VideoStep::kNone);
  }
  // Each allocation that fails (four per instance): nothing written, everything given back, the instance named.
  for (uint32_t at = 0; at < 8; ++at) {
    FakeAmdGfx9Uvd f;
    f.platform.fail_allocation_at = at;
    AmdGfx9Video v(f.bar, f.time, f.platform);
    VideoReport r;
    CHECK(v.start(inputs_for(Chip::kVega20), &r) == VideoStep::kOutOfMemory);
    CHECK_EQ(r.instance, at / 4);
    CHECK_EQ(f.platform.live(), 0);
    CHECK_EQ(f.bar.write_count(), 0);
    CHECK(!v.buffers_held());
  }
}

void test_engine_failures() {
  // A VCPU that never boots: ten attempts of 100 polls 10 ms apart (VideoCodecs.md 7.4), the VCPU left in reset, both instances stopped.
  for (uint32_t bad = 0; bad < 2; ++bad) {
    FakeAmdGfx9Uvd m;
    m.firmware_runs[bad] = false;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(Chip::kVega20), &report) == VideoStep::kUvdStart);
    CHECK(report.engine == amd_video::EngineStatus::BootTimeout);
    CHECK_EQ(report.instance, bad);
    CHECK(m.time.total_delay_us() >= 10'000'000);
    CHECK_EQ(m.decode_kicks[0] + m.decode_kicks[1], 0);   // no ring test before every instance booted
    CHECK(!video.running());
    CHECK_EQ(m.peek(0, 0x5A9), 0x11010101);   // both stopped
    CHECK_EQ(m.peek(1, 0x5A9), 0x11010101);
    CHECK_EQ(m.peek(bad, 0x5AF) & 2, 0);
    CHECK_EQ(m.platform.live(), 0);
  }
  // Each ring that never runs, on each instance: its test fails after 100 ms, the engines are stopped, the buffers given back.
  struct Case {
    int ring;   // 0 decode, 1/2 encode
    VideoStep step;
    VideoRing name;
  };
  const Case cases[] = {{0, VideoStep::kDecodeRingTest, VideoRing::kDecode},
                        {1, VideoStep::kEncodeRingTest, VideoRing::kEncode0},
                        {2, VideoStep::kEncodeRingTest, VideoRing::kEncode1}};
  for (uint32_t instance = 0; instance < 2; ++instance) {
    for (const Case& c : cases) {
      FakeAmdGfx9Uvd m;
      if (c.ring == 0) m.decode_runs[instance] = false;
      if (c.ring == 1) m.encode_runs[instance][0] = false;
      if (c.ring == 2) m.encode_runs[instance][1] = false;
      AmdGfx9Video video(m.bar, m.time, m.platform);
      VideoReport report;
      const uint64_t before = m.time.total_delay_us();
      CHECK(video.start(inputs_for(Chip::kVega20), &report) == c.step);
      CHECK(report.ring == c.name);
      CHECK_EQ(report.instance, instance);
      CHECK(m.time.total_delay_us() - before >= 99'000);
      CHECK(!video.running());
      CHECK_EQ(m.peek(0, 0x598), 0);
      CHECK_EQ(m.peek(1, 0x598), 0);
      CHECK_EQ(m.platform.live(), 0);
    }
  }
}

}  // namespace

int main() {
  test_chips_and_routes();
  test_start_vega10_12();
  test_start_vega20();
  test_harvest();
  test_suspend_keeps_buffers();
  test_refusals();
  test_engine_failures();
  if (g_failed != 0) {
    printf("AmdGfx9UvdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9UvdTest: all passed\n");
  return 0;
}
