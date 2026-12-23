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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAcpi.hpp"

namespace hardware::amd_radeon {

namespace {

constexpr uint64_t kListBytes = 1024;   // the count-and-entry lists

// A returned structure: its bytes as far as both the firmware's size field and the copy reach. A field past them is absent.
class Fields {
 public:
  // `sized`: the structure starts with its 16-bit size; otherwise (the lists) every returned byte counts.
  Fields(ConstByteView bytes, uint64_t returned, bool sized) {
    const uint64_t got = returned < bytes.size() ? returned : bytes.size();
    view_ = bytes.first(got);
    limit_ = got;
    if (sized) {
      uint16_t size = 0;
      limit_ = u16_at(0, &size) && size < got ? size : (got < 2 ? 0 : got);
    }
  }
  uint64_t limit() const { return limit_; }
  [[nodiscard]] bool u8(uint64_t offset, uint8_t* out) const {
    if (offset >= limit_) return false;
    *out = view_[offset];
    return true;
  }
  [[nodiscard]] bool u16(uint64_t offset, uint16_t* out) const { return offset <= limit_ && limit_ - offset >= 2 && u16_at(offset, out); }
  [[nodiscard]] bool u32(uint64_t offset, uint32_t* out) const {
    if (offset > limit_ || limit_ - offset < 4) return false;
    *out = uint32_t{view_[offset]} | uint32_t{view_[offset + 1]} << 8 | uint32_t{view_[offset + 2]} << 16 | uint32_t{view_[offset + 3]} << 24;
    return true;
  }

