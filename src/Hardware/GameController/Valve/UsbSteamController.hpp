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

// Valve's controllers on USB (SteamProtocol.hpp): the Steam Controller (2015) on its cable or through its receiver, the Steam Deck's built-in
// controller, and the Steam Controller (2026) on its cable, through its "Puck" receiver or through the Steam Machine's built-in receiver.
//
// Each controller interface of the device (the HID interface with a feature report; a receiver has one per controller it can pair) is driven
// on its own, like the pads of an Xbox 360 receiver: a pad that comes and goes without the device leaving (connected() follows the
// receiver's wireless events) waits in the game controller service until it pairs.
//
// The firmware's keyboard and mouse ("lizard mode") stay on while no program reads the pad, so the trackpad and the triggers work as a mouse
// on the desktop (a Steam Deck has no other, besides its touchscreen): the standard keyboard and mouse drivers take those interfaces, this
// driver only the controller's. When a program starts reading the pad (set_in_use), lizard mode is turned off, so a game does not get
// keystrokes and pointer movement for every button and trackpad touch; when the program stops, it is turned on again. This is what Linux's
// hid-steam driver does when a program opens the pad.
//
// Motors: the Deck and the 2026 controller have two rumble motors, which they stop by themselves after about 50 ms, so they are sent again
// while they run. The 2015 controller has none: its trackpads' haptic actuators play pulse trains instead (a buzz on the left pad for the
// low-frequency motor, on the right for the high-frequency one), renewed while the motor is on.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Hardware/GameController/IGameController.hpp"
#include "Hardware/GameController/Valve/SteamProtocol.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

// Which of Valve's controller devices a USB product is.
enum class SteamUsbDevice : uint8_t {
  None,
  Controller2015,        // 28DE:1102, wired
  Receiver2015,          // 28DE:1142, four controllers
  Deck,                  // 28DE:1205
  Ibex,                  // 28DE:1302, the 2026 controller wired
  IbexReceiver,          // 28DE:1304 (Puck) and 1305 (Steam Machine)
};
SteamUsbDevice steam_usb_device(uint16_t vendor_id, uint16_t product_id);
inline bool is_steam_receiver(SteamUsbDevice d) { return d == SteamUsbDevice::Receiver2015 || d == SteamUsbDevice::IbexReceiver; }

// One controller interface of a device.
struct SteamUsbChannel {
  uint8_t configuration = 0, interface_number = 0;
  uint8_t in_endpoint = 0, out_endpoint = 0;    // out: 0 when the interface has none
  uint16_t in_max_packet = 0, out_max_packet = 0;
  uint8_t in_interval = 0, out_interval = 0;
};

// The controller interfaces of the device on a root port (reads their report descriptors; sets the configuration). Returns how many, up to
// out.size(). Zero for a device that is not one of Valve's controllers.
uint32_t find_steam_channels(IUsbHostController& host, uint32_t port, ArrayView<SteamUsbChannel> out);
// Whether `interface_number` of the device on the port is one of its controller interfaces (or a 2026 receiver's pogo-pin interface): those
// are this driver's, the others (the lizard-mode keyboard and mouse) the input drivers'.
bool steam_claims_interface(IUsbHostController& host, uint32_t port, uint8_t interface_number);

class UsbSteamController final : public IGameController {
 public:
  static constexpr uint32_t kMotorResendPolls = 12;       // ~48 ms at the service's 4 ms rounds (Linux: every 50 ms)
  static constexpr uint32_t kHapticResendPolls = 60;      // ~240 ms: the 2015 controller's pulse trains last 300 ms
  static constexpr uint32_t kLizardRefreshPolls = 750;    // ~3 s: lizard mode off is told again while a program reads the pad

  UsbSteamController(IUsbHostController& host, uint32_t port, const SteamUsbChannel& channel, SteamUsbDevice device, uint16_t vendor,
                     uint16_t product);
  const char* name() const override { return info_.name; }
  bool initialize() override;
  void shutdown() override;
  const gamepad::Info& info() const override { return info_; }
  bool poll() override;
  const gamepad::State& state() const override { return state_; }
  [[nodiscard]] bool set_output(const gamepad::Output& output) override;
  bool present() const override { return host_.port_generation(port_) == generation_; }
  bool connected() const override { return connected_ && present(); }
  void set_in_use(bool in_use) override;

  // The trackpads, motion sensors and the rest of the last report.
  const steam::Extended& extended() const { return extended_; }
  bool lizard_mode() const { return lizard_; }
  steam::Family family() const { return family_; }
  // The controller's serial number ("FXAA12345678"); empty when it did not say.
  const char* serial() const { return serial_; }

 private:
  [[nodiscard]] bool send_command(ConstByteView message);              // a 64-byte message as a feature report
  [[nodiscard]] bool read_reply(uint8_t report_id, ByteView reply);     // GET_REPORT feature; `reply` without the id
  [[nodiscard]] bool send_simple(uint8_t message);
  [[nodiscard]] bool send_output_report(ConstByteView report);         // (2026 controller) interrupt OUT, else SET_REPORT output
  void apply_lizard(bool on);
  bool send_motors();
  void read_serial();

  IUsbHostController& host_;
  uint32_t port_;
  SteamUsbChannel channel_;
  SteamUsbDevice device_;
  steam::Family family_;
  uint32_t generation_;
  gamepad::Info info_;
  gamepad::State state_;
  gamepad::Output output_;
  steam::Extended extended_;
  char serial_[24] = {};
  uint32_t polls_ = 0;
  uint32_t motors_sent_at_ = 0;
  uint32_t lizard_sent_at_ = 0;
  bool connected_ = false;
  bool lizard_ = true;           // the firmware's default
  bool in_use_ = false;
  bool out_ready_ = false;
};

}  // namespace hardware
