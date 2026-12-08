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

#include "Hardware/GameController/Bluetooth/BluetoothGamepad.hpp"
#include "Hardware/GameController/GameControllerCatalog.hpp"
#include "Hardware/GameController/HidGamepad.hpp"
#include "Hardware/GameController/SonyProtocol.hpp"
#include "Hardware/GameController/SwitchProtocol.hpp"
#include "Hardware/GameController/Valve/SteamProtocol.hpp"
#include "Hardware/GameController/XboxProtocol.hpp"

namespace hardware {

namespace {
constexpr uint16_t kMicrosoft = 0x045E;

// Steam: the 2015 Steam Controller's BLE firmware (its state in segmented reports 0x03, commands as segmented feature reports 0x03);
// SteamIbex: the 2026 Steam Controller over BLE (its USB reports, commands as feature report 1, motors as output report 0x80).
enum class Kind : uint8_t { None, Xbox, DualShock4, DualSense, SwitchPro, Steam, SteamIbex, Hid };

// The gamepad report of a report map, or null (the map is untrusted: parse_report_map checks it).
bool gamepad_report(ConstByteView report_map, hid::ReportMap* map, const hid::InputReport** report) {
  *report = nullptr;
  if (report_map.empty() || !hid::parse_report_map(report_map, map)) return false;
  *report = hid::find_gamepad_report(*map);
  return *report != nullptr;
}

Kind kind_of(const BluetoothPadIdentity& id, bool has_gamepad_report) {
  if (const gamepad::CatalogEntry* e = gamepad::find_controller(id.vendor_id, id.product_id)) {
    if (e->protocol == gamepad::Protocol::DualShock4) return Kind::DualShock4;
    if (e->protocol == gamepad::Protocol::DualSense) return Kind::DualSense;
    if (e->protocol == gamepad::Protocol::SwitchPro) return Kind::SwitchPro;
    if (e->protocol == gamepad::Protocol::SteamController) return id.product_id == steam::kIbexBle ? Kind::SteamIbex : Kind::Steam;
  }
  if (!has_gamepad_report) return Kind::None;
  return id.vendor_id == kMicrosoft ? Kind::Xbox : Kind::Hid;
}

class BluetoothGamepad final : public IGameController {
 public:
  BluetoothGamepad(SharedPointer<HidPadChannel> channel, Kind kind, const BluetoothPadIdentity& identity)
      : channel_(util::move(channel)), kind_(kind) {
    switch (kind) {
      case Kind::Xbox: info_.protocol = gamepad::Protocol::XboxOne; break;
      case Kind::DualShock4: info_.protocol = gamepad::Protocol::DualShock4; break;
      case Kind::DualSense: info_.protocol = gamepad::Protocol::DualSense; break;
      case Kind::SwitchPro: info_.protocol = gamepad::Protocol::SwitchPro; break;
      case Kind::Steam:
      case Kind::SteamIbex: info_.protocol = gamepad::Protocol::SteamController; break;
      default: info_.protocol = gamepad::Protocol::Hid; break;
    }
    info_.vendor_id = identity.vendor_id;
    info_.product_id = identity.product_id;
    info_.capabilities = kind == Kind::Xbox ? gamepad::kCapRumble | gamepad::kCapTriggers | gamepad::kCapRightStick
                                            : kind == Kind::Hid ? 0
                                            // (the 2015 controller's BLE state messages carry no battery level)
                                            : kind == Kind::Steam ? gamepad::protocol_capabilities(info_.protocol)
                                                                  : gamepad::protocol_capabilities(info_.protocol) | gamepad::kCapBattery;
    const gamepad::CatalogEntry* entry = gamepad::find_controller(identity.vendor_id, identity.product_id);
    const char* name = entry ? entry->name : identity.name && identity.name[0] ? identity.name : "Bluetooth game controller";
    uint32_t i = 0;
    for (; name[i] && i + 1 < sizeof(info_.name); ++i) info_.name[i] = name[i];
    info_.name[i] = 0;
  }

