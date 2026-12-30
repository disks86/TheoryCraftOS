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

// Host test of the Navi 1x video bring-up (Navi1x.md section 13): the doorbell indices (bare metal and SR-IOV) and the NBIO doorbell
// range, the interrupt routing of client VCN, the start without and with DPG against a VCN 2.0 / JPEG 2.0 register model (PGFSM tiles,
// the VCPU, the DPG pause handshake, the decode, encode and JPEG rings executing their ring-test packets), the order of the SMU power
// messages, the stop, and every failure path (SMU refusals, each allocation failing, a VCPU that never boots, each ring test failing,
// a virtual function, no PSP-loaded image, Cyan Skillfish, a second start), each leaving nothing powered, open or allocated.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdNavi1xVcn.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
namespace av = hardware::amd_video;
using navi1xtest::FakeAmdNavi1xVcn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct FakePower final : IAmdNavi1xVideoPower {
  struct Call {
    VideoBlock block;
    bool up;
  };
  std::vector<Call> calls;
  bool refuse_vcn = false, refuse_jpeg = false;
  int vcn_level = 0, jpeg_level = 0;
  fw::SmuStatus video_power(VideoBlock block, bool up) override {
    calls.push_back({block, up});
    if (up && ((block == VideoBlock::kVcn && refuse_vcn) || (block == VideoBlock::kJpeg && refuse_jpeg))) return fw::SmuStatus::Failed;
    int& level = block == VideoBlock::kVcn ? vcn_level : jpeg_level;
    level += up ? 1 : -1;
    return fw::SmuStatus::Ok;
  }
};

VideoInputs inputs_for(const ChipInfo* chip) {
  VideoInputs in;
  in.chip = chip;
  in.vcn_present = true;
  in.vcn_bases[0] = navi1xtest::kVcnBase0;
  in.vcn_bases[1] = navi1xtest::kVcnBase1;
  in.gb_addr_config = 0x00000044;
  in.psp_vcn_address = 0x0000008000A00000ull;
  in.vcn_ucode_bytes = 0x60000;
  return in;
}

ChipInfo without_dpg(Chip chip) {
  ChipInfo info = chip_info(chip);
  info.pg_flags &= ~pg::kVcnDpg;
  return info;
}

void test_doorbells_and_routing() {
  CHECK(kVcnDoorbell == 0x310);
  CHECK(video_doorbell(VideoRing::kDecode, false).value_or(0) == 0x310);
  CHECK(video_doorbell(VideoRing::kEncode0, false).value_or(0) == 0x312);
  CHECK(video_doorbell(VideoRing::kEncode1, false).value_or(0) == 0x313);
  CHECK(video_doorbell(VideoRing::kJpeg, false).value_or(0) == 0x311);
  // SR-IOV: encode i at D + 1 + i (13: the doorbell JPEG has on bare metal), one encode ring; no JPEG 2.0 ring on a virtual function
  // (VideoCodecs.md 4.2: JPEG 2.0 is not created there).
  CHECK(video_doorbell(VideoRing::kDecode, true).value_or(0) == 0x310);
  CHECK(video_doorbell(VideoRing::kEncode0, true).value_or(0) == 0x311);
  CHECK(!video_doorbell(VideoRing::kEncode1, true).has_value());
  CHECK(!video_doorbell(VideoRing::kJpeg, true).has_value());
  // Every doorbell lies in the 0x188-0x18B slots, inside the range NBIO is given.
  for (VideoRing ring : {VideoRing::kDecode, VideoRing::kEncode0, VideoRing::kEncode1, VideoRing::kJpeg}) {
    const uint32_t index = video_doorbell(ring, false).value_or(0);
    CHECK(index >= kVcnDoorbell && index < kVcnDoorbell + kVcnDoorbellRangeSize);
    CHECK(index / 2 >= doorbell::kVcnFirst && index / 2 <= doorbell::kVcnLast);
  }
  CHECK(vcn_doorbell_range_value(true) == ((0x310u << 2) | (8u << 16)));
  CHECK(vcn_doorbell_range_value(false) == 0);

  auto entry = [](uint8_t client, uint8_t source) {
    hardware::amd_core::IvEntry iv;
    iv.client = client;
    iv.source = source;
    return iv;
  };
  CHECK(route_video_interrupt(entry(0x10, 124)).value_or(VideoRing::kJpeg) == VideoRing::kDecode);
  CHECK(route_video_interrupt(entry(0x10, 119)).value_or(VideoRing::kJpeg) == VideoRing::kEncode0);
  CHECK(route_video_interrupt(entry(0x10, 120)).value_or(VideoRing::kJpeg) == VideoRing::kEncode1);
  CHECK(route_video_interrupt(entry(0x10, 153)).value_or(VideoRing::kDecode) == VideoRing::kJpeg);
  CHECK(!route_video_interrupt(entry(0x04, 124)).has_value());   // DCE
  CHECK(!route_video_interrupt(entry(0x10, 125)).has_value());
  CHECK(!route_video_interrupt(entry(0x10, 126)).has_value());   // the JPEG 1.0 source of VCN 1.0
  CHECK(!route_video_interrupt(entry(0x10, 114)).has_value());
}

