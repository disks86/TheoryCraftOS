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

// PFB bring-up of docs/Hardware/Nvidia/NV50Tesla.md 7.2 (7.1 step 8): the per-chip trap enable, the system-memory flush page, VRAM
// size, type, partitions, ranks and row block (discrete chips), the stolen memory and the three NISO pollers (MCP77/79/89). The VRAM
// decode itself is MemoryAndFifo's (nvmf_detect_vram reads the same registers 7.2 names); this file puts the steps in the document's
// order and adds the NV50-specific trap value. The fault read-out of 14.4 is nvmf_nv50_vm_trap, called from the interrupt service.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kPfbTrapCtrl = 0x100c90;

enum class Nv50FbStatus : uint8_t {
  Ok,
  BadArgument,   // the two chip descriptions disagree, or the flush page is not 256-byte aligned below 2^40: nothing written
  NoDevice,      // a VRAM register read all-ones
  BadVram,       // the registers describe no usable memory (zero size, a size below the reservations)
  NoPollers,     // MCP7x: the stolen memory is too small for the poller page
};
const char* nv50_fb_status_name(Nv50FbStatus status);

struct Nv50FbState {
  nv_memfifo::NvMemFifoVram vram;
  // 7.2 step 5: the row geometry of 0x100204/0x100200 predicts another size than 0x10020c. nvkm only warns; so does the unit (the size
  // of 0x10020c is used).
  bool geometry_mismatch = false;
};

// 7.2 steps 1-5: 0x100c90 = the chip's trap enable value, 0x100c08 = flush_page >> 8, then the VRAM read-out, and on the IGPs the NISO
// pollers. `flush_page` is the bus address of one page of system memory the caller keeps allocated for as long as the GPU runs.
[[nodiscard]] Nv50FbStatus nv50_fb_init(const Nv50Chip& chip, const nv_memfifo::NvMemFifoChip& memfifo, driver::IRegisterSpace& bar0,
                                        uint64_t flush_page, Nv50FbState* out);

}  // namespace hardware::nv_nv50
