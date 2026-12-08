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
#include "Hardware/VirtualReality/Valve/UsbLighthouse.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"
#include "Media/Zlib.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware {

namespace {
constexpr uint8_t kClassHid = 3;
constexpr uint8_t kTransferInterrupt = 3;
constexpr uint8_t kClassInterfaceIn = 0xA1, kClassInterfaceOut = 0x21;
constexpr uint8_t kHidGetReport = 0x01, kHidSetReport = 0x09;
constexpr uint16_t kReportTypeFeature = 3;
constexpr uint32_t kMaxInterfaces = 4;
constexpr uint32_t kMaxConfigReads = lighthouse::ConfigAssembler::kMaxCompressed / lighthouse::ConfigAssembler::kMaxPart + 2;
constexpr uint32_t kReadBudget = 32;   // reports per interface per poll

// The HID interfaces (alternate setting 0) with an interrupt IN endpoint, in descriptor order.
uint32_t hid_interfaces(ConstByteView configuration, ArrayView<LighthouseInterface> out) {
  UsbDescriptorWalker walker(configuration);
  ConstByteView d;
  UsbConfigurationInfo config;
  if (!walker.next(&d) || !parse_usb_configuration(d, &config)) [[unlikely]] return 0;
  uint32_t count = 0;
  LighthouseInterface current;
  bool open = false;
  auto close = [&]() {
    if (open && current.in_endpoint && count < out.size()) out[count++] = current;
    open = false;
  };
  while (walker.next(&d)) {
    UsbInterfaceInfo interface;
    UsbEndpointInfo endpoint;
    const uint8_t type = usb_descriptor_type(d);
    if (type == kUsbDescriptorInterface && parse_usb_interface(d, &interface)) {
      close();
      current = LighthouseInterface{};
      current.configuration = config.value;
      current.number = interface.number;
      open = interface.alternate_setting == 0 && interface.device_class == kClassHid;
    } else if (open && type == kUsbDescriptorEndpoint && parse_usb_endpoint(d, &endpoint) && endpoint.transfer_type() == kTransferInterrupt &&
               endpoint.is_in() && !current.in_endpoint) {
      current.in_endpoint = endpoint.address;
      current.in_max_packet = endpoint.max_packet;
      current.in_interval = endpoint.interval;
    }
  }
  close();
  return count;
}

bool start(IUsbHostController& host, uint32_t port, const LighthouseInterface& i) {
  return host.start_interrupt_in(port, i.in_endpoint, i.in_max_packet, i.in_interval);
}
}  // namespace

LighthouseUsbDevice lighthouse_usb_device(uint16_t vendor, uint16_t product) {
  if (vendor != lighthouse::kVendorValve) return LighthouseUsbDevice::None;
  switch (product) {
    case lighthouse::kFpgaReceiver:
    case lighthouse::kLighthouseReceiver: return LighthouseUsbDevice::Headset;
    case lighthouse::kWatchman: return LighthouseUsbDevice::Dongle;
    case lighthouse::kWatchmanGen2: return LighthouseUsbDevice::DongleGen2;
    default: return LighthouseUsbDevice::None;
  }
}

UniquePointer<IVrDevice> probe_lighthouse_device(allocators::IAllocator& allocator, IUsbHostController& host, uint32_t port) {
  UsbDeviceDescriptor descriptor;
  if (!host.device_descriptor(port, &descriptor)) return UniquePointer<IVrDevice>();
  const uint16_t vendor = descriptor.vendor_id, product = descriptor.product_id;   // (copies: the descriptor is packed)
  const LighthouseUsbDevice device = lighthouse_usb_device(vendor, product);
  if (device == LighthouseUsbDevice::None) return UniquePointer<IVrDevice>();
  uint8_t buffer[512];
  uint16_t length = 0;
  if (!host.configuration_descriptor(port, ByteView(buffer), &length)) [[unlikely]] return UniquePointer<IVrDevice>();
  LighthouseInterface interfaces[kMaxInterfaces];
  const uint32_t found = hid_interfaces(ConstByteView(buffer).at_most(length), ArrayView<LighthouseInterface>(interfaces));
  if (found == 0) [[unlikely]] return UniquePointer<IVrDevice>();
  if (!host.set_configuration(port, interfaces[0].configuration)) [[unlikely]] return UniquePointer<IVrDevice>();
  UniquePointer<IVrDevice> result;
  if (device == LighthouseUsbDevice::Headset) {
    // Interface 0 is the IMU's and 1 the pulses'; a sensor device without the second is not one this driver knows.
    if (found < 2 || interfaces[0].number != 0 || interfaces[1].number != 1) [[unlikely]] return UniquePointer<IVrDevice>();
    auto headset = UniquePointer<UsbLighthouseHeadset>::make(allocator, host, port, allocator, interfaces[0], interfaces[1]);
    if (!headset || !headset->initialize()) [[unlikely]] return UniquePointer<IVrDevice>();
    result = UniquePointer<IVrDevice>(util::move(headset));
  } else {
    const lighthouse::Generation generation = device == LighthouseUsbDevice::DongleGen2 ? lighthouse::Generation::Two : lighthouse::Generation::One;
    auto dongle = UniquePointer<UsbWatchmanDongle>::make(allocator, host, port, allocator, interfaces[0], generation);
    if (!dongle || !dongle->initialize()) [[unlikely]] return UniquePointer<IVrDevice>();
    result = UniquePointer<IVrDevice>(util::move(dongle));
  }
  return result;
}

