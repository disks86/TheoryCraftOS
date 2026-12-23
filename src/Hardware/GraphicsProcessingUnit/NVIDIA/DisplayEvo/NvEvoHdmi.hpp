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

// HDMI on the SORs (docs/Hardware/Nvidia/DisplayEvo.md 12.8): infoframe packing (12.8.1), the AVI, vendor (VSI) and audio infoframes, the
// general control packet (GCP), the audio clock regeneration (ACR) set-up and the HDMI control register of each generation (12.8.2: the G84
// per-head block, the GT215 per-SOR block, GF119, the GK104 and GV100 infoframe blocks), the GM200+ scrambling / TMDS clock ratio register,
// and the GB202 generic infoframe unit with its masked GCP (12.8.3).
//
// The caller builds the infoframes (HB0 to HB2, then PB0 onwards with the checksum, as CTA-861 lays them out; AMD/HdmiInfoframe.hpp makes
// the AVI one); the unit packs and programs them.
//
// GSP-RM (3.3): the HDMI control, the ACR set-up and the scrambling register are GSP-RM's (NV0073 HDMI controls) and answer GspOwned; the
// infoframe and GCP registers are in the SF user area (DisplayEvo.Capabilities.md, classes 9171 to cc71), which the host keeps writing
// under GSP-RM. AD10x and GB20x always run GSP-RM, whatever the caller says.
//
// Locking: read-modify-writes on shared display registers, and the GB202 VSI waits up to 2 s; the owner serializes the calls and makes them
// from a context that can sleep (a mode set).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// An infoframe as the registers of 12.8.1 take it: header HB0 to HB2 (bits 7:0, 15:8, 23:16), subpack 0 low (bytes 3 to 6), subpack 0
// high (bytes 7 to 9), subpack 1 low (10 to 13), subpack 1 high (14 to 16). Bytes past the frame are 0.
struct NvEvoInfoframeWords {
  uint32_t header = 0;
  uint32_t subpack0_low = 0, subpack0_high = 0;
  uint32_t subpack1_low = 0, subpack1_high = 0;
};
inline constexpr uint32_t kNvEvoInfoframeMaxBytes = 17;      // 12.8.1: HB0 to HB2 and PB0 to PB13
inline constexpr uint32_t kNvEvoVsiMaxBytes = 10;            // the VSI registers of 12.8.2 carry subpack 0 only: HB0 to HB2, PB0 to PB6
inline constexpr uint32_t kNvEvoGenericInputMaxBytes = 31;   // 12.8.3: at most 31 bytes into the 36-byte generic slot
inline constexpr uint32_t kNvEvoGenericSlotWords = 9;
// Packs `frame` (12.8.1). BadArgument when it is shorter than its three header bytes or longer than 17 bytes.
[[nodiscard]] NvEvoStatus nv_evo_pack_infoframe(ConstByteView frame, NvEvoInfoframeWords& out);
// The 9 data-port words of the GB202 generic unit (12.8.3 step 4): HB0 to HB2, a zero HB3, then the payload; the rest of the 36 bytes 0.
// BadArgument for fewer than 3 or more than 31 bytes.
[[nodiscard]] NvEvoStatus nv_evo_pack_generic_infoframe(ConstByteView frame, uint32_t (&out)[kNvEvoGenericSlotWords]);

// The register layout an HDMI-capable chip uses (12.8.2 columns, 12.8.3).
enum class NvEvoHdmiForm : uint8_t { None, G84, Gt215, Gf119, Gk104, Gv100, Gb202 };
NvEvoHdmiForm nv_evo_hdmi_form(const NvEvoChip& chip);

// The HDMI control value of 12.8.2: ENABLE (bit 30), on G84 to GF116 also bits 28:24, MAX_AC_PACKET << 16 and REKEY (56).
// max_ac_packet = (h_total - h_display - 56 - 18) / 32, 0 when the blank is shorter than 74 pixels and at most 31 (the 5-bit field).
// BadArgument when h_display is 0 or not below h_total; Unsupported for a chip without HDMI.
inline constexpr uint32_t kNvEvoHdmiRekey = 56;
[[nodiscard]] NvEvoStatus nv_evo_hdmi_ctrl_value(const NvEvoChip& chip, uint32_t h_total, uint32_t h_display, uint32_t& value);

