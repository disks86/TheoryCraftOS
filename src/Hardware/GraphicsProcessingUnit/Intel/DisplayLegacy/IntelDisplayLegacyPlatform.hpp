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

// Identification of the Intel legacy display engine (docs/Hardware/Intel/DisplayLegacy.md sections 1, 3.3 and 4): which platform a PCI
// device ID is, what its display can do, which south display (PCH) sits beside it, which features the fuses removed, and the reference
// clocks of its PLLs.
//
// Everything here is a pure function of the IDs and of register values, except detect_pch() (which walks the PCI bus it is given) and
// read_fuses() (which reads the fuse registers); both take their access through interfaces so that a host test can fake them.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// One entry per row of the table in section 1.2. Desktop and mobile variants of a platform that the document does not tell apart in
// behaviour share an entry; Chip::mobile carries the difference where it matters.
enum class Platform : uint8_t {
  I830,
  I845G,
  I85x,
  I865G,
  I915G,
  I915GM,
  I945G,
  I945GM,
  G33,         // G33, Q33, Q35
  Pineview,    // Atom N4xx (mobile, A011) and D5xx (desktop, A001)
  I965G,       // i965G, i965Q
  I965GM,      // Crestline
  G45,         // G45, Q45, G41 (Eaglelake)
  GM45,        // Cantiga
  Ironlake,
  SandyBridge,
  IvyBridge,
  Valleyview,
  Haswell,
  Broadwell,
  Cherryview,
};

// The south display (section 1.4). Panther Point is Cougar Point and Wildcat Point is Lynx Point for the display.
enum class Pch : uint8_t { None, IbexPeak, CougarPoint, LynxPointH, LynxPointLp };

// The identity of one display device: the platform, its variant and (after detect_pch) its south display.
struct Chip {
  Platform platform = Platform::I830;
  uint16_t device_id = 0;
  bool mobile = false;   // the mobile parts of section 1.2 (i85x, i915GM, i945GM, mobile Pineview, i965GM, GM45, mobile Ironlake/SNB/IVB)
  bool ult = false;      // Haswell/Broadwell ULT
  bool ulx = false;      // Haswell/Broadwell ULX
  Pch pch = Pch::None;
};

// Section 1.2: the platform of a PCI device ID (vendor 0x8086). Empty for any other ID.
[[nodiscard]] Optional<Chip> identify(uint16_t vendor_id, uint16_t device_id);

// The display generation of section 1.1 (2 to 8; Haswell and Valleyview are 7, Broadwell and Cherryview 8).
[[nodiscard]] uint8_t display_generation(Platform platform);
// "GMCH display" of section 1.1: every platform without a PCH display part (Gen2 to Gen4, Valleyview, Cherryview).
[[nodiscard]] bool is_gmch(Platform platform);
// "PCH split": Ironlake, Sandy Bridge, Ivy Bridge, Haswell, Broadwell.
[[nodiscard]] bool is_pch_split(Platform platform);
// "DDI platforms": Haswell, Broadwell.
[[nodiscard]] bool is_ddi(Platform platform);
[[nodiscard]] bool is_vlv_or_chv(Platform platform);
[[nodiscard]] bool is_g4x(Platform platform);      // G45, GM45
[[nodiscard]] bool is_gen2(Platform platform);
[[nodiscard]] bool is_gen3(Platform platform);     // i915 to G33 and Pineview
[[nodiscard]] bool is_gen4(Platform platform);     // i965G, i965GM, G45, GM45
[[nodiscard]] const char* platform_name(Platform platform);

// Outputs a platform can have (section 1.3). Bit set.
enum Output : uint32_t {
  kOutputVga = 1u << 0,
  kOutputLvds = 1u << 1,
  kOutputTv = 1u << 2,
  kOutputDvoA = 1u << 3,
  kOutputDvoB = 1u << 4,
  kOutputDvoC = 1u << 5,
  kOutputSdvoB = 1u << 6,
  kOutputSdvoC = 1u << 7,
  kOutputHdmiB = 1u << 8,
  kOutputHdmiC = 1u << 9,
  kOutputHdmiD = 1u << 10,
  kOutputDpA = 1u << 11,     // CPU eDP on port A (Ironlake to Ivy Bridge)
  kOutputDpB = 1u << 12,
  kOutputDpC = 1u << 13,
  kOutputDpD = 1u << 14,
  kOutputDsiA = 1u << 15,
  kOutputDsiC = 1u << 16,
  kOutputDdiA = 1u << 17,    // Haswell/Broadwell DDI ports (A eDP; E the FDI link to the PCH VGA DAC, or DP)
  kOutputDdiB = 1u << 18,
  kOutputDdiC = 1u << 19,
  kOutputDdiD = 1u << 20,
  kOutputDdiE = 1u << 21,
};

// The legacy gamma hardware (sections 1.3, 5.6).
enum class GammaHardware : uint8_t {
  Legacy8Only,         // 256-entry 8-bit palette only (i845G, i865G, i915G, i945G, G33)
  Legacy10ValueSlope,  // plus the 129-point 10-bit mode in "value and slope" format (i830, i85x, i915GM, i945GM, Pineview)
  Legacy10Fixed106,    // plus the 129-point 10-bit mode in 10.6 format with PIPEGCMAX (Gen4, Valleyview)
  Precision1024,       // 1024 entries of 10 bits (Ironlake, Sandy Bridge)
  Precision1024Split,  // 1024 entries plus the 512/512 split degamma mode (Ivy Bridge, Haswell, Broadwell)
  CherryviewCgm,       // 65-entry degamma and 257-entry gamma in the CGM block (plus the 10.6 legacy palette)
};

