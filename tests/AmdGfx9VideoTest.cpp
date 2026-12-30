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

// Host test of the Raven family's VCN 1.0 / JPEG 1.0 bring-up (docs/Hardware/AMD/Vega.md 13.2, 18 step 9; VideoCodecs.md 4.2, 4.3, 7.1,
// 7.6, 9.2, 10.8.4, 15.2, 15.4, 18.6) against the VCN model of tests/FakeAmdGfx9Vcn.hpp: the order of power and start, the window
// registers with the PSP-loaded image, the ring registers, the JPEG patch area, every ring test, the stop with the tiles gated, the kept
// buffers of a suspend, the IH routing; and every failure: another chip, no image, a bad image, each allocation, a refusing SMU, tiles
// that never answer, a VCPU that never boots, each ring that never runs, a dead device, a second start.
#include <stdio.h>
#include "FakeAmdGfx9Vcn.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Video.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Vcn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kTmr = 0x0000F40000100000ull;   // where the "PSP" placed the VCN image
constexpr uint32_t kUcode = 0x60000;
constexpr uint32_t kGbAddrConfig = 0x26010011;

VideoInputs inputs_for(Chip chip) {
  VideoInputs in;
  in.chip = chip;
  in.gb_addr_config = kGbAddrConfig;
  in.psp_vcn_address = kTmr;
  in.vcn_ucode_bytes = kUcode;
  return in;
}

uint64_t pair(const FakeAmdGfx9Vcn& m, uint32_t low, uint32_t high) { return m.peek1(low) | (uint64_t{m.peek1(high)} << 32); }

void test_chips_and_routes() {
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    const bool raven = chip == Chip::kRaven || chip == Chip::kPicasso || chip == Chip::kRaven2;
    CHECK(vcn1_chip(chip) == raven);
  }
  amd_core::IvEntry iv;
  iv.client = kIhClientVcn;
  iv.source = 124;
  CHECK(route_video_interrupt(iv).has_value() && *route_video_interrupt(iv) == VideoRing::kDecode);
  iv.source = 119;
  CHECK(route_video_interrupt(iv).has_value() && *route_video_interrupt(iv) == VideoRing::kEncode0);
  iv.source = 120;
  CHECK(route_video_interrupt(iv).has_value() && *route_video_interrupt(iv) == VideoRing::kEncode1);
  iv.source = 126;   // JPEG 1.0 decode (4.3)
  CHECK(route_video_interrupt(iv).has_value() && *route_video_interrupt(iv) == VideoRing::kJpeg);
  iv.source = 153;   // the JPEG source of VCN 2.x, not 1.0
  CHECK(!route_video_interrupt(iv).has_value());
  iv.source = 0;
  CHECK(!route_video_interrupt(iv).has_value());
  iv.source = 124;
  iv.client = 0x14;  // GRBM_CP
  CHECK(!route_video_interrupt(iv).has_value());
  for (uint32_t s = 0; s <= static_cast<uint32_t>(VideoStep::kNotReady); ++s) CHECK(video_step_name(static_cast<VideoStep>(s))[0] != '?');
  for (uint32_t r = 0; r <= static_cast<uint32_t>(VideoRing::kJpeg); ++r) CHECK(video_ring_name(static_cast<VideoRing>(r))[0] != '?');
}

