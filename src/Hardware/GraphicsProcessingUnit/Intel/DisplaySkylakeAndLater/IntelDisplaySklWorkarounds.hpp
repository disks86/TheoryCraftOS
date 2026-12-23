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

// Workarounds and device quirks of the Intel display engine (docs/Hardware/Intel/DisplaySkylakeAndLater.md 16.1 and 16.2, and the
// numbered workarounds of 7.1).
//
//   workaround_applies(info, pch, wa)   the condition column of 16.2: platform, version range, stepping range, PCH. What a workaround
//                                       changes lives in the section that describes it; that code asks here whether it applies.
//   device_quirks(...)                  16.1 by PCI device and subsystem
//   dmi_quirks(...)                     16.1 by the firmware's DMI strings
//   sink_quirks(...)                    16.1 by PCI device, subsystem and the sink's DPCD OUI
//
// Pure functions of tables; nothing is read or written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_display_skl {

// Skylake, Kaby Lake, Coffee Lake and Comet Lake: version 9 (and 9.5) except Broxton and Gemini Lake.
[[nodiscard]] constexpr bool is_skylake_class(Platform p) {
  return p == Platform::Skylake || p == Platform::KabyLake || p == Platform::CoffeeLake || p == Platform::CometLake;
}

enum class Workaround : uint8_t {
  // 16.2, in the order of the table.
  Wa0390,            // compressed hash mode
  Wa0529,            // FBC stride override
  Wa0531,            // render-compressed plane wider than 3840 with panning
  Wa0562,            // FBC watermark disable
  Wa0731,            // Skylake: no asynchronous flips with render compression
  Wa1159,            // Gemini Lake: the same
  Wa0828,            // SKL_EDP_PSR_FIX_RDWRAP
  Wa0859,            // FBC memory wake
  Wa0868,            // GMBUS clock gating off during transfers
  Wa0870,            // no planar formats
  Wa0883,            // FBC DPFC_DISABLE_DUMMY0
  Wa0884,            // PSR exit through the cursor live-surface register
  Wa1105,            // FBC linear stride multiple of 512
  Wa1125,            // watermark additions (render compression, Y tiling), with #1126
  Wa1135,            // halve the line-time watermark with IPC
  Wa1141,            // IPC only with symmetric memory, +4 µs
  Wa1142,            // arbiter fill spare bits
  Wa1153,            // per-pixel alpha bypass
  Wa1175,            // plane edge restriction
  Wa1178,            // AUX TX DW6 override
  Wa1179,            // chassis clock request duration
  Wa1181,            // PWM CGE gating disable
  Wa1183,            // alternate DC exit select
  Wa1184,            // never read the CSC coefficients while an update is armed (with Wa_1406463849)
  Wa1405510057,      // HDMI 4:2:0 10 bpc blanking restriction
  Wa1408961008,      // disabled watermark levels hold copied values (with 14012656716, 14017887344, 14017868169)
  Wa1409054076,      // DSI on pipe B with pipe A off: IGNORE_KVMR_PIPE_A
  Wa1604331009,      // cursor clock gating off with HDR output
  Wa1605353570,      // pixel rounding pass-through
  Wa1606054188,      // no source colour keying with P01x formats
  Wa2006604312,      // scaler clock gating off while a scaler is in use
  Wa14010480278,     // DARBF gating disable
  Wa14010547955,     // PIPE_CHICKEN bit 12
  Wa14010594013,     // delay PM response
  Wa14010685332,     // refclk disable around suspend
  Wa14011050563,     // minimum plane width (with 14011264657)
  Wa14013723622,     // CLKREQ_POLICY memory-up override
  Wa14014971492,     // PSR2 selective update area at line 0
  Wa14015401596,     // context latency at least 1 line
  Wa14015648006,     // LATENCY_REPORTING_REMOVED with a disabled watermark level
  Wa16013835468,     // LATENCY_REPORTING_REMOVED with vblank start != vdisplay
  Wa14016740474,     // PM demand response time-out disable
  Wa14017248603,     // 500 ms Type-C AUX well enable time-out
  Wa14024400148,     // poll for the PM demand response
  Wa15015413771,     // single fixed CD clock entry
  Wa16011181250,     // PSR2 not supported
  Wa16011303918,     // listed only
  Wa16012360555,     // DSI LP-to-HS wake-up guard band
  Wa16013190616,     // DISABLE_FLR_SRC before PG1
  Wa16018781658,     // pipe DMC reports flip queue done as 0xFF
  Wa16023981245,     // semi-planar YUV odd source x
  Wa16024710867,     // DP transcoder port sync defeatured
  Wa18034343758,     // pipe DMC halt wait around flip-queue programming
  Wa18037818876,     // no PSR1 with entry setup frames
  Wa22010492432,     // half the DCO fraction
  Wa22010751166,     // no FBC unless the last line is a multiple of 4
  Wa22011091694,     // DPCE gating disable
  Wa22012279113,     // no "SDP prior scan line" indication
  Wa22020299601,     // package C latency rounded to the line time
  Wa22020432604,     // package C added wake time folded into the latency
  Wa22021048059,     // DSS clock gating around pipe power well changes
  Wa22021451799,     // DMG gating disable
  Wa14022081154,     // C10 PLLs that were never enabled
  // 7.1.
  Wa14011294188,     // PCH DPMGUNIT clock gating disable
  Wa14011508470,     // GEN11_CHICKEN_DCPR_2 bits
  Wa14011503030,     // XELPD_DISPLAY_ERR_FATAL_MASK
  Wa15013987218,     // toggle the PCH GMBUS unit clock gating
  Count,
};
const char* workaround_name(Workaround wa);

