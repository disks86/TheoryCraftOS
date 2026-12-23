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

// The AMD ACPI methods (docs/Hardware/AMD/RadeonKmsCore.Platform.md 2): ATIF under the graphics device (every function of 2.1, the
// start-up probe with the notification set-up, the BIOS-request event with its backlight and discrete-GPU display actions), ATCS
// (2.2: external state, the PCIe performance request with its three-call retry, device ready, bus width), ATPX (2.3: the parameters,
// the function vector corrected from the flags, power, display and I2C mux control, the switch notifications and sequence, the
// discrete-GPU power-off with its 200 ms wait, the connector mapping and detection ports) and ATRM (2.4: the 4 KiB reads into a
// 256 KiB image and its 0x55 0xaa check).
//
// Every output is firmware data: each structure's 16-bit size field is checked before a field is read, and a field past it is
// absent. The ACPI interpreter is the platform's (IAmdRadeonAcpi).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_radeon {

enum class AcpiMethod : uint8_t { Atif, Atcs, Atpx };

class IAmdRadeonAcpi {
 public:
  // Evaluates `method`(function, in) (an empty `in`: the method gets no buffer). Up to out.size() bytes of the returned buffer go into
  // `out`; `*returned` is its full length. False: the method does not exist or did not return a buffer.
  [[nodiscard]] virtual bool evaluate(AcpiMethod method, uint32_t function, ConstByteView in, ByteView out, uint64_t* returned) = 0;
  // ATRM(offset, length) of the discrete GPU: as above.
  [[nodiscard]] virtual bool atrm(uint32_t offset, uint32_t length, ByteView out, uint64_t* returned) = 0;

 protected:
  IAmdRadeonAcpi() = default;
  ~IAmdRadeonAcpi() = default;
};

enum class AcpiStatus : uint8_t {
  Ok,
  NoMethod,      // the method is absent or failed
  Unsupported,   // the function is not in the method's vector
  Malformed,     // a required field is missing or out of range
  Refused,       // ATCS: the platform refused the request (or answered with an unknown value)
  NotReady,      // the object was not initialised
};
const char* acpi_status_name(AcpiStatus status);

inline constexpr uint64_t kAcpiOutputBytes = 256;   // the largest structure read here

// --- ATIF.

namespace atif {
inline constexpr uint32_t kVerifyInterface = 0x00, kGetSystemParameters = 0x01, kGetSystemBiosRequests = 0x02,
                          kSelectActiveDisplays = 0x03, kGetLidState = 0x04, kGetTvStandard = 0x05, kSetTvStandard = 0x06,
                          kGetPanelExpansionMode = 0x07, kSetPanelExpansionMode = 0x08, kTemperatureChangeNotification = 0x0d,
                          kGetGraphicsDeviceTypes = 0x0f, kGetExternalGpuInformation = 0x15;
// Function vector bits.
inline constexpr uint32_t kFnSystemParameters = 1u << 0, kFnSystemBiosRequests = 1u << 1, kFnSelectActiveDisplays = 1u << 2,
                          kFnLidState = 1u << 3, kFnGetTvStandard = 1u << 4, kFnSetTvStandard = 1u << 5,
                          kFnGetPanelExpansionMode = 1u << 6, kFnSetPanelExpansionMode = 1u << 7,
                          kFnTemperatureChange = 1u << 12, kFnGraphicsDeviceTypes = 1u << 14, kFnExternalGpuInformation = 1u << 20;
// Notification and pending-request bits.
inline constexpr uint32_t kDisplaySwitch = 1u << 0, kPanelExpansion = 1u << 1, kThermalState = 1u << 2, kForcedPowerState = 1u << 3,
                          kSystemPowerSource = 1u << 4, kDisplayConfigurationChange = 1u << 5, kPxGraphicsSwitch = 1u << 6,
                          kPanelBrightness = 1u << 7, kDgpuDisplayEvent = 1u << 8;
inline constexpr uint32_t kNotifyMask = 0x3, kNotifyNone = 0, kNotify81 = 1, kNotifyCode = 2;
inline constexpr uint32_t kLidNotViaInt10 = 1u << 2;
inline constexpr uint8_t kDefaultNotifyCode = 0x81;
// Display bits of SELECT_ACTIVE_DISPLAYS.
inline constexpr uint16_t kLcd1 = 1u << 0, kCrt1 = 1u << 1, kTv = 1u << 2, kDfp1 = 1u << 3, kCrt2 = 1u << 4, kLcd2 = 1u << 5,
                          kDfp2 = 1u << 7, kCv = 1u << 8, kDfp3 = 1u << 9, kDfp4 = 1u << 10, kDfp5 = 1u << 11, kDfp6 = 1u << 12;
// Graphics device type flags.
inline constexpr uint32_t kPxRemovable = 1u << 0, kXgp = 1u << 1, kVgaEnabled = 1u << 2, kXgpInDock = 1u << 3;
inline constexpr uint16_t kExternalPort = 1u << 0;
}  // namespace atif

