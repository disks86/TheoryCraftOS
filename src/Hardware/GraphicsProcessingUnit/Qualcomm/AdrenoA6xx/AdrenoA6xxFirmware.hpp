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

// The SQE microcode of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 8.1, 7.1 step 3, 18 item 2) and the speed bin (7.1 step 2, 17).
//
// load_sqe(): the catalog's image name looked up as "qcom/<name>" then "<name>" (adreno_gmu::read_firmware), split and version-checked by the
// AdrenoGmu unit (parse_sqe, check_sqe_version: a630_sqe.fw needs (w0 & 0xf) == 0xa && (w2 & 0xf) >= 1 or (w0 & 0xfff) >= 0x190, a650_sqe.fw
// (w0 & 0xfff) >= 0x095, a660_sqe.fw and a702_sqe.fw always), copied without its header dword into a GPU read-only buffer of
// AdrenoA6xxGpuMemory (adreno_gmu::AdrenoGmuSqe::load) and cleaned to memory, so that CP_SQE_INSTR_BASE can take its address. The image is read
// once per boot; resume and recovery reuse the buffer.
//
// The user-mode firmware helper of 8.1 (the third lookup) does not exist in this OS: the lookup ends after "<name>".
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuGpuInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a6xx {

enum class SqeLoad : uint8_t {
  Ok,
  NoSource,    // the image has no firmware source (AArch64 without a file system, or x86-64 before the mount)
  NotFound,    // neither "qcom/<name>" nor "<name>" exists
  BadImage,    // shorter than four dwords, or not whole dwords
  TooOld,      // the version check refused it (8.1: a known firmware bug)
  NoMemory,    // no memory for the file or the GPU buffer
};
const char* sqe_load_name(SqeLoad status);

struct SqeLoadReport {
  SqeLoad status = SqeLoad::NotFound;
  const char* name = nullptr;     // the catalog's image name (for the status text)
  uint32_t lookup = 0;            // 0: found as "qcom/<name>", 1: as "<name>"
  uint32_t version_word = 0;      // image dword 0 (bits 23:12 firmware id, 11:0 version)
  bool where_am_i = false;        // the image supports CP_WHERE_AM_I (8.1)
  bool ok() const { return status == SqeLoad::Ok; }
};

// Section 8.1. `source` may be null. On success `sqe` holds the buffer; on a failure nothing stays allocated (an earlier image `sqe` held is
// released first).
[[nodiscard]] SqeLoadReport load_sqe(driver::IFirmwareSource* source, allocators::IAllocator& allocator, const ChipInfo& chip, AdrenoA6xxGpuMemory& memory,
                                     adreno_gmu::AdrenoGmuSqe& sqe);

// The A612's RGMU image (8.1, 15.2 "RGMU"): the catalog's `a612_rgmu.bin`, looked up as "qcom/<name>" then "<name>", checked to be a raw ITCM
// image (whole dwords, at most 32 KiB: adreno_gmu::AdrenoGmuImage::parse_raw) and kept in `out` for every power-up (KGSL writes it into the ITCM at
// each boot; recovery boots again).
enum class RgmuLoad : uint8_t {
  Ok,
  NotRgmu,     // the chip has no RGMU image (only the A612 has one)
  NoSource,
  NotFound,
  BadImage,    // not a raw ITCM image
};
const char* rgmu_load_name(RgmuLoad status);
struct RgmuLoadReport {
  RgmuLoad status = RgmuLoad::NotFound;
  const char* name = nullptr;
  uint32_t lookup = 0;   // 0: "qcom/<name>", 1: "<name>"
  bool ok() const { return status == RgmuLoad::Ok; }
};
// `source` may be null. On a failure `out` is left empty.
[[nodiscard]] RgmuLoadReport load_rgmu_firmware(driver::IFirmwareSource* source, const ChipInfo& chip, ByteBuffer& out);

// Section 7.1 step 2 with the catalog's fuse table. `cell`: the `speed_bin` nvmem cell's bytes (little-endian, at most 4), null when the device tree
// names no such cell (every OPP is usable then). BadCell: a cell of 0 or more than 4 bytes, which aborts the probe.
[[nodiscard]] adreno_gmu::SpeedBinStatus read_speed_bin(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipInfo& chip, const ConstByteView* cell,
                                                        adreno_gmu::SpeedBin* out);

// MSM_PARAM_CHIP_ID (17): the chip id, with the reported speed bin (16 bits, 0xffff when there is no fuse or it reads 0) in bits 47:32 when revn is 0.
uint64_t chip_id_parameter(const ChipInfo& chip, const adreno_gmu::SpeedBin& bin);

}  // namespace hardware::adreno_a6xx