void check_all_released(FakeAmdNavi1xVcn& m, const FakePower& power) {
  CHECK(m.memory.live() == 0);
  CHECK(power.vcn_level == 0 && power.jpeg_level == 0);
  CHECK(m.bar.peek(hardware::amd_navi1x::reg::nbio::kBifMmsch0DoorbellRange) == 0);
}

void test_start_static() {
  FakeAmdNavi1xVcn m;
  FakePower power;
  const ChipInfo chip = without_dpg(Chip::kNavi10);
  {
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    VideoReport report;
    CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kNone);
    CHECK(report.step == VideoStep::kNone && !report.dpg && !video.dpg());
    CHECK(video.vcn_running() && video.jpeg_running());
    // SMU order: VCN up before the VCN registers, JPEG up after the VCN start.
    CHECK(power.calls.size() == 2 && power.calls[0].block == VideoBlock::kVcn && power.calls[0].up && power.calls[1].block == VideoBlock::kJpeg);
    CHECK(m.bar.peek(hardware::amd_navi1x::reg::nbio::kBifMmsch0DoorbellRange) == vcn_doorbell_range_value(true));
    // The rings and the VCPU buffer as programmed.
    const av::AmdVideoVcnConfig& c = video.vcn_config();
    CHECK(m.read(av::reg::vcn20::kUvdLmiRbcRb64bitBarLow) == static_cast<uint32_t>(c.ring));
    CHECK(m.read(av::reg::vcn20::kUvdLmiRbcRb64bitBarHigh) == static_cast<uint32_t>(c.ring >> 32));
    CHECK(m.read(av::reg::vcn20::kUvdRbBaseLo) == static_cast<uint32_t>(c.encode[0].address));
    CHECK(m.read(av::reg::vcn20::kUvdRbBaseLo2) == static_cast<uint32_t>(c.encode[1].address));
    CHECK(c.psp_load && c.psp_tmr == 0x0000008000A00000ull && c.power_gating && c.mgcg == ((chip.cg_flags & cg::kVcnMgcg) != 0));
    CHECK(m.read(av::reg::vcn20::kUvdLmiVcpuCache64bitBarLow) == 0x00A00000u);   // window 0 at the PSP's address
    CHECK(c.gb_addr_config == 0x44);
    // The ring tests ran on the engine.
    CHECK(m.read(av::reg::vcn20::kUvdScratch9) == av::kDecodeRingTestValue);
    CHECK(m.read(av::reg::vcn20::kUvdJpegPitch) == av::kJpegRingTestValue);
    CHECK(m.encode_kicks[0] == 1 && m.encode_kicks[1] == 1 && m.jpeg_kicks == 1);
    CHECK(m.memory.live() == 5);   // the VCPU buffer and four rings
    video.stop();
    CHECK(!video.vcn_running() && !video.jpeg_running());
    CHECK(power.calls.size() == 4 && power.calls[2].block == VideoBlock::kJpeg && !power.calls[2].up && power.calls[3].block == VideoBlock::kVcn &&
          !power.calls[3].up);
    check_all_released(m, power);
    video.stop();   // twice: nothing more
    CHECK(power.calls.size() == 4);
  }
}

