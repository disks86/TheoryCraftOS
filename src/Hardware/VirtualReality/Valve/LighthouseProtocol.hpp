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

// The wire formats of SteamVR's Lighthouse hardware: the HTC Vive, Vive Pro and Valve Index headsets' sensor device, the Watchman radio
// dongles that carry the controllers and trackers, and the Lighthouse 2.0 base stations' power control over Bluetooth LE. The facts come
// from Monado (src/xrt/drivers/vive: vive_protocol.h, vive_device.c, vive_controller.c) and libsurvive (driver_vive.c), read at the source;
// base-station power from lighthouse-v2-manager and lighthouse_pm. Every value is little-endian unless said otherwise.
//
// The headset's sensor device (28DE:2000 on the Vive, 28DE:2300 on the Vive Pro and the Index) has two HID interfaces: 0 sends the IMU
// (report 0x20, three samples each) and answers the feature reports (IMU ranges 0x01, firmware 0x05, the configuration 0x10/0x11); 1 sends
// the photodiode pulses (reports 0x25 for Lighthouse 1.0, 0x27 for 2.0). A Watchman dongle (28DE:2101 for the wand's generation, 2102 for
// the Index controllers') is one controller or tracker: reports 0x23/0x24 carry its messages, the same feature reports describe it, and
// feature report 0xFF takes its commands (haptics).
#pragma once
#include <stdint.h>
#include "Hardware/VirtualReality/VrTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware {
namespace lighthouse {

constexpr uint16_t kVendorHtc = 0x0BB4, kVendorValve = 0x28DE;
constexpr uint16_t kViveMainboard = 0x2C87;       // HTC Vive (its display, power and buttons; HTC's vendor id)
constexpr uint16_t kViveProMainboard = 0x0309;    // HTC Vive Pro (libsurvive has 0x030E: unverified which)
constexpr uint16_t kVivePro2Mainboard = 0x0342;
constexpr uint16_t kFpgaReceiver = 0x2000;        // the Vive's sensor device ("Lighthouse FPGA RX")
constexpr uint16_t kLighthouseReceiver = 0x2300;  // the Vive Pro's and the Index's sensor device ("Index HMD"); also the 2018 tracker's id
constexpr uint16_t kWatchman = 0x2101;            // a Watchman dongle (Vive wand, trackers)
constexpr uint16_t kWatchmanGen2 = 0x2102;        // a Watchman dongle of the Index controllers' generation
constexpr uint16_t kWiredWatchman = 0x2012;       // a Vive wand on its cable
constexpr uint16_t kWiredTracker = 0x2022;        // a Vive tracker on its cable

constexpr uint32_t kClockHz = 48000000;           // the devices' tick clock

enum ReportId : uint8_t {
  kReportImuRange = 0x01,        // feature: the IMU's ranges
  kReportMainboardStatus = 0x03, // input (mainboard): buttons, lens separation, IPD, proximity
  kReportMode = 0x04,            // feature (sensors): sensor reports on/off; (mainboard): power
  kReportFirmware = 0x05,        // feature: firmware and hardware versions
  kReportReceiver = 0x07,        // feature: the Lighthouse receiver's settings
  kReportConfigStart = 0x10,     // feature: start reading the configuration
  kReportConfigRead = 0x11,      // feature: the next part of it
  kReportImu = 0x20,             // input: three IMU samples
  kReportPulsesV1 = 0x25,        // input: headset photodiode pulses, Lighthouse 1.0
  kReportWatchman1 = 0x23,       // input (dongle): one message
  kReportWatchman2 = 0x24,       // input (dongle): two messages
  kReportWatchmanOff = 0x26,     // input (dongle): the device turned off or left
  kReportPulsesV2 = 0x27,        // input: headset photodiode pulses, Lighthouse 2.0
  kReportCommand = 0xFF,         // feature (dongle): a command
};
constexpr uint32_t kFeatureSize = 64;

// --- The IMU -------------------------------------------------------------------------------------------------------------------------
struct ImuSample {
  int16_t accel[3] = {};
  int16_t gyro[3] = {};
  uint32_t ticks = 0;
  uint8_t sequence = 0;
};
constexpr uint32_t kImuReportSize = 52, kImuSamplesPerReport = 3, kImuSampleSize = 17;
// The three samples of report 0x20 (exactly 52 bytes, id first) in the report's slot order; false for anything else.
[[nodiscard]] bool decode_imu_report(ConstByteView report, ArrayView<ImuSample> out);

// The device fills the report's three slots round-robin, so a report holds up to three new samples and some already seen. take() puts the
// new ones in `out` oldest first and returns how many.
class ImuSequencer {
 public:
  uint32_t take(ArrayView<const ImuSample> slots, ArrayView<ImuSample> out);

