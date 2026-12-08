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

// Valve's controller protocols: the Steam Controller (2015: wired, through its wireless receiver, and over Bluetooth LE), the Steam Deck's
// built-in controller, and the Steam Controller of 2026 (Valve's "Ibex", SDL's "Triton": wired, over Bluetooth LE, through the "Puck"
// receiver or the Steam Machine's built-in one). The layouts follow Linux's hid-steam driver and SDL's HIDAPI Steam drivers
// (docs/ValveHardware.md lists the sources).
//
// 2015 controller and Deck on USB: a composite HID device. Some interfaces are a keyboard and a mouse that the firmware drives itself
// ("lizard mode": the right trackpad moves the pointer, the triggers click, the buttons type Enter, Escape and the arrows); the controller
// proper is the HID interface whose report descriptor has a feature report (wired controller and Deck: interface 2; the 2015 receiver:
// interfaces 1..4, one per controller it can pair). Its input reports are 64 bytes without a report id:
//
//   byte 0, 1   0x01 0x00 (the protocol version)
//   byte 2      the message type: 0x01 controller state, 0x03 wireless connection event, 0x04 battery, 0x09 Steam Deck state
//   byte 3      the payload's length
//   byte 4..    the payload (a 32-bit sequence number first in the state reports)
//
// Commands go the other way as 64-byte HID feature reports with report id 0 (SET_REPORT): byte 0 the message id, byte 1 the length of what
// follows, then the arguments. Replies are read back with GET_REPORT and start with the same message id.
//
// 2015 controller over Bluetooth LE: everything travels as report 0x03 in 20-byte segments ([0] 0x03, [1] 0x80 data | 0x40 last | the
// segment's number, [2..19] 18 bytes of the message); BleReassembler puts a message back together. The state message is compressed: its
// first two bytes say which parts follow. Commands are the USB ones, cut into segments the same way and sent as feature reports 0x03.
//
// 2026 controller: input reports with ids (0x42 state with orientation, 0x45 state without, 0x47 state with timestamps, 0x43 battery,
// 0x79 wireless status), commands as feature report 1 (the controller) or 2 (a receiver) holding the same message ids as above, and the
// motors as output reports (0x80 rumble, 0x81 haptic pulse).
#pragma once
#include "Hardware/GameController/GamepadTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace steam {

constexpr uint16_t kVendor = 0x28DE;
constexpr uint16_t kSteamControllerWired = 0x1102;      // the Steam Controller on its cable
constexpr uint16_t kSteamControllerReceiver = 0x1142;   // the Steam Controller's wireless receiver (four controllers)
constexpr uint16_t kSteamControllerBle = 0x1106;        // the Steam Controller with its Bluetooth LE firmware
constexpr uint16_t kSteamControllerBleOld = 0x1105;     // (the BLE firmware's first product id)
constexpr uint16_t kSteamDeck = 0x1205;                 // the Steam Deck's built-in controller (LCD and OLED)
constexpr uint16_t kIbexWired = 0x1302;                 // the Steam Controller (2026) on its cable
constexpr uint16_t kIbexBle = 0x1303;                   // the Steam Controller (2026) over Bluetooth LE
constexpr uint16_t kIbexPuck = 0x1304;                  // its USB receiver, the "Puck" (Valve's "Proteus")
constexpr uint16_t kIbexSteamMachine = 0x1305;          // the receiver built into the Steam Machine (Valve's "Nereid")

constexpr uint32_t kReportSize = 64;
constexpr uint32_t kReceiverChannels = 4;

// Input message types (byte 2).
enum : uint8_t {
  kMessageState = 0x01,
  kMessageDebug = 0x02,
  kMessageWireless = 0x03,
  kMessageStatus = 0x04,
  kMessageDeckState = 0x09,
};
// What a wireless event (0x03) says in byte 4.
enum : uint8_t { kWirelessDisconnected = 1, kWirelessConnected = 2, kWirelessPairing = 3 };

