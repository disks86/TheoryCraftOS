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

// The GFX9 firmware the PSP loads (Vega.md 7.4, 8.1, 8.2; FirmwarePspSmu.md 7.2 step 10, 8.3, 8.6.1): which part of which file of 8.1
// becomes which driver microcode ID, laid out in the one firmware buffer (each image 4 KiB aligned, amd_fw::FirmwareBufferLayout), and
// the options of the amd_fw PSP loader that follow from the chip. The loader itself (bootloader stages from `_sos`, the KM ring, the
// TMR, LOAD_IP_FW in microcode-ID order, the ASD and the TAs) is amd_fw::AmdFwPspLoader.
//
// The parts per file (8.6.1: "for CP v1 images the payload minus the jump table, for MEC the code before the jump table"):
//   - `_ce`, `_pfp`, `_me` (gfx v1.0): CP_CE / CP_PFP / CP_ME, the first (payload - jt_size dwords) bytes; chips with a graphics pipe only;
//   - `_mec`: CP_MEC1 (the jt_offset dwords before the jump table) and CP_MEC1_JT (jt_size dwords at jt_offset);
//   - `_mec2`: CP_MEC2 and CP_MEC2_JT the same way, only where MEC2 has its own image (has_mec2_image) and the file exists (8.1: optional);
//   - `_rlc` (RLC v2.x): RLC_G (the payload); with an RLC v2.1 header the three save/restore list images CNTL, GPM and SRM (8.2) when
//     all three are present;
//   - `_sdma` / `_sdma1` (SDMA v1.x): the payload. Vega 10/12/20 give SDMA0 and SDMA1 one file each; the other chips use the one file
//     for every engine (8.1), placed once and sent once per engine ID (SDMA0 .. SDMA<count - 1>);
//   - `_smc` (SMC v1.x / v2.x): SMC, the payload; discrete parts with an SMU file (Vega 10/12/20, Arcturus), not on a VF (decision D39);
//   - `_cap` (Vega 10, Aldebaran): CAP, the payload; under SR-IOV only (decision D39).
// Video (UVD/VCE/VCN) and display (DMCU, DMCUB) images belong to I1 and M1 and are not part of this plan. Every view handed in is
// untrusted file content: the headers are parsed with the unit's own parsers (AmdGfx9Rlc.hpp) and every part lies inside its file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Rlc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

using amd_fw::UcodeId;

// The raw files of 8.1 the caller read (empty: not found).
struct Gfx9FirmwareFiles {
  ConstByteView pfp, me, ce, mec, mec2, rlc;
  ConstByteView sdma[2];   // `_sdma.bin`, `_sdma1.bin` (the second only on Vega 10/12/20)
  ConstByteView smc, cap;
};

// The parsed files of one device.
struct Gfx9Firmware {
  GfxFirmware pfp, me, ce, mec, mec2;
  bool has_graphics = false;   // pfp, me, ce were parsed
  bool has_mec2 = false;       // mec2 was parsed
  RlcFirmware rlc;
  ConstByteView sdma[2];       // the payloads
  uint32_t sdma_version[2] = {};
  uint8_t sdma_files = 0;      // 1 or 2
  ConstByteView smc, cap;      // payloads; empty when the plan does not load them
  CpVersions versions() const;
};

enum class PspPlanError : uint8_t {
  kNone,
  kMissingImage,   // a file the chip needs is empty (CP files on a graphics chip, MEC, RLC, SDMA, the SMU on a discrete bare-metal part)
  kBadImage,       // a header that does not parse, or a part that is empty or does not lie inside its payload
  kTooMany,        // more parts than the plan holds
  kLayout,         // the firmware buffer layout overflowed
  kBufferTooSmall, // the buffer given to fill_psp_buffer is smaller than the plan, or the list is too short
  kNoPsp,          // the chip's MP0 version is one FirmwarePspSmu has no PSP variant for (Renoir's 12.0.0: gap G-PSP1200)
};
const char* psp_plan_error_name(PspPlanError error);

// Parses `files` for `chip`. `failed` (optional) receives the file that was missing or bad.
[[nodiscard]] PspPlanError parse_firmware(Chip chip, const Gfx9FirmwareFiles& files, bool sriov, Gfx9Firmware* out, Firmware* failed = nullptr);

struct PspImage {
  UcodeId id = UcodeId::Maximum;
  ConstByteView bytes;
  uint8_t placement = 0;   // index into PspPlan::placement (shared SDMA images use one placement)
};
inline constexpr uint32_t kMaxPspImages = 24;

struct PspPlan {
  PspImage images[kMaxPspImages];
  amd_fw::FirmwareBufferLayout::Placement placement[kMaxPspImages];
  uint32_t count = 0;
  uint32_t placements = 0;
  uint32_t buffer_bytes = 0;   // the firmware buffer size (a multiple of 4 KiB)
  const PspImage* find(UcodeId id) const;
};

// kNoPsp on a chip whose MP0 version FirmwarePspSmu does not know (psp_supported).
[[nodiscard]] PspPlanError plan_psp_images(Chip chip, const Gfx9Firmware& firmware, PspPlan* out);
// Copies every image to its placement in `buffer` (zero-filling the gaps; the CPU view of a buffer of plan.buffer_bytes at GPU address
// `gpu_address`) and writes the loader's list to `out` (plan.count entries). kBufferTooSmall when `buffer` or `out` is too small.
[[nodiscard]] PspPlanError fill_psp_buffer(const PspPlan& plan, ByteView buffer, uint64_t gpu_address, ArrayView<amd_fw::PspUcode> out);

// The MP0 version of 1.3 in FirmwarePspSmu's form, and whether FirmwarePspSmu knows it.
amd_fw::IpVersion psp_version(Chip chip);
bool psp_supported(Chip chip);

struct PspLoadContext {
  bool sriov = false;
  bool in_reset = false;
  bool resume = false;
  bool runtime_pm_baco = false;
  bool ras_enabled = false;    // RAS switched on (only meaningful on the RAS chips of 9.8)
  bool xgmi_hive = false;      // more than one node in the hive (9.2)
};
// The loader options of a GFX9 part (FirmwarePspSmu.md 7.2): APU for the Raven and Renoir families; the display hardware of 1.3; RAS
// only on the RAS chips; no memory training (8.11 is for GDDR6 dGPUs: GFX9 has HBM2 or system memory); the SMC skipped on a VF;
// the RAS TA only with RAS, the HDCP, DTM and secure-display TAs only with a display.
amd_fw::PspLoadOptions psp_load_options(Chip chip, const PspLoadContext& context);

}  // namespace hardware::amd_gfx9
