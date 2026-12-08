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

// Host-side tests for Valve's machines and SteamVR hardware that are not the controllers (SteamControllerTest) or the Deck's ACPI device
// (AcpiEventsTest): the SMBIOS model, the parts catalogue, and the Lighthouse headset and controller protocols.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Platform/Valve/ValvePlatform.hpp"
#include "Hardware/VirtualReality/Valve/LighthouseProtocol.hpp"
#include "Hardware/VirtualReality/Valve/UsbLighthouse.hpp"
#include "Hardware/VirtualReality/VrDeviceService.hpp"
#include "Media/Zlib.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return aligned_alloc(64, (size + 63) / 64 * 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    if (alignment < 64) alignment = 64;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

typedef std::vector<uint8_t> Bytes;
static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
static void put16(Bytes& r, size_t at, int v) { r[at] = static_cast<uint8_t>(v); r[at + 1] = static_cast<uint8_t>(v >> 8); }
static void put32(Bytes& r, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) r[at + i] = static_cast<uint8_t>(v >> (8 * i)); }

// Every truncation and every single-bit flip of `r` through `decode`: it must not read out of bounds (ASan) and must not crash.
template <class F>
static void fuzz(const Bytes& r, F&& decode) {
  for (size_t n = 0; n <= r.size(); ++n) decode(ConstByteView(r.data(), n));
  Bytes m = r;
  for (size_t i = 0; i < m.size() * 8; ++i) {
    m[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    decode(view(m));
    m[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
  }
}

static SmbiosInfo smbios(const char* manufacturer, const char* product) {
  SmbiosInfo s;
  strncpy(s.manufacturer, manufacturer, sizeof s.manufacturer - 1);
  strncpy(s.product, product, sizeof s.product - 1);
  return s;
}

static void test_platform() {
  using namespace valve;
  const ModelInfo* m = identify(smbios("Valve", "Jupiter"));
  CHECK(m && m->model == Model::SteamDeckLcd && m->panel_width == 800 && m->panel_height == 1280 && m->orientation == PanelOrientation::RightUp);
  CHECK(m && (m->features & kPlatformDevice) && (m->features & kBuiltInController) && !(m->features & kOledPanel) && m->min_backlight == 1);
  m = identify(smbios("Valve", "Galileo"));
  CHECK(m && m->model == Model::SteamDeckOled && (m->features & kOledPanel) && strcmp(m->name, "Steam Deck OLED") == 0);
  m = identify(smbios("VALVE", "galileo"));   // (case does not matter)
  CHECK(m && m->model == Model::SteamDeckOled);
  m = identify(smbios("Valve", "Something New"));
  CHECK(m && m->model == Model::Unknown && m->features == 0 && m->panel_width == 0);
  CHECK(identify(smbios("Framework", "Laptop 13 (Jupiter edition)")) == nullptr && identify(smbios("", "")) == nullptr);
  CHECK(&model_info(static_cast<Model>(200)) == &model_info(Model::Unknown));
}

static void test_parts() {
  using namespace valve;
  const Part* p = find_part(valve::kVendorValve, 0x1205);
  CHECK(p && p->kind == PartKind::GameController && strcmp(p->name, "Steam Deck Controller") == 0);
  p = find_part(valve::kVendorValve, 0x2101);
  CHECK(p && p->kind == PartKind::VrDongle);
  p = find_part(valve::kVendorValve, 0x2000);
  CHECK(p && p->kind == PartKind::HeadMounted);
  CHECK(find_part(valve::kVendorValve, 0x1304) && find_part(valve::kVendorValve, 0x1304)->kind == PartKind::Receiver);
  CHECK(find_part(0x045E, 0x1205) == nullptr && find_part(valve::kVendorValve, 0xFFFF) == nullptr);
  // Every part is unique and reachable by index; an index past the end gives the first, never memory past the table.
  for (uint32_t i = 0; i < part_count(); ++i) {
    CHECK(find_part(valve::kVendorValve, part_at(i).product_id) == &part_at(i));
    for (uint32_t j = i + 1; j < part_count(); ++j) CHECK(part_at(i).product_id != part_at(j).product_id);
  }
  CHECK(&part_at(part_count()) == &part_at(0));
}

using namespace hardware::lighthouse;

// --- Lighthouse: the headset's IMU and descriptions ------------------------------------------------------------------------------------
static Bytes imu_report(uint8_t s0, uint8_t s1, uint8_t s2, int accel_x) {
  Bytes r(kImuReportSize, 0);
  r[0] = kReportImu;
  const uint8_t seqs[3] = {s0, s1, s2};
  for (int i = 0; i < 3; ++i) {
    const size_t at = 1 + 17 * i;
    put16(r, at, accel_x + i);       // accel x
    put16(r, at + 6, -100 - i);      // gyro x
    put32(r, at + 12, 48000u * (seqs[i] + 1));
    r[at + 16] = seqs[i];
  }
  return r;
}

static void test_imu() {
  ImuSample slots[3];
  CHECK(decode_imu_report(view(imu_report(10, 11, 12, 1000)), ArrayView<ImuSample>(slots)));
  CHECK(slots[0].accel[0] == 1000 && slots[1].accel[0] == 1001 && slots[2].gyro[0] == -102 && slots[2].sequence == 12 && slots[1].ticks == 48000u * 12);
  CHECK(!decode_imu_report(ConstByteView(imu_report(1, 2, 3, 0).data(), 51), ArrayView<ImuSample>(slots)));
  Bytes wrong = imu_report(1, 2, 3, 0);
  wrong[0] = 0x21;
  CHECK(!decode_imu_report(view(wrong), ArrayView<ImuSample>(slots)));
  fuzz(imu_report(1, 2, 3, 4), [](ConstByteView r) { ImuSample s[3]; (void)decode_imu_report(r, ArrayView<ImuSample>(s)); });

  // The sequencer: all three new at first, oldest first; then only what is new; slots filled round-robin.
  ImuSequencer seq;
  ImuSample fresh[3];
  CHECK(decode_imu_report(view(imu_report(10, 11, 12, 0)), ArrayView<ImuSample>(slots)));
  uint32_t n = seq.take(ArrayView<const ImuSample>(slots), ArrayView<ImuSample>(fresh));
  CHECK(n == 3 && fresh[0].sequence == 10 && fresh[2].sequence == 12);
  CHECK(decode_imu_report(view(imu_report(13, 11, 12, 0)), ArrayView<ImuSample>(slots)));      // (slot 0 rewritten)
  n = seq.take(ArrayView<const ImuSample>(slots), ArrayView<ImuSample>(fresh));
  CHECK(n == 1 && fresh[0].sequence == 13);
  CHECK(decode_imu_report(view(imu_report(13, 14, 15, 0)), ArrayView<ImuSample>(slots)));
  n = seq.take(ArrayView<const ImuSample>(slots), ArrayView<ImuSample>(fresh));
  CHECK(n == 2 && fresh[0].sequence == 14 && fresh[1].sequence == 15);
  CHECK(seq.take(ArrayView<const ImuSample>(slots), ArrayView<ImuSample>(fresh)) == 0);
  CHECK(decode_imu_report(view(imu_report(255, 0, 254, 0)), ArrayView<ImuSample>(slots)));       // (across the wrap: 254, 255, 0)
  ImuSequencer wrap;
  n = wrap.take(ArrayView<const ImuSample>(slots), ArrayView<ImuSample>(fresh));
  CHECK(n == 3 && fresh[0].sequence == 254 && fresh[1].sequence == 255 && fresh[2].sequence == 0);

  // Ranges: 500 deg/s and 4 g (both 1), the extremes, and the values that are not ranges.
  ImuRange range;
  Bytes f(64, 0);
  f[0] = kReportImuRange;
  f[1] = 1;
  f[2] = 1;
  CHECK(decode_imu_range(view(f), &range) && range.gyro_rad_s > 8.72f && range.gyro_rad_s < 8.73f && range.accel_m_s2 > 39.2f && range.accel_m_s2 < 39.3f);
  f[1] = 3;
  f[2] = 3;
  CHECK(decode_imu_range(view(f), &range) && range.gyro_rad_s > 34.9f && range.gyro_rad_s < 34.91f && range.accel_m_s2 > 156.8f && range.accel_m_s2 < 157.0f);
  f[1] = 0;
  CHECK(!decode_imu_range(view(f), &range));
  f[1] = 5;
  CHECK(!decode_imu_range(view(f), &range));
  CHECK(!decode_imu_range(ConstByteView(f.data(), 2), &range));

  // Readings: a full-scale accel sample is the range; calibration scales then subtracts the bias.
  ImuRange r4;
  ImuCalibration cal;
  ImuSample sample;
  sample.accel[0] = 16384;          // half of full scale
  sample.gyro[2] = -32768;
  sample.ticks = 77;
  vr::ImuReading reading = to_reading(sample, r4, cal);
  CHECK(reading.accel.x > 19.6f && reading.accel.x < 19.62f && reading.gyro.z < -8.72f && reading.gyro.z > -8.73f && reading.ticks == 77);
  cal.accel_scale[0] = 2;
  cal.accel_bias[0] = 1;
  reading = to_reading(sample, r4, cal);
  CHECK(reading.accel.x > 38.22f && reading.accel.x < 38.24f);
}

static void test_firmware_and_mainboard() {
  Bytes f(64, 0);
  f[0] = kReportFirmware;
  put32(f, 1, 1462663157);
  const char* build = "lighthouse_bld";
  for (size_t i = 0; build[i]; ++i) f[9 + i] = static_cast<uint8_t>(build[i]);
  for (size_t i = 0; i < 16; ++i) f[25 + i] = 'x';     // (no terminator: cut at 16)
  f[41] = 3; f[42] = 2; f[43] = 1; f[44] = 9; f[49] = 0x55; f[50] = 1;
  FirmwareVersion v;
  CHECK(decode_firmware_version(view(f), &v) && v.firmware == 1462663157 && strcmp(v.build, "lighthouse_bld") == 0 && strlen(v.builder) == 16);
  CHECK(v.hardware_major == 1 && v.hardware_minor == 2 && v.hardware_micro == 3 && v.hardware_revision == 9 && v.fpga_major == 1 && v.fpga_minor == 0x55);
  CHECK(!decode_firmware_version(ConstByteView(f.data(), 50), &v));
  fuzz(f, [](ConstByteView r) { FirmwareVersion x; (void)decode_firmware_version(r, &x); });

  uint8_t power[64];
  CHECK(encode_mainboard_power(true, ByteView(power)) == 64);
  const uint8_t on_head[] = {0x04, 0x78, 0x29, 0x38, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01};
  CHECK(memcmp(power, on_head, sizeof on_head) == 0 && power[45] == 0x7A && power[13] == 0 && power[63] == 0);
  CHECK(encode_mainboard_power(false, ByteView(power)) == 64 && power[4] == 0 && power[12] == 0 && power[10] == 0x02 && power[45] == 0x7C);
  CHECK(encode_mainboard_power(true, ByteView(power, 63)) == 0);
  uint8_t five[5];
  CHECK(encode_sensors_on(ByteView(five)) == 5 && five[0] == 0x04 && five[1] == 0 && five[4] == 0);
  CHECK(encode_receiver_reset(ByteView(five)) == 5 && five[0] == 0x07 && five[1] == 0x02);
  CHECK(encode_sensors_on(ByteView(five, 4)) == 0);

  Bytes status(64, 0);
  status[0] = kReportMainboardStatus;
  put16(status, 4, 6300);
  status[8] = 1;
  status[9] = 4;
  put16(status, 14, 900);
  put16(status, 16, 6450);
  MainboardStatus ms;
  CHECK(decode_mainboard_status(view(status), &ms) && ms.lens_separation_10um == 6300 && ms.button && ms.audio_buttons == 4 && ms.proximity == 900 && ms.ipd_10um == 6450);
  CHECK(!decode_mainboard_status(ConstByteView(status.data(), 63), &ms));
}

static const char* kIndexConfig =
    "{\"model_number\": \"Utah MP\", \"device_serial_number\": \"LHR-ABCD1234\", \"device\": {\"eye_target_height_in_pixels\": 1600},\n"
    " \"imu\": {\"acc_bias\": [0.1, -0.2, 3e-1], \"acc_scale\": [1.0, 1.01, 0.99], \"gyro_bias\": [-0.001, 0, 0.002],\n"
    "         \"gyro_scale\": [1, 1, 1], \"plus_x\": [1, 0, 0], \"position\": [0.0, 0.0, -0.05]},\n"
    " \"lighthouse_config\": {\"modelPoints\": [[0.1, 0.2, 0.3], [-1.5E+0, 2, 3]], \"channelMap\": [0, 1, 2]},\n"
    " \"tracking_to_eye_transform\": [{\"distortion\": {\"type\": \"DISTORT_DPOLY3\", \"coeffs\": [0.1, 0.2, 0.3]}}], \"flag\": true, \"none\": null,\n"
    " \"text\": \"tab\\tquote\\\" \\u00e9\"}";

static void test_config() {
  DeviceConfig c;
  CHECK(parse_config(StringView(kIndexConfig), &c));
  CHECK(c.model == Model::Index && strcmp(c.model_number, "Utah MP") == 0 && strcmp(c.serial, "LHR-ABCD1234") == 0 && c.has_imu_calibration);
  CHECK(c.imu.accel_bias[2] > 0.299f && c.imu.accel_bias[2] < 0.301f && c.imu.accel_scale[1] > 1.009f && c.imu.gyro_bias[2] > 0.0019f);
  CHECK(kind_of(c.model) == vr::DeviceKind::HeadMounted && strcmp(model_name(c.model), "Valve Index") == 0);
  // The first Vive keeps its calibration at the top; a controller; a partial calibration is none.
  CHECK(parse_config(StringView("{\"model_number\":\"Vive MV\",\"acc_bias\":[1,2,3],\"acc_scale\":[1,1,1],\"gyro_bias\":[0,0,0],\"gyro_scale\":[2,2,2]}"), &c));
  CHECK(c.model == Model::Vive && c.has_imu_calibration && c.imu.accel_bias[1] == 2.0f && c.imu.gyro_scale[0] == 2.0f);
  CHECK(parse_config(StringView("{\"model_number\":\"Knuckles EV3.0 Left\",\"imu\":{\"acc_bias\":[1,2,3]}}"), &c));
  CHECK(c.model == Model::IndexLeft && hand_of(c.model) == vr::Hand::Left && !c.has_imu_calibration && c.imu.accel_bias[0] == 0.0f);
  CHECK(kind_of(model_of(StringView("VIVE Tracker 3.0 MV"))) == vr::DeviceKind::Tracker && model_of(StringView("Something")) == Model::Unknown);
  // Malformed JSON is refused; so is nesting past 32 levels.
  const char* bad[] = {"", "{", "{\"a\":}", "{\"a\":1,}", "[1 2]", "{\"a\":\"\x01\"}", "{\"a\":1} x", "{\"a\":-}", "{\"a\":1.}", "{\"a\":tru}",
                       "{\"a\":\"\\q\"}", "{\"a\":\"\\u12g4\"}", "{a:1}", "{\"a\":1e}"};
  for (const char* b : bad) CHECK(!parse_config(StringView(b), &c));
  std::string deep(33, '['), deep_end(33, ']');
  CHECK(!parse_config(StringView((deep + deep_end).c_str()), &c));
  std::string ok32(32, '['), ok32_end(32, ']');
  CHECK(parse_config(StringView((ok32 + ok32_end).c_str()), &c) && c.model == Model::Unknown);
  Bytes json(kIndexConfig, kIndexConfig + strlen(kIndexConfig));
  fuzz(json, [](ConstByteView r) { DeviceConfig x; (void)parse_config(StringView(r), &x); });

  // The assembler: parts of up to 62 bytes, an empty one ends it.
  TestAllocator a;
  {
    ByteBuffer compressed(a);
    CHECK(media::deflate(ConstByteView(reinterpret_cast<const uint8_t*>(kIndexConfig), strlen(kIndexConfig)), &compressed, 6, a));
    ConfigAssembler* assembler = new ConfigAssembler;
    const ConstByteView z = compressed.view();
    for (uint64_t at = 0; at < z.size(); at += 62) {
      const uint64_t n = z.size() - at < 62 ? z.size() - at : 62;
      Bytes part(64, 0);
      part[0] = kReportConfigRead;
      part[1] = static_cast<uint8_t>(n);
      memcpy(&part[2], z.data() + at, n);
      CHECK(assembler->add(view(part)) && !assembler->done());
    }
    Bytes end(64, 0);
    end[0] = kReportConfigRead;
    CHECK(assembler->add(view(end)) && assembler->done() && !assembler->add(view(end)));
    ByteBuffer json_out(a);
    CHECK(media::inflate(assembler->compressed(), &json_out, ConfigAssembler::kMaxJson));
    CHECK(parse_config(StringView(json_out.view()), &c) && c.model == Model::Index);
    assembler->reset();
    Bytes big(64, 0);
    big[0] = kReportConfigRead;
    big[1] = 63;
    CHECK(!assembler->add(view(big)));
    big[1] = 10;
    CHECK(!assembler->add(ConstByteView(big.data(), 11)));
    big[0] = 0x10;
    CHECK(!assembler->add(view(big)));
    // (more than 16 KiB is refused, never written past the buffer)
    big[0] = kReportConfigRead;
    big[1] = 62;
    uint32_t accepted = 0;
    for (int i = 0; i < 300; ++i) accepted += assembler->add(view(big));
    CHECK(accepted == ConfigAssembler::kMaxCompressed / 62);
    delete assembler;
  }
  CHECK(a.live == 0);
}

static void test_pulses() {
  Bytes v1(64, 0xFF);
  v1[0] = kReportPulsesV1;
  v1[1] = 5; put16(v1, 2, 300); put32(v1, 4, 123456);
  v1[8] = kPulseVsync; put16(v1, 9, 0); put32(v1, 11, 999);
  Pulse p[9];
  uint32_t n = 0;
  CHECK(decode_pulses(view(v1), ArrayView<Pulse>(p), &n) && n == 2 && p[0].sensor == 5 && p[0].duration == 300 && p[0].ticks == 123456 && p[1].sensor == kPulseVsync);
  v1[15] = 40;   // (neither a sensor nor an event)
  CHECK(!decode_pulses(view(v1), ArrayView<Pulse>(p), &n));
  Bytes v2(59, 0xFF);
  v2[0] = kReportPulsesV2;
  v2[1] = 0x80 | 7; put32(v2, 2, 1000); put32(v2, 6, 0xA5A5A5A5); put32(v2, 10, 0xFFFF0000);
  CHECK(decode_pulses(view(v2), ArrayView<Pulse>(p), &n) && n == 1 && p[0].sensor == 7 && p[0].flag && p[0].ticks == 1000 && p[0].data == 0xA5A5A5A5 && p[0].mask == 0xFFFF0000);
  CHECK(decode_pulses(view(v2), ArrayView<Pulse>(p, 0), &n) && n == 0);   // (no room: nothing written)
  v2[14] = 0x20;
  CHECK(!decode_pulses(view(v2), ArrayView<Pulse>(p), &n));
  CHECK(!decode_pulses(ConstByteView(v1.data(), 63), ArrayView<Pulse>(p), &n));
  fuzz(v1, [](ConstByteView r) { Pulse q[9]; uint32_t c; (void)decode_pulses(r, ArrayView<Pulse>(q), &c); });
  fuzz(v2, [](ConstByteView r) { Pulse q[9]; uint32_t c; (void)decode_pulses(r, ArrayView<Pulse>(q), &c); });
}

// --- Watchman ---------------------------------------------------------------------------------------------------------------------------
// A dongle report of one message: `payload` after the timestamp bytes.
static Bytes watchman(const Bytes& payload, uint8_t ts_hi = 0x12, uint8_t ts_lo = 0x34) {
  Bytes r(1 + kWatchmanMessageSize, 0);
  if (payload.size() > kWatchmanMessageSize - 3) abort();   // (a test bug: a message holds 26 bytes)
  r[0] = kReportWatchman1;
  r[1] = ts_hi;
  r[2] = static_cast<uint8_t>(payload.size() + 1);
  r[3] = ts_lo;
  for (size_t i = 0; i < payload.size(); ++i) r[4 + i] = payload[i];
  return r;
}
static Bytes imu13(uint8_t ts, int ax) { Bytes b(13, 0); b[0] = ts; put16(b, 1, ax); put16(b, 7, -ax); return b; }
static Bytes cat(std::initializer_list<Bytes> parts) { Bytes r; for (const Bytes& p : parts) r.insert(r.end(), p.begin(), p.end()); return r; }

static void test_watchman() {
  // Generation 1 (the wand): battery; then buttons, trigger, trackpad and IMU.
  WatchmanDecoder wand(Generation::One, Model::ViveWand);
  vr::ControllerState s;
  WatchmanUpdate u;
  CHECK(wand.decode(view(watchman({0xE1, 0x80 | 77})), &s, &u) && u.battery && s.battery_percent == 77 && s.charging && s.battery_known);
  Bytes m = cat({{0xFF, 0x01 | 0x02 | 0x20, 200, 0x10, 0x00, 0xF0, 0xFF}, imu13(0x56, 500)});
  m[0] = 0xF0 | 0x08 | 0x04 | 0x02 | 0x01;   // buttons, trigger, trackpad, IMU
  CHECK(wand.decode(view(watchman(m)), &s, &u) && u.input && u.imu_count == 1);
  CHECK(s.buttons == (vr::kButtonTrigger | vr::kButtonMenu) && (s.touches & vr::kTouchTrackpad) && s.trigger == 200 && s.trackpad_x == 0x10 && s.trackpad_y == -16);
  CHECK(u.imu[0].ticks == 0x12345600u && u.imu[0].accel[0] == 500 && u.imu[0].gyro[0] == -500);
  CHECK(!wand.decode(view(watchman(cat({{0xFF, 0x01, 200}, Bytes(3, 0)}))), &s, &u));   // (says IMU, too short for it)
  CHECK(wand.decode(view(watchman({0x40, 1, 2, 3})), &s, &u) && !u.input && u.imu_count == 0);   // (Lighthouse data only)

  // Generation 2 (Index, right): battery, touch/force, IMU and the flagged inputs; the stick unless the trackpad is touched.
  WatchmanDecoder index(Generation::Two, Model::IndexRight);
  vr::ControllerState k;
  CHECK(index.decode(view(watchman({0xE1, 55})), &k, &u) && k.battery_percent == 55 && !k.charging);
  CHECK(index.decode(view(watchman({0xF0, 0xA1, 0x08 | 0x10 | 0x40, 10, 20, 30, 40, 50, 60})), &k, &u) && u.input);
  CHECK((k.touches & vr::kTouchSystem) && (k.touches & vr::kTouchA) && (k.touches & vr::kTouchStick) && !(k.touches & vr::kTouchB));
  CHECK(k.curl_middle == 10 && k.curl_ring == 20 && k.curl_pinky == 30 && k.curl_index == 40 && k.squeeze == 50 && k.trackpad_force == 60);
  CHECK(index.decode(view(watchman(cat({{0xE8}, imu13(0x01, 300)}))), &k, &u) && u.imu_count == 1 && u.imu[0].accel[0] == 300);
  CHECK(index.decode(view(watchman({0xF7, 0x04 | 0x10 | 0x20, 99, 0x00, 0x40, 0x00, 0xC0})), &k, &u));
  CHECK(k.buttons == (vr::kButtonStick | vr::kButtonA | vr::kButtonB) && k.trigger == 99 && k.stick_x == 0x4000 && k.stick_y == -16384 && k.trackpad_x == 0);
  CHECK(index.decode(view(watchman({0xF3, 0x02, 0x00, 0x10, 0x00, 0x20})), &k, &u));   // (trackpad touched: the trackpad's)
  CHECK(k.trackpad_x == 0x1000 && k.trackpad_y == 0x2000 && k.stick_x == 0x4000 && (k.touches & vr::kTouchTrackpad));
  CHECK(index.decode(view(watchman({0xF3, 0x00, 0x00, 0x11, 0x00, 0x22})), &k, &u));   // (just released: still the trackpad's)
  CHECK(k.trackpad_x == 0x1100 && k.stick_x == 0x4000);
  CHECK(index.decode(view(watchman({0xF3, 0x00, 0x00, 0x01, 0x00, 0x02})), &k, &u) && k.stick_x == 0x100 && k.trackpad_x == 0x1100);
  // Flags with touch/force and IMU after the inputs.
  CHECK(index.decode(view(watchman(cat({{0xF9, 0x01, 0xA1, 0x08, 1, 2, 3, 4, 5, 6}, imu13(9, 7)}))), &k, &u));
  CHECK(k.buttons == vr::kButtonTrigger && k.curl_middle == 1 && (k.touches & vr::kTouchSystem) && u.imu_count == 1 && u.imu[0].accel[0] == 7);
  // Two messages; a disconnect; truncations.
  Bytes two(1 + 2 * kWatchmanMessageSize, 0);
  two[0] = kReportWatchman2;
  const Bytes first = watchman({0xE1, 10}), second = watchman({0xE1, 20});
  memcpy(&two[1], &first[1], kWatchmanMessageSize);
  memcpy(&two[1 + kWatchmanMessageSize], &second[1], kWatchmanMessageSize);
  CHECK(index.decode(view(two), &k, &u) && k.battery_percent == 20);
  CHECK(!index.decode(ConstByteView(two.data(), 58), &k, &u));
  const Bytes off = {kReportWatchmanOff, 1};
  CHECK(index.decode(view(off), &k, &u) && u.disconnected);
  Bytes overlong = watchman({0xE1, 10});
  overlong[2] = 28;   // (27 payload bytes: one more than a message holds)
  CHECK(!index.decode(view(overlong), &k, &u));
  CHECK(!index.decode(view(watchman({0xF0, 0xA1, 1, 2})), &k, &u));
  CHECK(!index.decode(ConstByteView(first.data(), 29), &k, &u));
  fuzz(watchman(cat({{0xE1, 50, 0xF0, 0xA1, 0x08, 1, 2, 3, 4, 5, 6}, {0xFF, 0x07, 0x10, 0x20, 1, 0, 2, 0, 0xA1, 0x08, 1, 2, 3, 4}})), [](ConstByteView r) {
    WatchmanDecoder d1(Generation::One, Model::Unknown), d2(Generation::Two, Model::Unknown);
    vr::ControllerState x;
    WatchmanUpdate y;
    (void)d1.decode(r, &x, &y);
    (void)d2.decode(r, &x, &y);
  });

  // Haptics: 150 Hz at full amplitude for 100 ms: 3333 us high, 3333 low, 15 times (Monado's formula).
  uint8_t h[10];
  CHECK(encode_haptic(150, 65535, 100, ByteView(h)) == 10);
  const uint8_t expect[] = {0xFF, 0x8F, 0x07, 0x00, 0x05, 0x0D, 0x05, 0x0D, 15, 0};
  CHECK(memcmp(h, expect, 10) == 0);
  CHECK(encode_haptic(150, 1, 10, ByteView(h)) == 10 && h[6] == 1 && h[7] == 0 && h[8] == 7);   // (a low of 0 is 1; 50 ms at least)
  CHECK(encode_haptic(0, 100, 100, ByteView(h)) == 0 && encode_haptic(150, 0, 100, ByteView(h)) == 0 && encode_haptic(150, 1, 100, ByteView(h, 9)) == 0);

  // Base stations.
  CHECK(encode_base_station_power(BaseStationPower::On) == 1 && encode_base_station_power(BaseStationPower::Sleep) == 0 &&
        encode_base_station_power(BaseStationPower::Standby) == 2 && encode_base_station_power(BaseStationPower::Booting) == 0xFF);
  const uint8_t on = 0x0B, booting = 0x09, odd = 0x42;
  CHECK(decode_base_station_power(ConstByteView(&on, 1)) == BaseStationPower::On && decode_base_station_power(ConstByteView(&booting, 1)) == BaseStationPower::Booting);
  CHECK(decode_base_station_power(ConstByteView(&odd, 1)) == BaseStationPower::Unknown && decode_base_station_power(ConstByteView()) == BaseStationPower::Unknown);
  CHECK(kBaseStationService[0] == 0x24 && kBaseStationService[12] == 0x23 && kBaseStationPower[12] == 0x25 && kBaseStationIdentify[13] == 0x84);
  CHECK(is_base_station_name(StringView("LHB-1A2B3C4D")) && !is_base_station_name(StringView("HTC BS 1234")));
}

// --- The USB drivers --------------------------------------------------------------------------------------------------------------------
struct FakeHost final : IUsbHostController {
  uint16_t vendor = 0, product = 0;
  Bytes config;
  std::map<uint8_t, std::deque<Bytes>> input;                            // interrupt IN by endpoint
  std::map<std::pair<uint8_t, uint8_t>, std::deque<Bytes>> features;     // GET_REPORT answers by (interface, id); the last one repeats
  std::vector<std::pair<uint16_t, Bytes>> set_reports;                   // (interface, data)
  bool present = true;
  uint32_t generation = 1;

  const char* name() const override { return "fake host"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  UsbControllerKind kind() const override { return UsbControllerKind::Xhci; }
  uint32_t port_count() const override { return 1; }
  bool port_info(uint32_t, UsbPortInfo* out) const override { out->connected = present; out->speed = UsbSpeed::Full; return true; }
  bool device_descriptor(uint32_t, UsbDeviceDescriptor* out) const override {
    if (!present) return false;
    memset(out, 0, sizeof *out);
    out->length = 18;
    out->descriptor_type = 1;
    out->vendor_id = vendor;
    out->product_id = product;
    out->configuration_count = 1;
    return true;
  }
  bool configuration_descriptor(uint32_t, ByteView buffer, uint16_t* length) const override {
    if (!present || config.size() > buffer.size()) return false;
    for (size_t i = 0; i < config.size(); ++i) buffer[i] = config[i];
    *length = static_cast<uint16_t>(config.size());
    return true;
  }
  bool set_configuration(uint32_t, uint8_t) override { return present; }
  bool control_out(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t) override { return present; }
  bool control_in(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ByteView buffer) override {
    if (!present || type != 0xA1 || request != 1 || (value >> 8) != 3) return false;
    auto it = features.find({static_cast<uint8_t>(index), static_cast<uint8_t>(value)});
    if (it == features.end() || it->second.empty()) return false;
    buffer.fill(0);
    const Bytes b = it->second.front();
    if (it->second.size() > 1) it->second.pop_front();
    for (size_t i = 0; i < buffer.size() && i < b.size(); ++i) buffer[i] = b[i];
    return true;
  }
  bool control_out_data(uint32_t, uint8_t type, uint8_t request, uint16_t, uint16_t index, ConstByteView data) override {
    if (!present || type != 0x21 || request != 0x09) return false;
    set_reports.push_back({index, Bytes(data.data(), data.data() + data.size())});
    return true;
  }
  bool start_interrupt_in(uint32_t, uint8_t, uint16_t, uint8_t) override { return present; }
  bool poll_interrupt_in(uint32_t, uint8_t endpoint, ByteView buffer, uint16_t* length) override {
    std::deque<Bytes>& q = input[endpoint];
    if (!present || q.empty()) return false;
    const Bytes b = q.front();
    q.pop_front();
    for (size_t i = 0; i < b.size() && i < buffer.size(); ++i) buffer[i] = b[i];
    *length = static_cast<uint16_t>(b.size());
    return true;
  }
  bool start_bulk_endpoint(uint32_t, uint8_t, uint16_t) override { return false; }
  bool bulk_transfer(uint32_t, uint8_t, ByteView, uint32_t*) override { return false; }
  bool reset_bulk_endpoint(uint32_t, uint8_t) override { return false; }
  uint32_t port_generation(uint32_t) const override { return generation; }

  void plug(uint16_t p, uint32_t interfaces) {
    vendor = kVendorValve;
    product = p;
    config = {9, 2, 0, 0, static_cast<uint8_t>(interfaces), 1, 0, 0x80, 50};
    for (uint32_t i = 0; i < interfaces; ++i) {
      const Bytes d = {9, 4, static_cast<uint8_t>(i), 0, 1, 3, 0, 0, 0, 9, 0x21, 0x11, 0x01, 0, 1, 0x22, 30, 0,
                       7, 5, static_cast<uint8_t>(0x81 + i), 3, 64, 0, 1};
      config.insert(config.end(), d.begin(), d.end());
    }
    config[2] = static_cast<uint8_t>(config.size());
    present = true;
    ++generation;
  }
  void unplug() { present = false; ++generation; }
  // Answers for the description: ranges and the configuration as zlib parts.
  void describe(uint8_t interface, const char* json, allocators::IAllocator& a) {
    Bytes range(64, 0);
    range[0] = kReportImuRange;
    range[1] = 1;
    range[2] = 1;
    features[{interface, kReportImuRange}] = {range};
    Bytes start(64, 0);
    start[0] = kReportConfigStart;
    features[{interface, kReportConfigStart}] = {start};
    ByteBuffer z(a);
    if (!media::deflate(ConstByteView(reinterpret_cast<const uint8_t*>(json), strlen(json)), &z, 6, a)) return;
    std::deque<Bytes> parts;
    for (uint64_t at = 0; at < z.size(); at += 62) {
      const uint64_t n = z.size() - at < 62 ? z.size() - at : 62;
      Bytes part(64, 0);
      part[0] = kReportConfigRead;
      part[1] = static_cast<uint8_t>(n);
      memcpy(&part[2], z.view().data() + at, n);
      parts.push_back(part);
    }
    Bytes end(64, 0);
    end[0] = kReportConfigRead;
    parts.push_back(end);
    features[{interface, kReportConfigRead}] = parts;
  }
};

struct FakeBus final : IUsbBus {
  std::vector<IUsbHostController*> hosts;
  const char* name() const override { return "fake usb"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(hosts.size()); }
  uint32_t controller_count() const override { return static_cast<uint32_t>(hosts.size()); }
  UsbControllerKind controller_kind(uint32_t) const override { return UsbControllerKind::Xhci; }
  uint32_t port_count(uint32_t c) const override { return hosts[c]->port_count(); }
  bool port_info(uint32_t c, uint32_t p, UsbPortInfo* out) const override { return hosts[c]->port_info(p, out); }
  bool device_descriptor(uint32_t c, uint32_t p, UsbDeviceDescriptor* out) const override { return hosts[c]->device_descriptor(p, out); }
  IUsbHostController* host_controller(uint32_t c) override { return c < hosts.size() ? hosts[c] : nullptr; }
};

static void test_usb_headset() {
  TestAllocator a;
  {
    FakeHost host;
    host.plug(kLighthouseReceiver, 2);
    host.describe(0, kIndexConfig, a);
    Bytes fw(64, 0);
    fw[0] = kReportFirmware;
    put32(fw, 1, 1558748372);
    host.features[{0, kReportFirmware}] = {fw};
    UniquePointer<IVrDevice> d = probe_lighthouse_device(a, host, 0);
    CHECK(d && d->kind() == vr::DeviceKind::HeadMounted && strcmp(d->name(), "Valve Index") == 0 && strcmp(d->serial(), "LHR-ABCD1234") == 0);
    // Sensor reports on, then the receiver reset, both on interface 0.
    CHECK(host.set_reports.size() == 2 && host.set_reports[0].first == 0 && host.set_reports[0].second == Bytes({0x04, 0, 0, 0, 0}) &&
          host.set_reports[1].second == Bytes({0x07, 0x02, 0, 0, 0}));
    CHECK(static_cast<UsbLighthouseHeadset*>(d.get())->firmware().firmware == 1558748372);
    vr::ImuReading r;
    uint64_t samples = 0;
    CHECK(!d->imu(&r, &samples) && samples == 0);
    host.input[0x81].push_back(imu_report(1, 2, 3, 16384));
    host.input[0x81].push_back(imu_report(4, 2, 3, 16384));
    Bytes pulses(64, 0xFF);
    pulses[0] = kReportPulsesV1;
    pulses[1] = 3;
    pulses[8] = kPulseVsync;
    host.input[0x82].push_back(pulses);
    CHECK(d->poll());
    CHECK(d->imu(&r, &samples) && samples == 4 && r.ticks == 48000u * 5 && d->pulses() == 1);
    // accel x = 16384 of 4 g, scale 1.0, bias 0.1
    CHECK(r.accel.x > 19.5f && r.accel.x < 19.52f);
    CHECK(!d->poll());
    host.unplug();
    CHECK(!d->present());
    // A sensor device that does not describe itself is not taken; nor one with a single interface.
    FakeHost mute;
    mute.plug(kFpgaReceiver, 2);
    CHECK(!probe_lighthouse_device(a, mute, 0));
    FakeHost single;
    single.plug(kFpgaReceiver, 1);
    single.describe(0, kIndexConfig, a);
    CHECK(!probe_lighthouse_device(a, single, 0));
  }
  CHECK(a.live == 0);
}

static void test_usb_dongle_and_service() {
  TestAllocator a;
  {
    FakeHost host;
    host.plug(kWatchmanGen2, 1);
    FakeBus bus;
    bus.hosts.push_back(&host);
    CHECK(VrDeviceService::is_vr_device(host, 0));
    VrDeviceService service(&bus, a);
    std::vector<std::string> notes;
    service.set_notifier([](void* c, StringView t) { static_cast<std::vector<std::string>*>(c)->push_back(std::string(t.data(), t.size())); }, &notes);
    CHECK(service.start() && service.count() == 1);
    VrDeviceInfo info;
    CHECK(service.info(0, &info) && !info.connected && strcmp(info.name, "Watchman dongle (gen 2)") == 0);
    CHECK(notes.size() == 1 && notes[0] == "Watchman dongle (gen 2): waiting for its device");
    vr::ControllerState s;
    CHECK(!service.controller(0, &s) && !service.haptic(0, 150, 65535, 100));
    // The controller turns on: it talks, and is described within a second (the dongle now answers for it).
    host.describe(0, "{\"model_number\":\"Knuckles EV3.0 Right\",\"device_serial_number\":\"LHR-FFFF0001\","
                     "\"imu\":{\"acc_bias\":[0,0,0],\"acc_scale\":[1,1,1],\"gyro_bias\":[0,0,0],\"gyro_scale\":[1,1,1]}}", a);
    for (uint32_t i = 0; i < UsbWatchmanDongle::kDescribeRetryPolls + 1; ++i) {
      host.input[0x81].push_back(watchman({0xE1, 90}));
      service.step(false);
    }
    CHECK(service.info(0, &info) && info.connected && info.kind == vr::DeviceKind::Controller && info.hand == vr::Hand::Right);
    CHECK(strcmp(info.name, "Valve Index Controller (right)") == 0 && strcmp(info.serial, "LHR-FFFF0001") == 0 && notes.back() == "Valve Index Controller (right): connected");
    host.input[0x81].push_back(watchman(cat({{0xF5, 0x01 | 0x10, 255}, Bytes{}, {0xE8}, imu13(2, 100)})));
    host.input[0x81].push_back(watchman(cat({{0xE8}, imu13(3, 8192)})));
    service.step(false);
    CHECK(service.controller(0, &s) && s.buttons == (vr::kButtonTrigger | vr::kButtonA) && s.trigger == 255 && s.battery_percent == 90);
    vr::ImuReading r;
    uint64_t samples = 0;
    CHECK(service.imu(0, &r, &samples) && samples >= 1 && r.accel.x > 9.80f && r.accel.x < 9.81f);   // (8192 of 4 g is 1 g)
    host.set_reports.clear();
    CHECK(service.haptic(0, 150, 65535, 100) && host.set_reports.size() == 1 && host.set_reports[0].second.size() == 10 && host.set_reports[0].second[1] == 0x8F);
    // Turned off: disconnected, the state cleared; the dongle stays.
    host.input[0x81].push_back({kReportWatchmanOff, 1});
    service.step(false);
    CHECK(service.info(0, &info) && !info.connected && !service.controller(0, &s) && notes.back() == "Valve Index Controller (right): disconnected");
    // Unplugged: dropped at the next scan.
    host.unplug();
    service.step(true);
    CHECK(service.count() == 0 && notes.back() == "Valve Index Controller (right): removed" && !service.info(0, &info));
    service.stop();
  }
  CHECK(a.live == 0);
}

int main() {
  test_platform();
  test_parts();
  test_imu();
  test_firmware_and_mainboard();
  test_config();
  test_pulses();
  test_watchman();
  test_usb_headset();
  test_usb_dongle_and_service();
  printf("ValveTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