// Feature messages (byte 0 of a feature report).
enum : uint8_t {
  kSetDigitalMappings = 0x80,
  kClearDigitalMappings = 0x81,
  kGetDigitalMappings = 0x82,
  kGetAttributesValues = 0x83,
  kGetAttributeLabel = 0x84,
  kSetDefaultDigitalMappings = 0x85,
  kFactoryReset = 0x86,
  kSetSettingsValues = 0x87,
  kClearSettingsValues = 0x88,
  kGetSettingsValues = 0x89,
  kGetSettingLabel = 0x8A,
  kGetSettingsMaxs = 0x8B,
  kGetSettingsDefaults = 0x8C,
  kSetControllerMode = 0x8D,
  kLoadDefaultSettings = 0x8E,
  kTriggerHapticPulse = 0x8F,
  kTurnOffController = 0x9F,
  kGetDeviceInfo = 0xA1,
  kCalibrateTrackpads = 0xA7,
  kSetSerialNumber = 0xA9,
  kGetTrackpadCalibration = 0xAA,
  kGetTrackpadFactoryCalibration = 0xAB,
  kGetTrackpadRawData = 0xAC,
  kEnablePairing = 0xAD,
  kGetStringAttribute = 0xAE,
  kRadioEraseRecords = 0xAF,
  kRadioWriteRecord = 0xB0,
  kSetDongleSetting = 0xB1,
  kDongleDisconnectDevice = 0xB2,
  kDongleCommitDevice = 0xB3,
  kDongleGetWirelessState = 0xB4,
  kCalibrateGyro = 0xB5,
  kPlayAudio = 0xB6,
  kAudioUpdateStart = 0xB7,
  kAudioUpdateData = 0xB8,
  kAudioUpdateComplete = 0xB9,
  kGetChipId = 0xBA,
  kCalibrateJoystick = 0xBF,
  kCalibrateAnalogTriggers = 0xC0,
  kSetAudioMapping = 0xC1,
  kCheckGyroFirmwareLoad = 0xC2,
  kCalibrateAnalog = 0xC3,
  kDongleGetConnectedSlots = 0xC4,
  kResetImu = 0xCE,
  kTriggerHaptic = 0xEA,
  kTriggerRumble = 0xEB,
};

// String attributes (kGetStringAttribute).
enum : uint8_t { kAttributeBoardSerial = 0x00, kAttributeUnitSerial = 0x01 };

// The settings kSetSettingsValues writes (a register number and a 16-bit value each).
enum Setting : uint8_t {
  kSettingMouseSensitivity = 0,
  kSettingLeftTrackpadMode = 7,
  kSettingRightTrackpadMode = 8,
  kSettingLizardMode = 9,             // 0: the firmware's keyboard and mouse emulation off
  kSettingSmoothAbsoluteMouse = 24,
  kSettingLedBaselineBrightness = 44,
  kSettingLedUserBrightness = 45,
  kSettingEnableRawJoystick = 46,
  kSettingImuMode = 48,               // bits: 0 steering, 1 tilt, 2 send orientation, 3 send raw accel, 4 send raw gyro
  kSettingWirelessPacketVersion = 49,
  kSettingSleepInactivityTimeout = 50,
  kSettingLeftTrackpadClickPressure = 52,
  kSettingRightTrackpadClickPressure = 53,
  kSettingHapticsEnabled = 70,
  kSettingSteamWatchdogEnable = 71,
};
// Trackpad modes (kSettingLeftTrackpadMode, kSettingRightTrackpadMode).
enum TrackpadMode : uint16_t {
  kTrackpadAbsoluteMouse = 0,
  kTrackpadRelativeMouse = 1,
  kTrackpadDpadFourWayDiscrete = 2,
  kTrackpadDpadFourWayOverlap = 3,
  kTrackpadDpadEightWay = 4,
  kTrackpadRadialMode = 5,
  kTrackpadAbsoluteDpad = 6,
  kTrackpadNone = 7,
  kTrackpadGestureKeyboard = 8,
};

constexpr uint16_t kImuRawAccelAndGyro = 0x18;

// Which trackpad a haptic pulse is for, as the wire has it (right and left are the other way round from Linux's names "for legacy reasons").
enum class HapticPad : uint8_t { Right = 0, Left = 1, Both = 2 };

