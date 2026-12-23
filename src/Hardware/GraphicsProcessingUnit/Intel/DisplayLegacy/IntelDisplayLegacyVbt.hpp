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

// The ACPI OpRegion and the Video BIOS Table (docs/Hardware/Intel/DisplayLegacy.md section 8; the formats are those of
// DisplaySkylakeAndLater.md section 8.6 and DisplaySkylakeAndLater.Vbt.md, which section 8 refers to).
//
// OpRegion: its physical address is the GPU's `ASLS` configuration register (0xFC). `OpRegion` works on the 8 KiB region through an
// IRegisterSpace (the family unit maps it with driver_register_space): it checks the header, says where the VBT is (mailbox 4, or the
// ASLE `rvda`/`rvds` pair), copies it out, and drives the ACPI and ASLE mailboxes (driver ready, the display device list, the
// firmware's backlight requests).
//
// VBT: `Vbt::parse` validates the VBT and BDB headers and reads every block this engine uses into a plain value (`VbtInfo`): the
// general features (LVDS SSC, the CK505 clock chip, FDI receiver polarity, integrated TV/CRT), the CRT DDC pin and the child devices
// (ports, types, DDC pins, AUX channels, HDMI level shifter, SDVO addresses and wiring), the driver features (integrated LVDS), the
// selected panel's fixed mode, LVDS register value and dithering, its eDP block (PPS delays, depth, link parameters, low-swing table),
// and its backlight. Every field is read through a view that yields zero past the end of its block, so a block older (shorter) than
// the layout reads as zeros and nothing is read outside the VBT. The parse never allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// ---- Reading fields ----------------------------------------------------------------------------------------------------------------

// The value of `field` (element `element`) in `data`; bytes past the end of `data` read as zero (the zero-filled copy of section
// 8.6.3 without the copy). An element wider than 32 bits, or an element index past the field's count, reads as 0.
[[nodiscard]] uint32_t vbt_field(ConstByteView data, const vbt::VbtField& field, uint32_t element = 0);
// The bytes of element `element` of an aggregate field (a structure or byte array), clipped to `data`; empty when none of it is there.
[[nodiscard]] ConstByteView vbt_field_bytes(ConstByteView data, const vbt::VbtField& field, uint32_t element = 0);
// Panel `panel` of a field packed `width` bits per panel (section 8.6.7).
[[nodiscard]] constexpr uint32_t vbt_panel_bits(uint64_t value, uint32_t panel, uint32_t width) {
  return static_cast<uint32_t>((value >> (panel * width)) & ((uint64_t{1} << width) - 1));
}

// ---- The VBT ---------------------------------------------------------------------------------------------------------------------

enum class VbtStatus : uint8_t {
  Ok,
  TooSmall,       // the buffer cannot hold a VBT header
  BadSignature,   // it does not start with "$VBT"
  BadSize,        // vbt_size larger than the buffer
  BadBdb,         // the BDB header or the BDB does not fit inside vbt_size
  BadBlock,       // a block runs past the end of the BDB
};

[[nodiscard]] const char* vbt_status_name(VbtStatus status);

inline constexpr uint32_t kVbtMaxChildren = 16;
inline constexpr uint32_t kVbtPanels = 16;
inline constexpr uint8_t kVbtNoValue = 0xFF;

// One child device (an output of the board), decoded from `child_device_config` (section 8.6.4).
struct VbtChild {
  uint16_t handle = 0;
  uint16_t device_type = 0;
  uint8_t dvo_port = 0;          // DVO_PORT_* (HDMI/DP/CRT/LVDS/TV/MIPI) or, for SDVO and DVO, DEVICE_PORT_DVOA..C
  uint8_t ddc_pin = 0;           // the GMBUS pin (on these platforms the VBT value is the pin)
  uint8_t i2c_pin = 0;           // the SDVO control bus pin
  uint8_t target_addr = 0;       // the SDVO chip's 8-bit I2C address (0x70/0x72), 0 none
  uint8_t dvo_wiring = 0;        // DEVICE_WIRE_* (SDVO/DVO)
  uint8_t aux_channel = 0;       // DP_AUX_* code, 0 default
  uint8_t hdmi_level_shift = kVbtNoValue;   // BDB 158+; kVbtNoValue when the VBT is older
  uint8_t hdmi_max_data_rate = 0;           // HDMI_MAX_DATA_RATE_* code (BDB 204+)
  bool lane_reversal = false;               // BDB 184+

