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

// Data island packets: HDMI infoframes and DP secondary data packets (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.6):
//
//   dip_slot             each packet's data buffer, size, ECC register, enable bit and first version
//   pack_hdmi_infoframe  the HDMI layout (header, zero, checksum, payload)
//   IntelDisplaySklDip   writing a packet (enable off, dwords 1.. then 0 padded to the buffer, enable on; VSC with header select 2;
//                        Wa_14013475917), disabling, GCP, reading a packet back, and the transmission lines of 14.01/20+ and 35
//
// The transcoder function must be off while HDMI infoframe enables change (the caller's order, 12.5.6). Not synchronised: a
// transcoder belongs to its commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class DipType : uint8_t { Avi, Gcp, VendorSpecific, Spd, Gamut, Vsc, Pps, Drm, AdaptiveSync, Count };

struct DipSlot {
  uint32_t data = 0;        // transcoder A offset; 0: a packet with a single register (GCP)
  uint32_t size = 0;        // bytes
  uint32_t ecc = 0;         // 0 when the packet has no ECC register
  uint32_t enable = 0;      // VIDEO_DIP_CTL bit
  uint8_t min_version = 9;
};
[[nodiscard]] DipSlot dip_slot(DipType type);

inline constexpr uint32_t kVideoDipCtl = 0x60200, kVideoDipGcp = 0x60210, kEmpAsSdpTl = 0x60204, kCmnSdpTl = 0x6020C,
                          kCmnSdpTlStgrCtl = 0x60214;
inline constexpr uint32_t kDipVscSelectMask = 3u << 25, kDipVscSelectHwDataSwHeader = 2u << 25, kDipPsrVscBit7 = 1u << 27;
inline constexpr uint32_t kGcpColorIndication = 1u << 2, kGcpDefaultPhase = 1u << 1, kGcpAvMute = 1u;

// An HDMI infoframe in the buffer layout: bytes 0-2 the header (type, version, length), 3 zero, 4 the checksum (the byte that makes
// header + payload sum to 0 mod 256), 5.. the payload. False when it does not fit `out` (at least 5 + payload bytes).
[[nodiscard]] bool pack_hdmi_infoframe(uint8_t type, uint8_t version, ConstByteView payload, ByteView out, uint32_t* length);

enum class [[nodiscard]] DipStatus : uint8_t { Ok, NoSuchTranscoder, NotOnThisVersion, TooLong, DeviceNotAnswering };
const char* dip_status_name(DipStatus status);

class IntelDisplaySklDip {
 public:
  IntelDisplaySklDip(driver::IRegisterSpace& registers, const DisplayInfo& info) : r_(registers), info_(info) {}

  // 12.16.6 "writing one packet". `data` the packet bytes (dword 0 = bytes 0-3, little endian), at most the slot size; the rest of
  // the buffer is written as zeros. `psr1` (versions 13-14, PSR1 without Panel Replay): a VSC is written but not enabled (PSR sends it).
  // GCP takes its register value from data[0] (the GCP bits).
  [[nodiscard]] DipStatus write(uint8_t transcoder, DipType type, ConstByteView data, bool psr1 = false);
  // Clears the packet's enable bit (and the VSC header select).
  [[nodiscard]] DipStatus disable(uint8_t transcoder, DipType type);
  // Every enable bit of the transcoder off at once (the port disable "stop infoframes").
  [[nodiscard]] DipStatus disable_all(uint8_t transcoder);
  // The enabled packets (bit per DipType).
  [[nodiscard]] uint32_t enabled(uint8_t transcoder);
  // The packet as the buffer holds it (state read-out); `out` gets min(slot size, out size) bytes.
  [[nodiscard]] DipStatus read(uint8_t transcoder, DipType type, ByteView out);
  // The GCP register for HDMI: colour indication when the pipe runs deep colour (above 24 bpp) and the sink supports it.
  [[nodiscard]] static uint32_t gcp_value(uint32_t pipe_bpp, bool sink_deep_color, bool default_phase, bool av_mute);
  // Transmission lines: 14.01 and 20+ EMP_AS_SDP_TL = the Adaptive-Sync line (the VRR vsync start); version 35 also CMN_SDP_TL =
  // enable | (the Adaptive-Sync line, or guard band - 1 without Adaptive-Sync) and the stagger VSC-ext 2, PPS 1, GMP 0.
  [[nodiscard]] DipStatus set_transmission_lines(uint8_t transcoder, bool adaptive_sync, uint32_t adaptive_sync_line, uint32_t guardband);

 private:
  [[nodiscard]] bool usable(uint8_t transcoder, DipType type, DipStatus* status) const;

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