  // The HID decoder for Xbox and generic pads.
  bool set_report(const hid::InputReport& report) {
    if (!hid_.init(report)) [[unlikely]] return false;
    hid_report_id_ = report.id;
    if (kind_ == Kind::Xbox) hid_.set_button_map(ArrayView<const uint32_t>(xbox::kBluetoothButtonMap));
    info_.capabilities |= hid_.capabilities();
    return true;
  }

  const char* name() const override { return info_.name; }

  bool initialize() override { return true; }

  // What a pad needs to start sending its full reports. Done from the first poll (the game controller service's thread), never from the
  // transport's: a feature read waits for the transport to bring the answer in.
  void start() {
    started_ = true;
    uint8_t buffer[96];
    uint32_t length = 0;
    switch (kind_) {
      case Kind::DualShock4:
        (void)channel_->get_feature(sony::kDualShock4BtEnableFeature, ByteView(buffer), &length);   // (the read itself is the switch; no answer: it stays reduced)
        break;
      case Kind::DualSense:
        (void)channel_->get_feature(sony::kDualSenseBtEnableFeature, ByteView(buffer), &length);
        break;
      case Kind::SwitchPro:
        (void)channel_->send_output(ConstByteView(buffer).first(nintendo::encode_full_report_mode(sequence_++, ByteView(buffer))));
        break;
      case Kind::Steam: {
        // The state messages in their second form (the one decode_ble reads); lizard mode stays on until a program uses the pad.
        static constexpr steam::SettingValue kPacketVersion[] = {{steam::kSettingWirelessPacketVersion, 2}};
        (void)send_steam(ConstByteView(buffer).first(steam::encode_settings(ArrayView<const steam::SettingValue>(kPacketVersion), ByteView(buffer))));
        break;
      }
      default:
        break;
    }
    if (in_use_ && lizard_) apply_lizard(false);
  }

  // A Steam command (a 64-byte message) to the pad: cut into BLE segments for the 2015 controller, feature report 1 for the 2026 one.
  bool send_steam(ConstByteView command) {
    if (command.empty()) [[unlikely]] return false;
    uint8_t buffer[steam::kBleSegmentSize * steam::kBleMaxSegments];
    if (kind_ == Kind::SteamIbex) {
      const uint32_t length = steam::encode_ibex_feature(steam::kIbexFeatureController, command, ByteView(buffer));
      return length && channel_->set_feature(ConstByteView(buffer).first(length));
    }
    const uint32_t segments = steam::segment_ble_command(command.first(steam::command_length(command)), ByteView(buffer));
    if (segments == 0) [[unlikely]] return false;
    for (uint32_t i = 0; i < segments; ++i)
      if (!channel_->set_feature(ConstByteView(buffer).subview(i * steam::kBleSegmentSize, steam::kBleSegmentSize))) [[unlikely]] return false;
    return true;
  }
  bool send_steam_simple(uint8_t message) {
    uint8_t command[steam::kReportSize];
    return send_steam(ConstByteView(command).first(steam::encode_simple(message, ByteView(command))));
  }

  // Lizard mode (the firmware's own keyboard and mouse) off while a program reads the pad, back on afterwards.
  void apply_lizard(bool on) {
    uint8_t command[steam::kReportSize];
    bool ok;
    if (on) {
      ok = send_steam_simple(steam::kSetDefaultDigitalMappings) && send_steam_simple(steam::kLoadDefaultSettings);
      if (ok && kind_ == Kind::Steam) {
        // (the defaults leave the right trackpad off and the state messages in their first form: the mouse, and the form decode_ble reads)
        static constexpr steam::SettingValue kRestore[] = {{steam::kSettingRightTrackpadMode, steam::kTrackpadAbsoluteMouse},
                                                           {steam::kSettingWirelessPacketVersion, 2}};
        ok = send_steam(ConstByteView(command).first(steam::encode_settings(ArrayView<const steam::SettingValue>(kRestore), ByteView(command))));
      }
    } else if (kind_ == Kind::Steam) {
      static constexpr steam::SettingValue kOff[] = {{steam::kSettingLeftTrackpadMode, steam::kTrackpadNone},
                                                     {steam::kSettingRightTrackpadMode, steam::kTrackpadNone},
                                                     {steam::kSettingSmoothAbsoluteMouse, 0}};
      ok = send_steam_simple(steam::kClearDigitalMappings) &&
           send_steam(ConstByteView(command).first(steam::encode_settings(ArrayView<const steam::SettingValue>(kOff), ByteView(command))));
    } else {
      ok = send_steam_simple(steam::kClearDigitalMappings) &&
           send_steam(ConstByteView(command).first(steam::encode_lizard_off(steam::Family::Ibex, ByteView(command))));
    }
    if (ok) lizard_ = on;
    lizard_sent_at_ = polls_;
  }