  [[nodiscard]] bool is_dp() const { return (device_type & vbt::kDeviceTypeDisplayportOutput) != 0; }
  [[nodiscard]] bool is_edp() const { return is_dp() && (device_type & vbt::kDeviceTypeInternalConnector) != 0; }
  [[nodiscard]] bool is_tmds() const { return (device_type & vbt::kDeviceTypeTmdsDviSignaling) != 0; }
  [[nodiscard]] bool is_hdmi() const { return is_tmds() && (device_type & vbt::kDeviceTypeNotHdmiOutput) == 0; }
  [[nodiscard]] bool is_dsi() const { return (device_type & vbt::kDeviceTypeMipiOutput) != 0; }
  [[nodiscard]] bool is_analog() const { return (device_type & vbt::kDeviceTypeAnalogOutput) != 0; }
  // The AUX channel the code names: 0 port A ... 3 port D, kVbtNoValue for 0 (the port's own) or an unknown code.
  [[nodiscard]] uint8_t aux_port() const;
};

// The SDVO wiring of a port (from the children with an SDVO address, Linux's "SDVO device mapping").
struct VbtSdvoMapping {
  bool valid = false;
  uint8_t target_addr = 0;   // 8-bit I2C address
  uint8_t dvo_wiring = 0;
  uint8_t ddc_pin = 0;
  uint8_t i2c_pin = 0;
};

struct VbtBacklight {
  bool present = true;        // false when block 43 names another backlight type than PWM for the panel
  bool active_low = false;
  uint16_t pwm_hz = 0;        // 0: not given (the backlight code uses kDefaultPwmHz)
  uint8_t min_level = 0;      // 0-255
  uint8_t controller = 0;     // BDB 191+: which PWM instance
  uint8_t control_type = 0;   // BDB 191+: lfp_backlight_control_method.type (VbtBacklightType of the DPCD backlight code)
};

struct VbtEdp {
  bool present = false;       // block 27 exists
  PpsDelays pps;              // 100 us units, as the registers
  uint8_t bpp = 0;            // 18, 24, 30, 0 unknown
  uint32_t link_rate_khz = 0; // the fast link training rate (link symbol clock in kHz x 10: 162000, 270000, 540000), 0 none
  uint8_t lanes = 0;          // 1, 2, 4, 0 unknown
  uint8_t preemphasis = 0;    // DP level 0-3
  uint8_t vswing = 0;         // DP level 0-3
  bool low_vswing = false;    // BDB 173+: the low-swing eDP translation table (Broadwell)
  uint8_t msa_timing_delay = 0;
};

// Block 9 (PSR) for the panel (Haswell/Broadwell VBTs: the wake-up times are the value x 100 us).
struct VbtPsr {
  bool present = false;       // block 9 exists
  bool full_link = false;     // keep the main link on (link standby)
  bool require_aux_to_wakeup = false;
  uint8_t idle_frames = 0;    // 0-15
  uint8_t lines_to_wait = 0;
  uint32_t tp1_wakeup_us = 0;
  uint32_t tp2_tp3_wakeup_us = 0;
};

struct VbtPanel {
  uint8_t type = 0;            // the panel index 0-15 that applies
  bool type_from_pnp = false;  // chosen by matching the EDID's PnP ID
  bool has_mode = false;
  DisplayMode fixed_mode;      // the LFP data DTD, or block 58's (BDB 229+)
  uint16_t width_mm = 0, height_mm = 0;
  bool has_lvds_value = false; // fp_timing gave an LVDS register value for this mode
  uint32_t lvds_value = 0;
  bool dither = false;         // block 40 pixel_dither
  uint8_t drrs = 0;            // block 40: 0 static, 2 seamless, other none
};

// The panel behind an SDVO LVDS output (blocks 22 and 23): block 22's panel type selects one of block 23's four DTDs.
struct VbtSdvoPanel {
  uint8_t panel_type = 0;
  bool has_mode = false;
  DisplayMode fixed_mode;
};

struct VbtInfo {
  uint16_t bdb_version = 0;
  bool from_vbt = false;       // false: the defaults (no VBT)

