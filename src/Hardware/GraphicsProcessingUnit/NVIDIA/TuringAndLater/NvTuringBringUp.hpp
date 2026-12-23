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

// Early bring-up of a Turing-or-later GPU (docs/Hardware/Nvidia/TuringAndLater.md sections 4.3, 4.4, 5.1, 5.5, 7.1, 7.2 and 15):
//
//   - the wait for the GPU's own boot firmware: GFW on Turing to Ada, the FSP's secure boot on Hopper and Blackwell (7.1), through GspRm's
//     waits (nv_gsp_wait_gfw_boot, NvGspFsp::wait_secure_boot), which read the same registers for the GSP-RM boot;
//   - PMC: every unit out of reset (7.2 step 1) and the reset of one engine by its reset ID (5.1, 15);
//   - the engines of the device information table (4.4), read with MemoryAndFifo's PTOP decoder and sorted into this family's engine kinds,
//     checked against the architectural limits of 13.1;
//   - the PRAMIN window value of 4.3 (the window itself is MemoryAndFifo's NvMemFifoPramin, which a test checks against these facts);
//   - VRAM size (7.2 step 2, 5.5) and the non-GSP FB set-up (7.2 step 3) through MemoryAndFifo, and the VPR state (5.5, 7.2 step 2).
//
// Everything takes BAR0 as an IRegisterSpace and waits through the ITimeSource it is given. Nothing here allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

enum class NvTuringBringUpStatus : uint8_t {
  Ok,
  Timeout,       // the boot firmware did not finish within 4 s (7.1), or the FSP did not report its secure boot
  Dead,          // a register read all-ones: the GPU does not answer
  Unsupported,   // the operation does not exist on this chip (a non-GSP step on a GSP-only chip, ...)
  BadArgument,   // an input outside its documented range (a reset ID above 31, an address the register cannot hold)
  Mismatch,      // the device information table names an engine instance beyond the chip's architectural limits (13.1)
  BadVram,       // the VRAM registers describe no usable memory
  Failed,        // a MemoryAndFifo step reported a failure other than the ones above
};
[[nodiscard]] const char* nv_turing_bring_up_status_name(NvTuringBringUpStatus status);

// The MemoryAndFifo description of a chip of this family (its own table, keyed by chipset). Empty for a chipset MemoryAndFifo does not know.
[[nodiscard]] Optional<nv_memfifo::NvMemFifoChip> nv_turing_memfifo_chip(const NvTuringChip& chip);

// ---- 7.1: the GPU's own boot ----

inline constexpr uint64_t kNvTuringGfwBootTimeoutUs = 4'000'000;   // 7.1 and 6: 4 s
inline constexpr uint64_t kNvTuringGfwBootPollUs = 1'000;          // every 1 ms

