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

// SDVO (DisplayLegacy.md section 12.13, 12.13.1, 12.13.2) against a model of the transmitter chip (tests/FakeIntelDisplayLegacySdvo.hpp)
// and the register model: byte-image fields, the DTD of the document's tables (worked by hand for 1080p) and its limits, the command
// protocol (argument order, the 15 status reads with their 15 us / 15 ms spacing, every status code, a chip that stops answering), the
// typed commands, the HBUF write and read procedure, TV formats and SDTV resolutions, EDID through the DDC switch (and that a status read
// in between loses the monitor), the port value of each layout, the GMCH SDVOB/SDVOC write interference, the Ibex Peak double write and
// pipe B workaround, and the encoder in the mode-set steps: HDMI with AVI and audio, DVI on a chip without encode commands, TV with the
// chip's preferred timing and stall flag, the clock multiplier, the vblank waits (frame counter and scan line), and every failure path.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeIntelDisplayLegacyGmbus.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "FakeIntelDisplayLegacySdvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySdvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static DisplayMode mode_1080p() {
  DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920; m.hsync_start = 2008; m.hsync_end = 2052; m.htotal = 2200;
  m.vdisplay = 1080; m.vsync_start = 1084; m.vsync_end = 1089; m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

static DisplayMode mode_vga() {
  DisplayMode m;
  m.clock_khz = 25175;
  m.hdisplay = 640; m.hsync_start = 656; m.hsync_end = 752; m.htotal = 800;
  m.vdisplay = 480; m.vsync_start = 490; m.vsync_end = 492; m.vtotal = 525;
  return m;
}