void test_start_raven() {
  for (Chip chip : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2}) {
    FakeAmdGfx9Vcn m;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(chip), &report) == VideoStep::kNone);
    CHECK(report.step == VideoStep::kNone && report.engine == amd_video::EngineStatus::Ok);
    CHECK(video.running() && video.powered());
    CHECK_EQ(m.platform.power_ups, 1);
    CHECK(m.platform.vcn_on);
    CHECK_EQ(m.platform.live(), 5);   // VCPU buffer and four rings
    // The SMU was asked before the first VCN register write: the five allocations, then PowerUpVcn.
    CHECK(m.log.in_order({"video: allocate", "smu: PowerUpVcn"}));
    // 15.2 with VCN power gating (Raven family): one PGFSM write that turns some tiles on (1) and leaves the others to the engine (2),
    // then the power status state 2 | UVD_PG_EN under 0x103.
    const std::vector<uint64_t> pgfsm = m.bar.writes_to(FakeAmdGfx9Vcn::seg1(0xC0));
    CHECK(!pgfsm.empty());
    if (!pgfsm.empty()) {
      uint32_t on = 0, off = 0;
      for (uint32_t f = 0; f < 11; ++f) {
        const uint32_t c = (static_cast<uint32_t>(pgfsm.front()) >> (2 * f)) & 3;
        on += c == 1;
        off += c == 2;
      }
      CHECK(on > 0 && on + off == 11);
    }
    CHECK_EQ(m.peek1(0xC4) & 0x103, 0x102);
    // 9.2 with the PSP-loaded image: window 0 at the TMR address, offset 0; window 1 at the VCPU buffer (no firmware part).
    CHECK_EQ(pair(m, 0x45F, 0x45E), kTmr);
    CHECK_EQ(m.peek1(0x582), 0);
    const uint64_t vcpu = video.vcn_config().vcpu_buffer;
    CHECK(vcpu != 0 && pair(m, 0x3EC, 0x3ED) == vcpu);
    // The address configuration (VCN 1.0: UDEC, MIF and JPEG registers) is GB_ADDR_CONFIG.
    CHECK_EQ(m.peek1(0x3D3), kGbAddrConfig);
    CHECK_EQ(m.peek1(0x21F), kGbAddrConfig);
    // 7.6 step 9 (VCN 1.0 only): UVD_REG_XX_MASK = 0x10 and UVD_RBC_XX_IB_REG_CHECK |= 3 at 0x5AC / 0x5AB.
    CHECK_EQ(m.peek1(0x5AC), 0x10);
    CHECK_EQ(m.peek1(0x5AB) & 3, 3);
    // The rings where their buffers are.
    CHECK_EQ(pair(m, 0x469, 0x468), video.vcn_config().ring);
    CHECK_EQ(pair(m, 0x426, 0x427), video.vcn_config().encode[0].address);
    CHECK_EQ(pair(m, 0x421, 0x422), video.vcn_config().encode[1].address);
    CHECK_EQ(m.peek1(0x428), kVideoRingBytes / 4);
    CHECK_EQ(m.peek1(0x423), kVideoRingBytes / 4);
    const uint64_t jpeg_ring = pair(m, 0x503, 0x504);
    CHECK(jpeg_ring != 0);
    // The ring tests ran: SCRATCH9 and JPEG_PITCH hold the test values, both encode read pointers moved.
    CHECK_EQ(m.peek1(0xDD), 0xDEADBEEF);
    CHECK_EQ(m.peek1(0x222), 0xABADCAFE);
    CHECK(m.peek1(0x429) != 0 && m.peek1(0x424) != 0);
    CHECK_EQ(m.decode_kicks, 1);
    CHECK_EQ(m.encode_kicks[0], 1);
    CHECK_EQ(m.encode_kicks[1], 1);
    CHECK_EQ(m.jpeg_kicks, 1);
    // The JPEG patch (Sequences 7): 64 dwords right after the 512-dword ring, starting with the MEM_RD_BAR write (EXTERNAL_REG_BASE header
    // naming dword 0x7E00 + 0x517) and ending with RB_CNTL = 0x12.
    CHECK_EQ(video.jpeg_patch_dword(), kVideoRingBytes / 4);
    const std::vector<uint32_t>* words = m.platform.words(jpeg_ring);
    CHECK(words != nullptr && words->size() >= kVideoRingBytes / 4 + 64);
    if (words != nullptr && words->size() >= kVideoRingBytes / 4 + 64) {
      const uint32_t* patch = words->data() + kVideoRingBytes / 4;
      CHECK_EQ(patch[0], 0x7E00 + 0x517);                                  // PACKETJ(UVD_JRBC_EXTERNAL_REG_BASE, 0, 0, TYPE0)
      CHECK_EQ(patch[3], static_cast<uint32_t>(jpeg_ring));                 // MEM_RD_BAR_LOW = ring low
      CHECK_EQ(patch[63], 0x12);                                            // RB_CNTL = 0x12 (fetch again)
      CHECK_EQ(patch[59], 0);                                               // RB_RPTR = 0
    }
    // The stop: idle, the VCPU in reset, the tiles gated (every field 2) and powered down through the SMU, everything given back.
    video.stop(false);
    CHECK(!video.running() && !video.powered());
    CHECK_EQ(m.platform.power_downs, 1);
    CHECK(!m.platform.vcn_on);
    CHECK_EQ(m.peek1(0xC1), 0x2AAAAA);
    CHECK_EQ(m.bar.writes_to(FakeAmdGfx9Vcn::seg1(0xC0)).back(), 0x2AAAAA);
    CHECK_EQ(m.peek1(0x5AF), 0);   // UVD_STATUS cleared (firmware bit off with the power)
    CHECK_EQ(m.platform.live(), 0);
    video.stop(false);             // again: harmless, no second power down
    CHECK_EQ(m.platform.power_downs, 1);
  }
}

