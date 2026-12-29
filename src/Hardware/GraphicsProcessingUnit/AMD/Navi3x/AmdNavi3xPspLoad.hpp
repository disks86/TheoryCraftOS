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

// The GC 11 firmware the PSP loads (Navi3x.md 7.1 step 4, 7.3 steps 3 and 5, 8.1, 8.2; FirmwarePspSmu.md 7.2 step 10, 8.6.1): which parts of
// the GC, MES, RLC, IMU and SDMA files become which driver microcode ID, laid out in the one firmware buffer (each image 4 KiB aligned,
// amd_fw::FirmwareBufferLayout), and the options of the amd_fw PSP loader that follow from the chip. The loader itself (bootloader stages,
// ring, LOAD_TOC from the `_sos` container, TMR, LOAD_IP_FW in microcode-ID order with its skips, AUTOLOAD_RLC) is amd_fw::AmdFwPspLoader.
//
// The parts per file:
//   - RS64 PFP / ME: the instruction image as CP_RS64_PFP / _ME, the data image once per gfx pipe stack (P0, P1);
//   - RS64 MEC: the instruction image as CP_RS64_MEC, the data image once per compute pipe stack (P0 to P3);
//   - F32 PFP / ME / MEC: CP_PFP / CP_ME (the payload without its jump table), CP_MEC1 (the code before the jump table) and CP_MEC1_JT
//     (the loader leaves the jump table out when the PSP supports the RLC auto-load);
//   - MES scheduler / KIQ: CP_MES and CP_MES_DATA, CP_MES1 and CP_MES1_DATA;
//   - RLC v2.x: RLC_G (the payload); v2.1 the three restore lists when present; v2.2 RLC_IRAM and RLC_DRAM; v2.3 RLC_P and RLC_V; v2.4 the
//     global and SE0..3 tap delays;
//   - IMU v1.0: IMU_I and IMU_D (none on an APU whose IMU image is in the system firmware, 8.1);
//   - SDMA v2.0: SDMA_UCODE_TH0 (context thread) and SDMA_UCODE_TH1 (control thread); one image serves every instance.
// Empty parts are left out. Every view handed in lies inside its file (the parsers check it); this file only slices inside those views.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi3x {

using amd_fw::UcodeId;

// The parsed GC 11 files of one device. Only the members of the chosen architecture are read.
struct Gc11Firmware {
  CpArchitecture cp = CpArchitecture::kRs64;
  amd_fw::GfxV2 pfp, me, mec;                 // RS64
  amd_fw::GfxV1 pfp_f32, me_f32, mec_f32;     // F32
  amd_fw::MesV1 mes_scheduler;
  amd_fw::MesV1 mes_kiq;
  bool has_mes_kiq = false;                   // `_mes1.bin` was found
  RlcV2 rlc;
  ImuV1 imu;
  bool has_imu = false;                       // `_imu.bin` was found
  SdmaV2 sdma;
};

enum class PspPlanError : uint8_t {
  kNone,
  kMissingImage,   // a part every GC 11 load needs is empty (a CP / MES instruction image, RLC_G, the SDMA threads, the IMU on a discrete chip)
  kBadImage,       // an F32 jump table that does not lie inside its payload
  kTooMany,        // more parts than the list holds
  kLayout,         // the firmware buffer layout overflowed
  kBufferTooSmall, // the buffer given to fill_psp_buffer is smaller than the plan
};
const char* psp_plan_error_name(PspPlanError error);

struct PspImage {
  UcodeId id = UcodeId::Maximum;
  ConstByteView bytes;
};
inline constexpr uint32_t kMaxPspImages = 40;

struct PspPlan {
  PspImage images[kMaxPspImages];
  amd_fw::FirmwareBufferLayout::Placement placement[kMaxPspImages];
  uint32_t count = 0;
  uint32_t buffer_bytes = 0;   // the firmware buffer size (a multiple of 4 KiB)
  const PspImage* find(UcodeId id) const;
};

// The images of `firmware` for a GC 11 part, placed in a firmware buffer. kMissingImage when a needed part is absent: the IMU may be absent
// only where imu_file_optional(chip, true) says so, the MES KIQ file only when `has_mes_kiq` is false.
[[nodiscard]] PspPlanError plan_psp_images(const Gc11Firmware& firmware, const ChipInfo& chip, PspPlan* out);
// Copies every image to its placement in `buffer` (zero-filling the gaps; the CPU view of a buffer of plan.buffer_bytes at GPU address
// `gpu_address`) and writes the loader's list to `out` (plan.count entries). kBufferTooSmall when `buffer` or `out` is too small.
[[nodiscard]] PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out);

// The loader options of a GC 11 part (FirmwarePspSmu.md 7.2): APU, reset / resume, the display hardware and the RAS switch of the caller;
// the skips that follow from the chip (SDMA instances other than 0 never have their own image here, the IMU of an APU whose file is absent).
struct PspLoadContext {
  bool in_reset = false;
  bool resume = false;
  bool ras_enabled = false;
  bool display_hardware = true;
  bool memory_training = false;
  bool has_imu = true;
};
amd_fw::PspLoadOptions psp_load_options(const ChipInfo& chip, const PspLoadContext& context);

}  // namespace hardware::amd_navi3x