  void set_in_use(bool in_use) override {
    in_use_ = in_use;
    if (started_ && present() && (kind_ == Kind::Steam || kind_ == Kind::SteamIbex) && lizard_ == in_use) apply_lizard(!in_use);
  }

  bool send_motors() {
    uint8_t message[steam::kReportSize];
    motors_sent_at_ = polls_;
    if (kind_ == Kind::SteamIbex)
      return channel_->send_output(ConstByteView(message).first(steam::encode_ibex_rumble(output_.low_frequency, output_.high_frequency, ByteView(message))));
    bool ok = true;
    const struct { uint16_t strength; steam::HapticPad pad; } kMotors[] = {{output_.low_frequency, steam::HapticPad::Left},
                                                                          {output_.high_frequency, steam::HapticPad::Right}};
    for (const auto& m : kMotors)
      if (steam::encode_rumble_train(m.pad, m.strength, ByteView(message))) ok = send_steam(ConstByteView(message)) && ok;
    return ok;
  }
  void shutdown() override {
    if (!present()) return;
    gamepad::Output quiet;
    quiet.player = output_.player;
    (void)set_output(quiet);
    if ((kind_ == Kind::Steam || kind_ == Kind::SteamIbex) && started_ && !lizard_) apply_lizard(true);
  }
  const gamepad::Info& info() const override { return info_; }
  const gamepad::State& state() const override { return state_; }
  bool present() const override { return channel_->attached(); }

  bool poll() override {
    if (!present()) return false;
    if (!started_) start();
    ++polls_;
    bool changed = false;
    uint8_t report[HidPadChannel::kMaxReport];
    uint32_t length = 0;
    for (uint32_t budget = 0; budget < HidPadChannel::kRing && channel_->take(ByteView(report), &length); ++budget) {
      const gamepad::State before = state_;
      if (!decode(ConstByteView(report).first(length))) continue;
      changed = changed || before.buttons != state_.buttons || before.left_x != state_.left_x || before.left_y != state_.left_y ||
                before.right_x != state_.right_x || before.right_y != state_.right_y || before.left_trigger != state_.left_trigger ||
                before.right_trigger != state_.right_trigger;
    }
    if (kind_ == Kind::Steam || kind_ == Kind::SteamIbex) {
      const bool running = output_.low_frequency || output_.high_frequency;
      const uint32_t every = kind_ == Kind::Steam ? kHapticResendPolls : kMotorResendPolls;
      if (running && polls_ - motors_sent_at_ >= every) (void)send_motors();
      if (kind_ == Kind::SteamIbex && !lizard_ && polls_ - lizard_sent_at_ >= kLizardRefreshPolls) apply_lizard(false);   // (its watchdog)
    }
    return changed;
  }

  bool set_output(const gamepad::Output& output) override {
    if (!present()) return false;
    const gamepad::Output before = output_;
    output_ = output;
    uint8_t message[96];
    switch (kind_) {
      case Kind::Xbox:
        return channel_->send_output(ConstByteView(message).first(xbox::encode_bt_rumble(output.low_frequency, output.high_frequency, ByteView(message))));
      case Kind::DualShock4:
        return channel_->send_output(ConstByteView(message).first(sony::encode_dualshock4_bt_output(output, ByteView(message))));
      case Kind::DualSense:
        return channel_->send_output(ConstByteView(message).first(sony::encode_dualsense_bt_output(output, sequence_++, ByteView(message))));
      case Kind::Steam:
      case Kind::SteamIbex: {
        const bool was_running = before.low_frequency || before.high_frequency;
        const bool running = output.low_frequency || output.high_frequency;
        if (!running && !was_running) return true;               // (nothing to start or stop: it has no player lights)
        if (!running && kind_ == Kind::Steam) return true;       // (the pulse trains end by themselves)
        return send_motors();
      }
      case Kind::SwitchPro:
        if (output.player == before.player) return output.low_frequency == 0 && output.high_frequency == 0;   // (no rumble)
        return channel_->send_output(ConstByteView(message).first(nintendo::encode_player_leds(sequence_++, output.player, ByteView(message))));
      default:
        return false;
    }
  }

