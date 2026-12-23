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

// The firmware images of GC 12.0.x (docs/Hardware/AMD/Navi4x.md section 8.1): the RS64 command processor images (graphics header v2.0,
// parsed by the FirmwarePspSmu unit), MES v1.0 with both start addresses, IMU v1.0, SDMA v3.0 and RLC v2.0 to v2.2. Every image is
// untrusted input: each parser checks the common header (total size = file size, payload inside the file) and every offset/size pair
// it returns, and gives views into the file, never copies.
//
// The RLC v2.0 field list is the one of docs/Hardware/AMD/VolcanicIslandsPolaris.md section 8 (FirmwarePspSmu.md 8.3 names the same
// fields); v2.1 and v2.2 extend it as Navi4x.md 8.1 says.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

using amd_fw::CommonHeader;
using amd_fw::HeaderError;

// PFP, ME, MEC: graphics header v2.0 (RS64).
struct Rs64Image {
  CommonHeader header;
  uint32_t feature_version = 0;
  ConstByteView code, data;
  uint64_t start_address = 0;
};
[[nodiscard]] HeaderError parse_rs64(ConstByteView file, Rs64Image* out);

// MES pipe 0, pipe 1 or unified: MES header v1.0.
struct MesImage {
  CommonHeader header;
  uint32_t code_version = 0, data_version = 0;
  ConstByteView code, data;
  uint64_t code_start_address = 0, data_start_address = 0;
};
[[nodiscard]] HeaderError parse_mes(ConstByteView file, MesImage* out);

// IMU v1.0: the IRAM part at the common microcode offset, the DRAM part right after it (both inside the file).
struct ImuImage {
  CommonHeader header;
  uint32_t version = 0;   // the common microcode version, written to *_RAM_ADDR after each part
  ConstByteView iram, dram;
};
[[nodiscard]] HeaderError parse_imu(ConstByteView file, ImuImage* out);

// SDMA v3.0: one RS64 image for both engines; the code offset is from the file start like every header offset (FirmwarePspSmu.md 8.3).
struct SdmaImage {
  CommonHeader header;
  uint32_t feature_version = 0;
  ConstByteView code;
};
[[nodiscard]] HeaderError parse_sdma(ConstByteView file, SdmaImage* out);

// RLC v2.0..v2.2. The register lists are offset/size pairs from the file start; each is checked when present (size non-zero).
struct RlcSubImage {
  uint32_t version = 0, feature_version = 0;
  ConstByteView bytes;
};
struct RlcImage {
  CommonHeader header;
  uint16_t minor = 0;                         // 0, 1 or 2
  ConstByteView code;                         // the common payload: the GPM code written to RLC_GPM_UCODE_DATA
  uint32_t feature_version = 0;
  uint32_t jt_offset = 0, jt_size = 0;        // jump table, dwords
  uint32_t save_and_restore_offset = 0, clear_state_descriptor_offset = 0, avail_scratch_ram_locations = 0;
  uint32_t reg_restore_list_size = 0, reg_list_format_start = 0, reg_list_format_separate_start = 0, starting_offsets_start = 0;
  ConstByteView reg_list_format, reg_list, reg_list_format_separate, reg_list_separate;
  // v2.1
  uint32_t direct_reg_list_length = 0;
  RlcSubImage save_restore_cntl, save_restore_gpm, save_restore_srm;
  // v2.2
  ConstByteView iram, dram;
};
inline constexpr uint32_t kRlcV20Fields = 18;
[[nodiscard]] HeaderError parse_rlc(ConstByteView file, RlcImage* out);

// 8.3: the start address registers of an RS64 pipe from a 64-bit header value hi:lo.
struct StartAddress {
  uint32_t lo_register = 0;   // ..._PRGRM_CNTR_START = (hi << 30) | (lo >> 2)
  uint32_t hi_register = 0;   // ..._PRGRM_CNTR_START_HI = hi >> 2
};
constexpr StartAddress rs64_start_registers(uint64_t start) {
  const uint32_t lo = static_cast<uint32_t>(start), hi = static_cast<uint32_t>(start >> 32);
  return StartAddress{(hi << 30) | (lo >> 2), hi >> 2};
}

}  // namespace hardware::amd_navi4x
