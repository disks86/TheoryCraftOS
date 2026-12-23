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

// The Video BIOS Table (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.2-8.6.4 and 8.6.6; byte layouts in
// DisplaySkylakeAndLater.Vbt.md): validation, the block walk, and the child device table (which DDI ports are wired, to what, with
// which AUX channel and DDC pin). The VBT comes from firmware and is untrusted: everything is read through ByteReader and bounds-checked
// views, and IntelDisplaySklVbt keeps its own copy of the bytes it validated.
//
// AUX channels are numbered like the Port of IntelDisplaySklPlatform.hpp: the AUX channel of a DDI has that DDI's port number
// (AUX USBC1 = TC1 = 3, AUX D_XELPD = 7, ...), so aux_channel == port when the VBT keeps the default.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_skl {

enum class VbtError : uint8_t {
  None,
  TooSmall,        // less than a vbt_header
  BadSignature,    // does not start with "$VBT"
  BadVbtSize,      // vbt_size above the buffer
  BdbOutOfRange,   // the BDB header or bdb_size runs past vbt_size
  OutOfMemory,
};
const char* vbt_error_name(VbtError error);

inline constexpr uint32_t kVbtHeaderBytes = 48;
inline constexpr uint32_t kBdbHeaderBytes = 22;
inline constexpr uint32_t kChildDeviceBytes = 44;
inline constexpr uint32_t kMaxChildDevices = 16;
inline constexpr uint16_t kDefaultBdbVersion = 155;   // 8.6.6: assumed without a VBT

// Block IDs (Vbt companion, bdb_block_id).
inline constexpr uint8_t kBdbGeneralFeatures = 1, kBdbGeneralDefinitions = 2, kBdbPsr = 9, kBdbDriverFeatures = 12, kBdbEdp = 27,
                         kBdbLfpOptions = 40, kBdbLfpDataPointers = 41, kBdbLfpData = 42, kBdbLfpBacklight = 43, kBdbLfpPower = 44,
                         kBdbMipiConfig = 52, kBdbMipiSequence = 53, kBdbCompressionParameters = 56, kBdbVswingOverride = 57,
                         kBdbGenericDtd = 58;

// device_type bits (companion DEVICE_TYPE_*).
inline constexpr uint16_t kDeviceTypeDisplayPort = 1u << 2, kDeviceTypeTmds = 1u << 4, kDeviceTypeMipi = 1u << 10,
                          kDeviceTypeNotHdmi = 1u << 11, kDeviceTypeInternal = 1u << 12, kDeviceTypeAnalog = 1u << 0;
inline constexpr uint16_t kDeviceHandleLfp1 = 0x0008, kDeviceHandleLfp2 = 0x0080;
inline constexpr uint8_t kNoPort = 0xFF;

// One output of the child device table, with the platform mappings of 8.6.4 applied. Fields the BDB version does not have read as 0
// (or as their documented default: 4 lanes, no rate cap).
struct VbtChild {
  uint8_t raw[kChildDeviceBytes] = {};   // the entry, zero-filled beyond child_dev_size
  uint16_t handle = 0;
  uint16_t device_type = 0;              // after the port A TMDS fix of versions below 12
  uint8_t dvo_port = 0;                  // the VBT code
  uint8_t port = kNoPort;                // the DDI (Port numbering)
  bool dsi = false;
  uint8_t aux_code = 0;                  // the VBT code (0x40, 0x10, ...); 0 = default
  uint8_t aux_channel = kNoPort;         // the AUX channel the code maps to; kNoPort when the code is 0 or unknown
  uint8_t ddc_code = 0;                  // the VBT value
  uint8_t gmbus_pin = 0;                 // the GMBUS pin (12.16.1); 0 = none
  uint8_t hdmi_level_shifter = 0;        // [158]
  uint32_t hdmi_max_tmds_khz = 0;        // [204]; 0 = platform default
  bool compression_enable = false, compression_method_cps = false;
  uint8_t compression_structure_index = 0;   // [198]
  bool type_c = false, thunderbolt = false, dyn_port_over_tc = false, dedicated_external = false;   // [195] [209] [264]
  bool lane_reversal = false;            // [184]
  bool lspcon = false;                   // [192]
  bool iboost = false, hpd_invert = false;    // [196]
  uint8_t dp_iboost = 0, hdmi_iboost = 0;     // the boost value 1, 3 or 7 for codes 0-2; 0 for an unknown code
  bool use_vbt_vswing = false;           // [218]
  uint8_t dp_max_lanes = 4;              // [244]
  uint32_t dp_max_link_rate_khz = 0;     // [216]; link rate in kHz of the symbol clock (162000 RBR ... 2000000 UHBR20); 0 = no cap
  uint16_t edp_rate_override = 0;        // [263] mask of forbidden eDP rates; 0 when absent or all 12 bits set (no restriction)