// --- Shared -----------------------------------------------------------------------------------------------------------------------------
bool UsbLighthouseBase::present() const {
  UsbDeviceDescriptor d;
  return host_.port_generation(port_) == generation_ && host_.device_descriptor(port_, &d);
}

bool UsbLighthouseBase::imu(vr::ImuReading* latest, uint64_t* samples) const {
  if (samples) *samples = samples_;
  if (samples_ == 0) return false;
  if (latest) *latest = latest_;
  return true;
}

bool UsbLighthouseBase::get_feature(uint8_t interface, uint8_t id, ByteView out) {
  if (out.size() < lighthouse::kFeatureSize) [[unlikely]] return false;
  ByteView buffer = out.first(lighthouse::kFeatureSize);
  buffer.fill(0);
  const uint16_t value = static_cast<uint16_t>((kReportTypeFeature << 8) | id);
  if (!host_.control_in(port_, kClassInterfaceIn, kHidGetReport, value, interface, buffer)) return false;
  return buffer[0] == id;   // (the id comes first; another id is not the answer)
}

bool UsbLighthouseBase::set_feature(uint8_t interface, uint8_t id, ConstByteView report) {
  if (report.empty() || report[0] != id) [[unlikely]] return false;
  const uint16_t value = static_cast<uint16_t>((kReportTypeFeature << 8) | id);
  return host_.control_out_data(port_, kClassInterfaceOut, kHidSetReport, value, interface, report);
}

bool UsbLighthouseBase::read_description(uint8_t interface) {
  uint8_t feature[lighthouse::kFeatureSize];
  lighthouse::ImuRange range;
  // (the range reads 0 just after power-on: Monado asks twice)
  if (!(get_feature(interface, lighthouse::kReportImuRange, ByteView(feature)) && lighthouse::decode_imu_range(ConstByteView(feature), &range)) &&
      !(get_feature(interface, lighthouse::kReportImuRange, ByteView(feature)) && lighthouse::decode_imu_range(ConstByteView(feature), &range)))
    return false;
  range_ = range;
  // The configuration: a zlib stream of JSON.
  if (!get_feature(interface, lighthouse::kReportConfigStart, ByteView(feature))) return false;
  UniquePointer<lighthouse::ConfigAssembler> assembler = UniquePointer<lighthouse::ConfigAssembler>::make(allocator_);
  if (!assembler) [[unlikely]] return false;
  for (uint32_t i = 0; i < kMaxConfigReads && !assembler->done(); ++i)
    if (!get_feature(interface, lighthouse::kReportConfigRead, ByteView(feature)) || !assembler->add(ConstByteView(feature))) [[unlikely]] return false;
  if (!assembler->done()) [[unlikely]] return false;
  ByteBuffer json(allocator_);
  if (!media::inflate(assembler->compressed(), &json, lighthouse::ConfigAssembler::kMaxJson)) [[unlikely]] return false;
  lighthouse::DeviceConfig config;
  if (!lighthouse::parse_config(StringView(json.view()), &config)) [[unlikely]] return false;
  config_ = config;
  return true;
}

void UsbLighthouseBase::add_imu(const lighthouse::ImuSample& sample) {
  latest_ = lighthouse::to_reading(sample, range_, config_.imu);
  ++samples_;
}

// --- Headset ----------------------------------------------------------------------------------------------------------------------------
bool UsbLighthouseHeadset::initialize() {
  if (!read_description(sensors_.number)) [[unlikely]] return false;
  uint8_t feature[lighthouse::kFeatureSize];
  if (get_feature(sensors_.number, lighthouse::kReportFirmware, ByteView(feature))) (void)lighthouse::decode_firmware_version(ConstByteView(feature), &firmware_);
  uint8_t command[5];
  if (!lighthouse::encode_sensors_on(ByteView(command)) || !set_feature(sensors_.number, lighthouse::kReportMode, ConstByteView(command))) [[unlikely]]
    return false;
  if (!lighthouse::encode_receiver_reset(ByteView(command)) || !set_feature(sensors_.number, lighthouse::kReportReceiver, ConstByteView(command)))
    [[unlikely]] return false;
  return start(host_, port_, sensors_) && start(host_, port_, pulses_);
}