enum class CursorType : uint8_t {
  I845,     // CURSIZE, variable size (i845G, i865G)
  Square,   // MCURSOR modes, square 64/128/256 (everything else)
};

struct Capabilities {
  uint32_t outputs = 0;              // Output bits the platform can have (straps and the VBT say which exist)
  uint8_t pipes = 0;                 // CPU pipes (not counting the Haswell/Broadwell eDP transcoder)
  bool edp_transcoder = false;       // Haswell, Broadwell
  uint8_t sprites_per_pipe = 0;      // Ironlake+ 1, Valleyview/Cherryview 2, G4x 1 (video sprite), otherwise 0
  bool overlay = false;              // the legacy video overlay (section 5.3.1)
  bool overlay_needs_physical = false;
  bool cursor_needs_physical = false;
  CursorType cursor = CursorType::Square;
  uint16_t cursor_max = 0;           // largest square cursor (845 type: widest cursor)
  bool fbc = false;                  // frame buffer compression (section 12.20)
  bool gmch_hotplug = false;         // PORT_HOTPLUG_EN/STAT (Gen3 with hotplug, Gen4, G4x, Valleyview, Cherryview)
  GammaHardware gamma = GammaHardware::Legacy8Only;
  bool pipes_always_on = false;      // i830: both pipes must keep running
  bool frame_counter = false;        // Gen3 and later (Gen2 counts vblank interrupts)
  bool frame_counter_32bit = false;  // G4x and later (PIPE_FRMCOUNT_G4X); Gen3/i965 have the 24-bit split counter
  bool gt_reset_clobbers_display = false;   // Gen2 to i965GM (section 14.1)
};

[[nodiscard]] Capabilities capabilities(const Chip& chip);

// Section 1.4: the PCH of the ISA bridge with this device ID (class 0x0601, vendor 0x8086), or None if the masked ID is not a PCH.
[[nodiscard]] Pch pch_from_isa_bridge(uint16_t device_id);
// Section 1.4, virtual machines: whether this ISA bridge is a virtual PCH (masked ID 0x7100 or 0x7000, or 0x2900 with the Red Hat/
// Qumranet subsystem vendor 0x1AF4 and the QEMU subsystem device 0x1100).
[[nodiscard]] bool is_virtual_pch(uint16_t device_id, uint16_t subsystem_vendor, uint16_t subsystem_device);
// The PCH a virtual machine's chip is given: IBX for Ironlake, CPT for Sandy/Ivy Bridge, LPT-LP for ULT/ULX, LPT-H for the other
// Haswell/Broadwell parts; None on GMCH platforms.
[[nodiscard]] Pch pch_by_generation(const Chip& chip);
// Section 1.4: finds the PCH on the bus (the first Intel ISA bridge that is a PCH or a virtual PCH). GMCH platforms always get None.
// A PCH-split platform where nothing is found also gets None; the caller treats that as "no display".
[[nodiscard]] Pch detect_pch(const IPciBus& bus, const Chip& chip);

// Section 1.5. Read from FUSE_STRAP, FUSE_STRAP3, SFUSE_STRAP and DDI_BUF_CTL(A); the fields that do not apply to the platform are false.
struct Fuses {
  bool display_absent = false;     // Gen7/Gen8 PCH split: internal display disabled, PCH display disabled, or (CPT) fuse lock clear
  bool pipe_c_disabled = false;    // Ivy Bridge
  bool cdclk_limited = false;      // Haswell: CDCLK capped at 450 MHz
  bool wrpll_ref_24mhz = false;    // Haswell/Broadwell: non-SSC WRPLL reference is 24 MHz instead of 135 MHz
  bool cpu_ssc_enabled = false;    // Haswell/Broadwell HSW_CPU_SSC_ENABLE (section 7.4)
  bool ddi_b_present = false;      // DDI platforms: SFUSE_STRAP straps
  bool ddi_c_present = false;
  bool ddi_d_present = false;
  bool ddi_a_present = false;      // DDI_BUF_CTL(A) DDI_INIT_DISPLAY_DETECTED
  bool ddi_a_4_lanes = false;      // DDI_BUF_CTL(A) DDI_A_4_LANES: port E does not exist
  bool crt_disabled = false;       // SFUSE_STRAP_CRT_DISABLED (PCH platforms)
};

// Reads the fuse and strap registers of section 1.5. `registers` is the whole MMIO BAR.
[[nodiscard]] Fuses read_fuses(driver::IRegisterSpace& registers, const Chip& chip);
// The capabilities with what the fuses removed (pipe C, port E when DDI A has four lanes, the DDI ports whose straps are clear).
[[nodiscard]] Capabilities fused_capabilities(const Chip& chip, const Fuses& fuses);

// Section 3.3: the PLL reference clock in kHz for an output that does not use LVDS spread spectrum (Gen2 48000, Gen3/Gen4 96000, PCH
// PLLs 120000, Valleyview/Cherryview 100000; Haswell/Broadwell: the 2700000 LC reference of the WRPLLs).
[[nodiscard]] uint32_t pll_reference_khz(Platform platform);
// Haswell/Broadwell: the non-SSC WRPLL reference, 135000 or 24000 kHz by HSW_REF_CLK_SELECT; the SSC reference is always 135000.
[[nodiscard]] uint32_t wrpll_non_ssc_reference_khz(const Fuses& fuses);

}  // namespace hardware::intel_display_legacy