enum class TvStandard : uint8_t { Ntsc = 0, Pal = 1, PalM = 2, Pal60 = 3, NtscJ = 4, PalCn = 5, PalN = 6, ScartRgb = 9 };
enum class PanelExpansion : uint8_t { Off = 0, Full = 1, Aspect = 2 };
bool tv_standard_valid(uint8_t value);
bool panel_expansion_valid(uint8_t value);

struct AtifBiosRequests {
  uint32_t pending = 0;
  uint8_t panel_expansion = 0, thermal_gfx = 0, thermal_state = 0, forced_power_gfx = 0, forced_power_state = 0, power_source = 0;
  uint8_t backlight = 0;
  bool has_backlight = false;   // the structure reached the backlight byte
};
struct AtifGraphicsDevice {
  uint32_t flags = 0;
  uint16_t bus = 0, device = 0;
};
struct AtifExternalGpu {
  uint16_t flags = 0, bus = 0;
};

// What the ATIF event leads to (2.1 step 2), done by the display and power code.
class IAmdRadeonAtifActions {
 public:
  virtual void set_backlight(uint8_t level) = 0;
  // Wake the device and run a hot-plug event (PowerXpress systems whose discrete GPU stays powered for its displays).
  virtual void dgpu_display_event() = 0;

 protected:
  IAmdRadeonAtifActions() = default;
  ~IAmdRadeonAtifActions() = default;
};

class AmdRadeonAtif {
 public:
  explicit AmdRadeonAtif(IAmdRadeonAcpi& acpi) : acpi_(acpi) {}

  // 2.1 step 1. Only on AVIVO and later with a video BIOS (and an ACPI handle, which the platform answers by having the method).
  [[nodiscard]] AcpiStatus init(bool avivo, bool has_video_bios);
  bool ready() const { return ready_; }
  uint16_t version() const { return version_; }
  uint32_t functions() const { return functions_; }
  uint32_t notifications() const { return notifications_; }
  bool notify_enabled() const { return notify_enabled_; }
  uint8_t notify_code() const { return notify_code_; }
  bool lid_not_via_int10() const { return lid_not_via_int10_; }

  [[nodiscard]] AcpiStatus bios_requests(AtifBiosRequests* out);
  [[nodiscard]] AcpiStatus select_active_displays(uint16_t selected, uint16_t connected, uint16_t* now_selected);
  [[nodiscard]] AcpiStatus lid_state(bool* closed);
  [[nodiscard]] AcpiStatus get_tv_standard(TvStandard* out);
  [[nodiscard]] AcpiStatus set_tv_standard(TvStandard standard);
  [[nodiscard]] AcpiStatus get_panel_expansion(PanelExpansion* out);
  [[nodiscard]] AcpiStatus set_panel_expansion(PanelExpansion mode);
  [[nodiscard]] AcpiStatus temperature_change(uint16_t graphics_device, uint16_t celsius);
  // The lists: up to out.size() entries; `*count` the number the firmware listed.
  [[nodiscard]] AcpiStatus graphics_device_types(ArrayView<AtifGraphicsDevice> out, uint32_t* count);
  [[nodiscard]] AcpiStatus external_gpus(ArrayView<AtifExternalGpu> out, uint32_t* count);