 private:
  uint8_t last_ = 0;
  bool started_ = false;
};

// The full scale of the IMU (an MPU-6500: +-250..2000 deg/s, +-2..16 g), from feature report 0x01.
struct ImuRange {
  float gyro_rad_s = 8.726646f;    // (500 deg/s: what the controllers use until the report is read)
  float accel_m_s2 = 39.2266f;     // (4 g)
};
[[nodiscard]] bool decode_imu_range(ConstByteView feature, ImuRange* out);

// The factory calibration from the device's configuration: reading = range / 32768 * scale * raw - bias.
struct ImuCalibration {
  float accel_bias[3] = {0, 0, 0}, accel_scale[3] = {1, 1, 1};
  float gyro_bias[3] = {0, 0, 0}, gyro_scale[3] = {1, 1, 1};
};
vr::ImuReading to_reading(const ImuSample& sample, const ImuRange& range, const ImuCalibration& calibration);

// --- Versions and configuration ----------------------------------------------------------------------------------------------------
struct FirmwareVersion {
  uint32_t firmware = 0;
  uint8_t hardware_major = 0, hardware_minor = 0, hardware_micro = 0, hardware_revision = 0;
  uint8_t fpga_major = 0, fpga_minor = 0;
  char build[17] = {}, builder[17] = {};   // the two strings, cut at their first zero
};
[[nodiscard]] bool decode_firmware_version(ConstByteView feature, FirmwareVersion* out);

// The configuration is a zlib stream read in parts: GET_FEATURE 0x10 once, then 0x11 until a part is empty. add() takes each 0x11 report
// and returns false when it is malformed or the whole would be too large; done() says the empty part came.
class ConfigAssembler {
 public:
  static constexpr uint32_t kMaxCompressed = 16 * 1024, kMaxJson = 64 * 1024, kMaxPart = 62;
  [[nodiscard]] bool add(ConstByteView feature);
  bool done() const { return done_; }
  ConstByteView compressed() const { return ConstByteView(data_).first(length_); }
  void reset() { length_ = 0; done_ = false; }

