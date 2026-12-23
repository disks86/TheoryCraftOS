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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFkmsOutputs.hpp"

namespace hardware::vc4_display {

namespace {

constexpr DisplayMode kFkmsTvModes[2] = {
    {13500, 720, 734, 798, 858, 480, 486, 492, 525, true, false, false, false},
    {13500, 720, 732, 796, 864, 576, 581, 586, 625, true, false, false, false},
};
constexpr uint32_t kEdidExtensionCount = 126;

bool is_tv(uint8_t id) {
  return id == static_cast<uint8_t>(FkmsDisplay::Composite) || id == static_cast<uint8_t>(FkmsDisplay::ForcedTv) ||
         id == static_cast<uint8_t>(FkmsDisplay::ForcedTv2);
}

}  // namespace

FkmsStatus FkmsOutputs::start() {
  const FkmsStatus status = kms_.start();
  if (status != FkmsStatus::Ok) [[unlikely]] return status;
  count_ = kms_.display_count() < kFkmsMaxDisplays ? kms_.display_count() : kFkmsMaxDisplays;
  uint32_t hdmi = 0, tv = 0, lcd = 0, other = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const Optional<uint8_t> id = kms_.display_id(i);
    ids_[i] = id ? *id : static_cast<uint8_t>(i);
    FixedString<16>& name = names_[i];
    name.clear();
    switch (static_cast<FkmsDisplay>(ids_[i])) {
      case FkmsDisplay::Hdmi0:
      case FkmsDisplay::Hdmi1:
        (void)name.assign("HDMI-A-");
        (void)name.append_uint(++hdmi);
        break;
      case FkmsDisplay::Composite:
      case FkmsDisplay::ForcedTv:
      case FkmsDisplay::ForcedTv2:
        (void)name.assign("Composite-");
        (void)name.append_uint(++tv);
        break;
      case FkmsDisplay::MainLcd:
      case FkmsDisplay::AuxLcd:
      case FkmsDisplay::ForcedLcd:
        (void)name.assign("LCD-");
        (void)name.append_uint(++lcd);
        break;
      default:
        (void)name.assign("Display-");
        (void)name.append_uint(++other);
        break;
    }
  }
  return FkmsStatus::Ok;
}

void FkmsOutputs::stop() {
  if (!kms_.started()) return;
  disable_locked();
}

ConnectorType FkmsOutputs::output_type(uint32_t output) const {
  if (output >= count_) return ConnectorType::Unknown;
  const uint8_t id = ids_[output];
  if (id == static_cast<uint8_t>(FkmsDisplay::Hdmi0) || id == static_cast<uint8_t>(FkmsDisplay::Hdmi1)) return ConnectorType::Hdmi;
  if (is_tv(id)) return ConnectorType::Composite;
  if (id == static_cast<uint8_t>(FkmsDisplay::MainLcd) || id == static_cast<uint8_t>(FkmsDisplay::AuxLcd) || id == static_cast<uint8_t>(FkmsDisplay::ForcedLcd))
    return ConnectorType::Internal;
  return ConnectorType::Unknown;
}

// Section 6 mode setting step 1: the firmware's fixed mode, else the EDID the firmware reads.
bool FkmsOutputs::detect(uint32_t output) {
  if (output >= count_) [[unlikely]] return false;
  const uint8_t id = ids_[output];
  Optional<DisplayMode> fixed;
  has_fixed_[output] = false;
  edid_bytes_[output] = 0;
  if (kms_.fixed_mode(id, &fixed) == FkmsStatus::Ok && fixed) {
    fixed_[output] = *fixed;
    has_fixed_[output] = true;
    return true;
  }
  ByteView buffer(edid_[output], sizeof(edid_[output]));
  if (kms_.read_edid_block(id, 0, buffer.first(kEdidBlockBytes)) != FkmsStatus::Ok) return is_tv(id);   // a TV has no EDID and is always there
  edid_bytes_[output] = kEdidBlockBytes;
  if (edid_[output][kEdidExtensionCount] != 0 && kms_.read_edid_block(id, 1, buffer.subview(kEdidBlockBytes, kEdidBlockBytes)) == FkmsStatus::Ok)
    edid_bytes_[output] = 2 * kEdidBlockBytes;
  return true;
}

