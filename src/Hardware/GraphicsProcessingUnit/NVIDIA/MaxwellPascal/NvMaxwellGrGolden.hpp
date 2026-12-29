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

// The golden graphics context of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 7.10 "Golden context"): the FE power
// mode around the FECS reset, the bind of the generation channel (FECS method 0x03 with NVIDIA's firmware, command 1 through the mailbox
// with nouveau's), the "main" generation in the dGPU order (GM107..GP108, GP10B) and in the GM20B order, the save (method 0x09, or the
// nouveau 0x409b04 / 0x409000 form), and the copy of the saved image to system memory. The register lists, ports, topology values and
// buffer writes are the unit's other parts (NvMaxwellGrFirmware, NvMaxwellGrPorts, NvMaxwellGrTopology, NvMaxwellGrContext); this part runs
// them in the order the document gives.
//
//   NvMaxwellGoldenInputs in;   in.topology = &topo;  in.scratch = &writes;  in.context_size = report.context_size;  ...
//   NvMaxwellGoldenMemory mem;  mem.instance = ...;  mem.context = ...;  mem.buffers = {pp_va, bundle_va, attrib_va};
//   ByteBuffer golden(allocator);
//   s = nvmaxwell_gr_golden(chip, bar0, time, gr, in, mem, golden);
//
// The device lends the memory: an instance block of the generation channel (its address space maps the context buffer and the three
// global buffers), the context buffer (CB_RESERVED + the FECS context size; its CPU view must be readable after the save), and the
// buffers' virtual addresses. Not synchronized: the device runs it once at bring-up (and again after a resume that lost the image), under
// its lock, with no channel on GR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_maxwell {

namespace golden {
inline constexpr uint32_t kFePowerMode = 0x404170;          // 0x12 force on, 0x10 auto; bit 4 busy (5.9)
inline constexpr uint32_t kFePowerForceOn = 0x12, kFePowerAuto = 0x10, kFePowerBusy = 1u << 4;
inline constexpr uint32_t kSccRamInit = 0x40802c;           // write 1: initialise the SCC RAM
inline constexpr uint32_t kIdleTimeout = 0x404154;          // saved, 0 during the generation, restored
inline constexpr uint32_t kFecsScratchClr0 = 0x409840;
inline constexpr uint32_t kFecsMethodData = 0x409500, kFecsMethodPush = 0x409504;
inline constexpr uint32_t kFecsScratch0 = 0x409800;
inline constexpr uint32_t kFecsCurrentContext = 0x409b00;   // bit 31: a context is loaded
inline constexpr uint32_t kFecsNewContext = 0x409b04;       // nouveau firmware save: bit 31 cleared first
inline constexpr uint32_t kFecsSaveTrigger = 0x409000;      // nouveau firmware save: 0x100
inline constexpr uint32_t kGm20bTpcCount = 0x410108, kGm20bTpcCountCopy = 0x408908;
inline constexpr uint32_t kNouveauLoadCommand = 1;          // hub.fuc command 1: load the channel of the data word
inline constexpr uint32_t kInstanceValid = 0x80000000u;
}  // namespace golden

// CB_RESERVED (7.10 step 2): the area in front of the context image that holds the MMIO patch list. The document gives its purpose, not a
// size; the unit uses one patch-list buffer (4 KiB, 11.2), which also keeps the image 4 KiB aligned for the instance pointer.
inline constexpr uint32_t kGrGoldenReserved = kGrPatchListBytes;

// Which of the generation's lists FECS and PGRAPH get.
struct NvMaxwellGoldenInputs {
  const NvMaxwellGrTopology* topology = nullptr;   // 7.8 "Read once", required
  NvMaxwellRegWrites* scratch = nullptr;           // room for the floorsweep and buffer writes (long-lived), required
  uint32_t gr_engine = 0;                          // the GR engine's PFIFO engine ID (PTOP) for the idle waits
  uint32_t context_size = 0;                       // the main image size FECS reported at its start (7.10 step 6 / 0x409804)
  bool nouveau_firmware = false;                   // FECS runs nouveau's firmware (GM107/GM108)
  // GM200+ (and GM20B): the parsed sw_ctx, sw_bundle_init and sw_method_init (nvmaxwell_load_gr_lists). GM107/GM108 use the generated
  // lists and need these empty.
  ArrayView<const NvMaxwellGrListEntry> ctx, bundles, methods;
};

// The generation channel's memory, all of it lent by the device and mapped already.
struct NvMaxwellGoldenMemory {
  ByteView instance;                  // CPU view of the channel's instance block (at least 0x218 bytes)
  uint64_t instance_address = 0;      // its address (4 KiB aligned, below 2^40): the instance word is 0x80000000 | address >> 12
  uint32_t instance_target = 0;       // aperture bits OR-ed into that word (0: VRAM, the only form the document gives)
  ByteView context;                   // CPU view of the context buffer: kGrGoldenReserved + context_size bytes at least
  uint64_t context_va = 0;            // its virtual address in the channel's address space (4 KiB aligned)
  NvMaxwellGrBufferAddresses buffers; // the page pool, bundle and attribute buffers in the same address space
};

struct NvMaxwellGoldenReport {
  uint32_t idle_timeout = 0;          // 0x404154 as saved and restored
  uint32_t instance_word = 0;         // what the bind and the save were given
  uint32_t image_bytes = 0;           // the golden image copied
  bool bound = false, saved = false;
  nv_falcon::NvFalconStatus falcon = nv_falcon::NvFalconStatus::Ok;   // the Falcon unit's last result
};

// 7.10 golden context step 1: 0x404170 = 0x12 and bit 4 polled clear, the FECS reset of the Falcon unit (0x409614), 0x404170 = 0x10 and
// bit 4 polled clear, 0x40802c = 1. Timeout / DeviceLost / PrivError from the polls, the Falcon unit's reset result otherwise.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_golden_reset(driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_falcon::NvFalconGr& gr,
                                                        nv_falcon::NvFalconStatus* falcon = nullptr);

// Classifies an 11.2 buffer write by its register: 0 page pool (patch write 1), 1 bundle buffer (2), 2 attribute buffer or setup (3, 4).
// The GM20B order writes the parts at different steps.
uint32_t nvmaxwell_gr_buffer_write_part(uint32_t offset);

// The whole of 7.10 "Golden context" after the start (steps 1-6): reset, context pointer in the instance block, bind, main generation in the
// chip's order, chip fix-ups, save, copy of `context_size` bytes from kGrGoldenReserved into `out`, instance words cleared. BadArgument
// (nothing written) for missing inputs, lists that do not match the chip's firmware kind or fail their checks, memory too small or
// misaligned; Unsupported for nouveau's firmware on a chip it does not run on; Timeout / DeviceLost / PrivError / FirmwareError from the
// waits and methods; OutOfMemory when `out` cannot hold the image. After a failure past the bind the instance words are cleared and
// 0x404154 restored; GR should then be reset (PMC) before a new attempt.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_golden(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  nv_falcon::NvFalconGr& gr, const NvMaxwellGoldenInputs& in, const NvMaxwellGoldenMemory& memory,
                                                  ByteBuffer& out, NvMaxwellGoldenReport* report = nullptr);

}  // namespace hardware::nv_maxwell
