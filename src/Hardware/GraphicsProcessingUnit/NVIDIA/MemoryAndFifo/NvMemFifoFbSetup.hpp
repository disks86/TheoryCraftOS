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

// The frame-buffer side of bring-up steps 3 and 4 (docs/Hardware/Nvidia/MemoryAndFifo.md 5.2, 6.6, 7.1 and 8): the system-memory flush
// page of every generation, the GF100+ big-page select, the GM200+ MMU debug buffers, the GP100+ address-remapper switch and the copies of
// the MMU control registers into the high-speed hub's MMU, and the VPR scrub-required check (the scrub itself is Falcon ucode).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"

namespace hardware::nv_memfifo {

// ---- System-memory flush page (5.2, 6.6) ----

// The page must stay allocated (some chips read it), be 256-byte aligned and lie below 2^40 up to AD10x; GH100 takes address bits 59:8,
// GB10x/GB20x the full 64-bit address. NV50-GT21x 0x100c08, GF100-AD10x 0x100c10, GH100 0x100a34/0x100a38, GB10x both HSHUB0 pairs
// (0x870e50/54, 0x8706c0/c4), GB20x the FBHUB0 pair (0x8a1d58/5c). BadArgument for a misplaced page, Unsupported before NV50.
[[nodiscard]] NvMemFifoWait nvmf_set_flush_page(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t address);

// ---- MMU set-up (5.2, 7.1 step 4) ----

enum class NvMemFifoBigPage : uint8_t { Size64K, Size128K, PerInstance };

struct NvMemFifoDebugBuffer {
  NvMemFifoAperture aperture = NvMemFifoAperture::Vram;
  uint64_t address = 0;   // 4 KiB aligned, below 2^44 ([31:4] = address >> 12)
  bool volatile_ = false;
};

struct NvMemFifoMmuSetup {
  NvMemFifoBigPage big_page = NvMemFifoBigPage::Size128K;   // GF100-GM10x: 64 or 128 KiB; GM200+ also "per instance"
  // GM200+: the buffers faulting writes and reads go to, and their size in bytes ([18:17] of 0x100cc4 = min(size >> 16, 2)).
  NvMemFifoDebugBuffer debug_write;
  NvMemFifoDebugBuffer debug_read;
  uint64_t debug_bytes = 0x1000;
};

// The register values of 0x100cc8 / 0x100ccc for a buffer; empty when it does not fit the fields.
[[nodiscard]] Optional<uint32_t> nvmf_debug_buffer_word(const NvMemFifoDebugBuffer& buffer);

// GF100+ (non-GSP): 0x100c80 big-page bits (GF100-GM10x bit 0; GM200+ bits 12:11 and 0), GM200+ 0x100cc8, 0x100ccc, then 0x100cc4
// [18:17], GP100+ clear 0x100c14 bit 18 and copy 0x100c80 / 0x100cc4 / 0x100cc8 / 0x100ccc into 0x1fac80 / 0x1facc4-0x1faccc. Unsupported
// before GF100 and on GSP-RM-only chips; BadArgument for a choice the chip lacks or a buffer that does not fit (nothing written then).
[[nodiscard]] NvMemFifoWait nvmf_mmu_setup(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoMmuSetup& setup);

// ---- VPR (8) ----

enum class NvMemFifoVpr : uint8_t {
  NotPresent,       // before GP102 (and GP100): no protected video region
  Clear,            // usable without the scrubber
  ScrubRequired,    // the NVDEC scrubber ucode must run first (Falcon.md)
  GspOwned,         // GH100+: GSP-RM handles it
};
// GP102-GV100: write 0x100cd0 = 2, then bit 4; TU102-AD10x: 0x1fa80c bit 4.
[[nodiscard]] NvMemFifoVpr nvmf_vpr_check(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_memfifo
