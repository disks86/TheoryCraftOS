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

// The DMCUB firmware file and the memory it runs in (docs/Hardware/AMD/DisplayCore.md section 8.1): the container (common amdgpu
// header plus the DMCUB v1.0 extension), the PSP header and footer around inst_const, the metadata block (union dmub_fw_meta,
// DisplayCore.DmubInterface.md), and the windows of the one buffer the firmware is given. The file is untrusted input: every size and
// offset is checked before use, and a file that does not add up is refused.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint32_t kDmubMetaMagic = 0x444D5542;         // "DMUB"
inline constexpr uint32_t kDmubMetaBytes = 64;
inline constexpr uint32_t kDmubMetaOffsetFromBssEnd = 0x24;
inline constexpr uint32_t kDmubPspHeaderBytes = 256;
inline constexpr uint32_t kDmubDefaultRegionBytes = 64 * 1024;  // firmware state, without metadata
inline constexpr uint32_t kDmubDefaultTraceBytes = 64 * 1024;

// The metadata feature bits (union dmub_fw_meta_feature_bits).
inline constexpr uint32_t kDmubFeatureSharedStateLinkDetection = 1u << 0;
inline constexpr uint32_t kDmubFeatureCursorOffloadV1 = 1u << 1;
inline constexpr uint32_t kDmubFeatureInbox0LockSupport = 1u << 2;
inline constexpr uint32_t kDmubFeatureInbox0LockSplit = 1u << 3;

struct AmdDisplayDmubMeta {
  bool found = false;
  uint32_t fw_region_size = 0;
  uint32_t trace_buffer_size = 0;
  uint32_t fw_version = 0;
  uint8_t dal_fw = 0;
  uint32_t shared_state_size = 0;
  uint16_t shared_state_features = 0;
  uint32_t feature_bits = 0;
};

struct AmdDisplayDmubImage {
  uint32_t ucode_version = 0;           // major [31:24], minor [23:16], revision [15:8]
  ConstByteView inst_const_signed;      // inst_const_bytes from the payload start: PSP header + code + footer (what the PSP loads)
  ConstByteView inst_const;             // the window 0 contents: without the PSP header and footer
  ConstByteView bss_data;               // window 2 contents (may be empty)
  uint32_t footer_bytes = 0;            // 256, 512 or 1932 (the one with which the metadata was found; 256 without metadata)
  AmdDisplayDmubMeta meta;
};

enum class AmdDisplayDmubImageError : uint8_t {
  Ok,
  Truncated,         // the file is shorter than its headers say
  BadHeader,         // header size smaller than the DMCUB v1.0 header, or size_bytes larger than the file
  BadLayout,         // inst_const smaller than the PSP header and footer, or payload outside the file
};

// Parse a DMCUB firmware file. `out` views into `file`, which must outlive it.
[[nodiscard]] AmdDisplayDmubImageError amd_display_parse_dmub_image(ConstByteView file, AmdDisplayDmubImage* out);
// The metadata of a blob, if one is there: the bss_data rule when `bss_data` is non-empty, else the inst_const rule (end offsets 0..15).
[[nodiscard]] AmdDisplayDmubMeta amd_display_find_dmub_meta(ConstByteView inst_const, ConstByteView bss_data);

// The windows of the DMCUB buffer (section 8.1, "Memory regions"), in this order.
enum class DmubWindow : uint8_t {
  InstConst,       // CW0
  Stack,           // CW1
  BssData,         // CW2
  Vbios,           // CW3
  Mailbox,         // CW4: inbox1 ring then outbox1 ring
  TraceBuffer,     // CW5, REGION5
  FirmwareState,   // CW6
  Scratch,         // not mapped
  IbMemory,        // not mapped: the FAMS2 v2 configuration
  SharedState,     // REGION6 (DCN 3.5 and later)
  LsdmaBuffer,
  CursorOffload,
  Count,
};
inline constexpr uint32_t kDmubWindowCount = uint32_t(DmubWindow::Count);

inline constexpr uint32_t kDmubStackBytes = 128 * 1024 + 512 * 1024;
inline constexpr uint32_t kDmubMailboxBytes = 2 * 8192;
inline constexpr uint32_t kDmubScratchBytes = 1024;
inline constexpr uint32_t kDmubLsdmaBytes = 64 * 1024;
inline constexpr uint32_t kDmubFams2ConfigV2Bytes = 3148;        // struct dmub_fams2_config_v2
inline constexpr uint32_t kDmubCursorOffloadV1Bytes = 14232;     // struct dmub_cursor_offload_v1
// struct dmub_shared_state_feature_block is 256 bytes, one per feature id below DMUB_SHARED_STATE_FEATURE__LAST (5). The section's
// "size of the header's shared-state structure" is taken as that array (an open gap of the status file).
inline constexpr uint32_t kDmubSharedStateDefaultBytes = 5 * 256;

inline constexpr uint32_t kDmubCw0Base = 0x60000000;
inline constexpr uint32_t kDmubCw1Base = 0x61000000;
inline constexpr uint32_t kDmubCw3Base = 0x63000000;
inline constexpr uint32_t kDmubCw4Base = 0x64000000;
inline constexpr uint32_t kDmubCw5Base = 0x65000000;
inline constexpr uint32_t kDmubCw6Base = 0x66000000;
inline constexpr uint32_t kDmubRegion5Base = 0xA0000000;
inline constexpr uint32_t kDmubInbox1Base = 0x64000000;
inline constexpr uint32_t kDmubOutbox1Base = 0x64002000;
inline constexpr uint32_t kDmubRingBytes = 8192;

struct DmubWindowPlace {
  uint64_t offset = 0;      // from the buffer start, 256-byte aligned
  uint32_t size = 0;        // rounded up to 64 bytes (0: the window is not used)
};

struct AmdDisplayDmubLayout {
  DmubWindowPlace window[kDmubWindowCount];
  uint64_t total_bytes = 0;   // rounded up to 4 KiB
  uint32_t inst_const_bytes = 0;   // the unrounded sizes the windows are programmed with
  uint32_t bss_bytes = 0;
  uint32_t vbios_bytes = 0;
  uint32_t trace_bytes = 0;
  uint32_t fw_state_bytes = 0;
  uint32_t shared_state_bytes = 0;
};

// Lay out the buffer for an image and a VBIOS image of `vbios_bytes`. False if a size overflows.
[[nodiscard]] bool amd_display_dmub_layout(const AmdDisplayDmubImage& image, uint32_t vbios_bytes, AmdDisplayDmubLayout* out);

}  // namespace hardware::amd_display