  // Block 1 and the defaults.
  bool int_tv_support = true;
  bool int_crt_support = true;
  bool lvds_use_ssc = true;
  uint32_t lvds_ssc_khz = 0;
  bool display_clock_mode = false;         // on Ibex Peak: the CK505 clock chip is present
  bool fdi_rx_polarity_inverted = false;
  bool rotate_180 = false;                 // BDB 181+

  // Block 12.
  bool int_lvds_support = true;

  // Block 2.
  uint8_t crt_ddc_pin = 2;                 // GMBUS_PIN_VGADDC
  uint8_t child_count = 0;
  bool children_dropped = false;           // more than kVbtMaxChildren entries
  bool child_table_unusable = false;       // child_dev_size below 33
  VbtChild children[kVbtMaxChildren];
  VbtSdvoMapping sdvo[2];                  // port B, port C

  VbtPanel panel;
  VbtEdp edp;
  VbtBacklight backlight;
  VbtPsr psr;
  VbtSdvoPanel sdvo_panel;

  [[nodiscard]] ArrayView<const VbtChild> child_view() const { return ArrayView<const VbtChild>(children, child_count); }
};

// The LVDS SSC reference for the `ssc_freq` bit (block 1): Gen2 66667/48000 kHz, Gen3/Gen4 100000/96000, Ironlake and later
// 100000/120000 (alternate/normal).
[[nodiscard]] uint32_t vbt_ssc_frequency_khz(Platform platform, bool alternate);

// The values used without a VBT: integrated TV, CRT and LVDS assumed, SSC on at the platform's alternate frequency on GMCH parts
// (120 MHz on PCH parts), CRT DDC on GMBUS pin 2, a panel backlight; no children (the caller probes).
[[nodiscard]] VbtInfo vbt_defaults(Platform platform);

class Vbt {
 public:
  // Validates `vbt` (section 8.6.2). The view must stay valid for as long as the Vbt is used.
  [[nodiscard]] static VbtStatus open(ConstByteView vbt, Vbt* out);

  uint16_t version() const { return version_; }
  ConstByteView bdb() const { return bdb_; }

  // The data of the first block with this ID (section 8.6.3); empty and true when there is none, false when the walk finds a block
  // running past the BDB before it. Block 53 (MIPI sequence) version 3 or later is returned with its 32-bit size + 5 bytes.
  [[nodiscard]] bool find_block(uint8_t id, ConstByteView* out) const;

  // Parses everything (above). `edid_pnp` is the panel EDID's 10 PnP bytes (manufacturer at EDID offset 8), or empty when the EDID is
  // not known; it is needed only when block 40 asks to match the panel by PnP ID (panel type 0xFF).
  [[nodiscard]] VbtStatus parse(const Chip& chip, ConstByteView edid_pnp, VbtInfo* out) const;

 private:
  ConstByteView bdb_;
  uint16_t version_ = 0;
  uint16_t header_size_ = 0;
};

// The 18-byte EDID-format DTD of block 42 (section 8.6.7). Empty when the active size or clock is zero.
[[nodiscard]] Optional<DisplayMode> vbt_decode_dtd(ConstByteView dtd, uint16_t* width_mm, uint16_t* height_mm);

// ---- The OpRegion ----------------------------------------------------------------------------------------------------------------

inline constexpr uint16_t kAslsOffset = 0xFC;
inline constexpr uint32_t kOpRegionSize = 0x2000;

// The OpRegion's physical address from `ASLS` (0 = none).
[[nodiscard]] uint32_t opregion_address(const IPciBus& bus, PciAddress gpu);

enum class OpRegionStatus : uint8_t { Ok, NoOpRegion, BadSignature, NoVbt, BadVbtLocation, OutOfMemory, BadVbt };

[[nodiscard]] const char* opregion_status_name(OpRegionStatus status);

struct OpRegionHeader {
  uint32_t size_kb = 0;
  uint8_t major = 0, minor = 0, revision = 0;
  uint32_t mboxes = 0;
  uint32_t pcon = 0;
  bool headless = false;   // OpRegion 2.3+: pcon bit 13
  uint64_t rvda = 0;       // ASLE raw VBT address (2.0) or offset (2.1+)
  uint32_t rvds = 0;       // and size
};