// The condition column (16.2, 7.1) for this part and PCH. Conditions that also depend on the configuration (an eDP output, IPC, a
// 38.4 MHz reference, PSR...) are the caller's to add; only Wa22010492432 looks at the reference clock of `info` itself.
[[nodiscard]] bool workaround_applies(const DisplayInfo& info, PchType pch, Workaround wa);

// ------------------------------------------------------------------ 16.1 device quirks
enum DeviceQuirk : uint32_t {
  kQuirkPanelPowerCycle1300Ms = 1u << 0,    // T12 at least 1300 ms
  kQuirkHdmiDdiDisableDelay = 1u << 1,      // wait 100 ms after disabling a DDI that carried HDMI
  kQuirkInvertBrightness = 1u << 2,
  kQuirkEdpLimitHbr2 = 1u << 3,             // eDP link rate at most 540000
  kQuirkNoPsr2 = 1u << 4,
  kQuirkAllowEdpJoiner = 1u << 5,
  kQuirkNoPpsBacklightHook = 1u << 6,       // DMI: do not use the PPS backlight power hook
  kQuirkFastWakePrechargePlus2 = 1u << 7,   // sink: 2 more fast-wake sync precharge pulses
  kQuirkNoEdpPanelReplay = 1u << 8,         // sink
  kQuirkDpcdBacklight = 1u << 9,            // sink: AUX backlight control
};
inline constexpr uint32_t kHdmiDdiDisableDelayMs = 100, kPanelPowerCycleQuirkMs = 1300;

// Bits of DeviceQuirk for a PCI device and its subsystem IDs.
[[nodiscard]] uint32_t device_quirks(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device);

// The SMBIOS strings 16.1 matches on (empty: not present).
struct DmiStrings {
  StringView sys_vendor, product_name, board_vendor, board_name, product_sku, bios_date;
};
[[nodiscard]] uint32_t dmi_quirks(const DmiStrings& dmi);

// The sink quirks: `oui` is the sink's DPCD IEEE OUI (DPCD 0x400-0x402 for a sink) as three bytes.
[[nodiscard]] uint32_t sink_quirks(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device, const uint8_t (&oui)[3]);

}  // namespace hardware::intel_display_skl
