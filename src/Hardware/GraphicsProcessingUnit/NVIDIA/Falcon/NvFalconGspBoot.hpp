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

// The falcon-level steps of the GSP boot on Turing to Ada (docs/Hardware/Nvidia/Falcon.md 8.12, with the layouts of GspRm.md 8.2 and
// 8.3): FWSEC out of the VBIOS (its application interface table, the DMEMMAPPER and the FRTS / SB commands, the v3 signature chosen by the
// GSP fuse) run on the GSP falcon, through the generic falcon bootloader on TU10x/TU11x/GA100 or through the boot ROM on GA102+; and the
// Booter on SEC2 (the nouveau HS v2 container or nova's TLV), loaded by PIO on TU10x..GA100 and by DMA through the boot ROM on GA102+.
// What comes before and after (the FB layout that gives the FRTS region, the WPR metadata, starting GSP-RM) is the GspRm unit's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconHsLoader.hpp"

namespace hardware::nv_falcon {

// --- FWSEC (8.12, GspRm.md 8.2) -------------------------------------------------------------------------------------------------------

// The FWSEC ucode found at its descriptor in the VBIOS: the descriptor, the image (IMEM image then DMEM image, stored_size bytes right after
// the descriptor) and, for V3, the signatures (signature_count * 384 bytes at descriptor + 0x2c, inside the descriptor's size).
struct NvFalconFwsec {
  NvFalconVbiosUcodeDesc desc;
  ConstByteView image;
  ConstByteView signatures;           // V3
  uint32_t secure_offset = 0;         // V2: image offset of the secure code (imem_load_size - imem_sec_size)
  uint32_t dmem_offset = 0;           // image offset of the DMEM image (imem_load_size, 8.12)
};
// `bytes` starts at the descriptor and runs to the end of the VBIOS image. BadImage for a descriptor whose image, DMEM image or signatures
// do not lie inside it, or whose code sizes do not add up.
[[nodiscard]] NvFalconStatus nv_falcon_parse_fwsec(ConstByteView bytes, NvFalconFwsec* out);

enum class NvFalconFwsecCommand : uint8_t { Frts = 0x15, Sb = 0x19 };
inline constexpr uint32_t kFwsecDmemMapperId = 4;
inline constexpr uint32_t kFwsecFrtsCommandBytes = 44, kFwsecSbCommandBytes = 24;
// The result registers (GspRm.md 8.2.4): SW_SCRATCH(0x0e) bits 31:16 after FRTS, SW_SCRATCH(0x15) bits 15:0 after SB; 0 is success.
inline constexpr uint32_t kFwsecFrtsStatus = 0x001438, kFwsecSbStatus = 0x001454;
// The WPR2 bounds FRTS creates (GspRm.md 7.2, VideoBios.md): bits 31:4 = address >> 12.
inline constexpr uint32_t kWpr2Lower = 0x1fa824, kWpr2Upper = 0x1fa828;

// Patches the DMEM image `dmem` (a writable copy of the FWSEC DMEM image) for `command`: finds DMEMMAPPER (id 4) in the application
// interface table at interface_offset, sets init_cmd and writes the command at cmd_in_buffer_offset (FRTS: the READ_VBIOS and FRTS_REGION
// records for `frts_address` / `frts_bytes`, both 4 KiB aligned). BadImage for a table or mapper that breaks the layout of 8.12, OutOfRange
// for a command that does not fit the mapper's input buffer, BadArgument for an FRTS region that cannot be encoded.
[[nodiscard]] NvFalconStatus nv_falcon_fwsec_patch_command(const NvFalconFwsec& fwsec, ByteView dmem, NvFalconFwsecCommand command,
                                                           uint64_t frts_address, uint64_t frts_bytes);

// The device memory FWSEC needs for the chip's load path: TU10x/TU11x/GA100 the "mirror" image of the generic bootloader (each code part at
// its IMEM address, the DMEM image after the code on a 256-byte boundary); GA102+ the IMEM image at 0 and the DMEM image at
// ALIGN(imem_load_size, 256). 0 when the descriptor does not fit the chip's path (V2 before GA102, V3 from GA102).
uint64_t nv_falcon_fwsec_dma_bytes(const NvFalconFwsec& fwsec, const NvFalconChip& chip);

struct NvFalconFwsecRun {
  const NvFalconFwsec* fwsec = nullptr;
  NvFalconFwsecCommand command = NvFalconFwsecCommand::Frts;
  uint64_t frts_address = 0, frts_bytes = 0;   // FRTS: the region FWSEC carves out (WPR2); checked against WPR2 afterwards
  ByteView dma;                                // device memory of at least nv_falcon_fwsec_dma_bytes(); FWSEC is laid out and patched there
  const NvFalconHsBootloader* bootloader = nullptr;   // TU10x/TU11x/GA100: the generic falcon bootloader (acr/bl.bin or gen_bootloader)
  bool fuse_version_known = false;             // GA102+: otherwise read from the GSP fuse of the descriptor's ucode ID
  uint32_t fuse_version = 0;
  uint64_t timeout_us = kHaltTimeoutUs;
};
struct NvFalconFwsecResult {
  uint32_t mailbox0 = 0;
  uint32_t error = 0;      // the command's status field (0 = success)
};
// Runs FWSEC on the GSP falcon (falcon core): lays out and patches the image (command; GA102+ the v3 signature at pkc_data_offset), then
// TU10x/TU11x/GA100: reset, the bootloader by PIO at the top of IMEM tagged start_tag, its flcn_bl_dmem_desc_v2 at DMEM 0 (ctx_dma 4,
// TRANSCFG(4) physical coherent system memory), boot at start_tag << 8; GA102+: reset with the core select, DMA of IMEM and DMEM, the boot
// ROM parameters, boot at 0. MAILBOX0 must be 0 and the command's status 0 (FirmwareError otherwise); after FRTS, WPR2 must start at the
// FRTS address.
[[nodiscard]] NvFalconStatus nv_falcon_run_fwsec(NvFalcon& gsp, const NvFalconChip& chip, const NvFalconFwsecRun& run, NvFalconFwsecResult* result);

// --- The generic falcon bootloader and the Booter (8.12, GspRm.md 8.3, 8.9) ---------------------------------------------------------------

// nova's gen_bootloader TLV: BLOB, CDSZ (the code is the first CDSZ bytes of the blob), STRT (the start tag; boot address STRT << 8).
[[nodiscard]] NvFalconStatus nv_falcon_parse_gen_bootloader_tlv(ConstByteView file, NvFalconHsBootloader* out);
// nova's booter TLV, read into the HS v2 image form: BLOB is the image; CDOF/CDSZ the non-secure code, A0CO/A0CS app 0, DAOF/DASZ the
// data, PLOC the patch location (BROM_PARAADDR = PLOC - DAOF), NSIG/SIGN the signatures, FUSE/ENID/UCID the metadata.
[[nodiscard]] NvFalconStatus nv_falcon_parse_booter_tlv(ConstByteView file, NvFalconHsImage* out);

inline constexpr uint64_t kBooterUnloadArgument = 0x000000ff000000ffull;   // booter_unload: MAILBOX0 = MAILBOX1 = 0xff (full unload)

struct NvFalconBooterRun {
  const NvFalconHsImage* image = nullptr;     // booter_load or booter_unload (HS v2 container or TLV)
  ByteView image_bytes;                       // writable copy of the image (device memory, 256-byte rounded, on GA102+)
  uint64_t argument = 0;                      // MAILBOX0 = low 32 bits, MAILBOX1 = high: the WPR metadata address, or kBooterUnloadArgument
  bool fuse_version_known = false;            // GA102+ (8.3)
  uint32_t fuse_version = 0;
  uint64_t timeout_us = kHaltTimeoutUs;
};
// Runs the Booter on SEC2: TU10x..GA100 by PIO (non-secure code to IMEM at its offset, app 0 to IMEM at its offset with the secure bit,
// data to DMEM 0, production signature 0 patched in, boot at the non-secure offset); GA102..AD10x through the boot ROM (7.4). Success is
// MAILBOX0 = 0 (FirmwareError otherwise). Unsupported before Turing and on Hopper and later (FSP boots GSP there).
[[nodiscard]] NvFalconStatus nv_falcon_run_booter(NvFalcon& sec2, const NvFalconChip& chip, const NvFalconBooterRun& run, NvFalconBootResult* result);

}  // namespace hardware::nv_falcon