// Everything the controller reports beyond the standard pad (gamepad::State): the trackpads, the motion sensors and the extra buttons.
struct Extended {
  uint32_t sequence = 0;
  int16_t left_pad_x = 0, left_pad_y = 0;     // up and right positive, 0 when the pad is not touched
  int16_t right_pad_x = 0, right_pad_y = 0;
  bool left_pad_touched = false, right_pad_touched = false;
  bool left_pad_clicked = false, right_pad_clicked = false;
  uint16_t left_pad_pressure = 0, right_pad_pressure = 0;   // (Steam Deck)
  bool left_stick_touched = false, right_stick_touched = false;   // (Steam Deck, 2026 controller: the capacitive caps of the sticks)
  bool left_grip_touched = false, right_grip_touched = false;     // (2026 controller)
  uint16_t left_trigger = 0, right_trigger = 0;   // 0..32767, the full-resolution values behind State's 0..255
  bool left_trigger_full = false, right_trigger_full = false;   // the trigger's click at the end of its travel
  int16_t accel[3] = {};                      // the IMU: x, y, z as the controller reports them (16384 = 1 g at the default range)
  int16_t gyro[3] = {};                       // (16 counts per degree per second at the default range)
  int16_t orientation[4] = {};                // the controller's own fusion: w, x, y, z (32767 = 1.0)
  uint16_t battery_millivolts = 0;            // (wireless controllers)
};

// The controller's 3-byte button field (state bytes 8..10) and the Steam Deck's additional ones, as bits of a 64-bit word (byte 8 is bits 0..7).
enum : uint64_t {
  kBitRightTriggerFull = 1ull << 0,
  kBitLeftTriggerFull = 1ull << 1,
  kBitRightShoulder = 1ull << 2,
  kBitLeftShoulder = 1ull << 3,
  kBitY = 1ull << 4,
  kBitB = 1ull << 5,
  kBitX = 1ull << 6,
  kBitA = 1ull << 7,
  kBitDpadUp = 1ull << 8,
  kBitDpadRight = 1ull << 9,
  kBitDpadLeft = 1ull << 10,
  kBitDpadDown = 1ull << 11,
  kBitSelect = 1ull << 12,     // the left menu button (View, "back")
  kBitSteam = 1ull << 13,      // the Steam button
  kBitStart = 1ull << 14,      // the right menu button
  kBitLeftGrip = 1ull << 15,   // Steam Controller: the left back lever; Steam Deck: L5 (the lower left back button)
  kBitRightGrip = 1ull << 16,  // Steam Controller: the right back lever; Steam Deck: R5
  kBitLeftPadClick = 1ull << 17,
  kBitRightPadClick = 1ull << 18,
  kBitLeftPadTouch = 1ull << 19,
  kBitRightPadTouch = 1ull << 20,
  kBitLeftStickClick = 1ull << 22,    // (Steam Controller: the joystick)
  kBitLeftPadAndStick = 1ull << 23,   // Steam Controller: the left pad and the joystick are both in use; their reports alternate
  kBitRightStickClick = 1ull << 26,   // (Steam Deck: byte 11 bit 2)
  kBitL4 = 1ull << 41,                // (Steam Deck: byte 13 bit 1, the upper left back button)
  kBitR4 = 1ull << 42,                // (byte 13 bit 2)
  kBitLeftStickTouch = 1ull << 46,    // (byte 13 bit 6)
  kBitRightStickTouch = 1ull << 47,   // (byte 13 bit 7)
  kBitQuickAccess = 1ull << 50,       // (byte 14 bit 2: the "..." button)
};

// A received report, classified.
enum class Message : uint8_t { None, State, Wireless, Status, Other };
struct Decoded {
  Message message = Message::None;
  uint8_t wireless_event = 0;   // kWirelessDisconnected, kWirelessConnected, kWirelessPairing
};

// Decodes a 64-byte vendor report of the 2015 Steam Controller (wired or through the receiver) into `state` and `extended`. Battery reports
// set the battery; anything short or unknown is Message::None and changes nothing. Untrusted input: every offset is checked.
[[nodiscard]] Decoded decode_controller(ConstByteView report, gamepad::State* state, Extended* extended);
// The Steam Deck's report (type 0x09; wireless and battery as decode_controller).
[[nodiscard]] Decoded decode_deck(ConstByteView report, gamepad::State* state, Extended* extended);