 private:
  bool decode(ConstByteView r) {
    switch (kind_) {
      case Kind::DualShock4:
        return sony::decode_dualshock4_bt(r, &state_) || sony::decode_bt_reduced(r, &state_);
      case Kind::DualSense:
        return sony::decode_dualsense_bt(r, &state_) || sony::decode_bt_reduced(r, &state_);
      case Kind::SwitchPro:
        return nintendo::decode_full_report(r, &state_) || nintendo::decode_simple_report(r, &state_);
      case Kind::Steam:
        return ble_.add(r) && steam::decode_ble(ble_.message(), &state_, &steam_);
      case Kind::SteamIbex:
        return steam::decode_ibex(r, &state_, &steam_).message == steam::Message::State;
      case Kind::Xbox:
      case Kind::Hid: {
        ConstByteView data = r;
        if (hid_report_id_ != 0) {
          if (data.empty() || data[0] != hid_report_id_) return false;
          data = data.dropped(1);
        }
        if (!hid_.decode(data, &state_)) [[unlikely]] return false;
        if (kind_ == Kind::Xbox) state_.battery_kind = gamepad::BatteryKind::Unknown;   // (the level is in the Battery service, not read here)
        return true;
      }
      case Kind::None:
        break;
    }
    return false;
  }

  SharedPointer<HidPadChannel> channel_;
  Kind kind_;
  gamepad::Info info_;
  gamepad::State state_;
  gamepad::Output output_;
  hid::GamepadDecoder hid_;
  uint8_t hid_report_id_ = 0;
  uint8_t sequence_ = 0;
  bool started_ = false;
  // The Steam controllers.
  static constexpr uint32_t kMotorResendPolls = 12, kHapticResendPolls = 60, kLizardRefreshPolls = 750;   // (as UsbSteamController)
  steam::BleReassembler ble_;
  steam::Extended steam_;
  uint32_t polls_ = 0, motors_sent_at_ = 0, lizard_sent_at_ = 0;
  bool in_use_ = false, lizard_ = true;
};
}  // namespace

bool is_bluetooth_gamepad(const BluetoothPadIdentity& identity, ConstByteView report_map) {
  hid::ReportMap map;
  const hid::InputReport* report = nullptr;
  return kind_of(identity, gamepad_report(report_map, &map, &report)) != Kind::None;
}

UniquePointer<IGameController> make_bluetooth_gamepad(allocators::IAllocator& allocator, SharedPointer<HidPadChannel> channel,
                                                      const BluetoothPadIdentity& identity, ConstByteView report_map) {
  if (!channel) return UniquePointer<IGameController>();
  hid::ReportMap map;
  const hid::InputReport* report = nullptr;
  const bool has_report = gamepad_report(report_map, &map, &report);
  const Kind kind = kind_of(identity, has_report);
  if (kind == Kind::None) return UniquePointer<IGameController>();
  UniquePointer<BluetoothGamepad> pad = UniquePointer<BluetoothGamepad>::make(allocator, util::move(channel), kind, identity);
  if (!pad) [[unlikely]] return UniquePointer<IGameController>();
  if ((kind == Kind::Xbox || kind == Kind::Hid) && !pad->set_report(*report)) return UniquePointer<IGameController>();
  if (!pad->initialize()) [[unlikely]] return UniquePointer<IGameController>();
  return UniquePointer<IGameController>(util::move(pad));
}

}  // namespace hardware
