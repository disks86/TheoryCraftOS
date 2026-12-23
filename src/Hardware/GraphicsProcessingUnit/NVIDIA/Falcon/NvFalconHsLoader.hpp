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

// Loading and running a heavy-secure (HS) image on a falcon: docs/Hardware/Nvidia/Falcon.md 7.3 (GM200 .. TU1xx: PIO, with or without the HS
// bootloader) and 7.4 (GA102+: physical DMA and the boot ROM parameters), each ending in the boot and wait of 7.5. The image is the parsed
// container of 8.2 (NvFalconFirmware.hpp) plus a writable copy of its image bytes, into which the loader patches the signature (8.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"

namespace hardware::nv_falcon {

// The HS bootloader's DMEM descriptor (7.3 step 4).
enum class NvFalconBlDescKind : uint8_t {
  Original,   // flcn_bl_dmem_desc (GM20B, GP10B): bases are address >> 8, bits 63:40 in *_dma_base1
  V1,         // flcn_bl_dmem_desc_v1 (GM200..GP107): 64-bit byte addresses
  V2,         // flcn_bl_dmem_desc_v2 (GP108, GV100, TU1xx): as v1 plus argc/argv (0)
};
[[nodiscard]] NvFalconBlDescKind nv_falcon_bl_desc_kind(const NvFalconChip& chip);

// The common fields of every BL DMEM descriptor (7.3, and the WPR descriptors of 8.5).
struct NvFalconBlDesc {
  uint32_t ctx_dma = 0;
  uint64_t code_dma_base = 0;            // byte address
  uint32_t non_sec_code_off = 0, non_sec_code_size = 0;
  uint32_t sec_code_off = 0, sec_code_size = 0;
  uint32_t code_entry_point = 0;
  uint64_t data_dma_base = 0;            // byte address
  uint32_t data_size = 0;
  uint32_t argc = 0, argv = 0;           // v2 only
};
// Encodes `desc` in the layout of `kind` (Falcon.Structures.md) into `out`, which must hold the descriptor's size. Returns that size, or 0
// when `out` is too small, or an Original descriptor's address is not 256-byte aligned (its bases hold address >> 8) or above 2^64.
[[nodiscard]] uint32_t nv_falcon_encode_bl_desc(NvFalconBlDescKind kind, const NvFalconBlDesc& desc, ByteView out);
uint32_t nv_falcon_bl_desc_size(NvFalconBlDescKind kind);

// 7.3: one HS v1 image on a GM200 .. TU1xx falcon.
struct NvFalconHsV1Run {
  const NvFalconHsImage* image = nullptr;          // parsed (nv_falcon_parse_hs_v1)
  ByteView image_bytes;                            // a writable copy of image->image: the signature is patched into it. When a bootloader is
                                                   // used this copy is what the bootloader DMAs, so it lies in device memory at image_address
  const NvFalconHsBootloader* bootloader = nullptr;   // bl.bin / unload_bl.bin; null: the image is loaded directly by PIO
  NvFalconBlDescKind desc_kind = NvFalconBlDescKind::V1;
  uint64_t image_address = 0;                      // the address the bootloader DMAs from (GPU virtual when bound, else the bus address)
  // How the bootloader reaches the image: bind the ACR instance block (7.2), or physical DMA through the descriptor's DMA index.
  bool bind = false;
  NvFalconInstanceTarget instance_target = NvFalconInstanceTarget::Vram;
  uint64_t instance_address = 0;
  NvFalconDmaTarget physical_target = NvFalconDmaTarget::CoherentSystem;
  uint8_t ctx_dma = 1;                             // VIRT (7.3 step 4)
  // Signature: chosen by the falcon's debug-mode bit (8.3) unless forced.
  bool force_debug_signature = false, force_production_signature = false;
  // The boot (7.5): mailboxes, success value, IRQSCLR mask, timeout. boot_vector is set by the loader.
  NvFalconBoot boot;
};
[[nodiscard]] NvFalconStatus nv_falcon_run_hs_v1(NvFalcon& falcon, const NvFalconHsV1Run& run, NvFalconBootResult* result = nullptr);

// 7.4: one HS v2 image on a GA102+ falcon, verified by the boot ROM.
struct NvFalconHsV2Run {
  const NvFalconHsImage* image = nullptr;          // parsed (nv_falcon_parse_hs_v2)
  ByteView image_bytes;                            // writable copy of image->image in device memory (IAllocator::allocate_dma/device), its
                                                   // size a multiple of 256 at least as large as the image rounded up to 256
  NvFalconDmaTarget target = NvFalconDmaTarget::CoherentSystem;   // TRANSCFG(0) = physical | target (5 for coherent system memory)
  // The fuse version (8.3). By default read from the fuse register of the image's engine and ucode ID; `fuse_version_known` overrides it.
  bool fuse_version_known = false;
  uint32_t fuse_version = 0;
  NvFalconBoot boot;                               // boot_vector is set by the loader (app 0's image offset)
};
[[nodiscard]] NvFalconStatus nv_falcon_run_hs_v2(NvFalcon& falcon, const NvFalconHsV2Run& run, NvFalconBootResult* result = nullptr);

}  // namespace hardware::nv_falcon
