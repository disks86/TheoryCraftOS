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

// Identification of an Intel display engine of display version 9 (Skylake) to 35 (Nova Lake): docs/Hardware/Intel/DisplaySkylakeAndLater.md
// sections 1.1-1.5, 3.2 and 8.2.
//
//   1. identify_pci(device_id)          the platform and subplatform from the PCI device ID tables of 1.2 (nothing is read)
//   2. identify(space, pci, revision)   reads GMD_ID_DISPLAY on version 14+ platforms (1.3), the stepping (1.3), the capability table (1.1)
//                                       and the fuses (1.4): the result says which pipes, transcoders, ports and features this part has
//   3. detect_pch(...)                  the PCH type from the PCI ISA bridges (1.5)
//
// Everything here is table data and pure functions of it, apart from the few register reads of identify(). Unknown parts are refused:
// identify() answers Status::UnknownDevice / UnknownDisplayVersion and the display must be left alone.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_display_skl {

enum class Platform : uint8_t {
  Unknown,
  Skylake, KabyLake, CoffeeLake, CometLake, Broxton, GeminiLake,   // 9, 9 (LP), 10
  IceLake, JasperLake, ElkhartLake,                                 // 11
  TigerLake, RocketLake, Dg1, AlderLakeS,                           // 12
  AlderLakeP, Dg2,                                                  // 13
  MeteorLake, Battlemage,                                           // 14 (GMD_ID)
  LunarLake, PantherLake, NovaLake,                                 // 20, 30, 35 (GMD_ID)
};
const char* platform_name(Platform platform);

// The subplatforms 1.2 distinguishes. ULT/ULX are flags (below), not subplatforms, because Coffee Lake ULT can also be Whiskey Lake.
enum class Subplatform : uint8_t {
  None,
  WhiskeyLake,                                          // driven as Coffee Lake
  TigerLakeUy,                                          // selects its own stepping table
  RaptorLakeS,                                          // of Alder Lake-S
  AlderLakeN, RaptorLakeU, RaptorLakeP,                 // of Alder Lake-P
  Dg2G10, Dg2G11, Dg2G12,
  ArrowLake,                                            // driven as Meteor Lake
  WildcatLake,                                          // of Panther Lake (display 30.02)
  NovaLakeS, NovaLakeP,
};

struct PciIdentity {
  Platform platform = Platform::Unknown;
  Subplatform subplatform = Subplatform::None;
  bool ult = false;           // "U" subset (buffer translation tables, 1.2)
  bool ulx = false;           // "Y" subset
  bool has_port_f = true;     // Ice Lake only: false on the two IDs without port F
  bool discrete = false;      // DG1, DG2, Battlemage
  bool gmd_id = false;        // version 14+: the display version comes from GMD_ID_DISPLAY
};
// The tables of 1.2. Platform::Unknown for an ID that is not there.
[[nodiscard]] PciIdentity identify_pci(uint16_t device_id);

// A stepping: letter 'A'.. and digit 0..3. The order of 1.3 (A0, A1, A2, A3, B0, ...) is code().
struct Stepping {
  char letter = 0;     // 0: no stepping known (no table for the platform)
  uint8_t digit = 0;
  bool future = false; // newer than every known entry
  constexpr uint32_t code() const { return future ? 0xFFFFu : letter ? uint32_t(letter - 'A') * 4u + digit : 0u; }
  constexpr bool known() const { return letter != 0 || future; }
  constexpr bool operator==(const Stepping& other) const { return letter == other.letter && digit == other.digit && future == other.future; }
};
constexpr Stepping step(char letter, uint8_t digit) { return Stepping{letter, digit, false}; }
// The stepping of a version 9-13 part from its PCI revision (the per-platform tables of 1.3; an unknown revision takes the next known
// entry's stepping, or "future" when none follows). A platform without a table gives an unknown stepping.
[[nodiscard]] Stepping stepping_from_revision(Platform platform, Subplatform subplatform, uint8_t revision);
// GMD_ID_DISPLAY [5:0]: 0 = A0, 1 = A1, ... in the order A0..A3, B0..B3, ...
[[nodiscard]] constexpr Stepping stepping_from_gmd(uint32_t step_field) {
  return step_field >= 26u * 4u ? Stepping{0, 0, true} : Stepping{char('A' + step_field / 4u), uint8_t(step_field % 4u), false};
}

