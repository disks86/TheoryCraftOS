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

// The frame buffer of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md sections 5.5 and 7.4): the VRAM size and heaps (through
// MemoryAndFifo's detection, which reads the same registers), the GP106 hardware scrub wait, the mixed-density bit, the GP100 RAM scripts
// from the VBIOS memory clock table, and the MMU set-up of 7.4 steps 4-8 (flush page, debug buffers, address remapper, big page mode,
// the GP100 high-speed hub copies).
//
//   NvMaxwellFbInfo fb;
//   if (s = nvmaxwell_fb_detect(chip, bar0, time, &fb); s != Ok) ...          // 7.4 step 1 (and the GP106 scrub wait)
//   if (s = nvmaxwell_fb_mixed_density(chip, bar0, fb); s != Ok) ...         // 7.4 step 2
//   GP100: nvmaxwell_gp100_ram_scripts(chip, bar0, rom, perf.rammap, interpreter)   // 7.4 step 3
//   ... allocate the flush page and the two debug buffers ...
//   nvmaxwell_fb_mmu_init(chip, bar0, setup);                                   // 7.4 steps 4-8
//
// Not synchronized: the device runs these once, in its bring-up order (section 7), before anything else uses the MMU.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware::nv_maxwell {

// ---- 7.4 steps 1 and 2: size, heaps, scrub, mixed density ----

inline constexpr uint32_t kFbNisoScrubStatus = 0x100b20;   // GP106 (nvgpu): bit 0 set when the hardware scrubber has finished
inline constexpr uint64_t kFbScrubIntervalUs = 100;

struct NvMaxwellFbInfo {
  nv_memfifo::NvMemFifoVram vram;   // size, heaps, LTC count, mixed (MemoryAndFifo's detection)
  bool has_vram = false;            // false on GM20B and GP10B: every allocation is system memory (4)
  bool scrub_waited = false;        // GP106: the hardware scrub was waited for
};

// GP106: poll 0x100b20 bit 0 (every 100 us, 2 s) before VRAM is used; then the size and heaps: GM107/GM108 per FBP with the FBPA count
// and the 0x021c14 mask, GM200..GM206 and GP100 per FBP with 0x022458 / 0x022450 / 0x021d38 / 0x021d70 (GP100: the 0x90020c window),
// GP102..GP108 from 0x100ce0 (15/16 when bit 30 is set). GM20B, GP10B: Ok with has_vram false and nothing read. DeviceLost / PrivError
// for a dead read, Timeout when the scrub does not finish, BadArgument when the registers describe no usable memory.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fb_detect(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  NvMaxwellFbInfo* out);

// 7.4 step 2 (NVIDIA's gp100-fbpa.txt): on a mixed-density board set 0x100800 bit 4 (MIXED_MEM_DENSITY). Displayable and compressed
// surfaces stay out of the upper region through the heaps' flags, which MemoryAndFifo's VRAM allocator obeys. Nothing is written on a
// board that is not mixed.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fb_mixed_density(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFbInfo& fb);

// ---- 7.4 step 3: GP100 RAM scripts ----

inline constexpr uint32_t kFbpaBroadcastFbioDelay = 0x9a065c;   // bits 3:0 active shadow set, bits 7:4 the set register writes go to
inline constexpr uint32_t kFbpaBroadcast0584 = 0x9a0584, kFbpaBroadcast0160 = 0x9a0160, kFbGp100RamInit = 0x10ecc0;
inline constexpr uint32_t kFbioDelayWriteSetMask = 0xf0;
inline constexpr uint32_t kRamScriptsMax = 16;                  // the 4-bit shadow set field

// GP100 only (Unsupported elsewhere): the memory clock table at `rammap_table` (BIT 'P' version 2, +4) must have a header of at least
// 0x15 bytes; every script of its list except the one of the active shadow set is run into its own set (0x9a065c bits 7:4 = i), the
// field is restored, then 0x9a0584 bits 28 and 24 = 0, 0x10ecc0 = 0xffffffff and 0x9a0160 bit 4 set. Every script pointer is read
// before the first write. NoFirmware without the table; BadFirmware for a table without scripts, a truncated table or list, a zero
// pointer or more than 16 scripts; FirmwareError when a script fails (the shadow field is restored first); DeviceLost / PrivError for a
// dead 0x9a065c.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gp100_ram_scripts(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const nv_vbios::NvVbiosRom& rom,
                                                          uint32_t rammap_table, nv_vbios::INvVbiosScriptCall& scripts);