  // 2.1 step 2: an ACPI video-class event of `type`. True: it was ours and handled (consumed, it does not reach user space).
  // `px_dgpu_keeps_displays`: a PowerXpress system whose discrete GPU must stay powered for its displays.
  [[nodiscard]] bool handle_video_event(uint32_t type, bool px_dgpu_keeps_displays, IAmdRadeonAtifActions& actions);

 private:
  [[nodiscard]] AcpiStatus call(uint32_t function, uint32_t needed_bit, ConstByteView in, ByteView out, uint64_t* got);
  [[nodiscard]] AcpiStatus get_byte(uint32_t function, uint32_t bit, uint8_t* out);
  [[nodiscard]] AcpiStatus set_byte(uint32_t function, uint32_t bit, uint8_t value);

  IAmdRadeonAcpi& acpi_;
  bool ready_ = false;
  uint16_t version_ = 0;
  uint32_t functions_ = 0, notifications_ = 0;
  bool notify_enabled_ = false, lid_not_via_int10_ = false;
  uint8_t notify_code_ = 0;
};

// --- ATCS.

namespace atcs {
inline constexpr uint32_t kVerifyInterface = 0x00, kGetExternalState = 0x01, kPciePerformanceRequest = 0x02,
                          kPcieDeviceReadyNotification = 0x03, kSetPcieBusWidth = 0x04;
inline constexpr uint32_t kFnExternalState = 1u << 0, kFnPerformanceRequest = 1u << 1, kFnDeviceReady = 1u << 2, kFnBusWidth = 1u << 3;
inline constexpr uint32_t kDocked = 1u << 0;
inline constexpr uint16_t kAdvertiseCapabilities = 1u << 0, kWaitForCompletion = 1u << 1, kValidFlags = 0x3;
inline constexpr uint8_t kRequestLinkSpeed = 1;
inline constexpr uint8_t kReturnRefused = 1, kReturnComplete = 2, kReturnPending = 3;
inline constexpr uint32_t kPerformanceTries = 3;
inline constexpr uint64_t kPendingDelayUs = 10;
}  // namespace atcs

enum class PciePerformance : uint8_t { Remove = 0, ForceLowPower = 1, Gen1 = 2, Gen2 = 3, Gen3 = 4 };
// The client id of a PCI function: bits 2:0 function, 7:3 device, 15:8 bus.
uint16_t atcs_client_id(uint8_t bus, uint8_t device, uint8_t function);

class AmdRadeonAtcs {
 public:
  AmdRadeonAtcs(IAmdRadeonAcpi& acpi, driver::ITimeSource& time) : acpi_(acpi), time_(time) {}
  [[nodiscard]] AcpiStatus init();
  bool ready() const { return ready_; }
  uint16_t version() const { return version_; }
  uint32_t functions() const { return functions_; }

  [[nodiscard]] AcpiStatus external_state(bool* docked);
  // The link-speed request (2.2): always "wait for completion", "advertise capabilities" when asked. Up to three calls while pending,
  // 10 us apart; still pending after the third is success.
  [[nodiscard]] AcpiStatus performance_request(uint16_t client, PciePerformance request, bool advertise, uint32_t* calls = nullptr);
  [[nodiscard]] AcpiStatus device_ready();
  [[nodiscard]] AcpiStatus set_bus_width(uint16_t client, uint8_t lanes, uint8_t* granted);

 private:
  IAmdRadeonAcpi& acpi_;
  driver::ITimeSource& time_;
  bool ready_ = false;
  uint16_t version_ = 0;
  uint32_t functions_ = 0;
};

// --- ATPX.

