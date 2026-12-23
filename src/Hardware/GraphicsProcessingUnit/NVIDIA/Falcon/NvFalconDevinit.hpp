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

// The VBIOS PMU applications of GM200 and later boards (docs/Hardware/Nvidia/Falcon.md 7.8, the layout in VideoBios.md "Falcon application
// table" and "GM20x - GP10x, GV100: devinit on the PMU"): finding an application in the BIT 'p' table, reading its descriptor, loading it
// onto the PMU falcon, the DEVINIT run with the BIT 'I' tables placed through the double indirection in DMEM, and the PRE_OS start.
//
// The VBIOS itself (finding the BIT tokens, the relocation of ROM addresses) belongs to the VideoBios unit: these functions take the ROM
// image as a view in which the addresses they are given are offsets. Every field read from the ROM is checked against the view.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_falcon {

inline constexpr uint8_t kPmuApplicationPreOs = 0x01;
inline constexpr uint8_t kPmuApplicationDevinit = 0x04;
inline constexpr uint64_t kDevinitTimeoutUs = 2'000'000;
inline constexpr uint32_t kDevinitStart = 0x5000;        // MAILBOX0 (0x10a040) before the start
inline constexpr uint32_t kDevinitDone = 0x2000;         // MAILBOX0 bit 13: DEVINIT finished

// One application of the BIT 'p' table, as its descriptor describes it (VideoBios.md "Derived load parameters"). The views point into
// the ROM image.
struct NvFalconPmuApplication {
  uint32_t init_address = 0;          // IMEM entry (descriptor +0x08)
  uint32_t args_address = 0;          // DMEM argument block (+0x0c)
  uint32_t boot_imem_address = 0;     // (+0x10) + (+0x18)
  ConstByteView boot_code;            // non-secure: d + 0x30, (+0x1c) - (+0x18) bytes
  uint32_t code_imem_address = 0;     // right after the boot code
  ConstByteView code;                 // secure: after the boot code, (+0x20) bytes
  uint32_t data_dmem_address = 0;     // (+0x28)
  ConstByteView data;                 // d + 0x30 + (+0x24), (+0x2c) bytes
};

// The descriptor at ROM offset `descriptor`. BadImage when a field points outside the ROM or the sizes do not add up.
[[nodiscard]] NvFalconStatus nv_falcon_parse_pmu_application(ConstByteView rom, uint32_t descriptor, NvFalconPmuApplication* out);

// The first application of `type` in the falcon application table at ROM offset `table` (header {version, header length, entry length,
// entry count}, entries {type u8, target u8, data u32}). An entry's data is a ROM address: `address_bias` is subtracted from it to make it
// an offset into `rom` (the VideoBios unit's relocation; 0 when the ROM view starts where the addresses count from). NoFirmware when the
// table has no such application, BadImage when the table does not fit in the ROM or its entries are too short.
[[nodiscard]] NvFalconStatus nv_falcon_find_pmu_application(ConstByteView rom, uint32_t table, uint32_t address_bias, uint8_t type,
                                                            uint32_t* descriptor);

// The two images DEVINIT needs from BIT 'I' (`bit_i` is the token's data, `version` its version): the opcode tables (offset u16 at +0x14,
// length u16 at +0x16) and the boot scripts (+0x18, +0x1a), as ROM offsets. Unsupported unless BIT 'I' is version 1 and at least 0x1c
// bytes long (7.8 step 3); BadImage when an image lies outside the ROM.
struct NvFalconDevinitTables {
  ConstByteView opcode_tables;
  ConstByteView boot_scripts;
};
[[nodiscard]] NvFalconStatus nv_falcon_devinit_tables(ConstByteView rom, uint8_t version, ConstByteView bit_i, NvFalconDevinitTables* out);

// 7.8 steps 1 and 2 for any application: reset the PMU, the boot code into IMEM (non-secure), the main code after it (secure), each tagged
// by its IMEM address and padded to a whole block, then the data into DMEM (not padded). BadImage when an IMEM address is not on a block
// boundary (the tags are block numbers), OutOfRange when a part does not fit in IMEM or DMEM.
[[nodiscard]] NvFalconStatus nv_falcon_load_pmu_application(NvFalcon& pmu, const NvFalconPmuApplication& application);

// 7.8 steps 1 to 4: load DEVINIT, place the BIT 'I' images at the DMEM addresses found through args + 0x08 -> T, T + 0x08 (opcode tables)
// and T + 0x10 (boot scripts), start it (MAILBOX0 = 0x5000, BOOTVEC = init, DMACTL = 0, CPUCTL = 2) and poll MAILBOX0 bit 13 for 2 s.
// OutOfRange when a table address found in DMEM leaves no room for its image; Timeout when DEVINIT does not finish.
[[nodiscard]] NvFalconStatus nv_falcon_run_devinit(NvFalcon& pmu, const NvFalconPmuApplication& devinit, const NvFalconDevinitTables& tables);

// 7.8 step 5: load PRE_OS the same way and start it (BOOTVEC, DMACTL = 0, CPUCTL = 2). Its completion is not awaited: it keeps running
// (fan control) until a driver PMU image replaces it.
[[nodiscard]] NvFalconStatus nv_falcon_start_pre_os(NvFalcon& pmu, const NvFalconPmuApplication& pre_os);

}  // namespace hardware::nv_falcon