static DisplayMode mode_720p() {
  DisplayMode m;
  m.clock_khz = 74250;
  m.hdisplay = 1280; m.hsync_start = 1390; m.hsync_end = 1430; m.htotal = 1650;
  m.vdisplay = 720; m.vsync_start = 725; m.vsync_end = 730; m.vtotal = 750;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

static bool same_mode(const DisplayMode& a, const DisplayMode& b) {
  return a.clock_khz == b.clock_khz && a.hdisplay == b.hdisplay && a.hsync_start == b.hsync_start && a.hsync_end == b.hsync_end &&
         a.htotal == b.htotal && a.vdisplay == b.vdisplay && a.vsync_start == b.vsync_start && a.vsync_end == b.vsync_end &&
         a.vtotal == b.vtotal && a.interlace == b.interlace && a.hsync_positive == b.hsync_positive && a.vsync_positive == b.vsync_positive;
}

// A frame counter that steps on every read.
static void model_frames(Rig& rig, uint8_t pipe) {
  const uint64_t frame = rig.io.address(reg::kPipeFrmcountG4x, pipe);
  // (The model copies the hook before calling it, so the count lives outside the lambda.)
  auto count = std::make_shared<uint64_t>(0);
  rig.mmio.define(frame).on_read([count](uint64_t) -> uint64_t { return ++*count; });
}

static std::vector<uint8_t> edid_block() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  for (int i = 8; i < 127; ++i) e[i] = static_cast<uint8_t>(i * 3);
  e[126] = 0;   // no extensions
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

static void test_byte_fields() {
  uint8_t image[4] = {0x12, 0x34, 0x56, 0x78};
  CHECK(byte_field_get(ConstByteView(image), ByteField{1, 0, 16}) == 0x5634);
  CHECK(byte_field_get(ConstByteView(image), ByteField{0, 4, 8}) == 0x41);   // straddles bytes 0 and 1
  CHECK(byte_field_get(ConstByteView(image), ByteField{3, 0, 16}) == 0);      // past the end
  CHECK(byte_field_get(ConstByteView(image), ByteField{5, 0, 1}) == 0);
  CHECK(byte_field_set(ByteView(image), ByteField{0, 4, 8}, 0xAB) && image[0] == 0xB2 && image[1] == 0x3A);
  CHECK(!byte_field_set(ByteView(image), ByteField{3, 4, 8}, 1) && image[3] == 0x78);
  CHECK(!byte_field_set(ByteView(image), ByteField{0, 0, 0}, 1));
  // The caps image of the companion.
  const uint8_t caps[8] = {0x04, 0x11, 0x02, 1, 3, 0x42, 0x01, 0x03};
  const SdvoCaps c = sdvo_caps_from_reply(ConstByteView(caps));
  CHECK(c.vendor_id == 4 && c.device_id == 0x11 && c.device_rev_id == 2 && c.version_major == 1 && c.version_minor == 3);
  CHECK(c.num_inputs == 2 && !c.smooth_scaling && !c.sharp_scaling && !c.up_scaling && !c.down_scaling && c.stall_support);
  CHECK(c.output_flags == 0x0301);
  const SdvoCaps short_caps = sdvo_caps_from_reply(ConstByteView(caps, 6));   // truncated: the output flags read as 0
  CHECK(short_caps.output_flags == 0 && short_caps.vendor_id == 4);
  CHECK(sdvo_output_kind(sdvo::kOutputTmds0) == SdvoOutputKind::Tmds && sdvo_output_kind(sdvo::kOutputTmds1) == SdvoOutputKind::Tmds);
  CHECK(sdvo_output_kind(sdvo::kOutputRgb1) == SdvoOutputKind::Rgb && sdvo_output_kind(sdvo::kOutputSvid0) == SdvoOutputKind::Tv);
  CHECK(sdvo_output_kind(sdvo::kOutputScart1) == SdvoOutputKind::Tv && sdvo_output_kind(sdvo::kOutputLvds1) == SdvoOutputKind::Lvds);
  CHECK(sdvo_output_kind(0) == SdvoOutputKind::None && sdvo_output_kind(sdvo::kOutputTmds0 | sdvo::kOutputRgb0) == SdvoOutputKind::None);
  CHECK(sdvo_output_kind(0x80) == SdvoOutputKind::None);
}

static void test_dtd() {
  // 1080p worked by hand from the tables of section 12.13.
  const Optional<SdvoDtd> d = sdvo_dtd_from_mode(mode_1080p());
  CHECK(d.has_value());
  const uint8_t p1[8] = {0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40};
  const uint8_t p2[8] = {0x58, 0x2C, 0x45, 0x00, 0x1E, 0x00, 0x00, 0x00};
  CHECK(ConstByteView(d->part1).equals(ConstByteView(p1)) && ConstByteView(d->part2).equals(ConstByteView(p2)));
  CHECK(same_mode(sdvo_mode_from_dtd(*d), mode_1080p()));
  // Negative syncs, flags byte 0x18 only; the SDVO flags byte carried.
  const Optional<SdvoDtd> v = sdvo_dtd_from_mode(mode_vga(), sdvo::kNeedToStall);
  DisplayMode vga10 = mode_vga();
  vga10.clock_khz = 25170;   // 10 kHz units
  CHECK(v && v->part2[4] == 0x18 && v->sdvo_flags() == 0x80 && same_mode(sdvo_mode_from_dtd(*v), vga10));
  // The high bits of every field: a long vertical sync offset (bits 7:6 in byte 6, 5:4 in byte 3), wide horizontal sync fields.
  DisplayMode big;
  big.clock_khz = 655350;
  big.hdisplay = 4095; big.hsync_start = 4095 + 1023; big.hsync_end = big.hsync_start + 1023; big.htotal = big.hsync_end + 100;
  big.vdisplay = 4000; big.vsync_start = 4000 + 255; big.vsync_end = big.vsync_start + 63; big.vtotal = big.vsync_end;
  big.interlace = true;
  // htotal - hdisplay = 2146 and vtotal - vdisplay = 318 fit 12 bits.
  const Optional<SdvoDtd> b = sdvo_dtd_from_mode(big);
  CHECK(b && b->part2[6] == 0xC0 && b->part2[3] == 0xFF && (b->part2[4] & 0x80) != 0);
  CHECK(b && same_mode(sdvo_mode_from_dtd(*b), big));
  // Each field one past its width is refused.
  DisplayMode m = mode_1080p();
  m.clock_khz = 655360;
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.clock_khz = 9;   // rounds to 0
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.hsync_end = static_cast<uint16_t>(m.hsync_start + 1024);
  m.htotal = static_cast<uint16_t>(m.hsync_end + 10);
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.hsync_start = static_cast<uint16_t>(m.hdisplay + 1024);
  m.hsync_end = static_cast<uint16_t>(m.hsync_start + 10);
  m.htotal = static_cast<uint16_t>(m.hsync_end + 10);
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.vsync_start = static_cast<uint16_t>(m.vdisplay + 256);
  m.vsync_end = static_cast<uint16_t>(m.vsync_start + 2);
  m.vtotal = static_cast<uint16_t>(m.vsync_end + 2);
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.vsync_end = static_cast<uint16_t>(m.vsync_start + 64);
  m.vtotal = static_cast<uint16_t>(m.vsync_end + 2);
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.hdisplay = 4096; m.hsync_start = 4100; m.hsync_end = 4110; m.htotal = 4200;
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.htotal = static_cast<uint16_t>(m.hdisplay + 4096);
  CHECK(!sdvo_dtd_from_mode(m));
  m = mode_1080p();
  m.hsync_start = 1900;   // out of order
  CHECK(!sdvo_dtd_from_mode(m));
  CHECK(!sdvo_dtd_from_mode(DisplayMode{}));
  // Any 16 bytes decode without overrunning (bit flips of a good DTD).
  for (uint32_t bit = 0; bit < 128; ++bit) {
    SdvoDtd flipped = *d;
    uint8_t* bytes = bit < 64 ? flipped.part1 : flipped.part2;
    bytes[(bit % 64) / 8] = static_cast<uint8_t>(bytes[(bit % 64) / 8] ^ (1u << (bit % 8)));
    const DisplayMode back = sdvo_mode_from_dtd(flipped);
    CHECK(back.hdisplay <= back.hsync_start && back.hsync_start <= back.hsync_end && back.vdisplay <= back.vsync_start);
  }
}

static void test_protocol() {
  FakeDriverTime time;
  FakeSdvoChip fake;
  IntelDisplayLegacySdvoChip chip(fake, time, sdvo::kAddressPortB);
  CHECK(chip.address7() == 0x38);
  // Argument 0 goes to register 0x07: SET_TARGET_OUTPUT 0x0102 arrives little-endian.
  CHECK(chip.set_target_output(0x0102) == SdvoResult::Ok && fake.target_output == 0x0102);
  CHECK(fake.log.back().opcode == sdvo::kCmdSetTargetOutput && fake.log.back().args.size() == 2);
  CHECK(chip.set_in_out_map(0x0001, 0x0100) == SdvoResult::Ok && fake.in_out_map[0] == 1 && fake.in_out_map[1] == 0x100);
  CHECK(chip.set_target_input(false) == SdvoResult::Ok && fake.target_input == 0);
  CHECK(chip.set_target_input(true) == SdvoResult::Ok && fake.target_input == 1);
  CHECK(time.total_delay_us() == 0 && fake.status_reads == 4);

  // Pending: 5 reads 15 us apart, then 15 ms apart, 15 reads at most.
  fake.pending_reads = 3;
  CHECK(chip.set_active_outputs(1) == SdvoResult::Ok && time.total_delay_us() == 45);
  fake.pending_reads = 6;
  uint64_t before = time.total_delay_us();
  CHECK(chip.set_active_outputs(1) == SdvoResult::Ok && time.total_delay_us() - before == 5 * 15 + 15000);
  fake.pending_reads = 14;
  fake.status_reads = 0;
  before = time.total_delay_us();
  CHECK(chip.set_active_outputs(1) == SdvoResult::Ok && fake.status_reads == 15 && time.total_delay_us() - before == 5 * 15 + 9 * 15000);
  fake.pending_reads = 15;
  fake.status_reads = 0;
  CHECK(chip.set_active_outputs(1) == SdvoResult::Pending && fake.status_reads == 15);
  fake.pending_code = 5;   // "target not specified" is polled the same way
  fake.pending_reads = 2;
  CHECK(chip.set_active_outputs(1) == SdvoResult::Ok);
  fake.pending_reads = 0;
  fake.pending_code = 4;

  // Every status code.
  const struct { uint8_t code; SdvoResult result; } codes[] = {
      {0, SdvoResult::PowerOn}, {2, SdvoResult::NotSupported}, {3, SdvoResult::InvalidArgument},
      {6, SdvoResult::ScalingNotSupported}, {7, SdvoResult::UnknownStatus}, {0xFF, SdvoResult::UnknownStatus}};
  for (const auto& c : codes) {
    fake.forced_status[sdvo::kCmdSetActiveOutputs] = c.code;
    CHECK(chip.set_active_outputs(1) == c.result);
  }
  fake.forced_status.clear();
  CHECK(sdvo_display_status(SdvoResult::Pending) == DisplayStatus::Timeout && sdvo_display_status(SdvoResult::NotSupported) == DisplayStatus::Refused);
  CHECK(sdvo_display_status(SdvoResult::NoDevice) == DisplayStatus::LinkFailed && sdvo_display_status(SdvoResult::Ok) == DisplayStatus::Ok);
  CHECK(sdvo_display_status(SdvoResult::BadRequest) == DisplayStatus::InvalidArgument);
  CHECK(sdvo_result_name(SdvoResult::Pending)[0] == 'p' && sdvo_result_name(SdvoResult::BadReply)[0] == 'b');

  // Too many arguments or reply bytes: nothing sent.
  const size_t logged = fake.log.size();
  uint8_t nine[9] = {};
  CHECK(chip.command(0x05, ConstByteView(nine), ByteView()) == SdvoResult::BadRequest);
  CHECK(chip.command(0x02, ConstByteView(), ByteView(nine)) == SdvoResult::BadRequest);
  CHECK(chip.post_command(0x05, ConstByteView(nine)) == SdvoResult::BadRequest && fake.log.size() == logged);
  // A wrong argument count: the chip says invalid argument.
  uint8_t one[1] = {1};
  CHECK(chip.command(sdvo::kCmdSetActiveOutputs, ConstByteView(one), ByteView()) == SdvoResult::InvalidArgument);
  // No chip.
  fake.nak = true;
  CHECK(chip.set_active_outputs(0) == SdvoResult::NoDevice);
  fake.nak = false;
  // The chip stops answering after the opcode (status read fails), or before the reply.
  fake.nak_after_commands = static_cast<int>(fake.log.size()) + 1;
  uint16_t outs = 0;
  CHECK(chip.get_active_outputs(&outs) == SdvoResult::NoDevice);
  fake.nak_after_commands = -1;
  CHECK(chip.set_clock_rate_mult(3) == SdvoResult::BadRequest && chip.set_encode(2) == SdvoResult::BadRequest);
}

static void test_queries() {
  FakeDriverTime time;
  FakeSdvoChip fake(0x72);
  IntelDisplayLegacySdvoChip chip(fake, time, sdvo::kAddressPortC);
  SdvoCaps caps;
  fake.caps[6] = 0x01;
  fake.caps[7] = 0x01;
  CHECK(chip.get_caps(&caps) == SdvoResult::Ok && caps.output_flags == 0x0101 && caps.vendor_id == 4 && caps.num_inputs == 1);
  fake.attached = sdvo::kOutputTmds0;
  uint16_t attached = 0;
  CHECK(chip.get_attached_displays(&attached) == SdvoResult::Ok && attached == sdvo::kOutputTmds0);
  uint32_t lo = 0, hi = 0;
  CHECK(chip.get_input_pixel_clock_range(&lo, &hi) == SdvoResult::Ok && lo == 25000 && hi == 165000);
  CHECK(chip.get_output_pixel_clock_range(&lo, &hi) == SdvoResult::Ok && lo == 100000 && hi == 500000);
  fake.input_clock_min = 20000;   // above the maximum
  CHECK(chip.get_input_pixel_clock_range(&lo, &hi) == SdvoResult::BadReply && lo == 100000);
  uint8_t mults = 0, mult = 0;
  CHECK(chip.get_supported_clock_rate_mults(&mults) == SdvoResult::Ok && mults == 0x0B);
  CHECK(chip.set_clock_rate_mult(sdvo::kClockRateMult4X) == SdvoResult::Ok && chip.get_clock_rate_mult(&mult) == SdvoResult::Ok && mult == 8);
  bool in0 = false, in1 = true;
  CHECK(chip.get_trained_inputs(&in0, &in1) == SdvoResult::Ok && in0 && !in1);
  uint8_t dvi = 0, hdmi = 0;
  CHECK(chip.get_supported_encode(&dvi, &hdmi) == SdvoResult::Ok && dvi == 1 && hdmi == 1);
  uint8_t ccap = 0, stat = 0;
  CHECK(chip.get_colorimetry_cap(&ccap) == SdvoResult::Ok && ccap == 3);
  CHECK(chip.set_audio_state(sdvo::kAudioEldValid) == SdvoResult::Ok && chip.get_audio_state(&stat) == SdvoResult::Ok && stat == 1);
  // Timings: what was set reads back.
  const SdvoDtd dtd = *sdvo_dtd_from_mode(mode_720p());
  SdvoDtd back;
  CHECK(chip.set_input_timings(dtd) == SdvoResult::Ok && chip.get_input_timings(&back) == SdvoResult::Ok);
  CHECK(ConstByteView(back.part1).equals(ConstByteView(dtd.part1)) && ConstByteView(back.part2).equals(ConstByteView(dtd.part2)));
  CHECK(chip.set_target_output(sdvo::kOutputTmds0) == SdvoResult::Ok && chip.set_output_timings(dtd) == SdvoResult::Ok);
  CHECK(fake.output_timings[sdvo::kOutputTmds0].size() == 16);
  // A failed part 2 leaves the DTD untouched.
  fake.forced_status[sdvo::kCmdGetInputTimingsPart2] = 2;
  SdvoDtd untouched;
  CHECK(chip.get_input_timings(&untouched) == SdvoResult::NotSupported && untouched.part1[0] == 0);
  fake.forced_status.clear();

  // TV formats and SDTV resolutions.
  SdvoTvFormat f = SdvoTvFormat::only(SdvoTvStandard::PalB);
  CHECK(f.bytes[0] == 0x08 && f.has(SdvoTvStandard::PalB) && !f.has(SdvoTvStandard::NtscM) && !f.empty());
  f.set(SdvoTvStandard::Eia7702a480p60, true);
  CHECK(f.bytes[5] == 0x10);
  f.set(SdvoTvStandard::PalB, false);
  f.set(SdvoTvStandard::Eia7702a480p60, false);
  CHECK(f.empty() && !f.has(static_cast<SdvoTvStandard>(45)));
  f.set(SdvoTvStandard::Secam60, true);
  CHECK(f.bytes[2] == 0x04);
  CHECK(chip.set_tv_format(f) == SdvoResult::Ok && fake.tv_format[2] == 0x04);
  SdvoTvFormat got;
  CHECK(chip.get_tv_format(&got) == SdvoResult::Ok && got.has(SdvoTvStandard::Secam60));
  fake.supported_tv[0] = 0x09;   // NTSC-M, PAL-B
  CHECK(chip.get_supported_tv_formats(&got) == SdvoResult::Ok && got.has(SdvoTvStandard::NtscM) && got.has(SdvoTvStandard::PalB) &&
        !got.has(SdvoTvStandard::NtscJ));
  fake.sdtv_reply[0] = 0x20;   // 640x480
  fake.sdtv_reply[2] = 0x06;   // 1024x768, 1280x1024
  uint32_t res = 0;
  CHECK(chip.get_sdtv_resolutions(SdvoTvStandard::PalM, &res) == SdvoResult::Ok && res == ((1u << 5) | (1u << 17) | (1u << 18)));
  CHECK(fake.last(sdvo::kCmdGetSdtvResolutionSupport)->args == std::vector<uint8_t>({0x00, 0x01, 0x00}));
  CHECK(chip.get_sdtv_resolutions(SdvoTvStandard::Smpte296m720p60, &res) == SdvoResult::BadRequest);
  CHECK(sdvo_sdtv_resolution(5).width == 640 && sdvo_sdtv_resolution(5).height == 480);
  CHECK(sdvo_sdtv_resolution(18).width == 1280 && sdvo_sdtv_resolution(18).height == 1024 && sdvo_sdtv_resolution(19).width == 0);

  // Preferred input timing: the arguments of the companion layout.
  fake.forced_status.clear();
  const SdvoDtd pref = *sdvo_dtd_from_mode(mode_vga(), 0x80);
  for (int i = 0; i < 8; ++i) {
    fake.preferred[i] = pref.part1[i];
    fake.preferred[8 + i] = pref.part2[i];
  }
  SdvoPreferredTimingRequest request{74250, 1280, 720, true, true};
  SdvoDtd p;
  CHECK(chip.preferred_input_timing(request, &p) == SdvoResult::Ok && p.sdvo_flags() == 0x80);
  CHECK(fake.preferred_request == std::vector<uint8_t>({0x01, 0x1D, 0x00, 0x05, 0xD0, 0x02, 0x03}));
  request.clock_khz = 700000;
  CHECK(chip.preferred_input_timing(request, &p) == SdvoResult::BadRequest);
  // No output timing for the target: the chip stays at "target not specified", which ends as Pending after 15 reads.
  request.clock_khz = 74250;
  CHECK(chip.set_target_output(sdvo::kOutputSvid0) == SdvoResult::Ok);
  CHECK(chip.preferred_input_timing(request, &p) == SdvoResult::Pending);
}

// Hotplug commands (Tables.md table 4, opcodes 0x0C to 0x0F) and the interrupt event source reply (Sdvo.md section 7).
static void test_hotplug_commands() {
  FakeDriverTime time;
  FakeSdvoChip fake(0x70);
  IntelDisplayLegacySdvoChip chip(fake, time, sdvo::kAddressPortB);
  fake.hotplug_support = static_cast<uint16_t>(sdvo::kOutputTmds0 | sdvo::kOutputTmds1);
  uint16_t outputs = 0;
  CHECK(chip.get_hot_plug_support(&outputs) == SdvoResult::Ok && outputs == (sdvo::kOutputTmds0 | sdvo::kOutputTmds1));
  CHECK(chip.set_active_hot_plug(sdvo::kOutputTmds1) == SdvoResult::Ok && fake.hotplug_active == sdvo::kOutputTmds1);
  CHECK(fake.log.back().opcode == sdvo::kCmdSetActiveHotPlug && fake.log.back().args.size() == 2 && fake.log.back().args[0] == 0x00 &&
        fake.log.back().args[1] == static_cast<uint8_t>(sdvo::kOutputTmds1 >> 8));
  CHECK(chip.get_active_hot_plug(&outputs) == SdvoResult::Ok && outputs == sdvo::kOutputTmds1);
  fake.interrupt_outputs = sdvo::kOutputTmds0;
  fake.interrupt_flags = 2;
  SdvoInterruptEvents events;
  CHECK(chip.get_interrupt_event_source(&events) == SdvoResult::Ok && events.outputs == sdvo::kOutputTmds0 && !events.ambient_light &&
        events.hdmi_audio_encrypt_change);
  // A chip that does not know the command: NotSupported, nothing changed.
  fake.unsupported.insert(static_cast<uint8_t>(sdvo::kCmdGetHotPlugSupport));
  outputs = 0x1234;
  CHECK(chip.get_hot_plug_support(&outputs) == SdvoResult::NotSupported && outputs == 0x1234);
  fake.forced_status[sdvo::kCmdGetInterruptEventSource] = 2;
  SdvoInterruptEvents untouched;
  untouched.outputs = 0x55;
  CHECK(chip.get_interrupt_event_source(&untouched) == SdvoResult::NotSupported && untouched.outputs == 0x55);
  // The reply decoder: every truncation refused, every single-bit flip lands in exactly one field.
  const uint8_t reply[3] = {0x01, 0x40, 0x01};
  for (uint32_t n = 0; n < 3; ++n) CHECK(!sdvo_interrupt_events_from_reply(ConstByteView(reply).first(n)).has_value());
  const Optional<SdvoInterruptEvents> base = sdvo_interrupt_events_from_reply(ConstByteView(reply));
  CHECK(base.has_value() && base->outputs == 0x4001 && base->ambient_light && !base->hdmi_audio_encrypt_change);
  for (uint32_t bit = 0; bit < 24; ++bit) {
    uint8_t flipped[3] = {reply[0], reply[1], reply[2]};
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    const Optional<SdvoInterruptEvents> e = sdvo_interrupt_events_from_reply(ConstByteView(flipped));
    CHECK(e.has_value());
    if (!e) continue;
    const uint32_t changed = (e->outputs != base->outputs) + (e->ambient_light != base->ambient_light) +
                             (e->hdmi_audio_encrypt_change != base->hdmi_audio_encrypt_change);
    CHECK(changed == (bit < 18 ? 1u : 0u));   // bits 7:2 of byte 2 are padding
  }
}

static void test_hbuf() {
  FakeDriverTime time;
  FakeSdvoChip fake;
  IntelDisplayLegacySdvoChip chip(fake, time, sdvo::kAddressPortB);
  fake.hbuf_size[sdvo::kHbufIndexAvi] = 32;
  fake.hbuf_size[sdvo::kHbufIndexEld] = 0;   // empty buffer: size 0
  uint8_t avi[17];
  for (int i = 0; i < 17; ++i) avi[i] = static_cast<uint8_t>(0x80 + i);
  fake.log.clear();
  CHECK(chip.write_hbuf(sdvo::kHbufIndexAvi, ConstByteView(avi), sdvo::kHbufTxVsync) == SdvoResult::Ok);
  // SET_HBUF_INDEX [1, 0], GET_HBUF_INFO, four 8-byte chunks to the 32-byte size, the rate.
  const std::vector<uint8_t> want = {0x93, 0x95, 0x98, 0x98, 0x98, 0x98, 0x9A};
  CHECK(fake.opcodes() == want);
  CHECK(fake.log[0].args == std::vector<uint8_t>({1, 0}));
  CHECK(fake.hbuf[1].size() == 32 && fake.hbuf[1][0] == 0x80 && fake.hbuf[1][16] == 0x90 && fake.hbuf[1][17] == 0 && fake.hbuf[1][31] == 0);
  CHECK(fake.hbuf_rate[1] == 0xC0);
  uint8_t out[40] = {};
  uint32_t size = 0;
  CHECK(chip.read_hbuf(sdvo::kHbufIndexAvi, ByteView(out), &size) == SdvoResult::Ok && size == 32 && out[16] == 0x90 && out[17] == 0);
  uint8_t small[3] = {};
  CHECK(chip.read_hbuf(sdvo::kHbufIndexAvi, ByteView(small), &size) == SdvoResult::Ok && size == 32 && small[2] == 0x82);
  // Too big for the buffer, an empty buffer, more than a buffer can be.
  uint8_t big[33] = {};
  CHECK(chip.write_hbuf(sdvo::kHbufIndexAvi, ConstByteView(big), sdvo::kHbufTxVsync) == SdvoResult::BadReply);
  CHECK(chip.write_hbuf(sdvo::kHbufIndexEld, ConstByteView(avi), sdvo::kHbufTxDisabled) == SdvoResult::BadReply);
  CHECK(chip.write_hbuf(sdvo::kHbufIndexEld, ConstByteView(), sdvo::kHbufTxDisabled) == SdvoResult::Ok);
  uint8_t huge[257] = {};
  CHECK(chip.write_hbuf(sdvo::kHbufIndexAvi, ConstByteView(huge), sdvo::kHbufTxVsync) == SdvoResult::BadRequest);
  // A 2-byte buffer (GET_HBUF_INFO 1) written once.
  fake.hbuf_size[2] = 2;
  CHECK(chip.write_hbuf(2, ConstByteView(avi, 2), sdvo::kHbufTxOnce) == SdvoResult::Ok && fake.hbuf_rate[2] == 0x80);
  // A failing chunk stops the write.
  fake.forced_status[sdvo::kCmdSetHbufData] = 3;
  CHECK(chip.write_hbuf(sdvo::kHbufIndexAvi, ConstByteView(avi), sdvo::kHbufTxVsync) == SdvoResult::InvalidArgument);
}

static void test_ddc() {
  FakeDriverTime time;
  FakeSdvoChip fake;
  fake.edid = edid_block();
  IntelDisplayLegacySdvoChip chip(fake, time, sdvo::kAddressPortB);
  IntelDisplayLegacySdvoDdc ddc(chip, sdvo::kControlBusDdc2);
  HostAllocator heap;
  ByteBuffer edid(heap);
  fake.status_reads = 0;
  CHECK(i2c_edid::read(ddc, &edid));
  CHECK(edid.size() == 128 && edid.view().equals(ConstByteView(fake.edid.data(), 128)));
  CHECK(fake.ddc_bus == sdvo::kControlBusDdc2 && fake.status_reads == 0 && fake.ddc_transfers >= 1);
  // The monitor is not reachable without the switch, nor when a status read comes between the switch and the transaction.
  uint8_t offset[1] = {0};
  uint8_t data[8] = {};
  II2cBus::Message m[2] = {{0x50, false, ByteView(offset)}, {0x50, true, ByteView(data)}};
  CHECK(!fake.transfer(ArrayView<II2cBus::Message>(m)));
  CHECK(chip.set_control_bus_switch(sdvo::kControlBusDdc2) == SdvoResult::Ok);
  CHECK(!fake.transfer(ArrayView<II2cBus::Message>(m)));
  // No chip: the switch fails and so does the transfer.
  fake.nak = true;
  CHECK(!ddc.transfer(ArrayView<II2cBus::Message>(m)));
}

static void test_port_values() {
  SdvoPortSettings s;
  // i915G: phase 9, border, multiplier in the port, no sync polarities, preserved bits of SDVOB.
  const Chip i915 = make_chip(Platform::I915G);
  s.pipe = 1;
  s.pixel_multiplier = 4;
  s.hsync_high = true;
  s.stall = true;
  const uint32_t keep = reg::kSdvobPreserveMask | reg::kSdvoEnable | 0x3u;
  const Optional<uint32_t> v = sdvo_port_value(i915, 1, s, keep);
  CHECK(v && *v == ((reg::kSdvobPreserveMask & keep) | reg::kSdvoBorderEnable | reg::kSdvoPipeSelMask | reg::kSdvoStallSelect |
                    (9u << 19) | (3u << 23)));
  // SDVOC keeps only its own bits.
  const Optional<uint32_t> c = sdvo_port_value(i915, 2, s, 0xFFFFFFFFu);
  CHECK(c && (*c & reg::kSdvocPreserveMask) == reg::kSdvocPreserveMask && (*c & reg::kSdvobPcieConcurrency) == 0 &&
        (*c & 0x10000u) == 0 && (*c & reg::kSdvoEnable) == 0);
  // i945G: the multiplier lives in the DPLL.
  const Optional<uint32_t> i945 = sdvo_port_value(make_chip(Platform::I945G), 1, s, 0);
  CHECK(i945 && (*i945 & reg::kSdvoPortMultiplyMask.mask()) == 0 && reg::kSdvoPhaseSelectMask.take(*i945) == 9);
  // G45: phase 0, sync polarities.
  s.vsync_high = true;
  const Optional<uint32_t> g45 = sdvo_port_value(make_chip(Platform::G45), 1, s, 0);
  CHECK(g45 && *g45 == (reg::kSdvoBorderEnable | reg::kSdvoPipeSelMask | reg::kSdvoStallSelect | reg::kSdvoHsyncActiveHigh |
                        reg::kSdvoVsyncActiveHigh));
  // Ibex Peak: no border, no stall, pipe bit 30; Cougar Point pipe 30:29 up to pipe C.
  const Optional<uint32_t> ibx = sdvo_port_value(make_chip(Platform::Ironlake, Pch::IbexPeak), 1, s, 0xFFFFFFFFu);
  CHECK(ibx && *ibx == (reg::kSdvoPipeSelMask | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh));
  s.pipe = 2;
  const Optional<uint32_t> cpt = sdvo_port_value(make_chip(Platform::IvyBridge, Pch::CougarPoint), 1, s, 0);
  CHECK(cpt && *cpt == ((2u << 29) | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh));
  // Refusals: pipe C on GMCH and IBX, port C on the PCH, a multiplier outside 1-6, platforms without SDVO.
  CHECK(!sdvo_port_value(make_chip(Platform::G45), 1, s, 0) && !sdvo_port_value(make_chip(Platform::Ironlake, Pch::IbexPeak), 1, s, 0));
  s.pipe = 0;
  CHECK(!sdvo_port_value(make_chip(Platform::Ironlake, Pch::IbexPeak), 2, s, 0));
  CHECK(!sdvo_port_register(make_chip(Platform::SandyBridge, Pch::CougarPoint), 2));
  CHECK(sdvo_port_register(make_chip(Platform::SandyBridge, Pch::CougarPoint), 1)->offset == 0xE1140);
  CHECK(sdvo_port_register(make_chip(Platform::I965G), 2)->offset == 0x61160);
  s.pixel_multiplier = 7;
  CHECK(!sdvo_port_value(make_chip(Platform::I915G), 1, s, 0));
  s.pixel_multiplier = 0;
  CHECK(!sdvo_port_value(make_chip(Platform::G45), 1, s, 0));
  CHECK(!sdvo_port_layout(make_chip(Platform::Haswell, Pch::LynxPointH), 1) && !sdvo_port_layout(make_chip(Platform::Valleyview), 1));
  CHECK(!sdvo_port_layout(make_chip(Platform::I830), 1) && !sdvo_port_layout(make_chip(Platform::G45), 3));
  CHECK(sdvo_pixel_multiplier(100000) == 1 && sdvo_pixel_multiplier(99999) == 2 && sdvo_pixel_multiplier(50000) == 2 &&
        sdvo_pixel_multiplier(49999) == 4);
  CHECK(sdvo_clock_rate_mult_code(1) == 1 && sdvo_clock_rate_mult_code(2) == 2 && sdvo_clock_rate_mult_code(4) == 8 &&
        sdvo_clock_rate_mult_code(3) == 0);
}

static void test_port_writes() {
  // GMCH: the target, then SDVOB and SDVOC twice with their own values.
  Rig rig(Platform::G45);
  rig.mmio.poke(0x61140, 0x00000004u);   // port B: detected, off
  IntelDisplayLegacySdvoPort port(rig.io, 2);
  CHECK(port.exists() && port.layout() == SdvoPortLayout::Gmch && port.port() == 2);
  SdvoPortSettings s;
  CHECK(port.enable() == DisplayStatus::WrongState);
  CHECK(port.prepare(s) == DisplayStatus::Ok);
  const uint32_t c = reg::kSdvoBorderEnable;
  auto w = writes_between(rig.mmio, 0x61140, 0x61160);
  CHECK(w.size() == 5 && w[0].offset == 0x61160 && w[0].value == c && w[1].offset == 0x61140 && w[1].value == 4 && w[2].offset == 0x61160 &&
        w[2].value == c && w[3].offset == 0x61140 && w[4].offset == 0x61160);
  rig.mmio.clear_log();
  CHECK(port.enable() == DisplayStatus::Ok && port.enabled());
  CHECK(rig.mmio.peek(0x61160) == (c | reg::kSdvoEnable) && rig.mmio.peek(0x61140) == 4);
  CHECK(port.prepare(s) == DisplayStatus::WrongState);
  s.pipe = 2;
  IntelDisplayLegacySdvoPort b(rig.io, 1);
  CHECK(b.detected() && !b.enabled() && b.prepare(s) == DisplayStatus::InvalidArgument);
  CHECK(port.disable() == DisplayStatus::Ok && !port.enabled());

  // Ibex Peak: two writes each; pipe B workaround on disable.
  Rig ibx(Platform::Ironlake, Pch::IbexPeak);
  IntelDisplayLegacySdvoPort p(ibx.io, 1);
  s.pipe = 1;
  CHECK(p.prepare(s) == DisplayStatus::Ok);
  CHECK(ibx.mmio.writes_to(0xE1140).size() == 2);
  CHECK(p.enable() == DisplayStatus::Ok);
  ibx.mmio.clear_log();
  CHECK(p.disable() == DisplayStatus::Ok);
  const std::vector<uint64_t> d = ibx.mmio.writes_to(0xE1140);
  const uint64_t on_b = reg::kSdvoPipeSelMask;
  CHECK(d.size() == 6 && d[0] == on_b && d[1] == on_b && d[2] == reg::kSdvoEnable && d[3] == reg::kSdvoEnable && d[4] == 0 && d[5] == 0);
  // Cougar Point: one write.
  Rig cpt(Platform::SandyBridge, Pch::CougarPoint);
  IntelDisplayLegacySdvoPort q(cpt.io, 1);
  CHECK(q.prepare(s) == DisplayStatus::Ok && cpt.mmio.writes_to(0xE1140).size() == 1);
  IntelDisplayLegacySdvoPort none(cpt.io, 2);
  CHECK(!none.exists() && none.prepare(s) == DisplayStatus::WrongPlatform && none.enable() == DisplayStatus::WrongPlatform &&
        none.disable() == DisplayStatus::WrongPlatform && !none.detected());
}

struct EncoderRig {
  Rig rig;
  FakeSdvoChip fake;
  IntelDisplayLegacySdvoChip chip;
  IntelDisplayLegacySdvoPort port;
  explicit EncoderRig(Platform platform, Pch pch = Pch::None, bool mobile = false)
      : rig(platform, pch, mobile), chip(fake, rig.time, sdvo::kAddressPortB), port(rig.io, 1) {}
};

static EncoderContext context(const DisplayMode& mode, uint8_t pipe = 0) {
  EncoderContext c;
  c.pipe = pipe;
  c.transcoder = pipe;
  c.mode = mode;
  c.port_clock_khz = mode.clock_khz * sdvo_pixel_multiplier(mode.clock_khz);
  return c;
}

static void test_encoder_hdmi() {
  EncoderRig e(Platform::G45);
  model_frames(e.rig, 0);
  e.fake.hbuf_size[sdvo::kHbufIndexAvi] = 17;
  e.fake.hbuf_size[sdvo::kHbufIndexEld] = 64;
  uint8_t avi[17] = {0x82, 0x02, 0x0D, 0x55};
  uint8_t eld[20] = {0x10, 0x00, 0x05};
  SdvoOutputSettings s;
  s.output = sdvo::kOutputTmds0;
  s.hdmi = true;
  s.limited_range = true;
  s.avi = ConstByteView(avi);
  s.eld = ConstByteView(eld);
  IntelDisplayLegacySdvoEncoder enc(e.rig.io, e.port, e.chip, s, nullptr);
  CHECK(enc.outputs() == kOutputSdvoB && enc.pll_output() == PllOutput::Sdvo && enc.sdvo_timing());
  const DisplayMode mode = mode_720p();
  DisplayMode pipe;
  CHECK(enc.compute(mode, &pipe) == DisplayStatus::Ok && same_mode(pipe, mode) && enc.pixel_multiplier() == 2);
  CHECK(e.fake.log.empty());   // TMDS: no chip command to compute
  const EncoderContext ctx = context(mode);
  CHECK(enc.pre_enable(ctx) == DisplayStatus::Ok);
  const std::vector<uint8_t> want = {0x07, 0x11, 0x16, 0x17, 0x10, 0x9F, 0x8D, 0x8E, 0x93, 0x95, 0x98, 0x98, 0x98, 0x9A, 0x8B,
                                     0x91, 0x93, 0x95, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x98, 0x9A, 0x91, 0x14, 0x15, 0x21};
  CHECK(e.fake.opcodes() == want);
  CHECK(e.fake.in_out_map[0] == sdvo::kOutputTmds0 && e.fake.target_output == sdvo::kOutputTmds0 && e.fake.target_input == 0);
  CHECK(e.fake.encode == 1 && e.fake.colorimetry == sdvo::kColorimetryRgb220 && e.fake.pixel_repli == 0);
  CHECK(e.fake.hbuf[1][0] == 0x82 && e.fake.hbuf[1].size() == 17 && e.fake.hbuf_rate[1] == sdvo::kHbufTxVsync);
  CHECK(e.fake.hbuf[0][0] == 0x10 && e.fake.hbuf[0][2] == 0x05 && e.fake.hbuf[0][20] == 0 && e.fake.hbuf_rate[0] == sdvo::kHbufTxDisabled);
  CHECK(e.fake.audio_stat == (sdvo::kAudioEldValid | sdvo::kAudioPresenceDetect));
  const SdvoDtd dtd = *sdvo_dtd_from_mode(mode);
  std::vector<uint8_t> both(dtd.part1, dtd.part1 + 8);
  both.insert(both.end(), dtd.part2, dtd.part2 + 8);
  CHECK(e.fake.input_timings == both && e.fake.output_timings[sdvo::kOutputTmds0] == both);
  CHECK(e.fake.clock_mult == sdvo::kClockRateMult2X);
  // The port: pipe A, sync polarities, border, no enable, no audio yet.
  CHECK(e.rig.mmio.peek(0x61140) == (reg::kSdvoBorderEnable | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh));
  e.fake.log.clear();
  const uint64_t delays = e.rig.time.delay_count();
  CHECK(enc.enable(ctx) == DisplayStatus::Ok);
  CHECK(e.rig.mmio.peek(0x61140) == (reg::kSdvoBorderEnable | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh | reg::kSdvoEnable |
                                     reg::kHdmiAudioEnable));
  CHECK(e.fake.opcodes() == std::vector<uint8_t>({0x03, 0x05}) && e.fake.active == sdvo::kOutputTmds0);
  CHECK(e.rig.time.delay_count() == delays);   // the frame counter stepped on each read
  e.fake.log.clear();
  CHECK(enc.disable(ctx) == DisplayStatus::Ok && enc.post_disable(ctx) == DisplayStatus::Ok);
  CHECK(e.fake.opcodes() == std::vector<uint8_t>({0x05, 0x91}) && e.fake.active == 0 && e.fake.audio_stat == 0);
  CHECK((e.rig.mmio.peek(0x61140) & (reg::kSdvoEnable | reg::kHdmiAudioEnable)) == 0);

  // Full range and a chip without RGB220: RGB256.
  EncoderRig f(Platform::G45);
  model_frames(f.rig, 1);
  f.fake.colorimetry_caps = sdvo::kColorimetryRgb256;
  SdvoOutputSettings plain;
  plain.output = sdvo::kOutputTmds0;
  plain.hdmi = true;
  plain.limited_range = true;
  plain.pixel_replication = true;
  IntelDisplayLegacySdvoEncoder g(f.rig.io, f.port, f.chip, plain, nullptr);
  CHECK(g.pre_enable(context(mode_1080p(), 1)) == DisplayStatus::Ok);   // compute() happens on the way for TMDS
  CHECK(f.fake.colorimetry == sdvo::kColorimetryRgb256 && f.fake.pixel_repli == 1 && f.fake.clock_mult == 1);
  CHECK(f.fake.last(sdvo::kCmdSetHbufIndex) == nullptr && f.fake.last(sdvo::kCmdSetAudioStat) == nullptr);
  CHECK((f.rig.mmio.peek(0x61140) & reg::kSdvoPipeSelMask) != 0);
  CHECK(g.enable(context(mode_1080p(), 1)) == DisplayStatus::Ok && (f.rig.mmio.peek(0x61140) & reg::kHdmiAudioEnable) == 0);
  // A chip without the colorimetry query: RGB256 still set.
  EncoderRig h(Platform::G45);
  h.fake.unsupported.insert(sdvo::kCmdGetColorimetryCap);
  IntelDisplayLegacySdvoEncoder k(h.rig.io, h.port, h.chip, plain, nullptr);
  CHECK(k.pre_enable(context(mode_1080p())) == DisplayStatus::Ok && h.fake.colorimetry == sdvo::kColorimetryRgb256);
}

static void test_encoder_dvi_and_failures() {
  // DVI on a chip without the encode commands; VGA mode (4x).
  EncoderRig e(Platform::I945G);
  e.fake.unsupported.insert(sdvo::kCmdSetEncode);
  SdvoOutputSettings s;
  s.output = sdvo::kOutputTmds0;
  IntelDisplayLegacySdvoEncoder enc(e.rig.io, e.port, e.chip, s, nullptr);
  const DisplayMode vga = mode_vga();
  CHECK(enc.pre_enable(context(vga)) == DisplayStatus::Ok && e.fake.clock_mult == sdvo::kClockRateMult4X && e.fake.encode == -1);
  CHECK(e.fake.last(sdvo::kCmdSetColorimetry) == nullptr);
  CHECK(e.rig.mmio.peek(0x61140) == (reg::kSdvoBorderEnable | (9u << 19)));   // Gen3: phase 9, no polarities, multiplier in the DPLL
  // Gen3 vblank wait by the scan line: PIPEDSL runs through the frame.
  uint32_t line = 0;
  e.rig.mmio.define(e.rig.io.address(reg::kPipedsl, 0)).on_read([&line](uint64_t) -> uint64_t {
    line = (line + 37) % 525;
    return line;
  });
  CHECK(enc.enable(context(vga)) == DisplayStatus::Ok && e.fake.active == sdvo::kOutputTmds0);
  // A stuck scan line: the vblank wait times out and the port goes off again.
  EncoderRig stuck(Platform::I945G);
  IntelDisplayLegacySdvoEncoder es(stuck.rig.io, stuck.port, stuck.chip, s, nullptr);
  CHECK(es.pre_enable(context(vga)) == DisplayStatus::Ok);
  CHECK(es.enable(context(vga)) == DisplayStatus::Timeout && !stuck.port.enabled() && stuck.fake.active == 0);

  // Input not trained: LinkFailed, port off, no output activated.
  EncoderRig t(Platform::G45);
  model_frames(t.rig, 0);
  t.fake.input0_trained = false;
  IntelDisplayLegacySdvoEncoder et(t.rig.io, t.port, t.chip, s, nullptr);
  CHECK(et.pre_enable(context(mode_720p())) == DisplayStatus::Ok);
  CHECK(et.enable(context(mode_720p())) == DisplayStatus::LinkFailed && !t.port.enabled() && t.fake.active == 0);
  // A chip without GET_TRAINED_INPUTS is trusted.
  t.fake.unsupported.insert(sdvo::kCmdGetTrainedInputs);
  CHECK(et.pre_enable(context(mode_720p())) == DisplayStatus::Ok && et.enable(context(mode_720p())) == DisplayStatus::Ok);
  // SET_ACTIVE_OUTPUTS refused: the port goes off.
  CHECK(et.disable(context(mode_720p())) == DisplayStatus::Ok);
  t.fake.forced_status[sdvo::kCmdSetActiveOutputs] = 3;
  CHECK(et.pre_enable(context(mode_720p())) == DisplayStatus::Ok);
  CHECK(et.enable(context(mode_720p())) == DisplayStatus::InvalidArgument && !t.port.enabled() &&
        et.last_result() == SdvoResult::InvalidArgument);
  // disable() reports the refusal but still switches the port off.
  CHECK(t.port.prepare(SdvoPortSettings{}) == DisplayStatus::Ok && t.port.enable() == DisplayStatus::Ok);
  CHECK(et.disable(context(mode_720p())) == DisplayStatus::InvalidArgument && !t.port.enabled());
  t.fake.forced_status.clear();

  // The chip vanishes in the middle of pre_enable: LinkFailed, the port register untouched.
  EncoderRig n(Platform::G45);
  n.fake.nak_after_commands = 3;
  IntelDisplayLegacySdvoEncoder en(n.rig.io, n.port, n.chip, s, nullptr);
  CHECK(en.pre_enable(context(mode_720p())) == DisplayStatus::LinkFailed && en.last_result() == SdvoResult::NoDevice);
  CHECK(n.rig.mmio.writes_to(0x61140).empty());
  // HDMI where SET_ENCODE fails: refused.
  EncoderRig r(Platform::G45);
  r.fake.unsupported.insert(sdvo::kCmdSetEncode);
  SdvoOutputSettings hs = s;
  hs.hdmi = true;
  IntelDisplayLegacySdvoEncoder er(r.rig.io, r.port, r.chip, hs, nullptr);
  CHECK(er.pre_enable(context(mode_720p())) == DisplayStatus::Refused);
  // An AVI infoframe larger than the chip's buffer.
  EncoderRig big(Platform::G45);
  big.fake.hbuf_size[sdvo::kHbufIndexAvi] = 8;
  uint8_t avi[17] = {};
  hs.avi = ConstByteView(avi);
  IntelDisplayLegacySdvoEncoder eb(big.rig.io, big.port, big.chip, hs, nullptr);
  CHECK(eb.pre_enable(context(mode_720p())) == DisplayStatus::LinkFailed && eb.last_result() == SdvoResult::BadReply);

  // Settings and context errors.
  EncoderRig x(Platform::G45);
  SdvoOutputSettings two;
  two.output = sdvo::kOutputTmds0 | sdvo::kOutputRgb0;
  IntelDisplayLegacySdvoEncoder ex(x.rig.io, x.port, x.chip, two, nullptr);
  DisplayMode pipe;
  CHECK(ex.compute(mode_720p(), &pipe) == DisplayStatus::InvalidArgument && ex.pre_enable(context(mode_720p())) == DisplayStatus::InvalidArgument);
  IntelDisplayLegacySdvoEncoder ok(x.rig.io, x.port, x.chip, s, nullptr);
  CHECK(ok.compute(mode_720p(), &pipe) == DisplayStatus::Ok);
  CHECK(ok.pre_enable(context(mode_1080p())) == DisplayStatus::WrongState);   // not the computed mode
  DisplayMode bad = mode_720p();
  bad.hsync_start = 100;
  CHECK(ok.compute(bad, &pipe) == DisplayStatus::InvalidArgument);
  // A pipe the port cannot select (pipe C does not exist on G45).
  IntelDisplayLegacySdvoEncoder pc(x.rig.io, x.port, x.chip, s, nullptr);
  CHECK(pc.pre_enable(context(mode_720p(), 2)) == DisplayStatus::InvalidArgument);
  // A platform without the port.
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  IntelDisplayLegacySdvoPort hp(hsw.io, 1);
  IntelDisplayLegacySdvoEncoder eh(hsw.io, hp, x.chip, s, nullptr);
  CHECK(!hp.exists() && eh.compute(mode_720p(), &pipe) == DisplayStatus::InvalidArgument);
}

static void test_encoder_tv() {
  // An SDVO TV encoder on i945G: the chip's preferred timing is the pipe mode, its stall flag sets the port's stall bit.
  EncoderRig e(Platform::I945G);
  DisplayMode tv = mode_vga();
  tv.clock_khz = 27000;
  tv.interlace = true;
  DisplayMode chip_pipe = mode_vga();
  chip_pipe.clock_khz = 107500;   // what an SDVO TV chip asks the pipe for (inside the TV PLL range)
  const SdvoDtd pref = *sdvo_dtd_from_mode(chip_pipe, sdvo::kNeedToStall);
  for (int i = 0; i < 8; ++i) {
    e.fake.preferred[i] = pref.part1[i];
    e.fake.preferred[8 + i] = pref.part2[i];
  }
  SdvoOutputSettings s;
  s.output = sdvo::kOutputSvid0;
  s.scaled = true;
  IntelDisplayLegacySdvoEncoder none(e.rig.io, e.port, e.chip, s, nullptr);
  DisplayMode pipe;
  CHECK(none.compute(tv, &pipe) == DisplayStatus::InvalidArgument);   // a TV output needs a format
  CHECK(none.pre_enable(context(chip_pipe)) == DisplayStatus::WrongState);   // and compute() first
  s.tv_format = SdvoTvFormat::only(SdvoTvStandard::NtscM);
  IntelDisplayLegacySdvoEncoder enc(e.rig.io, e.port, e.chip, s, nullptr);
  CHECK(enc.compute(tv, &pipe) == DisplayStatus::Ok && same_mode(pipe, chip_pipe) && enc.pixel_multiplier() == 1);
  CHECK(e.fake.opcodes() == std::vector<uint8_t>({0x11, 0x16, 0x17, 0x1A, 0x1B, 0x1C}));
  CHECK(e.fake.preferred_request == std::vector<uint8_t>({0x8C, 0x0A, 0x80, 0x02, 0xE0, 0x01, 0x03}));
  e.fake.log.clear();
  CHECK(enc.pre_enable(context(pipe)) == DisplayStatus::Ok);
  CHECK(e.fake.opcodes() == std::vector<uint8_t>({0x07, 0x11, 0x16, 0x17, 0x10, 0x29, 0x14, 0x15, 0x21}));
  CHECK(e.fake.tv_format[0] == 0x01 && e.fake.input_timings[13] == sdvo::kNeedToStall);
  CHECK((e.rig.mmio.peek(0x61140) & reg::kSdvoStallSelect) != 0);
  // The PLL for this pipe clock: the fixed SDVO TV dividers (section 12.13.2 step 4).
  CHECK(sdvo_tv_pll(pipe.clock_khz).has_value());
  // The chip refuses the TV format.
  e.fake.forced_status[sdvo::kCmdSetTvFormat] = 3;
  CHECK(enc.pre_enable(context(pipe)) == DisplayStatus::InvalidArgument);
  e.fake.forced_status.clear();
  // A preferred timing the chip cannot give (scaling refused).
  e.fake.forced_status[sdvo::kCmdCreatePreferredInputTiming] = 6;
  CHECK(enc.compute(tv, &pipe) == DisplayStatus::Refused && enc.last_result() == SdvoResult::ScalingNotSupported);
  CHECK(enc.pre_enable(context(chip_pipe)) == DisplayStatus::WrongState);   // the failed compute() cleared the plan
  e.fake.forced_status.clear();
  // A nonsense DTD from the chip: refused as a bad reply.
  for (int i = 0; i < 16; ++i) e.fake.preferred[i] = 0;
  CHECK(enc.compute(tv, &pipe) == DisplayStatus::LinkFailed && enc.last_result() == SdvoResult::BadReply);

  // An SDVO LVDS on Ibex Peak: preferred timing, no stall bit on the PCH.
  EncoderRig l(Platform::Ironlake, Pch::IbexPeak, true);
  for (int i = 0; i < 8; ++i) {
    l.fake.preferred[i] = pref.part1[i];
    l.fake.preferred[8 + i] = pref.part2[i];
  }
  SdvoOutputSettings ls;
  ls.output = sdvo::kOutputLvds0;
  IntelDisplayLegacySdvoEncoder el(l.rig.io, l.port, l.chip, ls, nullptr);
  CHECK(el.compute(mode_720p(), &pipe) == DisplayStatus::Ok && el.pre_enable(context(pipe, 1)) == DisplayStatus::Ok);
  CHECK(l.fake.last(sdvo::kCmdSetTvFormat) == nullptr && (l.rig.mmio.peek(0xE1140) & reg::kSdvoStallSelect) == 0);
  CHECK((l.rig.mmio.peek(0xE1140) & reg::kSdvoPipeSelMask) != 0);
}

static void test_wait_vblanks() {
  Rig g45(Platform::G45);
  model_frames(g45, 1);
  CHECK(wait_vblanks(g45.io, 1, mode_vga(), 2) == DisplayStatus::Ok);
  CHECK(wait_vblanks(g45.io, 0, mode_vga(), 1) == DisplayStatus::Timeout);   // pipe A's counter stands still
  CHECK(wait_vblanks(g45.io, 2, mode_vga(), 1) == DisplayStatus::InvalidArgument);
  Rig gen3(Platform::I915G);
  std::vector<uint32_t> seen;
  uint32_t line = 400;
  gen3.mmio.define(gen3.io.address(reg::kPipedsl, 0)).on_read([&](uint64_t) -> uint64_t {
    line = (line + 50) % 525;
    seen.push_back(line);
    return line;
  });
  CHECK(wait_vblanks(gen3.io, 0, mode_vga(), 2) == DisplayStatus::Ok);
  // Two passes: out of the blank (below 480), into it (480 or more), twice.
  uint32_t entries = 0;
  for (size_t i = 1; i < seen.size(); ++i) entries += seen[i - 1] < 480 && seen[i] >= 480;
  CHECK(entries == 2 && seen.back() >= 480);
  // Interlaced: PIPEDSL counts field lines, the blank starts at (480 + 1) / 2.
  DisplayMode il = mode_vga();
  il.interlace = true;
  line = 0;
  seen.clear();
  CHECK(wait_vblanks(gen3.io, 0, il, 1) == DisplayStatus::Ok && seen.back() >= 240 && seen.back() < 480);
}

// TRANSCONF state follows the enable bit (Gen4); the scan line and the frame counter move while the transcoder runs.
static void model_gmch_pipes(Rig& rig, bool gen4) {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint64_t conf = 0x70008 + 0x1000 * pipe;
    if (gen4) rig.mmio.define(conf).read_only(0x40000000u);
    rig.mmio.define(conf).on_write([&rig, conf, gen4](uint64_t v) {
      if (gen4) rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
    });
    rig.mmio.define(0x70000 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 806 : v;
    });
    rig.mmio.define(0x70040 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v;
    });
  }
}