// --- Bluetooth LE (2015 controller) -------------------------------------------------------------------------------------------------
constexpr uint8_t kBleReportId = 0x03;
constexpr uint32_t kBleSegmentSize = 20, kBleSegmentPayload = 18, kBleMaxSegments = 8;
constexpr uint8_t kBleSegmentData = 0x80, kBleSegmentLast = 0x40;
// The message's type (low nibble of its first byte) and the parts that may follow, in this order.
enum : uint32_t {
  kBleTypeState = 4,
  kBleTypeStatus = 5,
  kBleButtons = 0x0010,     // 3 bytes: the buttons (USB bytes 8..10)
  kBleTriggers = 0x0020,    // 2 bytes: the triggers, 0..255
  kBleButtons2 = 0x0040,    // 3 bytes: more buttons (the 64-bit word's bytes 5..7)
  kBleStick = 0x0080,       // 4 bytes: the joystick
  kBleLeftPad = 0x0100,     // 4 bytes
  kBleRightPad = 0x0200,    // 4 bytes
  kBleAccel = 0x0400,       // 6 bytes
  kBleGyro = 0x0800,        // 6 bytes
  kBleOrientation = 0x1000, // 8 bytes
};

// Puts BLE segments (whole reports 0x03, id included) back into messages. add() returns true when a segment completed a message, which
// message() then holds until the next add(). A segment out of order starts over; segments without the data bit are ignored.
class BleReassembler {
 public:
  [[nodiscard]] bool add(ConstByteView segment);
  ConstByteView message() const { return ConstByteView(buffer_).first(length_); }

 private:
  uint8_t buffer_[kBleSegmentPayload * kBleMaxSegments] = {};
  uint32_t length_ = 0;
  uint32_t next_ = 0;   // the segment expected next
};
// A reassembled state message. Parts that it leaves out keep their last values; false for another message or one that is too short.
[[nodiscard]] bool decode_ble(ConstByteView message, gamepad::State* state, Extended* extended);
// Cuts a 64-byte command into feature reports 0x03 of kBleSegmentSize bytes each, written one after the other into `out`; returns how many
// segments (0 if `out` cannot hold them).
uint32_t segment_ble_command(ConstByteView command, ByteView out);

// --- 2026 Steam Controller ------------------------------------------------------------------------------------------------------------
enum : uint8_t {
  kIbexState = 0x42,            // 54 bytes with the orientation
  kIbexBattery = 0x43,
  kIbexStateCompact = 0x45,     // 46 bytes: the same without the orientation
  kIbexStateTimed = 0x47,       // 46 bytes: trackpad and IMU timestamps, no orientation
  kIbexWireless = 0x79,         // byte 1: 1 disconnected, 2 connected, 3 paired
  kIbexFeatureController = 0x01,   // the feature report id of commands to the controller
  kIbexFeatureReceiver = 0x02,     // ... and to a receiver
  kIbexRumble = 0x80,           // output report: the motors (10 bytes)
  kIbexPulse = 0x81,            // output report: a haptic pulse train (8 bytes)
};
constexpr uint32_t kIbexRumbleSize = 10, kIbexPulseSize = 8;
// The 2026 controller's button word (bytes 2..5 of its state reports).
enum : uint32_t {
  kIbexA = 1u << 0, kIbexB = 1u << 1, kIbexX = 1u << 2, kIbexY = 1u << 3,
  kIbexQuickAccess = 1u << 4, kIbexR3 = 1u << 5, kIbexMenu = 1u << 6, kIbexR4 = 1u << 7,
  kIbexR5 = 1u << 8, kIbexRB = 1u << 9, kIbexDpadDown = 1u << 10, kIbexDpadRight = 1u << 11,
  kIbexDpadLeft = 1u << 12, kIbexDpadUp = 1u << 13, kIbexView = 1u << 14, kIbexL3 = 1u << 15,
  kIbexSteam = 1u << 16, kIbexL4 = 1u << 17, kIbexL5 = 1u << 18, kIbexLB = 1u << 19,
  kIbexRightStickTouch = 1u << 20, kIbexRightPadTouch = 1u << 21, kIbexRightPadClick = 1u << 22, kIbexRightTriggerClick = 1u << 23,
  kIbexLeftStickTouch = 1u << 24, kIbexLeftPadTouch = 1u << 25, kIbexLeftPadClick = 1u << 26, kIbexLeftTriggerClick = 1u << 27,
  kIbexRightGripTouch = 1u << 28, kIbexLeftGripTouch = 1u << 29,
};
// Decodes an input report of the 2026 controller (report id first).
[[nodiscard]] Decoded decode_ibex(ConstByteView report, gamepad::State* state, Extended* extended);
// A command as feature report `report_id` (kIbexFeatureController or kIbexFeatureReceiver): the id, then `command` (a 64-byte message from the
// encoders below) cut to 63 bytes. Returns 64, or 0 if `out` is too small.
uint32_t encode_ibex_feature(uint8_t report_id, ConstByteView command, ByteView out);
// Output report 0x80: the motors (the left is the big one), 0..65535 each. The controller stops them after about 50 ms, so they are sent
// again while they run.
uint32_t encode_ibex_rumble(uint16_t left, uint16_t right, ByteView out);
uint32_t encode_ibex_pulse(HapticPad pad, uint16_t on_us, uint16_t off_us, uint16_t repeat, ByteView out);