void test_start_dpg() {
  FakeAmdNavi1xVcn m;
  FakePower power;
  const ChipInfo& chip = chip_info(Chip::kNavi14);
  CHECK((chip.pg_flags & pg::kVcnDpg) != 0);
  AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
  VideoReport report;
  CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kNone);
  CHECK(report.dpg && video.dpg());
  CHECK(m.lma_writes > 0);                     // mc_resume and the engine registers through the LMA window
  CHECK(m.pauses == 2 && !m.paused);           // each encode ring test under a DPG pause, withdrawn after
  CHECK(m.encode_kicks[0] == 1 && m.encode_kicks[1] == 1);
  CHECK(m.read(av::reg::vcn20::kUvdScratch9) == av::kDecodeRingTestValue);
  // In DPG the decode write pointer goes to UVD_SCRATCH2 with bit 31 first.
  CHECK((m.read(av::reg::vcn20::kUvdScratch2) & 0x80000000u) != 0);
  video.stop();
  check_all_released(m, power);
}

void test_failures() {
  const ChipInfo chip = without_dpg(Chip::kNavi10);
  // Nothing to start.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    const ChipInfo& cyan = chip_info(Chip::kCyanSkillfish);
    CHECK(video.start(inputs_for(&cyan)) == VideoStep::kAbsent);
    VideoInputs absent = inputs_for(&chip);
    absent.vcn_present = false;
    CHECK(video.start(absent) == VideoStep::kAbsent);
    VideoInputs vf = inputs_for(&chip);
    vf.virtual_function = true;
    CHECK(video.start(vf) == VideoStep::kVirtualFunction);
    VideoInputs no_fw = inputs_for(&chip);
    no_fw.psp_vcn_address = 0;
    CHECK(video.start(no_fw) == VideoStep::kNoFirmware);
    CHECK(power.calls.empty() && m.bar.writes().empty());
  }
  // The SMU refuses VCN: nothing written; refuses JPEG: VCN stopped and powered down again.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    power.refuse_vcn = true;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    VideoReport report;
    CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kPower && report.smu == fw::SmuStatus::Failed);
    CHECK(m.bar.writes().empty());
    check_all_released(m, power);
  }
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    power.refuse_jpeg = true;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kPower);
    CHECK(!video.vcn_running() && power.calls.back().block == VideoBlock::kVcn && !power.calls.back().up);
    check_all_released(m, power);
  }
  // Each allocation failing in turn (VCPU buffer, decode, encode 0, encode 1, JPEG ring).
  for (uint32_t n = 0; n < 5; ++n) {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.memory.fail_at = n;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kOutOfMemory);
    check_all_released(m, power);
  }
  // A VCPU that never reports its firmware running.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.firmware_runs = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    VideoReport report;
    CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kVcnStart && report.engine == av::EngineStatus::BootTimeout);
    check_all_released(m, power);
  }
  // Tiles that never power up.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.tiles_answer = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    VideoReport report;
    CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kVcnStart && report.engine == av::EngineStatus::PowerTimeout);
    check_all_released(m, power);
  }
  // Each ring test failing.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.decode_runs = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kDecodeRingTest);
    check_all_released(m, power);
  }
  for (uint32_t ring = 0; ring < 2; ++ring) {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.encode_runs[ring] = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    VideoReport report;
    CHECK(video.start(inputs_for(&chip), &report) == VideoStep::kEncodeRingTest);
    CHECK(report.ring == (ring == 0 ? VideoRing::kEncode0 : VideoRing::kEncode1));
    check_all_released(m, power);
  }
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.jpeg_runs = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kJpegRingTest);
    CHECK(!video.jpeg_running() && !video.vcn_running());
    check_all_released(m, power);
  }
  // DPG with a pause that is never acknowledged: the encode ring test fails, everything undone.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    m.pause_acknowledged = false;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    const ChipInfo& n10 = chip_info(Chip::kNavi10);
    CHECK(video.start(inputs_for(&n10)) == VideoStep::kEncodeRingTest);
    check_all_released(m, power);
  }
  // A second start while running.
  {
    FakeAmdNavi1xVcn m;
    FakePower power;
    AmdNavi1xVideo video(m.bar, m.doorbells, m.time, m.memory, power);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kNone);
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kNotReady);
    CHECK(video.vcn_running());
    video.stop();
    check_all_released(m, power);
    // And again after the stop.
    CHECK(video.start(inputs_for(&chip)) == VideoStep::kNone);
  }
  CHECK(strcmp(video_step_name(VideoStep::kJpegRingTest), "JPEG ring test") == 0);
}

}  // namespace

int main() {
  test_doorbells_and_routing();
  test_start_static();
  test_start_dpg();
  test_failures();
  if (g_failed != 0) {
    printf("AmdNavi1xVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xVideoTest: all passed\n");
  return 0;
}
