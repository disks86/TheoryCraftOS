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

// The parts of GC 10.3 firmware files the header parsers of FirmwarePspSmu (AmdFwHeader) do not cover (FirmwarePspSmu.md 8.3; DisplayCore.md
// 8.1): the RLC v2.0 to v2.4 extensions with the save/restore lists, IRAM/DRAM, RLCP/RLCV and tap-delay images, and the DMCUB v1.0 extension
// that sizes what the PSP loads. Files are untrusted input: every offset and size is checked against the file, nothing is copied, and a
// failed parse leaves `out` alone. Shared by the PSP path (AmdNavi2xPsp) and the direct path (AmdNavi2xDirectLoad).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

// The parts of an RLC file (header v2.0 to v2.4; offsets from the file start) the PSP takes as separate images (8.3, 8.6.1).
struct RlcImages {
  uint16_t minor = 0;
  uint32_t feature_version = 0;
  ConstByteView g;                                   // the RLC microcode (the payload)
  ConstByteView restore_cntl, restore_gpm, restore_srm;   // v2.1: the save/restore list images
  uint32_t restore_cntl_version = 0, restore_gpm_version = 0, restore_srm_version = 0;
  uint32_t restore_cntl_feature = 0, restore_gpm_feature = 0, restore_srm_feature = 0;
  ConstByteView iram, dram;                          // v2.2
  ConstByteView rlcp, rlcv;                          // v2.3
  uint32_t rlcp_version = 0, rlcv_version = 0, rlcp_feature = 0, rlcv_feature = 0;
  ConstByteView tap_delays[5];                       // v2.4: global, SE0 .. SE3
};
// Header version 2 only (GC 10.3 ships 2.x RLC files); a minor above 4 is read as 2.4. An empty part (size 0) stays empty.
[[nodiscard]] amd_fw::HeaderError parse_rlc_v2(ConstByteView file, RlcImages* out);

// The DMCUB file (DisplayCore.md 8.1): common header plus inst_const_bytes and bss_data_bytes; the PSP takes the first inst_const_bytes of
// the payload (the PSP header, the code and the footer).
[[nodiscard]] amd_fw::HeaderError dmcub_psp_image(ConstByteView file, ConstByteView* out, uint32_t* version);

}  // namespace hardware::amd_navi2x