 private:
  [[nodiscard]] bool u16_at(uint64_t offset, uint16_t* out) const {
    if (offset > view_.size() || view_.size() - offset < 2) return false;
    *out = static_cast<uint16_t>(view_[offset] | view_[offset + 1] << 8);
    return true;
  }
  ConstByteView view_;
  uint64_t limit_ = 0;
};

// The little-endian input structures: a size word, then the fields.
struct Input {
  uint8_t bytes[16] = {};
  uint32_t length = 2;
  void u8(uint8_t v) { bytes[length++] = v; }
  void u16(uint16_t v) {
    bytes[length++] = static_cast<uint8_t>(v);
    bytes[length++] = static_cast<uint8_t>(v >> 8);
  }
  ConstByteView view() {
    bytes[0] = static_cast<uint8_t>(length);
    bytes[1] = static_cast<uint8_t>(length >> 8);
    return ConstByteView(bytes, length);
  }
};

// A count-and-entry list (count word, entry-size word, entries). `parse(entry, index)` reads one entry; fields past the entry size are
// absent (0). Malformed: entries past the returned bytes, or a zero entry size with entries.
template <typename F>
AcpiStatus walk_list(ConstByteView bytes, uint64_t returned, uint32_t* count, F&& parse) {
  const Fields list(bytes, returned, false);
  uint16_t n = 0, entry = 0;
  if (!list.u16(0, &n) || !list.u16(2, &entry)) [[unlikely]] return AcpiStatus::Malformed;
  *count = n;
  if (n != 0 && entry == 0) [[unlikely]] return AcpiStatus::Malformed;
  if (uint64_t{n} * entry > list.limit() - 4) [[unlikely]] return AcpiStatus::Malformed;
  for (uint32_t i = 0; i < n; ++i) {
    const uint64_t at = 4 + uint64_t{i} * entry;
    const Fields one(bytes.subview(at, entry), entry, false);
    const AcpiStatus status = parse(one, i);
    if (status != AcpiStatus::Ok) [[unlikely]] return status;
  }
  return AcpiStatus::Ok;
}

// VERIFY_INTERFACE: size, version, (ATIF: notifications), functions.
AcpiStatus verify(IAmdRadeonAcpi& acpi, AcpiMethod method, bool with_notifications, uint16_t* version, uint32_t* notifications,
                  uint32_t* functions) {
  uint8_t out[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi.evaluate(method, 0, ConstByteView(), ByteView(out, sizeof(out)), &got)) [[unlikely]] return AcpiStatus::NoMethod;
  const Fields f(ConstByteView(out, sizeof(out)), got, true);
  const uint64_t functions_at = with_notifications ? 8 : 4;
  if (!f.u16(2, version) || !f.u32(functions_at, functions)) [[unlikely]] return AcpiStatus::Malformed;
  if (with_notifications && !f.u32(4, notifications)) [[unlikely]] return AcpiStatus::Malformed;
  return AcpiStatus::Ok;
}

}  // namespace

const char* acpi_status_name(AcpiStatus status) {
  switch (status) {
    case AcpiStatus::Ok: return "ok";
    case AcpiStatus::NoMethod: return "no method";
    case AcpiStatus::Unsupported: return "function not supported";
    case AcpiStatus::Malformed: return "malformed output";
    case AcpiStatus::Refused: return "refused";
    case AcpiStatus::NotReady: return "not initialised";
  }
  return "?";
}

bool tv_standard_valid(uint8_t value) { return value <= 6 || value == 9; }
bool panel_expansion_valid(uint8_t value) { return value <= 2; }

// --- ATIF.

AcpiStatus AmdRadeonAtif::call(uint32_t function, uint32_t needed_bit, ConstByteView in, ByteView out, uint64_t* got) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & needed_bit) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  if (!acpi_.evaluate(AcpiMethod::Atif, function, in, out, got)) [[unlikely]] return AcpiStatus::NoMethod;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::init(bool avivo, bool has_video_bios) {
  ready_ = false;
  notify_enabled_ = false;
  notify_code_ = 0;
  if (!avivo || !has_video_bios) return AcpiStatus::Unsupported;
  const AcpiStatus verified = verify(acpi_, AcpiMethod::Atif, true, &version_, &notifications_, &functions_);
  if (verified != AcpiStatus::Ok) [[unlikely]] return verified;
  ready_ = true;
  // Firmware that offers BIOS requests but forgets to advertise GET_SYSTEM_PARAMETERS exists: ask anyway.
  if ((functions_ & atif::kFnSystemBiosRequests) != 0) functions_ |= atif::kFnSystemParameters;
  if ((functions_ & atif::kFnSystemParameters) == 0) return AcpiStatus::Ok;
  uint8_t out[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atif, atif::kGetSystemParameters, ConstByteView(), ByteView(out, sizeof(out)), &got)) [[unlikely]] {
    return AcpiStatus::Ok;   // ATIF stays usable; notifications stay off
  }
  const Fields f(ConstByteView(out, sizeof(out)), got, true);
  uint32_t valid = 0, flags = 0;
  if (f.limit() < 10 || !f.u32(2, &valid) || !f.u32(6, &flags)) [[unlikely]] return AcpiStatus::Ok;
  flags &= valid;
  lid_not_via_int10_ = (flags & atif::kLidNotViaInt10) != 0;
  switch (flags & atif::kNotifyMask) {
    case atif::kNotifyNone: break;
    case atif::kNotify81:
      notify_enabled_ = true;
      notify_code_ = atif::kDefaultNotifyCode;
      break;
    case atif::kNotifyCode: {
      uint8_t code = 0;
      if (f.u8(10, &code)) {
        notify_enabled_ = true;
        notify_code_ = code;
      }
      break;
    }
    default: break;   // 3 is not defined: no notifications
  }
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::bios_requests(AtifBiosRequests* out) {
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  const AcpiStatus called = call(atif::kGetSystemBiosRequests, atif::kFnSystemBiosRequests, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got);
  if (called != AcpiStatus::Ok) [[unlikely]] return called;
  const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
  AtifBiosRequests r;
  if (!f.u32(2, &r.pending)) [[unlikely]] return AcpiStatus::Malformed;
  (void)f.u8(6, &r.panel_expansion);
  (void)f.u8(7, &r.thermal_gfx);
  (void)f.u8(8, &r.thermal_state);
  (void)f.u8(9, &r.forced_power_gfx);
  (void)f.u8(10, &r.forced_power_state);
  (void)f.u8(11, &r.power_source);
  r.has_backlight = f.u8(12, &r.backlight);
  *out = r;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::select_active_displays(uint16_t selected, uint16_t connected, uint16_t* now_selected) {
  Input in;
  in.u16(selected);
  in.u16(connected);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  const AcpiStatus called = call(atif::kSelectActiveDisplays, atif::kFnSelectActiveDisplays, in.view(), ByteView(bytes, sizeof(bytes)), &got);
  if (called != AcpiStatus::Ok) [[unlikely]] return called;
  const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
  if (!f.u16(2, now_selected)) [[unlikely]] return AcpiStatus::Malformed;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::get_byte(uint32_t function, uint32_t bit, uint8_t* out) {
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  const AcpiStatus called = call(function, bit, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got);
  if (called != AcpiStatus::Ok) [[unlikely]] return called;
  const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
  if (!f.u8(2, out)) [[unlikely]] return AcpiStatus::Malformed;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::set_byte(uint32_t function, uint32_t bit, uint8_t value) {
  Input in;
  in.u8(value);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  return call(function, bit, in.view(), ByteView(bytes, sizeof(bytes)), &got);
}

AcpiStatus AmdRadeonAtif::lid_state(bool* closed) {
  uint8_t value = 0;
  const AcpiStatus status = get_byte(atif::kGetLidState, atif::kFnLidState, &value);
  if (status != AcpiStatus::Ok) [[unlikely]] return status;
  if (value > 1) [[unlikely]] return AcpiStatus::Malformed;
  *closed = value == 1;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::get_tv_standard(TvStandard* out) {
  uint8_t value = 0;
  const AcpiStatus status = get_byte(atif::kGetTvStandard, atif::kFnGetTvStandard, &value);
  if (status != AcpiStatus::Ok) [[unlikely]] return status;
  if (!tv_standard_valid(value)) [[unlikely]] return AcpiStatus::Malformed;
  *out = static_cast<TvStandard>(value);
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::set_tv_standard(TvStandard standard) {
  if (!tv_standard_valid(static_cast<uint8_t>(standard))) [[unlikely]] return AcpiStatus::Malformed;
  return set_byte(atif::kSetTvStandard, atif::kFnSetTvStandard, static_cast<uint8_t>(standard));
}

AcpiStatus AmdRadeonAtif::get_panel_expansion(PanelExpansion* out) {
  uint8_t value = 0;
  const AcpiStatus status = get_byte(atif::kGetPanelExpansionMode, atif::kFnGetPanelExpansionMode, &value);
  if (status != AcpiStatus::Ok) [[unlikely]] return status;
  if (!panel_expansion_valid(value)) [[unlikely]] return AcpiStatus::Malformed;
  *out = static_cast<PanelExpansion>(value);
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtif::set_panel_expansion(PanelExpansion mode) {
  if (!panel_expansion_valid(static_cast<uint8_t>(mode))) [[unlikely]] return AcpiStatus::Malformed;
  return set_byte(atif::kSetPanelExpansionMode, atif::kFnSetPanelExpansionMode, static_cast<uint8_t>(mode));
}

AcpiStatus AmdRadeonAtif::temperature_change(uint16_t graphics_device, uint16_t celsius) {
  Input in;
  in.u16(graphics_device);
  in.u16(celsius);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  return call(atif::kTemperatureChangeNotification, atif::kFnTemperatureChange, in.view(), ByteView(bytes, sizeof(bytes)), &got);
}

AcpiStatus AmdRadeonAtif::graphics_device_types(ArrayView<AtifGraphicsDevice> out, uint32_t* count) {
  uint8_t bytes[kListBytes];
  uint64_t got = 0;
  const AcpiStatus called = call(atif::kGetGraphicsDeviceTypes, atif::kFnGraphicsDeviceTypes, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got);
  if (called != AcpiStatus::Ok) [[unlikely]] return called;
  return walk_list(ConstByteView(bytes, sizeof(bytes)), got, count, [&](const Fields& e, uint32_t i) {
    if (i >= out.size()) return AcpiStatus::Ok;
    AtifGraphicsDevice d;
    (void)e.u32(0, &d.flags);
    (void)e.u16(4, &d.bus);
    (void)e.u16(6, &d.device);
    out[i] = d;
    return AcpiStatus::Ok;
  });
}

AcpiStatus AmdRadeonAtif::external_gpus(ArrayView<AtifExternalGpu> out, uint32_t* count) {
  uint8_t bytes[kListBytes];
  uint64_t got = 0;
  const AcpiStatus called = call(atif::kGetExternalGpuInformation, atif::kFnExternalGpuInformation, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got);
  if (called != AcpiStatus::Ok) [[unlikely]] return called;
  return walk_list(ConstByteView(bytes, sizeof(bytes)), got, count, [&](const Fields& e, uint32_t i) {
    if (i >= out.size()) return AcpiStatus::Ok;
    AtifExternalGpu g;
    (void)e.u16(0, &g.flags);
    (void)e.u16(2, &g.bus);
    out[i] = g;
    return AcpiStatus::Ok;
  });
}

bool AmdRadeonAtif::handle_video_event(uint32_t type, bool px_dgpu_keeps_displays, IAmdRadeonAtifActions& actions) {
  if (!ready_ || !notify_enabled_ || type != notify_code_) return false;   // not ours
  AtifBiosRequests requests;
  if (bios_requests(&requests) != AcpiStatus::Ok || requests.pending == 0) return false;
  if ((requests.pending & atif::kPanelBrightness) != 0 && requests.has_backlight) actions.set_backlight(requests.backlight);
  if ((requests.pending & atif::kDgpuDisplayEvent) != 0 && px_dgpu_keeps_displays) actions.dgpu_display_event();
  return true;
}

// --- ATCS.

uint16_t atcs_client_id(uint8_t bus, uint8_t device, uint8_t function) {
  return static_cast<uint16_t>(uint16_t{bus} << 8 | (device & 0x1f) << 3 | (function & 0x7));
}

AcpiStatus AmdRadeonAtcs::init() {
  ready_ = false;
  uint32_t unused = 0;
  const AcpiStatus verified = verify(acpi_, AcpiMethod::Atcs, false, &version_, &unused, &functions_);
  ready_ = verified == AcpiStatus::Ok;
  return verified;
}

AcpiStatus AmdRadeonAtcs::external_state(bool* docked) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atcs::kFnExternalState) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atcs, atcs::kGetExternalState, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
  uint32_t valid = 0, flags = 0;
  if (!f.u32(2, &valid) || !f.u32(6, &flags)) [[unlikely]] return AcpiStatus::Malformed;
  *docked = (flags & valid & atcs::kDocked) != 0;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtcs::performance_request(uint16_t client, PciePerformance request, bool advertise, uint32_t* calls) {
  if (calls != nullptr) *calls = 0;
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atcs::kFnPerformanceRequest) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  Input in;
  in.u16(client);
  in.u16(atcs::kValidFlags);
  in.u16(static_cast<uint16_t>(atcs::kWaitForCompletion | (advertise ? atcs::kAdvertiseCapabilities : 0)));
  in.u8(atcs::kRequestLinkSpeed);
  in.u8(static_cast<uint8_t>(request));
  const ConstByteView input = in.view();
  for (uint32_t attempt = 0; attempt < atcs::kPerformanceTries; ++attempt) {
    uint8_t bytes[kAcpiOutputBytes];
    uint64_t got = 0;
    if (calls != nullptr) ++*calls;
    if (!acpi_.evaluate(AcpiMethod::Atcs, atcs::kPciePerformanceRequest, input, ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
      return AcpiStatus::NoMethod;
    }
    const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
    uint8_t result = 0;
    if (f.limit() < 3 || !f.u8(2, &result)) [[unlikely]] return AcpiStatus::Malformed;
    switch (result) {
      case atcs::kReturnComplete: return AcpiStatus::Ok;
      case atcs::kReturnPending: time_.delay_us(atcs::kPendingDelayUs); break;
      default: return AcpiStatus::Refused;   // refused, or a value the interface does not define
    }
  }
  return AcpiStatus::Ok;   // still pending after the last call: the platform goes on by itself
}

AcpiStatus AmdRadeonAtcs::device_ready() {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atcs::kFnDeviceReady) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atcs, atcs::kPcieDeviceReadyNotification, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtcs::set_bus_width(uint16_t client, uint8_t lanes, uint8_t* granted) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atcs::kFnBusWidth) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  Input in;
  in.u16(client);
  in.u8(lanes);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atcs, atcs::kSetPcieBusWidth, in.view(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
  if (!f.u8(2, granted)) [[unlikely]] return AcpiStatus::Malformed;
  return AcpiStatus::Ok;
}

// --- ATPX.

AcpiStatus AmdRadeonAtpx::init(bool bridge_d3_capable) {
  ready_ = false;
  flags_ = 0;
  uint32_t unused = 0;
  const AcpiStatus verified = verify(acpi_, AcpiMethod::Atpx, false, &version_, &unused, &functions_);
  if (verified != AcpiStatus::Ok) [[unlikely]] return verified;
  if ((functions_ & atpx::kFnPxParameters) != 0) {
    uint8_t bytes[kAcpiOutputBytes];
    uint64_t got = 0;
    if (!acpi_.evaluate(AcpiMethod::Atpx, atpx::kGetPxParameters, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
      return AcpiStatus::NoMethod;
    }
    const Fields f(ConstByteView(bytes, sizeof(bytes)), got, true);
    uint32_t valid = 0, flags = 0;
    if (f.limit() < 10 || !f.u32(2, &valid) || !f.u32(6, &flags)) [[unlikely]] return AcpiStatus::Malformed;
    flags_ = flags & valid;
  }
  // The firmware's vector corrected from the flags.
  if ((flags_ & atpx::kSeparateI2cMux) != 0) functions_ |= atpx::kFnI2cMux | atpx::kFnDisplayMux;
  if ((flags_ & (atpx::kCrt1RgbMuxed | atpx::kTvMuxed | atpx::kDfpMuxed)) != 0) functions_ |= atpx::kFnDisplayMux;
  if ((flags_ & (atpx::kDynamicPx | atpx::kDynamicDgpuPowerOff)) != 0) functions_ |= atpx::kFnPowerControl;
  if ((flags_ & atpx::kMsHybrid) != 0) {
    // Windows 8 style hybrid graphics: the bridge's own power management turns the GPU off when it can.
    functions_ = bridge_d3_capable ? functions_ & ~atpx::kFnPowerControl : functions_ | atpx::kFnPowerControl;
  }
  ready_ = true;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtpx::set_power(PxGpu gpu, bool on) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if (gpu == PxGpu::Integrated) return AcpiStatus::Ok;   // the integrated GPU's power is not ATPX's
  if ((functions_ & atpx::kFnPowerControl) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  Input in;
  in.u8(on ? 1 : 0);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atpx, atpx::kPowerControl, in.view(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  if (!on) time_.delay_us(atpx::kPowerOffWaitUs);
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtpx::word_call(uint32_t function, uint32_t bit, uint16_t value) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & bit) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  Input in;
  in.u16(value);
  uint8_t bytes[kAcpiOutputBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atpx, function, in.view(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] return AcpiStatus::NoMethod;
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtpx::display_mux(PxGpu target) { return word_call(atpx::kDisplayMuxControl, atpx::kFnDisplayMux, static_cast<uint16_t>(target)); }
AcpiStatus AmdRadeonAtpx::i2c_mux(PxGpu target) { return word_call(atpx::kI2cMuxControl, atpx::kFnI2cMux, static_cast<uint16_t>(target)); }
AcpiStatus AmdRadeonAtpx::switch_start(PxGpu target) { return word_call(atpx::kSwitchStart, atpx::kFnSwitchStart, static_cast<uint16_t>(target)); }
AcpiStatus AmdRadeonAtpx::switch_end(PxGpu target) { return word_call(atpx::kSwitchEnd, atpx::kFnSwitchEnd, static_cast<uint16_t>(target)); }

AcpiStatus AmdRadeonAtpx::switch_to(PxGpu target) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  const struct {
    uint32_t function, bit;
  } steps[] = {{atpx::kSwitchStart, atpx::kFnSwitchStart}, {atpx::kDisplayMuxControl, atpx::kFnDisplayMux},
               {atpx::kI2cMuxControl, atpx::kFnI2cMux}, {atpx::kSwitchEnd, atpx::kFnSwitchEnd}};
  for (const auto& step : steps) {
    if ((functions_ & step.bit) == 0) continue;   // the platform has no such step
    const AcpiStatus status = word_call(step.function, step.bit, static_cast<uint16_t>(target));
    if (status != AcpiStatus::Ok) [[unlikely]] return status;
  }
  return AcpiStatus::Ok;
}

AcpiStatus AmdRadeonAtpx::connectors(ArrayView<AtpxConnector> out, uint32_t* count) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atpx::kFnConnectorsMapping) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  uint8_t bytes[kListBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atpx, atpx::kGetDisplayConnectorsMapping, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  return walk_list(ConstByteView(bytes, sizeof(bytes)), got, count, [&](const Fields& e, uint32_t i) {
    if (i >= out.size()) return AcpiStatus::Ok;
    AtpxConnector c;
    (void)e.u8(0, &c.flags);
    (void)e.u8(1, &c.display_bit);
    (void)e.u8(2, &c.adapter);
    (void)e.u16(3, &c.acpi_id);
    out[i] = c;
    return AcpiStatus::Ok;
  });
}

AcpiStatus AmdRadeonAtpx::detection_ports(ArrayView<AtpxDetectionPort> out, uint32_t* count) {
  if (!ready_) [[unlikely]] return AcpiStatus::NotReady;
  if ((functions_ & atpx::kFnDetectionPorts) == 0) [[unlikely]] return AcpiStatus::Unsupported;
  uint8_t bytes[kListBytes];
  uint64_t got = 0;
  if (!acpi_.evaluate(AcpiMethod::Atpx, atpx::kGetDisplayDetectionPorts, ConstByteView(), ByteView(bytes, sizeof(bytes)), &got)) [[unlikely]] {
    return AcpiStatus::NoMethod;
  }
  return walk_list(ConstByteView(bytes, sizeof(bytes)), got, count, [&](const Fields& e, uint32_t i) {
    AtpxDetectionPort p;
    (void)e.u8(0, &p.display_bit);
    (void)e.u8(1, &p.hpd);
    (void)e.u8(2, &p.ddc);
    if (p.hpd > atpx::kMaxHpd || p.ddc > atpx::kMaxDdc) [[unlikely]] return AcpiStatus::Malformed;
    if (i < out.size()) out[i] = p;
    return AcpiStatus::Ok;
  });
}

// --- ATRM.

bool atrm_read(IAmdRadeonAcpi& acpi, ByteBuffer& out) {
  out.clear();
  if (!out.reserve_more(atrm::kMaxBytes)) [[unlikely]] return false;
  for (uint64_t offset = 0; offset < atrm::kMaxBytes; offset += atrm::kPieceBytes) {
    if (!out.append_unwritten(atrm::kPieceBytes)) [[unlikely]] {
      out.clear();
      return false;
    }
    uint64_t got = 0;
    const bool called = acpi.atrm(static_cast<uint32_t>(offset), atrm::kPieceBytes, out.writable_view().subview(offset, atrm::kPieceBytes), &got);
    const uint64_t piece = !called ? 0 : got < atrm::kPieceBytes ? got : atrm::kPieceBytes;
    out.truncate(offset + piece);
    if (piece < atrm::kPieceBytes) break;
  }
  const ConstByteView image = out.view();
  if (image.size() < 2 || image[0] != 0x55 || image[1] != 0xaa) [[unlikely]] {
    out.clear();
    return false;
  }
  return true;
}

}  // namespace hardware::amd_radeon