namespace atpx {
inline constexpr uint32_t kVerifyInterface = 0x00, kGetPxParameters = 0x01, kPowerControl = 0x02, kDisplayMuxControl = 0x03,
                          kI2cMuxControl = 0x04, kSwitchStart = 0x05, kSwitchEnd = 0x06, kGetDisplayConnectorsMapping = 0x08,
                          kGetDisplayDetectionPorts = 0x09;
inline constexpr uint32_t kFnPxParameters = 1u << 0, kFnPowerControl = 1u << 1, kFnDisplayMux = 1u << 2, kFnI2cMux = 1u << 3,
                          kFnSwitchStart = 1u << 4, kFnSwitchEnd = 1u << 5, kFnConnectorsMapping = 1u << 7, kFnDetectionPorts = 1u << 8;
// PX parameter flags.
inline constexpr uint32_t kLvdsI2cShared = 1u << 0, kCrt1I2cShared = 1u << 1, kDvi1I2cShared = 1u << 2, kCrt1RgbMuxed = 1u << 3,
                          kTvMuxed = 1u << 4, kDfpMuxed = 1u << 5, kSeparateI2cMux = 1u << 6, kDynamicPx = 1u << 7,
                          kAcfNotSupported = 1u << 8, kFixedNotSupported = 1u << 9, kDynamicDgpuPowerOff = 1u << 10,
                          kDgpuPowerForDisplays = 1u << 11, kDgpuDrivesDisplays = 1u << 12, kMsHybrid = 1u << 14;
inline constexpr uint64_t kPowerOffWaitUs = 200'000;
inline constexpr uint8_t kMaxHpd = 6, kMaxDdc = 8;
inline constexpr uint8_t kMapOutput = 1u << 0, kMapHpd = 1u << 1, kMapI2cByAdapter = 1u << 2;
}  // namespace atpx

enum class PxGpu : uint16_t { Integrated = 0, Discrete = 1 };

struct AtpxConnector {
  uint8_t flags = 0, display_bit = 0, adapter = 0;
  uint16_t acpi_id = 0;
};
struct AtpxDetectionPort {
  uint8_t display_bit = 0, hpd = 0, ddc = 0;
};

class AmdRadeonAtpx {
 public:
  AmdRadeonAtpx(IAmdRadeonAcpi& acpi, driver::ITimeSource& time) : acpi_(acpi), time_(time) {}
  // VERIFY_INTERFACE, GET_PX_PARAMETERS (when supported) and the correction of the function vector from the flags.
  // `bridge_d3_capable`: the PCIe bridge above the discrete GPU can put it in D3 by itself (MS hybrid systems then do not use
  // POWER_CONTROL).
  [[nodiscard]] AcpiStatus init(bool bridge_d3_capable);
  bool ready() const { return ready_; }
  uint16_t version() const { return version_; }
  uint32_t functions() const { return functions_; }   // corrected
  uint32_t flags() const { return flags_; }           // the valid PX parameter flags
  bool uses_power_control() const { return (functions_ & atpx::kFnPowerControl) != 0; }

  // POWER_CONTROL of the discrete GPU; off waits 200 ms after the call. A request for the integrated GPU is ignored (Ok, no call).
  [[nodiscard]] AcpiStatus set_power(PxGpu gpu, bool on);
  [[nodiscard]] AcpiStatus display_mux(PxGpu target);
  [[nodiscard]] AcpiStatus i2c_mux(PxGpu target);
  [[nodiscard]] AcpiStatus switch_start(PxGpu target);
  [[nodiscard]] AcpiStatus switch_end(PxGpu target);
  // The switch sequence: start notification, display mux, I2C mux, end notification; steps whose function is absent are skipped.
  [[nodiscard]] AcpiStatus switch_to(PxGpu target);
  [[nodiscard]] AcpiStatus connectors(ArrayView<AtpxConnector> out, uint32_t* count);
  [[nodiscard]] AcpiStatus detection_ports(ArrayView<AtpxDetectionPort> out, uint32_t* count);

 private:
  [[nodiscard]] AcpiStatus word_call(uint32_t function, uint32_t bit, uint16_t value);

  IAmdRadeonAcpi& acpi_;
  driver::ITimeSource& time_;
  bool ready_ = false;
  uint16_t version_ = 0;
  uint32_t functions_ = 0, flags_ = 0;
};

// --- ATRM.

namespace atrm {
inline constexpr uint32_t kPieceBytes = 4096;
inline constexpr uint64_t kMaxBytes = 256 * 1024;
}  // namespace atrm
// 2.4: reads the discrete GPU's ROM into `out` (cleared first). False: the method failed before anything was read, memory ran out, or
// the image does not start with 0x55 0xaa (out is cleared then).
[[nodiscard]] bool atrm_read(IAmdRadeonAcpi& acpi, ByteBuffer& out);

}  // namespace hardware::amd_radeon