// Instance numbering of document section 5.
enum Pipe : uint8_t { kPipeA = 0, kPipeB = 1, kPipeC = 2, kPipeD = 3 };
enum Transcoder : uint8_t { kTranscoderA = 0, kTranscoderB = 1, kTranscoderC = 2, kTranscoderD = 3, kTranscoderEdp = 4, kTranscoderDsi0 = 5, kTranscoderDsi1 = 6 };
// Ports A = 0 ... I = 8; TC1 = 3 ... TC6 = 8; on version 13+ PORT_D_XELPD = 7, PORT_E_XELPD = 8.
enum Port : uint8_t { kPortA = 0, kPortB, kPortC, kPortD, kPortE, kPortF, kPortG, kPortH, kPortI, kPortCount };
inline constexpr uint8_t kNoPort = 0xFF;   // no DDI (a VBT child without one, a transcoder that selects none)
inline constexpr uint8_t kPortTc1 = 3;
inline constexpr uint8_t kPortDXelpd = 7, kPortEXelpd = 8;
enum Phy : uint8_t { kPhyA = 0, kPhyB, kPhyC, kPhyD, kPhyE, kPhyF, kPhyG, kPhyH, kPhyI, kPhyNone = 0xFF };

enum class PhyKind : uint8_t { None, SkylakeDdi, BroxtonDpio, Combo, Mg, Dekel, Synopsys, C10, C20, Lt };

// What section 1 says about one part, after the fuses.
struct DisplayInfo {
  Platform platform = Platform::Unknown;
  Subplatform subplatform = Subplatform::None;
  uint8_t version = 0;        // display IP version: 9, 10, 11, 12, 13, 14, 20, 30, 35
  uint8_t release = 0;        // 14.01 -> 1, 30.02 -> 2
  Stepping stepping;
  bool ult = false, ulx = false, discrete = false;
  bool edp_on_type_c = false;          // version 30+: PICA_PHY_CONFIG_CONTROL.EDP_ON_TYPEC (1.4 step 4)
  uint8_t pipe_mask = 0;               // bit per Pipe
  uint8_t transcoder_mask = 0;         // bit per Transcoder (EDP = 4, DSI0 = 5, DSI1 = 6)
  uint16_t port_mask = 0;              // bit per Port index
  bool has_cmtg = false;               // version 20+: CMTG 0/1
  uint16_t dbuf_blocks = 0;            // DBUF blocks the driver may allocate, all slices together (1.1; 9/10: hardware size minus 4)
  uint8_t dbuf_slices = 0;
  uint8_t planes_per_pipe[4] = {};     // universal planes exposed, cursor excluded
  uint8_t scalers_per_pipe[4] = {};
  uint32_t degamma_lut_size = 0, gamma_lut_size = 0;
  uint8_t fbc_mask = 0;                // bit per pipe whose FBC instance exists
  bool has_hdcp = false, has_dmc = false, has_dsc = false;
  bool dbuf_overlap_detection = false; // version 20+, off when XE2LPD_DFSM_DBUF_OVERLAP_DISABLE is set
  uint8_t cdclk_limit_code = 0;        // version 9: SKL_DFSM_CDCLK_LIMIT [24:23] (0: 675 MHz, 1: 540, 2: 450, 3: 337.5)
  uint8_t lut_3d_capability = 0;       // version 20+: XE2LPD_DE_CAP [31:30]
  uint32_t reference_khz = 0;          // display reference clock (3.1, 4): 24000 on 9, strap 19200/24000/38400 on 11-13, 38400 on DG2 and 14+

  bool has_pipe(uint32_t pipe) const { return pipe < 4 && (pipe_mask >> pipe) & 1u; }
  bool has_transcoder(uint32_t t) const { return t < 8 && (transcoder_mask >> t) & 1u; }
  bool has_port(uint32_t port) const { return port < kPortCount && (port_mask >> port) & 1u; }
  uint32_t pipe_count() const { return uint32_t(__builtin_popcount(pipe_mask)); }
  // version >= v (major.minor compares, e.g. at_least(14, 1) for Battlemage and later)
  constexpr bool at_least(uint8_t major, uint8_t minor = 0) const { return version > major || (version == major && release >= minor); }
};