// Turing to Ada: polls 0x118128 bit 0 and then 0x118234 bits 7:0 == 0xff every 1 ms for at most 4 s. Hopper and Blackwell: polls the FSP
// boot status register (0x0200bc, GB20x 0xad00bc) until it reads 0xff. Called at probe and again after a function-level reset (15).
[[nodiscard]] NvTuringBringUpStatus nv_turing_wait_firmware_boot(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// ---- 5.1, 7.2 step 1, 15: PMC ----

inline constexpr uint32_t kNvTuringPmcEnable = 0x000200;
inline constexpr uint32_t kNvTuringPmcDeviceEnable = 0x000600;    // GA100 and later: one bit per reset ID
inline constexpr uint32_t kNvTuringPmcBoot0 = 0x000000;

// 7.2 step 1: 0xffffffff to PMC ENABLE (0x000200) and, on GA100 and later, to 0x000600. Unsupported on GSP-only chips (GSP-RM owns PMC
// there: 1.4); Dead when BOOT_0 reads all-ones afterwards.
[[nodiscard]] NvTuringBringUpStatus nv_turing_pmc_enable_all(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

// The reset of one engine by its reset ID from the device information table (15): Turing in PMC ENABLE (0x000200), GA100 and later in
// 0x000600. The sequence of 5.1: clear the bit, read the register twice, set the bit, read it twice. BadArgument for an ID above 31;
// Unsupported on GSP-only chips (the reset register is GSP-RM's); Dead when the register reads all-ones.
[[nodiscard]] NvTuringBringUpStatus nv_turing_reset_engine(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t reset_id);

// ---- 4.4: engines ----

enum class NvTuringEngineKind : uint8_t { Graphics, Copy, Nvdec, Nvenc, Nvjpg, Ofa, Sec2, Gsp, Ioctrl, Fla, Other };
[[nodiscard]] const char* nv_turing_engine_kind_name(NvTuringEngineKind kind);

// The kind of a device information engine type on this chip (4.4: Turing lists CE0 to CE2 under the older types 1 to 3 as well as 0x13,
// NVENC under 0xe and 0xf; Ampere and later name 0x16 OFA and 0x17 FLA). The instance of a Turing NVENC1 (type 0xf) entry is 1.
struct NvTuringEngineId {
  NvTuringEngineKind kind = NvTuringEngineKind::Other;
  uint8_t instance = 0;
};
[[nodiscard]] NvTuringEngineId nv_turing_engine_id(const NvTuringChip& chip, const nv_memfifo::NvMemFifoEngine& engine);

struct NvTuringEngines {
  nv_memfifo::NvMemFifoTopology topology;   // every entry as MemoryAndFifo decoded it, in table order
  uint8_t graphics = 0;                     // number of GR engines (GA100, GH100, GB100: MIG partitions)
  uint32_t copy_mask = 0;                   // bit i: copy engine instance i
  uint8_t nvdec_mask = 0, nvenc_mask = 0, nvjpg_mask = 0, ofa_mask = 0;
  bool sec2 = false, gsp = false, ioctrl = false, fla = false;
  uint32_t other = 0;                       // entries of a type this family does not name (kept in `topology`)
  // The first entry of `kind` with `instance`, or null.
  const nv_memfifo::NvMemFifoEngine* find(const NvTuringChip& chip, NvTuringEngineKind kind, uint8_t instance) const;
};

// Sorts a decoded table into `out` (out->topology = topology). Mismatch when an instance is beyond the chip's architectural limit of 13.1
// (copy, NVDEC, NVENC, NVJPG, OFA header slots); the counts are still filled in.
[[nodiscard]] NvTuringBringUpStatus nv_turing_classify_engines(const NvTuringChip& chip, const nv_memfifo::NvMemFifoTopology& topology,
                                                               NvTuringEngines* out);
// Reads the table from BAR0 (Turing 0x022700, Ampere and later 0x0224fc / 0x022800) and classifies it. Dead when it reads all-ones.
[[nodiscard]] NvTuringBringUpStatus nv_turing_read_engines(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringEngines* out);

// ---- 4.3: PRAMIN window ----

inline constexpr uint32_t kNvTuringPraminBase = 0x700000;
inline constexpr uint32_t kNvTuringPraminBytes = 0x100000;

// The window register value that shows the 1 MiB of VRAM holding `address` at BAR0 0x700000: BASE = address >> 16 in the chip's BASE
// field (bits 23:0, Hopper 21:0, Blackwell 22:0), TARGET 0 (video memory) where the register has it. Empty when the base does not fit.
[[nodiscard]] Optional<uint32_t> nv_turing_pramin_window(const NvTuringChip& chip, uint64_t address);

// ---- 7.2 steps 2 and 3, 5.5: VRAM and the FB set-up without GSP-RM ----

// VRAM size and organisation through MemoryAndFifo (LOCAL_MEMORY_RANGE 0x100ce0 before GA102, NV_USABLE_FB_SIZE_IN_MB 0x1183a4 from
// GA102: 5.5). Dead or BadVram when the registers say so.
[[nodiscard]] NvTuringBringUpStatus nv_turing_detect_vram(const NvTuringChip& chip, driver::IRegisterSpace& bar0, nv_memfifo::NvMemFifoVram* out);

// 5.5 directly, for the boot log and as the cross-check of nv_turing_detect_vram: before GA102 `magnitude << (scale + 20)` from 0x100ce0
// (ECC: 15/16 of it), from GA102 0x1183a4 << 20. Empty when the register reads all-ones or zero.
[[nodiscard]] Optional<uint64_t> nv_turing_vram_bytes(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

// The VPR state (0x1fa80c bit 4, 7.2 step 2): whether the scrubber must run on NVDEC0 before VRAM can be used. GSP-only chips: GspOwned.
[[nodiscard]] nv_memfifo::NvMemFifoVpr nv_turing_vpr_state(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

// 7.2 step 3 (non-GSP Turing and GA102 to GA107): the sysmem flush page (address >> 8 to 0x100c10) and the two MMU debug buffers in
// instance memory (VRAM), each `max(1 << big_page_shift, 4 KiB)` bytes and 4 KiB aligned, written to 0x100cc8 / 0x100ccc with 0x100cc4
// bits 18:17 = min(size >> 16, 2), then the HSHUB copies (0x1fac80, 0x1facc4, 0x1facc8, 0x1faccc). BadArgument for an unaligned or
// too-high address; Unsupported on GSP-only chips.
struct NvTuringFbSetup {
  uint64_t flush_page = 0;            // system memory, 4 KiB, below 2^40
  uint64_t debug_write = 0;           // VRAM addresses of the two debug buffers
  uint64_t debug_read = 0;
  uint32_t big_page_shift = 16;       // 16 (64 KiB) or 17 (128 KiB)
  uint64_t debug_bytes() const;
};
[[nodiscard]] NvTuringBringUpStatus nv_turing_fb_setup(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringFbSetup& setup);

}  // namespace hardware::nv_turing
