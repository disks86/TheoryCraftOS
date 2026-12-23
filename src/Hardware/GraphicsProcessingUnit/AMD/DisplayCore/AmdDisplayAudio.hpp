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

// The display side of audio (docs/Hardware/AMD/DisplayCore.md 12.11): the HDMI audio clock regeneration values (N and CTS for 32, 44.1
// and 48 kHz from the tables of DisplayCore.Tables.md section 6, generated into AmdDisplayAudioTables.cpp by generate_audio_tables.py,
// with the document's rule for clocks the tables do not list), their DIO registers with the ACR packet control, the routing of an
// Azalia endpoint to a stream encoder (AFMT_AUDIO_SRC_SELECT) and the audio DTO source selection (DCCG_AUDIO_DTO_SOURCE).
//
// Not here, because the document does not give them (docs/Hardware/Status/AMD/DisplayCore.md, open gaps): the audio DTO phase and
// module values, the layout of the sink's ELD in the AZALIA_F0_CODEC_PIN_CONTROL_* registers, and the HPO (DCN 3.0+ FRL / DP 2.x)
// audio of Sequences.md, which belongs to 12.13. No state; one caller per stream encoder at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

struct AmdHdmiAcrValues {
  uint32_t n32 = 0, cts32 = 0, n44 = 0, cts44 = 0, n48 = 0, cts48 = 0;
};
struct AmdHdmiAcrRow {
  uint32_t pixel_clock_10khz;
  AmdHdmiAcrValues values;
};
// Generated (AmdDisplayAudioTables.cpp): audio_clock_info_table (24 bpp), _36bpc and _48bpc, ascending pixel clocks.
extern const AmdHdmiAcrRow kAmdAcrTable24[];
extern const uint32_t kAmdAcrTable24Count;
extern const AmdHdmiAcrRow kAmdAcrTable36[];
extern const uint32_t kAmdAcrTable36Count;
extern const AmdHdmiAcrRow kAmdAcrTable48[];
extern const uint32_t kAmdAcrTable48Count;

inline constexpr uint32_t kAmdAcrFieldMax = (1u << 20) - 1;   // HDMI_ACR_N_* [19:0], HDMI_ACR_CTS_* [31:12]
// The N of the document's rule for a clock that is not in the table.
inline constexpr uint32_t kAmdAcrDefaultN32 = 4096, kAmdAcrDefaultN44 = 6272, kAmdAcrDefaultN48 = 6144;

// N and CTS for a pixel clock (10 kHz units) and colour depth (24, 30, 36 or 48 bits per pixel). The table of the depth when it
// lists the clock (30 bpp has none), else N = 4096/6272/6144 and CTS = the pixel clock in kHz. BadArgument for another depth, a clock
// of 0, or a CTS beyond the 20-bit field.
[[nodiscard]] AmdDisplayStatus amd_hdmi_acr_values(uint32_t pixel_clock_10khz, uint32_t bits_per_pixel, AmdHdmiAcrValues* out);

// DCCG_AUDIO_DTO_SEL (12.11): DTO0 for HDMI, DTO1 for DP; from DCN 3.1 also the DTBCLK DTO and none.
enum class AmdAudioDtoRoute : uint8_t { Hdmi = 0, DisplayPort = 1, None = 3, Dtbclk = 4 };

class AmdDisplayAudio {
 public:
  AmdDisplayAudio(AmdDisplayRegisterMap& registers, const AmdDisplayIdentity& identity) : registers_(registers), identity_(identity) {}

  // AFMT_AUDIO_SRC_SELECT of the stream encoder (DIG front end) = the Azalia endpoint.
  [[nodiscard]] AmdDisplayStatus route_endpoint(uint32_t stream_encoder, uint32_t endpoint);
  // HDMI_ACR_32/44/48 CTS and N, then HDMI_ACR_PACKET_CONTROL {HDMI_ACR_AUTO_SEND = 1, HDMI_ACR_SOURCE = 0 (the hardware measures
  // CTS; 1 = send the programmed CTS), HDMI_ACR_AUDIO_PRIORITY = 0}. BadArgument for a value beyond its 20 bits (nothing written).
  [[nodiscard]] AmdDisplayStatus program_hdmi_acr(uint32_t stream_encoder, const AmdHdmiAcrValues& values, bool hardware_cts = true);
  // DCCG_AUDIO_DTO_SOURCE {DCCG_AUDIO_DTO0_SOURCE_SEL = OTG, DCCG_AUDIO_DTO_SEL = route}; None and Dtbclk only from DCN 3.1
  // (BadArgument before).
  [[nodiscard]] AmdDisplayStatus select_dto(uint32_t otg, AmdAudioDtoRoute route);

 private:
  AmdDisplayRegisterMap& registers_;
  AmdDisplayIdentity identity_;
};

}  // namespace hardware::amd_display
