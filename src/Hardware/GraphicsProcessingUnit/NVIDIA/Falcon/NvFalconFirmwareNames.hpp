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

// The firmware file names of docs/Hardware/Nvidia/Falcon.md section 8.1, as linux-firmware lays them out (the names IFirmwareSource takes):
// the signed NVIDIA images under nvidia/<chip>/ with the chips that load each one, the legacy engine images nouveau/nvXX_fucYYY[d|c], and the
// VP3/VP4 video microcode names. Where a newer file name exists (the `-1` SEC2 images of GP102..GP107) it comes first, as the Linux drivers
// try it first, and the index of the name that was found tells the caller which layout the image has.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStatus.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_falcon {

enum class NvFalconFirmwareFile : uint8_t {
  AcrBootloader,          // acr/bl.bin: GM200..TU1xx (GM20B, GP10B included)
  AcrLoad,                // acr/ucode_load.bin: GM200..GV100 (PMU or SEC2)
  AcrUnloadBootloader,    // acr/unload_bl.bin: GP102..TU1xx
  AcrUnload,              // acr/ucode_unload.bin: GM200, GM204, GM206, GP100, GP102..GA10x (none on Tegra)
  AcrAhesasc,             // acr/ucode_ahesasc.bin: TU1xx, GA10x
  AcrAsb,                 // acr/ucode_asb.bin: TU1xx, GA10x
  PmuDesc, PmuImage, PmuSig,                      // pmu/desc.bin, image.bin, sig.bin: GM20B, GP10B
  Sec2Desc, Sec2Image, Sec2Sig,                   // sec2/desc[-1].bin, image[-1].bin, sig[-1].bin: GP102..GA10x
  Sec2HsBootloaderSig,                            // sec2/hs_bl_sig.bin: GA10x
  FecsBootloader, FecsInst, FecsData, FecsSig,    // gr/fecs_*.bin (GA10x: fecs_bl and fecs_sig only, the rest is in NET_img.bin)
  GpccsBootloader, GpccsInst, GpccsData, GpccsSig,
  GrNetlist,              // gr/NET_img.bin: GA10x
  NvdecScrubber,          // nvdec/scrubber.bin: GP102..GA10x
};

// Up to two names for one file, newest first, ready for IFirmwareSource::read_first.
struct NvFalconFirmwareNames {
  NvFalconFirmwareNames() = default;
  NvFalconFirmwareNames(const NvFalconFirmwareNames&) = delete;              // `names` point into `text`
  NvFalconFirmwareNames& operator=(const NvFalconFirmwareNames&) = delete;
  static constexpr uint32_t kMaxNames = 2;
  FixedString<64> text[kMaxNames];
  StringView names[kMaxNames];
  uint32_t count = 0;
  ArrayView<const StringView> view() const { return ArrayView<const StringView>(names, count); }
};

// The names of a signed NVIDIA file on this chip. Unsupported when the chip does not load that file (8.1, 8.4 table): a GM20B has no GPCCS
// bootloader (its GPCCS is loaded by the host), a GA102 has no separate fecs_inst (it is in the netlist), a Kepler has no ACR. Where a name
// has a newer variant (`-1`: GP102, GP104, GP106, GP107 SEC2) the variant is names[0].
[[nodiscard]] NvFalconStatus nv_falcon_firmware_names(const NvFalconChip& chip, NvFalconFirmwareFile file, NvFalconFirmwareNames* out);

// The non-LS ("external fuc") GR images NVIDIA ships for the unsecured chips (8.1 "GR (NVIDIA, external fuc)"): nvidia/<chip>/gr/
// fecs_inst.bin, fecs_data.bin, gpccs_inst.bin, gpccs_data.bin. Only FecsInst/FecsData/GpccsInst/GpccsData; GF100..GM108.
[[nodiscard]] NvFalconStatus nv_falcon_external_gr_names(const NvFalconChip& chip, NvFalconFirmwareFile file, NvFalconFirmwareNames* out);

// Reads the file (newest name first). `variant`, if given, gets the index of the name found (1 = the plain name where a `-1` variant came
// first). NoFirmware when the source has none of the names (or there is no source); Unsupported as above.
[[nodiscard]] NvFalconStatus nv_falcon_read_firmware(driver::IFirmwareSource* source, const NvFalconChip& chip, NvFalconFirmwareFile file,
                                                     ByteBuffer& out, uint32_t* variant = nullptr);

// --- Legacy engine falcons (8.1 first row): nouveau/nvXX_fucYYY, XX = chipset in hex (at least two digits), YYY = falcon base >> 12 in
// three hex digits. `suffix` is 0 for the self-bootstrapping image, 'd' for the data image, 'c' for the code image.
[[nodiscard]] bool nv_falcon_legacy_firmware_name(uint32_t chipset, uint32_t falcon_base, char suffix, FixedString<64>* out);

// --- VP3/VP4 video microcode (13.1): nouveau/vuc-vp3-<codec>-0 on VP3 parts (chipset < 0xa3, 0xaa, 0xac), nouveau/vuc-<codec>-0 on VP4 and
// later.
enum class NvFalconVucCodec : uint8_t { Mpeg12, Vc1, H264 };
[[nodiscard]] bool nv_falcon_vuc_name(uint32_t chipset, NvFalconVucCodec codec, FixedString<64>* out);

}  // namespace hardware::nv_falcon