// --- Commands (feature reports). Each writes a whole 64-byte message into `out` and returns its size (kReportSize), 0 if `out` is too small.
uint32_t encode_simple(uint8_t message, ByteView out);   // a message without arguments (kClearDigitalMappings, kLoadDefaultSettings ...)
struct SettingValue {
  uint8_t setting;
  uint16_t value;
};
// kSetSettingsValues with 1..20 settings; 0 for none or too many.
uint32_t encode_settings(ArrayView<const SettingValue> settings, ByteView out);
// Lizard mode off is kClearDigitalMappings followed by these settings: the 2015 controller's trackpads to "none"; the Deck's and the 2026
// controller's lizard mode setting to 0 and their watchdog off (otherwise the firmware turns lizard mode back on when it is not told
// again within a few seconds). Lizard mode on is kSetDefaultDigitalMappings followed by kLoadDefaultSettings.
enum class Family : uint8_t { Controller2015, Deck, Ibex };
uint32_t encode_lizard_off(Family family, ByteView out);
// A haptic pulse train on a trackpad: `count` pulses of `duration_us`, `interval_us` apart, at `gain_db` (-24 .. +6 dB).
uint32_t encode_haptic_pulse(HapticPad pad, uint16_t duration_us, uint16_t interval_us, uint16_t count, int8_t gain_db, ByteView out);
// The Deck's two rumble motors (the left is the big, low-frequency one), 0..65535 each. The Deck stops them by itself, so they are sent again
// while they run (Linux: every 50 ms).
// The 2015 controller has no motors: a "motor" is a train of haptic pulses on one trackpad, longer with the strength (0.1 .. 2 ms on), at
// 125 Hz on the left (the heavy motor) and 250 Hz on the right, lasting kRumbleTrainUs (send it again while the motor runs). 0 for strength 0.
constexpr uint32_t kRumbleTrainUs = 300000;
uint32_t encode_rumble_train(HapticPad pad, uint16_t strength, ByteView out);
// The bytes of a command that carry something (its id, length byte and arguments): what BLE sends of it, cut into segments.
uint32_t command_length(ConstByteView command);
uint32_t encode_deck_rumble(uint16_t left, uint16_t right, ByteView out);
uint32_t encode_get_string_attribute(uint8_t attribute, ByteView out);
// The string in a reply to kGetStringAttribute (as read with GET_REPORT); false if it is not that reply. Copies at most out.size()-1
// printable characters and ends them with a 0.
[[nodiscard]] bool decode_string_attribute(ConstByteView reply, uint8_t attribute, ArrayView<char> out);
// The answer to kDongleGetWirelessState: true when a controller is connected to that slot of the receiver.
[[nodiscard]] bool decode_wireless_state(ConstByteView reply, bool* connected);
// The Steam button's LED, 0..100 %.
uint32_t encode_led_brightness(uint8_t percent, ByteView out);

// Whether a HID report descriptor has a feature report (a Feature main item): the controller's interface is the one that does.
bool has_feature_report(ConstByteView descriptor);
// Whether it is a 2026 receiver's pogo-pin interface (its first collection's usage is 0xFF000002), which is not a controller.
bool is_ibex_pogo_interface(ConstByteView descriptor);

}  // namespace steam
}  // namespace hardware