// ---- 7.4 steps 4-8: MMU set-up ----

inline constexpr uint32_t kFbFlushPage = 0x100c10, kFbRemapper = 0x100c14, kFbRemapperEnable = 1u << 18;
inline constexpr uint32_t kFbMmuDebugCtrl = 0x100cc4, kFbMmuDebugWrite = 0x100cc8, kFbMmuDebugRead = 0x100ccc;
inline constexpr uint32_t kFbMmuDebugSizeMask = 3u << 17;
inline constexpr uint32_t kFbHsmmuCtrl = 0x1fac80, kFbHsmmuDebugCtrl = 0x1facc4, kFbHsmmuDebugWrite = 0x1facc8, kFbHsmmuDebugRead = 0x1faccc;
// GM107: the debug buffers go to PGRAPH (GPC broadcast, written by the PGRAPH init) as address >> 8.
inline constexpr uint32_t kGrGm107MmuDebugWrite = 0x4188b4, kGrGm107MmuDebugRead = 0x4188b8;
// 0x100c80 big page fields (9.1).
inline constexpr uint32_t kMmuCtrlBigPage64k = 1u << 0, kMmuCtrlPerSpace = 0x1800, kMmuCtrlGm200BigPageMask = 0x1801;

enum class NvMaxwellBigPage : uint8_t {
  Global128K,   // GM107/GM108: 0x100c80 bit 0 = 0 (nouveau's choice); GM200+: bits 12:11 and 0 = 0
  Global64K,    // GM107/GM108: bit 0 = 1; GM200+: 0x1001
  PerSpace,     // GM200+: bits 12:11 set, bit 0 unchanged; the instance block's PDB bit 11 chooses (9.1). Pascal: the only choice
};

struct NvMaxwellMmuSetup {
  uint64_t flush_page = 0;                      // a 4 KiB system page (7.4 step 4), 256-byte aligned, below 2^40
  nv_memfifo::NvMemFifoDebugBuffer debug_write;   // 7.4 step 5: size = big page size, at least 4 KiB, 4 KiB aligned
  nv_memfifo::NvMemFifoDebugBuffer debug_read;
  uint64_t debug_bytes = 0x10000;
  NvMaxwellBigPage big_page = NvMaxwellBigPage::PerSpace;
};

// The steps in the document's order: 0x100c10 = flush page >> 8; GM200+ 0x100cc8, 0x100ccc, 0x100cc4 bits 18:17 = min(size >> 16, 2);
// GP100+ (Pascal) 0x100c14 bit 18 = 0; the big page fields of 0x100c80; GP100 only the copies into 0x1fac80, 0x1facc4, 0x1facc8, 0x1faccc.
// GM107/GM108: no debug buffer registers here (see nvmaxwell_gm107_debug_word). Every value is checked before the first write:
// BadArgument for a misplaced page or buffer, a buffer below 4 KiB, a per-space mode on GM107 or a global mode on Pascal.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fb_mmu_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellMmuSetup& setup);

// GM107/GM108: the value for 0x4188b4 / 0x4188b8 (address >> 8; a VRAM buffer, 4 KiB aligned, below 2^40). Empty elsewhere or when the
// buffer does not fit.
[[nodiscard]] Optional<uint32_t> nvmaxwell_gm107_debug_word(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoDebugBuffer& buffer);

// The big page size (bytes) of the address spaces the unit builds under `mode`: 128 KiB for Global128K, else 64 KiB (Pascal and the
// per-space mode use 64 KiB spaces, 9.1).
constexpr uint32_t nvmaxwell_big_page_bytes(NvMaxwellBigPage mode) { return mode == NvMaxwellBigPage::Global128K ? 0x20000u : 0x10000u; }

}  // namespace hardware::nv_maxwell