 private:
  uint8_t data_[kMaxCompressed] = {};
  uint32_t length_ = 0;
  bool done_ = false;
};

// What the configuration says about the device.
enum class Model : uint8_t {
  Unknown, Vive, VivePro, VivePro2, Index, ViveWand, IndexLeft, IndexRight, ViveTracker1, ViveTracker2, ViveTracker3, TundraTracker,
};
struct DeviceConfig {
  Model model = Model::Unknown;
  char model_number[48] = {};
  char serial[32] = {};
  ImuCalibration imu;
  bool has_imu_calibration = false;
};
// Reads the configuration's JSON (strictly: malformed or deeper than 32 levels is false). Unknown keys are ignored.
[[nodiscard]] bool parse_config(StringView json, DeviceConfig* out);
Model model_of(StringView model_number);
vr::DeviceKind kind_of(Model model);
vr::Hand hand_of(Model model);
const char* model_name(Model model);

// --- Headset ----------------------------------------------------------------------------------------------------------------------------
// Feature reports to the sensor interface: sensor reports on (0x04 00 00 00 00), and the receiver reset that clears unused channels
// (0x07 02 00 00 00). Each writes 5 bytes and returns 5, 0 if `out` is too small.
uint32_t encode_sensors_on(ByteView out);
uint32_t encode_receiver_reset(ByteView out);
// The Vive and Vive Pro mainboard's power (feature 0x04 of type 0x2978, 64 bytes). The Index has no mainboard device.
uint32_t encode_mainboard_power(bool on, ByteView out);

struct MainboardStatus {
  uint16_t lens_separation_10um = 0, ipd_10um = 0;   // hundredths of a millimetre
  uint16_t proximity = 0;
  bool button = false;
  uint8_t audio_buttons = 0;                         // Vive Pro: 1 volume up, 2 volume down, 4 microphone mute
};
[[nodiscard]] bool decode_mainboard_status(ConstByteView report, MainboardStatus* out);

// Photodiode pulses. Sensor ids above 31 are events, not sensors: kPulseVsync, kPulseCameraFrame.
constexpr uint8_t kPulseEmpty = 0xFF, kPulseVsync = 0xFE, kPulseCameraFrame = 0xFD, kPulseCamera = 0xFB;
constexpr uint32_t kMaxSensors = 32;
struct Pulse {
  uint8_t sensor = 0;       // 0..31, or one of the event ids
  uint16_t duration = 0;    // ticks (Lighthouse 1.0)
  uint32_t ticks = 0;
  uint32_t data = 0, mask = 0;   // Lighthouse 2.0: the bits the sensor saw, and which of them are valid
  bool flag = false;             // Lighthouse 2.0: the sensor id's top bit
};
// The non-empty pulses of report 0x25 (64 bytes, up to 9) or 0x27 (59 bytes, up to 4), in report order; false for another report or a
// sensor id that is neither a sensor nor a known event. `count` is how many went to `out`.
[[nodiscard]] bool decode_pulses(ConstByteView report, ArrayView<Pulse> out, uint32_t* count);

// --- Watchman (controllers and trackers) ------------------------------------------------------------------------------------------------
enum class Generation : uint8_t { One, Two };
constexpr uint32_t kWatchmanMessageSize = 29;
// What one dongle report brought.
struct WatchmanUpdate {
  bool input = false;             // buttons, trigger, trackpad or finger data changed
  bool battery = false;
  bool disconnected = false;      // report 0x26
  uint32_t imu_count = 0;         // samples put in `imu`
  ImuSample imu[2];               // (one per message at most)
};
// Decodes a dongle report into the controller's state. `model` picks the Index's stick-or-trackpad routing and its button names. False for
// a report that is not the dongle's or whose messages are cut short.
class WatchmanDecoder {
 public:
  WatchmanDecoder(Generation generation, Model model) : generation_(generation), model_(model) {}
  void set_model(Model model) { model_ = model; }
  [[nodiscard]] bool decode(ConstByteView report, vr::ControllerState* state, WatchmanUpdate* update);

 private:
  bool message(ConstByteView m, vr::ControllerState* state, WatchmanUpdate* update);
  bool decode_v1(ConstByteView payload, uint32_t base_ticks, vr::ControllerState* state, WatchmanUpdate* update);
  bool decode_v2(ConstByteView payload, uint32_t base_ticks, vr::ControllerState* state, WatchmanUpdate* update);
  void buttons(uint8_t bits, vr::ControllerState* state);
  void touch_force(ConstByteView force, vr::ControllerState* state);
  void imu(ConstByteView sample, uint32_t base_ticks, WatchmanUpdate* update);
  void position(int16_t x, int16_t y, vr::ControllerState* state);

  Generation generation_;
  Model model_;
  bool trackpad_was_touched_ = false;
};

// A haptic pulse train (feature 0xFF, command 0x8F, 10 bytes): `frequency_hz` (1..1000), `amplitude` 0..65535, for `duration_ms`
// (50 ms at least, as the firmware needs). Returns 10, 0 for a zero amplitude or frequency or `out` too small.
uint32_t encode_haptic(uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms, ByteView out);

// --- Lighthouse 2.0 base stations (Bluetooth LE) ----------------------------------------------------------------------------------------
// The control service and its characteristics as 128-bit UUIDs, little-endian (as ATT carries them). Base stations advertise as "LHB-...".
extern const uint8_t kBaseStationService[16];       // 00001523-1212-efde-1523-785feabcd124
extern const uint8_t kBaseStationPower[16];         // 00001525-...: write 1 byte without response
extern const uint8_t kBaseStationChannel[16];       // 00001524-...: the channel, a uint32
extern const uint8_t kBaseStationIdentify[16];      // 00008421-...: writing 0 blinks its LED
enum class BaseStationPower : uint8_t { Sleep, Standby, On, Booting, Unknown };
// The byte to write for a state (Sleep, Standby, On); 0xFF for the others, which cannot be asked for.
uint8_t encode_base_station_power(BaseStationPower state);
BaseStationPower decode_base_station_power(ConstByteView value);
bool is_base_station_name(StringView name);

}  // namespace lighthouse
}  // namespace hardware
