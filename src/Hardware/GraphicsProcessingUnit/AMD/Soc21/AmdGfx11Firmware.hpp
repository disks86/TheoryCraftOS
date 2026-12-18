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

#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdPsp13.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// The microcode files of a graphics 11.5 APU (Strix Point, Strix Halo, Krackan) as linux-firmware ships them, and the images the PSP loads from
// them, cut out the way amdgpu_ucode_init_single_fw() and amdgpu_gfx_rlc_init_microcode() cut them (each file has a common header and a
// header of its own kind that says where each image is).
struct AmdGfx11Files {
  ConstByteView sdma;   // sdma_6_1_1.bin (sdma header 2.0: context and control thread)
  ConstByteView pfp;    // gc_11_5_1_pfp.bin (gfx header 1.0 on 11.5.x: the F32 command processor, not RS64)
  ConstByteView me;     // gc_11_5_1_me.bin
  ConstByteView mec;    // gc_11_5_1_mec.bin (the jump table at its end is left out: amdgpu skips it with RLC autoload)
  ConstByteView mes;    // gc_11_5_1_mes_2.bin (the scheduler pipe: code and data)
  ConstByteView mes1;   // gc_11_5_1_mes1.bin (the KIQ pipe)
  ConstByteView imu;    // gc_11_5_1_imu.bin (instruction and data memory)
  ConstByteView rlc;    // gc_11_5_1_rlc.bin (rlc header 2.1 to 2.4: restore lists, IRAM/DRAM, RLC_P, RLC_V, RLC_G)
};

struct AmdFirmwareImage {
  AmdPspFirmwareType type = AmdPspFirmwareType::Toc;
  ConstByteView bytes;
  const char* name = "";
};

// The images in the order amdgpu loads them (its ucode ids: SDMA, CP, MES, IMU, RLC; RLC_G last, after which the RLC is started). Returns the number
// written to `out`, or 0 if a file is damaged (truncated, an image outside its file, a header of a version this does not know); `problem` then names it.
constexpr uint32_t kAmdGfx11MostImages = 20;
uint32_t amd_gfx11_images(const AmdGfx11Files& files, ArrayView<AmdFirmwareImage> out, const char** problem);

// Where a MES file's program starts (mes_firmware_header_v1_0's mes_uc_start_addr, a byte address in the MES's own space), or 0 if the file
// is too short or has another header version.
uint64_t amd_gfx11_mes_start(ConstByteView file);

// The table of contents in psp_14_0_1_toc.bin (psp header 1.0): the bytes LOAD_TOC is given. Empty if the file is damaged.
ConstByteView amd_psp_toc_image(ConstByteView file);

}  // namespace hardware
