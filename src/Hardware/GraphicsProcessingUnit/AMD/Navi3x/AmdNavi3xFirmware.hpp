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

// The GC 11 firmware files (Navi3x.md 8.1, 8.2): which names a device asks for, newest first, with the signing-variant suffix of the
// GC 11.7 APUs; and the parts of the file headers that the FirmwarePspSmu unit (amd_fw) does not parse: IMU v1.0, SDMA v2.0, the
// RS64-or-F32 choice and the MES version word. The common header, gfx v1.0/v2.0 and mes v1.0 come from amd_fw. Every image is untrusted
// input: every offset and size is checked against the file before a view is handed out.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

using amd_core::FirmwareName;
using amd_core::FirmwareVariant;
using amd_fw::HeaderError;

enum class FirmwareEngine : uint8_t { kPfp, kMe, kMec, kRlc, kImu, kMesScheduler, kMesKiq, kToc, kSdma };

// The board facts that change a name (8.1): Navi 31 device 0x744C revision 0xCE takes `rlc_1`; device 0x744B revision 0x00 ("kicker")
// takes the `_kicker` RLC and IMU images.
struct FirmwareBoard {
  uint16_t device = 0;
  uint8_t revision = 0;
};

// Up to two names, the first to try first (the MES scheduler: `_mes_2.bin`, then `_mes.bin`).
struct FirmwareNames {
  FirmwareName names[2];
  uint32_t count = 0;
};

// The names for `engine` on a part with graphics core `gc` and SDMA `sdma`, with `variant`'s suffix (amd_core::firmware_variant decides it
// from MP0 C2PMSG_63). False when the engine has no file on that part (the TOC exists for GC 11.0.0 only), when a version is not GC 11 or
// SDMA 6, or for FirmwareVariant::kUnknown (every request then fails, 8.1).
[[nodiscard]] bool firmware_names(FirmwareEngine engine, IpVersion gc, IpVersion sdma, const FirmwareBoard& board, FirmwareVariant variant,
                                  FirmwareNames* out);

// With the PSP loading firmware on an APU the IMU image is part of the system firmware: a missing IMU file is not an error there (8.1),
// and 66304 bytes are assumed for IRAM and DRAM (8.3).
bool imu_file_optional(const ChipInfo& chip, bool psp_loads);
inline constexpr uint32_t kApuImuAssumedBytes = 66304;

// --- 8.2 -----------------------------------------------------------------------------------------------------------------------------
// The CP files are RS64 when the PFP file's header version is 2.0, F32 when it is 1.0. BadVersion for anything else.
enum class CpArchitecture : uint8_t { kF32, kRs64 };
[[nodiscard]] HeaderError cp_architecture(ConstByteView pfp_file, CpArchitecture* out);

// imu v1.0: the IRAM image starts at the payload (ucode_array_offset_bytes) and the DRAM image follows it (8.3).
struct ImuV1 {
  amd_fw::CommonHeader header;
  ConstByteView iram, dram;   // both inside the file, a multiple of 4 bytes
  uint32_t iram_offset_field = 0, dram_offset_field = 0;   // as the header gives them (not used for the load)
};
[[nodiscard]] HeaderError parse_imu_v1(ConstByteView file, ImuV1* out);

// sdma v2.0: the context thread (TH0: ctx_ucode_size_bytes from the payload) and the control thread (TH1: ctl_ucode_size_bytes from
// ctl_ucode_offset, counted from the start of the file); the direct load writes (jt_offset + jt_size) / 4 dwords of each (10.7 step 1).
struct SdmaV2 {
  amd_fw::CommonHeader header;
  uint32_t feature_version = 0;
  ConstByteView context_thread, control_thread;       // the images the PSP and the auto-load take
  ConstByteView context_direct, control_direct;       // the dwords the broadcast registers take in a direct load
};
[[nodiscard]] HeaderError parse_sdma_v2(ConstByteView file, SdmaV2* out);

// rlc v2.0 to v2.4 (8.2; the v2.0 and v2.1 fields as FirmwarePspSmu.md 8.3 and VolcanicIslandsPolaris.md 8.2 list them). Every
// offset is counted from the start of the file. The RLC G image is the payload of the common header. A part whose size is 0 is an empty
// view; every part handed out lies inside the file. The parts that the driver writes through registers one dword at a time (RLC G, IRAM,
// DRAM, RLCP, RLCV) must be a multiple of 4 bytes. Other minor versions (v2.5 has another layout after v2.2) are BadVersion.
struct RlcV2 {
  amd_fw::CommonHeader header;
  uint16_t minor = 0;
  ConstByteView rlc_g;                       // the payload
  uint32_t feature_version = 0, jt_offset = 0, jt_size = 0;
  uint32_t save_and_restore_offset = 0, clear_state_descriptor_offset = 0, avail_scratch_ram_locations = 0;
  uint32_t reg_restore_list_size = 0, reg_list_format_start = 0, reg_list_format_separate_start = 0, starting_offsets_start = 0;
  ConstByteView reg_list_format, reg_list, reg_list_format_separate, reg_list_separate;   // v2.0 arrays
  // v2.1: the three save/restore list images.
  uint32_t reg_list_format_direct_reg_list_length = 0;
  struct Part {
    uint32_t version = 0, feature_version = 0;
    ConstByteView bytes;
  };
  Part restore_list_cntl, restore_list_gpm, restore_list_srm;
  ConstByteView iram, dram;                  // v2.2: the LX6 images
  Part rlcp, rlcv;                           // v2.3
  ConstByteView global_tap_delays, se_tap_delays[4];   // v2.4
};
[[nodiscard]] HeaderError parse_rlc_v2(ConstByteView file, RlcV2* out);
// The header bytes each minor version needs after the common header (v2.0 18 words, v2.1 +13, v2.2 +4, v2.3 +8, v2.4 +10).
inline constexpr uint32_t kRlcV2HeaderWords[5] = {18, 31, 35, 43, 53};

// The MES firmware version the kernel reads from a file: the dword at byte 0x160, masked with 0xFFF (8.2). CP_MES_GP3_LO at run time is
// authoritative. False when the file is shorter than 0x164 bytes.
inline constexpr uint32_t kMesFileVersionOffset = 0x100 + 24 * 4;
[[nodiscard]] bool mes_file_version(ConstByteView file, uint32_t* out);

}  // namespace hardware::amd_navi3x