// Where the VBT is: inside the OpRegion window at `offset` (mailbox 4), or outside it at the physical address `physical` (the ASLE raw
// VBT; the caller maps that range and copies it with copy_vbt).
struct VbtLocation {
  bool in_opregion = true;
  uint64_t offset = 0;      // from the OpRegion start (in_opregion)
  uint64_t physical = 0;    // (!in_opregion)
  uint32_t bytes = 0;       // the space to validate (the VBT header gives the real size)
};

// Mailbox 4 (section 8.6.1 step 2, second case): 0x400 up to 0x1C00 when mailbox 5 is present, else up to the end of the 8 KiB.
[[nodiscard]] VbtLocation mailbox4_vbt(const OpRegionHeader& header);
// The ASLE raw VBT (first case): OpRegion 2.0 or later, mailbox 3 present, `rvda` and `rvds` both non-zero. On 2.0 `rvda` is physical;
// on 2.1 and later an offset from the OpRegion (which must then be at least 8 KiB, beyond the OpRegion). Empty when the case does not
// apply or the address would wrap; try mailbox4_vbt then (and also when the raw VBT does not validate).
[[nodiscard]] Optional<VbtLocation> raw_vbt(const OpRegionHeader& header, uint64_t opregion_physical);

// ACPI device ID types for `didl`/`cadl` (section 8.6.5, mailbox 1).
enum class AcpiOutputType : uint8_t { Other = 0, Vga = 1, Tv = 2, ExternalDigital = 3, InternalDigital = 4 };

// The firmware's backlight request target (ASLE `aslc` bit 1).
class IAsleBacklight {
 public:
  // Sets the panel backlight to `level` / 255 of its range; false if there is no panel backlight to change.
  [[nodiscard]] virtual bool set_backlight_fraction(uint32_t level) = 0;
  // True when the OS drives the backlight natively instead of through ACPI: the request is then ignored (and reported as accepted).
  [[nodiscard]] virtual bool native_backlight() const = 0;

 protected:
  IAsleBacklight() = default;
  ~IAsleBacklight() = default;
};

class OpRegion {
 public:
  explicit OpRegion(driver::IRegisterSpace& region) : region_(region) {}

  // Reads and checks the header ("IntelGraphicsMem", the window at least 8 KiB).
  [[nodiscard]] OpRegionStatus read_header(OpRegionHeader* out) const;
  // Copies `bytes` from `offset` of `space` into `out` (replacing its contents; dword reads where aligned), checks it with Vbt::open
  // and trims it to the VBT header's vbt_size. BadVbtLocation when the range is not inside `space`, BadVbt when it does not validate.
  [[nodiscard]] static OpRegionStatus copy_vbt(driver::IRegisterSpace& space, uint64_t offset, uint32_t bytes, ByteBuffer* out);

  // Mailbox 1, on load and resume: chpd = 1, didl (then did2) and cadl filled with one ID per output and a 0 terminator, csts = 0,
  // drdy = 1. False without mailbox 1. Outputs past what the lists hold are left out (8 + 7 in didl/did2, 8 in cadl); a list that is
  // full has no terminator.
  [[nodiscard]] bool driver_ready(const OpRegionHeader& header, ArrayView<const AcpiOutputType> outputs);
  // Mailbox 1 drdy = 0 and mailbox 3 ardy = 0 (suspend).
  void driver_suspend(const OpRegionHeader& header);
  // Mailbox 3 at load: ardy = 0; then tche = bit 1 and ardy = 1. False without mailbox 3.
  [[nodiscard]] bool asle_ready(const OpRegionHeader& header);
  // The GSE interrupt: handles the `aslc` requests (bit 1 backlight; bits 0, 2-8 accepted) and writes back the failure bits. Returns
  // the status written (0 when there was no request).
  uint32_t handle_asle(const OpRegionHeader& header, IAsleBacklight& backlight);

  // The ACPI device ID of output `index_of_type` of `type`: type << 8 | index.
  [[nodiscard]] static constexpr uint32_t acpi_device_id(AcpiOutputType type, uint32_t index_of_type) {
    return (static_cast<uint32_t>(type) << 8) | (index_of_type & 0xF);
  }

 private:
  driver::IRegisterSpace& region_;
};

}  // namespace hardware::intel_display_legacy