vr::DeviceKind UsbLighthouseHeadset::kind() const {
  const vr::DeviceKind k = lighthouse::kind_of(config_.model);
  return k == vr::DeviceKind::Unknown ? vr::DeviceKind::HeadMounted : k;   // (28DE:2300 is also the 2018 tracker: its model says so)
}

bool UsbLighthouseHeadset::poll() {
  if (!present()) return false;
  bool changed = false;
  uint8_t report[64];
  uint16_t length = 0;
  for (uint32_t n = 0; n < kReadBudget && host_.poll_interrupt_in(port_, sensors_.in_endpoint, ByteView(report), &length); ++n) {
    lighthouse::ImuSample slots[lighthouse::kImuSamplesPerReport], fresh[lighthouse::kImuSamplesPerReport];
    if (!lighthouse::decode_imu_report(ConstByteView(report).at_most(length), ArrayView<lighthouse::ImuSample>(slots))) continue;
    const uint32_t count = sequencer_.take(ArrayView<const lighthouse::ImuSample>(slots), ArrayView<lighthouse::ImuSample>(fresh));
    for (uint32_t i = 0; i < count; ++i) add_imu(fresh[i]);
    changed = changed || count != 0;
  }
  for (uint32_t n = 0; n < kReadBudget && host_.poll_interrupt_in(port_, pulses_.in_endpoint, ByteView(report), &length); ++n) {
    lighthouse::Pulse pulses[9];
    uint32_t count = 0;
    if (!lighthouse::decode_pulses(ConstByteView(report).at_most(length), ArrayView<lighthouse::Pulse>(pulses), &count)) continue;
    for (uint32_t i = 0; i < count; ++i) pulse_count_ += pulses[i].sensor < lighthouse::kMaxSensors;
    changed = changed || count != 0;
  }
  return changed;
}

// --- Dongle -----------------------------------------------------------------------------------------------------------------------------
const char* UsbWatchmanDongle::name() const {
  if (config_.model != lighthouse::Model::Unknown) return lighthouse::model_name(config_.model);
  return generation_kind_ == lighthouse::Generation::Two ? "Watchman dongle (gen 2)" : "Watchman dongle";
}

vr::DeviceKind UsbWatchmanDongle::kind() const {
  const vr::DeviceKind k = lighthouse::kind_of(config_.model);
  return k == vr::DeviceKind::Unknown ? vr::DeviceKind::Controller : k;
}

void UsbWatchmanDongle::connect() {
  described_at_ = polls_;
  if (!read_description(radio_.number)) return;   // (nothing paired, or it is off: the dongle does not answer for it)
  decoder_.set_model(config_.model);
  connected_ = true;
}

bool UsbWatchmanDongle::initialize() {
  if (!start(host_, port_, radio_)) [[unlikely]] return false;
  connect();
  return true;   // (a dongle without its controller is still the dongle: the controller connects later)
}

bool UsbWatchmanDongle::poll() {
  if (!present()) return false;
  ++polls_;
  bool changed = false;
  uint8_t report[64];
  uint16_t length = 0;
  bool heard = false;
  for (uint32_t n = 0; n < kReadBudget && host_.poll_interrupt_in(port_, radio_.in_endpoint, ByteView(report), &length); ++n) {
    lighthouse::WatchmanUpdate update;
    if (!decoder_.decode(ConstByteView(report).at_most(length), &state_, &update)) continue;
    if (update.disconnected) {
      changed = changed || connected_;
      connected_ = false;
      state_ = vr::ControllerState{};
      continue;
    }
    heard = true;
    for (uint32_t i = 0; i < update.imu_count; ++i) add_imu(update.imu[i]);
    changed = changed || update.input || update.battery || update.imu_count;
  }
  // A device that talks but was not described (it was off at start-up, or came back): describe it, at most once a second.
  if (heard && !connected_ && polls_ - described_at_ >= kDescribeRetryPolls) {
    connect();
    changed = changed || connected_;
  }
  return changed;
}

bool UsbWatchmanDongle::controller_state(vr::ControllerState* out) const {
  if (!connected_ || kind() != vr::DeviceKind::Controller) return false;
  *out = state_;
  return true;
}

bool UsbWatchmanDongle::haptic(uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms) {
  if (!connected()) return false;
  uint8_t command[10];
  const uint32_t length = lighthouse::encode_haptic(frequency_hz, amplitude, duration_ms, ByteView(command));
  return length && set_feature(radio_.number, lighthouse::kReportCommand, ConstByteView(command).first(length));
}

}  // namespace hardware
