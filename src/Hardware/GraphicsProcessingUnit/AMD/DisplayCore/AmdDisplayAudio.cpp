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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayAudio.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

// The rows of one depth, ascending: a binary search for the exact clock.
[[nodiscard]] const AmdHdmiAcrRow* find_row(ArrayView<const AmdHdmiAcrRow> rows, uint32_t clock) {
  uint64_t low = 0, high = rows.size();
  while (low < high) {
    const uint64_t mid = low + (high - low) / 2;
    const uint32_t value = rows[mid].pixel_clock_10khz;
    if (value == clock) return &rows[mid];
    if (value < clock) low = mid + 1;
    else high = mid;
  }
  return nullptr;
}

[[nodiscard]] bool fits(const AmdHdmiAcrValues& v) {
  return (v.n32 | v.cts32 | v.n44 | v.cts44 | v.n48 | v.cts48) <= kAmdAcrFieldMax;
}

}  // namespace

AmdDisplayStatus amd_hdmi_acr_values(uint32_t pixel_clock_10khz, uint32_t bits_per_pixel, AmdHdmiAcrValues* out) {
  if (pixel_clock_10khz == 0) [[unlikely]] return S::BadArgument;
  const AmdHdmiAcrRow* row = nullptr;
  switch (bits_per_pixel) {
    case 24: row = find_row(ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable24, kAmdAcrTable24Count), pixel_clock_10khz); break;
    case 30: break;   // the document lists no 30 bpp table: the rule for unlisted clocks applies
    case 36: row = find_row(ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable36, kAmdAcrTable36Count), pixel_clock_10khz); break;
    case 48: row = find_row(ArrayView<const AmdHdmiAcrRow>(kAmdAcrTable48, kAmdAcrTable48Count), pixel_clock_10khz); break;
    default: return S::BadArgument;
  }
  if (row != nullptr) {
    *out = row->values;
    return S::Ok;
  }
  if (pixel_clock_10khz > kAmdAcrFieldMax / 10) [[unlikely]] return S::BadArgument;
  const uint32_t khz = pixel_clock_10khz * 10;
  AmdHdmiAcrValues v;
  v.n32 = kAmdAcrDefaultN32;
  v.n44 = kAmdAcrDefaultN44;
  v.n48 = kAmdAcrDefaultN48;
  v.cts32 = v.cts44 = v.cts48 = khz;
  *out = v;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayAudio::route_endpoint(uint32_t stream_encoder, uint32_t endpoint) {
  if (!registers_.has(R::AfmtAudioSrcControl, stream_encoder)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, endpoint)) [[unlikely]] return S::BadArgument;
  return amd_update_field(registers_, Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, stream_encoder, endpoint);
}

AmdDisplayStatus AmdDisplayAudio::program_hdmi_acr(uint32_t stream_encoder, const AmdHdmiAcrValues& v, bool hardware_cts) {
  const R regs[] = {R::HdmiAcr320, R::HdmiAcr321, R::HdmiAcr440, R::HdmiAcr441, R::HdmiAcr480, R::HdmiAcr481, R::HdmiAcrPacketControl};
  for (const R reg : regs) {
    if (!registers_.has(reg, stream_encoder)) [[unlikely]] return S::MissingRegister;
  }
  if (!fits(v)) [[unlikely]] return S::BadArgument;
  const AmdFieldValue values[] = {{Fd::HdmiAcr320_HdmiAcrCts32, v.cts32}, {Fd::HdmiAcr321_HdmiAcrN32, v.n32},
                                  {Fd::HdmiAcr440_HdmiAcrCts44, v.cts44}, {Fd::HdmiAcr441_HdmiAcrN44, v.n44},
                                  {Fd::HdmiAcr480_HdmiAcrCts48, v.cts48}, {Fd::HdmiAcr481_HdmiAcrN48, v.n48}};
  for (const AmdFieldValue& field : values) {
    const S status = amd_update_field(registers_, field.field, stream_encoder, field.value);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update(registers_, R::HdmiAcrPacketControl, stream_encoder,
                    {{Fd::HdmiAcrPacketControl_HdmiAcrAutoSend, 1}, {Fd::HdmiAcrPacketControl_HdmiAcrSource, hardware_cts ? 0u : 1u},
                     {Fd::HdmiAcrPacketControl_HdmiAcrAudioPriority, 0}});
}

AmdDisplayStatus AmdDisplayAudio::select_dto(uint32_t otg, AmdAudioDtoRoute route) {
  const bool dcn31 = amd_dcn_at_least_31(amd_dcn_group(identity_.version));
  switch (route) {
    case AmdAudioDtoRoute::Hdmi: case AmdAudioDtoRoute::DisplayPort: break;
    case AmdAudioDtoRoute::None: case AmdAudioDtoRoute::Dtbclk:
      if (!dcn31) [[unlikely]] return S::BadArgument;
      break;
    default: return S::BadArgument;
  }
  if (!registers_.has(R::DccgAudioDtoSource)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel, otg) ||
      !amd_fits(registers_, Fd::DccgAudioDtoSource_DccgAudioDtoSel, uint32_t(route))) [[unlikely]] {
    return registers_.has_field(Fd::DccgAudioDtoSource_DccgAudioDtoSel) ? S::BadArgument : S::MissingRegister;
  }
  return amd_update(registers_, R::DccgAudioDtoSource, 0,
                    {{Fd::DccgAudioDtoSource_DccgAudioDto0SourceSel, otg}, {Fd::DccgAudioDtoSource_DccgAudioDtoSel, uint32_t(route)}});
}

}  // namespace hardware::amd_display