  bool is_dp() const { return (device_type & kDeviceTypeDisplayPort) != 0; }
  bool is_edp() const { return is_dp() && (device_type & kDeviceTypeInternal) != 0; }
  bool is_tmds() const { return (device_type & kDeviceTypeTmds) != 0; }
  bool is_hdmi() const { return is_tmds() && (device_type & kDeviceTypeNotHdmi) == 0; }
};

// 8.6.4 mappings, separately testable.
// `dvo_port` code -> DDI (kNoPort for a code with no DDI on this platform); `dsi` tells a MIPI code.
[[nodiscard]] uint8_t vbt_dvo_to_port(const DisplayInfo& info, uint8_t dvo_port, bool* dsi);
// `aux_channel` code -> AUX channel (Port numbering); kNoPort for 0 or an unknown code.
[[nodiscard]] uint8_t vbt_aux_to_channel(const DisplayInfo& info, uint8_t code);
// `ddc_pin` value -> GMBUS pin; 0 for a value with no mapping.
[[nodiscard]] uint8_t vbt_ddc_to_gmbus_pin(const DisplayInfo& info, PchType pch, uint8_t value);
// The child_device_config size the BDB version expects (8.6.4).
[[nodiscard]] uint32_t vbt_expected_child_size(uint16_t bdb_version);

class IntelDisplaySklVbt {
 public:
  IntelDisplaySklVbt(allocators::IAllocator& allocator, const DisplayInfo& info, PchType pch) : bytes_(allocator), info_(info), pch_(pch) {}

  // 8.6.2: validates `buffer` (a VBT file, the OpRegion mailbox 4 space or a copy from a ROM) and keeps a copy of its vbt_size bytes,
  // then reads the child device table. On failure nothing is kept (use_defaults() then gives the fallback).
  [[nodiscard]] VbtError take(ConstByteView buffer);
  // 8.6.6: no VBT. One child per non-Type-C DDI port of the platform, BDB version 155.
  void use_defaults();

  bool present() const { return present_; }
  uint16_t bdb_version() const { return bdb_version_; }
  // 8.6.3: the first block with `id`; an empty view when there is none (or the walk stops at a block that runs past bdb_size). For
  // block 53 with sequence version 3 or later the view includes the 5-byte sequence header (the size the walk uses plus 5, within the
  // BDB).
  [[nodiscard]] ConstByteView block(uint8_t id) const;
  // The BDB (from its header on); empty without a VBT. Block 41 offsets are relative to its start.
  [[nodiscard]] ConstByteView bdb() const;
  // Where a view returned by block() starts inside bdb(); false for a view that is not inside it.
  [[nodiscard]] bool offset_in_bdb(ConstByteView block_view, uint64_t* offset) const;
  // The children kept after the rules of 8.6.4 (device type 0 and ports the platform lacks dropped).
  ArrayView<const VbtChild> children() const { return ArrayView<const VbtChild>(children_, child_count_); }
  // The child table could not be used (entry size below 33, or block 2 missing): no outputs come from the VBT.
  bool child_table_unusable() const { return child_table_unusable_; }
  // child_dev_size differs from the size the BDB version expects (only a warning).
  bool child_size_mismatch() const { return child_size_mismatch_; }
  // Two children naming the same AUX channel (8.6.4: only one can be in use).
  bool aux_shared(uint32_t index) const;

 private:
  void parse_children();
  void decode_child(VbtChild& child) const;

  ByteBuffer bytes_;
  DisplayInfo info_;
  PchType pch_;
  bool present_ = false;
  bool child_table_unusable_ = false, child_size_mismatch_ = false;
  uint16_t bdb_version_ = 0;
  uint32_t bdb_offset_ = 0, bdb_size_ = 0, bdb_header_size_ = 0;
  VbtChild children_[kMaxChildDevices];
  uint32_t child_count_ = 0;
};

}  // namespace hardware::intel_display_skl
