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

// The PGRAPH init of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 7.9): the dGPU sequence of steps 1-23 (GM107..GP108)
// and the GM20B order, with the VBIOS parts of GM107/GM200 (the BIT 'P' table P0260 of step 6 and the GM107 init script of step 11). Step 24,
// the start of the context-switch firmware (7.10), follows as its own part; the topology (7.8), the register lists (8.1, GrInit companion),
// the GR idle wait (11.4) and the ZBC tables (11.5) are the unit's other parts and are used here at the step the document gives.
//
//   NvMaxwellGrInitInputs in;  in.topology = &topo;  in.scratch = &device_writes;  in.zbc = &zbc;  in.nonctx = lists.nonctx.view(); ...
//   NvMaxwellGrInitReport report;
//   if (s = nvmaxwell_gr_init(chip, bar0, time, in, &report); s != Ok) ...   // then reset GR (PMC) before trying again
//
// Every input is checked, and the VBIOS tables parsed, before the first register write. A failure part way leaves PGRAPH half set up; the
// caller resets GR through PMC before any retry. Not synchronized: the bring-up and resume run it under the device lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellZbc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// --- 7.9 step 6: the VBIOS 'P' table P0260 (GM107/GM108 and GM200/GM204/GM206) ---

inline constexpr uint32_t kP0260Pairs = 5;            // entries 0..4 have a register pair; later entries are counted and not written
inline constexpr uint8_t kP0260Version = 0x10;
inline constexpr uint32_t kBitPP0260Field = 0x60;     // BIT 'P' version 2: the dword at +0x60 (token length > 0x63)
inline constexpr uint32_t kBitPGrScriptField = 0x28;  // BIT 'P' version 2: the dword at +0x28 (token length >= 0x2c), GM107 step 11
inline constexpr uint8_t kGrScriptTableVersion = 0x20;
inline constexpr uint32_t kGrScriptTableMinHeader = 8;

// The (control, data) register pairs of entries 0..4.
inline constexpr uint32_t kP0260Control[kP0260Pairs] = {0x419ed8, 0x419ad0, 0x419ae0, 0x419af0, 0x419af8};
inline constexpr uint32_t kP0260Data[kP0260Pairs] = {0x419ee0, 0x419ad4, 0x419ae4, 0x419af4, 0x419afc};

struct NvMaxwellP0260 {
  bool present = false;        // a version 0x10 table was found
  uint8_t version = 0;         // the table's version byte (0 without a table); another version than 0x10 is not used
  uint8_t entries = 0;         // entries written (at most 5)
  uint8_t ignored = 0;         // entries past the fifth
  uint32_t control[kP0260Pairs] = {};
  ConstByteView extra;         // the extra dwords (little endian, 4 bytes each), a view into the ROM image
  uint32_t extra_count() const { return static_cast<uint32_t>(extra.size() / 4); }
};

// Reads P0260 through BIT 'P' version 2. Ok with `present` false when the VBIOS has no 'P' version 2 token, the token is 0x63 bytes or
// shorter, its pointer is 0, or the table has another version. BadFirmware for a header shorter than 4 bytes or a table that runs past the
// image (nothing of it is used then).
[[nodiscard]] NvMaxwellStatus nvmaxwell_read_p0260(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosBit& bit, NvMaxwellP0260* out);

// Step 6 writes: for entry E its control dword to the control register of pair E, then every extra dword in order to pair E's data register.
void nvmaxwell_write_p0260(driver::IRegisterSpace& bar0, const NvMaxwellP0260& table);

// --- 7.9 step 11: the GM107 GR init script ---

// The script address of step 11: BIT 'P' version 2 (length >= 0x2c), the dword at +0x28 points to a table whose version byte (+0) is 0x20
// and header length byte (+1) at least 8; its dword at +4 is the script. Empty without one (no token, a short token, pointer 0, another
// version, a short header, or a script pointer of 0). BadFirmware for a table that runs past the image.
[[nodiscard]] NvMaxwellStatus nvmaxwell_read_gr_script(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosBit& bit, Optional<uint32_t>* out);

inline constexpr uint32_t kGrScriptSavedRegister = 0x619444;   // saved and restored around the script (display chips only)

// --- The init itself ---

struct NvMaxwellGrInitInputs {
  const NvMaxwellGrTopology* topology = nullptr;   // 7.8 "Read once" (nvmaxwell_gr_read_topology), required
  NvMaxwellRegWrites* scratch = nullptr;           // room for the ZCULL words (long-lived, not on the stack), required
  NvMaxwellZbc* zbc = nullptr;                     // step 23: the table manager; its defaults are added when it is empty, required
  uint32_t gr_engine = 0;                          // the GR engine's PFIFO engine ID (PTOP, 5.3) for the idle wait
  // GM200+ (and GM20B): the sw_nonctx list (nvmaxwell_load_gr_lists). GM107/GM108 use the built-in list and need this empty.
  ArrayView<const NvMaxwellGrListEntry> nonctx;
  // GM107/GM108 step 3: the GPC MMU debug buffer words (nvmaxwell_gm107_debug_word), required there.
  Optional<uint32_t> gm107_debug_write, gm107_debug_read;
  // GM107/GM108 and GM200/GM204/GM206: the VBIOS image and its BIT (steps 6 and 11), required there.
  const nv_vbios::NvVbiosRom* rom = nullptr;
  const nv_vbios::NvVbiosBit* bit = nullptr;
  // GM107/GM108 step 11: the interpreter's environment (its bar0, chipset and rom must be these); needed only when the VBIOS has the script.
  const nv_vbios::NvVbiosScriptEnvironment* scripts = nullptr;
  // Step 14: FECS will run nouveau's own context-switch firmware (GM107/GM108 by default; allowed on GM200..GM206), else NVIDIA's.
  bool nouveau_firmware = false;
};

struct NvMaxwellGrInitReport {
  NvMaxwellP0260 p0260;                 // what step 6 wrote
  bool script_ran = false;              // step 11
  nv_vbios::NvVbiosScriptResult script;
  uint32_t fbp_count = 0;               // step 10 value
  uint32_t fecs_exceptions = 0;         // step 14 value (0x409c24)
  uint32_t swdx_pes_mask = 0;           // step 12 value (GP102..GP108)
  bool zbc_defaults_added = false;
};

// The value of 0x409c24 (step 14 and the GM20B order). BadArgument for nouveau's firmware on a chip it does not run on.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_fecs_exceptions(const NvMaxwellChip& chip, bool nouveau_firmware, uint32_t* value);

// Runs 7.9 for the chip (dGPU steps 1-23, or the GM20B order up to the ZBC tables). BadArgument for a missing or mismatched input (nothing
// written), NoFirmware when GM200+ has no sw_nonctx list, BadFirmware for a VBIOS table that breaks its layout, BadTopology from the ZCULL
// words, Unsupported on GP10B (section 7.9 gives no GP10B sequence: the Tegra unit's), Timeout / DeviceLost / PrivError from a wait or a
// read, and the script's status (as nvmaxwell_devinit maps it) when the GM107 script fails; 0x619444 is restored also then.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                const NvMaxwellGrInitInputs& inputs, NvMaxwellGrInitReport* report);

}  // namespace hardware::nv_maxwell