// The encoder in the GMCH mode set of section 12.1: the pixel multiplier reaches the PLL (G45: DPLL_MD; i915G: the port), the SDVO
// timing rules apply, the chip and port steps run in their places, and the readout finds an SDVO output on the pipe.
static void test_gmch_mode_set() {
  for (const Platform platform : {Platform::G45, Platform::I915G}) {
    const bool gen4 = platform == Platform::G45;
    EncoderRig e(platform);
    model_gmch_pipes(e.rig, gen4);
    SdvoOutputSettings s;
    s.output = sdvo::kOutputTmds0;
    IntelDisplayLegacySdvoEncoder enc(e.rig.io, e.port, e.chip, s, nullptr);
    DisplayMode mode = mode_vga();
    DisplayMode pipe_mode;
    CHECK(enc.compute(mode, &pipe_mode) == DisplayStatus::Ok && enc.pixel_multiplier() == 4);
    GmchPipeRequest r;
    r.pipe = 1;
    r.mode = pipe_mode;
    r.pixel_multiplier = enc.pixel_multiplier();
    PipePlanCheck why = PipePlanCheck::Ok;
    const Optional<GmchPipePlan> plan = plan_gmch_pipe(e.rig.chip, r, enc, &why);
    CHECK(plan.has_value());
    if (!plan) {
      printf("  plan refused: %s\n", pipe_plan_check_name(why));
      continue;
    }
    // The PLL's achieved dot clock: within the 0.5 % the divider search allows of 4 x 25.175 MHz.
    const int64_t error = int64_t{plan->port_clock_khz} - int64_t{mode.clock_khz} * 4;
    CHECK(error * 200 <= int64_t{mode.clock_khz} * 4 && -error * 200 <= int64_t{mode.clock_khz} * 4);
    IntelDisplayLegacyGmchModeSet ms(e.rig.io, {});
    CHECK(ms.enable_pipe(*plan, enc) == DisplayStatus::Ok);
    const uint32_t port = static_cast<uint32_t>(e.rig.mmio.peek(0x61140));
    CHECK((port & reg::kSdvoEnable) != 0 && (port & reg::kSdvoPipeSelMask) != 0);
    CHECK(e.fake.clock_mult == sdvo::kClockRateMult4X && e.fake.active == sdvo::kOutputTmds0);
    if (gen4) {
      CHECK(reg::kDpllMdUdiMultiplierMask.take(static_cast<uint32_t>(e.rig.mmio.peek(0x6020))) == 3);
    } else {
      CHECK(reg::kSdvoPortMultiplyMask.take(port) == 3);
    }
    ReadoutClocks clocks;
    PipeReadout readout;
    CHECK(read_pipe(e.rig.io, 1, clocks, &readout) == DisplayStatus::Ok && (readout.outputs & kOutputSdvoB) != 0);
    CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
    CHECK((e.rig.mmio.peek(0x61140) & reg::kSdvoEnable) == 0 && e.fake.active == 0);
  }

  // An SDVO TV output (section 12.13.2): the pipe runs the chip's preferred timing from the SDVO TV clock input with the fixed dividers.
  EncoderRig t(Platform::I945GM, Pch::None, true);
  model_gmch_pipes(t.rig, false);
  DisplayMode chip_pipe = mode_vga();
  chip_pipe.clock_khz = 107500;
  const SdvoDtd pref = *sdvo_dtd_from_mode(chip_pipe);
  for (int i = 0; i < 8; ++i) {
    t.fake.preferred[i] = pref.part1[i];
    t.fake.preferred[8 + i] = pref.part2[i];
  }
  SdvoOutputSettings ts;
  ts.output = sdvo::kOutputCvbs0;
  ts.tv_format = SdvoTvFormat::only(SdvoTvStandard::PalB);
  IntelDisplayLegacySdvoEncoder tv(t.rig.io, t.port, t.chip, ts, nullptr);
  DisplayMode pal = mode_vga();
  pal.clock_khz = 27000;
  DisplayMode pipe_mode;
  CHECK(tv.compute(pal, &pipe_mode) == DisplayStatus::Ok && tv.pixel_multiplier() == 1);
  GmchPipeRequest r;
  r.mode = pipe_mode;
  r.reference = PllReference::SdvoTvClock;
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(t.rig.chip, r, tv);
  CHECK(plan.has_value());
  if (!plan) return;
  CHECK(plan->dividers.p1 == 2 && plan->dividers.p2 == 10 && plan->dividers.n == 3 && plan->dividers.m1 == 16 && plan->dividers.m2 == 8);
  IntelDisplayLegacyGmchModeSet ms(t.rig.io, {});
  CHECK(ms.enable_pipe(*plan, tv) == DisplayStatus::Ok);
  CHECK(reg::kPllRefInputMask.take(static_cast<uint32_t>(t.rig.mmio.peek(0x6014))) == 2);
  CHECK(t.fake.tv_format[0] == 0x08 && t.fake.active == sdvo::kOutputCvbs0 && (t.rig.mmio.peek(0x61140) & reg::kSdvoEnable) != 0);
  CHECK(ms.disable_pipe(0) == DisplayStatus::Ok && t.fake.active == 0);
}

int main() {
  test_byte_fields();
  test_dtd();
  test_protocol();
  test_queries();
  test_hotplug_commands();
  test_hbuf();
  test_ddc();
  test_port_values();
  test_port_writes();
  test_encoder_hdmi();
  test_encoder_dvi_and_failures();
  test_encoder_tv();
  test_wait_vblanks();
  test_gmch_mode_set();
  if (g_failed) {
    printf("IntelDisplayLegacySdvoTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacySdvoTest: all passed\n");
  return 0;
}
