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

// Posting a Maxwell or Pascal board (docs/Hardware/Nvidia/MaxwellPascal.md section 7.2): the engine-disable fuses applied to the chip's copy
// engines and display, the posted decision (with the resume rule of 7.2 step 3 and 15), and the devinit of each chip: the VBIOS boot scripts
// on the host interpreter (GM107/GM108), the DEVINIT application on the PMU followed by PRE_OS (GM200..GP108). The Tegra parts have no
// devinit.
//
// The VBIOS itself (shadowing, the BIT tokens, the tables, the interpreter, the PMU application loader) is the VideoBios unit's; the PMU
// falcon and its reset are the Falcon unit's. This part decides, wires them to the chip, and turns their results into the unit's status.
//
//   NvMaxwellEngines engines;  (void)nvmaxwell_read_engines(chip, bar0, &engines);
//   NvMaxwellPostDecision post;  (void)nvmaxwell_post_decision(chip, bar0, vga, resuming, &post);
//   NvMaxwellDevinitReport report;  status = nvmaxwell_devinit(chip, bar0, time, post, inputs, &report);
//
// Not synchronized: bring-up and resume run it before anything else touches the GPU.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_maxwell {

// The engines that exist after the fuses (7.2): 0x021c00 bit 0 = CE0 absent, bit 2 = CE2 absent, 0x021c04 bit 0 = display absent, read on
// every dGPU (GM107..GP108). The Tegra parts keep the table of 1.3 and read nothing.
struct NvMaxwellEngines {
  uint8_t ce_mask = 0;
  bool display = false;
  uint8_t nvdec_mask = 0, nvenc_mask = 0;   // the table of 1.3 (no fuse describes them)
};
// DeviceLost when a fuse reads all-ones and PMC_BOOT_0 does too, PrivError for a PRI error pattern.
[[nodiscard]] NvMaxwellStatus nvmaxwell_read_engines(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellEngines* out);

enum class NvMaxwellPostDecision : uint8_t {
  Posted,      // 0x02240c bit 1, or a mode the x86 VBIOS set (CR00 / CR1A) on a chip with a display engine
  NeedsPost,   // run the devinit
  NoDevinit,   // GM20B, GP10B: nothing to post (1.3)
};
const char* nvmaxwell_post_decision_name(NvMaxwellPostDecision decision);

// 7.2 "Decide whether it is posted" through the VideoBios unit's test (0x02240c bit 1, then CR00/CR1A when the fuses leave the display
// engine). `resuming` (from suspend, not from a power-off) forces NeedsPost (7.2 step 3). `vga` must be over `bar0`.
[[nodiscard]] NvMaxwellStatus nvmaxwell_post_decision(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, nv_vbios::NvVbiosVga& vga,
                                                      bool resuming, NvMaxwellPostDecision* out);

// What the devinit of each chip needs from the VBIOS (parsed by the caller through the VideoBios unit).
struct NvMaxwellDevinitInputs {
  // GM107/GM108: the environment of the host interpreter (rom, bar0 = the device's BAR0, time, vga, chipset, init table, and whatever
  // tables the board's scripts use). Its bar0 and chipset must be this chip's.
  const nv_vbios::NvVbiosScriptEnvironment* scripts = nullptr;
  // GM200..GP108: the image, BIT 'I' (version 1, at least 0x1c bytes: has_pmu_images) and the falcon application table of BIT 'p'.
  const nv_vbios::NvVbiosRom* rom = nullptr;
  const nv_vbios::NvVbiosInitTable* init = nullptr;
  const nv_vbios::NvVbiosFalconTable* falcons = nullptr;
};

struct NvMaxwellDevinitReport {
  bool ran = false;                                         // a devinit was run (decision NeedsPost)
  nv_vbios::NvVbiosScriptResult scripts;                    // GM107/GM108
  nv_vbios::NvVbiosDevinitStatus pmu = nv_vbios::NvVbiosDevinitStatus::Invalid;   // GM200..GP108
  bool pre_os_started = false;
  nv_falcon::NvFalconStatus pmu_reset = nv_falcon::NvFalconStatus::Ok;            // the last PMU reset's result
};

// Runs the devinit when `decision` is NeedsPost (Ok and nothing done otherwise):
//   GM107/GM108: the boot scripts (script 0, 1, ... and the private boot script) on the host interpreter.
//   GM200..GP108: the PMU reset of the chip (PMC_ENABLE bit 0x2000 on GM200..GP100, the falcon's 0x3c0 engine reset on GP102+, then the
//   memory scrub, through NvFalcon), DEVINIT with the BIT 'I' images placed through its argument slots, the wait for mailbox bit 13 (2 s),
//   then PRE_OS started without waiting (the GPU was posted in this boot).
// BadArgument when the inputs the chip needs are missing or do not belong to this chip; NoFirmware when the VBIOS lacks BIT 'I' v1 or the
// DEVINIT application; BadFirmware for a script or descriptor that breaks the VBIOS rules; Unsupported for a script the interpreter cannot
// carry out on this board; FirmwareError when a script's PLL or memory step failed; Timeout / DeviceLost from the PMU.
[[nodiscard]] NvMaxwellStatus nvmaxwell_devinit(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                NvMaxwellPostDecision decision, const NvMaxwellDevinitInputs& inputs,
                                                NvMaxwellDevinitReport* report);

}  // namespace hardware::nv_maxwell
