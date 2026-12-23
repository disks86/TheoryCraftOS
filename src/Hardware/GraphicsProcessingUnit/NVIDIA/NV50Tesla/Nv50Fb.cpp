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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"

namespace hardware::nv_nv50 {

namespace mf = nv_memfifo;

const char* nv50_fb_status_name(Nv50FbStatus status) {
  switch (status) {
    case Nv50FbStatus::Ok: return "ok";
    case Nv50FbStatus::BadArgument: return "bad argument";
    case Nv50FbStatus::NoDevice: return "device does not answer";
    case Nv50FbStatus::BadVram: return "no usable VRAM";
    case Nv50FbStatus::NoPollers: return "stolen memory too small for the NISO pollers";
  }
  return "unknown";
}

Nv50FbStatus nv50_fb_init(const Nv50Chip& chip, const mf::NvMemFifoChip& memfifo, driver::IRegisterSpace& bar0, uint64_t flush_page,
                          Nv50FbState* out) {
  *out = Nv50FbState{};
  if (chip.row == nullptr || memfifo.chipset != chip.chipset || memfifo.mmu != mf::NvMemFifoMmuFormat::Nv50) [[unlikely]]
    return Nv50FbStatus::BadArgument;
  if ((flush_page & 0xff) != 0 || (flush_page >> 40) != 0) [[unlikely]] return Nv50FbStatus::BadArgument;

  // Step 1: the trap enable mask of the chip (A2 decided it from the 7.2 table).
  bar0.write32(kPfbTrapCtrl, chip.pfb_trap_enable);
  // Step 2: the system-memory flush page.
  if (mf::nvmf_set_flush_page(memfifo, bar0, flush_page) != mf::NvMemFifoWait::Ok) [[unlikely]] return Nv50FbStatus::BadArgument;
  // Steps 3-5: size, type, partitions, ranks and row block, or the stolen range.
  const mf::NvMemFifoVramStatus detected = mf::nvmf_detect_vram(memfifo, bar0, mf::NvMemFifoVramInputs{}, &out->vram);
  if (detected == mf::NvMemFifoVramStatus::Dead) [[unlikely]] return Nv50FbStatus::NoDevice;
  if (detected != mf::NvMemFifoVramStatus::Ok) [[unlikely]] return Nv50FbStatus::BadVram;
  if (chip.integrated) {
    // Step 4: the three pollers at the start of the stolen tail.
    if (!mf::nvmf_program_niso_pollers(memfifo, bar0, out->vram)) [[unlikely]] return Nv50FbStatus::NoPollers;
    return Nv50FbStatus::Ok;
  }
  out->geometry_mismatch = out->vram.predicted_size != out->vram.size;
  return Nv50FbStatus::Ok;
}

}  // namespace hardware::nv_nv50