ConstByteView FkmsOutputs::edid(uint32_t output) const {
  if (output >= count_) return ConstByteView();
  return ConstByteView(edid_[output], edid_bytes_[output]);
}

ArrayView<const DisplayMode> FkmsOutputs::fallback_modes(uint32_t output) const {
  if (output >= count_) return ArrayView<const DisplayMode>();
  if (has_fixed_[output]) return ArrayView<const DisplayMode>(&fixed_[output], 1);
  if (is_tv(ids_[output])) return ArrayView<const DisplayMode>(kFkmsTvModes, 2);
  return hdmi_fallback_modes();
}

bool FkmsOutputs::check_mode(uint32_t output, DisplayMode& mode) const {
  return output < count_ && kms_.check_mode(ids_[output], mode) == FkmsStatus::Ok;
}

Optional<uint64_t> FkmsOutputs::scanout_address(uint64_t physical, uint64_t bytes) const {
  if (bytes == 0 || physical > dma_.bytes || bytes > dma_.bytes - physical) [[unlikely]] return {};
  const uint64_t bus = dma_.bus_offset + physical;
  if (bus > 0xffffffffull - (bytes - 1)) [[unlikely]] return {};   // SET_PLANE carries 32-bit addresses
  return bus;
}

bool FkmsOutputs::refuse(const char* what, FkmsStatus status) {
  error_.clear();
  (void)error_.append(what);
  (void)error_.append(": ");
  (void)error_.append(fkms_status_name(status));
  return false;
}

bool FkmsOutputs::apply(ArrayView<const Scanout> scanouts) {
  if (!kms_.started()) [[unlikely]] return refuse("apply", FkmsStatus::NotStarted);
  uint32_t used = 0;
  for (const Scanout& s : scanouts) {
    if (s.output >= count_ || (used & (1u << s.output))) [[unlikely]] return refuse("apply", FkmsStatus::BadDisplay);
    used |= 1u << s.output;
    const FkmsStatus checked = kms_.check_mode(ids_[s.output], s.mode);
    if (checked != FkmsStatus::Ok) [[unlikely]] return refuse(names_[s.output].c_str(), checked);
  }
  disable_locked();
  for (const Scanout& s : scanouts) {
    const uint8_t id = ids_[s.output];
    FkmsModeOptions options;
    // A sink whose EDID lacks the HDMI vendor block is DVI (no infoframes, no audio); without an EDID HDMI is assumed.
    const ConstByteView sink = edid(s.output);
    options.dvi = output_type(s.output) == ConnectorType::Hdmi && !sink.empty() && !hdmi_sink_caps(sink).hdmi;
    FkmsStatus status = kms_.enable(id, s.mode, options);
    if (status == FkmsStatus::Ok) {
      on_[s.output] = true;
      status = kms_.set_plane(id, 0, &s.plane, 0);
    }
    if (status != FkmsStatus::Ok) [[unlikely]] {
      disable_locked();
      return refuse(names_[s.output].c_str(), status);
    }
  }
  error_.clear();
  return true;
}

void FkmsOutputs::disable_all() { disable_locked(); }

void FkmsOutputs::disable_locked() {
  for (uint32_t i = 0; i < count_; ++i) {
    if (!on_[i]) continue;
    (void)kms_.disable(ids_[i]);   // (runs to the end; a failure leaves nothing more to undo)
    on_[i] = false;
  }
}

bool FkmsOutputs::suspend() {
  disable_locked();
  return true;
}

}  // namespace hardware::vc4_display