void test_suspend_keeps_buffers() {
  FakeAmdGfx9Vcn m;
  AmdGfx9Video video(m.bar, m.time, m.platform);
  CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kNone);
  const uint64_t ring = video.vcn_config().ring;
  const uint32_t allocations = m.platform.allocations;
  video.stop(true);
  CHECK(!video.running() && video.buffers_held());
  CHECK_EQ(m.platform.live(), 5);
  CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kNone);
  CHECK_EQ(m.platform.allocations, allocations);   // nothing allocated again
  CHECK_EQ(video.vcn_config().ring, ring);
  CHECK_EQ(m.platform.power_ups, 2);
  CHECK_EQ(m.decode_kicks, 2);
  CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kNotReady);   // already running
  video.stop(false);
  CHECK_EQ(m.platform.live(), 0);
}

void test_refusals() {
  {
    FakeAmdGfx9Vcn m;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    for (Chip chip : {Chip::kRenoir, Chip::kGreenSardine, Chip::kArcturus, Chip::kAldebaran}) {
      CHECK(video.start(inputs_for(chip)) == VideoStep::kAbsent);
    }
    // Vega 10/12/20 run UVD 7 (AmdGfx9UvdTest): with only a VCN image given, there is no UVD image to start.
    for (Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kVega20}) {
      CHECK(video.start(inputs_for(chip)) == VideoStep::kNoFirmware);
    }
    VideoInputs in = inputs_for(Chip::kRaven);
    in.vcn_bad = true;
    CHECK(video.start(in) == VideoStep::kBadFirmware);
    in = inputs_for(Chip::kRaven);
    in.psp_vcn_address = 0;
    CHECK(video.start(in) == VideoStep::kNoFirmware);
    in = inputs_for(Chip::kRaven);
    in.vcn_ucode_bytes = 0;
    CHECK(video.start(in) == VideoStep::kNoFirmware);
    CHECK_EQ(m.bar.write_count(), 0);
    CHECK_EQ(m.platform.allocations, 0);
    CHECK_EQ(m.platform.power_ups, 0);
  }
  // Each allocation that fails: nothing powered, nothing written, everything given back.
  for (uint32_t at = 0; at < 5; ++at) {
    FakeAmdGfx9Vcn m;
    m.platform.fail_allocation_at = at;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kOutOfMemory);
    CHECK_EQ(m.platform.live(), 0);
    CHECK_EQ(m.platform.power_ups, 0);
    CHECK_EQ(m.bar.write_count(), 0);
  }
  // The SMU refuses PowerUpVcn: no VCN register written, no power down, the buffers given back.
  {
    FakeAmdGfx9Vcn m;
    m.platform.smu_answers = false;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kPower);
    CHECK_EQ(m.bar.write_count(), 0);
    CHECK_EQ(m.platform.power_downs, 0);
    CHECK_EQ(m.platform.live(), 0);
  }
}

