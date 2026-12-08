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

// The USB drivers of SteamVR's Lighthouse devices (LighthouseProtocol.hpp has the wire formats):
//
//   - UsbLighthouseHeadset: a headset's sensor device (28DE:2000 Vive, 28DE:2300 Vive Pro and Index). Interface 0 sends the IMU; interface 1
//     the photodiode pulses. At start it reads the IMU ranges, the firmware version and the configuration (model, serial, calibration), and
//     turns the sensor reports on.
//   - UsbWatchmanDongle: a Watchman dongle (28DE:2101, 28DE:2102) and the one controller or tracker paired to it. The device's description
//     is read when it connects (the dongle answers the feature reports for it), and again after it turned off and back on.
//
// The wired Vive wand (28DE:2012) and the wired trackers (28DE:2022, and the 2018 tracker's 28DE:2300) are not driven: their button
// reports are not documented by any source read (docs/ValveHardware.md).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Hardware/VirtualReality/IVrDevice.hpp"
#include "Hardware/VirtualReality/Valve/LighthouseProtocol.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

struct LighthouseInterface {
  uint8_t configuration = 0, number = 0;
  uint8_t in_endpoint = 0, in_interval = 0;
  uint16_t in_max_packet = 0;
};

enum class LighthouseUsbDevice : uint8_t { None, Headset, Dongle, DongleGen2 };
LighthouseUsbDevice lighthouse_usb_device(uint16_t vendor, uint16_t product);

// The device on a root port as a VR device, or null (not a Lighthouse device this driver takes, or it did not start).
UniquePointer<IVrDevice> probe_lighthouse_device(allocators::IAllocator& allocator, IUsbHostController& host, uint32_t port);

class UsbLighthouseBase : public IVrDevice {
 public:
  UsbLighthouseBase(IUsbHostController& host, uint32_t port, allocators::IAllocator& allocator)
      : host_(host), port_(port), allocator_(allocator), generation_(host.port_generation(port)) {}
  const char* serial() const override { return config_.serial; }
  bool present() const override;
  bool imu(vr::ImuReading* latest, uint64_t* samples) const override;
  const lighthouse::DeviceConfig& config() const { return config_; }
  const lighthouse::ImuRange& imu_range() const { return range_; }

 protected:
  // GET_REPORT of feature `id` on `interface` into `out` (64 bytes, id first).
  [[nodiscard]] bool get_feature(uint8_t interface, uint8_t id, ByteView out);
  [[nodiscard]] bool set_feature(uint8_t interface, uint8_t id, ConstByteView report);
  // The ranges and the configuration (model, serial, calibration) through `interface`.
  [[nodiscard]] bool read_description(uint8_t interface);
  void add_imu(const lighthouse::ImuSample& sample);

  IUsbHostController& host_;
  uint32_t port_;
  allocators::IAllocator& allocator_;
  uint32_t generation_;
  lighthouse::DeviceConfig config_;
  lighthouse::ImuRange range_;
  vr::ImuReading latest_;
  uint64_t samples_ = 0;
};

class UsbLighthouseHeadset final : public UsbLighthouseBase {
 public:
  UsbLighthouseHeadset(IUsbHostController& host, uint32_t port, allocators::IAllocator& allocator, const LighthouseInterface& sensors,
                       const LighthouseInterface& pulses)
      : UsbLighthouseBase(host, port, allocator), sensors_(sensors), pulses_(pulses) {}
  const char* name() const override { return lighthouse::model_name(config_.model); }
  bool initialize() override;
  void shutdown() override {}
  vr::DeviceKind kind() const override;
  bool poll() override;
  uint64_t pulses() const override { return pulse_count_; }
  const lighthouse::FirmwareVersion& firmware() const { return firmware_; }

 private:
  LighthouseInterface sensors_, pulses_;
  lighthouse::ImuSequencer sequencer_;
  lighthouse::FirmwareVersion firmware_;
  uint64_t pulse_count_ = 0;
};

class UsbWatchmanDongle final : public UsbLighthouseBase {
 public:
  UsbWatchmanDongle(IUsbHostController& host, uint32_t port, allocators::IAllocator& allocator, const LighthouseInterface& radio,
                    lighthouse::Generation generation)
      : UsbLighthouseBase(host, port, allocator), radio_(radio), decoder_(generation, lighthouse::Model::Unknown), generation_kind_(generation) {}
  const char* name() const override;
  bool initialize() override;
  void shutdown() override {}
  vr::DeviceKind kind() const override;
  vr::Hand hand() const override { return lighthouse::hand_of(config_.model); }
  bool connected() const override { return present() && connected_; }
  bool poll() override;
  bool controller_state(vr::ControllerState* out) const override;
  bool haptic(uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms) override;

  static constexpr uint32_t kDescribeRetryPolls = 250;   // ~1 s between tries to read a device that has not answered yet

 private:
  void connect();

  LighthouseInterface radio_;
  lighthouse::WatchmanDecoder decoder_;
  lighthouse::Generation generation_kind_;
  vr::ControllerState state_;
  bool connected_ = false;
  uint32_t polls_ = 0, described_at_ = 0;
};

}  // namespace hardware
