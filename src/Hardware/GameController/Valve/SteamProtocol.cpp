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

#include "Hardware/GameController/Valve/SteamProtocol.hpp"

namespace hardware {
namespace steam {

namespace {
constexpr uint32_t kHeader = 4;

uint16_t u16_at(ConstByteView r, uint32_t at) { return static_cast<uint16_t>(r[at] | (r[at + 1] << 8)); }
int16_t s16_at(ConstByteView r, uint32_t at) { return static_cast<int16_t>(u16_at(r, at)); }
uint32_t u32_at(ConstByteView r, uint32_t at) { return u16_at(r, at) | (uint32_t{u16_at(r, at + 2)} << 16); }
uint64_t bits_at(ConstByteView r, uint32_t at, uint32_t bytes) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{r[at + i]} << (8 * i);
  return v;
}

// The standard pad's buttons from the controller's bits. The face buttons are named by position: A south, B east, X west, Y north, as on
// an Xbox pad (the Steam Controller and the Deck use the same letters in the same places).
struct BitMap {
  uint64_t bit;
  uint32_t button;
};
constexpr BitMap kCommon[] = {
    {kBitA, gamepad::kSouth},           {kBitB, gamepad::kEast},           {kBitX, gamepad::kWest},
    {kBitY, gamepad::kNorth},           {kBitLeftShoulder, gamepad::kLeftShoulder},   {kBitRightShoulder, gamepad::kRightShoulder},
    {kBitDpadUp, gamepad::kDpadUp},     {kBitDpadDown, gamepad::kDpadDown}, {kBitDpadLeft, gamepad::kDpadLeft},
    {kBitDpadRight, gamepad::kDpadRight}, {kBitSelect, gamepad::kBack},     {kBitStart, gamepad::kStart},
    {kBitSteam, gamepad::kGuide},       {kBitLeftGrip, gamepad::kPaddle1},  {kBitRightGrip, gamepad::kPaddle2},
    {kBitLeftStickClick, gamepad::kLeftStick},
};
uint32_t map_bits(uint64_t bits, ArrayView<const BitMap> map) {
  uint32_t buttons = 0;
  for (const BitMap& m : map) buttons |= (bits & m.bit) ? m.button : 0;
  return buttons;
}
// The Steam Controller has no right stick: its right trackpad stands in for one (as Steam's gamepad configuration has it), and clicking the
// pad is the stick's click.
constexpr BitMap kControllerOnly[] = {{kBitRightPadClick, gamepad::kRightStick}};
constexpr BitMap kDeckOnly[] = {
    {kBitRightStickClick, gamepad::kRightStick}, {kBitL4, gamepad::kPaddle3}, {kBitR4, gamepad::kPaddle4}, {kBitQuickAccess, gamepad::kMisc}};

// 0..32767 (a Deck trigger) as 0..255.
uint8_t trigger_u8(uint16_t value) { return static_cast<uint8_t>((value > 32767 ? 32767 : value) >> 7); }
// 0..255 as 0..32767 (the Steam Controller's 8-bit triggers in Extended's resolution).
uint16_t trigger_u15(uint8_t value) { return static_cast<uint16_t>((value << 7) | (value >> 1)); }

void common_flags(uint64_t bits, Extended* e) {
  e->left_pad_touched = (bits & kBitLeftPadTouch) != 0;
  e->right_pad_touched = (bits & kBitRightPadTouch) != 0;
  e->left_pad_clicked = (bits & kBitLeftPadClick) != 0;
  e->right_pad_clicked = (bits & kBitRightPadClick) != 0;
  e->left_trigger_full = (bits & kBitLeftTriggerFull) != 0;
  e->right_trigger_full = (bits & kBitRightTriggerFull) != 0;
}

void read_imu(ConstByteView r, uint32_t accel, uint32_t gyro, uint32_t orientation, Extended* e) {
  for (uint32_t i = 0; i < 3; ++i) {
    e->accel[i] = s16_at(r, accel + 2 * i);
    e->gyro[i] = s16_at(r, gyro + 2 * i);
  }
  for (uint32_t i = 0; i < 4; ++i) e->orientation[i] = s16_at(r, orientation + 2 * i);
}

// A message the Steam Controller and the Deck share: the wireless event and the battery report. None when it is neither.
Decoded decode_shared(ConstByteView r, gamepad::State* state, Extended* extended) {
  Decoded d;
  const uint8_t type = r[2];
  if (type == kMessageWireless) {
    if (r.size() < kHeader + 1) [[unlikely]] return d;
    d.message = Message::Wireless;
    d.wireless_event = r[4];
    return d;
  }
  if (type == kMessageStatus) {
    // Payload: sequence (4), 4 bytes not used here, the battery's voltage in millivolts (2) and its charge in percent (1).
    if (r.size() < 15) [[unlikely]] return d;
    d.message = Message::Status;
    extended->battery_millivolts = u16_at(r, 12);
    const uint8_t percent = r[14];
    state->battery_kind = gamepad::BatteryKind::Alkaline;   // (two AA cells, rechargeable or not: the controller cannot tell)
    state->battery_percent = percent > 100 ? 100 : percent;
    state->charging = false;
    return d;
  }
  d.message = Message::Other;
  return d;
}

bool has_header(ConstByteView r) { return r.size() >= kHeader && r[0] == 0x01 && r[1] == 0x00; }
}  // namespace

Decoded decode_controller(ConstByteView r, gamepad::State* state, Extended* e) {
  if (!has_header(r)) [[unlikely]] return Decoded();
  if (r[2] != kMessageState) return decode_shared(r, state, e);
  if (r.size() < 48) [[unlikely]] return Decoded();
  e->sequence = u32_at(r, 4);
  const uint64_t bits = bits_at(r, 8, 3);
  common_flags(bits, e);
  state->buttons = map_bits(bits, ArrayView<const BitMap>(kCommon)) | map_bits(bits, ArrayView<const BitMap>(kControllerOnly));
  state->left_trigger = r[11];
  state->right_trigger = r[12];
  e->left_trigger = trigger_u15(r[11]);
  e->right_trigger = trigger_u15(r[12]);
  // Bytes 16..19 are the left trackpad while a finger is on it, the joystick otherwise. When both are in use the controller alternates them
  // (and says so), so each keeps its last value through the other's reports.
  const int16_t x = s16_at(r, 16), y = s16_at(r, 18);
  const bool both = (bits & kBitLeftPadAndStick) != 0;
  if (e->left_pad_touched) {
    e->left_pad_x = x;
    e->left_pad_y = y;
    if (!both) state->left_x = state->left_y = 0;
  } else {
    state->left_x = x;
    state->left_y = y;
    if (!both) e->left_pad_x = e->left_pad_y = 0;
  }
  e->right_pad_x = e->right_pad_touched ? s16_at(r, 20) : 0;
  e->right_pad_y = e->right_pad_touched ? s16_at(r, 22) : 0;
  state->right_x = e->right_pad_x;
  state->right_y = e->right_pad_y;
  read_imu(r, 28, 34, 40, e);
  if (r.size() >= 64) e->battery_millivolts = u16_at(r, 62);
  Decoded d;
  d.message = Message::State;
  return d;
}

Decoded decode_deck(ConstByteView r, gamepad::State* state, Extended* e) {
  if (!has_header(r)) [[unlikely]] return Decoded();
  if (r[2] != kMessageDeckState) return decode_shared(r, state, e);
  if (r.size() < 60) [[unlikely]] return Decoded();
  e->sequence = u32_at(r, 4);
  const uint64_t bits = bits_at(r, 8, 8);
  common_flags(bits, e);
  e->left_stick_touched = (bits & kBitLeftStickTouch) != 0;
  e->right_stick_touched = (bits & kBitRightStickTouch) != 0;
  state->buttons = map_bits(bits, ArrayView<const BitMap>(kCommon)) | map_bits(bits, ArrayView<const BitMap>(kDeckOnly));
  e->left_pad_x = s16_at(r, 16);
  e->left_pad_y = s16_at(r, 18);
  e->right_pad_x = s16_at(r, 20);
  e->right_pad_y = s16_at(r, 22);
  read_imu(r, 24, 30, 36, e);
  e->left_trigger = u16_at(r, 44);
  e->right_trigger = u16_at(r, 46);
  state->left_trigger = trigger_u8(e->left_trigger);
  state->right_trigger = trigger_u8(e->right_trigger);
  state->left_x = s16_at(r, 48);
  state->left_y = s16_at(r, 50);
  state->right_x = s16_at(r, 52);
  state->right_y = s16_at(r, 54);
  e->left_pad_pressure = u16_at(r, 56);
  e->right_pad_pressure = u16_at(r, 58);
  state->battery_kind = gamepad::BatteryKind::Wired;   // (the machine's own controller: the machine's battery is not the pad's)
  Decoded d;
  d.message = Message::State;
  return d;
}

// --- Bluetooth LE ---

bool BleReassembler::add(ConstByteView segment) {
  if (segment.size() < 2 || segment[0] != kBleReportId) [[unlikely]] return false;
  const uint8_t header = segment[1];
  if (!(header & kBleSegmentData)) return false;          // (not part of a message)
  const uint32_t number = header & 0x07;
  if (number == 0) {                                       // a new message
    length_ = 0;
    next_ = 0;
  }
  if (number != next_) [[unlikely]] {                      // a segment was lost: wait for the next message
    length_ = 0;
    next_ = 0;
    return false;
  }
  const ConstByteView payload = segment.dropped(2).at_most(kBleSegmentPayload);
  ByteView(buffer_).subview(number * kBleSegmentPayload, payload.size()).copy_from(payload);
  length_ = number * kBleSegmentPayload + static_cast<uint32_t>(payload.size());
  ++next_;
  if (header & kBleSegmentLast) {
    next_ = 0;
    return true;
  }
  if (next_ >= kBleMaxSegments) [[unlikely]] {             // eight segments and still no end: not a message
    length_ = 0;
    next_ = 0;
  }
  return false;
}

uint32_t segment_ble_command(ConstByteView command, ByteView out) {
  const uint32_t segments = (static_cast<uint32_t>(command.size()) + kBleSegmentPayload - 1) / kBleSegmentPayload;
  if (segments == 0 || segments > kBleMaxSegments || out.size() < uint64_t{segments} * kBleSegmentSize) [[unlikely]] return 0;
  for (uint32_t i = 0; i < segments; ++i) {
    ByteView seg = out.subview(i * kBleSegmentSize, kBleSegmentSize);
    seg.fill(0);
    seg[0] = kBleReportId;
    seg[1] = static_cast<uint8_t>(kBleSegmentData | (i + 1 == segments ? kBleSegmentLast : 0) | i);
    const ConstByteView part = command.dropped(i * kBleSegmentPayload).at_most(kBleSegmentPayload);
    seg.subview(2, part.size()).copy_from(part);
  }
  return segments;
}

namespace {
// The BLE triggers: an 8-bit value spread to 15 bits ((v << 7) | v), whose full travel is 26000 (as SDL reads them).
uint8_t ble_trigger(uint8_t v) {
  const uint32_t wide = (uint32_t{v} << 7) | v;
  const uint32_t scaled = wide * 32767 / 26000;
  return static_cast<uint8_t>((scaled > 32767 ? 32767 : scaled) >> 7);
}
}  // namespace

bool decode_ble(ConstByteView m, gamepad::State* state, Extended* e) {
  if (m.size() < 2) [[unlikely]] return false;
  if ((m[0] & 0x0F) != kBleTypeState) return false;   // (status messages: nothing a pad state needs)
  const uint32_t mask = (m[0] & 0xF0u) | (uint32_t{m[1]} << 8);
  static constexpr struct { uint32_t bit, size; } kParts[] = {
      {kBleButtons, 3}, {kBleTriggers, 2}, {kBleButtons2, 3}, {kBleStick, 4}, {kBleLeftPad, 4},
      {kBleRightPad, 4}, {kBleAccel, 6}, {kBleGyro, 6}, {kBleOrientation, 8}};
  uint32_t need = 2;
  for (const auto& p : kParts) need += (mask & p.bit) ? p.size : 0;
  if (m.size() < need) [[unlikely]] return false;     // (checked whole first: a short message changes nothing)
  uint32_t at = 2;
  uint64_t bits = 0;
  bool have_bits = false;
  if (mask & kBleButtons) {
    bits |= bits_at(m, at, 3);
    have_bits = true;
    at += 3;
  }
  if (mask & kBleTriggers) {
    state->left_trigger = ble_trigger(m[at]);
    state->right_trigger = ble_trigger(m[at + 1]);
    e->left_trigger = trigger_u15(state->left_trigger);
    e->right_trigger = trigger_u15(state->right_trigger);
    at += 2;
  }
  if (mask & kBleButtons2) {
    bits |= bits_at(m, at, 3) << 40;
    have_bits = true;
    at += 3;
  }
  if (have_bits) {
    common_flags(bits, e);
    state->buttons = map_bits(bits, ArrayView<const BitMap>(kCommon)) | map_bits(bits, ArrayView<const BitMap>(kControllerOnly));
  }
  if (mask & kBleStick) {
    state->left_x = s16_at(m, at);
    state->left_y = s16_at(m, at + 2);
    at += 4;
  }
  if (mask & kBleLeftPad) {
    e->left_pad_x = s16_at(m, at);
    e->left_pad_y = s16_at(m, at + 2);
    at += 4;
  }
  if (mask & kBleRightPad) {
    e->right_pad_x = s16_at(m, at);
    e->right_pad_y = s16_at(m, at + 2);
    at += 4;
  }
  state->right_x = e->right_pad_touched ? e->right_pad_x : 0;
  state->right_y = e->right_pad_touched ? e->right_pad_y : 0;
  if (mask & kBleAccel) {
    for (uint32_t i = 0; i < 3; ++i) e->accel[i] = s16_at(m, at + 2 * i);
    at += 6;
  }
  if (mask & kBleGyro) {
    for (uint32_t i = 0; i < 3; ++i) e->gyro[i] = s16_at(m, at + 2 * i);
    at += 6;
  }
  if (mask & kBleOrientation)
    for (uint32_t i = 0; i < 4; ++i) e->orientation[i] = s16_at(m, at + 2 * i);
  return true;
}

// --- 2026 controller ---

namespace {
struct Bit32 {
  uint32_t bit, button;
};
constexpr Bit32 kIbexButtons[] = {
    {kIbexA, gamepad::kSouth},          {kIbexB, gamepad::kEast},           {kIbexX, gamepad::kWest},
    {kIbexY, gamepad::kNorth},          {kIbexQuickAccess, gamepad::kMisc}, {kIbexR3, gamepad::kRightStick},
    {kIbexMenu, gamepad::kStart},       {kIbexR4, gamepad::kPaddle4},       {kIbexR5, gamepad::kPaddle2},
    {kIbexRB, gamepad::kRightShoulder}, {kIbexDpadDown, gamepad::kDpadDown}, {kIbexDpadRight, gamepad::kDpadRight},
    {kIbexDpadLeft, gamepad::kDpadLeft}, {kIbexDpadUp, gamepad::kDpadUp},   {kIbexView, gamepad::kBack},
    {kIbexL3, gamepad::kLeftStick},     {kIbexSteam, gamepad::kGuide},      {kIbexL4, gamepad::kPaddle3},
    {kIbexL5, gamepad::kPaddle1},       {kIbexLB, gamepad::kLeftShoulder},
};
// A signed 0..32767 trigger as 0..255 (anything below 0 is released).
uint8_t ibex_trigger(int16_t v) { return v <= 0 ? 0 : static_cast<uint8_t>(v >> 7); }
}  // namespace

Decoded decode_ibex(ConstByteView r, gamepad::State* state, Extended* e) {
  Decoded d;
  if (r.size() < 2) [[unlikely]] return d;
  switch (r[0]) {
    case kIbexWireless:
      d.message = Message::Wireless;
      d.wireless_event = r[1];
      return d;
    case kIbexBattery: {
      if (r.size() < 15) [[unlikely]] return d;
      d.message = Message::Status;
      const uint8_t charge_state = r[1];   // 0 reset, 1 discharging, 2 charging, 3 checking the source, 4 done
      state->battery_kind = gamepad::BatteryKind::Rechargeable;
      state->battery_percent = r[2] > 100 ? 100 : r[2];
      state->charging = charge_state == 2;
      e->battery_millivolts = u16_at(r, 3);
      return d;
    }
    case kIbexState:
    case kIbexStateCompact:
    case kIbexStateTimed:
      break;
    default:
      d.message = Message::Other;
      return d;
  }
  const bool timed = r[0] == kIbexStateTimed;
  if (r.size() < (r[0] == kIbexState ? 54u : 46u)) [[unlikely]] return d;
  e->sequence = r[1];
  const uint32_t b = u32_at(r, 2);
  uint32_t buttons = 0;
  for (const Bit32& m : kIbexButtons) buttons |= (b & m.bit) ? m.button : 0;
  state->buttons = buttons;
  e->left_pad_touched = (b & kIbexLeftPadTouch) != 0;
  e->right_pad_touched = (b & kIbexRightPadTouch) != 0;
  e->left_pad_clicked = (b & kIbexLeftPadClick) != 0;
  e->right_pad_clicked = (b & kIbexRightPadClick) != 0;
  e->left_trigger_full = (b & kIbexLeftTriggerClick) != 0;
  e->right_trigger_full = (b & kIbexRightTriggerClick) != 0;
  e->left_stick_touched = (b & kIbexLeftStickTouch) != 0;
  e->right_stick_touched = (b & kIbexRightStickTouch) != 0;
  e->left_grip_touched = (b & kIbexLeftGripTouch) != 0;
  e->right_grip_touched = (b & kIbexRightGripTouch) != 0;
  const int16_t lt = s16_at(r, 6), rt = s16_at(r, 8);
  e->left_trigger = static_cast<uint16_t>(lt < 0 ? 0 : lt);
  e->right_trigger = static_cast<uint16_t>(rt < 0 ? 0 : rt);
  state->left_trigger = ibex_trigger(lt);
  state->right_trigger = ibex_trigger(rt);
  state->left_x = s16_at(r, 10);
  state->left_y = s16_at(r, 12);
  state->right_x = s16_at(r, 14);
  state->right_y = s16_at(r, 16);
  const uint32_t pads = timed ? 20 : 18;   // (the timed report has a 16-bit trackpad timestamp first)
  e->left_pad_x = s16_at(r, pads);
  e->left_pad_y = s16_at(r, pads + 2);
  e->left_pad_pressure = u16_at(r, pads + 4);
  e->right_pad_x = s16_at(r, pads + 6);
  e->right_pad_y = s16_at(r, pads + 8);
  e->right_pad_pressure = u16_at(r, pads + 10);
  for (uint32_t i = 0; i < 3; ++i) {
    e->accel[i] = s16_at(r, 34 + 2 * i);
    e->gyro[i] = s16_at(r, 40 + 2 * i);
  }
  if (r[0] == kIbexState)
    for (uint32_t i = 0; i < 4; ++i) e->orientation[i] = s16_at(r, 46 + 2 * i);
  d.message = Message::State;
  return d;
}

uint32_t encode_ibex_feature(uint8_t report_id, ConstByteView command, ByteView out) {
  if (out.size() < kReportSize || command.empty()) [[unlikely]] return 0;
  ByteView r = out.first(kReportSize);
  r.fill(0);
  r[0] = report_id;
  const ConstByteView body = command.at_most(kReportSize - 1);
  r.subview(1, body.size()).copy_from(body);
  return kReportSize;
}

uint32_t encode_ibex_rumble(uint16_t left, uint16_t right, ByteView out) {
  if (out.size() < kIbexRumbleSize) [[unlikely]] return 0;
  ByteView r = out.first(kIbexRumbleSize);
  r.fill(0);
  r[0] = kIbexRumble;
  // [1] type 0, [2..3] intensity 0 (the speeds alone decide), [4..5] left speed, [6] its gain (dB), [7..8] right speed, [9] its gain.
  r[4] = static_cast<uint8_t>(left);
  r[5] = static_cast<uint8_t>(left >> 8);
  r[6] = 2;
  r[7] = static_cast<uint8_t>(right);
  r[8] = static_cast<uint8_t>(right >> 8);
  r[9] = 0;
  return kIbexRumbleSize;
}

uint32_t encode_ibex_pulse(HapticPad pad, uint16_t on_us, uint16_t off_us, uint16_t repeat, ByteView out) {
  if (out.size() < kIbexPulseSize) [[unlikely]] return 0;
  ByteView r = out.first(kIbexPulseSize);
  r[0] = kIbexPulse;
  r[1] = static_cast<uint8_t>(pad);
  r[2] = static_cast<uint8_t>(on_us);
  r[3] = static_cast<uint8_t>(on_us >> 8);
  r[4] = static_cast<uint8_t>(off_us);
  r[5] = static_cast<uint8_t>(off_us >> 8);
  r[6] = static_cast<uint8_t>(repeat);
  r[7] = static_cast<uint8_t>(repeat >> 8);
  return kIbexPulseSize;
}

// --- Commands ---

uint32_t encode_simple(uint8_t message, ByteView out) {
  if (out.size() < kReportSize) [[unlikely]] return 0;
  ByteView r = out.first(kReportSize);
  r.fill(0);
  r[0] = message;
  return kReportSize;
}

uint32_t encode_settings(ArrayView<const SettingValue> settings, ByteView out) {
  constexpr uint32_t kMaxSettings = (kReportSize - 2) / 3;
  if (out.size() < kReportSize || settings.empty() || settings.size() > kMaxSettings) [[unlikely]] return 0;
  ByteView r = out.first(kReportSize);
  r.fill(0);
  r[0] = kSetSettingsValues;
  r[1] = static_cast<uint8_t>(3 * settings.size());
  uint32_t at = 2;
  for (const SettingValue& s : settings) {
    r[at] = s.setting;
    r[at + 1] = static_cast<uint8_t>(s.value);
    r[at + 2] = static_cast<uint8_t>(s.value >> 8);
    at += 3;
  }
  return kReportSize;
}

uint32_t encode_lizard_off(Family family, ByteView out) {
  if (family == Family::Controller2015) {
    static constexpr SettingValue kController[] = {
        {kSettingLeftTrackpadMode, kTrackpadNone},
        {kSettingRightTrackpadMode, kTrackpadNone},
    };
    return encode_settings(ArrayView<const SettingValue>(kController), out);
  }
  static constexpr SettingValue kDeck[] = {
      {kSettingLizardMode, 0},
      {kSettingSteamWatchdogEnable, 0},
  };
  return encode_settings(ArrayView<const SettingValue>(kDeck), out);
}

uint32_t encode_rumble_train(HapticPad pad, uint16_t strength, ByteView out) {
  if (strength == 0) return 0;
  const uint32_t period_us = pad == HapticPad::Right ? 4000 : 8000;
  const uint32_t on_us = 100 + uint32_t{strength} * 1900 / 65535;
  return encode_haptic_pulse(pad, static_cast<uint16_t>(on_us), static_cast<uint16_t>(period_us - on_us),
                             static_cast<uint16_t>(kRumbleTrainUs / period_us), 0, out);
}

uint32_t command_length(ConstByteView command) {
  if (command.size() < 2) [[unlikely]] return static_cast<uint32_t>(command.size());
  const uint32_t length = 2 + uint32_t{command[1]};
  return length < command.size() ? length : static_cast<uint32_t>(command.size());
}

uint32_t encode_haptic_pulse(HapticPad pad, uint16_t duration_us, uint16_t interval_us, uint16_t count, int8_t gain_db, ByteView out) {
  if (!encode_simple(kTriggerHapticPulse, out)) [[unlikely]] return 0;
  out[1] = 8;
  out[2] = static_cast<uint8_t>(pad);
  out[3] = static_cast<uint8_t>(duration_us);
  out[4] = static_cast<uint8_t>(duration_us >> 8);
  out[5] = static_cast<uint8_t>(interval_us);
  out[6] = static_cast<uint8_t>(interval_us >> 8);
  out[7] = static_cast<uint8_t>(count);
  out[8] = static_cast<uint8_t>(count >> 8);
  const int8_t gain = gain_db < -24 ? -24 : gain_db > 6 ? 6 : gain_db;
  out[9] = static_cast<uint8_t>(gain);
  return kReportSize;
}

uint32_t encode_deck_rumble(uint16_t left, uint16_t right, ByteView out) {
  if (!encode_simple(kTriggerRumble, out)) [[unlikely]] return 0;
  out[1] = 9;
  // [2] type 0; [3..4] intensity 0 (the system's); [5..6] the left motor's speed; [7..8] the right's; [9], [10] their gains (Linux: 2, 0).
  out[5] = static_cast<uint8_t>(left);
  out[6] = static_cast<uint8_t>(left >> 8);
  out[7] = static_cast<uint8_t>(right);
  out[8] = static_cast<uint8_t>(right >> 8);
  out[9] = 2;
  out[10] = 0;
  return kReportSize;
}

uint32_t encode_get_string_attribute(uint8_t attribute, ByteView out) {
  if (!encode_simple(kGetStringAttribute, out)) [[unlikely]] return 0;
  out[1] = 0x15;   // (the length of the answer asked for)
  out[2] = attribute;
  return kReportSize;
}

bool decode_string_attribute(ConstByteView reply, uint8_t attribute, ArrayView<char> out) {
  if (out.empty()) [[unlikely]] return false;
  out[0] = 0;
  if (reply.size() < 3 || reply[0] != kGetStringAttribute || reply[1] < 1 || reply[2] != attribute) [[unlikely]] return false;
  const uint64_t declared = reply[1] - 1u;
  const uint64_t available = reply.size() - 3;
  uint64_t length = declared < available ? declared : available;
  if (length > out.size() - 1) length = out.size() - 1;
  uint64_t n = 0;
  for (; n < length; ++n) {
    const uint8_t c = reply[3 + n];
    if (c == 0) break;
    out[n] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
  }
  out[n] = 0;
  return true;
}

bool decode_wireless_state(ConstByteView reply, bool* connected) {
  if (reply.size() < 3 || reply[0] != kDongleGetWirelessState || reply[1] < 1) [[unlikely]] return false;
  *connected = reply[2] == 2;
  return true;
}

uint32_t encode_led_brightness(uint8_t percent, ByteView out) {
  const SettingValue led[] = {{kSettingLedUserBrightness, static_cast<uint16_t>(percent > 100 ? 100 : percent)}};
  return encode_settings(ArrayView<const SettingValue>(led), out);
}

namespace {
// Walks the short items of a report descriptor (HID 1.11 section 6.2.2.2; long items are skipped). `visit(prefix, data)` returns false to
// stop. The descriptor is untrusted: an item that runs past the end ends the walk.
template <class Visit>
void walk_items(ConstByteView d, Visit&& visit) {
  uint64_t at = 0;
  while (at < d.size()) {
    const uint8_t prefix = d[at];
    if (prefix == 0xFE) {                        // a long item: size, tag, data
      if (at + 2 >= d.size()) [[unlikely]] return;
      at += 3 + uint64_t{d[at + 1]};
      continue;
    }
    static constexpr uint8_t kSize[4] = {0, 1, 2, 4};
    const uint32_t size = kSize[prefix & 3];
    if (at + 1 + size > d.size()) [[unlikely]] return;
    const uint32_t data = static_cast<uint32_t>(bits_at(d, static_cast<uint32_t>(at + 1), size));
    if (!visit(prefix, data, size)) return;
    at += 1 + size;
  }
}
}  // namespace

bool has_feature_report(ConstByteView d) {
  bool found = false;
  walk_items(d, [&](uint8_t prefix, uint32_t, uint32_t) {
    found = (prefix & 0xFC) == 0xB0;             // Main item, tag Feature
    return !found;
  });
  return found;
}

bool is_ibex_pogo_interface(ConstByteView d) {
  uint32_t page = 0, usage = 0;
  bool result = false;
  walk_items(d, [&](uint8_t prefix, uint32_t data, uint32_t size) {
    switch (prefix & 0xFC) {
      case 0x04: page = data; return true;                          // Usage Page
      case 0x08: usage = size == 4 ? data : (page << 16) | data; return true;   // Usage
      case 0xA0: result = usage == 0xFF000002u; return false;       // the first Collection
      default: return true;
    }
  });
  return result;
}

}  // namespace steam
}  // namespace hardware