enum class [[nodiscard]] IdentifyStatus : uint8_t {
  Ok,
  UnknownDevice,          // the PCI ID is not in 1.2
  UnknownDisplayVersion,  // GMD_ID_DISPLAY names a (version, release) pair 1.3 does not know
  NoDisplay,              // GMD_ID_DISPLAY reads 0, DEPRESENT is clear, or every pipe is fused off
  DeviceNotAnswering,     // a register read all-ones (the device is gone or its power is off)
};
const char* identify_status_name(IdentifyStatus status);

// Steps 1-4 of 1.3/1.4 against the register BAR. `revision` is the PCI revision ID (used before version 14). Reads GMD_ID_DISPLAY,
// GU_CNTL_PROTECTED, SKL_DFSM, SKL_DSSM, XE2LPD_DE_CAP and PICA_PHY_CONFIG_CONTROL as the version requires; writes nothing.
[[nodiscard]] IdentifyStatus identify(driver::IRegisterSpace& registers, uint16_t device_id, uint8_t revision, DisplayInfo* out);
// The capability table of 1.1 without the fuses (what identify() starts from). False for an unknown platform/version.
[[nodiscard]] bool base_capabilities(const PciIdentity& pci, uint8_t version, uint8_t release, Stepping stepping, DisplayInfo* out);

// ------------------------------------------------------------------ ports and PHYs (3.2)
// intel_port_to_phy: the rules of 3.2 in order.
[[nodiscard]] uint8_t port_to_phy(const DisplayInfo& info, uint8_t port);
[[nodiscard]] bool phy_is_combo(const DisplayInfo& info, uint8_t phy);
[[nodiscard]] bool phy_is_type_c(const DisplayInfo& info, uint8_t phy);
[[nodiscard]] bool phy_is_synopsys(const DisplayInfo& info, uint8_t phy);
// The PHY kind behind a port.
[[nodiscard]] PhyKind port_phy_kind(const DisplayInfo& info, uint8_t port);
// The Type-C port index (TC1 = 0) of a port, or 0xFF for a port that is not Type-C.
[[nodiscard]] uint8_t port_to_tc(const DisplayInfo& info, uint8_t port);

// ------------------------------------------------------------------ the PCH (1.5)
enum class PchType : uint8_t {
  None,       // no south display (Broxton, Gemini Lake), or no PCH found on bare metal
  Spt,        // Sunrise Point (and Kaby Point, Comet Point V: SPT-compatible)
  Cnp,        // Cannon Point (and Comet Point: CNP-compatible)
  Icp,        // Ice Point (and Jasper Point)
  Mcc,        // Mule Creek Canyon (TGP-compatible)
  Tgp,        // Tiger Point
  Adp,        // Alder Point
  Dg1, Dg2, Mtl, Lnl,   // south display on the GPU itself
};
const char* pch_name(PchType type);
struct IsaBridge {
  uint16_t vendor = 0, device = 0, subsystem_vendor = 0, subsystem_device = 0;
};
// `bridges`: the PCI functions of class 0x0601 in bus order. `virtual_machine`: the OS runs as a guest (CPUID hypervisor bit).
[[nodiscard]] PchType detect_pch(const DisplayInfo& info, ArrayView<const IsaBridge> bridges, bool virtual_machine);
// The PCH the platform implies (virtual machines and emulated bridges).
[[nodiscard]] PchType platform_pch(const DisplayInfo& info);
// TGP and later "south display" generations from Tiger Point on (Wa_14011294188 range: TGP up to before DG1).
constexpr bool pch_at_least(PchType have, PchType want) { return uint8_t(have) >= uint8_t(want); }

// ------------------------------------------------------------------ the DMC firmware file (8.2)
struct DmcFile {
  StringView name;          // empty: none for this platform
  StringView fallback;      // a second name to try, or empty
  uint32_t max_payload = 0; // bytes
};
[[nodiscard]] DmcFile dmc_file(const DisplayInfo& info);

}  // namespace hardware::intel_display_skl