// What enable() programs.
struct NvEvoHdmiSetup {
  uint32_t head = 0;            // the head driving the SOR (the infoframe block of every form but GT215)
  uint32_t sor = 0;             // the SOR (the GT215 block; scrambling)
  uint32_t h_total = 0, h_display = 0;
  ConstByteView avi;            // the AVI infoframe (HB0..); empty: the AVI unit is left disabled
  ConstByteView vendor;         // the vendor infoframe; empty: the VSI unit is left disabled
};

class NvEvoHdmi {
 public:
  static constexpr uint64_t kGenericBusyTimeoutUs = 2'000'000, kPollUs = 100;

  // `gsp_rm`: TU102+ under GSP-RM; AD102 and GB202 are always taken as running it.
  NvEvoHdmi(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm = false);

  NvEvoHdmiForm form() const { return form_; }
  bool gsp_rm() const { return gsp_; }

  // The whole HDMI enable of 12.8.2 for the form: the AVI, audio (G84, GT215) and vendor infoframes, the GCP (GF119+), the G84/GT215
  // spare/CTS, ACR and 0x61733c lookup sequence, or the GK104+ ACR word, and last the HDMI control. Unsupported without HDMI; GspOwned
  // under GSP-RM (RM's HDMI enable control does it; use avi(), vendor() and gcp() there); BadArgument for an index, raster or infoframe
  // the form cannot take; DeviceLost when the HDMI control reads all-ones.
  [[nodiscard]] NvEvoStatus enable(const NvEvoHdmiSetup& setup);
  // Clears ENABLE of the HDMI control and bit 0 of every infoframe control (AVI, VSI, audio or GCP). Same errors as enable().
  [[nodiscard]] NvEvoStatus disable(uint32_t head, uint32_t sor);

  // One infoframe unit on its own: disable, write the words, enable (12.8.1); an empty frame leaves the unit disabled. Allowed under
  // GSP-RM. vendor(): at most 10 bytes (31 on GB202, through generic unit 1 with its busy wait: Timeout after 2 s).
  [[nodiscard]] NvEvoStatus avi(uint32_t head, uint32_t sor, ConstByteView frame);
  [[nodiscard]] NvEvoStatus vendor(uint32_t head, uint32_t sor, ConstByteView frame);
  // The GCP (GF119+): disable, data 0x10 (clear AVMute) or 0x01 (set AVMute: TU102+ only, Unsupported before), enable. GB202 writes the
  // data byte masked and keeps the deep-colour bits. Allowed under GSP-RM.
  [[nodiscard]] NvEvoStatus gcp(uint32_t head, bool avmute);

  // GM200+ (12.8.2 "Scrambling / SCDC"): bit 1 high speed (TMDS clock ratio 1/40) for a pixel clock above 340 MHz, bit 0 scrambling for
  // high speed or when the sink asks for low-rate scrambling. Unsupported before GM200; GspOwned under GSP-RM.
  [[nodiscard]] NvEvoStatus scrambling(uint32_t sor, uint32_t pixel_khz, bool low_rate_scrambling);
  // What scrambling() would answer before it writes: Ok, Unsupported, GspOwned or BadArgument.
  [[nodiscard]] NvEvoStatus scrambling_check(uint32_t sor) const;

 private:
  struct Block;   // the register addresses of one head's (or SOR's) HDMI block, by form
  [[nodiscard]] NvEvoStatus block(uint32_t head, uint32_t sor, Block& out) const;
  [[nodiscard]] NvEvoStatus write_avi(const Block& b, ConstByteView frame);
  [[nodiscard]] NvEvoStatus write_vendor(const Block& b, ConstByteView frame);
  [[nodiscard]] NvEvoStatus write_generic_vendor(const Block& b, ConstByteView frame);
  void write_gcp(const Block& b, uint8_t data);
  uint32_t heads() const;
  uint32_t sors() const;

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  NvEvoHdmiForm form_;
  bool gsp_;
};

}  // namespace hardware::nv_evo