void test_engine_failures() {
  // Tiles that never report on: PowerTimeout from the start, VCN powered down again.
  {
    FakeAmdGfx9Vcn m;
    m.tiles_answer = false;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(Chip::kRaven), &report) == VideoStep::kVcnStart);
    CHECK(report.engine == amd_video::EngineStatus::PowerTimeout);
    CHECK_EQ(m.platform.power_downs, 1);
    CHECK_EQ(m.platform.live(), 0);
    CHECK(m.time.total_delay_us() > 0);
  }
  // A VCPU that never boots: ten attempts of 100 polls 10 ms apart (VideoCodecs.md 7.6 step 14), then the VCPU left in reset.
  {
    FakeAmdGfx9Vcn m;
    m.firmware_runs = false;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    CHECK(video.start(inputs_for(Chip::kRaven), &report) == VideoStep::kVcnStart);
    CHECK(report.engine == amd_video::EngineStatus::BootTimeout);
    CHECK(m.time.total_delay_us() >= 10'000'000);
    CHECK_EQ(m.decode_kicks, 0);
    CHECK_EQ(m.platform.power_downs, 1);
    CHECK_EQ(m.platform.live(), 0);
  }
  // Each ring that never runs: its test fails after 100 ms, the engine is stopped and powered down.
  struct Case {
    int ring;   // 0 decode, 1/2 encode, 3 JPEG
    VideoStep step;
    VideoRing name;
  };
  const Case cases[] = {{0, VideoStep::kDecodeRingTest, VideoRing::kDecode},
                        {1, VideoStep::kEncodeRingTest, VideoRing::kEncode0},
                        {2, VideoStep::kEncodeRingTest, VideoRing::kEncode1},
                        {3, VideoStep::kJpegRingTest, VideoRing::kJpeg}};
  for (const Case& c : cases) {
    FakeAmdGfx9Vcn m;
    if (c.ring == 0) m.decode_runs = false;
    if (c.ring == 1) m.encode_runs[0] = false;
    if (c.ring == 2) m.encode_runs[1] = false;
    if (c.ring == 3) m.jpeg_runs = false;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    VideoReport report;
    const uint64_t before = m.time.total_delay_us();
    CHECK(video.start(inputs_for(Chip::kRaven), &report) == c.step);
    CHECK(report.ring == c.name);
    CHECK(m.time.total_delay_us() - before >= 99'000);
    CHECK(!video.running() && !video.powered());
    CHECK_EQ(m.platform.power_downs, 1);
    CHECK_EQ(m.peek1(0xC1), 0x2AAAAA);   // gated again by the stop
    CHECK_EQ(m.platform.live(), 0);
  }
  // A device that reads all-ones: the tile poll never accepts it.
  {
    FakeAmdGfx9Vcn m;
    m.bar.set_dead(true);
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kVcnStart);
    CHECK(!video.running() && !video.powered());
    CHECK_EQ(m.platform.live(), 0);
  }
  // A power-down the SMU refuses is still attempted once and the state is left off.
  {
    FakeAmdGfx9Vcn m;
    m.platform.smu_refuses_power_down = true;
    AmdGfx9Video video(m.bar, m.time, m.platform);
    CHECK(video.start(inputs_for(Chip::kRaven)) == VideoStep::kNone);
    video.stop(false);
    CHECK(!video.powered());
    CHECK_EQ(m.platform.power_downs, 1);
  }
}

}  // namespace

int main() {
  test_chips_and_routes();
  test_start_raven();
  test_suspend_keeps_buffers();
  test_refusals();
  test_engine_failures();
  if (g_failed != 0) {
    printf("AmdGfx9VideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9VideoTest: all passed\n");
  return 0;
}
